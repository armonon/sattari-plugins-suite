#pragma once

// The zoomed waveform: the two ends of the crossfader, one above the other, scrolling
// under one fixed playhead. The left channel grows up from the line between them and the
// right channel grows down, so when the kicks and the bar lines meet, the two are in time.
//
// Time runs at the speed each channel is heard, and the lines are the beats the sound
// uses. The picture is drawn once into tiles; a frame only moves them.
#include "BlocksPaint.h"
#include "BlocksWaveModel.h"

namespace stemdeck::blocks
{

struct WaveLane
{
    bool shown = false, playing = false, loaded = false;
    int channel = -1;                                         // board column
    juce::String letter, title;
    double rate = 1.0;                                        // song seconds per second heard
    double total = 0.0;
    std::array<bool, kNumStems> on {{ true, true, true, true }};
    std::shared_ptr<const WaveDetail> detail;
    std::shared_ptr<const BeatGrid> grid;
    double drawn = 1.0;                                       // the rate the picture is drawn at (set by the view)
};

class BlocksWaveView : public juce::Component, public juce::SettableTooltipClient
{
public:
    struct Callbacks
    {
        std::function<double (int channel)>               readPosition;   // song seconds, read every frame
        std::function<void (int channel, double seconds)> onMove;
        std::function<void (int channel)>                 onSelect;
    } callbacks;
    static constexpr std::array<double, 4> kZooms {{ 4.0, 8.0, 16.0, 32.0 }};   // seconds across

    BlocksWaveView()
    {
        setComponentID ("blocks-wave");
        setOpaque (true);
        setTitle ("Zoomed waveform");
        setTooltip ("The two channels on the crossfader, up close. When the kicks and bar lines meet in the middle, they are in time. Drag one sideways to move it.");
        setMouseCursor (juce::MouseCursor::DraggingHandCursor);
        for (auto* b : { &closer, &wider }) { b->setMouseCursor (juce::MouseCursor::PointingHandCursor); addAndMakeVisible (*b); }
        closer.setTitle ("Look closer"); closer.setTooltip ("Look closer at the beats");
        wider.setTitle ("See more"); wider.setTooltip ("See more of the song at once");
        closer.onClick = [this] { setZoom (zoom - 1); };
        wider.onClick  = [this] { setZoom (zoom + 1); };
        setZoom (1);
    }

    void setLanes (std::array<WaveLane, 2> next)
    {
        bool changed = false;
        for (size_t i = 0; i < 2; ++i)
        {
            auto& s = lanes[i]; auto& n = next[i];
            // Keep the drawn rate until the speed is more than 3% away from it: one step plus a margin,
            // so a speed sitting on a step boundary does not flip the whole picture back and forth.
            n.drawn = std::abs (std::log (juce::jlimit (0.25, 4.0, n.rate) / s.lane.drawn)) > std::log (1.03) ? drawnRate (n.rate) : s.lane.drawn;
            changed = changed || s.lane.shown != n.shown || s.lane.letter != n.letter || s.lane.detail != n.detail
                   || s.lane.grid != n.grid || s.lane.on != n.on || s.lane.loaded != n.loaded || ! juce::exactlyEqual (s.lane.drawn, n.drawn);
            if (s.lane.channel != n.channel || s.lane.title != n.title) s.head.known = false;
            s.lane = std::move (n);
        }
        if (changed) { describe(); repaint(); }
    }
    bool anyLane() const noexcept { return lanes[0].lane.shown || lanes[1].lane.shown; }
    const WaveLane& lane (int i) const noexcept { return lanes[(size_t) i].lane; }
    double drawnPosition (int i) const noexcept { return lanes[(size_t) i].head.shown; }
    int tilesDrawn() const noexcept { return tilesPainted; }                  // a frame that only moves adds none
    int playheadX() const noexcept { return wave.getX() + wave.getWidth() / 3; }
    juce::Rectangle<int> laneBounds (int i) const noexcept
    {
        if (! lanes[(size_t) i].lane.shown) return {};
        if (! lanes[(size_t) (1 - i)].lane.shown) return wave;
        return i == 0 ? wave.withHeight (wave.getHeight() / 2) : wave.withTrimmedTop (wave.getHeight() / 2);
    }
    double secondsAt (int i, int x) const noexcept
    { const auto& s = lanes[(size_t) i]; return s.head.shown + (x - playheadX()) / pixelsPerSongSecond (s.lane); }
    juce::Button& zoomButton (bool in) noexcept { return in ? closer : wider; }
    double secondsAcross() const noexcept { return kZooms[(size_t) zoom]; }
    void setZoom (int z)
    {
        zoom = juce::jlimit (0, (int) kZooms.size() - 1, z);
        closer.setEnabled (zoom > 0); wider.setEnabled (zoom + 1 < (int) kZooms.size());
        repaint();
    }

