// Master and per-deck recording, plus deck path/playhead/choice accessors.
#include "MainPluginProcessorInternal.h"
#include "PerformanceLogTypes.h"
#include "ChannelNaming.h"
#include <mutex>
#if JUCE_MAC
 #include <pthread/qos.h>
#endif

using namespace stemdeck::processor_detail;

bool MainPluginProcessor::beginMasterRecording (const juce::File& destinationFile)
{
    if (destinationFile.getFullPathName().isEmpty() || isMasterRecording())
        return false;

    const auto micFile = withSuffix (destinationFile, "-mic");
    if (! masterRecorder.beginRecording (destinationFile))
        return false;

    if (! micRecorder.beginRecording (micFile))
    {
        masterRecorder.stopRecording();
        return false;
    }

    deckEmptyAtTakeStart.fill (false);
    for (auto& recorder : deckSourceRecorders) recorder.reset();
    for (auto& recorder : deckPrintedRecorders) recorder.reset();
    lastDeckSourceTargets.fill ({});
    lastDeckPrintedTargets.fill ({});
    sendReturnRecorder.reset();
    if(!sendReturnRecorder.beginRecording(withSuffix(destinationFile,"-send-return")))
    {masterRecorder.stopRecording();micRecorder.stopRecording();return false;}
    lastSendReturnFile=juce::File{};
    capturedSceneLaunches.clear();
    for(auto& touched:sceneTouchedTake)touched.store(false);
    for(auto& routed:midiRoutingPrinted)routed.store(false);
    for(auto& state:capturedMidiInitial)state={};
    for(const auto& channel:channels)if(channel)
    {
        auto& state=capturedMidiInitial[(size_t)channel->slotIndex];
        if(auto* sampler=dynamic_cast<SamplerBody*>(channel->getBody()))state.gain=sampler->getGain();
        if(auto* instrument=dynamic_cast<MidiInstrumentBody*>(channel->getBody()))
        {state.gain=instrument->getGain();state.low=instrument->getLowDb();state.mid=instrument->getMidDb();state.high=instrument->getHighDb();state.filter=instrument->getFilter();}
    }

    for (int i = 0; i < numDecks; ++i)
    {
        std::shared_ptr<Channel> channel;
        for (const auto& candidate : channels)
            if (candidate != nullptr && candidate->slotIndex == i)
            {
                channel = candidate;
                break;
            }
        if (channel == nullptr)
            continue;   // do not write hours of silence for unused pool slots

        const auto suffix = "-deck-" + juce::String::charToString (
            (juce_wchar) ('A' + i));
        const auto sourceFile = withSuffix (destinationFile, suffix + "-source");
        const auto printedFile = withSuffix (destinationFile, suffix);
        const bool needsCleanSource =
            channel->type() == ChannelType::trackDeck;
        // A channel can run over 0 dBFS before the master limiter: float files keep it.
        deckSourceRecorders[(size_t) i].setFloatFile (true);
        deckPrintedRecorders[(size_t) i].setFloatFile (true);
        const bool sourceStarted = ! needsCleanSource
            || deckSourceRecorders[(size_t) i].beginRecording (sourceFile);
        const bool printStarted =
            deckPrintedRecorders[(size_t) i].beginRecording (printedFile);
        if (! sourceStarted || ! printStarted)
        {
            masterRecorder.stopRecording();
            micRecorder.stopRecording();
            sendReturnRecorder.stopRecording();
            for (int j = 0; j <= i; ++j)
            {
                deckSourceRecorders[(size_t) j].stopRecording();
                deckPrintedRecorders[(size_t) j].stopRecording();
            }
            return false;
        }
        // A track channel with nothing loaded: its files go at the stop if it stays silent.
        deckEmptyAtTakeStart[(size_t) i] = needsCleanSource && getDeckPath (i).isEmpty();
        if (needsCleanSource)
            lastDeckSourceTargets[(size_t) i] = sourceFile;
        lastDeckPrintedTargets[(size_t) i] = printedFile;
    }

    // From here to the end of stopMasterRecording the dispatcher is on the take clock.
    rollingClockHeld.store (true, std::memory_order_release);
    rollingBlocksSinceResume.store (0, std::memory_order_relaxed);
    // The gate is still closed: prepare event storage without stopping playback.
    // An idle callback does not touch the per-take MIDI/performance state.
    {
        const juce::ScopedLock callbackBoundary (getCallbackLock());
        recordingSampleCounter.store (0, std::memory_order_relaxed);
        driveLog.begin (currentSampleRate);
        eventDispatcher->setClockSamples (0);
    }
    noteStemChainsAtTakeStart();
    currentTakeNumber.store ((int) apvts.state.getProperty ("takeNumber", 0) + 1,
                             std::memory_order_relaxed);
    apvts.state.setProperty ("takeNumber", currentTakeNumber.load (std::memory_order_relaxed), nullptr);
    eventDispatcher->beginCapture();
    performanceRecorder.begin (destinationFile, currentSampleRate);
    midiCapture.beginTake();   // record what gets played, for later piano-roll editing
    initialisePerformanceCaptureState();
    recordDeckAnalysisVersions();   // each channel's analysis version, for replay
    lastPerformanceEventLogFile = performanceRecorder.getEventLogFile();
    lastArrangementFile = performanceRecorder.getArrangementFile();
    lastIntentStreamFile = destinationFile.getSiblingFile (
        destinationFile.getFileNameWithoutExtension() + "-intent.sdev");
    {
        // Every file and event buffer is ready before capture begins. All audio
        // taps use one snapshot of this gate for the entire next callback.
        const juce::ScopedLock callbackBoundary (getCallbackLock());
        capturedInitialScenePositions.fill(-1);
        for(int slot=0;slot<numMusicalScenes;++slot)
            if(musicalScenes.getState(slot)==SceneLaunchState::playing)
                capturedInitialScenePositions[(size_t)slot]=musicalScenes.positionSeconds(slot);
        // A Session clip already playing when the take starts is a region from
        // sample 0. Read with the callback held, so no fire slips between this
        // snapshot and the gate opening. Logged after the initial play_start /
        // play_stop, so the builder sees Session take the channel over.
        sessionCaptureRead.store (sessionCaptureWrite.load());
        sessionCaptureDropped.store (0);
        clockNotesRead.store (clockNotesWrite.load());
        clockNoted = false;
        for (int slot = 0; slot < numDecks; ++slot)
            if (channelIdForSlot (slot) >= 0 && sessionClips.uiOwned (slot))
            {
                const int scene = sessionClips.uiPlayingScene (slot);
                double period = 0.0;
                if (scene >= 0)
                {
                    const auto clip = getSessionClip (slot, scene);
                    if (clip.loop && getBoolParam ("beatSync") && getBoolParam (deckPrefix (slot) + "Sync"))
                        period = clip.lengthBeats * 60.0 / juce::jlimit (40.0f, 240.0f, getFloatParam ("masterBpm"));
                }
                logPerformanceEvent (0, scene >= 0 ? stemdeck::perflog::clipLaunch : stemdeck::perflog::clipStop, deckNameFor (slot),
                                     "session_clip", sessionCaptureValue (scene, period), getDeckPath (slot),
                                     scene >= 0 ? getSessionClip (slot, scene).name : juce::String());
            }
        recordingSessionActive.store (true, std::memory_order_release);
    }
    startTakeJournal (destinationFile);
    return true;
}

