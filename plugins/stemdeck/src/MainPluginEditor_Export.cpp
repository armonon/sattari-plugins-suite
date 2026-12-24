// Export: everything that turns the arrangement into files, and the Export page
// (BlocksExportView.h) that starts it, shows how far it is and stops it.
//
// One export runs at a time (activeExport). The message thread reads the arrangement
// into a plain description; a worker on uiWorkPool renders it. The same clips, curves
// and master settings feed every format, so none of them can disagree with playback.
#include "MainPluginEditor.h"
#include "MainPluginEditorInternal.h"
#include "ArrangementExportJobs.h"
#include "ArrangementExportPlan.h"
#include "SessionExport.h"

using namespace sdedit;
namespace blk = stemdeck::blocks;
namespace off = stemdeck::offline;
using off::MixdownClip;
using off::MixdownMasterSettings;
using off::ArrangementMixdownJob;
using stemdeck::session::MixTracklist;
using stemdeck::session::SessionExport;

namespace
{
using Points = std::vector<std::pair<double, float>>;
constexpr const char* kDefaultTitle = "Songboard Mix";

juce::String letterOf (int channel)
{ return juce::isPositiveAndBelow (channel, 26) ? juce::String::charToString ((juce::juce_wchar) ('A' + channel)) : juce::String(); }

// The timeline keeps captured names in capitals; files and tracks do not shout.
juce::String plainLaneName (const juce::String& name)
{
    if (name == "INPUT RAW") return "Mic";
    if (name.isEmpty() || name != name.toUpperCase()) return name;
    auto words = juce::StringArray::fromTokens (name.toLowerCase(), false);
    for (auto& w : words) w = w.substring (0, 1).toUpperCase() + w.substring (1);
    return words.joinIntoString (" ");
}
// A Session region is labelled "Song · bar 9"; the song is the track.
juce::String trackOf (const juce::String& label)
{
    const auto cut = label.lastIndexOf (u8 (" \xc2\xb7 bar "));
    return cut > 0 ? label.substring (0, cut) : label;
}
off::RenderSource sourceFrom (const std::vector<MixdownClip>& clips)
{
    off::RenderSource s;
    s.clips = clips; s.gains.fill (1.0f);
    s.master.limiterCeilingDb = 0.0f;            // neutral: no limiter, no trim
    return s;
}
bool isFlat (const Points& p, float at) { return std::all_of (p.begin(), p.end(), [at] (const auto& v) { return std::abs (v.second - at) < 1.0e-4f; }); }
// Keep a curve inside [from, to] and hold its end values outside.
Points held (const Points& p, double from, double to)
{
    if (p.empty()) return p;
    Points out { { from, stemdeck::stemprint::levelAt (p, from) } };
    for (const auto& v : p) if (v.first > from && v.first < to) out.push_back (v);
    out.emplace_back (to, stemdeck::stemprint::levelAt (p, to));
    return out;
}
void shift (Points& p, double by) { for (auto& v : p) v.first += by; }
}

// One clip as playback hears it: lane and clip level, fades and every curve.
bool MainPluginEditor::mixdownClipFor (int lane, const ArrangementRecorderView::LaneClip& clip, MixdownClip& mix) const
{
    if (! clip.active || ! clip.file.existsAsFile() || clip.durationSeconds <= 0.0) return false;
    const double start = juce::jlimit (0.0, clip.durationSeconds, clip.trimStartSeconds);
    const double end = juce::jlimit (start, clip.durationSeconds, clip.trimEndSeconds > 0.0 ? clip.trimEndSeconds : clip.durationSeconds);
    if (end - start <= 0.001) return false;
    mix.file = arrangementView.playedFile (lane, clip);      // a pitched row plays its re-render
    mix.timelineStart = clip.timelineStartSeconds;
    mix.sourceStart = start;
    mix.length = end - start;
    mix.fadeIn = clip.fadeInSeconds;
    mix.fadeOut = clip.fadeOutSeconds;
    mix.gain = arrangementView.laneGainLinear (lane) * juce::Decibels::decibelsToGain (clip.gainDb);
    auto curves = arrangementView.automationForClip (lane, clip);     // empty for the master lane
    mix.gainAutomation   = std::move (curves.gain);
    mix.lowAutomation    = std::move (curves.low);
    mix.midAutomation    = std::move (curves.mid);
    mix.highAutomation   = std::move (curves.high);
    mix.filterAutomation = std::move (curves.filter);
    mix.reverbAutomation = std::move (curves.reverb);
    mix.echoAutomation   = std::move (curves.echo);
    return true;
}

double MainPluginEditor::arrangementPerformedBpm (bool& assumed) const
{
    const double recorded = arrangementView.performedBpm();
    assumed = ! (recorded > 0.0);
    if (! assumed) return recorded;
    return juce::jlimit (40.0, 240.0,
                         (double) processorRef.parameters().getRawParameterValue ("masterBpm")->load());
}

void MainPluginEditor::exportArrangementMixdownAtTempo()
{
    if (! stemdeck::offline::available())
    {
        recordStatus.setText ("This build has no key-locked stretcher, so it cannot re-export at another tempo",
                              juce::dontSendNotification);
        return;
    }
    bool assumed = false;
    const double performed = arrangementPerformedBpm (assumed);
    auto* window = new juce::AlertWindow (
        "Export at another tempo",
        "Performed at " + juce::String (performed, 2) + " BPM"
            + (assumed ? " (not recorded with this take; using the current master tempo)" : "")
            + (arrangementView.performedTempoVaried()
                   ? " at the start; the tempo moved during the take.\nEach section is re-timed by its own tempo, so the whole export sits on one grid (synced channels)." : ".")
            + "\nEvery clip, fade and automation point re-times. Pitch is kept.",
        juce::MessageBoxIconType::NoIcon, this);
    window->addTextEditor ("bpm", juce::String (performed, 2), "Export tempo (BPM)");
    window->addButton ("Export...", 1, juce::KeyPress (juce::KeyPress::returnKey));
    window->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    window->enterModalState (true, juce::ModalCallbackFunction::create (
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), window] (int result)
        {
            const double target = window->getTextEditorContents ("bpm").getDoubleValue();
            if (safe == nullptr || result != 1) return;
            if (! (target >= 40.0 && target <= 240.0))
            {
                safe->recordStatus.setText ("Export tempo must be between 40 and 240 BPM",
                                            juce::dontSendNotification);
                return;
            }
            safe->exportArrangementMixdown (target);
        }), true);
}

