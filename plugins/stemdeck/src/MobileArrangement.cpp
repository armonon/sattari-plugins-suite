#include "MobileArrangement.h"
#include "MobileLibrary.h"
#include "MobileExport.h"
#include "MobileStreamingZip.h"
#include "MobileDesignTokens.h"
#include "MainPluginEditor.h"
#include "ArrangementMixdownJob.h"
#include "ArrangementComping.h"
#include "MobileMidiGrid.h"
#include <map>
#include <optional>

namespace mobile = stemdeck::mobile;
namespace
{
juce::var object (std::initializer_list<std::pair<juce::Identifier, juce::var>> values)
{
    auto* o = new juce::DynamicObject();
    for (const auto& p : values) o->setProperty (p.first, p.second);
    return juce::var (o);
}
}

struct MobileArrangementView::Impl : private juce::Timer
{
    using Model = MainPluginEditor::ArrangementRecorderView;
    using Clip = Model::LaneClip;
    using Spec = MainPluginProcessor::ArrangementClipSpec;
    enum class Tool { move, trim, fade, automation };
    struct Take { juce::String name; juce::ValueTree state; };
    MobileArrangementView& owner;
    MainPluginProcessor& processor;
    MobileLibraryStore& library;
    juce::AudioFormatManager formats;
    juce::AudioThumbnailCache thumbnails { 32 };
    Model model;
    juce::ThreadPool jobs { 1 };
    mobile::LookAndFeel look;
    std::vector<Take> takes;
    std::optional<Clip> clipboard;
    Tool tool = Tool::move;
    int automationKind = Model::volumeAuto;
    bool preparingPerformance = false, externalTransport = false;
    unsigned int performanceGeneration=0;
    double viewStart = 0.0, viewSpan = 12.0;
    int firstLane = 0;
    juce::String exportReport;
    bool exporting = false, referenceOnly = false, adjusting = false, sliderDragging = false;
    juce::String status { "Add audio or open a captured take" };
    mobile::TouchButton play { {}, mobile::Icon::play }, add { {}, mobile::Icon::plus },
        exportButton { {}, mobile::Icon::share }, move { "Move" }, trim { "Trim" },
        fade { "Fade" }, automate { "Fader" }, more { {}, mobile::Icon::more },
        undo { {}, mobile::Icon::undo }, redo { "Redo" }, snap { "Snap" },
        zoomOut { "-" }, zoomIn { "+" }, takeButton { "Takes" };
    juce::Slider level;
    juce::Label info, position;
    juce::Rectangle<int> footer;
    MobileMidiGrid midiEditor;
    int midiLane=-1,midiClip=-1;

    // "CHANNEL A" is a saved default; the phone reads it out in normal type.
    juce::String laneName (int lane) const
    {
        const auto name = model.getTrackState (lane).name;
        return name.startsWith ("CHANNEL ") ? "Channel " + name.substring (8) : name;
    }
    // A stem printed from a take wears its stem colour. Everything else is grey.
    static int stemOf (const Clip& c) { return c.performed != nullptr ? c.performed->stem : -1; }
    static juce::Colour clipFace (const Clip& c)
    { const int stem = stemOf (c); return stem >= 0 ? mobile::stemFill (stem) : mobile::well; }
    // The colour an exported track carries into Ableton Live.
    juce::Colour laneColour (int lane) const
    {
        if (juce::isPositiveAndBelow (lane, Model::numLanes))
            for (const auto& c : model.clips[(size_t) lane]) if (stemOf (c) >= 0) return clipFace (c);
        return mobile::trackColour (lane);
    }