juce::File MainPluginProcessor::stopMasterRecording (bool waitForMasterTail)
{
    // Close all capture taps together, then let an in-flight callback finish
    // before draining writers. Never hold the callback lock during disk flushes.
    recordingSessionActive.store (false, std::memory_order_release);
    int64_t endSample = 0;
    int tailToCome = 0;
    {
        const juce::ScopedLock callbackBoundary (getCallbackLock());
        captureCurrentBlock = false;
        endSample = recordingSampleCounter.load (std::memory_order_relaxed);
        midiCapture.endTake();
        // The master chain and the limiter still hold the last samples of the take
        // (as many as were skipped at its start). The audio thread records them as
        // they come out, so the master file is as long as, and lines up with, the
        // channel files.
        if (masterCaptureOpen && masterRecorder.isRecording())
            tailToCome = juce::jmax (0, masterCaptureDelay - masterCaptureSkip);
        masterTailRemaining.store (tailToCome, std::memory_order_release);
        masterCaptureOpen = false;
    }

    // Wait for that tail only while callbacks run on another thread: a few ms. A
    // test or offline render that drives processBlock from this thread, or a device
    // that has stopped, gets the fallback below instead.
    if (tailToCome > 0 && waitForMasterTail
        && lastCallbackThread.load (std::memory_order_relaxed) != juce::Thread::getCurrentThreadId())
    {
        const auto ticksPerMs = (double) juce::Time::getHighResolutionTicksPerSecond() / 1000.0;
        const auto sinceLast = (double) (juce::Time::getHighResolutionTicks()
                                         - lastCallbackTicks.load (std::memory_order_relaxed)) / ticksPerMs;
        // Callbacks were running a moment ago: wait for them. A busy Mac can hold an
        // audio thread back for well over 100 ms, and the old 130 ms wait then wrote
        // what a master plug-in held as silence (StemDeckMasterAlignment failed under
        // load, 2026-12-17). The tail normally lands in a few ms; the full wait is
        // only spent when the audio really has stalled.
        if (sinceLast < 1000.0)
        {
            const double rate = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;
            const double waitMs = juce::jlimit (1000.0, 2000.0,
                1000.0 * (tailToCome + 4 * juce::jmax (1, preparedBlockSize)) / rate + 100.0);
            const auto until = juce::Time::getMillisecondCounterHiRes() + waitMs;
            while (masterTailRemaining.load (std::memory_order_acquire) > 0
                   && juce::Time::getMillisecondCounterHiRes() < until)
                juce::Thread::sleep (1);
        }
    }

    {
        const juce::ScopedLock callbackBoundary (getCallbackLock());
        const int remaining = masterTailRemaining.load (std::memory_order_acquire);
        lastMasterTailToCome = tailToCome;
        lastMasterTailFallback = masterRecorder.isRecording() ? juce::jmax (0, remaining) : 0;
        if (remaining > 0 && masterRecorder.isRecording())
        {
            // No callback came. Write what would come out with the input silent from
            // here: the limiter's held samples are exact; anything still inside a
            // master-chain plug-in cannot be drawn out without disturbing the live
            // chain, so it is written as silence. With no master plug-ins this is the
            // whole tail, exactly. The audio thread is held off by the lock, so this
            // is the only producer for the recorder right now.
            const int lim = outputLimiter.getLatencySamples();
            juce::AudioBuffer<float> held;
            outputLimiter.renderTail (held, lim, lastLimiterCeilingDb);
            juce::AudioBuffer<float> part (held.getNumChannels(), remaining);
            part.clear();
            for (int k = 0; k < remaining; ++k)
            {
                const int at = masterCaptureSkip + k;
                if (at >= lim) break;
                for (int c = 0; c < part.getNumChannels(); ++c)
                    part.setSample (c, k, held.getSample (c, at));
            }
            masterRecorder.captureBlock (part);
        }
        masterTailRemaining.store (0, std::memory_order_release);
        masterCaptureSkip = 0;
    }
    eventDispatcher->endCapture();
    const auto masterFile = masterRecorder.stopRecording();
    const auto micFile = micRecorder.stopRecording();
    lastSendReturnFile=sendReturnRecorder.stopRecording();
    serviceSceneLaunches();
    drainSessionCaptureLog();
    std::array<juce::File, numDecks> sourceDeckFiles;
    std::array<juce::File, numDecks> printedDeckFiles;
    for (int i = 0; i < numDecks; ++i)
    {
        sourceDeckFiles[(size_t) i] =
            deckSourceRecorders[(size_t) i].stopRecording();
        printedDeckFiles[(size_t) i] =
            deckPrintedRecorders[(size_t) i].stopRecording();
        // Typed input/instrument channels do not have the deck's pre-fader source
        // tap. Their per-channel print is still the editable aligned lane.
        if (sourceDeckFiles[(size_t) i].getFullPathName().isEmpty())
            sourceDeckFiles[(size_t) i] = printedDeckFiles[(size_t) i];
        if(sceneTouchedTake[(size_t)i].load())sourceDeckFiles[(size_t)i]=printedDeckFiles[(size_t)i];
        // A channel that had no track at the start and gave not one non-zero sample
        // keeps no files: they were 10 MB a minute of zeros each (2026-12-19). A song
        // loaded onto it mid-take makes sound, so its files stay.
        if (deckEmptyAtTakeStart[(size_t) i] && ! deckSourceRecorders[(size_t) i].heardSound()
            && ! deckPrintedRecorders[(size_t) i].heardSound())
        {
            sourceDeckFiles[(size_t) i].deleteFile();
            printedDeckFiles[(size_t) i].deleteFile();
            sourceDeckFiles[(size_t) i] = printedDeckFiles[(size_t) i] = juce::File();
        }
    }
    for (int i = 0; i < numDecks; ++i)
    {
        lastDeckSourceTargets[(size_t) i] = sourceDeckFiles[(size_t) i];
        lastDeckPrintedTargets[(size_t) i] = printedDeckFiles[(size_t) i];
    }
    std::array<juce::String, numDecks> channelNames;
    std::array<juce::String, numDecks> channelTypes;
    std::array<juce::int64, numDecks> channelIds;
    channelIds.fill (-1);
    for (const auto& channel : channels)
        if (channel != nullptr
            && juce::isPositiveAndBelow (channel->slotIndex, numDecks))
        {
            const auto slot = (size_t) channel->slotIndex;
            channelNames[slot] = channel->name;
            channelTypes[slot] = channelTypeId (channel->type());
            channelIds[slot] = channel->id;
        }
    {
        stemdeck::events::Header header;
        header.sampleRate = currentSampleRate;
        header.createdUtc = juce::Time::currentTimeMillis();
        header.blockSize = (std::uint32_t) juce::jmax (1, preparedBlockSize);
        header.reserved |= stemdeck::events::kFlagSoundingClock;
        header.reserved |= syncRuleFlags();
        stemdeck::events::Writer::write (lastIntentStreamFile, header, eventDispatcher->takeRecorded());
    }
    lastArrangementFile = performanceRecorder.finishAndWrite (
        endSample, masterFile, micFile, sourceDeckFiles,
        printedDeckFiles, channelNames, channelTypes, channelIds);
    lastPerformanceEventLogFile = performanceRecorder.getEventLogFile();
    // Persist launch result separately from button intent: these are the actual
    // sample-clock boundaries, and immutable media IDs/edits used by this take.
    auto arrangement=juce::JSON::parse(lastArrangementFile);
    if(auto* object=arrangement.getDynamicObject())
    {
        // Control moves the take could not keep (queue full): the replay will not
        // match what was heard if this is above zero.
        object->setProperty("droppedControlEvents",getDroppedCaptureEventCount());
        juce::Array<juce::var> launches;
        for(const auto& launch:capturedSceneLaunches)
        {
            auto item=std::make_unique<juce::DynamicObject>();item->setProperty("slot",launch.slot);
            item->setProperty("sample",launch.atSample);item->setProperty("beat",launch.beat);
            item->setProperty("sceneId",getMusicalSceneDefinition(launch.slot).getProperty("id"));
            launches.add(juce::var(item.release()));
        }
        object->setProperty("sceneLaunches",launches);
        juce::Array<juce::var> initialScenes;
        for(int slot=0;slot<numMusicalScenes;++slot)if(capturedInitialScenePositions[(size_t)slot]>=0)
        {
            auto item=std::make_unique<juce::DynamicObject>();item->setProperty("slot",slot);
            item->setProperty("positionSeconds",capturedInitialScenePositions[(size_t)slot]);
            item->setProperty("sceneId",getMusicalSceneDefinition(slot).getProperty("id"));initialScenes.add(juce::var(item.release()));
        }
        object->setProperty("sceneInitialState",initialScenes);
        object->setProperty("sceneDefinitionsXml",apvts.state.getChildWithName("MUSICAL_SCENES").toXmlString());
        object->setProperty("sendReturnFile",lastSendReturnFile.getFullPathName());
        object->setProperty("sendReturnCaptureStage","post_fx_pre_master");
        if(auto* lanes=object->getProperty("lanes").getArray())
            for(auto& lane:*lanes)
                if(auto* data=lane.getDynamicObject())
                {
                    if(data->getProperty("channelType").toString()=="sampler")data->setProperty("captureStage","post_fx");
                    const int slot=(int)data->getProperty("slotIndex");
                    if(data->hasProperty("slotIndex")&&juce::isPositiveAndBelow(slot,numDecks)&&sceneTouchedTake[(size_t)slot].load())
                    {
                        data->setProperty("captureStage","post_fx");data->setProperty("scenePrinted",true);
                        // The old deck's play/stop regions do not describe scene
                        // audio. Use the aligned print as one editable take lane.
                        auto clip=std::make_unique<juce::DynamicObject>();
                        clip->setProperty("startSeconds",0.0);clip->setProperty("endSeconds",(double)endSample/currentSampleRate);
                        clip->setProperty("source",printedDeckFiles[(size_t)slot].getFullPathName());
                        juce::Array<juce::var> clips;clips.add(juce::var(clip.release()));data->setProperty("clips",clips);
                    }
                }
        lastArrangementFile.replaceWithText(juce::JSON::toString(arrangement,true));
    }
    bool includeUnscoped=true;
    for(const auto& channel:channels)
        if(channel&&!sceneTouchedTake[(size_t)channel->slotIndex].load()
           &&(channel->type()==ChannelType::midiInstrument||channel->type()==ChannelType::sampler))
        {
            auto* sampler=dynamic_cast<SamplerBody*>(channel->getBody());
            midiCapture.appendToArrangement(lastArrangementFile,currentSampleRate,getFloatParam("masterBpm"),endSample,
                channel->slotIndex,sampler?juce::File(sampler->getPath()):juce::File{},sampler?sampler->getRootNote():60,
                sampler?sampler->isOneShot():false,includeUnscoped);
            includeUnscoped=false;
        }
    auto captured=juce::JSON::parse(lastArrangementFile);
    if(auto* captures=captured.getProperty("midiCapture",{}).getArray())
    {
        const auto events=eventDispatcher->takeRecorded();
        for(auto& entry:*captures)if(auto* data=entry.getDynamicObject())
        {
            const int slot=(int)data->getProperty("slotIndex");if(!juce::isPositiveAndBelow(slot,kMaxChannels))continue;
            const auto& initial=capturedMidiInitial[(size_t)slot];
            data->setProperty("usePrintedAudio",midiRoutingPrinted[(size_t)slot].load());
            data->setProperty("gain",initial.gain);data->setProperty("lowDb",initial.low);data->setProperty("midDb",initial.mid);
            data->setProperty("highDb",initial.high);data->setProperty("filterControl",initial.filter);
            using P=stemdeck::events::ParamId;
            const std::array<P,5> ids{P::instGain,P::eqLow,P::eqMid,P::eqHigh,P::filter};
            const std::array<const char*,5> keys{"gainAutomation","lowAutomation","midAutomation","highAutomation","filterAutomation"};
            const std::array<float,5> first{initial.gain,initial.low,initial.mid,initial.high,(1.f-2.f*initial.filter)};
            for(size_t kind=0;kind<ids.size();++kind)
            {
                juce::Array<juce::var> points;
                auto append=[&](double t,float value){auto point=std::make_unique<juce::DynamicObject>();point->setProperty("timeSeconds",t);point->setProperty("value",value);points.add(juce::var(point.release()));};
                append(0,first[kind]);
                for(const auto& e:events)if(e.type==stemdeck::events::EventType::param&&e.scope.channel==channelIdForSlot(slot)&&e.param.id==ids[kind])
                    append((double)e.atSample/currentSampleRate,(float)e.param.value);
                data->setProperty(keys[kind],points);
            }
        }
        lastArrangementFile.replaceWithText(juce::JSON::toString(captured,true));
    }
    if(midiCapture.getNumEvents()>0)
        midiCapture.exportMidi(masterFile.getSiblingFile(masterFile.getFileNameWithoutExtension()+"-performance.mid"),
                               currentSampleRate,getFloatParam("masterBpm"),endSample);
    startStemPrint (driveLog.finish(), endSample);
    endTakeJournal();   // the take is complete on disk: no crash journal needed
    // The take's stream is written: rolling capture may run its own clock again. It
    // holds nothing until its next state copy (serviceRollingCapture).
    rollingBlocksSinceResume.store (0, std::memory_order_relaxed);
    rollingClockHeld.store (false, std::memory_order_release);
    return masterFile;
}

