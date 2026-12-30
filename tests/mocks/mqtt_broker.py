#!/usr/bin/env python3
"""Minimal in-memory MQTT broker for tests/mqtt.lua.

Speaks just enough of MQTT 3.1.1 and 5.0 for the MqttClient worker: CONNECT
(both versions, username/password with "deny" refused), CONNACK, SUBSCRIBE and
UNSUBSCRIBE with wildcards, PUBLISH at QoS 0/1/2 with PUBACK/PUBREC/PUBREL/
PUBCOMP, retained messages, will delivery on an aborted connection, PINGREQ and
DISCONNECT. Publishing to the control topic __test/close drops the publisher's
connection without a DISCONNECT, which is how tests trigger a reconnect or a
will.
"""
import asyncio
import sys

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 18830

retained = {}   # topic -> (payload, qos)
conns = set()


class Close(Exception):
    pass


def varint_encode(n):
    out = bytearray()
    while True:
        b = n % 128
        n //= 128
        if n:
            b |= 0x80
        out.append(b)
        if not n:
            return bytes(out)


def topic_matches(filt, topic):
    f = filt.split('/')
    t = topic.split('/')
    for i, part in enumerate(f):
        if part == '#':
            return True
        if i >= len(t):
            return False
        if part != '+' and part != t[i]:
            return False
    return len(f) == len(t)


class Buf:
    def __init__(self, data):
        self.d = data
        self.i = 0

    def u8(self):
        b = self.d[self.i]
        self.i += 1
        return b

    def u16(self):
        v = int.from_bytes(self.d[self.i:self.i + 2], 'big')
        self.i += 2
        return v

    def varint(self):
        mult = 1
        val = 0
        for _ in range(4):
            b = self.u8()
            val += (b & 0x7F) * mult
            if not (b & 0x80):
                return val
            mult *= 128
        raise Close()

    def skip_props(self):
        n = self.varint()
        self.i += n

    def data(self):
        n = self.u16()
        v = self.d[self.i:self.i + n]
        self.i += n
        return v

    def str(self):
        return self.data().decode('utf-8', 'replace')

    def rest(self):
        v = self.d[self.i:]
        self.i = len(self.d)
        return v


async def read_exact(r, n):
    try:
        return await r.readexactly(n)
    except asyncio.IncompleteReadError:
        raise EOFError


async def read_u8(r):
    return (await read_exact(r, 1))[0]


async def read_varint(r):
    mult = 1
    val = 0
    for _ in range(4):
        b = await read_u8(r)
        val += (b & 0x7F) * mult
        if not (b & 0x80):
            return val
        mult *= 128
    raise Close()


def route(topic, payload, qos, retain):
    if retain:
        if payload:
            retained[topic] = (payload, qos)
        else:
            retained.pop(topic, None)
    for c in list(conns):
        best = None
        for filt, sq in c.subs.items():
            if topic_matches(filt, topic):
                q = min(qos, sq)
                best = q if best is None else max(best, q)
        if best is not None:
            c.deliver(topic, payload, best, False)


