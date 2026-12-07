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
        stage.setParams (at (s, EP::Correction), at (s, EP::RetuneMs), at (s, EP::Humanize), context.key, context.scale, context.modes[Lock]);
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
        stage.setParams (context.modes[Impact], at (s, EP::CompThreshDb), at (s, EP::CompRatio), at (s, EP::ParallelMix), at (s, EP::TransientAmt));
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
        stage.setParams (context.modes[Texture], at (s, EP::Drive), at (s, EP::SatMix), at (s, EP::LoFi));
    }
    void processStage (juce::AudioBuffer<float>& b) override
    { processMid (b, mid.data(), side.data(), [this] (float* x, int n) { stage.process (x, n); }); }
    TextureProcessor stage;
};

// Layers: the doubler reads the mid and adds its two voices to left and right.
class LayersUnit final : public StageUnit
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
        stage.setParams (context.modes[Layers] == LayersOff ? 0.0f : at (s, EP::DoubleMix), at (s, EP::DoubleWidth),
                         at (s, EP::DoubleDetune), at (s, EP::DoubleDelayMs));
    }
    void processStage (juce::AudioBuffer<float>& b) override
    {
        const int n = b.getNumSamples();
        float* l = b.getWritePointer (0);
        float* r = b.getNumChannels() > 1 ? b.getWritePointer (1) : nullptr;
        for (int i = 0; i < n; ++i) mid[(size_t) i] = 0.5f * (l[i] + (r != nullptr ? r[i] : l[i]));
        stage.process (mid.data(), a.data(), c.data(), n);
        for (int i = 0; i < n; ++i)
        {
            l[i] = l[i] + a[(size_t) i];
            if (r != nullptr) r[i] = r[i] + c[(size_t) i];
            context.layersDoubleL[(size_t) i] = a[(size_t) i];
            context.layersDoubleR[(size_t) i] = c[(size_t) i];
        }
    }
    Doubler stage;
};

// Space: reverb and delay fed from the mid, returns added to left and right, ducked
// by the vocal's activity from the Performance Map analyser.
class SpaceUnit final : public StageUnit
{
public:
    using StageUnit::StageUnit;
    void prepareUnit (double sr, int, int) override { stage.prepare (sr); }
    int unitLatency() const override { return 0; }
private:
    void resetStage() override { stage.reset(); }
    void applySettings() override { stage.setSettings (context.space); }
    void processStage (juce::AudioBuffer<float>& b) override
    {
        const int n = b.getNumSamples();
        float* l = b.getWritePointer (0);
        float* r = b.getNumChannels() > 1 ? b.getWritePointer (1) : nullptr;
        for (int i = 0; i < n; ++i)
        {
            const size_t k = (size_t) i;
            mid[k] = 0.5f * (l[i] + (r != nullptr ? r[i] : l[i]));
            side[k] = context.preLayersMid[k] + (mid[k] - context.postLayersMid[k]);   // delay input: before doubling
            if (context.layersExact && mid[k] == context.postLayersMid[k])          // reverb input as v0.1 formed it
                mid[k] = context.preLayersMid[k] + 0.5f * (context.layersDoubleL[k] + context.layersDoubleR[k]);
        }
        stage.process (mid.data(), side.data(), a.data(), c.data(), n, context.activity);
        for (int i = 0; i < n; ++i)
        {
            l[i] = l[i] + a[(size_t) i];
            if (r != nullptr) r[i] = r[i] + c[(size_t) i];
        }
    }
    SpaceProcessor stage;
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
