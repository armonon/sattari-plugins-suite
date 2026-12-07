// SPDX-License-Identifier: AGPL-3.0-or-later
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <sattari_audio_core/rack/SattariRackStateReader.h>
#include <sattari_audio_core/SattariHostTransport.h>

using namespace ve;
namespace vr = ve::rack;

namespace
{
constexpr int maximumStateBytes = 4 * 1024 * 1024;

sattari::rack::StateLimits stateLimits()
{
    sattari::rack::StateLimits l;
    l.maximumStateBytes = (size_t) maximumStateBytes;
    l.maximumBlobBytes = 0;          // the schema has no binary payloads
    l.maximumDepth = 4;              // state > section > snapshot > PARAM / ARCH
    l.maximumNodes = 8192;
    l.maximumProperties = 8;
    l.maximumStringBytes = 512 * 1024;   // the working architecture travels as one JSON string
    return l;
}
} // namespace

VocalEngineProcessor::VocalEngineProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "VocalEngine", createLayout())
{
    factoryPresets(); // build preset tables on the message thread

    for (int k = 0; k < NumKnobs; ++k)
    {
        knobParams[k] = apvts.getRawParameterValue (knobIds[k]);
        modeParams[k] = apvts.getRawParameterValue (modeIds[k]);
        mapLockParams[k] = apvts.getRawParameterValue (mapLockIds[k]);
        effectiveKnobs[(size_t) k].store (0.5f);
    }
    inGainParam = apvts.getRawParameterValue (pid::inGain);
    outGainParam = apvts.getRawParameterValue (pid::outGain);
    expressionParam = apvts.getRawParameterValue (pid::expression);
    keyParam = apvts.getRawParameterValue (pid::key);
    scaleParam = apvts.getRawParameterValue (pid::scale);
    qualityParam = apvts.getRawParameterValue (pid::quality);
    bypassParam = apvts.getRawParameterValue (pid::bypass);
    morphAmountParam = apvts.getRawParameterValue (pid::morphAmount);
    morphTargetParam = apvts.getRawParameterValue (pid::morphTarget);
    abMatchParam = apvts.getRawParameterValue (pid::abMatch);
    for (int k = 0; k < NumKnobs; ++k)
        for (int d = 0; d < detailsPerKnob; ++d)
            detailParams[(size_t) (k * detailsPerKnob + d)] = apvts.getRawParameterValue (detailId (k, d));
    for (int b = 0; b < NumBuses; ++b)
        for (int prop = 0; prop < NumBusProps; ++prop)
            busParams[(size_t) b][(size_t) prop] = busHasProp (b, prop) ? apvts.getRawParameterValue (busId (b, prop)) : nullptr;
    for (const auto& preset : factoryPresets()) factoryCompiled.push_back (compile (preset));
    working = factoryPresets().front();
    publishArch();

    for (int s = 0; s < vr::slots; ++s)
    {
        auto& sp = slotParams[(size_t) s];
        sp.type = apvts.getRawParameterValue (vr::slotId (s, "type"));
        sp.bypass = apvts.getRawParameterValue (vr::slotId (s, "bypass"));
        for (int c = 0; c < vr::controls; ++c) sp.values[(size_t) c] = apvts.getRawParameterValue (vr::controlId (s, c));
        // Units are created and prepared for a (slot, type) pair when it is first needed.
        slotStates[(size_t) s].snapWetOnStart = true;
        slotStates[(size_t) s].exactWhenSettled = true;
    }
    for (int m = 0; m < vr::macros; ++m)
    {
        macroValues[(size_t) m] = apvts.getRawParameterValue (vr::macroId (m));
        for (int i = 0; i < vr::mappings; ++i)
        {
            auto& map = macroMaps[(size_t) m][(size_t) i];
            const auto suffix = juce::String (i + 1);
            map.target = map.extendedTarget = apvts.getRawParameterValue (vr::macroId (m, "target" + suffix));
            map.low = apvts.getRawParameterValue (vr::macroId (m, "low" + suffix));
            map.high = apvts.getRawParameterValue (vr::macroId (m, "high" + suffix));
        }
    }

    loadPreset (0);
    history.clear();
    scenes.fill ([this] { return snapshot(); });
    comparisons.fill ([this] { return snapshot(); });
    readFrame();
    activeQuality = -1;
    applyQuality ((int) qualityParam->load());
}

VocalEngineProcessor::~VocalEngineProcessor() { cancelPendingUpdate(); }

// ---------------------------------------------------------------------------------
// Latency
// ---------------------------------------------------------------------------------

int VocalEngineProcessor::getLatencyForQuality (int quality) const
{
    return currentRackLatency.load() + (quality == QualityMix ? mixLookahead : 0);
}

void VocalEngineProcessor::applyQuality (int quality)
{
    activeQuality = quality;
    limiter.setLookahead (quality == QualityMix ? mixLookahead : 0);
    bypassL.reset();
    bypassR.reset();
    publishedLatency.store (getLatencyForQuality (quality));
    triggerAsyncUpdate();
}

// Per-slot policy: a slot runs at its loaded type's latency, bypassed or not, so
// bypassing never moves the host's delay compensation and moving a slot keeps the sum.
// Per-slot latency budgets follow the module each slot is actually running. Changing a
// budget moves that slot's signal in time, so mid-stream it is done under a duck: fade the
// output out, re-align the slots, wait until their delay lines hold the new alignment, fade
// back in. Before any output (prepare, offline start) budgets change immediately.
void VocalEngineProcessor::updateRackLatency (int chunk)
{
    std::array<int, vr::slots> wanted {};
    bool differ = false;
    for (int s = 0; s < vr::slots; ++s)
    {
        // A replaced module keeps its latency until it has faded out.
        const int type = slotStates[(size_t) s].runningType (frame.types[(size_t) s]);
        auto* unit = units.get (s, type);
        wanted[(size_t) s] = unit != nullptr && unit->prepared ? juce::jlimit (0, maximumSlotLatency, unit->unitLatency()) : 0;
        differ = differ || wanted[(size_t) s] != slotStates[(size_t) s].budget;
    }
    const auto apply = [&]
    {
        int total = 0;
        for (int s = 0; s < vr::slots; ++s) { slotStates[(size_t) s].setBudget (wanted[(size_t) s]); total += wanted[(size_t) s]; }
        currentRackLatency.store (total);
        realignRemaining = total + controlChunk;
    };
    switch (realign)
    {
        case Realign::idle:
            if (! differ) break;
            if (! outputGuard.producing()) { apply(); realignRemaining = 0; break; }
            outputGuard.duck();
            realign = Realign::ducking;
            break;
        case Realign::ducking:
            if (outputGuard.ducked()) { apply(); realign = Realign::refilling; }
            break;
        case Realign::moveDucking:
            break;   // readFrame applies the move once the output is ducked
        case Realign::refilling:
            if (differ) apply();
            realignRemaining -= chunk;
            if (realignRemaining <= 0) { outputGuard.unduck(); realign = Realign::idle; }
            break;
    }
    const int latency = getLatencyForQuality (activeQuality);
    if (latency != publishedLatency.load()) { publishedLatency.store (latency); triggerAsyncUpdate(); }
}

void VocalEngineProcessor::handleAsyncUpdate()
{
    // Units selected while the audio thread was running are prepared here, off the audio thread.
    {
        const juce::ScopedLock lock (prepareLock);
        if (enginePrepared)
            for (int s = 0; s < vr::slots; ++s) prepareUnit (s, slotType (s));
    }
    const int latency = publishedLatency.load();
    if (latency >= 0 && latency != getLatencySamples()) setLatencySamples (latency);
}

// ---------------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------------

bool VocalEngineProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto in = layouts.getMainInputChannelSet(), out = layouts.getMainOutputChannelSet();
    const bool inOk = in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo();
    const bool outOk = out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo();
    return inOk && outOk;
}

