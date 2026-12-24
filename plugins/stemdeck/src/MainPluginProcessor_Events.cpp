// Event application and the APVTS <-> event mapping: the capture/replay surface.
#include "MainPluginProcessorInternal.h"
#include "PerformanceLogTypes.h"
#include "ChannelNaming.h"

using namespace stemdeck::processor_detail;

// ── A1 phase 3: converted controls ───────────────────────────────────────────
// These no longer mutate state directly. They emit an event; applyEvent() performs
// the change. Replay calls applyEvent() with the same event and therefore takes the
// identical path — that equivalence is the whole basis of the gate.
void MainPluginProcessor::toggleChannelMute (int index)
{
    if (! juce::isPositiveAndBelow (index, (int) channels.size())) return;
    auto& ch = channels[(size_t) index];
    if (ch == nullptr) return;

    stemdeck::events::Scope sc;
    sc.kind    = stemdeck::events::ScopeKind::channel;
    sc.channel = ch->id;
    eventDispatcher->dispatchParam (sc, stemdeck::events::ParamId::channelMute,
                                    ch->isMuted() ? 0.0 : 1.0);
}

void MainPluginProcessor::toggleChannelSolo (int index)
{
    if (! juce::isPositiveAndBelow (index, (int) channels.size())) return;
    auto& ch = channels[(size_t) index];
    if (ch == nullptr) return;

    stemdeck::events::Scope sc;
    sc.kind    = stemdeck::events::ScopeKind::channel;
    sc.channel = ch->id;
    eventDispatcher->dispatchParam (sc, stemdeck::events::ParamId::channelSolo,
                                    ch->isSoloed() ? 0.0 : 1.0);
}

