#include "session.hpp"
#include "wav.hpp"
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace vc {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
namespace {
// Fast local rejection. The Host reservation also covers other transports
// and native clients running in other Windows sessions.
class Writer {
    HANDLE lock_;
public:
    explicit Writer(unsigned short port) {
        const auto name = L"Local\\VCNativeAudio-" + std::to_wstring(port);
        lock_ = CreateMutexW(nullptr, FALSE, name.c_str());
        if (!lock_) throw std::runtime_error("Cannot create session lock");
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(lock_);
            throw std::runtime_error("Native session already running on this port");
        }
    }
    Writer(const Writer&) = delete;
    ~Writer() { CloseHandle(lock_); }
};

void ensureRunning(const Stop& stop) {
    if (stop()) throw std::runtime_error("Cancelled");
}
void warm(BackendClient& client, const Stop& stop, const ServerInfo& host) {
    ensureRunning(stop);
    client.begin();
    ensureRunning(stop);
    // Hybrid accepts only its configured block length, including the 5760-frame preset.
    std::vector<float> tone(host.backend == "hybrid" ? host.blockFrames :
                            std::max<std::size_t>(6144, host.blockFrames));
    // Legacy measures RMS on a window ending *before* the crossfade.
    // At startup the history in that window is zero. Size the tone for
    // this dilution and prime a full window first if the overlap is large.
    const auto& tuning = host.tuning;
    const auto overlap = tuning.crossfadeFrames < 0 ? 4096 : tuning.crossfadeFrames;
    const double fraction = host.backend == "legacy"
        ? std::max(0., 1. - double(overlap)/tone.size()) : 1.;
    const double peak = std::max(.03, 1.55 * tuning.silentThreshold);
    const bool prime = host.backend == "legacy" && peak > .98 * std::sqrt(fraction);
    const auto amplitude = float(std::min(.98, prime ? peak : peak / std::sqrt(fraction)));
    for (std::size_t i = 0; i < tone.size(); ++i)
        tone[i] = amplitude * std::sin(6.2831853f * 210 * (i + 0.25f) / 48000);
    if (prime) {
        client.convert(tone.data(), tone.size());
        ensureRunning(stop);
    }
    client.convert(tone.data(), tone.size());
    ensureRunning(stop);
    client.begin(); // Discard the warm-up history before accepting actual samples.
    ensureRunning(stop);
}

Progress prepare(BackendClient& client, const Stop& stop, const Notify& report, const Options& options) {
    Progress progress;
    progress.phase = "connecting";
    report(progress);
    ensureRunning(stop);
    progress.host = options.shared ? client.acquireShared(options.sharedSlot,
        options.sharedPreview ? &*options.sharedPreview : nullptr, options.profile, options.runtime) : client.probe();
    if (!options.shared && (!options.profile.empty() || !options.runtime.empty() ||
        (progress.host.inference.runtimeControls && !progress.host.inference.beatrice))) {
        std::optional<Tuning> window;
        if (progress.host.hybridWindow && progress.host.tuningAvailable && options.recallWindow)
            window=options.recallWindow(progress.host);
        progress.phase="preparing";
        report(progress);
        ensureRunning(stop);
        progress.host=client.selectProfile(progress.host,options.profile,options.runtime,window?&*window:nullptr);
    }
    ensureRunning(stop);
    if (options.restore && progress.host.tuningAvailable)
        progress.host = options.restore(client, progress.host);
    ensureRunning(stop);
    progress.phase = "warming";
    report(progress);
    warm(client, stop, progress.host);
    progress.transport = client.binaryAudio() ? "pcm-v1" : "http";
    progress.phase = "running";
    return progress;
}

// A shared switch is provisional until the first captured packet succeeds.
// Exclusive changes retain the synthetic inference and reset sequence.
std::optional<ServerInfo> changeLive(BackendClient& client, const Stop& stop, const Options& o,
                                     const LiveCommand& command, Progress& p) {
    p.commandError.clear();
    std::string profile;
    try {
        if (command.slot >= 0 && command.tuning)
            throw std::invalid_argument("Select the model before editing its settings");
        if (command.slot >= 0 || command.tuning) {
            p.passthrough = false;
            client.pauseAudio();
            std::string runtime;
            if (command.slot>=0 && !o.shared && p.host.inference.runtimeControls && p.host.catalog)
                for (const auto& model:p.host.catalog->models)
                    if (model.slot==command.slot && !model.beatrice()) {
                        runtime=o.runtime;
                        profile=o.profile;
                    }
            auto next = command.slot >= 0
                ? client.selectModel(p.host, command.slot, command.backend,runtime,profile)
                : client.applySettings(p.host, *command.tuning);
            if (command.slot >= 0 && next.shared && next.slot != p.host.slot) {
                if (next.switchState != "pending" || next.blockFrames != p.host.blockFrames)
                    throw std::runtime_error("shared_switch_unconfirmed");
                client.begin();
                return next;
            }
            if (!next.shared && command.slot >= 0 && o.restore && next.tuningAvailable)
                next = o.restore(client, next);
            warm(client, stop, next);
            p.host = std::move(next);
        } else {
            client.begin(); // Also validate ownership and reset history on a local route change.
            if (command.passthrough) p.passthrough = *command.passthrough;
        }
    } catch (const std::exception& error) {
        ensureRunning(stop);
        p.passthrough = false;
        p.commandError = error.what();
        try {
            auto previous = client.restoreAudio(p.host,command.slot,profile);
            warm(client, stop, previous);
            p.host = std::move(previous);
        } catch (const std::exception& recovery) {
            ensureRunning(stop);
            throw std::runtime_error("Live change failed: " + p.commandError +
                                     ". Previous model could not be restored: " + recovery.what());
        }
    }
    ++p.commandCount;
    return {};
}

PlaybackPolicy playbackPolicy(const Options& o, const ServerInfo& host) {
    PlaybackPolicy policy;
    policy.autoClear = o.autoClear;
    policy.effects = o.effects;
    if (host.backend == "hybrid") {
        if (host.device == "CPU") policy.profile = PlaybackPolicy::cpu;
        else if (host.device == "CUDA" && !o.shared && !o.target.remote())
            policy.profile = PlaybackPolicy::localCuda;
    }
    return policy;
}

int bufferLimit(const Options& o, const ServerInfo& host) {
    // Always fit a full packet plus the largest startup cushion.
    return o.autoClear ? std::max(o.bufferLimitMs, int((host.blockFrames+47)/48)+100) : 3000;
}

std::vector<float> send(BackendClient& client, const std::vector<float>& data, Progress& p,
                        PlaybackMetrics playback = {}) {
    if (p.linkRtf >= 0) playback.previousRoundtrip = float(p.lastMs);
    ServerMetrics server;
    const auto start = Clock::now();
    auto changed = client.convert(data.data(), data.size(), playback, &server);
    // Stop can cancel a pending request. Publish both halves of the same
    // completed block together, including in the final stopped snapshot.
    p.server = server;
    p.lastMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    // Input duration determines whether we can keep up with capture. Some
    // backends return a variable number of samples after crossfading.
    p.linkRtf = p.rtf = p.lastMs * 48.0 / data.size();
    ++p.blocks;
    p.outputFrames += changed.size();
    p.peak = 0;
    for (float x : changed) p.peak = std::max(p.peak, std::abs(double(x)));
    return changed;
}

// Only the inference thread touches this policy, including WinHTTP's
// synchronous cancellation checks. The WASAPI producers/consumers never
// wait for a request and never manipulate another endpoint's cursor.
struct LiveBacklog {
    StreamControl& gate;
    AudioEngine* engine = nullptr;
    std::size_t limit = 0;
    std::uint64_t clearedDrops = 0;
    bool automatic = false;
    unsigned slow = 0;
    Clock::time_point lastReset{}, warningUntil{};

    bool expired() {
        if (gate.pending()) return true;
        const auto stats = engine->stats();
        if (stats.inputQueued <= limit && stats.inputDropped == clearedDrops)
            return false;
        if (lastReset != Clock::time_point{} && Clock::now()-lastReset < 1s) return false;
        automatic = engine->trimQuietBacklog();
        return automatic || gate.pending();
    }

    void measure(Progress& p) {
        slow = p.rtf > 1 ? std::min(3u, slow+1) : 0;
        if (slow == 3) warningUntil = Clock::now()+2s;
        p.overloaded = Clock::now() < warningUntil;
    }
};
}

