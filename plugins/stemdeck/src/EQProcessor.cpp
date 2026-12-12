#include "EQProcessor.h"

namespace
{
float makeOnePoleCoeff (double sampleRate, float hz)
{
    return juce::jlimit (0.001f, 0.999f, 1.0f - std::exp (-2.0f * juce::MathConstants<float>::pi * hz / (float) sampleRate));
}
}

void EQProcessor::prepare (double sampleRate, int)
{
    lowCoeff = makeOnePoleCoeff (sampleRate, 220.0f);
    highCoeff = makeOnePoleCoeff (sampleRate, 6000.0f);
    reset();
}

void EQProcessor::reset()
{
    for (auto& s : state)
        s = {};
}

float EQProcessor::dbToGain (float db)
{
    return juce::Decibels::decibelsToGain (juce::jlimit (-24.0f, 12.0f, db));
}

float EQProcessor::processOne (float input, ChannelState& s, float lowGain, float midGain, float highGain)
{
    s.lowState  += lowCoeff  * (input - s.lowState);
    s.highState += highCoeff * (input - s.highState);

    // The three bands add up to the input exactly, and only the CHANGE to each band is
    // added to it. With every knob at zero the output is the input, bit for bit. The
    // earlier version blended in a second, narrower mid band and so took up to 1.9 dB
    // off every track with the EQ untouched.
    const float low  = s.lowState;
    const float high = input - s.highState;
    const float mid  = s.highState - s.lowState;
    return input + low * (lowGain - 1.0f) + mid * (midGain - 1.0f) + high * (highGain - 1.0f);
}

void EQProcessor::processSample (float& left, float& right, float lowDb, float midDb, float highDb)
{
    const std::array<float, 3> values { lowDb, midDb, highDb };
    for (size_t band = 0; band < values.size(); ++band)
        if (std::abs (values[band] - cachedDb[band]) > 0.0f)
        {
            cachedDb[band] = values[band];
            cachedGain[band] = dbToGain (values[band]);
        }
    left = processOne (left, state[0], cachedGain[0], cachedGain[1], cachedGain[2]);
    right = processOne (right, state[1], cachedGain[0], cachedGain[1], cachedGain[2]);
}
