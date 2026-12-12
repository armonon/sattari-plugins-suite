#include "PluginProcessor.h"
#include <sattari_audio_core/SattariParameters.h>
#include "SubConjurerAnalysisFeed.h"
#include "PluginEditor.h"

namespace
{
constexpr float twoPi = juce::MathConstants<float>::twoPi;
constexpr int kRealtimeScratchReserve = 8192;

float clampHz (float hz)
{
    return juce::jlimit (25.0f, 160.0f, hz);
}

float softClip (float x)
{
    return std::tanh (x);
}
}

SubConjurerAudioProcessor::SubConjurerAudioProcessor()
    : AudioProcessor (BusesProperties()
        .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
        .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "PARAMETERS", createParameterLayout())
{
    registerFactoryPresets();
}

// Factory presets: real parameter values. Only listed params are set; anything
// omitted keeps its default. Presets shape the sub tone/character; Tuning, Lock
// Note and Follow Song Key are left untouched so the sub keeps the user's key.
void SubConjurerAudioProcessor::registerFactoryPresets()
{
    using PV = sattari::presets::SattariPresetManager::PresetValues;

    // mode: 0=Clean 1=Power 2=Deep 3=808 4=Perc-to-Sub   (octave int 0..3)
    presetBank.addFactoryPreset ("Clean Sub",
        PV{ {"mode", 0}, {"octave", 1}, {"amount", 0.8f}, {"dry", 0.5f}, {"richness", 0.1f},
            {"glide", 0.15f}, {"saturation", 0.1f}, {"attack", 0.008f}, {"release", 0.18f}, {"subonly", 0} });
    presetBank.addFactoryPreset ("Power Bass",
        PV{ {"mode", 1}, {"octave", 1}, {"amount", 1.0f}, {"dry", 0.35f}, {"richness", 0.4f},
            {"glide", 0.2f}, {"saturation", 0.35f}, {"attack", 0.006f}, {"release", 0.2f}, {"subonly", 0} });
    presetBank.addFactoryPreset ("Deep Rumble",
        PV{ {"mode", 2}, {"octave", 0}, {"amount", 1.0f}, {"dry", 0.2f}, {"richness", 0.2f},
            {"glide", 0.3f}, {"saturation", 0.2f}, {"attack", 0.012f}, {"release", 0.35f}, {"subonly", 0} });
    presetBank.addFactoryPreset ("808 Boom",
        PV{ {"mode", 3}, {"octave", 1}, {"amount", 1.1f}, {"dry", 0.25f}, {"richness", 0.35f},
            {"glide", 0.3f}, {"saturation", 0.45f}, {"attack", 0.005f}, {"release", 0.5f}, {"subonly", 0} });
    presetBank.addFactoryPreset ("Perc Sub",
        PV{ {"mode", 4}, {"octave", 1}, {"amount", 0.9f}, {"dry", 0.3f}, {"richness", 0.3f},
            {"glide", 0.05f}, {"saturation", 0.3f}, {"attack", 0.003f}, {"release", 0.12f}, {"subonly", 0} });
    presetBank.addFactoryPreset ("Warm Saturated",
        PV{ {"mode", 1}, {"octave", 1}, {"amount", 0.95f}, {"dry", 0.3f}, {"richness", 0.5f},
            {"glide", 0.2f}, {"saturation", 0.6f}, {"attack", 0.008f}, {"release", 0.25f}, {"subonly", 0} });
    presetBank.addFactoryPreset ("Sub Only",
        PV{ {"mode", 2}, {"octave", 0}, {"amount", 1.0f}, {"dry", 0.0f}, {"richness", 0.25f},
            {"glide", 0.25f}, {"saturation", 0.2f}, {"attack", 0.008f}, {"release", 0.22f}, {"subonly", 1} });
}

