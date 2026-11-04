#pragma once
#include <JuceHeader.h>
#include <memory>
#include <cmath>

struct MidiSampleData
{
    juce::AudioBuffer<float> audio;double sampleRate=44100;juce::File file;
    static std::shared_ptr<const MidiSampleData> load(const juce::File& file)
    {
        juce::AudioFormatManager formats;formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
        if(!reader||!std::isfinite(reader->sampleRate)||reader->sampleRate<8000||reader->sampleRate>384000||reader->lengthInSamples<2
           ||reader->lengthInSamples>reader->sampleRate*60||reader->lengthInSamples*2*sizeof(float)>64*1024*1024)return {};
        auto result=std::make_shared<MidiSampleData>();result->sampleRate=reader->sampleRate;result->file=file;
        result->audio.setSize(juce::jmin(2,(int)reader->numChannels),(int)reader->lengthInSamples);
        if(result->audio.getNumChannels()<1||!reader->read(&result->audio,0,result->audio.getNumSamples(),0,true,true))return {};
        return result;
    }
};
