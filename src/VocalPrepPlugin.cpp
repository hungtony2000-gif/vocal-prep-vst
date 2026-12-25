#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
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
    float warmth;
    float output;
};

constexpr std::array<FactoryPreset, 6> kFactoryPresets {{
    { "Vocal - Clean Pre-Mix",       false, 50.0f, 30.0f, 0.0f },
    { "Vocal - Ballad / Moc",        false, 40.0f, 25.0f, 0.0f },
    { "Vocal - Pop / Hien Dai",      false, 65.0f, 40.0f, 0.0f },
    { "Vocal - Mic Mong / Toi",      false, 55.0f, 60.0f, 0.5f },
    { "Voiceover - Podcast / Video", true,  60.0f, 25.0f, 1.5f },
    { "Voiceover - Tin Tuc / Ro Loi",true,  65.0f, 10.0f, 2.0f }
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
} // namespace

// ============================================================================
// AUDIO PROCESSOR (VocalPrep v3.4: Smoothed Params + Click-Free Bypass)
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
            juce::ParameterID{ "warmth", 1 }, "Warmth",
            juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 30.0f));
        p.push_back(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID{ "output", 1 }, "Output",
            juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f));
        p.push_back(std::make_unique<juce::AudioParameterBool>(
            juce::ParameterID{ "mode", 1 }, "Voiceover Mode", false));
        p.push_back(std::make_unique<juce::AudioParameterBool>(
            juce::ParameterID{ "active", 1 }, "Power", true));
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

        setParam("mode",   preset.voiceover ? 1.0f : 0.0f);
        setParam("amount", preset.amount);
        setParam("warmth", preset.warmth);
        setParam("output", preset.output);
    }

    bool isBusesLayoutSupported(const BusesLayout& layouts) const override {
        const auto in = layouts.getMainInputChannelSet();
        const auto out = layouts.getMainOutputChannelSet();
        if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo())
            return false;
        return in == out;
    }

    void prepareToPlay(double sampleRate, int) override {
        sr = std::max(sampleRate, 8000.0);

        const double initAmt = std::clamp((double)apvts.getRawParameterValue("amount")->load() / 100.0, 0.0, 1.0);
        const double initWrm = std::clamp((double)apvts.getRawParameterValue("warmth")->load() / 100.0, 0.0, 1.0);
        const double initOut = (double)apvts.getRawParameterValue("output")->load();
        const double initVo  = (apvts.getRawParameterValue("mode")->load() > 0.5f) ? 1.0 : 0.0;
        const double initPow = (apvts.getRawParameterValue("active")->load() > 0.5f) ? 1.0 : 0.0;

        amountSm.prepare(sr, 0.025, initAmt);
        warmthSm.prepare(sr, 0.025, initWrm);
        outLinSm.prepare(sr, 0.025, dbToLin(initOut));
        isVoSm.prepare(sr, 0.035, initVo);
        powerSm.prepare(sr, 0.020, initPow);
        autoMakeupSm.prepare(sr, 0.025, dbToLin(initAmt * (3.0 + initVo * 2.5)));
        ceilingLinSm.prepare(sr, 0.035, dbToLin(-3.0 + initVo * 2.0));

        inEnv.setTimes(sr, 0.04, 0.30);
        midEnv.setTimes(sr, 0.025, 0.14);
        lmEnv.setTimes(sr, 0.025, 0.14);
        umEnv.setTimes(sr, 0.025, 0.14);
        h1Env.setTimes(sr, 0.008, 0.080);
        h2Env.setTimes(sr, 0.008, 0.080);
        hiEnv.setTimes(sr, 0.04, 0.25);

        bpMid.setBandpass(sr, 900.0, 0.65);
        bpLm.setBandpass(sr, 185.0, 1.6);
        bpUm.setBandpass(sr, 330.0, 1.7);
        bpH1.setBandpass(sr, 2400.0, 2.0);
        bpH2.setBandpass(sr, 3600.0, 2.0);
        bpHi.setBandpass(sr, 7000.0, 1.0);

        for (int c = 0; c < 2; ++c) {
            hpf[c].reset();
            eqLm[c].reset();
            eqUm[c].reset();
            eqH1[c].reset();
            eqH2[c].reset();
            shelfAir[c].reset();
            bpSib[c].setBandpass(sr, 7000.0, 1.1);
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
        bpMid.reset(); bpLm.reset(); bpUm.reset(); bpH1.reset(); bpH2.reset(); bpHi.reset();
        autoGainDb = 0.0; lmCutDb = 0.0; umCutDb = 0.0; h1CutDb = 0.0; h2CutDb = 0.0; airGainDb = 0.0;
        ctrlCounter = 0;
    }

    void releaseResources() override {}

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
        juce::ScopedNoDenormals noDenormals;
        const int numCh = std::min(buffer.getNumChannels(), 2);
        const int numSamples = buffer.getNumSamples();
        if (numCh == 0 || numSamples == 0) return;

        const bool targetActive = apvts.getRawParameterValue("active")->load() > 0.5f;
        const double targetAmt  = std::clamp((double)apvts.getRawParameterValue("amount")->load() / 100.0, 0.0, 1.0);
        const double targetWrm  = std::clamp((double)apvts.getRawParameterValue("warmth")->load() / 100.0, 0.0, 1.0);
        const double targetOut  = (double)apvts.getRawParameterValue("output")->load();
        const double targetVo   = (apvts.getRawParameterValue("mode")->load() > 0.5f) ? 1.0 : 0.0;

        powerSm.setTarget(targetActive ? 1.0 : 0.0);
        amountSm.setTarget(targetAmt);
        warmthSm.setTarget(targetWrm);
        outLinSm.setTarget(dbToLin(targetOut));
        isVoSm.setTarget(targetVo);
        autoMakeupSm.setTarget(dbToLin(targetAmt * (3.0 + targetVo * 2.5)));
        ceilingLinSm.setTarget(dbToLin(-3.0 + targetVo * 2.0));

        // True bypass once crossfade completes
        if (!targetActive && powerSm.current < 1e-4) {
            powerSm.current = 0.0;
            meterLevel.store(0.0f);
            meterMud.store(0.0f);
            meterHarsh.store(0.0f);
            meterTone.store(0.0f);
            return;
        }

        const double lvlAlpha   = 1.0 - std::exp(-1.0 / (0.55 * sr));
        const double mudAlpha   = 1.0 - std::exp(-1.0 / (0.12 * sr));
        const double harshAlpha = 1.0 - std::exp(-1.0 / (0.045 * sr));
        const double airAlpha   = 1.0 - std::exp(-1.0 / (0.80 * sr));

        float* chL = buffer.getWritePointer(0);
        float* chR = (numCh > 1) ? buffer.getWritePointer(1) : nullptr;

        double lastEffGainDb = 0.0;

        for (int i = 0; i < numSamples; ++i) {
            const double amount     = amountSm.next();
            const double warmth     = warmthSm.next();
            const double outLin     = outLinSm.next();
            const double isVo       = isVoSm.next();
            const double wetMix     = powerSm.next();
            const double makeupLin  = autoMakeupSm.next() * outLin;
            const double ceilingDb  = -3.0 + isVo * 2.0;
            const double ceilingLin = ceilingLinSm.next();

            const double hpfHz       = 75.0 + amount * (20.0 + isVo * 15.0);
            const double gateThresh  = -52.0 + amount * 10.0;
            const double gateRatio   = 1.0 + amount * (1.4 + isVo * 0.8);
            const double peakRatio   = 1.0 + amount * 3.5;
            const double peakThresh  = -13.0 - amount * 7.0;
            const double levelRatio  = 1.0 + amount * (1.8 + isVo * 0.8);
            const double levelThresh = -18.0 - amount * 8.0;
            const double lvlScale    = std::min(1.0, amount * 2.5);

            const double l = chL[i];
            const double r = chR ? chR[i] : l;
            const double dry[2] = { l, r };

            const double inPk = std::max(std::abs(l), std::abs(r));
            const double inDb = linToDb(inEnv.process(inPk));
            if (inDb > -45.0) {
                const double desired = std::clamp(-18.0 - inDb, -12.0, 20.0);
                autoGainDb += lvlAlpha * (desired - autoGainDb);
            }
            const double effGainDb = autoGainDb * lvlScale;
            lastEffGainDb = effGainDb;
            const double gLin = dbToLin(effGainDb);

            const double x[2] = { hpf[0].process(l * gLin), hpf[1].process(r * gLin) };
            const double m = 0.5 * (x[0] + x[1]);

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
                targetUm = -std::min(5.0, std::max(0.0, (umDb - midDb) + 5.0) * amount * 0.75);
                targetH1 = -std::min(4.5, std::max(0.0, (h1Db - midDb) + 7.5) * amount * 0.65);
                targetH2 = -std::min(4.5, std::max(0.0, (h2Db - midDb) + 9.5) * amount * 0.65);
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
                for (int c = 0; c < numCh; ++c) {
                    hpf[c].setHighpass(sr, hpfHz);
                    eqLm[c].setPeak(sr, 185.0, 1.6, lmCutDb);
                    eqUm[c].setPeak(sr, 330.0, 1.8, umCutDb);
                    eqH1[c].setPeak(sr, 2400.0, 2.2, h1CutDb);
                    eqH2[c].setPeak(sr, 3600.0, 2.2, h2CutDb);
                    shelfAir[c].setHighShelf(sr, 6000.0, airGainDb);
                }
            }

            for (int c = 0; c < numCh; ++c) {
                double s = x[c];

                const double gDb = linToDb(gateEnv[c].process(s));
                const double below = std::max(0.0, gateThresh - gDb);
                const double atten = std::min(16.0, below * (gateRatio - 1.0));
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

                const double outSample = dry[c] * (1.0 - wetMix) + s * wetMix;
                if (c == 0) chL[i] = (float)outSample;
                else if (chR) chR[i] = (float)outSample;
            }
        }

        const float visScale = (float)powerSm.current;
        meterLevel.store((float)lastEffGainDb * visScale);
        meterMud.store((float)(-std::min(lmCutDb, umCutDb)) * visScale);
        meterHarsh.store((float)(-std::min(h1CutDb, h2CutDb)) * visScale);
        meterTone.store((float)airGainDb * visScale);
    }

    void getStateInformation(juce::MemoryBlock& destData) override {
        auto state = apvts.copyState();
        state.setProperty("presetIdx", currentPreset.load(), nullptr);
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
            apvts.replaceState(tree);
        }
    }

    juce::AudioProcessorValueTreeState apvts;
    std::atomic<float> meterLevel{ 0.0f };
    std::atomic<float> meterMud{ 0.0f };
    std::atomic<float> meterHarsh{ 0.0f };
    std::atomic<float> meterTone{ 0.0f };
    std::atomic<int> currentPreset{ 0 };

