#pragma once

#include <JuceHeader.h>

namespace stemdeck::mobile
{
inline const juce::Colour bg       { 0xff0d1010 };
inline const juce::Colour panel    { 0xff191d1d };
inline const juce::Colour raised   { 0xff232727 };
inline const juce::Colour line     { 0xff343a38 };
inline const juce::Colour text     { 0xfff6f3ed };
inline const juce::Colour muted    { 0xffa3aaa6 };
inline const juce::Colour mint     { 0xff95e9cd };
inline const juce::Colour coral    { 0xffff7971 };
inline const juce::Colour blue     { 0xff79a7fa };
inline const juce::Colour lilac    { 0xffb5a3f3 };
inline const juce::Colour amber    { 0xfff0c173 };
inline constexpr int minimumTouch = 44;
inline constexpr float radius = 16.0f;

inline juce::Font font (float size, bool bold = false)
{
    return juce::Font (juce::FontOptions (size, bold ? juce::Font::bold : juce::Font::plain));
}
inline void label (juce::Graphics& g, const juce::String& value, juce::Rectangle<float> area,
                   float size = 14.0f, juce::Colour colour = text, bool bold = false,
                   juce::Justification align = juce::Justification::centredLeft)
{
    g.setColour (colour); g.setFont (font (size, bold));
    g.drawFittedText (value, area.toNearestInt(), align, 1);
}
inline void card (juce::Graphics& g, juce::Rectangle<float> area, float corner = radius,
                  juce::Colour colour = panel)
{
    g.setGradientFill (juce::ColourGradient (colour.brighter (0.035f), area.getTopLeft(),
                                           colour, area.getBottomRight(), false));
    g.fillRoundedRectangle (area, corner);
    g.setColour (line.withAlpha (0.85f)); g.drawRoundedRectangle (area.reduced (0.5f), corner, 1.0f);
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
    juce::Colour accent = mint;
    bool filled = false, stacked = false, circular = false, quiet = false, navigation = false, segment = false;
    void setCaption (const juce::String& value) { caption=value;setName(value);setTitle(value);repaint(); }
    void paintButton (juce::Graphics& g, bool hover, bool down) override
    {
        auto a=getLocalBounds().toFloat().reduced(1.0f);
        const bool selected=getToggleState();
        if(navigation)
        {
            const bool compact=a.getHeight()<50;
            if(selected){g.setColour(accent);g.fillRoundedRectangle(a.getCentreX()-20,a.getY()+1,40,3,1.5f);}
            if(down){g.setColour(raised);g.fillRoundedRectangle(a.reduced(4),12);}
            drawIcon(g,icon,{a.getCentreX()-(compact?9.f:12.f),a.getY()+(compact?5.f:11.f),compact?18.f:24.f,compact?18.f:24.f},selected?accent:muted);
            label(g,caption,{a.getX(),a.getY()+(compact?25.f:39.f),a.getWidth(),compact?16.f:18.f},compact?10.f:12.f,selected?accent:muted,selected,juce::Justification::centred);
            return;
        }
        if(segment)
        {
            if(selected||down){g.setGradientFill(juce::ColourGradient(raised.brighter(.11f),a.getTopLeft(),raised,a.getBottomLeft(),false));g.fillRoundedRectangle(a,11);g.setColour(line.brighter(.15f));g.drawRoundedRectangle(a.reduced(.5f),11,1);}
            label(g,caption,a,14,selected?stemdeck::mobile::text:muted,selected,juce::Justification::centred);
            return;
        }
        const auto fg=(filled || selected) ? bg : (quiet ? muted : stemdeck::mobile::text);
        auto fill=(filled || selected) ? accent : raised;
        if(down)fill=fill.brighter(0.1f);
        if(!isEnabled())g.beginTransparencyLayer(.43f);
        if(!quiet || selected || hover){g.setColour(fill);g.fillRoundedRectangle(a,circular?a.getHeight()/2:12.0f);g.setColour((selected||filled)?accent:line);g.drawRoundedRectangle(a,circular?a.getHeight()/2:12.0f,1);}
        if(stacked){drawIcon(g,icon,a.removeFromTop(a.getHeight()*.58f).withSizeKeepingCentre(24,24),selected?bg:accent);label(g,caption,a,12,fg,selected,juce::Justification::centred);}
        else if(icon!=Icon::none && caption.isEmpty())drawIcon(g,icon,a.withSizeKeepingCentre(24,24),fg);
        else if(icon!=Icon::none){auto content=a.reduced(12,0);drawIcon(g,icon,content.removeFromLeft(24),fg);content.removeFromLeft(9);label(g,caption,content,14,fg,filled||selected);}
        else label(g,caption,a.reduced(5,0),14,fg,filled||selected,juce::Justification::centred);
        if(hasKeyboardFocus(true)){g.setColour(mint);g.drawRoundedRectangle(a.reduced(2),10,2);}
        if(!isEnabled())g.endTransparencyLayer();
    }
};

class LookAndFeel : public juce::LookAndFeel_V4
{
public:
    LookAndFeel()
    {
        setColour(juce::TextEditor::backgroundColourId,raised);setColour(juce::TextEditor::textColourId,text);
        setColour(juce::TextEditor::outlineColourId,line);setColour(juce::TextEditor::focusedOutlineColourId,mint);
        setColour(juce::TextEditor::highlightColourId,mint.withAlpha(.25f));
        setColour(juce::Slider::thumbColourId,mint);setColour(juce::Slider::trackColourId,mint);
        setColour(juce::Slider::backgroundColourId,line);setColour(juce::Label::textColourId,text);
        setColour(juce::PopupMenu::backgroundColourId,panel);setColour(juce::PopupMenu::textColourId,text);
        setColour(juce::PopupMenu::highlightedBackgroundColourId,raised);setColour(juce::PopupMenu::highlightedTextColourId,mint);
    }
    void drawLinearSlider (juce::Graphics& g,int x,int y,int width,int height,float pos,float minPos,float maxPos,
                           juce::Slider::SliderStyle style,juce::Slider& slider) override
    {
        const float cy=(float)y+(float)height/2, left=(float)x+4, right=(float)(x+width)-4;
        const bool two=style==juce::Slider::TwoValueHorizontal;
        if(slider.getName()=="Crossfader")
        {
            auto rail=juce::Rectangle<float>(left,cy-16,right-left,32);
            g.setColour(raised);g.fillRoundedRectangle(rail,16);g.setColour(line);g.drawRoundedRectangle(rail,16,1);
            for(int i=1;i<12;++i){const float at=left+(right-left)*i/12;g.setColour(line.brighter(i==6?.25f:.07f));g.drawVerticalLine((int)at,cy-4,cy+4);}
            g.setColour(text);g.fillRoundedRectangle(pos-4,cy-21,8,42,3);return;
        }
        g.setColour(line);g.fillRoundedRectangle(left,cy-3,juce::jmax(1.f,right-left),6,3);
        g.setColour(slider.findColour(juce::Slider::trackColourId));
        const float begin=two?minPos:left,end=two?maxPos:pos;
        g.fillRoundedRectangle(begin,cy-3,juce::jmax(0.f,end-begin),6,3);
        auto thumb=[&](float at){g.setColour(slider.findColour(juce::Slider::thumbColourId));g.fillEllipse(at-10,cy-10,20,20);};
        if(two){thumb(minPos);thumb(maxPos);}else thumb(pos);
    }
};
}
