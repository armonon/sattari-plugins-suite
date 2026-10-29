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
        : processor(p),deck(d),wave(f,c,"Deck "+juce::String(d==0?"A":"B")),play({},m::Icon::play),cue("CUE"),more({},m::Icon::more),load({},m::Icon::plus)
    {
        addAndMakeVisible(wave);wave.setOnSeekRequest([this](double seconds){processor.seekDeckSeconds(deck,seconds);});wave.setOnBrowseRequest([this]{if(onLoad)onLoad(deck);});wave.setShowDropHint(false);wave.setViewportIgnoreDragFlag(true);wave.setTitle("Deck waveform. Drag to seek. Open tools for stems, cues and loops.");
        for(auto* button:{&play,&cue,&more,&load})addAndMakeVisible(button);
        play.setTitle("Play or pause deck "+juce::String(deck==0?"A":"B"));cue.setTitle("Return to the start");more.setTitle("Open deck "+juce::String(deck==0?"A":"B")+" tools");load.setTitle("Choose a track");
        play.filled=true;play.accent=deck==0?m::mint:m::lilac;play.onClick=[this]{playDeck(processor,deck);refresh();};
        cue.onClick=[this]{setParameter(processor,prefix(deck)+"Play",0);processor.rewindDeck(deck);};
        more.quiet=true;more.onClick=[this]{if(onMore)onMore(deck);};
        load.quiet=true;load.onClick=[this]{if(onLoad)onLoad(deck);};
        for(int i=0;i<4;++i)
        {
            auto& b=stems[(size_t)i];b.setCaption(stemNames[(size_t)i]);b.icon=stemIcons[(size_t)i];b.accent=stemColours[(size_t)i];b.stacked=true;
            b.onClick=[this,i]{const int stem=stemOrder[(size_t)i];processor.setStemMutedDispatched(deck,stem,!processor.isStemMuted(deck,stem));refresh();};addAndMakeVisible(b);
        }
    }
    std::function<void(int)> onMore,onLoad;
    void refresh()
    {
        const auto next=processor.getDeckPath(deck);
        if(path!=next){path=next;wave.setFile(juce::File(path));repaint();}
        wave.setPlaybackState(processor.getDeckPlayheadSeconds(deck),processor.getDeckTotalSeconds(deck),parameter(processor,prefix(deck)+"Play")>.5f);
        const auto now=juce::Time::getMillisecondCounter();
        if(now-lastMarkers>400){lastMarkers=now;wave.setBeatGridSeconds(processor.getDeckBeatGridSeconds(deck));std::array<WaveformDisplay::HotCue,8> cues;for(int i=0;i<8;++i){cues[(size_t)i].seconds=processor.getHotCue(deck,i);cues[(size_t)i].colour=stemColours[(size_t)(i%4)];}wave.setHotCues(cues);wave.setLoopRegion(processor.getDeckLoopInSeconds(deck),processor.getDeckLoopOutSeconds(deck),processor.isDeckLoopActive(deck));}
        const bool playing=parameter(processor,prefix(deck)+"Play")>.5f;
        if((play.icon==m::Icon::pause)!=playing){play.icon=playing?m::Icon::pause:m::Icon::play;play.repaint();}
        const auto state=processor.getDeckStemReadiness(deck);
        if(status!=state.detail){status=state.detail;repaint();}
        play.setEnabled(state.sourcePlayable);cue.setEnabled(state.sourcePlayable);
        for(int i=0;i<4;++i){auto& b=stems[(size_t)i];b.setEnabled(state.controlsReady||processor.isStemMuted(deck,stemOrder[(size_t)i]));b.setToggleState(state.controlsReady&&!processor.isStemMuted(deck,stemOrder[(size_t)i]),juce::dontSendNotification);}
    }
    void paint(juce::Graphics& g) override
    {
        auto a=getLocalBounds().toFloat();m::card(g,a);
        const auto accent=deck==0?m::mint:m::lilac;
        const bool compact=getHeight()<210;const float badgeY=compact?7.f:14.f;
        g.setColour(accent.withAlpha(.15f));g.fillRoundedRectangle(14,badgeY,30,30,9);
        m::label(g,deck==0?"A":"B",{14,badgeY,30,30},16,accent,true,juce::Justification::centred);
        m::label(g,path.isNotEmpty()?juce::File(path).getFileNameWithoutExtension():"Add a track",{54,11,(float)getWidth()-145,24},16,m::text,true);
        if(!compact)m::label(g,path.isNotEmpty()?deckInfo(processor,deck):"Your next idea starts here",{54,35,(float)getWidth()-125,17},11,m::muted);
        m::label(g,m::time(processor.getDeckPlayheadSeconds(deck))+"  /  "+m::time(processor.getDeckTotalSeconds(deck)),{16, (float)getHeight()-49,(float)getWidth()-172,18},11,m::muted);
        const auto state=processor.getDeckStemReadiness(deck);
        auto detail=state.state==MainPluginProcessor::StemReadinessState::preparing?"Preparing stems / "+juce::String((int)(state.progress*100))+"%":state.controlsReady?"4 stems ready":state.sourcePlayable?(state.state==MainPluginProcessor::StemReadinessState::partial?"Preparing this position":"Original audio / stems not ready"):"Ready when you are";
        m::label(g,detail,{16,(float)getHeight()-28,(float)getWidth()-155,18},10,state.controlsReady?m::mint:m::muted);
    }
    void resized() override
    {
        const int w=getWidth();const bool compact=getHeight()<210;
        more.setBounds(w-48,compact?0:8,44,44);load.setBounds(w-92,compact?0:8,44,44);
        wave.setBounds(14,compact?44:49,w-28,juce::jmax(44,getHeight()-166));
        const int y=getHeight()-(compact?105:111),gap=6,width=(w-28-3*gap)/4;
        for(int i=0;i<4;++i)stems[(size_t)i].setBounds(14+i*(width+gap),y,width,compact?44:48);
        cue.setBounds(w-136,getHeight()-51,62,44);play.setBounds(w-68,getHeight()-51,54,44);
    }
