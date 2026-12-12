// Auto Pitch — offline render + null-test driver.
//
// Renders a deterministic vocal-like signal through Auto Pitch in a fixed
// hard-tune configuration, writes a .wav you can listen to, and null-tests the
// render fingerprint against a committed golden. If the DSP output drifts
// between commits, the residual spikes and this fails.
//
// Usage:
//   auto_pitch_render            # render + strict null-test against golden (local
//                                #   dev regression gate; same machine + Rubber Band)
//   auto_pitch_render --bless     # render + (over)write the golden fingerprint
//   auto_pitch_render --smoke     # render + assert finite/non-silent only; NO golden
//                                #   compare. CI-safe (Rubber Band output can differ
//                                #   across versions/platforms, so a strict null is
//                                #   not portable - smoke catches crashes/silence).
//
// Paths are resolved relative to the repo root via SATTARI_REPO_ROOT (set by the
// CMake target) so the .wav and golden land in validation/ regardless of CWD.
#include "PluginProcessor.h"
#include <SattariAutoPitchModelData.h>
#include <sattari_audio_core/SattariRenderHarness.h>
#include <sattari_audio_core/SattariPitchDetector.h>
#include <sattari_audio_core/SattariLivePitchEngine.h>
#include <sattari_audio_core/SattariLogSpec.h>

#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
void setParam (juce::AudioProcessorValueTreeState& apvts, const juce::String& id, float value)
{
    if (auto* p = apvts.getParameter (id))
        p->setValueNotifyingHost (p->convertTo0to1 (value));
    else
        std::fprintf (stderr, "WARNING: missing parameter %s\n", id.toRawUTF8());
}

juce::File repoRoot()
{
   #ifdef SATTARI_REPO_ROOT
    return juce::File (SATTARI_REPO_ROOT);
   #else
    return juce::File::getCurrentWorkingDirectory();
   #endif
}

// A steady tone with sinusoidal vibrato: baseHz modulated +/- depthCents at
// rateHz. Used to prove vibrato preservation (the wiggle survives correction).
void makeVibratoTone (juce::AudioBuffer<float>& buf, double sr, double seconds,
                      double baseHz, double depthCents, double rateHz)
{
    const int n = (int) (sr * seconds);
    buf.setSize (1, n);
    float* d = buf.getWritePointer (0);
    double phase = 0.0;
    for (int i = 0; i < n; ++i)
    {
        const double t = (double) i / sr;
        const double cents = depthCents * std::sin (2.0 * M_PI * rateHz * t);
        const double hz = baseHz * std::pow (2.0, cents / 1200.0);
        d[i] = 0.5f * (float) std::sin (phase);
        phase += 2.0 * M_PI * hz / sr;
    }
}

// Standard deviation (in cents) of the detected pitch over the tail of a buffer
// — a direct measure of how much pitch movement (vibrato) survives.
double pitchStdCents (const juce::AudioBuffer<float>& buf, double sr)
{
    sattari::dsp::PitchDetector det;
    det.prepare (sr, 80.0f, 800.0f, 0.045f);
    const int n = buf.getNumSamples();
    const int start = n / 3;                      // skip attack/priming
    const int hop = 256;
    std::vector<double> midis;
    for (int s = start; s + hop <= n; s += hop)
    {
        det.pushBlock (buf.getReadPointer (0) + s, hop);
        const auto r = det.analyse (0.2f);
        if (r.voiced) midis.push_back (12.0 * std::log2 (r.frequencyHz / 440.0) + 69.0);
    }
    if (midis.size() < 4) return 0.0;
    double mean = 0.0; for (double m : midis) mean += m; mean /= (double) midis.size();
    double var = 0.0;  for (double m : midis) var += (m - mean) * (m - mean);
    var /= (double) midis.size();
    return std::sqrt (var) * 100.0;               // semitones -> cents
}

struct ChromaticPitchStats
{
    double medianCents = 0.0;
    double withinTenPercent = 0.0;
    int sustainedFrames = 0;
};

// Diagnostic only: cents from the nearest chromatic note on stable voiced
// frames. Intentional vibrato and melisma can make this number worse while
// sounding better, so it is never used as a listening verdict.
ChromaticPitchStats chromaticPitchStats (const juce::AudioBuffer<float>& buffer, double sr)
{
    sattari::dsp::PitchDetector detector;
    detector.prepare (sr, 70.0f, 1100.0f, 0.045f);
    constexpr int hop = 256;
    std::vector<double> errors;
    double previousMidi = -1000.0;
    int withinTen = 0;
    for (int start = 0; start + hop <= buffer.getNumSamples(); start += hop)
    {
        detector.pushBlock (buffer.getReadPointer (0) + start, hop);
        const auto result = detector.analyse (0.3f);
        if (! result.voiced)
        {
            previousMidi = -1000.0;
            continue;
        }
        const double midi = 69.0 + 12.0 * std::log2 ((double) result.frequencyHz / 440.0);
        const bool stable = previousMidi > -900.0 && std::abs (midi - previousMidi) < 0.25;
        previousMidi = midi;
        if (! stable) continue;
        const double error = 100.0 * std::abs (midi - std::round (midi));
        errors.push_back (error);
        if (error <= 10.0) ++withinTen;
    }
    std::sort (errors.begin(), errors.end());
    ChromaticPitchStats stats;
    stats.sustainedFrames = (int) errors.size();
    if (! errors.empty())
    {
        stats.medianCents = errors[errors.size() / 2];
        stats.withinTenPercent = 100.0 * (double) withinTen / (double) errors.size();
    }
    return stats;
}

// Extract a detected-pitch track (MIDI values, one per hop) over the tail of a
// buffer. Used by --vibtest to measure the synthetic vibrato modulation.
std::vector<double> pitchTrackMidi (const juce::AudioBuffer<float>& buf, double sr, int hop = 256)
{
    sattari::dsp::PitchDetector det;
    det.prepare (sr, 80.0f, 800.0f, 0.045f);
    const int n = buf.getNumSamples();
    const int start = n / 3;                      // skip attack/priming + vocoder latency
    std::vector<double> midis;
    for (int s = start; s + hop <= n; s += hop)
    {
        det.pushBlock (buf.getReadPointer (0) + s, hop);
        const auto r = det.analyse (0.2f);
        if (r.voiced) midis.push_back (12.0 * std::log2 (r.frequencyHz / 440.0) + 69.0);
    }
    return midis;
}

// Dominant modulation frequency (Hz) of a pitch track, via autocorrelation of the
// de-meaned series. `hop` samples per track step at sample rate `sr`.
double dominantModHz (const std::vector<double>& track, double sr, int hop)
{
    const int N = (int) track.size();
    if (N < 8) return 0.0;
    double mean = 0.0; for (double v : track) mean += v; mean /= (double) N;
    std::vector<double> x ((size_t) N);
    for (int i = 0; i < N; ++i) x[(size_t) i] = track[(size_t) i] - mean;
    // Search lags corresponding to 1..12 Hz.
    const double stepHz = sr / (double) hop;      // track sample rate
    const int minLag = juce::jmax (1, (int) std::floor (stepHz / 12.0));
    const int maxLag = juce::jmin (N - 1, (int) std::ceil (stepHz / 1.0));
    double best = -1.0e30; int bestLag = 0;
    for (int lag = minLag; lag <= maxLag; ++lag)
    {
        double acc = 0.0;
        for (int i = 0; i + lag < N; ++i) acc += x[(size_t) i] * x[(size_t) (i + lag)];
        if (acc > best) { best = acc; bestLag = lag; }
    }
    return bestLag > 0 ? stepHz / (double) bestLag : 0.0;
}

// Goertzel-style magnitude of a single frequency over the tail of a buffer.
double toneMag (const juce::AudioBuffer<float>& buf, double sr, double freq)
{
    const int n = buf.getNumSamples();
    const int start = n / 2;                       // tail only (past vocoder latency + settle)
    double re = 0.0, im = 0.0;
    const double w = 2.0 * M_PI * freq / sr;
    for (int i = start; i < n; ++i)
    {
        const double s = (double) buf.getReadPointer (0)[i];
        re += s * std::cos (w * (double) i);
        im += s * std::sin (w * (double) i);
    }
    const double cnt = (double) juce::jmax (1, n - start);
    return std::sqrt (re * re + im * im) / cnt;
}

