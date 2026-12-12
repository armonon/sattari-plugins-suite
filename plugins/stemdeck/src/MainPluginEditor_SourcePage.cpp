// The page "More" opens for a microphone / line input or a MIDI instrument channel.
// Every change goes through the processor's dispatched setters, so it is captured in
// the take like any other control. (The older ChannelStrip set the input's EQ and
// filter on the audio body directly, which the take never saw.)
#include "MainPluginEditor.h"
#include "MainPluginEditorInternal.h"
#if JucePlugin_Build_Standalone
 #include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>
#endif

namespace blk = stemdeck::blocks;

namespace
{
using Page = blk::BlocksSourceView;
namespace gs = stemdeck::gainscale;
juce::String dbText (float db) { return std::abs (db) < 0.05f ? juce::String ("0") : (db > 0.0f ? "+" : "") + juce::String (db, 1); }
// One "Squash" control drives the compressor: off at 0, then a lower threshold and a
// higher ratio together, up to -30 dB at 6:1.
float squashRatio (float n)     { return 1.0f + 5.0f * n; }
float squashThreshold (float n) { return -6.0f - 24.0f * n; }
}

bool MainPluginEditor::wantsSourcePage() const
{
    if (! isPerformSurfaceActive() || ! channelDetailOpen || masterFocused || advancedVisible) return false;
    const auto type = processorRef.getChannelType (focusedChannelIndex);
    return type == ChannelType::input || type == ChannelType::midiInstrument;
}

void MainPluginEditor::layoutSourcePage()
{
    const bool show = wantsSourcePage(), arriving = show && ! sourcePage.isVisible();
    sourcePage.setBounds (show ? getLocalBounds().withTop (headerBarBounds.getBottom()) : juce::Rectangle<int>());
    sourcePage.setVisible (show);
    if (! show) return;
    hidePerformSurface();
    if (arriving) { refreshSourcePage(); if (isShowing()) sourcePage.grabKeyboardFocus(); }
}

void MainPluginEditor::refreshSourcePage()
{
    if (wantsSourcePage() != sourcePage.isVisible()) { resized(); repaint(); return; }
    if (! sourcePage.isVisible()) return;
    const int idx = focusedChannelIndex;
    auto* body = processorRef.getChannelBody (idx);
    auto* in = dynamic_cast<InputBody*> (body);
    auto* mi = dynamic_cast<MidiInstrumentBody*> (body);
    if (in == nullptr && mi == nullptr) return;

    Page::Facts f;
    f.isInput = in != nullptr;
    f.letter = juce::String::charToString ((juce_wchar) ('A' + juce::jlimit (0, 25, idx)));
    f.title = processorRef.getChannelDisplayName (idx);
    const float gain = in != nullptr ? in->getInputGain() : mi->getGain();
    const float lo = in != nullptr ? in->getLowDb() : mi->getLowDb(), md = in != nullptr ? in->getMidDb() : mi->getMidDb(),
                hi = in != nullptr ? in->getHighDb() : mi->getHighDb(), filt = in != nullptr ? in->getFilter() : mi->getFilter();
    f.tone[Page::level] = gs::linearToControlNorm (gain);
    f.toneText[Page::level] = juce::String (juce::roundToInt (gain * 100.0f));
    for (auto [t, db] : { std::pair { Page::low, lo }, std::pair { Page::mid, md }, std::pair { Page::high, hi } })
    { f.tone[t] = gs::bipolarDbToNorm (db, -24.0f, gs::kMaxDb); f.toneText[t] = dbText (db); }
    f.tone[Page::filter] = filt;
    f.toneText[Page::filter] = std::abs (filt - 0.5f) < 0.01f ? "Open" : filt < 0.5f ? "Lows" : "Highs";
    f.muteOn = processorRef.isChannelMuted (idx);
    f.soloOn = processorRef.isChannelSoloed (idx);
    if (in != nullptr)
    {
        f.tone[Page::echo] = in->getEchoMix(); f.tone[Page::reverb] = in->getReverbMix();
        f.toneText[Page::echo]   = in->getEchoMix()   < 0.005f ? juce::String ("Off") : juce::String (juce::roundToInt (in->getEchoMix() * 100.0f));
        f.toneText[Page::reverb] = in->getReverbMix() < 0.005f ? juce::String ("Off") : juce::String (juce::roundToInt (in->getReverbMix() * 100.0f));
        const float ratio = in->getCompRatio();
        f.tone[Page::squash] = juce::jlimit (0.0f, 1.0f, (ratio - 1.0f) / 5.0f);
        f.toneText[Page::squash] = ratio < 1.05f ? juce::String ("Off") : juce::String (ratio, 1) + ":1";
        f.meter = in->isClipping() ? 1.0f : juce::jlimit (0.0f, 0.99f, in->getInputPeak());
        f.hearOn = in->isMonitorEnabled(); f.recordOn = in->isRecordArmed(); f.lowLatencyOn = in->bypassChannelLatency();
        const int src = in->getSourceChannel();
        f.sourceWords = src < 0 ? juce::String ("Auto, stereo") : "Input " + juce::String (src + 1);
        f.status = ! in->isConnected() ? juce::String ("No audio input is open. Pick one in Audio settings.")
                 : in->isClipping() ? juce::String ("Too loud: it is clipping. Turn the level or the interface down.")
                 : in->getInputPeak() > 0.002f ? juce::String ("Sound is arriving.")
                 : juce::String ("Nothing arriving yet.");
        if (in->bypassChannelLatency()) f.status << " Low latency: tone and effects are skipped.";
    }
    else
    {
        const int ch = mi->getMidiChannel();
        f.sourceWords = ch == 0 ? juce::String ("MIDI, every channel") : "MIDI channel " + juce::String (ch);
        f.meter = mi->isActive() ? 0.6f : 0.0f;
        f.status = mi->isActive() ? juce::String ("Playing.") : mi->hasReceivedMidi() ? juce::String ("Waiting for notes.") : juce::String ("No notes received yet.");
    }
    sourcePage.setFacts (f);
}

