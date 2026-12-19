#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// BlocksPerformView — the default Perform surface.
//
// One column per channel. Four solid blocks per track: the block IS the stem
// switch, coloured while that stem plays and grey while it does not, with that
// stem's own waveform inside it. Under them one fat level bar. Along the bottom a
// black action bar says in words what is being heard and holds the few moves made
// while mixing.
//
// Everything finer (EQ, cues, loops, pitch, per-stem gain and FX) lives on the
// channel's own page, one click away behind "More". This view never hides a
// control that exists nowhere else.
//
// It owns no audio state. The editor pushes a Model each UI tick and wires
// Callbacks to the processor's *Dispatched calls, so a stem switched here is
// captured intent and replays.
//
// Controls are real child components (Button / Slider), not painted rectangles:
// keyboard focus, screen readers and hit targets come from JUCE.
// ─────────────────────────────────────────────────────────────────────────────

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>
#include "BlocksPaint.h"
#include "BlocksWaveView.h"
#include "DesignTokens.h"
#include "LayoutStack.h"

namespace stemdeck::blocks
{

struct ChannelView
{
    ChannelMix mix;
    juce::int64 id = -1;              // identity: columns are rebuilt only when ids change
    int deckSlot = -1;                // -1 for inputs and instruments
    juce::String title, stateLine;
    juce::String levelText;
    float levelNorm = 0.0f;           // position of the level bar, 0..1
    float meter = 0.0f;               // live level for inputs/instruments
    double positionSeconds = 0.0, totalSeconds = 0.0;
    std::array<bool, kNumStems> soloed {};
    bool separated = false;           // finished per-stem audio exists; else quick or partial stems
    bool canPlay = true;
    double bpm = 0.0, trackBpm = 0.0;  // as it plays now / as it was made
    bool bpmUnsure = false, keyUnsure = false;
    juce::String key, clashesWith;    // "8A"; letter of a heard channel in a clashing key
    juce::String keyWhy;              // why the key carries "?", and what to do; empty = generic
    int beatsPerBar = 4;
    bool hasBeats = false;
    bool gridWaiting = false;         // a newer beat grid is ready for this channel
    bool gridHeldByTake = false;      // ...and a take is running, so it waits for the stop
    std::shared_ptr<const std::vector<SongSection>> sections;   // a guess; null until known
    std::shared_ptr<const WaveDetail> detail;                   // the zoomed picture, when drawn
    std::shared_ptr<const BeatGrid> grid;                       // the beats the sound uses
};

struct Crossfade
{
    float value = 0.5f;               // 0 = left only, 1 = right only
    juce::String left, right;         // channel letters
    BeatMatch match;
    bool moveRight = true;            // "Line up" moves the quieter side, so the mix on air never jumps
    // "Match key": the same side moves, by its own key-locked pitch. `title` names the
    // result ("Match key: B moves -1 st to 8A") or why there is nothing to do.
    struct Keys { bool can = false; juce::String title; } keys;
};

struct Model
{
    std::vector<ChannelView> channels;
    int selected = -1;                // index into channels
    double filterNorm = 0.5;
    bool loopOn = false, echoOn = false;
    std::array<float, 2> masterPeak {};
    double lufs = -100.0;
    Crossfade crossfade;
    bool calm = false;                // the Mac is busy: draw fewer frames, the sound comes first
};

// One stem of one track.
class StemBlock : public juce::Button
{
public:
    explicit StemBlock (int displayStem) : juce::Button (stemName (displayStem)), stem (displayStem)
    {
        setOpaque (true);                     // so a moving playhead repaints nothing behind it
        setClickingTogglesState (false);      // the processor owns the state
        setWantsKeyboardFocus (true);
        setTooltip ("Click to switch this stem on or off. Option-click to hear it alone.");
    }
    std::function<void (bool solo)> onSwitch;

    void setPeaks (std::vector<float> p) { peaks = std::move (p); picture.forget(); repaint(); }
    int picturesDrawn() const noexcept { return picture.timesDrawn(); }
    void setStemState (bool isOn, bool isSolo, bool isSeparated, const juce::String& channelLetter)
    {
        if (isOn != getToggleState())
        {
            setToggleState (isOn, juce::dontSendNotification);
            repaint();
        }
        if (solo != isSolo || separated != isSeparated) { solo = isSolo; separated = isSeparated; repaint(); }
        const auto title = stemName (stem) + ", channel " + channelLetter + (isOn ? ", on" : ", off");
        if (getTitle() != title) setTitle (title);
    }
    void setPlayheadNorm (float p)
    {
        const int before = playheadX(); playhead = juce::jlimit (0.0f, 1.0f, p); const int after = playheadX();
        if (before == after) return;
        repaint (before - 2, 0, 5, getHeight());
        repaint (after - 2, 0, 5, getHeight());
    }
    void clicked (const juce::ModifierKeys& mods) override
    {
        if (onSwitch) onSwitch (mods.isAltDown() || mods.isPopupMenu());
    }
    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        namespace T = stemdeck::tokens;
        const bool on = getToggleState();
        auto face = on ? T::blockFill (stem) : T::c (T::blockOff);
        if (down) face = face.darker (0.10f); else if (over) face = face.darker (0.04f);
        g.fillAll (T::c (T::bgApp));
        g.setColour (face);
        g.fillRoundedRectangle (getLocalBounds().toFloat(), T::radiusControl);

        auto r = getLocalBounds().reduced (padX(), T::gap6);
        const bool labelled = r.getHeight() >= 14;
        const bool stacked = r.getHeight() >= 46;
        auto text = stacked ? r.removeFromTop (18) : r.removeFromLeft (r.getWidth() * 2 / 5);
        const auto ink = T::c (on ? T::blockInk : T::fgMuted);
        if (labelled && g.clipRegionIntersects (text))
        {
            g.setColour (ink);
            g.setFont (T::display (stacked ? 15.0f : 13.0f));
            const juce::String state = solo ? "Alone" : on ? "On" : "Off";
            if (stacked) g.drawText (state, text.removeFromRight (48), juce::Justification::centredRight, false);
            g.drawText (stemName (stem), text, juce::Justification::centredLeft, true);
        }
        if (stacked) r.removeFromTop (T::gap3);
        const auto waveInk = on ? T::c (T::blockInk).withAlpha (separated ? 1.0f : 0.45f)
                                : T::c (T::fgFaint).withAlpha (separated ? 0.75f : 0.4f);
        picture.paint (g, r, (juce::int64) waveInk.getARGB(), [&] (juce::Graphics& into, juce::Rectangle<float> all) { paintkit::bars (into, all, peaks, waveInk); });
        if (playhead > 0.0f)
        {
            g.setColour (T::c (T::meterHot));
            g.fillRect (playheadX() - 1, r.getY() - 2, 2, r.getHeight() + 4);
        }
        paintkit::focusRing (g, *this, T::c (T::blockInk));
    }

private:
    int padX() const { return getWidth() < 180 ? tokens::gap7 : tokens::gap10; }
    int playheadX() const { return padX() + juce::roundToInt (playhead * (float) (getWidth() - 2 * padX())); }
    const int stem;
    bool solo = false, separated = true;
    float playhead = 0.0f;
    std::vector<float> peaks;
    paintkit::Picture picture;
};

// A filled level bar: the whole bar is the control.
class LevelBar : public juce::Slider
{
public:
    LevelBar()
    {
        setSliderStyle (juce::Slider::LinearHorizontal);
        setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        setRange (0.0, 1.0, 0.0);
        setWantsKeyboardFocus (true);
        setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
        setScrollWheelEnabled (false);        // a trackpad brush must not move a live fader
        setTooltip ("Drag to set the level");
    }
    void setReadout (const juce::String& t) { if (t != readout) { readout = t; repaint(); } }
    void setMeter (float norm)                   // meterNorm(); repaints its own strip, nothing else
    {
        const int before = meterX(); meter = norm; const int after = meterX();
        if (before != after) repaint (juce::jmin (before, after), getHeight() - kMeter, std::abs (after - before) + 1, kMeter);
    }
    float shownMeter() const noexcept { return meter; }
    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        const auto r = getLocalBounds().toFloat();
        juce::Path clip; clip.addRoundedRectangle (r, T::radiusControl);
        const float x = r.getWidth() * (float) getValue();
        auto draw = [&] (juce::Rectangle<float> part, juce::Colour face, juce::Colour text)
        {
            if (part.isEmpty()) return;
            juce::Graphics::ScopedSaveState save (g);
            g.reduceClipRegion (clip);
            g.reduceClipRegion (part.getSmallestIntegerContainer());
            g.setColour (face);
            g.fillRect (part);
            auto label = getLocalBounds().reduced (T::gap10, kMeter + 1);
            if (! g.clipRegionIntersects (label)) return;
            g.setColour (text);
            g.setFont (T::display (15.0f));
            g.drawText (readout, label.removeFromRight (40), juce::Justification::centredRight, false);
            // In a narrow column the word goes rather than reading "Le...": the number and the
            // fill say what it is, and the accessible name still says Level.
            if (juce::GlyphArrangement::getStringWidthInt (g.getCurrentFont(), "Level") <= label.getWidth() - T::gap5)
                g.drawText ("Level", label, juce::Justification::centredLeft, false);
        };
        // Text is drawn twice, clipped to each side, so it stays readable on both.
        draw (r.withWidth (x), T::c (T::blockInk), T::c (T::barText));
        draw (r.withTrimmedLeft (x), T::c (T::blockOff), T::c (T::fgPrimary));
        if (meter > 0.0f)
        {
            // Light on the ink part, grey on the rest: never a stem colour.
            const auto strip = r.withHeight ((float) kMeter).withBottomY (r.getBottom()).withWidth ((float) meterX());
            g.setColour (T::c (T::barMeter));
            g.fillRect (strip.getIntersection (r.withWidth (x)));
            g.setColour (T::c (T::fgMuted));
            g.fillRect (strip.getIntersection (r.withTrimmedLeft (x)));
        }
        paintkit::focusRing (g, *this, T::c (T::fgFaint));
    }
