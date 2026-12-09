// SPDX-License-Identifier: AGPL-3.0-or-later
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <sattari_audio_core/rack/SattariRackStateReader.h>
#include <sattari_audio_core/SattariHostTransport.h>
#include <cstring>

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
        // Rack controls, module swaps and bypass decisions follow the 32-sample control grid.
        slotStates[(size_t) s].gridStep = controlChunk;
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

    // Every parameter gesture (editor attachments, generic editors, control surfaces) records
    // an undo step when it begins; see parameterGestureChanged.
    numParams = getParameters().size();
    gestureStartValue.reset (new std::atomic<float>[(size_t) numParams]);
    gestureStartPending.reset (new std::atomic<bool>[(size_t) numParams]);
    gestureEndPending.reset (new std::atomic<bool>[(size_t) numParams]);
    for (int i = 0; i < numParams; ++i)
    {
        gestureStartValue[(size_t) i].store (0.0f);
        gestureStartPending[(size_t) i].store (false);
        gestureEndPending[(size_t) i].store (false);
    }
    for (auto* param : getParameters()) param->addListener (this);
}

VocalEngineProcessor::~VocalEngineProcessor()
{
    for (auto* param : getParameters()) param->removeListener (this);
    cancelPendingUpdate();
}

// ---------------------------------------------------------------------------------
// Latency
// ---------------------------------------------------------------------------------

int VocalEngineProcessor::getLatencyForQuality (int quality) const
{
    return currentRackLatency.load() + (quality == QualityMix ? mixLookahead : 0);
}

