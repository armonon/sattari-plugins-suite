#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// The two exports that write a folder: mix stems, and an Ableton Live project.
//
// STEMS. One 32-bit float WAV per lane, every file starting with the mix and ending
// with it. The master level and the master filter/space are applied to each stem:
// they are linear, so the stems still add up. Auto master and the limiter are not:
// both react to the whole mix, so no single stem can carry them. "Mix before limiter"
// is written beside the stems and the job measures the stems' sum against it.
//
// LIVE SET. Every block keeps its own clip, at its place, warped to the performed
// tempo, with up to 8 bars of the track on either side to pull it out into. A
// performed level move becomes volume automation on the track; block fades become
// clip fades. EQ and filter moves are rendered into the audio. A block with echo or
// reverb is rendered whole, level and tail included, because those follow the level.
// Nothing of the master is in it.
// ─────────────────────────────────────────────────────────────────────────────

#include "AbletonSet.h"
#include "ArrangementMixdownJob.h"
#include "SharePage.h"

namespace stemdeck::offline
{
// Everything one render needs apart from where it goes.
struct RenderSource
{
    std::vector<MixdownClip> clips;
    std::vector<MidiClipPlayer::SourceNote> notes;
    std::vector<MidiClipPlayer::SourceExpression> expression;
    std::vector<MidiClipPlayer::LaneInstrument> instruments;
    std::vector<MidiClipPlayer::LaneAutomation> automation;
    std::array<float, MidiClipPlayer::numLanes> gains {};
    double midiBpm = 120.0;
    MixdownMasterSettings master;
};

struct FolderExportResult
{
    bool ok = false, cancelled = false;
    juce::File folder, mainFile;               // what to show; the .als for a Live set
    int files = 0, leftOut = 0;                // stems, or clips; silent lanes not written
    double sumErrorDb = 0.0;                   // stems only: their sum against the mix before the limiter
    double seconds = 0.0;
    double lufs = -300.0, truePeakDb = -300.0; // share page only: the mix as written
    juce::String problem;
};

struct StemExport
{
    struct Lane { juce::String name; RenderSource source; };
    juce::File folder;                         // must not exist yet: a failed export deletes it
    juce::String title;
    double sampleRate = 48000.0;
    RenderSource mix;                          // every lane, with the mix's own master settings
    std::vector<Lane> lanes;
    juce::String masterNote;                   // what of the master is not in the stems
};

struct LiveSetExport
{
    struct Block                               // one clip of the set
    {
        juce::String name;
        juce::Colour colour;
        RenderSource source;                   // timeline moved so that the file starts at zero
        double fileStart = 0.0;                // timeline seconds of the file's first sample
        double start = 0.0, end = 0.0;         // timeline seconds heard; end <= start = the whole file
        double fadeIn = 0.0, fadeOut = 0.0;
        float gain = 1.0f;
        ableton::WarpMode warp = ableton::WarpMode::complex;
        std::vector<std::pair<double, float>> volume;   // timeline seconds, fader gain; empty = 0 dB
    };
    struct Lane { juce::String name; juce::Colour colour; std::vector<Block> blocks; };
    juce::File folder;                         // must not exist yet
    juce::String title;
    double sampleRate = 48000.0;
    std::vector<std::pair<double, double>> tempo;       // performed: seconds, bpm
    std::vector<Lane> lanes;                   // blocks that overlap are moved to a second track
    std::vector<std::pair<double, juce::String>> markers;
};

// SHARE PAGE (SharePage.h). The finished mix, master and limiter included, as one
// compressed file, beside a web page that plays it and shows the tracks and stem rows.
struct ShareExport
{
    juce::File folder;                         // must not exist yet
    double sampleRate = 48000.0;
    RenderSource mix;                          // every lane, with the mix's own master settings
    share::Mix page;                           // title, tracks and rows; the job fills in the audio, length and level
};

// Fewer points for the same line, within `tolerance`, then enough of them on long
// slopes that a host which curves between points stays close to it.
std::vector<std::pair<double, float>> tidiedCurve (const std::vector<std::pair<double, float>>&, float tolerance = 0.002f, float longestStep = 0.04f);

juce::ThreadPoolJob* makeStemExportJob (StemExport, std::shared_ptr<ExportControl>, std::function<void (FolderExportResult)> onDone);
juce::ThreadPoolJob* makeLiveSetExportJob (LiveSetExport, std::shared_ptr<ExportControl>, std::function<void (FolderExportResult)> onDone);
juce::ThreadPoolJob* makeShareExportJob (ShareExport, std::shared_ptr<ExportControl>, std::function<void (FolderExportResult)> onDone);
} // namespace stemdeck::offline
