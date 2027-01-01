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
    void push(float mono,float dryVocal=0) noexcept;
    void resetSource() noexcept;
    std::atomic<int> detectedRoot{0};
    std::atomic<bool> detectedMinor{false};
    std::atomic<float> keyConfidence{0};
    // One coherent root, scale and confidence for each callback/UI read.
    struct Key { uint8_t root{}, minor{}; uint16_t confidence{}; int16_t cents{}; uint16_t reserved{}; };
    std::atomic<Key> key{Key{}};
    static_assert(std::atomic<Key>::is_always_lock_free);
private:
    static constexpr int size=8192, capacity=256;
    using Chroma=std::array<float,12>;
    juce::AbstractFifo fifo{capacity};
    struct Packet {
        std::array<float,512> audio{};
        unsigned sequence{}, generation{};
    };
    std::vector<Packet> samples;
    Packet packet;
    int fill{};
    float beatPower{},voicePower{};
    std::atomic<unsigned> singing{0};
    juce::dsp::FFT fft{13};
    std::array<float,size> window{}, history{};
    std::array<float,size*2> spectrum{};
    std::array<float,24> scores{};
    std::atomic<unsigned> source{};
    int used{}, current=-1, decimation=1, phase{};
    float sum{}, rate{}, tuningX{},tuningY{},offset{};
    bool hasOffset=false;
    void run() override;
    bool accumulate(Chroma& chroma);
    void classify(Chroma chroma, int frames);
    void publish(float confidence);
};
}
