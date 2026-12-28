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

inline juce::Font uiFont(float height, bool bold = true) {
    auto f = juce::Font(juce::FontOptions().withName("Segoe UI").withHeight(height));
    return bold ? f.boldened() : f;
}

struct PresetData {
    juce::String name;
    bool voiceover = false;
    float amount = 50.0f;
    float aiClean = 25.0f;
    float warmth = 30.0f;
    float output = 0.0f;
    bool isUser = false;
    bool deBreath = true;
};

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

    void setLowpass(double sr, double freq, double Q = 0.7071) {
        double w0 = 2.0 * kPi * std::clamp(freq, 20.0, sr * 0.45) / sr;
        double cs = std::cos(w0), sn = std::sin(w0);
        double alpha = sn / (2.0 * Q);
        double a0 = 1.0 + alpha;
        b0 = ((1.0 - cs) * 0.5) / a0;
        b1 = (1.0 - cs) / a0;
        b2 = ((1.0 - cs) * 0.5) / a0;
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

struct LinkedDeBreath {
    Biquad voice[2], air[2];
    EnvFollower voiceEnv, airEnv, reductionDb;
    ParamSmoother mix;

    void prepare(double sr, double enabled) {
        for (int c = 0; c < 2; ++c) {
            voice[c].setBandpass(sr, 280.0, 0.65);
            air[c].setBandpass(sr, 4800.0, 0.60);
            voice[c].reset();
            air[c].reset();
        }
        voiceEnv.setTimes(sr, 0.005, 0.065);
        airEnv.setTimes(sr, 0.005, 0.055);
        reductionDb.setTimes(sr, 0.012, 0.095);
        voiceEnv.reset();
        airEnv.reset();
        reductionDb.reset();
        mix.prepare(sr, 0.025, enabled);
    }

    void process(double* x, int numCh) {
        // Track both bands even in bypass so switching on uses current levels.
        double voicePeak = 0.0, airPeak = 0.0;
        for (int c = 0; c < numCh; ++c) {
            voicePeak = std::max(voicePeak, std::abs(voice[c].process(x[c])));
            airPeak = std::max(airPeak, std::abs(air[c].process(x[c])));
        }
        const double voiceDb = linToDb(voiceEnv.process(voicePeak));
        const double airDb = linToDb(airEnv.process(airPeak));
        const double excessDb = airDb - voiceDb + 4.0;
        const bool breath = airDb >= -52.0 && airDb <= -14.0 && voiceDb < -26.0 && excessDb > 0.0;
        const double cutDb = reductionDb.process(breath ? std::min(10.0, excessDb) : 0.0);
        const double gain = dbToLin(-cutDb * mix.next());
        for (int c = 0; c < numCh; ++c)
            x[c] *= gain;
    }
};

struct LinkedComp {
    EnvFollower env;
    double lastGrDb = 0.0;

    void prepare(double sr, double attSec, double relSec) { env.setTimes(sr, attSec, relSec); }
    void reset() { env.reset(); lastGrDb = 0.0; }

    double computeGainLin(double linkedPeak, double threshDb, double ratio) {
        double eDb = linToDb(env.process(linkedPeak));
        double over = std::max(0.0, eDb - threshDb);
        lastGrDb = over * (1.0 - 1.0 / std::max(1.0, ratio));
        return dbToLin(-lastGrDb);
    }
};

// 2x Oversampled Warm Saturator to eliminate high-frequency aliasing
struct WarmSaturator {
    Biquad preTilt, postTilt, aaFilter;
    double prevIn = 0.0;
    double dcX1 = 0.0, dcY1 = 0.0;

    void prepare(double sr) {
        reset();
        preTilt.setHighShelf(sr, 4500.0, -2.5);
        postTilt.setHighShelf(sr, 4500.0, 2.5);
        aaFilter.setLowpass(sr * 2.0, std::min(19500.0, sr * 0.42), 0.7071);
    }

    void reset() {
        preTilt.reset();
        postTilt.reset();
        aaFilter.reset();
        prevIn = 0.0;
        dcX1 = 0.0;
        dcY1 = 0.0;
    }

    static double shapeSample(double v, double drive, double bias) {
        return (std::tanh(v * drive + bias) - std::tanh(bias)) / drive;
    }

    double process(double x, double warmthAmount) {
        if (warmthAmount <= 0.001) {
            prevIn = x;
            return x;
        }
        double s = preTilt.process(x);
        double drive = 1.0 + warmthAmount * 2.6;
        double bias  = 0.065 * warmthAmount;

        // 2x oversampling: midpoint interpolation -> nonlinearity -> anti-alias LPF -> decimate
        double mid = 0.5 * (prevIn + s);
        prevIn = s;

        double y0 = aaFilter.process(shapeSample(mid, drive, bias));
        double y1 = aaFilter.process(shapeSample(s, drive, bias));
        double sat = 0.5 * (y0 + y1);

        double clean = sat - dcX1 + 0.996 * dcY1;
        dcX1 = sat;
        dcY1 = clean;

        double wet = postTilt.process(clean);
        double mix = std::clamp(warmthAmount * 0.85, 0.0, 0.85);
        return x * (1.0 - mix) + wet * mix;
    }
};

inline double softClipCeiling(double s, double ceilingLin) {
    const double kneeStart = ceilingLin * 0.85;
    const double absS = std::abs(s);
    if (absS <= kneeStart) return s;
    const double sign = (s >= 0.0) ? 1.0 : -1.0;
    const double headroom = std::max(1e-5, ceilingLin - kneeStart);
    const double excess = (absS - kneeStart) / headroom;
    const double shaped = kneeStart + headroom * std::tanh(excess);
    return std::clamp(sign * shaped, -0.995, 0.995);
}

// ============================================================================
// DEEPFILTERNET 3 ONNX RUNTIME ENGINE
// ============================================================================
class DeepFilterEngine {
public:
    using FnCreate       = void* (*)(const char*, float, const char*);
    using FnGetFrameLen  = size_t (*)(void*);
    using FnProcessFrame = float (*)(void*, float*, float*);
    using FnSetAttenLim  = void (*)(void*, float);
    using FnFree         = void (*)(void*);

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

        auto& api = getApi();

        if (ready && targetCh == numCh && std::abs(sampleRate - preparedSr) < 1.0) {
            std::vector<float> zeroIn(static_cast<size_t>(frameLen), 0.0f);
            std::vector<float> zeroOut(static_cast<size_t>(frameLen), 0.0f);
            for (int c = 0; c < numCh; ++c) {
                if (states[c] && api.processFrame) {
                    for (int f = 0; f < 4; ++f)
                        api.processFrame(states[c], zeroIn.data(), zeroOut.data());
                }
            }
            for (int c = 0; c < 2; ++c) {
                std::fill(inFifo[c].begin(), inFifo[c].end(), 0.0f);
                std::fill(outFifo[c].begin(), outFifo[c].end(), 0.0f);
                fifoPos[c] = 0;
                lastLim[c] = -1.0f;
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

        if (!api.ensureLoaded(dllFile)) {
            status.store(0);
            return false;
        }

        const juce::String modelPath = modelFile.getFullPathName();
        for (int c = 0; c < numCh; ++c) {
            states[c] = api.create(modelPath.toRawUTF8(), 18.0f, nullptr);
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
            lastLim[c] = -1.0f;
        }

        preparedSr = sampleRate;
        ready = true;
        status.store(1);
        return true;
    }

    bool isReady() const { return ready; }
    int getLatencySamples() const { return ready ? (frameLen * 3) : 0; }

    float processSample(int ch, float sample, float attenLimDb) {
        if (!ready || ch < 0 || ch >= numCh || !states[ch]) return sample;
        auto& api = getApi();
        int idx = fifoPos[ch];
        inFifo[ch][static_cast<size_t>(idx)] = sample;
        float out = outFifo[ch][static_cast<size_t>(idx)];
        ++idx;

        if (idx >= frameLen) {
            const float safeLim = std::clamp(attenLimDb, 1.0f, 65.0f);
            if (api.setAttenLim && (lastLim[ch] < 0.0f || std::abs(safeLim - lastLim[ch]) > 0.25f)) {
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
    float lastLim[2] = { -1.0f, -1.0f };
};

// ============================================================================
// ZERO-CLICK SMART ASSIST FFT LEARNER
// ============================================================================
class SmartSpectrumLearner {
public:
    static constexpr int kN = 2048;
    static constexpr int kTargetFrames = 115;

    std::atomic<int> state{ 0 };
    std::atomic<int> progressPct{ 0 };

    std::atomic<float> hpfHz{ 82.0f };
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
        hpfHz.store(std::clamp(hpf, 72.0f, 100.0f));
        mudHz.store(std::clamp(mud, 140.0f, 380.0f));
        harshHz.store(std::clamp(harsh, 2000.0f, 4200.0f));
        sibHz.store(std::clamp(sib, 5000.0f, 8500.0f));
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
        if (linToDb(rms) < -36.0) return;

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

    double findFundamentalFreq() const {
        const double binHz = sr / kN;
        int bLo = std::clamp(static_cast<int>(std::floor(85.0 / binHz)), 1, kN / 2 - 1);
        int bHi = std::clamp(static_cast<int>(std::ceil(280.0 / binHz)), bLo + 2, kN / 2 - 1);

        double maxEnergy = 0.0;
        for (int b = bLo; b <= bHi; ++b) {
            double sm = 0.25 * accSpec[static_cast<size_t>(b - 1)]
                      + 0.50 * accSpec[static_cast<size_t>(b)]
                      + 0.25 * accSpec[static_cast<size_t>(b + 1)];
            maxEnergy = std::max(maxEnergy, sm);
        }
        if (maxEnergy <= 1e-12) return 125.0;

        const double thresh = maxEnergy * 0.25;
        for (int b = bLo + 1; b < bHi; ++b) {
            double prev = accSpec[static_cast<size_t>(b - 1)];
            double cur  = accSpec[static_cast<size_t>(b)];
            double next = accSpec[static_cast<size_t>(b + 1)];
            double sm   = 0.25 * prev + 0.50 * cur + 0.25 * next;
            if (sm >= thresh && cur >= prev && cur >= next)
                return b * binHz;
        }
        return findPeakFreq(85.0, 260.0, 125.0);
    }

    void finalizeTargets() {
        const double f0    = findFundamentalFreq();
        const double hpf   = std::clamp(f0 * 0.65, 72.0, 98.0);
        const double mud   = findPeakFreq(140.0, 380.0, 220.0);
        const double harsh = findPeakFreq(2000.0, 4200.0, 2800.0);
        const double sib   = findPeakFreq(5000.0, 8500.0, 6800.0);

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
// AUDIO PROCESSOR (VocalPrep v4.5 Final: Full 5 DSP Upgrades + User Presets)
// ============================================================================
class VocalPrepProcessor : public juce::AudioProcessor {
public:
    VocalPrepProcessor()
        : AudioProcessor(BusesProperties()
                             .withInput("Input", juce::AudioChannelSet::stereo(), true)
                             .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
          apvts(*this, nullptr, "PARAMS", createParams()) {
        loadAllPresets();
    }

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
            juce::ParameterID{ "mode", 1 }, "Voiceover Profile", false));
        p.push_back(std::make_unique<juce::AudioParameterBool>(
            juce::ParameterID{ "active", 1 }, "Power", true));
        p.push_back(std::make_unique<juce::AudioParameterBool>(
            juce::ParameterID{ "match", 1 }, "Level Match Bypass", true));
        p.push_back(std::make_unique<juce::AudioParameterBool>(
            juce::ParameterID{ "deBreath", 1 }, "De-Breath", true));
        return { p.begin(), p.end() };
    }

    const juce::String getName() const override { return "VocalPrep"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return static_cast<int>(presets.size()); }
    int getCurrentProgram() override { return currentPreset.load(); }
    void setCurrentProgram(int index) override { applyPreset(index, false); }

    const juce::String getProgramName(int index) override {
        if (index >= 0 && index < static_cast<int>(presets.size()))
            return presets[static_cast<size_t>(index)].name;
        return {};
    }

    void changeProgramName(int, const juce::String&) override {}
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;

    void triggerRescan() { learner.resetScan(); }

    static juce::File getUserPresetDir() {
        auto dir = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                       .getChildFile("VocalPrep")
                       .getChildFile("UserPresets");
        if (!dir.exists()) dir.createDirectory();
        return dir;
    }

    void loadAllPresets() {
        presets.clear();
        presets.push_back({ "Vocal - Clean Pre-Mix",       false, 50.0f, 25.0f, 30.0f, 0.0f, false });
        presets.push_back({ "Vocal - Ballad / Moc",        false, 40.0f, 20.0f, 25.0f, 0.0f, false });
        presets.push_back({ "Vocal - Pop / Hien Dai",      false, 65.0f, 30.0f, 40.0f, 0.0f, false });
        presets.push_back({ "Vocal - Mic Mong / Toi",      false, 55.0f, 25.0f, 60.0f, 0.5f, false });
        presets.push_back({ "Voiceover - Podcast / Video", true,  60.0f, 55.0f, 25.0f, 1.5f, false });
        presets.push_back({ "Voiceover - Tin Tuc / Ro Loi",true,  65.0f, 65.0f, 10.0f, 2.0f, false });

        auto dir = getUserPresetDir();
        auto files = dir.findChildFiles(juce::File::findFiles, false, "*.xml");
        files.sort();
        for (const auto& f : files) {
            if (auto xml = juce::XmlDocument::parse(f)) {
                if (xml->hasTagName("VocalPrepUserPreset")) {
                    PresetData pd;
                    pd.name      = "User: " + xml->getStringAttribute("name", f.getFileNameWithoutExtension());
                    pd.voiceover = xml->getBoolAttribute("voiceover", false);
                    pd.amount    = static_cast<float>(xml->getDoubleAttribute("amount", 50.0));
                    pd.aiClean   = static_cast<float>(xml->getDoubleAttribute("aiClean", 25.0));
                    pd.warmth    = static_cast<float>(xml->getDoubleAttribute("warmth", 30.0));
                    pd.output    = static_cast<float>(xml->getDoubleAttribute("output", 0.0));
                    pd.deBreath  = xml->getBoolAttribute("deBreath", true);
                    pd.isUser    = true;
                    presets.push_back(pd);
                }
            }
        }
    }

    int saveUserPreset(const juce::String& rawName) {
        juce::String cleanName = rawName.trim().retainCharacters("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _-");
        if (cleanName.isEmpty()) return -1;

        juce::XmlElement xml("VocalPrepUserPreset");
        xml.setAttribute("name", cleanName);
        xml.setAttribute("voiceover", apvts.getRawParameterValue("mode")->load() > 0.5f);
        xml.setAttribute("deBreath", apvts.getRawParameterValue("deBreath")->load() > 0.5f);
        xml.setAttribute("amount", static_cast<double>(apvts.getRawParameterValue("amount")->load()));
        xml.setAttribute("aiClean", static_cast<double>(apvts.getRawParameterValue("aiClean")->load()));
        xml.setAttribute("warmth", static_cast<double>(apvts.getRawParameterValue("warmth")->load()));
        xml.setAttribute("output", static_cast<double>(apvts.getRawParameterValue("output")->load()));

        auto outFile = getUserPresetDir().getChildFile(cleanName + ".xml");
        xml.writeTo(outFile);

        loadAllPresets();
        juce::String displayName = "User: " + cleanName;
        for (int i = 0; i < static_cast<int>(presets.size()); ++i) {
            if (presets[static_cast<size_t>(i)].name == displayName) {
                currentPreset.store(i);
                updateHostDisplay(ChangeDetails().withProgramChanged(true));
                return i;
            }
        }
        return currentPreset.load();
    }

    void applyPreset(int index, bool notifyHost = true) {
        if (presets.empty()) return;
        const int clamped = std::clamp(index, 0, static_cast<int>(presets.size()) - 1);
        currentPreset.store(clamped);
        const auto& preset = presets[static_cast<size_t>(clamped)];

        auto setParam = [this](const char* id, float plainVal) {
            if (auto* param = apvts.getParameter(id)) {
                param->beginChangeGesture();
                param->setValueNotifyingHost(param->convertTo0to1(plainVal));
                param->endChangeGesture();
            }
        };

        setParam("mode",    preset.voiceover ? 1.0f : 0.0f);
        setParam("deBreath", preset.deBreath ? 1.0f : 0.0f);
        setParam("amount",  preset.amount);
        setParam("aiClean", preset.aiClean);
        setParam("warmth",  preset.warmth);
        setParam("output",  preset.output);

        if (notifyHost)
            updateHostDisplay(ChangeDetails().withProgramChanged(true));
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
                rawDelayBuf[c].fill(0.0);
                lvlDelayBuf[c].fill(0.0);
                delayWrite[c] = 0;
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

            inEnv.setTimes(sr, 0.04, 0.25);
            speechPeakEnv.setTimes(sr, 0.005, 3.5);
            midEnv.setTimes(sr, 0.025, 0.14);
            lmEnv.setTimes(sr, 0.025, 0.14);
            umEnv.setTimes(sr, 0.025, 0.14);
            h1Env.setTimes(sr, 0.008, 0.080);
            h2Env.setTimes(sr, 0.008, 0.080);
            hiEnv.setTimes(sr, 0.04, 0.25);
            dryRmsEnv.setTimes(sr, 0.08, 0.40);
            wetRmsEnv.setTimes(sr, 0.08, 0.40);

            // Stereo-linked sidechain detectors
            gateEnv.setTimes(sr, 0.004, 0.14);
            plosiveEnv.setTimes(sr, 0.002, 0.025);
            plosiveBodyEnv.setTimes(sr, 0.015, 0.080);
            sibEnv.setTimes(sr, 0.002, 0.040);
            bodyEnv.setTimes(sr, 0.004, 0.060);
            tailFastEnv.setTimes(sr, 0.004, 0.045);
            tailSlowEnv.setTimes(sr, 0.025, 0.220);

            deBreath.prepare(sr, apvts.getRawParameterValue("deBreath")->load());
            peakComp.prepare(sr, 0.003, 0.045);
            levelComp.prepare(sr, 0.018, 0.140);
            limComp.prepare(sr, 0.0005, 0.080);

            bpMid.setBandpass(sr, 900.0, 0.65);
            bpLm.setBandpass(sr, learner.mudHz.load(), 1.8);
            bpUm.setBandpass(sr, 340.0, 1.7);
            bpH1.setBandpass(sr, learner.harshHz.load(), 2.4);
            bpH2.setBandpass(sr, 3700.0, 2.2);
            bpHi.setBandpass(sr, 7000.0, 1.0);

            for (int c = 0; c < 2; ++c) {
                hpf1[c].reset();
                hpf2[c].reset();
                lpPlosive[c].setLowpass(sr, 125.0, 0.7071);
                lpPlosive[c].reset();
                eqLm[c].reset();
                eqUm[c].reset();
                eqH1[c].reset();
                eqH2[c].reset();
                shelfAir[c].reset();
                bpSib[c].setBandpass(sr, learner.sibHz.load(), 1.35);
                bpBody[c].setBandpass(sr, 1100.0, 0.55);
                bpSib[c].reset();
                bpBody[c].reset();
                sat[c].prepare(sr);
            }

            inEnv.reset(); speechPeakEnv.reset();
            midEnv.reset(); lmEnv.reset(); umEnv.reset();
            h1Env.reset(); h2Env.reset(); hiEnv.reset();
            dryRmsEnv.reset(); wetRmsEnv.reset();
            gateEnv.reset(); plosiveEnv.reset(); plosiveBodyEnv.reset();
            sibEnv.reset(); bodyEnv.reset();
            tailFastEnv.reset(); tailSlowEnv.reset();
            peakComp.reset(); levelComp.reset(); limComp.reset();
            bpMid.reset(); bpLm.reset(); bpUm.reset(); bpH1.reset(); bpH2.reset(); bpHi.reset();

            autoGainDb = 0.0; lmCutDb = 0.0; umCutDb = 0.0; h1CutDb = 0.0; h2CutDb = 0.0; airGainDb = 0.0;
            clipHoldSamples = 0;
            lowInHoldSamples = 0;
            ctrlCounter = 0;
        }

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

        deBreath.mix.setTarget(apvts.getRawParameterValue("deBreath")->load());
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

        const double lvlAlpha   = 1.0 - std::exp(-1.0 / (0.45 * sr));
        const double mudAlpha   = 1.0 - std::exp(-1.0 / (0.12 * sr));
        const double harshAlpha = 1.0 - std::exp(-1.0 / (0.045 * sr));
        const double airAlpha   = 1.0 - std::exp(-1.0 / (0.80 * sr));
        const bool dfActive     = dfEngine.isReady();

        float* chL = buffer.getWritePointer(0);
        float* chR = (numCh > 1) ? buffer.getWritePointer(1) : nullptr;

        double lastEffGainDb = 0.0;
        double blockPeakGrDb = 0.0;
        double blockInPeak   = 0.0;
        double blockOutPeak  = 0.0;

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

            const bool aiOn          = dfActive && (aiAmt > 0.05);
            const double hpfHz       = std::clamp(curHpfBase + isVo * 5.0, 72.0, 102.0);
            const double gateThresh  = -50.0 + amount * 8.0;
            const double gateRatio   = 1.0 + amount * (aiOn ? 0.65 : (1.2 + isVo * 0.6));
            const double maxGateCut  = aiOn ? 4.5 : 14.0;
            const double peakRatio   = 1.0 + amount * (3.3 + dynRatioBoost);
            const double peakThresh  = -13.0 - amount * 7.0;
            const double levelRatio  = 1.0 + amount * (1.8 + isVo * 0.8 + dynRatioBoost * 0.7);
            const double levelThresh = -18.0 - amount * 8.0;
            const double lvlScale    = std::min(1.0, amount * 2.5);

            const double rawIn[2] = { chL[i], chR ? chR[i] : chL[i] };

            const double rawPk = std::max(std::abs(rawIn[0]), std::abs(rawIn[1]));
            blockInPeak = std::max(blockInPeak, rawPk);
            if (rawPk >= 0.985) clipHoldSamples = static_cast<int>(sr * 1.6);
            else if (clipHoldSamples > 0) --clipHoldSamples;

            // Stage 1: Speech-Relative Pre-AI Auto-Leveler
            const double inDb = linToDb(inEnv.process(rawPk));
            const double speechPeakDb = linToDb(speechPeakEnv.process(rawPk));
            const double voiceGateDb = std::clamp(speechPeakDb - 13.0, -42.0, -24.0);

            if (inDb > voiceGateDb) {
                const double desired = std::clamp(-18.0 - inDb, -12.0, 20.0);
                autoGainDb += lvlAlpha * (desired - autoGainDb);
                if (autoGainDb > 10.0)
                    lowInHoldSamples = static_cast<int>(sr * 2.0);
                else if (autoGainDb < 9.0 && lowInHoldSamples > 0)
                    lowInHoldSamples = std::max(0, lowInHoldSamples - 8);
            } else if (lowInHoldSamples > 0) {
                --lowInHoldSamples;
            }

            const double effGainDb = autoGainDb * lvlScale;
            lastEffGainDb = effGainDb;
            const double gLin = dbToLin(effGainDb);

            const double leveledIn[2] = {
                std::clamp(rawIn[0] * gLin, -0.98, 0.98),
                std::clamp(rawIn[1] * gLin, -0.98, 0.98)
            };

            double dryAligned[2] = { rawIn[0], rawIn[1] };
            double lvlAligned[2] = { leveledIn[0], leveledIn[1] };
            if (dryDelaySamples > 0) {
                for (int c = 0; c < numCh; ++c) {
                    int w = delayWrite[c];
                    rawDelayBuf[c][static_cast<size_t>(w)] = rawIn[c];
                    lvlDelayBuf[c][static_cast<size_t>(w)] = leveledIn[c];
                    int rIdx = (w - dryDelaySamples + kMaxDryDelay) & (kMaxDryDelay - 1);
                    dryAligned[c] = rawDelayBuf[c][static_cast<size_t>(rIdx)];
                    lvlAligned[c] = lvlDelayBuf[c][static_cast<size_t>(rIdx)];
                    delayWrite[c] = (w + 1) & (kMaxDryDelay - 1);
                }
                if (numCh == 1) {
                    dryAligned[1] = dryAligned[0];
                    lvlAligned[1] = lvlAligned[0];
                }
            }

            // Stage 2: DeepFilterNet3 ONNX AI Denoise
            const double maxAtten = 42.0 + isVo * 23.0;
            const float attenLimDb = static_cast<float>(
                std::clamp(std::pow(std::max(aiAmt, 0.001), 0.75) * maxAtten, 1.0, 65.0));
            const double aiBlend = std::clamp(aiAmt / 0.05, 0.0, 1.0);

            double cleanIn[2] = { lvlAligned[0], lvlAligned[1] };
            if (dfActive) {
                for (int c = 0; c < numCh; ++c) {
                    const double dfOut = static_cast<double>(
                        dfEngine.processSample(c, static_cast<float>(leveledIn[c]), attenLimDb));
                    cleanIn[c] = lvlAligned[c] * (1.0 - aiBlend) + dfOut * aiBlend;
                }
                if (numCh == 1) cleanIn[1] = cleanIn[0];
            }

            // Stage 3: Zero-Click Smart Learn FFT
            const double monoClean = 0.5 * (cleanIn[0] + cleanIn[1]);
            learner.pushSample(monoClean);

            // Stage 4: 24 dB/oct Cascaded HPF
            double x[2] = {
                hpf2[0].process(hpf1[0].process(cleanIn[0])),
                hpf2[1].process(hpf1[1].process(cleanIn[1]))
            };
            const double m = 0.5 * (x[0] + x[1]);

            // Adaptive Spectral Analysis (Auto-Tone capped when AI Clean > 40%)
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

            const double maxAirBoost = (aiOn && aiAmt > 0.40) ? 1.5 : 4.0;
            if (midDb > -38.0 && (hiDb - midDb) < -5.0) {
                const double targetAir = std::clamp((-14.0 - (hiDb - midDb)) * 0.55, -1.5, maxAirBoost) * amount;
                airGainDb += airAlpha * (targetAir - airGainDb);
            } else if (airGainDb > maxAirBoost) {
                airGainDb += airAlpha * (maxAirBoost - airGainDb);
            }

            if ((ctrlCounter++ & 31) == 0) {
                bpLm.setBandpass(sr, curMudHz, 1.9);
                bpH1.setBandpass(sr, curHarshHz, 2.5);
                for (int c = 0; c < numCh; ++c) {
                    hpf1[c].setHighpass(sr, hpfHz, 0.7071);
                    hpf2[c].setHighpass(sr, hpfHz, 0.7071);
                    eqLm[c].setPeak(sr, curMudHz, 2.0, lmCutDb);
                    eqUm[c].setPeak(sr, std::clamp(curMudHz * 1.65, 280.0, 520.0), 1.8, umCutDb);
                    eqH1[c].setPeak(sr, curHarshHz, 2.6, h1CutDb);
                    eqH2[c].setPeak(sr, std::clamp(curHarshHz * 1.35, 3200.0, 4800.0), 2.3, h2CutDb);
                    bpSib[c].setBandpass(sr, curSibHz, 1.35);
                    shelfAir[c].setHighShelf(sr, 6200.0, airGainDb);
                }
            }

            // Stage 5: Stereo-Linked Adaptive Gate + Light Room-Tail Tamer + De-Plosive
            const double linkedInPk = (numCh > 1) ? std::max(std::abs(x[0]), std::abs(x[1])) : std::abs(x[0]);
            const double gDb = linToDb(gateEnv.process(linkedInPk));
            const double below = std::max(0.0, gateThresh - gDb);
            const double gateAttenDb = std::min(maxGateCut, below * (gateRatio - 1.0));

            const double tFastDb = linToDb(tailFastEnv.process(linkedInPk));
            const double tSlowDb = linToDb(tailSlowEnv.process(linkedInPk));
            double tailCutDb = 0.0;
            if (tSlowDb > -48.0 && tFastDb < (tSlowDb - 4.5) && tFastDb < -20.0) {
                tailCutDb = std::min(3.5 * amount, ((tSlowDb - 4.5) - tFastDb) * 0.35 * amount);
            }
            const double preDynGain = dbToLin(-(gateAttenDb + tailCutDb));

            double lowBand[2] = { 0.0, 0.0 };
            for (int c = 0; c < numCh; ++c) {
                x[c] *= preDynGain;
                lowBand[c] = lpPlosive[c].process(x[c]);
            }
            const double linkedLowPk  = (numCh > 1) ? std::max(std::abs(lowBand[0]), std::abs(lowBand[1])) : std::abs(lowBand[0]);
            const double linkedBodyPk = (numCh > 1) ? std::max(std::abs(x[0]), std::abs(x[1])) : std::abs(x[0]);
            const double plosDb = linToDb(plosiveEnv.process(linkedLowPk));
            const double pBodyDb = linToDb(plosiveBodyEnv.process(linkedBodyPk));
            double plosSubFactor = 0.0;
            if (plosDb > -30.0 && (plosDb - pBodyDb) > -4.0) {
                const double pRedDb = std::min(8.0, ((plosDb - pBodyDb) + 4.0) * amount * 0.9);
                plosSubFactor = 1.0 - dbToLin(-pRedDb);
            }

            // Dynamic EQ + Stereo-Linked De-Esser
            double sibBand[2] = { 0.0, 0.0 };
            double bodyBand[2] = { 0.0, 0.0 };
            for (int c = 0; c < numCh; ++c) {
                double s = x[c] - lowBand[c] * plosSubFactor;
                s = eqLm[c].process(s);
                s = eqUm[c].process(s);
                s = eqH1[c].process(s);
                s = eqH2[c].process(s);
                x[c] = s;
                sibBand[c]  = bpSib[c].process(s);
                bodyBand[c] = bpBody[c].process(s);
            }

            const double linkedSibPk  = (numCh > 1) ? std::max(std::abs(sibBand[0]), std::abs(sibBand[1])) : std::abs(sibBand[0]);
            const double linkedSBody  = (numCh > 1) ? std::max(std::abs(bodyBand[0]), std::abs(bodyBand[1])) : std::abs(bodyBand[0]);
            const double sibDb  = linToDb(sibEnv.process(linkedSibPk));
            const double sBodyDb = linToDb(bodyEnv.process(linkedSBody));
            double sibSubFactor = 0.0;
            if (sibDb > -45.0) {
                const double dThresh = -6.0 - amount * 6.0;
                const double over = std::max(0.0, (sibDb - sBodyDb) - dThresh);
                const double redDb = std::min(8.0, over * amount * 0.85);
                sibSubFactor = 1.0 - dbToLin(-redDb);
            }
            for (int c = 0; c < numCh; ++c)
                x[c] -= sibBand[c] * sibSubFactor;

            deBreath.process(x, numCh);

            // Stereo-Linked 2-Stage Compression
            const double prePeakPk = (numCh > 1) ? std::max(std::abs(x[0]), std::abs(x[1])) : std::abs(x[0]);
            const double peakG = peakComp.computeGainLin(prePeakPk, peakThresh, peakRatio);
            for (int c = 0; c < numCh; ++c) x[c] *= peakG;

            const double preLvlPk = (numCh > 1) ? std::max(std::abs(x[0]), std::abs(x[1])) : std::abs(x[0]);
            const double lvlG = levelComp.computeGainLin(preLvlPk, levelThresh, levelRatio);
            blockPeakGrDb = std::max(blockPeakGrDb, peakComp.lastGrDb + levelComp.lastGrDb);

            // 2x Oversampled Warmth + Auto-Tone + Makeup + Linked Limiter + Soft-Clipper
            for (int c = 0; c < numCh; ++c) {
                double s = x[c] * lvlG;
                s = sat[c].process(s, warmth);
                s = shelfAir[c].process(s);
                s *= makeupLin;
                x[c] = s;
            }

            const double preLimPk = (numCh > 1) ? std::max(std::abs(x[0]), std::abs(x[1])) : std::abs(x[0]);
            const double limG = limComp.computeGainLin(preLimPk, ceilingDb, 20.0);

            double wetMono = 0.0;
            double dryMono = 0.5 * (dryAligned[0] + dryAligned[numCh > 1 ? 1 : 0]);
            double wetOut[2] = { 0.0, 0.0 };

            for (int c = 0; c < numCh; ++c) {
                wetOut[c] = softClipCeiling(x[c] * limG, ceilingLin);
                wetMono += wetOut[c];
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
                blockOutPeak = std::max(blockOutPeak, std::abs(outSample));
                if (c == 0) chL[i] = static_cast<float>(outSample);
                else if (chR) chR[i] = static_cast<float>(outSample);
            }
        }

        const float visScale = static_cast<float>(powerSm.current);
        meterLevel.store(static_cast<float>(lastEffGainDb) * visScale);
        meterCompGr.store(static_cast<float>(std::clamp(blockPeakGrDb, 0.0, 12.0)) * visScale);
        meterMud.store(static_cast<float>(-std::min(lmCutDb, umCutDb)) * visScale);
        meterHarsh.store(static_cast<float>(-std::min(h1CutDb, h2CutDb)) * visScale);
        meterTone.store(static_cast<float>(airGainDb) * visScale);
        meterInDb.store(static_cast<float>(std::clamp(linToDb(blockInPeak), -60.0, 0.0)));
        meterOutDb.store(static_cast<float>(std::clamp(linToDb(blockOutPeak), -60.0, 0.0)));

        inputWarn.store(clipHoldSamples > 0 ? 2 : (lowInHoldSamples > 0 ? 1 : 0));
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
                currentPreset.store(std::clamp(savedIdx, 0, std::max(0, static_cast<int>(presets.size()) - 1)));
            }
            if (static_cast<bool>(tree.getProperty("learnLocked", false))) {
                learner.restoreLocked(
                    static_cast<float>(tree.getProperty("learnHpf", 82.0f)),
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
    std::vector<PresetData> presets;
    std::atomic<float> meterLevel{ 0.0f };
    std::atomic<float> meterCompGr{ 0.0f };
    std::atomic<float> meterMud{ 0.0f };
    std::atomic<float> meterHarsh{ 0.0f };
    std::atomic<float> meterTone{ 0.0f };
    std::atomic<float> meterInDb{ -60.0f };
    std::atomic<float> meterOutDb{ -60.0f };
    std::atomic<int> inputWarn{ 0 };
    std::atomic<int> currentPreset{ 0 };

private:
    static constexpr int kMaxDryDelay = 4096;

    juce::SpinLock dspLock;
    double sr = 48000.0;
    int dryDelaySamples = 0;
    std::array<double, kMaxDryDelay> rawDelayBuf[2]{};
    std::array<double, kMaxDryDelay> lvlDelayBuf[2]{};
    int delayWrite[2] = { 0, 0 };

    ParamSmoother amountSm, aiCleanSm, warmthSm, outLinSm, isVoSm, powerSm, autoMakeupSm, ceilingLinSm, matchGainLinSm;
    ParamSmoother hpfFreqSm, mudFreqSm, harshFreqSm, sibFreqSm;
    EnvFollower inEnv, speechPeakEnv, midEnv, lmEnv, umEnv, h1Env, h2Env, hiEnv, dryRmsEnv, wetRmsEnv;
    EnvFollower gateEnv, plosiveEnv, plosiveBodyEnv, sibEnv, bodyEnv, tailFastEnv, tailSlowEnv;
    LinkedDeBreath deBreath;
    LinkedComp peakComp, levelComp, limComp;
    Biquad bpMid, bpLm, bpUm, bpH1, bpH2, bpHi;
    Biquad hpf1[2], hpf2[2], lpPlosive[2], eqLm[2], eqUm[2], eqH1[2], eqH2[2], shelfAir[2], bpSib[2], bpBody[2];
    WarmSaturator sat[2];
    double autoGainDb = 0.0, lmCutDb = 0.0, umCutDb = 0.0, h1CutDb = 0.0, h2CutDb = 0.0, airGainDb = 0.0;
    int clipHoldSamples = 0;
    int lowInHoldSamples = 0;
    int ctrlCounter = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VocalPrepProcessor)
};

// ============================================================================
// CUSTOM ANTARES-STYLE DARK UI (v4.5: Slim IN/OUT Meters + User Preset Save)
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

        setColour(juce::TextEditor::backgroundColourId, juce::Colour(0xff0d1117));
        setColour(juce::TextEditor::textColourId, juce::Colour(0xfff8fafc));
        setColour(juce::TextEditor::outlineColourId, juce::Colour(0xff00e5c8));
        setColour(juce::TextEditor::focusedOutlineColourId, juce::Colour(0xff00e5c8));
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

    juce::Font getComboBoxFont(juce::ComboBox&) override { return uiFont(12.2f, true); }
    juce::Font getPopupMenuFont() override { return uiFont(12.2f, false); }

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
        g.setFont(uiFont(11.2f, true));
        g.drawText(btn.getButtonText(), btn.getLocalBounds(), juce::Justification::centred);
    }

    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPos, float startAngle, float endAngle,
                          juce::Slider& slider) override {
        const bool isMain    = static_cast<bool>(slider.getProperties().getWithDefault("isMain", false));
        const bool isBipolar = static_cast<bool>(slider.getProperties().getWithDefault("isBipolar", false));
        const int theme      = static_cast<int>(slider.getProperties().getWithDefault("theme", 0));

        const auto bounds = juce::Rectangle<float>((float)x, (float)y, (float)width, (float)height).reduced(isMain ? 12.0f : 5.0f);
        const float radius = std::min(bounds.getWidth(), bounds.getHeight()) * 0.5f;
        const float cx = bounds.getCentreX();
        const float cy = bounds.getCentreY();
        const float angle = startAngle + sliderPos * (endAngle - startAngle);
        const float arcThick = isMain ? 5.5f : 3.2f;

        juce::Colour colA(0xff00e5c8), colB(0xff38bdf8);
        if (theme == 1)      { colA = juce::Colour(0xffa78bfa); colB = juce::Colour(0xffc084fc); }
        else if (theme == 2) { colA = juce::Colour(0xfff59e0b); colB = juce::Colour(0xfffbbf24); }
        else if (theme == 3) { colA = juce::Colour(0xff38bdf8); colB = juce::Colour(0xff00e5c8); }

        juce::Path bgArc;
        bgArc.addCentredArc(cx, cy, radius, radius, 0.0f, startAngle, endAngle, true);
        g.setColour(juce::Colour(0xff232b38));
        g.strokePath(bgArc, juce::PathStrokeType(arcThick, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        bool drawArc = false;
        float a0 = startAngle, a1 = angle;
        if (isBipolar) {
            const float midAngle = 0.5f * (startAngle + endAngle);
            if (std::abs(sliderPos - 0.5f) > 0.004f) {
                a0 = std::min(midAngle, angle);
                a1 = std::max(midAngle, angle);
                drawArc = true;
            }
            g.setColour(juce::Colour(0xff64748b));
            g.fillEllipse(cx - 1.5f, cy - radius - 1.5f, 3.0f, 3.0f);
        } else if (sliderPos > 0.005f) {
            drawArc = true;
        }

        if (drawArc) {
            juce::Path valArc;
            valArc.addCentredArc(cx, cy, radius, radius, 0.0f, a0, a1, true);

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

class SlimLevelMeter : public juce::Component {
public:
    explicit SlimLevelMeter(juce::String lbl) : label(std::move(lbl)) {}

    void setDb(float db) {
        const float clamped = std::clamp(db, -60.0f, 0.0f);
        const float coeff = (clamped > levelDb) ? 0.65f : 0.16f;
        levelDb = levelDb + coeff * (clamped - levelDb);
        repaint();
    }

    void paint(juce::Graphics& g) override {
        auto r = getLocalBounds().toFloat();
        auto lblArea = r.removeFromBottom(16.0f);
        r.removeFromBottom(3.0f);

        auto bar = r.withSizeKeepingCentre(8.0f, r.getHeight());
        g.setColour(juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(bar, 4.0f);
        g.setColour(juce::Colour(0xff232c3b));
        g.drawRoundedRectangle(bar, 4.0f, 1.0f);

        auto inner = bar.reduced(1.5f);
        float norm = std::clamp((levelDb + 60.0f) / 60.0f, 0.0f, 1.0f);
        float h = norm * inner.getHeight();
        if (h > 1.0f) {
            juce::Rectangle<float> fillR(inner.getX(), inner.getBottom() - h, inner.getWidth(), h);
            juce::ColourGradient grad(juce::Colour(0xff00e5c8), inner.getX(), inner.getBottom(),
                                      juce::Colour(0xfff43f5e), inner.getX(), inner.getY(), false);
            grad.addColour(0.75, juce::Colour(0xfff59e0b));
            g.setGradientFill(grad);
            g.fillRoundedRectangle(fillR, 2.5f);
        }

        g.setColour(juce::Colour(0xff64748b));
        g.setFont(uiFont(9.5f, true));
        g.drawText(label, lblArea, juce::Justification::centred);
    }

private:
    juce::String label;
    float levelDb = -60.0f;
};

class GlowMeter : public juce::Component {
public:
    enum class Mode { Unipolar, Bipolar, GainReduction };

    GlowMeter(juce::String titleText, float minV, float maxV, Mode m, juce::Colour accent)
        : title(std::move(titleText)), minVal(minV), maxVal(maxV), mode(m), accentCol(accent) {}

    void setValue(float v) {
        const float clamped = std::clamp(v, minVal, maxVal);
        const float coeff = (mode == Mode::GainReduction && clamped > value) ? 0.55f : 0.25f;
        value = value + coeff * (clamped - value);
        repaint();
    }

    void paint(juce::Graphics& g) override {
        auto r = getLocalBounds().toFloat();
        auto header = r.removeFromTop(21.0f);

        g.setColour(juce::Colour(0xff94a3b8));
        g.setFont(uiFont(12.0f, true));
        g.drawText(title, header.removeFromLeft(165.0f), juce::Justification::centredLeft);

        juce::String numTxt;
        if (mode == Mode::Bipolar)
            numTxt = (value >= 0.05f ? "+" : "") + juce::String(value, 1) + " dB";
        else if (mode == Mode::GainReduction)
            numTxt = (value >= 0.05f ? "-" : "") + juce::String(value, 1) + " dB";
        else
            numTxt = juce::String(value, 1) + " dB";

        auto pill = header.removeFromRight(70.0f).reduced(0.0f, 0.5f);
        g.setColour(juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(pill, 4.0f);
        g.setColour(juce::Colour(0xff263142));
        g.drawRoundedRectangle(pill, 4.0f, 1.0f);
        g.setColour(juce::Colour(0xffe2e8f0));
        g.setFont(uiFont(11.5f, true));
        g.drawText(numTxt, pill, juce::Justification::centred);

        r.removeFromTop(4.0f);
        auto bar = r.removeFromTop(9.0f);

        g.setColour(juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(bar, 4.5f);
        g.setColour(juce::Colour(0xff232c3b));
        g.drawRoundedRectangle(bar, 4.5f, 1.0f);

        auto inner = bar.reduced(1.5f);
        float normVal = (value - minVal) / (maxVal - minVal);
        float left = inner.getX();
        float w = 0.0f;

        if (mode == Mode::GainReduction) {
            w = normVal * inner.getWidth();
            left = inner.getRight() - w;
        } else if (mode == Mode::Bipolar) {
            float normZero = (0.0f - minVal) / (maxVal - minVal);
            float x0 = inner.getX() + normZero * inner.getWidth();
            float x1 = inner.getX() + normVal * inner.getWidth();
            left = std::min(x0, x1);
            w = std::abs(x1 - x0);
        } else {
            w = normVal * inner.getWidth();
        }

        if (w > 1.0f) {
            juce::Rectangle<float> fillR(left, inner.getY(), w, inner.getHeight());
            g.setColour(accentCol.withAlpha(0.22f));
            g.fillRoundedRectangle(fillR.expanded(1.5f, 2.0f), 4.0f);
            juce::ColourGradient grad(accentCol.darker(0.25f), fillR.getX(), fillR.getY(),
                                      accentCol.brighter(0.2f), fillR.getRight(), fillR.getY(), false);
            g.setGradientFill(grad);
            g.fillRoundedRectangle(fillR, 3.0f);
        }

        if (mode == Mode::Bipolar) {
            float normZero = (0.0f - minVal) / (maxVal - minVal);
            float x0 = inner.getX() + normZero * inner.getWidth();
            g.setColour(juce::Colour(0xff64748b));
            g.fillRect(x0 - 0.75f, bar.getY() - 2.0f, 1.5f, bar.getHeight() + 4.0f);
        }
    }

private:
    juce::String title;
    float minVal, maxVal, value = 0.0f;
    Mode mode;
    juce::Colour accentCol;
};

class PillToggle : public juce::Component {
public:
    explicit PillToggle(juce::RangedAudioParameter* p, juce::String text, juce::Colour colour)
        : param(p), label(text), accent(colour) {}

    void paint(juce::Graphics& g) override {
        const bool on = param && param->getValue() > 0.5f;
        auto r = getLocalBounds().toFloat().reduced(0.5f);
        g.setColour(on ? accent.withAlpha(0.18f) : juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(r, 6.0f);
        g.setColour(on ? accent.withAlpha(0.85f) : juce::Colour(0xff273345));
        g.drawRoundedRectangle(r, 6.0f, 1.0f);
        g.setColour(on ? accent : juce::Colour(0xff64748b));
        g.setFont(uiFont(11.5f, true));
        g.drawText(label, r, juce::Justification::centred);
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
    const juce::String label;
    const juce::Colour accent;
};

class BreathPillToggle final : public PillToggle {
public:
    explicit BreathPillToggle(juce::RangedAudioParameter* p)
        : PillToggle(p, "BREATH", juce::Colour(0xff00e5c8)) {}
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
// MAIN PLUGIN EDITOR (v4.5)
// ============================================================================
class VocalPrepEditor : public juce::AudioProcessorEditor, private juce::Timer {
public:
    explicit VocalPrepEditor(VocalPrepProcessor& p)
        : AudioProcessorEditor(&p),
          proc(p),
          prevBtn("<"),
          nextBtn(">"),
          saveBtn("SAVE"),
          rescanBtn("RE-SCAN"),
          inMeter("IN"),
          outMeter("OUT"),
          levelMeter("AUTO-LEVEL",   -12.0f, 20.0f, GlowMeter::Mode::Bipolar,       juce::Colour(0xff38bdf8)),
          compGrMeter("COMP GR",       0.0f, 12.0f, GlowMeter::Mode::GainReduction, juce::Colour(0xfff43f5e)),
          mudMeter("ANTI-MUD",         0.0f,  6.0f, GlowMeter::Mode::Unipolar,      juce::Colour(0xff00e5c8)),
          harshMeter("DE-HARSH 2-4K",  0.0f,  4.5f, GlowMeter::Mode::Unipolar,      juce::Colour(0xfff59e0b)),
          toneMeter("AUTO-TONE",      -2.0f,  4.0f, GlowMeter::Mode::Bipolar,       juce::Colour(0xff2dd4bf)),
          breathToggle(p.apvts.getParameter("deBreath")),
          matchToggle(p.apvts.getParameter("match"), "MATCH", juce::Colour(0xff38bdf8)),
          powerBtn(p.apvts.getParameter("active")) {
        setSize(724, 430);

        presetBox.setLookAndFeel(&laf);
        presetBox.setJustificationType(juce::Justification::centredLeft);
        refreshPresetBox();
        presetBox.onChange = [this] {
            int idx = presetBox.getSelectedId() - 1;
            if (idx >= 0) proc.applyPreset(idx, true);
        };
        addAndMakeVisible(presetBox);

        nameEditor.setLookAndFeel(&laf);
        nameEditor.setFont(uiFont(12.2f, true));
        nameEditor.setTextToShowWhenEmpty("Ten preset (Enter de luu)...", juce::Colour(0xff64748b));
        nameEditor.onReturnKey = [this] { commitSavePreset(); };
        nameEditor.onEscapeKey = [this] { cancelSavePreset(); };
        nameEditor.onFocusLost = [this] { cancelSavePreset(); };
        addChildComponent(nameEditor);

        prevBtn.setLookAndFeel(&laf);
        prevBtn.onClick = [this] {
            int n = proc.getNumPrograms();
            if (n <= 0) return;
            int idx = (proc.getCurrentProgram() - 1 + n) % n;
            proc.applyPreset(idx, true);
            presetBox.setSelectedId(idx + 1, juce::dontSendNotification);
        };
        addAndMakeVisible(prevBtn);

        nextBtn.setLookAndFeel(&laf);
        nextBtn.onClick = [this] {
            int n = proc.getNumPrograms();
            if (n <= 0) return;
            int idx = (proc.getCurrentProgram() + 1) % n;
            proc.applyPreset(idx, true);
            presetBox.setSelectedId(idx + 1, juce::dontSendNotification);
        };
        addAndMakeVisible(nextBtn);

        saveBtn.setLookAndFeel(&laf);
        saveBtn.onClick = [this] {
            if (nameEditor.isVisible()) {
                commitSavePreset();
            } else {
                presetBox.setVisible(false);
                nameEditor.clear();
                nameEditor.setVisible(true);
                nameEditor.grabKeyboardFocus();
            }
        };
        addAndMakeVisible(saveBtn);

        rescanBtn.setLookAndFeel(&laf);
        rescanBtn.onClick = [this] { proc.triggerRescan(); };
        addAndMakeVisible(rescanBtn);

        auto setupKnob = [this](juce::Slider& s, bool mainK, bool bipolarK, int theme, double defaultVal) {
            s.setSliderStyle(juce::Slider::RotaryVerticalDrag);
            s.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
            s.setDoubleClickReturnValue(true, defaultVal);
            s.setScrollWheelEnabled(true);
            s.getProperties().set("isMain", mainK);
            s.getProperties().set("isBipolar", bipolarK);
            s.getProperties().set("theme", theme);
            s.setLookAndFeel(&laf);
            addAndMakeVisible(s);
        };

        setupKnob(amountKnob,  true,  false, 0, 50.0);
        setupKnob(aiCleanKnob, false, false, 1, 25.0);
        setupKnob(warmthKnob,  false, false, 2, 30.0);
        setupKnob(outputKnob,  false, true,  3, 0.0);

        amountAtt  = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(proc.apvts, "amount",  amountKnob);
        aiCleanAtt = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(proc.apvts, "aiClean", aiCleanKnob);
        warmthAtt  = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(proc.apvts, "warmth",  warmthKnob);
        outputAtt  = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(proc.apvts, "output",  outputKnob);

        addAndMakeVisible(inMeter);
        addAndMakeVisible(outMeter);
        addAndMakeVisible(levelMeter);
        addAndMakeVisible(compGrMeter);
        addAndMakeVisible(mudMeter);
        addAndMakeVisible(harshMeter);
        addAndMakeVisible(toneMeter);
        addAndMakeVisible(breathToggle);
        addAndMakeVisible(matchToggle);
        addAndMakeVisible(powerBtn);

        startTimerHz(30);
    }

    ~VocalPrepEditor() override {
        stopTimer();
        presetBox.setLookAndFeel(nullptr);
        nameEditor.setLookAndFeel(nullptr);
        prevBtn.setLookAndFeel(nullptr);
        nextBtn.setLookAndFeel(nullptr);
        saveBtn.setLookAndFeel(nullptr);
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

        auto header = bounds.removeFromTop(52.0f);
        g.setColour(juce::Colour(0xff11161f));
        g.fillRect(header);
        g.setColour(juce::Colour(0xff232d3d));
        g.drawHorizontalLine((int)header.getBottom(), 0.0f, (float)getWidth());

        g.setColour(juce::Colour(0xff00e5c8));
        g.fillEllipse(18.0f, 21.0f, 9.0f, 9.0f);
        g.setColour(juce::Colour(0xfff8fafc));
        g.setFont(uiFont(19.5f, true));
        g.drawText("VocalPrep", 34, 12, 108, 28, juce::Justification::centredLeft);

        g.setColour(juce::Colour(0xff64748b));
        g.setFont(uiFont(11.5f, true));
        g.drawText("v4.5", 136, 15, 36, 24, juce::Justification::centredLeft);

        // Left card
        juce::Rectangle<float> leftCard(40.0f, 66.0f, 376.0f, 346.0f);
        g.setColour(juce::Colour(0xff141a24));
        g.fillRoundedRectangle(leftCard, 12.0f);
        g.setColour(juce::Colour(0xff253042));
        g.drawRoundedRectangle(leftCard, 12.0f, 1.0f);

        g.setColour(juce::Colour(0xff64748b));
        g.setFont(uiFont(11.5f, true));
        g.drawText("ENGINE MONITOR", 56, 76, 125, 22, juce::Justification::centredLeft);

        const int warn = proc.inputWarn.load();
        if (warn == 2) {
            drawStatusPill(g, { 186.0f, 76.0f, 92.0f, 22.0f }, "INPUT CLIP", juce::Colour(0xfff43f5e), true);
        } else if (warn == 1) {
            drawStatusPill(g, { 186.0f, 76.0f, 92.0f, 22.0f }, "LOW INPUT", juce::Colour(0xfff59e0b), true);
        } else {
            drawStatusPill(g, { 186.0f, 76.0f, 92.0f, 22.0f }, "IN: OK", juce::Colour(0xff22c55e), false);
        }

        const int aiStat = proc.dfEngine.status.load();
        juce::String aiTxt = (aiStat == 1) ? "AI: DFN3 ONNX" : (aiStat == 2 ? "AI: NEED 48k" : "AI: FALLBACK");
        juce::Colour aiCol = (aiStat == 1) ? juce::Colour(0xffa78bfa) : juce::Colour(0xfff59e0b);
        drawStatusPill(g, { 284.0f, 76.0f, 116.0f, 22.0f }, aiTxt, aiCol, false);

        juce::Rectangle<float> learnBox(56.0f, 330.0f, 276.0f, 64.0f);
        g.setColour(juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(learnBox, 8.0f);
        g.setColour(juce::Colour(0xff263142));
        g.drawRoundedRectangle(learnBox, 8.0f, 1.0f);

        const int lState = proc.learner.state.load();
        const int lPct   = proc.learner.progressPct.load();

        if (lState == 2) {
            g.setColour(juce::Colour(0xff00e5c8));
            g.setFont(uiFont(11.5f, true));
            g.drawText("SMART ASSIST  |  LOCKED", 66, 338, 256, 18, juce::Justification::centredLeft);

            juce::String summary = "HPF " + juce::String((int)std::round(proc.learner.hpfHz.load()))
                                 + " | MUD " + juce::String((int)std::round(proc.learner.mudHz.load()))
                                 + " | 2-4K " + juce::String(proc.learner.harshHz.load() / 1000.0f, 1) + "k"
                                 + " | SIB " + juce::String(proc.learner.sibHz.load() / 1000.0f, 1) + "k";
            g.setColour(juce::Colour(0xffe2e8f0));
            g.setFont(uiFont(11.5f, true));
            g.drawFittedText(summary, 66, 362, 256, 20, juce::Justification::centredLeft, 1);
        } else {
            juce::String title = (lState == 1)
                ? ("SMART ASSIST  |  SCANNING " + juce::String(lPct) + "%")
                : "SMART ASSIST  |  READY (PLAY 5s)";
            g.setColour(lState == 1 ? juce::Colour(0xff38bdf8) : juce::Colour(0xff94a3b8));
            g.setFont(uiFont(11.5f, true));
            g.drawText(title, 66, 339, 256, 18, juce::Justification::centredLeft);

            juce::Rectangle<float> pBar(66.0f, 368.0f, 256.0f, 9.0f);
            g.setColour(juce::Colour(0xff1a2230));
            g.fillRoundedRectangle(pBar, 4.5f);
            if (lPct > 0) {
                g.setColour(juce::Colour(0xff38bdf8));
                g.fillRoundedRectangle(pBar.withWidth(pBar.getWidth() * (lPct / 100.0f)), 4.5f);
            }
        }

        // Right card
        juce::Rectangle<float> rightCard(430.0f, 66.0f, 254.0f, 346.0f);
        g.setColour(juce::Colour(0xff161d28));
        g.fillRoundedRectangle(rightCard, 12.0f);
        g.setColour(juce::Colour(0xff253042));
        g.drawRoundedRectangle(rightCard, 12.0f, 1.0f);

        g.setColour(juce::Colour(0xffcbd5e1));
        g.setFont(uiFont(13.5f, true));
        g.drawText("PROCESS", 446, 76, 100, 22, juce::Justification::centredLeft);

        int amtInt = (int)std::round(proc.apvts.getRawParameterValue("amount")->load());
        drawStatusPill(g, { 598.0f, 76.0f, 70.0f, 22.0f }, juce::String(amtInt) + "%", juce::Colour(0xff00e5c8), false);

        g.setColour(juce::Colour(0xff94a3b8));
        g.setFont(uiFont(11.0f, true));
        g.drawText("AI CLEAN", 440, 286, 78, 16, juce::Justification::centred);
        g.drawText("WARMTH",   518, 286, 78, 16, juce::Justification::centred);
        g.drawText("OUTPUT",   596, 286, 78, 16, juce::Justification::centred);

        int aiInt   = (int)std::round(proc.apvts.getRawParameterValue("aiClean")->load());
        int warmInt = (int)std::round(proc.apvts.getRawParameterValue("warmth")->load());
        float outV  = proc.apvts.getRawParameterValue("output")->load();
        juce::String outTxt = (outV >= 0.05f ? "+" : "") + juce::String(outV, 1) + " dB";

        drawStatusPill(g, { 445.0f, 370.0f, 68.0f, 22.0f }, juce::String(aiInt) + "%",   juce::Colour(0xffa78bfa), false);
        drawStatusPill(g, { 523.0f, 370.0f, 68.0f, 22.0f }, juce::String(warmInt) + "%", juce::Colour(0xfff59e0b), false);
        drawStatusPill(g, { 599.0f, 370.0f, 72.0f, 22.0f }, outTxt,                      juce::Colour(0xff38bdf8), false);
    }

    void resized() override {
        prevBtn.setBounds(182, 12, 26, 28);
        presetBox.setBounds(216, 12, 224, 28);
        nameEditor.setBounds(216, 12, 224, 28);
        nextBtn.setBounds(448, 12, 26, 28);
        saveBtn.setBounds(482, 12, 48, 28);
        breathToggle.setBounds(538, 12, 62, 28);
        matchToggle.setBounds(608, 12, 60, 28);
        powerBtn.setBounds(getWidth() - 48, 10, 32, 32);

        inMeter.setBounds(10, 66, 24, 346);
        outMeter.setBounds(getWidth() - 34, 66, 24, 346);

        levelMeter.setBounds(56, 108, 344, 38);
        compGrMeter.setBounds(56, 150, 344, 38);
        mudMeter.setBounds(56, 192, 344, 38);
        harshMeter.setBounds(56, 234, 344, 38);
        toneMeter.setBounds(56, 276, 344, 38);
        rescanBtn.setBounds(338, 344, 62, 36);

        amountKnob.setBounds(477, 112, 160, 160);
        aiCleanKnob.setBounds(450, 304, 58, 58);
        warmthKnob.setBounds(528, 304, 58, 58);
        outputKnob.setBounds(606, 304, 58, 58);
    }

private:
    void refreshPresetBox() {
        presetBox.clear(juce::dontSendNotification);
        for (int i = 0; i < proc.getNumPrograms(); ++i)
            presetBox.addItem(proc.getProgramName(i), i + 1);
        presetBox.setSelectedId(proc.getCurrentProgram() + 1, juce::dontSendNotification);
    }

    void commitSavePreset() {
        auto text = nameEditor.getText();
        nameEditor.setVisible(false);
        presetBox.setVisible(true);
        if (text.trim().isNotEmpty()) {
            proc.saveUserPreset(text);
            refreshPresetBox();
        }
    }

    void cancelSavePreset() {
        nameEditor.setVisible(false);
        presetBox.setVisible(true);
    }

    static void drawStatusPill(juce::Graphics& g, juce::Rectangle<float> r, const juce::String& text,
                               juce::Colour dotCol, bool highlightBorder) {
        g.setColour(highlightBorder ? dotCol.withAlpha(0.14f) : juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(r, 5.0f);
        g.setColour(highlightBorder ? dotCol.withAlpha(0.85f) : juce::Colour(0xff273345));
        g.drawRoundedRectangle(r, 5.0f, 1.0f);
        g.setColour(dotCol);
        g.fillEllipse(r.getX() + 7.0f, r.getCentreY() - 2.5f, 5.0f, 5.0f);
        g.setColour(juce::Colour(0xfff8fafc));
        g.setFont(uiFont(11.2f, true));
        g.drawText(text, r.withTrimmedLeft(14.0f), juce::Justification::centred);
    }

    void timerCallback() override {
        inMeter.setDb(proc.meterInDb.load());
        outMeter.setDb(proc.meterOutDb.load());
        levelMeter.setValue(proc.meterLevel.load());
        compGrMeter.setValue(proc.meterCompGr.load());
        mudMeter.setValue(proc.meterMud.load());
        harshMeter.setValue(proc.meterHarsh.load());
        toneMeter.setValue(proc.meterTone.load());

        const int activePresetId = proc.getCurrentProgram() + 1;
        if (!nameEditor.isVisible() && presetBox.getSelectedId() != activePresetId)
            presetBox.setSelectedId(activePresetId, juce::dontSendNotification);

        breathToggle.repaint();
        matchToggle.repaint();
        powerBtn.repaint();
        repaint(40, 66, 644, 346);
    }

    VocalPrepProcessor& proc;
    AntaresLookAndFeel laf;
    juce::TextButton prevBtn, nextBtn, saveBtn, rescanBtn;
    juce::ComboBox presetBox;
    juce::TextEditor nameEditor;
    SlimLevelMeter inMeter, outMeter;
    juce::Slider amountKnob, aiCleanKnob, warmthKnob, outputKnob;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> amountAtt, aiCleanAtt, warmthAtt, outputAtt;
    GlowMeter levelMeter, compGrMeter, mudMeter, harshMeter, toneMeter;
    BreathPillToggle breathToggle;
    PillToggle matchToggle;
    PowerGlowButton powerBtn;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VocalPrepEditor)
};

juce::AudioProcessorEditor* VocalPrepProcessor::createEditor() {
    return new VocalPrepEditor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new VocalPrepProcessor();
}
