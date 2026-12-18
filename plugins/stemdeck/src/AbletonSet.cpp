#include "AbletonSet.h"
#include "MobileAbletonTemplates.h"
#include <algorithm>
#include <cmath>

namespace stemdeck::ableton
{
namespace
{
namespace templates = stemdeck::mobile::abletonTemplates;

juce::XmlElement* child (juce::XmlElement* xml, std::initializer_list<const char*> path)
{
    for (auto name : path) { if (xml == nullptr) return nullptr; xml = xml->getChildByName (name); }
    return xml;
}
void value (juce::XmlElement* xml, std::initializer_list<const char*> path, const juce::String& text)
{ if (auto* node = child (xml, path)) node->setAttribute ("Value", text); }
void walk (juce::XmlElement& xml, const std::function<void (juce::XmlElement&)>& fn)
{ fn (xml); for (auto* c : xml.getChildIterator()) walk (*c, fn); }
juce::String number (double v) { return juce::String (v, 9); }

juce::XmlElement* event (juce::XmlElement& events, double time, double v)
{
    auto* e = events.createNewChildElement ("FloatEvent");
    e->setAttribute ("Id", events.getNumChildElements() - 1);
    e->setAttribute ("Time", time <= -1.0e6 ? juce::String ("-63072000") : number (time));
    e->setAttribute ("Value", number (v));
    return e;
}

std::unique_ptr<juce::XmlElement> envelope (int id, int pointee)
{
    auto env = std::make_unique<juce::XmlElement> ("AutomationEnvelope");
    env->setAttribute ("Id", id);
    env->createNewChildElement ("EnvelopeTarget")->createNewChildElement ("PointeeId")->setAttribute ("Value", pointee);
    auto* automation = env->createNewChildElement ("Automation");
    automation->createNewChildElement ("Events");
    auto* view = automation->createNewChildElement ("AutomationTransformViewState");
    view->createNewChildElement ("IsTransformPending")->setAttribute ("Value", "false");
    view->createNewChildElement ("TimeAndValueTransforms");
    return env;
}
}

int nearestColour (juce::Colour colour) noexcept
{
    static constexpr juce::uint32 colours[] {
        0xff94a6,0xffa529,0xcc9927,0xf7f47c,0xbffb00,0x1aff2f,0x25ffa8,0x5cffe8,0x8bc5ff,0x5480e4,0x92a7ff,0xd86ce4,0xe553a0,0xffffff,
        0xff3636,0xf66c03,0x99724b,0xfff034,0x87ff67,0x3dc300,0x00bfaf,0x19e9ff,0x10a4ee,0x007dc0,0x886ce4,0xb677c6,0xff39d4,0xd0d0d0,
        0xe2675a,0xffa374,0xd3ad71,0xedffae,0xd2e498,0xbad074,0x9bc48d,0xd4fde1,0xcdf1f8,0xb9c1e3,0xcdbbe4,0xae98e5,0xe5dce1,0xa9a9a9,
        0xc6928b,0xb78256,0x99836a,0xbfba69,0xa6be00,0x7db04d,0x88c2ba,0x9bb3c4,0x85a5c2,0x8393cc,0xa595b5,0xbf9fbe,0xbc7196,0x7b7b7b,
        0xaf3333,0xa95131,0x724f41,0xdbc300,0x85961f,0x539f31,0x0a9c8e,0x236384,0x1a2f96,0x2f52a2,0x624bad,0xa34bad,0xcc2e6e,0x3c3c3c };
    int best = 0; float distance = 100.0f;
    for (int i = 0; i < (int) std::size (colours); ++i)
    {
        const juce::Colour c (0xff000000u | colours[i]);
        const auto r = colour.getFloatRed() - c.getFloatRed(), g = colour.getFloatGreen() - c.getFloatGreen(), b = colour.getFloatBlue() - c.getFloatBlue();
        const auto d = 2 * r * r + 4 * g * g + 3 * b * b;
        if (d < distance) { best = i; distance = d; }
    }
    return best;
}

juce::Result writeSet (const Set& source, const juce::File& file)
{
    if (source.tracks.empty() || source.tracks.size() > 64) return juce::Result::fail ("A Live set needs between 1 and 64 tracks.");
    if (! std::isfinite (source.bpm) || source.bpm < 20 || source.bpm > 999) return juce::Result::fail ("Set a project tempo from 20 to 999 BPM before exporting to Ableton.");
    auto set = juce::parseXML (juce::String::fromUTF8 (templates::set));
    auto* live = child (set.get(), { "LiveSet" }); auto* tracks = child (live, { "Tracks" });
    if (live == nullptr || tracks == nullptr) return juce::Result::fail ("The Ableton export template could not be loaded.");
    int nextId = child (live, { "NextPointeeId" })->getIntAttribute ("Value");

    const auto tempo = juce::String (source.bpm, 6);
    walk (*live, [&] (juce::XmlElement& node)
    {
        if (node.hasTagName ("Tempo")) value (&node, { "Manual" }, tempo);
        if (! node.hasTagName ("AutomationEnvelope")) return;
        auto* target = child (&node, { "EnvelopeTarget", "PointeeId" });      // 8 is the template's tempo
        auto* events = child (&node, { "Automation", "Events" });
        if (target == nullptr || events == nullptr || target->getStringAttribute ("Value") != "8") return;
        for (auto* e : events->getChildWithTagNameIterator ("FloatEvent")) e->setAttribute ("Value", tempo);
        double now = source.bpm;
        for (const auto& [beat, bpm] : source.tempoSteps)
        {
            if (std::abs (bpm - now) < 1.0e-6) continue;
            if (beat > 0.0) event (*events, beat, now);      // two events on one beat: a step, not a ramp
            event (*events, juce::jmax (0.0, beat), bpm);
            now = bpm;
        }
    });
    value (live, { "SelectedDocumentViewInMainWindow" }, "0");
    if (auto* locators = child (live, { "Locators", "Locators" }))
        for (size_t i = 0; i < source.locators.size(); ++i)
        {
            auto* l = locators->createNewChildElement ("Locator");
            l->setAttribute ("Id", (int) i);
            const std::pair<const char*, juce::String> fields[] { { "LomId", "0" }, { "Time", number (source.locators[i].beat) },
                { "Name", source.locators[i].name }, { "Annotation", {} }, { "IsSongStart", "false" } };
            for (const auto& [tag, text] : fields) l->createNewChildElement (tag)->setAttribute ("Value", text);
        }

    int clipId = 0;
    for (size_t i = 0; i < source.tracks.size(); ++i)
    {
        const auto& lane = source.tracks[i];
        auto track = juce::parseXML (juce::String::fromUTF8 (templates::track));
        if (track == nullptr) return juce::Result::fail ("The Ableton track template could not be loaded.");
        walk (*track, [&] (juce::XmlElement& node) { if (node.getTagName().endsWith ("Target") || node.hasTagName ("Pointee")) if (node.hasAttribute ("Id")) node.setAttribute ("Id", nextId++); });
        track->setAttribute ("Id", 100 + (int) i);
        value (track.get(), { "Name", "EffectiveName" }, lane.name); value (track.get(), { "Name", "UserName" }, lane.name);
        value (track.get(), { "Color" }, juce::String (nearestColour (lane.colour)));
        value (track.get(), { "DeviceChain", "Mixer", "Speaker", "Manual" }, lane.muted ? "false" : "true");
        if (! lane.volume.empty())
        {
            auto* volume = child (track.get(), { "DeviceChain", "Mixer", "Volume" });
            auto* target = child (volume, { "AutomationTarget" });
            auto* envelopes = child (track.get(), { "AutomationEnvelopes", "Envelopes" });
            if (target == nullptr || envelopes == nullptr) return juce::Result::fail ("The Ableton track template has no volume to automate.");
            auto level = [] (float v) { return (double) juce::jlimit (0.0003162277571f, kMaxFader, v); };
            value (volume, { "Manual" }, number (level (lane.volume.front().second)));
            auto env = envelope (0, target->getIntAttribute ("Id"));
            auto& events = *child (env.get(), { "Automation", "Events" });
            event (events, -63072000.0, level (lane.volume.front().second));
            for (const auto& [beat, gain] : lane.volume) event (events, juce::jmax (0.0, beat), level (gain));
            envelopes->addChildElement (env.release());
        }
        auto* arranged = child (track.get(), { "DeviceChain", "MainSequencer", "Sample", "ArrangerAutomation", "Events" });
        if (arranged == nullptr) return juce::Result::fail ("The Ableton arrangement template could not be loaded.");
        for (const auto& c : lane.clips)
        {
            auto clip = juce::parseXML (juce::String::fromUTF8 (templates::clip));
            if (clip == nullptr) return juce::Result::fail ("The Ableton clip template could not be loaded.");
            clip->setAttribute ("Id", clipId); clip->setAttribute ("Time", number (c.start));
            value (clip.get(), { "TakeId" }, juce::String (++clipId));
            value (clip.get(), { "Name" }, c.name); value (clip.get(), { "Color" }, juce::String (nearestColour (c.colour)));
            value (clip.get(), { "CurrentStart" }, number (c.start)); value (clip.get(), { "CurrentEnd" }, number (c.end));
            value (clip.get(), { "IsWarped" }, c.warped ? "true" : "false");
            if (c.warped) value (clip.get(), { "WarpMode" }, juce::String ((int) c.warpMode));
            value (clip.get(), { "Loop", "LoopStart" }, number (c.sourceStart));
            value (clip.get(), { "Loop", "LoopEnd" }, number (c.sourceEnd));
            value (clip.get(), { "Loop", "OutMarker" }, number (c.sourceEnd));
            value (clip.get(), { "Loop", "HiddenLoopEnd" }, number (c.sourceLength));
            value (clip.get(), { "ScrollerTimePreserver", "RightTime" }, number (c.sourceLength));
            value (clip.get(), { "SampleRef", "FileRef", "RelativePath" }, c.relativePath);
            value (clip.get(), { "SampleRef", "FileRef", "Path" }, c.absolutePath.isNotEmpty() ? c.absolutePath : c.relativePath);
            value (clip.get(), { "SampleRef", "DefaultDuration" }, juce::String (c.lengthSamples));
            value (clip.get(), { "SampleRef", "DefaultSampleRate" }, juce::String (c.sampleRate, 0));
            value (clip.get(), { "SampleVolume" }, number (c.gain));
            if (c.fadeIn > 0.0 || c.fadeOut > 0.0)
            {
                value (clip.get(), { "Fade" }, "true");
                value (clip.get(), { "Fades", "FadeInLength" }, number (c.fadeIn));
                value (clip.get(), { "Fades", "FadeOutLength" }, number (c.fadeOut));
            }
            if (auto* markers = child (clip.get(), { "WarpMarkers" }); markers != nullptr && c.warpMarkers.size() >= 2)
            {
                markers->deleteAllChildElements();
                for (size_t m = 0; m < c.warpMarkers.size(); ++m)
                {
                    auto* marker = markers->createNewChildElement ("WarpMarker");
                    marker->setAttribute ("Id", (int) m);
                    marker->setAttribute ("SecTime", number (c.warpMarkers[m].first));
                    marker->setAttribute ("BeatTime", number (c.warpMarkers[m].second));
                }
            }
            arranged->addChildElement (clip.release());
        }
        tracks->insertChildElement (track.release(), (int) i);
    }
    value (live, { "NextPointeeId" }, juce::String (nextId));

    file.deleteFile();
    auto stream = file.createOutputStream(); if (! stream) return juce::Result::fail ("Could not write the Ableton Set.");
    juce::GZIPCompressorOutputStream gzip (*stream, 6, 31);
    const auto xml = set->toString(); if (! gzip.write (xml.toRawUTF8(), xml.getNumBytesAsUTF8())) return juce::Result::fail ("Could not write the Ableton Set.");
    gzip.flush(); if (stream->getStatus().failed()) return juce::Result::fail ("Could not finish the Ableton Set.");
    return juce::Result::ok();
}
} // namespace stemdeck::ableton