// What the export would render now: every audible lane's clips with their fades,
// gains and automation, MIDI, and the master settings. laneFilter, when given,
// keeps only the lanes it accepts (a stem soloed for a check, for instance).
std::shared_ptr<MainPluginEditor::ArrangementExportPlan>
MainPluginEditor::buildArrangementExportPlan (const std::function<bool (int)>& laneFilter, double targetBpm)
{
    const auto& lanes = arrangementView.getClips();
    std::vector<MixdownClip> clips;
    lastRedrivenClips = lastStretchedPrintClips = 0;
    lastRedriveNotes = {};
    const auto redriveFor = makeRedriveFor (targetBpm);   // MainPluginEditor_Redrive.cpp
    std::vector<PrintedBlockRef> printed;   // stem blocks, for playing their channel as one below
    for (int lane = 0; lane < ArrangementRecorderView::numLanes;
         ++lane)
    {
        if (! arrangementView.laneAudible (lane) || (laneFilter && ! laneFilter (lane)))
            continue;
        for (const auto& clip : lanes[(size_t) lane])
        {
            MixdownClip mix;
            if (! mixdownClipFor (lane, clip, mix)) continue;
            if (clip.performed != nullptr && clip.performed->channel != nullptr)
            {
                printed.push_back ({ clips.size(), lane, &clip });
                if (redriveFor)
                {
                    mix.redrive = redriveFor (*clip.performed->channel, clip.performed->stem, arrangementView.getLanePitch (lane));
                    ++(mix.redrive != nullptr ? lastRedrivenClips : lastStretchedPrintClips);
                }
            }
            else if (redriveFor && clip.performed != nullptr) ++lastStretchedPrintClips;
            clips.push_back (std::move (mix));
        }
    }
    addWholeChannels (clips, printed, laneFilter, targetBpm, redriveFor);   // MainPluginEditor_Redrive.cpp

    bool hasEditableMidi=false;for(int lane=0;lane<ArrangementRecorderView::numEditableLanes;++lane)hasEditableMidi|=arrangementView.laneAudible(lane)&&(!laneFilter||laneFilter(lane))&&arrangementView.numMidiClips(lane)>0;
    bool usingPrintedMaster = false;
    if (!hasEditableMidi && clips.empty()
        && arrangementView.laneAudible (
            ArrangementRecorderView::masterLane)
        && (! laneFilter || laneFilter (ArrangementRecorderView::masterLane)))
    {
        const int lane = ArrangementRecorderView::masterLane;
        for (const auto& clip : lanes[(size_t) lane])
        {
            MixdownClip mix;
            if (! mixdownClipFor (lane, clip, mix)) continue;
            clips.push_back (std::move (mix));
        }
        usingPrintedMaster = ! clips.empty();
    }

    const double midiBpm = juce::jlimit (
        40.0, 240.0,
        (double) processorRef.parameters()
            .getRawParameterValue ("masterBpm")->load());
    const double secsPerBeat = 60.0 / midiBpm;
    std::vector<MidiClipPlayer::SourceNote> midiNotes;
    std::vector<MidiClipPlayer::SourceExpression> midiExpression;
    std::vector<MidiClipPlayer::LaneInstrument> midiInstruments;
    std::vector<MidiClipPlayer::LaneAutomation> midiAutomation;
    std::array<float, MidiClipPlayer::numLanes> midiGains {};
    midiGains.fill (1.0f);
    for (int lane = 0;
         lane < ArrangementRecorderView::numEditableLanes; ++lane)
    {
        if (! arrangementView.laneAudible (lane) || (laneFilter && ! laneFilter (lane)))
        {
            midiGains[(size_t) lane] = 0.0f;
            continue;
        }
        midiGains[(size_t) lane] =
            arrangementView.laneGainLinear (lane);
        midiAutomation.push_back(arrangementView.midiLaneAutomation(lane));
        for (int clip = 0;
             clip < arrangementView.numMidiClips (lane); ++clip)
        {
            const double startBeats =
                arrangementView.midiClipStart (lane, clip)
                / secsPerBeat;
            if(const auto* data=arrangementView.midiClipData(lane,clip);data&&!data->active)continue;
            if(const auto* data=arrangementView.midiClipData(lane,clip))
            {for(const auto& e:data->expression)midiExpression.push_back({lane,startBeats+e.timeBeats,e.status,e.data1,e.data2});if(data->samplerFile!=juce::File{})midiInstruments.push_back({lane,data->samplerFile,data->rootNote,data->oneShot});}
            for (const auto& note :
                 arrangementView.midiClipNotes (lane, clip))
                midiNotes.push_back ({
                    lane, note.pitch,
                    startBeats + note.startBeats,
                    note.lengthBeats, note.velocity, note.channel, note.releaseVelocity
                });
        }
    }

    MixdownMasterSettings mixdownMaster;
    auto value = [this] (const juce::String& id, float fallback)
    {
        if (auto* parameter =
                processorRef.parameters().getRawParameterValue (id))
            return parameter->load();
        return fallback;
    };
    if (! usingPrintedMaster)
    {
        mixdownMaster.gainDb = value ("master", 0.0f);
        mixdownMaster.fxX = value ("masterFxX", 0.5f);
        mixdownMaster.fxY = value ("masterFxY", 0.0f);
        mixdownMaster.smartOn = value ("smartMasterOn", 0.0f) > 0.5f;
        mixdownMaster.smartMode = (int) std::round (
            value ("smartMasterMode", 0.0f));
        mixdownMaster.smartAmount = value ("smartMasterAmount", 0.0f);
        mixdownMaster.limiterCeilingDb = value ("limiterCeiling", -1.0f);
        const auto& performedMaster =
            arrangementView.capturedMasterAutomation();
        mixdownMaster.gainAutomation = performedMaster.gainDb;
        mixdownMaster.fxXAutomation = performedMaster.fxX;
        mixdownMaster.fxYAutomation = performedMaster.fxY;
        mixdownMaster.smartAmountAutomation = performedMaster.smartAmount;
        mixdownMaster.smartModeAutomation = performedMaster.smartMode;
        mixdownMaster.smartOnAutomation = performedMaster.smartOn;
        mixdownMaster.limiterAutomation = performedMaster.limiterCeilingDb;
    }
    else
    {
        // The reference lane is already the finished live bus. Keep export neutral
        // so its performed gain, Smart Master, FX and limiter are not applied twice.
        mixdownMaster.gainDb = 0.0f;
        mixdownMaster.fxX = 0.5f;
        mixdownMaster.fxY = 0.0f;
        mixdownMaster.smartOn = false;
        mixdownMaster.smartAmount = 0.0f;
        mixdownMaster.limiterCeilingDb = 0.0f;
    }
    // Master page > Export loudness. Aiming needs the limiter, so a printed master
    // aimed at a loudness gets it too (it only acts on what would cross the ceiling).
    mixdownMaster.targetLufs = processorRef.getExportLoudnessTarget();
    if (mixdownMaster.targetLufs < 0.0 && mixdownMaster.limiterCeilingDb >= 0.0f)
        mixdownMaster.limiterCeilingDb = value ("limiterCeiling", -1.0f);

    auto plan = std::make_shared<ArrangementExportPlan>();
    plan->clips = std::move (clips);
    plan->midiNotes = std::move (midiNotes);
    plan->midiExpression = std::move (midiExpression);
    plan->midiInstruments = std::move (midiInstruments);
    plan->midiAutomation = std::move (midiAutomation);
    plan->midiGains = midiGains;
    plan->midiBpm = midiBpm;
    plan->master = mixdownMaster;
    return plan;
}