private:
    static constexpr int kMeter = 4;
    int meterX() const noexcept { return juce::roundToInt ((float) getWidth() * juce::jlimit (0.0f, 1.0f, meter)); }
    juce::String readout;
    float meter = 0.0f;
};

// Thin strip under the title: where the track is. Click or drag to move. The small marks
// are where sections probably start; a click on one jumps there on the bar.
class PositionStrip : public juce::Component, public juce::SettableTooltipClient
{
public:
    PositionStrip() { setTooltip ("Click or drag to move through the track"); setMouseCursor (juce::MouseCursor::PointingHandCursor); }
    std::function<void (float)> onSeek;
    std::function<void (int section)> onSection;
    void set (double position, double total)
    {
        const auto t = clock (position) + " / " + clock (total);
        const float n = total > 0.0 ? (float) juce::jlimit (0.0, 1.0, position / total) : 0.0f;
        if (! juce::exactlyEqual (total, length)) { length = total; repaint(); }
        if (t == text && std::abs (n - norm) < 0.0005f) return;
        text = t; norm = n; repaint();
    }
    void setSections (std::shared_ptr<const std::vector<SongSection>> s) { if (s != sections) { sections = std::move (s); repaint(); } }
    int sectionAt (int x) const                                // -1 unless x is on a mark
    {
        int best = -1, nearest = kSnap + 1;
        for (int i = 0; sections != nullptr && i < (int) sections->size(); ++i)
            if (const int d = std::abs (x - markX (i)); d < nearest) { nearest = d; best = i; }
        return best;
    }
    int markX (int i) const { return length > 0.0 ? juce::roundToInt (trackWidth() * (*sections)[(size_t) i].start / length) : 0; }
    juce::String getTooltip() override
    {
        const int i = onSection != nullptr && isMouseOver() ? sectionAt (getMouseXYRelative().x) : -1;
        return i < 0 ? juce::SettableTooltipClient::getTooltip() : sectionHint ((*sections)[(size_t) i]);
    }
    static juce::String sectionHint (const SongSection& s)
    { return s.name + " at " + clock (s.start) + ", a guess from how loud each bar is. Click to jump there on the bar."; }
    void mouseDown (const juce::MouseEvent& e) override
    {
        const int i = onSection != nullptr ? sectionAt (e.x) : -1;
        if (i >= 0) onSection (i); else seek (e);
    }
    void mouseDrag (const juce::MouseEvent& e) override { if (e.mouseWasDraggedSinceMouseDown()) seek (e); }
    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        auto r = getLocalBounds();
        g.setColour (T::c (T::fgMuted));
        g.setFont (T::numeric (T::tSmall));
        g.drawText (text, r.removeFromRight (kTextWidth), juce::Justification::centredRight, false);
        const auto track = juce::Rectangle<float> ((float) trackWidth(), 6.0f).withY ((float) getHeight() * 0.5f - 3.0f);
        g.setColour (T::c (T::bgWell2));
        g.fillRoundedRectangle (track, 3.0f);
        g.setColour (T::c (T::fgPrimary));
        g.fillRoundedRectangle (track.withWidth (juce::jmax (6.0f, track.getWidth() * norm)), 3.0f);
        for (int i = 1; sections != nullptr && i < (int) sections->size(); ++i)      // the first starts with the song
        {
            const bool drop = (*sections)[(size_t) i].name == "Drop";
            const auto mark = juce::Rectangle<float> (drop ? 4.0f : 2.0f, drop ? 16.0f : 12.0f).withCentre ({ (float) markX (i), track.getCentreY() });
            g.setColour (T::c (T::bgApp));
            g.fillRect (mark.expanded (1.0f, 0.0f));
            g.setColour (T::c (drop ? T::fgPrimary : T::fgMuted));
            g.fillRect (mark);
        }
    }
    static constexpr int kTextWidth = 92;
    static juce::String clock (double s)
    {
        const int t = juce::jmax (0, (int) s);
        return juce::String (t / 60) + ":" + juce::String (t % 60).paddedLeft ('0', 2);
    }
private:
    static constexpr int kSnap = 6;
    int trackWidth() const { return juce::jmax (1, getWidth() - kTextWidth - tokens::gap6); }
    void seek (const juce::MouseEvent& e)
    {
        if (onSeek && e.getMouseDownX() <= trackWidth()) onSeek (juce::jlimit (0.0f, 1.0f, (float) e.x / (float) trackWidth()));
    }
    juce::String text;
    float norm = 0.0f;
    double length = 0.0;
    std::shared_ptr<const std::vector<SongSection>> sections;
};

// The sections spelled out under the position strip, on a channel's own page: one button
// each, as long as the section, lined up with the strip above.
class SectionRow : public juce::Component
{
public:
    SectionRow() { setTitle ("Sections, a best guess"); }
    std::function<void (int section)> onSection;
    void set (std::shared_ptr<const std::vector<SongSection>> next, double total, double position)
    {
        const bool rebuild = next != sections || ! juce::exactlyEqual (total, length);
        if (rebuild)
        {
            sections = std::move (next); length = total;
            parts.clear();
            for (int i = 0; sections != nullptr && i < (int) sections->size(); ++i)
            {
                auto& p = *parts.emplace_back (std::make_unique<Part> ((*sections)[(size_t) i]));
                p.onClick = [this, i] { if (onSection) onSection (i); };
                addAndMakeVisible (p);
            }
            resized(); repaint();
        }
        for (auto& p : parts) p->setHere (position >= p->section.start && position < p->section.end);
    }
    int count() const noexcept { return (int) parts.size(); }
    juce::Button& part (int i) noexcept { return *parts[(size_t) i]; }
    void resized() override
    {
        const double w = juce::jmax (1, getWidth() - PositionStrip::kTextWidth - tokens::gap6);
        for (auto& p : parts)
        {
            const int x = length > 0.0 ? juce::roundToInt (w * p->section.start / length) : 0;
            const int right = length > 0.0 ? juce::roundToInt (w * juce::jmin (1.0, p->section.end / length)) : 0;
            p->setBounds (x, 0, juce::jmax (1, right - x - tokens::gap1), getHeight());
        }
    }
    void paint (juce::Graphics& g) override
    {
        namespace T = tokens;
        g.setColour (T::c (T::fgMuted));
        g.setFont (T::ui (T::tSmall));
        if (parts.empty()) g.drawText ("No sections found", getLocalBounds(), juce::Justification::centredLeft, true);
        else g.drawText ("Best guess", getLocalBounds().removeFromRight (PositionStrip::kTextWidth), juce::Justification::centredRight, true);
    }
private:
    struct Part : juce::Button
    {
        explicit Part (const SongSection& s) : juce::Button (s.name), section (s)
        {
            setWantsKeyboardFocus (true);
            setTitle (s.name + " at " + PositionStrip::clock (s.start) + ", a guess");
            setTooltip (PositionStrip::sectionHint (s));
        }
        void setHere (bool h) { if (h != here) { here = h; repaint(); } }
        void paintButton (juce::Graphics& g, bool over, bool down) override
        {
            namespace T = tokens;
            const bool drop = section.name == "Drop";
            auto face = T::c (drop ? T::bgWell2 : T::blockOff);
            if (over || down) face = face.darker (down ? 0.10f : 0.04f);
            const auto r = getLocalBounds().toFloat();
            g.setColour (face);
            g.fillRoundedRectangle (r, T::radiusInner);
            if (here) { g.setColour (T::c (T::fgPrimary)); g.fillRect (r.withTrimmedTop (r.getHeight() - 3.0f)); }
            const auto font = drop ? T::display (T::tBody) : T::ui (T::tSmall);
            if (juce::GlyphArrangement::getStringWidth (font, section.name) + 6.0f <= r.getWidth())
            {
                g.setColour (T::c (drop || here ? T::fgPrimary : T::fgMuted));
                g.setFont (font);
                g.drawText (section.name, getLocalBounds(), juce::Justification::centred, false);
            }
            paintkit::focusRing (g, *this, T::c (T::fgPrimary));
        }
        const SongSection section;
        bool here = false;
    };
    std::shared_ptr<const std::vector<SongSection>> sections;
    double length = 0.0;
    std::vector<std::unique_ptr<Part>> parts;
};