void VocalEngineProcessor::prepareUnit (int slot, int type)
{
    if (! juce::isPositiveAndBelow (slot, vr::slots) || type <= vr::empty || type >= vr::typeCount) return;
    // Built outside the lock (it allocates), installed under it: rows can be swapped by a move.
    std::unique_ptr<vr::Unit> fresh;
    {
        const juce::SpinLock::ScopedLockType lock (unitsLock);
        if (units.installed (slot, type) && units.get (slot, type)->prepared) return;
    }
    fresh = vr::makeUnit (type, context);
    const juce::SpinLock::ScopedLockType lock (unitsLock);
    if (! units.installed (slot, type)) units.install (slot, type, std::move (fresh));
    units.prepare (slot, type, sr, unitBlock, 2);
}

// Applies queued moves that belong to `revision` or earlier (all of them when forced, with
// the audio thread stopped). Returns false if the message thread holds the units: the
// caller then keeps its previous frame and tries again next block.
bool VocalEngineProcessor::applyMoves (unsigned revision, bool force)
{
    if (moveFifo.getNumReady() == 0) return true;
    const juce::SpinLock::ScopedTryLockType lock (unitsLock);
    if (! lock.isLocked()) return false;
    int start1, size1, start2, size2;
    moveFifo.prepareToRead (moveFifo.getNumReady(), start1, size1, start2, size2);
    int consumed = 0;
    for (int i = 0; i < size1 + size2; ++i)
    {
        const auto& move = moveQueue[(size_t) (i < size1 ? start1 + i : start2 + i - size1)];
        if (! force && (int) (revision - move.tag) <= 0) break;
        units.swapRows (move.a, move.b);
        slotStates[(size_t) move.a].swapWith (slotStates[(size_t) move.b]);
        ++consumed;
    }
    moveFifo.finishedRead (consumed);
    return true;
}

bool VocalEngineProcessor::movesDue (unsigned revision)
{
    int start1, size1, start2, size2;
    if (moveFifo.getNumReady() == 0) return false;
    moveFifo.prepareToRead (1, start1, size1, start2, size2);
    const auto& first = moveQueue[(size_t) (size1 > 0 ? start1 : start2)];
    return (int) (revision - first.tag) > 0;
}

void VocalEngineProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    const juce::ScopedLock lock (prepareLock);
    applyMoves (0, true);
    sr = sampleRate > 0 ? sampleRate : 48000.0;
    // Units run 32 samples at a time but are prepared for the host block, as the v0.1
    // stages were (Lock's engine takes the block size into its own buffering).
    unitBlock = std::max (samplesPerBlock, controlChunk);
    gate.prepare (sr);
    analyzer.prepare (sr);

    mixLookahead = (int) std::round (sr * 0.0015);
    limiter.prepare (sr, mixLookahead);
    const int maxTotal = vr::slots * maximumSlotLatency + mixLookahead + controlChunk;
    bypassL.prepare (maxTotal);
    bypassR.prepare (maxTotal);
    gainCoef = poleCoef (sr, 20.0);

    // Lazy preparation: only the types loaded in a slot, plus those stored in the scenes
    // and A/B slots (a bounded set), are prepared now. Others prepare when selected.
    units.markAllUnprepared();
    readFrame();
    for (int s = 0; s < vr::slots; ++s) prepareUnit (s, frame.types[(size_t) s]);
    {
        const juce::ScopedLock storage (storageLock);
        for (const auto& t : scenes.slots) prepareTypesIn (t);
        for (const auto& t : comparisons.slots) prepareTypesIn (t);
    }
    rackBuffer.setSize (2, controlChunk);
    dryScratch.setSize (2, controlChunk);
    for (auto& m : abMeters) m.prepare (sr);
    dryMeter.prepare (sr);
    wetMeter.prepare (sr);
    captureArmed.store (false);
    captureReady.store (false);
    captureWritten.store (0);
    captureBuffer.assign ((size_t) (sr * voiceCaptureSeconds), 0.0f);
    for (auto& slot : slotStates) slot.prepare (sr, 2, maximumSlotLatency);
    outputGuard.prepare (sr, 2);
    enginePrepared = true;

    reset();
    activeQuality = -1;
    applyQuality ((int) qualityParam->load());
    updateRackLatency (0);
    setLatencySamples (getLatencyForQuality (activeQuality));
}

void VocalEngineProcessor::reset()
{
    gate.reset();
    analyzer.reset();
    limiter.reset();
    bypassL.reset();
    bypassR.reset();
    for (int s = 0; s < vr::slots; ++s)
    {
        auto& slot = slotStates[(size_t) s];
        if (auto* unit = units.get (s, slot.lastType); unit != nullptr && unit->prepared) unit->resetUnit();
        slot.reset();
    }
    sampleCounter = 0;
    firstControl = true;
    outputGuard.reset();
    realign = Realign::idle;
    realignRemaining = 0;
    transitionPending.store (false);
    cpuMeter.clear();
}

// ---------------------------------------------------------------------------------
// Audio
// ---------------------------------------------------------------------------------

bool VocalEngineProcessor::readFrame()
{
    Frame next;
    unsigned revision = 0;
    const bool consistent = editRevision.read ([&]
    {
        for (int s = 0; s < vr::slots; ++s)
        {
            const auto& sp = slotParams[(size_t) s];
            next.types[(size_t) s] = juce::jlimit (0, vr::typeCount - 1, juce::roundToInt (sattari::rack::finiteOr (sp.type->load())));
            next.bypass[(size_t) s] = sp.bypass->load() >= 0.5f;
            for (int c = 0; c < vr::controls; ++c)
                next.values[(size_t) s][(size_t) c] = juce::jlimit (0.0f, 1.0f, sattari::rack::finiteOr (sp.values[(size_t) c]->load()));
        }
        sattari::rack::applyMacros<vr::macros, vr::mappings, vr::slots, vr::controls> (next.values, macroValues, macroMaps, vr::macroControls);
    }, revision);
    // An edit in progress keeps the previous frame: the rack carries on, it never goes silent.
    if (! consistent) return false;
    // A frame that includes a move is adopted only together with the move itself. Changing
    // the order of the stages moves discontinuities to several points in time (each one
    // delayed by the latency after it), so mid-stream a move is made under a duck: fade out,
    // move, wait for the rack's latency to flush, fade in (updateRackLatency's refill step).
    if (movesDue (revision))
    {
        if (outputGuard.producing() && ! outputGuard.ducked())
        {
            outputGuard.duck();
            if (realign == Realign::idle) realign = Realign::moveDucking;
            return false;
        }
        if (! applyMoves (revision, false)) return false;
        if (outputGuard.producing())
        {
            realign = Realign::refilling;
            realignRemaining = currentRackLatency.load() + controlChunk;
        }
    }
    frame = next;
    return true;
}

void VocalEngineProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    const auto startTicks = juce::Time::getHighResolutionTicks();
    midi.clear();
    const int numIn = getTotalNumInputChannels();
    const int numOut = getTotalNumOutputChannels();
    const int n = buffer.getNumSamples();

    if (numIn == 0 || numOut == 0 || n == 0 || ! enginePrepared)
    {
        buffer.clear();
        return;
    }

    if (auto* playHead = getPlayHead())
        if (auto position = playHead->getPosition())
            if (auto hostBpm = position->getBpm())
                bpm = *hostBpm;

    readFrame();
    // A recall or preset changes what the rack outputs mid-stream: blend into it. Module
    // swaps fade through dry inside their slot; a latency change is blended per chunk below.
    if (transitionPending.exchange (false)) outputGuard.beginTransition();
    const int quality = (int) qualityParam->load();
    if (quality != activeQuality)
        applyQuality (quality);

    const float* inL = buffer.getReadPointer (0);
    const float* inR = numIn > 1 ? buffer.getReadPointer (1) : inL;
    float* outL = buffer.getWritePointer (0);
    float* outR = numOut > 1 ? buffer.getWritePointer (1) : nullptr;

    int pos = 0;
    while (pos < n)
    {
        const int phase = (int) (sampleCounter % controlChunk);
        if (phase == 0)
            updateControl();

        const int len = std::min (n - pos, controlChunk - phase);
        updateRackLatency (len);
        processRun (inL + pos, inR + pos, outL + pos, outR != nullptr ? outR + pos : nullptr, len);
        {
            float* chunk[2] { outL + pos, outR != nullptr ? outR + pos : nullptr };
            juce::AudioBuffer<float> view (chunk, outR != nullptr ? 2 : 1, len);
            outputGuard.output (view);
        }
        sampleCounter += len;
        pos += len;

        if (sampleCounter % controlChunk == 0)
        {
            const LockStage* pitch = nullptr;
            for (int s = 0; s < vr::slots && pitch == nullptr; ++s)
                if (auto* unit = units.get (s, frame.types[(size_t) s]); unit != nullptr && unit->prepared)
                    pitch = unit->pitchSource();
            analyzer.finishChunk (pitch, expression);
        }
    }

    for (int ch = 2; ch < numOut; ++ch)
        buffer.clear (ch, 0, n);

    const double seconds = juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - startTicks);
    cpuMeter.record (seconds / ((double) n / sr));
}

