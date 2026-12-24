#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// TrackDeckBody — the TrackDeck specialization of ChannelBody. Encapsulates one
// deck's render machinery (DeckPlayer + real-time stem separation + per-stem FX +
// built-in DeckFX + beat-grid/warp plan) that today lives inline in
// MainPluginProcessor::processBlock's per-deck loop (lines ~498-650).
//
// processInto() produces the deck's DRY stereo mix into the caller-provided scratch.
// The Channel frame then adds the FX-chain, recorder, peak metering, and crossfader
// bus sum — those are frame concerns, not body concerns.
//
// Params: the audio thread fills `params` from its APVTS reads immediately before
// calling processInto (same thread, sequential — no race). This keeps TrackDeckBody
// decoupled from the processor's parameter model, so it's unit-testable in isolation
// and forward-compatible with the Step-2 slot pool.
// ─────────────────────────────────────────────────────────────────────────────

#include <JuceHeader.h>
#include <array>
#include <bit>
#include <algorithm>
#include "ChannelBody.h"
#include "DeckPlayer.h"
#include "DeckFX.h"
#include "RealTimeStemSeparator.h"
#include "MasterFx.h"
#include "WarpEngine.h"
#include "BeatSyncEngine.h"
#include "TrackAnalysis.h"
#include "StemGain.h"
#include "StemPrint.h"
#include "KeyMatch.h"

// Per-block parameter snapshot for one TrackDeck. Plain values; filled by the owner
// each block. Stem gains are raw PERCENT (converted to linear inside processInto,
// matching the processor). Mirrors the reads at MainPluginProcessor.cpp:498-650.
struct TrackDeckParams
{
    bool  play = false;
    float volume = 0.0f, fader = 1.0f;
    float low = 0.0f, mid = 0.0f, high = 0.0f, filter = 0.5f;
    float pitch = 0.0f, bpm = 120.0f, beatOffset = 0.0f, downbeat = 0.0f;
    int   tempoInterp = 0, syncMode = 0, keyTarget = 0, keyMatch = 0;
    int   warpRevision = 0;
    bool  keyLock = false, liveKey = false;
    std::array<float, DeckPlayer::numStemLanes> stemGainPercent { { 100.0f, 100.0f, 100.0f, 100.0f, 100.0f } };
    std::array<float, DeckPlayer::numStemLanes> stemPitch { {} };
    std::array<float, DeckPlayer::numStemLanes> stemFilt  { { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f } };
    std::array<float, DeckPlayer::numStemLanes> stemSend  { {} };
    float revMix = 0.0f, echoMix = 0.0f;

    // Globals the deck render reads.
    bool  hostSync = false, beatSync = true, deckSync = true;
    int   masterKey = 0;
    bool  masterKeyMinor = false;

    // Live-key harmonic-match inputs (published from the deck's live analysis).
    int   liveKeyPitchClass = -1;
    bool  liveKeyMinor = false;
    float liveKeyConfidence  = 0.0f;
};

class TrackDeckBody : public ChannelBody
{
public:
    TrackDeckBody() = default;

    ChannelType type() const noexcept override { return ChannelType::trackDeck; }
    DeckPlayer*       trackDeckPlayer() noexcept override { return &deck; }
    TrackDeckParams*  trackDeckParams() noexcept override { return &params; }

    // Real-time separator tuning (atomic inside RealTimeStemSeparator).
    void setDrumsSensitivity (float s) noexcept { rtss.setDrumsSensitivity (s); }
    void setVocalsMidWeight  (float w) noexcept { rtss.setVocalsMidWeight (w); }
    void setStemPluginProcessingRequired (bool required) noexcept
    {
        stemPluginProcessingRequired.store (required, std::memory_order_release);
    }
    std::uint64_t getRealtimeSeparationBlocksForTest() const noexcept
    {
        return realtimeSeparationBlocks;
    }

    DeckPlayer&       deckPlayer()       noexcept { return deck; }
    const DeckPlayer& deckPlayer() const noexcept { return deck; }

    TrackDeckParams params;   // filled by the owner each block, read on the audio thread

