#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
#include "VocalDsp.h"

#if ! VOCALPREP_KARAOKE_MODE
 #error This callback belongs only to the karaoke standalone app
#endif

namespace {
struct Style {
    const char* name;
    const char* space;
    int leftMs, rightMs;
    float feedback;
    int echoHP, echoLP, preMs;
    float decay, damping;
    int roomHP, roomLP;
    uint8_t reverb, echo;
};

constexpr Style styles[] {
    { "Pop / Nhạc trẻ",  "Plate", 210, 235, .22f, 350, 3800, 25, 1.4f, .50f, 280, 7500, 40, 32 },
    { "Ballad / Bolero", "Hall",  350, 380, .34f, 300, 3200, 35, 2.4f, .65f, 320, 6000, 68, 58 },
    // Acoustic starts silent on the echo bus. Manual echo uses short taps.
    { "Mộc / Acoustic",  "Room",  210, 235, .22f, 350, 3800, 15,  .8f, .45f, 250, 8000, 22,  0 }
};

// Publish the full selection in one lock-free operation at the block boundary.
struct Fx {
    uint8_t style, reverb, echo, reserved = 0;
    static constexpr Fx preset(int i) {
        return {uint8_t(i), styles[i].reverb, styles[i].echo};
    }
};
static_assert(std::atomic<Fx>::is_always_lock_free);

struct WetFilter {
    Biquad hp, lp;
    void prepare(double sr, int lo, int hi) {
        hp.reset(); lp.reset();
        hp.setHighpass(sr, lo);
        lp.setLowpass(sr, hi);
    }
    float process(float v) { return float(lp.process(hp.process(v))); }
};

// Keep the three spaces running so even rapid switches can crossfade without
// reallocating, clearing tails, or changing the pitch of a delay line.
struct Space {
    using Delay = juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::None>;
    Delay repeats[2], pre;
    WetFilter feedback[2], roomEQ[2];
    juce::Reverb room;
    juce::SmoothedValue<float> weight;
    const Style* profile = nullptr;

    void prepare(double sr, const Style& s, bool active) {
        profile = &s;
        auto setup = [sr](Delay& line, int ms) {
            const int samples = juce::roundToInt(sr * ms / 1000.);
            line.setMaximumDelayInSamples(samples);
            line.prepare({sr, 1, 1});
            line.setDelay(float(samples));
        };
        setup(pre, s.preMs);
        for (int c = 0; c < 2; ++c) {
            setup(repeats[c], c == 0 ? s.leftMs : s.rightMs);
            feedback[c].prepare(sr, s.echoHP, s.echoLP);
            roomEQ[c].prepare(sr, s.roomHP, s.roomLP);
        }
        juce::Reverb::Parameters p;
        p.dryLevel = 0;
        p.wetLevel = 1.f/3;
        p.damping = s.damping;
        // JUCE maps room size to comb feedback as 0.7 + 0.28 * size.
        // Approximate -60 dB decay from the mean 31 ms comb period.
        p.roomSize = (std::pow(.001f, .031f/s.decay) - .7f)/.28f;
        room.setParameters(p);
        room.setSampleRate(sr);
        room.reset();
        weight.reset(sr, .035);
        weight.setCurrentAndTargetValue(active ? 1.f : 0.f);
    }

    void addWet(float dry, float echoScale, float roomScale, float* wet) {
        const float gain = weight.getNextValue();
        pre.pushSample(0, dry);
        const float delayed = pre.popSample(0);
        float tail[] {delayed, delayed};
        room.processStereo(tail, tail+1, 1);
        for (int c = 0; c < 2; ++c) {
            const float echo = feedback[c].process(repeats[c].popSample(0));
            repeats[c].pushSample(0, dry + echo*profile->feedback);
            wet[c] += gain * (echo * echoScale + roomEQ[c].process(tail[c]) * roomScale);
        }
    }
};

struct WetDucker {
    EnvFollower envelope;
    void prepare(double sr) {
        envelope.reset();
        envelope.setTimes(sr, .012, .180);
    }
    float gain(float dry) {
        const double activity = std::clamp((envelope.process(dry) - .003)/.05, 0., 1.);
        return float(dbToLin(-2.75 * activity));
    }
};

struct LiveVocal {
    Biquad hp, mid, harsh, air, eq, shelf;
    EnvFollower gate, body, edge, high;
    LinkedComp peak, level;
    LinkedDeBreath breath;
    WarmSaturator sat;
    ParamSmoother gateDepth, gateThreshold, cut, brightness, warmth, amount;
    unsigned counter = 0;
    double rate = 48000;

    void prepare(double sr) {
        *this = {};
        rate = sr;
        hp.setHighpass(sr, 92);
        mid.setBandpass(sr, 1000, .8);
        harsh.setBandpass(sr, 3000, 1.5);
        air.setBandpass(sr, 6800, .8);
        gateDepth.prepare(sr, .015, 16);
        gateThreshold.prepare(sr, .015, -50);
        gate.setTimes(sr, .001, .24);
        for (auto* env : { &body, &edge, &high }) env->setTimes(sr, .008, .085);
        peak.prepare(sr, .002, .065);
        level.prepare(sr, .025, .28);
        breath.prepare(sr, 1);
        sat.prepare(sr);
        cut.prepare(sr, .045, 0);
        brightness.prepare(sr, .15, 0);
        warmth.prepare(sr, .025, .3);
        amount.prepare(sr, .025, .55);
    }

