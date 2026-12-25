#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace {
constexpr double kPi = 3.14159265358979323846;

inline double dbToLin(double db) { return std::pow(10.0, db * 0.05); }
inline double linToDb(double lin) { return 20.0 * std::log10(std::max(lin, 1e-6)); }

struct FactoryPreset {
    const char* name;
    bool voiceover;
    float amount;
    float aiClean;
    float warmth;
    float output;
};

constexpr std::array<FactoryPreset, 6> kFactoryPresets {{
    { "Vocal - Clean Pre-Mix",       false, 50.0f, 25.0f, 30.0f, 0.0f },
    { "Vocal - Ballad / Moc",        false, 40.0f, 20.0f, 25.0f, 0.0f },
    { "Vocal - Pop / Hien Dai",      false, 65.0f, 30.0f, 40.0f, 0.0f },
    { "Vocal - Mic Mong / Toi",      false, 55.0f, 25.0f, 60.0f, 0.5f },
    { "Voiceover - Podcast / Video", true,  60.0f, 55.0f, 25.0f, 1.5f },
    { "Voiceover - Tin Tuc / Ro Loi",true,  65.0f, 65.0f, 10.0f, 2.0f }
}};

struct ParamSmoother {
    double current = 0.0;
    double target = 0.0;
    double coeff = 0.01;

    void prepare(double sr, double timeSec, double initialVal) {
        coeff = 1.0 - std::exp(-1.0 / std::max(1.0, timeSec * sr));
        current = initialVal;
        target = initialVal;
    }

    void setTarget(double v) { target = v; }

    double next() {
        current += coeff * (target - current);
        return current;
    }
};

struct Biquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;

    void reset() { z1 = 0.0; z2 = 0.0; }

    double process(double x) {
        double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }

    void setHighpass(double sr, double freq, double Q = 0.7071) {
        double w0 = 2.0 * kPi * std::clamp(freq, 20.0, sr * 0.45) / sr;
        double cs = std::cos(w0), sn = std::sin(w0);
        double alpha = sn / (2.0 * Q);
        double a0 = 1.0 + alpha;
        b0 = ((1.0 + cs) * 0.5) / a0;
        b1 = (-(1.0 + cs)) / a0;
        b2 = ((1.0 + cs) * 0.5) / a0;
        a1 = (-2.0 * cs) / a0;
        a2 = (1.0 - alpha) / a0;
    }

    void setBandpass(double sr, double freq, double Q) {
        double w0 = 2.0 * kPi * std::clamp(freq, 20.0, sr * 0.45) / sr;
        double cs = std::cos(w0), sn = std::sin(w0);
        double alpha = sn / (2.0 * Q);
        double a0 = 1.0 + alpha;
        b0 = alpha / a0;
        b1 = 0.0;
        b2 = -alpha / a0;
        a1 = (-2.0 * cs) / a0;
        a2 = (1.0 - alpha) / a0;
    }

    void setPeak(double sr, double freq, double Q, double gainDb) {
        double A = std::pow(10.0, gainDb / 40.0);
        double w0 = 2.0 * kPi * std::clamp(freq, 20.0, sr * 0.45) / sr;
        double cs = std::cos(w0), sn = std::sin(w0);
        double alpha = sn / (2.0 * Q);
        double a0 = 1.0 + alpha / A;
        b0 = (1.0 + alpha * A) / a0;
        b1 = (-2.0 * cs) / a0;
        b2 = (1.0 - alpha * A) / a0;
        a1 = (-2.0 * cs) / a0;
        a2 = (1.0 - alpha / A) / a0;
    }

    void setHighShelf(double sr, double freq, double gainDb, double Q = 0.7071) {
        double A = std::pow(10.0, gainDb / 40.0);
        double w0 = 2.0 * kPi * std::clamp(freq, 20.0, sr * 0.45) / sr;
        double cs = std::cos(w0), sn = std::sin(w0);
        double alpha = sn / (2.0 * Q);
        double twoSqrtAAlpha = 2.0 * std::sqrt(A) * alpha;
        double a0 = (A + 1.0) - (A - 1.0) * cs + twoSqrtAAlpha;
        b0 = (A * ((A + 1.0) + (A - 1.0) * cs + twoSqrtAAlpha)) / a0;
        b1 = (-2.0 * A * ((A - 1.0) + (A + 1.0) * cs)) / a0;
        b2 = (A * ((A + 1.0) + (A - 1.0) * cs - twoSqrtAAlpha)) / a0;
        a1 = (2.0 * ((A - 1.0) - (A + 1.0) * cs)) / a0;
        a2 = ((A + 1.0) - (A - 1.0) * cs - twoSqrtAAlpha) / a0;
    }
};

struct EnvFollower {
    double att = 0.01, rel = 0.001, env = 0.0;

    void setTimes(double sr, double attSec, double relSec) {
        att = 1.0 - std::exp(-1.0 / std::max(1.0, attSec * sr));
        rel = 1.0 - std::exp(-1.0 / std::max(1.0, relSec * sr));
    }

    void reset() { env = 0.0; }

    double process(double x) {
        double a = std::abs(x);
        double c = (a > env) ? att : rel;
        env += c * (a - env);
        return env;
    }
};

struct SimpleComp {
    EnvFollower env;
    void prepare(double sr, double attSec, double relSec) { env.setTimes(sr, attSec, relSec); }
    void reset() { env.reset(); }
    double process(double x, double threshDb, double ratio) {
        double eDb = linToDb(env.process(x));
        double over = std::max(0.0, eDb - threshDb);
        double gainDb = -(over * (1.0 - 1.0 / std::max(1.0, ratio)));
        return x * dbToLin(gainDb);
    }
};

struct WarmSaturator {
    Biquad preTilt, postTilt;
    double dcX1 = 0.0, dcY1 = 0.0;

    void prepare(double sr) {
        reset();
        preTilt.setHighShelf(sr, 4500.0, -2.5);
        postTilt.setHighShelf(sr, 4500.0, 2.5);
    }

    void reset() {
        preTilt.reset();
        postTilt.reset();
        dcX1 = 0.0;
        dcY1 = 0.0;
    }

    double process(double x, double warmthAmount) {
        if (warmthAmount <= 0.001) return x;
        double s = preTilt.process(x);
        double drive = 1.0 + warmthAmount * 2.6;
        double bias  = 0.065 * warmthAmount;
        double sat   = (std::tanh(s * drive + bias) - std::tanh(bias)) / drive;

        double clean = sat - dcX1 + 0.996 * dcY1;
        dcX1 = sat;
        dcY1 = clean;

        double wet = postTilt.process(clean);
        double mix = std::clamp(warmthAmount * 0.85, 0.0, 0.85);
        return x * (1.0 - mix) + wet * mix;
    }
};

// ============================================================================
// DEEPFILTERNET 3 ONNX RUNTIME ENGINE (Safe static loader, NULL log_level)
// ============================================================================
class DeepFilterEngine {
public:
    using FnCreate       = void* (*)(const char*, float, const char*);
    using FnGetFrameLen  = size_t (*)(void*);
    using FnProcessFrame = float (*)(void*, float*, float*);
    using FnSetAttenLim  = void (*)(void*, float);
    using FnFree         = void (*)(void*);

    // Status: 0 = fallback (no dll/model), 1 = active DFN3 ONNX, 2 = non-48kHz project
    std::atomic<int> status{ 0 };

    ~DeepFilterEngine() { release(); }

    void release() {
        auto& api = getApi();
        for (int c = 0; c < 2; ++c) {
            if (states[c] && api.freeState) api.freeState(states[c]);
            states[c] = nullptr;
        }
        ready = false;
        preparedSr = 0.0;
    }

    bool prepare(int channels, double sampleRate) {
        const int targetCh = std::clamp(channels, 1, 2);

        if (std::abs(sampleRate - 48000.0) > 100.0) {
            release();
            status.store(2);
            return false;
        }

        // Reuse existing ONNX states if channel count and sample rate did not change
        if (ready && targetCh == numCh && std::abs(sampleRate - preparedSr) < 1.0) {
            for (int c = 0; c < 2; ++c) {
                std::fill(inFifo[c].begin(), inFifo[c].end(), 0.0f);
                std::fill(outFifo[c].begin(), outFifo[c].end(), 0.0f);
                fifoPos[c] = 0;
            }
            status.store(1);
            return true;
        }

        release();
        numCh = targetCh;

        juce::File dllFile, modelFile;
        if (!locateAssets(dllFile, modelFile)) {
            status.store(0);
            return false;
        }

        auto& api = getApi();
        if (!api.ensureLoaded(dllFile)) {
            status.store(0);
            return false;
        }

        const juce::String modelPath = modelFile.getFullPathName();
        for (int c = 0; c < numCh; ++c) {
            // CRITICAL: pass nullptr (NULL) for log_level to disable Rust logger cleanly
            states[c] = api.create(modelPath.toRawUTF8(), 12.0f, nullptr);
            if (!states[c]) {
                release();
                status.store(0);
                return false;
            }
        }

        frameLen = static_cast<int>(api.getFrameLen(states[0]));
        if (frameLen < 64 || frameLen > 1024) frameLen = 480;

        for (int c = 0; c < 2; ++c) {
            inFifo[c].assign(static_cast<size_t>(frameLen), 0.0f);
            outFifo[c].assign(static_cast<size_t>(frameLen), 0.0f);
            fifoPos[c] = 0;
            lastLim[c] = 12.0f;
        }

        preparedSr = sampleRate;
        ready = true;
        status.store(1);
        return true;
    }