// Screen refreshes for one page. Follows the display while there is one, never faster than
// about 60 a second, and slower when the Mac is busy. Harmless inside a plug-in host: it is
// the host window's own refresh, and nothing here touches the graphics chip.
class FrameClock : private juce::Timer
{
public:
    FrameClock (juce::Component& c, std::function<void (double elapsed)> f)
        : owner (c), onFrame (std::move (f)), vblank (&c, [this] (double t) { refresh (t); }) {}
    void setRunning (bool run) { if (run && ! isTimerRunning()) startTimerHz (30); else if (! run) stopTimer(); running = run; }
    void setCalm (bool c) noexcept { calm = c; }
private:
    void refresh (double t)
    {
        if (! running || ! owner.isShowing()) return;
        heard = juce::Time::getMillisecondCounterHiRes();
        const double since = t - last;
        if (since >= 0.0 && since < (calm ? 1.0 / 15.0 : 1.0 / 80.0)) return;
        last = t;
        onFrame (since);
    }
    void timerCallback() override                             // a display that sends no refreshes
    {
        const double ms = juce::Time::getMillisecondCounterHiRes();
        if (! owner.isShowing() || ms - heard < 200.0) { slow = ms; return; }
        onFrame ((ms - slow) * 0.001); slow = ms;
    }
    juce::Component& owner;
    std::function<void (double)> onFrame;
    bool running = false, calm = false;
    double last = 0.0, heard = 0.0, slow = 0.0;
    juce::VBlankAttachment vblank;
};

// Every page's way back: top left, one size, "<- Board" / "<- Channel".
inline juce::String backLabel (const char* destination)
{
    return juce::String (juce::CharPointer_UTF8 ("\xe2\x86\x90 ")) + destination;
}
inline void placeBack (juce::Component& back, juce::Rectangle<int>& top)
{
    namespace T = stemdeck::tokens;
    back.setBounds (top.removeFromLeft (T::backButtonWidth).withSizeKeepingCentre (T::backButtonWidth, T::backButtonHeight));
    top.removeFromLeft (T::gap10);
}

// Tempo and key: what the track plays at now. Click for the full tool.
class ReadoutButton : public juce::Button
{
public:
    ReadoutButton() : juce::Button ({}) { setWantsKeyboardFocus (true); }
    enum class Tone { plain, unsure, clash };
    void set (const juce::String& v, const juce::String& u, Tone t, const juce::String& spoken)
    {
        if (v != value || u != unit || t != tone) { value = v; unit = u; tone = t; repaint(); }
        if (getTitle() != spoken) { setTitle (spoken); setTooltip (spoken); }
    }
    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        namespace T = stemdeck::tokens;
        // Not the vocal pink this once used: a stem colour means that stem and nothing else.
        // A clash is said with red ink and a red outline on the plain chip: a pale red
        // fill still read as the vocals block beside it.
        auto face = T::c (T::blockOff);
        if (over || down) face = face.darker (down ? 0.10f : 0.04f);
        g.setColour (face);
        g.fillRoundedRectangle (getLocalBounds().toFloat(), T::radiusControl);
        if (tone == Tone::clash)
        {
            g.setColour (T::c (T::dangerInk));
            g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (1.0f), T::radiusControl, 2.0f);
        }
        auto r = getLocalBounds().reduced (T::gap6, 0);
        g.setColour (T::c (tone == Tone::unsure ? T::warn : tone == Tone::clash ? T::dangerInk : T::fgPrimary));
        g.setFont (T::display (16.0f));
        const int w = unit.isEmpty() ? r.getWidth() : (int) std::ceil (juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), value)) + T::gap3;
        g.drawText (value, r.removeFromLeft (juce::jmin (w, r.getWidth())), unit.isEmpty() ? juce::Justification::centred : juce::Justification::centredLeft, false);
        g.setColour (T::c (T::fgMuted));
        g.setFont (T::ui (T::tSmall));
        if (r.getWidth() >= 24) g.drawText (unit, r, juce::Justification::centredLeft, false);
        paintkit::focusRing (g, *this, T::c (T::fgPrimary));
    }
private:
    juce::String value, unit;
    Tone tone = Tone::plain;
};

// Tempo and key in words, shared by the board and the channel page.
inline void showReadouts (ReadoutButton& tempo, ReadoutButton& key, const ChannelView& c)
{
    using Tone = ReadoutButton::Tone;
    const auto who = "Channel " + c.mix.letter;
    const auto unknown = juce::String (juce::CharPointer_UTF8 ("\xe2\x80\x93"));
    juce::String say;
    if (c.bpm <= 1.0) say = who + ": tempo not known yet";
    else
    {
        say = who + " plays at " + juce::String (c.bpm, 1) + " BPM";
        if (std::abs (c.bpm - c.trackBpm) >= 0.05) say << ", the track itself is " << juce::String (c.trackBpm, 1);
        if (c.bpmUnsure) say << ". Not certain: click to check the tempo";
    }
    tempo.set (c.bpm > 1.0 ? juce::String (c.bpm, 1) + (c.bpmUnsure ? "?" : "") : unknown, "BPM",
                   c.bpmUnsure ? Tone::unsure : Tone::plain, say);
    say = c.key.isEmpty() ? who + ": key not known yet" : who + " is in " + c.key;
    if (c.clashesWith.isNotEmpty()) say << ", which clashes with " << c.clashesWith;
    if (c.keyUnsure) say << ". " << (c.keyWhy.isNotEmpty() ? c.keyWhy : juce::String ("Not certain. Click to pick the key on the wheel."));
    key.set (c.key.isEmpty() ? unknown : c.key + (c.keyUnsure ? "?" : ""), {},
                 c.clashesWith.isNotEmpty() ? Tone::clash : c.keyUnsure ? Tone::unsure : Tone::plain, say);
}

// One square per beat of the bar, the current one filled, and the bar number.
class BeatCounter : public juce::Component
{
public:
    BeatCounter() { setInterceptsMouseClicks (false, false); }
    void set (const BeatNow& n, int beatsPerBar, bool gridExists)
    {
        if (n.known == now.known && n.inBar == now.inBar && n.bar == now.bar && beatsPerBar == meter && gridExists == hasGrid) return;
        now = n; meter = juce::jlimit (1, 12, beatsPerBar); hasGrid = gridExists;
        repaint();
    }
    const BeatNow& get() const noexcept { return now; }
    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        auto r = getLocalBounds();
        g.setFont (T::ui (T::tSmall));
        if (! hasGrid)
        {
            g.setColour (T::c (T::fgMuted));
            g.drawText ("No beats found", r, juce::Justification::centredRight, true);
            return;
        }
        const int side = 10, gap = 4, squares = meter * (side + gap) - gap;
        auto text = r.withTrimmedRight (squares + T::gap6);
        auto box = juce::Rectangle<int> (r.getRight() - squares, r.getCentreY() - side / 2, side, side);
        for (int i = 0; i < meter; ++i, box.translate (side + gap, 0))
        {
            const bool lit = now.known && i == now.inBar;
            g.setColour (T::c (lit ? (i == 0 ? T::meterHot : T::fgPrimary) : T::bgWell2));
            g.fillRect (lit ? box.expanded (1) : box);
        }
        if (now.known && text.getWidth() >= 44)
        {
            g.setColour (T::c (T::fgMuted));
            g.drawText (now.bar > 0 ? "Bar " + juce::String (now.bar) : juce::String ("Pickup"), text, juce::Justification::centredRight, true);
        }
    }
private:
    BeatNow now;
    int meter = 4;
    bool hasGrid = false;
};

// The blend between two channels, with what their beats are doing written above it.
class CrossfadeSlider : public juce::Slider
{
public:
    CrossfadeSlider()
    {
        setSliderStyle (juce::Slider::LinearHorizontal);
        setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        setRange (0.0, 1.0, 0.0);
        setDoubleClickReturnValue (true, 0.5);
        setWantsKeyboardFocus (true);
        setScrollWheelEnabled (false);
        setSliderSnapsToMousePosition (false);   // grabbing it must not jump the mix
        setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
        setTooltip ("Drag to blend from one channel to the other. Double-click for the middle.");
        setComponentID ("crossfade");
    }
    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        auto r = getLocalBounds().toFloat();
        const float w = 14.0f, x = w * 0.5f + (r.getWidth() - w) * (float) getValue(), cy = r.getCentreY();
        g.setColour (T::c (T::barControl));
        g.fillRoundedRectangle (r.withSizeKeepingCentre (r.getWidth(), 8.0f), 4.0f);
        g.setColour (T::c (T::barTextDim));
        g.fillRect (juce::Rectangle<float> (2.0f, 14.0f).withCentre ({ r.getCentreX(), cy }));
        g.setColour (T::c (T::barText));
        g.fillRoundedRectangle (juce::Rectangle<float> (w, juce::jmin (24.0f, r.getHeight())).withCentre ({ x, cy }), 3.0f);
        paintkit::focusRing (g, *this, T::c (T::barText));
    }
};