    struct Canvas final : juce::Component
    {
        Impl& ui;
        struct Hit { int lane = -1, index = -1; juce::Rectangle<float> rect; bool midi=false; };
        std::vector<Hit> hits;
        std::map<int, juce::Point<float>> fingers;
        Model::LaneSnapshot before;
        Clip original;
        int downLane = -1, downClip = -1, activePoint = -1;
        bool draggingClip = false, draggingLoop = false, panning = false, changed = false, pinching = false;
        bool endHandle = false;
        juce::Point<float> down;
        double panStart = 0, pinchSpan = 0, pinchDistance = 0, pinchTime = 0;
        int panLane = 0;
        static constexpr float header = 68.0f, ruler = 32.0f, laneHeight = 72.0f;
        explicit Canvas (Impl& parent) : ui (parent)
        { setName ("Arrangement timeline"); setTitle ("Drag clips to move; use Trim, Fade or Fader tools"); setWantsKeyboardFocus (true); }
        double atX (float x) const { return juce::jmax (0.0, ui.viewStart + (x-header) / juce::jmax (1.0f, (float) getWidth()-header) * ui.viewSpan); }
        float xAt (double seconds) const { return header + (float) ((seconds-ui.viewStart) / ui.viewSpan) * ((float)getWidth()-header); }
        int laneAt (float y) const
        {
            const auto lanes = ui.displayLanes();
            const int row = (int) std::floor ((y-ruler)/laneHeight) + ui.firstLane;
            return juce::isPositiveAndBelow (row, (int)lanes.size()) ? lanes[(size_t)row] : -1;
        }
        juce::Rectangle<float> rowFor (int lane) const
        {
            const auto lanes = ui.displayLanes();
            const auto i = std::find (lanes.begin(), lanes.end(), lane);
            if (i == lanes.end()) return {};
            return { 0, ruler + ((float)std::distance(lanes.begin(),i)-ui.firstLane)*laneHeight,
                     (float)getWidth(), laneHeight };
        }
        void paint (juce::Graphics& g) override
        {
            g.fillAll (mobile::bg); hits.clear();
            const auto width = (float)getWidth();
            g.setColour (mobile::panel); g.fillRect (0.0f,0.0f,width,ruler);
            const auto lanes = ui.displayLanes();
            const double beat = 60.0 / ui.model.snapBpm;
            double step = beat;
            while (step / ui.viewSpan * (width-header) < 36.0) step *= 2.0;
            const auto first = std::floor (ui.viewStart/step)*step;
            for (double t=first; t<=ui.viewStart+ui.viewSpan; t+=step)
            {
                const auto x=xAt(t); if(x<header) continue;
                g.setColour(mobile::line.withAlpha(.45f));g.drawVerticalLine((int)x,ruler,(float)getHeight());
                mobile::label(g,juce::String(t, t<10?1:0),{x+4,0,55,ruler},11,mobile::muted);
            }
            if (ui.model.loopEnabled && ui.model.loopEndSeconds>ui.model.loopStartSeconds)
            {
                const auto x0=juce::jmax(header,xAt(ui.model.loopStartSeconds));
                const auto x1=juce::jmin(width,xAt(ui.model.loopEndSeconds));
                if(x1>x0){g.setColour(mobile::ink.withAlpha(.07f));g.fillRect(x0,ruler,x1-x0,(float)getHeight()-ruler);
                    g.setColour(mobile::ink);g.fillRect(x0,0.0f,x1-x0,4.0f);}
            }
            for (int row=ui.firstLane;row<(int)lanes.size();++row)
            {
                const int lane=lanes[(size_t)row]; auto r=rowFor(lane); if(r.getY()>=getHeight()) break;
                auto body=r.withTrimmedLeft(header).reduced(3,6);
                const bool laneSelected=ui.model.selectedLane==lane;g.setColour(laneSelected?mobile::ink:mobile::raised);g.fillRoundedRectangle(r.withWidth(header-4).reduced(0,3),mobile::radius);
                mobile::label(g,lane==Model::masterLane?juce::String("Master"):ui.laneName(lane),
                              {6,r.getY()+10,header-14,24},12,laneSelected?mobile::onInk:mobile::text,true);
                const auto state=lane==Model::masterLane?"Listen":ui.model.isLaneMuted(lane)?"Muted":ui.model.isLaneSoloed(lane)?"Solo":"Track "+juce::String(lane+1);
                mobile::label(g,state,{6,r.getY()+34,header-14,20},11,laneSelected?mobile::barMuted:mobile::muted);
                g.setColour(mobile::line);g.drawHorizontalLine((int)r.getBottom()-1,header,width);
                for (int ci=0;ci<(int)ui.model.clips[(size_t)lane].size();++ci)
                {
                    const auto& clip=ui.model.clips[(size_t)lane][(size_t)ci];
                    const float left=xAt(clip.timelineStartSeconds), right=xAt(clip.timelineEndSeconds());
                    if(right<header || left>width) continue;
                    auto cr=juce::Rectangle<float>(juce::jmax(header+2,left),body.getY(),juce::jmin(width-2,right)-juce::jmax(header+2,left),body.getHeight());
                    if(cr.getWidth()<1) continue;
                    hits.push_back({lane,ci,cr});
                    const bool selected=lane==ui.model.selectedLane && ci==ui.model.selectedClip;
                    const auto face=clipFace(clip);const auto words=mobile::ink;
                    g.setColour(clip.active?face:mobile::panel);g.fillRoundedRectangle(cr,mobile::radius);
                    if (auto* thumb=ui.model.thumbForClip(lane,clip))
                    {
                        const double a=clip.trimStartSeconds+juce::jmax(0.0,atX(cr.getX())-clip.timelineStartSeconds);
                        const double b=juce::jmin(clip.trimEndSeconds,a+atX(cr.getRight())-atX(cr.getX()));
                        if(b>a){g.setColour(words.withAlpha(clip.active?.8f:.35f));thumb->drawChannels(g,cr.reduced(3,4).withTrimmedTop(17).toNearestInt(),a,b,0.8f);}
                    }
                    mobile::label(g,clip.label.isNotEmpty()?clip.label:clip.file.getFileNameWithoutExtension(),cr.reduced(7,2).withHeight(18),11,words,true);
                    if(selected){g.setColour(mobile::ink);g.drawRoundedRectangle(cr.reduced(1),mobile::radius,2.5f);}
                    if(clip.fadeInSeconds>0 || clip.fadeOutSeconds>0)
                    {
                        juce::Path p;p.startNewSubPath(left,cr.getBottom());p.lineTo(xAt(clip.timelineStartSeconds+clip.fadeInSeconds),cr.getY());
                        p.lineTo(xAt(clip.timelineEndSeconds()-clip.fadeOutSeconds),cr.getY());p.lineTo(right,cr.getBottom());
                        juce::Graphics::ScopedSaveState save(g);g.reduceClipRegion(cr.toNearestInt());g.setColour(mobile::ink);g.strokePath(p,juce::PathStrokeType(1.4f));
                    }
                    if(selected && (ui.tool==Tool::trim || ui.tool==Tool::fade))
                    {g.setColour(mobile::ink);g.fillRoundedRectangle(cr.getX()+2,cr.getCentreY()-12,4,24,2);g.fillRoundedRectangle(cr.getRight()-6,cr.getCentreY()-12,4,24,2);}
                }
                for(int ci=0;ci<(int)ui.model.midiClips[(size_t)lane].size();++ci)
                {
                    const auto& c=ui.model.midiClips[(size_t)lane][(size_t)ci];
                    double beats=4;for(const auto& n:c.notes)beats=juce::jmax(beats,n.startBeats+n.lengthBeats);
                    const float left=xAt(c.timelineStartSeconds),right=xAt(c.timelineStartSeconds+beats*60/ui.model.snapBpm);
                    auto cr=juce::Rectangle<float>(juce::jmax(header+2,left),body.getY(),juce::jmin(width-2,right)-juce::jmax(header+2,left),body.getHeight());if(cr.getWidth()<1)continue;
                    hits.push_back({lane,ci,cr,true});g.setColour(c.active?mobile::well:mobile::panel);g.fillRoundedRectangle(cr,mobile::radius);
                    mobile::label(g,juce::String((int)c.notes.size())+(c.active?" notes":" notes, recorded sound plays"),cr.reduced(7,2).withHeight(18),11,mobile::ink,true);g.setColour(mobile::ink);
                    juce::Graphics::ScopedSaveState save(g);g.reduceClipRegion(cr.toNearestInt());
                    for(const auto& n:c.notes){const auto x=xAt(c.timelineStartSeconds+n.startBeats*60/ui.model.snapBpm);const auto w=juce::jmax(3.0f,xAt(c.timelineStartSeconds+(n.startBeats+n.lengthBeats)*60/ui.model.snapBpm)-x);g.fillRoundedRectangle(x,cr.getY()+24+(127-n.pitch)*.18f,w,3,1);}
                }
                if(ui.tool==Tool::automation && lane<Model::numLanes)
                {
                    const auto& points=ui.model.editAuto[(size_t)lane].curves[ui.automationKind];
                    juce::Graphics::ScopedSaveState save(g);g.reduceClipRegion(body.toNearestInt());
                    juce::Path path;bool started=false;
                    for(const auto& [t,v]:points){const float x=xAt(t),y=body.getBottom()-v*body.getHeight();
                        if(!started){path.startNewSubPath(x,y);started=true;}else path.lineTo(x,y);}
                    g.setColour(mobile::ink);g.strokePath(path,juce::PathStrokeType(2.0f));
                    for(const auto& [t,v]:points)g.fillEllipse(xAt(t)-4,body.getBottom()-v*body.getHeight()-4,8,8);
                }
            }
            const auto x=xAt(ui.model.cursorSeconds);
            if(x>=header && x<=width){g.setColour(mobile::danger);g.fillRect(x-1,0.0f,2.0f,(float)getHeight());g.fillEllipse(x-4,9,8,8);}
            mobile::label(g,"Seconds",{6,0,header-10,ruler},11,mobile::muted);
            if(!ui.owner.hasContent())
            {
                mobile::label(g,"Your arrangement starts here",{header+12,80,width-header-24,34},15,mobile::text,true,juce::Justification::centred);
                mobile::label(g,"Add a track or record a take",{header+12,116,width-header-24,30},12,mobile::muted,false,juce::Justification::centred);
            }
        }
        void beginPinch()
        {
            if(fingers.size()<2)return;
            if(changed){ui.model.fromState(ui.snapshotBeforeDrag);changed=false;}
            auto a=fingers.begin()->second;auto b=std::next(fingers.begin())->second;
            pinching=true;draggingClip=draggingLoop=panning=false;
            pinchDistance=juce::jmax(1.0,(double)a.getDistanceFrom(b));pinchSpan=ui.viewSpan;pinchTime=atX((a.x+b.x)*.5f);
        }
        void mouseDown (const juce::MouseEvent& e) override
        {
            fingers[e.source.getIndex()]=e.position;if(fingers.size()>1){beginPinch();return;}
            grabKeyboardFocus();down=e.position;changed=false;pinching=false;downLane=laneAt(down.y);downClip=-1;activePoint=-1;
            panStart=ui.viewStart;panLane=ui.firstLane;before=ui.model.captureFullState();ui.snapshotBeforeDrag=ui.model.toState();
            if(down.y<ruler && down.x>=header)
            {ui.owner.setCursorSeconds(atX(down.x));draggingLoop=true;return;}
            if(down.x<header && downLane>=0)
            {ui.model.selectedLane=downLane;ui.model.selectedClip=-1;if(downLane==Model::masterLane){ui.referenceOnly=!ui.referenceOnly;if(ui.processor.isArrangementPlaying())ui.startPlayback();}ui.refresh();return;}
            if(ui.tool==Tool::automation && downLane>=0 && downLane<Model::numLanes)
            {
                ui.model.selectedLane=downLane;
                auto& points=ui.model.editAuto[(size_t)downLane].curves[ui.automationKind];
                for(int i=0;i<(int)points.size();++i)if(std::abs(xAt(points[(size_t)i].first)-down.x)<18){activePoint=i;break;}
                if(activePoint<0){if(points.size()>=4096){ui.say("This curve has reached 4096 points");return;}points.emplace_back(ui.quantize(atX(down.x)),.5f);activePoint=(int)points.size()-1;}
                updateAutomation(e.position);return;
            }
            for(auto it=hits.rbegin();it!=hits.rend();++it)if(it->rect.contains(down))
            {if(it->midi){ui.owner.showMidiEditor(it->lane,it->index);return;}downLane=it->lane;downClip=it->index;ui.owner.selectClip(downLane,downClip);original=ui.model.clips[(size_t)downLane][(size_t)downClip];
                draggingClip=!original.locked;endHandle=down.x>it->rect.getCentreX();return;}
            panning=true;
        }
        void updateAutomation (juce::Point<float> p)
        {
            auto& points=ui.model.editAuto[(size_t)downLane].curves[ui.automationKind];
            if(!juce::isPositiveAndBelow(activePoint,(int)points.size()))return;
            const auto r=rowFor(downLane).withTrimmedLeft(header).reduced(3,6);
            points[(size_t)activePoint]={ui.quantize(atX(p.x)),juce::jlimit(0.0f,1.0f,(r.getBottom()-p.y)/r.getHeight())};
            changed=true;repaint();
        }
        void mouseDrag (const juce::MouseEvent& e) override
        {
            fingers[e.source.getIndex()]=e.position;
            if(pinching && fingers.size()>=2)
            {auto a=fingers.begin()->second;auto b=std::next(fingers.begin())->second;ui.viewSpan=juce::jlimit(.5,7200.0,pinchSpan*pinchDistance/juce::jmax(1.0,(double)a.getDistanceFrom(b)));
                ui.viewStart=juce::jmax(0.0,pinchTime-((a.x+b.x)*.5-header)/juce::jmax(1.0f,(float)getWidth()-header)*ui.viewSpan);repaint();return;}
            if(activePoint>=0){updateAutomation(e.position);return;}
            const double dt=(e.position.x-down.x)/juce::jmax(1.0f,(float)getWidth()-header)*ui.viewSpan;
            if(draggingLoop && e.getDistanceFromDragStart()>8)
            {ui.model.loopStartSeconds=ui.quantize(juce::jmin(atX(down.x),atX(e.position.x)));
                ui.model.loopEndSeconds=ui.quantize(juce::jmax(atX(down.x),atX(e.position.x)));
                ui.model.loopEnabled=ui.model.loopEndSeconds-ui.model.loopStartSeconds>.02;changed=true;repaint();return;}
            if(panning)
            {ui.viewStart=juce::jmax(0.0,panStart-dt);ui.firstLane=juce::jlimit(0,juce::jmax(0,(int)ui.displayLanes().size()-1),panLane-(int)((e.position.y-down.y)/laneHeight));repaint();return;}
            if(!draggingClip || downClip<0)return;
            auto& c=ui.model.clips[(size_t)downLane][(size_t)downClip];c=original;
            if(ui.tool==Tool::move)c.timelineStartSeconds=ui.quantize(juce::jmax(0.0,original.timelineStartSeconds+dt));
            else if(ui.tool==Tool::trim)
            {
                if(endHandle)c.trimEndSeconds=juce::jlimit(c.trimStartSeconds+.05,c.durationSeconds,c.trimStartSeconds+ui.quantize(original.lengthSeconds()+dt));
                else {const auto delta=ui.quantize(original.timelineStartSeconds+dt)-original.timelineStartSeconds;
                    const auto d=juce::jlimit(juce::jmax(-original.trimStartSeconds,-original.timelineStartSeconds),original.lengthSeconds()-.05,delta);
                    c.trimStartSeconds+=d;c.timelineStartSeconds+=d;}
            }
            else if(ui.tool==Tool::fade)
            {if(endHandle)c.fadeOutSeconds=juce::jlimit(0.0,c.lengthSeconds()-c.fadeInSeconds,original.fadeOutSeconds-dt);
             else c.fadeInSeconds=juce::jlimit(0.0,c.lengthSeconds()-c.fadeOutSeconds,original.fadeInSeconds+dt);}
            c.fadeInSeconds=juce::jmin(c.fadeInSeconds,c.lengthSeconds());c.fadeOutSeconds=juce::jmin(c.fadeOutSeconds,c.lengthSeconds()-c.fadeInSeconds);
            changed=true;ui.refresh(false);
        }
        void mouseUp (const juce::MouseEvent& e) override
        {
            fingers.erase(e.source.getIndex());if(pinching){if(fingers.empty())pinching=false;return;}
            if(changed)
            {
                if(draggingClip && ui.tool==Tool::move)
                {
                    const int destination=laneAt(e.position.y);
                    if(destination>=0 && destination<Model::numLanes && destination!=downLane && downLane<Model::numLanes)
                    {auto moved=ui.model.clips[(size_t)downLane][(size_t)downClip];ui.model.clips[(size_t)downLane].erase(ui.model.clips[(size_t)downLane].begin()+downClip);
                        ui.model.clips[(size_t)destination].push_back(moved);ui.model.selectedLane=destination;ui.model.selectedClip=(int)ui.model.clips[(size_t)destination].size()-1;}
                }
                if(activePoint>=0){auto& p=ui.model.editAuto[(size_t)downLane].curves[ui.automationKind];std::stable_sort(p.begin(),p.end(),[](auto a,auto b){return a.first<b.first;});}
                ui.model.commitEdit(std::move(before));ui.edited();
            }
            draggingClip=draggingLoop=panning=changed=false;activePoint=-1;
        }
        void mouseDoubleClick(const juce::MouseEvent& e) override
        {
            const int lane=laneAt(e.position.y);if(ui.tool!=Tool::automation||lane<0||lane>=Model::numLanes)return;
            auto& points=ui.model.editAuto[(size_t)lane].curves[ui.automationKind];
            auto it=std::find_if(points.begin(),points.end(),[&](auto p){return std::abs(xAt(p.first)-e.position.x)<18;});
            if(it==points.end())return;auto saved=ui.model.captureFullState();points.erase(it);ui.model.commitEdit(std::move(saved));ui.edited();
        }
        void mouseMagnify (const juce::MouseEvent& e,float scale) override {ui.zoomBy(1.0/juce::jmax(.1f,scale),atX(e.position.x));}
        void mouseWheelMove (const juce::MouseEvent& e,const juce::MouseWheelDetails& wheel) override
        {if(e.mods.isCommandDown()||e.mods.isCtrlDown())ui.zoomBy(std::pow(1.8,-wheel.deltaY),atX(e.position.x));
         else {ui.viewStart=juce::jmax(0.0,ui.viewStart-wheel.deltaX*ui.viewSpan);if(std::abs(wheel.deltaY)>.01f)ui.firstLane=juce::jlimit(0,juce::jmax(0,(int)ui.displayLanes().size()-1),ui.firstLane+(wheel.deltaY<0?1:-1));repaint();}}
        bool keyPressed (const juce::KeyPress& key) override
        {if(key==juce::KeyPress::spaceKey){ui.togglePlayback();return true;}if(key==juce::KeyPress::deleteKey||key==juce::KeyPress::backspaceKey)return ui.owner.perform(Action::remove);
         if(key.getModifiers().isCommandDown()||key.getModifiers().isCtrlDown()){auto c=juce::CharacterFunctions::toLowerCase(key.getTextCharacter());if(c=='z')return ui.owner.perform(key.getModifiers().isShiftDown()?Action::redo:Action::undo);if(c=='c')return ui.owner.perform(Action::copy);if(c=='v')return ui.owner.perform(Action::paste);}return false;}
    } canvas { *this };
    juce::ValueTree snapshotBeforeDrag;