// ── Rolling capture (always-on capture, slice 2b) ────────────────────────────
void MainPluginProcessor::setRollingCaptureEnabled (bool shouldRoll)
{
    rollingCaptureEnabled.store (shouldRoll, std::memory_order_release);
    lastRollingKeyframe = -1;
    rollingBlocksSinceResume.store (0, std::memory_order_relaxed);
    if (eventDispatcher == nullptr) return;
    if (shouldRoll)
        eventDispatcher->beginRolling ((std::int64_t) (kRollingHorizonSeconds * juce::jmax (1.0, currentSampleRate)));
    else
        eventDispatcher->endRolling();
}

double MainPluginProcessor::getRollingSecondsAvailable() const
{
    if (eventDispatcher == nullptr || ! isRollingCaptureEnabled() || currentSampleRate <= 0.0) return 0.0;
    return (double) eventDispatcher->rollingAvailableSamples() / currentSampleRate;
}

void MainPluginProcessor::serviceRollingCapture()
{
    if (eventDispatcher == nullptr || ! isRollingCaptureEnabled()) return;
    if (isMasterRecording() || isIntentCaptureActive() || rollingClockHeld.load (std::memory_order_acquire))
    {
        lastRollingKeyframe = -1;   // the take cleared the window: start again after it
        return;
    }
    // No block has run on the rolling clock since it resumed: the dispatcher still
    // shows the take clock, and a state copy stamped with it would be on the wrong one.
    if (rollingBlocksSinceResume.load (std::memory_order_relaxed) == 0) return;
    const auto now = rollingSampleCounter.load (std::memory_order_relaxed);
    const auto every = (std::int64_t) (kRollingKeyframeSeconds * juce::jmax (1.0, currentSampleRate));
    if (lastRollingKeyframe >= 0 && now - lastRollingKeyframe < every) return;
    // State first, clock second: a move made in between is then in both the state and
    // the events after it, which is harmless; the other order could lose it.
    auto state = rollingStateNow();
    eventDispatcher->addRollingKeyframe (eventDispatcher->getSoundingSamples(), std::move (state));
    lastRollingKeyframe = now;
}