void MainPluginEditor::exportArrangementMixdown (double targetBpm)
{
    if (exportIsBusy()) return;
    auto plan = buildArrangementExportPlan ({}, targetBpm);
    if (plan->empty())
    {
        showExportResult ("There is nothing in the arrangement to export yet.", true);
        recordStatus.setText (
            juce::String::fromUTF8 ("Nothing to export  \xe2\x80\xa2  record, import, or arrange audio first"),
            juce::dontSendNotification);
        return;
    }

    chooseExportDestination ("Export the finished mix",
        exportFolderSuggestion().getChildFile (targetBpm > 0.0 ? "Songboard Final Mix " + juce::String (targetBpm, 1) + " BPM.wav"
                                                               : juce::String ("Songboard Final Mix.wav")), "*.wav",
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), targetBpm, plan] (juce::File chosen) mutable
        {
            if (safe == nullptr || safe->exportIsBusy()) return;
            safe->showExportCenter();                      // progress, Cancel and the result are shown there
            safe->startArrangementExport (std::move (plan), chosen.withFileExtension ("wav"), targetBpm, {});
        });
}

bool MainPluginEditor::exportArrangementMixdownTo (const juce::File& destination, double targetBpm,
                                                   const std::function<bool (int)>& laneFilter,
                                                   std::function<void (const ArrangementExportResult&)> onDone)
{
    if (juce::String pitching; rowPitchPending (pitching)) return false;      // the row would export unpitched
    auto plan = buildArrangementExportPlan (laneFilter, targetBpm);
    if (plan->empty() || activeExport != nullptr) return false;
    startArrangementExport (std::move (plan), destination, targetBpm, std::move (onDone));
    return true;
}

void MainPluginEditor::startArrangementExport (std::shared_ptr<ArrangementExportPlan> plan, juce::File destination,
                                               double targetBpm, std::function<void (const ArrangementExportResult&)> onDone)
{
    auto safe = juce::Component::SafePointer<MainPluginEditor> (this);
    safe->recordStatus.setText (
        targetBpm > 0.0 ? juce::String ("Rendering final mix at ") + juce::String (targetBpm, 1) + " BPM (key-locked stretch)..." : juce::String ("Rendering final mix..."),
        juce::dontSendNotification);
    bool assumedTempo = false;
    const double performedBpm = safe->arrangementPerformedBpm (assumedTempo);
    const juce::String tempoNote =
        targetBpm > 0.0
            ? juce::String::fromUTF8 ("  \xe2\x80\xa2  ") + juce::String (performedBpm, 1)
                  + " -> " + juce::String (targetBpm, 1) + " BPM, key-locked"
                  + (assumedTempo ? " (performed tempo assumed)" : "")
            : juce::String();
    auto control = beginExport (targetBpm > 0.0 ? "Rendering the mix at " + juce::String (targetBpm, 1) + " BPM" : juce::String ("Rendering the mix"));
    auto loudness = std::make_shared<ArrangementMixdownJob::LoudnessReport>();
    auto* job = new ArrangementMixdownJob (
            destination,
            safe->processorRef.getRecordingSampleRate(),
            std::move (plan->clips),
            std::move (plan->midiNotes),
            plan->midiBpm,
            plan->midiGains,
            plan->master,
            [safe, tempoNote, retimed = targetBpm > 0.0, targetBpm, stamp = arrangementStamp(), control, loudness, onDone] (bool ok, juce::File file, float peak)
            {
                if (safe != nullptr && safe->activeExport == control)
                {
                    safe->activeExport.reset();
                    if (ok)
                    {
                        safe->lastMixExport = { file, targetBpm, stamp };
                        safe->showExportResult ("Wrote " + file.getFileName()
                            + (loudness->integratedLufs > -70.0 ? ": " + juce::String (loudness->integratedLufs, 1) + " LUFS, highest true peak "
                                                                      + juce::String (loudness->truePeakDb, 1) + " dBTP." : juce::String (".")), false, file);
                    }
                    else safe->showExportResult (control->cancelled.load() ? juce::String ("Cancelled. Nothing was written.")
                                                 : retimed ? juce::String ("The mix could not be re-timed or written.") : juce::String ("The mix could not be written."),
                                                 ! control->cancelled.load());
                    if (safe->onExportFinished) safe->onExportFinished (ok, file);
                }
                if (onDone) onDone ({ ok, file, peak, loudness->integratedLufs, loudness->truePeakDb });
                if (safe == nullptr) return;
                if (ok && loudness->integratedLufs > -70.0)
                {
                    safe->recordStatus.setText ("Exported final mix: " + file.getFileName()
                        + juce::String::fromUTF8 ("  \xe2\x80\xa2  ") + juce::String (loudness->integratedLufs, 1) + " LUFS, "
                        + juce::String (loudness->truePeakDb, 1) + " dBTP" + tempoNote, juce::dontSendNotification);
                    return;
                }
                safe->recordStatus.setText (
                    ok
                        ? "Exported final mix: "
                              + file.getFileName()
                              + juce::String::fromUTF8 ("  \xe2\x80\xa2  peak ")
                              + juce::String (
                                  juce::Decibels::gainToDecibels (
                                      juce::jmax (
                                          peak, 1.0e-9f)),
                                  1)
                              + " dBFS" + tempoNote
                        : retimed ? juce::String ("Tempo re-export failed: a clip could not be stretched or written")
                                  : juce::String ("Final mix export failed"),
                    juce::dontSendNotification);
            },0,false,std::move(plan->midiExpression),0,0,std::move(plan->midiInstruments),std::move(plan->midiAutomation));
    job->onLoudness = [loudness] (const ArrangementMixdownJob::LoudnessReport& r) { *loudness = r; };
    if (targetBpm > 0.0)
    {
        // The recorded master-tempo curve, so a take whose tempo moved still lands on one grid.
        job->setTempoRetime (performedTempoCurve(), targetBpm);
        job->onRedriveProgress = [safe, targetBpm] (float p)
        {
            if (safe != nullptr)
                safe->recordStatus.setText ("Rendering from the source at " + juce::String (targetBpm, 1) + " BPM: "
                                            + juce::String (juce::roundToInt (100.0f * p)) + "%", juce::dontSendNotification);
        };
    }
    job->setControl (control);
    safe->uiWorkPool.addJob (job, true);
}

