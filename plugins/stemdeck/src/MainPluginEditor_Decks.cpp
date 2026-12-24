// MainPluginEditor — deck presentation: collapsed decks, waveform data, focus, control weights, strips.
// Split out of MainPluginEditor.cpp (2026-12-05) so no single editor file
// carries every surface. Members are declared in MainPluginEditor.h.
#include "MainPluginEditor.h"
#include "ChannelNaming.h"
#include "MainPluginEditorInternal.h"
#include "LayoutStack.h"
#include "StructureAnalysis.h"
#include "KeyChroma.h"
#include "ShortcutCapturePanel.h"
#if JucePlugin_Build_Standalone
 #include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>
#endif

using namespace sdedit;

// Structure-region colours for the overview (intro/build/drop/breakdown/outro).
static juce::Colour waveStructureColour (const juce::String& label)
{
    if (label == "INTRO")     return stemdeck::tokens::c (stemdeck::tokens::deckB);
    if (label == "BUILD")     return stemdeck::tokens::c (stemdeck::tokens::deckA);
    if (label == "DROP")      return stemdeck::tokens::c (stemdeck::tokens::stemVox);
    if (label == "BREAKDOWN") return stemdeck::tokens::c (stemdeck::tokens::deckC);
    if (label == "OUTRO")     return stemdeck::tokens::c (stemdeck::tokens::deckD);
    return stemdeck::tokens::c (stemdeck::tokens::neutral);
}

bool MainPluginEditor::deckHasContent (int i) const
{
    if (! juce::isPositiveAndBelow (i, MainPluginProcessor::numDecks)) return false;
    if (processorRef.getDeckPath (i).isNotEmpty()) return true;
    static const char* kDemo[4] = { "x", "x", "x", "" };   // A/B/C have showcase titles, D does not
    return showcaseMode && i < 4 && kDemo[i][0] != '\0';
}

// ── Focus model ───────────────────────────────────────────────────────────────
// Show/hide a deck's full control surface. Secondary monitors keep transport,
// overview waveform, filter and level; the deeper edit controls belong to the
// focused deck. Hidden controls keep their attachments, so state survives focus flips.
void MainPluginEditor::setDeckDetailVisible (int i, bool vis)
{
    auto& dc = deckControls[(size_t) i];
    auto hide = [vis] (juce::Component& c) { c.setVisible (vis); if (! vis) c.setBounds ({}); };

    for (juce::Component* c : { (juce::Component*) &dc.load,      (juce::Component*) &dc.stemLane,
                                (juce::Component*) &dc.loadStem,  (juce::Component*) &dc.aiStems,
                                (juce::Component*) &dc.extractMidi, (juce::Component*) &dc.extractDrums,
                                (juce::Component*) &dc.tempoInterpretation, (juce::Component*) &dc.syncMode,
                                (juce::Component*) &dc.keyTarget, (juce::Component*) &dc.keyLock,
                                (juce::Component*) &dc.liveKey,   (juce::Component*) &dc.keyInfo,
                                (juce::Component*) &dc.stemStatus,
                                (juce::Component*) &dc.bpm,       (juce::Component*) &dc.beatOffset,
                                (juce::Component*) &dc.downbeat,  (juce::Component*) &dc.volume,
                                (juce::Component*) &dc.fader,     (juce::Component*) &dc.pitch,
                                (juce::Component*) &dc.low,       (juce::Component*) &dc.mid,
                                (juce::Component*) &dc.high,      (juce::Component*) &dc.filter,
                                (juce::Component*) &dc.loopIn,    (juce::Component*) &dc.loopOut,
                                (juce::Component*) &dc.loopToggle,(juce::Component*) &dc.loopHalf,
                                (juce::Component*) &dc.loopDouble,(juce::Component*) &dc.introEndBtn,
                                (juce::Component*) &dc.outroStartBtn, (juce::Component*) &dc.slipButton,
                                (juce::Component*) &dc.quantizeButton,
                                (juce::Component*) &dc.reverbMix, (juce::Component*) &dc.echoMix,
                                (juce::Component*) &dc.macroKnob })
        hide (*c);

    for (auto& s : dc.stemGains)     hide (s);
    // Compact-only switches must never leak into the focused layout. The
    // collapsed layout opts them back in explicitly after this reset.
    for (auto& b : dc.compactStemButtons)
    {
        b.setVisible (false);
        b.setBounds ({});
    }
    for (auto& b : dc.hotCues)       hide (b);
    for (auto& b : dc.beatRollBtns)  hide (b);
    for (auto& b : dc.beatJumpBack)  hide (b);
    for (auto& b : dc.beatJumpFwd)   hide (b);
    for (auto& b : dc.cfSideBtns)    hide (b);
    for (auto& b : dc.toolTabs)      hide (b);
    for (auto& s : dc.stemFilt)      hide (s);
    for (auto& s : dc.stemSend)      hide (s);
    for (auto& s : dc.stemPitch)     hide (s);
}

