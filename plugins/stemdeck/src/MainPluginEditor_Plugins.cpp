// MainPluginEditor — plugin hosting: scan, chain loading, Sattari FX menu, plugin list box.
// Split out of MainPluginEditor.cpp (2026-12-05) so no single editor file
// carries every surface. Members are declared in MainPluginEditor.h.
#include "MainPluginEditor.h"
#include "ChannelNaming.h"
#include "MainPluginEditorInternal.h"
#include "LayoutStack.h"
#include "StructureAnalysis.h"
#include "KeyChroma.h"
#include "ShortcutCapturePanel.h"
#if JucePlugin_Build_Standalone
 #include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>
#endif

using namespace sdedit;

void MainPluginEditor::refreshHostPluginChoices()
{
    knownHostPlugins = processorRef.getKnownHostPlugins();
    pluginSelector.clear (juce::dontSendNotification);
    for (int i = 0; i < knownHostPlugins.size(); ++i)
    {
        const auto& plugin = knownHostPlugins.getReference (i);
        pluginSelector.addItem (plugin.name + " [" + plugin.pluginFormatName + "]", i + 1);
    }
    if (knownHostPlugins.size() > 0)
        pluginSelector.setSelectedId (1, juce::dontSendNotification);
    else
        pluginSelector.setText ("No scanned FX", juce::dontSendNotification);
    rebuildExplorePluginList();
}

void MainPluginEditor::rebuildExplorePluginList()
{
    explorePluginIndices.clearQuick();
    const auto needle = explorePluginSearch.getText().trim().toLowerCase();
    for (int i = 0; i < knownHostPlugins.size(); ++i)
    {
        const auto& plugin = knownHostPlugins.getReference (i);
        const auto haystack = (plugin.name + " " + plugin.manufacturerName + " "
                             + plugin.pluginFormatName).toLowerCase();
        if (needle.isEmpty() || haystack.contains (needle))
            explorePluginIndices.add (i);
    }
    explorePluginList.updateContent();
    explorePluginList.repaint();
}

int MainPluginEditor::getNumRows()
{
    return explorePluginIndices.size();
}

void MainPluginEditor::paintListBoxItem (int row, juce::Graphics& g, int width,
                                         int height, bool selected)
{
    if (! juce::isPositiveAndBelow (row, explorePluginIndices.size()))
        return;

    const auto& plugin = knownHostPlugins.getReference (explorePluginIndices[row]);
    if (selected)
    {
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::effects).withAlpha (0.17f));
        g.fillRect (0, 0, width, height);
    }
    else if ((row & 1) != 0)
    {
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::bgPanel2).withAlpha (0.35f));
        g.fillRect (0, 0, width, height);
    }

    auto area = juce::Rectangle<int> (10, 3, width - 20, height - 6);
    auto badge = area.removeFromRight (plugin.isInstrument ? 42 : 30).reduced (0, 7);
    g.setColour (stemdeck::tokens::c (plugin.isInstrument ? stemdeck::tokens::selected
                                                           : stemdeck::tokens::effects).withAlpha (0.13f));
    g.fillRoundedRectangle (badge.toFloat(), 4.0f);
    g.setColour (stemdeck::tokens::c (plugin.isInstrument ? stemdeck::tokens::selected
                                                           : stemdeck::tokens::effects));
    g.setFont (stemdeck::tokens::technical (8.0f, true));
    g.drawText (plugin.isInstrument ? "INST" : "FX", badge, juce::Justification::centred);

    area.removeFromRight (8);
    g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgPrimary));
    g.setFont (stemdeck::tokens::technical (10.5f, true));
    g.drawFittedText (plugin.name, area.removeFromTop (20),
                      juce::Justification::centredLeft, 1);
    g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgTertiary));
    g.setFont (stemdeck::tokens::technical (8.5f));
    g.drawFittedText (plugin.manufacturerName + u8 (" \xc2\xb7 ") + plugin.pluginFormatName,
                      area, juce::Justification::centredLeft, 1);
}

void MainPluginEditor::listBoxItemDoubleClicked (int row, const juce::MouseEvent&)
{
    if (! juce::isPositiveAndBelow (row, explorePluginIndices.size()))
        return;
    const int pluginIndex = explorePluginIndices[row];
    loadHostPluginToChain (pluginIndex, fxRack.currentChainIndex(), fxRack.currentTargetName());
}

