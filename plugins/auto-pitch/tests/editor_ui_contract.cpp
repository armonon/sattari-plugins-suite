// Editor contract for Auto Pitch and POLY (one source, two executables).
//
//   <exe>                     run every check
//   <exe> --shots <dir>       render every workspace at min / default / max size
//   <exe> --inventory         list parameters the editor shows and edits
//
// The checks are behavioural, not structural: a parameter is moved the way a
// host moves it and the visible control must follow; the control is moved the
// way a user moves it and the parameter must follow.
#include "PluginEditor.h"
#include <sattari_audio_core/SattariEditorRender.h>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>

namespace
{
using Processor = SattariAutoPitchAudioProcessor;

int failures = 0, checks = 0;
void check (bool ok, const juce::String& message)
{
    ++checks;
    if (! ok) { ++failures; std::fprintf (stderr, "FAIL: %s\n", message.toRawUTF8()); }
}

void pump (int ms = 100) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }

struct PlayHead final : juce::AudioPlayHead
{
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setTimeInSeconds (seconds);
        info.setTimeInSamples ((juce::int64) std::round (seconds * 48000.0));
        info.setIsPlaying (playing);
        return info;
    }
    double seconds = 0.0;
    bool playing = true;
};

void collect (juce::Component& c, std::vector<juce::Component*>& out)
{
    out.push_back (&c);
    for (auto* child : c.getChildren()) collect (*child, out);
}

bool onScreen (juce::Component& c, juce::Component& editor)
{
    for (auto* p = &c; p != nullptr; p = p->getParentComponent())
    {
        if (p != &editor && ! p->isVisible()) return false;     // a host shows the editor itself
        if (p == &editor)
            return ! editor.getLocalBounds().getIntersection (editor.getLocalArea (&c, c.getLocalBounds())).isEmpty();
    }
    return false;
}

// Controls proper: never the internals of a slider, combo or text box.
bool isControl (juce::Component& c)
{
    if (dynamic_cast<juce::Slider*> (c.getParentComponent()) || dynamic_cast<juce::ComboBox*> (c.getParentComponent()))
        return false;
    return dynamic_cast<juce::Slider*> (&c) || dynamic_cast<juce::ComboBox*> (&c) || dynamic_cast<juce::Button*> (&c);
}

juce::String describe (juce::Component& c)
{
    juce::String s = c.getTitle();
    if (s.isEmpty()) s = c.getComponentID();
    if (s.isEmpty()) if (auto* b = dynamic_cast<juce::Button*> (&c)) s = b->getButtonText();
    if (s.isEmpty()) s = "(unnamed)";
    return s + " @" + c.getBounds().toString();
}

std::vector<juce::TextButton*> tabs (juce::Component& editor)
{
    std::vector<juce::TextButton*> result;
    for (auto* child : editor.getChildren())
        if (auto* b = dynamic_cast<juce::TextButton*> (child); b != nullptr && b->getRadioGroupId() == 77)
            result.push_back (b);
    return result;
}

void choose (juce::TextButton& tab)
{
    tab.setToggleState (true, juce::dontSendNotification);
    if (tab.onClick) tab.onClick();
    pump (90);
}

juce::String displayed (juce::Component& c)
{
    if (auto* s = dynamic_cast<juce::Slider*> (&c)) return juce::String (s->getValue(), 5);
    if (auto* b = dynamic_cast<juce::ComboBox*> (&c)) return b->getText();
    if (auto* t = dynamic_cast<juce::Button*> (&c)) return t->getTitle() + (t->getToggleState() ? " on" : " off");
    return {};
}

std::vector<juce::RangedAudioParameter*> ranged (Processor& p)
{
    std::vector<juce::RangedAudioParameter*> result;
    for (auto* parameter : p.getParameters())
        if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (parameter)) result.push_back (r);
    return result;
}

// A sung line the real detector can follow: harmonic tone, slight vibrato, and
// deliberately off-centre pitches so correction has something to say.
void sing (Processor& p, PlayHead& head, double seconds, double& phase, juce::AudioProcessorEditor* editor)
{
    static const double midi[] { 57.28, 60.0 - 0.22, 62.17, 64.0 - 0.31, 60.2, 57.0 - 0.18 };
    const int block = 512;
    const int blocks = (int) (seconds * 48000.0 / block);
    for (int b = 0; b < blocks; ++b)
    {
        juce::AudioBuffer<float> buffer (2, block);
        juce::MidiBuffer m;
        for (int i = 0; i < block; ++i)
        {
            const double t = head.seconds + i / 48000.0;
            const int step = (int) (t / 0.9);
            const bool gap = std::fmod (t, 0.9) > 0.8;
            const double note = midi[(size_t) (step % 6)] + 0.12 * std::sin (juce::MathConstants<double>::twoPi * 5.2 * t);
            phase += juce::MathConstants<double>::twoPi * 440.0 * std::pow (2.0, (note - 69.0) / 12.0) / 48000.0;
            float v = 0.0f;
            for (int h = 1; h <= 5; ++h) v += (float) (std::sin (phase * h) / (h * h));
            v *= gap ? 0.0f : 0.18f;
            buffer.setSample (0, i, v);
            buffer.setSample (1, i, v);
        }
        p.processBlock (buffer, m);
        head.seconds += block / 48000.0;
        if (editor != nullptr && b % 3 == 0) pump (32);
    }
}

