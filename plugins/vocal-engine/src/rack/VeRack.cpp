// SPDX-License-Identifier: AGPL-3.0-or-later
#include "VeRack.h"
#include <sattari_audio_core/SattariModule.h>
#include <sattari_audio_core/SattariParameters.h>
#include <sattari_audio_core/modules/CleanModule.h>
#include <sattari_audio_core/modules/GateModule.h>
#include <sattari_audio_core/modules/DeEssModule.h>
#include <sattari_audio_core/modules/EqModule.h>
#include <sattari_audio_core/modules/CompModule.h>
#include <sattari_audio_core/modules/HeatModule.h>
#include <sattari_audio_core/modules/DoubleModule.h>
#include <sattari_audio_core/modules/FaceModule.h>
#include <sattari_audio_core/modules/GlassChoirModule.h>
#include <sattari_audio_core/modules/SpaceModule.h>

namespace ve::rack
{
namespace
{
const ControlInfo& noControl()
{
    static const ControlInfo none;
    return none;
}

// ---- Vocal Engine stages -------------------------------------------------------
// Each stage applies the knob engine's values once per control chunk (when the
// context revision moves), exactly as the fixed chain did.
class StageUnit : public Unit
{
public:
    explicit StageUnit (const StageContext& c) : context (c) {}
    void resetUnit() override { resetStage(); }
    void process (juce::AudioBuffer<float>& b, juce::MidiBuffer&, const sattari::host::TransportSnapshot&) override
    {
        if (seen != context.revision || ! applied) { applySettings(); seen = context.revision; applied = true; }
        processStage (b);
    }

protected:
    virtual void resetStage() = 0;
    virtual void applySettings() = 0;
    virtual void processStage (juce::AudioBuffer<float>&) = 0;
    const StageContext& context;
    std::array<float, 64> mid {}, side {}, a {}, c {};

private:
    unsigned seen = 0;
    bool applied = false;
};

class LockUnit final : public StageUnit
{
public:
    using StageUnit::StageUnit;
    void prepareUnit (double sr, int block, int) override { stage.prepare (sr, juce::jmax (block, 32)); }
    int unitLatency() const override { return stage.getLatency(); }
    const LockStage* pitchSource() const override { return &stage; }
private:
    void resetStage() override { stage.reset(); }
    void applySettings() override
    {
        const auto& s = context.settings;
        stage.setParams (at (s, EP::Correction), at (s, EP::RetuneMs), at (s, EP::Humanize), context.key, context.scale, context.modes[Lock],
                         at (s, EP::VoxBlend), at (s, EP::LockGlide));
        stage.setMidiAndTuning (context.lockMidiNote, context.lockChordActive ? &context.lockChord : nullptr,
                                context.lockTransposeCents, context.lockReferenceHz);
    }
    void processStage (juce::AudioBuffer<float>& b) override
    { processMid (b, mid.data(), side.data(), [this] (float* x, int n) { stage.process (x, n); }); }
    LockStage stage;
};

class PresenceUnit final : public StageUnit
{
public:
    using StageUnit::StageUnit;
    void prepareUnit (double sr, int, int) override { stage.prepare (sr); }
    int unitLatency() const override { return 0; }
private:
    void resetStage() override { stage.reset(); }
    void applySettings() override
    {
        const auto& s = context.settings;
        stage.set (at (s, EP::HpfHz), at (s, EP::BodyDb), at (s, EP::MudDb), at (s, EP::PresenceDb), at (s, EP::AirDb),
                   at (s, EP::Deess), context.modes[Presence]);
    }
    void processStage (juce::AudioBuffer<float>& b) override
    { processMid (b, mid.data(), side.data(), [this] (float* x, int n) { stage.process (x, n); }); }
    PresenceProcessor stage;
};

class ImpactUnit final : public StageUnit
{
public:
    using StageUnit::StageUnit;
    void prepareUnit (double sr, int, int) override { stage.prepare (sr); }
    int unitLatency() const override { return 0; }
private:
    void resetStage() override { stage.reset(); }
    void applySettings() override
    {
        const auto& s = context.settings;
        stage.setParams (context.modes[Impact], at (s, EP::CompThreshDb), at (s, EP::CompRatio), at (s, EP::ParallelMix), at (s, EP::TransientAmt),
                         at (s, EP::ImpactSpeed));
    }
    void processStage (juce::AudioBuffer<float>& b) override
    { processMid (b, mid.data(), side.data(), [this] (float* x, int n) { stage.process (x, n); }); }
    ImpactProcessor stage;
};

class TextureUnit final : public StageUnit
{
public:
    using StageUnit::StageUnit;
    void prepareUnit (double sr, int, int) override { stage.prepare (sr); }
    int unitLatency() const override { return stage.getLatency(); }
private:
    void resetStage() override { stage.reset(); }
    void applySettings() override
    {
        const auto& s = context.settings;
        stage.setParams (context.modes[Texture], at (s, EP::Drive), at (s, EP::SatMix), at (s, EP::LoFi), at (s, EP::Warmth));
    }
    void processStage (juce::AudioBuffer<float>& b) override
    { processMid (b, mid.data(), side.data(), [this] (float* x, int n) { stage.process (x, n); }); }
    TextureProcessor stage;
};

// Layers: the lead passes through its bus strip; the four layer paths render from the mid
// onto their own bus strips; everything is summed, and each bus's post-fader signal is
// collected into the Reverb, Delay and Atmosphere sends for Space.
class LayersUnit final : public StageUnit
{
public:
    using StageUnit::StageUnit;
    void prepareUnit (double sr, int, int) override
    {
        stage.prepare (sr);
        for (auto& strip : strips) strip.prepare (sr);
    }
    int unitLatency() const override { return 0; }
private:
    void resetStage() override { stage.reset(); for (auto& strip : strips) strip.reset(); }
    void applySettings() override
    {
        stage.setSettings (context.layers);
        for (int b = 0; b <= BusChoir; ++b)
            strips[(size_t) b].set (context.mixer.bus[(size_t) b], context.mixer.soloed (b));
    }
    void processStage (juce::AudioBuffer<float>& b) override
    {
        const int n = b.getNumSamples();
        float* l = b.getWritePointer (0);
        float* r = b.getNumChannels() > 1 ? b.getWritePointer (1) : nullptr;
        float leadL[64], leadR[64], sendL[64], sendR[64];
        for (int i = 0; i < n; ++i)
        {
            leadL[i] = l[i];
            leadR[i] = r != nullptr ? r[i] : l[i];
            mid[(size_t) i] = 0.5f * (leadL[i] + leadR[i]);
        }
        stage.process (mid.data(), n, out);

        auto& ctx = context;
        std::fill (ctx.sendRevL.begin(), ctx.sendRevL.begin() + n, 0.0f);
        std::fill (ctx.sendRevR.begin(), ctx.sendRevR.begin() + n, 0.0f);
        std::fill (ctx.sendDelL.begin(), ctx.sendDelL.begin() + n, 0.0f);
        std::fill (ctx.sendDelR.begin(), ctx.sendDelR.begin() + n, 0.0f);
        std::fill (ctx.sendAtmL.begin(), ctx.sendAtmL.begin() + n, 0.0f);
        std::fill (ctx.sendAtmR.begin(), ctx.sendAtmR.begin() + n, 0.0f);

        float* busL[] = { leadL, out.dblL, out.wideL, out.harL, out.choL };
        float* busR[] = { leadR, out.dblR, out.wideR, out.harR, out.choR };
        for (int bus = 0; bus <= BusChoir; ++bus)
        {
            auto& strip = strips[(size_t) bus];
            strip.process (busL[bus], busR[bus], n, sendL, sendR);
            const auto& bs = strip.current();
            for (int i = 0; i < n; ++i)
            {
                ctx.sendRevL[(size_t) i] += sendL[i] * bs.reverbSend; ctx.sendRevR[(size_t) i] += sendR[i] * bs.reverbSend;
                ctx.sendDelL[(size_t) i] += sendL[i] * bs.delaySend;  ctx.sendDelR[(size_t) i] += sendR[i] * bs.delaySend;
                ctx.sendAtmL[(size_t) i] += sendL[i] * bs.atmosSend;  ctx.sendAtmR[(size_t) i] += sendR[i] * bs.atmosSend;
            }
        }
        ctx.sendsValid = true;
        ctx.sendsWritten = true;

        for (int i = 0; i < n; ++i)
        {
            const float sl = leadL[i] + out.dblL[i] + out.wideL[i] + out.harL[i] + out.choL[i];
            const float sr = leadR[i] + out.dblR[i] + out.wideR[i] + out.harR[i] + out.choR[i];
            if (r != nullptr) { l[i] = sl; r[i] = sr; }
            else              { l[i] = 0.5f * (sl + sr); }
        }

        ctx.leadNote.store (stage.getLeadNote(), std::memory_order_relaxed);
        for (int v = 0; v < 4; ++v)
        {
            ctx.harmonyNotes[(size_t) v].store (stage.getHarmonyNote (v), std::memory_order_relaxed);
            ctx.choirNotes[(size_t) v].store (stage.getChoirNote (v), std::memory_order_relaxed);
        }
    }
    LayersEngine stage;
    LayersEngine::Output out {};
    std::array<BusStrip, 5> strips;
};

// Space: three fully wet returns (Reverb, Delay, Atmosphere) on their own bus strips, fed by
// the sends Layers collected (or by the incoming signal when no Layers ran before it).
// Distance pushes the dry signal back: darker and quieter, with more room around it.
class SpaceUnit final : public StageUnit
{
public:
    using StageUnit::StageUnit;
    void prepareUnit (double sr, int, int) override
    {
        rate = sr;
        stage.prepare (sr);
        for (auto& strip : strips) strip.prepare (sr);
        lastDistance = -1.0f;
    }
    int unitLatency() const override { return 0; }
private:
    void resetStage() override
    {
        stage.reset();
        for (auto& strip : strips) strip.reset();
        distL.reset(); distR.reset();
        distGain = 1.0f - 0.45f * context.space.distance;
        distMix = juce::jlimit (0.0f, 1.0f, context.space.distance / 0.05f);
    }
    void applySettings() override
    {
        stage.setSettings (context.space);
        for (int i = 0; i < 3; ++i)
            strips[(size_t) i].set (context.mixer.bus[(size_t) (BusReverb + i)], context.mixer.soloed (BusReverb + i));
        const float d = juce::jlimit (0.0f, 1.0f, context.space.distance);
        if (std::abs (d - lastDistance) > 0.002f)
        {
            lastDistance = d;
            const double cutoff = 20000.0 * std::pow (0.25, (double) d);
            distL.lowpass (rate, cutoff);
            distR.lowpass (rate, cutoff);
        }
        distTarget = 1.0f - 0.45f * d;
        distMixTarget = juce::jlimit (0.0f, 1.0f, d / 0.05f);
    }
    void processStage (juce::AudioBuffer<float>& b) override
    {
        const int n = b.getNumSamples();
        float* l = b.getWritePointer (0);
        float* r = b.getNumChannels() > 1 ? b.getWritePointer (1) : nullptr;
        const auto& ctx = context;
        const float *rl, *rr, *dl, *dr, *al, *ar;
        float inL[64], inR[64], tmp[6][64];
        for (int i = 0; i < n; ++i) { inL[i] = l[i]; inR[i] = r != nullptr ? r[i] : l[i]; }
        if (ctx.sendsValid && ctx.sendsFull)
        {
            rl = ctx.sendRevL.data(); rr = ctx.sendRevR.data(); dl = ctx.sendDelL.data();
            dr = ctx.sendDelR.data(); al = ctx.sendAtmL.data(); ar = ctx.sendAtmR.data();
        }
        else
        {
            const auto& lead = ctx.mixer.bus[BusLead];
            for (int i = 0; i < n; ++i)
            {
                tmp[0][i] = inL[i] * lead.reverbSend; tmp[1][i] = inR[i] * lead.reverbSend;
                tmp[2][i] = inL[i] * lead.delaySend;  tmp[3][i] = inR[i] * lead.delaySend;
                tmp[4][i] = inL[i] * lead.atmosSend;  tmp[5][i] = inR[i] * lead.atmosSend;
            }
            if (ctx.sendsValid)
            {
                // A Layers slot fading in or out: its (pre-scaled) sends plus the rest from here.
                const std::array<float, 64>* sends[] = { &ctx.sendRevL, &ctx.sendRevR, &ctx.sendDelL, &ctx.sendDelR, &ctx.sendAtmL, &ctx.sendAtmR };
                for (int k = 0; k < 6; ++k)
                    for (int i = 0; i < n; ++i)
                        tmp[k][i] = (*sends[k])[(size_t) i] + (1.0f - ctx.sendWeight[(size_t) i]) * tmp[k][i];
            }
            rl = tmp[0]; rr = tmp[1]; dl = tmp[2]; dr = tmp[3]; al = tmp[4]; ar = tmp[5];
        }
        stage.process (rl, rr, dl, dr, al, ar, returns, n, ctx.activity);
        strips[0].process (returns.revL, returns.revR, n);
        strips[1].process (returns.delL, returns.delR, n);
        strips[2].process (returns.atmL, returns.atmR, n);
        const float coef = 0.999f;
        for (int i = 0; i < n; ++i)
        {
            distGain = distTarget + coef * (distGain - distTarget);
            distMix = distMixTarget + coef * (distMix - distMixTarget);
            // The distance filter always runs (its state stays primed) and is blended in.
            float a = inL[i], c = inR[i];
            a += distMix * (distL.process (a) - a);
            c += distMix * (distR.process (c) - c);
            a = a * distGain + returns.revL[i] + returns.delL[i] + returns.atmL[i];
            c = c * distGain + returns.revR[i] + returns.delR[i] + returns.atmR[i];
            if (r != nullptr) { l[i] = a; r[i] = c; }
            else              { l[i] = 0.5f * (a + c); }
        }
        ctx.throwCount.store (stage.throwsFired(), std::memory_order_relaxed);
    }
    double rate = 48000.0;
    SpaceProcessor stage;
    SpaceProcessor::Returns returns {};
    std::array<BusStrip, 3> strips;
    Biquad distL, distR;
    float lastDistance = -1.0f, distGain = 1.0f, distTarget = 1.0f, distMix = 0.0f, distMixTarget = 0.0f;
};

// ---- Shared Sattari modules ------------------------------------------------------
// A private parameter host lets each slot run the original module DSP, including
// modules that cache raw parameter pointers. Only the audio thread writes them.
class ParameterHost final : public juce::AudioProcessor
{
public:
    explicit ParameterHost (sattari::dsp::SattariModule& m) : state (*this, nullptr, "UNIT", layout (m)) {}
    static juce::AudioProcessorValueTreeState::ParameterLayout layout (sattari::dsp::SattariModule& m)
    { sattari::dsp::SattariModule::ParamList list; m.addParameters (list, {}); return { list.begin(), list.end() }; }
    const juce::String getName() const override { return "Vocal Engine module state"; }
    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    bool hasEditor() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}
    juce::AudioProcessorValueTreeState state;
};

std::unique_ptr<sattari::dsp::SattariModule> makeModule (int type)
{
    using namespace sattari::dsp;
    switch (type)
    {
        case clean:      return std::make_unique<CleanModule>();
        case gate:       return std::make_unique<GateModule>();
        case deess:      return std::make_unique<DeEssModule>();
        case eq:         return std::make_unique<EqModule>();
        case comp:       return std::make_unique<CompModule>();
        case heat:       return std::make_unique<HeatModule>();
        case doubleFx:   return std::make_unique<DoubleModule>();
        case face:       return std::make_unique<FaceModule>();
        case glassChoir: return std::make_unique<GlassChoirModule>();
        case spaceFx:    return std::make_unique<SpaceModule>();
        default:         return {};
    }
}

class SharedUnit final : public Unit
{
public:
    explicit SharedUnit (int type) : module (makeModule (type)), host (*module)
    {
        module->link (host.state, {});
        int c = 0;
        for (auto* parameter : host.getParameters())
        {
            if (c >= controls) break;
            auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (parameter);
            if (ranged == nullptr) continue;
            params[(size_t) c] = ranged;
            raw[(size_t) c] = host.state.getRawParameterValue (ranged->paramID);
            auto& info = metadata[(size_t) c];
            info.valid = true; info.name = ranged->getName (64); info.parameterId = ranged->paramID;
            info.range = ranged->getNormalisableRange(); info.initial = ranged->getDefaultValue(); info.unit = ranged->getLabel();
            if (auto* choice = dynamic_cast<juce::AudioParameterChoice*> (ranged)) info.choices = choice->choices;
            info.toggle = dynamic_cast<juce::AudioParameterBool*> (ranged) != nullptr;
            if (info.choices.isEmpty() && ! info.toggle && info.unit.isEmpty()
                && juce::approximatelyEqual (info.range.start, 0.0f) && juce::approximatelyEqual (info.range.end, 1.0f))
            { info.unit = "%"; info.displayScale = 100.0f; }
            ++c;
        }
        totalParameters = host.getParameters().size();
    }
    void prepareUnit (double sr, int block, int channels) override { module->prepare (sr, block, channels); }
    void resetUnit() override { module->reset(); }
    int unitLatency() const override { return module->latencySamples(); }
    bool stepped (int control) const override
    { const auto& i = metadata[(size_t) control]; return i.toggle || ! i.choices.isEmpty(); }
    const ControlInfo& info (int control) const override
    { return juce::isPositiveAndBelow (control, controls) ? metadata[(size_t) control] : noControl(); }
    void apply (const std::array<float, controls>& values) override
    {
        for (int i = 0; i < controls; ++i)
            if (raw[(size_t) i] != nullptr)
                raw[(size_t) i]->store (params[(size_t) i]->convertFrom0to1 (juce::jlimit (0.0f, 1.0f, values[(size_t) i])), std::memory_order_relaxed);
    }
    void process (juce::AudioBuffer<float>& b, juce::MidiBuffer& midi, const sattari::host::TransportSnapshot& transport) override
    {
        module->setTransport (transport); module->setSidechain (nullptr);
        module->process (b, midi);
    }
    int totalParameters = 0;

private:
    std::unique_ptr<sattari::dsp::SattariModule> module;
    ParameterHost host;
    std::array<juce::RangedAudioParameter*, controls> params {};
    std::array<std::atomic<float>*, controls> raw {};
    std::array<ControlInfo, controls> metadata;
};
} // namespace

