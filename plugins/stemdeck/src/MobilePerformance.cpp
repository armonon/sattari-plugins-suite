#include "MobilePerformance.h"
#include "MainPluginProcessor.h"
#include "MobileAudioSession.h"
#include "MobileDesignTokens.h"
#include "MobileLibrary.h"
#include "SamplerBody.h"
#include "WaveformDisplay.h"
#include <array>
#include <map>
#include <set>

namespace m = stemdeck::mobile;
namespace
{
juce::String deckPrefix (int index)
{ return "deck" + juce::String::charToString ((juce::juce_wchar) ('A' + index)); }
float readParameter (MainPluginProcessor& processor, const juce::String& id)
{
    if (auto* p = processor.parameters().getRawParameterValue (id)) return p->load();
    return 0.0f;
}
void writeParameter (MainPluginProcessor& processor, const juce::String& id, float value)
{
    if (auto* p = processor.parameters().getParameter (id))
    {
        p->beginChangeGesture(); p->setValueNotifyingHost (p->convertTo0to1 (value)); p->endChangeGesture();
    }
}

class TextRow final : public juce::Component
{
public:
    juce::String value;
    bool heading = false, good = true;
    void paint (juce::Graphics& g) override
    {
        g.setColour (! good ? m::danger : heading ? m::text : m::muted); g.setFont (m::font (heading ? 18.0f : 13.0f, heading));
        g.drawFittedText (value, getLocalBounds().reduced (2, 4), juce::Justification::centredLeft, heading ? 1 : juce::jmax(1,getHeight()/17));
    }
};
class ControlRow final : public juce::Component
{
public:
    juce::Slider slider;
    double shownScale = 1.0;      // a 0 to 1 control can read in per cent
    juce::String title, suffix;
    std::function<double()> read;
    std::function<void(double)> write;
    int decimals = 1;
    ControlRow (juce::String name, double lo, double hi, double step, double reset,
                std::function<double()> getter, std::function<void(double)> setter, juce::String unit)
        : title (std::move (name)), suffix (std::move (unit)), read (std::move (getter)), write (std::move (setter))
    {
        slider.setName (title); slider.setTitle (title); slider.setRange (lo, hi, step);
        slider.setSliderStyle (juce::Slider::LinearHorizontal); slider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        slider.setViewportIgnoreDragFlag (true); slider.setDoubleClickReturnValue (true, reset);
        slider.onValueChange = [this] { if (write) write (slider.getValue()); repaint(); };
        addAndMakeVisible (slider); refresh();
    }
    void refresh()
    {
        if (read && ! slider.isMouseButtonDown()) slider.setValue (read(), juce::dontSendNotification);
        repaint();
    }
    void resized() override { slider.setBounds (getLocalBounds().withTrimmedTop (23)); }
    void paint (juce::Graphics& g) override
    {
        auto row = getLocalBounds().toFloat().withHeight (24);
        auto number = row.removeFromRight (88);
        m::label (g, title, row, 13, m::muted);
        m::label (g, juce::String (slider.getValue() * shownScale, decimals) + suffix, number, 13, m::text, false, juce::Justification::centredRight);
    }
};
class ButtonRow final : public juce::Component
{
public:
    std::vector<std::unique_ptr<m::TouchButton>> buttons;
    m::TouchButton& add (juce::String title, std::function<void()> callback)
    {
        auto button = std::make_unique<m::TouchButton> (title); button->setTitle (title); button->setTooltip (title); button->onClick = std::move (callback);
        auto& ref = *button; addAndMakeVisible (ref); buttons.push_back (std::move (button)); return ref;
    }
    void resized() override
    {
        const int count = (int) buttons.size(); if (count == 0) return;
        const int gap = count>4?4:6, width = (getWidth() - (count - 1) * gap) / count;
        for (int i = 0; i < count; ++i) buttons[(size_t) i]->setBounds (i * (width + gap), 0, width, getHeight());
    }
};
class ChoiceRow final : public juce::Component
{
public:
    juce::ComboBox choice;
    juce::String title;
    explicit ChoiceRow (juce::String name) : title (std::move (name))
    { choice.setTitle (title); addAndMakeVisible (choice); }
    void resized() override { choice.setBounds (getLocalBounds().withTrimmedTop (22)); }
    void paint (juce::Graphics& g) override { m::label (g, title, getLocalBounds().toFloat().withHeight (22), 13, m::muted); }
};
class MasterXY final : public juce::Component
{
public:
    explicit MasterXY (MainPluginProcessor& p) : processor (p)
    { setViewportIgnoreDragFlag (true); setTitle ("Master effects. Horizontal filter, vertical space and echo."); }
    ~MasterXY() override { endGesture(); }
    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat().reduced (2); m::card (g, r);
        auto pad = r.reduced (16, 28);
        g.setColour (m::line);
        for (int i=1;i<4;++i) { float x=pad.getX()+pad.getWidth()*i/4, y=pad.getY()+pad.getHeight()*i/4; g.drawVerticalLine((int)x,pad.getY(),pad.getBottom()); g.drawHorizontalLine((int)y,pad.getX(),pad.getRight()); }
        const auto x = pad.getX() + readParameter (processor,"masterFxX") * pad.getWidth();
        const auto y = pad.getBottom() - readParameter (processor,"masterFxY") * pad.getHeight();
        g.setColour (m::ink.withAlpha (.15f)); g.fillEllipse (x-18,y-18,36,36);
        g.setColour (m::ink); g.fillEllipse (x-8,y-8,16,16);
        m::label(g,"Up: more space and echo",r.withHeight(24),12,m::muted,false,juce::Justification::centred);
        m::label(g,"Left: cut lows      Right: cut highs",r.withY(r.getBottom()-24).withHeight(24),12,m::muted,false,juce::Justification::centred);
    }
    void mouseDown (const juce::MouseEvent& e) override
    {
        for (auto id : {"masterFxX","masterFxY"}) if(auto* p=processor.parameters().getParameter(id)) p->beginChangeGesture();
        dragging=true; update(e);
    }
    void mouseDrag (const juce::MouseEvent& e) override { update(e); }
    void mouseUp (const juce::MouseEvent&) override { endGesture(); }
private:
    void endGesture() { if(dragging) { for(auto id:{"masterFxX","masterFxY"}) if(auto* p=processor.parameters().getParameter(id))p->endChangeGesture(); dragging=false; } }
    void update (const juce::MouseEvent& e)
    {
        auto r=getLocalBounds().toFloat().reduced(18,30);
        const float x=juce::jlimit(0.f,1.f,(e.position.x-r.getX())/juce::jmax(1.f,r.getWidth()));
        const float y=juce::jlimit(0.f,1.f,(r.getBottom()-e.position.y)/juce::jmax(1.f,r.getHeight()));
        if(auto* p=processor.parameters().getParameter("masterFxX"))p->setValueNotifyingHost(x);
        if(auto* p=processor.parameters().getParameter("masterFxY"))p->setValueNotifyingHost(y);
        repaint();
    }
    MainPluginProcessor& processor;
    bool dragging=false;
};
}

