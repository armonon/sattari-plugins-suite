#include "PluginProcessor.h"
#include "DrumState.h"
#include "PluginEditor.h"
#include "StateReader.h"
#include "HostedPlugins.h"
#include <sattari_audio_core/SattariModule.h>
#include <sattari_audio_core/rack/SattariSlotRack.h>
#include <sattari_audio_core/rack/SattariRackMacros.h>
#include <sattari_audio_core/modules/CleanModule.h>
#include <sattari_audio_core/modules/EqModule.h>
#include <sattari_audio_core/modules/CompModule.h>
#include <sattari_audio_core/modules/HeatModule.h>
#include <sattari_audio_core/modules/EchoModule.h>
#include <sattari_audio_core/modules/SpaceModule.h>
#include <sattari_audio_core/modules/PulseModule.h>
#include <sattari_audio_core/modules/DeEssModule.h>
#include <sattari_audio_core/modules/ImageModule.h>
#include <sattari_audio_core/modules/GranulatorModule.h>
#include <sattari_audio_core/modules/RhythmGenieModule.h>
#include <sattari_audio_core/modules/DoubleModule.h>
#include <sattari_audio_core/modules/RiserModule.h>
#include <sattari_audio_core/modules/ShimmerModule.h>
#include <sattari_audio_core/modules/WarbleModule.h>
#include <sattari_audio_core/modules/WarpModule.h>
#include <sattari_audio_core/modules/VocoderModule.h>
#include <sattari_audio_core/modules/EightOhEightModule.h>
#include <sattari_audio_core/modules/GateModule.h>
#include <sattari_audio_core/modules/FaceModule.h>
#include <sattari_audio_core/modules/GlassChoirModule.h>
#include <sattari_audio_core/modules/ChopModule.h>
#include <sattari_audio_core/modules/TransientModule.h>
#include <sattari_audio_core/modules/MultibandModule.h>
#include <sattari_audio_core/modules/PeakModule.h>
#include <sattari_audio_core/SattariOnsetCurve.h>
#include <sattari_audio_core/SattariSliceTable.h>
#include <cmath>

namespace
{
using P = SattariModularProcessor;
using Module = sattari::dsp::SattariModule;
constexpr int maxSampleFrames = 1440000;
constexpr int maxMidiEvents = 4096;
constexpr int maxMidiReleases = 512;
using Values = std::array<float, P::allControls>;

using BinaryParameter = sattari::parameters::Bool;

std::unique_ptr<Module> makeModule (int type)
{
    using namespace sattari::dsp;
    switch (type)
    {
        case P::clean: return std::make_unique<CleanModule>();
        case P::eq: return std::make_unique<EqModule>();
        case P::comp: return std::make_unique<CompModule>();
        case P::heat: return std::make_unique<HeatModule>();
        case P::echo: return std::make_unique<EchoModule>();
        case P::space: return std::make_unique<SpaceModule>();
        case P::pulse: return std::make_unique<PulseModule>();
        case P::deess: return std::make_unique<DeEssModule>();
        case P::image: return std::make_unique<ImageModule>();
        case P::granulator: return std::make_unique<GranulatorModule>();
        case P::rhythm: return std::make_unique<RhythmGenieModule>();
        case P::doubleFx: return std::make_unique<DoubleModule>();
        case P::riser: return std::make_unique<RiserModule>();
        case P::shimmer: return std::make_unique<ShimmerModule>();
        case P::warble: return std::make_unique<WarbleModule>();
        case P::warp: return std::make_unique<WarpModule>();
        case P::vocoder: return std::make_unique<VocoderModule>();
        case P::bass808: return std::make_unique<EightOhEightModule>();
        case P::gate: return std::make_unique<GateModule>();
        case P::face: return std::make_unique<FaceModule>();
        case P::glassChoir: return std::make_unique<GlassChoirModule>();
        case P::chop: return std::make_unique<ChopModule>();
        case P::transient: return std::make_unique<TransientModule>();
        case P::multiband: return std::make_unique<MultibandModule>();
        case P::peakFx: return std::make_unique<PeakModule>();
        default: return {};
    }
}

std::array<const char*, P::controls> keys (int type)
{
    switch (type)
    {
        case P::clean: return { "amount", "sensitivity", "output" };
        case P::eq: return { "g1", "g2", "g3", "f1", "f2", "f3", "hpf", "lpf" };
        case P::comp: return { "threshold", "ratio", "attack", "release", "knee", "makeup", "mix", "scHpf" };
        case P::heat: return { "drive", "tone", "mix", "output", "model", "bias" };
        case P::echo: return { "timems", "feedback", "mix", "tone", "width", "sync", "div", "output" };
        case P::space: return { "size", "damp", "revmix", "delaymix", "feedback", "div", "width", "output" };
        case P::pulse: return { "depth", "rate", "shape", "smooth", "filter", "mix" };
        case P::deess: return { "freq", "threshold", "range", "mode", "output" };
        case P::image: return { "width", "widthLow", "widthMid", "widthHigh", "haas", "lowMono", "monoAudition", "lowMonoFreq" };
        case P::granulator: return { "A_grainSize", "A_density", "A_posBase", "A_spray", "A_tuneCoarse", "A_level", "A_grainPan", "A_unisonVoices" };
        case P::rhythm: return { "density", "swing", "velocity", "kitLevel", "kickTune", "snareTune", "style", "accent" };
        default: return {};
    }
}

// Private parameter state lets every instance reuse the original DSP, including
// modules that cache raw pointers. Only the audio thread writes these values.
class Unit final : public juce::AudioProcessor
{
public:
    explicit Unit (int type) : module (makeModule (type)), state (*this, nullptr, "UNIT", createLayout())
    {
        module->link (state, {});
        const auto primary = keys (type);
        std::array<juce::String, P::allControls> ids;
        for (int i = 0; i < P::controls; ++i) if (primary[(size_t) i]) ids[(size_t) i] = primary[(size_t) i];
        int next = type <= P::rhythm ? P::controls : 0;
        // Legacy quick controls keep their order; remaining effect controls append in DSP declaration order.
        for (auto* parameter : getParameters())
        {
            const auto id = dynamic_cast<juce::AudioProcessorParameterWithID*> (parameter)->paramID;
            // One Granulator source per Modular layer; keep B/capture controls in the legacy instrument.
            if (type == P::granulator && ! id.startsWith ("A_")) continue;
            // New instrument details append after the previously empty detail bank.
            if (P::isInstrument (type) && type <= P::rhythm) next = juce::jmax (next, P::previousControls);
            if (std::find (ids.begin(), ids.end(), id) == ids.end())
            { jassert (next < P::allControls); if (next < P::allControls) ids[(size_t) next++] = id; }
        }
        for (int i = 0; i < P::allControls; ++i)
            if (ids[(size_t) i].isNotEmpty())
            {
                auto* parameter = state.getParameter (ids[(size_t) i]);
                jassert (parameter != nullptr);
                if (parameter == nullptr) continue;
                params[(size_t) i] = parameter;
                raw[(size_t) i] = state.getRawParameterValue (ids[(size_t) i]);
                auto& info = metadata[(size_t) i];
                info.valid = true; info.name = parameter->getName (64); info.parameterId = ids[(size_t) i];
                info.range = parameter->getNormalisableRange();
                info.initial = parameter->getDefaultValue(); info.unit = parameter->getLabel();
                if (type == P::granulator && ids[(size_t) i] == "A_srcLoopMode") info.initial = 1.0f;
                if (auto* choice = dynamic_cast<juce::AudioParameterChoice*> (parameter)) info.choices = choice->choices;
                info.toggle = dynamic_cast<juce::AudioParameterBool*> (parameter) != nullptr;
                const juce::String key (ids[(size_t) i]);
                if (info.choices.isEmpty() && ! info.toggle)
                {
                    if ((type == P::bass808 || type == P::chop) && key == "output") { info.unit = "%"; info.displayScale = 100; }
                    else if (type == P::bass808 && key == "decay") info.unit = "s";
                    else if (key == "output" || key == "threshold" || key == "makeup" || key == "knee" || key == "range" || key == "A_level" || (type == P::heat && key == "drive")) info.unit = "dB";
                    else if (key == "timems" || key == "attack" || key == "release" || key == "A_grainSize") info.unit = "ms";
                    else if (key == "freq" || key == "hpf" || key == "lpf" || key == "scHpf" || key == "lowMonoFreq" || (type == P::eq && (key == "f1" || key == "f2" || key == "f3"))) info.unit = "Hz";
                    else if (key == "A_density") info.unit = "gr/s";
                    else if (key == "A_tuneCoarse") info.unit = "st";
                    else if (type == P::doubleFx && key == "timing") info.unit = "ms";
                    else if (type == P::doubleFx && key == "detune") info.unit = "ct";
                    else if ((juce::approximatelyEqual (info.range.start, 0.0f) && juce::approximatelyEqual (info.range.end, 1.0f)) || key.startsWith ("width") || key == "feedback")
                    { info.unit = "%"; info.displayScale = 100.0f; }
                }
                if (type == P::transient && (key == "attack" || key == "sustain")) { info.unit = "%"; info.displayScale = 100; }
                if (type == P::eq && i < 3) { info.name = i == 0 ? "Body" : i == 1 ? "Presence" : "Air"; info.unit = "dB"; }
            }
        if (type == P::granulator) state.getRawParameterValue ("A_srcLoopMode")->store (1.0f);
    }
    juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
    { Module::ParamList values; module->addParameters (values, {}); return { values.begin(), values.end() }; }
    void apply (const Values& values)
    {
        for (int i = 0; i < P::allControls; ++i)
            if (raw[(size_t) i] != nullptr)
                raw[(size_t) i]->store (params[(size_t) i]->convertFrom0to1 (juce::jlimit (0.0f, 1.0f, values[(size_t) i])), std::memory_order_relaxed);
        if (auto* rhythm = dynamic_cast<sattari::dsp::RhythmGenieModule*> (module.get()))
        {
            rhythm->setSequencerEnabled (drums.patternOn.load());
            const int density = juce::roundToInt (values[0] * 100), style = juce::roundToInt (raw[6]->load());
            const juce::SpinLock::ScopedTryLockType lock (drums.mutex);
            if (lock.isLocked() && drums.bindingsPending)
            { for (int l = 0; l < 8; ++l) rhythm->pads().clearPad (l);
              for (int l = 0; l < 8; ++l) { rhythm->pads().bindNote (l, drums.notes[(size_t) l]); rhythm->pads().bindKey (l, drums.keys[(size_t) l]); } drums.bindingsPending = false; }
            if (lock.isLocked() && drums.pending) { rhythm->editableGrid() = drums.grid; drums.pending = false; rhythmDensity = rhythmStyle = -1; }
            if (lock.isLocked() && ! drums.custom && (density != rhythmDensity || style != rhythmStyle))
            {
                using Style = sattari::dsp::GrooveStyle;
                static constexpr Style styles[] { Style::FourFloor, Style::BoomBap, Style::Trap, Style::House, Style::Breakbeat, Style::HalfTime };
                auto& grid = rhythm->editableGrid(); grid.setLanes (8); grid.setSteps (16);
                sattari::dsp::generate (grid, styles[juce::jlimit (0, 5, style)], (float) density / 100.0f, 0x53415452u);
                drums.grid = grid; rhythmDensity = density; rhythmStyle = style;
            }
        }
    }
    void prepareUnit (double sampleRate, int block, int channels) { module->prepare (sampleRate, block, channels); }
    int unitLatency() const { return module->latencySamples(); }
    bool stepped (int control) const { return metadata[(size_t) control].toggle || ! metadata[(size_t) control].choices.isEmpty(); }
    const juce::String getName() const override { return "Module state"; }
    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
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
    std::unique_ptr<Module> module;
    juce::AudioProcessorValueTreeState state;
    std::array<juce::RangedAudioParameter*, P::allControls> params {};
    std::array<std::atomic<float>*, P::allControls> raw {};
    std::array<P::ControlInfo, P::allControls> metadata;
    ModularDrumState drums;
    int rhythmDensity = -1, rhythmStyle = -1;
    std::atomic<bool> prepared { false };   // set on the message thread, read by the audio thread
};

using Delay = sattari::rack::LatencyDelay;

float sane (float value, float fallback = 0.0f) { return sattari::rack::finiteOr (value, fallback); }
}

