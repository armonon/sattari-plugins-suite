#include "MobilePluginEditor.h"
#include "MainPluginProcessor.h"
#include "MobileDesignTokens.h"
#include "MobileLibrary.h"
#include "MobileAudioSession.h"
#include "MobilePerformance.h"
#include "MobileArrangement.h"
#include "MobileChannelCard.h"
#include <array>
#include <thread>

namespace m = stemdeck::mobile;
namespace
{
using namespace stemdeck::mobile;
juce::String prefix (int slot) { return channelPrefix (slot); }
float parameter (MainPluginProcessor& p, const juce::String& id) { return readValue (p, id); }
void setParameter (MainPluginProcessor& p, const juce::String& id, float value) { writeValue (p, id, value); }
void configureSlider (juce::Slider& slider, double low, double high, double step, juce::Colour accent = m::ink)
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
    juce::Colour colour=m::ink;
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
            if(showPosition){float x=area.getX()+(float)position*area.getWidth();g.setColour(m::danger);g.fillRoundedRectangle(x-1,(float)area.getY(),2,(float)area.getHeight(),1);}
        }
        else m::label(g,file.existsAsFile()?"Reading waveform...":"Choose a track from your library",area.toFloat(),13,m::muted,false,juce::Justification::centred);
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
        g.setColour(m::danger.withAlpha(.18f));g.drawHorizontalLine((int)area.getCentreY(),area.getX(),area.getRight());
        const int count=juce::jmin((int)history.size(),(int)area.getWidth()/3);
        for(int i=0;i<count;++i)
        {
            const float peak=history[(size_t)((head+(int)history.size()-count+i)%(int)history.size())];
            const float h=juce::jmax(2.f,std::sqrt(peak)*area.getHeight()*.9f);
            g.setColour(m::danger.withAlpha(.35f+.65f*i/(float)count));
            g.fillRoundedRectangle(area.getX()+i*area.getWidth()/count,area.getCentreY()-h/2,1.8f,h,.9f);
        }
    }
private:
    std::array<float,180> history{};
    int head=0;
};

}

