// SPDX-License-Identifier: AGPL-3.0-or-later
#include "PluginProcessor.h"
#include "PluginEditor.h"

using namespace ve;

VocalEngineProcessor::VocalEngineProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, &undoManager, "VocalEngine", createLayout())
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

    loadPreset (0);
    undoManager.clearUndoHistory();
}

bool VocalEngineProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto in = layouts.getMainInputChannelSet(), out = layouts.getMainOutputChannelSet();
    const bool inOk = in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo();
    const bool outOk = out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo();
    return inOk && outOk;
}

void VocalEngineProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    sr = sampleRate;
    gate.prepare (sr);
    pitch.prepare (sr, std::max (samplesPerBlock, controlChunk));
    presence.prepare (sr);
    impact.prepare (sr);
    texture.prepare (sr);
    doubler.prepare (sr);
    space.prepare (sr);
    analyzer.prepare (sr);

    mixLookahead = (int) std::round (sr * 0.0015);
    limiter.prepare (sr, mixLookahead);
    bypassL.prepare (4096);
    bypassR.prepare (4096);
    gainCoef = poleCoef (sr, 20.0);

    sampleCounter = 0;
    firstControl = true;
    activeQuality = -1;
    applyQuality ((int) qualityParam->load());
}

int VocalEngineProcessor::getLatencyForQuality (int quality) const
{
    return pitch.getLatency() + texture.getLatency() + (quality == QualityMix ? mixLookahead : 0);
}

void VocalEngineProcessor::applyQuality (int quality)
{
    activeQuality = quality;
    limiter.setLookahead (quality == QualityMix ? mixLookahead : 0);
    bypassL.reset();
    bypassR.reset();
    setLatencySamples (getLatencyForQuality (quality));
}

void VocalEngineProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int numIn = getTotalNumInputChannels();
    const int numOut = getTotalNumOutputChannels();
    const int n = buffer.getNumSamples();

    if (numIn == 0 || numOut == 0 || n == 0)
    {
        buffer.clear();
        return;
    }

    if (auto* playHead = getPlayHead())
        if (auto position = playHead->getPosition())
            if (auto hostBpm = position->getBpm())
                bpm = *hostBpm;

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
        processRun (inL + pos, inR + pos, outL + pos, outR != nullptr ? outR + pos : nullptr, len);
        sampleCounter += len;
        pos += len;

        if (sampleCounter % controlChunk == 0)
            analyzer.finishChunk (pitch, expression);
    }

    for (int ch = 2; ch < numOut; ++ch)
        buffer.clear (ch, 0, n);
}

