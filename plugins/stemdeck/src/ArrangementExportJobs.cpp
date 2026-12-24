#include "ArrangementExportJobs.h"

namespace stemdeck::offline
{
namespace
{
juce::String numbered (int index, const juce::String& name)
{
    auto safe = juce::File::createLegalFileName (name.trim()).substring (0, 60);
    return juce::String (index).paddedLeft ('0', 2) + " " + (safe.isEmpty() ? juce::String ("Audio") : safe) + ".wav";
}

class FolderJob : public juce::ThreadPoolJob
{
public:
    FolderJob (const juce::String& name, std::shared_ptr<ExportControl> c, std::function<void (FolderExportResult)> done)
        : ThreadPoolJob (name), control (c != nullptr ? std::move (c) : std::make_shared<ExportControl>()), onDone (std::move (done)) {}

    JobStatus runJob() override
    {
        run();
        result.cancelled = stopped();
        result.ok = ! result.cancelled && result.problem.isEmpty();
        // The folder is this job's own: it did not exist before. Half a set is no use.
        if (! result.ok && made) result.folder.deleteRecursively();
        if (result.ok) control->progress = 1.0f;
        juce::MessageManager::callAsync ([callback = onDone, r = result] { if (callback) callback (r); });
        return jobHasFinished;
    }

protected:
    virtual void run() = 0;
    bool stopped() const { return shouldExit() || control->cancelled.load(); }
    bool fail (const juce::String& why) { if (result.problem.isEmpty()) result.problem = why; return false; }

    bool makeFolder (const juce::File& folder)
    {
        result.folder = folder;
        if (folder.exists()) return fail ("There is already something called " + folder.getFileName() + " there.");
        made = folder.createDirectory().wasOk();
        return made || fail ("The folder could not be created.");
    }

    struct Rendered { bool ok = false; juce::int64 samples = 0; float peak = 0.0f; double lufs = -300.0, truePeakDb = -300.0; };
    Rendered render (const juce::File& file, double rate, const RenderSource& s, double minimumSeconds,
                     float from, float to, double startSeconds = 0.0)
    {
        ArrangementMixdownJob job (file, rate, s.clips, s.notes, s.midiBpm, s.gains, s.master, {}, minimumSeconds, true,
                                   s.expression, startSeconds, 0.0, s.instruments, s.automation);
        job.setControl (control, from, to, [this] { return shouldExit(); });
        job.runJob();
        return { job.succeeded(), job.renderedSamples(), job.renderedPeak(), job.loudness().integratedLufs, job.loudness().truePeakDb };
    }

    std::shared_ptr<ExportControl> control;
    std::function<void (FolderExportResult)> onDone;
    FolderExportResult result;
    bool made = false;
};

// ── Mix stems ────────────────────────────────────────────────────────────────
class StemJob final : public FolderJob
{
public:
    StemJob (StemExport e, std::shared_ptr<ExportControl> c, std::function<void (FolderExportResult)> done)
        : FolderJob ("Songboard mix stems", std::move (c), std::move (done)), spec (std::move (e)) {}

private:
    // The linear half of the master, the same for the mix and every stem.
    static void withoutDynamics (MixdownMasterSettings& m)
    {
        m.smartOn = false; m.smartAmount = 0.0f;
        m.smartOnAutomation.clear(); m.smartAmountAutomation.clear(); m.smartModeAutomation.clear();
        m.limiterCeilingDb = 0.0f; m.limiterAutomation.clear();
        m.targetLufs = 0.0;
    }

