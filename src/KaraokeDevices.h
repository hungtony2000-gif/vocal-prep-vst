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
    audio.tone=styles[fx.style].tonePercent*.01f;
    auto tune=karaoke::TuneSettings::preset(fx.style);
    tune.glue=uint8_t(jlimit(0,100,xml.getIntAttribute("beatGlue",tune.glue)));
    tune.speed=uint8_t(jlimit(0,120,xml.getIntAttribute("retune",tune.speed)));
    tune.humanize=uint8_t(jlimit(0,100,xml.getIntAttribute("humanize",tune.humanize)));
    tune.enabled=xml.getBoolAttribute("autoTune",tune.enabled!=0);
    tune.root=int8_t(jlimit(-1,11,xml.getIntAttribute("keyRoot",-1)));
    tune.scale=karaoke::Scale(jlimit(0,2,xml.getIntAttribute("scale",0)));
    audio.tuning=tune;
    auto restore=[&](karaoke::VocalChannelStrip& mic,String prefix) {
        mic.gainDb=jlimit(-24.f,24.f,float(xml.getDoubleAttribute(prefix+"Gain",0)));
        mic.muted=xml.getBoolAttribute(prefix+"Mute",false);
        mic.autoTune=xml.getBoolAttribute(prefix+"Tune",tune.enabled!=0);
    };
    restore(audio.mic1Strip,"mic1");
    restore(audio.mic2Strip,"mic2");
}

