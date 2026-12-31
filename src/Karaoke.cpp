#if VOCALPREP_KARAOKE_MODE && JucePlugin_Build_Standalone
#include "KaraokeConsole.h"
#include <juce_gui_extra/juce_gui_extra.h>
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <dbt.h>

namespace {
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
