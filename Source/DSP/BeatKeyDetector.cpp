#include "BeatKeyDetector.h"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>
#include "SampleSafety.h"

namespace karaoke {
BeatKeyDetector::BeatKeyDetector() : Thread("KeyDetectorThread"), samples(capacity) {
    for(int i=0;i<size;++i)
        window[i]=.5f-.5f*std::cos(2*std::numbers::pi_v<float>*i/(size-1));
}
BeatKeyDetector::~BeatKeyDetector() { stop(); }
void BeatKeyDetector::stop() {
    stopThread(-1);
    current=-1; offset=0; publish(0);
}
void BeatKeyDetector::prepare(double sampleRate) {
    stop();
    fifo.reset();
    scores.fill(0);
    used=phase=fill=0;
    sum=beatPower=voicePower=tuningX=tuningY=offset=0;
    hasOffset=false;
    packet.sequence=0; singing=0;
    decimation=std::max(1,int(std::round(sampleRate/48000.)));
    rate=float(sampleRate/decimation);
    startThread(Priority::low);
}
void BeatKeyDetector::resetSource() noexcept {
    ++source;
    fill=phase=0;
    beatPower=voicePower=sum=0;
    key.store({}); keyConfidence=0;
}

void BeatKeyDetector::push(float mono,float dryVocal) noexcept {
    // Gate complete short windows, never splice separated fills into one FFT.
    mono=safeSample(mono);
    dryVocal=safeSample(dryVocal);
    sum+=mono;
    beatPower+=mono*mono;
    voicePower+=dryVocal*dryVocal;
    if(++phase<decimation) return;
    packet.audio[fill++]=sum/decimation;
    phase=0; sum=0;
    if(fill<int(packet.audio.size())) return;
    ++packet.sequence;
    const float count=float(fill*decimation);
    if(beatPower>3.16227766e-5f*count) { // -45 dBFS
        if(voicePower<3.9810717e-4f*count) { // -34 dBFS
            int a,n,b,m;
            fifo.prepareToWrite(1,a,n,b,m);
            if(n) {
                packet.generation=source.load();
                samples[a]=packet;
                fifo.finishedWrite(1);
            }
        } else ++singing;
    }
    fill=0;
    voicePower=beatPower=0;
}
void BeatKeyDetector::run() {
    juce::ScopedNoDenormals guard;
    auto generation=source.load();
    unsigned previous=0,lastSinging=0,quiet=0;
    while(!threadShouldExit()) {
        wait(300);
        if(threadShouldExit()) break;
        if(generation!=source.load()) {
            generation=source.load();
            tuningX=tuningY=offset=0; hasOffset=false;
            used=0; current=-1; scores.fill(0); publish(0);
            quiet=0;
        }
        Chroma chroma{};
        int a,n,b,m,frames=0;
        fifo.prepareToRead(fifo.getNumReady(),a,n,b,m);
        auto consume=[&](int start,int count) {
            for(int i=0;i<count;++i) {
                const auto& p=samples[start+i];
                if(p.generation!=generation) continue;
                if(p.sequence!=previous+1) used=0;
                previous=p.sequence;
                std::copy(p.audio.begin(),p.audio.end(),history.begin()+used);
                used+=int(p.audio.size());
                if(used==size) {
                    if(accumulate(chroma)) ++frames;
                    std::copy_n(history.begin()+size/2,size/2,history.begin());
                    used=size/2;
                }
            }
        };
        consume(a,n); consume(b,m);
        fifo.finishedRead(n+m);
        const unsigned voiced=singing.load();
        // Keep the established key while vocals gate the analysis. Real
        // silence, drums or a stalled producer must still bypass snapping.
        if(generation==source.load()) {
            quiet=(n+m==0 && voiced==lastSinging) ? quiet+1 : 0;
            if(quiet==10) { // Do not carry an old song into the next intro.
                used=0; scores.fill(0); current=-1;
                tuningX=tuningY=offset=0; hasOffset=false;
            }
            if(frames || voiced==lastSinging) classify(chroma,frames);
        }
        lastSinging=voiced;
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
    struct Peak { float note, weight; };
    std::array<Peak,size/2> peaks;
    int count=0;
    float mass=0, strongest=0, tonal=0, x=0, y=0;
    constexpr float tau=2*std::numbers::pi_v<float>;
    const int last=std::min(size/2-1,int(std::ceil(2500*size/rate)));
    for(int i=std::max(1,int(70*size/rate));i<=last;++i) {
        const float a=spectrum[i-1], b=spectrum[i], c=spectrum[i+1];
        mass+=b;
        if(b<=a || b<c || b<1.e-6f) continue;
        // Log-parabolic interpolation reduces the pitch bias of Hann peaks.
        const float left=std::log(std::max(1.e-12f,a/b));
        const float right=std::log(std::max(1.e-12f,c/b));
        if(left+right>=-1.e-8f) continue;
        const float hz=(i+.5f*(left-right)/(left+right))*rate/size;
        if(hz<70 || hz>2500) continue;
        const float note=69+12*std::log2(hz/440.f);
        const float w=b*(hz<300 ? 2.5f : hz<=1800 ? 1.f : .45f);
        peaks[count++]={note,w};
        const float angle=tau*(note-std::round(note));
        x+=w*std::cos(angle); y+=w*std::sin(angle);
        tonal+=b;
        strongest=std::max(strongest,b);
    }
    if(count<2 || tonal<.27f*mass || strongest<.018f*mass || strongest>tonal*.88f) return false;
    const float magnitude=std::hypot(x,y);
    if(magnitude<.18f*tonal) return false;
    // Circular average keeps +49 and -49 cents adjacent.
    tuningX=.92f*tuningX+.08f*x/magnitude;
    tuningY=.92f*tuningY+.08f*y/magnitude;
    float next=std::atan2(tuningY,tuningX)/tau;
    if(hasOffset && std::abs(next-offset)>.90f) next=std::copysign(.5f,offset);
    offset=next; hasOffset=true;
    Chroma bins{};
    float total=0;
    for(int i=0;i<count;++i) {
        const auto note=peaks[i].note-offset;
        const int pitch=int(std::round(note));
        const float w=peaks[i].weight*(1.f-1.6f*std::abs(note-pitch));
        bins[pitch%12]+=w; total+=w;
    }
    if(total<=0) return false;
    for(int i=0;i<12;++i) chroma[i]+=bins[i]/total;
    return true;
}
void BeatKeyDetector::classify(Chroma chroma,int frames) {
    // Root, third, fifth and seventh, with lighter scale-tone support.
    static constexpr Chroma profiles[]={
        {1,0,.21f,0,.60f,.28f,0,.65f,0,.20f,0,.32f},
        {1,0,.18f,.60f,0,.26f,0,.65f,.22f,0,.32f,0}
    };
    if(!frames) {
        for(auto& score:scores) score*=.92f;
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
            const float u=chroma[(i+k)%12], v=profile[i]-centre;
            dot+=u*v; xx+=u*u; yy+=v*v;
        }
        const float corr=dot/std::sqrt(xx*yy+1.e-12f);
        scores[k]+=.08f*(corr-scores[k]);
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
    key.store({uint8_t(root),uint8_t(current>=12),uint16_t(std::round(confidence*10000)),int16_t(std::round(100*offset))});
}
}