void withWriter(unsigned short port, const std::function<void()>& fn) {
    Writer writer(port);
    fn();
}

Progress switchIdle(BackendClient& client,const Stop& stop,const Options& options,
                    const ServerInfo& previous,int slot,const std::string& backend) {
    Progress p;
    p.host=client.reservePrevious(previous);
    changeLive(client,stop,options,LiveCommand{slot,backend},p);
    return p;
}

static void verifyRun(BackendClient& client, Progress& p, const Stop& stop) {
    if (p.host.backend == "hybrid" || p.host.shared) {
        // A failed inference may be returned as silence. Inspect the Worker's
        // cumulative counter while we still hold the writer, before publishing.
        const auto end = client.probe();
        const std::string engine = p.host.backend=="hybrid"?"Hybrid":p.host.backend=="official"?"Official":"Legacy";
        if (end.instance != p.host.instance || end.generation != p.host.generation
            || end.backend != p.host.backend || end.slot != p.host.slot
            || !end.inference.sameExecution(p.host.inference)
            || end.modelInstance != p.host.modelInstance || !end.inferenceFailures
            || end.inferenceEpoch != p.host.inferenceEpoch)
            throw std::runtime_error(engine + " inference metrics changed or unavailable");
        if (end.inferenceFailures != p.host.inferenceFailures || end.hostFailures != p.host.hostFailures || !end.ready)
            throw std::runtime_error(engine + " inference failed during conversion");
        p.host.stageMs = end.stageMs;
        ensureRunning(stop);
    }
}

