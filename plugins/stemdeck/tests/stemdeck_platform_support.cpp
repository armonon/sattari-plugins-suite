// The operating-system layer (PlatformSupport, OnnxRuntimeLoader) and the plug-in sandbox
// helper's way in. Needs no models, songs or plug-ins, so it is the first thing to look at
// when StemDeck is built on a new system.
//
//   StemDeckPlatformSupport <path to the Songboard Plugin Sandbox program> [a plug-in.vst3]
//
// With a plug-in it is also opened in the helper and fed a tone (by hand, not in ctest).
#include "TestPlatform.h"
#include "ModelLocator.h"
#include "OnnxRuntimeLoader.h"
#include "PluginSandboxClient.h"
#if SATTARI_STEMDECK_HAS_ONNX
 #include <sattari_audio_core/SattariOnnxPath.h>
#endif
#include <iostream>

namespace platform = stemdeck::platform;

namespace
{
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}

juce::String sha (std::initializer_list<const char*> pieces)
{
    platform::Sha256 digest;
    for (const auto* p : pieces) digest.append (p, std::strlen (p));
    return digest.finish();
}

// Spaces, an apostrophe and letters outside every single Windows code page.
const juce::String awkwardName = juce::String::fromUTF8 ("Beyonc\xc3\xa9's \xe6\x9d\xb1\xe4\xba\xac mix");
}