    // Both lanes carry the same mic until the stereo sends, so evaluate once.
    double process(double x) {
        x = hp.process(x);
        const double below = gateThreshold.next() - linToDb(gate.process(x));
        const double knee = std::max(0., below + 5);
        x *= dbToLin(-std::min(gateDepth.next(), below >= 5 ? below : knee*knee/20));
        const double bodyDb = linToDb(body.process(mid.process(x)));
        const double harshDb = linToDb(edge.process(harsh.process(x)));
        const double airDb = linToDb(high.process(air.process(x)));
        const double tone = amount.next();
        cut.setTarget(bodyDb > -44 ? -std::clamp((harshDb-bodyDb+7.5)*tone*.65, 0., 4.5) : 0.);
        brightness.setTarget(bodyDb > -38 ? std::clamp((bodyDb-airDb-14)*.55, -1.5, 4.)*tone : 0.);
        const auto gain = cut.next(), lift = brightness.next();
        if ((counter++ & 31) == 0) {
            eq.setPeak(rate, 3000, 1.5, gain);
            shelf.setHighShelf(rate, 6200, lift);
        }
        x = eq.process(x);
        breath.process(&x, 1);
        x *= peak.computeGainLin(std::abs(x), -10, 4);
        x *= level.computeGainLin(std::abs(x), -21, 2.2);
        return shelf.process(sat.process(x, warmth.next())) * 1.5;
    }
};

struct KaraokeAudio final : juce::AudioIODeviceCallback {
    // Only the parallel wet returns have delay lines.
    static constexpr int getLatencySamples() noexcept { return 0; }
    std::atomic<Fx> fx {Fx::preset(0)};
    std::atomic<int> input {0}, gateMode {1};
    std::atomic<bool> mute {true}, bypass {false}, breath {true};
    std::atomic<float> levelDb {0}, tone {.55f}, warmth {.3f};
    std::atomic<float> inputPeak {0}, outputPeak {0};
    std::atomic<bool> limited {false};
    std::atomic<unsigned> heartbeat {0};
    LiveVocal vocal;
    Space spaces[3];
    WetDucker ducker;
    juce::SmoothedValue<float> echoMix, roomMix, outputGain, monitor, processed;
    std::atomic<bool> deviceError {false};
    double limiter = 1, release = 0;

    void audioDeviceError(const juce::String&) override { deviceError = true; }
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override {
        prepare(device->getCurrentSampleRate());
    }
    void audioDeviceStopped() override {}
    void prepare(double sr) {
        vocal.prepare(sr);
        deviceError = false;
        ducker.prepare(sr);
        for (int i = 0; i < 3; ++i) spaces[i].prepare(sr, styles[i], fx.load().style == i);
        for (auto* s : { &echoMix, &roomMix, &monitor, &processed }) {
            s->reset(sr, s == &monitor ? .010 : .035);
            s->setCurrentAndTargetValue(0);
        }
        outputGain.reset(sr, .025);
        outputGain.setCurrentAndTargetValue(juce::Decibels::decibelsToGain(levelDb.load()));
        processed.setCurrentAndTargetValue(bypass ? 0.f : 1.f);
        limiter = 1;
        release = 1 - std::exp(-1 / (.075*sr));
    }

    void audioDeviceIOCallbackWithContext(const float* const* inputs, int ni,
        float* const* outputs, int no, int count, const juce::AudioIODeviceCallbackContext&) override {
        juce::ScopedNoDenormals guard;
        ++heartbeat;
        const int ch = input.load(), gate = gateMode.load();
        const auto selection = fx.load();
        const auto* mic = ch >= 0 && ch < ni ? inputs[ch] : nullptr;
        for (int i = 0; i < 3; ++i) spaces[i].weight.setTargetValue(i == selection.style ? 1.f : 0.f);
        echoMix.setTargetValue(.006f * selection.echo);
        roomMix.setTargetValue(.008f * selection.reverb);
        outputGain.setTargetValue(juce::Decibels::decibelsToGain(levelDb.load()));
        vocal.gateDepth.setTarget(gate == 0 ? 0 : gate == 1 ? 16 : 30);
        vocal.gateThreshold.setTarget(gate == 2 ? -42 : -50);
        monitor.setTargetValue(mute || deviceError || !mic ? 0.f : 1.f);
        processed.setTargetValue(bypass ? 0.f : 1.f);
        vocal.amount.setTarget(tone);
        vocal.warmth.setTarget(warmth);
        vocal.breath.mix.setTarget(breath ? 1 : 0);
        float inMax = 0, outMax = 0;
        constexpr double ceiling = .8912509381337456; // -1 dBFS
        for (int i = 0; i < count; ++i) {
            const float raw = mic ? mic[i] : 0.f;
            inMax = std::max(inMax, std::abs(raw));
            const auto dry = float(vocal.process(raw));
            const float echoScale = echoMix.getNextValue(), roomScale = roomMix.getNextValue();
            float wet[2] {}, pair[2];
            for (auto& space : spaces) space.addWet(dry, echoScale, roomScale, wet);
            const float duck = ducker.gain(dry);
            const float active = processed.getNextValue(), gain = monitor.getNextValue() * outputGain.getNextValue();
            for (int c = 0; c < 2; ++c)
                pair[c] = gain * ((1-active)*raw + active*(dry + duck*wet[c]));

            // Linked instantaneous attack, including dry bypass.
            const auto pk = std::max(std::abs(pair[0]), std::abs(pair[1]));
            if (pk > ceiling) limited = true;
            limiter = std::min(limiter + release*(1-limiter), ceiling/std::max(1.e-9f, pk));
            for (int c = 0; c < no; ++c) {
                const float value = float(pair[c%2]*limiter);
                if (outputs[c]) outputs[c][i] = value;
                outMax = std::max(outMax, std::abs(value));
            }
        }
        if (inMax > inputPeak.load()) inputPeak = inMax;
        if (outMax > outputPeak.load()) outputPeak = outMax;
    }
};
}