    void prepare (double sampleRate, int blockSize, int numChannels) override
    {
        preparedRate     = sampleRate > 0.0 ? sampleRate : 44100.0;
        preparedChannels = juce::jmax (1, numChannels);
        const int block  = juce::jmax (1, blockSize);

        deck.prepare (preparedRate, block, preparedChannels);
        deckFX.prepare (preparedRate, block);
        rtss.prepare (preparedRate, block);
        rtssIdle = true;
        splitMix.reset (preparedRate, kSplitCrossfadeSeconds);
        splitMix.setCurrentAndTargetValue (0.0f);
        for (int stem = 0; stem < 4; ++stem)
        {
            auto& smoother = stemGainGlide[(size_t) stem];
            smoother.reset (preparedRate, DeckPlayer::kStemGainGlideSeconds);
            smoother.setCurrentAndTargetValue (stemdeck::stemgain::percentToLinear (
                params.stemGainPercent[(size_t) (DeckPlayer::drumsStem + stem)]));
            stemRampStart[(size_t) stem] = stemRampEnd[(size_t) stem] = smoother.getCurrentValue();
        }
        for (auto& fx : stemFx) fx.prepare (preparedRate, block, preparedChannels);

        // Half a second of headroom per stem covers any realistic plugin latency and is
        // allocated ONCE here — never on the audio thread.
        stemDelayCapacity = juce::jmax (1, (int) (preparedRate * 0.5));
        for (auto& d : stemDelayLine)
        {
            d.setSize (juce::jmax (1, preparedChannels), stemDelayCapacity, false, true, true);
            d.clear();
        }
        stemDelayWrite.fill (0);
        stemDelayApplied.fill (-1);
        warp.prepare (preparedRate, block, preparedChannels);

        for (auto* b : { &drums, &bass, &music, &vocals })
            b->setSize (preparedChannels, block, false, false, true);
        preFaderScratch.setSize (preparedChannels, block, false, false, true);

        gridDirty = true;
    }

    bool getSyncLandingPhase (double& phase) const noexcept override
    {
        phase = landingPhase;
        return lockedNow && wasPlaying && ! placing;
    }

    // Key-lock (RubberBand) adds latency; the plain-resample path adds none.
    int getLatencySamples() const noexcept override { return deck.getTimeStretchLatencySamples(); }

    void release() override { rtss.reset(); }