struct SattariModularProcessor::Impl
{
    // Rack engine state per slot (smoothing, crossfade, latency alignment) is shared
    // with Vocal Engine; Modular adds its parameter bindings.
    struct Node : sattari::rack::SlotState<allControls>
    {
        std::atomic<float>* type = nullptr;
        std::atomic<float>* extendedType = nullptr;
        std::atomic<float>* bypass = nullptr;
        std::array<std::atomic<float>*, allControls> values {};
    };
    using Map = sattari::rack::MacroMapping;
    struct Frame
    {
        std::array<int, nodes> types {};
        std::array<bool, nodes> bypass {};
        std::array<Values, nodes> values {};
        float gain = 0, returnLevel = 0, wet = 1;
        bool protect = false;
        bool play = false;
        bool serial = false;
        std::array<std::array<float, 6>, sourceSlots> routing {};
    } current;
    std::array<std::array<std::atomic<float>*, 6>, sourceSlots> layerControls {};
    std::array<std::array<int, 3>, sourceSlots> previousRoute {};
    std::array<std::array<juce::SmoothedValue<float>, 2>, sourceSlots> layerGains;
    std::array<Node, nodes> slots;
    sattari::rack::UnitTable<Unit, nodes, typeCount> units;
    sattari::modular::HostedPlugins hosted;
    int sourceBudget = 0, returnBudget = 0;
    std::array<std::atomic<float>*, macros> macroValues {};
    std::array<std::array<Map, mappings>, macros> maps;
    std::atomic<float> *gain = nullptr, *returnLevel = nullptr, *bypass = nullptr, *workspace = nullptr, *protect = nullptr, *serial = nullptr;
    juce::AudioBuffer<float> raw, branch, dry, source;
    juce::MidiBuffer events, layerEvents, effectEvents;
    Delay branchDry, bypassDelay;
    juce::SmoothedValue<float> outputGain, sendGain, masterWet;
    int capacity = 0, channels = 2, budget = 0;
    double sampleRate = 48000.0, freePpq = 0.0;
    bool prepared = false;
    struct Note { int note = 60; float velocity = 0; bool on = false; };
    juce::AbstractFifo noteQueue { 128 };
    std::atomic<bool> panic { false };
    std::atomic<bool> resetRequested { false };
    sattari::rack::OutputGuard outputGuard;
    // A recall (preset, scene, A/B, undo) restarts every module. Mid-stream it is done under
    // a duck: the old rack keeps playing while the output fades out, the engine resets while
    // silent, and the output fades back in once the rack's latency has refilled.
    enum class Recall { idle, ducking, refilling };
    Recall recall = Recall::idle;
    int recallHold = 0;
    int droppedMidi = 0;
    std::array<Note, 128> notes;
    std::array<juce::ValueTree, sourceSlots> sampleStates;
    std::array<std::shared_ptr<const sattari::dsp::SourceSample>, sourceSlots> sources;
    std::array<juce::String, sourceSlots> sampleNames;
    std::array<std::shared_ptr<sattari::dsp::OnsetCurve>, sourceSlots> onsets;
    std::array<std::atomic<float>, sourceSlots> chopSensitivity {};
    std::shared_ptr<const sattari::dsp::SourceSample> factorySource;
    SattariModularProcessor& owner;

    explicit Impl (SattariModularProcessor& p) : owner (p)
    {
        for (int n = 0; n < nodes; ++n)
        {
            auto& slot = slots[(size_t) n];
            slot.type = p.parameters.getRawParameterValue (nodeId (n, "type"));
            slot.extendedType = p.parameters.getRawParameterValue (nodeId (n, "extendedType"));
            slot.bypass = p.parameters.getRawParameterValue (nodeId (n, "bypass"));
            for (int c = 0; c < allControls; ++c) slot.values[(size_t) c] = p.parameters.getRawParameterValue (controlId (n, c));
            for (int type = 1; type < typeCount; ++type)
                if (allowedType (n, type) && ! isHosted (type)) units.install (n, type, std::make_unique<Unit> (type));
        }
        for (int m = 0; m < macros; ++m)
        {
            macroValues[(size_t) m] = p.parameters.getRawParameterValue (macroId (m));
            for (int i = 0; i < mappings; ++i)
            {
                auto& map = maps[(size_t) m][(size_t) i];
                const auto suffix = juce::String (i + 1);
                map.target = p.parameters.getRawParameterValue (macroId (m, "target" + suffix));
                map.extendedTarget = p.parameters.getRawParameterValue (macroId (m, "extendedTarget" + suffix));
                map.low = p.parameters.getRawParameterValue (macroId (m, "low" + suffix));
                map.high = p.parameters.getRawParameterValue (macroId (m, "high" + suffix));
            }
        }
        gain = p.parameters.getRawParameterValue ("output"); returnLevel = p.parameters.getRawParameterValue ("return");
        bypass = p.parameters.getRawParameterValue ("bypass"); workspace = p.parameters.getRawParameterValue ("workspace");
        protect = p.parameters.getRawParameterValue ("protect");
        serial = p.parameters.getRawParameterValue ("serial");
        for (int l = 0; l < sourceSlots; ++l)
        {
            int i = 0;
            for (const auto* key : { "level", "pan", "keyLow", "keyHigh", "transpose", "velocity" })
                layerControls[(size_t) l][(size_t) i++] = p.parameters.getRawParameterValue (nodeId (effectSlots + l, key));
        }
        auto sample = std::make_shared<sattari::dsp::SourceSample>();
        sample->audio.setSize (1, 48000); sample->lengthSamples = 48000; sample->version = 1;
        const double hz = juce::MidiMessage::getMidiNoteInHertz (60);
        for (int i = 0; i < 48000; ++i)
        {
            double x = 0.0;
            for (int h = 1; h <= 12; ++h) x += std::sin (juce::MathConstants<double>::twoPi * hz * h * i / 48000.0) / (h * h);
            sample->audio.setSample (0, i, (float) (x * 0.25));
        }
        factorySource = sample;
        for (int l = 0; l < sourceSlots; ++l)
        { sampleNames[(size_t) l] = "Factory harmonic source"; previousRoute[(size_t) l].fill (-1); publishSource (l, factorySource); }
    }

    void publishSource (int layer, std::shared_ptr<const sattari::dsp::SourceSample> sourceData)
    {
        auto curve = sources[(size_t) layer] == sourceData ? onsets[(size_t) layer] : nullptr;
        for (int l = 0; ! curve && l < sourceSlots; ++l)
            if (l != layer && sources[(size_t) l] == sourceData) curve = onsets[(size_t) l];
        sources[(size_t) layer] = sourceData;
        auto* unit = units.get (effectSlots + layer, granulator);
        static_cast<sattari::dsp::GranulatorModule*> (unit->module.get())->setSource (
            sattari::dsp::GranulatorModule::Layer::A, sourceData);
        if (! curve)
        {
            curve = std::make_shared<sattari::dsp::OnsetCurve>();
            std::vector<float> mono ((size_t) sourceData->audio.getNumSamples(), 0.0f);
            for (int ch = 0; ch < sourceData->audio.getNumChannels(); ++ch)
                for (int s = 0; s < sourceData->audio.getNumSamples(); ++s)
                    mono[(size_t) s] += sourceData->audio.getSample (ch, s) / (float) sourceData->audio.getNumChannels();
            curve->analyze (mono.data(), (int) mono.size(), sourceData->sourceSampleRate);
        }
        onsets[(size_t) layer] = std::move (curve);
        publishChop (layer);
    }

    float chopTarget (int layer) const
    {
        float sensitivity = owner.value (controlId (effectSlots + layer, 0));
        for (int m = 0; m < macros; ++m) for (int i = 0; i < mappings; ++i)
            if (owner.mappingTarget (m, i) == (effectSlots + layer) * controls + 1)
            {
                const auto suffix = juce::String (i + 1); const float low = owner.value (macroId (m, "low" + suffix));
                sensitivity = juce::jlimit (0.0f, 1.0f, low + owner.value (macroId (m)) * (owner.value (macroId (m, "high" + suffix)) - low));
            }
        return sensitivity;
    }

    void publishChop (int layer)
    {
        const auto& data = sources[(size_t) layer];
        if (! data || ! onsets[(size_t) layer]) return;
        auto chopped = sattari::dsp::ChopModule::Source::Ptr (new sattari::dsp::ChopModule::Source());
        chopped->audio.makeCopyOf (data->audio); chopped->sr = data->sourceSampleRate;
        chopped->name = sampleNames[(size_t) layer];
        const float sensitivity = chopTarget (layer);
        sattari::dsp::SliceTable table; table.setMergeTolerance ((juce::int64) (chopped->sr * .01));
        table.applyDetection (onsets[(size_t) layer]->candidates (sensitivity), 0.0f);
        for (const auto& bounds : table.boundaries (chopped->audio.getNumSamples()))
            if (bounds.second > bounds.first && chopped->slices.size() < 92) chopped->slices.push_back (bounds);
        if (chopped->slices.empty()) chopped->slices.push_back ({ 0, chopped->audio.getNumSamples() });
        static_cast<sattari::dsp::ChopModule*> (units.get (effectSlots + layer, chop)->module.get())->setSource (chopped);
        chopSensitivity[(size_t) layer].store (sensitivity);
    }

    void prepareUnit (int node, int type)
    {
        units.prepare (node, type, sampleRate, capacity, channels);
    }

    Unit& drumUnit (int layer) { return *units.get (effectSlots + layer, rhythm); }
    void copySource (int from, int to)
    {
        auto& target = drumUnit (to); target.drums.load (drumUnit (from).drums.save(), static_cast<ModularDrumState::Engine&> (*target.module));
        publishSource (to, sources[(size_t) from]);
        // Source payloads remain immutable and shared by bounded undo entries.
        sampleStates[(size_t) to] = sampleStates[(size_t) from];
        sampleNames[(size_t) to] = sampleNames[(size_t) from];
    }

    void swapSources (int a, int b)
    {
        auto oldA = drumUnit (a).drums.save(), oldB = drumUnit (b).drums.save();
        for (int l : { a, b }) { auto& u = drumUnit (l); u.drums.load (l == a ? oldB : oldA, static_cast<ModularDrumState::Engine&> (*u.module)); }
        std::swap (sources[(size_t) a], sources[(size_t) b]); std::swap (sampleStates[(size_t) a], sampleStates[(size_t) b]); std::swap (sampleNames[(size_t) a], sampleNames[(size_t) b]);
        publishSource (a, sources[(size_t) a]); publishSource (b, sources[(size_t) b]);
    }

    bool readFrame (SattariModularProcessor& p)
    {
        Frame next;
        const bool consistent = p.editRevision.read ([&]
        {
        for (int n = 0; n < nodes; ++n)
        {
            auto& slot = slots[(size_t) n];
            const int extended = juce::roundToInt (sane (slot.extendedType->load()));
            const int type = extended > rhythm ? extended : juce::jlimit (0, (int) rhythm, juce::roundToInt (sane (slot.type->load())));
            next.types[(size_t) n] = allowedType (n, type) ? type : empty;
            next.bypass[(size_t) n] = slot.bypass->load() >= 0.5f;
            for (int c = 0; c < allControls; ++c) next.values[(size_t) n][(size_t) c] = juce::jlimit (0.0f, 1.0f, sane (slot.values[(size_t) c]->load()));
        }
        sattari::rack::applyMacros<macros, mappings, nodes, allControls> (next.values, macroValues, maps, controls);
        next.gain = juce::jlimit (-48.0f, 12.0f, sane (gain->load()));
        next.returnLevel = juce::jlimit (0.0f, 1.0f, sane (returnLevel->load()));
        next.wet = bypass->load() >= 0.5f ? 0.0f : 1.0f;
        next.protect = protect->load() >= .5f;
        next.serial = serial->load() >= .5f;
        next.play = SATTARI_MODULAR_SYNTH != 0 || workspace->load() >= 1.5f;
        for (int l = 0; l < sourceSlots; ++l) for (int c = 0; c < 6; ++c)
            next.routing[(size_t) l][(size_t) c] = sane (layerControls[(size_t) l][(size_t) c]->load());
        });
        if (! consistent) return false;
        current = next; return true;
    }

    void updateLatency (SattariModularProcessor& p)
    {
        int sourceLatency = 0, totalLatency = 0;
        const auto latency = [this] (int n)
        {
            const int type = current.types[(size_t) n];
            auto* unit = units.get (n, type);
            return isHosted (type) ? hosted.latency (n) : unit && unit->prepared ? unit->unitLatency() : 0;
        };
        if (current.play) for (int n = effectSlots; n < nodes; ++n) sourceLatency = juce::jmax (sourceLatency, latency (n));
        for (int n = 0; n < nodes; ++n)
        {
            const int latencyBudget = n < effectSlots ? juce::jmax (budget, latency (n)) : sourceLatency;
            slots[(size_t) n].setBudget (latencyBudget);
            if (n < effectSlots) totalLatency += latencyBudget;
        }
        totalLatency += sourceLatency; sourceBudget = sourceLatency;
        returnBudget = slots[6].budget + slots[7].budget;
        if (p.getLatencySamples() != totalLatency)
        { branchDry.reset(); bypassDelay.reset(); p.setLatencySamples (totalLatency); }
    }