struct MobilePerformancePanel::Impl final : juce::Component, private juce::Timer
{
    enum class Page { deck, voice, instrument, pads, master, device };
    MobilePerformancePanel& owner;
    MainPluginProcessor& processor;
    m::LookAndFeel look;
    juce::Viewport viewport;
    juce::Component content;
    juce::Viewport navigation;
    juce::Component navigationContent;
    std::vector<std::unique_ptr<m::TouchButton>> navigationButtons;
    std::map<juce::String,juce::Component*> anchors;
    juce::String selectedSection;
    m::TouchButton close {"",m::Icon::close};
    juce::String title, status;
    struct Section { std::unique_ptr<juce::Component> item; int height; };
    std::vector<Section> sections;
    std::vector<std::function<void()>> refreshers;
    juce::AudioFormatManager formats;
    juce::AudioThumbnailCache cache { 16 };
    WaveformDisplay* waveform=nullptr;
    TextRow *waveNote=nullptr, *syncNote=nullptr, *voiceNote=nullptr, *padNote=nullptr, *masterNote=nullptr, *loopNote=nullptr;
    std::array<juce::String,5> wavePaths;
    std::unique_ptr<MobileLibraryStore> fallbackImports;
    MobileLibraryStore* library=nullptr;
    std::unique_ptr<juce::FileChooser> chooser;
    int deck=0, channel=-1, cueMode=0, selectedPad=0, ticks=0, selectedScene=0, sceneQuantum=4, octave=4;
    std::set<int> heldNotes;
    double pendingLoopIn=0, loopBeats=4;
    float waveZoom=1;
    Page page=Page::deck;
    bool rolling=false, sceneStore=false, forceRefresh=false, embedded=false;
    MainPluginProcessor::StemReadiness readiness;

