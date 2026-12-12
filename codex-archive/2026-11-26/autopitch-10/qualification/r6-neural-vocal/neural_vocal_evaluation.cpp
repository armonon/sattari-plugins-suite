// Fixed-candidate annotated-vocal detector evaluation. This drives the actual
// processor and records its unrounded public debug pitch on the 128-sample
// scheduler. Scoring is separate, on reference timestamps, with no fitted lag.
#include "PluginProcessor.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
constexpr int blockSize = 128;
const char* profileNames[] = {"Studio", "Extreme", "Ultra", "Range"};

void parameter(SattariAutoPitchAudioProcessor& processor, const char* name, float value)
{
    auto* p = processor.parameters().getParameter(name);
    if (p == nullptr) throw std::runtime_error(std::string("missing parameter ") + name);
    p->setValueNotifyingHost(p->convertTo0to1(value));
}

struct Playhead : juce::AudioPlayHead
{
    double sampleRate = 44100.; juce::int64 sample = 0;
    juce::Optional<PositionInfo> getPosition() const override {
        PositionInfo p; p.setTimeInSamples(sample); p.setTimeInSeconds(double(sample) / sampleRate);
        p.setIsPlaying(true); p.setIsRecording(false); p.setBpm(120.);
        p.setPpqPosition(2. * double(sample) / sampleRate); return p;
    }
};

