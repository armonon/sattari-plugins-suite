// Plugin hosting, state save/restore, performance scenes and capture state, musical scenes.
#include "MainPluginProcessorInternal.h"
#include "PerformanceLogTypes.h"
#include "ChannelNaming.h"

using namespace stemdeck::processor_detail;

juce::Array<juce::PluginDescription> MainPluginProcessor::getKnownHostPlugins() const
{
    return hostGraph.getKnownPlugins();
}

juce::File MainPluginProcessor::getPluginHostCacheFile() const
{
    return hostGraph.getCacheFile();
}

bool MainPluginProcessor::loadPluginHostCache()
{
    return hostGraph.loadCache();
}

bool MainPluginProcessor::savePluginHostCache() const
{
    return hostGraph.saveCache();
}

HostGraph::ScanResult MainPluginProcessor::scanPluginHostDefaultLocations (int maxPluginsPerFormat, bool recursive)
{
    return hostGraph.scanDefaultLocations (maxPluginsPerFormat, recursive);
}

juce::StringArray MainPluginProcessor::getPluginHostChainNames() const
{
    juce::StringArray names;
    for (int i = 0; i < (int) HostGraph::Chain::count; ++i)
        names.add (HostGraph::chainName ((HostGraph::Chain) i));
    return names;
}

void MainPluginProcessor::loadHostPluginToChainAsync (int chainIndex, int pluginIndex, HostGraph::LoadCallback callback)
{
    if (! juce::isPositiveAndBelow (chainIndex, (int) HostGraph::Chain::count))
    {
        if (callback)
            callback (false, "Invalid plugin chain");
        return;
    }

    const auto plugins = hostGraph.getKnownPlugins();
    if (! juce::isPositiveAndBelow (pluginIndex, plugins.size()))
    {
        if (callback)
            callback (false, "Invalid plugin selection");
        return;
    }

    // Wrap the caller's callback so compensation is recomputed once the plugin is in
    // (its latency is only known after instantiation).
    auto wrapped = [this, cb = std::move (callback), alive = aliveFlag] (bool ok, juce::String msg)
    {
        if (alive->load (std::memory_order_acquire))
            refreshLatencyCompensation();
        if (cb) cb (ok, msg);
    };
    hostGraph.loadPluginToChainAsync ((HostGraph::Chain) chainIndex, plugins.getReference (pluginIndex), std::move (wrapped));
}

void MainPluginProcessor::clearHostPluginChain (int chainIndex)
{
    if (juce::isPositiveAndBelow (chainIndex, (int) HostGraph::Chain::count))
        hostGraph.clearChain ((HostGraph::Chain) chainIndex);
    refreshLatencyCompensation();
}

juce::String MainPluginProcessor::getPadPath (int padIndex) const
{
    return padBank.getPadPath (padIndex);
}

juce::StringArray MainPluginProcessor::getSupportedAudioExtensions() const
{
    return juce::StringArray::fromTokens (formatManager.getWildcardForAllFormats(), ";", "");
}

void MainPluginProcessor::restoreFileAssignmentsFromState()
{
    for (int i = 0; i < numDecks; ++i)
    {
        const auto path = apvts.state.getProperty (deckPathProperty (i)).toString();
        const bool savedOriginalMode = (bool) apvts.state.getProperty (deckPrefix (i) + "OriginalMixPlayback", false);
        const bool native = stemProvider.supportsProgressivePlayback();
        std::array<juce::String, DeckPlayer::numStemLanes> stemPaths;
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
            stemPaths[(size_t) lane] =
                apvts.state.getProperty (deckStemPathProperty (i, lane)).toString();

        bool hasRestorableCoreStems = true;
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
            hasRestorableCoreStems = hasRestorableCoreStems
                                  && juce::File (stemPaths[(size_t) lane]).existsAsFile();

        float savedFullMixGain = stemdeck::stemgain::kUnity;
        if (auto* fullGain = dynamic_cast<juce::AudioParameterFloat*> (
                apvts.getParameter (deckPrefix (i) + "StemFullGain")))
            savedFullMixGain = fullGain->get();

        // Snapshot lane paths before starting the full-mix request: a deliberate
        // source replacement clears old stem assignments immediately.
        if (path.isNotEmpty())
            loadDeckFileAsync (i, juce::File (path), false);

        unsigned int nativeRestoreMask = 0;
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        {
            const auto& stemPath = stemPaths[(size_t) lane];
            const juce::File stemFile (stemPath);
            const bool managedNative = stemPath.isNotEmpty()
                && stemFile.isAChildOf (stemProvider.getCacheRoot())
                && stemFile.getParentDirectory().getFileName().startsWith ("native-");
            if (native && (stemPath.isEmpty() || managedNative))
            {
                nativeRestoreMask |= 1u << lane;
                continue;
            }
            if (stemPath.isNotEmpty())
                loadDeckStemFileAsync (i, lane, stemFile);
        }
        // Native files must pass content validation before retiring the original.
        // Other saved stem assignments retain their existing blend immediately.
        if (hasRestorableCoreStems && nativeRestoreMask == 0)
            if (auto* fullGain = dynamic_cast<juce::AudioParameterFloat*> (
                    apvts.getParameter (deckPrefix (i) + "StemFullGain")))
                fullGain->setValueNotifyingHost (fullGain->convertTo0to1 (savedFullMixGain));
        deckAt (i).setOriginalMixPlayback (savedOriginalMode);
        if (nativeRestoreMask != 0 && juce::File (path).existsAsFile())
        {
            const auto generation = deckLoadGeneration[(size_t) i][0].load();
            std::array<std::uint64_t, DeckPlayer::numStemLanes> laneGenerations {};
            for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
                laneGenerations[(size_t) lane] = deckLoadGeneration[(size_t) i][(size_t) lane].load();
            stemProvider.requestCachedStemsAsync (juce::File (path),
                [this, i, generation, laneGenerations, nativeRestoreMask, hasRestorableCoreStems,
                 savedFullMixGain, alive = aliveFlag]
                (StemProvider::Result result)
                {
                    if (! alive->load() || deckLoadGeneration[(size_t) i][0].load() != generation) return;
                    for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
                        if (deckLoadGeneration[(size_t) i][(size_t) lane].load() != laneGenerations[(size_t) lane]) return;
                    if (result.allCoreStemsReady)
                        loadPreparedStemSetAsync (i, generation, std::move (result),
                            hasRestorableCoreStems ? savedFullMixGain : nativeRestoreMask == 0x1e ? 0.0f : -1.0f,
                            nativeRestoreMask);
                }, "deck-" + juce::String (i));
        }
    }

    for (int i = 0; i < PadBank::numPads; ++i)
    {
        const auto path = apvts.state.getProperty (padPathProperty (i)).toString();
        if (path.isNotEmpty())
            loadPadFileAsync (i, juce::File (path));
    }
    const auto savedChannels=apvts.state.getChildWithName("CHANNELS");
    for(int i=0;i<savedChannels.getNumChildren();++i)
    {
        const auto channel=savedChannels.getChild(i);
        const auto path=channel.getProperty("samplerFile").toString();
        if(path.isNotEmpty())loadSamplerFileAsync(channelIndexForId((juce::int64)channel.getProperty("id",-1)),juce::File(path));
    }
    for(int slot=0;slot<numMusicalScenes;++slot)prepareMusicalSceneAsync(slot);
}

void MainPluginProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    for (int deck = 0; deck < numDecks; ++deck)
        state.setProperty (deckPrefix (deck) + "OriginalMixPlayback", deckAt (deck).isOriginalMixPlayback(), nullptr);
    state.setProperty ("midiMap", midiMapping.serialize(), nullptr);
    state.setProperty ("stateVersion", kStateVersion, nullptr);
    state.setProperty("sendReturnLevel",sendReturnLevel.load(),nullptr);

    // ── Channel list ────────────────────────────────────────────────────────
    // Persist which channels exist (type + slot + name + routing). Versioned
    // separately: state written before the channel architecture simply has no
    // <CHANNELS> child and is restored as numDecks TrackDecks (see setState).
    state.removeChild (state.getChildWithName ("CHANNELS"), nullptr);
    state.removeChild (state.getChildWithName ("HOST_GRAPH"), nullptr);
    juce::ValueTree chTree ("CHANNELS");
    chTree.setProperty ("channelsVersion", 1, nullptr);
    for (auto& ch : channels)
    {
        if (ch == nullptr) continue;
        juce::ValueTree c ("CHANNEL");
        c.setProperty ("id",     (juce::int64) ch->id,     nullptr);
        c.setProperty ("type",   channelTypeId (ch->type()), nullptr);
        c.setProperty ("slot",   ch->slotIndex,            nullptr);
        c.setProperty ("name",   ch->name,                 nullptr);
        c.setProperty ("cfSide", (int) ch->cfSide.load (std::memory_order_relaxed), nullptr);
        c.setProperty("cue",channelCue[(size_t)ch->slotIndex].load(),nullptr);
        c.setProperty("send",channelSend[(size_t)ch->slotIndex].load(),nullptr);
        if(auto* sampler=dynamic_cast<SamplerBody*>(ch->getBody()))
        {
            c.setProperty("samplerFile",sampler->getPath(),nullptr);c.setProperty("samplerRoot",sampler->getRootNote(),nullptr);
            c.setProperty("samplerOneShot",sampler->isOneShot(),nullptr);c.setProperty("instMidiChannel",sampler->getMidiChannel(),nullptr);
            c.setProperty("instGain",sampler->getGain(),nullptr);
        }
        if(auto* instrument=dynamic_cast<MidiInstrumentBody*>(ch->getBody()))
        {c.setProperty("instMidiChannel",instrument->getMidiChannel(),nullptr);c.setProperty("instGain",instrument->getGain(),nullptr);}
        if (const auto* input = dynamic_cast<InputBody*> (ch->getBody()))
        {
            c.setProperty ("inputGain", input->getInputGain(), nullptr);
            c.setProperty ("inputSource", input->getSourceChannel(), nullptr);
            c.setProperty ("inputArmed", input->isRecordArmed(), nullptr);
            c.setProperty ("inputLowLatency", input->bypassChannelLatency(), nullptr);
            c.setProperty ("inputLow", input->getLowDb(), nullptr);
            c.setProperty ("inputMid", input->getMidDb(), nullptr);
            c.setProperty ("inputHigh", input->getHighDb(), nullptr);
            c.setProperty ("inputFilter", input->getFilter(), nullptr);
            c.setProperty ("inputReverb", input->getReverbMix(), nullptr);
            c.setProperty ("inputEcho", input->getEchoMix(), nullptr);
            c.setProperty ("inputCompThreshold",input->getCompThreshold(),nullptr);
            c.setProperty ("inputCompRatio",input->getCompRatio(),nullptr);
            c.setProperty ("inputCompAttack",input->getCompAttack(),nullptr);
            c.setProperty ("inputCompRelease",input->getCompRelease(),nullptr);
        }
        chTree.appendChild (c, nullptr);
    }
    state.appendChild (chTree, nullptr);
    state.appendChild (hostGraph.createState(), nullptr);
    std::unique_ptr<juce::XmlElement> xml (state.createXml());
    copyXmlToBinary (*xml, destData);
}

bool MainPluginProcessor::capturePerformanceScene (int sceneIndex)
{
    if (! juce::isPositiveAndBelow (sceneIndex, numPerformanceScenes))
        return false;

    auto scenes = apvts.state.getChildWithName ("PERFORMANCE_SCENES");
    if (! scenes.isValid())
    {
        scenes = juce::ValueTree ("PERFORMANCE_SCENES");
        apvts.state.appendChild (scenes, nullptr);
    }

    for (int i = scenes.getNumChildren(); --i >= 0;)
        if ((int) scenes.getChild (i).getProperty ("slot", -1) == sceneIndex)
            scenes.removeChild (i, nullptr);

    juce::ValueTree scene ("SCENE");
    scene.setProperty ("slot", sceneIndex, nullptr);
    scene.setProperty ("name", "Snapshot " + juce::String (sceneIndex + 1), nullptr);
    scene.setProperty ("capturedAt", juce::Time::getCurrentTime().toISO8601 (true), nullptr);
    for (auto* parameter : getParameters())
    {
        auto* identified = dynamic_cast<juce::AudioProcessorParameterWithID*> (parameter);
        if (identified == nullptr) continue;
        juce::ValueTree value ("PARAM");
        value.setProperty ("id", identified->paramID, nullptr);
        value.setProperty ("value", parameter->getValue(), nullptr);
        scene.appendChild (value, nullptr);
    }
    for (int deck = 0; deck < numDecks; ++deck)
    {
        juce::ValueTree savedDeck ("DECK");
        savedDeck.setProperty ("slot", deck, nullptr);
        savedDeck.setProperty ("position", getDeckPlayheadSeconds (deck), nullptr);
        savedDeck.setProperty ("loopActive", isDeckLoopActive (deck), nullptr);
        savedDeck.setProperty ("loopIn", getDeckLoopInSeconds (deck), nullptr);
        savedDeck.setProperty ("loopOut", getDeckLoopOutSeconds (deck), nullptr);
        savedDeck.setProperty ("slip", isDeckSlipEnabled (deck), nullptr);
        for (int cue = 0; cue < numHotCues; ++cue)
            savedDeck.setProperty ("cue" + juce::String (cue), getHotCue (deck, cue), nullptr);
        scene.appendChild (savedDeck, nullptr);
    }
    for (const auto& channel : channels)
    {
        if (channel == nullptr) continue;
        juce::ValueTree savedChannel ("CHANNEL");
        savedChannel.setProperty ("slot", channel->slotIndex, nullptr);
        savedChannel.setProperty ("muted", channel->isMuted(), nullptr);
        savedChannel.setProperty ("soloed", channel->isSoloed(), nullptr);
        scene.appendChild (savedChannel, nullptr);
    }
    scenes.appendChild (scene, nullptr);
    logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                         "scene", {}, "capture", juce::String (sceneIndex + 1));
    return true;
}

