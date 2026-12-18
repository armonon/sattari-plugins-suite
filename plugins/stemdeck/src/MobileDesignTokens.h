#pragma once

// The phone's skin over stemdeck::tokens: the same Blocks look as the desktop (white
// ground, ink type, one flat colour per stem, a black action bar). No colour is
// defined here. A stem colour means that stem and nothing else, so selection,
// meters, channels and cues are ink, grey or the danger red.
#include <JuceHeader.h>
#include "DesignTokens.h"

namespace stemdeck::mobile
{
namespace T = stemdeck::tokens;
inline const juce::Colour bg       { T::bgApp };
inline const juce::Colour panel    { T::bgPanel };
inline const juce::Colour raised   { T::blockOff };       // a control's face
inline const juce::Colour well     { T::bgWell2 };
inline const juce::Colour line     { T::borderSubtle };
inline const juce::Colour text     { T::fgPrimary };
inline const juce::Colour muted    { T::fgMuted };
inline const juce::Colour ink      { T::blockInk };       // selected, primary, focus
inline const juce::Colour onInk    { T::barText };
inline const juce::Colour danger   { T::danger };         // record, clip, playhead
inline const juce::Colour warning  { T::warn };
// The action bar along the bottom edge: the one dark surface.
inline const juce::Colour bar        { T::barFace };
inline const juce::Colour barControl { T::barControl };
inline const juce::Colour barMuted   { T::barTextDim };
inline constexpr int minimumTouch = 44;
inline constexpr float radius = T::radiusControl;

// Stems in display order: 0 vocals, 1 drums, 2 bass, 3 other.
inline juce::Colour stemFill (int displayStem) { return T::blockFill (displayStem); }
// A colour for a track of the timeline or an exported lane. Never a stem fill.
inline juce::Colour trackColour (int lane) { return T::deckAccent (juce::jmax (0, lane)); }

inline juce::Font font (float size, bool bold = false)
{
    return bold ? T::display (size) : T::ui (size);
}
// One line of text. It shrinks a little, then ends in "...", and is never drawn
// smaller than the phone's smallest readable size.
inline void label (juce::Graphics& g, const juce::String& value, juce::Rectangle<float> area,
                   float size = 14.0f, juce::Colour colour = text, bool bold = false,
                   juce::Justification align = juce::Justification::centredLeft)
{
    g.setColour (colour); g.setFont (font (juce::jmax (size, 11.0f), bold));
    g.drawFittedText (value, area.toNearestInt(), align, 1, 0.85f);
}
inline void card (juce::Graphics& g, juce::Rectangle<float> area, float corner = radius,
                  juce::Colour colour = panel)
{
    g.setColour (colour);
    g.fillRoundedRectangle (area, corner);
}
inline juce::String time (double seconds)
{
    const int s = juce::jmax (0, (int) seconds);
    return juce::String (s / 60).paddedLeft ('0', 2) + ":" + juce::String (s % 60).paddedLeft ('0', 2);
}

enum class Icon { none, music, waveform, folder, play, pause, stop, mic, headphones,
                  plus, back, more, close, settings, link, scissors, trim, fade, level,
                  undo, share, metronome, fx, drums, bass, layers, search, chevronRight };

inline void drawIcon (juce::Graphics& g, Icon icon, juce::Rectangle<float> bounds, juce::Colour colour)
{
    auto r = bounds.withSizeKeepingCentre (24.0f, 24.0f);
    juce::Path p; const auto x = r.getX(), y = r.getY();
    const auto point = [=] (float a, float b) { return juce::Point<float> (x + a, y + b); };
    const auto move = [&] (float a, float b) { p.startNewSubPath (point (a,b)); };
    const auto to = [&] (float a, float b) { p.lineTo (point (a,b)); };
    g.setColour (colour);
    switch (icon)
    {
        case Icon::none: return;
        case Icon::play: p.addTriangle (point (7,3), point (7,21), point (21,12)); g.fillPath (p); return;
        case Icon::pause: g.fillRoundedRectangle (x+6,y+4,4,16,1);g.fillRoundedRectangle(x+14,y+4,4,16,1);return;
        case Icon::stop: g.fillRoundedRectangle (r.reduced(5),2);return;
        case Icon::mic:
            p.addRoundedRectangle(x+9,y+2,6,13,3);move(6,10);p.quadraticTo(point(5,19),point(12,19));p.quadraticTo(point(19,19),point(18,10));move(12,19);to(12,23);move(8,23);to(16,23);break;
        case Icon::headphones:
            move(3,17);to(3,11);p.cubicTo(point(3,0),point(21,0),point(21,11));to(21,17);
            p.addRoundedRectangle(x+2,y+12,5,9,2);p.addRoundedRectangle(x+17,y+12,5,9,2);break;
        case Icon::music:
            move(9,18);to(9,5);to(21,2);to(21,15);move(9,8);to(21,5);
            p.addEllipse(x+3,y+16,6,5);p.addEllipse(x+15,y+13,6,5);break;
        case Icon::waveform:
            for(int i=0;i<7;++i){const float h[]={5,11,19,13,23,9,5};move(3+i*3,12-h[i]/2);to(3+i*3,12+h[i]/2);}break;
        case Icon::folder: move(2,7);to(2,4);to(9,4);to(12,7);to(22,7);to(22,21);to(2,21);to(2,7);to(22,7);break;
        case Icon::plus: move(12,3);to(12,21);move(3,12);to(21,12);break;
        case Icon::back: move(15,4);to(7,12);to(15,20);break;
        case Icon::chevronRight: move(9,4);to(17,12);to(9,20);break;
        case Icon::more: for(int i=0;i<3;++i)g.fillEllipse(x+3+i*8,y+10,3,3);return;
        case Icon::close: move(5,5);to(19,19);move(19,5);to(5,19);break;
        case Icon::settings: p.addEllipse(r.reduced(5));p.addEllipse(r.reduced(9));for(int i=0;i<8;++i){float a=i*juce::MathConstants<float>::pi/4;move(12+8*std::cos(a),12+8*std::sin(a));to(12+11*std::cos(a),12+11*std::sin(a));}break;
        case Icon::link: p.addRoundedRectangle(x+2,y+8,13,8,4);p.addRoundedRectangle(x+9,y+8,13,8,4);break;
        case Icon::scissors: p.addEllipse(x+2,y+15,6,6);p.addEllipse(x+15,y+15,6,6);move(6,17);to(19,3);move(18,17);to(5,3);break;
        case Icon::trim: move(5,3);to(5,21);move(19,3);to(19,21);move(2,3);to(8,3);move(16,21);to(22,21);move(9,7);to(15,7);to(15,17);to(9,17);break;
        case Icon::fade: for(int i=0;i<5;++i){move(3+i*4,21);to(3+i*4,19-i*4);}break;
        case Icon::level: for(int i=0;i<5;++i){move(3+i*4,18);to(3+i*4,6);}break;
        case Icon::undo: move(8,4);to(3,9);to(8,14);move(3,9);to(15,9);p.cubicTo(point(25,9),point(23,22),point(11,21));break;
        case Icon::share: move(6,10);to(3,10);to(3,22);to(21,22);to(21,10);to(18,10);move(12,16);to(12,1);move(7,6);to(12,1);to(17,6);break;
        case Icon::metronome: move(7,3);to(17,3);to(22,22);to(2,22);p.closeSubPath();move(11,17);to(20,3);break;
        case Icon::fx: move(12,2);to(14,9);to(21,11);to(14,13);to(12,20);to(10,13);to(3,11);to(10,9);p.closeSubPath();break;
        case Icon::drums: p.addEllipse(x+4,y+7,16,6);move(4,10);to(4,19);p.quadraticTo(point(12,24),point(20,19));to(20,10);move(4,3);to(16,7);move(20,3);to(9,7);break;
        case Icon::bass: p.addEllipse(x+2,y+12,9,10);move(8,15);to(21,2);move(10,18);to(23,5);move(18,2);to(23,7);break;
        case Icon::layers: move(2,8);to(12,2);to(22,8);to(12,14);p.closeSubPath();move(2,13);to(12,19);to(22,13);move(2,18);to(12,24);to(22,18);break;
        case Icon::search: p.addEllipse(x+2,y+2,14,14);move(14,14);to(22,22);break;
    }
    g.strokePath (p, juce::PathStrokeType (1.65f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

class TouchButton : public juce::Button
{
public:
    explicit TouchButton (juce::String title = {}, Icon symbol = Icon::none)
        : juce::Button (title), caption (std::move(title)), icon (symbol) { setMouseCursor(juce::MouseCursor::PointingHandCursor); }
    juce::String caption;
    Icon icon = Icon::none;
    juce::Colour accent = ink;      // the face when filled or selected
    bool filled = false, stacked = false, circular = false, quiet = false, navigation = false, segment = false;
    bool onBar = false;             // sits on the black action bar
    void setCaption (const juce::String& value) { caption=value;setName(value);setTitle(value);repaint(); }
    void paintButton (juce::Graphics& g, bool, bool down) override
    {
        auto a=getLocalBounds().toFloat();
        const bool selected=getToggleState();
        if(navigation)
        {
            const bool compact=a.getHeight()<50;
            const auto colour=selected?ink:muted;
            if(selected){g.setColour(ink);g.fillRect(a.getCentreX()-20,a.getY(),40.f,3.f);}
            if(down){g.setColour(raised);g.fillRoundedRectangle(a.reduced(4),radius);}
            drawIcon(g,icon,{a.getCentreX()-12.f,a.getY()+(compact?5.f:10.f),24.f,compact?18.f:24.f},colour);
            label(g,caption,{a.getX(),a.getY()+(compact?26.f:37.f),a.getWidth(),compact?16.f:18.f},compact?11.f:12.f,colour,selected,juce::Justification::centred);
            return;
        }
        const bool on=filled||selected;
        auto face=on?accent:onBar?barControl:raised;
        // White or black words, whichever reads on this face.
        auto fg=face.getPerceivedBrightness()>.55f?ink:onInk;
        const bool bare=(quiet||segment)&&!on;
        if(bare)fg=onBar?onInk:ink;
        if(!isEnabled()){fg=onBar?barMuted:muted;}
        const float corner=circular?a.getHeight()/2:radius;
        if(!isEnabled())
        {
            // Off, and still readable: an outline with muted words, as on the desktop.
            if(!bare){g.setColour(onBar?barControl:line);g.drawRoundedRectangle(a.reduced(.5f),corner,1);}
        }
        else if(!bare||down){g.setColour(down?face.interpolatedWith(fg,.16f):face);g.fillRoundedRectangle(a,corner);}
        if(stacked)
        {
            const bool tight=a.getHeight()<54;
            auto words=a.removeFromBottom(tight?18.f:24.f).reduced(2,0);
            drawIcon(g,icon,a.withTrimmedTop(tight?2.f:4.f),fg);
            label(g,caption,words.withTrimmedBottom(tight?2.f:6.f),12,fg,false,juce::Justification::centred);
        }
        else if(icon!=Icon::none && caption.isEmpty())drawIcon(g,icon,a,fg);
        else if(icon!=Icon::none)
        {
            // Icon and words centred as one group; the icon goes first when space is short.
            const auto f=font(14,true);const float words=juce::GlyphArrangement::getStringWidth(f,caption);
            auto content=a.reduced(6,0);
            if(words+32<=content.getWidth()){auto group=content.withSizeKeepingCentre(words+33,a.getHeight());drawIcon(g,icon,group.removeFromLeft(24),fg);group.removeFromLeft(8);label(g,caption,group,14,fg,true);}
            else label(g,caption,content,14,fg,true,juce::Justification::centred);
        }
        else
        {
            // One size for buttons; the smaller one only where the words need it.
            const bool fits=juce::GlyphArrangement::getStringWidth(font(14,true),caption)<=a.getWidth()-8;
            label(g,caption,a.reduced(3,0),fits?14.f:12.f,fg,true,juce::Justification::centred);
        }
        if(hasKeyboardFocus(true)){g.setColour(on?onInk:(onBar?onInk:ink));g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(2),radius,2);}
    }
};

class LookAndFeel : public juce::LookAndFeel_V4
{
public:
    LookAndFeel()
    {
        setColour(juce::ResizableWindow::backgroundColourId,bg);
        setColour(juce::TextEditor::backgroundColourId,raised);setColour(juce::TextEditor::textColourId,text);
        setColour(juce::TextEditor::outlineColourId,line);setColour(juce::TextEditor::focusedOutlineColourId,ink);
        setColour(juce::TextEditor::highlightColourId,ink.withAlpha(.16f));setColour(juce::TextEditor::highlightedTextColourId,text);
        setColour(juce::CaretComponent::caretColourId,ink);
        setColour(juce::Slider::thumbColourId,ink);setColour(juce::Slider::trackColourId,ink);
        setColour(juce::Slider::backgroundColourId,well);setColour(juce::Label::textColourId,text);
        setColour(juce::Slider::textBoxTextColourId,text);setColour(juce::Slider::textBoxOutlineColourId,juce::Colours::transparentBlack);
        setColour(juce::PopupMenu::backgroundColourId,bg);setColour(juce::PopupMenu::textColourId,text);
        setColour(juce::PopupMenu::headerTextColourId,muted);
        setColour(juce::PopupMenu::highlightedBackgroundColourId,ink);setColour(juce::PopupMenu::highlightedTextColourId,onInk);
        setColour(juce::ComboBox::backgroundColourId,raised);setColour(juce::ComboBox::textColourId,text);
        setColour(juce::ComboBox::outlineColourId,juce::Colours::transparentBlack);setColour(juce::ComboBox::arrowColourId,text);
        setColour(juce::TextButton::buttonColourId,raised);setColour(juce::TextButton::buttonOnColourId,ink);
        setColour(juce::TextButton::textColourOffId,text);setColour(juce::TextButton::textColourOnId,onInk);
        setColour(juce::ToggleButton::textColourId,text);setColour(juce::ToggleButton::tickColourId,text);setColour(juce::ToggleButton::tickDisabledColourId,muted);
        setColour(juce::ListBox::backgroundColourId,bg);setColour(juce::ListBox::textColourId,text);setColour(juce::ListBox::outlineColourId,line);
        setColour(juce::ScrollBar::thumbColourId,muted);
        setColour(juce::AlertWindow::backgroundColourId,bg);setColour(juce::AlertWindow::textColourId,text);setColour(juce::AlertWindow::outlineColourId,line);
    }
    // Every menu row is a full touch target, whoever opens the menu.
    void getIdealPopupMenuItemSize (const juce::String& words,bool separator,int standard,int& width,int& height) override
    {
        LookAndFeel_V4::getIdealPopupMenuItemSize(words,separator,standard,width,height);
        if(!separator)height=juce::jmax(height,minimumTouch);
    }
    juce::Font getPopupMenuFont() override { return font(15); }
    juce::Font getComboBoxFont (juce::ComboBox&) override { return font(14,true); }
    void drawLinearSlider (juce::Graphics& g,int x,int y,int width,int height,float pos,float minPos,float maxPos,
                           juce::Slider::SliderStyle style,juce::Slider& slider) override
    {
        const float cy=(float)y+(float)height/2, left=(float)x+4, right=(float)(x+width)-4;
        const bool two=style==juce::Slider::TwoValueHorizontal;
        if(slider.getName()=="Crossfader")                 // on the black bar
        {
            g.setColour(barControl);g.fillRoundedRectangle(left,cy-4,right-left,8,4);
            g.setColour(barMuted);g.fillRect((left+right)/2-1,cy-8,2.f,16.f);
            g.setColour(onInk);g.fillRoundedRectangle(juce::jlimit(left,right-14,pos-7),cy-14,14,28,3);return;
        }
        const float alpha=slider.isEnabled()?1.f:.35f;
        g.setColour(well);g.fillRoundedRectangle(left,cy-3,juce::jmax(1.f,right-left),6,3);
        g.setColour(slider.findColour(juce::Slider::trackColourId).withAlpha(alpha));
        const float begin=two?minPos:left,end=two?maxPos:pos;
        g.fillRoundedRectangle(begin,cy-3,juce::jmax(0.f,end-begin),6,3);
        auto thumb=[&](float at){g.setColour(slider.findColour(juce::Slider::thumbColourId).interpolatedWith(bg,1-alpha));g.fillEllipse(at-11,cy-11,22,22);};
        if(two){thumb(minPos);thumb(maxPos);}else thumb(pos);
    }
};
}
