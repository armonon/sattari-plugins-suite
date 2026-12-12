// Exact-bundle AU render/timing probe; no installation and no audio device.
// clang++ -std=c++17 -O2 -fobjc-arc -arch arm64 -arch x86_64 \
//   plugins/poly/tests/poly_performance_probe.mm -framework Cocoa \
//   -framework AudioToolbox -o /tmp/poly-performance-probe
// Run through scripts/qualify_poly_performance.py for immutable-baseline checks.
#import <Cocoa/Cocoa.h>
#include <AudioToolbox/AudioToolbox.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <time.h>
#include <vector>

namespace {
constexpr int maximumFrames = 1024;
constexpr double twoPi = 6.283185307179586476925286766559;
void require (bool ok, const char* message) { if (! ok) throw std::runtime_error (message); }
void check (OSStatus code, const char* message)
{
    if (code != noErr) throw std::runtime_error (std::string (message) + ": " + std::to_string (code));
}
double cpuMicros()
{
    timespec ts {};
    require (clock_gettime (CLOCK_THREAD_CPUTIME_ID, &ts) == 0, "thread CPU clock failed");
    return ts.tv_sec * 1.0e6 + ts.tv_nsec * 1.0e-3;
}
struct Context
{
    double rate = 48000;
    int channels = 2, position = 0, length = 0;
    std::vector<float> stimulus, scratch;
};
OSStatus input (void* user, AudioUnitRenderActionFlags*, const AudioTimeStamp*,
                UInt32 bus, UInt32 frames, AudioBufferList* data)
{
    auto& c = *static_cast<Context*> (user);
    if (frames > maximumFrames || data->mNumberBuffers > 2 || bus > 1)
        return kAudioUnitErr_TooManyFramesToProcess;
    for (UInt32 ch = 0; ch < data->mNumberBuffers; ++ch)
    {
        auto* samples = c.scratch.data() + (bus * 2 + ch) * maximumFrames;
        for (UInt32 i = 0; i < frames; ++i)
            samples[i] = bus == 0 && int (ch) < c.channels && c.position + int (i) < c.length
                ? c.stimulus[size_t (ch) * c.length + c.position + i] : 0.0f;
        data->mBuffers[ch] = { 1, frames * UInt32 (sizeof (float)), samples };
    }
    return noErr;
}
OSStatus tempo (void* user, Float64* beat, Float64* bpm)
{
    const auto& c = *static_cast<Context*> (user);
    if (beat) *beat = c.position / (c.rate / 2);
    if (bpm) *bpm = 120;
    return noErr;
}
OSStatus transport (void* user, Boolean* playing, Boolean* changed, Float64* sample,
                    Boolean* cycling, Float64* start, Float64* end)
{
    const auto& c = *static_cast<Context*> (user);
    if (playing) *playing = true;
    if (changed) *changed = false;
    if (sample) *sample = c.position;
    if (cycling) *cycling = false;
    if (start) *start = 0;
    if (end) *end = 0;
    return noErr;
}
struct Unit
{
    AudioUnit value = nullptr;
    CFBundleRef bundle = nullptr;
    std::map<std::string, AudioUnitParameterID> parameters;
    ~Unit()
    {
        if (value) { AudioUnitUninitialize (value); AudioComponentInstanceDispose (value); }
        // A process-local registration retains factory pointers until exit.
        if (bundle) CFRelease (bundle);
    }
    void set (const char* name, float valueToSet)
    {
        const auto i = parameters.find (name);
        require (i != parameters.end(), (std::string ("missing parameter: ") + name).c_str());
        check (AudioUnitSetParameter (value, i->second, kAudioUnitScope_Global, 0, valueToSet, 0), name);
    }
    void load (const char* path)
    {
        const auto url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path] isDirectory:YES];
        bundle = CFBundleCreate (kCFAllocatorDefault, (__bridge CFURLRef) url);
        require (bundle && CFBundleLoadExecutable (bundle), "cannot load exact AU bundle");
        NSArray* entries = (__bridge NSArray*) CFBundleGetValueForInfoDictionaryKey (bundle, CFSTR ("AudioComponents"));
        require ([entries count] == 1, "expected one AU identity");
        NSDictionary* entry = entries[0];
        require ([entry[@"type"] isEqualToString:@"aufx"] && [entry[@"subtype"] isEqualToString:@"Poly"]
                 && [entry[@"manufacturer"] isEqualToString:@"Satr"], "not the expected POLY AU identity");
        const auto factory = reinterpret_cast<AudioComponentFactoryFunction> (
            CFBundleGetFunctionPointerForName (bundle, (__bridge CFStringRef) entry[@"factoryFunction"]));
        require (factory != nullptr, "AU factory missing");
        AudioComponentDescription desc { kAudioUnitType_Effect, 'Poly', 'Satr', 0, 0 };
        const auto component = AudioComponentRegister (&desc, CFSTR ("POLY exact performance probe"),
                                                       [entry[@"version"] unsignedIntValue], factory);
        require (component != nullptr, "local AU registration failed");
        CFStringRef name = nullptr;
        check (AudioComponentCopyName (component, &name), "registration name");
        const bool exact = name && CFStringCompare (name, CFSTR ("POLY exact performance probe"), 0) == kCFCompareEqualTo;
        if (name) CFRelease (name);
        require (exact, "registration resolved an installed AU instead of the supplied factory");
        check (AudioComponentInstanceNew (component, &value), "instantiate");
        UInt32 bytes = 0;
        check (AudioUnitGetPropertyInfo (value, kAudioUnitProperty_ParameterList,
                                        kAudioUnitScope_Global, 0, &bytes, nullptr), "parameter count");
        std::vector<AudioUnitParameterID> ids (bytes / sizeof (AudioUnitParameterID));
        check (AudioUnitGetProperty (value, kAudioUnitProperty_ParameterList,
                                    kAudioUnitScope_Global, 0, ids.data(), &bytes), "parameter list");
        for (const auto id : ids)
        {
            AudioUnitParameterInfo info {}; UInt32 size = sizeof (info);
            check (AudioUnitGetProperty (value, kAudioUnitProperty_ParameterInfo,
                                        kAudioUnitScope_Global, id, &info, &size), "parameter info");
            char text[512] {};
            if ((info.flags & kAudioUnitParameterFlag_HasCFNameString) && info.cfNameString)
                CFStringGetCString (info.cfNameString, text, sizeof (text), kCFStringEncodingUTF8);
            else std::strncpy (text, info.name, sizeof (text) - 1);
            parameters.emplace (text, id);
            if ((info.flags & kAudioUnitParameterFlag_CFNameRelease) && info.cfNameString) CFRelease (info.cfNameString);
        }
    }
};