juce::var MainPluginEditor::getDragSourceDescription (const juce::SparseSet<int>& rows)
{
    if (rows.size() <= 0)
        return {};
    const int row = rows[0];
    if (! juce::isPositiveAndBelow (row, explorePluginIndices.size()))
        return {};
    const int pluginIndex = explorePluginIndices[row];
    return stemdeck::drag::makePlugin (pluginIndex,
                                       knownHostPlugins.getReference (pluginIndex).name);
}

void MainPluginEditor::loadHostPluginToChain (int pluginIndex, int chainIndex,
                                               const juce::String& destinationName)
{
    if (! juce::isPositiveAndBelow (pluginIndex, knownHostPlugins.size()))
        return;
    if (! juce::isPositiveAndBelow (chainIndex, (int) HostGraph::Chain::count))
        return;

    const auto pluginName = knownHostPlugins.getReference (pluginIndex).name;
    const auto destination = destinationName.isNotEmpty()
                               ? destinationName : HostGraph::chainName ((HostGraph::Chain) chainIndex);
    pluginHostMessage.setText ("Loading " + pluginName + " -> " + destination,
                               juce::dontSendNotification);
    fxRack.setStatus ("Loading " + pluginName + " -> " + destination);
    processorRef.loadHostPluginToChainAsync (chainIndex, pluginIndex,
        [safe = juce::Component::SafePointer<MainPluginEditor> (this),
         pluginName, destination] (bool ok, juce::String message)
        {
            juce::MessageManager::callAsync ([safe, ok, pluginName, destination, message]
            {
                if (safe == nullptr) return;
                const auto status = ok ? "Loaded " + pluginName + " -> " + destination
                                       : "FX load failed: " + message;
                safe->pluginHostMessage.setText (status, juce::dontSendNotification);
                safe->fxRack.setStatus (ok ? juce::String() : status);
                safe->fxRack.repaint();
            });
        });
}

void MainPluginEditor::runPluginHostScan()
{
    pluginHostMessage.setText (u8 ("Scanning FX defaults\xe2\x80\xa6"), juce::dontSendNotification);
    scanPluginsButton.setEnabled (false);

    uiWorkPool.addJob (std::function<juce::ThreadPoolJob::JobStatus()> (
        [safeThis = juce::Component::SafePointer<MainPluginEditor> (this)]()
        -> juce::ThreadPoolJob::JobStatus
    {
        if (safeThis == nullptr)
            return juce::ThreadPoolJob::jobHasFinished;

        // Discovery runs in the isolated helper, so a broken scanner cannot take
        // down the live audio process.
        auto result = safeThis->processorRef.scanPluginHostDefaultLocations();
        juce::MessageManager::callAsync ([safeThis, result]() mutable
        {
            if (safeThis == nullptr)
                return;

            safeThis->scanPluginsButton.setEnabled (true);
            safeThis->refreshHostPluginChoices();
            juce::String message = "Scanned " + result.scannedFormats.joinIntoString (", ")
                                 + u8 (" \xe2\x80\xa2 known FX: ") + juce::String (result.plugins.size());
            if (! result.blacklistedFiles.isEmpty())
                message += u8 (" \xe2\x80\xa2 blacklisted: ") + juce::String (result.blacklistedFiles.size());
            safeThis->pluginHostMessage.setText (message, juce::dontSendNotification);
        });
        return juce::ThreadPoolJob::jobHasFinished;
    }));
}

void MainPluginEditor::loadSelectedHostPlugin()
{
    const int chainIndex = pluginChainSelector.getSelectedId() - 1;
    const int pluginIndex = pluginSelector.getSelectedId() - 1;
    if (! juce::isPositiveAndBelow (pluginIndex, knownHostPlugins.size()))
    {
        pluginHostMessage.setText ("Pick an FX plugin first", juce::dontSendNotification);
        return;
    }

    loadPluginButton.setEnabled (false);
    pluginHostMessage.setText ("Loading " + pluginSelector.getText() + u8 (" \xe2\x86\x92 ") + pluginChainSelector.getText(), juce::dontSendNotification);
    processorRef.loadHostPluginToChainAsync (chainIndex, pluginIndex,
        [safeThis = juce::Component::SafePointer<MainPluginEditor> (this)] (bool success, juce::String message)
        {
            juce::MessageManager::callAsync ([safeThis, success, message]
            {
                if (safeThis == nullptr)
                    return;
                safeThis->loadPluginButton.setEnabled (true);
                safeThis->pluginHostMessage.setText ((success ? "Loaded: " : "FX load failed: ") + message, juce::dontSendNotification);
            });
        });
}