// Above the crossfader: how the two sides line up, and, when they do not, the
// button that fixes it. Plain words otherwise, so it never invites a useless click.
class LineUpButton : public juce::Button
{
public:
    LineUpButton() : juce::Button ("Line up") { setWantsKeyboardFocus (true); }
    void set (const BeatMatch& m, const juce::String& moves)
    {
        if (m.text == match.text && m.state == match.state && moves == letter) return;
        match = m; letter = moves;
        const bool off = match.state == BeatMatch::State::off;
        setEnabled (off);
        setTitle (off ? match.text + ". Line up " + letter : match.text.isEmpty() ? juce::String ("Crossfade") : match.text);
        // Unsteady: no button, but say why, since the short label drops the second half.
        setTooltip (off ? match.text + ". Press to move " + letter + " onto the other channel's beat and bar."
                    : match.state == BeatMatch::State::unsteady
                        ? match.text.upToFirstOccurrenceOf (",", false, false) + ", so sync holds it at one tempo. Line up cannot fix that."
                        : match.text);
        repaint();
    }
    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        namespace T = stemdeck::tokens;
        const bool off = match.state == BeatMatch::State::off;
        if (off)
        {
            g.setColour (T::c (T::barControl).interpolatedWith (T::c (T::barText), down ? 0.25f : over ? 0.12f : 0.0f));
            g.fillRoundedRectangle (getLocalBounds().toFloat(), T::radiusControl);
        }
        g.setFont (T::ui (T::tSmall, off));
        g.setColour (T::c (off || match.state == BeatMatch::State::good ? T::barText : T::barTextDim));
        const auto action = "Line up " + letter;
        const auto full = action + ": " + match.text;
        const auto r = getLocalBounds().reduced (T::gap3, 0);
        const bool room = juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), full) <= (float) r.getWidth();
        // A sentence too long for the cell keeps its first clause whole, not "...".
        auto said = match.text.isEmpty() ? juce::String ("Crossfade") : match.text;
        if (juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), said) > (float) r.getWidth() && said.contains (","))
            said = said.upToFirstOccurrenceOf (",", false, false);
        if (off && ! room)
        {
            // Too narrow for one line (about 96 px at 1280): the action, and the reason
            // under it in the caption size, so the why is never only in the tooltip.
            auto lines = r.withSizeKeepingCentre (r.getWidth(), juce::jmin (r.getHeight(), 26));
            g.drawText (action, lines.removeFromTop (14), juce::Justification::centred, true);
            g.setFont (T::ui (T::tCaption));
            g.setColour (T::c (T::barTextDim));
            g.drawFittedText (match.text, lines, juce::Justification::centred, 1, 0.8f);
        }
        else
            g.drawText (off ? full : said, r, juce::Justification::centred, true);
        paintkit::focusRing (g, *this, T::c (T::barText));
    }
private:
    BeatMatch match;
    juce::String letter;
};

// One tap to put the quieter channel in a key that sits with the other one. Disabled,
// with the reason as its name, when the keys already sit together or are not known.
class MatchKeyButton : public juce::Button
{
public:
    MatchKeyButton() : juce::Button ("Match key") { setWantsKeyboardFocus (true); setComponentID ("match-key"); }
    void set (const Crossfade::Keys& k)
    {
        if (k.can == keys.can && k.title == keys.title) return;
        keys = k;
        setEnabled (keys.can);
        setTitle (keys.title.isNotEmpty() ? keys.title : juce::String ("Match key"));
        setTooltip (keys.title);
        repaint();
    }
    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        namespace T = stemdeck::tokens;
        if (keys.can)
        {
            g.setColour (T::c (T::barControl).interpolatedWith (T::c (T::barText), down ? 0.25f : over ? 0.12f : 0.0f));
            g.fillRoundedRectangle (getLocalBounds().toFloat(), T::radiusControl);
        }
        // "Keys match" is a reading, like "Beats line up" beside it. Otherwise a button
        // that cannot act is outlined like every other bar button that is off, so it does
        // not read as a label for the crossfader's end.
        const bool matched = ! keys.can && keys.title.startsWith ("Keys already");
        if (! keys.can && ! matched)
        {
            g.setColour (T::c (T::barControl));
            g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (0.5f), T::radiusControl, 1.0f);
        }
        g.setFont (T::ui (T::tSmall, keys.can));
        g.setColour (T::c (keys.can || matched ? T::barText : T::barTextDim));
        g.drawText (matched ? juce::String ("Keys match") : juce::String ("Match key"),
                    getLocalBounds().reduced (T::gap3, 0), juce::Justification::centred, true);
        paintkit::focusRing (g, *this, T::c (T::barText));
    }
private:
    Crossfade::Keys keys { true, {} };
};

// Bipolar filter on the action bar: centre is open, left darkens, right thins.
class FilterBar : public juce::Slider
{
public:
    FilterBar()
    {
        setSliderStyle (juce::Slider::LinearHorizontal);
        setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        setRange (0.0, 1.0, 0.0);
        setDoubleClickReturnValue (true, 0.5);
        setWantsKeyboardFocus (true);
        setScrollWheelEnabled (false);
        setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
        setTooltip ("Drag left to keep only the lows, right to keep only the highs. Double-click to open it.");
    }
    void setCaption (const juce::String& c) { if (caption != c) { caption = c; setTitle (c); repaint(); } }
    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        const auto r = getLocalBounds().toFloat();
        // Disabled reads like every other bar button that is off: an outline, muted words.
        if (! isEnabled())
        {
            g.setColour (T::c (T::barControl));
            g.drawRoundedRectangle (r.reduced (0.5f), T::radiusControl, 1.0f);
            g.setColour (T::c (T::barTextDim));
            g.setFont (T::display (14.0f));
            g.drawFittedText (caption, getLocalBounds().reduced (T::gap6, 0), juce::Justification::centred, 1);
            return;
        }
        g.setColour (T::c (T::barControl));
        g.fillRoundedRectangle (r, T::radiusControl);
        const float cx = r.getCentreX(), x = r.getX() + r.getWidth() * (float) getValue();
        const bool open = std::abs (getValue() - 0.5) < 0.01;
        if (! open)
        {
            juce::Path clip; clip.addRoundedRectangle (r, T::radiusControl);
            juce::Graphics::ScopedSaveState save (g);
            g.reduceClipRegion (clip);
            g.setColour (T::c (T::blockInk).withAlpha (0.14f));
            g.fillRect (juce::Rectangle<float>::leftTopRightBottom (juce::jmin (cx, x), r.getY(), juce::jmax (cx, x), r.getBottom()));
        }
        g.setColour (T::c (T::barText));
        g.fillRect (x - 1.5f, r.getBottom() - 12.0f, 3.0f, 8.0f);
        g.setFont (T::display (14.0f));
        g.drawFittedText (open ? caption : caption + (getValue() < 0.5 ? " lows" : " highs"),
                          getLocalBounds().reduced (T::gap6, 0).withTrimmedBottom (T::gap6), juce::Justification::centred, 1);
        paintkit::focusRing (g, *this, T::c (T::barText));
    }
private:
    juce::String caption { "Filter" };
};

