#pragma once
#include "MobileDesignTokens.h"
#include "MidiPerformance.h"

// A touch-sized, paged piano roll. Expression belongs to the clip and is left
// intact while notes are edited. All callbacks commit to the canonical model.
class MobileMidiGrid final : public juce::Component
{
public:
    struct Note {int pitch=60;double start=0,length=1;int velocity=100,channel=1,releaseVelocity=0;};
    std::vector<Note> notes;
    std::vector<stemdeck::midi::Expression> expression;
    std::function<void(const std::vector<stemdeck::midi::Expression>&)> onExpressionChange;
    std::function<void(const std::vector<Note>&)> onChange;
    std::function<void()> onClose;
    std::function<void()> onPlay;
    MobileMidiGrid()
    {
        using namespace stemdeck::mobile;
        for(auto* b:{&close,&previous,&next,&lower,&higher,&shorter,&longer,&remove,&channel,&play,&expressionMode})addAndMakeVisible(*b);
        addAndMakeVisible(velocity);velocity.setSliderStyle(juce::Slider::LinearHorizontal);velocity.setTextBoxStyle(juce::Slider::TextBoxRight,false,52,32);velocity.setRange(1,127,1);velocity.setTitle("Note velocity");velocity.setColour(juce::Slider::textBoxTextColourId,text);velocity.setColour(juce::Slider::textBoxOutlineColourId,juce::Colours::transparentBlack);velocity.setViewportIgnoreDragFlag(true);
        close.onClick=[this]{setVisible(false);if(onClose)onClose();};play.onClick=[this]{if(onPlay)onPlay();};
        previous.onClick=[this]{firstBeat=juce::jmax(0.0,firstBeat-4);repaint();};next.onClick=[this]{firstBeat+=4;repaint();};
        lower.onClick=[this]{lowPitch=juce::jmax(0,lowPitch-pitchRows());repaint();};higher.onClick=[this]{lowPitch=juce::jmin(128-pitchRows(),lowPitch+pitchRows());repaint();};
        shorter.onClick=[this]{if(valid()){notes[(size_t)selected].length=juce::jmax(.25,notes[(size_t)selected].length-.25);changed();}};
        longer.onClick=[this]{if(valid()){notes[(size_t)selected].length=juce::jmin(1024.0,notes[(size_t)selected].length+.25);changed();}};
        remove.onClick=[this]{if(valid()){notes.erase(notes.begin()+selected);selected=-1;changed();}};
        channel.onClick=[this]{if(!valid())return;juce::PopupMenu m;for(int i=1;i<=16;++i)m.addItem(i,"Channel "+juce::String(i),true,notes[(size_t)selected].channel==i);m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&channel).withStandardItemHeight(44),[safe=juce::Component::SafePointer<MobileMidiGrid>(this)](int id){if(safe&&id>0&&safe->valid()){safe->notes[(size_t)safe->selected].channel=id;safe->changed();}});};
        velocity.onDragStart=[this]{draggingValue=true;};velocity.onDragEnd=[this]{draggingValue=false;commitValue();};
        velocity.onValueChange=[this]{if(!adjusting&&valid()){if(valueMode==0)notes[(size_t)selected].velocity=(int)velocity.getValue();if(!draggingValue)commitValue();else repaint();}};
        expressionMode.onClick=[this]{juce::PopupMenu m;const char* names[]={"Velocity","Pitch bend","Pressure","Modulation","Sustain"};for(int i=0;i<5;++i)m.addItem(i+1,names[i],true,valueMode==i);m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&expressionMode).withStandardItemHeight(44),[safe=juce::Component::SafePointer<MobileMidiGrid>(this)](int id){if(safe&&id>0){safe->valueMode=id-1;safe->refresh();}});};
        close.setTitle("Close MIDI editor");previous.setTitle("Previous bar");next.setTitle("Next bar");lower.setTitle("Lower pitch range");higher.setTitle("Higher pitch range");shorter.setTitle("Shorten selected note by a sixteenth");longer.setTitle("Lengthen selected note by a sixteenth");remove.setTitle("Delete selected note");play.setTitle("Play edited arrangement");
        setVisible(false);setOpaque(true);
    }
    void setExternalTransport(bool enabled){externalTransport=enabled;play.setVisible(!enabled);resized();}
    void setNotes(std::vector<Note> n){notes=std::move(n);selected=notes.empty()?-1:0;if(!notes.empty()){lowPitch=juce::jlimit(0,128-pitchRows(),notes.front().pitch);firstBeat=std::floor(notes.front().start/4)*4;}refresh();}
    void paint(juce::Graphics& g)override
    {
        using namespace stemdeck::mobile;g.fillAll(bg);
        label(g,"Notes. Tap to add, drag to move.",{12,4,(float)getWidth()-(externalTransport?64:112),42},15,text,true);
        label(g,"Beats "+juce::String(firstBeat+1,0)+"-"+juce::String(firstBeat+4,0),{76,52,(float)getWidth()-152,44},12,muted,true,juce::Justification::centred);
        const int rows=pitchRows();const float rh=grid.getHeight()/rows,bw=grid.getWidth()/4;
        for(int r=0;r<rows;++r){const int pitch=lowPitch+rows-1-r;auto row=grid.withY(grid.getY()+r*rh).withHeight(rh);g.setColour((pitch%12==1||pitch%12==3||pitch%12==6||pitch%12==8||pitch%12==10)?panel:raised);g.fillRect(row);label(g,juce::MidiMessage::getMidiNoteName(pitch,true,true,3),{2,row.getY(),40,rh},11,muted);}
        for(int i=0;i<=16;++i){g.setColour(line.withAlpha(i%4==0?.8f:.3f));g.drawVerticalLine((int)(grid.getX()+i*bw/4),grid.getY(),grid.getBottom());}
        juce::Graphics::ScopedSaveState save(g);g.reduceClipRegion(grid.toNearestInt());
        for(int i=0;i<(int)notes.size();++i){const auto& n=notes[(size_t)i];if(n.pitch<lowPitch||n.pitch>=lowPitch+pitchRows())continue;auto r=rect(n);g.setColour(i==selected?ink:muted);g.fillRoundedRectangle(r,4);label(g,juce::String(n.velocity),r.reduced(4,0),11,onInk,true);}
    }
    void resized()override
    {
        auto r=getLocalBounds().reduced(8,4);auto title=r.removeFromTop(44);close.setBounds(title.removeFromRight(44));if(!externalTransport)play.setBounds(title.removeFromRight(44));r.removeFromTop(4);
        auto bars=r.removeFromTop(44);previous.setBounds(bars.removeFromLeft(60));next.setBounds(bars.removeFromRight(60));
        auto controls=r.removeFromBottom(44);for(auto* b:{&shorter,&longer,&remove,&channel}){b->setBounds(controls.removeFromLeft((getWidth()-16)/4).reduced(2,0));}
        auto vel=r.removeFromBottom(48);expressionMode.setBounds(vel.removeFromLeft(88).reduced(2));velocity.setBounds(vel);
        auto pitches=r.removeFromBottom(48);lower.setBounds(pitches.removeFromLeft(pitches.getWidth()/2).reduced(2));higher.setBounds(pitches.reduced(2));
        grid=r.reduced(0,6).withTrimmedLeft(36).toFloat();
    }
    void mouseDown(const juce::MouseEvent& e)override
    {
        if(!grid.contains(e.position)||grid.getHeight()<1)return;
        selected=-1;float closest=24;
        for(int i=0;i<(int)notes.size();++i){auto r=rect(notes[(size_t)i]);if(notes[(size_t)i].pitch<lowPitch||notes[(size_t)i].pitch>=lowPitch+pitchRows())continue;const float d=r.contains(e.position)?0:r.getCentre().getDistanceFrom(e.position);if(d<closest){selected=i;closest=d;}}
        if(!valid()){if(notes.size()>=8192)return;Note n;n.pitch=pitch(e.position.y);n.start=beat(e.position.x);notes.push_back(n);selected=(int)notes.size()-1;changed();}
        down=e.position;original=notes[(size_t)selected];refresh();
    }
    void mouseDrag(const juce::MouseEvent& e)override
    {if(!valid())return;auto& n=notes[(size_t)selected];n.start=juce::jmax(0.0,std::round((original.start+(e.position.x-down.x)*4/grid.getWidth())*4)/4);n.pitch=juce::jlimit(0,127,original.pitch+(int)std::round((down.y-e.position.y)*pitchRows()/grid.getHeight()));refresh();}
    void mouseUp(const juce::MouseEvent& e)override{if(valid()&&e.getDistanceFromDragStart()>2)changed();}
