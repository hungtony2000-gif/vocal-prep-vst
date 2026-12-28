#pragma once
#include "KaraokeDsp.h"

namespace {
using namespace juce;

// Restrict even the manual selector to shared WASAPI and ASIO.
struct LiveDevices final : AudioDeviceManager {
    void createAudioDeviceTypes(OwnedArray<AudioIODeviceType>& list) override {
        if (auto* shared = AudioIODeviceType::createAudioIODeviceType_WASAPI(WASAPIDeviceMode::shared))
            list.add(shared);
       #if JUCE_ASIO
        if (auto* asio = AudioIODeviceType::createAudioIODeviceType_ASIO())
            list.add(asio);
       #endif
    }
};

bool hardware(const String& name) {
    for (auto wrapper : { "ASIO4ALL", "FL Studio ASIO", "Realtek ASIO", "FlexASIO", "Voicemeeter" })
        if (name.containsIgnoreCase(wrapper)) return false;
    return name.isNotEmpty();
}

// JUCE packs active channels contiguously in the callback.
int callbackIndex(BigInteger mask, int physical) {
    if (physical < 0 || !mask[physical]) return -1;
    mask.setRange(physical, mask.getHighestBit() - physical + 1, false);
    return mask.countNumberOfSetBits();
}

void restoreFx(KaraokeAudio& audio, const XmlElement& xml) {
    auto fx = Fx::preset(jlimit(0, 2, xml.getIntAttribute("preset", 0)));
    auto intensity = [&](const char* key, int base) {
        const bool direct = xml.getBoolAttribute("directIntensity");
        const int value = xml.getIntAttribute(key, direct ? base : 100);
        return uint8_t(direct ? jlimit(0, 100, value)
                              : jmin(100, roundToInt(base * jlimit(0, 150, value) * .01)));
    };
    fx.echo = intensity("echoPercent", fx.echo);
    fx.reverb = intensity("reverbPercent", fx.reverb);
    audio.fx = fx;
}

void storeFx(const KaraokeAudio& audio, XmlElement& xml) {
    const auto fx = audio.fx.load();
    xml.setAttribute("directIntensity", true);
    xml.setAttribute("preset", int(fx.style));
    xml.setAttribute("echoPercent", int(fx.echo));
    xml.setAttribute("reverbPercent", int(fx.reverb));
}

String latencyText(double rate, int inputSamples, int outputSamples) {
    if (rate <= 0 || inputSamples <= 0 || outputSamples <= 0) return "I/O unavailable";
    return String(1000. * (inputSamples + outputSamples) / rate, 1) + " ms I/O";
}

class KaraokeHolder final : private ChangeListener, private Timer {
public:
    KaraokeAudio audio;
    LiveDevices manager;
    bool configuring = false, panelOpen = false, saveFailed = false;
    StringArray channels;
    const File settings = File::getSpecialLocation(File::userApplicationDataDirectory)
                            .getChildFile("VocalPrepKaraoke/audio_settings.xml");

    KaraokeHolder() {
        if (auto xml = XmlDocument::parse(settings)) restoreFx(audio, *xml);
        manager.addAudioCallback(&audio);
        reconnect();
        manager.addChangeListener(this);
        startTimer(500);
    }
    ~KaraokeHolder() override {
        stopTimer();
        manager.removeChangeListener(this);
        manager.removeAudioCallback(&audio);
        manager.closeAudioDevice();
    }
    bool running() const {
        auto* d = manager.getCurrentAudioDevice();
        return !audio.deviceError && d && d->isOpen() && d->isPlaying() && !d->getActiveInputChannels().isZero()
            && !d->getActiveOutputChannels().isZero();
    }
    bool asio() const { return manager.getCurrentAudioDeviceType() == "ASIO"; }
    void deviceChanged() {
        if (!busy && !(running() && asio())) schedule();
    }
    void choose(int index) {
        if (!isPositiveAndBelow(index, channels.size()) || !running()) return;
        auto mask = manager.getCurrentAudioDevice()->getActiveInputChannels();
        if (!mask[index]) {
            // The device selector may have opened only a subset of the inputs.
            auto setup = manager.getAudioDeviceSetup();
            setup.useDefaultInputChannels = false;
            setup.inputChannels = mask;
            setup.inputChannels.setBit(index);
            if (manager.setAudioDeviceSetup(setup, true).isNotEmpty() || !running()) return;
            mask = manager.getCurrentAudioDevice()->getActiveInputChannels();
            if (!mask[index]) return;
        }
        selected = index;
        audio.input = callbackIndex(mask, index);
        persist();
    }
    int selectedChannel() const { return selected; }
    void persist() {
        const bool connected = running();
        auto xml = connected ? manager.createStateXml() : XmlDocument::parse(settings);
        if (!xml) xml = std::make_unique<XmlElement>("DEVICESETUP");
        if (connected) {
            if (asio()) preferred = selected;
            auto* d = manager.getCurrentAudioDevice();
            xml->setAttribute("audioDeviceRate", d->getCurrentSampleRate());
            xml->setAttribute("audioDeviceBufferSize", d->getCurrentBufferSizeSamples());
            xml->setAttribute("selectedInput", selected);
            xml->setAttribute("asioInput", preferred);
        }
        storeFx(audio, *xml);
        saveFailed = settings.getParentDirectory().createDirectory().failed() || !xml->writeTo(settings);
    }