bool MainPluginProcessor::recallPerformanceScene (int sceneIndex)
{
    if (! juce::isPositiveAndBelow (sceneIndex, numPerformanceScenes))
        return false;
    const auto scenes = apvts.state.getChildWithName ("PERFORMANCE_SCENES");
    for (int i = 0; i < scenes.getNumChildren(); ++i)
    {
        const auto scene = scenes.getChild (i);
        if ((int) scene.getProperty ("slot", -1) != sceneIndex) continue;
        for (int p = 0; p < scene.getNumChildren(); ++p)
        {
            const auto value = scene.getChild (p);
            if (value.hasType ("PARAM"))
            {
                if (auto* parameter = apvts.getParameter (value.getProperty ("id").toString()))
                {
                    parameter->beginChangeGesture();
                    parameter->setValueNotifyingHost (juce::jlimit (
                        0.0f, 1.0f, (float) value.getProperty ("value", parameter->getValue())));
                    parameter->endChangeGesture();
                }
            }
            else if (value.hasType ("DECK"))
            {
                const int deck = (int) value.getProperty ("slot", -1);
                if (! juce::isPositiveAndBelow (deck, numDecks)) continue;
                seekDeckSeconds (deck, (double) value.getProperty ("position", 0.0));
                setDeckSlipEnabled (deck, (bool) value.getProperty ("slip", false));
                const double in = (double) value.getProperty ("loopIn", 0.0);
                const double out = (double) value.getProperty ("loopOut", 0.0);
                if (out > in) setDeckLoopSeconds (deck, in, out);
                setDeckLoopActive (deck, (bool) value.getProperty ("loopActive", false));
                for (int cue = 0; cue < numHotCues; ++cue)
                {
                    const double seconds = (double) value.getProperty (
                        "cue" + juce::String (cue), -1.0);
                    if (seconds >= 0.0) setHotCue (deck, cue, seconds);
                    else clearHotCue (deck, cue);
                }
            }
            else if (value.hasType ("CHANNEL"))
            {
                const int slot = (int) value.getProperty ("slot", -1);
                for (auto& channel : channels)
                    if (channel != nullptr && channel->slotIndex == slot)
                    {
                        channel->setMuted ((bool) value.getProperty ("muted", false));
                        channel->setSoloed ((bool) value.getProperty ("soloed", false));
                        break;
                    }
            }
        }
        logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                             "scene", {}, "recall", juce::String (sceneIndex + 1));
        return true;
    }
    return false;
}

bool MainPluginProcessor::hasPerformanceScene (int sceneIndex) const
{
    if (! juce::isPositiveAndBelow (sceneIndex, numPerformanceScenes))
        return false;
    const auto scenes = apvts.state.getChildWithName ("PERFORMANCE_SCENES");
    for (int i = 0; i < scenes.getNumChildren(); ++i)
        if ((int) scenes.getChild (i).getProperty ("slot", -1) == sceneIndex)
            return true;
    return false;
}

bool MainPluginProcessor::remapStateMediaPaths (
    juce::MemoryBlock& stateData,
    const juce::StringPairArray& replacements) const
{
    std::unique_ptr<juce::XmlElement> xml (
        getXmlFromBinary (stateData.getData(), (int) stateData.getSize()));
    if (xml == nullptr)
        return false;

    auto tree = juce::ValueTree::fromXml (*xml);

    auto ensureParameterNode = [&tree] (const juce::String& id, float value)
    {
        if (tree.getChildWithProperty ("id", id).isValid()) return;
        juce::ValueTree node ("PARAM");
        node.setProperty ("id", id, nullptr);
        node.setProperty ("value", value, nullptr);
        tree.appendChild (node, nullptr);
    };
    ensureParameterNode ("transitionFrom", 0.0f);
    ensureParameterNode ("transitionTo", 1.0f);
    ensureParameterNode ("transitionCurve", 0.0f);
    for (const auto* stem : { "Drums", "Bass", "Music", "Vocals" })
    {
        const auto prefix = "masterStem" + juce::String (stem);
        ensureParameterNode (prefix + "Gain", 100.0f);
        ensureParameterNode (prefix + "Mute", 0.0f);
        ensureParameterNode (prefix + "Solo", 0.0f);
    }
    auto rewrite = [&replacements] (auto&& self, juce::ValueTree node) -> void
    {
        for (int property = 0; property < node.getNumProperties(); ++property)
        {
            const auto name = node.getPropertyName (property);
            const auto current = node.getProperty (name).toString();
            if (replacements.containsKey (current))
                node.setProperty (
                    name, replacements.getValue (current, current), nullptr);
        }
        for (int child = 0; child < node.getNumChildren(); ++child)
            self (self, node.getChild (child));
    };
    rewrite (rewrite, tree);
    auto remappedXml = tree.createXml();
    if (remappedXml == nullptr)
        return false;
    copyXmlToBinary (*remappedXml, stateData);
    return true;
}

void MainPluginProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xml (getXmlFromBinary (data, sizeInBytes));
    if (xml == nullptr || ! xml->hasTagName (apvts.state.getType()))
        return;

    auto tree = juce::ValueTree::fromXml (*xml);

    // Projects written before a parameter was introduced can contain either no
    // PARAM node for it or an empty `<PARAM id="..."/>` placeholder. APVTS treats
    // the latter as numeric zero during replaceState(), which is unsafe for values
    // whose declared default is non-zero. In particular, the later-added master
    // stem gains restored as 0%: a full-mix deck then entered real-time separation
    // and re-summed four muted stems, producing a moving playhead and digital
    // silence. Backfill every absent/valueless parameter from the current layout's
    // declared default before applying version-specific migrations.
    const auto defaults = apvts.copyState();
    for (int i = 0; i < defaults.getNumChildren(); ++i)
    {
        const auto defaultNode = defaults.getChild (i);
        if (! defaultNode.hasType ("PARAM") || ! defaultNode.hasProperty ("id"))
            continue;

        const auto id = defaultNode.getProperty ("id");
        auto restoredNode = tree.getChildWithProperty ("id", id);
        if (! restoredNode.isValid())
            tree.appendChild (defaultNode.createCopy(), nullptr);
        else if (! restoredNode.hasProperty ("value"))
            restoredNode.setProperty ("value",
                                      defaultNode.getProperty ("value"), nullptr);
    }

    // ── Schema migration (ONE-WAY DOOR, see StemGain.h) ─────────────────────────
    // v1 stored stem gain in dB over [-60,+12] where 0.0 meant UNITY. v2 stores a
    // linear percent where 0.0 means SILENCE. Reinterpreting v1 values as v2 would
    // silently mute every stem, so migrate before the state is applied. State with
    // no "stateVersion" property predates versioning and is therefore v1.
    const int fileVersion = (int) tree.getProperty ("stateVersion", 1);
    if (fileVersion < 2)
    {
        migrateStemGainsDbToPercent (tree);
    }
    if (fileVersion < 3)
    {
        // Fixed-bus crossfader -> arbitrary Transition. Preserve every curve we can
        // represent; legacy Cut becomes Sharp, while Hamster becomes Reverse.
        const auto legacyCurve = tree.getChildWithProperty ("id", "crossfaderCurve");
        auto legacyReverse = tree.getChildWithProperty ("id", "crossfaderReverse");
        const int oldCurve = legacyCurve.isValid()
                           ? (int) (float) legacyCurve.getProperty ("value", 0.0f) : 0;
        const bool wasReverse = legacyReverse.isValid()
                             && (float) legacyReverse.getProperty ("value", 0.0f) > 0.5f;
        auto transitionCurveNode = tree.getChildWithProperty ("id", "transitionCurve");
        if (transitionCurveNode.isValid())
            transitionCurveNode.setProperty ("value", wasReverse ? 3.0f
                                                   : (float) juce::jlimit (0, 2, oldCurve), nullptr);
        if (legacyReverse.isValid())
            legacyReverse.setProperty ("value", 0.0f, nullptr);
    }
    tree.setProperty ("stateVersion", kStateVersion, nullptr);

    // A saved set is configuration, not a command to start making sound. Restoring
    // a true Play value previously launched every active deck as soon as the audio
    // device opened, which could both surprise the performer and immediately spin
    // up several Rubber Band stretchers. Microphone monitoring is equally unsafe
    // to resume implicitly. Keep files, cues, sync, routing and processing intact,
    // but require an explicit transport/monitor gesture after every state load.
    auto forceMomentaryParameterOff = [&tree] (const juce::String& id)
    {
        auto node = tree.getChildWithProperty ("id", id);
        if (node.isValid())
            node.setProperty ("value", 0.0f, nullptr);
    };
    for (int deck = 0; deck < numDecks; ++deck)
        forceMomentaryParameterOff (deckPrefix (deck) + "Play");
    forceMomentaryParameterOff ("micMonitor");

    apvts.replaceState (tree);

    // A host may have written an off-step normalised value into a switch or
    // choice (automation does; pluginval does on purpose). AudioParameterBool
    // keeps that raw float (e.g. 0.28) and only snaps it when read as a bool.
    // replaceState() compares the restored value with the SNAPPED one, sees
    // them equal and skips the write, so getValue() kept reporting 0.28 after
    // a restore. Behaviour was right, but hosts display and automate the raw
    // value. Snap every discrete parameter to its nearest legal step here.
    // (pluginval strictness 10, "Plugin state restoration": 13 of 339 failed.)
    for (auto* parameter : getParameters())
    {
        if (! parameter->isDiscrete())
            continue;
        const int steps = parameter->getNumSteps();
        if (steps < 2)
            continue;
        const float raw = parameter->getValue();
        const float snapped = std::round (raw * (float) (steps - 1)) / (float) (steps - 1);
        if (raw != snapped)
            parameter->setValueNotifyingHost (snapped);
    }

    {const juce::ScopedLock callbackBoundary(getCallbackLock());musicalScenes.reset();sessionClips.reset();}
    for (auto& pending : pendingSessionLoads) pending = {};
    performanceTransportRunning.store(false);
    for(auto& generation:musicalSceneGeneration)++generation;
    for(auto& generation:samplerLoadGeneration)++generation;
    sendReturnLevel.store(juce::jlimit(0.f,1.f,(float)tree.getProperty("sendReturnLevel",.35f)));
    beatGridUndo.clearUndoHistory();
    restoreChannelsFromState();
    hostGraph.restoreState (tree.getChildWithName ("HOST_GRAPH"));
    restoreFileAssignmentsFromState();
    midiMapping.deserialize (apvts.state.getProperty ("midiMap").toString());

    // Re-seed the audio-thread cfSide mirror from the freshly loaded tree.
    refreshCfSideCache();
    for (int deck = 0; deck < kMaxChannels; ++deck)
    {
        warpMarkerRevision[(size_t) deck].fetch_add (1, std::memory_order_relaxed);
        gridPublishNeeded[(size_t) deck].store (true, std::memory_order_release);
    }
    triggerAsyncUpdate();
}

// Rewrite every "<deck>Stem<lane>Gain" PARAM node from legacy dB to v2 percent.
void MainPluginProcessor::migrateStemGainsDbToPercent (juce::ValueTree& tree)
{
    for (int i = 0; i < numDecks; ++i)
        for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
        {
            const auto id = deckPrefix (i) + "Stem" + DeckPlayer::stemLaneId (lane) + "Gain";
            // APVTS stores each parameter as a child <PARAM id="..." value="..."/>.
            auto node = tree.getChildWithProperty ("id", id);
            if (! node.isValid() || ! node.hasProperty ("value")) continue;
            const float db = (float) node.getProperty ("value");
            node.setProperty ("value", stemdeck::stemgain::legacyDbToPercent (db), nullptr);
        }
}

void MainPluginProcessor::logPerformanceEvent (int64_t sample, const juce::String& type, const juce::String& deck,
                                               const juce::String& parameter, const juce::String& value,
                                               const juce::String& path, const juce::String& details)
{
    performanceRecorder.logEvent (sample, type, deck, parameter, value, path, details);
}