void synthesize (Context& c, bool monophonic)
{
    c.stimulus.resize (size_t (c.channels) * c.length);
    constexpr int chords[8][4] { {48,60,64,67}, {48,60,64,67}, {41,60,65,69}, {43,59,62,67},
                                 {48,60,64,67}, {41,60,65,69}, {43,59,62,67}, {48,60,64,67} };
    // Independent stereo phases, note weights and percussion exercise both
    // channel histories. Deterministic chirps/transients stress mask updates.
    for (int ch = 0; ch < c.channels; ++ch)
    {
        std::array<double, 4> phase { 0.17 * ch, 0.41 * ch, 0.23 * ch, 0.37 * ch };
        unsigned rng = 90231u + unsigned (ch) * 17017u;
        for (int i = 0; i < c.length; ++i)
        {
            const double t = i / c.rate;
            const int chord = int (t) % 8;
            double value = 0;
            for (int v = 0; v < (monophonic ? 1 : 4); ++v)
            {
                const double detune = ((v + ch) % 2 ? -0.31 : 0.27) + 0.025 * std::sin (t * 17 + v);
                const int midi = monophonic ? std::array<int, 4> {57,60,62,64}[size_t (chord % 4)] : chords[chord][v];
                const double hz = 440 * std::pow (2.0, (midi + detune - 69.0) / 12.0);
                phase[size_t (v)] += twoPi * hz / c.rate;
                for (int h = 1; h <= 7 && hz * h < c.rate * 0.45; ++h)
                    value += (0.026 + 0.002 * ((v + ch) % 3)) / h * std::sin (phase[size_t (v)] * h);
            }
            rng = 1664525u * rng + 1013904223u;
            const double tick = std::fmod (t + 0.083 * ch, 0.25);
            if (tick < 0.018)
                value += 0.06 * (double (rng >> 8) / 8388607.5 - 1) * std::exp (-tick * 220);
            if (t < 0.04 || (t > 1.75 && t < 1.84)) value = 0;
            c.stimulus[size_t (ch) * c.length + i] = float (value);
        }
    }
}
NSDictionary* distribution (std::vector<double> values, const std::vector<double>& budgets)
{
    require (! values.empty(), "no measured callbacks");
    double sum = 0;
    for (double v : values) sum += v;
    size_t over = 0;
    double maximumFraction = 0;
    for (size_t i = 0; i < values.size(); ++i)
    {
        if (values[i] > budgets[i]) ++over;
        maximumFraction = std::max (maximumFraction, values[i] / budgets[i]);
    }
    std::sort (values.begin(), values.end());
    const auto percentile = [&] (double q) { return values[size_t (q * (values.size() - 1))]; };
    return @{ @"count": @(values.size()), @"meanUs": @(sum / values.size()),
              @"p50Us": @(percentile (0.5)), @"p95Us": @(percentile (0.95)),
              @"p99Us": @(percentile (0.99)), @"p999Us": @(percentile (0.999)),
              @"p9999Us": @(percentile (0.9999)), @"maxUs": @(values.back()),
              @"overBudget": @(over), @"maxBudgetFraction": @(maximumFraction) };
}
void writeRaw (const std::string& path, const std::vector<float>& values)
{
    std::ofstream file (path, std::ios::binary);
    require (bool (file.write (reinterpret_cast<const char*> (values.data()),
                              std::streamsize (values.size() * sizeof (float)))), "raw output write failed");
}
}