std::vector<stemdeck::events::Event> MainPluginProcessor::rollingStateNow()
{
    using namespace stemdeck::events;
    std::vector<Event> state;
    if (rollingParams.empty())
        for (auto* parameter : getParameters())
            if (auto* withId = dynamic_cast<juce::AudioProcessorParameterWithID*> (parameter))
                if (auto* raw = apvts.getRawParameterValue (withId->paramID))
                    rollingParams.push_back ({ withId->paramID, raw });
    state.reserve (rollingParams.size() + 64);
    auto param = [&state] (Scope scope, ParamId id, double value, std::uint32_t index = 0)
    {
        Event e;
        e.type = EventType::param;
        e.scope = scope;
        e.param.id = id;
        e.param.value = value;
        e.param.index = index;
        state.push_back (e);
    };
    // Mapped afresh each time: a deck parameter's scope is its channel's id, and
    // channels come and go.
    for (const auto& p : rollingParams)
        if (const auto m = mapApvtsId (p.id); m.valid)
            param (m.scope, m.id, (double) p.raw->load (std::memory_order_relaxed), m.index);

    for (const auto& channel : channels)
    {
        if (channel == nullptr) continue;
        param (channelScope (channel->id), ParamId::channelMute, channel->isMuted() ? 1.0 : 0.0);
        param (channelScope (channel->id), ParamId::channelSolo, channel->isSoloed() ? 1.0 : 0.0);
    }
    for (int deck = 0; deck < numDecks; ++deck)
    {
        const auto channel = channelIdForSlot (deck);
        if (channel < 0) continue;
        for (int stem = 0; stem < HostGraph::kNumStemsPerDeck; ++stem)
        {
            param (stemScope (channel, stem), ParamId::stemMute, isStemMuted (deck, stem) ? 1.0 : 0.0);
            if (isStemSoloed (deck, stem)) param (stemScope (channel, stem), ParamId::stemSolo, 1.0);
        }
        const auto audio = deckAt (deck).getLoadedAudio();
        if (audio == nullptr || audio->path.isEmpty()) continue;
        // What it plays, as a take's stream says it (recordDeckAnalysisVersions). The
        // hash reads the file once per song and is kept.
        auto known = rollingHashes.find (audio->path);
        if (known == rollingHashes.end())
            known = rollingHashes.emplace (audio->path, AnalysisCache::hashFile64 (juce::File (audio->path))).first;
        Event load;
        load.type = EventType::trackLoad;
        load.scope = channelScope (channel);
        load.trackLoad.stemLane = StemLane::none;
        load.trackLoad.contentHash = known->second;
        load.trackLoad.analysisVersion = getDeckAnalysis (deck).analysisVersion;
        state.push_back (load);
        param (channelScope (channel), ParamId::stemTier, (double) getDeckStemTier (deck));
        // Where it is in the song, as seekDeckSeconds would say it.
        Event seek;
        seek.type = EventType::transport;
        seek.scope = channelScope (channel);
        seek.transport.action = TransportAction::seek;
        seek.transport.positionBeats = juce::jmax (0.0, getDeckPlayheadSeconds (deck))
            * juce::jmax (1.0f, getFloatParam (deckIds[(size_t) deck].bpm)) / 60.0;
        state.push_back (seek);
    }
    return state;
}

