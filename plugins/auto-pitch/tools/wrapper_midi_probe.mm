// macOS wrapper contract; loads the exact candidate without installing it.
// Build from repo root:
// clang++ -std=c++17 -O2 -fobjc-arc \
//   -I third_party/JUCE/modules/juce_audio_processors_headless/format_types/VST3_SDK \
//   plugins/auto-pitch/tools/wrapper_midi_probe.mm \
//   -framework Cocoa -framework AudioToolbox -o /tmp/wrapper-midi-probe
// Run: wrapper-midi-probe /absolute/path/to/plugin.component Ap01
//      wrapper-midi-probe /absolute/path/to/plugin.vst3
// POLY's AU subtype argument is Poly. This tests wrapper/API support, not DAW routing.
#import <Cocoa/Cocoa.h>
#include <AudioToolbox/AudioToolbox.h>
#include <pluginterfaces/base/ipluginbase.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <cstdio>
#include <cstring>
#include <stdexcept>

static void require (bool condition, const char* message)
{
    if (! condition) throw std::runtime_error (message);
}

static OSType fourcc (NSString* text)
{
    const char* bytes = [text UTF8String];
    require (bytes != nullptr && std::strlen (bytes) == 4, "invalid four-character identity");
    return (OSType) ((unsigned char) bytes[0] << 24)
         | (OSType) ((unsigned char) bytes[1] << 16)
         | (OSType) ((unsigned char) bytes[2] << 8)
         | (OSType) ((unsigned char) bytes[3]);
}

static void checkAU (CFBundleRef bundle, const char* expectedSubtype)
{
    NSArray* components = (__bridge NSArray*) CFBundleGetValueForInfoDictionaryKey (bundle, CFSTR ("AudioComponents"));
    require ([components count] == 1, "expected exactly one registered AU identity");
    NSDictionary* metadata = components[0];
    require ([metadata[@"type"] isEqualToString:@"aufx"], "existing AU effect identity changed");
    require ([metadata[@"subtype"] isEqualToString:[NSString stringWithUTF8String:expectedSubtype]], "AU subtype changed");
    require ([metadata[@"manufacturer"] isEqualToString:@"Satr"], "AU manufacturer changed");
    AudioComponentDescription description { fourcc (metadata[@"type"]), fourcc (metadata[@"subtype"]),
                                            fourcc (metadata[@"manufacturer"]), 0, 0 };
    auto factory = reinterpret_cast<AudioComponentFactoryFunction> (
        CFBundleGetFunctionPointerForName (bundle, (__bridge CFStringRef) metadata[@"factoryFunction"]));
    require (factory != nullptr, "AU factory symbol missing");
    // Registration is private to this process; it neither copies the bundle nor
    // changes the system's installed plugin registry.
    const auto component = AudioComponentRegister (&description, CFSTR ("Sattari candidate MIDI probe"),
                                                    [metadata[@"version"] unsignedIntValue], factory);
    require (component != nullptr, "process-local AU registration failed");
    CFStringRef registeredName = nullptr;
    const auto named = AudioComponentCopyName (component, &registeredName);
    const bool localFactory = named == noErr && registeredName != nullptr
        && CFStringCompare (registeredName, CFSTR ("Sattari candidate MIDI probe"), 0) == kCFCompareEqualTo;
    if (registeredName != nullptr) CFRelease (registeredName);
    require (localFactory, "AU registration resolved an installed component instead of the candidate factory");
    AudioUnit unit = nullptr;
    require (AudioComponentInstanceNew (component, &unit) == noErr, "AU instance creation failed");
    const auto initialize = AudioUnitInitialize (unit);
    if (initialize != noErr)
    {
        AudioComponentInstanceDispose (unit);
        throw std::runtime_error ("AU initialization failed");
    }
    const auto on = MusicDeviceMIDIEvent (unit, 0x90, 60, 100, 7);
    const auto off = MusicDeviceMIDIEvent (unit, 0x80, 60, 0, 13);
    const auto cc = MusicDeviceMIDIEvent (unit, 0xb0, 123, 0, 17);
    AudioUnitUninitialize (unit);
    AudioComponentInstanceDispose (unit);
    std::printf ("AU aufx/%s/Satr: MIDI note-on=%d note-off=%d CC=%d\n", expectedSubtype,
                 (int) on, (int) off, (int) cc);
    require (on == noErr && off == noErr && cc == noErr, "AU wrapper rejected incoming MIDI");
}

static void checkVST3 (CFBundleRef bundle)
{
    using namespace Steinberg;
    auto entry = reinterpret_cast<bool (*) (CFBundleRef)> (CFBundleGetFunctionPointerForName (bundle, CFSTR ("bundleEntry")));
    auto leave = reinterpret_cast<bool (*) ()> (CFBundleGetFunctionPointerForName (bundle, CFSTR ("bundleExit")));
    auto getFactory = reinterpret_cast<IPluginFactory* (*) ()> (CFBundleGetFunctionPointerForName (bundle, CFSTR ("GetPluginFactory")));
    require (entry != nullptr && leave != nullptr && getFactory != nullptr, "VST3 entry symbols missing");
    require (entry (bundle), "VST3 bundle initialization failed");
    auto* factory = getFactory();
    require (factory != nullptr, "VST3 factory missing");
    bool found = false, passed = false;
    for (int32 i = 0; i < factory->countClasses(); ++i)
    {
        PClassInfo info {};
        if (factory->getClassInfo (i, &info) != kResultOk || std::strcmp (info.category, "Audio Module Class") != 0)
            continue;
        found = true;
        Vst::IComponent* component = nullptr;
        const auto create = factory->createInstance (info.cid, Vst::IComponent_iid,
                                                      reinterpret_cast<void**> (&component));
        if (create != kResultOk || component == nullptr) continue;
        const auto initialized = component->initialize (nullptr);
        const int32 inputs = component->getBusCount (Vst::kEvent, Vst::kInput);
        Vst::BusInfo bus {};
        const auto metadata = component->getBusInfo (Vst::kEvent, Vst::kInput, 0, bus);
        const auto activate = component->activateBus (Vst::kEvent, Vst::kInput, 0, true);
        passed = initialized == kResultOk && inputs == 1 && metadata == kResultOk
                 && bus.channelCount == 16 && activate == kResultOk;
        std::printf ("VST3 %s: incoming event buses=%d MIDI channels=%d activate=%d\n",
                     info.name, (int) inputs, (int) bus.channelCount, (int) activate);
        component->terminate();
        component->release();
        break;
    }
    factory->release();
    leave();
    require (found && passed, "VST3 wrapper does not expose the required MIDI input bus");
}

int main (int argc, char** argv)
{
    @autoreleasepool
    {
        try
        {
            require (argc == 2 || argc == 3, "usage: wrapper-midi-probe absolute-bundle-path [AU-subtype]");
            [NSApplication sharedApplication];
            NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:argv[1]] isDirectory:YES];
            CFBundleRef bundle = CFBundleCreate (kCFAllocatorDefault, (__bridge CFURLRef) url);
            require (bundle != nullptr && CFBundleLoadExecutable (bundle), "could not load exact candidate bundle");
            if (argc == 3) checkAU (bundle, argv[2]);
            else checkVST3 (bundle);
            // AU registration retains function pointers until process exit; do
            // not unload executable code while the component remains registered.
            CFRelease (bundle);
            std::puts ("PASS: MIDI wrapper contract (host routing remains a separate acceptance check)");
            return 0;
        }
        catch (const std::exception& error)
        {
            std::fprintf (stderr, "FAIL: %s\n", error.what());
            return 1;
        }
    }
}
