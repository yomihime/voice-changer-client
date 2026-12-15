"""Synthetic loopback Host for WinHTTP PCM negotiation, framing and cancellation."""
import base64
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import time
import wave

from backend_fixture import Handler, ThreadingHTTPServer, RESET, TEST, TOKEN, hybrid_settings


def read_message(stream, opcode):
    data = bytearray()
    while True:
        header = stream.read(2)
        if not header:
            return None
        first, second = header
        assert first & 0x7f == opcode and second & 128
        size = second & 127
        if size in (126, 127):
            size = int.from_bytes(stream.read(2 if size == 126 else 8), "big")
        assert size + len(data) <= 480064
        mask = stream.read(4)
        data.extend(byte ^ mask[i % 4] for i, byte in enumerate(stream.read(size)))
        if first & 128:
            return bytes(data)
        opcode = 0


def frame(opcode, payload, final=True):
    n = len(payload)
    length = bytes([n]) if n < 126 else struct.pack("!BH", 126, n) if n <= 65535 else struct.pack("!BQ", 127, n)
    return bytes([opcode | (128 if final else 0)]) + length + payload


def upgrade(handler):
    handler.close_connection = True
    assert handler.headers["Upgrade"].lower() == "websocket"
    key = handler.headers["Sec-WebSocket-Key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
    handler.send_response(101)
    handler.send_header("Upgrade", "websocket")
    handler.send_header("Connection", "Upgrade")
    handler.send_header("Sec-WebSocket-Accept", base64.b64encode(hashlib.sha1(key.encode()).digest()).decode())
    handler.end_headers()


class Binary(Handler):
    def reply(self, payload, status=200):
        if self.path == "/api/v1/status":
            payload["audio_session"].update(binary_pcm=True, busy=True, transport="pcm-v1",
                                            metrics={"link_rtf": 0.5, "server_rtf": 0.25, "unknown": 1})
        elif f"POST {self.path}" == RESET:
            if self.server.http:
                assert "X-VCC-Transport" not in self.headers
            else:
                assert self.headers.get("X-VCC-Transport") == "pcm-v1"
                payload.update(stream_epoch=f"{self.server.requests.count(RESET):032x}",
                               config_revision=0 if self.server.scenario == "bad_revision" else 123)
        return super().reply(payload, status)

    def do_GET(self):
        if self.path != "/api/v1/audio":
            return super().do_GET()
        assert "X-VCC-Session" not in self.headers
        upgrade(self)
        mode = self.server.scenario
        reset = self.server.requests.count(RESET)
        epoch = f"{reset:032x}"
        hello = json.loads(read_message(self.rfile, 1))
        assert self.server.leased and hello == dict(token=TOKEN, stream_epoch=epoch, config_revision=123)
        if mode == "bad_ack":
            self.wfile.write(frame(1, b'{"ready":false}'))
            return
        if mode == "timeout":
            time.sleep(5)
            return
        self.wfile.write(frame(1, b'{"ready":true}'))
        if mode in ("live", "hybrid_live"):
            return self.live(reset, epoch)
        for seq in range(1, 3 if mode == "ok" and reset == 1 else 2):
            data = read_message(self.rfile, 2)
            expected = struct.pack("<6h", -32768, -16384, 0, 0, 16384, 32767)
            if reset > 1:
                expected = b"\xff\x7f" * 240000
            assert data[:36] == b"VCP1" + epoch.encode() and data[64:] == expected
            assert struct.unpack_from("<III", data, 36) == (123, seq, len(expected) // 2)
            assert struct.unpack_from("<4f", data, 48) == (-1, -1, -1, -1)
            self.server.blocks += 1
            if mode == "stop_audio":
                time.sleep(3)
                return
            if mode == "reply_closed":
                self.wfile.write(frame(8, struct.pack("!H", 1000)))
                return
            pcm = struct.pack("<6h", 32767, 16384, 0, 0, -16384, -32768) if reset == 1 else b"\x00\x80" * 240000
            if mode == "reply_echo":
                pcm = expected
            if mode in ("official", "reply_short"):
                pcm = pcm[:6]
            count = len(pcm) // 2 + int(mode == "reply_size")
            rtf = float("nan") if mode == "reply_bad_metric" else 0.25
            reply = bytearray(data[:44] + struct.pack("<I4f", count, 50, 1, 2, rtf) + pcm)
            if mode in ("reply_epoch", "reply_revision", "reply_sequence"):
                reply[{"reply_epoch": 4, "reply_revision": 36, "reply_sequence": 40}[mode]] ^= 1
            if mode == "reply_huge":
                reply.extend(bytes(480064))
            self.wfile.write(frame(2, reply[:18], False) + frame(0, reply[18:]))

    def live(self, reset, epoch):
        seq = 0
        frames = self.server.settings["serverReadChunkSize"] * 128
        while (packet := read_message(self.rfile, 2)) is not None:
            seq += 1
            assert packet[:48] == struct.pack("<4s32sIII", b"VCP1", epoch.encode(), 123, seq, frames)
            rtt, main, monitor, dropped = struct.unpack_from("<4f", packet, 48)
            assert (rtt == -1 if seq == 1 else rtt > 0)
            if reset > 1:
                assert main >= 0 and monitor >= 0 and dropped >= 0
            if reset == 2 and seq == 3:
                time.sleep(0.45)  # Manual reset while the old response is still in flight.
            pcm = struct.pack("<h", 16384 if reset < 3 else 4096) * frames
            self.wfile.write(frame(2, packet[:48] + struct.pack("<4f", 50, 1, 2, 0.25) + pcm))


def exercise_live(server, realtime, cli, hybrid=False):
    server.scenario, server.requests, server.leased = "hybrid_live" if hybrid else "live", [], False
    server.settings = dict(hybrid_settings(), serverReadChunkSize=45) if hybrid else {"serverReadChunkSize": 75}
    env = dict(os.environ, VCC_AUDIO_TRANSPORT="")
    port = str(server.server_port)
    probe = json.loads(subprocess.check_output([cli, "probe", "--port", port], env=env, timeout=10))
    assert probe["audio_session"] == dict(busy=True, transport="pcm-v1", binary_pcm=True,
                                          metrics={"link_rtf": 0.5, "server_rtf": 0.25})
    assert not probe["busy"] and not server.leased
    assert probe["backend"] == ("hybrid" if hybrid else "legacy")
    with tempfile.TemporaryDirectory() as directory:
        src = Path(directory) / "clock.wav"
        with wave.open(str(src), "wb") as wav:
            wav.setparams((1, 2, 48000, 0, "NONE", ""))
            wav.writeframes(struct.pack("<h", 1234) * 48000)
        output = subprocess.check_output([realtime, port, str(src), "3", "--exclusive", "--reset"],
                                         env=env, timeout=15)
        *reports, summary = map(json.loads, output.splitlines())
        last = reports[-1]
        assert last["transport"] == "pcm-v1" and last["serverRtf"] == 0.25
        assert last["hostQueueMs"] == 2 and last["workerQueueMs"] == 1
        assert last["serverProcessingMs"] == 50 and last["linkRtf"] == last["rtt"] * 48 / probe["blockFrames"]
        assert summary["resetVerified"] and summary["resetInFlight"]
        assert 0.12 <= summary["afterResetMainPeak"] <= 0.13
        assert not server.leased and server.requests.count(RESET) == 3 and TEST not in server.requests


def main(exe, realtime, cli):
    with ThreadingHTTPServer(("127.0.0.1", 0), Binary) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()

        def run(mode, reason="ok", http=False):
            server.scenario, server.http, server.requests, server.leased, server.blocks = mode, http, [], False, 0
            env = dict(os.environ, VCC_AUDIO_TRANSPORT="http" if http else "")
            res = subprocess.run([exe, str(server.server_port), mode, reason],
                                 capture_output=True, env=env, timeout=12)
            assert res.returncode == 0, (mode, res.stderr)
            assert not server.leased
            assert server.requests.count(TEST) == (3 if http else 0)
            if not http:
                assert server.blocks == (3 if mode == "ok" else 0 if mode in ("timeout", "bad_ack", "bad_revision") else 1)

        try:
            run("ok")
            run("ok", http=True)
            run("official")
            run("bad_revision", "Invalid PCM stream")
            run("bad_ack", "not ready")
            for field in ("epoch", "revision", "sequence"):
                run("reply_" + field, "Stale VCC")
            run("reply_short", "frame count")
            run("reply_echo", "passThrough")
            run("reply_size", "Invalid mono")
            run("reply_bad_metric", "metric")
            run("reply_huge", "too large")
            run("reply_closed", "closed")
            run("stop_audio")
            run("timeout", "timed out")
            exercise_live(server, realtime, cli)
            exercise_live(server, realtime, cli, hybrid=True)
        finally:
            server.shutdown()
            thread.join()


if __name__ == "__main__":
    main(*sys.argv[1:])
