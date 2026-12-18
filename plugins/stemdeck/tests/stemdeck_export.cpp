// SessionExport check: render a session, write a WAV, read it back and confirm it
// matches the rendered buffer; and generate a tracklist + .cue whose timestamps
// come from the deckLoad events.
#include "SessionExport.h"
#include "SessionCapture.h"
#include <iostream>
#include <string>
#include <cmath>
#include <memory>

using namespace stemdeck::session;

namespace
{
int fails = 0;
void check (bool ok, const std::string& what)
{
    std::cout << "  " << (ok ? "OK  " : "FAIL") << "  " << what << "\n";
    if (! ok) ++fails;
}

juce::AudioBuffer<float> sineTrack (double sr, double secs, double hz)
{
    const int n = (int) (sr * secs);
    juce::AudioBuffer<float> b (2, n);
    for (int i = 0; i < n; ++i)
    {
        const float v = 0.4f * std::sin (2.0f * juce::MathConstants<float>::pi * (float) hz * (float) i / (float) sr);
        b.setSample (0, i, v); b.setSample (1, i, v);
    }
    return b;
}
} // namespace

int main()
{
    const double SR = 48000.0;
    auto track = sineTrack (SR, 40.0, 300.0);
    SessionRenderer::AudioProvider provider = [&] (const juce::String&, double& r) { r = SR; return &track; };

    // Two tracks entering at beats 0 and 32.
    SessionCapture cap; cap.begin (SR, 124.0);
    cap.recordDeckLoad (0, { "A", "/music/first-track.wav",  "ha", 40, 124, 0, 0, false }, 0.0);
    cap.recordParam (0, "fader", 1.0, 0.0);
    cap.recordTransport (0, TransportKind::play, 0.0, 0.0);
    cap.recordDeckLoad (1, { "B", "/music/second-track.wav", "hb", 40, 126, 0, 0, false }, 32.0);
    cap.recordParam (1, "fader", 1.0, 32.0);
    cap.recordTransport (1, TransportKind::play, 0.0, 32.0);
    cap.recordTransport (0, TransportKind::pause, 0.0, 48.0);
    cap.recordTransport (1, TransportKind::pause, 0.0, 48.0);
    const auto s = cap.session();

    // ── WAV: render, write, read back, compare ──────────────────────────────────
    {
        const auto ref = SessionRenderer::render (s, provider);
        const auto wavFile = juce::File::getSpecialLocation (juce::File::tempDirectory)
                               .getChildFile ("stemdeck_export_" + juce::String (juce::Time::currentTimeMillis()) + ".wav");
        check (SessionExport::renderToWav (s, provider, wavFile, 24), "renderToWav writes a file");
        check (wavFile.existsAsFile() && wavFile.getSize() > 1000, "WAV exists and is non-trivial");

        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (wavFile));
        check (rd != nullptr, "WAV is readable");
        if (rd != nullptr)
        {
            check ((int) rd->numChannels == 2 && std::abs ((double) rd->sampleRate - SR) < 1.0, "WAV has 2ch @ 48k");
            check (std::abs ((juce::int64) rd->lengthInSamples - ref.getNumSamples()) <= 1, "WAV length == rendered length");
            juce::AudioBuffer<float> back (2, (int) rd->lengthInSamples);
            rd->read (&back, 0, (int) rd->lengthInSamples, 0, true, true);
            double maxErr = 0.0;
            const int n = juce::jmin (back.getNumSamples(), ref.getNumSamples());
            for (int i = 0; i < n; ++i)
                maxErr = juce::jmax (maxErr, (double) std::abs (back.getSample (0, i) - ref.getSample (0, i)));
            check (maxErr < 1.0e-4, "WAV read-back matches render within 24-bit quantisation");
        }
        wavFile.deleteFile();
    }

    // ── Tracklist: mm:ss + name from deckLoad events ────────────────────────────
    {
        const auto tl = SessionExport::tracklist (s);
        // beat 0 -> 00:00 ; beat 32 @124 = 15.48s -> 00:15
        check (tl.contains ("00:00") && tl.contains ("first-track.wav"), "tracklist: first track at 00:00");
        check (tl.contains ("00:15") && tl.contains ("second-track.wav"), "tracklist: second track at 00:15 (beat 32 @124)");
    }

    // ── Cue sheet: valid structure + INDEX timestamps ───────────────────────────
    {
        const auto cue = SessionExport::cueSheet (s, "mix.wav");
        check (cue.contains ("FILE \"mix.wav\" WAVE"), "cue: FILE line");
        check (cue.contains ("TRACK 01 AUDIO") && cue.contains ("TRACK 02 AUDIO"), "cue: two TRACK entries");
        check (cue.contains ("INDEX 01 00:00:00"), "cue: track 1 index at 00:00:00");
        check (cue.contains ("INDEX 01 00:15"), "cue: track 2 index near 00:15");
        check (cue.contains ("first-track.wav") && cue.contains ("second-track.wav"), "cue: titles present");
    }

    // ── Handovers worked out from the arrangement, not from when tracks were loaded ──
    {
        const auto near = [] (double a, double b) { return std::abs (a - b) < 0.06; };
        // A fades out 60-76 while B fades in 60-76: they cross at 68.
        std::vector<HeardBlock> blocks {
            { "Ann - First \"Cut\"", 0.0, 76.0, 0.0, 16.0, 1.0f, {} },
            { "Second_Song", 60.0, 200.0, 16.0, 0.0, 1.0f, {} } };
        auto t = MixTracklist::from (blocks);
        check (t.entries.size() == 2 && near (t.entries[0].seconds, 0.0) && near (t.entries[1].seconds, 68.0), "handover: a crossfade counts from where the new track is louder");
        check (t.entries[0].artist == "Ann" && t.entries[1].title == "Second Song" && t.entries[1].artist.isEmpty(), "handover: artist and title from the file name");
        // Stems: B has drums and bass from 100, the vocal only at 140. Third stem of four decides.
        blocks.clear();
        for (int s2 = 0; s2 < 4; ++s2)
        {
            const double swap = s2 == 0 ? 140.0 : s2 == 3 ? 120.0 : 100.0;
            blocks.push_back ({ "A", 0.0, swap, 0.0, 0.0, 0.25f, {} });
            blocks.push_back ({ "B", swap, 240.0, 0.0, 0.0, 0.25f, {} });
        }
        t = MixTracklist::from (blocks);
        check (t.entries.size() == 2 && near (t.entries[1].seconds, 120.0) && near (t.entries[1].heardFrom, 100.0), "handover: with stems, when the new track has most of them");
        // A two-second tease is not a handover, and an acapella under A never leads.
        t = MixTracklist::from ({ { "A", 0.0, 100.0, 0.0, 0.0, 1.0f, { { 0.0, 1.0f }, { 49.9, 1.0f }, { 50.0, 0.0f }, { 52.0, 0.0f }, { 52.1, 1.0f } } },
                                  { "B", 50.0, 52.0, 0.0, 0.0, 1.0f, {} }, { "C", 20.0, 40.0, 0.0, 0.0, 0.25f, {} } });
        check (t.entries.size() == 1 && t.alsoHeard.size() == 1 && t.alsoHeard[0] == "C", "handover: a short tease and a layer are not listed as handovers");

        TrackEntry a = MixTracklist::named ("Ann - First \"Cut\""); a.seconds = 3.0;
        TrackEntry b; b.title = "Late"; b.seconds = 6059.9999;       // 100:59.9999 must carry, not print :60 or frame 75
        const auto cue = SessionExport::cueSheet ({ a, b }, "my mix.wav", "My mix");
        check (cue.contains ("TITLE \"First 'Cut'\"") && cue.contains ("PERFORMER \"Ann\""), "cue: quotes are made safe, performer written");
        check (cue.contains ("INDEX 01 00:00:00") && cue.contains ("INDEX 01 101:00:00"), "cue: track 1 starts with the file, frames carry over");
        check (SessionExport::tracklist ({ a, b }).contains ("1:41:00  Late"), "tracklist: past an hour, rounded as the cue sheet rounds");
    }

    std::cout << (fails == 0 ? "EXPORT_OK" : "EXPORT_FAIL (" + std::to_string (fails) + ")") << "\n";
    return fails == 0 ? 0 : 1;
}
