#include "KaraokeDevices.h"
#include <iostream>

static void check(bool ok, const char* message) {
    if (!ok) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

int main(int argc, char** argv) {
    if (argc == 2 && String(argv[1]) == "--probe-asio") {
        ScopedJuceInitialiser_GUI juceInit;
        auto xml = XmlDocument::parse(File::getSpecialLocation(File::userApplicationDataDirectory)
                                     .getChildFile("VocalPrepKaraoke/audio_settings.xml"));
        check(xml && xml->getStringAttribute("deviceType") == "ASIO", "No saved ASIO setup");
        LiveDevices manager;
        const auto error = manager.initialise(2, 2, xml.get(), false);
        check(error.isEmpty(), error.toRawUTF8());
        auto* device = manager.getCurrentAudioDevice();
        check(device && manager.getCurrentAudioDeviceType() == "ASIO", "ASIO unavailable");
        const auto rate = device->getCurrentSampleRate();
        const auto in = device->getInputLatencyInSamples(), out = device->getOutputLatencyInSamples();
        std::cout << device->getName() << " @ " << rate << " Hz, buffer "
                  << device->getCurrentBufferSizeSamples() << ", input " << in << ", output "
                  << out << " samples, " << latencyText(rate, in, out) << std::endl;
        manager.closeAudioDevice();
        return 0;
    }
    static_assert(KaraokeAudio::getLatencySamples() == 0);
    check(latencyText(48000, 320, 376) == "14.5 ms I/O", "Driver latency counted incorrectly");
    check(latencyText(48000, 0, 0) == "I/O unavailable", "Missing driver report");
    juce::BigInteger mask;
    mask.setBit(1).setBit(7);
    check(callbackIndex(mask, 1) == 0 && callbackIndex(mask, 7) == 1 && callbackIndex(mask, 4) == -1,
          "Sparse device input mapping failed");
    for (auto wrapper : {"ASIO4ALL v2", "FL Studio ASIO", "Realtek ASIO", "FlexASIO", "Voicemeeter AUX"})
        check(!hardware(wrapper), "Virtual ASIO driver accepted");
    check(hardware("USB Audio ASIO"), "Generic hardware rejected");

    KaraokeAudio saved;
    juce::XmlElement xml("DEVICESETUP");
    xml.setAttribute("preset", 1);
    xml.setAttribute("echoPercent", 100);
    xml.setAttribute("reverbPercent", 50);
    restoreFx(saved, xml);
    check(saved.fx.load().echo == 58 && saved.fx.load().reverb == 34, "Legacy intensity migration failed");
    saved.fx = Fx{2, 91, 74};
    storeFx(saved, xml);
    KaraokeAudio restored;
    restoreFx(restored, *juce::XmlDocument::parse(xml.toString()));
    const auto fx = restored.fx.load();
    check(fx.style == 2 && fx.echo == 74 && fx.reverb == 91, "Intensity XML round trip failed");

    for (int rate : {44100, 48000, 96000}) {
        WetDucker duck;
        duck.prepare(rate);
        check(duck.gain(0) == 1, "Silent sidechain attenuated");
        for (int i = 0; i < rate/10; ++i) duck.gain(.1f);
        check(std::abs(linToDb(duck.gain(.1f)) + 2.75) < .01, "Incorrect wet ducking depth");
        for (int i = 0; i < rate; ++i) duck.gain(0);
        check(duck.gain(0) == 1, "Wet bus did not recover");

        constexpr int times[][2] {{210, 235}, {350, 380}, {0, 0}};
        constexpr int levels[] {32, 58, 0}, rooms[] {40, 68, 22};
        for (int style = 0; style < 3; ++style) {
            Space space;
            space.prepare(rate, styles[style], true);
            int first[] {-1, -1};
            for (int i = 0; i < rate/2; ++i) {
                float wet[2] {};
                space.addWet(i == 0 ? 1.f : 0.f, styles[style].echo*.006f, 0, wet);
                for (int c = 0; c < 2; ++c) {
                    if (first[c] < 0 && wet[c] != 0) {
                        first[c] = i;
                        check(std::isfinite(wet[c]), "Invalid filtered echo");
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
        a.mute = false;
        for (bool enabled : {false, true}) {
            a.breath = enabled;
            a.prepare(rate);
            for (int i = 0; i < rate/256; ++i) run();
            mic[37] = .3f;
            run();
            check(std::all_of(left, left+37, [](float v) { return v == 0; })
                  && left[37] != 0 && left[37] == right[37], "Live vocal impulse delayed");
            mic[37] = 0;
        }
        for (int index : {1, 2, 0}) {
            a.fx = Fx::preset(index);
            run();
            check(a.spaces[index].weight.isSmoothing(), "Preset did not crossfade");
            for (int i = 0; i < 32; ++i) run();
            check(a.spaces[index].weight.getCurrentValue() == 1.f
                  && a.echoMix.getCurrentValue() == levels[index]*.006f
                  && a.roomMix.getCurrentValue() == rooms[index]*.008f, "Live preset sync failed");
        }
        // Compare steady low-level room noise through all gate modes.
        a.fx = Fx{0, 0, 0};
        float energy[3] {};
        for (int mode = 0; mode < 3; ++mode) {
            a.gateMode = mode;
            a.prepare(rate);
            for (int i = 0; i < 128; ++i) mic[i] = .001f * std::sin(2*kPi*i/64);
            for (int i = 0; i < rate/128; ++i) run();
            for (float v : left) energy[mode] += v*v;
        }
        check(energy[0] > 2*energy[1] && energy[1] > 2*energy[2], "Gate suppression failed");
        a.gateMode = 1;
        std::fill_n(mic, 128, 0.f);
        a.mute = true;
        a.bypass = true;
        a.prepare(rate);
        mic[0] = .3f;
        run();
        check(left[0] == 0 && right[0] == 0, "Startup mute failed");
        a.mute = false;
        for (int i = 0; i < 10; ++i) run();
        check(left[0] == mic[0] && right[0] == mic[0], "Dual mono bypass failed");
        for (float db : {-12.f, 12.f, 0.f}) {
            mic[0] = .1f;
            a.levelDb = db;
            for (int i = 0; i < 24; ++i) run();
            check(std::abs(left[0] - .1*dbToLin(db)) < .00001, "Vocal level failed");
        }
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
            a.fx = Fx{uint8_t(style), 0, styles[style].echo};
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
        a.fx = Fx::preset(2);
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