    bool isReady() const { return ready; }

    // FIFO (1 hop = 480) + DFN3 lookahead (2 hops = 960) = 1440 samples (30ms @ 48kHz)
    int getLatencySamples() const { return ready ? (frameLen * 3) : 0; }

    float processSample(int ch, float sample, float attenLimDb) {
        if (!ready || ch < 0 || ch >= numCh || !states[ch]) return sample;
        auto& api = getApi();
        int idx = fifoPos[ch];
        inFifo[ch][static_cast<size_t>(idx)] = sample;
        float out = outFifo[ch][static_cast<size_t>(idx)];
        ++idx;

        if (idx >= frameLen) {
            const float safeLim = std::clamp(attenLimDb, 1.0f, 45.0f);
            if (api.setAttenLim && std::abs(safeLim - lastLim[ch]) > 0.25f) {
                api.setAttenLim(states[ch], safeLim);
                lastLim[ch] = safeLim;
            }
            api.processFrame(states[ch], inFifo[ch].data(), outFifo[ch].data());
            idx = 0;
        }
        fifoPos[ch] = idx;
        return out;
    }

private:
    struct DfApi {
        juce::DynamicLibrary lib;
        FnCreate create = nullptr;
        FnGetFrameLen getFrameLen = nullptr;
        FnProcessFrame processFrame = nullptr;
        FnSetAttenLim setAttenLim = nullptr;
        FnFree freeState = nullptr;
        bool tried = false;
        bool loaded = false;
        juce::CriticalSection lock;

        bool ensureLoaded(const juce::File& dllFile) {
            const juce::ScopedLock sl(lock);
            if (tried) return loaded;
            tried = true;
            if (!lib.open(dllFile.getFullPathName())) return false;
            create       = reinterpret_cast<FnCreate>(lib.getFunction("df_create"));
            getFrameLen  = reinterpret_cast<FnGetFrameLen>(lib.getFunction("df_get_frame_length"));
            processFrame = reinterpret_cast<FnProcessFrame>(lib.getFunction("df_process_frame"));
            setAttenLim  = reinterpret_cast<FnSetAttenLim>(lib.getFunction("df_set_atten_lim"));
            freeState    = reinterpret_cast<FnFree>(lib.getFunction("df_free"));
            if (!create || !getFrameLen || !processFrame || !freeState) {
                lib.close();
                return false;
            }
            loaded = true;
            return true;
        }
    };

    static DfApi& getApi() {
        static DfApi api;
        return api;
    }

    static bool locateAssets(juce::File& outDll, juce::File& outModel) {
        std::vector<juce::File> dirs;
        // Prefer currentExecutableFile first (resolves directly to the .vst3 binary folder)
        auto exeFile = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
        auto appFile = juce::File::getSpecialLocation(juce::File::currentApplicationFile);

        dirs.push_back(exeFile.getParentDirectory());
        dirs.push_back(exeFile.getParentDirectory().getParentDirectory().getChildFile("Resources"));
        dirs.push_back(appFile.getParentDirectory());
        dirs.push_back(appFile.getChildFile("Contents").getChildFile("x86_64-win"));

        for (const auto& d : dirs) {
            auto candDll   = d.getChildFile("df.dll");
            auto candModel = d.getChildFile("DeepFilterNet3_onnx.tar.gz");
            if (candDll.existsAsFile() && candModel.existsAsFile()) {
                outDll   = candDll;
                outModel = candModel;
                return true;
            }
        }
        return false;
    }

    bool ready = false;
    double preparedSr = 0.0;
    int numCh = 1;
    int frameLen = 480;

    void* states[2] = { nullptr, nullptr };
    std::vector<float> inFifo[2], outFifo[2];
    int fifoPos[2] = { 0, 0 };
    float lastLim[2] = { 12.0f, 12.0f };
};

// ============================================================================
// ZERO-CLICK SMART ASSIST FFT LEARNER (2048-pt Hann FFT, ~5s active speech)
// ============================================================================
class SmartSpectrumLearner {
public:
    static constexpr int kN = 2048;
    static constexpr int kTargetFrames = 115;

    // 0 = READY, 1 = SCANNING, 2 = LOCKED
    std::atomic<int> state{ 0 };
    std::atomic<int> progressPct{ 0 };

    std::atomic<float> hpfHz{ 85.0f };
    std::atomic<float> mudHz{ 220.0f };
    std::atomic<float> harshHz{ 2800.0f };
    std::atomic<float> sibHz{ 6800.0f };
    std::atomic<float> dynBoost{ 0.0f };

    SmartSpectrumLearner() {
        for (int i = 0; i < kN; ++i)
            hann[i] = 0.5 * (1.0 - std::cos(2.0 * kPi * i / (kN - 1)));
        resetScan();
    }

    void prepare(double sampleRate) { sr = std::max(sampleRate, 8000.0); }

    void resetScan() {
        writePos = 0;
        activeFrames = 0;
        crestSum = 0.0;
        accSpec.fill(0.0);
        progressPct.store(0);
        state.store(0);
    }

    void restoreLocked(float hpf, float mud, float harsh, float sib, float dyn) {
        hpfHz.store(std::clamp(hpf, 70.0f, 125.0f));
        mudHz.store(std::clamp(mud, 130.0f, 380.0f));
        harshHz.store(std::clamp(harsh, 2000.0f, 4200.0f));
        sibHz.store(std::clamp(sib, 4500.0f, 10000.0f));
        dynBoost.store(std::clamp(dyn, 0.0f, 0.8f));
        progressPct.store(100);
        state.store(2);
    }

    void pushSample(double x) {
        if (state.load(std::memory_order_relaxed) == 2) return;
        buf[static_cast<size_t>(writePos++)] = x;
        if (writePos < kN) return;
        writePos = 0;

        double sumSq = 0.0, peak = 0.0;
        for (int i = 0; i < kN; ++i) {
            double v = buf[static_cast<size_t>(i)];
            sumSq += v * v;
            peak = std::max(peak, std::abs(v));
        }
        double rms = std::sqrt(sumSq / kN);
        if (linToDb(rms) < -40.0) return;

        if (state.load(std::memory_order_relaxed) == 0)
            state.store(1);

        for (int i = 0; i < kN; ++i) {
            re[static_cast<size_t>(i)] = buf[static_cast<size_t>(i)] * hann[static_cast<size_t>(i)];
            im[static_cast<size_t>(i)] = 0.0;
        }
        runRadix2FFT();

        for (int k = 1; k <= kN / 2; ++k) {
            double r = re[static_cast<size_t>(k)];
            double m = im[static_cast<size_t>(k)];
            accSpec[static_cast<size_t>(k)] += (r * r + m * m);
        }

        crestSum += (peak / std::max(rms, 1e-6));
        ++activeFrames;
        progressPct.store(std::min(100, (activeFrames * 100) / kTargetFrames));

        if (activeFrames >= kTargetFrames)
            finalizeTargets();
    }

private:
    void runRadix2FFT() {
        int j = 0;
        for (int i = 1; i < kN; ++i) {
            int bit = kN >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) {
                std::swap(re[static_cast<size_t>(i)], re[static_cast<size_t>(j)]);
                std::swap(im[static_cast<size_t>(i)], im[static_cast<size_t>(j)]);
            }
        }
        for (int len = 2; len <= kN; len <<= 1) {
            double ang = -2.0 * kPi / len;
            double wlenRe = std::cos(ang), wlenIm = std::sin(ang);
            for (int i = 0; i < kN; i += len) {
                double wRe = 1.0, wIm = 0.0;
                for (int k = 0; k < len / 2; ++k) {
                    int uIdx = i + k;
                    int vIdx = i + k + len / 2;
                    double uRe = re[static_cast<size_t>(uIdx)];
                    double uIm = im[static_cast<size_t>(uIdx)];
                    double vRe = re[static_cast<size_t>(vIdx)] * wRe - im[static_cast<size_t>(vIdx)] * wIm;
                    double vIm = re[static_cast<size_t>(vIdx)] * wIm + im[static_cast<size_t>(vIdx)] * wRe;
                    re[static_cast<size_t>(uIdx)] = uRe + vRe;
                    im[static_cast<size_t>(uIdx)] = uIm + vIm;
                    re[static_cast<size_t>(vIdx)] = uRe - vRe;
                    im[static_cast<size_t>(vIdx)] = uIm - vIm;
                    double nextWRe = wRe * wlenRe - wIm * wlenIm;
                    wIm = wRe * wlenIm + wIm * wlenRe;
                    wRe = nextWRe;
                }
            }
        }
    }

    double findPeakFreq(double loHz, double hiHz, double fallbackHz) const {
        const double binHz = sr / kN;
        int bLo = std::clamp(static_cast<int>(std::floor(loHz / binHz)), 1, kN / 2 - 1);
        int bHi = std::clamp(static_cast<int>(std::ceil(hiHz / binHz)), bLo, kN / 2 - 1);
        int bestBin = -1;
        double bestVal = 0.0;
        for (int b = bLo; b <= bHi; ++b) {
            double val = 0.25 * accSpec[static_cast<size_t>(b - 1)]
                       + 0.50 * accSpec[static_cast<size_t>(b)]
                       + 0.25 * accSpec[static_cast<size_t>(b + 1)];
            if (val > bestVal) {
                bestVal = val;
                bestBin = b;
            }
        }
        return (bestBin > 0) ? (bestBin * binHz) : fallbackHz;
    }

    void finalizeTargets() {
        const double f0    = findPeakFreq(85.0, 310.0, 125.0);
        const double hpf   = std::clamp(f0 * 0.72, 75.0, 115.0);
        const double mud   = findPeakFreq(140.0, 380.0, 220.0);
        const double harsh = findPeakFreq(2000.0, 4200.0, 2800.0);
        const double sib   = findPeakFreq(4800.0, 9800.0, 6800.0);

        const double avgCrest = crestSum / std::max(1, activeFrames);
        const double dBoost   = std::clamp((avgCrest - 3.6) * 0.28, 0.0, 0.75);

        hpfHz.store(static_cast<float>(hpf));
        mudHz.store(static_cast<float>(mud));
        harshHz.store(static_cast<float>(harsh));
        sibHz.store(static_cast<float>(sib));
        dynBoost.store(static_cast<float>(dBoost));
        progressPct.store(100);
        state.store(2);
    }

    double sr = 48000.0;
    std::array<double, kN> hann{}, buf{}, re{}, im{};
    std::array<double, kN / 2 + 1> accSpec{};
    int writePos = 0;
    int activeFrames = 0;
    double crestSum = 0.0;
};
} // namespace