// ── Where it goes ────────────────────────────────────────────────────────────
// `suggested` is the file or folder offered. Tools and tests answer for the user.
void MainPluginEditor::chooseExportDestination (const juce::String& title, const juce::File& suggested, const juce::String& wildcard,
                                                std::function<void (juce::File)> use)
{
    if (exportDestinationForTests) { use (exportDestinationForTests (suggested)); return; }
    auto chooser = std::make_shared<juce::FileChooser> (title, suggested, wildcard);
    const int flags = juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                    | (wildcard.isNotEmpty() ? juce::FileBrowserComponent::warnAboutOverwriting : 0);
    chooser->launchAsync (flags, [chooser, use = std::move (use)] (const juce::FileChooser& fc)
    {
        if (const auto chosen = fc.getResult(); chosen != juce::File()) use (chosen);
    });
}

juce::File MainPluginEditor::exportFolderSuggestion() const
{
    return lastMixExport.file != juce::File() && lastMixExport.file.getParentDirectory().isDirectory()
               ? lastMixExport.file.getParentDirectory() : juce::File::getSpecialLocation (juce::File::userMusicDirectory);
}

bool MainPluginEditor::exportIsBusy()
{
    // A row being pitched plays its print until the render lands; an export now would
    // not have the pitch in it.
    if (juce::String pitching; activeExport == nullptr && rowPitchPending (pitching))
    {
        showExportResult ("Wait a moment: " + pitching + ". The export starts once it is done.", true);
        recordStatus.setText (pitching + ". Export when it is done.", juce::dontSendNotification);
        return true;
    }
    if (activeExport == nullptr) return false;
    showExportResult ("Wait for the export that is running, or cancel it first.", true);
    return true;
}

std::shared_ptr<off::ExportControl> MainPluginEditor::beginExport (const juce::String& stage)
{
    exportResultFile = juce::File(); exportResult.clear(); exportResultWarns = false;
    activeExport = std::make_shared<off::ExportControl>();
    activeExport->setStage (stage);
    refreshExportPage();
    return activeExport;
}

void MainPluginEditor::showExportResult (const juce::String& words, bool warns, const juce::File& file)
{
    exportResult = words; exportResultWarns = warns;
    if (file != juce::File()) exportResultFile = file;
    refreshExportPage();
}

// ── Mix stems ────────────────────────────────────────────────────────────────
void MainPluginEditor::exportMixStems()
{
    if (exportIsBusy()) return;
    auto mix = buildArrangementExportPlan ({});
    const double mixPlaysRecordings = getLastWholeChannelSeconds();   // MainPluginEditor_Redrive.cpp
    off::StemExport e;
    e.sampleRate = processorRef.getRecordingSampleRate();
    const auto source = [] (const ArrangementExportPlan& p)
    {
        off::RenderSource s;
        s.clips = p.clips; s.notes = p.midiNotes; s.expression = p.midiExpression; s.instruments = p.midiInstruments;
        s.automation = p.midiAutomation; s.gains = p.midiGains; s.midiBpm = p.midiBpm; s.master = p.master;
        return s;
    };
    e.mix = source (*mix);
    juce::StringArray names;
    for (int pass = 0; pass < 2; ++pass)                       // stems first, as on the Arrange screen
        for (int lane = 0; lane < ArrangementRecorderView::numLanes; ++lane)
        {
            const auto& track = arrangementView.getTrackState (lane);
            if ((track.type == ArrangementRecorderView::TrackType::StemLayer) != (pass == 0)) continue;
            const auto part = buildArrangementExportPlan ([lane] (int l) { return l == lane; });
            if (part->empty()) continue;
            auto name = plainLaneName (track.name);
            if (name.isEmpty()) name = "Channel";
            const auto base = name;
            for (int n = 2; names.contains (name, true); ++n) name = base + " " + juce::String (n);
            names.add (name);
            e.lanes.push_back ({ name, source (*part) });
        }
    // Where nothing was edited the mix plays each channel's own recording, and the stems
    // are its prints, stretched one stem at a time; the stretcher is not linear, so the
    // two differ a little (about 0.5 dB under key lock). "Rest of the mix" holds that difference:
    // the mix's audio clips minus every stem's, so the stems still add up to the mix
    // exactly. A take with no such stretch has no Rest (it is silent and left out).
    if (! e.lanes.empty() && mixPlaysRecordings > 0.0)
    {
        auto rest = source (*mix);
        rest.notes = {}; rest.expression = {}; rest.instruments = {}; rest.automation = {}; rest.gains = {};   // MIDI is in its own stem
        for (const auto& [name, part] : e.lanes)
            for (auto clip : part.clips) { clip.gain = -clip.gain; rest.clips.push_back (std::move (clip)); }
        e.lanes.push_back ({ "Rest of the mix", std::move (rest) });
    }
    if (e.lanes.empty())
    {
        showExportResult (mix->empty() ? "There is nothing in the arrangement to export yet."
                                       : "Only the finished mix was recorded here, so there are no stems to export.", true);
        return;
    }
    juce::StringArray left;
    const auto& m = mix->master;
    const bool autoMaster = m.smartOn || std::any_of (m.smartOnAutomation.begin(), m.smartOnAutomation.end(), [] (const auto& p) { return p.second > 0.5f; });
    if (autoMaster) left.add ("auto master");
    left.add ("the limiter");
    if (m.targetLufs < 0.0) left.add ("the export loudness");
    e.masterNote = "The master level, filter and space are in every stem. Not in them, because they act on the whole mix: " + blk::joinWords (left) + ".";
    if (mixPlaysRecordings > 0.0)
        e.masterNote << " \"Rest of the mix\" is the little that is in the mix but in none of the stems"
                        " (each stem is stretched on its own, so they miss a trace of the song)."
                        " Play it with the stems and they match the mix exactly; without it they come out a little quieter than the mix.";

    chooseExportDestination ("Name the folder for the stems", exportFolderSuggestion().getChildFile (juce::String (kDefaultTitle) + " Stems"), {},
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), e = std::move (e)] (juce::File chosen) mutable
        {
            if (safe == nullptr || safe->exportIsBusy()) return;
            e.folder = chosen.exists() ? chosen.getNonexistentSibling() : chosen;
            e.title = chosen.getFileName().endsWithIgnoreCase (" stems") ? chosen.getFileName().dropLastCharacters (6) : chosen.getFileName();
            auto control = safe->beginExport ("Rendering stems");
            safe->uiWorkPool.addJob (off::makeStemExportJob (std::move (e), control, [safe] (off::FolderExportResult r)
            {
                if (safe == nullptr) return;
                safe->activeExport.reset();
                if (r.cancelled)  safe->showExportResult ("Cancelled. No stems were kept.", false);
                else if (! r.ok)  safe->showExportResult (r.problem, true);
                else
                {
                    auto words = "Wrote " + juce::String (r.files) + (r.files == 1 ? " stem, " : " stems, ") + SessionExport::timeText (r.seconds)
                               + " long. Together they match the mix before the limiter (" + juce::String (juce::roundToInt (r.sumErrorDb)) + " dB apart).";
                    if (r.leftOut > 0) words << " " << r.leftOut << (r.leftOut == 1 ? " silent channel was" : " silent channels were") << " left out.";
                    safe->showExportResult (words, false, r.folder);
                }
                if (safe->onExportFinished) safe->onExportFinished (r.ok, r.folder);
            }), true);
        });
}

