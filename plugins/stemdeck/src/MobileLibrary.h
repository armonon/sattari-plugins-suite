#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>

class MainPluginProcessor;

// All filesystem work is owned by the library, never the audio render callback.
// Imports retain the original JUCE URL until a durable sandbox copy is complete.
class MobileLibraryStore final : public juce::ChangeBroadcaster
{
public:
    struct Entry
    {
        juce::String id, title, kind;
        juce::File file;
        double durationSeconds = 0.0;
        juce::int64 addedAt = 0;
        std::array<float, 48> waveform {};
    };
    struct Project
    {
        juce::String name;
        juce::File file;
        juce::int64 modifiedAt = 0;
    };

    explicit MobileLibraryStore (juce::File root = {});
    ~MobileLibraryStore() override;
    juce::File mediaDirectory() const;
    juce::File recordingsDirectory() const;
    juce::File projectsDirectory() const;
    std::vector<Entry> getEntries() const;
    juce::String getLastError() const;
    // Register an existing, durable local recording or imported file. Metadata and
    // waveform reads happen on a worker; external picker URLs must use importAudio.
    void addFile (const juce::File&, juce::String kind = "track");
    void importAudio (juce::URL, std::function<void (juce::File, juce::String)>,
                       juce::String kind = "track");
    void removeFile (const juce::File&, std::function<void (juce::String)>);
    void refreshRecordings();
    std::vector<Project> listProjects() const;
    juce::Result saveProject (const juce::String& name, const juce::MemoryBlock& processorState,
                              const juce::var& editState);
    juce::Result restoreProject (const juce::File&, juce::MemoryBlock& processorState,
                                 juce::var& editState,
                                 juce::StringPairArray* mediaRelocations = nullptr) const;

private:
    struct State;
    std::shared_ptr<State> state;
    std::shared_ptr<std::atomic<bool>> alive;
    void notifyLater();
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MobileLibraryStore)
};

class MobileLibraryView final : public juce::Component
{
public:
    MobileLibraryView (MainPluginProcessor&, MobileLibraryStore&);
    ~MobileLibraryView() override;
    std::function<void (juce::File, int)> onLoadDeck;
    std::function<void (juce::File)> onRecordOver, onEditFile;
    std::function<void()> onShowProjects;
    void refresh();
    void importAudio();
    void showEntry (const juce::File&);
    void showLibrary();
    void resized() override;
    void paint (juce::Graphics&) override;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MobileLibraryView)
};

class MobileProjectsView final : public juce::Component
{
public:
    explicit MobileProjectsView (MobileLibraryStore&);
    ~MobileProjectsView() override;
    std::function<void (juce::String)> onSaveRequested;
    std::function<void (juce::File)> onOpenRequested;
    void refresh();
    void setStatus (const juce::String&);
    void resized() override;
    void paint (juce::Graphics&) override;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MobileProjectsView)
};