// Mid-stream this runs under the realign duck (updateRackLatency), so neither the limiter's
// restart nor the bypass delay's new read position is heard. The bypass delay lines are not
// cleared: they hold the dry history at every latency, and clearing them was a ~2 MB memset
// on the audio thread.
void VocalEngineProcessor::applyQuality (int quality)
{
    activeQuality = quality;
    wantedQuality = quality;
    limiter.setLookahead (quality == QualityMix ? mixLookahead : 0);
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
    // A Tracking/Mix switch changes the limiter lookahead and the latency: same duck.
    differ = differ || wantedQuality != activeQuality;
    const auto apply = [&]
    {
        int total = 0;
        bool budgets = false;
        for (int s = 0; s < vr::slots; ++s)
        {
            budgets = budgets || wanted[(size_t) s] != slotStates[(size_t) s].budget;
            slotStates[(size_t) s].setBudget (wanted[(size_t) s]);
            total += wanted[(size_t) s];
        }
        currentRackLatency.store (total);
        const bool quality = wantedQuality != activeQuality;
        if (quality) applyQuality (wantedQuality);
        realignRemaining = juce::jmax (budgets ? total + controlChunk : 0, quality ? mixLookahead + controlChunk : 0);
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
    flushPendingGestureUndo();   // after prepareLock is released (lock order: storage first)
    if (programChangePending.exchange (false)) notifyProgramChanged();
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
    // Lock order: storageLock before prepareLock, as on every message-thread path (B3).
    const juce::ScopedLock storage (storageLock);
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
    for (const auto& t : scenes.slots) prepareTypesIn (t);        // storageLock is held (above)
    for (const auto& t : comparisons.slots) prepareTypesIn (t);
    rackBuffer.setSize (2, controlChunk);
    dryScratch.setSize (2, controlChunk);
    for (auto& m : abMeters) m.prepare (sr);
    dryMeter.prepare (sr);
    wetMeter.prepare (sr);
    // A capture in progress (or finished but not taken) is cancelled by a re-prepare.
    captureBuffer.assign ((size_t) (sr * voiceCaptureSeconds), 0.0f);
    captureSize.store ((int) captureBuffer.size());
    captureSeen = captureDone = captureTaken = captureRequested.load();
    captureWrite = 0;
    captureWritten.store (0);
    captureActive.store (captureSeen);
    captureCompleted.store (captureSeen, std::memory_order_release);
    for (auto& slot : slotStates) slot.prepare (sr, 2, maximumSlotLatency);
    outputGuard.prepare (sr, 2);
    outputGuard.smoothDuck = true;   // latency and quality changes duck without a kink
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
    poisonedSlots = 0;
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

    const float* inL = buffer.getReadPointer (0);
    const float* inR = numIn > 1 ? buffer.getReadPointer (1) : inL;
    float* outL = buffer.getWritePointer (0);
    float* outR = numOut > 1 ? buffer.getWritePointer (1) : nullptr;

    int pos = 0;
    while (pos < n)
    {
        const int phase = (int) (sampleCounter % controlChunk);
        // Everything that can change what the engine does is picked up on the 32-sample grid
        // counted from playback start, never at a host block boundary, so automation gives the
        // same output whatever block sizes the host uses: the rack frame, recall blends, the
        // quality switch, NaN recovery, the control values and the latency state machine.
        if (phase == 0)
        {
            readFrame();
            // A recall or preset changes what the rack outputs mid-stream: blend into it. Module
            // swaps fade through dry inside their slot; a latency change is ducked.
            if (transitionPending.exchange (false)) outputGuard.beginTransition();
            wantedQuality = juce::jlimit (0, 1, (int) qualityParam->load());
            if (poisonedSlots != 0) recoverPoisonedSlots();
            updateControl();
            updateRackLatency (controlChunk);
        }

        const int len = std::min (n - pos, controlChunk - phase);
        const bool finite = processRun (inL + pos, inR + pos, outL + pos, outR != nullptr ? outR + pos : nullptr, len, phase == 0);
        {
            float* chunk[2] { outL + pos, outR != nullptr ? outR + pos : nullptr };
            juce::AudioBuffer<float> view (chunk, outR != nullptr ? 2 : 1, len);
            // A slot produced NaN/Inf: fade this run out from the last good sample (the next
            // runs fade back in once the slot has been reset).
            if (finite) outputGuard.output (view);
            else        outputGuard.dropout (view);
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

    // A host state load jumps to the loaded values (its recall is blended at the output),
    // so a loaded session renders like a fresh instance holding it.
    const bool snapControls = snapControlsPending.exchange (false, std::memory_order_acquire) || firstControl;
    const float knobCoef = snapControls ? 0.0f : std::exp (-(float) controlChunk / (float) (sr * 0.04));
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

    // Space at 0 is dry: the Performance Map, Expression and the corners' delay sends only add
    // Space once the knob is up (faded in over its bottom 5%).
    const float spaceGate = juce::jlimit (0.0f, 1.0f, knobSmoothed[Space] / 0.05f);
    std::array<float, NumKnobs> eff {};
    for (int k = 0; k < NumKnobs; ++k)
    {
        float delta = locked[(size_t) k] ? 0.0f : offset ([k] (const Corner& c) { return c.knob[(size_t) k]; });
        if (k == Space) delta *= spaceGate;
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
        at (s, EP::DelaySend)  += expression * 0.25f * sustain * spaceGate;
        at (s, EP::ReverbDuck) += offset ([] (const Corner& c) { return c.reverbDuck; });
        at (s, EP::DelayDuck)  += offset ([] (const Corner& c) { return c.delayDuck; });
        at (s, EP::DelaySend)  += offset ([] (const Corner& c) { return c.delaySend; }) * spaceGate;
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

    tailSeconds.store ((float) SpaceProcessor::tailSeconds (sp), std::memory_order_relaxed);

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
    // the quieter one, never boosted. Bypass: the dry signal is turned down to the processed
    // one, never up: there is no limiter after it, so a boost could clip, and host bypass
    // should stay as close to the untouched input as it can.
    const bool match = abMatchParam->load() > 0.5f;
    const float la = abMeters[0].lufs(), lb = abMeters[1].lufs();
    float abTrimDb = 0.0f, bypassTrimDb = 0.0f;
    if (match && la > -90.0f && lb > -90.0f)
        abTrimDb = juce::jlimit (-12.0f, 0.0f, std::min (la, lb) - (activeABSide.load() == 0 ? la : lb));
    const float dryL = dryMeter.lufs(), wetL = wetMeter.lufs();
    if (match && dryL > -90.0f && wetL > -90.0f)
        bypassTrimDb = juce::jlimit (-12.0f, 0.0f, wetL - dryL);
    matchTarget = dbToGain (abTrimDb);
    bypassTrimTarget = dbToGain (bypassTrimDb);

    if (snapControls)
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

void VocalEngineProcessor::recoverPoisonedSlots()
{
    // On the control grid, so a unit's own grid (Space's throws, Lock's Vox switch) stays
    // aligned with the processor's. Resetting a slot clears its delay lines; this runs only
    // after a slot has produced NaN/Inf, never in normal operation.
    for (int s = 0; s < vr::slots; ++s)
    {
        if ((poisonedSlots & (1u << s)) == 0) continue;
        auto& slot = slotStates[(size_t) s];
        for (const int type : { slot.lastType, frame.types[(size_t) s] })
            if (auto* unit = units.get (s, type); unit != nullptr && unit->prepared) unit->resetUnit();
        slot.reset();
    }
    poisonedSlots = 0;
}

bool VocalEngineProcessor::processRun (const float* inL, const float* inR, float* outL, float* outR, int n, bool chunkStart)
{
    float main[controlChunk], wetL[controlChunk], wetR[controlChunk], dryL[controlChunk], dryR[controlChunk];
    float inMax = 0.0f;
    bool finite = true;

    // NaN/Inf input never reaches the engine (a single one would stay in the gate envelope,
    // the reverb and the limiter until a reset): it is replaced by silence, and absurd levels
    // are held to +36 dBFS so nothing downstream can overflow.
    const auto clean = [] (float v) noexcept { return std::isfinite (v) ? juce::jlimit (-64.0f, 64.0f, v) : 0.0f; };
    for (int i = 0; i < n; ++i)
    {
        dryL[i] = clean (inL[i]);
        dryR[i] = clean (inR[i]);
        inGain = inGainTarget + gainCoef * (inGain - inGainTarget);
        const float x = 0.5f * (dryL[i] + dryR[i]) * inGain;
        inMax = std::max (inMax, std::abs (x));
        main[i] = x;
        analyzer.push (x);
    }

    // Learn My Voice: the level-set input, before the gate, into a buffer sized at prepare.
    // A new request (a generation number) restarts the write here, on the audio thread.
    if (const int requested = captureRequested.load (std::memory_order_acquire); requested != captureSeen)
    {
        captureSeen = requested;
        captureWrite = 0;
        captureWritten.store (0, std::memory_order_relaxed);
        captureActive.store (requested, std::memory_order_release);
    }
    if (captureSeen != captureDone)
    {
        const int size = (int) captureBuffer.size();
        for (int i = 0; i < n && captureWrite < size; ++i) captureBuffer[(size_t) captureWrite++] = main[i];
        captureWritten.store (captureWrite, std::memory_order_relaxed);
        if (captureWrite >= size) { captureDone = captureSeen; captureCompleted.store (captureDone, std::memory_order_release); }
    }

    gate.process (main, n, -55.0f);

    // The rack: eight slots in series on a stereo bus that starts as the mono vocal.
    juce::AudioBuffer<float> bus (rackBuffer.getArrayOfWritePointers(), 2, n);
    bus.copyFrom (0, 0, main, n);
    bus.copyFrom (1, 0, main, n);
    sattari::host::TransportSnapshot transport;
    transport.bpm = bpm;
    context.sendsValid = false;
    context.sendsFull = true;
    float trace[controlChunk], previous[7][controlChunk];
    std::array<float, 64>* sends[] = { &context.sendRevL, &context.sendRevR, &context.sendDelL, &context.sendDelR, &context.sendAtmL, &context.sendAtmR };
    for (int s = 0; s < vr::slots; ++s)
    {
        const int type = frame.types[(size_t) s];
        auto* unit = units.get (s, type);
        if (type != vr::empty && (unit == nullptr || ! unit->prepared)) { triggerAsyncUpdate(); unit = nullptr; }
        auto& slot = slotStates[(size_t) s];
        // Sends written by an earlier Layers slot, kept in case this slot is a Layers too.
        const bool hadSends = context.sendsValid;
        if (hadSends)
        {
            for (int k = 0; k < 6; ++k) std::copy (sends[k]->begin(), sends[k]->begin() + n, previous[k]);
            for (int i = 0; i < n; ++i) previous[6][i] = context.sendsFull ? 1.0f : context.sendWeight[(size_t) i];
        }
        context.sendsWritten = false;
        slot.gridStart = chunkStart;
        slot.wetTrace = trace;
        slot.process (type, frame.bypass[(size_t) s], frame.values[(size_t) s], bus, dryScratch, false,
            [&] (int previousType, int)
            {
                if (auto* previousUnit = units.get (s, previousType); previousUnit != nullptr && previousUnit->prepared) previousUnit->resetUnit();
                if (unit != nullptr) unit->resetUnit();
            },
            [&] (int c) { return unit != nullptr && unit->stepped (c); },
            [&] (int runType, const std::array<float, vr::controls>& values) -> sattari::rack::SlotRun
            {
                // While a replaced module fades out it keeps running with its last settings.
                // In grid mode the values hold for the whole chunk, so this is idempotent
                // across the runs of a chunk a host block split.
                auto* running = runType == type ? unit : units.get (s, runType);
                if (running == nullptr || ! running->prepared) return { 0, false };
                running->apply (values);
                noMidi.clear();
                running->process (bus, noMidi, transport);
                return { running->unitLatency(), true };
            });
        slot.wetTrace = nullptr;

        // A Layers slot wrote sends: they follow its wet level, so a bypassed or swapped-out
        // Layers feeds the returns nothing, and a bypass fades them with the slot's 10 ms ramp.
        if (context.sendsWritten)
        {
            bool full = true;
            for (int i = 0; i < n; ++i) full = full && trace[i] >= 1.0f;
            if (! full)
            {
                bool any = false;
                for (int i = 0; i < n; ++i)
                {
                    const float g = trace[i], keep = 1.0f - g;
                    for (int k = 0; k < 6; ++k)
                        (*sends[k])[(size_t) i] = g * (*sends[k])[(size_t) i] + keep * (hadSends ? previous[k][i] : 0.0f);
                    context.sendWeight[(size_t) i] = g + keep * (hadSends ? previous[6][i] : 0.0f);
                    any = any || context.sendWeight[(size_t) i] > 0.0f;
                }
                context.sendsValid = any;
            }
            context.sendsFull = full;
        }

        // A slot that produced NaN/Inf is silenced for the rest of this chunk and reset at the
        // next chunk start; nothing it made reaches the slots after it.
        bool slotFinite = (poisonedSlots & (1u << s)) == 0;
        for (int ch = 0; ch < 2 && slotFinite; ++ch)
        {
            const float* x = bus.getReadPointer (ch);
            for (int i = 0; i < n; ++i) slotFinite = slotFinite && std::isfinite (x[i]);
        }
        if (! slotFinite)
        {
            poisonedSlots |= 1u << s;
            bus.clear();
            context.sendsValid = false;
            finite = false;
        }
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
        float l = wl + bypassMix * (dl * bypassTrim - wl);
        float r = wr + bypassMix * (dr * bypassTrim - wr);
        if (! std::isfinite (l) || ! std::isfinite (r)) { l = r = 0.0f; finite = false; }   // last line of defence
        outMax = std::max (outMax, std::max (std::abs (l), std::abs (r)));
        if (outR != nullptr) { outL[i] = l; outR[i] = r; }
        else                 { outL[i] = 0.5f * (l + r); }
    }

    inPeak.store (std::max (inMax, inPeak.load (std::memory_order_relaxed) * 0.995f), std::memory_order_relaxed);
    outPeak.store (std::max (outMax, outPeak.load (std::memory_order_relaxed) * 0.995f), std::memory_order_relaxed);
    return finite;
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
    const InternalEdit internal (*this);
    { const sattari::rack::EditRevision::Scope edit (editRevision); selectModuleInternal (slot, type); }
    ++uiRevision;
}

void VocalEngineProcessor::setSlotBypass (int slot, bool bypassed)
{
    if (! juce::isPositiveAndBelow (slot, vr::slots)) return;
    const juce::ScopedLock lock (storageLock);
    captureUndo();
    const InternalEdit internal (*this);
    set (vr::slotId (slot, "bypass"), bypassed ? 1.0f : 0.0f);
    ++uiRevision;
}

void VocalEngineProcessor::moveModule (int slot, int direction)
{
    const int other = slot + direction;
    if (! juce::isPositiveAndBelow (slot, vr::slots) || ! juce::isPositiveAndBelow (other, vr::slots) || (direction != -1 && direction != 1)) return;
    const juce::ScopedLock lock (storageLock);
    captureUndo();
    const InternalEdit internal (*this);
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
    const InternalEdit internal (*this);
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
    const auto now = juce::Time::getMillisecondCounterHiRes();
    // Coalesce only value edits of a pinned setting (a drag, wheel or keyboard steps). Pinning or
    // unpinning is always its own step. A drag whose end was lost stops coalescing after 30 s.
    const bool valueEdit = std::isfinite (v) && std::isfinite (working.overrides[(size_t) ep]);
    const bool inDrag = pinEditOpen && ep == pinCoalesceEp && now - pinEditStartedAt < pinDragLimitMs;
    const bool coalesce = valueEdit && (inDrag || (ep == pinCoalesceEp && now < pinCoalesceUntil));
    // Pinning starts a step that the edits right after it (or the rest of its drag) join;
    // unpinning is a step of its own and ends any drag.
    if (! coalesce) { captureUndo(); if (! std::isfinite (v)) pinEditOpen = false; }
    pinCoalesceEp = ep;
    pinCoalesceUntil = std::isfinite (v) ? now + pinCoalesceMs : 0.0;
    pinWindowFromPin = ! coalesce && ! valueEdit;
    working.overrides[(size_t) ep] = std::isfinite (v) ? juce::jlimit (epInfo (ep).min, epInfo (ep).max, v) : noOverride();
    publishArch();
    ++uiRevision;
}

void VocalEngineProcessor::beginPinEdit (int ep)
{
    if (! juce::isPositiveAndBelow (ep, numEP)) return;
    const juce::ScopedLock lock (storageLock);
    const auto now = juce::Time::getMillisecondCounterHiRes();
    // Keyboard steps arrive as short drags: one inside the coalescing window continues the step,
    // unless the window was opened by pinning: the first gesture after a pin is a step of its own.
    if (! (ep == pinCoalesceEp && now < pinCoalesceUntil) || pinWindowFromPin) captureUndo();
    pinWindowFromPin = false;
    pinEditOpen = true;
    pinEditStartedAt = now;
    pinCoalesceEp = ep;
}

void VocalEngineProcessor::endPinEdit()
{
    const juce::ScopedLock lock (storageLock);
    pinEditOpen = false;
    pinCoalesceUntil = juce::Time::getMillisecondCounterHiRes() + pinCoalesceMs;
}

juce::StringArray VocalEngineProcessor::applyPlan (const ve::Plan& plan)
{
    juce::StringArray done;
    if (plan.empty()) return done;
    const juce::ScopedLock lock (storageLock);
    captureUndo();
    const InternalEdit internal (*this);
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
// layout and any shared-module settings are left alone. factoryIndex -1 = a user preset:
// the session's preset becomes custom (-1) and the host is told the program changed.
void VocalEngineProcessor::applyPresetWithSmartLock (const ve::Preset& incoming, const juce::NamedValueSet* extra, int factoryIndex)
{
    {
        const juce::ScopedLock lock (storageLock);
        captureUndo();
        const InternalEdit internal (*this);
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
                for (int c = 0; c < 4; ++c)
                {
                    next.corners[(size_t) c].knob[(size_t) k] = working.corners[(size_t) c].knob[(size_t) k];
                    if (k == Space)   // the corner duck and send offsets belong to Space
                    {
                        next.corners[(size_t) c].reverbDuck = working.corners[(size_t) c].reverbDuck;
                        next.corners[(size_t) c].delayDuck = working.corners[(size_t) c].delayDuck;
                        next.corners[(size_t) c].delaySend = working.corners[(size_t) c].delaySend;
                    }
                }
            }

            currentPreset.store (factoryIndex >= 0 ? factoryIndex : -1);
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
    notifyProgramChanged();
}

void VocalEngineProcessor::notifyProgramChanged()
{
    updateHostDisplay (ChangeDetails().withProgramChanged (true));
}

void VocalEngineProcessor::loadPreset (int index)
{
    const auto& presets = factoryPresets();
    index = juce::jlimit (0, (int) presets.size() - 1, index);
    applyPresetWithSmartLock (presets[(size_t) index], nullptr, index);
}

int VocalEngineProcessor::getNumPrograms()    { return (int) factoryPresets().size(); }
int VocalEngineProcessor::getCurrentProgram() { return currentPreset.load(); }   // -1: custom

// A host program change is an ordinary preset load: one undo step. Asking for the program
// that is already current does nothing, so a host that re-sends the current program after
// restoring a session does not wipe the session's details, mixer and pins.
void VocalEngineProcessor::setCurrentProgram (int index)
{
    if (! juce::isPositiveAndBelow (index, getNumPrograms()) || index == currentPreset.load()) return;
    loadPreset (index);
}

const juce::String VocalEngineProcessor::getProgramName (int index)
{
    const auto& presets = factoryPresets();
    if (juce::isPositiveAndBelow (index, (int) presets.size())) return presets[(size_t) index].name;
    if (index == -1 && currentPreset.load() == -1)   // the custom program: the user preset's name
    {
        const auto name = presetDisplayName();
        return name.isNotEmpty() ? name : juce::String ("Custom");
    }
    return {};
}

juce::String VocalEngineProcessor::presetDisplayName() const
{
    const juce::ScopedLock lock (storageLock);
    return working.name;
}

juce::File VocalEngineProcessor::userDataFolder()
{
    const auto base = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
   #if JUCE_MAC
    // userApplicationDataDirectory is ~/Library on macOS; user data belongs in
    // ~/Library/Application Support. v0.3 betas wrote to ~/Library/Sattari: copy that once.
    const auto folder = base.getChildFile ("Application Support").getChildFile ("Sattari").getChildFile ("Vocal Engine");
    static std::once_flag migrated;
    std::call_once (migrated, [&folder, legacy = base.getChildFile ("Sattari").getChildFile ("Vocal Engine")]
    {
        if (legacy.isDirectory() && ! folder.exists()) legacy.copyDirectoryTo (folder);
    });
    return folder;
   #else
    return base.getChildFile ("Sattari").getChildFile ("Vocal Engine");
   #endif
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
        currentPreset.store (-1);   // the session now is that user preset
    }
    ++uiRevision;
    notifyProgramChanged();
    return juce::Result::ok();
}

juce::Result VocalEngineProcessor::loadUserPreset (const juce::File& file)
{
    if (! file.existsAsFile() || file.getSize() > 2 * 1024 * 1024) return juce::Result::fail ("Not a preset file.");
    const auto root = parseJsonBounded (file.loadFileAsString());   // B4: nesting checked before parsing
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

// Applies a canonical snapshot. Only parameters whose value differs are changed, each in its
// own host gesture (S3), so the host records what really moved and nothing else is touched.
void VocalEngineProcessor::restore (const juce::ValueTree& paramsTree, int preset)
{
    const juce::ScopedLock lock (storageLock);
    {
        const juce::ScopedLock prep (prepareLock);
        prepareTypesIn (paramsTree);   // ready before the new types become visible to the audio thread
    }
    const InternalEdit internal (*this);
    const auto& params = getParameters();
    std::vector<float> wanted ((size_t) params.size());
    for (int i = 0; i < params.size(); ++i)
        if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (params[i]))
            wanted[(size_t) i] = ranged->convertFrom0to1 (ranged->getDefaultValue());
    Preset arch;
    bool hasArch = false;
    for (const auto child : paramsTree)
    {
        if (child.hasType ("ARCH"))
        {
            if (! hasArch) hasArch = fromVar (parseJsonBounded (child.getProperty ("json").toString()), arch);
            continue;
        }
        if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (apvts.getParameter (child.getProperty ("id").toString())))
        {
            const float v = (float) (double) child.getProperty ("value");
            if (std::isfinite (v)) wanted[(size_t) ranged->getParameterIndex()] = ranged->getNormalisableRange().snapToLegalValue (v);
        }
    }
    {
        const sattari::rack::EditRevision::Scope edit (editRevision);
        for (int i = 0; i < params.size(); ++i)
        {
            auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (params[i]);
            if (ranged == nullptr) continue;
            const float target = wanted[(size_t) i];
            // Compare raw normalised values: a host can leave a switch at, say, 0.26 (still "off");
            // comparing snapped values would skip it and the host would never see the restored 0.
            if (juce::approximatelyEqual (ranged->getValue(), ranged->convertTo0to1 (target))) continue;
            ranged->beginChangeGesture();
            ranged->setValueNotifyingHost (ranged->convertTo0to1 (target));
            ranged->endChangeGesture();
        }
    }
    const int previousPreset = currentPreset.load();
    const auto previousName = working.name;
    currentPreset.store (juce::isPositiveAndBelow (preset, getNumPrograms()) ? preset : -1);
    working = hasArch ? arch : factoryPresets()[(size_t) juce::jmax (0, currentPreset.load())];
    publishArch();
    transitionPending.store (true);
    ++uiRevision;
    // Told from the message thread with no lock held (a host may call back into us).
    if (previousPreset != currentPreset.load() || previousName != working.name) { programChangePending.store (true); triggerAsyncUpdate(); }
}

// ---- Undo: one step per edit, recorded centrally (S2, S4) ----

VocalEngineProcessor::InternalEdit::InternalEdit (VocalEngineProcessor& o)
    : owner (o), previous (o.internalThread.load())
{
    ++owner.internalDepth;   // the caller holds storageLock
    owner.internalThread.store (juce::Thread::getCurrentThreadId());
}

VocalEngineProcessor::InternalEdit::~InternalEdit()
{
    if (--owner.internalDepth == 0) owner.internalThread.store (nullptr);
    else owner.internalThread.store (previous);
}

VocalEngineProcessor::OneUndoStep::OneUndoStep (VocalEngineProcessor& o)
    : owner (o), lock (o.storageLock)
{
    owner.captureUndo();
    ++owner.undoBatchDepth;
    internal = std::make_unique<InternalEdit> (owner);   // its parameter gestures are not user gestures
}

VocalEngineProcessor::OneUndoStep::~OneUndoStep()
{
    internal.reset();
    --owner.undoBatchDepth;
}

bool VocalEngineProcessor::internalEditOnThisThread() const noexcept
{
    return internalThread.load() == juce::Thread::getCurrentThreadId();
}

VocalEngineProcessor::HistoryState VocalEngineProcessor::historyState()
{
    const juce::ScopedLock lock (storageLock);
    HistoryState h;
    h.live = snapshot();
    h.scenes = scenes.slots;
    h.comparisons = comparisons.slots;
    h.scene = scenes.index;
    h.ab = comparisons.index;
    return h;
}

void VocalEngineProcessor::restoreHistory (const HistoryState& h)
{
    const juce::ScopedLock lock (storageLock);
    scenes.slots = h.scenes;
    comparisons.slots = h.comparisons;
    scenes.index = h.scene;
    comparisons.index = h.ab;
    activeABSide.store (comparisons.index);
    {
        const juce::ScopedLock prep (prepareLock);
        for (const auto& t : scenes.slots) prepareTypesIn (t);
        for (const auto& t : comparisons.slots) prepareTypesIn (t);
    }
    restore (h.live, (int) h.live.getProperty ("preset", 0));
}

bool VocalEngineProcessor::recordStep (HistoryState h)
{
    const juce::ScopedLock lock (storageLock);
    if (undoBatchDepth > 0) return false;   // inside a OneUndoStep: its first capture covers it
    const auto sameTree = [] (const juce::ValueTree& a, const juce::ValueTree& b) { return a == b || a.isEquivalentTo (b); };
    const bool recorded = history.captureUnlessSame (std::move (h), [&] (const HistoryState& a, const HistoryState& b)
    {
        if (a.scene != b.scene || a.ab != b.ab) return false;
        for (size_t i = 0; i < a.scenes.size(); ++i) if (! sameTree (a.scenes[i], b.scenes[i])) return false;
        for (size_t i = 0; i < a.comparisons.size(); ++i) if (! sameTree (a.comparisons[i], b.comparisons[i])) return false;
        return a.live.isEquivalentTo (b.live);
    });
    if (recorded && ! pinEditOpen) pinCoalesceEp = -1;   // any other step ends a pin's coalescing
    return recorded;
}

void VocalEngineProcessor::captureUndo()
{
    flushPendingGestureUndo();   // a gesture that just ended lands before this step
    const juce::ScopedLock lock (storageLock);
    recordStep (historyState());
}

// User gestures on host parameters record one undo step each, holding the values from before
// the gesture. The processor's own changes (presets, recalls, plans, rack edits) are not user
// gestures: they record their own single step (InternalEdit). Nothing here runs on the audio
// thread except lock-free stores.
void VocalEngineProcessor::parameterGestureChanged (int index, bool starting)
{
    if (! juce::isPositiveAndBelow (index, numParams) || internalEditOnThisThread()) return;
    // Lock-free stores only, on every thread: JUCE holds the parameter's listener lock while it
    // calls us, and restore() holds storageLock while it sets parameters, so taking storageLock
    // here could deadlock. The step is recorded when the gesture ends, on the message thread.
    if (starting)
    {
        // A gesture that ended and has not been recorded yet becomes its own step before this one
        // begins. tryEnter never waits, so this cannot deadlock; if the lock is busy the step is
        // recorded at the next flush, together with this gesture.
        if (gesturesPending.load() && juce::MessageManager::existsAndIsCurrentThread() && storageLock.tryEnter())
        {
            flushPendingGestureUndo();
            storageLock.exit();
        }
        gestureStartValue[(size_t) index].store (getParameters()[index]->getValue());
        gestureStartPending[(size_t) index].store (true);   // "open": a later begin just restarts it
        return;
    }
    gestureEndPending[(size_t) index].store (true);
    gesturesPending.store (true);
    triggerAsyncUpdate();
}

// One step for the gestures that ended since the last flush (an XY control ending two at once
// shares one), recorded only for parameters whose value actually changed: a click that moves
// nothing leaves the history (and Redo) alone. A begin without an end never records and never
// blocks other gestures. Message thread only; history operations flush first.
void VocalEngineProcessor::flushPendingGestureUndo()
{
    if (! juce::MessageManager::existsAndIsCurrentThread() || ! gesturesPending.exchange (false)) return;
    std::vector<std::pair<int, float>> changed;
    for (int i = 0; i < numParams; ++i)
    {
        if (! gestureEndPending[(size_t) i].exchange (false)) continue;
        if (! gestureStartPending[(size_t) i].exchange (false)) continue;
        const float start = gestureStartValue[(size_t) i].load();
        if (! juce::approximatelyEqual (start, getParameters()[i]->getValue())) changed.emplace_back (i, start);
    }
    if (changed.empty()) return;
    const juce::ScopedLock lock (storageLock);
    auto h = historyState();
    h.live = h.live.createCopy();
    for (const auto& [i, start] : changed)
        if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (getParameters()[i]))
        {
            auto child = h.live.getChildWithProperty ("id", ranged->paramID);
            if (child.isValid()) child.setProperty ("value", ranged->convertFrom0to1 (start), nullptr);
        }
    recordStep (std::move (h));
}

bool VocalEngineProcessor::canUndo() const
{
    const_cast<VocalEngineProcessor*> (this)->flushPendingGestureUndo();
    const juce::ScopedLock lock (storageLock);
    return history.canUndo();
}
bool VocalEngineProcessor::canRedo() const
{
    const_cast<VocalEngineProcessor*> (this)->flushPendingGestureUndo();
    const juce::ScopedLock lock (storageLock);
    return history.canRedo();
}
void VocalEngineProcessor::undo()
{
    flushPendingGestureUndo();
    const juce::ScopedLock lock (storageLock);
    pinCoalesceEp = -1;
    history.undo ([this] { return historyState(); }, [this] (const HistoryState& h) { restoreHistory (h); });
}
void VocalEngineProcessor::redo()
{
    flushPendingGestureUndo();
    const juce::ScopedLock lock (storageLock);
    pinCoalesceEp = -1;
    history.redo ([this] { return historyState(); }, [this] (const HistoryState& h) { restoreHistory (h); });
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

// Stores a tree in the other side. The tree is made canonical first (so the session always
// reloads) and the overwrite is one undo step (the stored slots are part of every step).
void VocalEngineProcessor::setComparison (int side, const juce::ValueTree& tree)
{
    const juce::ScopedLock lock (storageLock);
    if (! juce::isPositiveAndBelow (side, 2) || side == comparisons.index || ! tree.isValid()) return;
    LoadLog log;
    const auto canonical = repairSnapshot (tree, Schema::v3, validPreset (tree.getProperty ("preset"), Schema::v3), log);
    if (! canonical.isValid()) return;
    captureUndo();
    comparisons.slots[(size_t) side] = canonical;
    {
        const juce::ScopedLock prep (prepareLock);
        prepareTypesIn (canonical);
    }
}

// ---------------------------------------------------------------------------------
// Learn My Voice
// ---------------------------------------------------------------------------------

void VocalEngineProcessor::startVoiceCapture()
{
    const juce::ScopedLock lock (prepareLock);
    if (captureBuffer.empty()) return;
    captureRequested.fetch_add (1, std::memory_order_acq_rel);   // the audio thread restarts the write
}

float VocalEngineProcessor::voiceCaptureProgress() const
{
    const int size = captureSize.load();
    // Until the audio thread has picked up the latest request, the previous progress is stale.
    if (size <= 0 || captureActive.load (std::memory_order_acquire) != captureRequested.load()) return 0.0f;
    return (float) captureWritten.load (std::memory_order_relaxed) / (float) size;
}

bool VocalEngineProcessor::takeVoiceCapture (juce::AudioBuffer<float>& out, double& rateOut)
{
    const juce::ScopedLock lock (prepareLock);
    // Only the latest request, once finished, and only once. No newer request is pending, so
    // the audio thread is not writing the buffer while it is copied.
    const int done = captureCompleted.load (std::memory_order_acquire);
    if (done == captureTaken || done != captureRequested.load() || captureBuffer.empty()) return false;
    out.setSize (1, (int) captureBuffer.size());
    out.copyFrom (0, 0, captureBuffer.data(), (int) captureBuffer.size());
    rateOut = sr;
    captureTaken = done;
    return true;
}

// ---------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------

namespace
{
// v0.1 sessions are XML. juce::XmlDocument recurses once per element level, so the text is
// checked first, without recursing (B4). Closing tags are not trusted (a processing
// instruction or doctype could hide fake ones), so the check bounds the number of elements
// that are not self-closing, which bounds the nesting depth. Real v0.1 state has one (the
// root; every PARAM is self-closing).
constexpr int maximumXmlDepth = 8;

bool xmlNestingWithin (const juce::String& text, int maximumDepth)
{
    const auto x = text.toStdString();
    int depth = 0;
    size_t i = 0;
    const auto skipPast = [&] (const char* end)
    {
        const auto at = x.find (end, i);
        i = at == std::string::npos ? x.size() : at + std::strlen (end);
    };
    while (i < x.size())
    {
        if (x[i++] != '<') continue;
        if (x.compare (i, 3, "!--") == 0)           { skipPast ("-->"); continue; }
        if (x.compare (i, 8, "![CDATA[") == 0)      { skipPast ("]]>"); continue; }
        if (i < x.size() && (x[i] == '?' || x[i] == '!')) { skipPast (">"); continue; }
        if (i < x.size() && x[i] == '/')            { skipPast (">"); continue; }
        // An opening tag: find its end outside attribute quotes; "/>" closes it at once.
        char quote = 0, previous = 0;
        for (; i < x.size(); ++i)
        {
            const char ch = x[i];
            if (quote != 0) { if (ch == quote) quote = 0; }
            else if (ch == '"' || ch == '\'') quote = ch;
            else if (ch == '>') break;
            previous = ch;
        }
        if (i >= x.size()) break;
        ++i;
        if (previous != '/' && ++depth > maximumDepth) return false;
    }
    return true;
}

bool numeric (const juce::var& v) { return v.isDouble() || v.isInt() || v.isInt64() || v.isBool(); }
} // namespace

void VocalEngineProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    const juce::ScopedLock lock (storageLock);
    // Stored slots are canonical by construction; a slot that is not (a future code path)
    // is repaired here rather than written in a form the loader would refuse (B1).
    const auto stored = [this] (const juce::ValueTree& t)
    {
        if (isCanonical (t)) return t.createCopy();
        LoadLog ignored;
        auto fixed = repairSnapshot (t, Schema::v3, -1, ignored);
        return fixed.isValid() ? fixed : snapshot();
    };
    juce::ValueTree state ("VocalEngineState");
    state.setProperty ("version", stateVersion, nullptr);
    state.setProperty ("preset", currentPreset.load(), nullptr);
    state.setProperty ("scene", scenes.index, nullptr);
    if (const int w = editorWidth.load(); w > 0) state.setProperty ("editorWidth", w, nullptr);   // optional; older builds ignore it
    state.setProperty ("ab", comparisons.index, nullptr);
    state.addChild (snapshot(), -1, nullptr);
    juce::ValueTree sceneStates ("SCENES"), abStates ("COMPARISONS");
    for (int i = 0; i < 3; ++i) sceneStates.addChild (i == scenes.index ? snapshot() : stored (scenes.slots[(size_t) i]), -1, nullptr);
    for (int i = 0; i < 2; ++i) abStates.addChild (i == comparisons.index ? snapshot() : stored (comparisons.slots[(size_t) i]), -1, nullptr);
    state.addChild (sceneStates, -1, nullptr);
    state.addChild (abStates, -1, nullptr);
    juce::MemoryOutputStream out (destData, false);
    state.writeToStream (out);
}

// A host gives no way to answer a load, so a refused or repaired state is reported through
// getLastStateLoadReport() (the editor shows it) and, in debug builds, logged.
void VocalEngineProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    const auto result = restoreState (data, sizeInBytes);
    if (result.failed())
    {
        DBG ("Vocal Engine: session not loaded: " << result.getErrorMessage());
    }
}

VocalEngineProcessor::StateLoadReport VocalEngineProcessor::getLastStateLoadReport() const
{
    const juce::ScopedLock lock (reportLock);
    return lastLoadReport;
}

void VocalEngineProcessor::publishLoadReport (const juce::Result& r, const LoadLog& log)
{
    StateLoadReport report;
    if (r.failed())
    {
        report.outcome = StateLoadReport::Outcome::refused;
        report.summary = "The session could not be loaded: " + r.getErrorMessage() + " Settings were left unchanged.";
        report.details.add (r.getErrorMessage());
    }
    else if (log.repaired())
    {
        report.outcome = StateLoadReport::Outcome::repaired;
        const auto plural = [] (int n, const char* what) { return juce::String (n) + " " + what + (n == 1 ? "" : "s"); };
        if (log.unknown > 0)    report.details.add (plural (log.unknown, "unknown setting") + " ignored");
        if (log.missing > 0)    report.details.add (plural (log.missing, "missing setting") + " set to default");
        if (log.adjusted > 0)   report.details.add (plural (log.adjusted, "value") + " outside the legal range adjusted");
        if (log.duplicates > 0) report.details.add (plural (log.duplicates, "duplicate setting") + " ignored");
        report.details.addArray (log.notes);
        report.summary = "The session was loaded with repairs: " + report.details.joinIntoString ("; ") + ".";
    }
    else
    {
        report.outcome = StateLoadReport::Outcome::loaded;
    }
    const juce::ScopedLock lock (reportLock);
    report.revision = loadReportRevision.load() + 1;
    lastLoadReport = report;
    loadReportRevision.store (report.revision);
}

juce::Result VocalEngineProcessor::restoreState (const void* data, int sizeInBytes)
{
    LoadLog log;
    const auto result = restoreStateInternal (data, sizeInBytes, log);
    publishLoadReport (result, log);
    return result;
}

// -2 = not a usable preset index. v0.1 and v0.2 had six factory presets.
int VocalEngineProcessor::validPreset (const juce::var& v, Schema schema) const
{
    if (! (v.isInt() || v.isInt64() || v.isDouble())) return -2;
    const double d = (double) v;
    const int limit = schema == Schema::v3 ? (int) factoryPresets().size() : 6;
    if (! std::isfinite (d) || ! juce::exactlyEqual (d, std::floor (d)) || d < -1.0 || d >= (double) limit) return -2;
    if (d < 0.0 && schema != Schema::v3) return -2;
    return (int) d;
}

bool VocalEngineProcessor::isCanonical (const juce::ValueTree& tree) const
{
    if (! tree.hasType (apvts.state.getType()) || tree.getNumChildren() != numParams + 1) return false;
    if (validPreset (tree.getProperty ("preset"), Schema::v3) < -1) return false;
    for (int i = 0; i < numParams; ++i) if (! tree.getChild (i).hasType ("PARAM")) return false;
    return tree.getChild (numParams).hasType ("ARCH");
}

// Builds the canonical form of a stored snapshot (see the header): what can be understood is
// kept, the rest repaired and counted in log. presetHint is used when the tree has no preset
// property of its own. Returns an invalid tree only if this is not a parameter set at all.
juce::ValueTree VocalEngineProcessor::repairSnapshot (const juce::ValueTree& tree, Schema schema, int presetHint, LoadLog& log) const
{
    if (! tree.hasType (apvts.state.getType())) return {};
    juce::ValueTree out (tree.getType());

    int preset = presetHint;
    if (tree.hasProperty ("preset"))
    {
        preset = validPreset (tree.getProperty ("preset"), schema);
        if (preset < -1) { preset = -1; log.note ("a preset this version does not have is kept as a custom preset"); }
    }
    out.setProperty ("preset", preset, nullptr);

    const auto& params = getParameters();
    std::vector<bool> seen ((size_t) params.size(), false);
    juce::String archJson;
    bool archBad = false;
    for (const auto child : tree)
    {
        if (child.hasType ("ARCH"))
        {
            if (schema == Schema::v3 && archJson.isEmpty())
            {
                const auto json = child.getProperty ("json").toString();
                Preset probe;
                if (fromVar (parseJsonBounded (json), probe)) archJson = json;
                else archBad = true;
            }
            else log.note ("an extra architecture was ignored");
            continue;
        }
        auto* ranged = child.hasType ("PARAM") ? dynamic_cast<juce::RangedAudioParameter*> (apvts.getParameter (child.getProperty ("id").toString()))
                                               : nullptr;
        if (ranged == nullptr) { ++log.unknown; continue; }
        const int index = ranged->getParameterIndex();
        if (seen[(size_t) index]) { ++log.duplicates; continue; }
        auto raw = child.getProperty ("value");
        if (schema == Schema::v1 && raw.isString()) raw = raw.toString().getDoubleValue();   // v0.1 XML stores text
        if (! numeric (raw)) continue;   // unreadable: counted as missing below
        const float v = (float) (double) raw;
        if (! std::isfinite (v)) continue;
        const auto& range = ranged->getNormalisableRange();
        // A choice (mode, key, scale...) this build does not have is no nearer to the last
        // choice than to any other: it falls back to the default. Numbers are clamped.
        const bool unknownChoice = dynamic_cast<juce::AudioParameterChoice*> (ranged) != nullptr && (v < range.start || v > range.end);
        const float legal = unknownChoice ? ranged->convertFrom0to1 (ranged->getDefaultValue())
                                          : range.snapToLegalValue (juce::jlimit (range.start, range.end, v));
        juce::ValueTree param ("PARAM");
        param.setProperty ("id", ranged->paramID, nullptr);
        if (std::abs (legal - v) > 0.0001f) { ++log.adjusted; param.setProperty ("value", legal, nullptr); }
        else param.setProperty ("value", raw.isDouble() ? raw : juce::var ((double) v), nullptr);
        out.appendChild (param, nullptr);
        seen[(size_t) index] = true;
    }
    for (int i = 0; i < params.size(); ++i)
    {
        if (seen[(size_t) i]) continue;
        auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (params[i]);
        if (ranged == nullptr) continue;
        // Older sessions lack the newer controls by design; a v3 session should hold them all.
        if (schema == Schema::v3) ++log.missing;
        juce::ValueTree param ("PARAM");
        param.setProperty ("id", ranged->paramID, nullptr);
        param.setProperty ("value", ranged->convertFrom0to1 (ranged->getDefaultValue()), nullptr);
        out.appendChild (param, nullptr);
    }
    if (archJson.isEmpty())
    {
        // v0.1/v0.2 (and a damaged v3 architecture): the stored preset's architecture (B1).
        if (schema == Schema::v3) log.note (archBad ? "a damaged architecture was replaced by its preset's" : "a missing architecture was replaced by its preset's");
        auto arch = factoryPresets()[(size_t) juce::jmax (0, preset)];
        if (preset < 0) arch.name = "Custom";
        archJson = juce::JSON::toString (toVar (arch), true);
    }
    juce::ValueTree arch ("ARCH");
    arch.setProperty ("json", archJson, nullptr);
    out.appendChild (arch, nullptr);
    return out;
}

juce::Result VocalEngineProcessor::restoreStateInternal (const void* data, int sizeInBytes, LoadLog& log)
{
    if (data == nullptr || sizeInBytes <= 0 || sizeInBytes > maximumStateBytes) return juce::Result::fail ("Invalid state size.");

    // Version 1 (v0.1): APVTS XML wrapped by copyXmlToBinary (magic, length, UTF-8 text).
    if (sizeInBytes > 8 && juce::ByteOrder::littleEndianInt (data) == 0x21324356)
    {
        const int length = (int) juce::ByteOrder::littleEndianInt (juce::addBytesToPointer (data, 4));
        if (length <= 0) return juce::Result::fail ("Not a Vocal Engine session.");
        const auto text = juce::String::fromUTF8 (static_cast<const char*> (data) + 8, juce::jmin (sizeInBytes - 8, length));
        if (! xmlNestingWithin (text, maximumXmlDepth)) return juce::Result::fail ("The session is nested too deeply to be real.");
        const auto xml = juce::parseXML (text);
        if (xml == nullptr || ! xml->hasTagName (apvts.state.getType())) return juce::Result::fail ("Not a Vocal Engine session.");
        const auto legacy = juce::ValueTree::fromXml (*xml);
        const auto tree = repairSnapshot (legacy, Schema::v1, 0, log);
        const int preset = (int) tree.getProperty ("preset");
        const juce::ScopedLock lock (storageLock);
        restore (tree, preset);
        history.clear();
        scenes.index = comparisons.index = 0;
        activeABSide.store (0);
        scenes.fill ([this] { return snapshot(); });
        comparisons.fill ([this] { return snapshot(); });
        for (int g = 0; g < numParams; ++g) gestureStartPending[(size_t) g].store (false);
        snapControlsPending.store (true, std::memory_order_release);
        return juce::Result::ok();
    }

    // Versions 2 and later: bounded binary ValueTree.
    const auto state = sattari::rack::StateReader::read (data, (size_t) sizeInBytes, stateLimits());
    if (! state.hasType ("VocalEngineState")) return juce::Result::fail ("Not a Vocal Engine session.");
    const auto version = state.getProperty ("version");
    if (! (version.isInt() || version.isInt64()) || (juce::int64) version < 2) return juce::Result::fail ("Unsupported state version.");
    if ((juce::int64) version > stateVersion)
        log.note ("the session was saved by a newer version (format " + juce::String ((juce::int64) version)
                  + "); everything this version understands was loaded");
    const auto schema = (juce::int64) version == 2 ? Schema::v2 : Schema::v3;

    const auto params = state.getChildWithName (apvts.state.getType());
    if (! params.isValid()) return juce::Result::fail ("The session holds no settings.");
    int preset = validPreset (state.getProperty ("preset"), schema);
    if (preset < -1)
    {
        preset = validPreset (params.getProperty ("preset"), schema);
        if (preset < -1) { preset = -1; log.note ("a preset this version does not have is kept as a custom preset"); }
    }
    auto live = repairSnapshot (params, schema, preset, log);
    live.setProperty ("preset", preset, nullptr);

    // Scenes and A/B: what is there is used; missing slots start as the live settings.
    const auto bank = [&] (const char* name, int count, const char* what)
    {
        std::vector<juce::ValueTree> trees;
        const auto section = state.getChildWithName (name);
        if (! section.isValid() || section.getNumChildren() != count)
            log.note (juce::String ("stored ") + what + " were incomplete; the missing ones start as the current settings");
        for (int i = 0; i < count; ++i)
        {
            auto t = section.isValid() && i < section.getNumChildren() ? repairSnapshot (section.getChild (i), schema, preset, log) : juce::ValueTree();
            trees.push_back (t.isValid() ? t : live.createCopy());
        }
        return trees;
    };
    const auto sceneTrees = bank ("SCENES", 3, "scenes");
    const auto abTrees = bank ("COMPARISONS", 2, "A/B versions");
    for (const auto child : state)
        if (! child.hasType (apvts.state.getType()) && ! child.hasType ("SCENES") && ! child.hasType ("COMPARISONS"))
        {
            log.note ("unknown parts of the session were ignored");
            break;
        }
    const auto selection = [&] (const char* key, int count)
    {
        const auto v = state.getProperty (key);
        if ((v.isInt() || v.isInt64()) && (juce::int64) v >= 0 && (juce::int64) v < count) return (int) v;
        log.note (juce::String ("an unknown ") + (count == 3 ? "scene" : "A/B side") + " selection was reset to the first");
        return 0;
    };
    const int scene = selection ("scene", 3), ab = selection ("ab", 2);
    // Optional editor size: anything outside the editor's own limits is ignored (it clamps).
    if (const auto w = state.getProperty ("editorWidth"); (w.isInt() || w.isInt64()) && (juce::int64) w > 0 && (juce::int64) w <= 8192)
        editorWidth.store ((int) w);

    const juce::ScopedLock lock (storageLock);
    restore (live, preset);
    history.clear();
    scenes.index = scene;
    comparisons.index = ab;
    activeABSide.store (comparisons.index);
    for (int i = 0; i < 3; ++i) scenes.slots[(size_t) i] = sceneTrees[(size_t) i];
    for (int i = 0; i < 2; ++i) comparisons.slots[(size_t) i] = abTrees[(size_t) i];
    {
        const juce::ScopedLock prep (prepareLock);
        for (const auto& t : scenes.slots) prepareTypesIn (t);
        for (const auto& t : comparisons.slots) prepareTypesIn (t);
    }
    for (int g = 0; g < numParams; ++g) gestureStartPending[(size_t) g].store (false);
    snapControlsPending.store (true, std::memory_order_release);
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
