// A UTF-8 model path as ONNX Runtime wants it: char on macOS and Linux, wchar_t on
// Windows (ORTCHAR_T). Include only where ONNX Runtime is compiled in.
#pragma once

#include <string>
#if defined (_WIN32)
 #include <filesystem>
#endif

namespace sattari::dsp
{
#if defined (_WIN32)
inline std::wstring onnxPath (const std::string& utf8)
{
   #if defined (__cpp_char8_t)
    return std::filesystem::path (std::u8string (utf8.begin(), utf8.end())).wstring();
   #else
    return std::filesystem::u8path (utf8).wstring();
   #endif
}
#else
inline const std::string& onnxPath (const std::string& utf8) { return utf8; }
#endif
}
