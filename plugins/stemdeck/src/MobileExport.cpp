#include "MobileExport.h"
#include "MobileAbletonTemplates.h"
#include "MobileStreamingZip.h"
#include <cmath>

namespace stemdeck::mobile
{
namespace
{
juce::XmlElement* child (juce::XmlElement* xml, std::initializer_list<const char*> path)
{
    for (auto name : path) { if (xml == nullptr) return nullptr; xml = xml->getChildByName (name); }
    return xml;
}
void value (juce::XmlElement* xml, std::initializer_list<const char*> path, const juce::String& text)
{ if (auto* node = child (xml, path)) node->setAttribute ("Value", text); }
void walk (juce::XmlElement& xml, const std::function<void (juce::XmlElement&)>& fn)
{ fn (xml); for (auto* c : xml.getChildIterator()) walk (*c, fn); }
int palette (juce::Colour colour)
{
    const juce::uint32 colours[] { 0xffff94a6,0xffffa529,0xffcc9927,0xfff7f47c,0xffbffb00,0xff1aff2f,0xff25ffa8,0xff5cffe8,0xff8bc5ff,0xff5480e4,0xff92a7ff,0xffd86ce4,0xffe553a0,0xffffffff };
    int best = 0; float distance = 100;
    for (int i = 0; i < 14; ++i)
    {
        const juce::Colour c (colours[i]);
        const auto r = colour.getFloatRed()-c.getFloatRed(), g = colour.getFloatGreen()-c.getFloatGreen(), b = colour.getFloatBlue()-c.getFloatBlue();
        const auto d = 2*r*r+4*g*g+3*b*b; if (d < distance) { best=i; distance=d; }
    }
    return best;
}
}
juce::Result createAbletonArchive (const std::vector<AbletonLane>& lanes, double bpm,
                                   const juce::String& title, const juce::File& directory,
                                   juce::File& archive)
{
    if (lanes.empty() || lanes.size() > 64) return juce::Result::fail ("Export needs between 1 and 64 rendered audio lanes.");
    if (! std::isfinite (bpm) || bpm < 20 || bpm > 999) return juce::Result::fail ("Set a project tempo from 20 to 999 BPM before exporting to Ableton.");
    auto set = juce::parseXML (juce::String::fromUTF8 (abletonTemplates::set));
    auto* live = child (set.get(), { "LiveSet" }); auto* tracks = child (live, { "Tracks" });
    if (live == nullptr || tracks == nullptr) return juce::Result::fail ("The Ableton export template could not be loaded.");
    int nextId = child (live, { "NextPointeeId" })->getIntAttribute ("Value");
    const auto tempo = juce::String (bpm, 6);
    walk (*live, [&] (juce::XmlElement& node)
    {
        if (node.hasTagName ("Tempo")) value (&node, { "Manual" }, tempo);
        if (node.hasTagName ("AutomationEnvelope"))
        {
            auto* target = child (&node, { "EnvelopeTarget", "PointeeId" });
            if (target && target->getStringAttribute ("Value") == "8")
                walk (node, [&] (juce::XmlElement& event) { if (event.hasTagName ("FloatEvent")) event.setAttribute ("Value", tempo); });
        }
    });
    value (live, { "SelectedDocumentViewInMainWindow" }, "0");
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
        auto track = juce::parseXML (juce::String::fromUTF8 (abletonTemplates::track));
        auto clip = juce::parseXML (juce::String::fromUTF8 (abletonTemplates::clip));
        if (! track || ! clip) return juce::Result::fail ("The Ableton track template could not be loaded.");
        walk (*track, [&] (juce::XmlElement& node) { if (node.getTagName().endsWith ("Target") || node.hasTagName ("Pointee")) if (node.hasAttribute ("Id")) node.setAttribute ("Id", nextId++); });
        track->setAttribute ("Id", 100+(int)i);
        value (track.get(), { "Name", "EffectiveName" }, name); value (track.get(), { "Name", "UserName" }, name);
        value (track.get(), { "Color" }, juce::String (palette (lane.colour)));
        value (track.get(), { "DeviceChain", "Mixer", "Speaker", "Manual" }, lane.muted ? "false" : "true");
        const auto seconds = (double) reader->lengthInSamples / reader->sampleRate, beats = seconds*bpm/60;
        const auto duration = juce::String (seconds, 9), beatLength = juce::String (beats, 9);
        clip->setAttribute ("Id", (int)i); value (clip.get(), { "TakeId" }, juce::String ((int)i+1));
        value (clip.get(), { "Name" }, name); value (clip.get(), { "Color" }, juce::String (palette (lane.colour)));
        value (clip.get(), { "CurrentEnd" }, beatLength);
        // Rendered performed lanes stay unwarped to preserve their exact timing.
        value (clip.get(), { "IsWarped" }, "false");
        for (const auto* field : { "LoopEnd", "OutMarker", "HiddenLoopEnd" }) value (clip.get(), { "Loop", field }, duration);
        value (clip.get(), { "ScrollerTimePreserver", "RightTime" }, duration);
        value (clip.get(), { "SampleRef", "FileRef", "RelativePath" }, relative);
        value (clip.get(), { "SampleRef", "FileRef", "Path" }, relative);
        value (clip.get(), { "SampleRef", "DefaultDuration" }, juce::String (reader->lengthInSamples));
        value (clip.get(), { "SampleRef", "DefaultSampleRate" }, juce::String (reader->sampleRate, 0));
        if (auto* markers = child (clip.get(), { "WarpMarkers" })) if (auto* end = markers->getChildElement (1))
        { end->setAttribute ("SecTime", duration); end->setAttribute ("BeatTime", beatLength); }
        auto* events = child (track.get(), { "DeviceChain", "MainSequencer", "Sample", "ArrangerAutomation", "Events" });
        if (! events) return juce::Result::fail ("The Ableton arrangement template could not be loaded.");
        events->addChildElement (clip.release()); tracks->insertChildElement (track.release(), (int)i);
    }
    value (live, { "NextPointeeId" }, juce::String (nextId));
    const auto setFile = staging.getChildFile (projectName + ".als");
    {
        auto stream = setFile.createOutputStream(); if (! stream) return juce::Result::fail ("Could not write the Ableton Set.");
        juce::GZIPCompressorOutputStream gzip (*stream, 6, 31);
        const auto xml = set->toString(); if (! gzip.write (xml.toRawUTF8(), xml.getNumBytesAsUTF8())) return juce::Result::fail ("Could not write the Ableton Set.");
        gzip.flush(); if (stream->getStatus().failed()) return juce::Result::fail ("Could not finish the Ableton Set.");
    }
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
