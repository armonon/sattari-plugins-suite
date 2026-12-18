#pragma once

// What one export renders: the audible clips, MIDI and master settings. Built on the
// message thread (buildArrangementExportPlan), rendered by ArrangementMixdownJob.
#include "ArrangementMixdownJob.h"
#include "MainPluginEditor.h"

struct MainPluginEditor::ArrangementExportPlan
{
    std::vector<stemdeck::offline::MixdownClip> clips;
    std::vector<MidiClipPlayer::SourceNote> midiNotes;
    std::vector<MidiClipPlayer::SourceExpression> midiExpression;
    std::vector<MidiClipPlayer::LaneInstrument> midiInstruments;
    std::vector<MidiClipPlayer::LaneAutomation> midiAutomation;
    std::array<float, MidiClipPlayer::numLanes> midiGains {};
    double midiBpm = 120.0;
    stemdeck::offline::MixdownMasterSettings master;
    bool empty() const { return clips.empty() && midiNotes.empty(); }
};
