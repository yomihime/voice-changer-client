"""Run backend_test.exe against a synthetic, private loopback Host."""

import base64
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import time
import wave
from urllib.parse import parse_qsl


STATUS = "GET /api/v1/status"
INFO = "GET /info"
PREFIX = "/api/v1/session/"
RESET = "POST " + PREFIX + "reset_audio"
TEST = "POST " + PREFIX + "test"
UPDATE = "POST " + PREFIX + "update_settings"
MODEL = "POST " + PREFIX + "models"
CHUNK = 1024 * 1024
TOKEN = "01bc" * 16
PROBE = [STATUS, INFO]
BEGIN = PROBE + [RESET]


def hybrid_settings():
    return dict(modelSlotIndex=7, gpu=-1, tran=0, dstId=0, indexRatio=0., protect=.5,
                rmsMixRate=1., f0Detector="rmvpe_onnx", extraConvertSize=7680,
                crossFadeOverlapSize=2400, serverReadChunkSize=75)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def handle_one_request(self):
        try:
            super().handle_one_request()
        except (ConnectionResetError, BrokenPipeError, ConnectionAbortedError):
            # WinHTTP tears down its idle keep-alive connection at process exit.
            self.close_connection = True

    def log_message(self, *args):
        pass

    def reply(self, payload, status=200):
        body = payload if isinstance(payload, bytes) else json.dumps(payload).encode()
        self.send_response(status)
        if status == 307:
            self.send_header("Location", "/unexpected")
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        request = f"{self.command} {self.path}"
        mode = self.server.scenario
        if self.path.startswith(PREFIX):
            if self.path == PREFIX + "acquire":
                self.rfile.read(int(self.headers["Content-Length"]))
                if (mode == "lease_busy" or self.server.leased or
                        self.headers.get("x-vcc-instance") != ("new" if mode in ("changed_instance", "edit_instance") else "fixture") or
                        self.headers.get("x-vcc-generation") != ("2" if mode == "changed_worker" else "1")):
                    return self.reply({"error": {"code": "session_busy"}}, 409)
                if mode == "lease_bad":
                    return self.reply({"token": "invalid"})
                self.server.leased = True
                return self.reply({"token": TOKEN})
            if not self.server.leased or self.headers.get("x-vcc-session") != TOKEN:
                return self.reply({"error": {"code": "session_expired"}}, 409)
            if self.path == PREFIX + "release":
                self.rfile.read(int(self.headers["Content-Length"]))
                self.server.leased = False
                return self.reply({"released": True})
        self.server.requests.append(request)
        if mode.startswith("device_"):
            return self.device(request, mode)
        if request == MODEL and mode.startswith("model_"):
            assert self.headers.get_content_type() == "application/json"
            data = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            return self.models(mode, data)
        if mode.startswith(("edit_", "model_", "hybrid_")) and request != RESET:
            return self.edit(request, mode)
        second = self.server.requests.count(STATUS) > 1
        backend = "official" if mode == "official" else "legacy"
        pipeline = dict(ready=True, backend=backend, device="cuda:0")
        device = dict(active=False, ownsAudio=False)
        if request == STATUS:
            stale = mode in ("stale", "stop_wait") or (
                mode == "recovered" and self.server.requests.count(STATUS) == 2
            )
            if mode == "redirect":
                return self.reply({}, 307)
            if mode == "oversize":
                return self.reply(b" " * 65537)
            if mode == "malformed":
                return self.reply(b"{")
            return self.reply(dict(
                service_id="other" if mode == "wrong_host" else "voice-changer-host",
                api_version=1,
                audio_session=None if mode == "lease_old" else dict(version=1),
                instance_id="new" if mode == "changed_instance" and second else "fixture",
                worker=dict(state={"offline": "starting", "worker_failed": "failed", "worker_absent": "absent",
                                   "worker_off": "stopped"}.get(mode, "ready"),
                            generation=2 if mode == "changed_worker" and second else 1,
                            telemetry_fresh=not stale),
                model=dict(ready=None) if stale else dict(slot=0 if mode == "mismatch" else 7, **pipeline),
                server_device=None if stale else {**device, "active": mode == "host_busy"},
            ))
        if request == INFO:
            if mode == "stop_info":
                time.sleep(3)
            return self.reply(dict(
                status="OK", clientCapabilities=dict(audioEpoch=mode != "missing_epoch"),
                gpu=0, gpus=[dict(id=0, name="GPU")], tran=int(mode == "changed_tuning" and second),
                indexRatio=0, protect=0.5, f0Detector="rmvpe",
                recordIO=1 if mode == "recording" else 2 if mode == "ok" else 0,
                passThrough=mode == "changed_pass" and second,
                enableServerAudio=int(mode == "enabled"), serverAudioStated=int(mode == "started"),
                serverDeviceRuntimeInfo=dict(active=mode == "active", ownsAudio=mode == "owner"),
                modelSlotIndex=7, modelSlots=[dict(slotIndex=7, voiceChangerType="RVC", name="different" if mode=="changed_file" and second else "音声A")],
                hostRuntimeInfo=dict(metricsEpoch="replaced" if mode=="changed_runtime" and second else "runtime"),
                pipelineInfo={**pipeline, "ready": mode != "unready",
                              "pitchExtractor": dict(pitchExtractorType="dio" if mode == "wrong_f0" else "rmvpe")},
                backendError="error" if mode == "failed" else None,
                inputSampleRate=24000 if mode == "input_rate" else 48000,
                outputSampleRate=44100 if mode == "output_rate" else 48000,
                serverReadChunkSize=376 if mode == "large_block" else
                    31 if mode in ("small_block", "official") else
                    100 if mode == "changed_chunk" and second else 75,
            ))
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        resets = self.server.requests.count(RESET)
        epoch = f"epoch-{resets}"
        if request == RESET and body == {}:
            if mode == "reset_busy":
                return self.reply({"error": {"code": "busy"}}, 409)
            return self.reply(dict(stream_epoch="" if mode == "reset_bad" else epoch))
        if request != TEST:
            return self.reply({}, 404)
        samples = base64.b64decode(body["buffer"], validate=True)
        normal = struct.pack("<6h", -32768, -16384, 0, 0, 16384, 32767)
        if mode == "silence":
            normal = bytes(12)
        sequence = self.server.requests.count(TEST) - 1 if resets == 1 else 0
        if (samples != (normal if resets == 1 else b"\xff\x7f" * 240000)
                or body["sequence"] != sequence or body["stream_epoch"] != epoch
                or not isinstance(body["timestamp"], int)):
            return self.reply({"error": {"code": "unexpected_request"}}, 400)
        if mode == "reply_stale":
            return self.reply({"error": {"code": "stale_session"}}, 409)
        if mode == "stop_audio":
            time.sleep(3)
        output = struct.pack("<6h", 32767, 16384, 0, 0, -16384, -32768) if resets == 1 else b"\x00\x80" * 240000
        if mode in ("reply_echo", "silence"):
            output = samples
        if mode in ("official", "reply_short"):
            output = output[:6]
        if mode == "reply_one":
            output = output[:2]
        if mode == "reply_odd":
            output = output[:5]
        self.reply(dict(
            timestamp=body["timestamp"] + int(mode == "reply_timestamp"),
            stream_epoch="wrong" if mode == "reply_epoch" else epoch,
            sequence=sequence + int(mode == "reply_sequence"),
            changedVoiceBase64="????" if mode == "reply_invalid" else base64.b64encode(output).decode(),
        ))

    do_POST = do_GET

    def device(self, request, mode):
        server = self.server
        state = server.settings
        second = server.requests.count(STATUS) > 1
        pipeline = dict(ready=True, backend="official" if mode == "device_official" else "legacy", device="cuda:0")
        if request == UPDATE:
            body = self.rfile.read(int(self.headers["Content-Length"])).decode("ascii")
            (_, key), (_, value) = parse_qsl(body, strict_parsing=True)
            server.writes.append((key, value))
            if key == "serverAudioStated":
                assert state["enableServerAudio"] == 1
                if value == "1":
                    assert state["serverInputDeviceId"] == 3 and state["serverOutputDeviceId"] == 8
                server.polls = 0
            state[key] = type(state[key])(value)
        requested = state["serverAudioStated"] == 1
        if request == INFO:
            server.polls += 1
        if requested:
            if mode == "device_error":
                runtime = dict(state="error", lastLoopError="mock failure", active=False, ownsAudio=False)
            elif mode == "device_pending" or (mode == "device_cycle" and server.polls < 2):
                runtime = dict(state="starting", active=False, ownsAudio=False)
            else:
                runtime = dict(state="active", active=True, ownsAudio=True)
                state.update(inputSampleRate=state["serverAudioSampleRate"], outputSampleRate=state["serverAudioSampleRate"])
        elif mode == "device_cycle" and ("serverAudioStated", "0") in server.writes and server.polls < 2:
            runtime = dict(state="stopping", active=False, ownsAudio=True)
        else:
            runtime = dict(state="stopped", active=False, ownsAudio=False)
        runtime["epoch"] = int(runtime["active"] or ("serverAudioStated", "0") in server.writes)
        if mode == "device_restarted" and second:
            runtime["epoch"] += 1
        if request == STATUS:
            status = dict(service_id="voice-changer-host", api_version=1, audio_session=dict(version=1),
                          instance_id="fixture", worker=dict(state="ready", generation=1, telemetry_fresh=True),
                          model=dict(slot=7, **pipeline), server_device=runtime)
            if mode == "device_denied":
                status["lan"] = dict(server_device_control=False)
            if mode == "device_cycle":
                # Local status describes the LAN listener, even with remote control disabled.
                status["lan"] = dict(ip="192.0.2.1", port=18889, paired=False, server_device=False)
            return self.reply(status)
        assert request in (INFO, UPDATE)
        data = dict(status="OK", clientCapabilities=dict(audioEpoch=True), passThrough=False, recordIO=0,
                    modelSlots=[dict(slotIndex=7, voiceChangerType="RVC", name="mock", modelFile="mock.pth")],
                    pipelineInfo=pipeline, gpus=[dict(id=0, name="GPU")],
                    hostRuntimeInfo=dict(metricsEpoch="changed" if mode == "device_model" and second else "one"),
                    serverDeviceRuntimeInfo=runtime,
                    serverAudioInputDevices=[dict(name="マイク", index=3, hostAPI="WASAPI")],
                    serverAudioOutputDevices=[dict(name="Output", index=8), dict(name="Monitor", index=12)],
                    **state)
        if mode == "device_changed" and second:
            data["serverAudioInputDevices"][0]["hostAPI"] = "MME"
        if mode == "device_hotplug" and server.writes:
            data["serverAudioOutputDevices"][0]["name"] = "Replacement"
        if mode == "device_duplicate":
            data["serverAudioOutputDevices"].append(dict(name="Other", index=8))
        if mode == "device_mismatch" and server.writes and request == INFO:
            data["serverInputDeviceId"] = -1
        if mode == "device_unplugged":
            data["serverAudioInputDevices"] = []
        return self.reply(data)

    def models(self, mode, body):
        server = self.server
        item = server.item
        op = body["op"]
        reply = {"ok": True}
        if op == "convert":
            assert body == dict(op="convert", slot=7, target=23, revision="0"*64, precision="fp16")
            if mode == "model_convert_failed":
                return self.reply({"error": {"code": "conversion_failed"}}, 422)
            server.item = dict(slotIndex=23, voiceChangerType="RVC", revision="1"*64, name="converted",
                               modelFile="model.onnx", isONNX=True, indexFile="index.bin", iconFile="声.png")
            return self.reply(reply)
        if op == "begin" and mode.startswith("model_int8_"):
            assert body == dict(op="begin", slot=7, revision="0" * 64, family="RVC", files=[
                dict(kind="calibration", name="calibration.wav", size=len(server.assets["calibration"][1]))])
        elif op in {"begin", "move", "delete", "edit", "export", "read"}:
            assert body["slot"] == (item["slotIndex"] if item else 23)
            assert body.get("revision") == (item["revision"] if item else None)
        else:
            assert body["id"] == "upload-id"
        if op == "begin":
            if mode.startswith("model_beatrice_"):
                assert body["family"] == "BeatriceV2" and len(body["files"]) == 1
            server.pending = {}
            for part in body["files"]:
                kind = part["kind"]
                name, content = server.assets[kind]
                assert part == dict(name=name, kind=kind, size=len(content))
                server.pending[kind] = b""
            reply["id"] = "upload-id"
        elif op == "chunk":
            piece = base64.b64decode(body["data"], validate=True)
            kind = body["kind"]
            assert 0 < len(piece) <= CHUNK and body["offset"] == len(server.pending[kind])
            server.pending[kind] += piece
            reply["offset"] = len(server.pending[kind]) + int(mode == "model_abort")
        elif op == "abort":
            assert mode in ("model_abort", "model_int8_rejected")
            server.pending.clear()
        elif op == "commit":
            for kind, value in server.pending.items():
                assert value == server.assets[kind][1]
            if mode.startswith("model_int8_"):
                assert body == dict(op="commit", id="upload-id", target=23, precision="int8")
                if mode == "model_int8_rejected":
                    return self.reply({"error": {"code": "invalid_calibration"}}, 422)
                server.item = dict(slotIndex=23, voiceChangerType="RVC", revision="1"*64, name="converted",
                                   modelFile="model.onnx", isONNX=True, indexFile="index.bin", iconFile="声.png")
                server.pending.clear()
                return self.reply(reply)
            if item:
                assert list(server.pending) == ["icon"]
                item.update(iconFile="cover-new.png", revision="2" * 64)
            else:
                item = server.item = dict(slotIndex=23, voiceChangerType="RVC", revision="1" * 64)
                for kind in server.pending:
                    item[kind + "File"] = server.assets[kind][0]
            item.update(name=body["name"], description=body["description"])
            if mode == "model_onnx_import":
                item["isONNX"] = True
            if mode == "model_beatrice_success":
                item["voiceChangerType"] = "BeatriceV2"
            server.pending.clear()
        elif op == "edit":
            assert body["removeIcon"] and body["name"] == item["name"]
            item.update(iconFile="", revision="4" * 64)
        elif op == "move":
            assert body["target"] == 24
            item.update(slotIndex=24, revision="3" * 64)
        elif op == "delete":
            assert item["slotIndex"] == 24
            server.item = None
        elif op == "export":
            server.assets["params"] = ("params.json", json.dumps(item).encode())
            reply["files"] = [
                dict(kind=k, name=item.get(k + "File", name), size=len(content))
                for k, (name, content) in server.assets.items()
                if not body.get("onlyModel") or k == "model"
            ]
            if mode == "model_path":
                reply["files"][0]["name"] = "../unsafe.pth"
            if mode == "model_duplicate":
                reply["files"][-1] = reply["files"][0]
        elif op == "read":
            _, content = server.assets[body["kind"]]
            offset = body["offset"]
            assert 0 <= offset < len(content)
            if mode == "model_expired" and offset:
                return self.reply({"error": {"code": "slot_changed"}}, 409)
            block = content[offset:offset + CHUNK]
            reply["data"] = base64.b64encode(block).decode()
            if mode == "model_truncated" and offset:
                reply["data"] = reply["data"][:-4]
        else:
            raise AssertionError(op)
        return self.reply(reply)

    def edit(self, request, mode):
        state = self.server.settings
        if request == UPDATE:
            body = self.rfile.read(int(self.headers["Content-Length"])).decode("ascii")
            form = parse_qsl(body, strict_parsing=True)
            if (self.headers.get_content_type() != "application/x-www-form-urlencoded"
                    or [field for field, _ in form] != ["key", "val"]):
                return self.reply({}, 400)
            key, value = form[0][1], form[1][1]
            if mode == "edit_http":
                return self.reply({"error": {"code": "busy"}}, 409)
            if key == "beatriceSelection":
                assert state.get("beatriceBackend") and value in ("23:beatrice", "23:beatrice-open")
                if mode != "model_beatrice_rejected":
                    state.update(modelSlotIndex=23, beatriceBackend=value.split(":")[1],
                                 serverReadChunkSize=60 if value.endswith("-open") else 30)
            elif key not in state:
                return self.reply({}, 400)
            elif mode != "edit_rejected":
                assert not (key == "modelSlotIndex" and value == "23" and state.get("beatriceBackend"))
                state[key] = type(state[key])(value)
            if key == "modelSlotIndex":
                state["tran"] = -3
                if mode.startswith("hybrid_"):
                    state.update(tran=0, dstId=0, indexRatio=0., protect=.5, rmsMixRate=1.)
        after = UPDATE in self.server.requests
        second = self.server.requests.count(STATUS) > 1
        backend = "official" if mode.startswith(("edit_official", "model_readonly_official")) else "legacy"
        device = "cpu" if state["gpu"] < 0 and mode != "edit_fallback" else "cuda:0"
        if mode.startswith("hybrid_"):
            backend, device = "hybrid", "cuda:0"
        if mode.startswith("model_beatrice_") and state["modelSlotIndex"] == 23:
            backend, device = state.get("beatriceBackend", "beatrice"), "cpu"
            if mode == "model_beatrice_wrong" and request != UPDATE:
                backend = "beatrice"
        pipeline = dict(ready=True, backend=backend, device=device)
        runtime = dict(active=(mode == "edit_busy" and second) or (mode == "edit_mid_busy" and after),
                       ownsAudio=False)
        if request == STATUS:
            lag = mode == "edit_select" and self.server.requests.count(STATUS) == 3
            return self.reply(dict(
                service_id="voice-changer-host", api_version=1,
                server_version="0.1.0-alpha.1",
                lan={"paired": True, "server_device_control": True} if mode == "edit_all" else None,
                engines=[dict(engine_id="rvc-hybrid" if backend == "hybrid" and mode != "hybrid_engine" else "vcc",
                              version="1.15.0" if backend == "hybrid" else "1.0.0")],
                audio_session=dict(version=1),
                model_management=dict(version=1) if mode.startswith(("model_", "hybrid_library")) and mode != "model_missing" else None,
                instance_id="new" if mode == "edit_instance" and second else "fixture",
                worker=dict(state="ready", generation=2 if mode == "edit_worker" and after else 1,
                            telemetry_fresh=True),
                model=dict(slot=7 if lag else state["modelSlotIndex"], **pipeline), server_device=runtime,
            ))
        if request not in (INFO, UPDATE):
            return self.reply({}, 404)
        data = dict(
            status="OK", inputSampleRate=48000, outputSampleRate=48000, recordIO=0,
            serverDeviceRuntimeInfo=runtime, serverAudioStated=0, enableServerAudio=0,
            passThrough=mode == "edit_pass", gpus=[dict(id=0, name="GPU")],
            pipelineInfo=pipeline, backendError="failed" if (mode=="edit_reload" and not after) or (mode=="edit_failed" and after) else None,
            hostRuntimeInfo=dict(metricsEpoch="other" if mode=="edit_same_slot" and second else "first"),
            modelSlots=[
                dict(slotIndex=3, voiceChangerType=None),
                dict(slotIndex=4, voiceChangerType="Other"),
                dict(slotIndex=7, voiceChangerType="RVC", name="声", modelFile="model.pth", revision="0" * 64,
                     isONNX=False, iconFile=r"C:\dir\声.png", f0=mode != "edit_non_f0",
                     indexFile="" if mode == "edit_no_index" else "7/index.bin", samplingRate=40000),
                dict(slotIndex=12, voiceChangerType="RVC", name="B", modelFile="B.onnx",
                     isONNX=True, iconFile="..", f0=True, samplingRate=48000),
            ], **state)
        if request == INFO:
            data["clientCapabilities"] = dict(audioEpoch=True)
            if mode.startswith("hybrid_"):
                data.update(rvcBackend="hybrid", gpus=[])
                completed = self.server.requests.count(RESET) == 2 and TEST in self.server.requests
                epoch = "other" if completed and mode == "hybrid_new_epoch" else "first"
                data["hostRuntimeInfo"]["metricsEpoch"] = epoch
                pipeline.update(inferenceMetricsEpoch=epoch, inferenceFailureCount=3)
                if completed and mode == "hybrid_failure":
                    pipeline["inferenceFailureCount"] += 1
                if completed and mode == "hybrid_missing_counter":
                    del pipeline["inferenceFailureCount"]
                if mode == "hybrid_bad_epoch":
                    pipeline["inferenceMetricsEpoch"] = "other"
                data["clientCapabilities"]["modelFormats"] = {"RVC": []}
                if mode in ("hybrid_pth_only", "hybrid_pth_disabled"):
                    data["clientCapabilities"].update(hybridPthImport=mode == "hybrid_pth_only",
                                                      modelFormats={"RVC": ["pth"]})
                if mode in ("hybrid_long", "hybrid_wide"):
                    data["clientCapabilities"]["hybridWideWindows"] = mode == "hybrid_wide"
                    if mode == "hybrid_wide":
                        data["clientCapabilities"]["hybridMultiBlockFade"] = True
                    data["clientCapabilities"].update(hybridContext=True, hybridLongContext=True,
                                                      hybridPthImport=True, modelFormats={"RVC":["onnx","pth"]})
                if mode == "hybrid_adjust":
                    data["clientCapabilities"]["hybridContext"] = True
                if mode == "hybrid_library":
                    data["clientCapabilities"].update(modelFormats={"RVC": ["onnx", "pth"], "BeatriceV2": ["zip"]},
                                                      coverUpload=True)
                    data["occupiedModelSlots"] = [7, 12, 35]
                    pipeline.update(stages={"vec": {"device": "CPU"}, "f0": {"device": "CPU"},
                                            "rvc": {"device": "CUDA"}},
                                    stageMs={"vec": 9.7, "f0": 12, "rvc": 40.5})
                active, other = data["modelSlots"][2:]
                active.update(modelFile="voice.onnx", isONNX=True, f0=mode != "hybrid_f0",
                              samplingRate=40000 if mode == "hybrid_rate" else 48000,
                              speakers={"0": "A", "1": "B"},
                              descriptor=dict(family="RVC", format="onnx", backends=["hybrid"],
                                              version="v1" if mode == "hybrid_version" else
                                                  "v2.2" if mode == "hybrid_session" else "v2.1",
                                              parameters=["pitch", "index", "protect", "rms_mix", "speaker"]))
                if mode == "hybrid_session" and "indexScope" in state:
                    active["descriptor"]["parameters"].append("index_scope")
                other.update(revision="1"*64, speakers={"0": "A"},
                             descriptor=dict(family="RVC", format="onnx", backends=["hybrid"],
                                             version="v2", parameters=["pitch", "rms_mix"]))
                if mode == "hybrid_context":
                    data["extraConvertSize"] = 6144
                if mode == "hybrid_block":
                    data["serverReadChunkSize"] = 60
            if mode == "model_disk":
                data["occupiedModelSlots"] = [4, 7, 12, 16, 23]
            if mode in ("model_empty", "model_abort"):
                for key in ("pipelineInfo", "hostRuntimeInfo", "inputSampleRate", "outputSampleRate",
                            "f0Detector", "gpu", "indexRatio", "protect", "recordIO", "tran"):
                    del data[key]
                data.update(modelSlotIndex=-1, modelSlots=[])
            if mode.startswith("model_") and self.server.item:
                if mode == "model_revision" and second:
                    self.server.item["revision"] = "a" * 64
                data["modelSlots"].append(self.server.item)
            if mode.startswith("model_readonly_"):
                data["clientCapabilities"]["modelFormats"] = dict(RVC=["pth","onnx"])
                active = data["modelSlots"][2]
                if mode.endswith("_onnx"):
                    active.update(isONNX=True, modelFile="model.onnx")
                if mode == "model_readonly_mismatch":
                    active["descriptor"] = dict(family="RVC", format="pth", backends=["official"])
                elif mode == "model_readonly_partial":
                    pass  # A revision with no descriptor is not a playback-only entry.
                elif mode == "model_readonly_empty":
                    active.update(revision="", descriptor={})
                else:
                    del active["revision"]
            if mode.startswith("model_nonf0_"):
                active = data["modelSlots"][2]
                active["f0"] = False
                if mode == "model_nonf0_new":
                    data["clientCapabilities"]["modelFormats"] = dict(RVC=["pth","onnx"])
                    active["descriptor"] = dict(family="RVC", format="pth", backends=["legacy"], parameters=["index"])
            if mode.startswith(("model_onnx_", "model_convert_", "model_int8_", "model_beatrice_")) and not mode.endswith("_old"):
                formats = ["pth"] if mode == "model_onnx_withdrawn" and second else ["pth", "onnx"]
                data["clientCapabilities"]["modelFormats"] = dict(RVC=formats)
                if mode == "model_beatrice_success" or state.get("beatriceBackend"):
                    data["clientCapabilities"]["modelFormats"]["BeatriceV2"] = ["zip"]
                if backend in ("beatrice", "beatrice-open"):
                    data["rvcBackend"] = "legacy"
                    for key in ("gpu", "f0Detector", "indexRatio", "protect"):
                        del data[key]
                for item in data["modelSlots"]:
                    if item.get("voiceChangerType") == "BeatriceV2":
                        engines = ["beatrice"] if mode != "model_beatrice_only" else []
                        if state.get("beatriceBackend"):
                            engines.append("beatrice-open")
                        item.update(speakers={"0": "話者 A", "1": "話者 B"}, samplingRate=48000,
                                    descriptor=dict(family="BeatriceV2", format="zip", version="2.0.0-rc.0",
                                                    precision="fp32", parameters=["pitch", "speaker"],
                                                    backends=[] if mode.endswith("_disabled") else engines))
                    if item.get("voiceChangerType") != "RVC":
                        continue
                    onnx = item["isONNX"]
                    targets = ["fp32", "fp16"]
                    if mode == "model_convert_fp32" or mode == "model_convert_changed" and second:
                        targets = ["fp32"]
                    if mode.startswith("model_int8_") and mode != "model_int8_unsupported":
                        targets.append("int8")
                    item["descriptor"] = dict(family="RVC", version="v2.1", format="onnx" if onnx else "pth",
                                              precision=("fp32" if mode == "model_convert_wrong" else "fp16") if onnx else "auto",
                                              backends=["legacy"] if onnx else ["legacy", "official"],
                                              parameters=["detector"], convertTo=[] if onnx else targets)
                    if onnx and mode.startswith("model_int8_"):
                        item["descriptor"]["precision"] = "int8"
            if mode == "edit_context_changed" and second:
                data["extraConvertSize"] = 9999
            if (mode == "edit_stale" and second) or (mode == "edit_mismatch" and after):
                data["tran"] = 4
            if mode == "edit_replaced" and second:
                data["modelSlots"][3]["modelFile"] = "different.onnx"
            if mode in ("edit_short","edit_long") and not after:
                data["serverReadChunkSize"] = 30 if mode=="edit_short" else 750
            if mode == "edit_missing":
                del data["indexRatio"]
        return self.reply(data)


