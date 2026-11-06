#include "MobilePluginEditor.h"
#include "MainPluginProcessor.h"
#include "MobileDesignTokens.h"
#include "MobileLibrary.h"
#include "MobileAudioSession.h"
#include "MobilePerformance.h"
#include "MobileArrangement.h"
#include "WaveformDisplay.h"
#include "InputBody.h"
#include <array>
#include <map>
#include <thread>

namespace m = stemdeck::mobile;
namespace
{
using Clip = MainPluginProcessor::ArrangementClipSpec;
constexpr std::array<int, 4> stemOrder { 3, 0, 1, 2 };
const std::array<juce::String, 4> stemNames { "Vocal", "Drums", "Bass", "Music" };
const std::array<juce::Colour, 4> stemColours { m::coral, m::blue, m::mint, m::lilac };
const std::array<m::Icon, 4> stemIcons { m::Icon::mic, m::Icon::drums, m::Icon::bass, m::Icon::music };
juce::String prefix (int deck) { return "deck" + juce::String::charToString ((juce::juce_wchar) ('A' + deck)); }
juce::String sourceLetter(int deck){return juce::String::charToString((juce::juce_wchar)('A'+deck));}
juce::Colour sourceColour(int deck){return std::array<juce::Colour,4>{m::mint,m::blue,m::lilac,m::coral}[(size_t)juce::jlimit(0,3,deck)];}
float parameter (MainPluginProcessor& p, const juce::String& id)
{
    if (auto* value = p.parameters().getRawParameterValue (id)) return value->load();
    return 0.0f;
}
void setParameter (MainPluginProcessor& p, const juce::String& id, float value)
{
    if (auto* param = p.parameters().getParameter (id))
    {
        param->beginChangeGesture();
        param->setValueNotifyingHost (param->convertTo0to1 (value));
        param->endChangeGesture();
    }
}
void configureSlider (juce::Slider& slider, double low, double high, double step, juce::Colour accent = m::mint)
{
    slider.setSliderStyle (juce::Slider::LinearHorizontal);
    slider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    slider.setRange (low, high, step);
    slider.setColour (juce::Slider::trackColourId, accent);
    slider.setColour (juce::Slider::thumbColourId, accent);
    slider.setMouseDragSensitivity (220);
    slider.setViewportIgnoreDragFlag(true);
}
void playDeck (MainPluginProcessor& p, int index)
{
    p.stopLibraryPreview(); p.stopArrangement();
    setParameter (p, prefix(index) + "Play", parameter(p,prefix(index)+"Play") > .5f ? 0.f : 1.f);
}
juce::String deckInfo (MainPluginProcessor& p, int deck)
{
    const auto analysis = p.getDeckActiveAnalysis (deck);
    const auto bpm = analysis.detectedBpm > 0 ? analysis.detectedBpm : parameter (p, prefix(deck)+"Bpm");
    return juce::String (bpm, bpm == std::floor(bpm) ? 0 : 1) + " BPM   /   " + (analysis.hasKey() ? analysis.keyName() : "Key -");
}

class Waveform final : public juce::Component, private juce::ChangeListener
{
public:
    Waveform (juce::AudioFormatManager& formats, juce::AudioThumbnailCache& cache)
        : thumbnail (512, formats, cache) { thumbnail.addChangeListener(this); setInterceptsMouseClicks(true,false);setViewportIgnoreDragFlag(true);setTitle("Track waveform. Drag to seek."); }
    ~Waveform() override { thumbnail.removeChangeListener(this); }
    void setFile (const juce::File& next)
    {
        if (file == next) return;
        file=next; thumbnail.clear();
        if(file.existsAsFile()) thumbnail.setSource(new juce::FileInputSource(file));
        repaint();
    }
    void setPosition (double seconds)
    {
        const auto next = thumbnail.getTotalLength()>0 ? juce::jlimit(0.0,1.0,seconds/thumbnail.getTotalLength()) : 0.0;
        if(std::abs(position-next)>.0001){position=next;repaint();}
    }
    juce::Colour colour=m::mint;
    bool showPosition=true;
    int paintTopInset=0;
    std::function<void(double)> onSeek;
    void paint (juce::Graphics& g) override
    {
        auto area=getLocalBounds().withTrimmedTop(paintTopInset).reduced(2,5);
        g.setColour(m::line.withAlpha(.6f));g.drawHorizontalLine(area.getCentreY(),(float)area.getX(),(float)area.getRight());
        if(thumbnail.getTotalLength()>0)
        {
            g.setColour(colour.withAlpha(.9f));thumbnail.drawChannel(g,area,0,thumbnail.getTotalLength(),0,.88f);
            if(showPosition){float x=area.getX()+(float)position*area.getWidth();g.setColour(m::text);g.fillRoundedRectangle(x-1,(float)area.getY(),2,(float)area.getHeight(),1);}
        }
        else m::label(g,file.existsAsFile()?"Reading waveform...":"Choose a track from Bounce",area.toFloat(),13,m::muted,false,juce::Justification::centred);
    }
    void mouseDown(const juce::MouseEvent& event) override { seek(event); }
    void mouseDrag(const juce::MouseEvent& event) override { seek(event); }
private:
    void seek(const juce::MouseEvent& event){if(onSeek&&thumbnail.getTotalLength()>0)onSeek(juce::jlimit(0.0,1.0,(double)event.x/getWidth())*thumbnail.getTotalLength());}
    void changeListenerCallback(juce::ChangeBroadcaster*) override { repaint(); }
    juce::AudioThumbnail thumbnail;
    juce::File file;
    double position=0;
};

class LiveWaveform final : public juce::Component
{
public:
    void push(float peak){history[(size_t)head]=juce::jlimit(0.f,1.f,peak);head=(head+1)%(int)history.size();repaint();}
    void paint(juce::Graphics& g) override
    {
        auto area=getLocalBounds().toFloat().reduced(8,12);
        g.setColour(m::coral.withAlpha(.18f));g.drawHorizontalLine((int)area.getCentreY(),area.getX(),area.getRight());
        const int count=juce::jmin((int)history.size(),(int)area.getWidth()/3);
        for(int i=0;i<count;++i)
        {
            const float peak=history[(size_t)((head+(int)history.size()-count+i)%(int)history.size())];
            const float h=juce::jmax(2.f,std::sqrt(peak)*area.getHeight()*.9f);
            g.setColour(m::coral.withAlpha(.35f+.65f*i/(float)count));
            g.fillRoundedRectangle(area.getX()+i*area.getWidth()/count,area.getCentreY()-h/2,1.8f,h,.9f);
        }
    }
private:
    std::array<float,180> history{};
    int head=0;
};

class DeckCard final : public juce::Component
{
public:
    DeckCard(MainPluginProcessor& p,int d,juce::AudioFormatManager& f,juce::AudioThumbnailCache& c)
        : processor(p),deck(d),wave(f,c,"Source "+sourceLetter(d)),play("Launch"),cue("Start"),more({},m::Icon::more),load({},m::Icon::plus),audioMode("Original")
    {
        addAndMakeVisible(wave);wave.setOnSeekRequest([this](double seconds){processor.seekDeckSeconds(deck,seconds);});wave.setOnBrowseRequest([this]{if(onLoad)onLoad(deck);});wave.setShowDropHint(false);wave.setViewportIgnoreDragFlag(true);wave.setTitle("Deck waveform. Drag to seek. Open tools for stems, cues and loops.");
        for(auto* button:{&play,&cue,&more,&load,&audioMode})addAndMakeVisible(button);
        play.setTitle("Launch or pause source "+sourceLetter(d));cue.setTitle("Return source to the start");more.setTitle("Open source "+sourceLetter(d)+" tools");load.setTitle("Choose a track");
        play.filled=true;play.accent=deck==0?m::mint:m::lilac;play.onClick=[this]{playDeck(processor,deck);refresh();};
        cue.onClick=[this]{setParameter(processor,prefix(deck)+"Play",0);processor.rewindDeck(deck);};
        more.quiet=true;more.onClick=[this]{if(onMore)onMore(deck);};
        load.quiet=true;load.onClick=[this]{if(onLoad)onLoad(deck);};
        audioMode.quiet=true;audioMode.setTitle("Choose original mix or four stems, prepare or cancel stems");
        audioMode.onClick=[this]
        {
            const auto state=processor.getDeckStemReadiness(deck);
            const bool hasStems=state.hasStemAudio;
            juce::PopupMenu menu;menu.addSectionHeader(state.detail);
            menu.addItem(1,"Original mix",state.sourcePlayable,state.originalMixPlayback||!hasStems);
            menu.addItem(2,"Four stems",hasStems,!state.originalMixPlayback&&hasStems);
            menu.addSeparator();menu.addItem(3,"Prepare / retry stems",state.sourcePlayable&&state.canPrepare);
            menu.addItem(4,"Cancel preparation",state.sourcePlayable&&state.progress<1.f);
            juce::Component::SafePointer<DeckCard> safe(this);
            menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&audioMode),[safe](int choice)
            {
                if(!safe)return;
                if(choice==1||choice==2)safe->processor.setDeckOriginalMixPlayback(safe->deck,choice==1);
                else if(choice==3)safe->processor.requestDeckAiStemsAsync(safe->deck);
                else if(choice==4)safe->processor.cancelDeckAiStems(safe->deck);
                safe->refresh();
            });
        };
        for(int i=0;i<4;++i)
        {
            auto& b=stems[(size_t)i];b.setCaption(stemNames[(size_t)i]);b.icon=stemIcons[(size_t)i];b.accent=stemColours[(size_t)i];b.stacked=true;
            b.onClick=[this,i]{const int stem=stemOrder[(size_t)i];processor.setDeckOriginalMixPlayback(deck,false);processor.setStemMutedDispatched(deck,stem,!processor.isStemMuted(deck,stem));refresh();};addAndMakeVisible(b);
        }
    }
    std::function<void(int)> onMore,onLoad;
    void setDeck(int next)
    {
        if(deck==next)return;deck=juce::jlimit(0,MainPluginProcessor::numDecks-1,next);path.clear();wave.setFile({});lastMarkers=0;
        play.accent=sourceColour(deck);play.setTitle("Launch or pause source "+sourceLetter(deck));
        more.setTitle("Open source "+sourceLetter(deck)+" tools");refresh();repaint();
    }
    void refresh()
    {
        const auto next=processor.getDeckPath(deck);
        if(path!=next){path=next;wave.setFile(juce::File(path));repaint();}
        wave.setPlaybackState(processor.getDeckPlayheadSeconds(deck),processor.getDeckTotalSeconds(deck),parameter(processor,prefix(deck)+"Play")>.5f);
        const auto now=juce::Time::getMillisecondCounter();
        if(now-lastMarkers>400){lastMarkers=now;wave.setBeatGridSeconds(processor.getDeckBeatGridSeconds(deck));std::array<WaveformDisplay::HotCue,8> cues;for(int i=0;i<8;++i){cues[(size_t)i].seconds=processor.getHotCue(deck,i);cues[(size_t)i].colour=stemColours[(size_t)(i%4)];}wave.setHotCues(cues);wave.setLoopRegion(processor.getDeckLoopInSeconds(deck),processor.getDeckLoopOutSeconds(deck),processor.isDeckLoopActive(deck));}
        const bool playing=parameter(processor,prefix(deck)+"Play")>.5f;
        const auto playLabel=playing?"Pause":"Launch";
        if(play.caption!=playLabel){play.setCaption(playLabel);play.setTitle("Launch or pause source "+sourceLetter(deck));}
        const auto state=processor.getDeckStemReadiness(deck);
        if(status!=state.detail){status=state.detail;repaint();}
        play.setEnabled(state.sourcePlayable);cue.setEnabled(state.sourcePlayable);
        audioMode.setEnabled(state.sourcePlayable);
        const bool hasStems=state.hasStemAudio;
        audioMode.setCaption(state.originalMixPlayback||!hasStems?"Original":"Stems");
        for(int i=0;i<4;++i){auto& b=stems[(size_t)i];b.setEnabled(state.controlsReady||processor.isStemMuted(deck,stemOrder[(size_t)i]));b.setToggleState(!state.originalMixPlayback&&state.controlsReady&&!processor.isStemMuted(deck,stemOrder[(size_t)i]),juce::dontSendNotification);}
    }
    void paint(juce::Graphics& g) override
    {
        auto a=getLocalBounds().toFloat();m::card(g,a);
        const auto accent=sourceColour(deck);
        const bool compact=getHeight()<210;const float badgeY=compact?7.f:14.f;
        g.setColour(accent.withAlpha(.15f));g.fillRoundedRectangle(14,badgeY,30,30,9);
        m::label(g,sourceLetter(deck),{14,badgeY,30,30},16,accent,true,juce::Justification::centred);
        m::label(g,path.isNotEmpty()?juce::File(path).getFileNameWithoutExtension():"Add a track",{54,11,(float)getWidth()-145,24},16,m::text,true);
        if(!compact)m::label(g,path.isNotEmpty()?deckInfo(processor,deck):"Your next idea starts here",{54,35,(float)getWidth()-125,17},11,m::muted);
        m::label(g,m::time(processor.getDeckPlayheadSeconds(deck))+" / "+m::time(processor.getDeckTotalSeconds(deck)),{96, (float)getHeight()-49,(float)getWidth()-259,18},10,m::muted);
        const auto state=processor.getDeckStemReadiness(deck);
        auto detail=state.state==MainPluginProcessor::StemReadinessState::buffering?(state.originalMixPlayback||!state.hasStemAudio?"Buffering audio":"Buffering stems"):state.state==MainPluginProcessor::StemReadinessState::preparing?"Preparing "+juce::String((int)(state.progress*100))+"%":state.controlsReady?(state.progress>=1.f?"4 stems ready":juce::String((int)state.readyAheadSeconds)+"s prepared"):state.sourcePlayable?"Stems not ready":"Add a track";
        m::label(g,detail,{96,(float)getHeight()-28,(float)getWidth()-259,18},10,state.controlsReady?m::mint:m::muted);
    }
    void resized() override
    {
        const int w=getWidth();const bool compact=getHeight()<210;
        more.setBounds(w-48,compact?0:8,44,44);load.setBounds(w-92,compact?0:8,44,44);
        wave.setBounds(14,compact?44:49,w-28,juce::jmax(44,getHeight()-166));
        const int y=getHeight()-(compact?105:111),gap=6,width=(w-28-3*gap)/4;
        for(int i=0;i<4;++i)stems[(size_t)i].setBounds(14+i*(width+gap),y,width,compact?44:48);
        cue.setBounds(w-156,getHeight()-51,62,44);play.setBounds(w-88,getHeight()-51,74,44);
        audioMode.setBounds(14,getHeight()-51,76,44);
    }