// A secondary deck is a full-height stage monitor: identity/transport at the top,
// an overview waveform in the flexible centre, then filter + channel level at the
// bottom. Clicking its open space promotes it to the focused performance deck.
void MainPluginEditor::layoutCollapsedDeck (int i, juce::Rectangle<int> strip)
{
    deckCollapsedBounds[(size_t) i] = strip;
    deckHeaderBounds[(size_t) i] = {};   // full-deck chrome doesn't paint when collapsed
    deckStemBounds[(size_t) i]   = {};
    setDeckDetailVisible (i, false);

    auto& dc = deckControls[(size_t) i];
    auto r = strip.reduced (8, 8);
    auto header = r.removeFromTop (68);
    header.removeFromLeft (24);                  // painted accent bar + deck letter
    auto transport = header.removeFromBottom (28);
    constexpr int transportW = 34 + 4 + 48;
    if (transport.getWidth() > transportW)
        transport.removeFromLeft (transport.getWidth() - transportW);
    dc.play.setVisible (true);
    dc.play.setBounds (transport.removeFromLeft (34).withSizeKeepingCentre (34, 26));
    transport.removeFromLeft (4);
    dc.cue.setVisible (true);
    dc.cue.setBounds (transport.removeFromLeft (48).withSizeKeepingCentre (48, 26));

    r.removeFromTop (6);
    auto footer = r.removeFromBottom (98);
    footer.removeFromTop (14);                   // painted FILTER / LEVEL labels
    auto filterCell = footer.removeFromLeft (footer.getWidth() / 2);
    dc.filter.setVisible (true);
    dc.filter.setBounds (filterCell.reduced (8, 2));
    dc.fader.setVisible (true);
    dc.fader.setBounds (footer.reduced (8, 2));

    // Separation never disappears just because this deck is not focused. Wide
    // monitors use one efficient strip; very narrow monitors stack the action
    // over the four stem switches so every hit target remains dependable.
    r.removeFromBottom (6);
    const bool narrowStemRow = r.getWidth() < 170;
    auto stemBand = r.removeFromBottom (narrowStemRow ? 54 : 28);
    dc.aiStems.setVisible (true);
    if (narrowStemRow)
    {
        dc.aiStems.setBounds (stemBand.removeFromTop (25));
        stemBand.removeFromTop (4);
    }
    else
    {
        const int splitWidth = juce::jlimit (48, 68, stemBand.getWidth() * 30 / 100);
        dc.aiStems.setBounds (stemBand.removeFromLeft (splitWidth));
        stemBand.removeFromLeft (4);
    }

    constexpr std::array<const char*, 4> wideStemNames {{ "Vocals", "Drums", "Bass", "Other" }};
    constexpr std::array<const char*, 4> tightStemNames {{ "V", "D", "B", "O" }};
    const bool useTightLabels = stemBand.getWidth() < 132;
    const int stemGap = stemBand.getWidth() >= 100 ? 3 : 1;
    for (int s = 0; s < 4; ++s)
    {
        auto& button = dc.compactStemButtons[(size_t) s];
        button.setButtonText ((useTightLabels ? tightStemNames : wideStemNames)[(size_t) s]);
        button.setVisible (true);
        const int remainingButtons = 4 - s;
        const int width = (stemBand.getWidth() - stemGap * (remainingButtons - 1)) / remainingButtons;
        button.setBounds (stemBand.removeFromLeft (width));
        if (s < 3) stemBand.removeFromLeft (stemGap);
    }

    if (auto* w = deckWaves[(size_t) i].get())
    {
        w->setVerticalTimeMode (true);
        w->setVisible (true);
        w->setAlpha (0.86f);
        w->setBounds (r.reduced (2, 2));
    }
}

// Downsample a buffer to `bins` absolute-peak values (0..1). Runs on a worker thread.
std::vector<float> MainPluginEditor::extractPeaks (const juce::AudioBuffer<float>& buf, int bins)
{
    std::vector<float> out ((size_t) juce::jmax (1, bins), 0.0f);
    const int n = buf.getNumSamples(), ch = buf.getNumChannels();
    if (n <= 0 || ch <= 0) return out;
    for (int b = 0; b < bins; ++b)
    {
        const int s0 = (int) ((juce::int64) b * n / bins);
        const int s1 = juce::jmax (s0 + 1, (int) ((juce::int64) (b + 1) * n / bins));
        float peak = 0.0f;
        for (int c = 0; c < ch; ++c)
        {
            const float* d = buf.getReadPointer (c);
            for (int i = s0; i < s1 && i < n; ++i) peak = juce::jmax (peak, std::abs (d[i]));
        }
        out[(size_t) b] = juce::jmin (1.0f, peak);
    }
    return out;
}

// A whole song as peaks, `perSecond` a second, plus its mean square when asked. Long audio
// is read in bounded chunks: decoding it back into one giant UI buffer would undo the
// memory that streaming saves. Worker thread only.
static std::vector<float> finePeaks (const DeckPlayer::LoadedAudio& song, double perSecond, std::vector<float>* power = nullptr)
{
    const double rate = song.sourceSampleRate > 0.0 ? song.sourceSampleRate : 44100.0;
    const juce::int64 total = song.numSourceSamples();
    std::vector<float> peaks ((size_t) juce::jmax<juce::int64> (1, (juce::int64) std::ceil ((double) total * perSecond / rate)), 0.0f);
    std::vector<double> sums (power != nullptr ? peaks.size() : 0, 0.0);
    auto take = [&] (const juce::AudioBuffer<float>& audio, juce::int64 start, int count)
    {
        for (int ch = 0; ch < audio.getNumChannels(); ++ch)
        {
            const float* d = audio.getReadPointer (ch);
            for (int i = 0; i < count;)
            {
                const auto bin = (juce::int64) ((double) (start + i) * perSecond / rate);
                if (bin >= (juce::int64) peaks.size()) break;
                const int end = juce::jlimit (i + 1, count, (int) ((juce::int64) std::ceil ((double) (bin + 1) * rate / perSecond) - start));
                const auto range = juce::FloatVectorOperations::findMinAndMax (d + i, end - i);
                peaks[(size_t) bin] = juce::jmax (peaks[(size_t) bin], juce::jmin (1.0f, juce::jmax (-range.getStart(), range.getEnd())));
                if (power != nullptr) for (int k = i; k < end; ++k) sums[(size_t) bin] += (double) d[k] * d[k];
                i = end;
            }
        }
    };
    int channels = juce::jmax (1, song.audio.getNumChannels());
    if (song.streamed == nullptr) take (song.audio, 0, song.audio.getNumSamples());
    else
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
       #if JUCE_USE_MP3AUDIOFORMAT
        formats.registerFormat (new juce::MP3AudioFormat(), true);
       #endif
        const auto reader = std::unique_ptr<juce::AudioFormatReader> (formats.createReaderFor (juce::File (song.path)));
        if (reader == nullptr) return {};
        channels = juce::jlimit (1, 2, (int) reader->numChannels);
        juce::AudioBuffer<float> chunk (channels, 65536);
        for (juce::int64 start = 0; start < reader->lengthInSamples; start += chunk.getNumSamples())
        {
            const int count = (int) juce::jmin<juce::int64> (chunk.getNumSamples(), reader->lengthInSamples - start);
            if (! reader->read (&chunk, 0, count, start, true, true)) break;
            take (chunk, start, count);
        }
    }
    if (power != nullptr)
    {
        power->resize (sums.size());
        for (size_t i = 0; i < sums.size(); ++i) (*power)[i] = (float) (sums[i] * perSecond / (rate * channels));
    }
    return peaks;
}