class Conn:
    def __init__(self, reader, writer):
        self.r = reader
        self.w = writer
        self.version = 4
        self.client_id = ''
        self.subs = {}
        self.will = None
        self.pid = 0
        self.clean_disconnect = False
        self.qos2_in = {}

    def send(self, data):
        self.w.write(data)

    def next_pid(self):
        self.pid = self.pid % 65535 + 1
        return self.pid

    def connack(self, rc):
        if self.version == 5:
            self.send(bytes([0x20, 0x03, 0x00, rc, 0x00]))
        else:
            self.send(bytes([0x20, 0x02, 0x00, rc]))

    def deliver(self, topic, payload, qos, retain):
        t = topic.encode()
        body = len(t).to_bytes(2, 'big') + t
        if qos > 0:
            body += self.next_pid().to_bytes(2, 'big')
        if self.version == 5:
            body += b'\x00'
        body += payload
        flags = (qos << 1) | (1 if retain else 0)
        self.send(bytes([0x30 | flags]) + varint_encode(len(body)) + body)

    def on_connect(self, flags, body):
        b = Buf(body)
        b.str()                      # protocol name
        level = b.u8()
        cflags = b.u8()
        b.u16()                      # keepalive
        self.version = 5 if level == 5 else 4
        if level == 5:
            b.skip_props()
        self.client_id = b.str()
        if cflags & 0x04:
            if level == 5:
                b.skip_props()
            wtopic = b.str()
            wpayload = b.data()
            wqos = (cflags >> 3) & 3
            wretain = bool(cflags & 0x20)
            self.will = (wtopic, wpayload, wqos, wretain)
        username = None
        if cflags & 0x80:
            username = b.str()
            if cflags & 0x40:
                b.data()
        if username == 'deny':
            self.connack(0x87 if level == 5 else 4)
            raise Close()
        self.connack(0)

    def on_publish(self, flags, body):
        b = Buf(body)
        topic = b.str()
        qos = (flags >> 1) & 3
        retain = bool(flags & 1)
        pid = b.u16() if qos > 0 else 0
        if self.version == 5:
            b.skip_props()
        payload = b.rest()
        if topic == '__test/close':
            raise Close()
        if qos == 0:
            route(topic, payload, 0, retain)
        elif qos == 1:
            route(topic, payload, 1, retain)
            self.send(b'\x40\x02' + pid.to_bytes(2, 'big'))
        else:
            self.qos2_in[pid] = (topic, payload, 2, retain)
            self.send(b'\x50\x02' + pid.to_bytes(2, 'big'))

    def on_pubrel(self, body):
        pid = int.from_bytes(body[0:2], 'big')
        item = self.qos2_in.pop(pid, None)
        if item:
            route(*item)
        self.send(b'\x70\x02' + body[0:2])

    def on_pubrec(self, body):
        self.send(b'\x62\x02' + body[0:2])

    def on_subscribe(self, body):
        b = Buf(body)
        mid = b.u16()
        if self.version == 5:
            b.skip_props()
        filters = []
        granted = []
        while b.i < len(b.d):
            f = b.str()
            q = b.u8() & 3
            self.subs[f] = q
            filters.append(f)
            granted.append(q)
        payload = mid.to_bytes(2, 'big')
        if self.version == 5:
            payload += b'\x00'
        payload += bytes(granted)
        self.send(b'\x90' + varint_encode(len(payload)) + payload)
        for f in filters:
            for topic, (p, q) in list(retained.items()):
                if topic_matches(f, topic):
                    self.deliver(topic, p, min(q, self.subs[f]), True)

    def on_unsubscribe(self, body):
        b = Buf(body)
        mid = b.u16()
        if self.version == 5:
            b.skip_props()
        codes = b''
        while b.i < len(b.d):
            f = b.str()
            self.subs.pop(f, None)
            codes += b'\x00'
        payload = mid.to_bytes(2, 'big')
        if self.version == 5:
            payload += b'\x00' + codes
        self.send(b'\xb0' + varint_encode(len(payload)) + payload)

    async def run(self):
        b0 = await read_u8(self.r)
        rl = await read_varint(self.r)
        body = await read_exact(self.r, rl)
        self.on_connect(b0 & 0x0F, body)
        while True:
            b0 = await read_u8(self.r)
            ptype = b0 >> 4
            flags = b0 & 0x0F
            rl = await read_varint(self.r)
            body = await read_exact(self.r, rl)
            if ptype == 3:
                self.on_publish(flags, body)
            elif ptype == 5:
                self.on_pubrec(body)
            elif ptype == 6:
                self.on_pubrel(body)
            elif ptype == 8:
                self.on_subscribe(body)
            elif ptype == 10:
                self.on_unsubscribe(body)
            elif ptype == 12:
                self.send(b'\xd0\x00')
            elif ptype == 14:
                self.clean_disconnect = True
                return


async def handle(reader, writer):
    c = Conn(reader, writer)
    conns.add(c)
    try:
        await c.run()
    except (EOFError, Close, ConnectionError, asyncio.IncompleteReadError):
        pass
    finally:
        conns.discard(c)
        if not c.clean_disconnect and c.will:
            route(*c.will)
        try:
            writer.close()
        except Exception:
            pass


async def main():
    server = await asyncio.start_server(handle, '127.0.0.1', PORT, reuse_address=True)
    print('READY', PORT, flush=True)
    async with server:
        await server.serve_forever()


if __name__ == '__main__':
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