void VocalEngineProcessor::updateControl()
{
    // A newer working architecture (Studio, Assistant, preset load) replaces ours when the
    // message thread is not writing it; otherwise the previous one carries on for this chunk.
    if (archSeen != archRevision.load (std::memory_order_acquire))
    {
        const juce::SpinLock::ScopedTryLockType lock (archLock);
        if (lock.isLocked()) { archLocal = archShared; archSeen = archRevision.load (std::memory_order_relaxed); }
    }
    const auto& arch = archLocal;

    const float knobCoef = firstControl ? 0.0f : std::exp (-(float) controlChunk / (float) (sr * 0.04));
    std::array<int, NumKnobs> modes {};
    std::array<bool, NumKnobs> locked {};
    for (int k = 0; k < NumKnobs; ++k)
    {
        const float raw = knobParams[k]->load();
        knobSmoothed[(size_t) k] = raw + knobCoef * (knobSmoothed[(size_t) k] - raw);
        modes[(size_t) k] = (int) modeParams[k]->load();
        locked[(size_t) k] = mapLockParams[k]->load() > 0.5f;
    }
    Details details {};
    for (size_t i = 0; i < details.size(); ++i) details[i] = detailParams[i]->load();
    expression = expressionParam->load();

    // Performance Map: bilinear blend of the four corners, relative to the home position.
    const float x = analyzer.getDotX(), y = analyzer.getDotY();
    auto blend = [&] (auto get, float px, float py)
    {
        return get (arch.corners[WhisperRap]) * (1 - px) * (1 - py) + get (arch.corners[WhisperSung]) * px * (1 - py)
             + get (arch.corners[ProjectedRap]) * (1 - px) * py + get (arch.corners[ProjectedSung]) * px * py;
    };
    auto offset = [&] (auto get) { return blend (get, x, y) - blend (get, PerformanceAnalyzer::homeX, PerformanceAnalyzer::homeY); };

    std::array<float, NumKnobs> eff {};
    for (int k = 0; k < NumKnobs; ++k)
    {
        const float delta = locked[(size_t) k] ? 0.0f : offset ([k] (const Corner& c) { return c.knob[(size_t) k]; });
        eff[(size_t) k] = juce::jlimit (0.0f, 1.0f, knobSmoothed[(size_t) k] + delta);
        effectiveKnobs[(size_t) k].store (eff[(size_t) k], std::memory_order_relaxed);
    }

    auto s = computeSettings (arch, eff, modes, details);

    // Preset morph: the same knobs through a second factory architecture, blended setting by
    // setting. Layer and space paths are levels, so they crossfade; processor characters
    // (modes) switch at the midpoint under a short output blend.
    auto dspModes = modes;
    const float morph = juce::jlimit (0.0f, 1.0f, morphAmountParam->load());
    if (morph > 0.0005f && ! factoryCompiled.empty())
    {
        const int target = juce::jlimit (0, (int) factoryCompiled.size() - 1, juce::roundToInt (morphTargetParam->load()));
        const auto& targetModes = factoryPresets()[(size_t) target].modes;
        const auto sb = computeSettings (factoryCompiled[(size_t) target], eff, targetModes, details);
        for (int i = 0; i < numEP; ++i) s[(size_t) i] += morph * (sb[(size_t) i] - s[(size_t) i]);
        if (morph >= 0.5f) dspModes = targetModes;
    }
    if (! firstControl && dspModes != context.modes) outputGuard.beginTransition();

    // Expression rules: syllable onsets add punch, held notes open the delay, a whispered
    // delivery brings detail forward. Map-locked knobs are never moved.
    const float onset = analyzer.getOnset(), sustain = analyzer.getSustain(), whisper = analyzer.getWhisper();
    if (! locked[Impact])   at (s, EP::TransientAmt) += expression * 0.35f * onset;
    if (! locked[Presence]) at (s, EP::PresenceDb) += expression * 2.5f * whisper;
    if (! locked[Space])
    {
        at (s, EP::DelaySend)  += expression * 0.25f * sustain;
        at (s, EP::ReverbDuck) += offset ([] (const Corner& c) { return c.reverbDuck; });
        at (s, EP::DelayDuck)  += offset ([] (const Corner& c) { return c.delayDuck; });
        at (s, EP::DelaySend)  += offset ([] (const Corner& c) { return c.delaySend; });
    }
    clampSettings (s);
    for (int i = 0; i < numEP; ++i)   // pinned settings beat everything, Expression included
        if (std::isfinite (arch.overrides[(size_t) i])) s[(size_t) i] = juce::jlimit (epInfo (i).min, epInfo (i).max, arch.overrides[(size_t) i]);

    // Space modes shape the room around the same knob mapping.
    SpaceProcessor::Settings sp;
    sp.mode = dspModes[Space];
    sp.reverbSend = at (s, EP::ReverbSend);
    sp.size = at (s, EP::ReverbSize);
    sp.damp = at (s, EP::ReverbDamp);
    sp.preDelayMs = at (s, EP::PreDelayMs);
    sp.delaySend = std::max (0.0f, at (s, EP::DelaySend));
    sp.feedback = at (s, EP::DelayFeedback);
    sp.reverbDuck = at (s, EP::ReverbDuck);
    sp.delayDuck = at (s, EP::DelayDuck);
    sp.width = at (s, EP::ReverbWidth);
    sp.distance = at (s, EP::Distance);
    sp.throwAmount = at (s, EP::ThrowAmount);
    sp.atmosSend = at (s, EP::AtmosSend);
    sp.bpm = bpm;
    switch (sp.mode)
    {
        case SpaceRoom:       sp.size *= 0.55f; sp.preDelayMs *= 0.5f; break;
        case SpaceHall:       sp.size = 0.5f + 0.5f * sp.size; break;
        case SpaceEcho:       sp.reverbSend *= 0.4f; sp.delaySend = std::max (sp.delaySend * 2.2f, sp.reverbSend); sp.feedback += 0.1f; break;
        case SpaceAtmosphere: sp.size = 0.7f + 0.3f * sp.size; sp.damp += 0.2f; sp.preDelayMs += 30.0f; break;
        default: break;
    }

    LayersEngine::Settings ls;
    ls.doubleMix = at (s, EP::DoubleMix);       ls.doubleWidth = at (s, EP::DoubleWidth);
    ls.doubleDetune = at (s, EP::DoubleDetune); ls.doubleDelayMs = at (s, EP::DoubleDelayMs);
    ls.doubleCount = at (s, EP::DoubleCount);
    ls.wideMix = at (s, EP::WideMix);           ls.wideDetune = at (s, EP::WideDetune);   ls.wideDelayMs = at (s, EP::WideDelayMs);
    ls.harmonyMix = at (s, EP::HarmonyMix);     ls.harmonyVoices = at (s, EP::HarmonyVoices);
    ls.harmonySpread = at (s, EP::HarmonySpread); ls.harmonyHumanize = at (s, EP::HarmonyHumanize);
    ls.choirMix = at (s, EP::ChoirMix);         ls.choirSize = at (s, EP::ChoirSize);     ls.choirSpread = at (s, EP::ChoirSpread);
    ls.choirHumanize = at (s, EP::ChoirHumanize); ls.choirDistance = at (s, EP::ChoirDistance); ls.choirVox = at (s, EP::ChoirVox);
    ls.key = (int) keyParam->load();
    ls.scaleIndex = (int) scaleParam->load();

    // Stage modules read these once per chunk, wherever they sit in the rack.
    context.settings = s;
    context.modes = dspModes;
    context.space = sp;
    context.layers = ls;
    readMixer (context.mixer);
    context.key = ls.key;
    context.scaleIndex = ls.scaleIndex;
    context.scale = scaleMask (ls.scaleIndex);
    context.activity = analyzer.getActivity();
    context.bpm = bpm;
    ++context.revision;

    inGainTarget = dbToGain (inGainParam->load());
    outGainTarget = dbToGain (outGainParam->load());
    bypassTarget = bypassParam->load() > 0.5f ? 1.0f : 0.0f;

    // Loudness matching, decided on the control grid. A/B: the louder side is turned down to
    // the quieter one, never boosted. Bypass: the dry signal is matched to the processed one.
    const bool match = abMatchParam->load() > 0.5f;
    const float la = abMeters[0].lufs(), lb = abMeters[1].lufs();
    float abTrimDb = 0.0f, bypassTrimDb = 0.0f;
    if (match && la > -90.0f && lb > -90.0f)
        abTrimDb = juce::jlimit (-12.0f, 0.0f, std::min (la, lb) - (activeABSide.load() == 0 ? la : lb));
    const float dryL = dryMeter.lufs(), wetL = wetMeter.lufs();
    if (match && dryL > -90.0f && wetL > -90.0f)
        bypassTrimDb = juce::jlimit (-12.0f, 6.0f, wetL - dryL);
    matchTarget = dbToGain (abTrimDb);
    bypassTrimTarget = dbToGain (bypassTrimDb);

    if (firstControl)
    {
        inGain = inGainTarget;
        outGain = outGainTarget;
        bypassMix = bypassTarget;
        matchTrim = matchTarget;
        bypassTrim = bypassTrimTarget;
    }

    dotX.store (x, std::memory_order_relaxed);
    dotY.store (y, std::memory_order_relaxed);
    activity.store (analyzer.getActivity(), std::memory_order_relaxed);

    LiveView view;
    view.settings = s;
    view.activity = analyzer.getActivity();
    view.energy = analyzer.getEnergy();
    view.delivery = analyzer.getDelivery();
    view.onset = onset;
    view.sustain = sustain;
    view.whisper = whisper;
    view.loudA = la;
    view.loudB = lb;
    view.matchTrimDb = abTrimDb;
    view.leadNote = context.leadNote.load (std::memory_order_relaxed);
    view.throws = context.throwCount.load (std::memory_order_relaxed);
    for (int v = 0; v < 4; ++v)
    {
        view.harmonyNotes[v] = context.harmonyNotes[(size_t) v].load (std::memory_order_relaxed);
        view.choirNotes[v] = context.choirNotes[(size_t) v].load (std::memory_order_relaxed);
    }
    liveView.store (view);
    firstControl = false;
}

