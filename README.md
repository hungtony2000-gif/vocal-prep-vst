# vocal-prep-vst

## VocalPrep Karaoke for Windows

Use headphones, select the microphone input, then click **MUTE** to start monitoring.
**BYPASS** returns the selected mic to both outputs with the safety limiter still active.
**Audio Setup** changes the device, channels, sample rate and buffer size. Settings are
stored in `%APPDATA%\VocalPrepKaraoke\audio_settings.xml`. **Reconnect** rescans devices.

**REVERB** and **ECHO** set direct intensities from 0% to 100%. Selecting a preset
recalls both values (Pop 40/32, Ballad 68/58, Acoustic 22/0). Raising Acoustic's echo
adds short 210/235 ms repeats. Wet effects duck by up to 2.75 dB while singing.
The app remembers the last preset and both intensities.

**VOCAL LEVEL** adjusts both live and bypass output before limiting. Double-click
to reset to 0 dB. **NOISE GATE** starts at SOFT. Choose TIGHT for more suppression
or OFF for quiet sources. The I/O time sums the driver's input and output latency
reports. The displayed buffer size is already accounted for by the driver.

Closing the window or clicking **Minimize to Tray** keeps monitoring active. Click the
tray icon to restore the window. Right-click it for controls or **Quit** to release
the device and shortcuts. An unavailable shortcut leaves the other controls active.

| Global shortcut | Action |
| --- | --- |
| Ctrl + Alt + M | Toggle mute |
| Ctrl + Alt + B | Toggle bypass |
| Ctrl + Alt + 1 | Pop / Nhạc trẻ |
| Ctrl + Alt + 2 | Ballad / Bolero |
| Ctrl + Alt + 3 | Mộc / Acoustic |

Green indicates hardware ASIO. Automatic selection requests 48 kHz and the largest
supported buffer up to 128 samples. Yellow indicates shared Windows Audio or a manually
selected ASIO wrapper. Red indicates mute or a disconnected device. The latency
readout estimates the round trip from driver-reported latencies or two buffers.
Measure with a physical loopback to check the 8 ms target. Shared mode and some drivers
can exceed it. Only the effect returns are delayed.

## Build

Use Visual Studio C++ x64 build tools, a Windows SDK and CMake 3.22 or newer.
Check out JUCE into `JUCE/` as in the Windows workflows. Put the Steinberg SDK common
headers in `third_party/asiosdk/common/` or pass `-DASIO_SDK_DIR=<common-directory>`.
Without these headers the default local build supports shared Windows Audio only.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release --target VocalPrepKaraoke_Standalone KaraokeTests
.\build\Release\KaraokeTests.exe
```

JUCE builds the shared code in `VocalPrepKaraoke` and links the executable in
`VocalPrepKaraoke_Standalone`. Find the single executable at
`build/VocalPrepKaraoke_artefacts/Release/Standalone/VocalPrepKaraoke.exe`.
The original targets remain `VocalPrep_VST3` and `VocalPrep_Standalone`.

The karaoke workflow searches recursively under `third_party/asiosdk` for `iasiodrv.h`.
If absent, it uses the `ASIO_SDK_URL` secret to download a ZIP containing the SDK
headers. When no URL is configured, it uses the headers bundled with the pinned JUCE
checkout. It enables `REQUIRE_ASIO`, runs the signal tests and uploads the executable. Tags starting
with `v` also attach it to the matching GitHub release.
