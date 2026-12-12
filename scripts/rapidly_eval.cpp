// Isolated, unlicensed/watermarked Rapidly SDK evaluation. Never linked into StemDeck.
// Build with C++17, the vendor include directory and macOS dylib/rpath.
// Input: little-endian stereo float32 PCM at 48 kHz. No device output or networking.
// Usage: rapidly_eval MODEL PCM REPORT SECONDS DECKS BLOCK PACED BUS SEEK [OUTPUT_PCM]
// BUS: -1 all, -2 no drums, -3 all muted, or a zero-based solo bus.
// PACED=1 simulates wall-clock feeding; SEEK=1 resets/seeks at midpoint.
// Feed-budget overruns are not measured hardware XRUNs. Each processor has one owner.
#include "RapidlyEngine.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <sys/resource.h>

using Clock = std::chrono::steady_clock;
static double ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }
static double cpuSeconds() {
    rusage r{};
    getrusage(RUSAGE_SELF, &r);
    return r.ru_utime.tv_sec + r.ru_stime.tv_sec + (r.ru_utime.tv_usec + r.ru_stime.tv_usec) / 1e6;
}
struct Processor {
    RapidlyProcessorHandle h = nullptr;
    ~Processor() { if (h) rapidlyDeleteProcessor(h); }
    Processor() = default;
    Processor(const Processor&) = delete;
    Processor& operator=(const Processor&) = delete;
};