void benchmark(const Options& o, const Stop& stop, const Notify& report) {
    std::optional<Writer> writer;
    if (!o.shared) writer.emplace(o.port);
    BackendClient client(o.port, stop, o.target);
    Progress p;
    // Never select a model or persist a preset on the exclusive Worker.
    p.host = o.shared ? client.acquireShared(o.sharedSlot,
        o.sharedPreview ? &*o.sharedPreview : nullptr,o.profile,o.runtime) : client.probe();
    if (p.host.backend=="hybrid" && !p.host.inferenceFailures)
        throw std::runtime_error("Hybrid inference metrics unavailable");
    p.phase="warming";
    report(p);
    warm(client,stop,p.host);
    p.transport=client.binaryAudio()?"pcm-v1":"http";
    p.phase="running";
    std::vector<float> tone(p.host.blockFrames);
    std::vector<double> ms;
    double phase=0;
    bool audible=false;
    constexpr int count=40;
    p.totalFrames=count*tone.size();
    for (int i=0;i<count;++i) {
        ensureRunning(stop);
        for (float& x:tone) {
            const double t=double(p.inputFrames++)/48000;
            phase+=6.283185307*(183+38*std::sin(t*5))/48000;
            x=float((.17+.06*std::sin(t*9))*(std::sin(phase)+.35*std::sin(2*phase)));
        }
        send(client,tone,p);
        audible |= p.peak>0;
        ms.push_back(p.lastMs);
        if (p.linkRtf>1) ++p.test.late;
        report(p);
        // Limit offered load to one real-time session, including on shared servers.
        const auto due=Clock::now()+std::chrono::duration<double,std::milli>(tone.size()/48.-p.lastMs);
        while (i+1<count && Clock::now()<due) {
            ensureRunning(stop);
            std::this_thread::sleep_for(1ms);
        }
    }
    ensureRunning(stop);
    verifyRun(client,p,stop);
    if (!audible) throw std::runtime_error("No converted signal");
    std::sort(ms.begin(),ms.end());
    p.test.median=(ms[count/2-1]+ms[count/2])*.5;
    p.test.p95=ms[(count*95+99)/100-1];
    p.test.maximum=ms.back();
    p.test.complete=true;
    p.phase="probed";
    report(p);
}