class BlocksPerformView : public juce::Component,
                          public juce::FileDragAndDropTarget
{
public:
    struct Callbacks
    {
        std::function<void (int channel)>                      onSelect, onTogglePlay, onMore;
        std::function<void (int channel, int stem, bool solo)> onSwitchStem;
        std::function<void (int channel, float norm)>          onLevel, onSeek;
        std::function<void (int channel, const juce::File&)>   onDropFile;   // channel -1 = a new one
        std::function<void()>                                  onAddChannel, onOpenMaster;
        std::function<void (int a, int b)>                     onSwapStems;
        std::function<void (float norm)>                       onFilter;
        std::function<void()>                                  onToggleLoop, onToggleEcho;
        std::function<void (int channel)>                      onTempo, onKey;
        std::function<bool (int channel)>                      onApplyGrid;       // false = refused
        std::function<void (float norm)>                       onCrossfade;
        std::function<void (bool right)>                       onPickCrossfade;   // which channel is on that end
        std::function<void()>                                  onLineUp, onMatchKey;
        std::function<BeatNow (int channel)>                   readBeat;          // polled faster than the model
        std::function<double (int channel)>                    readPosition;      // these three too: every frame
        std::function<std::array<float, 2> (int channel)>      readMeter;
        std::function<std::array<float, 2>()>                  readMaster;
        std::function<void (int channel, double seconds)>      onMove;            // the zoomed waveform, let go
        std::function<void (int channel, int section)>         onSection;
    } callbacks;

    BlocksPerformView()
    {
        setComponentID ("blocks-perform");
        setTitle ("Perform");
        setOpaque (true);
        addChildComponent (wave);
        wave.callbacks.readPosition = [this] (int c) { return callbacks.readPosition ? callbacks.readPosition (c) : 0.0; };
        wave.callbacks.onMove   = [this] (int c, double s) { if (callbacks.onMove) callbacks.onMove (c, s); };
        wave.callbacks.onSelect = [this] (int c) { if (callbacks.onSelect) callbacks.onSelect (c); };
        for (auto* b : { &swap, &loop, &echo, &master }) addAndMakeVisible (*b);
        addAndMakeVisible (filter);
        swap.setTooltip ("Exchange which stems the two channels are playing");
        loop.setTooltip ("Repeat the next 8 beats until you press it again");
        echo.setTooltip ("Add echo to the selected channel");
        master.setTooltip ("Open the master output controls");
        swap.onClick   = [this] { const auto p = currentSwap(); if (p.first >= 0 && callbacks.onSwapStems) callbacks.onSwapStems (p.first, p.second); };
        loop.onClick   = [this] { if (callbacks.onToggleLoop) callbacks.onToggleLoop(); };
        echo.onClick   = [this] { if (callbacks.onToggleEcho) callbacks.onToggleEcho(); };
        master.onClick = [this] { if (callbacks.onOpenMaster) callbacks.onOpenMaster(); };
        filter.onValueChange = [this] { if (callbacks.onFilter) callbacks.onFilter ((float) filter.getValue()); };
        for (auto* b : { &crossLeft, &crossRight }) addAndMakeVisible (*b);
        addAndMakeVisible (cross);
        cross.setTitle ("Crossfader");
        crossLeft.setTooltip ("Choose the channel on the left of the crossfader");
        crossRight.setTooltip ("Choose the channel on the right of the crossfader");
        crossLeft.onClick  = [this] { if (callbacks.onPickCrossfade) callbacks.onPickCrossfade (false); };
        crossRight.onClick = [this] { if (callbacks.onPickCrossfade) callbacks.onPickCrossfade (true); };
        cross.onValueChange = [this] { if (callbacks.onCrossfade) callbacks.onCrossfade ((float) cross.getValue()); };
        addAndMakeVisible (lineUp);
        lineUp.setComponentID ("line-up");
        lineUp.onClick = [this] { if (callbacks.onLineUp) callbacks.onLineUp(); };
        addAndMakeVisible (matchKey);
        matchKey.onClick = [this] { if (callbacks.onMatchKey) callbacks.onMatchKey(); };
        addAndMakeVisible (addColumn);
        addColumn.onClick = [this] { if (callbacks.onAddChannel) callbacks.onAddChannel(); };
    }

    void setModel (Model m)
    {
        bool rebuilt = m.channels.size() != columns.size();
        for (size_t i = 0; ! rebuilt && i < columns.size(); ++i)
            rebuilt = columns[i]->id != m.channels[i].id || columns[i]->isTrack != m.channels[i].mix.isTrack
                   || columns[i]->loaded != m.channels[i].mix.loaded;
        const bool selectionMoved = m.selected != model.selected;
        model = std::move (m);
        if (rebuilt) rebuildColumns();
        const bool hadWave = wave.anyLane();
        wave.setLanes (waveLanes());
        if (rebuilt || selectionMoved || hadWave != wave.anyLane()) { scrollToSelected(); resized(); repaint(); }
        pushState();
    }
    const Model& getModel() const noexcept { return model; }
    void setStemPeaks (int channel, int stem, std::vector<float> peaks)
    {
        if (juce::isPositiveAndBelow (channel, (int) columns.size()) && juce::isPositiveAndBelow (stem, kNumStems)
            && columns[(size_t) channel]->stems[(size_t) stem] != nullptr)
            columns[(size_t) channel]->stems[(size_t) stem]->setPeaks (std::move (peaks));
    }
    StemBlock* stemBlock (int channel, int stem) const
    {
        return juce::isPositiveAndBelow (channel, (int) columns.size()) && juce::isPositiveAndBelow (stem, kNumStems)
            ? columns[(size_t) channel]->stems[(size_t) stem].get() : nullptr;
    }

    BlocksWaveView& zoomedWave() noexcept { return wave; }
    PositionStrip* positionStrip (int channel) const
    { return juce::isPositiveAndBelow (channel, (int) columns.size()) ? &columns[(size_t) channel]->position : nullptr; }
    LevelBar* levelBar (int channel) const
    { return juce::isPositiveAndBelow (channel, (int) columns.size()) ? &columns[(size_t) channel]->level : nullptr; }
    juce::Slider& crossfader() noexcept { return cross; }
    juce::Button& lineUpButton() noexcept { return lineUp; }
    juce::Button& matchKeyButton() noexcept { return matchKey; }
    juce::Button& crossfadeEnd (bool right) noexcept { return right ? crossRight : crossLeft; }
    juce::Button* gridChip (int channel) const
    { return juce::isPositiveAndBelow (channel, (int) columns.size()) ? &columns[(size_t) channel]->grid : nullptr; }
    const MixSentence& barSentence() const noexcept { return sentence; }
    // Say what an action just did, in the bar, for a few seconds (shown at the next model).
    void tell (MixSentence said) { notice = std::move (said); noticeUntil = juce::Time::getMillisecondCounter() + 5000; }
    struct Readouts { ReadoutButton* tempo = nullptr; ReadoutButton* key = nullptr; BeatCounter* beats = nullptr; };
    Readouts readouts (int channel) const
    {
        if (! juce::isPositiveAndBelow (channel, (int) columns.size())) return {};
        auto& c = *columns[(size_t) channel];
        return { &c.tempo, &c.key, &c.beats };
    }

    static constexpr int kMinColumn = 150, kMaxColumn = 420, kAddMin = 64;

    void resized() override
    {
        namespace T = stemdeck::tokens;
        namespace L = stemdeck::layout;
        const bool compact = getHeight() < 600;
        auto area = getLocalBounds();
        barBounds = area.removeFromBottom (compact ? 76 : 104);
        layoutBar (compact);

        auto board = area.reduced (kMargin, 0).withTrimmedTop (T::gap5).withTrimmedBottom (kColumnGap);
        const auto parts = L::rows (board, { L::Item::fixed (wave.anyLane() ? juce::jlimit (62, 108, getHeight() / 9) : 0, 2, wave.anyLane() ? T::gap10 : 0),
                                             L::Item::flexible (260, 260, 1.0f, 9, 0) });
        wave.setVisible (! parts[0].isEmpty()); wave.setBounds (parts[0]);
        board = parts[1];
        const int n = (int) columns.size();
        // Columns share the width up to a cap; the empty "drop a track" slot takes
        // the rest. When there are too many to fit, the row scrolls sideways.
        visibleColumns = n;
        int width = 0;
        if (n > 0)
        {
            const int usable = board.getWidth() - kAddMin - kColumnGap * n;
            visibleColumns = juce::jlimit (1, n, (usable + kColumnGap) / (kMinColumn + kColumnGap));
            // An empty slot as wide as a channel while there is room for one.
            const int slots = juce::jmax (visibleColumns + 1, 3);
            width = juce::jlimit (kMinColumn, kMaxColumn, (board.getWidth() - kColumnGap * (slots - 1)) / slots);
            if ((width + kColumnGap) * visibleColumns + kAddMin > board.getWidth())
                width = (board.getWidth() - kAddMin) / visibleColumns - kColumnGap;
        }
        firstColumn = juce::jlimit (0, juce::jmax (0, n - visibleColumns), firstColumn);
        for (int i = 0; i < n; ++i)
        {
            const bool shown = i >= firstColumn && i < firstColumn + visibleColumns;
            auto r = shown ? board.removeFromLeft (width) : juce::Rectangle<int>();
            if (shown) board.removeFromLeft (kColumnGap);
            columns[(size_t) i]->layout (r, compact);
        }
        addColumn.setBounds (board.withTrimmedTop (n > 0 ? (compact ? 46 : 58) : 0));
    }

    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        g.fillAll (T::c (T::bgApp));
        for (int i = 0; i < (int) columns.size(); ++i)
        {
            const auto& col = *columns[(size_t) i];
            if (col.header.isEmpty() || ! g.clipRegionIntersects (col.isTrack ? col.header : col.header.getUnion (col.sourcePanel))) continue;
            const auto& c = model.channels[(size_t) i];
            auto h = col.header;
            const bool selected = i == model.selected;
            g.setFont (T::display ((float) h.getHeight() * 1.05f));
            const auto letterW = juce::jmin (h.getWidth() / 3, 8 + (int) std::ceil (
                juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), c.mix.letter)));
            auto letter = h.removeFromLeft (letterW);
            g.setColour (T::c (c.mix.heard() || selected ? T::fgPrimary : T::fgFaint));
            g.drawText (c.mix.letter, letter, juce::Justification::centredLeft, false);
            if (selected && columns.size() > 1)
                g.fillRoundedRectangle (letter.withTrimmedRight (T::gap6).toFloat().withTop ((float) letter.getBottom() - 4.0f), 2.0f);
            h.removeFromRight (col.playWidth);
            h.removeFromLeft (T::gap3);
            auto top = h.removeFromTop (h.getHeight() / 2);
            g.setColour (T::c (T::fgPrimary));
            g.setFont (T::display (17.0f));
            g.drawText (c.title, top.withTrimmedBottom (-2), juce::Justification::bottomLeft, true);
            g.setColour (T::c (T::fgMuted));
            g.setFont (T::ui (T::tBody));
            g.drawText (c.stateLine, h.withTrimmedTop (2), juce::Justification::topLeft, true);
            if (! c.mix.isTrack && ! col.sourcePanel.isEmpty())
            {
                const auto r = col.sourcePanel.toFloat();
                g.setColour (T::c (T::blockOff));
                g.fillRoundedRectangle (r, T::radiusControl);
                g.setColour (T::c (T::fgMuted));
                const float lit = r.getHeight() * juce::jlimit (0.0f, 1.0f, c.meter);
                if (lit > 2.0f) g.fillRoundedRectangle (r.withTop (r.getBottom() - lit), T::radiusControl);
                g.setColour (T::c (T::fgPrimary));
                g.setFont (T::display (15.0f));
                g.drawText (c.meter > 0.01f ? "Live" : "Waiting for sound", col.sourcePanel.reduced (T::gap10, T::gap7),
                            juce::Justification::topLeft, true);
            }
        }
        if (firstColumn > 0 || firstColumn + visibleColumns < (int) columns.size())
        {
            g.setColour (T::c (T::fgMuted));
            g.setFont (T::ui (T::tSmall));
            g.drawText ("Channels " + juce::String (firstColumn + 1) + " to " + juce::String (firstColumn + visibleColumns)
                            + " of " + juce::String ((int) columns.size()) + ". Scroll sideways for more.",
                        getLocalBounds().withTop (barBounds.getY() - kColumnGap).withHeight (kColumnGap).reduced (kMargin, 0),
                        juce::Justification::centredLeft, true);
        }

        if (! g.clipRegionIntersects (barBounds)) return;
        g.setColour (T::c (T::barFace));
        g.fillRect (barBounds);
        if (g.clipRegionIntersects (sentenceBounds)) paintSentence (g);
        paintMaster (g);
    }

    void paintSentence (juce::Graphics& g) const
    {
        namespace T = stemdeck::tokens;
        auto words = sentenceBounds;
        g.setColour (T::c (T::barText));
        g.setFont (T::display (18.0f));
        const bool tall = words.getHeight() >= 62;          // room for two lines of detail
        g.drawFittedText (sentence.headline, words.removeFromTop (tall ? words.getHeight() * 2 / 5 : words.getHeight() / 2).withTrimmedBottom (-1), juce::Justification::bottomLeft, 1, 0.8f);
        g.setColour (T::c (sentence.clash ? T::barWarn : T::barTextDim));
        g.setFont (T::ui (T::tBody));
        g.drawFittedText (sentence.detail, words.withTrimmedTop (3), juce::Justification::topLeft, tall ? 2 : 1, 1.0f);

    }
    void paintMaster (juce::Graphics& g) const
    {
        namespace T = stemdeck::tokens;
        if (meterBounds.isEmpty()) return;
        for (int ch = 0; ch < 2; ++ch)
        {
            const auto row = meterBounds.toFloat().withHeight (10.0f).translated (0.0f, ch == 0 ? 0.0f : 15.0f);
            const float db = juce::Decibels::gainToDecibels (masterPeak[(size_t) ch], -60.0f);
            g.setColour (T::c (T::barControl));
            g.fillRect (row);
            g.setColour (T::c (db > -0.3f ? T::barMeterHot : T::barMeter));
            g.fillRect (row.withWidth (row.getWidth() * juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f)));
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        for (int i = 0; i < (int) columns.size(); ++i)
            if (columns[(size_t) i]->bounds.contains (e.getPosition()) && callbacks.onSelect) { callbacks.onSelect (i); return; }
    }
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w) override
    {
        if (visibleColumns >= (int) columns.size()) return;
        wheel += std::abs (w.deltaX) > std::abs (w.deltaY) ? -w.deltaX : -w.deltaY;
        if (std::abs (wheel) < 0.15f) return;
        firstColumn += wheel > 0.0f ? 1 : -1; wheel = 0.0f;
        resized(); repaint();
    }
    bool isInterestedInFileDrag (const juce::StringArray& files) override
    {
        for (const auto& f : files) if (isAudio (f)) return true;
        return false;
    }
    void filesDropped (const juce::StringArray& files, int x, int y) override
    {
        int target = -1;
        for (int i = 0; i < (int) columns.size(); ++i)
            if (model.channels[(size_t) i].mix.isTrack && columns[(size_t) i]->bounds.contains (x, y)) target = i;
        for (const auto& f : files)
            if (isAudio (f)) { if (callbacks.onDropFile) callbacks.onDropFile (target, juce::File (f)); return; }
    }

