#pragma once
#include <juce_dsp/juce_dsp.h>
#include <array>
#include <atomic>
#include <vector>

namespace karaoke {
class BeatKeyDetector final : private juce::Thread {
public:
    BeatKeyDetector();
    ~BeatKeyDetector() override;
    void prepare(double sampleRate);
    void stop();
    // One writer (device callback), one reader (analysis thread).
    void push(float mono) noexcept;
    void resetSource() noexcept { ++source; key.store({}); keyConfidence=0; }
    std::atomic<int> detectedRoot{0};
    std::atomic<bool> detectedMinor{false};
    std::atomic<float> keyConfidence{0};
    // One coherent root, scale and confidence for each callback/UI read.
    struct Key { uint8_t root{}, minor{}; uint16_t confidence{}; };
    std::atomic<Key> key{Key{}};
    static_assert(std::atomic<Key>::is_always_lock_free);
private:
    static constexpr int size=4096, capacity=65536;
    using Chroma=std::array<float,12>;
    juce::AbstractFifo fifo{capacity};
    std::vector<float> samples;
    juce::dsp::FFT fft{12};
    std::array<float,size> window{}, history{};
    std::array<float,size*2> spectrum{};
    std::array<float,24> scores{};
    std::atomic<unsigned> source{};
    int used{}, current=-1, decimation=1, phase{};
    float sum{}, rate{};
    void run() override;
    bool accumulate(Chroma& chroma);
    void classify(Chroma chroma, int frames);
    void publish(float confidence);
};
}
