#pragma once

// The master page: the whole mix, stem by stem, how loud it is, and what is done to
// it on the way out. Opened from "Master" on Perform and "Controls" in the mixer.
// Numbers come with the words that say what they mean.
#include "BlocksFill.h"

namespace stemdeck::blocks
{

class BlocksMasterView final : public juce::Component
{
public:
    enum Tone { level, filter, echo, ceiling, autoAmount, numTones };
    static constexpr int kTargets = 3;
    static constexpr int kExportTargets = 4;   // matches the "exportLoudness" choices

    struct Facts
    {
        std::array<float, kNumStems> stemNorm {};
        std::array<juce::String, kNumStems> stemText;
        std::array<bool, kNumStems> stemMuted {}, stemSolo {};
        std::array<float, numTones> tone {};
        std::array<juce::String, numTones> toneText;
        bool autoOn = false;
        int autoTarget = 0;
        double lufsNow = -100.0, lufsWhole = -100.0, lufsShort = -100.0, range = 0.0;
        double truePeakMaxDb = -100.0;     // highest true peak since Restart, dBTP
        float ceilingDb = -1.0f;
        int exportTarget = 0;              // 0 as performed, 1 -16, 2 -14, 3 -9 LUFS
        float loudestDb = -100.0f, reductionDb = 0.0f, correlation = 1.0f;
        std::array<float, 2> peak {};
        bool mono = false, quieter = false, silent = false;
        juce::String recording;
        bool recordingWarns = false;
    };
    struct Callbacks
    {
        std::function<void()>                       onClose, onTools, onToggleAuto, onRestartLoudness, onPutBack, onMono, onQuieter, onSilent, onExport;
        std::function<void (int stem, float norm)>  onStemLevel;
        std::function<void (int stem)>              onStemMute, onStemSolo;
        std::function<void (Tone, float norm)>      onTone;
        std::function<void (int target)>            onTarget, onExportTarget;
    } callbacks;

