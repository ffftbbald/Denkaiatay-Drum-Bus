#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
#include "BinaryData.h"
using namespace juce;
static const StringArray knobIds {"punch","smash","weight","crack","grit","tame","clip","output"};
static const StringArray knobNames {"Punch","Smash","Weight","Crack","Grit","Tame","Clip","Output"};
static const StringArray flavours {"Wolly","Hank","Dandy"};

// Stereo-linked compressor with a high-passed detector
struct Comp {
    float env=0, lp[2]={}, hpA=0, atk=0, rel=0;
    void set(double sr,float aMs,float rMs,float hz){ atk=std::exp(-1000.f/(aMs*(float)sr)); rel=std::exp(-1000.f/(rMs*(float)sr)); hpA=1.f-std::exp(-MathConstants<float>::twoPi*hz/(float)sr); }
    float gain(float l,float r,float thrDb,float ratio){
        float in[2]={l,r}, pk=0;
        for(int c=0;c<2;++c){ lp[c]+=hpA*(in[c]-lp[c]); pk=jmax(pk,std::abs(in[c]-lp[c])); }
        float over=jmax(0.f,Decibels::gainToDecibels(pk,-100.f)-thrDb);
        float target=over*(1.f-1.f/ratio);
        env=target+(target>env?atk:rel)*(env-target);
        return Decibels::decibelsToGain(-env);
    }
};

class Proc : public AudioProcessor {
public:
    AudioProcessorValueTreeState state {*this,nullptr,"DK",layout()};
    std::atomic<float> tameDb{0};
    Proc(): AudioProcessor(BusesProperties().withInput("In",AudioChannelSet::stereo()).withOutput("Out",AudioChannelSet::stereo())) {}
    static AudioProcessorValueTreeState::ParameterLayout layout(){
        AudioProcessorValueTreeState::ParameterLayout p;
        const float def[]={0,.32f,0,0,0,0,0,.5f};
        for(int i=0;i<8;++i) p.add(std::make_unique<AudioParameterFloat>(ParameterID{knobIds[i],1},knobNames[i],NormalisableRange<float>(0,1),def[i]));
        p.add(std::make_unique<AudioParameterChoice>(ParameterID{"flavour",1},"Flavour",flavours,0));
        p.add(std::make_unique<AudioParameterBool>(ParameterID{"match",1},"Level match",true));
        return p;
    }
    float v(const String& id) const { return state.getRawParameterValue(id)->load(); }

    void prepareToPlay(double s,int block) override {
        sr=s; maxBlock=jmax(1,block);
        dsp::ProcessSpec spec{sr,(uint32)maxBlock,2};
        for(auto* f:{&hpf,&weight,&crack,&air}){ f->prepare(spec); *f->state=*dsp::IIR::Coefficients<float>::makeAllPass(sr,1000); f->reset(); }
        for(auto* o:{&osGrit,&osClip}){ o->reset(); o->initProcessing((size_t)maxBlock); }
        bp.prepare(spec); bp.setType(dsp::StateVariableTPTFilterType::bandpass); bp.setCutoffFrequency(5000); bp.setResonance(1); bp.reset();
        punchC={}; smashC={}; tameEnv=0; inPow=outPow=1e-6; matchG=outG=1; zeromem(smashLp,sizeof(smashLp)); zeromem(gritLp,sizeof(gritLp));
        setLatencySamples(roundToInt(osGrit.getLatencyInSamples()+osClip.getLatencyInSamples()));
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& l) const override { return l.getMainInputChannelSet()==AudioChannelSet::stereo() && l.getMainOutputChannelSet()==AudioChannelSet::stereo(); }