private:
    MainPluginProcessor& processor;int deck;
    WaveformDisplay wave;
    juce::uint32 lastMarkers=0;
    m::TouchButton play,cue,more,load,audioMode;
    std::array<m::TouchButton,4> stems;
    juce::String path,status;
};

// Source identity is deliberately separate from stem colours. A-D remain in
// view while the phone devotes its playing surface to one source at a time.
class SourceTile final : public juce::Button
{
public:
    SourceTile(MainPluginProcessor& p,int slot):juce::Button("Source "+sourceLetter(slot)),processor(p),deck(slot)
    {setTitle("Focus source "+sourceLetter(slot));}
    juce::String kind="Track",name;
    bool selected=false,playing=false;
    void paintButton(juce::Graphics& g,bool hover,bool down) override
    {
        auto r=getLocalBounds().toFloat().reduced(1);auto colour=sourceColour(deck);
        g.setColour(selected?m::raised:m::panel);g.fillRoundedRectangle(r,12);
        g.setColour(selected?colour:m::line);g.drawRoundedRectangle(r.reduced(.5f),12,selected?1.5f:1.f);
        if(down||hover){g.setColour(colour.withAlpha(.06f));g.fillRoundedRectangle(r,12);}
        m::label(g,sourceLetter(deck),r.reduced(10,5).withHeight(22),16,colour,true);
        if(playing){g.setColour(colour);g.fillEllipse(r.getRight()-16,r.getY()+13,5,5);}
        m::label(g,name.isNotEmpty()?name:kind,{r.getX()+10,r.getY()+(getHeight()<50?26:29),r.getWidth()-20,getHeight()<50?15.f:20.f},getHeight()<50?10.f:11.f,m::muted);
        if(getHeight()>80)m::label(g,kind,{r.getX()+10,r.getY()+53,r.getWidth()-20,18},10,m::muted);
    }
private:
    MainPluginProcessor& processor;int deck;
};

}

