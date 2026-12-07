// Sattari exact-bundle host matrix.
//
// Loads the EXACT built .component / .vst3 by path (an AU is registered inside
// this process only, under a private manufacturer code, so an older installed
// copy can never be picked up; nothing is installed) and runs the automatable
// part of the DAW acceptance matrix through JUCE's plugin hosting:
//   load/identity · SR x buffer playback + block-size consistency · realtime vs
//   offline · state save/reopen · bypass == delayed dry · automation clicks ·
//   transport loops/seeks · four instances · MIDI target · editor open/close ·
//   sample-rate change.
// This is not a DAW: it does not prove Logic/Ableton routing, device scheduling,
// listening quality or ARA binding. Exit 0 = every gate passed, 1 = a gate
// failed, 2 = could not load.
//
//   SattariHostMatrix <bundle.component|bundle.vst3> [--report out.json] [--quick]
#import <Foundation/Foundation.h>
#include <AudioToolbox/AudioToolbox.h>
#include <JuceHeader.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace
{
using Buffer = juce::AudioBuffer<float>;
constexpr double kTwoPi = 6.283185307179586;

struct Check { juce::String id, detail; bool pass = true; };
std::vector<Check> checks;
void record (const juce::String& id, bool pass, const juce::String& detail)
{
    checks.push_back ({ id, detail, pass });
    std::printf ("%-22s %-5s %s\n", id.toRawUTF8(), pass ? "PASS" : "FAIL", detail.toRawUTF8());
    std::fflush (stdout);
}
juce::String f (double v, int dp = 6) { return juce::String (v, dp); }

// ---------- deterministic vocal-like phrase: detuned C-major notes, vibrato, breath, gaps, stereo ----------
Buffer makePhrase (double sr, double seconds)
{
    const int n = (int) (sr * seconds);
    Buffer b (2, n);
    b.clear();
    static const int degrees[] = { 0, 2, 4, 5, 7, 9, 7, 4 };
    static const double detune[] = { 35, -30, 40, -25, 30, -40, 20, -35 };
    const int noteLen = (int) (0.42 * sr), gap = (int) (0.06 * sr);
    juce::uint32 rng = 0x2545F491u;
    double ph = 0.0;
    for (int k = 0, start = (int) (0.1 * sr); start + noteLen < n; ++k, start += noteLen + gap)
    {
        const double hz = 220.0 * std::pow (2.0, (degrees[k % 8] + detune[k % 8] / 100.0) / 12.0);
        for (int i = 0; i < noteLen; ++i)
        {
            const double t = i / sr;
            const double vib = 0.12 * std::clamp ((t - 0.15) / 0.1, 0.0, 1.0) * std::sin (kTwoPi * 5.5 * t);
            ph += kTwoPi * hz * std::pow (2.0, vib / 12.0) / sr;
            rng = rng * 1664525u + 1013904223u;
            const double noise = ((double) rng / 4294967295.0) * 2.0 - 1.0;
            double env = 1.0;
            if (i < (int) (0.015 * sr)) env = i / (0.015 * sr);
            if (i > noteLen - (int) (0.025 * sr)) env = std::max (0.0, (noteLen - i) / (0.025 * sr));
            const float s = (float) (0.22 * env * (std::sin (ph) + 0.5 * std::sin (2 * ph) + 0.28 * std::sin (3 * ph)
                                                   + 0.14 * std::sin (4 * ph) + 0.04 * noise));
            b.setSample (0, start + i, s);
            b.setSample (1, start + i, 0.9f * s);
        }
    }
    return b;
}

// ---------- host play head (sample clock, optional loop) ----------
struct HostHead final : juce::AudioPlayHead
{
    double sr = 48000.0, bpm = 120.0;
    juce::int64 pos = 0;
    bool playing = true, looping = false;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo p;
        p.setTimeInSamples (pos);
        p.setTimeInSeconds ((double) pos / sr);
        p.setBpm (bpm);
        p.setPpqPosition ((double) pos / sr * bpm / 60.0);
        p.setIsPlaying (playing);
        p.setIsLooping (looping);
        p.setTimeSignature (juce::AudioPlayHead::TimeSignature { 4, 4 });
        return p;
    }
};