    void processBlock(AudioBuffer<float>& buf,MidiBuffer&) override {
        ScopedNoDenormals nd;
        for(int start=0;start<buf.getNumSamples();start+=maxBlock){
            AudioBuffer<float> part(buf.getArrayOfWritePointers(),2,start,jmin(maxBlock,buf.getNumSamples()-start));
            chunk(part);
        }
    }
    void chunk(AudioBuffer<float>& buf){
        const int n=buf.getNumSamples(), fl=(int)v("flavour");
        const float punch=v("punch"),smash=v("smash"),grit=v("grit"),tame=v("tame"),clip=v("clip");
        auto* L=buf.getWritePointer(0); auto* R=buf.getWritePointer(1);
        double in=0; for(int i=0;i<n;++i) in+=L[i]*L[i]+R[i]*R[i];
        dsp::AudioBlock<float> block(buf); dsp::ProcessContextReplacing<float> ctx(block);
        using C=dsp::IIR::ArrayCoefficients<float>;
        *hpf.state=C::makeHighPass(sr, fl==1?35.f:28.f); hpf.process(ctx);

        // Glue, then parallel smash
        punchC.set(sr, 1.f+29.f*punch, fl==1?90.f:150.f, 100);
        smashC.set(sr, 30, 60, 120);
        const float ratio=fl==0?2.f:fl==1?3.f:4.f;
        const float a=1.f-std::exp(-MathConstants<float>::twoPi*100.f/(float)sr);
        for(int i=0;i<n;++i){
            if(punch>0.001f){ float g=punchC.gain(L[i],R[i],-18,ratio)*1.2f; float m=jmin(1.f,punch*20.f); g=1.f+m*(g-1.f); L[i]*=g; R[i]*=g; }
            float g=smashC.gain(L[i],R[i],-30,20)*4.f;
            for(int c=0;c<2;++c){ float& x=c?R[i]:L[i]; float wet=x*g; smashLp[c]+=a*(wet-smashLp[c]); x+=smash*(wet-smashLp[c]); }
        }

        // Tone (flat at zero)
        const float w=v("weight"), k=v("crack");
        *weight.state=C::makePeakFilter(sr, fl==2?80.f:60.f, .8f, Decibels::decibelsToGain(6.f*w));
        *crack.state=C::makePeakFilter(sr, fl==2?4000.f:5500.f, .9f, Decibels::decibelsToGain(5.f*k));
        *air.state=C::makeHighShelf(sr, jmin(12000.f,(float)sr*.4f), .7f, Decibels::decibelsToGain(3.f*k));
        weight.process(ctx); crack.process(ctx); air.process(ctx);

        // Grit: saturate above 250 Hz only, 4x oversampled
        {
            auto up=osGrit.processSamplesUp(block);
            const float b=1.f-std::exp(-MathConstants<float>::twoPi*250.f/(float)(sr*4));
            const float d=1.f+5.f*grit, mix=jmin(1.f,grit*4.f);
            for(size_t c=0;c<2;++c){ auto* x=up.getChannelPointer(c);
                for(size_t i=0;i<up.getNumSamples();++i){ gritLp[c]+=b*(x[i]-gritLp[c]); float hi=x[i]-gritLp[c]; x[i]+=mix*(std::tanh(d*hi)/std::sqrt(d)-hi); } }
            osGrit.processSamplesDown(block);
        }

        // Tame: dynamic cut around 5 kHz
        const float thr=-14.f-20.f*tame, at=std::exp(-1.f/(.002f*(float)sr)), rl=std::exp(-1.f/(.08f*(float)sr));
        float deepest=0;
        for(int i=0;i<n;++i){
            float bl=bp.processSample(0,L[i]), br=bp.processSample(1,R[i]);   // unity at centre when Q = 1
            float pk=jmax(std::abs(bl),std::abs(br));
            tameEnv=pk+(pk>tameEnv?at:rl)*(tameEnv-pk);
            float cut=jlimit(0.f,6.f*tame,Decibels::gainToDecibels(tameEnv,-100.f)-thr);
            float amt=1.f-Decibels::decibelsToGain(-cut);
            L[i]-=amt*bl; R[i]-=amt*br; deepest=jmax(deepest,cut);
        }
        tameDb=deepest;

        // Clip: soft knee, harder for Hank
        {
            auto up=osClip.processSamplesUp(block);
            if(clip>0.001f){
                const float drive=Decibels::decibelsToGain(9.f*clip), knee=fl==1?.9f:fl==2?.6f:.7f, ceil=.97f;
                for(size_t c=0;c<2;++c){ auto* x=up.getChannelPointer(c);
                    for(size_t i=0;i<up.getNumSamples();++i){ float s=x[i]*drive, m=std::abs(s), t=knee*ceil;
                        if(m>t) m=t+(ceil-t)*std::tanh((m-t)/(ceil-t));
                        x[i]=std::copysign(m,s); } }
            }
            osClip.processSamplesDown(block);
        }

        // Slow level match, then output (+/-12 dB)
        double out=0; for(int i=0;i<n;++i) out+=L[i]*L[i]+R[i]*R[i];
        const double sm=std::exp(-n/(sr*1.0));
        if(in/(2*n)>1e-6){ inPow=sm*inPow+(1-sm)*in/(2*n); outPow=sm*outPow+(1-sm)*out/(2*n); }
        const float tg=v("match")>.5f ? jlimit(.25f,4.f,(float)std::sqrt(inPow/jmax(outPow,1e-9))) : 1.f;
        const float og=Decibels::decibelsToGain(24.f*v("output")-12.f);
        const float prev=matchG*outG; matchG+=(tg-matchG)*(float)(1-sm); outG=og;
        buf.applyGainRamp(0,n,prev,matchG*outG);
    }

    AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const String getName() const override { return "Denkaiatay Drum Bus"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const String getProgramName(int) override { return {}; }
    void changeProgramName(int,const String&) override {}
    void getStateInformation(MemoryBlock& d) override { if(auto x=state.copyState().createXml()) copyXmlToBinary(*x,d); }
    void setStateInformation(const void* d,int s) override { if(auto x=getXmlFromBinary(d,s)) state.replaceState(ValueTree::fromXml(*x)); }
private:
    using Filt=dsp::ProcessorDuplicator<dsp::IIR::Filter<float>,dsp::IIR::Coefficients<float>>;
    Filt hpf,weight,crack,air;
    dsp::Oversampling<float> osGrit{2,2,dsp::Oversampling<float>::filterHalfBandFIREquiripple,true,true},
                             osClip{2,2,dsp::Oversampling<float>::filterHalfBandFIREquiripple,true,true};
    dsp::StateVariableTPTFilter<float> bp;
    Comp punchC,smashC;
    double sr=44100,inPow=0,outPow=0; int maxBlock=512;
    float smashLp[2]={},gritLp[2]={},tameEnv=0,matchG=1,outG=1;
};

static const Colour cream(0xffffe9c9), lime(0xffc6ff4a), purple(0xff961c8c), ink(0xff1e0c28);
struct Look : LookAndFeel_V4 {
    Typeface::Ptr face=Typeface::createSystemTypefaceFor(BinaryData::hand_ttf,BinaryData::hand_ttfSize);
    Font getTextButtonFont(TextButton&,int) override { return FontOptions(face).withHeight(32.f); }
    void drawRotarySlider(Graphics& g,int x,int y,int w,int h,float pos,float a0,float a1,Slider&) override {
        auto c=Rectangle<int>(x,y,w,h).toFloat().getCentre(); float r=jmin(w,h)*.5f-12, a=a0+pos*(a1-a0);
        Path track,val; track.addCentredArc(c.x,c.y,r+8,r+8,0,a0,a1,true); val.addCentredArc(c.x,c.y,r+8,r+8,0,a0,a,true);
        g.setColour(Colour(0xff503264)); g.strokePath(track,PathStrokeType(6));
        g.setColour(lime); g.strokePath(val,PathStrokeType(6));
        Path blob; Random rn(w+7); for(int i=0;i<20;++i){ auto p=c.getPointOnCircumference(r+rn.nextFloat()*4-2,i*MathConstants<float>::twoPi/20); if(i) blob.lineTo(p); else blob.startNewSubPath(p); } blob.closeSubPath();
        g.setColour(purple); g.fillPath(blob); g.setColour(cream); g.strokePath(blob,PathStrokeType(2.5f));
        g.drawLine({c,c.getPointOnCircumference(r-7,a)},6);
    }
};

class Editor : public AudioProcessorEditor, Timer {
public:
    Editor(Proc& pr): AudioProcessorEditor(pr), p(pr) {
        setLookAndFeel(&look);
        for(int i=0;i<8;++i){ auto& s=knob[i]; s.setSliderStyle(Slider::RotaryHorizontalVerticalDrag); s.setTextBoxStyle(Slider::NoTextBox,false,0,0);
            s.setPopupDisplayEnabled(true,false,this); addAndMakeVisible(s);
            att[i]=std::make_unique<AudioProcessorValueTreeState::SliderAttachment>(p.state,knobIds[i],s);
            s.textFromValueFunction=[i](double x){ return i==7 ? String(24*x-12,1)+" dB" : String(roundToInt(x*100))+"%"; };
            s.setDoubleClickReturnValue(true,i==7?.5:i==1?.32:0);
            if(i<7) s.setBounds(105+i*154-60,574,120,120); else s.setBounds(1038,415,100,100); }
        for(int i=0;i<3;++i){ auto& b=fl[i]; b.setButtonText(flavours[i]); addAndMakeVisible(b); b.setBounds(68,225+i*62,172,46);
            b.setColour(TextButton::buttonColourId,ink); b.setColour(TextButton::buttonOnColourId,lime);
            b.setColour(TextButton::textColourOnId,ink); b.setColour(TextButton::textColourOffId,cream);
            b.onClick=[this,i]{ auto* q=p.state.getParameter("flavour"); q->beginChangeGesture(); q->setValueNotifyingHost(q->convertTo0to1((float)i)); q->endChangeGesture(); }; }
        match.setButtonText("Level match"); match.setColour(ToggleButton::textColourId,cream); match.setColour(ToggleButton::tickColourId,lime);
        addAndMakeVisible(match); match.setBounds(1025,540,150,30);
        matchAtt=std::make_unique<AudioProcessorValueTreeState::ButtonAttachment>(p.state,"match",match);
        setSize(1200,750); startTimerHz(10); timerCallback();
    }
    ~Editor() override { setLookAndFeel(nullptr); }
    void paint(Graphics& g) override {
        g.drawImageAt(bg,0,0); g.setColour(cream);
        g.setFont(FontOptions(look.face).withHeight(38.f));
        for(int i=0;i<8;++i) g.drawFittedText(knobNames[i], i<7?Rectangle<int>(105+i*154-70,698,140,40):Rectangle<int>(1018,505,140,34), Justification::centred,1);
        g.setColour(cream); g.fillRoundedRectangle(875,155,270,140,34);
        Path t; t.addTriangle(885,255,820,290,910,292); g.fillPath(t);
        g.setColour(ink); g.setFont(FontOptions(look.face).withHeight(36.f)); g.drawFittedText(said,885,165,250,120,Justification::centred,3);
    }
    void paintOverChildren(Graphics&) override {}
private:
    void timerCallback() override {
        for(int i=0;i<3;++i) fl[i].setToggleState((int)p.v("flavour")==i,dontSendNotification);
        String s = p.v("clip")>.75f ? "Your snare is going flat!" : p.v("smash")>.7f ? "That is a LOT of smash."
                 : p.v("grit")>.75f ? "Crunchy. Too crunchy?" : p.tameDb>3 ? "Calm down, china." : "Hit me with a blast beat.";
        if(s!=said){ said=s; repaint(); }
    }
    Proc& p; Look look; String said;
    Image bg=ImageCache::getFromMemory(BinaryData::bg_png,BinaryData::bg_pngSize);
    Slider knob[8]; TextButton fl[3]; ToggleButton match;
    std::unique_ptr<AudioProcessorValueTreeState::SliderAttachment> att[8];
    std::unique_ptr<AudioProcessorValueTreeState::ButtonAttachment> matchAtt;
};
// Labels are drawn in cream
AudioProcessorEditor* Proc::createEditor(){ return new Editor(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter(){ return new Proc(); }