    void processNode (int n, juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi,
                      const sattari::host::TransportSnapshot& transport)
    {
        auto& slot = slots[(size_t) n];
        const int type = current.types[(size_t) n];
        auto* unit = units.get (n, type);
        if (unit && ! unit->prepared) { owner.triggerAsyncUpdate(); unit = nullptr; }
        if (type == rhythm && unit && unit->drums.learning.load() >= 0)
        {
            const juce::SpinLock::ScopedTryLockType lock (unit->drums.mutex);
            const int lane = unit->drums.learning.load();
            if (lock.isLocked() && lane >= 0) for (const auto event : midi) if (event.getMessage().isNoteOn())
            { unit->drums.bind (lane, event.getMessage().getNoteNumber(), false); midi.clear(); break; }
        }
        slot.process (type, current.bypass[(size_t) n], current.values[(size_t) n], buffer, dry, n >= effectSlots,
            [&] (int previousType, int)
            {
                if (previousType > 0)
                {
                    if (auto* previous = units.get (n, previousType)) previous->module->reset();
                    else if (isHosted (previousType)) hosted.reset (n);
                }
                if (unit != nullptr) unit->module->reset();
                else if (isHosted (type)) hosted.reset (n);
            },
            [&] (int c) { return unit != nullptr && unit->stepped (c); },
            [&] (int runType, const Values& effective) -> sattari::rack::SlotRun
            {
                if (runType != type)
                {
                    // The replaced module fades out with its last settings before the swap.
                    if (auto* previous = units.get (n, runType); previous != nullptr && previous->prepared)
                    {
                        previous->module->setTransport (transport); previous->module->setSidechain (nullptr);
                        previous->module->process (buffer, midi);
                        return { previous->unitLatency(), true };
                    }
                    if (isHosted (runType)) { hosted.process (n, buffer, midi); return { hosted.latency (n), hosted.ready (n) }; }
                    if (n >= effectSlots) buffer.clear();
                    return { 0, false };
                }
                if (unit != nullptr)
                {
                    unit->apply (effective); unit->module->setTransport (transport); unit->module->setSidechain (nullptr);
                    unit->module->process (buffer, midi);
                    if (type == chop && std::abs (current.values[(size_t) n][0] - chopSensitivity[(size_t) (n - effectSlots)].load()) > .0001f)
                        owner.triggerAsyncUpdate();
                    return { unit->unitLatency(), true };
                }
                if (isHosted (type)) { hosted.process (n, buffer, midi); return { hosted.latency (n), hosted.ready (n) }; }
                if (n >= effectSlots) buffer.clear();
                return { 0, false };
            });
    }
};

struct SattariModularProcessor::History
{
    juce::ValueTree rack;
    std::array<std::shared_ptr<const sattari::dsp::SourceSample>, sourceSlots> sources;
    std::array<juce::ValueTree, sourceSlots> sampleStates;
    std::array<juce::String, sourceSlots> sampleNames;
};

juce::String SattariModularProcessor::nodeId (int node, const juce::String& suffix) { return "node" + juce::String (node + 1) + "." + suffix; }
juce::String SattariModularProcessor::controlId (int node, int control) { return nodeId (node, "control" + juce::String (control + 1)); }
juce::String SattariModularProcessor::macroId (int macro, const juce::String& suffix) { return "macro" + juce::String (macro + 1) + "." + suffix; }
juce::String SattariModularProcessor::typeName (int type)
{
    static const char* names[] = { "Empty", "Clean", "EQ", "Comp", "Heat", "Echo", "Space", "Pulse", "De-Ess", "Image", "Granulator", "Rhythm Genie", "Double", "Riser", "Shimmer", "Warble", "Warp", "Vocoder", "808", "External Effect", "External Instrument", "Gate", "Face", "Glass Choir", "Chop", "Transient", "Multiband", "Peak" };
    return names[juce::jlimit (0, typeCount - 1, type)];
}
bool SattariModularProcessor::allowedType (int node, int type)
{ return node >= 0 && node < nodes && type >= empty && type < typeCount && (type == empty || (node < effectSlots ? ! isInstrument (type) : isInstrument (type))); }
juce::StringArray SattariModularProcessor::availableTypes (int node)
{ juce::StringArray result; for (int t = 0; t < typeCount; ++t) if (allowedType (node, t)) result.add (typeName (t)); return result; }
juce::Array<int> SattariModularProcessor::collectionTypes (int collection)
{
    if (collection == 1) return { clean, gate, deess, eq, comp, heat, doubleFx, face, glassChoir, space };
    if (collection == 2) return { echo, heat, pulse, riser, shimmer, space, warble, warp, vocoder, bass808 };
    if (collection == 3) return { chop, granulator, rhythm };
    if (collection == 4) return { clean, eq, comp, gate, peakFx, multiband, image, transient };
    if (collection == 5) return { externalEffect, externalInstrument };
    juce::Array<int> all; for (int t = 1; t < typeCount; ++t) all.add (t); return all;
}
juce::String SattariModularProcessor::ControlInfo::text (float normalised) const
{
    const float actual = range.convertFrom0to1 (juce::jlimit (0.0f, 1.0f, normalised));
    if (! choices.isEmpty()) return choices[juce::jlimit (0, choices.size() - 1, juce::roundToInt (actual))];
    if (toggle) return actual >= 0.5f ? "On" : "Off";
    if (unit == "%") return juce::String (actual * displayScale, 1) + "%";
    return juce::String (actual, range.interval >= 1.0f ? 0 : range.interval >= 0.1f ? 1 : 2) + (unit.isEmpty() ? "" : " " + unit);
}

juce::AudioProcessorValueTreeState::ParameterLayout SattariModularProcessor::layout()
{
    Module::ParamList p;
    using F = juce::AudioParameterFloat; using I = juce::AudioParameterInt;
    for (int n = 0; n < previousNodes; ++n)
    {
        const auto label = (n < effectSlots ? "FX " : "Layer ") + juce::String (n < effectSlots ? n + 1 : n - effectSlots + 1);
        p.push_back (std::make_unique<I> (juce::ParameterID { nodeId (n, "type"), 1 }, label + " Module", 0, rhythm, 0));
        p.push_back (std::make_unique<BinaryParameter> (juce::ParameterID { nodeId (n, "bypass"), 1 }, label + " Bypass", false));
        for (int c = 0; c < controls; ++c)
            p.push_back (std::make_unique<F> (juce::ParameterID { controlId (n, c), 1 }, label + " Control " + juce::String (c + 1), juce::NormalisableRange<float> (0, 1), 0));
    }
    for (int m = 0; m < macros; ++m)
    {
        const auto label = "Macro " + juce::String (m + 1);
        p.push_back (std::make_unique<F> (juce::ParameterID { macroId (m), 1 }, label, juce::NormalisableRange<float> (0, 1), 0));
        for (int map = 0; map < mappings; ++map)
        {
            const auto suffix = juce::String (map + 1);
            p.push_back (std::make_unique<I> (juce::ParameterID { macroId (m, "target" + suffix), 1 }, label + " Target " + suffix, 0, previousNodes * controls, 0));
            for (const auto* key : { "low", "high" })
                p.push_back (std::make_unique<F> (juce::ParameterID { macroId (m, key + suffix), 1 }, label + " " + key + suffix, juce::NormalisableRange<float> (0, 1), juce::String (key) == "low" ? 0.0f : 1.0f));
        }
    }
    p.push_back (std::make_unique<F> (juce::ParameterID { "output", 1 }, "Output", juce::NormalisableRange<float> (-48, 12, 0.1f), -6));
    p.push_back (std::make_unique<F> (juce::ParameterID { "return", 1 }, "Ambience Return", juce::NormalisableRange<float> (0, 1, 0.001f), 0.18f));
    p.push_back (std::make_unique<BinaryParameter> (juce::ParameterID { "bypass", 1 }, "Master Bypass", false));
    p.push_back (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { "workspace", 1 }, "Workspace", juce::StringArray { "Mix", "Design", "Play" }, SATTARI_MODULAR_SYNTH ? 2 : 0));
    jassert ((int) p.size() == legacyParameterCount);
    // New controls append after the complete v1 layout, including its original normalized ranges.
    for (int n = 0; n < previousNodes; ++n)
    {
        p.push_back (std::make_unique<I> (juce::ParameterID { nodeId (n, "extendedType"), 1 }, "Node " + juce::String (n + 1) + " Extended Module", 0, 255, 0));
        for (int c = controls; c < previousControls; ++c)
            p.push_back (std::make_unique<F> (juce::ParameterID { controlId (n, c), 1 }, "Node " + juce::String (n + 1) + " Detail " + juce::String (c - controls + 1), juce::NormalisableRange<float> (0, 1), 0));
    }
    p.push_back (std::make_unique<BinaryParameter> (juce::ParameterID { "protect", 1 }, "Output Safety Clip", false));
    const auto addRouting = [&p] (int n)
    {
        const auto label = "Layer " + juce::String (n - effectSlots + 1) + " ";
        p.push_back (std::make_unique<F> (juce::ParameterID { nodeId (n, "level"), 1 }, label + "Level", juce::NormalisableRange<float> (-48, 12, .1f), 0));
        p.push_back (std::make_unique<F> (juce::ParameterID { nodeId (n, "pan"), 1 }, label + "Pan", juce::NormalisableRange<float> (-1, 1, .01f), 0));
        p.push_back (std::make_unique<I> (juce::ParameterID { nodeId (n, "keyLow"), 1 }, label + "Lowest MIDI Note", 0, 127, 0));
        p.push_back (std::make_unique<I> (juce::ParameterID { nodeId (n, "keyHigh"), 1 }, label + "Highest MIDI Note", 0, 127, 127));
        p.push_back (std::make_unique<I> (juce::ParameterID { nodeId (n, "transpose"), 1 }, label + "Transpose", -36, 36, 0));
        p.push_back (std::make_unique<F> (juce::ParameterID { nodeId (n, "velocity"), 1 }, label + "Velocity Curve", juce::NormalisableRange<float> (.25f, 4, .01f), 1));
    };
    for (int n = effectSlots; n < previousNodes; ++n) addRouting (n);
    jassert ((int) p.size() == previousParameterCount);
    for (int n = previousNodes; n < nodes; ++n)
    {
        const auto label = "Layer " + juce::String (n - effectSlots + 1);
        p.push_back (std::make_unique<I> (juce::ParameterID { nodeId (n, "type"), 1 }, label + " Module", 0, rhythm, 0));
        p.push_back (std::make_unique<BinaryParameter> (juce::ParameterID { nodeId (n, "bypass"), 1 }, label + " Bypass", false));
        p.push_back (std::make_unique<I> (juce::ParameterID { nodeId (n, "extendedType"), 1 }, label + " Extended Module", 0, 255, 0));
        for (int c = 0; c < allControls; ++c)
            p.push_back (std::make_unique<F> (juce::ParameterID { controlId (n, c), 1 }, label + " Control " + juce::String (c + 1), juce::NormalisableRange<float> (0, 1), 0));
        addRouting (n);
    }
    for (int n = 0; n < previousNodes; ++n) for (int c = previousControls; c < allControls; ++c)
        p.push_back (std::make_unique<F> (juce::ParameterID { controlId (n, c), 1 }, "Node " + juce::String (n + 1) + " Detail " + juce::String (c + 1), juce::NormalisableRange<float> (0, 1), 0));
    for (int m = 0; m < macros; ++m) for (int i = 0; i < mappings; ++i)
        p.push_back (std::make_unique<I> (juce::ParameterID { macroId (m, "extendedTarget" + juce::String (i + 1)), 1 }, "Macro " + juce::String (m + 1) + " Extended Target " + juce::String (i + 1), 0, nodes * controls, 0));
    p.push_back (std::make_unique<BinaryParameter> (juce::ParameterID { "serial", 1 }, "Eight Serial Effects", false));
    return { p.begin(), p.end() };
}

