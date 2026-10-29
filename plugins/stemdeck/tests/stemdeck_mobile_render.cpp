#include "MainPluginProcessor.h"
#include "MobilePluginEditor.h"
#include "MobileLibrary.h"
#include <iostream>
#include <cstdlib>

// Renders real controls using isolated synthetic fixture audio. This is visual
// and interaction evidence, not a real-music sound-quality benchmark.
static juce::File makeFixture (const juce::File& dir, juce::String name, int voice)
{
    const auto file = dir.getChildFile (name + ".wav");
    constexpr int sr = 44100, length = sr * 20;
    juce::AudioBuffer<float> audio (2, length);
    for (int i = 0; i < length; ++i)
    {
        const double t = i / (double) sr;
        const double pulse = std::pow (std::max (0.0, std::sin (t * 9.8)), 4.0);
        const double phrase = .2 + .8 * std::pow (std::abs (std::sin (t * .65)), 2.0);
        const double frequency = voice == 1 ? 65.4 : voice == 2 ? 330.0 : 164.8;
        const float value = (float) (.2 * phrase * std::sin (t * frequency * 6.2831853)
                                      + .13 * pulse * std::sin (t * (voice + 1) * 73.0));
        audio.setSample (0, i, value); audio.setSample (1, i, value * .96f);
    }
    auto fileStream = file.createOutputStream();
    if (! fileStream) return {};
    fileStream->setPosition (0); fileStream->truncate();
    std::unique_ptr<juce::OutputStream> stream = std::move (fileStream);
    juce::WavAudioFormat wav;
    const auto options = juce::AudioFormatWriterOptions{}.withSampleRate(sr).withNumChannels(2).withBitsPerSample(16);
    if (auto writer = wav.createWriterFor (stream, options)) writer->writeFromAudioSampleBuffer(audio,0,length);
    return file;
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    const auto output = argc > 1 ? juce::File (argv[1]) : juce::File::getCurrentWorkingDirectory().getChildFile ("mobile-renders");
    const int width = argc > 2 ? juce::String(argv[2]).getIntValue() : 390;
    const int height = argc > 3 ? juce::String(argv[3]).getIntValue() : 844;
    output.createDirectory();
    const auto data = output.getChildFile ("fixture-library"); data.createDirectory();
    setenv ("STEMDECK_MOBILE_DATA_DIR", data.getFullPathName().toRawUTF8(), 1);
    const auto media = data.getChildFile("Audio"); media.createDirectory();
    const auto a = makeFixture (media,"After hours",0);
    const auto b = makeFixture (media,"Slow motion",1);
    const auto v = makeFixture (media,"Take 03 - After hours",2);
    MainPluginProcessor processor;
    processor.prepareToPlay (48000,128);
    processor.loadDeckFileAsync(0,a,false); processor.loadDeckFileAsync(1,b,false);
    for(int lane=1;lane<=4;++lane)
        processor.loadDeckStemFileAsync(0,lane,lane==DeckPlayer::vocalsStem?v:a,false);
    {
        MobileLibraryStore store (data);store.addFile(a);store.addFile(b);store.addFile(v,"take");
        for(int i=0;i<50;++i) juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    }
    MobilePluginEditor editor(processor);
    editor.setSize(width,height);
    editor.setVisible(true);
    auto render=[&](const char* name)
    {
        editor.resized();
        for(int i=0;i<10;++i)juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        auto image=editor.createComponentSnapshot(editor.getLocalBounds(),true,2.0f);
        const auto file=output.getChildFile(juce::String(name)+".png");
        auto stream=file.createOutputStream();
        if(!stream)return false;
        stream->setPosition(0);stream->truncate();
        juce::PNGImageFormat png;
        const bool ok=png.writeImageToStream(image,*stream);
        std::cout<<(ok?"Rendered ":"FAILED ")<<file.getFullPathName()<<"\n";return ok;
    };
    bool ok=true;
    editor.setRootTabForPreview(0);ok &= render("bounce");
    editor.openLibraryEntryForPreview(a);ok &= render("bounce-detail");
    editor.setRootTabForPreview(1);editor.setStudioModeForPreview(0);ok &= render("record");
    editor.setStudioModeForPreview(1);ok &= render("mix");
    editor.openStemSheetForPreview(0);ok &= render("stems");
    editor.setStudioModeForPreview(2);editor.openAudioInEditor(v);ok &= render("edit");
    editor.setRootTabForPreview(2);ok &= render("projects");
    processor.releaseResources();
    return ok?0:1;
}