struct MobilePluginEditor::Impl final : public juce::Component, private juce::Timer
{
    explicit Impl(MainPluginProcessor& p)
        : processor(p), library(p,store),projects(store),arrangement(p,store),performance(p),
          deckA(p,0,formats,cache),deckB(p,1,formats,cache),backingWave(formats,cache)
    {
        formats.registerBasicFormats();setLookAndFeel(&look);
        for(auto* c:std::initializer_list<juce::Component*>{&library,&projects,&arrangement,&viewport,&mixDock,&projectButton,&settings,&stopCapture,&sessionPlay,&sourceType,&sourceActions,&masterQuick})addAndMakeVisible(c);
        addChildComponent(performance);performance.setLibraryStore(&store);
        performance.onClose=[this]{panelOpen=false;resized();repaint();};
        for(int i=0;i<4;++i){sourceTiles[(size_t)i]=std::make_unique<SourceTile>(processor,i);sourceTiles[(size_t)i]->onClick=[this,i]{focusSource(i);};addAndMakeVisible(*sourceTiles[(size_t)i]);}
        for(int i=0;i<3;++i)
        {
            auto& b=nav[(size_t)i];b.setCaption(juce::StringArray{"Bounce","Studio","Projects"}[i]);b.icon=std::array<m::Icon,3>{m::Icon::music,m::Icon::waveform,m::Icon::folder}[(size_t)i];b.stacked=true;b.quiet=true;b.navigation=true;b.onClick=[this,i]{setTab(i);};addAndMakeVisible(b);
            auto& modeButton=modes[(size_t)i];modeButton.setCaption(juce::StringArray{"Perform","Edit","Mix"}[i]);modeButton.quiet=true;modeButton.segment=true;modeButton.onClick=[this,i]{setMode(i+1);};addAndMakeVisible(modeButton);
        }
        sessionPlay.filled=true;sessionPlay.setTitle("Play or pause session");sessionPlay.onClick=[this]{toggleSession();};
        sourceType.setCaption("Track");sourceType.setTitle("Choose source type");sourceType.onClick=[this]{chooseSourceType();};
        masterQuick.onClick=[this]{performance.showMaster();openPanel();};
        const juce::StringArray actions{"Cues","Loop","Stems","FX","Pads","Scenes"};
        for(int i=0;i<6;++i){auto& b=quickTools[(size_t)i];b.setCaption(actions[i]);b.onClick=[this,i]{if(i>=4){performance.showPads();performance.revealSection(i==4?"Samples":"Scenes");openPanel();}else{openDeckTools(focusedSource);performance.revealSection(juce::StringArray{"Cues","Loop","Stems","FX"}[i]);}};sourceActions.addAndMakeVisible(b);}
        projectButton.quiet=true;projectButton.setTitle("Open projects");projectButton.onClick=[this]{setTab(2);};
        settings.quiet=true;settings.setTitle("Studio tools and audio settings");settings.onClick=[this]{showToolsMenu();};
        record.circular=true;record.filled=true;record.accent=m::coral;record.setTitle("Record voice");record.onClick=[this]{toggleRecording(true);};
        stopCapture.filled=true;stopCapture.accent=m::coral;stopCapture.setTitle("Stop recording and open editable take");stopCapture.onClick=[this]{finishRecording();};
        monitor.icon=m::Icon::headphones;monitor.stacked=true;monitor.onClick=[this]{withMicrophone([this]{if(auto* input=inputBody())processor.setInputMonitorDispatched(inputIndex,!input->isMonitorEnabled());});};
        latency.icon=m::Icon::fx;latency.stacked=true;latency.onClick=[this]{withMicrophone([this]{if(auto* input=inputBody())processor.setInputLowLatencyDispatched(inputIndex,!input->bypassChannelLatency());});};
        metronome.icon=m::Icon::metronome;metronome.stacked=true;metronome.onClick=[this]{processor.setMetronomeEnabled(!processor.isMetronomeEnabled());};
        voiceFx.quiet=true;voiceFx.setTitle("Voice effects and input controls");voiceFx.onClick=[this]{openVoiceTools();};
        backing.quiet=true;backing.setTitle("Choose backing track");backing.onClick=[this]{setTab(0);showStatus("Choose a track, then Record vocals");};
        backingPlay.filled=true;backingPlay.setTitle("Play backing track");backingPlay.onClick=[this]{playDeck(processor,0);};
        backingWave.onSeek=[this](double seconds){processor.seekDeckSeconds(0,seconds);};
        sync.onClick=[this]{if(processor.matchDecksToLeader(1,1)){setParameter(processor,"beatSync",1);showStatus("Deck A follows Deck B");}else showStatus("Load Deck B before matching tempo");};
        pads.onClick=[this]{performance.showPads();openPanel();};
        recordSet.accent=m::coral;recordSet.filled=true;recordSet.onClick=[this]{toggleRecording(false);};
        addVoice.onClick=[this]{withMicrophone([this]{setMode(0);});};
        configureSlider(crossfader,0,1,.001);crossfader.setName("Crossfader");crossfader.setTitle("Crossfader between A and B");crossfader.setDescription("Crossfade between the A/C and B/D source buses; centre-assigned sources are unaffected.");crossfader.onValueChange=[this]{if(!updating)setParameter(processor,"crossfader",(float)crossfader.getValue());};
        deckA.onMore=deckB.onMore=[this](int deck){openDeckTools(deck);};
        deckA.onLoad=deckB.onLoad=[this](int deck){focusedSource=juce::jlimit(0,3,deck);library.setLoadTarget(focusedSource);setTab(0);showStatus("Choose audio for source "+sourceLetter(focusedSource));};
        library.onLoadDeck=[this](juce::File file,int deck){if(addingToEdit){addingToEdit=false;openFile(file);return;}focusedSource=juce::jlimit(0,3,deck);const int channel=ensureFocusedChannel();if(channel<0){showStatus("This source is unavailable.");return;}if(processor.getChannelType(channel)!=ChannelType::trackDeck&&!processor.setChannelType(channel,ChannelType::trackDeck)){showStatus("Finish capture before replacing this source.");return;}processor.loadDeckFileAsync(focusedSource,file);deckA.setDeck(focusedSource);setMode(1);};
        library.onRecordOver=[this](juce::File file){addingToEdit=false;focusedSource=0;const int channel=ensureFocusedChannel();if(channel<0||(processor.getChannelType(channel)!=ChannelType::trackDeck&&!processor.setChannelType(channel,ChannelType::trackDeck))){showStatus("Finish capture before replacing the backing source.");return;}processor.loadDeckFileAsync(0,file);setMode(0);};
        library.onEditFile=[this](juce::File file){addingToEdit=false;openFile(file);};
        library.onShowProjects=[this]{setTab(2);};
        arrangement.onAddAudio=[this]{addingToEdit=true;setTab(0);showStatus("Choose audio to add to your timeline");};
        arrangement.onStatus=[this](juce::String text){showStatus(text);};
        arrangement.setExternalTransport(true);
        arrangement.onExport=[this](juce::File file){if(file.hasFileExtension("wav")){store.addFile(file,"set");setTab(0);library.showEntry(file);showStatus("Export saved to Bounce");}else shareExport(file);};
        arrangement.onPerformanceMaterialReady=[this](int kind,int slot){setMode(1);if(kind==0)performance.showPad(slot);else performance.showScene(slot);openPanel();};
        projects.onSaveRequested=[this](juce::String name){saveProject(name);};projects.onOpenRequested=[this](juce::File file){restoreProject(file);};
        studio.draw=[this](juce::Graphics& g){paintStudio(g);};
        mixDock.draw=[this](juce::Graphics& g){paintMixDock(g);};
        viewport.setViewedComponent(&studio,false);viewport.setScrollBarsShown(true,false);viewport.setScrollBarThickness(3);viewport.setScrollOnDragMode(juce::Viewport::ScrollOnDragMode::nonHover);
        for(auto* c:std::initializer_list<juce::Component*>{&deckA,&deckB,&backingWave,&liveWave,&monitor,&latency,&metronome,&voiceFx,&backing,&backingPlay,&sync,&pads})studio.addAndMakeVisible(c);
        for(auto* c:std::initializer_list<juce::Component*>{&record,&recordSet,&addVoice,&crossfader})addAndMakeVisible(c);
        setMode(1);startTimerHz(30);
    }
    ~Impl() override{stopTimer();projectJobs.removeAllJobs(true,-1);setLookAndFeel(nullptr);}
    void setTab(int next)
    {
        rootTab=juce::jlimit(0,2,next);panelOpen=false;
        for(int i=0;i<3;++i)nav[(size_t)i].setToggleState(rootTab==i,juce::dontSendNotification);
        if(rootTab==0){library.setLoadTarget(focusedSource);library.refresh();}if(rootTab==2)projects.refresh();resized();repaint();
    }
    void setMode(int next)
    {
        mode=juce::jlimit(0,3,next);setTab(1);
        for(int i=0;i<3;++i)modes[(size_t)i].setToggleState(mode==i+1||(mode==0&&i==0),juce::dontSendNotification);
        if(mode==3||mode==1)prepareFocusedTools();
        if(mode==1){recordSet.setCaption(processor.isMasterRecording()?"Stop recording":"Record set");recordSet.icon=processor.isMasterRecording()?m::Icon::stop:m::Icon::mic;}
        viewport.setViewPosition(0,0);resized();repaint();
    }
    void openPanel(){panelOpen=true;performance.setEmbedded(false);resized();performance.toFront(false);repaint();}
    void focusSource(int source)
    {
        focusedSource=juce::jlimit(0,3,source);deckA.setDeck(focusedSource);
        if(mode==3)prepareFocusedTools();
        else setMode(1);resized();repaint();
    }
    void toggleSession()
    {
        processor.stopLibraryPreview();
        if(arrangement.isPlaying()){arrangement.togglePlayback();return;}
        if(processor.isPerformanceTransportPlaying()){processor.setPerformanceTransportPlaying(false);return;}
        if(mode==2&&arrangement.hasContent()){arrangement.togglePlayback();return;}
        processor.setPerformanceTransportPlaying(true);
    }
    int focusedChannel() const
    {
        for(int i=0;i<processor.getNumChannels();++i)if(processor.getChannelSlot(i)==focusedSource)return i;
        return -1;
    }
    int ensureFocusedChannel()
    {
        int found=focusedChannel();
        if(found>=0||processor.isMasterRecording())return found;
        // Older saved sessions may contain fewer than the default four sources.
        // Only an explicit load/type choice adds the missing source slots.
        for(int attempt=0;attempt<4&&found<0;++attempt)
        {if(processor.addChannel(ChannelType::trackDeck)<0)break;found=focusedChannel();}
        return found;
    }
    ChannelType focusedType() const {const int ch=focusedChannel();return ch>=0?processor.getChannelType(ch):ChannelType::trackDeck;}
    static juce::String typeName(ChannelType type)
    {
        switch(type){case ChannelType::input:return "Voice";case ChannelType::sampler:return "Sampler";case ChannelType::midiInstrument:return "Instrument";default:return "Track";}
    }
    void prepareFocusedTools()
    {
        const int channel=focusedChannel();const auto type=focusedType();
        if(type==ChannelType::input){performance.showVoice(channel);if(mode==3)performance.revealSection("Tone");}
        else if(type==ChannelType::sampler||type==ChannelType::midiInstrument){performance.showInstrument(channel);if(mode==3)performance.revealSection("Routing");}
        else{performance.showDeck(focusedSource);performance.revealSection(mode==3?"Level":"Cues");}
        sourceType.setCaption(typeName(type));
    }
    void chooseSourceType()
    {
        juce::PopupMenu menu;const bool enabled=!processor.isMasterRecording();
        menu.addItem(1,"Track",enabled,focusedType()==ChannelType::trackDeck);menu.addItem(2,"Voice / microphone",enabled,focusedType()==ChannelType::input);
        menu.addItem(3,"Sampler",enabled,focusedType()==ChannelType::sampler);menu.addItem(4,"Instrument",enabled,focusedType()==ChannelType::midiInstrument);
        if(!enabled)menu.addSectionHeader("Finish capture before changing source type");
        auto safe=juce::Component::SafePointer<Impl>(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(sourceType.isVisible()?&sourceType:&settings),[safe](int choice){if(!safe||choice<1||choice>4)return;
            const auto type=std::array<ChannelType,4>{ChannelType::trackDeck,ChannelType::input,ChannelType::sampler,ChannelType::midiInstrument}[(size_t)choice-1];
            auto change=[safe,type]{if(!safe)return;const int ch=safe->ensureFocusedChannel();if(ch<0||!safe->processor.setChannelType(ch,type)){safe->showStatus("Finish capture before changing this source.");return;}
                safe->processor.setChannelName(ch,typeName(type));
                if(type==ChannelType::input){safe->processor.setInputSourceDispatched(ch,0);safe->processor.setInputLowLatencyDispatched(ch,true);}
                safe->prepareFocusedTools();safe->resized();safe->repaint();};
            if(type==ChannelType::input)MobileAudioSession::requestMicrophone([safe,change](bool granted){if(granted)change();else if(safe)safe->showStatus("Allow microphone access in Settings.");});else change();
        });
    }
    void openDeckTools(int deck){performance.showDeck(deck);openPanel();}
    void openVoiceTools(){withMicrophone([this]{performance.showVoice(inputIndex);openPanel();});}
    void showToolsMenu()
    {
        juce::PopupMenu menu;menu.addItem(1,"Voice & input");menu.addItem(2,"Master & monitoring");menu.addItem(3,"Performance pads");menu.addSeparator();menu.addItem(4,"Source "+sourceLetter(focusedSource)+" tools");menu.addItem(5,"Musical scenes");
        menu.addSeparator();menu.addItem(6,"Save the last 30 seconds",processor.getRetrospectiveSecondsAvailable()>.1&&!processor.isMasterRecording());
        menu.addItem(7,"Change source "+sourceLetter(focusedSource)+" type",!processor.isMasterRecording());
        auto safe=juce::Component::SafePointer<Impl>(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&settings),[safe](int choice){if(!safe)return;switch(choice){case 1:safe->openVoiceTools();break;case 2:safe->performance.showMaster();safe->openPanel();break;case 3:safe->performance.showPads();safe->openPanel();break;case 4:safe->prepareFocusedTools();safe->openPanel();break;case 5:safe->performance.showScene(0);safe->openPanel();break;case 6:safe->saveRetrospective();break;case 7:safe->chooseSourceType();break;default:break;}});
    }
    void saveRetrospective()
    {
        juce::String error;const auto file=store.recordingsDirectory().getNonexistentChildFile("Recovered moment",".wav");
        if(processor.saveRetrospectiveAudio(file,juce::jmin(30.,processor.getRetrospectiveSecondsAvailable()),error)){store.addFile(file,"take");showStatus("Last moment saved to Bounce");}else showStatus(error);
    }
    InputBody* inputBody(){return inputIndex>=0?dynamic_cast<InputBody*>(processor.getChannelBody(inputIndex)):nullptr;}
    void findInput(){inputIndex=-1;for(int i=0;i<processor.getNumChannels();++i)if(processor.getChannelType(i)==ChannelType::input){inputIndex=i;break;}}
    void withMicrophone(std::function<void()> action)
    {
        if(requestingMicrophone)return;requestingMicrophone=true;
        auto safe=juce::Component::SafePointer<Impl>(this);
        MobileAudioSession::requestMicrophone([safe,action=std::move(action)](bool granted){if(!safe)return;safe->requestingMicrophone=false;if(!granted){safe->showStatus("Microphone is unavailable. Allow access in Settings.");return;}safe->findInput();if(safe->inputIndex<0){safe->inputIndex=safe->processor.addChannel(ChannelType::input);if(safe->inputIndex>=0){safe->processor.setChannelName(safe->inputIndex,"Voice");safe->processor.setInputSourceDispatched(safe->inputIndex,0);safe->processor.setInputLowLatencyDispatched(safe->inputIndex,true);}}if(safe->inputIndex<0){safe->showStatus("No free input channel.");return;}action();});
    }
    void toggleRecording(bool voice)
    {
        if(processor.isMasterRecording()){finishRecording();return;}
        if(voice){withMicrophone([this]{startRecording(true);});return;}startRecording(false);
    }
    void startRecording(bool voice)
    {
        processor.stopLibraryPreview();processor.stopArrangement();findInput();
        // Mix capture respects an explicitly armed voice input. Starting a set
        // must not silently disarm the vocalist or alter their monitor route.
        if(voice&&inputIndex>=0)processor.setInputArmedDispatched(inputIndex,true);
        const auto name=(voice?"Voice session ":"Live set ")+juce::Time::getCurrentTime().formatted("%Y-%m-%d %H-%M-%S");
        auto target=store.recordingsDirectory().getNonexistentChildFile(name,".wav");
        if(!processor.beginMasterRecording(target)){showStatus("Couldn't begin recording. Check audio and storage.");return;}
        recordingStartedBacking=voice&&processor.getDeckStemReadiness(0).sourcePlayable&&parameter(processor,"deckAPlay")<.5f;
        if(recordingStartedBacking)setParameter(processor,"deckAPlay",1);
        recordingVisible=true;resized();showStatus(voice?"Recording voice and separate tracks":"Recording your live performance");
    }
    void finishRecording()
    {
        if(!processor.isMasterRecording())return;
        const auto mic=processor.getMicRecordingTarget();const auto mix=processor.stopMasterRecording();
        if(mix.existsAsFile())store.addFile(mix,"set");if(mic.existsAsFile())store.addFile(mic,"take");
        if(recordingStartedBacking)setParameter(processor,"deckAPlay",0);
        recordingStartedBacking=false;recordingVisible=false;
        if(arrangement.openLastCapture()){setMode(2);showStatus("Take saved. Every captured part is ready to edit.");}
        else
        {
            setMode(2);
            // The arrangement already reported why it could not import the take.
            // Keep earlier edits intact; the new WAVs remain available in Bounce.
            if(!arrangement.hasContent()&&mix.existsAsFile()){arrangement.openFile(mix);showStatus("Mix saved to Bounce. Open Takes to recover the latest capture.");}
        }
        // Snapshot immediately; write it off the message thread so the editor stays responsive.
        juce::MemoryBlock state;processor.getStateInformation(state);
        auto edit=arrangement.captureState();if(auto* object=edit.getDynamicObject())object->setProperty("title",projectTitle);
        persistProject("Latest recorded session",std::move(state),std::move(edit),true);
        resized();
    }
    void openFile(const juce::File& file)
    {
        const auto entries=store.getEntries();const auto found=std::find_if(entries.begin(),entries.end(),[&](const auto& e){return e.file==file;});
        arrangement.openFile(file,found!=entries.end()&&found->kind=="take");setMode(2);
    }
    void showStatus(const juce::String& value){status=value;statusUntil=juce::Time::getMillisecondCounterHiRes()+6500;repaint();}
    void saveProject(juce::String name)
    {
        if(processor.isMasterRecording()){projects.setStatus("Finish recording before saving your project.");return;}
        if(projectSavesInFlight>0){projects.setStatus("Your project is still being saved.");return;}
        if(name.trim().isEmpty())name=projectTitle;projectTitle=name.trim();juce::MemoryBlock state;processor.getStateInformation(state);
        auto edit=arrangement.captureState();if(auto* object=edit.getDynamicObject())object->setProperty("title",projectTitle);
        persistProject(projectTitle,std::move(state),std::move(edit),false);
    }
    void persistProject(juce::String title,juce::MemoryBlock state,juce::var edit,bool recovery)
    {
        ++projectSavesInFlight;projects.setStatus("Saving project...");
        auto safe=juce::Component::SafePointer<Impl>(this);
        projectJobs.addJob([this,safe,title,state=std::move(state),edit=std::move(edit),recovery]
        {
            const auto result=store.saveProject(title,state,edit);
            juce::MessageManager::callAsync([safe,result,recovery]
            {
                if(!safe)return;--safe->projectSavesInFlight;
                safe->projects.setStatus(result.wasOk()?"Project saved.":result.getErrorMessage());
                safe->projects.refresh();
                if(result.failed())safe->showStatus((recovery?"Audio saved; project backup failed: ":"Project save failed: ")+result.getErrorMessage());
                safe->repaint();
            });
        });
    }
    void restoreProject(const juce::File& file)
    {
        if(processor.isMasterRecording()){projects.setStatus("Finish recording before opening another project.");return;}
        juce::MemoryBlock state;juce::var edit;juce::StringPairArray remaps;
        const auto loaded=store.restoreProject(file,state,edit,&remaps);if(loaded.failed()){projects.setStatus(loaded.getErrorMessage());return;}
        if(remaps.size()>0&&!processor.remapStateMediaPaths(state,remaps)){projects.setStatus("The project's audio paths couldn't be restored.");return;}
        const auto restored=arrangement.restoreState(edit);if(restored.failed()){projects.setStatus(restored.getErrorMessage());return;}
        processor.stopLibraryPreview();processor.stopArrangement();processor.setStateInformation(state.getData(),(int)state.getSize());
        projectTitle=edit.getProperty("title",file.getFileNameWithoutExtension()).toString();setMode(arrangement.hasContent()?2:0);showStatus("Project opened");
    }
    void shareExport(const juce::File& file)
    {
        if(!file.exists()){showStatus("The export could not be found.");return;}
       #if JUCE_IOS
        shareDialog=juce::ContentSharer::shareFilesScoped({juce::URL(file)},[safe=juce::Component::SafePointer<Impl>(this)](bool success,const juce::String& error){if(safe)safe->showStatus(success?"Export shared":error.isNotEmpty()?error:"Export saved");},this);
       #else
        showStatus("Export saved: "+file.getFileName());
       #endif
    }
    void timerCallback() override
    {
       #if JUCE_IOS
        if(++insetTicks%15==0)
        {
            const auto insets=MobileAudioSession::getSafeAreaInsets(*this);
            if(insets!=lastSafeInsets){if(auto* parent=getParentComponent())parent->resized();resized();repaint();}
        }
       #endif
        findInput();const auto* input=inputBody();const bool recording=processor.isMasterRecording();
        if(recordingVisible!=recording){recordingVisible=recording;resized();}
        const auto transportIcon=(arrangement.isPlaying()||processor.isPerformanceTransportPlaying())?m::Icon::pause:m::Icon::play;
        if(sessionPlay.icon!=transportIcon){sessionPlay.icon=transportIcon;sessionPlay.repaint();}
        mixDock.repaint();
        for(int i=0;i<4;++i)
        {
            auto& tile=*sourceTiles[(size_t)i];tile.playing=parameter(processor,prefix(i)+"Play")>.5f;tile.name=juce::File(processor.getDeckPath(i)).getFileNameWithoutExtension();
            for(int ch=0;ch<processor.getNumChannels();++ch)if(processor.getChannelSlot(ch)==i){const auto type=processor.getChannelType(ch);tile.kind=typeName(type);if(type!=ChannelType::trackDeck)tile.name=processor.getChannelName(ch);tile.playing=tile.playing||processor.getChannelActivity(ch)>.001f;}
            tile.repaint();
        }
        if(rootTab==1&&!panelOpen)
        {
            if(mode==0)
            {
                liveWave.push(input?input->getInputPeak():0.f);backingWave.setFile(juce::File(processor.getDeckPath(0)));backingWave.setPosition(processor.getDeckPlayheadSeconds(0));
                monitor.setToggleState(input&&input->isMonitorEnabled(),juce::dontSendNotification);latency.setToggleState(!input||input->bypassChannelLatency(),juce::dontSendNotification);metronome.setToggleState(processor.isMetronomeEnabled(),juce::dontSendNotification);
                const auto icon=recording?m::Icon::stop:m::Icon::mic;if(record.icon!=icon){record.icon=icon;record.setTitle(recording?"Stop voice recording":"Record voice");record.repaint();}
                backingPlay.icon=parameter(processor,"deckAPlay")>.5f?m::Icon::pause:m::Icon::play;backingPlay.setEnabled(processor.getDeckStemReadiness(0).sourcePlayable);backingPlay.repaint();
                studio.repaint(0,0,studio.getWidth(),65);studio.repaint(voiceRect);
            }
            else if(mode==1)
            {
                deckA.refresh();updating=true;crossfader.setValue(parameter(processor,"crossfader"),juce::dontSendNotification);updating=false;
                const auto caption=recording?"Stop recording":"Record set";if(recordSet.caption!=caption){recordSet.setCaption(caption);recordSet.icon=recording?m::Icon::stop:m::Icon::mic;}
                mixDock.repaint(10,44,mixDock.getWidth()-20,12);
            }
        }
        if(status.isNotEmpty()&&juce::Time::getMillisecondCounterHiRes()>statusUntil){status.clear();repaint();}
    }
    bool compactLayout() const {return getHeight()<700&&getWidth()<600;}
    void paint(juce::Graphics& g) override
    {
        g.fillAll(m::bg);
        if(rootTab==1)
        {
            m::label(g,"S T E M D E C K",{64,(float)safeTop+1,(float)getWidth()-128,23},14,m::text,true,juce::Justification::centred);
            m::label(g,projectTitle,{64,(float)safeTop+25,(float)getWidth()-128,19},11,m::muted,false,juce::Justification::centred);
            auto r=juce::Rectangle<float>(16,(float)safeTop+(compactLayout()?42:52),(float)getWidth()-32,48);g.setColour(m::panel);g.fillRoundedRectangle(r,14);
            if((mode==1||mode==3)&&!panelOpen)
            {
                if(!compactLayout())m::label(g,"SOURCE "+sourceLetter(focusedSource),{18,(float)sourceHeadingY,80,44},11,sourceColour(focusedSource),true);
                if(mode==1&&focusedType()==ChannelType::trackDeck){m::label(g,"A/C",{10,(float)contentBottom-50,32,44},10,m::muted,true);m::label(g,"B/D",{(float)getWidth()-40,(float)contentBottom-50,32,44},10,m::muted,true);}
            }
        }
        g.setColour(m::panel);g.fillRect(0,navTop,getWidth(),getHeight()-navTop);g.setColour(m::line);g.drawHorizontalLine(navTop,0,(float)getWidth());
    }
    void paintOverChildren(juce::Graphics& g) override
    {
        if(status.isEmpty() || panelOpen) return;
        // Keep feedback visible above child views without covering the dock or
        // recording controls. This overlay never intercepts a touch.
        auto a=juce::Rectangle<float>(12,(float)safeTop+4,(float)getWidth()-24,44);
        g.setColour(m::raised);g.fillRoundedRectangle(a,12);
        g.setColour(m::line);g.drawRoundedRectangle(a.reduced(.5f),12,1);
        m::label(g,status,a.reduced(12,4),12,m::text,false,juce::Justification::centred);
    }
    void paintStudio(juce::Graphics& g)
    {
        const int w=studio.getWidth(),h=studio.getHeight();
        if(mode==0)
        {
            const bool recording=processor.isMasterRecording();const auto rate=processor.getRecordingSampleRate();const auto seconds=recording&&rate>0?processor.getRecordedSamples()/rate:0.;
            m::label(g,recording?"RECORDING":"READY TO RECORD",{16,0,(float)w-32,22},10,recording?m::coral:m::muted,true,juce::Justification::centred);
            m::label(g,m::time(seconds)+"."+juce::String((int)(seconds*10)%10),{16,23,(float)w-32,38},30,m::text,true,juce::Justification::centred);
            m::card(g,voiceRect.toFloat());m::drawIcon(g,m::Icon::mic,voiceRect.toFloat().withTrimmedLeft(14).withTrimmedTop(13).withSize(24,24),m::coral);
            m::label(g,"Voice",{(float)voiceRect.getX()+48,(float)voiceRect.getY()+11,90,23},16,m::text,true);
            const auto* input=inputBody();m::label(g,input&&input->isConnected()?MobileAudioSession::getRouteDescription():"Tap record to connect your microphone",{(float)voiceRect.getX()+16,(float)voiceRect.getY()+41,(float)voiceRect.getWidth()-32,18},11,m::muted);
            const float peak=input?input->getInputPeak():0;auto meter=voiceRect.toFloat().reduced(16).withTrimmedTop(49).withHeight(7);g.setColour(m::line);g.fillRoundedRectangle(meter,3);g.setColour(input&&input->isClipping()?m::coral:m::mint);g.fillRoundedRectangle(meter.withWidth(meter.getWidth()*juce::jlimit(0.f,1.f,std::sqrt(peak))),3);
            m::label(g,input&&input->isClipping()?"Clipping / lower input":"INPUT",{(float)voiceRect.getX()+16,(float)voiceRect.getBottom()-18,180,12},9,input&&input->isClipping()?m::coral:m::muted);
            m::card(g,backingRect.toFloat());m::drawIcon(g,m::Icon::music,{(float)backingRect.getX()+14,(float)backingRect.getY()+12,24,24},m::mint);
            const auto path=processor.getDeckPath(0);m::label(g,path.isNotEmpty()?juce::File(path).getFileNameWithoutExtension():"Add a backing track",{(float)backingRect.getX()+46,(float)backingRect.getY()+10,(float)backingRect.getWidth()-114,22},14,m::text,true);
            m::label(g,path.isNotEmpty()?deckInfo(processor,0):"Choose a track from Bounce",{(float)backingRect.getX()+46,(float)backingRect.getY()+32,(float)backingRect.getWidth()-114,16},10,m::muted);
        }
    }
    void paintMixDock(juce::Graphics& g)
    {
        g.fillAll(m::panel);g.setColour(m::line);g.drawHorizontalLine(0,0.f,(float)getWidth());
        const auto clock=processor.getTransportSnapshot();
        const auto seconds=processor.getRecordedSamples()/juce::jmax(1.,processor.getRecordingSampleRate());
        const auto caption=processor.isMasterRecording()?"CAPTURING  "+m::time(seconds):juce::String(clock.bpm,0)+" BPM   /   "+((arrangement.isPlaying()||processor.isPerformanceTransportPlaying())?"PLAYING":"SESSION READY");
        m::label(g,caption,{16,2,(float)getWidth()-32,20},10,processor.isMasterRecording()?m::coral:m::muted,true);
        auto meter=juce::Rectangle<float>((float)getWidth()-96,10,80,3);g.setColour(m::line);g.fillRoundedRectangle(meter,1);
        const float peak=juce::jmax(processor.getMasterPeak(0),processor.getMasterPeak(1));g.setColour(peak>.99?m::coral:m::mint);g.fillRoundedRectangle(meter.withWidth(meter.getWidth()*juce::jlimit(0.f,1.f,std::sqrt(peak))),1);
    }
    void resized() override
    {
        if(getWidth()<=0||getHeight()<=0)return;safeTop=10;int safeBottom=10;
       #if JUCE_IOS
        lastSafeInsets=MobileAudioSession::getSafeAreaInsets(*this);safeTop=juce::jmax(10,lastSafeInsets.getTop());safeBottom=juce::jmax(0,lastSafeInsets.getBottom());
       #else
        const auto previewTop=juce::SystemStats::getEnvironmentVariable("STEMDECK_PREVIEW_SAFE_TOP",{}),previewBottom=juce::SystemStats::getEnvironmentVariable("STEMDECK_PREVIEW_SAFE_BOTTOM",{});if(previewTop.isNotEmpty())safeTop=juce::jlimit(0,100,previewTop.getIntValue());if(previewBottom.isNotEmpty())safeBottom=juce::jlimit(0,80,previewBottom.getIntValue());
       #endif
        const int w=getWidth();const bool wide=w>=900,compact=compactLayout();const int dockHeight=compact?64:76;navTop=getHeight()-(compact?48:64)-safeBottom;
        contentBottom=navTop-dockHeight;const int transportY=contentBottom+(compact?18:25);
        mixDock.setVisible(true);mixDock.setBounds(0,contentBottom,w,dockHeight);
        sessionPlay.setBounds(16,transportY,54,44);
        sessionPlay.setVisible(true);
        recordSet.setVisible(mode!=0&&!recordingVisible);recordSet.setBounds(78,transportY,w-152,44);
        record.setVisible(mode==0&&!recordingVisible);record.setBounds(78,transportY,w-152,44);record.circular=false;record.setCaption("Record voice");
        stopCapture.setVisible(recordingVisible);stopCapture.setBounds(78,transportY,w-152,44);
        stopCapture.setCaption("Finish capture");stopCapture.setTitle("Stop recording and open editable take");
        addVoice.setVisible(true);addVoice.setBounds(w-66,transportY,50,44);addVoice.setCaption("Voice");addVoice.icon=m::Icon::mic;addVoice.stacked=true;addVoice.setTitle("Record a voice performance");
        for(int i=0;i<3;++i){nav[(size_t)i].setBounds(12+i*(w-24)/3,navTop,(w-24)/3,compact?44:60);modes[(size_t)i].setVisible(rootTab==1&&!panelOpen);modes[(size_t)i].setBounds(20+i*(w-40)/3,safeTop+(compact?44:54),(w-40)/3,44);}
        library.setVisible(rootTab==0&&!panelOpen);projects.setVisible(rootTab==2&&!panelOpen);
        settings.setVisible(rootTab==1&&!panelOpen);projectButton.setVisible(rootTab==1&&!panelOpen);projectButton.setBounds(12,safeTop,44,44);settings.setBounds(w-60,safeTop,44,44);
        library.setBounds(0,safeTop,w,contentBottom-safeTop);projects.setBounds(0,safeTop,w,contentBottom-safeTop);
        const bool sourceView=rootTab==1&&(mode==1||mode==3)&&!panelOpen;
        const bool trackSource=focusedType()==ChannelType::trackDeck;
        const int sourceY=safeTop+(compact?92:108),tileHeight=wide?90:compact?44:56;
        for(int i=0;i<4;++i){auto& tile=*sourceTiles[(size_t)i];tile.setVisible(sourceView);tile.selected=focusedSource==i;tile.setBounds(16+i*(w-26)/4,sourceY,(w-50)/4,tileHeight);}
        sourceHeadingY=sourceY+tileHeight+4;
        sourceType.setVisible(sourceView&&!compact);sourceType.setBounds(w-128,sourceHeadingY,112,44);
        masterQuick.setVisible(sourceView&&!compact);masterQuick.setBounds(100,sourceHeadingY,84,44);
        const bool cross=sourceView&&mode==1&&trackSource;crossfader.setVisible(cross);crossfader.setBounds(44,contentBottom-50,w-88,44);
        const int bodyTop=sourceHeadingY+(compact?0:48),bodyBottom=contentBottom-(cross?(compact?50:54):4);
        const int focusWidth=wide?(w-36)*3/5:w;
        viewport.setVisible(rootTab==1&&(mode==0||(mode==1&&trackSource))&&!panelOpen);
        const int top=mode==0?safeTop+(compact?96:108):bodyTop;
        viewport.setBounds(0,top,focusWidth,juce::jmax(1,(mode==1?bodyBottom-50:contentBottom)-top));
        studio.setSize(focusWidth,mode==0?juce::jmax(viewport.getHeight(),385):juce::jmax(viewport.getHeight(),198));
        deckA.setVisible(sourceView&&mode==1&&trackSource);deckB.setVisible(false);sync.setVisible(false);pads.setVisible(false);
        deckA.setBounds(16,0,focusWidth-32,studio.getHeight());
        sourceActions.setVisible(sourceView&&mode==1&&trackSource);sourceActions.setBounds(16,bodyBottom-46,focusWidth-32,44);
        const int actionWidth=(sourceActions.getWidth()-20)/6;for(int i=0;i<6;++i)quickTools[(size_t)i].setBounds(i*(actionWidth+4),0,actionWidth,44);
        for(auto* c:std::initializer_list<juce::Component*>{&liveWave,&backingWave,&monitor,&latency,&metronome,&voiceFx,&backing,&backingPlay})c->setVisible(rootTab==1&&mode==0&&!panelOpen);
        if(mode==0)
        {
            const int h=studio.getHeight();liveWave.setBounds(16,61,w-32,juce::jmax(44,h-340));const int y=liveWave.getBottom()+10;voiceRect={16,y,w-32,90};backingRect={16,y+100,w-32,94};voiceFx.setBounds(w-92,y+3,72,44);
            backing.setBounds(18,backingRect.getY()+2,w-90,49);backingPlay.setBounds(w-74,backingRect.getY()+9,44,44);backingWave.setBounds(30,backingRect.getY()+50,w-60,44);
            const int optionY=backingRect.getBottom()+10,optionW=(w-48)/3;monitor.setBounds(16,optionY,optionW,62);latency.setBounds(24+optionW,optionY,optionW,62);metronome.setBounds(32+2*optionW,optionY,optionW,62);
        }
        arrangement.setVisible(rootTab==1&&mode==2&&!panelOpen);arrangement.setBounds(0,safeTop+(compact?96:108),w,juce::jmax(1,contentBottom-safeTop-(compact?100:112)));
        const bool inspector=sourceView&&(mode==3||wide||!trackSource);
        performance.setVisible(panelOpen||inspector);
        performance.setEmbedded(!panelOpen);
        if(panelOpen)performance.setBounds(0,safeTop,w,contentBottom-safeTop);
        else if(inspector){const bool full=mode==3||!trackSource;performance.setBounds(full?0:focusWidth,bodyTop,full?w:w-focusWidth,juce::jmax(1,bodyBottom-bodyTop));}
        if(panelOpen)performance.toFront(false);
        mixDock.toFront(false);sessionPlay.toFront(false);recordSet.toFront(false);record.toFront(false);stopCapture.toFront(false);addVoice.toFront(false);
    }
    struct Surface final:juce::Component{std::function<void(juce::Graphics&)> draw;void paint(juce::Graphics& g)override{if(draw)draw(g);}};
    MainPluginProcessor& processor;m::LookAndFeel look;juce::AudioFormatManager formats;juce::AudioThumbnailCache cache{64};
    MobileLibraryStore store;juce::ThreadPool projectJobs{1};MobileLibraryView library;MobileProjectsView projects;MobileArrangementView arrangement;MobilePerformancePanel performance;
    Surface studio,mixDock;juce::Viewport viewport;DeckCard deckA,deckB;Waveform backingWave;LiveWaveform liveWave;
    std::array<m::TouchButton,3> nav,modes;
    std::array<std::unique_ptr<SourceTile>,4> sourceTiles;
    std::array<m::TouchButton,6> quickTools;
    m::TouchButton sourceType,masterQuick{"Master"},sessionPlay{{},m::Icon::play};
    Surface sourceActions;
    int focusedSource=0,sourceHeadingY=0;
    m::TouchButton projectButton{{},m::Icon::folder},settings{{},m::Icon::settings},record{{},m::Icon::mic},monitor{"Monitor"},latency{"Direct"},metronome{"Metronome"},voiceFx{"FX",m::Icon::fx},backing,backingPlay{{},m::Icon::play};
    m::TouchButton sync{"Sync A to B",m::Icon::link},pads{"Pads"},recordSet{"Record set",m::Icon::mic},addVoice{"Add voice",m::Icon::plus},stopCapture{"Stop",m::Icon::stop};
    juce::Slider crossfader;juce::ScopedMessageBox shareDialog;juce::Rectangle<int> voiceRect,backingRect;
    juce::BorderSize<int> lastSafeInsets;int insetTicks=0;
    int projectSavesInFlight=0;
    int rootTab=1,mode=0,inputIndex=-1,safeTop=10,navTop=750,contentBottom=750;
    bool requestingMicrophone=false,updating=false,recordingStartedBacking=false,addingToEdit=false,recordingVisible=false,panelOpen=false;
    double statusUntil=0;juce::String projectTitle="Untitled session",status;
};

