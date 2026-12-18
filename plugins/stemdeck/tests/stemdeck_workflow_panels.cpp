// The workflow panels draw without hanging. Guards one real bug: the Earlier versions
// page put a non-ASCII bullet inside juce::Time::formatted. wcsftime fails on it in the
// C locale and JUCE then grows its buffer forever, so the page froze for good as soon
// as one saved version was listed (found 2026-12-18, the render spun 18 minutes).
// A watchdog fails the test instead of letting a hang stall the suite.
#include "WorkflowPanels.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <thread>

namespace
{
int failures = 0;
void check (bool condition, const juce::String& label)
{
    std::cout << (condition ? "OK   " : "FAIL ") << label << '\n';
    if (! condition) ++failures;
}

// Ends the process if the main thread has not finished in time: a hang is a failure,
// not a stuck ctest slot.
struct Watchdog
{
    explicit Watchdog (int seconds)
        : thread ([this, seconds]
          {
              std::unique_lock<std::mutex> lock (mutex);
              if (! cv.wait_for (lock, std::chrono::seconds (seconds), [this] { return done; }))
              {
                  std::cout << "FAIL a panel did not finish drawing in " << seconds
                            << " s (hang)\nWORKFLOW_PANELS_FAIL" << std::endl;
                  std::_Exit (2);
              }
          }) {}
    ~Watchdog()
    {
        { std::lock_guard<std::mutex> lock (mutex); done = true; }
        cv.notify_all();
        thread.join();
    }
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    std::thread thread;
};

int countInk (const juce::Image& image)
{
    int ink = 0;
    for (int y = 0; y < image.getHeight(); y += 2)
        for (int x = 0; x < image.getWidth(); x += 2)
            if (image.getPixelAt (x, y).getPerceivedBrightness() < 0.35f)
                ++ink;
    return ink;
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    Watchdog watchdog (30);

    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                         .getChildFile ("stemdeck-workflow-panels-" + juce::Uuid().toString());
    dir.createDirectory();
    const auto version = dir.getChildFile ("Snapshot_2026-12-18_05-32-16.stemdeck");
    version.replaceWithText ("<SONGBOARD/>");
    version.getSiblingFile ("Snapshot_2026-12-18_05-32-16.note.txt").replaceWithText ("Before the drop");

    {
        stemdeck::SessionHistoryPanel panel (dir);
        panel.setSize (680, 520);
        const auto start = juce::Time::getMillisecondCounterHiRes();
        const auto image = panel.createComponentSnapshot (panel.getLocalBounds());
        const auto ms = juce::Time::getMillisecondCounterHiRes() - start;
        check (ms < 5000.0, "Earlier versions lists one saved version and draws in "
                                + juce::String (juce::roundToInt (ms)) + " ms (limit 5000)");
        check (countInk (image) > 200, "Earlier versions drew its title, row and buttons");
    }

    {
        stemdeck::SessionHistoryPanel empty (dir.getChildFile ("none"));
        empty.setSize (680, 520);
        const auto image = empty.createComponentSnapshot (empty.getLocalBounds());
        check (countInk (image) > 100, "Earlier versions with nothing kept still draws");
    }

    dir.deleteRecursively();
    std::cout << (failures == 0 ? "WORKFLOW_PANELS_OK\n" : "WORKFLOW_PANELS_FAIL\n");
    return failures == 0 ? 0 : 1;
}