// ── Ableton Live set ─────────────────────────────────────────────────────────
void MainPluginEditor::exportLiveSet()
{
    if (exportIsBusy()) return;
    using View = ArrangementRecorderView;
    auto& view = arrangementView;
    off::LiveSetExport e;
    e.sampleRate = processorRef.getRecordingSampleRate();
    e.tempo = performedTempoCurve();
    const off::TempoTimeMap beats (e.tempo, 60.0);
    const auto grey = stemdeck::tokens::c (stemdeck::tokens::blockOff);       // a stem colour means that stem only
    const double handle = 8.0 * 240.0 / juce::jmax (40.0, e.tempo.front().second);

    auto block = [&] (int lane, const View::LaneClip& clip, off::LiveSetExport::Block& b) -> bool
    {
        MixdownClip m;
        if (! mixdownClipFor (lane, clip, m)) return false;
        const bool stem = clip.performed != nullptr;
        b.name = trackOf (songLabel (clip.label.isNotEmpty() ? clip.label : clip.file.getFileNameWithoutExtension()));
        b.colour = stem ? stemdeck::tokens::blockFill (clip.performed->stem) : clip.colourArgb != 0 ? juce::Colour (clip.colourArgb) : grey;
        // Beats keeps drum hits sharp and Tones suits one line; a whole song needs Complex.
        b.warp = ! stem || clip.performed->stem == 3 ? stemdeck::ableton::WarpMode::complex
                 : clip.performed->stem == 1 ? stemdeck::ableton::WarpMode::beats : stemdeck::ableton::WarpMode::tones;
        const auto wet = [] (const Points& p) { return std::any_of (p.begin(), p.end(), [] (const auto& v) { return v.second > 0.0005f; }); };
        const bool rings = wet (m.reverbAutomation) || wet (m.echoAutomation);
        const double start = m.timelineStart, end = m.timelineStart + m.length;
        double before = 0.0, after = 0.0;
        if (! rings)
        {
            const double from = stem ? juce::jmax (0.0, clip.performed->from) : 0.0;
            const double until = stem ? juce::jmin (clip.durationSeconds, clip.performed->until) : clip.durationSeconds;
            before = juce::jlimit (0.0, handle, m.sourceStart - from);
            after  = juce::jlimit (0.0, handle, until - (m.sourceStart + m.length));
            b.start = start; b.end = end;
            b.fadeIn = m.fadeIn; b.fadeOut = m.fadeOut;
            // Level: what is constant goes on the clip, what moves goes on the fader.
            auto level = m.gainAutomation.empty() ? Points() : held (m.gainAutomation, start, end);
            float top = 0.0f;
            for (const auto& p : level) top = juce::jmax (top, p.second);
            float scale = stem ? 1.0f / stemdeck::stemprint::kHeadroom : 1.0f;      // prints are written at half level
            if (top / scale > 1.9f) scale = top / 1.9f;                             // a Live fader stops at +6 dB
            for (auto& p : level) p.second /= scale;
            b.gain = m.gain * (level.empty() ? 1.0f : scale);
            if (! isFlat (level, 1.0f)) b.volume = off::tidiedCurve (level);
            m.fadeIn = m.fadeOut = 0.0; m.gain = 1.0f;
            if (b.gain > 8.0f) { m.gain = b.gain / 8.0f; b.gain = 8.0f; }           // past what a clip's gain can do
            m.gainAutomation.clear();
            m.sourceStart -= before; m.length += before + after;
        }
        else { b.start = start; b.end = 0.0; }
        b.fileStart = start - before;
        const std::pair<Points*, float> tones[] { { &m.lowAutomation, 0.0f }, { &m.midAutomation, 0.0f }, { &m.highAutomation, 0.0f }, { &m.filterAutomation, 0.0f } };
        for (const auto& [curve, neutral] : tones)
        {
            *curve = held (*curve, start, end);
            if (isFlat (*curve, neutral)) curve->clear(); else shift (*curve, -b.fileStart);
        }
        for (auto* curve : { &m.reverbAutomation, &m.echoAutomation }) { if (! rings) curve->clear(); shift (*curve, -b.fileStart); }
        shift (m.gainAutomation, -b.fileStart);
        m.timelineStart = 0.0;
        b.source = sourceFrom ({ m });
        return true;
    };

    auto addLane = [&] (int lane)
    {
        if (! view.laneAudible (lane)) return;
        const auto& track = view.getTrackState (lane);
        const auto name = lane == View::masterLane ? juce::String ("Whole mix") : plainLaneName (track.name);
        std::map<int, off::LiveSetExport::Lane> parts;        // by source channel: a Live track cannot hold the overlap of a blend
        for (const auto& clip : view.getClips()[(size_t) lane])
        {
            off::LiveSetExport::Block b;
            if (! block (lane, clip, b)) continue;
            const int channel = clip.performed != nullptr ? clip.sourceChannel : -1;
            auto& part = parts[channel];
            part.name = name + (channel >= 0 ? " " + letterOf (channel) : juce::String());
            part.colour = b.colour;
            part.blocks.push_back (std::move (b));
        }
        for (auto& [channel, part] : parts) e.lanes.push_back (std::move (part));
        if (view.numMidiClips (lane) == 0) return;
        const auto plan = buildArrangementExportPlan ([lane] (int l) { return l == lane; });
        if (plan->midiNotes.empty()) return;
        off::LiveSetExport::Block b;                          // instruments go across as sound, tail included
        b.name = name; b.colour = grey;
        b.source = sourceFrom ({});
        b.source.notes = plan->midiNotes; b.source.expression = plan->midiExpression; b.source.instruments = plan->midiInstruments;
        b.source.automation = plan->midiAutomation; b.source.gains = plan->midiGains; b.source.midiBpm = plan->midiBpm;
        e.lanes.push_back ({ parts.empty() ? name : name + " notes", grey, { std::move (b) } });
    };
    for (int pass = 0; pass < 2; ++pass)
        for (int lane = 0; lane < View::numLanes; ++lane)
            if ((view.getTrackState (lane).type == View::TrackType::StemLayer) == (pass == 0)) addLane (lane);
    if (e.lanes.empty()) addLane (View::masterLane);          // only the finished mix was recorded
    if (e.lanes.empty()) { showExportResult ("There is nothing in the arrangement to export yet.", true); return; }
    for (const auto& t : arrangementTracklist (0.0).entries) e.markers.emplace_back (t.seconds, t.title);

    chooseExportDestination ("Name the folder for the Live set", exportFolderSuggestion().getChildFile (juce::String (kDefaultTitle) + " Project"), {},
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), e = std::move (e)] (juce::File chosen) mutable
        {
            if (safe == nullptr || safe->exportIsBusy()) return;
            e.folder = chosen.exists() ? chosen.getNonexistentSibling() : chosen;
            e.title = chosen.getFileName().endsWithIgnoreCase (" project") ? chosen.getFileName().dropLastCharacters (8) : chosen.getFileName();
            auto control = safe->beginExport ("Writing the Live set");
            safe->uiWorkPool.addJob (off::makeLiveSetExportJob (std::move (e), control, [safe] (off::FolderExportResult r)
            {
                if (safe == nullptr) return;
                safe->activeExport.reset();
                if (r.cancelled)  safe->showExportResult ("Cancelled. No Live set was kept.", false);
                else if (! r.ok)  safe->showExportResult (r.problem, true);
                else safe->showExportResult ("Wrote " + r.mainFile.getFileName() + " with " + juce::String (r.files) + (r.files == 1 ? " clip" : " clips")
                                             + ". Open it in Ableton Live 12, and keep its folder together.", false, r.mainFile);
                if (safe->onExportFinished) safe->onExportFinished (r.ok, r.mainFile);
            }), true);
        });
}