void prepare (Processor& p)
{
    p.setPlayConfigDetails (2, 2, 48000.0, 512);
    p.prepareToPlay (48000.0, 512);
}

void set (Processor& p, const char* id, float real)
{
    if (auto* r = p.parameters().getParameter (id)) r->setValueNotifyingHost (r->convertTo0to1 (real));
}

// --- layout ------------------------------------------------------------------
// Containers hold children; leaf controls and labels must not leave the editor,
// collide, or cut their own text.
void auditLayout (juce::AudioProcessorEditor& editor, const juce::String& where)
{
    std::vector<juce::Component*> all, leaves;
    collect (editor, all);
    for (auto* c : all)
    {
        const bool label = dynamic_cast<juce::Label*> (c) != nullptr
                        && dynamic_cast<juce::Slider*> (c->getParentComponent()) == nullptr
                        && dynamic_cast<juce::ComboBox*> (c->getParentComponent()) == nullptr;
        if ((isControl (*c) || label) && onScreen (*c, editor)) leaves.push_back (c);
    }
    for (auto* c : leaves)
    {
        const auto area = editor.getLocalArea (c, c->getLocalBounds());
        check (editor.getLocalBounds().contains (area), where + ": outside the window: " + describe (*c));
        if (auto* parent = c->getParentComponent())
            check (parent->getLocalBounds().contains (c->getBounds()), where + ": clipped by its panel: " + describe (*c));
        if (isControl (*c))
            check (c->getWidth() >= 14 && c->getHeight() >= 14, where + ": too small to use: " + describe (*c));
        if (auto* l = dynamic_cast<juce::Label*> (c); l != nullptr && l->getText().isNotEmpty())
        {
            const auto font = l->getLookAndFeel().getLabelFont (*l);
            const auto lines = juce::jmax (1, (int) ((float) l->getHeight() / juce::jmax (1.0f, font.getHeight())));
            const float width = juce::GlyphArrangement::getStringWidth (font, l->getText());
            check (width * l->getMinimumHorizontalScale() <= (float) (l->getWidth() * lines),
                   where + ": text cut: \"" + l->getText() + "\" in " + l->getBounds().toString());
        }
        if (auto* s = dynamic_cast<juce::Slider*> (c))
            for (auto* child : s->getChildren())
                if (auto* l = dynamic_cast<juce::Label*> (child))
                    for (const double v : { s->getMinimum(), s->getValue(), s->getMaximum() })
                        check (juce::GlyphArrangement::getStringWidth (l->getLookAndFeel().getLabelFont (*l), s->getTextFromValue (v)) * 0.8f <= (float) l->getWidth(),
                               where + ": value cut: " + s->getTextFromValue (v) + " on " + describe (*s));
        if (auto* b = dynamic_cast<juce::TextButton*> (c); b != nullptr && b->getButtonText().isNotEmpty())
        {
            const auto font = b->getLookAndFeel().getTextButtonFont (*b, b->getHeight());
            check (juce::GlyphArrangement::getStringWidth (font, b->getButtonText()) * 0.8f <= (float) b->getWidth() - 8.0f,
                   where + ": button text cut: " + describe (*b));
        }
    }
    for (size_t i = 0; i < leaves.size(); ++i)
        for (size_t j = i + 1; j < leaves.size(); ++j)
        {
            auto* a = leaves[i];
            auto* b = leaves[j];
            if (a->isParentOf (b) || b->isParentOf (a)) continue;
            // Round controls nest inside each other by design (notes around the
            // dial, caption over a slider's caption strip). Those declare it.
            if ((bool) a->getProperties()["overlapOk"] || (bool) b->getProperties()["overlapOk"]) continue;
            const auto ra = editor.getLocalArea (a, a->getLocalBounds());
            const auto rb = editor.getLocalArea (b, b->getLocalBounds());
            const auto hit = ra.getIntersection (rb);
            check (hit.getWidth() < 2 || hit.getHeight() < 2,
                   where + ": overlap: " + describe (*a) + " / " + describe (*b));
        }
}

