#!/usr/bin/env python3
"""Minimal in-memory RESP2 server for tests/redis_mock.lua.

Implements just enough of the protocol for the RedisCache and RedisStream
workers: hashes (HMSET/HGETALL plus keyspace keyevent notifications), strings
(GET/SET), streams (XADD/XREAD with BLOCK, XREVRANGE), PSUBSCRIBE/SUBSCRIBE/PUBLISH,
SELECT, CONFIG GET/SET, PING and QUIT, and a scripted FAIL error for the error
paths. Everything lives in memory; the process is killed with the test.
"""
import asyncio
import fnmatch
import sys

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 16379

CLOSE = object()


class Err(Exception):
    pass


class Status(str):
    pass


kv = {}
hashes = {}
streams = {}
waiters = set()
subs = []              # list of (writer, pattern)
keyevents = ['']
seq = [0]
weird_once = set()


def enc(v):
    if v is None:
        return b'$-1\r\n'
    if isinstance(v, Err):
        return b'-' + str(v).encode() + b'\r\n'
    if isinstance(v, Status):
        return b'+' + str(v).encode() + b'\r\n'
    if isinstance(v, bool):
        return b':%d\r\n' % (1 if v else 0)
    if isinstance(v, int):
        return b':%d\r\n' % v
    if isinstance(v, (str, bytes)):
        b = v.encode() if isinstance(v, str) else v
        return b'$%d\r\n' % len(b) + b + b'\r\n'
    if isinstance(v, list):
        return b'*%d\r\n' % len(v) + b''.join(enc(x) for x in v)
    raise TypeError(v)


async def read_cmd(reader):
    line = await reader.readline()
    if not line:
        return None
    if line[:1] != b'*':
        return [line.strip().decode()]
    n = int(line[1:-2])
    args = []
    for _ in range(n):
        hdr = await reader.readline()
        if not hdr:
            return None
        ln = int(hdr[1:-2])
        data = await reader.readexactly(ln + 2)
        args.append(data[:-2].decode('utf-8', 'replace'))
    return args


def publish(message_array):
    for w, _ in list(subs):
        try:
            w.write(enc(message_array))
        except Exception:
            pass


def publish_keyevent(event, key):
    modes = keyevents[0]
    if 'E' not in modes or 'h' not in modes:
        return
    channel = '__keyevent@0__:%s' % event
    for w, pattern in list(subs):
        if fnmatch.fnmatch(channel, pattern):
            publish(["pmessage", pattern, channel, key])


def id_of(s):
    try:
        ms, n = s.split('-')
        return int(ms), int(n)
    except Exception:
        return 0, 0


async def xread(args):
    i = 1
    count = 1000
    block = 0
    while i < len(args) and args[i].upper() != 'STREAMS':
        u = args[i].upper()
        if u == 'COUNT':
            count = int(args[i + 1])
            i += 2
        elif u == 'BLOCK':
            block = int(args[i + 1])
            i += 2
        else:
            i += 1
    i += 1
    if i + 1 >= len(args):
        raise Err("ERR wrong number of arguments for 'xread'")
    key, start = args[i], args[i + 1]
    if key == 'badstream':
        raise Err("ERR stream is broken")
    if key == 'notalist' and key not in weird_once:
        weird_once.add(key)
        return 7
    if key == 'short' and key not in weird_once:
        weird_once.add(key)
        return []
    if key == 'mixed' and key not in weird_once:
        weird_once.add(key)
        return [[key, [42, ['idonly'], ['1-1', 'notatable'], ['2-2', ['k', 'v']]]]]
    if start == '$':
        entries = streams.get(key, [])
        start = entries[-1][0] if entries else '0-0'

    def newer(after):
        out = []
        for eid, fields in streams.get(key, []):
            if id_of(eid) > id_of(after):
                out.append([eid, fields])
        return out

    res = newer(start)
    deadline = asyncio.get_event_loop().time() + min(block, 600) / 1000.0 if block else 0
    while not res:
        remaining = deadline - asyncio.get_event_loop().time() if deadline else 0
        if remaining <= 0:
            return None
        ev = asyncio.Event()
        waiters.add(ev)
        try:
            await asyncio.wait_for(ev.wait(), remaining)
        except asyncio.TimeoutError:
            pass
        finally:
            waiters.discard(ev)
        res = newer(start)
    return [[key, res[:count]]]


def xadd(args):
    key = args[1]
    if key == 'badstream':
        raise Err("ERR stream is broken")
    i = 2
    while i < len(args) and args[i].upper() in ('MAXLEN', 'MINID', 'NOMKSTREAM'):
        if args[i].upper() == 'NOMKSTREAM':
            i += 1
            continue
        i += 1
        if i < len(args) and args[i] in ('~', '='):
            i += 1
        i += 1
    if i + 1 >= len(args):
        raise Err("ERR wrong number of arguments for 'xadd'")
    eid = args[i]
    fields = args[i + 1:]
    if len(fields) % 2:
        raise Err("ERR wrong number of arguments for 'xadd'")
    if eid == '*':
        seq[0] += 1
        eid = '%d-0' % (1690000000000 + seq[0])
    streams.setdefault(key, []).append([eid, fields])
    for ev in list(waiters):
        ev.set()
    return eid


