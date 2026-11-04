// Diagnostic only: actual neural inference, never a default CTest contract.
// Generated audio measures execution/validity, not musical separation quality.
#include "NeuralStemEngine.h"
#include <JuceHeader.h>
#include <array>
#include <cmath>
#include <iostream>

namespace
{
void emit (std::initializer_list<std::pair<juce::Identifier, juce::var>> fields)
{
    auto* o = new juce::DynamicObject;
    for (const auto& f : fields)
        o->setProperty (f.first, f.second);

    std::cout << juce::JSON::toString (juce::var (o), true) << std::endl;
}

double now()
{
    return juce::Time::getMillisecondCounterHiRes();
}
}

int main (int argc, char** argv)
{
    if (argc < 2)
    {
        std::cerr << "Usage: StemDeckStemPerformanceProbe model.onnx [passes=2] [frames=308224]\n";
        return 2;
    }

    const juce::File model (argv[1]);
    const int passes = argc > 2 ? juce::String (argv[2]).getIntValue() : 2;
    const int frames = argc > 3 ? juce::String (argv[3]).getIntValue() : 308224;
    if (! model.existsAsFile() || passes < 1 || passes > 8 || frames < 16 || frames > 44100 * 60)
        return 2;

    const double origin = now(), sampleRate = 44100;
    emit ({ { "event", "start" },
            { "compiled", NeuralStemEngine::isCompiledIn() },
            { "fixture", "synthetic; no quality claim" },
            { "model_bytes", model.getSize() },
            { "frames", frames },
            { "sample_rate", sampleRate },
            { "passes", passes },
            { "requested_coreml", juce::SystemStats::getEnvironmentVariable ("SATTARI_STEMDECK_NEURAL_COREML", "0") } });
    if (! NeuralStemEngine::isCompiledIn())
        return 3;

    NeuralStemEngine engine;
    juce::String message;
    const auto loadStart = now();
    if (! engine.loadModel (model, message))
    {
        emit ({ { "event", "load_failed" },
                { "elapsed_ms", now() - origin },
                { "message", message } });
        return 4;
    }

    const auto loadMs = now() - loadStart;
    emit ({ { "event", "loaded" }, { "load_ms", loadMs }, { "message", message } });

    juce::AudioBuffer<float> input (2, frames);
    juce::Random rng (0x57eadec);
    for (int i = 0; i < frames; ++i)
    {
        const double t = i / sampleRate;
        const float beat = std::exp (-24 * std::fmod (t, .5));
        const float noise = (rng.nextFloat() * 2 - 1) * .025f * beat;
        input.setSample (0, i,
                         (float) (.12 * std::sin (2 * juce::MathConstants<double>::pi * 110 * t)
                                + .08 * std::sin (2 * juce::MathConstants<double>::pi * 440 * t)) + noise);
        input.setSample (1, i,
                         (float) (.12 * std::sin (2 * juce::MathConstants<double>::pi * 110 * t)
                                + .08 * std::sin (2 * juce::MathConstants<double>::pi * 554.365 * t)) + noise);
    }

    for (int pass = 0; pass < passes; ++pass)
    {
        // Time the public streaming operation, not an isolated ONNX Session::Run.
        // These timings include the engine's buffer preparation and output copies.
        // Model loading is reported separately; subsequent passes reuse its session.
        const auto begin = now();
        double firstMs = -1, worstMs = 0, previous = begin;
        int callbacks = 0, published = 0;
        bool finite = true;
        std::array<double, 4> energy {};
        juce::int64 values = 0;

        const bool ok = engine.separateStreaming (input, sampleRate, 0,
            [&] (int64_t start, const auto& d, const auto& b, const auto& m, const auto& v)
            {
                // The first timestamp precedes this callback's statistics. Later
                // callback intervals also include the previous statistics and log.
                const double at = now();
                if (callbacks == 0)
                    firstMs = at - begin;
                worstMs = juce::jmax (worstMs, at - previous);
                previous = at;
                ++callbacks;
                published += d.getNumSamples();

                std::array<const juce::AudioBuffer<float>*, 4> stems { &d, &b, &m, &v };
                for (int s = 0; s < 4; ++s)
                    for (int c = 0; c < 2; ++c)
                        for (int i = 0; i < stems[(size_t) s]->getNumSamples(); ++i)
                        {
                            const double x = stems[(size_t) s]->getSample (c, i);
                            finite &= std::isfinite (x);
                            energy[(size_t) s] += x * x;
                        }
                values += (juce::int64) d.getNumSamples() * 2;

                emit ({ { "event", "segment" },
                        { "pass", pass },
                        { "start_frame", (juce::int64) start },
                        { "frames", d.getNumSamples() },
                        { "first_segment_ms", firstMs },
                        { "time_from_probe_start_ms", at - origin } });
            }, {}, message);

        // Wall time and its real-time factor include all callback statistics and
        // segment logging, including the final callback; they are probe totals.
        const double elapsed = now() - begin;
        juce::Array<juce::var> rms;
        for (auto e : energy)
            rms.add (values > 0 ? std::sqrt (e / (double) values) : 0.0);

        emit ({ { "event", "pass" },
                { "pass", pass },
                { "ok", ok },
                { "finite", finite },
                { "published_frames", published },
                { "segments", callbacks },
                { "first_segment_ms", firstMs },
                { "worst_segment_ms", worstMs },
                { "wall_ms", elapsed },
                { "realtime_factor", elapsed / (1000.0 * frames / sampleRate) },
                { "stem_rms", rms },
                { "message", message } });
        if (! ok || ! finite || published != frames || callbacks == 0)
            return 5;
    }

    emit ({ { "event", "complete" }, { "total_ms", now() - origin }, { "load_ms", loadMs } });
    return 0;
}
