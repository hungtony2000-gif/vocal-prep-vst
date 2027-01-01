#pragma once
#include "VocalAutoTuneProcessor.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <memory>

namespace karaoke {
class VocalChannelStrip {
public:
    VocalChannelStrip();
    ~VocalChannelStrip();
    std::atomic<float> gainDb{0}, peak{0};
    std::atomic<bool> muted{false}, autoTune{true};
    struct Params {
        TuneSettings tune;
        int root, gate;
        Scale scale;
        float confidence, tone, warmth;
        bool breath;
        float cents{};
    };
    struct Sample { float raw{}, dry{}; };
    void prepare(double sr);
    bool beginBlock(const Params&, bool connected, int frames) noexcept;
    Sample process(float input) noexcept;
    float endBlock() noexcept;
    float cents() const noexcept { return asleep ? 0 : tuner.cents(); }
    float frequency() const noexcept { return asleep ? 0 : tuner.frequency(); }
    bool sleeping() const noexcept { return asleep; }
private:
    struct Core;
    std::unique_ptr<Core> core;
    VocalAutoTuneProcessor tuner;
    juce::SmoothedValue<float> trim, fader;
    double rate=48000;
    float blockPeak{};
    bool asleep=true;
};
}
