// Row pitch on Blocks Arrange (2026-12-17).
//
// "Pitch the bass down" after the take: a stem row is rendered again from its song with
// the row's semitones added to that stem's own pitch, through the same re-drive the
// tempo export uses (StemPrint.h, "Re-drive"), at the take's own tempo. So the pitch is
// one pass over the source, not a second process over the print. Per-stem pitch runs the
// player's granular key-lock path (DeckPlayer: Rubber Band cannot split stems), the same
// path the live per-stem pitch control takes.
//
// The render is written beside the print (ArrangementRecorderView::pitchedFile) and the
// row plays it once it exists (playedFile). Until then the row plays its print, the row
// says so, and exports wait (exportIsBusy). Undo is the row's pitch in the arrangement
// snapshot; a render for a pitch already used is kept and reused.
#include "MainPluginEditor.h"
#include "MainPluginEditorInternal.h"
#include "StemPrint.h"
#include "TempoTimeMap.h"

namespace sp = stemdeck::stemprint;
namespace blk = stemdeck::blocks;

namespace
{
juce::String signedSemitones (int st)
{
    const auto minus = juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x92"));
    return (st < 0 ? minus : st > 0 ? juce::String ("+") : juce::String()) + juce::String (std::abs (st)) + " st";
}

struct RenderJob final : juce::ThreadPoolJob
{
    RenderJob (sp::RenderSpec s, int stemIndex, juce::File out, std::shared_ptr<MainPluginEditor::RowPitchRender> r)
        : juce::ThreadPoolJob ("Row pitch"), spec (std::move (s)), stem (stemIndex), destination (std::move (out)), render (std::move (r)) {}
    JobStatus runJob() override
    {
        const auto partial = destination.getSiblingFile (destination.getFileNameWithoutExtension() + ".partial.flac");
        const bool ok = sp::renderStem (spec, stem, partial, [this] { return shouldExit(); },
                                        [this] (float p) { render->progress.store (p, std::memory_order_relaxed); });
        // Written aside and moved into place, so a quit mid-render never leaves a short file
        // where the row would play it.
        if (ok && partial.moveFileTo (destination)) render->state.store (1);
        else { partial.deleteFile(); render->why = shouldExit() ? "stopped" : "the render failed"; render->state.store (2); }
        return jobHasFinished;
    }
    sp::RenderSpec spec;
    int stem;
    juce::File destination;
    std::shared_ptr<MainPluginEditor::RowPitchRender> render;
};
} // namespace

juce::String MainPluginEditor::rowName (int lane) const
{
    const auto& clips = arrangementView.getClips();
    if (juce::isPositiveAndBelow (lane, ArrangementRecorderView::numEditableLanes))
        for (const auto& c : clips[(size_t) lane])
            if (c.performed != nullptr) return blk::stemName (c.performed->stem);
    const auto& name = arrangementView.getTrackState (lane).name;
    return name == "INPUT RAW" ? juce::String ("Mic") : name;
}

juce::String MainPluginEditor::rowPitchWhy (int lane) const
{
    if (! juce::isPositiveAndBelow (lane, ArrangementRecorderView::numEditableLanes)) return "No such row";
    const auto& clips = arrangementView.getClips()[(size_t) lane];
    bool any = false;
    for (const auto& c : clips)
    {
        if (! c.active) continue;
        if (c.performed == nullptr) return "Pitch works on stem rows. Split the take into stems first.";
        if (c.performed->channel == nullptr) return "This take was recorded before stems could be pitched after the take.";
        const auto& take = *c.performed->channel;
        if (take.redrive == nullptr && ! juce::File (take.redriveFile).existsAsFile())
            return "What this channel was told during the take is missing, so its stems cannot be rendered again.";
        any = true;
    }
    return any ? juce::String() : juce::String ("Nothing on this row to pitch");
}

juce::String MainPluginEditor::rowPitchBusy (int lane) const
{
    const int st = arrangementView.getLanePitch (lane);
    if (st == 0) return {};
    // Busy while any of its blocks has no render yet: running, or not started.
    float lowest = 1.0f; bool running = false;
    for (const auto& c : arrangementView.getClips()[(size_t) lane])
    {
        if (! c.active || c.performed == nullptr) continue;
        const auto file = ArrangementRecorderView::pitchedFile (c.file, st);
        const auto it = rowPitchRenders.find (file.getFullPathName());
        if (it != rowPitchRenders.end() && it->second->state.load() == 2) continue;      // failed: said, and plays its print
        if (it != rowPitchRenders.end() && it->second->state.load() == 1) continue;
        if (it == rowPitchRenders.end() && file.existsAsFile()) continue;
        running = true;
        lowest = juce::jmin (lowest, it != rowPitchRenders.end() ? it->second->progress.load() : 0.0f);
    }
    return running ? "Pitching " + rowName (lane).toLowerCase() + " " + signedSemitones (st) + ", "
                         + juce::String (juce::roundToInt (lowest * 100.0f)) + "%. It plays unpitched until then."
                   : juce::String();
}