// The ONE place converted state changes. Live dispatch and replay both land here.
void MainPluginProcessor::applyEvent (const stemdeck::events::Event& e)
{
    using namespace stemdeck::events;
    if (e.type == EventType::channelAdd)
    {
        if (channelIndexForId ((ChannelID) e.channelAdd.id) >= 0
            || (int) channels.size() >= kMaxChannels)
            return;
        ChannelType type = ChannelType::trackDeck;
        switch (e.channelAdd.kind)
        {
            case ChannelKind::input:          type = ChannelType::input; break;
            case ChannelKind::midiInstrument:type = ChannelType::midiInstrument; break;
            case ChannelKind::sampler:        type = ChannelType::sampler; break;
            case ChannelKind::pluginHost:     type = ChannelType::pluginHost; break;
            case ChannelKind::trackDeck:
            case ChannelKind::count:
            default:                          break;
        }
        const int slot = juce::jlimit (
            0, kMaxChannels - 1, (int) e.channelAdd.slotIndex);
        for (const auto& existing : channels)
            if (existing != nullptr && existing->slotIndex == slot)
                return;   // malformed replay: two channels cannot own one bank
        auto channel = makeChannel (
            slot, type, (ChannelID) e.channelAdd.id);
        if (!channel) return;
        channel->prepare (
            currentSampleRate > 0.0 ? currentSampleRate : 44100.0,
            juce::jmax (1, preparedBlockSize),
            juce::jmax (1, getChannelCountOfBus(false,0)));
        channels.push_back (std::move (channel));
        publishChannels();
        refreshLatencyCompensation();
        return;
    }
    if (e.type == EventType::trackLoad)
    {
        // Pins the analysis version the take ran on (MainPluginProcessor_Loading.cpp).
        applyTrackLoadEvent (e);
        return;
    }
    if (e.type == EventType::channelRemove)
    {
        const int index = channelIndexForId (
            (ChannelID) e.channelRemove.id);
        if (! juce::isPositiveAndBelow (
                index, (int) channels.size())
            || channels.size() <= 1)
            return;
        const int retiredSlot = channels[(size_t) index]->slotIndex;
        if (juce::isPositiveAndBelow (retiredSlot, kMaxChannels))
            for (auto& generation : deckLoadGeneration[(size_t) retiredSlot])
                generation.fetch_add (1, std::memory_order_relaxed);
        channels.erase (channels.begin() + index);
        publishChannels();
        refreshLatencyCompensation();
        return;
    }
    if (e.type == EventType::channelReorder)
    {
        const int from = channelIndexForId (
            (ChannelID) e.channelReorder.id);
        const int to = juce::jlimit (
            0, (int) channels.size() - 1,
            (int) e.channelReorder.toPos);
        if (! juce::isPositiveAndBelow (
                from, (int) channels.size()) || from == to)
            return;
        auto channel = channels[(size_t) from];
        channels.erase (channels.begin() + from);
        channels.insert (channels.begin() + to, std::move (channel));
        publishChannels();
        return;
    }
    if (e.type == EventType::transport)
    {
        const int transportSlot = channelSlotForId ((ChannelID) e.scope.channel);
        if (! juce::isPositiveAndBelow (transportSlot, numDecks))
            return;

        if (e.transport.action == TransportAction::play || e.transport.action == TransportAction::stop)
        {
            if (auto* p = apvts.getParameter (deckIds[(size_t) transportSlot].play))
                writeParamFromEvent (*p, e.transport.action == TransportAction::play ? 1.0f : 0.0f);
            return;
        }
        const auto loaded = deckAt (transportSlot).getLoadedAudio();
        applyDeckTransport (transportSlot, e,
                            juce::jmax (1.0, (double) getFloatParam (deckIds[(size_t) transportSlot].bpm)),
                            loaded != nullptr ? loaded->sourceSampleRate : 0.0);
        return;
    }
    if (e.type == EventType::marker)
    {
        const int markerSlot = channelSlotForId ((ChannelID) e.scope.channel);
        if (! juce::isPositiveAndBelow (markerSlot, numDecks))
            return;
        const int marker = (int) e.marker.index;
        if (juce::isPositiveAndBelow (marker, numHotCues))
        {
            const double bpm = juce::jmax (1.0, (double) getFloatParam (
                deckIds[(size_t) markerSlot].bpm));
            apvts.state.setProperty (hotCueProperty (markerSlot, marker),
                e.marker.atBeat < 0.0 ? -1.0 : e.marker.atBeat * 60.0 / bpm,
                nullptr);
        }
        return;
    }
    if (e.type != EventType::param) return;

    const bool positionalInsertScope = e.scope.kind == ScopeKind::insert;
    std::shared_ptr<Channel> targetChannel;
    if (e.scope.kind != ScopeKind::master && ! positionalInsertScope)
    {
        const auto snapshot = channelGraph.current();
        for (const auto& channel : snapshot->channels)
            if (channel != nullptr
                && channel->id == (ChannelID) e.scope.channel)
            {
                targetChannel = channel;
                break;
            }
    }
    const int slot = positionalInsertScope
                         ? (int) e.scope.channel
                         : targetChannel != nullptr
                               ? targetChannel->slotIndex : -1;
    // A move on a stem's hosted chain during a take: the stem print replays it.
    if (positionalInsertScope && driveLog.isLogging())
        noteStemInsertMove (slot, e);
    // Body and channel state outside the parameters: shared with the in-block path.
    if (applyChannelState (targetChannel.get(), slot, e))
        return;
    switch (e.param.id)
    {
        case ParamId::musicalSceneQueue:
            if(e.param.stableId!=0)
            {
                const auto* prepared=musicalScenes.prepared((int)e.param.index);
                if(!prepared||(std::uint64_t)prepared->id.hashCode64()!=e.param.stableId)break;
            }
            musicalScenes.setRunning(true);
            musicalScenes.queue((int)e.param.index,(int)e.param.value); break;
        case ParamId::sessionClipLaunch:
        {
            // Re-derive the launch from the grid exactly as the live pass did. A
            // stableId mismatch means the cell was edited since capture: refuse
            // rather than launch a different section of music.
            if (! juce::isPositiveAndBelow (slot, kMaxChannels)) break;
            const auto clip = getSessionClip (slot, (int) e.param.index);
            if (! clip.isValid() || (e.param.stableId != 0 && clip.contentHash() != e.param.stableId)) break;
            stemdeck::SessionClipLauncher::Launch launch;
            if (makeSessionLaunch (slot, (int) e.param.index, (int) e.param.value, launch))
                sessionClips.queueLaunch (launch);
            break;
        }
        case ParamId::sessionClipStop:
            if (e.scope.kind == ScopeKind::master)
            {
                for (int s = 0; s < kMaxChannels; ++s)
                    if (sessionClips.uiOwned (s) || sessionClips.uiQueuedScene (s) >= 0)
                        sessionClips.queueStop (s, (int) e.param.value);
            }
            else if (juce::isPositiveAndBelow (slot, kMaxChannels))
                sessionClips.queueStop (slot, (int) e.param.value);
            break;
        case ParamId::stemTier:
            applyStemTierEvent (e);
            break;
        case ParamId::sessionClipRelease:
            if (juce::isPositiveAndBelow (slot, kMaxChannels))
                sessionClips.releaseChannel (slot);
            break;
        case ParamId::musicalSceneCancel:
            if(e.param.index>=numMusicalScenes) musicalScenes.stop();
            else musicalScenes.cancel((int)e.param.index); break;
        case ParamId::stemMute:
        case ParamId::stemSolo:
        {
            const int stem = (int) e.scope.stemLane - (int) StemLane::drums;
            if (targetChannel == nullptr
                || ! juce::isPositiveAndBelow (slot, numDecks)
                || ! juce::isPositiveAndBelow (stem, HostGraph::kNumStemsPerDeck))
                break;

            auto parameterFor = [this, slot] (int s) -> juce::RangedAudioParameter*
            {
                const int lane = DeckPlayer::drumsStem + s;
                return apvts.getParameter (deckPrefix (slot) + "Stem"
                                           + DeckPlayer::stemLaneId (lane) + "Gain");
            };
            auto writeGain = [this, &parameterFor] (int s, float percent)
            {
                if (auto* p = parameterFor (s))
                    writeParamFromEvent (*p, p->convertTo0to1 (percent));
            };

            constexpr float muteEpsilon = 0.5f;
            const bool enabled = e.param.value > 0.5;
            if (e.param.id == ParamId::stemMute)
            {
                if (auto* p = parameterFor (stem))
                {
                    const float current = p->convertFrom0to1 (p->getValue());
                    if (enabled && current > muteEpsilon)
                        stemRestoreGain[(size_t) slot][(size_t) stem] = current;
                }
                stemMuted[(size_t) slot][(size_t) stem] = enabled;
                writeGain (stem, enabled ? stemdeck::stemgain::kMin
                                         : stemRestoreGain[(size_t) slot][(size_t) stem]);
            }
            else
            {
                stemSoloLane[(size_t) slot] = enabled ? stem : -1;
                for (int s = 0; s < HostGraph::kNumStemsPerDeck; ++s)
                {
                    if (auto* p = parameterFor (s))
                    {
                        const float current = p->convertFrom0to1 (p->getValue());
                        if (current > muteEpsilon)
                            stemRestoreGain[(size_t) slot][(size_t) s] = current;
                    }

                    const bool shouldMute = enabled ? s != stem
                                                    : stemMuted[(size_t) slot][(size_t) s];
                    writeGain (s, shouldMute ? stemdeck::stemgain::kMin
                                             : stemRestoreGain[(size_t) slot][(size_t) s]);
                }
            }
            break;
        }

        case ParamId::cfSide:
            if (slot >= 0) applyDeckCfSide (slot, (int) e.param.value);
            break;


        // ── FX insert bypass ─────────────────────────────────────────────────
        // Scope carries the chain in `channel` and the insert POSITION in `index`,
        // because HostGraph addresses inserts positionally.
        case ParamId::insertBypass:
            if (slot >= 0) setChainPluginBypassed (slot, (int) e.param.index, e.param.value > 0.5);
            break;

        case ParamId::insertParam:
        {
            const int insertIndex = (int) ((e.param.index >> 16) & 0xffffu);
            const int parameterIndex = (int) (e.param.index & 0xffffu);
            hostGraph.setPluginParameterByStableId (
                (HostGraph::Chain) slot, insertIndex, e.param.stableId,
                parameterIndex, (float) e.param.value);
            hostedParameterValues[
                std::make_tuple (slot, insertIndex, e.param.stableId)]
                    = (float) e.param.value;
            break;
        }

        case ParamId::gainStem:
        case ParamId::channelGain:
        case ParamId::eqLow:
        case ParamId::eqMid:
        case ParamId::eqHigh:
        case ParamId::filter:
        case ParamId::pitchSemitones:
        case ParamId::keyTarget:
        case ParamId::keyLockOn:
        case ParamId::bpmSource:
        case ParamId::tempoInterp:
        case ParamId::syncMode:
        case ParamId::crossfader:
        case ParamId::crossfaderCurve:
        case ParamId::masterGain:
        case ParamId::limiterCeiling:
        case ParamId::masterKey:
        case ParamId::channelFader:
        case ParamId::fullMixGain:
        case ParamId::pitchStem:
        case ParamId::filterStem:
        case ParamId::sendStem:
        case ParamId::reverbMix:
        case ParamId::echoMix:
        case ParamId::deckPlay:
        case ParamId::deckSync:
        case ParamId::liveKeyOn:
        case ParamId::beatOffset:
        case ParamId::downbeat:
        case ParamId::crossfaderReverse:
        case ParamId::masterBpm:
        case ParamId::hostSync:
        case ParamId::beatSync:
        case ParamId::micMonitorGlobal:
        case ParamId::micGainGlobal:
        case ParamId::liveInstrumentOn:
        case ParamId::liveInstrumentGain:
        case ParamId::masterFxX:
        case ParamId::masterFxY:
        case ParamId::smartMasterOn:
        case ParamId::smartMasterMode:
        case ParamId::smartMasterAmount:
        case ParamId::stemLink:
        case ParamId::padGain:
        case ParamId::transitionFrom:
        case ParamId::transitionTo:
        case ParamId::transitionCurve:
        case ParamId::masterStemGain:
        case ParamId::masterStemMute:
        case ParamId::masterStemSolo:
        case ParamId::keyMatchMode:
        case ParamId::masterKeyMinor:
        {
            // APVTS-backed params: write the parameter with the guard set so the
            // resulting notification is not dispatched straight back.
            const auto apvtsId = apvtsIdFor (e);
            if (apvtsId.isNotEmpty())
                if (auto* p = apvts.getParameter (apvtsId))
                    writeParamFromEvent (*p, p->convertTo0to1 ((float) e.param.value));
            break;
        }

        case ParamId::count:
            break;
    }
}