int main (int argc, char** argv)
{
    @autoreleasepool
    {
        try
        {
            require (argc == 9 || argc == 10, "usage: probe bundle output-prefix rate block(0=irregular) channels profile(default/full/automation/harmony) autoKey seconds [paced0or1]");
            [NSApplication sharedApplication];
            const std::string prefix = argv[2], profile = argv[6];
            Context context;
            context.rate = std::stod (argv[3]);
            const int block = std::stoi (argv[4]);
            context.channels = std::stoi (argv[5]);
            const bool autoKey = std::stoi (argv[7]) != 0;
            const double seconds = std::stod (argv[8]);
            const bool paced = argc == 10 && std::stoi (argv[9]) != 0;
            require ((context.rate == 44100 || context.rate == 48000 || context.rate == 96000)
                     && (block == 0 || block == 64 || block == 128 || block == 512)
                     && (context.channels == 1 || context.channels == 2)
                     && (profile == "default" || profile == "full" || profile == "automation"
                         || profile == "harmony" || profile == "harmony-control")
                     && seconds >= 2 && seconds <= 120 && (profile != "automation" || seconds >= 9), "invalid configuration");
            context.length = (int (std::ceil (seconds * context.rate)) + 127) / 128 * 128;
            context.scratch.resize (4 * maximumFrames);
            const bool harmonicProbe = profile == "harmony" || profile == "harmony-control";
            synthesize (context, harmonicProbe);
            Unit unit; unit.load (argv[1]);
            const auto au = unit.value;
            UInt32 maxFrames = maximumFrames;
            check (AudioUnitSetProperty (au, kAudioUnitProperty_MaximumFramesPerSlice,
                                        kAudioUnitScope_Global, 0, &maxFrames, sizeof (maxFrames)), "maximum frames");
            AudioStreamBasicDescription format { context.rate, kAudioFormatLinearPCM,
                kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved,
                4, 1, 4, UInt32 (context.channels), 32, 0 };
            for (const auto scope : { kAudioUnitScope_Input, kAudioUnitScope_Output })
                check (AudioUnitSetProperty (au, kAudioUnitProperty_StreamFormat, scope, 0,
                                            &format, sizeof (format)), "stream format");
            AURenderCallbackStruct callback { input, &context };
            check (AudioUnitSetProperty (au, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input,
                                        0, &callback, sizeof (callback)), "input callback");
            HostCallbackInfo host {}; host.hostUserData = &context; host.beatAndTempoProc = tempo;
            host.transportStateProc = transport;
            check (AudioUnitSetProperty (au, kAudioUnitProperty_HostCallbacks, kAudioUnitScope_Global,
                                        0, &host, sizeof (host)), "host callbacks");
            UInt32 offline = 0;
            check (AudioUnitSetProperty (au, kAudioUnitProperty_OfflineRender, kAudioUnitScope_Global,
                                        0, &offline, sizeof (offline)), "realtime mode");
            for (const auto name : { "Follow Song Key", "Neural Pitch", "Transpose to Key", "Graph Time Correction" }) unit.set (name, 0);
            // Active Poly deliberately suppresses mono harmony. Correction-off
            // retains the Poly analysis flag while allowing harmony to consume
            // its YIN result, so this case exercises the optimized detector in
            // an audible path rather than merely toggling an ignored control.
            unit.set ("Polyphonic", 1); unit.set ("Enable Correction", harmonicProbe ? 0 : 1); unit.set ("Amount", 1);
            unit.set ("AutoKey Follow", autoKey ? 1 : 0);
            const int soundSource = profile == "full" ? 7 : 4;
            unit.set ("Sound Source", float (soundSource)); // Full: 40 Hz instrument-bass YIN range; default: 90 Hz.
            // A deliberate C-major setup gives comparable targeting with AutoKey off.
            unit.set ("Key Root", 0); unit.set ("Scale", 0); unit.set ("Scale Mode", 0);
            unit.set ("Tonal Focus", profile == "full" ? 1 : 0);
            unit.set ("High Tracking", profile == "full" ? 1 : 0);
            unit.set ("Poly Harmony", profile == "full" ? 0.35f : 0);
            if (profile == "harmony")
            {
                unit.set ("Harmony Mode", 1); unit.set ("Harmony Level", 0.35f);
                unit.set ("Harmony 1 Enable", 1); unit.set ("Harmony 1 Interval", 2);
                unit.set ("Harmony Pitch Humanize", 0); unit.set ("Harmony Timing Humanize", 0);
                unit.set ("Harmony Ensemble", 0);
            }
            check (AudioUnitInitialize (au), "initialize");
            CFRunLoopRunInMode (kCFRunLoopDefaultMode, 0.01, false);
            Float64 latency = 0; UInt32 latencySize = sizeof (latency);
            check (AudioUnitGetProperty (au, kAudioUnitProperty_Latency, kAudioUnitScope_Global,
                                        0, &latency, &latencySize), "latency");
            std::array<std::vector<float>, 2> audio { std::vector<float> (maximumFrames), std::vector<float> (maximumFrames) };
            struct Buffers { UInt32 count; AudioBuffer buffers[2]; } buffers {
                UInt32 (context.channels), {{1, 0, audio[0].data()}, {1, 0, audio[1].data()}} };
            std::vector<float> output (size_t (context.channels) * context.length);
            std::vector<double> cpu, wall, budgets, startupCpu, startupWall, startupBudgets;
            cpu.reserve (size_t (context.length / (block > 0 ? block : 7) + 8));
            wall.reserve (cpu.capacity()); budgets.reserve (cpu.capacity());
            startupCpu.reserve (cpu.capacity()); startupWall.reserve (cpu.capacity()); startupBudgets.reserve (cpu.capacity());
            struct Measurement { int sample, frames; double cpu, wall, budget; };
            std::vector<Measurement> measurements; measurements.reserve (cpu.capacity());
            std::vector<int> events;
            if (profile == "automation")
                for (const double at : { 3.0, 4.0, 5.0, 6.0, 6.5, 7.0 })
                    events.push_back (int (std::lround (at * context.rate / 128)) * 128);
            size_t event = 0, iteration = 0;
            constexpr int partitions[] { 7, 257, 31, 1024 };
            double energy = 0, peak = 0;
            // Use the same explicit, non-realtime policy for both compared AUs.
            // Ordinary CLI QoS otherwise allows background-style scheduling while
            // interactive applications are busy. Do not change other processes.
            require (pthread_set_qos_class_self_np (QOS_CLASS_USER_INTERACTIVE, 0) == 0,
                     "cannot set render-thread QoS");
            qos_class_t renderQos = QOS_CLASS_UNSPECIFIED;
            int renderRelativePriority = 0;
            require (pthread_get_qos_class_np (pthread_self(), &renderQos, &renderRelativePriority) == 0
                     && renderQos == QOS_CLASS_USER_INTERACTIVE,
                     "cannot verify render-thread QoS");
            const auto pacingStart = std::chrono::steady_clock::now();
            for (context.position = 0; context.position < context.length;)
            {
                if (event < events.size() && context.position == events[event])
                {
                    switch (event++)
                    {
                        case 0: unit.set ("Tonal Focus", 1); break;
                        case 1: unit.set ("High Tracking", 1); break;
                        case 2: unit.set ("Poly Harmony", 0.35f); break;
                        case 3: case 4:
                        {
                            UInt32 bypass = event == 4 ? 1 : 0;
                            check (AudioUnitSetProperty (au, kAudioUnitProperty_BypassEffect,
                                    kAudioUnitScope_Global, 0, &bypass, sizeof (bypass)), "bypass automation");
                            break;
                        }
                        case 5: check (AudioUnitReset (au, kAudioUnitScope_Global, 0), "reset"); break;
                    }
                }
                int count = std::min (block > 0 ? block : partitions[iteration++ % 4], context.length - context.position);
                if (event < events.size()) count = std::min (count, events[event] - context.position);
                for (int ch = 0; ch < context.channels; ++ch) buffers.buffers[ch].mDataByteSize = UInt32 (count * sizeof (float));
                AudioTimeStamp stamp {}; stamp.mFlags = kAudioTimeStampSampleTimeValid; stamp.mSampleTime = context.position;
                AudioUnitRenderActionFlags flags = 0;
                const auto c0 = cpuMicros(); const auto w0 = std::chrono::steady_clock::now();
                const auto status = AudioUnitRender (au, &flags, &stamp, 0, UInt32 (count), reinterpret_cast<AudioBufferList*> (&buffers));
                const auto w1 = std::chrono::steady_clock::now(); const auto c1 = cpuMicros();
                check (status, "render");
                const double micros = std::chrono::duration<double, std::micro> (w1 - w0).count();
                const double callbackBudget = 1.0e6 * count / context.rate;
                measurements.push_back ({ context.position, count, c1 - c0, micros, callbackBudget });
                if (context.position >= context.rate)
                {
                    cpu.push_back (c1 - c0); wall.push_back (micros);
                    budgets.push_back (callbackBudget);
                }
                else
                {
                    startupCpu.push_back (c1 - c0); startupWall.push_back (micros);
                    startupBudgets.push_back (callbackBudget);
                }
                for (int i = 0; i < count; ++i)
                    for (int ch = 0; ch < context.channels; ++ch)
                    {
                        const float v = audio[size_t (ch)][size_t (i)];
                        require (std::isfinite (v), "nonfinite audio");
                        output[size_t (context.position + i) * context.channels + ch] = v;
                        energy += double (v) * v; peak = std::max (peak, std::abs (double (v)));
                    }
                context.position += count;
                if (paced)
                    std::this_thread::sleep_until (pacingStart + std::chrono::duration_cast<std::chrono::steady_clock::duration> (
                        std::chrono::duration<double> (context.position / context.rate)));
            }
            require (energy > 1 && peak <= 2, "silent or unbounded output");
            // No console/file I/O occurs between measured callbacks. Parameter
            // changes and host reset are outside the AudioUnitRender interval.
            std::ofstream timings (prefix + ".callbacks.csv");
            require (bool (timings), "cannot write callback timings");
            timings << "sample,frames,cpu_us,wall_us,budget_us\n";
            for (const auto& m : measurements)
                timings << m.sample << ',' << m.frames << ',' << m.cpu << ',' << m.wall << ',' << m.budget << '\n';
            writeRaw (prefix + ".f32", output);
            writeRaw (prefix + ".input-planar.f32", context.stimulus);
            const double budget = block > 0 ? 1.0e6 * block / context.rate : 0;
            NSDictionary* result = @{ @"sampleRate": @(context.rate), @"block": @(block),
                @"channels": @(context.channels), @"profile": [NSString stringWithUTF8String:profile.c_str()],
                @"autoKey": @(autoKey), @"frames": @(context.length), @"latencySamples": @(latency * context.rate),
                @"soundSource": @(soundSource),
                @"enableCorrection": @(! harmonicProbe), @"monophonicHarmonyEnabled": @(profile == "harmony"),
                @"finite": @YES, @"energy": @(energy), @"peak": @(peak), @"budgetUs": @(budget),
                @"cpu": distribution (cpu, budgets), @"wall": distribution (wall, budgets),
                @"startupCpu": distribution (startupCpu, startupBudgets),
                @"startupWall": distribution (startupWall, startupBudgets),
                @"warmupSeconds": @1, @"paced": @(paced),
                @"renderThreadQoS": @"QOS_CLASS_USER_INTERACTIVE (not Mach realtime)",
                @"renderThreadQoSClass": @(renderQos), @"renderThreadRelativePriority": @(renderRelativePriority),
                @"timingScope": @"AudioUnitRender only; parameter changes and AudioUnitReset excluded; no callback file I/O",
                @"architecture": @(
                #if defined(__aarch64__)
                    "arm64"
                #else
                    "x86_64"
                #endif
                ), @"format": @"interleaved little-endian float32" };
            NSError* error = nil;
            NSData* data = [NSJSONSerialization dataWithJSONObject:result options:NSJSONWritingPrettyPrinted error:&error];
            require (data && [data writeToFile:[NSString stringWithUTF8String:(prefix + ".json").c_str()] atomically:YES], "metadata write failed");
            std::printf ("PASS %.0f/%d channels=%d profile=%s AutoKey=%d cpu_p99=%.3f wall_p99=%.3f budget=%.3f\n",
                context.rate, block, context.channels, profile.c_str(), autoKey,
                [result[@"cpu"][@"p99Us"] doubleValue], [result[@"wall"][@"p99Us"] doubleValue], budget);
            return 0;
        }
        catch (const std::exception& e) { std::fprintf (stderr, "FAIL: %s\n", e.what()); return 1; }
    }
}
