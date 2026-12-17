"""Run simulated capture and dual playback against a private, delayed PCM server.

Usage: python -B lag_fixture.py realtime_test.exe [--soak SECONDS]
"""
import argparse
import base64
import json
import socket
import struct
import subprocess
import tempfile
import threading
import time
import wave
from pathlib import Path

from backend_fixture import Handler, RESET, TEST, TOKEN, ThreadingHTTPServer


class Delayed(Handler):
    def setup(self):
        super().setup()
        self.connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def do_POST(self):
        host = self.server
        if f"POST {self.path}" == RESET and host.serial:
            # A cancelled HTTP request can still be executing on the Worker.
            # Its reset and conversion share the same audio lock.
            with host.audio_lock:
                if host.requests.count(RESET) >= 2:
                    time.sleep(.25)  # capture must remain live during automatic recovery
                return super().do_GET()
        if f"POST {self.path}" != TEST:
            return super().do_GET()
        if not host.leased or self.headers.get("x-vcc-session") != TOKEN:
            return self.reply({}, 409)
        packet = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        samples = base64.b64decode(packet.pop("buffer"), validate=True)
        epoch = host.requests.count(RESET)
        sequence = host.sequences.get(epoch, 0)
        if (packet["stream_epoch"] != f"epoch-{epoch}" or packet["sequence"] != sequence
                or len(samples) != host.frames * 2):
            host.errors.append((epoch, sequence, packet, len(samples)))
            return self.reply({}, 400)
        host.sequences[epoch] = sequence + 1
        if epoch > 1:
            # One counter value per device callback. No duplicate blocks,
            # including across cancellation. Only resets may skip input.
            first = struct.unpack_from("<h", samples)[0]
            if host.previous is not None and first and host.previous[1]:
                previous_epoch, value = host.previous
                delta = (first - value) % 6000
                callbacks = host.frames // 480
                if delta < callbacks or delta > 600 or (previous_epoch == epoch and delta != callbacks):
                    host.errors.append((epoch, sequence, previous_epoch, delta))
            host.previous = epoch, first
            host.sent += 1
            if host.restart and host.sent == 3:
                # A new Worker appears while the session is trying to
                # recover from this slow request. Never reuse its old epoch.
                host.scenario = "changed_worker"
            delay = host.delay(host.sent)
            with host.audio_lock:
                time.sleep(delay)
        # The warm-up and pre-reset streams are loud. After a reset, any
        # audible pre-reset response or queued audio violates the peak bound.
        value = 30000 if epoch == 1 else 16384 if epoch == 2 else 4096
        if epoch == 2 and not any(samples):
            value = 0
        pcm = struct.pack("<h", value) * host.frames
        self.reply(dict(packet, changedVoiceBase64=base64.b64encode(pcm).decode()))


