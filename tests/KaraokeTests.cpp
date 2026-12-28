#include "KaraokeDevices.h"
#include <iostream>

static void check(bool ok, const char* message) {
    if (!ok) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

int main() {
    juce::BigInteger mask;
    mask.setBit(1).setBit(7);
    check(callbackIndex(mask, 1) == 0 && callbackIndex(mask, 7) == 1 && callbackIndex(mask, 4) == -1,
          "Sparse device input mapping failed");
    for (auto wrapper : {"ASIO4ALL v2", "FL Studio ASIO", "Realtek ASIO", "FlexASIO", "Voicemeeter AUX"})
        check(!hardware(wrapper), "Virtual ASIO driver accepted");
    check(hardware("USB Audio ASIO"), "Generic hardware rejected");

    KaraokeAudio saved;
    saved.style = 2;
    saved.echo = .74f;
    saved.reverb = 1.5f;
    juce::XmlElement xml("DEVICESETUP");
    storeFx(saved, xml);
    KaraokeAudio restored;
    restoreFx(restored, *juce::XmlDocument::parse(xml.toString()));
    check(restored.style == 2 && std::abs(restored.echo-.74f) < .0001f && restored.reverb == 1.5f,
          "Preset or macro XML round trip failed");

    for (int rate : {44100, 48000, 96000}) {
        WetDucker duck;
        duck.prepare(rate);
        check(duck.gain(0) == 1, "Silent sidechain attenuated");
        for (int i = 0; i < rate/10; ++i) duck.gain(.1f);
        check(std::abs(linToDb(duck.gain(.1f)) + 3.5) < .01, "Incorrect wet ducking depth");
        for (int i = 0; i < rate; ++i) duck.gain(0);
        check(duck.gain(0) == 1, "Wet bus did not recover");

        constexpr int times[][2] {{210, 235}, {350, 380}, {0, 0}};
        constexpr float levels[] {.14f, .24f, 0};
        for (int style = 0; style < 3; ++style) {
            Space space;
            space.prepare(rate, styles[style], true);
            int first[] {-1, -1};
            for (int i = 0; i < rate/2; ++i) {
                float wet[2] {};
                space.addWet(i == 0 ? 1.f : 0.f, 1.5f, 0, wet);
                for (int c = 0; c < 2; ++c) {
                    if (first[c] < 0 && wet[c] != 0) {
                        first[c] = i;
                        check(std::abs(wet[c]-1.5f*levels[style]) < .00001f, "Incorrect echo level");
                    }
                }
            }
            for (int c = 0; c < 2; ++c)
                check(first[c] == (style == 2 ? -1 : juce::roundToInt(rate*times[style][c]/1000.)),
                      "Incorrect individual echo tap");
        }

        KaraokeAudio a;
        float left[128]{}, right[128]{}, ignored[128]{}, mic[128]{};
        const float* in[] {ignored, mic};
        float* out[] {left, right};
        auto run = [&] {
            a.audioDeviceIOCallbackWithContext(in, 2, out, 2, 128, {});
            for (auto* data : out)
                for (int i = 0; i < 128; ++i)
                    check(std::abs(data[i]) <= .891251f, "Nonfinite or over ceiling");
        };
        a.input = 1;
        a.bypass = true;
        a.prepare(rate);
        mic[0] = .3f;
        run();
        check(left[0] == 0 && right[0] == 0, "Startup mute failed");
        a.mute = false;
        for (int i = 0; i < 10; ++i) run();
        check(left[0] == mic[0] && right[0] == mic[0], "Dual mono bypass failed");
        std::fill_n(mic, 128, .3f);
        a.mute = true;
        for (int block = 0; block < 9; ++block) {
            run();
            for (int i = 0; i < 128; ++i) {
                float expected = .3f*std::max(0.f, 1.f - (block*128+i+1)/(.01f*rate));
                check(std::abs(left[i]-expected) < .0001f, "Mute did not ramp over 10 ms");
            }
        }
        std::fill_n(mic, 128, 0.f);
        a.mute = false;
        for (int i = 0; i < 10; ++i) run();
        mic[0] = 3;
        run();
        check(a.limited && left[0] > .89f, "Limiter failed");
        a.bypass = false;
        for (int style = 0; style < 3; ++style) {
            a.style = style;
            a.echo = 1.f;
            a.reverb = 0;
            a.prepare(rate);
            mic[0] = 0;
            for (int i = 0; i < 40; ++i) run();
            mic[0] = .5f;
            run();
            check(left[0] != 0 && left[0] == right[0], "Dry signal delayed");
            mic[0] = 0;
            int first = -1;
            for (int block = 1; block < rate/256; ++block) {
                run();
                for (int i = 0; i < 128; ++i)
                    if (first < 0 && std::abs(left[i]-right[i]) > 1.e-6f) first = block*128+i;
            }
            const int expected = style == 2 ? -1 : juce::roundToInt(rate*(style == 0 ? .21 : .35));
            check(first == expected, "Unexpected stereo echo timing");
        }
        a.reverb = .4f;
        mic[0] = .4f;
        run();
        mic[0] = 0;
        bool stereo = false;
        for (int i = 0; i < rate/256; ++i) {
            run();
            for (int j = 0; j < 128; ++j) stereo |= std::abs(left[j]-right[j]) > 1.e-6f;
        }
        check(stereo, "No stereo room return");
    }
    std::cout << "Karaoke tests passed\n";
}