private:
    static constexpr int kMargin = 24, kColumnGap = 24;

    // The open slot: always present, so adding a track never needs a menu.
    class AddSlot : public juce::Button
    {
    public:
        AddSlot() : juce::Button ("Add a channel") { setTitle ("Add a channel"); setWantsKeyboardFocus (true); }
        void paintButton (juce::Graphics& g, bool over, bool down) override
        {
            namespace T = stemdeck::tokens;
            const auto r = getLocalBounds().toFloat().reduced (1.5f);
            if (over || down) { g.setColour (T::c (down ? T::blockOff : T::bgPanel)); g.fillRoundedRectangle (r, T::radiusControl); }
            juce::Path outline; outline.addRoundedRectangle (r, T::radiusControl);
            juce::Path dashed; const float dashes[] { 8.0f, 5.0f };
            juce::PathStrokeType (2.0f).createDashedStroke (dashed, outline, dashes, 2);
            g.setColour (T::c (over ? T::fgPrimary : T::fgFaint));
            g.fillPath (dashed);
            g.setColour (T::c (T::fgPrimary));
            if (getWidth() < 130)
            {
                const auto c = r.getCentre();
                g.fillRect (juce::Rectangle<float> (22.0f, 3.0f).withCentre (c));
                g.fillRect (juce::Rectangle<float> (3.0f, 22.0f).withCentre (c));
            }
            else
            {
                auto text = getLocalBounds().withSizeKeepingCentre (getWidth() - 2 * T::gap10, 58);
                g.setFont (T::display (20.0f));
                g.drawFittedText ("Drop a track here", text.removeFromTop (30), juce::Justification::centred, 1);
                g.setColour (T::c (T::fgMuted));
                g.setFont (T::ui (T::tBody));
                g.drawFittedText ("or click to choose a song, a mic or an instrument", text, juce::Justification::centredTop, 1);
            }
            paintkit::focusRing (g, *this, T::c (T::fgPrimary));
        }
    };

    struct Column
    {
        juce::int64 id = -1;
        bool isTrack = true, loaded = false;
        juce::Rectangle<int> bounds, header, sourcePanel;
        int playWidth = 0;
        BlockButton play { "Play", BlockButton::Style::play };
        BlockButton more { "More", BlockButton::Style::control };
        std::array<std::unique_ptr<StemBlock>, kNumStems> stems;
        PositionStrip position;
        LevelBar level;
        ReadoutButton tempo, key;
        BeatCounter beats;
        BlockButton grid { "New grid", BlockButton::Style::toggle };
        bool gridShown = false, compactLayout = false;

        void layout (juce::Rectangle<int> r, bool compact)
        {
            compactLayout = compact;
            namespace T = stemdeck::tokens;
            namespace L = stemdeck::layout;
            bounds = r;
            enum { head, info, pos, b0, b1, b2, b3, lvl, count };
            const bool tracks = isTrack;
            const int blockMin = 30;
            const std::vector<L::Item> spec {
                L::Item::fixed (compact ? 40 : 52, 10, T::gap5),
                L::Item::fixed (tracks ? (compact ? 24 : 28) : 0, 8, tracks ? T::gap5 : 0),
                L::Item::fixed (tracks ? 18 : 0, 3, tracks ? T::gap5 : 0),
                L::Item::flexible (blockMin, blockMin, 1.0f, 9, T::gap6),
                L::Item::flexible (tracks ? blockMin : 0, tracks ? blockMin : 0, tracks ? 1.0f : 0.0f, 9, tracks ? T::gap6 : 0),
                L::Item::flexible (tracks ? blockMin : 0, tracks ? blockMin : 0, tracks ? 1.0f : 0.0f, 9, tracks ? T::gap6 : 0),
                L::Item::flexible (tracks ? blockMin : 0, tracks ? blockMin : 0, tracks ? 1.0f : 0.0f, 9, tracks ? T::gap6 : 0),
                L::Item::fixed (compact ? 40 : 52, 10, 0) };
            static_assert (count == 8);
            const auto rows = L::rows (r, spec);
            header = rows[head];
            playWidth = isTrack && ! header.isEmpty() ? header.getHeight() + T::gap6 : 0;
            auto place = [] (juce::Component& c, juce::Rectangle<int> b) { c.setVisible (! b.isEmpty()); c.setBounds (b); };
            place (play, isTrack && ! header.isEmpty() ? header.withLeft (header.getRight() - header.getHeight()) : juce::Rectangle<int>());
            place (position, isTrack ? rows[pos] : juce::Rectangle<int>());
            // The grid chip only takes room while a new grid waits; the beat counter yields to it.
            const int gridW = gridShown ? 84 : 0;
            const std::vector<L::Item> facts {
                L::Item::flexible (64, 96, 0.0f, 9, T::gap5),
                L::Item::flexible (44, 52, 0.0f, 8, T::gap5),
                L::Item::flexible (gridShown ? 32 : 0, 56, 1.0f, 6, gridShown ? T::gap5 : 0),
                L::Item::flexible (gridW, gridW, 0.0f, 7, 0) };
            const auto cells = L::columns (isTrack ? rows[info] : juce::Rectangle<int>(), facts);
            place (tempo, cells[0]); place (key, cells[1]); place (beats, cells[2]);
            place (grid, gridShown ? cells[3] : juce::Rectangle<int>());
            for (int s = 0; s < kNumStems; ++s)
                if (stems[(size_t) s] != nullptr) place (*stems[(size_t) s], rows[(size_t) (b0 + s)]);
            sourcePanel = isTrack ? juce::Rectangle<int>() : rows[b0];
            auto foot = rows[lvl];
            place (more, foot.isEmpty() ? foot : foot.removeFromRight (juce::jmin (64, foot.getWidth() / 3)));
            foot.removeFromRight (T::gap6);
            place (level, foot);
        }
    };

    void rebuildColumns()
    {
        columns.clear();
        for (int i = 0; i < (int) model.channels.size(); ++i)
        {
            auto col = std::make_unique<Column>();
            const auto& c = model.channels[(size_t) i];
            col->id = c.id; col->isTrack = c.mix.isTrack; col->loaded = c.mix.loaded;
            auto* raw = col.get();
            for (auto* comp : { (juce::Component*) &raw->play, (juce::Component*) &raw->more,
                                (juce::Component*) &raw->position, (juce::Component*) &raw->level,
                                (juce::Component*) &raw->tempo, (juce::Component*) &raw->key, (juce::Component*) &raw->beats }) addAndMakeVisible (*comp);
            addChildComponent (raw->grid);
            raw->grid.setComponentID ("new-grid");
            raw->grid.onClick = [this, i] { applyGrid (i); };
            raw->play.onClick = [this, i] { if (callbacks.onTogglePlay) callbacks.onTogglePlay (i); };
            raw->more.onClick = [this, i] { if (callbacks.onMore) callbacks.onMore (i); };
            raw->tempo.onClick = [this, i] { if (callbacks.onTempo) callbacks.onTempo (i); };
            raw->key.onClick = [this, i] { if (callbacks.onKey) callbacks.onKey (i); };
            raw->more.setTooltip ("EQ, cues, loops, pitch, effects and stem levels for this channel");
            raw->position.onSeek = [this, i] (float n) { if (callbacks.onSeek) callbacks.onSeek (i, n); };
            raw->position.onSection = [this, i] (int section) { if (callbacks.onSection) callbacks.onSection (i, section); };
            raw->level.onValueChange = [this, i, raw] { if (callbacks.onLevel) callbacks.onLevel (i, (float) raw->level.getValue()); };
            if (c.mix.isTrack)
                for (int s = 0; s < kNumStems; ++s)
                {
                    raw->stems[(size_t) s] = std::make_unique<StemBlock> (s);
                    raw->stems[(size_t) s]->onSwitch = [this, i, s] (bool solo) { if (callbacks.onSwitchStem) callbacks.onSwitchStem (i, s, solo); };
                    addAndMakeVisible (*raw->stems[(size_t) s]);
                }
            columns.push_back (std::move (col));
        }
        if (onColumnsRebuilt) onColumnsRebuilt();
    }

    void pushState()
    {
        std::vector<ChannelMix> mixes;
        for (int i = 0; i < (int) columns.size(); ++i)
        {
            auto& col = *columns[(size_t) i];
            const auto& c = model.channels[(size_t) i];
            mixes.push_back (c.mix);
            col.play.setOn (c.mix.playing);
            col.play.setEnabled (c.canPlay);
            col.play.setTitle ((c.mix.playing ? "Pause channel " : "Play channel ") + c.mix.letter);
            col.more.setTitle ("More controls for channel " + c.mix.letter);
            col.level.setTitle ("Level, channel " + c.mix.letter);
            if (! col.level.isMouseButtonDown()) col.level.setValue (c.levelNorm, juce::dontSendNotification);
            col.level.setReadout (c.levelText);
            col.position.set (c.positionSeconds, c.totalSeconds);
            col.position.setSections (c.sections);
            if (c.mix.isTrack) showReadouts (col.tempo, col.key, c);
            showGridChip (col, c);
            const float head = c.totalSeconds > 0.0 ? (float) (c.positionSeconds / c.totalSeconds) : 0.0f;
            for (int s = 0; s < kNumStems; ++s)
                if (auto* b = col.stems[(size_t) s].get())
                {
                    b->setStemState (c.mix.on[(size_t) s], c.soloed[(size_t) s], c.separated, c.mix.letter);
                    b->setPlayheadNorm (head);
                    b->setEnabled (c.mix.loaded);
                }
        }
        frames.setRunning (isVisible());
        frames.setCalm (model.calm);
        if (! isShowing()) step (0.0);           // off screen nothing refreshes; stay correct anyway

        const auto& x = model.crossfade;
        if (! cross.isMouseButtonDown()) cross.setValue (x.value, juce::dontSendNotification);
        lineUp.set (x.match, x.moveRight ? x.right : x.left);
        matchKey.set (x.keys);
        for (auto* b : { &crossLeft, &crossRight })
        {
            const bool right = b == &crossRight;
            const auto letter = right ? x.right : x.left;
            // The slot's letter is shown only when a track channel holds it: a board of mic
            // and instrument channels (B, C) used to show ends A and B. Display only; the
            // fader and its slots are unchanged.
            const bool held = std::any_of (model.channels.begin(), model.channels.end(),
                                           [&] (const auto& c) { return c.mix.isTrack && c.mix.letter == letter; });
            const auto shown = held ? letter : juce::String (juce::CharPointer_UTF8 ("\xe2\x80\x93"));
            if (b->getButtonText() != shown) b->setButtonText (shown);
            b->setMuted (! held);
            const auto side = juce::String (right ? "Right" : "Left");
            b->setTitle (held ? side + " of the crossfader, channel " + letter : side + " of the crossfader, no track yet");
            const auto tip = held ? "Choose the channel on the " + side.toLowerCase() + " of the crossfader"
                                  : juce::String ("No track on this side yet. Click to choose a channel.");
            if (b->getTooltip() != tip) b->setTooltip (tip);
        }
        // Header words and the action bar repaint only when what they say changes.
        juce::String signature;
        for (const auto& c : model.channels)
            signature << c.title << '|' << c.stateLine << '|' << (int) c.mix.heard() << '|' << (c.mix.isTrack ? 0 : (int) (c.meter * 50.0f)) << ';';
        if (signature != headerSignature)
        {
            headerSignature = signature;
            for (const auto& col : columns) { repaint (col->header); if (! col->isTrack) repaint (col->sourcePanel); }
        }
        auto next = describeMix (mixes);
        if (notice.headline.isNotEmpty())
        {
            if (juce::Time::getMillisecondCounter() < noticeUntil) next = notice;
            else notice = {};
        }
        if (next.headline != sentence.headline || next.detail != sentence.detail) { sentence = next; repaint (barBounds); }

        const bool target = juce::isPositiveAndBelow (model.selected, (int) mixes.size())
                         && mixes[(size_t) model.selected].isTrack && mixes[(size_t) model.selected].loaded;
        const auto letter = target ? " " + mixes[(size_t) model.selected].letter : juce::String();
        auto name = [] (juce::Button& b, const juce::String& t) { if (b.getButtonText() != t) { b.setButtonText (t); b.setTitle (t); } };
        name (loop, "Loop 8" + letter);
        name (echo, "Echo" + letter);
        filter.setCaption ("Filter" + letter);
        loop.setEnabled (target); echo.setEnabled (target); filter.setEnabled (target);
        loop.setOn (model.loopOn && target); echo.setOn (model.echoOn && target);
        if (! filter.isMouseButtonDown()) filter.setValue (target ? model.filterNorm : 0.5, juce::dontSendNotification);
        const auto pair = swapPair (mixes, model.selected);
        swap.setEnabled (pair.first >= 0);
        if (pair.first >= 0)
        {
            // Named in the order the user sees them: the crossfader's left end first, or
            // alphabetically. It used to follow the selection, so it read "Swap B and A".
            auto one = mixes[(size_t) pair.first].letter, two = mixes[(size_t) pair.second].letter;
            const bool reversed = (one == model.crossfade.right && two == model.crossfade.left)
                               || (! (one == model.crossfade.left && two == model.crossfade.right) && two < one);
            if (reversed) std::swap (one, two);
            name (swap, "Swap " + one + " and " + two);
        }
        else name (swap, "Swap all stems");
        name (master, model.lufs > -70.0 ? juce::String (model.lufs, 1) + " LUFS" : juce::String ("Master"));
    }

    // A newer beat grid (the neural pass) is ready. Shown while stopped or mid-take; a take
    // keeps one grid from start to stop, so mid-take the tap explains instead of applying.
    void showGridChip (Column& col, const ChannelView& c)
    {
        const bool show = c.mix.isTrack && c.mix.loaded && c.gridWaiting;
        if (show != col.gridShown) { col.gridShown = show; if (! col.bounds.isEmpty()) col.layout (col.bounds, col.compactLayout); }
        col.grid.setOn (show && ! c.gridHeldByTake);
        const auto say = c.gridHeldByTake
            ? "Channel " + c.mix.letter + " has a new beat grid. It is used when the take ends, so this take stays on one grid."
            : c.mix.playing
                ? "Channel " + c.mix.letter + " has a new beat grid. Tap to use it now; the beat lines may move a little."
                : "Channel " + c.mix.letter + " has a new beat grid. Tap to use it.";
        if (col.grid.getTitle() != say) { col.grid.setTitle (say); col.grid.setTooltip (say); }
    }
    void applyGrid (int i)
    {
        if (! juce::isPositiveAndBelow (i, (int) model.channels.size())) return;
        const auto& c = model.channels[(size_t) i];
        const bool applied = callbacks.onApplyGrid && callbacks.onApplyGrid (i);
        if (applied) return;
        notice.headline = c.gridHeldByTake ? "New grid for " + c.mix.letter + " after the take"
                                           : "New grid for " + c.mix.letter + " not used";
        notice.detail = c.gridHeldByTake ? juce::String ("A take keeps one grid so it replays exactly. Stop to use the new one.")
                                         : juce::String ("It no longer matches the track on this channel.");
        noticeUntil = juce::Time::getMillisecondCounter() + 5000;
        pushState();
    }