// The ONE write of a parameter from an event. The guard stops its echo being
// dispatched again; the announcement lets the next block's copy take it.
void MainPluginProcessor::writeParamFromEvent (juce::RangedAudioParameter& p, float normalised)
{
    // (A DAW's grid move is in the parameter already, perhaps with a newer one on top.)
    if (! applyingHostGridMove)
    {
        applyingEvent.store (true, std::memory_order_release);
        p.setValueNotifyingHost (normalised);
        applyingEvent.store (false, std::memory_order_release);
    }
    // A move of the beat grid brings its grid with it, before a block may play the move.
    // Otherwise the grid lands whenever the message loop gets to it, or, in a replay
    // (whose write is not echoed to parameterChanged), never: until 2026-12-23 a replay
    // ignored every nudge, downbeat, tempo and sync mode change made during the take.
    if (const int slot = gridParamSlot (p.getParameterID()); slot >= 0)
    {
        // The value a replay of this event will write, to the last bit.
        acceptGridValue (p.getParameterID(), p.convertFrom0to1 (normalised));
        if (juce::MessageManager::existsAndIsCurrentThread()) publishDeckGrid (slot);
    }
    announceParam (p.getParameterID());
}

// Deck transport other than play/stop (those are a parameter). RT-safe: atomic stores,
// with the tempo and source rate looked up by the caller.
void MainPluginProcessor::applyDeckTransport (int slot, const stemdeck::events::Event& e, double bpm, double sourceRate) noexcept
{
    using namespace stemdeck::events;
    if (! juce::isPositiveAndBelow (slot, numDecks)) return;
    auto& deck = deckAt (slot);
    const auto secondsForBeat = [bpm] (double beat) { return beat * 60.0 / bpm; };
    const auto seekSeconds = [&deck, sourceRate] (double seconds)
    {
        if (sourceRate > 0.0) deck.seekToSamples (juce::jmax (0.0, seconds) * sourceRate);
    };
    switch (e.transport.action)
    {
        case TransportAction::cue:  seekSeconds (0.0); break;
        case TransportAction::seek: seekSeconds (secondsForBeat (e.transport.positionBeats)); break;
        case TransportAction::beatJump:
            // In seconds, then to samples, as it always was: adding in samples rounds the
            // last digit differently, and old takes then did not replay bit for bit
            // (StemDeckOldTakes).
            if (sourceRate > 0.0)
                deck.jumpToSamples (juce::jmax (0.0, deck.getPlayheadReferenceSamples() / sourceRate
                                                     + secondsForBeat (e.transport.lengthBeats)) * sourceRate,
                                    e.transport.lengthBeats);
            break;
        case TransportAction::loopSet:
            if (sourceRate > 0.0)
                deck.setLoopRegion (secondsForBeat (e.transport.positionBeats) * sourceRate,
                                    secondsForBeat (e.transport.positionBeats + e.transport.lengthBeats) * sourceRate);
            break;
        case TransportAction::loopOn:      deck.setLoopActive (true); break;
        case TransportAction::loopOff:     deck.setLoopActive (false); break;
        case TransportAction::loopClear:   deck.clearLoopRegion(); break;
        case TransportAction::loopRollOn:  deck.beginLoopRoll (secondsForBeat (e.transport.lengthBeats), sourceRate); break;
        case TransportAction::loopRollOff: deck.endLoopRoll(); break;
        case TransportAction::play: case TransportAction::stop:
        case TransportAction::cueRelease: case TransportAction::count: break;
    }
}

// Message thread, during a take. True: this UI move waits for the block that plays it
// (EventDispatcher::setBlockLatch). These are the moves on state outside the parameters
// that are plain atomic stores. Does the message-thread-only half of the move here.
bool MainPluginProcessor::prepareBlockEvent (const stemdeck::events::Event& e, stemdeck::events::Dispatcher::LatchContext& context)
{
    using namespace stemdeck::events;
    if (e.type == EventType::transport)
    {
        if (e.transport.action == TransportAction::play || e.transport.action == TransportAction::stop) return false;
        context.slot = channelSlotForId ((ChannelID) e.scope.channel);
        if (! juce::isPositiveAndBelow (context.slot, numDecks)) return false;
        context.bpm = juce::jmax (1.0, (double) getFloatParam (deckIds[(size_t) context.slot].bpm));
        if (const auto loaded = deckAt (context.slot).getLoadedAudio()) context.sourceRate = loaded->sourceSampleRate;
        return true;
    }
    if (e.type != EventType::param) return false;
    switch (e.param.id)
    {
        case ParamId::channelCue: case ParamId::channelSend: case ParamId::sendReturn:
        case ParamId::samplerRoot: case ParamId::channelMute: case ParamId::channelSolo:
        case ParamId::inputGain: case ParamId::inputMonitor: case ParamId::inputSource:
        case ParamId::inputArmed: case ParamId::inputLowLatency:
        case ParamId::inputCompThreshold: case ParamId::inputCompRatio:
        case ParamId::inputCompAttack: case ParamId::inputCompRelease:
        case ParamId::instGain: case ParamId::instMidiChannel:
        case ParamId::originalMixPlayback: case ParamId::slipMode: case ParamId::performanceTransport:
        case ParamId::clockPosition: case ParamId::clockShift:
        case ParamId::padTrigger: case ParamId::padStop:
            return true;
        case ParamId::cfSide:
        {
            // The saved project state is the message thread's; the mix reads the cache.
            context.slot = channelSlotForId ((ChannelID) e.scope.channel);
            if (! juce::isPositiveAndBelow (context.slot, numDecks)) return false;
            apvts.state.setProperty (deckPrefix (context.slot) + "CfSide", juce::jlimit (0, 2, (int) e.param.value), nullptr);
            return true;
        }
        // A hosted insert's parameter or bypass: resolved here, under the chain's lock,
        // and handed to the chain at the start of the block that plays it. A sandboxed
        // insert, or one the chain cannot find, goes the old way.
        case ParamId::insertParam: case ParamId::insertBypass:
        {
            if (e.scope.kind != ScopeKind::insert) return false;
            HostGraph::InsertMove move;
            move.kind = e.param.id == ParamId::insertParam ? HostGraph::InsertMove::Kind::parameter
                                                           : HostGraph::InsertMove::Kind::bypass;
            move.insert = e.param.id == ParamId::insertParam ? (int) ((e.param.index >> 16) & 0xffffu) : (int) e.param.index;
            if (! hostGraph.resolveInsertMove ((HostGraph::Chain) e.scope.channel, move, e.param.stableId,
                                               (int) (e.param.index & 0xffffu)))
                return false;
            context.slot = (int) e.scope.channel;
            context.insert = move.insert;
            context.parameter = move.parameter;
            context.structure = move.structure;
            if (e.param.id == ParamId::insertParam)
                hostedParameterValues[std::make_tuple ((int) e.scope.channel, move.insert, e.param.stableId)] = (float) e.param.value;
            if (driveLog.isLogging()) noteStemInsertMove ((int) e.scope.channel, e);
            return true;
        }
        // Session clips: the launch is worked out from the grid here, exactly as
        // applyEvent would, and queued on the launcher by the block that plays it, so it
        // fires on the same quantum boundary as a replay that applies it at its stamp.
        case ParamId::sessionClipLaunch:
        {
            if (e.scope.kind != ScopeKind::channel) return false;
            const int slot = channelSlotForId ((ChannelID) e.scope.channel);
            if (! juce::isPositiveAndBelow (slot, kMaxChannels)) return false;
            const auto clip = getSessionClip (slot, (int) e.param.index);
            stemdeck::SessionClipLauncher::Launch launch;
            if (! clip.isValid() || (e.param.stableId != 0 && clip.contentHash() != e.param.stableId)
                || ! makeSessionLaunch (slot, (int) e.param.index, (int) e.param.value, launch))
                return false;   // nothing to launch: applyEvent refuses it too
            context.slot = slot;
            context.insert = launch.scene;
            context.parameter = launch.quantumBeats;
            context.values = { launch.startSamples, launch.endSamples, launch.sourceBpm, launch.sourceRate, launch.lengthBeats };
            context.structure = (launch.loop ? 1u : 0u) | (launch.synced ? 2u : 0u);
            return true;
        }
        case ParamId::sessionClipStop: case ParamId::sessionClipRelease:
            if (e.scope.kind == ScopeKind::master) return e.param.id == ParamId::sessionClipStop;
            context.slot = channelSlotForId ((ChannelID) e.scope.channel);
            return juce::isPositiveAndBelow (context.slot, kMaxChannels);
        case ParamId::chainMix: case ParamId::chainBypass:
            if (e.scope.kind != ScopeKind::insert) return false;
            // The print's log takes a lock, so it is written here, at the sample the
            // move will sound.
            if (driveLog.isLogging()) noteStemInsertMove ((int) e.scope.channel, e);
            return true;
        // EQ, filter and effect sends are parameters on a track, but body state on an
        // input or instrument channel; latch them only there (message thread: the
        // channel list may be read with ownership).
        case ParamId::eqLow: case ParamId::eqMid: case ParamId::eqHigh: case ParamId::filter:
        case ParamId::reverbMix: case ParamId::echoMix:
        {
            if (e.scope.kind != ScopeKind::channel) return false;
            const auto graph = channelGraph.current();
            for (const auto& channel : graph->channels)
                if (channel != nullptr && channel->id == (ChannelID) e.scope.channel)
                {
                    if (dynamic_cast<InputBody*> (channel->getBody()) != nullptr) return true;
                    return dynamic_cast<MidiInstrumentBody*> (channel->getBody()) != nullptr
                        && (e.param.id != ParamId::reverbMix && e.param.id != ParamId::echoMix);
                }
            return false;
        }
        default:
            return false;
    }
}