    void run() override
    {
        if (spec.lanes.empty()) { fail ("There are no separate parts to export."); return; }
        if (! makeFolder (spec.folder)) return;
        const float step = 1.0f / (float) (spec.lanes.size() + 2);       // the mix, the lanes, the check
        withoutDynamics (spec.mix.master);
        const auto mixFile = spec.folder.getChildFile ("Mix before limiter.wav");
        control->setStage ("Rendering the mix to check against");
        const auto mix = render (mixFile, spec.sampleRate, spec.mix, 0.0, 0.0f, step);
        if (stopped()) return;
        if (! mix.ok) { fail ("The mix could not be rendered."); return; }
        result.seconds = (double) mix.samples / spec.sampleRate;
        if (spec.folder.getBytesFreeOnVolume() < mixFile.getSize() * (juce::int64) (spec.lanes.size() + 1))
        {
            fail ("There is not enough free space: these stems need " + juce::File::descriptionOfSizeInBytes (mixFile.getSize() * (juce::int64) spec.lanes.size()) + ".");
            return;
        }
        std::vector<juce::File> files;
        for (size_t i = 0; i < spec.lanes.size(); ++i)
        {
            auto& lane = spec.lanes[i];
            control->setStage ("Rendering " + lane.name + ", " + juce::String ((int) i + 1) + " of " + juce::String ((int) spec.lanes.size()));
            lane.source.master = spec.mix.master;
            const auto file = spec.folder.getChildFile (numbered ((int) files.size() + 1, spec.title + " - " + lane.name));
            const auto r = render (file, spec.sampleRate, lane.source, result.seconds, step * (float) (i + 1), step * (float) (i + 2));
            if (stopped()) return;
            if (! r.ok) { fail (lane.name + " could not be rendered."); return; }
            if (r.samples != mix.samples) { fail (lane.name + " came out a different length from the mix."); return; }
            if (r.peak <= 1.0e-5f) { file.deleteFile(); ++result.leftOut; continue; }     // a mic nobody used
            files.push_back (file);
        }
        if (files.empty()) { fail ("Every part of this mix is silent."); return; }
        result.files = (int) files.size();
        control->setStage ("Checking that the stems add up to the mix");
        if (! check (mixFile, files, step * (float) (spec.lanes.size() + 1))) return;

        juce::String text;
        text << spec.title << ": mix stems from Sattari Songboard" << juce::newLine << juce::newLine;
        for (const auto& f : files) text << f.getFileName() << juce::newLine;
        text << juce::newLine << "Every file starts with the mix and is as long as it. Put them all at the start of a project with every fader at 0 dB." << juce::newLine
             << "Together they make \"Mix before limiter.wav\" (measured difference: " << juce::String (result.sumErrorDb, 1) << " dB)." << juce::newLine << juce::newLine
             << spec.masterNote << juce::newLine;
        if (result.leftOut > 0) text << result.leftOut << (result.leftOut == 1 ? " silent channel was" : " silent channels were") << " left out." << juce::newLine;
        if (! spec.folder.getChildFile ("Read me.txt").replaceWithText (text)) fail ("The notes could not be written.");
    }

    bool check (const juce::File& mixFile, const std::vector<juce::File>& files, float from)
    {
        juce::AudioFormatManager formats; formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> mix (formats.createReaderFor (mixFile));
        std::vector<std::unique_ptr<juce::AudioFormatReader>> parts;
        for (const auto& f : files) parts.emplace_back (formats.createReaderFor (f));
        if (mix == nullptr || std::any_of (parts.begin(), parts.end(), [] (const auto& p) { return p == nullptr; }))
            return fail ("The stems could not be read back.");
        constexpr int size = 1 << 15;
        juce::AudioBuffer<float> whole (2, size), part (2, size);
        double error = 0.0, energy = 0.0;
        for (juce::int64 at = 0; at < mix->lengthInSamples; at += size)
        {
            if (stopped()) return false;
            const int n = (int) juce::jmin<juce::int64> (size, mix->lengthInSamples - at);
            if (! mix->read (&whole, 0, n, at, true, true)) return fail ("The mix could not be read back.");
            for (int c = 0; c < 2; ++c) for (int i = 0; i < n; ++i) energy += (double) whole.getSample (c, i) * whole.getSample (c, i);
            for (auto& p : parts)
            {
                if (! p->read (&part, 0, n, at, true, true)) return fail ("A stem could not be read back.");
                for (int c = 0; c < 2; ++c) whole.addFrom (c, 0, part, c, 0, n, -1.0f);
            }
            for (int c = 0; c < 2; ++c) for (int i = 0; i < n; ++i) error += (double) whole.getSample (c, i) * whole.getSample (c, i);
            control->progress = juce::jmax (control->progress.load(), from + (1.0f - from) * (float) at / (float) mix->lengthInSamples);
        }
        result.sumErrorDb = energy > 0.0 ? 10.0 * std::log10 (error / energy + 1.0e-20) : -200.0;
        // Above this something is missing from the stems, and saying "done" would be wrong.
        return result.sumErrorDb < -60.0
            || fail ("The stems do not add up to the mix (" + juce::String (result.sumErrorDb, 1) + " dB apart), so they were not kept.");
    }

