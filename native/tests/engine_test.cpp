#include "engine.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

using vc::AudioEngine;
using Buffer = std::vector<float>;

#define CHECK(test) do { if (!(test)) throw std::runtime_error(#test); } while (false)

bool uniform(const Buffer& b, float expected) {
    return std::all_of(b.begin(), b.end(), [expected](float v) { return v == expected; });
}

double rms(const Buffer& samples, size_t start, size_t count) {
    double sum = 0;
    for (size_t i = start; i < start + count; ++i) sum += double(samples[i])*samples[i];
    return std::sqrt(sum/count);
}

float sine(double hz, size_t index) {
    return float(std::sin(6.283185307179586 * hz * index / 48000));
}

void filtersAndBypass() {
    for (const auto settings : {vc::Processing{false, -.01f}, vc::Processing{false, .501f},
            vc::Processing{false, std::numeric_limits<float>::quiet_NaN()},
            vc::Processing{false, 0, 19}, vc::Processing{false, 0, 2001},
            vc::Processing{false, 0, 0, 999}, vc::Processing{false, 0, 0, 20001},
            vc::Processing{false, 0, 1500, 1500}, vc::Processing{false, 0, 2000, 1000}}) {
        try {
            vc::InputProcessor invalid(settings);
            CHECK(false);
        } catch (const std::invalid_argument&) {}
    }
    vc::InputProcessor bypass({});
    Buffer samples(48000);
    for (size_t i = 0; i < samples.size(); ++i) samples[i] = sine(250, i);
    auto copy = samples;
    bypass.process(copy.data(), copy.size());
    CHECK(copy == samples && bypass.delayFrames() == 0 && bypass.stats().gateOpen);
    CHECK(std::abs(bypass.stats().inputRms - std::sqrt(.5)) < .00001);
    auto response = [](int high, int low, double hz) {
        vc::InputProcessor filter({false, 0, high, low});
        Buffer block(24000);
        for (size_t i = 0; i < block.size(); ++i) block[i] = .5f * sine(hz,i);
        filter.process(block.data(), block.size());
        return rms(block, 12000, 12000) / (.5*std::sqrt(.5));
    };
    CHECK(response(400,0,40) < .02);
    CHECK(response(40,0,400) > .98);
    CHECK(response(0,2000,16000) < .02);
    CHECK(response(0,16000,2000) > .98);
    CHECK(response(70,7500,1000) > .98);
    CHECK(std::abs(response(20,20000,20)-std::sqrt(.5)) < .001);
}

void gateAndCalibration() {
    vc::InputProcessor dsp({false, .05f});
    vc::StreamControl control;
    control.requestCalibration();
    AudioEngine engine(960, true, true, control);
    CHECK(!control.takeCalibration());
    Buffer src(960,.02f), packet(960), dry(960);
    engine.capture(src.data(), src.size());
    CHECK(engine.take(packet.data()));
    dsp.process(packet.data(), packet.size());
    CHECK(uniform(packet, 0) && !dsp.stats().gateOpen);
    CHECK(std::abs(dsp.stats().inputRms - .02f) < .00001f);
    engine.render(true, dry.data(), dry.size()); // startup cushion
    engine.render(true, dry.data(), dry.size());
    CHECK(dry == src); // A closed gate never silences the dry path.

    packet.assign(960,.2f);
    dsp.process(packet.data(), packet.size());
    CHECK(dsp.stats().gateOpen && packet[0] == 0 && packet.back() == .2f);
    CHECK(packet[90] > 0 && packet[90] < .2f);
    packet.assign(9600,.01f);
    dsp.process(packet.data(), packet.size());
    CHECK(packet[3000] == .01f && packet[6000] > 0 && packet[6000] < .01f);
    CHECK(!dsp.stats().gateOpen && !packet.back());

    control.requestCalibration();
    control.requestCalibration();
    CHECK(control.takeCalibration() && !control.takeCalibration());
    dsp.calibrate(24000);
    packet.assign(24000,.4f); // Already queued when requested.
    dsp.process(packet.data(), packet.size());
    CHECK(dsp.stats().calibrating && !dsp.stats().calibrated);
    packet.assign(48000,.007f);
    std::fill_n(packet.begin(),4800,.35f); // Short bump in the quiet interval.
    dsp.process(packet.data(), packet.size()-1);
    CHECK(dsp.stats().calibrating && dsp.stats().threshold == .05f);
    dsp.process(&packet.back(), 1);
    CHECK(dsp.stats().calibrated && !dsp.stats().calibrating);
    CHECK(std::abs(dsp.stats().threshold - .014f) < .00001f);
    packet.assign(960,.02f);
    dsp.process(packet.data(), packet.size());
    CHECK(dsp.stats().gateOpen && packet.back() == .02f);
    dsp.reset();
    CHECK(!dsp.stats().gateOpen && !dsp.stats().inputRms && dsp.stats().calibrated);
    CHECK(std::abs(dsp.stats().threshold - .014f) < .00001f);
    dsp.calibrate();
    dsp.reset();
    CHECK(!dsp.stats().calibrating);
}