public:
    // One screen refresh. The model arrives about ten times a second, which is too coarse
    // to show a beat, a level or a scrolling waveform. Each part repaints only if it moved.
    void step (double elapsed)
    {
        for (int i = 0; i < (int) columns.size() && i < (int) model.channels.size(); ++i)
        {
            const auto& c = model.channels[(size_t) i];
            if (c.mix.isTrack) columns[(size_t) i]->beats.set (callbacks.readBeat ? callbacks.readBeat (i) : BeatNow(), c.beatsPerBar, c.hasBeats);
            const auto m = callbacks.readMeter ? callbacks.readMeter (i) : std::array<float, 2> {};
            columns[(size_t) i]->level.setMeter (meterNorm (juce::jmax (m[0], m[1])));
        }
        if (wave.isVisible()) wave.advance (elapsed);
        const auto next = callbacks.readMaster ? callbacks.readMaster() : model.masterPeak;
        const auto same = [] (float a, float b)
        { return std::abs (juce::Decibels::gainToDecibels (a, -60.0f) - juce::Decibels::gainToDecibels (b, -60.0f)) < 0.25f; };
        if (! same (next[0], masterPeak[0]) || ! same (next[1], masterPeak[1])) { masterPeak = next; repaint (meterBounds); }
    }
private:
    // The two ends of the crossfader. With neither holding a track, the selected one alone.
    std::array<WaveLane, 2> waveLanes() const
    {
        std::array<WaveLane, 2> out;
        auto fill = [this] (WaveLane& l, int i)
        {
            const auto& c = model.channels[(size_t) i];
            l = { true, c.mix.playing, c.mix.loaded, i, c.mix.letter, c.title,
                  c.trackBpm > 1.0 && c.bpm > 1.0 ? c.bpm / c.trackBpm : 1.0, c.totalSeconds, c.mix.on, c.detail, c.grid };
        };
        for (int i = 0; i < (int) model.channels.size(); ++i)
            if (const auto& c = model.channels[(size_t) i]; c.mix.isTrack && c.mix.loaded)
            {
                if (c.mix.letter == model.crossfade.left)       fill (out[0], i);
                else if (c.mix.letter == model.crossfade.right) fill (out[1], i);
            }
        if (! out[0].shown && ! out[1].shown && juce::isPositiveAndBelow (model.selected, (int) model.channels.size()))
            if (const auto& c = model.channels[(size_t) model.selected]; c.mix.isTrack && c.mix.loaded) fill (out[0], model.selected);
        return out;
    }

    std::pair<int, int> currentSwap() const
    {
        std::vector<ChannelMix> mixes;
        for (const auto& c : model.channels) mixes.push_back (c.mix);
        return swapPair (mixes, model.selected);
    }

    void layoutBar (bool compact)
    {
        namespace T = stemdeck::tokens;
        namespace L = stemdeck::layout;
        const int h = compact ? 44 : 52;
        auto row = barBounds.reduced (kMargin, 0);
        enum { words, sw, xf, fl, lp, ec, space, meter, mst, count };
        const std::vector<L::Item> spec {
            L::Item::flexible (160, 250, 0.0f, 7, T::gap10),
            L::Item::fixed (124, 8, T::gap10),
            L::Item::flexible (196, 264, 0.6f, 10, T::gap10),
            L::Item::flexible (92, 120, 0.0f, 6, T::gap6),
            L::Item::fixed (84, 5, T::gap6),
            L::Item::fixed (76, 5, T::gap6),
            L::Item::flexible (0, 0, 0.4f, 1, T::gap6),
            L::Item::flexible (50, 120, 0.0f, 4, T::gap10),
            L::Item::fixed (104, 9, 0) };
        static_assert (count == 9);
        const auto cells = L::columns (row, spec);
        sentenceBounds = cells[words].isEmpty() ? juce::Rectangle<int>() : cells[words].withSizeKeepingCentre (cells[words].getWidth(), 62);
        auto place = [&] (juce::Component& c, int i)
        {
            const auto b = cells[(size_t) i];
            c.setVisible (! b.isEmpty());
            c.setBounds (b.isEmpty() ? b : b.withSizeKeepingCentre (b.getWidth(), h));
        };
        // Line up and Match key, side by side, each a full hit target over a crossfader that
        // keeps its own height: this cell is taller than the rest of the row, and stays
        // inside the bar.
        const int fader = h - 20;    // 24 px compact, 32 full: a hit target (StemDeckPerformSurface)
        auto ends = cells[xf].isEmpty() ? juce::Rectangle<int>()
                                        : cells[xf].withSizeKeepingCentre (cells[xf].getWidth(), juce::jmin (barBounds.getHeight() - T::gap10, T::hitMin + T::gap3 + fader));
        crossLeft.setBounds (ends.removeFromLeft (34)); crossRight.setBounds (ends.removeFromRight (34));
        auto middle = ends.reduced (T::gap6, 0);
        auto actions = middle.removeFromTop (T::hitMin);
        middle.removeFromTop (T::gap3);
        lineUp.setBounds (actions.removeFromLeft ((actions.getWidth() - T::gap3) / 2));
        actions.removeFromLeft (T::gap3);
        matchKey.setBounds (actions);
        cross.setBounds (middle);
        for (auto* c : { (juce::Component*) &crossLeft, (juce::Component*) &crossRight, (juce::Component*) &cross, (juce::Component*) &lineUp, (juce::Component*) &matchKey })
            c->setVisible (! cells[xf].isEmpty());
        place (swap, sw); place (filter, fl); place (loop, lp); place (echo, ec); place (master, mst);
        meterBounds = cells[meter].isEmpty() ? juce::Rectangle<int>() : cells[meter].withSizeKeepingCentre (cells[meter].getWidth(), 25);
    }

    void scrollToSelected()
    {
        if (model.selected < 0 || visibleColumns <= 0) return;
        if (model.selected < firstColumn) firstColumn = model.selected;
        else if (model.selected >= firstColumn + visibleColumns) firstColumn = model.selected - visibleColumns + 1;
    }
    static bool isAudio (const juce::String& f)
    {
        for (const char* ext : { ".wav", ".aif", ".aiff", ".mp3", ".flac", ".m4a", ".ogg" })
            if (f.endsWithIgnoreCase (ext)) return true;
        return false;
    }

public:
    std::function<void()> onColumnsRebuilt;   // peaks must be handed over again

private:
    Model model;
    std::vector<std::unique_ptr<Column>> columns;
    int firstColumn = 0, visibleColumns = 0;
    float wheel = 0.0f;
    MixSentence sentence, notice;
    juce::uint32 noticeUntil = 0;
    juce::String headerSignature;
    juce::Rectangle<int> barBounds, sentenceBounds, meterBounds;
    AddSlot addColumn;
    BlockButton swap { "Swap all stems", BlockButton::Style::barPrimary };
    BlockButton loop { "Loop 8", BlockButton::Style::bar }, echo { "Echo", BlockButton::Style::bar }, master { "Master", BlockButton::Style::bar };
    FilterBar filter;
    BlockButton crossLeft { "A", BlockButton::Style::bar }, crossRight { "B", BlockButton::Style::bar };
    CrossfadeSlider cross;
    LineUpButton lineUp;
    MatchKeyButton matchKey;
    BlocksWaveView wave;
    std::array<float, 2> masterPeak {};
    FrameClock frames { *this, [this] (double elapsed) { step (elapsed); } };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BlocksPerformView)
};

} // namespace stemdeck::blocks