MainPluginProcessor::RollingTake MainPluginProcessor::cutRollingCapture (double seconds)
{
    RollingTake take;
    if (eventDispatcher == nullptr || ! isRollingCaptureEnabled() || currentSampleRate <= 0.0 || seconds <= 0.0) return take;
    auto cut = eventDispatcher->cutRolling ((std::int64_t) (seconds * currentSampleRate));
    if (! cut.valid) return take;
    take.valid = true;
    take.sampleRate = currentSampleRate;
    take.lengthSamples = cut.lengthSamples;
    take.stateEvents = cut.state.size();
    take.events = std::move (cut.state);
    for (auto& e : take.events) e.atSample = 0;
    take.events.insert (take.events.end(), cut.events.begin(), cut.events.end());
    // One stream, numbered in its own order: the state at sample 0, then the moves.
    for (std::size_t i = 0; i < take.events.size(); ++i) take.events[i].seq = (std::uint32_t) i;
    return take;
}

bool MainPluginProcessor::writeRollingIntentStream (const juce::File& file, double seconds)
{
    const auto take = cutRollingCapture (seconds);
    if (! take.valid) return false;
    stemdeck::events::Header header;
    header.sampleRate = take.sampleRate;
    header.createdUtc = juce::Time::currentTimeMillis();
    header.blockSize = (std::uint32_t) juce::jmax (1, preparedBlockSize);
    header.reserved |= stemdeck::events::kFlagSoundingClock;
    header.reserved |= syncRuleFlags();
    return stemdeck::events::Writer::write (file, header, take.events);
}

// ── Crash journal (TakeJournal.h) ─────────────────────────────────────────────
namespace
{
struct TakeJournalTicker final : juce::Timer
{
    std::function<void()> tick;
    void timerCallback() override { if (tick) tick(); }
};
} // namespace

void MainPluginProcessor::startTakeJournal (const juce::File& take)
{
    namespace tj = stemdeck::takejournal;
    takeJournal = {};
    takeJournal.master = take;
    takeJournal.mic = micRecorder.getTargetFile();
    takeJournal.sendReturn = sendReturnRecorder.getTargetFile();
    for (int i = 0; i < juce::jmin ((int) numDecks, tj::kChannels); ++i)
    {
        takeJournal.source[(size_t) i] = lastDeckSourceTargets[(size_t) i];
        takeJournal.printed[(size_t) i] = lastDeckPrintedTargets[(size_t) i];
        takeJournal.ids[(size_t) i] = -1;
    }
    for (const auto& channel : channels)
        if (channel != nullptr && juce::isPositiveAndBelow (channel->slotIndex, tj::kChannels))
        {
            const auto slot = (size_t) channel->slotIndex;
            takeJournal.names[slot] = channel->name;
            takeJournal.types[slot] = channelTypeId (channel->type());
            takeJournal.ids[slot] = channel->id;
        }
    takeJournal.sampleRate = currentSampleRate;
    takeJournal.blockSize = juce::jmax (1, preparedBlockSize);
    takeJournal.startedUtc = juce::Time::currentTimeMillis();
    takeJournal.streamHeader.sampleRate = currentSampleRate;
    takeJournal.streamHeader.createdUtc = takeJournal.startedUtc;
    takeJournal.streamHeader.blockSize = (std::uint32_t) takeJournal.blockSize;
    takeJournal.streamHeader.reserved |= stemdeck::events::kFlagSoundingClock;
    if (landsOnGrid()) takeJournal.streamHeader.reserved |= stemdeck::events::kFlagLandsOnGrid;
    takeJournalStreamFrom = takeJournalEventsFrom = 0;
    tj::eventsFile (take).deleteFile();
    tj::beginStream (take, takeJournal.streamHeader);
    tj::writeInfo (take, takeJournal);
    auto ticker = std::make_unique<TakeJournalTicker>();
    ticker->tick = [this] { checkpointTakeJournal(); };
    ticker->startTimer (1000);
    takeJournalTimer = std::move (ticker);
}

void MainPluginProcessor::checkpointTakeJournal()
{
    namespace tj = stemdeck::takejournal;
    if (takeJournalTimer == nullptr || ! isMasterRecording()) return;
    const auto take = takeJournal.master;
    // Samples the recorders had been handed; the files hold up to that, less what
    // their disk thread has not written yet.
    const auto captured = recordingSampleCounter.load (std::memory_order_relaxed);
    const auto sounding = eventDispatcher->getSoundingSamples();
    std::vector<stemdeck::events::Event> moves;
    bool allResolved = false;
    takeJournalStreamFrom = eventDispatcher->copyResolvedFrom (takeJournalStreamFrom, moves, allResolved,
                                                               sounding - (juce::int64) (2.0 * currentSampleRate));
    std::vector<PerformanceEvent> log;
    takeJournalEventsFrom = performanceRecorder.copyEventsFrom (takeJournalEventsFrom, log);
    tj::appendStream (take, moves);
    tj::appendEvents (take, log);
    takeJournal.capturedSamples = captured;
    // Every move stamped before the block that is playing now is in the stream, unless
    // one still waits for its block (then the mark stays where it was).
    if (allResolved)
        takeJournal.coveredSamples = juce::jmax (takeJournal.coveredSamples,
                                                 sounding - (juce::int64) juce::jmax (1, preparedBlockSize));
    tj::writeInfo (take, takeJournal);
}