// Audio thread, block start: the latched moves. RT-safe: the channel list is read
// through readForAudio (no lock, no ownership change), the rest are atomic stores.
// An EQ or filter move on a track channel is a parameter and goes the usual way.
void MainPluginProcessor::applyBlockEvent (const stemdeck::events::Event& e,
                                           const stemdeck::events::Dispatcher::LatchContext& context) noexcept
{
    using namespace stemdeck::events;
    if (e.type == EventType::transport)
    {
        applyDeckTransport (context.slot, e, context.bpm, context.sourceRate);
        return;
    }
    if (e.param.id == ParamId::sessionClipLaunch || e.param.id == ParamId::sessionClipStop
        || e.param.id == ParamId::sessionClipRelease)
    {
        if (e.param.id == ParamId::sessionClipLaunch)
        {
            stemdeck::SessionClipLauncher::Launch launch;
            launch.slot = context.slot;
            launch.scene = context.insert;
            launch.quantumBeats = context.parameter;
            launch.startSamples = context.values[0];
            launch.endSamples = context.values[1];
            launch.sourceBpm = context.values[2];
            launch.sourceRate = context.values[3];
            launch.lengthBeats = context.values[4];
            launch.loop = (context.structure & 1u) != 0;
            launch.synced = (context.structure & 2u) != 0;
            sessionClips.queueLaunch (launch);
        }
        else if (e.param.id == ParamId::sessionClipRelease)
            sessionClips.releaseChannel (context.slot);
        else if (e.scope.kind == ScopeKind::master)
        {
            for (int s = 0; s < kMaxChannels; ++s)
                if (sessionClips.uiOwned (s) || sessionClips.uiQueuedScene (s) >= 0)
                    sessionClips.queueStop (s, (int) e.param.value);
        }
        else
            sessionClips.queueStop (context.slot, (int) e.param.value);
        return;
    }
    if ((e.param.id == ParamId::insertParam || e.param.id == ParamId::insertBypass) && e.scope.kind == ScopeKind::insert)
    {
        // No audio running (applied from the message thread): the old way is safe.
        // (Not applyEvent: prepareBlockEvent already logged the move for the print.)
        if (juce::MessageManager::existsAndIsCurrentThread())
        {
            if (e.param.id == ParamId::insertParam)
                hostGraph.setPluginParameterByStableId ((HostGraph::Chain) context.slot, context.insert, e.param.stableId,
                                                        (int) (e.param.index & 0xffffu), (float) e.param.value);
            else
                setChainPluginBypassed (context.slot, context.insert, e.param.value > 0.5);
            return;
        }
        HostGraph::InsertMove move;
        move.kind = e.param.id == ParamId::insertParam ? HostGraph::InsertMove::Kind::parameter
                                                       : HostGraph::InsertMove::Kind::bypass;
        move.insert = context.insert;
        move.parameter = context.parameter;
        move.structure = context.structure;
        move.value = (float) e.param.value;
        hostGraph.queueInsertMove ((HostGraph::Chain) context.slot, move);
        return;
    }
    if (e.param.id == ParamId::cfSide)
    {
        if (juce::isPositiveAndBelow (context.slot, numDecks))
            cfSideCache[(size_t) context.slot].store (juce::jlimit (0, 2, (int) e.param.value), std::memory_order_relaxed);
        return;
    }
    const auto graph = channelGraph.readForAudio();
    Channel* target = nullptr;
    if (e.scope.kind != ScopeKind::master && e.scope.kind != ScopeKind::insert)
        for (const auto& channel : graph->channels)
            if (channel != nullptr && channel->id == (ChannelID) e.scope.channel) { target = channel.get(); break; }
    const int slot = e.scope.kind == ScopeKind::insert ? (int) e.scope.channel
                   : target != nullptr ? target->slotIndex : -1;
    if (applyChannelState (target, slot, e))
        return;
    // The channel went away between the move and this block, or (from the message
    // thread, when no audio runs) anything isBlockLatchedEvent let through: apply it
    // the usual way where that is safe, otherwise count it.
    if (juce::MessageManager::existsAndIsCurrentThread())
        applyEvent (e);
    else
        ++latchedNotApplied;
}