    BlocksMasterView()
    {
        namespace T = stemdeck::tokens;
        setOpaque (true);
        setComponentID ("blocks-master");
        setTitle ("Master");
        setDescription ("Level, loudness and sound of the whole mix.");
        setWantsKeyboardFocus (true);
        static constexpr juce::uint32 colours[] { T::blockVox, T::blockDrm, T::blockBas, T::blockOth };
        for (int s = 0; s < kNumStems; ++s)
        {
            auto& r = stems[(size_t) s];
            r.level.configure (stemName (s), false, 0.5, colours[s], T::blockInk);
            r.level.setTitle (stemName (s) + " level, every channel");
            r.level.setTooltip (stemName (s) + " on every channel at once. Double-click for 100.");
            r.level.onValueChange = [this, s] { if (callbacks.onStemLevel) callbacks.onStemLevel (s, (float) stems[(size_t) s].level.getValue()); };
            r.mute.setTitle ("Mute " + stemName (s) + ", every channel");
            r.solo.setTitle ("Solo " + stemName (s) + ", every channel");
            r.mute.onClick = [this, s] { if (callbacks.onStemMute) callbacks.onStemMute (s); };
            r.solo.onClick = [this, s] { if (callbacks.onStemSolo) callbacks.onStemSolo (s); };
            r.mute.setShowsState (true); r.solo.setShowsState (true);
            for (auto* c : { (juce::Component*) &r.level, (juce::Component*) &r.mute, (juce::Component*) &r.solo }) addAndMakeVisible (*c);
        }
        tone (level,      "Level",    "The level of the whole mix. Double-click for 0 dB.", true,  kUnityLevel);
        tone (filter,     "Filter",   "Left takes out bass, right takes out highs, on the whole mix. Double-click to turn it off.", false, 0.5);
        tone (echo,       "Space",    "Echo and reverb on the whole mix. Double-click to turn it off.", false, 0.0);
        tone (ceiling,    "Ceiling, dB",  "Nothing leaves louder than this. Double-click for -1 dB.", false, kDefaultCeiling);
        tone (autoAmount, "Amount",   "How strongly auto master works.", false, 0.5);
        tones[filter].setCentred (66);

        static constexpr const char* targets[] { "Streaming", "Club", "Warm" };
        static constexpr const char* hints[] { "Aims for -14 LUFS", "Aims for -9 LUFS", "Aims for -16 LUFS" };
        for (int t = 0; t < kTargets; ++t)
        {
            auto& b = target[(size_t) t];
            b.setButtonText (targets[t]); b.setTitle (juce::String (targets[t]) + ". " + hints[t]); b.setTooltip (hints[t]);
            // One choice of four: picking a target while auto master is off turns it on.
            b.onClick = [this, t]
            {
                if (! facts.autoOn && callbacks.onToggleAuto) callbacks.onToggleAuto();
                if (callbacks.onTarget) callbacks.onTarget (t);
            };
            addAndMakeVisible (b);
        }
        static constexpr const char* exportNames[] { "As is", "-16", "-14", "-9" };
        static constexpr const char* exportHints[] {
            "Export keeps the level you performed at. The limiter still holds the ceiling.",
            "Export is turned up or down to -16 LUFS, the true peak held under the ceiling",
            "Export is turned up or down to -14 LUFS (most streaming services), the true peak held under the ceiling",
            "Export is turned up or down to -9 LUFS (club), the true peak held under the ceiling" };
        for (int t = 0; t < kExportTargets; ++t)
        {
            auto& b = exportTarget[(size_t) t];
            b.setButtonText (exportNames[t]);
            b.setTitle (juce::String ("Export loudness ") + (t == 0 ? "as performed" : juce::String (exportNames[t]) + " LUFS"));
            b.setTooltip (exportHints[t]);
            b.onClick = [this, t] { if (callbacks.onExportTarget) callbacks.onExportTarget (t); };
            addAndMakeVisible (b);
        }
        exportTarget[0].setComponentID ("export-loudness-as-is");
        button (close,    "Back to the board", {}, &Callbacks::onClose);
        button (autoOn,   "Auto master off", "Auto master off. Pick Streaming, Club or Warm to balance and level the mix towards that target.", &Callbacks::onToggleAuto);
        autoOn.onClick = [this] { if (facts.autoOn && callbacks.onToggleAuto) callbacks.onToggleAuto(); };   // "Off" only turns it off
        button (mono,     "Hear it in mono", "Checks how the mix holds up on one speaker. Your recording stays stereo.", &Callbacks::onMono);
        button (quieter,  "Quieter speakers", "12 dB down, in the speakers only", &Callbacks::onQuieter);
        button (silent,   "Silent speakers", "Speakers off. Recording carries on.", &Callbacks::onSilent);
        button (restart,  "Restart loudness", "Measure the whole mix again from now", &Callbacks::onRestartLoudness);
        button (putBack,  "Put everything back", "Levels, EQ, filters, mutes and effects back to where they started. Asks first.", &Callbacks::onPutBack);
        button (tools,    "Tools", "Project files, timing, microphone, MIDI and plug-ins", &Callbacks::onTools);
        button (exportMix, "Export mix", "Turn the mix into a finished file, at the export loudness picked above", &Callbacks::onExport);
        exportMix.setComponentID ("master-export");
        for (auto* b : { &mono, &quieter, &silent }) b->setShowsState (true);
        restart.setComponentID ("restart-loudness");
    }

    void setFacts (const Facts& f)
    {
        for (size_t s = 0; s < stems.size(); ++s)
        {
            stems[s].level.show (f.stemNorm[s], f.stemText[s]);
            stems[s].mute.setOn (f.stemMuted[s]); stems[s].solo.setOn (f.stemSolo[s]);
        }
        for (size_t t = 0; t < tones.size(); ++t) tones[t].show (f.tone[t], f.toneText[t]);
        autoOn.setOn (! f.autoOn);
        for (int t = 0; t < kTargets; ++t) target[(size_t) t].setOn (f.autoOn && f.autoTarget == t);
        tones[autoAmount].setEnabled (f.autoOn);
        tones[autoAmount].setAlpha (f.autoOn ? 1.0f : 0.45f);
        mono.setOn (f.mono); quieter.setOn (f.quieter); silent.setOn (f.silent);
        for (int t = 0; t < kExportTargets; ++t) exportTarget[(size_t) t].setOn (f.exportTarget == t);
        const bool words = f.recording != facts.recording || f.recordingWarns != facts.recordingWarns;
        facts = f;
        repaint (loudness);
        if (words) repaint (foot);
    }
    const Facts& getFacts() const noexcept { return facts; }
    juce::Slider& toneSlider (Tone t) { return tones[(size_t) t]; }
    juce::Slider& stemSlider (int s) { return stems[(size_t) s].level; }
    juce::Button& muteButton (int s) { return stems[(size_t) s].mute; }
    juce::Button& autoButton() { return autoOn; }
    juce::Button& targetButton (int t) { return target[(size_t) juce::jlimit (0, kTargets - 1, t)]; }
    juce::Button& monoButton() { return mono; }
    juce::Button& toolsButton() { return tools; }
    juce::Button& putBackButton() { return putBack; }