void MainPluginProcessor::endTakeJournal()
{
    takeJournalTimer.reset();
    if (takeJournal.master.getFullPathName().isNotEmpty())
        stemdeck::takejournal::remove (takeJournal.master);
    takeJournal = {};
}

int MainPluginProcessor::getDroppedBufferCount() const noexcept
{
    return getAudioDeadlineMissCount() + getRecorderDroppedBlockCount();
}

int MainPluginProcessor::getRecorderDroppedBlockCount() const noexcept
{
    int total = masterRecorder.getDroppedBlockCount()
              + micRecorder.getDroppedBlockCount()+sendReturnRecorder.getDroppedBlockCount();
    for (const auto& recorder : deckSourceRecorders)
        total += recorder.getDroppedBlockCount();
    for (const auto& recorder : deckPrintedRecorders)
        total += recorder.getDroppedBlockCount();
    return total;
}

juce::File MainPluginProcessor::getLastDeckRecordingFile (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};
    return lastDeckSourceTargets[(size_t) deckIndex];
}

juce::File MainPluginProcessor::getLastDeckPrintedRecordingFile (
    int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};
    return lastDeckPrintedTargets[(size_t) deckIndex];
}

juce::String MainPluginProcessor::getDeckPath (int deckIndex) const
{
    return juce::isPositiveAndBelow (deckIndex, numDecks) ? deckAt (deckIndex).getPath() : juce::String{};
}

juce::String MainPluginProcessor::getDeckStemPath (int deckIndex, int stemLaneIndex) const
{
    return juce::isPositiveAndBelow (deckIndex, numDecks) && juce::isPositiveAndBelow (stemLaneIndex, DeckPlayer::numStemLanes)
        ? deckAt (deckIndex).getStemPath (stemLaneIndex)
        : juce::String{};
}

double MainPluginProcessor::getDeckPlayheadSeconds (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return 0.0;
    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr || audio->sourceSampleRate <= 0.0)
        return 0.0;
    return deckAt (deckIndex).getPlayheadReferenceSamples() / audio->sourceSampleRate;
}

double MainPluginProcessor::getDeckTotalSeconds (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return 0.0;
    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr || audio->sourceSampleRate <= 0.0)
        return 0.0;
    return (double) audio->numSourceSamples() / audio->sourceSampleRate;
}

juce::StringArray MainPluginProcessor::getStemLaneLabels() const
{
    juce::StringArray labels;
    for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
        labels.add (DeckPlayer::stemLaneLabel (lane));
    return labels;
}

juce::StringArray MainPluginProcessor::getKeyTargetChoices() const
{
    return keyTargetChoices();
}

juce::StringArray MainPluginProcessor::getTempoInterpretationChoices() const
{
    return BeatSyncEngine::tempoInterpretationChoices();
}

juce::StringArray MainPluginProcessor::getSyncModeChoices() const
{
    return BeatSyncEngine::syncModeChoices();
}

// ── Stem prints (StemPrint.h) ────────────────────────────────────────────────
namespace
{
// A print yields to a performance, and runs at full speed when nothing is playing: the
// user is then waiting for the take's stems. macOS keeps utility work off the fast cores
// on a busy machine. Print workers only; each sets its own thread.
void setPrintUrgency (bool performing) noexcept
{
   #if JUCE_MAC
    static thread_local int current = -1;
    if (current == (int) performing) return;
    current = (int) performing;
    pthread_set_qos_class_self_np (performing ? QOS_CLASS_UTILITY : QOS_CLASS_USER_INITIATED, 0);
   #else
    juce::ignoreUnused (performing);
   #endif
}
}

struct MainPluginProcessor::StemPrintRun
{
    juce::File master;
    std::vector<stemdeck::stemprint::Channel> channels;
    std::vector<stemdeck::stemprint::RenderSpec> specs;     // one per channel
    std::vector<std::array<stemdeck::stemprint::DriveLog::StemChain, stemdeck::stemprint::kStems>> chains;   // one per channel
    std::vector<std::atomic<float>> progress;               // one per file
    std::atomic<int> remaining { 0 };
    std::atomic<bool> cancelled { false }, failed { false }, waiting { false };
    std::mutex resolveMutex; bool resolved = false;
    juce::String why;                                       // first failure, under resolveMutex
    StemPrintStatus status;                                 // message thread
};

void MainPluginProcessor::cancelStemPrints()
{
    for (auto& run : stemPrintRuns) run->cancelled.store (true);
    if (stemPrintPool != nullptr) stemPrintPool->removeAllJobs (true, -1);
    stemPrintRuns.clear();
}

// The chains on the stems as the take begins: a print starts its own copy from here.
// Outside the callback lock, because reading a plug-in's state runs its code.
void MainPluginProcessor::noteStemChainsAtTakeStart()
{
    namespace sp = stemdeck::stemprint;
    for (int deck = 0; deck < HostGraph::kNumDecks && deck < sp::DriveLog::kDecks; ++deck)
        for (int stem = 0; stem < sp::kStems; ++stem)
            driveLog.noteChainAtStart (deck, stem, hostGraph.capturePrintChain (HostGraph::stemChain (deck, sp::hostStemIndex (stem))));
    // The stem tier each channel plays: a fast-tier take is printed from the fast tier.
    for (int deck = 0; deck < numDecks && deck < sp::DriveLog::kDecks; ++deck)
        driveLog.noteStemTier (deck, getDeckStemTier (deck), getDeckPath (deck));
}

