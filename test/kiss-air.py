#!/usr/bin/env python3
#
# kiss-air.py - one fake radio band on the bench: a KISS-over-TCP hub.
# Every byte a connected station transmits is heard by every OTHER station
# on the same port, like RF. Run one hub per band; point Mesh25 at it with
# --kiss kiss://localhost:<port>.  No radios, no Direwolf.
# Author : Sylvain Deguire (VA2OPS)
#
# Usage:  ./kiss-air.py 8101        (band "V")
#         ./kiss-air.py 8102        (band "U", in another terminal)
#
import selectors, socket, sys, time

def main():
    if len(sys.argv) != 2:
        sys.exit("usage: kiss-air.py <port>")
    port = int(sys.argv[1])
    sel = selectors.DefaultSelector()
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", port))
    srv.listen()
    srv.setblocking(False)
    sel.register(srv, selectors.EVENT_READ)
    stations = {}            # socket -> address string
    print(f"band up on 127.0.0.1:{port} - stations transmit, every other one hears")
    while True:
        for key, _ in sel.select():
            s = key.fileobj
            if s is srv:
                c, addr = srv.accept()
                c.setblocking(False)
                sel.register(c, selectors.EVENT_READ)
                stations[c] = f"{addr[0]}:{addr[1]}"
                print(f"[{time.strftime('%H:%M:%S')}] + station {stations[c]} "
                      f"({len(stations)} on this band)")
                continue
            try:
                data = s.recv(65536)
            except ConnectionError:
                data = b""
            if not data:
                print(f"[{time.strftime('%H:%M:%S')}] - station {stations.pop(s, '?')} left")
                sel.unregister(s)
                s.close()
                continue
            # On the air: everyone else hears it (the sender never hears itself).
            for other in list(stations):
                if other is s:
                    continue
                try:
                    other.sendall(data)
                except OSError:
                    pass     # its close will be noticed on its own event
            print(f"[{time.strftime('%H:%M:%S')}]   {stations[s]} transmitted "
                  f"{len(data)} bytes -> {len(stations) - 1} station(s)")

if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\nband closed")
