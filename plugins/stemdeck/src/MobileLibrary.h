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
        juce::String id, title, kind, artist, album, key;
        double bpm = 0.0; // 0 means unknown; this is user metadata, not an analysis claim.
        bool favorite = false;
        juce::File file;
        double durationSeconds = 0.0;
        juce::int64 addedAt = 0;
        std::array<float, 48> waveform {};
    };
    struct Metadata { juce::String title, artist, album, key; double bpm = 0.0; };
    struct Collection { juce::String id, name; juce::StringArray entryIds; };
    struct QueueItem { juce::String id, entryId; };
    enum class Sort { recent, title, artist, album, bpm, key };
    struct Query
    {
        juce::String text, kind, collectionId;
        bool favoritesOnly = false;
        Sort sort = Sort::recent;
    };
    struct Project
    {
        juce::String name;
        juce::File file;
        juce::int64 modifiedAt = 0;
    };

    // Admission uses the real volume by default. Tests may inject a deterministic
    // budget; providers must be thread-safe because imports run on a worker.
    using FreeSpaceProvider = std::function<juce::int64 (const juce::File&)>;
    explicit MobileLibraryStore (juce::File root = {}, FreeSpaceProvider = {});
    ~MobileLibraryStore() override;
    juce::File mediaDirectory() const;
    juce::File recordingsDirectory() const;
    juce::File projectsDirectory() const;
    std::vector<Entry> getEntries() const;
    std::vector<Entry> queryEntries (const Query&) const;
    std::vector<Collection> getCollections() const;
    std::vector<QueueItem> getQueue() const;
    // Atomic durable mutations. Call on a worker when a catalog may be large.
    juce::Result updateMetadata (const juce::String& entryId, const Metadata&);
    juce::Result setFavorite (const juce::String& entryId, bool);
    juce::Result createCollection (const juce::String& name);
    juce::Result renameCollection (const juce::String& id, const juce::String& name);
    juce::Result deleteCollection (const juce::String& id);
    juce::Result setCollectionMembership (const juce::String& collectionId, const juce::String& entryId, bool);
    juce::Result enqueue (const juce::String& entryId);
    juce::Result moveQueueItem (const juce::String& queueId, int newIndex);
    juce::Result removeQueueItem (const juce::String& queueId);
    juce::Result clearQueue();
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
    // .stemdeck ZIP bundles include the saved project and every referenced audio
    // file. These synchronous helpers belong on a worker; URL access preserves
    // Files security-scoped permission while the import is being copied.
    juce::Result exportPortableProject (const juce::File& project, juce::File& archive) const;
    juce::Result importPortableProject (const juce::URL&, juce::File& project);

private:
    struct State;
    std::shared_ptr<State> state;
    std::shared_ptr<std::atomic<bool>> alive;
    void notifyLater();
    juce::Result checkPortableAdmission (size_t additionalFiles) const;
    juce::int64 availableSpace (const juce::File&) const;
    juce::Result registerPortableAudio (const juce::File&, const juce::var& metadata);
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MobileLibraryStore)
};

class MobileLibraryView final : public juce::Component
{
public:
    MobileLibraryView (MainPluginProcessor&, MobileLibraryStore&);
    ~MobileLibraryView() override;
    std::function<void (juce::File, int)> onLoadDeck;
    std::function<void (juce::File)> onRecordOver, onEditFile;
    std::function<void (juce::File)> onExportAudio;
    std::function<void()> onShowProjects;
    void refresh();
    void importAudio();
    void showEntry (const juce::File&);
    void editMetadata (const juce::File&);
    void showLibrary();
    void setLoadTarget (int sourceSlot);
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