void convertFile(const Options& o, const Stop& stop, const Notify& report) {
    InputProcessor dsp(o.processing);
    OutputProcessor effects(o.effects);
    std::optional<Writer> writer;
    if (!o.shared) writer.emplace(o.port);
    Wav wav(o.source, o.destination);
    BackendClient client(o.port, stop, o.target);
    auto p = prepare(client, stop, report, o);
    if (p.host.backend == "hybrid" && !p.host.inferenceFailures)
        throw std::runtime_error("Hybrid inference metrics unavailable");
    p.dsp = dsp.stats();
    p.totalFrames = wav.length();
    std::vector<float> samples(p.host.blockFrames);
    report(p);
    // File mode is lossless with respect to scheduling. Backpressure is applied
    // by reading only after the preceding reply has been written.
    std::size_t tail = 0;
    for (;;) {
        ensureRunning(stop);
        const auto n = wav.read(samples.data(), samples.size());
        if (!n) {
            if (!p.inputFrames) throw std::runtime_error("No input frames");
            // Drain the DSP before counting the backend's 500 ms tail.
            if (tail >= 24000 + dsp.delayFrames()) break;
            tail += samples.size();
        }
        p.inputFrames += n;
        std::fill(samples.begin() + n, samples.end(), 0.f);
        dsp.process(samples.data(), samples.size());
        p.dsp = dsp.stats();
        auto result = send(client, samples, p);
        ensureRunning(stop);
        for (auto& x : result) x = effects.sample(x);
        wav.append(result.data(), result.size());
        report(p);
    }
    ensureRunning(stop);
    verifyRun(client,p,stop);
    wav.commit();
    p.phase = "complete";
    report(p);
}

