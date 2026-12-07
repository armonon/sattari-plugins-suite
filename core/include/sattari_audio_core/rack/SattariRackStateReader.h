#pragma once

#include <juce_data_structures/juce_data_structures.h>
#include <cstring>

// =============================================================================
//  Bounded reader for JUCE's binary ValueTree format. It walks the bytes with hard
//  limits before JUCE's recursive decoder ever runs, so malformed or hostile state
//  is rejected without allocating. Rack schemas use scalar properties, strings and
//  binary blobs only; arrays and objects are refused.
//  On any failure read() returns an invalid tree and the caller changes nothing.
// =============================================================================

namespace sattari::rack
{

struct StateLimits
{
    size_t maximumStateBytes = 64u * 1024u * 1024u;
    size_t maximumBlobBytes = 32u * 1024u * 1024u;
    unsigned maximumDepth = 6;
    unsigned maximumNodes = 8192;
    unsigned maximumProperties = 16;
    size_t maximumNameBytes = 64;
    unsigned maximumStringBytes = 4098;   // including the marker byte and the terminator
};

class StateReader
{
public:
    static juce::ValueTree read (const void* data, size_t size, const StateLimits& limits = {})
    {
        if (data == nullptr || size == 0 || size > limits.maximumStateBytes) return {};
        StateReader reader (data, size, limits);
        if (! reader.tree (0) || reader.position != size) return {};
        return juce::ValueTree::readFromData (data, size);
    }

private:
    StateReader (const void* data, size_t length, const StateLimits& l)
        : bytes (static_cast<const unsigned char*> (data)), size (length), limits (l) {}
    bool integer (unsigned& value)
    {
        if (position == size) return false;
        const unsigned count = bytes[position++];
        if (count > 4 || count > size - position) return false;
        value = 0;
        for (unsigned i = 0; i < count; ++i) value |= (unsigned) bytes[position++] << (8u * i);
        return value <= 0x7fffffffu;
    }
    bool string (size_t maximum)
    {
        const auto remaining = juce::jmin (maximum + 1, size - position);
        const auto* end = static_cast<const unsigned char*> (std::memchr (bytes + position, 0, remaining));
        if (end == nullptr || end == bytes + position) return false;
        const auto length = (size_t) (end - (bytes + position));
        if (! juce::CharPointer_UTF8::isValidString (reinterpret_cast<const char*> (bytes + position), (int) length)) return false;
        position += length + 1;
        return true;
    }
    bool property()
    {
        unsigned length = 0;
        if (! integer (length) || length == 0 || length > size - position) return false;
        const unsigned marker = bytes[position];
        // Marker values are the pinned JUCE binary var format.
        const bool valid = (marker == 1 && length == 5)
            || ((marker == 2 || marker == 3) && length == 1)
            || ((marker == 4 || marker == 6) && length == 9)
            || (marker == 5 && length >= 2 && length <= limits.maximumStringBytes && bytes[position + length - 1] == 0
                && std::memchr (bytes + position + 1, 0, length - 2) == nullptr
                && juce::CharPointer_UTF8::isValidString (reinterpret_cast<const char*> (bytes + position + 1), (int) length - 2))
            || (marker == 8 && length <= limits.maximumBlobBytes + 1);
        if (! valid) return false;
        position += length;
        return true;
    }
    bool tree (unsigned depth)
    {
        if (depth > limits.maximumDepth || ++nodes > limits.maximumNodes || ! string (limits.maximumNameBytes)) return false;
        unsigned properties = 0, children = 0;
        if (! integer (properties) || properties > limits.maximumProperties) return false;
        for (unsigned i = 0; i < properties; ++i) if (! string (limits.maximumNameBytes) || ! property()) return false;
        if (! integer (children) || children > limits.maximumNodes - nodes) return false;
        for (unsigned i = 0; i < children; ++i) if (! tree (depth + 1)) return false;
        return true;
    }
    const unsigned char* bytes;
    size_t size, position = 0;
    unsigned nodes = 0;
    StateLimits limits;
};

} // namespace sattari::rack