void VocalEngineProcessor::readMixer (MixerSettings& m) const
{
    m.anySolo = false;
    for (int b = 0; b < NumBuses; ++b)
    {
        const auto& p = busParams[(size_t) b];
        auto& bs = m.bus[(size_t) b];
        bs.levelDb = p[BusLevel]->load();
        bs.pan = p[BusPan]->load();
        bs.width = p[BusWidth]->load();
        bs.mute = p[BusMute]->load() > 0.5f;
        bs.solo = p[BusSolo]->load() > 0.5f;
        bs.lowCutHz = p[BusLowCut]->load();
        bs.highCutHz = p[BusHighCut]->load();
        bs.drive = p[BusDrive]->load();
        bs.comp = p[BusComp]->load();
        bs.reverbSend = p[BusReverbSend] != nullptr ? p[BusReverbSend]->load() : 0.0f;
        bs.delaySend = p[BusDelaySend] != nullptr ? p[BusDelaySend]->load() : 0.0f;
        bs.atmosSend = p[BusAtmosSend] != nullptr ? p[BusAtmosSend]->load() : 0.0f;
        m.anySolo = m.anySolo || bs.solo;
    }
}

void VocalEngineProcessor::processRun (const float* inL, const float* inR, float* outL, float* outR, int n)
{
    float main[controlChunk], wetL[controlChunk], wetR[controlChunk], dryL[controlChunk], dryR[controlChunk];
    float inMax = 0.0f;

    for (int i = 0; i < n; ++i)
    {
        dryL[i] = inL[i];
        dryR[i] = inR[i];
        inGain = inGainTarget + gainCoef * (inGain - inGainTarget);
        const float x = 0.5f * (inL[i] + inR[i]) * inGain;
        inMax = std::max (inMax, std::abs (x));
        main[i] = x;
        analyzer.push (x);
    }

    // Learn My Voice: the level-set input, before the gate, into a buffer sized at prepare.
    if (captureArmed.load (std::memory_order_acquire))
    {
        int w = captureWritten.load (std::memory_order_relaxed);
        const int size = (int) captureBuffer.size();
        for (int i = 0; i < n && w < size; ++i) captureBuffer[(size_t) w++] = main[i];
        captureWritten.store (w, std::memory_order_release);
        if (w >= size) { captureArmed.store (false); captureReady.store (true, std::memory_order_release); }
    }

    gate.process (main, n, -55.0f);

    // The rack: eight slots in series on a stereo bus that starts as the mono vocal.
    juce::AudioBuffer<float> bus (rackBuffer.getArrayOfWritePointers(), 2, n);
    bus.copyFrom (0, 0, main, n);
    bus.copyFrom (1, 0, main, n);
    sattari::host::TransportSnapshot transport;
    transport.bpm = bpm;
    context.sendsValid = false;
    for (int s = 0; s < vr::slots; ++s)
    {
        const int type = frame.types[(size_t) s];
        auto* unit = units.get (s, type);
        if (type != vr::empty && (unit == nullptr || ! unit->prepared)) { triggerAsyncUpdate(); unit = nullptr; }
        auto& slot = slotStates[(size_t) s];
        slot.process (type, frame.bypass[(size_t) s], frame.values[(size_t) s], bus, dryScratch, false,
            [&] (int previousType, int)
            {
                if (auto* previous = units.get (s, previousType); previous != nullptr && previous->prepared) previous->resetUnit();
                if (unit != nullptr) unit->resetUnit();
            },
            [&] (int c) { return unit != nullptr && unit->stepped (c); },
            [&] (int runType, const std::array<float, vr::controls>& values) -> sattari::rack::SlotRun
            {
                // While a replaced module fades out it keeps running with its last settings.
                auto* running = runType == type ? unit : units.get (s, runType);
                if (running == nullptr || ! running->prepared) return { 0, false };
                running->apply (values);
                noMidi.clear();
                running->process (bus, noMidi, transport);
                return { running->unitLatency(), true };
            });
    }

    for (int i = 0; i < n; ++i)
    {
        outGain = outGainTarget + gainCoef * (outGain - outGainTarget);
        wetL[i] = bus.getSample (0, i) * outGain;
        wetR[i] = bus.getSample (1, i) * outGain;
    }
    limiter.process (wetL, wetR, n);

    // Bypass crossfades to the dry input, delayed to match the reported latency. Loudness is
    // measured before the match trims are applied.
    const int latency = getLatencyForQuality (activeQuality);
    const double dt = 1.0 / sr;
    auto& abMeter = abMeters[(size_t) juce::jlimit (0, 1, activeABSide.load (std::memory_order_relaxed))];
    float outMax = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        bypassL.push (dryL[i]);
        bypassR.push (dryR[i]);
        const float dl = bypassL.read (latency), dr = bypassR.read (latency);
        if (bypassTarget < 0.5f) { wetMeter.push (wetL[i], wetR[i], dt); dryMeter.push (dl, dr, dt); abMeter.push (wetL[i], wetR[i], dt); }
        matchTrim = matchTarget + gainCoef * (matchTrim - matchTarget);
        bypassTrim = bypassTrimTarget + gainCoef * (bypassTrim - bypassTrimTarget);
        bypassMix = bypassTarget + gainCoef * (bypassMix - bypassTarget);
        const float wl = wetL[i] * matchTrim, wr = wetR[i] * matchTrim;
        const float l = wl + bypassMix * (dl * bypassTrim - wl);
        const float r = wr + bypassMix * (dr * bypassTrim - wr);
        outMax = std::max (outMax, std::max (std::abs (l), std::abs (r)));
        if (outR != nullptr) { outL[i] = l; outR[i] = r; }
        else                 { outL[i] = 0.5f * (l + r); }
    }

    inPeak.store (std::max (inMax, inPeak.load (std::memory_order_relaxed) * 0.995f), std::memory_order_relaxed);
    outPeak.store (std::max (outMax, outPeak.load (std::memory_order_relaxed) * 0.995f), std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------------
// Parameters and rack edits (message thread)
// ---------------------------------------------------------------------------------

float VocalEngineProcessor::value (const juce::String& id) const
{
    if (auto* p = apvts.getRawParameterValue (id)) return sattari::rack::finiteOr (p->load());
    return 0.0f;
}

void VocalEngineProcessor::set (const juce::String& id, float actual)
{
    if (auto* param = apvts.getParameter (id))
    {
        param->beginChangeGesture();
        param->setValueNotifyingHost (param->convertTo0to1 (sattari::rack::finiteOr (actual)));
        param->endChangeGesture();
    }
}

int VocalEngineProcessor::slotType (int slot) const
{
    if (! juce::isPositiveAndBelow (slot, vr::slots)) return vr::empty;
    return juce::jlimit (0, vr::typeCount - 1, juce::roundToInt (value (vr::slotId (slot, "type"))));
}

bool VocalEngineProcessor::slotBypassed (int slot) const
{
    return juce::isPositiveAndBelow (slot, vr::slots) && value (vr::slotId (slot, "bypass")) >= 0.5f;
}

const vr::ControlInfo& VocalEngineProcessor::controlInfo (int type, int control) const
{
    static const vr::ControlInfo none;
    if (type <= vr::empty || type >= vr::typeCount) return none;
    // Control metadata comes from one unprepared unit per type, created on first use.
    const juce::ScopedLock lock (infoLock);
    auto& unit = infoUnits[(size_t) type];
    if (unit == nullptr) unit = vr::makeUnit (type, context);
    return unit != nullptr ? unit->info (control) : none;
}

float VocalEngineProcessor::effectiveValue (int slot, int control) const
{
    if (! juce::isPositiveAndBelow (slot, vr::slots) || ! juce::isPositiveAndBelow (control, vr::controls)) return 0.0f;
    return slotStates[(size_t) slot].effective[(size_t) control].load (std::memory_order_relaxed);
}

int VocalEngineProcessor::mappingTarget (int macro, int mapping) const
{
    return juce::roundToInt (value (vr::macroId (macro, "target" + juce::String (mapping + 1))));
}

void VocalEngineProcessor::setMappingTarget (int macro, int mapping, int target)
{
    set (vr::macroId (macro, "target" + juce::String (mapping + 1)), (float) juce::jlimit (0, vr::slots * vr::macroControls, target));
}

void VocalEngineProcessor::selectModuleInternal (int slot, int type)
{
    {
        const juce::ScopedLock lock (prepareLock);
        if (enginePrepared) prepareUnit (slot, type);   // before the type flips, so the audio thread never waits
    }
    set (vr::slotId (slot, "type"), (float) type);
    set (vr::slotId (slot, "bypass"), 0.0f);
    for (int c = 0; c < vr::controls; ++c)
    {
        const auto& info = controlInfo (type, c);
        auto* param = apvts.getParameter (vr::controlId (slot, c));
        param->beginChangeGesture();
        param->setValueNotifyingHost (info.valid ? info.initial : 0.0f);
        param->endChangeGesture();
    }
    for (int m = 0; m < vr::macros; ++m)
        for (int i = 0; i < vr::mappings; ++i)
        {
            const int target = mappingTarget (m, i) - 1;
            if (target >= 0 && target / vr::macroControls == slot) setMappingTarget (m, i, 0);
        }
}

void VocalEngineProcessor::selectModule (int slot, int type)
{
    if (! juce::isPositiveAndBelow (slot, vr::slots) || ! juce::isPositiveAndBelow (type, (int) vr::typeCount)) return;
    const juce::ScopedLock lock (storageLock);
    captureUndo();
    { const sattari::rack::EditRevision::Scope edit (editRevision); selectModuleInternal (slot, type); }
    ++uiRevision;
}

void VocalEngineProcessor::setSlotBypass (int slot, bool bypassed)
{
    if (! juce::isPositiveAndBelow (slot, vr::slots)) return;
    const juce::ScopedLock lock (storageLock);
    captureUndo();
    set (vr::slotId (slot, "bypass"), bypassed ? 1.0f : 0.0f);
    ++uiRevision;
}

void VocalEngineProcessor::moveModule (int slot, int direction)
{
    const int other = slot + direction;
    if (! juce::isPositiveAndBelow (slot, vr::slots) || ! juce::isPositiveAndBelow (other, vr::slots) || (direction != -1 && direction != 1)) return;
    const juce::ScopedLock lock (storageLock);
    captureUndo();
    {
        const sattari::rack::EditRevision::Scope edit (editRevision);
        // Queue the unit move with this edit's (odd) revision; the parameter swap below
        // becomes visible to the audio thread together with it.
        bool queued = false;
        if (moveFifo.getFreeSpace() > 0)
        {
            int start1, size1, start2, size2;
            moveFifo.prepareToWrite (1, start1, size1, start2, size2);
            moveQueue[(size_t) (size1 > 0 ? start1 : start2)] = { editRevision.load(), slot, other };
            moveFifo.finishedWrite (1);
            queued = true;
        }
        juce::StringArray moved { "type", "bypass" };
        for (int c = 0; c < vr::controls; ++c) moved.add ("control" + juce::String (c + 1));
        for (const auto& suffix : moved)
        {
            const auto a = vr::slotId (slot, suffix), b = vr::slotId (other, suffix);
            const float old = value (a);
            set (a, value (b)); set (b, old);
        }
        for (int m = 0; m < vr::macros; ++m)
            for (int i = 0; i < vr::mappings; ++i)
            {
                const int target = mappingTarget (m, i) - 1;
                if (target >= 0 && (target / vr::macroControls == slot || target / vr::macroControls == other))
                    setMappingTarget (m, i, (target / vr::macroControls == slot ? other : slot) * vr::macroControls + target % vr::macroControls + 1);
            }
        // Without a queued move (queue full) the slots keep their units, so the moved types
        // must be ready in their new slots; they restart there.
        if (! queued)
        {
            const juce::ScopedLock prep (prepareLock);
            if (enginePrepared) { prepareUnit (slot, slotType (slot)); prepareUnit (other, slotType (other)); }
        }
    }
    ++uiRevision;
}

void VocalEngineProcessor::resetChain()
{
    const juce::ScopedLock lock (storageLock);
    captureUndo();
    {
        const sattari::rack::EditRevision::Scope edit (editRevision);
        for (int s = 0; s < vr::slots; ++s)
            selectModuleInternal (s, s < (int) vr::defaultChain.size() ? vr::defaultChain[(size_t) s] : (int) vr::empty);
    }
    ++uiRevision;
}

// ---------------------------------------------------------------------------------
// Presets, history, scenes and A/B
// ---------------------------------------------------------------------------------

// ---------------------------------------------------------------------------------
// Working architecture
// ---------------------------------------------------------------------------------

void VocalEngineProcessor::publishArch()
{
    const auto compiled = compile (working);
    {
        const juce::SpinLock::ScopedLockType lock (archLock);
        archShared = compiled;
    }
    archRevision.fetch_add (1, std::memory_order_release);
}

ve::Preset VocalEngineProcessor::workingArch() const
{
    const juce::ScopedLock lock (storageLock);
    return working;
}

void VocalEngineProcessor::setWorkingArch (const ve::Preset& p, bool undoable)
{
    const juce::ScopedLock lock (storageLock);
    if (undoable) captureUndo();
    working = p;
    publishArch();
    ++uiRevision;
}

void VocalEngineProcessor::setPinned (int ep, float v)
{
    if (! juce::isPositiveAndBelow (ep, numEP)) return;
    const juce::ScopedLock lock (storageLock);
    captureUndo();
    working.overrides[(size_t) ep] = std::isfinite (v) ? juce::jlimit (epInfo (ep).min, epInfo (ep).max, v) : noOverride();
    publishArch();
    ++uiRevision;
}

juce::StringArray VocalEngineProcessor::applyPlan (const ve::Plan& plan)
{
    juce::StringArray done;
    if (plan.empty()) return done;
    const juce::ScopedLock lock (storageLock);
    captureUndo();
    bool archChanged = false;
    {
        const sattari::rack::EditRevision::Scope edit (editRevision);
        for (const auto& e : plan)
        {
            if (e.kind == Edit::Param)
            {
                if (apvts.getParameter (e.id) == nullptr) continue;
                set (e.id, e.value);
            }
            else
            {
                const int ep = epFromId (e.id);
                if (ep < 0) continue;
                working.overrides[(size_t) ep] = e.kind == Edit::Pin ? juce::jlimit (epInfo (ep).min, epInfo (ep).max, e.value) : noOverride();
                archChanged = true;
            }
            done.add (e.label);
        }
    }
    if (archChanged) publishArch();
    ++uiRevision;
    return done;
}

// ---------------------------------------------------------------------------------
// Presets, history, scenes and A/B
// ---------------------------------------------------------------------------------

namespace
{
void setToDefault (juce::AudioProcessorValueTreeState& apvts, const juce::String& id)
{
    if (auto* param = apvts.getParameter (id))
    {
        param->beginChangeGesture();
        param->setValueNotifyingHost (param->getDefaultValue());
        param->endChangeGesture();
    }
}
} // namespace

// A preset sets the six knobs, their modes, Expression, the Level 2 details, the mixer and
// its whole architecture. Smart Lock keeps the locked categories as they are. The rack
// layout and any shared-module settings are left alone.
void VocalEngineProcessor::applyPresetWithSmartLock (const ve::Preset& incoming, const juce::NamedValueSet* extra, int factoryIndex)
{
    const juce::ScopedLock lock (storageLock);
    captureUndo();
    {
        const sattari::rack::EditRevision::Scope edit (editRevision);
        std::array<bool, NumSmartLocks> keep {};
        for (int c = 0; c < NumSmartLocks; ++c) keep[(size_t) c] = value (smartLockId (c)) > 0.5f;

        Preset next = incoming;
        for (int k = 0; k < NumKnobs; ++k)
        {
            if (! keep[(size_t) k]) continue;
            next.maps[(size_t) k] = working.maps[(size_t) k];
            next.knobs[(size_t) k] = value (knobIds[k]);
            next.modes[(size_t) k] = juce::roundToInt (value (modeIds[k]));
            for (int ep = 0; ep < numEP; ++ep)
                if (epInfo (ep).knob == k)
                {
                    next.base[(size_t) ep] = working.base[(size_t) ep];
                    next.overrides[(size_t) ep] = working.overrides[(size_t) ep];
                }
            for (int c = 0; c < 4; ++c) next.corners[(size_t) c].knob[(size_t) k] = working.corners[(size_t) c].knob[(size_t) k];
        }

        if (factoryIndex >= 0) currentPreset.store (factoryIndex);
        for (int k = 0; k < NumKnobs; ++k)
        {
            if (keep[(size_t) k]) continue;
            set (knobIds[k], next.knobs[(size_t) k]);
            set (modeIds[k], (float) next.modes[(size_t) k]);
            for (int d = 0; d < detailsPerKnob; ++d)
            {
                const auto id = detailId (k, d);
                if (extra != nullptr && extra->contains (id)) set (id, (float) (*extra)[id]);
                else setToDefault (apvts, id);
            }
        }
        set (pid::expression, next.expression);
        if (! keep[SmartMixer])
            for (int b = 0; b < NumBuses; ++b)
                for (int prop = 0; prop < NumBusProps; ++prop)
                {
                    if (! busHasProp (b, prop)) continue;
                    const auto id = busId (b, prop);
                    if (extra != nullptr && extra->contains (id)) set (id, (float) (*extra)[id]);
                    else setToDefault (apvts, id);
                }
        if (! keep[SmartKey] && extra != nullptr)
            for (const auto* id : { pid::key, pid::scale })
                if (extra->contains (id)) set (id, (float) (*extra)[id]);

        working = next;
        publishArch();
        transitionPending.store (true);   // modes switch instantly; blend over them
    }
    ++uiRevision;
}

void VocalEngineProcessor::loadPreset (int index)
{
    const auto& presets = factoryPresets();
    index = juce::jlimit (0, (int) presets.size() - 1, index);
    applyPresetWithSmartLock (presets[(size_t) index], nullptr, index);
}

int VocalEngineProcessor::getNumPrograms()                    { return (int) factoryPresets().size(); }
int VocalEngineProcessor::getCurrentProgram()                 { return currentPreset.load(); }
void VocalEngineProcessor::setCurrentProgram (int index)      { loadPreset (index); }
const juce::String VocalEngineProcessor::getProgramName (int index)
{
    const auto& presets = factoryPresets();
    return juce::isPositiveAndBelow (index, (int) presets.size()) ? presets[(size_t) index].name : juce::String();
}

juce::String VocalEngineProcessor::presetDisplayName() const
{
    const juce::ScopedLock lock (storageLock);
    return working.name;
}

juce::File VocalEngineProcessor::userDataFolder()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("Sattari").getChildFile ("Vocal Engine");
}