private:
    MainPluginProcessor& processor;int deck;
    WaveformDisplay wave;
    juce::uint32 lastMarkers=0;
    m::TouchButton play,cue,more,load;
    std::array<m::TouchButton,4> stems;
    juce::String path,status;
};

}

struct MobilePluginEditor::Impl final : public juce::Component, private juce::Timer
{
    explicit Impl(MainPluginProcessor& p)
        : processor(p), library(p,store),projects(store),arrangement(p,store),performance(p),
          deckA(p,0,formats,cache),deckB(p,1,formats,cache),backingWave(formats,cache)
    {
        formats.registerBasicFormats();setLookAndFeel(&look);
        for(auto* c:std::initializer_list<juce::Component*>{&library,&projects,&arrangement,&viewport,&mixDock,&projectButton,&settings,&stopCapture})addAndMakeVisible(c);
        addChildComponent(performance);performance.setLibraryStore(&store);
        performance.onClose=[this]{panelOpen=false;resized();repaint();};
        for(int i=0;i<3;++i)
        {
            auto& b=nav[(size_t)i];b.setCaption(juce::StringArray{"Bounce","Studio","Projects"}[i]);b.icon=std::array<m::Icon,3>{m::Icon::music,m::Icon::waveform,m::Icon::folder}[(size_t)i];b.stacked=true;b.quiet=true;b.navigation=true;b.onClick=[this,i]{setTab(i);};addAndMakeVisible(b);
            auto& modeButton=modes[(size_t)i];modeButton.setCaption(juce::StringArray{"Record","Mix","Edit"}[i]);modeButton.quiet=true;modeButton.segment=true;modeButton.onClick=[this,i]{setMode(i);};addAndMakeVisible(modeButton);
        }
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
        configureSlider(crossfader,0,1,.001);crossfader.setName("Crossfader");crossfader.setTitle("Crossfader between A and B");crossfader.onValueChange=[this]{if(!updating)setParameter(processor,"crossfader",(float)crossfader.getValue());};
        deckA.onMore=deckB.onMore=[this](int deck){openDeckTools(deck);};
        deckA.onLoad=deckB.onLoad=[this](int deck){setTab(0);showStatus("Choose audio for Deck "+juce::String(deck==0?"A":"B"));};
        library.onLoadDeck=[this](juce::File file,int deck){if(addingToEdit){addingToEdit=false;openFile(file);return;}processor.loadDeckFileAsync(deck,file);setMode(1);};
        library.onRecordOver=[this](juce::File file){addingToEdit=false;processor.loadDeckFileAsync(0,file);setMode(0);};
        library.onEditFile=[this](juce::File file){addingToEdit=false;openFile(file);};
        library.onShowProjects=[this]{setTab(2);};
        arrangement.onAddAudio=[this]{addingToEdit=true;setTab(0);showStatus("Choose audio to add to your timeline");};
        arrangement.onStatus=[this](juce::String text){showStatus(text);};
        arrangement.onExport=[this](juce::File file){if(file.hasFileExtension("wav")){store.addFile(file,"set");setTab(0);library.showEntry(file);showStatus("Export saved to Bounce");}else shareExport(file);};
        projects.onSaveRequested=[this](juce::String name){saveProject(name);};projects.onOpenRequested=[this](juce::File file){restoreProject(file);};
        studio.draw=[this](juce::Graphics& g){paintStudio(g);};
        mixDock.draw=[this](juce::Graphics& g){paintMixDock(g);};
        viewport.setViewedComponent(&studio,false);viewport.setScrollBarsShown(true,false);viewport.setScrollBarThickness(3);viewport.setScrollOnDragMode(juce::Viewport::ScrollOnDragMode::nonHover);
        for(auto* c:std::initializer_list<juce::Component*>{&deckA,&deckB,&backingWave,&liveWave,&monitor,&latency,&metronome,&voiceFx,&backing,&backingPlay,&sync,&pads})studio.addAndMakeVisible(c);
        for(auto* c:std::initializer_list<juce::Component*>{&record,&recordSet,&addVoice,&crossfader})mixDock.addAndMakeVisible(c);
        setMode(0);startTimerHz(30);
    }
    ~Impl() override{stopTimer();projectJobs.removeAllJobs(true,-1);setLookAndFeel(nullptr);}
    void setTab(int next)
    {
        rootTab=juce::jlimit(0,2,next);panelOpen=false;
        for(int i=0;i<3;++i)nav[(size_t)i].setToggleState(rootTab==i,juce::dontSendNotification);
        if(rootTab==0)library.refresh();if(rootTab==2)projects.refresh();resized();repaint();
    }
    void setMode(int next)
    {
        mode=juce::jlimit(0,2,next);setTab(1);
        for(int i=0;i<3;++i)modes[(size_t)i].setToggleState(mode==i,juce::dontSendNotification);
        if(mode==1){recordSet.setCaption(processor.isMasterRecording()?"Stop recording":"Record set");recordSet.icon=processor.isMasterRecording()?m::Icon::stop:m::Icon::mic;}
        viewport.setViewPosition(0,0);resized();repaint();
    }
    void openPanel(){panelOpen=true;resized();performance.toFront(false);repaint();}
    void openDeckTools(int deck){performance.showDeck(deck);openPanel();}
    void openVoiceTools(){withMicrophone([this]{performance.showVoice(inputIndex);openPanel();});}
    void showToolsMenu()
    {
        juce::PopupMenu menu;menu.addItem(1,"Voice & input");menu.addItem(2,"Master & monitoring");menu.addItem(3,"Performance pads");menu.addSeparator();menu.addItem(4,"Deck A — cues, loops, effects");menu.addItem(5,"Deck B — cues, loops, effects");
        menu.addSeparator();menu.addItem(6,"Save the last 30 seconds",processor.getRetrospectiveSecondsAvailable()>.1&&!processor.isMasterRecording());
        auto safe=juce::Component::SafePointer<Impl>(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&settings),[safe](int choice){if(!safe)return;switch(choice){case 1:safe->openVoiceTools();break;case 2:safe->performance.showMaster();safe->openPanel();break;case 3:safe->performance.showPads();safe->openPanel();break;case 4:safe->openDeckTools(0);break;case 5:safe->openDeckTools(1);break;case 6:safe->saveRetrospective();break;default:break;}});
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
        ++projectSavesInFlight;projects.setStatus("Saving project…");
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
        if(recording)repaint(0,contentBottom,getWidth(),navTop-contentBottom);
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
                deckA.refresh();deckB.refresh();updating=true;crossfader.setValue(parameter(processor,"crossfader"),juce::dontSendNotification);updating=false;
                const auto caption=recording?"Stop recording":"Record set";if(recordSet.caption!=caption){recordSet.setCaption(caption);recordSet.icon=recording?m::Icon::stop:m::Icon::mic;}
                mixDock.repaint(10,44,mixDock.getWidth()-20,12);
            }
        }
        if(status.isNotEmpty()&&juce::Time::getMillisecondCounterHiRes()>statusUntil){status.clear();repaint();}
    }
    void paint(juce::Graphics& g) override
    {
        g.fillAll(m::bg);
        if(rootTab==1)
        {
            m::label(g,"S T E M D E C K",{64,(float)safeTop+5,(float)getWidth()-128,24},15,m::text,true,juce::Justification::centred);
            m::label(g,projectTitle,{64,(float)safeTop+31,(float)getWidth()-128,23},12,m::muted,false,juce::Justification::centred);
            auto r=juce::Rectangle<float>(16,(float)safeTop+64,(float)getWidth()-32,48);g.setColour(m::panel);g.fillRoundedRectangle(r,14);g.setColour(m::line);g.drawRoundedRectangle(r,14,1);
        }
        if(recordingVisible)
        {
            auto r=juce::Rectangle<float>(0,(float)contentBottom,(float)getWidth(),(float)navTop-contentBottom);g.setColour(m::panel);g.fillRect(r);g.setColour(m::coral);g.fillEllipse(16,r.getY()+15,7,7);
            const auto rate=processor.getRecordingSampleRate();const auto seconds=rate>0?processor.getRecordedSamples()/rate:0;
            m::label(g,"Recording  "+m::time(seconds),{30,r.getY()+3,(float)getWidth()-130,27},13,m::coral,true);
            const int dropped=processor.getRecorderDroppedBlockCount();m::label(g,dropped>0?"Audio drops: "+juce::String(dropped):"Separate tracks + mix",{16,r.getY()+29,(float)getWidth()-100,17},10,dropped>0?m::coral:m::muted);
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
            m::label(g,input&&input->isClipping()?"Clipping — lower input":"INPUT",{(float)voiceRect.getX()+16,(float)voiceRect.getBottom()-18,180,12},9,input&&input->isClipping()?m::coral:m::muted);
            m::card(g,backingRect.toFloat());m::drawIcon(g,m::Icon::music,{(float)backingRect.getX()+14,(float)backingRect.getY()+12,24,24},m::mint);
            const auto path=processor.getDeckPath(0);m::label(g,path.isNotEmpty()?juce::File(path).getFileNameWithoutExtension():"Add a backing track",{(float)backingRect.getX()+46,(float)backingRect.getY()+10,(float)backingRect.getWidth()-114,22},14,m::text,true);
            m::label(g,path.isNotEmpty()?deckInfo(processor,0):"Choose a track from Bounce",{(float)backingRect.getX()+46,(float)backingRect.getY()+32,(float)backingRect.getWidth()-114,16},10,m::muted);
        }
    }
    void paintMixDock(juce::Graphics& g)
    {
        g.fillAll(m::bg);const int w=mixDock.getWidth();
        if(mode==0)
        {
            m::label(g,processor.isMasterRecording()?"Finish recording to edit every part":"Record your voice. Keep the moment.",{16,82,(float)w-32,18},11,m::muted,false,juce::Justification::centred);
            return;
        }
        m::label(g,"A",{16,0,22,44},14,m::mint,true,juce::Justification::centred);m::label(g,"B",{(float)w-38,0,22,44},14,m::lilac,true,juce::Justification::centred);
        const float peak=juce::jmax(processor.getMasterPeak(0),processor.getMasterPeak(1));auto meter=juce::Rectangle<float>(45,48,(float)w-90,3);g.setColour(m::line);g.fillRoundedRectangle(meter,1.5f);g.setColour(peak>=.99f?m::coral:m::mint);g.fillRoundedRectangle(meter.withWidth(meter.getWidth()*juce::jlimit(0.f,1.f,std::sqrt(peak))),1.5f);
    }
    void resized() override
    {
        if(getWidth()<=0||getHeight()<=0)return;safeTop=10;int safeBottom=10;
       #if JUCE_IOS
        lastSafeInsets=MobileAudioSession::getSafeAreaInsets(*this);safeTop=juce::jmax(10,lastSafeInsets.getTop());safeBottom=juce::jmax(10,lastSafeInsets.getBottom());
       #else
        const auto previewTop=juce::SystemStats::getEnvironmentVariable("STEMDECK_PREVIEW_SAFE_TOP",{}),previewBottom=juce::SystemStats::getEnvironmentVariable("STEMDECK_PREVIEW_SAFE_BOTTOM",{});if(previewTop.isNotEmpty())safeTop=juce::jlimit(0,100,previewTop.getIntValue());if(previewBottom.isNotEmpty())safeBottom=juce::jlimit(0,80,previewBottom.getIntValue());
       #endif
        const int w=getWidth();navTop=getHeight()-68-safeBottom;contentBottom=navTop-(recordingVisible?52:0);
        for(int i=0;i<3;++i){nav[(size_t)i].setBounds(12+i*(w-24)/3,navTop+4,(w-24)/3,60);modes[(size_t)i].setVisible(rootTab==1&&!panelOpen);modes[(size_t)i].setBounds(20+i*(w-40)/3,safeTop+66,(w-40)/3,44);}
        stopCapture.setVisible(recordingVisible);stopCapture.setBounds(w-85,contentBottom+4,73,44);
        library.setVisible(rootTab==0&&!panelOpen);projects.setVisible(rootTab==2&&!panelOpen);settings.setVisible(rootTab==1&&!panelOpen);projectButton.setVisible(rootTab==1&&!panelOpen);projectButton.setBounds(12,safeTop+7,44,44);settings.setBounds(w-60,safeTop+7,44,44);
        library.setBounds(0,safeTop,w,contentBottom-safeTop);projects.setBounds(0,safeTop,w,contentBottom-safeTop);
        const int top=safeTop+114,available=juce::jmax(1,contentBottom-top-8);
        arrangement.setVisible(rootTab==1&&mode==2&&!panelOpen);arrangement.setBounds(0,top,w,available);
        const int dockHeight=mode==1?120:110;
        viewport.setVisible(rootTab==1&&mode!=2&&!panelOpen);viewport.setBounds(0,top,w,juce::jmax(1,available-dockHeight));
        mixDock.setVisible(rootTab==1&&mode!=2&&!panelOpen);mixDock.setBounds(0,contentBottom-dockHeight,w,dockHeight-8);
        const int h=mode==1?juce::jmax(viewport.getHeight(),440):juce::jmax(viewport.getHeight(),385);studio.setSize(w,h);
        auto visible=[&](juce::Component& c,int target){c.setVisible(rootTab==1&&mode==target&&!panelOpen);};
        for(auto* c:std::initializer_list<juce::Component*>{&deckA,&deckB,&crossfader,&sync,&pads,&recordSet,&addVoice})visible(*c,1);
        for(auto* c:std::initializer_list<juce::Component*>{&liveWave,&backingWave,&record,&monitor,&latency,&metronome,&voiceFx,&backing,&backingPlay})visible(*c,0);
        if(mode==0)
        {
            liveWave.setBounds(16,61,w-32,juce::jmax(44,h-340));const int y=liveWave.getBottom()+10;voiceRect={16,y,w-32,90};backingRect={16,y+100,w-32,94};voiceFx.setBounds(w-92,y+3,72,44);
            backing.setBounds(18,backingRect.getY()+2,w-90,49);backingPlay.setBounds(w-74,backingRect.getY()+9,44,44);backingWave.setBounds(30,backingRect.getY()+50,w-60,44);
            const int optionY=backingRect.getBottom()+10,gap=8,optionW=(w-48)/3;monitor.setBounds(16,optionY,optionW,62);latency.setBounds(24+optionW,optionY,optionW,62);metronome.setBounds(32+2*optionW,optionY,optionW,62);record.setBounds(w/2-36,4,72,72);
        }
        else if(mode==1)
        {
            const int cardH=(h-48)/2;deckA.setBounds(16,0,w-32,cardH);deckB.setBounds(16,cardH+48,w-32,cardH);
            sync.setBounds(16,cardH+2,(w-40)*2/3,44);pads.setBounds(24+(w-40)*2/3,cardH+2,(w-40)/3,44);
            crossfader.setBounds(43,0,w-86,44);recordSet.setBounds(16,58,(w-40)/2,50);addVoice.setBounds(24+(w-40)/2,58,(w-40)/2,50);
        }
        performance.setVisible(panelOpen);performance.setBounds(0,safeTop,w,contentBottom-safeTop);if(panelOpen)performance.toFront(false);if(recordingVisible)stopCapture.toFront(false);
    }
    struct Surface final:juce::Component{std::function<void(juce::Graphics&)> draw;void paint(juce::Graphics& g)override{if(draw)draw(g);}};
    MainPluginProcessor& processor;m::LookAndFeel look;juce::AudioFormatManager formats;juce::AudioThumbnailCache cache{64};
    MobileLibraryStore store;juce::ThreadPool projectJobs{1};MobileLibraryView library;MobileProjectsView projects;MobileArrangementView arrangement;MobilePerformancePanel performance;
    Surface studio,mixDock;juce::Viewport viewport;DeckCard deckA,deckB;Waveform backingWave;LiveWaveform liveWave;
    std::array<m::TouchButton,3> nav,modes;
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
void MobilePluginEditor::openStemSheetForPreview(int deck){impl->setMode(1);impl->openDeckTools(juce::jlimit(0,1,deck));impl->performance.revealSection("Stems");}
void MobilePluginEditor::openAudioInEditor(const juce::File& file){impl->openFile(file);}
void MobilePluginEditor::openLibraryEntryForPreview(const juce::File& file){impl->setTab(0);impl->library.showEntry(file);}
void MobilePluginEditor::openVoiceToolsForPreview(){impl->findInput();impl->performance.showVoice(impl->inputIndex);impl->openPanel();}
void MobilePluginEditor::openPadsForPreview(){impl->performance.showPads();impl->openPanel();}
void MobilePluginEditor::openMasterForPreview(){impl->performance.showMaster();impl->openPanel();}

void MobilePluginEditor::revealPerformanceSectionForPreview(const juce::String& section){impl->performance.revealSection(section);}