// ── Tracklist and cue sheet ──────────────────────────────────────────────────
std::vector<std::pair<double, double>> MainPluginEditor::performedTempoCurve() const
{
    bool assumed = false;
    const double bpm = arrangementPerformedBpm (assumed);
    std::vector<std::pair<double, double>> curve;
    if (! assumed)
        for (const auto& p : arrangementView.capturedMasterAutomation().tempoBpm)
            if (std::isfinite (p.second) && p.second >= 20.0f && p.second <= 400.0f) curve.emplace_back (p.first, (double) p.second);
    std::stable_sort (curve.begin(), curve.end(), [] (const auto& a, const auto& b) { return a.first < b.first; });
    if (curve.empty()) curve.emplace_back (0.0, bpm);
    return curve;
}

MixTracklist MainPluginEditor::arrangementTracklist (double targetBpm) const
{
    using View = ArrangementRecorderView;
    std::vector<stemdeck::session::HeardBlock> heard;
    for (int lane = 0; lane < View::numLanes; ++lane)
    {
        const auto type = arrangementView.getTrackState (lane).type;
        if (! arrangementView.laneAudible (lane) || type == View::TrackType::LiveInput || type == View::TrackType::Midi || type == View::TrackType::Return) continue;
        for (const auto& clip : arrangementView.getClips()[(size_t) lane])
        {
            MixdownClip m;
            if (clip.label == "Recorded send return" || ! mixdownClipFor (lane, clip, m)) continue;     // an effect, not a track
            const bool stem = clip.performed != nullptr;
            stemdeck::session::HeardBlock b;
            b.track = trackOf (songLabel (clip.label.isNotEmpty() ? clip.label : clip.file.getFileNameWithoutExtension()));
            b.start = m.timelineStart; b.end = m.timelineStart + m.length;
            b.fadeIn = m.fadeIn; b.fadeOut = m.fadeOut;
            b.weight = m.gain * (stem ? 0.25f * stemdeck::stemprint::kHeadroom : 1.0f);
            b.level = std::move (m.gainAutomation);
            heard.push_back (std::move (b));
        }
    }
    auto list = MixTracklist::from (std::move (heard));
    if (targetBpm > 0.0)
    {
        const off::TempoTimeMap map (performedTempoCurve(), targetBpm);
        for (auto& e : list.entries) { e.seconds = map.map (e.seconds); e.heardFrom = map.map (e.heardFrom); }
    }
    return list;
}

// A number that changes with any edit a listener could hear in the tracklist.
double MainPluginEditor::arrangementStamp() const
{
    double stamp = 1.0;
    for (int lane = 0; lane < ArrangementRecorderView::numEditableLanes; ++lane)
    {
        stamp = stamp * 1.0000001 + (arrangementView.laneAudible (lane) ? 1.0 : 0.0) + arrangementView.numMidiClips (lane);
        for (const auto& c : arrangementView.getClips()[(size_t) lane])
            stamp = stamp * 1.0000001 + (c.active ? 1.0 : 0.5) + c.timelineStartSeconds * 0.37 + c.trimStartSeconds * 0.61 + c.trimEndSeconds * 0.83 + c.gainDb * 0.11 + c.fadeInSeconds * 0.13 + c.fadeOutSeconds * 0.17;
    }
    return stamp;
}