SattariModularProcessor::SattariModularProcessor()
    : AudioProcessor (SATTARI_MODULAR_SYNTH ? BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)
        : BusesProperties().withInput ("Input", juce::AudioChannelSet::stereo(), true).withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      parameters (*this, nullptr, "MODULAR_VALUES", layout()), impl (std::make_unique<Impl> (*this))
{ loadFactory (SATTARI_MODULAR_SYNTH ? 2 : 0); history.clear(); }
SattariModularProcessor::~SattariModularProcessor() { cancelPendingUpdate(); }
bool SattariModularProcessor::isBusesLayoutSupported (const BusesLayout& b) const
{
    const auto out = b.getMainOutputChannelSet();
    return (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo())
        && (SATTARI_MODULAR_SYNTH ? b.getMainInputChannelSet().isDisabled() : b.getMainInputChannelSet() == out);
}
void SattariModularProcessor::prepareToPlay (double sr, int block)
{
    auto& e = *impl; e.prepared = false;
    const juce::ScopedLock storage (storageLock);
    const juce::ScopedLock hostingLock (e.hosted.mutex);
    e.sampleRate = sr > 0 ? sr : 48000.0; e.capacity = juce::jmax (1, block); e.channels = getTotalNumOutputChannels(); e.budget = 0;
    // Only the modules the rack can reach without an edit are prepared here: the types in
    // the slots now and in the stored scenes and A/B sides. Any other type is prepared on
    // the message thread when it is selected (selectModule, restore, or the async update
    // that follows a host automation of a slot type). Preparing all ~300 slot/type pairs
    // used to cost ~60 MB per instance.
    e.units.markAllUnprepared();
    // The uniform effect budget is the largest latency among the standard effect types. It
    // depends only on the prepare arguments, so one temporary probe per type measures it.
    for (int t = 1; t <= bass808; ++t)
    {
        if (t == glassChoir || isHosted (t) || ! allowedType (0, t)) continue;
        Unit probe (t);
        probe.prepareUnit (e.sampleRate, e.capacity, e.channels);
        e.budget = juce::jmax (e.budget, probe.unitLatency());
    }
    for (int n = 0; n < nodes; ++n) e.prepareUnit (n, nodeType (n));
    for (const auto* bank : { &scenes.slots[0], &scenes.slots[1], &scenes.slots[2], &comparisons.slots[0], &comparisons.slots[1] })
        if (bank->isValid()) prepareTypesIn (bank->getChildWithName (parameters.state.getType()));
    for (auto* b : { &e.raw, &e.branch, &e.dry, &e.source }) b->setSize (e.channels, e.capacity);
    for (auto& slot : e.slots) slot.prepare (e.sampleRate, e.channels, juce::jmax (e.budget, sattari::modular::HostedPlugins::maximumLatency));
    const int maximumNodeLatency = juce::jmax (e.budget, sattari::modular::HostedPlugins::maximumLatency);
    e.branchDry.prepare (e.channels, 2 * maximumNodeLatency); e.bypassDelay.prepare (e.channels, (effectSlots + 1) * maximumNodeLatency);
    e.hosted.prepare (e.sampleRate, e.capacity, e.channels);
    for (auto& slot : e.slots) slot.budget = e.budget; e.sourceBudget = 0; e.returnBudget = 2 * e.budget;
    e.events.ensureSize (131072); e.layerEvents.ensureSize (131072); e.effectEvents.ensureSize (131072);
    e.outputGain.reset (e.sampleRate, 0.02); e.sendGain.reset (e.sampleRate, 0.02); e.masterWet.reset (e.sampleRate, 0.01);
    e.readFrame (*this); e.outputGain.setCurrentAndTargetValue (juce::Decibels::decibelsToGain (e.current.gain));
    e.sendGain.setCurrentAndTargetValue (e.current.returnLevel); e.masterWet.setCurrentAndTargetValue (e.current.wet);
    for (int layer = 0; layer < sourceSlots; ++layer)
        for (int ch = 0; ch < 2; ++ch)
        {
            const auto& route = e.current.routing[(size_t) layer];
            const float balance = e.channels == 1 ? 1.0f : ch == 0 ? 1 - juce::jmax (0.0f, route[1]) : 1 + juce::jmin (0.0f, route[1]);
            auto& gain = e.layerGains[(size_t) layer][(size_t) ch];
            gain.reset (e.sampleRate, .02); gain.setCurrentAndTargetValue (.7f * juce::Decibels::decibelsToGain (route[0]) * balance);
        }
    e.updateLatency (*this);
    e.outputGuard.prepare (e.sampleRate, e.channels);
    reset(); e.resetRequested.store (false); e.prepared = true;
}
void SattariModularProcessor::releaseResources() { impl->prepared = false; impl->hosted.release(); }
void SattariModularProcessor::reset()
{
    const juce::ScopedLock hostingLock (impl->hosted.mutex);
    resetEngine();
    auto& e = *impl;
    int a, as, c, cs; e.noteQueue.prepareToRead (e.noteQueue.getNumReady(), a, as, c, cs);
    e.noteQueue.finishedRead (as + cs); e.panic.store (false);
    e.outputGuard.reset(); e.recall = Impl::Recall::idle; e.recallHold = 0;
}
void SattariModularProcessor::resetEngine (bool editRecall)
{
    auto& e = *impl;
    for (int n = 0; n < nodes; ++n)
    {
        auto& slot = e.slots[(size_t) n];
        if (slot.lastType > 0)
        {
            if (auto* unit = e.units.get (n, slot.lastType)) unit->module->reset();
            else if (isHosted (slot.lastType)) e.hosted.reset (n);
        }
        slot.reset();
    }
    // An edit recall (done while the output is ducked) keeps the free-running transport.
    e.branchDry.reset(); e.bypassDelay.reset();
    if (! editRecall) e.freePpq = 0;
    clipped.store (false); cpu.store (0);
    for (auto& v : rms) v.store (0); for (auto& v : peak) v.store (0);
}
void SattariModularProcessor::processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer& midi) { process (b, midi, false); }
void SattariModularProcessor::processBlockBypassed (juce::AudioBuffer<float>& b, juce::MidiBuffer& midi) { process (b, midi, true); }
void SattariModularProcessor::process (juce::AudioBuffer<float>& b, juce::MidiBuffer& midi, bool hostBypass)
{
    juce::ScopedNoDenormals noDenormals;
    auto& e = *impl;
    const juce::ScopedTryLock hostingLock (e.hosted.mutex);
    // An edit holds the engine (a module is being prepared): fade the last output out over
    // a few milliseconds instead of cutting to silence. The next block fades back in.
    if (! hostingLock.isLocked()) { if (e.prepared && b.getNumChannels() == e.channels) e.outputGuard.dropout (b); else b.clear(); midi.clear(); return; }
    const auto startTicks = juce::Time::getHighResolutionTicks();
    if (! e.prepared || b.getNumChannels() != e.channels) { b.clear(); midi.clear(); return; }
    e.hosted.setNonRealtime (isNonRealtime());
    // A frame read during an edit keeps the previous frame: the rack carries on with the
    // settings it had until the edit completes.
    const auto previousFrame = e.current;
    e.readFrame (*this);
    if (e.resetRequested.load())
    {
        if (e.recall == Impl::Recall::idle && e.outputGuard.producing()) { e.outputGuard.duck(); e.recall = Impl::Recall::ducking; }
        if (e.recall == Impl::Recall::ducking && ! e.outputGuard.ducked())
            e.current = previousFrame;   // the old rack plays on while the output fades out
        else
        {
            e.resetRequested.store (false);
            resetEngine (true);
            if (e.recall != Impl::Recall::idle) { e.recall = Impl::Recall::refilling; e.recallHold = -1; }
        }
    }
    e.updateLatency (*this);
    const int total = b.getNumSamples();
    if (e.recall == Impl::Recall::refilling && e.recallHold < 0) e.recallHold = getLatencySamples() + e.capacity;
    auto transport = sattari::host::read (*this);
    if (! std::isfinite (transport.bpm)) { transport.bpm = 120; transport.hasHostBpm = false; }
    if (! std::isfinite (transport.ppqPosition)) transport.hasPpq = false;
    if (! transport.hasPpq) transport.ppqPosition = e.freePpq;
    e.outputGain.setTargetValue (juce::Decibels::decibelsToGain (e.current.gain));
    const bool branchActive = (e.current.types[6] != empty && ! e.current.bypass[6]) || (e.current.types[7] != empty && ! e.current.bypass[7]);
    e.sendGain.setTargetValue (branchActive ? e.current.returnLevel : 0.0f);
    e.masterWet.setTargetValue (hostBypass ? 0.0f : e.current.wet);
    double sum[2] {}; float maximum[2] {};
    for (int offset = 0; offset < total; offset += e.capacity)
    {
        const int count = juce::jmin (e.capacity, total - offset);
        e.hosted.setPosition (getPlayHead(), offset, transport.bpm, transport.ppqPosition, transport.isPlaying);
        juce::AudioBuffer<float> main (b.getArrayOfWritePointers(), e.channels, offset, count);
        juce::AudioBuffer<float> dryInput (e.raw.getArrayOfWritePointers(), e.channels, count);
        juce::AudioBuffer<float> branch (e.branch.getArrayOfWritePointers(), e.channels, count);
        for (int ch = 0; ch < e.channels; ++ch)
        {
            if (SATTARI_MODULAR_SYNTH) main.clear (ch, 0, count);
            for (int s = 0; s < count; ++s) main.setSample (ch, s, sane (main.getSample (ch, s)));
            dryInput.copyFrom (ch, 0, main, ch, 0, count);
        }
        e.bypassDelay.process (dryInput, getLatencySamples());
        // Bounded admission: past the limit only note-offs get through (up to a reserve), so
        // an overflow drops events instead of stranding voices or silencing all 16 channels.
        e.events.clear();
        e.droppedMidi += sattari::rack::admitMidi (midi, e.events, offset, count, maxMidiEvents, maxMidiReleases);
        if (offset == 0)
        {
            int a, as, c, cs; e.noteQueue.prepareToRead (e.noteQueue.getNumReady(), a, as, c, cs);
            for (int i = 0; i < as + cs; ++i)
            {
                const auto& note = e.notes[(size_t) (i < as ? a + i : c + i - as)];
                e.events.addEvent (note.on ? juce::MidiMessage::noteOn (1, note.note, note.velocity) : juce::MidiMessage::noteOff (1, note.note), 0);
            }
            e.noteQueue.finishedRead (as + cs);
            if (e.panic.exchange (false))
            {
                e.events.clear();
                for (int channel = 1; channel <= 16; ++channel) e.events.addEvent (juce::MidiMessage::allNotesOff (channel), 0);
            }
        }
        if (e.current.play)
        {
            main.clear();
            for (int layer = 0; layer < sourceSlots; ++layer)
            {
                juce::AudioBuffer<float> source (e.source.getArrayOfWritePointers(), e.channels, count); source.clear();
                e.layerEvents.clear();
                const auto& route = e.current.routing[(size_t) layer];
                const std::array<int, 3> mapping { (int) route[2], (int) route[3], (int) route[4] };
                if (mapping != e.previousRoute[(size_t) layer])
                {
                    for (int channel = 1; channel <= 16; ++channel) e.layerEvents.addEvent (juce::MidiMessage::allNotesOff (channel), 0);
                    e.previousRoute[(size_t) layer] = mapping;
                }
                for (const auto event : e.events)
                {
                    auto message = event.getMessage();
                    if (message.isNoteOnOrOff())
                    {
                        const int note = message.getNoteNumber(), shifted = note + mapping[2];
                        if (note < mapping[0] || note > mapping[1] || shifted < 0 || shifted > 127) continue;
                        message.setNoteNumber (shifted);
                        if (message.isNoteOn() && std::abs (route[5] - 1) > .0001f)
                            message.setVelocity (std::pow (message.getFloatVelocity(), juce::jlimit (.25f, 4.0f, route[5])));
                    }
                    e.layerEvents.addEvent (message, event.samplePosition);
                }
                e.processNode (effectSlots + layer, source, e.layerEvents, transport);
                const float gain = .7f * juce::Decibels::decibelsToGain (route[0]);
                for (int ch = 0; ch < e.channels; ++ch)
                {
                    const float balance = e.channels == 1 ? 1.0f : ch == 0 ? 1 - juce::jmax (0.0f, route[1]) : 1 + juce::jmin (0.0f, route[1]);
                    auto& smoother = e.layerGains[(size_t) layer][(size_t) ch];
                    smoother.setTargetValue (gain * balance);
                    for (int s = 0; s < count; ++s) main.addSample (ch, s, source.getSample (ch, s) * smoother.getNextValue());
                }
            }
        }
        else
            for (int n = effectSlots; n < nodes; ++n)
            {
                auto& slot = e.slots[(size_t) n];
                if (slot.lastType > 0)
                {
                    if (auto* unit = e.units.get (n, slot.lastType)) unit->module->reset();
                    else if (isHosted (slot.lastType)) e.hosted.reset (n);
                    slot.lastType = -1;
                }
            }
        // A module may consume MIDI; each effect receives its own bounded copy.
        const auto effect = [&] (int n, juce::AudioBuffer<float>& audio)
        {
            e.effectEvents.clear(); e.effectEvents.addEvents (e.events, 0, count, 0);
            e.processNode (n, audio, e.effectEvents, transport);
        };
        for (int n = 0; n < mainSlots; ++n) effect (n, main);
        for (int ch = 0; ch < e.channels; ++ch) branch.copyFrom (ch, 0, main, ch, 0, count);
        for (int n = mainSlots; n < effectSlots; ++n) effect (n, branch);
        e.branchDry.process (main, e.returnBudget);
        for (int s = 0; s < count; ++s)
        {
            const float gainValue = e.outputGain.getNextValue(), send = e.sendGain.getNextValue(), wet = e.masterWet.getNextValue();
            for (int ch = 0; ch < e.channels; ++ch)
            {
                float processed = (e.current.serial ? branch.getSample (ch, s) : main.getSample (ch, s) + send * branch.getSample (ch, s)) * gainValue;
                if (e.current.protect) processed = juce::jlimit (-0.98f, 0.98f, processed);
                const float input = dryInput.getSample (ch, s);
                const float out = sane (input + wet * (processed - input));
                main.setSample (ch, s, out); sum[ch] += (double) out * out; maximum[ch] = juce::jmax (maximum[ch], std::abs (out));
            }
        }
        if (transport.isPlaying || ! transport.hasPpq) transport.ppqPosition += count / e.sampleRate * transport.bpm / 60.0;
    }
    e.freePpq += total / e.sampleRate * transport.bpm / 60.0;
    for (int ch = 0; ch < 2; ++ch)
    {
        const int sourceCh = juce::jmin (ch, e.channels - 1);
        rms[(size_t) ch].store (total > 0 ? (float) std::sqrt (sum[sourceCh] / total) : 0.0f);
        peak[(size_t) ch].store (maximum[sourceCh]); if (maximum[sourceCh] >= 1.0f) clipped.store (true);
    }
    if (e.recall == Impl::Recall::refilling)
    {
        e.recallHold -= total;
        if (e.recallHold <= 0) { e.outputGuard.unduck(); e.recall = Impl::Recall::idle; }
    }
    e.outputGuard.output (b);
    if (total > 0)
    {
        const double fraction = juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - startTicks) / (total / e.sampleRate);
        cpu.store ((float) fraction); cpuMeter.record (fraction);
    }
    midi.clear();
}

