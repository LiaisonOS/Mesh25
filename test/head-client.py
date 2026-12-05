#!/usr/bin/env python3
#
# head-client.py - bench client for the Mesh25 remote-head protocol (phase 1).
# Pure stdlib WebSocket client: connects, sends the hello, prints every event
# the station pushes (welcome, snapshot, lines, roster, busy) until Ctrl+C.
# Author : Sylvain Deguire (VA2OPS)
#
# Usage:  ./head-client.py <station-ip> <token> [port]
#
import base64, hashlib, json, os, socket, struct, sys

PROTO = 1

def ws_connect(host, port):
    s = socket.create_connection((host, port), timeout=10)
    key = base64.b64encode(os.urandom(16)).decode()
    s.sendall((f"GET / HTTP/1.1\r\nHost: {host}:{port}\r\nUpgrade: websocket\r\n"
               f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\n"
               f"Sec-WebSocket-Version: 13\r\n\r\n").encode())
    resp = b""
    while b"\r\n\r\n" not in resp:
        chunk = s.recv(4096)
        if not chunk:
            sys.exit("station closed during the handshake")
        resp += chunk
    if b" 101 " not in resp.split(b"\r\n", 1)[0]:
        sys.exit("not a WebSocket? " + resp.split(b"\r\n", 1)[0].decode(errors="replace"))
    want = base64.b64encode(hashlib.sha1(
        (key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest())
    if want not in resp:
        sys.exit("bad WebSocket accept key")
    s.settimeout(None)      # a mesh is quiet most of the time: wait forever
    return s

def send_frame(s, op, data=b""):
    mask = os.urandom(4)                       # clients MUST mask (RFC 6455)
    head = bytes([0x80 | op])
    n = len(data)
    if n < 126:            head += bytes([0x80 | n])
    elif n < 65536:        head += bytes([0x80 | 126]) + struct.pack(">H", n)
    else:                  head += bytes([0x80 | 127]) + struct.pack(">Q", n)
    s.sendall(head + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(data)))

def send_text(s, text):
    send_frame(s, 0x1, text.encode())

def recv_exact(s, n):
    buf = b""
    while len(buf) < n:
        chunk = s.recv(n - len(buf))
        if not chunk:
            raise ConnectionError("station closed the connection")
        buf += chunk
    return buf

def recv_text(s):
    # Reassembles fragmented messages: Qt splits a big frame (a snapshot full
    # of history) into a first text frame with FIN=0 plus continuations.
    buf, in_text = b"", False
    while True:
        b1, b2 = recv_exact(s, 2)
        fin, op, ln = b1 & 0x80, b1 & 0x0F, b2 & 0x7F
        if ln == 126: ln = struct.unpack(">H", recv_exact(s, 2))[0]
        elif ln == 127: ln = struct.unpack(">Q", recv_exact(s, 8))[0]
        payload = recv_exact(s, ln) if ln else b""
        if op == 0x8:  raise ConnectionError("closed: " + payload[2:].decode(errors="replace"))
        if op == 0x9:  send_frame(s, 0xA, payload); continue     # ping -> pong
        if op == 0xA:  continue                                   # a pong, ignore
        if op == 0x1:  buf, in_text = payload, True               # text (maybe partial)
        elif op == 0x0 and in_text: buf += payload                # continuation
        else: continue                                            # binary etc.: skip
        if fin and in_text:
            return buf.decode(errors="replace")

def show(obj):
    t = obj.get("t", "?")
    if t == "welcome":
        print(f"\033[1;32mCONNECTED to {obj.get('call')} ({obj.get('grid')}), "
              f"protocol {obj.get('proto')}\033[0m")
    elif t == "refuse":
        print(f"\033[1;31mREFUSED ({obj.get('why')}): {obj.get('say')}\033[0m")
    elif t == "snapshot":
        st = obj.get("stations", [])
        print(f"\033[1;33mSNAPSHOT: {len(st)} station(s) on the roster\033[0m")
        for o in st:
            print(f"   {o.get('call'):<10} {o.get('grid','')} "
                  f"{'(reported)' if o.get('reported') else ''}")
        for ch in obj.get("channels", []):
            lines = ch.get("lines", [])
            print(f"   room {ch.get('display')}: {len(lines)} line(s) of history")
    elif t == "line":
        who = obj.get("who", "")
        tag = "SYS" if obj.get("system") else (who + (" (me)" if obj.get("mine") else ""))
        print(f"line  [{obj.get('chan')}] {tag}: {obj.get('text')}")
    elif t == "roster":
        calls = ", ".join(o.get("call", "?") for o in obj.get("stations", []))
        print(f"roster: {calls or '(empty)'}")
    elif t == "busy":
        print(f"busy : frequency {obj.get('state')} - {obj.get('waiting')} line(s) waiting")
    else:
        print(f"{t:<5}: {json.dumps(obj, ensure_ascii=False)}")

def main():
    if len(sys.argv) < 3:
        sys.exit("usage: head-client.py <station-ip> <token> [port]")
    host, token = sys.argv[1], sys.argv[2]
    port = int(sys.argv[3]) if len(sys.argv) > 3 else 25250
    s = ws_connect(host, port)
    send_text(s, json.dumps({"t": "hello", "role": "head", "app": "bench",
                             "ver": "0.1", "proto": PROTO, "token": token}))
    print(f"hello sent to {host}:{port} - watching (Ctrl+C to stop)")
    try:
        while True:
            show(json.loads(recv_text(s)))
    except KeyboardInterrupt:
        print("\nbye")
    except ConnectionError as e:
        print(f"\033[1;31m{e}\033[0m")

if __name__ == "__main__":
    main()