void MainPluginProcessor::initialisePerformanceCaptureState()
{
    const int64_t sample = 0;
    lastCrossfader = getFloatParam ("crossfader");
    lastMasterBpm = getFloatParam ("masterBpm");
    lastMicGain = getFloatParam ("micGain");
    lastMasterGain = getFloatParam ("master");
    lastLimiterCeiling = getFloatParam ("limiterCeiling");
    lastMasterFxX = getFloatParam ("masterFxX");
    lastMasterFxY = getFloatParam ("masterFxY");
    lastSmartMasterAmount = getFloatParam ("smartMasterAmount");
    lastSmartMasterMode =
        (int) std::round (getFloatParam ("smartMasterMode"));
    lastSmartMasterOn = getBoolParam ("smartMasterOn");
    lastMicMonitor = getBoolParam ("micMonitor");
    lastHostSync = getBoolParam ("hostSync");
    lastBeatSync = getBoolParam ("beatSync");
    lastTransitionFrom = (int) std::round (getFloatParam ("transitionFrom"));
    lastTransitionTo = (int) std::round (getFloatParam ("transitionTo"));
    lastTransitionCurve = (int) std::round (getFloatParam ("transitionCurve"));

    logPerformanceEvent (sample, "parameter_change", {}, "crossfader", juce::String (lastCrossfader, 4));
    logPerformanceEvent (sample, "parameter_change", {}, "master_bpm", juce::String (lastMasterBpm, 2));
    logPerformanceEvent (sample, "parameter_change", {}, "master_gain", juce::String (lastMasterGain, 2));
    logPerformanceEvent (sample, "parameter_change", {}, "limiter_ceiling", juce::String (lastLimiterCeiling, 2));
    logPerformanceEvent (sample, "parameter_change", {}, "master_fx_x", juce::String (lastMasterFxX, 4));
    logPerformanceEvent (sample, "parameter_change", {}, "master_fx_y", juce::String (lastMasterFxY, 4));
    logPerformanceEvent (sample, "parameter_change", {}, "smart_master_amount", juce::String (lastSmartMasterAmount, 4));
    logPerformanceEvent (sample, "parameter_change", {}, "smart_master_mode", juce::String (lastSmartMasterMode));
    logPerformanceEvent (sample, "effect_toggle", {}, "smart_master_on", lastSmartMasterOn ? "on" : "off");
    logPerformanceEvent (sample, lastMicMonitor ? stemdeck::perflog::micStart : stemdeck::perflog::micStop, {}, "mic_monitor", lastMicMonitor ? "on" : "off");
    logPerformanceEvent (sample, "sync_change", {}, "host_sync", lastHostSync ? "on" : "off");
    logPerformanceEvent (sample, "sync_change", {}, "beat_sync", lastBeatSync ? "on" : "off");
    logPerformanceEvent (sample, "parameter_change", {}, "transition_from", juce::String (lastTransitionFrom));
    logPerformanceEvent (sample, "parameter_change", {}, "transition_to", juce::String (lastTransitionTo));
    logPerformanceEvent (sample, "parameter_change", {}, "transition_curve", juce::String (lastTransitionCurve));
    static const char* const stemLogNames[4] = { "drums", "bass", "music", "vocals" };
    for (int stem = 0; stem < 4; ++stem)
    {
        const auto* name = stemLogNames[stem];
        lastMasterStemGain[(size_t) stem] = masterStemGainParams[(size_t) stem]->load (std::memory_order_relaxed);
        lastMasterStemMute[(size_t) stem] = masterStemMuteParams[(size_t) stem]->load (std::memory_order_relaxed) > 0.5f;
        lastMasterStemSolo[(size_t) stem] = masterStemSoloParams[(size_t) stem]->load (std::memory_order_relaxed) > 0.5f;
        logPerformanceEvent (sample, "parameter_change", {}, "master_stem_" + juce::String (name) + "_gain",
                             juce::String (lastMasterStemGain[(size_t) stem], 2));
        logPerformanceEvent (sample, "effect_toggle", {}, "master_stem_" + juce::String (name) + "_mute",
                             lastMasterStemMute[(size_t) stem] ? "on" : "off");
        logPerformanceEvent (sample, "effect_toggle", {}, "master_stem_" + juce::String (name) + "_solo",
                             lastMasterStemSolo[(size_t) stem] ? "on" : "off");
    }

    for (int i = 0; i < numDecks; ++i)
    {
        const auto deck = deckPrefix (i);
        auto& state = lastDeckPerformanceState[(size_t) i];
        state.play = getBoolParam (deck + "Play");
        state.keyLock = getBoolParam (deck + "KeyLock");
        state.liveKey = getBoolParam (deck + "LiveKey");
        state.deckSync = getBoolParam (deck + "Sync");
        state.bpm = getFloatParam (deck + "Bpm");
        state.volume = getFloatParam (deck + "Volume");
        state.fader = getFloatParam (deck + "Fader");
        state.send = -1.0f;
        state.pitch = getFloatParam (deck + "Pitch");
        state.beatOffset = getFloatParam (deck + "BeatOffset");
        state.downbeat = getFloatParam (deck + "Downbeat");
        state.low = getFloatParam (deck + "Low");
        state.mid = getFloatParam (deck + "Mid");
        state.high = getFloatParam (deck + "High");
        state.filter = getFloatParam (deck + "Filter");
        state.revMix = getFloatParam (deck + "RevMix");
        state.echoMix = getFloatParam (deck + "EchoMix");
        state.tempoInterpretation = (int) std::round (getFloatParam (deck + "TempoInterpretation"));
        state.syncMode = (int) std::round (getFloatParam (deck + "SyncMode"));

        const auto deckName = deckNameFor (i);
        if (channelIdForSlot (i) >= 0)
            setDeckOriginalMixPlayback (i, deckAt (i).isOriginalMixPlayback());
        const auto path = getDeckPath (i);
        if (path.isNotEmpty())
        {
            logPerformanceEvent (sample, stemdeck::perflog::trackLoaded, deckName, "full_mix", juce::File (path).getFileName(), path, "Initial deck source");
            // The analysis version the whole take runs on: neural results are held
            // until it ends (applyWaitingDeckAnalyses), so a replay can pin this one.
            logPerformanceEvent (sample, "analysis_version", deckName, "full_mix",
                                 juce::String ((int) getDeckAnalysis (i).analysisVersion), path,
                                 "Analysis at take start");
            // The stem tier the take plays: neural windows that arrive are held to its end.
            stemProvider.setNeuralHold (true);
            logPerformanceEvent (sample, "stem_tier", deckName, "stems",
                                 juce::String (getDeckStemTier (i)), path, "Stem tier at take start");
        }
        logPerformanceEvent (sample, state.play ? stemdeck::perflog::playStart : stemdeck::perflog::playStop, deckName, "play", state.play ? "on" : "off", path);
        logPerformanceEvent (sample, "parameter_change", deckName, "bpm", juce::String (state.bpm, 2));
        logPerformanceEvent (sample, "parameter_change", deckName, "volume", juce::String (state.volume, 2));
        logPerformanceEvent (sample, "parameter_change", deckName, "fader", juce::String (state.fader, 4));
        logPerformanceEvent (sample, "parameter_change", deckName, "pitch", juce::String (state.pitch, 2));
        logPerformanceEvent (sample, "parameter_change", deckName, "eq_low", juce::String (state.low, 2));
        logPerformanceEvent (sample, "parameter_change", deckName, "eq_mid", juce::String (state.mid, 2));
        logPerformanceEvent (sample, "parameter_change", deckName, "eq_high", juce::String (state.high, 2));
        logPerformanceEvent (sample, "parameter_change", deckName, "filter", juce::String (state.filter, 4));
        logPerformanceEvent (sample, "parameter_change", deckName, "reverb_mix", juce::String (state.revMix, 4));
        logPerformanceEvent (sample, "parameter_change", deckName, "echo_mix", juce::String (state.echoMix, 4));
        logPerformanceEvent (sample, "sync_change", deckName, "sync_mode", juce::String (state.syncMode));
        logPerformanceEvent (sample, "sync_change", deckName, "project_sync", state.deckSync ? "on" : "off");
    }
}

