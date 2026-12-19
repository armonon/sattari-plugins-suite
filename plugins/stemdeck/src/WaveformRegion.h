#pragma once

// WaveformRegion — the focused deck's two-zone waveform (perform-screen §2).
//
//   Overview (top): the whole track as one horizontal waveform that never scrolls,
//   with structure regions shaded/labelled, a window box marking the detail slice,
//   and the playhead.
//
//   Detail (below): four SIDE-BY-SIDE VERTICAL stem columns (vox/drum/bass/other)
//   that scroll downward as the track plays, with a fixed horizontal "now" line, a
//   bar-number gutter, a beat grid, and always-visible stem labels. A muted stem's
//   column dims. A stems<->freq toggle flips the columns between per-stem colour and
//   a single amplitude waveform.
//
// The render path is isolated in drawStemColumn / drawOverview so it can later be
// swapped to a GPU peak-texture/shader path without touching layout or interaction.
// This CPU version is the structural first increment; live peak plumbing + GPU are
// the multi-week follow-on.

#include <juce_gui_basics/juce_gui_basics.h>
#include <vector>
#include <array>
#include "DesignTokens.h"

namespace stemdeck
{

class WaveformRegion : public juce::Component,
                       public juce::FileDragAndDropTarget,
                       public juce::SettableTooltipClient
{
public:
    enum class ColourMode { stems, frequency };
    static constexpr int kNumStems = 4;   // vox, drum, bass, other

    struct StructureRegion { float startNorm = 0.0f, endNorm = 0.0f; juce::String label; juce::Colour colour; };
    struct HotCue { float positionNorm = -1.0f; juce::Colour colour; int number = 0; };
    struct WarpMarkerView { int id = 0; float positionNorm = 0.0f; double projectBeat = 0.0; };
    struct BeatLineView { float positionNorm = 0.0f; double projectBeat = 0.0; bool downbeat = false; };

    WaveformRegion()
    {
        stemColour = { stemdeck::tokens::c (stemdeck::tokens::stemVox),   // VOX rose
                       stemdeck::tokens::c (stemdeck::tokens::stemDrm),   // DRM blue
                       stemdeck::tokens::c (stemdeck::tokens::stemBas),   // BAS teal
                       stemdeck::tokens::c (stemdeck::tokens::stemOth) };  // OTH neutral
        stemLabel  = { "Vocals", "Drums", "Bass", "Other" };
    }

    // ── Data (abs peaks 0..1 across the WHOLE track; same length per stem) ────────
    void setOverviewPeaks (std::vector<float> p) { overview = std::move (p); repaint(); }
    void setStemPeaks (int stem, std::vector<float> p)
    {
        if (juce::isPositiveAndBelow (stem, kNumStems))
        {
            auto& marks = clipPositions[(size_t) stem];
            marks.clear();
            int last = -1000;
            for (int i = 0; i < (int) p.size() && marks.size() < 64; ++i)
                if (p[(size_t) i] >= 0.985f
                    && i - last > juce::jmax (2, (int) p.size() / 200))
                {
                    marks.push_back ((float) i / (float) juce::jmax (1, (int) p.size() - 1));
                    last = i;
                }
            stems[(size_t) stem] = std::move (p);
            repaint();
        }
    }
    // Peaks are extracted once per load; the Blocks board draws from the same set.
    const std::vector<float>& getStemPeaks (int stem) const { return stems[(size_t) juce::jlimit (0, kNumStems - 1, stem)]; }
    void setStructure (std::vector<StructureRegion> s) { structure = std::move (s); repaint(); }

    // Key-over-time (§6.2 Phase 0): (normalised-position, camelotLabel, colour) segments
    // drawn as a thin strip in the overview so modulations are visible at a glance.
    struct KeyBand { float startNorm = 0.0f, endNorm = 0.0f; juce::String label; juce::Colour colour; };
    void setKeyBands (std::vector<KeyBand> k) { keyBands = std::move (k); repaint(); }
    void setStemMuted (int stem, bool m) { if (juce::isPositiveAndBelow (stem, kNumStems) && muted[(size_t) stem] != m) { muted[(size_t) stem] = m; repaint(); } }
    void setStemSoloed (int stem, bool on) { if (juce::isPositiveAndBelow (stem, kNumStems) && soloed[(size_t) stem] != on) { soloed[(size_t) stem] = on; repaint(); } }

    // Which separator is feeding the stem knobs right now. The knobs work the
    // instant a track loads; this says HOW WELL — the live crossover split, the
    // neural stems still arriving, or the finished neural set.
    enum class StemSource { none, live, preparing, neural };
    void setStemSource (StemSource source, float progress01 = 0.0f)
    {
        const int pct = juce::roundToInt (juce::jlimit (0.0f, 1.0f, progress01) * 100.0f);
        if (source == stemSource && pct == stemSourcePercent) return;
        stemSource = source; stemSourcePercent = pct; repaint();
    }
    StemSource getStemSource() const noexcept { return stemSource; }

    // Column header strip height: the tap target that kills/restores a stem.
    static constexpr int kStemHeaderHeight = 18;
    juce::Rectangle<int> stemHeaderRect (int stem) const
    {
        return juce::isPositiveAndBelow (stem, kNumStems)
            ? columnRects()[(size_t) stem].withHeight (kStemHeaderHeight) : juce::Rectangle<int>();
    }
    void setHotCues (std::array<HotCue, 8> c) { hotCues = std::move (c); repaint(); }
    void setWarpMarkers (std::vector<WarpMarkerView> markers)
    {
        bool changed = markers.size() != warpMarkers.size();
        for (size_t i = 0; ! changed && i < markers.size(); ++i)
            changed = markers[i].id != warpMarkers[i].id
                   || std::abs (markers[i].positionNorm - warpMarkers[i].positionNorm) > 0.00001f
                   || std::abs (markers[i].projectBeat - warpMarkers[i].projectBeat) > 0.00001;
        if (! changed) return;
        warpMarkers = std::move (markers);
        repaint();
    }
    void setBeatGridLines (std::vector<BeatLineView> lines)
    {
        beatLines = std::move (lines);
        repaint();
    }
    void setLoopRegion (float startNorm, float endNorm, bool active)
    {
        loopStart = juce::jlimit (0.0f, 1.0f, startNorm);
        loopEnd = juce::jlimit (loopStart, 1.0f, endNorm);
        loopActive = active;
        repaint();
    }
    void clearLoopRegion() { loopStart = loopEnd = -1.0f; loopActive = false; repaint(); }

    void setPlayheadNorm (float p)
    {
        const float next = juce::jlimit (0.0f, 1.0f, p);
        if (std::abs (next - playhead) <= 0.00001f) return;
        playhead = next;
        repaint();
    }
    void setTotalSeconds (double s)
    {
        if (std::abs (s - totalSec) <= 0.0001) return;
        totalSec = s;
        repaint();
    }
    void setBpm (double b)
    {
        const double next = b > 0.0 ? b : bpm;
        if (std::abs (next - bpm) <= 0.0001) return;
        bpm = next;
        repaint();
    }
    void setZoomBars (int bars)      { zoomBars = juce::jlimit (4, 16, bars); repaint(); }
    void setColourMode (ColourMode m){ colourMode = m; repaint(); }

    int  getZoomBars() const { return zoomBars; }
    ColourMode getColourMode() const { return colourMode; }

    // Local x/width of the four stem columns (VOX/DRM/BAS/OTH), so the host can dock a
    // gain knob directly under each column (§3 spatial alignment). Mirrors paint()'s
    // detail-zone layout.
    std::array<juce::Rectangle<int>, kNumStems> columnRects() const
    {
        auto b = getLocalBounds();
        b.removeFromTop (30);   // top strip (overview + toggle + zoom)
        b.removeFromTop (2);
        auto detail = b.reduced (4, 2);
        detail.removeFromLeft (24);   // bar-number gutter
        const int colGap = 4;
        const int colW = (detail.getWidth() - colGap * (kNumStems - 1)) / kNumStems;
        std::array<juce::Rectangle<int>, kNumStems> out;
        for (int s = 0; s < kNumStems; ++s)
        {
            out[(size_t) s] = detail.removeFromLeft (colW);
            if (s < kNumStems - 1) detail.removeFromLeft (colGap);
        }
        return out;
    }

    // Drag-to-load: keeps a loaded deck droppable even though the region replaced
    // the flat WaveformDisplay drop target.
    std::function<void (const juce::StringArray&)> onFilesDropped;
    std::function<void (float)> onSeekNorm;   // overview click -> jump the playhead (0..1)
    // Tap a column header to kill/restore that stem (djay-style); Option- or
    // right-click solos it. Column index is DISPLAY order (VOX, DRM, BAS, OTH).
    std::function<void (int column, bool solo)> onStemHeaderClicked;
    std::function<void (float)> onSetDownbeatNorm; // Option-click overview -> grid anchor
    std::function<void()> onBeginWarpEdit;
    // Drag a detailed beat line, or Shift-click the overview, to add an anchor.
    std::function<int (float)> onAddWarpMarkerNorm;
    std::function<void (int, float)> onMoveWarpMarkerNorm;
    std::function<void (int)> onRemoveWarpMarker;

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (onStemHeaderClicked)
            for (int stem = 0; stem < kNumStems; ++stem)
                if (stemHeaderRect (stem).contains (e.getPosition()))
                {
                    onStemHeaderClicked (stem, e.mods.isAltDown() || e.mods.isPopupMenu());
                    return;
                }
        if (detailRect.contains (e.getPosition()))
        {
            float t0, t1; visibleWindow (t0, t1);
            const float span = juce::jmax (0.0001f, t1 - t0);
            int nearestBeat = -1;
            float nearestPixels = 8.0f;
            for (int index = 0; index < (int) beatLines.size(); ++index)
            {
                const auto& line = beatLines[(size_t) index];
                if (line.positionNorm < t0 || line.positionNorm > t1) continue;
                const float y = detailRect.getY()
                              + (line.positionNorm - t0) / span * detailRect.getHeight();
                const float distance = std::abs (y - (float) e.y);
                if (distance < nearestPixels)
                { nearestPixels = distance; nearestBeat = index; }
            }
            if (nearestBeat >= 0 && e.mods.isAltDown())
            {
                const auto norm = beatLines[(size_t) nearestBeat].positionNorm;
                if (onSetDownbeatNorm) onSetDownbeatNorm (norm);
                return;
            }
            if (e.mods.isShiftDown() && ! e.mods.isPopupMenu() && onAddWarpMarkerNorm)
            {
                const float norm = nearestBeat >= 0
                    ? beatLines[(size_t) nearestBeat].positionNorm
                    : juce::jlimit (0.0f, 1.0f,
                        t0 + (float) (e.y - detailRect.getY())
                           / (float) juce::jmax (1, detailRect.getHeight()) * span);
                if (onBeginWarpEdit) onBeginWarpEdit();
                draggingWarpId = onAddWarpMarkerNorm (norm);
                draggingBeatLine = nearestBeat;
                setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
                return;
            }
            if (! e.mods.isPopupMenu() && onSeekNorm)
            {
                scrubbing = true;
                scrubbingDetail = true;
                const float norm = juce::jlimit (0.0f, 1.0f,
                    t0 + (float) (e.y - detailRect.getY())
                       / (float) juce::jmax (1, detailRect.getHeight()) * span);
                setPlayheadNorm (norm);
                onSeekNorm (norm);
                setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
            }
            return;
        }
        if (! overviewRect.contains (e.getPosition())) return;
        const float norm = juce::jlimit (0.0f, 1.0f,
            (float) (e.x - overviewRect.getX())
                / (float) juce::jmax (1, overviewRect.getWidth()));
        int nearest = -1;
        float nearestPixels = 8.0f;
        for (const auto& marker : warpMarkers)
        {
            const float distance = std::abs (
                overviewRect.getX() + marker.positionNorm * overviewRect.getWidth()
                - (float) e.x);
            if (distance < nearestPixels) { nearestPixels = distance; nearest = marker.id; }
        }
        if (nearest >= 0 && e.mods.isPopupMenu())
        {
            if (onBeginWarpEdit) onBeginWarpEdit();
            if (onRemoveWarpMarker) onRemoveWarpMarker (nearest);
            return;
        }
        if (nearest >= 0 && e.mods.isShiftDown())
        {
            if (onBeginWarpEdit) onBeginWarpEdit();
            draggingWarpId = nearest;
            setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
            return;
        }
        if (e.mods.isShiftDown() && onAddWarpMarkerNorm)
        {
            if (onBeginWarpEdit) onBeginWarpEdit();
            draggingWarpId = onAddWarpMarkerNorm (norm);
            return;
        }
        if (! e.mods.isPopupMenu() && onSeekNorm)
        {
            scrubbing = true;
            scrubbingDetail = false;
            setPlayheadNorm (norm);
            onSeekNorm (norm);
            setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
        }
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (scrubbing)
        {
            float norm = 0.0f;
            if (scrubbingDetail)
            {
                float t0, t1; visibleWindow (t0, t1);
                norm = juce::jlimit (0.0f, 1.0f,
                    t0 + (float) (e.y - detailRect.getY())
                       / (float) juce::jmax (1, detailRect.getHeight()) * (t1 - t0));
            }
            else
            {
                norm = juce::jlimit (0.0f, 1.0f,
                    (float) (e.x - overviewRect.getX())
                        / (float) juce::jmax (1, overviewRect.getWidth()));
            }
            setPlayheadNorm (norm);
            if (onSeekNorm) onSeekNorm (norm);
            return;
        }
        if (draggingWarpId < 0) return;
        float norm = 0.0f;
        if (draggingBeatLine >= 0 && ! detailRect.isEmpty())
        {
            float t0, t1; visibleWindow (t0, t1);
            norm = juce::jlimit (0.0f, 1.0f,
                t0 + (float) (e.y - detailRect.getY())
                   / (float) juce::jmax (1, detailRect.getHeight()) * (t1 - t0));
            if (juce::isPositiveAndBelow (draggingBeatLine, (int) beatLines.size()))
                beatLines[(size_t) draggingBeatLine].positionNorm = norm;
        }
        else
        {
            if (overviewRect.isEmpty()) return;
            norm = juce::jlimit (0.0f, 1.0f,
                (float) (e.x - overviewRect.getX())
                    / (float) juce::jmax (1, overviewRect.getWidth()));
        }
        for (auto& marker : warpMarkers)
            if (marker.id == draggingWarpId) marker.positionNorm = norm;
        if (onMoveWarpMarkerNorm) onMoveWarpMarkerNorm (draggingWarpId, norm);
        repaint();
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (scrubbing)
        {
            mouseDrag (e);
            scrubbing = false;
            setMouseCursor (juce::MouseCursor::NormalCursor);
            return;
        }
        if (draggingWarpId >= 0)
        {
            mouseDrag (e);
            draggingWarpId = -1;
            draggingBeatLine = -1;
            setMouseCursor (juce::MouseCursor::NormalCursor);
            return;
        }
        const auto p = e.getPosition();
        if (toggleRect.contains (p))
        {
            setColourMode (p.x < toggleRect.getCentreX() ? ColourMode::stems : ColourMode::frequency);
            return;
        }
        if (zoomRect.contains (p))
        {
            const int opts[] = { 4, 8, 16 };
            const int idx = juce::jlimit (0, 2, (p.x - zoomRect.getX()) * 3 / juce::jmax (1, zoomRect.getWidth()));
            setZoomBars (opts[idx]);
            return;
        }
        if (overviewRect.contains (p))
        {
            const float norm = juce::jlimit (
                0.0f, 1.0f,
                (float) (p.x - overviewRect.getX())
                    / (float) juce::jmax (1, overviewRect.getWidth()));
            if (e.mods.isAltDown() && onSetDownbeatNorm)
                onSetDownbeatNorm (norm);
            else if (onSeekNorm)
                onSeekNorm (norm);
        }
    }
    bool isInterestedInFileDrag (const juce::StringArray& files) override
    {
        for (const auto& f : files)
            if (f.endsWithIgnoreCase (".wav") || f.endsWithIgnoreCase (".aif") || f.endsWithIgnoreCase (".aiff")
                || f.endsWithIgnoreCase (".mp3") || f.endsWithIgnoreCase (".flac") || f.endsWithIgnoreCase (".m4a")
                || f.endsWithIgnoreCase (".ogg"))
                return true;
        return false;
    }
    void fileDragEnter (const juce::StringArray&, int, int) override { dragOver = true; repaint(); }
    void fileDragExit (const juce::StringArray&) override            { dragOver = false; repaint(); }
    void filesDropped (const juce::StringArray& files, int, int) override
    {
        dragOver = false; repaint();
        if (onFilesDropped) onFilesDropped (files);
    }
    juce::Rectangle<int> toggleBounds() const { return toggleRect; }
    juce::Rectangle<int> overviewBounds() const { return overviewRect; }

