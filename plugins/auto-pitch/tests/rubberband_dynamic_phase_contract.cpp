// Differential contract against the literal final5 BQ implementation retained
// beside this test. Both implementations use the same backend and FP flags.
// Private visibility is changed only in this standalone test translation unit;
// no production inspection API or behavior is added.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include "Allocators.h"
#include "VectorOps.h"
#include "mathmisc.h"

#define private public
#include "../../../third_party/rubberband/src/common/BQResampler.h"
#undef private
#include "../../../third_party/rubberband/src/common/BQResampler.cpp"

#undef BQ_BQRESAMPLER_H
#define BQResampler ReferenceBQResampler
#define private public
#include "oracles/bq_phase_table/BQResampler.h"
#undef private
#include "oracles/bq_phase_table/BQResampler.cpp"
#undef BQResampler

namespace {
using Candidate = RubberBand::BQResampler;
using Reference = RubberBand::ReferenceBQResampler;
std::string context;
std::uint64_t calls = 0, samples = 0, states = 0, phases = 0;
std::uint64_t copies = 0, resets = 0, activeFadeCopies = 0, activeFadeResets = 0;
std::uint64_t fixedCopyContinuations = 0;
std::uint64_t remainderStates = 0, unityStates = 0, bufferGrowth = 0;
std::uint64_t dynamicCases = 0, fixedCases = 0;
double candidateMicros = 0, referenceMicros = 0;

void require(bool good, const char* field)
{
    if (!good) throw std::runtime_error(context + ": " + field);
}

template<class A, class B> void exact(const A& a, const B& b, const char* field)
{
    static_assert(sizeof(A) == sizeof(B), "same scalar representation");
    require(std::memcmp(&a, &b, sizeof(A)) == 0, field);
}

template<class A, class B> void exactVector(const A& a, const B& b, const char* field)
{
    require(a.size() == b.size(), field);
    if (!a.empty()) require(std::memcmp(a.data(), b.data(), a.size() * sizeof(a[0])) == 0, field);
}

void comparePhase(const Candidate::phase_rec& a, const Reference::phase_rec& b)
{
    exact(a.next_phase, b.next_phase, "phase next");
    exact(a.length, b.length, "phase length");
    exact(a.start_index, b.start_index, "phase start");
    exact(a.drop, b.drop, "phase drop");
    ++phases;
}

void compareState(const Candidate& owner, const Candidate::state& a,
                  const Reference::state& b, bool exhaustive)
{
#define SAME(field) exact(a.field, b.field, #field)
    SAME(parameters.ratio); SAME(parameters.numerator); SAME(parameters.denominator);
    SAME(parameters.effective); SAME(parameters.peak_to_zero); SAME(parameters.scale);
    SAME(initial_phase); SAME(current_phase); SAME(phase_remainder);
    SAME(current_channel); SAME(filter_length); SAME(left); SAME(centre); SAME(fill);
#undef SAME
    exactVector(a.buffer, b.buffer, "state buffer");
    exactVector(a.phase_sorted_filter, b.phase_sorted_filter, "sorted filter");
    if (owner.m_dynamism == Candidate::RatioOftenChanging) {
        require(a.phase_info.empty(), "dynamic table must stay empty");
        require(a.phase_info.capacity() == 0, "dynamic table must not reserve storage");
        if (!b.phase_info.empty()) {
            require(b.phase_info.size() == std::size_t(b.parameters.numerator), "oracle phase grid");
            auto check = [&](int p) {
                comparePhase(owner.phase_for(p, a.filter_length, a.parameters.numerator,
                                             a.parameters.denominator), b.phase_info[p]);
            };
            if (exhaustive) {
                for (int p = 0; p < a.parameters.numerator; ++p) check(p);
            } else {
                check(a.current_phase);
                check(a.initial_phase);
            }
            if (a.phase_remainder != 0.0) ++remainderStates;
            if (a.parameters.numerator == 1) ++unityStates;
        }
    } else {
        require(a.phase_info.size() == b.phase_info.size(), "fixed phase count");
        for (std::size_t i = 0; i < a.phase_info.size(); ++i) comparePhase(a.phase_info[i], b.phase_info[i]);
    }
    ++states;
}

void compare(const Candidate& a, const Reference& b, bool exhaustive = false)
{
    exact(a.m_fade_count, b.m_fade_count, "fade count");
    exact(a.m_initialised, b.m_initialised, "initialised");
    require((a.m_s == &a.m_state_a) == (b.m_s == &b.m_state_a), "current state role");
    require((a.m_fade == &a.m_state_a) == (b.m_fade == &b.m_state_a), "fade state role");
    if (a.m_dynamism == Candidate::RatioOftenChanging) {
        exact(a.m_proto_length, b.m_proto_length, "prototype length");
        exactVector(a.m_prototype, b.m_prototype, "prototype");
    }
    compareState(a, a.m_state_a, b.m_state_a, exhaustive);
    compareState(a, a.m_state_b, b.m_state_b, exhaustive);
}

std::uint64_t inputFrame = 0;
std::vector<float> signal(int frames, int channels, double rate, int kind)
{
    std::vector<float> result(std::size_t(frames) * channels);
    for (int i = 0; i < frames; ++i, ++inputFrame) {
        for (int c = 0; c < channels; ++c) {
            const double t = double(inputFrame) / rate;
            std::uint32_t bits = std::uint32_t(inputFrame * 1664525u + c * 1013904223u + 12345u);
            double value = 0;
            if (kind == 1) value = inputFrame % 113 == 0 ? 0.8 - c * 0.1 : 0;
            if (kind == 2) value = 0.4 * std::sin((2.0 * M_PI) * (197.3 + c * 71.0) * t)
                                + 0.12 * std::sin((2.0 * M_PI) * 3911.0 * t);
            if (kind == 3) value = (double(bits & 0xffffu) / 65535.0 - 0.5) * 0.7;
            result[std::size_t(i) * channels + c] = float(value);
        }
    }
    return result;
}

int process(Candidate& a, Reference& b, const std::vector<float>& input,
            int channels, double ratio, bool final, int capacity, bool exhaustive = false)
{
    std::vector<float> outA(std::size_t(capacity + 2) * channels, 12345.f);
    std::vector<float> outB(outA);
    const int frames = int(input.size()) / channels;
    const auto previousSize = a.m_s->buffer.size();
    auto start = std::chrono::steady_clock::now();
    const int countA = a.resampleInterleaved(outA.data(), capacity, input.data(), frames, ratio, final);
    candidateMicros += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
    start = std::chrono::steady_clock::now();
    const int countB = b.resampleInterleaved(outB.data(), capacity, input.data(), frames, ratio, final);
    referenceMicros += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
    require(countA >= 0 && countA <= capacity, "output count bounds");
    exact(countA, countB, "output count");
    exactVector(outA, outB, "output PCM and unwritten tail");
    for (int i = 0; i < countA * channels; ++i) require(std::isfinite(outA[i]), "finite output");
    for (std::size_t i = std::size_t(capacity) * channels; i < outA.size(); ++i)
        require(outA[i] == 12345.f, "output canary");
    exact(a.getEffectiveRatio(ratio), b.getEffectiveRatio(ratio), "effective ratio");
    compare(a, b, exhaustive);
    if (a.m_s->buffer.size() > previousSize && previousSize != 0) ++bufferGrowth;
    samples += std::uint64_t(countA) * channels;
    ++calls;
    return countA;
}

void copiedBranch(const Candidate& a, const Reference& b, int channels, double rate,
                  const std::vector<double>& ratios)
{
    Candidate ca(a);
    Reference cb(b);
    ++copies;
    if (a.m_fade_count != 0) ++activeFadeCopies;
    compare(ca, cb);
    for (int j = 0; j < 5; ++j) {
        const double ratio = ratios[(j * 3 + 1) % ratios.size()];
        process(ca, cb, signal(j == 0 ? 3 : 128, channels, rate, j % 4),
                channels, ratio, j == 4, j == 0 ? 7 : 2048);
    }
}

void resetPair(Candidate& a, Reference& b)
{
    if (a.m_fade_count != 0) ++activeFadeResets;
    a.reset(); b.reset(); ++resets;
    compare(a, b);
}

void runCase(int quality, int channels, double rate, bool smooth, bool dynamic)
{
    std::ostringstream label;
    label << "quality=" << quality << " channels=" << channels << " rate=" << rate
          << " smooth=" << smooth << " dynamic=" << dynamic;
    context = label.str();
    Candidate::Parameters pa;
    pa.quality = Candidate::Quality(quality);
    pa.dynamism = dynamic ? Candidate::RatioOftenChanging : Candidate::RatioMostlyFixed;
    pa.ratioChange = smooth ? Candidate::SmoothRatioChange : Candidate::SuddenRatioChange;
    pa.referenceSampleRate = rate;
    Reference::Parameters pb;
    pb.quality = Reference::Quality(quality);
    pb.dynamism = dynamic ? Reference::RatioOftenChanging : Reference::RatioMostlyFixed;
    pb.ratioChange = smooth ? Reference::SmoothRatioChange : Reference::SuddenRatioChange;
    pb.referenceSampleRate = rate;
    Candidate a(pa, channels);
    Reference b(pb, channels);
    compare(a, b);
    std::vector<double> ratios = {1.0, 2.0, 0.25, 4.0, 0.5, 160.0 / 147.0,
                                  147.0 / 160.0, 320.0 / 147.0, 147.0 / 320.0};
    if (dynamic) {
        ratios.insert(ratios.end(), {std::nextafter(1.0, 0.0), std::nextafter(1.0, 2.0),
                      1.0 - 1e-8, 1.0 + 1e-8, 1.0 - 1e-6, 1.0 + 1e-6,
                      0.999943827, 1.000073219, 0.7071067811865476,
                      1.4142135623730951, 0.37, 2.718281828459045});
        for (int i = 0; i < 16; ++i) ratios.push_back(std::exp2(std::sin(i * 1.2345) * 1.7));
    }
    const std::array<int, 8> blocks = {64, 128, 1, 7, 257, 32, 97, 128};
    for (std::size_t i = 0; i < ratios.size() * 2; ++i) {
        context = label.str() + " block=" + std::to_string(i);
        const double ratio = ratios[i % ratios.size()];
        process(a, b, signal(blocks[i % blocks.size()], channels, rate, int(i % 4)),
                channels, ratio, false, 4096,
                dynamic && channels == 1 && rate == 96000 && smooth && i < ratios.size());
        // The old fixed-mode constructor leaves the unused m_proto_length
        // indeterminate, so its copy constructor is outside this patch's proof.
        if (dynamic && (i == 3 || i == ratios.size() || (a.m_fade_count != 0 && i < 10)))
            copiedBranch(a, b, channels, rate, ratios);
    }
    // Empty non-final calls, small output capacities and final drain must preserve
    // both the produced frame count and all the state used by a later call.
    const double lastRatio = a.m_s->parameters.ratio;
    for (int capacity : {0, 1, 3, 64, 128})
        process(a, b, {}, channels, lastRatio, false, capacity);
    bool drained = false;
    for (int i = 0; i < 4096; ++i) {
        if (process(a, b, {}, channels, lastRatio, true, i % 2 ? 128 : 1) == 0) {
            drained = true; break;
        }
    }
    require(drained, "bounded final drain");
    // Reset twice, restarting both at the retained ratio and a different grid.
    for (double ratio : {lastRatio, 1.0}) {
        resetPair(a, b);
        Candidate freshA(pa, channels);
        Reference freshB(pb, channels);
        const auto input = signal(128, channels, rate, 2);
        process(a, b, input, channels, ratio, false, 2048);
        process(freshA, freshB, input, channels, ratio, false, 2048);
        if (dynamic) compareState(a, *a.m_s, *freshB.m_s, false);
        // Each restart is compared with the corresponding literal oracle.
        // A fixed-ratio reset deliberately retains an already-sized buffer;
        // that history need not have the same layout as a fresh construction.
    }
    // Leave a smooth crossfade pending by growing the low-ratio buffer before
    // enough input arrives. Copy and reset that state explicitly.
    if (smooth && dynamic) {
        resetPair(a, b);
        process(a, b, signal(1, channels, rate, 1), channels, 4.0, false, 2048);
        process(a, b, signal(8, channels, rate, 3), channels, 0.25, false, 2048);
        require(a.m_fade_count > 0, "active fade fixture");
        copiedBranch(a, b, channels, rate, ratios);
        resetPair(a, b);
        process(a, b, signal(64, channels, rate, 2), channels, 0.25, false, 2048);
        resetPair(a, b);
        process(a, b, signal(128, channels, rate, 1), channels, 1.0, true, 2048);
    }
    if (!dynamic) {
        // Do not invoke the old fixed-mode copy constructor: its unused
        // prototype length is indeterminate. The candidate now initializes
        // that field; compare its copy against the original oracle stream.
        Candidate copied(a);
        require(copied.m_proto_length == 0, "fixed copy initialized prototype length");
        compare(copied, b);
        for (int i = 0; i < 8; ++i) {
            process(copied, b, signal(128, channels, rate, i % 4), channels,
                    ratios[i % ratios.size()], i == 7, 2048);
        }
        ++fixedCopyContinuations;
    }
    if (dynamic) ++dynamicCases; else ++fixedCases;
}
}

