// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ScopePanel.h"

namespace ve::ui
{
namespace lab
{
juce::Font mono (float size) { return juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), size, juce::Font::plain); }

void drawScrew (juce::Graphics& g, juce::Point<float> c, float r)
{
    juce::ColourGradient grad (juce::Colour (0xfff4f1ea), c.x - r * 0.4f, c.y - r * 0.5f, juce::Colour (0xff7d786e), c.x + r, c.y + r, true);
    g.setGradientFill (grad);
    g.fillEllipse (c.x - r, c.y - r, r * 2, r * 2);
    g.setColour (juce::Colours::black.withAlpha (0.4f));
    g.drawEllipse (c.x - r, c.y - r, r * 2, r * 2, 1.0f);
    g.setColour (juce::Colour (0xff2a2724));
    const float a = 0.5f, d = r * 0.65f;
    g.drawLine (c.x - d * std::cos (a), c.y - d * std::sin (a), c.x + d * std::cos (a), c.y + d * std::sin (a), 1.6f);
}

juce::Rectangle<float> paintTube (juce::Graphics& g, juce::Rectangle<float> b)
{
    g.setColour (bezel);
    g.fillRoundedRectangle (b, 22.0f);
    g.setColour (juce::Colours::black);
    g.drawRoundedRectangle (b.reduced (1.0f), 22.0f, 2.0f);
    const auto tube = b.reduced (24.0f, 22.0f);
    juce::ColourGradient glass (juce::Colour (0xff0d2a1a), tube.getCentreX(), tube.getCentreY(), juce::Colour (0xff020604), tube.getX(), tube.getY(), true);
    g.setGradientFill (glass);
    g.fillRoundedRectangle (tube, 36.0f);
    return tube;
}

void paintGlassSheen (juce::Graphics& g, juce::Rectangle<float> tube)
{
    juce::ColourGradient sheen (juce::Colours::white.withAlpha (0.06f), tube.getX(), tube.getY(), juce::Colours::transparentWhite, tube.getCentreX(), tube.getBottom(), false);
    g.setGradientFill (sheen);
    g.fillRoundedRectangle (tube, 36.0f);
}
} // namespace lab

namespace
{
const juce::Colour labGrey = lab::grey, labGreyDark = lab::greyDark, labInk = lab::ink, labLine = lab::line;
const juce::Colour phosphor = lab::phosphor, phosphorHot = lab::phosphorHot, phosphorText = lab::phosphorText;
const juce::Colour bezel = lab::bezel;
using lab::mono;
using lab::drawScrew;

juce::String dbText (float db) { return db <= -120.0f ? juce::String ("-inf") : juce::String (db, 1); }
juce::String msText (double ms) { return ms < 1.0 ? juce::String (ms, 1) : juce::String ((int) ms); }
} // namespace

