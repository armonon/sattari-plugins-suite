// SPDX-License-Identifier: AGPL-3.0-or-later
#include "PluginProcessor.h"
#include <sattari_audio_core/rack/SattariRackStateReader.h>

// Saving and loading sessions: the binary format, repair, migration and load reports
// (split from PluginProcessor.cpp).

using namespace ve;
namespace vr = ve::rack;

namespace
{
constexpr int maximumStateBytes = 4 * 1024 * 1024;

sattari::rack::StateLimits stateLimits()
{
    sattari::rack::StateLimits l;
    l.maximumStateBytes = (size_t) maximumStateBytes;
    l.maximumBlobBytes = 0;          // the schema has no binary payloads
    l.maximumDepth = 4;              // state > section > snapshot > PARAM / ARCH
    l.maximumNodes = 8192;
    l.maximumProperties = 8;
    l.maximumStringBytes = 512 * 1024;   // the working architecture travels as one JSON string
    return l;
}
} // namespace

// ---------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------

namespace
{
// v0.1 sessions are XML. juce::XmlDocument recurses once per element level, so the text is
// checked first, without recursing (B4). Closing tags are not trusted (a processing
// instruction or doctype could hide fake ones), so the check bounds the number of elements
// that are not self-closing, which bounds the nesting depth. Real v0.1 state has one (the
// root; every PARAM is self-closing).
constexpr int maximumXmlDepth = 8;

bool xmlNestingWithin (const juce::String& text, int maximumDepth)
{
    const auto x = text.toStdString();
    int depth = 0;
    size_t i = 0;
    const auto skipPast = [&] (const char* end)
    {
        const auto at = x.find (end, i);
        i = at == std::string::npos ? x.size() : at + std::strlen (end);
    };
    while (i < x.size())
    {
        if (x[i++] != '<') continue;
        if (x.compare (i, 3, "!--") == 0)           { skipPast ("-->"); continue; }
        if (x.compare (i, 8, "![CDATA[") == 0)      { skipPast ("]]>"); continue; }
        if (i < x.size() && (x[i] == '?' || x[i] == '!')) { skipPast (">"); continue; }
        if (i < x.size() && x[i] == '/')            { skipPast (">"); continue; }
        // An opening tag: find its end outside attribute quotes; "/>" closes it at once.
        char quote = 0, previous = 0;
        for (; i < x.size(); ++i)
        {
            const char ch = x[i];
            if (quote != 0) { if (ch == quote) quote = 0; }
            else if (ch == '"' || ch == '\'') quote = ch;
            else if (ch == '>') break;
            previous = ch;
        }
        if (i >= x.size()) break;
        ++i;
        if (previous != '/' && ++depth > maximumDepth) return false;
    }
    return true;
}

bool numeric (const juce::var& v) { return v.isDouble() || v.isInt() || v.isInt64() || v.isBool(); }
} // namespace

void VocalEngineProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    const juce::ScopedLock lock (storageLock);
    // Stored slots are canonical by construction; a slot that is not (a future code path)
    // is repaired here rather than written in a form the loader would refuse (B1).
    const auto stored = [this] (const juce::ValueTree& t)
    {
        if (isCanonical (t)) return t.createCopy();
        LoadLog ignored;
        auto fixed = repairSnapshot (t, Schema::v4, -1, ignored);
        return fixed.isValid() ? fixed : snapshot();
    };
    juce::ValueTree state ("VocalEngineState");
    state.setProperty ("version", stateVersion, nullptr);
    state.setProperty ("preset", currentPreset.load(), nullptr);
    state.setProperty ("scene", scenes.index, nullptr);
    if (const int w = editorWidth.load(); w > 0) state.setProperty ("editorWidth", w, nullptr);   // optional; older builds ignore it
    if (editorDetails.load() != 0) state.setProperty ("editorDetails", 1, nullptr);                 // optional, as above
    if (editorMore.load() != 0) state.setProperty ("editorMore", 1, nullptr);                       // optional, as above
    state.setProperty ("ab", comparisons.index, nullptr);
    state.addChild (snapshot(), -1, nullptr);
    juce::ValueTree sceneStates ("SCENES"), abStates ("COMPARISONS");
    for (int i = 0; i < 3; ++i) sceneStates.addChild (i == scenes.index ? snapshot() : stored (scenes.slots[(size_t) i]), -1, nullptr);
    for (int i = 0; i < 2; ++i) abStates.addChild (i == comparisons.index ? snapshot() : stored (comparisons.slots[(size_t) i]), -1, nullptr);
    state.addChild (sceneStates, -1, nullptr);
    state.addChild (abStates, -1, nullptr);
    juce::MemoryOutputStream out (destData, false);
    state.writeToStream (out);
}

