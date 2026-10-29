#include "MobilePluginEditor.h"
#include "MainPluginProcessor.h"
#include "MobileDesignTokens.h"
#include "MobileLibrary.h"
#include "MobileAudioSession.h"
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
    bool multiColour=false, showPosition=true;
    int paintTopInset=0;
    std::function<void(double)> onSeek;
    void paint (juce::Graphics& g) override
    {
        auto area=getLocalBounds().withTrimmedTop(paintTopInset).reduced(2,5);
        g.setColour(m::line.withAlpha(.6f));g.drawHorizontalLine(area.getCentreY(),(float)area.getX(),(float)area.getRight());
        if(thumbnail.getTotalLength()>0)
        {
            if(multiColour)
            {
                for(int i=0;i<4;++i)
                {
                    juce::Graphics::ScopedSaveState saved(g);
                    g.reduceClipRegion(area.withX(area.getX()+area.getWidth()*i/4).withWidth(area.getWidth()/4+1));
                    g.setColour(stemColours[(size_t)i].withAlpha(.85f));
                    thumbnail.drawChannel(g,area,0,thumbnail.getTotalLength(),0,.88f);
                }
            }
            else {g.setColour(colour.withAlpha(.9f));thumbnail.drawChannel(g,area,0,thumbnail.getTotalLength(),0,.88f);}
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
        : processor(p),deck(d),wave(f,c),play({},m::Icon::play),cue("CUE"),more({},m::Icon::more),load({},m::Icon::plus)
    {
        addAndMakeVisible(wave);wave.multiColour=true;wave.onSeek=[this](double seconds){processor.seekDeckSeconds(deck,seconds);};
        for(auto* button:{&play,&cue,&more,&load})addAndMakeVisible(button);
        play.setTitle("Play or pause deck "+juce::String(deck==0?"A":"B"));cue.setTitle("Return to the start");more.setTitle("Open stem controls");load.setTitle("Choose a track");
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
        wave.setPosition(processor.getDeckPlayheadSeconds(deck));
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
        g.setColour(accent.withAlpha(.15f));g.fillRoundedRectangle(14,14,30,30,9);
        m::label(g,deck==0?"A":"B",{14,14,30,30},16,accent,true,juce::Justification::centred);
        m::label(g,path.isNotEmpty()?juce::File(path).getFileNameWithoutExtension():"Add a track",{54,11,(float)getWidth()-145,24},16,m::text,true);
        m::label(g,path.isNotEmpty()?deckInfo(processor,deck):"Your next idea starts here",{54,35,(float)getWidth()-125,17},11,m::muted);
        m::label(g,m::time(processor.getDeckPlayheadSeconds(deck))+"  /  "+m::time(processor.getDeckTotalSeconds(deck)),{16, (float)getHeight()-49,(float)getWidth()-172,18},11,m::muted);
        const auto state=processor.getDeckStemReadiness(deck);
        auto detail=state.state==MainPluginProcessor::StemReadinessState::preparing?"Preparing stems / "+juce::String((int)(state.progress*100))+"%":state.controlsReady?"4 stems ready":state.sourcePlayable?(state.state==MainPluginProcessor::StemReadinessState::partial?"Preparing this position":"Original audio / stems not ready"):"Ready when you are";
        m::label(g,detail,{16,(float)getHeight()-28,(float)getWidth()-155,18},10,state.controlsReady?m::mint:m::muted);
    }
    void resized() override
    {
        const int w=getWidth();more.setBounds(w-48,8,44,44);load.setBounds(w-92,8,44,44);
        const int waveformHeight=juce::jmax(20,getHeight()-166);
        const int hitHeight=juce::jmax(m::minimumTouch,waveformHeight);
        // Expand only the transparent touch area into the static metadata above.
        // The waveform pixels stay in their original strip, before the stem pads.
        wave.paintTopInset=hitHeight-waveformHeight;
        wave.setBounds(14,49-wave.paintTopInset,w-28,hitHeight);
        const int y=getHeight()-111, gap=6, width=(w-28-3*gap)/4;
        for(int i=0;i<4;++i)stems[(size_t)i].setBounds(14+i*(width+gap),y,width,48);
        cue.setBounds(w-136,getHeight()-51,62,44);play.setBounds(w-68,getHeight()-51,54,44);
    }
private:
    MainPluginProcessor& processor;int deck;
    Waveform wave;
    m::TouchButton play,cue,more,load;
    std::array<m::TouchButton,4> stems;
    juce::String path,status;
};

class Timeline final : public juce::Component, private juce::ChangeListener
{
public:
    Timeline(juce::AudioFormatManager& f,juce::AudioThumbnailCache& c):formats(f),cache(c){setViewportIgnoreDragFlag(true);setTitle("Audio timeline. Select clips or drag their edges to trim.");}
    ~Timeline() override {for(auto& item:thumbnails)item.second->removeChangeListener(this);}
    std::vector<Clip>* clips=nullptr;
    int selected=-1;
    double playhead=0,zoom=1;
    std::function<void(int)> onSelect;
    std::function<void(double)> onSeek;
    std::function<void()> onBeforeChange,onChanged;
    double duration() const {double length=8;if(clips)for(const auto& c:*clips)length=juce::jmax(length,c.timelineStartSeconds+c.lengthSeconds);return length;}
    void refreshFiles()
    {
        if(clips)for(const auto& clip:*clips)
        {
            const auto id=clip.file.getFullPathName();
            if(thumbnails.count(id)==0){auto thumb=std::make_unique<juce::AudioThumbnail>(512,formats,cache);thumb->addChangeListener(this);thumb->setSource(new juce::FileInputSource(clip.file));thumbnails.emplace(id,std::move(thumb));}
        }
        repaint();
    }
    void paint(juce::Graphics& g) override
    {
        g.fillAll(m::bg);auto a=getLocalBounds().toFloat();
        const auto total=duration()/zoom;
        for(int i=0;i<=4;++i){float x=52+(getWidth()-64)*i/4.f;g.setColour(m::line.withAlpha(.6f));g.drawVerticalLine((int)x,28,(float)getHeight()-8);m::label(g,m::time(total*i/4),{x-20,0,40,24},10,m::muted,false,juce::Justification::centred);}
        const int lanes=laneCount();const float row=juce::jmax(60.f,(getHeight()-38.f)/lanes);
        for(int lane=0;lane<lanes;++lane){m::drawIcon(g,lane==0?m::Icon::music:m::Icon::mic,{10,40+lane*row,24,24},lane==0?m::mint:lane==1?m::coral:stemColours[(size_t)(lane%4)]);}
        if(clips)for(size_t i=0;i<clips->size();++i)
        {
            const auto& c=(*clips)[i];auto bounds=clipBounds((int)i);
            const auto colour=stemColours[(size_t)(c.lane==0?2:c.lane==1?0:c.lane%4)];
            g.setColour(colour.withAlpha(.11f));g.fillRoundedRectangle(bounds,9);
            g.setColour(colour.withAlpha(i==(size_t)selected?.95f:.4f));g.drawRoundedRectangle(bounds.reduced(.5f),9,i==(size_t)selected?2.f:1.f);
            m::label(g,c.file.getFileNameWithoutExtension(),bounds.reduced(8).removeFromTop(16),11,colour,true);
            auto thumb=thumbnails.find(c.file.getFullPathName());
            if(thumb!=thumbnails.end()){g.setColour(colour.withAlpha(.8f));thumb->second->drawChannel(g,bounds.reduced(8,6).withTrimmedTop(19).toNearestInt(),c.sourceStartSeconds,c.sourceStartSeconds+c.lengthSeconds,0,.85f);}
            if((int)i==selected){g.setColour(colour);g.fillRoundedRectangle(bounds.getX()+3,bounds.getCentreY()-11,3,22,1.5f);g.fillRoundedRectangle(bounds.getRight()-6,bounds.getCentreY()-11,3,22,1.5f);}
            if(c.fadeInSeconds>0){g.setColour(m::text.withAlpha(.5f));g.drawLine(bounds.getX(),bounds.getBottom()-2,bounds.getX()+(float)(c.fadeInSeconds/total)*(getWidth()-64),bounds.getY()+22,1.2f);}
            if(c.fadeOutSeconds>0){g.setColour(m::text.withAlpha(.5f));g.drawLine(bounds.getRight()-(float)(c.fadeOutSeconds/total)*(getWidth()-64),bounds.getY()+22,bounds.getRight(),bounds.getBottom()-2,1.2f);}
        }
        const float x=52+(float)(playhead/total)*(getWidth()-64);
        if(x<=getWidth()-8){g.setColour(m::text);g.drawVerticalLine((int)x,25,(float)getHeight()-4);juce::Path p;p.addTriangle(x-5,22,x+5,22,x,29);g.fillPath(p);}
        if(!clips||clips->empty())m::label(g,"Bring a track or take into your timeline",a.reduced(45),14,m::muted,false,juce::Justification::centred);
    }
    void mouseDown(const juce::MouseEvent& event) override
    {
        dragEdge=0;dragIndex=-1;
        if(clips)for(int i=(int)clips->size()-1;i>=0;--i)if(clipBounds(i).contains(event.position))
        {
            selected=i;if(onSelect)onSelect(i);auto b=clipBounds(i);dragIndex=i;original=(*clips)[(size_t)i];
            if(std::abs(event.position.x-b.getX())<18)dragEdge=-1;
            else if(std::abs(event.position.x-b.getRight())<18)dragEdge=1;
            if(dragEdge&&onBeforeChange)onBeforeChange();
            repaint();break;
        }
        if(!dragEdge)seek(event.position.x);
    }
    void mouseDrag(const juce::MouseEvent& event) override
    {
        if(dragEdge&&clips&&juce::isPositiveAndBelow(dragIndex,(int)clips->size()))
        {
            auto& c=(*clips)[(size_t)dragIndex];const double delta=event.getDistanceFromDragStartX()/(double)juce::jmax(1,getWidth()-64)*duration()/zoom;
            if(dragEdge<0){const double change=juce::jlimit(-juce::jmin(original.sourceStartSeconds,original.timelineStartSeconds),original.lengthSeconds-.05,delta);c.sourceStartSeconds=original.sourceStartSeconds+change;c.timelineStartSeconds=original.timelineStartSeconds+change;c.lengthSeconds=original.lengthSeconds-change;}
            else{auto t=thumbnails.find(c.file.getFullPathName());const double maxLength=t!=thumbnails.end()?t->second->getTotalLength()-original.sourceStartSeconds:original.lengthSeconds;c.lengthSeconds=juce::jlimit(.05,juce::jmax(.05,maxLength),original.lengthSeconds+delta);}
            c.fadeInSeconds=juce::jmin(c.fadeInSeconds,c.lengthSeconds/2);c.fadeOutSeconds=juce::jmin(c.fadeOutSeconds,c.lengthSeconds/2);repaint();if(onChanged)onChanged();
        }else seek(event.position.x);
    }
private:
    int laneCount()const{int n=2;if(clips)for(const auto& c:*clips)n=juce::jmax(n,c.lane+1);return n;}
    juce::Rectangle<float> clipBounds(int index)const{const auto& c=(*clips)[(size_t)index];const auto total=duration()/zoom;float row=juce::jmax(60.f,(getHeight()-38.f)/laneCount());return{52+(float)(c.timelineStartSeconds/total)*(getWidth()-64),34+c.lane*row,juce::jmax(16.f,(float)(c.lengthSeconds/total)*(getWidth()-64)),row-12};}
    void seek(float x){playhead=juce::jlimit(0.,duration(),(x-52)/(double)juce::jmax(1,getWidth()-64)*duration()/zoom);if(onSeek)onSeek(playhead);repaint();}
    void changeListenerCallback(juce::ChangeBroadcaster*)override{repaint();}
    juce::AudioFormatManager& formats;juce::AudioThumbnailCache& cache;
    std::map<juce::String,std::unique_ptr<juce::AudioThumbnail>> thumbnails;
    int dragIndex=-1,dragEdge=0;Clip original;
};
}