// Handles: what is painted, not what the layout intends. The handle is the only
// near-white thing in a slider apart from its number, so its pixel count at each
// end of the range must match the count at mid-travel. Half a handle gives half.
void auditHandles (juce::AudioProcessorEditor& editor, const juce::String& where)
{
    std::vector<juce::Component*> all;
    collect (editor, all);
    for (auto* c : all)
    {
        auto* s = dynamic_cast<juce::Slider*> (c);
        if (s == nullptr || ! onScreen (*s, editor) || s->getSliderStyle() == juce::Slider::IncDecButtons) continue;   // steppers have no handle
        const double value = s->getValue();
        const bool enabled = s->isEnabled();
        s->setEnabled (true);
        const auto number = s->getLookAndFeel().getSliderLayout (*s).textBoxBounds;
        juce::Image image;
        const auto paintAt = [&] (double proportion)
        {
            s->setValue (s->proportionOfLengthToValue (proportion), juce::dontSendNotification);
            image = s->createComponentSnapshot (s->getLocalBounds(), false, 2.0f);
            int count = 0;
            for (int y = 0; y < image.getHeight(); ++y)
                for (int x = 0; x < image.getWidth(); ++x)
                    if (! number.contains (x / 2, y / 2))
                        if (const auto p = image.getPixelAt (x, y); p.getAlpha() > 200 && juce::jmin (p.getRed(), p.getGreen(), p.getBlue()) > 224) ++count;
            return count;
        };
        const int middle = paintAt (0.4), top = paintAt (1.0), bottom = paintAt (0.0);
        check (middle > 40, where + ": no handle found on " + describe (*s));
        check (bottom >= middle * 0.9, where + ": handle cut at the minimum (" + juce::String (bottom) + " of " + juce::String (middle) + " px): " + describe (*s));
        check (top >= middle * 0.9, where + ": handle cut at the maximum (" + juce::String (top) + " of " + juce::String (middle) + " px): " + describe (*s));
        const auto box = s->getTextBoxPosition();
        if (const bool beside = box == juce::Slider::TextBoxRight; (beside || box == juce::Slider::TextBoxBelow) && ! s->isRotary()
                                                                  && s->getProperties()["graphiteRole"].toString() != "fine")
        {
            const auto gap = (beside ? number.withX (number.getX() - 4).withWidth (4) : number.withY (number.getY() - 4).withHeight (4)) * 2;
            int painted = 0;
            for (int y = gap.getY(); y < gap.getBottom(); ++y)
                for (int x = gap.getX(); x < gap.getRight(); ++x)
                    if (image.getBounds().contains (x, y) && image.getPixelAt (x, y).getAlpha() > 60) ++painted;
            check (painted == 0, where + ": track runs into its number: " + describe (*s));
        }
        if (s->getProperties()["graphiteRole"].toString() == "fine")
        {
            // The last image is at the minimum: the track must still start and end with the control.
            int first = image.getWidth(), last = -1;
            for (int y = 40; y < image.getHeight(); ++y)
                for (int x = 0; x < image.getWidth(); ++x)
                    if (image.getPixelAt (x, y).getAlpha() > 120) { first = juce::jmin (first, x); last = juce::jmax (last, x); }
            check (first <= 2 && last >= image.getWidth() - 3, where + ": track out of line with its caption: " + describe (*s));
        }
        s->setValue (value, juce::dontSendNotification);
        s->setEnabled (enabled);
    }
}

void auditAccessibility (juce::AudioProcessorEditor& editor, const juce::String& where)
{
    std::vector<juce::Component*> all;
    collect (editor, all);
    std::map<juce::String, int> names;
    for (auto* c : all)
    {
        if (! isControl (*c) || ! onScreen (*c, editor)) continue;
        auto name = c->getTitle();
        if (name.isEmpty()) if (auto* b = dynamic_cast<juce::Button*> (c)) name = b->getButtonText();
        check (name.isNotEmpty(), where + ": control has no accessible name: " + describe (*c));
        ++names[name];
        // JUCE reports a disabled control as unfocusable, which is what we want.
        check (! c->isEnabled() || c->getWantsKeyboardFocus(), where + ": control cannot take keyboard focus: " + describe (*c));
    }
    for (const auto& [name, count] : names)
        check (count == 1, where + ": accessible name used twice: " + name);
    if (auto traverser = editor.createKeyboardFocusTraverser())
    {
        std::set<juce::Component*> reachable;
        for (auto* c : traverser->getAllComponents (&editor)) reachable.insert (c);
        for (auto* c : all)
            if (isControl (*c) && onScreen (*c, editor) && c->isEnabled())
                check (reachable.count (c) == 1, where + ": Tab never reaches " + describe (*c));
    }
}

// --- parameters <-> controls ---------------------------------------------------
struct Inventory { std::set<juce::String> shown, edited, reachable; };