    // Called once per screen refresh. Asks for a repaint only when the picture moved.
    void advance (double elapsed)
    {
        for (int i = 0; i < 2; ++i)
        {
            auto& s = lanes[(size_t) i];
            if (! s.lane.shown || ! callbacks.readPosition) continue;
            s.settle = juce::jmax (0.0, s.settle - elapsed);          // a move is heard from the next audio block
            const double reported = callbacks.readPosition (s.lane.channel);
            if (s.settle <= 0.0 || std::abs (reported - s.head.shown) < SmoothHead::jump)
                s.head.advance (reported, s.lane.rate, elapsed, s.lane.playing);
            if (offsetFor (i) != s.drawnOffset) repaint (wave);
        }
    }

    void resized() override
    {
        namespace T = tokens;
        auto r = getLocalBounds();
        auto buttons = r.removeFromRight (kButtons).withTrimmedLeft (T::gap3);
        const int each = (buttons.getHeight() - T::gap1) / 2;
        closer.setBounds (buttons.removeFromTop (each));
        wider.setBounds (buttons.removeFromBottom (each));
        letters = r.removeFromLeft (kLetters);
        wave = r;
    }

    void paint (juce::Graphics& g) override
    {
        namespace T = tokens;
        g.fillAll (T::c (T::bgApp));
        const float scale = g.getInternalContext().getPhysicalPixelScaleFactor();
        if (g.clipRegionIntersects (letters))
            for (int i = 0; i < 2; ++i)
                if (lanes[(size_t) i].lane.shown)
                {
                    const auto b = laneBounds (i);
                    g.setColour (T::c (T::fgPrimary));
                    g.setFont (T::display (17.0f));
                    g.drawText (lanes[(size_t) i].lane.letter, letters.withY (b.getY()).withHeight (b.getHeight()), juce::Justification::centredLeft, false);
                }
        g.setColour (T::c (T::bgPanel));
        g.fillRect (wave);
        for (int i = 0; i < 2; ++i) if (lanes[(size_t) i].lane.shown) paintLane (g, i, scale);
        if (lanes[0].lane.shown && lanes[1].lane.shown)
        {
            g.setColour (T::c (T::bgApp));
            g.fillRect (wave.getX(), wave.getCentreY() - 1, wave.getWidth(), 1);
        }
        g.setColour (T::c (T::meterHot));
        g.fillRect (playheadX() - 1, wave.getY(), 2, wave.getHeight());
    }

    void mouseDown (const juce::MouseEvent& e) override { held = laneAt (e.getPosition()); dragged = 0.0; }
    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (held < 0 || ! e.mouseWasDraggedSinceMouseDown()) return;
        dragged = -e.getDistanceFromDragStartX() / pixelsPerSongSecond (lanes[(size_t) held].lane);
        repaint (wave);
    }
    // One move when you let go, not a hundred on the way: the channel keeps playing in
    // time until then, and the take holds a single jump.
    void mouseUp (const juce::MouseEvent& e) override
    {
        const int i = std::exchange (held, -1);
        const double by = std::exchange (dragged, 0.0);
        if (i < 0) return;
        auto& s = lanes[(size_t) i];
        if (! e.mouseWasDraggedSinceMouseDown()) { if (callbacks.onSelect) callbacks.onSelect (s.lane.channel); return; }
        moveLane (i, s.head.shown + by);
    }
    void moveLane (int i, double to)
    {
        auto& s = lanes[(size_t) i];
        if (! s.lane.shown || ! callbacks.onMove) return;
        to = juce::jlimit (0.0, juce::jmax (0.0, s.lane.total), to);
        callbacks.onMove (s.lane.channel, to);
        s.head.snap (to);
        s.settle = 0.1;
        repaint (wave);
    }

private:
    static constexpr int kLetters = 26, kButtons = 36, kTile = 256;
    struct Tile { int index = std::numeric_limits<int>::min(); juce::Image image; };
    struct Side
    {
        WaveLane lane;
        SmoothHead head;
        double settle = 0.0;
        juce::int64 drawnOffset = std::numeric_limits<juce::int64>::min();
        std::vector<Tile> tiles;
        std::shared_ptr<const WaveDetail> tileDetail;         // what the tiles were drawn from
        std::shared_ptr<const BeatGrid> tileGrid;
        std::array<bool, kNumStems> tileOn {};
        double tileRate = 0.0; float tileScale = 0.0f; int tileHeight = 0, tileShape = 0;
    };

