// macOS installed-AU render contract, independent of the JUCE processor harness.
// Build: clang++ -O2 -std=c++17 -fobjc-arc auto_pitch_au_host_probe.mm \
//        -framework Cocoa -framework AudioToolbox -o au-host-probe
// Run: au-host-probe mono-float32-little-endian-48000.raw
// Requires the candidate Sattari Auto Pitch AU to be temporarily installed.
// No device output is opened. This is not a substitute for DAW qualification.
#import <Cocoa/Cocoa.h>
#include <AudioToolbox/AudioToolbox.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace {
constexpr int maximumFrames = 1024;
constexpr double sampleRate = 48000.0;

void check (OSStatus status, const char* operation)
{
    if (status != noErr)
    {
        std::fprintf (stderr, "%s: %d\n", operation, int (status));
        throw std::runtime_error (operation);
    }
}

struct ScopedUnit
{
    AudioUnit unit = nullptr;
    ~ScopedUnit()
    {
        if (unit != nullptr)
        {
            AudioUnitUninitialize (unit);
            AudioComponentInstanceDispose (unit);
        }
    }
};

struct Context
{
    const std::vector<float>* source;
    long position = 0;
    bool playing = true;
    std::vector<float> channels;
};

OSStatus input (void* user, AudioUnitRenderActionFlags*, const AudioTimeStamp*,
                UInt32 bus, UInt32 frames, AudioBufferList* data)
{
    auto& context = *static_cast<Context*> (user);
    if (frames > maximumFrames || data->mNumberBuffers > 2)
        return kAudioUnitErr_TooManyFramesToProcess;
    for (UInt32 i = 0; i < frames; ++i)
    {
        const auto position = context.position + i;
        const float value = bus == 0 && position >= 0
                            && position < long (context.source->size())
            ? (*context.source)[position] : 0.0f;
        context.channels[i] = context.channels[maximumFrames+i] = value;
    }
    for (UInt32 channel = 0; channel < data->mNumberBuffers; ++channel)
    {
        auto& buffer = data->mBuffers[channel];
        buffer.mNumberChannels = 1;
        buffer.mData = context.channels.data() + maximumFrames*channel;
        buffer.mDataByteSize = frames*sizeof(float);
    }
    return noErr;
}

OSStatus tempo (void* user, Float64* beat, Float64* bpm)
{
    const auto& context = *static_cast<Context*> (user);
    if (beat) *beat = context.playing ? context.position / (sampleRate/2) : 0.0;
    if (bpm) *bpm = 120.0;
    return noErr;
}

OSStatus transport (void* user, Boolean* playing, Boolean* changed, Float64* sample,
                    Boolean* cycling, Float64* start, Float64* end)
{
    const auto& context = *static_cast<Context*> (user);
    if (playing) *playing = context.playing;
    if (changed) *changed = false; // Deliberately require the plugin to detect restart.
    if (sample) *sample = context.playing ? context.position : 0;
    if (cycling) *cycling = false;
    if (start) *start = 0;
    if (end) *end = 0;
    return noErr;
}

void setAutoKey (AudioUnit unit, bool enabled)
{
    UInt32 bytes = 0;
    check (AudioUnitGetPropertyInfo (unit, kAudioUnitProperty_ParameterList,
           kAudioUnitScope_Global, 0, &bytes, nullptr), "parameter list size");
    std::vector<AudioUnitParameterID> ids (bytes/sizeof(AudioUnitParameterID));
    check (AudioUnitGetProperty (unit, kAudioUnitProperty_ParameterList,
           kAudioUnitScope_Global, 0, ids.data(), &bytes), "parameter list");
    bool found = false;
    for (const auto id : ids)
    {
        AudioUnitParameterInfo info = {};
        UInt32 size = sizeof(info);
        check (AudioUnitGetProperty (unit, kAudioUnitProperty_ParameterInfo,
               kAudioUnitScope_Global, id, &info, &size), "parameter info");
        char name[256] = {};
        if ((info.flags & kAudioUnitParameterFlag_HasCFNameString) && info.cfNameString)
            CFStringGetCString (info.cfNameString, name, sizeof(name), kCFStringEncodingUTF8);
        else
            std::strncpy (name, info.name, sizeof(name)-1);
        if (std::strcmp (name, "AutoKey Follow") == 0)
        {
            check (AudioUnitSetParameter (unit, id, kAudioUnitScope_Global, 0,
                   enabled ? 1.0f : 0.0f, 0), "set AutoKey");
            found = true;
        }
        if ((info.flags & kAudioUnitParameterFlag_CFNameRelease) && info.cfNameString)
            CFRelease (info.cfNameString);
    }
    if (!found) throw std::runtime_error ("AutoKey parameter not found");
}