Inventory inventory (Processor& p, juce::AudioProcessorEditor& editor, bool report)
{
    Inventory inv;
    std::vector<juce::Component*> all, controls;
    collect (editor, all);
    for (auto* c : all) if (isControl (*c) && ! (dynamic_cast<juce::TextButton*> (c) && dynamic_cast<juce::TextButton*> (c)->getRadioGroupId() == 77)) controls.push_back (c);
    std::set<juce::Component*> visibleSomewhere;
    const auto tabList = tabs (editor);
    for (auto* tab : tabList)
    {
        choose (*tab);
        for (auto* c : controls) if (onScreen (*c, editor)) visibleSomewhere.insert (c);
    }
    if (! tabList.empty()) choose (*tabList.front());

    // host -> editor
    for (auto* r : ranged (p))
    {
        std::map<juce::Component*, juce::String> before;
        for (auto* c : controls) before[c] = displayed (*c);
        const float old = r->getValue();
        r->setValueNotifyingHost (old > 0.5f ? 0.0f : 1.0f);
        pump (150);     // two refreshes of the 15 Hz part of the editor
        for (auto* c : controls)
            if (displayed (*c) != before[c])
            {
                inv.shown.insert (r->paramID);
                if (visibleSomewhere.count (c)) inv.reachable.insert (r->paramID);
            }
        r->setValueNotifyingHost (old);
        pump (150);
        for (auto* c : controls)
            if (displayed (*c) != before[c] && report)
                check (false, "automation back to the old value is not reflected: " + r->paramID + " on " + describe (*c));
    }
    // editor -> host
    for (auto* c : controls)
    {
        // Choosing the choice that is already active is rightly a no-op.
        const bool wasOn = (bool) c->getProperties()["parameterButton"] && dynamic_cast<juce::Button*> (c)->getToggleState();
        std::map<juce::String, float> before;
        for (auto* r : ranged (p)) before[r->paramID] = r->getValue();
        auto changed = [&] { for (auto* r : ranged (p)) if (std::abs (r->getValue() - before[r->paramID]) > 1.0e-6f) return true; return false; };
        if (auto* s = dynamic_cast<juce::Slider*> (c))
            s->setValue (s->getValue() > 0.5 * (s->getMinimum() + s->getMaximum()) ? s->getMinimum() : s->getMaximum(), juce::sendNotificationSync);
        else if (auto* b = dynamic_cast<juce::ToggleButton*> (c))
            b->triggerClick();
        else if (auto* t = dynamic_cast<juce::TextButton*> (c); t != nullptr && t->getClickingTogglesState())
            t->triggerClick();
        else if (auto* k = dynamic_cast<juce::Button*> (c); k != nullptr && (bool) k->getProperties()["parameterButton"])
            k->triggerClick();
        else if (auto* m = dynamic_cast<juce::ComboBox*> (c); m != nullptr && m->getNumItems() > 1)
            m->setSelectedItemIndex ((m->getSelectedItemIndex() + 1) % m->getNumItems(), juce::sendNotificationSync);
        else continue;
        pump (40);
        const bool didSomething = changed();
        if (didSomething)
            for (auto* r : ranged (p)) if (std::abs (r->getValue() - before[r->paramID]) > 1.0e-6f) inv.edited.insert (r->paramID);
        if (report && c->isEnabled() && visibleSomewhere.count (c) && ! (bool) c->getProperties()["noParameter"])
            check (didSomething || wasOn, "moving this control changes no parameter: " + describe (*c));
        for (auto* r : ranged (p)) if (std::abs (r->getValue() - before[r->paramID]) > 1.0e-6f) r->setValueNotifyingHost (before[r->paramID]);
        pump (110);
    }
    return inv;
}

void render (juce::AudioProcessorEditor& editor, const juce::File& file)
{
    const bool ok = sattari::test::renderComponentToPng (editor, file);
    check (ok, "render " + file.getFileName());
    std::printf ("%s\n", file.getFullPathName().toRawUTF8());
}

int shots (const juce::File& dir)
{
    dir.createDirectory();
    Processor p;
    PlayHead head;
    p.setPlayHead (&head);
    prepare (p);
    set (p, "keyRoot", 9); set (p, "scale", 1); set (p, "scaleMode", 1);
    if (! p.isPolyVariant()) { set (p, "amount", 0.78f); set (p, "capturePitchEdits", 1); set (p, "usePitchEdits", 1); }
    std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
    pump (150);
    double phase = 0.0;
    sing (p, head, 7.4, phase, editor.get());
    struct Size { const char* name; int w, h; };
    for (const auto& size : { Size { "min", 960, 760 }, Size { "default", 1120, 820 }, Size { "max", 1600, 1100 } })
    {
        editor->setSize (size.w, size.h);
        for (auto* tab : tabs (*editor))
        {
            choose (*tab);
            sing (p, head, 0.12, phase, editor.get());
            render (*editor, dir.getChildFile (juce::String (p.isPolyVariant() ? "poly-" : "autopitch-")
                                               + tab->getButtonText().toLowerCase() + "-" + size.name + ".png"));
        }
    }
    p.setPlayHead (nullptr);
    return failures == 0 ? 0 : 1;
}
double luminance (juce::Colour c)
{
    const auto f = [] (float v) { return v <= 0.03928f ? v / 12.92 : std::pow ((v + 0.055) / 1.055, 2.4); };
    return 0.2126 * f (c.getFloatRed()) + 0.7152 * f (c.getFloatGreen()) + 0.0722 * f (c.getFloatBlue());
}
double contrast (juce::Colour a, juce::Colour b)
{
    const double x = luminance (a), y = luminance (b);
    return (juce::jmax (x, y) + 0.05) / (juce::jmin (x, y) + 0.05);
}