int main(int argc, char** argv) try {
    if (argc != 10 && argc != 11) throw std::runtime_error(
        "Usage: rapidly_eval MODEL PCM REPORT SECONDS DECKS BLOCK PACED BUS SEEK [OUTPUT_PCM]");
    const double seconds = std::stod(argv[4]);
    const int decks = std::stoi(argv[5]), block = std::stoi(argv[6]);
    const bool paced = std::stoi(argv[7]) != 0;
    const int selectedBus = std::stoi(argv[8]);
    // argv[9] explicitly selects reset/seek, independently of pacing.
    const bool seek = std::stoi(argv[9]) != 0;
    if (!std::isfinite(seconds) || seconds < 1 || seconds > 600 || decks < 1 || decks > 2
        || block < 64 || block > 4096 || selectedBus < -3)
        throw std::runtime_error("Invalid or unbounded benchmark options");
    std::ifstream input(argv[2], std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("Cannot open input");
    const auto bytes = input.tellg();
    if (bytes < 8 || bytes > 64 * 1024 * 1024 || bytes % 8 != 0)
        throw std::runtime_error("Expected bounded stereo float32 PCM (<=64 MiB)");
    std::vector<float> source(static_cast<size_t>(bytes) / sizeof(float));
    input.seekg(0);
    input.read(reinterpret_cast<char*>(source.data()), bytes);
    if (!input || !std::all_of(source.begin(), source.end(), [](float x) { return std::isfinite(x); }))
        throw std::runtime_error("Invalid PCM input");
    std::ofstream report(argv[3]);
    if (!report) throw std::runtime_error("Cannot open report");
    std::ofstream audio;
    if (argc == 11) {
        if (paced || seek || decks != 1) throw std::runtime_error("Render requires unpaced single deck without seek");
        audio.open(argv[10], std::ios::binary);
        if (!audio) throw std::runtime_error("Cannot open audio output");
    }
    constexpr double rate = 48000;
    const size_t inputFrames = source.size() / 2;
    const size_t totalFrames = static_cast<size_t>(seconds * rate);
    const double budgetMs = block * 1000.0 / rate;
    std::array<Processor, 2> processors;
    std::vector<double> loadMs;
    RapidlyProcessorInfo info{};
    std::vector<std::string> busses;
    bool parametersReadBack = true;
    for (int d = 0; d < decks; ++d) {
        const auto start = Clock::now();
        // Deliberately no licence, subscriptions, activation, or credentials: demo only.
        processors[d].h = rapidlyCreateProcessor(argv[1], 2, rate);
        loadMs.push_back(ms(Clock::now() - start));
        auto h = processors[d].h;
        if (!h) throw std::runtime_error("Music model could not load");
        rapidlyGetProcessorInfo(h, &info);
        const int count = rapidlyGetNumOfOutputBusses(h);
        if (count != 6 || selectedBus >= count) throw std::runtime_error("Unexpected music busses or invalid solo bus");
        for (int b = 0; b < count; ++b) {
            char name[256]{};
            rapidlyGetOutputBusName(h, b, name, sizeof(name));
            if (d == 0) busses.emplace_back(name);
            const float gain = selectedBus == -3 ? 0.f : selectedBus == -1 ? 1.f
                : selectedBus == -2 ? (std::string(name) == "drums" ? 0.f : 1.f)
                : (selectedBus == b ? 1.f : 0.f);
            rapidlySetParameterValue(h, RAPIDLY_PARAM_BUS_GAINS + b, gain);
            parametersReadBack &= std::abs(rapidlyGetParameterValue(h, RAPIDLY_PARAM_BUS_GAINS + b) - gain) < 1e-6;
        }
    }
    char math[256]{};
    rapidlyGetVectorArithmeticWrapperName(math, sizeof(math));
    std::vector<float> in(block * 2), out(131072);
    std::vector<double> costs;
    costs.reserve(totalFrames / block + 256);
    std::array<long long, 2> firstFed{-1, -1}, outputFrames{0, 0};
    std::array<double, 2> firstWall{-1, -1};
    size_t overBudget = 0, nonFinite = 0, clipped = 0, sampleCount = 0, renderFrames = 0;
    double peak = 0, sumSquares = 0, resetMs = -1, recoveryMs = -1, resetFedMs = -1;
    bool didSeek = false;
    size_t resetFrame = 0;
    Clock::time_point resetTime{};
    const double cpuStart = cpuSeconds();
    const auto began = Clock::now();
    // Render mode feeds a bounded silent tail to drain output; throughput tests do not.
    const size_t feedFrames = totalFrames + (audio.is_open() ? 48000 : 0);
    for (size_t frame = 0; frame < feedFrames; frame += block) {
        if (paced) std::this_thread::sleep_until(began + std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double>(frame / rate)));
        const int frames = static_cast<int>(std::min<size_t>(block, feedFrames - frame));
        const auto tick = Clock::now();
        if (seek && !didSeek && frame >= totalFrames / 2) {
            resetTime = Clock::now();
            rapidlyResetProcessorState(processors[0].h);
            resetMs = ms(Clock::now() - resetTime);
            resetFrame = frame;
            didSeek = true;
        }
        for (int d = 0; d < decks; ++d) {
            auto h = processors[d].h;
            for (int f = 0; f < frames; ++f) {
                const auto pos = (frame + f + d * 17003 + (d == 0 && didSeek ? inputFrames / 2 : 0)) % inputFrames;
                for (int c = 0; c < 2; ++c) in[f * 2 + c] = frame + f < totalFrames ? source[pos * 2 + c] : 0;
            }
            rapidlyAddAudioInterleaved(h, in.data(), frames);
            const int pending = rapidlyGetNumOfPendingSamples(h);
            if (pending < 0 || pending > static_cast<int>(out.size() / 2)) throw std::runtime_error("Invalid pending frame count");
            if (pending == 0) continue;
            if (!rapidlyGetAudioInterleaved(h, out.data(), pending)) throw std::runtime_error("Output retrieval failed");
            if (firstFed[d] < 0) { firstFed[d] = frame + frames; firstWall[d] = ms(Clock::now() - began); }
            if (d == 0 && didSeek && recoveryMs < 0) {
                recoveryMs = ms(Clock::now() - resetTime);
                resetFedMs = (frame + frames - resetFrame) * 1000.0 / rate;
            }
            outputFrames[d] += pending;
            for (int s = 0; s < pending * 2; ++s) {
                const float x = out[s];
                if (!std::isfinite(x)) { ++nonFinite; continue; }
                peak = std::max(peak, static_cast<double>(std::abs(x)));
                clipped += std::abs(x) > 1;
                sumSquares += static_cast<double>(x) * x;
                ++sampleCount;
            }
            if (d == 0 && audio.is_open() && renderFrames < totalFrames) {
                const size_t n = std::min<size_t>(pending, totalFrames - renderFrames);
                audio.write(reinterpret_cast<const char*>(out.data()), n * 2 * sizeof(float));
                if (!audio) throw std::runtime_error("Audio output write failed");
                renderFrames += n;
            }
        }
        const double cost = ms(Clock::now() - tick);
        costs.push_back(cost);
        overBudget += cost > frames * 1000.0 / rate;
        if (audio.is_open() && renderFrames == totalFrames) break;
    }
    const double elapsed = ms(Clock::now() - began), cpu = cpuSeconds() - cpuStart;
    if (audio.is_open() && renderFrames != totalFrames) throw std::runtime_error("Output tail did not drain");
    if (sampleCount == 0) throw std::runtime_error("No output samples");
    std::sort(costs.begin(), costs.end());
    const auto percentile = [&](double p) { return costs[std::min(costs.size() - 1,
        static_cast<size_t>(std::ceil(p * costs.size()) - 1))]; };
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    report << std::fixed << std::setprecision(6)
        << "{\n  \"demo_watermarked\": true,\n  \"hardware_audio_test\": false,\n"
        << "  \"decks\": " << decks << ", \"sample_rate\": 48000, \"block_frames\": " << block
        << ", \"paced\": " << (paced ? "true" : "false") << ", \"solo_bus\": " << selectedBus
        << ",\n  \"source_seconds\": " << seconds << ", \"wall_ms\": " << elapsed
        << ", \"process_cpu_seconds\": " << cpu << ", \"cpu_percent_one_core\": " << cpu / (elapsed / 1000) * 100
        << ",\n  \"wall_rtf\": " << elapsed / (seconds * 1000)
        << ", \"feed_processing_rtf\": " << std::accumulate(costs.begin(), costs.end(), 0.0) / (seconds * 1000)
        << ", \"peak_rss_mib\": " << usage.ru_maxrss / 1048576.0
        << ",\n  \"reported_model_latency_frames\": " << info.latencyInSamples
        << ", \"reported_model_sample_rate\": " << info.sampleRate
        << ", \"model_channels\": " << info.numOfModelChannels
        << ", \"math_backend\": \"" << math << "\",\n  \"load_ms\": [";
    for (int d = 0; d < decks; ++d) report << (d ? ", " : "") << loadMs[d];
    report << "],\n  \"first_output_wall_ms\": [";
    for (int d = 0; d < decks; ++d) report << (d ? ", " : "") << firstWall[d];
    report << "],\n  \"first_output_input_frames\": [";
    for (int d = 0; d < decks; ++d) report << (d ? ", " : "") << firstFed[d];
    report << "],\n  \"output_frames\": [";
    for (int d = 0; d < decks; ++d) report << (d ? ", " : "") << outputFrames[d];
    report << "],\n  \"busses\": [";
    for (size_t b = 0; b < busses.size(); ++b) report << (b ? ", " : "") << std::quoted(busses[b]);
    report << "],\n  \"parameter_readback_ok\": " << (parametersReadBack ? "true" : "false")
        << ",\n  \"block_budget_ms\": " << budgetMs << ", \"feed_iterations_over_budget\": " << overBudget
        << ", \"feed_iterations\": " << costs.size()
        << ",\n  \"feed_p50_ms\": " << percentile(.5) << ", \"feed_p95_ms\": " << percentile(.95)
        << ", \"feed_p99_ms\": " << percentile(.99) << ", \"feed_max_ms\": " << costs.back()
        << ",\n  \"reset_ms\": " << resetMs << ", \"reset_first_output_wall_ms\": " << recoveryMs
        << ", \"reset_first_output_input_ms\": " << resetFedMs
        << ",\n  \"nonfinite_samples\": " << nonFinite << ", \"samples_above_full_scale\": " << clipped
        << ", \"peak\": " << peak << ", \"rms\": " << std::sqrt(sumSquares / sampleCount) << "\n}\n";
    if (!report) throw std::runtime_error("Report write failed");
    std::cerr << "Evaluation complete; report: " << argv[3] << "\n";
    return nonFinite || !parametersReadBack ? 2 : 0;
} catch (const std::exception& e) {
    std::cerr << "Rapidly evaluation failed: " << e.what() << "\n";
    return 1;
}