// ---------------------------------------------------------------------------------
ScopeLook::ScopeLook()
{
    setColour (juce::Label::textColourId, labInk);
    setColour (juce::ToggleButton::textColourId, labInk);
    setColour (juce::ToggleButton::tickColourId, labInk);
    setColour (juce::ToggleButton::tickDisabledColourId, labInk.withAlpha (0.6f));
    setColour (juce::Slider::textBoxTextColourId, labInk);
    setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    setColour (juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    setColour (juce::Slider::textBoxHighlightColourId, juce::Colour (0xff9fd8b8));
}

void ScopeLook::drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float start, float end, juce::Slider& s)
{
    const auto area = juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h);
    const auto c = area.getCentre();
    const float outer = std::min (area.getWidth(), area.getHeight()) * 0.5f;
    if (s.getProperties().contains ("alu"))
    {
        // A small aluminium knob: ticks at the ends and the middle, a dark pointer.
        const float body = outer * 0.74f;
        g.setColour (labInk);
        for (float t : { 0.0f, 0.5f, 1.0f })
        {
            const float a = start + (end - start) * t;
            g.drawLine (c.x + std::sin (a) * outer * 0.84f, c.y - std::cos (a) * outer * 0.84f, c.x + std::sin (a) * outer, c.y - std::cos (a) * outer, 1.2f);
        }
        g.setColour (juce::Colours::black.withAlpha (0.25f));
        g.fillEllipse (c.x - body, c.y - body + 2.0f, body * 2, body * 2);
        juce::ColourGradient alu (juce::Colours::white, c.x - body * 0.4f, c.y - body * 0.5f, juce::Colour (0xff6e7279), c.x + body, c.y + body, true);
        alu.addColour (0.55, juce::Colour (0xffb9bcc2));
        g.setGradientFill (alu);
        g.fillEllipse (c.x - body, c.y - body, body * 2, body * 2);
        g.setColour (juce::Colours::black.withAlpha (0.35f));
        g.drawEllipse (c.x - body, c.y - body, body * 2, body * 2, 1.0f);
        const float a = start + pos * (end - start);
        g.setColour (labInk);
        g.drawLine (c.x + std::sin (a) * body * 0.2f, c.y - std::cos (a) * body * 0.2f, c.x + std::sin (a) * body * 0.9f, c.y - std::cos (a) * body * 0.9f, 2.2f);
        if (s.hasKeyboardFocus (false)) Look::drawFocusRing (g, area.reduced (1.0f), outer);
        return;
    }
    const float tickIn = outer * 0.80f, tickOut = outer * 0.92f, body = outer * 0.58f;

    // Scale: 11 ticks, numbers at 0, 2, 4, 6, 8, 10.
    g.setFont (juce::FontOptions (std::max (8.0f, outer * 0.17f)));
    for (int i = 0; i <= 10; ++i)
    {
        const float a = start + (end - start) * (float) i / 10.0f;
        const float sx = std::sin (a), sy = -std::cos (a);
        g.setColour (labInk);
        g.drawLine (c.x + sx * tickIn, c.y + sy * tickIn, c.x + sx * (i % 5 == 0 ? outer : tickOut), c.y + sy * (i % 5 == 0 ? outer : tickOut), 1.2f);
    }

    // The live amount (Expression and the Performance Map move it): a green lamp on the scale.
    if (const auto eff = s.getProperties().getWithDefault ("effective", -1.0); (double) eff >= 0.0)
    {
        const float a = start + (end - start) * juce::jlimit (0.0f, 1.0f, (float) (double) eff);
        const auto lamp = juce::Point<float> (c.x + std::sin (a) * outer * 0.70f, c.y - std::cos (a) * outer * 0.70f);
        g.setColour (phosphor.withAlpha (0.35f));
        g.fillEllipse (lamp.x - 5.0f, lamp.y - 5.0f, 10.0f, 10.0f);
        g.setColour (juce::Colour (0xff12a050));
        g.fillEllipse (lamp.x - 2.8f, lamp.y - 2.8f, 5.6f, 5.6f);
    }

    // Bakelite body with a shadow and a cream pointer line.
    g.setColour (juce::Colours::black.withAlpha (0.28f));
    g.fillEllipse (c.x - body * 1.12f, c.y - body * 1.12f + 2.0f, body * 2.24f, body * 2.24f);
    juce::ColourGradient grad (juce::Colour (0xff4a3f36), c.x - body * 0.45f, c.y - body * 0.55f, juce::Colour (0xff0c0907), c.x + body, c.y + body, true);
    g.setGradientFill (grad);
    g.fillEllipse (c.x - body, c.y - body, body * 2, body * 2);
    g.setColour (juce::Colours::white.withAlpha (0.10f));
    g.drawEllipse (c.x - body * 0.72f, c.y - body * 0.72f, body * 1.44f, body * 1.44f, 1.0f);
    const float a = start + pos * (end - start);
    g.setColour (juce::Colour (0xfff5efe2));
    g.drawLine (c.x + std::sin (a) * body * 0.25f, c.y - std::cos (a) * body * 0.25f, c.x + std::sin (a) * body * 0.92f, c.y - std::cos (a) * body * 0.92f, 2.4f);

    if (s.hasKeyboardFocus (false)) Look::drawFocusRing (g, area.reduced (1.0f), outer);
}

// ---------------------------------------------------------------------------------
void ScopeScreen::setFrame (const scope::Frame& f, double sampleRate)
{
    shown = f;
    rate = sampleRate;
    valid = true;
    repaint();
}

void ScopeScreen::setView (int timebaseIndex, int scaleIndex, scope::TriggerSource t, bool showDry, bool showOut, bool frozen)
{
    timebase = timebaseIndex; scale = scaleIndex; trigger = t;
    drawDry = showDry; drawOut = showOut; isFrozen = frozen;
    repaint();
}

void ScopeScreen::setPitchView (bool on, const scope::PitchTrail* t, const std::array<bool, 12>& enabledNotes, const juce::String& keyText)
{
    pitchMode = on; trail = t; notes = enabledNotes; keyLabel = keyText;
    repaint();
}

// The note the pitch view centres on: the median of the voiced input over the last 4 s,
// rounded to a note so the grid stays still.
float ScopeScreen::pitchCentre() const
{
    std::vector<float> v;
    if (trail != nullptr)
        for (int i = 0; i < trail->size(); ++i)
        {
            const auto& p = trail->at (i);
            if (p.in >= 0.0f) v.push_back (p.in);
            else if (p.out >= 0.0f) v.push_back (p.out);
        }
    if (v.empty()) return 57.0f;
    std::nth_element (v.begin(), v.begin() + (long) v.size() / 2, v.end());
    return (float) std::lround (v[v.size() / 2]);
}