void evaluate(const juce::File& input, const juce::File& output, int profile,
              std::ofstream& manifest)
{
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(new juce::FileInputStream(input), true));
    if (!reader || reader->numChannels != 1 || reader->lengthInSamples <= 0
        || reader->lengthInSamples > 100000000)
        throw std::runtime_error("expected a finite-length mono WAV: " + input.getFullPathName().toStdString());
    const double rate = reader->sampleRate;
    const int frames = int(reader->lengthInSamples);
    juce::AudioBuffer<float> source(1, frames);
    if (!reader->read(&source, 0, frames, 0, true, false)) throw std::runtime_error("WAV read failed");
    reader.reset();

    SattariAutoPitchAudioProcessor processor;
    auto layout = processor.getBusesLayout();
    layout.inputBuses.set(0, juce::AudioChannelSet::stereo());
    layout.outputBuses.set(0, juce::AudioChannelSet::stereo());
    for (int i = 1; i < layout.inputBuses.size(); ++i) layout.inputBuses.set(i, juce::AudioChannelSet::disabled());
    if (!processor.setBusesLayout(layout)) throw std::runtime_error("stereo layout refused");
    parameter(processor, "autoKey", 0.f); parameter(processor, "followSongKey", 0.f);
    parameter(processor, "neuralPitch", 1.f); parameter(processor, "liveMode", profile > 0 ? 1.f : 0.f);
    parameter(processor, "extremeLive", profile == 1 ? 1.f : 0.f);
    parameter(processor, "liveProfile", profile == 3 ? 1.f : 0.f);
    parameter(processor, "enableCorrection", 1.f); parameter(processor, "amount", 1.f);
    parameter(processor, "speed", .7f); parameter(processor, "scale", 2.f);
    parameter(processor, "keyRoot", 0.f); parameter(processor, "humanize", 0.f);
    parameter(processor, "classicMode", 0.f); parameter(processor, "doNoHarm", 0.f);
    processor.setNonRealtime(true);
    Playhead playhead; playhead.sampleRate = rate; processor.setPlayHead(&playhead);
    processor.prepareToPlay(rate, blockSize);

    // Nominal causal-window centres are fixed by the source configuration, not
    // selected to maximize corpus scores. end is a count, so the N sample
    // indices run from end-N through end-1, centred at end-(N+1)/2.
    // Extreme uses two trackers and trimmed
    // onset analysis: export both nominal centres as sensitivity observations.
    sattari::dsp::LivePitchTracker fullTracker, fastTracker;
    fullTracker.prepare(rate, profile == 2 ? 128. : 70., 1100., 256);
    fastTracker.prepare(rate, 100., 1100., 128);
    const int fullWindow = profile == 0 ? 2048 : fullTracker.analysisWindowSamples();
    const int fullHop = profile == 0 ? 256 : fullTracker.analysisHopSamples();
    const int fastWindow = fastTracker.analysisWindowSamples();
    const int fastHop = fastTracker.analysisHopSamples();
    const int control = std::max(8, int(std::lround(rate / 1500.)));
    const auto traceFile = output.getChildFile(input.getFileNameWithoutExtension() + "-" + profileNames[profile] + ".csv");
    std::ofstream trace(traceFile.getFullPathName().toStdString());
    if (!trace) throw std::runtime_error("cannot open trace output");
    trace << std::setprecision(17)
          << "end_sample,end_seconds,nominal_center_seconds,nominal_fast_center_seconds,voiced,frequency_hz,confidence,target_midi,applied_cents\n";
    juce::AudioBuffer<float> block(2, blockSize); juce::MidiBuffer midi;
    const int total = ((frames + int(std::ceil(rate * .2)) + blockSize - 1) / blockSize) * blockSize;
    double outputPeak = 0.; bool finite = true; int points = 0;
    for (int pos = 0; pos < total; pos += blockSize) {
        block.clear(); midi.clear();
        const int copy = std::min(blockSize, frames - pos);
        if (copy > 0) for (int c = 0; c < 2; ++c) block.copyFrom(c, 0, source, 0, pos, copy);
        playhead.sample = pos; processor.processBlock(block, midi);
        const auto debug = processor.getDebugFrame();
        const int end = pos + blockSize;
        const int observedThrough = profile == 1 ? ((end - 1) / control) * control : end;
        const int lastFullEnd = (observedThrough / fullHop) * fullHop;
        const int lastFastEnd = (observedThrough / fastHop) * fastHop;
        const double hz = debug.voiced ? 440. * std::pow(2., (debug.detectedMidi - 69.) / 12.) : 0.;
        trace << end << ',' << end / rate << ',' << (lastFullEnd - .5 * (fullWindow + 1)) / rate
              << ',' << (lastFastEnd - .5 * (fastWindow + 1)) / rate << ',' << int(debug.voiced)
              << ',' << hz << ',' << debug.confidence << ',' << debug.targetMidi << ',' << debug.appliedCents << '\n';
        ++points;
        finite &= std::isfinite(hz) && std::isfinite(debug.confidence);
        for (int c = 0; c < 2; ++c) for (int i = 0; i < blockSize; ++i) {
            const auto value = block.getSample(c, i); finite &= std::isfinite(value);
            outputPeak = std::max(outputPeak, std::abs(double(value)));
        }
    }
    const auto neural = processor.neuralPitchDiagnostics();
    std::printf("NEURAL clip=%s profile=%s model=%d inferred=%llu consumed=%llu used=%llu stale=%llu\n",
                input.getFileNameWithoutExtension().toRawUTF8(), profileNames[profile], int(processor.neuralModelPresent()),
                (unsigned long long)neural.inferred, (unsigned long long)neural.consumed,
                (unsigned long long)neural.usedForFusion, (unsigned long long)neural.staleRejected);
    if (!processor.neuralModelPresent() || neural.inferred == 0 || neural.consumed == 0)
        throw std::runtime_error("neural evaluation did not consume actual model inference");
    processor.releaseResources(); processor.setPlayHead(nullptr);
    manifest << input.getFileNameWithoutExtension().toStdString() << ',' << profileNames[profile] << ','
             << rate << ',' << frames << ',' << points << ',' << fullWindow << ',' << fullHop << ','
             << fastWindow << ',' << fastHop << ',' << processor.getLatencySamples() << ','
             << outputPeak << ',' << int(finite) << ",2\n";
    manifest.flush();
    std::printf("%s clip=%s profile=%s rate=%.0f frames=%d points=%d peak=%.9g\n", finite ? "PASS" : "FAIL",
                input.getFileNameWithoutExtension().toRawUTF8(), profileNames[profile], rate, frames, points, outputPeak);
    std::fflush(stdout);
    if (!finite) throw std::runtime_error("nonfinite audio/telemetry");
}
}

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juceInitialiser;
    try {
        if (argc < 3 || argc > 5) throw std::runtime_error("usage: AutoPitchVocalEvaluation CORPUS_ROOT OUTPUT_DIR [clip_number_1_to_40] [profile_0_to_3]");
        const juce::File corpus{juce::String(argv[1])}, output{juce::String(argv[2])};
        if (!output.createDirectory()) throw std::runtime_error("cannot create output directory");
        const int onlyClip = argc >= 4 ? std::stoi(argv[3]) : 0;
        const int onlyProfile = argc >= 5 ? std::stoi(argv[4]) : -1;
        if (onlyClip < 0 || onlyClip > 40 || onlyProfile < -1 || onlyProfile > 3) throw std::runtime_error("selection out of range");
        const auto manifestFile = output.getChildFile("manifest.csv");
        std::ofstream manifest(manifestFile.getFullPathName().toStdString());
        if (!manifest) throw std::runtime_error("cannot open manifest");
        manifest << std::setprecision(17) << "clip,profile,rate,input_frames,points,full_window,full_hop,fast_window,fast_hop,latency,output_peak,finite,center_schema\n";
        for (int clip = 1; clip <= 40; ++clip) if (onlyClip == 0 || clip == onlyClip)
            for (int profile = 0; profile < 4; ++profile) if (onlyProfile < 0 || profile == onlyProfile)
                evaluate(corpus.getChildFile("Audio/vocadito_" + juce::String(clip) + ".wav"), output, profile, manifest);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what()); return 1;
    }
}
