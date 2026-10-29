#include "MobileLibraryTransfer.h"
#include "MobileLibrary.h"
#include "MobileStreamingZip.h"
#include <array>
#include <set>
#include <cmath>

namespace stemdeck::mobile
{
void transformMediaXml (juce::XmlElement& xml, const std::function<juce::String (const juce::String&)>& fn)
{
    for (int i = 0; i < xml.getNumAttributes(); ++i)
    {
        const auto name = xml.getAttributeName (i);
        xml.setAttribute (name, fn (xml.getAttributeValue (i)));
    }
    if (xml.isTextElement()) xml.setText (fn (xml.getText()));
    for (auto* child : xml.getChildIterator()) transformMediaXml (*child, fn);
}
void transformMediaStrings (juce::var& value, const std::function<juce::String (const juce::String&)>& fn)
{
    if (value.isString())
    {
        const auto original = value.toString();
        if (original.trimStart().startsWithChar ('<'))
        {
            if (auto xml = juce::parseXML (original)) { transformMediaXml (*xml, fn); value = xml->toString(); }
        }
        else value = fn (original);
    }
    else if (auto* array = value.getArray()) for (auto& item : *array) transformMediaStrings (item, fn);
    else if (auto* object = value.getDynamicObject())
    {
        auto& props = object->getProperties();
        for (int i = 0; i < props.size(); ++i)
        { auto child = props.getValueAt (i); transformMediaStrings (child, fn); props.set (props.getName (i), child); }
    }
}
}
namespace
{
constexpr juce::int64 archiveLimit = 2LL * 1024 * 1024 * 1024;
constexpr juce::int64 reserve = 512LL * 1024 * 1024;
constexpr juce::int64 projectLimit = 20LL * 1024 * 1024;
bool safeRelative (const juce::String& path)
{
    if (path.isEmpty() || juce::File::isAbsolutePath (path) || path.containsChar ('\\') || path.containsChar (':')) return false;
    auto parts = juce::StringArray::fromTokens (path, "/", "");
    for (const auto& part : parts) if (part.isEmpty() || part == "." || part == "..") return false;
    return true;
}
juce::Result copyBounded (juce::InputStream& in, juce::OutputStream& out, juce::int64 limit, juce::int64 expected = -1)
{
    std::array<char, 65536> bytes {}; juce::int64 total = 0;
    while (! in.isExhausted())
    {
        if (auto* job = juce::ThreadPoolJob::getCurrentThreadPoolJob()) if (job->shouldExit()) return juce::Result::fail ("Project transfer cancelled.");
        const int count = in.read (bytes.data(), (int) bytes.size());
        if (count <= 0) return juce::Result::fail ("The project could not be copied completely.");
        total += count;
        if (total > limit || (expected >= 0 && total > expected)) return juce::Result::fail ("This project exceeds its supported size.");
        if (! out.write (bytes.data(), (size_t) count)) return juce::Result::fail ("There is not enough storage to finish this project.");
    }
    out.flush();
    if (expected >= 0 && total != expected) return juce::Result::fail ("This project contains an incomplete file.");
    return juce::Result::ok();
}
juce::Result validateProject (const juce::var& doc, juce::MemoryBlock& state)
{
    if (doc.getProperty ("format", {}).toString() != "stemdeck-mobile-project" || (int) doc.getProperty ("version", 0) != 1
        || ! state.fromBase64Encoding (doc.getProperty ("processorState", {}).toString()) || state.getSize() == 0 || state.getSize() > 12 * 1024 * 1024)
        return juce::Result::fail ("This archive does not contain a supported StemDeck project.");
    if (! juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize())) return juce::Result::fail ("The project engine state is unreadable.");
    return juce::Result::ok();
}
}

