"""Exercise live changes and recovery with real HTTP and three virtual devices.

Usage: python -B live_switch_fixture.py realtime_test.exe
"""
import base64
import json
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import wave

from backend_fixture import Handler, INFO, PREFIX, RESET, TEST, TOKEN, UPDATE, ThreadingHTTPServer, hybrid_settings


class Live(Handler):
    def setup(self):
        super().setup()
        self.connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def reply(self, payload, status=200):
        server = self.server
        request = f"{self.command} {self.path}"
        if request == INFO and server.failure != "hybrid":
            payload["modelSlots"][2]["descriptor"]["parameters"].append("pitch")
        if request == UPDATE and status == 200:
            # Deliberately fail AFTER mutating Worker state. A fresh GET is
            # required to recover both the selected slot and its settings.
            slot = payload["modelSlotIndex"]
            if slot == 7 and server.previous_slot == 23:
                # RVC and each Beatrice engine have separate saved block lengths.
                server.settings["serverReadChunkSize"] = payload["serverReadChunkSize"] = 75
            server.previous_slot = slot
            if (server.failure == "partial" and not server.failed and payload["serverReadChunkSize"] == 60
                    or server.failure == "selection" and slot == 23
                    or server.failure == "fatal" and server.failed and slot == 7):
                server.failed = True
                return super().reply({"error": {"code": "write_failed"}}, 409)
        super().reply(payload, status)

    def do_POST(self):
        server = self.server
        if self.path == PREFIX + "acquire":
            server.acquired += 1
        if f"POST {self.path}" == RESET:
            # Ensure both 10 ms virtual sinks actually observe the mute, even
            # on machines where localhost completes in under one period.
            if server.sent:
                time.sleep(.035)
            with server.inference_lock:
                return super().do_GET()
        if f"POST {self.path}" == UPDATE and server.inference_lock.locked():
            server.errors.append("setting raced a cancelled inference")
        if f"POST {self.path}" != TEST:
            return super().do_GET()
        if not server.leased or self.headers.get("x-vcc-session") != TOKEN:
            return self.reply({}, 409)
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        pcm = base64.b64decode(body.pop("buffer"), validate=True)
        epoch = server.requests.count(RESET)
        seq = server.sequences.get(epoch, 0)
        server.sequences[epoch] = seq + 1
        warm = abs(struct.unpack_from("<h", pcm)[0]) < 1024
        expected = server.settings["serverReadChunkSize"] * 128
        if (body["stream_epoch"] != f"epoch-{epoch}" or body["sequence"] != seq
                or len(pcm) != 2 * (max(6144, expected) if warm and server.failure != "hybrid" else expected)):
            server.errors.append((body, len(pcm), expected))
            return self.reply({}, 400)
        if warm and server.settings["modelSlotIndex"] == 23:
            if (server.failure in ("warm", "fatal")
                    or server.failure == "engine" and server.settings["beatriceBackend"] == "beatrice-open"):
                server.failed = True
                return self.reply({"error": {"code": "model_unavailable"}}, 409)
        if not warm:
            server.sent += 1
            if server.sent == 15 and server.failure == "ok":
                with server.inference_lock:
                    time.sleep(.24)
        # Warm-up replies would exceed every permitted output peak.
        reply = struct.pack("<h", 30000 if warm else 4096) * (len(pcm) // 2)
        self.reply(dict(body, changedVoiceBase64=base64.b64encode(reply).decode()))


def exercise(executable, source, failure):
    with ThreadingHTTPServer(("127.0.0.1", 0), Live) as server:
        server.scenario = "model_beatrice_success"
        server.failure, server.failed = ("warm" if failure=="idle" else failure), False
        server.previous_slot = 7
        server.settings = dict(modelSlotIndex=7, gpu=0, tran=0, dstId=0, indexRatio=0., protect=.5,
                               f0Detector="rmvpe", beatriceBackend="beatrice", serverReadChunkSize=75)
        server.item = dict(slotIndex=23, voiceChangerType="BeatriceV2", revision="1"*64,
                           name="voice", modelFile="voice.zip")
        server.requests, server.errors, server.sequences = [], [], {}
        server.leased, server.acquired = False, 0
        server.sent, server.inference_lock = 0, threading.Lock()
        thread = threading.Thread(target=server.serve_forever, args=(.05,), daemon=True)
        thread.start()
        try:
            args = [executable, str(server.server_port), str(source), "15", "--exclusive",
                    "--live-slot", "23", "--live-backend", "beatrice", "--simulate-preset"]
            if failure == "hybrid":
                server.scenario = "hybrid_switch"
                server.settings = hybrid_settings()
                args = [executable, str(server.server_port), str(source), "15", "--exclusive", "--live-slot", "12"]
            if failure in ("ok", "engine"):
                args.extend(["--second-backend", "beatrice-open"])
            if failure == "idle":
                args.append("--idle-switch")
            if failure == "ok":
                args.append("--interrupt-switch")
            result = subprocess.run(args, capture_output=True, timeout=22,
                                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        finally:
            server.shutdown()
            thread.join()
        assert server.acquired == 1 and not server.leased and not server.errors, (failure, server.errors)
        assert server.failed == (failure not in ("ok", "hybrid")), (failure, result.stderr)
        *rows, summary = [json.loads(line) for line in result.stdout.splitlines()]
        if failure == "idle":
            assert result.returncode == 0 and summary["slot"] == 7 and summary["commandError"], summary
            assert not server.sent and not rows
            print("idle model restored after warm-up failure",flush=True)
            return
        assert summary["whileMutedPeak"] == 0, (failure, summary)
        if failure == "fatal":
            assert result.returncode == 2 and b"could not be restored" in result.stderr, result.stderr
            assert summary["muted"] and rows[-1]["phase"] == "resetting"
            print(failure, "stopped muted after failed recovery", flush=True)
            return
        assert result.returncode == 0, (failure, result.stderr, summary)
        assert summary["recordMatch"] and summary["whileMutedFrames"] > 0, summary
        if failure == "ok":
            assert summary["resetDiscarded"] == 1, summary
        states = {p["commandCount"]: p for p in rows if p["phase"] == "running"}
        last = 8 if failure in ("ok", "engine") else 7
        assert len(states) == last + 1, states
        assert (states[last]["slot"], states[last]["pitch"], states[last]["chunk"]) == (7, 0, 75), states
        errors = [index for index, p in states.items() if p["commandError"]]
        assert errors == {"ok": [], "hybrid": [], "partial": [1], "selection": [5], "warm": [5],
                          "engine": [6]}[failure], (failure, states)
        for index, p in states.items():
            assert p["passthrough"] == (index in (2, 4)), (failure, p)
            expected = .125 if index == 0 else .1875 if p["passthrough"] else .0625
            assert abs(summary["mainStages"][index] - expected) < .001, (failure, index, summary)
            expected = .03125 if index == 0 else .0625
            assert abs(summary["monitorStages"][index] - expected) < .001, (failure, index, summary)
            if failure == "hybrid":
                assert p["backend"] == "hybrid" and p["slot"] == (12 if index == 5 else 7)
                assert p["chunk"] == (75 if index in (0, 7) else 45)
                assert p["pitch"] == (1 if 1 <= index <= 4 else 0)
            elif index in (1, 2, 3, 4) or index == 5 and failure in ("warm", "selection"):
                assert p["slot"] == 7 and p["backend"] == "legacy"
                assert (p["pitch"], p["chunk"]) == ((0, 75) if failure == "partial" else (1, 60))
            elif index in (5, 6) and index < last-1:
                assert p["slot"] == 23 and p["speaker"] == 1 and p["pitch"] == 5
                opened = index == 6 and failure == "ok"
                assert p["backend"] == ("beatrice-open" if opened else "beatrice")
                assert p["chunk"] == (60 if opened else 30)
        print(failure, "commands", last, "recovered", errors, flush=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        source = Path(directory) / "source.wav"
        with wave.open(str(source), "wb") as wav:
            wav.setparams((1, 2, 48000, 0, "NONE", ""))
            wav.writeframes(struct.pack("<h", 24576)*48000)
        for case in ("hybrid", "idle", "ok", "partial", "selection", "warm", "engine", "fatal"):
            exercise(str(Path(sys.argv[1]).resolve()), source, case)
