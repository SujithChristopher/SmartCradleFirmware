"""Test receiver for the StreamUDP firmware (protocol v1, see firmware/StreamUDP/protocol.h).

    uv run stream_rx.py 192.168.0.179            # live window (q to quit)
    uv run stream_rx.py 192.168.0.179 --headless --seconds 10 --save frame.jpg
"""

import argparse
import json
import socket
import struct
import time

MAGIC, VERSION = 0x4353, 1
T_HELLO, T_CHUNK, T_STATS = 1, 2, 3
BOARD_PORT = 5000
CHUNK_HDR = struct.Struct("<HBBIHHI")  # magic ver type frame_id chunk_idx chunk_count frame_len


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("board", help="board IP, or a broadcast address such as 192.168.0.255")
    ap.add_argument("--quality", type=int, default=60)
    ap.add_argument("--headless", action="store_true")
    ap.add_argument("--seconds", type=float, default=0, help="stop after N s (0 = run until q)")
    ap.add_argument("--save", help="write one complete JPEG here")
    a = ap.parse_args()

    if not a.headless:
        import cv2
        import numpy as np

    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
    s.bind(("0.0.0.0", 0))
    s.settimeout(0.05)
    hello = struct.pack("<HBBB3x", MAGIC, VERSION, T_HELLO, a.quality)
    print(f"listening on udp/{s.getsockname()[1]}, sending HELLO to {a.board}:{BOARD_PORT}")

    pending: dict[int, dict[int, bytes]] = {}
    shown = dropped = 0
    last_hello = 0.0
    t_end = time.time() + a.seconds if a.seconds else float("inf")
    while time.time() < t_end:
        if time.time() - last_hello > 0.5:
            s.sendto(hello, (a.board, BOARD_PORT))
            last_hello = time.time()
        try:
            d, src = s.recvfrom(2048)
        except socket.timeout:
            continue
        except ConnectionResetError:  # Windows: ICMP port-unreachable from an earlier send
            continue
        if len(d) < 4:
            continue
        magic, ver, typ = struct.unpack_from("<HBB", d)
        if magic != MAGIC or ver != VERSION:
            continue
        if typ == T_STATS:
            st = json.loads(d[4:])
            if a.headless: print(st)
            print(f"{src[0]} fps={st['fps']} kbps={st['kbps']} frame={st['frame_kb']}KB "
                  f"rssi={st['rssi']} enc={st['enc_ms']}ms tx={st['tx_ms']}ms fail={st['send_fail']} "
                  f"| shown={shown} dropped={dropped}")
            continue
        if typ != T_CHUNK or len(d) < CHUNK_HDR.size:
            continue
        _, _, _, fid, ci, cc, flen = CHUNK_HDR.unpack_from(d)
        parts = pending.setdefault(fid, {})
        parts[ci] = d[CHUNK_HDR.size:]
        if len(parts) == cc:
            jpg = b"".join(parts[i] for i in range(cc))
            del pending[fid]
            if len(jpg) != flen:
                dropped += 1
                continue
            shown += 1
            if a.save and shown == 30:
                open(a.save, "wb").write(jpg)
                print("saved", a.save)
            if not a.headless:
                img = cv2.imdecode(np.frombuffer(jpg, np.uint8), cv2.IMREAD_COLOR)
                if img is not None:
                    cv2.imshow("SmartCradle", img)
                if cv2.waitKey(1) & 0xFF == ord("q"):
                    break
        for k in [k for k in pending if k < fid - 3]:  # older frames will never complete
            del pending[k]
            dropped += 1
    print(f"frames shown={shown} dropped={dropped}")


if __name__ == "__main__":
    main()
