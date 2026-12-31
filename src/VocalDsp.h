#pragma once
#include <algorithm>
#include <array>
#include <cmath>

namespace {
constexpr double kPi = 3.14159265358979323846;

inline double dbToLin(double db) { return std::pow(10.0, db * 0.05); }
inline double linToDb(double lin) { return 20.0 * std::log10(std::max(lin, 1e-6)); }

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

    void setFirstOrderHighpass(double sr,double freq) {
        const double k=std::tan(kPi*freq/sr);
        b0=1/(1+k); b1=-b0; b2=a2=0; a1=(k-1)*b0;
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

// Linked lookahead gain. Detect inter-sample peaks with three fractional
// phases plus the original sample. All storage lives in the processor.
class TruePeakGuard {
    static constexpr int size=1024, mask=size-1, taps=16;
    std::array<std::array<double,size>,2> delay{};
    std::array<std::array<double,taps>,3> fir{};
    int pos=0, hold=0, latency=48;
    double gain=1, target=1, step=0, release=0;
public:
    static constexpr double ceiling=0.8413951416451951; // -1.5 dBTP
    int prepare(double sr) {
        latency=std::clamp(int(sr*.00125),10,size-1);
        release=-std::expm1(-1/(.075*sr));
        for(int phase=0;phase<3;++phase) {
            double sum=0;
            for(int i=0;i<taps;++i) {
                double x=i-8+(phase+1)*.25;
                double w=.42+.5*std::cos(kPi*x/8)+.08*std::cos(kPi*x/4);
                sum+=(fir[phase][i]=w*std::sin(kPi*x)/(kPi*x));
            }
            for(auto& c:fir[phase]) c/=sum;
        }
        reset();
        return latency;
    }
    void reset() noexcept {
        for(auto& c:delay) c.fill(0);
        pos=hold=0; gain=target=1; step=0;
    }
    void process(double* frame,int channels) noexcept {
        double peak=0;
        for(int c=0;c<channels;++c) {
            auto& d=delay[c];
            d[pos]=frame[c];
            peak=std::max(peak,std::abs(frame[c]));
            for(const auto& phase:fir) {
                double value=0;
                for(int j=0;j<taps;++j) value+=phase[j]*d[(pos-j)&mask];
                peak=std::max(peak,std::abs(value));
            }
        }
        // Margin for finite interpolation and gain modulation between samples.
        const double required=std::min(1.,ceiling*.975/std::max(peak,1.e-9));
        if(required<target) {
            target=required;
            step=std::max(step,(gain-target)/std::max(1,latency-9));
        }
        if(required<=target && required<1) hold=latency+8;
        if(hold>0) { --hold; gain=std::max(target,gain-step); }
        else { gain+=release*(1-gain); target=gain; step=0; }
        for(int c=0;c<channels;++c)
            frame[c]=std::clamp(delay[c][(pos-latency)&mask]*gain,-ceiling,ceiling);
        pos=(pos+1)&mask;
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

}