    StemExport spec;
};

// ── Ableton Live set ─────────────────────────────────────────────────────────
class LiveSetJob final : public FolderJob
{
public:
    LiveSetJob (LiveSetExport e, std::shared_ptr<ExportControl> c, std::function<void (FolderExportResult)> done)
        : FolderJob ("Songboard Live set", std::move (c), std::move (done)), spec (std::move (e)) {}

private:
    void run() override
    {
        size_t total = 0;
        for (const auto& l : spec.lanes) total += l.blocks.size();
        if (total == 0) { fail ("There is nothing in the arrangement to put in a set."); return; }
        if (! makeFolder (spec.folder)) return;
        const auto samples = spec.folder.getChildFile ("Samples/Imported");
        if (samples.createDirectory().failed()) { fail ("The folder could not be created."); return; }

        // Beats since the start, as performed: the map's target of 60 BPM makes its
        // output seconds count beats.
        const TempoTimeMap beats (spec.tempo, 60.0);
        ableton::Set set;
        set.bpm = juce::jlimit (20.0, 999.0, spec.tempo.empty() ? 120.0 : spec.tempo.front().second);
        for (const auto& [seconds, bpm] : spec.tempo) set.tempoSteps.emplace_back (beats.map (seconds), juce::jlimit (20.0, 999.0, bpm));
        for (const auto& [seconds, name] : spec.markers) set.locators.push_back ({ beats.map (seconds), name });

        int written = 0;
        for (const auto& lane : spec.lanes)
        {
            std::vector<ableton::Track> tracks;                          // this lane's, one per overlap
            auto blocks = lane.blocks;
            std::stable_sort (blocks.begin(), blocks.end(), [] (const auto& a, const auto& b) { return a.start < b.start; });
            for (const auto& b : blocks)
            {
                if (stopped()) return;
                control->setStage ("Writing clip " + juce::String (written + 1) + " of " + juce::String ((int) total) + ", " + lane.name);
                const auto fileName = numbered (written + 1, lane.name + (b.name.isEmpty() || b.name == lane.name ? juce::String() : " - " + b.name));
                const auto file = samples.getChildFile (fileName);
                if (spec.folder.getBytesFreeOnVolume() < 512 * 1024 * 1024) { fail ("There is not enough free space to finish the set."); return; }
                const auto r = render (file, spec.sampleRate, b.source, 0.0, 0.98f * (float) written / (float) total, 0.98f * (float) (written + 1) / (float) total);
                if (stopped()) return;
                if (! r.ok) { fail ("A clip could not be rendered: " + (b.name.isEmpty() ? lane.name : b.name)); return; }
                ++written;
                if (r.peak <= 1.0e-5f) { file.deleteFile(); ++result.leftOut; continue; }

                const double length = (double) r.samples / spec.sampleRate;
                const double origin = beats.map (b.fileStart);           // the file's own beat zero
                const double end = b.end > b.start ? juce::jmin (b.end, b.fileStart + length) : b.fileStart + length;
                ableton::Clip c;
                c.name = b.name.isEmpty() ? lane.name : b.name; c.colour = b.colour;
                c.relativePath = "Samples/Imported/" + fileName; c.absolutePath = file.getFullPathName();
                c.lengthSamples = r.samples; c.sampleRate = spec.sampleRate;
                c.warped = true; c.warpMode = b.warp; c.gain = b.gain;
                c.start = beats.map (b.start); c.end = beats.map (end);
                c.sourceStart = c.start - origin; c.sourceEnd = c.end - origin;
                c.sourceLength = beats.map (b.fileStart + length) - origin;
                c.fadeIn = b.fadeIn > 0.0 ? beats.map (b.start + b.fadeIn) - c.start : 0.0;
                c.fadeOut = b.fadeOut > 0.0 ? c.end - beats.map (end - b.fadeOut) : 0.0;
                c.warpMarkers.emplace_back (0.0, 0.0);
                for (const double t : beats.breakpointsIn (b.fileStart, b.fileStart + length)) c.warpMarkers.emplace_back (t - b.fileStart, beats.map (t) - origin);
                c.warpMarkers.emplace_back (length, c.sourceLength);

                auto track = std::find_if (tracks.begin(), tracks.end(), [&] (const auto& t) { return t.clips.back().end <= c.start + 1.0e-6; });
                if (track == tracks.end())
                {
                    ableton::Track t;
                    t.name = lane.name + (tracks.empty() ? juce::String() : " " + juce::String ((int) tracks.size() + 1));
                    t.colour = lane.colour;
                    tracks.push_back (std::move (t));
                    track = tracks.end() - 1;
                }
                // Volume holds one value between blocks and steps to the next at its start.
                const float before = track->volume.empty() ? 1.0f : track->volume.back().second;
                const bool flat = std::all_of (b.volume.begin(), b.volume.end(), [] (const auto& p) { return std::abs (p.second - 1.0f) < 1.0e-4f; });
                if (! flat || std::abs (before - 1.0f) > 1.0e-4f)
                {
                    if (! track->clips.empty()) track->volume.emplace_back (c.start, before);
                    if (b.volume.empty()) track->volume.emplace_back (c.start, 1.0f);
                    for (const auto& [t, v] : b.volume) track->volume.emplace_back (juce::jlimit (c.start, c.end, beats.map (t)), v);
                }
                track->clips.push_back (std::move (c));
                ++result.files;
            }
            for (auto& t : tracks) set.tracks.push_back (std::move (t));
        }
        if (set.tracks.empty()) { fail ("Every part of this mix is silent."); return; }
        control->setStage ("Writing the Live set");
        result.mainFile = spec.folder.getChildFile (spec.title + ".als");
        if (const auto saved = ableton::writeSet (set, result.mainFile); saved.failed()) { fail (saved.getErrorMessage()); return; }
        juce::String text;
        text << spec.title << ": Ableton Live set from Sattari Songboard" << juce::newLine << juce::newLine
             << "Open " << result.mainFile.getFileName() << " in Ableton Live 12. Keep it beside the Samples folder." << juce::newLine << juce::newLine
             << "Clips sit where they are in your arrangement and are warped to its tempo, so changing Live's tempo re-times the whole mix." << juce::newLine
             << "Pull a clip's edge to hear up to 8 more bars of that track. Level moves are volume automation. Markers show where each track takes over." << juce::newLine
             << "EQ and filter moves are in the audio. Blocks with echo or reverb are rendered whole, so those have nothing to pull out." << juce::newLine
             << "The master level, master effects, auto master and limiter are not in the set." << juce::newLine;
        if (! spec.folder.getChildFile ("Read me.txt").replaceWithText (text)) fail ("The notes could not be written.");
    }