void checkLayoutAndNames()
{
    Processor p; PlayHead head; p.setPlayHead (&head); prepare (p);
    std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
    pump (150);
    double phase = 0.0;
    if (! p.isPolyVariant()) set (p, "capturePitchEdits", 1);
    sing (p, head, 2.0, phase, editor.get());
    for (const auto& size : { juce::Point<int> { 960, 760 }, { 1120, 820 }, { 1600, 1100 }, { 1600, 760 }, { 960, 1100 } })
    {
        editor->setSize (size.x, size.y);
        for (auto* tab : tabs (*editor))
        {
            choose (*tab);
            const auto where = tab->getButtonText() + " " + size.toString();
            auditLayout (*editor, where);
            auditHandles (*editor, where);
            if (size.x == 960 && size.y == 760) auditAccessibility (*editor, where);
        }
    }
    // Again with the other engine mode, Transpose, and a selected note, so the
    // controls those enable are audited as enabled controls too.
    editor->setSize (960, 760);
    for (const auto& state : { std::pair<const char*, float> { "polyphonic", p.isPolyVariant() ? 0.0f : 1.0f }, { "liveMode", 1.0f }, { "xposeMode", 1.0f } })
    {
        set (p, state.first, state.second);
        for (auto* tab : tabs (*editor)) { choose (*tab); auditLayout (*editor, tab->getButtonText() + " " + state.first); auditAccessibility (*editor, tab->getButtonText() + " " + state.first); }
        set (p, state.first, 1.0f - state.second);
    }
    check ((int) tabs (*editor).size() == (p.isPolyVariant() ? 5 : 6), "POLY has no Lens tab; Auto Pitch does");

    const auto accent = editor->getLookAndFeel().findColour (juce::Slider::rotarySliderFillColourId);
    for (const auto& surface : { graphite::background, graphite::panel, graphite::raised })
    {
        for (const auto& ink : { graphite::text, graphite::soft, graphite::muted, accent })
            check (contrast (ink, surface) >= 4.5, "text contrast below 4.5:1: " + ink.toString() + " on " + surface.toString());
    }
    check (contrast (graphite::edge, graphite::panel) >= 2.8 && contrast (graphite::edge, graphite::background) >= 3.0, "control outline contrast");
    check (contrast (graphite::background, accent) >= 4.5, "text on a filled note");
    p.setPlayHead (nullptr);
}