// ============================================================================
// AUDIO PROCESSOR (VocalPrep v4.1: Stable DeepFilterNet3 + Smart Learn + Match)
// ============================================================================
class VocalPrepProcessor : public juce::AudioProcessor {
public:
    VocalPrepProcessor()
        : AudioProcessor(BusesProperties()
                             .withInput("Input", juce::AudioChannelSet::stereo(), true)
                             .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
          apvts(*this, nullptr, "PARAMS", createParams()) {}

    static juce::AudioProcessorValueTreeState::ParameterLayout createParams() {
        std::vector<std::unique_ptr<juce::RangedAudioParameter>> p;
        p.push_back(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID{ "amount", 1 }, "Process",
            juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 50.0f));
        p.push_back(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID{ "aiClean", 1 }, "AI Clean",
            juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 25.0f));
        p.push_back(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID{ "warmth", 1 }, "Warmth",
            juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 30.0f));
        p.push_back(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID{ "output", 1 }, "Output",
            juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f));
        p.push_back(std::make_unique<juce::AudioParameterBool>(
            juce::ParameterID{ "mode", 1 }, "Voiceover Mode", false));
        p.push_back(std::make_unique<juce::AudioParameterBool>(
            juce::ParameterID{ "active", 1 }, "Power", true));
        p.push_back(std::make_unique<juce::AudioParameterBool>(
            juce::ParameterID{ "match", 1 }, "Level Match Bypass", true));
        return { p.begin(), p.end() };
    }

    const juce::String getName() const override { return "VocalPrep"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return static_cast<int>(kFactoryPresets.size()); }
    int getCurrentProgram() override { return currentPreset.load(); }
    void setCurrentProgram(int index) override { applyPreset(index); }

    const juce::String getProgramName(int index) override {
        if (index >= 0 && index < static_cast<int>(kFactoryPresets.size()))
            return kFactoryPresets[static_cast<size_t>(index)].name;
        return {};
    }

    void changeProgramName(int, const juce::String&) override {}
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;

    void triggerRescan() { learner.resetScan(); }

    void applyPreset(int index) {
        const int clamped = std::clamp(index, 0, static_cast<int>(kFactoryPresets.size()) - 1);
        currentPreset.store(clamped);
        const auto& preset = kFactoryPresets[static_cast<size_t>(clamped)];

        auto setParam = [this](const char* id, float plainVal) {
            if (auto* param = apvts.getParameter(id)) {
                param->beginChangeGesture();
                param->setValueNotifyingHost(param->convertTo0to1(plainVal));
                param->endChangeGesture();
            }
        };

        setParam("mode",    preset.voiceover ? 1.0f : 0.0f);
        setParam("amount",  preset.amount);
        setParam("aiClean", preset.aiClean);
        setParam("warmth",  preset.warmth);
        setParam("output",  preset.output);
    }

    bool isBusesLayoutSupported(const BusesLayout& layouts) const override {
        const auto in = layouts.getMainInputChannelSet();
        const auto out = layouts.getMainOutputChannelSet();
        if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo())
            return false;
        return in == out;
    }

    void prepareToPlay(double sampleRate, int) override {
        int newLatency = 0;
        {
            const juce::SpinLock::ScopedLockType lock(dspLock);
            sr = std::max(sampleRate, 8000.0);
            const int activeCh = std::clamp(getTotalNumInputChannels(), 1, 2);

            dfEngine.prepare(activeCh, sr);
            dryDelaySamples = std::clamp(dfEngine.getLatencySamples(), 0, kMaxDryDelay - 1);
            newLatency = dryDelaySamples;

            for (int c = 0; c < 2; ++c) {
                dryDelayBuf[c].fill(0.0);
                dryDelayWrite[c] = 0;
            }

            learner.prepare(sr);

            const double initAmt = std::clamp((double)apvts.getRawParameterValue("amount")->load() / 100.0, 0.0, 1.0);
            const double initAi  = std::clamp((double)apvts.getRawParameterValue("aiClean")->load() / 100.0, 0.0, 1.0);
            const double initWrm = std::clamp((double)apvts.getRawParameterValue("warmth")->load() / 100.0, 0.0, 1.0);
            const double initOut = (double)apvts.getRawParameterValue("output")->load();
            const double initVo  = (apvts.getRawParameterValue("mode")->load() > 0.5f) ? 1.0 : 0.0;
            const double initPow = (apvts.getRawParameterValue("active")->load() > 0.5f) ? 1.0 : 0.0;

            amountSm.prepare(sr, 0.025, initAmt);
            aiCleanSm.prepare(sr, 0.030, initAi);
            warmthSm.prepare(sr, 0.025, initWrm);
            outLinSm.prepare(sr, 0.025, dbToLin(initOut));
            isVoSm.prepare(sr, 0.035, initVo);
            powerSm.prepare(sr, 0.020, initPow);
            autoMakeupSm.prepare(sr, 0.025, dbToLin(initAmt * (3.0 + initVo * 2.5)));
            ceilingLinSm.prepare(sr, 0.035, dbToLin(-3.0 + initVo * 2.0));
            matchGainLinSm.prepare(sr, 0.120, 1.0);

            hpfFreqSm.prepare(sr, 0.40, learner.hpfHz.load());
            mudFreqSm.prepare(sr, 0.40, learner.mudHz.load());
            harshFreqSm.prepare(sr, 0.40, learner.harshHz.load());
            sibFreqSm.prepare(sr, 0.40, learner.sibHz.load());

            inEnv.setTimes(sr, 0.04, 0.30);
            midEnv.setTimes(sr, 0.025, 0.14);
            lmEnv.setTimes(sr, 0.025, 0.14);
            umEnv.setTimes(sr, 0.025, 0.14);
            h1Env.setTimes(sr, 0.008, 0.080);
            h2Env.setTimes(sr, 0.008, 0.080);
            hiEnv.setTimes(sr, 0.04, 0.25);
            dryRmsEnv.setTimes(sr, 0.08, 0.40);
            wetRmsEnv.setTimes(sr, 0.08, 0.40);

            bpMid.setBandpass(sr, 900.0, 0.65);
            bpLm.setBandpass(sr, learner.mudHz.load(), 1.8);
            bpUm.setBandpass(sr, 340.0, 1.7);
            bpH1.setBandpass(sr, learner.harshHz.load(), 2.4);
            bpH2.setBandpass(sr, 3700.0, 2.2);
            bpHi.setBandpass(sr, 7000.0, 1.0);

            for (int c = 0; c < 2; ++c) {
                hpf[c].reset();
                eqLm[c].reset();
                eqUm[c].reset();
                eqH1[c].reset();
                eqH2[c].reset();
                shelfAir[c].reset();
                bpSib[c].setBandpass(sr, learner.sibHz.load(), 1.3);
                bpBody[c].setBandpass(sr, 1100.0, 0.55);
                gateEnv[c].setTimes(sr, 0.004, 0.15);
                sibEnv[c].setTimes(sr, 0.002, 0.040);
                bodyEnv[c].setTimes(sr, 0.004, 0.060);
                peakComp[c].prepare(sr, 0.003, 0.045);
                levelComp[c].prepare(sr, 0.018, 0.140);
                limComp[c].prepare(sr, 0.0005, 0.080);
                sat[c].prepare(sr);
                bpSib[c].reset();
                bpBody[c].reset();
                gateEnv[c].reset();
                sibEnv[c].reset();
                bodyEnv[c].reset();
                peakComp[c].reset();
                levelComp[c].reset();
                limComp[c].reset();
            }
            inEnv.reset(); midEnv.reset(); lmEnv.reset(); umEnv.reset();
            h1Env.reset(); h2Env.reset(); hiEnv.reset();
            dryRmsEnv.reset(); wetRmsEnv.reset();
            bpMid.reset(); bpLm.reset(); bpUm.reset(); bpH1.reset(); bpH2.reset(); bpHi.reset();
            autoGainDb = 0.0; lmCutDb = 0.0; umCutDb = 0.0; h1CutDb = 0.0; h2CutDb = 0.0; airGainDb = 0.0;
            ctrlCounter = 0;
        }

        // Notify host outside SpinLock to prevent re-entrant deadlock/crash in Cubase
        if (newLatency != getLatencySamples())
            setLatencySamples(newLatency);
    }

    void releaseResources() override {
        const juce::SpinLock::ScopedLockType lock(dspLock);
        dfEngine.release();
    }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
        juce::ScopedNoDenormals noDenormals;
        const juce::SpinLock::ScopedTryLockType tryLock(dspLock);
        if (!tryLock.isLocked()) return;

        const int numCh = std::min(buffer.getNumChannels(), 2);
        const int numSamples = buffer.getNumSamples();
        if (numCh == 0 || numSamples == 0) return;

        const bool targetActive = apvts.getRawParameterValue("active")->load() > 0.5f;
        const bool matchBypass  = apvts.getRawParameterValue("match")->load() > 0.5f;
        const double targetAmt  = std::clamp((double)apvts.getRawParameterValue("amount")->load() / 100.0, 0.0, 1.0);
        const double targetAi   = std::clamp((double)apvts.getRawParameterValue("aiClean")->load() / 100.0, 0.0, 1.0);
        const double targetWrm  = std::clamp((double)apvts.getRawParameterValue("warmth")->load() / 100.0, 0.0, 1.0);
        const double targetOut  = (double)apvts.getRawParameterValue("output")->load();
        const double targetVo   = (apvts.getRawParameterValue("mode")->load() > 0.5f) ? 1.0 : 0.0;

        powerSm.setTarget(targetActive ? 1.0 : 0.0);
        amountSm.setTarget(targetAmt);
        aiCleanSm.setTarget(targetAi);
        warmthSm.setTarget(targetWrm);
        outLinSm.setTarget(dbToLin(targetOut));
        isVoSm.setTarget(targetVo);
        autoMakeupSm.setTarget(dbToLin(targetAmt * (3.0 + targetVo * 2.5)));
        ceilingLinSm.setTarget(dbToLin(-3.0 + targetVo * 2.0));

        hpfFreqSm.setTarget(learner.hpfHz.load());
        mudFreqSm.setTarget(learner.mudHz.load());
        harshFreqSm.setTarget(learner.harshHz.load());
        sibFreqSm.setTarget(learner.sibHz.load());
        const double dynRatioBoost = learner.dynBoost.load();

        const double lvlAlpha   = 1.0 - std::exp(-1.0 / (0.55 * sr));
        const double mudAlpha   = 1.0 - std::exp(-1.0 / (0.12 * sr));
        const double harshAlpha = 1.0 - std::exp(-1.0 / (0.045 * sr));
        const double airAlpha   = 1.0 - std::exp(-1.0 / (0.80 * sr));
        const bool dfActive     = dfEngine.isReady();

        float* chL = buffer.getWritePointer(0);
        float* chR = (numCh > 1) ? buffer.getWritePointer(1) : nullptr;

        double lastEffGainDb = 0.0;

        for (int i = 0; i < numSamples; ++i) {
            const double amount     = amountSm.next();
            const double aiAmt      = aiCleanSm.next();
            const double warmth     = warmthSm.next();
            const double outLin     = outLinSm.next();
            const double isVo       = isVoSm.next();
            const double wetMix     = powerSm.next();
            const double makeupLin  = autoMakeupSm.next() * outLin;
            const double ceilingDb  = -3.0 + isVo * 2.0;
            const double ceilingLin = ceilingLinSm.next();

            const double curHpfBase = hpfFreqSm.next();
            const double curMudHz   = mudFreqSm.next();
            const double curHarshHz = harshFreqSm.next();
            const double curSibHz   = sibFreqSm.next();

            const double hpfHz       = std::clamp(curHpfBase + isVo * 10.0, 70.0, 125.0);
            const double gateThresh  = -53.0 + amount * (dfActive ? 7.0 : 11.0);
            const double gateRatio   = 1.0 + amount * (dfActive ? 0.9 : (1.4 + isVo * 0.8));
            const double peakRatio   = 1.0 + amount * (3.3 + dynRatioBoost);
            const double peakThresh  = -13.0 - amount * 7.0;
            const double levelRatio  = 1.0 + amount * (1.8 + isVo * 0.8 + dynRatioBoost * 0.7);
            const double levelThresh = -18.0 - amount * 8.0;
            const double lvlScale    = std::min(1.0, amount * 2.5);

            const double rawIn[2] = { chL[i], chR ? chR[i] : chL[i] };

            // Delay dry signal to stay time-aligned with DeepFilterNet3 PDC
            double dryAligned[2] = { rawIn[0], rawIn[1] };
            if (dryDelaySamples > 0) {
                for (int c = 0; c < numCh; ++c) {
                    int w = dryDelayWrite[c];
                    dryDelayBuf[c][static_cast<size_t>(w)] = rawIn[c];
                    int rIdx = (w - dryDelaySamples + kMaxDryDelay) & (kMaxDryDelay - 1);
                    dryAligned[c] = dryDelayBuf[c][static_cast<size_t>(rIdx)];
                    dryDelayWrite[c] = (w + 1) & (kMaxDryDelay - 1);
                }
                if (numCh == 1) dryAligned[1] = dryAligned[0];
            }

            // Stage 1: DeepFilterNet3 ONNX AI Denoise (Vocals max 24dB, Voiceover max 45dB)
            const float attenLimDb = static_cast<float>(std::clamp(aiAmt * (24.0 + isVo * 21.0), 1.0, 45.0));
            const double aiBlend   = std::clamp(aiAmt / 0.05, 0.0, 1.0);

            double cleanIn[2] = { dryAligned[0], dryAligned[1] };
            if (dfActive) {
                for (int c = 0; c < numCh; ++c) {
                    const double dfOut = static_cast<double>(
                        dfEngine.processSample(c, static_cast<float>(rawIn[c]), attenLimDb));
                    cleanIn[c] = dryAligned[c] * (1.0 - aiBlend) + dfOut * aiBlend;
                }
                if (numCh == 1) cleanIn[1] = cleanIn[0];
            }

            // Stage 2: Zero-Click Smart Learn FFT (reads AI-cleaned voice)
            const double monoClean = 0.5 * (cleanIn[0] + cleanIn[1]);
            learner.pushSample(monoClean);

            // Stage 3: Gated Auto-Leveler
            const double inPk = std::max(std::abs(cleanIn[0]), std::abs(cleanIn[1]));
            const double inDb = linToDb(inEnv.process(inPk));
            if (inDb > -45.0) {
                const double desired = std::clamp(-18.0 - inDb, -12.0, 20.0);
                autoGainDb += lvlAlpha * (desired - autoGainDb);
            }
            const double effGainDb = autoGainDb * lvlScale;
            lastEffGainDb = effGainDb;
            const double gLin = dbToLin(effGainDb);

            const double x[2] = { hpf[0].process(cleanIn[0] * gLin), hpf[1].process(cleanIn[1] * gLin) };
            const double m = 0.5 * (x[0] + x[1]);

            // Stage 4: Adaptive Spectral Analysis locked to Learned Frequencies
            const double midDb = linToDb(midEnv.process(bpMid.process(m)));
            const double lmDb  = linToDb(lmEnv.process(bpLm.process(m)));
            const double umDb  = linToDb(umEnv.process(bpUm.process(m)));
            const double h1Db  = linToDb(h1Env.process(bpH1.process(m)));
            const double h2Db  = linToDb(h2Env.process(bpH2.process(m)));
            const double hiDb  = linToDb(hiEnv.process(bpHi.process(m)));

            double targetLm = 0.0, targetUm = 0.0;
            double targetH1 = 0.0, targetH2 = 0.0;
            if (midDb > -44.0) {
                targetLm = -std::min(6.0, std::max(0.0, (lmDb - midDb) + 4.0) * amount * 0.85);
                targetUm = -std::min(4.5, std::max(0.0, (umDb - midDb) + 5.5) * amount * 0.70);
                targetH1 = -std::min(4.5, std::max(0.0, (h1Db - midDb) + 7.5) * amount * 0.65);
                targetH2 = -std::min(4.0, std::max(0.0, (h2Db - midDb) + 9.5) * amount * 0.60);
            }
            lmCutDb += mudAlpha * (targetLm - lmCutDb);
            umCutDb += mudAlpha * (targetUm - umCutDb);
            h1CutDb += harshAlpha * (targetH1 - h1CutDb);
            h2CutDb += harshAlpha * (targetH2 - h2CutDb);

            if (midDb > -38.0 && (hiDb - midDb) < -5.0) {
                const double targetAir = std::clamp((-14.0 - (hiDb - midDb)) * 0.55, -1.5, 4.0) * amount;
                airGainDb += airAlpha * (targetAir - airGainDb);
            }

            if ((ctrlCounter++ & 31) == 0) {
                bpLm.setBandpass(sr, curMudHz, 1.9);
                bpH1.setBandpass(sr, curHarshHz, 2.5);
                for (int c = 0; c < numCh; ++c) {
                    hpf[c].setHighpass(sr, hpfHz);
                    eqLm[c].setPeak(sr, curMudHz, 2.0, lmCutDb);
                    eqUm[c].setPeak(sr, std::clamp(curMudHz * 1.65, 280.0, 520.0), 1.8, umCutDb);
                    eqH1[c].setPeak(sr, curHarshHz, 2.6, h1CutDb);
                    eqH2[c].setPeak(sr, std::clamp(curHarshHz * 1.35, 3200.0, 4800.0), 2.3, h2CutDb);
                    bpSib[c].setBandpass(sr, curSibHz, 1.35);
                    shelfAir[c].setHighShelf(sr, 6200.0, airGainDb);
                }
            }

            // Stage 5: Channel Processing + Level-Matched Bypass Measurement
            double wetMono = 0.0;
            double dryMono = 0.5 * (dryAligned[0] + dryAligned[numCh > 1 ? 1 : 0]);
            double wetOut[2] = { 0.0, 0.0 };

            for (int c = 0; c < numCh; ++c) {
                double s = x[c];

                const double gDb = linToDb(gateEnv[c].process(s));
                const double below = std::max(0.0, gateThresh - gDb);
                const double atten = std::min(14.0, below * (gateRatio - 1.0));
                s *= dbToLin(-atten);

                s = eqLm[c].process(s);
                s = eqUm[c].process(s);
                s = eqH1[c].process(s);
                s = eqH2[c].process(s);

                const double sib = bpSib[c].process(s);
                const double sibDb = linToDb(sibEnv[c].process(sib));
                const double bodyDb = linToDb(bodyEnv[c].process(bpBody[c].process(s)));
                if (sibDb > -45.0) {
                    const double dThresh = -6.0 - amount * 6.0;
                    const double over = std::max(0.0, (sibDb - bodyDb) - dThresh);
                    const double redDb = std::min(8.0, over * amount * 0.85);
                    s -= sib * (1.0 - dbToLin(-redDb));
                }

                s = peakComp[c].process(s, peakThresh, peakRatio);
                s = levelComp[c].process(s, levelThresh, levelRatio);
                s = sat[c].process(s, warmth);
                s = shelfAir[c].process(s);
                s *= makeupLin;
                s = limComp[c].process(s, ceilingDb, 20.0);
                s = std::clamp(s, -ceilingLin, ceilingLin);

                wetOut[c] = s;
                wetMono += s;
            }
            wetMono /= static_cast<double>(numCh);

            const double dEnv = dryRmsEnv.process(dryMono);
            const double wEnv = wetRmsEnv.process(wetMono);
            if (linToDb(dEnv) > -42.0 && linToDb(wEnv) > -42.0) {
                const double deltaDb = std::clamp(linToDb(wEnv) - linToDb(dEnv), -6.0, 18.0);
                matchGainLinSm.setTarget(dbToLin(deltaDb));
            }
            const double dryMatchGain = matchBypass ? matchGainLinSm.next() : 1.0;

            for (int c = 0; c < numCh; ++c) {
                const double dryCompensated = std::clamp(dryAligned[c] * dryMatchGain, -0.99, 0.99);
                const double outSample = dryCompensated * (1.0 - wetMix) + wetOut[c] * wetMix;
                if (c == 0) chL[i] = static_cast<float>(outSample);
                else if (chR) chR[i] = static_cast<float>(outSample);
            }
        }

        const float visScale = static_cast<float>(powerSm.current);
        meterLevel.store(static_cast<float>(lastEffGainDb) * visScale);
        meterMud.store(static_cast<float>(-std::min(lmCutDb, umCutDb)) * visScale);
        meterHarsh.store(static_cast<float>(-std::min(h1CutDb, h2CutDb)) * visScale);
        meterTone.store(static_cast<float>(airGainDb) * visScale);
    }

    void getStateInformation(juce::MemoryBlock& destData) override {
        auto state = apvts.copyState();
        state.setProperty("presetIdx", currentPreset.load(), nullptr);
        state.setProperty("learnLocked", learner.state.load() == 2, nullptr);
        state.setProperty("learnHpf", learner.hpfHz.load(), nullptr);
        state.setProperty("learnMud", learner.mudHz.load(), nullptr);
        state.setProperty("learnHarsh", learner.harshHz.load(), nullptr);
        state.setProperty("learnSib", learner.sibHz.load(), nullptr);
        state.setProperty("learnDyn", learner.dynBoost.load(), nullptr);
        std::unique_ptr<juce::XmlElement> xml(state.createXml());
        copyXmlToBinary(*xml, destData);
    }

    void setStateInformation(const void* data, int sizeInBytes) override {
        std::unique_ptr<juce::XmlElement> xml(getXmlFromBinary(data, sizeInBytes));
        if (xml != nullptr && xml->hasTagName(apvts.state.getType())) {
            auto tree = juce::ValueTree::fromXml(*xml);
            if (tree.hasProperty("presetIdx")) {
                int savedIdx = static_cast<int>(tree.getProperty("presetIdx"));
                currentPreset.store(std::clamp(savedIdx, 0, static_cast<int>(kFactoryPresets.size()) - 1));
            }
            if (static_cast<bool>(tree.getProperty("learnLocked", false))) {
                learner.restoreLocked(
                    static_cast<float>(tree.getProperty("learnHpf", 85.0f)),
                    static_cast<float>(tree.getProperty("learnMud", 220.0f)),
                    static_cast<float>(tree.getProperty("learnHarsh", 2800.0f)),
                    static_cast<float>(tree.getProperty("learnSib", 6800.0f)),
                    static_cast<float>(tree.getProperty("learnDyn", 0.0f)));
            }
            apvts.replaceState(tree);
        }
    }

    juce::AudioProcessorValueTreeState apvts;
    DeepFilterEngine dfEngine;
    SmartSpectrumLearner learner;
    std::atomic<float> meterLevel{ 0.0f };
    std::atomic<float> meterMud{ 0.0f };
    std::atomic<float> meterHarsh{ 0.0f };
    std::atomic<float> meterTone{ 0.0f };
    std::atomic<int> currentPreset{ 0 };