void MainPluginEditor::showSattariFxMenu()
{
    if (knownHostPlugins.isEmpty())
    {
        runPluginHostScan();
        pluginHostMessage.setText ("Scanning plugins\xe2\x80\xa6 tap SATTARI FX again once done", juce::dontSendNotification);
        return;
    }

    // Curate the Sattari suite from the scanned plugins (name or manufacturer).
    struct Entry { int index; juce::String name; };
    std::vector<Entry> suite;
    for (int i = 0; i < knownHostPlugins.size(); ++i)
    {
        const auto& d = knownHostPlugins.getReference (i);
        if (d.name.startsWithIgnoreCase ("Sattari") || d.manufacturerName.containsIgnoreCase ("Sattari")
            || d.name.equalsIgnoreCase ("AutoPitch") || d.name.containsIgnoreCase ("Morph"))
            suite.push_back ({ i, d.name });
    }
    if (suite.empty())
    {
        pluginHostMessage.setText ("No Sattari plugins found \xe2\x80\x94 check your VST3 folder", juce::dontSendNotification);
        return;
    }

    const int chainIndex = juce::jmax (0, pluginChainSelector.getSelectedId() - 1);
    const auto chainName = pluginChainSelector.getText().isNotEmpty() ? pluginChainSelector.getText()
                                                                      : juce::String ("Channel A Plugin Chain");

    juce::PopupMenu menu;
    menu.addSectionHeader ("Sattari FX  \xe2\x86\x92  " + chainName);
    for (size_t k = 0; k < suite.size(); ++k)
        menu.addItem ((int) k + 1, suite[k].name);
    menu.addSeparator();
    menu.addItem (9000, "Clear " + chainName + " FX");

    stemdeck::inBlocksLook (menu).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (sattariFxButton),
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), suite, chainIndex, chainName] (int r)
        {
            if (safe == nullptr || r == 0) return;
            if (r == 9000)
            {
                safe->closeAllPluginWindows();   // clearing destroys the processors
                safe->processorRef.clearHostPluginChain (chainIndex);
                safe->pluginHostMessage.setText ("Cleared " + chainName + " FX", juce::dontSendNotification);
                return;
            }
            const auto& e = suite[(size_t) (r - 1)];
            safe->pluginHostMessage.setText ("Loading " + e.name + " \xe2\x86\x92 " + chainName, juce::dontSendNotification);
            safe->processorRef.loadHostPluginToChainAsync (chainIndex, e.index,
                [safe, name = e.name, chainName] (bool ok, juce::String msg)
                {
                    juce::MessageManager::callAsync ([safe, ok, name, chainName, msg]
                    {
                        if (safe == nullptr) return;
                        safe->pluginHostMessage.setText (ok ? "Loaded " + name + " on " + chainName
                                                            : "FX load failed: " + msg, juce::dontSendNotification);
                    });
                });
        });
}

