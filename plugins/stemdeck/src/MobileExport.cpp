#include "MobileExport.h"
#include "AbletonSet.h"
#include "MobileStreamingZip.h"
#include <cmath>

namespace stemdeck::mobile
{
juce::Result createAbletonArchive (const std::vector<AbletonLane>& lanes, double bpm,
                                   const juce::String& title, const juce::File& directory,
                                   juce::File& archive)
{
    if (lanes.empty() || lanes.size() > 64) return juce::Result::fail ("Export needs between 1 and 64 rendered audio lanes.");
    if (! std::isfinite (bpm) || bpm < 20 || bpm > 999) return juce::Result::fail ("Set a project tempo from 20 to 999 BPM before exporting to Ableton.");
    ableton::Set set; set.bpm = bpm;
    if (directory.createDirectory().failed()) return juce::Result::fail ("Could not create the export folder.");
    const auto staging = directory.getChildFile (juce::Uuid().toString()); staging.createDirectory();
    struct Cleanup { juce::File file; ~Cleanup() { file.deleteRecursively(); } } cleanup { staging };
    std::vector<ZipSource> zip; juce::int64 totalBytes = 0; juce::AudioFormatManager formats; formats.registerBasicFormats();
    auto projectName = juce::File::createLegalFileName (title.trim()).substring (0, 80); if (projectName.isEmpty()) projectName = "Songboard Session";
    for (size_t i = 0; i < lanes.size(); ++i)
    {
        const auto& lane = lanes[i];
        if (! lane.audio.hasFileExtension ("wav")) return juce::Result::fail ("Ableton lanes must be rendered as WAV audio.");
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (lane.audio));
        if (! reader || reader->lengthInSamples <= 0 || ! std::isfinite (reader->sampleRate) || reader->sampleRate < 8000 || reader->numChannels > 2)
            return juce::Result::fail ("A rendered lane is missing or unreadable: " + lane.name);
        totalBytes += lane.audio.getSize(); if (totalBytes >= (juce::int64) std::numeric_limits<juce::uint32>::max()) return juce::Result::fail ("This Ableton export exceeds the ZIP format size limit.");
        const auto name = lane.name.isNotEmpty() ? lane.name.substring (0, 100) : "Audio " + juce::String ((int)i+1);
        const auto filename = juce::String ((int)i+1).paddedLeft ('0', 2) + "-" + juce::File::createLegalFileName (name) + ".wav";
        const auto relative = "Samples/Imported/" + filename;
        zip.push_back ({ lane.audio, projectName + "/" + relative });
        const auto seconds = (double) reader->lengthInSamples / reader->sampleRate, beats = seconds*bpm/60;
        // Rendered performed lanes stay unwarped to preserve their exact timing.
        ableton::Clip clip;
        clip.name = name; clip.relativePath = relative; clip.colour = lane.colour;
        clip.lengthSamples = reader->lengthInSamples; clip.sampleRate = reader->sampleRate;
        clip.end = beats; clip.sourceEnd = clip.sourceLength = seconds;
        clip.warpMarkers = { { 0.0, 0.0 }, { seconds, beats } };
        set.tracks.push_back ({ name, lane.colour, lane.muted, { std::move (clip) }, {} });
    }
    const auto setFile = staging.getChildFile (projectName + ".als");
    if (const auto written = ableton::writeSet (set, setFile); written.failed()) return written;
    zip.push_back ({ setFile, projectName + "/" + setFile.getFileName() });
    const auto readme = staging.getChildFile ("Read me.txt");
    readme.replaceWithText ("Sattari Songboard arrangement export\n\nOpen the .als file in Ableton Live 12. All lane WAVs begin at timeline zero. Clip edits, gain and fades are rendered into the audio supplied by Songboard. Clips are unwarped to preserve performed timing. No Songboard plug-in device chains are recreated in Live. Keep Samples beside the Set.\n");
    zip.push_back ({ readme, projectName + "/Read me.txt" });
    const auto target = directory.getNonexistentChildFile (projectName + " - Ableton", ".zip");
    const auto required = streamingZipSize (zip);
    if (required < 0) return juce::Result::fail ("This Ableton export exceeds the ZIP format size limit.");
    if (directory.getBytesFreeOnVolume() < required) return juce::Result::fail ("There is not enough free space for this Ableton export.");
    const auto result = writeStreamingZip (zip, target); if (result.failed()) return result;
    archive = target; return juce::Result::ok();
}
}