    struct Drawer final : juce::Component
    {
        Impl& ui;juce::Viewport viewport;juce::Component content;juce::OwnedArray<mobile::TouchButton> rows;
        mobile::TouchButton close { {},mobile::Icon::close }, latest { "Open the latest take" };
        explicit Drawer(Impl& u):ui(u){addAndMakeVisible(viewport);viewport.setViewedComponent(&content,false);addAndMakeVisible(close);addAndMakeVisible(latest);close.setTitle("Close takes");close.onClick=[this]{setVisible(false);};latest.setTitle("Open the latest recorded capture");latest.onClick=[this]{if(ui.owner.openLastCapture())setVisible(false);};setVisible(false);}
        ~Drawer() override { viewport.setViewedComponent(nullptr,false); }
        void rebuild()
        {rows.clear();for(int i=0;i<(int)ui.takes.size();++i){auto* b=rows.add(new mobile::TouchButton(ui.takes[(size_t)i].name));content.addAndMakeVisible(b);b->onClick=[this,i,b]{juce::PopupMenu menu;menu.addItem(1,"Use selected region",ui.selected()!=nullptr);menu.addItem(2,"Restore full arrangement");menu.addSeparator();menu.addItem(3,"Remove saved take (keep audio)");menu.showMenuAsync(juce::PopupMenu::Options().withStandardItemHeight(44).withTargetComponent(b),[safe=juce::Component::SafePointer<MobileArrangementView>(&ui.owner),i](int action){if(!safe)return;bool ok=false;if(action==1)ok=safe->compFromTake(i);if(action==2)ok=safe->restoreTake(i);if(action==3){safe->removeSavedTake(i);return;}if(ok)safe->impl->drawer.setVisible(false);});};}latest.setEnabled(ui.processor.getLastArrangementFile().existsAsFile());resized();}
        void resized() override {close.setBounds(getWidth()-54,8,44,44);latest.setBounds(12,getHeight()-56,getWidth()-24,44);viewport.setBounds(12,90,getWidth()-24,juce::jmax(1,getHeight()-156));content.setSize(viewport.getWidth()-10,juce::jmax(44,(int)rows.size()*52));for(int i=0;i<rows.size();++i)rows[i]->setBounds(0,i*52,content.getWidth(),44);}
        void paint(juce::Graphics& g) override {g.fillAll(mobile::bg);g.setColour(mobile::line);g.drawHorizontalLine(0,0,(float)getWidth());mobile::label(g,"Takes and saved edits",{16,12,(float)getWidth()-80,30},20,mobile::text,true);mobile::label(g,"Use a region or restore the whole arrangement",{16,52,(float)getWidth()-32,25},12,mobile::muted);if(rows.isEmpty())mobile::label(g,"Record a mix and its take appears here",{16,108,(float)getWidth()-32,40},14,mobile::muted);}
    } drawer { *this };

