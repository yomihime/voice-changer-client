"""Concurrent production CLI processes on a simulated Hybrid or VCC Host."""
import base64
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import time
from urllib.parse import parse_qs
import wave

from backend_fixture import Handler, ThreadingHTTPServer, INFO, PREFIX, RESET, STATUS, TEST, UPDATE, hybrid_settings
from binary_fixture import frame, read_message, upgrade


TIERS = ("cuda-all", "cuda-all-e", "cuda-all-d", "cuda-all-f", "cuda-all-g")


MIX = "mix-g1e-c-g0d"
CARDS = [dict(id=0, name="GPU One"), dict(id=1, name="GPU Two")]


class Shared(Handler):
    # Reuse the catalog and telemetry from the single-client backend fixture.
    def reply(self, payload, status=200):
        host = self.server
        state = host.leases.get(self.token)
        slot = state["slot"] if state else host.active_slot if host.mode=="plan-runtime-exclusive" else 7
        device = ("cpu" if host.mode == "cpu" else "cuda:0") if host.legacy else "CPU"
        if host.mode.startswith("plan"):
            profile = state["profile"] if state else host.base
            device = "CUDA" if profile in TIERS else {"cpu": "CPU", "cuda-f0": "CPU+CUDA",
                      "cuda-vec": "CUDA+CPU", MIX: "CUDA+CPU"}[profile]
        if host.mode in ("cuda_vec", "unconfirmed", "multi") or host.mode.startswith("live"):
            device = "CUDA+CPU"
        if "model" in payload:
            payload["model"].update(device=device, slot=slot)
            if host.mode.startswith("official"):
                payload["model"]["backend"] = "official"
                if host.mode == "official-standalone":
                    payload["engines"][0]["engine_id"] = "rvc-official"
            session = payload["audio_session"]
            session.update(binary_pcm=True, busy=bool(host.leases))
            if host.mode.startswith("plan"):
                session.update(shared_switch=True, load=dict(cpu_percent=18.2, gpu_percent=None,
                                                            memory_free_mib=-1, vram_free_mib=6480))
            if host.mode == "multi" or host.mode.startswith("live"):
                session.update(shared_switch=True)
            if host.mode != "old":
                session.update(shared_capacity=host.capacity, shared_active=len(host.leases))
            if host.mode == "malformed":
                session["shared_active"] = "0"
        elif "pipelineInfo" in payload:
            pipeline = payload["pipelineInfo"]
            pipeline["device"] = device
            if host.mode.startswith("plan"):
                stages = "GGG" if profile in TIERS else {"cpu": "CCC", "cuda-vec": "GCG", "cuda-f0": "CGC", MIX: "GCG"}[profile]
                pipeline["requested"] = {key: "CUDA" if code == "G" else "CPU"
                                         for key, code in zip(("vec", "f0", "rvc"), stages)}
                if host.mode == "plan-conflict" and state:
                    pipeline["requested"]["f0"] = "CPU"
                pipeline.update(profile=profile, parallelMode="threads", sharedSwitch=True,
                                inference=dict(version=1, policy="333", cuda=True, defaultProfile="cpu",
                                               profiles=["cpu", "cuda-all", "cuda-f0", "cuda-vec", "ort"],
                                               sharedProfiles=["cpu", "cuda-all", "cuda-f0", "cuda-vec"],
                                               warmProfiles=["cpu", "cuda-f0"]))
                if host.mode != "plan-old":
                    for key in ("profiles", "sharedProfiles"):
                        pipeline["inference"][key].extend(TIERS[1:])
                if profile == MIX or host.mode == "plan-exclusive":
                    pipeline["inference"].update(cudaDevices=CARDS, stageOptions=dict(
                        vec=["c", "g0a", "g0e", "g1a", "g1e"], f0=["c", "g0a", "g0f", "g0g"],
                        rvc=["c", "g0a", "g0d"]))
                    levels = dict(zip(TIERS, ("aaa", "eaa", "ead", "efd", "egd"))).get(profile, "aaa")
                    pipeline["stages"] = {key: dict(device=value, precision=level, **(
                        {"deviceId": 0} if value == "CUDA" else {}))
                        for (key, value), level in zip(pipeline["requested"].items(), levels)}
                if profile == MIX:
                    pipeline["stages"] = dict(vec=dict(device="CUDA", deviceId=1, precision="e"),
                                              f0=dict(device="CPU", precision="a"),
                                              rvc=dict(device="CUDA", deviceId=0, precision="d"))
                    if host.mode == "plan-wrong-gpu":
                        pipeline["stages"]["vec"]["deviceId"] = 0
                    if host.mode == "plan-wrong-precision":
                        pipeline["stages"]["rvc"]["precision"] = "a"
                    if host.mode == "plan-missing-stage":
                        del pipeline["stages"]["f0"]["precision"]
                    if host.mode == "plan-unsupported":
                        pipeline["inference"]["stageOptions"]["vec"].remove("g1e")
                if host.mode == "plan-failed" and state["resets"]:
                    pipeline["ready"] = False
                    payload["backendError"] = "inference_failed"
                    pipeline["inference"]["sharedProfiles"] = []
            if host.mode == "cuda_vec":
                pipeline.update(profile="cuda-vec", parallelMode="threads")
            if host.mode == "multi" or host.mode.startswith("live"):
                pipeline.update(profile="cuda-vec", parallelMode="threads", sharedSwitch=True,
                                switchState=state.get("switch", "") if state else "")
            if host.mode.startswith("live_profile"):
                # Both routes report CUDA+CPU. Changing only the decoder placement
                # during tuning, switching or recovery must keep both outputs muted.
                pipeline.update(profile=state["profile"], inference=dict(version=1, policy="333", cuda=True,
                    profiles=["cuda-vec", "cuda-vec-only"], sharedProfiles=["cuda-vec", "cuda-vec-only"],
                    warmProfiles=["cuda-vec"], defaultProfile="cuda-vec"))
            payload["modelSlotIndex"] = slot
            active = payload["modelSlots"][2]
            if host.mode.startswith("plan-runtime"):
                active["runtimes"] = ["torch", "rtx", "ort", "ov"]
                pref = state["runtime"] if state else host.preference
                effective = ("ov" if profile == "cpu" else "ort" if slot == 12 else "torch") if pref == "auto" else pref
                if effective == "rtx":
                    pipeline["accelerator"] = "tensorrt-rtx"
                if host.mode == "plan-runtime-ignored":
                    effective = "ort"
                pipeline["inference"].update(runtimes=active["runtimes"], sharedRuntimes=["ort", "ov"],
                    cudaDevices=[dict(id=0, name="RTX", rtx=True)],
                    cudaRuntimes=["torch", "rtx", "ort"], runtimePreference=pref, runtime=effective,
                    autoQuality=host.auto_quality)
                if getattr(host, "tier_result", None):
                    pipeline["inference"].update(sharedRuntimes=["torch","rtx"], liveProfiles=TIERS)
                    if host.window_case:
                        pipeline["inference"]["liveWindow"] = True
                        payload["clientCapabilities"].update(hybridContext=True, hybridLongContext=True,
                                                             hybridWideWindows=True, hybridMultiBlockFade=True)
                if slot == -1:
                    pipeline.update(ready=False, profile="")
                    pipeline["inference"].update(defaultProfile=profile, runtime="", profiles=["cuda-all","cpu"])
            if not host.mode.startswith(("live", "plan-runtime")):
                active["slotIndex"] = slot
            if host.mode.startswith("plan-runtime"):
                payload["modelSlots"][3]["runtimes"] = ["ort","ov"]
            if host.legacy:
                if host.mode.startswith("official"):
                    pipeline["backend"] = "official"
                payload.update(rvcBackend=pipeline["backend"], gpu=1 if host.mode == "wrong_gpu" else 0,
                               f0Detector="rmvpe_onnx" if host.mode == "official-bad-detector" else "rmvpe")
                if host.mode == "official-no-index":
                    active["indexFile"] = ""
                payload["clientCapabilities"]["modelFormats"] = {"RVC": ["pth", "onnx"]}
                active.update(modelFile="voice.pth", isONNX=False, descriptor=dict(
                    family="RVC", format="pth", backends=["legacy", "official"], version="v2",
                    parameters=["pitch", "detector", "index", "protect"]))
                if host.mode == "onnx":
                    active.update(modelFile="voice.onnx", isONNX=True)
                    active["descriptor"]["format"] = "onnx"
            # Exclusive reads of /info do not carry the shared-session header.
            if not state and host.mode == "plan-runtime-exclusive" and getattr(host, "window_case", 0) and host.leases:
                payload.update(next(iter(host.leases.values()))["settings"])
            if state:
                payload.update(state["settings"])
                epoch = "model-" + self.token[-4:]
                if host.mode == "live_stale" and state.get("switch") == "ok":
                    epoch = "replaced"
                runtime = payload["hostRuntimeInfo"]
                runtime.update(metricsEpoch=epoch, failureCount=0)
                pipeline.update(inferenceMetricsEpoch="legacy-" + epoch if host.legacy else epoch,
                                inferenceFailureCount=0)
                if state["resets"] == 2:
                    if host.mode == "host_failure":
                        runtime["failureCount"] += 1
                    if host.mode == "inference_failure":
                        pipeline["inferenceFailureCount"] += 1
                    if host.mode == "reload":
                        pipeline["inferenceMetricsEpoch"] = "reloaded"
            if getattr(host, "reshape_settings", None):
                payload.update(host.reshape_settings)
                payload["clientCapabilities"].update(hybridWindow=True, hybridContext=True,
                    hybridLongContext=True, hybridWideWindows=True, hybridMultiBlockFade=True)
                payload["hostRuntimeInfo"]["metricsEpoch"] = host.reshape_epoch
                pipeline.update(inferenceMetricsEpoch=host.reshape_epoch, inferenceFailureCount=0)
        return super().reply(payload, status)

    def do_GET(self):
        host = self.server
        request = f"{self.command} {self.path}"
        self.token = self.headers.get("X-VCC-Session")
        host.requests.append((request, self.token))
        if self.path == PREFIX + "acquire":
            assert json.loads(self.rfile.read(int(self.headers["Content-Length"]))) == {}
            assert self.token is None
            profile = self.headers.get("X-VCC-Profile")
            runtime = self.headers.get("X-VCC-Runtime")
            if host.mode in ("plan-exclusive", "plan-runtime-exclusive"):
                assert not self.headers.get("X-VCC-Mode") and profile is None
                profile = host.base
                if host.mode == "plan-runtime-exclusive":
                    assert runtime is None
                    runtime = host.preference
            else:
                assert self.headers.get("X-VCC-Mode") == "shared-v1"
                if host.mode.startswith("plan-runtime"):
                    assert runtime == host.expected_runtime
                else:
                    assert runtime is None
            if host.mode == "plan-ignored":
                assert profile == "cuda-all"
                profile = host.base
            elif host.mode == "plan-wrong-tier":
                assert profile == "cuda-all-d"
                profile = "cuda-all-e"
            elif host.mode == "plan-denied":
                assert profile == "ort"
                return self.reply({"error": {"code": "shared_profile"}}, 409)
            elif host.mode.startswith("live_profile"):
                assert profile == "cuda-vec"
            elif not host.mode.startswith("plan"):
                assert not profile
            assert self.headers["X-VCC-Instance"] == "fixture" and self.headers["X-VCC-Generation"] == "1"
            if host.mode == "full":
                return self.reply({"error": {"code": "shared_capacity"}}, 409)
            requested = self.headers.get("X-VCC-Slot")
            if host.mode == "queued":
                # The current slot waits behind another client's cold decoder load.
                assert requested is None
                time.sleep(3.5)
            slot = 7 if requested is None or host.mode == "wrong_slot" else int(requested)
            if host.mode == "plan-runtime-exclusive":
                slot = host.active_slot
            with host.lock:
                host.slots.append(requested)
                host.acquired += 1
                token = f"{host.acquired:064x}"
                host.leases[token] = dict(settings={}, resets=0, slot=slot, profile=profile, runtime=runtime)
            result = {"token": token}
            if host.mode not in ("ignored", "plan-exclusive", "plan-runtime-exclusive"):
                result["mode"] = "shared-v1"
            return self.reply(result)
        if request in (STATUS, INFO):
            assert self.token in host.leases or (not self.token and
                (request == STATUS or host.mode in ("probe", "plan-exclusive", "plan-runtime-exclusive")))
            return self.edit(request, "edit_session" if host.legacy else "hybrid_session")
        if host.mode in ("plan-exclusive", "plan-runtime-exclusive") and self.path == "/api/v1/audio":
            assert not self.token and len(host.leases) == 1
            self.token = next(iter(host.leases))
        state = host.leases[self.token]
        if self.path == "/api/v1/audio":
            upgrade(self)
            epoch = state["epoch"]
            assert json.loads(read_message(self.rfile, 1)) == dict(token=self.token, stream_epoch=epoch, config_revision=1)
            self.wfile.write(frame(1, b'{"ready":true}'))
            seq = 0
            while (packet := read_message(self.rfile, 2)) is not None:
                seq += 1
                count = (len(packet) - 64) // 2
                assert packet[:48] == struct.pack("<4s32sIII", b"VCP1", epoch.encode(), 1, seq, count)
                self.wfile.write(frame(2, packet[:48] + struct.pack("<4f", 50, 1, 2, .25) + self.audio(state, count)))
            return
        body = self.rfile.read(int(self.headers["Content-Length"]))
        if self.path == PREFIX + "live_profile":
            payload = json.loads(body)
            assert payload["stream_epoch"] == state["epoch"] and state["resets"] == 2
            assert payload["profile"] == "cuda-all-f" and len(payload["request_id"]) == 32
            assert payload == state.setdefault("submitted", payload)
            step = host.polls
            host.polls += 1
            if not step:
                time.sleep(.5)  # an inline request would stall two 200 ms audio blocks
                assert host.progress >= 1
            phase = "preparing" if step == 0 else "ready" if step == 1 else host.tier_result
            if host.window_case:
                assert payload["window"] == dict(chunk=host.window_case, extra=15360, fade=2880)
                if step == 2 and host.window_case != 75:
                    assert state["provisional"] == 1
                if phase == "ok":
                    state["settings"].update(serverReadChunkSize=host.window_case,
                                              extraConvertSize=15360, crossFadeOverlapSize=2880)
            if phase == "ok":
                state["profile"] = payload["profile"]
                if host.mode == "plan-runtime-exclusive":
                    host.base = state["profile"]
            if phase == "stale":
                payload["request_id"] = "0" * 32
                phase = "failed"
            return self.reply(dict(payload, state=phase, activeProfile=state["profile"],
                                   stage="warm" if not step else "switch", done=1, total=2))
        if self.path == PREFIX + "release":
            del host.leases[self.token]
            return self.reply({"released": True})
        if request == UPDATE:
            form = parse_qs(body.decode())
            key = form["key"][0]
            if host.mode == "plan-runtime-exclusive":
                assert not state["resets"]
                if getattr(host, "reshape_settings", None):
                    host.reshape_writes.append((key, form["val"][0]))
                    if key == "hybridWindow":
                        host.reshape_epoch = "rebuilt"
                        host.reshape_settings.update(serverReadChunkSize=60, extraConvertSize=240000)
                    else:
                        assert key == "tran"
                        host.reshape_settings["tran"] = 16
                        if host.reshape_drift:
                            host.reshape_epoch = "unexpected"
                    return self.edit(INFO, "hybrid_session")
                expected = host.expected_form
                assert body.decode() == (expected.pop(0) if isinstance(expected, list) else expected)
                if key == "hybridProfile":
                    pref, profile = form["val"][0].split(":")
                    host.base = state["profile"] = profile
                    host.auto_quality = False
                elif key == "modelSlotIndex":
                    pref, *pin, new_slot = form["val"][0].split(":")
                    host.active_slot = state["slot"] = int(new_slot)
                    if pin == ["recommended"]:
                        host.base = state["profile"] = host.restored_tier
                        host.auto_quality = host.restored_auto
                    elif pin:
                        host.base = state["profile"] = pin[0]
                        host.auto_quality = False
                    if host.return_profile is not None:
                        host.base = state["profile"] = host.return_profile
                else:
                    assert key == "hybridRuntime"
                    pref = form["val"][0]
                host.preference = state["runtime"] = pref
                if isinstance(expected, list) and expected:
                    # Slot was replaced before the caller received the failure.
                    return self.reply({"error": {"code": "model_update_failed"}}, 409)
                return self.edit(INFO, "hybrid_session")
            if key == "hybridProfile":
                assert host.mode == "plan-exclusive" and not state["resets"]
                host.base = state["profile"] = form["val"][0]
                return self.edit(INFO, "hybrid_session")
            if key == "modelSlotIndex" and host.mode.startswith("live"):
                slot = int(form["val"][0])
                assert slot in (7, 12) and state["switch"] != "pending"
                if host.mode == "live_reject":
                    return self.reply({"error": {"code": "shared_memory"}}, 409)
                if host.mode.startswith("live_profile"):
                    state["profile"] = "cuda-vec-only"
                    if host.mode == "live_profile_restore":
                        return self.reply({"error": {"code": "shared_memory"}}, 409)
                state.update(slot=slot, switch="pending")
                return self.edit(INFO, "hybrid_session")
            assert key in ("tran", "dstId", "indexRatio", "protect", "rmsMixRate")
            if host.legacy:
                assert key in ("tran", "indexRatio", "protect")
            state["settings"][key] = type(host.settings[key])(form["val"][0])
            if host.mode == "live_profile_tune":
                state["profile"] = "cuda-vec-only"
            return self.edit(INFO, "edit_session" if host.legacy else "hybrid_session")
        if request == RESET:
            state["resets"] += 1
            state["epoch"] = f"{self.token[-24:]}{state['resets']:08x}"
            # All clients must own a distinct lease before the first can finish.
            host.barrier.wait(8)
            return self.reply(dict(stream_epoch=state["epoch"], config_revision=1))
        assert request == TEST
        payload = json.loads(body)
        assert payload["stream_epoch"] == state["epoch"]
        count = len(base64.b64decode(payload.pop("buffer"))) // 2
        if host.mode.startswith("plan"):
            payload.update(processing_ms=40.5, worker_queue_ms=3, server_rtf=.2025)
        self.reply(dict(payload, changedVoiceBase64=base64.b64encode(self.audio(state, count)).decode()))

    do_POST = do_GET

    def audio(self, state, count):
        host = self.server
        if getattr(host, "window_case", 0) and host.polls == 2 and count != 9600:
            assert count == host.window_case * 128
            state["provisional"] = state.get("provisional", 0) + 1
            if host.tier_result == "failed":
                return bytes(count * 2)
        else:
            assert count == state["settings"].get("serverReadChunkSize", 75) * 128
        if getattr(self.server, "polls", 0) == 1:
            self.server.progress += 1
        if self.server.mode.startswith("live"):
            if state.setdefault("switch", "") == "pending":
                if self.server.mode == "live_fail":
                    state.update(switch="failed", slot=7)
                    return bytes(19200)
                state["switch"] = "ok"
            return struct.pack("<h", state["slot"] * 1024) * 9600
        return struct.pack("<h", state["settings"].get("tran", 1) * 1024) * count


