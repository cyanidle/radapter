#!/usr/bin/env python3
"""Minimal PostgreSQL v3 wire-protocol server for tests/pq_mock.lua.

Implements the startup handshake (including the SSLRequest refusal), the simple
query protocol and the extended Parse/Bind/Describe/Execute/Sync flow, with a
small set of canned responses keyed by the (translated) query text so the
PgAsync backend's translation, parameter encoding, cell decoding and error /
reconnect paths can be exercised without a real PostgreSQL. Everything lives
in memory; the process is killed with the test.
"""
import asyncio
import struct
import sys

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 15432

SERVER = None
BOUNCING = False


class Plan:
    def __init__(self, kind, cols=None, rows=None, tag=None, state=None, message=None):
        self.kind = kind          # rows | cmd | error | copy | kill | killidle | bounce | empty
        self.cols = cols or []    # [(name, oid)]
        self.rows = rows or []
        self.tag = tag
        self.state = state
        self.message = message


def norm(sql):
    return ' '.join(sql.strip().lower().split())


TYPELEN = {16: 1, 21: 2, 23: 4, 20: 8, 700: 4, 701: 8}


def plan(sql, params):
    s = norm(sql)
    if s.startswith('select echoquery'):
        return Plan('rows', [('q', 25)], [[sql.encode()]], 'SELECT 1')
    if s.startswith('select params'):
        cols = [('p%d' % (i + 1), 25) for i in range(len(params))]
        if not cols:
            cols = [('p1', 25)]
        return Plan('rows', cols, [list(params)], 'SELECT 1')
    if s.startswith('select types'):
        cols = [('b', 16), ('i2', 21), ('i4', 23), ('i8', 20), ('f4', 700),
                ('f8', 701), ('num', 1700), ('txt', 25), ('bin', 17), ('nul', 25)]
        rows = [
            [b't', b'-12', b'2147483647', b'9007199254740993', b'1.5', b'2.25',
             b'3.50', b'hello', b'\\x00ff41', None],
            [b'f', b'0', b'-1', b'0', b'0', b'0', b'0.0', b'', b'\\x', None],
        ]
        return Plan('rows', cols, rows, 'SELECT 2')
    if s.startswith('select numeric long'):
        return Plan('rows', [('n', 1700)], [[b'123456789012345678901234567890.5']], 'SELECT 1')
    if s.startswith('select numeric exp'):
        return Plan('rows', [('n', 1700)], [[b'1.5e3']], 'SELECT 1')
    if s.startswith('select badint'):
        return Plan('rows', [('i', 23)], [[b'abc']], 'SELECT 1')
    if s.startswith('select badfloat'):
        return Plan('rows', [('f', 701)], [[b'xyz']], 'SELECT 1')
    if s.startswith('select bytea escape'):
        return Plan('rows', [('b', 17)], [[b'a\\\\b\\101']], 'SELECT 1')
    if s.startswith('select bytea odd'):
        return Plan('rows', [('b', 17)], [[b'\\x0']], 'SELECT 1')
    if s.startswith('select bytea badhex'):
        return Plan('rows', [('b', 17)], [[b'\\xzz']], 'SELECT 1')
    if s.startswith('select bytea short'):
        return Plan('rows', [('b', 17)], [[b'a\\1']], 'SELECT 1')
    if s.startswith('select bytea badoct'):
        return Plan('rows', [('b', 17)], [[b'a\\999']], 'SELECT 1')
    if s.startswith('select many'):
        return Plan('rows', [('a', 23), ('b', 25)], [[b'1', b'x'], [b'2', b'y']], 'SELECT 2')
    if s.startswith('select none'):
        return Plan('rows', [('a', 23)], [], 'SELECT 0')
    if s.startswith('select boom'):
        return Plan('error', state='42P01', message='boom from server')
    if s.startswith('select copy'):
        return Plan('copy')
    if s.startswith('select killidle'):
        return Plan('killidle', [('a', 23)], [[b'1']], 'SELECT 1')
    if s.startswith('select kill'):
        return Plan('kill')
    if s.startswith('select bounce'):
        return Plan('bounce', [('a', 23)], [[b'1']], 'SELECT 1')
    if s.startswith('create table'):
        return Plan('cmd', tag='CREATE TABLE')
    if s.startswith('insert'):
        return Plan('cmd', tag='INSERT 0 1')
    if s.startswith('update'):
        return Plan('cmd', tag='UPDATE 1')
    if s.startswith('delete'):
        return Plan('cmd', tag='DELETE 0')
    if s.startswith('begin') or s.startswith('commit') or s.startswith('rollback'):
        return Plan('cmd', tag=s.split()[0].upper())
    if s == '' or s.startswith('--') or s.startswith('/*'):
        return Plan('empty')
    return Plan('error', state='42601', message='unexpected query: %s' % s)