juce::String ScopeScreen::headerText() const
{
    if (pitchMode)
        return juce::String ("PITCH   0.4 s/div   1 semitone/row   ") + keyLabel + "   A4 = "
               + juce::String (trail != nullptr ? trail->reference() : 440.0, 1) + " Hz" + (isFrozen ? "   FROZEN" : "");
    juce::String trig = trigger == scope::TriggerSource::Free ? "FREE RUN"
                      : juce::String ("TRIG ") + juce::String::fromUTF8 ("\xe2\x86\x91 ") + (trigger == scope::TriggerSource::Dry ? "DRY" : "OUT");
    const juce::String state = isFrozen ? "FROZEN" : ! valid ? "NO DATA" : trigger == scope::TriggerSource::Free ? "" : shown.triggered ? "TRIG'D" : "AUTO";
    return msText (scope::timebasesMs[timebase]) + " ms/div   " + juce::String (scope::scalesFs[scale], 2) + " FS/div   (L+R)/2   " + trig + "   " + state;
}

juce::String ScopeScreen::readoutText() const
{
    if (pitchMode)
    {
        if (trail == nullptr || trail->size() == 0) return "No audio yet";
        const double ref = trail->reference();
        auto now = [&] (bool in)
        {
            for (int i = trail->size() - 1; i >= std::max (0, trail->size() - 10); --i)
            {
                const float m = in ? trail->at (i).in : trail->at (i).out;
                if (m < 0.0f) continue;
                const int note = (int) std::lround (m);
                const int c = (int) std::lround ((m - (float) note) * 100.0f);
                return juce::String (ref * std::exp2 ((m - 69.0f) / 12.0f), 1) + " Hz " + scope::noteName (note) + " " + (c >= 0 ? "+" : "") + juce::String (c) + juce::String::fromUTF8 ("\xc2\xa2");
            }
            return juce::String ("--");
        };
        const auto d = trail->deviation (notes, 2.0);
        auto dev = [] (float c) { return c < 0.0f ? juce::String ("--") : juce::String ((int) std::lround (c)) + juce::String::fromUTF8 ("\xc2\xa2"); };
        juce::String s;
        s << "NOW   IN " << now (true) << "   OUT " << now (false) << "\n"
          << "OFF KEY, LAST 2 s (mean)   IN " << dev (d.in) << "   OUT " << dev (d.out);
        return s;
    }
    if (! valid) return "No audio yet";
    auto pitchText = [] (const scope::Pitch& p)
    {
        if (! p.valid()) return juce::String ("--");
        const int c = (int) std::lround (p.cents);
        return juce::String (p.hz, 1) + " Hz " + scope::noteName (p.note) + " " + (c >= 0 ? "+" : "") + juce::String (c) + juce::String::fromUTF8 ("\xc2\xa2");
    };
    auto crest = [] (const scope::Levels& l) { return l.hasSignal() ? juce::String (l.crestDb(), 1) + " dB" : juce::String ("--"); };
    juce::String s;
    s << "PITCH   IN " << pitchText (shown.dryPitch) << "   OUT " << pitchText (shown.outPitch) << "\n"
      << "CREST   IN " << crest (shown.dryLevels) << "   OUT " << crest (shown.outLevels)
      << "    RMS  IN " << dbText (shown.dryLevels.rmsDb()) << "  OUT " << dbText (shown.outLevels.rmsDb()) << " dBFS"
      << (shown.outLevels.peak >= 1.0f ? "   CLIP" : "");
    return s;
}

namespace
{
// Each readout line on its own row, squeezed (never wrapped) when the screen is narrow.
void drawLines (juce::Graphics& g, const juce::String& text, juce::Rectangle<float> area)
{
    juce::StringArray lines;
    lines.addLines (text);
    if (lines.isEmpty()) return;
    const float rowHeight = area.getHeight() / (float) lines.size();
    for (const auto& line : lines)
        g.drawFittedText (line, area.removeFromTop (rowHeight).toNearestInt(), juce::Justification::centredLeft, 1, 0.5f);
}
} // namespace