    // AUDIO THREAD — RT-safe. Renders the deck's dry mix into `scratch` (already
    // sized to ctx.numSamples and cleared by the Channel frame).
    void processInto (juce::AudioBuffer<float>& scratch, const BlockContext& ctx) noexcept override
    {
        const int n = ctx.numSamples;
        if (n <= 0 || scratch.getNumSamples() < n)
            return;

        const auto deckAudio = deck.getLoadedAudio();
        // Prefer the background-refined analysis once the neural pass has landed
        // (§A3 hot-swap). Atomic load — no lock, no allocation.
        const auto refined = deck.getRefinedAnalysis();
        const auto& analysis = refined != nullptr ? *refined
                             : (deckAudio ? deckAudio->analysis : fallbackAnalysis);

        // ── Beat grid (rebuild only when its inputs change — makeGrid sorts vectors) ──
        const GridKey key { deckAudio.get(), refined.get(), params.bpm, params.beatOffset,
                            params.downbeat, params.tempoInterp, params.syncMode,
                            params.warpRevision, ctx.syncRules };
        if (gridDirty || key != cachedKey)
        {
            // Prefer a grid built on the MESSAGE thread. makeGrid sorts and copies
            // vectors, i.e. it allocates, and building it here would do that mid-render.
            // Publishing is an atomic shared_ptr swap (same idiom as setStemAudio).
            // The last few, not only the newest: further moves can publish between this
            // block's copy of its settings and here (a DAW's ramp does so all the time).
            std::shared_ptr<const PublishedGrid> pub;
            for (auto& slot : publishedGrids)
                if (auto candidate = std::atomic_load (&slot); candidate != nullptr && ! (candidate->key != key))
                { pub = std::move (candidate); break; }
            if (pub != nullptr)
                if (! (pub->key != key))   // GridKey defines only !=
                {
                    // HOLD the published grid rather than copying it: assigning to
                    // cachedGrid copies its vectors, which allocates — the very thing
                    // publishing was meant to avoid. Retired grids remain owned by
                    // the publisher so this assignment cannot free their vectors.
                    heldGrid  = std::move (pub);
                    cachedKey = key;
                    gridDirty = false;
                }

            // If a matching publication has not arrived yet, keep rendering the
            // previous coherent grid. MainPluginProcessor's AsyncUpdater is already
            // building the replacement off the audio thread. The previous fallback
            // copied/sorted vectors here and could glitch exactly when a performer
            // dragged BPM or downbeat—the worst possible moment for a live tool.
            // Should no publisher know (a path that forgot to ask), the 30 Hz timer sees this.
            if (gridDirty || key != cachedKey) gridWanted.store (true, std::memory_order_release);
        }

        // The project grid is independent of WHICH clock drives it: "Follow Host
        // Tempo" only picks host vs. Songboard's own master BPM (TransportSync
        // already feeds the internal BPM when it is off or there is no host).
        // Turning it off must never silently un-warp every track.
        const bool projectClockValid = ctx.transport.bpm > 1.0;

        // ── Harmonic-match key (live estimate first, else the loaded analysis) ──
        stemdeck::keymatch::Key trackKey;
        if (params.liveKey && params.liveKeyPitchClass >= 0 && params.liveKeyPitchClass < 12 && params.liveKeyConfidence > 0.0f)
            trackKey = { params.liveKeyPitchClass, params.liveKeyMinor };
        else if (deckAudio && analysis.hasKey())
            trackKey = { analysis.keyPitchClass, analysis.keyIsMinor };
        const float matchShift = (float) stemdeck::keymatch::effectiveShift (
            trackKey, { params.keyMatch, params.masterKey, params.masterKeyMinor, params.keyTarget });
        // A key match is a transpose at the SAME tempo, which only a
        // pitch-preserving path can do; the resample fallback would also change
        // the speed. So an active match engages key lock for as long as it shifts.
        const bool preservePitch = params.keyLock || (params.keyMatch != 0 && matchShift != 0.0f);

        const auto& gridInUse = heldGrid != nullptr ? heldGrid->grid : cachedGrid;
        const bool syncOn = projectClockValid && params.beatSync && params.deckSync;
        const double placedSeek = placeOnGrid (ctx, gridInUse, deckAudio.get(), syncOn);
        auto warpPlan = warp.makePlan (ctx.transport, gridInUse,
                                             deckAudio ? deckAudio->sourceSampleRate : preparedRate,
                                             deckAudio ? (double) deckAudio->numSourceSamples() : 0.0,
                                             params.pitch + matchShift,
                                             preservePitch,
                                             syncOn,
                                             /*wantStatus*/ false,
                                             deck.getSyncOffsetBeats());
        warpPlan.beatSync.seekPlaced = lockedNow;
        warpPlan.beatSync.placedSeekSamples = placedSeek;

        // ── Per-stem gains (percent → linear) and pitch ──
        std::array<float, DeckPlayer::numStemLanes> stemGains {}, stemPitchArr {};
        for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
        {
            stemGains[(size_t) lane]    = stemdeck::stemgain::percentToLinear (params.stemGainPercent[(size_t) lane]);
            stemPitchArr[(size_t) lane] = (lane >= DeckPlayer::drumsStem && lane <= DeckPlayer::vocalsStem)
                                        ? params.stemPitch[(size_t) lane] : 0.0f;
        }

        // ── Block-level stem gain glide for the paths that remix AFTER the deck
        // (live separator, prepared-stem FX). Same time constant as DeckPlayer's
        // per-sample glide; applied with addFromWithRamp so it is click-free.
        for (int stem = 0; stem < 4; ++stem)
        {
            auto& smoother = stemGainGlide[(size_t) stem];
            const float target = stemGains[(size_t) (DeckPlayer::drumsStem + stem)];
            if (params.play) smoother.setTargetValue (target);
            else             smoother.setCurrentAndTargetValue (target);
            stemRampStart[(size_t) stem] = smoother.getCurrentValue();
            smoother.skip (n);
            stemRampEnd[(size_t) stem] = smoother.getCurrentValue();
        }

        // ── Deck playback (writes the summed stem mix into the cleared scratch) ──
        bool hasPreparedStems = false, correctionPreview = false, wantsStemFx = false;
        for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
        {
            if (const auto audio = deck.getStemAudio (lane))
            {
                hasPreparedStems = true;
                correctionPreview = correctionPreview || (audio->progressive && ! audio->progressive->directStemPlayback);
            }
            wantsStemFx = wantsStemFx || std::abs (params.stemFilt[(size_t) lane] - 0.5f) > 0.005f
                || params.stemSend[(size_t) lane] > 0.0005f;
        }
        wantsStemFx = wantsStemFx || stemPluginProcessingRequired.load (std::memory_order_acquire);
        const bool processPreparedStems = hasPreparedStems && ! correctionPreview
            && ! deck.isOriginalMixPlayback() && wantsStemFx;
        DeckPlayer::StemCaptureBuffers isolated { &drums, &bass, &music, &vocals };
        if (processPreparedStems)
            for (auto* stem : isolated)
            {
                if (stem->getNumSamples() < n) return; // host exceeded prepare contract
                stem->clear (0, n);
            }
        preFaderScratch.clear (0, n);
        const double positionBefore = deck.getPlayheadReferenceSamples();
        deck.setCoherentStemPitch (ctx.coherentStemPitch);
        deck.process (scratch, 0, n, params.play, params.volume, params.fader,
                      params.low, params.mid, params.high, params.filter, 1.0f,
                      warpPlan.timePitch, stemGains, stemPitchArr, warpPlan.beatSync,
                      &preFaderScratch, processPreparedStems ? &isolated : nullptr);

        finishPlacement (ctx.landOnGrid);

        // The clean source recorder must run even while stopped/faded out so every
        // take lane remains sample-aligned with the master and printed safety render.
        if (onPreFaderCapture)
            onPreFaderCapture (preFaderScratch, n);

        // What this deck was told to do this block, for printing clean stems after
        // the take (StemPrint.h). Plain numbers only; the receiver decides to keep it.
        if (onDrive)
        {
            stemdeck::stemprint::DriveRecord r;
            r.play = params.play;
            r.tempo = warpPlan.timePitch.tempoRatio;
            r.pitch = warpPlan.timePitch.pitchRatio;
            r.rate  = warpPlan.timePitch.sourceRateMultiplier;
            r.keepPitch = warpPlan.timePitch.pitchPreservingActive;
            r.synced = warpPlan.beatSync.syncEnabled && warpPlan.beatSync.hasLockedSourcePosition;
            r.locked = r.synced ? warpPlan.beatSync.lockedSourcePositionSamples : 0.0;
            r.syncOffset = r.synced ? deck.getSyncOffsetSamples() : 0.0;
            r.position = positionBefore;
            r.seek = deck.getConsumedSeekSamples();
            r.loopOn = deck.isLoopActive();
            r.loopIn = deck.getLoopInSamples(); r.loopOut = deck.getLoopOutSamples();
            r.slip = deck.isSlipEnabled();
            r.original = deck.isOriginalMixPlayback();
            r.directStems = hasPreparedStems && ! correctionPreview;
            r.stemPlugins = stemPluginProcessingRequired.load (std::memory_order_acquire);
            r.stemPitch = stemPitchArr; r.stemGain = stemGains;
            if (! r.original)   // the original mix plays without any of them
                for (size_t lane = 0; lane < r.stemSend.size(); ++lane) { r.stemFilter[lane] = params.stemFilt[lane]; r.stemSend[lane] = params.stemSend[lane]; }
            r.trim = juce::Decibels::decibelsToGain (juce::jlimit (-60.0f, 9.542425f, params.volume));
            r.level = juce::jlimit (0.0f, 1.0f, params.fader);
            onDrive (r, n, deckAudio.get());
        }

        // ── Real-time stem separation (only when no offline stem files are loaded) ──
        if (processPreparedStems)
        {
            renderPreparedStemEffects (scratch, isolated, n);
            deck.finishStemMix (scratch, n, params.volume, params.fader,
                                params.low, params.mid, params.high, params.filter, 1.0f);
        }
        else
        {
            // The processor's channel compensation still accounts for installed
            // stem-chain latency while Original bypasses their processing.
            if (deck.isOriginalMixPlayback())
                delayStemBuffer (scratch, 4, getMaxStemChainLatency(), scratch.getNumChannels(), n);
            renderRealtimeSeparation (scratch, n);
        }

        // ── Built-in FX (reverb + echo) ──
        deckFX.process (scratch, params.revMix, params.echoMix);
    }

private:
    // ── Landing on the project grid ──────────────────────────────────────────
    // Audio thread, before the sync plan is made. A track that starts while synced
    // starts with its beats on the project's beats, at the place nearest its cue
    // (never more than half a beat away), however long ago it was cued. A jump
    // while it plays goes exactly where it was sent: that is the performer's move.
    // Returns the seek process() has to take this block, or -1.
    double placeOnGrid (const BlockContext& ctx, const BeatSyncEngine::TrackBeatGrid& grid,
                        const DeckPlayer::LoadedAudio* audio, bool syncOn) noexcept
    {
        const bool wasLocked = lockedNow, clockWasRunning = clockRunning;
        clockRunning = ctx.transport.hostPlaying;
        const double length = audio != nullptr ? (double) audio->numSourceSamples() : 0.0;
        const double rate = audio != nullptr ? audio->sourceSampleRate : 0.0;
        lockedNow = ctx.landOnGrid && syncOn && params.play && ctx.transport.hostPlaying && std::isfinite (ctx.transport.ppqPosition)
                 && grid.syncMode != BeatSyncEngine::SyncMode::freeDrift && rate > 1.0 && length > 1.0;
        if (! lockedNow)
        {
            placing = false;
            if (! ctx.landOnGrid && deck.getSyncOffsetBeats() != 0.0) deck.setSyncOffsetBeats (0.0);
            return -1.0;
        }

        double placed = -1.0;
        for (int attempt = 0; attempt < 4; ++attempt)
        {
            const double waiting = deck.getPendingSeekSamples();
            const bool newCue = waiting >= 0.0 && ! (placing && waiting == lastPlaced);
            // Play pressed, or the project clock started under a playing track.
            const bool starting = ! wasPlaying || placing || (! wasLocked && ! newCue);
            if (! starting && ! newCue) break;

            // Play pressed on this track alone, with the project already running and no new
            // cue (a pause, or a track never cued), or Sync switched on while it plays: it
            // goes on from the place it shows. It used to skip to the project's place.
            if ((! wasPlaying || ! wasLocked) && clockWasRunning && ! newCue && ! placing)
            { cueSample = deck.getPlayheadReferenceSamples(); hasCue = true; }

            double offset = deck.getSyncOffsetBeats();
            if (newCue) { cueSample = waiting; hasCue = true; }
            if (hasCue)
                offset = BeatSyncEngine::beatOffsetForSample (ctx.transport, grid, rate, length, cueSample);
            const auto placeAt = [&] (double beats)
            { return BeatSyncEngine::makePlaybackPlan (ctx.transport, grid, rate, length, true, false, beats).lockedSourcePositionSamples; };
            const double near = hasCue ? cueSample : placeAt (offset);
            if (starting)
                offset = BeatSyncEngine::snapBeatOffset (ctx.transport, grid, rate, length, offset, ctx.syncLandingPhase,
                                                         hasCue || ctx.transport.ppqPosition >= 0.0, near);
            else if (const double jump = deck.takeJumpBeats(); jump != 0.0)
            {
                // A beat jump keeps the place in the beat. It is only a small trim: the jump
                // was measured at the song's tempo, not at the tempo where it lands.
                const double kept = BeatSyncEngine::snapBeatOffset (ctx.transport, grid, rate, length, offset,
                                                                    landingPhase + jump, true, near);
                if (std::abs (kept - offset) < 0.1) offset = kept;
            }
            const double target = placeAt (offset);
            if (! deck.retargetSeek (waiting, target)) continue;   // a newer cue arrived: place that
            deck.setSyncOffsetBeats (offset);
            placed = lastPlaced = target;
            placing = starting;
            if (! starting) hasCue = false;
            landingPhase = BeatSyncEngine::landingPhase (grid, rate, length, offset, target);
            break;
        }
        return placed;
    }

