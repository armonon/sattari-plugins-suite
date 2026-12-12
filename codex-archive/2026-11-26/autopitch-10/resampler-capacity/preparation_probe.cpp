#include "PluginProcessor.h"
#include <mach/mach.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>

static task_vm_info_data_t memory()
{
    task_vm_info_data_t result{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&result, &count) != KERN_SUCCESS)
        std::abort();
    return result;
}

int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    const double rate = std::atof(argv[1]);
    juce::ScopedJuceInitialiser_GUI juce;
    const auto before = memory();
    const auto start = std::chrono::steady_clock::now();
    SattariAutoPitchAudioProcessor processor;
    auto layout = processor.getBusesLayout();
    layout.inputBuses.set(0, juce::AudioChannelSet::stereo());
    layout.outputBuses.set(0, juce::AudioChannelSet::stereo());
    for (int i = 1; i < layout.inputBuses.size(); ++i)
        layout.inputBuses.set(i, juce::AudioChannelSet::disabled());
    if (!processor.setBusesLayout(layout)) return 3;
    const auto constructed = memory();
    const auto prepareStart = std::chrono::steady_clock::now();
    processor.prepareToPlay(rate, 128);
    const auto prepareEnd = std::chrono::steady_clock::now();
    const auto prepared = memory();
    std::printf("rate=%.0f constructor_ms=%.6f prepare_ms=%.6f resident_before=%llu resident_constructed=%llu resident_prepared=%llu footprint_before=%llu footprint_constructed=%llu footprint_prepared=%llu\n",
        rate, std::chrono::duration<double, std::milli>(prepareStart - start).count(),
        std::chrono::duration<double, std::milli>(prepareEnd - prepareStart).count(),
        (unsigned long long)before.resident_size, (unsigned long long)constructed.resident_size,
        (unsigned long long)prepared.resident_size, (unsigned long long)before.phys_footprint,
        (unsigned long long)constructed.phys_footprint, (unsigned long long)prepared.phys_footprint);
    processor.releaseResources();
}