    Impl (MobilePerformancePanel& o, MainPluginProcessor& p) : owner(o),processor(p)
    {
        setLookAndFeel (&look); formats.registerBasicFormats();
        addAndMakeVisible (close); close.setTitle("Close performance tools");
        close.onClick=[this]{releaseRoll();if(owner.onClose)owner.onClose();};
        addAndMakeVisible(viewport);viewport.setViewedComponent(&content,false);viewport.setScrollBarsShown(true,false);
        viewport.setScrollBarThickness(3);
        viewport.setScrollOnDragMode(juce::Viewport::ScrollOnDragMode::nonHover);
        addAndMakeVisible(navigation);navigation.setViewedComponent(&navigationContent,false);navigation.setScrollBarsShown(false,false);
        navigation.setScrollOnDragMode(juce::Viewport::ScrollOnDragMode::nonHover);
        startTimerHz(12);
    }
    ~Impl() override { stopTimer();releaseRoll();releaseKeys();viewport.setViewedComponent(nullptr,false);navigation.setViewedComponent(nullptr,false);sections.clear();setLookAndFeel(nullptr); }
    InputBody* input() const { return dynamic_cast<InputBody*>(processor.getChannelBody(channel)); }
    void releaseRoll() { if(rolling){processor.endDeckLoopRoll(deck);rolling=false;} }
    void note(juce::String value){status=std::move(value);resized();repaint();}
    void releaseKeys(){for(int note:heldNotes)processor.queueChannelMidi(channel,juce::MidiMessage::noteOff(1,note));heldNotes.clear();}
    template<class T> T& add(std::unique_ptr<T> item,int height)
    { auto& ref=*item;content.addAndMakeVisible(ref);sections.push_back({std::move(item),height});return ref; }
    TextRow& text(juce::String value,int height=40,bool heading=false)
    { auto item=std::make_unique<TextRow>();item->value=std::move(value);item->heading=heading;return add(std::move(item),height); }
    ButtonRow& buttons(int height=46){return add(std::make_unique<ButtonRow>(),height);}
    void heading(juce::String value,juce::String key={}){if(key.isEmpty())key=value;anchors[key.toLowerCase()]=&text(std::move(value),38,true);}
    ControlRow& control(juce::String name,double lo,double hi,double step,double reset,std::function<double()> get,std::function<void(double)> set,juce::String unit={})
    {
        auto& row=add(std::make_unique<ControlRow>(std::move(name),lo,hi,step,reset,std::move(get),std::move(set),std::move(unit)),70);
        refreshers.push_back([&row]{row.refresh();});return row;
    }
    ControlRow& parameter(juce::String name,juce::String id,juce::String unit={},double reset=0)
    {
        auto* p=processor.parameters().getParameter(id);jassert(p!=nullptr);
        const auto range=p!=nullptr?p->getNormalisableRange():juce::NormalisableRange<float>(0,1);
        return control(std::move(name),range.start,range.end,range.interval,reset,
            [this,id]{return (double)readParameter(processor,id);},[this,id](double v){writeParameter(processor,id,(float)v);},std::move(unit));
    }
    m::TouchButton& toggle(ButtonRow& row,juce::String name,std::function<bool()> get,std::function<void(bool)> set)
    {
        auto& b=row.add(std::move(name),[get,set]{set(!get());});
        refreshers.push_back([&b,get]{b.setToggleState(get(),juce::dontSendNotification);});return b;
    }
    void parameterToggle(ButtonRow& row,juce::String name,juce::String id)
    {toggle(row,std::move(name),[this,id]{return readParameter(processor,id)>.5f;},[this,id](bool v){writeParameter(processor,id,v?1.f:0.f);});}
    ChoiceRow& choice(juce::String name,juce::StringArray options,std::function<int()> get,std::function<void(int)> set)
    {
        auto& row=add(std::make_unique<ChoiceRow>(std::move(name)),68);row.choice.addItemList(options,1);
        row.choice.setSelectedId(get()+1,juce::dontSendNotification);
        row.choice.onChange=[&row,set]{set(row.choice.getSelectedId()-1);};
        refreshers.push_back([&row,get]{if(!row.choice.isPopupActive())row.choice.setSelectedId(get()+1,juce::dontSendNotification);});return row;
    }
    void parameterChoice(juce::String name,juce::String id)
    {
        if(auto* p=dynamic_cast<juce::AudioParameterChoice*>(processor.parameters().getParameter(id)))
            choice(std::move(name),p->choices,[this,id]{return (int)readParameter(processor,id);},[this,id](int v){writeParameter(processor,id,(float)v);});
    }
    void begin(Page next,juce::String name)
    {
        releaseRoll();releaseKeys();page=next;title=std::move(name);refreshers.clear();anchors.clear();selectedSection.clear();navigationButtons.clear();sections.clear();waveform=nullptr;
        waveNote=syncNote=voiceNote=padNote=masterNote=loopNote=nullptr;wavePaths.fill({});status.clear();viewport.setViewPosition(0,0);
    }
    void finish()
    {
        const juce::StringArray categories=page==Page::deck?juce::StringArray{"Wave","Cues","Loop","Level","EQ","FX","Stems","Tempo","Grid","Routing"}
            :page==Page::voice?juce::StringArray{"Input","Tone","FX","Comp","Routing"}
            :page==Page::instrument?juce::StringArray{"Play","Sound","Routing"}
            :page==Page::pads?juce::StringArray{"Samples","XY","Scenes","Loop","Snapshots"}
            :page==Page::master?juce::StringArray{"Level","Monitor","FX","Mastering"}:juce::StringArray{};
        for(const auto& category:categories)
        {
            if(anchors.count(category.toLowerCase())==0)continue;
            auto button=std::make_unique<m::TouchButton>(category);button->segment=true;
            button->onClick=[this,category]{reveal(category);};navigationContent.addAndMakeVisible(*button);navigationButtons.push_back(std::move(button));
        }
        navigation.setViewPosition(0,0);
        if(!navigationButtons.empty())selectedSection=navigationButtons.front()->caption.toLowerCase();
        reveal(selectedSection);resized();forceRefresh=true;timerCallback();
    }
    void reveal(const juce::String& key)
    {
        auto found=anchors.find(key.toLowerCase());if(found==anchors.end())return;
        releaseRoll();releaseKeys();selectedSection=key.toLowerCase();viewport.setViewPosition(0,0);resized();
        for(auto& button:navigationButtons)button->setToggleState(button->caption.equalsIgnoreCase(key),juce::dontSendNotification);
        for(auto& button:navigationButtons)if(button->getToggleState())
            navigation.setViewPosition(juce::jmax(0,button->getX()-12),0);
    }
    double beatSeconds() const {return 60.0/juce::jmax(40.f,readParameter(processor,deckPrefix(deck)+"Bpm"));}
    void makeLoop(double beats)
    {
        const auto length=processor.getDeckTotalSeconds(deck);if(length<=0)return;
        loopBeats=juce::jlimit(.125,64.0,beats);
        double start=processor.isDeckLoopActive(deck)?processor.getDeckLoopInSeconds(deck):processor.getDeckPlayheadSeconds(deck);
        const double seconds=loopBeats*beatSeconds();start=juce::jlimit(0.0,juce::jmax(0.0,length-seconds),start);
        processor.setDeckLoopSeconds(deck,start,juce::jmin(length,start+seconds));processor.setDeckLoopActive(deck,true);
    }
    void buildDeck(int index)
    {
        begin(Page::deck,"Channel "+juce::String::charToString((juce::juce_wchar)('A'+index))+" tools");deck=juce::jlimit(0,MainPluginProcessor::numDecks-1,index);
        const auto prefix=deckPrefix(deck);readiness=processor.getDeckStemReadiness(deck);
        pendingLoopIn=juce::jmax(0.0,processor.getDeckLoopInSeconds(deck));
        const double existingLoop=processor.getDeckLoopOutSeconds(deck)-pendingLoopIn;
        loopBeats=existingLoop>0?existingLoop/beatSeconds():4;
        waveform=&add(std::make_unique<WaveformDisplay>(formats,cache,"Channel "+juce::String::charToString((juce::juce_wchar)('A'+deck))),184);waveform->setViewportIgnoreDragFlag(true);waveform->setDemoWaveform(false);
        anchors["wave"]=waveform;
        waveform->setOnBrowseRequest([this]{importAudioTarget(deck,false);});
        waveform->setOnFileDropped([this](const juce::File& file){importAudioURL(juce::URL(file),deck,false);});
        waveform->setOnSeekRequest([this](double s){processor.seekDeckSeconds(deck,s);});waveNote=&text({},36);
        auto& transport=buttons();parameterToggle(transport,"Play / pause",prefix+"Play");transport.add("Start",[this]{processor.rewindDeck(deck);});
        auto& zoom=buttons();zoom.add("Zoom -",[this]{waveZoom=juce::jmax(1.f,waveZoom/2);});zoom.add("Zoom +",[this]{waveZoom=juce::jmin(16.f,waveZoom*2);});
        heading("Hot cues","Cues");
        auto& modes=buttons();for(int i=0;i<3;++i){const char* labels[]={"Play","Save","Clear"};auto& b=modes.add(labels[i],[this,i]{cueMode=i;});refreshers.push_back([this,i,&b]{b.setToggleState(cueMode==i,juce::dontSendNotification);});}
        for(int row=0;row<2;++row){auto& cues=buttons(52);for(int col=0;col<4;++col){int cue=row*4+col;auto& b=cues.add(juce::String(cue+1),[this,cue]{if(cueMode==1)processor.setHotCue(deck,cue,processor.getDeckPlayheadSeconds(deck));else if(cueMode==2)processor.clearHotCue(deck,cue);else if(processor.getHotCue(deck,cue)>=0)processor.jumpToHotCue(deck,cue);else note("Choose Save, then tap a cue to remember this position.");});b.accent=m::ink;refreshers.push_back([this,cue,&b]{b.setToggleState(processor.getHotCue(deck,cue)>=0,juce::dontSendNotification);b.setEnabled(readiness.sourcePlayable);});}}
        heading("Loops and beat jumps","Loop");
        auto& loop=buttons();loop.add("Set in",[this]{pendingLoopIn=processor.getDeckPlayheadSeconds(deck);note("Loop start set at "+m::time(pendingLoopIn));});loop.add("Set out",[this]{double out=processor.getDeckPlayheadSeconds(deck);if(out>pendingLoopIn+.02){processor.setDeckLoopSeconds(deck,pendingLoopIn,out);processor.setDeckLoopActive(deck,true);loopBeats=(out-pendingLoopIn)/beatSeconds();}else note("Loop end must be after its start.");});
        auto& active=buttons();toggle(active,"Loop",[this]{return processor.isDeckLoopActive(deck);},[this](bool on){if(on&&processor.getDeckLoopOutSeconds(deck)<=processor.getDeckLoopInSeconds(deck))makeLoop(loopBeats);else processor.setDeckLoopActive(deck,on);});active.add("Clear",[this]{processor.clearDeckLoop(deck);});
        auto& lengths=buttons();for(double beats:{1.0,2.0,4.0,8.0})lengths.add(juce::String((int)beats)+(beats==1?" beat":" beats"),[this,beats]{makeLoop(beats);});
        auto& scale=buttons();scale.add("Half",[this]{makeLoop(loopBeats/2);});scale.add("Double",[this]{makeLoop(loopBeats*2);});
        auto& jumps=buttons();jumps.add("-4 beats",[this]{processor.beatJumpDeck(deck,-1);});jumps.add("+4 beats",[this]{processor.beatJumpDeck(deck,1);});
        auto& rolls=buttons();for(double beats:{.25,1.0,4.0}){auto& b=rolls.add("Roll "+(beats<1?juce::String("1/4"):juce::String((int)beats)),[]{});b.setViewportIgnoreDragFlag(true);b.onStateChange=[this,beats,&b]{if(b.isDown()&&!rolling){processor.beginDeckLoopRoll(deck,beats*beatSeconds());rolling=true;}else if(!b.isDown())releaseRoll();};}
        text("Hold a Roll pad. Release to return to the running track.",36);
        heading("Channel level","Level");parameter("Trim",prefix+"Volume"," dB");auto& fader=parameter("Channel level",prefix+"Fader","%",1);fader.shownScale=100;fader.decimals=0;
        heading("Channel tone","EQ");
        parameter("Low",prefix+"Low"," dB");parameter("Mid",prefix+"Mid"," dB");parameter("High",prefix+"High"," dB");
        heading("Filter, echo and reverb","FX");
        parameter("Filter",prefix+"Filter");parameter("Reverb",prefix+"RevMix");parameter("Echo",prefix+"EchoMix");
        heading("Stems");auto& stemActions=buttons();auto& prepare=stemActions.add("Prepare stems",[this]{processor.requestDeckAiStemsAsync(deck);});refreshers.push_back([this,&prepare]{prepare.setEnabled(readiness.canPrepare);});stemActions.add("Restore mix",[this,prefix]{for(int i=0;i<4;++i){processor.setStemMutedDispatched(deck,i,false);processor.setStemSoloedDispatched(deck,i,false);writeParameter(processor,prefix+"Stem"+DeckPlayer::stemLaneId(i+1)+"Gain",100);}});
        for(int lane:{4,1,2,3})
        {
            const int stem=lane-1;const auto id=prefix+"Stem"+DeckPlayer::stemLaneId(lane);
            auto& gain=parameter((lane==3?juce::String("Other"):DeckPlayer::stemLaneLabel(lane))+" level",id+"Gain","%",100);gain.decimals=0;gain.slider.setColour(juce::Slider::trackColourId,m::stemFill(lane%4));
            refreshers.push_back([this,&gain]{gain.setEnabled(readiness.controlsReady||!readiness.hasStemAudio);});
            auto& row=buttons();auto& mute=toggle(row,"Mute",[this,stem]{return processor.isStemMuted(deck,stem);},[this,stem](bool on){processor.setStemMutedDispatched(deck,stem,on);});auto& solo=toggle(row,"Solo",[this,stem]{return processor.isStemSoloed(deck,stem);},[this,stem](bool on){processor.setStemSoloedDispatched(deck,stem,on);});
            refreshers.push_back([this,stem,&mute,&solo]{mute.setEnabled(readiness.controlsReady||!readiness.hasStemAudio||processor.isStemMuted(deck,stem));solo.setEnabled(readiness.controlsReady||!readiness.hasStemAudio||processor.isStemSoloed(deck,stem));});
        }
        heading("Tempo and key","Tempo");parameter("Project tempo","masterBpm"," BPM",120);parameter("Track tempo",prefix+"Bpm"," BPM",120);parameter("Pitch",prefix+"Pitch"," st");
        auto& sync=buttons();parameterToggle(sync,"Key lock",prefix+"KeyLock");parameterToggle(sync,"Project sync",prefix+"Sync");
        auto& lead=buttons();lead.add("Use as leader",[this]{if(processor.matchDecksToLeader(deck,1)){writeParameter(processor,"beatSync",1);note("Other loaded channels now follow this channel.");}else note("Load this channel before matching tempo.");});lead.add("Tap tempo",[this]{processor.tapTempo();});
        parameterChoice("Sync method",prefix+"SyncMode");parameterChoice("Tempo interpretation",prefix+"TempoInterpretation");parameterChoice("Match key",prefix+"KeyTarget");
        syncNote=&text({},54);heading("Beat grid","Grid");
        auto& gridOffset=parameter("Grid offset",prefix+"BeatOffset"," beats");auto& downbeat=parameter("Downbeat",prefix+"Downbeat"," beats");
        gridOffset.slider.onDragStart=[this]{processor.beginDeckBeatGridEdit(deck,"Move phone beat grid");};
        downbeat.slider.onDragStart=[this]{processor.beginDeckBeatGridEdit(deck,"Change phone downbeat");};
        auto& markers=buttons();markers.add("Add anchor",[this]{processor.beginDeckBeatGridEdit(deck,"Add phone warp anchor");processor.addDeckUserWarpMarker(deck,processor.getDeckPlayheadSeconds(deck));});markers.add("Clear anchors",[this]{processor.beginDeckBeatGridEdit(deck,"Clear phone warp anchors");processor.clearDeckUserWarpMarkers(deck);});
        auto& undo=buttons();undo.add("Undo grid",[this]{processor.undoDeckBeatGridEdit();});undo.add("Redo grid",[this]{processor.redoDeckBeatGridEdit();});
        auto& dj=buttons();dj.add("Intro end here",[this]{processor.setIntroEnd(deck,processor.getDeckPlayheadSeconds(deck));});dj.add("Outro here",[this]{processor.setOutroStart(deck,processor.getDeckPlayheadSeconds(deck));});
        heading("Output and sends","Routing");for(int i=0;i<processor.getNumChannels();++i)if(processor.getChannelSlot(i)==deck){buildRouting(i);break;}
        finish();
    }
    void requestInput(std::function<void()> action)
    {
        juce::Component::SafePointer<Impl> safe(this);
        MobileAudioSession::requestMicrophone([safe,action=std::move(action)](bool allowed){if(safe){if(allowed)action();else safe->note("Microphone access is unavailable. Check system permissions and the audio route.");}});
    }
    void buildVoice(int index)
    {
        begin(Page::voice,"Voice and input");channel=index;
        if(input()==nullptr){text("Choose a microphone input channel first.",60);finish();return;}
        voiceNote=&text({},64);anchors["input"]=voiceNote;
        auto& states=buttons();toggle(states,"Monitor",[this]{return input()!=nullptr&&input()->isMonitorEnabled();},[this](bool on){if(on)requestInput([this]{processor.setInputMonitorDispatched(channel,true);});else processor.setInputMonitorDispatched(channel,false);});
        toggle(states,"Record arm",[this]{return input()!=nullptr&&input()->isRecordArmed();},[this](bool on){if(on)requestInput([this]{processor.setInputArmedDispatched(channel,true);});else processor.setInputArmedDispatched(channel,false);});
        auto& latency=buttons();toggle(latency,"Low latency",[this]{return input()!=nullptr&&input()->bypassChannelLatency();},[this](bool on){processor.setInputLowLatencyDispatched(channel,on);});
        text("Low latency bypasses this input's EQ, effects and channel delay. Device and master latency still apply.",56);
        control("Input gain",0,3,.01,1,[this]{return input()?input()->getInputGain():1;},[this](double v){processor.setInputGainDispatched(channel,(float)v);},"x");
        juce::StringArray sources{"Auto / stereo"};for(int i=0;i<processor.getTotalNumInputChannels();++i)sources.add("Mono input "+juce::String(i+1));
        auto& source=choice("Microphone or line input",sources,[this]{return input()?input()->getSourceChannel()+1:0;},[this](int v){if(!processor.isMasterRecording())processor.setInputSourceDispatched(channel,v-1);});
        refreshers.push_back([this,&source]{source.setEnabled(!processor.isMasterRecording());});
        auto& routes=buttons();auto& device=routes.add("Audio device + buffer",[this]{if(processor.isMasterRecording()){note("Finish recording before changing the audio device.");return;}juce::Component::SafePointer<Impl> safe(this);juce::MessageManager::callAsync([safe]{if(safe)safe->buildDevice();});});
        refreshers.push_back([this,&device]{device.setEnabled(!processor.isMasterRecording());});
        heading("Voice tone","Tone");
        auto& lowCut=buttons();auto& lowCutButton=toggle(lowCut,"Low cut / 80 Hz",[this]{return input()!=nullptr&&std::abs(input()->getFilter()-.5213675f)<.001f;},[this](bool on){processor.setInputFilterDispatched(channel,on?.5213675f:.5f);});
        refreshers.push_back([this,&lowCutButton]{lowCutButton.setEnabled(input()!=nullptr&&!input()->bypassChannelLatency());});
        for(int band=0;band<3;++band){const char* names[]={"Low","Mid","High"};auto& row=control(names[band],-24,stemdeck::gainscale::kMaxDb,.1,0,[this,band]{auto* i=input();return i?(band==0?i->getLowDb():band==1?i->getMidDb():i->getHighDb()):0;},[this,band](double v){processor.setInputEqDispatched(channel,band,(float)v);}," dB");refreshers.push_back([this,&row]{row.setEnabled(input()!=nullptr&&!input()->bypassChannelLatency());});}
        auto& filter=control("Filter",0,1,.005,.5,[this]{return input()?input()->getFilter():.5f;},[this](double v){processor.setInputFilterDispatched(channel,(float)v);});
        heading("Space + echo","FX");
        auto& reverb=control("Reverb",0,1,.005,0,[this]{return input()?input()->getReverbMix():0;},[this](double v){processor.setInputReverbDispatched(channel,(float)v);});
        auto& echo=control("Echo",0,1,.005,0,[this]{return input()?input()->getEchoMix():0;},[this](double v){processor.setInputEchoDispatched(channel,(float)v);});
        refreshers.push_back([this,&filter,&reverb,&echo]{bool enabled=input()!=nullptr&&!input()->bypassChannelLatency();filter.setEnabled(enabled);reverb.setEnabled(enabled);echo.setEnabled(enabled);});
        heading("Compressor","Comp");text("Ratio 1:1 is bypass. Higher ratios reduce peaks above the threshold.",40);
        for(int c=0;c<4;++c)
        {
            const char* names[]={"Threshold","Ratio","Attack","Release"};const double lows[]={-60,1,.1,5},highs[]={0,20,100,500},defaults[]={-18,1,5,100};
            auto& row=control(names[c],lows[c],highs[c],.1,defaults[c],[this,c]{auto* i=input();return i?(c==0?i->getCompThreshold():c==1?i->getCompRatio():c==2?i->getCompAttack():i->getCompRelease()):0;},[this,c](double v){processor.setInputCompressorDispatched(channel,c,(float)v);},c==0?" dB":c==1?":1":" ms");
            refreshers.push_back([this,&row]{row.setEnabled(input()!=nullptr&&!input()->bypassChannelLatency());});
        }
        text("Effects reach the monitored mix and printed input channel. The dry microphone safety recording stays separate.",56);
        auto& reset=buttons();reset.add("Reset voice effects",[this]{for(int b=0;b<3;++b)processor.setInputEqDispatched(channel,b,0);processor.setInputFilterDispatched(channel,.5f);processor.setInputReverbDispatched(channel,0);processor.setInputEchoDispatched(channel,0);for(int c=0;c<4;++c)processor.setInputCompressorDispatched(channel,c,std::array<float,4>{-18,1,5,100}[(size_t)c]);});
        heading("Output and sends","Routing");buildRouting(channel);
        finish();
    }
    void buildDevice()
    {
        if(processor.isMasterRecording())return;const bool master=page==Page::master;begin(Page::device,"Audio setup");
        auto& back=buttons();back.add(master?"Back to master":"Back to voice",[this,master]{juce::Component::SafePointer<Impl> safe(this);juce::MessageManager::callAsync([safe,master]{if(safe){if(master)safe->buildMaster();else safe->buildVoice(safe->channel);}});});
        if(auto* manager=MobileAudioSession::getDeviceManager())
        {
            auto selector=std::make_unique<juce::AudioDeviceSelectorComponent>(*manager,0,32,0,4,true,true,false,false);
            selector->setItemHeight(44);add(std::move(selector),640);
        }
        else text("Audio devices are managed by the host in this build.",60);
        finish();
    }
    void buildInstrument(int index)
    {
        begin(Page::instrument,"Instrument");channel=index;
        if(channel<0||channel>=processor.getNumChannels()){text("Choose an instrument channel first.");finish();return;}
        const bool sampler=processor.getChannelType(channel)==ChannelType::sampler;
        title=sampler?"Sampler":"Instrument";
        auto& description=text(sampler?"Load a sample, then play it chromatically.":"Touch the keys, or connect a MIDI keyboard.",40);anchors["play"]=&description;
        if(sampler)refreshers.push_back([this,&description]{const auto path=processor.getSamplerPath(channel);const auto state=processor.getSamplerLoadStatus(channel);description.value=(path.isEmpty()?"Choose a sample to begin.":juce::File(path).getFileNameWithoutExtension())+(state.isEmpty()?juce::String{}:"\n"+state);description.repaint();});
        for(int row=0;row<2;++row)
        {
            auto& keys=buttons(56);
            for(int col=0;col<6;++col)
            {
                const int semitone=row*6+col;auto& key=keys.add({},[]{});key.setViewportIgnoreDragFlag(true);const bool black=juce::MidiMessage::isMidiNoteBlack(semitone);key.accent=m::ink;key.filled=black;
                key.onStateChange=[this,semitone,&key]{const int noteNumber=juce::jlimit(0,127,12*(octave+1)+semitone);if(key.isDown()&&heldNotes.count(noteNumber)==0){if(processor.queueChannelMidi(channel,juce::MidiMessage::noteOn(1,noteNumber,(juce::uint8)105)))heldNotes.insert(noteNumber);}else if(!key.isDown()&&heldNotes.erase(noteNumber)>0)processor.queueChannelMidi(channel,juce::MidiMessage::noteOff(1,noteNumber));};
                refreshers.push_back([this,semitone,&key]{const auto name=juce::MidiMessage::getMidiNoteName(12*(octave+1)+semitone,true,true,4);if(key.caption!=name)key.setCaption(name);});
            }
        }
        auto& octaves=buttons();octaves.add("Octave -",[this]{releaseKeys();octave=juce::jmax(0,octave-1);});octaves.add("Octave +",[this]{releaseKeys();octave=juce::jmin(8,octave+1);});octaves.add("All notes off",[this]{releaseKeys();processor.queueChannelMidi(channel,juce::MidiMessage::allNotesOff(1));});
        heading("Sound");
        if(sampler)
        {
            auto& load=buttons();auto& loadButton=load.add("Load sample from Files",[this]{importSampler();});
            refreshers.push_back([this,&loadButton]{loadButton.setEnabled(!processor.isMasterRecording());});
            auto& loadState=text({},52);refreshers.push_back([this,&loadState]{loadState.value=processor.getSamplerLoadStatus(channel);loadState.repaint();});
            control("Root note",0,127,1,60,[this]{auto* body=dynamic_cast<SamplerBody*>(processor.getChannelBody(channel));return body?body->getRootNote():60;},[this](double value){processor.setSamplerRootNote(channel,(int)value);});
            text("Root note plays the original pitch. Other notes transpose it. Samples can be up to 60 seconds and 64 MiB decoded.",64);
        }
        else text("Built-in polyphonic instrument. Notes, velocity and expression use the same performance capture path.",64);
        heading("Channel routing","Routing");buildRouting(channel);
        finish();
    }
    void importSampler()
    {
        if(chooser||library==nullptr)return;
        chooser=std::make_unique<juce::FileChooser>("Choose a sampler sound",juce::File{},"*.wav;*.aif;*.aiff;*.mp3;*.m4a;*.flac");
        auto safe=juce::Component::SafePointer<Impl>(this);const int target=channel;
        chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[safe,target](const juce::FileChooser& picker){if(!safe)return;auto url=picker.getURLResult();safe->chooser.reset();if(url.isEmpty())return;
            safe->library->importAudio(url,[safe,target](juce::File file,juce::String error){if(!safe)return;if(error.isNotEmpty())safe->note(error);else{safe->processor.loadSamplerFileAsync(target,file);safe->note({});}},"sample");});
    }
    void buildRouting(int index)
    {
        if(processor.getChannelType(index)==ChannelType::sampler||processor.getChannelType(index)==ChannelType::midiInstrument)
            control("Level",0,3,.01,1,[this,index]{auto* body=processor.getChannelBody(index);if(auto* sampler=dynamic_cast<SamplerBody*>(body))return (double)sampler->getGain();if(auto* instrument=dynamic_cast<MidiInstrumentBody*>(body))return (double)instrument->getGain();return 1.;},[this,index](double value){processor.setInstGainDispatched(index,(float)value);});
        auto& route=buttons();auto& cue=toggle(route,"Headphone cue",[this,index]{return processor.isChannelCueEnabled(index);},[this,index](bool on){processor.setChannelCueEnabled(index,on);});
        refreshers.push_back([this,&cue]{cue.setEnabled(processor.hasDedicatedCueOutput());});
        text(processor.hasDedicatedCueOutput()?"Cue uses dedicated output channels 3 / 4.":"Connect an output with channels 3 / 4 to use independent headphone cue.",48);
        control("FX send",0,1,.005,0,[this,index]{return processor.getChannelSendLevel(index);},[this,index](double value){processor.setChannelSendLevel(index,(float)value);});
        control("FX return",0,1,.005,1,[this]{return processor.getSendReturnLevel();},[this](double value){processor.setSendReturnLevel((float)value);});
    }
    void importAudioURL(const juce::URL& url,int target,bool pad)
    {
        if(url.isEmpty())return;
        if(library==nullptr&&!fallbackImports)fallbackImports=std::make_unique<MobileLibraryStore>(juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("StemDeck/PadImports"));
        auto* importer=library!=nullptr?library:fallbackImports.get();note("Importing audio...");
        juce::Component::SafePointer<Impl> safe(this);
        importer->importAudio(url,[safe,target,pad](juce::File file,juce::String error){if(!safe)return;if(error.isNotEmpty()){safe->note(error);return;}if(pad)safe->processor.loadPadFileAsync(target,file);else safe->processor.loadDeckFileAsync(target,file);safe->note(pad?"Loading pad "+juce::String(target+1)+"...":"Loading channel audio...");},pad?"sample":"track");
    }
    void importAudioTarget(int target,bool pad)
    {
        if(chooser)return;
        chooser=std::make_unique<juce::FileChooser>(pad?"Choose audio for pad "+juce::String(target+1):"Choose channel audio",juce::File{},"*.wav;*.aif;*.aiff;*.mp3;*.m4a;*.flac");
        juce::Component::SafePointer<Impl> safe(this);
        chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[safe,target,pad](const juce::FileChooser& picker)
        {
            if(!safe)return;const auto url=picker.getURLResult();safe->chooser.reset();safe->importAudioURL(url,target,pad);
        });
    }
    void importPad(int pad){importAudioTarget(pad,true);}
    void buildPads()
    {
        begin(Page::pads,"Pads and master effects");heading("Sample pads","Samples");
        for(int row=0;row<2;++row){auto& pads=buttons(74);for(int col=0;col<4;++col){int index=row*4+col;auto& b=pads.add(juce::String(index+1),[this,index]{selectedPad=index;if(processor.getPadPath(index).isNotEmpty()){processor.stopLibraryPreview();processor.triggerPad(index);}else importPad(index);});b.accent=m::ink;refreshers.push_back([this,index,&b]{b.setToggleState(index==selectedPad,juce::dontSendNotification);b.setCaption(juce::String(index+1)+(processor.getPadPath(index).isEmpty()?" +":" Play"));});}}
        padNote=&text({},40);auto& load=buttons();load.add("Load selected pad",[this]{importPad(selectedPad);});
        auto& stop=buttons();stop.add("Stop selected",[this]{processor.stopPad(selectedPad);});stop.add("Stop all pads",[this]{for(int pad=0;pad<PadBank::numPads;++pad)processor.stopPad(pad);});
        control("Pad level",-60,stemdeck::gainscale::kMaxDb,.1,0,[this]{return readParameter(processor,"pad"+juce::String(selectedPad+1)+"Gain");},[this](double v){writeParameter(processor,"pad"+juce::String(selectedPad+1)+"Gain",(float)v);}," dB");
        heading("Master XY","XY");add(std::make_unique<MasterXY>(processor),230);text("This shapes the whole mix. Your moves are recorded with it.",40);
        auto& reset=buttons();reset.add("Reset master effects",[this]{writeParameter(processor,"masterFxX",.5f);writeParameter(processor,"masterFxY",0);});
        heading("Musical scenes","Scenes");
        choice("Launch on",{"Now","Next beat","Next bar","Every 2 bars"},[this]{return sceneQuantum==0?0:sceneQuantum==1?1:sceneQuantum==4?2:3;},[this](int value){sceneQuantum=std::array<int,4>{0,1,4,8}[(size_t)juce::jlimit(0,3,value)];});
        for(int row=0;row<2;++row)
        {
            auto& scenes=buttons(52);
            for(int col=0;col<4;++col)
            {
                const int index=row*4+col;auto& button=scenes.add(juce::String(index+1),[this,index]{selectedScene=index;const auto state=processor.getMusicalSceneState(index);
                    if(state.state==MainPluginProcessor::SceneLaunchState::queued){processor.cancelMusicalScene(index);note("Scene launch cancelled.");}
                    else if(!processor.queueMusicalScene(index,sceneQuantum))note(state.detail.isNotEmpty()?state.detail:"Save a section from Edit or store the current tracks first.");});
                refreshers.push_back([this,index,&button]{const auto state=processor.getMusicalSceneState(index);const bool queued=state.state==MainPluginProcessor::SceneLaunchState::queued,playing=state.state==MainPluginProcessor::SceneLaunchState::playing;button.accent=queued?m::danger:m::ink;button.setToggleState(queued||playing,juce::dontSendNotification);const auto caption=juce::String(index+1)+(queued?" Wait":playing?" Live":"");if(button.caption!=caption)button.setCaption(caption);});
            }
        }
        auto& sceneInfo=text({},60);refreshers.push_back([this,&sceneInfo]{const auto state=processor.getMusicalSceneState(selectedScene);sceneInfo.value="Scene "+juce::String(selectedScene+1)+" / "+state.name+"\n"+state.detail;sceneInfo.repaint();});
        auto& sceneActions=buttons();sceneActions.add("Store tracks here",[this]{storeTrackScene();});sceneActions.add("Stop scenes",[this]{processor.stopMusicalScenes();});
        text("Save edited sections to a scene in Edit. Scenes retain their audio identities and launch on the session clock.",48);
        heading("Live loop","Loop");loopNote=&text({},40);auto& capture=buttons();for(int bars:{1,2,4})capture.add(juce::String(bars)+" bar"+(bars>1?"s":""),[this,bars]{processor.requestLiveLoopCapture(bars);note("Live loop capture requested on the performance clock.");});
        auto& looper=buttons();auto& loopPlay=looper.add("Play / stop",[this]{processor.toggleLiveLoopPlayback();});auto& overdub=looper.add("Overdub",[this]{processor.toggleLiveLoopOverdub();});looper.add("Clear",[this]{processor.clearLiveLoop();});
        refreshers.push_back([this,&loopPlay,&overdub]{loopPlay.setEnabled(processor.hasLiveLoop());overdub.setEnabled(processor.hasLiveLoop());overdub.setToggleState(processor.getLiveLooperState()==stemdeck::LiveLooper::State::overdubbing,juce::dontSendNotification);});
        heading("Control snapshots","Snapshots");auto& mode=buttons();toggle(mode,"Store mode",[this]{return sceneStore;},[this](bool on){sceneStore=on;});text("Snapshots recall mixer settings only. Use Scenes to launch musical material.",48);
        auto& snapshots=buttons();for(int i=0;i<MainPluginProcessor::numPerformanceScenes;++i){auto& b=snapshots.add(juce::String(i+1),[this,i]{if(sceneStore){processor.capturePerformanceScene(i);note("Snapshot "+juce::String(i+1)+" stored.");}else if(!processor.recallPerformanceScene(i))note("Enable Store mode to save this snapshot first.");});refreshers.push_back([this,i,&b]{b.setToggleState(processor.hasPerformanceScene(i),juce::dontSendNotification);});}
        finish();
    }
    void storeTrackScene()
    {
        std::vector<MainPluginProcessor::SceneClip> clips;
        for(int slot=0;slot<4;++slot)
        {
            bool track=false;for(int ch=0;ch<processor.getNumChannels();++ch)if(processor.getChannelSlot(ch)==slot)track=processor.getChannelType(ch)==ChannelType::trackDeck;
            const juce::File file(processor.getDeckPath(slot));if(!track||!file.existsAsFile())continue;
            MainPluginProcessor::SceneClip clip;clip.channelSlot=slot;clip.file=file;
            const bool loop=processor.isDeckLoopActive(slot);clip.sourceStartSeconds=loop?processor.getDeckLoopInSeconds(slot):0.;
            clip.lengthSeconds=(loop?processor.getDeckLoopOutSeconds(slot):processor.getDeckTotalSeconds(slot))-clip.sourceStartSeconds;
            clip.loop=loop;clip.clipId=juce::Uuid().toString();
            if(clip.lengthSeconds>0)clips.push_back(std::move(clip));
        }
        if(clips.empty()){note("Load a track or send a section from Edit first.");return;}
        if(!processor.storeMusicalScene(selectedScene,"Scene "+juce::String(selectedScene+1),clips,readParameter(processor,"masterBpm"))){note("This scene could not be saved.");return;}
        note("Preparing scene "+juce::String(selectedScene+1)+" with its audio.");
    }
    void buildMaster()
    {
        begin(Page::master,"Master");masterNote=&text({},150);anchors["level"]=masterNote;
        parameter("Master level","master"," dB");parameter("Limiter ceiling","limiterCeiling"," dB",-1);
        choice("Export loudness",{"As performed","-16 LUFS, quiet and open","-14 LUFS, streaming","-9 LUFS, club"},[this]{return processor.getExportLoudnessChoice();},[this](int v){processor.setExportLoudnessChoice(v);});
        text("Mixes you export are set to this loudness and kept under the limiter ceiling. Separate tracks keep their own levels.",46);
        auto& again=buttons();again.add("Start the loudness reading again",[this]{processor.resetLiveLoudness();processor.resetMasterMetering();});
        auto& safe=buttons();toggle(safe,"Pause all effects",[this]{return processor.isPerformanceSafeMode();},[this](bool on){processor.setPerformanceSafeMode(on);});
        text("The mix keeps playing without effects, and held loops are let go. Turn it off to bring them back.",46);
        heading("Monitor only","Monitor");auto& monitor=buttons();
        toggle(monitor,"Mono",[this]{return processor.isMasterMonitorMono();},[this](bool on){processor.setMasterMonitorMono(on);});
        toggle(monitor,"Dim",[this]{return processor.isMasterMonitorDim();},[this](bool on){processor.setMasterMonitorDim(on);});
        toggle(monitor,"Mute",[this]{return processor.isMasterMonitorMute();},[this](bool on){processor.setMasterMonitorMute(on);});
        text("Monitor controls change what you hear. Recorded audio stays unchanged.",40);
        text(processor.hasDedicatedCueOutput()?"Headphone cue uses outputs 3 / 4. Main playback uses outputs 1 / 2.":"Main playback uses outputs 1 / 2. Connect a four-output interface for a separate headphone cue.",56);
        auto& route=buttons();auto& setup=route.add("Audio output + buffer",[this]{if(!processor.isMasterRecording()){juce::Component::SafePointer<Impl> safe(this);juce::MessageManager::callAsync([safe]{if(safe)safe->buildDevice();});}});
        refreshers.push_back([this,&setup]{setup.setEnabled(!processor.isMasterRecording());});
        heading("Master effects","FX");parameter("Filter","masterFxX",{},.5);parameter("Space + echo","masterFxY");
        heading("Mastering");auto& enabled=buttons();parameterToggle(enabled,"Mastering enabled","smartMasterOn");
        parameterChoice("Loudness target","smartMasterMode");parameter("Amount","smartMasterAmount",{},.8);
        text("Targets guide processing; the loudness meter reports the actual signal.",40);
        auto& meter=buttons();meter.add("Reset meter history",[this]{processor.resetMasterMetering();});
        finish();
    }
    void updateWaveform()
    {
        if(waveform==nullptr)return;
        const auto fullPath=processor.getDeckPath(deck);
        if(fullPath!=wavePaths[0]){wavePaths[0]=fullPath;waveform->setFile(juce::File(fullPath));}
        bool allStems=true;
        for(int lane=1;lane<=4;++lane)
        {
            const auto audio=processor.getDeckStemLoadedAudio(deck,lane);
            const auto path=audio!=nullptr&&audio->progressive==nullptr&&audio->path!=fullPath?audio->path:juce::String{};
            if(path!=wavePaths[(size_t)lane]){wavePaths[(size_t)lane]=path;waveform->setStemFile(lane,juce::File(path));}
            allStems=allStems&&path.isNotEmpty();
        }
        waveform->setStemViewEnabled(allStems);waveform->setRtssActive(false);
        const double position=processor.getDeckPlayheadSeconds(deck),length=processor.getDeckTotalSeconds(deck);
        waveform->setPlaybackState(position,length,readParameter(processor,deckPrefix(deck)+"Play")>.5f);
        waveform->setZoom(waveZoom,length>0?(float)juce::jlimit(0.0,1.0,position/length):0);
        waveform->setLoopRegion(processor.getDeckLoopInSeconds(deck),processor.getDeckLoopOutSeconds(deck),processor.isDeckLoopActive(deck));
        std::array<WaveformDisplay::HotCue,8> cues;for(int i=0;i<8;++i)cues[(size_t)i]={processor.getHotCue(deck,i),m::ink};waveform->setHotCues(cues);
        if(ticks%6==0){const auto lines=processor.getDeckBeatGridLines(deck);std::vector<double> beats;int downbeat=0;bool found=false;for(size_t i=0;i<lines.size();++i){beats.push_back(lines[i].sourceSeconds);if(lines[i].downbeat&&!found){downbeat=(int)i;found=true;}}waveform->setBeatGridSeconds(std::move(beats));waveform->setBeatSyncState(processor.getDeckSyncPhase(deck).locked,downbeat);}
        waveform->setIntroEnd(processor.getIntroEnd(deck));waveform->setOutroStart(processor.getOutroStart(deck));
        if(waveNote){waveNote->value=allStems?"Four stems. Tap to move.":("Original song. "+readiness.detail);waveNote->repaint();}
    }
    void timerCallback() override
    {
        if(!isShowing()&&!forceRefresh)return;forceRefresh=false;++ticks;
        if(page==Page::deck){readiness=processor.getDeckStemReadiness(deck);updateWaveform();if(syncNote){syncNote->value=processor.getDeckTimePitchStatus(deck)+" / "+processor.getDeckBeatSyncStatus(deck);syncNote->repaint();}}
        for(auto& refresh:refreshers)refresh();
        if(voiceNote){auto* i=input();voiceNote->value=MobileAudioSession::getRouteDescription()+"\n"+(i?(i->isConnected()?"Connected":"Input unavailable"):"Input removed")+(i&&i->isClipping()?", too loud":i?", "+juce::String(juce::Decibels::gainToDecibels(i->getInputPeak(),-80.f),1)+" dB":"");voiceNote->repaint();}
        if(padNote){const auto path=processor.getPadPath(selectedPad);padNote->value="Pad "+juce::String(selectedPad+1)+": "+(path.isEmpty()?"Choose a sample":juce::File(path).getFileName());padNote->repaint();}
        if(loopNote){const char* states[]={"Empty","Waiting for bar","Recording","Playing","Overdubbing","Stopped"};loopNote->value=juce::String(states[juce::jlimit(0,5,(int)processor.getLiveLooperState())])+" / "+juce::String(processor.getLiveLoopBars())+" bars / "+juce::String((int)(processor.getLiveLoopProgress()*100))+"%";loopNote->repaint();}
        if(masterNote)
        {
            const auto db=[](double value){return std::isfinite(value)&&value>-80?juce::String(value,1):juce::String("--");};
const auto range=processor.getLiveLoudnessRange();const double peak=processor.getLiveTruePeakMaxDb();
            const bool over=std::isfinite(peak)&&peak>readParameter(processor,"limiterCeiling")+.1;
            const int dropped=processor.getRecorderDroppedBlockCount(),late=processor.getAudioDeadlineMissCount(),lost=processor.getDroppedCaptureEventCount();
            masterNote->value="Loudness now  "+db(processor.getLiveMomentaryLufs())+" LUFS\nLast 3 seconds  "+db(processor.getLiveShortTermLufs())
                +" LUFS\nWhole mix  "+db(processor.getLiveIntegratedLufs())+" LUFS, range "+juce::String(range,1)+" LU\nHighest true peak  "+db(peak)+" dBTP"+(over?", over the ceiling":"")
                +"\nLimiter  "+juce::String(std::abs(processor.getLimiterGrDb()),1)+" dB\n"
                +(processor.isMasterRecording()?"Recording "+m::time(processor.getRecordedSamples()/juce::jmax(1.0,processor.getRecordingSampleRate())):juce::String("Not recording"))
                +(dropped+lost>0?", "+juce::String(dropped+lost)+" gaps in this take":juce::String())+(late>0?", "+juce::String(late)+" late blocks":juce::String());
            masterNote->good=!over&&dropped+lost==0;masterNote->repaint();
        }
        if(page==Page::device)for(auto& section:sections)if(dynamic_cast<juce::AudioDeviceSelectorComponent*>(section.item.get()))section.item->setEnabled(!processor.isMasterRecording());
    }
    void visibilityChanged() override {if(!isShowing()){releaseRoll();releaseKeys();}}
    void resized() override
    {
        close.setBounds(getWidth()-56,8,44,44);
        const int header=embedded?0:58;
        const bool hasNavigation=!navigationButtons.empty();navigation.setVisible(hasNavigation);navigation.setBounds(12,header,getWidth()-24,48);
        int navX=0;for(auto& button:navigationButtons){const int width=juce::jmax(60,(int)juce::GlyphArrangement::getStringWidth(m::font(14,true),button->caption)+26);button->setBounds(navX,0,width,44);navX+=width+4;}
        navigationContent.setSize(navX,44);
        const int top=header+(hasNavigation?54:0);viewport.setBounds(0,top,getWidth(),juce::jmax(0,getHeight()-top-(status.isEmpty()?0:44)));
        const int width=juce::jmax(0,viewport.getMaximumVisibleWidth()-32);int y=8;
        // A category is a focused page, not an anchor into an ever-growing
        // settings document. Keep every real control, and only lay out the
        // selected category; scrolling is local to that category on small phones.
        juce::String category=navigationButtons.empty()?juce::String{}:navigationButtons.front()->caption.toLowerCase();
        for(auto& section:sections)
        {
            for(const auto& anchor:anchors)if(anchor.second==section.item.get())category=anchor.first;
            const bool visible=selectedSection.isEmpty()||category==selectedSection;
            section.item->setVisible(visible);
            if(visible){section.item->setBounds(16,y,width,section.height);y+=section.height+8;}
            else section.item->setBounds(0,0,0,0);
        }
        content.setSize(viewport.getMaximumVisibleWidth(),y+16);
        close.setVisible(!embedded);close.toFront(false);
    }
    void paint(juce::Graphics& g) override
    {
        g.fillAll(m::bg);if(!embedded){m::label(g,title,{16,8,(float)juce::jmax(0,getWidth()-88),44},22,m::text,true);}
        g.setColour(m::muted);g.setFont(m::font(12));g.drawFittedText(status,getLocalBounds().removeFromBottom(46).reduced(16,4),juce::Justification::centredLeft,2);
    }
};