    void reconnect() {
        ScopedValueSetter<bool> lock(busy, true);
        pending = 0;
        manager.closeAudioDevice();
        topology = scan();
        auto xml = XmlDocument::parse(settings);
        if (xml && xml->hasTagName("DEVICESETUP")) {
            selected = xml->getIntAttribute("selectedInput");
            preferred = xml->getIntAttribute("asioInput", selected);
            if (open(*xml)) {
                refresh();
                if (!asio()) schedule();
                return;
            }
        }
        if (!openHardware()) openShared();
        refresh();
    }

private:
    String topology;
    int selected = 0, preferred = 0, ticks = 0;
    unsigned lastBeat = 0;
    double pending = 0;
    bool busy = false;

    String scan() {
        StringArray result;
        for (auto* t : manager.getAvailableDeviceTypes()) {
            t->scanForDevices();
            result.add(t->getTypeName());
            result.addArray(t->getDeviceNames(true));
            result.addArray(t->getDeviceNames(false));
        }
        return result.joinIntoString("\n");
    }
    bool open(const XmlElement& xml) {
        const auto type = xml.getStringAttribute("deviceType");
        for (auto* t : manager.getAvailableDeviceTypes()) {
            if (t->getTypeName() != type) continue;
            manager.closeAudioDevice();
            if (manager.initialise(2, 2, &xml, false).isEmpty() && running()) return true;
            manager.closeAudioDevice();
        }
        return false;
    }
    bool openHardware() {
        for (auto* t : manager.getAvailableDeviceTypes()) {
            if (t->getTypeName() != "ASIO") continue;
            const auto names = t->getDeviceNames();
            for (const auto& name : names) {
                if (!hardware(name)) continue;
                // A registered ASIO driver can remain listed while unplugged.
                // Probe before giving up a working shared stream.
                std::unique_ptr<AudioIODevice> probe(t->createDevice(name, name));
                if (!probe || probe->getLastError().isNotEmpty()
                    || !probe->getAvailableSampleRates().contains(48000.)) continue;
                int size = 0;
                for (int n : probe->getAvailableBufferSizes())
                    if (n <= 128) size = std::max(size, n);
                const int inputs = probe->getInputChannelNames().size();
                if (!size || !inputs || probe->getOutputChannelNames().isEmpty()) continue;
                probe.reset();
                XmlElement xml("DEVICESETUP");
                xml.setAttribute("deviceType", "ASIO");
                xml.setAttribute("audioDeviceName", name);
                xml.setAttribute("audioDeviceRate", 48000);
                xml.setAttribute("audioDeviceBufferSize", size);
                xml.setAttribute("audioDeviceInChans", String::repeatedString("1", inputs));
                if (open(xml)) {
                    auto* d = manager.getCurrentAudioDevice();
                    if (d->getCurrentSampleRate() == 48000 && d->getCurrentBufferSizeSamples() <= 128) {
                        selected = preferred;
                        return true;
                    }
                    manager.closeAudioDevice();
                }
            }
        }
        return false;
    }
    void openShared() {
        for (auto* t : manager.getAvailableDeviceTypes()) {
            if (t->getTypeName() != "Windows Audio") continue;
            XmlElement xml("DEVICESETUP");
            xml.setAttribute("deviceType", t->getTypeName());
            xml.setAttribute("audioInputDeviceName", t->getDeviceNames(true)[t->getDefaultDeviceIndex(true)]);
            xml.setAttribute("audioOutputDeviceName", t->getDeviceNames(false)[t->getDefaultDeviceIndex(false)]);
            xml.setAttribute("audioDeviceRate", 48000);
            xml.setAttribute("audioDeviceBufferSize", 128);
            if (open(xml)) return;
            xml.removeAttribute("audioDeviceRate");
            xml.removeAttribute("audioDeviceBufferSize");
            open(xml);
        }
    }
    void refresh() {
        channels.clear();
        if (!running()) return;
        auto* d = manager.getCurrentAudioDevice();
        const auto names = d->getInputChannelNames();
        const auto mask = d->getActiveInputChannels();
        for (int i = 0; i < names.size(); ++i) {
            channels.add("In " + String(i+1) + String::fromUTF8("  •  ") + names[i]);
        }
        choose(isPositiveAndBelow(selected, names.size()) && mask[selected] ? selected : mask.findNextSetBit(0));
    }
    void schedule() { pending = Time::getMillisecondCounterHiRes() + 1500; }
    void changeListenerCallback(ChangeBroadcaster*) override {
        refresh();
        if (!running()) schedule();
    }
    void timerCallback() override {
        if (configuring || panelOpen || busy) return;
        ScopedValueSetter<bool> lock(busy, true);
        if (audio.deviceError && !pending) schedule();
        if (++ticks >= 4) {
            ticks = 0;
            const unsigned now = audio.heartbeat.load();
            if (!running()) {
                if (!pending) schedule();
            } else if (now == lastBeat) {
                manager.closeAudioDevice();
                topology = scan();
                openShared();
                refresh();
                schedule();
            } else if (!asio() && !pending) {
                const auto devices = scan();
                if (devices != topology) {
                    topology = devices;
                    schedule();
                }
            }
            lastBeat = now;
        }
        if (pending && Time::getMillisecondCounterHiRes() >= pending) {
            pending = 0;
            if (running() && asio()) return;
            topology = scan();
            if (!running() && asio()) {
                manager.closeAudioDevice();
                openShared();
            } else if (!openHardware() && !running()) {
                openShared();
            }
            refresh();
        }
    }
};
}