def cases():
    preflight = PROBE * 2
    confirmed = [UPDATE] + PROBE
    for mode in ("version", "rate", "f0", "context"):
        yield "hybrid_" + mode, "model not ready", PROBE
    yield "hybrid_engine", "Hybrid engine mismatch", PROBE
    yield "hybrid_block", "block size", PROBE
    yield "hybrid_library", "", PROBE
    yield "hybrid_pth_only", "", PROBE
    yield "hybrid_pth_disabled", "", PROBE
    yield "hybrid_adjust", "", preflight + confirmed * 2
    yield "hybrid_long", "", preflight + confirmed * 2
    yield "hybrid_wide", "", preflight + confirmed * 3
    for mode, error in {
        "extra": "fixed", "fade": "fixed", "detector": "fixed", "gpu": "Unknown GPU",
        "mix": "Invalid RMS mix", "speaker": "Invalid speaker", "chunk": "Invalid block size",
    }.items():
        yield "hybrid_" + mode, error, preflight
    # Six changed endpoint/gain fields, rate and chunk, enable then start.
    # One delayed activation and release, two rate repairs then client mode.
    yield "device_cycle", "", preflight + confirmed * 10 + PROBE * 2 + confirmed + PROBE * 2 + confirmed * 3
    yield "device_detach", "", preflight + confirmed * 2
    yield "device_unplugged", "", preflight + confirmed * 2
    yield "device_error", "mock failure", preflight + confirmed * 2
    yield "device_pending", "not confirmed active", None
    yield "device_mismatch", "configuration changed", preflight + confirmed
    yield "device_hotplug", "endpoint changed", preflight + confirmed
    for case, reason in {
        "default_input": "explicit", "default_output": "explicit", "monitor": "explicit",
        "gain": "gain", "chunk": "block size", "rate": "sample rate", "official": "sample rate",
        "denied": "unavailable", "duplicate": "unavailable", "model": "Model configuration changed",
        "changed": "endpoint changed", "busy": "busy", "restarted": "session changed",
    }.items():
        yield "device_" + case, reason, preflight
    yield "edit_all", "", preflight + confirmed * 6
    yield "edit_context", "", preflight + confirmed * 2
    yield "edit_official_context", "", preflight + confirmed * 2
    # Portable-mode exerciser. Import, new cover, move, raw, bundle, remove cover, delete.
    requests = PROBE + (PROBE + confirmed * 2)
    for count in (6, 3, 1, 3, 6, 1, 1):
        requests += PROBE + [MODEL] * count + PROBE
    yield "model_roundtrip", "", requests
    yield "model_empty", "", preflight + [MODEL] * 4 + PROBE
    yield "model_abort", "upload offset", preflight + [MODEL] * 3
    yield "model_onnx_import", "", preflight + [MODEL] * 4 + PROBE * 2 + confirmed
    yield "model_onnx_params", "No pitch controls", preflight
    quantization = preflight + [MODEL] * 4
    yield "model_int8_success", "", quantization + PROBE * 2 + confirmed
    yield "model_int8_rejected", "invalid_calibration", quantization + [MODEL]
    yield "model_int8_unsupported", "unsupported_model", preflight
    for case in ("missing", "short", "long", "rate", "channels", "bits", "truncated", "oversize"):
        yield "model_int8_" + case, "invalid_calibration", preflight
    for case in ("old", "unavailable", "disabled"):
        yield "model_beatrice_" + case, "unsupported_model", preflight
    imported = preflight + [MODEL] * 3 + PROBE
    tuned = PROBE + confirmed + PROBE * 3 + confirmed * 3
    exported = PROBE + [MODEL] * 3 + PROBE
    yield "model_beatrice_success", "", imported + tuned + exported + PROBE + confirmed
    yield "model_beatrice_dual", "", preflight + confirmed + PROBE + confirmed * 3 + (PROBE + confirmed) * 3
    yield "model_beatrice_only", "", preflight + confirmed + PROBE
    yield "model_beatrice_rejected", "rejected setting", preflight + [UPDATE]
    yield "model_beatrice_wrong", "backend readback failed", preflight + confirmed
    yield "model_beatrice_legacy", "unsupported_model", preflight
    for case in ("missing", "empty", "official_pth", "legacy_onnx"):
        yield "model_readonly_" + case, "", PROBE * 4 + BEGIN
    for case in ("mismatch", "partial", "official_onnx"):
        yield "model_readonly_" + case, "model not ready", preflight
    yield "model_nonf0_old", "Legacy protect requires F0", preflight
    yield "model_nonf0_new", "", preflight + confirmed
    yield "model_convert_success", "", preflight + [MODEL] + PROBE * 2 + confirmed
    yield "model_convert_failed", "conversion_failed", preflight + [MODEL]
    yield "model_convert_wrong", "readback failed", preflight + [MODEL] + PROBE
    yield "model_convert_occupied", "slot occupied", preflight
    yield "model_convert_changed", "changed model slot", preflight
    for mode in ("model_onnx_old", "model_onnx_withdrawn", "model_convert_fp32", "model_convert_old"):
        yield mode, "unsupported_model", preflight
    for mode, error, calls in [
        ("occupied", "slot occupied", 0), ("disk", "slot occupied", 0), ("active", "active model", 0),
        ("long", "existing metadata", 0),
        ("revision", "changed model slot", 0), ("missing", "management unavailable", 0),
        ("path", "Unsafe file name", 1), ("duplicate", "Duplicate model file", 1),
        ("truncated", "Invalid model chunk", 3), ("expired", "slot_changed", 3),
    ]:
        yield f"model_{mode}", error, preflight + [MODEL] * calls
    yield "edit_official", "", preflight + confirmed
    yield "edit_select", "", preflight + confirmed + PROBE
    yield "edit_initial", "", preflight + confirmed
    yield "edit_reload", "", preflight + confirmed
    yield "edit_short", "", preflight + confirmed
    yield "edit_long", "", preflight + confirmed
    yield "edit_active", "", PROBE + BEGIN
    for mode, error in {
        "noop": "", "busy": "Server Device", "pass": "passThrough", "instance": "Host or Worker",
        "missing": "settings unavailable", "stale": "configuration changed", "same_slot": "configuration changed", "replaced": "changed model slot",
        "unknown": "Unknown or changed", "gpu": "Unknown GPU", "pitch": "Pitch must",
        "protect": "Invalid protect", "ratio": "Invalid index", "detector": "Unsupported pitch",
        "chunk": "Invalid block", "non_f0": "non-F0", "no_index": "Missing RVC index",
        "official_protect": "Protect unavailable", "official_onnx": "PyTorch",
        "extra": "Invalid extra", "crossfade": "Invalid crossfade", "crossfade_large": "Invalid crossfade",
        "old_context": "settings unavailable", "context_changed": "configuration changed",
    }.items():
        yield f"edit_{mode}", error, preflight
    for mode, error in {"rejected": "rejected", "failed": "backend error", "http": "HTTP 409"}.items():
        yield f"edit_{mode}", error, preflight + [UPDATE]
    for mode, error in {
        "worker": "Host or Worker", "mid_busy": "Server Device", "mismatch": "readback failed",
        "fallback": "device readback failed",
    }.items():
        yield f"edit_{mode}", error, preflight + confirmed
    yield "ok", "", PROBE + BEGIN + [TEST, TEST] + BEGIN + [TEST]
    yield "official", "", BEGIN + [TEST]
    yield "silence", "", BEGIN + [TEST]
    yield "recovered", "", BEGIN + [TEST, STATUS] + BEGIN
    yield "stop_before", "", []
    yield "stop_info", "", PROBE
    yield "stop_audio", "", BEGIN + [TEST]
    yield "stop_wait", "", None
    yield "stale", "Stale VCC telemetry", None
    for mode, error in {
        "redirect": "HTTP 307", "oversize": "too large", "malformed": "Invalid VCC JSON",
        "wrong_host": "Incompatible VCC Host", "offline": "Worker not ready",
        "worker_failed": "Worker failed", "worker_absent": "Worker stopped", "worker_off": "Worker stopped",
        "lease_busy": "session_busy", "lease_bad": "Invalid Host session token",
        "lease_old": "Host session support required",
    }.items():
        yield mode, error, [STATUS]
    for mode in ["host_busy", "enabled", "started", "active", "owner"]:
        yield mode, "Server Device", PROBE
    for mode in ["mismatch", "failed", "unready", "wrong_f0"]:
        yield mode, "model not ready", PROBE
    for mode in ["input_rate", "output_rate"]:
        yield mode, "48000", PROBE
    yield "large_block", "block size", PROBE
    yield "small_block", "4096", PROBE
    yield "recording", "recordIO", PROBE
    yield "missing_epoch", "Incompatible VCC /info", PROBE
    yield "changed_pass", "passThrough", PROBE + PROBE
    yield "changed_file", "changed model slot", PROBE + PROBE
    for mode in ["changed_runtime", "changed_chunk", "changed_instance", "changed_worker", "changed_tuning"]:
        yield mode, "configuration changed", PROBE + PROBE
    yield "reset_busy", "HTTP 409 busy", BEGIN
    yield "reset_bad", "Invalid audio epoch", BEGIN
    for mode in ["reply_sequence", "reply_timestamp", "reply_epoch"]:
        yield mode, "Stale VCC", BEGIN + [TEST]
    yield "reply_stale", "HTTP 409 stale_session", BEGIN + [TEST]
    yield "reply_echo", "passThrough", BEGIN + [TEST]
    yield "reply_short", "frame count", BEGIN + [TEST]
    for mode in ["reply_one", "reply_odd", "reply_invalid"]:
        yield mode, "Invalid mono PCM", BEGIN + [TEST]


