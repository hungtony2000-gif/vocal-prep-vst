#include "VocalAutoTuneProcessor.h"
#include <algorithm>
#include "SampleSafety.h"
#include <cmath>
#include <numbers>

namespace karaoke {
void VocalAutoTuneProcessor::prepare(double sampleRate) noexcept {
    *this={};
    rate=float(sampleRate);
    factor=std::max(1,int(std::round(sampleRate/48000)));
    fade=1.f/(rate*.006f);
}
int VocalAutoTuneProcessor::nearest(float note,int root,Scale scale) noexcept {
    constexpr int major=0xAB5, minor=0x5AD; // 0,2,4,5,7,9,11 / 0,2,3,5,7,8,10
    const int mask=scale==Scale::major ? major : scale==Scale::minor ? minor : 0xfff;
    int best=int(std::round(note));
    float distance=100;
    for(int n=best-2,end=best+2;n<=end;++n) {
        const float d=std::abs(note-n);
        if(d<distance && (mask & (1<<((n-root+120)%12)))) { distance=d; best=n; }
    }
    return best;
}

// McLeod normalized square difference. Subsample products, not the final
// period estimate. No scratch allocations, FFT or unbounded search.
float VocalAutoTuneProcessor::correlation(int lag) const noexcept {
    float xy=0, norm=0;
    for(int i=0;i<window-lag;i+=4) {
        const auto a=signal[(pos+i)&1023], b=signal[(pos+i+lag)&1023];
        xy+=a*b; norm+=a*a+b*b;
    }
    return 2*xy/(norm+1.e-12f);
}
void VocalAutoTuneProcessor::detect() noexcept {
    confidence=hz=0;
    if(filled<window) return;
    float power=0;
    for(float v:signal) power+=v*v;
    if(power<window*1.e-6f) return;
    const float fs=rate/factor;
    const int maxLag=std::min(1016,int(std::ceil(fs/75)));
    const int minLag=std::max(4,int(fs/1000));
    // Choose the first strong positive peak after a negative lobe.
    float best=0, prev=1, before=1;
    bool negative=false;
    int peak=0;
    for(int i=4;i<=maxLag+8;i+=4) {
        const float v=correlation(i);
        if(v<0) negative=true;
        if(negative && i-4>=minLag-2 && prev>before && prev>=v && prev>best) {
            best=prev; peak=i-4;
            if(best>.88f) break;
        }
        before=prev; prev=v;
    }
    if(!peak) return;
    const int coarse=peak;
    for(int i=std::max(2,coarse-3);i<=coarse+3;++i) {
        float v=correlation(i);
        if(v>best) {best=v; peak=i;}
    }
    float a=correlation(peak-1), c=correlation(peak+1);
    float delta=std::clamp(.5f*(a-c)/std::min(-1.e-9f,a-2*best+c),-.5f,.5f);
    float f=fs/(peak+delta);
    if(f<74.9f || f>1001.f) return;
    hz=std::clamp(f,75.f,1000.f);
    confidence=best;
}
void VocalAutoTuneProcessor::beginBlock(const TuneSettings& s,int root,Scale scale,float keyConfidence,int frames,float cents) noexcept {
    wet=target=0;
    if(!s.enabled || (s.root<0 && keyConfidence<.45f)) {
        lastNote=-1; confidence=hz=0;
        return;
    }
    detect();
    if(confidence<=.75f) { lastNote=-1; return; }
    if(s.root>=0) { root=s.root; scale=s.scale; }
    const float offset=s.root<0 ? std::clamp(safeSample(cents*.01f),-.5f,.5f) : 0.f;
    const float note=69.f+12.f*std::log2(hz/440.f)-offset;
    const float human=.01f*s.humanize;
    // Tune the slowly moving centre, leaving part of 4-7 Hz vibrato intact.
    if(lastNote<0 || std::abs(note-centre)>1.1f) centre=note;
    centre+=(-std::expm1(-frames/(rate*.080f)))*(note-centre);
    const float reference=std::lerp(note,centre,human);
    int chosen=nearest(reference,root,scale);
    if(lastNote>=0 && nearest(float(lastNote),root,scale)==lastNote &&
       std::abs(reference-lastNote)<std::abs(reference-chosen)+.08f) chosen=lastNote;
    lastNote=chosen;
    target=std::clamp(chosen-reference,-1.5f,1.5f);
    coefficient=s.speed==0 ? 1.f : -std::expm1(-1000.f/(rate*s.speed));
    if(mix==0) { period=rate/hz; delay=period+2; shift=0; }
    wet=1;
}
float VocalAutoTuneProcessor::read(float back) const noexcept {
    if(!std::isfinite(back) || back<2 || back+3>historyCount) return 0;
    int d=int(back);
    const int i=(write-d)&(length-1);
    // Cubic interpolation keeps the top end stable as fractional delay moves.
    const float t=back-d;
    const float a=buffer[(i+1)&(length-1)], b=buffer[i];
    const float c=buffer[(i-1)&(length-1)], e=buffer[(i-2)&(length-1)];
    return b+.5f*t*(c-a+t*(2*a-5*b+4*c-e+t*(3*(b-c)+e-a)));
}
float VocalAutoTuneProcessor::process(float x) noexcept {
    // Invalidate history logically. No large buffer clear on a fault.
    auto recover=[this]() noexcept {
        pos=filled=phase=0;
        sum=mix=wet=target=hz=confidence=shift=period=delay=0;
        lastNote=-1;
        historyCount=0;
        return 0.f;
    };
    if(!validSample(x)) return recover();
    historyCount=std::min(length,historyCount+1);
    sum+=x;
    if(++phase==factor) {
        signal[pos]=sum/factor;
        pos=(pos+1)&1023;
        filled=std::min(filled+1,window);
        sum=0; phase=0;
    }
    buffer[write]=x;
    mix+=std::clamp(wet-mix,-fade,fade);
    float y=x;
    if(mix>0 && period>0) {
        if(hz>0) period+=std::min(.02f,100.f/rate)*(rate/hz-period);
        shift+=coefficient*(target-shift);
        // A pitch-synchronous two-grain delay. Both heads advance at the
        // same ratio, one fundamental period apart, with complementary fades.
        delay+=1.f-std::exp2(shift/12.f);
        if(delay<2) delay+=period;
        if(delay>=period+2) delay-=period;
        const float u=std::clamp((delay-2)/period,0.f,1.f);
        const float w=.5f-.5f*std::cos(std::numbers::pi_v<float>*u);
        y=std::lerp(x,std::lerp(read(delay+period),read(delay),w),mix);
    }
    write=(write+1)&(length-1);
    return validSample(y) ? y : recover();
}
}