// Message thread (applyEvent). The live chain takes the change at its next block,
// which starts at the current take sample, so that is where the print applies it.
void MainPluginProcessor::noteStemInsertMove (int chainIndex, const stemdeck::events::Event& e)
{
    namespace sp = stemdeck::stemprint;
    using stemdeck::events::ParamId;
    const auto chain = (HostGraph::Chain) chainIndex;
    if (! HostGraph::isStemChain (chain)) return;
    const int local = chainIndex - (int) HostGraph::Chain::stemFirst;
    const int deck = local / HostGraph::kNumStemsPerDeck, hostStem = local % HostGraph::kNumStemsPerDeck;
    int stem = -1;
    for (int s = 0; s < sp::kStems; ++s) if (sp::hostStemIndex (s) == hostStem) stem = s;
    sp::InsertMove move;
    // Where it first sounds: the next block (between blocks the two clocks agree).
    move.sample = eventDispatcher->getSoundingSamples();
    move.value = (float) e.param.value;
    switch (e.param.id)
    {
        case ParamId::insertParam:
            move.kind = sp::InsertMove::Kind::parameter;
            move.insert = (int) ((e.param.index >> 16) & 0xffffu);
            move.fallbackParameter = (int) (e.param.index & 0xffffu);
            move.stableId = e.param.stableId;
            break;
        case ParamId::insertBypass: move.kind = sp::InsertMove::Kind::insertBypass; move.insert = (int) e.param.index; break;
        case ParamId::chainMix:     move.kind = sp::InsertMove::Kind::chainMix; break;
        case ParamId::chainBypass:  move.kind = sp::InsertMove::Kind::chainBypass; break;
        default: return;
    }
    driveLog.noteInsert (deck, stem, move);
}

void MainPluginProcessor::startStemPrint (stemdeck::stemprint::DriveLog::Take take, juce::int64 length)
{
    namespace sp = stemdeck::stemprint;
    if (! stemPrintingEnabled) return;
    auto run = std::make_shared<StemPrintRun>();
    run->master = getMasterRecordingTarget();
    // A later take queues behind an earlier one; neither loses its stems.
    if (! take.complete)
    {
        // Printing from a log with holes would place audio at the wrong time.
        stemPrintRuns.push_back (run);
        run->status.state = StemPrintState::failed;
        run->status.message = "This take is too dense to split into stems. The channel recordings are complete.";
        return;
    }
    const auto base = run->master.getSiblingFile (run->master.getFileNameWithoutExtension());
    for (int slot = 0; slot < numDecks && slot < sp::DriveLog::kDecks; ++slot)
    {
        auto& drive = take.decks[(size_t) slot];
        // A musical scene played through this channel: the deck was not the source.
        if (drive.empty() || sceneTouchedTake[(size_t) slot].load()) continue;
        sp::Channel c;
        c.slot = slot;
        c.letter = juce::String::charToString ((juce_wchar) ('A' + slot));
        c.regions = sp::regionsFor (drive, take.tracks, currentSampleRate, length);
        if (c.regions.empty()) continue;
        if (const auto channel = sp::channelTakeFor (drive, c.regions, lastDeckSourceTargets[(size_t) slot], currentSampleRate, length))
            for (auto& region : c.regions) region.channel = channel;
        static const char* names[] { "vocals", "drums", "bass", "other" };
        for (int stem = 0; stem < sp::kStems; ++stem)
            c.files[(size_t) stem] = base.getSiblingFile (base.getFileName() + "-deck-" + c.letter + "-" + names[stem] + ".flac");
        sp::RenderSpec spec;
        spec.sampleRate = currentSampleRate;
        spec.length = length;
        bool hostedLive = false;
        for (const auto& r : drive)
        {
            hostedLive = hostedLive || (r.play && r.stemPlugins);
            if (const auto it = take.tracks.find (r.track); it != take.tracks.end())
                spec.tracks[r.track].original = juce::File (it->second);
        }
        // Stems the performer loaded by hand live outside the cache; note them now,
        // on the message thread, while they are still on the deck.
        for (auto& [id, files] : spec.tracks)
            if (files.original.getFullPathName() == getDeckPath (slot))
            {
                bool all = true;
                for (int stem = 0; stem < sp::kStems; ++stem)
                {
                    files.stems[(size_t) stem] = juce::File (getDeckStemPath (slot, sp::kPlayerLane[(size_t) stem]));
                    all = all && files.stems[(size_t) stem].existsAsFile();
                }
                files.separated = all;
            }
        // A song the take played on the fast tier is printed from the fast tier. The tier
        // is the one at take start (neural windows are held to the end); a song loaded
        // during the take takes the tier the channel has now.
        for (auto& [id, files] : spec.tracks)
        {
            const auto path = files.original.getFullPathName();
            const int tier = path == take.tierPath[(size_t) slot] ? take.tierAtStart[(size_t) slot]
                           : path == getDeckPath (slot)            ? getDeckStemTier (slot) : stemTierFull;
            if (tier == stemTierFast)
            {
                files.fastTier = true;
                files.separated = false;
                c.fastTier = true;
                c.separated = false;
            }
        }
        // Hosted plug-ins on the stems: each print gets its own copy of the chain.
        for (int stem = 0; stem < sp::kStems && slot < HostGraph::kNumDecks; ++stem)
        {
            const auto atEnd = hostGraph.capturePrintChain (HostGraph::stemChain (slot, sp::hostStemIndex (stem)));
            const auto& chain = take.chains[(size_t) slot][(size_t) stem];
            const auto why = sp::prepareInserts (hostGraph, chain, atEnd, currentSampleRate, spec.inserts[(size_t) stem]);
            c.pluginsPrinted[(size_t) stem] = spec.inserts[(size_t) stem].chain != nullptr;
            c.pluginsLeftOut[(size_t) stem] = why;
            c.stemPluginsUsed = c.stemPluginsUsed || why.isNotEmpty();
        }
        // Played through a stem plug-in that was gone again by the end: nothing to copy.
        if (hostedLive && std::none_of (c.pluginsPrinted.begin(), c.pluginsPrinted.end(), [] (bool b) { return b; }))
            c.stemPluginsUsed = true;
        spec.drive = std::move (drive);
        run->chains.push_back (take.chains[(size_t) slot]);
        run->channels.push_back (std::move (c));
        run->specs.push_back (std::move (spec));
    }
    if (run->channels.empty()) return;

    const int files = (int) run->channels.size() * sp::kStems;
    run->progress = std::vector<std::atomic<float>> ((size_t) files);
    run->remaining.store (files);
    stemPrintRuns.push_back (run);
    run->status.state = StemPrintState::printing;
    if (stemPrintPool == nullptr)
        stemPrintPool = std::make_unique<juce::ThreadPool> (juce::ThreadPoolOptions{}.withThreadName ("Songboard stem print")
            .withNumberOfThreads (juce::jlimit (1, 4, juce::SystemStats::getNumCpus() / 3))
            .withDesiredThreadPriority (juce::Thread::Priority::low));

    for (int i = 0; i < files; ++i)
        stemPrintPool->addJob (std::function<void()> ([this, run, i, alive = aliveFlag]
        {
            const auto cancelled = [run, alive] { return run->cancelled.load() || run->failed.load() || ! alive->load(); };
            resolveStemFiles (*run, cancelled);
            const auto channel = (size_t) (i / sp::kStems);
            const int stem = i % sp::kStems;
            // One stem that cannot be written costs the take all of them, so a read or
            // write that failed gets a second try. Not with a hosted chain: its state has
            // already moved on from the take's start.
            const bool retry = run->specs[channel].inserts[(size_t) stem].chain == nullptr;
            juce::String why;
            for (int attempt = 0; attempt < (retry ? 2 : 1) && ! cancelled(); ++attempt)
            {
                if (attempt > 0) juce::Thread::sleep (500);
                if (sp::renderStem (run->specs[channel], stem, run->channels[channel].files[(size_t) stem], cancelled,
                                    [this, run, i] (float p)
                                    {
                                        run->progress[(size_t) i].store (p, std::memory_order_relaxed);
                                        setPrintUrgency (isPerforming());
                                    }, &why))
                { why.clear(); break; }
                if (why.isEmpty()) why = "unexpected error";   // or a cancel, ignored below
            }
            if (why.isNotEmpty() && ! cancelled())
            {
                const std::lock_guard<std::mutex> lock (run->resolveMutex);
                if (run->why.isEmpty()) run->why = why;
                run->failed.store (true);
            }
            if (run->remaining.fetch_sub (1) != 1) return;
            juce::MessageManager::callAsync ([this, run, alive]
            {
                if (! alive->load() || run->cancelled.load()) return;
                finishStemPrint (*run);
            });
        }));
}