    void resized() override
    {
        namespace T = stemdeck::tokens;
        namespace L = stemdeck::layout;
        auto area = getLocalBounds();
        foot = area.removeFromBottom (T::actionBarHeight);
        area.reduce (kMargin, 0);
        auto top = area.removeFromTop (T::pageHeaderHeight);
        placeBack (close, top);
        heading = top;
        area.removeFromBottom (T::gap10);

        // Export sits last, like Arrange's: where a finished mix leaves the app. It
        // was only under the gear menu as "Export Center...".
        auto f = L::columns (foot.reduced (kMargin, 11), { L::Item::flexible (120, 220, 1.0f, 5, T::gap6), L::Item::fixed (138, 6, T::gap5),
                                                           L::Item::fixed (160, 7, T::gap5), L::Item::fixed (72, 9, T::gap6),
                                                           L::Item::fixed (T::exportActionWidth, 10, 0) });
        footWords = f[0];
        place (restart, f[1]); place (putBack, f[2]); place (tools, f[3]); place (exportMix, f[4]);

        const auto cols = L::columns (area, { L::Item::flexible (290, 400, 1.2f, 9, kGap), L::Item::flexible (200, 260, 0.8f, 8, kGap),
                                              L::Item::flexible (250, 320, 1.0f, 7, kGap), L::Item::fixed (110, 10, 0) });
        // Stems
        titles[0] = cols[0].withHeight (kTitle);
        auto rows = L::rows (cols[0].withTrimmedTop (kTitle + T::gap5), std::vector<L::Item> (4, L::Item::flexible (44, 64, 1.0f, 5, T::gap6)));
        for (size_t s = 0; s < stems.size(); ++s)
        {
            const auto c = L::columns (rows[s], { L::Item::flexible (110, 200, 1.0f, 9, T::gap5), L::Item::fixed (64, 8, T::gap5), L::Item::fixed (64, 7, 0) });
            place (stems[s].level, c[0]); place (stems[s].mute, c[1]); place (stems[s].solo, c[2]);
        }
        // Loudness is drawn; it needs no controls of its own.
        titles[1] = cols[1].withHeight (kTitle);
        {
            // Four choices in a row need 4 x 48 px; a narrow column stacks them 2 x 2.
            const bool stacked = cols[1].getWidth() < 4 * 48 + 3 * T::gap5;
            std::vector<L::Item> items {
                // The readouts drop whole lines when short; the export choice must stay.
                L::Item::flexible (72, 520, 1.0f, 7, T::gap10),
                L::Item::fixed (kTitle, 9, T::gap5), L::Item::fixed (36, 9, stacked ? T::gap5 : 0) };
            if (stacked) items.push_back (L::Item::fixed (36, 9, 0));
            const auto l = L::rows (cols[1].withTrimmedTop (kTitle + T::gap5), items);
            loudness = l[0]; titles[5] = l[1];
            if (stacked)
            {
                row (l[2], { &exportTarget[0], &exportTarget[1] });
                row (l[3], { &exportTarget[2], &exportTarget[3] });
            }
            else
                row (l[2], { &exportTarget[0], &exportTarget[1], &exportTarget[2], &exportTarget[3] });
        }
        // Sound
        const auto r = L::rows (cols[2], {
            L::Item::fixed (kTitle, 9, T::gap5),
            L::Item::flexible (34, 44, 0.6f, 9, T::gap5), L::Item::flexible (34, 44, 0.6f, 9, T::gap5), L::Item::flexible (34, 44, 0.6f, 9, T::gap10),
            L::Item::fixed (kTitle, 8, T::gap5),
            L::Item::flexible (34, 40, 0.3f, 8, T::gap5), L::Item::flexible (34, 40, 0.3f, 8, T::gap10),
            L::Item::fixed (kTitle, 7, T::gap5), L::Item::flexible (34, 40, 0.3f, 7, 0) });
        titles[2] = r[0]; titles[3] = r[4]; titles[4] = r[7];
        place (tones[filter], r[1]); place (tones[echo], r[2]); place (tones[ceiling], r[3]);
        row (r[5], { &autoOn, &target[0], &target[1], &target[2] });
        place (tones[autoAmount], r[6]);
        row (r[8], { &mono, &quieter, &silent });
        for (auto* b : { &mono, &quieter, &silent })
            b->setButtonText (b->getWidth() >= 110 ? b->getTitle().upToFirstOccurrenceOf (".", false, false) : b == &mono ? "Mono" : b == &quieter ? "Quieter" : "Silent");
        place (tones[level], cols[3]);
    }

    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        g.fillAll (T::c (T::bgApp));
        auto words = heading;
        g.setColour (T::c (T::fgPrimary));
        g.setFont (T::display (22.0f));
        g.drawText ("Master", words.removeFromLeft (100), juce::Justification::centredLeft, false);
        g.setColour (T::c (T::fgMuted));
        g.setFont (T::ui (T::tBody));
        g.drawText ("Everything here changes the whole mix.", words, juce::Justification::centredLeft, true);