    // The speed is drawn in 2% steps: sync that follows the beats moves it a little every
    // block, and an exact value would throw the cached tiles away on every frame.
    static double drawnRate (double rate) noexcept
    {
        const double step = std::log (1.02);
        return std::exp (std::round (std::log (juce::jlimit (0.25, 4.0, rate)) / step) * step);
    }
    double pixelsPerSongSecond (const WaveLane& l) const noexcept
    { return juce::jmax (1, wave.getWidth()) / (secondsAcross() * l.drawn); }
    // The picture's left edge in whole screen pixels, so a moving waveform stays sharp.
    juce::int64 offsetFor (int i) const noexcept
    {
        const auto& s = lanes[(size_t) i];
        const double at = s.head.shown + (i == held ? dragged : 0.0);
        return (juce::int64) std::llround (at * pixelsPerSongSecond (s.lane) * juce::jmax (1.0f, s.tileScale));
    }
    int laneAt (juce::Point<int> p) const { for (int i = 0; i < 2; ++i) if (laneBounds (i).contains (p)) return i; return -1; }
    void describe()
    {
        juce::StringArray names;
        for (const auto& s : lanes) if (s.lane.shown) names.add (s.lane.letter + ", " + s.lane.title);
        setDescription (names.joinIntoString (" against "));
    }

    void paintLane (juce::Graphics& g, int i, float scale)
    {
        namespace T = tokens;
        auto& s = lanes[(size_t) i];
        const auto area = laneBounds (i);
        if (area.isEmpty()) return;
        const int shape = lanes[0].lane.shown && lanes[1].lane.shown ? (i == 0 ? 1 : 2) : 0;    // 0 both ways, 1 up, 2 down
        const int needed = area.getWidth() / kTile + 2;
        if (s.tileDetail != s.lane.detail || s.tileGrid != s.lane.grid || s.tileOn != s.lane.on || (int) s.tiles.size() != needed
            || std::abs (s.tileRate - pixelsPerSongSecond (s.lane)) > 1.0e-9 || ! juce::exactlyEqual (s.tileScale, scale) || s.tileHeight != area.getHeight() || s.tileShape != shape)
        {
            juce::StringArray why;                    // kept for the contract test: what threw the tiles away
            if (s.tileDetail != s.lane.detail) why.add ("detail");
            if (s.tileGrid != s.lane.grid) why.add ("grid");
            if (s.tileOn != s.lane.on) why.add ("stems");
            if ((int) s.tiles.size() != needed) why.add ("width");
            if (std::abs (s.tileRate - pixelsPerSongSecond (s.lane)) > 1.0e-9) why.add ("speed");
            if (! juce::exactlyEqual (s.tileScale, scale)) why.add ("scale");
            if (s.tileHeight != area.getHeight() || s.tileShape != shape) why.add ("size");
            lastReset = why.joinIntoString (",");
            s.tileDetail = s.lane.detail; s.tileGrid = s.lane.grid; s.tileOn = s.lane.on;
            s.tileRate = pixelsPerSongSecond (s.lane); s.tileScale = scale; s.tileHeight = area.getHeight(); s.tileShape = shape;
            s.tiles.assign ((size_t) needed, {});
        }
        s.drawnOffset = offsetFor (i);
        if (s.lane.detail == nullptr)
        {
            g.setColour (T::c (T::fgMuted));
            g.setFont (T::ui (T::tSmall));
            g.drawText ("Drawing the waveform", area.withLeft (playheadX() + T::gap10), juce::Justification::centredLeft, true);
            return;
        }
        juce::Graphics::ScopedSaveState save (g);
        g.reduceClipRegion (area);
        const double left = (double) s.drawnOffset / scale - (playheadX() - area.getX());       // song pixels at the lane's left edge
        const int first = (int) std::floor (left / kTile);
        for (int k = first; k * (double) kTile < left + area.getWidth(); ++k)
        {
            auto& tile = s.tiles[(size_t) (((k % needed) + needed) % needed)];
            if (tile.index != k) { tile.index = k; tile.image = drawTile (s, k); ++tilesPainted; }
            g.drawImageTransformed (tile.image, juce::AffineTransform::scale (1.0f / scale)
                                                    .translated ((float) (area.getX() + k * (double) kTile - left), (float) area.getY()));
        }
    }