int SattariModularProcessor::nodeType (int node) const
{
    if (node < 0 || node >= nodes) return empty;
    const int extended = juce::roundToInt (value (nodeId (node, "extendedType")));
    const int type = extended > rhythm ? extended : juce::jlimit (0, (int) rhythm, juce::roundToInt (value (nodeId (node, "type"))));
    return allowedType (node, type) ? type : empty;
}
SattariModularProcessor::ControlInfo SattariModularProcessor::info (int type, int control) const
{
    if (type <= empty || type >= typeCount || control < 0 || control >= allControls) return {};
    const auto* unit = impl->units.get (isInstrument (type) ? effectSlots : 0, type);
    return unit ? unit->metadata[(size_t) control] : ControlInfo {};
}
float SattariModularProcessor::value (const juce::String& id) const
{ if (auto* p = parameters.getRawParameterValue (id)) return sane (p->load()); return 0; }
void SattariModularProcessor::set (const juce::String& id, float actual, bool gesture)
{
    if (auto* p = parameters.getParameter (id))
    {
        if (gesture) p->beginChangeGesture();
        p->setValueNotifyingHost (p->convertTo0to1 (sane (actual)));
        if (gesture) p->endChangeGesture();
    }
}
void SattariModularProcessor::selectModuleInternal (int node, int type)
{
    if (! allowedType (node, type)) return;
    if (! isHosted (type)) impl->hosted.clear (node);
    set (nodeId (node, "type"), (float) (type <= rhythm ? type : empty));
    set (nodeId (node, "extendedType"), (float) (type > rhythm ? type : empty)); set (nodeId (node, "bypass"), 0);
    for (int c = 0; c < allControls; ++c) set (controlId (node, c), info (type, c).initial);
    if (impl->prepared)
    {
        const juce::ScopedLock engineLock (impl->hosted.mutex);
        impl->prepareUnit (node, type);
    }
    for (int m = 0; m < macros; ++m)
        for (int i = 0; i < mappings; ++i)
        {
            const int target = mappingTarget (m, i) - 1;
            if (target >= 0 && target / controls == node) setMappingTarget (m, i, 0);
        }
}
void SattariModularProcessor::selectModule (int node, int type)
{
    if (node < 0 || node >= nodes || type < 0 || type >= typeCount || ! allowedType (node, type)) return;
    const juce::ScopedLock lock (storageLock); captureUndo(); editRevision.begin();
    selectModuleInternal (node, type); editRevision.end(); ++uiRevision;
}
bool SattariModularProcessor::duplicateModule (int node)
{
    if (node < 0 || node >= nodes || nodeType (node) == empty) return false;
    const bool serial = value ("serial") >= .5f;
    const int first = node < effectSlots && serial ? 0 : node < mainSlots ? 0 : node < effectSlots ? mainSlots : effectSlots;
    const int end = node < effectSlots && serial ? effectSlots : node < mainSlots ? mainSlots : node < effectSlots ? effectSlots : nodes;
    for (int dest = first; dest < end; ++dest)
        if (nodeType (dest) == empty)
        {
            const juce::ScopedLock lock (storageLock); captureUndo(); editRevision.begin();
            selectModuleInternal (dest, nodeType (node)); set (nodeId (dest, "bypass"), value (nodeId (node, "bypass")));
            if (isHosted (nodeType (node))) impl->hosted.copy (node, dest);
            for (int c = 0; c < allControls; ++c)
            {
                float copied = value (controlId (node, c));
                for (int m = 0; m < macros; ++m) for (int i = 0; i < mappings; ++i)
                {
                    const auto suffix = juce::String (i + 1);
                    if (c >= controls || mappingTarget (m, i) != node * controls + c + 1) continue;
                    const float low = value (macroId (m, "low" + suffix));
                    copied = low + value (macroId (m)) * (value (macroId (m, "high" + suffix)) - low);
                }
                set (controlId (dest, c), copied);
            }
            if (node >= effectSlots)
            {
                impl->copySource (node - effectSlots, dest - effectSlots);
                for (const auto* key : { "level", "pan", "keyLow", "keyHigh", "transpose", "velocity" }) set (nodeId (dest, key), value (nodeId (node, key)));
            }
            editRevision.end(); ++uiRevision; return true;
        }
    return false;
}
void SattariModularProcessor::moveModule (int node, int direction)
{
    if (node < 0 || node >= nodes || (direction != -1 && direction != 1)) return;
    const int other = node + direction;
    if (other < 0 || other >= nodes || (value ("serial") < .5f && (node < mainSlots) != (other < mainSlots)) || (node < effectSlots) != (other < effectSlots)) return;
    const juce::ScopedLock lock (storageLock); captureUndo(); editRevision.begin();
    juce::StringArray moved { "type", "extendedType", "bypass" };
    if (node >= effectSlots) moved.addArray ({ "level", "pan", "keyLow", "keyHigh", "transpose", "velocity" });
    for (int c = 0; c < allControls; ++c) moved.add ("control" + juce::String (c + 1));
    for (const auto& suffix : moved)
    {
        const auto a = nodeId (node, suffix), b = nodeId (other, suffix); const float old = value (a);
        set (a, value (b)); set (b, old);
    }
    for (int m = 0; m < macros; ++m)
        for (int i = 0; i < mappings; ++i)
        {
            const int target = mappingTarget (m, i) - 1;
            if (target >= 0 && (target / controls == node || target / controls == other))
                setMappingTarget (m, i, (target / controls == node ? other : node) * controls + target % controls + 1);
        }
    if (node >= effectSlots) impl->swapSources (node - effectSlots, other - effectSlots);
    impl->hosted.swap (node, other);
    editRevision.end(); ++uiRevision;
}
void SattariModularProcessor::clearRack()
{
    const juce::ScopedLock lock (storageLock); captureUndo(); editRevision.begin();
    for (int n = 0; n < nodes; ++n) selectModuleInternal (n, empty);
    resetLayerRouting(); set ("protect", 0); set ("serial", 0);
    set ("return", 0); set ("output", 0); set ("bypass", 0); name = "Empty Rack";
    editRevision.end(); ++uiRevision;
}
void SattariModularProcessor::resetLayerRouting()
{
    for (int n = effectSlots; n < nodes; ++n)
        for (const auto* key : { "level", "pan", "keyLow", "keyHigh", "transpose", "velocity" })
        {
            const auto id = nodeId (n, key); auto* parameter = parameters.getParameter (id);
            set (id, parameter->convertFrom0to1 (parameter->getDefaultValue()));
        }
}
const juce::String SattariModularProcessor::getProgramName (int p)
{ return juce::StringArray { "Studio Vocal", "Motion & Air", "Glass Keys", "Empty Rack", "Vocal / Natural Double", "Create / Tape Slap", "Create / Ambient Wash", "Vocal / Dry Lead", "Vocal / Dialogue Focus", "Vocal / Ensemble", "Vocal / Character Double", "Instruments / Four Layers", "Instruments / Chop", "Mix / Bus Glue" }[juce::jlimit (0, 13, p)]; }
void SattariModularProcessor::setCurrentProgram (int p) { loadFactory (p); }
void SattariModularProcessor::loadFactory (int program)
{
    program = juce::jlimit (0, getNumPrograms() - 1, program);
    const juce::ScopedLock lock (storageLock); captureUndo(); editRevision.begin();
    for (int n = 0; n < nodes; ++n) selectModuleInternal (n, empty);
    resetLayerRouting(); set ("protect", 0); set ("serial", 0);
    for (int m = 0; m < macros; ++m)
    {
        set (macroId (m), 0);
        for (int i = 0; i < mappings; ++i)
        {
            const auto suffix = juce::String (i + 1);
            setMappingTarget (m, i, 0);
            set (macroId (m, "low" + suffix), 0); set (macroId (m, "high" + suffix), 1);
        }
    }
    for (int layer = 0; layer < sourceSlots; ++layer)
    {
        impl->publishSource (layer, impl->factorySource); impl->sampleStates[(size_t) layer] = {};
        impl->sampleNames[(size_t) layer] = "Factory harmonic source";
        auto& u = impl->drumUnit (layer); u.drums.load ({}, static_cast<ModularDrumState::Engine&> (*u.module));
    }
    set ("workspace", (float) (program < 3 ? program : SATTARI_MODULAR_SYNTH ? 2 : 0));
    set ("bypass", 0); set ("output", -6); set ("return", program == 3 ? 0 : 0.16f);
    if (program != 3)
    {
        const std::array<int, 4> types = program == 0 ? std::array<int, 4> { clean, eq, comp, heat }
            : program == 1 ? std::array<int, 4> { heat, pulse, eq, empty } : std::array<int, 4> { eq, comp, heat, empty };
        for (int n = 0; n < 4; ++n) selectModuleInternal (n, types[(size_t) n]);
        selectModuleInternal (6, echo); selectModuleInternal (7, space);
        set (controlId (6, 2), 1); set (controlId (7, 2), 1); set (controlId (7, 3), 0);
        if (program == 2 || SATTARI_MODULAR_SYNTH) selectModuleInternal (8, granulator);
        int heatSlot = program == 0 ? 3 : program == 1 ? 0 : 2;
        set (macroId (0, "target1"), (float) (heatSlot * controls + 1));
        set (macroId (0, "low1"), 0); set (macroId (0, "high1"), 0.5f); set (macroId (0), 0.25f);
        set (macroId (1, "target1"), (float) (7 * controls + 1));
        set (macroId (1, "low1"), 0.1f); set (macroId (1, "high1"), 0.95f); set (macroId (1), 0.4f);
        set (macroId (2, "target1"), (float) (6 * controls + 2));
        set (macroId (2, "low1"), 0.05f); set (macroId (2, "high1"), 0.7f); set (macroId (2), 0.2f);
    }
    if (program >= 4)
    {
        for (int n = 0; n < effectSlots; ++n) selectModuleInternal (n, empty);
        set ("workspace", SATTARI_MODULAR_SYNTH ? 2.0f : program == 4 ? 0.0f : 1.0f); set ("return", 0);
        if (program == 4) { selectModuleInternal (0, deess); selectModuleInternal (1, doubleFx); }
        if (program == 5) { selectModuleInternal (0, warble); selectModuleInternal (1, echo); set (controlId (1, 0), info (echo, 0).range.convertTo0to1 (120)); set (controlId (1, 2), .28f); set (controlId (1, 5), 0); }
        if (program == 6) { selectModuleInternal (0, space); selectModuleInternal (1, shimmer); selectModuleInternal (2, echo); set (controlId (0, 2), .4f); set (controlId (2, 2), .25f); }
    }
    if (program >= 7)
    {
        for (int n = 0; n < nodes; ++n) selectModuleInternal (n, empty);
        const auto chain = [this] (std::initializer_list<int> types)
        { int n = 0; for (int type : types) selectModuleInternal (n++, type); };
        if (program == 7) chain ({ clean, deess, eq, comp, heat });
        if (program == 8) chain ({ clean, gate, deess, eq, comp });
        if (program == 9) chain ({ deess, glassChoir });
        if (program == 10) chain ({ face, doubleFx });
        if (program == 11)
        {
            set ("workspace", 2); chain ({ eq, comp });
            for (int l = 0; l < sourceSlots; ++l)
            {
                selectModuleInternal (effectSlots + l, l == 1 ? chop : granulator);
                set (nodeId (effectSlots + l, "level"), -9);
                set (nodeId (effectSlots + l, "pan"), l < 2 ? -.25f : .25f);
                set (nodeId (effectSlots + l, "keyLow"), l < 2 ? 0 : 60);
                set (nodeId (effectSlots + l, "keyHigh"), l < 2 ? 59 : 127);
            }
        }
        if (program == 12) { set ("workspace", 2); selectModuleInternal (effectSlots, chop); }
        if (program == 13) chain ({ eq, comp, multiband, peakFx });
        if (program != 11 && program != 12 && SATTARI_MODULAR_SYNTH) selectModuleInternal (effectSlots, granulator);
    }
    currentProgram.store (program); name = getProgramName (program); scenes.index = comparisons.index = 0;
    impl->resetRequested.store (true);
    editRevision.end();
    scenes.fill ([this] { return snapshot(); }); comparisons.fill ([this] { return snapshot(); });
    ++uiRevision;
}
juce::ValueTree SattariModularProcessor::snapshot()
{
    juce::ValueTree tree ("RACK"); tree.setProperty ("name", name, nullptr); tree.addChild (parameters.copyState(), -1, nullptr);
    auto hosted = impl->hosted.capture(); if (hosted.getNumChildren() > 0) tree.addChild (hosted, -1, nullptr);
    juce::ValueTree drums ("DRUMS");
    for (int l = 0; l < sourceSlots; ++l) { auto& d = impl->drumUnit (l).drums; drums.addChild (d.save(), -1, nullptr); }
    tree.addChild (drums, -1, nullptr);
    return tree;
}
void SattariModularProcessor::restore (const juce::ValueTree& tree)
{
    const auto values = tree.getChildWithName ("MODULAR_VALUES"); if (! values.isValid()) return;
    if (impl->prepared) { const juce::ScopedLock engineLock (impl->hosted.mutex); prepareTypesIn (values); }
    editRevision.begin(); parameters.replaceState (values.createCopy()); name = tree.getProperty ("name", "User Rack").toString();
    impl->hosted.restore (tree.getChildWithName ("HOSTED"));
    for (int l = 0; l < sourceSlots; ++l) { auto& u = impl->drumUnit (l); u.drums.load (tree.getChildWithName ("DRUMS").getChild (l), static_cast<ModularDrumState::Engine&> (*u.module)); }
    triggerAsyncUpdate();
    impl->resetRequested.store (true); editRevision.end(); ++uiRevision;
}
SattariModularProcessor::History SattariModularProcessor::historySnapshot()
{
    juce::ValueTree result ("HISTORY"); result.addChild (snapshot(), -1, nullptr);
    result.setProperty ("scene", scenes.index, nullptr); result.setProperty ("ab", comparisons.index, nullptr);
    result.setProperty ("program", currentProgram.load(), nullptr);
    juce::ValueTree sceneStates ("SCENES"), abStates ("COMPARISONS");
    for (const auto& s : scenes.slots) if (s.isValid()) sceneStates.addChild (s.createCopy(), -1, nullptr);
    for (const auto& s : comparisons.slots) if (s.isValid()) abStates.addChild (s.createCopy(), -1, nullptr);
    result.addChild (sceneStates, -1, nullptr); result.addChild (abStates, -1, nullptr);
    return { result, impl->sources, impl->sampleStates, impl->sampleNames };
}
void SattariModularProcessor::restoreHistory (const History& entry)
{
    const auto& tree = entry.rack;
    for (int layer = 0; layer < sourceSlots; ++layer) impl->publishSource (layer, entry.sources[(size_t) layer]);
    impl->sampleStates = entry.sampleStates; impl->sampleNames = entry.sampleNames;
    restore (tree.getChildWithName ("RACK")); scenes.index = (int) tree["scene"]; comparisons.index = (int) tree["ab"];
    currentProgram.store ((int) tree["program"]);
    for (int i = 0; i < 3; ++i) { auto s = tree.getChildWithName ("SCENES").getChild (i); scenes.slots[(size_t) i] = s.isValid() ? s.createCopy() : snapshot(); }
    for (int i = 0; i < 2; ++i) { auto s = tree.getChildWithName ("COMPARISONS").getChild (i); comparisons.slots[(size_t) i] = s.isValid() ? s.createCopy() : snapshot(); }
}
void SattariModularProcessor::captureUndo()
{ const juce::ScopedLock lock (storageLock); history.capture (historySnapshot()); }
bool SattariModularProcessor::canUndo() const { const juce::ScopedLock lock (storageLock); return history.canUndo(); }
bool SattariModularProcessor::canRedo() const { const juce::ScopedLock lock (storageLock); return history.canRedo(); }
void SattariModularProcessor::undo()
{ const juce::ScopedLock lock (storageLock); history.undo ([this] { return historySnapshot(); }, [this] (const History& s) { restoreHistory (s); }); }
void SattariModularProcessor::redo()
{ const juce::ScopedLock lock (storageLock); history.redo ([this] { return historySnapshot(); }, [this] (const History& s) { restoreHistory (s); }); }
void SattariModularProcessor::selectScene (int index)
{ const juce::ScopedLock lock (storageLock); scenes.select (index, [this] { captureUndo(); }, [this] { return snapshot(); }, [this] (const juce::ValueTree& s) { restore (s); }); }
void SattariModularProcessor::selectAB (int index)
{ const juce::ScopedLock lock (storageLock); comparisons.select (index, [this] { captureUndo(); }, [this] { return snapshot(); }, [this] (const juce::ValueTree& s) { restore (s); }); }
void SattariModularProcessor::copyAB() { const juce::ScopedLock lock (storageLock); captureUndo(); comparisons.slots[(size_t) (1 - comparisons.index)] = snapshot(); }
bool SattariModularProcessor::isMapped (int n, int c) const
{
    if (c < 0 || c >= controls) return false;
    for (int m = 0; m < macros; ++m) for (int i = 0; i < mappings; ++i)
        if (mappingTarget (m, i) == n * controls + c + 1) return true;
    return false;
}
int SattariModularProcessor::mappingTarget (int m, int i) const
{
    const auto suffix = juce::String (i + 1);
    const int extended = (int) value (macroId (m, "extendedTarget" + suffix));
    return extended > 0 ? extended : (int) value (macroId (m, "target" + suffix));
}
void SattariModularProcessor::setMappingTarget (int m, int i, int target)
{
    const auto suffix = juce::String (i + 1); target = juce::jlimit (0, nodes * controls, target);
    set (macroId (m, "target" + suffix), (float) (target <= previousNodes * controls ? target : 0));
    set (macroId (m, "extendedTarget" + suffix), (float) (target > previousNodes * controls ? target : 0));
}
float SattariModularProcessor::effectiveValue (int n, int c) const { return impl->slots[(size_t) n].effective[(size_t) c].load(); }
juce::String SattariModularProcessor::presetName() const { const juce::ScopedLock lock (storageLock); return name; }
juce::String SattariModularProcessor::lastError() const { const juce::ScopedLock lock (storageLock); return error; }
juce::String SattariModularProcessor::sampleName (int layer) const { const juce::ScopedLock lock (storageLock); return impl->sampleNames[(size_t) juce::jlimit (0, sourceSlots - 1, layer)]; }