void VocalEngineProcessor::updateControl()
{
    const auto& presets = factoryPresets();
    const auto& preset = presets[(size_t) juce::jlimit (0, (int) presets.size() - 1, currentPreset.load())];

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
    expression = expressionParam->load();

    // Performance Map: bilinear blend of the four corners, relative to the home position.
    const float x = analyzer.getDotX(), y = analyzer.getDotY();
    auto blend = [&] (auto get, float px, float py)
    {
        return get (preset.corners[WhisperRap]) * (1 - px) * (1 - py) + get (preset.corners[WhisperSung]) * px * (1 - py)
             + get (preset.corners[ProjectedRap]) * (1 - px) * py + get (preset.corners[ProjectedSung]) * px * py;
    };
    auto offset = [&] (auto get) { return blend (get, x, y) - blend (get, PerformanceAnalyzer::homeX, PerformanceAnalyzer::homeY); };

    std::array<float, NumKnobs> eff {};
    for (int k = 0; k < NumKnobs; ++k)
    {
        const float delta = locked[(size_t) k] ? 0.0f : offset ([k] (const Corner& c) { return c.knob[(size_t) k]; });
        eff[(size_t) k] = juce::jlimit (0.0f, 1.0f, knobSmoothed[(size_t) k] + delta);
        effectiveKnobs[(size_t) k].store (eff[(size_t) k], std::memory_order_relaxed);
    }

    auto s = computeSettings (preset, eff);
    if (! locked[Space])
    {
        at (s, EP::ReverbDuck) += offset ([] (const Corner& c) { return c.reverbDuck; });
        at (s, EP::DelayDuck)  += offset ([] (const Corner& c) { return c.delayDuck; });
        at (s, EP::DelaySend)  += offset ([] (const Corner& c) { return c.delaySend; });
    }

    // Space modes shape the room around the same knob mapping.
    SpaceProcessor::Settings sp;
    sp.mode = modes[Space];
    sp.reverbSend = at (s, EP::ReverbSend);
    sp.size = at (s, EP::ReverbSize);
    sp.damp = at (s, EP::ReverbDamp);
    sp.preDelayMs = at (s, EP::PreDelayMs);
    sp.delaySend = std::max (0.0f, at (s, EP::DelaySend));
    sp.feedback = at (s, EP::DelayFeedback);
    sp.reverbDuck = at (s, EP::ReverbDuck);
    sp.delayDuck = at (s, EP::DelayDuck);
    sp.bpm = bpm;
    switch (sp.mode)
    {
        case SpaceRoom:       sp.size *= 0.55f; sp.preDelayMs *= 0.5f; break;
        case SpaceHall:       sp.size = 0.5f + 0.5f * sp.size; break;
        case SpaceEcho:       sp.reverbSend *= 0.4f; sp.delaySend = std::max (sp.delaySend * 2.2f, sp.reverbSend); sp.feedback += 0.1f; break;
        case SpaceAtmosphere: sp.size = 0.7f + 0.3f * sp.size; sp.damp += 0.2f; sp.preDelayMs += 30.0f; break;
        default: break;
    }
    space.setSettings (sp);

    pitch.setParams (at (s, EP::Correction), at (s, EP::RetuneMs), at (s, EP::Humanize),
                     (int) keyParam->load(), scaleMask ((int) scaleParam->load()), modes[Lock]);
    presence.set (at (s, EP::HpfHz), at (s, EP::BodyDb), at (s, EP::MudDb), at (s, EP::PresenceDb), at (s, EP::AirDb),
                  at (s, EP::Deess), modes[Presence]);
    impact.setParams (modes[Impact], at (s, EP::CompThreshDb), at (s, EP::CompRatio), at (s, EP::ParallelMix), at (s, EP::TransientAmt));
    texture.setParams (modes[Texture], at (s, EP::Drive), at (s, EP::SatMix), at (s, EP::LoFi));
    doubler.setParams (modes[Layers] == LayersOff ? 0.0f : at (s, EP::DoubleMix), at (s, EP::DoubleWidth),
                       at (s, EP::DoubleDetune), at (s, EP::DoubleDelayMs));

    inGainTarget = dbToGain (inGainParam->load());
    outGainTarget = dbToGain (outGainParam->load());
    bypassTarget = bypassParam->load() > 0.5f ? 1.0f : 0.0f;
    if (firstControl)
    {
        inGain = inGainTarget;
        outGain = outGainTarget;
        bypassMix = bypassTarget;
    }

    dotX.store (x, std::memory_order_relaxed);
    dotY.store (y, std::memory_order_relaxed);
    activity.store (analyzer.getActivity(), std::memory_order_relaxed);
    firstControl = false;
}