void ScopeScreen::paintBackdrop (juce::Graphics& g, juce::Rectangle<float> bounds, bool withGraticule)
{
    // The panel's grey in the bezel's corners: the screen is opaque, so nothing behind it repaints.
    g.fillAll (lab::behindScreen());
    const auto tube = lab::paintTube (g, bounds);
    if (withGraticule)
    {
        const auto grid = tube.reduced (22.0f, 40.0f);
        const float dx = grid.getWidth() / scope::divisionsX, dy = grid.getHeight() / scope::divisionsY;
        for (int i = 0; i <= scope::divisionsX; ++i)
        {
            g.setColour (phosphor.withAlpha (i == scope::divisionsX / 2 ? 0.30f : 0.13f));
            g.drawVerticalLine ((int) std::round (grid.getX() + i * dx), grid.getY(), grid.getBottom());
        }
        for (int j = 0; j <= scope::divisionsY; ++j)
        {
            g.setColour (phosphor.withAlpha (j == scope::divisionsY / 2 ? 0.30f : 0.13f));
            g.drawHorizontalLine ((int) std::round (grid.getY() + j * dy), grid.getX(), grid.getRight());
        }
        g.setColour (phosphor.withAlpha (0.30f));   // minor ticks: 5 per division on the centre lines
        for (int i = 0; i < scope::divisionsX * 5; ++i)
        {
            const float x = grid.getX() + i * dx / 5.0f;
            g.drawLine (x, grid.getCentreY() - 3.0f, x, grid.getCentreY() + 3.0f, 1.0f);
        }
        for (int j = 0; j < scope::divisionsY * 5; ++j)
        {
            const float y = grid.getY() + j * dy / 5.0f;
            g.drawLine (grid.getCentreX() - 3.0f, y, grid.getCentreX() + 3.0f, y, 1.0f);
        }
    }
    lab::paintGlassSheen (g, tube);
}

void ScopeScreen::paint (juce::Graphics& g)
{
    // Bezel, glass, graticule and sheen never change between frames: drawn once (lab::Backdrop),
    // and each frame only adds the traces and text.
    const auto bounds = getLocalBounds().toFloat();
    backdrop.draw (g, bounds, pitchMode ? 1 : 0, [&] (juce::Graphics& bg) { paintBackdrop (bg, bounds, ! pitchMode); });
    const auto tube = bounds.reduced (24.0f, 22.0f);

    // The graticule area: the readouts sit above and below it inside the tube.
    const auto grid = tube.reduced (22.0f, 40.0f);
    if (pitchMode)
    {
        paintPitch (g, grid);
        g.setFont (mono (13.0f));
        g.setColour (phosphorText);
        drawLines (g, headerText(), tube.withHeight (34.0f).reduced (26.0f, 0.0f).translated (0.0f, 6.0f));
        g.setFont (mono (12.5f));
        drawLines (g, readoutText(), tube.withTrimmedTop (tube.getHeight() - 38.0f).reduced (26.0f, 2.0f).translated (0.0f, -4.0f));
        return;
    }

    g.setFont (mono (13.0f));
    g.setColour (phosphorText);
    drawLines (g, headerText(), tube.withHeight (34.0f).reduced (26.0f, 0.0f).translated (0.0f, 6.0f));
    g.setFont (mono (12.5f));
    drawLines (g, readoutText(), tube.withTrimmedTop (tube.getHeight() - 38.0f).reduced (26.0f, 2.0f).translated (0.0f, -4.0f));

    if (valid && rate > 0.0)
    {
        const int width = (int) grid.getWidth();
        const double spp = shown.span / std::max (1, width);
        const float fs = scope::scalesFs[scale];
        juce::Graphics::ScopedSaveState clip (g);
        g.reduceClipRegion (grid.toNearestInt());

        auto trace = [&] (const std::vector<float>& x, juce::Colour colour, float glowAlpha, float lineAlpha)
        {
            scope::columns (x.data(), (int) x.size(), shown.triggerAt, spp, width, cols);
            const float h = grid.getHeight();
            if (spp >= 1.0)
            {
                // One vertical span per pixel column, from the column's min to its max and joined
                // to the neighbouring column, filled as rectangles: the same picture as a stroked
                // path at a fraction of the cost (a stroke's edge table is most of a frame).
                juce::RectangleList<float> core, glow;
                core.ensureStorageAllocated (width);
                glow.ensureStorageAllocated (width);
                float prevHi = 0.0f, prevLo = 0.0f;
                for (int c = 0; c < width; ++c)
                {
                    float yHi = grid.getY() + scope::valueToY (cols[(size_t) c].hi, fs, h);
                    float yLo = grid.getY() + scope::valueToY (cols[(size_t) c].lo, fs, h);
                    if (c > 0) { yHi = std::min (yHi, prevLo); yLo = std::max (yLo, prevHi); }
                    prevHi = grid.getY() + scope::valueToY (cols[(size_t) c].hi, fs, h);
                    prevLo = grid.getY() + scope::valueToY (cols[(size_t) c].lo, fs, h);
                    const float px = grid.getX() + (float) c;
                    core.addWithoutMerging ({ px - 0.2f, yHi - 0.8f, 1.4f, (yLo - yHi) + 1.6f });
                    glow.addWithoutMerging ({ px - 2.0f, yHi - 2.5f, 5.0f, (yLo - yHi) + 5.0f });
                }
                g.setColour (colour.withAlpha (glowAlpha * 0.6f));
                g.fillRectList (glow);
                g.setColour (colour.withAlpha (lineAlpha));
                g.fillRectList (core);
                return;
            }
            juce::Path p;
            for (int c = 0; c < width; ++c)
            {
                const float px = grid.getX() + (float) c;
                const float py = grid.getY() + scope::valueToY (cols[(size_t) c].lo, fs, h);
                if (c == 0) p.startNewSubPath (px, py); else p.lineTo (px, py);
            }
            if (spp < 0.25)   // zoomed in far enough to see the real samples: mark them
                for (double i = std::ceil (shown.triggerAt); i < shown.triggerAt + shown.span; i += 1.0)
                {
                    const float px = grid.getX() + (float) ((i - shown.triggerAt) / spp);
                    const float py = grid.getY() + scope::valueToY (scope::sampleAt (x.data(), (int) x.size(), i), fs, h);
                    p.addEllipse (px - 1.6f, py - 1.6f, 3.2f, 3.2f);
                }
            // Beveled joins and butt ends: rounded joins cost most of the frame and look the same here.
            g.setColour (colour.withAlpha (glowAlpha));
            g.strokePath (p, juce::PathStrokeType (5.0f, juce::PathStrokeType::beveled, juce::PathStrokeType::butt));
            g.setColour (colour.withAlpha (lineAlpha));
            g.strokePath (p, juce::PathStrokeType (1.6f, juce::PathStrokeType::beveled, juce::PathStrokeType::butt));
        };
        if (drawDry) trace (shown.dry, phosphor, 0.10f, 0.55f);
        if (drawOut) trace (shown.out, phosphorHot, 0.16f, 0.95f);

        if (shown.triggered && trigger != scope::TriggerSource::Free)
        {
            juce::Path t;   // trigger marker at the left edge, on the zero line
            const float y = grid.getCentreY();
            t.addTriangle (grid.getX(), y - 6.0f, grid.getX(), y + 6.0f, grid.getX() + 8.0f, y);
            g.setColour (phosphorText);
            g.fillPath (t);
        }
    }

    // Glass reflection.
    juce::ColourGradient sheen (juce::Colours::white.withAlpha (0.06f), tube.getX(), tube.getY(), juce::Colours::transparentWhite, tube.getCentreX(), tube.getBottom(), false);
    g.setGradientFill (sheen);
    g.fillRoundedRectangle (tube, 36.0f);
}