// The shared part of applyEvent and applyBlockEvent. True when handled.
bool MainPluginProcessor::applyChannelState (Channel* targetChannel, int slot, const stemdeck::events::Event& e) noexcept
{
    using namespace stemdeck::events;
    if (e.type != EventType::param) return false;
    const auto id = e.param.id;
    const float value = (float) e.param.value;
    if (e.scope.kind == ScopeKind::channel && targetChannel != nullptr)
    {
        if (auto* instrument = dynamic_cast<MidiInstrumentBody*> (targetChannel->getBody()))
            switch (id)
            {
                case ParamId::eqLow:  instrument->setLowDb (value); return true;
                case ParamId::eqMid:  instrument->setMidDb (value); return true;
                case ParamId::eqHigh: instrument->setHighDb (value); return true;
                case ParamId::filter: instrument->setFilter ((1.0f - value) * 0.5f); return true;
                default: break;
            }
        if (auto* input = dynamic_cast<InputBody*> (targetChannel->getBody()))
            switch (id)
            {
                case ParamId::eqLow:     input->setLowDb (value); return true;
                case ParamId::eqMid:     input->setMidDb (value); return true;
                case ParamId::eqHigh:    input->setHighDb (value); return true;
                case ParamId::filter:    input->setFilter ((1.0f - value) * 0.5f); return true;
                case ParamId::reverbMix: input->setReverbMix (value); return true;
                case ParamId::echoMix:   input->setEchoMix (value); return true;
                default: break;
            }
    }
    switch (id)
    {
        case ParamId::originalMixPlayback:
            if (targetChannel != nullptr && targetChannel->type() == ChannelType::trackDeck
                && juce::isPositiveAndBelow (slot, numDecks))
                deckAt (slot).setOriginalMixPlayback (e.param.value > 0.5);
            return true;
        case ParamId::slipMode:
            if (juce::isPositiveAndBelow (slot, numDecks)) deckAt (slot).setSlipEnabled (e.param.value > 0.5);
            return true;
        case ParamId::clockPosition: sync.setPosition (e.param.value, e.param.index != 0); return true;
        case ParamId::clockShift:    sync.setShift (e.param.value, e.param.index != 0); return true;
        case ParamId::performanceTransport:
            performanceTransportRunning.store (e.param.value > .5);
            musicalScenes.setRunning (e.param.value > .5);
            return true;
        case ParamId::padTrigger: padBank.triggerPad ((int) e.param.index); return true;   // both range-check
        case ParamId::padStop:    padBank.stopPad ((int) e.param.index); return true;
        case ParamId::chainMix:
            if (slot >= 0) hostGraph.setChainMix ((HostGraph::Chain) slot, value);
            return true;
        case ParamId::chainBypass:
            if (slot >= 0) hostGraph.setChainBypassed ((HostGraph::Chain) slot, e.param.value > 0.5);
            return true;
        case ParamId::channelCue:
            if (juce::isPositiveAndBelow (slot, kMaxChannels)) channelCue[(size_t) slot].store (e.param.value > .5);
            return true;
        case ParamId::channelSend:
            if (juce::isPositiveAndBelow (slot, kMaxChannels))
                channelSend[(size_t) slot].store (std::isfinite (e.param.value) ? juce::jlimit (0.f, 1.f, value) : 0.f);
            return true;
        case ParamId::sendReturn:
            sendReturnLevel.store (std::isfinite (e.param.value) ? juce::jlimit (0.f, 1.f, value) : 0.f);
            return true;
        case ParamId::samplerRoot:
            if (auto* sampler = targetChannel != nullptr ? dynamic_cast<SamplerBody*> (targetChannel->getBody()) : nullptr)
            {
                if (isMasterRecording() && sampler->getRootNote() != juce::jlimit (0, 127, (int) e.param.value)
                    && juce::isPositiveAndBelow (slot, kMaxChannels))
                    midiRoutingPrinted[(size_t) slot].store (true);
                sampler->setRootNote ((int) e.param.value);
            }
            return true;
        case ParamId::channelMute:
            if (targetChannel != nullptr) targetChannel->setMuted (e.param.value > 0.5);
            return true;
        case ParamId::channelSolo:
            if (targetChannel != nullptr) targetChannel->setSoloed (e.param.value > 0.5);
            return true;
        // No APVTS parameter behind these: they live on the channel BODY.
        case ParamId::inputGain: case ParamId::inputMonitor: case ParamId::inputSource:
        case ParamId::inputArmed: case ParamId::inputLowLatency:
            if (auto* in = targetChannel != nullptr ? dynamic_cast<InputBody*> (targetChannel->getBody()) : nullptr)
            {
                if (id == ParamId::inputGain)            in->setInputGain (value);
                else if (id == ParamId::inputMonitor)    in->setMonitorEnabled (e.param.value > 0.5);
                else if (id == ParamId::inputArmed)      in->setRecordArmed (e.param.value > 0.5);
                else if (id == ParamId::inputLowLatency) in->setLowLatency (e.param.value > 0.5);
                else                                     in->setSourceChannel ((int) e.param.value);
            }
            return true;
        case ParamId::inputCompThreshold: case ParamId::inputCompRatio:
        case ParamId::inputCompAttack: case ParamId::inputCompRelease:
            if (auto* input = targetChannel != nullptr ? dynamic_cast<InputBody*> (targetChannel->getBody()) : nullptr)
            {
                if (id == ParamId::inputCompThreshold)   input->setCompThreshold (value);
                else if (id == ParamId::inputCompRatio)  input->setCompRatio (value);
                else if (id == ParamId::inputCompAttack) input->setCompAttack (value);
                else                                     input->setCompRelease (value);
            }
            return true;
        case ParamId::instGain:
        case ParamId::instMidiChannel:
            if (isMasterRecording() && id == ParamId::instMidiChannel && juce::isPositiveAndBelow (slot, kMaxChannels))
                midiRoutingPrinted[(size_t) slot].store (true);
            if (auto* mi = targetChannel != nullptr ? dynamic_cast<MidiInstrumentBody*> (targetChannel->getBody()) : nullptr)
            {
                if (id == ParamId::instGain) mi->setGain (value);
                else                         mi->setMidiChannel ((int) e.param.value);
            }
            else if (auto* sampler = targetChannel != nullptr ? dynamic_cast<SamplerBody*> (targetChannel->getBody()) : nullptr)
            {
                if (id == ParamId::instGain) sampler->setGain (value);
                else                         sampler->setMidiChannel ((int) e.param.value);
            }
            return true;
        default:
            return false;
    }
}

bool MainPluginProcessor::isChannelMuted (int index) const
{
    if (juce::isPositiveAndBelow (index, (int) channels.size()))
        if (auto& ch = channels[(size_t) index]) return ch->isMuted();
    return false;
}

bool MainPluginProcessor::isChannelSoloed (int index) const
{
    if (juce::isPositiveAndBelow (index, (int) channels.size()))
        if (auto& ch = channels[(size_t) index]) return ch->isSoloed();
    return false;
}

int MainPluginProcessor::getNumTrackDecks() const
{
    int n = 0;
    for (auto& ch : channels)
        if (ch != nullptr && ch->type() == ChannelType::trackDeck) ++n;
    return n;
}

std::vector<MidiCapture::CapturedNote> MainPluginProcessor::getCapturedMidiNotes (double bpm) const
{
    const double useBpm = bpm > 1.0 ? bpm : 120.0;
    return midiCapture.takeNotes (currentSampleRate, useBpm,
                                  recordingSampleCounter.load (std::memory_order_relaxed));
}

juce::String MainPluginProcessor::getChannelName (int index) const
{
    if (juce::isPositiveAndBelow (index, (int) channels.size()))
        if (auto& ch = channels[(size_t) index])
            return ch->name;
    return {};
}

juce::String MainPluginProcessor::getChannelDisplayName (int index) const
{
    return stemdeck::displayChannelName (getChannelName (index));
}

void MainPluginProcessor::setChannelName (int index, const juce::String& name)
{
    if (! juce::isPositiveAndBelow (index, (int) channels.size())) return;
    if (auto& channel = channels[(size_t) index])
        channel->name = name.trim().substring (0, 64);
}

int MainPluginProcessor::getChannelEditorPage (int index) const
{
    const auto id = channelIdForIndex (index);
    if (id < 0) return 0;
    return (int) apvts.state.getProperty ("channelEditorPage_" + juce::String (id), 0);
}