juce::Result SattariModularProcessor::loadSample (int layer, const juce::File& file)
{
    if (layer < 0 || layer >= sourceSlots) return juce::Result::fail ("Invalid instrument layer");
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (! reader || reader->lengthInSamples < 32 || reader->lengthInSamples > maxSampleFrames
        || ! std::isfinite (reader->sampleRate) || reader->sampleRate < 8000 || reader->sampleRate > 192000
        || reader->numChannels < 1 || reader->numChannels > 2) return juce::Result::fail ("Choose a mono/stereo audio file up to 1,440,000 samples, 8-192 kHz.");
    auto source = std::make_shared<sattari::dsp::SourceSample>(); const int length = (int) reader->lengthInSamples;
    source->audio.setSize ((int) juce::jlimit (1u, 2u, reader->numChannels), length);
    if (! reader->read (&source->audio, 0, length, 0, true, source->audio.getNumChannels() > 1)) return juce::Result::fail ("Could not decode the audio file.");
    source->sourceSampleRate = reader->sampleRate; source->lengthSamples = length; source->version = 1;
    juce::MemoryOutputStream pcm;
    for (int ch = 0; ch < source->audio.getNumChannels(); ++ch)
        for (int s = 0; s < length; ++s)
        {
            const float sample = juce::jlimit (-4.0f, 4.0f, sane (source->audio.getSample (ch, s)));
            source->audio.setSample (ch, s, sample); pcm.writeFloat (sample);
        }
    juce::ValueTree sampleState ("SAMPLE"); sampleState.setProperty ("layer", layer, nullptr); sampleState.setProperty ("name", file.getFileName(), nullptr);
    sampleState.setProperty ("rate", reader->sampleRate, nullptr); sampleState.setProperty ("channels", source->audio.getNumChannels(), nullptr);
    sampleState.setProperty ("length", length, nullptr); sampleState.setProperty ("pcm", juce::var (pcm.getMemoryBlock()), nullptr);
    const juce::ScopedLock lock (storageLock); impl->publishSource (layer, source);
    impl->sampleStates[(size_t) layer] = sampleState; impl->sampleNames[(size_t) layer] = file.getFileName(); ++uiRevision;
    history.clear();
    return juce::Result::ok();
}
void SattariModularProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    const juce::ScopedLock lock (storageLock);
    juce::ValueTree state ("SATTARI_MODULAR"); state.setProperty ("version", 5, nullptr);
    state.setProperty ("scene", scenes.index, nullptr); state.setProperty ("ab", comparisons.index, nullptr);
    state.setProperty ("program", currentProgram.load(), nullptr);
    state.addChild (snapshot(), -1, nullptr);
    juce::ValueTree sceneStates ("SCENES"), abStates ("COMPARISONS");
    for (int i = 0; i < 3; ++i) sceneStates.addChild ((i == scenes.index ? snapshot() : scenes.slots[(size_t) i].createCopy()), -1, nullptr);
    for (int i = 0; i < 2; ++i) abStates.addChild ((i == comparisons.index ? snapshot() : comparisons.slots[(size_t) i].createCopy()), -1, nullptr);
    state.addChild (sceneStates, -1, nullptr); state.addChild (abStates, -1, nullptr);
    for (int layer = 0; layer < sourceSlots; ++layer)
        if (const auto& sample = impl->sampleStates[(size_t) layer]; sample.isValid())
        {
            auto serialized = sample.createCopy(); serialized.setProperty ("layer", layer, nullptr);
            state.addChild (serialized, -1, nullptr);
        }
    juce::MemoryOutputStream out (dest, false); state.writeToStream (out);
}
void SattariModularProcessor::setStateInformation (const void* data, int size)
{
    const auto result = restoreState (data, size);
    const juce::ScopedLock lock (storageLock); error = result.getErrorMessage();
}
juce::Result SattariModularProcessor::restoreState (const void* data, int size)
{
    if (data == nullptr || size <= 0 || size > sattari::modular::HostedPlugins::maximumStateBytes) return juce::Result::fail ("Invalid preset size.");
    const auto state = sattari::modular::StateReader::read (data, (size_t) size);
    if (! state.hasType ("SATTARI_MODULAR") || ! state["version"].isInt() || (int) state["version"] < 1 || (int) state["version"] > 5) return juce::Result::fail ("Not a compatible Modular preset.");
    const bool legacy = (int) state["version"] == 1;
    const auto integerInRange = [] (const juce::var& v, int low, int high)
    { return v.isInt() && (int) v >= low && (int) v <= high; };
    if (! integerInRange (state["scene"], 0, 2) || ! integerInRange (state["ab"], 0, 1)
        || ! integerInRange (state["program"], 0, legacy ? 3 : (int) state["version"] < 4 ? 6 : getNumPrograms() - 1)) return juce::Result::fail ("Invalid preset selection.");
    int racks = 0, sceneGroups = 0, comparisonGroups = 0;
    for (const auto child : state)
    {
        if (child.hasType ("RACK")) ++racks;
        else if (child.hasType ("SCENES")) ++sceneGroups;
        else if (child.hasType ("COMPARISONS")) ++comparisonGroups;
        else if (! child.hasType ("SAMPLE")) return juce::Result::fail ("Unknown preset section.");
    }
    if (racks != 1 || sceneGroups != 1 || comparisonGroups != 1) return juce::Result::fail ("Duplicate or missing preset section.");
    const auto validRack = [this, legacy, version = (int) state["version"]] (const juce::ValueTree& rack)
    {
        const auto values = rack.getChildWithName ("MODULAR_VALUES");
        const auto hosted = rack.getChildWithName ("HOSTED");
        const auto drums = rack.getChildWithName ("DRUMS");
        if (version >= 5 && drums.getNumChildren() != sourceSlots) return false;
        if (drums.isValid()) { if (version < 5 || drums.getNumChildren() != sourceSlots) return false; for (auto d : drums) if (! ModularDrumState::valid (d)) return false; }
        if (! rack.hasType ("RACK") || rack.getNumChildren() != 1 + (hosted.isValid() ? 1 : 0) + (drums.isValid() ? 1 : 0) || ! rack["name"].isString()
            || (hosted.isValid() && version < 3) || ! sattari::modular::HostedPlugins::validState (hosted)
            || ! values.isValid() || values.getNumChildren() != (legacy ? legacyParameterCount : version < 4 ? previousParameterCount : getParameters().size())) return false;
        juce::StringArray seen;
        for (auto child : values)
        {
            const auto id = child["id"].toString(); auto* parameter = parameters.getParameter (id);
            const auto rawValue = child["value"];
            const float v = (float) rawValue;
            if (! child.hasType ("PARAM") || child.getNumChildren() != 0 || ! (rawValue.isDouble() || rawValue.isInt() || rawValue.isInt64() || rawValue.isBool())
                || parameter == nullptr || parameter->getParameterIndex() >= (legacy ? legacyParameterCount : version < 4 ? previousParameterCount : getParameters().size()) || seen.contains (id) || ! std::isfinite (v)) return false;
            const auto& range = parameter->getNormalisableRange();
            if (v < range.start || v > range.end || std::abs (v - range.snapToLegalValue (v)) > 0.0001f) return false;
            seen.add (id);
        }
        if (version < 4)
        {
            auto migrated = values;
            for (int i = legacy ? legacyParameterCount : previousParameterCount; i < getParameters().size(); ++i)
            {
                auto* parameter = dynamic_cast<juce::RangedAudioParameter*> (getParameters()[i]);
                float initial = parameter->convertFrom0to1 (parameter->getDefaultValue());
                for (int n = 0; n < nodes; ++n) for (int c = controls; c < allControls; ++c)
                    if (parameter->paramID == controlId (n, c))
                    {
                        const int extended = (int) migrated.getChildWithProperty ("id", nodeId (n, "extendedType"))["value"];
                        const int type = extended > rhythm ? extended : (int) migrated.getChildWithProperty ("id", nodeId (n, "type"))["value"];
                        initial = info (type, c).initial;
                    }
                juce::ValueTree child ("PARAM"); child.setProperty ("id", parameter->paramID, nullptr); child.setProperty ("value", initial, nullptr); migrated.addChild (child, -1, nullptr);
            }
        }
        if (version < 5)
        {
            juce::ValueTree migratedDrums ("DRUMS"); ModularDrumState defaults;
            for (int l = 0; l < sourceSlots; ++l) migratedDrums.addChild (defaults.save(), -1, nullptr);
            auto migratedRack = rack; migratedRack.addChild (migratedDrums, -1, nullptr);
        }
        return true;
    };
    if (! validRack (state.getChildWithName ("RACK"))) return juce::Result::fail ("Invalid rack parameters.");
    for (const auto* group : { "SCENES", "COMPARISONS" })
    {
        const auto children = state.getChildWithName (group);
        if (children.getNumChildren() != (juce::String (group) == "SCENES" ? 3 : 2)) return juce::Result::fail ("Incomplete scene or A/B state.");
        for (const auto& rack : children) if (! validRack (rack)) return juce::Result::fail ("Invalid scene or A/B parameters.");
    }
    std::array<std::shared_ptr<const sattari::dsp::SourceSample>, sourceSlots> sources; sources.fill (impl->factorySource);
    std::array<juce::ValueTree, sourceSlots> sampleStates;
    for (auto child : state)
        if (child.hasType ("SAMPLE"))
        {
            const int layer = child["layer"], length = child["length"], channels = child["channels"]; const double sr = child["rate"];
            const auto bytes = child.getProperty ("pcm"); const auto* pcm = bytes.getBinaryData();
            if (! integerInRange (child["layer"], 0, sourceSlots - 1) || ! integerInRange (child["length"], 32, maxSampleFrames)
                || ! integerInRange (child["channels"], 1, 2) || ! child["name"].isString() || child.getNumChildren() != 0
                || ! std::isfinite (sr) || sr < 8000 || sr > 192000 || pcm == nullptr || pcm->getSize() != (size_t) length * (size_t) channels * sizeof (float)
                || sampleStates[(size_t) layer].isValid()) return juce::Result::fail ("Invalid embedded source sample.");
            auto sample = std::make_shared<sattari::dsp::SourceSample>(); sample->audio.setSize (channels, length);
            sample->sourceSampleRate = sr; sample->lengthSamples = length; sample->version = 1;
            juce::MemoryInputStream input (*pcm, false);
            for (int ch = 0; ch < channels; ++ch) for (int s = 0; s < length; ++s)
            {
                const float value = input.readFloat();
                if (! std::isfinite (value) || std::abs (value) > 4.0f) return juce::Result::fail ("Invalid embedded audio data.");
                sample->audio.setSample (ch, s, value);
            }
            sources[(size_t) layer] = sample; sampleStates[(size_t) layer] = child.createCopy();
        }
    const juce::ScopedLock lock (storageLock);
    for (int l = 0; l < sourceSlots; ++l)
    {
        impl->publishSource (l, sources[(size_t) l]); impl->sampleStates[(size_t) l] = sampleStates[(size_t) l];
        impl->sampleNames[(size_t) l] = sampleStates[(size_t) l].isValid() ? sampleStates[(size_t) l]["name"].toString() : "Factory harmonic source";
    }
    restore (state.getChildWithName ("RACK")); scenes.index = juce::jlimit (0, 2, (int) state["scene"]); comparisons.index = juce::jlimit (0, 1, (int) state["ab"]);
    currentProgram.store (juce::jlimit (0, getNumPrograms() - 1, (int) state["program"]));
    history.clear();
    for (int i = 0; i < 3; ++i) { const auto s = state.getChildWithName ("SCENES").getChild (i); scenes.slots[(size_t) i] = s.isValid() ? s.createCopy() : snapshot(); }
    for (int i = 0; i < 2; ++i) { const auto s = state.getChildWithName ("COMPARISONS").getChild (i); comparisons.slots[(size_t) i] = s.isValid() ? s.createCopy() : snapshot(); }
    ++uiRevision; return juce::Result::ok();
}
juce::Result SattariModularProcessor::savePreset (const juce::File& file)
{
    juce::MemoryBlock bytes; getStateInformation (bytes);
    if (bytes.getSize() > sattari::modular::HostedPlugins::maximumStateBytes
        || ! sattari::modular::StateReader::read (bytes.getData(), bytes.getSize()).isValid())
        return juce::Result::fail ("Hosted plugin state exceeds the preset size limits; the previous file was left intact.");
    juce::TemporaryFile temporary (file, juce::TemporaryFile::useHiddenFile);
    {
        juce::FileOutputStream output (temporary.getFile());
        if (! output.openedOk() || ! output.write (bytes.getData(), bytes.getSize())) return juce::Result::fail ("Could not write preset. The previous file was left intact.");
        output.flush();
        if (output.getStatus().failed()) return juce::Result::fail ("Could not flush preset. The previous file was left intact.");
    }
    if (! temporary.overwriteTargetFileWithTemporary()) return juce::Result::fail ("Could not replace preset. Check folder permissions.");
    return juce::Result::ok();
}
juce::Result SattariModularProcessor::loadPreset (const juce::File& file)
{
    juce::MemoryBlock bytes;
    if (file.getSize() > sattari::modular::HostedPlugins::maximumStateBytes || ! file.loadFileAsData (bytes)) return juce::Result::fail ("Could not read preset.");
    // Disk loads are explicit session changes; invalid files leave the rack intact.
    return restoreState (bytes.getData(), (int) bytes.getSize());
}
juce::Result SattariModularProcessor::importLegacyPreset (const juce::File& file)
{
    if (SATTARI_MODULAR_SYNTH) return juce::Result::fail ("Import effect chains into Modular FX. Instrument preset migration is not yet supported.");
    if (! file.existsAsFile() || file.getSize() <= 0 || file.getSize() > 2 * 1024 * 1024)
        return juce::Result::fail ("Invalid legacy preset size.");
    juce::FileInputStream input (file); juce::MemoryBlock bytes;
    if (! input.openedOk()) return juce::Result::fail ("Could not open legacy preset.");
    input.readIntoMemoryBlock (bytes, 2 * 1024 * 1024 + 1);
    if (input.getStatus().failed() || bytes.getSize() > 2 * 1024 * 1024 || ! juce::CharPointer_UTF8::isValidString (static_cast<const char*> (bytes.getData()), (int) bytes.getSize()))
        return juce::Result::fail ("Invalid legacy preset encoding or size.");
    const auto text = juce::String::fromUTF8 (static_cast<const char*> (bytes.getData()), (int) bytes.getSize());
    int depth = 0; bool quoted = false, escaped = false, started = false;
    for (auto character : text)
    {
        if (quoted) { if (escaped) escaped = false; else if (character == '\\') escaped = true; else if (character == '"') quoted = false; }
        else
        {
            if (depth == 0)
            {
                if (juce::CharacterFunctions::isWhitespace (character)) continue;
                if (started || character != '{') return juce::Result::fail ("Invalid legacy preset document.");
                started = true;
            }
            if (character == '"') quoted = true;
            else if (character == '{' || character == '[') { if (++depth > 8) return juce::Result::fail ("Legacy preset nesting limit exceeded."); }
            else if (character == '}' || character == ']') --depth;
        }
    }
    if (! started || quoted || depth != 0 || std::memchr (bytes.getData(), 0, bytes.getSize()) != nullptr)
        return juce::Result::fail ("Incomplete legacy preset document.");
    const auto document = juce::JSON::parse (text);
    const auto schema = document.getProperty ("schemaVersion", {});
    const auto product = document.getProperty ("product", {}).toString();
    auto* values = document.getProperty ("parameters", {}).getDynamicObject();
    if (! document.isObject() || ! schema.isInt() || (int) schema != 1 || values == nullptr || (product != "vocal" && product != "create"))
        return juce::Result::fail ("Choose a Vocal or Create .sattaripreset file. DAW session state cannot be converted here.");
    for (const auto& entry : values->getProperties())
        if (! (entry.value.isInt() || entry.value.isInt64() || entry.value.isDouble()) || ! std::isfinite ((double) entry.value))
            return juce::Result::fail ("Legacy preset contains an invalid parameter value.");
    const auto read = [values] (const juce::String& id, double fallback = 0.0)
    { return values->hasProperty (id) ? (double) values->getProperty (id) : fallback; };
    for (int m = 1; m <= 4; ++m)
        if (read ("mod" + juce::String (m) + ".target") > 0 && std::abs (read ("mod" + juce::String (m) + ".depth")) > 0)
            return juce::Result::fail ("This preset uses legacy modulation. Keep it in the original rack until modulation migration is available.");
    const std::array<int, 11> roster = product == "vocal"
        ? std::array<int, 11> { empty, deess, doubleFx, face, glassChoir, clean, gate, eq, comp, heat, space }
        : std::array<int, 11> { empty, echo, heat, pulse, riser, shimmer, space, warble, warp, vocoder, bass808 };
    std::array<int, effectSlots> types {};
    std::array<bool, effectSlots> bypasses {};
    std::vector<std::pair<juce::String, float>> writes;
    juce::Array<int> active;
    for (int n = 0; n < effectSlots; ++n)
    {
        const auto slot = "slot" + juce::String (n + 1);
        const double selected = read (slot, -1), bypassed = read (slot + "bypass");
        if (selected < 0 || selected >= (double) roster.size() || std::abs (selected - std::floor (selected)) > 0 || bypassed < 0 || bypassed > 1 || std::abs (bypassed - std::floor (bypassed)) > 0)
            return juce::Result::fail ("Legacy preset has invalid or incomplete chain routing.");
        const int type = roster[(size_t) (int) selected]; types[(size_t) n] = type;
        // The old rack skipped subsequent active occurrences of a module type.
        bypasses[(size_t) n] = bypassed > .5 || active.contains (type);
        if (type != empty && ! bypasses[(size_t) n]) active.add (type);
        if (type == empty) continue;
        const auto module = makeModule (type);
        for (int c = 0; c < allControls; ++c)
        {
            const auto meta = info (type, c); if (! meta.valid) continue;
            const auto id = juce::String (module->moduleId()) + "." + meta.parameterId;
            const auto legacyId = values->hasProperty (id) ? id : meta.parameterId.startsWithChar ('h') && type == glassChoir ? meta.parameterId : id;
            if (! values->hasProperty (legacyId)) continue;
            const float actual = (float) read (legacyId);
            if (! std::isfinite (actual) || actual < meta.range.start || actual > meta.range.end || std::abs (actual - meta.range.snapToLegalValue (actual)) > .0001f)
                return juce::Result::fail ("Legacy parameter is outside its supported range: " + legacyId);
            writes.emplace_back (controlId (n, c), meta.range.convertTo0to1 (actual));
        }
    }
    const juce::ScopedLock lock (storageLock); captureUndo(); editRevision.begin();
    for (int n = 0; n < nodes; ++n) selectModuleInternal (n, n < effectSlots ? types[(size_t) n] : empty);
    resetLayerRouting(); set ("workspace", 0); set ("output", 0); set ("return", 0); set ("protect", 0); set ("bypass", 0); set ("serial", 1);
    for (int n = 0; n < effectSlots; ++n) set (nodeId (n, "bypass"), bypasses[(size_t) n] ? 1.0f : 0.0f);
    for (const auto& write : writes) set (write.first, write.second);
    name = product + " / " + file.getFileNameWithoutExtension(); scenes.index = comparisons.index = 0; currentProgram.store (3);
    impl->resetRequested.store (true); editRevision.end();
    scenes.fill ([this] { return snapshot(); }); comparisons.fill ([this] { return snapshot(); });
    ++uiRevision; return juce::Result::ok();
}
void SattariModularProcessor::allNotesOff() { impl->panic.store (true); }
// Prepares the module types a stored parameter tree would put in each slot (caller holds the engine lock).
void SattariModularProcessor::prepareTypesIn (const juce::ValueTree& values)
{
    if (! values.isValid()) return;
    const auto stored = [&values] (const juce::String& id) -> float
    {
        const auto child = values.getChildWithProperty ("id", id);
        return child.isValid() ? (float) child.getProperty ("value", 0.0f) : 0.0f;
    };
    for (int n = 0; n < nodes; ++n)
    {
        const int extended = juce::roundToInt (stored (nodeId (n, "extendedType")));
        const int type = extended > rhythm ? extended : juce::jlimit (0, (int) rhythm, juce::roundToInt (stored (nodeId (n, "type"))));
        if (allowedType (n, type) && type > empty) impl->prepareUnit (n, type);
    }
}
int SattariModularProcessor::preparedUnitCount() const { return impl->units.preparedCount(); }
void SattariModularProcessor::queueNote (int note, float velocity, bool on)
{
    int a, as, b, bs; impl->noteQueue.prepareToWrite (1, a, as, b, bs);
    if (as > 0) { impl->notes[(size_t) a] = { juce::jlimit (0, 127, note), juce::jlimit (0.0f, 1.0f, velocity), on }; impl->noteQueue.finishedWrite (1); }
    else impl->panic.store (true);
}
juce::AudioProcessorEditor* SattariModularProcessor::createEditor() { return new SattariModularEditor (*this); }
double SattariModularProcessor::getTailLengthSeconds() const { return 30.0 + impl->hosted.tail(); }
juce::Array<juce::PluginDescription> SattariModularProcessor::scanHostedPlugin (const juce::File& file, bool instrument, juce::String& failure)
{ return impl->hosted.scan (file, instrument, failure); }
juce::Result SattariModularProcessor::loadHostedPlugin (int node, const juce::PluginDescription& description)
{
    if (node < 0 || node >= nodes) return juce::Result::fail ("Invalid plugin slot.");
    const juce::ScopedLock lock (storageLock); captureUndo();
    auto result = impl->hosted.load (node, description);
    if (result.wasOk()) { editRevision.begin(); selectModuleInternal (node, node < effectSlots ? externalEffect : externalInstrument); editRevision.end(); ++uiRevision; }
    return result;
}
juce::String SattariModularProcessor::hostedStatus (int node) const { return impl->hosted.status (node); }
std::shared_ptr<juce::AudioPluginInstance> SattariModularProcessor::hostedInstance (int node) const { return impl->hosted.instance (node); }
void SattariModularProcessor::serviceHostedChanges() { impl->hosted.flush(); }
void SattariModularProcessor::handleAsyncUpdate()
{
    const juce::ScopedLock lock (storageLock);
    const juce::ScopedLock engineLock (impl->hosted.mutex);
    if (! impl->prepared) return;
    for (int n = 0; n < nodes; ++n)
    {
        const int type = nodeType (n); impl->prepareUnit (n, type);
        if (type == chop && std::abs (impl->chopTarget (n - effectSlots) - impl->chopSensitivity[(size_t) (n - effectSlots)].load()) > .0001f)
            impl->publishChop (n - effectSlots);
    }
}
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new SattariModularProcessor(); }