private:
    double sr = 48000.0;
    ParamSmoother amountSm, warmthSm, outLinSm, isVoSm, powerSm, autoMakeupSm, ceilingLinSm;
    EnvFollower inEnv, midEnv, lmEnv, umEnv, h1Env, h2Env, hiEnv;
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
// CUSTOM ANTARES-STYLE DARK UI COMPONENTS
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

        setColour(juce::TextButton::buttonColourId, juce::Colour(0xff0d1117));
        setColour(juce::TextButton::textColourOffId, juce::Colour(0xffcbd5e1));
        setColour(juce::TextButton::textColourOnId, juce::Colour(0xff00e5c8));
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
        return juce::Font(juce::FontOptions(12.5f)).boldened();
    }

    juce::Font getPopupMenuFont() override {
        return juce::Font(juce::FontOptions(12.5f));
    }

    void drawButtonBackground(juce::Graphics& g, juce::Button& btn, const juce::Colour&,
                              bool isHighlighted, bool isDown) override {
        auto r = btn.getLocalBounds().toFloat().reduced(0.5f);
        juce::Colour fill = isDown ? juce::Colour(0xff1b2838)
                          : (isHighlighted ? juce::Colour(0xff161f2c) : juce::Colour(0xff0d1117));
        g.setColour(fill);
        g.fillRoundedRectangle(r, 6.0f);
        g.setColour(isHighlighted ? juce::Colour(0xff00e5c8).withAlpha(0.6f) : juce::Colour(0xff273345));
        g.drawRoundedRectangle(r, 6.0f, 1.0f);
    }

    void drawButtonText(juce::Graphics& g, juce::TextButton& btn,
                        bool isHighlighted, bool) override {
        g.setColour(isHighlighted ? juce::Colour(0xff00e5c8) : juce::Colour(0xffcbd5e1));
        g.setFont(juce::Font(juce::FontOptions(13.5f)).boldened());
        g.drawText(btn.getButtonText(), btn.getLocalBounds(), juce::Justification::centred);
    }

    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPos, float startAngle, float endAngle,
                          juce::Slider& slider) override {
        const bool isMain = static_cast<bool>(slider.getProperties().getWithDefault("isMain", false));
        const bool isWarm = static_cast<bool>(slider.getProperties().getWithDefault("isWarm", false));
        const auto bounds = juce::Rectangle<float>((float)x, (float)y, (float)width, (float)height).reduced(isMain ? 12.0f : 6.0f);
        const float radius = std::min(bounds.getWidth(), bounds.getHeight()) * 0.5f;
        const float cx = bounds.getCentreX();
        const float cy = bounds.getCentreY();
        const float angle = startAngle + sliderPos * (endAngle - startAngle);
        const float arcThick = isMain ? 5.5f : 3.5f;

        const juce::Colour colA = isWarm ? juce::Colour(0xfff59e0b) : juce::Colour(0xff00e5c8);
        const juce::Colour colB = isWarm ? juce::Colour(0xfffbbf24) : juce::Colour(0xff38bdf8);

        juce::Path bgArc;
        bgArc.addCentredArc(cx, cy, radius, radius, 0.0f, startAngle, endAngle, true);
        g.setColour(juce::Colour(0xff232b38));
        g.strokePath(bgArc, juce::PathStrokeType(arcThick, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        if (sliderPos > 0.005f) {
            juce::Path valArc;
            valArc.addCentredArc(cx, cy, radius, radius, 0.0f, startAngle, angle, true);

            g.setColour(colA.withAlpha(0.14f));
            g.strokePath(valArc, juce::PathStrokeType(arcThick + 9.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            g.setColour(colA.withAlpha(0.28f));
            g.strokePath(valArc, juce::PathStrokeType(arcThick + 4.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

            juce::ColourGradient grad(colA, cx - radius, cy + radius, colB, cx + radius, cy - radius, false);
            g.setGradientFill(grad);
            g.strokePath(valArc, juce::PathStrokeType(arcThick, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }

        const float bodyR = radius - (isMain ? 11.0f : 7.0f);
        g.setColour(juce::Colours::black.withAlpha(0.55f));
        g.fillEllipse(cx - bodyR, cy - bodyR + 4.0f, bodyR * 2.0f, bodyR * 2.0f);

        juce::ColourGradient bodyGrad(juce::Colour(0xff3d4656), cx - bodyR * 0.6f, cy - bodyR * 0.7f,
                                      juce::Colour(0xff191e27), cx + bodyR * 0.6f, cy + bodyR * 0.8f, false);
        g.setGradientFill(bodyGrad);
        g.fillEllipse(cx - bodyR, cy - bodyR, bodyR * 2.0f, bodyR * 2.0f);

        g.setColour(juce::Colour(0xff596579).withAlpha(0.45f));
        g.drawEllipse(cx - bodyR + 0.8f, cy - bodyR + 0.8f, (bodyR - 0.8f) * 2.0f, (bodyR - 0.8f) * 2.0f, 1.2f);

        juce::Path pointer;
        const float pLen = bodyR * 0.34f;
        const float pThick = isMain ? 3.2f : 2.2f;
        pointer.addRoundedRectangle(-pThick * 0.5f, -bodyR + 5.0f, pThick, pLen, pThick * 0.5f);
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
        auto header = r.removeFromTop(19.0f);

        g.setColour(juce::Colour(0xff94a3b8));
        g.setFont(juce::Font(juce::FontOptions(12.0f)).boldened());
        g.drawText(title, header.removeFromLeft(150.0f), juce::Justification::centredLeft);

        juce::String numTxt = (bipolar && value >= 0.05f ? "+" : "") + juce::String(value, 1) + " dB";
        auto pill = header.removeFromRight(66.0f).reduced(0.0f, 1.0f);
        g.setColour(juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(pill, 4.0f);
        g.setColour(juce::Colour(0xff263142));
        g.drawRoundedRectangle(pill, 4.0f, 1.0f);
        g.setColour(juce::Colour(0xffe2e8f0));
        g.setFont(juce::Font(juce::FontOptions(11.0f)).boldened());
        g.drawText(numTxt, pill, juce::Justification::centred);

        r.removeFromTop(4.0f);
        auto bar = r.removeFromTop(9.0f);

        g.setColour(juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(bar, 4.5f);
        g.setColour(juce::Colour(0xff232c3b));
        g.drawRoundedRectangle(bar, 4.5f, 1.0f);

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
            g.fillRoundedRectangle(fillR.expanded(1.5f, 2.0f), 4.5f);
            juce::ColourGradient grad(accentCol.darker(0.25f), fillR.getX(), fillR.getY(),
                                      accentCol.brighter(0.2f), fillR.getRight(), fillR.getY(), false);
            g.setGradientFill(grad);
            g.fillRoundedRectangle(fillR, 3.0f);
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

        g.setFont(juce::Font(juce::FontOptions(12.5f)).boldened());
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
// MAIN PLUGIN EDITOR
// ============================================================================
class VocalPrepEditor : public juce::AudioProcessorEditor, private juce::Timer {
public:
    explicit VocalPrepEditor(VocalPrepProcessor& p)
        : AudioProcessorEditor(&p),
          proc(p),
          prevBtn("<"),
          nextBtn(">"),
          levelMeter("AUTO-LEVEL", -12.0f, 20.0f, true, juce::Colour(0xff38bdf8)),
          mudMeter("ANTI-MUD", 0.0f, 6.0f, false, juce::Colour(0xff00e5c8)),
          harshMeter("DE-HARSH 2-4K", 0.0f, 4.5f, false, juce::Colour(0xfff59e0b)),
          toneMeter("AUTO-TONE", -2.0f, 4.0f, true, juce::Colour(0xff2dd4bf)),
          modeSwitch(p.apvts.getParameter("mode")),
          powerBtn(p.apvts.getParameter("active")) {
        setSize(640, 400);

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

        auto setupKnob = [this](juce::Slider& s, bool mainK, bool warmK, double defaultVal) {
            s.setSliderStyle(juce::Slider::RotaryVerticalDrag);
            s.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
            s.setDoubleClickReturnValue(true, defaultVal);
            s.getProperties().set("isMain", mainK);
            s.getProperties().set("isWarm", warmK);
            s.setLookAndFeel(&laf);
            addAndMakeVisible(s);
        };

        setupKnob(amountKnob, true,  false, 50.0);
        setupKnob(warmthKnob, false, true,  30.0);
        setupKnob(outputKnob, false, false, 0.0);

        amountAtt = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(proc.apvts, "amount", amountKnob);
        warmthAtt = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(proc.apvts, "warmth", warmthKnob);
        outputAtt = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(proc.apvts, "output", outputKnob);

        addAndMakeVisible(levelMeter);
        addAndMakeVisible(mudMeter);
        addAndMakeVisible(harshMeter);
        addAndMakeVisible(toneMeter);
        addAndMakeVisible(modeSwitch);
        addAndMakeVisible(powerBtn);

        startTimerHz(30);
    }

    ~VocalPrepEditor() override {
        stopTimer();
        presetBox.setLookAndFeel(nullptr);
        prevBtn.setLookAndFeel(nullptr);
        nextBtn.setLookAndFeel(nullptr);
        amountKnob.setLookAndFeel(nullptr);
        warmthKnob.setLookAndFeel(nullptr);
        outputKnob.setLookAndFeel(nullptr);
    }

    void paint(juce::Graphics& g) override {
        auto bounds = getLocalBounds().toFloat();

        juce::ColourGradient bg(juce::Colour(0xff18202c), 0.0f, 0.0f,
                                juce::Colour(0xff0d1117), bounds.getWidth(), bounds.getHeight(), false);
        g.setGradientFill(bg);
        g.fillRect(bounds);

        // Top header bar
        auto header = bounds.removeFromTop(52.0f);
        g.setColour(juce::Colour(0xff11161f));
        g.fillRect(header);
        g.setColour(juce::Colour(0xff232d3d));
        g.drawHorizontalLine((int)header.getBottom(), 0.0f, (float)getWidth());

        g.setColour(juce::Colour(0xff00e5c8));
        g.fillEllipse(20.0f, 21.0f, 9.0f, 9.0f);
        g.setColour(juce::Colour(0xfff8fafc));
        g.setFont(juce::Font(juce::FontOptions(19.5f)).boldened());
        g.drawText("VocalPrep", 36, 12, 115, 28, juce::Justification::centredLeft);

        g.setColour(juce::Colour(0xff64748b));
        g.setFont(juce::Font(juce::FontOptions(11.0f)).boldened());
        g.drawText("v3.4", 142, 15, 40, 24, juce::Justification::centredLeft);

        // Left card (4 Meters + Target Mode)
        juce::Rectangle<float> leftCard(18.0f, 66.0f, 354.0f, 316.0f);
        g.setColour(juce::Colour(0xff141a24));
        g.fillRoundedRectangle(leftCard, 12.0f);
        g.setColour(juce::Colour(0xff253042));
        g.drawRoundedRectangle(leftCard, 12.0f, 1.0f);

        g.setColour(juce::Colour(0xff64748b));
        g.setFont(juce::Font(juce::FontOptions(11.0f)).boldened());
        g.drawText("ADAPTIVE ENGINE MONITOR", 36, 78, 240, 18, juce::Justification::centredLeft);
        g.drawText("TARGET MODE", 36, 304, 140, 16, juce::Justification::centredLeft);

        // Right card (Main Knob + Warmth + Output)
        juce::Rectangle<float> rightCard(386.0f, 66.0f, 236.0f, 316.0f);
        g.setColour(juce::Colour(0xff161d28));
        g.fillRoundedRectangle(rightCard, 12.0f);
        g.setColour(juce::Colour(0xff253042));
        g.drawRoundedRectangle(rightCard, 12.0f, 1.0f);

        g.setColour(juce::Colour(0xffcbd5e1));
        g.setFont(juce::Font(juce::FontOptions(13.0f)).boldened());
        g.drawText("PROCESS", 404, 79, 100, 22, juce::Justification::centredLeft);

        int amtInt = (int)std::round(proc.apvts.getRawParameterValue("amount")->load());
        drawBadge(g, { 536.0f, 79.0f, 68.0f, 22.0f }, juce::String(amtInt) + "%", juce::Colour(0xff00e5c8));

        g.setColour(juce::Colour(0xff94a3b8));
        g.setFont(juce::Font(juce::FontOptions(11.0f)).boldened());
        g.drawText("WARMTH", 404, 266, 88, 16, juce::Justification::centred);
        g.drawText("OUTPUT", 516, 266, 88, 16, juce::Justification::centred);

        int warmInt = (int)std::round(proc.apvts.getRawParameterValue("warmth")->load());
        float outVal = proc.apvts.getRawParameterValue("output")->load();
        juce::String outTxt = (outVal >= 0.05f ? "+" : "") + juce::String(outVal, 1) + " dB";

        drawBadge(g, { 414.0f, 348.0f, 68.0f, 20.0f }, juce::String(warmInt) + "%", juce::Colour(0xfff59e0b));
        drawBadge(g, { 522.0f, 348.0f, 76.0f, 20.0f }, outTxt, juce::Colour(0xff38bdf8));
    }

    void resized() override {
        prevBtn.setBounds(206, 12, 28, 28);
        presetBox.setBounds(238, 12, 280, 28);
        nextBtn.setBounds(522, 12, 28, 28);
        powerBtn.setBounds(getWidth() - 48, 10, 32, 32);

        levelMeter.setBounds(36, 104, 318, 40);
        mudMeter.setBounds(36, 152, 318, 40);
        harshMeter.setBounds(36, 200, 318, 40);
        toneMeter.setBounds(36, 248, 318, 40);
        modeSwitch.setBounds(36, 326, 318, 38);

        amountKnob.setBounds(429, 108, 150, 150);
        warmthKnob.setBounds(419, 284, 58, 58);
        outputKnob.setBounds(531, 284, 58, 58);
    }

private:
    static void drawBadge(juce::Graphics& g, juce::Rectangle<float> r, const juce::String& text, juce::Colour dotCol) {
        g.setColour(juce::Colour(0xff0d1117));
        g.fillRoundedRectangle(r, 5.0f);
        g.setColour(juce::Colour(0xff273345));
        g.drawRoundedRectangle(r, 5.0f, 1.0f);
        g.setColour(dotCol);
        g.fillEllipse(r.getX() + 7.0f, r.getCentreY() - 2.5f, 5.0f, 5.0f);
        g.setColour(juce::Colour(0xfff8fafc));
        g.setFont(juce::Font(juce::FontOptions(11.5f)).boldened());
        g.drawText(text, r.withTrimmedLeft(14.0f), juce::Justification::centred);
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
        powerBtn.repaint();
        repaint(386, 66, 236, 316);
    }

    VocalPrepProcessor& proc;
    AntaresLookAndFeel laf;
    juce::TextButton prevBtn, nextBtn;
    juce::ComboBox presetBox;
    juce::Slider amountKnob, warmthKnob, outputKnob;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> amountAtt, warmthAtt, outputAtt;
    GlowMeter levelMeter, mudMeter, harshMeter, toneMeter;
    ModePillSwitch modeSwitch;
    PowerGlowButton powerBtn;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VocalPrepEditor)
};

juce::AudioProcessorEditor* VocalPrepProcessor::createEditor() {
    return new VocalPrepEditor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new VocalPrepProcessor();
}
