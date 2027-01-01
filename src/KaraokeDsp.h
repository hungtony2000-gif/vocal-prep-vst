#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
#include "VocalDsp.h"
#include "../Source/DSP/BeatKeyDetector.h"
#include "../Source/DSP/SystemBeatInput.h"
#include "../Source/DSP/VocalChannelStrip.h"
#include "../Source/DSP/SampleSafety.h"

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
    uint8_t reverb, echo, tonePercent;
};

constexpr Style styles[] {
    { "Pop / Nhạc trẻ",  "Plate", 210, 235, .22f, 350, 3800, 25, 1.4f, .50f, 280, 7500, 40, 32, 55 },
    { "Ballad / Bolero", "Hall",  350, 380, .34f, 300, 3200, 35, 2.4f, .65f, 320, 6000, 68, 58, 45 },
    // Acoustic starts silent on the echo bus. Manual echo uses short taps.
    { "Mộc / Acoustic",  "Room",  210, 235, .22f, 350, 3800, 15,  .8f, .45f, 250, 8000, 22,  0, 30 }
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

    void addWet(float dry, float echoScale, float roomScale, float* wet, float ambience=0) {
        const float gain = weight.getNextValue();
        pre.pushSample(0, dry + ambience);
        const float delayed = pre.popSample(0);
        float tail[] {delayed, delayed};
        room.processStereo(tail, tail+1, 1);
        for (int c = 0; c < 2; ++c) {
            auto filter=[](WetFilter& f,float v) {
                const float result=f.process(karaoke::safeSample(v));
                if(karaoke::validSample(result)) return result;
                f.hp.reset(); f.lp.reset();
                return 0.f;
            };
            const float echo = filter(feedback[c],repeats[c].popSample(0));
            repeats[c].pushSample(0, karaoke::safeSample(dry + echo*profile->feedback));
            wet[c] += gain * (echo * echoScale + filter(roomEQ[c],tail[c]) * roomScale);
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

struct KaraokeAudio final : juce::AudioIODeviceCallback {
    // Direct monitor stays undelayed. Voiced tuning reads pitch-synchronous grains.
    karaoke::BeatKeyDetector keyDetector;
    karaoke::SystemBeatInput systemBeat;
    karaoke::BeatGlueProcessor glue;
    karaoke::VocalChannelStrip mic1Strip, mic2Strip;
    int micIndex[2]{0,1};
    juce::SmoothedValue<float> headroom;
    static constexpr int chunk=512;
    std::array<float,chunk> summedDryVocalBuffer{}, summedRaw{};
    std::atomic<karaoke::TuneSettings> tuning{karaoke::TuneSettings::preset(0)};
    std::atomic<float> beatDuck{0}, pitchCents{0};
    // Negative values select silence (-1) or Windows process loopback (-2).
    // Nonnegative values pack the two active JUCE input indices.
    std::atomic<int> beatPair{-1};
    int previousPair=-1;
    static constexpr int getLatencySamples() noexcept { return 0; }
    std::atomic<Fx> fx {Fx::preset(0)};
    std::atomic<int> gateMode {1};
    std::atomic<bool> mute {true}, bypass {false}, breath {true};
    std::atomic<float> levelDb {0}, tone {.55f}, warmth {.3f};
    std::atomic<float> inputPeak {0}, outputPeak {0};
    std::atomic<bool> limited {false};
    std::atomic<int> preparedRate{0};
    std::array<float,chunk> detectorVoice{};
    std::atomic<unsigned> heartbeat {0};
    Space spaces[3];
    WetDucker ducker;
    juce::SmoothedValue<float> echoMix, roomMix, outputGain, monitor, processed;
    std::atomic<bool> deviceError {false};
    double limiter = 1, release = 0;

    void audioDeviceError(const juce::String&) override { deviceError = true; }
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override {
        // JUCE packs only active inputs into the callback.
        const auto mask=device->getActiveInputChannels();
        micIndex[0]=mask[0] ? 0 : -1;
        micIndex[1]=mask[1] ? int(mask[0]) : -1;
        prepare(device->getCurrentSampleRate());
    }
    void audioDeviceStopped() override {
        keyDetector.stop();
        systemBeat.stop();
        beatDuck=0; pitchCents=0;
    }
    bool firstBlock=true;
    void prepare(double sr) {
        preparedRate=juce::roundToInt(sr);
        mic1Strip.prepare(sr);
        mic2Strip.prepare(sr);
        summedDryVocalBuffer.fill(0);
        summedRaw.fill(0);
        headroom.reset(sr,.015);
        headroom.setCurrentAndTargetValue(1.f);
        firstBlock=true;
        keyDetector.prepare(sr);
        systemBeat.prepare(sr);
        glue.prepare(sr);
        previousPair=beatPair.load();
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
        const int gate = gateMode.load();
        const auto selection = fx.load();
        const auto controls = tuning.load();
        const int pairIndex=beatPair.load();
        const bool changed=previousPair!=pairIndex;
        if(changed) { keyDetector.resetSource(); glue.resetBus(); previousPair=pairIndex; }
        const auto key=keyDetector.key.load();
        const bool hasBeat=pairIndex!=-1;
        const int left=pairIndex>=0 ? pairIndex&65535 : -1;
        const int right=pairIndex>=0 ? pairIndex>>16 : -1;
        const bool routed=left>=0 && right>=0 && left<ni && right<ni &&
                          left!=micIndex[0] && left!=micIndex[1] && right!=micIndex[0] && right!=micIndex[1] && inputs[left] && inputs[right];
        systemBeat.beginBlock(count,pairIndex==-2);
        const karaoke::VocalChannelStrip::Params params{controls,key.root,gate,
            key.minor?karaoke::Scale::minor:karaoke::Scale::major,
            hasBeat && !changed ? key.confidence*.0001f : 0.f,tone.load(),warmth.load(),breath.load(),float(key.cents)};
        const auto channel=[&](int i) { return i>=0 && i<ni ? inputs[i] : nullptr; };
        const auto* mic1=channel(micIndex[0]);
        const auto* mic2=ni>=2 ? channel(micIndex[1]) : nullptr;
        const bool live1=mic1Strip.beginBlock(params,mic1!=nullptr,count);
        const bool live2=mic2Strip.beginBlock(params,mic2!=nullptr,count);
        const float pad=live1 && live2 ? .794328235f : 1.f;
        if(firstBlock) headroom.setCurrentAndTargetValue(pad);
        else headroom.setTargetValue(pad);
        firstBlock=false;
        for (int i = 0; i < 3; ++i) spaces[i].weight.setTargetValue(i == selection.style ? 1.f : 0.f);
        echoMix.setTargetValue(.006f * selection.echo);
        roomMix.setTargetValue(.008f * selection.reverb);
        outputGain.setTargetValue(juce::Decibels::decibelsToGain(levelDb.load()));
        monitor.setTargetValue(mute || (!hasBeat && !mic1 && !mic2) ? 0.f : 1.f);
        processed.setTargetValue(bypass ? 0.f : 1.f);
        float outMax = 0;
        constexpr double ceiling = .8912509381337456; // -1 dBFS
        constexpr auto clean=karaoke::safeSample;
        for(int base=0;base<count;base+=chunk) {
          const int n=std::min(chunk,count-base);
          for(int j=0;j<n;++j) {
            const auto a=mic1Strip.process(mic1 ? clean(mic1[base+j]) : 0);
            const auto b=mic2Strip.process(mic2 ? clean(mic2[base+j]) : 0);
            const float g=headroom.getNextValue();
            // Don't let out-of-phase singers cancel the detector gate.
            detectorVoice[j]=std::max(std::abs(a.dry),std::abs(b.dry));
            summedDryVocalBuffer[j]=clean((a.dry+b.dry)*g);
            summedRaw[j]=(a.raw+b.raw)*g;
          }
          for(int j=0;j<n;++j) {
            const int i=base+j;
            const float dry=summedDryVocalBuffer[j], raw=summedRaw[j];
            auto beat=routed ? karaoke::Stereo{clean(inputs[left][i]),clean(inputs[right][i])}
                             : systemBeat.read();
            if(hasBeat) keyDetector.push(.5f*(beat.left+beat.right),detectorVoice[j]);
            const float active=processed.getNextValue();
            const auto ambience=hasBeat ? glue.duck(beat,dry,controls.glue*.01f*active) : 0.f;
            const float echoScale = echoMix.getNextValue(), roomScale = roomMix.getNextValue();
            float wet[2] {}, pair[2];
            for (auto& space : spaces) space.addWet(dry, echoScale, roomScale, wet, ambience);
            const float duck = ducker.gain(dry);
            const float gain=monitor.getNextValue();
            const float vocalGain=outputGain.getNextValue();
            const float mono=(1-active)*raw + active*dry;
            karaoke::Stereo master{
                beat.left + vocalGain*(mono+active*duck*wet[0]),
                beat.right + vocalGain*(mono+active*duck*wet[1])
            };
            master={clean(master.left),clean(master.right)};
            if(hasBeat) {
                glue.compress(master);
                if(glue.protect(master)) limited=true;
            }
            pair[0]=clean(master.left*gain);
            pair[1]=clean(master.right*gain);
            if(!std::isfinite(limiter) || limiter<=0 || limiter>1) limiter=1;

            // Linked instantaneous attack, including dry bypass.
            const auto pk = std::max(std::abs(pair[0]), std::abs(pair[1]));
            if (pk > ceiling) limited = true;
            limiter = std::min(limiter + release*(1-limiter), ceiling/std::max(1.e-9f, pk));
            for (int c = 0; c < no; ++c) {
                const float value = clean(float(pair[c%2]*limiter));
                if (outputs[c]) outputs[c][i] = value;
                outMax = std::max(outMax, std::abs(value));
            }
          }
        }
        ++heartbeat;
        const float p1=mic1Strip.endBlock(), p2=mic2Strip.endBlock();
        const float inMax=std::max(p1,p2);
        beatDuck=hasBeat ? glue.reduction() : 0;
        pitchCents=p2>p1 ? mic2Strip.cents() : mic1Strip.cents();
        if (inMax > inputPeak.load()) inputPeak = inMax;
        if (outMax > outputPeak.load()) outputPeak = outMax;
    }
};
}
