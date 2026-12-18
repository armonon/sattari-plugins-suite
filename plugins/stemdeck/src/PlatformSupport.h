#pragma once

#include <juce_core/juce_core.h>
#include <memory>

// The few things StemDeck asks the operating system for that JUCE does not cover.
// Everything that needs <windows.h> or a POSIX header lives in PlatformSupport.cpp, so
// those headers (and their min/max/near/far macros) never reach the rest of the app.
//
// The Windows halves are written to the documented Win32 API but have not been built or
// run on Windows yet: docs/notes/stemdeck/WINDOWS_PORT_2026-12-17.md.
namespace stemdeck::platform
{
#if JUCE_WINDOWS
inline constexpr const char* computerName    = "PC";
inline constexpr const char* fileManagerName = "Explorer";
inline constexpr const char* commandKeyName  = "Ctrl";
#else
inline constexpr const char* computerName    = "Mac";
inline constexpr const char* fileManagerName = "Finder";
inline constexpr const char* commandKeyName  = "Command";
#endif

long currentProcessId() noexcept;
bool processIsRunning (long pid) noexcept;

// What main() was given, without the program's own name. On Windows argv is in the
// machine's code page, which loses most non-Latin paths, so the wide command line is read
// instead. (JUCE's getCommandLineParameters() is always empty in a Windows console app
// that has its own main().)
juce::StringArray commandLineArguments (int argc, const char* const* argv);
// The same, as one line: arguments with spaces in quotes.
juce::String commandLineText (int argc, const char* const* argv);

// "name" on the Mac, "name.exe" on Windows.
juce::String executableFileName (const juce::String& name);

// Where VST3 plug-ins are installed: this user's folder first, then everyone's.
juce::Array<juce::File> vst3Folders();

// A command line program installed with Python (demucs, basic-pitch): the usual install
// folders, then PATH. An empty File when there is none. Looks at files only: it never
// starts a process, because it runs while a DAW is restoring a project.
juce::File findPythonTool (const juce::String& name);

// The file as it must appear inside a command that is later split on spaces.
juce::String quotedForCommand (const juce::File& file);

// SHA-256 over data that arrives in pieces: CommonCrypto on Apple, CNG on Windows.
class Sha256
{
public:
    Sha256();
    ~Sha256();
    void append (const void* data, size_t bytes);
    juce::String finish();      // lower-case hex, or empty if the system refused

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    JUCE_DECLARE_NON_COPYABLE (Sha256)
};
}
