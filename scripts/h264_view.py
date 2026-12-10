"""SPIKE viewer for firmware/StreamH264: UDP H.264 -> WebSocket -> browser (WebCodecs).

    uv run h264_view.py 192.168.0.179 [--save out.h264] [--port 8090]
    then open http://localhost:8090 in Edge or Chrome (same engine as the Tauri app's WebView2).

The relay reassembles access units from UDP chunks. When a frame is lost it stops forwarding,
asks the board for an IDR (KEYREQ) and resumes at the next IDR, so the decoder never sees a
broken reference chain. --save writes the received stream as Annex B for ffprobe/ffplay.
"""

import argparse
import asyncio
import json
import socket
import struct
import time
from pathlib import Path

from aiohttp import web

MAGIC, VERSION = 0x4353, 1
T_HELLO, T_STATS, T_H264, T_KEYREQ = 1, 3, 4, 5
BOARD_PORT = 5000
CHUNK_HDR = struct.Struct("<HBBIHHI")  # magic ver type frame_id chunk_idx chunk_count frame_len
HELLO = struct.pack("<HBB4x", MAGIC, VERSION, T_HELLO)
KEYREQ = struct.pack("<HBB4x", MAGIC, VERSION, T_KEYREQ)
PAGE = Path(__file__).with_name("h264_view.html")


def is_idr(au: bytes) -> bool:
    """True if the access unit contains an IDR slice (NAL type 5)."""
    i = 0
    while (i := au.find(b"\x00\x00\x01", i)) >= 0 and i + 3 < len(au):
        if au[i + 3] & 0x1F == 5:
            return True
        i += 3
    return False


class Relay(asyncio.DatagramProtocol):
    def __init__(self, board: str, save: str | None):
        self.board = board
        self.clients: set[web.WebSocketResponse] = set()
        self.pending: dict[int, dict[int, bytes]] = {}
        self.last_fid = -1
        self.synced = False
        self.last_keyreq = 0.0
        self.save = open(save, "wb") if save else None
        self.stats = {"rx_frames": 0, "lost": 0, "keyreq": 0}

    def connection_made(self, transport):
        self.transport = transport

    def keyreq(self):
        if time.time() - self.last_keyreq > 0.3:
            self.transport.sendto(KEYREQ, (self.board, BOARD_PORT))
            self.last_keyreq = time.time()
            self.stats["keyreq"] += 1

    def datagram_received(self, d: bytes, addr):
        if len(d) < 4:
            return
        magic, ver, typ = struct.unpack_from("<HBB", d)
        if magic != MAGIC or ver != VERSION:
            return
        if typ == T_STATS:
            board = json.loads(d[4:])
            board.update(self.stats)
            self.broadcast(json.dumps(board))
            return
        if typ != T_H264 or len(d) < CHUNK_HDR.size:
            return
        _, _, _, fid, idx, count, flen = CHUNK_HDR.unpack_from(d)
        parts = self.pending.setdefault(fid, {})
        parts[idx] = d[CHUNK_HDR.size:]
        if len(parts) < count:
            # Anything older than the frame being received now will never complete.
            for old in [f for f in self.pending if f < fid - 2]:
                del self.pending[old]
            return
        au = b"".join(parts[i] for i in range(count))
        del self.pending[fid]
        for old in [f for f in self.pending if f < fid]:
            del self.pending[old]
        if len(au) != flen:
            return
        self.stats["rx_frames"] += 1
        idr = is_idr(au)
        if self.last_fid >= 0 and fid != self.last_fid + 1:
            self.stats["lost"] += fid - self.last_fid - 1
            self.synced = False
        self.last_fid = fid
        if idr:
            self.synced = True
        if not self.synced:
            self.keyreq()
            return
        if self.save:
            self.save.write(au)
        self.broadcast(struct.pack("<BI", 1 if idr else 0, fid) + au)

    def broadcast(self, msg):
        for ws in list(self.clients):
            if isinstance(msg, str):
                asyncio.ensure_future(ws.send_str(msg))
            else:
                asyncio.ensure_future(ws.send_bytes(msg))


async def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("board", help="board IP")
    ap.add_argument("--port", type=int, default=8090, help="local web page port")
    ap.add_argument("--save", help="also write the received stream (Annex B) here")
    a = ap.parse_args()

    loop = asyncio.get_running_loop()
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 << 20)
    sock.bind(("0.0.0.0", 0))
    transport, relay = await loop.create_datagram_endpoint(lambda: Relay(a.board, a.save), sock=sock)

    async def hello_loop():
        while True:
            transport.sendto(HELLO, (a.board, BOARD_PORT))
            await asyncio.sleep(0.5)

    async def page(_):
        return web.FileResponse(PAGE)

    async def ws_handler(request):
        ws = web.WebSocketResponse()
        await ws.prepare(request)
        relay.clients.add(ws)
        relay.synced = False  # new page: start it at an IDR
        relay.keyreq()
        try:
            async for _ in ws:
                pass
        finally:
            relay.clients.discard(ws)
        return ws

    app = web.Application()
    app.router.add_get("/", page)
    app.router.add_get("/ws", ws_handler)
    runner = web.AppRunner(app)
    await runner.setup()
    await web.TCPSite(runner, "127.0.0.1", a.port).start()
    print(f"relaying {a.board}:{BOARD_PORT} -> open http://localhost:{a.port}")
    await hello_loop()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