    Impl(MobileArrangementView& o,MainPluginProcessor& p,MobileLibraryStore& l):owner(o),processor(p),library(l)
    {
        formats.registerBasicFormats();model.initialise(formats,thumbnails);model.setVisibleLanes(2);model.setShowDemoBlocks(false);
        model.snapBpm=120;model.snapBeatGrid=.25;owner.setLookAndFeel(&look);
        for(auto* b:{&play,&add,&exportButton,&move,&trim,&fade,&automate,&more,&undo,&redo,&snap,&zoomOut,&zoomIn,&takeButton})owner.addAndMakeVisible(*b);
        owner.addAndMakeVisible(canvas);owner.addAndMakeVisible(info);owner.addAndMakeVisible(position);owner.addAndMakeVisible(level);owner.addChildComponent(drawer);owner.addChildComponent(midiEditor);
        midiEditor.onPlay=[this]{togglePlayback();};
        midiEditor.onExpressionChange=[this](const auto& points){if(!juce::isPositiveAndBelow(midiLane,Model::numLanes)||!juce::isPositiveAndBelow(midiClip,(int)model.midiClips[(size_t)midiLane].size()))return;auto before=model.captureFullState();if(model.activateMidiClip(midiLane,midiClip))say("Edited MIDI now plays; the original printed take is kept inactive");model.midiClips[(size_t)midiLane][(size_t)midiClip].expression=points;model.commitEdit(std::move(before));edited();};
        midiEditor.onChange=[this](const auto& notes){if(!juce::isPositiveAndBelow(midiLane,Model::numLanes)||!juce::isPositiveAndBelow(midiClip,(int)model.midiClips[(size_t)midiLane].size()))return;auto before=model.captureFullState();if(model.activateMidiClip(midiLane,midiClip))say("Edited MIDI now plays; the original printed take is kept inactive");auto& clip=model.midiClips[(size_t)midiLane][(size_t)midiClip];clip.notes.clear();for(const auto& n:notes)clip.notes.push_back({n.pitch,n.start,n.length,n.velocity,n.channel,n.releaseVelocity});model.commitEdit(std::move(before));edited();};
        play.setTitle("Play arrangement");play.filled=true;add.setTitle("Add audio from your library");exportButton.setTitle("Export mix or aligned tracks");undo.setTitle("Undo edit");redo.setTitle("Redo edit");more.setTitle("Edit clip or track");zoomOut.setTitle("Zoom out timeline");zoomIn.setTitle("Zoom in timeline");takeButton.setTitle("Open take drawer");
        play.onClick=[this]{togglePlayback();};add.onClick=[this]{if(owner.onAddAudio)owner.onAddAudio();};exportButton.onClick=[this]{exportMenu();};
        move.onClick=[this]{tool=Tool::move;refresh();};trim.onClick=[this]{tool=Tool::trim;refresh();};fade.onClick=[this]{tool=Tool::fade;refresh();};automate.onClick=[this]{automationMenu();};more.onClick=[this]{editMenu();};
        undo.onClick=[this]{owner.perform(Action::undo);};redo.onClick=[this]{owner.perform(Action::redo);};snap.onClick=[this]{snapMenu();};
        zoomIn.onClick=[this]{zoomBy(.65,model.cursorSeconds);};zoomOut.onClick=[this]{zoomBy(1.5,model.cursorSeconds);};takeButton.onClick=[this]{owner.showTakes();};
        level.setSliderStyle(juce::Slider::LinearHorizontal);level.setTextBoxStyle(juce::Slider::TextBoxRight,false,68,24);level.setRange(-60,12,.1);level.setTextValueSuffix(" dB");level.setTitle("Selected clip level");level.setViewportIgnoreDragFlag(true);
        level.onDragStart=[this]{sliderBefore=model.captureFullState();sliderDragging=true;};
        level.onValueChange=[this]{if(adjusting)return;if(auto* c=selected()){if(sliderDragging)c->gainDb=(float)level.getValue();else{model.setClipGainDb(model.selectedLane,model.selectedClip,(float)level.getValue());edited();}canvas.repaint();}};
        level.onDragEnd=[this]{sliderDragging=false;model.commitEdit(std::move(sliderBefore));edited();};
        info.setFont(mobile::font(12));position.setFont(mobile::font(13,true));position.setJustificationType(juce::Justification::centred);
        model.onLaneMixChanged=[this]{syncLaneGains();};refresh();startTimerHz(20);
    }
    Model::LaneSnapshot sliderBefore;
    ~Impl() override {stopTimer();jobs.removeAllJobs(true,10000);owner.setLookAndFeel(nullptr);}
    Clip* selected() {if(!juce::isPositiveAndBelow(model.selectedLane,Model::numEditableLanes))return nullptr;auto& clips=model.clips[(size_t)model.selectedLane];return juce::isPositiveAndBelow(model.selectedClip,(int)clips.size())?&clips[(size_t)model.selectedClip]:nullptr;}
    std::vector<int> displayLanes() const {std::vector<int> result;for(int i=0;i<model.visibleLanes;++i)result.push_back(i);if(!model.clips[Model::masterLane].empty())result.push_back(Model::masterLane);return result;}
    double length() const {double end=0;for(const auto& lane:model.clips)for(const auto& c:lane)end=juce::jmax(end,c.timelineEndSeconds());
        for(const auto& lane:model.midiClips)for(const auto& c:lane)if(c.active)for(const auto& n:c.notes)end=juce::jmax(end,c.timelineStartSeconds+(n.startBeats+n.lengthBeats)*60.0/model.snapBpm);return end;}
    struct MidiSequence {juce::String error;std::vector<MidiClipPlayer::SourceNote> notes;std::vector<MidiClipPlayer::SourceExpression> expression;std::vector<MidiClipPlayer::LaneInstrument> instruments;std::vector<MidiClipPlayer::LaneAutomation> automation;};
    MidiSequence midiSequence(int onlyLane=-1,bool includeMuted=false,bool auditionReference=true) const
    {
        MidiSequence result;
        if(auditionReference && referenceOnly && onlyLane<0 && !includeMuted)return result;
        for(int lane=0;lane<Model::numLanes;++lane)
        {
            if((onlyLane>=0&&lane!=onlyLane)||(!includeMuted&&!model.laneAudible(lane)))continue;
            MidiClipPlayer::LaneAutomation automation;automation.lane=lane;const auto& dsp=model.capturedDsp[(size_t)lane];
            automation.lowAutomation=dsp.lowDb;automation.midAutomation=dsp.midDb;automation.highAutomation=dsp.highDb;automation.filterAutomation=dsp.filter;automation.reverbAutomation=dsp.reverbMix;automation.echoAutomation=dsp.echoMix;
            const auto& curves=model.editAuto[(size_t)lane].curves;
            auto convert=[](const auto& source,auto map){std::vector<std::pair<double,float>> points;for(const auto& p:source)points.emplace_back(p.first,map(p.second));return points;};
            auto eq=[](float x){return stemdeck::gainscale::normToBipolarDb(x,-24,24);};
            if(!curves[Model::volumeAuto].empty())automation.gainAutomation=convert(curves[Model::volumeAuto],stemdeck::gainscale::controlNormToLinear);
            if(!curves[Model::lowAuto].empty())automation.lowAutomation=convert(curves[Model::lowAuto],eq);if(!curves[Model::midAuto].empty())automation.midAutomation=convert(curves[Model::midAuto],eq);if(!curves[Model::highAuto].empty())automation.highAutomation=convert(curves[Model::highAuto],eq);
            if(!curves[Model::filterAuto].empty())automation.filterAutomation=convert(curves[Model::filterAuto],[](float x){return juce::jmap(x,-1.0f,1.0f);});
            if(!curves[Model::reverbAuto].empty())automation.reverbAutomation=curves[Model::reverbAuto];if(!curves[Model::echoAuto].empty())automation.echoAutomation=curves[Model::echoAuto];
            if(!model.midiClips[(size_t)lane].empty())result.automation.push_back(std::move(automation));
            bool instrumentAdded=false,toneSet=false;juce::File laneSample;int laneRoot=60;bool laneOneShot=false;
            for(const auto& c:model.midiClips[(size_t)lane])if(c.active)
            {
                if(!c.notes.empty()){if(toneSet&&(c.samplerFile!=laneSample||c.rootNote!=laneRoot||c.oneShot!=laneOneShot)){result.error="Move MIDI clips with different sampler sounds onto separate tracks";return result;}toneSet=true;laneSample=c.samplerFile;laneRoot=c.rootNote;laneOneShot=c.oneShot;}
                if(c.samplerFile!=juce::File{}&&!c.samplerFile.existsAsFile()){result.error="A sampler sound is missing. Reconnect its audio in your library";return result;}
                const double offset=c.timelineStartSeconds*model.snapBpm/60.0;
                for(const auto& n:c.notes)result.notes.push_back({lane,n.pitch,offset+n.startBeats,n.lengthBeats,n.velocity,n.channel,n.releaseVelocity});
                for(const auto& e:c.expression)result.expression.push_back({lane,offset+e.timeBeats,e.status,e.data1,e.data2});
                if(!instrumentAdded&&!c.notes.empty()&&c.samplerFile.existsAsFile()){result.instruments.push_back({lane,c.samplerFile,c.rootNote,c.oneShot});instrumentAdded=true;}
            }
        }
        return result;
    }
    static stemdeck::offline::MixdownClip offlineClip(const Spec& s,float gain=1.0f)
    {
        stemdeck::offline::MixdownClip c;c.file=s.file;c.timelineStart=s.timelineStartSeconds;c.sourceStart=s.sourceStartSeconds;c.length=s.lengthSeconds;c.fadeIn=s.fadeInSeconds;c.fadeOut=s.fadeOutSeconds;c.gain=s.gain*gain;
        c.gainAutomation=s.gainAutomation;c.lowAutomation=s.lowAutomation;c.midAutomation=s.midAutomation;c.highAutomation=s.highAutomation;c.filterAutomation=s.filterAutomation;c.reverbAutomation=s.reverbAutomation;c.echoAutomation=s.echoAutomation;return c;
    }
    double quantize(double t) const {return juce::jmax(0.0,model.snapEnabled?std::round(t/(60/model.snapBpm*model.snapBeatGrid))*(60/model.snapBpm*model.snapBeatGrid):t);}
    void say(juce::String s){status=std::move(s);if(owner.onStatus)owner.onStatus(status);refresh(false);}
    void zoomBy(double factor,double anchor){const double relative=(anchor-viewStart)/viewSpan;viewSpan=juce::jlimit(.5,7200.0,viewSpan*factor);viewStart=juce::jmax(0.0,anchor-relative*viewSpan);canvas.repaint();}
    void syncLaneGains(){for(int i=0;i<Model::numEditableLanes;++i){const auto gain=model.laneAudible(i)?model.laneGainLinear(i):0.0f;processor.setArrangementLaneGain(i,gain);if(i<MidiClipPlayer::numLanes)processor.setMidiLaneGain(i,gain);}}
    void refresh(bool inspector=true)
    {
        play.icon=processor.isArrangementPlaying()?mobile::Icon::pause:mobile::Icon::play;play.repaint();
        move.setToggleState(tool==Tool::move,juce::dontSendNotification);trim.setToggleState(tool==Tool::trim,juce::dontSendNotification);fade.setToggleState(tool==Tool::fade,juce::dontSendNotification);automate.setToggleState(tool==Tool::automation,juce::dontSendNotification);
        undo.setEnabled(model.canUndo());redo.setEnabled(model.canRedo());snap.setToggleState(model.snapEnabled,juce::dontSendNotification);exportButton.setEnabled(!exporting&&length()>0);
        position.setText(mobile::time(model.cursorSeconds)+" / "+mobile::time(length()),juce::dontSendNotification);
        if(inspector){adjusting=true;if(auto* c=selected()){level.setValue(c->gainDb,juce::dontSendNotification);level.setEnabled(!c->locked);info.setText("Clip level  /  "+c->file.getFileNameWithoutExtension()+"  /  "+juce::String(c->lengthSeconds(),2)+" s",juce::dontSendNotification);}else{level.setEnabled(false);info.setText(status,juce::dontSendNotification);}adjusting=false;}
        canvas.repaint();owner.repaint();
    }
    void edited(){processor.setArrangementLoop(model.loopStartSeconds,model.loopEndSeconds,model.loopEnabled);if(processor.isArrangementPlaying())startPlayback();refresh();}
    void timerCallback() override {if(!owner.isShowing())return;if(processor.isArrangementPlaying()){model.cursorSeconds=processor.getArrangementPositionSeconds();if(model.cursorSeconds>viewStart+viewSpan*.95)viewStart=model.cursorSeconds-viewSpan*.2;}refresh(false);}
    std::vector<Spec> specifications(bool reference,bool includeMuted=false) const
    {
        std::vector<Spec> specs;
        const auto appendLane=[&](int lane)
        {
            if(!includeMuted&&lane!=Model::masterLane&&!model.laneAudible(lane))return;
            for(const auto& c:model.clips[(size_t)lane])
            {
                // A pitched stem row (schema 5) plays its re-render while it exists, as on the desktop.
                const auto played=model.playedFile(lane,c);
                if(!c.active||!played.existsAsFile()||c.lengthSeconds()<=.001)continue;
                Spec s;s.file=played;s.timelineStartSeconds=c.timelineStartSeconds;s.sourceStartSeconds=c.trimStartSeconds;s.lengthSeconds=c.lengthSeconds();s.fadeInSeconds=c.fadeInSeconds;s.fadeOutSeconds=c.fadeOutSeconds;s.gain=juce::Decibels::decibelsToGain(c.gainDb);s.lane=lane;
                if(lane<Model::numLanes)
                {
                    const auto& dsp=model.capturedDsp[(size_t)lane];s.lowAutomation=dsp.lowDb;s.midAutomation=dsp.midDb;s.highAutomation=dsp.highDb;s.filterAutomation=dsp.filter;s.reverbAutomation=dsp.reverbMix;s.echoAutomation=dsp.echoMix;
                    const auto& a=model.editAuto[(size_t)lane].curves;
                    auto convert=[](const auto& source,auto map){std::vector<std::pair<double,float>> result;for(const auto& v:source)result.emplace_back(v.first,map(v.second));return result;};
                    auto eq=[](float x){return stemdeck::gainscale::normToBipolarDb(x,-24,24);};
                    if(!a[Model::volumeAuto].empty())s.gainAutomation=convert(a[Model::volumeAuto],stemdeck::gainscale::controlNormToLinear);
                    if(!a[Model::lowAuto].empty())s.lowAutomation=convert(a[Model::lowAuto],eq);if(!a[Model::midAuto].empty())s.midAutomation=convert(a[Model::midAuto],eq);if(!a[Model::highAuto].empty())s.highAutomation=convert(a[Model::highAuto],eq);
                    if(!a[Model::filterAuto].empty())s.filterAutomation=convert(a[Model::filterAuto],[](float x){return juce::jmap(x,-1.0f,1.0f);});
                    if(!a[Model::reverbAuto].empty())s.reverbAutomation=a[Model::reverbAuto];if(!a[Model::echoAuto].empty())s.echoAutomation=a[Model::echoAuto];
                }
                specs.push_back(std::move(s));
            }
        };
        if(!reference)for(int i=0;i<Model::numLanes;++i)appendLane(i);
        bool hasSource=false;for(int lane=0;lane<Model::numLanes;++lane)for(const auto& c:model.clips[(size_t)lane])hasSource=hasSource||(c.active&&c.file.existsAsFile()&&c.lengthSeconds()>.001);
        if(reference||(!hasSource&&specs.empty()&&midiSequence().notes.empty()))appendLane(Model::masterLane);
        return specs;
    }
    bool usesReference(const std::vector<Spec>& specs) const {return !specs.empty()&&std::all_of(specs.begin(),specs.end(),[](const auto& s){return s.lane==Model::masterLane;});}
    void startPlayback()
    {
        auto specs=specifications(referenceOnly);auto midi=midiSequence();if(midi.error.isNotEmpty()){say(midi.error);return;}if(specs.empty()&&midi.notes.empty()){processor.stopArrangement();say(length()>0?"No source tracks are audible":"Add audio before playing");return;}
        processor.stopLibraryPreview();
        for(int deck=0;deck<MainPluginProcessor::numDecks;++deck)
            if(auto* parameter=processor.parameters().getParameter("deck"+juce::String::charToString((juce_wchar)('A'+deck))+"Play"))parameter->setValueNotifyingHost(0);
        MainPluginProcessor::ArrangementMasterAutomationSpec master;
        if(!usesReference(specs)){const auto& m=model.capturedMaster;master.gainDb=m.gainDb;master.fxX=m.fxX;master.fxY=m.fxY;master.smartAmount=m.smartAmount;master.smartMode=m.smartMode;master.smartOn=m.smartOn;master.limiterCeilingDb=m.limiterCeilingDb;}
        else{master.gainDb={{0,0}};master.fxX={{0,.5f}};master.fxY={{0,0}};master.smartAmount={{0,0}};master.smartOn={{0,0}};master.limiterCeilingDb={{0,0}};}
        processor.setMidiSequence(std::move(midi.notes),std::move(midi.expression),model.snapBpm,std::move(midi.instruments),std::move(midi.automation));
        syncLaneGains();if(usesReference(specs))processor.setArrangementLaneGain(Model::masterLane,1.0f);processor.buildAndStartArrangement(std::move(specs),length(),model.cursorSeconds,std::move(master));processor.setArrangementLoop(model.loopStartSeconds,model.loopEndSeconds,model.loopEnabled);refresh();
    }
    void togglePlayback(){if(processor.isArrangementPlaying())processor.stopArrangement();else startPlayback();refresh();}
    void editMenu()
    {
        juce::PopupMenu menu;const bool clip=selected()!=nullptr;
        menu.addItem(1,"Split at playhead",clip);menu.addItem(2,"Duplicate clip",clip);menu.addItem(3,"Copy clip",clip);menu.addItem(4,"Paste at playhead",clipboard.has_value());menu.addItem(5,"Delete clip",clip);
        menu.addSeparator();menu.addItem(6,"Loop selected clip",clip);menu.addItem(7,"Loop on / off",model.loopEndSeconds>model.loopStartSeconds,model.loopEnabled);
        menu.addItem(8,"Mute track",model.selectedLane>=0,model.isLaneMuted(model.selectedLane));menu.addItem(9,"Solo track",model.selectedLane>=0,model.isLaneSoloed(model.selectedLane));
        menu.addItem(10,"Add empty track",model.visibleLanes<Model::numLanes);menu.addItem(11,"Fit arrangement");menu.addItem(12,"Set loop start here");menu.addItem(13,"Set loop end here");menu.addItem(14,"Clear selected fader curve",model.selectedLane>=0&&model.selectedLane<Model::numLanes);
        menu.addItem(15,"Listen to master reference",!model.clips[Model::masterLane].empty(),referenceOnly);
        menu.addSeparator();menu.addItem(16,"Open MIDI note editor");
        juce::PopupMenu pads,scenes;for(int i=0;i<8;++i){pads.addItem(100+i,"Pad "+juce::String(i+1));scenes.addItem(200+i,"Scene "+juce::String(i+1));}
        menu.addSubMenu("Send phrase to pad",pads,!preparingPerformance&&length()>0);
        menu.addSubMenu("Make scene from section",scenes,!preparingPerformance&&length()>0);
        menu.showMenuAsync(juce::PopupMenu::Options().withStandardItemHeight(44).withTargetComponent(&more),[safe=juce::Component::SafePointer<MobileArrangementView>(&owner)](int id)
        {if(!safe)return;auto& u=*safe->impl;const Action actions[]={Action::split,Action::duplicate,Action::copy,Action::paste,Action::remove,Action::loopSelection,Action::toggleLoop,Action::muteLane,Action::soloLane};
         if(id>=1&&id<=9)safe->perform(actions[id-1]);else if(id==10){u.model.addTrack(Model::TrackType::Audio);u.refresh();}
         else if(id==11){u.viewStart=0;u.viewSpan=juce::jmax(4.0,u.length()*1.08);u.refresh();}
         else if(id==12||id==13){auto before=u.model.captureFullState();if(id==12)u.model.loopStartSeconds=u.quantize(u.model.cursorSeconds);else u.model.loopEndSeconds=u.quantize(u.model.cursorSeconds);u.model.loopEnabled=u.model.loopEndSeconds>u.model.loopStartSeconds;u.model.commitEdit(std::move(before));u.edited();}
         else if(id==14){auto before=u.model.captureFullState();u.model.editAuto[(size_t)u.model.selectedLane].curves[u.automationKind].clear();u.model.commitEdit(std::move(before));u.edited();}
         else if(id==16)safe->showMidiEditor();else if(id>=100&&id<108)safe->sendSelectionToPad(id-100);else if(id>=200&&id<208)safe->createSceneFromSelection(id-200);
         else if(id==15){u.referenceOnly=!u.referenceOnly;if(u.processor.isArrangementPlaying())u.startPlayback();u.say(u.referenceOnly?"Listening to the recorded master":"Listening to editable tracks");}});
    }
    void automationMenu()
    {
        juce::PopupMenu menu;const char* labels[]={"Volume","Low EQ","Mid EQ","High EQ","Filter","Reverb","Echo"};
        for(int i=0;i<7;++i)menu.addItem(i+1,labels[i],true,automationKind==i);
        menu.showMenuAsync(juce::PopupMenu::Options().withStandardItemHeight(44).withTargetComponent(&automate),[safe=juce::Component::SafePointer<MobileArrangementView>(&owner)](int id){if(safe&&id>=1&&id<=7)safe->setAutomation((Automation)(id-1));});
    }
    void prepareMaterial(int kind,int slot);
    void snapMenu()
    {
        juce::PopupMenu m;m.addItem(1,"Snap off",true,!model.snapEnabled);m.addItem(2,"1 bar");m.addItem(3,"1 beat");m.addItem(4,"1/2 beat");m.addItem(5,"1/4 beat");
        m.showMenuAsync(juce::PopupMenu::Options().withStandardItemHeight(44).withTargetComponent(&snap),[safe=juce::Component::SafePointer<MobileArrangementView>(&owner)](int id){if(!safe||id==0)return;auto& u=*safe->impl;const double grid[]={4,1,.5,.25};u.model.setSnap(id!=1,id==1?u.model.snapBeatGrid:grid[id-2],u.model.snapBpm);u.refresh();});
    }
    void exportMenu(){juce::PopupMenu m;m.addItem(1,"Export edited mix (.wav)");m.addItem(2,"Export aligned tracks (32-bit float)");m.addItem(3,"Export Ableton Live project");m.showMenuAsync(juce::PopupMenu::Options().withStandardItemHeight(44).withTargetComponent(&exportButton),[safe=juce::Component::SafePointer<MobileArrangementView>(&owner)](int id){if(safe&&id>0)safe->exportAudio(id!=1,id==3);});}
    bool takeKnown(const juce::ValueTree& state) const
    {auto comparable=state.createCopy();comparable.removeProperty("cursorSeconds",nullptr);for(const auto& take:takes){auto candidate=take.state.createCopy();candidate.removeProperty("cursorSeconds",nullptr);if(candidate.isEquivalentTo(comparable))return true;}return false;}
    void rememberTake(juce::String name)
    {auto state=model.toState();if(takeKnown(state)||takes.size()>=32)return;takes.push_back({std::move(name),std::move(state)});}
};

