#pragma once

#include "PlatformSupport.h"
#include <cstdlib>
#include <iostream>
#if ! JUCE_WINDOWS
 #include <unistd.h>
#endif

// What the tests need from the system that the app itself does not.
namespace testplatform
{
// Null removes the variable. On Windows this updates both the C runtime's copy and the
// process environment, which is the one juce::SystemStats reads.
inline void setEnvironment (const char* name, const char* value)
{
   #if JUCE_WINDOWS
    _wputenv_s (juce::String (name).toWideCharPointer(),
                juce::String::fromUTF8 (value != nullptr ? value : "").toWideCharPointer());
   #else
    if (value != nullptr) setenv (name, value, 1);
    else                  unsetenv (name);
   #endif
}
inline void setEnvironment (const char* name, const juce::String& value) { setEnvironment (name, value.toRawUTF8()); }

// A process that is running and is not this one.
inline long someOtherProcessId()
{
   #if JUCE_WINDOWS
    return 4;   // the System process
   #else
    return (long) ::getppid();
   #endif
}

// On the Mac not tempDirectory, which follows the home folder that a test may replace.
inline juce::File shortTempFolder()
{
   #if JUCE_WINDOWS
    return juce::File::getSpecialLocation (juce::File::tempDirectory);
   #else
    return juce::File ("/private/tmp");
   #endif
}

// ── A stem separator for tests where there is no /bin/sh ─────────────────────
// The test program starts itself:  <test> --fake-separator <runs.txt>
// and StemProvider adds  --input <song> --output-dir <folder>. It writes four stems.
// "slow" in the song's path takes 2 s, "failing" takes 2 s and fails.
// On the Mac the tests keep their shell scripts (they also cover a command that leaves a
// grandchild behind); STEMDECK_TEST_EXE_SEPARATOR=1 uses this one instead, to try it there.
inline bool useExeSeparator()
{
   #if JUCE_WINDOWS
    return true;
   #else
    return std::getenv ("STEMDECK_TEST_EXE_SEPARATOR") != nullptr;
   #endif
}
inline juce::String exeSeparatorCommand (const juce::File& runs)
{
    return juce::File::getSpecialLocation (juce::File::currentExecutableFile).getFullPathName().quoted()
         + " --fake-separator " + runs.getFullPathName().quoted();
}
// Call first in main(): an exit code when this process is the separator, or -1.
inline int runAsSeparator (int argc, const char* const* argv)
{
    const auto args = stemdeck::platform::commandLineArguments (argc, argv);
    if (args.size() < 2 || args[0] != "--fake-separator") return -1;
    const juce::File runs (args[1]);
    juce::File in, out;
    for (int i = 2; i + 1 < args.size(); ++i)
    {
        if (args[i] == "--input")      in  = juce::File (args[i + 1]);
        if (args[i] == "--output-dir") out = juce::File (args[i + 1]);
    }
    runs.appendText ("run\n", false, false, "\n");
    const auto path = in.getFullPathName();
    const bool failing = path.contains ("failing");
    juce::Thread::sleep (failing || path.contains ("slow") ? 2000 : 200);
    if (failing || ! in.existsAsFile() || out == juce::File()) return 1;
    out.createDirectory();
    for (const char* stem : { "drums", "bass", "music", "vocals" })
        if (! in.copyFileTo (out.getChildFile (stem).withFileExtension ("wav"))) return 1;
    return 0;
}
}