const ControlInfo& Unit::info (int) const { return noControl(); }

std::unique_ptr<Unit> makeUnit (int type, const StageContext& context)
{
    switch (type)
    {
        case lock:     return std::make_unique<LockUnit> (context);
        case presence: return std::make_unique<PresenceUnit> (context);
        case impact:   return std::make_unique<ImpactUnit> (context);
        case texture:  return std::make_unique<TextureUnit> (context);
        case layers:   return std::make_unique<LayersUnit> (context);
        case space:    return std::make_unique<SpaceUnit> (context);
        default:       return isShared (type) ? std::make_unique<SharedUnit> (type) : nullptr;
    }
}

juce::String typeName (int type)
{
    static const char* names[] = { "Empty", "Lock", "Presence", "Impact", "Texture", "Layers", "Space",
                                   "Clean", "Gate", "De-Ess", "EQ", "Comp", "Heat", "Double", "Face", "Glass Choir", "Space FX" };
    static_assert (sizeof (names) / sizeof (names[0]) == typeCount);
    return names[juce::jlimit (0, typeCount - 1, type)];
}

juce::StringArray collectionNames() { return { "All", "Vocal Engine", "Vocal" }; }

juce::Array<int> collection (int index)
{
    if (index == 1) return { lock, presence, impact, texture, layers, space };
    // Modular's Vocal collection, in Modular's order.
    if (index == 2) return { clean, gate, deess, eq, comp, heat, doubleFx, face, glassChoir, spaceFx };
    juce::Array<int> all;
    for (int t = 1; t < typeCount; ++t) all.add (t);
    return all;
}