bool MainPluginEditor::deckHasWholeStems (int slot) const
{
    for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
        if (const auto audio = processorRef.deckAt (slot).getStemAudio (lane); audio != nullptr && audio->progressive == nullptr)
            return true;
    return false;
}

// Extract overview + per-stem peaks for a deck on a worker thread (no blocking work
// on the UI thread, §8), then push them to the region on the message thread. Stem
// columns fall back to the full mix when that lane has no separated audio.
void MainPluginEditor::refreshDeckWaveData (int i)
{
    auto full = processorRef.getDeckLoadedAudio (i);
    if (full == nullptr || deckWaveRegions[(size_t) i] == nullptr) return;

    // lane order drums/bass/music/vocals (1..4); column order VOX/DRM/BAS/OTH.
    std::array<std::shared_ptr<const DeckPlayer::LoadedAudio>, 4> st;
    for (int l = 0; l < 4; ++l) st[(size_t) l] = processorRef.getDeckStemLoadedAudio (i, l + 1);

    const double total = full->numSourceSamples() > 0 && full->sourceSampleRate > 0
                       ? full->numSourceSamples() / full->sourceSampleRate : 0.0;
    const double bpm = (double) processorRef.getDeckActiveAnalysis (i).detectedBpm;

    const double sr = full->sourceSampleRate;
    auto safe = juce::Component::SafePointer<MainPluginEditor> (this);
    uiWorkPool.addJob (std::function<juce::ThreadPoolJob::JobStatus()> (
        [safe, i, full, st, total, bpm, sr]() -> juce::ThreadPoolJob::JobStatus
    {
        // One fine pass per file feeds the zoomed waveform; the overview is that, reduced.
        using Detail = stemdeck::blocks::WaveDetail;
        auto detail = std::make_shared<Detail>();
        detail->path = full->path; detail->seconds = total;
        detail->binsPerSecond = Detail::resolutionFor (total);
        detail->mix = finePeaks (*full, detail->binsPerSecond, &detail->power);
        auto overview = Detail::reduce (detail->mix, 2048);
        std::array<std::vector<float>, 4> stemPk;
        for (int l = 0; l < 4; ++l)
            // Stems still arriving in pieces (or quick stems) have no whole file to
            // measure: leave them empty, so the song's own picture is used below.
            if (st[(size_t) l] && st[(size_t) l]->progressive == nullptr && st[(size_t) l]->numSourceSamples() > 0)
            {
                auto fine = finePeaks (*st[(size_t) l], detail->binsPerSecond);
                stemPk[(size_t) l] = Detail::reduce (fine, 2048);
                for (int shown = 0; shown < stemdeck::blocks::kNumStems; ++shown)
                    if (stemdeck::blocks::kDisplayToProcessorStem[(size_t) shown] == l) detail->stems[(size_t) shown] = std::move (fine);
            }

        // Structure (intro/build/drop/breakdown/outro) from per-bar energy.
        std::vector<stemdeck::WaveformRegion::StructureRegion> regions;
        if (bpm > 1.0 && full->streamed == nullptr)
        {
            const auto sections = stemdeck::segmentStructure (full->audio, sr, bpm);
            double lastEnd = 0.0;
            for (const auto& s : sections) lastEnd = juce::jmax (lastEnd, s.endBeat);
            if (lastEnd > 0.0)
                for (const auto& s : sections)
                    regions.push_back ({ (float) (s.startBeat / lastEnd), (float) (s.endBeat / lastEnd),
                                         s.label.toLowerCase(), waveStructureColour (s.label) });
        }

        // Key-over-time (§6.2 Phase 0): chroma key per window -> camelot-labelled bands
        // so modulations are visible on the overview. Absolute key accuracy is the
        // user's audio check; the pipeline (windowing/smoothing) is unit-tested.
        std::vector<stemdeck::WaveformRegion::KeyBand> keyBands;
        if (full->streamed == nullptr)
        {
            const auto curve = stemdeck::analyzeKeyCurve (full->audio, sr, 12);
            for (const auto& seg : stemdeck::segmentKeyCurve (curve, 1.0))
            {
                const int num = stemdeck::camelotNumberFor (seg.pitchClass, seg.minor);
                keyBands.push_back ({ (float) seg.startBeat, (float) seg.endBeat,
                                      juce::String (num) + (seg.minor ? "A" : "B"),
                                      juce::Colour::fromHSV ((num - 1) / 12.0f, 0.45f, seg.minor ? 0.7f : 0.9f, 1.0f) });
            }
        }

        juce::MessageManager::callAsync ([safe, i, waveformOverview = std::move (overview),
                                          stemPeaks = std::move (stemPk), structureRegions = std::move (regions),
                                          waveformKeyBands = std::move (keyBands), detail, total, bpm]() mutable
        {
            if (safe == nullptr) return;
            auto* r = safe->deckWaveRegions[(size_t) i].get();
            if (r == nullptr) return;
            r->setTotalSeconds (total);
            if (bpm > 0) r->setBpm (bpm);
            r->setOverviewPeaks (waveformOverview);
            r->setStructure (structureRegions);
            r->setKeyBands (waveformKeyBands);
            // Map columns VOX/DRM/BAS/OTH -> lanes vocals/drums/bass/music (st idx 3/0/1/2).
            const int colToSt[4] = { 3, 0, 1, 2 };
            for (int col = 0; col < 4; ++col)
            {
                auto& pk = stemPeaks[(size_t) colToSt[col]];
                r->setStemPeaks (col, pk.empty() ? waveformOverview : pk);
            }
            safe->boardDetail[(size_t) i] = detail;
            safe->boardTracks[(size_t) i].stamp.clear();     // sections are measured from it
            safe->pushBoardPeaks (i);
        });
        return juce::ThreadPoolJob::jobHasFinished;
    }));
}

