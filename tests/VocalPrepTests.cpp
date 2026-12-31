#include "../src/VocalPrepPlugin.cpp"
#include <cstdio>
#include <cstdlib>
void verify(bool ok,const char* what) {
    if(!ok) { std::fprintf(stderr,"FAILED %s\n",what); std::exit(1); }
}
int main() {
    juce::ScopedJuceInitialiser_GUI init;
    auto p=std::make_unique<VocalPrepProcessor>();
    juce::MidiBuffer midi;
    p->setNonRealtime(true);
    for(int rate:{44100,48000,96000,192000}) {
        auto response=[&](double frequency) {
            Biquad a,b;
            a.setFirstOrderHighpass(rate,85);
            b.setHighpass(rate,85,1);
            double sum=0;
            for(int i=0;i<rate;++i) {
                double y=b.process(a.process(std::sin(2*kPi*i*frequency/rate)));
                if(i>=rate/2) sum+=y*y;
            }
            return linToDb(std::sqrt(4*sum/rate));
        };
        verify(std::abs(response(85)+3.01)<.1 && std::abs(response(20)-response(40)+18)<.2,"third order HPF");
        TruePeakGuard guard;
        const int latency=guard.prepare(rate);
        verify(latency<=rate*.0015,"limiter lookahead");
        double worst=0;
        // Independent 8-phase windowed-sinc reconstruction.
        std::array<double,32> out{};
        for(int i=0;i<rate/3;++i) {
            double frame[]={1.22*std::sin(2*kPi*.25*i+.785398),0};
            guard.process(frame,1);
            out[i%32]=frame[0];
            for(int phase=0;phase<8;++phase) {
                double v=0;
                for(int j=0;j<32;++j) {
                    const double x=(j-16)+phase/8.;
                    v+=out[(i-j)&31]*(x==0 ? 1 : std::sin(kPi*x)/(kPi*x))*(.5+.5*std::cos(kPi*x/16));
                }
                worst=std::max(worst,std::abs(v));
            }
        }
        std::printf("%d Hz: %d samples, %.3f dBTP\n",rate,latency,linToDb(worst));
        verify(worst<TruePeakGuard::ceiling+.00001 && worst>.75,"inter-sample peak");
        for(int size:{64,511}) {
            p->prepareToPlay(rate,size);
            const bool df=p->dfEngine.isReady();
            std::printf("block %d, DF %d, latency %d\n",size,int(df),p->getLatencySamples());
            if(rate!=48000) verify(!df,"fallback");
            juce::AudioBuffer<float> b(2,size);
            b.clear();
            b.setSample(0,0,NAN); b.setSample(0,1,INFINITY); b.setSample(1,2,-11.f);
            p->processBlock(b,midi);
            float peak=0;
            for(int n=0;n<rate/2;n+=size) {
                for(int i=0;i<size;++i) for(int c=0;c<2;++c)
                    b.setSample(c,i,float(.3*std::sin(2*kPi*(i+n)*315/rate)));
                if(n==size*3) p->reset();
                p->processBlock(b,midi);
                for(int i=0;i<size;++i) for(int c=0;c<2;++c) {
                    float y=b.getSample(c,i);
                    verify(std::isfinite(y) && std::abs(y)<.8414f,"output safety");
                    if(n>rate/4) peak=std::max(peak,std::abs(y));
                }
            }
            verify(peak>.0001,"audio recovery");
            if(!df) verify(p->meterMud.load()>3 && p->meterMud.load()<=4.5,"low-mid reduction");
            if(!df) {
                // Repeat a short, loud consonant over a steady voiced component.
                double power=0, maximum=0;
                int count=0;
                for(int n=0;n<2*rate;n+=size) {
                    for(int i=0;i<size;++i) {
                        const double t=(n+i)/double(rate);
                        const auto x=float(.055*std::sin(2*kPi*440*t)+
                            (std::fmod(t,.25)<.002?.85*std::sin(2*kPi*2400*t):0));
                        for(int c=0;c<2;++c) b.setSample(c,i,x);
                    }
                    p->processBlock(b,midi);
                    if(n>rate) for(int i=0;i<size;++i) {
                        const double x=b.getSample(0,i);
                        maximum=std::max(maximum,std::abs(x));
                        power+=x*x;
                        ++count;
                    }
                }
                const double crest=linToDb(maximum/std::sqrt(power/count));
                std::printf("pulsed signal crest %.2f dB\n",crest);
                verify(crest>=12 && crest<=16,"pulsed signal crest");
            }
            if(df) verify(p->dfEngine.processedFrames>0 && p->dfEngine.lateFrames==0,"ONNX offline queue");

            if(df) {
                p->setNonRealtime(false);
                const auto start=juce::Time::getMillisecondCounterHiRes();
                auto missed=p->dfEngine.lateFrames.load();
                auto received=p->dfEngine.processedFrames.load();
                int quiet=0,longest=0;
                for(int n=0;n<rate*2;n+=size) {
                    for(int i=0;i<size;++i) for(int c=0;c<2;++c)
                        b.setSample(c,i,float(.16*std::sin(2*kPi*(i+n)*315/rate)));
                    p->processBlock(b,midi);
                    for(int i=0;i<size;++i) {
                        quiet=std::abs(b.getSample(0,i))<1.e-7f ? quiet+1:0;
                        longest=std::max(longest,quiet);
                    }
                    const auto until=start+1000.*(n+size)/rate;
                    while(juce::Time::getMillisecondCounterHiRes()<until) juce::Thread::sleep(1);
                }
                std::printf("realtime DF %u frames, %u late, longest near-zero run %d samples\n",
                    p->dfEngine.processedFrames.load()-received,p->dfEngine.lateFrames.load()-missed,longest);
                verify(p->dfEngine.processedFrames.load()>received && longest<rate/100,"realtime continuity");
                p->setNonRealtime(true);
            }
            p->releaseResources();
            verify(!p->dfEngine.isReady(),"released session");
        }
    }
}