void MainPluginProcessor::updatePerformanceCaptureState (int64_t blockStartSample, const TransportSync::Snapshot& snapshot)
{
    if (! performanceRecorder.isActive())
        return;

    auto changedFloat = [] (float a, float b, float threshold) { return std::abs (a - b) > threshold; };

    const float crossfaderValue = getFloatParam ("crossfader");
    if (changedFloat (crossfaderValue, lastCrossfader, 0.002f))
    {
        lastCrossfader = crossfaderValue;
        logPerformanceEvent (blockStartSample, "parameter_change", {}, "crossfader", juce::String (crossfaderValue, 4));
    }

    auto logTransitionChoice = [&] (juce::StringRef name, int current, int& previous)
    {
        if (current == previous) return;
        previous = current;
        logPerformanceEvent (blockStartSample, "parameter_change", {}, name,
                             juce::String (current));
    };
    logTransitionChoice ("transition_from", (int) std::round (getFloatParam ("transitionFrom")), lastTransitionFrom);
    logTransitionChoice ("transition_to", (int) std::round (getFloatParam ("transitionTo")), lastTransitionTo);
    logTransitionChoice ("transition_curve", (int) std::round (getFloatParam ("transitionCurve")), lastTransitionCurve);
    static const char* const stemLogNames[4] = { "drums", "bass", "music", "vocals" };
    for (int stem = 0; stem < 4; ++stem)
    {
        const auto* name = stemLogNames[stem];
        const float gain = masterStemGainParams[(size_t) stem]->load (std::memory_order_relaxed);
        if (changedFloat (gain, lastMasterStemGain[(size_t) stem], 0.05f))
        {
            lastMasterStemGain[(size_t) stem] = gain;
            logPerformanceEvent (blockStartSample, "parameter_change", {},
                                 "master_stem_" + juce::String (name) + "_gain", juce::String (gain, 2));
        }
        const bool mute = masterStemMuteParams[(size_t) stem]->load (std::memory_order_relaxed) > 0.5f;
        const bool solo = masterStemSoloParams[(size_t) stem]->load (std::memory_order_relaxed) > 0.5f;
        if (mute != lastMasterStemMute[(size_t) stem])
        {
            lastMasterStemMute[(size_t) stem] = mute;
            logPerformanceEvent (blockStartSample, "effect_toggle", {},
                                 "master_stem_" + juce::String (name) + "_mute", mute ? "on" : "off");
        }
        if (solo != lastMasterStemSolo[(size_t) stem])
        {
            lastMasterStemSolo[(size_t) stem] = solo;
            logPerformanceEvent (blockStartSample, "effect_toggle", {},
                                 "master_stem_" + juce::String (name) + "_solo", solo ? "on" : "off");
        }
    }

    const float masterBpmValue = (float) snapshot.bpm;
    if (changedFloat (masterBpmValue, lastMasterBpm, 0.01f))
    {
        lastMasterBpm = masterBpmValue;
        logPerformanceEvent (blockStartSample, "parameter_change", {}, "master_bpm", juce::String (masterBpmValue, 2));
    }

    const float micGain = getFloatParam ("micGain");
    if (changedFloat (micGain, lastMicGain, 0.05f))
    {
        lastMicGain = micGain;
        logPerformanceEvent (blockStartSample, "parameter_change", {}, "mic_gain", juce::String (micGain, 2));
    }

    auto logMasterFloat = [&] (juce::StringRef parameter, float value,
                               float& previous, float threshold)
    {
        if (changedFloat (value, previous, threshold))
        {
            previous = value;
            logPerformanceEvent (blockStartSample, "parameter_change", {},
                                 parameter, juce::String (value, 4));
        }
    };
    logMasterFloat ("master_gain", getFloatParam ("master"),
                    lastMasterGain, 0.05f);
    logMasterFloat ("limiter_ceiling", getFloatParam ("limiterCeiling"),
                    lastLimiterCeiling, 0.05f);
    logMasterFloat ("master_fx_x", getFloatParam ("masterFxX"),
                    lastMasterFxX, 0.002f);
    logMasterFloat ("master_fx_y", getFloatParam ("masterFxY"),
                    lastMasterFxY, 0.002f);
    logMasterFloat ("smart_master_amount",
                    getFloatParam ("smartMasterAmount"),
                    lastSmartMasterAmount, 0.002f);

    const int smartMasterMode =
        (int) std::round (getFloatParam ("smartMasterMode"));
    if (smartMasterMode != lastSmartMasterMode)
    {
        lastSmartMasterMode = smartMasterMode;
        logPerformanceEvent (blockStartSample, "parameter_change", {},
                             "smart_master_mode",
                             juce::String (smartMasterMode));
    }
    const bool smartMasterOn = getBoolParam ("smartMasterOn");
    if (smartMasterOn != lastSmartMasterOn)
    {
        lastSmartMasterOn = smartMasterOn;
        logPerformanceEvent (blockStartSample, "effect_toggle", {},
                             "smart_master_on",
                             smartMasterOn ? "on" : "off");
    }

    const bool micMonitor = getBoolParam ("micMonitor");
    if (micMonitor != lastMicMonitor)
    {
        lastMicMonitor = micMonitor;
        logPerformanceEvent (blockStartSample, micMonitor ? stemdeck::perflog::micStart : stemdeck::perflog::micStop, {}, "mic_monitor", micMonitor ? "on" : "off");
    }

    const bool hostSync = getBoolParam ("hostSync");
    if (hostSync != lastHostSync)
    {
        lastHostSync = hostSync;
        logPerformanceEvent (blockStartSample, "sync_change", {}, "host_sync", hostSync ? "on" : "off");
    }

    const bool beatSync = getBoolParam ("beatSync");
    if (beatSync != lastBeatSync)
    {
        lastBeatSync = beatSync;
        logPerformanceEvent (blockStartSample, "sync_change", {}, "beat_sync", beatSync ? "on" : "off");
    }

    for (int i = 0; i < numDecks; ++i)
    {
        const auto& ids = deckIds[(size_t) i];   // pre-concatenated ids — no RT alloc
        auto& state = lastDeckPerformanceState[(size_t) i];
        const auto& deckName = ids.displayName;   // cached constant, no per-block alloc

        auto logFloat = [&] (juce::StringRef parameter, float value, float& previous, float threshold)
        {
            if (changedFloat (value, previous, threshold))
            {
                previous = value;
                logPerformanceEvent (blockStartSample, "parameter_change", deckName, parameter, juce::String (value, 4));
            }
        };

        const bool play = getBoolParam (ids.play);
        if (play != state.play)
        {
            state.play = play;
            // getDeckPath allocates — fetch it only when a play event actually fires,
            // not every block.
            logPerformanceEvent (blockStartSample, play ? stemdeck::perflog::playStart : stemdeck::perflog::playStop, deckName, "play", play ? "on" : "off", getDeckPath (i));
        }

        logFloat ("bpm", getFloatParam (ids.bpm), state.bpm, 0.01f);
        logFloat ("volume", getFloatParam (ids.volume), state.volume, 0.05f);
        logFloat ("fader", getFloatParam (ids.fader), state.fader, 0.002f);
        logFloat ("pitch", getFloatParam (ids.pitch), state.pitch, 0.01f);
        logFloat ("beat_offset", getFloatParam (ids.beatOffset), state.beatOffset, 0.01f);
        logFloat ("downbeat", getFloatParam (ids.downbeat), state.downbeat, 0.01f);
        logFloat ("eq_low", getFloatParam (ids.low), state.low, 0.05f);
        logFloat ("eq_mid", getFloatParam (ids.mid), state.mid, 0.05f);
        logFloat ("eq_high", getFloatParam (ids.high), state.high, 0.05f);
        logFloat ("filter", getFloatParam (ids.filter), state.filter, 0.002f);
        logFloat ("reverb_mix", getFloatParam (ids.revMix),
                  state.revMix, 0.002f);
        logFloat ("echo_mix", getFloatParam (ids.echoMix),
                  state.echoMix, 0.002f);

        const bool keyLock = getBoolParam (ids.keyLock);
        if (keyLock != state.keyLock)
        {
            state.keyLock = keyLock;
            logPerformanceEvent (blockStartSample, "effect_toggle", deckName, "key_lock", keyLock ? "on" : "off");
        }

        const bool liveKey = getBoolParam (ids.liveKey);
        if (liveKey != state.liveKey)
        {
            state.liveKey = liveKey;
            logPerformanceEvent (blockStartSample, "effect_toggle", deckName, "live_key", liveKey ? "on" : "off");
        }

        const bool deckSync = getBoolParam (ids.deckSync);
        if (deckSync != state.deckSync)
        {
            state.deckSync = deckSync;
            logPerformanceEvent (blockStartSample, "sync_change", deckName,
                                 "project_sync", deckSync ? "on" : "off");
        }

        const int tempoInterpretation = (int) std::round (getFloatParam (ids.tempoInterp));
        if (tempoInterpretation != state.tempoInterpretation)
        {
            state.tempoInterpretation = tempoInterpretation;
            logPerformanceEvent (blockStartSample, "sync_change", deckName, "tempo_interpretation", juce::String (tempoInterpretation));
        }

        const int syncMode = (int) std::round (getFloatParam (ids.syncMode));
        if (syncMode != state.syncMode)
        {
            state.syncMode = syncMode;
            logPerformanceEvent (blockStartSample, "sync_change", deckName, "sync_mode", juce::String (syncMode));
        }
    }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new MainPluginProcessor();
}