struct RenderOpts
{
    double sr = 48000.0;
    int block = 128;
    bool offline = false, bypass = false, automate = false;
    bool sidechainSilent = false;      // enable the sidechain input bus and feed it silence
    double loopSeconds = 0.0;          // > 0: jump back to 0 every loopSeconds
    int midiNote = -1;                 // >= 0: hold this note for the whole render
    std::vector<int>* jumpsOut = nullptr;
};

juce::AudioProcessorParameter* findParam (juce::AudioPluginInstance& p, std::initializer_list<const char*> needles)
{
    for (auto* prm : p.getParameters())
    {
        const auto name = prm->getName (128).toLowerCase();
        juce::String id;
        if (auto* h = dynamic_cast<juce::HostedAudioProcessorParameter*> (prm)) id = h->getParameterID().toLowerCase();
        for (auto* n : needles)
            if (name == juce::String (n) || id == juce::String (n)) return prm;
    }
    for (auto* prm : p.getParameters())
    {
        const auto name = prm->getName (128).toLowerCase();
        for (auto* n : needles)
            if (name.contains (n)) return prm;
    }
    return nullptr;
}

bool gSidechainOn = false;
void prepare (juce::AudioPluginInstance& p, double sr, int block, bool offline)
{
    p.releaseResources();
    p.enableAllBuses();
    // Main buses only, like a plain insert: a connected sidechain changes AutoKey's
    // analysis source, so it stays disabled (or silent) in every check.
    auto layout = p.getBusesLayout();
    for (int i = 1; i < layout.inputBuses.size(); ++i)
        layout.inputBuses.getReference (i) = gSidechainOn ? juce::AudioChannelSet::stereo() : juce::AudioChannelSet::disabled();
    p.setBusesLayout (layout);
    p.setNonRealtime (offline);
    p.setRateAndBufferSizeDetails (sr, block);
    p.prepareToPlay (sr, block);
}

Buffer render (juce::AudioPluginInstance& p, const Buffer& in, const RenderOpts& o, bool doPrepare = true)
{
    gSidechainOn = o.sidechainSilent;
    if (doPrepare) prepare (p, o.sr, o.block, o.offline);
    gSidechainOn = false;
    HostHead head; head.sr = o.sr; head.looping = o.loopSeconds > 0.0;
    p.setPlayHead (&head);
    const int chans = std::max ({ p.getTotalNumInputChannels(), p.getTotalNumOutputChannels(), 1 });
    const int n = in.getNumSamples();
    Buffer out (chans, n);
    Buffer block (chans, o.block);
    juce::MidiBuffer midi;
    auto* amount = o.automate ? findParam (p, { "amount", "speed", "retune speed", "retune" }) : nullptr;
    auto* bypassParam = p.getBypassParameter();
    if (o.bypass && bypassParam != nullptr) bypassParam->setValueNotifyingHost (1.0f);
    const juce::int64 loopLen = (juce::int64) (o.loopSeconds * o.sr);
    bool noteOn = false;
    for (int pos = 0; pos < n; pos += o.block)
    {
        const int len = std::min (o.block, n - pos);
        block.setSize (chans, len, false, false, true);
        block.clear();
        for (int c = 0; c < std::min (chans, in.getNumChannels()); ++c) block.copyFrom (c, 0, in, c, pos, len);
        midi.clear();
        if (o.midiNote >= 0 && ! noteOn) { midi.addEvent (juce::MidiMessage::noteOn (1, o.midiNote, (juce::uint8) 100), 0); noteOn = true; }
        if (amount != nullptr) amount->setValueNotifyingHost ((float) (0.5 + 0.5 * std::sin (kTwoPi * pos / (o.sr * 0.7))));
        if (o.bypass && bypassParam == nullptr) p.processBlockBypassed (block, midi);
        else p.processBlock (block, midi);
        for (int c = 0; c < chans; ++c) out.copyFrom (c, pos, block, c, 0, len);
        head.pos += len;
        if (loopLen > 0 && head.pos >= loopLen) { head.pos = 0; if (o.jumpsOut) o.jumpsOut->push_back (pos + len); }
    }
    if (o.bypass && bypassParam != nullptr) bypassParam->setValueNotifyingHost (0.0f);
    p.setPlayHead (nullptr);
    // Measure only the plugin's real output channels (the buffer also carries any
    // sidechain input channels, which are not output).
    out.setSize (std::max (1, std::min (chans, p.getTotalNumOutputChannels())), n, true, false, true);
    return out;
}

