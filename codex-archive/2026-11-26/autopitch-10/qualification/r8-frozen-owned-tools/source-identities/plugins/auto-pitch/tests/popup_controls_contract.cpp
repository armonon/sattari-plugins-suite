#include <CoreFoundation/CoreFoundation.h>
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <sattari_audio_core/SattariEditorRender.h>
#include <cstdio>
#include <memory>

namespace {
int failures = 0, checks = 0;
// Accessibility handlers require a real native window handle in JUCE. Keep
// the editor inside a temporary host peer, as it is inside an actual AU host;
// the menus themselves must remain embedded children, never native windows.
class TestHost final : public juce::Component
{
public:
    TestHost()
    {
        setName ("Auto Pitch popup contract");
        setBounds (40, 40, 1120, 820);
        addToDesktop (juce::ComponentPeer::windowIsTemporary);
        setVisible (true);
    }
    ~TestHost() override { setVisible (false); removeFromDesktop(); }
    void attach (juce::AudioProcessorEditor& editor)
    {
        addAndMakeVisible (editor);
        editor.setTopLeftPosition (0, 0);
        setSize (editor.getWidth(), editor.getHeight());
    }
};
void expect (bool ok, const char* label)
{
    ++checks;
    failures += !ok;
    std::printf ("%s %s\n", ok ? "PASS" : "FAIL", label);
}
template<class Predicate> bool pumpUntil (Predicate ready)
{
    const auto end = juce::Time::getMillisecondCounterHiRes() + 2000.0;
    while (!ready() && juce::Time::getMillisecondCounterHiRes() < end)
    {
        // Service JUCE's native async message source without enabling modal
        // loops in the production JUCE build used by the linked plug-in.
        CFRunLoopRunInMode (kCFRunLoopDefaultMode, 0.01, true);
        juce::Timer::callPendingTimersSynchronously();
    }
    return ready();
}
template<class T, class Predicate> T* find (juce::Component& root, Predicate matches)
{
    if (auto* c = dynamic_cast<T*> (&root); c != nullptr && matches (*c)) return c;
    for (auto* child : root.getChildren())
        if (auto* c = find<T> (*child, matches)) return c;
    return nullptr;
}
juce::Button* setKey (juce::Component& editor)
{
    return find<juce::Button> (editor, [] (auto& b) { return b.getButtonText() == "SET KEY"; });
}
KeyButton* readout (juce::Component& editor)
{
    return find<KeyButton> (editor, [] (auto&) { return true; });
}
juce::ComboBox* source (juce::Component& editor)
{
    return find<juce::ComboBox> (editor, [] (auto& c) {
        for (int i = 0; i < c.getNumItems(); ++i)
            if (c.getItemText (i) == "Alto / Tenor") return true;
        return false;
    });
}
void openReadout (KeyButton& key)
{
    const auto now = juce::Time::getCurrentTime();
    key.mouseDown ({ juce::Desktop::getInstance().getMainMouseSource(), {}, {},
                     1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &key, &key, now, {}, now, 1, false });
}
void press (juce::Component* menu, int key)
{
    if (menu != nullptr) menu->keyPressed (juce::KeyPress (key));
}
void focusItem (juce::Component* menu, const juce::String& title)
{
    // Start keyboard traversal from an explicit accessible item, so the user's
    // actual mouse position cannot change which item the headless test selects.
    bool focused = false;
    if (menu != nullptr)
        for (auto* child : menu->getChildren())
            if (auto* handler = child->getAccessibilityHandler();
                handler != nullptr && handler->getTitle() == title)
                focused = handler->getActions().invoke (juce::AccessibilityActionType::focus);
    expect (focused, "menu item accepts accessible focus");
}
juce::Component* menuIn (juce::Component& editor, const char* label)
{
    auto* menu = juce::Component::getCurrentlyModalComponent();
    const bool valid = menu != nullptr && menu->getName() == "menu"
        && menu->getParentComponent() == &editor && !menu->isOnDesktop()
        && menu->isVisible() && !menu->getBounds().isEmpty()
        && editor.getLocalBounds().contains (menu->getBounds());
    expect (valid, label);
    if (valid)
    {
        int rows = 0;
        bool readable = true;
        const auto font = sattari::brand::font (13.0f);
        for (auto* child : menu->getChildren())
            if (auto* handler = child->getAccessibilityHandler();
                handler != nullptr && handler->getRole() == juce::AccessibilityRole::menuItem)
            {
                ++rows;
                // The renderer reserves at most62px for its two margins,
                // tick/icon, gap and submenu arrow. A full label must fit in
                // the remaining area without shrinking the intended13px font.
                const bool fits = child->getHeight() >= 30
                    && child->getWidth() - 62 >= juce::GlyphArrangement::getStringWidthInt (font, handler->getTitle());
                readable &= fits;
                if (!fits) std::printf ("  clipped row title=%s width=%d height=%d\n",
                    handler->getTitle().toRawUTF8(), child->getWidth(), child->getHeight());
            }
        expect (rows > 0 && readable, "menu rows preserve readable full-size labels");
    }
    return valid ? menu : nullptr;
}
float value (SattariAutoPitchAudioProcessor& p, const char* id)
{
    return p.parameters().getRawParameterValue (id)->load();
}
void set (SattariAutoPitchAudioProcessor& p, const char* id, float v)
{
    auto* param = p.parameters().getParameter (id);
    param->setValueNotifyingHost (param->convertTo0to1 (v));
}
bool drained()
{
    return juce::ModalComponentManager::getInstance()->getNumModalComponents() == 0;
}
void snapshot (juce::Component& editor, const juce::File& folder, const char* name)
{
    if (folder != juce::File())
        expect (sattari::test::renderComponentToPng (editor, folder.getChildFile (name)), "render popup");
}
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juce;
    const auto captures = argc > 1 ? juce::File (juce::String (argv[1])) : juce::File();
    SattariAutoPitchAudioProcessor processor;
    TestHost host;
    std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
    host.attach (*editor);
    expect (editor->getPeer() != nullptr && editor->getWindowHandle() != nullptr,
            "test editor has a native host peer");
    auto* key = readout (*editor);
    auto* setKeyButton = setKey (*editor);
    auto* sourceBox = source (*editor);
    expect (key && setKeyButton && sourceBox, "actual editor controls found");
    if (!key || !setKeyButton || !sourceBox) return 1;

