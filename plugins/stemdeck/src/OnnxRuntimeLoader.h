#pragma once

#include <juce_core/juce_core.h>
#if SATTARI_STEMDECK_HAS_ONNX || SATTARI_HAS_ONNX
 #include <onnxruntime_cxx_api.h>
#endif

// Is ONNX Runtime usable in this process? Ask before making any Ort:: object.
//
// On the Mac the app links the dylib it ships, so the answer is simply yes.
//
// On Windows it must not be linked. Windows ships its own, older onnxruntime.dll in
// System32, and a plug-in inside a DAW would get that one (the DAW's folder and System32
// are searched, the plug-in's folder is not). An older runtime has no API of our version,
// and the first call would crash the DAW. So Windows builds define ORT_API_MANUAL_INIT
// (CMakeLists.txt) and this loads the copy that sits beside our own binary, by full path.
// When it is missing or too old the answer is no, and the app works without AI models.
namespace stemdeck
{
#if defined (ORT_API_MANUAL_INIT) && (SATTARI_STEMDECK_HAS_ONNX || SATTARI_HAS_ONNX)
inline bool onnxRuntimeReady() noexcept
{
    static const bool ready = []
    {
       #if JUCE_WINDOWS
        const char* const name = "onnxruntime.dll";
       #else
        const char* const name = "libonnxruntime.dylib";   // only for trying this path on a Mac
       #endif
        const auto file = juce::File::getSpecialLocation (juce::File::currentExecutableFile).getSiblingFile (name);
        // Never closed: sessions and their threads may outlive anything that could close it.
        static auto* library = new juce::DynamicLibrary();
        if (! file.existsAsFile() || ! library->open (file.getFullPathName())) return false;
        using GetBase = const OrtApiBase* (ORT_API_CALL*)();
        const auto getBase = reinterpret_cast<GetBase> (library->getFunction ("OrtGetApiBase"));
        const auto* base = getBase != nullptr ? getBase() : nullptr;
        const auto* api = base != nullptr ? base->GetApi (ORT_API_VERSION) : nullptr;
        if (api == nullptr) return false;
        Ort::InitApi (api);
        return true;
    }();
    return ready;
}
#elif SATTARI_STEMDECK_HAS_ONNX || SATTARI_HAS_ONNX
inline bool onnxRuntimeReady() noexcept { return true; }
#else
inline bool onnxRuntimeReady() noexcept { return false; }
#endif
}