int SattariModularProcessor::controlFor (int type, const juce::String& id) const
{
    for (int c = 0; c < allControls; ++c) if (info (type, c).parameterId == id) return c;
    return -1;
}
SattariModularProcessor::DrumCell SattariModularProcessor::drumCell (int layer, int lane, int step) const
{
    if (! juce::isPositiveAndBelow (layer, sourceSlots)) return {};
    auto& d = impl->drumUnit (layer).drums; const juce::SpinLock::ScopedLockType lock (d.mutex);
    return { d.grid.on (lane, step), d.grid.velocity (lane, step), d.grid.probability (lane, step) };
}
void SattariModularProcessor::setDrumCell (int layer, int lane, int step, DrumCell cell)
{
    if (! juce::isPositiveAndBelow (layer, sourceSlots) || ! juce::isPositiveAndBelow (lane, 8) || ! juce::isPositiveAndBelow (step, 16)
        || ! std::isfinite (cell.velocity) || ! std::isfinite (cell.probability)) return;
    const juce::ScopedLock storage (storageLock); captureUndo();
    auto& d = impl->drumUnit (layer).drums; const juce::SpinLock::ScopedLockType lock (d.mutex);
    d.grid.set (lane, step, cell.on, cell.velocity, cell.probability); d.custom = d.pending = true; ++uiRevision;
}
void SattariModularProcessor::generateDrums (int layer, bool clear)
{
    if (! juce::isPositiveAndBelow (layer, sourceSlots)) return;
    const juce::ScopedLock storage (storageLock); captureUndo();
    auto& d = impl->drumUnit (layer).drums; const juce::SpinLock::ScopedLockType lock (d.mutex);
    if (clear) d.grid.clear();
    else
    {
        using Style = sattari::dsp::GrooveStyle;
        static constexpr Style styles[] { Style::FourFloor, Style::BoomBap, Style::Trap, Style::House, Style::Breakbeat, Style::HalfTime };
        const int node = effectSlots + layer, style = juce::jlimit (0, 5, juce::roundToInt (value (controlId (node, 6)) * 5));
        sattari::dsp::generate (d.grid, styles[style], value (controlId (node, 0)), (uint32_t) juce::Random::getSystemRandom().nextInt());
    }
    d.custom = d.pending = true; ++uiRevision;
}
void SattariModularProcessor::hitDrum (int layer, int lane, float velocity)
{
    if (juce::isPositiveAndBelow (layer, sourceSlots) && juce::isPositiveAndBelow (lane, 8))
        static_cast<ModularDrumState::Engine&> (*impl->drumUnit (layer).module).pushLiveLane (lane, velocity);
}
int SattariModularProcessor::drumStep (int layer) const
{
    return juce::isPositiveAndBelow (layer, sourceSlots) ? static_cast<ModularDrumState::Engine&> (*impl->drumUnit (layer).module).currentStep() : -1;
}
juce::String SattariModularProcessor::drumSampleName (int layer, int lane) const
{
    const juce::ScopedLock lock (storageLock);
    if (! juce::isPositiveAndBelow (layer, sourceSlots) || ! juce::isPositiveAndBelow (lane, 8)) return {};
    auto s = impl->drumUnit (layer).drums.samples[(size_t) lane]; return s ? s->name : juce::String();
}
juce::Result SattariModularProcessor::loadDrumSample (int layer, int lane, const juce::File& file)
{
    if (! juce::isPositiveAndBelow (layer, sourceSlots) || ! juce::isPositiveAndBelow (lane, 8)) return juce::Result::fail ("Invalid drum pad.");
    juce::AudioFormatManager formats; formats.registerBasicFormats(); std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (! reader || reader->lengthInSamples < 2 || reader->lengthInSamples > 576000 || reader->numChannels < 1 || reader->numChannels > 2
        || ! std::isfinite (reader->sampleRate) || reader->sampleRate < 8000 || reader->sampleRate > 192000)
        return juce::Result::fail ("Choose a mono/stereo drum sample up to 576,000 frames at 8–192 kHz.");
    auto sample = ModularDrumState::Engine::SampleSlot::Ptr (new ModularDrumState::Engine::SampleSlot());
    sample->name = file.getFileName(); sample->sourceSr = reader->sampleRate; sample->data.setSize ((int) reader->numChannels, (int) reader->lengthInSamples);
    if (! reader->read (&sample->data, 0, sample->data.getNumSamples(), 0, true, true)) return juce::Result::fail ("Could not read drum sample.");
    for (int c = 0; c < sample->data.getNumChannels(); ++c) for (int i = 0; i < sample->data.getNumSamples(); ++i)
        if (! std::isfinite (sample->data.getSample (c, i)) || std::abs (sample->data.getSample (c, i)) > 4) return juce::Result::fail ("Invalid sample audio.");
    const juce::ScopedLock lock (storageLock); captureUndo(); auto& u = impl->drumUnit (layer);
    u.drums.setSample (lane, sample, static_cast<ModularDrumState::Engine&> (*u.module)); ++uiRevision; return juce::Result::ok();
}
void SattariModularProcessor::clearDrumSample (int layer, int lane)
{
    if (! juce::isPositiveAndBelow (layer, sourceSlots) || ! juce::isPositiveAndBelow (lane, 8)) return;
    const juce::ScopedLock lock (storageLock); captureUndo(); auto& u = impl->drumUnit (layer);
    u.drums.setSample (lane, {}, static_cast<ModularDrumState::Engine&> (*u.module)); ++uiRevision;
}
void SattariModularProcessor::startDrumWorkspace()
{
    const juce::ScopedLock lock (storageLock); captureUndo(); editRevision.begin();
    for (int n = 0; n < nodes; ++n) selectModuleInternal (n, empty);
    resetLayerRouting();
    for (int m = 0; m < macros; ++m) { set (macroId (m), 0); for (int i = 0; i < mappings; ++i) setMappingTarget (m, i, 0); }
    selectModuleInternal (effectSlots, rhythm);
    const int chain[] { transient, bass808, comp, heat, pulse, peakFx, echo, space };
    for (int n = 0; n < effectSlots; ++n) selectModuleInternal (n, chain[n]);
    const auto control = [this] (int n, const char* id, float actual)
    { const int c = controlFor (nodeType (n), id); if (c >= 0) set (controlId (n, c), info (nodeType (n), c).range.convertTo0to1 (actual)); };
    control (1, "blend", 0); control (4, "depth", 0); control (6, "mix", 1); control (7, "revmix", 1); control (7, "delaymix", 0);
    set ("workspace", 2); set ("serial", 0); set ("bypass", 0); set ("output", -6); set ("return", .08f);
    name = "Drum Workspace";
    auto& u = impl->drumUnit (0); u.drums.load ({}, static_cast<ModularDrumState::Engine&> (*u.module));
    impl->resetRequested.store (true); editRevision.end(); ++uiRevision;
}