// A host gives no way to answer a load, so a refused or repaired state is reported through
// getLastStateLoadReport() (the editor shows it) and, in debug builds, logged.
void VocalEngineProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    const auto result = restoreState (data, sizeInBytes);
    if (result.failed())
    {
        DBG ("Vocal Engine: session not loaded: " << result.getErrorMessage());
    }
}

VocalEngineProcessor::StateLoadReport VocalEngineProcessor::getLastStateLoadReport() const
{
    const juce::ScopedLock lock (reportLock);
    return lastLoadReport;
}

void VocalEngineProcessor::publishLoadReport (const juce::Result& r, const LoadLog& log)
{
    StateLoadReport report;
    if (r.failed())
    {
        report.outcome = StateLoadReport::Outcome::refused;
        report.summary = "The session could not be loaded: " + r.getErrorMessage() + " Settings were left unchanged.";
        report.details.add (r.getErrorMessage());
    }
    else if (log.repaired())
    {
        report.outcome = StateLoadReport::Outcome::repaired;
        const auto plural = [] (int n, const char* what) { return juce::String (n) + " " + what + (n == 1 ? "" : "s"); };
        if (log.unknown > 0)    report.details.add (plural (log.unknown, "unknown setting") + " ignored");
        if (log.missing > 0)    report.details.add (plural (log.missing, "missing setting") + " set to default");
        if (log.adjusted > 0)   report.details.add (plural (log.adjusted, "value") + " outside the legal range adjusted");
        if (log.duplicates > 0) report.details.add (plural (log.duplicates, "duplicate setting") + " ignored");
        report.details.addArray (log.notes);
        report.summary = "The session was loaded with repairs: " + report.details.joinIntoString ("; ") + ".";
    }
    else
    {
        report.outcome = StateLoadReport::Outcome::loaded;
    }
    const juce::ScopedLock lock (reportLock);
    report.revision = loadReportRevision.load() + 1;
    lastLoadReport = report;
    loadReportRevision.store (report.revision);
}

juce::Result VocalEngineProcessor::restoreState (const void* data, int sizeInBytes)
{
    LoadLog log;
    const auto result = restoreStateInternal (data, sizeInBytes, log);
    publishLoadReport (result, log);
    return result;
}

// -2 = not a usable preset index. v0.1 and v0.2 had six factory presets.
int VocalEngineProcessor::validPreset (const juce::var& v, Schema schema) const
{
    if (! (v.isInt() || v.isInt64() || v.isDouble())) return -2;
    const double d = (double) v;
    const int limit = schema >= Schema::v3 ? (int) factoryPresets().size() : 6;
    if (! std::isfinite (d) || ! juce::exactlyEqual (d, std::floor (d)) || d < -1.0 || d >= (double) limit) return -2;
    if (d < 0.0 && schema < Schema::v3) return -2;
    return (int) d;
}

bool VocalEngineProcessor::isCanonical (const juce::ValueTree& tree) const
{
    if (! tree.hasType (apvts.state.getType()) || tree.getNumChildren() != numParams + 1) return false;
    if (validPreset (tree.getProperty ("preset"), Schema::v4) < -1) return false;
    for (int i = 0; i < numParams; ++i) if (! tree.getChild (i).hasType ("PARAM")) return false;
    return tree.getChild (numParams).hasType ("ARCH");
}