void checkBindings()
{
    Processor p; prepare (p);
    std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
    pump (150);
    // Both engine modes, so controls that one mode disables are exercised in the other.
    Inventory both;
    for (float poly : { 0.0f, 1.0f })
    {
        set (p, "polyphonic", poly); pump (120);
        const auto inv = inventory (p, *editor, true);
        both.shown.insert (inv.shown.begin(), inv.shown.end());
        both.reachable.insert (inv.reachable.begin(), inv.reachable.end());
        both.edited.insert (inv.edited.begin(), inv.edited.end());
    }
    {   // A caption is a name, not part of the slider's track.
        std::vector<juce::Component*> every; collect (*editor, every);
        for (auto* c : every)
            if (auto* s = dynamic_cast<juce::Slider*> (c); s != nullptr && s->getProperties()["graphiteRole"].toString() == "fine" && s->getWidth() > 0)
                check (! s->hitTest (20, 8) && s->hitTest (s->getWidth() / 2, s->getHeight() - 11), "caption click area: " + describe (*s));
    }
    {   // Automation that arrives while a button is disabled shows once it is enabled again.
        std::vector<juce::Component*> every; collect (*editor, every);
        set (p, "polyphonic", 1); pump (150);
        set (p, "liveMode", 1); pump (150);
        set (p, "polyphonic", 0); pump (200);
        for (auto* c : every) if (auto* b = dynamic_cast<juce::Button*> (c)) if (b->getTitle() == "Live mode") check (b->getToggleState(), "a disabled button catches up");
        set (p, "liveMode", 0); pump (150);
    }

    // The key has menus rather than one control per parameter: drive what they call.
    std::vector<juce::Component*> all; collect (*editor, all);
    KeyButton* key = nullptr;
    std::map<juce::String, juce::Button*> source;
    for (auto* c : all)
    {
        if (auto* k = dynamic_cast<KeyButton*> (c)) key = k;
        if (auto* b = dynamic_cast<juce::TextButton*> (c)) source[b->getButtonText()] = b;
    }
    const auto value = [&] (const char* id) { return p.parameters().getRawParameterValue (id)->load(); };
    check (key != nullptr, "key button");
    if (key != nullptr)
    {
        key->onManualKey (3, 3);
        pump (150);
        check (value ("keyRoot") == 3.0f && value ("scaleMode") == 3.0f && value ("scale") == 1.0f, "set key by hand");
        check (key->getTitle().containsIgnoreCase ("D# dorian") && source["Set key"]->getToggleState(), "manual key is displayed");
        source["Auto-detect"]->onClick(); pump (150);
        check (value ("autoKey") > 0.5f && source["Auto-detect"]->getToggleState(), "auto-detect");
        check (key->getDescription().startsWith ("Not detected yet"), "a retained manual key is not called detected: " + key->getDescription());
        source["Follow song"]->onClick(); pump (150);
        check (value ("followSongKey") > 0.5f && value ("autoKey") < 0.5f && source["Follow song"]->getToggleState(), "follow song");
        for (const auto* id : { "keyRoot", "scale", "autoKey", "followSongKey", "scaleMode" }) both.edited.insert (id);
        key->onManualKey (0, 0); pump (150);
        NoteButton* e = nullptr;
        for (auto* c : all) if (auto* n = dynamic_cast<NoteButton*> (c)) if (n->getTitle().startsWith ("E,")) e = n;
        check (e != nullptr && e->getToggleState(), "E is allowed");
        if (e != nullptr)
        {
            e->onPick (4, false); pump (60);
            check (! e->getToggleState() && (juce::roundToInt (value ("enabledNotes")) & 16) == 0, "a ring note can be skipped");
            e->onPick (4, false); pump (60);
            check (e->getToggleState(), "and allowed again");
            e->onPick (4, true); pump (60);
            check (value ("keyRoot") == 4.0f && e->getTitle().contains ("key root"), "the ring sets the root");
        }
    }

    for (auto* r : ranged (p))
        if (both.edited.count (r->paramID) != 0 || both.shown.count (r->paramID) != 0)
        {
            check (both.shown.count (r->paramID) == 1, "automation is not displayed: " + r->paramID);
            check (both.reachable.count (r->paramID) == 1, "its control is on no tab: " + r->paramID);
            check (both.edited.count (r->paramID) == 1, "parameter is displayed but cannot be edited: " + r->paramID);
        }

    // A factory preset, a saved session and an A/B style bulk change all reach the controls.
    auto* factory = [&]() -> juce::ComboBox* { for (auto* c : editor->getChildren()) if (auto* b = dynamic_cast<juce::ComboBox*> (c)) if (b->getTextWhenNothingSelected() == "Factory") return b; return nullptr; }();
    check (factory != nullptr, "factory menu");
    if (factory != nullptr)
    {
        factory->setSelectedItemIndex (factory->getNumItems() > 4 ? 2 : 3, juce::sendNotificationSync);
        pump (150);
        auto matches = [&] (juce::AudioProcessorEditor& e, const juce::String& when)
        {
            std::vector<juce::Component*> all; collect (e, all);
            for (const auto* id : { "speed", "amount", "humanize", "flexTune", "polyHarmony", "hiTrack", "tonalFocus" })
                for (auto* c : all)
                    if (c->getComponentID() == id)
                        if (auto* s = dynamic_cast<juce::Slider*> (c))
                            check (std::abs (s->getValue() - p.parameters().getRawParameterValue (id)->load()) < 0.006, when + " is not shown by " + id);
        };
        matches (*editor, "factory preset");
        juce::MemoryBlock state; p.getStateInformation (state);
        for (const auto* id : { "speed", "amount", "humanize", "flexTune" }) set (p, id, 0.33f);
        pump (100);
        p.setStateInformation (state.getData(), (int) state.getSize());
        pump (150);
        matches (*editor, "restored session");
        editor.reset (p.createEditor());
        pump (150);
        matches (*editor, "reopened editor");
    }
}