struct Stats { bool finite = true; double rms = 0, peak = 0; };
Stats stats (const Buffer& b, int from = 0)
{
    Stats s; double acc = 0; long cnt = 0;
    for (int c = 0; c < b.getNumChannels(); ++c)
        for (int i = from; i < b.getNumSamples(); ++i)
        {
            const float v = b.getSample (c, i);
            if (! std::isfinite (v)) { s.finite = false; continue; }
            acc += (double) v * v; ++cnt; s.peak = std::max (s.peak, (double) std::abs (v));
        }
    s.rms = cnt ? std::sqrt (acc / cnt) : 0.0;
    return s;
}
double maxDiff (const Buffer& a, const Buffer& b, int from = 0)
{
    double m = 0;
    const int ch = std::min (a.getNumChannels(), b.getNumChannels()), n = std::min (a.getNumSamples(), b.getNumSamples());
    for (int c = 0; c < ch; ++c)
        for (int i = from; i < n; ++i)
            m = std::max (m, (double) std::abs (a.getSample (c, i) - b.getSample (c, i)));
    return m;
}

// YIN median f0 of channel 0 over [from, to)
double medianPitch (const Buffer& b, double sr, int from, int to)
{
    const int W = 2048, maxLag = (int) (sr / 70.0), minLag = (int) (sr / 1000.0);
    std::vector<double> f0s, d ((size_t) maxLag + 1);
    const float* x = b.getReadPointer (0);
    for (int s = from; s + W + maxLag < to; s += 1024)
    {
        double e = 0; for (int i = 0; i < W; ++i) e += (double) x[s + i] * x[s + i];
        if (e / W < 1e-5) continue;
        for (int tau = 1; tau <= maxLag; ++tau) { double acc = 0; for (int i = 0; i < W; ++i) { const double df = x[s + i] - x[s + i + tau]; acc += df * df; } d[(size_t) tau] = acc; }
        double run = 0; int best = -1;
        for (int tau = 1; tau <= maxLag; ++tau) { run += d[(size_t) tau]; const double cm = run > 0 ? d[(size_t) tau] * tau / run : 1.0; if (tau >= minLag && cm < 0.15) { best = tau; while (best + 1 <= maxLag && d[(size_t) best + 1] < d[(size_t) best]) ++best; break; } }
        if (best > 0) f0s.push_back (sr / best);
    }
    if (f0s.empty()) return 0.0;
    std::sort (f0s.begin(), f0s.end());
    return f0s[f0s.size() / 2];
}

// ---------- loading ----------
struct Loader
{
    juce::AudioPluginFormatManager fm;
    juce::PluginDescription desc;
    juce::String error, auIdentifier;
    bool ok = false;

    explicit Loader (const juce::File& bundle)
    {
        juce::addDefaultFormatsToManager (fm);
        juce::OwnedArray<juce::PluginDescription> found;
        if (bundle.hasFileExtension ("vst3"))
        {
            for (auto* fmt : fm.getFormats())
                if (fmt->getName() == "VST3") fmt->findAllTypesForFile (found, bundle.getFullPathName());
        }
        else if (bundle.hasFileExtension ("component"))
        {
            if (! registerAU (bundle)) return;
            for (auto* fmt : fm.getFormats())
                if (fmt->getName() == "AudioUnit") fmt->findAllTypesForFile (found, auIdentifier);
        }
        if (found.isEmpty()) { if (error.isEmpty()) error = "no plugin type found in bundle"; return; }
        desc = *found[0];
        ok = true;
    }