def xrevrange(args):
    if len(args) < 4:
        raise Err("ERR wrong number of arguments for 'xrevrange'")
    key, end, start = args[1], args[2], args[3]
    count = None
    if len(args) >= 6 and args[4].upper() == 'COUNT':
        count = int(args[5])
    low = (0, 0) if start == '-' else id_of(start)
    high = (1 << 62, 0) if end == '+' else id_of(end)
    out = []
    for eid, fields in reversed(streams.get(key, [])):
        v = id_of(eid)
        if low <= v <= high:
            out.append([eid, fields])
            if count is not None and len(out) >= count:
                break
    return out


def dispatch(cmd, args, writer):
    if cmd == 'PING':
        return Status('PONG')
    if cmd == 'SELECT':
        if len(args) != 2 or not args[1].isdigit():
            raise Err("ERR invalid DB index")
        return Status('OK')
    if cmd == 'QUIT':
        return CLOSE
    if cmd == 'FAIL':
        raise Err("ERR scripted failure")
    if cmd == 'CONFIG':
        if len(args) >= 3 and args[1].upper() == 'GET' and args[2] == 'notify-keyspace-events':
            return ['notify-keyspace-events', keyevents[0]]
        if len(args) == 4 and args[1].upper() == 'SET' and args[2] == 'notify-keyspace-events':
            keyevents[0] = args[3]
            return Status('OK')
        raise Err("ERR unsupported CONFIG")
    if cmd == 'GET':
        if len(args) != 2:
            raise Err("ERR wrong number of arguments for 'get'")
        return kv.get(args[1])
    if cmd == 'SET':
        if len(args) != 3:
            raise Err("ERR wrong number of arguments for 'set'")
        kv[args[1]] = args[2]
        return Status('OK')
    if cmd == 'DEL':
        n = 0
        for k in args[1:]:
            found = kv.pop(k, None) is not None
            found = hashes.pop(k, None) is not None or found
            found = streams.pop(k, None) is not None or found
            if found:
                publish_keyevent('del', k)
            n += int(found)
        return n
    if cmd == 'HGETALL':
        if len(args) != 2:
            raise Err("ERR wrong number of arguments for 'hgetall'")
        h = hashes.get(args[1], {})
        out = []
        for k, v in h.items():
            out += [k, v]
        return out
    if cmd in ('HMSET', 'HSET'):
        if len(args) < 4 or (len(args) - 2) % 2:
            raise Err("ERR wrong number of arguments for '%s'" % cmd.lower())
        h = hashes.setdefault(args[1], {})
        for i in range(2, len(args), 2):
            h[args[i]] = args[i + 1]
        publish_keyevent('hset', args[1])
        return Status('OK')
    if cmd in ('PSUBSCRIBE', 'SUBSCRIBE'):
        if len(args) < 2:
            raise Err("ERR wrong number of arguments for '%s'" % cmd.lower())
        replies = []
        for pattern in args[1:]:
            subs.append((writer, pattern))
            replies.append([cmd.lower(), pattern, len(subs)])
        return replies if len(replies) > 1 else replies[0]
    if cmd == 'PUBLISH':
        if len(args) != 3:
            raise Err("ERR wrong number of arguments for 'publish'")
        n = 0
        for w, pattern in list(subs):
            if fnmatch.fnmatch(args[1], pattern):
                try:
                    w.write(enc(["message", args[1], args[2]]))
                    n += 1
                except Exception:
                    pass
        return n
    if cmd == 'XADD':
        return xadd(args)
    if cmd == 'XREAD':
        return xread(args)
    if cmd == 'XREVRANGE':
        return xrevrange(args)
    if cmd == 'ECHO':
        return Status(args[1]) if len(args) > 1 else Status('')
    raise Err("ERR unknown command '%s'" % cmd.lower())


async def handle(reader, writer):
    try:
        while True:
            args = await read_cmd(reader)
            if args is None:
                break
            if not args:
                continue
            cmd = args[0].upper()
            try:
                res = dispatch(cmd, args, writer)
                if asyncio.iscoroutine(res):
                    res = await res
            except Err as e:
                res = e
            except Exception as e:
                res = Err("ERR %s" % e)
            try:
                if res is CLOSE:
                    writer.write(enc(Status('OK')))
                    await writer.drain()
                    break
                writer.write(enc(res))
                await writer.drain()
            except Exception:
                break
    finally:
        subs[:] = [s for s in subs if s[0] is not writer]
        try:
            writer.close()
        except Exception:
            pass


async def main():
    server = await asyncio.start_server(handle, '127.0.0.1', PORT)
    print('READY', flush=True)
    async with server:
        await server.serve_forever()


if __name__ == '__main__':
    asyncio.run(main())