// Builds the canonical form of a stored snapshot (see the header): what can be understood is
// kept, the rest repaired and counted in log. presetHint is used when the tree has no preset
// property of its own. Returns an invalid tree only if this is not a parameter set at all.
juce::ValueTree VocalEngineProcessor::repairSnapshot (const juce::ValueTree& tree, Schema schema, int presetHint, LoadLog& log) const
{
    if (! tree.hasType (apvts.state.getType())) return {};
    juce::ValueTree out (tree.getType());

    int preset = presetHint;
    if (tree.hasProperty ("preset"))
    {
        preset = validPreset (tree.getProperty ("preset"), schema);
        if (preset < -1) { preset = -1; log.note ("a preset this version does not have is kept as a custom preset"); }
    }
    out.setProperty ("preset", preset, nullptr);

    const auto& params = getParameters();
    std::vector<bool> seen ((size_t) params.size(), false);
    juce::String archJson;
    bool archBad = false;
    // Lock era (v0.1-v0.3, session formats 1-3): the second knob was Lock (pitch correction).
    // Every snapshot from then loads with Motion, its replacement, off, whatever state its
    // architecture is in (Presets.cpp, fromVar). A newer snapshot whose architecture is from
    // then (version 1) is treated the same way.
    bool lockEra = schema < Schema::v4;
    for (const auto child : tree)
    {
        if (child.hasType ("ARCH"))
        {
            if (schema >= Schema::v3 && archJson.isEmpty())
            {
                const auto json = child.getProperty ("json").toString();
                Preset probe;
                bool migrated = false;
                if (fromVar (parseJsonBounded (json), probe, &migrated))
                {
                    lockEra = lockEra || migrated;
                    if (lockEra && ! migrated) motionOff (probe);   // an older session with a current-looking architecture
                    archJson = lockEra ? juce::JSON::toString (toVar (probe), true) : json;
                }
                else archBad = true;
            }
            else log.note ("an extra architecture was ignored");
            continue;
        }
        auto* ranged = child.hasType ("PARAM") ? dynamic_cast<juce::RangedAudioParameter*> (apvts.getParameter (child.getProperty ("id").toString()))
                                               : nullptr;
        if (ranged == nullptr)
        {
            if (! (child.hasType ("PARAM") && isRetiredParamId (child.getProperty ("id").toString()))) ++log.unknown;
            continue;
        }
        const int index = ranged->getParameterIndex();
        if (seen[(size_t) index]) { ++log.duplicates; continue; }
        auto raw = child.getProperty ("value");
        if (schema == Schema::v1 && raw.isString()) raw = raw.toString().getDoubleValue();   // v0.1 XML stores text
        if (! numeric (raw)) continue;   // unreadable: counted as missing below
        const float v = (float) (double) raw;
        if (! std::isfinite (v)) continue;
        const auto& range = ranged->getNormalisableRange();
        // A choice (mode, key, scale...) this build does not have is no nearer to the last
        // choice than to any other: it falls back to the default. Numbers are clamped.
        const bool unknownChoice = dynamic_cast<juce::AudioParameterChoice*> (ranged) != nullptr && (v < range.start || v > range.end);
        const float legal = unknownChoice ? ranged->convertFrom0to1 (ranged->getDefaultValue())
                                          : range.snapToLegalValue (juce::jlimit (range.start, range.end, v));
        juce::ValueTree param ("PARAM");
        param.setProperty ("id", ranged->paramID, nullptr);
        if (std::abs (legal - v) > 0.0001f) { ++log.adjusted; param.setProperty ("value", legal, nullptr); }
        else param.setProperty ("value", raw.isDouble() ? raw : juce::var ((double) v), nullptr);
        out.appendChild (param, nullptr);
        seen[(size_t) index] = true;
    }
    for (int i = 0; i < params.size(); ++i)
    {
        if (seen[(size_t) i]) continue;
        auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (params[i]);
        if (ranged == nullptr) continue;
        // Older sessions lack the newer controls by design; a v3 session should hold them all.
        if (schema >= Schema::v3) ++log.missing;
        juce::ValueTree param ("PARAM");
        param.setProperty ("id", ranged->paramID, nullptr);
        param.setProperty ("value", ranged->convertFrom0to1 (ranged->getDefaultValue()), nullptr);
        out.appendChild (param, nullptr);
    }
    if (archJson.isEmpty())
    {
        // v0.1/v0.2 (and a damaged v3 architecture): the stored preset's architecture (B1).
        if (schema >= Schema::v3) log.note (archBad ? "a damaged architecture was replaced by its preset's" : "a missing architecture was replaced by its preset's");
        auto arch = factoryPresets()[(size_t) juce::jmax (0, preset)];
        if (preset < 0) arch.name = "Custom";
        if (lockEra) motionOff (arch);   // the session's Motion values were Lock's: off, as above
        archJson = juce::JSON::toString (toVar (arch), true);
    }
    if (lockEra)
        for (auto param : out)
            if (const auto id = param.getProperty ("id").toString(); isMotionParamId (id))
            {
                auto* ranged = apvts.getParameter (id);
                const bool knob = id == knobIds[Motion];
                // Off: the knob at 0, the first mode (Chorus), shaping in the middle.
                param.setProperty ("value", knob ? 0.0 : (id == modeIds[Motion] ? 0.0 : (double) ranged->convertFrom0to1 (0.5f)), nullptr);
            }
    juce::ValueTree arch ("ARCH");
    arch.setProperty ("json", archJson, nullptr);
    out.appendChild (arch, nullptr);
    return out;
}

