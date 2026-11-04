#pragma once
#include <JuceHeader.h>
#include <cmath>

namespace stemdeck::midi
{
struct Expression
{
    double timeBeats = 0;
    int status = 0xb0, data1 = 0, data2 = 0;
    int sourceSlot = -1;
};
inline bool isShortChannelMessage (const juce::uint8* bytes, int size) noexcept
{ if(bytes==nullptr||size<2||size>3||bytes[0]<0x80||bytes[0]>=0xf0)return false;const int type=bytes[0]&0xf0;return size==((type==0xc0||type==0xd0)?2:3)&&bytes[1]<128&&(size==2||bytes[2]<128); }
inline bool validExpression (const Expression& e) noexcept
{
    const int type=e.status&0xf0;
    return std::isfinite(e.timeBeats)&&e.timeBeats>=0&&e.status>=0x80&&e.status<0xf0
        &&type!=0x80&&type!=0x90&&e.data1>=0&&e.data1<=127&&e.data2>=0&&e.data2<=127;
}
inline juce::MidiMessage message (int status,int data1,int data2)
{
    const juce::uint8 raw[]={(juce::uint8)status,(juce::uint8)data1,(juce::uint8)data2};
    return juce::MidiMessage(raw,((status&0xf0)==0xc0||(status&0xf0)==0xd0)?2:3);
}
inline juce::ValueTree expressionState (const Expression& e)
{
    juce::ValueTree t("EXPRESSION");t.setProperty("beat",e.timeBeats,nullptr);t.setProperty("status",e.status,nullptr);t.setProperty("data1",e.data1,nullptr);t.setProperty("data2",e.data2,nullptr);t.setProperty("sourceSlot",e.sourceSlot,nullptr);return t;
}
inline Expression expressionFromState (const juce::ValueTree& t)
{return {(double)t.getProperty("beat",0.0),(int)t.getProperty("status",0xb0),(int)t.getProperty("data1",0),(int)t.getProperty("data2",0),(int)t.getProperty("sourceSlot",-1)};}
}
