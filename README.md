# vocal-prep-vst

## VocalPrep Karaoke for Windows

Use headphones and click **MUTE** to start monitoring. Input 1 and Input 2
each have their own trim (±24 dB), mute, dynamics and Tune. Both start at
0 dB and unmuted. Mono devices leave Mic 2 silent. Mute an unused input
to suspend its processing. Two live inputs share a 2 dB headroom trim.
**BYPASS** monitors the trimmed dry voices with safety limiting.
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
can exceed it. Mic-only monitoring with tuning bypassed has no added lookahead.
The mixed bus adds 16 samples of limiter lookahead. Pitch correction uses
pitch-dependent grain delays. Driver latency excludes these and the beat FIFO.

### Beat and tuning

Beat input starts off. Select a stereo input pair starting at Input 3 or higher
or Windows process loopback. Loopback captures other applications and excludes
Karaoke itself. Route the original player away from the monitor output to
avoid hearing both the original and processed beat. On Windows systems without
process loopback support, use an interface loopback pair.

| Preset | Beat Glue | Auto-Tune | Retune | Humanize |
| --- | ---: | --- | ---: | ---: |
| Pop / Nhạc trẻ | 65% | On | 22 ms | 35% |
| Ballad / Bolero | 55% | On | 50 ms | 65% |
| Mộc / Acoustic | 35% | Off | 75 ms | 80% |

Preset changes set Auto Tone to 55%, 45% or 30% respectively and recall Tune
on both microphones. Individual gains and mutes are preserved. The pitch meter
follows the louder input. Auto follows the detected major or minor key and fades correction out below
45% confidence. Use **Khóa Tone** or select a root and scale for manual tuning
without a beat. Beat Duck displays the 2.2 kHz cut. Pitch displays the applied
correction in cents, with the marker limited to ±50 cents.

For automatic detection, let the instrumental intro play with both mics quiet.
The detector analyses 8192-sample windows only when the beat exceeds −45 dBFS
and both voices are below −34 dBFS. It holds the last key while singing and
compensates for detuning up to half a semitone in Auto. Use **−** or **+**
to lock a neighbouring key. These buttons change the vocal scale only.
Release **Khóa Tone** to follow the beat again.

The device watchdog retries the selected stream on a driver fault, a sample
rate mismatch or two seconds of missing callbacks. Windows process loopback
reconnects independently. The optional muted Windows probes are
`KaraokeTests.exe --probe-recovery`, `--probe-shared` and `--probe-asio`.
A driver xrun count of −1 means the measurement is unavailable.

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
