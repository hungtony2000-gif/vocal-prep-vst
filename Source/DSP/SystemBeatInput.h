#pragma once
#include "BeatGlueProcessor.h"
#include <juce_core/juce_core.h>
#include <vector>

namespace karaoke {
// WASAPI capture is independent of the selected mic/output driver. All COM
// work stays on this worker. Only the device callback consumes the ring.
class SystemBeatInput final : private juce::Thread {
public:
    SystemBeatInput();
    ~SystemBeatInput() override;
    void prepare(double sr);
    void stop();
    void beginBlock(int frames, bool selected) noexcept;
    Stereo read() noexcept;
    std::atomic<bool> unavailable{false};
private:
    void run() override;
    void capture();
    std::atomic<bool> enabled{false};
    juce::AbstractFifo fifo{65536};
    std::vector<Stereo> ring;
    int rate{}, remaining{}, cursor{}, reserved{};
    bool primed=false;
};
}