void MainPluginEditor::setFocusedDeck (int i)
{
    i = juce::jlimit (0, MainPluginProcessor::numDecks - 1, i);
    revealedEmptyDecks[(size_t) i] = revealedEmptyDecks[(size_t) i]
                                        || ! deckHasContent (i);
    int channelIndex = -1;
    for (int ch = 0; ch < processorRef.getNumChannels(); ++ch)
        if (processorRef.getChannelType (ch) == ChannelType::trackDeck
            && processorRef.getChannelSlot (ch) == i)
        {
            channelIndex = ch;
            break;
        }
    const bool unchanged = i == focusedDeck && channelIndex == focusedChannelIndex
                        && ! masterFocused;
    focusedDeck = i;
    if (channelIndex >= 0) focusedChannelIndex = channelIndex;
    masterFocused = false;
    if (unchanged) return;
    refreshFxScopes();   // updates the accent; selected FX destination is preserved
    resized();
    repaint();
}

void MainPluginEditor::setFocusedChannel (int channelIndex)
{
    if (! juce::isPositiveAndBelow (channelIndex, processorRef.getNumChannels()))
        return;
    if (processorRef.getChannelType (channelIndex) == ChannelType::trackDeck)
    {
        const int slot = processorRef.getChannelSlot (channelIndex);
        if (juce::isPositiveAndBelow (slot, MainPluginProcessor::numDecks))
        {
            setFocusedDeck (slot);
            return;
        }
    }
    if (focusedChannelIndex == channelIndex && ! masterFocused) return;
    focusedChannelIndex = channelIndex;
    masterFocused = false;
    refreshFxScopes();
    resized();
    repaint();
}

void MainPluginEditor::cycleFocusedSource (int direction)
{
    juce::Array<int> candidates;
    for (int channel = 0; channel < processorRef.getNumChannels(); ++channel)
    {
        const auto type = processorRef.getChannelType (channel);
        if (type != ChannelType::trackDeck)
        {
            candidates.add (channel);
            continue;
        }

        const int slot = processorRef.getChannelSlot (channel);
        if (isDeckPresented (slot)) candidates.add (channel);
    }
    if (candidates.isEmpty()) return;

    int position = candidates.indexOf (focusedChannelIndex);
    if (position < 0) position = direction >= 0 ? -1 : 0;
    position = (position + (direction >= 0 ? 1 : -1) + candidates.size()) % candidates.size();
    setFocusedChannel (candidates[position]);
}

void MainPluginEditor::toggleFocusedSourcePlayback()
{
    if (masterFocused)
    {
        masterPlayButton.triggerClick();
        return;
    }
    if (! juce::isPositiveAndBelow (focusedChannelIndex, processorRef.getNumChannels()))
        return;
    if (processorRef.getChannelType (focusedChannelIndex) != ChannelType::trackDeck)
        return; // live inputs and instruments are continuously available, not transported

    const int slot = processorRef.getChannelSlot (focusedChannelIndex);
    if (juce::isPositiveAndBelow (slot, MainPluginProcessor::numDecks)
        && isDeckPresented (slot))
        deckControls[(size_t) slot].play.triggerClick();
}