    // Exercise actual menu keyboard dispatch and parameter attachments at both
    // the supported minimum and initial sizes, with no native popup windows.
    for (const int width : { 960, 1120 })
    {
        editor->setSize (width, width == 960 ? 760 : 820);
        host.setSize (editor->getWidth(), editor->getHeight());
        set (processor, "keyRoot", 9); set (processor, "scaleMode", 1);
        setKeyButton->onClick();
        auto* root = menuIn (*editor, "SET KEY parent and bounds");
        snapshot (*editor, captures, width == 960 ? "set-key-min.png" : "set-key.png");
        focusItem (root, "C");
        press (root, juce::KeyPress::rightKey);
        auto* scales = menuIn (*editor, "SET KEY scale submenu parent and bounds");
        expect (scales != root, "SET KEY opens a distinct scale submenu");
        focusItem (scales, "Major");
        press (scales, juce::KeyPress::downKey);
        press (scales, juce::KeyPress::downKey);
        press (scales, juce::KeyPress::returnKey);
        expect (pumpUntil ([&] { return drained() && value (processor, "keyRoot") == 0
            && value (processor, "scaleMode") == 2 && value (processor, "scale") == 2; }),
            "SET KEY keyboard chooses C chromatic");
    }

    set (processor, "keyRoot", 9); set (processor, "scaleMode", 1);
    openReadout (*key);
    auto* combined = menuIn (*editor, "readout menu parent and bounds");
    focusItem (combined, "Set key manually");
    press (combined, juce::KeyPress::rightKey);
    auto* roots = menuIn (*editor, "readout root submenu parent and bounds");
    expect (roots != combined, "readout opens roots");
    focusItem (roots, "C");
    press (roots, juce::KeyPress::rightKey);
    auto* scales = menuIn (*editor, "readout scale submenu parent and bounds");
    expect (scales != roots, "readout opens scales");
    snapshot (*editor, captures, "readout-scales.png");
    focusItem (scales, "Major");
    press (scales, juce::KeyPress::downKey);
    press (scales, juce::KeyPress::downKey);
    press (scales, juce::KeyPress::returnKey);
    expect (pumpUntil ([&] { return drained() && value (processor, "keyRoot") == 0
        && value (processor, "scaleMode") == 2; }), "readout keyboard chooses C chromatic");

    const int nextIndex = (sourceBox->getSelectedItemIndex() + 1) % sourceBox->getNumItems();
    const int nextId = sourceBox->getItemId (nextIndex);
    sourceBox->showPopup();
    auto* sources = menuIn (*editor, "source combo menu parent and bounds");
    snapshot (*editor, captures, "source-combo.png");
    focusItem (sources, sourceBox->getText());
    press (sources, juce::KeyPress::downKey);
    press (sources, juce::KeyPress::returnKey);
    expect (pumpUntil ([&] { return drained() && sourceBox->getSelectedId() == nextId
        && value (processor, "vocalRange") == (float) nextIndex; }),
        "source keyboard selection reaches APVTS");
    editor.reset();

    // Queue a selected result, then delete the owner before async completion.
    // A dangling callback must neither change the surviving processor nor run
    // the readout's client callback. Also exercise close with active submenus.
    for (int kind = 0; kind < 3; ++kind)
    {
        set (processor, "keyRoot", 9); set (processor, "scaleMode", 1);
        const auto oldRange = value (processor, "vocalRange");
        int callbacks = 0;
        editor.reset (processor.createEditor());
        host.attach (*editor);
        if (kind == 0) setKey (*editor)->onClick();
        if (kind == 1)
        {
            auto* button = readout (*editor);
            button->onManualKey = [&] (int, int) { ++callbacks; };
            openReadout (*button);
        }
        if (kind == 2) source (*editor)->showPopup();
        auto* menu = menuIn (*editor, "lifetime test menu embedded");
        juce::Component::SafePointer<juce::Component> weakMenu (menu);
        if (menu) menu->exitModalState (kind == 2 ? 1 : 102);
        editor.reset();
        expect (pumpUntil ([&] { return weakMenu == nullptr && drained(); }) && callbacks == 0
            && value (processor, "keyRoot") == 9 && value (processor, "scaleMode") == 1
            && value (processor, "vocalRange") == oldRange, "queued result safe after editor deletion");
    }
    editor.reset (processor.createEditor());
    host.attach (*editor);
    setKey (*editor)->onClick();
    auto* menu = menuIn (*editor, "close-active root embedded");
    focusItem (menu, "C");
    press (menu, juce::KeyPress::rightKey);
    auto* submenu = menuIn (*editor, "close-active submenu embedded");
    juce::Component::SafePointer<juce::Component> weakRoot (menu), weakSubmenu (submenu);
    editor.reset();
    expect (pumpUntil ([&] { return weakRoot == nullptr && weakSubmenu == nullptr && drained(); }),
            "active menus drain after editor deletion");
    std::printf ("Popup controls: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