def msg(t, payload=b''):
    return t + struct.pack('!I', len(payload) + 4) + payload


def cstr(s):
    if isinstance(s, str):
        s = s.encode()
    return s + b'\0'


def auth_ok():
    return msg(b'R', struct.pack('!I', 0))


def param_status(k, v):
    return msg(b'S', cstr(k) + cstr(v))


def backend_key():
    return msg(b'K', struct.pack('!II', 4242, 777))


def ready(status=b'I'):
    return msg(b'Z', status)


def parse_complete():
    return msg(b'1')


def bind_complete():
    return msg(b'2')


def close_complete():
    return msg(b'3')


def no_data():
    return msg(b'n')


def empty_query():
    return msg(b'I')


def command_complete(tag):
    return msg(b'C', cstr(tag))


def error_response(state, message, severity='ERROR'):
    payload = b''
    for code, value in ((b'S', severity), (b'V', severity), (b'C', state), (b'M', message)):
        payload += code + cstr(value)
    payload += b'\0'
    return msg(b'E', payload)


def row_description(cols):
    payload = struct.pack('!H', len(cols))
    for name, oid in cols:
        payload += cstr(name)
        payload += struct.pack('!IhIhih', 0, 0, oid, TYPELEN.get(oid, -1), -1, 0)
    return msg(b'T', payload)


def data_row(values):
    payload = struct.pack('!H', len(values))
    for v in values:
        if v is None:
            payload += struct.pack('!i', -1)
        else:
            b = v.encode() if isinstance(v, str) else bytes(v)
            payload += struct.pack('!i', len(b)) + b
    return msg(b'D', payload)


def copy_out(ncols):
    payload = b'\x00' + struct.pack('!H', ncols) + struct.pack('!%dH' % ncols, *([0] * ncols))
    return msg(b'H', payload)


async def bounce(seconds=0.4):
    global SERVER, BOUNCING
    if BOUNCING:
        return
    BOUNCING = True
    SERVER.close()
    await asyncio.sleep(seconds)
    SERVER = await asyncio.start_server(handle, '127.0.0.1', PORT)
    BOUNCING = False


async def send_plan(plan, writer, extended):
    if plan.kind in ('rows', 'killidle', 'bounce'):
        if extended:
            writer.write(b''.join(data_row(r) for r in plan.rows))
            writer.write(command_complete(plan.tag))
        else:
            writer.write(row_description(plan.cols))
            writer.write(b''.join(data_row(r) for r in plan.rows))
            writer.write(command_complete(plan.tag))
    elif plan.kind == 'cmd':
        writer.write(command_complete(plan.tag))
    elif plan.kind == 'empty':
        writer.write(empty_query())
    elif plan.kind == 'error':
        writer.write(error_response(plan.state, plan.message))
    elif plan.kind == 'copy':
        writer.write(copy_out(1))
        await writer.drain()
        return 'close'
    elif plan.kind == 'kill':
        await writer.drain()
        return 'close'
    await writer.drain()
    if plan.kind == 'killidle':
        asyncio.get_event_loop().call_later(0.15, writer.close)
        return None
    if plan.kind == 'bounce':
        async def do_bounce():
            await asyncio.sleep(0.05)
            writer.close()
            await bounce(0.4)
        asyncio.ensure_future(do_bounce())
        return None
    return None