private:
    stemdeck::mobile::TouchButton close{{},stemdeck::mobile::Icon::close},previous{"< Bar"},next{"Bar >"},lower{"Pitch -"},higher{"Pitch +"},shorter{"Length -"},longer{"Length +"},remove{"Delete"},channel{"Ch 1"},expressionMode{"Velocity"},play{{},stemdeck::mobile::Icon::play};
    juce::Slider velocity;juce::Rectangle<float> grid;int selected=-1,lowPitch=56;double firstBeat=0;bool adjusting=false,draggingValue=false,externalTransport=false;int valueMode=0;juce::Point<float> down;Note original;
    int pitchRows()const{return juce::jlimit(2,8,(int)(grid.getHeight()/32));}
    bool valid()const{return juce::isPositiveAndBelow(selected,(int)notes.size());}
    double beat(float x)const{return juce::jmax(0.0,firstBeat+std::floor((x-grid.getX())/grid.getWidth()*16)/4);}
    int pitch(float y)const{return juce::jlimit(0,127,lowPitch+pitchRows()-1-(int)((y-grid.getY())/grid.getHeight()*pitchRows()));}
    juce::Rectangle<float> rect(const Note& n)const{return {grid.getX()+(float)(n.start-firstBeat)*grid.getWidth()/4,grid.getY()+(lowPitch+pitchRows()-1-n.pitch)*grid.getHeight()/pitchRows()+1,juce::jmax(4.0f,(float)n.length*grid.getWidth()/4-2),grid.getHeight()/pitchRows()-2};}
    void refresh(){adjusting=true;velocity.setEnabled(valid());const char* names[]={"Velocity","Bend","Pressure","Mod","Sustain"};expressionMode.setCaption(names[valueMode]);velocity.setTitle(juce::String(names[valueMode])+" at selected note start");velocity.setRange(valueMode==1?-8192:valueMode==0?1:0,valueMode==1?8191:127,1);
        if(valid()){const auto& n=notes[(size_t)selected];int value=valueMode==0?n.velocity:0;double latest=-1;for(const auto& e:expression)if(matches(e,n.channel)&&e.timeBeats<=n.start+.00001&&e.timeBeats>=latest){latest=e.timeBeats;value=valueMode==1?(e.data1+(e.data2<<7))-8192:valueMode==2?e.data1:e.data2;}velocity.setValue(value,juce::dontSendNotification);}channel.setCaption(valid()?"Ch "+juce::String(notes[(size_t)selected].channel):"Ch");for(auto* b:{&shorter,&longer,&remove,&channel})b->setEnabled(valid());adjusting=false;repaint();}
    bool matches(const stemdeck::midi::Expression& e,int ch)const {return (e.status&15)==ch-1&&(valueMode==1?(e.status&0xf0)==0xe0:valueMode==2?(e.status&0xf0)==0xd0:valueMode>2?(e.status&0xf0)==0xb0&&e.data1==(valueMode==3?1:64):false);}
    void commitValue()
    {
        if(!valid())return;if(valueMode==0){changed();return;}const auto& n=notes[(size_t)selected];const int v=(int)velocity.getValue();
        stemdeck::midi::Expression point;point.timeBeats=n.start;point.status=(valueMode==1?0xe0:valueMode==2?0xd0:0xb0)+n.channel-1;point.data1=valueMode==1?(v+8192)&127:valueMode==2?v:valueMode==3?1:64;point.data2=valueMode==1?(v+8192)>>7:valueMode==2?0:v;
        auto it=std::find_if(expression.begin(),expression.end(),[&](const auto& e){return matches(e,n.channel)&&std::abs(e.timeBeats-n.start)<.00001;});if(it!=expression.end())*it=point;else if(expression.size()<65536)expression.push_back(point);else return;
        std::stable_sort(expression.begin(),expression.end(),[](const auto& a,const auto& b){return a.timeBeats<b.timeBeats;});if(onExpressionChange)onExpressionChange(expression);refresh();
    }
    void changed(){refresh();if(onChange)onChange(notes);}
};