def exercise(executable, source, name, seconds, limit, delay, *options):
    with ThreadingHTTPServer(("127.0.0.1", 0), Delayed) as host:
        host.scenario = "ok"
        host.restart = name == "worker-restart"
        host.frames = 9600
        if name.startswith("open-"):
            host.scenario = "model_beatrice_only"
            host.frames = 7680
            host.settings = dict(modelSlotIndex=23, gpu=-1, tran=0, dstId=0, indexRatio=0.0, protect=0.5,
                                 f0Detector="rmvpe", beatriceBackend="beatrice-open", serverReadChunkSize=60)
            host.item = dict(slotIndex=23, voiceChangerType="BeatriceV2", revision="1"*64,
                             name="voice", modelFile="voice.zip")
        host.audio_lock = threading.Lock()
        host.serial = name in ("soak", "clear", "open-clear")
        host.requests, host.errors, host.sequences = [], [], {}
        host.leased, host.previous, host.sent, host.delay = False, None, 0, delay
        thread = threading.Thread(target=host.serve_forever, args=(0.05,), daemon=True)
        thread.start()
        try:
            cmd = [executable, str(host.server_port), str(source), str(seconds),
                   "--exclusive", "--limit-ms", str(limit), *options]
            # Stream diagnostics to a temporary file so the soak runner does
            # not retain a growing buffer of per-callback samples in memory.
            with tempfile.TemporaryFile() as log:
                result = subprocess.run(cmd, stdout=log, stderr=subprocess.PIPE, timeout=seconds + 15,
                                        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
                assert not host.errors, (name, host.errors)
                if host.restart:
                    assert result.returncode == 2 and b"Worker" in result.stderr, (name, result.stderr)
                    assert not host.leased and host.sent == 3 and host.requests.count(RESET) == 2, name
                    log.seek(0)
                    rows = [json.loads(line) for line in log]
                    assert rows[-1] == {"muted": True, "whileMutedPeak": 0}, (name, rows[-1])
                    assert rows[-2]["phase"] == "resetting" and not any(r.get("passthrough") for r in rows)
                    return
                assert result.returncode == 0, (name, result.returncode, result.stderr)
                assert not host.leased, (name, "lease not released")
                log.seek(0)
                summary = inspect(name, log, seconds, limit, host.frames / 48)
            assert host.requests.count(RESET) == 2 + summary["resetCount"], name
            assert host.sequences[1] == 1 and host.sequences[2] >= 2, name
        finally:
            host.shutdown()
            thread.join()


def inspect(name, log, seconds, limit, block_ms):
    summary = None
    peak_rtf = peak_queue = completed = 0
    overloaded = False
    fast = 0
    for line in log:
        p = json.loads(line)
        if "phase" not in p:
            summary = p
            continue
        if p["phase"] != "running":
            continue
        peak_rtf = max(peak_rtf, p["rtf"])
        peak_queue = max(peak_queue, p["input"] / 48)
        overloaded |= p["overloaded"]
        if not p["inFlight"] and p["blocks"] > completed and p["rtt"] > 0:
            completed = p["blocks"]
            assert abs(p["rtf"] - p["rtt"] / block_ms) < 0.01, (name, p)
            fast = fast + 1 if p["rtf"] < 1 else 0
    assert summary and summary["blocks"] >= seconds * 2, (name, summary)
    print(json.dumps(dict(case=name, seconds=seconds, peakRtf=peak_rtf,
                          peakInputMs=peak_queue, overloaded=overloaded, **summary)), flush=True)
    assert fast >= 2, (name, "did not resume normal speed", fast)
    assert summary["mainPeak"] < 0.51 and summary["monitorPeak"] < 0.13, name
    automatic = summary["autoResets"]
    if name in ("spike", "catchup", "disabled", "speech", "slow"):
        assert summary["resetCount"] == automatic == 0, name
        assert summary["limitMs"] == (3000 if name == "disabled" else limit), name
        assert summary["inputDropped"] == 0, name
        assert summary["dropped"] == summary["resetDiscarded"] == 0, name
        if name == "slow":
            assert overloaded and peak_queue > limit, name
        else:
            assert peak_rtf >= 2 and peak_queue >= 350, name
        if name == "speech":
            assert peak_queue > limit and peak_rtf > 4, name
    elif name in ("manual", "open-manual"):
        assert summary["resetVerified"] and not automatic, name
    else:
        assert summary["limitMs"] == limit, name
        assert 1 <= automatic == summary["resetCount"] <= seconds // 2 + 1, name
        assert summary["whileMutedFrames"] == summary["resetDiscarded"] == 0, name
    if summary["resetCount"]:
        assert (automatic or summary["resetCleared"]) and summary["whileMutedPeak"] == 0, name
        assert summary["afterResetBlocks"] >= 2, name
        assert 0.12 <= summary["afterResetMainPeak"] <= 0.13, name
        assert 0.03 <= summary["afterResetMonitorPeak"] <= 0.033, name
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable")
    parser.add_argument("--soak", type=int)
    args = parser.parse_args()
    if args.soak is not None and not 10 <= args.soak <= 3600:
        parser.error("--soak must be between 10 and 3600 seconds")
    with tempfile.TemporaryDirectory() as directory:
        src = Path(directory) / "clock.wav"
        with wave.open(str(src), "wb") as wav:
            wav.setparams((1, 2, 48000, 0, "NONE", ""))
            wav.writeframes(b"".join(struct.pack("<h", 1024 + i) * 480 for i in range(6000)))

        def run(*params):
            source = src
            if params[0] in ("clear", "open-clear", "soak", "worker-restart"):
                # Initial speech followed by a real pause around the stall.
                source = Path(directory) / "pause.wav"
                with wave.open(str(source), "wb") as wav:
                    wav.setparams((1, 2, 48000, 0, "NONE", ""))
                    wav.writeframes(b"".join(struct.pack("<h", 1024 + i if i < 16 else 0) * 480
                                             for i in range(6000)))
            exercise(str(Path(args.executable).resolve()), source, *params)

        if args.soak:
            # Leave a recovery window even when the test ends mid-cycle.
            deadline = time.monotonic() + args.soak - 4
            run("soak", args.soak, 600, lambda n: 0.98 if n % 50 == 3 and time.monotonic() < deadline else 0.025)
            return
        run("spike", 3, 900, lambda n: 0.424 if n == 3 else 0.025)
        run("catchup", 3, 600, lambda n: 0.424 if n == 3 else 0.025)
        run("speech", 4, 450, lambda n: 1.05 if n == 3 else 0.025)
        run("clear", 4, 450, lambda n: 1.05 if n == 3 else 0.025)
        run("disabled", 4, 450, lambda n: 1.05 if n == 3 else 0.025, "--no-auto")
        run("manual", 3, 1200, lambda n: 0.45 if n == 3 else 0.025, "--reset")
        run("open-manual", 3, 1200, lambda n: 0.45 if n == 3 else 0.025, "--reset")
        run("open-clear", 4, 450, lambda n: 1.05 if n == 3 else 0.025)
        run("slow", 6, 600, lambda n: 0.34 if n <= 8 else 0.025)
        run("worker-restart", 3, 450, lambda n: 1.05 if n == 3 else 0.025)


if __name__ == "__main__":
    main()