// Keep the live/empty transition explicit. Empty controls are now removed from
// layout rather than merely faded, so the remaining load target stays fully legible.
// ── Three tiers of visual weight ────────────────────────────────────────────
// A channel strip carries roughly forty interactive controls. Rendered at one
// prominence they give the eye no entry point: the PLAY button competes for
// attention with the CUE/LOOP/FX/SYNC/SRC tab row and the 1–8 cue pads, so
// finding the transport under pressure is a search rather than a glance.
//
// In a perform context about five controls need to be instantly hittable —
// play, cue, level, filter, and the crossfade assign. Those are HERO. The
// things you set and leave (EQ, pitch, stem gains) are STANDARD. The things
// that are navigation or configuration rather than performance (the tab strip,
// cue pads, per-stem FX grid, beat-jump) are RECESSED.
//
// This is purely a rendering weight — every control keeps exactly the same hit
// target and behaviour. It costs nothing functionally and transforms the scan.
void MainPluginEditor::applyDeckControlWeights (int i)
{
    if (! juce::isPositiveAndBelow (i, MainPluginProcessor::numDecks))
        return;

    constexpr float kHero = 1.0f, kStandard = 0.86f, kRecessed = 0.62f;

    auto& c = deckControls[(size_t) i];
    auto set = [] (juce::Component& comp, float a) { if (comp.isVisible()) comp.setAlpha (a); };

    // HERO — the five things reached for without looking.
    set (c.play,   kHero);
    set (c.cue,    kHero);
    set (c.volume, kHero);
    set (c.filter, kHero);
    for (auto& b : c.cfSideBtns) set (b, kHero);

    // STANDARD — set once, adjusted deliberately.
    set (c.low, kStandard); set (c.mid, kStandard); set (c.high, kStandard);
    set (c.fader, kStandard); set (c.pitch, kStandard);
    for (auto& k : c.stemGains) set (k, kStandard);
    set (c.bpm, kStandard); set (c.beatOffset, kStandard); set (c.downbeat, kStandard);

    // RECESSED — navigation and configuration, not performance.
    for (auto& t : c.toolTabs)      set (t, kRecessed);
    for (auto& h : c.hotCues)       set (h, kRecessed);
    for (auto& b : c.beatRollBtns)  set (b, kRecessed);
    for (auto& b : c.beatJumpBack)  set (b, kRecessed);
    for (auto& b : c.beatJumpFwd)   set (b, kRecessed);
    for (auto& s : c.stemFilt)      set (s, kRecessed);
    for (auto& s : c.stemSend)      set (s, kRecessed);
    for (auto& s : c.stemPitch)     set (s, kRecessed);
    set (c.introEndBtn, kRecessed);
    set (c.outroStartBtn, kRecessed);
    set (c.loopIn, kRecessed); set (c.loopOut, kRecessed); set (c.loopHalf, kRecessed);
    set (c.loopDouble, kRecessed);
    set (c.reverbMix, kRecessed); set (c.echoMix, kRecessed);
    set (c.tempoInterpretation, kRecessed); set (c.syncMode, kRecessed); set (c.keyTarget, kRecessed);
    set (c.load, kRecessed); set (c.loadStem, kRecessed); set (c.stemLane, kRecessed);
    set (c.extractMidi, kRecessed); set (c.extractDrums, kRecessed);

    // LOOP and Slip stay STANDARD — they are performance controls, just not in
    // the top five, and recessing them would hide a live loop's on-state.
    set (c.loopToggle, kStandard);
    set (c.slipButton, kStandard);
    set (c.quantizeButton, kStandard);
    set (c.aiStems, kStandard);
    set (c.keyLock, kStandard);
    set (c.liveKey, kStandard);
    set (c.macroKnob, kStandard);
}

