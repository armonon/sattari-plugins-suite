#include <JuceHeader.h>
#include <sattari_audio_core/SattariRackEditor.h>
#include <sattari_audio_core/SattariStackEditor.h>
static_assert(std::is_base_of_v<juce::AudioProcessorEditor,sattari::ui::SattariRackEditor>);
static_assert(std::is_base_of_v<juce::AudioProcessorEditor,sattari::ui::SattariStackEditor>);
