// Tempo link in the processor: the switch, the tempo both ways, and the audio thread's
// clock moves. What the link does and why is in TempoLink.h.
#include "MainPluginProcessor.h"

void MainPluginProcessor::setTempoLinkEnabled (bool shouldBeOn)
{
    if (shouldBeOn == tempoLink.isEnabled()) return;
    linkParamSeen = getFloatParam ("masterBpm");
    tempoLink.setEnabled (shouldBeOn, (double) linkParamSeen);
    linkTempoSeen = tempoLink.tempo();
}

// Message thread, 30 Hz. Whoever moved last sets the tempo, here or in another app.
void MainPluginProcessor::serviceTempoLink()
{
    if (! tempoLink.isEnabled()) return;
    if (const float ours = getFloatParam ("masterBpm"); std::abs (ours - linkParamSeen) > 1.0e-4f)
    {
        linkParamSeen = ours;
        tempoLink.setTempo ((double) ours);
        linkTempoSeen = tempoLink.tempo();
        return;
    }
    const double theirs = tempoLink.tempo();
    if (std::abs (theirs - linkTempoSeen) < 1.0e-4) return;
    linkTempoSeen = theirs;
    // Outside our range the project keeps its limit; the others keep their tempo.
    if (auto* p = apvts.getParameter ("masterBpm"))
        p->setValueNotifyingHost (p->convertTo0to1 ((float) juce::jlimit (40.0, 240.0, theirs)));
    linkParamSeen = getFloatParam ("masterBpm");   // as stored: its rounding is not a move of ours
}

// Audio thread, before the clock moves on: at most one correction, applied to it here.
MainPluginProcessor::LinkBlock MainPluginProcessor::followTempoLink (double bpm, bool audible, int frames) noexcept
{
    LinkBlock b;
    // A host that is playing has its own clock, and is on the link itself if it wants to be.
    b.on = tempoLink.isEnabled() && ! sync.drivenByHost();
    b.changed = b.on != linkClockOn;
    linkClockOn = b.on;
    if (b.changed) sync.setPosition (sync.nextBeat(), b.on);   // same place; runs in silence while linked
    if (! b.on || b.changed) return b;
    b.shiftBefore = sync.shiftLeft();
    b.fastBefore = sync.shiftIsFast();
    b.move = tempoLink.follow (sync.nextBeat(), bpm, frames, currentSampleRate,
                               (double) (getLatencySamples() + deviceDelaySamples.load (std::memory_order_relaxed)),
                               audible, b.shiftBefore != 0.0);
    using Kind = stemdeck::LinkFollower::Move::Kind;
    if (b.move.kind == Kind::position) sync.setPosition (b.move.beats, true);
    if (b.move.kind == Kind::shift)    sync.setShift (b.move.beats, b.move.fast);
    return b;
}

// Audio thread, once the block's place on the take (or rolling) clock is known: the same
// correction as events, and where the clock stands whenever a stream starts.
void MainPluginProcessor::writeTempoLink (const LinkBlock& b, const TransportSync::Snapshot& clock, bool inTake, bool rolling) noexcept
{
    using namespace stemdeck::events;
    const auto mark = rolling ? (std::int64_t) rollingDrive.markedAt() : -1;
    if ((inTake && ! linkCapturing) || (mark >= 0 && mark != linkMarkSeen)) linkClockWanted = true;
    linkCapturing = inTake;
    if (mark >= 0) linkMarkSeen = mark;
    if (! b.on && ! b.changed) { linkClockWanted = false; return; }
    if (eventDispatcher == nullptr || ! (inTake || rolling)) return;

    const auto write = [this] (ParamId id, double value, bool flag)
    { eventDispatcher->dispatchParam (Scope {}, id, value, GestureFlag::none, flag ? 1u : 0u, 0, true); };
    using Kind = stemdeck::LinkFollower::Move::Kind;
    if (linkClockWanted || b.changed || b.move.kind == Kind::position)
    {
        write (ParamId::clockPosition, clock.ppqPosition, b.on);
        if (b.move.kind == Kind::none && b.shiftBefore != 0.0) write (ParamId::clockShift, b.shiftBefore, b.fastBefore);
        linkClockWanted = false;
    }
    if (b.move.kind == Kind::shift) write (ParamId::clockShift, b.move.beats, b.move.fast);
}