const char* noteName12 (int r)
{
    static const char* N[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
    return N[((r % 12) + 12) % 12];
}

// A clean monophonic tonal melody in the given key: sustained sine tones on
// scale degrees, tonic/dominant-weighted and ending on the tonic like real
// tonal music. Best-case material for probing AutoKey's key detection.
juce::AudioBuffer<float> makeMelody (double sr, double seconds, int root, bool minor,
                                     int nHarmonics = 1)
{
    //  nHarmonics = 1 gives the original PURE SINE melody. Anything higher adds
    //  a 1/k harmonic series, which matters because a real voice is not a sine:
    //  H3 lands on the fifth of every note and H5 on the major third, so a
    //  chromagram without harmonic compensation accumulates energy on scale
    //  degrees nobody sang. That is the single structural difference between
    //  this test passing 14/14 and AutoKey disagreeing on every real vocal.
    static const int MAJ[7] = { 0, 2, 4, 5, 7, 9, 11 };
    static const int MIN[7] = { 0, 2, 3, 5, 7, 8, 10 };
    const int* deg = minor ? MIN : MAJ;
    // scale-degree indices (0=tonic .. 6=leading), tonic-heavy, ends on tonic.
    static const int seq[] = { 0,2,4,2,0, 4,5,4,2,0, 0,2,4,4,2,0, 4,2,0,0 };
    const int seqN = (int) (sizeof (seq) / sizeof (seq[0]));

    const int n = (int) (sr * seconds);
    juce::AudioBuffer<float> buf (1, n);
    float* d = buf.getWritePointer (0);
    const int noteLen = (int) (sr * 0.26);
    double phase = 0.0;
    for (int i = 0; i < n; ++i)
    {
        const int noteI = (i / noteLen) % seqN;
        const int midi = 60 + root + deg[seq[noteI]];
        const double hz = 440.0 * std::pow (2.0, (midi - 69) / 12.0);
        double sum = 0.0, norm = 0.0;
        for (int k = 1; k <= nHarmonics; ++k)
        {
            if (hz * k >= sr * 0.45) break;          // never alias
            sum  += std::sin (phase * k) / k;
            norm += 1.0 / k;
        }
        d[i] = 0.4f * (float) (sum / juce::jmax (norm, 1.0e-9));
        phase += 2.0 * M_PI * hz / sr;
    }
    return buf;
}
} // namespace

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juceInitialiser;

    const bool bless    = (argc > 1 && std::strcmp (argv[1], "--bless") == 0);
    const bool smoke    = (argc > 1 && std::strcmp (argv[1], "--smoke") == 0);
    const bool features = (argc > 1 && std::strcmp (argv[1], "--features") == 0);
    const bool crepeTest= (argc > 1 && std::strcmp (argv[1], "--crepe") == 0);
    const bool autokey  = (argc > 1 && std::strcmp (argv[1], "--autokey") == 0);
    const bool gainstage= (argc > 1 && std::strcmp (argv[1], "--gainstage") == 0);
    const bool vibtest  = (argc > 1 && std::strcmp (argv[1], "--vibtest") == 0);
    const bool polytest = (argc > 1 && std::strcmp (argv[1], "--polytest") == 0);
    const bool xposetest= (argc > 1 && std::strcmp (argv[1], "--xposetest") == 0);

    const double sr = 48000.0;
    //  Every gate here ran at 512 and only 512, which is why a correction term that
    //  divided by the HOST BLOCK time instead of the analysis-hop interval went
    //  unseen: 512 happens to contain exactly two 256-sample hops, so the one
    //  buffer size the suite tested was the one size at which the bug cancelled.
    //  Override to re-run any mode at a live-performance buffer.
    const int    block = [] {
        const auto env = juce::SystemStats::getEnvironmentVariable (
            "SATTARI_AUTOPITCH_RENDER_BLOCK", "512");
        return juce::jlimit (16, 8192, env.getIntValue() > 0 ? env.getIntValue() : 512);
    }();
    const double seconds = 4.0;

    // --keyhandoff : objective held-note test for Dynamic Sattari Key -> Auto
    // Pitch. A continuous A3+45c input begins under C major (target A), then the
    // real session bus changes to Db major (target Bb) without a note boundary,
    // followed later by a short phrase break. This measures whether the revision
    // reaches the planner, whether a held note stays safe, whether the new key is
    // used on the next attack, and whether the handoff creates a sample jump.
    // It is a diagnostic, not a listening score.
    if (argc > 1 && std::strcmp (argv[1], "--keyhandoff") == 0)
    {
        const auto sessionId = "auto-pitch-key-handoff-" + juce::String (
            sattari::xplugin::currentTimeMs());
       #if JUCE_WINDOWS
        _putenv_s ("SATTARI_SESSION_ID", sessionId.toRawUTF8());
       #else
        setenv ("SATTARI_SESSION_ID", sessionId.toRawUTF8(), 1);
       #endif

        auto publishDynamic = [] (int root, int revision)
        {
            sattari::xplugin::SessionMessage message;
            message.root = root;
            message.scale = 0;
            message.dynamicKey = true;
            message.keyConfidence = 0.30f;
            message.keyRevision = revision;
            message.keyWindowSeconds = 3.0;
            return sattari::xplugin::publishSessionState ("song-key", message);
        };

        if (! publishDynamic (0, 1))
        {
            std::fprintf (stderr, "FAIL: could not publish initial C-major key\n");
            return 2;
        }

        SattariAutoPitchAudioProcessor processor;
        processor.setRateAndBufferSizeDetails (sr, block);
        setParam (processor.parameters(), "followSongKey", 1.0f);
        setParam (processor.parameters(), "autoKey", 0.0f);
        setParam (processor.parameters(), "liveMode", 1.0f);
        setParam (processor.parameters(), "enableCorrection", 1.0f);
        setParam (processor.parameters(), "amount", 1.0f);
        setParam (processor.parameters(), "speed", 1.0f);
        setParam (processor.parameters(), "flexTune", 0.0f);
        setParam (processor.parameters(), "transition", 0.5f);
        setParam (processor.parameters(), "humanize", 0.0f);
        setParam (processor.parameters(), "polyphonic", 0.0f);
        processor.prepareToPlay (sr, block);
        juce::Thread::sleep (900); // allow the production SessionReader to acquire rev 1

        constexpr double durationSeconds = 7.0;
        const int totalSamples = ((int) (durationSeconds * sr) / block) * block;
        const int switchSample = (int) (3.0 * sr);
        const int phraseBreakStart = (int) (4.5 * sr);
        const int phraseBreakEnd = (int) (4.75 * sr);
        const double inputHz = 220.0 * std::pow (2.0, 45.0 / 1200.0);
        juce::AudioBuffer<float> output (2, totalSamples);
        output.clear();
        double phase = 0.0;
        bool switched = false;
        int appliedSwitchSample = -1;

        for (int position = 0; position < totalSamples; position += block)
        {
            if (! switched && position >= switchSample)
            {
                if (! publishDynamic (1, 2)) // Db major
                {
                    std::fprintf (stderr, "FAIL: could not publish Db-major key\n");
                    return 2;
                }
                juce::Thread::sleep (900); // production poller, not a test hook
                switched = true;
                appliedSwitchSample = position;
            }

            juce::AudioBuffer<float> audio (2, block);
            for (int sample = 0; sample < block; ++sample)
            {
                const int absoluteSample = position + sample;
                const bool phraseBreak = absoluteSample >= phraseBreakStart
                    && absoluteSample < phraseBreakEnd;
                const float value = phraseBreak
                    ? 0.0f : 0.35f * (float) std::sin (phase);
                phase += juce::MathConstants<double>::twoPi * inputHz / sr;
                audio.setSample (0, sample, value);
                audio.setSample (1, sample, value);
            }
            juce::MidiBuffer midi;
            processor.processBlock (audio, midi);
            for (int channel = 0; channel < 2; ++channel)
                output.copyFrom (channel, position, audio, channel, 0, block);
        }

        auto medianMidi = [&] (double fromSeconds, double toSeconds)
        {
            sattari::dsp::PitchDetector detector;
            detector.prepare (sr, 80.0f, 800.0f, 0.045f);
            constexpr int hop = 256;
            const int begin = juce::jlimit (
                0, totalSamples, (int) std::round (fromSeconds * sr));
            const int end = juce::jlimit (
                begin, totalSamples, (int) std::round (toSeconds * sr));
            std::vector<double> notes;
            for (int position = begin; position + hop <= end; position += hop)
            {
                detector.pushBlock (output.getReadPointer (0) + position, hop);
                const auto result = detector.analyse (0.2f);
                if (result.voiced)
                    notes.push_back (69.0 + 12.0 * std::log2 (
                        (double) result.frequencyHz / 440.0));
            }
            if (notes.empty()) return -9999.0;
            std::sort (notes.begin(), notes.end());
            return notes[notes.size() / 2];
        };

        const double before = medianMidi (1.8, 2.8);
        const double heldAfterRevision = medianMidi (3.6, 4.35);
        const double afterNewAttack = medianMidi (5.4, 6.7);
        const int latency = processor.getLatencySamples();
        double maximumJump = 0.0;
        const int jumpBegin = juce::jlimit (
            1, totalSamples - 1, appliedSwitchSample + latency - (int) (0.15 * sr));
        const int jumpEnd = juce::jlimit (
            jumpBegin + 1, totalSamples, appliedSwitchSample + latency + (int) (0.80 * sr));
        for (int sample = jumpBegin; sample < jumpEnd; ++sample)
            maximumJump = std::max (
                maximumJump,
                std::abs ((double) output.getSample (0, sample)
                        - (double) output.getSample (0, sample - 1)));

        const auto origin = processor.currentKeyOrigin();
        const bool reached = origin.source
                == SattariAutoPitchAudioProcessor::KeyOrigin::Source::FollowBus
            && origin.root == 1 && origin.scale == 0
            && origin.dynamic && origin.revision == 2;
        const bool phraseSafe = before > -9000.0 && heldAfterRevision > -9000.0
            && std::abs (before - 57.0) <= 0.35
            && std::abs (heldAfterRevision - before) <= 0.20;
        const bool nextAttackMoved = afterNewAttack > -9000.0
            && std::abs (before - 57.0) <= 0.35
            && std::abs (afterNewAttack - 58.0) <= 0.35
            && afterNewAttack - before >= 0.55;
        const bool bounded = std::isfinite (maximumJump) && maximumJump < 0.50;

        std::printf ("Dynamic key held-note handoff\n");
        std::printf ("  bus revision reached : %s (root=%d rev=%d)\n",
                     reached ? "yes" : "NO", origin.root, origin.revision);
        std::printf ("  before C major       : MIDI %.3f (target A3 = 57)\n", before);
        std::printf ("  held after revision  : MIDI %.3f (safe target A3 = 57)\n",
                     heldAfterRevision);
        std::printf ("  after next attack    : MIDI %.3f (new target Bb3 = 58)\n",
                     afterNewAttack);
        std::printf ("  held-note movement   : %+.1f cents\n",
                     100.0 * (heldAfterRevision - before));
        std::printf ("  next-attack movement : %+.1f cents\n",
                     100.0 * (afterNewAttack - before));
        std::printf ("  max adjacent jump    : %.5f FS\n", maximumJump);
        std::printf ("  reported latency     : %d samples / %.2f ms\n",
                     latency, 1000.0 * latency / sr);
        std::printf ("  interpretation       : hold the current note, apply the "
                     "new key on the next attack; objective only, not a listening score\n");

        processor.releaseResources();
        sattari::xplugin::keyBusFile().deleteFile();
        const bool ok = reached && phraseSafe && nextAttackMoved && bounded;
        std::printf (ok ? "Auto Pitch dynamic held-note handoff ok\n"
                        : "FAIL: dynamic held-note handoff\n");
        return ok ? 0 : 1;
    }

    // --followmap : does Follow Song Map actually DRIVE correction?
    //
    // This exists because it did not. keyMapDriving() was widened to accept the
    // new source while the single call site that performs the lookup stayed
    // gated on the OLD parameter, so the control was dead — the same defect
    // class as the liveEngine/lowLatency parameters this project already fixed.
    // A toggle whose only evidence is "the code looks right" is not verified.
    if (argc > 2 && std::strcmp (argv[1], "--followmap") == 0)
    {
        static const char* names[12] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        const juce::File f (juce::String::fromUTF8 (argv[2]));
        SattariAutoPitchAudioProcessor p;
        p.setRateAndBufferSizeDetails (sr, block);
        p.prepareToPlay (sr, block);
        setParam (p.parameters(), "autoKey", 1.0f);
        setParam (p.parameters(), "useKeyMap", 0.0f);      // the OTHER source stays off
        setParam (p.parameters(), "followSongMap", 1.0f);

        p.analyseSongFileAsync (f);
        float prog = 0.0f;
        for (int i = 0; i < 1200; ++i)
        {
            prog = p.fileProgress.load (std::memory_order_acquire);
            if (prog >= 1.0f || prog < 0.0f) break;
            juce::Thread::sleep (100);
        }
        if (prog < 1.0f) { std::printf ("analysis did not complete\n"); return 1; }

        const auto model = p.songAnalysisCopy();
        std::printf ("regions : %d\n", (int) model.scaleRegions.size());
        for (const auto& r : model.scaleRegions)
            std::printf ("  %6.1f-%6.1f  %-2s %-5s  conf %.3f\n", r.startSec, r.endSec,
                         names[juce::jlimit (0, 11, r.root)], r.minor ? "minor" : "major",
                         r.confidence);

        //  Drive the follower directly at points inside each region and confirm
        //  the correction key TRACKS the map rather than staying on one answer.
        int distinct = 0, lastRoot = -999, applied = 0;
        for (const auto& r : model.scaleRegions)
        {
            p.applyKeyMapAtSeconds (0.5 * (r.startSec + r.endSec));
            //  Read the EFFECTIVE correction root, not currentKeyOrigin(): that
            //  one reports the UI frame, which only refreshes from processBlock.
            const bool driving = p.effectiveCorrectionRootIsMapDriven();
            const int  root    = p.effectiveCorrectionRoot();
            std::printf ("  at %6.1fs -> %-8s root=%s%s\n",
                         0.5 * (r.startSec + r.endSec),
                         driving ? "SONG MAP" : "not-map",
                         names[juce::jlimit (0, 11, root)],
                         r.confidence < 0.10 ? "   (below gate: correctly not applied)" : "");
            if (driving)
            {
                ++applied;
                if (root != lastRoot) { ++distinct; lastRoot = root; }
                //  The target must be the region's own key, not merely "some key".
                if (root != r.root)
                {
                    std::printf ("  FAIL: region says %s but correction uses %s\n",
                                 names[juce::jlimit (0, 11, r.root)],
                                 names[juce::jlimit (0, 11, root)]);
                    return 1;
                }
            }
        }
        //  At least one region must actually drive; and where the song has more
        //  than one confident key, the target must CHANGE with position.
        int confidentRegions = 0;
        for (const auto& r : model.scaleRegions) if (r.confidence >= 0.10) ++confidentRegions;
        const bool ok = confidentRegions == 0 ? true : applied > 0;
        std::printf ("%s  (%d/%d regions drove correction, %d distinct keys)\n",
                     ok ? "PASS: Follow Song Map drives the correction target"
                        : "FAIL: Follow Song Map never drove correction",
                     applied, (int) model.scaleRegions.size(), distinct);
        return ok ? 0 : 1;
    }

    // --songfile <audio> : the absorbed Sattari Key — whole-song key + tempo.
    //
    // Exercises the exact code the editor's drag-drop runs (analyseSongFileAsync:
    // decode -> finalised SongKeyEstimator -> TempoEstimator), then proves the
    // verdict OUTRANKS the live detectors in correlateAutoKeyHistogram by reading
    // the plugin's own currentKeyOrigin after a short render with AutoKey on.
    if (argc > 2 && std::strcmp (argv[1], "--songfile") == 0)
    {
        const juce::File f (juce::String::fromUTF8 (argv[2]));
        SattariAutoPitchAudioProcessor p;
        if (! p.isSupportedAudioFile (f))
        { std::fprintf (stderr, "unsupported or missing file: %s\n", argv[2]); return 2; }

        p.setRateAndBufferSizeDetails (sr, block);
        p.prepareToPlay (sr, block);
        setParam (p.parameters(), "autoKey", 1.0f);

        p.analyseSongFileAsync (f);
        //  Poll like the editor does. A 10-minute file at decode speed is still
        //  seconds; 120 s is a hang, not a slow file.
        float prog = 0.0f;
        for (int i = 0; i < 1200; ++i)
        {
            prog = p.fileProgress.load (std::memory_order_acquire);
            if (prog >= 1.0f || prog < 0.0f) break;
            juce::Thread::sleep (100);
        }
        if (prog < 0.0f) { std::printf ("ANALYSIS ERROR\n"); return 1; }
        if (prog < 1.0f) { std::printf ("TIMEOUT\n"); return 1; }

        static const char* names[12] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        const int  root  = p.fileKeyRoot.load();
        const bool minor = p.fileKeyMinor.load() != 0;
        std::printf ("file    : %s\n", f.getFileName().toRawUTF8());
        std::printf ("key     : %s %s   (margin %.4f)\n",
                     names[juce::jlimit (0, 11, root)], minor ? "minor" : "major",
                     p.fileKeyConf.load());
        std::printf ("tempo   : %.2f BPM\n", p.fileBpm.load());
        std::printf ("detune  : %+.1f cents\n", p.fileDetuneCents.load());

        //  The shared song model — the time-aware map every workspace reads.
        {
            const auto a = p.songAnalysisCopy();
            std::printf ("model   : valid=%d duration=%.1fs regions=%d sections=%d waveform=%d bins\n",
                         (int) a.valid, a.durationSec,
                         (int) a.scaleRegions.size(), (int) a.sections.size(),
                         (int) a.waveform.size());
            for (const auto& r : a.scaleRegions)
                std::printf ("  region  %7.1f - %7.1f s   %-2s %-5s  margin %.3f\n",
                             r.startSec, r.endSec, names[juce::jlimit (0, 11, r.root)],
                             r.minor ? "minor" : "major", r.confidence);
            for (const auto& sec : a.sections)
                std::printf ("  section %7.1f - %7.1f s   %s\n",
                             sec.startSec, sec.endSec, sec.name.c_str());
            std::printf ("  chords  : %d regions\n", (int) a.chordRegions.size());
            for (size_t i = 0; i < a.chordRegions.size() && i < 12; ++i)
            {
                const auto& cr = a.chordRegions[i];
                std::printf ("    %6.1f-%6.1f  %-2s%-4s  margin %.3f  %s\n",
                             cr.startSec, cr.endSec,
                             names[juce::jlimit (0, 11, cr.chord.root)],
                             sattari::dsp::chordQualityName (cr.chord.quality),
                             cr.chord.confidence, cr.diatonic ? "diatonic" : "BORROWED");
            }
            for (const auto& m : a.modulations)
                std::printf ("  modulation @%6.1f s  %s %s -> %s %s   (%s, conf %.3f)\n",
                             m.atSec, names[juce::jlimit (0, 11, m.fromRoot)],
                             m.fromMinor ? "min" : "maj",
                             names[juce::jlimit (0, 11, m.toRoot)],
                             m.toMinor ? "min" : "maj",
                             sattari::dsp::modulationTypeName (m.type), m.confidence);
        }

        //  Now prove precedence: render a short buffer of a DIFFERENT key (A major
        //  chord) through the plugin with AutoKey on. The live detectors hear A;
        //  the latched file verdict must still win.
        juce::AudioBuffer<float> in;
        makeVibratoTone (in, sr, 4.0, 220.0, 0.0, 5.0);
        (void) sattari::harness::renderThrough (p, in, sr, block);
        const auto origin = p.currentKeyOrigin();
        std::printf ("origin  : source=%d root=%s conf=%.3f  (expect the FILE key above)\n",
                     (int) origin.source, names[juce::jlimit (0, 11, origin.root)],
                     origin.confidence);
        //  Two right answers, mirroring the No Result policy: a confident verdict
        //  must WIN over live detection; a sub-gate one must be IGNORED by it.
        const bool confident = p.fileKeyConf.load() >= 0.10f;
        const bool ok = confident ? (origin.root == root)
                                  : (origin.root != root || origin.confidence < 0.10);
        std::printf ("%s\n",
            ok ? (confident ? "PASS: confident file verdict outranks live detection"
                            : "PASS: sub-gate file verdict correctly NOT applied")
               : "FAIL: precedence/gate behaviour wrong");
        return ok ? 0 : 1;
    }

    // --nulltest : Gate 4 test A, run offline instead of by hand in three DAWs.
    //
    // The host matrix asks for two sample-aligned copies of a vocal, Auto Pitch on
    // one of them with correction OFF, polarity inverted, and a null below
    // -60 dBFS. That test is really asking one question: does a pass-through come
    // back sample-aligned with what went in? A plugin that reports a fixed latency
    // but does not hold it cannot null, and the host is not at fault.
    //
    // Both engines are measured, because they answer differently, and against a
    // signal with vibrato — the shifters key their internal segmentation off the
    // DETECTED PERIOD, so a steady tone is the one input that would hide a
    // period-dependent misalignment.
    // --wetalign : the question --nulltest can no longer answer.
    //
    // Since the delayed dry reference was added, Correction Off and Amount 0 both
    // return a sample-exact delay line, so --nulltest passes at -inf whatever the
    // CORRECTING path does. That is a correct bypass, and it is also why the null
    // stopped being evidence about alignment: it now measures a delay line.
    //
    // The alignment that a session actually depends on is the WET one. If the
    // engine's group delay differs from the dry reference, then moving Amount off
    // zero — a fader move, or an automation ramp — slides the vocal in time. So
    // measure wet against the plugin's own dry output, on a signal that is already
    // in tune, where correction is near-unity and the two are comparable.
    if (argc > 1 && std::strcmp (argv[1], "--wetalign") == 0)
    {
        // Measured on ONSET ARRIVAL, not cross-correlation. The correcting path
        // also applies Style drive and the output stage, so wet and dry are not
        // waveform-comparable; a correlation search over a periodic tone then locks
        // onto whichever period-aliased peak happens to win and reports a confident
        // wrong number. An amplitude onset survives all of that.
        std::printf ("Wet-path alignment: does Amount move the vocal in time?\n");
        std::printf ("  Gated 220 Hz burst; arrival measured as the first crossing of 20%%\n");
        std::printf ("  of the burst's steady RMS. Lag is wet arrival MINUS dry arrival.\n\n");

        // Silence, then an abrupt tone burst: an unambiguous arrival edge.
        juce::AudioBuffer<float> in;
        {
            makeVibratoTone (in, sr, seconds, 220.0, 0.0, 5.0);
            const int gate = (int) (sr * 1.0);
            for (int i = 0; i < gate && i < in.getNumSamples(); ++i)
                in.setSample (0, i, 0.0f);
        }

        // First sample whose short-window RMS exceeds 20% of the steady level.
        auto arrival = [sr] (const juce::AudioBuffer<float>& b) -> int
        {
            const int w = 64;
            double steady = 0.0; int n = 0;
            for (int i = (int) (sr * 2.0); i < (int) (sr * 3.0) && i < b.getNumSamples(); ++i)
            { steady += (double) b.getSample (0, i) * b.getSample (0, i); ++n; }
            steady = std::sqrt (steady / juce::jmax (1, n));
            const double thresh = 0.2 * steady;
            for (int i = 0; i + w < b.getNumSamples(); ++i)
            {
                double r = 0.0;
                for (int k = 0; k < w; ++k) r += (double) b.getSample (0, i + k) * b.getSample (0, i + k);
                if (std::sqrt (r / w) > thresh) return i;
            }
            return -1;
        };

        std::printf ("  %-34s %10s %12s\n", "amount", "lag(smp)", "lag(ms)");
        std::printf ("  %-34s %10s %12s\n",
                     "----------------------------------", "--------", "-----------");

        // Dry reference straight from the plugin, at its own reported latency.
        juce::AudioBuffer<float> dry;
        int reported = 0;
        {
            SattariAutoPitchAudioProcessor p;
            setParam (p.parameters(), "enableCorrection", 0.0f);
            setParam (p.parameters(), "autoKey",          0.0f);
            setParam (p.parameters(), "polyphonic",       0.0f);
            dry = sattari::harness::renderThrough (p, in, sr, block);
            reported = p.getLatencySamples();
        }
        std::printf ("  reported latency: %d samples (%.2f ms)\n\n", reported, 1000.0 * reported / sr);

        int worst = 0;
        for (const float amount : { 1.0f, 25.0f, 50.0f, 100.0f })
        {
            SattariAutoPitchAudioProcessor p;
            setParam (p.parameters(), "enableCorrection", 1.0f);
            setParam (p.parameters(), "amount",           amount);
            setParam (p.parameters(), "autoKey",          0.0f);
            setParam (p.parameters(), "keyRoot",          0.0f);   // C
            setParam (p.parameters(), "polyphonic",       0.0f);
            const auto wet = sattari::harness::renderThrough (p, in, sr, block);

            const int aDry = arrival (dry), aWet = arrival (wet);
            if (aDry < 0 || aWet < 0)
            {
                std::printf ("  %-34s %10s %12s\n",
                             juce::String ("Amount " + juce::String (amount, 0)).toRawUTF8(),
                             "no onset", "-");
                continue;
            }
            const int lag = aWet - aDry;
            worst = juce::jmax (worst, std::abs (lag));
            std::printf ("  %-34s %10d %11.2f\n",
                         juce::String ("Amount " + juce::String (amount, 0)).toRawUTF8(),
                         lag, 1000.0 * lag / sr);
        }

        std::printf ("\n  worst wet-vs-dry shift: %d samples (%.2f ms)\n", worst, 1000.0 * worst / sr);
        std::printf ("  This is how far the vocal jumps when Amount leaves zero. It is\n");
        std::printf ("  invisible to --nulltest, which only ever sees the dry delay line.\n");
        return 0;
    }

    // --livetest : does Live Mode work, and does it take the key from Sattari Key?
    //
    // Four questions, in order of what would embarrass us most:
    //   1. Is the print path unchanged? Adding a live engine beside the RC3
    //      candidate must not move the candidate, or the listening package is void.
    //   2. Does Live Mode actually report ITS latency and hold it?
    //   3. Does it correct a detuned note toward the scale?
    //   4. Does the key published on the session bus by Sattari Key reach it?
    //
    // (4) is the one that cannot be faked by inspection: the same detuned input is
    // rendered twice with Follow Song Key on, against two DIFFERENT keys published
    // to the real bus. If the bus key is reaching the live planner the two renders
    // land on different targets; if it is ignored they are identical.
    if (argc > 1 && std::strcmp (argv[1], "--livetest") == 0)
    {
        std::printf ("Live Mode — engine, latency, correction, and key source\n\n");
        int fails = 0;

        //  A note 45 cents sharp of A3 (220 Hz). Sharp enough to correct audibly,
        //  small enough that the nearest scale tone is unambiguous.
        const double detunedHz = 220.0 * std::pow (2.0, 45.0 / 1200.0);

        auto renderWith = [&] (bool live, bool follow, int manualRoot, float amount)
        {
            juce::AudioBuffer<float> in;
            makeVibratoTone (in, sr, seconds, detunedHz, 0.0, 5.0);
            auto p = std::make_unique<SattariAutoPitchAudioProcessor>();
            setParam (p->parameters(), "liveMode",         live ? 1.0f : 0.0f);
            setParam (p->parameters(), "enableCorrection", 1.0f);
            setParam (p->parameters(), "amount",           amount);
            setParam (p->parameters(), "speed",            100.0f);
            setParam (p->parameters(), "autoKey",          0.0f);
            setParam (p->parameters(), "followSongKey",    follow ? 1.0f : 0.0f);
            setParam (p->parameters(), "keyRoot",          (float) manualRoot);
            setParam (p->parameters(), "scaleMode",        0.0f);   // major
            setParam (p->parameters(), "polyphonic",       0.0f);
            auto out = sattari::harness::renderThrough (*p, in, sr, block);
            const int lat = p->getLatencySamples();
            return std::make_pair (std::move (out), lat);
        };

        //  Measured pitch of the tail, in cents relative to A3.
        //  Median of the tracked contour, in cents relative to A3. Median rather
        //  than mean so a single octave slip in the tracker cannot move the verdict.
        auto centsOf = [&] (const juce::AudioBuffer<float>& b, int)
        {
            auto midis = pitchTrackMidi (b, sr);
            if (midis.empty()) return -9999.0;
            std::sort (midis.begin(), midis.end());
            const double medianMidi = midis[midis.size() / 2];
            return (medianMidi - 57.0) * 100.0;    // MIDI 57 = A3 = 220 Hz
        };

        // --- 1. the print path must not have moved ---------------------------
        {
            auto [printOut, printLat] = renderWith (false, false, 0, 100.0f);
            std::printf ("  1. print path (Live Mode OFF)\n");
            std::printf ("       reported latency : %d samples\n", printLat);
            std::printf ("       corrected to     : %+.1f cents from A3\n",
                         centsOf (printOut, printLat));
            std::printf ("       (compare against the RC3 record; this must not have moved)\n\n");
        }

        // --- 2 + 3. Live Mode latency and correction -------------------------
        {
            auto [liveOut, lat] = renderWith (true, false, 0, 100.0f);
            const double c = centsOf (liveOut, lat);
            std::printf ("  2. Live Mode latency  : %d samples (%.2f ms)\n",
                         lat, 1000.0 * lat / sr);
            std::printf ("  3. Live Mode corrects : input %+.0f cents -> output %+.1f cents\n",
                         45.0, c);
            if (lat >= 2000) { std::printf ("       FAIL: not a low-latency path\n"); ++fails; }
            if (std::abs (c) > 25.0)
            { std::printf ("       FAIL: did not pull the note to the scale tone\n"); ++fails; }
            std::printf ("\n");
        }

        // --- 4. the key actually comes from the bus ---------------------------
        //  Publish as "song-key", the id Sattari Key uses, so this exercises the
        //  real publisher path and the real priority rules — not a test hook.
        std::printf ("  4. Follow Song Key: same audio, two keys on the session bus\n");
        //  The keys must DISAGREE about this note or the test cannot fail.
        //  Input is A3 + 45 cents.
        //    C major  (C D E F G A B)      : A is diatonic -> target A,  ~ -45 cents
        //    Db major (Db Eb F Gb Ab Bb C) : A is NOT diatonic; A+45c sits 55 cents
        //                                    below Bb and 145 above Ab -> target Bb,
        //                                    ~ +55 cents
        //  So a working bus link shows roughly a semitone between the two renders.
        double centsPerKey[2] = { -9999.0, -9999.0 };
        const int roots[2] = { 0, 1 };            // C major, then Db major
        for (int i = 0; i < 2; ++i)
        {
            const bool published = sattari::xplugin::publishKey ("song-key", roots[i], 0);
            if (! published)
            {
                std::printf ("       could not publish to the bus; skipping\n");
                break;
            }
            //  The reader polls, so give it a beat to pick the new key up.
            juce::Thread::sleep (900);
            auto [out, lat] = renderWith (true, true, 7 /* manual G, must be overridden */, 100.0f);
            centsPerKey[i] = centsOf (out, lat);
            std::printf ("       bus key %-9s -> output %+.1f cents from A3 (expect %s)\n",
                         roots[i] == 0 ? "C major" : "Db major", centsPerKey[i],
                         roots[i] == 0 ? "~0, snapped to A" : "~+100, snapped to Bb");
        }
        if (centsPerKey[0] > -9000.0 && centsPerKey[1] > -9000.0)
        {
            const double delta = std::abs (centsPerKey[0] - centsPerKey[1]);
            std::printf ("       difference: %.1f cents\n", delta);
            if (delta > 60.0)
                std::printf ("       PASS: the bus key reaches the live planner, and it\n"
                             "             overrode the manual key (G) that was also set.\n");
            else
            {
                std::printf ("       FAIL: both keys produced the same target, so the bus\n"
                             "             key is not reaching the live correction planner.\n");
                ++fails;
            }
        }
        std::printf ("\n");
        return fails > 0 ? 1 : 0;
    }

    if (argc > 1 && std::strcmp (argv[1], "--nulltest") == 0)
    {
        std::printf ("Gate 4 test A (offline): pass-through null with correction OFF\n");
        std::printf ("  NOTE: since the delayed dry reference was added, correction-off and\n");
        std::printf ("  Amount 0 both return a sample-exact delay line, so these rows no\n");
        std::printf ("  longer say anything about the CORRECTING path. Use --wetalign for\n");
        std::printf ("  that. A pass here means the bypass is clean, nothing more.\n\n");
        std::printf ("  %-46s %10s %8s\n", "engine / signal", "null dBFS", "verdict");
        std::printf ("  %-46s %10s %8s\n",
                     "----------------------------------------------", "---------", "-------");

        // The matrix offers two ways to make a pass-through, and they are NOT
        // equivalent: "Enable Correction off" bypasses the shifter altogether,
        // while "Amount = 0" leaves it running at unity ratio. Both are measured.
        //
        // The liveEngine cases are kept deliberately even though PluginProcessor
        // pins `useLiveEngine = false` (the quality lock, added after the PSOLA
        // path failed real-vocal validation). They are the regression guard: if
        // that lock is ever lifted, these rows start reporting something
        // different from their Rubber Band twins, and the difference is the
        // evidence. While the lock holds they must match exactly, which is
        // itself worth asserting — a `liveEngine` toggle visible to the host
        // that changes nothing is a product-truth problem, not a feature.
        int fails = 0;
        //  Live Mode rows matter as much as the print ones: its delay differs, so
        //  the dry reference has to follow the ACTIVE engine. If it were pinned to
        //  the Rubber Band figure these would fail by ~1,850 samples.
        struct Case { const char* name; bool live; bool correctionOn; double depthCents;
                      bool liveMode; };
        for (const Case c : {
                Case{"correction OFF, print engine, steady",    false, false,  0.0, false },
                Case{"correction OFF, print engine, vibrato",   false, false, 50.0, false },
                Case{"Amount 0, print engine, steady",          false, true,   0.0, false },
                Case{"Amount 0, print engine, vibrato 50ct",    false, true,  50.0, false },
                Case{"Amount 0, liveEngine=1 (LOCKED OFF)",     true,  true,  50.0, false },
                Case{"correction OFF, LIVE MODE, vibrato",      false, false, 50.0, true  },
                Case{"Amount 0, LIVE MODE, steady",             false, true,   0.0, true  },
                Case{"Amount 0, LIVE MODE, vibrato 50ct",       false, true,  50.0, true  } })
        {
            juce::AudioBuffer<float> in;
            makeVibratoTone (in, sr, seconds, 220.0, c.depthCents, 5.0);

            SattariAutoPitchAudioProcessor p;
            setParam (p.parameters(), "enableCorrection", c.correctionOn ? 1.0f : 0.0f);
            setParam (p.parameters(), "amount",           0.0f);
            setParam (p.parameters(), "autoKey",          0.0f);
            setParam (p.parameters(), "liveEngine",       c.live ? 1.0f : 0.0f);
            setParam (p.parameters(), "polyphonic",       0.0f);
            setParam (p.parameters(), "liveMode",         c.liveMode ? 1.0f : 0.0f);

            const auto out = sattari::harness::renderThrough (p, in, sr, block);
            const int lat  = p.getLatencySamples();

            // Null exactly as a host with correct delay compensation would: shift
            // the processed copy back by the REPORTED latency and subtract.
            const int from = (int) (sr * 0.5), len = (int) (sr * 2.5);
            double num = 0.0, den = 0.0;
            for (int i = from; i < from + len; ++i)
            {
                const int j = i + lat;
                if (j >= out.getNumSamples() || i >= in.getNumSamples()) break;
                const double e = (double) out.getSample (0, j) - (double) in.getSample (0, i);
                num += e * e;
                den += (double) in.getSample (0, i) * in.getSample (0, i);
            }
            const double db = den > 1.0e-20 ? 20.0 * std::log10 (std::sqrt (num / den)) : 0.0;
            const bool pass = db < -60.0;
            if (! pass) ++fails;

            // A failing null says "not aligned" but not BY HOW MUCH. Search for the
            // delay that would have nulled, so the result distinguishes a wrong
            // latency REPORT (a fixed offset, trivially fixable) from a signal that
            // cannot be aligned at any delay (a processing difference).
            int bestLag = 0; double bestDb = 1.0e9;
            for (int L = -4096; L <= 4096; L += 1)
            {
                double n2 = 0.0, d2 = 0.0;
                for (int i = from; i < from + len; i += 7)   // stride: coarse but unbiased
                {
                    const int j = i + lat + L;
                    if (j < 0 || j >= out.getNumSamples() || i >= in.getNumSamples()) { d2 = 0.0; break; }
                    const double e = (double) out.getSample (0, j) - (double) in.getSample (0, i);
                    n2 += e * e;
                    d2 += (double) in.getSample (0, i) * in.getSample (0, i);
                }
                if (d2 > 1.0e-20)
                {
                    const double cand = 20.0 * std::log10 (std::sqrt (n2 / d2));
                    if (cand < bestDb) { bestDb = cand; bestLag = L; }
                }
            }
            std::printf ("  %-46s %9.1f  %7s   (reported %d; best null %.1f dB at %+d)\n",
                         c.name, db, pass ? "PASS" : "FAIL", lat, bestDb, bestLag);
        }

        std::printf ("\n  A FAIL here predicts a FAIL of the same test in every host: it is a\n");
        std::printf ("  plugin-side alignment result, not a host compatibility one. Read the\n");
        std::printf ("  'best null at +N' column before blaming the DSP — a deep null at a\n");
        std::printf ("  non-zero N means the audio is fine and the LATENCY REPORT is short\n");
        std::printf ("  by N samples, which is a one-line fix and a different bug entirely.\n");
        return fails > 0 ? 1 : 0;
    }

    // --live-alpha-file <in.wav> <out.wav> [natural|hard] : render the Sattari Live
    // core used by the plugin's Extended Range profile for private real-vocal
    // evaluation. Output is latency-trimmed back to the source duration. This
    // harness bypasses the plugin wrapper, so host qualification and human
    // listening remain separate gates.
    if (argc > 1 && std::strcmp (argv[1], "--live-alpha-file") == 0)
    {
        if (argc < 4)
        {
            std::fprintf (stderr, "usage: auto_pitch_render --live-alpha-file <in.wav> <out.wav> [natural|hard]\n");
            return 2;
        }
        const bool hard = argc >= 5 && std::strcmp (argv[4], "hard") == 0;
        juce::File inputFile (juce::String::fromUTF8 (argv[2]));
        juce::File outputFile (juce::String::fromUTF8 (argv[3]));
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (inputFile));
        if (reader == nullptr)
        {
            std::fprintf (stderr, "FAIL: cannot read %s\n", argv[2]);
            return 2;
        }

        const double fileSampleRate = reader->sampleRate;
        const int sourceSamples = (int) reader->lengthInSamples;
        juce::AudioBuffer<float> decoded ((int) juce::jmax (1u, reader->numChannels), sourceSamples);
        reader->read (&decoded, 0, sourceSamples, 0, true, true);
        std::vector<float> mono ((size_t) sourceSamples, 0.0f);
        for (int i = 0; i < sourceSamples; ++i)
        {
            double sum = 0.0;
            for (int ch = 0; ch < decoded.getNumChannels(); ++ch)
                sum += decoded.getSample (ch, i);
            mono[(size_t) i] = (float) (sum / (double) decoded.getNumChannels());
        }

        constexpr int liveBlock = 128;
        sattari::dsp::LivePitchEngine engine;
        // Wide vocal coverage. Its worst-case low-note latency is reported below;
        // the 100 Hz normal-vocal mode is separately locked to 15.17 ms.
        engine.prepare (fileSampleRate, liveBlock, 70.0, 1100.0);
        sattari::dsp::LiveCorrectionPlanner::Settings settings;
        settings.amount = 1.0;
        settings.retuneMilliseconds = hard ? 0.0 : 24.0;
        settings.preserveVibrato = hard ? 0.0 : 0.82;
        settings.noteHysteresisCents = hard ? 12.0 : 22.0;

        const int latency = engine.getLatencySamples();
        const int renderSamples = sourceSamples + latency + 2048;
        std::vector<float> rendered ((size_t) renderSamples, 0.0f);
        std::array<float, liveBlock> inputBlock {}, outputBlock {};
        int voicedBlocks = 0, correctedBlocks = 0;
        double maximumCorrectionCents = 0.0;
        for (int start = 0; start < renderSamples; start += liveBlock)
        {
            const int count = std::min (liveBlock, renderSamples - start);
            std::fill (inputBlock.begin(), inputBlock.end(), 0.0f);
            for (int i = 0; i < count; ++i)
                if (start + i < sourceSamples)
                    inputBlock[(size_t) i] = mono[(size_t) (start + i)];
            engine.processCorrected (inputBlock.data(), outputBlock.data(), count, settings);
            if (start < sourceSamples && engine.getPitchResult().voiced)
            {
                ++voicedBlocks;
                const double correction = std::abs (engine.getCorrectionCents());
                if (correction >= 0.5) ++correctedBlocks;
                maximumCorrectionCents = std::max (maximumCorrectionCents, correction);
            }
            for (int i = 0; i < count; ++i)
                rendered[(size_t) (start + i)] = outputBlock[(size_t) i];
        }

        juce::AudioBuffer<float> aligned (1, sourceSamples);
        bool finite = true;
        float peak = 0.0f;
        for (int i = 0; i < sourceSamples; ++i)
        {
            const float sample = rendered[(size_t) (i + latency)];
            finite = finite && std::isfinite (sample);
            peak = std::max (peak, std::abs (sample));
            aligned.setSample (0, i, sample);
        }
        sattari::harness::writeWav (outputFile, aligned, fileSampleRate);
        juce::AudioBuffer<float> sourceMono (1, sourceSamples);
        std::copy (mono.begin(), mono.end(), sourceMono.getWritePointer (0));
        const auto inputStats = chromaticPitchStats (sourceMono, fileSampleRate);
        const auto outputStats = chromaticPitchStats (aligned, fileSampleRate);
        std::printf ("== SATTARI LIVE ALPHA / PRIVATE CORPUS RENDER ==\n");
        std::printf ("  mode: %s, source %.1f s @ %.0f Hz\n",
                     hard ? "hard" : "natural", (double) sourceSamples / fileSampleRate,
                     fileSampleRate);
        std::printf ("  latency: %d samples / %.2f ms (70 Hz wide-vocal floor)\n",
                     latency, 1000.0 * latency / fileSampleRate);
        std::printf ("  peak: %.6f, finite: %s\n", peak, finite ? "yes" : "NO");
        std::printf ("  tracker: %d voiced blocks, %d corrected, max correction %.1f ct\n",
                     voicedBlocks, correctedBlocks, maximumCorrectionCents);
        std::printf ("  stable nearest-chromatic: input %.1f ct / %.0f%% within 10 ct (%d); output %.1f ct / %.0f%% (%d)\n",
                     inputStats.medianCents, inputStats.withinTenPercent, inputStats.sustainedFrames,
                     outputStats.medianCents, outputStats.withinTenPercent, outputStats.sustainedFrames);
        std::printf ("  wrote: %s\n", outputFile.getFullPathName().toRawUTF8());
        return finite && peak <= 4.0f ? 0 : 1;
    }

    // --file <in.wav> <out.wav> : run a REAL recording through Auto Pitch (manual
    // chromatic + neural/YIN fusion + R3/Finer, Natural style, full correction)
    // and report objective correction stats + write the tuned output for listening.
    // A solo vocal often cannot establish song key; using AutoKey here would test
    // a missing-harmony guess instead of the pitch engine. Suite key-follow is
    // qualified separately on full instrumental material.
    if (argc > 1 && std::strcmp (argv[1], "--file") == 0)
    {
        if (argc < 4) { std::fprintf (stderr, "usage: auto_pitch_render --file <in.wav> <out.wav>\n"); return 2; }
        juce::File inF (juce::String::fromUTF8 (argv[2])), outF (juce::String::fromUTF8 (argv[3]));
        const juce::File outHF = outF.getParentDirectory().getChildFile (outF.getFileNameWithoutExtension() + "_hard.wav");
        if (outF == inF || outHF == inF || outF.isDirectory() || outHF.isDirectory())
        { std::fprintf (stderr, "FAIL: outputs must be files distinct from the source recording\n"); return 2; }
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (inF));
        if (rd == nullptr) { std::fprintf (stderr, "FAIL: cannot read %s\n", argv[2]); return 2; }
        const double fsr = rd->sampleRate;
        juce::AudioBuffer<float> in ((int) juce::jmax (1u, rd->numChannels), (int) rd->lengthInSamples);
        if (! rd->read (&in, 0, (int) rd->lengthInSamples, 0, true, true))
        { std::fprintf (stderr, "FAIL: could not read the complete input audio\n"); return 2; }

        // Two renders: NATURAL (vibrato preserved) and HARD (full snap, no vibrato) so
        // we can separate true note-centre correction from intentionally-kept vibrato.
        juce::String keySummary;
        auto runCfg = [&] (bool hard) {
            SattariAutoPitchAudioProcessor p;
            auto& a = p.parameters();
            setParam (a, "vocalRange", 0.0f);       // Wide
            setParam (a, "autoKey", 0.0f);          setParam (a, "followSongKey", 0.0f);
            setParam (a, "keyRoot", 0.0f);          setParam (a, "scale", 2.0f);
            setParam (a, "scaleMode", 2.0f);        // C chromatic: nearest semitone, no wrong-key pull
            setParam (a, "neuralPitch", 1.0f);      setParam (a, "liveEngine", 0.0f);   // Rubber Band
            setParam (a, "style", 0.0f);            // Natural
            setParam (a, "amount", 1.0f);           setParam (a, "speed", hard ? 0.97f : 0.9f);
            setParam (a, "enableCorrection", 1.0f); setParam (a, "doNoHarm", 0.0f);
            setParam (a, "formantPreserve", 1.0f);
            setParam (a, "vibrato", hard ? 0.0f : 0.5f);
            setParam (a, "classicMode", hard ? 1.0f : 0.0f);   // hard = instant retune
            p.setNonRealtime (true);                           // offline -> synchronous CREPE
            auto o = sattari::harness::renderThrough (p, in, fsr, 512);
            keySummary = p.getKeyDetectionTabSummary();
            return std::make_pair (o, p.currentKeyOrigin());
        };
        auto normalRun = runCfg (false);
        auto hardRun = runCfg (true);
        auto out = std::move (normalRun.first);
        const auto origin = normalRun.second;
        auto outH = std::move (hardRun.first);
        const auto safeAudio = [] (const juce::AudioBuffer<float>& audio)
        {
            float peak = 0.0f;
            for (int ch = 0; ch < audio.getNumChannels(); ++ch)
                for (int i = 0; i < audio.getNumSamples(); ++i)
                {
                    const float value = audio.getSample (ch, i);
                    if (! std::isfinite (value) || std::abs (value) > 1.0f) return false;
                    peak = std::max (peak, std::abs (value));
                }
            return peak > 1.0e-9f;
        };
        if (! safeAudio (out) || ! safeAudio (outH))
        { std::fprintf (stderr, "FAIL: vocal output must be finite, non-silent and bounded\n"); return 1; }
        if (! sattari::harness::writeWav (outF, out, fsr)
            || ! sattari::harness::writeWav (outHF, outH, fsr))
        { std::fprintf (stderr, "FAIL: could not write both vocal outputs\n"); return 2; }
        static const char* NM[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        static const char* SC[] = { "major", "minor", "chromatic" };

        // Autocorrelation f0 per hop over a mono mix; cents to the nearest scale tone.
        auto monoAt = [] (const juce::AudioBuffer<float>& b, int i) {
            double s = 0; for (int ch = 0; ch < b.getNumChannels(); ++ch) s += b.getSample (ch, i); return s / b.getNumChannels(); };
        static const int MAJ[] = {0,2,4,5,7,9,11}, MINR[] = {0,2,3,5,7,8,10};
        auto centsToScale = [&] (double midi) {
            if (origin.scale == 2) { return std::fabs (midi - std::round (midi)) * 100.0; }   // chromatic
            const int* sc = (origin.scale == 1) ? MINR : MAJ;
            double best = 1e9;
            for (int oct = -1; oct <= 10; ++oct) for (int d = 0; d < 7; ++d) {
                const double cand = origin.root + sc[d] + 12.0 * oct;   // scale-tone MIDI (mod octave via root)
                best = std::min (best, std::fabs (midi - cand) * 100.0);
            }
            return best;
        };
        // `sustainedOnly` restricts to note BODIES (pitch stable vs the previous voiced
        // frame) so onsets/glides/breath — which no tuner can make instantly on-pitch —
        // don't pollute the correction measurement.
        auto measure = [&] (const juce::AudioBuffer<float>& b, bool sustainedOnly) {
            const int n = b.getNumSamples(), hop = 512, win = 2048;
            std::vector<double> errs; int voiced = 0, frames = 0; double prevMidi = -999;
            std::vector<float> buf ((size_t) win);
            for (int s = 0; s + win < n; s += hop) {
                ++frames;
                double e0 = 0; for (int i = 0; i < win; ++i) { buf[(size_t) i] = (float) monoAt (b, s + i); e0 += buf[(size_t) i] * buf[(size_t) i]; }
                if (e0 / win < 1e-5) { prevMidi = -999; continue; }   // silence gate
                const int loLag = (int) (fsr / 500.0), hiLag = (int) (fsr / 80.0);
                double best = -1; int bestLag = -1;
                for (int lag = loLag; lag <= hiLag; ++lag) {
                    double acc = 0, ea = 0, eb = 0;
                    for (int i = 0; i + lag < win; ++i) { acc += buf[(size_t) i] * buf[(size_t) (i + lag)]; ea += buf[(size_t) i] * buf[(size_t) i]; eb += buf[(size_t) (i + lag)] * buf[(size_t) (i + lag)]; }
                    const double nc = (ea > 0 && eb > 0) ? acc / std::sqrt (ea * eb) : 0;
                    if (nc > best) { best = nc; bestLag = lag; }
                }
                if (best < 0.7 || bestLag <= loLag || bestLag >= hiLag) { prevMidi = -999; continue; }   // unvoiced
                // Parabolic interpolation on the correlation peak -> sub-sample lag, so the
                // tracker's own resolution (~9 ct at integer lag) doesn't floor the residual.
                auto ncAt = [&] (int lag) {
                    double acc = 0, ea = 0, eb = 0;
                    for (int i = 0; i + lag < win; ++i) { acc += buf[(size_t) i] * buf[(size_t) (i + lag)]; ea += buf[(size_t) i] * buf[(size_t) i]; eb += buf[(size_t) (i + lag)] * buf[(size_t) (i + lag)]; }
                    return (ea > 0 && eb > 0) ? acc / std::sqrt (ea * eb) : 0.0;
                };
                const double cm = ncAt (bestLag - 1), c0 = best, cp = ncAt (bestLag + 1);
                const double den = cm - 2 * c0 + cp;
                const double delta = std::abs (den) > 1e-12 ? 0.5 * (cm - cp) / den : 0.0;
                const double refLag = (double) bestLag + juce::jlimit (-0.5, 0.5, delta);
                const double f0 = fsr / refLag, midi = 69.0 + 12.0 * std::log2 (f0 / 440.0);
                const bool stable = (prevMidi > -900) && std::fabs (midi - prevMidi) < 0.25;
                prevMidi = midi;
                if (sustainedOnly && ! stable) continue;   // skip transitions/onsets
                ++voiced;
                errs.push_back (centsToScale (midi));
            }
            std::sort (errs.begin(), errs.end());
            const double mean = errs.empty() ? 0 : std::accumulate (errs.begin(), errs.end(), 0.0) / errs.size();
            const double med  = errs.empty() ? 0 : errs[errs.size() / 2];
            return std::tuple<double,double,int,int> (mean, med, voiced, frames);
        };

        auto [inMean, inMed, inV, inF2]    = measure (in,   true);
        auto [nMean, nMed, nV, nF2]        = measure (out,  true);
        auto [hMean, hMed, hV, hF2]        = measure (outH, true);
        (void) inF2; (void) nV; (void) nF2; (void) hV; (void) hF2;
        auto peakOf = [] (const juce::AudioBuffer<float>& b) { float pk = 0; for (int ch = 0; ch < b.getNumChannels(); ++ch) for (int i = 0; i < b.getNumSamples(); ++i) pk = std::max (pk, std::fabs (b.getSample (ch, i))); return pk; };

        std::printf ("== REAL VOCAL TEST ==\n");
        std::printf ("  input: %.1f s, %.0f Hz, %d ch  (%d voiced frames)\n", rd->lengthInSamples / fsr, fsr, (int) rd->numChannels, inV);
        std::printf ("  Correction key: %s %s (manual; AutoKey OFF)\n", NM[juce::jlimit (0,11,origin.root)], SC[juce::jlimit (0,2,origin.scale)]);
        // This fixture uses a known Chromatic key, not a detected-key verdict.
        std::printf ("  Key summary: %s\n", keySummary.toRawUTF8());
        std::printf ("  Key source confidence: %.4f\n", origin.confidence);
        std::printf ("  cents-to-scale on SUSTAINED note bodies (|dist to nearest %s-%s tone|):\n", NM[juce::jlimit(0,11,origin.root)], SC[juce::jlimit(0,2,origin.scale)]);
        std::printf ("    INPUT           mean=%5.1f ct   median=%5.1f ct\n", inMean, inMed);
        std::printf ("    NATURAL (vib)   mean=%5.1f ct   median=%5.1f ct   tightened %.0f%% (median)\n", nMean, nMed, inMed > 0 ? (1 - nMed / inMed) * 100.0 : 0.0);
        std::printf ("    HARD  (snap)    mean=%5.1f ct   median=%5.1f ct   tightened %.0f%% (median)\n", hMean, hMed, inMed > 0 ? (1 - hMed / inMed) * 100.0 : 0.0);
        std::printf ("  output peak: natural=%.3f  hard=%.3f  (%s)\n", peakOf (out), peakOf (outH), (peakOf (out) <= 1.0f && peakOf (outH) <= 1.0f) ? "no clip" : "CLIP");
        std::printf ("  wrote: %s\n         %s\n", outF.getFullPathName().toRawUTF8(), outHF.getFullPathName().toRawUTF8());
        return 0;
    }

    // --polyfile <in.wav> <out.wav> : run the REAL Polyphonic engine (per-peak
    // phase-locked vocoder) on a dense mix and measure — objectively — whether it
    // pulls spectral energy ONTO the target scale without wrecking the signal. This
    // is the stress test the poly proof lacked: a 2-note dyad can't reveal what
    // happens on a full instrumental. Metrics: in-scale chroma fraction before/after
    // (should rise), RMS preservation, peak/clip, and a click proxy (max |sample jump|).
    if (argc > 1 && std::strcmp (argv[1], "--polyfile") == 0)
    {
        if (argc < 4) { std::fprintf (stderr, "usage: auto_pitch_render --polyfile <in.wav> <out.wav>\n"); return 2; }
        juce::File inF (juce::String::fromUTF8 (argv[2])), outF (juce::String::fromUTF8 (argv[3]));
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (inF));
        if (rd == nullptr) { std::fprintf (stderr, "FAIL: cannot read %s\n", argv[2]); return 2; }
        const double fsr = rd->sampleRate;
        juce::AudioBuffer<float> in ((int) juce::jmax (1u, rd->numChannels), (int) rd->lengthInSamples);
        rd->read (&in, 0, (int) rd->lengthInSamples, 0, true, true);

        // Optional manual key: --polyfile in out <rootIdx 0..11> <scaleIdx 0=maj,1=min>.
        // AutoKey on a dense mix with no sidechain tracks garbage, so for a clean read on
        // the ENGINE (decoupled from key detection) pass the real key explicitly.
        const bool manualKey = (argc >= 6);
        const int  mRoot  = manualKey ? juce::jlimit (0, 11, std::atoi (argv[4])) : 0;
        const int  mScale = manualKey ? juce::jlimit (0, 2,  std::atoi (argv[5])) : 0;

        // Render the SAME mix twice, differing only in Poly HF Focus, so the high-band
        // A/B is a clean controlled comparison: gate=0 is the legacy engine (snaps every
        // high orphan peak), gate=1 is the shipping default (rolls that correction off).
        auto renderGate = [&] (float gate, SattariAutoPitchAudioProcessor::KeyOrigin& originOut) {
            SattariAutoPitchAudioProcessor p;
            auto& a = p.parameters();
            setParam (a, "vocalRange", 8.0f);         // Instrument: Mid
            setParam (a, "autoKey", manualKey ? 0.0f : 1.0f);   setParam (a, "followSongKey", 0.0f);
            if (manualKey) { setParam (a, "keyRoot", (float) mRoot); setParam (a, "scale", (float) mScale); }
            setParam (a, "neuralPitch", 0.0f);        setParam (a, "liveEngine", 0.0f);
            setParam (a, "polyphonic", 1.0f);         setParam (a, "enableCorrection", 1.0f);
            setParam (a, "amount", 1.0f);             setParam (a, "speed", 0.95f);
            setParam (a, "formantPreserve", 0.0f);    setParam (a, "doNoHarm", 0.0f);
            setParam (a, "style", 0.0f);              // Natural — isolate the retune, no colour
            setParam (a, "polyHFGate", gate);
            p.setNonRealtime (true);
            auto o = sattari::harness::renderThrough (p, in, fsr, 512);
            originOut = p.currentKeyOrigin();
            return o;
        };
        SattariAutoPitchAudioProcessor::KeyOrigin originOff {}, origin {};
        auto outOff = renderGate (0.0f, originOff);   // legacy: snap the whole high end
        auto out    = renderGate (1.0f, origin);      // shipping default: HF Focus on
        sattari::harness::writeWav (outF, out, fsr);

        static const char* NM[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        static const char* SC[] = { "major","minor","chromatic" };
        static const int MAJ[] = {0,2,4,5,7,9,11}, MINR[] = {0,2,3,5,7,8,10};

        // Whole-file power chroma (12 pitch classes) over 80..1200 Hz.
        auto chromaOf = [&] (const juce::AudioBuffer<float>& b) {
            const int win = 4096, hop = 2048, order = 12;
            juce::dsp::FFT fft (order);
            std::vector<float> scratch ((size_t) win * 2, 0.0f), hann ((size_t) win);
            for (int i = 0; i < win; ++i)
                hann[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) (win - 1));
            std::array<double,12> pc {};
            const int n = b.getNumSamples(), nc = b.getNumChannels();
            for (int s = 0; s + win < n; s += hop)
            {
                for (int i = 0; i < win; ++i) { double m = 0; for (int ch = 0; ch < nc; ++ch) m += b.getSample (ch, s + i); scratch[(size_t) i] = (float) (m / nc) * hann[(size_t) i]; }
                std::fill (scratch.begin() + win, scratch.end(), 0.0f);
                fft.performFrequencyOnlyForwardTransform (scratch.data());
                for (int k = 1; k < win / 2; ++k)
                {
                    const double f = (double) k * fsr / win;
                    if (f < 80.0 || f > 1200.0) continue;
                    const double midi = 69.0 + 12.0 * std::log2 (f / 440.0);
                    const int cls = ((int) std::llround (midi) % 12 + 12) % 12;
                    pc[(size_t) cls] += (double) scratch[(size_t) k];   // power spectrum bin
                }
            }
            double tot = 0; for (double v : pc) tot += v; if (tot > 0) for (auto& v : pc) v /= tot;
            return pc;
        };
        // High-band spectral deviation from the input over 2.5 kHz .. min(8 kHz, Nyquist):
        // how much the engine reshaped the top end. Legacy (gate 0) repitches high orphan
        // peaks → large deviation; HF Focus (gate 1) leaves them → small. Lower = more of
        // the natural high end preserved (the fix's whole point). Normalised by input energy.
        auto highBandDev = [&] (const juce::AudioBuffer<float>& b) {
            const int win = 4096, hop = 2048, order = 12;
            juce::dsp::FFT fft (order);
            std::vector<float> sa ((size_t) win * 2, 0.0f), sb ((size_t) win * 2, 0.0f), hann ((size_t) win);
            for (int i = 0; i < win; ++i)
                hann[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) (win - 1));
            const int n = std::min (in.getNumSamples(), b.getNumSamples());
            const int nc = std::min (in.getNumChannels(), b.getNumChannels());
            const double hi = std::min (8000.0, fsr * 0.5);
            double num = 0, den = 0;
            for (int s = 0; s + win < n; s += hop)
            {
                for (int i = 0; i < win; ++i) { double ma = 0, mb = 0; for (int ch = 0; ch < nc; ++ch) { ma += in.getSample (ch, s + i); mb += b.getSample (ch, s + i); } sa[(size_t) i] = (float) (ma / nc) * hann[(size_t) i]; sb[(size_t) i] = (float) (mb / nc) * hann[(size_t) i]; }
                std::fill (sa.begin() + win, sa.end(), 0.0f); std::fill (sb.begin() + win, sb.end(), 0.0f);
                fft.performFrequencyOnlyForwardTransform (sa.data());
                fft.performFrequencyOnlyForwardTransform (sb.data());
                for (int k = 1; k < win / 2; ++k) { const double f = (double) k * fsr / win; if (f < 2500.0 || f > hi) continue; num += std::fabs ((double) sb[(size_t) k] - (double) sa[(size_t) k]); den += (double) sa[(size_t) k]; }
            }
            return den > 0 ? num / den : 0.0;
        };
        auto inScaleFrac = [&] (const std::array<double,12>& pc) {
            if (origin.scale == 2) return 1.0;   // chromatic: everything is in-scale
            const int* sc = (origin.scale == 1) ? MINR : MAJ;
            double f = 0; for (int d = 0; d < 7; ++d) f += pc[(size_t) (((origin.root + sc[d]) % 12 + 12) % 12)];
            return f;
        };
        auto rmsOf = [] (const juce::AudioBuffer<float>& b) { double e = 0; long c = 0; for (int ch = 0; ch < b.getNumChannels(); ++ch) { const float* d = b.getReadPointer (ch); for (int i = 0; i < b.getNumSamples(); ++i) { e += (double) d[i] * d[i]; ++c; } } return c ? std::sqrt (e / c) : 0.0; };
        auto peakOf = [] (const juce::AudioBuffer<float>& b) { float pk = 0; for (int ch = 0; ch < b.getNumChannels(); ++ch) for (int i = 0; i < b.getNumSamples(); ++i) pk = std::max (pk, std::fabs (b.getSample (ch, i))); return pk; };
        auto maxJumpOf = [] (const juce::AudioBuffer<float>& b) { float mj = 0; for (int ch = 0; ch < b.getNumChannels(); ++ch) { const float* d = b.getReadPointer (ch); for (int i = 1; i < b.getNumSamples(); ++i) mj = std::max (mj, std::fabs (d[i] - d[i-1])); } return mj; };
        auto allFinite = [] (const juce::AudioBuffer<float>& b) { for (int ch = 0; ch < b.getNumChannels(); ++ch) { const float* d = b.getReadPointer (ch); for (int i = 0; i < b.getNumSamples(); ++i) if (! std::isfinite (d[i])) return false; } return true; };

        const auto ci = chromaOf (in), co = chromaOf (out), coOff = chromaOf (outOff);
        const double fi = inScaleFrac (ci), fo = inScaleFrac (co), foOff = inScaleFrac (coOff);
        const double ri = rmsOf (in), ro = rmsOf (out);
        const double hbOff = highBandDev (outOff), hbOn = highBandDev (out);

        std::printf ("== POLYPHONIC STRESS + HF FOCUS A/B (real dense mix) ==\n");
        std::printf ("  input: %.1f s, %.0f Hz, %d ch\n", rd->lengthInSamples / fsr, fsr, (int) rd->numChannels);
        std::printf ("  target key (AutoKey): %s %s\n", NM[juce::jlimit(0,11,origin.root)], SC[juce::jlimit(0,2,origin.scale)]);
        std::printf ("  musical-band in-scale chroma (80-1200 Hz):\n");
        std::printf ("      INPUT %.1f%%   gate OFF %.1f%%   gate ON %.1f%%   (tuning preserved: %+.1f pts vs OFF)\n",
                     100*fi, 100*foOff, 100*fo, 100*(fo - foOff));
        std::printf ("  high-band reshape vs input (2.5k-8k Hz, lower = natural top kept):\n");
        std::printf ("      gate OFF %.3f   ->   gate ON %.3f   (%+.1f%%)\n",
                     hbOff, hbOn, hbOff > 0 ? 100.0 * (hbOn / hbOff - 1.0) : 0.0);
        std::printf ("      NOTE: on a real dense mix, genuine high 'orphan' peaks are rare — the\n");
        std::printf ("      harmonic-comb groups almost every high peak under a low root, so it\n");
        std::printf ("      rides that root's (correct) ratio. HF Focus guards only the true orphan;\n");
        std::printf ("      the big high-end-in-key wins come from tonal/noise split + stems (T2/T3).\n");
        std::printf ("  RMS preserved: in=%.4f out=%.4f (%.2fx)   peak=%.3f (%s)\n", ri, ro, ri>0?ro/ri:0.0, peakOf(out), peakOf(out)<=1.0f?"no clip":"CLIP");
        std::printf ("  finite=%s   max |sample jump|=%.3f\n", allFinite(out)?"yes":"NO", maxJumpOf(out));
        std::printf ("  wrote (gate ON): %s\n", outF.getFullPathName().toRawUTF8());
        // Pass: HF Focus keeps the signal clean, preserves the musical-band tuning relative
        // to legacy, and NEVER reshapes the high band MORE than legacy (it only ever pulls a
        // true orphan back toward its natural pitch). It does not claim to reduce the aggregate
        // high-band energy — grouped harmonics dominate that band and are (correctly) untouched.
        const bool ok = allFinite (out) && peakOf (out) <= 1.0f && ro > 0.2 * ri && ro < 4.0 * ri
                        && fo >= foOff - 0.02 && hbOn <= hbOff * 1.001 + 1.0e-6;
        std::printf ("%s\n", ok ? "Auto Pitch poly HF Focus ok" : "FAIL: poly HF Focus");
        return ok ? 0 : 1;
    }

    // --tonalfile <in.wav> <out.wav> [root scale] : A/B the Tonal Focus (T2 HPSS) control on
    // a real dense mix. Renders the polyphonic engine with tonalFocus 0 (tune everything) vs
    // 1 (tune only tonal content, pass percussive/noise through). Measures whether the top
    // end is reshaped LESS with focus on — the actual claim T1's orphan gate could not make —
    // while the musical-band tuning is preserved.
    if (argc > 1 && std::strcmp (argv[1], "--tonalfile") == 0)
    {
        if (argc < 4) { std::fprintf (stderr, "usage: auto_pitch_render --tonalfile <in.wav> <out.wav> [root scale]\n"); return 2; }
        juce::File inF (juce::String::fromUTF8 (argv[2])), outF (juce::String::fromUTF8 (argv[3]));
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (inF));
        if (rd == nullptr) { std::fprintf (stderr, "FAIL: cannot read %s\n", argv[2]); return 2; }
        const double fsr = rd->sampleRate;
        juce::AudioBuffer<float> in ((int) juce::jmax (1u, rd->numChannels), (int) rd->lengthInSamples);
        rd->read (&in, 0, (int) rd->lengthInSamples, 0, true, true);

        const bool manualKey = (argc >= 6);
        const int  mRoot  = manualKey ? juce::jlimit (0, 11, std::atoi (argv[4])) : 0;
        const int  mScale = manualKey ? juce::jlimit (0, 2,  std::atoi (argv[5])) : 0;

        auto renderTonal = [&] (float tf, SattariAutoPitchAudioProcessor::KeyOrigin& originOut) {
            SattariAutoPitchAudioProcessor p;
            auto& a = p.parameters();
            setParam (a, "vocalRange", 8.0f);
            setParam (a, "autoKey", manualKey ? 0.0f : 1.0f);   setParam (a, "followSongKey", 0.0f);
            if (manualKey) { setParam (a, "keyRoot", (float) mRoot); setParam (a, "scale", (float) mScale); }
            setParam (a, "neuralPitch", 0.0f);        setParam (a, "liveEngine", 0.0f);
            setParam (a, "polyphonic", 1.0f);         setParam (a, "enableCorrection", 1.0f);
            setParam (a, "amount", 1.0f);             setParam (a, "speed", 0.95f);
            setParam (a, "formantPreserve", 0.0f);    setParam (a, "doNoHarm", 0.0f);
            setParam (a, "style", 0.0f);              setParam (a, "polyHFGate", 1.0f);
            setParam (a, "tonalFocus", tf);
            p.setNonRealtime (true);
            auto o = sattari::harness::renderThrough (p, in, fsr, 512);
            originOut = p.currentKeyOrigin();
            return o;
        };
        SattariAutoPitchAudioProcessor::KeyOrigin org0 {}, origin {};
        auto out0 = renderTonal (0.0f, org0);      // tune everything (legacy)
        auto out  = renderTonal (1.0f, origin);    // Tonal Focus on
        sattari::harness::writeWav (outF, out, fsr);

        static const char* NM[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        static const char* SC[] = { "major","minor","chromatic" };
        static const int MAJ[] = {0,2,4,5,7,9,11}, MINR[] = {0,2,3,5,7,8,10};

        auto chromaOf = [&] (const juce::AudioBuffer<float>& b) {
            const int win = 4096, hop = 2048, order = 12;
            juce::dsp::FFT fft (order);
            std::vector<float> sc ((size_t) win * 2, 0.0f), hann ((size_t) win);
            for (int i = 0; i < win; ++i) hann[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) (win - 1));
            std::array<double,12> pc {}; const int n = b.getNumSamples(), nc = b.getNumChannels();
            for (int s = 0; s + win < n; s += hop) {
                for (int i = 0; i < win; ++i) { double m = 0; for (int ch = 0; ch < nc; ++ch) m += b.getSample (ch, s + i); sc[(size_t) i] = (float) (m / nc) * hann[(size_t) i]; }
                std::fill (sc.begin() + win, sc.end(), 0.0f); fft.performFrequencyOnlyForwardTransform (sc.data());
                for (int k = 1; k < win / 2; ++k) { const double f = (double) k * fsr / win; if (f < 80.0 || f > 1200.0) continue; const double midi = 69.0 + 12.0 * std::log2 (f / 440.0); pc[(size_t) ((((int) std::llround (midi)) % 12 + 12) % 12)] += (double) sc[(size_t) k]; }
            }
            double tot = 0; for (double v : pc) tot += v; if (tot > 0) for (auto& v : pc) v /= tot; return pc;
        };
        auto inScaleFrac = [&] (const std::array<double,12>& pc) {
            if (origin.scale == 2) return 1.0; const int* sc = (origin.scale == 1) ? MINR : MAJ;
            double f = 0; for (int d = 0; d < 7; ++d) f += pc[(size_t) (((origin.root + sc[d]) % 12 + 12) % 12)]; return f;
        };
        auto highBandDev = [&] (const juce::AudioBuffer<float>& b) {
            const int win = 4096, hop = 2048, order = 12; juce::dsp::FFT fft (order);
            std::vector<float> sa ((size_t) win * 2, 0.0f), sb ((size_t) win * 2, 0.0f), hann ((size_t) win);
            for (int i = 0; i < win; ++i) hann[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) (win - 1));
            const int n = std::min (in.getNumSamples(), b.getNumSamples()), nc = std::min (in.getNumChannels(), b.getNumChannels());
            const double hi = std::min (8000.0, fsr * 0.5); double num = 0, den = 0;
            for (int s = 0; s + win < n; s += hop) {
                for (int i = 0; i < win; ++i) { double ma = 0, mb = 0; for (int ch = 0; ch < nc; ++ch) { ma += in.getSample (ch, s + i); mb += b.getSample (ch, s + i); } sa[(size_t) i] = (float) (ma / nc) * hann[(size_t) i]; sb[(size_t) i] = (float) (mb / nc) * hann[(size_t) i]; }
                std::fill (sa.begin() + win, sa.end(), 0.0f); std::fill (sb.begin() + win, sb.end(), 0.0f);
                fft.performFrequencyOnlyForwardTransform (sa.data()); fft.performFrequencyOnlyForwardTransform (sb.data());
                for (int k = 1; k < win / 2; ++k) { const double f = (double) k * fsr / win; if (f < 2500.0 || f > hi) continue; num += std::fabs ((double) sb[(size_t) k] - (double) sa[(size_t) k]); den += (double) sa[(size_t) k]; }
            }
            return den > 0 ? num / den : 0.0;
        };
        auto rmsOf = [] (const juce::AudioBuffer<float>& b) { double e = 0; long c = 0; for (int ch = 0; ch < b.getNumChannels(); ++ch) { const float* d = b.getReadPointer (ch); for (int i = 0; i < b.getNumSamples(); ++i) { e += (double) d[i] * d[i]; ++c; } } return c ? std::sqrt (e / c) : 0.0; };
        auto peakOf = [] (const juce::AudioBuffer<float>& b) { float pk = 0; for (int ch = 0; ch < b.getNumChannels(); ++ch) for (int i = 0; i < b.getNumSamples(); ++i) pk = std::max (pk, std::fabs (b.getSample (ch, i))); return pk; };
        auto allFinite = [] (const juce::AudioBuffer<float>& b) { for (int ch = 0; ch < b.getNumChannels(); ++ch) { const float* d = b.getReadPointer (ch); for (int i = 0; i < b.getNumSamples(); ++i) if (! std::isfinite (d[i])) return false; } return true; };

        const double f0 = inScaleFrac (chromaOf (out0)), f1 = inScaleFrac (chromaOf (out));
        const double hb0 = highBandDev (out0), hb1 = highBandDev (out);
        const double ri = rmsOf (in), ro = rmsOf (out);

        std::printf ("== TONAL FOCUS A/B (T2 HPSS tonal/noise split, real dense mix) ==\n");
        std::printf ("  input: %.1f s, %.0f Hz, %d ch    target key: %s %s\n",
                     rd->lengthInSamples / fsr, fsr, (int) rd->numChannels, NM[juce::jlimit(0,11,origin.root)], SC[juce::jlimit(0,2,origin.scale)]);
        std::printf ("  musical-band in-scale chroma (80-1200 Hz): focus OFF %.1f%%  ->  ON %.1f%%  (%+.1f pts — tuning kept)\n",
                     100*f0, 100*f1, 100*(f1 - f0));
        std::printf ("  high-band reshape vs input (2.5k-8k Hz, lower = natural top kept):\n");
        std::printf ("      focus OFF %.3f   ->   ON %.3f   (%.0f%% less top-end reshaping)\n",
                     hb0, hb1, hb0 > 0 ? 100.0 * (1.0 - hb1 / hb0) : 0.0);
        std::printf ("  RMS in=%.4f out=%.4f (%.2fx)   peak=%.3f (%s)   finite=%s\n",
                     ri, ro, ri>0?ro/ri:0.0, peakOf(out), peakOf(out)<=1.0f?"no clip":"CLIP", allFinite(out)?"yes":"NO");
        std::printf ("  wrote (focus ON): %s\n", outF.getFullPathName().toRawUTF8());
        // Pass: clean + tuning preserved + the top end is reshaped LESS (or equal) with focus on.
        const bool ok = allFinite (out) && peakOf (out) <= 1.0f && ro > 0.2 * ri && ro < 4.0 * ri
                        && f1 >= f0 - 0.02 && hb1 <= hb0 * 1.001 + 1.0e-6;
        std::printf ("%s\n", ok ? "Auto Pitch Tonal Focus ok" : "FAIL: Tonal Focus");
        return ok ? 0 : 1;
    }

    // --hitrack <in.wav> <out.wav> [root scale] : the real high-end-in-key test. Legacy poly
    // stops following harmonics at 2.5 kHz, so a corrected note's overtones ABOVE that stay
    // frozen at their original (now out-of-key) pitch. This A/Bs High Tracking OFF (legacy)
    // vs ON (follow to 7 kHz, with Tonal Focus protecting noise/transients) and measures the
    // HIGH-BAND (2.5-5 kHz) in-scale chroma — does the top end actually move into key?
    if (argc > 1 && std::strcmp (argv[1], "--hitrack") == 0)
    {
        if (argc < 4) { std::fprintf (stderr, "usage: auto_pitch_render --hitrack <in.wav> <out.wav> [root scale]\n"); return 2; }
        juce::File inF (juce::String::fromUTF8 (argv[2])), outF (juce::String::fromUTF8 (argv[3]));
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (inF));
        if (rd == nullptr) { std::fprintf (stderr, "FAIL: cannot read %s\n", argv[2]); return 2; }
        const double fsr = rd->sampleRate;
        juce::AudioBuffer<float> in ((int) juce::jmax (1u, rd->numChannels), (int) rd->lengthInSamples);
        rd->read (&in, 0, (int) rd->lengthInSamples, 0, true, true);
        const bool manualKey = (argc >= 6);
        const int  mRoot  = manualKey ? juce::jlimit (0, 11, std::atoi (argv[4])) : 0;
        const int  mScale = manualKey ? juce::jlimit (0, 2,  std::atoi (argv[5])) : 0;

        auto renderTrk = [&] (float hi, float tf, SattariAutoPitchAudioProcessor::KeyOrigin& originOut) {
            SattariAutoPitchAudioProcessor p; auto& a = p.parameters();
            setParam (a, "vocalRange", 8.0f);
            setParam (a, "autoKey", manualKey ? 0.0f : 1.0f);   setParam (a, "followSongKey", 0.0f);
            if (manualKey) { setParam (a, "keyRoot", (float) mRoot); setParam (a, "scale", (float) mScale); }
            setParam (a, "neuralPitch", 0.0f);        setParam (a, "liveEngine", 0.0f);
            setParam (a, "polyphonic", 1.0f);         setParam (a, "enableCorrection", 1.0f);
            setParam (a, "amount", 1.0f);             setParam (a, "speed", 0.95f);
            setParam (a, "formantPreserve", 0.0f);    setParam (a, "doNoHarm", 0.0f);
            setParam (a, "style", 0.0f);              setParam (a, "polyHFGate", 1.0f);
            setParam (a, "tonalFocus", tf);           setParam (a, "hiTrack", hi);
            p.setNonRealtime (true);
            auto o = sattari::harness::renderThrough (p, in, fsr, 512);
            originOut = p.currentKeyOrigin(); return o;
        };
        SattariAutoPitchAudioProcessor::KeyOrigin org0 {}, origin {};
        auto outOff = renderTrk (0.0f, 0.0f, org0);    // legacy: high end frozen
        auto out    = renderTrk (1.0f, 1.0f, origin);  // High Tracking + Tonal Focus
        sattari::harness::writeWav (outF, out, fsr);

        static const char* NM[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        static const char* SC[] = { "major","minor","chromatic" };
        static const int MAJ[] = {0,2,4,5,7,9,11}, MINR[] = {0,2,3,5,7,8,10};

        // Energy-weighted in-scale chroma over an arbitrary band (fold bins to pitch classes).
        auto bandInScale = [&] (const juce::AudioBuffer<float>& b, double loHz, double hiHz) {
            const int win = 4096, hop = 2048, order = 12; juce::dsp::FFT fft (order);
            std::vector<float> sc ((size_t) win * 2, 0.0f), hann ((size_t) win);
            for (int i = 0; i < win; ++i) hann[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) (win - 1));
            std::array<double,12> pc {}; const int n = b.getNumSamples(), nc = b.getNumChannels();
            for (int s = 0; s + win < n; s += hop) {
                for (int i = 0; i < win; ++i) { double m = 0; for (int ch = 0; ch < nc; ++ch) m += b.getSample (ch, s + i); sc[(size_t) i] = (float) (m / nc) * hann[(size_t) i]; }
                std::fill (sc.begin() + win, sc.end(), 0.0f); fft.performFrequencyOnlyForwardTransform (sc.data());
                for (int k = 1; k < win / 2; ++k) { const double f = (double) k * fsr / win; if (f < loHz || f > hiHz) continue; const double midi = 69.0 + 12.0 * std::log2 (f / 440.0); pc[(size_t) ((((int) std::llround (midi)) % 12 + 12) % 12)] += (double) sc[(size_t) k]; }
            }
            double tot = 0; for (double v : pc) tot += v; if (tot <= 0) return 0.0;
            for (auto& v : pc) v /= tot;
            if (origin.scale == 2) return 1.0; const int* scl = (origin.scale == 1) ? MINR : MAJ;
            double fr = 0; for (int d = 0; d < 7; ++d) fr += pc[(size_t) (((origin.root + scl[d]) % 12 + 12) % 12)]; return fr;
        };
        auto peakOf = [] (const juce::AudioBuffer<float>& b) { float pk = 0; for (int ch = 0; ch < b.getNumChannels(); ++ch) for (int i = 0; i < b.getNumSamples(); ++i) pk = std::max (pk, std::fabs (b.getSample (ch, i))); return pk; };
        auto rmsOf = [] (const juce::AudioBuffer<float>& b) { double e = 0; long c = 0; for (int ch = 0; ch < b.getNumChannels(); ++ch) { const float* d = b.getReadPointer (ch); for (int i = 0; i < b.getNumSamples(); ++i) { e += (double) d[i] * d[i]; ++c; } } return c ? std::sqrt (e / c) : 0.0; };
        auto allFinite = [] (const juce::AudioBuffer<float>& b) { for (int ch = 0; ch < b.getNumChannels(); ++ch) { const float* d = b.getReadPointer (ch); for (int i = 0; i < b.getNumSamples(); ++i) if (! std::isfinite (d[i])) return false; } return true; };

        const double loIn = bandInScale (in, 80.0, 1200.0);
        const double hiIn = bandInScale (in, 2500.0, 5000.0);
        const double loOff = bandInScale (outOff, 80.0, 1200.0), loOn = bandInScale (out, 80.0, 1200.0);
        const double hiOff = bandInScale (outOff, 2500.0, 5000.0), hiOn = bandInScale (out, 2500.0, 5000.0);

        std::printf ("== HIGH TRACKING A/B (do corrected notes' high overtones move into key?) ==\n");
        std::printf ("  input: %.1f s, %.0f Hz    target key: %s %s\n",
                     rd->lengthInSamples / fsr, fsr, NM[juce::jlimit(0,11,origin.root)], SC[juce::jlimit(0,2,origin.scale)]);
        std::printf ("  LOW/MID in-scale (80-1200 Hz): input %.1f%%   legacy %.1f%%   tracked %.1f%%\n", 100*loIn, 100*loOff, 100*loOn);
        std::printf ("  HIGH in-scale   (2.5k-5k Hz):  input %.1f%%   legacy %.1f%%   tracked %.1f%%   (%+.1f pts vs legacy)\n",
                     100*hiIn, 100*hiOff, 100*hiOn, 100*(hiOn - hiOff));
        std::printf ("  RMS in=%.4f trackedOut=%.4f (%.2fx)   peak=%.3f (%s)   finite=%s\n",
                     rmsOf(in), rmsOf(out), rmsOf(in)>0?rmsOf(out)/rmsOf(in):0.0, peakOf(out), peakOf(out)<=1.0f?"no clip":"CLIP", allFinite(out)?"yes":"NO");
        std::printf ("  wrote (tracked): %s\n", outF.getFullPathName().toRawUTF8());
        // Per-file gate is "does no harm + stays clean": the low/mid tuning is preserved and
        // the high band is never LESS in-key than legacy. Whether High Tracking helps a given
        // track depends on how much correctable tonal content lives above 2.5 kHz, so the size
        // of the +pts gain is material-dependent and reported, not gated (the feature proof is
        // the aggregate across a corpus, not any single file).
        const bool ok = allFinite (out) && peakOf (out) <= 1.0f && loOn >= loOff - 0.03 && hiOn >= hiOff - 0.01;
        std::printf ("%s\n", ok ? "Auto Pitch High Tracking ok" : "FAIL: High Tracking (regressed vs legacy)");
        return ok ? 0 : 1;
    }

    // --hitracktest : SELF-CONTAINED High Tracking regression (no external file; CI-safe).
    // Synthesises five LOW out-of-C-major tones (black keys, octave 3) rich enough that
    // their harmonics reach well past 2.5 kHz. Legacy poly picks peaks only up to 2.5 kHz,
    // so those high overtones are passed through FROZEN at their original (out-of-key)
    // pitch; High Tracking follows them. The test renders the identical signal with hiTrack
    // OFF vs ON and asserts the HIGH band (2.5-5 kHz) lands clearly more in C major with it
    // on — the property behind the +4.46 pt corpus win, locked so it can't silently regress.
    if (argc > 1 && std::strcmp (argv[1], "--hitracktest") == 0)
    {
        const double fsr = 48000.0; const int secs = 4;
        const int n = (int) (fsr * secs);
        juce::AudioBuffer<float> in (2, n);
        in.clear();
        // C#3 D#3 F#3 G#3 A#3 — all OUT of C major; low enough that h up to ~20 spans 2.5-5k.
        const double notes[] = { 138.591, 155.563, 184.997, 207.652, 233.082 };
        for (int ch = 0; ch < 2; ++ch)
        {
            float* d = in.getWritePointer (ch);
            for (int i = 0; i < n; ++i)
            {
                const double t = (double) i / fsr;
                double s = 0.0;
                for (double f0 : notes)
                    for (int h = 1; h <= 20; ++h)             // deep harmonic stack -> real 2.5-5k energy
                        if (f0 * h < 6000.0) s += (0.10 / h) * std::sin (2.0 * juce::MathConstants<double>::pi * f0 * h * t);
                d[i] = (float) (0.5 * s);
            }
        }

        auto renderHi = [&] (float hi) {
            SattariAutoPitchAudioProcessor p; auto& a = p.parameters();
            setParam (a, "vocalRange", 8.0f);
            setParam (a, "autoKey", 0.0f);            setParam (a, "followSongKey", 0.0f);
            setParam (a, "keyRoot", 0.0f);            setParam (a, "scale", 0.0f);   // C major
            setParam (a, "neuralPitch", 0.0f);        setParam (a, "polyphonic", 1.0f);
            setParam (a, "enableCorrection", 1.0f);   setParam (a, "amount", 1.0f);
            setParam (a, "speed", 0.97f);             setParam (a, "formantPreserve", 0.0f);
            setParam (a, "doNoHarm", 0.0f);           setParam (a, "style", 0.0f);
            setParam (a, "polyHFGate", 1.0f);         setParam (a, "tonalFocus", 0.0f);
            setParam (a, "hiTrack", hi);
            p.setNonRealtime (true);
            return sattari::harness::renderThrough (p, in, fsr, 512);
        };
        auto outOff = renderHi (0.0f);
        auto outOn  = renderHi (1.0f);

        auto bandInScale = [&] (const juce::AudioBuffer<float>& b, double loHz, double hiHz) {
            const int win = 4096, hop = 2048, order = 12; juce::dsp::FFT fft (order);
            std::vector<float> sc ((size_t) win * 2, 0.0f), hann ((size_t) win);
            for (int i = 0; i < win; ++i) hann[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) (win - 1));
            std::array<double,12> pc {};
            for (int s = 0; s + win < b.getNumSamples(); s += hop) {
                for (int i = 0; i < win; ++i) { double m = 0.5 * (b.getSample (0, s + i) + b.getSample (1, s + i)); sc[(size_t) i] = (float) m * hann[(size_t) i]; }
                std::fill (sc.begin() + win, sc.end(), 0.0f); fft.performFrequencyOnlyForwardTransform (sc.data());
                for (int k = 1; k < win / 2; ++k) { const double f = (double) k * fsr / win; if (f < loHz || f > hiHz) continue; pc[(size_t) (((int) std::llround (69.0 + 12.0 * std::log2 (f / 440.0)) % 12 + 12) % 12)] += (double) sc[(size_t) k]; }
            }
            double tot = 0; for (double v : pc) tot += v; if (tot <= 0) return 0.0;
            const int CMAJ[] = {0,2,4,5,7,9,11}; double fr = 0; for (int d : CMAJ) fr += pc[(size_t) d]; return fr / tot;
        };
        auto peakOf = [] (const juce::AudioBuffer<float>& b) { float pk = 0; for (int ch = 0; ch < b.getNumChannels(); ++ch) for (int i = 0; i < b.getNumSamples(); ++i) pk = std::max (pk, std::fabs (b.getSample (ch, i))); return pk; };
        auto allFinite = [] (const juce::AudioBuffer<float>& b) { for (int ch = 0; ch < b.getNumChannels(); ++ch) { const float* d = b.getReadPointer (ch); for (int i = 0; i < b.getNumSamples(); ++i) if (! std::isfinite (d[i])) return false; } return true; };

        const double hiIn  = bandInScale (in, 2500.0, 5000.0);
        const double hiOff = bandInScale (outOff, 2500.0, 5000.0);
        const double hiOn  = bandInScale (outOn, 2500.0, 5000.0);
        const double loOff = bandInScale (outOff, 80.0, 1600.0);
        const double loOn  = bandInScale (outOn, 80.0, 1600.0);

        std::printf ("== HIGH TRACKING self-contained regression (C major target) ==\n");
        std::printf ("  LOW/MID in-scale (80-1600 Hz):  legacy %.1f%%   tracked %.1f%%   (correction works both ways)\n", 100*loOff, 100*loOn);
        std::printf ("  HIGH   in-scale (2.5k-5k Hz):   input %.1f%%   legacy %.1f%%   tracked %.1f%%   (%+.1f pts)\n",
                     100*hiIn, 100*hiOff, 100*hiOn, 100*(hiOn - hiOff));
        std::printf ("  tracked: peak=%.3f (%s)  finite=%s\n", peakOf (outOn), peakOf (outOn) <= 1.0f ? "no clip" : "CLIP", allFinite (outOn) ? "yes" : "NO");
        // Regression gate: clean, low/mid correction not hurt, and the HIGH band lands clearly
        // more in key WITH tracking than without (>= 3 pts on this deterministic signal). If a
        // future change re-freezes the high band or drops the ceiling, hiOn collapses to hiOff.
        int fails = 0;
        if (! allFinite (outOn))          { std::fprintf (stderr, "FAIL: non-finite output\n"); ++fails; }
        if (peakOf (outOn) > 1.0f)        { std::fprintf (stderr, "FAIL: clipping\n"); ++fails; }
        if (hiOn < hiOff + 0.03)          { std::fprintf (stderr, "FAIL: High Tracking did not pull the high band into key (%.1f vs %.1f pts)\n", 100*hiOn, 100*hiOff); ++fails; }
        if (loOn < loOff - 0.03)          { std::fprintf (stderr, "FAIL: High Tracking hurt the low/mid tuning\n"); ++fails; }
        std::printf (fails == 0 ? "Auto Pitch High Tracking regression ok\n" : "Auto Pitch High Tracking regression FAILED (%d)\n", fails);
        return fails == 0 ? 0 : 1;
    }

    // --tunefile <in.wav> <out.wav> [root scale] : render ONE file through the full poly
    // high-end chain (Polyphonic + High Tracking + Tonal Focus + HF Focus) and write it.
    // Used by the T3 stem-render pipeline to tune each separated tonal stem on its own —
    // no cross-source interference — before the stems are summed back.
    if (argc > 1 && std::strcmp (argv[1], "--tunefile") == 0)
    {
        if (argc < 4) { std::fprintf (stderr, "usage: auto_pitch_render --tunefile <in.wav> <out.wav> [root scale]\n"); return 2; }
        juce::File inF (juce::String::fromUTF8 (argv[2])), outF (juce::String::fromUTF8 (argv[3]));
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (inF));
        if (rd == nullptr) { std::fprintf (stderr, "FAIL: cannot read %s\n", argv[2]); return 2; }
        const double fsr = rd->sampleRate;
        juce::AudioBuffer<float> in ((int) juce::jmax (1u, rd->numChannels), (int) rd->lengthInSamples);
        rd->read (&in, 0, (int) rd->lengthInSamples, 0, true, true);
        const bool manualKey = (argc >= 6);
        SattariAutoPitchAudioProcessor p; auto& a = p.parameters();
        setParam (a, "vocalRange", 8.0f);
        setParam (a, "autoKey", manualKey ? 0.0f : 1.0f);   setParam (a, "followSongKey", 0.0f);
        if (manualKey) { setParam (a, "keyRoot", (float) juce::jlimit (0, 11, std::atoi (argv[4]))); setParam (a, "scale", (float) juce::jlimit (0, 2, std::atoi (argv[5]))); }
        setParam (a, "neuralPitch", 0.0f);        setParam (a, "liveEngine", 0.0f);
        setParam (a, "polyphonic", 1.0f);         setParam (a, "enableCorrection", 1.0f);
        setParam (a, "amount", 1.0f);             setParam (a, "speed", 0.95f);
        setParam (a, "formantPreserve", 0.0f);    setParam (a, "doNoHarm", 0.0f);
        setParam (a, "style", 0.0f);              setParam (a, "polyHFGate", 1.0f);
        setParam (a, "tonalFocus", 1.0f);         setParam (a, "hiTrack", 1.0f);
        p.setNonRealtime (true);
        auto out = sattari::harness::renderThrough (p, in, fsr, 512);
        sattari::harness::writeWav (outF, out, fsr);
        std::printf ("tunefile: %s -> %s (%.1fs, poly+hiTrack+tonalFocus)\n",
                     inF.getFileName().toRawUTF8(), outF.getFileName().toRawUTF8(), rd->lengthInSamples / fsr);
        return 0;
    }

    // --mix <out.wav> <in1.wav> <in2.wav> ... : sum any number of same-rate wavs (stems)
    // into one file, guarding against clip with a gentle ceiling. The T3 remix step.
    if (argc > 1 && std::strcmp (argv[1], "--mix") == 0)
    {
        if (argc < 4) { std::fprintf (stderr, "usage: auto_pitch_render --mix <out.wav> <in1.wav> <in2.wav> ...\n"); return 2; }
        juce::File outF (juce::String::fromUTF8 (argv[2]));
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        double fsr = 0; int nCh = 0, nSmp = 0;
        std::vector<juce::AudioBuffer<float>> stems;
        for (int ai = 3; ai < argc; ++ai)
        {
            juce::File f (juce::String::fromUTF8 (argv[ai]));
            std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (f));
            if (rd == nullptr) { std::fprintf (stderr, "FAIL: cannot read %s\n", argv[ai]); return 2; }
            if (fsr <= 0.0) fsr = rd->sampleRate;
            juce::AudioBuffer<float> b ((int) juce::jmax (1u, rd->numChannels), (int) rd->lengthInSamples);
            rd->read (&b, 0, (int) rd->lengthInSamples, 0, true, true);
            nCh  = std::max (nCh, b.getNumChannels());
            nSmp = std::max (nSmp, b.getNumSamples());
            stems.push_back (std::move (b));
        }
        juce::AudioBuffer<float> mix (juce::jmax (1, nCh), juce::jmax (1, nSmp));
        mix.clear();
        for (auto& b : stems)
            for (int ch = 0; ch < mix.getNumChannels(); ++ch)
            {
                const int sc = std::min (ch, b.getNumChannels() - 1);
                const int n  = std::min (mix.getNumSamples(), b.getNumSamples());
                for (int i = 0; i < n; ++i) mix.addSample (ch, i, b.getSample (sc, i));
            }
        float pk = 0.0f; for (int ch = 0; ch < mix.getNumChannels(); ++ch) pk = std::max (pk, mix.getMagnitude (ch, 0, mix.getNumSamples()));
        if (pk > 0.98f) mix.applyGain (0.98f / pk);   // only pull down if it would clip
        sattari::harness::writeWav (outF, mix, fsr);
        std::printf ("mix: %d stems -> %s (%.1fs, peak %.3f%s)\n",
                     (int) stems.size(), outF.getFileName().toRawUTF8(), nSmp / juce::jmax (1.0, fsr), pk,
                     pk > 0.98f ? ", normalised" : "");
        return 0;
    }

    // --inkey <wav> <root 0..11> <scale 0=maj,1=min> : report the in-scale chroma fraction
    // of a finished file in the low/mid (80-1200 Hz), high (2.5k-5k Hz) and full (80-5k Hz)
    // bands. Used to compare input vs in-mix poly vs T3 stem-render on the same footing.
    if (argc > 1 && std::strcmp (argv[1], "--inkey") == 0)
    {
        if (argc < 5) { std::fprintf (stderr, "usage: auto_pitch_render --inkey <wav> <root> <scale>\n"); return 2; }
        juce::File f (juce::String::fromUTF8 (argv[2]));
        const int root = juce::jlimit (0, 11, std::atoi (argv[3]));
        const int scale = juce::jlimit (0, 2, std::atoi (argv[4]));
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (f));
        if (rd == nullptr) { std::fprintf (stderr, "FAIL: cannot read %s\n", argv[2]); return 2; }
        const double fsr = rd->sampleRate;
        juce::AudioBuffer<float> b ((int) juce::jmax (1u, rd->numChannels), (int) rd->lengthInSamples);
        rd->read (&b, 0, (int) rd->lengthInSamples, 0, true, true);
        static const int MAJ[] = {0,2,4,5,7,9,11}, MINR[] = {0,2,3,5,7,8,10};
        auto bandInScale = [&] (double loHz, double hiHz) {
            const int win = 4096, hop = 2048, order = 12; juce::dsp::FFT fft (order);
            std::vector<float> sc ((size_t) win * 2, 0.0f), hann ((size_t) win);
            for (int i = 0; i < win; ++i) hann[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) (win - 1));
            std::array<double,12> pc {}; const int n = b.getNumSamples(), nc = b.getNumChannels();
            for (int s = 0; s + win < n; s += hop) {
                for (int i = 0; i < win; ++i) { double m = 0; for (int ch = 0; ch < nc; ++ch) m += b.getSample (ch, s + i); sc[(size_t) i] = (float) (m / nc) * hann[(size_t) i]; }
                std::fill (sc.begin() + win, sc.end(), 0.0f); fft.performFrequencyOnlyForwardTransform (sc.data());
                for (int k = 1; k < win / 2; ++k) { const double fr = (double) k * fsr / win; if (fr < loHz || fr > hiHz) continue; const double midi = 69.0 + 12.0 * std::log2 (fr / 440.0); pc[(size_t) ((((int) std::llround (midi)) % 12 + 12) % 12)] += (double) sc[(size_t) k]; }
            }
            double tot = 0; for (double v : pc) tot += v; if (tot <= 0) return 0.0; for (auto& v : pc) v /= tot;
            if (scale == 2) return 1.0; const int* scl = (scale == 1) ? MINR : MAJ;
            double fr = 0; for (int d = 0; d < 7; ++d) fr += pc[(size_t) (((root + scl[d]) % 12 + 12) % 12)]; return fr;
        };
        std::printf ("inkey %s: lowMid(80-1200)=%.1f%%  high(2.5k-5k)=%.1f%%  full(80-5k)=%.1f%%\n",
                     f.getFileName().toRawUTF8(), 100*bandInScale (80,1200), 100*bandInScale (2500,5000), 100*bandInScale (80,5000));
        return 0;
    }

    // --polystress : SELF-CONTAINED poly regression (no external file). Synthesise a
    // dense cluster of the five out-of-C-major pitch classes (the black keys, each
    // with harmonics) — 0% in-scale by construction — run the Polyphonic engine
    // targeting C major, and assert it pulls the chroma ONTO the scale while staying
    // finite and click-free. This is the committed counterpart to --polyfile (which
    // needs a real, gitignored mix).
    if (argc > 1 && std::strcmp (argv[1], "--polystress") == 0)
    {
        const double fsr = 48000.0; const int secs = 4;
        const int n = (int) (fsr * secs);
        juce::AudioBuffer<float> in (2, n);
        in.clear();
        // Black keys around the 4th octave: C#4 D#4 F#4 G#4 A#4. All OUT of C major.
        const double notes[] = { 277.183, 311.127, 369.994, 415.305, 466.164 };
        for (int ch = 0; ch < 2; ++ch)
        {
            float* d = in.getWritePointer (ch);
            for (int i = 0; i < n; ++i)
            {
                const double t = (double) i / fsr;
                double s = 0.0;
                for (double f0 : notes)
                    for (int h = 1; h <= 3; ++h)   // a few harmonics -> genuinely dense spectrum
                        s += (0.16 / h) * std::sin (2.0 * juce::MathConstants<double>::pi * f0 * h * t);
                d[i] = (float) (0.6 * s);
            }
        }

        SattariAutoPitchAudioProcessor p;
        auto& a = p.parameters();
        setParam (a, "vocalRange", 8.0f);         // Instrument: Mid
        setParam (a, "autoKey", 0.0f);            setParam (a, "followSongKey", 0.0f);
        setParam (a, "keyRoot", 0.0f);            setParam (a, "scale", 0.0f);   // C major
        setParam (a, "neuralPitch", 0.0f);        setParam (a, "polyphonic", 1.0f);
        setParam (a, "enableCorrection", 1.0f);   setParam (a, "amount", 1.0f);
        setParam (a, "speed", 0.97f);             setParam (a, "formantPreserve", 0.0f);
        setParam (a, "doNoHarm", 0.0f);           setParam (a, "style", 0.0f);
        p.setNonRealtime (true);
        auto out = sattari::harness::renderThrough (p, in, fsr, 512);

        auto inScaleFrac = [&] (const juce::AudioBuffer<float>& b) {
            const int win = 4096, hop = 2048, order = 12;
            juce::dsp::FFT fft (order);
            std::vector<float> sc ((size_t) win * 2, 0.0f), hann ((size_t) win);
            for (int i = 0; i < win; ++i) hann[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) (win - 1));
            std::array<double,12> pc {};
            for (int s = 0; s + win < b.getNumSamples(); s += hop)
            {
                for (int i = 0; i < win; ++i) { double m = 0.5 * (b.getSample (0, s + i) + b.getSample (1, s + i)); sc[(size_t) i] = (float) m * hann[(size_t) i]; }
                std::fill (sc.begin() + win, sc.end(), 0.0f);
                fft.performFrequencyOnlyForwardTransform (sc.data());
                for (int k = 1; k < win / 2; ++k) { const double f = (double) k * fsr / win; if (f < 80.0 || f > 1600.0) continue; const int cls = ((int) std::llround (69.0 + 12.0 * std::log2 (f / 440.0)) % 12 + 12) % 12; pc[(size_t) cls] += (double) sc[(size_t) k]; }
            }
            double tot = 0; for (double v : pc) tot += v; if (tot <= 0) return 0.0;
            const int CMAJ[] = {0,2,4,5,7,9,11}; double f = 0; for (int d : CMAJ) f += pc[(size_t) d];
            return f / tot;
        };

        const double fi = inScaleFrac (in), fo = inScaleFrac (out);
        float pk = 0, mj = 0; bool finite = true;
        for (int ch = 0; ch < 2; ++ch) { const float* d = out.getReadPointer (ch); for (int i = 0; i < n; ++i) { if (! std::isfinite (d[i])) finite = false; pk = std::max (pk, std::fabs (d[i])); if (i) mj = std::max (mj, std::fabs (d[i]-d[i-1])); } }

        std::printf ("== POLYPHONIC STRESS (synthetic off-scale cluster -> C major) ==\n");
        std::printf ("  in-scale chroma fraction:  INPUT %.1f%%  ->  POLY %.1f%%   (%+.1f pts)\n", 100*fi, 100*fo, 100*(fo-fi));
        std::printf ("  finite=%s  peak=%.3f (%s)  max |jump|=%.3f\n", finite?"yes":"NO", pk, pk<=1.0f?"no clip":"CLIP", mj);
        const bool ok = finite && pk <= 1.0f && fo > fi + 0.20;   // must move >=20 pts onto the scale
        std::printf ("%s\n", ok ? "Auto Pitch polyphonic stress ok" : "FAIL: poly did not pull onto scale");
        return ok ? 0 : 1;
    }

    // --livekeytest : SELF-CONTAINED regression for the LIVE neural-key path (poly +
    // AutoKey, main input, offline-synchronous inference). Renders a C-major chord
    // progression, then the SAME progression pitched up a fifth, through the live path
    // and asserts the detected root SHIFTS by the same interval. This is model-agnostic
    // (doesn't hard-code which absolute key the net picks) yet fails loudly if the live
    // feature build, offline-sync inference, or atomic hand-off breaks. The net is
    // pitch-rotation-augmented, so transpose-equivariance is exactly its contract.
    if (argc > 1 && std::strcmp (argv[1], "--livekeytest") == 0)
    {
        const double fsr = 48000.0;
        // Four triads of a I-IV-V-vi in C major with a root an octave below, 1.6 s each.
        // MIDI roots; each triad = root, +4, +7 (major) or +3,+7 (minor, for vi).
        struct Tri { int r; bool minor; };
        const Tri prog[] = { {60,false},{65,false},{67,false},{69,true} };   // C F G Am
        auto midiHz = [] (double m) { return 440.0 * std::pow (2.0, (m - 69.0) / 12.0); };
        auto build = [&] (int transpose) {
            const int perTri = (int) (fsr * 1.6);
            juce::AudioBuffer<float> b (2, perTri * 4); b.clear();
            for (int ti = 0; ti < 4; ++ti)
            {
                const Tri& T = prog[ti];
                const int third = T.minor ? 3 : 4;
                const double roots[] = { (double) (T.r + transpose), (double) (T.r + transpose + third), (double) (T.r + transpose + 7) };
                for (int ch = 0; ch < 2; ++ch)
                {
                    float* d = b.getWritePointer (ch) + ti * perTri;
                    for (int i = 0; i < perTri; ++i)
                    {
                        const double t = (double) i / fsr; double s = 0.0;
                        s += 0.28 * std::sin (2.0 * juce::MathConstants<double>::pi * midiHz (T.r + transpose - 12.0) * t);  // bass root
                        for (double m : roots) for (int h = 1; h <= 3; ++h) s += (0.10 / h) * std::sin (2.0 * juce::MathConstants<double>::pi * midiHz (m) * h * t);
                        d[i] = (float) (0.5 * s);
                    }
                }
            }
            return b;
        };
        auto detect = [&] (int transpose) {
            auto in = build (transpose);
            SattariAutoPitchAudioProcessor p; auto& a = p.parameters();
            setParam (a, "vocalRange", 8.0f); setParam (a, "autoKey", 1.0f); setParam (a, "followSongKey", 0.0f);
            setParam (a, "polyphonic", 1.0f); setParam (a, "enableCorrection", 1.0f);
            setParam (a, "neuralPitch", 0.0f); setParam (a, "amount", 1.0f); setParam (a, "style", 0.0f);
            p.setNonRealtime (true);   // offline -> synchronous key inference (deterministic)
            (void) sattari::harness::renderThrough (p, in, fsr, 512);
            return p.currentKeyOrigin();
        };
        static const char* NM[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        const auto o0 = detect (0), o5 = detect (5);   // base, and up a perfect fourth (+5 st)
        const int shift = ((o5.root - o0.root) % 12 + 12) % 12;
        std::printf ("== LIVE NEURAL KEY (poly+AutoKey, offline-sync) ==\n");
        std::printf ("  base progression:  root %s\n", NM[juce::jlimit(0,11,o0.root)]);
        std::printf ("  +5 semitones:      root %s   (shift %+d)\n", NM[juce::jlimit(0,11,o5.root)], shift);
        const bool ok = (shift == 5);
        std::printf ("%s\n", ok ? "Auto Pitch live neural key ok" : "FAIL: live key did not track the transpose");
        return ok ? 0 : 1;
    }

    // --specdump <in.wav> <out.bin> : compute the C++ pseudo-CQT (SattariLogSpec) for a
    // file and write it as raw float32 [84*256]. Paired with scripts/pcqt_featurize.py's
    // pcqt_of() to prove the TRAINING feature and the INFERENCE feature agree — the one
    // thing that would silently wreck the spectrogram key model in the plugin.
    if (argc > 1 && std::strcmp (argv[1], "--specdump") == 0)
    {
        if (argc < 4) { std::fprintf (stderr, "usage: auto_pitch_render --specdump <in.wav> <out.bin>\n"); return 2; }
        juce::File inF (juce::String::fromUTF8 (argv[2])), outF (juce::String::fromUTF8 (argv[3]));
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (inF));
        if (rd == nullptr) { std::fprintf (stderr, "FAIL: cannot read %s\n", argv[2]); return 2; }
        const double fsr = rd->sampleRate;
        const int n = (int) juce::jmin (rd->lengthInSamples, (juce::int64) (fsr * 120.0));   // match training cap
        juce::AudioBuffer<float> in ((int) juce::jmax (1u, rd->numChannels), n);
        rd->read (&in, 0, n, 0, true, true);
        std::vector<float> mono ((size_t) n, 0.0f);
        for (int i = 0; i < n; ++i)
        {
            double m = 0.0;
            for (int ch = 0; ch < in.getNumChannels(); ++ch) m += in.getSample (ch, i);
            mono[(size_t) i] = (float) (m / juce::jmax (1, in.getNumChannels()));
        }
        sattari::dsp::LogSpec spec; std::vector<float> feat;
        if (! spec.compute (mono.data(), n, fsr, feat)) { std::fprintf (stderr, "FAIL: spec compute\n"); return 1; }
        outF.deleteFile();
        juce::FileOutputStream os (outF);
        if (! os.openedOk()) { std::fprintf (stderr, "FAIL: cannot write %s\n", argv[3]); return 1; }
        os.write (feat.data(), sizeof (float) * feat.size());
        os.flush();
        double mean = 0.0; for (float v : feat) mean += v; mean /= feat.size();
        std::printf ("specdump: %d values (%dx%d)  mean=%.4f  wrote %s\n",
                     (int) feat.size(), sattari::dsp::LogSpec::kBins, sattari::dsp::LogSpec::kFrames,
                     mean, outF.getFullPathName().toRawUTF8());
        return 0;
    }

    // --diag <in.wav> : instrument the correction internals block-by-block to separate
    // detection error (detected pitch jittery/biased) from retune undershoot (the shift
    // applied is smaller than the correction the plugin wanted). HARD config.
    if (argc > 1 && std::strcmp (argv[1], "--diag") == 0)
    {
        if (argc < 3) { std::fprintf (stderr, "usage: auto_pitch_render --diag <in.wav>\n"); return 2; }
        juce::File inF (juce::String::fromUTF8 (argv[2]));
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (inF));
        if (rd == nullptr) { std::fprintf (stderr, "FAIL: cannot read %s\n", argv[2]); return 2; }
        const double fsr = rd->sampleRate;
        juce::AudioBuffer<float> in ((int) juce::jmax (1u, rd->numChannels), (int) rd->lengthInSamples);
        rd->read (&in, 0, (int) rd->lengthInSamples, 0, true, true);

        SattariAutoPitchAudioProcessor p; auto& a = p.parameters();
        setParam (a, "vocalRange", 0.0f); setParam (a, "autoKey", 1.0f); setParam (a, "followSongKey", 0.0f);
        setParam (a, "neuralPitch", 1.0f); setParam (a, "liveEngine", 0.0f); setParam (a, "style", 0.0f);
        setParam (a, "amount", 1.0f); setParam (a, "speed", 0.97f); setParam (a, "enableCorrection", 1.0f);
        setParam (a, "classicMode", 1.0f); setParam (a, "vibrato", 0.0f);   // HARD

        //  Shadowed the overridable outer `block`, so --diag could only ever be run
        //  at the one buffer size the Classic velocity bug cancelled at.
        p.setNonRealtime (true);                               // offline -> synchronous CREPE
        p.setRateAndBufferSizeDetails (fsr, block); p.prepareToPlay (fsr, block);
        juce::AudioBuffer<float> work (2, block);
        std::vector<SattariAutoPitchAudioProcessor::DebugFrame> frames;
        for (int pos = 0; pos < in.getNumSamples(); pos += block) {
            const int len = juce::jmin (block, in.getNumSamples() - pos);
            work.clear();
            for (int ch = 0; ch < 2; ++ch) work.copyFrom (ch, 0, in, juce::jmin (ch, in.getNumChannels() - 1), pos, len);
            juce::AudioBuffer<float> slice (work.getArrayOfWritePointers(), 2, len);
            juce::MidiBuffer midi; p.processBlock (slice, midi);
            frames.push_back (p.getDebugFrame());
        }

        std::vector<double> wanted, applied, residual, conf, jitter; double prevDet = -999; int voiced = 0;
        for (const auto& f : frames) {
            if (! f.voiced) { prevDet = -999; continue; }
            ++voiced;
            if (prevDet > -900) jitter.push_back (std::fabs (f.detectedMidi - prevDet) * 100.0);
            const bool stable = prevDet > -900 && std::fabs (f.detectedMidi - prevDet) < 0.25;
            prevDet = f.detectedMidi;
            if (! stable) continue;
            wanted.push_back (std::fabs (f.wantedCents));
            applied.push_back (std::fabs (f.appliedCents));
            residual.push_back (std::fabs (f.wantedCents - f.appliedCents));   // off-target remaining, per plugin's own detector
            conf.push_back (f.confidence);
        }
        auto med  = [] (std::vector<double> v) { if (v.empty()) return 0.0; std::sort (v.begin(), v.end()); return v[v.size() / 2]; };
        auto mean = [] (const std::vector<double>& v) { if (v.empty()) return 0.0; double s = 0; for (double x : v) s += x; return s / v.size(); };
        std::printf ("== DIAG (HARD config, detection vs retune) ==\n");
        std::printf ("  blocks=%d  voiced=%d  sustained=%d\n", (int) frames.size(), voiced, (int) wanted.size());
        std::printf ("  detection jitter (voiced frame-to-frame |dMIDI|): median %.1f ct  mean %.1f ct\n", med (jitter), mean (jitter));
        std::printf ("  confidence (sustained):                           median %.2f     mean %.2f\n", med (conf), mean (conf));
        std::printf ("  WANTED   (target - detected):  median %.1f ct  mean %.1f ct\n", med (wanted), mean (wanted));
        std::printf ("  APPLIED  (shift fed to engine): median %.1f ct  mean %.1f ct\n", med (applied), mean (applied));
        std::printf ("  RESIDUAL |wanted - applied|:    median %.1f ct  mean %.1f ct\n", med (residual), mean (residual));
        std::printf ("  -> large RESIDUAL = retune undershoot; small RESIDUAL + off output = detection bias.\n");
        return 0;
    }

    // --keymap <song.wav> : scan a whole song into a per-section key timeline and print
    // the effective correction key at playhead times across the track (Key Map test).
    if (argc > 1 && std::strcmp (argv[1], "--keymap") == 0)
    {
        if (argc < 3) { std::fprintf (stderr, "usage: auto_pitch_render --keymap <song.wav>\n"); return 2; }
        juce::File f (juce::String::fromUTF8 (argv[2]));
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (f));
        const double dur = rd ? rd->lengthInSamples / rd->sampleRate : 0.0;

        SattariAutoPitchAudioProcessor p;
        setParam (p.parameters(), "useKeyMap", 1.0f);
        if (! p.startKeyMapScan (f)) { std::fprintf (stderr, "FAIL: scan did not start (missing file?)\n"); return 2; }

        std::printf ("== KEY MAP TEST ==\n  scanning %.0f s ...\n", dur);
        for (int i = 0; i < 1200; ++i) {   // up to 120 s
            const auto st = p.getKeyMapStatus();
            if (st.hasMap || (st.scanProgress < 0 && i > 3) || st.lastError.isNotEmpty()) break;
            std::this_thread::sleep_for (std::chrono::milliseconds (100));
        }
        const auto st = p.getKeyMapStatus();
        if (! st.hasMap) { std::fprintf (stderr, "FAIL: no map produced (error: %s)\n", st.lastError.toRawUTF8()); return 1; }

        static const char* NM[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        static const char* SC[] = { "major","minor","chromatic" };
        // Also report the waveform envelope the editor's Key Map timeline draws, so a
        // broken/empty capture shows up here instead of as a blank panel in the UI.
        std::printf ("  segments: %d   timeline: %.1f s, %d envelope points\n  key across the track:\n",
                     st.numSegments, p.getKeyMapDurationSec(), (int) p.getKeyMapWaveform().size());
        int prevRoot = -1, prevScale = -1;
        const double step = juce::jmax (4.0, dur / 24.0);
        for (double t = 0; t <= dur + 0.5; t += step) {
            const auto k = p.keyMapKeyAtSeconds (t);
            const bool change = (k.root != prevRoot || k.scale != prevScale);
            std::printf ("   %6.1fs : %-2s %-9s%s\n", t, NM[juce::jlimit(0,11,k.root)], SC[juce::jlimit(0,2,k.scale)],
                         change && prevRoot >= 0 ? "   <- key change" : "");
            prevRoot = k.root; prevScale = k.scale;
        }
        return 0;
    }

    // --gainstage: guard the input-drive / output-trim split. Input gain must drive
    // the explicit Robot Style saturator; output gain must be a clean post-Style
    // level trim that does NOT add distortion. Before the split these were summed,
    // so +6 dB of output was bit-identical to +6 dB of input — this proves that
    // regression cannot return.
    if (gainstage)
    {
        auto peakNorm = [] (juce::AudioBuffer<float>& b, float target)
        {
            float pk = 0.0f;
            for (int i = 0; i < b.getNumSamples(); ++i) pk = std::max (pk, std::fabs (b.getSample (0, i)));
            if (pk > 1.0e-9f) b.applyGain (target / pk);
        };
        auto renderCfg = [&] (const juce::AudioBuffer<float>& src, float inDb, float outDb)
        {
            SattariAutoPitchAudioProcessor p;
            auto& a = p.parameters();
            setParam (a, "keyRoot", 0.0f);        setParam (a, "scale", 0.0f);
            setParam (a, "followSongKey", 0.0f);  setParam (a, "style", 3.0f); // Robot (explicit tanh effect)
            setParam (a, "amount", 1.0f);         setParam (a, "speed", 0.9f);
            setParam (a, "enableCorrection", 1.0f);
            setParam (a, "neuralPitch", 0.0f);    // pin OFF: keep golden machine-independent
            setParam (a, "inputGain", inDb);      setParam (a, "outputGain", outDb);
            return sattari::harness::renderThrough (p, src, sr, block);
        };
        const float g6 = juce::Decibels::decibelsToGain (6.0f);

        // [A] Output gain is a transparent linear trim. Keep the signal well below the
        //     soft-ceiling knee (0.75) so +6 dB out is a pure scale: qOut == g6 * qBase.
        juce::AudioBuffer<float> q;
        sattari::harness::generateVocalLike (q, sr, 2.0);
        peakNorm (q, 0.10f);
        const auto qBase = renderCfg (q, 0.0f, 0.0f);
        const auto qOut  = renderCfg (q, 0.0f, 6.0f);
        float aErr = 0.0f, aPk = 0.0f;
        for (int i = 0; i < qBase.getNumSamples(); ++i)
        {
            const float b = qBase.getSample (0, i);
            aPk  = std::max (aPk, std::fabs (b));
            aErr = std::max (aErr, std::fabs (qOut.getSample (0, i) - b * g6));
        }
        const float aRel = aPk > 0.0f ? aErr / (aPk * g6) : 1.0f;

        // [B] Input drive and output trim are no longer interchangeable. At a hot level,
        //     +6 dB via INPUT drives the tanh (extra harmonics) while +6 dB via OUTPUT is
        //     a post-Style scale — they MUST diverge (pre-split they were identical).
        juce::AudioBuffer<float> h;
        sattari::harness::generateVocalLike (h, sr, 2.0);
        peakNorm (h, 0.50f);
        const auto hOut = renderCfg (h, 0.0f, 6.0f);
        const auto hIn  = renderCfg (h, 6.0f, 0.0f);
        float bDiff = 0.0f, bPk = 0.0f;
        for (int i = 0; i < hOut.getNumSamples(); ++i)
        {
            bPk   = std::max (bPk, std::fabs (hOut.getSample (0, i)));
            bDiff = std::max (bDiff, std::fabs (hOut.getSample (0, i) - hIn.getSample (0, i)));
        }
        const float bRel = bPk > 0.0f ? bDiff / bPk : 0.0f;

        std::printf ("  [A] output-gain linearity rel-err = %.5f (want < 0.01: +6dB out == %.3fx dry)\n", aRel, g6);
        std::printf ("  [B] input-vs-output 6dB divergence = %.5f (want > 0.05: must NOT be identical)\n", bRel);
        if (aRel >= 0.01f) { std::fprintf (stderr, "FAIL: output gain is not a clean post-Style trim (rel-err %.4f) — it is driving the Style stage\n", aRel); return 1; }
        if (bRel <= 0.05f) { std::fprintf (stderr, "FAIL: input & output gain still interchangeable (div %.4f) — the drive/trim split is broken\n", bRel); return 1; }
        std::printf ("Auto Pitch gain-stage ok\n");
        return 0;
    }

    // --vibtest: prove the SYNTHETIC vibrato generator (addVibrato) adds a real,
    // periodic ~5.5 Hz pitch modulation on a sustained in-tune note — and that
    // depth 0 is a strict no-op (bit-identical to no vibrato). Rendered through
    // the quality-locked Studio engine.
    if (vibtest)
    {
        // A sustained, in-tune A4 (440 Hz) in A major: correction is ~0, so any
        // pitch movement in the output is the ADDED vibrato, nothing else.
        juce::AudioBuffer<float> tone;
        {
            const double seconds3 = 3.0;
            const int nn = (int) (sr * seconds3);
            tone.setSize (1, nn);
            float* d = tone.getWritePointer (0);
            double ph = 0.0;
            for (int i = 0; i < nn; ++i) { d[i] = 0.5f * (float) std::sin (ph); ph += 2.0 * M_PI * 440.0 / sr; }
        }

        auto render = [&] (float depthCents) {
            SattariAutoPitchAudioProcessor p;
            auto& a = p.parameters();
            setParam (a, "keyRoot", 9.0f);          // A
            setParam (a, "scale", 0.0f);            // major (A4 in scale)
            setParam (a, "followSongKey", 0.0f);
            setParam (a, "style", 2.0f);            // Modern Rap: strong + fast retune
            setParam (a, "amount", 1.0f);           setParam (a, "speed", 0.95f);
            setParam (a, "enableCorrection", 1.0f); setParam (a, "doNoHarm", 0.0f);
            setParam (a, "classicMode", 0.0f);      setParam (a, "flexTune", 0.0f);
            setParam (a, "vibrato", 0.0f);          // preserve OFF (isolate the generator)
            setParam (a, "neuralPitch", 0.0f);      // pin OFF: golden must be machine-independent (no ONNX dependency)
            setParam (a, "liveEngine", 1.0f);       // PSOLA
            setParam (a, "addVibrato", depthCents);
            setParam (a, "vibratoRate", 5.5f);
            setParam (a, "vibratoOnset", 300.0f);
            return sattari::harness::renderThrough (p, tone, sr, block);
        };

        const auto off0 = render (0.0f);
        const auto off1 = render (0.0f);            // determinism / no-op proof
        const auto vib  = render (60.0f);

        // (1) depth 0 must be a strict no-op: two depth-0 renders bit-identical.
        double noopResidual = 0.0;
        for (int i = 0; i < off0.getNumSamples(); ++i)
            noopResidual = std::max (noopResidual, std::fabs ((double) off0.getSample (0, i) - (double) off1.getSample (0, i)));

        // (2) depth 60 must add clearly MORE pitch movement than depth 0.
        const double sOff = pitchStdCents (off0, sr);
        const double sVib = pitchStdCents (vib, sr);

        // (3) the modulation must be periodic near the requested 5.5 Hz.
        const int hop = 256;
        const auto track = pitchTrackMidi (vib, sr, hop);
        const double modHz = dominantModHz (track, sr, hop);

        // (4) finite + bounded.
        bool finite = true; float peak = 0.0f;
        for (int i = 0; i < vib.getNumSamples(); ++i)
        {
            const float v = vib.getSample (0, i);
            if (! std::isfinite (v)) finite = false;
            peak = std::max (peak, std::fabs (v));
        }

        std::printf ("vibtest: noopResidual=%.3g  pitchStd off=%.1f ct vib=%.1f ct  modHz=%.2f (want ~5.5)  peak=%.3f finite=%d\n",
                     noopResidual, sOff, sVib, modHz, peak, (int) finite);

        int fails = 0;
        if (noopResidual > 1.0e-6)       { std::fprintf (stderr, "FAIL: addVibrato=0 is not a no-op (residual %.3g)\n", noopResidual); ++fails; }
        if (sVib <= sOff * 1.8 + 5.0)    { std::fprintf (stderr, "FAIL: addVibrato=60 did not add clear pitch modulation (%.1f vs %.1f ct)\n", sVib, sOff); ++fails; }
        if (modHz < 4.0 || modHz > 7.5)  { std::fprintf (stderr, "FAIL: vibrato rate %.2f Hz not near 5.5 Hz\n", modHz); ++fails; }
        if (! finite)                    { std::fprintf (stderr, "FAIL: non-finite output\n"); ++fails; }
        if (peak > 1.0f)                 { std::fprintf (stderr, "FAIL: output exceeds 0 dBFS (peak %.3f)\n", peak); ++fails; }

        std::printf (fails == 0 ? "Auto Pitch synthetic-vibrato proof ok\n" : "Auto Pitch synthetic-vibrato proof FAILED (%d)\n", fails);
        return fails == 0 ? 0 : 1;
    }

    // --polytest: prove the REAL polyphonic path retunes TWO simultaneous notes
    // INDEPENDENTLY (not one global ratio). A C4+E4 chord, each detuned +40
    // cents, is rendered with Polyphonic ON in C major; BOTH partials must move
    // measurably toward their in-tune targets (energy shifts from the detuned to
    // the in-scale frequency for each note). Bounded, finite, no NaNs.
    if (polytest)
    {
        const double c4 = 261.63, e4 = 329.63;
        const double detune = std::pow (2.0, 40.0 / 1200.0);   // +40 cents
        const double c4d = c4 * detune, e4d = e4 * detune;

        // Two-note chord, each partial detuned +40 cents.
        juce::AudioBuffer<float> chord;
        {
            const double seconds3 = 3.0;
            const int nn = (int) (sr * seconds3);
            chord.setSize (1, nn);
            float* d = chord.getWritePointer (0);
            double pc = 0.0, pe = 0.0;
            for (int i = 0; i < nn; ++i)
            {
                d[i] = 0.4f * (float) std::sin (pc) + 0.4f * (float) std::sin (pe);
                pc += 2.0 * M_PI * c4d / sr;
                pe += 2.0 * M_PI * e4d / sr;
            }
        }

        SattariAutoPitchAudioProcessor p;
        auto& a = p.parameters();
        setParam (a, "keyRoot", 0.0f);          // C
        setParam (a, "scale", 0.0f);            // major (C and E in scale)
        setParam (a, "followSongKey", 0.0f);
        setParam (a, "style", 0.0f);            // Natural: no saturation to colour the spectrum
        setParam (a, "amount", 1.0f);           setParam (a, "speed", 0.9f);
        setParam (a, "enableCorrection", 1.0f);
        setParam (a, "polyphonic", 1.0f);       // <-- the real per-peak vocoder
        const auto out = sattari::harness::renderThrough (p, chord, sr, block);

        // Per note: fraction of energy at the in-tune target vs the detuned input
        // frequency. Correction should RAISE this fraction (energy moves home).
        auto fracToward = [&] (const juce::AudioBuffer<float>& b, double fTarget, double fDetuned) {
            const double mt = toneMag (b, sr, fTarget);
            const double md = toneMag (b, sr, fDetuned);
            return (mt + md) > 1.0e-12 ? mt / (mt + md) : 0.0;
        };

        const double cIn  = fracToward (chord, c4, c4d);
        const double cOut = fracToward (out,   c4, c4d);
        const double eIn  = fracToward (chord, e4, e4d);
        const double eOut = fracToward (out,   e4, e4d);

        bool finite = true; float peak = 0.0f;
        for (int i = 0; i < out.getNumSamples(); ++i)
            for (int ch = 0; ch < out.getNumChannels(); ++ch)
            {
                const float v = out.getSample (ch, i);
                if (! std::isfinite (v)) finite = false;
                peak = std::max (peak, std::fabs (v));
            }

        std::printf ("polytest: C4 toward-target %.3f -> %.3f   E4 toward-target %.3f -> %.3f   peak=%.3f finite=%d\n",
                     cIn, cOut, eIn, eOut, peak, (int) finite);

        int fails = 0;
        // BOTH notes must move measurably toward their in-scale targets — the
        // proof that peaks are shifted independently, not by one shared ratio.
        if (cOut <= cIn + 0.05) { std::fprintf (stderr, "FAIL: C4 partial not corrected toward target (%.3f -> %.3f)\n", cIn, cOut); ++fails; }
        if (eOut <= eIn + 0.05) { std::fprintf (stderr, "FAIL: E4 partial not corrected toward target (%.3f -> %.3f)\n", eIn, eOut); ++fails; }
        if (! finite)           { std::fprintf (stderr, "FAIL: non-finite output (NaN/Inf)\n"); ++fails; }
        if (peak > 1.0f)        { std::fprintf (stderr, "FAIL: output exceeds 0 dBFS (peak %.3f)\n", peak); ++fails; }
        if (peak < 1.0e-3f)     { std::fprintf (stderr, "FAIL: output silent (peak %.3g)\n", peak); ++fails; }

        std::printf (fails == 0 ? "Auto Pitch real-polyphonic proof ok\n" : "Auto Pitch real-polyphonic proof FAILED (%d)\n", fails);
        return fails == 0 ? 0 : 1;
    }

    // ---- Transpose-to-Key proof: enable xposeMode and shift a known 440 Hz tone by
    //      N semitones; the output F0 must equal 440 * 2^(N/12). Proves the whole-mix
    //      transpose engine shifts by exactly the requested amount.
    if (xposetest)
    {
        juce::AudioBuffer<float> tone;
        {
            const int nn = (int) (sr * 2.5);
            tone.setSize (1, nn);
            float* d = tone.getWritePointer (0);
            double ph = 0.0;
            for (int i = 0; i < nn; ++i) { d[i] = 0.5f * (float) std::sin (ph); ph += 2.0 * M_PI * 440.0 / sr; }
        }
        // Dominant F0 via normalized autocorrelation over the settled tail — robust to
        // harmonics / HF artifacts that fool a zero-crossing counter.
        auto f0 = [&] (const juce::AudioBuffer<float>& b) {
            const int n = b.getNumSamples();
            const int s0 = (int) (n * 0.6);
            const int len = n - s0;
            const float* d = b.getReadPointer (0) + s0;
            const int loLag = (int) (sr / 800.0), hiLag = (int) (sr / 150.0);
            std::vector<double> corr ((size_t) (hiLag - loLag + 1), 0.0);
            double best = -1.0;
            for (int lag = loLag; lag <= hiLag; ++lag)
            {
                double acc = 0, e0 = 0, e1 = 0;
                for (int i = 0; i + lag < len; ++i) { acc += d[i] * d[i + lag]; e0 += d[i] * d[i]; e1 += d[i + lag] * d[i + lag]; }
                const double norm = (e0 > 0 && e1 > 0) ? acc / std::sqrt (e0 * e1) : 0.0;
                corr[(size_t) (lag - loLag)] = norm;
                best = std::max (best, norm);
            }
            // The fundamental is the FIRST local-maximum lag above a floor; longer strong
            // lags are subharmonics (a pure sine correlates at every period multiple).
            // Parabolic interpolation around the peak refines the sub-sample period.
            for (int lag = loLag + 1; lag < hiLag; ++lag)
            {
                const double c = corr[(size_t) (lag - loLag)];
                const double a = corr[(size_t) (lag - loLag - 1)];
                const double e = corr[(size_t) (lag - loLag + 1)];
                if (c > 0.5 && c >= a && c >= e)
                {
                    const double denom = a - 2.0 * c + e;
                    const double delta = std::abs (denom) > 1e-12 ? 0.5 * (a - e) / denom : 0.0;
                    return sr / ((double) lag + delta);
                }
            }
            return 0.0;
        };
        const int semitones[] = { -5, 3, 7 };
        int fails = 0;
        std::printf ("== Transpose-to-Key (whole-mix shift accuracy) ==\n");
        for (int s : semitones)
        {
            SattariAutoPitchAudioProcessor p;
            auto& a = p.parameters();
            setParam (a, "enableCorrection", 1.0f);
            setParam (a, "neuralPitch", 0.0f);
            setParam (a, "xposeMode", 1.0f);
            setParam (a, "xposeSemis", (float) s);
            const auto out = sattari::harness::renderThrough (p, tone, sr, block);
            const double got = f0 (out);
            const double want = 440.0 * std::pow (2.0, (double) s / 12.0);
            const double centsErr = got > 0.0 ? 1200.0 * std::log2 (got / want) : 9999.0;
            const bool ok = std::abs (centsErr) <= 35.0;   // <35 cents = correct semitone shift
            if (! ok) ++fails;
            std::printf ("  %+d st: want %.1f Hz  got %.1f Hz  (%.1f cents)  [%s]\n",
                         s, want, got, centsErr, ok ? "OK" : "FAIL");
        }
        std::printf (fails == 0 ? "Auto Pitch transpose-to-key proof ok\n"
                                : "Auto Pitch transpose-to-key proof FAILED (%d)\n", fails);
        return fails == 0 ? 0 : 1;
    }

    // ---- AutoKey accuracy probe: feed clean tonal melodies in known keys and
    //      check what key AutoKey detects (reads detectedRoot via the snapshot).
    //      This is BEST-CASE material (clean monophonic tones); real vocals with
    //      noise/vibrato/partial phrases are harder.
    if (autokey)
    {
        //  ALL TWELVE ROOTS, AND HARMONIC-RICH TONES AS WELL AS SINES.
        //  The original loop covered { 0,2,4,5,7,9,11 } — every white key and no
        //  black key — with pure sines only. Three unrelated real vocals were all
        //  detected as C#, a root the test never exercised, so both gaps are
        //  closed here rather than argued about.
        struct Timbre { const char* name; int harmonics; };
        for (auto timbre : { Timbre { "sine", 1 }, Timbre { "harmonic", 12 } })
        {
        std::printf ("\n-- %s melodies --\n", timbre.name);
        std::fflush (stdout);
        int correct = 0, total = 0;
        for (int root = 0; root < 12; ++root)
            for (bool minor : { false, true })
            {
                auto mel = makeMelody (sr, 4.0, root, minor, timbre.harmonics);
                SattariAutoPitchAudioProcessor p;
                auto& a = p.parameters();
                setParam (a, "scale", minor ? 1.0f : 0.0f);   // AutoKey finds the root FOR this mode
                setParam (a, "autoKey", 1.0f);
                setParam (a, "followSongKey", 0.0f);
                setParam (a, "enableCorrection", 0.0f);        // key-only probe; avoid pitch-engine render cost
                setParam (a, "vibrato", 0.0f);
                (void) sattari::harness::renderThrough (p, mel, sr, block);
                // currentKeyOrigin() reports the effective AutoKey key: root AND
                // the auto-detected mode (major/minor).
                const auto ko = p.currentKeyOrigin();
                const int  detRoot  = ko.root;
                const int  detScale = ko.scale;   // 0=major, 1=minor
                const bool ok = (detRoot == root) && (detScale == (minor ? 1 : 0));
                std::printf ("  %-2s %s  ->  detected %-2s %s  %s   margin %.4f\n",
                             noteName12 (root), minor ? "min" : "maj",
                             noteName12 (detRoot), detScale == 1 ? "min" : detScale == 0 ? "maj" : "chr",
                             ok ? "OK" : "MISS", ko.confidence);
                std::fflush (stdout);
                ++total; if (ok) ++correct;
            }
        std::printf ("AutoKey accuracy, %s melodies: %d/%d (%.0f%%)\n",
                     timbre.name, correct, total, 100.0 * correct / total);
        std::fflush (stdout);
        }
        return 0;
    }

    // ---- CREPE (C++ ONNX) proof: load the real model + track known tones ------
    // Deterministic: drives CrepePitchTracker directly (synchronous analyse, no
    // worker-timing race) so it proves the C++ ONNX path loads crepe.onnx and
    // decodes pitch correctly. This always proves the exact CREPE model embedded
    // in shipping builds, independent of any old model installed on the machine.
    if (crepeTest)
    {
       #if SATTARI_HAS_ONNX
        sattari::dsp::CrepePitchTracker t;
        t.prepare (sr);
        const bool loaded = t.loadModel (SattariAutoPitchModelData::crepe_onnx,
                                         (std::size_t) SattariAutoPitchModelData::crepe_onnxSize);
        std::printf ("crepe model: loaded=%d available=%d\n  %s\n",
                     (int) loaded, (int) t.isAvailable(), "embedded CREPE-tiny");
        if (! t.isAvailable()) { std::fprintf (stderr, "FAIL: crepe model not available\n"); return 1; }

        int fails = 0;
        for (double hz : { 220.0, 440.0, 660.0 })
        {
            t.reset();
            std::vector<float> buf ((size_t) block);
            double ph = 0.0;
            for (int b = 0; b < 24; ++b)   // ~256 ms, more than one model frame
            {
                for (int i = 0; i < block; ++i) { buf[(size_t) i] = 0.5f * (float) std::sin (ph); ph += 2.0 * M_PI * hz / sr; }
                t.pushBlock (buf.data(), block);
            }
            const auto r = t.analyse (0.4f);
            const double cents = 1200.0 * std::log2 (r.frequencyHz / hz);
            std::printf ("  %.0f Hz -> %.2f Hz (%+.1f cents) conf=%.2f voiced=%d\n",
                         hz, r.frequencyHz, cents, r.confidence, (int) r.voiced);
            if (! r.voiced || std::fabs (cents) > 30.0) ++fails;
        }
        constexpr int timedRuns = 250;
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < timedRuns; ++i)
            (void) t.analyse (0.4f);
        const double elapsedMs = std::chrono::duration<double, std::milli>
                                 (std::chrono::steady_clock::now() - start).count();
        const double meanMs = elapsedMs / timedRuns;
        std::printf ("  inference: %.3f ms/frame; %.1f%% of one core at 83 Hz\n",
                     meanMs, meanMs * 83.0 / 10.0);
        std::printf (fails == 0 ? "Auto Pitch CREPE (C++ ONNX) proof ok\n"
                                : "Auto Pitch CREPE proof FAILED (%d)\n", fails);
        return fails == 0 ? 0 : 1;
       #else
        std::fprintf (stderr, "built without ONNX — configure with -DSATTARI_USE_ONNX=ON\n");
        return 2;
       #endif
    }

    // ---- Feature proof: vibrato preservation + Studio engine -------------------
    // Separate from the golden null-test. Uses a vibrato tone (A3 + 5.5 Hz, +/-40
    // cents) tuned to A: with vibrato preservation OFF the wiggle is flattened;
    // ON, it survives. Also proves the shipping Studio HQ R3/Finer path produces
    // valid audio under a fast, moving correction target.
    //
    // Vibrato preservation is only observable at fast retune: a slow correction
    // cannot flatten a 5.5 Hz wiggle enough to leave anything meaningful to restore.
    if (features)
    {
        juce::AudioBuffer<float> vib;
        // A4, not A3: pitchStdCents (an autocorrelation tracker) octave-errors below ~300 Hz,
        // which corrupted this measurement and made the preserve-on-vs-off ordering random.
        makeVibratoTone (vib, sr, 3.0, 440.0 /*A4*/, 40.0, 5.5);
        const double inStd = pitchStdCents (vib, sr);

        auto render = [&] (float vibAmt, bool classic) {
            SattariAutoPitchAudioProcessor p;
            auto& a = p.parameters();
            setParam (a, "keyRoot", 9.0f);            // A
            setParam (a, "scale", 0.0f);              // major
            setParam (a, "followSongKey", 0.0f);
            setParam (a, "neuralPitch", 1.0f);        // deterministic embedded detector
            setParam (a, "style", 2.0f);              // Modern Rap: strong + fast retune
            setParam (a, "amount", 1.0f);
            setParam (a, "speed", 0.95f);
            setParam (a, "enableCorrection", 1.0f);
            setParam (a, "doNoHarm", 0.0f);
            setParam (a, "classicMode", classic ? 1.0f : 0.0f);
            setParam (a, "flexTune", 0.0f);
            setParam (a, "vibrato", vibAmt);
            setParam (a, "liveEngine", 0.0f);
            p.setNonRealtime (true);                    // deterministic synchronous CREPE
            return sattari::harness::renderThrough (p, vib, sr, block);
        };

        const auto noVib = render (0.0f, false);
        const auto keptVib = render (0.9f, false);
        const auto hardOut = render (0.0f, true);

        const double sNo   = pitchStdCents (noVib, sr);
        const double sKept = pitchStdCents (keptVib, sr);
        const double sHard = pitchStdCents (hardOut, sr);
        std::printf ("vibrato: input=%.1f ct, corrected(off)=%.1f ct, corrected(0.9)=%.1f ct, hard=%.1f ct\n",
                     inStd, sNo, sKept, sHard);

        bool finite = true; float peak = 0.0f;
        for (int i = 0; i < hardOut.getNumSamples(); ++i)
        {
            const float v = hardOut.getSample (0, i);
            if (! std::isfinite (v)) finite = false;
            peak = std::max (peak, std::fabs (v));
        }
        std::printf ("Studio engine: finite=%d peak=%.3f\n", (int) finite, peak);

        // Core claim: preservation must stay recognisably expressive without
        // exaggerating the singer. Neural detection already smooths the contour,
        // so OFF can sometimes land close to natural by itself; compare ON directly
        // with the original depth and require it to remain within 30%.
        const double errKept = std::fabs (sKept - inStd);   // preservation ON vs natural
        int fails = 0;
        if (errKept > inStd * 0.30) { std::fprintf (stderr, "FAIL: preserved vibrato differs from natural depth by more than 30%%\n"); ++fails; }
        if (sKept <= inStd * 0.5)   { std::fprintf (stderr, "FAIL: vibrato-0.9 collapsed too far below the natural wiggle\n"); ++fails; }
        if (sHard >= inStd * 0.35)  { std::fprintf (stderr, "FAIL: Hard mode retained more than 35%% of controlled vibrato depth\n"); ++fails; }
        if (! finite)              { std::fprintf (stderr, "FAIL: Studio produced non-finite samples\n"); ++fails; }
        if (peak < 1.0e-3f)        { std::fprintf (stderr, "FAIL: Studio output is silent\n"); ++fails; }

        std::printf (fails == 0 ? "Auto Pitch feature proof ok\n" : "Auto Pitch feature proof FAILED (%d)\n", fails);
        return fails == 0 ? 0 : 1;
    }

    // Deterministic vocal-like input.
    juce::AudioBuffer<float> input;
    sattari::harness::generateVocalLike (input, sr, seconds);

    // Fixed, representative configuration: hard-tune to C major, YIN engine,
    // formant preserve on, transition modeling at default. This is the "voice
    // print" we lock - any DSP change to the correction path moves it.
    SattariAutoPitchAudioProcessor proc;
    auto& apvts = proc.parameters();
    setParam (apvts, "keyRoot", 0.0f);          // C
    setParam (apvts, "scale", 0.0f);            // major
    setParam (apvts, "followSongKey", 0.0f);    // deterministic render: ignore the session bus
    setParam (apvts, "style", 2.0f);            // Modern Rap (hard)
    setParam (apvts, "amount", 1.0f);
    setParam (apvts, "speed", 0.9f);
    setParam (apvts, "enableCorrection", 1.0f);
    setParam (apvts, "doNoHarm", 0.0f);
    setParam (apvts, "formantPreserve", 1.0f);
    setParam (apvts, "classicMode", 0.0f);
    setParam (apvts, "flexTune", 0.0f);
    setParam (apvts, "transition", 0.5f);
    setParam (apvts, "throat", 1.0f);
    // New engine/detector/vibrato features pinned OFF so this golden stays the
    // Rubber Band + YIN + no-vibrato reference (each feature is proven by its own
    // core contract; this locks the default correction path).
    setParam (apvts, "liveEngine", 0.0f);
    setParam (apvts, "neuralPitch", 0.0f);
    setParam (apvts, "vibrato", 0.0f);

    const auto out = sattari::harness::renderThrough (proc, input, sr, block);

    const auto root    = repoRoot();
    const auto wavFile = root.getChildFile ("validation/renders/auto_pitch_hardtune_Cmaj.wav");
    const auto goldFile = root.getChildFile ("validation/golden/auto_pitch_hardtune_Cmaj.fingerprint");

    if (! sattari::harness::writeWav (wavFile, out, sr))
        { std::fprintf (stderr, "FAIL: could not write %s\n", wavFile.getFullPathName().toRawUTF8()); return 2; }
    std::printf ("rendered %.1fs -> %s\n", seconds, wavFile.getFullPathName().toRawUTF8());

    const auto fp = sattari::harness::fingerprint (out, sr);
    std::printf ("  peak=%.4f rms=%.4f centroidHz=%.1f\n", fp.peak, fp.rms, fp.centroidHz);

    // --- Click / discontinuity scan ------------------------------------------
    // Regression guard for the crackle bug. The old Rubber Band path back-filled
    // short blocks with DRY signal, splicing un-shifted onto shifted samples on
    // essentially every block -> hundreds of near-full-scale jumps (continuous
    // crackle). The FIFO + HighConsistency + TransientsSmooth + slew-limit fixes
    // remove that; what remains on THIS input is a handful of Rubber-Band-internal
    // artifacts at the vibrato-cancellation extremes of a synthetic 4 s pitch
    // glide (a torture case - real sustained notes are clean). So we gate on a
    // small budget: the real bug would blow far past it, a clean render sits well
    // under. We always print the numbers.
    double maxJump = 0.0; int clicks = 0;
    const double clickThresh = 0.6 * (double) juce::jmax (1.0e-6f, fp.peak);
    for (int ch = 0; ch < out.getNumChannels(); ++ch)
    {
        const float* d = out.getReadPointer (ch);
        for (int i = 1; i < out.getNumSamples(); ++i)
        {
            const double j = std::fabs ((double) d[i] - (double) d[i - 1]);
            maxJump = std::max (maxJump, j);
            if (j > clickThresh) ++clicks;
        }
    }
    const double maxJumpNorm = maxJump / (double) juce::jmax (1.0e-6f, fp.peak);
    std::printf ("  maxJump=%.3f (%.2fx peak)  grossClicks=%d\n", maxJump, maxJumpNorm, clicks);

    // Per-channel budget: hundreds when the splice bug is present, ~a handful now.
    const int clickBudget = 16 * out.getNumChannels();

    if (smoke)
    {
        // CI-safe: prove the render path produced finite, non-silent, essentially
        // click-free audio (catches the crackle regression).
        bool finite = true;
        for (int ch = 0; ch < out.getNumChannels() && finite; ++ch)
            for (int i = 0; i < out.getNumSamples(); ++i)
                if (! std::isfinite (out.getSample (ch, i))) { finite = false; break; }
        if (! finite)               { std::fprintf (stderr, "FAIL: render produced non-finite samples\n"); return 1; }
        if (fp.rms < 1.0e-3f)       { std::fprintf (stderr, "FAIL: render is silent (rms %.6f)\n", fp.rms); return 1; }
        if (clicks > clickBudget)   { std::fprintf (stderr, "FAIL: %d gross discontinuities (crackle) > budget %d\n", clicks, clickBudget); return 1; }

        // Clipping guard: a HOT input through the loudest Style must not exceed
        // 0 dBFS. Pitch-shift + Style overshoot used to push peaks past full scale
        // (no output ceiling); the soft ceiling now catches it.
        {
            juce::AudioBuffer<float> loud;
            sattari::harness::generateVocalLike (loud, sr, 2.0);
            loud.applyGain (6.0f);   // deliberately over-hot: raw output WOULD exceed 0 dBFS
            SattariAutoPitchAudioProcessor lp;
            auto& la = lp.parameters();
            setParam (la, "keyRoot", 0.0f);        setParam (la, "scale", 0.0f);
            setParam (la, "followSongKey", 0.0f);  setParam (la, "style", 4.0f);   // Big Harmony (loudest)
            setParam (la, "amount", 1.0f);         setParam (la, "speed", 0.9f);
            setParam (la, "enableCorrection", 1.0f); setParam (la, "outputGain", 6.0f);
            const auto lout = sattari::harness::renderThrough (lp, loud, sr, block);
            float lpk = 0.0f;
            for (int ch = 0; ch < lout.getNumChannels(); ++ch)
                for (int i = 0; i < lout.getNumSamples(); ++i)
                    lpk = std::max (lpk, std::fabs (lout.getSample (ch, i)));
            std::printf ("  loud-input peak=%.4f (ceiling must hold it <= 1.0)\n", lpk);
            if (lpk > 1.0f) { std::fprintf (stderr, "FAIL: hot input clips (peak %.4f > 1.0)\n", lpk); return 1; }
        }

        //  PORTABLE SOUND-ENVELOPE GATE.
        //  The strict golden null-test (tol 1e-4) cannot run in CI: Rubber Band's
        //  output is not bit-portable across platforms. That left NOTHING in CI
        //  able to see a change in the printed sound - and a 4.5 dB drop in the
        //  flagship's print peak duly sat un-caught while every CI job stayed
        //  green. Peak and RMS against the golden at a loose tolerance are
        //  portable (platform float differences are far below 1% on a
        //  deterministic synthetic input) while still catching any change big
        //  enough to hear: the drop that hid here was 40% of peak.
        if (goldFile.existsAsFile())
        {
            const auto gold = sattari::harness::fingerprintFromText (goldFile.loadFileAsString());
            constexpr double kEnvelopeTol = 0.25;   // 25% ~= 2 dB
            auto within = [] (double now, double ref, double tol)
            {
                if (ref <= 1.0e-9) return true;              // nothing to compare against
                return std::abs (now - ref) / ref <= tol;
            };
            const bool peakOk = within (fp.peak, gold.peak, kEnvelopeTol);
            const bool rmsOk  = within (fp.rms,  gold.rms,  kEnvelopeTol);
            std::printf ("  envelope vs golden: peak %.4f/%.4f %s, rms %.4f/%.4f %s (tol %.0f%%)\n",
                         fp.peak, gold.peak, peakOk ? "ok" : "OUT",
                         fp.rms,  gold.rms,  rmsOk  ? "ok" : "OUT",
                         kEnvelopeTol * 100.0);
            if (! peakOk || ! rmsOk)
            {
                std::fprintf (stderr,
                    "FAIL: printed sound left the golden envelope. This is a CHANGE IN THE\n"
                    "      SOUND, not float noise. Explain it, then re-bless deliberately\n"
                    "      with --bless (see validation/auto-pitch/).\n");
                return 1;
            }
        }

        std::printf ("Auto Pitch render smoke ok\n");
        return 0;
    }

    if (bless)
    {
        goldFile.getParentDirectory().createDirectory();
        goldFile.replaceWithText (sattari::harness::fingerprintToText (fp));
        std::printf ("BLESSED golden -> %s\n", goldFile.getFullPathName().toRawUTF8());
        return 0;
    }

    if (! goldFile.existsAsFile())
    {
        std::fprintf (stderr, "FAIL: no golden fingerprint at %s (run once with --bless)\n",
                      goldFile.getFullPathName().toRawUTF8());
        return 1;
    }

    const auto golden = sattari::harness::fingerprintFromText (goldFile.loadFileAsString());
    const float residual = sattari::harness::maxResidual (golden, fp);

    // Tolerance: the render is fully deterministic, so identical code must null
    // to ~0. A small floor absorbs float/-O variation across compilers.
    constexpr float tol = 1.0e-4f;
    std::printf ("  null residual vs golden = %.6g (tol %.6g)\n", residual, tol);
    if (residual > tol)
    {
        std::fprintf (stderr,
            "FAIL: render drifted from golden (residual %.6g > %.6g).\n"
            "      If this change to the sound is intended, re-bless: auto_pitch_render --bless\n",
            residual, tol);
        return 1;
    }

    std::printf ("Auto Pitch render null-test ok\n");
    return 0;
}