// ── Per-deck control strip: wire callbacks to the processor ────────────────────
void MainPluginEditor::configureDeckStrip (int i)
{
    auto* strip = deckStrips[(size_t) i].get();
    if (strip == nullptr) return;
    auto& cb = strip->callbacks;
    const auto prefix = deckPrefix (i);
    auto& apvts = processorRef.parameters();

    auto setFloat = [&apvts] (const juce::String& id, float value)
    {
        if (auto* fp = dynamic_cast<juce::AudioParameterFloat*> (apvts.getParameter (id)))
            fp->setValueNotifyingHost (fp->convertTo0to1 (value));
    };
    auto getFloat = [&apvts] (const juce::String& id) -> float
    {
        if (auto* v = apvts.getRawParameterValue (id)) return v->load();
        return 0.0f;
    };
    auto secPerBeat = [this, i]
    {
        // The tempo in use, not the one first detected: after a correction a loop of
        // 8 beats has to be 8 of the beats the grid now shows.
        const double bpm = processorRef.parameters().getRawParameterValue (deckPrefix (i) + "Bpm")->load() * deckTempoFactor (i);
        return 60.0 / (bpm > 20.0 ? bpm : 120.0);
    };

    cb.onRequestFocus = [this, i] { setFocusedDeck (i); };   // single source of truth
    cb.onMidiContext = [this, i, strip] (const juce::String& suffix)
    {
        showMidiTargetContextMenu ("note", deckLabel (i) + " " + suffix, strip);
    };

    cb.onTogglePlay = [this, prefix]
    {
        if (auto* p = processorRef.parameters().getParameter (prefix + "Play"))
            p->setValueNotifyingHost (p->getValue() > 0.5f ? 0.0f : 1.0f);
    };

    // CUE: press = jump to the cue point (setting one at the playhead if none) and
    // play; release = stop and return to the cue.
    cb.onCue = [this, i, prefix] (bool press)
    {
        auto* play = processorRef.parameters().getParameter (prefix + "Play");
        if (press)
        {
            double cue = processorRef.getHotCue (i, 0);
            if (cue < 0.0) { processorRef.setHotCue (i, 0, processorRef.getDeckPlayheadSeconds (i)); cue = processorRef.getHotCue (i, 0); }
            if (cue >= 0.0) processorRef.seekDeckSeconds (i, cue);
            if (play) play->setValueNotifyingHost (1.0f);
            stripCueHeld[(size_t) i] = true;
        }
        else
        {
            if (play) play->setValueNotifyingHost (0.0f);
            const double cue = processorRef.getHotCue (i, 0);
            if (cue >= 0.0) processorRef.seekDeckSeconds (i, cue);
            stripCueHeld[(size_t) i] = false;
        }
    };

    // Loop cluster — halve / double the pending length; toggle arms a loop of that
    // length at the playhead. Re-applies live if the loop is already active.
    auto reapplyLoop = [this, i, secPerBeat]
    {
        if (! processorRef.isDeckLoopActive (i)) return;
        double in = processorRef.getDeckLoopInSeconds (i);
        if (in < 0.0) in = processorRef.getDeckPlayheadSeconds (i);
        processorRef.setDeckLoopSeconds (i, in, in + stripLoopBeats[(size_t) i] * secPerBeat());
    };
    cb.onLoopHalve  = [this, i, reapplyLoop] { stripLoopBeats[(size_t) i] = juce::jmax (0.125, stripLoopBeats[(size_t) i] * 0.5);  reapplyLoop(); };
    cb.onLoopDouble = [this, i, reapplyLoop] { stripLoopBeats[(size_t) i] = juce::jmin (32.0,  stripLoopBeats[(size_t) i] * 2.0);  reapplyLoop(); };
    cb.onLoopToggle = [this, i, secPerBeat]
    {
        if (processorRef.isDeckLoopActive (i)) { processorRef.setDeckLoopActive (i, false); return; }
        const double in = processorRef.getDeckPlayheadSeconds (i);
        processorRef.setDeckLoopSeconds (i, in, in + stripLoopBeats[(size_t) i] * secPerBeat());
        processorRef.setDeckLoopActive (i, true);
    };

    cb.onBeatJump = [this, i] (int dir) { processorRef.beatJumpDeck (i, (double) (dir * stripJumpBars[(size_t) i])); };
    cb.onCycleBeatJump = [this, i]
    {
        static const int steps[] { 1, 2, 4, 8, 16 };
        int idx = 0; for (int k = 0; k < 5; ++k) if (steps[k] == stripJumpBars[(size_t) i]) idx = k;
        stripJumpBars[(size_t) i] = steps[(idx + 1) % 5];
    };

    cb.onToggleSync = [prefix, &apvts]
    {
        if (auto* sync = apvts.getParameter (prefix + "Sync"))
        {
            const bool next = sync->getValue() < 0.5f;
            sync->setValueNotifyingHost (next ? 1.0f : 0.0f);
            if (next)
                if (auto* global = apvts.getParameter ("beatSync"))
                    global->setValueNotifyingHost (1.0f);
        }
    };

    cb.onOpenBeatGrid = [this, i, prefix, getFloat, setFloat]
    {
        juce::PopupMenu grid;
        grid.addSectionHeader (stemdeck::channelLetterLabel (i) + " Beat Grid");
        grid.addItem (1, "Set first downbeat at playhead");
        grid.addItem (2, "Nudge grid earlier 1/16 beat");
        grid.addItem (3, "Nudge grid later 1/16 beat");
        grid.addSeparator();
        grid.addItem (4, "Interpret BPM as half-time");
        grid.addItem (5, "Interpret BPM as normal");
        grid.addItem (6, "Interpret BPM as double-time");
        grid.addItem (7, "Reset to detected analysis");
        grid.addSeparator();
        grid.addItem (8, "Add warp anchor at playhead");
        grid.addItem (9, "Clear user warp anchors",
                      ! processorRef.getDeckUserWarpMarkers (i).empty());
        grid.addSeparator();
        // The app's one history: the last thing done, whatever it was.
        grid.addItem (10, undoStepName (false).isEmpty() ? juce::String ("Undo") : "Undo: " + undoStepName (false), history.canUndo() && ! takeIsRunning());
        grid.addItem (11, undoStepName (true).isEmpty() ? juce::String ("Redo") : "Redo: " + undoStepName (true), history.canRedo() && ! takeIsRunning());
        stemdeck::inBlocksLook (grid).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (deckStrips[(size_t) i].get()),
            [safe = juce::Component::SafePointer<MainPluginEditor> (this), i, prefix, getFloat, setFloat]
            (int result)
            {
                if (safe == nullptr || result <= 0) return;
                if (result == 1) safe->beginGridEdit (i, "Set downbeat");
                else if (result == 2 || result == 3) safe->beginGridEdit (i, "Nudge grid");
                else if (result >= 4 && result <= 6) safe->beginGridEdit (i, "Change tempo reading");
                if (result == 1)
                {
                    const float bpm = juce::jmax (1.0f, getFloat (prefix + "Bpm"));
                    const double sourceBeat = safe->processorRef.getDeckPlayheadSeconds (i)
                                            * (double) bpm / 60.0;
                    setFloat (prefix + "Downbeat", (float) juce::jlimit (-64.0, 64.0, -sourceBeat));
                    setFloat (prefix + "BeatOffset", 0.0f);
                    safe->recordStatus.setText (stemdeck::channelLetterLabel (i)
                                                + " downbeat set at playhead",
                                                juce::dontSendNotification);
                }
                else if (result == 2 || result == 3)
                {
                    const float step = result == 2 ? -0.0625f : 0.0625f;
                    setFloat (prefix + "BeatOffset",
                              juce::jlimit (-16.0f, 16.0f,
                                            getFloat (prefix + "BeatOffset") + step));
                }
                else if (result >= 4 && result <= 6)
                {
                    if (auto* choice = safe->processorRef.parameters().getParameter (
                            prefix + "TempoInterpretation"))
                        choice->setValueNotifyingHost ((float) (result - 4) / 2.0f);
                }
                else if (result == 7)
                {
                    safe->beginGridEdit (i, "Reset beat grid");
                    safe->processorRef.clearDeckUserWarpMarkers (i);
                    const auto analysis = safe->processorRef.getDeckActiveAnalysis (i);
                    if (analysis.detectedBpm > 1.0f)
                        setFloat (prefix + "Bpm", analysis.detectedBpm);
                    setFloat (prefix + "BeatOffset", 0.0f);
                    const double detectedBeat = analysis.sampleRate > 1.0
                        ? analysis.downbeatSample / analysis.sampleRate
                            * juce::jmax (1.0f, analysis.detectedBpm) / 60.0
                        : 0.0;
                    setFloat (prefix + "Downbeat",
                              (float) juce::jlimit (-64.0, 64.0, -detectedBeat));
                    if (auto* choice = safe->processorRef.parameters().getParameter (
                            prefix + "TempoInterpretation"))
                        choice->setValueNotifyingHost (0.0f);
                }
                else if (result == 8)
                {
                    safe->beginGridEdit (i, "Add warp anchor");
                    safe->processorRef.addDeckUserWarpMarker (
                        i, safe->processorRef.getDeckPlayheadSeconds (i));
                }
                else if (result == 9)
                {
                    safe->beginGridEdit (i, "Clear warp anchors");
                    safe->processorRef.clearDeckUserWarpMarkers (i);
                }
                else if (result == 10)
                    safe->undoLastAction();
                else if (result == 11)
                    safe->redoLastAction();
            });
    };

    // KEY: click opens the Camelot wheel for this deck; scroll nudges transposition.
    cb.onOpenKey  = [this, i] { showCamelotWheel (i); };
    cb.onNudgeKey = [prefix, getFloat, setFloat] (int steps)
    {
        setFloat (prefix + "Pitch", juce::jlimit (-12.0f, 12.0f, getFloat (prefix + "Pitch") + (float) steps));
    };

    // MARK: drop a marker (hot cue in the next free slot) at the playhead and flash a
    // confirmation. This is a cue-marker feature by design — not take/comp capture.
    cb.onMarkTake = [this, i]
    {
        int slot = -1;
        for (int c = 1; c < MainPluginProcessor::numHotCues; ++c)
            if (processorRef.getHotCue (i, c) < 0.0) { slot = c; break; }
        if (slot >= 0) processorRef.setHotCue (i, slot, processorRef.getDeckPlayheadSeconds (i));
        automixStatusLabel.setText (slot >= 0 ? "Marker set on " + stemdeck::channelLetterLabel (i)
                                              : "All marker slots used",
                                    juce::dontSendNotification);
    };

    // Stem switches are event-owned processor state. This preserves intent across
    // capture/replay instead of inferring it from editor-only gain bookkeeping.
    cb.onToggleStem = [this, i] (int idx)
    {
        processorRef.setStemMutedDispatched (i, idx, ! processorRef.isStemMuted (i, idx));
    };
    cb.onSoloStem = [this, i] (int idx)
    {
        processorRef.setStemSoloedDispatched (i, idx, ! processorRef.isStemSoloed (i, idx));
    };

    cb.onCycleQuantize = [this, i] { stripQuant[(size_t) i] = (stripQuant[(size_t) i] + 1) % 5; };
    cb.onToggleSlip    = [this, i] { processorRef.setDeckSlipEnabled (i, ! processorRef.isDeckSlipEnabled (i)); };

    // The compact rack exposes only controls backed by audio: A = echo, B = reverb.
    cb.onToggleFx = [prefix, getFloat, setFloat] (int which)
    {
        if (which == 0) setFloat (prefix + "EchoMix", getFloat (prefix + "EchoMix") > 0.02f ? 0.0f : 0.35f);
        else if (which == 1) setFloat (prefix + "RevMix", getFloat (prefix + "RevMix") > 0.02f ? 0.0f : 0.35f);
    };

    strip->onExpandChanged = [this] { resized(); };
}