void suppressionAndContinuity() {
    constexpr size_t speech = 72000, end = speech + 33600;
    Buffer noise(end), clean(end), input(end+24000);
    std::uint32_t seed = 7;
    for (size_t i=0; i<end; ++i) {
        seed = seed*1664525u + 1013904223u;
        noise[i] = .045f * ((seed >> 8) / 8388608.f - 1) + .02f * sine(5600,i);
        if (i >= speech)
            clean[i] = .15f*sine(267,i) + .08f*sine(534,i) + .04f*sine(801,i);
        input[i] = noise[i] + clean[i];
    }
    vc::InputProcessor dsp({true});
    auto filtered = input;
    dsp.process(filtered.data(), filtered.size());
    const size_t delay = dsp.delayFrames();
    CHECK(delay == 512);
    CHECK(!rms(filtered,0,delay));
    CHECK(!rms(filtered,end+2048,1000));
    CHECK(rms(filtered,48000+delay,22000) < .7 * rms(noise,48000,22000));
    Buffer residual(end);
    for (size_t i=speech; i<end; ++i) residual[i] = filtered[i+delay] - clean[i];
    const auto relative = rms(residual,speech+2400,30000)/rms(noise,speech+2400,30000);
    std::cout << "Mixed signal residual RMS / unprocessed noise RMS: " << relative << '\n';
    CHECK(relative < .75); // Muting the voiced portion would also fail this test.

    // Preserve overlap, detector and filter state across arbitrary packet
    // sizes. Clearing a live stream must also remove all latent samples.
    vc::InputProcessor chain({true,.01f,80,14000});
    auto first = input, split = input;
    chain.process(first.data(), first.size());
    chain.reset();
    for (size_t i=0; i<split.size();) {
        const size_t count = std::min(split.size()-i,size_t(1 + (i%1023)));
        chain.process(split.data()+i,count);
        i+=count;
    }
    CHECK(split == first);
    Buffer pulse(4000,.7f), silence(4096);
    chain.process(pulse.data(),pulse.size());
    chain.reset();
    chain.process(silence.data(),silence.size());
    CHECK(uniform(silence,0) && !chain.stats().gateOpen);
}

void inputAndReset() {
    for (auto n : {0, 127, 48001}) {
        try {
            AudioEngine invalid(n, false);
            CHECK(false);
        } catch (const std::invalid_argument&) {}
    }
    AudioEngine engine(128, false);
    engine.setGains(0.5f, 0.5f, 1.f);
    Buffer source(256), dest(128, -1);
    for (unsigned i = 0; i < source.size(); ++i) source[i] = i / 256.f;
    // Irregular input sizes, including reads across the ring boundary.
    for (int i = 0; i < 500; ++i) {
        engine.capture(source.data(), 103);
        CHECK(!engine.take(dest.data()));
        engine.capture(source.data() + 103, 153);
        for (int part : {0, 1}) {
            CHECK(engine.take(dest.data()));
            for (int j = 0; j < 128; ++j) CHECK(dest[j] == source[128 * part + j] * 0.5f);
        }
    }
    engine.capture(source.data(), 64);
    engine.publish(source.data(), source.size());
    engine.render(true, dest.data(), dest.size());
    CHECK(uniform(dest, 0) && engine.stats().monitorQueued == 0);
    engine.reset();
    CHECK(!engine.take(dest.data()) && uniform(dest, 0));
    CHECK(engine.stats().inputQueued == 0 && engine.stats().mainQueued == 0);
    source[0] = std::numeric_limits<float>::quiet_NaN();
    source[1] = 4;
    source[2] = -4;
    engine.capture(source.data(), 128);
    CHECK(engine.take(dest.data()));
    CHECK(dest[0] == 0 && dest[1] == 1 && dest[2] == -1 && dest[3] == source[3] / 2);
}

void effects() {
    vc::OutputProcessor limiter({true,false,false}), comp({false,true,false}), de({false,false,true});
    for (float x : {0.f,1.f/32768,-.1f,.8f}) CHECK(limiter.sample(x)==x);
    CHECK(limiter.sample(10)<.98f && limiter.sample(-10)>-.98f);
    CHECK(limiter.sample(1)<limiter.sample(10));
    for(int i=0;i<4800;++i) {
        comp.sample(.8f);
        de.sample(i%2?.6f:-.6f);
    }
    CHECK(comp.sample(.8f)<.5f && std::abs(de.sample(-.6f))<.5f);
    de.reset();
    CHECK(de.sample(1.f/32768)==1.f/32768);
    for (bool dry:{false,true}) {
        vc::StreamControl control;
        vc::PlaybackPolicy policy;
        policy.effects.limiter=true;
        AudioEngine engine(960,true,dry,control,28800,{},policy);
        engine.setGains(1,10,10);
        Buffer in(960,.9f), out(960);
        engine.capture(in.data(),960);
        CHECK(engine.take(out.data()));
        engine.publish(in.data(),960);
        for(bool ear:{false,true}) {
            engine.render(ear,out.data(),960);
            engine.render(ear,out.data(),960);
            CHECK(uniform(out,dry && ear?1.f:limiter.sample(9.f)));
        }
        control.requestReset();
        engine.reconfigure(960,28800,true,policy);
        engine.resume();
        engine.capture(in.data(),960);
        engine.render(false,out.data(),960);
        engine.render(false,out.data(),960);
        CHECK(uniform(out,1.f)); // Direct main output bypasses the wet limiter.
    }
    vc::OutputProcessor talk({true,true,true});
    for (int i=0;i<4800;++i) talk.sample(i%2?9.f:-9.f);
    for (int i=0;i<48000;++i) talk.sample(0);
    CHECK(talk.sample(0)==0);
    CHECK(talk.sample(1.f/32768)==1.f/32768);
}

void boostedGains() {
    for (bool dry : {false, true}) {
        AudioEngine engine(960, true, dry);
        Buffer input(960, 1.f / 128), converted(960, -1.f / 16), out(960);
        auto verify = [&](float mic, float main, float monitor) {
            engine.capture(input.data(), input.size());
            CHECK(engine.take(out.data()) && uniform(out, mic));
            engine.publish(converted.data(), converted.size());
            for (bool ear : {false, true}) {
                engine.render(ear, out.data(), out.size());
                CHECK(uniform(out, 0));
                engine.render(ear, out.data(), out.size());
                CHECK(uniform(out, ear ? monitor : main));
            }
            engine.reset();
        };
        engine.setGains(10, 10, 10);
        verify(10.f / 128, -10.f / 16, dry ? 100.f / 128 : -10.f / 16);
        engine.setGains(11, 20, 11);
        verify(10.f / 128, -10.f / 16, dry ? 100.f / 128 : -10.f / 16);
        engine.setGains(-1, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN());
        verify(0, 0, 0);
        engine.setGains(10, 10, 10);
        input.assign(960, .75f);
        converted.assign(960, -.75f);
        verify(1, -1, dry ? 1 : -1);
    }
}