        static constexpr const char* names[] { "Stems on every channel", "Loudness", "Sound", "Auto master", "Speakers only, never in the recording", "Export loudness, LUFS" };
        g.setFont (T::display (15.0f));
        g.setColour (T::c (T::fgPrimary));
        for (size_t i = 0; i < titles.size(); ++i) g.drawText (names[i], titles[i], juce::Justification::centredLeft, true);
        paintLoudness (g);

        g.setColour (T::c (T::barFace)); g.fillRect (foot);
        g.setColour (T::c (facts.recordingWarns ? T::barWarn : T::barTextDim));
        g.setFont (T::ui (T::tBody));
        g.drawFittedText (facts.recording, footWords, juce::Justification::centredLeft, 2);
    }

private:
    static constexpr int kMargin = stemdeck::tokens::pageMargin, kGap = 24, kTitle = 24;
    // Where the sliders' own resting points sit in 0..1; the editor sets the real ones.
    static constexpr double kUnityLevel = 0.5, kDefaultCeiling = 0.9;

    struct Row { Fill level; BlockButton mute { "Mute", BlockButton::Style::toggle }, solo { "Solo", BlockButton::Style::toggle }; };

    void tone (Tone t, const char* name, const char* hint, bool upright, double resting)
    {
        auto& f = tones[(size_t) t];
        f.configure (name, upright, resting, stemdeck::tokens::blockInk, stemdeck::tokens::barText);
        f.setTitle (name); f.setTooltip (hint);
        f.onValueChange = [this, t] { if (callbacks.onTone) callbacks.onTone (t, (float) tones[(size_t) t].getValue()); };
        addAndMakeVisible (f);
    }
    void button (BlockButton& b, const juce::String& title, const juce::String& hint, std::function<void()> Callbacks::* call)
    {
        b.setTitle (title); b.setTooltip (hint);
        b.onClick = [this, call] { if (callbacks.*call) (callbacks.*call)(); };
        addAndMakeVisible (b);
    }
    static void place (juce::Component& c, juce::Rectangle<int> b) { c.setVisible (! b.isEmpty()); c.setBounds (b); }
    static void row (juce::Rectangle<int> area, std::initializer_list<juce::Component*> items)
    {
        const std::vector<stemdeck::layout::Item> cells (items.size(), stemdeck::layout::Item::flexible (40, 60, 1.0f, 5, stemdeck::tokens::gap5));
        const auto c = stemdeck::layout::columns (area, cells);
        size_t i = 0; for (auto* item : items) place (*item, c[i++]);
    }