    LiveSetExport spec;
};
}

std::vector<std::pair<double, float>> tidiedCurve (const std::vector<std::pair<double, float>>& in, float tolerance, float longestStep)
{
    std::vector<std::pair<double, float>> kept;
    if (in.empty()) return kept;
    kept.push_back (in.front());
    for (size_t anchor = 0; anchor + 1 < in.size();)
    {
        // Furthest point that one straight line can reach without missing any between.
        const auto& a = in[anchor];
        size_t reach = anchor + 1;
        double low = -1.0e12, high = 1.0e12;
        for (size_t i = anchor + 1; i < in.size(); ++i)
        {
            const double dt = in[i].first - a.first;
            if (dt <= 1.0e-9) { if (std::abs (in[i].second - a.second) > tolerance) { if (i == anchor + 1) reach = i; break; } reach = i; continue; }
            const double slope = (in[i].second - a.second) / dt;
            if (slope < low || slope > high) break;
            reach = i;
            low = juce::jmax (low, (in[i].second - tolerance - a.second) / dt);
            high = juce::jmin (high, (in[i].second + tolerance - a.second) / dt);
        }
        const auto& b = in[reach];
        const int parts = b.first - a.first > 1.0e-6 ? juce::jlimit (1, 64, (int) std::ceil (std::abs (b.second - a.second) / longestStep)) : 1;
        for (int p = 1; p <= parts; ++p)
            kept.emplace_back (a.first + (b.first - a.first) * p / parts, a.second + (b.second - a.second) * (float) p / (float) parts);
        anchor = reach;
    }
    return kept;
}

// ── Share page ───────────────────────────────────────────────────────────────
class ShareJob final : public FolderJob
{
public:
    ShareJob (ShareExport e, std::shared_ptr<ExportControl> c, std::function<void (FolderExportResult)> done)
        : FolderJob ("Songboard share page", std::move (c), std::move (done)), spec (std::move (e)) {}

private:
    void run() override
    {
        if (! makeFolder (spec.folder)) return;
        // Rendered whole first: the loudness target needs the whole mix before any of it is written.
        const auto wav = spec.folder.getChildFile ("mix-rendering.wav");
        control->setStage ("Rendering the mix");
        const auto mix = render (wav, spec.sampleRate, spec.mix, 0.0, 0.0f, 0.8f);
        if (stopped()) return;
        if (! mix.ok || mix.samples <= 0) { fail ("The mix could not be rendered."); return; }
        if (mix.peak <= 1.0e-5f) { fail ("This mix is silent, so there is nothing to share."); return; }
        auto& page = spec.page;
        page.seconds = result.seconds = (double) mix.samples / spec.sampleRate;
        page.lufs = result.lufs = mix.lufs; result.truePeakDb = mix.truePeakDb;

        control->setStage ("Making the audio smaller");
        share::PeakFolder peaks (mix.samples, share::PeakFolder::countFor (page.seconds));
        const auto audio = share::writeShareAudio (wav, spec.folder, "mix",
            [this] (float p) { control->progress = 0.8f + 0.19f * p; }, [this] { return stopped(); }, &peaks);
        wav.deleteFile();
        if (stopped()) return;
        if (audio == juce::File()) { fail ("The audio for the page could not be written."); return; }
        page.audio = audio.getFileName();
        page.peaks = peaks.bytes();
        // Nothing on the page may point past the end of the audio.
        page.tracks.erase (std::remove_if (page.tracks.begin(), page.tracks.end(), [&] (const auto& t) { return t.seconds >= page.seconds; }), page.tracks.end());
        for (auto& row : page.rows)
            for (auto& b : row.blocks) { b.start = juce::jlimit (0.0, page.seconds, b.start); b.end = juce::jlimit (0.0, page.seconds, b.end); }

        control->setStage ("Writing the page");
        const auto index = spec.folder.getChildFile ("index.html");
        if (! index.replaceWithText (share::page (page), false, false, "\n")
            || ! spec.folder.getChildFile ("mix.js").replaceWithText (share::dataScript (page), false, false, "\n")
            || ! spec.folder.getChildFile ("Read me.txt").replaceWithText (share::readMe (page)))
        { fail ("The page could not be written."); return; }
        result.mainFile = index;
        result.files = (int) page.tracks.size();
    }

    ShareExport spec;
};

juce::ThreadPoolJob* makeStemExportJob (StemExport e, std::shared_ptr<ExportControl> c, std::function<void (FolderExportResult)> done)
{ return new StemJob (std::move (e), std::move (c), std::move (done)); }
juce::ThreadPoolJob* makeLiveSetExportJob (LiveSetExport e, std::shared_ptr<ExportControl> c, std::function<void (FolderExportResult)> done)
{ return new LiveSetJob (std::move (e), std::move (c), std::move (done)); }
juce::ThreadPoolJob* makeShareExportJob (ShareExport e, std::shared_ptr<ExportControl> c, std::function<void (FolderExportResult)> done)
{ return new ShareJob (std::move (e), std::move (c), std::move (done)); }
} // namespace stemdeck::offline