struct MobilePluginEditor::Impl final : public juce::Component, private juce::Timer
{
    explicit Impl(MainPluginProcessor& p)
        : processor(p), library(processor,store),projects(store),deckA(p,0,formats,cache),deckB(p,1,formats,cache),backingWave(formats,cache),timeline(formats,cache)
    {
        formats.registerBasicFormats();setLookAndFeel(&look);
        for(auto* child:std::array<juce::Component*,7>{&library,&projects,&deckA,&deckB,&backingWave,&liveWave,&timeline})addAndMakeVisible(child);
        for(int i=0;i<3;++i)
        {
            auto& b=nav[(size_t)i];b.setCaption(juce::StringArray{"Bounce","Studio","Projects"}[i]);b.icon=std::array<m::Icon,3>{m::Icon::music,m::Icon::waveform,m::Icon::folder}[(size_t)i];b.stacked=true;b.quiet=true;b.navigation=true;b.onClick=[this,i]{setTab(i);};addAndMakeVisible(b);
            auto& s=modes[(size_t)i];s.setCaption(juce::StringArray{"Record","Mix","Edit"}[i]);s.quiet=true;s.segment=true;s.onClick=[this,i]{setMode(i);};addAndMakeVisible(s);
        }
        addButton(projectButton);projectButton.quiet=true;projectButton.setTitle("Open projects");projectButton.onClick=[this]{setTab(2);};
        addButton(settings);settings.quiet=true;settings.onClick=[this]{showInput=!showInput;setMode(0);resized();repaint();};
        addButton(record);record.circular=true;record.filled=true;record.accent=m::coral;record.onClick=[this]{toggleRecording(true);};
        addButton(monitor);monitor.icon=m::Icon::headphones;monitor.stacked=true;monitor.onClick=[this]{withMicrophone([this]{if(auto* input=inputBody())processor.setInputMonitorDispatched(inputIndex,!input->isMonitorEnabled());});};
        addButton(latency);latency.icon=m::Icon::fx;latency.stacked=true;latency.onClick=[this]{withMicrophone([this]{if(auto* input=inputBody())processor.setInputLowLatencyDispatched(inputIndex,!input->bypassChannelLatency());});};
        addButton(metronome);metronome.icon=m::Icon::metronome;metronome.stacked=true;metronome.onClick=[this]{processor.setMetronomeEnabled(!processor.isMetronomeEnabled());};
        addButton(backing);backing.quiet=true;backing.onClick=[this]{loadTarget=0;setTab(0);};
        addButton(backingPlay);backingPlay.filled=true;backingPlay.onClick=[this]{playDeck(processor,0);};
        addButton(sync);sync.onClick=[this]{processor.matchDecksToLeader(0,1);setParameter(processor,"beatSync",1);};
        addButton(recordSet);recordSet.accent=m::coral;recordSet.filled=true;recordSet.onClick=[this]{toggleRecording(false);};
        addButton(addVoice);addVoice.onClick=[this]{withMicrophone([this]{setMode(0);});};
        addButton(editPlay);editPlay.filled=true;editPlay.onClick=[this]{toggleEditPlayback();};
        addButton(editAdd);editAdd.onClick=[this]{addingToEdit=true;setTab(0);};
        addButton(editUndo);editUndo.onClick=[this]{undoEdit();};
        addButton(exportButton);exportButton.quiet=true;exportButton.onClick=[this]{exportEdit();};
        addButton(sheetClose);sheetClose.quiet=true;sheetClose.onClick=[this]{sheetDeck=-1;resized();repaint();};
        addButton(original);original.onClick=[this]{if(sheetDeck<0)return;const auto state=processor.getDeckStemReadiness(sheetDeck);if(state.controlsReady||!state.sourcePlayable)return;for(int stem=0;stem<4;++stem){processor.setStemMutedDispatched(sheetDeck,stem,false);processor.setStemSoloedDispatched(sheetDeck,stem,false);setParameter(processor,prefix(sheetDeck)+"Stem"+DeckPlayer::stemLaneId(stem+1)+"Gain",100);}showStatus("Original mix restored");};
        addButton(prepare);prepare.onClick=[this]{if(sheetDeck>=0)processor.requestDeckAiStemsAsync(sheetDeck);};
        for(int i=0;i<4;++i)
        {
            auto& tool=editTools[(size_t)i];tool.setCaption(juce::StringArray{"Split","Trim","Fade","Level"}[i]);tool.icon=std::array<m::Icon,4>{m::Icon::scissors,m::Icon::trim,m::Icon::fade,m::Icon::level}[(size_t)i];tool.stacked=true;tool.onClick=[this,i]{if(i==0)splitClip();else{editTool=i;updateEditControls();resized();repaint();}};addAndMakeVisible(tool);
            auto& mute=stemMute[(size_t)i];mute.icon=stemIcons[(size_t)i];mute.accent=stemColours[(size_t)i];mute.onClick=[this,i]{if(sheetDeck>=0){const int stem=stemOrder[(size_t)i];processor.setStemMutedDispatched(sheetDeck,stem,!processor.isStemMuted(sheetDeck,stem));}};addAndMakeVisible(mute);
            auto& gain=stemGain[(size_t)i];configureSlider(gain,0,150,1,stemColours[(size_t)i]);gain.onValueChange=[this,i]{if(!updating&&sheetDeck>=0)setParameter(processor,prefix(sheetDeck)+"Stem"+DeckPlayer::stemLaneId(stemOrder[(size_t)i]+1)+"Gain",(float)stemGain[(size_t)i].getValue());};addAndMakeVisible(gain);
        }
        configureSlider(crossfader,0,1,.001);crossfader.onValueChange=[this]{if(!updating)setParameter(processor,"crossfader",(float)crossfader.getValue());};addAndMakeVisible(crossfader);
        configureSlider(inputGain,0,2,.01,m::coral);inputGain.setValue(1);inputGain.onValueChange=[this]{if(!updating&&inputIndex>=0)processor.setInputGainDispatched(inputIndex,(float)inputGain.getValue());};addAndMakeVisible(inputGain);
        configureSlider(editOne,0,1,.01);configureSlider(editTwo,0,1,.01);addAndMakeVisible(editOne);addAndMakeVisible(editTwo);
        editOne.onDragStart=[this]{rememberEdit();};editTwo.onDragStart=[this]{rememberEdit();};
        editOne.onValueChange=[this]{applyEditControls();};editTwo.onValueChange=[this]{applyEditControls();};
        configureSlider(stemSpace,0,1,.01,m::lilac);stemSpace.onValueChange=[this]{if(!updating&&sheetDeck>=0)setParameter(processor,prefix(sheetDeck)+"StemVocalsRevMix",(float)stemSpace.getValue());};addAndMakeVisible(stemSpace);
        timeline.clips=&clips;timeline.onSelect=[this](int i){selectedClip=i;updateEditControls();repaint();};timeline.onSeek=[this](double seconds){editPosition=seconds;if(processor.isArrangementPlaying())processor.setArrangementPositionSeconds(seconds);repaint();};timeline.onBeforeChange=[this]{rememberEdit();};timeline.onChanged=[this]{stopForEdit();updateEditControls();};
        backingWave.onSeek=[this](double seconds){processor.seekDeckSeconds(0,seconds);};
        deckA.onMore=deckB.onMore=[this](int deck){sheetDeck=deck;resized();repaint();};
        deckA.onLoad=deckB.onLoad=[this](int deck){loadTarget=deck;setTab(0);};
        library.onLoadDeck=[this](juce::File file,int deck){if(addingToEdit){addingToEdit=false;openFile(file,true);return;}processor.loadDeckFileAsync(deck,file);loadTarget=-1;setTab(1);setMode(1);};
        library.onRecordOver=[this](juce::File file){processor.loadDeckFileAsync(0,file);loadTarget=-1;setTab(1);setMode(0);};
        library.onEditFile=[this](juce::File file){openFile(file,true);};
        library.onShowProjects=[this]{setTab(2);};
        projects.onSaveRequested=[this](juce::String name){saveProject(name);};projects.onOpenRequested=[this](juce::File file){restoreProject(file);};
        studio.draw=[this](juce::Graphics& g){paintStudio(g);};
        overlay.draw=[this](juce::Graphics& g){paintSheet(g);};
        addAndMakeVisible(viewport);viewport.setViewedComponent(&studio,false);viewport.setScrollBarsShown(true,false);viewport.setScrollBarThickness(3);viewport.setScrollOnDragMode(juce::Viewport::ScrollOnDragMode::nonHover);
        for(auto* child:std::array<juce::Component*,21>{&deckA,&deckB,&backingWave,&liveWave,&timeline,&record,&monitor,&latency,&metronome,&backing,&backingPlay,&sync,&recordSet,&addVoice,&editPlay,&editAdd,&editUndo,&exportButton,&crossfader,&inputGain,&editOne})studio.addAndMakeVisible(child);
        studio.addAndMakeVisible(editTwo);for(auto& tool:editTools)studio.addAndMakeVisible(tool);
        addChildComponent(overlay);
        settings.setTitle("Input settings");record.setTitle("Record voice");backingPlay.setTitle("Play backing track");backing.setTitle("Choose backing track");editPlay.setTitle("Play timeline");editUndo.setTitle("Undo edit");exportButton.setTitle("Export WAV to Bounce");sheetClose.setTitle("Close stem controls");
        crossfader.setName("Crossfader");crossfader.setTitle("Crossfader between A and B");inputGain.setTitle("Microphone input gain");editOne.setTitle("Selected clip adjustment");editTwo.setTitle("Fade out duration");stemSpace.setTitle("Vocal reverb amount");
        for(int i=0;i<4;++i){stemMute[(size_t)i].setTitle("Toggle "+stemNames[(size_t)i]);stemGain[(size_t)i].setTitle(stemNames[(size_t)i]+" level");}
        setTab(1);setMode(0);startTimerHz(30);
    }
    ~Impl() override{stopTimer();exportCancelled->store(true);setLookAndFeel(nullptr);}
    void addButton(m::TouchButton& button){addAndMakeVisible(button);}
    void setTab(int next){rootTab=juce::jlimit(0,2,next);sheetDeck=-1;for(int i=0;i<3;++i)nav[(size_t)i].setToggleState(rootTab==i,juce::dontSendNotification);if(rootTab==0)library.refresh();if(rootTab==2)projects.refresh();resized();repaint();}
    void setMode(int next){mode=juce::jlimit(0,2,next);rootTab=1;sheetDeck=-1;for(int i=0;i<3;++i){modes[(size_t)i].setToggleState(mode==i,juce::dontSendNotification);nav[(size_t)i].setToggleState(i==1,juce::dontSendNotification);}resized();repaint();}
    InputBody* inputBody(){return inputIndex>=0?dynamic_cast<InputBody*>(processor.getChannelBody(inputIndex)):nullptr;}
    void findInput(){inputIndex=-1;for(int i=0;i<processor.getNumChannels();++i)if(processor.getChannelType(i)==ChannelType::input){inputIndex=i;break;}}
    void withMicrophone(std::function<void()> action)
    {
        if(requestingMicrophone)return;requestingMicrophone=true;
        auto safe=juce::Component::SafePointer<Impl>(this);
        MobileAudioSession::requestMicrophone([safe,action=std::move(action)](bool granted){if(!safe)return;safe->requestingMicrophone=false;if(!granted){safe->showStatus("Microphone is unavailable. Allow access in Settings.");return;}safe->findInput();if(safe->inputIndex<0){safe->inputIndex=safe->processor.addChannel(ChannelType::input);if(safe->inputIndex>=0){safe->processor.setChannelName(safe->inputIndex,"Voice");safe->processor.setInputSourceDispatched(safe->inputIndex,0);safe->processor.setInputLowLatencyDispatched(safe->inputIndex,true);}}if(safe->inputIndex<0){safe->showStatus("No free input channel. Remove a channel and try again.");return;}action();});
    }
    void toggleRecording(bool voice)
    {
        if(processor.isMasterRecording()){finishRecording();return;}
        if(voice){withMicrophone([this]{startRecording(true);});return;}startRecording(false);
    }
    void startRecording(bool voice)
    {
        processor.stopLibraryPreview();processor.stopArrangement();
        if(voice&&inputIndex>=0)processor.setInputArmedDispatched(inputIndex,true);
        else{findInput();if(inputIndex>=0)processor.setInputArmedDispatched(inputIndex,false);}
        const auto name=(voice?"Voice session ":"Live set ")+juce::Time::getCurrentTime().formatted("%Y-%m-%d %H-%M-%S");
        auto target=store.recordingsDirectory().getNonexistentChildFile(name,".wav");
        if(!processor.beginMasterRecording(target)){showStatus("Couldn't begin recording. Check your audio connection and storage.");return;}
        recordingVoice=voice;recordingStartedBacking=voice&&processor.getDeckStemReadiness(0).sourcePlayable&&parameter(processor,"deckAPlay")<.5f;if(recordingStartedBacking)setParameter(processor,"deckAPlay",1);showStatus(voice?"Recording your voice + session":"Recording your live mix");
    }
    void finishRecording()
    {
        const auto mic=processor.getMicRecordingTarget();const auto mix=processor.stopMasterRecording();
        if(mix.existsAsFile())store.addFile(mix,"set");
        if(recordingStartedBacking)setParameter(processor,"deckAPlay",0);
        if(recordingVoice&&mic.existsAsFile()){store.addFile(mic,"take");if(clips.empty()){const auto backingTake=processor.getLastDeckPrintedRecordingFile(0);if(backingTake.existsAsFile()&&processor.getDeckPath(0).isNotEmpty())openFile(backingTake,true);}openFile(mic,true,true);}
        if(inputIndex>=0)processor.setInputArmedDispatched(inputIndex,false);
        showStatus("Saved to Bounce");
    }
    void showStatus(const juce::String& value){status=value;statusUntil=juce::Time::getMillisecondCounterHiRes()+7000;repaint();}
    void openFile(const juce::File& file,bool add,bool voiceTake=false)
    {
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
        if(!reader||!std::isfinite(reader->sampleRate)||reader->sampleRate<8000||reader->sampleRate>384000||reader->lengthInSamples<=0){showStatus("This audio file couldn't be opened.");return;}
        stopForEdit();rememberEdit();if(!add)clips.clear();
        const auto known=store.getEntries();
        const auto entry=std::find_if(known.begin(),known.end(),[&](const auto& item){return item.file==file;});
        const bool isVoiceTake=voiceTake||(entry!=known.end()&&entry->kind=="take");
        Clip clip;clip.file=file;clip.lengthSeconds=reader->lengthInSamples/reader->sampleRate;clip.lane=isVoiceTake?1:clips.empty()?0:1;
        if(clip.lane==1){for(const auto& other:clips)if(other.lane==1)clip.timelineStartSeconds=juce::jmax(clip.timelineStartSeconds,other.timelineStartSeconds+other.lengthSeconds);}
        clips.push_back(clip);selectedClip=(int)clips.size()-1;timeline.selected=selectedClip;timeline.refreshFiles();sourceDurations[file.getFullPathName()]=reader->lengthInSamples/reader->sampleRate;if(entry==known.end())store.addFile(file,isVoiceTake?"take":"track");
        editPosition=clip.timelineStartSeconds;timeline.playhead=editPosition;setMode(2);updateEditControls();
    }
    void stopForEdit(){if(processor.isArrangementPlaying()){editPosition=processor.getArrangementPositionSeconds();processor.stopArrangement();}timeline.playhead=editPosition;}
    void rememberEdit(){if(undo.size()>=30)undo.erase(undo.begin());undo.push_back(clips);}
    void undoEdit(){if(undo.empty())return;stopForEdit();clips=std::move(undo.back());undo.pop_back();selectedClip=juce::jmin(selectedClip,(int)clips.size()-1);timeline.selected=selectedClip;timeline.refreshFiles();updateEditControls();repaint();}
    void splitClip()
    {
        if(!juce::isPositiveAndBelow(selectedClip,(int)clips.size())){showStatus("Select a clip to split.");return;}
        auto c=clips[(size_t)selectedClip];const double offset=editPosition-c.timelineStartSeconds;
        if(offset<.05||offset>c.lengthSeconds-.05){showStatus("Move the playhead inside the selected clip.");return;}
        stopForEdit();rememberEdit();Clip right=c;right.sourceStartSeconds+=offset;right.timelineStartSeconds+=offset;right.lengthSeconds-=offset;right.fadeInSeconds=0;
        clips[(size_t)selectedClip].lengthSeconds=offset;clips[(size_t)selectedClip].fadeOutSeconds=0;clips.push_back(right);selectedClip=(int)clips.size()-1;timeline.selected=selectedClip;timeline.refreshFiles();updateEditControls();showStatus("Clip split. Your original audio is safe.");
    }
    void toggleEditPlayback()
    {
        if(processor.isArrangementPlaying()){stopForEdit();return;}if(clips.empty()){showStatus("Add audio from Bounce first.");return;}
        if(processor.isMasterRecording()){showStatus("Finish recording before playing the timeline.");return;}
        processor.stopLibraryPreview();for(int i=0;i<2;++i)setParameter(processor,prefix(i)+"Play",0);
        if(editPosition>=timeline.duration()-.05)editPosition=0;
        processor.buildAndStartArrangement(clips,0,editPosition);
    }
    void updateEditControls()
    {
        updating=true;const bool valid=juce::isPositiveAndBelow(selectedClip,(int)clips.size());editOne.setEnabled(valid);editTwo.setEnabled(valid);
        if(valid)
        {
            const auto& c=clips[(size_t)selectedClip];
            const auto accent=c.lane==0?m::mint:m::coral;
            for(auto* slider:{&editOne,&editTwo}){slider->setColour(juce::Slider::trackColourId,accent);slider->setColour(juce::Slider::thumbColourId,accent);}
            if(editTool==1){editOne.setSliderStyle(juce::Slider::TwoValueHorizontal);double sourceLength=c.sourceStartSeconds+c.lengthSeconds;auto found=sourceDurations.find(c.file.getFullPathName());if(found!=sourceDurations.end())sourceLength=found->second;else{std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(c.file));if(reader){sourceLength=reader->lengthInSamples/reader->sampleRate;sourceDurations[c.file.getFullPathName()]=sourceLength;}}editOne.setRange(0,juce::jmax(.01,sourceLength),.01);editOne.setMinAndMaxValues(c.sourceStartSeconds,c.sourceStartSeconds+c.lengthSeconds,juce::dontSendNotification);}
            else if(editTool==2){editOne.setSliderStyle(juce::Slider::LinearHorizontal);editOne.setRange(0,juce::jmax(.01,c.lengthSeconds/2),.01);editTwo.setRange(0,juce::jmax(.01,c.lengthSeconds/2),.01);editOne.setValue(c.fadeInSeconds,juce::dontSendNotification);editTwo.setValue(c.fadeOutSeconds,juce::dontSendNotification);}
            else{editOne.setSliderStyle(juce::Slider::LinearHorizontal);editOne.setRange(-36,12,.1);editOne.setValue(juce::Decibels::gainToDecibels(c.gain,-36.f),juce::dontSendNotification);}
        }
        for(int i=0;i<4;++i)editTools[(size_t)i].setToggleState(i==editTool,juce::dontSendNotification);
        updating=false;repaint();
    }
    void applyEditControls()
    {
        if(updating||!juce::isPositiveAndBelow(selectedClip,(int)clips.size()))return;stopForEdit();auto& c=clips[(size_t)selectedClip];
        if(editTool==1){c.sourceStartSeconds=editOne.getMinValue();c.lengthSeconds=juce::jmax(.01,editOne.getMaxValue()-editOne.getMinValue());c.fadeInSeconds=juce::jmin(c.fadeInSeconds,c.lengthSeconds/2);c.fadeOutSeconds=juce::jmin(c.fadeOutSeconds,c.lengthSeconds/2);}
        else if(editTool==2){c.fadeInSeconds=editOne.getValue();c.fadeOutSeconds=editTwo.getValue();}
        else c.gain=juce::Decibels::decibelsToGain((float)editOne.getValue());
        timeline.repaint();repaint();
    }
    juce::var editState()const
    {
        auto* object=new juce::DynamicObject;object->setProperty("title",projectTitle);object->setProperty("position",editPosition);juce::Array<juce::var> values;
        for(const auto& c:clips){auto* item=new juce::DynamicObject;item->setProperty("file",c.file.getFullPathName());item->setProperty("start",c.timelineStartSeconds);item->setProperty("source",c.sourceStartSeconds);item->setProperty("length",c.lengthSeconds);item->setProperty("gain",c.gain);item->setProperty("fadeIn",c.fadeInSeconds);item->setProperty("fadeOut",c.fadeOutSeconds);item->setProperty("lane",c.lane);values.add(juce::var(item));}
        object->setProperty("clips",values);return juce::var(object);
    }
    void saveProject(juce::String name)
    {
        if(processor.isMasterRecording()){projects.setStatus("Finish recording before saving your project.");return;}
        if(name.trim().isEmpty())name=projectTitle;projectTitle=name.trim();juce::MemoryBlock state;processor.getStateInformation(state);
        const auto result=store.saveProject(projectTitle,state,editState());projects.setStatus(result.wasOk()?"Project saved. Your audio stays in Bounce.":result.getErrorMessage());projects.refresh();repaint();
    }
    void restoreProject(const juce::File& file)
    {
        if(processor.isMasterRecording()){projects.setStatus("Finish recording before opening another project.");return;}
        juce::MemoryBlock state;juce::var edit;juce::StringPairArray relocatedPaths;const auto result=store.restoreProject(file,state,edit,&relocatedPaths);if(result.failed()){projects.setStatus(result.getErrorMessage());return;}
        if(relocatedPaths.size()>0&&!processor.remapStateMediaPaths(state,relocatedPaths)){projects.setStatus("The project's audio paths couldn't be restored.");return;}
        std::vector<Clip> restored;int missing=0;
        const auto clipValues=edit.getProperty("clips",juce::var());
        if(auto* array=clipValues.getArray())
        {
            if(array->size()>256){projects.setStatus("This project has too many clips to open on mobile.");return;}
            for(const auto& value:*array)
            {
                Clip c;c.file=juce::File(value.getProperty("file","").toString());
                if(!c.file.existsAsFile()){++missing;continue;}
                c.timelineStartSeconds=(double)value.getProperty("start",0);c.sourceStartSeconds=(double)value.getProperty("source",0);c.lengthSeconds=(double)value.getProperty("length",0);c.gain=(float)value.getProperty("gain",1);c.fadeInSeconds=(double)value.getProperty("fadeIn",0);c.fadeOutSeconds=(double)value.getProperty("fadeOut",0);c.lane=(int)value.getProperty("lane",0);
                std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(c.file));
                const bool validReader=reader&&std::isfinite(reader->sampleRate)&&reader->sampleRate>=8000&&reader->sampleRate<=384000&&reader->lengthInSamples>0;
                const double sourceDuration=validReader?reader->lengthInSamples/reader->sampleRate:0;
                const bool valid=validReader&&std::isfinite(c.timelineStartSeconds)&&std::isfinite(c.sourceStartSeconds)&&std::isfinite(c.lengthSeconds)&&std::isfinite(c.gain)&&std::isfinite(c.fadeInSeconds)&&std::isfinite(c.fadeOutSeconds)
                    &&c.timelineStartSeconds>=0&&c.sourceStartSeconds>=0&&c.lengthSeconds>0&&c.timelineStartSeconds+c.lengthSeconds<=86400
                    &&c.sourceStartSeconds+c.lengthSeconds<=sourceDuration+.001&&c.gain>=0&&c.gain<=4&&c.fadeInSeconds>=0&&c.fadeOutSeconds>=0&&c.fadeInSeconds<=c.lengthSeconds&&c.fadeOutSeconds<=c.lengthSeconds&&c.lane>=0&&c.lane<16;
                if(!valid){projects.setStatus("This project contains an invalid audio clip.");return;}
                sourceDurations[c.file.getFullPathName()]=sourceDuration;restored.push_back(c);
            }
        }
        processor.stopLibraryPreview();processor.stopArrangement();processor.setStateInformation(state.getData(),(int)state.getSize());clips=std::move(restored);undo.clear();projectTitle=edit.getProperty("title",file.getFileNameWithoutExtension()).toString();editPosition=(double)edit.getProperty("position",0);if(!std::isfinite(editPosition)||editPosition<0)editPosition=0;editPosition=juce::jmin(editPosition,86400.0);selectedClip=clips.empty()?-1:0;timeline.selected=selectedClip;timeline.playhead=editPosition;timeline.refreshFiles();updateEditControls();setMode(clips.empty()?0:2);showStatus(missing?juce::String(missing)+" missing audio file(s) were skipped.":"Project opened");
    }
    void exportEdit()
    {
        if(exporting){showStatus("Your export is already being made.");return;}
        if(clips.empty()){showStatus("Add audio to the timeline before exporting.");return;}
        if(processor.isMasterRecording()){showStatus("Finish recording before exporting.");return;}
        const auto folder=store.recordingsDirectory();
        if(folder.createDirectory().failed()){showStatus("Couldn't create the export folder. Check available storage.");return;}
        exporting=true;showStatus("Making your WAV...");
        const auto destination=folder.getNonexistentChildFile(projectTitle+" export",".wav");
        auto copy=clips;auto safe=juce::Component::SafePointer<Impl>(this);auto cancelled=exportCancelled;
        // Offline export reads bounded blocks. It never touches the live audio graph.
        std::thread([copy=std::move(copy),destination,safe,cancelled]
        {
            juce::AudioFormatManager readerFormats;readerFormats.registerBasicFormats();
            struct Source{Clip clip;std::unique_ptr<juce::AudioFormatReader> reader;juce::AudioBuffer<float> scratch;};
            std::vector<Source> sources;double end=0;juce::String error;
            for(const auto& clip:copy){auto reader=std::unique_ptr<juce::AudioFormatReader>(readerFormats.createReaderFor(clip.file));if(!reader||!std::isfinite(reader->sampleRate)||reader->sampleRate<8000||reader->sampleRate>384000||reader->lengthInSamples<=0){error="A source file couldn't be read.";break;}end=juce::jmax(end,clip.timelineStartSeconds+clip.lengthSeconds);Source s;s.clip=clip;s.scratch.setSize(2,(int)std::ceil(1024.0*reader->sampleRate/48000.0)+4);s.reader=std::move(reader);sources.push_back(std::move(s));}
            std::unique_ptr<juce::AudioFormatWriter> writer;
            if(error.isEmpty())
            {
                std::unique_ptr<juce::OutputStream> stream=destination.createOutputStream();juce::WavAudioFormat format;
                if(stream){writer=format.createWriterFor(stream,juce::AudioFormatWriterOptions{}.withSampleRate(48000).withNumChannels(2).withBitsPerSample(24));}
                if(!writer)error="Couldn't create the exported file.";
            }
            juce::AudioBuffer<float> output(2,1024);const juce::int64 frames=(juce::int64)std::ceil(end*48000);
            for(juce::int64 frame=0;writer&&frame<frames&&!cancelled->load();frame+=1024)
            {
                const int count=(int)juce::jmin<juce::int64>(1024,frames-frame);output.clear();
                for(auto& source:sources)
                {
                    const auto& c=source.clip;const double blockStart=frame/48000.0;
                    const int begin=juce::jlimit(0,count,(int)std::ceil((c.timelineStartSeconds-blockStart)*48000));
                    const int finish=juce::jlimit(0,count,(int)std::ceil((c.timelineStartSeconds+c.lengthSeconds-blockStart)*48000));
                    if(begin>=finish)continue;
                    const double first=(blockStart+begin/48000.0-c.timelineStartSeconds+c.sourceStartSeconds)*source.reader->sampleRate;
                    const auto firstFrame=(juce::int64)std::floor(first);const int needed=(int)std::ceil((finish-begin)*source.reader->sampleRate/48000)+2;
                    source.scratch.clear();if(!source.reader->read(&source.scratch,0,needed,firstFrame,true,true)){error="A source file couldn't be decoded.";break;}
                    for(int i=begin;i<finish;++i)
                    {
                        const double relative=blockStart+i/48000.0-c.timelineStartSeconds;const double at=first-firstFrame+(i-begin)*source.reader->sampleRate/48000;
                        const int a=(int)at;const float fraction=(float)(at-a);
                        float gain=c.gain;if(c.fadeInSeconds>0)gain*=juce::jlimit(0.f,1.f,(float)(relative/c.fadeInSeconds));if(c.fadeOutSeconds>0)gain*=juce::jlimit(0.f,1.f,(float)((c.lengthSeconds-relative)/c.fadeOutSeconds));
                        for(int ch=0;ch<2;++ch){const auto* data=source.scratch.getReadPointer(ch);output.addSample(ch,i,(data[a]+fraction*(data[a+1]-data[a]))*gain);}
                    }
                }
                if(error.isNotEmpty()||!writer->writeFromAudioSampleBuffer(output,0,count)){if(error.isEmpty())error="The export could not be written.";break;}
            }
            writer.reset();
            if(cancelled->load()||error.isNotEmpty())destination.deleteFile();
            if(!cancelled->load())juce::MessageManager::callAsync([safe,destination,error]{if(!safe)return;safe->exporting=false;if(error.isNotEmpty())safe->showStatus(error);else{safe->store.addFile(destination,"set");safe->showStatus("WAV saved to Bounce");safe->setTab(0);safe->library.showEntry(destination);}});
        }).detach();
    }
    void timerCallback() override
    {
        if(rootTab!=1)return;
        findInput();const auto* input=inputBody();const bool recording=processor.isMasterRecording();
        if(mode==0)
        {
            liveWave.push(input?input->getInputPeak():0.f);
            backingWave.setFile(juce::File(processor.getDeckPath(0)));backingWave.setPosition(processor.getDeckPlayheadSeconds(0));
            monitor.setToggleState(input&&input->isMonitorEnabled(),juce::dontSendNotification);
            latency.setToggleState(!input||input->bypassChannelLatency(),juce::dontSendNotification);
            metronome.setToggleState(processor.isMetronomeEnabled(),juce::dontSendNotification);
            record.icon=recording?m::Icon::stop:m::Icon::mic;record.repaint();
            backingPlay.icon=parameter(processor,"deckAPlay")>.5f?m::Icon::pause:m::Icon::play;backingPlay.setEnabled(processor.getDeckStemReadiness(0).sourcePlayable);backingPlay.repaint();
            studio.repaint(0,0,studio.getWidth(),65);studio.repaint(14,voiceRect.getY(),studio.getWidth()-28,voiceRect.getHeight());
        }
        else if(mode==1)
        {
            deckA.refresh();deckB.refresh();updating=true;crossfader.setValue(parameter(processor,"crossfader"),juce::dontSendNotification);updating=false;
            recordSet.setCaption(recording?"Stop recording":"Record set");recordSet.icon=recording?m::Icon::stop:m::Icon::mic;
        }
        else
        {
            const bool playing=processor.isArrangementPlaying();if(playing){editPosition=processor.getArrangementPositionSeconds();timeline.playhead=editPosition;timeline.repaint();}
            editPlay.icon=playing?m::Icon::pause:m::Icon::play;editPlay.repaint();studio.repaint(0,0,studio.getWidth(),55);
        }
        if(sheetDeck>=0)
        {
            const auto state=processor.getDeckStemReadiness(sheetDeck);updating=true;
            for(int i=0;i<4;++i){stemGain[(size_t)i].setEnabled(state.controlsReady);stemMute[(size_t)i].setEnabled(state.controlsReady);stemGain[(size_t)i].setValue(parameter(processor,prefix(sheetDeck)+"Stem"+DeckPlayer::stemLaneId(stemOrder[(size_t)i]+1)+"Gain"),juce::dontSendNotification);stemMute[(size_t)i].setToggleState(state.controlsReady&&!processor.isStemMuted(sheetDeck,stemOrder[(size_t)i]),juce::dontSendNotification);}
            stemSpace.setEnabled(state.controlsReady);stemSpace.setValue(parameter(processor,prefix(sheetDeck)+"StemVocalsRevMix"),juce::dontSendNotification);prepare.setEnabled(state.canPrepare&&!state.controlsReady);original.setEnabled(state.sourcePlayable&&!state.controlsReady);updating=false;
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
        g.setColour(m::panel);g.fillRect(0,navTop,getWidth(),getHeight()-navTop);g.setColour(m::line);g.drawHorizontalLine(navTop,0,(float)getWidth());
        if(status.isNotEmpty()&&sheetDeck<0){auto a=juce::Rectangle<float>(16,(float)navTop-49,(float)getWidth()-32,40);g.setColour(m::raised);g.fillRoundedRectangle(a,12);m::label(g,status,a.reduced(12,2),12,m::text,false,juce::Justification::centred);}

    }
    void paintStudio(juce::Graphics& g)
    {
        const int w=studio.getWidth(),h=studio.getHeight();
        if(mode==0)
        {
            const bool recording=processor.isMasterRecording();const auto rate=processor.getRecordingSampleRate();const auto seconds=recording&&rate>0?processor.getRecordedSamples()/rate:0.0;
            m::label(g,recording?"RECORDING":"READY TO RECORD",{16,0,(float)w-32,22},10,recording?m::coral:m::muted,true,juce::Justification::centred);
            m::label(g,m::time(seconds)+"."+juce::String((int)(seconds*10)%10),{16,23,(float)w-32,38},30,m::text,true,juce::Justification::centred);
            m::card(g,voiceRect.toFloat());m::drawIcon(g,m::Icon::mic,voiceRect.toFloat().withTrimmedLeft(14).withTrimmedTop(13).withSize(24,24),m::coral);
            m::label(g,"Voice",{(float)voiceRect.getX()+48,(float)voiceRect.getY()+12,130,23},16,m::text,true);
            const auto* input=inputBody();const bool connected=input&&input->isConnected();
            m::label(g,connected?MobileAudioSession::getRouteDescription():"Tap record to connect your microphone",{(float)voiceRect.getX()+16,(float)voiceRect.getY()+40,(float)voiceRect.getWidth()-32,18},11,m::muted);
            const float peak=input?input->getInputPeak():0;auto meter=voiceRect.toFloat().reduced(16).withTrimmedTop(47).withHeight(7);g.setColour(m::line);g.fillRoundedRectangle(meter,3);g.setColour(input&&input->isClipping()?m::coral:m::mint);g.fillRoundedRectangle(meter.withWidth(meter.getWidth()*juce::jlimit(0.f,1.f,std::sqrt(peak))),3);
            m::label(g,input&&input->isClipping()?"Clipping / lower your input":"INPUT",{(float)voiceRect.getX()+16,(float)voiceRect.getBottom()-18,180,12},9,input&&input->isClipping()?m::coral:m::muted);
            m::label(g,input&&input->isMonitorEnabled()?"Monitor on":"Monitor off",{(float)voiceRect.getRight()-118,(float)voiceRect.getY()+15,100,18},10,input&&input->isMonitorEnabled()?m::mint:m::muted,false,juce::Justification::centredRight);
            m::card(g,backingRect.toFloat());m::drawIcon(g,m::Icon::music,{(float)backingRect.getX()+14,(float)backingRect.getY()+12,24,24},m::mint);
            const auto file=juce::File(processor.getDeckPath(0));m::label(g,file.existsAsFile()?file.getFileNameWithoutExtension():"Add a backing track",{(float)backingRect.getX()+46,(float)backingRect.getY()+10,(float)backingRect.getWidth()-114,22},14,m::text,true);
            m::label(g,file.existsAsFile()?deckInfo(processor,0):"Choose a track from Bounce",{(float)backingRect.getX()+46,(float)backingRect.getY()+32,(float)backingRect.getWidth()-114,16},10,m::muted);
            m::label(g,recording?"Tap to finish / saves to Bounce":"Record your voice. Keep the moment.",{16,(float)h-25,(float)w-32,18},11,m::muted,false,juce::Justification::centred);
            if(showInput){m::card(g,inputRect.toFloat());m::label(g,"Input gain",inputRect.toFloat().reduced(12).removeFromTop(22),12,m::text,true);m::label(g,"Direct keeps the input path light",inputRect.toFloat().reduced(12).removeFromBottom(18),10,m::muted);}
        }
        else if(mode==1)
        {
            m::label(g,"A",{16,(float)crossfader.getY(),22,44},14,m::mint,true,juce::Justification::centred);m::label(g,"B",{(float)w-38,(float)crossfader.getY(),22,44},14,m::lilac,true,juce::Justification::centred);
        }
        else
        {
            m::label(g,clips.empty()?"Your timeline":"Shape your take",{16,4,(float)w-96,24},19,m::text,true);
            m::label(g,m::time(editPosition)+" / "+m::time(timeline.duration()),{16,29,(float)w-32,21},12,m::muted);
            m::card(g,editControlRect.toFloat());
            const bool valid=juce::isPositiveAndBelow(selectedClip,(int)clips.size());const auto title=valid?clips[(size_t)selectedClip].file.getFileNameWithoutExtension():"Select a clip to edit";
            m::label(g,title,editControlRect.toFloat().reduced(14).removeFromTop(20),13,m::text,true);
            if(valid)
            {
                const auto& c=clips[(size_t)selectedClip];juce::String detail;
                if(editTool==1)detail="Trim  /  "+m::time(c.sourceStartSeconds)+" - "+m::time(c.sourceStartSeconds+c.lengthSeconds);
                else if(editTool==2)detail="Fade in "+juce::String(c.fadeInSeconds,1)+"s  /  Fade out "+juce::String(c.fadeOutSeconds,1)+"s";
                else detail="Level  /  "+juce::String(juce::Decibels::gainToDecibels(c.gain,-36.f),1)+" dB";
                m::label(g,detail,{(float)editControlRect.getX()+14,(float)editControlRect.getY()+36,(float)editControlRect.getWidth()-28,20},11,m::muted);
            }
        }
    }
    void paintSheet(juce::Graphics& g)
    {
        g.setColour(juce::Colours::black.withAlpha(.68f));g.fillRect(0,0,getWidth(),navTop);
        auto sheet=sheetRect.toFloat();m::card(g,sheet,24,m::panel);
        g.setColour(m::line);g.fillRoundedRectangle(sheet.getCentreX()-21,sheet.getY()+9,42,4,2);
        m::label(g,"Deck "+juce::String(sheetDeck==0?"A":"B")+" / Stems",{sheet.getX()+20,sheet.getY()+25,sheet.getWidth()-90,28},21,m::text,true);
        auto readiness=processor.getDeckStemReadiness(sheetDeck);
        m::label(g,readiness.detail,{sheet.getX()+20,sheet.getY()+58,sheet.getWidth()-40,24},11,readiness.controlsReady?m::mint:m::muted);
        for(int i=0;i<4;++i){const float y=sheet.getY()+94+i*66;m::label(g,stemNames[(size_t)i],{sheet.getX()+75,y,120,22},14,stemColours[(size_t)i],true);m::label(g,juce::String((int)stemGain[(size_t)i].getValue())+"%",{sheet.getRight()-66,y,48,22},11,m::muted,false,juce::Justification::centredRight);}
        m::label(g,"Vocal reverb",{sheet.getX()+20,sheet.getY()+363,140,22},12,m::text,true);
        if(!readiness.controlsReady)m::label(g,"Reset stem cuts to hear the original mix.",{sheet.getX()+20,sheet.getBottom()-80,sheet.getWidth()-40,22},11,m::muted);
    }
    void resized() override
    {
        if(getWidth()<=0||getHeight()<=0)return;
        safeTop=10;int safeBottom=10;
       #if JUCE_IOS
        if(auto* display=juce::Desktop::getInstance().getDisplays().getDisplayForRect(getScreenBounds())){safeTop=juce::jmax(10,display->safeAreaInsets.getTop());safeBottom=juce::jmax(10,display->safeAreaInsets.getBottom());}
       #else
        const auto previewTop=juce::SystemStats::getEnvironmentVariable("STEMDECK_PREVIEW_SAFE_TOP",{});
        const auto previewBottom=juce::SystemStats::getEnvironmentVariable("STEMDECK_PREVIEW_SAFE_BOTTOM",{});
        if(previewTop.isNotEmpty())safeTop=juce::jlimit(0,100,previewTop.getIntValue());
        if(previewBottom.isNotEmpty())safeBottom=juce::jlimit(0,80,previewBottom.getIntValue());
       #endif
        navTop=getHeight()-68-safeBottom;const int w=getWidth();
        for(int i=0;i<3;++i)nav[(size_t)i].setBounds(12+i*(w-24)/3,navTop+4,(w-24)/3,60);
        library.setVisible(rootTab==0);projects.setVisible(rootTab==2);viewport.setVisible(rootTab==1);settings.setVisible(rootTab==1);projectButton.setVisible(rootTab==1);projectButton.setBounds(12,safeTop+7,44,44);settings.setBounds(w-60,safeTop+7,44,44);
        for(int i=0;i<3;++i){modes[(size_t)i].setVisible(rootTab==1);modes[(size_t)i].setBounds(20+i*(w-40)/3,safeTop+66,(w-40)/3,44);}
        library.setBounds(0,safeTop,w,navTop-safeTop);projects.setBounds(0,safeTop,w,navTop-safeTop);
        const int contentTop=safeTop+124,available=juce::jmax(1,navTop-contentTop-8);
        viewport.setBounds(0,contentTop,w,available);const int contentHeight=juce::jmax(available,mode==1?538:528);studio.setSize(w,contentHeight);
        auto visible=[this](juce::Component& c,int forMode){c.setVisible(rootTab==1&&mode==forMode);};
        visible(deckA,1);visible(deckB,1);visible(crossfader,1);visible(sync,1);visible(recordSet,1);visible(addVoice,1);
        visible(liveWave,0);visible(backingWave,0);visible(record,0);visible(monitor,0);visible(latency,0);visible(metronome,0);visible(backing,0);visible(backingPlay,0);
        visible(timeline,2);visible(editPlay,2);visible(editAdd,2);visible(editUndo,2);visible(exportButton,2);for(auto& c:editTools)visible(c,2);
        editOne.setVisible(rootTab==1&&mode==2);editTwo.setVisible(rootTab==1&&mode==2&&editTool==2);
        inputGain.setVisible(rootTab==1&&mode==0&&showInput);
        const int h=contentHeight;
        if(mode==0)
        {
            liveWave.setBounds(16,61,w-32,juce::jmax(44,h-481));const int top=liveWave.getBottom()+10;
            voiceRect={16,top,w-32,88};backingRect={16,top+98,w-32,94};
            backing.setBounds(18,backingRect.getY()+2,w-90,49);backing.setCaption("");backingPlay.setBounds(w-74,backingRect.getY()+9,44,44);backingWave.setBounds(30,backingRect.getY()+50,w-60,36);
            const int optionY=backingRect.getBottom()+10,gap=8,optionW=(w-32-2*gap)/3;
            monitor.setBounds(16,optionY,optionW,62);latency.setBounds(16+optionW+gap,optionY,optionW,62);metronome.setBounds(16+2*(optionW+gap),optionY,optionW,62);
            record.setBounds(w/2-36,h-104,72,72);inputRect={16,top,w-32,112};inputGain.setBounds(30,top+35,w-60,44);
            if(showInput)inputGain.toFront(false);
        }
        else if(mode==1)
        {
            const int cardH=(h-177)/2;deckA.setBounds(16,0,w-32,cardH);deckB.setBounds(16,cardH+46,w-32,cardH);
            sync.setBounds(w/2-76,cardH+2,152,44);crossfader.setBounds(43,h-111,w-86,44);recordSet.setBounds(16,h-58,(w-40)/2,50);addVoice.setBounds(24+(w-40)/2,h-58,(w-40)/2,50);
        }
        else
        {
            exportButton.setBounds(w-62,0,44,44);timeline.setBounds(4,63,w-8,h-343);
            const int toolY=timeline.getBottom()+8,toolW=(w-38)/4;
            for(int i=0;i<4;++i)editTools[(size_t)i].setBounds(16+i*(toolW+2),toolY,toolW,63);
            editControlRect={16,toolY+75,w-32,119};editOne.setBounds(28,editControlRect.getY()+56,w-56,44);editTwo.setBounds(w/2,editControlRect.getY()+70,w/2-28,44);
            if(editTool==2)editOne.setBounds(28,editControlRect.getY()+70,w/2-36,44);
            editUndo.setBounds(16,h-60,50,50);editPlay.setBounds(w/2-40,h-60,80,50);editAdd.setBounds(w-92,h-60,76,50);
        }
        const bool sheet=sheetDeck>=0&&rootTab==1;const int sheetHeight=juce::jmin(navTop-safeTop,478);sheetRect={8,navTop-sheetHeight,w-16,sheetHeight};
        sheetClose.setVisible(sheet);prepare.setVisible(sheet);original.setVisible(sheet);stemSpace.setVisible(sheet);for(auto& c:stemMute)c.setVisible(sheet);for(auto& c:stemGain)c.setVisible(sheet);
        if(sheet)
        {
            // The overlay itself intercepts touches; controls cannot reach the deck beneath it.
            overlay.setBounds(0,0,w,navTop);overlay.setVisible(true);overlay.toFront(false);
            sheetClose.setBounds(w-64,sheetRect.getY()+22,44,44);
            for(int i=0;i<4;++i){const int y=sheetRect.getY()+94+i*66;stemMute[(size_t)i].setBounds(24,y,44,51);stemGain[(size_t)i].setBounds(81,y+21,w-113,44);}
            stemSpace.setBounds(158,sheetRect.getY()+355,w-192,44);prepare.setBounds(24,sheetRect.getBottom()-62,(w-56)/2,46);original.setBounds(32+(w-56)/2,sheetRect.getBottom()-62,(w-56)/2,46);
            for(auto* c:std::array<juce::Component*,4>{&sheetClose,&prepare,&original,&stemSpace})c->toFront(false);for(auto& c:stemMute)c.toFront(false);for(auto& c:stemGain)c.toFront(false);
        }else overlay.setVisible(false);
    }
    struct Surface final:juce::Component{std::function<void(juce::Graphics&)> draw;void paint(juce::Graphics& g)override{if(draw)draw(g);}};
    MainPluginProcessor& processor;
    m::LookAndFeel look;
    juce::AudioFormatManager formats;
    juce::AudioThumbnailCache cache{48};
    MobileLibraryStore store;
    MobileLibraryView library;
    MobileProjectsView projects;
    Surface studio,overlay;
    juce::Viewport viewport;
    DeckCard deckA,deckB;
    Waveform backingWave;
    LiveWaveform liveWave;
    Timeline timeline;
    std::array<m::TouchButton,3> nav,modes;
    m::TouchButton projectButton{{},m::Icon::folder},settings{{},m::Icon::settings},record{{},m::Icon::mic},monitor{"Monitor"},latency{"Direct"},metronome{"Metronome"},backing,backingPlay{{},m::Icon::play};
    m::TouchButton sync{"Sync A to B",m::Icon::link},recordSet{"Record set",m::Icon::mic},addVoice{"Add voice",m::Icon::plus};
    m::TouchButton editPlay{{},m::Icon::play},editAdd{"Add",m::Icon::plus},editUndo{{},m::Icon::undo},exportButton{{},m::Icon::share};
    m::TouchButton sheetClose{{},m::Icon::close},prepare{"Prepare stems"},original{"Play original"};
    std::array<m::TouchButton,4> editTools,stemMute;
    std::array<juce::Slider,4> stemGain;
    juce::Slider crossfader,inputGain,editOne,editTwo,stemSpace;
    std::map<juce::String,double> sourceDurations;
    std::vector<Clip> clips;
    std::vector<std::vector<Clip>> undo;
    juce::Rectangle<int> voiceRect,backingRect,editControlRect,inputRect,sheetRect;
    int rootTab=1,mode=0,sheetDeck=-1,inputIndex=-1,selectedClip=-1,editTool=1,loadTarget=-1,safeTop=10,navTop=750;
    bool requestingMicrophone=false,updating=false,showInput=false,recordingVoice=false,recordingStartedBacking=false,addingToEdit=false,exporting=false;
    double editPosition=0,statusUntil=0;
    juce::String projectTitle="Untitled session",status;
    std::shared_ptr<std::atomic<bool>> exportCancelled=std::make_shared<std::atomic<bool>>(false);
};

MobilePluginEditor::MobilePluginEditor(MainPluginProcessor& processor):juce::AudioProcessorEditor(processor),impl(std::make_unique<Impl>(processor))
{
    setOpaque(true);addAndMakeVisible(*impl);setSize(390,844);
}
MobilePluginEditor::~MobilePluginEditor()=default;
void MobilePluginEditor::paint(juce::Graphics& g){g.fillAll(m::bg);}
void MobilePluginEditor::resized(){if(impl)impl->setBounds(getLocalBounds());}
void MobilePluginEditor::setRootTabForPreview(int tab){impl->setTab(tab);}
void MobilePluginEditor::setStudioModeForPreview(int mode){impl->setMode(mode);}
void MobilePluginEditor::openStemSheetForPreview(int deck){impl->setMode(1);impl->sheetDeck=juce::jlimit(0,1,deck);impl->resized();impl->repaint();}
void MobilePluginEditor::openAudioInEditor(const juce::File& file){impl->openFile(file,true);}

void MobilePluginEditor::openLibraryEntryForPreview(const juce::File& file){impl->setTab(0);impl->library.showEntry(file);}