    // After process(). A track still waiting for its audio (stems being prepared, the
    // disk) keeps its cue and is placed again next block, so it starts on the grid too.
    void finishPlacement (bool landOnGrid) noexcept
    {
        wasPlaying = params.play;
        if (! lockedNow)
        {
            hasCue = placing = false;
            // Not under the old rule: there process() has just worked out the cue's own
            // sample offset, and clearing it sent an old take to the project's place.
            if (landOnGrid && deck.getConsumedSeekSamples() >= 0.0) deck.setSyncOffsetBeats (0.0);
            return;
        }
        const bool held = deck.isStemBuffering();
        if (held && ! hasCue) { cueSample = deck.getPlayheadReferenceSamples(); hasCue = true; }
        placing = held || (placing && deck.getConsumedSeekSamples() < 0.0);
        if (! placing) hasCue = false;
    }

    bool   wasPlaying = false, lockedNow = false, placing = false, hasCue = false, clockRunning = false;   // audio thread only
    double cueSample = 0.0, lastPlaced = -1.0, landingPhase = 0.0;

    struct GridKey
    {
        const void* audio = nullptr; const void* refined = nullptr;
        float bpm = 0, beatOff = 0, downbeat = 0; int interp = 0, syncMode = 0, warpRevision = 0;
        BeatSyncEngine::Rules rules = BeatSyncEngine::Rules::current;
        bool operator!= (const GridKey& o) const noexcept
        {
            const auto bits = [] (float value)
            {
                return std::bit_cast<juce::uint32> (value);
            };
            return audio != o.audio || refined != o.refined
                || bits (bpm) != bits (o.bpm)
                || bits (beatOff) != bits (o.beatOff)
                || bits (downbeat) != bits (o.downbeat)
                || interp != o.interp || syncMode != o.syncMode
                || warpRevision != o.warpRevision || rules != o.rules;
        }
    };