    // Window (normalised 0..1) currently shown in the detail zone.
    void visibleWindow (float& t0, float& t1) const
    {
        const double barSec  = bpm > 0 ? (60.0 / bpm) * 4.0 : 2.0;   // one 4/4 bar
        const double winFrac = totalSec > 0 ? (barSec * zoomBars) / totalSec : 0.1;
        // Asymmetric around the playhead so it maps to the fixed "now" line (kNowFrac
        // of the window is history above the line, the rest is upcoming below).
        t0 = (float) juce::jlimit (0.0, 1.0, (double) playhead - kNowFrac * winFrac);
        t1 = (float) juce::jlimit (0.0, 1.0, (double) playhead + (1.0 - kNowFrac) * winFrac);
        if (t1 <= t0) t1 = juce::jmin (1.0f, t0 + 0.02f);
    }

    void paint (juce::Graphics& g) override
    {
        auto b = getLocalBounds();
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::bgApp));
        g.fillRoundedRectangle (b.toFloat(), 6.0f);

        // ── Top strip: overview + toggle + zoom ────────────────────────────────
        auto top = b.removeFromTop (30);
        toggleRect = top.removeFromRight (86).reduced (3);
        zoomRect = top.removeFromRight (96).reduced (3);
        const auto sourceRect = stemSource == StemSource::none || top.getWidth() < 220
                              ? juce::Rectangle<int>() : top.removeFromRight (62).reduced (3);
        overviewRect = top.reduced (4, 3);
        drawOverview (g, overviewRect.toFloat());
        drawToggle (g, toggleRect);
        drawZoom (g, zoomRect);
        drawStemSource (g, sourceRect);

        // ── Detail: bar gutter + four vertical stem columns ────────────────────
        b.removeFromTop (2);
        auto detail = b.reduced (4, 2);
        auto gutter = detail.removeFromLeft (24);
        detailRect = detail;
        drawGutter (g, gutter);

        const int colGap = 4;
        const int colW = (detail.getWidth() - colGap * (kNumStems - 1)) / kNumStems;
        for (int s = 0; s < kNumStems; ++s)
        {
            auto col = detail.removeFromLeft (colW);
            if (s < kNumStems - 1) detail.removeFromLeft (colGap);
            drawStemColumn (g, col, s);
        }

        // "now" line across all columns (fixed vertical position).
        const float nowY = (float) (b.getY() + b.getHeight() * kNowFrac);
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgPrimary).withAlpha (0.9f));
        g.fillRect ((float) (b.getX() + 24), nowY - 0.5f, (float) (b.getWidth() - 24), 1.5f);

        float nextCue = 2.0f;
        for (const auto& cue : hotCues)
            if (cue.positionNorm > playhead)
                nextCue = juce::jmin (nextCue, cue.positionNorm);
        if (nextCue <= 1.0f && totalSec > 0.0)
        {
            const double until = (nextCue - playhead) * totalSec;
            g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgTertiary));
            g.setFont (tokens::numeric (tokens::tCaption));
            g.drawText ("next cue " + juce::String (until, 1) + "s",
                        b.withHeight (12).withY ((int) nowY - 14).reduced (4, 0),
                        juce::Justification::centredRight);
        }

        if (dragOver)
        {
            g.setColour (stemdeck::tokens::c (stemdeck::tokens::deckA).withAlpha (0.12f));
            g.fillRoundedRectangle (getLocalBounds().toFloat(), stemdeck::tokens::radiusWell);
        }
    }