juce::ValueTree MainPluginProcessor::getMusicalSceneDefinition(int slot) const
{
    const auto scenes=apvts.state.getChildWithName("MUSICAL_SCENES");
    for(int i=0;i<scenes.getNumChildren();++i)
        if((int)scenes.getChild(i).getProperty("slot",-1)==slot)return scenes.getChild(i).createCopy();
    return {};
}

bool MainPluginProcessor::storeMusicalScene(int slot,const juce::String& name,
                                           const std::vector<SceneClip>& clips,double bpm)
{
    if(isMasterRecording()||!juce::isPositiveAndBelow(slot,numMusicalScenes)||!musicalScenes.canReplace(slot)
       ||clips.empty()||clips.size()>numDecks||!std::isfinite(bpm)||bpm<40||bpm>240)return false;
    std::uint32_t mask=0;
    for(const auto& clip:clips)
    {
        if(!juce::isPositiveAndBelow(clip.channelSlot,numDecks)||channelIdForSlot(clip.channelSlot)<0
           ||(mask&(1u<<(unsigned)clip.channelSlot))||!clip.file.existsAsFile()
           ||!std::isfinite(clip.sourceStartSeconds)||clip.sourceStartSeconds<0
           ||!std::isfinite(clip.lengthSeconds)||clip.lengthSeconds<0||clip.lengthSeconds>60
           ||!std::isfinite(clip.gain))return false;
        mask|=1u<<(unsigned)clip.channelSlot;
    }
    auto scenes=apvts.state.getChildWithName("MUSICAL_SCENES");
    if(!scenes.isValid()){scenes=juce::ValueTree("MUSICAL_SCENES");scenes.setProperty("version",1,nullptr);apvts.state.appendChild(scenes,nullptr);}
    for(int i=scenes.getNumChildren();--i>=0;)if((int)scenes.getChild(i).getProperty("slot",-1)==slot)scenes.removeChild(i,nullptr);
    juce::ValueTree scene("SCENE");scene.setProperty("slot",slot,nullptr);
    scene.setProperty("id",juce::Uuid().toString(),nullptr);scene.setProperty("name",name.trim().substring(0,64),nullptr);
    scene.setProperty("bpm",bpm,nullptr);scene.setProperty("renderMode","printed_rate_playback",nullptr);
    for(const auto& clip:clips)
    {
        juce::ValueTree item("CLIP");item.setProperty("channelSlot",clip.channelSlot,nullptr);
        item.setProperty("channelId",channelIdForSlot(clip.channelSlot),nullptr);
        item.setProperty("clipId",clip.clipId.isNotEmpty()?clip.clipId:juce::Uuid().toString(),nullptr);
        item.setProperty("mediaId",clip.mediaId,nullptr);item.setProperty("file",clip.file.getFullPathName(),nullptr);
        item.setProperty("sourceStartSeconds",clip.sourceStartSeconds,nullptr);item.setProperty("lengthSeconds",clip.lengthSeconds,nullptr);
        item.setProperty("loop",clip.loop,nullptr);item.setProperty("gain",juce::jlimit(0.f,2.f,clip.gain),nullptr);
        scene.appendChild(item,nullptr);
    }
    scenes.appendChild(scene,nullptr);prepareMusicalSceneAsync(slot);return true;
}