    void renderRealtimeSeparation (juce::AudioBuffer<float>& deckBuffer, int n) noexcept
    {
        bool hasOfflineStems = false;
        for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
            hasOfflineStems = hasOfflineStems || deck.getStemAudio (lane) != nullptr;

        if (deck.isOriginalMixPlayback() || hasOfflineStems || deckBuffer.getNumChannels() < 2)
        {
            rtssIdle = true;
            splitMix.setCurrentAndTargetValue (0.0f);
            return;
        }

        // A stem counts as moved while it is off unity at EITHER end of this
        // block's glide, so the separator stays engaged until a knob returned to
        // 100 has actually arrived there — bypassing mid-ramp would be a step.
        const auto offUnity = [] (float g) { return g < 0.999f || g > 1.001f; };
        bool anyStemMoved = false;
        for (int stem = 0; stem < 4; ++stem)
            anyStemMoved = anyStemMoved || offUnity (stemRampStart[(size_t) stem]) || offUnity (stemRampEnd[(size_t) stem]);
        bool anyBuiltInStemFx = false;
        for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
            anyBuiltInStemFx = anyBuiltInStemFx
                || std::abs (params.stemFilt[(size_t) lane] - 0.5f) > 0.005f
                || params.stemSend[(size_t) lane] > 0.0005f;
        const bool hasStemPlugins = stemPluginProcessingRequired.load (std::memory_order_acquire);

        // Separating and immediately re-summing a unity, effect-free full mix
        // cannot help, and the split sums to an allpass of the input rather than
        // the input (RealTimeStemSeparator.h). Avoid the separator entirely in the
        // overwhelmingly common case — it is also one of the most expensive jobs
        // in the live render path — and crossfade dry <-> split around it so
        // engaging or bypassing it is never a hard switch.
        const bool wantSplit = anyStemMoved || anyBuiltInStemFx || hasStemPlugins;
        splitMix.setTargetValue (wantSplit ? 1.0f : 0.0f);
        const float mix0 = splitMix.getCurrentValue();
        splitMix.skip (n);
        const float mix1 = splitMix.getCurrentValue();
        if (! wantSplit && mix0 <= 0.0f && mix1 <= 0.0f)
        {
            rtssIdle = true;
            return;
        }

        const int ch = deckBuffer.getNumChannels();
        for (auto* b : { &drums, &bass, &music, &vocals })
            if (b->getNumSamples() < n)
                return; // host exceeded prepare() contract; never allocate in render

        // Re-engaging after a bypass: the crossover and envelope state describe
        // audio from whenever the separator last ran. Start clean instead; the
        // crossfade starts fully dry, so the cold filters are inaudible.
        if (rtssIdle)
        {
            rtss.reset();
            rtssIdle = false;
        }

        rtss.process (deckBuffer.getReadPointer (0), deckBuffer.getReadPointer (1), n,
                      drums .getWritePointer (0), drums .getWritePointer (ch > 1 ? 1 : 0),
                      bass  .getWritePointer (0), bass  .getWritePointer (ch > 1 ? 1 : 0),
                      music .getWritePointer (0), music .getWritePointer (ch > 1 ? 1 : 0),
                      vocals.getWritePointer (0), vocals.getWritePointer (ch > 1 ? 1 : 0));
        ++realtimeSeparationBlocks;

        juce::AudioBuffer<float>* stemBufs[4] = { &drums, &bass, &music, &vocals };
        for (int s = 0; s < 4; ++s)
        {
            const int lane = DeckPlayer::drumsStem + s;
            const float filt = params.stemFilt[(size_t) lane];
            const float send = params.stemSend[(size_t) lane];
            if (std::abs (filt - 0.5f) > 0.005f || send > 0.0005f)
            {
                juce::AudioBuffer<float> view (stemBufs[s]->getArrayOfWritePointers(), ch, n);
                stemFx[(size_t) s].process (view, filt, send);
            }
        }

        // Per-stem plugin chains, then align them all to the slowest one.
        if (hasStemPlugins && onStemFx)
            for (int s = 0; s < 4; ++s)
            {
                juce::AudioBuffer<float> view (stemBufs[s]->getArrayOfWritePointers(), ch, n);
                onStemFx (s, view);
            }
        applyStemCompensation (stemBufs, ch, n);

        // dry * (1 - mix) + sum(stem * gain) * mix. Each stem uses its OWN gain
        // only — deck.process already applied the full-mix gain to the signal
        // these stems were split from (avoid gFull^2). Both factors ramp
        // linearly across the block; their product is close enough to linear
        // over one block for a click-free fade.
        deckBuffer.applyGainRamp (0, n, 1.0f - mix0, 1.0f - mix1);
        for (int c = 0; c < ch; ++c)
            for (int s = 0; s < 4; ++s)
                deckBuffer.addFromWithRamp (c, 0, stemBufs[s]->getReadPointer (c), n,
                                            stemRampStart[(size_t) s] * mix0,
                                            stemRampEnd[(size_t) s]   * mix1);
    }

