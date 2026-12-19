// Helpers shared by the MainPluginProcessor*.cpp translation units. Private to
// the processor: nothing outside src/MainPluginProcessor*.cpp includes this.
#pragma once
#include "MainPluginProcessor.h"
#include "GainScale.h"

namespace stemdeck::processor_detail
{
// Two-phase load (§A3). The single-phase path decodes AND analyses before the deck
// ever sees audio, so time-to-playable scaled with track length: measured 424ms at
// 2 minutes and 1365ms at 5, against a 200ms bound. Decode is the only work that has
// to precede sound; analysis is published afterwards through the deck's refined-
// analysis channel, which already existed for neural refinement.
class TwoPhaseAudioLoadJob final : public juce::ThreadPoolJob
{
public:
    using Decoded  = std::shared_ptr<DeckPlayer::LoadedAudio>;
    TwoPhaseAudioLoadJob (juce::File f,
                          std::function<Decoded (const juce::File&)> decodeFn,
                          std::function<void (TrackAnalysis&, const DeckPlayer::LoadedAudio&, const juce::File&)> analyseFn,
                          std::function<void (std::shared_ptr<const DeckPlayer::LoadedAudio>)> onAudioReady,
                          std::function<void (std::shared_ptr<const TrackAnalysis>)> onAnalysisReady)
        : ThreadPoolJob ("StemDeck audio load (2-phase)"), file (std::move (f)),
          decode (std::move (decodeFn)), analyse (std::move (analyseFn)),
          onAudio (std::move (onAudioReady)), onAnalysis (std::move (onAnalysisReady)) {}

    JobStatus runJob() override
    {
        auto loaded = decode (file);
        if (loaded == nullptr)
            return jobHasFinished;

        // PHASE 1 — the deck is playable from here.
        std::shared_ptr<const DeckPlayer::LoadedAudio> published = loaded;
        juce::MessageManager::callAsync ([published, cb = onAudio]() mutable
        { if (cb) cb (std::move (published)); });

        if (shouldExit())
            return jobHasFinished;

        // PHASE 2 — analysis into a SEPARATE object. `loaded` is now visible to the
        // audio thread, so filling its analysis field in place would be a race.
        auto analysis = std::make_shared<TrackAnalysis>();
        analyse (*analysis, *loaded, file);

        if (shouldExit())
            return jobHasFinished;

        juce::MessageManager::callAsync (
            [a = std::shared_ptr<const TrackAnalysis> (std::move (analysis)), cb = onAnalysis]() mutable
        { if (cb) cb (std::move (a)); });
        return jobHasFinished;
    }

private:
    juce::File file;
    std::function<Decoded (const juce::File&)> decode;
    std::function<void (TrackAnalysis&, const DeckPlayer::LoadedAudio&, const juce::File&)> analyse;
    std::function<void (std::shared_ptr<const DeckPlayer::LoadedAudio>)> onAudio;
    std::function<void (std::shared_ptr<const TrackAnalysis>)> onAnalysis;
};

class AudioLoadJob final : public juce::ThreadPoolJob
{
public:
    AudioLoadJob (juce::File f,
                  std::function<std::shared_ptr<const DeckPlayer::LoadedAudio>(const juce::File&)> loader,
                  std::function<void(std::shared_ptr<const DeckPlayer::LoadedAudio>)> done)
        : ThreadPoolJob ("StemDeck audio load"), file (std::move (f)), load (std::move (loader)), onDone (std::move (done)) {}