juce::File VocalEngineProcessor::userPresetFolder() { return userDataFolder().getChildFile ("Presets"); }

juce::Result VocalEngineProcessor::saveUserPreset (const juce::String& name)
{
    const auto clean = juce::File::createLegalFileName (name.trim()).substring (0, 60);
    if (clean.isEmpty()) return juce::Result::fail ("Give the preset a name.");
    Preset p;
    {
        const juce::ScopedLock lock (storageLock);
        p = working;
    }
    p.name = name.trim().substring (0, 64);
    for (int k = 0; k < NumKnobs; ++k)
    {
        p.knobs[(size_t) k] = value (knobIds[k]);
        p.modes[(size_t) k] = juce::roundToInt (value (modeIds[k]));
    }
    p.expression = value (pid::expression);

    auto* params = new juce::DynamicObject();
    for (int k = 0; k < NumKnobs; ++k)
        for (int d = 0; d < detailsPerKnob; ++d) params->setProperty (detailId (k, d), value (detailId (k, d)));
    for (int b = 0; b < NumBuses; ++b)
        for (int prop = 0; prop < NumBusProps; ++prop)
            if (busHasProp (b, prop)) params->setProperty (busId (b, prop), value (busId (b, prop)));
    params->setProperty (pid::key, value (pid::key));
    params->setProperty (pid::scale, value (pid::scale));

    auto* root = new juce::DynamicObject();
    root->setProperty ("format", "sattari-vocal-engine-user-preset");
    root->setProperty ("version", 1);
    root->setProperty ("arch", toVar (p));
    root->setProperty ("params", juce::var (params));

    const auto folder = userPresetFolder();
    if (! folder.createDirectory()) return juce::Result::fail ("Could not create " + folder.getFullPathName());
    const auto file = folder.getChildFile (clean + ".vepreset");
    if (! file.replaceWithText (juce::JSON::toString (juce::var (root)))) return juce::Result::fail ("Could not write " + file.getFullPathName());
    {
        const juce::ScopedLock lock (storageLock);
        working.name = p.name;
    }
    ++uiRevision;
    return juce::Result::ok();
}

