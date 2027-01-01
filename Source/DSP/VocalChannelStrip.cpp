#include "VocalChannelStrip.h"
#include "../../src/VocalDsp.h"
#include "SampleSafety.h"

namespace karaoke {
struct VocalChannelStrip::Core {
    Biquad hp, mid, harsh, air, eq, shelf;
    EnvFollower gate, body, edge, high;
    LinkedComp peak, level;
    LinkedDeBreath breath;
    WarmSaturator sat;
    ParamSmoother gateDepth, gateThreshold, cut, brightness, warmth, amount;
    unsigned counter = 0;
    double rate = 48000;

    void prepare(double sr) {
        *this = {};
        rate = sr;
        hp.setHighpass(sr, 92);
        mid.setBandpass(sr, 1000, .8);
        harsh.setBandpass(sr, 3000, 1.5);
        air.setBandpass(sr, 6800, .8);
        gateDepth.prepare(sr, .015, 16);
        gateThreshold.prepare(sr, .015, -50);
        gate.setTimes(sr, .001, .24);
        for (auto* env : { &body, &edge, &high }) env->setTimes(sr, .008, .085);
        peak.prepare(sr, .002, .065);
        level.prepare(sr, .025, .28);
        breath.prepare(sr, 1);
        sat.prepare(sr);
        cut.prepare(sr, .045, 0);
        brightness.prepare(sr, .15, 0);
        warmth.prepare(sr, .025, .3);
        amount.prepare(sr, .025, .55);
    }

    // Both lanes carry the same mic until the stereo sends, so evaluate once.
    double process(double x) {
        x = hp.process(x);
        const double below = gateThreshold.next() - linToDb(gate.process(x));
        const double knee = std::max(0., below + 5);
        x *= dbToLin(-std::min(gateDepth.next(), below >= 5 ? below : knee*knee/20));
        const double bodyDb = linToDb(body.process(mid.process(x)));
        const double harshDb = linToDb(edge.process(harsh.process(x)));
        const double airDb = linToDb(high.process(air.process(x)));
        const double tone = amount.next();
        cut.setTarget(bodyDb > -44 ? -std::clamp((harshDb-bodyDb+7.5)*tone*.65, 0., 4.5) : 0.);
        brightness.setTarget(bodyDb > -38 ? std::clamp((bodyDb-airDb-14)*.55, -1.5, 4.)*tone : 0.);
        const auto gain = cut.next(), lift = brightness.next();
        if ((counter++ & 31) == 0) {
            eq.setPeak(rate, 3000, 1.5, gain);
            shelf.setHighShelf(rate, 6200, lift);
        }
        x = eq.process(x);
        breath.process(&x, 1);
        x *= peak.computeGainLin(std::abs(x), -10, 4);
        x *= level.computeGainLin(std::abs(x), -21, 2.2);
        return shelf.process(sat.process(x, warmth.next())) * 1.5;
    }
};
VocalChannelStrip::VocalChannelStrip() : core(std::make_unique<Core>()) {}
VocalChannelStrip::~VocalChannelStrip() = default;
void VocalChannelStrip::prepare(double sr) {
    rate=sr;
    core->prepare(rate);
    tuner.prepare(rate);
    trim.reset(sr,.020);
    trim.setCurrentAndTargetValue(juce::Decibels::decibelsToGain(gainDb.load()));
    fader.reset(sr,.015);
    asleep=muted.load();
    fader.setCurrentAndTargetValue(asleep ? 0.f : 1.f);
    peak=0;
}
bool VocalChannelStrip::beginBlock(const Params& p,bool connected,int frames) noexcept {
    blockPeak=0;
    const bool live=connected && !muted.load();
    trim.setTargetValue(juce::Decibels::decibelsToGain(std::clamp(gainDb.load(),-24.f,24.f)));
    if(!connected) {
        fader.setCurrentAndTargetValue(0);
        asleep=true;
    }
    fader.setTargetValue(live ? 1.f : 0.f);
    if(asleep && !live) { trim.skip(frames); return false; }
    if(asleep) {
        // Drop stale pitch grains and dynamics once on wake. Both use fixed storage.
        core->prepare(rate);
        tuner.prepare(rate);
        asleep=false;
    }
    core->gateDepth.setTarget(p.gate==0 ? 0 : p.gate==1 ? 16 : 30);
    core->gateThreshold.setTarget(p.gate==2 ? -42 : -50);
    core->amount.setTarget(p.tone);
    core->warmth.setTarget(p.warmth);
    core->breath.mix.setTarget(p.breath ? 1 : 0);
    auto settings=p.tune;
    settings.enabled=autoTune.load();
    tuner.beginBlock(settings,p.root,p.scale,p.confidence,frames,p.cents);
    return live;
}
VocalChannelStrip::Sample VocalChannelStrip::process(float x) noexcept {
    if(asleep) return {};
    const float g=fader.getNextValue();
    if(g==0) { asleep=true; return {}; }
    x*=trim.getNextValue();
    blockPeak=std::max(blockPeak,std::abs(x));
    x=safeSample(x);
    const float dry=float(core->process(x));
    if(!validSample(dry)) core->prepare(rate);
    return {x*g,tuner.process(dry)*g};
}
float VocalChannelStrip::endBlock() noexcept {
    if(blockPeak>peak.load()) peak=blockPeak;
    return blockPeak;
}
}