void MainPluginProcessor::prepareMusicalSceneAsync(int slot)
{
    if(!juce::isPositiveAndBelow(slot,numMusicalScenes)||!musicalScenes.canReplace(slot))return;
    auto definition=getMusicalSceneDefinition(slot);if(!definition.isValid())return;
    const auto generation=++musicalSceneGeneration[(size_t)slot];
    musicalScenes.setState(slot,SceneLaunchState::preparing);musicalSceneDetails[(size_t)slot]="Decoding phrase audio";
    const size_t available=128u*1024u*1024u-std::min<size_t>(128u*1024u*1024u,musicalScenes.residentBytesExcluding(slot));
    loadPool->addJob(std::function<juce::ThreadPoolJob::JobStatus()>([this,slot,generation,definition,available,alive=aliveFlag]() mutable
    {
        auto prepared=std::make_shared<stemdeck::MusicalSceneEngine::Prepared>();
        prepared->slot=slot;prepared->id=definition.getProperty("id").toString();prepared->name=definition.getProperty("name").toString();
        prepared->bpm=(double)definition.getProperty("bpm",120.0);
        juce::String failure;
        if(!std::isfinite(prepared->bpm)||prepared->bpm<40||prepared->bpm>240
           ||definition.getNumChildren()>numDecks)failure="Invalid scene tempo or channel count";
        juce::AudioFormatManager formats;formats.registerBasicFormats();
        for(int i=0;i<definition.getNumChildren()&&failure.isEmpty();++i)
        {
            if(!alive->load())return juce::ThreadPoolJob::jobHasFinished;
            auto item=definition.getChild(i);juce::File file(item.getProperty("file").toString());
            std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
            if(!reader||reader->sampleRate<=0){failure="A scene source is missing or unreadable";break;}
            const double startSeconds=(double)item.getProperty("sourceStartSeconds",0.0);
            if(!std::isfinite(startSeconds)||startSeconds<0||startSeconds>(double)reader->lengthInSamples/reader->sampleRate)
            {failure="Invalid scene source range";break;}
            const auto start=(juce::int64)std::llround(startSeconds*reader->sampleRate);
            double seconds=(double)item.getProperty("lengthSeconds",0.0);
            if(seconds<=0)seconds=(double)(reader->lengthInSamples-start)/reader->sampleRate;
            if(!std::isfinite(seconds)||seconds<=0||seconds>60){failure="Scene phrases must be between zero and 60 seconds";break;}
            const auto length=(juce::int64)std::llround(seconds*reader->sampleRate);
            if(!std::isfinite(seconds)||seconds>60||start<0||length<2||start+length>reader->lengthInSamples
               ||prepared->bytes+(size_t)length*2*sizeof(float)>available)
            {failure="Scenes allow 60 seconds per phrase and 128 MiB total resident audio";break;}
            stemdeck::MusicalSceneEngine::Clip clip;
            clip.channelSlot=(int)item.getProperty("channelSlot",-1);clip.channelId=(juce::int64)item.getProperty("channelId",-1);
            if(!juce::isPositiveAndBelow(clip.channelSlot,numDecks)){failure="Invalid scene channel";break;}
            clip.clipId=item.getProperty("clipId").toString();clip.mediaId=AnalysisCache::hashFile(file);
            const auto expected=item.getProperty("mediaId").toString();
            if(expected.isNotEmpty()&&expected!=clip.mediaId){failure="Scene source changed; choose the new media explicitly";break;}
            item.setProperty("mediaId",clip.mediaId,nullptr);
            clip.path=file.getFullPathName();clip.sampleRate=reader->sampleRate;clip.loop=(bool)item.getProperty("loop",true);
            clip.gain=juce::jlimit(0.f,2.f,(float)item.getProperty("gain",1.f));clip.audio.setSize(2,(int)length);
            if(!std::isfinite(clip.gain)){failure="Invalid scene clip gain";break;}
            if(!reader->read(&clip.audio,0,(int)length,start,true,true)){failure="Scene audio decode failed";break;}
            prepared->mask|=1u<<(unsigned)clip.channelSlot;prepared->bytes+=(size_t)length*2*sizeof(float);
            prepared->clips.push_back(std::move(clip));
        }
        if(prepared->clips.empty()&&failure.isEmpty())failure="Scene has no clips";
        juce::MessageManager::callAsync([this,slot,generation,prepared,definition,failure,alive]
        {
            if(!alive->load()||musicalSceneGeneration[(size_t)slot]!=generation)return;
            if(failure.isNotEmpty()){musicalScenes.setState(slot,SceneLaunchState::failed);musicalSceneDetails[(size_t)slot]=failure;return;}
            if(prepared->bytes+musicalScenes.residentBytesExcluding(slot)>128u*1024u*1024u
               ||!musicalScenes.publish(slot,prepared))
            {musicalScenes.setState(slot,SceneLaunchState::failed);musicalSceneDetails[(size_t)slot]="Scene memory busy; prepare again";return;}
            const auto scenes=apvts.state.getChildWithName("MUSICAL_SCENES");
            for(int i=0;i<scenes.getNumChildren();++i)if((int)scenes.getChild(i).getProperty("slot",-1)==slot)
            {
                auto scene=scenes.getChild(i);
                for(int c=0;c<scene.getNumChildren()&&c<definition.getNumChildren();++c)
                    scene.getChild(c).setProperty("mediaId",definition.getChild(c).getProperty("mediaId"),nullptr);
            }
            musicalSceneDetails[(size_t)slot]="Prepared - tempo changes repitch this printed phrase";
        });
        return juce::ThreadPoolJob::jobHasFinished;
    }));
}

bool MainPluginProcessor::queueMusicalScene(int slot,int quantum)
{
    const auto s=musicalScenes.getState(slot);
    if(s!=SceneLaunchState::prepared&&s!=SceneLaunchState::cancelled)return false;
    const auto* prepared=musicalScenes.prepared(slot);if(!prepared)return false;
    for(const auto& clip:prepared->clips)
        if(channelIdForSlot(clip.channelSlot)!=clip.channelId)return false;
    stopArrangement();
    stemdeck::events::Scope scope;scope.kind=stemdeck::events::ScopeKind::master;
    eventDispatcher->dispatchParam(scope,stemdeck::events::ParamId::musicalSceneQueue,juce::jlimit(1,32,quantum),
                                  stemdeck::events::GestureFlag::none,(std::uint32_t)slot,(std::uint64_t)prepared->id.hashCode64());
    logPerformanceEvent(recordingSampleCounter.load(),"scene_queue",{},"slot",juce::String(slot),{},prepared->id);
    return musicalScenes.getState(slot)==SceneLaunchState::queued;
}
void MainPluginProcessor::cancelMusicalScene(int slot)
{
    if(!juce::isPositiveAndBelow(slot,numMusicalScenes))return;
    if(musicalScenes.getState(slot)==SceneLaunchState::preparing)
    {
        ++musicalSceneGeneration[(size_t)slot];musicalScenes.publish(slot,{});
        musicalScenes.setState(slot,SceneLaunchState::cancelled);musicalSceneDetails[(size_t)slot]="Preparation cancelled";
    }
    stemdeck::events::Scope scope;scope.kind=stemdeck::events::ScopeKind::master;
    eventDispatcher->dispatchParam(scope,stemdeck::events::ParamId::musicalSceneCancel,1,stemdeck::events::GestureFlag::none,(std::uint32_t)slot);
}
void MainPluginProcessor::stopMusicalScenes()
{
    stemdeck::events::Scope scope;scope.kind=stemdeck::events::ScopeKind::master;
    eventDispatcher->dispatchParam(scope,stemdeck::events::ParamId::musicalSceneCancel,1,stemdeck::events::GestureFlag::none,numMusicalScenes);
}
MainPluginProcessor::MusicalSceneState MainPluginProcessor::getMusicalSceneState(int slot) const
{
    MusicalSceneState result;if(!juce::isPositiveAndBelow(slot,numMusicalScenes))return result;
    const auto scene=getMusicalSceneDefinition(slot);result.state=musicalScenes.getState(slot);
    result.name=scene.getProperty("name").toString();result.clipCount=scene.getNumChildren();
    result.detail=musicalSceneDetails[(size_t)slot];result.launchSample=musicalScenes.launchSample(slot);return result;
}
void MainPluginProcessor::serviceSceneLaunches()
{
    musicalScenes.collectRetired();
    stemdeck::MusicalSceneEngine::Launch launch;
    while(musicalScenes.popLaunch(launch))
    {
        capturedSceneLaunches.push_back(launch);
        logPerformanceEvent(launch.atSample,stemdeck::perflog::sceneLaunch,{},"slot",juce::String(launch.slot),{},
                            "beat="+juce::String(launch.beat,9));
    }
}