struct MobilePluginEditor::Impl final : public juce::Component, private juce::Timer
{
    explicit Impl(MainPluginProcessor& p)
        : processor(p), library(p,store),projects(store),arrangement(p,store),performance(p),
          facts(p),card(p,facts),backingWave(formats,cache)
    {
        formats.registerBasicFormats();setLookAndFeel(&look);
        // Holds the last two minutes in memory (about 54 MB a channel): only on devices
        // with 6 GB or more. Others keep the 30-second audio save.
        if(juce::SystemStats::getMemorySizeInMegabytes()>=5500)processor.setRollingCaptureEnabled(true);
        for(auto* c:std::initializer_list<juce::Component*>{&library,&projects,&arrangement,&viewport,&card,&mixDock,&projectButton,&settings,&stopCapture,&sessionPlay,&quickRow,&fadeLeft,&fadeRight,&lineUp})addAndMakeVisible(c);
        addChildComponent(performance);performance.setLibraryStore(&store);
        performance.onClose=[this]{panelOpen=false;resized();repaint();};
        for(int i=0;i<kPhoneChannels;++i){tiles[(size_t)i]=std::make_unique<ChannelTile>(i);tiles[(size_t)i]->onClick=[this,i]{focusChannel(i);};addAndMakeVisible(*tiles[(size_t)i]);}
        for(int i=0;i<3;++i)
        {
            auto& b=nav[(size_t)i];b.setCaption(juce::StringArray{"Library","Studio","Projects"}[i]);b.icon=std::array<m::Icon,3>{m::Icon::music,m::Icon::waveform,m::Icon::folder}[(size_t)i];b.stacked=true;b.quiet=true;b.navigation=true;b.onClick=[this,i]{setTab(i);};addAndMakeVisible(b);
            auto& modeButton=modes[(size_t)i];modeButton.setCaption(juce::StringArray{"Perform","Edit","Mix"}[i]);modeButton.quiet=true;modeButton.segment=true;modeButton.onClick=[this,i]{setMode(i+1);};addAndMakeVisible(modeButton);
        }
        sessionPlay.filled=true;sessionPlay.accent=m::onInk;sessionPlay.setTitle("Play or pause session");sessionPlay.onClick=[this]{toggleSession();};
        const juce::StringArray actions{"Cues","Loop","FX","Pads","Scenes","Master"};
        const juce::StringArray says{"Hot cues","Loops and beat jumps","Filter, echo and reverb","Sample pads","Musical scenes","Master level, loudness and export level"};
        for(int i=0;i<6;++i)
        {
            auto& b=quickTools[(size_t)i];b.setCaption(actions[i]);b.setTitle(says[i]);
            b.onClick=[this,i,actions]
            {
                if(i==5)performance.showMaster();
                else if(i>=3){performance.showPads();performance.revealSection(i==3?"Samples":"Scenes");}
                else{performance.showDeck(focused);performance.revealSection(actions[i]);}
                openPanel();
            };
            quickRow.addAndMakeVisible(b);
        }
        fadeLeft.onBar=fadeRight.onBar=lineUp.onBar=addVoice.onBar=true;
        fadeLeft.onClick=[this]{pickFadeEnd(false);};fadeRight.onClick=[this]{pickFadeEnd(true);};
        lineUp.setTitle("Line up the beats of the two channels");
        lineUp.onClick=[this]{if(!facts.lineUp())showStatus("Load both channels of the crossfader first");};
        projectButton.quiet=true;projectButton.setTitle("Open projects");projectButton.onClick=[this]{setTab(2);};
        settings.quiet=true;settings.setTitle("Studio tools and audio settings");settings.onClick=[this]{showToolsMenu();};
        record.circular=true;record.filled=true;record.accent=m::danger;record.setTitle("Record voice");record.onClick=[this]{toggleRecording(true);};
        stopCapture.filled=true;stopCapture.accent=m::danger;stopCapture.setTitle("Stop recording and open editable take");stopCapture.onClick=[this]{finishRecording();};
        monitor.icon=m::Icon::headphones;monitor.stacked=true;monitor.onClick=[this]{withMicrophone([this]{if(auto* input=inputBody())processor.setInputMonitorDispatched(inputIndex,!input->isMonitorEnabled());});};
        latency.icon=m::Icon::fx;latency.stacked=true;latency.onClick=[this]{withMicrophone([this]{if(auto* input=inputBody())processor.setInputLowLatencyDispatched(inputIndex,!input->bypassChannelLatency());});};
        metronome.icon=m::Icon::metronome;metronome.stacked=true;metronome.onClick=[this]{processor.setMetronomeEnabled(!processor.isMetronomeEnabled());};
        voiceFx.quiet=true;monitor.setTitle("Hear the microphone");latency.setTitle("Direct microphone, least delay");metronome.setTitle("Metronome");voiceFx.setTitle("Voice effects and input controls");voiceFx.onClick=[this]{openVoiceTools();};
        backing.quiet=true;backing.setTitle("Choose backing track");backing.onClick=[this]{setTab(0);showStatus("Choose a song, then Record over this");};
        backingPlay.filled=true;backingPlay.setTitle("Play backing track");backingPlay.onClick=[this]{playDeck(processor,0);};
        backingWave.onSeek=[this](double seconds){processor.seekDeckSeconds(0,seconds);};
        recordSet.accent=m::danger;recordSet.filled=true;recordSet.onClick=[this]{toggleRecording(false);};
        addVoice.onClick=[this]{withMicrophone([this]{setMode(0);});};
        configureSlider(crossfader,0,1,.001);crossfader.setName("Crossfader");crossfader.setTitle("Crossfader between A and B");crossfader.setDescription("Fades from the channel on the left to the channel on the right. Other channels are not touched.");crossfader.onValueChange=[this]{if(auto* q=processor.parameters().getParameter("crossfader"))q->setValueNotifyingHost(q->convertTo0to1((float)crossfader.getValue()));};
        crossfader.onDragStart=[this]{if(auto* q=processor.parameters().getParameter("crossfader"))q->beginChangeGesture();};
        crossfader.onDragEnd=[this]{if(auto* q=processor.parameters().getParameter("crossfader"))q->endChangeGesture();};
        card.onMore=[this](juce::String section){performance.showDeck(focused);if(section.isNotEmpty())performance.revealSection(section);openPanel();};
        card.onLoad=[this]{library.setLoadTarget(focused);setTab(0);showStatus("Choose audio for channel "+channelLetter(focused));};
        card.onChangeType=[this]{chooseChannelType();};
        card.onNote=[this](juce::String words){showStatus(words);};
        library.onLoadDeck=[this](juce::File file,int deck){if(addingToEdit){addingToEdit=false;openFile(file);return;}focused=juce::jlimit(0,3,deck);const int channel=ensureFocusedChannel();if(channel<0){showStatus("This channel is not available.");return;}if(processor.getChannelType(channel)!=ChannelType::trackDeck&&!processor.setChannelType(channel,ChannelType::trackDeck)){showStatus("Finish the recording before replacing this channel.");return;}processor.noteUserSongLoad(focused);processor.loadDeckFileAsync(focused,file);card.setSlot(focused);setMode(1);};
        library.onRecordOver=[this](juce::File file){addingToEdit=false;focused=0;const int channel=ensureFocusedChannel();if(channel<0||(processor.getChannelType(channel)!=ChannelType::trackDeck&&!processor.setChannelType(channel,ChannelType::trackDeck))){showStatus("Finish the recording before replacing the backing track.");return;}processor.noteUserSongLoad(0);processor.loadDeckFileAsync(0,file);setMode(0);};
        library.onEditFile=[this](juce::File file){addingToEdit=false;openFile(file);};
        library.onShowProjects=[this]{setTab(2);};
        arrangement.onAddAudio=[this]{addingToEdit=true;setTab(0);showStatus("Choose audio to add to your timeline");};
        arrangement.onStatus=[this](juce::String text){showStatus(text);};
        arrangement.setExternalTransport(true);
        arrangement.onExport=[this](juce::File file){if(file.hasFileExtension("wav")){store.addFile(file,"set");setTab(0);library.showEntry(file);showStatus(arrangement.getExportReport().isNotEmpty()?arrangement.getExportReport():juce::String("Mix saved to your library"));}else shareExport(file);};
        arrangement.onPerformanceMaterialReady=[this](int kind,int slot){setMode(1);if(kind==0)performance.showPad(slot);else performance.showScene(slot);openPanel();};
        projects.onSaveRequested=[this](juce::String name){saveProject(name);};projects.onOpenRequested=[this](juce::File file){restoreProject(file);};
        studio.draw=[this](juce::Graphics& g){paintStudio(g);};
        mixDock.draw=[this](juce::Graphics& g){paintMixDock(g);};
        viewport.setViewedComponent(&studio,false);viewport.setScrollBarsShown(true,false);viewport.setScrollBarThickness(3);viewport.setScrollOnDragMode(juce::Viewport::ScrollOnDragMode::nonHover);
        for(auto* c:std::initializer_list<juce::Component*>{&backingWave,&liveWave,&monitor,&latency,&metronome,&voiceFx,&backing,&backingPlay})studio.addAndMakeVisible(c);
        for(auto* c:std::initializer_list<juce::Component*>{&record,&recordSet,&addVoice,&crossfader})addAndMakeVisible(c);
        for(auto* child:getAllButtons())if(child->getTooltip().isEmpty())child->setTooltip(child->getTitle());
        setMode(1);startTimerHz(30);
    }
    ~Impl() override{stopTimer();projectJobs.removeAllJobs(true,-1);setLookAndFeel(nullptr);}
    void setTab(int next)
    {
        rootTab=juce::jlimit(0,2,next);panelOpen=false;
        for(int i=0;i<3;++i)nav[(size_t)i].setToggleState(rootTab==i,juce::dontSendNotification);
        if(rootTab==0){library.setLoadTarget(focused);library.refresh();}if(rootTab==2)projects.refresh();resized();repaint();
    }
    void setMode(int next)
    {
        mode=juce::jlimit(0,3,next);setTab(1);
        for(int i=0;i<3;++i)modes[(size_t)i].setToggleState(mode==i+1||(mode==0&&i==0),juce::dontSendNotification);
        if(mode==3||mode==1)prepareFocusedTools();
        if(mode==1)card.refresh();
        viewport.setViewPosition(0,0);resized();repaint();
    }
    std::vector<m::TouchButton*> getAllButtons()
    {
        std::vector<m::TouchButton*> all;
        for(auto* parent:std::initializer_list<juce::Component*>{this,&studio,&quickRow})for(auto* child:parent->getChildren())if(auto* b=dynamic_cast<m::TouchButton*>(child))all.push_back(b);
        return all;
    }
    void openPanel(){panelOpen=true;performance.setEmbedded(false);resized();performance.toFront(false);repaint();}
    void focusChannel(int slot)
    {
        focused=juce::jlimit(0,kPhoneChannels-1,slot);card.setSlot(focused);
        if(mode==3)prepareFocusedTools();else setMode(1);
        resized();repaint();
    }
    void pickFadeEnd(bool right)
    {
        const auto [left,other]=facts.crossfadeEnds();const int current=right?other:left,opposite=right?left:other;
        juce::PopupMenu menu;menu.addSectionHeader(right?"Right end of the crossfader":"Left end of the crossfader");
        for(const auto& v:facts.all())menu.addItem(v.deckSlot+1,v.mix.letter+"  "+v.title+(v.deckSlot==opposite?"  (trade ends)":""),true,v.deckSlot==current);
        auto safe=juce::Component::SafePointer<Impl>(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(right?&fadeRight:&fadeLeft),[safe,right](int choice){if(safe&&choice>0)safe->facts.setCrossfadeEnd(right,choice-1);});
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
        for(int i=0;i<processor.getNumChannels();++i)if(processor.getChannelSlot(i)==focused)return i;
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
        else{performance.showDeck(focused);performance.revealSection(mode==3?"Level":"Cues");}
    }
    void chooseChannelType()
    {
        juce::PopupMenu menu;const bool enabled=!processor.isMasterRecording();
        menu.addItem(1,"Track",enabled,focusedType()==ChannelType::trackDeck);menu.addItem(2,"Voice / microphone",enabled,focusedType()==ChannelType::input);
        menu.addItem(3,"Sampler",enabled,focusedType()==ChannelType::sampler);menu.addItem(4,"Instrument",enabled,focusedType()==ChannelType::midiInstrument);
        if(!enabled)menu.addSectionHeader("Finish the recording before changing this");
        auto safe=juce::Component::SafePointer<Impl>(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&settings),[safe](int choice){if(!safe||choice<1||choice>4)return;
            const auto type=std::array<ChannelType,4>{ChannelType::trackDeck,ChannelType::input,ChannelType::sampler,ChannelType::midiInstrument}[(size_t)choice-1];
            auto change=[safe,type]{if(!safe)return;const int ch=safe->ensureFocusedChannel();if(ch<0||!safe->processor.setChannelType(ch,type)){safe->showStatus("Finish the recording before changing this channel.");return;}
                safe->processor.setChannelName(ch,typeName(type));
                if(type==ChannelType::input){safe->processor.setInputSourceDispatched(ch,0);safe->processor.setInputLowLatencyDispatched(ch,true);}
                safe->prepareFocusedTools();safe->resized();safe->repaint();};
            if(type==ChannelType::input)MobileAudioSession::requestMicrophone([safe,change](bool granted){if(granted)change();else if(safe)safe->showStatus("Allow microphone access in Settings.");});else change();
        });
    }
    void openVoiceTools(){withMicrophone([this]{performance.showVoice(inputIndex);openPanel();});}
    void showToolsMenu()
    {
        juce::PopupMenu menu;menu.addItem(1,"Voice and input");menu.addItem(2,"Master and loudness");menu.addItem(3,"Sample pads");menu.addSeparator();menu.addItem(4,"Channel "+channelLetter(focused)+" tools");menu.addItem(5,"Musical scenes");
        menu.addSeparator();if(processor.isRollingCaptureEnabled())menu.addItem(6,"Keep the last two minutes",processor.getRollingSecondsAvailable()>=1.&&!processor.isMasterRecording());
        else menu.addItem(6,"Save the last 30 seconds",processor.getRetrospectiveSecondsAvailable()>.1&&!processor.isMasterRecording());
        menu.addItem(7,"Change what channel "+channelLetter(focused)+" is",!processor.isMasterRecording());
        auto safe=juce::Component::SafePointer<Impl>(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&settings),[safe](int choice){if(!safe)return;switch(choice){case 1:safe->openVoiceTools();break;case 2:safe->performance.showMaster();safe->openPanel();break;case 3:safe->performance.showPads();safe->openPanel();break;case 4:safe->prepareFocusedTools();safe->openPanel();break;case 5:safe->performance.showScene(0);safe->openPanel();break;case 6:if(safe->processor.isRollingCaptureEnabled())safe->keepLastTwoMinutes();else safe->saveRetrospective();break;case 7:safe->chooseChannelType();break;default:break;}});
    }
    // Always-on capture: what was just played, as an editable take. The music keeps
    // playing and the screen does not change.
    void keepLastTwoMinutes()
    {
        const auto name="Kept "+juce::Time::getCurrentTime().formatted("%Y-%m-%d %H-%M-%S");
        const auto target=store.recordingsDirectory().getNonexistentChildFile(name,".wav");
        showStatus("Keeping the last two minutes...");
        auto safe=juce::Component::SafePointer<Impl>(this);
        processor.keepRollingTakeAsync(target,120.,[safe](juce::File kept,juce::String why)
        {
            if(!safe)return;
            if(kept==juce::File()){safe->showStatus("Not kept. "+why);return;}
            safe->store.addFile(kept,"set");
            safe->showStatus(safe->arrangement.openLastCapture()?"Kept. It is in Arrange, ready to edit.":"Kept in your library. Open it from there to edit.");
        });
    }
    void saveRetrospective()
    {
        juce::String error;const auto file=store.recordingsDirectory().getNonexistentChildFile("Recovered moment",".wav");
        if(processor.saveRetrospectiveAudio(file,juce::jmin(30.,processor.getRetrospectiveSecondsAvailable()),error)){store.addFile(file,"take");showStatus("Last moment saved to your library");}else showStatus(error);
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
        if(arrangement.openLastCapture()){setMode(2);showStatus("Take saved. Every part is ready to edit.");}
        else
        {
            setMode(2);
            // The arrangement already reported why it could not import the take.
            // Keep earlier edits intact; the new WAVs remain available in the library.
            if(!arrangement.hasContent()&&mix.existsAsFile()){arrangement.openFile(mix);showStatus("Mix saved to your library. Open Takes to recover the latest capture.");}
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
        for(int i=0;i<kPhoneChannels;++i)
        {
            bool playing=parameter(processor,prefix(i)+"Play")>.5f;auto name=juce::File(processor.getDeckPath(i)).getFileNameWithoutExtension();
            for(int ch=0;ch<processor.getNumChannels();++ch)if(processor.getChannelSlot(ch)==i&&processor.getChannelType(ch)!=ChannelType::trackDeck)
            {name=stemdeck::displayChannelName(processor.getChannelName(ch));if(name.startsWith("Channel "))name=processor.getChannelType(ch)==ChannelType::input?"Voice":"Instrument";playing=processor.getChannelActivity(ch)>.001f;}
            tiles[(size_t)i]->show(focused==i,playing,name.isNotEmpty()?name:juce::String("Empty"));
        }
        updateBar();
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
                card.refresh();
            }
        }
        if(status.isNotEmpty()&&juce::Time::getMillisecondCounterHiRes()>statusUntil){status.clear();repaint();}
    }
    void updateBar()
    {
        const bool recording=processor.isMasterRecording();
        const auto views=facts.all();const auto fade=facts.crossfade(views);
        if(!crossfader.isMouseButtonDown())crossfader.setValue(fade.value,juce::dontSendNotification);
        if(fadeLeft.caption!=fade.left||fadeRight.caption!=fade.right)
        {
            fadeLeft.setCaption(fade.left);fadeLeft.setTitle("Left end of the crossfader, channel "+fade.left);
            fadeRight.setCaption(fade.right);fadeRight.setTitle("Right end of the crossfader, channel "+fade.right);
            crossfader.setTitle("Crossfader between "+fade.left+" and "+fade.right);
        }
        const bool off=fade.match.state==blk::BeatMatch::State::off;
        lineUp.setEnabled(processor.getDeckPath(facts.crossfadeEnds().first).isNotEmpty()&&processor.getDeckPath(facts.crossfadeEnds().second).isNotEmpty());
        if(lineUp.filled!=off){lineUp.filled=off;lineUp.accent=onInk;lineUp.repaint();}
        const auto rate=juce::jmax(1.,processor.getRecordingSampleRate());
        juce::String words;bool warn=false;
        if(recording)words="Recording "+m::time(processor.getRecordedSamples()/rate);
        else if(mode==2&&rootTab==1)words=arrangement.isPlaying()?"Playing your edit":"Your edit";
        else if(fade.match.state!=blk::BeatMatch::State::none){words=fade.match.text;warn=off;}
        else
        {
            std::vector<blk::ChannelMix> mixes;for(const auto& v:views)mixes.push_back(v.mix);
            const auto said=blk::describeMix(mixes);words=said.headline;warn=said.clash;
        }
        if(words!=barWords||warn!=barWarns||recording!=barRecords){barWords=words;barWarns=warn;barRecords=recording;mixDock.repaint();}
        else mixDock.repaint(mixDock.getWidth()-110,0,110,24);
    }
    bool compactLayout() const {return getHeight()<700&&getWidth()<600;}
    void paint(juce::Graphics& g) override
    {
        g.fillAll(m::bg);
        if(rootTab==1&&!panelOpen&&!compactLayout())
        {
            m::label(g,"Songboard",{64,(float)safeTop+1,(float)getWidth()-128,24},18,m::text,true,juce::Justification::centred);
            m::label(g,projectTitle,{64,(float)safeTop+25,(float)getWidth()-128,18},12,m::muted,false,juce::Justification::centred);
        }
    }
    void paintOverChildren(juce::Graphics& g) override
    {
        if(status.isEmpty() || panelOpen) return;
        // Keep feedback visible above child views without covering the dock or
        // recording controls. This overlay never intercepts a touch.
        auto a=juce::Rectangle<float>(12,(float)safeTop+4,(float)getWidth()-24,44);
        g.setColour(m::ink);g.fillRoundedRectangle(a,m::radius);
        m::label(g,status,a.reduced(12,4),13,m::onInk,false,juce::Justification::centred);
    }
    void paintStudio(juce::Graphics& g)
    {
        const int w=studio.getWidth(),h=studio.getHeight();
        if(mode==0)
        {
            const bool recording=processor.isMasterRecording();const auto rate=processor.getRecordingSampleRate();const auto seconds=recording&&rate>0?processor.getRecordedSamples()/rate:0.;
            m::label(g,recording?"Recording":"Ready to record",{16,0,(float)w-32,22},13,recording?m::danger:m::muted,true,juce::Justification::centred);
            m::label(g,m::time(seconds)+"."+juce::String((int)(seconds*10)%10),{16,23,(float)w-32,38},30,m::text,true,juce::Justification::centred);
            m::card(g,voiceRect.toFloat());m::drawIcon(g,m::Icon::mic,voiceRect.toFloat().withTrimmedLeft(14).withTrimmedTop(13).withSize(24,24),m::ink);
            m::label(g,"Voice",{(float)voiceRect.getX()+48,(float)voiceRect.getY()+11,90,23},16,m::text,true);
            const auto* input=inputBody();m::label(g,input&&input->isConnected()?MobileAudioSession::getRouteDescription():"Tap record to connect your microphone",{(float)voiceRect.getX()+16,(float)voiceRect.getY()+41,(float)voiceRect.getWidth()-32,18},11,m::muted);
            const float peak=input?input->getInputPeak():0;auto meter=voiceRect.toFloat().reduced(16).withTrimmedTop(49).withHeight(7);g.setColour(m::line);g.fillRoundedRectangle(meter,3);g.setColour(input&&input->isClipping()?m::danger:m::ink);g.fillRoundedRectangle(meter.withWidth(meter.getWidth()*juce::jlimit(0.f,1.f,std::sqrt(peak))),3);
            m::label(g,input&&input->isClipping()?"Too loud: turn the input down":"Input level",{(float)voiceRect.getX()+16,(float)voiceRect.getBottom()-19,220,14},11,input&&input->isClipping()?m::danger:m::muted);
            m::card(g,backingRect.toFloat());m::drawIcon(g,m::Icon::music,{(float)backingRect.getX()+14,(float)backingRect.getY()+12,24,24},m::ink);
            const auto path=processor.getDeckPath(0);m::label(g,path.isNotEmpty()?juce::File(path).getFileNameWithoutExtension():"Add a backing track",{(float)backingRect.getX()+46,(float)backingRect.getY()+10,(float)backingRect.getWidth()-114,22},14,m::text,true);
            m::label(g,path.isNotEmpty()?backingInfo():"Choose a song from your library",{(float)backingRect.getX()+46,(float)backingRect.getY()+32,(float)backingRect.getWidth()-114,16},10,m::muted);
        }
    }
    juce::String backingInfo()
    {
        const auto v=facts.view(0);
        return (v.bpm>1?juce::String(v.bpm,1)+" BPM":juce::String("Tempo not known yet"))+(v.key.isNotEmpty()?", key "+v.key:juce::String());
    }
    void paintMixDock(juce::Graphics& g)
    {
        g.fillAll(m::bar);
        const auto colour=barWarns||barRecords?juce::Colour(T::barWarn):m::onInk;
        m::label(g,barWords,{16,4,(float)getWidth()-126,20},13,colour,true);
        auto meter=juce::Rectangle<float>((float)getWidth()-96,12,80,5);g.setColour(m::barControl);g.fillRoundedRectangle(meter,2);
        const float peak=juce::jmax(processor.getMasterPeak(0),processor.getMasterPeak(1));g.setColour(juce::Colour(peak>.99f?T::barMeterHot:T::barMeter));g.fillRoundedRectangle(meter.withWidth(meter.getWidth()*juce::jlimit(0.f,1.f,std::sqrt(peak))),2);
    }
    void resized() override
    {
        if(getWidth()<=0||getHeight()<=0)return;safeTop=10;int safeBottom=10;
       #if JUCE_IOS
        lastSafeInsets=MobileAudioSession::getSafeAreaInsets(*this);safeTop=juce::jmax(10,lastSafeInsets.getTop());safeBottom=juce::jmax(0,lastSafeInsets.getBottom());
       #else
        const auto previewTop=juce::SystemStats::getEnvironmentVariable("STEMDECK_PREVIEW_SAFE_TOP",{}),previewBottom=juce::SystemStats::getEnvironmentVariable("STEMDECK_PREVIEW_SAFE_BOTTOM",{});if(previewTop.isNotEmpty())safeTop=juce::jlimit(0,100,previewTop.getIntValue());if(previewBottom.isNotEmpty())safeBottom=juce::jlimit(0,80,previewBottom.getIntValue());
       #endif
        const int w=getWidth();const bool wide=w>=900,compact=compactLayout();
        const bool studioOpen=rootTab==1&&!panelOpen,channelView=studioOpen&&(mode==1||mode==3);
        const bool track=focusedType()==ChannelType::trackDeck;
        navTop=getHeight()-(compact?48:60)-safeBottom;
        // The black bar: words, the crossfader on Perform, then transport and record.
        const bool cross=studioOpen&&mode==1;
        const int words=compact?24:26,row=m::minimumTouch;
        const int barHeight=words+(cross?row+6:0)+row+(compact?6:10);
        contentBottom=navTop-barHeight;mixDock.setBounds(0,contentBottom,w,barHeight);
        int y=contentBottom+words;
        for(auto* c:std::initializer_list<juce::Component*>{&fadeLeft,&fadeRight,&crossfader,&lineUp})c->setVisible(cross);
        if(cross)
        {
            juce::Rectangle<int> r(16,y,w-32,row);
            fadeLeft.setBounds(r.removeFromLeft(row));fadeRight.setBounds(r.removeFromRight(row));crossfader.setBounds(r.reduced(6,0));y+=row+6;
        }
        {
            juce::Rectangle<int> r(16,y,w-32,row);
            sessionPlay.setBounds(r.removeFromLeft(54));r.removeFromLeft(6);
            addVoice.setBounds(r.removeFromRight(54));r.removeFromRight(6);
            if(cross){lineUp.setBounds(r.removeFromRight(w<360?66:84));r.removeFromRight(6);}
            for(auto* b:{&recordSet,&record,&stopCapture})b->setBounds(r);
        }
        const bool narrowRecord=recordSet.getWidth()<116;
        recordSet.setVisible(mode!=0&&!recordingVisible);recordSet.setCaption(narrowRecord?"Record":"Record mix");recordSet.setTitle("Record this mix");
        record.setVisible(mode==0&&!recordingVisible);record.circular=false;record.setCaption("Record voice");
        stopCapture.setVisible(recordingVisible);stopCapture.setCaption(narrowRecord?"Stop":"Stop recording");stopCapture.setTitle("Stop recording and open editable take");
        addVoice.setCaption("Voice");addVoice.setTitle("Record a voice performance");

        for(int i=0;i<3;++i)nav[(size_t)i].setBounds(12+i*(w-24)/3,navTop,(w-24)/3,compact?48:60);
        library.setVisible(rootTab==0&&!panelOpen);projects.setVisible(rootTab==2&&!panelOpen);
        library.setBounds(0,safeTop,w,contentBottom-safeTop);projects.setBounds(0,safeTop,w,contentBottom-safeTop);

        // Title row; on a short phone the three modes take the title's place.
        projectButton.setVisible(studioOpen);settings.setVisible(studioOpen);
        projectButton.setBounds(8,safeTop,row,row);settings.setBounds(w-8-row,safeTop,row,row);
        const auto modeRow=compact?juce::Rectangle<int>(56,safeTop,w-112,row):juce::Rectangle<int>(16,safeTop+48,w-32,row);
        for(int i=0;i<3;++i){modes[(size_t)i].setVisible(studioOpen);modes[(size_t)i].setBounds(modeRow.getX()+i*modeRow.getWidth()/3,modeRow.getY(),modeRow.getWidth()/3,row);}
        const int bodyStart=modeRow.getBottom()+(compact?4:8),tileHeight=wide?64:compact?44:52;
        for(int i=0;i<kPhoneChannels;++i){auto& tile=*tiles[(size_t)i];tile.setVisible(channelView);const int x0=i*(w-26)/kPhoneChannels,x1=(i+1)*(w-26)/kPhoneChannels-6;tile.setBounds(16+x0,bodyStart,x1-x0,tileHeight);}
        const int bodyTop=bodyStart+(channelView?tileHeight+(compact?4:10):0);
        const int focusWidth=wide?(w-36)*3/5:w;

        const bool playing=channelView&&mode==1&&track,empty=processor.getDeckPath(focused).isEmpty();
        quickRow.setVisible(playing&&!empty);quickRow.setBounds(16,contentBottom-row-(compact?3:8),focusWidth-32,row);
        {const int gap=4;for(int i=0;i<6;++i){const int x0=i*(quickRow.getWidth()+gap)/6,x1=(i+1)*(quickRow.getWidth()+gap)/6-gap;quickTools[(size_t)i].setBounds(x0,0,x1-x0,row);}}
        card.setVisible(playing);
        const int cardBottom=(empty?contentBottom:quickRow.getY())-(compact?4:8);
        card.setBounds(16,bodyTop,focusWidth-32,juce::jmax(1,cardBottom-bodyTop));

        viewport.setVisible(studioOpen&&mode==0);viewport.setBounds(0,bodyStart,w,juce::jmax(1,contentBottom-bodyStart));
        studio.setSize(w,juce::jmax(viewport.getHeight(),385));
        for(auto* c:std::initializer_list<juce::Component*>{&liveWave,&backingWave,&monitor,&latency,&metronome,&voiceFx,&backing,&backingPlay})c->setVisible(studioOpen&&mode==0);
        if(mode==0)
        {
            const int h=studio.getHeight();liveWave.setBounds(16,61,w-32,juce::jmax(44,h-344));const int at=liveWave.getBottom()+8;voiceRect={16,at,w-32,92};backingRect={16,at+100,w-32,96};voiceFx.setBounds(w-92,at+3,72,44);
            backing.setBounds(18,backingRect.getY()+2,w-96,48);backingPlay.setBounds(w-70,backingRect.getY()+6,46,44);backingWave.setBounds(30,backingRect.getY()+51,w-60,44);
            const int optionY=backingRect.getBottom()+8,optionW=(w-44)/3;monitor.setBounds(16,optionY,optionW,60);latency.setBounds(22+optionW,optionY,optionW,60);metronome.setBounds(28+2*optionW,optionY,optionW,60);
        }
        arrangement.setVisible(studioOpen&&mode==2);arrangement.setBounds(0,bodyStart,w,juce::jmax(1,contentBottom-bodyStart));
        const bool inspector=channelView&&(mode==3||wide||!track);
        performance.setVisible(panelOpen||inspector);performance.setEmbedded(!panelOpen);
        if(panelOpen)performance.setBounds(0,safeTop,w,contentBottom-safeTop);
        else if(inspector){const bool full=mode==3||!track;performance.setBounds(full?0:focusWidth,bodyTop,full?w:w-focusWidth,juce::jmax(1,contentBottom-bodyTop));}
        if(panelOpen)performance.toFront(false);
        for(auto* c:std::initializer_list<juce::Component*>{&mixDock,&sessionPlay,&recordSet,&record,&stopCapture,&addVoice,&lineUp,&fadeLeft,&fadeRight,&crossfader})c->toFront(false);
    }
    struct Surface final:juce::Component{std::function<void(juce::Graphics&)> draw;void paint(juce::Graphics& g)override{if(draw)draw(g);}};
    MainPluginProcessor& processor;m::LookAndFeel look;juce::AudioFormatManager formats;juce::AudioThumbnailCache cache{64};
    MobileLibraryStore store;juce::ThreadPool projectJobs{1};MobileLibraryView library;MobileProjectsView projects;MobileArrangementView arrangement;MobilePerformancePanel performance;
    Surface studio,mixDock;juce::Viewport viewport;ChannelFacts facts;ChannelCard card;Waveform backingWave;LiveWaveform liveWave;
    std::array<m::TouchButton,3> nav,modes;
    std::array<std::unique_ptr<ChannelTile>,kPhoneChannels> tiles;
    std::array<m::TouchButton,6> quickTools;
    m::TouchButton sessionPlay{{},m::Icon::play},fadeLeft,fadeRight,lineUp{"Line up"};
    Surface quickRow;
    juce::String barWords;bool barWarns=false,barRecords=false;
    int focused=0;
    m::TouchButton projectButton{{},m::Icon::folder},settings{{},m::Icon::settings},record{{},m::Icon::mic},monitor{"Monitor"},latency{"Direct"},metronome{"Metronome"},voiceFx{"FX",m::Icon::fx},backing,backingPlay{{},m::Icon::play};
    m::TouchButton recordSet{"Record mix"},addVoice{"Voice"},stopCapture{"Stop",m::Icon::stop};
    juce::Slider crossfader;juce::ScopedMessageBox shareDialog;juce::Rectangle<int> voiceRect,backingRect;
    juce::BorderSize<int> lastSafeInsets;int insetTicks=0;
    int projectSavesInFlight=0;
    int rootTab=1,mode=0,inputIndex=-1,safeTop=10,navTop=750,contentBottom=750;
    bool requestingMicrophone=false,recordingStartedBacking=false,addingToEdit=false,recordingVisible=false,panelOpen=false;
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
void MobilePluginEditor::focusSourceForPreview(int slot){impl->focusChannel(slot);}
void MobilePluginEditor::openStemSheetForPreview(int deck){impl->setMode(1);impl->focusChannel(deck);impl->card.onMore("Stems");impl->performance.revealSection("Stems");}
void MobilePluginEditor::openAudioInEditor(const juce::File& file){impl->openFile(file);}
void MobilePluginEditor::openLibraryEntryForPreview(const juce::File& file){impl->setTab(0);impl->library.showEntry(file);}
void MobilePluginEditor::openVoiceToolsForPreview(){impl->findInput();impl->performance.showVoice(impl->inputIndex);impl->openPanel();}
void MobilePluginEditor::openPadsForPreview(){impl->performance.showPads();impl->openPanel();}
void MobilePluginEditor::openMasterForPreview(){impl->performance.showMaster();impl->openPanel();}

void MobilePluginEditor::revealPerformanceSectionForPreview(const juce::String& section){impl->performance.revealSection(section);}