bool MainPluginEditor::rowPitchPending (juce::String& what) const
{
    for (int lane = 0; lane < ArrangementRecorderView::numEditableLanes; ++lane)
        if (arrangementView.laneAudible (lane))
            if (const auto busy = rowPitchBusy (lane); busy.isNotEmpty())
            { what = busy.upToFirstOccurrenceOf (". It plays", false, false); return true; }
    return false;
}

void MainPluginEditor::ensureRowPitchRenders()
{
    for (int lane = 0; lane < ArrangementRecorderView::numEditableLanes; ++lane)
    {
        const int st = arrangementView.getLanePitch (lane);
        if (st == 0) continue;
        for (const auto& c : arrangementView.getClips()[(size_t) lane])
        {
            if (! c.active || c.performed == nullptr || c.performed->channel == nullptr) continue;
            const auto destination = ArrangementRecorderView::pitchedFile (c.file, st);
            const auto key = destination.getFullPathName();
            if (rowPitchRenders.count (key) != 0 || destination.existsAsFile()) continue;
            auto render = std::make_shared<RowPitchRender>();
            render->row = rowName (lane); render->semitones = st;
            rowPitchRenders[key] = render;

            const auto& take = *c.performed->channel;
            auto source = take.redrive;
            if (source == nullptr && take.redriveFile.isNotEmpty())
            {
                auto& cached = rowPitchSources[take.redriveFile];
                if (cached == nullptr) cached = sp::loadRedrive (juce::File (take.redriveFile));
                source = cached;
            }
            if (source == nullptr) { render->why = "what the channel was told is missing"; render->state.store (2); continue; }
            juce::String why;
            const stemdeck::offline::TempoTimeMap sameTempo;          // identity: the take's own tempo
            auto spec = processorRef.makeRedriveSpec (*source, c.performed->stem, sameTempo, why);
            if (why.isNotEmpty()) { render->why = why; render->state.store (2); continue; }
            addStemPitch (spec, c.performed->stem, st);
            if (rowPitchPool == nullptr) rowPitchPool = std::make_unique<juce::ThreadPool> (juce::ThreadPoolOptions{}.withThreadName ("Row pitch").withNumberOfThreads (2));
            rowPitchPool->addJob (new RenderJob (std::move (spec), c.performed->stem, destination, render), true);
        }
    }
}

void MainPluginEditor::serviceRowPitch()
{
    ensureRowPitchRenders();
    bool landed = false;
    for (auto& [file, render] : rowPitchRenders)
    {
        const int state = render->state.load();
        if (state == 0 || render->announced) continue;
        render->announced = true;
        if (state == 1) { landed = true; continue; }
        sayBlocks (render->row + " could not be pitched", "The render stopped: " + render->why + ". It plays at its own pitch.");
    }
    if (! landed) return;
    // Heard at once: the schedule is built again with the new files.
    restartArrangementIfPlaying();
    if (blocksArrange.isVisible()) blocksArrange.peaksChanged();
}

void MainPluginEditor::setRowPitch (int lane, int semitones)
{
    semitones = juce::jlimit (-12, 12, semitones);
    if (! juce::isPositiveAndBelow (lane, ArrangementRecorderView::numEditableLanes) || semitones == arrangementView.getLanePitch (lane)) return;
    if (const auto why = rowPitchWhy (lane); why.isNotEmpty()) { sayBlocks (rowName (lane) + " cannot be pitched", why); refreshBlocksArrange(); return; }
    const auto row = rowName (lane);
    editClips ("Pitch " + row.toLowerCase() + " " + signedSemitones (semitones), [&] (ArrangementRecorderView::LaneSnapshot& s)
    {
        s.allPitch[(size_t) lane] = semitones;
        return true;
    });
    ensureRowPitchRenders();
    const auto busy = rowPitchBusy (lane);
    sayBlocks (semitones == 0 ? row + " back at its own pitch" : row + " pitched " + signedSemitones (semitones),
               busy.isNotEmpty() ? busy : juce::String ("Its tempo stays. Cmd-Z brings it back."));
    refreshBlocksArrange();
}