def main(cli, realtime):
    with tempfile.TemporaryDirectory() as directory, ThreadingHTTPServer(("127.0.0.1", 0), Shared) as host:
        src = Path(directory) / "input.wav"
        with wave.open(str(src), "wb") as wav:
            wav.setparams((1, 2, 48000, 0, "NONE", ""))
            wav.writeframes(struct.pack("<h", 320) * 9600)
        host.leases, host.requests, host.acquired, host.settings = {}, [], 0, hybrid_settings()
        host.legacy, host.capacity, host.slots = False, 2, []
        host.lock, host.barrier = threading.Lock(), threading.Barrier(2)
        thread = threading.Thread(target=host.serve_forever, daemon=True)
        thread.start()

        def run(mode, *args, code=1, transport=""):
            cmd = [cli, mode, "--port", str(host.server_port), *args]
            res = subprocess.run(cmd, env=dict(os.environ, VCC_AUDIO_TRANSPORT=transport),
                                 timeout=15, capture_output=True)
            assert res.returncode == code, (res.stdout, res.stderr)
            return json.loads(res.stdout.splitlines()[-1])

        def worker(pitch, transport, slot, profile=None):
            dst = src.with_name(f"{host.legacy}-{pitch}-{profile}.wav")
            options = [] if slot is None else ["--slot", str(slot)]
            if profile:
                options += ["--profile", profile]
            if not host.legacy:
                options += ["--speaker", "1", "--rms-mix", "0.5"]
            result = run("convert", "--shared", "--in", src, "--out", dst, "--pitch", str(pitch),
                         *options, "--index-rate", "0.4", "--protect", "0.25",
                         code=0, transport=transport)
            assert result["phase"] == "complete" and result["transport"] == (transport or "pcm-v1")
            model = result["server"]
            if profile:
                assert model["profile"] == profile and model["inference"]["policy"] == "333"
                assert model["load"] == {"cpu_percent": 18.2, "vram_free_mib": 6480}
                assert result["serverProcessingMs"] == (40.5 if transport else 50)
                assert result["workerQueueMs"] == (3 if transport else 1)
                assert abs(result["serverRtf"] - (.2025 if transport else .25)) < .00001
            assert model["mode"] == "shared-v1" and not model["modelManagement"]
            assert model["slot"] == (7 if slot is None else slot) and model["pitch"] == pitch
            if host.legacy:
                assert model["backend"] == "legacy" and model["format"] == "pth"
            else:
                assert model["speaker"] == 1 and model["rmsMixRate"] == .5
            assert model["indexRatio"] == .4 and model["protect"] == .25
            with wave.open(str(dst), "rb") as wav:
                assert wav.getnframes() == 38400
                assert wav.readframes(38400) == struct.pack("<h", pitch * 1024) * 38400

        try:
            dst = src.with_name("rejected.wav")
            files = ["--in", src, "--out", dst]
            for mode in ("live", "select", "import", "quantize", "tune"):
                assert "error" in run(mode, "--shared")
            for options in (["--exclusive", "--shared"], ["--exclusive", "--pitch", "1"],
                            ["--shared", "--chunk", "75"], ["--exclusive", "--slot", "7"],
                            ["--shared", "--slot", "-1"], ["--shared", "--slot", "500"],
                            ["--shared", "--profile", "unknown"], ["--exclusive", "--profile", "cuda:0"]):
                assert "error" in run("convert", *files, *options)
            for invalid in ("mix-g16a-c-c", "mix-g01a-c-c", "mix-g1g-c-c", "mix-g0a-g0d-c",
                            "mix-o-o-g0e", "mix-c-c-c-extra", "mix-c-c-", "mix-c-c"):
                assert "Invalid Hybrid profile" in run("convert", *files, "--shared", "--profile", invalid)["error"]
            for invalid in ("cuda", "ort:cpu", "auto&val=ov", "torch\r\nX-Other: value"):
                assert "Invalid Hybrid runtime" in run("convert", *files, "--shared", "--runtime", invalid)["error"]
            assert not host.requests
            for host.mode in ("old", "malformed"):
                assert "unavailable" in run("convert", *files, "--shared")["error"]
            host.mode = "shared"
            for host.capacity in (0, 6, "2", 2.5):
                assert "unavailable" in run("convert", *files, "--shared")["error"]
            host.capacity = 2
            assert host.acquired == 0
            host.mode = "full"
            assert "shared_capacity" in run("convert", *files, "--shared")["error"]
            host.mode = "ignored"
            assert "did not confirm" in run("convert", *files, "--shared")["error"]
            assert host.acquired == 1 and not host.leases
            assert host.requests[-1][0] == "POST " + PREFIX + "release"
            assert not any(request in (INFO, UPDATE, RESET) for request, _ in host.requests)
            assert not dst.exists() and not dst.with_suffix(".wav.part").exists()
            host.mode = "probe"
            session = run("probe", code=0)["audio_session"]
            assert session["shared_capacity"] == 2 and session["shared_active"] == 0
            host.mode = "wrong_slot"
            host.requests.clear()
            assert "model changed" in run("convert", *files, "--shared", "--slot", "0", "--pitch", "1")["error"]
            assert not host.leases and not any(req in (UPDATE, RESET) for req, _ in host.requests)
            host.mode = "queued"
            host.barrier = threading.Barrier(1)
            host.requests.clear()
            worker(6, "", None)
            assert not host.leases and host.requests.count(("POST " + PREFIX + "acquire", None)) == 1
            host.mode = "cuda_vec"
            assert "current slot" in run("convert", *files, "--shared", "--slot", "0")["error"]
            worker(8, "", 7)
            host.mode = "multi"
            worker(9, "", 0)
            for host.mode, transport in (("live", ""), ("live_fail", "http"), ("live_reject", ""),
                                         ("live_stale", "http"), ("live_profile_switch", "http"),
                                         ("live_profile_restore", ""), ("live_profile_tune", "")):
                route = ["--profile", "cuda-vec"] if host.mode.startswith("live_profile") else []
                result = subprocess.run([realtime, str(host.server_port), src, "12", "--shared",
                                         "--slot", "7", "--live-slot", "12", *route, *(["--dry"] if transport else [])],
                                        env=dict(os.environ, VCC_AUDIO_TRANSPORT=transport),
                                        capture_output=True, timeout=18)
                if host.mode == "live_stale":
                    assert result.returncode == 2 and b"configuration changed" in result.stderr, result.stderr
                    assert json.loads(result.stdout.splitlines()[-1])["muted"] and not host.leases
                    continue
                if route:
                    assert result.returncode == 2 and b"could not be restored" in result.stderr, result.stderr
                    assert b"Hybrid profile readback failed" in result.stderr
                    assert json.loads(result.stdout.splitlines()[-1])["muted"] and not host.leases
                    continue
                assert result.returncode == 0, (result.stdout[-3000:], result.stderr)
                *rows, summary = [json.loads(line) for line in result.stdout.splitlines()]
                states = {r["commandCount"]: r for r in rows if r["phase"] == "running"}
                assert set(states) == set(range(5)), states
                assert all(row["shared"] and row["chunk"] == 75 and not row["passthrough"]
                           for row in states.values())
                assert states[1]["pitch"] == 1 and states[4]["pitch"] == 0
                assert states[2]["slot"] == (12 if host.mode == "live" else 7)
                assert states[3]["slot"] == 7
                assert bool(states[2]["commandError"]) == (host.mode != "live"), states[2]
                assert not host.leases and summary["whileMutedPeak"] == 0 and summary["recordMatch"]
            host.mode = "unconfirmed"
            assert "Unsupported" in run("convert", *files, "--shared")["error"]
            assert not host.leases
            host.mode = "shared"
            host.requests.clear()
            host.slots.clear()
            host.capacity, host.barrier = 5, threading.Barrier(5)
            with ThreadPoolExecutor(5) as pool:
                list(pool.map(worker, [-2, 3, -1, 4, 5], ["", "http", "", "http", ""], [None, 0, 7, 499, 0]))
            assert host.slots.count("0") == 2 and set(host.slots) == {None, "0", "7", "499"}
            assert len(host.slots) == 5 and not host.leases and host.settings == hybrid_settings()
            assert host.requests.count((STATUS, None)) == 5

            host.base = "cpu"
            host.mode = "plan-failed"
            host.barrier = threading.Barrier(1)
            assert "Hybrid inference failed" in run("convert", *files, "--shared", "--profile", "cuda-all")["error"]
            assert not host.leases
            for host.mode, profile, error in (("plan-ignored", "cuda-all", "readback"),
                                              ("plan-conflict", "cuda-all", "readback"),
                                              ("plan-wrong-tier", "cuda-all-d", "readback"),
                                              ("plan-old", "cuda-all-d", "Unsupported shared Hybrid profile"),
                                              ("plan-wrong-gpu", MIX, "readback"),
                                              ("plan-wrong-precision", MIX, "readback"),
                                              ("plan-missing-stage", MIX, "readback"),
                                              ("plan-unsupported", MIX, "Unsupported shared"),
                                              ("plan-denied", "ort", "shared_profile")):
                host.requests.clear()
                actual = run("convert", *files, "--shared", "--profile", profile)["error"]
                assert error in actual, (host.mode, actual)
                assert not host.leases and not any(req in (UPDATE, RESET) for req, _ in host.requests)
            host.mode, host.barrier = "plan-shared", threading.Barrier(3)
            with ThreadPoolExecutor(3) as pool:
                list(pool.map(worker, [11, 12, 13], ["http", "", "http"], [7, 0, 7],
                              ["cuda-all", "cuda-f0", "cuda-vec"]))
            assert not host.leases and host.base == "cpu"
            host.mode, host.barrier = "plan-old", threading.Barrier(1)
            worker(14, "", 7, "cuda-all")
            host.mode = "plan-shared"
            for pitch, profile in enumerate(TIERS[1:], 6):
                worker(pitch, "", 7, profile)
            assert not host.leases and host.base == "cpu"
            worker(10, "", 7, MIX)
            host.mode = "plan-exclusive"
            for number, profile in enumerate(("cuda-all", *TIERS, MIX, "cpu")):
                host.requests.clear()
                converted = run("convert", "--in", src, "--out", src.with_name(f"p-{number}.wav"),
                                "--exclusive", "--profile", profile, code=0)
                assert converted["server"]["profile"] == host.base == profile and not host.leases
                if profile == MIX:
                    assert converted["server"]["inference"]["cudaDevices"] == CARDS
                    assert converted["server"]["stageSelection"] == dict(vec="g1e", f0="c", rvc="g0d")
                writes = [req for req, _ in host.requests if req in (UPDATE, RESET)]
                assert writes == ([RESET, RESET] if number == 1 else [UPDATE, RESET, RESET]), writes
            host.mode, host.preference, host.active_slot = "plan-runtime-exclusive", "auto", 7
            host.auto_quality, host.return_profile = False, None
            host.preference = host.expected_runtime = "rtx"
            for shared, transport, host.tier_result, host.window_case in (
                    (False, "", "ok", 0), (True, "http", "ok", 0),
                    (True, "", "failed", 0), (False, "http", "stale", 0),
                    (True, "", "ok", 45), (False, "http", "ok", 90),
                    (False, "", "failed", 45), (True, "http", "failed", 90),
                    (False, "", "ok", 75)):
                host.mode = "plan-runtime-shared" if shared else "plan-runtime-exclusive"
                host.base, host.polls, host.progress = "cuda-all-e", 0, 0
                host.requests.clear()
                change = (["--live-window", "cuda-all-f", str(host.window_case), "320", "60"]
                          if host.window_case else ["--live-profile", "cuda-all-f"])
                result = subprocess.run([realtime, str(host.server_port), src, "8", "--shared" if shared else "--exclusive",
                                         "--runtime", "rtx", "--profile", host.base, *change],
                                        env=dict(os.environ, VCC_AUDIO_TRANSPORT=transport), capture_output=True, timeout=12)
                assert result.returncode == 0, (result.stdout[-1200:], result.stderr)
                *samples, summary = map(json.loads, result.stdout.splitlines())
                assert host.polls == 3 and host.progress and not host.leases, samples[-1]
                assert [r for r, _ in host.requests if r in (UPDATE, RESET)] == [RESET, RESET]
                assert not summary["whileMutedFrames"] and not summary["resetCount"] and summary["recordMatch"]
                assert any(p["profileStage"] == "warm" and p["profileDone"] == 1 and p["profile"] == "cuda-all-e"
                           for p in samples)
                assert any(p["profileStage"] in ("switch", "resize") for p in samples)
                final = samples[-1]
                assert final["transport"] == (transport or "pcm-v1") and final["commandCount"] == 1
                assert final["profileResult"] == ("unconfirmed" if host.tier_result == "stale" else host.tier_result), final
                assert final["profile"] == ("cuda-all-f" if host.tier_result == "ok" else "cuda-all-e")
                assert host.base == ("cuda-all-f" if not shared and host.tier_result == "ok" else "cuda-all-e")
                if host.window_case:
                    expected = (host.window_case, 15360, 2880) if host.tier_result == "ok" else (75, 7680, 2400)
                    assert (final["chunk"], final["extraFrames"], final["fadeFrames"]) == expected
                    assert final["inputFrames"] == final["outputFrames"] and not summary["dropped"]
            host.tier_result, host.window_case = None, 0
            host.mode, host.preference, host.base = "plan-runtime-exclusive", "auto", "cpu"
            # Restoring a slot can resize both windows before applying pitch.
            # Only the acknowledged resize is allowed to change the worker epoch.
            for drift in (False, True):
                host.reshape_epoch, host.reshape_drift, host.reshape_writes = "initial", drift, []
                host.reshape_settings = dict(serverReadChunkSize=45, extraConvertSize=144000,
                                             crossFadeOverlapSize=4080, tran=0)
                result = run("tune", "--exclusive", "--chunk", "60", "--extra-ms", "5000",
                             "--fade-ms", "85", "--pitch", "16", code=int(drift))
                assert host.reshape_writes == [("hybridWindow", "auto::60:240000:4080"), ("tran", "16")]
                assert not host.leases
                if drift:
                    assert "readback failed" in result["error"]
                else:
                    assert result["blockFrames"] == 7680 and result["pitch"] == 16
            host.reshape_settings = None
            for number, (runtime, profile, expected) in enumerate((
                    ("torch", "cuda-all-e", "key=hybridProfile&val=torch:cuda-all-e"),
                    ("rtx", "", "key=hybridRuntime&val=rtx"),
                    ("torch", "", "key=hybridRuntime&val=torch"),
                    ("ort", "", "key=hybridRuntime&val=ort"),
                    ("auto", "", "key=hybridRuntime&val=auto"),
                    ("ov", "cpu", "key=hybridProfile&val=ov:cpu"))):
                host.expected_form = expected
                args = ["--profile", profile] if profile else []
                host.requests.clear()
                result = run("convert", "--in", src, "--out", src.with_name(f"rt-{number}.wav"),
                             "--exclusive", "--runtime", runtime, *args, code=0)["server"]
                assert result["inference"]["runtimePreference"] == runtime
                assert result["inference"]["runtime"] == ("torch" if runtime == "auto" else runtime)
                assert result["runtimes"] == ["torch", "rtx", "ort", "ov"]
                assert [req for req, _ in host.requests if req in (UPDATE, RESET)] == [UPDATE, RESET, RESET]
            host.requests.clear()
            assert "shared_profile" in run("convert", *files, "--exclusive", "--runtime", "torch")["error"]
            assert not host.leases and not any(req in (UPDATE, RESET) for req, _ in host.requests)
            host.base, host.preference = "cuda-all-e", "torch"
            assert "shared_profile" in run("select", "--slot", "12", "--exclusive", "--runtime", "torch")["error"]
            assert not host.leases and not any(req in (UPDATE, RESET) for req, _ in host.requests)
            host.expected_form = "key=modelSlotIndex&val=ort:12"
            actual = run("select", "--slot", "12", "--exclusive", "--runtime", "ort", code=0)
            assert actual["slot"] == 12 and actual["inference"]["runtime"] == "ort"
            host.expected_form = "key=modelSlotIndex&val=auto:7"
            actual = run("select", "--slot", "7", "--exclusive", code=0)
            assert actual["slot"] == 7 and actual["inference"]["runtime"] == "torch"
            # The empty server has not inspected any decoder. It can promote
            # A to E on first load and return to A for an incompatible model.
            host.active_slot, host.auto_quality, host.base = -1, True, "cuda-all"
            for slot, quality in ((7, "cuda-all-e"), (12, "cuda-all"), (7, "cuda-all-e")):
                host.return_profile = quality
                host.expected_form = f"key=modelSlotIndex&val=auto:{slot}"
                actual = run("select", "--slot", str(slot), "--exclusive", code=0)
                assert actual["profile"] == quality and actual["inference"]["autoQuality"]
            host.expected_form = "key=hybridProfile&val=auto:cuda-all-e"
            actual = run("convert", "--in", src, "--out", src.with_name("pin-e.wav"),
                         "--exclusive", "--profile", "cuda-all-e", code=0)["server"]
            assert not actual["inference"]["autoQuality"]
            host.expected_form = "key=modelSlotIndex&val=auto:12"
            host.return_profile = "cuda-all"
            assert "readback" in run("select", "--slot", "12", "--exclusive")["error"]
            host.active_slot, host.return_profile = -1, None
            host.auto_quality, host.base = True, "cuda-all"
            host.expected_form = "key=modelSlotIndex&val=ov:cpu:12"
            actual = run("select", "--slot", "12", "--runtime", "ov", "--profile", "cpu", "--exclusive", code=0)
            assert actual["slot"] == 12 and actual["profile"] == "cpu" and actual["inference"]["runtime"] == "ov"
            for pref, initial, returned, automatic in (
                    ("torch", "cuda-all-e", "cuda-all-e", True),
                    ("auto", "cuda-all", "cuda-all", True),
                    ("auto", "cuda-all-e", "cuda-all", True),
                    ("torch", "cuda-all-e", "cuda-all-e", False)):
                host.active_slot, host.auto_quality, host.base, host.preference = 7, True, initial, pref
                host.restored_tier, host.restored_auto = returned, automatic
                host.expected_form = ["key=modelSlotIndex&val=auto:cpu:12", f"key=modelSlotIndex&val={pref}:recommended:7"]
                host.requests.clear()
                result = subprocess.run([realtime, str(host.server_port), src, "4", "--exclusive", "--live-slot",
                                         "12", "--idle-switch", "--profile", "cpu"], capture_output=True, timeout=12)
                assert not host.expected_form and not host.leases, (result.stdout, result.stderr, host.expected_form)
                if initial == returned and automatic:
                    report = json.loads(result.stdout)
                    assert result.returncode == 0 and report["slot"] == 7 and "model_update_failed" in report["commandError"]
                    assert host.auto_quality and host.preference == pref and host.base == initial
                else:
                    assert result.returncode == 2 and b"could not be restored" in result.stderr, result.stderr
                    assert not any(request == RESET for request, _ in host.requests)
            host.active_slot = 7
            host.base, host.preference = "cpu", "ov"
            host.mode, host.expected_runtime = "plan-runtime-shared", "ort"
            result = run("convert", "--in", src, "--out", src.with_name("ort-shared.wav"),
                         "--shared", "--profile", "cuda-all-e", "--runtime", "ort", code=0)["server"]
            assert result["inference"]["runtime"] == "ort" and host.preference == "ov"
            host.expected_runtime = "auto"
            result = run("convert", "--in", src, "--out", src.with_name("auto-shared.wav"),
                         "--shared", "--profile", "cpu", "--runtime", "auto", code=0)["server"]
            assert result["inference"]["runtime"] == "ov"
            host.requests.clear()
            assert "readback" in run("convert", *files, "--shared", "--profile", "cuda-all",
                                     "--runtime", "auto")["error"]
            assert not host.leases and not any(req in (UPDATE, RESET) for req, _ in host.requests)
            for host.mode in ("plan-runtime-shared", "plan-runtime-ignored"):
                host.requests.clear()
                host.expected_runtime = "torch"
                assert "readback" in run("convert", *files, "--shared", "--profile", "cuda-all",
                                         "--runtime", "torch")["error"]
                assert not host.leases and not any(req in (UPDATE, RESET) for req, _ in host.requests)
            host.mode = "shared"

            host.legacy, host.capacity = True, 2
            host.slots.clear()
            assert "current slot" in run("convert", *files, "--shared", "--slot", "0")["error"]
            host.mode = "cpu"
            assert "CUDA" in run("convert", *files, "--shared")["error"]
            host.mode = "official"
            assert "current slot" in run("convert", *files, "--shared", "--slot", "0")["error"]
            assert not host.slots
            for host.mode, key in (("official", "--protect"), ("official-no-index", "--index-rate"),
                                   ("official-bad-detector", "--pitch")):
                host.requests.clear()
                assert "error" in run("convert", *files, "--shared", key, "1")
                assert not host.leases and not any(req in (UPDATE, RESET) for req, _ in host.requests)
            host.barrier = threading.Barrier(1)
            for host.mode in ("official", "official-standalone"):
                out = src.with_name(host.mode + ".wav")
                model = run("convert", "--in", src, "--out", out, "--shared", "--slot", "7",
                            "--pitch", "4", "--index-rate", ".3", code=0)["server"]
                assert model["backend"] == "official" and model["pitch"] == 4
                assert model["indexRatio"] == .3 and "protect" not in model and not host.leases
            for host.mode in ("official-standalone", "shared"):
                result = subprocess.run([realtime, str(host.server_port), src, "3", "--shared", "--slot", "7"],
                                        capture_output=True, timeout=12)
                assert result.returncode == 0 and not host.leases, (result.stdout[-300:], result.stderr)
            for host.mode in ("onnx", "wrong_gpu"):
                assert "PyTorch" in run("convert", *files, "--shared")["error"]
            host.mode = "shared"
            host.requests.clear()
            for key in ("--speaker", "--rms-mix"):
                assert "error" in run("convert", *files, "--shared", "--pitch", "2", key, "1")
            assert not host.leases and not any(req in (UPDATE, RESET) for req, _ in host.requests)
            host.barrier = threading.Barrier(2)
            with ThreadPoolExecutor(2) as pool:
                list(pool.map(worker, [-2, 3], ["", "http"], [7, None]))
            assert not host.leases and host.settings == hybrid_settings()
            host.capacity, host.barrier = 1, threading.Barrier(1)
            worker(1, "", None)
            for host.capacity in (3, 4):
                host.requests.clear()
                out = src.with_name(f"default-{host.capacity}.wav")
                assert run("convert", "--shared", "--in", src, "--out", out, code=0)["phase"] == "complete"
                assert not host.leases and not any(req == UPDATE for req, _ in host.requests)
            for host.mode in ("host_failure", "inference_failure", "reload"):
                assert "Legacy inference" in run("convert", *files, "--shared", "--pitch", "1")["error"]
                assert not host.leases and not dst.exists() and not dst.with_suffix(".wav.part").exists()
        finally:
            host.shutdown()
            thread.join()


if __name__ == "__main__":
    main(*sys.argv[1:])