    void paintLoudness (juce::Graphics& g) const
    {
        namespace T = stemdeck::tokens;
        auto r = loudness;
        if (r.isEmpty()) return;
        // True-peak bars, left and right, on a dBTP scale; the ceiling is a line.
        auto meters = r.removeFromLeft (44);
        r.removeFromLeft (T::gap10);
        auto toY = [] (float db) { return juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f); };
        for (int ch = 0; ch < 2; ++ch)
        {
            auto bar = meters.removeFromLeft (18).toFloat(); meters.removeFromLeft (T::gap5);
            const float db = juce::Decibels::gainToDecibels (facts.peak[(size_t) ch], -60.0f);
            g.setColour (T::c (T::blockOff)); g.fillRect (bar);
            g.setColour (T::c (db > facts.ceilingDb + 0.05f ? T::danger : T::blockInk));
            g.fillRect (bar.withTrimmedTop (bar.getHeight() * (1.0f - toY (db))));
            g.setColour (T::c (T::fgPrimary));
            g.fillRect (bar.withY (bar.getY() + bar.getHeight() * (1.0f - toY (facts.ceilingDb))).withHeight (1.0f));
        }
        const bool sounding = facts.lufsNow > -70.0;
        auto line = [&] (const juce::String& big, const juce::String& small, float size, int height, bool warn = false)
        {
            auto cell = r.removeFromTop (height);
            if (cell.getHeight() < height) return;
            g.setColour (T::c (warn ? T::danger : T::fgPrimary)); g.setFont (T::display (size));
            g.drawText (big, cell.removeFromTop ((int) size + 8), juce::Justification::bottomLeft, true);
            g.setColour (T::c (T::fgMuted)); g.setFont (T::ui (T::tSmall));
            g.drawText (small, cell, juce::Justification::topLeft, true);
        };
        const auto none = juce::String (juce::CharPointer_UTF8 ("\xe2\x80\x94"));   // an em dash: no reading yet
        auto lu = [none] (double v) { return v > -70.0 ? juce::String (v, 1) : none; };
        line (sounding ? juce::String (facts.lufsNow, 1) : juce::String ("Silent"), sounding ? "LUFS, loudness now" : "nothing is playing", 40.0f, 72);
        line (lu (facts.lufsWhole), "LUFS, the whole mix so far", 22.0f, 50);
        const bool over = facts.truePeakMaxDb > facts.ceilingDb + 0.05;
        line (facts.truePeakMaxDb > -90.0 ? juce::String (facts.truePeakMaxDb, 1) : none,
              over ? "dBTP, highest peak: over the ceiling" : "dBTP, highest peak", 22.0f, 50, over);
        line (facts.reductionDb > 0.1f ? juce::String (facts.reductionDb, 1) + " dB" : juce::String ("Resting"),
              facts.reductionDb > 6.0f ? "limiter is working hard: lower the level" : facts.reductionDb > 0.1f ? "held back by the limiter" : "limiter", 22.0f, 50);
        line (lu (facts.lufsShort), "LUFS, the last 3 seconds", 22.0f, 50);
        line (facts.range > 0.05 ? juce::String (facts.range, 1) : none, "LU, quiet-to-loud range", 22.0f, 50);
        if (sounding)
            line (facts.correlation < 0.0f ? "Thin in mono" : facts.correlation < 0.3f ? "Wide" : "Safe in mono",
                  facts.correlation < 0.0f ? "parts cancel out on one speaker" : "stereo", 22.0f, 50);
    }

    Facts facts;
    std::array<Row, kNumStems> stems;
    std::array<Fill, numTones> tones;
    std::array<BlockButton, kTargets> target {{ { "", BlockButton::Style::toggle }, { "", BlockButton::Style::toggle }, { "", BlockButton::Style::toggle } }};
    std::array<BlockButton, kExportTargets> exportTarget {{ { "", BlockButton::Style::toggle }, { "", BlockButton::Style::toggle },
                                                            { "", BlockButton::Style::toggle }, { "", BlockButton::Style::toggle } }};
    BlockButton close { backLabel ("Board"), BlockButton::Style::control }, autoOn { "Off", BlockButton::Style::toggle },
                mono { "Mono", BlockButton::Style::toggle }, quieter { "Quieter", BlockButton::Style::toggle }, silent { "Silent", BlockButton::Style::toggle },
                restart { "Restart loudness", BlockButton::Style::bar }, putBack { "Put everything back", BlockButton::Style::bar }, tools { "Tools", BlockButton::Style::bar },
                exportMix { "Export mix", BlockButton::Style::barPrimary };
    juce::Rectangle<int> heading, loudness, foot, footWords;
    std::array<juce::Rectangle<int>, 6> titles;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BlocksMasterView)
};

} // namespace stemdeck::blocks