void routesAndRecovery() {
    for (bool dry : {false, true}) {
        AudioEngine engine(960, true, dry);
        engine.setGains(0.5f, 0.25f, 0.5f);
        Buffer input(960, 0.5f), converted(960, -0.5f), out(960, 1);
        engine.capture(input.data(), 960);
        engine.publish(converted.data(), 960);
        engine.render(false, out.data(), out.size());
        CHECK(uniform(out, 0));
        engine.render(false, out.data(), out.size());
        CHECK(uniform(out, -0.125f));
        CHECK(engine.stats().monitorQueued == 960);
        engine.render(true, out.data(), out.size());
        CHECK(uniform(out, 0));
        engine.render(true, out.data(), out.size());
        CHECK(uniform(out, dry ? 0.125f : -0.25f));
        for (int i = 0; i < 10; ++i) {
            engine.render(false, out.data(), 960);
            CHECK(uniform(out, 0));
        }
        CHECK(engine.stats().mainUnderruns == 1 && engine.stats().monitorUnderruns == 0);
        CHECK(engine.stats().mainPpm == 0);
        engine.publish(input.data(), 960);
        Buffer restart(1680);
        engine.render(false, restart.data(), restart.size());
        CHECK(restart[1439] == 0 && restart[1440] == 0.125f && restart.back() == 0.125f);
        engine.reset();
        const auto stats = engine.stats();
        CHECK(!stats.mainQueued && !stats.monitorQueued && !stats.mainUnderruns);
        CHECK(stats.mainPpm == 0 && stats.monitorPpm == 0);
        engine.render(true, out.data(), 960);
        CHECK(uniform(out, 0));
        // New audio carries a different value from the interrupted stream.
        // Reset also removes the extra 10 ms of post-loss startup buffering.
        Buffer fresh(960, -1);
        engine.capture(fresh.data(), 960);
        engine.publish(fresh.data(), 960);
        CHECK(engine.take(out.data()) && uniform(out, -0.5f));
        for (bool monitor : {false, true}) {
            engine.render(monitor, out.data(), 960);
            CHECK(uniform(out, 0));
            engine.render(monitor, out.data(), 960);
            CHECK(uniform(out, monitor && !dry ? -0.5f : -0.25f));
        }
    }
}

void liveReset() {
    vc::StreamControl control;
    for (bool dry : {false, true}) {
        AudioEngine engine(960, true, dry, control);
        CHECK(!control.pending());
        engine.setGains(0.5f, 1.f, 0.5f);
        Buffer old(960, 0.5f), fresh(960, -0.5f), out(960);
        engine.capture(old.data(), 960);
        engine.publish(old.data(), 960);
        for (bool monitor : {false, true}) engine.render(monitor, out.data(), 960);
        CHECK(engine.stats().inputQueued && engine.stats().mainQueued && engine.stats().monitorQueued);
        control.requestReset();
        control.requestReset(); // coalesce
        CHECK(!engine.take(out.data()));
        for (bool monitor : {false, true}) {
            engine.render(monitor, out.data(), 960);
            CHECK(uniform(out, 0)); // muted before any worker action
        }
        engine.flush();
        engine.capture(old.data(), 960);
        engine.publish(old.data(), 960); // stale reply
        const auto empty = engine.stats();
        CHECK(!empty.inputQueued && !empty.mainQueued && !empty.monitorQueued);
        CHECK(!empty.mainPpm && !empty.monitorPpm && control.pending());
        engine.resume();
        engine.capture(fresh.data(), 960);
        CHECK(engine.take(out.data()) && uniform(out, -0.25f));
        engine.publish(fresh.data(), 960);
        for (bool monitor : {false, true}) {
            engine.render(monitor, out.data(), 960);
            CHECK(uniform(out, 0)); // re-prefill
            engine.render(monitor, out.data(), 960);
            CHECK(uniform(out, monitor ? (dry ? -0.125f : -0.25f) : -0.5f));
        }
        engine.render(false, out.data(), 960);
        control.requestReset();
        engine.flush();
        CHECK(engine.stats().mainUnderruns == 1); // retain session counters
        // Stop during a reset, then reuse the control with another session.
    }
}