juce::Result VocalEngineProcessor::loadUserPreset (const juce::File& file)
{
    if (! file.existsAsFile() || file.getSize() > 2 * 1024 * 1024) return juce::Result::fail ("Not a preset file.");
    const auto root = juce::JSON::parse (file.loadFileAsString());
    if (root["format"].toString() != "sattari-vocal-engine-user-preset") return juce::Result::fail ("Not a Vocal Engine preset.");
    Preset p;
    if (! fromVar (root["arch"], p)) return juce::Result::fail ("The preset's architecture is damaged.");
    juce::NamedValueSet extra;
    if (auto* obj = root["params"].getDynamicObject())
        for (const auto& prop : obj->getProperties())
        {
            auto* param = dynamic_cast<juce::RangedAudioParameter*> (apvts.getParameter (prop.name.toString()));
            if (param == nullptr || ! (prop.value.isDouble() || prop.value.isInt() || prop.value.isInt64() || prop.value.isBool())) continue;
            const float v = (float) (double) prop.value;
            if (! std::isfinite (v)) continue;
            extra.set (prop.name, param->getNormalisableRange().snapToLegalValue (juce::jlimit (param->getNormalisableRange().start, param->getNormalisableRange().end, v)));
        }
    applyPresetWithSmartLock (p, &extra, -1);
    return juce::Result::ok();
}

