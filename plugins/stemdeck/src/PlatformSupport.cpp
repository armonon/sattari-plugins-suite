#include "PlatformSupport.h"
#include <algorithm>

#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #include <windows.h>
 #include <shellapi.h>
 #include <bcrypt.h>
 #if defined (_MSC_VER)
  #pragma comment (lib, "bcrypt.lib")
  #pragma comment (lib, "shell32.lib")
 #endif
#else
 #include <cerrno>
 #include <csignal>
 #include <unistd.h>
 #if JUCE_MAC || JUCE_IOS
  #include <CommonCrypto/CommonDigest.h>
 #endif
#endif

namespace stemdeck::platform
{
long currentProcessId() noexcept
{
   #if JUCE_WINDOWS
    return (long) ::GetCurrentProcessId();
   #else
    return (long) ::getpid();
   #endif
}

bool processIsRunning (long pid) noexcept
{
    if (pid <= 0) return false;
   #if JUCE_WINDOWS
    const auto handle = ::OpenProcess (PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD) pid);
    if (handle == nullptr)
        return ::GetLastError() == ERROR_ACCESS_DENIED;   // there, but another user's
    DWORD code = 0;
    const bool running = ::GetExitCodeProcess (handle, &code) && code == STILL_ACTIVE;
    ::CloseHandle (handle);
    return running;
   #else
    return ::kill ((pid_t) pid, 0) == 0 || errno == EPERM;
   #endif
}

juce::StringArray commandLineArguments (int argc, const char* const* argv)
{
    juce::StringArray result;
   #if JUCE_WINDOWS
    juce::ignoreUnused (argc, argv);
    int count = 0;
    if (auto** wide = ::CommandLineToArgvW (::GetCommandLineW(), &count))
    {
        for (int i = 1; i < count; ++i) result.add (juce::String (wide[i]));
        ::LocalFree (wide);
    }
   #else
    for (int i = 1; i < argc; ++i) result.add (juce::String::fromUTF8 (argv[i]));
   #endif
    return result;
}

juce::String commandLineText (int argc, const char* const* argv)
{
    auto args = commandLineArguments (argc, argv);
    for (auto& arg : args)
        if (arg.containsChar (' ') && ! arg.isQuotedString()) arg = arg.quoted();
    return args.joinIntoString (" ");
}

juce::String executableFileName (const juce::String& name)
{
   #if JUCE_WINDOWS
    return name + ".exe";
   #else
    return name;
   #endif
}

juce::Array<juce::File> vst3Folders()
{
    using juce::File;
   #if JUCE_WINDOWS
    return { File::getSpecialLocation (File::windowsLocalAppData).getChildFile ("Programs\\Common\\VST3"),
             File::getSpecialLocation (File::globalApplicationsDirectory).getChildFile ("Common Files\\VST3") };
   #else
    return { File::getSpecialLocation (File::userHomeDirectory).getChildFile ("Library/Audio/Plug-Ins/VST3"),
             File ("/Library/Audio/Plug-Ins/VST3") };
   #endif
}

namespace
{
#if JUCE_WINDOWS
// The Scripts folder of every Python in `parent`, newest version first.
void addPythonScripts (juce::Array<juce::File>& out, const juce::File& parent)
{
    auto found = parent.findChildFiles (juce::File::findDirectories, false, "Python3*");
    std::sort (found.begin(), found.end(), [] (const juce::File& a, const juce::File& b)
               { return a.getFileName().compareNatural (b.getFileName()) > 0; });
    for (const auto& python : found) out.add (python.getChildFile ("Scripts"));
}
#endif

juce::Array<juce::File> pythonToolFolders (const juce::String& tool)
{
    using juce::File;
    juce::Array<File> out;
    const auto home = File::getSpecialLocation (File::userHomeDirectory);
   #if JUCE_WINDOWS
    juce::ignoreUnused (tool);
    const auto local = File::getSpecialLocation (File::windowsLocalAppData);
    out.add (home.getChildFile (".local\\bin"));                                       // pipx
    addPythonScripts (out, File::getSpecialLocation (File::userApplicationDataDirectory)
                               .getChildFile ("Python"));                              // pip install --user
    addPythonScripts (out, local.getChildFile ("Programs\\Python"));                   // python.org, this user
    for (const auto& package : local.getChildFile ("Packages")
             .findChildFiles (File::findDirectories, false, "PythonSoftwareFoundation.Python.3*"))
        addPythonScripts (out, package.getChildFile ("LocalCache\\local-packages"));   // Microsoft Store
   #else
    out.add (home.getChildFile (".local/share/stemdeck-tools/bin"));                   // StemDeck's own venv
    for (const char* version : { "3.9", "3.10", "3.11", "3.12" })
        out.add (home.getChildFile ("Library/Python").getChildFile (version).getChildFile ("bin"));
    out.add (File ("/usr/local/bin"));
    out.add (File ("/opt/homebrew/bin"));
    out.add (File ("/opt/homebrew/opt").getChildFile (tool).getChildFile ("bin"));
   #endif
    return out;
}
}