    void renderPreparedStemEffects (juce::AudioBuffer<float>& fullMix,
                                     const DeckPlayer::StemCaptureBuffers& stems,
                                     int n) noexcept
    {
        const int ch = juce::jmin (fullMix.getNumChannels(), preparedChannels);
        const bool hosted = stemPluginProcessingRequired.load (std::memory_order_acquire);
        for (int stem = 0; stem < 4; ++stem)
        {
            const int lane = stem + DeckPlayer::drumsStem;
            juce::AudioBuffer<float> view (stems[(size_t) stem]->getArrayOfWritePointers(), ch, n);
            stemFx[(size_t) stem].process (view, params.stemFilt[(size_t) lane], params.stemSend[(size_t) lane]);
            if (hosted && onStemFx) onStemFx (stem, view);
        }
        juce::AudioBuffer<float>* pointers[] { stems[0], stems[1], stems[2], stems[3] };
        applyStemCompensation (pointers, ch, n);
        // A performer may deliberately blend the original with the stems. Keep
        // that original lane aligned with the slowest hosted stem chain too.
        delayStemBuffer (fullMix, 4, getMaxStemChainLatency(), ch, n);
        for (int stem = 0; stem < 4; ++stem)
            for (int channel = 0; channel < ch; ++channel)
                fullMix.addFromWithRamp (channel, 0, stems[(size_t) stem]->getReadPointer (channel), n,
                                         stemRampStart[(size_t) stem], stemRampEnd[(size_t) stem]);
    }