juce::ValueTree VocalEngineProcessor::snapshot()
{
    auto state = apvts.copyState();
    state.removeProperty ("preset", nullptr);
    state.removeProperty ("version", nullptr);
    state.setProperty ("preset", currentPreset.load(), nullptr);
    juce::ValueTree arch ("ARCH");
    {
        const juce::ScopedLock lock (storageLock);
        arch.setProperty ("json", juce::JSON::toString (toVar (working), true), nullptr);
    }
    state.appendChild (arch, nullptr);
    return state;
}

void VocalEngineProcessor::prepareTypesIn (const juce::ValueTree& tree)
{
    if (! enginePrepared) return;
    for (int s = 0; s < vr::slots; ++s)
    {
        const auto child = tree.getChildWithProperty ("id", vr::slotId (s, "type"));
        if (child.isValid()) prepareUnit (s, juce::jlimit (0, vr::typeCount - 1, (int) child.getProperty ("value", 0)));
    }
}

void VocalEngineProcessor::restore (const juce::ValueTree& paramsTree, int preset)
{
    {
        const juce::ScopedLock lock (prepareLock);
        prepareTypesIn (paramsTree);   // ready before the new types become visible to the audio thread
    }
    const sattari::rack::EditRevision::Scope edit (editRevision);
    auto copy = paramsTree.createCopy();
    copy.removeProperty ("preset", nullptr);
    copy.removeProperty ("version", nullptr);
    Preset arch;
    bool hasArch = false;
    for (int i = copy.getNumChildren(); --i >= 0;)
        if (copy.getChild (i).hasType ("ARCH"))
        {
            hasArch = hasArch || fromVar (juce::JSON::parse (copy.getChild (i).getProperty ("json").toString()), arch);
            copy.removeChild (i, nullptr);
        }
    apvts.replaceState (copy);
    currentPreset.store (juce::jlimit (0, getNumPrograms() - 1, preset));
    {
        const juce::ScopedLock lock (storageLock);
        working = hasArch ? arch : factoryPresets()[(size_t) currentPreset.load()];
    }
    publishArch();
    transitionPending.store (true);
    ++uiRevision;
}

void VocalEngineProcessor::captureUndo()
{
    const juce::ScopedLock lock (storageLock);
    history.capture (snapshot());
}
bool VocalEngineProcessor::canUndo() const { const juce::ScopedLock lock (storageLock); return history.canUndo(); }
bool VocalEngineProcessor::canRedo() const { const juce::ScopedLock lock (storageLock); return history.canRedo(); }
void VocalEngineProcessor::undo()
{
    const juce::ScopedLock lock (storageLock);
    history.undo ([this] { return snapshot(); }, [this] (const juce::ValueTree& s) { restore (s, (int) s.getProperty ("preset", 0)); });
}
void VocalEngineProcessor::redo()
{
    const juce::ScopedLock lock (storageLock);
    history.redo ([this] { return snapshot(); }, [this] (const juce::ValueTree& s) { restore (s, (int) s.getProperty ("preset", 0)); });
}
void VocalEngineProcessor::selectScene (int index)
{
    const juce::ScopedLock lock (storageLock);
    scenes.select (index, [this] { captureUndo(); }, [this] { return snapshot(); },
                   [this] (const juce::ValueTree& s) { restore (s, (int) s.getProperty ("preset", 0)); });
}
int VocalEngineProcessor::selectedScene() const { const juce::ScopedLock lock (storageLock); return scenes.index; }
void VocalEngineProcessor::selectAB (int index)
{
    const juce::ScopedLock lock (storageLock);
    comparisons.select (index, [this] { captureUndo(); }, [this] { return snapshot(); },
                        [this] (const juce::ValueTree& s) { restore (s, (int) s.getProperty ("preset", 0)); });
    activeABSide.store (comparisons.index);
}
int VocalEngineProcessor::selectedAB() const { const juce::ScopedLock lock (storageLock); return comparisons.index; }
void VocalEngineProcessor::copyAB()
{
    const juce::ScopedLock lock (storageLock);
    captureUndo();
    comparisons.slots[(size_t) (1 - comparisons.index)] = snapshot();
}
juce::ValueTree VocalEngineProcessor::comparisonSnapshot (int side)
{
    const juce::ScopedLock lock (storageLock);
    side = juce::jlimit (0, 1, side);
    return side == comparisons.index ? snapshot() : comparisons.slots[(size_t) side].createCopy();
}

void VocalEngineProcessor::setComparison (int side, const juce::ValueTree& tree)
{
    const juce::ScopedLock lock (storageLock);
    if (! juce::isPositiveAndBelow (side, 2) || side == comparisons.index || ! tree.isValid()) return;
    comparisons.slots[(size_t) side] = tree.createCopy();
    {
        const juce::ScopedLock prep (prepareLock);
        prepareTypesIn (tree);
    }
}

// ---------------------------------------------------------------------------------
// Learn My Voice
// ---------------------------------------------------------------------------------

void VocalEngineProcessor::startVoiceCapture()
{
    if (captureBuffer.empty()) return;
    captureReady.store (false);
    captureWritten.store (0);
    captureArmed.store (true, std::memory_order_release);
}

float VocalEngineProcessor::voiceCaptureProgress() const
{
    return captureBuffer.empty() ? 0.0f : (float) captureWritten.load() / (float) captureBuffer.size();
}

bool VocalEngineProcessor::takeVoiceCapture (juce::AudioBuffer<float>& out, double& rateOut)
{
    if (! captureReady.load (std::memory_order_acquire)) return false;
    out.setSize (1, (int) captureBuffer.size());
    out.copyFrom (0, 0, captureBuffer.data(), (int) captureBuffer.size());
    rateOut = sr;
    captureReady.store (false);
    return true;
}

// ---------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------

void VocalEngineProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    const juce::ScopedLock lock (storageLock);
    juce::ValueTree state ("VocalEngineState");
    state.setProperty ("version", stateVersion, nullptr);
    state.setProperty ("preset", currentPreset.load(), nullptr);
    state.setProperty ("scene", scenes.index, nullptr);
    state.setProperty ("ab", comparisons.index, nullptr);
    state.addChild (snapshot(), -1, nullptr);
    juce::ValueTree sceneStates ("SCENES"), abStates ("COMPARISONS");
    for (int i = 0; i < 3; ++i) sceneStates.addChild (i == scenes.index ? snapshot() : scenes.slots[(size_t) i].createCopy(), -1, nullptr);
    for (int i = 0; i < 2; ++i) abStates.addChild (i == comparisons.index ? snapshot() : comparisons.slots[(size_t) i].createCopy(), -1, nullptr);
    state.addChild (sceneStates, -1, nullptr);
    state.addChild (abStates, -1, nullptr);
    juce::MemoryOutputStream out (destData, false);
    state.writeToStream (out);
}

void VocalEngineProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    restoreState (data, sizeInBytes);
}

// Every parameter in a stored tree must exist, be finite and sit on its legal grid. An ARCH
// child (v3) must hold a well-formed architecture.
juce::Result VocalEngineProcessor::validParams (const juce::ValueTree& tree, bool legacy) const
{
    if (! tree.hasType (apvts.state.getType())) return juce::Result::fail ("Not a Vocal Engine parameter set.");
    juce::StringArray seen;
    int archCount = 0;
    for (const auto child : tree)
    {
        if (child.hasType ("ARCH"))
        {
            Preset probe;
            if (legacy || ++archCount > 1 || child.getNumChildren() != 0 || child.getNumProperties() != 1
                || ! fromVar (juce::JSON::parse (child.getProperty ("json").toString()), probe))
                return juce::Result::fail ("Malformed architecture.");
            continue;
        }
        const auto id = child.getProperty ("id").toString();
        const auto raw = child.getProperty ("value");
        auto* param = dynamic_cast<juce::RangedAudioParameter*> (apvts.getParameter (id));
        if (! child.hasType ("PARAM") || child.getNumChildren() != 0 || param == nullptr || seen.contains (id)
            || ! (raw.isDouble() || raw.isInt() || raw.isInt64() || raw.isBool() || (legacy && raw.isString())))
            return juce::Result::fail ("Unknown or malformed parameter: " + id);
        const float v = (float) (double) raw;
        const auto& range = param->getNormalisableRange();
        if (! std::isfinite (v) || v < range.start || v > range.end || std::abs (v - range.snapToLegalValue (v)) > 0.0001f)
            return juce::Result::fail ("Parameter out of range: " + id);
        seen.add (id);
    }
    if (! legacy && seen.size() != getParameters().size()) return juce::Result::fail ("Incomplete parameter set.");
    if (! legacy && archCount != 1) return juce::Result::fail ("Missing architecture.");
    return juce::Result::ok();
}

// An older session: its values over the defaults (v0.1: the six stages in slots 1-6;
// v0.2: every v0.3 control at its default). Keeps the stored preset index.
juce::ValueTree VocalEngineProcessor::defaultsWith (const juce::ValueTree& legacy) const
{
    juce::ValueTree tree (apvts.state.getType());
    for (auto* p : getParameters())
        if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (p))
        {
            juce::ValueTree child ("PARAM");
            child.setProperty ("id", ranged->paramID, nullptr);
            const auto stored = legacy.getChildWithProperty ("id", ranged->paramID);
            const float v = stored.isValid() ? (float) (double) stored.getProperty ("value")
                                             : ranged->convertFrom0to1 (ranged->getDefaultValue());
            child.setProperty ("value", v, nullptr);
            tree.addChild (child, -1, nullptr);
        }
    if (legacy.hasProperty ("preset")) tree.setProperty ("preset", legacy.getProperty ("preset"), nullptr);
    return tree;
}

juce::Result VocalEngineProcessor::restoreState (const void* data, int sizeInBytes)
{
    if (data == nullptr || sizeInBytes <= 0 || sizeInBytes > maximumStateBytes) return juce::Result::fail ("Invalid state size.");

    // Version 1 (v0.1): APVTS XML wrapped by copyXmlToBinary.
    if (sizeInBytes > 8 && juce::ByteOrder::littleEndianInt (data) == 0x21324356)
    {
        const auto xml = getXmlFromBinary (data, sizeInBytes);
        if (xml == nullptr || ! xml->hasTagName (apvts.state.getType())) return juce::Result::fail ("Not a Vocal Engine session.");
        const auto legacy = juce::ValueTree::fromXml (*xml);
        if (auto r = validParams (legacy, true); r.failed()) return r;
        const int preset = (int) legacy.getProperty ("preset", 0);
        if (! juce::isPositiveAndBelow (preset, 6)) return juce::Result::fail ("Invalid preset index.");
        const auto tree = defaultsWith (legacy);
        const juce::ScopedLock lock (storageLock);
        restore (tree, preset);
        history.clear();
        scenes.index = comparisons.index = 0;
        activeABSide.store (0);
        scenes.fill ([this] { return snapshot(); });
        comparisons.fill ([this] { return snapshot(); });
        return juce::Result::ok();
    }

    // Versions 2 and 3: bounded binary ValueTree.
    const auto state = sattari::rack::StateReader::read (data, (size_t) sizeInBytes, stateLimits());
    if (! state.hasType ("VocalEngineState")) return juce::Result::fail ("Not a Vocal Engine session.");
    const auto version = state.getProperty ("version");
    if (! version.isInt() || (int) version < 2 || (int) version > stateVersion) return juce::Result::fail ("Unsupported state version.");
    const bool v2 = (int) version == 2;
    const int presetLimit = v2 ? 6 : getNumPrograms();
    const auto inRange = [] (const juce::var& v, int low, int high) { return v.isInt() && (int) v >= low && (int) v <= high; };
    if (! inRange (state.getProperty ("preset"), 0, presetLimit - 1) || ! inRange (state.getProperty ("scene"), 0, 2)
        || ! inRange (state.getProperty ("ab"), 0, 1))
        return juce::Result::fail ("Invalid selection.");
    if (state.getNumChildren() != 3) return juce::Result::fail ("Missing or extra state sections.");
    auto params = state.getChildWithName (apvts.state.getType());
    const auto sceneStates = state.getChildWithName ("SCENES"), abStates = state.getChildWithName ("COMPARISONS");
    if (! params.isValid() || sceneStates.getNumChildren() != 3 || abStates.getNumChildren() != 2)
        return juce::Result::fail ("Missing or extra state sections.");
    std::array<juce::ValueTree, 6> trees { params, sceneStates.getChild (0), sceneStates.getChild (1), sceneStates.getChild (2),
                                           abStates.getChild (0), abStates.getChild (1) };
    for (auto& tree : trees)
    {
        // v0.2 trees hold every v0.2 control and none of v0.3's: validate what they hold,
        // then fill the rest with defaults. Their architecture is the stored preset's.
        if (auto r = validParams (tree, v2); r.failed()) return r;
        if (! inRange (tree.getProperty ("preset"), 0, presetLimit - 1)) return juce::Result::fail ("Invalid stored preset.");
        if (v2) tree = defaultsWith (tree);
    }

    const juce::ScopedLock lock (storageLock);
    restore (trees[0], (int) state.getProperty ("preset"));
    history.clear();
    scenes.index = (int) state.getProperty ("scene");
    comparisons.index = (int) state.getProperty ("ab");
    activeABSide.store (comparisons.index);
    for (int i = 0; i < 3; ++i) scenes.slots[(size_t) i] = trees[(size_t) (1 + i)].createCopy();
    for (int i = 0; i < 2; ++i) comparisons.slots[(size_t) i] = trees[(size_t) (4 + i)].createCopy();
    {
        const juce::ScopedLock prep (prepareLock);
        for (const auto& t : scenes.slots) prepareTypesIn (t);
        for (const auto& t : comparisons.slots) prepareTypesIn (t);
    }
    return juce::Result::ok();
}

juce::AudioProcessorParameter* VocalEngineProcessor::getBypassParameter() const
{
    return apvts.getParameter (pid::bypass);
}

juce::AudioProcessorEditor* VocalEngineProcessor::createEditor()
{
    return new VocalEngineEditor (*this);
}

#ifndef VE_HEADLESS_TEST
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new VocalEngineProcessor();
}
#endif
