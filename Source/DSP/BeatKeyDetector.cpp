#include "BeatKeyDetector.h"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>

namespace karaoke {
BeatKeyDetector::BeatKeyDetector() : Thread("KeyDetectorThread"), samples(capacity) {
    for(int i=0;i<size;++i)
        window[i]=.5f-.5f*std::cos(2*std::numbers::pi_v<float>*i/(size-1));
}
BeatKeyDetector::~BeatKeyDetector() { stop(); }
void BeatKeyDetector::stop() {
    stopThread(-1);
    current=-1; publish(0);
}
void BeatKeyDetector::prepare(double sampleRate) {
    stop();
    fifo.reset();
    scores.fill(0);
    used=phase=0; sum=0;
    decimation=std::max(1,int(std::round(sampleRate/48000.)));
    rate=float(sampleRate/decimation);
    startThread(Priority::low);
}
void BeatKeyDetector::push(float mono) noexcept {
    sum+=mono;
    if(++phase<decimation) return;
    int a,n,b,m;
    fifo.prepareToWrite(1,a,n,b,m);
    if(n) {
        samples[a]=sum/decimation;
        fifo.finishedWrite(1);
    }
    phase=0; sum=0;
}
void BeatKeyDetector::run() {
    juce::ScopedNoDenormals guard;
    auto generation=source.load();
    while(!threadShouldExit()) {
        wait(300);
        if(threadShouldExit()) break;
        if(generation!=source.load()) {
            generation=source.load();
            fifo.finishedRead(fifo.getNumReady());
            used=0; current=-1; scores.fill(0); publish(0);
            continue;
        }
        Chroma chroma{};
        int a,n,b,m,frames=0;
        fifo.prepareToRead(fifo.getNumReady(),a,n,b,m);
        auto consume=[&](int start,int count) {
            for(int i=0;i<count;++i) {
                history[used++]=samples[start+i];
                if(used==size) {
                    if(accumulate(chroma)) ++frames;
                    std::copy_n(history.begin()+size/2,size/2,history.begin());
                    used=size/2;
                }
            }
        };
        consume(a,n); consume(b,m);
        fifo.finishedRead(n+m);
        classify(chroma,frames);
    }
}

bool BeatKeyDetector::accumulate(Chroma& chroma) {
    float power=0;
    for(int i=0;i<size;++i) {
        power+=history[i]*history[i];
        spectrum[i]=history[i]*window[i];
    }
    if(power<size*1.e-7f) return false;
    fft.performFrequencyOnlyForwardTransform(spectrum.data(),true);
    Chroma bins{};
    float mass=0, peaks=0, largest=0;
    const int last=std::min(size/2-1,int(3500*size/rate));
    for(int i=std::max(1,int(85*size/rate));i<=last;++i) {
        const float a=spectrum[i-1], b=spectrum[i], c=spectrum[i+1];
        mass+=b;
        if(b<=a || b<c || b<1.e-6f) continue;
        const float offset=.5f*(a-c)/(a-2*b+c);
        const float hz=(i+offset)*rate/size;
        if(hz<85 || hz>3500) continue;
        const float note=69+12*std::log2(hz/440.f);
        const int pitch=int(std::round(note));
        bins[pitch%12]+=b*(1.f-.7f*std::abs(note-pitch));
        peaks+=b;
        largest=std::max(largest,b);
    }
    // Reject broadband noise, single ringing drums and isolated tones.
    if(peaks<.31f*mass || peaks<=0 || largest<.04f*mass || largest>peaks*.86f) return false;
    for(int i=0;i<12;++i) chroma[i]+=bins[i]/peaks;
    return true;
}
void BeatKeyDetector::classify(Chroma chroma,int frames) {
    static constexpr Chroma profiles[]={
        {6.35f,2.23f,3.48f,2.33f,4.38f,4.09f,2.52f,5.19f,2.39f,3.66f,2.29f,2.88f},
        {6.33f,2.68f,3.52f,5.38f,2.60f,3.53f,2.54f,4.75f,3.98f,2.69f,3.34f,3.17f}
    };
    if(frames<2) {
        for(auto& score:scores) score*=.82f;
        publish(0);
        return;
    }
    const auto mean=std::accumulate(chroma.begin(),chroma.end(),0.f)/12;
    for(auto& v:chroma) v-=mean;
    for(int k=0;k<24;++k) {
        const auto& profile=profiles[k/12];
        const auto centre=std::accumulate(profile.begin(),profile.end(),0.f)/12;
        float dot=0,xx=0,yy=0;
        for(int i=0;i<12;++i) {
            const float x=chroma[(i+k)%12], y=profile[i]-centre;
            dot+=x*y; xx+=x*x; yy+=y*y;
        }
        const float corr=dot/std::sqrt(xx*yy+1.e-12f);
        scores[k]+=.18f*(corr-scores[k]);
    }
    int best=int(std::max_element(scores.begin(),scores.end())-scores.begin());
    if(current<0 || scores[best]>scores[current]+.06f) current=best;
    float other=-1;
    for(int i=0;i<24;++i) if(i!=current) other=std::max(other,scores[i]);
    publish(std::clamp(scores[current]+.45f*(scores[current]-other),0.f,1.f));
}
void BeatKeyDetector::publish(float confidence) {
    const int root=std::max(0,current)%12;
    detectedRoot=root; detectedMinor=current>=12; keyConfidence=confidence;
    key.store({uint8_t(root),uint8_t(current>=12),uint16_t(std::round(confidence*10000))});
}
}
