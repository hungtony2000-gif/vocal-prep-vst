#if VOCALPREP_KARAOKE_MODE && JucePlugin_Build_Standalone
#include "KaraokeDevices.h"
#include <juce_gui_extra/juce_gui_extra.h>
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <dbt.h>

namespace {
const Colour background(0xff0d1117), panel(0xff161f2c), accent(0xff00e5c8), dim(0xff98a9bf);
const Colour warning(0xffffc857), red(0xffff606c);

class Console final : public Component, private Timer {
    KaraokeHolder host;
    KaraokeAudio& audio = host.audio;
    ComboBox inputs;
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
    Console() {
        for (auto* b : { &driver, &reconnect, &setup, &hide, &mute, &bypass, &breath, preset, preset+1, preset+2 }) {
            addAndMakeVisible(b);
            b->setColour(TextButton::buttonColourId, Colour(0xff283247));
            b->setColour(TextButton::buttonOnColourId, b == &mute ? red : b == &bypass ? warning : accent);
            b->setColour(TextButton::textColourOnId, background);
        }
        hide.onClick = [this] { getTopLevelComponent()->setVisible(false); };
        addAndMakeVisible(inputs);
        inputs.setColour(ComboBox::backgroundColourId, background);
        inputs.setColour(ComboBox::arrowColourId, accent);
        inputs.setColour(ComboBox::outlineColourId, Colour(0xff273345));
        inputs.setTextWhenNothingSelected("No input");
        inputs.onChange = [this] { host.choose(inputs.getSelectedItemIndex()); };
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
                room.setValue(next.reverb, dontSendNotification);
                echo.setValue(next.echo, dontSendNotification);
                repaint();
                host.persist();
                for (int j = 0; j < 3; ++j) preset[j].setToggleState(i == j, dontSendNotification);
            };
        }
        setSize(900, 562);
        timerCallback();
        startTimerHz(25);
    }
    ~Console() override {
        stopTimer();
        if (dialog) dialog->clearContentComponent();
        if (dialog) dialog->exitModalState(0);
    }
    void resized() override {
        hide.setBounds(733, 12, 143, 32);
        inputs.setBounds(24, 74, 220, 34);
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
        label("INPUT CHANNEL", 24, 47, 180, 12, dim, Justification::centredLeft);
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
        label("Ctrl+Alt+M: Mute" + separator + "Ctrl+Alt+B: Bypass" + separator
              + "Ctrl+Alt+1/2/3: Preset", 24, 530, 852, 13, dim);
        for (int i = 0; i < 2; ++i) {
            int y = 477 + 32*i;
            label(i ? "OUTPUT" : "INPUT", 24, y-7, 72, 13, dim, Justification::centredLeft);
            const float db = Decibels::gainToDecibels(peaks[i], -60.f);
            g.setColour(panel);
            g.fillRoundedRectangle(102, float(y), 630, 10, 4);
            g.setGradientFill(ColourGradient(accent, 420, 0, warning, 730, 0, false));
            g.fillRoundedRectangle(102, float(y), (60+std::min(0.f, db))*10.5f, 10, 4);
            label(String(db, 1)+" dB", 736, y-7, 82, 13, dim);
            label(i ? "LIMIT" : "CLIP", 820, y-7, 56, 13, clip[i] ? red : dim);
        }
    }