std::vector<float> render (const std::vector<float>& source, int block,
                           bool offline, bool stoppedHistory, bool autoKey)
{
    AudioComponentDescription description = { kAudioUnitType_Effect, 'Ap01', 'Satr', 0, 0 };
    auto component = AudioComponentFindNext (nullptr, &description);
    if (!component) throw std::runtime_error ("Auto Pitch AU not installed");
    ScopedUnit instance;
    check (AudioComponentInstanceNew (component, &instance.unit), "instantiate");
    const auto unit = instance.unit;
    Context context { &source, 0, true, std::vector<float>(2*maximumFrames) };
    UInt32 maxFrames = maximumFrames;
    check (AudioUnitSetProperty (unit, kAudioUnitProperty_MaximumFramesPerSlice,
           kAudioUnitScope_Global, 0, &maxFrames, sizeof(maxFrames)), "maximum frames");
    AudioStreamBasicDescription format = { sampleRate, kAudioFormatLinearPCM,
        kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved,
        4, 1, 4, 2, 32, 0 };
    check (AudioUnitSetProperty (unit, kAudioUnitProperty_StreamFormat,
           kAudioUnitScope_Input, 0, &format, sizeof(format)), "input format");
    check (AudioUnitSetProperty (unit, kAudioUnitProperty_StreamFormat,
           kAudioUnitScope_Output, 0, &format, sizeof(format)), "output format");
    AURenderCallbackStruct callback = { input, &context };
    check (AudioUnitSetProperty (unit, kAudioUnitProperty_SetRenderCallback,
           kAudioUnitScope_Input, 0, &callback, sizeof(callback)), "input callback");
    HostCallbackInfo host = {};
    host.hostUserData = &context;
    host.beatAndTempoProc = tempo;
    host.transportStateProc = transport;
    check (AudioUnitSetProperty (unit, kAudioUnitProperty_HostCallbacks,
           kAudioUnitScope_Global, 0, &host, sizeof(host)), "host callbacks");
    UInt32 offlineValue = offline;
    check (AudioUnitSetProperty (unit, kAudioUnitProperty_OfflineRender,
           kAudioUnitScope_Global, 0, &offlineValue, sizeof(offlineValue)), "offline flag");
    setAutoKey (unit, autoKey);
    check (AudioUnitInitialize (unit), "initialize");
    CFRunLoopRunInMode (kCFRunLoopDefaultMode, 0.01, false);

    std::vector<float> left(maximumFrames), right(maximumFrames), result;
    result.reserve (source.size());
    struct Buffers { UInt32 count; AudioBuffer buffers[2]; } buffers {
        2, {{1, 0, left.data()}, {1, 0, right.data()}} };
    auto process = [&] (int count)
    {
        buffers.buffers[0].mDataByteSize = buffers.buffers[1].mDataByteSize = count*sizeof(float);
        AudioTimeStamp stamp = {};
        stamp.mFlags = kAudioTimeStampSampleTimeValid;
        stamp.mSampleTime = context.position;
        AudioUnitRenderActionFlags flags = 0;
        check (AudioUnitRender (unit, &flags, &stamp, 0, count,
               reinterpret_cast<AudioBufferList*> (&buffers)), "render");
        for (int i = 0; i < count; ++i)
            if (!std::isfinite(left[i]) || left[i] != right[i])
                throw std::runtime_error ("nonfinite or stereo mismatch");
    };
    if (stoppedHistory)
    {
        context.playing = false;
        for (int position = 0; position < 48017;)
        {
            const int count = std::min (127, 48017-position);
            context.position = position;
            process (count);
            position += count;
        }
        context.playing = true;
    }
    for (long position = 0; position < long(source.size()); position += block)
    {
        const int count = int(std::min<long> (block, source.size()-position));
        context.position = position;
        process (count);
        result.insert (result.end(), left.begin(), left.begin()+count);
    }
    return result;
}
} // namespace

int main (int argc, char** argv)
{
    @autoreleasepool {
        [NSApplication sharedApplication];
        try
        {
            if (argc != 2)
                throw std::runtime_error ("Usage: au-host-probe mono-float32-little-endian-48000.raw");
            std::ifstream stream (argv[1], std::ios::binary | std::ios::ate);
            if (!stream) throw std::runtime_error ("input missing");
            const auto length = stream.tellg();
            if (length <= 0 || length % sizeof(float))
                throw std::runtime_error ("invalid input length");
            std::vector<float> source (size_t(length)/sizeof(float));
            stream.seekg (0);
            stream.read (reinterpret_cast<char*> (source.data()), length);
            if (!stream) throw std::runtime_error ("input read failed");
            bool all = true;
            for (bool autoKey : { false, true })
            {
                const auto reference = render (source, 512, false, false, autoKey);
                bool pass = std::any_of (reference.begin(), reference.end(),
                    [] (float value) { return std::abs(value) > 1.0e-5f; });
                for (const auto config : { std::vector<int>{1024,0,0}, {512,1,0},
                                          {1024,1,0}, {512,0,1}, {512,1,1} })
                {
                    const auto candidate = render (source, config[0], config[1], config[2], autoKey);
                    double sum = 0, peak = 0;
                    for (size_t i = 0; i < reference.size(); ++i)
                    {
                        const double difference = candidate[i]-reference[i];
                        sum += difference*difference;
                        peak = std::max (peak, std::abs(difference));
                    }
                    const bool equal = reference == candidate;
                    pass &= equal;
                    std::printf ("%s AU autoKey=%d block=%d offline=%d stoppedHistory=%d rms=%.9g peak=%.9g\n",
                        equal ? "PASS" : "FAIL", autoKey, config[0], config[1], config[2],
                        std::sqrt(sum/reference.size()), peak);
                    std::fflush (stdout);
                }
                all &= pass;
            }
            return all ? 0 : 1;
        }
        catch (const std::exception& error)
        {
            std::fprintf (stderr, "FAIL %s\n", error.what());
            return 1;
        }
    }
}
