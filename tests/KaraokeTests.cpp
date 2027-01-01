#include "KaraokeConsole.h"
#include <iostream>

static void check(bool ok, const char* message) {
    if (!ok) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

static void testTuning(int sr) {
    using namespace karaoke;
    check(VocalAutoTuneProcessor::nearest(68.8f,0,Scale::major)==69,"C major scale");
    check(VocalAutoTuneProcessor::nearest(70.2f,9,Scale::minor)==71,"A minor scale");
    check(VocalAutoTuneProcessor::nearest(70.2f,9,Scale::chromatic)==70,"Chromatic scale");
    for(float f : {75.f,110.f,220.f,430.f,660.f,1000.f}) {
        VocalAutoTuneProcessor tune;
        tune.prepare(sr);
        auto controls=TuneSettings::preset(0);
        controls.root=0; controls.speed=0; controls.humanize=0;
        float prior=0;
        int cycles=0, first=0,last=0;
        for(int start=0;start<sr;start+=128) {
            tune.beginBlock(controls,0,Scale::major,0,128);
            for(int i=start;i<start+128;++i) {
                const auto y=tune.process(.25f*float(std::sin(2*kPi*i*f/sr)));
                check(std::isfinite(y) && std::abs(y)<=.251f,"granular output range");
                if(i>sr/2 && prior<=0 && y>0) {
                    if(!cycles) first=i;
                    ++cycles; last=i;
                }
                prior=y;
            }
        }
        if(std::abs(tune.frequency()-f)>f*.005)
            std::cerr<<"MPM "<<sr<<" Hz "<<f<<" measured "<<tune.frequency()<<std::endl;
        check(tune.clarity()>.75f && std::abs(tune.frequency()-f)<f*.005,"MPM pitch accuracy");
        if(f==430) {
            const double result=double(cycles-1)*sr/(last-first);
            std::cout<<"Manual shift "<<sr<<" Hz: 430 -> "<<result<<" Hz\n";
            check(std::abs(result-440)<1,"phase-synchronous retune");
        }
        controls.root=-1;
        tune.beginBlock(controls,0,Scale::major,.449f,128);
        for(int i=0;i<sr/80;++i) tune.process(.02f);
        check(tune.process(.137f)==.137f && tune.cents()==0,"low confidence bypass");
    }
}

static void testGlue(int sr) {
    using namespace karaoke;
    for(float f:{260.f,2200.f}) {
        BeatGlueProcessor glue;
        glue.prepare(sr);
        double in=0,out=0,send=0;
        for(int i=0;i<sr;++i) {
            const float x=.22f*float(std::sin(2*kPi*i*f/sr));
            Stereo v{x,-.5f*x};
            const float ambience=glue.duck(v,.15f,1);
            if(i>sr/2) {
                in+=x*x; out+=v.left*v.left; send+=ambience*ambience;
                check(std::abs(v.left+2*v.right)<1.e-6f,"linked stereo balance");
            }
            Stereo loud{.7f,.7f};
            glue.compress(loud);
        }
        const double cut=10*std::log10(in/out);
        std::cout<<"Beat "<<f<<" Hz: "<<cut<<" dB cut\n";
        check(std::abs(cut-(f==260?2.:3.5))<.12 && send>0,"beat dips and room feed");
        check(glue.busReduction()>1.5f && glue.busReduction()<=1.8f,"bus compressor");
    }
}

static void testMixedCallback() {
    auto audio=std::make_unique<KaraokeAudio>();
    audio->mute=false;
    audio->beatPair=(3<<16)|2;
    auto settings=audio->tuning.load();
    settings.root=0;
    audio->tuning=settings;
    audio->prepare(48000);
    constexpr int n=128;
    float voice[n],l[n],r[n],outL[n],outR[n];
    const float* in[]={voice,nullptr,l,r};
    float* out[]={outL,outR};
    for(int i=0;i<n;++i) {
        voice[i]=.25f*float(std::sin(2*kPi*i/128));
        l[i]=1.2f*float(std::sin(kPi*.5*i+.785398));
        r[i]=.25f*float(std::sin(2*kPi*i/32));
    }
    const auto start=Time::getMillisecondCounterHiRes();
    double side=0;
    for(int block=0;block<1500;++block) {
        audio->audioDeviceIOCallbackWithContext(in,4,out,2,n,{});
        for(int i=0;i<n;++i) {
            check(std::abs(outL[i])<=.891251f && std::abs(outR[i])<=.891251f,"mixed bus protection");
            side+=std::abs(outL[i]-outR[i]);
        }
    }
    std::cout<<"4 s mixed callback, 128 frames: "<<Time::getMillisecondCounterHiRes()-start<<" ms\n";
    check(side>100 && audio->limited && audio->beatDuck>1,"stereo beat + mic routing");
    audio->audioDeviceStopped();
}

static void testDuet() {
    auto a=std::make_unique<KaraokeAudio>();
    constexpr int n=1024;
    float x[n],y[n],l[n],r[n];
    const float* pair[]{x,y};
    const float* mono[]{x};
    float* out[]{l,r};
    a->mute=false;
    a->bypass=true;
    a->prepare(48000);
    std::fill_n(x,n,.1f);
    std::fill_n(y,n,.2f);
    auto run=[&]{ a->audioDeviceIOCallbackWithContext(pair,2,out,2,n,{}); };
    run();
    check(std::abs(l[n-1]-.3f*.794328235f)<1.e-5f,"duet pad");
    a->mic2Strip.muted=true;
    run();
    check(a->mic2Strip.sleeping() && std::abs(l[n-1]-.1f)<1.e-5f,"mute to sleep");
    a->mic1Strip.gainDb=6;
    run();
    check(std::abs(l[479]-.1f*(1+float(dbToLin(6)))*.5f)<.0001f,"trim ramp 20 ms");
    a->mic2Strip.muted=false;
    a->audioDeviceIOCallbackWithContext(mono,1,out,2,n,{});
    check(a->mic2Strip.sleeping() && std::abs(l[n-1]-.1*dbToLin(6))<.0001,"mono fallback");
    auto settings=a->tuning.load();
    settings.root=0;
    a->tuning=settings;
    a->bypass=false;
    a->mic1Strip.gainDb=0;
    a->prepare(48000);
    for(int block=0;block<24;++block) {
        for(int i=0;i<n;++i) {
            const double t=2*kPi*(block*n+i)/48000;
            x[i]=float(.1*std::sin(220*t));
            y[i]=float(.12*std::sin(330*t));
        }
        run();
    }
    check(std::abs(a->mic1Strip.frequency()-220)<2 && std::abs(a->mic2Strip.frequency()-330)<2,
          "pitch trackers must follow different singers");
    a->mic1Strip.autoTune=false;
    run();
    check(a->mic1Strip.frequency()==0 && a->mic2Strip.frequency()>320,"independent tune toggles");
    a->mic1Strip.muted=true;
    run();
    check(a->mic1Strip.sleeping() && !a->mic2Strip.sleeping(),"only Mic 2 active");
    a->audioDeviceStopped();
}

static void testRecovery() {
    using namespace karaoke;
    VocalAutoTuneProcessor tuner;
    BeatGlueProcessor glue;
    auto audio=std::make_unique<KaraokeAudio>();
    audio->beatPair=(3<<16)|2;
    audio->mute=false;
    constexpr int n=128;
    float voice[n]{}, beat[n], l[n],r[n];
    const float* input[]{voice,nullptr,beat,beat};
    float* out[]{l,r};
    for(int sr : {48000,44100,48000}) {
        audio->prepare(sr);
        tuner.prepare(sr);
        glue.prepare(sr);
        std::fill_n(beat,n,.12f);
        auto run=[&] {
            audio->audioDeviceIOCallbackWithContext(input,4,out,2,n,{});
            for(auto* channel:out) for(int i=0;i<n;++i)
                check(std::abs(channel[i])<=.891251f,"invalid master output");
        };
        for(int i=0;i<10;++i) run();
        for(float fault : {NAN,INFINITY,-INFINITY,8.01f,-9.f}) {
            check(tuner.process(fault)==0 && tuner.process(.1f)==.1f,"tuner recovery");
            Stereo signal{fault,.1f};
            check(std::isfinite(glue.duck(signal,fault,1)) && signal.left==0,"duck recovery");
            signal.left=fault;
            glue.compress(signal);
            check(signal.left==0 && signal.right>0,"linked compressor isolation");
            signal.left=fault;
            glue.protect(signal);
            voice[32]=beat[73]=fault;
            audio->limiter=fault;
            run();
            voice[32]=0; beat[73]=.12f;
            run();
            check(l[n-1]>.05f && r[n-1]>.05f,"blackout after bad sample");
        }
        input[0]=nullptr;
        audio->audioDeviceError("transient");
        for(int i=0;i<12;++i) run();
        check(l[n-1]>.05f,"lost microphone silenced beat");
        input[0]=voice;
        audio->audioDeviceStopped();
    }
}

static void testKeyWorker() {
    using namespace karaoke;
    auto major=std::make_unique<BeatKeyDetector>();
    auto minor=std::make_unique<BeatKeyDetector>();
    auto intro=std::make_unique<BeatKeyDetector>();
    intro->prepare(48000);
    major->prepare(48000); minor->prepare(44100);
    auto feed=[](BeatKeyDetector& detector,int rate,int start,int root,int third,float cents,float vocal=0) {
        for(int i=start;i<start+rate/10;++i) {
            double x=0;
            for(int step:{0,third,7,12})
                x+=std::sin(2*kPi*440*std::exp2((root+step-69+cents*.01)/12.)*i/rate);
            detector.push(float(.08*x),vocal);
        }
    };
    // Feed more often than the worker wakes so scheduler jitter cannot
    // leave an empty cycle immediately before the assertion.
    for(int n=0;n<60;++n) {
        feed(*major,48000,n*4800,60,4,37);
        feed(*minor,44100,n*4410,57,3,-44);
        // A changing intro including bass fundamentals, not just a static chord.
        constexpr int roots[]{48,53,55,48};
        feed(*intro,48000,n*4800,roots[(n/15)%4],4,24);
        Thread::sleep(100);

    }
    const auto home=intro->key.load();
    std::cout<<"Intro key "<<int(home.root)<<" minor "<<int(home.minor)<<" confidence "<<home.confidence/100.f<<"% offset "<<home.cents<<std::endl;
    check(home.root==0 && !home.minor && home.confidence>=4500,"intro tonic");
    for(auto* d:{major.get(),minor.get()}) {
        auto key=d->key.load();
        std::cout<<"Key "<<int(key.root)<<" minor "<<int(key.minor)<<" confidence "<<key.confidence/100.f<<"%, "<<key.cents<<" cents\n";
        check(std::abs(key.cents-(d==major.get()?37:-44))<4,"detuning compensation");
        check(key.confidence>=4500 && key.root==(d==major.get()?0:9) && key.minor==(d==minor.get()),"FFT key detector");
    }
    for(int n=0;n<10;++n) {
        feed(*major,48000,n*4800,62,3,0,.021f);
        Thread::sleep(100);
    }
    check(major->keyConfidence.load()>=.45f && major->key.load().root==0,"hold key during singing");
    for(int i=0;i<40 && major->keyConfidence.load()>=.45f;++i) Thread::sleep(50);
    check(major->keyConfidence.load()<.45f,"stale beat confidence");
}

int main(int argc, char** argv) {
    if(argc==2 && String(argv[1])=="--preview") {
        ScopedJuceInitialiser_GUI init;
        auto console=std::make_unique<Console>(false);
        auto shot=console->createComponentSnapshot(console->getLocalBounds());
        MemoryOutputStream png;
        check(PNGImageFormat().writeImageToStream(shot,png),"PNG render");
        check(File::getCurrentWorkingDirectory().getChildFile("build/Karaoke.png")
            .replaceWithData(png.getData(),png.getDataSize()),"PNG save");
        return 0;
    }
    if(argc==2 && String(argv[1])=="--probe-recovery") {
        ScopedJuceInitialiser_GUI init;
        auto host=std::make_unique<KaraokeHolder>(false);
        auto& audio=host->audio;
        audio.beatPair=-2;
        auto& manager=host->manager;
        check(manager.initialise(2,2,nullptr,true).isEmpty(),"WASAPI init");
        check(manager.getCurrentAudioDeviceType()=="Windows Audio","expected shared device");
        manager.addAudioCallback(&audio);
        Thread::sleep(800);
        for(int scenario=0;scenario<3;++scenario) {
            if(scenario==0) audio.audioDeviceError("simulated driver error");
            if(scenario==1) audio.preparedRate=audio.preparedRate==48000?44100:48000;
            if(scenario==2) {
                manager.getCurrentAudioDevice()->stop();
                for(int i=0;i<4;++i) host->checkStream();
            }
            host->checkStream();
            const unsigned start=audio.heartbeat.load();
            Thread::sleep(1000);
            check(host->running() && audio.heartbeat.load()>start && audio.mute &&
                  audio.preparedRate==roundToInt(manager.getCurrentAudioDevice()->getCurrentSampleRate()),
                  "WASAPI recovery");
            std::cout<<"Recovered "<<scenario<<": "<<audio.heartbeat.load()-start<<" callbacks"<<std::endl;
        }
        return 0;
    }
    if (argc == 2 && (String(argv[1]) == "--probe-asio" || String(argv[1])=="--probe-shared")) {
        ScopedJuceInitialiser_GUI juceInit;
        auto xml = XmlDocument::parse(File::getSpecialLocation(File::userApplicationDataDirectory)
                                     .getChildFile("VocalPrepKaraoke/audio_settings.xml"));
        const bool asio=String(argv[1])=="--probe-asio";
        if(asio) check(xml && xml->getStringAttribute("deviceType")=="ASIO","No saved ASIO setup");
        LiveDevices manager;
        const auto error=manager.initialise(2,2,asio?xml.get():nullptr,!asio);
        check(error.isEmpty(),error.toRawUTF8());
        auto* device=manager.getCurrentAudioDevice();
        check(device && manager.getCurrentAudioDeviceType()==(asio?"ASIO":"Windows Audio"),"Wrong audio backend");
        auto callback=std::make_unique<KaraokeAudio>();
        auto settings=callback->tuning.load();
        settings.root=0;
        callback->tuning=settings;
        callback->beatPair=-2;
        manager.addAudioCallback(callback.get());
        Thread::sleep(500);
        const int initial=device->getXRunCount();
        const unsigned start=callback->heartbeat;
        Thread::sleep(5000);
        const int end=device->getXRunCount();
        manager.removeAudioCallback(callback.get());
        std::cout<<"Muted loopback probe: "<<callback->heartbeat.load()-start<<" callbacks, xruns "
                 <<initial<<" -> "<<end<<", loopback unavailable "<<callback->systemBeat.unavailable.load()<<std::endl;
        check(callback->heartbeat.load()>start && end==initial,"driver callback interruption");
        const auto rate = device->getCurrentSampleRate();
        const auto in = device->getInputLatencyInSamples(), out = device->getOutputLatencyInSamples();
        std::cout << device->getName() << " @ " << rate << " Hz, buffer "
                  << device->getCurrentBufferSizeSamples() << ", input " << in << ", output "
                  << out << " samples, " << latencyText(rate, in, out) << std::endl;
        manager.closeAudioDevice();
        return 0;
    }
    testRecovery();
    testKeyWorker();
    testMixedCallback();
    testDuet();
    for(int sr:{44100,48000,96000}) { testTuning(sr); testGlue(sr); }
    static_assert(KaraokeAudio::getLatencySamples() == 0);
    check(latencyText(48000, 320, 376) == "14.5 ms I/O", "Driver latency counted incorrectly");
    check(latencyText(48000, 0, 0) == "I/O unavailable", "Missing driver report");
    juce::BigInteger mask;
    mask.setBit(1).setBit(7);
    check(callbackIndex(mask, 1) == 0 && callbackIndex(mask, 7) == 1 && callbackIndex(mask, 4) == -1,
          "Sparse device input mapping failed");
    for (auto wrapper : {"ASIO4ALL v2", "FL Studio ASIO", "Realtek ASIO", "FlexASIO", "Voicemeeter AUX"})
        check(!hardware(wrapper), "Virtual ASIO driver accepted");
    check(hardware("USB Audio ASIO"), "Generic hardware rejected");

    KaraokeAudio saved;
    juce::XmlElement xml("DEVICESETUP");
    xml.setAttribute("preset", 1);
    xml.setAttribute("echoPercent", 100);
    xml.setAttribute("reverbPercent", 50);
    restoreFx(saved, xml);
    check(saved.fx.load().echo == 58 && saved.fx.load().reverb == 34, "Legacy intensity migration failed");
    check(saved.tuning.load().speed==50 && saved.tuning.load().humanize==65,"Ballad migration");
    saved.tuning=karaoke::TuneSettings::preset(2);
    saved.fx = Fx{2, 91, 74};
    saved.mic1Strip.gainDb=-3.5f;
    saved.mic2Strip.muted=true;
    saved.mic2Strip.autoTune=false;
    storeFx(saved, xml);
    KaraokeAudio restored;
    restoreFx(restored, *juce::XmlDocument::parse(xml.toString()));
    check(restored.mic1Strip.gainDb==-3.5f && !restored.mic1Strip.muted && restored.mic1Strip.autoTune &&
          restored.mic2Strip.muted && !restored.mic2Strip.autoTune,"mic states XML");
    const auto fx = restored.fx.load();
    auto t=restored.tuning.load();
    check(!t.enabled && t.glue==35 && t.speed==75 && t.humanize==80,"Acoustic tune XML");
    check(fx.style == 2 && fx.echo == 74 && fx.reverb == 91, "Intensity XML round trip failed");

    for (int rate : {44100, 48000, 96000}) {
        WetDucker duck;
        duck.prepare(rate);
        check(duck.gain(0) == 1, "Silent sidechain attenuated");
        for (int i = 0; i < rate/10; ++i) duck.gain(.1f);
        check(std::abs(linToDb(duck.gain(.1f)) + 2.75) < .01, "Incorrect wet ducking depth");
        for (int i = 0; i < rate; ++i) duck.gain(0);
        check(duck.gain(0) == 1, "Wet bus did not recover");

        constexpr int times[][2] {{210, 235}, {350, 380}, {0, 0}};
        constexpr int levels[] {32, 58, 0}, rooms[] {40, 68, 22};
        for (int style = 0; style < 3; ++style) {
            Space space;
            space.prepare(rate, styles[style], true);
            int first[] {-1, -1};
            for (int i = 0; i < rate/2; ++i) {
                float wet[2] {};
                space.addWet(i == 0 ? 1.f : 0.f, styles[style].echo*.006f, 0, wet);
                for (int c = 0; c < 2; ++c) {
                    if (first[c] < 0 && wet[c] != 0) {
                        first[c] = i;
                        check(std::isfinite(wet[c]), "Invalid filtered echo");
                    }
                }
            }
            for (int c = 0; c < 2; ++c)
                check(first[c] == (style == 2 ? -1 : juce::roundToInt(rate*times[style][c]/1000.)),
                      "Incorrect individual echo tap");
        }

        KaraokeAudio a;
        float left[128]{}, right[128]{}, ignored[128]{}, mic[128]{};
        const float* in[] {ignored, mic};
        float* out[] {left, right};
        auto run = [&] {
            a.audioDeviceIOCallbackWithContext(in, 2, out, 2, 128, {});
            for (auto* data : out)
                for (int i = 0; i < 128; ++i)
                    check(std::abs(data[i]) <= .891251f, "Nonfinite or over ceiling");
        };
        a.mic1Strip.muted=true;
        a.mute = false;
        for (bool enabled : {false, true}) {
            a.breath = enabled;
            a.prepare(rate);
            for (int i = 0; i < rate/256; ++i) run();
            mic[37] = .3f;
            run();
            check(std::all_of(left, left+37, [](float v) { return v == 0; })
                  && left[37] != 0 && left[37] == right[37], "Live vocal impulse delayed");
            mic[37] = 0;
        }
        for (int index : {1, 2, 0}) {
            a.fx = Fx::preset(index);
            run();
            check(a.spaces[index].weight.isSmoothing(), "Preset did not crossfade");
            for (int i = 0; i < 32; ++i) run();
            check(a.spaces[index].weight.getCurrentValue() == 1.f
                  && a.echoMix.getCurrentValue() == levels[index]*.006f
                  && a.roomMix.getCurrentValue() == rooms[index]*.008f, "Live preset sync failed");
        }
        // Compare steady low-level room noise through all gate modes.
        a.fx = Fx{0, 0, 0};
        float energy[3] {};
        for (int mode = 0; mode < 3; ++mode) {
            a.gateMode = mode;
            a.prepare(rate);
            for (int i = 0; i < 128; ++i) mic[i] = .001f * std::sin(2*kPi*i/64);
            for (int i = 0; i < rate/128; ++i) run();
            for (float v : left) energy[mode] += v*v;
        }
        check(energy[0] > 2*energy[1] && energy[1] > 2*energy[2], "Gate suppression failed");
        a.gateMode = 1;
        std::fill_n(mic, 128, 0.f);
        a.mute = true;
        a.bypass = true;
        a.prepare(rate);
        mic[0] = .3f;
        run();
        check(left[0] == 0 && right[0] == 0, "Startup mute failed");
        a.mute = false;
        for (int i = 0; i < 10; ++i) run();
        check(left[0] == mic[0] && right[0] == mic[0], "Dual mono bypass failed");
        for (float db : {-12.f, 12.f, 0.f}) {
            mic[0] = .1f;
            a.levelDb = db;
            for (int i = 0; i < 24; ++i) run();
            check(std::abs(left[0] - .1*dbToLin(db)) < .00001, "Vocal level failed");
        }
        std::fill_n(mic, 128, .3f);
        a.mute = true;
        for (int block = 0; block < 9; ++block) {
            run();
            for (int i = 0; i < 128; ++i) {
                float expected = .3f*std::max(0.f, 1.f - (block*128+i+1)/(.01f*rate));
                check(std::abs(left[i]-expected) < .0001f, "Mute did not ramp over 10 ms");
            }
        }
        std::fill_n(mic, 128, 0.f);
        a.mute = false;
        for (int i = 0; i < 10; ++i) run();
        mic[0] = 3;
        run();
        check(a.limited && left[0] > .89f, "Limiter failed");
        a.bypass = false;
        for (int style = 0; style < 3; ++style) {
            a.fx = Fx{uint8_t(style), 0, styles[style].echo};
            a.prepare(rate);
            mic[0] = 0;
            for (int i = 0; i < 40; ++i) run();
            mic[0] = .5f;
            run();
            check(left[0] != 0 && left[0] == right[0], "Dry signal delayed");
            mic[0] = 0;
            int first = -1;
            for (int block = 1; block < rate/256; ++block) {
                run();
                for (int i = 0; i < 128; ++i)
                    if (first < 0 && std::abs(left[i]-right[i]) > 1.e-6f) first = block*128+i;
            }
            const int expected = style == 2 ? -1 : juce::roundToInt(rate*(style == 0 ? .21 : .35));
            check(first == expected, "Unexpected stereo echo timing");
        }
        a.fx = Fx::preset(2);
        mic[0] = .4f;
        run();
        mic[0] = 0;
        bool stereo = false;
        for (int i = 0; i < rate/256; ++i) {
            run();
            for (int j = 0; j < 128; ++j) stereo |= std::abs(left[j]-right[j]) > 1.e-6f;
        }
        check(stereo, "No stereo room return");
    }
    std::cout << "Karaoke tests passed\n";
}