// ── Push live processor state into every deck strip ───────────────────────────
void MainPluginEditor::refreshDeckStrips()
{
    auto& apvts = processorRef.parameters();
    auto getFloat = [&apvts] (const juce::String& id) -> float
    { if (auto* v = apvts.getRawParameterValue (id)) return v->load(); return 0.0f; };

    const int visibleChannels = juce::jmin (processorRef.getNumChannels(),
                                           MainPluginProcessor::numDecks);
    for (int i = 0; i < visibleChannels; ++i)
    {
        auto* strip = deckStrips[(size_t) i].get();
        if (strip == nullptr || ! strip->isShowing()) continue;
        const auto prefix = deckPrefix (i);

        stemdeck::DeckStrip::State s;
        s.hasTrack = processorRef.getDeckPath (i).isNotEmpty();
        s.playing  = getFloat (prefix + "Play") > 0.5f;
        s.cueSet   = processorRef.getHotCue (i, 0) >= 0.0;
        s.cueHeld  = stripCueHeld[(size_t) i];
        s.loopActive = processorRef.isDeckLoopActive (i);
        s.loopArmed  = ! s.loopActive && processorRef.getDeckLoopOutSeconds (i) > processorRef.getDeckLoopInSeconds (i);
        s.loopBeats  = stripLoopBeats[(size_t) i];
        s.beatJumpBars = stripJumpBars[(size_t) i];

        if (auto* enabled = apvts.getRawParameterValue (prefix + "Sync"))
        {
            s.syncOn = enabled->load() > 0.5f;
            const auto phase = processorRef.getDeckSyncPhase (i);   // measured, not faked
            s.syncLocked  = phase.locked;
            s.phaseOffset = phase.offset;
        }

        const auto an = processorRef.getDeckActiveAnalysis (i);
        if (an.hasKey())
        {
            static const int camMaj[] = { 8, 3, 10, 5, 12, 7, 2, 9, 4, 11, 6, 1 };
            static const int camMin[] = { 5, 12, 7, 2, 9, 4, 11, 6, 1, 8, 3, 10 };
            const int num = (an.keyIsMinor ? camMin : camMaj)[an.keyPitchClass % 12];
            s.keyCamelot = juce::String (num) + (an.keyIsMinor ? "A" : "B");
            s.keyLowConf = an.keyConfidence < 0.5f;
        }
        else { s.keyCamelot = "--"; s.keyLowConf = false; }
        s.keySemis = (int) std::lround (getFloat (prefix + "Pitch"));

        s.slipOn = processorRef.isDeckSlipEnabled (i);
        s.quantIndex = stripQuant[(size_t) i];

        for (int k = 0; k < 4; ++k)
        {
            s.stem[(size_t) k] = processorRef.isStemSoloed (i, k) ? 2
                              : processorRef.isStemMuted (i, k) ? 1 : 0;
        }
        s.sepProgress = processorRef.getDeckStemSeparationProgress (i);   // real AI-split job progress

        auto& dc = deckControls[(size_t) i];
        const bool stemAudioReady = processorRef.deckHasNeuralStems (i)
                                 || processorRef.isDeckRtssActive (i);
        dc.aiStems.setButtonText (processorRef.deckHasNeuralStems (i) ? "STEMS"
                                   : s.sepProgress > 0.001f && s.sepProgress < 0.999f
                                       ? "SPLIT " + juce::String ((int) std::round (s.sepProgress * 100.0f)) + "%"
                                       : "RETRY STEMS");
        constexpr std::array<int, 4> compactToProcessorStem {{ 3, 0, 1, 2 }};
        for (int displayStem = 0; displayStem < 4; ++displayStem)
        {
            auto& button = dc.compactStemButtons[(size_t) displayStem];
            const int processorStem = compactToProcessorStem[(size_t) displayStem];
            button.setEnabled (stemAudioReady);
            // Lit means audible, matching the live stem columns; tapping a lit
            // stem removes it and the control goes dark.
            button.setToggleState (! processorRef.isStemMuted (i, processorStem),
                                   juce::dontSendNotification);
        }

        s.fx = { { getFloat (prefix + "EchoMix") > 0.02f,
                   getFloat (prefix + "RevMix")  > 0.02f,
                   false } };   // third send removed (routed no audio)
        s.focused = (i == focusedDeck);

        strip->setState (s);
    }
}