void MainPluginProcessor::resolveStemFiles (StemPrintRun& run, const std::function<bool()>& cancelled)
{
    namespace sp = stemdeck::stemprint;
    const std::lock_guard<std::mutex> lock (run.resolveMutex);
    if (run.resolved) return;
    run.resolved = true;
    for (size_t i = 0; i < run.specs.size(); ++i)
        for (auto& [id, files] : run.specs[i].tracks)
        {
            // A separation already under way is worth a short wait: it is a far better
            // stem than the quick split the performance may have used.
            for (int tries = 0; ! files.separated && ! files.fastTier && tries < 600 && ! cancelled(); ++tries)
            {
                const auto cached = stemProvider.inspectCache (files.original);
                if (cached.allCoreStemsReady)
                {
                    for (int stem = 0; stem < sp::kStems; ++stem)
                        files.stems[(size_t) stem] = cached.stems[(size_t) sp::kPlayerLane[(size_t) stem]].file;
                    files.separated = true;
                    break;
                }
                const auto status = stemProvider.getStatusForSource (files.original);
                if (! status.jobRunning && ! status.jobQueued) break;
                run.waiting.store (true);
                juce::Thread::sleep (500);
            }
            // A cache that lost or cut a stem since: print the quick split rather than nothing.
            if (files.separated && ! sp::stemsReadable (files)) files.separated = false;
            run.channels[i].separated = run.channels[i].separated && files.separated;
        }
    run.waiting.store (false);
}

void MainPluginProcessor::finishStemPrint (StemPrintRun& run)
{
    namespace sp = stemdeck::stemprint;
    if (! run.failed.load())
    {
        // What each channel was told, kept beside the take: a tempo re-export renders
        // the channel again from its source at the new tempo (sp::Redrive).
        const auto base = run.master.getSiblingFile (run.master.getFileNameWithoutExtension());
        for (size_t i = 0; i < run.channels.size() && i < run.specs.size(); ++i)
        {
            auto& c = run.channels[i];
            auto redrive = std::make_shared<sp::Redrive>();
            redrive->drive = run.specs[i].drive;
            redrive->tracks = run.specs[i].tracks;
            redrive->sampleRate = run.specs[i].sampleRate;
            redrive->length = run.specs[i].length;
            if (i < run.chains.size()) redrive->chains = run.chains[i];
            redrive->chainPrinted = c.pluginsPrinted;
            const auto file = base.getSiblingFile (base.getFileName() + "-deck-" + c.letter + ".drive.json");
            const bool saved = sp::saveRedrive (*redrive, file);
            std::shared_ptr<const sp::ChannelTake> updated;
            for (auto& region : c.regions)
            {
                if (region.channel == nullptr) continue;
                if (updated == nullptr)
                {
                    auto copy = std::make_shared<sp::ChannelTake> (*region.channel);
                    copy->redrive = redrive;
                    if (saved) copy->redriveFile = file.getFullPathName();
                    updated = std::move (copy);
                }
                region.channel = updated;
            }
        }
    }
    run.specs.clear();
    run.chains.clear();
    if (! run.failed.load()) { run.status.state = StemPrintState::ready; return; }
    for (const auto& c : run.channels) for (const auto& f : c.files) f.deleteFile();
    run.status.state = StemPrintState::failed;
    run.status.message = "Could not split this take into stems: " + run.why + ".";
    logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed), "stem_print", {}, {}, "failed",
                         run.master.getFullPathName(), run.why);
}

const MainPluginProcessor::StemPrintStatus* MainPluginProcessor::getStemPrintStatus (const juce::File& master) const
{
    for (const auto& run : stemPrintRuns)
        if (run->master == master)
        {
            float sum = 0.0f;
            for (const auto& p : run->progress) sum += p.load (std::memory_order_relaxed);
            run->status.progress = run->progress.empty() ? 0.0f : sum / (float) run->progress.size();
            run->status.waitingForSeparation = run->waiting.load();
            return &run->status;
        }
    return nullptr;
}

const std::vector<stemdeck::stemprint::Channel>* MainPluginProcessor::getStemPrints (const juce::File& master) const
{
    for (const auto& run : stemPrintRuns)
        if (run->master == master && run->status.state == StemPrintState::ready) return &run->channels;
    return nullptr;
}
