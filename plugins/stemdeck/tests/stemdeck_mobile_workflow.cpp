#include "MainPluginProcessor.h"
#include "MobilePluginEditor.h"
#include "MobileLibrary.h"
#include <iostream>
#include <cstdlib>
#include <cmath>

namespace
{
void pump (int milliseconds)
{
    const auto until = juce::Time::getMillisecondCounterHiRes() + milliseconds;
    while (juce::Time::getMillisecondCounterHiRes() < until)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (10);
}

juce::Component* findComponent (juce::Component& parent, const juce::String& name)
{
    if (parent.getTitle() == name || parent.getName() == name)
        return &parent;
    for (auto* child : parent.getChildren())
        if (auto* found = findComponent (*child, name))
            return found;
    return nullptr;
}

bool click (juce::Component& parent, const juce::String& title)
{
    auto* button = dynamic_cast<juce::Button*> (findComponent (parent, title));
    if (button == nullptr || ! button->isEnabled() || ! button->isVisible())
    {
        std::cerr << "Missing enabled control: " << title << "\n";
        return false;
    }
    button->triggerClick();
    pump (180);
    return true;
}

bool chooseFirstMenuItem (juce::Component& parent, const juce::String& title)
{
    auto* button=dynamic_cast<juce::Button*>(findComponent(parent,title));
    if(!button||!button->isVisible()||!button->isEnabled()||!button->onClick)return false;
    // A background test process loses popup focus at the next timer tick.
    // Invoke the real button action, then select the live menu synchronously.
    button->onClick();
    auto* menu = juce::Component::getCurrentlyModalComponent();
    if (menu == nullptr) { std::cerr << "No menu for " << title << "\n"; return false; }
    menu->keyPressed (juce::KeyPress (juce::KeyPress::downKey));
    menu->keyPressed (juce::KeyPress (juce::KeyPress::returnKey));
    pump (150);
    return true;
}

juce::File makeAudio (const juce::File& root)
{
    const auto file = root.getChildFile ("Workflow source.wav");
    constexpr int sampleRate = 48000, frames = sampleRate * 4;
    juce::AudioBuffer<float> audio (2, frames);
    for (int i = 0; i < frames; ++i)
        for (int channel = 0; channel < 2; ++channel)
            audio.setSample (channel, i, .2f * std::sin (2.0 * juce::MathConstants<double>::pi * 440.0 * i / sampleRate));
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    juce::WavAudioFormat wav;
    auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions{}.withSampleRate(sampleRate).withNumChannels(2).withBitsPerSample(24));
    if (! writer || ! writer->writeFromAudioSampleBuffer (audio, 0, frames)) return {};
    return file;
}

juce::File waitForExport (const juce::File& recordings, int previousCount)
{
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + 10000;
    while (juce::Time::getMillisecondCounterHiRes() < deadline)
    {
        pump (40);
        auto files = recordings.findChildFiles (juce::File::findFiles, false, "*.wav");
        if (files.size() > previousCount)
        {
            // Export switches to Bounce only after the writer closes. The reader
            // check below is also retried if the file is still being written.
            auto newest = files[0];
            for (const auto& file : files)
                if (file.getLastModificationTime() >= newest.getLastModificationTime()) newest = file;
            juce::AudioFormatManager formats; formats.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (newest));
            if (reader && reader->lengthInSamples == 192000) { pump (100); return newest; }
        }
    }
    return {};
}