juce::String slotId (int slot, const juce::String& suffix) { return "slot" + juce::String (slot + 1) + "." + suffix; }
juce::String controlId (int slot, int control) { return slotId (slot, "control" + juce::String (control + 1)); }
juce::String macroId (int macro, const juce::String& suffix) { return "macro" + juce::String (macro + 1) + "." + suffix; }

void addParameters (std::vector<std::unique_ptr<juce::RangedAudioParameter>>& out)
{
    using F = juce::AudioParameterFloat; using I = juce::AudioParameterInt;
    for (int s = 0; s < slots; ++s)
    {
        const auto label = "Slot " + juce::String (s + 1);
        out.push_back (std::make_unique<I> (juce::ParameterID { slotId (s, "type"), 1 }, label + " Module", 0, typeCount - 1,
                                            s < (int) defaultChain.size() ? defaultChain[(size_t) s] : (int) empty));
        out.push_back (std::make_unique<sattari::parameters::Bool> (juce::ParameterID { slotId (s, "bypass"), 1 }, label + " Bypass", false));
        for (int c = 0; c < controls; ++c)
            out.push_back (std::make_unique<F> (juce::ParameterID { controlId (s, c), 1 }, label + " Control " + juce::String (c + 1),
                                                juce::NormalisableRange<float> (0.0f, 1.0f), 0.0f));
    }
    for (int m = 0; m < macros; ++m)
    {
        const auto label = "Macro " + juce::String (m + 1);
        out.push_back (std::make_unique<F> (juce::ParameterID { macroId (m), 1 }, label, juce::NormalisableRange<float> (0.0f, 1.0f), 0.0f));
        for (int i = 0; i < mappings; ++i)
        {
            const auto suffix = juce::String (i + 1);
            out.push_back (std::make_unique<I> (juce::ParameterID { macroId (m, "target" + suffix), 1 }, label + " Target " + suffix, 0, slots * macroControls, 0));
            out.push_back (std::make_unique<F> (juce::ParameterID { macroId (m, "low" + suffix), 1 }, label + " Low " + suffix, juce::NormalisableRange<float> (0.0f, 1.0f), 0.0f));
            out.push_back (std::make_unique<F> (juce::ParameterID { macroId (m, "high" + suffix), 1 }, label + " High " + suffix, juce::NormalisableRange<float> (0.0f, 1.0f), 1.0f));
        }
    }
}

juce::String ControlInfo::text (float normalised) const
{
    const float actual = range.convertFrom0to1 (juce::jlimit (0.0f, 1.0f, normalised));
    if (! choices.isEmpty()) return choices[juce::jlimit (0, choices.size() - 1, juce::roundToInt (actual))];
    if (toggle) return actual >= 0.5f ? "On" : "Off";
    if (unit == "%") return juce::String (actual * displayScale, 1) + "%";
    return juce::String (actual, range.interval >= 1.0f ? 0 : range.interval >= 0.1f ? 1 : 2) + (unit.isEmpty() ? "" : " " + unit);
}
} // namespace ve::rack