    JobStatus runJob() override
    {
        auto loaded = load (file);
        juce::MessageManager::callAsync ([loaded, cb = onDone]() mutable
        {
            if (cb)
                cb (std::move (loaded));
        });
        return jobHasFinished;
    }

private:
    juce::File file;
    std::function<std::shared_ptr<const DeckPlayer::LoadedAudio>(const juce::File&)> load;
    std::function<void(std::shared_ptr<const DeckPlayer::LoadedAudio>)> onDone;
};

// This build decodes bare char* literals as Latin-1; wrap non-ASCII text so it
// is interpreted as UTF-8 (otherwise "•" / "→" render as mojibake).
inline juce::String u8 (const char* s) { return juce::String (juce::CharPointer_UTF8 (s)); }

inline std::unique_ptr<juce::AudioParameterFloat> floatParam (const juce::String& id, const juce::String& name,
                                                       float min, float max, float def, const juce::String& suffix = {})
{
    juce::NormalisableRange<float> range (min, max, 0.001f);   // keep fine internal precision
    const auto unit = suffix.trim();                            // host-facing label only
    // Display 1 decimal place so readouts stay short ("120.0") instead of the
    // 0.001-interval default "120.000". The Slider appends its own unit suffix, so the
    // value text must NOT include the unit here, or it would double ("0.0 dB dB").
    return std::make_unique<juce::AudioParameterFloat> (juce::ParameterID (id, 1), name, range, def,
        juce::AudioParameterFloatAttributes()
            .withLabel (unit)
            .withStringFromValueFunction ([] (float v, int) { return juce::String (v, 1); }));
}

// Store dB for backward compatibility, but present the control as a universal
// 0..300% gain with 100% physically centred. Old project values therefore retain
// their exact loudness while the musician sees one consistent gain language.
inline std::unique_ptr<juce::AudioParameterFloat> percentGainParam (
    const juce::String& id, const juce::String& name, float minimumDb,
    float defaultDb)
{
    // Keep this continuous. kMaxDb is the exact 20*log10(3) endpoint and is not
    // an integer multiple of 0.001 dB from every minimum; snapping therefore
    // made AU hosts read the maximum back as ~0.99997 instead of exactly 1.0.
    juce::NormalisableRange<float> range (minimumDb, stemdeck::gainscale::kMaxDb);
    range.setSkewForCentre (0.0f);
    return std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID (id, 1), name, range,
        juce::jlimit (minimumDb, stemdeck::gainscale::kMaxDb, defaultDb),
        juce::AudioParameterFloatAttributes()
            .withLabel ("%")
            .withStringFromValueFunction ([] (float db, int)
            {
                return stemdeck::gainscale::percentTextFromDb (db);
            })
            .withValueFromStringFunction ([] (const juce::String& text)
            {
                return stemdeck::gainscale::percentToDb (text.getFloatValue());
            }));
}

// The channel EQ bands. Same ID, range, skew and default as percentGainParam
// (projects, automation and takes keep their values); only the text a host shows
// is dB, the same text as the app's own EQ readouts (gainscale::eqTextFromDb).
inline std::unique_ptr<juce::AudioParameterFloat> eqDbParam (
    const juce::String& id, const juce::String& name, float minimumDb,
    float defaultDb)
{
    juce::NormalisableRange<float> range (minimumDb, stemdeck::gainscale::kMaxDb);
    range.setSkewForCentre (0.0f);
    return std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID (id, 1), name, range,
        juce::jlimit (minimumDb, stemdeck::gainscale::kMaxDb, defaultDb),
        juce::AudioParameterFloatAttributes()
            .withLabel ("dB")
            .withStringFromValueFunction ([] (float db, int)
            {
                return stemdeck::gainscale::eqTextFromDb (db);
            })
            .withValueFromStringFunction ([minimumDb] (const juce::String& text)
            {
                const auto t = text.trim();
                if (t.equalsIgnoreCase ("kill")) return minimumDb;
                return juce::jlimit (minimumDb, stemdeck::gainscale::kMaxDb,
                                     t.trimCharactersAtStart ("+").getFloatValue());
            }));
}

inline std::unique_ptr<juce::AudioParameterFloat> linearPercentParam (
    const juce::String& id, const juce::String& name)
{
    juce::NormalisableRange<float> range (stemdeck::stemgain::kMin,
                                           stemdeck::stemgain::kMax, 0.001f);
    range.setSkewForCentre (stemdeck::stemgain::kUnity);
    return std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID (id, 1), name, range, stemdeck::stemgain::kUnity,
        juce::AudioParameterFloatAttributes()
            .withLabel ("%")
            .withStringFromValueFunction ([] (float percent, int)
            {
                return juce::String (juce::roundToInt (percent));
            })
            .withValueFromStringFunction ([] (const juce::String& text)
            {
                return juce::jlimit (stemdeck::stemgain::kMin,
                                     stemdeck::stemgain::kMax,
                                     text.getFloatValue());
            }));
}