juce::Result VocalEngineProcessor::restoreStateInternal (const void* data, int sizeInBytes, LoadLog& log)
{
    if (data == nullptr || sizeInBytes <= 0 || sizeInBytes > maximumStateBytes) return juce::Result::fail ("Invalid state size.");

    // Version 1 (v0.1): APVTS XML wrapped by copyXmlToBinary (magic, length, UTF-8 text).
    if (sizeInBytes > 8 && juce::ByteOrder::littleEndianInt (data) == 0x21324356)
    {
        const int length = (int) juce::ByteOrder::littleEndianInt (juce::addBytesToPointer (data, 4));
        if (length <= 0) return juce::Result::fail ("Not a Vocal Engine session.");
        const auto text = juce::String::fromUTF8 (static_cast<const char*> (data) + 8, juce::jmin (sizeInBytes - 8, length));
        if (! xmlNestingWithin (text, maximumXmlDepth)) return juce::Result::fail ("The session is nested too deeply to be real.");
        const auto xml = juce::parseXML (text);
        if (xml == nullptr || ! xml->hasTagName (apvts.state.getType())) return juce::Result::fail ("Not a Vocal Engine session.");
        const auto legacy = juce::ValueTree::fromXml (*xml);
        const auto tree = repairSnapshot (legacy, Schema::v1, 0, log);
        const int preset = (int) tree.getProperty ("preset");
        const juce::ScopedLock lock (storageLock);
        restore (tree, preset);
        history.clear();
        scenes.index = comparisons.index = 0;
        activeABSide.store (0);
        scenes.fill ([this] { return snapshot(); });
        comparisons.fill ([this] { return snapshot(); });
        for (int g = 0; g < numParams; ++g) { gestureStartPending[(size_t) g].store (false); gestureEndPending[(size_t) g].store (false); }
        gestureDiscardBelow.store (gestureWrite.load());   // ends queued before a load belong to the old session
        snapControlsPending.store (true, std::memory_order_release);
        return juce::Result::ok();
    }

    // Versions 2 and later: bounded binary ValueTree.
    const auto state = sattari::rack::StateReader::read (data, (size_t) sizeInBytes, stateLimits());
    if (! state.hasType ("VocalEngineState")) return juce::Result::fail ("Not a Vocal Engine session.");
    const auto version = state.getProperty ("version");
    if (! (version.isInt() || version.isInt64()) || (juce::int64) version < 2) return juce::Result::fail ("Unsupported state version.");
    if ((juce::int64) version > stateVersion)
        log.note ("the session was saved by a newer version (format " + juce::String ((juce::int64) version)
                  + "); everything this version understands was loaded");
    const auto schema = (juce::int64) version == 2 ? Schema::v2 : (juce::int64) version == 3 ? Schema::v3 : Schema::v4;

    const auto params = state.getChildWithName (apvts.state.getType());
    if (! params.isValid()) return juce::Result::fail ("The session holds no settings.");
    int preset = validPreset (state.getProperty ("preset"), schema);
    if (preset < -1)
    {
        preset = validPreset (params.getProperty ("preset"), schema);
        if (preset < -1) { preset = -1; log.note ("a preset this version does not have is kept as a custom preset"); }
    }
    auto live = repairSnapshot (params, schema, preset, log);
    live.setProperty ("preset", preset, nullptr);

    // Scenes and A/B: what is there is used; missing slots start as the live settings.
    const auto bank = [&] (const char* name, int count, const char* what)
    {
        std::vector<juce::ValueTree> trees;
        const auto section = state.getChildWithName (name);
        if (! section.isValid() || section.getNumChildren() != count)
            log.note (juce::String ("stored ") + what + " were incomplete; the missing ones start as the current settings");
        for (int i = 0; i < count; ++i)
        {
            auto t = section.isValid() && i < section.getNumChildren() ? repairSnapshot (section.getChild (i), schema, preset, log) : juce::ValueTree();
            trees.push_back (t.isValid() ? t : live.createCopy());
        }
        return trees;
    };
    const auto sceneTrees = bank ("SCENES", 3, "scenes");
    const auto abTrees = bank ("COMPARISONS", 2, "A/B versions");
    for (const auto child : state)
        if (! child.hasType (apvts.state.getType()) && ! child.hasType ("SCENES") && ! child.hasType ("COMPARISONS"))
        {
            log.note ("unknown parts of the session were ignored");
            break;
        }
    const auto selection = [&] (const char* key, int count)
    {
        const auto v = state.getProperty (key);
        if ((v.isInt() || v.isInt64()) && (juce::int64) v >= 0 && (juce::int64) v < count) return (int) v;
        log.note (juce::String ("an unknown ") + (count == 3 ? "scene" : "A/B side") + " selection was reset to the first");
        return 0;
    };
    const int scene = selection ("scene", 3), ab = selection ("ab", 2);
    // Optional editor size: anything outside the editor's own limits is ignored (it clamps).
    if (const auto w = state.getProperty ("editorWidth"); (w.isInt() || w.isInt64()) && (juce::int64) w > 0 && (juce::int64) w <= 8192)
        editorWidth.store ((int) w);
    editorDetails.store (state.getProperty ("editorDetails").isInt() && (int) state.getProperty ("editorDetails") == 1 ? 1 : 0);
    editorMore.store (state.getProperty ("editorMore").isInt() && (int) state.getProperty ("editorMore") == 1 ? 1 : 0);

    const juce::ScopedLock lock (storageLock);
    restore (live, preset);
    history.clear();
    scenes.index = scene;
    comparisons.index = ab;
    activeABSide.store (comparisons.index);
    for (int i = 0; i < 3; ++i) scenes.slots[(size_t) i] = sceneTrees[(size_t) i];
    for (int i = 0; i < 2; ++i) comparisons.slots[(size_t) i] = abTrees[(size_t) i];
    {
        const juce::ScopedLock prep (prepareLock);
        for (const auto& t : scenes.slots) prepareTypesIn (t);
        for (const auto& t : comparisons.slots) prepareTypesIn (t);
    }
    for (int g = 0; g < numParams; ++g) { gestureStartPending[(size_t) g].store (false); gestureEndPending[(size_t) g].store (false); }
    gestureDiscardBelow.store (gestureWrite.load());   // ends queued before a load belong to the old session
    snapControlsPending.store (true, std::memory_order_release);
    return juce::Result::ok();
}