def main(executable):
    executable = str(Path(executable).resolve())
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            for number, (mode, error, expected) in enumerate(cases(), 1):
                server.scenario = mode
                server.requests = []
                server.leased = False
                server.settings = dict(modelSlotIndex=-1 if mode == "edit_initial" else 7,
                                       gpu=0, tran=0, indexRatio=0.0, protect=0.5,
                                       f0Detector="rmvpe", serverReadChunkSize=75)
                if mode.startswith("hybrid_"):
                    server.settings = hybrid_settings()
                if mode.startswith("device_"):
                    server.writes = []
                    server.polls = 0
                    active = int(mode in ("device_unplugged", "device_restarted", "device_busy"))
                    server.settings.update(enableServerAudio=active, serverAudioStated=active,
                                           inputSampleRate=48000, outputSampleRate=48000, serverAudioSampleRate=48000,
                                           serverInputDeviceId=-1 if mode in ("device_cycle", "device_hotplug", "device_mismatch") else 3,
                                           serverOutputDeviceId=-1 if mode == "device_cycle" else 8, serverMonitorDeviceId=-1,
                                           serverInputAudioGain=1.0, serverOutputAudioGain=1.0, serverMonitorAudioGain=0.0)
                if mode.startswith("model_nonf0_"):
                    server.settings.update(indexRatio=0.4, protect=0.2)
                if mode in {"edit_context", "edit_official_context", "edit_extra", "edit_crossfade",
                            "edit_crossfade_large", "edit_context_changed", "model_roundtrip"}:
                    server.settings.update(extraConvertSize=4096, crossFadeOverlapSize=4096, silentThreshold=0.003)
                with tempfile.TemporaryDirectory() as directory:
                    args = [executable, str(server.server_port), mode, error]
                    if mode.startswith("model_"):
                        server.assets = {"model": ("model.pth", b"m" * CHUNK + b"payload"),
                                         "index": ("索引.index", b"mock index"),
                                         "icon": ("声.png", b"mock cover"),
                                         "params": ("params.json", b"{}")}
                        server.item = None if mode in {"model_empty", "model_abort", "model_roundtrip"} else dict(
                            slotIndex=23, voiceChangerType="RVC", modelFile="model.pth", indexFile="索引.index",
                            iconFile="声.png", revision="1" * 64, name="fixture")
                        if mode == "model_long":
                            server.item["description"] = "旧" * 2049
                        if mode.startswith("model_int8_"):
                            server.item = None
                            wav = Path(directory) / "speech.wav"
                            rate = 8000 if mode.endswith("_rate") else 96000
                            channels = 3 if mode.endswith("_channels") else 2
                            width = 3 if mode.endswith("_bits") else 2
                            duration = 2 if mode.endswith("_short") else 31 if mode.endswith("_long") else 3
                            with wave.open(str(wav), "wb") as file:
                                file.setparams((channels, width, rate, 0, "NONE", ""))
                                file.writeframes(bytes(duration * rate * channels * width))
                            if mode.endswith("_truncated"):
                                wav.write_bytes(wav.read_bytes()[:-4])
                            if mode.endswith("_oversize"):
                                with wav.open("ab") as file:
                                    file.truncate(16 * CHUNK + 1)
                            server.assets = {"calibration": ("calibration.wav", wav.read_bytes())}
                        if mode.startswith("model_beatrice_"):
                            server.settings["dstId"] = 0
                            server.item = None
                            if mode in {"model_beatrice_only", "model_beatrice_dual", "model_beatrice_rejected",
                                        "model_beatrice_wrong", "model_beatrice_legacy", "model_beatrice_disabled"}:
                                if not mode.endswith(("_disabled", "_legacy")):
                                    server.settings["beatriceBackend"] = "beatrice-open" if mode.endswith("_only") else "beatrice"
                                server.item = dict(slotIndex=23, voiceChangerType="BeatriceV2", revision="1"*64,
                                                   name="voice", modelFile="voice.zip")
                            server.assets = {"model": ("voice.zip", b"PK-mock-archive")}
                        if mode.startswith(("model_onnx_", "model_convert_")):
                            server.item = None
                            server.assets["model"] = ("model.onnx", b"m"*CHUNK + b"onnx")
                        for name, content in server.assets.values():
                            (Path(directory) / name).write_bytes(content)
                        if mode == "model_roundtrip":
                            args = [executable, "--library-portable", str(server.server_port),
                                    "model.pth", "索引.index", "声.png", "output"]
                    subprocess.run(args, timeout=15, check=True, cwd=directory,
                                   creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
                if server.leased:
                    raise AssertionError((mode, "session not released"))
                if mode == "device_pending":
                    assert server.writes == [("enableServerAudio", "1"), ("serverAudioStated", "1")]
                    assert server.requests == PROBE * 2 + [UPDATE] + PROBE + [UPDATE] + PROBE * server.polls
                    assert server.polls > 1
                elif expected is None:
                    if not (1 <= len(server.requests) <= 21 and set(server.requests) == {STATUS}):
                        raise AssertionError((mode, server.requests))
                elif server.requests != expected:
                    raise AssertionError((mode, server.requests, expected))
            print(f"Passed {number} loopback backend cases")
        finally:
            server.shutdown()
            thread.join()


if __name__ == "__main__":
    main(sys.argv[1])