void checkLens()
{
    if (Processor::isPolyVariant()) return;
    Processor p; PlayHead head; p.setPlayHead (&head); prepare (p);
    set (p, "capturePitchEdits", 1); set (p, "usePitchEdits", 1);
    std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
    for (auto* tab : tabs (*editor)) if (tab->getButtonText() == "LENS") choose (*tab);
    double phase = 0.0;
    sing (p, head, 4.0, phase, editor.get());
    pump (200);
    std::vector<juce::Component*> all; collect (*editor, all);
    PitchLens* lens = nullptr;
    for (auto* c : all) if (auto* l = dynamic_cast<PitchLens*> (c)) lens = l;
    check (lens != nullptr && lens->tracePoints() > 30, "the lens records the live pitch");
    if (lens == nullptr) return;
    auto edits = p.getPitchEdits();
    check (! edits.empty() && lens->numEntries() == (int) edits.size(), "the lens shows the captured notes");
    if (edits.empty()) return;

    pump (600);     // host stopped: the view is still and can be edited
    const auto rect = lens->entryRect (0);
    const int before = edits[0].targetMidi;
    const float lane = rect.getHeight() + 2.0f;
    auto mouse = [&] (juce::Point<float> at, juce::Point<float> down, int mods, bool dragged)
    {
        return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), at, juce::ModifierKeys (mods), 1, 0, 0, 0, 0,
                                 lens, lens, juce::Time::getCurrentTime(), down, juce::Time::getCurrentTime(), 1, dragged);
    };
    const auto at = rect.getCentre();
    const int left = juce::ModifierKeys::leftButtonModifier;
    lens->mouseDown (mouse (at, at, left, false));
    lens->mouseDrag (mouse (at.translated (0, -lane), at, left, true));
    lens->mouseDrag (mouse (at.translated (0, -2.0f * lane), at, left, true));
    lens->mouseUp (mouse (at.translated (0, -2.0f * lane), at, 0, true));
    check (p.getPitchEdits()[0].targetMidi == before + 2, "dragging a block two lanes up retunes it by two semitones");
    check (p.undoPitchEdit() && p.getPitchEdits()[0].targetMidi == before, "the drag is one undo step");
    pump (150);
    check (lens->keyPressed (juce::KeyPress (juce::KeyPress::downKey)) && p.getPitchEdits()[0].targetMidi == before - 1, "arrow keys retune the selected note");
    check (lens->keyPressed (juce::KeyPress (juce::KeyPress::returnKey)) && ! p.getPitchEdits()[0].enabled, "Return bypasses the selected note");
    check (! lens->keyPressed (juce::KeyPress (juce::KeyPress::spaceKey)), "Space stays with the host");

    // One selection, shown in both note views; a click alone is not an edit.
    PitchEditTimeline* timeline = nullptr;
    for (auto* c : all) if (auto* t = dynamic_cast<PitchEditTimeline*> (c)) timeline = t;
    const auto second = p.getPitchEdits()[1].id;
    while (p.canUndoPitchEdit()) p.undoPitchEdit();
    pump (150);
    const auto r1 = lens->entryRect (1).getCentre();
    const bool redo = p.canRedoPitchEdit();
    lens->mouseDown (mouse (r1, r1, left, false));
    lens->mouseUp (mouse (r1, r1, 0, false));
    check (lens->selectedId() == second && timeline != nullptr && timeline->selectedId() == second, "the Edit timeline shows the Lens selection");
    check (redo && p.canRedoPitchEdit() && ! p.canUndoPitchEdit(), "selecting a note keeps the redo history");

    // The same in the Edit tab: a click on a note or on a note slider's handle is
    // not an edit, and a drag is exactly one.
    for (auto* tab : tabs (*editor)) if (tab->getButtonText() == "EDIT") choose (*tab);
    auto on = [&] (juce::Component& c, juce::Point<float> at, juce::Point<float> down, int mods, bool dragged)
    {
        return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), at, juce::ModifierKeys (mods), 1, 0, 0, 0, 0,
                                 &c, &c, juce::Time::getCurrentTime(), down, juce::Time::getCurrentTime(), 1, dragged);
    };
    if (timeline != nullptr)
    {
        // Find a note the way a user does: click until the timeline selects one.
        juce::Point<float> note;
        const auto wanted = p.getPitchEdits()[0].id;
        for (float y = 20.0f; y < timeline->getHeight() - 20.0f && note.isOrigin(); y += 6.0f)
            for (float x = 46.0f; x < timeline->getWidth() - 46.0f && note.isOrigin(); x += 6.0f)
            {
                timeline->mouseDown (on (*timeline, { x, y }, { x, y }, left, false));
                timeline->mouseDrag (on (*timeline, { x + 1.0f, y }, { x, y }, left, true));
                timeline->mouseUp (on (*timeline, { x + 1.0f, y }, { x, y }, 0, true));
                if (timeline->selectedId() == wanted) note = { x, y };
            }
        check (! note.isOrigin(), "a note can be picked in the Edit timeline");
        check (p.canRedoPitchEdit() && ! p.canUndoPitchEdit(), "clicking notes in Edit keeps Redo and adds no undo step");

        pump (150);
        juce::Slider* amount = nullptr;
        for (auto* c : all) if (auto* s = dynamic_cast<juce::Slider*> (c)) if (s->getTitle() == "Note amount") amount = s;
        check (amount != nullptr && amount->isEnabled(), "the note sliders follow the selection");
        if (amount != nullptr)
        {
            const juce::Point<float> handle ((float) amount->getPositionOfValue (amount->getValue()), amount->getHeight() * 0.5f);
            amount->mouseDown (on (*amount, handle, handle, left, false));
            amount->mouseUp (on (*amount, handle, handle, 0, false));
            check (p.canRedoPitchEdit() && ! p.canUndoPitchEdit(), "clicking a note slider's handle keeps Redo");
        }

        const int was = p.getPitchEdits()[0].targetMidi;
        timeline->mouseDown (on (*timeline, note, note, left, false));
        for (int d = 1; d <= 60; ++d) timeline->mouseDrag (on (*timeline, note.translated (0, (float) -d), note, left, true));
        timeline->mouseUp (on (*timeline, note.translated (0, -60.0f), note, 0, true));
        check (p.getPitchEdits()[0].targetMidi > was && ! p.canRedoPitchEdit(), "dragging in Edit retunes, and replaces Redo");
        check (p.undoPitchEdit() && p.getPitchEdits()[0].targetMidi == was && ! p.canUndoPitchEdit(), "the Edit drag is one undo step");
    }

    // A host that stops leaves its last detector frame published. It must not read as singing.
    auto litNote = [&] { for (auto* c : all) if (auto* n = dynamic_cast<NoteButton*> (c)) if (n->isSung()) return true; return false; };
    for (auto* tab : tabs (*editor)) if (tab->getButtonText() == "DIAL") choose (*tab);
    check (! litNote(), "no note stays lit after processing stops");
    bool lit = false;
    for (int i = 0; i < 12 && ! lit; ++i) { sing (p, head, 0.1, phase, editor.get()); lit = litNote(); }
    check (lit, "the sung note lights while singing");
    {   // Status: every number is named and rounded.
        juce::String status;
        for (auto* c : all) if (auto* l = dynamic_cast<juce::Label*> (c)) if (l->getText().startsWith ("Engine:") || l->getText().startsWith ("Key:")) status << l->getText() << "\n";
        check (status.contains ("Sung pitch: ") && status.contains ("Pitch certainty: ") && status.contains ("Key: "), "status lines are named: " + status);
        editor->setSize (960, 760);
        for (auto* tab : tabs (*editor)) if (tab->getButtonText() == "ADVANCED") choose (*tab);
        int blocks = 0;
        for (auto* c : all) if (auto* l = dynamic_cast<juce::Label*> (c)) if (l->getText().startsWith ("Engine:") || l->getText().startsWith ("Key:"))
        {
            ++blocks;
            check (l->getHeight() >= 17 * 3, "three status lines fit in the smallest window");
        }
        check (blocks == 2, "both status blocks found");
        for (auto* tab : tabs (*editor)) if (tab->getButtonText() == "DIAL") choose (*tab);
        check (! status.containsAnyOf (juce::String::fromUTF8 (".\xc2\xb7")), "status has no raw decimals or stray dots: " + status);
        std::printf ("%s", status.toRawUTF8());
    }
    set (p, "polyphonic", 1); sing (p, head, 0.5, phase, editor.get());
    check (! litNote(), "poly mode never claims a single sung note");
    set (p, "enableCorrection", 0); sing (p, head, 0.5, phase, editor.get());
    check (! litNote(), "nor does bypassed poly");
    set (p, "enableCorrection", 1); set (p, "polyphonic", 0); set (p, "xposeMode", 1); sing (p, head, 0.5, phase, editor.get());
    check (! litNote(), "nor does whole-mix transpose");
    set (p, "xposeMode", 0);
    p.setPlayHead (nullptr);
}