void MobileArrangementView::Impl::prepareMaterial(int kind,int slot)
{
    if(preparingPerformance||exporting){say("Finish the current render before preparing another phrase");return;}
    if(slot<0||slot>=8)return;
    auto* chosen=selected();
    const Model::MidiClipData* chosenMidi=nullptr;
    if(!chosen&&model.selectedLane==midiLane&&juce::isPositiveAndBelow(midiLane,Model::numLanes)
       &&juce::isPositiveAndBelow(midiClip,(int)model.midiClips[(size_t)midiLane].size()))chosenMidi=&model.midiClips[(size_t)midiLane][(size_t)midiClip];
    double midiBeats=4;if(chosenMidi){for(const auto& n:chosenMidi->notes)midiBeats=juce::jmax(midiBeats,n.startBeats+n.lengthBeats);for(const auto& e:chosenMidi->expression)midiBeats=juce::jmax(midiBeats,e.timeBeats);}
    const int phraseLane=chosen?model.selectedLane:chosenMidi?midiLane:-1;
    const bool loop=model.loopEnabled&&model.loopEndSeconds>model.loopStartSeconds;
    const double start=loop?model.loopStartSeconds:chosen?chosen->timelineStartSeconds:chosenMidi?chosenMidi->timelineStartSeconds:0.0;
    const double end=loop?model.loopEndSeconds:chosen?chosen->timelineEndSeconds():chosenMidi?chosenMidi->timelineStartSeconds+midiBeats*60/model.snapBpm:length();
    const double duration=end-start;
    if(!std::isfinite(duration)||duration<=.001||duration>60.0){say("Select a phrase or loop up to 60 seconds");return;}
    auto specs=specifications(false);auto sequence=midiSequence(-1,false,false);if(sequence.error.isNotEmpty()){say(sequence.error);return;}
    std::map<int,std::vector<stemdeck::offline::MixdownClip>> groups;
    for(const auto& s:specs)
    {
        const auto wet=[](const auto& points){return !points.empty()&&points.back().second>.0005f;};
        const double tail=wet(s.reverbAutomation)||wet(s.echoAutomation)?6.0:0.0;
        if(s.lane==Model::masterLane||s.timelineStartSeconds>=end||s.timelineStartSeconds+s.lengthSeconds+tail<=start)continue;
        if(kind==0&&phraseLane>=0&&s.lane!=phraseLane)continue;
        groups[kind==0?0:s.lane].push_back(offlineClip(s,model.laneGainLinear(s.lane)));
    }
    for(const auto& n:sequence.notes)
        if((kind!=0||phraseLane<0||n.lane==phraseLane)&&n.startBeats*60.0/model.snapBpm<end)
            groups.try_emplace(kind==0?0:n.lane);
    if(groups.empty()){say("Nothing is heard in this section");return;}
    if(kind==1&&groups.size()>MainPluginProcessor::numDecks){say("Choose a section with up to eight audible tracks");return;}
    const double rate=processor.getRecordingSampleRate()>0?processor.getRecordingSampleRate():48000;
    const long double memory=std::ceil(duration*rate)*2*4*groups.size();
    if(kind==1&&memory>128*1024*1024){say("This scene exceeds 128 MB. Choose a shorter section");return;}
    auto folder=library.recordingsDirectory();if(folder.createDirectory().failed()||folder.getBytesFreeOnVolume()<memory+32*1024*1024){say("Free space is needed to prepare this section");return;}
    struct Pending {int left=0;bool failed=false;std::vector<MainPluginProcessor::SceneClip> clips;std::vector<juce::File> files;};
    auto pending=std::make_shared<Pending>();pending->left=(int)groups.size();
    const auto name=(kind==0?"Phrase ":"Scene ")+juce::Time::getCurrentTime().formatted("%Y-%m-%d %H-%M-%S");
    const auto bpm=model.snapBpm;const auto generation=++performanceGeneration;int channel=0;
    preparingPerformance=true;say(kind==0?"Preparing playable phrase...":"Preparing scene tracks...");
    for(auto& [lane,audio]:groups)
    {
        auto midi=midiSequence(kind==0?phraseLane:lane,false,false);
        auto file=folder.getNonexistentChildFile(name+" - "+juce::String(channel+1),".wav",false);
        MainPluginProcessor::SceneClip scene;scene.channelSlot=channel++;scene.file=file;scene.lengthSeconds=duration;scene.loop=true;
        scene.clipId=juce::Uuid().toString();pending->clips.push_back(scene);pending->files.push_back(file);
        stemdeck::offline::MixdownMasterSettings master;master.limiterCeilingDb=0;
        std::array<float,MidiClipPlayer::numLanes> gains;gains.fill(1);for(int i=0;i<Model::numLanes;++i)gains[(size_t)i]=model.laneGainLinear(i);
        jobs.addJob(new stemdeck::offline::ArrangementMixdownJob(file,rate,std::move(audio),std::move(midi.notes),bpm,gains,master,
            [safe=juce::Component::SafePointer<MobileArrangementView>(&owner),pending,kind,slot,bpm,name,generation](bool ok,juce::File,float)
            {
                if(!safe)return;auto& u=*safe->impl;pending->failed|=!ok;
                if(--pending->left!=0)return;if(generation!=u.performanceGeneration){for(const auto& f:pending->files)f.deleteFile();return;}u.preparingPerformance=false;
                if(pending->failed){for(const auto& f:pending->files)f.deleteFile();u.say("Phrase render failed; your original edits are safe");return;}
                for(const auto& f:pending->files)u.library.addFile(f,kind==0?"sample":"loop");
                if(kind==0)u.processor.loadPadFileAsync(slot,pending->files.front());
                else if(!u.processor.storeMusicalScene(slot,name,pending->clips,bpm)){u.say("Rendered tracks saved to your library; scene could not be stored");return;}
                u.say(kind==0?"Edited phrase saved to your library and loading into pad":"Scene rendered; preparing it for quantized launch");
                if(safe->onPerformanceMaterialReady)safe->onPerformanceMaterialReady(kind,slot);
            },0.0,true,std::move(midi.expression),start,duration,std::move(midi.instruments),std::move(midi.automation)),true);
    }
}
void MobileArrangementView::sendSelectionToPad(int pad){impl->prepareMaterial(0,pad);}
void MobileArrangementView::createSceneFromSelection(int scene){impl->prepareMaterial(1,scene);}
bool MobileArrangementView::isPreparingPerformanceMaterial()const{return impl->preparingPerformance;}