    DeckPlayer               deck;
    DeckFX                   deckFX;
    RealTimeStemSeparator    rtss;
    bool                     rtssIdle = true;   // audio thread: separator was bypassed last block
    // Dry <-> live-split crossfade. Short: it only has to hide the allpass
    // phase difference below the 180 Hz crossover, not shape a musical move.
    static constexpr double  kSplitCrossfadeSeconds = 0.020;
    juce::LinearSmoothedValue<float> splitMix;
    std::array<juce::LinearSmoothedValue<float>, 4> stemGainGlide;   // drums, bass, music, vocals
    std::array<float, 4>     stemRampStart { { 1.0f, 1.0f, 1.0f, 1.0f } };
    std::array<float, 4>     stemRampEnd   { { 1.0f, 1.0f, 1.0f, 1.0f } };
    // Set once by the host; called on the AUDIO thread for each stem. std::function
    // dispatch does not allocate, and this mirrors how Channel::onPostBody already
    // reaches the host's plugin graph.
public:
    std::function<void (int stemIndex, juce::AudioBuffer<float>&)> onStemFx;
    std::function<void (juce::AudioBuffer<float>&, int numSamples)> onPreFaderCapture;
    std::function<void (stemdeck::stemprint::DriveRecord, int numSamples, const DeckPlayer::LoadedAudio*)> onDrive;

    // Message thread: publish each stem chain's reported latency.
    void setStemChainLatency (int stemIndex, int samples) noexcept
    {
        if (juce::isPositiveAndBelow (stemIndex, 4))
            stemChainLatency[(size_t) stemIndex].store (juce::jmax (0, samples), std::memory_order_relaxed);
    }
    int getMaxStemChainLatency() const noexcept
    {
        int m = 0;
        for (const auto& a : stemChainLatency) m = juce::jmax (m, a.load (std::memory_order_relaxed));
        return m;
    }

    // Test seam: the phase-alignment contract is the whole reason stem FX is safe, so
    // it has to be assertable without standing up a full deck + separator + transport.
    void testApplyStemCompensation (juce::AudioBuffer<float>* stems[4], int ch, int n) noexcept
    { applyStemCompensation (stems, ch, n); }

private:
    // Delay every stem by (maxLatency - itsOwnLatency) so they re-sum phase-aligned.
    void applyStemCompensation (juce::AudioBuffer<float>* stems[4], int ch, int n) noexcept
    {
        int want[4], maxLat = 0;
        for (int s = 0; s < 4; ++s)
        {
            want[s] = stemChainLatency[(size_t) s].load (std::memory_order_relaxed);
            maxLat = juce::jmax (maxLat, want[s]);
        }
        if (maxLat <= 0) return;   // nothing hosted on any stem: no work, no delay

        for (int s = 0; s < 4; ++s)
            delayStemBuffer (*stems[s], s, maxLat - want[s], ch, n);
    }

    void delayStemBuffer (juce::AudioBuffer<float>& buffer, int s, int requestedDelay, int ch, int n) noexcept
    {
        {
            const int delay = juce::jlimit (0, stemDelayCapacity - 1, requestedDelay);
            auto& line = stemDelayLine[(size_t) s];

            // A changed delay would otherwise read stale samples and click; clearing is
            // a one-block mute rather than a glitch, and only happens when a plugin is
            // added or removed, never during steady playback.
            if (stemDelayApplied[(size_t) s] != delay)
            { line.clear(); stemDelayWrite[(size_t) s] = 0; stemDelayApplied[(size_t) s] = delay; }

            if (delay == 0) return;

            auto* buf = &buffer;
            int w = stemDelayWrite[(size_t) s];
            for (int c = 0; c < ch && c < line.getNumChannels(); ++c)
            {
                auto* io = buf->getWritePointer (c);
                auto* dl = line.getWritePointer (c);
                int wi = w;
                for (int i = 0; i < n; ++i)
                {
                    const int ri = (wi - delay + stemDelayCapacity) % stemDelayCapacity;
                    const float out = dl[ri];
                    dl[wi] = io[i];
                    io[i]  = out;
                    wi = (wi + 1) % stemDelayCapacity;
                }
                if (c == ch - 1 || c == line.getNumChannels() - 1) w = wi;
            }
            stemDelayWrite[(size_t) s] = w;
        }
    }