void storeFx(const KaraokeAudio& audio, XmlElement& xml) {
    const auto fx = audio.fx.load();
    xml.setAttribute("directIntensity", true);
    xml.setAttribute("preset", int(fx.style));
    xml.setAttribute("echoPercent", int(fx.echo));
    xml.setAttribute("reverbPercent", int(fx.reverb));
    const auto tune=audio.tuning.load();
    xml.setAttribute("beatGlue",int(tune.glue));
    xml.setAttribute("retune",int(tune.speed));
    xml.setAttribute("humanize",int(tune.humanize));
    xml.setAttribute("autoTune",bool(tune.enabled));
    xml.setAttribute("keyRoot",int(tune.root));
    xml.setAttribute("scale",int(tune.scale));
    auto store=[&](const karaoke::VocalChannelStrip& mic,String prefix) {
        xml.setAttribute(prefix+"Gain",mic.gainDb.load());
        xml.setAttribute(prefix+"Mute",mic.muted.load());
        xml.setAttribute(prefix+"Tune",mic.autoTune.load());
    };
    store(audio.mic1Strip,"mic1");
    store(audio.mic2Strip,"mic2");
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

    const bool saveSettings;
    explicit KaraokeHolder(bool connect=true) : saveSettings(connect) {
        if(!connect) return;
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
    void mapBeat() {
        if(beatStart<0 || !running()) return;
        const auto mask=manager.getCurrentAudioDevice()->getActiveInputChannels();
        const int l=callbackIndex(mask,beatStart), r=callbackIndex(mask,beatStart+1);
        if(l<0 || r<0) beatStart=-1;
        audio.beatPair=beatStart<0 ? -1 : (r<<16)|l;
    }
    int beatStart=-1;
    void chooseBeat(int first) {
        if(first<0) { beatStart=first; audio.beatPair=first; return; }
        if(!running() || first+1>=channels.size() || first<2) return;
        auto mask=manager.getCurrentAudioDevice()->getActiveInputChannels();
        if(!mask[first] || !mask[first+1]) {
            auto setup=manager.getAudioDeviceSetup();
            setup.useDefaultInputChannels=false;
            setup.inputChannels=mask;
            setup.inputChannels.setRange(first,2,true);
            if(manager.setAudioDeviceSetup(setup,true).isNotEmpty() || !running()) return;
        }
        beatStart=first;
        mapBeat();
        persist();
    }
    void persist() {
        if(!saveSettings) return;
        const bool connected = running();
        auto xml = connected ? manager.createStateXml() : XmlDocument::parse(settings);
        if (!xml) xml = std::make_unique<XmlElement>("DEVICESETUP");
        if (connected) {
            auto* d = manager.getCurrentAudioDevice();
            xml->setAttribute("audioDeviceRate", d->getCurrentSampleRate());
            xml->setAttribute("audioDeviceBufferSize", d->getCurrentBufferSizeSamples());
        }
        storeFx(audio, *xml);
        saveFailed = settings.getParentDirectory().createDirectory().failed() || !xml->writeTo(settings);
    }

    void reconnect() {
        ScopedValueSetter<bool> lock(busy, true);
        pending = 0;
        if(beatStart>=0) chooseBeat(-1);
        manager.closeAudioDevice();
        topology = scan();
        auto xml = XmlDocument::parse(settings);
        if (xml && xml->hasTagName("DEVICESETUP")) {
            // Migrate the former single-input selection without dropping loopback channels.
            BigInteger inputs;
            inputs.parseString(xml->getStringAttribute("audioDeviceInChans"),2);
            inputs.setRange(0,2,true);
            xml->setAttribute("audioDeviceInChans",inputs.toString(2));
            if (open(*xml)) {
                refresh();
                retryHardware=false;
                return;
            }
        }
        if (!openHardware()) { retryHardware=true; openShared(); }
        refresh();
    }

private:
    String topology;
    int ticks = 0;
    unsigned lastBeat = 0;
    int missed=0;
    bool retryHardware=false;
    int recoveryPair=-1;
    void restartStream(int rate) {
        const int route=beatStart;
        const bool wasAsio=asio();
        auto xml=manager.createStateXml();
        manager.closeAudioDevice();
        pending=0; missed=0;
        if(xml && rate>0) xml->setAttribute("audioDeviceRate",rate);
        if(!xml || !open(*xml)) {
            if(xml) xml->removeAttribute("audioDeviceRate");
            if(!xml || !open(*xml)) {
                if(wasAsio) { retryHardware=true; recoveryPair=route; }
                openShared();
                if(route>=0) chooseBeat(-1);
                schedule();
            }
        }
        refresh();
        lastBeat=audio.heartbeat.load();
    }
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
            const auto inputs=t->getDeviceNames(true), outputs=t->getDeviceNames(false);
            const auto in=t->getDefaultDeviceIndex(true), out=t->getDefaultDeviceIndex(false);
            if(!isPositiveAndBelow(in,inputs.size()) || !isPositiveAndBelow(out,outputs.size())) return;
            xml.setAttribute("audioInputDeviceName",inputs[in]);
            xml.setAttribute("audioOutputDeviceName",outputs[out]);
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

        for (int i = 0; i < names.size(); ++i) {
            channels.add("In " + String(i+1) + String::fromUTF8("  •  ") + names[i]);
        }
        mapBeat();
        persist();
    }
    void schedule() { if(!pending) pending = Time::getMillisecondCounterHiRes() + 1500; }
    void changeListenerCallback(ChangeBroadcaster*) override {
        refresh();
        if (!running()) schedule();
    }
    void timerCallback() override { checkStream(); }
public:
    void checkStream() {
        if (configuring || panelOpen || busy) return;
        ScopedValueSetter<bool> lock(busy, true);
        const auto now=audio.heartbeat.load();
        auto* device=manager.getCurrentAudioDevice();
        const int rate=device ? roundToInt(device->getCurrentSampleRate()) : 0;
        const bool rateChanged=rate>0 && rate!=audio.preparedRate.load();
        missed=now==lastBeat ? missed+1 : 0;
        lastBeat=now;
        if(device && (rateChanged || audio.deviceError || missed>=4)) {
            restartStream(rate);
            return;
        }
        if(!running() && !pending) schedule();
        if(++ticks>=4) {
            ticks=0;
            if(running() && !asio() && !pending) {
                const auto devices=scan();
                if(devices!=topology) { topology=devices; schedule(); }
            }
        }
        if (pending && Time::getMillisecondCounterHiRes() >= pending) {
            pending = 0;
            if (running() && asio()) { retryHardware=false; return; }
            topology = scan();
            if (!running() && asio()) {
                manager.closeAudioDevice();
                openShared();
            } else if (retryHardware || !running()) {
                if(openHardware()) {
                    retryHardware=false;
                    refresh();
                    if(recoveryPair>=2 && beatStart==-1) chooseBeat(recoveryPair);
                    recoveryPair=-1;
                    return;
                }
                if(!running()) openShared();
            }
            refresh();
        }
    }
};
}
