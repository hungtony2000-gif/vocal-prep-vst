#include "BeatGlueProcessor.h"
#include <algorithm>
#include "SampleSafety.h"
#include <cmath>
#include <numbers>

namespace karaoke {
void BeatGlueProcessor::Filter::tune(double rate, float hz, float q) noexcept {
    g = float(std::tan(std::numbers::pi * std::min(.45, hz/rate)));
    k = 1.f/q;
    a = 1.f/(1.f+g*(g+k));
}
BeatGlueProcessor::Filter::Parts BeatGlueProcessor::Filter::tick(float x) noexcept {
    const float v = a*(s+g*(x-t)), low = t+g*v;
    s = 2*v-s;
    t = 2*low-t;
    if(!validSample(s) || !validSample(t) || !validSample(k*v)) {
        s=t=0;
        return {};
    }
    return {low, k*v, x-low-k*v};
}
void BeatGlueProcessor::prepare(double rate) noexcept {
    *this = {};
    auto pole = [rate](double ms) { return float(-std::expm1(-1000./(ms*rate))); };
    attack = pole(12); release = pole(150);
    busAttack = pole(30); busRelease = pole(120); smooth = pole(15);
    for(auto& c:channels) {
        c.mid.tune(rate,2200,1.2f);
        c.low.tune(rate,260,1.4f);
    }
    for(int p=0;p<3;++p) {
        float sum=0;
        for(int i=0;i<16;++i) {
            const double x=(i-8+.25*(p+1))*std::numbers::pi;
            const double w=.42+.5*std::cos(x/8)+.08*std::cos(x/4);
            sum+=(phase[p][i]=float(w*std::sin(x)/x));
        }
        for(auto& v:phase[p]) v/=sum;
    }
    highPass.tune(rate,300,.7071f);
    lowPass.tune(rate,6000,.7071f);
}

float BeatGlueProcessor::duck(Stereo& beat, float vocal, float amount) noexcept {
    amount=std::clamp(safeSample(amount),0.f,1.f);
    vocal=safeSample(vocal);
    strength += smooth*(amount-strength);
    const float power = vocal*vocal;
    envelope += (power>envelope?attack:release)*(power-envelope);
    // Soft activation from the noise floor up to a normal singing level.
    const float u = std::clamp((std::sqrt(envelope)-.006f)/.065f,0.f,1.f);
    depth = strength*u*u*(3-2*u);
    // SVF poles stay fixed. Interpolate the two dynamic peak gains.
    if(remaining==0) {
        midStep=(std::expm1(-.115129255f*3.5f*depth)-mid)/32;
        lowStep=(std::expm1(-.115129255f*2.f*depth)-low)/32;
        remaining=32;
    }
    --remaining;
    mid+=midStep;
    low+=lowStep;
    auto apply = [&](Channel& c, float& x) {
        if(!validSample(x)) { c.mid.s=c.mid.t=c.low.s=c.low.t=x=0; return; }
        x += mid*c.mid.tick(x).band;
        x += low*c.low.tick(x).band;
        if(!validSample(x)) c.mid.s=c.mid.t=c.low.s=c.low.t=x=0;
    };
    apply(channels[0],beat.left);
    apply(channels[1],beat.right);
    const auto mono = .5f*(beat.left+beat.right);
    return .07943282f*strength*lowPass.tick(highPass.tick(mono).high).low;
}

void BeatGlueProcessor::resetBus() noexcept {
    ahead.fill({});
    head=hold=remaining=0;
    mid=low=midStep=lowStep=0;
    ceilingGain=target=1;
    step=gr=busPower=envelope=depth=strength=0;
    for(auto* filter:{&channels[0].mid,&channels[0].low,&channels[1].mid,&channels[1].low,&highPass,&lowPass})
        filter->s=filter->t=0;
}

// The mixed bus gets 16 samples of lookahead for four-phase peak sensing.
// The original linked sample limiter remains the final guard in every mode.
bool BeatGlueProcessor::protect(Stereo& master) noexcept {
    master={safeSample(master.left),safeSample(master.right)};
    ahead[head]=master;
    float peak=std::max(std::abs(master.left),std::abs(master.right));
    for(const auto& taps:phase) {
        Stereo y{};
        for(int j=0;j<16;++j) {
            const auto v=ahead[(head-j)&31];
            y.left+=taps[j]*v.left;
            y.right+=taps[j]*v.right;
        }
        peak=std::max({peak,std::abs(y.left),std::abs(y.right)});
    }
    constexpr float ceiling=.891250938f;
    const float request=std::min(1.f,.975f*ceiling/std::max(peak,1.e-9f));
    if(request<=target && request<1) {
        target=request;
        step=std::max(step,(ceilingGain-target)/8);
        hold=24;
    }
    if(hold>0) { --hold; ceilingGain=std::max(target,ceilingGain-step); }
    else { ceilingGain+=busRelease*(1-ceilingGain); target=ceilingGain; step=0; }
    master=ahead[(head-16)&31];
    head=(head+1)&31;
    master.left*=ceilingGain; master.right*=ceilingGain;
    return request<1;
}

void BeatGlueProcessor::compress(Stereo& master) noexcept {
    master={safeSample(master.left),safeSample(master.right)};
    const float p = .5f*(master.left*master.left+master.right*master.right);
    busPower += smooth*(p-busPower);
    const float over = 10.f*std::log10(busPower+1.e-12f)+16.f;
    // 6 dB knee around -16 dBFS, 2:1 above the knee.
    const float desired = over<=-3 ? 0.f : over<3 ? (over+3)*(over+3)/24.f : over*.5f;
    const float target = std::min(1.8f,desired)*std::min(1.f,2*strength);
    gr += (target>gr?busAttack:busRelease)*(target-gr);
    const float gain = std::exp(-.115129255f*gr);
    master.left *= gain; master.right *= gain;
}
}