void MainPluginEditor::exportTracklist()
{
    if (exportIsBusy()) return;
    // A cue sheet belongs to one audio file. Use the mix exported last, at its tempo.
    // After an edit that file is an older mix, and these times are not for it.
    const bool hasMix = lastMixExport.file.existsAsFile() && lastMixExport.stamp == arrangementStamp();
    const auto list = arrangementTracklist (hasMix ? lastMixExport.targetBpm : 0.0);
    if (list.entries.empty()) { showExportResult ("There are no tracks in the arrangement to list.", true); return; }
    const auto suggested = hasMix ? lastMixExport.file.withFileExtension ("cue")
                                  : exportFolderSuggestion().getChildFile ("Songboard Final Mix.cue");
    chooseExportDestination ("Save the cue sheet and tracklist", suggested, "*.cue",
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), list, hasMix] (juce::File chosen)
        {
            if (safe == nullptr) return;
            const auto cue = chosen.withFileExtension ("cue");
            const auto text = cue.getSiblingFile (cue.getFileNameWithoutExtension() + " tracklist.txt");
            const bool beside = hasMix && safe->lastMixExport.file.getParentDirectory() == cue.getParentDirectory();
            const auto wav = beside ? safe->lastMixExport.file.getFileName() : cue.getFileNameWithoutExtension() + ".wav";
            const bool ok = cue.replaceWithText (SessionExport::cueSheet (list.entries, wav, cue.getFileNameWithoutExtension()), false, false, "\r\n")
                         && text.replaceWithText (SessionExport::tracklist (list.entries, list.alsoHeard));
            const int count = (int) list.entries.size();
            auto words = "Wrote the tracklist and cue sheet: " + juce::String (count) + (count == 1 ? " track." : " tracks.");
            if (! cue.getSiblingFile (wav).existsAsFile()) words << " The cue sheet is for \"" << wav << "\": export the mix under that name, in the same folder.";
            if (count > 99) words << " A cue sheet holds 99 tracks, so it stops there; the tracklist has them all.";
            safe->showExportResult (ok ? words : juce::String ("The tracklist could not be written there."), ! ok, ok ? cue : juce::File());
            if (safe->onExportFinished) safe->onExportFinished (ok, cue);
        });
}

// ── Share page ───────────────────────────────────────────────────────────────
// What the page shows beside the audio: the tracks, and every block of every row as
// it stands in Arrange now.
stemdeck::share::Mix MainPluginEditor::sharePageContents() const
{
    using View = ArrangementRecorderView;
    stemdeck::share::Mix mix;
    for (const auto& e : arrangementTracklist (0.0).entries) mix.tracks.push_back ({ e.seconds, e.title, e.artist });
    mix.also = arrangementTracklist (0.0).alsoHeard;
    bool assumed = false;
    mix.bpm = arrangementPerformedBpm (assumed);
    mix.tempoMoved = arrangementView.performedTempoVaried();
    mix.made = juce::Time::getCurrentTime().formatted ("%d %B %Y").trimCharactersAtStart ("0");
    for (int pass = 0; pass < 2; ++pass)                       // stems first, as on the Arrange screen
        for (int lane = 0; lane < View::numLanes; ++lane)
        {
            const auto& track = arrangementView.getTrackState (lane);
            if ((track.type == View::TrackType::StemLayer) != (pass == 0) || lane == View::masterLane || ! arrangementView.laneAudible (lane)) continue;
            if (arrangementView.isSilent (lane)) continue;                 // a mic nobody used is not a row
            std::map<int, stemdeck::share::Row> parts;             // by source channel, as the Live set does
            for (const auto& clip : arrangementView.getClips()[(size_t) lane])
            {
                MixdownClip m;
                if (clip.label == "Recorded send return" || ! mixdownClipFor (lane, clip, m)) continue;
                const bool stem = clip.performed != nullptr;
                auto& row = parts[stem ? clip.sourceChannel : -1];
                row.name = plainLaneName (track.name);
                row.stem = stem ? juce::jlimit (0, 3, clip.performed->stem) : -1;
                row.channel = stem ? letterOf (clip.sourceChannel) : juce::String();
                row.blocks.push_back ({ m.timelineStart, m.timelineStart + m.length, m.fadeIn, m.fadeOut,
                                        trackOf (songLabel (clip.label.isNotEmpty() ? clip.label : clip.file.getFileNameWithoutExtension())) });
            }
            for (auto& [channel, row] : parts) mix.rows.push_back (std::move (row));
        }
    return mix;
}

void MainPluginEditor::exportSharePage()
{
    if (exportIsBusy()) return;
    auto plan = buildArrangementExportPlan ({});
    if (plan->empty()) { showExportResult ("There is nothing in the arrangement to export yet.", true); return; }
    off::ShareExport e;
    e.sampleRate = processorRef.getRecordingSampleRate();
    e.mix.clips = plan->clips; e.mix.notes = plan->midiNotes; e.mix.expression = plan->midiExpression; e.mix.instruments = plan->midiInstruments;
    e.mix.automation = plan->midiAutomation; e.mix.gains = plan->midiGains; e.mix.midiBpm = plan->midiBpm; e.mix.master = plan->master;
    e.page = sharePageContents();
    chooseExportDestination ("Name the folder for the share page", exportFolderSuggestion().getChildFile (juce::String (kDefaultTitle) + " Share"), {},
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), e = std::move (e)] (juce::File chosen) mutable
        {
            if (safe == nullptr || safe->exportIsBusy()) return;
            e.folder = chosen.exists() ? chosen.getNonexistentSibling() : chosen;
            e.page.title = chosen.getFileName().endsWithIgnoreCase (" share") ? chosen.getFileName().dropLastCharacters (6) : chosen.getFileName();
            auto control = safe->beginExport ("Making the share page");
            safe->uiWorkPool.addJob (off::makeShareExportJob (std::move (e), control, [safe] (off::FolderExportResult r)
            {
                if (safe == nullptr) return;
                safe->activeExport.reset();
                if (r.cancelled)  safe->showExportResult ("Cancelled. No share page was kept.", false);
                else if (! r.ok)  safe->showExportResult (r.problem, true);
                else
                {
                    juce::int64 bytes = 0;
                    for (const auto& f : r.folder.findChildFiles (juce::File::findFiles, false)) bytes += f.getSize();
                    safe->showExportResult ("Wrote the share page: " + SessionExport::timeText (r.seconds) + ", " + juce::File::descriptionOfSizeInBytes (bytes)
                                            + ". Open index.html to hear it, or upload the whole folder to a web host.", false, r.mainFile);
                }
                if (safe->onExportFinished) safe->onExportFinished (r.ok, r.mainFile);
            }), true);
        });
}