void VocalEngineProcessor::processRun (const float* inL, const float* inR, float* outL, float* outR, int n)
{
    float main[controlChunk], dblL[controlChunk], dblR[controlChunk], revIn[controlChunk];
    float wetL[controlChunk], wetR[controlChunk], dryL[controlChunk], dryR[controlChunk];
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

    gate.process (main, n, -55.0f);
    pitch.process (main, n);
    presence.process (main, n);
    impact.process (main, n);
    texture.process (main, n);
    doubler.process (main, dblL, dblR, n);

    for (int i = 0; i < n; ++i)
        revIn[i] = main[i] + 0.5f * (dblL[i] + dblR[i]);
    space.process (revIn, main, wetL, wetR, n, analyzer.getActivity());

    for (int i = 0; i < n; ++i)
    {
        outGain = outGainTarget + gainCoef * (outGain - outGainTarget);
        wetL[i] = (main[i] + dblL[i] + wetL[i]) * outGain;
        wetR[i] = (main[i] + dblR[i] + wetR[i]) * outGain;
    }
    limiter.process (wetL, wetR, n);

    // Bypass crossfades to the dry input, delayed to match the reported latency.
    const int latency = getLatencyForQuality (activeQuality);
    float outMax = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        bypassL.push (dryL[i]);
        bypassR.push (dryR[i]);
        bypassMix = bypassTarget + gainCoef * (bypassMix - bypassTarget);
        const float l = wetL[i] + bypassMix * (bypassL.read (latency) - wetL[i]);
        const float r = wetR[i] + bypassMix * (bypassR.read (latency) - wetR[i]);
        outMax = std::max (outMax, std::max (std::abs (l), std::abs (r)));
        if (outR != nullptr) { outL[i] = l; outR[i] = r; }
        else                 { outL[i] = 0.5f * (l + r); }
    }

    inPeak.store (std::max (inMax, inPeak.load (std::memory_order_relaxed) * 0.995f), std::memory_order_relaxed);
    outPeak.store (std::max (outMax, outPeak.load (std::memory_order_relaxed) * 0.995f), std::memory_order_relaxed);
}

void VocalEngineProcessor::loadPreset (int index)
{
    const auto& presets = factoryPresets();
    index = juce::jlimit (0, (int) presets.size() - 1, index);
    const auto& p = presets[(size_t) index];
    currentPreset.store (index);

    auto setParam = [this] (const char* id, float value)
    {
        if (auto* param = apvts.getParameter (id))
        {
            param->beginChangeGesture();
            param->setValueNotifyingHost (param->convertTo0to1 (value));
            param->endChangeGesture();
        }
    };

    for (int k = 0; k < NumKnobs; ++k)
    {
        setParam (knobIds[k], p.knobs[(size_t) k]);
        setParam (modeIds[k], (float) p.modes[(size_t) k]);
    }
    setParam (pid::expression, p.expression);
}

int VocalEngineProcessor::getNumPrograms()                    { return (int) factoryPresets().size(); }
int VocalEngineProcessor::getCurrentProgram()                 { return currentPreset.load(); }
void VocalEngineProcessor::setCurrentProgram (int index)      { loadPreset (index); }
const juce::String VocalEngineProcessor::getProgramName (int index)
{
    const auto& presets = factoryPresets();
    return juce::isPositiveAndBelow (index, (int) presets.size()) ? presets[(size_t) index].name : juce::String();
}

void VocalEngineProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    state.setProperty ("preset", currentPreset.load(), nullptr);
    state.setProperty ("version", "0.1.0", nullptr);
    if (auto xml = state.createXml())
        copyXmlToBinary (*xml, destData);
}

void VocalEngineProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (apvts.state.getType()))
        {
            auto tree = juce::ValueTree::fromXml (*xml);
            currentPreset.store (juce::jlimit (0, getNumPrograms() - 1, (int) tree.getProperty ("preset", 0)));
            apvts.replaceState (tree);
        }
}

juce::AudioProcessorParameter* VocalEngineProcessor::getBypassParameter() const
{
    return apvts.getParameter (pid::bypass);
}

void VocalEngineProcessor::storeSnapshot (int slot)
{
    if (! juce::isPositiveAndBelow (slot, (int) snapshots.size())) return;
    auto state = apvts.copyState();
    state.setProperty ("preset", currentPreset.load(), nullptr);
    snapshots[(size_t) slot] = state;
}

void VocalEngineProcessor::recallSnapshot (int slot)
{
    if (! hasSnapshot (slot)) return;
    auto state = snapshots[(size_t) slot].createCopy();
    currentPreset.store ((int) state.getProperty ("preset", 0));
    apvts.replaceState (state);
}

bool VocalEngineProcessor::hasSnapshot (int slot) const
{
    return juce::isPositiveAndBelow (slot, (int) snapshots.size()) && snapshots[(size_t) slot].isValid();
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