MobileArrangementView::MobileArrangementView(MainPluginProcessor& p,MobileLibraryStore& l):impl(std::make_unique<Impl>(*this,p,l)){}
MobileArrangementView::~MobileArrangementView()=default;
void MobileArrangementView::paint(juce::Graphics& g){g.fillAll(mobile::bg);mobile::label(g,impl->status,impl->footer.toFloat(),12,mobile::muted);}
void MobileArrangementView::resized()
{
    auto r=getLocalBounds().reduced(12,4);auto top=r.removeFromTop(44);impl->play.setVisible(!impl->externalTransport);if(!impl->externalTransport){impl->play.setBounds(top.removeFromLeft(44));top.removeFromLeft(8);}impl->exportButton.setBounds(top.removeFromRight(44));top.removeFromRight(6);impl->add.setBounds(top.removeFromRight(44));impl->position.setBounds(top);
    r.removeFromTop(8);auto tools=r.removeFromTop(44);const int cell=(tools.getWidth()-4*4)/5;for(auto* b:{&impl->move,&impl->trim,&impl->fade,&impl->automate,&impl->more}){b->setBounds(tools.removeFromLeft(cell));tools.removeFromLeft(4);}
    impl->footer=r.removeFromBottom(18);auto bottom=r.removeFromBottom(44);int left=6;for(auto* b:{&impl->undo,&impl->redo,&impl->snap,&impl->zoomOut,&impl->zoomIn,&impl->takeButton}){b->setBounds(bottom.removeFromLeft((bottom.getWidth()-(left-1)*3)/left));bottom.removeFromLeft(3);--left;}
    r.removeFromBottom(6);impl->level.setBounds(r.removeFromBottom(44));impl->info.setBounds(r.removeFromBottom(23));r.removeFromTop(8);r.removeFromBottom(5);impl->canvas.setBounds(r);impl->drawer.setBounds(getLocalBounds().withTrimmedTop(juce::jmax(0,getHeight()/5)));impl->midiEditor.setBounds(getLocalBounds());
}
void MobileArrangementView::togglePlayback(){impl->togglePlayback();}
bool MobileArrangementView::isPlaying() const{return impl->processor.isArrangementPlaying();}
void MobileArrangementView::setExternalTransport(bool enabled){impl->externalTransport=enabled;impl->midiEditor.setExternalTransport(enabled);resized();}
bool MobileArrangementView::hasContent() const {return impl->length()>0;}
void MobileArrangementView::openFile(const juce::File& file,bool voiceTake)
{
    if(!file.existsAsFile()){impl->say("This audio file is unavailable");return;}
    auto& u=*impl;int lane=voiceTake?juce::jmin(1,u.model.visibleLanes-1):juce::jmax(0,u.model.selectedLane);if(lane>=Impl::Model::numLanes)lane=0;
    if(!u.model.clips[(size_t)lane].empty()&&u.model.selectedLane<0)lane=u.model.addTrack(voiceTake?Impl::Model::TrackType::LiveInput:Impl::Model::TrackType::Audio);
    if(lane<0){u.say("All 16 tracks are in use");return;}
    if(!u.model.importAudioFiles(lane,{file.getFullPathName()},u.model.cursorSeconds)){u.say("This audio format could not be opened");return;}
    u.model.selectedLane=lane;u.model.selectedClip=(int)u.model.clips[(size_t)lane].size()-1;
    if(voiceTake)u.model.setTrackName(lane,"Voice");else if(u.model.clips[(size_t)lane].size()==1)u.model.setTrackName(lane,file.getFileNameWithoutExtension());
    u.viewSpan=juce::jmax(4.0,juce::jmin(60.0,u.length()*1.1));u.say("Audio added. Drag to arrange; originals stay intact.");u.edited();
}
bool MobileArrangementView::openCapturedSession(const juce::File& file)
{
    auto& u=*impl;if(!file.existsAsFile()||file.getSize()>8*1024*1024){u.say("Capture document is unavailable or too large");return false;}
    const auto before=u.model.toState();const bool preserve=u.length()>0&&!u.takeKnown(before);
    if(u.takes.size()+(preserve?2:1)>32){u.say("Save project and remove a saved take to make room.");return false;}
    auto undoBefore=u.model.captureFullState();auto history=std::move(u.model.undoStack);auto redo=std::move(u.model.redoStack);u.processor.stopArrangement();u.midiEditor.setVisible(false);u.midiLane=u.midiClip=-1;
    if(!u.model.setArrangementFromCapture(file,"Editable performance capture")){u.model.fromState(before);u.model.undoStack=std::move(history);u.model.redoStack=std::move(redo);u.say("Could not open this capture");return false;}
    if(preserve)u.takes.push_back({"Edit before take "+juce::String((int)u.takes.size()+1),before});
    u.model.undoStack=std::move(history);u.model.commitEdit(std::move(undoBefore));
    u.rememberTake("Take "+juce::String((int)u.takes.size()+1)+"  /  "+mobile::time(u.length()));u.model.cursorSeconds=0;u.viewStart=0;u.firstLane=0;u.viewSpan=juce::jmax(4.0,u.length()*1.08);u.referenceOnly=false;
    for(int lane=0;lane<Impl::Model::numLanes;++lane)if(!u.model.clips[(size_t)lane].empty()){selectClip(lane,0);break;}
    u.say("Your voice, every channel and your fader moves are editable");return true;
}
bool MobileArrangementView::openLastCapture(){return openCapturedSession(impl->processor.getLastArrangementFile());}
bool MobileArrangementView::selectClip(int lane,int clip)
{
    auto& m=impl->model;if(!juce::isPositiveAndBelow(lane,Impl::Model::numEditableLanes)||!juce::isPositiveAndBelow(clip,(int)m.clips[(size_t)lane].size()))return false;
    m.selectedLane=lane;m.selectedClip=clip;impl->refresh();return true;
}
void MobileArrangementView::setCursorSeconds(double seconds){if(!std::isfinite(seconds))return;impl->model.cursorSeconds=juce::jmax(0.0,seconds);impl->processor.setArrangementPositionSeconds(impl->model.cursorSeconds);impl->refresh(false);}
bool MobileArrangementView::setSelectedRegion(int lane,double start,double source,double length,double in,double out,float gain)
{
    auto& u=*impl;auto* c=u.selected();if(!c||c->locked||!juce::isPositiveAndBelow(lane,Impl::Model::numLanes))return false;
    if(!std::isfinite(start)||!std::isfinite(source)||!std::isfinite(length)||!std::isfinite(in)||!std::isfinite(out)||!std::isfinite(gain)||start<0||source<0||length<.05||source+length>c->durationSeconds+.00001||in<0||out<0||in+out>length)return false;
    auto before=u.model.captureFullState();auto copy=*c;copy.timelineStartSeconds=start;copy.trimStartSeconds=source;copy.trimEndSeconds=source+length;copy.fadeInSeconds=in;copy.fadeOutSeconds=out;copy.gainDb=juce::jlimit(-60.0f,12.0f,gain);
    if(lane==u.model.selectedLane)*c=copy;else{auto& old=u.model.clips[(size_t)u.model.selectedLane];old.erase(old.begin()+u.model.selectedClip);u.model.clips[(size_t)lane].push_back(copy);u.model.selectedLane=lane;u.model.selectedClip=(int)u.model.clips[(size_t)lane].size()-1;u.model.ensureVisibleLanes(lane+1);}
    u.model.commitEdit(std::move(before));u.edited();return true;
}
void MobileArrangementView::setAutomation(Automation kind)
{auto& u=*impl;u.automationKind=juce::jlimit(0,6,(int)kind);u.tool=Impl::Tool::automation;const char* labels[]={"Fader","Low","Mid","High","Filter","Reverb","Echo"};u.automate.setCaption(labels[u.automationKind]);u.say("Drag automation; double-tap a point to remove it");u.refresh();}
bool MobileArrangementView::setFaderPoint(int lane,double seconds,float normalized){return setAutomationPoint(lane,Automation::volume,seconds,normalized);}
bool MobileArrangementView::setAutomationPoint(int lane,Automation kind,double seconds,float normalized)
{
    auto& u=*impl;if(!juce::isPositiveAndBelow(lane,Impl::Model::numLanes)||!std::isfinite(seconds)||!std::isfinite(normalized)||seconds<0)return false;
    auto& points=u.model.editAuto[(size_t)lane].curves[juce::jlimit(0,6,(int)kind)];if(points.size()>=4096){u.say("This fader curve has reached 4096 points");return false;}
    auto before=u.model.captureFullState();auto it=std::find_if(points.begin(),points.end(),[seconds](auto p){return std::abs(p.first-seconds)<.00001;});if(it==points.end())points.emplace_back(seconds,juce::jlimit(0.0f,1.0f,normalized));else it->second=juce::jlimit(0.0f,1.0f,normalized);
    std::stable_sort(points.begin(),points.end(),[](auto a,auto b){return a.first<b.first;});u.model.commitEdit(std::move(before));u.edited();return true;
}
bool MobileArrangementView::addMidiNote(int lane,int pitch,double start,double length,int velocity,int channel)
{
    auto& u=*impl;if(!juce::isPositiveAndBelow(lane,Impl::Model::numLanes)||pitch<0||pitch>127||!std::isfinite(start)||!std::isfinite(length)||start<0||length<=0||length>1024||channel<1||channel>16||velocity<1||velocity>127)return false;
    auto& clips=u.model.midiClips[(size_t)lane];if(!clips.empty()&&clips.front().notes.size()>=8192)return false;
    auto before=u.model.captureFullState();if(clips.empty()){Impl::Model::MidiClipData c;c.active=true;c.timelineStartSeconds=0;clips.push_back(c);}
    u.model.activateMidiClip(lane,0);clips.front().notes.push_back({pitch,start,length,velocity,channel,0});u.model.mode=Impl::Model::Mode::Finished;u.referenceOnly=false;u.model.ensureVisibleLanes(lane+1);u.model.selectedLane=lane;u.model.selectedClip=-1;u.model.commitEdit(std::move(before));u.edited();return true;
}
bool MobileArrangementView::setMidiNote(int lane,int clip,int note,int pitch,double start,double length,int velocity,int channel)
{
    auto& u=*impl;if(!juce::isPositiveAndBelow(lane,Impl::Model::numLanes)||!juce::isPositiveAndBelow(clip,(int)u.model.midiClips[(size_t)lane].size())||pitch<0||pitch>127||!std::isfinite(start)||!std::isfinite(length)||start<0||length<=0||length>1024||channel<1||channel>16||velocity<1||velocity>127)return false;
    auto& notes=u.model.midiClips[(size_t)lane][(size_t)clip].notes;if(!juce::isPositiveAndBelow(note,(int)notes.size()))return false;auto before=u.model.captureFullState();u.model.activateMidiClip(lane,clip);auto& n=notes[(size_t)note];n.pitch=pitch;n.startBeats=start;n.lengthBeats=length;n.velocity=velocity;n.channel=channel;u.model.commitEdit(std::move(before));u.edited();return true;
}
bool MobileArrangementView::removeMidiNote(int lane,int clip,int note)
{
    auto& u=*impl;if(!juce::isPositiveAndBelow(lane,Impl::Model::numLanes)||!juce::isPositiveAndBelow(clip,(int)u.model.midiClips[(size_t)lane].size()))return false;
    auto& notes=u.model.midiClips[(size_t)lane][(size_t)clip].notes;if(!juce::isPositiveAndBelow(note,(int)notes.size()))return false;auto before=u.model.captureFullState();u.model.activateMidiClip(lane,clip);notes.erase(notes.begin()+note);u.model.commitEdit(std::move(before));u.edited();return true;
}
void MobileArrangementView::showMidiEditor(int lane,int clip)
{
    auto& u=*impl;if(lane<0)lane=juce::jlimit(0,Impl::Model::numLanes-1,u.model.selectedLane);if(lane>=Impl::Model::numLanes)return;
    auto& clips=u.model.midiClips[(size_t)lane];
    if(clips.empty()){auto before=u.model.captureFullState();Impl::Model::MidiClipData c;c.active=true;c.timelineStartSeconds=u.model.cursorSeconds;clips.push_back(c);u.model.mode=Impl::Model::Mode::Finished;u.referenceOnly=false;u.model.ensureVisibleLanes(lane+1);u.model.commitEdit(std::move(before));}
    clip=juce::jlimit(0,(int)clips.size()-1,clip<0?0:clip);u.midiLane=lane;u.midiClip=clip;u.model.selectedLane=lane;u.model.selectedClip=-1;
    std::vector<MobileMidiGrid::Note> notes;for(const auto& n:clips[(size_t)clip].notes)notes.push_back({n.pitch,n.startBeats,n.lengthBeats,n.velocity,n.channel,n.releaseVelocity});
    u.midiEditor.expression=clips[(size_t)clip].expression;u.midiEditor.setNotes(std::move(notes));u.midiEditor.setVisible(true);u.midiEditor.toFront(true);
}
bool MobileArrangementView::perform(Action action)
{
    auto& u=*impl;auto& m=u.model;const bool clip=u.selected()!=nullptr;
    if(action==Action::undo||action==Action::redo){u.midiEditor.setVisible(false);u.midiLane=u.midiClip=-1;}
    if(action==Action::undo){if(!m.canUndo())return false;m.undo();}
    else if(action==Action::redo){if(!m.canRedo())return false;m.redo();}
    else if(action==Action::copy){if(!clip)return false;u.clipboard=*u.selected();u.say("Clip copied");return true;}
    else if(action==Action::paste)
    {if(!u.clipboard)return false;const int lane=juce::jlimit(0,Impl::Model::numLanes-1,m.selectedLane);auto before=m.captureFullState();auto c=*u.clipboard;c.timelineStartSeconds=u.quantize(m.cursorSeconds);m.clips[(size_t)lane].push_back(c);m.selectedLane=lane;m.selectedClip=(int)m.clips[(size_t)lane].size()-1;m.ensureVisibleLanes(lane+1);m.commitEdit(std::move(before));}
    else if(action==Action::muteLane||action==Action::soloLane){if(m.selectedLane<0)return false;if(action==Action::muteLane)m.toggleLaneMute(m.selectedLane);else m.toggleLaneSolo(m.selectedLane);}
    else if(action==Action::toggleLoop){if(m.loopEndSeconds<=m.loopStartSeconds)return false;m.setLoopEnabled(!m.loopEnabled);}
    else
    {if(!clip||u.selected()->locked)return false;switch(action){case Action::split:m.splitClipAt(m.selectedLane,m.selectedClip,m.cursorSeconds);break;case Action::duplicate:m.duplicateSelectedClip();break;case Action::remove:m.deleteSelectedClip();break;
      case Action::loopSelection:{auto before=m.captureFullState();m.loopStartSeconds=u.selected()->timelineStartSeconds;m.loopEndSeconds=u.selected()->timelineEndSeconds();m.loopEnabled=true;m.commitEdit(std::move(before));break;}default:return false;}}
    u.edited();return true;
}
void MobileArrangementView::showTakes(){impl->drawer.rebuild();impl->drawer.setVisible(true);impl->drawer.toFront(true);}
bool MobileArrangementView::restoreTake(int index)
{
    auto& u=*impl;if(!juce::isPositiveAndBelow(index,(int)u.takes.size()))return false;
    const auto state=u.takes[(size_t)index].state.createCopy();
    const bool preserve=u.length()>0&&!u.takeKnown(u.model.toState());
    if(preserve&&u.takes.size()>=32){u.say("Save project and remove a saved take to make room.");return false;}
    if(preserve)u.rememberTake("Edit before restore "+juce::String((int)u.takes.size()+1));
    auto before=u.model.captureFullState();auto history=std::move(u.model.undoStack);u.processor.stopArrangement();
    u.model.fromState(state);u.model.undoStack=std::move(history);u.model.commitEdit(std::move(before));
    u.viewStart=0;u.firstLane=0;u.referenceOnly=false;u.viewSpan=juce::jmax(4.0,u.length()*1.08);u.say("Full arrangement restored. Undo returns to your previous edit.");u.edited();return true;
}
bool MobileArrangementView::removeSavedTake(int index)
{
    auto& u=*impl;if(!juce::isPositiveAndBelow(index,(int)u.takes.size()))return false;
    u.takes.erase(u.takes.begin()+index);
    // The saved drawer entry is only a snapshot. Source files and the current
    // arrangement remain untouched; clips keep their absolute media reference.
    u.drawer.rebuild();u.say("Saved take removed. Audio and current edits are kept.");return true;
}
bool MobileArrangementView::compFromTake(int index)
{
    auto& u=*impl;auto* clip=u.selected();if(!clip||clip->locked||!juce::isPositiveAndBelow(index,(int)u.takes.size())){u.say("Select a clip or loop region first");return false;}
    const int lane=u.model.selectedLane;const double begin=u.model.loopEnabled?juce::jmax(clip->timelineStartSeconds,u.model.loopStartSeconds):clip->timelineStartSeconds;
    const double end=u.model.loopEnabled?juce::jmin(clip->timelineEndSeconds(),u.model.loopEndSeconds):clip->timelineEndSeconds();
    const auto source=stemdeck::comping::findCoveringSource(u.takes[(size_t)index].state,lane,begin,end);
    if(!source.isValid()){u.say("That take does not cover the selected track and region");return false;}
    auto before=u.model.captureFullState();auto original=*clip;auto& clips=u.model.clips[(size_t)lane];const int ci=u.model.selectedClip;
    Impl::Clip replacement=original;replacement.file=source.file;replacement.durationSeconds=source.sourceDuration;replacement.trimStartSeconds=source.trimStart;replacement.trimEndSeconds=source.trimEnd;replacement.timelineStartSeconds=begin;replacement.sourceTake=index;replacement.label="Take "+juce::String(index+1)+" comp";replacement.fadeInSeconds=replacement.fadeOutSeconds=juce::jmin(.01,(end-begin)*.25);
    clips.erase(clips.begin()+ci);int insert=ci;
    if(begin>original.timelineStartSeconds+.001){auto left=original;left.trimEndSeconds=left.trimStartSeconds+begin-original.timelineStartSeconds;left.fadeOutSeconds=0;clips.insert(clips.begin()+insert++,left);}
    clips.insert(clips.begin()+insert,replacement);u.model.selectedClip=insert++;
    if(end<original.timelineEndSeconds()-.001){auto right=original;right.trimStartSeconds+=end-original.timelineStartSeconds;right.timelineStartSeconds=end;right.fadeInSeconds=0;clips.insert(clips.begin()+insert,right);}
    u.model.ensureClipThumb(source.file);u.model.commitEdit(std::move(before));u.say("Take region replaced; current mix retained");u.edited();return true;
}