void threadedReset() {
    vc::StreamControl control;
    AudioEngine engine(960, true, true, control);
    std::atomic<bool> quit{false}, leaked{false};
    std::atomic<unsigned> mutedCalls{0}, generation{0};
    Buffer packet(960, 0.25f);
    std::thread capture([&] {
        while (!quit.load()) engine.capture(packet.data(), packet.size());
    });
    const auto render = [&](bool monitor) {
        Buffer out(480);
        while (!quit.load()) {
            const auto before = generation.load();
            engine.render(monitor, out.data(), out.size());
            if (before % 2 && before == generation.load()) {
                if (!uniform(out, 0)) leaked.store(true);
                ++mutedCalls;
            }
        }
    };
    std::thread main(render, false), monitor(render, true);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (unsigned i = 0; i < 100; ++i) {
        engine.publish(packet.data(), packet.size());
        control.requestReset();
        ++generation;
        engine.flush();
        while (mutedCalls.load() < 100 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        ++generation;
        engine.resume();
    }
    quit.store(true);
    capture.join();
    main.join();
    monitor.join();
    CHECK(mutedCalls.load() >= 100 && !leaked.load());
}

void liveBacklog() {
    vc::StreamControl gate;
    AudioEngine engine(9600,true,false,gate,28800);
    Buffer out(9600);
    for (int i=1;i<=4;++i) {
        Buffer packet(9600,i/8.f);
        if (i<4) engine.capture(packet.data(),packet.size());
        engine.publish(packet.data(),packet.size());
    }
    for (int i=1;i<=3;++i) CHECK(engine.take(out.data()) && uniform(out,i/8.f));
    CHECK(!engine.stats().inputDropped && !engine.stats().inputQueued);
    engine.render(false,out.data(),480);
    const auto stats=engine.stats();
    CHECK(!stats.mainDropped && stats.mainQueued==38400 && !engine.trimQuietBacklog());
    CHECK(!stats.monitorDropped && stats.monitorQueued==38400);
    std::fill(out.begin(),out.end(),0.f); // Only 480 frames were rendered into the previous voiced block.
    for (int i=0;i<5;++i) engine.capture(out.data(),out.size());
    CHECK(engine.stats().inputQueued==48000 && !engine.stats().inputDropped);
    CHECK(engine.take(out.data()) && engine.take(out.data()));
    for (int i=0;i<10;++i) engine.render(false,out.data(),4800);
    CHECK(!engine.trimQuietBacklog()); // monitor still contains speech
    for (int i=0;i<9;++i) engine.render(true,out.data(),4800);
    CHECK(!engine.trimQuietBacklog()); // less than 50 ms of silence
    engine.render(true,out.data(),2400);
    CHECK(engine.trimQuietBacklog());
    CHECK(!gate.pending() && !engine.stats().inputQueued);
    Buffer silence(9600);
    for (int i=0;i<4;++i) engine.publish(silence.data(),silence.size());
    engine.render(false,out.data(),2400);
    engine.render(false,out.data(),480);
    CHECK(engine.stats().mainDropped>0 && !engine.stats().monitorDropped);
    CHECK(gate.requestReset() && !gate.requestReset());
    engine.flush();
    CHECK(!engine.stats().inputQueued && !engine.stats().monitorQueued && !engine.stats().mainQueued);
    engine.resume();
}

void speechSafeReset() {
    vc::StreamControl gate;
    AudioEngine engine(4800,false,false,gate,14400);
    Buffer out(4800), speech(4800,.12f), silence(4800);
    engine.render(false,out.data(),out.size());
    engine.capture(speech.data(),speech.size());
    for (int i=0;i<10;++i) engine.capture(silence.data(),silence.size());
    CHECK(!engine.trimQuietBacklog()); // all outputs empty, queued speech
    CHECK(engine.take(out.data()) && uniform(out,.12f));
    for (int i=0;i<2;++i) CHECK(engine.take(out.data()));
    CHECK(!engine.trimQuietBacklog()); // 200 ms between syllables
    CHECK(engine.take(out.data()));
    engine.publish(silence.data(),silence.size());
    CHECK(engine.trimQuietBacklog() && !gate.pending());
    // A fresh attack while the server is resetting must survive both trims.
    engine.capture(speech.data(),speech.size());
    CHECK(engine.take(out.data()) && uniform(out,.12f));
    engine.publish(speech.data(),speech.size());
    engine.render(false,out.data(),out.size());
    CHECK(out.back()>.11f);
    CHECK(gate.requestReset());
    engine.flush();
    CHECK(!engine.stats().inputQueued && !engine.stats().mainQueued);
}

void overload() {
    AudioEngine engine(960, true);
    Buffer source(960), out(960);
    for (int n = 1; n <= 100; ++n) {
        std::fill(source.begin(), source.end(), n / 128.f);
        engine.capture(source.data(), 960);
        engine.publish(source.data(), 960);
        engine.render(false, out.data(), 960); // No monitor reader, no input consumer.
        CHECK(engine.stats().mainQueued <= 2 * 960);
    }
    CHECK(engine.take(out.data()) && uniform(out, 3 / 128.f));
    const auto stats = engine.stats();
    CHECK(stats.inputDropped == 99 * 960 && stats.inputQueued == 0);
    CHECK(stats.monitorDropped > 0 && stats.monitorQueued <= 7 * 960);
    CHECK(stats.mainDropped == 0 && stats.mainUnderruns == 0);
    engine.render(true, out.data(), 960);
    CHECK(engine.stats().monitorDropped > stats.monitorDropped);
    CHECK(engine.stats().monitorQueued <= 2 * 960);
    engine.reset();
    CHECK(!engine.stats().inputDropped && !engine.stats().monitorDropped);
    // An overloaded server delivers half the expected rate. Report gaps
    // instead of pretending that a drift adjustment can recover the audio.
    for (int n = 0; n < 200; ++n) {
        if (n % 2 == 0) engine.publish(source.data(), 960);
        engine.render(false, out.data(), 960);
    }
    CHECK(engine.stats().mainUnderruns > 20);
}

void drift(vc::PlaybackPolicy::Profile profile, int jitterFrames, bool switching = false) {
    // Ten simulated minutes, +220/-160 ppm source-to-device mismatch.
    vc::StreamControl control;
    AudioEngine engine(9600, true, false, control, 48000, {}, {profile});
    Buffer packet(9600, 0.25f), out(480);
    double mainTime = 0, monTime = 0, arrival = 0;
    double mainPpm = 0, monPpm = 0;
    double mainSum = 0, monSum = 0;
    int mainCount = 0, monCount = 0;
    int seq = 0;
    while (std::min(mainTime, monTime) < 600 * 48000) {
        if (arrival <= std::min(mainTime, monTime)) {
            // Hold the extra playout lead across a cold build. Both sinks
            // must keep locking to their own clocks, including after commit.
            if (switching && (seq == 600 || seq == 1300)) engine.reserveSwitch(seq == 600);
            engine.publish(packet.data(), packet.size());
            ++seq;
            arrival = seq * 9600.0 + (seq * 173 % (jitterFrames + 1));
            continue;
        }
        const bool monitor = monTime < mainTime;
        const int period = monitor ? 211 : 480;
        auto& time = monitor ? monTime : mainTime;
        engine.render(monitor, out.data(), period);
        if (time > 2880) CHECK(std::all_of(out.begin(), out.begin() + period,
                                         [](float x) { return x == 0.25f; }));
        const auto stats = engine.stats();
        auto& last = monitor ? monPpm : mainPpm;
        const double ppm = monitor ? stats.monitorPpm : stats.mainPpm;
        CHECK(std::abs(ppm) <= 500);
        CHECK(std::abs(ppm - last) <= period * 50.0 / 48000 + 1e-8);
        last = ppm;
        if (switching && time > 140 * 48000 && time < 250 * 48000) {
            CHECK(std::abs(ppm - (monitor ? -160 : 220)) < 75);
        }
        if (time >= 480 * 48000) {
            (monitor ? monSum : mainSum) += ppm;
            ++(monitor ? monCount : mainCount);
        }
        time += period * (monitor ? 0.99984 : 1.00022);
    }
    const auto stats = engine.stats();
    const double mainMean = mainSum / mainCount, monMean = monSum / monCount;
    std::cout << "600 s simulation, last 120 s mean: main " << mainMean
              << ", monitor " << monMean << " ppm\n";
    CHECK(std::abs(mainMean - 220) < 10 && std::abs(monMean + 160) < 10);
    CHECK(!stats.mainUnderruns && !stats.monitorUnderruns);
    CHECK(!stats.mainDropped && !stats.monitorDropped);
    CHECK(!stats.mainTrimmed && !stats.monitorTrimmed);
}

void coldSwitchJitter() {
    {
        vc::StreamControl control;
        AudioEngine engine(48000, false, false, control, 52800, {}, {vc::PlaybackPolicy::cpu});
        Buffer out(480), voice(52817, .25f);
        for (int i = 0; i < 16; ++i) engine.render(false, out.data(), out.size());
        std::fill_n(voice.begin(), 17, 0.f);
        engine.publish(voice.data(), voice.size());
        engine.render(false, out.data(), out.size());
        CHECK(engine.stats().mainDropped == 0);
    }
    for (const int ticks : {20, 40, 100}) {
        const size_t frames = 480 * ticks;
        vc::StreamControl control;
        const bool split = ticks == 40;
        AudioEngine engine(frames, true, false, control, frames + 4800, {},
                           {split ? vc::PlaybackPolicy::standard : vc::PlaybackPolicy::cpu});
        Buffer voice(frames, .25f), main(480), monitor(480);
        int seq = 0;
        // This is the first packet ready for inference. Capture continues
        // while a slow reply is outstanding, then the worker catches up.
        engine.capture(voice.data(), voice.size());
        const bool longBlock = ticks == 100;
        // On a split CPU + GPU route a 400 ms packet took 667 ms during
        // warmup. Also exercise one-second blocks and the old ContentVec
        // being released three packets after a 200 ms commit.
        const int late = longBlock || split ? 14 : 21;
        const int delay = split ? 27 : longBlock ? 29 : 21;
        for (int tick = 0; tick < 44 * ticks; ++tick) {
            while (tick >= seq*ticks + (seq == late ? delay : 0)) {
                CHECK(engine.take(voice.data()));
                if (seq == 4) engine.reserveSwitch(true, frames, true, split ? .97 : .5);
                if (seq == 18) engine.reserveSwitch(false);
                engine.publish(voice.data(), frames);
                ++seq;
            }
            engine.capture(voice.data(), 480);
            engine.render(false, main.data(), main.size());
            engine.render(true, monitor.data(), monitor.size());
            CHECK(main == monitor);
            if (tick >= 10) CHECK(std::all_of(main.begin(), main.end(), [](float x) {return x == .25f;}));
        }
        const auto counters = engine.stats();
        CHECK(!counters.mainUnderruns && !counters.monitorUnderruns);
        CHECK(!counters.mainDropped && !counters.monitorDropped);
        CHECK(!counters.inputDropped);
        CHECK(counters.mainQueued < 7200);
    }
}

void liveSwitchOnset() {
    // Reproduce a 200 ms OpenVINO GPU stream. The command lands at the
    // end of digital silence, just before four expensive onset packets.
    vc::StreamControl gate;
    AudioEngine engine(9600, true, false, gate, 28800);
    Buffer blank(9600), speech(9600, .25f), main(480), monitor(480);
    bool voiced = false;
    int first = -1;
    for (int tick=0; tick<240; ++tick) {
        if (tick==0 || tick==4 || tick==14) engine.publish(blank.data(), blank.size());
        if (tick==14) engine.reserveSwitch(true, 9600, true);
        if (tick==60 || tick==85 || tick==110 || tick==133 ||
            (tick>=150 && (tick-150)%20==0)) {
            speech[0] = tick==60 ? .03125f : .25f;
            engine.publish(speech.data(), speech.size());
        }
        if (tick==153) engine.reserveSwitch(false);
        engine.render(false, main.data(), main.size());
        engine.render(true, monitor.data(), monitor.size());
        CHECK(main==monitor);
        for (float sample : main) {
            if (!voiced && sample>0.f) {
                voiced=true;
                first=tick;
            }
            if (voiced) CHECK(sample>0.f);
        }
    }
    const auto stats=engine.stats();
    CHECK(first>=60 && first<=82);
    CHECK(!stats.mainDropped && !stats.monitorDropped);
    CHECK(!stats.mainUnderruns && !stats.monitorUnderruns);
    // Even one nonzero sample at the end of a breath rules out insertion.
    AudioEngine edge(9600, true, false, gate, 28800);
    blank.back()=1.f/32768;
    edge.publish(blank.data(), blank.size());
    edge.reserveSwitch(true,9600,true);
    CHECK(edge.stats().mainQueued==blank.size());
    CHECK(edge.stats().monitorQueued==blank.size());
}

void cpuJitterReserve() {
    for (const int batch : {5760, 9600}) {
        vc::StreamControl control;
        AudioEngine engine(batch, true, false, control, 28800, {}, {vc::PlaybackPolicy::cpu});
        Buffer packet(batch, .5f), out(480);
        engine.publish(packet.data(), batch);
        for (int tick = 0; tick < batch / 480 + 9; ++tick) {
            for (bool monitor : {false, true}) {
                engine.render(monitor, out.data(), out.size());
                CHECK(uniform(out, tick < 10 ? 0.f : .5f));
            }
        }
        engine.publish(packet.data(), batch);
        for (bool monitor : {false, true}) {
            engine.render(monitor, out.data(), out.size());
            CHECK(uniform(out, .5f));
        }
        CHECK(!engine.stats().mainUnderruns && !engine.stats().monitorUnderruns);
        control.requestReset();
        engine.reconfigure(batch, 28800, true, {vc::PlaybackPolicy::cpu});
        engine.resume();
        for (int tick = 0; tick < 3; ++tick) {
            engine.capture(packet.data(), out.size());
            engine.render(false, out.data(), out.size());
            CHECK(uniform(out, tick < 2 ? 0.f : .5f));
        }
    }
}

void shortLocalLatency() {
    for (int batch : {1920, 3840, 9600}) for (int rtt : {0, 12, 220}) {
        for (auto route : {vc::PlaybackPolicy::localCuda, vc::PlaybackPolicy::standard}) {
            vc::StreamControl control;
            AudioEngine engine(batch, true, false, control, 48000, {}, {route, true});
            Buffer packet(batch, .25f), out(480);
            engine.publish(packet.data(), packet.size(), rtt);
            int delay = std::min(batch / 2, route == vc::PlaybackPolicy::localCuda ? 1440 : 2880);
            if (route == vc::PlaybackPolicy::localCuda && rtt == 12 && batch <= 3840)
                delay -= batch == 1920 ? 240 : 480;
            for (int t = 0; t <= delay; t += 480) for (bool monitor : {false, true}) {
                engine.render(monitor, out.data(), out.size());
                CHECK(t + 480 > delay ? out.back() > .1f : out.back() == 0);
            }
            const auto stats = engine.stats();
            CHECK(stats.mainMargin == delay && stats.monitorMargin == delay);
            CHECK(!stats.mainUnderruns && !stats.monitorUnderruns);
        }
    }
}

void shortPauseRecovery() {
    constexpr int batch = 1920, period = 480;
    for (bool automatic : {false, true}) {
        vc::StreamControl control;
        AudioEngine engine(batch, true, false, control, 48000, {},
                           {vc::PlaybackPolicy::localCuda, automatic});
        Buffer packet(batch), out(period);
        int seq = 0, due = 2;
        bool resumed[2] = {};
        for (int tick = 0; tick < 850; ++tick) {
            if (tick == due) {
                std::fill(packet.begin(), packet.end(), seq < 100 ? .25f : seq < 160 ? 0.f : -.25f);
                engine.publish(packet.data(), packet.size(), 12);
                ++seq;
                // A 70 ms stall followed by a short burst of late packets.
                due = std::max(due + 1, seq * 4 + 2 + (seq == 12 ? 7 : 0));
            }
            for (int sink : {0, 1}) {
                engine.render(sink != 0, out.data(), period);
                if (out.back() < -.1f) resumed[sink] = true;
            }
            if (tick < 420) CHECK(!engine.stats().mainTrimmed && !engine.stats().monitorTrimmed);
        }
        const auto stats = engine.stats();
        CHECK(resumed[0] && resumed[1]);
        CHECK(stats.mainUnderruns == 1 && stats.monitorUnderruns == 1);
        for (auto trimmed : {stats.mainTrimmed, stats.monitorTrimmed})
            CHECK(automatic ? trimmed > 0 && trimmed <= 90 * 48 : !trimmed);
    }
}

void wetLatency() {
    // 200 ms blocks, 20 ms replies except for one additional 300 ms stall.
    // The worker catches up in order. Neither sink exceeds the 1 s limit.
    constexpr int batch = 9600, period = 480;
    for (bool automatic : {false, true}) {
        vc::StreamControl control;
        AudioEngine engine(batch, true, false, control, 48000, {},
                           {vc::PlaybackPolicy::localCuda, automatic});
        Buffer packet(batch), out(period);
        int next = 0, due = 22;
        int first[2] = {-1,-1}, resumed[2] = {-1,-1};
        for (int tick = 0; tick < 2000; ++tick) {
            if (tick == due) {
                std::fill(packet.begin(), packet.end(),
                          next < 18 ? .25f : next >= 40 && next < 50 ? -.25f : 0.f);
                engine.publish(packet.data(), packet.size());
                ++next;
                due = std::max(due + 2, 22 + next * 20 + (next == 8 ? 30 : 0));
            }
            for (int sink : {0, 1}) {
                engine.render(sink != 0, out.data(), out.size());
                if (first[sink] < 0 && out.back() > .1f) first[sink] = tick;
                if (resumed[sink] < 0 && out.back() < -.1f) resumed[sink] = tick - 40 * 20;
            }
            const auto s = engine.stats();
            CHECK(s.mainQueued < 48000 && s.monitorQueued < 48000);
            if (tick < 18 * 20 + 50 || !automatic) CHECK(!s.mainTrimmed && !s.monitorTrimmed);
        }
        const auto s = engine.stats();
        std::cout << "auto " << automatic << ", first ms " << first[0] * 10 << "/" << first[1] * 10
                  << ", after pause ms " << resumed[0] * 10 << "/" << resumed[1] * 10
                  << ", trimmed ms " << s.mainTrimmed / 48. << "/" << s.monitorTrimmed / 48. << '\n';
        for (int sink : {0, 1}) {
            CHECK(first[sink] == 25);
            CHECK(automatic ? resumed[sink] >= 25 && resumed[sink] <= 27 : resumed[sink] >= 54);
        }
        CHECK(s.mainUnderruns == 1 && s.monitorUnderruns == 1);
        CHECK(!s.mainDropped && !s.monitorDropped);
        const auto target = automatic ? 1440u : 1920u;
        CHECK(s.mainMargin == target && s.monitorMargin == target);
        control.requestReset();
        engine.reconfigure(batch, 48000, false);
        CHECK(engine.stats().mainMargin == 2880 && engine.stats().mainTrimmed == s.mainTrimmed);
    }
}

void fastSilentReplies() {
    // Simulate a backend that bypasses inference during silence. An early
    // reply for a pause must not cause an underrun when speech returns.
    vc::StreamControl control;
    AudioEngine engine(9600, true, false, control, 48000);
    Buffer packet(9600), out(480);
    for (int tick = 0; tick < 1800; ++tick) {
        const bool voiced = tick % 600 < 300;
        if (tick % 20 == (voiced ? 9 : 0)) {
            std::fill(packet.begin(), packet.end(), voiced ? .2f : 0.f);
            engine.publish(packet.data(), packet.size());
        }
        for (bool monitor : {false, true}) engine.render(monitor, out.data(), out.size());
    }
    const auto s = engine.stats();
    CHECK(!s.mainTrimmed && !s.monitorTrimmed);
    CHECK(!s.mainUnderruns && !s.monitorUnderruns);
}

void stallBeforePause() {
    // The final voiced request is 120 ms late. Silence takes 10 ms to
    // process, but the first consonant after the pause takes 90 ms again.
    for (const int silentBlocks : {1, 15}) {
        vc::StreamControl control;
        AudioEngine engine(9600, true, false, control, 48000);
        Buffer packet(9600), out(480);
        int next = 0, due = 9;
        const auto silent = [&](int n) { return n >= 15 && n < 15 + silentBlocks; };
        for (int tick = 0; tick < 900; ++tick) {
            if (tick == due) {
                std::fill(packet.begin(), packet.end(), silent(next) ? 0.f : .25f);
                engine.publish(packet.data(), packet.size());
                ++next;
                due = std::max(due, next * 20) + (silent(next) ? 1 : 9) + (next == 14 ? 12 : 0);
            }
            for (bool monitor : {false, true}) engine.render(monitor, out.data(), out.size());
        }
        const auto s = engine.stats();
        std::cout << "pause " << silentBlocks * 200 << " ms, interruptions "
                  << s.mainUnderruns << "/" << s.monitorUnderruns << ", trimmed ms "
                  << s.mainTrimmed / 48. << "/" << s.monitorTrimmed / 48. << '\n';
        CHECK(s.mainUnderruns == 1 && s.monitorUnderruns == 1);
        for (auto trimmed : {s.mainTrimmed, s.monitorTrimmed})
            CHECK(silentBlocks == 1 ? trimmed == 0 : trimmed >= 110 * 48 && trimmed <= 120 * 48);
    }
}

void jitterAndLongBlocks() {
    for (const int batch : {48000, 9600, 5760}) {
        AudioEngine engine(batch, false);
        Buffer packet(batch, 0.5f), out(480);
        const int jitterRange = batch == 48000 ? 385 : 1920; // 8 or 40 ms
        int seq = 0;
        double arrival = 0;
        for (double time = 0; time < 300 * 48000; time += 480 * 0.9997) {
            if (time >= arrival) {
                engine.publish(packet.data(), packet.size());
                ++seq;
                arrival = seq * batch + (seq * 173 % jitterRange);
            }
            engine.render(false, out.data(), out.size());
            if (time > 200 * 48000) CHECK(uniform(out, 0.5f));
        }
        const auto stats = engine.stats();
        CHECK(!stats.mainDropped);
        CHECK(stats.mainUnderruns == 0);
    }
}

void monitorReconnect() {
    for (bool dry : {false, true}) {
        vc::StreamControl gate;
        AudioEngine engine(960, true, dry, gate);
        Buffer mic(960, 0.25f), converted(960, 0.5f), out(960);
        auto process = [&] {
            engine.capture(mic.data(), mic.size());
            CHECK(engine.take(out.data()));
            engine.publish(converted.data(), converted.size());
        };
        process();
        engine.detachMonitor();
        process();
        CHECK(!gate.pending() && engine.stats().monitorQueued == 960);
        engine.render(false, out.data(), out.size());
        engine.render(false, out.data(), out.size());
        CHECK(uniform(out, 0.5f));
        engine.render(true, out.data(), out.size());
        CHECK(uniform(out, 0.f) && !engine.stats().monitorQueued);
        CHECK(engine.stats().mainQueued == 960 && !engine.stats().monitorDropped);
        mic.assign(960, 0.125f);
        converted.assign(960, -0.5f);
        process();
        engine.render(true, out.data(), out.size());
        CHECK(uniform(out, 0.f));
        engine.render(true, out.data(), out.size());
        CHECK(uniform(out, dry ? 0.125f : -0.5f));
        engine.detachMonitor();
        gate.requestReset();
        engine.reconfigure(480, 6000, false);
        engine.render(true, out.data(), out.size());
        CHECK(uniform(out, 0.f));
        engine.resume();
        engine.render(true, out.data(), out.size());
        CHECK(uniform(out, 0.f) && !engine.stats().monitorQueued);
    }
}

void pendingSharedSwitch() {
    for (bool failed:{false,true}) {
        vc::StreamControl gate;
        AudioEngine engine(960,true,true,gate);
        Buffer raw(960,.75f), block(960), output(960);
        engine.capture(raw.data(),raw.size());
        gate.requestReset();
        engine.flush();
        engine.resume(true);
        // Several callbacks can complete before the first reply. Input
        // is needed for validation but neither output may retain dry audio.
        for (int i=0;i<4;++i) {
            engine.capture(raw.data(),raw.size());
            CHECK(engine.take(block.data()) && uniform(block,.75f));
            CHECK(engine.stats().monitorQueued==0 && engine.stats().mainQueued==0);
            for (bool monitor:{false,true}) {
                engine.render(monitor,output.data(),output.size());
                CHECK(uniform(output,0));
            }
        }
        Buffer verified(960,failed?0.f:-.25f);
        engine.publish(verified.data(),verified.size());
        raw.assign(960,.125f);
        engine.capture(raw.data(),raw.size());
        for (bool monitor:{false,true}) {
            engine.render(monitor,output.data(),output.size());
            engine.render(monitor,output.data(),output.size());
            CHECK(uniform(output,monitor?.125f:verified.front()));
        }
    }
}

void threadedInput() {
    AudioEngine engine(128, false);
    constexpr int count = 20000;
    std::atomic<int> read{0};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    std::thread producer([&] {
        Buffer in(128);
        for (int i = 0; i < count; ++i) {
            while (i - read.load() >= 8) {
                if (std::chrono::steady_clock::now() >= deadline) return;
                std::this_thread::yield();
            }
            std::fill(in.begin(), in.end(), (i % 128) / 128.f);
            engine.capture(in.data(), 128);
        }
    });
    Buffer out(128);
    bool ordered = true;
    for (int i = 0; i < count; ++i) {
        while (!engine.take(out.data())) {
            if (std::chrono::steady_clock::now() >= deadline) {
                producer.join();
                throw std::runtime_error("input ring stalled");
            }
            std::this_thread::yield();
        }
        ordered &= uniform(out, (i % 128) / 128.f);
        read.store(i + 1);
    }
    producer.join();
    CHECK(ordered && !engine.stats().inputDropped);
}

void liveBlockLengths() {
    vc::StreamControl gate;
    vc::PlaybackPolicy policy;
    policy.profile=vc::PlaybackPolicy::localCuda;
    constexpr size_t callback=480;
    for (bool skew:{false,true}) for (bool silent:{false,true}) {
        AudioEngine e(1920,true,false,gate,14400,{},policy);
        size_t active=1920, captured=0, processed=0;
        Buffer src(callback), wet(48000), left(callback), right(callback);
        float previous=0;
        for (const size_t next:{1920,9600,3840,48000,1920,7680,1920}) {
            size_t repeats=0;
            const auto joining=next!=active;
            if (joining) e.reserveSwitch(true,next);
            for (size_t tick=0;tick<3100 && repeats<8;++tick) {
                if (joining && tick>=320 && active!=next && e.resizeLive(next,std::max(size_t(14400),next+4800))) {
                    active=next;
                    e.reserveSwitch(false);
                }
                for (auto& x:src) {
                    // Verify all captured samples reach inference exactly once.
                    x=silent?0.f:.25f*std::sin(float(captured%240)*.026179939f);
                    ++captured;
                }
                e.capture(src.data(),src.size());
                // Long compilation stalls several 10 ms callbacks while
                // capture keeps running. Drain every buffered block in order.
                const bool stalled=next==48000 && tick>=267 && tick<280;
                while (!stalled && e.take(wet.data())) {
                    for (size_t i=0;i<active;++i) {
                        CHECK(wet[i]==(silent?0.f:.25f*std::sin(float(processed%240)*.026179939f)));
                        ++processed;
                        wet[i]*=-1;
                    }
                    e.publish(wet.data(),active);
                    if (active==next) ++repeats;
                }
                e.render(false,left.data(),left.size());
                if (skew && next==48000 && tick==250) {
                    // The shorter queue must survive the first long packet.
                    e.render(true,right.data(),right.size());
                    e.render(true,right.data(),right.size());
                }
                e.render(true,right.data(),right.size());
                if (!skew) CHECK(left==right);
                for (float x:left) {
                    CHECK(std::isfinite(x) && std::abs(x-previous)<.03f);
                    previous=x;
                }
                CHECK(processed+e.stats().inputQueued==captured);
            }
            const auto s=e.stats();
            CHECK(repeats>=8);
            if (s.inputDropped || s.mainDropped || s.monitorDropped)
                std::cerr<<"Dropped resizing to "<<next<<": "<<s.inputDropped<<" / "<<s.mainDropped<<" / "<<s.monitorDropped<<"\n";
            CHECK(!s.inputDropped && !s.mainDropped && !s.monitorDropped);
            CHECK(!s.mainUnderruns && !s.monitorUnderruns && !gate.pending());
        }
        // Settle after the largest shrink; excess latency must not be permanent.
        std::fill(src.begin(),src.end(),0.f);
        for (int i=0;i<2200;++i) {
            e.capture(src.data(),callback);
            if (e.take(wet.data())) e.publish(wet.data(),active);
            e.render(false,left.data(),callback);
            e.render(true,right.data(),callback);
        }
        const auto settled=e.stats();
        std::cout<<"Live resize ("<<(silent?"silence":"tone")<<(skew?", staggered":"")<<"), queued "<<settled.mainQueued
                 <<" frames, underruns "<<settled.mainUnderruns<<"/"<<settled.monitorUnderruns<<"\n";
        CHECK(!settled.mainUnderruns && !settled.monitorUnderruns && settled.mainQueued<active+4800);
    }
}

} // namespace

int main() {
    try {
        filtersAndBypass();
        gateAndCalibration();
        suppressionAndContinuity();
        inputAndReset();
        boostedGains();
        effects();
        routesAndRecovery();
        monitorReconnect();
        pendingSharedSwitch();
        liveReset();
        liveBlockLengths();
        threadedReset();
        liveBacklog();
        speechSafeReset();
        overload();
        drift(vc::PlaybackPolicy::standard, 8 * 48);
        drift(vc::PlaybackPolicy::localCuda, 18 * 48);
        drift(vc::PlaybackPolicy::localCuda, 8 * 48, true);
        jitterAndLongBlocks();
        cpuJitterReserve();
        liveSwitchOnset();
        coldSwitchJitter();
        shortLocalLatency();
        shortPauseRecovery();
        wetLatency();
        fastSilentReplies();
        stallBeforePause();
        threadedInput();
        std::cout << "AudioEngine tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << "AudioEngine test failed: " << e.what() << '\n';
        return 1;
    }
}