void SattariModularProcessor::learnDrum (int layer, int lane)
{
    if (! juce::isPositiveAndBelow (layer, sourceSlots) || lane < -1 || lane > 7) return;
    const juce::ScopedLock lock (storageLock); captureUndo(); impl->drumUnit (layer).drums.learning.store (lane);
}
int SattariModularProcessor::drumLearning (int layer) const { return impl->drumUnit (juce::jlimit (0, sourceSlots - 1, layer)).drums.learning.load(); }
int SattariModularProcessor::drumBinding (int layer, int lane, bool keyboard) const
{
    auto& d = impl->drumUnit (juce::jlimit (0, sourceSlots - 1, layer)).drums; const juce::SpinLock::ScopedLockType lock (d.mutex);
    return (keyboard ? d.keys : d.notes)[(size_t) juce::jlimit (0, 7, lane)];
}
bool SattariModularProcessor::drumKey (int layer, int key)
{
    auto& d = impl->drumUnit (juce::jlimit (0, sourceSlots - 1, layer)).drums; const juce::SpinLock::ScopedLockType lock (d.mutex);
    const int target = d.learning.load(); if (target >= 0) { d.bind (target, key, true); return true; }
    for (int l = 0; l < 8; ++l) if (d.keys[(size_t) l] == key) { hitDrum (layer, l); return true; } return false;
}
bool SattariModularProcessor::drumPatternOn (int layer) const { return impl->drumUnit (juce::jlimit (0, sourceSlots - 1, layer)).drums.patternOn.load(); }
void SattariModularProcessor::setDrumPatternOn (int layer, bool on)
{ const juce::ScopedLock lock (storageLock); captureUndo(); impl->drumUnit (juce::jlimit (0, sourceSlots - 1, layer)).drums.patternOn.store (on); }

void SattariModularProcessor::loadDrumGroove (int layer, int preset)
{
    if (! juce::isPositiveAndBelow (layer, sourceSlots) || ! juce::isPositiveAndBelow (preset, 8)) return;
    const juce::ScopedLock lock (storageLock); captureUndo();
    static const float values[8][6] {
        { 0, .70f, .08f, .85f, .40f, .15f }, { 0, .88f, 0, .92f, .35f, .10f },
        { 1, .50f, .18f, .80f, .45f, .35f }, { 1, .45f, .26f, .72f, .30f, .50f },
        { 2, .75f, 0, .85f, .55f, .12f }, { 3, .55f, .10f, .82f, .40f, .20f },
        { 4, .72f, .05f, .85f, .45f, .30f }, { 5, .50f, 0, .80f, .50f, .18f } };
    const char* ids[] { "style", "density", "swing", "velocity", "accent", "humanize" };
    for (int i = 0; i < 6; ++i) { const int c = controlFor (rhythm, ids[i]); set (controlId (effectSlots + layer, c), info (rhythm, c).range.convertTo0to1 (values[preset][i])); }
    const auto extra = [this, layer] (const char* id, float value) { const int c = controlFor (rhythm, id); set (controlId (effectSlots + layer, c), value); };
    extra ("chatDecay", preset == 1 ? .60f : .50f); extra ("kickDecay", preset == 4 ? .70f : .50f); extra ("kitLevel", preset == 3 ? .72f : .80f);
    // Generate is part of the same undo action as the preset selection.
    auto& d = impl->drumUnit (layer).drums; const juce::SpinLock::ScopedLockType gridLock (d.mutex);
    using Style = sattari::dsp::GrooveStyle;
    static constexpr Style styles[] { Style::FourFloor, Style::BoomBap, Style::Trap, Style::House, Style::Breakbeat, Style::HalfTime };
    sattari::dsp::generate (d.grid, styles[(int) values[preset][0]], values[preset][1], 0x53415452u);
    d.custom = d.pending = true; ++uiRevision;
}