juce::AudioProcessorValueTreeState::ParameterLayout SubConjurerAudioProcessor::createParameterLayout()
{
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;

    params.push_back (std::make_unique<juce::AudioParameterChoice> ("mode", "Mode",
        juce::StringArray { "Clean", "Power", "Deep", "808", "Perc-to-Sub", "Enhance" }, enhanceMode));
    params.push_back (std::make_unique<juce::AudioParameterChoice> ("tuning", "Tuning",
        juce::StringArray { "Follow Pitch", "Lock Note", "MIDI Note" }, 1));
    params.push_back (std::make_unique<juce::AudioParameterChoice> ("note", "Lock Note",
        juce::StringArray { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }, 9));
    // Cross-plugin session bus: when on, the locked sub note follows the song key
    // published by Sattari Key (or any Sattari publisher), so the sub always sits
    // in the current key without manual retuning. With no published key it uses the
    // note heard on this track. Default ON, so nobody has to know the key; the editor
    // greys the manual Lock Note meanwhile. Saved sessions keep their own setting.
    params.push_back (std::make_unique<sattari::parameters::Bool> ("followKey", "Follow Song Key", true));
    params.push_back (std::make_unique<juce::AudioParameterInt> ("octave", "Octave", 0, 3, 1));
    params.push_back (std::make_unique<juce::AudioParameterFloat> ("amount", "Sub Amount",
        juce::NormalisableRange<float> (0.0f, 1.5f, 0.001f), 0.9f));
    params.push_back (std::make_unique<juce::AudioParameterFloat> ("dry", "Dry Mix",
        juce::NormalisableRange<float> (0.0f, 1.0f, 0.001f), 0.35f));
    params.push_back (std::make_unique<juce::AudioParameterFloat> ("richness", "Harmonics",
        juce::NormalisableRange<float> (0.0f, 1.0f, 0.001f), 0.28f));
    params.push_back (std::make_unique<juce::AudioParameterFloat> ("glide", "Glide",
        juce::NormalisableRange<float> (0.0f, 1.0f, 0.001f), 0.20f));
    params.push_back (std::make_unique<juce::AudioParameterFloat> ("saturation", "Saturation",
        juce::NormalisableRange<float> (0.0f, 1.0f, 0.001f), 0.25f));
    params.push_back (std::make_unique<juce::AudioParameterFloat> ("attack", "Attack",
        juce::NormalisableRange<float> (0.001f, 0.100f, 0.001f), 0.008f));
    params.push_back (std::make_unique<juce::AudioParameterFloat> ("release", "Release",
        juce::NormalisableRange<float> (0.030f, 0.800f, 0.001f), 0.180f));
    params.push_back (std::make_unique<juce::AudioParameterFloat> ("limiter", "Limiter Ceiling",
        juce::NormalisableRange<float> (0.25f, 0.98f, 0.001f), 0.82f));
    params.push_back (std::make_unique<sattari::parameters::Bool> ("subonly", "Sub Only", false));

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        "punch", "Punch", juce::NormalisableRange<float> (0.0f, 1.0f, 0.001f), 0.0f));
    return { params.begin(), params.end() };
}

void SubConjurerAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;
    oscillatorPhase = 0.0f;
    envelopeFollower.prepare (currentSampleRate);
    smoothedHz = 55.0f;
    targetHz = 55.0f;
    midiTargetHz = 55.0f;
    followTargetHz = 55.0f;
    limiterState = 1.0f;
    bodyState.fill (0.0f);
    for (auto& follower : punchFast) follower.prepare (sampleRate, 1.5f, 25.0f);
    for (auto& follower : punchSlow) follower.prepare (sampleRate, 24.0f, 25.0f);
    bodyCoefficient = 1.0f - std::exp (-twoPi * 160.0f / (float) sampleRate);
    limiterHold = 0;
    limiterHoldSamples = (int) (sampleRate * 0.025);
    lowBand.prepare (sampleRate);
    hits.prepare (sampleRate);
    strongLow.prepare (sampleRate);
    steadyPitch.reset();
    trackNote.reset();
    hitPolarity = 0.0f;
    sinceHit = -1;
    hitWindow = (int) (sampleRate * 0.05);
    hitFade = 1.0f;
    hitFadeStep = 1.0f / (float) (sampleRate * 0.008);
    monoScratch.resize ((size_t) juce::jmax (kRealtimeScratchReserve, juce::jmax (samplesPerBlock, 32)));
    sessionReader.start();   // poll the cross-plugin session bus off the audio thread

    // Shared detector with a long low-frequency window (>= one period down to 25 Hz);
    // ~90 ms so the 25 Hz floor still gets a couple of periods inside the window.
    pitchDetector.prepare (sampleRate, 25.0f, 160.0f, 0.090f);
    analysisAccumulator = 0;
    analysisHop = juce::jmax (16, (int) (sampleRate * 0.0105));   // same pace at every sample rate and buffer size

    for (auto* ramp : { &amountRamp, &dryRamp, &richnessRamp, &saturationRamp, &ceilingRamp, &punchRamp })
        ramp->reset (sampleRate, 0.02);
    updateRampTargets();
    for (auto* ramp : { &amountRamp, &dryRamp, &richnessRamp, &saturationRamp, &ceilingRamp, &punchRamp })
        ramp->setCurrentAndTargetValue (ramp->getTargetValue());

    // Recovery after the hold. The hold spans half a cycle of the lowest note, so the
    // gain stays put inside each wave instead of bending it.
    limiterRecoveryCoeff = 1.0f - std::exp (-1.0f / (float) (sampleRate * 0.08));
}

void SubConjurerAudioProcessor::updateRampTargets()
{
    const auto value = [this] (const char* id) { return apvts.getRawParameterValue (id)->load(); };
    amountRamp.setTargetValue (value ("amount"));
    dryRamp.setTargetValue (value ("subonly") > 0.5f ? 0.0f : value ("dry"));
    richnessRamp.setTargetValue (value ("richness"));
    saturationRamp.setTargetValue (value ("saturation"));
    ceilingRamp.setTargetValue (value ("limiter"));
    punchRamp.setTargetValue (value ("punch"));
}

bool SubConjurerAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto& in = layouts.getMainInputChannelSet();
    const auto& out = layouts.getMainOutputChannelSet();
    return (in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo()) && in == out;
}

float SubConjurerAudioProcessor::midiNoteToHz (int note) const
{
    return 440.0f * std::pow (2.0f, (float) (note - 69) / 12.0f);
}

int SubConjurerAudioProcessor::noteNameToMidi (int index) const
{
    const int octave = (int) *apvts.getRawParameterValue ("octave");
    return 12 * (octave + 1) + index;
}

void SubConjurerAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    midiLearn.processMidi (midi);

    // Work in short chunks, so pitch tracking behaves the same at every buffer size.
    const int total = buffer.getNumSamples(), channels = buffer.getNumChannels();
    float inputPeak = 0.0f, outputPeak = 0.0f;
    auto event = midi.begin();
    for (int start = 0; start < total;)
    {
        const int length = juce::jmin (total - start, analysisHop - analysisAccumulator);
        for (; event != midi.end() && (*event).samplePosition < start + length; ++event)
            if ((*event).getMessage().isNoteOn())
                midiTargetHz = midiNoteToHz ((*event).getMessage().getNoteNumber());
        juce::AudioBuffer<float> chunk (buffer.getArrayOfWritePointers(), channels, start, length);
        processChunk (chunk);
        const auto state = uiState.load();
        inputPeak = juce::jmax (inputPeak, state.inputPeak);
        outputPeak = juce::jmax (outputPeak, state.outputPeak);
        start += length;
    }
    if (total > 0)
    {
        auto state = uiState.load();
        state.inputPeak = inputPeak;
        state.outputPeak = outputPeak;
        uiState.store (state);
    }
}