async def handle(reader, writer):
    try:
        while True:
            hdr = await reader.readexactly(4)
            ln = struct.unpack('!I', hdr)[0]
            body = await reader.readexactly(ln - 4)
            code = struct.unpack('!I', body[:4])[0]
            if code == 80877103:
                writer.write(b'N')
                await writer.drain()
                continue
            if code == 196608:
                break
            return
        writer.write(auth_ok())
        writer.write(param_status('server_version', '16.0'))
        writer.write(param_status('server_encoding', 'UTF8'))
        writer.write(param_status('client_encoding', 'UTF8'))
        writer.write(param_status('DateStyle', 'ISO, MDY'))
        writer.write(param_status('standard_conforming_strings', 'on'))
        writer.write(backend_key())
        writer.write(ready())
        await writer.drain()
    except Exception:
        writer.close()
        return

    prepared = {}
    portals = {}
    param_counts = {}

    try:
        while True:
            t = await reader.readexactly(1)
            ln = struct.unpack('!I', await reader.readexactly(4))[0]
            payload = await reader.readexactly(ln - 4)
            if t == b'X':
                break
            if t == b'Q':
                query = payload[:-1].decode('utf-8', 'replace')
                stmts = [x for x in query.split(';') if x.strip()]
                if not stmts:
                    stmts = [query]
                for stmt in stmts:
                    p = plan(stmt, [])
                    outcome = await send_plan(p, writer, extended=False)
                    if outcome == 'close':
                        return
                    if p.kind == 'error':
                        break
                writer.write(ready())
                await writer.drain()
            elif t == b'P':
                name, rest = payload.split(b'\0', 1)
                query, rest = rest.split(b'\0', 1)
                ntypes = struct.unpack('!H', rest[:2])[0]
                name = name.decode()
                prepared[name] = query.decode('utf-8', 'replace')
                param_counts[name] = ntypes
                writer.write(parse_complete())
                await writer.drain()
            elif t == b'B':
                portal, rest = payload.split(b'\0', 1)
                stmt, rest = rest.split(b'\0', 1)
                portal = portal.decode()
                stmt = stmt.decode()
                nfmt = struct.unpack('!H', rest[:2])[0]
                rest = rest[2 + 2 * nfmt:]
                nparams = struct.unpack('!H', rest[:2])[0]
                rest = rest[2:]
                params = []
                for _ in range(nparams):
                    plen = struct.unpack('!i', rest[:4])[0]
                    rest = rest[4:]
                    if plen < 0:
                        params.append(None)
                    else:
                        params.append(rest[:plen])
                        rest = rest[plen:]
                nres = struct.unpack('!H', rest[:2])[0]
                portals[portal] = (stmt, params)
                writer.write(bind_complete())
                await writer.drain()
            elif t == b'D':
                kind = payload[:1]
                name = payload[1:].split(b'\0')[0].decode()
                if kind == b'S':
                    query = prepared[name]
                    n = param_counts.get(name, 0)
                    writer.write(msg(b't', struct.pack('!H', n) + struct.pack('!%dI' % n, *([0] * n))))
                    p = plan(query, [None] * n)
                    if p.kind in ('rows', 'killidle', 'bounce'):
                        writer.write(row_description(p.cols))
                    else:
                        writer.write(no_data())
                else:
                    stmt, params = portals[name]
                    p = plan(prepared[stmt], params)
                    if p.kind in ('rows', 'killidle', 'bounce'):
                        writer.write(row_description(p.cols))
                    else:
                        writer.write(no_data())
                await writer.drain()
            elif t == b'E':
                portal = payload.split(b'\0', 1)[0].decode()
                stmt, params = portals[portal]
                p = plan(prepared[stmt], params)
                outcome = await send_plan(p, writer, extended=True)
                if outcome == 'close':
                    return
            elif t == b'S':
                writer.write(ready())
                await writer.drain()
                portals.clear()
            elif t == b'H':
                await writer.drain()
            elif t == b'C':
                writer.write(close_complete())
                await writer.drain()
            elif t in (b'd', b'c', b'f'):
                continue
            else:
                writer.write(error_response('08P01', 'unsupported message %r' % t))
                writer.write(ready())
                await writer.drain()
    except (asyncio.IncompleteReadError, ConnectionResetError):
        pass
    finally:
        try:
            writer.close()
        except Exception:
            pass


async def main():
    global SERVER
    SERVER = await asyncio.start_server(handle, '127.0.0.1', PORT)
    print('READY', flush=True)
    await asyncio.Event().wait()


if __name__ == '__main__':
    asyncio.run(main())