    // Register the exact bundle's AU factory in this process only, under a private
    // manufacturer code ('SxHM') so lookup can never resolve to an installed copy.
    bool registerAU (const juce::File& bundle)
    {
        NSURL* url = [NSURL fileURLWithPath: [NSString stringWithUTF8String: bundle.getFullPathName().toRawUTF8()]];
        CFBundleRef b = CFBundleCreate (kCFAllocatorDefault, (__bridge CFURLRef) url);
        if (b == nullptr || ! CFBundleLoadExecutable (b)) { error = "cannot load AU bundle executable"; return false; }
        NSArray* entries = (__bridge NSArray*) CFBundleGetValueForInfoDictionaryKey (b, CFSTR ("AudioComponents"));
        if (entries.count == 0) { error = "AU bundle has no AudioComponents"; return false; }
        NSDictionary* e = entries[0];
        auto code = [] (NSString* s) { const char* c = s.UTF8String; return (OSType) (((OSType) c[0] << 24) | ((OSType) c[1] << 16) | ((OSType) c[2] << 8) | (OSType) c[3]); };
        AudioComponentDescription d {};
        d.componentType = code (e[@"type"]);
        d.componentSubType = code (e[@"subtype"]);
        d.componentManufacturer = 'SxHM';
        auto factory = (AudioComponentFactoryFunction) CFBundleGetFunctionPointerForName (b, (__bridge CFStringRef) e[@"factoryFunction"]);
        if (factory == nullptr) { error = "AU factory function not found"; return false; }
        if (AudioComponentRegister (&d, CFSTR ("Sattari host-matrix exact bundle"), [e[@"version"] unsignedIntValue], factory) == nullptr)
        { error = "AudioComponentRegister failed"; return false; }
        juce::String prefix = "AudioUnit:";
        if (d.componentType == kAudioUnitType_MusicDevice) prefix << "Synths/";
        else if (d.componentType == kAudioUnitType_MusicEffect || d.componentType == kAudioUnitType_Effect) prefix << "Effects/";
        else if (d.componentType == kAudioUnitType_MIDIProcessor) prefix << "MidiEffects/";
        auto os = [] (OSType t) { char c[5] = { (char) (t >> 24), (char) (t >> 16), (char) (t >> 8), (char) t, 0 }; return juce::String (c); };
        auIdentifier = prefix + os (d.componentType) + "," + os (d.componentSubType) + "," + os (d.componentManufacturer);
        return true;
    }