void checkLifecycle()
{
    Processor p; PlayHead head; p.setPlayHead (&head); prepare (p);
    std::map<juce::String, float> before;
    for (auto* r : ranged (p)) before[r->paramID] = r->getValue();
    double phase = 0.0;
    for (int i = 0; i < 40; ++i)
    {
        std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
        const auto t = tabs (*editor);
        if (auto* tab = t[(size_t) i % t.size()]; tab->onClick) { tab->setToggleState (true, juce::dontSendNotification); tab->onClick(); }
        sing (p, head, 0.05, phase, i % 4 == 0 ? editor.get() : nullptr);
    }
    for (auto* r : ranged (p)) check (std::abs (r->getValue() - before[r->paramID]) < 1.0e-6f, "opening and closing the editor changed " + r->paramID);
    p.setPlayHead (nullptr);
}
} // namespace

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    const auto session = "editor-ui-contract-" + juce::String (sattari::xplugin::currentTimeMs());
   #if JUCE_WINDOWS
    _putenv_s ("SATTARI_SESSION_ID", session.toRawUTF8());
   #else
    setenv ("SATTARI_SESSION_ID", session.toRawUTF8(), 1);
   #endif

    if (argc == 3 && juce::String (argv[1]) == "--shots") return shots (juce::File::getCurrentWorkingDirectory().getChildFile (argv[2]));

    if (argc == 2 && juce::String (argv[1]) == "--inventory")
    {
        Processor p; prepare (p);
        std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
        pump (150);
        const auto inv = inventory (p, *editor, false);
        for (auto* r : ranged (p))
            std::printf ("%-24s shown=%d reachable=%d edited=%d\n", r->paramID.toRawUTF8(),
                         (int) inv.shown.count (r->paramID), (int) inv.reachable.count (r->paramID), (int) inv.edited.count (r->paramID));
        return 0;
    }
    if (argc > 1) return 2;
    checkLayoutAndNames();
    checkBindings();
    checkLens();
    checkLifecycle();
    std::printf ("Editor contract (%s): %d checks, %d failures\n",
                 Processor::isPolyVariant() ? "POLY" : "Auto Pitch", checks, failures);
    return failures == 0 ? 0 : 1;
}