private:
    static constexpr float kNowFrac = 0.62f;   // played above, upcoming below

    static float sampleAt (const std::vector<float>& p, float norm)
    {
        if (p.empty()) return 0.0f;
        const int idx = juce::jlimit (0, (int) p.size() - 1, (int) std::round (norm * (float) (p.size() - 1)));
        return p[(size_t) idx];
    }

    static juce::String clockText (double seconds)
    {
        const int total = juce::jmax (0, (int) std::round (seconds));
        return juce::String (total / 60) + ":"
             + juce::String (total % 60).paddedLeft ('0', 2);
    }

    void drawOverview (juce::Graphics& g, juce::Rectangle<float> r)
    {
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::bgPanel2));
        g.fillRoundedRectangle (r, 3.0f);

        if (loopStart >= 0.0f && loopEnd > loopStart)
        {
            auto loop = r.withX (r.getX() + loopStart * r.getWidth())
                         .withWidth ((loopEnd - loopStart) * r.getWidth());
            g.setColour (tokens::c (tokens::deckA).withAlpha (loopActive ? 0.20f : 0.08f));
            g.fillRect (loop);
        }

        // Structure regions (shaded + labelled).
        for (const auto& s : structure)
        {
            auto seg = r.withX (r.getX() + s.startNorm * r.getWidth())
                        .withWidth ((s.endNorm - s.startNorm) * r.getWidth());
            g.setColour (s.colour.withAlpha (0.18f));
            g.fillRect (seg);
            g.setColour (s.colour.withAlpha (0.9f));
            g.setFont (juce::FontOptions (8.0f, juce::Font::bold));
            g.drawText (s.label, seg.toNearestInt(), juce::Justification::centred);
        }

        // Whole-track amplitude waveform (mirrored). Frequency colouring needs
        // spectral bins we don't have yet, so freq mode is a neutral amplitude view.
        const float cy = r.getCentreY();
        const int n = juce::jmax (1, (int) r.getWidth());
        juce::Path wave;
        for (int x = 0; x < n; ++x)
        {
            const float norm = (float) x / (float) n;
            const float a = sampleAt (overview, norm) * (r.getHeight() * 0.48f);
            const float px = r.getX() + (float) x;
            wave.addLineSegment ({ px, cy - a, px, cy + a }, 1.0f);
        }
        g.setColour (colourMode == ColourMode::stems ? stemdeck::tokens::c (stemdeck::tokens::deckA).withAlpha (0.65f)
                                                     : stemdeck::tokens::c (stemdeck::tokens::fgSecondary).withAlpha (0.6f));
        g.fillPath (wave);

        // Window box for the detail slice.
        float t0, t1; visibleWindow (t0, t1);
        auto win = r.withX (r.getX() + t0 * r.getWidth()).withWidth (juce::jmax (2.0f, (t1 - t0) * r.getWidth()));
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgPrimary).withAlpha (0.12f));
        g.fillRect (win);
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgPrimary).withAlpha (0.6f));
        g.drawRect (win, 1.0f);

        // Key-over-time strip along the bottom of the overview: one segment per key,
        // labelled at each change so modulations read at a glance (§6.2 Phase 0).
        if (! keyBands.empty())
        {
            auto strip = r.removeFromBottom (9.0f);
            for (const auto& k : keyBands)
            {
                auto seg = strip.withX (strip.getX() + k.startNorm * strip.getWidth())
                                .withWidth (juce::jmax (1.0f, (k.endNorm - k.startNorm) * strip.getWidth()));
                g.setColour (k.colour.withAlpha (0.55f));
                g.fillRect (seg);
                if (seg.getWidth() > 16.0f)
                {
                    g.setColour (stemdeck::tokens::c (stemdeck::tokens::bgApp));
                    g.setFont (juce::FontOptions (7.5f, juce::Font::bold));
                    g.drawText (k.label, seg.toNearestInt(), juce::Justification::centred);
                }
            }
        }

        // Playhead.
        const float px = r.getX() + playhead * r.getWidth();
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::warn2));
        g.fillRect (px - 0.5f, r.getY(), 1.0f, r.getHeight());

        for (const auto& cue : hotCues)
        {
            if (cue.positionNorm < 0.0f) continue;
            const float x = r.getX() + cue.positionNorm * r.getWidth();
            g.setColour (cue.colour);
            g.fillRect (x, r.getY(), 1.0f, r.getHeight());
            juce::Path flag;
            flag.addTriangle (x, r.getY(), x + 6.0f, r.getY(), x, r.getY() + 6.0f);
            g.fillPath (flag);
        }

        if (totalSec > 0.0)
        {
            const auto text = clockText ((double) playhead * totalSec)
                            + " / " + clockText (totalSec);
            auto timeBox = r.toNearestInt().removeFromRight (72).removeFromTop (12);
            g.setColour (tokens::c (tokens::bgApp).withAlpha (0.78f));
            g.fillRoundedRectangle (timeBox.toFloat(), 2.5f);
            g.setColour (tokens::c (tokens::fgPrimary));
            g.setFont (tokens::numeric (8.0f, true));
            g.drawText (text, timeBox.reduced (3, 0), juce::Justification::centredRight);
        }

        // User warp anchors. Their project beat stays fixed while the diamond can
        // be dragged to the source transient that should land on it.
        for (const auto& marker : warpMarkers)
        {
            const float x = r.getX() + marker.positionNorm * r.getWidth();
            g.setColour (tokens::c (tokens::warn2).withAlpha (0.85f));
            g.fillRect (x - 0.5f, r.getY(), 1.0f, r.getHeight());
            juce::Path diamond;
            diamond.startNewSubPath (x, r.getY());
            diamond.lineTo (x + 4.0f, r.getY() + 4.0f);
            diamond.lineTo (x, r.getY() + 8.0f);
            diamond.lineTo (x - 4.0f, r.getY() + 4.0f);
            diamond.closeSubPath();
            g.fillPath (diamond);
        }
    }

    void drawStemSource (juce::Graphics& g, juce::Rectangle<int> r)
    {
        if (r.isEmpty()) return;
        using namespace stemdeck::tokens;
        juce::String text; juce::Colour tone;
        switch (stemSource)
        {
            case StemSource::live:      text = "LIVE";  tone = c (fgSecondary); break;
            case StemSource::preparing: text = "AI " + juce::String (stemSourcePercent) + "%"; tone = c (warn2); break;
            case StemSource::neural:    text = "AI";    tone = c (deckA); break;
            case StemSource::none:      return;
        }
        g.setColour (tone.withAlpha (0.14f));
        g.fillRoundedRectangle (r.toFloat(), 4.0f);
        g.setColour (tone);
        g.setFont (juce::FontOptions (9.0f, juce::Font::bold));
        g.drawText (text, r, juce::Justification::centred);
    }

    void drawStemColumn (juce::Graphics& g, juce::Rectangle<int> col, int stem)
    {
        const bool isMuted = muted[(size_t) stem];
        const float dim = isMuted ? 0.4f : 1.0f;
        auto rf = col.toFloat();
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::bgPanel2));
        g.fillRoundedRectangle (rf, 3.0f);

        // Header: a tap target, drawn as one. Lit in the stem colour while the
        // stem plays, hollow + "OFF" while killed, ringed while soloed.
        {
            auto header = col.removeFromTop (kStemHeaderHeight).reduced (2, 2).toFloat();
            const auto colour = stemColour[(size_t) stem];
            // Soloed reads as a stronger tone step, not a ring.
            g.setColour (isMuted ? stemdeck::tokens::c (stemdeck::tokens::bgControl)
                                 : colour.withAlpha (soloed[(size_t) stem] ? 0.42f : 0.20f));
            g.fillRoundedRectangle (header, 3.0f);
            g.setColour (isMuted ? stemdeck::tokens::c (stemdeck::tokens::fgMuted) : colour);
            g.setFont (juce::FontOptions (9.5f, juce::Font::bold));
            g.drawText (isMuted ? stemLabel[(size_t) stem] + " off" : stemLabel[(size_t) stem],
                        header, juce::Justification::centred);
        }

        auto body = col.toFloat();
        const auto& peaks = stems[(size_t) stem];
        float t0, t1; visibleWindow (t0, t1);
        if (loopStart >= 0.0f && loopEnd > loopStart
            && loopEnd >= t0 && loopStart <= t1)
        {
            const float span = juce::jmax (0.0001f, t1 - t0);
            const float y0 = body.getY() + juce::jlimit (0.0f, 1.0f,
                (loopStart - t0) / span) * body.getHeight();
            const float y1 = body.getY() + juce::jlimit (0.0f, 1.0f,
                (loopEnd - t0) / span) * body.getHeight();
            g.setColour (tokens::c (tokens::deckA).withAlpha (loopActive ? 0.15f : 0.06f));
            g.fillRect (body.withY (y0).withHeight (juce::jmax (1.0f, y1 - y0)));
        }
        const float cx = body.getCentreX();
        const float maxHalf = body.getWidth() * 0.46f;

        // Vertical waveform: time runs top->bottom, playhead maps to the now-line.
        const juce::Colour wc = (colourMode == ColourMode::stems ? stemColour[(size_t) stem]
                                                                 : stemdeck::tokens::c (stemdeck::tokens::fgSecondary))
                                    .withMultipliedAlpha (dim);
        g.setColour (wc);
        const int rows = juce::jmax (1, (int) body.getHeight());
        for (int y = 0; y < rows; ++y)
        {
            const float rowNorm = (float) y / (float) rows;               // 0 top .. 1 bottom
            const float tnorm   = t0 + rowNorm * (t1 - t0);               // track position
            const float a = sampleAt (peaks, tnorm) * maxHalf;
            const float py = body.getY() + (float) y;
            g.fillRect (cx - a, py, a * 2.0f, 1.0f);
        }

        // Beat grid across the column.
        drawGrid (g, body, t0, t1, dim * 0.35f);

        for (const float pos : clipPositions[(size_t) stem])
            if (pos >= t0 && pos <= t1)
            {
                const float y = body.getY() + (pos - t0)
                              / juce::jmax (0.0001f, t1 - t0) * body.getHeight();
                g.setColour (tokens::c (tokens::meterHot).withAlpha (0.95f));
                g.fillRect (body.getRight() - 3.0f, y - 1.0f, 3.0f, 2.0f);
            }
    }

    void drawGrid (juce::Graphics& g, juce::Rectangle<float> body, float t0, float t1, float alpha)
    {
        if (! beatLines.empty())
        {
            for (const auto& line : beatLines)
                if (line.positionNorm >= t0 && line.positionNorm <= t1)
                {
                    const float py = body.getY() + (line.positionNorm - t0)
                                   / juce::jmax (0.0001f, t1 - t0) * body.getHeight();
                    g.setColour ((line.downbeat ? tokens::c (tokens::deckA)
                                                : tokens::c (tokens::borderSubtle))
                                     .withAlpha (line.downbeat ? alpha * 2.6f : alpha));
                    g.fillRect (body.getX(), py, body.getWidth(),
                                line.downbeat ? 1.5f : 0.5f);
                }
            return;
        }

        // Analysis may still be loading. Keep a temporary even grid rather than
        // showing an empty editor, then replace it with the corrected map.
        if (bpm <= 0 || totalSec <= 0) return;
        const double beatSec = 60.0 / bpm;
        const double startSec = (double) t0 * totalSec;
        const double winSec = (double) (t1 - t0) * totalSec;
        for (double t = std::ceil (startSec / beatSec) * beatSec;
             t < startSec + winSec; t += beatSec)
        {
            const float py = body.getY() + (float) ((t - startSec) / winSec) * body.getHeight();
            g.setColour (tokens::c (tokens::borderSubtle).withAlpha (alpha));
            g.fillRect (body.getX(), py, body.getWidth(), 0.5f);
        }
    }

    void drawGutter (juce::Graphics& g, juce::Rectangle<int> gutter)
    {
        float t0, t1; visibleWindow (t0, t1);
        if (! beatLines.empty())
        {
            int barNumber = 1;
            g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
            for (const auto& line : beatLines)
            {
                if (! line.downbeat) continue;
                if (line.positionNorm < t0) { ++barNumber; continue; }
                if (line.positionNorm > t1) break;
                const int y = gutter.getY() + 13 + (int) ((line.positionNorm - t0)
                            / juce::jmax (0.0001f, t1 - t0) * (gutter.getHeight() - 13));
                g.setColour (tokens::c (tokens::deckA));
                g.drawText (juce::String (barNumber++), gutter.getX(), y - 6,
                            gutter.getWidth() - 2, 12,
                            juce::Justification::centredRight);
            }
            return;
        }
        if (bpm <= 0 || totalSec <= 0) return;
        const double barSec  = (60.0 / bpm) * 4.0;
        const double startSec = (double) t0 * totalSec;
        const double winSec   = (double) (t1 - t0) * totalSec;
        const double firstBar = std::ceil (startSec / barSec) * barSec;
        g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
        for (double t = firstBar; t < startSec + winSec; t += barSec)
        {
            const float rn = (float) ((t - startSec) / winSec);
            const int y = gutter.getY() + 13 + (int) (rn * (gutter.getHeight() - 13));
            const int barNo = (int) std::round (t / barSec) + 1;
            g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgMuted));
            g.drawText (juce::String (barNo), gutter.getX(), y - 6, gutter.getWidth() - 2, 12,
                        juce::Justification::centredRight);
        }
    }

    void drawToggle (juce::Graphics& g, juce::Rectangle<int> r)
    {
        auto rf = r.toFloat();
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::bgControl));
        g.fillRoundedRectangle (rf, 4.0f);
        auto half = r.withWidth (r.getWidth() / 2);
        auto drawHalf = [&] (juce::Rectangle<int> h, const juce::String& t, bool on)
        {
            if (on) { g.setColour (stemdeck::tokens::c (stemdeck::tokens::deckA).withAlpha (0.22f)); g.fillRoundedRectangle (h.toFloat().reduced (1), 3.0f); }
            g.setColour (on ? stemdeck::tokens::c (stemdeck::tokens::deckA) : stemdeck::tokens::c (stemdeck::tokens::fgTertiary));
            g.setFont (juce::FontOptions (9.0f, juce::Font::bold));
            g.drawText (t, h, juce::Justification::centred);
        };
        drawHalf (half, "stems", colourMode == ColourMode::stems);
        drawHalf (half.withX (half.getRight()), "freq", colourMode == ColourMode::frequency);
    }

    void drawZoom (juce::Graphics& g, juce::Rectangle<int> r)
    {
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgTertiary));
        g.setFont (juce::FontOptions (9.0f, juce::Font::bold));
        const int opts[] = { 4, 8, 16 };
        const int w = r.getWidth() / 3;
        for (int i = 0; i < 3; ++i)
        {
            auto cell = r.withX (r.getX() + i * w).withWidth (w);
            const bool on = zoomBars == opts[i];
            if (on) { g.setColour (stemdeck::tokens::c (stemdeck::tokens::borderSubtle)); g.fillRoundedRectangle (cell.toFloat().reduced (1), 3.0f); }
            g.setColour (on ? stemdeck::tokens::c (stemdeck::tokens::fgPrimary) : stemdeck::tokens::c (stemdeck::tokens::fgMuted));
            g.drawText (juce::String (opts[i]), cell, juce::Justification::centred);
        }
    }

    std::vector<float> overview;
    std::array<std::vector<float>, kNumStems> stems;
    std::array<std::vector<float>, kNumStems> clipPositions;
    std::array<juce::Colour, kNumStems> stemColour;
    std::array<juce::String, kNumStems> stemLabel;
    std::array<bool, kNumStems> soloed {};
    StemSource stemSource = StemSource::none;
    int stemSourcePercent = 0;
    std::array<bool, kNumStems> muted { { false, false, false, false } };
    std::vector<StructureRegion> structure;
    std::vector<KeyBand> keyBands;
    std::array<HotCue, 8> hotCues {};
    std::vector<WarpMarkerView> warpMarkers;
    std::vector<BeatLineView> beatLines;

    float  playhead = 0.0f;
    float  loopStart = -1.0f, loopEnd = -1.0f;
    bool   loopActive = false;
    double totalSec = 0.0, bpm = 124.0;
    int    zoomBars = 8;
    ColourMode colourMode = ColourMode::stems;
    bool   dragOver = false;
    int    draggingWarpId = -1;
    int    draggingBeatLine = -1;
    bool   scrubbing = false;
    bool   scrubbingDetail = false;
    juce::Rectangle<int> toggleRect, overviewRect, zoomRect, detailRect;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (WaveformRegion)
};

} // namespace stemdeck
