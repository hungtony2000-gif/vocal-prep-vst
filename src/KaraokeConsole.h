#pragma once
#include "KaraokeDevices.h"

namespace {
const Colour background(0xff0d1117), panel(0xff161f2c), accent(0xff00e5c8), dim(0xff98a9bf);
const Colour warning(0xffffc857), red(0xffff606c);

class Console final : public Component, private Timer {
    KaraokeHolder host;
    KaraokeAudio& audio = host.audio;
    ComboBox beatInput, root, scale;
    Slider micGain[2];
    TextButton micMute[2],micTune[2];
    float micPeak[2]{};
    TextButton lower{"-"}, higher{"+"};
    TextButton lockKey{String::fromUTF8("Khóa Tone")};
    Slider glue, speed, human;
    StringArray notes{"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    String keyText;
    bool sourcesReady=false;
    float duckDb=0, cents=0;
    void recallTune() {
        const auto t=audio.tuning.load();
        glue.setValue(t.glue,dontSendNotification);
        speed.setValue(t.speed,dontSendNotification);
        human.setValue(t.humanize,dontSendNotification);
        micTune[0].setToggleState(audio.mic1Strip.autoTune,dontSendNotification);
        micTune[1].setToggleState(audio.mic2Strip.autoTune,dontSendNotification);
        lockKey.setToggleState(t.root>=0,dontSendNotification);
        root.setSelectedId(t.root+2,dontSendNotification);
        scale.setSelectedId(int(t.scale)+1,dontSendNotification);
        scale.setEnabled(t.root>=0);
    }
    void saveTune() {
        karaoke::TuneSettings t;
        t.glue=uint8_t(glue.getValue());
        t.speed=uint8_t(speed.getValue());
        t.humanize=uint8_t(human.getValue());
        t.enabled=audio.tuning.load().enabled;
        t.root=int8_t(root.getSelectedId()-2);
        t.scale=karaoke::Scale(scale.getSelectedId()-1);
        audio.tuning=t;
        recallTune();
        host.persist();
    }
    TextButton driver {"Driver Panel"}, reconnect {"Reconnect"}, setup {"Audio Setup"};
    TextButton mute {"MUTE"}, bypass {"BYPASS"}, breath {"DE-BREATH"}, preset[3];
    TextButton hide {"Minimize to Tray"};
    Slider room, echo, tone, warmth, level;
    TextButton gate[3];
    Component::SafePointer<DialogWindow> dialog;
    StringArray names;
    String status;
    Colour led = red;
    float peaks[2] {};
    int clip[2] {};

public:
    void deviceChanged() { host.deviceChanged(); }
    bool muted() const { return audio.mute; }
    bool bypassed() const { return audio.bypass; }
    int currentStyle() const { return audio.fx.load().style; }
    String tooltip() const {
        String text = "VocalPrep Karaoke - ";
        if (!host.running()) return text + "Disconnected" + (muted() ? " [MUTED]" : "");
        auto rate = host.manager.getCurrentAudioDevice()->getCurrentSampleRate();
        return text + (host.asio() ? "ASIO " : "Shared ") + String(rate/1000., 1)
            + " kHz " + (muted() ? "[MUTED]" : bypassed() ? "[BYPASS]" : "[LIVE]");
    }
    void command(int id) {
        if (id == 1 || id == 2) {
            auto& button = id == 1 ? mute : bypass;
            button.setToggleState(!button.getToggleState(), dontSendNotification);
            button.onClick();
        } else if (id >= 3 && id <= 5) {
            preset[id-3].onClick();
        } else if (id == 6 && !host.configuring && !host.panelOpen) {
            host.reconnect();
        }
    }
    explicit Console(bool connect=true) : host(connect) {
        for (auto* b : { &driver, &reconnect, &setup, &hide, &mute, &bypass, &breath, &lower, &higher, &lockKey, preset, preset+1, preset+2 }) {
            addAndMakeVisible(b);
            b->setColour(TextButton::buttonColourId, Colour(0xff283247));
            b->setColour(TextButton::buttonOnColourId, b == &mute ? red : b == &bypass ? warning : accent);
            b->setColour(TextButton::textColourOnId, background);
        }
        hide.onClick = [this] { getTopLevelComponent()->setVisible(false); };
        for(int i=0;i<2;++i) {
            auto& strip=i ? audio.mic2Strip : audio.mic1Strip;
            auto& slider=micGain[i];
            addAndMakeVisible(slider);
            slider.setSliderStyle(Slider::LinearHorizontal);
            slider.setRange(-24,24,.1);
            slider.setDoubleClickReturnValue(true,0);
            slider.setTextBoxStyle(Slider::TextBoxRight,false,76,24);
            slider.setTextValueSuffix(" dB");
            slider.setColour(Slider::trackColourId,accent);
            slider.setColour(Slider::thumbColourId,Colours::white);
            slider.setColour(Slider::textBoxOutlineColourId,Colours::transparentBlack);
            slider.setValue(strip.gainDb,dontSendNotification);
            slider.onValueChange=[this,&strip,&slider] {
                strip.gainDb=float(slider.getValue());
                savePending=true;
            };
            for(auto* button:{&micMute[i],&micTune[i]}) {
                const bool isMute=button==&micMute[i];
                addAndMakeVisible(button);
                button->setButtonText(isMute?"Mute":"Tune");
                button->setClickingTogglesState(true);
                button->setColour(TextButton::buttonColourId,Colour(0xff293548));
                button->setColour(TextButton::buttonOnColourId,isMute?red:accent);
                button->setColour(TextButton::textColourOnId,background);
                auto* state=isMute?&strip.muted:&strip.autoTune;
                button->setToggleState(state->load(),dontSendNotification);
                button->onClick=[this,button,state] {
                    *state=button->getToggleState();
                    host.persist();
                };
            }
        }
        driver.onClick = [this] {
            ScopedValueSetter<bool> pause(host.panelOpen, true);
            if (auto* d = host.manager.getCurrentAudioDevice(); d && d->hasControlPanel())
                d->showControlPanel();
        };
        reconnect.onClick = [this] { host.reconnect(); };
        setup.onClick = [this] {
            DialogWindow::LaunchOptions opt;
            opt.dialogTitle = "Audio Setup";
            opt.dialogBackgroundColour = background;
            opt.content.setOwned(new AudioDeviceSelectorComponent(host.manager, 1, 256, 1, 2,
                                                                   false, false, false, false));
            opt.content->setSize(610, 540);
            opt.componentToCentreAround = this;
            opt.resizable = true;
            host.configuring = true;
            dialog = opt.launchAsync();
        };
        auto toggle = [](TextButton& b, std::atomic<bool>& value) {
            b.setClickingTogglesState(true);
            b.setToggleState(value, dontSendNotification);
            b.onClick = [&b, &value] { value = b.getToggleState(); };
        };
        toggle(mute, audio.mute);
        toggle(bypass, audio.bypass);
        toggle(breath, audio.breath);
        auto knob = [this](Slider& s, double value, Colour colour) {
            addAndMakeVisible(s);
            s.setSliderStyle(Slider::RotaryHorizontalVerticalDrag);
            const bool db = &s == &level;
            s.setRange(db ? -12 : 0, db ? 12 : 100, db ? .1 : 1.);
            s.setTextBoxStyle(Slider::TextBoxBelow, false, 80, 23);
            s.setTextValueSuffix(db ? " dB" : " %");
            s.setColour(Slider::rotarySliderFillColourId, colour);
            s.setColour(Slider::rotarySliderOutlineColourId, Colour(0xff323f54));
            s.setColour(Slider::textBoxOutlineColourId, Colours::transparentBlack);
            s.setValue(value, dontSendNotification);
        };
        const auto fx = audio.fx.load();
        knob(glue,0,accent);
        knob(speed,0,Colour(0xff99a5ff));
        speed.setRange(0,120,1);
        speed.setTextValueSuffix(" ms");
        knob(human,0,warning);
        for(auto* box : {&beatInput,&root,&scale}) {
            addAndMakeVisible(box);
            box->setColour(ComboBox::backgroundColourId,background);
            box->setColour(ComboBox::outlineColourId,Colour(0xff323f54));
            box->setColour(ComboBox::arrowColourId,accent);
        }
        root.addItem("Auto",1);
        root.addItemList(notes,2);
        scale.addItem(String::fromUTF8("Trưởng (Major)"),1);
        scale.addItem(String::fromUTF8("Thứ (Minor)"),2);
        scale.addItem("Chromatic",3);
        lockKey.setClickingTogglesState(true);
        recallTune();
        glue.onValueChange=speed.onValueChange=human.onValueChange=[this] {
            auto t=audio.tuning.load();
            t.glue=uint8_t(glue.getValue());
            t.speed=uint8_t(speed.getValue());
            t.humanize=uint8_t(human.getValue());
            audio.tuning=t;
            savePending=true;
        };
        root.onChange=scale.onChange=[this] { saveTune(); };
        for(auto* button:{&lower,&higher}) {
            button->onClick=[this,button] {
                const auto key=audio.keyDetector.key.load();
                const auto t=audio.tuning.load();
                const int base=t.root<0 ? key.root : t.root;
                root.setSelectedId(2+(base+(button==&lower ? 11 : 1))%12,dontSendNotification);
                if(t.root<0) scale.setSelectedId(key.minor?2:1,dontSendNotification);
                saveTune();
            };
        }
        lockKey.onClick=[this] {
            const auto key=audio.keyDetector.key.load();
            const bool locked=lockKey.getToggleState();
            root.setSelectedId(locked ? key.root+2 : 1,dontSendNotification);
            if(locked) scale.setSelectedId(key.minor?2:1,dontSendNotification);
            saveTune();
        };
        beatInput.onChange=[this] {
            const int id=beatInput.getSelectedId();
            host.chooseBeat(id==1?-1:id==2?-2:id-3);
        };
        knob(room, fx.reverb, accent);
        knob(echo, fx.echo, Colour(0xff99a5ff));
        knob(tone, audio.tone.load()*100, accent);
        knob(warmth, audio.warmth.load()*100, warning);
        knob(level, audio.levelDb.load(), accent);
        level.setDoubleClickReturnValue(true, 0.);
        level.onValueChange = [this] { audio.levelDb = float(level.getValue()); };
        tone.onValueChange = [this] { audio.tone = float(tone.getValue()*.01); };
        warmth.onValueChange = [this] { audio.warmth = float(warmth.getValue()*.01); };
        room.onValueChange = echo.onValueChange = [this] {
            auto next = audio.fx.load();
            next.echo = uint8_t(echo.getValue());
            next.reverb = uint8_t(room.getValue());
            audio.fx = next;
            repaint();
            host.persist();
        };
        const char* modes[] {"OFF", "SOFT", "TIGHT"};
        for (int i = 0; i < 3; ++i) {
            addAndMakeVisible(gate[i]);
            gate[i].setButtonText(modes[i]);
            gate[i].setColour(TextButton::buttonColourId, Colour(0xff283247));
            gate[i].setColour(TextButton::buttonOnColourId, accent);
            gate[i].setColour(TextButton::textColourOnId, background);
            gate[i].setToggleState(audio.gateMode == i, dontSendNotification);
            gate[i].onClick = [this, i] {
                audio.gateMode = i;
                for (int j = 0; j < 3; ++j) gate[j].setToggleState(i == j, dontSendNotification);
            };
            preset[i].setButtonText(String::fromUTF8(styles[i].name));
            preset[i].setToggleState(currentStyle() == i, dontSendNotification);
            preset[i].onClick = [this, i] {
                const auto next = Fx::preset(i);
                audio.fx = next;
                tone.setValue(styles[i].tonePercent,sendNotificationSync);
                auto tune=karaoke::TuneSettings::preset(i);
                const auto previous=audio.tuning.load();
                tune.root=previous.root;
                tune.scale=previous.scale;
                audio.tuning=tune;
                audio.mic1Strip.autoTune=tune.enabled!=0;
                audio.mic2Strip.autoTune=tune.enabled!=0;
                recallTune();
                room.setValue(next.reverb, dontSendNotification);
                echo.setValue(next.echo, dontSendNotification);
                repaint();
                host.persist();
                for (int j = 0; j < 3; ++j) preset[j].setToggleState(i == j, dontSendNotification);
            };
        }
        setSize(900, 734);
        timerCallback();
        startTimerHz(30);
    }
    ~Console() override {
        stopTimer();
        if(savePending) host.persist();
        if (dialog) dialog->clearContentComponent();
        if (dialog) dialog->exitModalState(0);
    }
    void resized() override {
        hide.setBounds(733, 12, 143, 32);
        for(int i=0;i<2;++i) {
            const int x=24+i*432;
            micGain[i].setBounds(x+48,658,215,30);
            micMute[i].setBounds(x+268,658,66,30);
            micTune[i].setBounds(x+342,658,66,30);
        }
        driver.setBounds(254, 74, 108, 34);
        reconnect.setBounds(372, 74, 100, 34);
        setup.setBounds(482, 74, 132, 34);
        mute.setBounds(669, 74, 92, 34);
        bypass.setBounds(771, 74, 105, 34);
        for (int i = 0; i < 3; ++i) preset[i].setBounds(24+i*288, 133, 276, 40);
        room.setBounds(64, 231, 180, 180);
        echo.setBounds(326, 231, 180, 180);
        tone.setBounds(570, 233, 96, 112);
        warmth.setBounds(671, 233, 96, 112);
        level.setBounds(772, 233, 96, 112);
        for (int i = 0; i < 3; ++i) gate[i].setBounds(674 + i*61, 356, 56, 30);
        breath.setBounds(580, 399, 278, 34);
        beatInput.setBounds(40,509,188,30);
        lower.setBounds(236,470,36,29);
        higher.setBounds(515,470,36,29);
        lockKey.setBounds(239,509,90,30);
        root.setBounds(336,509,76,30);
        scale.setBounds(419,509,132,30);
        glue.setBounds(564,492,98,106);
        speed.setBounds(665,492,98,106);
        human.setBounds(766,492,98,106);
    }
    void paint(Graphics& g) override {
        g.fillAll(background);
        auto label = [&](String text, int x, int y, int w, float size, Colour colour,
                         Justification align = Justification::centred) {
            g.setColour(colour);
            g.setFont(Font(FontOptions("Segoe UI", size, Font::bold)));
            g.drawFittedText(text, x, y, w, 24, align, 1);
        };
        label("VocalPrep", 24, 14, 110, 23, Colours::white, Justification::centredLeft);
        label("KARAOKE", 133, 15, 80, 14, accent);
        g.setColour(led);
        g.fillEllipse(224, 23, 10, 10);
        label(status, 242, 16, 481, 14, led, Justification::centredLeft);
        for(int i=0;i<2;++i) {
            const int y=76+17*i;
            label(i?"OUT":"IN",24,y-10,32,12,dim,Justification::centredLeft);
            g.setColour(panel);
            g.fillRoundedRectangle(57,float(y),126,6,3);
            const float db=Decibels::gainToDecibels(peaks[i],-60.f);
            g.setColour(clip[i]?red:accent);
            g.fillRoundedRectangle(57,float(y),2.1f*(60+std::min(0.f,db)),6,3);
            label(clip[i] ? (i?"LIMIT":"CLIP") : String(db,1)+" dB",185,y-10,62,12,clip[i]?red:dim);
        }
        if (host.saveFailed) label("Unable to save audio settings", 340, 47, 270, 13, warning);
        g.setColour(panel);
        g.fillRoundedRectangle(24, 192, 524, 260, 14);
        g.fillRoundedRectangle(562, 192, 314, 260, 14);
        label("REVERB", 64, 207, 180, 16, Colours::white);
        label("ECHO", 326, 207, 180, 16, Colours::white);
        const auto fx = audio.fx.load();
        const auto& profile = styles[fx.style];
        const auto separator = String::fromUTF8("  •  ");
        label(String(profile.space) + " " + String(profile.decay, 1) + "s" + separator
              + "Pre-delay " + String(profile.preMs) + "ms" + separator + "Echo "
              + (fx.echo ? String(profile.leftMs) + "/" + String(profile.rightMs) + "ms" : String("OFF")),
              34, 417, 504, 14, dim);
        label("AUTO TONE", 570, 207, 96, 13, dim);
        label("WARMTH", 671, 207, 96, 13, dim);
        label("VOCAL LEVEL", 772, 207, 96, 13, Colours::white);
        label("NOISE GATE", 580, 359, 86, 13, dim);
        g.setColour(panel);
        g.fillRoundedRectangle(24,462,852,146,14);
        label(String::fromUTF8("HÒA BEAT & AUTO-TUNE"),40,473,186,15,accent,Justification::centredLeft);
        g.setColour(background);
        g.fillRoundedRectangle(278,470,231,29,8);
        label(keyText,280,473,227,14,warning);
        label(String::fromUTF8("Hòa Beat"),562,470,102,14,accent);
        label(String::fromUTF8("Tốc độ Tune"),663,470,102,14,Colour(0xffbbbfff));
        label(String::fromUTF8("Tự nhiên"),764,470,102,14,warning);
        label("Beat Duck",40,549,84,13,dim,Justification::centredLeft);
        label("Pitch",40,576,84,13,dim,Justification::centredLeft);
        g.setColour(background);
        g.fillRoundedRectangle(124,557,338,8,4);
        g.fillRoundedRectangle(124,584,338,8,4);
        g.setColour(accent);
        if(duckDb>.01f) g.fillRoundedRectangle(124,557,338*duckDb/3.5f,8,4);
        g.setColour(dim);
        g.drawVerticalLine(293,580,596);
        label("-50",124,576,36,11,dim);
        label("+50",426,576,36,11,dim);
        g.setColour(warning);
        g.fillRoundedRectangle(291+3.34f*jlimit(-50.f,50.f,cents),580,4,16,2);
        label(String(duckDb>.01f?-duckDb:0.f,1)+" dB",468,549,80,13,accent);
        label((cents>0?String("+"):String())+String(cents,0)+" c",468,576,80,13,warning);
        for(int i=0;i<2;++i) {
            const int x=24+i*432;
            g.setColour(panel);
            g.fillRoundedRectangle(float(x),618,420,80,12);
            label(i?"Mic 2 (Input 2)":"Mic 1 (Input 1)",x+14,625,118,16,Colours::white,Justification::centredLeft);
            label("Gain",x+14,661,36,13,dim,Justification::centredLeft);
            const float db=Decibels::gainToDecibels(micPeak[i],-60.f);
            g.setColour(background);
            g.fillRoundedRectangle(float(x+140),634,198,7,3);
            g.setColour(db>=0 ? red : db>-6 ? warning : accent);
            g.fillRoundedRectangle(float(x+140),634,3.3f*(60+std::min(0.f,db)),7,3);
            label(String(db,1)+" dB",x+340,625,68,13,dim);
        }
        label(juce::String::fromUTF8("KÊNH MICRO ĐỘC LẬP"),24,703,200,13,accent,Justification::centredLeft);
        label("Ctrl+Alt+M: Mute" + separator + "Ctrl+Alt+B: Bypass" + separator
              + "Ctrl+Alt+1/2/3: Preset", 285,703,590,13,dim,Justification::centredRight);
    }
private:
    bool savePending=false;
    int saveTicks=0;
    void timerCallback() override {
        if(savePending && ++saveTicks>=15) {
            saveTicks=0; savePending=false; host.persist();
        }
        const auto k=audio.keyDetector.key.load();
        const auto settings=audio.tuning.load();
        const bool manual=settings.root>=0;
        lower.setEnabled(manual || k.confidence>0);
        higher.setEnabled(manual || k.confidence>0);
        keyText=manual ? "Tone Beat: "+notes[settings.root]+
            (settings.scale==karaoke::Scale::minor ? "m" : settings.scale==karaoke::Scale::major ? "" : " chromatic")+" (Lock)" :
            audio.systemBeat.unavailable && host.beatStart==-2 ? String::fromUTF8("Loopback không khả dụng") :
            k.confidence==0 ? String("Tone Beat: --") :
            "Tone Beat: "+notes[k.root]+(k.minor?"m":"")+" ("+String(juce::roundToInt(k.confidence*.01f))+"%)";
        duckDb=audio.beatDuck.load();
        cents=audio.pitchCents.load();
        micPeak[0]=std::max(audio.mic1Strip.peak.exchange(0),micPeak[0]*.88f);
        micPeak[1]=std::max(audio.mic2Strip.peak.exchange(0),micPeak[1]*.88f);
        if(!sourcesReady || names!=host.channels) {
            sourcesReady=true;
            names=host.channels;
            beatInput.clear(dontSendNotification);
            beatInput.addItem(String::fromUTF8("Beat: Tắt"),1);
            beatInput.addItem("Windows Loopback",2);
            for(int i=2;i+1<host.channels.size();++i)
                    beatInput.addItem("Beat "+String(i+1)+"/"+String(i+2)+" - "+host.channels[i].fromFirstOccurrenceOf(String::fromUTF8("•  "),false,false),3+i);
        }
        beatInput.setSelectedId(host.beatStart==-1?1:host.beatStart==-2?2:host.beatStart+3,dontSendNotification);
        if (!dialog) host.configuring = false;
        auto* d = host.manager.getCurrentAudioDevice();
        driver.setEnabled(d && d->hasControlPanel());
        status = "No audio device";
        led = red;
        if (host.running()) {
            const bool native = host.asio() && hardware(d->getName());
            led = native ? accent : warning;
            const double rate = d->getCurrentSampleRate();
            const int size = d->getCurrentBufferSizeSamples();
            const auto sep = String::fromUTF8(" • ");
            status = String(host.asio() ? "ASIO" : "Shared fallback") + sep + d->getName()
                + sep + String(rate/1000, 1) + " kHz" + sep + String(size) + " smp" + sep
                + latencyText(rate, d->getInputLatencyInSamples(), d->getOutputLatencyInSamples());
        }
        if (audio.mute) {
            led = red;
            status = String::fromUTF8("MUTED • ") + status;
        }
        const float current[] { audio.inputPeak.exchange(0), audio.outputPeak.exchange(0) };
        const bool over[] { current[0] >= 1, audio.limited.exchange(false) };
        for (int i = 0; i < 2; ++i) {
            peaks[i] = std::max(current[i], peaks[i]*.88f);
            clip[i] = over[i] ? 30 : std::max(0, clip[i]-1);
        }
        repaint();
    }
};
}