juce::File findPythonTool (const juce::String& name)
{
    const auto fileName = executableFileName (name);
    for (const auto& folder : pythonToolFolders (name))
        if (const auto file = folder.getChildFile (fileName); file.existsAsFile()) return file;

    juce::StringArray entries;
   #if JUCE_WINDOWS
    entries.addTokens (juce::SystemStats::getEnvironmentVariable ("PATH", {}), ";", "\"");
   #else
    entries.addTokens (juce::SystemStats::getEnvironmentVariable ("PATH", {}), ":", "");
   #endif
    for (const auto& entry : entries)
    {
        const auto folder = entry.trim().unquoted();
        if (! juce::File::isAbsolutePath (folder)) continue;
        if (const auto file = juce::File (folder).getChildFile (fileName); file.existsAsFile()) return file;
    }
    return {};
}

juce::String quotedForCommand (const juce::File& file)
{
    const auto path = file.getFullPathName();
    return path.containsChar (' ') ? path.quoted() : path;
}

// ── SHA-256 ──────────────────────────────────────────────────────────────────
struct Sha256::Impl
{
   #if JUCE_MAC || JUCE_IOS
    Impl() { CC_SHA256_Init (&context); }
    void append (const void* data, size_t bytes) { CC_SHA256_Update (&context, data, (CC_LONG) bytes); }
    juce::String finish()
    {
        unsigned char out[CC_SHA256_DIGEST_LENGTH];
        CC_SHA256_Final (out, &context);
        return juce::String::toHexString (out, (int) sizeof (out), 0);
    }
    CC_SHA256_CTX context {};

   #elif JUCE_WINDOWS
    Impl()
    {
        ok = BCRYPT_SUCCESS (::BCryptOpenAlgorithmProvider (&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0))
          && BCRYPT_SUCCESS (::BCryptCreateHash (algorithm, &hash, nullptr, 0, nullptr, 0, 0));
    }
    ~Impl()
    {
        if (hash != nullptr) ::BCryptDestroyHash (hash);
        if (algorithm != nullptr) ::BCryptCloseAlgorithmProvider (algorithm, 0);
    }
    void append (const void* data, size_t bytes)
    {
        ok = ok && BCRYPT_SUCCESS (::BCryptHashData (hash, (PUCHAR) const_cast<void*> (data), (ULONG) bytes, 0));
    }
    juce::String finish()
    {
        unsigned char out[32];
        if (! ok || ! BCRYPT_SUCCESS (::BCryptFinishHash (hash, out, (ULONG) sizeof (out), 0))) return {};
        return juce::String::toHexString (out, (int) sizeof (out), 0);
    }
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = false;

   #else   // no system SHA-256: a 64-bit FNV-1a, good enough to key a local cache
    void append (const void* data, size_t bytes)
    {
        const auto* p = static_cast<const juce::uint8*> (data);
        for (size_t i = 0; i < bytes; ++i) { value ^= p[i]; value *= 1099511628211ULL; }
    }
    juce::String finish() { return juce::String::toHexString ((juce::int64) value).paddedLeft ('0', 16); }
    juce::uint64 value = 1469598103934665603ULL;
   #endif
};

Sha256::Sha256() : impl (std::make_unique<Impl>()) {}
Sha256::~Sha256() = default;
void Sha256::append (const void* data, size_t bytes) { impl->append (data, bytes); }
juce::String Sha256::finish() { return impl->finish(); }
}