void ScopeScreen::paintPitch (juce::Graphics& g, juce::Rectangle<float> grid)
{
    constexpr int rows = 16;   // semitones shown, centred on pitchCentre()
    const float centre = pitchCentre();
    const float low = centre - rows / 2.0f;
    auto yOf = [&] (float midi) { return grid.getBottom() - (midi - low) / (float) rows * grid.getHeight(); };

    // Note grid: a line per semitone, brighter on the key's notes, each labelled.
    g.setFont (mono (10.5f));
    for (int n = (int) std::ceil (low); n <= (int) std::floor (low + rows); ++n)
    {
        const bool inKey = notes[(size_t) (((n % 12) + 12) % 12)];
        const float y = yOf ((float) n);
        g.setColour (phosphor.withAlpha (inKey ? 0.26f : 0.08f));
        g.drawHorizontalLine ((int) std::round (y), grid.getX() + 30.0f, grid.getRight());
        if (inKey)
        {
            g.setColour (phosphorText.withAlpha (0.8f));
            g.drawText (scope::noteName (n), juce::Rectangle<float> (grid.getX(), y - 7.0f, 28.0f, 14.0f), juce::Justification::centredLeft);
        }
    }
    const float dx = (grid.getWidth() - 30.0f) / scope::divisionsX;
    for (int i = 0; i <= scope::divisionsX; ++i)
    {
        g.setColour (phosphor.withAlpha (0.10f));
        g.drawVerticalLine ((int) std::round (grid.getX() + 30.0f + i * dx), grid.getY(), grid.getBottom());
    }

    if (trail == nullptr || trail->size() == 0) return;
    const auto plot = grid.withTrimmedLeft (30.0f);
    const auto newest = trail->at (trail->size() - 1).at;
    const double spanSamples = (double) trail->hopSamples() * scope::PitchTrail::points;
    juce::Graphics::ScopedSaveState clip (g);
    g.reduceClipRegion (plot.toNearestInt());
    auto curve = [&] (bool in, juce::Colour colour, float glowAlpha, float lineAlpha)
    {
        juce::Path p;
        bool open = false;
        for (int i = 0; i < trail->size(); ++i)
        {
            const auto& pt = trail->at (i);
            const float m = in ? pt.in : pt.out;
            if (m < 0.0f) { open = false; continue; }
            const float x = plot.getRight() - (float) ((double) (newest - pt.at) / spanSamples) * plot.getWidth();
            const float y = yOf (m);
            if (! open) { p.startNewSubPath (x, y); open = true; } else p.lineTo (x, y);
        }
        g.setColour (colour.withAlpha (glowAlpha));
        g.strokePath (p, juce::PathStrokeType (5.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour (colour.withAlpha (lineAlpha));
        g.strokePath (p, juce::PathStrokeType (1.8f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    };
    if (drawDry) curve (true, phosphor, 0.10f, 0.55f);
    if (drawOut) curve (false, phosphorHot, 0.16f, 0.95f);
}

std::unique_ptr<juce::AccessibilityHandler> ScopeScreen::createAccessibilityHandler()
{
    struct Value : juce::AccessibilityTextValueInterface
    {
        explicit Value (ScopeScreen& s) : screen (s) {}
        bool isReadOnly() const override { return true; }
        juce::String getCurrentValueAsString() const override { return screen.headerText() + ". " + screen.readoutText().replace ("\n", ". "); }
        void setValueAsString (const juce::String&) override {}
        ScopeScreen& screen;
    };
    return std::make_unique<juce::AccessibilityHandler> (*this, juce::AccessibilityRole::staticText,
                                                         juce::AccessibilityActions(),
                                                         juce::AccessibilityHandler::Interfaces { std::make_unique<Value> (*this) });
}

// ---------------------------------------------------------------------------------
LiveScope::LiveScope (VocalEngineProcessor& p) : engine (p)
{
    setOpaque (true);   // the screen fills it: the panel behind never repaints for a new frame
    setTitle ("Scope");
    addAndMakeVisible (screen);
    describe (screen, "Scope", "Dry input (dim) and the plugin's output (bright), lined up sample for sample");
    pushView();
}

LiveScope::~LiveScope() { stopTimer(); }

void LiveScope::resized() { screen.setBounds (getLocalBounds()); }

void LiveScope::visibilityChanged()
{
    if (isVisible()) { refresh(); startTimerHz (30); }
    else stopTimer();
}

void LiveScope::setPitchView (bool on)
{
    if (on == pitchOn) return;
    pitchOn = on;
    pushView();
    shownOnce = false;   // the other view: draw it now even if no audio is arriving
    ticks = 0;
    refresh();
}

void LiveScope::pushView()
{
    screen.setView (2, 2, scope::TriggerSource::Dry, true, true, false);
    const int key = juce::jlimit (0, 11, (int) engine.apvts.getRawParameterValue (pid::key)->load());
    const int scaleIndex = (int) engine.apvts.getRawParameterValue (pid::scale)->load();
    const auto mask = scaleMask (scaleIndex);
    std::array<bool, 12> enabled {};
    for (int pc = 0; pc < 12; ++pc) enabled[(size_t) ((key + pc) % 12)] = mask[(size_t) pc];
    screen.setPitchView (pitchOn, &trail, enabled, "KEY " + keyNames()[key].toUpperCase() + " " + scaleNames()[scaleIndex].toUpperCase());
}

void LiveScope::refresh()
{
    // Nothing new since the last frame (transport stopped, plugin idle): the picture would be
    // the same, so neither analyse nor repaint.
    const auto written = engine.scopeTap.samplesWritten();
    if (written == lastWritten && shownOnce) return;
    lastWritten = written;
    shownOnce = true;
    const double rate = engine.getSampleRateForAnalysis();
    pitch.setReference (440.0);
    trail.setReference (440.0);
    if (pitchOn)
    {
        pushView();   // the key and scale may have changed
        trail.update (engine.scopeTap, rate);
        screen.repaint();
        return;
    }
    trail.clear();
    // The waveform every frame; the pitch readout (most of the analysis) 7.5 times a second.
    const bool readPitch = (ticks++ % 4) == 0;
    if (scope::capture (engine.scopeTap, rate, scope::timebasesMs[2], scope::TriggerSource::Dry, pitch, frame, readPitch))
        screen.setFrame (frame, rate);
}

// ---------------------------------------------------------------------------------
ScopePanel::ScopePanel (VocalEngineProcessor& p) : engine (p)
{
    setLookAndFeel (&look);
    addAndMakeVisible (screen);
    describe (screen, "Scope", "Dry input (dim) and the plugin's output (bright), lined up sample for sample");

    title.setText ("VOCAL ENGINE", juce::dontSendNotification);
    title.setFont (juce::FontOptions (22.0f, juce::Font::bold));
    subtitle.setText ("DUAL-TRACE VOICE SCOPE", juce::dontSendNotification);
    subtitle.setFont (juce::FontOptions (11.0f));
    for (auto* l : { &title, &subtitle }) { l->setColour (juce::Label::textColourId, labInk); addAndMakeVisible (*l); }

    auto caption = [this] (juce::Label& l, const char* captionText)
    {
        l.setText (captionText, juce::dontSendNotification);
        l.setFont (juce::FontOptions (10.5f, juce::Font::bold));
        l.setColour (juce::Label::textColourId, labInk);
        addAndMakeVisible (l);
    };
    caption (viewLabel, "VIEW");
    caption (timebaseLabel, "TIME / DIV");
    caption (scaleLabel, "LEVEL / DIV");
    caption (triggerLabel, "TRIGGER");
    caption (tracesLabel, "TRACES");

    for (int i = 0; i < (int) std::size (scope::timebasesMs); ++i) timebaseBox.addItem (msText (scope::timebasesMs[i]) + " ms", i + 1);
    for (int i = 0; i < (int) std::size (scope::scalesFs); ++i) scaleBox.addItem (juce::String (scope::scalesFs[i], 2) + " FS", i + 1);
    viewBox.addItem ("Waveform", 1);
    viewBox.addItem ("Pitch", 2);
    viewBox.setSelectedItemIndex (0, juce::dontSendNotification);
    describe (viewBox, "View", "Waveform: the two signals sample by sample. Pitch: their measured pitch over the last 4 seconds on the key's notes");
    triggerBox.addItem ("Rising, dry", 1);
    triggerBox.addItem ("Rising, output", 2);
    triggerBox.addItem ("Free run", 3);
    timebaseBox.setSelectedItemIndex (2, juce::dontSendNotification);
    scaleBox.setSelectedItemIndex (2, juce::dontSendNotification);
    triggerBox.setSelectedItemIndex (0, juce::dontSendNotification);
    describe (timebaseBox, "Time per division", "How much time one of the ten columns covers");
    describe (scaleBox, "Level per division", "How much of full scale one of the eight rows covers (0.25 FS shows exactly 0 dBFS at the top)");
    describe (triggerBox, "Trigger", "Holds the waveform still by starting each frame where the chosen trace crosses zero going up");
    describe (showDry, "Show dry", "The input as it arrived, delayed by the plugin's latency");
    describe (showOut, "Show output", "What the plugin sends to the host");
    describe (freeze, "Freeze", "Holds the current frame so you can study it");
    showDry.setToggleState (true, juce::dontSendNotification);
    showOut.setToggleState (true, juce::dontSendNotification);
    for (auto* c : { &viewBox, &timebaseBox, &scaleBox, &triggerBox }) { c->onChange = [this] { pushView(); }; addAndMakeVisible (*c); }
    for (auto* t : { &showDry, &showOut, &freeze }) { t->onClick = [this] { pushView(); }; addAndMakeVisible (*t); }

    for (int k = 0; k < NumKnobs; ++k)
    {
        auto& knob = knobs[(size_t) k];
        knob.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        knob.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        knob.setRotaryParameters (juce::degreesToRadians (225.0f), juce::degreesToRadians (495.0f), true);
        describe (knob, knobNames[k], juce::String (knobNames[k]) + " (the same control as on the main screen)");
        knob.onDragStart = [this] { engine.captureUndo(); };
        addAndMakeVisible (knob);
        attachments.push_back (std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (engine.apvts, knobIds[k], knob));
        auto& label = knobLabels[(size_t) k];
        label.setText (juce::String (knobNames[k]).toUpperCase(), juce::dontSendNotification);
        label.setFont (juce::FontOptions (11.5f, juce::Font::bold));
        label.setJustificationType (juce::Justification::centred);
        label.setColour (juce::Label::textColourId, labInk);
        addAndMakeVisible (label);
    }
    pushView();
}

ScopePanel::~ScopePanel()
{
    stopTimer();
    setLookAndFeel (nullptr);
}

void ScopePanel::visibilityChanged()
{
    if (isVisible()) { refresh(); startTimerHz (30); }
    else stopTimer();
}

void ScopePanel::pushView()
{
    screen.setView (juce::jmax (0, timebaseBox.getSelectedItemIndex()), juce::jmax (0, scaleBox.getSelectedItemIndex()),
                    (scope::TriggerSource) juce::jmax (0, triggerBox.getSelectedItemIndex()),
                    showDry.getToggleState(), showOut.getToggleState(), freeze.getToggleState());
    const bool pitchView = viewBox.getSelectedItemIndex() == 1;
    for (auto* c : { &timebaseBox, &scaleBox, &triggerBox }) c->setEnabled (! pitchView);
    // The key's notes as absolute pitch classes; notes are read at A4 = 440 Hz.
    const int key = juce::jlimit (0, 11, (int) engine.apvts.getRawParameterValue (pid::key)->load());
    const int scaleIndex = (int) engine.apvts.getRawParameterValue (pid::scale)->load();
    const auto mask = scaleMask (scaleIndex);
    std::array<bool, 12> enabled {};
    for (int pc = 0; pc < 12; ++pc) enabled[(size_t) ((key + pc) % 12)] = mask[(size_t) pc];
    screen.setPitchView (pitchView, &trail, enabled, "KEY " + keyNames()[key].toUpperCase() + " " + scaleNames()[scaleIndex].toUpperCase());
}

void ScopePanel::refresh()
{
    if (freeze.getToggleState()) return;
    const double rate = engine.getSampleRateForAnalysis();
    const double reference = 440.0;
    pitch.setReference (reference);
    trail.setReference (reference);
    if (viewBox.getSelectedItemIndex() == 1)
    {
        pushView();   // the key and scale may have changed
        trail.update (engine.scopeTap, rate);
        screen.repaint();
        return;
    }
    trail.clear();
    const int tb = juce::jmax (0, timebaseBox.getSelectedItemIndex());
    if (scope::capture (engine.scopeTap, rate, scope::timebasesMs[tb], (scope::TriggerSource) juce::jmax (0, triggerBox.getSelectedItemIndex()), pitch, frame))
        screen.setFrame (frame, rate);
}

void ScopePanel::paint (juce::Graphics& g)
{
    auto b = getLocalBounds().toFloat();
    juce::ColourGradient grad (labGrey, 0.0f, b.getY(), labGreyDark, 0.0f, b.getBottom(), false);
    g.setGradientFill (grad);
    g.fillRoundedRectangle (b, 10.0f);
    g.setColour (juce::Colours::black.withAlpha (0.25f));
    g.drawRoundedRectangle (b.reduced (0.5f), 10.0f, 1.0f);
    for (auto c : { b.getTopLeft() + juce::Point<float> (16, 16), b.getTopRight() + juce::Point<float> (-16, 16),
                    b.getBottomLeft() + juce::Point<float> (16, -16), b.getBottomRight() + juce::Point<float> (-16, -16) })
        drawScrew (g, c, 6.0f);

    // Outlines around each knob cell and the divider, like a printed front panel.
    g.setColour (labLine);
    const auto divider = screen.getRight() + 18;
    g.drawVerticalLine (divider, 24.0f, b.getBottom() - 24.0f);
    for (auto& k : knobs)
        g.drawRoundedRectangle (k.getBounds().toFloat().expanded (6.0f, 6.0f).withTrimmedBottom (-20.0f), 6.0f, 1.0f);
}

void ScopePanel::resized()
{
    auto area = getLocalBounds().reduced (34, 30);
    auto right = area.removeFromRight (juce::jmax (300, area.getWidth() * 34 / 100));
    area.removeFromRight (36);
    auto footer = area.removeFromBottom (48);
    screen.setBounds (area);
    title.setBounds (footer.removeFromTop (28));
    subtitle.setBounds (footer);

    // Knobs: 3 x 2 grid.
    const int cellW = right.getWidth() / 3;
    const int dial = juce::jmin (cellW - 30, 96);
    auto grid = right.removeFromTop (2 * (dial + 46));
    for (int k = 0; k < NumKnobs; ++k)
    {
        auto cell = juce::Rectangle<int> (grid.getX() + (k % 3) * cellW, grid.getY() + (k / 3) * (dial + 46), cellW, dial + 46);
        knobs[(size_t) k].setBounds (cell.removeFromTop (dial + 8).withSizeKeepingCentre (dial, dial).translated (0, 8));
        knobLabels[(size_t) k].setBounds (cell.removeFromTop (22));
    }

    right.removeFromTop (14);
    auto row = [&] (juce::Label& l, juce::Component& c)
    {
        auto r = right.removeFromTop (30);
        l.setBounds (r.removeFromLeft (96));
        c.setBounds (r.reduced (0, 2));
        right.removeFromTop (8);
    };
    row (viewLabel, viewBox);
    row (timebaseLabel, timebaseBox);
    row (scaleLabel, scaleBox);
    row (triggerLabel, triggerBox);
    auto r = right.removeFromTop (30);
    tracesLabel.setBounds (r.removeFromLeft (96));
    showDry.setBounds (r.removeFromLeft (70));
    showOut.setBounds (r.removeFromLeft (90));
    freeze.setBounds (r.removeFromLeft (90));
}
} // namespace ve::ui