int main (int argc, char** argv)
{
    const auto args = platform::commandLineArguments (argc, argv);
    if (args.size() > 1 && args[0] == "--echo")      // the child of the test below
    {
        juce::File (args[1]).replaceWithText (args.joinIntoString ("\n"), false, false, "\n");
        return 0;
    }

    juce::ScopedJuceInitialiser_GUI init;
    const auto self = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                         .getChildFile ("stemdeck platform " + juce::Uuid().toString());
    dir.createDirectory();

    // FIPS 180-2 examples.
    check (sha ({ "abc" }) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256 of abc");
    check (sha ({}) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "SHA-256 of nothing");
    check (sha ({ "abcdbcdecdefdefgefghfghighijhi", "", "jkijkljklmklmnlmnomnopnopq" })
               == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", "SHA-256 in pieces");

    check (platform::processIsRunning (platform::currentProcessId()), "this process is running");
    check (platform::processIsRunning (testplatform::someOtherProcessId()), "so is another one, whoever owns it");
    check (! platform::processIsRunning (0) && ! platform::processIsRunning (-1), "no process is not");

    testplatform::setEnvironment ("STEMDECK_PLATFORM_TEST", awkwardName);
    check (juce::SystemStats::getEnvironmentVariable ("STEMDECK_PLATFORM_TEST", {}) == awkwardName, "environment set");
    testplatform::setEnvironment ("STEMDECK_PLATFORM_TEST", nullptr);
    check (juce::SystemStats::getEnvironmentVariable ("STEMDECK_PLATFORM_TEST", "gone") == "gone", "environment removed");

    {   // Arguments survive a trip through a child process.
        const auto out = dir.getChildFile (awkwardName + ".txt");
        juce::ChildProcess child;
        const bool started = child.start (juce::StringArray { self.getFullPathName(), "--echo", out.getFullPathName(), awkwardName });
        check (started && child.waitForProcessToFinish (30000), "a child process starts and ends");
        check (out.loadFileAsString() == "--echo\n" + out.getFullPathName() + "\n" + awkwardName, "its arguments arrive whole");
    }
    {   // A finished process is seen to be gone.
        const juce::StringArray command { self.getFullPathName(), "--echo", dir.getChildFile ("gone.txt").getFullPathName() };
        juce::ChildProcess child;
        check (child.start (command) && child.waitForProcessToFinish (30000) && child.getExitCode() == 0, "a child process reports how it ended");
    }

    const auto folders = platform::vst3Folders();
    check (folders.size() == 2 && folders[0].getFullPathName().endsWith ("VST3") && folders[1].getFullPathName().endsWith ("VST3"),
           "VST3 folders: " + folders[0].getFullPathName() + " | " + folders[1].getFullPathName());

    {   // A tool on PATH is found, with and without spaces in its folder.
        const auto tools = dir.getChildFile ("my tools");
        tools.createDirectory();
        const auto tool = tools.getChildFile (platform::executableFileName ("stemdeck-test-tool"));
        tool.replaceWithText ("x");
        const auto before = juce::SystemStats::getEnvironmentVariable ("PATH", {});
       #if JUCE_WINDOWS
        const juce::String separator (";");
       #else
        const juce::String separator (":");
       #endif
        testplatform::setEnvironment ("PATH", before + separator + tools.getFullPathName());
        check (platform::findPythonTool ("stemdeck-test-tool") == tool, "a tool on PATH is found");
        testplatform::setEnvironment ("PATH", before);
        check (platform::findPythonTool ("stemdeck-test-tool") == juce::File(), "and not once it is off PATH");
        check (platform::quotedForCommand (tool) == tool.getFullPathName().quoted(), "a path with spaces is quoted");
    }

    const bool ready = stemdeck::onnxRuntimeReady();
   #if SATTARI_STEMDECK_HAS_ONNX
    check (ready, "ONNX Runtime is usable (API " + juce::String (ORT_API_VERSION) + ")");
    if (ready)
    {
        // No model needed: a file that is not a model must be opened by its awkward path
        // and then refused as a model, not as a missing file.
        const auto notAModel = dir.getChildFile (awkwardName + ".onnx");
        notAModel.replaceWithText ("not a model");
        juce::String why = "loaded?!";
        try
        {
            Ort::Env env (ORT_LOGGING_LEVEL_FATAL, "platform-test");
            Ort::Session session (env, sattari::dsp::onnxPath (notAModel.getFullPathName().toStdString()).c_str(), Ort::SessionOptions());
        }
        catch (const std::exception& e) { why = e.what(); }
        check (why.containsIgnoreCase ("protobuf") || why.containsIgnoreCase ("INVALID"), "it opens files by path: " + why);
    }
   #else
    check (! ready, "built without ONNX Runtime, and says so");
   #endif

    if (args.size() > 0)
    {   // The real helper program: it must connect, read its orders and answer.
        testplatform::setEnvironment ("STEMDECK_PLUGIN_SANDBOX", args[0]);
        juce::PluginDescription nothing;
        nothing.name = "No such plug-in"; nothing.pluginFormatName = "VST3";
        nothing.fileOrIdentifier = dir.getChildFile ("nothing.vst3").getFullPathName();
        bool answered = false, loaded = true;
        juce::String said;
        {
            PluginSandboxClient client;
            client.prepare (48000.0, 256, 2);
            check (client.launch (nothing, [&] (bool ok, juce::String message) { answered = true; loaded = ok; said = message; }),
                   "the sandbox helper starts and connects");
            const auto deadline = juce::Time::getMillisecondCounter() + 30000;
            while (! answered && juce::Time::getMillisecondCounter() < deadline)
                juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
        }
        check (answered && ! loaded && said.startsWith ("Sandbox load failed"), "it answers about a plug-in that is not there: " + said);
    }
    if (args.size() > 1)
    {
        juce::AudioPluginFormatManager formats;
        juce::addDefaultFormatsToManager (formats);
        juce::OwnedArray<juce::PluginDescription> found;
        for (auto* format : formats.getFormats())
            format->findAllTypesForFile (found, args[1]);
        check (! found.isEmpty(), "the plug-in file describes itself: " + args[1]);
        bool answered = false, loaded = false;
        juce::String said;
        PluginSandboxClient client;
        client.prepare (48000.0, 256, 2);
        if (! found.isEmpty())
            client.launch (*found[0], [&] (bool ok, juce::String message) { answered = true; loaded = ok; said = message; });
        const auto deadline = juce::Time::getMillisecondCounter() + 60000;
        while (! answered && juce::Time::getMillisecondCounter() < deadline)
            juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
        check (loaded, "it opens in the helper: " + said);
        // An unanswered block is left exactly as it was, so mark the input with a level no
        // answer would repeat: the block before comes back, at its own level.
        int wet = 0;
        for (int block = 0; block < 200 && loaded; ++block)
        {
            juce::AudioBuffer<float> audio (2, 256), before;
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < 256; ++i)
                    audio.setSample (ch, i, 0.001f * (float) (block + 1) * std::sin (0.05f * (float) (i + 256 * block)));
            before.makeCopyOf (audio);
            client.process (audio, {});
            for (int i = 0; i < 256; ++i)
                if (audio.getSample (0, i) != before.getSample (0, i)) { ++wet; break; }
            juce::Thread::sleep (6);
        }
        check (wet > 150, "blocks that came back from the helper: " + juce::String (wet) + " of 200");
    }
    if (args.isEmpty()) std::cout << "  ..   no helper given, sandbox not tried" << std::endl;

    dir.deleteRecursively();
    std::cout << (failures == 0 ? "PLATFORM_OK" : "PLATFORM_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