void MainPluginEditor::addSattariFxToChain (int chainIndex)
{
    struct Entry { int index; juce::String name; };
    std::vector<Entry> suite;
    for (int i = 0; i < knownHostPlugins.size(); ++i)
    {
        const auto& d = knownHostPlugins.getReference (i);
        // Exclude StemDeck itself — hosting the host inside a chain would recurse/fail.
        if (d.name.equalsIgnoreCase ("Sattari Songboard")
            || d.name.equalsIgnoreCase ("Songboard")
            || d.name.equalsIgnoreCase ("Sattari StemDeck")
            || d.name.equalsIgnoreCase ("StemDeck")) continue;
        if (d.name.startsWithIgnoreCase ("Sattari") || d.manufacturerName.containsIgnoreCase ("Sattari")
            || d.name.equalsIgnoreCase ("AutoPitch") || d.name.containsIgnoreCase ("Morph"))
            suite.push_back ({ i, d.name });
    }

    // First use: scan, then auto-reopen the menu (no confusing "tap again").
    if (suite.empty())
    {
        if (knownHostPlugins.isEmpty() && ! pluginScanInFlight)
        {
            pluginScanInFlight = true;
            pluginHostMessage.setText ("Scanning your plugins\xe2\x80\xa6", juce::dontSendNotification);
            uiWorkPool.addJob (std::function<juce::ThreadPoolJob::JobStatus()> (
                [safe = juce::Component::SafePointer<MainPluginEditor> (this), chainIndex]()
                -> juce::ThreadPoolJob::JobStatus
            {
                if (safe == nullptr) return juce::ThreadPoolJob::jobHasFinished;
                auto res = safe->processorRef.scanSattariPlugins();   // Sattari-only: safe
                juce::MessageManager::callAsync ([safe, chainIndex, n = res.plugins.size(),
                                                  blocked = res.blacklistedFiles]
                {
                    if (safe == nullptr) return;
                    safe->pluginScanInFlight = false;
                    safe->refreshHostPluginChoices();
                    juce::String msg = "Found " + juce::String (n) + " Sattari plugin(s)";
                    if (! blocked.isEmpty()) msg += "  \xe2\x80\xa2  skipped (crashed before): " + blocked.joinIntoString (", ");
                    safe->pluginHostMessage.setText (msg, juce::dontSendNotification);
                    safe->fxRack.setStatus (msg);
                    safe->addSattariFxToChain (chainIndex);   // reopen with results
                });
                return juce::ThreadPoolJob::jobHasFinished;
            }));
            return;
        }
        pluginHostMessage.setText ("No Sattari plugins found \xe2\x80\x94 check your VST3 folder", juce::dontSendNotification);
        return;
    }

    const auto targetName = fxRack.currentChainIndex() == chainIndex
                          ? fxRack.currentTargetName()
                          : HostGraph::chainName ((HostGraph::Chain) chainIndex);
    juce::PopupMenu menu;
    menu.addSectionHeader ("Add FX to " + targetName);
    for (size_t k = 0; k < suite.size(); ++k) menu.addItem ((int) k + 1, suite[k].name);
    stemdeck::inBlocksLook (menu).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&fxRack)
                            .withTargetScreenArea (fxRack.localAreaToGlobal (fxRack.addSlotBounds())),
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), suite, chainIndex, targetName] (int r)
        {
            if (safe == nullptr || r == 0) return;
            const auto& e = suite[(size_t) (r - 1)];
            safe->fxRack.setStatus ("Loading " + e.name + " -> " + targetName);
            safe->processorRef.loadHostPluginToChainAsync (chainIndex, e.index,
                [safe, name = e.name, targetName] (bool ok, juce::String msg)
                {
                    juce::MessageManager::callAsync ([safe, ok, name, targetName, msg]
                    {
                        if (safe == nullptr) return;
                        safe->pluginHostMessage.setText (
                            ok ? "Loaded " + name + " -> " + targetName
                               : "FX load failed: " + msg,
                            juce::dontSendNotification);
                        safe->fxRack.setStatus (ok ? juce::String() : "Failed: " + msg);
                        safe->fxRack.repaint();
                    });
                });
        });
}

void MainPluginEditor::openChainPluginEditor (int chainIndex, int pluginIndex)
{
    auto* proc = processorRef.getChainPluginProcessor (chainIndex, pluginIndex);
    if (proc == nullptr) { pluginHostMessage.setText ("Plugin has no editor", juce::dontSendNotification); return; }

    // Already open? Bring it forward rather than co-owning the same editor object.
    for (auto* w : pluginWindows)
        if (w->ownedProcessor() == proc) { w->toFront (true); return; }

    auto* win = new stemdeck::PluginEditorWindow (*proc, proc->getName(),
        [safe = juce::Component::SafePointer<MainPluginEditor> (this)] (stemdeck::PluginEditorWindow* w)
        {
            juce::MessageManager::callAsync ([safe, w] { if (safe) safe->pluginWindows.removeObject (w); });
        });
    pluginWindows.add (win);
}

MainPluginEditor::~MainPluginEditor()
{
    stopTimer();
    saveSessionOnQuit();
    processorRef.stopLibraryPreview();
    // Background analysis and plugin scans can read processor-owned state. Join
    // them before either the editor or its processor reference can be destroyed.
    uiWorkPool.removeAllJobs (true, -1);
    autosavePool.removeAllJobs (true, 1500);
    for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
    {
        const auto prefix = deckPrefix (d);
        for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
            processorRef.parameters().removeParameterListener (
                prefix + "Stem" + DeckPlayer::stemLaneId (lane) + "Gain", this);
    }
    if (fileBrowser != nullptr)
    {
        fileBrowser->removeListener (this);
        fileBrowser.reset();
    }
    // Deregister the contents client before stopping its TimeSliceThread. Asking
    // the thread to stop while a directory scan remained registered could time
    // out and force-kill it while it owned the client-list mutex; the subsequent
    // DirectoryContentsList destructor then waited on that abandoned mutex.
    if (browserThread.isThreadRunning())
    {
        browserContents.clear();
        browserThread.stopThread (5000);
    }
    setLookAndFeel (nullptr);
}