MobilePluginEditor::MobilePluginEditor(MainPluginProcessor& processor):juce::AudioProcessorEditor(processor),impl(std::make_unique<Impl>(processor))
{setOpaque(true);addAndMakeVisible(*impl);setSize(390,844);}
MobilePluginEditor::~MobilePluginEditor()=default;
void MobilePluginEditor::paint(juce::Graphics& g){g.fillAll(m::bg);}
void MobilePluginEditor::resized()
{
    if(!impl)return;auto bounds=getLocalBounds();
   #if JUCE_IOS
    const auto insets=MobileAudioSession::getSafeAreaInsets(*this);
    bounds=bounds.withTrimmedLeft(insets.getLeft()).withTrimmedRight(insets.getRight());
   #endif
    impl->setBounds(bounds);
}
void MobilePluginEditor::setRootTabForPreview(int tab){impl->setTab(tab);}
void MobilePluginEditor::setStudioModeForPreview(int mode){impl->setMode(mode);}
void MobilePluginEditor::focusSourceForPreview(int slot){impl->focusSource(slot);}
void MobilePluginEditor::openStemSheetForPreview(int deck){impl->setMode(1);impl->openDeckTools(juce::jlimit(0,3,deck));impl->performance.revealSection("Stems");}
void MobilePluginEditor::openAudioInEditor(const juce::File& file){impl->openFile(file);}
void MobilePluginEditor::openLibraryEntryForPreview(const juce::File& file){impl->setTab(0);impl->library.showEntry(file);}
void MobilePluginEditor::openVoiceToolsForPreview(){impl->findInput();impl->performance.showVoice(impl->inputIndex);impl->openPanel();}
void MobilePluginEditor::openPadsForPreview(){impl->performance.showPads();impl->openPanel();}
void MobilePluginEditor::openMasterForPreview(){impl->performance.showMaster();impl->openPanel();}

void MobilePluginEditor::revealPerformanceSectionForPreview(const juce::String& section){impl->performance.revealSection(section);}