void MainPluginProcessor::setChannelEditorPage (int index, int page)
{
    const auto id = channelIdForIndex (index);
    if (id < 0) return;
    apvts.state.setProperty ("channelEditorPage_" + juce::String (id),
                             juce::jlimit (0, 4, page), nullptr);
}


// ── APVTS <-> event mapping (A1 phase 3) ─────────────────────────────────────
// One table, used in BOTH directions, so a parameter and its event can never drift
// apart: mapApvtsId turns a parameter change into an event, apvtsIdFor turns an
// event back into the parameter to write. A mapping present in one direction only
// would make a control capture but not replay, or replay but not capture.
namespace
{
struct DeckSuffixMap { const char* suffix; stemdeck::events::ParamId id; };
const DeckSuffixMap kDeckSuffixes[] = {
    { "Play",                stemdeck::events::ParamId::deckPlay },
    { "Volume",              stemdeck::events::ParamId::channelGain },
    { "Fader",               stemdeck::events::ParamId::channelFader },
    { "Low",                 stemdeck::events::ParamId::eqLow },
    { "Mid",                 stemdeck::events::ParamId::eqMid },
    { "High",                stemdeck::events::ParamId::eqHigh },
    { "Filter",              stemdeck::events::ParamId::filter },
    { "Pitch",               stemdeck::events::ParamId::pitchSemitones },
    { "KeyLock",             stemdeck::events::ParamId::keyLockOn },
    { "KeyTarget",           stemdeck::events::ParamId::keyTarget },
    { "KeyMatch",            stemdeck::events::ParamId::keyMatchMode },
    { "Bpm",                 stemdeck::events::ParamId::bpmSource },
    { "BeatOffset",          stemdeck::events::ParamId::beatOffset },
    { "Downbeat",            stemdeck::events::ParamId::downbeat },
    { "TempoInterpretation", stemdeck::events::ParamId::tempoInterp },
    { "SyncMode",            stemdeck::events::ParamId::syncMode },
    { "Sync",                stemdeck::events::ParamId::deckSync },
    { "LiveKey",             stemdeck::events::ParamId::liveKeyOn },
    { "RevMix",              stemdeck::events::ParamId::reverbMix },
    { "EchoMix",             stemdeck::events::ParamId::echoMix },
};

struct GlobalMap { const char* id; stemdeck::events::ParamId pid; };
const GlobalMap kGlobals[] = {
    { "master",         stemdeck::events::ParamId::masterGain },
    { "limiterCeiling", stemdeck::events::ParamId::limiterCeiling },
    { "masterKey",      stemdeck::events::ParamId::masterKey },
    { "masterKeyMinor", stemdeck::events::ParamId::masterKeyMinor },
    { "crossfader",      stemdeck::events::ParamId::crossfader },
    { "crossfaderCurve", stemdeck::events::ParamId::crossfaderCurve },
    { "crossfaderReverse", stemdeck::events::ParamId::crossfaderReverse },
    { "masterBpm",       stemdeck::events::ParamId::masterBpm },
    { "hostSync",        stemdeck::events::ParamId::hostSync },
    { "beatSync",        stemdeck::events::ParamId::beatSync },
    { "micMonitor",      stemdeck::events::ParamId::micMonitorGlobal },
    { "micGain",         stemdeck::events::ParamId::micGainGlobal },
    { "liveInstrument",  stemdeck::events::ParamId::liveInstrumentOn },
    { "liveInstrumentGain", stemdeck::events::ParamId::liveInstrumentGain },
    { "masterFxX",       stemdeck::events::ParamId::masterFxX },
    { "masterFxY",       stemdeck::events::ParamId::masterFxY },
    { "smartMasterOn",   stemdeck::events::ParamId::smartMasterOn },
    { "smartMasterMode", stemdeck::events::ParamId::smartMasterMode },
    { "smartMasterAmount", stemdeck::events::ParamId::smartMasterAmount },
    { "stemLink",        stemdeck::events::ParamId::stemLink },
    { "transitionFrom",  stemdeck::events::ParamId::transitionFrom },
    { "transitionTo",    stemdeck::events::ParamId::transitionTo },
    { "transitionCurve", stemdeck::events::ParamId::transitionCurve },
};
} // namespace

MainPluginProcessor::ParamMapping MainPluginProcessor::mapApvtsId (const juce::String& id) const
{
    using namespace stemdeck::events;
    ParamMapping m;

    static const char* const masterStemIds[4] = { "Drums", "Bass", "Music", "Vocals" };
    for (int stem = 0; stem < 4; ++stem)
    {
        const auto prefix = "masterStem" + juce::String (masterStemIds[stem]);
        if (id == prefix + "Gain" || id == prefix + "Mute" || id == prefix + "Solo")
        {
            m.valid = true;
            m.scope.kind = ScopeKind::master;
            m.scope.stemLane = (StemLane) (stem + 1);
            m.index = (std::uint32_t) stem;
            m.id = id.endsWith ("Gain") ? ParamId::masterStemGain
                 : id.endsWith ("Mute") ? ParamId::masterStemMute
                                         : ParamId::masterStemSolo;
            return m;
        }
    }

    for (const auto& g : kGlobals)
        if (id == g.id)
        {
            m.valid = true; m.id = g.pid; m.scope.kind = ScopeKind::master;
            return m;
        }

    if (id.startsWith ("pad") && id.endsWith ("Gain"))
    {
        const int pad = id.substring (3, id.length() - 4).getIntValue() - 1;
        if (juce::isPositiveAndBelow (pad, PadBank::numPads))
        {
            m.valid = true;
            m.id = ParamId::padGain;
            m.scope.kind = ScopeKind::master;
            m.index = (std::uint32_t) pad;
        }
        return m;
    }

    if (! id.startsWith ("deck") || id.length() < 5)
        return m;

    const int deck = id[4] - 'A';
    if (! juce::isPositiveAndBelow (deck, numDecks))
        return m;

    // Parameter banks exist ahead of their channels so a live session can grow
    // without changing the host-visible parameter list.  An unused bank has the
    // sentinel channel id -1.  Never dispatch that id: channelSlotForId (-1)
    // resolves to the first unused bank, so automation aimed at any later unused
    // bank would be echoed into that first bank.  Besides corrupting host state,
    // this made AU validation report apparently random Deck E parameter changes.
    const auto channelId = channelIdBySlot[(size_t) deck].load (
        std::memory_order_acquire);
    if (channelId < 0)
        return m;

    const auto rest = id.substring (5);

    // Per-stem gain/pitch/filter/send -> stable stem scope. Full Mix has no
    // StemLane enum value, so its trim is a channel-scoped parameter family.
    if (rest == "StemFullGain")
    {
        m.valid = true;
        m.id = ParamId::fullMixGain;
        m.scope.kind = ScopeKind::channel;
        m.scope.channel = channelId;
        return m;
    }

    if (rest.startsWith ("Stem"))
    {
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        {
            const auto lanePrefix = "Stem" + DeckPlayer::stemLaneId (lane);
            if (! rest.startsWith (lanePrefix))
                continue;
            const auto property = rest.substring (lanePrefix.length());
            ParamId pid {};
            if      (property == "Gain")  pid = ParamId::gainStem;
            else if (property == "Pitch") pid = ParamId::pitchStem;
            else if (property == "Filt")  pid = ParamId::filterStem;
            else if (property == "Send")  pid = ParamId::sendStem;
            else continue;
            {
                m.valid = true;
                m.id = pid;
                m.scope.kind     = ScopeKind::stem;
                m.scope.channel = channelId;
                m.scope.stemLane = (StemLane) lane;
                return m;
            }
        }
        return m;   // full-mix trim is not a stem lane
    }

    for (const auto& d : kDeckSuffixes)
        if (rest == d.suffix)
        {
            m.valid = true; m.id = d.id;
            m.scope.kind = ScopeKind::channel;
            m.scope.channel = channelId;
            return m;
        }
    return m;
}

