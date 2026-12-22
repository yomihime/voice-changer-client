"""Offline WAV session, no miniaudio hardware backend or external service."""
import base64
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import wave

from backend_fixture import Handler, ThreadingHTTPServer, RESET, TEST, PROBE, TOKEN, UPDATE, hybrid_settings


class AudioHandler(Handler):
    def do_POST(self):
        if f"POST {self.path}" != TEST:
            return super().do_GET()
        if not self.server.leased or self.headers.get("x-vcc-session") != TOKEN:
            return self.reply({}, 409)
        self.server.requests.append(TEST)
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        epoch = self.server.requests.count(RESET)
        blocks = self.server.blocks[epoch - 1]
        if body["stream_epoch"] != f"epoch-{epoch}" or body["sequence"] != len(blocks):
            return self.reply({}, 400)
        samples = base64.b64decode(body.pop("buffer"), validate=True)
        blocks.append(samples)
        if self.server.scenario == "interrupt" and epoch == 2 and len(blocks) == 2:
            return self.reply({"error": {"code": "stale_session"}}, 409)
        # Warm-up response is deliberately loud and must never reach the file.
        pcm = struct.pack("<h", 30000 if epoch == 1 else 2048) * (len(samples) // 2)
        self.reply(dict(body, changedVoiceBase64=base64.b64encode(pcm).decode()))


def main(exe):
    with tempfile.TemporaryDirectory() as directory, ThreadingHTTPServer(("127.0.0.1", 0), AudioHandler) as server:
        src = Path(directory) / "入力 1.wav"
        dst = Path(directory) / "音声 2.wav"
        partial = dst.with_suffix(".wav.part")
        with wave.open(str(src), "wb") as wav:
            wav.setparams((2, 2, 44100, 0, "NONE", ""))
            wav.writeframes(struct.pack("<hh", 4096, 4096) * 12000)
        cmd = [exe, "convert", "--port", str(server.server_port), "--in", str(src), "--out", str(dst)]
        server.scenario = "ok"
        server.leased = False
        server.requests = []
        server.blocks = [[], []]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()

        def run(argv, expected):
            result = subprocess.run(argv, capture_output=True, timeout=15,
                                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            assert result.returncode == expected, (result.stdout, result.stderr)
            assert not server.leased
            return json.loads(result.stdout.splitlines()[-1])

        try:
            for limit in ("0", "299", "3001", "600ms"):
                invalid = [exe, "live", "--port", str(server.server_port), "--input", "dummy",
                           "--output", "dummy", "--exclusive", "--limit-ms", limit]
                assert "error" in run(invalid, 1)
            assert server.requests == []
            run(cmd, 1)  # must acknowledge single-writer limitation
            cmd.append("--exclusive")
            dst.write_bytes(b"keep")
            run(cmd, 1)
            assert dst.read_bytes() == b"keep"
            dst.unlink()
            partial.write_bytes(b"keep")
            run(cmd, 1)
            assert partial.read_bytes() == b"keep"
            partial.unlink()
            good = src.read_bytes()
            invalid_float = good[:20] + struct.pack("<H", 3) + good[22:]
            invalid_ext = good[:20] + struct.pack("<H", 65534) + good[22:]
            for invalid in (good[:-2], good[:44], b"x" * 60, invalid_float, invalid_ext):
                src.write_bytes(invalid)
                run(cmd, 1)
                assert not dst.exists() and not partial.exists()
            src.write_bytes(good)
            assert server.requests == []
            speed = run([exe, "benchmark", "--exclusive", "--port", str(server.server_port)], 0)
            assert speed["blocks"] == 40 and speed["blockMs"] == 200
            assert 0 < speed["p50Ms"] <= speed["p95Ms"] <= speed["maxMs"]
            assert len(server.blocks[1]) == 40 and all(any(buf) for buf in server.blocks[1])
            assert UPDATE not in server.requests and not dst.exists()
            server.requests.clear()
            server.blocks = [[], []]
            server.scenario = "interrupt"
            failure = run([exe, "benchmark", "--exclusive", "--port", str(server.server_port)], 1)
            assert "stale_session" in failure["error"] and "p95Ms" not in failure
            assert len(server.blocks[1]) == 2
            server.scenario = "ok"
            server.requests.clear()
            server.blocks = [[], []]
            report = run(cmd, 0)
            assert report["phase"] == "complete" and report["blocks"] == 5
            assert report["transport"] == "http" and report["linkRtf"] == report["rtf"]
            assert report["serverRtf"] is None and report["workerQueueMs"] is None
            assert abs(report["inputFrames"] - 12000 * 48000 / 44100) < 3
            assert len(server.blocks[0]) == 1 and len(server.blocks[1]) == 5
            assert any(server.blocks[1][0]) and not any(server.blocks[1][-1])
            with wave.open(str(dst), "rb") as wav:
                assert wav.getparams()[:4] == (1, 2, 48000, 48000)
                assert wav.readframes(48000) == struct.pack("<h", 2048) * 48000
            dst.unlink()
            server.scenario = "interrupt"
            server.requests.clear()
            server.blocks = [[], []]
            assert "stale_session" in run(cmd, 1)["error"]
            assert not dst.exists() and not partial.exists()
            assert server.requests.count(RESET) == 2
            assert server.requests.count(TEST) == 3
            assert run([exe, "probe", "--port", str(server.server_port)], 0)["ready"]
            assert server.requests[-2:] == PROBE
            # Production command line against a private mock. No user presets
            # or device streams are opened by any of the library commands.
            def command(mode, *args, expected=0):
                return run([exe, mode, "--port", str(server.server_port), "--exclusive", *args], expected)

            server.scenario = "hybrid_session"
            server.settings = hybrid_settings()
            server.settings["indexScope"] = "auto"
            for chunk in (45, 75):
                server.blocks = [[], []]
                server.requests.clear()
                scope = "short" if chunk == 45 else "full"
                result = command("tune", "--pitch", "-5", "--speaker", "1", "--index-rate", "0.4",
                                 "--index-scope", scope,
                                 "--protect", "0.25", "--rms-mix", "0.35", "--chunk", str(chunk))
                assert result["ready"] and result["backend"] == "hybrid" and result["device"] == "cuda:0"
                assert result["version"] == "v2.2"
                assert result["speaker"] == 1 and result["pitch"] == -5 and result["indexRatio"] == 0.4
                assert result["indexScope"] == scope and server.settings["indexScope"] == scope
                assert result["protect"] == 0.25 and result["rmsMixRate"] == 0.35
                assert result["blockFrames"] == chunk * 128
                assert run(cmd, 0)["phase"] == "complete"
                assert len(server.blocks[0]) == 1 and server.blocks[1]
                assert all(len(b) == chunk * 128 * 2 for phase in server.blocks for b in phase)
                dst.unlink()
            for case in ("failure", "new_epoch", "missing_counter", "bad_epoch"):
                server.scenario = "hybrid_" + case
                server.requests.clear()
                server.blocks = [[], []]
                assert "Hybrid inference" in run(cmd, 1)["error"]
                assert not dst.exists() and not partial.exists()
            server.scenario = "hybrid_session"
            picked = command("select", "--slot", "12")
            assert picked["version"] == "v2" and "speaker" not in picked and "indexRatio" not in picked
            server.requests.clear()
            for arg in ("--speaker", "--index-rate", "--protect"):
                assert "error" in command("tune", "--pitch", "2", arg, "0", expected=1)
            assert UPDATE not in server.requests
            server.scenario = "model_beatrice_success"
            server.settings = dict(modelSlotIndex=7, gpu=0, tran=0, dstId=0, indexRatio=0.0, protect=0.5,
                                   f0Detector="rmvpe", serverReadChunkSize=75)
            server.item = None
            server.requests.clear()
            archive = Path(directory) / "voice.zip"
            archive.write_bytes(b"PK-mock-archive")
            server.assets = {"model": (archive.name, archive.read_bytes())}
            for bad in (["--pitch", "-25"], ["--speaker", "-1"], ["--chunk", "0"]):
                assert "error" in command("tune", *bad, expected=1)
            assert not server.requests
            imported = command("import", "--target", "23", "--model", str(archive))
            assert imported["slot"] == 7 and imported["created"]["family"] == "BeatriceV2"
            picked = command("select", "--slot", "23")
            assert picked["backend"] == "beatrice" and picked["speakerCount"] == 2
            tuned = command("tune", "--pitch", "-12", "--speaker", "1", "--chunk", "15")
            assert tuned["pitch"] == -12 and tuned["speaker"] == 1 and tuned["blockFrames"] == 1920
            server.blocks = [[], []]
            server.requests.clear()
            converted = run(cmd, 0)
            assert converted["phase"] == "complete" and converted["server"]["backend"] == "beatrice"
            assert converted["server"]["speaker"] == 1 and dst.exists()
            assert "error" in command("select", "--slot", "23", "--backend", "beatrice-open", expected=1)
            server.settings["beatriceBackend"] = "beatrice"
            opened = command("select", "--slot", "23", "--backend", "beatrice-open")
            assert opened["experimental"] and opened["backend"] == opened["beatriceBackend"] == "beatrice-open"
            assert opened["blockFrames"] == 7680 and opened["speaker"] == 1 and opened["pitch"] == -12
            assert "error" in command("select", "--slot", "7", "--backend", "beatrice-open", expected=1)
            tuned = command("tune", "--pitch", "4", "--speaker", "0", "--chunk", "30")
            assert tuned["pitch"] == 4 and tuned["speaker"] == 0 and tuned["blockFrames"] == 3840
            dst.unlink()
            server.blocks = [[], []]
            server.requests.clear()
            converted = run(cmd, 0)
            assert converted["server"]["experimental"] and converted["server"]["speaker"] == 0
            assert converted["phase"] == "complete" and converted["server"]["backend"] == "beatrice-open"
            dll = command("select", "--slot", "23", "--backend", "beatrice")
            assert not dll["experimental"] and dll["backend"] == "beatrice"
            assert command("select", "--slot", "7")["backend"] == "legacy"
            del server.settings["beatriceBackend"]
            server.scenario = "model_int8_success"
            server.settings["serverReadChunkSize"] = 75
            server.item = None
            with wave.open(str(src), "wb") as wav:
                wav.setparams((1, 2, 16000, 0, "NONE", ""))
                wav.writeframes(struct.pack("<h", 2048) * 48000)
            server.assets = {"calibration": ("calibration.wav", src.read_bytes())}
            created = command("quantize", "--source", "7", "--target", "23", "--calibration", str(src))
            assert created["created"]["precision"] == "int8" and created["slot"] == 7
            assert command("select", "--slot", "23")["precision"] == "int8"
            print("WAV session, conversion, warmup, resampling, collision and failure cleanup passed")
        finally:
            server.shutdown()
            thread.join()


if __name__ == "__main__":
    main(sys.argv[1])