int main()
{
    try {
        for (int quality = 0; quality < 3; ++quality)
            for (double rate : {44100.0, 48000.0, 96000.0})
                for (int channels : {1, 2, 4})
                    for (bool smooth : {false, true})
                        runCase(quality, channels, rate, smooth, true);
        for (int quality = 0; quality < 3; ++quality)
            for (int channels : {1, 2})
                for (bool smooth : {false, true})
                    runCase(quality, channels, 96000.0, smooth, false);
        context = "coverage";
        require(activeFadeCopies > 0 && activeFadeResets > 0, "active fade coverage");
        require(fixedCopyContinuations == fixedCases, "fixed copy coverage");
        require(remainderStates > 0 && unityStates > 0 && bufferGrowth > 0, "phase and buffer coverage");
        std::cout << "{\"status\":\"PASS\",\"dynamic_cases\":" << dynamicCases
                  << ",\"fixed_cases\":" << fixedCases << ",\"calls\":" << calls
                  << ",\"exact_output_samples\":" << samples << ",\"state_checks\":" << states
                  << ",\"phase_geometry_checks\":" << phases << ",\"copies\":" << copies
                  << ",\"resets\":" << resets << ",\"active_fade_copies\":" << activeFadeCopies
                  << ",\"active_fade_resets\":" << activeFadeResets
                  << ",\"fixed_copy_continuations\":" << fixedCopyContinuations
                  << ",\"fractional_remainder_states\":" << remainderStates
                  << ",\"unity_grid_states\":" << unityStates << ",\"buffer_growths\":" << bufferGrowth
                  << ",\"candidate_call_us\":" << candidateMicros
                  << ",\"reference_call_us\":" << referenceMicros
                  << ",\"timing_is_diagnostic_not_release_qualification\":true}\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