juce::String MainPluginProcessor::apvtsIdFor (const stemdeck::events::Event& e) const
{
    using namespace stemdeck::events;
    if (e.type != EventType::param) return {};

    for (const auto& g : kGlobals)
        if (e.param.id == g.pid) return g.id;

    if (e.param.id == ParamId::masterStemGain
        || e.param.id == ParamId::masterStemMute
        || e.param.id == ParamId::masterStemSolo)
    {
        static const char* const names[4] = { "Drums", "Bass", "Music", "Vocals" };
        const int stem = (int) e.param.index;
        if (! juce::isPositiveAndBelow (stem, 4)) return {};
        return "masterStem" + juce::String (names[stem])
             + (e.param.id == ParamId::masterStemGain ? "Gain"
              : e.param.id == ParamId::masterStemMute ? "Mute" : "Solo");
    }

    if (e.param.id == ParamId::padGain)
        return juce::isPositiveAndBelow ((int) e.param.index, PadBank::numPads)
                   ? "pad" + juce::String ((int) e.param.index + 1) + "Gain"
                   : juce::String {};

    const int deck = channelSlotForId ((ChannelID) e.scope.channel);
    if (! juce::isPositiveAndBelow (deck, numDecks)) return {};
    const auto pfx = deckPrefix (deck);

    if (e.param.id == ParamId::fullMixGain)
        return pfx + "StemFullGain";

    if (e.param.id == ParamId::gainStem
        || e.param.id == ParamId::pitchStem
        || e.param.id == ParamId::filterStem
        || e.param.id == ParamId::sendStem)
    {
        const int lane = (int) e.scope.stemLane;
        if (lane >= 1 && lane < DeckPlayer::numStemLanes)
        {
            const auto suffix = e.param.id == ParamId::gainStem   ? "Gain"
                              : e.param.id == ParamId::pitchStem  ? "Pitch"
                              : e.param.id == ParamId::filterStem ? "Filt"
                                                                  : "Send";
            return pfx + "Stem" + DeckPlayer::stemLaneId (lane) + suffix;
        }
        return {};
    }

    for (const auto& d : kDeckSuffixes)
        if (e.param.id == d.id) return pfx + d.suffix;
    return {};
}

void MainPluginProcessor::parameterChanged (const juce::String& parameterID, float newValue)
{
    // Re-entrancy guard: applyEvent writes the parameter, which notifies us straight
    // back. Without this, replaying one event would dispatch a new one forever.
    if (applyingEvent.load (std::memory_order_acquire))
        return;

    const auto m = mapApvtsId (parameterID);
    if (! m.valid || eventDispatcher == nullptr)
    {
        announceParam (parameterID);   // no event will follow: do not hold it back
        return;
    }
    // A DAW moving a beat-grid control on its audio thread: the grid cannot be built
    // here. The message thread builds it, then logs and releases the move.
    if (const int deck = gridParamSlot (parameterID); deck >= 0 && ! juce::MessageManager::existsAndIsCurrentThread())
    {
        for (int which = 0; which < kGridParams; ++which)
            if (parameterID == gridParamId (deck, which))
                gridMoveWaiting[(size_t) deck][(size_t) which].store (true, std::memory_order_release);
        triggerAsyncUpdate();
        return;
    }
    // The audio thread (host automation): announced and recorded before its next block.
    // The message thread announces inside its write, in writeParamFromEvent.
    if (! juce::MessageManager::existsAndIsCurrentThread())
        announceParam (parameterID);

    // Beat-grid controls invalidate a vector-owning render plan. Never rebuild it
    // from this callback: DAWs are allowed to invoke parameter listeners on their
    // real-time thread. Publish a replacement asynchronously and let the current
    // coherent grid remain active for the handful of samples in between.
    if (const int deck = gridParamSlot (parameterID); deck >= 0)
    {
        gridPublishNeeded[(size_t) deck].store (true, std::memory_order_release);
        triggerAsyncUpdate();
    }

    eventDispatcher->dispatchParam (m.scope, m.id, (double) newValue,
                                    stemdeck::events::GestureFlag::none, m.index, 0, true);
}

int MainPluginProcessor::gridParamSlot (const juce::String& id)
{
    if (! id.startsWith ("deck") || id.length() < 6) return -1;
    const int slot = id[4] - 'A';
    const auto suffix = id.substring (5);
    return juce::isPositiveAndBelow (slot, kMaxChannels)
            && (suffix == "Bpm" || suffix == "BeatOffset" || suffix == "Downbeat"
                || suffix == "TempoInterpretation" || suffix == "SyncMode") ? slot : -1;
}

void MainPluginProcessor::handleAsyncUpdate()
{
    for (int deck = 0; deck < kMaxChannels; ++deck)
        for (int which = 0; which < kGridParams; ++which)
            if (gridMoveWaiting[(size_t) deck][(size_t) which].exchange (false, std::memory_order_acq_rel))
            {
                const auto id = gridParamId (deck, which);
                const auto m = mapApvtsId (id);
                const auto* raw = apvts.getRawParameterValue (id);
                const auto* param = apvts.getParameter (id);
                if (raw == nullptr || param == nullptr || ! m.valid || eventDispatcher == nullptr) continue;
                // Writing a value goes through 0-1 and back, which can move its last bit.
                // Take the value that writing leaves alone, so a replay gets this one.
                float value = raw->load (std::memory_order_relaxed);
                for (int i = 0; i < 8; ++i)
                {
                    const float again = param->convertFrom0to1 (param->convertTo0to1 (value));
                    if (juce::exactlyEqual (again, value)) break;
                    value = again;
                }
                applyingHostGridMove = true;
                eventDispatcher->dispatchParam (m.scope, m.id, (double) value,
                                                stemdeck::events::GestureFlag::none, m.index, 0, true);
                applyingHostGridMove = false;
            }
    for (int deck = 0; deck < kMaxChannels; ++deck)
        if (gridPublishNeeded[(size_t) deck].exchange (false, std::memory_order_acq_rel))
            publishDeckGrid (deck);
}

// Message thread: build the grid this channel's settings ask for now.
void MainPluginProcessor::publishDeckGrid (int deck)
{
    const auto snapshot = channelGraph.current();
    std::shared_ptr<Channel> channel;
    for (const auto& candidate : snapshot->channels)
        if (candidate != nullptr && candidate->slotIndex == deck) { channel = candidate; break; }
    auto* body = channel != nullptr ? dynamic_cast<TrackDeckBody*> (channel->getBody()) : nullptr;
    if (body == nullptr) return;

    const auto deckAudio = deckAt (deck).getStemAudio (DeckPlayer::fullMixStem);
    const auto refined = deckAt (deck).getRefinedAnalysis();
    const auto analysis = refined != nullptr ? *refined
                        : deckAudio != nullptr ? deckAudio->analysis
                                               : TrackAnalysis {};
    const auto& ids = deckIds[(size_t) deck];
    body->publishGridForAnalysis (
        analysis, deckAudio.get(), refined.get(),
        gridParamValue (ids.bpm), gridParamValue (ids.beatOffset),
        gridParamValue (ids.downbeat),
        (int) std::round (gridParamValue (ids.tempoInterp)),
        (int) std::round (gridParamValue (ids.syncMode)),
        warpMarkersForGrid (deck),
        warpMarkerRevision[(size_t) deck].load (std::memory_order_relaxed),
        syncRules());
}


