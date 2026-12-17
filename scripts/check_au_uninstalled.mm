// Tests a built Audio Unit straight from its file, without installing it.
//
// Why: macOS opens an AU by its four-letter codes, not by path. Pointing auval or
// pluginval at a build folder tests whatever copy is INSTALLED. This program loads
// the given .component itself and registers it, in this process only
// (AudioComponentRegister), under a different subtype, so the installed copy can
// never be picked by mistake. Nothing is written to any plug-in folder.
//
// Not a replacement for auval or pluginval: it covers loading, formats, rendering,
// parameters, saved state and the window class. See docs/release/README.md.
//
// Build and run: scripts/check_au_uninstalled.sh "<path>/Sattari Songboard.component"
#import <AudioToolbox/AudioToolbox.h>
#import <AudioUnit/AUCocoaUIView.h>
#import <Cocoa/Cocoa.h>
#include <dlfcn.h>
#include <cmath>
#include <random>
#include <string>
#include <vector>

static int failures = 0;
static void expect (bool ok, const std::string& what)
{
    printf ("  %s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
    fflush (stdout);
    if (! ok) ++failures;
}
static OSType code (NSString* s)
{
    const char* c = s.UTF8String;
    return strlen (c) == 4 ? (OSType) ((c[0] << 24) | (c[1] << 16) | (c[2] << 8) | c[3]) : 0;
}
static void pump (double seconds)
{
    [[NSRunLoop currentRunLoop] runUntilDate: [NSDate dateWithTimeIntervalSinceNow: seconds]];
}

static OSStatus silentInput (void*, AudioUnitRenderActionFlags*, const AudioTimeStamp*,
                             UInt32, UInt32, AudioBufferList* io)
{
    for (UInt32 i = 0; i < io->mNumberBuffers; ++i)
        memset (io->mBuffers[i].mData, 0, io->mBuffers[i].mDataByteSize);
    return noErr;
}

struct Unit
{
    AudioUnit au = nullptr;
    double time = 0;
    ~Unit() { if (au) { AudioUnitUninitialize (au); AudioComponentInstanceDispose (au); } }

    UInt32 elements (AudioUnitScope scope)
    {
        UInt32 n = 0, size = sizeof (n);
        AudioUnitGetProperty (au, kAudioUnitProperty_ElementCount, scope, 0, &n, &size);
        return n;
    }
    OSStatus prepare (double rate, UInt32 frames)
    {
        AudioUnitUninitialize (au);
        time = 0;
        AudioUnitSetProperty (au, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &frames, sizeof (frames));
        for (AudioUnitScope scope : { kAudioUnitScope_Input, kAudioUnitScope_Output })
            for (UInt32 e = 0, n = elements (scope); e < n; ++e)
            {
                AudioStreamBasicDescription f {}; UInt32 size = sizeof (f);
                if (auto err = AudioUnitGetProperty (au, kAudioUnitProperty_StreamFormat, scope, e, &f, &size)) return err;
                f.mSampleRate = rate;
                if (auto err = AudioUnitSetProperty (au, kAudioUnitProperty_StreamFormat, scope, e, &f, sizeof (f))) return err;
                if (scope == kAudioUnitScope_Input)
                {
                    AURenderCallbackStruct cb { silentInput, nullptr };
                    AudioUnitSetProperty (au, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, e, &cb, sizeof (cb));
                }
            }
        return AudioUnitInitialize (au);
    }
    bool render (UInt32 frames, int blocks)
    {
        AudioStreamBasicDescription f {}; UInt32 size = sizeof (f);
        AudioUnitGetProperty (au, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &f, &size);
        const UInt32 channels = f.mChannelsPerFrame;
        std::vector<std::vector<float>> data (channels, std::vector<float> (frames));
        std::vector<char> raw (sizeof (AudioBufferList) + channels * sizeof (AudioBuffer));
        auto* list = (AudioBufferList*) raw.data();
        for (int b = 0; b < blocks; ++b)
        {
            list->mNumberBuffers = channels;
            for (UInt32 c = 0; c < channels; ++c)
                list->mBuffers[c] = { 1, (UInt32) (frames * sizeof (float)), data[c].data() };
            AudioTimeStamp stamp {}; stamp.mSampleTime = time; stamp.mFlags = kAudioTimeStampSampleTimeValid;
            AudioUnitRenderActionFlags flags = 0;
            if (auto err = AudioUnitRender (au, &flags, &stamp, 0, frames, list)) { printf ("        render error %d\n", (int) err); return false; }
            time += frames;
            for (UInt32 c = 0; c < channels; ++c)
                for (UInt32 i = 0; i < frames; ++i)
                {
                    const float v = ((float*) list->mBuffers[c].mData)[i];
                    if (! std::isfinite (v) || std::fabs (v) > 8.0f) return false;
                }
        }
        return true;
    }
    std::vector<AudioUnitParameterID> parameters()
    {
        UInt32 size = 0; Boolean writable = false;
        AudioUnitGetPropertyInfo (au, kAudioUnitProperty_ParameterList, kAudioUnitScope_Global, 0, &size, &writable);
        std::vector<AudioUnitParameterID> ids (size / sizeof (AudioUnitParameterID));
        AudioUnitGetProperty (au, kAudioUnitProperty_ParameterList, kAudioUnitScope_Global, 0, ids.data(), &size);
        return ids;
    }
    bool info (AudioUnitParameterID id, AudioUnitParameterInfo& i)
    {
        UInt32 size = sizeof (i); i = {};
        return AudioUnitGetProperty (au, kAudioUnitProperty_ParameterInfo, kAudioUnitScope_Global, id, &i, &size) == noErr;
    }
    float get (AudioUnitParameterID id) { float v = NAN; AudioUnitGetParameter (au, id, kAudioUnitScope_Global, 0, &v); return v; }
    void set (AudioUnitParameterID id, float v) { AudioUnitSetParameter (au, id, kAudioUnitScope_Global, 0, v, 0); }
};

static std::string nameOf (const AudioUnitParameterInfo& i)
{
    NSString* s = (i.flags & kAudioUnitParameterFlag_HasCFNameString) && i.cfNameString
                    ? (__bridge NSString*) i.cfNameString : [NSString stringWithUTF8String: i.name];
    return s.UTF8String;
}

int main (int argc, char** argv)
{
    @autoreleasepool
    {
        if (argc < 2) { fprintf (stderr, "usage: check_au_uninstalled <plugin.component>\n"); return 2; }
        [NSApplication sharedApplication];
        NSString* path = [[NSString stringWithUTF8String: argv[1]] stringByStandardizingPath];
        NSURL* url = [[NSURL fileURLWithPath: path] absoluteURL];
        CFBundleRef bundle = CFBundleCreate (nullptr, (__bridge CFURLRef) url);
        NSDictionary* entry = [[[NSBundle bundleWithURL: url] objectForInfoDictionaryKey: @"AudioComponents"] firstObject];
        if (bundle == nullptr || entry == nil) { fprintf (stderr, "not an Audio Unit: %s\n", argv[1]); return 2; }

        CFErrorRef error = nullptr;
        const bool loaded = CFBundleLoadExecutableAndReturnError (bundle, &error);
        if (! loaded && error) NSLog (@"%@", (__bridge NSError*) error);
        expect (loaded, "the file loads");
        if (! loaded) return 1;
        auto factory = (AudioComponentFactoryFunction) CFBundleGetFunctionPointerForName (bundle, (__bridge CFStringRef) entry[@"factoryFunction"]);
        expect (factory != nullptr, "its factory function is there");
        if (factory == nullptr) return 1;

        Dl_info image {};
        dladdr ((void*) factory, &image);
        char real[PATH_MAX] = {}, want[PATH_MAX] = {};
        realpath (image.dli_fname ? image.dli_fname : "", real);
        realpath (path.fileSystemRepresentation, want);
        printf ("  code under test: %s\n", real);
        expect (strncmp (real, want, strlen (want)) == 0, "the code comes from the file given, not from an installed copy");

        AudioComponentDescription desc {};
        desc.componentType = code (entry[@"type"]);
        desc.componentSubType = 'Tst0';
        desc.componentManufacturer = code (entry[@"manufacturer"]);
        AudioComponent component = AudioComponentRegister (&desc, CFSTR ("Sattari: uninstalled test copy"),
                                                           [entry[@"version"] unsignedIntValue], factory);
        expect (component != nullptr, "registers inside this process");
        if (component == nullptr) return 1;
        auto make = [&] (Unit& u) { return AudioComponentInstanceNew (component, &u.au) == noErr && u.au != nullptr; };

        Unit unit;
        expect (make (unit), "opens");
        if (unit.au == nullptr) return 1;

        for (double rate : { 44100.0, 48000.0, 88200.0, 96000.0, 192000.0 })
        {
            bool ok = true; std::string bad;
            for (UInt32 size : { 32u, 64u, 441u, 512u, 1024u, 4096u })
            {
                const auto err = unit.prepare (rate, size);
                const bool good = err == noErr && unit.render (size, 12) && unit.render (std::max (1u, size / 3), 4);
                if (! good) { ok = false; bad += " " + std::to_string (size) + " (init " + std::to_string (err) + ")"; }
            }
            expect (ok, "plays at " + std::to_string ((int) rate) + " Hz, 6 block sizes" + (ok ? "" : ", bad:" + bad));
        }
        expect (unit.prepare (48000.0, 512) == noErr, "set up at 48 kHz, 512");

        Float64 latency = -1; UInt32 size = sizeof (latency);
        AudioUnitGetProperty (unit.au, kAudioUnitProperty_Latency, kAudioUnitScope_Global, 0, &latency, &size);
        expect (latency >= 0 && latency < 1.0, "reports its latency (" + std::to_string (latency * 1000.0) + " ms)");

        const auto ids = unit.parameters();
        bool sane = ! ids.empty();
        for (auto id : ids)
        {
            AudioUnitParameterInfo i;
            if (! unit.info (id, i)) { sane = false; continue; }
            for (float v : { i.minValue, i.maxValue, i.defaultValue }) { unit.set (id, v); sane = sane && std::isfinite (unit.get (id)); }
        }
        expect (sane && unit.render (512, 8), std::to_string (ids.size()) + " parameters take both ends of their range");

        // Saved state. Values are compared the way a host sees them.
        auto randomise = [&] (Unit& u, int seed)
        {
            std::mt19937 random ((unsigned) seed);
            for (auto id : ids)
            {
                AudioUnitParameterInfo i; u.info (id, i);
                u.set (id, i.minValue + (i.maxValue - i.minValue) * std::uniform_real_distribution<float> (0, 1) (random));
            }
            u.render (512, 4); pump (0.3);
        };
        auto values = [&] (Unit& u) { std::vector<float> v; for (auto id : ids) v.push_back (u.get (id)); return v; };
        auto save = [&] (Unit& u)
        {
            CFPropertyListRef state = nullptr; UInt32 bytes = sizeof (state);
            AudioUnitGetProperty (u.au, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &state, &bytes);
            return state;
        };
        auto load = [&] (Unit& u, CFPropertyListRef state)
        {
            const bool ok = state && AudioUnitSetProperty (u.au, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &state, sizeof (state)) == noErr;
            u.render (512, 4); pump (0.3);
            return ok;
        };
        // settle: the wanted value was set by a host, so a switch or list may hold a
        // value between two steps; coming back on the nearest step is right.
        auto countWrong = [&] (const std::vector<float>& wanted, Unit& u, bool settle)
        {
            int wrong = 0;
            for (size_t n = 0; n < ids.size(); ++n)
            {
                AudioUnitParameterInfo i; u.info (ids[n], i);
                const auto name = nameOf (i);
                const bool steps = i.unit == kAudioUnitParameterUnit_Boolean || i.unit == kAudioUnitParameterUnit_Indexed;
                const float want = settle && steps ? std::round (wanted[n]) : wanted[n];
                const float got = u.get (ids[n]), range = std::max (1.0e-9f, i.maxValue - i.minValue);
                // Opening a project never starts a channel or a microphone, on purpose.
                const bool stops = (name.size() > 5 && name.compare (name.size() - 5, 5, " Play") == 0) || name == "Mic/Input Monitor";
                const bool bad = stops ? (got - i.minValue) / range > 0.5f : std::fabs (got - want) / range > 0.02f;
                if (bad && wrong++ < 12) printf ("        %s: %g came back as %g\n", name.c_str(), want, got);
            }
            return wrong;
        };
        for (int seed : { 11, 12, 13 })
        {
            randomise (unit, seed);
            const auto wanted = values (unit);
            auto state = save (unit);
            Unit other;
            const bool ok = state && make (other) && other.prepare (48000.0, 512) == noErr && load (other, state);
            const int wrong = ok ? countWrong (wanted, other, true) : -1;
            expect (wrong == 0, "a second copy restores every parameter, random set " + std::to_string (seed) + " (" + std::to_string (wrong) + " wrong)");
            if (! ok) { if (state) CFRelease (state); continue; }

            // pluginval's check, which the VST3 failed on 2026-12-12: restore into a copy
            // whose switches were left between steps. They must not stay there.
            const auto clean = values (other);
            auto cleanState = save (other);
            randomise (other, seed + 100);
            const bool again = load (other, cleanState);
            const int stuck = again ? countWrong (clean, other, false) : -1;
            expect (stuck == 0, "restoring over in-between values, random set " + std::to_string (seed) + " (" + std::to_string (stuck) + " wrong)");
            if (cleanState) CFRelease (cleanState);
            CFRelease (state);
        }

        // The window: the class a host asks for, opened and closed three times.
        {
            UInt32 bytes = 0; Boolean writable = false; bool ok = false;
            NSSize seen = NSZeroSize;
            if (AudioUnitGetPropertyInfo (unit.au, kAudioUnitProperty_CocoaUI, kAudioUnitScope_Global, 0, &bytes, &writable) == noErr && bytes >= sizeof (AudioUnitCocoaViewInfo))
            {
                std::vector<char> raw (bytes);
                auto* info = (AudioUnitCocoaViewInfo*) raw.data();
                if (AudioUnitGetProperty (unit.au, kAudioUnitProperty_CocoaUI, kAudioUnitScope_Global, 0, info, &bytes) == noErr)
                {
                    NSBundle* viewBundle = [NSBundle bundleWithURL: (__bridge NSURL*) info->mCocoaAUViewBundleLocation];
                    Class cls = [viewBundle classNamed: (__bridge NSString*) info->mCocoaAUViewClass[0]];
                    ok = cls != nil;
                    for (int round = 0; ok && round < 3; ++round)
                        @autoreleasepool
                        {
                            NSView* view = [(id<AUCocoaUIBase>) [[cls alloc] init] uiViewForAudioUnit: unit.au withSize: NSMakeSize (1280, 800)];
                            ok = view != nil;
                            seen = view.frame.size;
                            pump (0.3);
                            ok = unit.render (512, 8) && ok;
                        }
                }
            }
            expect (ok && seen.width >= 600 && seen.height >= 400,
                    "opens and closes its window three times (" + std::to_string ((int) seen.width) + " x " + std::to_string ((int) seen.height) + ")");
        }
        {
            Unit many[4]; bool ok = true;
            for (auto& u : many) ok = ok && make (u) && u.prepare (48000.0, 512) == noErr && u.render (512, 8);
            expect (ok, "four copies at once");
        }
        printf (failures == 0 ? "AU check: PASS\n" : "AU check: %d FAILED\n", failures);
        fflush (stdout);
    }
    return failures == 0 ? 0 : 1;
}