    juce::Image drawTile (const Side& s, int index) const
    {
        namespace T = tokens;
        const int h = s.tileHeight;
        juce::Image image (juce::Image::ARGB, juce::jmax (1, juce::roundToInt (kTile * s.tileScale)), juce::jmax (1, juce::roundToInt (h * s.tileScale)), true);
        juce::Graphics g (image);
        g.addTransform (juce::AffineTransform::scale (s.tileScale));
        const auto& d = *s.tileDetail;
        const double songPerPixel = 1.0 / s.tileRate, start = index * (double) kTile * songPerPixel;
        const bool separated = d.hasStems();
        const float reach = (float) h * (s.tileShape == 0 ? 0.5f : 1.0f) * 0.94f;
        auto column = [&] (int x, float peak, juce::Colour colour)
        {
            const float len = peak * reach;
            if (len < 0.3f) return;
            g.setColour (colour);
            if (s.tileShape == 0)      g.fillRect ((float) x, h * 0.5f - len, 1.0f, len * 2.0f);
            else if (s.tileShape == 1) g.fillRect ((float) x, (float) h - len, 1.0f, len);
            else                       g.fillRect ((float) x, 0.0f, 1.0f, len);
        };
        for (int x = 0; x < kTile; ++x)
        {
            const double t = start + x * songPerPixel;
            if (t < 0.0 || t >= d.seconds) continue;
            const double from = t * d.binsPerSecond, to = (t + songPerPixel) * d.binsPerSecond;
            if (! separated) { column (x, WaveDetail::peakBetween (d.mix, from, to), T::c (T::fgFaint)); continue; }
            // Each stem that is on, tallest behind, so every colour that plays can be seen.
            std::array<std::pair<float, int>, kNumStems> peaks;
            for (int k = 0; k < kNumStems; ++k)
                peaks[(size_t) k] = { s.tileOn[(size_t) k] ? WaveDetail::peakBetween (d.stems[(size_t) k], from, to) : 0.0f, k };
            std::sort (peaks.begin(), peaks.end(), [] (const auto& a, const auto& b) { return a.first > b.first; });
            for (const auto& [peak, stem] : peaks) column (x, peak, T::blockFill (stem));
        }
        if (s.tileGrid != nullptr && s.tileGrid->seconds.size() > 1)
        {
            const auto& b = s.tileGrid->seconds;
            const int meter = juce::jmax (1, s.tileGrid->meter);
            const double barPixels = meter * (b.back() - b.front()) / (double) (b.size() - 1) * s.tileRate;
            const int everyBars = barPixels >= 70.0 ? 1 : barPixels >= 18.0 ? 4 : 16;
            const double margin = 48.0 * songPerPixel;        // a number may start in the tile before
            for (auto it = std::lower_bound (b.begin(), b.end(), start - margin); it != b.end() && *it < start + (kTile + 2) * songPerPixel; ++it)
            {
                const int from = (int) (it - b.begin()) - s.tileGrid->firstDownbeat;
                const int inBar = ((from % meter) + meter) % meter, bar = (from - inBar) / meter + 1;
                const float x = (float) ((*it - start) * s.tileRate);
                if (inBar != 0)
                {
                    if (barPixels < 70.0) continue;
                    g.setColour (T::c (T::fgPrimary).withAlpha (0.22f));
                    g.fillRect (x - 0.5f, 0.0f, 1.0f, (float) h);
                    continue;
                }
                g.setColour (T::c (T::fgPrimary).withAlpha (0.75f));
                g.fillRect (x - 0.75f, 0.0f, 1.5f, (float) h);
                if (bar < 1 || (bar - 1) % everyBars != 0) continue;
                const auto label = juce::String (bar);
                const auto font = T::ui (T::tLabel, true);
                const float w = juce::GlyphArrangement::getStringWidth (font, label) + 6.0f;
                const auto box = juce::Rectangle<float> (x + 1.0f, s.tileShape == 2 ? (float) h - 13.0f : 0.0f, w, 13.0f);
                g.setColour (T::c (T::bgPanel).withAlpha (0.82f));
                g.fillRect (box);
                g.setColour (T::c (T::fgPrimary));
                g.setFont (font);
                g.drawText (label, box, juce::Justification::centred, false);
            }
        }
        return image;
    }

    std::array<Side, 2> lanes;
    juce::Rectangle<int> wave, letters;
    int zoom = 1, held = -1, tilesPainted = 0;
public:
    juce::String lastReset;                   // why the tiles were last thrown away
private:
    double dragged = 0.0;
    BlockButton closer { "+", BlockButton::Style::control }, wider { juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x92")), BlockButton::Style::control };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BlocksWaveView)
};

} // namespace stemdeck::blocks
