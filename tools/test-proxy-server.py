#!/usr/bin/env python3
"""Minimal SOCKS5 (RFC 1928/1929) and HTTP CONNECT proxy for scripts/test-proxy.sh.

usage: test-proxy-server.py socks5|http PORT [USER PASS]

Deliberately strict: it rejects a wrong method, a wrong password or a
malformed request, so the client is tested against the protocol rather than
against a forgiving peer. Every accepted tunnel is logged to stdout.
"""
import asyncio
import base64
import socket
import struct
import sys


async def pipe(reader, writer):
    try:
        while True:
            data = await reader.read(65536)
            if not data:
                break
            writer.write(data)
            await writer.drain()
    except (ConnectionError, asyncio.CancelledError):
        pass
    finally:
        try:
            writer.close()
        except Exception:
            pass


async def tunnel(client_reader, client_writer, host, port, first=b""):
    remote_reader, remote_writer = await asyncio.open_connection(host, port)
    if first:
        remote_writer.write(first)
    await asyncio.gather(pipe(client_reader, remote_writer), pipe(remote_reader, client_writer))


def make_socks(user, password):
    async def handle(reader, writer):
        try:
            ver, n = await reader.readexactly(2)
            methods = await reader.readexactly(n)
            assert ver == 5
            want = 2 if user is not None else 0
            if want not in methods:
                writer.write(b"\x05\xff")
                await writer.drain()
                writer.close()
                print("socks5: no acceptable method", methods.hex(), flush=True)
                return
            writer.write(bytes([5, want]))
            await writer.drain()
            if want == 2:
                v = (await reader.readexactly(1))[0]
                assert v == 1
                ul = (await reader.readexactly(1))[0]
                u = await reader.readexactly(ul)
                pl = (await reader.readexactly(1))[0]
                p = await reader.readexactly(pl)
                if u.decode() != user or p.decode() != password:
                    writer.write(b"\x01\x01")
                    await writer.drain()
                    writer.close()
                    print("socks5: bad credentials", flush=True)
                    return
                writer.write(b"\x01\x00")
                await writer.drain()
            ver, cmd, _, atyp = await reader.readexactly(4)
            assert ver == 5 and cmd == 1
            if atyp == 1:
                host = socket.inet_ntoa(await reader.readexactly(4))
            elif atyp == 3:
                host = (await reader.readexactly((await reader.readexactly(1))[0])).decode()
            else:
                raise ValueError("atyp %d" % atyp)
            port = struct.unpack(">H", await reader.readexactly(2))[0]
            print("socks5%s: CONNECT %s:%d" % (" (auth)" if want == 2 else "", host, port), flush=True)
            writer.write(b"\x05\x00\x00\x01\x00\x00\x00\x00\x00\x00")
            await writer.drain()
            await tunnel(reader, writer, host, port)
        except Exception as e:  # noqa
            print("socks5 error:", repr(e), flush=True)
            writer.close()
    return handle


def make_http(user, password):
    async def handle(reader, writer):
        try:
            head = await reader.readuntil(b"\r\n\r\n")
            lines = head.decode("latin1").split("\r\n")
            method, target, _ = lines[0].split(" ")
            assert method == "CONNECT"
            if user is not None:
                expected = "Basic " + base64.b64encode(("%s:%s" % (user, password)).encode()).decode()
                auth = [l.split(":", 1)[1].strip() for l in lines[1:] if l.lower().startswith("proxy-authorization:")]
                if auth != [expected]:
                    writer.write(b"HTTP/1.1 407 Proxy Authentication Required\r\nContent-Length: 0\r\n\r\n")
                    await writer.drain()
                    writer.close()
                    print("http: bad credentials", flush=True)
                    return
            host, port = target.rsplit(":", 1)
            print("http%s: CONNECT %s" % (" (auth)" if user is not None else "", target), flush=True)
            writer.write(b"HTTP/1.1 200 Connection established\r\nProxy-Agent: test\r\n\r\n")
            await writer.drain()
            await tunnel(reader, writer, host, int(port))
        except Exception as e:  # noqa
            print("http error:", repr(e), flush=True)
            writer.close()
    return handle


async def main():
    kind, port = sys.argv[1], int(sys.argv[2])
    user = sys.argv[3] if len(sys.argv) > 3 else None
    password = sys.argv[4] if len(sys.argv) > 4 else None
    handler = make_socks(user, password) if kind == "socks5" else make_http(user, password)
    server = await asyncio.start_server(handler, "127.0.0.1", port)
    print("%s proxy listening on %d" % (kind, port), flush=True)
    async with server:
        await server.serve_forever()


asyncio.run(main())