private:
    void timerCallback() override {
        if (!dialog) host.configuring = false;
        if (names != host.channels) {
            names = host.channels;
            inputs.clear(dontSendNotification);
            inputs.addItemList(names, 1);
        }
        inputs.setSelectedItemIndex(names.isEmpty() ? -1 : host.selectedChannel(), dontSendNotification);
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

class WindowsEvents final {
    HWND hwnd = nullptr;
    HDEVNOTIFY notifications = nullptr;
    bool registered[5] {};

    static LRESULT CALLBACK receive(HWND window, UINT message, WPARAM w, LPARAM l,
                                    UINT_PTR, DWORD_PTR reference) {
        auto& console = *reinterpret_cast<Console*>(reference);
        if (message == WM_HOTKEY) {
            console.command(int(w));
            return 0;
        }
        if (message == WM_DEVICECHANGE) console.deviceChanged();
        return DefSubclassProc(window, message, w, l);
    }
public:
    explicit WindowsEvents(Console& console) {
        hwnd = CreateWindowExW(0, L"STATIC", L"VocalPrepKaraokeEvents", 0, 0, 0, 0, 0,
                               HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!hwnd || !SetWindowSubclass(hwnd, receive, 1, reinterpret_cast<DWORD_PTR>(&console))) {
            Logger::writeToLog("Warning: karaoke global shortcuts unavailable.");
            return;
        }
        // Message-only windows need explicit registration for interface changes.
        DEV_BROADCAST_DEVICEINTERFACE_W filter {};
        filter.dbcc_size = sizeof(filter);
        filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
        notifications = RegisterDeviceNotificationW(hwnd, &filter,
                            DEVICE_NOTIFY_WINDOW_HANDLE | DEVICE_NOTIFY_ALL_INTERFACE_CLASSES);
        if (!notifications) Logger::writeToLog("Warning: using audio device polling only.");
        constexpr char keys[] = "MB123";
        for (int i = 0; i < 5; ++i) {
            registered[i] = RegisterHotKey(hwnd, i+1, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, keys[i]) != 0;
            if (!registered[i])
                Logger::writeToLog("Warning: Ctrl+Alt+" + String::charToString(keys[i]) + " unavailable.");
        }
    }
    ~WindowsEvents() {
        if (!hwnd) return;
        for (int i = 0; i < 5; ++i)
            if (registered[i]) UnregisterHotKey(hwnd, i+1);
        if (notifications) UnregisterDeviceNotification(notifications);
        RemoveWindowSubclass(hwnd, receive, 1);
        DestroyWindow(hwnd);
    }
};

class KaraokeTray final : public SystemTrayIconComponent, private Timer {
    DocumentWindow& window;
    Console& console;
    String lastTip;
    void timerCallback() override {
        const auto tip = console.tooltip();
        if (tip == lastTip) return;
        lastTip = tip;
        Image icon(Image::ARGB, 32, 32, true);
        Graphics g(icon);
        g.setColour(background);
        g.fillEllipse(0, 0, 32, 32);
        g.setColour(console.muted() ? red : console.bypassed() ? warning : accent);
        g.fillRoundedRectangle(12, 4, 8, 15, 4);
        g.drawRoundedRectangle(8, 10, 16, 13, 6, 2);
        g.drawLine(16, 23, 16, 28, 2);
        g.drawLine(11, 28, 21, 28, 2);
        if (console.muted()) g.drawLine(5, 27, 27, 5, 3);
        setIconImage(icon, {});
        setIconTooltip(tip);
    }
    void selected(int id) {
        if (id == 7) {
            if (window.isVisible() && !window.isMinimised()) window.setVisible(false);
            else show();
        } else if (id == 8) {
            JUCEApplication::quit();
        } else {
            console.command(id);
        }
    }
public:
    KaraokeTray(DocumentWindow& w, Console& c) : window(w), console(c) {
        timerCallback();
        startTimer(150);
    }
    void show() {
        window.setVisible(true);
        window.setMinimised(false);
        window.toFront(true);
        window.grabKeyboardFocus();
    }
    void mouseDoubleClick(const MouseEvent& e) override {
        if (e.mods.isLeftButtonDown()) show();
    }
    void mouseDown(const MouseEvent& e) override {
        if (e.mods.isLeftButtonDown()) {
            show();
            return;
        }
        if (!e.mods.isRightButtonDown()) return;
        PopupMenu menu, presets;
        menu.addItem(7, "Show / Hide Window");
        menu.addSeparator();
        menu.addItem(1, "Mute Mic", true, console.muted());
        menu.addItem(2, "Bypass FX", true, console.bypassed());
        for (int i = 0; i < 3; ++i)
            presets.addItem(i+3, String::fromUTF8(styles[i].name), true, console.currentStyle() == i);
        menu.addSubMenu("Preset", presets);
        menu.addItem(6, "Reconnect Audio");
        menu.addSeparator();
        menu.addItem(8, "Quit");
        menu.showMenuAsync(PopupMenu::Options().withTargetScreenArea(
            juce::Rectangle<int>(Desktop::getMousePosition().x, Desktop::getMousePosition().y, 1, 1)),
            [safe = Component::SafePointer<KaraokeTray>(this)](int id) {
                if (safe && id) safe->selected(id);
            });
    }
};

class KaraokeWindow final : public DocumentWindow {
    std::unique_ptr<KaraokeTray> tray;
    std::unique_ptr<WindowsEvents> events;
public:
    KaraokeWindow() : DocumentWindow("VocalPrep Karaoke", background, closeButton | minimiseButton) {
        setUsingNativeTitleBar(true);
        auto* content = new Console;
        setContentOwned(content, true);
        centreWithSize(getWidth(), getHeight());
        tray = std::make_unique<KaraokeTray>(*this, *content);
        events = std::make_unique<WindowsEvents>(*content);
        setVisible(true);
    }
    void closeButtonPressed() override { setVisible(false); }
    void restore() { tray->show(); }
};

class KaraokeApp final : public JUCEApplication {
    std::unique_ptr<KaraokeWindow> window;
public:
    const String getApplicationName() override { return "VocalPrep Karaoke"; }
    const String getApplicationVersion() override { return JucePlugin_VersionString; }
    bool moreThanOneInstanceAllowed() override { return false; }
    void anotherInstanceStarted(const String&) override { if (window) window->restore(); }
    void initialise(const String&) override { window = std::make_unique<KaraokeWindow>(); }
    void shutdown() override { window.reset(); }
};
}
START_JUCE_APPLICATION(KaraokeApp)
#endif