private:
    static constexpr int kMaxDryDelay = 4096;

    juce::SpinLock dspLock;
    double sr = 48000.0;
    int dryDelaySamples = 0;
    std::array<double, kMaxDryDelay> dryDelayBuf[2]{};
    int dryDelayWrite[2] = { 0, 0 };

    ParamSmoother amountSm, aiCleanSm, warmthSm, outLinSm, isVoSm, powerSm, autoMakeupSm, ceilingLinSm, matchGainLinSm;
    ParamSmoother hpfFreqSm, mudFreqSm, harshFreqSm, sibFreqSm;
    EnvFollower inEnv, midEnv, lmEnv, umEnv, h1Env, h2Env, hiEnv, dryRmsEnv, wetRmsEnv;
    Biquad bpMid, bpLm, bpUm, bpH1, bpH2, bpHi;
    Biquad hpf[2], eqLm[2], eqUm[2], eqH1[2], eqH2[2], shelfAir[2], bpSib[2], bpBody[2];
    EnvFollower gateEnv[2], sibEnv[2], bodyEnv[2];
    SimpleComp peakComp[2], levelComp[2], limComp[2];
    WarmSaturator sat[2];
    double autoGainDb = 0.0, lmCutDb = 0.0, umCutDb = 0.0, h1CutDb = 0.0, h2CutDb = 0.0, airGainDb = 0.0;
    int ctrlCounter = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VocalPrepProcessor)
};