bool checkExport (const juce::File& file, double expectedSecondHalfRatio)
{
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (! reader || reader->bitsPerSample != 24 || reader->numChannels != 2 || reader->sampleRate != 48000 || reader->lengthInSamples != 192000)
    {
        std::cerr << "Wrong export format or duration: " << file.getFullPathName() << "\n";
        return false;
    }
    juce::AudioBuffer<float> audio (2, 192000);
    if (! reader->read (&audio, 0, audio.getNumSamples(), 0, true, true)) return false;
    const auto first = audio.getRMSLevel (0, 24000, 48000);
    const auto second = audio.getRMSLevel (0, 120000, 48000);
    const auto ratio = second / juce::jmax (1.0e-8f, first);
    if (first < .13f || first > .15f || std::abs (ratio - expectedSecondHalfRatio) > .015)
    {
        std::cerr << "Wrong clip mix: first RMS=" << first << " ratio=" << ratio << "\n";
        return false;
    }
    return true;
}
}

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    const auto root = juce::File::getSpecialLocation (juce::File::tempDirectory)
        .getChildFile ("stemdeck-mobile-workflow-" + juce::Uuid().toString());
    root.createDirectory();
    setenv ("STEMDECK_MOBILE_DATA_DIR", root.getFullPathName().toRawUTF8(), 1);
    const auto source = makeAudio (root);
    if (! source.existsAsFile()) return 1;
    bool ok = true;
    {
        MainPluginProcessor processor;
        processor.prepareToPlay (48000, 128);
        MobilePluginEditor editor (processor);
        editor.setSize (390, 844); editor.addToDesktop(juce::ComponentPeer::windowIsTemporary); editor.setVisible (true);
        editor.openAudioInEditor (source); pump (100);

        ok &= click (editor, "Play or pause session");
        for (int i = 0; i < 500 && ! processor.isArrangementPlaying(); ++i) pump (10);
        juce::AudioBuffer<float> block (2, 128); juce::MidiBuffer midi;
        float peak = 0;
        for (int i = 0; i < 100; ++i)
        {
            block.clear(); processor.processBlock (block, midi);
            peak = juce::jmax (peak, block.getMagnitude (0, block.getNumSamples()));
        }
        if (peak < .01f || processor.getArrangementPositionSeconds() <= 0)
        {
            std::cerr << "Arrangement UI playback did not produce audio\n"; ok = false;
        }
        ok &= click (editor, "Play or pause session");

        // Paint the real canvas before sending touch input: its clip hit regions
        // are deliberately generated from the same geometry as its drawing.
        editor.createComponentSnapshot (editor.getLocalBounds());
        auto* timeline = findComponent (editor, "Arrangement timeline");
        if (timeline == nullptr) { std::cerr << "No timeline\n"; ok = false; }
        else
        {
            const float x = 68.0f + (timeline->getWidth() - 68.0f) * (2.0f / 4.4f);
            const auto tap = [&] (juce::Point<float> point)
            {
                const auto now = juce::Time::getCurrentTime();
                juce::MouseEvent event (juce::Desktop::getInstance().getMainMouseSource(), point,
                    juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0,
                    timeline, timeline, now, point, now, 1, false);
                timeline->mouseDown (event); timeline->mouseUp (event); pump (30);
            };
            tap ({x, 60.0f}); // Select the clip body.
            tap ({x, 16.0f}); // Seek to two seconds on the ruler.
            ok &= chooseFirstMenuItem (editor, "Edit clip or track"); // Split.
            editor.createComponentSnapshot(editor.getLocalBounds());
            tap({68.0f+(timeline->getWidth()-68.0f)*(3.0f/4.4f),60.0f});
            auto* level = dynamic_cast<juce::Slider*> (findComponent (editor, "Selected clip level"));
            if (level == nullptr) ok = false;
            else
            {
                if (level->onDragStart) level->onDragStart();
                level->setValue (-6.0, juce::sendNotificationSync);
                if (level->onDragEnd) level->onDragEnd();
            }
        }
        MobileLibraryStore store (root);
        auto recordings = store.recordingsDirectory();
        const int before = recordings.findChildFiles (juce::File::findFiles, false, "*.wav").size();
        ok &= chooseFirstMenuItem (editor, "Export mix or aligned tracks");
        const auto first = waitForExport (recordings, before);
        ok &= checkExport (first, std::pow (10.0, -6.0 / 20.0));
        editor.setStudioModeForPreview (2);
        ok &= click (editor, "Undo edit");
        const int beforeUndo = recordings.findChildFiles (juce::File::findFiles, false, "*.wav").size();
        ok &= chooseFirstMenuItem (editor, "Export mix or aligned tracks");
        const auto second = waitForExport (recordings, beforeUndo);
        ok &= checkExport (second, 1.0);
        processor.releaseResources();
    }
    if(ok)root.deleteRecursively();else std::cerr << "Failure artifacts retained: " << root.getFullPathName() << "\n";
    std::cout << (ok ? "PASS" : "FAIL") << " native mobile edit/playback/split/level/undo/WAV workflow\n";
    return ok ? 0 : 1;
}