inline std::unique_ptr<juce::AudioParameterChoice> choiceParam (const juce::String& id, const juce::String& name,
                                                         const juce::StringArray& choices, int def)
{
    return std::make_unique<juce::AudioParameterChoice> (juce::ParameterID (id, 1), name, choices, def);
}

inline juce::File withSuffix (const juce::File& file, const juce::String& suffix)
{
    return file.getParentDirectory().getChildFile (file.getFileNameWithoutExtension() + suffix).withFileExtension ("wav");
}

inline juce::String deckNameFor (int deckIndex)
{
    return "Deck " + juce::String::charToString ((juce_wchar) ('A' + juce::jlimit (0, kMaxChannels - 1, deckIndex)));
}

// Crossfader response law. Returns { A/C-bus gain, B/D-bus gain } for a fader
// position in [0,1], shaped by `curve` (0 Smooth, 1 Linear, 2 Sharp, 3 Cut).
// `reverse` (hamster) flips the fader sense so the two busses trade ends.
inline std::pair<float, float> crossfaderBusGains (float x, int curve, bool reverse) noexcept
{
    x = juce::jlimit (0.0f, 1.0f, x);
    if (reverse)
        x = 1.0f - x;

    const float halfPi = juce::MathConstants<float>::halfPi;
    switch (juce::jlimit (0, 3, curve))
    {
        case 1:   // Linear — constant-sum; gentle -6 dB dip through the centre.
            return { 1.0f - x, x };

        case 2:   // Sharp — equal-power on a centre-steepened position warp.
        {
            const float d  = x - 0.5f;                                   // -0.5..0.5
            const float w  = std::copysign (std::pow (std::abs (d) * 2.0f, 0.45f), d);
            const float xs = juce::jlimit (0.0f, 1.0f, 0.5f + 0.5f * w); // steeper near centre
            return { std::cos (xs * halfPi), std::sin (xs * halfPi) };
        }

        case 3:   // Cut / transform — each side full except in a narrow edge band.
        {
            const float band = 0.10f;
            return { juce::jlimit (0.0f, 1.0f, (1.0f - x) / band),
                     juce::jlimit (0.0f, 1.0f, x / band) };
        }

        default:  // Smooth — classic equal-power blend.
            return { std::cos (x * halfPi), std::sin (x * halfPi) };
    }
}

inline float readPreviewSample (const DeckPlayer::LoadedAudio& audio,
                         const ChunkedAudioFile::ReadView& streamView,
                         int channel, double position) noexcept
{
    if (audio.streamed != nullptr)
        return ChunkedAudioFile::readInterpolated (streamView, channel, position);

    const auto& source = audio.audio;
    if (source.getNumChannels() <= 0 || source.getNumSamples() <= 0)
        return 0.0f;

    const int ch = juce::jlimit (0, source.getNumChannels() - 1, channel);
    const int i0 = juce::jlimit (0, source.getNumSamples() - 1,
                                 (int) std::floor (position));
    const int i1 = juce::jmin (source.getNumSamples() - 1, i0 + 1);
    const float fraction = (float) juce::jlimit (0.0, 1.0, position - std::floor (position));
    return source.getSample (ch, i0)
         + fraction * (source.getSample (ch, i1) - source.getSample (ch, i0));
}

inline stemdeck::events::Scope channelScope (ChannelID id)
{
    stemdeck::events::Scope sc;
    sc.kind    = stemdeck::events::ScopeKind::channel;
    sc.channel = id;
    return sc;
}

inline stemdeck::events::Scope stemScope (ChannelID id, int stemIndex)
{
    stemdeck::events::Scope sc;
    sc.kind     = stemdeck::events::ScopeKind::stem;
    sc.channel  = id;
    sc.stemLane = (stemdeck::events::StemLane) (DeckPlayer::drumsStem + stemIndex);
    return sc;
}
} // namespace stemdeck::processor_detail