    std::unique_ptr<juce::AudioPluginInstance> create (double sr, int block)
    {
        juce::String err;
        auto inst = fm.createPluginInstance (desc, sr, block, err);
        if (inst == nullptr) error = err;
        return inst;
    }
};
} // namespace

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    if (argc < 2) { std::fprintf (stderr, "usage: SattariHostMatrix <bundle> [--report out.json] [--quick]\n"); return 2; }
    const juce::File bundle { juce::String (argv[1]) };
    juce::File report;
    bool quick = false;
    for (int i = 2; i < argc; ++i)
    {
        const juce::String a (argv[i]);
        if (a == "--report" && i + 1 < argc) report = juce::File (juce::String (argv[++i]));
        else if (a == "--quick") quick = true;
    }

    Loader L (bundle);
    if (! L.ok) { std::fprintf (stderr, "LOAD FAILED: %s\n", L.error.toRawUTF8()); return 2; }
    auto ref = L.create (48000.0, 128);
    if (ref == nullptr) { std::fprintf (stderr, "INSTANTIATE FAILED: %s\n", L.error.toRawUTF8()); return 2; }
    std::printf ("Bundle   %s\nPlugin   %s %s by %s (%s)  in %d / out %d  midi-in %d\n", bundle.getFullPathName().toRawUTF8(),
                 L.desc.name.toRawUTF8(), L.desc.version.toRawUTF8(), L.desc.manufacturerName.toRawUTF8(), L.desc.pluginFormatName.toRawUTF8(),
                 ref->getTotalNumInputChannels(), ref->getTotalNumOutputChannels(), (int) ref->acceptsMidi());
    record ("load", true, L.desc.pluginFormatName + " " + L.desc.name + " " + L.desc.version);
    if (std::getenv ("SATTARI_HM_DUMP") != nullptr)
    {
        prepare (*ref, 48000.0, 128, false);
        auto lay = ref->getBusesLayout();
        std::printf ("DUMP buses in:");
        for (auto& b : lay.inputBuses) std::printf (" [%s]", b.getDescription().toRawUTF8());
        std::printf (" out:");
        for (auto& b : lay.outputBuses) std::printf (" [%s]", b.getDescription().toRawUTF8());
        std::printf ("\n");
        for (auto* prm : ref->getParameters())
            std::printf ("DUMP %-32s = %s\n", prm->getName (40).toRawUTF8(), prm->getCurrentValueAsText().toRawUTF8());
    }
    // Every check starts from the freshly created instance's state.
    juce::MemoryBlock baseline;
    ref->getStateInformation (baseline);
    auto restore = [&] { ref->setStateInformation (baseline.getData(), (int) baseline.getSize()); };

    const double secs = quick ? 4.0 : 8.0;
    const std::vector<double> rates = quick ? std::vector<double> { 48000.0 } : std::vector<double> { 44100.0, 48000.0, 96000.0 };
    const std::vector<int> blocks = quick ? std::vector<int> { 64, 512 } : std::vector<int> { 64, 128, 512 };

    // 1. SR x buffer playback; block-size consistency; constant latency.
    for (double sr : rates)
    {
        const auto in = makePhrase (sr, secs);
        Buffer refOut; int refLatency = -1;
        for (int bs : blocks)
        {
            const auto out = render (*ref, in, { sr, bs });
            const int lat = ref->getLatencySamples();
            const auto st = stats (out);
            const bool ok = st.finite && st.rms > 1.0e-4 && st.peak < 4.0;
            juce::String detail = "sr " + juce::String ((int) sr) + " bs " + juce::String (bs) + ": latency " + juce::String (lat)
                                + " rms " + f (st.rms, 4) + " peak " + f (st.peak, 3) + (st.finite ? "" : " NONFINITE");
            {
                detail << " ch-rms";
                for (int c = 0; c < out.getNumChannels(); ++c) detail << " " << f (out.getRMSLevel (c, 0, out.getNumSamples()), 4);
            }
            if (refLatency < 0) { refLatency = lat; refOut = out; }
            else
            {
                const double d = maxDiff (refOut, out);
                detail << " | vs bs " << blocks[0] << ": max diff " << f (d, 7) << (lat == refLatency ? "" : " LATENCY CHANGED");
                record ("blocksize " + juce::String ((int) sr / 1000) + "k/" + juce::String (bs), ok && d <= 1.0e-3 && lat == refLatency, detail);
                continue;
            }
            record ("playback " + juce::String ((int) sr / 1000) + "k/" + juce::String (bs), ok, detail);
        }
    }

    const double sr = 48000.0;
    const auto in = makePhrase (sr, secs);

    restore();
    // 2. realtime vs offline render (playback vs bounce).
    {
        const auto rt = render (*ref, in, { sr, 128, false });
        const auto off = render (*ref, in, { sr, 128, true });
        const double d = maxDiff (rt, off);
        record ("offline==realtime", d <= 1.0e-3, "48k/128 max diff " + f (d, 7));
    }

    restore();
    // 2b. a connected but SILENT sidechain must not change the result (it is what an
    //     AU host such as Logic feeds when no sidechain is chosen).
    {
        const auto off = render (*ref, in, { sr, 128 });
        const auto offIns = ref->getTotalNumInputChannels();
        RenderOpts o { sr, 128 }; o.sidechainSilent = true;
        const auto on = render (*ref, in, o);
        const auto onIns = ref->getTotalNumInputChannels();
        if (onIns == offIns)
            record ("silent sidechain", true, "INFO: sidechain bus state cannot be changed by the host in this format ("
                                               + juce::String (onIns) + " input channels either way)");
        else
        {
            const double d = maxDiff (off, on);
            record ("silent sidechain", d <= 1.0e-6, "inputs " + juce::String (offIns) + " -> " + juce::String (onIns)
                                                      + " (silent sidechain): max diff " + f (d, 7));
        }
    }
    restore();
    // 3. state save -> fresh instance reopen: parameters and audio identical.
    {
        int changed = 0;
        for (auto* prm : ref->getParameters())
        {
            const auto name = prm->getName (128).toLowerCase();
            if (name.contains ("amount") || name.contains ("speed") || name.contains ("humaniz") || name.contains ("output"))
            { prm->setValueNotifyingHost (0.37f); ++changed; }
        }
        const auto a = render (*ref, in, { sr, 128 });
        juce::MemoryBlock state;
        ref->getStateInformation (state);
        auto fresh = L.create (sr, 128);
        bool loaded = fresh != nullptr;
        double paramDelta = 0.0, audio = 1.0;
        int textMismatch = 0;
        if (loaded)
        {
            fresh->setStateInformation (state.getData(), (int) state.getSize());
            const auto& pa = ref->getParameters(); const auto& pb = fresh->getParameters();
            for (int i = 0; i < std::min (pa.size(), pb.size()); ++i)
            {
                paramDelta = std::max (paramDelta, (double) std::abs (pa[i]->getValue() - pb[i]->getValue()));
                if (pa[i]->getCurrentValueAsText() != pb[i]->getCurrentValueAsText()) ++textMismatch;
            }
            const auto b = render (*fresh, in, { sr, 128 });
            audio = maxDiff (a, b);
        }
        record ("state reopen", loaded && textMismatch == 0 && audio <= 1.0e-6,
                juce::String (changed) + " params changed, state " + juce::String ((int) state.getSize()) + " bytes, "
                + juce::String (textMismatch) + " displayed-value mismatches (raw max delta " + f (paramDelta, 7)
                + ", stepped params snap), audio max diff " + f (audio, 7));
        for (auto* prm : ref->getParameters()) prm->setValueNotifyingHost (prm->getDefaultValue());
    }

    restore();
    // 4. bypass == latency-aligned dry input.
    {
        RenderOpts o { sr, 128 }; o.bypass = true;
        const auto out = render (*ref, in, o);
        const int lat = ref->getLatencySamples();
        double d = 0.0;
        for (int c = 0; c < std::min (out.getNumChannels(), in.getNumChannels()); ++c)
            for (int i = lat; i < in.getNumSamples(); ++i)
                d = std::max (d, (double) std::abs (out.getSample (c, i) - in.getSample (c, i - lat)));
        record ("bypass==dry", d <= 1.0e-4, juce::String (ref->getBypassParameter() ? "host bypass parameter" : "processBlockBypassed")
                                             + ", latency " + juce::String (lat) + ", max diff vs delayed dry " + f (d, 7));
    }

    restore();
    // 5. automation sweep: no NaN, no click larger than the input's own steps.
    {
        RenderOpts o { sr, 128 }; o.automate = true;
        const auto out = render (*ref, in, o);
        double stepIn = 0, stepOut = 0;
        for (int i = 1; i < in.getNumSamples(); ++i) stepIn = std::max (stepIn, (double) std::abs (in.getSample (0, i) - in.getSample (0, i - 1)));
        for (int i = 1; i < out.getNumSamples(); ++i) stepOut = std::max (stepOut, (double) std::abs (out.getSample (0, i) - out.getSample (0, i - 1)));
        const auto st = stats (out);
        record ("automation", st.finite && stepOut <= 1.5 * stepIn + 0.05,
                "amount/speed swept each block: max sample step out " + f (stepOut, 4) + " vs in " + f (stepIn, 4) + (st.finite ? "" : " NONFINITE"));
    }

    restore();
    // 6. transport loop/seek: playback continues after every jump.
    {
        std::vector<int> jumps;
        RenderOpts o { sr, 128 }; o.loopSeconds = 1.7; o.jumpsOut = &jumps;
        const auto out = render (*ref, in, o);
        int silentAfter = 0;
        for (int j : jumps)
        {
            const int a = j + (int) (0.15 * sr), b = std::min (out.getNumSamples(), a + (int) (0.4 * sr));
            if (b - a < 1000) continue;
            double acc = 0; for (int i = a; i < b; ++i) acc += (double) out.getSample (0, i) * out.getSample (0, i);
            double accIn = 0; for (int i = a; i < b; ++i) accIn += (double) in.getSample (0, i) * in.getSample (0, i);
            if (accIn > 1e-3 && acc < 1e-6) ++silentAfter;
        }
        const auto st = stats (out);
        record ("loop/seek", st.finite && silentAfter == 0, juce::String ((int) jumps.size()) + " loop jumps, " + juce::String (silentAfter)
                                                       + " silent recoveries" + (st.finite ? "" : " NONFINITE"));
    }

    restore();
    // 7. four instances interleaved: isolated and identical to a single instance.
    {
        auto solo = L.create (sr, 128);
        const auto single = solo ? render (*solo, in, { sr, 128 }) : Buffer();
        std::vector<std::unique_ptr<juce::AudioPluginInstance>> inst;
        for (int k = 0; k < 4; ++k) if (auto p = L.create (sr, 128)) { prepare (*p, sr, 128, false); inst.push_back (std::move (p)); }
        double worst = 0;
        if (inst.size() == 4)
        {
            const int chans = std::max ({ inst[0]->getTotalNumInputChannels(), inst[0]->getTotalNumOutputChannels(), 1 });
            std::vector<Buffer> outs (4, Buffer (chans, in.getNumSamples()));
            std::vector<HostHead> heads (4);
            for (int k = 0; k < 4; ++k) { heads[(size_t) k].sr = sr; inst[(size_t) k]->setPlayHead (&heads[(size_t) k]); }
            Buffer blk (chans, 128); juce::MidiBuffer midi;
            for (int pos = 0; pos < in.getNumSamples(); pos += 128)
                for (int k = 0; k < 4; ++k)
                {
                    const int len = std::min (128, in.getNumSamples() - pos);
                    blk.setSize (chans, len, false, false, true);
                    blk.clear();
                    for (int c = 0; c < std::min (chans, in.getNumChannels()); ++c) blk.copyFrom (c, 0, in, c, pos, len);
                    midi.clear(); inst[(size_t) k]->processBlock (blk, midi);
                    for (int c = 0; c < chans; ++c) outs[(size_t) k].copyFrom (c, pos, blk, c, 0, len);
                    heads[(size_t) k].pos += len;
                }
            for (int k = 0; k < 4; ++k)
            {
                outs[(size_t) k].setSize (std::max (1, std::min (chans, inst[(size_t) k]->getTotalNumOutputChannels())), outs[(size_t) k].getNumSamples(), true, false, true);
                worst = std::max (worst, maxDiff (single, outs[(size_t) k]));
                inst[(size_t) k]->setPlayHead (nullptr);
            }
        }
        record ("four instances", inst.size() == 4 && worst <= 1.0e-6, juce::String ((int) inst.size()) + " instances, max diff vs single " + f (worst, 7));
    }

    restore();
    // 8. MIDI target: a held note should pull the output toward it.
    if (ref->acceptsMidi())
    {
        auto* midiTarget = findParam (*ref, { "miditarget", "midi target", "midi" });
        if (midiTarget != nullptr)
        {
            // Mono MIDI targeting is documented as inactive while the polyphonic
            // renderer runs (POLY's default); test it in the mono mode it applies to.
            auto* polyMode = findParam (*ref, { "polyphonic" });
            const bool polyWasOn = polyMode != nullptr && polyMode->getValue() > 0.5f;
            if (polyWasOn) polyMode->setValueNotifyingHost (0.0f);
            midiTarget->setValueNotifyingHost (1.0f);
            Buffer tone (2, (int) (sr * 3.0));
            for (int i = 0; i < tone.getNumSamples(); ++i)
            {
                const double ph = kTwoPi * 220.0 * i / sr;
                const float s = (float) (0.2 * (std::sin (ph) + 0.5 * std::sin (2 * ph) + 0.25 * std::sin (3 * ph)));
                tone.setSample (0, i, s); tone.setSample (1, i, s);
            }
            RenderOpts o { sr, 128 }; o.midiNote = 60;   // C4 (261.6 Hz) against an A3 (220 Hz) voice
            const auto out = render (*ref, tone, o);
            const double hzIn = medianPitch (tone, sr, (int) sr, tone.getNumSamples());
            const double hzOut = medianPitch (out, sr, (int) sr, out.getNumSamples());
            const double target = 261.6256;
            const bool moved = hzOut > 0 && std::abs (std::log2 (hzOut / target)) < std::abs (std::log2 (hzIn / target)) * 0.5;
            record ("midi target", moved, "param '" + midiTarget->getName (64) + "' on" + (polyWasOn ? " (Polyphonic off: mono targeting)" : "")
                                          + ", held C4: input " + f (hzIn, 1) + " Hz -> output " + f (hzOut, 1) + " Hz");
            midiTarget->setValueNotifyingHost (midiTarget->getDefaultValue());
        }
        else record ("midi target", true, "accepts MIDI; no MIDI-target parameter exposed (not applicable)");
    }
    else
        record ("midi input", true, "INFO: this build exposes no MIDI input in this format (e.g. an AU registered as a plain "
                                     "effect, 'aufx'), so MIDI targeting is unavailable to hosts here");

    // 9. editor open/close x10.
    if (ref->hasEditor())
    {
        int opened = 0;
        for (int k = 0; k < 10; ++k)
            if (std::unique_ptr<juce::AudioProcessorEditor> ed { ref->createEditorIfNeeded() })
            {
                ed->setSize (ed->getWidth() + 10, ed->getHeight() + 10);
                ++opened;
                ref->editorBeingDeleted (ed.get());
            }
        record ("editor open/close", opened == 10, juce::String (opened) + "/10 editors created, resized and destroyed");
    }

    restore();
    // 10. sample-rate change on a live instance.
    {
        const auto a = render (*ref, makePhrase (48000.0, 2.0), { 48000.0, 128 });
        const int lat48 = ref->getLatencySamples();
        const auto b = render (*ref, makePhrase (96000.0, 2.0), { 96000.0, 128 });
        const int lat96 = ref->getLatencySamples();
        const auto sa = stats (a), sb = stats (b);
        record ("sample-rate change", sa.finite && sb.finite && sb.rms > 1.0e-4,
                "48k latency " + juce::String (lat48) + " -> 96k latency " + juce::String (lat96) + ", output rms " + f (sb.rms, 4));
    }

    ref->releaseResources();
    int fails = 0;
    for (auto& c : checks) fails += c.pass ? 0 : 1;
    std::printf ("%d checks, %d FAILED\n", (int) checks.size(), fails);
    if (report != juce::File())
    {
        juce::Array<juce::var> arr;
        for (auto& c : checks) { auto* o = new juce::DynamicObject(); o->setProperty ("id", c.id); o->setProperty ("pass", c.pass); o->setProperty ("detail", c.detail); arr.add (juce::var (o)); }
        auto* root = new juce::DynamicObject();
        root->setProperty ("bundle", bundle.getFullPathName());
        root->setProperty ("plugin", L.desc.name); root->setProperty ("version", L.desc.version); root->setProperty ("format", L.desc.pluginFormatName);
        root->setProperty ("checks", arr); root->setProperty ("failed", fails);
        report.replaceWithText (juce::JSON::toString (juce::var (root)));
    }
    return fails == 0 ? 0 : 1;
}