juce::Result MobileLibraryStore::exportPortableProject (const juce::File& project, juce::File& archive) const
{
    juce::MemoryBlock processor; juce::var edit; juce::StringPairArray relocations;
    auto result = restoreProject (project, processor, edit, &relocations); if (result.failed()) return result;
    auto doc = juce::JSON::parse (project);
    if (! doc.isObject()) return juce::Result::fail ("The saved project changed while it was being exported. Try again.");
    auto xml = juce::AudioProcessor::getXmlFromBinary (processor.getData(), (int) processor.getSize());
    if (! xml) return juce::Result::fail ("The saved project engine state could not be read.");
    stemdeck::mobile::transformMediaXml (*xml, [&] (const juce::String& text) { return relocations.getValue (text, text); });
    std::set<juce::String> paths;
    auto gather = [&] (const juce::String& text)
    {
        if (juce::File::isAbsolutePath (text) && juce::File (text).hasFileExtension ("wav;wave;aif;aiff;aifc;flac;mp3;m4a;aac;ogg;opus;caf;w64;bwf")) paths.insert (text);
        return text;
    };
    stemdeck::mobile::transformMediaStrings (edit, gather);
    if (xml) { stemdeck::mobile::transformMediaXml (*xml, gather); juce::AudioProcessor::copyXmlToBinary (*xml, processor); }
    if (paths.size() > 1000) return juce::Result::fail ("This project contains more than 1,000 audio files.");
    juce::int64 total = 0;
    for (const auto& path : paths)
    {
        juce::File file (path);
        if (! file.existsAsFile()) return juce::Result::fail ("Project audio is missing: " + file.getFileName());
        total += file.getSize(); if (total > archiveLimit) return juce::Result::fail ("Portable projects can include up to 2 GB of audio.");
    }
    const auto root = mediaDirectory().getParentDirectory();
    const auto exportDir = root.getChildFile ("Exports");
    if (exportDir.createDirectory().failed() || exportDir.getBytesFreeOnVolume() < total + projectLimit)
        return juce::Result::fail ("There is not enough free space to package this project.");
    const auto staging = exportDir.getChildFile (juce::Uuid().toString()); staging.createDirectory();
    struct Cleanup { juce::File file; ~Cleanup() { file.deleteRecursively(); } } cleanup { staging };
    std::vector<stemdeck::mobile::ZipSource> zip;
    juce::Array<juce::var> assets;
    const auto entries = getEntries(); int index = 0;
    for (const auto& path : paths)
    {
        const juce::File source (path);
        const auto name = "Audio/" + juce::String (++index) + "-" + juce::File::createLegalFileName (source.getFileName());
        zip.push_back ({ source, name });
        auto* asset = new juce::DynamicObject(); asset->setProperty ("source", path); asset->setProperty ("archivePath", name);
        for (const auto& entry : entries) if (entry.file == source)
        {
            asset->setProperty ("title", entry.title); asset->setProperty ("artist", entry.artist); asset->setProperty ("album", entry.album);
            asset->setProperty ("key", entry.key); asset->setProperty ("bpm", entry.bpm); asset->setProperty ("kind", entry.kind); asset->setProperty ("favorite", entry.favorite); break;
        }
        assets.add (juce::var (asset));
    }
    auto* object = doc.getDynamicObject();
    object->setProperty ("processorState", processor.toBase64Encoding()); object->setProperty ("editState", edit);
    object->setProperty ("libraryRoot", root.getFullPathName()); object->removeProperty ("mediaRelocations");
    auto* manifest = new juce::DynamicObject(); manifest->setProperty ("format", "stemdeck-portable-project"); manifest->setProperty ("version", 1);
    manifest->setProperty ("project", doc); manifest->setProperty ("assets", assets);
    const auto manifestFile = staging.getChildFile ("project.json");
    const auto manifestText = juce::JSON::toString (juce::var (manifest));
    if (manifestText.getNumBytesAsUTF8() > (size_t) projectLimit || ! manifestFile.replaceWithText (manifestText)) return juce::Result::fail ("Could not package the project information.");
    zip.push_back ({ manifestFile, "project.json" });
    const auto target = exportDir.getNonexistentChildFile (juce::File::createLegalFileName (doc.getProperty ("name", "StemDeck project").toString()), ".stemdeck");
    const auto required = stemdeck::mobile::streamingZipSize (zip);
    if (required < 0 || exportDir.getBytesFreeOnVolume() < required) return juce::Result::fail ("There is not enough free space for this portable project.");
    result = stemdeck::mobile::writeStreamingZip (zip, target); if (result.failed()) return result;
    archive = target; return juce::Result::ok();
}