    std::array<MasterFx, 4>  stemFx;      // per-stem filter + send (drums/bass/music/vocals)

    // ── Per-stem plugin FX + its delay compensation ──────────────────────────
    // The four stems are split from ONE source and summed straight back together, so
    // unequal chain latency does not merely delay the deck — it comb-filters it. Every
    // stem is therefore delayed to the deck's slowest stem before the sum.
    std::array<juce::AudioBuffer<float>, 5> stemDelayLine;   // four stems + optional original blend
    std::array<int, 5> stemDelayWrite { 0, 0, 0, 0, 0 };
    std::array<std::atomic<int>, 4> stemChainLatency {};     // message thread -> audio
    std::atomic<bool> stemPluginProcessingRequired { false }; // message thread -> audio
    std::array<int, 5> stemDelayApplied { -1, -1, -1, -1, -1 };  // last-applied, to detect change
    int stemDelayCapacity = 0;
    WarpEngine               warp;
    juce::AudioBuffer<float> drums, bass, music, vocals;   // RTSS scratch
    juce::AudioBuffer<float> preFaderScratch;               // clean take source tap

    const TrackAnalysis fallbackAnalysis {};   // referenced when nothing is loaded
    BeatSyncEngine::TrackBeatGrid cachedGrid;
    GridKey cachedKey;

public:
    // Message thread: build the grid for these inputs and publish it, so the audio
    // thread finds it ready instead of building it mid-render.
    // Whether a block since the last call rendered without the grid its settings need.
    bool takeGridWanted() noexcept { return gridWanted.exchange (false, std::memory_order_acq_rel); }

    struct PublishedGrid { GridKey key; BeatSyncEngine::TrackBeatGrid grid; };

    void publishGridForAnalysis (const TrackAnalysis& analysis,
                                 const void* audioPtr, const void* refinedPtr,
                                 float bpm, float beatOffset, float downbeat,
                                 int tempoInterp, int syncMode,
                                 std::vector<BeatSyncEngine::WarpMarker> userMarkers = {},
                                 int warpRevision = 0,
                                 BeatSyncEngine::Rules rules = BeatSyncEngine::Rules::current)
    {
        auto pg = std::make_shared<PublishedGrid>();
        pg->key  = GridKey { audioPtr, refinedPtr, bpm, beatOffset, downbeat,
                             tempoInterp, syncMode, warpRevision, rules };
        pg->grid = BeatSyncEngine::makeGrid (analysis, bpm, beatOffset, downbeat,
                                             BeatSyncEngine::tempoInterpretationFromChoice (tempoInterp),
                                             BeatSyncEngine::syncModeFromChoice (syncMode), rules);
        BeatSyncEngine::applyUserWarpMarkers (pg->grid, userMarkers);
        // Grid edits and background neural refinement can publish concurrently.
        // Only publishers lock; the callback never touches this retirement list.
        const juce::ScopedLock lock (gridPublicationLock);
        retiredGrids.emplace_back();
        // The oldest gives way, so every recent one can still be found.
        retiredGrids.back() = std::atomic_exchange (&publishedGrids[nextGrid],
                                                    std::shared_ptr<const PublishedGrid> (std::move (pg)));
        nextGrid = (nextGrid + 1) % publishedGrids.size();
        retiredGrids.erase (std::remove_if (retiredGrids.begin(), retiredGrids.end(),
            [] (const auto& grid) { return ! grid || grid.use_count() == 1; }), retiredGrids.end());
    }

private:
    juce::CriticalSection gridPublicationLock;
    std::array<std::shared_ptr<const PublishedGrid>, 8> publishedGrids;   // publishers write, oldest first out
    size_t nextGrid = 0;                                  // under gridPublicationLock
    std::shared_ptr<const PublishedGrid> heldGrid;        // audio thread holds (no copy)
    std::vector<std::shared_ptr<const PublishedGrid>> retiredGrids; // reclaimed by publisher
    bool    gridDirty = true;
    std::atomic<bool> gridWanted { false };
    double  preparedRate = 44100.0;
    int     preparedChannels = 2;
    std::uint64_t realtimeSeparationBlocks = 0; // audio-thread-owned test/telemetry seam

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TrackDeckBody)
};