// Geometry for the three interactive chips in a deck's header strip: the letter
// badge (click = make this the sync master), the BPM chip (click/drag/wheel) and
// the key chip (click = key menu).
//
// These are hit targets, so they must be a product of the LAYOUT pass. They used
// to be assigned as a side effect of paint(): mouseDown() and friends read
// rectangles that only existed once a paint had run at the current size, so any
// click arriving between a resize and the next paint was tested against stale
// geometry. Deriving them here makes the layout the single source of truth and
// leaves paint() a pure function of it.
void MainPluginEditor::layoutDeckHeaderChips (int deckIndex)
{
    if (! juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks))
        return;

    const auto idx = (size_t) deckIndex;
    auto headerBar = deckHeaderBounds[idx];

    deckBadgeBounds[idx]   = {};
    deckBpmChipBounds[idx] = {};
    deckKeyChipBounds[idx] = {};
    deckSyncChipBounds[idx] = {};
    deckMatchChipBounds[idx] = {};
    deckNameBounds[idx]    = {};
    deckSrcChipBounds[idx] = {};

    if (headerBar.isEmpty())
        return;

    // TWO ROWS. One row could not hold badge + name + three chips at a ~230px
    // column: the chips were sized by `jmin(x, width/3)` taken in sequence, so the
    // BPM chip collapsed to ~39px ("120.2…") and the track name was left ~21px
    // ("ang…"). Meanwhile an EMPTY channel gave "READY FOR AUDIO" the full width —
    // the most informative text on the strip was the most starved, and the least
    // informative was the most generous.
    //
    // Row 1 is identity: badge + track name, which now gets the whole width.
    // Row 2 is the numerics: BPM and key, which a DJ reads constantly and which
    // therefore deserve a real size rather than a 39px sliver.
    auto row1 = headerBar.removeFromTop (juce::jmin (20, headerBar.getHeight()));
    deckBadgeBounds[idx] = row1.removeFromLeft (20);
    row1.removeFromLeft (stemdeck::tokens::gap5);
    deckNameBounds[idx] = row1;

    // An empty channel shows its drop target instead of chips — nothing to hit.
    if (! deckHasContent (deckIndex) || headerBar.getHeight() <= 2)
        return;

    headerBar.removeFromTop (stemdeck::tokens::gap1);
    auto row2 = headerBar;

    // Track sync is a live-performance control, not an engineering setting. It
    // stays in every loaded deck header while the algorithm selector remains in
    // the advanced SYNC tab.
    const int syncW = juce::jmin (58, juce::jmax (46, row2.getWidth() * 27 / 100));
    deckSyncChipBounds[idx] = row2.removeFromRight (syncW);
    row2.removeFromRight (stemdeck::tokens::gap3);

    // BPM is the number read most, so it leads and keeps the larger cell.
    const int bpmW = juce::jmin (76, juce::jmax (48, row2.getWidth() * 40 / 100));
    deckBpmChipBounds[idx] = row2.removeFromLeft (bpmW);
    row2.removeFromLeft (stemdeck::tokens::gap3);

    // Key reads "8A" alone, "8A > 9A" while a match transposes it.
    const int keyW = juce::jmin (78, juce::jmax (34, row2.getWidth() * 45 / 100));
    deckKeyChipBounds[idx] = row2.removeFromLeft (keyW);
    row2.removeFromLeft (stemdeck::tokens::gap3);

    // MATCH sits beside the key it acts on. Shed before the key itself.
    if (row2.getWidth() >= 46)
    {
        deckMatchChipBounds[idx] = row2.removeFromLeft (juce::jmin (54, row2.getWidth()));
        row2.removeFromLeft (stemdeck::tokens::gap3);
    }

    // NEURAL / DSP is provenance, not a control: recessed tier, and the first
    // thing to go when the row is tight.
    if (row2.getWidth() >= 40)
        deckSrcChipBounds[idx] = row2.removeFromRight (juce::jmin (44, row2.getWidth()));
}