// ── The page ─────────────────────────────────────────────────────────────────
void MainPluginEditor::showExportCenter()
{
    if (! exportPageOpen && activeExport == nullptr) { exportResult.clear(); exportResultFile = juce::File(); exportResultWarns = false; }
    exportPageOpen = true;
    exportListStamp = 0.0;
    layoutExportPage();
    refreshExportPage();
    if (isShowing()) exportPage.grabKeyboardFocus();
}

void MainPluginEditor::closeExportPage()
{
    if (! exportPageOpen) return;
    exportPageOpen = false;
    layoutExportPage();
}

void MainPluginEditor::layoutExportPage()
{
    exportPage.setVisible (exportPageOpen);
    exportPage.setBounds (exportPageOpen ? getLocalBounds().withTop (headerBarBounds.getBottom()) : juce::Rectangle<int>());
    if (exportPageOpen) exportPage.toFront (false);
}

void MainPluginEditor::refreshExportPage()
{
    if (! exportPageOpen) return;
    using Page = blk::BlocksExportView;
    Page::Facts f;
    // The tracklist reads every level curve: work it out when the arrangement changed,
    // not 30 times a second.
    const double stamp = arrangementStamp();
    if (stamp != exportListStamp)
    {
        exportList = arrangementTracklist (0.0);
        exportListStamp = stamp;
        exportMissing = 0; exportHasParts = exportHasSound = false;
        for (int lane = 0; lane < ArrangementRecorderView::numEditableLanes; ++lane)
        {
            const bool audible = arrangementView.laneAudible (lane);
            for (const auto& clip : arrangementView.getClips()[(size_t) lane])
                if (audible && clip.active)
                {
                    if (! clip.file.existsAsFile()) { ++exportMissing; continue; }
                    exportHasSound = true;
                    exportHasParts = exportHasParts || lane != ArrangementRecorderView::masterLane;
                }
            if (audible && arrangementView.numMidiClips (lane) > 0) exportHasSound = exportHasParts = true;
        }
    }
    const bool recording = processorRef.isMasterRecording();
    const bool ready = exportHasSound && ! recording;
    const juce::String why = recording ? "Finish the recording first." : ! exportHasSound ? "Record a mix, or put audio in Arrange, first." : juce::String();
    const bool hasRecording = processorRef.getMasterRecordingTarget().existsAsFile() || processorRef.getLastArrangementFile().existsAsFile();
    f.can[Page::mix] = ready;
    f.can[Page::mixAtTempo] = ready && off::available();
    f.can[Page::stems] = ready && exportHasParts;
    f.can[Page::liveSet] = ready;
    f.can[Page::tracklist] = ready && ! exportList.entries.empty();
    f.can[Page::sharePage] = ready;
    f.can[Page::package] = ! recording;
    f.can[Page::saveProject] = true;
    f.can[Page::bounce] = ready;
    f.can[Page::lastRecording] = hasRecording && ! recording;
    f.blocked[0] = f.blocked[1] = f.blocked[2] = f.blocked[3] = why;
    if (why.isEmpty() && ! exportHasParts) f.blocked[1] = "Only the finished mix was recorded here, so there are no stems.";
    if (why.isEmpty() && exportList.entries.empty()) f.blocked[3] = "No named tracks in this arrangement.";
    f.loudness = processorRef.getExportLoudnessChoice();
    if (exportHasSound)
    {
        bool assumed = false;
        const double bpm = arrangementPerformedBpm (assumed);
        f.tempo = (assumed ? "Project tempo " : "Performed at ") + juce::String (bpm, 1) + " BPM"
                + (arrangementView.performedTempoVaried() ? " to start, and it moved" : "");
    }
    for (const auto& e : exportList.entries)
    {
        f.times.add (SessionExport::timeText (e.seconds));
        f.tracks.add (e.artist.isEmpty() ? e.title : e.artist + " - " + e.title);
    }
    f.alsoHeard = exportList.alsoHeard.joinIntoString ("; ");
    if (activeExport != nullptr)
    {
        f.running = true;
        f.progress = activeExport->progress.load();
        f.words = activeExport->cancelled.load() ? juce::String ("Stopping...")
                                                 : activeExport->getStage() + ". " + juce::String (juce::roundToInt (f.progress * 100.0f)) + "%";
    }
    else if (exportResult.isNotEmpty())
    {
        f.words = exportResult; f.warns = exportResultWarns;
        f.canShow = exportResultFile.exists();
    }
    else if (exportMissing > 0)
    {
        f.words = juce::String (exportMissing) + (exportMissing == 1 ? " block has lost its audio file, so it would be silent." : " blocks have lost their audio files, so they would be silent.");
        f.warns = true;
    }
    else
    {
        const auto freeGb = (double) exportFolderSuggestion().getBytesFreeOnVolume() / (1024.0 * 1024.0 * 1024.0);
        f.words = freeGb > 0.0 ? "Ready. " + juce::String (juce::roundToInt (freeGb)) + " GB free on this disk." : juce::String ("Ready.");
        f.warns = freeGb > 0.0 && freeGb < 2.0;
    }
    exportPage.setFacts (f);
}

void MainPluginEditor::wireExportPage()
{
    using Page = blk::BlocksExportView;
    auto& cb = exportPage.callbacks;
    cb.onAction = [this] (Page::Action a)
    {
        switch (a)
        {
            case Page::mix:           exportArrangementMixdown(); break;
            case Page::mixAtTempo:    exportArrangementMixdownAtTempo(); break;
            case Page::stems:         exportMixStems(); break;
            case Page::liveSet:       exportLiveSet(); break;
            case Page::tracklist:     exportTracklist(); break;
            case Page::sharePage:     exportSharePage(); break;
            case Page::package:       exportSessionPackage(); break;
            case Page::saveProject:   saveProject(); break;
            case Page::bounce:        bounceArrangementEdits(); exportListStamp = 0; showExportResult (recordStatus.getText(), false); break;
            case Page::lastRecording: revealLastRecording(); break;
            case Page::numActions:    break;
        }
    };
    cb.onLoudness = [this] (int t) { processorRef.setExportLoudnessChoice (t); refreshExportPage(); refreshMasterPages(); };
    cb.onCancel   = [this] { if (activeExport != nullptr) activeExport->cancelled = true; refreshExportPage(); };
    cb.onShow     = [this] { if (exportResultFile.exists()) exportResultFile.revealToUser(); };
    cb.onClose    = [this] { closeExportPage(); };
    addChildComponent (exportPage);
}