// ── Dispatch helpers for body-backed controls (A1 phase 3) ───────────────────
// The editor calls these instead of reaching into a body's setter. Every one of them
// goes through the dispatcher, so the gesture is captured and replays identically.

void MainPluginProcessor::setInputGainDispatched (int c, float linear)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::inputGain, (double) linear); }

void MainPluginProcessor::setInputMonitorDispatched (int c, bool on)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::inputMonitor, on ? 1.0 : 0.0); }
void MainPluginProcessor::setInputArmedDispatched (int c, bool on)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::inputArmed, on ? 1.0 : 0.0); }
void MainPluginProcessor::setInputLowLatencyDispatched (int c, bool on)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::inputLowLatency, on ? 1.0 : 0.0); }

void MainPluginProcessor::setInputSourceDispatched (int c, int deviceChannel)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::inputSource, (double) deviceChannel); }

void MainPluginProcessor::setInputEqDispatched (int c, int band, float db)
{
    constexpr std::array ids { stemdeck::events::ParamId::eqLow,
                              stemdeck::events::ParamId::eqMid,
                              stemdeck::events::ParamId::eqHigh };
    if (juce::isPositiveAndBelow (band, 3))
        eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), ids[(size_t) band], db);
}
void MainPluginProcessor::setInputFilterDispatched (int c, float normalized)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::filter, (0.5 - normalized) * 2.0); }
void MainPluginProcessor::setInputReverbDispatched (int c, float wet)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::reverbMix, wet); }
void MainPluginProcessor::setInputEchoDispatched (int c, float wet)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::echoMix, wet); }
void MainPluginProcessor::setInputCompressorDispatched (int c,int control,float value)
{
    constexpr std::array ids {stemdeck::events::ParamId::inputCompThreshold,stemdeck::events::ParamId::inputCompRatio,
                              stemdeck::events::ParamId::inputCompAttack,stemdeck::events::ParamId::inputCompRelease};
    if(juce::isPositiveAndBelow(control,4))
        eventDispatcher->dispatchParam(channelScope(channelIdForIndex(c)),ids[(size_t)control],value);
}

void MainPluginProcessor::setInstGainDispatched (int c, float linear)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::instGain, (double) linear); }

void MainPluginProcessor::setInstMidiChannelDispatched (int c, int midiChannel)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::instMidiChannel, (double) midiChannel); }


void MainPluginProcessor::setStemMutedDispatched (int deckIndex, int stemIndex, bool muted)
{
    eventDispatcher->dispatchParam (stemScope (channelIdForSlot (deckIndex), stemIndex),
                                    stemdeck::events::ParamId::stemMute,
                                    muted ? 1.0 : 0.0);
}

void MainPluginProcessor::setStemSoloedDispatched (int deckIndex, int stemIndex, bool soloed)
{
    eventDispatcher->dispatchParam (stemScope (channelIdForSlot (deckIndex), stemIndex),
                                    stemdeck::events::ParamId::stemSolo,
                                    soloed ? 1.0 : 0.0);
}

bool MainPluginProcessor::isStemMuted (int deckIndex, int stemIndex) const
{
    // deckIndex is the permanent deck SLOT, exactly like setStem*Dispatched. This
    // used to be read as a channel-list index, so once a channel had been removed
    // or moved, toggling a stem read a different channel's switch.
    const int slot = deckIndex;
    return juce::isPositiveAndBelow (slot, numDecks)
        && juce::isPositiveAndBelow (stemIndex, HostGraph::kNumStemsPerDeck)
        && stemMuted[(size_t) slot][(size_t) stemIndex];
}

bool MainPluginProcessor::isStemSoloed (int deckIndex, int stemIndex) const
{
    // deckIndex is the permanent deck SLOT, exactly like setStem*Dispatched. This
    // used to be read as a channel-list index, so once a channel had been removed
    // or moved, toggling a stem read a different channel's switch.
    const int slot = deckIndex;
    return juce::isPositiveAndBelow (slot, numDecks)
        && juce::isPositiveAndBelow (stemIndex, HostGraph::kNumStemsPerDeck)
        && stemSoloLane[(size_t) slot] == stemIndex;
}

void MainPluginProcessor::setInsertBypassDispatched (int chainIndex, int insertPos, bool bypassed)
{
    stemdeck::events::Scope sc;
    sc.kind    = stemdeck::events::ScopeKind::insert;
    sc.channel = chainIndex;
    eventDispatcher->dispatchParam (sc, stemdeck::events::ParamId::insertBypass,
                                    bypassed ? 1.0 : 0.0, stemdeck::events::GestureFlag::none,
                                    (std::uint32_t) insertPos);
}

void MainPluginProcessor::setChainMixDispatched (int chainIndex, float mix)
{
    stemdeck::events::Scope sc;
    sc.kind = stemdeck::events::ScopeKind::insert;
    sc.channel = chainIndex;
    eventDispatcher->dispatchParam (sc, stemdeck::events::ParamId::chainMix,
                                    juce::jlimit (0.0, 1.0, (double) mix));
}

void MainPluginProcessor::setChainBypassDispatched (int chainIndex, bool bypassed)
{
    stemdeck::events::Scope sc;
    sc.kind = stemdeck::events::ScopeKind::insert;
    sc.channel = chainIndex;
    eventDispatcher->dispatchParam (sc, stemdeck::events::ParamId::chainBypass,
                                    bypassed ? 1.0 : 0.0);
}

void MainPluginProcessor::setInsertParameterDispatched (
    int chainIndex, int insertPos, int fallbackParameterIndex,
    std::uint64_t stableParameterId, float normalizedValue)
{
    stemdeck::events::Scope scope;
    scope.kind = stemdeck::events::ScopeKind::insert;
    scope.channel = chainIndex;
    const auto packed = ((std::uint32_t) juce::jlimit (0, 0xffff, insertPos) << 16)
                      | (std::uint32_t) juce::jlimit (
                            0, 0xffff, fallbackParameterIndex);
    eventDispatcher->dispatchParam (
        scope, stemdeck::events::ParamId::insertParam,
        (double) juce::jlimit (0.0f, 1.0f, normalizedValue),
        stemdeck::events::GestureFlag::none, packed, stableParameterId);
}

void MainPluginProcessor::pollHostedPluginParameterChanges()
{
    for (const auto& snapshot : hostGraph.getParameterSnapshots())
    {
        const auto key = std::make_tuple (
            snapshot.chainIndex, snapshot.insertIndex,
            snapshot.stableParameterId);
        auto [it, inserted] = hostedParameterValues.emplace (
            key, snapshot.normalizedValue);
        if (inserted
            || std::abs (it->second - snapshot.normalizedValue) < 1.0e-6f)
            continue;
        it->second = snapshot.normalizedValue;
        setInsertParameterDispatched (
            snapshot.chainIndex, snapshot.insertIndex,
            snapshot.fallbackParameterIndex, snapshot.stableParameterId,
            snapshot.normalizedValue);
    }
}