MobilePerformancePanel::MobilePerformancePanel(MainPluginProcessor& p):impl(std::make_unique<Impl>(*this,p)){addAndMakeVisible(*impl);}
MobilePerformancePanel::~MobilePerformancePanel()=default;
void MobilePerformancePanel::showDeck(int index){impl->buildDeck(index);}
void MobilePerformancePanel::showVoice(int index){impl->buildVoice(index);}
void MobilePerformancePanel::showInstrument(int index){impl->buildInstrument(index);}
void MobilePerformancePanel::showPads(){impl->buildPads();}
void MobilePerformancePanel::showPad(int index){impl->selectedPad=juce::jlimit(0,PadBank::numPads-1,index);impl->buildPads();impl->reveal("Samples");}
void MobilePerformancePanel::showScene(int index){impl->selectedScene=juce::jlimit(0,MainPluginProcessor::numMusicalScenes-1,index);impl->buildPads();impl->reveal("Scenes");}
void MobilePerformancePanel::showMaster(){impl->buildMaster();}
void MobilePerformancePanel::revealSection(const juce::String& section){impl->reveal(section);}
void MobilePerformancePanel::setEmbedded(bool embedded){impl->embedded=embedded;impl->resized();impl->repaint();}
void MobilePerformancePanel::setLibraryStore(MobileLibraryStore* store){impl->library=store;}
void MobilePerformancePanel::resized(){impl->setBounds(getLocalBounds());}
void MobilePerformancePanel::paint(juce::Graphics& g){g.fillAll(m::bg);}