void MainPluginEditor::wireSourcePage()
{
    addChildComponent (sourcePage);
    auto& cb = sourcePage.callbacks;
    cb.onClose = [this] { showChannelBoard(); };
    cb.onTone = [this] (Page::Tone t, float n)
    {
        const int idx = focusedChannelIndex;
        const bool input = processorRef.getChannelType (idx) == ChannelType::input;
        switch (t)
        {
            case Page::level:  if (input) processorRef.setInputGainDispatched (idx, gs::controlNormToLinear (n)); else processorRef.setInstGainDispatched (idx, gs::controlNormToLinear (n)); break;
            case Page::low:    processorRef.setInputEqDispatched (idx, 0, gs::normToBipolarDb (n, -24.0f, gs::kMaxDb)); break;
            case Page::mid:    processorRef.setInputEqDispatched (idx, 1, gs::normToBipolarDb (n, -24.0f, gs::kMaxDb)); break;
            case Page::high:   processorRef.setInputEqDispatched (idx, 2, gs::normToBipolarDb (n, -24.0f, gs::kMaxDb)); break;
            case Page::filter: processorRef.setInputFilterDispatched (idx, n); break;
            case Page::echo:   if (input) processorRef.setInputEchoDispatched (idx, n); break;
            case Page::reverb: if (input) processorRef.setInputReverbDispatched (idx, n); break;
            case Page::squash:
                if (input) { processorRef.setInputCompressorDispatched (idx, 0, squashThreshold (n)); processorRef.setInputCompressorDispatched (idx, 1, squashRatio (n)); }
                break;
            case Page::numTones: break;
        }
        refreshSourcePage();
    };
    cb.onAct = [this] (Page::Act a, juce::Component& from)
    {
        const int idx = focusedChannelIndex;
        auto* body = processorRef.getChannelBody (idx);
        auto* in = dynamic_cast<InputBody*> (body);
        auto* mi = dynamic_cast<MidiInstrumentBody*> (body);
        switch (a)
        {
            case Page::source:
            {
                juce::PopupMenu menu;
                const auto channelId = processorRef.getChannelId (idx);
                if (in != nullptr)
                {
                    menu.addItem (1, "Auto, stereo", true, in->getSourceChannel() < 0);
                    for (int c = 0; c < processorRef.getTotalNumInputChannels(); ++c)
                        menu.addItem (c + 2, "Input " + juce::String (c + 1) + ", mono", true, in->getSourceChannel() == c);
                }
                else if (mi != nullptr)
                {
                    menu.addItem (1, "Every MIDI channel", true, mi->getMidiChannel() == 0);
                    for (int c = 1; c <= 16; ++c) menu.addItem (c + 1, "MIDI channel " + juce::String (c), true, mi->getMidiChannel() == c);
                }
                menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&from),
                    [safe = juce::Component::SafePointer<MainPluginEditor> (this), channelId, input = in != nullptr] (int result)
                    {
                        if (safe == nullptr || result == 0) return;
                        for (int c = 0; c < safe->processorRef.getNumChannels(); ++c)
                            if (safe->processorRef.getChannelId (c) == channelId)
                            {
                                if (input) safe->processorRef.setInputSourceDispatched (c, result - 2);
                                else       safe->processorRef.setInstMidiChannelDispatched (c, result - 1);
                            }
                        safe->refreshSourcePage();
                    });
                break;
            }
            case Page::hear:
                if (in != nullptr)
                {
#if JucePlugin_Build_Standalone
                    if (! in->isMonitorEnabled())
                        if (auto* holder = juce::StandalonePluginHolder::getInstance()) holder->getMuteInputValue() = false;
#endif
                    processorRef.setInputMonitorDispatched (idx, ! in->isMonitorEnabled());
                }
                break;
            case Page::record:
                if (in != nullptr)
                {
#if JucePlugin_Build_Standalone
                    if (! in->isRecordArmed())
                        if (auto* holder = juce::StandalonePluginHolder::getInstance()) holder->getMuteInputValue() = false;
#endif
                    processorRef.setInputArmedDispatched (idx, ! in->isRecordArmed());
                }
                break;
            case Page::lowLatency: if (in != nullptr) processorRef.setInputLowLatencyDispatched (idx, ! in->bypassChannelLatency()); break;
            case Page::mute: processorRef.toggleChannelMute (idx); break;
            case Page::solo: processorRef.toggleChannelSolo (idx); break;
            case Page::effects:
            {
                const int slot = processorRef.getChannelSlot (idx);
                if (! juce::isPositiveAndBelow (slot, HostGraph::kNumChannelChains)) break;
                refreshFxScopes();
                fxRack.selectChain ((int) HostGraph::channelChain (slot));
                advancedVisible = true;                       // Tools, on this channel's rack; Close comes back here
                advancedToggle.setToggleState (true, juce::dontSendNotification);
                resized(); repaint();
                break;
            }
            case Page::audioSettings: showAudioSettings(); break;
            case Page::remove: requestChannelRemoval (idx); break;
            case Page::numActs: break;
        }
        refreshSourcePage();
    };
}