juce::Result MobileLibraryStore::importPortableProject (const juce::URL& source, juce::File& project)
{
    if (! source.isLocalFile()) return juce::Result::fail ("Choose a .stemdeck project from Files.");
    const auto root = mediaDirectory().getParentDirectory();
    const auto staging = root.getChildFile ("Imports").getChildFile (juce::Uuid().toString());
    if (staging.createDirectory().failed()) return juce::Result::fail ("Could not create the project folder.");
    struct Cleanup { juce::File file; bool keep = false; ~Cleanup() { if (! keep) file.deleteRecursively(); } } cleanup { staging };
    const auto archive = staging.getChildFile ("source.stemdeck");
    auto input = source.createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress));
    auto output = archive.createOutputStream();
    if (! input || ! output) return juce::Result::fail ("Could not read this document. Download it in Files and try again.");
    if (input->getTotalLength() > archiveLimit + projectLimit || staging.getBytesFreeOnVolume() < reserve + juce::jmax ((juce::int64) 0, input->getTotalLength()) * 2)
        return juce::Result::fail ("This project is too large or there is not enough free space.");
    auto result = copyBounded (*input, *output, archiveLimit + projectLimit, input->getTotalLength());
    if (result.failed()) return result; input.reset(); output.reset();
    juce::ZipFile zip (archive);
    if (zip.getNumEntries() < 1 || zip.getNumEntries() > 1001) return juce::Result::fail ("This archive contains an unsupported number of files.");
    std::set<juce::String> names; juce::int64 total = 0; int manifestIndex = -1;
    for (int i = 0; i < zip.getNumEntries(); ++i)
    {
        const auto* entry = zip.getEntry (i);
        if (entry->isSymbolicLink || ! safeRelative (entry->filename) || ! names.insert (entry->filename.toLowerCase()).second || entry->uncompressedSize < 0)
            return juce::Result::fail ("This archive contains an invalid file path.");
        total += entry->uncompressedSize; if (total > archiveLimit + projectLimit) return juce::Result::fail ("The expanded project is larger than 2 GB.");
        if (entry->filename == "project.json") { manifestIndex = i; if (entry->uncompressedSize > projectLimit) return juce::Result::fail ("The project information is too large."); }
    }
    if (manifestIndex < 0 || staging.getBytesFreeOnVolume() < total + reserve) return juce::Result::fail ("The project manifest is missing or storage is full.");
    std::unique_ptr<juce::InputStream> manifestStream (zip.createStreamForEntry (manifestIndex));
    if (! manifestStream) return juce::Result::fail ("The project information could not be read.");
    juce::MemoryOutputStream manifestBytes;
    result = copyBounded (*manifestStream, manifestBytes, projectLimit, zip.getEntry (manifestIndex)->uncompressedSize);
    if (result.failed()) return result;
    const auto manifest = juce::JSON::parse (manifestBytes.toUTF8());
    if (manifest.getProperty ("format", {}).toString() != "stemdeck-portable-project" || (int) manifest.getProperty ("version", 0) != 1)
        return juce::Result::fail ("This is not a supported portable StemDeck project.");
    auto doc = manifest.getProperty ("project", {}); juce::MemoryBlock processor;
    result = validateProject (doc, processor); if (result.failed()) return result;
    auto assets = manifest.getProperty ("assets", {}); auto* assetList = assets.getArray();
    if (! assetList || assetList->size() != zip.getNumEntries() - 1) return juce::Result::fail ("This project has an incomplete audio manifest.");
    result = checkPortableAdmission ((size_t) assetList->size()); if (result.failed()) return result;
    juce::Array<juce::var> mappings; std::set<juce::String> seen, sources;
    for (const auto& asset : *assetList)
    {
        const auto name = asset.getProperty ("archivePath", {}).toString(), original = asset.getProperty ("source", {}).toString();
        if (! safeRelative (name) || ! name.startsWith ("Audio/") || ! seen.insert (name.toLowerCase()).second || ! sources.insert (original).second || ! juce::File::isAbsolutePath (original))
            return juce::Result::fail ("This project contains an invalid audio reference.");
        const auto bpm = (double) asset.getProperty ("bpm", 0.0);
        if (! std::isfinite (bpm) || bpm < 0 || bpm > 400 || asset.getProperty ("title", "Audio").toString().trim().isEmpty()
            || asset.getProperty ("title", {}).toString().length() > 200 || asset.getProperty ("artist", {}).toString().length() > 200
            || asset.getProperty ("album", {}).toString().length() > 200 || asset.getProperty ("key", {}).toString().length() > 24)
            return juce::Result::fail ("This project contains invalid track metadata.");
        const int index = zip.getIndexOfFileName (name);
        if (index < 0) return juce::Result::fail ("Audio is missing from this project.");
        const auto target = staging.getChildFile (name); target.getParentDirectory().createDirectory();
        std::unique_ptr<juce::InputStream> audio (zip.createStreamForEntry (index)); auto destination = target.createOutputStream();
        if (! audio || ! destination) return juce::Result::fail ("Could not extract the project audio.");
        result = copyBounded (*audio, *destination, archiveLimit, zip.getEntry (index)->uncompressedSize); if (result.failed()) return result;
        destination.reset();
        juce::AudioFormatManager formats; formats.registerBasicFormats(); std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (target));
        if (! reader || reader->lengthInSamples <= 0 || ! std::isfinite (reader->sampleRate) || reader->sampleRate < 8000 || reader->numChannels == 0) return juce::Result::fail ("This project contains unreadable audio: " + target.getFileName());
        auto* mapping = new juce::DynamicObject(); mapping->setProperty ("source", original); mapping->setProperty ("relative", target.getRelativePathFrom (root)); mappings.add (juce::var (mapping));
    }
    bool unlistedAudio = false;
    auto validateReference = [&] (const juce::String& text)
    {
        if (juce::File::isAbsolutePath (text) && juce::File (text).hasFileExtension ("wav;wave;aif;aiff;aifc;flac;mp3;m4a;aac;ogg;opus;caf;w64;bwf") && sources.count (text) == 0) unlistedAudio = true;
        return text;
    };
    auto edit = doc.getProperty ("editState", {}); stemdeck::mobile::transformMediaStrings (edit, validateReference);
    if (auto xml = juce::AudioProcessor::getXmlFromBinary (processor.getData(), (int) processor.getSize())) stemdeck::mobile::transformMediaXml (*xml, validateReference);
    if (unlistedAudio) return juce::Result::fail ("This project references audio that is missing from its archive.");
    auto* object = doc.getDynamicObject(); object->setProperty ("mediaRelocations", mappings);
    const auto directory = projectsDirectory(); if (directory.createDirectory().failed()) return juce::Result::fail ("Could not create the Projects folder.");
    const auto title = juce::File::createLegalFileName (doc.getProperty ("name", "Imported project").toString()).substring (0, 100);
    const auto target = directory.getNonexistentChildFile (juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S") + " - " + title, ".stemproject");
    juce::TemporaryFile temporary (target);
    if (! temporary.getFile().replaceWithText (juce::JSON::toString (doc)) || ! temporary.overwriteTargetFileWithTemporary()) return juce::Result::fail ("Could not save the imported project.");
    // The import becomes durable only after every asset and the project validate.
    cleanup.keep = true; archive.deleteFile(); project = target;
    juce::String catalogError;
    for (const auto& asset : *assetList)
    {
        const auto indexed = registerPortableAudio (staging.getChildFile (asset.getProperty ("archivePath", {}).toString()), asset);
        if (indexed.failed() && catalogError.isEmpty()) catalogError = indexed.getErrorMessage();
    }
    notifyLater();
    return catalogError.isEmpty() ? juce::Result::ok() : juce::Result::fail ("The project and audio were imported safely, but Bounce could not index every file. " + catalogError);
}