// ============================================================================
// CUSTOM ANTARES-STYLE DARK UI (v4.1)
// ============================================================================
class AntaresLookAndFeel : public juce::LookAndFeel_V4 {
public:
    AntaresLookAndFeel() {
        setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff0d1117));
        setColour(juce::ComboBox::outlineColourId, juce::Colour(0xff273345));
        setColour(juce::ComboBox::textColourId, juce::Colour(0xffe2e8f0));
        setColour(juce::ComboBox::arrowColourId, juce::Colour(0xff00e5c8));

        setColour(juce::PopupMenu::backgroundColourId, juce::Colour(0xff11161f));
        setColour(juce::PopupMenu::textColourId, juce::Colour(0xffe2e8f0));
        setColour(juce::PopupMenu::highlightedBackgroundColourId, juce::Colour(0xff18353c));
        setColour(juce::PopupMenu::highlightedTextColourId, juce::Colour(0xff00e5c8));
    }

    void drawComboBox(juce::Graphics& g, int width, int height, bool,
                      int, int, int, int, juce::ComboBox&) override {
        auto r = juce::Rectangle<float>(0.0f, 0.0f, (float)width, (float)height).reduced(0.5f);
        g.setColour(juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(r, 6.0f);
        g.setColour(juce::Colour(0xff273345));
        g.drawRoundedRectangle(r, 6.0f, 1.0f);

        juce::Path arrow;
        const float cx = (float)width - 14.0f;
        const float cy = (float)height * 0.5f;
        arrow.addTriangle(cx - 4.0f, cy - 2.0f, cx + 4.0f, cy - 2.0f, cx, cy + 3.0f);
        g.setColour(juce::Colour(0xff00e5c8).withAlpha(0.85f));
        g.fillPath(arrow);
    }

    juce::Font getComboBoxFont(juce::ComboBox&) override {
        return juce::Font(juce::FontOptions(12.0f)).boldened();
    }

    juce::Font getPopupMenuFont() override {
        return juce::Font(juce::FontOptions(12.0f));
    }

    void drawButtonBackground(juce::Graphics& g, juce::Button& btn, const juce::Colour&,
                              bool isHighlighted, bool isDown) override {
        auto r = btn.getLocalBounds().toFloat().reduced(0.5f);
        juce::Colour fill = isDown ? juce::Colour(0xff1b2838)
                          : (isHighlighted ? juce::Colour(0xff161f2c) : juce::Colour(0xff0d1117));
        g.setColour(fill);
        g.fillRoundedRectangle(r, 6.0f);
        g.setColour(isHighlighted ? juce::Colour(0xff00e5c8).withAlpha(0.65f) : juce::Colour(0xff273345));
        g.drawRoundedRectangle(r, 6.0f, 1.0f);
    }

    void drawButtonText(juce::Graphics& g, juce::TextButton& btn,
                        bool isHighlighted, bool) override {
        g.setColour(isHighlighted ? juce::Colour(0xff00e5c8) : juce::Colour(0xffcbd5e1));
        g.setFont(juce::Font(juce::FontOptions(11.5f)).boldened());
        g.drawText(btn.getButtonText(), btn.getLocalBounds(), juce::Justification::centred);
    }

    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPos, float startAngle, float endAngle,
                          juce::Slider& slider) override {
        const bool isMain = static_cast<bool>(slider.getProperties().getWithDefault("isMain", false));
        const int theme   = static_cast<int>(slider.getProperties().getWithDefault("theme", 0));
        const auto bounds = juce::Rectangle<float>((float)x, (float)y, (float)width, (float)height).reduced(isMain ? 12.0f : 5.0f);
        const float radius = std::min(bounds.getWidth(), bounds.getHeight()) * 0.5f;
        const float cx = bounds.getCentreX();
        const float cy = bounds.getCentreY();
        const float angle = startAngle + sliderPos * (endAngle - startAngle);
        const float arcThick = isMain ? 5.5f : 3.2f;

        juce::Colour colA(0xff00e5c8), colB(0xff38bdf8);
        if (theme == 1) { colA = juce::Colour(0xffa78bfa); colB = juce::Colour(0xffc084fc); }
        else if (theme == 2) { colA = juce::Colour(0xfff59e0b); colB = juce::Colour(0xfffbbf24); }

        juce::Path bgArc;
        bgArc.addCentredArc(cx, cy, radius, radius, 0.0f, startAngle, endAngle, true);
        g.setColour(juce::Colour(0xff232b38));
        g.strokePath(bgArc, juce::PathStrokeType(arcThick, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        if (sliderPos > 0.005f) {
            juce::Path valArc;
            valArc.addCentredArc(cx, cy, radius, radius, 0.0f, startAngle, angle, true);

            g.setColour(colA.withAlpha(0.14f));
            g.strokePath(valArc, juce::PathStrokeType(arcThick + 8.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            g.setColour(colA.withAlpha(0.28f));
            g.strokePath(valArc, juce::PathStrokeType(arcThick + 3.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

            juce::ColourGradient grad(colA, cx - radius, cy + radius, colB, cx + radius, cy - radius, false);
            g.setGradientFill(grad);
            g.strokePath(valArc, juce::PathStrokeType(arcThick, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }

        const float bodyR = radius - (isMain ? 11.0f : 6.0f);
        g.setColour(juce::Colours::black.withAlpha(0.55f));
        g.fillEllipse(cx - bodyR, cy - bodyR + 3.5f, bodyR * 2.0f, bodyR * 2.0f);

        juce::ColourGradient bodyGrad(juce::Colour(0xff3d4656), cx - bodyR * 0.6f, cy - bodyR * 0.7f,
                                      juce::Colour(0xff191e27), cx + bodyR * 0.6f, cy + bodyR * 0.8f, false);
        g.setGradientFill(bodyGrad);
        g.fillEllipse(cx - bodyR, cy - bodyR, bodyR * 2.0f, bodyR * 2.0f);

        g.setColour(juce::Colour(0xff596579).withAlpha(0.45f));
        g.drawEllipse(cx - bodyR + 0.8f, cy - bodyR + 0.8f, (bodyR - 0.8f) * 2.0f, (bodyR - 0.8f) * 2.0f, 1.1f);

        juce::Path pointer;
        const float pLen = bodyR * 0.34f;
        const float pThick = isMain ? 3.2f : 2.0f;
        pointer.addRoundedRectangle(-pThick * 0.5f, -bodyR + 4.5f, pThick, pLen, pThick * 0.5f);
        pointer.applyTransform(juce::AffineTransform::rotation(angle).translated(cx, cy));
        g.setColour(juce::Colour(0xfff1f5f9));
        g.fillPath(pointer);
    }
};

class GlowMeter : public juce::Component {
public:
    GlowMeter(juce::String titleText, float minV, float maxV, bool isBipolar, juce::Colour accent)
        : title(std::move(titleText)), minVal(minV), maxVal(maxV), bipolar(isBipolar), accentCol(accent) {}

    void setValue(float v) {
        value = value + 0.28f * (std::clamp(v, minVal, maxVal) - value);
        repaint();
    }

    void paint(juce::Graphics& g) override {
        auto r = getLocalBounds().toFloat();
        auto header = r.removeFromTop(18.0f);

        g.setColour(juce::Colour(0xff94a3b8));
        g.setFont(juce::Font(juce::FontOptions(11.5f)).boldened());
        g.drawText(title, header.removeFromLeft(160.0f), juce::Justification::centredLeft);

        juce::String numTxt = (bipolar && value >= 0.05f ? "+" : "") + juce::String(value, 1) + " dB";
        auto pill = header.removeFromRight(64.0f).reduced(0.0f, 1.0f);
        g.setColour(juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(pill, 4.0f);
        g.setColour(juce::Colour(0xff263142));
        g.drawRoundedRectangle(pill, 4.0f, 1.0f);
        g.setColour(juce::Colour(0xffe2e8f0));
        g.setFont(juce::Font(juce::FontOptions(10.5f)).boldened());
        g.drawText(numTxt, pill, juce::Justification::centred);

        r.removeFromTop(3.5f);
        auto bar = r.removeFromTop(8.5f);

        g.setColour(juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(bar, 4.25f);
        g.setColour(juce::Colour(0xff232c3b));
        g.drawRoundedRectangle(bar, 4.25f, 1.0f);

        auto inner = bar.reduced(1.5f);
        float normVal = (value - minVal) / (maxVal - minVal);
        float normZero = bipolar ? (0.0f - minVal) / (maxVal - minVal) : 0.0f;
        float x0 = inner.getX() + normZero * inner.getWidth();
        float x1 = inner.getX() + normVal * inner.getWidth();

        float left = std::min(x0, x1);
        float w = std::abs(x1 - x0);
        if (w > 1.0f) {
            juce::Rectangle<float> fillR(left, inner.getY(), w, inner.getHeight());
            g.setColour(accentCol.withAlpha(0.22f));
            g.fillRoundedRectangle(fillR.expanded(1.5f, 2.0f), 4.0f);
            juce::ColourGradient grad(accentCol.darker(0.25f), fillR.getX(), fillR.getY(),
                                      accentCol.brighter(0.2f), fillR.getRight(), fillR.getY(), false);
            g.setGradientFill(grad);
            g.fillRoundedRectangle(fillR, 2.8f);
        }

        if (bipolar) {
            g.setColour(juce::Colour(0xff64748b));
            g.fillRect(x0 - 0.75f, bar.getY() - 2.0f, 1.5f, bar.getHeight() + 4.0f);
        }
    }

private:
    juce::String title;
    float minVal, maxVal, value = 0.0f;
    bool bipolar;
    juce::Colour accentCol;
};

class ModePillSwitch : public juce::Component {
public:
    explicit ModePillSwitch(juce::RangedAudioParameter* p) : param(p) {}

    void paint(juce::Graphics& g) override {
        const bool isVo = param && param->getValue() > 0.5f;
        auto r = getLocalBounds().toFloat();

        g.setColour(juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(r, 7.0f);
        g.setColour(juce::Colour(0xff283244));
        g.drawRoundedRectangle(r, 7.0f, 1.0f);

        auto left = r.reduced(3.0f);
        auto right = left.removeFromRight(left.getWidth() * 0.5f);

        auto activeRect = isVo ? right : left;
        g.setColour(juce::Colour(0xff00e5c8).withAlpha(0.16f));
        g.fillRoundedRectangle(activeRect, 5.0f);
        g.setColour(juce::Colour(0xff00e5c8).withAlpha(0.85f));
        g.drawRoundedRectangle(activeRect, 5.0f, 1.2f);

        g.setFont(juce::Font(juce::FontOptions(12.0f)).boldened());
        g.setColour(!isVo ? juce::Colour(0xfff8fafc) : juce::Colour(0xff64748b));
        g.drawText("VOCAL", left, juce::Justification::centred);
        g.setColour(isVo ? juce::Colour(0xfff8fafc) : juce::Colour(0xff64748b));
        g.drawText("VOICEOVER", right, juce::Justification::centred);
    }

    void mouseDown(const juce::MouseEvent& e) override {
        if (!param) return;
        float newVal = (e.position.x > getWidth() * 0.5f) ? 1.0f : 0.0f;
        param->beginChangeGesture();
        param->setValueNotifyingHost(newVal);
        param->endChangeGesture();
        repaint();
    }

private:
    juce::RangedAudioParameter* param;
};

class MatchPillToggle : public juce::Component {
public:
    explicit MatchPillToggle(juce::RangedAudioParameter* p) : param(p) {}

    void paint(juce::Graphics& g) override {
        const bool on = param && param->getValue() > 0.5f;
        auto r = getLocalBounds().toFloat().reduced(0.5f);
        g.setColour(on ? juce::Colour(0xff38bdf8).withAlpha(0.18f) : juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(r, 6.0f);
        g.setColour(on ? juce::Colour(0xff38bdf8).withAlpha(0.85f) : juce::Colour(0xff273345));
        g.drawRoundedRectangle(r, 6.0f, 1.0f);
        g.setColour(on ? juce::Colour(0xfff8fafc) : juce::Colour(0xff64748b));
        g.setFont(juce::Font(juce::FontOptions(11.0f)).boldened());
        g.drawText("MATCH", r, juce::Justification::centred);
    }

    void mouseDown(const juce::MouseEvent&) override {
        if (!param) return;
        float next = (param->getValue() > 0.5f) ? 0.0f : 1.0f;
        param->beginChangeGesture();
        param->setValueNotifyingHost(next);
        param->endChangeGesture();
        repaint();
    }

private:
    juce::RangedAudioParameter* param;
};

class PowerGlowButton : public juce::Component {
public:
    explicit PowerGlowButton(juce::RangedAudioParameter* p) : param(p) {}

    void paint(juce::Graphics& g) override {
        const bool on = !param || param->getValue() > 0.5f;
        auto b = getLocalBounds().toFloat().reduced(3.0f);
        float cx = b.getCentreX(), cy = b.getCentreY(), rad = std::min(b.getWidth(), b.getHeight()) * 0.5f;

        if (on) {
            g.setColour(juce::Colour(0xff00e5c8).withAlpha(0.24f));
            g.fillEllipse(cx - rad - 2.0f, cy - rad - 2.0f, (rad + 2.0f) * 2.0f, (rad + 2.0f) * 2.0f);
        }
        g.setColour(on ? juce::Colour(0xff00e5c8) : juce::Colour(0xff232b38));
        g.fillEllipse(cx - rad, cy - rad, rad * 2.0f, rad * 2.0f);

        g.setColour(on ? juce::Colour(0xff0b1117) : juce::Colour(0xff64748b));
        juce::Path arc;
        arc.addCentredArc(cx, cy + 0.5f, rad * 0.44f, rad * 0.44f, 0.0f, 0.55f, (float)(2.0 * kPi) - 0.55f, true);
        g.strokePath(arc, juce::PathStrokeType(2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.drawLine(cx, cy - rad * 0.52f, cx, cy - 0.5f, 2.0f);
    }

    void mouseDown(const juce::MouseEvent&) override {
        if (!param) return;
        float newVal = (param->getValue() > 0.5f) ? 0.0f : 1.0f;
        param->beginChangeGesture();
        param->setValueNotifyingHost(newVal);
        param->endChangeGesture();
        repaint();
    }

private:
    juce::RangedAudioParameter* param;
};

// ============================================================================
// MAIN PLUGIN EDITOR (v4.1)
// ============================================================================
class VocalPrepEditor : public juce::AudioProcessorEditor, private juce::Timer {
public:
    explicit VocalPrepEditor(VocalPrepProcessor& p)
        : AudioProcessorEditor(&p),
          proc(p),
          prevBtn("<"),
          nextBtn(">"),
          rescanBtn("RE-SCAN"),
          levelMeter("AUTO-LEVEL", -12.0f, 20.0f, true, juce::Colour(0xff38bdf8)),
          mudMeter("ANTI-MUD", 0.0f, 6.0f, false, juce::Colour(0xff00e5c8)),
          harshMeter("DE-HARSH 2-4K", 0.0f, 4.5f, false, juce::Colour(0xfff59e0b)),
          toneMeter("AUTO-TONE", -2.0f, 4.0f, true, juce::Colour(0xff2dd4bf)),
          modeSwitch(p.apvts.getParameter("mode")),
          matchToggle(p.apvts.getParameter("match")),
          powerBtn(p.apvts.getParameter("active")) {
        setSize(680, 450);

        presetBox.setLookAndFeel(&laf);
        presetBox.setJustificationType(juce::Justification::centredLeft);
        for (int i = 0; i < proc.getNumPrograms(); ++i)
            presetBox.addItem(proc.getProgramName(i), i + 1);
        presetBox.setSelectedId(proc.getCurrentProgram() + 1, juce::dontSendNotification);
        presetBox.onChange = [this] {
            int idx = presetBox.getSelectedId() - 1;
            if (idx >= 0) proc.applyPreset(idx);
        };
        addAndMakeVisible(presetBox);

        prevBtn.setLookAndFeel(&laf);
        prevBtn.onClick = [this] {
            int n = proc.getNumPrograms();
            int idx = (proc.getCurrentProgram() - 1 + n) % n;
            proc.applyPreset(idx);
            presetBox.setSelectedId(idx + 1, juce::dontSendNotification);
        };
        addAndMakeVisible(prevBtn);

        nextBtn.setLookAndFeel(&laf);
        nextBtn.onClick = [this] {
            int n = proc.getNumPrograms();
            int idx = (proc.getCurrentProgram() + 1) % n;
            proc.applyPreset(idx);
            presetBox.setSelectedId(idx + 1, juce::dontSendNotification);
        };
        addAndMakeVisible(nextBtn);

        rescanBtn.setLookAndFeel(&laf);
        rescanBtn.onClick = [this] { proc.triggerRescan(); };
        addAndMakeVisible(rescanBtn);

        auto setupKnob = [this](juce::Slider& s, bool mainK, int theme, double defaultVal) {
            s.setSliderStyle(juce::Slider::RotaryVerticalDrag);
            s.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
            s.setDoubleClickReturnValue(true, defaultVal);
            s.getProperties().set("isMain", mainK);
            s.getProperties().set("theme", theme);
            s.setLookAndFeel(&laf);
            addAndMakeVisible(s);
        };

        setupKnob(amountKnob,  true,  0, 50.0);
        setupKnob(aiCleanKnob, false, 1, 25.0);
        setupKnob(warmthKnob,  false, 2, 30.0);
        setupKnob(outputKnob,  false, 0, 0.0);

        amountAtt  = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(proc.apvts, "amount",  amountKnob);
        aiCleanAtt = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(proc.apvts, "aiClean", aiCleanKnob);
        warmthAtt  = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(proc.apvts, "warmth",  warmthKnob);
        outputAtt  = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(proc.apvts, "output",  outputKnob);

        addAndMakeVisible(levelMeter);
        addAndMakeVisible(mudMeter);
        addAndMakeVisible(harshMeter);
        addAndMakeVisible(toneMeter);
        addAndMakeVisible(modeSwitch);
        addAndMakeVisible(matchToggle);
        addAndMakeVisible(powerBtn);

        startTimerHz(30);
    }

    ~VocalPrepEditor() override {
        stopTimer();
        presetBox.setLookAndFeel(nullptr);
        prevBtn.setLookAndFeel(nullptr);
        nextBtn.setLookAndFeel(nullptr);
        rescanBtn.setLookAndFeel(nullptr);
        amountKnob.setLookAndFeel(nullptr);
        aiCleanKnob.setLookAndFeel(nullptr);
        warmthKnob.setLookAndFeel(nullptr);
        outputKnob.setLookAndFeel(nullptr);
    }

    void paint(juce::Graphics& g) override {
        auto bounds = getLocalBounds().toFloat();

        juce::ColourGradient bg(juce::Colour(0xff18202c), 0.0f, 0.0f,
                                juce::Colour(0xff0d1117), bounds.getWidth(), bounds.getHeight(), false);
        g.setGradientFill(bg);
        g.fillRect(bounds);

        // Header bar
        auto header = bounds.removeFromTop(52.0f);
        g.setColour(juce::Colour(0xff11161f));
        g.fillRect(header);
        g.setColour(juce::Colour(0xff232d3d));
        g.drawHorizontalLine((int)header.getBottom(), 0.0f, (float)getWidth());

        g.setColour(juce::Colour(0xff00e5c8));
        g.fillEllipse(18.0f, 21.0f, 9.0f, 9.0f);
        g.setColour(juce::Colour(0xfff8fafc));
        g.setFont(juce::Font(juce::FontOptions(19.0f)).boldened());
        g.drawText("VocalPrep", 34, 12, 110, 28, juce::Justification::centredLeft);

        g.setColour(juce::Colour(0xff64748b));
        g.setFont(juce::Font(juce::FontOptions(11.0f)).boldened());
        g.drawText("v4.1", 136, 15, 36, 24, juce::Justification::centredLeft);

        // Left card (Monitor + Smart Assist + Mode)
        juce::Rectangle<float> leftCard(18.0f, 66.0f, 368.0f, 366.0f);
        g.setColour(juce::Colour(0xff141a24));
        g.fillRoundedRectangle(leftCard, 12.0f);
        g.setColour(juce::Colour(0xff253042));
        g.drawRoundedRectangle(leftCard, 12.0f, 1.0f);

        g.setColour(juce::Colour(0xff64748b));
        g.setFont(juce::Font(juce::FontOptions(11.0f)).boldened());
        g.drawText("ADAPTIVE ENGINE MONITOR", 34, 78, 200, 18, juce::Justification::centredLeft);

        const int aiStat = proc.dfEngine.status.load();
        juce::String aiTxt = (aiStat == 1) ? "AI: DFN3 ONNX" : (aiStat == 2 ? "AI: NEED 48kHz" : "AI: FALLBACK");
        juce::Colour aiCol = (aiStat == 1) ? juce::Colour(0xffa78bfa) : juce::Colour(0xfff59e0b);
        drawBadge(g, { 256.0f, 76.0f, 114.0f, 20.0f }, aiTxt, aiCol);

        juce::Rectangle<float> learnBox(34.0f, 274.0f, 266.0f, 52.0f);
        g.setColour(juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(learnBox, 7.0f);
        g.setColour(juce::Colour(0xff263142));
        g.drawRoundedRectangle(learnBox, 7.0f, 1.0f);

        const int lState = proc.learner.state.load();
        const int lPct   = proc.learner.progressPct.load();

        if (lState == 2) {
            g.setColour(juce::Colour(0xff00e5c8));
            g.setFont(juce::Font(juce::FontOptions(10.5f)).boldened());
            g.drawText("SMART ASSIST  •  LOCKED", 44, 280, 240, 16, juce::Justification::centredLeft);

            juce::String summary = "HPF " + juce::String((int)std::round(proc.learner.hpfHz.load())) + "Hz"
                                 + "  •  MUD " + juce::String((int)std::round(proc.learner.mudHz.load())) + "Hz"
                                 + "  •  2-4K " + juce::String(proc.learner.harshHz.load() / 1000.0f, 1) + "k"
                                 + "  •  SIB " + juce::String(proc.learner.sibHz.load() / 1000.0f, 1) + "k";
            g.setColour(juce::Colour(0xffe2e8f0));
            g.setFont(juce::Font(juce::FontOptions(10.5f)).boldened());
            g.drawText(summary, 44, 300, 248, 18, juce::Justification::centredLeft);
        } else {
            juce::String title = (lState == 1)
                ? ("SMART ASSIST  •  SCANNING " + juce::String(lPct) + "%")
                : "SMART ASSIST  •  READY (PLAY 5s)";
            g.setColour(lState == 1 ? juce::Colour(0xff38bdf8) : juce::Colour(0xff94a3b8));
            g.setFont(juce::Font(juce::FontOptions(10.5f)).boldened());
            g.drawText(title, 44, 281, 245, 16, juce::Justification::centredLeft);

            juce::Rectangle<float> pBar(44.0f, 304.0f, 246.0f, 8.0f);
            g.setColour(juce::Colour(0xff1a2230));
            g.fillRoundedRectangle(pBar, 4.0f);
            if (lPct > 0) {
                g.setColour(juce::Colour(0xff38bdf8));
                g.fillRoundedRectangle(pBar.withWidth(pBar.getWidth() * (lPct / 100.0f)), 4.0f);
            }
        }

        g.setColour(juce::Colour(0xff64748b));
        g.setFont(juce::Font(juce::FontOptions(11.0f)).boldened());
        g.drawText("TARGET MODE", 34, 344, 140, 16, juce::Justification::centredLeft);

        // Right card (Process Knob + AI Clean / Warmth / Output)
        juce::Rectangle<float> rightCard(400.0f, 66.0f, 262.0f, 366.0f);
        g.setColour(juce::Colour(0xff161d28));
        g.fillRoundedRectangle(rightCard, 12.0f);
        g.setColour(juce::Colour(0xff253042));
        g.drawRoundedRectangle(rightCard, 12.0f, 1.0f);

        g.setColour(juce::Colour(0xffcbd5e1));
        g.setFont(juce::Font(juce::FontOptions(13.0f)).boldened());
        g.drawText("PROCESS", 418, 79, 100, 22, juce::Justification::centredLeft);

        int amtInt = (int)std::round(proc.apvts.getRawParameterValue("amount")->load());
        drawBadge(g, { 576.0f, 79.0f, 68.0f, 22.0f }, juce::String(amtInt) + "%", juce::Colour(0xff00e5c8));

        g.setColour(juce::Colour(0xff94a3b8));
        g.setFont(juce::Font(juce::FontOptions(10.5f)).boldened());
        g.drawText("AI CLEAN", 412, 304, 76, 16, juce::Justification::centred);
        g.drawText("WARMTH",   493, 304, 76, 16, juce::Justification::centred);
        g.drawText("OUTPUT",   574, 304, 76, 16, juce::Justification::centred);

        int aiInt   = (int)std::round(proc.apvts.getRawParameterValue("aiClean")->load());
        int warmInt = (int)std::round(proc.apvts.getRawParameterValue("warmth")->load());
        float outV  = proc.apvts.getRawParameterValue("output")->load();
        juce::String outTxt = (outV >= 0.05f ? "+" : "") + juce::String(outV, 1) + " dB";

        drawBadge(g, { 418.0f, 392.0f, 64.0f, 20.0f }, juce::String(aiInt) + "%",   juce::Colour(0xffa78bfa));
        drawBadge(g, { 499.0f, 392.0f, 64.0f, 20.0f }, juce::String(warmInt) + "%", juce::Colour(0xfff59e0b));
        drawBadge(g, { 576.0f, 392.0f, 72.0f, 20.0f }, outTxt,                      juce::Colour(0xff38bdf8));
    }

    void resized() override {
        prevBtn.setBounds(184, 12, 26, 28);
        presetBox.setBounds(214, 12, 304, 28);
        nextBtn.setBounds(522, 12, 26, 28);
        matchToggle.setBounds(560, 12, 60, 28);
        powerBtn.setBounds(getWidth() - 48, 10, 32, 32);

        levelMeter.setBounds(34, 106, 336, 36);
        mudMeter.setBounds(34, 148, 336, 36);
        harshMeter.setBounds(34, 190, 336, 36);
        toneMeter.setBounds(34, 232, 336, 36);
        rescanBtn.setBounds(306, 284, 64, 32);
        modeSwitch.setBounds(34, 366, 336, 40);

        amountKnob.setBounds(451, 118, 160, 160);
        aiCleanKnob.setBounds(421, 324, 58, 58);
        warmthKnob.setBounds(502, 324, 58, 58);
        outputKnob.setBounds(583, 324, 58, 58);
    }

private:
    static void drawBadge(juce::Graphics& g, juce::Rectangle<float> r, const juce::String& text, juce::Colour dotCol) {
        g.setColour(juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(r, 5.0f);
        g.setColour(juce::Colour(0xff273345));
        g.drawRoundedRectangle(r, 5.0f, 1.0f);
        g.setColour(dotCol);
        g.fillEllipse(r.getX() + 6.5f, r.getCentreY() - 2.5f, 5.0f, 5.0f);
        g.setColour(juce::Colour(0xfff8fafc));
        g.setFont(juce::Font(juce::FontOptions(10.8f)).boldened());
        g.drawText(text, r.withTrimmedLeft(13.0f), juce::Justification::centred);
    }

    void timerCallback() override {
        levelMeter.setValue(proc.meterLevel.load());
        mudMeter.setValue(proc.meterMud.load());
        harshMeter.setValue(proc.meterHarsh.load());
        toneMeter.setValue(proc.meterTone.load());

        const int activePresetId = proc.getCurrentProgram() + 1;
        if (presetBox.getSelectedId() != activePresetId)
            presetBox.setSelectedId(activePresetId, juce::dontSendNotification);

        modeSwitch.repaint();
        matchToggle.repaint();
        powerBtn.repaint();
        repaint(18, 66, 644, 366);
    }

    VocalPrepProcessor& proc;
    AntaresLookAndFeel laf;
    juce::TextButton prevBtn, nextBtn, rescanBtn;
    juce::ComboBox presetBox;
    juce::Slider amountKnob, aiCleanKnob, warmthKnob, outputKnob;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> amountAtt, aiCleanAtt, warmthAtt, outputAtt;
    GlowMeter levelMeter, mudMeter, harshMeter, toneMeter;
    ModePillSwitch modeSwitch;
    MatchPillToggle matchToggle;
    PowerGlowButton powerBtn;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VocalPrepEditor)
};

juce::AudioProcessorEditor* VocalPrepProcessor::createEditor() {
    return new VocalPrepEditor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new VocalPrepProcessor();
}
