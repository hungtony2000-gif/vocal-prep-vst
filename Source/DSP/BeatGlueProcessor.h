#pragma once
#include <array>

namespace karaoke {
struct Stereo { float left{}, right{}; };

class BeatGlueProcessor {
public:
    void prepare(double rate) noexcept;
    float duck(Stereo& beat, float vocal, float amount) noexcept;
    void compress(Stereo& master) noexcept;
    bool protect(Stereo& master) noexcept;
    void resetBus() noexcept;
    float reduction() const noexcept { return 3.5f * depth; }
    float busReduction() const noexcept { return gr; }
private:
    // Topology preserving state-variable filters with unity band peak.
    struct Filter {
        float g{}, k{}, a{}, s{}, t{};
        void tune(double rate, float hz, float q) noexcept;
        struct Parts { float low, band, high; };
        Parts tick(float x) noexcept;
    };
    struct Channel { Filter mid, low; };
    Channel channels[2];
    Filter highPass, lowPass;
    float attack{}, release{}, busAttack{}, busRelease{}, smooth{};
    std::array<Stereo,32> ahead{};
    std::array<std::array<float,16>,3> phase{};
    int head=0, hold=0;
    float ceilingGain=1, target=1, step=0;
    int remaining{};
    float mid{},low{},midStep{},lowStep{};
    float envelope{}, strength{}, depth{}, gr{}, busPower{};
};
}