void SubConjurerAudioProcessor::processChunk (juce::AudioBuffer<float>& buffer)
{
    const int numSamples = buffer.getNumSamples();
    const int numChannels = buffer.getNumChannels();

    const int mode = (int) *apvts.getRawParameterValue ("mode");
    const int tuning = (int) *apvts.getRawParameterValue ("tuning");
    const float attack = *apvts.getRawParameterValue ("attack");
    const float release = *apvts.getRawParameterValue ("release");
    const float glide = *apvts.getRawParameterValue ("glide");
    updateRampTargets();

    if (mode == enhanceMode)
    {
        float inputPeak = 0.0f, outputPeak = 0.0f;
        for (int i = 0; i < numSamples; ++i)
        {
            const float blend = (1.0f - dryRamp.getNextValue()) * amountRamp.getNextValue();
            const float definition = richnessRamp.getNextValue() * blend * 0.22f;
            const float saturation = saturationRamp.getNextValue();
            const float ceiling = ceilingRamp.getNextValue();
            const float drive = 1.0f + 3.0f * saturation;
            const float punch = punchRamp.getNextValue() * (1.0f - dryRamp.getCurrentValue());
            float mixedPeak = 0.0f;
            for (int ch = 0; ch < numChannels; ++ch)
            {
                auto* output = buffer.getWritePointer (ch);
                const float input = output[i];
                auto& body = bodyState[(size_t) ch];
                body += bodyCoefficient * (input - body);
                const auto channel = (size_t) ch;
                const float fast = punchFast[channel].processRectified (input);
                const float slow = punchSlow[channel].processRectified (input);
                const float transient = juce::jlimit (0.0f, 1.0f, (fast - slow) / (fast + 0.015f));
                const float shaped = input * (1.0f + 0.8f * punch * transient) + 0.85f * blend * body;
                const float warmed = 1.25f * std::tanh (drive * shaped) / drive;
                output[i] = shaped + blend * saturation * (warmed - shaped)
                          + definition * (input - body);
                inputPeak = juce::jmax (inputPeak, std::abs (input));
                mixedPeak = juce::jmax (mixedPeak, std::abs (output[i]));
            }
            limiterState = juce::jmin (limiterState + limiterRecoveryCoeff * (1.0f - limiterState),
                                       ceiling / juce::jmax (ceiling, mixedPeak));
            for (int ch = 0; ch < numChannels; ++ch)
            {
                auto* output = buffer.getWritePointer (ch);
                output[i] *= limiterState;
                outputPeak = juce::jmax (outputPeak, std::abs (output[i]));
            }
        }
        uiState.store ({ 0.0f, 0.0f, limiterState, inputPeak, outputPeak, 0 });
        return;
    }
    bodyState.fill (0.0f);
    for (auto& follower : punchFast) follower.reset();
    for (auto& follower : punchSlow) follower.reset();

    // Feed this block's mono sum into the shared low-frequency pitch detector.
    // Host callbacks may exceed the prepareToPlay estimate. Consume all input in
    // bounded chunks without growing storage on the audio thread.
    sattari::subconjurer::feedPitchInput (buffer.getArrayOfReadPointers(), numChannels, numSamples,
                                        monoScratch.data(), (int) monoScratch.size(), pitchDetector);

    const bool autoNote = tuning == 1 && apvts.getRawParameterValue ("followKey")->load() > 0.5f;
    int songRoot = -1;
    if (autoNote)
        if (const auto s = sessionReader.current(); s.valid)
            songRoot = s.root;

    // Re-estimate the fundamental on a decimated schedule (analysis is O(window*lags)),
    // only where something uses it, and only while there is low end to measure.
    // Between readings the last accepted pitch holds.
    analysisAccumulator += numSamples;
    if (analysisAccumulator >= analysisHop)
    {
        analysisAccumulator = 0;
        if ((tuning == 0 || (autoNote && songRoot < 0)) && strongLow.active())
        {
            const auto detected = pitchDetector.analyse (0.22f);
            if (! detected.voiced)
                steadyPitch.reset();
            else if (steadyPitch.accept (detected.frequencyHz, detected.confidence))
            {
                // Octave-continuity guard: fold an estimate that leaps more than about
                // a fifth back toward the running pitch, so a mis-detection does not
                // jump an octave.
                const float folded = sattari::dsp::foldToOctaveNear (detected.frequencyHz, followTargetHz);
                // Ease into small corrections, so equal kicks do not wobble; jump to new notes.
                const bool sameNote = std::abs (std::log2 (folded / followTargetHz)) < 50.0f / 1200.0f;
                followTargetHz += (sameNote ? 0.2f : 1.0f) * (folded - followTargetHz);
                trackNote.hear (detected.frequencyHz);
            }
        }
    }

    float wantedHz = followTargetHz;
    int noteSource = 0;
    if (tuning == 1)
    {
        int lockNote = (int) *apvts.getRawParameterValue ("note");
        if (songRoot >= 0)                  { lockNote = songRoot;  noteSource = 1; }
        else if (autoNote && trackNote.current() >= 0) { lockNote = trackNote.current(); noteSource = 2; }
        wantedHz = midiNoteToHz (noteNameToMidi (lockNote));
    }
    else if (tuning == 2)
        wantedHz = midiTargetHz;

    if (mode == 2) wantedHz *= 0.5f;       // Deep
    if (wantedHz < 25.0f) wantedHz *= 2.0f; // infrasonic guardrail
    targetHz = clampHz (wantedHz);

    envelopeFollower.setTimes (attack * 1000.0f, release * 1000.0f);
    // Time-based portamento toward the target pitch (glide=0 ~ instant, 1 ~ 300 ms),
    // glided per sample so pitch changes sweep smoothly instead of stepping per block.
    const float glideTime = 0.001f + glide * 0.30f;
    const float glideCoeff = 1.0f - std::exp (-1.0f / (float) (currentSampleRate * glideTime));
    const float modeDrive = mode == 0 ? 0.9f : mode == 1 ? 1.25f : mode == 3 ? 1.45f : 1.1f;
    const float harmonic2Scale = mode == 0 ? 0.10f : 0.22f;
    const float harmonic3Scale = mode == 3 ? 0.16f : 0.08f;
    // Parallel saturation keeps low settings mostly clean instead of replacing
    // the whole sub with a heavily driven waveform. 808 mode still leans harder.
    const float satScale = mode == 3 ? 5.0f : 3.0f;
    float satK = 1.0f + saturationRamp.getCurrentValue() * satScale;
    float satNorm = std::tanh (satK);
    float inputPeak = 0.0f;
    float outputPeak = 0.0f;
    float lastEnvelope = 0.0f;

    for (int i = 0; i < numSamples; ++i)
    {
        const float amount = amountRamp.getNextValue();
        const float dryMix = dryRamp.getNextValue();
        const float richness = richnessRamp.getNextValue();
        const float ceiling = ceilingRamp.getNextValue();
        if (saturationRamp.isSmoothing())
        {
            satK = 1.0f + saturationRamp.getNextValue() * satScale;
            satNorm = std::tanh (satK);
        }
        const float saturation = saturationRamp.getCurrentValue();

        // The analysis scratch now holds only the last chunk. Read this frame's
        // original channels before writing any output, preserving the previous
        // mono sum and envelope for the whole callback.
        float monoInput = 0.0f;
        for (int ch = 0; ch < numChannels; ++ch)
            monoInput += buffer.getReadPointer (ch)[i] / (float) numChannels;
        const float low = lowBand.process (monoInput);
        strongLow.process (low);
        const float envelope = envelopeFollower.processRectified (low);
        lastEnvelope = envelope;
        inputPeak = juce::jmax (inputPeak, std::abs (monoInput));

        smoothedHz += glideCoeff * (targetHz - smoothedHz);
        const float phaseInc = twoPi * smoothedHz / (float) currentSampleRate;
        oscillatorPhase += phaseInc;
        if (oscillatorPhase >= twoPi)
            oscillatorPhase -= twoPi;

        const auto tone = [=] (float phase)
        {
            return std::sin (phase) + richness * harmonic2Scale * std::sin (2.0f * phase)
                                    + richness * harmonic3Scale * std::sin (3.0f * phase);
        };
        if (hits.process (monoInput))
        {
            sinceHit = 0;
            lowAtHit = strongLow.level();
            const float side = hits.positive() ? 1.0f : -1.0f;
            hitPolarity += (hitPolarity == 0.0f ? 1.0f : 0.2f) * (side - hitPolarity);
        }
        // Restart the cycle only for hits that bring real low end: a snare over a
        // ringing sub must leave it alone. That shows a little after the hit starts,
        // so continue from where a cycle begun at the hit would be by now. The side
        // is the one hits usually start on: one odd reading must not flip the sub.
        if (sinceHit >= 0)
        {
            if (strongLow.active() && strongLow.level() > 1.5f * lowAtHit + 0.02f)
            {
                fadingPhase = oscillatorPhase;
                oscillatorPhase = std::fmod (phaseInc * (float) sinceHit + (hitPolarity >= 0.0f ? 0.0f : juce::MathConstants<float>::pi), twoPi);
                hitFade = 0.0f;
                sinceHit = -1;
            }
            else if (++sinceHit > hitWindow)
                sinceHit = -1;
        }
        float sub = tone (oscillatorPhase);
        if (hitFade < 1.0f)   // short crossfade from the old cycle, so a new hit does not click
        {
            fadingPhase += phaseInc;
            if (fadingPhase >= twoPi) fadingPhase -= twoPi;
            sub = hitFade * sub + (1.0f - hitFade) * tone (fadingPhase);
            hitFade = juce::jmin (1.0f, hitFade + hitFadeStep);
        }
        sub = softClip (sub * modeDrive) * envelope * amount * 2.2f;
        if (saturation > 0.0f)
        {
            const float driven = std::tanh (sub * satK) / satNorm;
            sub += saturation * (driven - sub);
        }

        // Limit the actual dry+sub mix, not just the synth layer. The previous
        // path added dry after limiting and then hard-clipped at +/-0.98, which
        // produced flat-topped, static-like output on hot material.
        float mixedPeak = 0.0f;
        for (int ch = 0; ch < numChannels; ++ch)
        {
            const float dry = buffer.getReadPointer (ch)[i] * dryMix;
            mixedPeak = juce::jmax (mixedPeak, std::abs (dry + sub));
        }
        const float needed = mixedPeak > ceiling ? ceiling / (mixedPeak + 1.0e-9f) : 1.0f;
        if (needed < 1.0f && needed <= limiterState * 1.1f)
        {
            limiterState = juce::jmin (limiterState, needed);
            limiterHold = limiterHoldSamples;
        }
        else if (limiterHold > 0)
            --limiterHold;
        else
            limiterState += limiterRecoveryCoeff * (1.0f - limiterState);

        for (int ch = 0; ch < numChannels; ++ch)
        {
            auto* out = buffer.getWritePointer (ch);
            const float dry = out[i] * dryMix;
            out[i] = (dry + sub) * limiterState;
            outputPeak = juce::jmax (outputPeak, std::abs (out[i]));
        }
    }

    uiState.store ({
        smoothedHz,
        lastEnvelope,
        limiterState,
        inputPeak,
        outputPeak,
        noteSource
    });
}

juce::AudioProcessorEditor* SubConjurerAudioProcessor::createEditor()
{
    return new SubConjurerAudioProcessorEditor (*this);
}

void SubConjurerAudioProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    midiLearn.saveTo (state);
    std::unique_ptr<juce::XmlElement> xml (state.createXml());
    copyXmlToBinary (*xml, destData);
}

void SubConjurerAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xml (getXmlFromBinary (data, sizeInBytes));
    if (xml && xml->hasTagName (apvts.state.getType()))
    {
        auto state = juce::ValueTree::fromXml (*xml);
        midiLearn.loadFrom (state);
        apvts.replaceState (state);
    }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new SubConjurerAudioProcessor();
}
