#pragma once
#include <array>
#include <atomic>
#include <cstdint>

namespace karaoke {
enum class Scale : uint8_t { major, minor, chromatic };
struct TuneSettings {
    uint8_t glue=65, speed=22, humanize=35, enabled=1;
    int8_t root=-1; // -1 = follow the backing track
    Scale scale=Scale::major;
    uint8_t padding[2]{};
    static constexpr TuneSettings preset(int i) noexcept {
        if(i==1) return {55,50,65,1};
        if(i==2) return {35,75,80,0};
        return {};
    }
};
static_assert(sizeof(TuneSettings)==8 && std::atomic<TuneSettings>::is_always_lock_free);

class VocalAutoTuneProcessor {
public:
    void prepare(double sampleRate) noexcept;
    void beginBlock(const TuneSettings&, int root, Scale, float confidence, int frames, float cents=0) noexcept;
    float process(float x) noexcept;
    float cents() const noexcept { return shift*100*mix; }
    float frequency() const noexcept { return hz; }
    float clarity() const noexcept { return confidence; }
    static int nearest(float midi, int root, Scale scale) noexcept;
private:
    static constexpr int window=1024, length=16384;
    std::array<float,window> signal{};
    std::array<float,length> buffer{};
    int historyCount{}, pos{}, filled{}, write{}, factor=1, phase{}, lastNote=-1;
    float rate{}, sum{}, hz{}, confidence{}, centre{}, target{}, shift{}, coefficient{};
    float period{}, delay{}, mix{}, fade{}, wet{};
    float correlation(int lag) const noexcept;
    float read(float samplesAgo) const noexcept;
    void detect() noexcept;
};
}