juce::var MobileArrangementView::captureState() const
{
    const auto serialize=[](const juce::ValueTree& state)
    {
        juce::Array<juce::var> clips;
        for(int li=0;li<state.getNumChildren();++li)
        {
            const auto lane=state.getChild(li);if(!lane.hasType("LANE"))continue;int ci=0;
            for(int i=0;i<lane.getNumChildren();++i)
            {const auto c=lane.getChild(i);if(!c.hasType("CLIP"))continue;
             clips.add(object({{"file",c.getProperty("file")},{"lane",lane.getProperty("index")},{"index",ci++},
                 {"start",c.getProperty("tlStart")},{"source",c.getProperty("trimStart")},
                 {"length",(double)c.getProperty("trimEnd")-(double)c.getProperty("trimStart")},
                 {"gain",juce::Decibels::decibelsToGain((float)c.getProperty("gainDb",0.0f))},
                 {"fadeIn",c.getProperty("fadeIn")},{"fadeOut",c.getProperty("fadeOut")}}));}
        }
        return object({{"arrangementXml",state.toXmlString()},{"clips",clips}});
    };
    auto result=serialize(impl->model.toState());auto* root=result.getDynamicObject();
    root->setProperty("schema","StemDeck.MobileArrangement.v2");root->setProperty("viewStart",impl->viewStart);root->setProperty("viewSpan",impl->viewSpan);root->setProperty("firstLane",impl->firstLane);
    root->setProperty("selectedLane",impl->model.selectedLane);root->setProperty("selectedClip",impl->model.selectedClip);root->setProperty("referenceOnly",impl->referenceOnly);
    juce::Array<juce::var> takes;for(const auto& take:impl->takes){auto v=serialize(take.state);v.getDynamicObject()->setProperty("name",take.name);takes.add(v);}root->setProperty("takes",takes);return result;
}
juce::Result MobileArrangementView::restoreState(const juce::var& state)
{
    if(!state.isObject())return juce::Result::fail("The arrangement document is invalid");
    if(juce::JSON::toString(state,true).getNumBytesAsUTF8()>8*1024*1024)return juce::Result::fail("The arrangement exceeds the 8 MB document limit");
    auto parse=[](const juce::var& value)->juce::ValueTree
    {auto xml=juce::parseXML(value.getProperty("arrangementXml",{}).toString());return xml?juce::ValueTree::fromXml(*xml):juce::ValueTree{};};
    auto tree=parse(state);
    if(!tree.hasType("ARRANGEMENT"))
    {
        // v1 mobile projects stored only flat audio regions. Promote them once to
        // the same canonical state used by captures and the desktop arrangement.
        const auto* clips=state.getProperty("clips",{}).getArray();if(clips==nullptr)return juce::Result::fail("No saved arrangement was found");
        tree=juce::ValueTree("ARRANGEMENT");tree.setProperty("mode",2,nullptr);tree.setProperty("visibleLanes",2,nullptr);
        for(const auto& value:*clips)
        {
            const int lane=juce::jlimit(0,Impl::Model::numLanes-1,(int)value.getProperty("lane",0));
            auto lt=tree.getChildWithProperty("index",lane);if(!lt.isValid()){lt=juce::ValueTree("LANE");lt.setProperty("index",lane,nullptr);lt.setProperty("name","Track "+juce::String(lane+1),nullptr);tree.appendChild(lt,nullptr);}
            const double source=value.getProperty("source",0.0),length=value.getProperty("length",0.0);if(length<=0)continue;
            juce::ValueTree c("CLIP");c.setProperty("file",value.getProperty("file",{}),nullptr);c.setProperty("tlStart",value.getProperty("start",0.0),nullptr);c.setProperty("trimStart",source,nullptr);c.setProperty("trimEnd",source+length,nullptr);c.setProperty("dur",source+length,nullptr);
            if(auto reader=std::unique_ptr<juce::AudioFormatReader>(impl->formats.createReaderFor(juce::File(c.getProperty("file").toString()))))if(reader->sampleRate>0)c.setProperty("dur",reader->lengthInSamples/reader->sampleRate,nullptr);
            c.setProperty("gainDb",juce::Decibels::gainToDecibels((float)value.getProperty("gain",1.0f),-60.0f),nullptr);c.setProperty("fadeIn",value.getProperty("fadeIn",0.0),nullptr);c.setProperty("fadeOut",value.getProperty("fadeOut",0.0),nullptr);lt.appendChild(c,nullptr);tree.setProperty("visibleLanes",juce::jmax((int)tree.getProperty("visibleLanes"),lane+1),nullptr);
        }
    }
    auto validate=[](const juce::ValueTree& t)
    {if(!t.hasType("ARRANGEMENT"))return false;int nodes=0;std::function<bool(juce::ValueTree)> walk=[&](juce::ValueTree n){if(++nodes>30000)return false;for(int i=0;i<n.getNumChildren();++i)if(!walk(n.getChild(i)))return false;return true;};return walk(t);};
    if(!validate(tree))return juce::Result::fail("The arrangement has too many edit points");
    std::vector<Impl::Take> takes;
    if(const auto* list=state.getProperty("takes",{}).getArray())
    {if(list->size()>32)return juce::Result::fail("This project has more than 32 takes");for(const auto& take:*list){auto t=parse(take);if(!validate(t))return juce::Result::fail("A saved take is invalid");takes.push_back({take.getProperty("name","Take").toString(),std::move(t)});}}
    auto& u=*impl;u.midiEditor.setVisible(false);u.midiLane=u.midiClip=-1;++u.performanceGeneration;u.preparingPerformance=false;u.processor.stopArrangement();u.model.fromState(tree);u.model.undoStack.clear();u.model.redoStack.clear();u.takes=std::move(takes);
    const auto number=[](const juce::var& v,double fallback){const double n=v;return std::isfinite(n)?n:fallback;};
    u.viewStart=juce::jmax(0.0,number(state.getProperty("viewStart",0.0),0));u.viewSpan=juce::jlimit(.5,7200.0,number(state.getProperty("viewSpan",12.0),12));u.firstLane=juce::jlimit(0,Impl::Model::numLanes-1,(int)state.getProperty("firstLane",0));
    u.model.selectedLane=-1;u.model.selectedClip=-1;selectClip((int)state.getProperty("selectedLane",0),(int)state.getProperty("selectedClip",0));u.referenceOnly=(bool)state.getProperty("referenceOnly",false);
    u.say("Arrangement restored");u.refresh();return juce::Result::ok();
}
bool MobileArrangementView::isExporting() const {return impl->exporting;}
juce::String MobileArrangementView::getExportReport() const {return impl->exportReport;}
void MobileArrangementView::exportAudio(bool aligned, bool ableton)
{
    aligned=aligned||ableton;
    auto& u=*impl;if(u.exporting){u.say("An export is already running");return;}
    // A listening reference selection must never collapse a multitrack export.
    auto specs=u.specifications(aligned?false:u.referenceOnly,aligned);auto allMidi=u.midiSequence(-1,aligned);if(allMidi.error.isNotEmpty()){u.say(allMidi.error);return;}if(specs.empty()&&allMidi.notes.empty()){u.say("No available audio to export");return;}
    if(specs.size()>128){u.say("Export supports up to 128 audio regions; export a section first");return;}
    using namespace stemdeck::offline;
    std::map<int,std::vector<MixdownClip>> groups;
    for(const auto& s:specs)
    {
        MixdownClip c;c.file=s.file;c.timelineStart=s.timelineStartSeconds;c.sourceStart=s.sourceStartSeconds;c.length=s.lengthSeconds;c.fadeIn=s.fadeInSeconds;c.fadeOut=s.fadeOutSeconds;c.gain=s.gain*u.model.laneGainLinear(s.lane);
        c.gainAutomation=s.gainAutomation;c.lowAutomation=s.lowAutomation;c.midAutomation=s.midAutomation;c.highAutomation=s.highAutomation;c.filterAutomation=s.filterAutomation;c.reverbAutomation=s.reverbAutomation;c.echoAutomation=s.echoAutomation;
        groups[aligned?s.lane:0].push_back(std::move(c));
    }
    for(const auto& n:allMidi.notes)groups.try_emplace(aligned?n.lane:0);
    if(aligned&&!u.usesReference(specs))
    {
        // Keep the printed master as a separately named reference, never a second
        // source in the edited mix. It is useful for comparing an exported session.
        for(const auto& s:u.specifications(true,true))
        {MixdownClip c;c.file=s.file;c.timelineStart=s.timelineStartSeconds;c.sourceStart=s.sourceStartSeconds;c.length=s.lengthSeconds;c.fadeIn=s.fadeInSeconds;c.fadeOut=s.fadeOutSeconds;c.gain=s.gain;groups[Impl::Model::masterLane].push_back(std::move(c));}
    }
    const auto stamp=juce::Time::getCurrentTime().formatted("%Y-%m-%d %H-%M-%S");
    const auto folder=u.library.recordingsDirectory();folder.createDirectory();
    const auto target=aligned?folder.getNonexistentChildFile("Songboard Tracks "+stamp,{},false):folder.getNonexistentChildFile("Songboard Mix "+stamp,".wav",false);
    MixdownMasterSettings master;
    const bool reference=u.usesReference(specs);
    if(!aligned&&!reference)
    {
        const auto value=[&u](const char* name,float fallback){auto* p=u.processor.parameters().getRawParameterValue(name);return p?p->load():fallback;};
        master.gainDb=value("master",0);master.fxX=value("masterFxX",.5f);master.fxY=value("masterFxY",0);master.smartOn=value("smartMasterOn",0)>.5f;master.smartMode=(int)value("smartMasterMode",0);master.smartAmount=value("smartMasterAmount",0);master.limiterCeilingDb=value("limiterCeiling",-1);
        const auto& m=u.model.capturedMaster;master.gainAutomation=m.gainDb;master.fxXAutomation=m.fxX;master.fxYAutomation=m.fxY;master.smartAmountAutomation=m.smartAmount;master.smartModeAutomation=m.smartMode;master.smartOnAutomation=m.smartOn;master.limiterAutomation=m.limiterCeilingDb;
    }
    else{master.gainDb=0;master.fxX=.5f;master.fxY=0;master.smartOn=false;master.smartAmount=0;master.limiterCeilingDb=0;}
    // Master page > Export loudness, as on the desktop: an edited mix is aimed at the
    // chosen LUFS through the lookahead limiter. Aiming needs the limiter, so a mix
    // made from the printed master gets it too (it only acts above the ceiling).
    // Aligned tracks keep their original levels.
    if(!aligned)
    {
        master.targetLufs=u.processor.getExportLoudnessTarget();
        if(master.targetLufs<0.0&&master.limiterCeilingDb>=0.0f)
        {auto* p=u.processor.parameters().getRawParameterValue("limiterCeiling");master.limiterCeilingDb=p?p->load():-1.0f;}
    }
    auto loudness=std::make_shared<ArrangementMixdownJob::LoudnessReport>();
    double commonLength=u.length();
    if(!allMidi.notes.empty())
    {
        double midiEnd=0;for(const auto& n:allMidi.notes)midiEnd=juce::jmax(midiEnd,(n.startBeats+n.lengthBeats)*60/u.model.snapBpm);
        for(const auto& e:allMidi.expression)midiEnd=juce::jmax(midiEnd,e.timeBeats*60/u.model.snapBpm);
        const auto wet=[](const auto& points){return std::any_of(points.begin(),points.end(),[](const auto& p){return p.second>.0005f;});};
        bool tail=false;for(const auto& lane:allMidi.automation)tail|=wet(lane.reverbAutomation)||wet(lane.echoAutomation);
        commonLength=juce::jmax(commonLength,midiEnd+.5+(tail?6.0:0.0));
    }
    if(aligned)for(const auto& entry:groups)for(const auto& c:entry.second)
        if((!c.reverbAutomation.empty()&&c.reverbAutomation.back().second>.0005f)||(!c.echoAutomation.empty()&&c.echoAutomation.back().second>.0005f))commonLength=juce::jmax(commonLength,c.timelineStart+c.length+6.0);
    const double rate=u.processor.getRecordingSampleRate()>0?u.processor.getRecordingSampleRate():48000.0;
    double renderLength=commonLength;
    if(!aligned)
    {
        for(const auto& entry:groups)for(const auto& c:entry.second)
            if((!c.reverbAutomation.empty()&&c.reverbAutomation.back().second>.0005f)||(!c.echoAutomation.empty()&&c.echoAutomation.back().second>.0005f))renderLength=juce::jmax(renderLength,c.timelineStart+c.length+6.0);
        if(master.fxY>.0005f||std::any_of(master.fxYAutomation.begin(),master.fxYAutomation.end(),[](const auto& p){return p.second>.0005f;}))renderLength+=6.0;
    }
    // Stereo PCM bytes plus conservative WAV/header, path and Set metadata bounds.
    // ZIP32 uses 32-bit offsets, so reject an oversized session before rendering it.
    const long double pcm=std::ceil(renderLength*rate)*2*(aligned?4:3)*groups.size();
    const juce::int64 metadata=(juce::int64)groups.size()*(ableton?65536:4096)+65536;
    if(!std::isfinite(renderLength)||renderLength<=0||pcm>std::numeric_limits<juce::int64>::max()-metadata
       ||(aligned&&pcm+metadata>0xffffffffLL)){u.say("This session exceeds the ZIP32 archive limit. Export a shorter section or an edited mix.");return;}
    const auto bytes=(juce::int64)pcm+metadata;
    const auto needed=aligned?bytes*2:bytes;
    if(folder.getBytesFreeOnVolume()<needed){u.say("Free "+juce::File::descriptionOfSizeInBytes(needed)+" for the rendered audio and export archive");return;}
    if(aligned&&target.createDirectory().failed()){u.say("Could not create the export folder");return;}
    struct Pending{int left=0;bool failed=false;std::vector<mobile::AbletonLane> lanes;};auto pending=std::make_shared<Pending>();pending->left=(int)groups.size();
    std::array<float,MidiClipPlayer::numLanes> gains;gains.fill(1.0f);for(int i=0;i<Impl::Model::numLanes;++i)gains[(size_t)i]=u.model.laneGainLinear(i);
    u.exporting=true;u.say(aligned?"Rendering aligned tracks...":"Rendering the edited mix...");u.refresh();
    for(auto& entry:groups)
    {
        const auto name=entry.first==Impl::Model::masterLane?juce::String("Master Reference"):"Track "+juce::String(entry.first+1)+" "+u.model.getTrackState(entry.first).name;
        const auto out=aligned?target.getChildFile(juce::File::createLegalFileName(name)+".wav"):target;
        pending->lanes.push_back({name,out,u.laneColour(entry.first),entry.first==Impl::Model::masterLane||!u.model.laneAudible(entry.first)});
        auto midi=entry.first==Impl::Model::masterLane?Impl::MidiSequence{}:u.midiSequence(aligned?entry.first:-1,aligned);
        auto* job=new ArrangementMixdownJob(out,rate,std::move(entry.second),std::move(midi.notes),u.model.snapBpm,gains,master,
            [safe=juce::Component::SafePointer<MobileArrangementView>(this),pending,target,aligned,ableton,loudness](bool ok,juce::File file,float)
            {if(!safe)return;auto& ui=*safe->impl;if(!ok){pending->failed=true;file.deleteFile();}else if(!aligned)ui.library.addFile(file,"set");
             if(--pending->left==0)
             {
                 if(aligned&&!pending->failed)
                 {
                     ui.say(ableton?"Packaging the Ableton Live project...":"Packaging aligned tracks...");
                     const auto lanes=pending->lanes;const auto bpm=ui.model.snapBpm;
                     ui.jobs.addJob(std::function<void()>([safe,lanes,bpm,target,ableton]
                     {
                         juce::File archive;auto result=juce::Result::ok();
                         if(ableton)result=mobile::createAbletonArchive(lanes,bpm,"Songboard Session",target,archive);
                         else
                         {
                             archive=target.getChildFile("Songboard Aligned Tracks.zip");std::vector<mobile::ZipSource> sources;
                             for(const auto& lane:lanes)sources.push_back({lane.audio,lane.audio.getFileName()});
                             result=mobile::writeStreamingZip(sources,archive);
                         }
                         juce::MessageManager::callAsync([safe,result,archive,ableton]
                         {if(!safe)return;safe->impl->exporting=false;safe->impl->say(result.wasOk()?(ableton?"Ableton project exported with aligned audio":"Aligned tracks exported as a ZIP"):result.getErrorMessage());safe->impl->refresh();if(result.wasOk()&&safe->onExport)safe->onExport(archive);});
                     }));
                 }
                 else
                 {
                     // The written file's loudness and true peak, measured by the job.
                     juce::String done=aligned?"Aligned tracks exported with original levels":"Mix saved to your library";
                     if(!aligned&&loudness->integratedLufs>-70.0)
                         done<<juce::String::fromUTF8("  \xe2\x80\xa2  ")<<juce::String(loudness->integratedLufs,1)<<" LUFS, "<<juce::String(loudness->truePeakDb,1)<<" dBTP";
                     ui.exporting=false;ui.exportReport=pending->failed||aligned?juce::String():done;ui.say(pending->failed?"Export failed. Original recordings are safe.":done);ui.refresh();if(!pending->failed&&safe->onExport)safe->onExport(target);
                 }
             }},
            aligned?commonLength:0.0,aligned,std::move(midi.expression),0.0,0.0,std::move(midi.instruments),std::move(midi.automation));
        // Runs on the message thread before the completion callback above.
        if(!aligned)job->onLoudness=[loudness](const ArrangementMixdownJob::LoudnessReport& r){*loudness=r;};
        u.jobs.addJob(job,true);
    }
}