void stream(const Options& o, const Stop& stop, const Notify& report, StreamControl* control) {
    auto processing = o.processing;
    std::unique_ptr<AfxProcessor> afx, post;
    if (o.afx.enabled) {
        ensureRunning(stop);
        Progress loading;
        loading.phase = "afx";
        report(loading);
        validateAfx(o.afx);
        if (o.afx.route != AfxSettings::Route::Output) {
            afx = std::make_unique<AfxProcessor>(o.afx);
            processing.denoise = false;
        }
        ensureRunning(stop);
        if (o.afx.route != AfxSettings::Route::Input) {
            auto settings = o.afx;
            settings.rate = 48000;
            settings.dereverb = false;
            post = std::make_unique<AfxProcessor>(settings);
        }
        ensureRunning(stop);
    }
    InputProcessor dsp(processing);
    if (o.bufferLimitMs < 300 || o.bufferLimitMs > 3000)
        throw std::invalid_argument("Invalid buffer limit (300..3000 ms)");
    std::optional<Writer> writer;
    if (!o.shared) writer.emplace(o.port);
    std::atomic<bool> done{false};
    StreamControl local;
    auto& gate = control ? *control : local;
    // Cancel an in-flight /test on mute but never cancel reset's own begin().
    std::atomic<bool> converting{false};
    LiveBacklog backlog{gate};
    std::optional<ServerInfo> candidate;
    BackendClient client(o.port, [&]{ return done.load() || stop() ||
        (converting.load() && !candidate && gate.pending()); }, o.target);
    // A suspend even during warm-up cancels the original request to start
    // capture. Keep the engine alive until the last device callback exits.
    std::optional<AudioEngine> audio;
    Devices devices(true);
    auto p = prepare(client, stop, report, o);
    p.dsp = dsp.stats();
    p.bufferLimitMs = bufferLimit(o, p.host);
    backlog.limit = p.bufferLimitMs * 48;
    auto& engine = audio.emplace(p.host.blockFrames, !o.monitor.empty(), o.dry, gate, backlog.limit,
                                o.recordOutput, playbackPolicy(o, p.host));
    backlog.engine = &engine;
    engine.setGains(o.inGain, o.outGain, o.monitorGain);
    ensureRunning(stop);
    devices.start(engine, o.input, o.output, o.monitor);
    p.monitorOffline = devices.poll();
    std::atomic<bool> monitorOffline{p.monitorOffline};
    p.devices = devices.describe();
    report(p);
    ensureRunning(stop);
    const auto started = Clock::now();
    // The worker owns p. Sampling never blocks the device callbacks or
    // observes a partially updated response during the WinHTTP wait.
    std::mutex progressMutex;
    Progress latest = p;
    std::string currentDevices = p.devices;
    Clock::time_point flightStart{};
    const auto notify = [&](bool fromWorker) {
        std::lock_guard lock(progressMutex);
        // Wait for the worker to publish phase changes before sampling.
        if (!fromWorker && (latest.phase == "resetting") != gate.pending()) return;
        if (fromWorker) latest = p;
        auto snapshot = latest;
        snapshot.devices = currentDevices;
        snapshot.monitorOffline = monitorOffline.load();
        snapshot.engine = engine.stats();
        snapshot.inFlight = converting.load();
        if (snapshot.inFlight) {
            const auto elapsed = std::chrono::duration<double>(Clock::now()-flightStart).count();
            const auto ratio = elapsed * 48000 / snapshot.host.blockFrames;
            if (ratio > 1) snapshot.rtf = std::max(snapshot.rtf,ratio);
        }
        report(snapshot);
    };
    auto worker = std::async(std::launch::async, [&] {
        std::vector<float> samples(p.host.blockFrames);
        const Stop cancelled = [&]{ return done.load() || stop(); };
        auto nextPoll = Clock::now();
        bool interrupted = false;
        while (!done.load()) {
            std::optional<LiveCommand> command;
            if (o.nextCommand && Clock::now() >= nextPoll) {
                nextPoll = Clock::now() + 10ms;
                command = o.nextCommand();
                if (command) gate.requestReset();
            }
            if (backlog.expired()) {
                // A GUI command can have muted us between the poll and this
                // check. Never reopen a previously dry route ahead of it.
                const bool automatic = backlog.automatic && !gate.pending();
                if (!automatic) {
                    if (!command && o.nextCommand) command = o.nextCommand();
                    engine.flush();
                }
                // The UI can enqueue and mute between the periodic poll and
                // expired(). Do not resume the old route in that interval.
                if (!automatic && !command && o.nextCommand) command=o.nextCommand();
                gate.takeCalibration();
                dsp.reset();
                if (afx) afx->flush();
                if (post) post->flush();
                p.dsp = dsp.stats();
                backlog.clearedDrops = engine.stats().inputDropped;
                p.phase = "resetting";
                p.peak = p.lastMs = p.rtf = 0;
                p.linkRtf = -1;
                p.server = {};
                p.transport.clear();
                if (automatic) {
                    const auto now = Clock::now();
                    if (backlog.lastReset != Clock::time_point{} && now-backlog.lastReset < 5s)
                        backlog.warningUntil=now+3s;
                    p.overloaded = now < backlog.warningUntil;
                }
                notify(true);
                if (done.load() || stop()) break;
                // Recheck instance, worker, model, block size, and device
                // ownership. A failed reset remains muted until shutdown.
                if (command) {
                    // The Worker can still be processing a cancelled /test.
                    // Its /reset_audio shares the inference lock, settings do not.
                    if (interrupted && (command->slot >= 0 || command->tuning)) client.begin();
                    candidate = changeLive(client, cancelled, o, *command, p);
                    p.bufferLimitMs = bufferLimit(o, p.host);
                    backlog.limit = p.bufferLimitMs * 48;
                    engine.reconfigure(p.host.blockFrames, backlog.limit, p.passthrough, playbackPolicy(o, p.host));
                    samples.resize(p.host.blockFrames);
                } else {
                    try { client.begin(); }
                    catch (...) { gate.requestReset(); throw; }
                    ++p.resets;
                }
                interrupted = false;
                if (done.load() || stop()) break;
                if (automatic) {
                    ++p.autoResets;
                    backlog.lastReset = Clock::now();
                }
                backlog.automatic=false;
                backlog.slow=0;
                p.transport = client.binaryAudio() ? "pcm-v1" : "http";
                p.phase = "running";
                if (!automatic) engine.resume(candidate.has_value());
                notify(true);
                continue;
            }
            if (gate.takeCalibration()) {
                dsp.calibrate(engine.stats().inputQueued);
                p.dsp = dsp.stats();
                notify(true);
            }
            if (!engine.take(samples.data())) {
                std::this_thread::sleep_for(1ms);
                continue;
            }
            p.inputFrames += samples.size();
            if (afx) {
                const auto startFx = Clock::now();
                afx->process(samples.data(), samples.size(), o.liveAfxStrength ? o.liveAfxStrength() : o.afx.strength);
                p.afxBlockMs = std::chrono::duration<double, std::milli>(Clock::now()-startFx).count();
                p.afxDelayMs = afx->delayMs();
            }
            dsp.process(samples.data(), samples.size());
            p.dsp = dsp.stats();
            std::vector<float> changed;
            {
                std::lock_guard lock(progressMutex);
                latest.dsp = p.dsp;
                flightStart = Clock::now();
                converting = true;
            }
            try {
                const auto stats = engine.stats();
                changed = send(client, samples, p, {-1, float(stats.mainQueued) / 48,
                    o.monitor.empty() || monitorOffline.load() ? -1.f : float(stats.monitorQueued) / 48,
                    float(stats.inputDropped)});
                if (candidate) {
                    // Keep both outputs empty until we know which graph survived.
                    // Do not abort this one packet for a local backlog reset.
                    p.host = client.confirmSharedSwitch(p.host, *candidate);
                    if (p.host.switchState == "failed") {
                        std::fill(changed.begin(), changed.end(), 0.f);
                        p.peak = 0;
                        p.commandError = "shared_switch_failed";
                    }
                    candidate.reset();
                    ++p.commandCount;
                }
            } catch (const std::exception& error) {
                converting = false;
                if (std::string(error.what()) != "Cancelled" || !gate.pending()) {
                    gate.requestReset();
                    throw;
                }
                if (done.load() || stop()) break;
                interrupted = true;
                ++p.resetDiscarded;
                continue;
            }
            converting = false;
            if (done.load() || stop()) break;
            backlog.measure(p);
            // Only an explicit mute can discard a completed response.
            // Automatic cleanup checks both queues after publication.
            if (gate.pending()) {
                ++p.resetDiscarded;
                continue;
            }
            if (post) {
                const auto startFx = Clock::now();
                post->process(changed.data(), changed.size(), o.liveAfxStrength ? o.liveAfxStrength() : o.afx.strength);
                p.afxBlockMs = (afx ? p.afxBlockMs : 0) +
                    std::chrono::duration<double, std::milli>(Clock::now()-startFx).count();
                p.afxDelayMs = (afx ? afx->delayMs() : 0) + post->delayMs();
            }
            engine.publish(changed.data(), changed.size(), (afx || post) ? 0 : p.lastMs);
            notify(true);
        }
    });
    try {
        auto last = Clock::now();
        while (!stop() && worker.wait_for(control ? 25ms : 50ms) != std::future_status::ready) {
            auto now = Clock::now();
            if (o.seconds && now - started >= std::chrono::seconds(o.seconds)) break;
            if (now - last > 2s) throw std::runtime_error("Clock discontinuity. Restart the session.");
            last = now;
            const bool offline = devices.poll();
            if (offline != monitorOffline.load()) {
                std::lock_guard lock(progressMutex);
                monitorOffline.store(offline);
                currentDevices = devices.describe();
            }
            if (o.liveGains) {
                float input = o.inGain, main = o.outGain, monitor = o.monitorGain;
                o.liveGains(input, main, monitor);
                engine.setGains(input, main, monitor);
            }
            if (control) notify(false);
        }
    } catch (...) {
        done.store(true);
        devices.stop();
        worker.wait();
        throw;
    }
    done.store(true);
    devices.stop(); // Close hardware before waiting on an outstanding HTTP request.
    try {
        worker.get();
    } catch (const std::exception& error) {
        if (std::string(error.what()) != "Cancelled") throw;
    }
    p.engine = engine.stats();
    p.devices = currentDevices;
    p.monitorOffline = monitorOffline.load();
    p.phase = "stopped";
    report(p);
}
}
