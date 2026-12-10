// Editor contract for Auto Pitch and POLY (one source, two executables).
//
//   <exe>                     run every check
//   <exe> --shots <dir>       render every workspace at min / default / max size
//   <exe> --paint-cost        time whole-window and per-refresh painting
//   <exe> --inventory         list parameters the editor shows and edits
//
// The checks are behavioural, not structural: a parameter is moved the way a
// host moves it and the visible control must follow; the control is moved the
// way a user moves it and the parameter must follow.
#include "PluginEditor.h"
#include <sattari_audio_core/SattariLogo.h>
#include <algorithm>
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

// Handles: what is painted, not what the layout intends. The bead is the only
// bead-coloured thing in a slider apart from its number, so its pixel count at
// each end of the range must match the count at mid-travel.
bool isBead (juce::Colour p)
{
    const auto near = [] (int a, int b) { return std::abs (a - b) < 14; };
    return p.getAlpha() > 200 && near (p.getRed(), strings::bead.getRed()) && near (p.getGreen(), strings::bead.getGreen()) && near (p.getBlue(), strings::bead.getBlue());
}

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
        const bool fine = s->getProperties()["stringsRole"].toString() == "fine";
        juce::Image image;
        juce::Rectangle<int> bead, beadMiddle;      // in 2x pixels
        const auto paintAt = [&] (double proportion)
        {
            s->setValue (s->proportionOfLengthToValue (proportion), juce::dontSendNotification);
            image = s->createComponentSnapshot (s->getLocalBounds(), false, 2.0f);
            int count = 0;
            bead = {};
            for (int y = 0; y < image.getHeight(); ++y)
                for (int x = 0; x < image.getWidth(); ++x)
                    if (isBead (image.getPixelAt (x, y)) && (s->isRotary() || ! number.contains (x / 2, y / 2)))
                    {
                        ++count;
                        bead = bead.isEmpty() ? juce::Rectangle<int> (x, y, 1, 1) : bead.getUnion ({ x, y, 1, 1 });
                    }
            return count;
        };
        const int middle = paintAt (0.5);
        beadMiddle = bead;
        const int top = paintAt (1.0), bottom = paintAt (0.0);
        check (middle > 40, where + ": no handle found on " + describe (*s));
        check (bottom >= middle * 0.9, where + ": handle cut at the minimum (" + juce::String (bottom) + " of " + juce::String (middle) + " px): " + describe (*s));
        check (top >= middle * 0.9, where + ": handle cut at the maximum (" + juce::String (top) + " of " + juce::String (middle) + " px): " + describe (*s));
        if (! s->isRotary())
        {
            // At 0 the bead sits on the first dot, so its centre is on the line between the
            // dots; pulled furthest, half-way, it must still be touching that line.
            const bool vertical = s->isVertical();
            const int drift = vertical ? std::abs (beadMiddle.getCentreX() - bead.getCentreX()) : std::abs (beadMiddle.getCentreY() - bead.getCentreY());
            const int radius = (vertical ? bead.getWidth() : bead.getHeight()) / 2;
            check (drift > 2 && drift <= radius, where + ": the bead leaves its string by " + juce::String (drift) + " of " + juce::String (radius) + " half-px: " + describe (*s));
        }
        const auto box = s->getTextBoxPosition();
        if (const bool beside = box == juce::Slider::TextBoxRight; (beside || box == juce::Slider::TextBoxBelow) && ! s->isRotary() && ! fine)
        {
            const auto gap = (beside ? number.withX (number.getX() - 4).withWidth (4) : number.withY (number.getY() - 4).withHeight (4)) * 2;
            int painted = 0;
            for (int y = gap.getY(); y < gap.getBottom(); ++y)
                for (int x = gap.getX(); x < gap.getRight(); ++x)
                    if (image.getBounds().contains (x, y) && image.getPixelAt (x, y).getAlpha() > 60) ++painted;
            check (painted == 0, where + ": string runs into its number: " + describe (*s));
        }
        if (fine)
        {
            // The last image is at the minimum: the string must still start and end with the
            // control, with its peg clear of the bead and the bead clear of the name above it.
            int first = image.getWidth(), last = -1;
            for (int y = 40; y < image.getHeight(); ++y)
                for (int x = 0; x < image.getWidth(); ++x)
                    if (image.getPixelAt (x, y).getAlpha() > 120) { first = juce::jmin (first, x); last = juce::jmax (last, x); }
            check (first <= 6 && last >= image.getWidth() - 14, where + ": string out of line with its caption: " + describe (*s));
            check (std::abs (bead.getX() - first) <= 1, where + ": something sticks out past the bead at the minimum: " + describe (*s));
            check (bead.getY() >= 2 * (strings::captionStrip + 4), where + ": the bead at the minimum is " + juce::String (bead.getY() / 2 - strings::captionStrip) + " px under its name: " + describe (*s));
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
        // A busy machine can delay the editor's timers, so wait for the result, not a
        // fixed time. A control that never follows still fails below.
        const auto restored = [&] { return std::all_of (controls.begin(), controls.end(), [&] (auto* c) { return displayed (*c) == before[c]; }); };
        pump (150);
        for (int waited = 150; waited < 3000 && ! restored(); waited += 100) pump (100);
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

juce::Image snapshot (juce::Component& c, juce::Colour under, float scale = 2.0f)
{
    const auto layer = c.createComponentSnapshot (c.getLocalBounds(), false, scale);
    juce::Image flat (juce::Image::ARGB, layer.getWidth(), layer.getHeight(), true);
    juce::Graphics g (flat);
    g.fillAll (under);
    g.drawImageAt (layer, 0, 0);
    return flat;
}

void render (juce::AudioProcessorEditor& editor, const juce::File& file, float scale = 1.0f)
{
    editor.resized();
    const auto image = snapshot (editor, strings::body, scale);
    file.deleteFile();
    juce::FileOutputStream stream (file);
    const bool ok = stream.openedOk() && juce::PNGImageFormat().writeImageToStream (image, stream);
    check (ok, "render " + file.getFileName());
    std::printf ("%s\n", file.getFullPathName().toRawUTF8());
}

// A short song with a real key change, so the KEY tab and the key maps have
// something true to show: C major, then A minor's relative move up to E major.
juce::File writeSong()
{
    const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("strings-shots", ".wav");
    const int rate = 44100, bars = 24;
    juce::AudioBuffer<float> audio (1, rate * 2 * bars);
    audio.clear();
    const int home[4][3] { { 60, 64, 67 }, { 65, 69, 72 }, { 67, 71, 74 }, { 60, 64, 67 } };
    for (int bar = 0; bar < bars; ++bar)
        for (const int note : home[bar % 4])
            for (int h = 1; h <= 4; ++h)
            {
                const double f = 440.0 * std::pow (2.0, ((note + (bar >= bars / 2 ? 4 : 0)) - 69) / 12.0) * h;
                for (int i = 0; i < rate * 2; ++i)
                    audio.addSample (0, bar * rate * 2 + i, (float) (0.10 / h * std::exp (-1.2 * std::fmod (i / (double) rate, 0.5)) * std::sin (juce::MathConstants<double>::twoPi * f * i / rate)));
            }
    auto stream = std::make_unique<juce::FileOutputStream> (file);
    std::unique_ptr<juce::AudioFormatWriter> writer (juce::WavAudioFormat().createWriterFor (stream.get(), rate, 1, 16, {}, 0));
    if (writer != nullptr) { stream.release(); writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples()); }
    return file;
}

// Every control state on one page, drawn by the real look-and-feel.
struct StateSheet final : juce::Component
{
    StateSheet()
    {
        setLookAndFeel (&look);
        setSize (900, 760);
        const char* names[] { "Normal", "Hover", "Pressed", "On", "On, hover", "Unavailable", "On, unavailable" };
        for (int i = 0; i < 7; ++i)
        {
            const auto dress = [i] (juce::Button& b)
            {
                b.setToggleState (i == 3 || i == 4 || i == 6, juce::dontSendNotification);
                if (i == 1 || i == 4) b.setState (juce::Button::buttonOver);
                if (i == 2) b.setState (juce::Button::buttonDown);
                if (i >= 5) b.setEnabled (false);
            };
            auto* button = add (new juce::TextButton (names[i]), { 20 + i * 124, 40, 112, 28 }); dress (*button);
            auto* toggle = add (new juce::ToggleButton (names[i]), { 20 + i * 124, 84, 124, 24 }); dress (*toggle);
            auto* note = add (new NoteButton (i == 1 || i == 2 ? 2 : i == 0 ? 0 : i == 3 ? 9 : i == 4 ? 4 : i == 5 ? 1 : 7), { 44 + i * 124, 126, 48, 48 });
            note->update (9, 1, i != 6, i == 4);
            if (i == 1) note->setState (juce::Button::buttonOver);
            if (i == 2) note->setState (juce::Button::buttonDown);
            auto* s = add (new strings::Slider(), { 20 + i * 124, 206, 112, 40 });
            s->getProperties().set (strings::roleId, "fine");
            s->setSliderStyle (juce::Slider::LinearHorizontal);
            s->setTextBoxStyle (juce::Slider::TextBoxRight, false, strings::valueWidth, strings::captionStrip);
            s->setRange (0.0, 100.0, 1.0);
            s->setValue (i == 0 ? 0.0 : i == 1 ? 8.0 : i == 2 ? 50.0 : i == 3 ? 92.0 : i == 4 ? 100.0 : 35.0);
            if (i == 5) s->setEnabled (false);
            if (i == 6) s->getProperties().set (strings::previewFocusId, true);
            s->sendLookAndFeelChange();
            auto* box = add (new juce::ComboBox(), { 20 + i * 124, 262, 112, 28 });
            box->addItem (i == 5 ? "Unavailable" : "Menu", 1); box->setSelectedId (1); box->setEnabled (i != 5);
            auto* tile = i < 4 ? add (new CharacterTile (names[i == 3 ? 3 : i], "One line about what it does"), { 20 + i * 215, 306, 200, 100 }) : nullptr;
            if (tile != nullptr) dress (*tile);
        }
        entry = add (new juce::TextEditor(), { 620, 470, 120, 24 });
        entry->setFont (strings::font (14.0f));
        entry->setText ("78%");
        typing = add (new strings::Slider(), { 620, 520, 200, 40 });
        typing->getProperties().set (strings::roleId, "fine");
        typing->setSliderStyle (juce::Slider::LinearHorizontal);
        typing->setTextBoxStyle (juce::Slider::TextBoxRight, false, strings::valueWidth, strings::captionStrip);
        typing->setRange (0.0, 10.0, 0.1);
        typing->setValue (4.0);
        typing->sendLookAndFeelChange();
        typing->showTextBox();
    }
    ~StateSheet() override { setLookAndFeel (nullptr); }
    template <typename C> C* add (C* c, juce::Rectangle<int> r) { owned.add (c); addAndMakeVisible (c); c->setBounds (r); return c; }
    void paint (juce::Graphics& g) override
    {
        g.fillAll (strings::body);
        g.setColour (strings::quiet);
        g.setFont (strings::caps (12.0f));
        g.drawText ("BUTTONS, SWITCHES, RING NOTES, SLIDERS (LAST ONE FOCUSED), MENUS, CHARACTER", 20, 10, 800, 18, juce::Justification::centredLeft);
        g.drawText ("RING: ALLOWED, HOVER, PRESSED, ROOT, SUNG, OUTSIDE THE KEY, SKIPPED BY HAND", 20, 180, 800, 18, juce::Justification::centredLeft);
        g.drawText ("OPEN MENU", 20, 430, 300, 18, juce::Justification::centredLeft);
        g.drawText ("TOOLTIP", 320, 430, 200, 18, juce::Justification::centredLeft);
        g.drawText ("TEXT ENTRY", 620, 430, 200, 18, juce::Justification::centredLeft);
        {
            juce::Graphics::ScopedSaveState s (g);
            g.setOrigin (20, 456);
            g.reduceClipRegion (0, 0, 270, 214);
            look.drawPopupMenuBackground (g, 270, 214);
            const auto item = [&] (int y, int h, const char* t, bool sep, bool active, bool high, bool tick, bool sub)
            { look.drawPopupMenuItem (g, { 1, y, 268, h }, sep, active, high, tick, sub, t, {}, nullptr, nullptr); };
            item (4, 27, "Link AutoKey", false, true, false, true, false);
            item (31, 27, "Follow Song Key", false, true, true, false, false);
            item (58, 27, "Highlighted and chosen", false, true, true, true, false);
            item (85, 12, "", true, true, false, false, false);
            item (97, 27, "Set key manually", false, true, false, false, true);
            item (124, 27, "Not available", false, false, false, false, false);
            item (151, 27, "Major", false, true, false, false, false);
            item (178, 27, "Minor", false, true, false, false, false);
        }
        {
            const juce::String tip ("Correction follows the analysed song's scale regions as the transport moves, so a verse and a chorus in different modes are both legal in their own places.");
            const auto r = look.getTooltipBounds (tip, {}, { 0, 0, 900, 760 });
            juce::Graphics::ScopedSaveState s (g);
            g.setOrigin (320, 456);
            g.addTransform (juce::AffineTransform::scale (juce::jmin (1.0f, 280.0f / (float) r.getWidth())));
            g.reduceClipRegion (0, 0, r.getWidth(), r.getHeight());
            look.drawTooltip (g, tip, r.getWidth(), r.getHeight());
        }
    }
    strings::LookAndFeel look;
    juce::OwnedArray<juce::Component> owned;
    juce::TextEditor* entry = nullptr;
    strings::Slider* typing = nullptr;
};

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
            for (const float scale : { 1.0f, 2.0f })
                render (*editor, dir.getChildFile (juce::String (p.isPolyVariant() ? "poly-" : "autopitch-")
                                                   + tab->getButtonText().toLowerCase() + "-" + size.name + (scale > 1.0f ? "@2x" : "") + ".png"), scale);
        }
    }
    // Pages that need a situation: a song on the KEY tab and in the key map, a note
    // skipped by hand, a selected note, the drop invite, a message box, all states.
    const auto name = [&] (const char* what, float scale) { return dir.getChildFile (juce::String (p.isPolyVariant() ? "poly-" : "autopitch-") + what + (scale > 1.0f ? "@2x" : "") + ".png"); };
    const auto both = [&] (const char* what) { for (const float scale : { 1.0f, 2.0f }) render (*editor, name (what, scale), scale); };
    editor->setSize (1120, 820);
    const auto song = writeSong();
    const auto tab = [&] (const char* text) { for (auto* t : tabs (*editor)) if (t->getButtonText() == text) choose (*t); pump (200); };
    p.startKeyMapScan (song);
    for (int i = 0; i < 200 && ! p.getKeyMapStatus().hasMap; ++i) pump (100);
    p.analyseSongFileAsync (song);
    for (int i = 0; i < 300 && ! p.songAnalysisCopy().valid; ++i) pump (100);
    pump (300);
    tab ("KEY"); both ("key-song-default");
    editor->setSize (960, 760); pump (100); both ("key-song-min");
    editor->setSize (1120, 820);
    tab ("ADVANCED"); both ("advanced-keymap-default");
    tab ("DIAL");
    set (p, "enabledNotes", 4095 ^ (1 << 2)); pump (200); both ("dial-note-skipped");
    set (p, "enableCorrection", 0); pump (200); both ("dial-correction-off");
    set (p, "enableCorrection", 1); set (p, "enabledNotes", 4095); pump (200);
    if (! p.isPolyVariant())
    {
        std::vector<juce::Component*> all; collect (*editor, all);
        for (auto* c : all) if (auto* lens = dynamic_cast<PitchLens*> (c))
        {
            for (const auto* t : { "LENS", "EDIT" }) { tab (t); if (lens->numEntries() > 1) { auto edits = p.getPitchEdits(); lens->keyPressed (juce::KeyPress (juce::KeyPress::leftKey)); lens->keyPressed (juce::KeyPress (juce::KeyPress::upKey)); } pump (200);
                                                       both (t[0] == 'L' ? "lens-selected" : "edit-selected"); }
        }
        for (const char* id : { "h1Enable", "h2Enable" }) set (p, id, 1);
        sing (p, head, 1.5, phase, editor.get());
        tab ("EDIT"); both ("edit-harmony");
        tab ("HARMONY"); both ("harmony-on");
    }
    if (auto* target = dynamic_cast<juce::FileDragAndDropTarget*> (editor.get()))
    {
        tab ("DIAL");
        target->fileDragEnter ({}, 0, 0); both ("drop-song"); target->fileDragExit ({});
    }
    song.deleteFile();
    {
        StateSheet sheet;
        for (const float scale : { 1.0f, 2.0f })
        {
            const auto image = snapshot (sheet, strings::body, scale);
            auto file = name ("states", scale); file.deleteFile();
            juce::FileOutputStream stream (file);
            juce::PNGImageFormat().writeImageToStream (image, stream);
        }
        std::unique_ptr<juce::AlertWindow> alert (sheet.look.createAlertWindow ("Could not save preset", "Check that your preset folder is writable and that the disk has free space. Your current settings remain active.",
                                                                                "OK", {}, {}, juce::MessageBoxIconType::WarningIcon, 1, nullptr));
        const auto image = snapshot (*alert, strings::raised, 2.0f);
        auto file = name ("message", 2.0f); file.deleteFile();
        juce::FileOutputStream stream (file);
        juce::PNGImageFormat().writeImageToStream (image, stream);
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

    for (const auto& surface : { strings::body, strings::plot, strings::raised })
    {
        for (const auto& ink : { strings::text, strings::quiet, strings::accent, strings::bead })
            check (contrast (ink, surface) >= 4.5, "text contrast below 4.5:1: " + ink.toString() + " on " + surface.toString());
        check (contrast (strings::line, surface) >= 3.0, "a string at rest is below 3:1 on " + surface.toString());
    }
    check (contrast (strings::body, strings::accent) >= 4.5, "text on a filled note");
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
            if (auto* s = dynamic_cast<juce::Slider*> (c); s != nullptr && s->getProperties()["stringsRole"].toString() == "fine" && s->getWidth() > 0)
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

// --- paint cost ------------------------------------------------------------------
// Records what the editor asks to have repainted, so a refresh can be priced for
// the pixels it really dirties instead of for the whole window.
struct DirtyRecorder final : juce::CachedComponentImage
{
    explicit DirtyRecorder (juce::Component& c) : owner (c) {}
    void paint (juce::Graphics& g) override { owner.paintEntireComponent (g, true); }
    bool invalidateAll() override { dirty = owner.getLocalBounds(); return true; }
    bool invalidate (const juce::Rectangle<int>& r) override { dirty.add (r.getIntersection (owner.getLocalBounds())); return true; }
    void releaseResources() override {}
    juce::Component& owner;
    juce::RectangleList<int> dirty;
};

double median (std::vector<double> v)
{
    if (v.empty()) return 0.0;
    std::sort (v.begin(), v.end());
    return v[v.size() / 2];
}

// Milliseconds of this thread's own work where the system can say, so other programs
// on the machine do not count.
double paintClockMs()
{
   #if JUCE_MAC
    return (double) clock_gettime_nsec_np (CLOCK_THREAD_CPUTIME_ID) * 1.0e-6;
   #else
    return juce::Time::getMillisecondCounterHiRes();
   #endif
}

double timedPaint (juce::Component& c, juce::Image& canvas, float scale, const juce::RectangleList<int>* clip)
{
    const auto start = paintClockMs();
    {
        juce::Graphics g (canvas);
        g.addTransform (juce::AffineTransform::scale (scale));
        if (clip != nullptr) g.reduceClipRegion (*clip);
        c.paintEntireComponent (g, true);
    }
    return paintClockMs() - start;
}

int paintCost()
{
    Processor p; PlayHead head; p.setPlayHead (&head); prepare (p);
    set (p, "keyRoot", 9); set (p, "scale", 1); set (p, "scaleMode", 1);
    if (! p.isPolyVariant()) { set (p, "amount", 0.78f); set (p, "capturePitchEdits", 1); set (p, "usePitchEdits", 1); }
    std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
    editor->setVisible (true);
    auto* recorder = new DirtyRecorder (*editor);
    editor->setCachedComponentImage (recorder);      // takes ownership
    double phase = 0.0;
    sing (p, head, 5.0, phase, editor.get());
    const auto* product = p.isPolyVariant() ? "POLY" : "Auto Pitch";
    for (const auto& size : { juce::Point<int> { 1120, 820 }, { 1600, 1100 } })
    {
        editor->setSize (size.x, size.y);
        for (const float scale : { 1.0f, 2.0f })
        {
            juce::Image canvas (juce::Image::ARGB, juce::roundToInt (size.x * scale), juce::roundToInt (size.y * scale), true);
            for (auto* tab : tabs (*editor))
            {
                choose (*tab);
                sing (p, head, 0.1, phase, editor.get());
                for (int i = 0; i < 4; ++i) timedPaint (*editor, canvas, scale, nullptr);
                std::vector<double> full, live, area;
                for (int i = 0; i < 31; ++i) full.push_back (timedPaint (*editor, canvas, scale, nullptr));
                recorder->dirty.clear();
                for (int i = 0; i < 60; ++i)
                {
                    sing (p, head, 0.0321, phase, nullptr);
                    pump (34);
                    const auto dirty = std::exchange (recorder->dirty, {});
                    double pixels = 0.0;
                    for (const auto& r : dirty) pixels += r.getWidth() * r.getHeight();
                    area.push_back (100.0 * pixels / (size.x * size.y));
                    live.push_back (dirty.isEmpty() ? 0.0 : timedPaint (*editor, canvas, scale, &dirty));
                }
                double meanLive = 0.0, meanArea = 0.0;
                for (size_t i = 0; i < live.size(); ++i) { meanLive += live[i] / live.size(); meanArea += area[i] / area.size(); }
                std::sort (live.begin(), live.end());
                std::printf ("%s,%dx%d,%.0fx,%s,full_median_ms=%.3f,live_mean_ms=%.3f,live_p95_ms=%.3f,live_area_pct=%.1f",
                             product, size.x, size.y, scale, tab->getButtonText().toRawUTF8(), median (full), meanLive, live[live.size() * 95 / 100], meanArea);
                if (tab->getButtonText() == "DIAL")
                {
                    pump (100); recorder->dirty.clear();
                    std::vector<double> drag;
                    std::vector<juce::Component*> all; collect (*editor, all);
                    for (auto* c : all)
                        if (auto* s = dynamic_cast<juce::Slider*> (c); s != nullptr && s->getTitle() == "Amount" && onScreen (*s, *editor))
                            for (int i = 0; i <= 100; ++i)
                            {
                                s->setValue (i * 0.01, juce::dontSendNotification);
                                const auto dirty = std::exchange (recorder->dirty, {});
                                if (! dirty.isEmpty()) drag.push_back (timedPaint (*editor, canvas, scale, &dirty));
                            }
                    std::printf (",amount_drag_median_ms=%.3f", median (drag));
                }
                std::printf ("\n");
            }
        }
    }
    p.setPlayHead (nullptr);
    return 0;
}

// --- the Strings look -------------------------------------------------------------
void checkLook()
{
    Processor p; PlayHead head; p.setPlayHead (&head); prepare (p);
    std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
    editor->setVisible (true);
    pump (150);
    auto& look = dynamic_cast<strings::LookAndFeel&> (editor->getLookAndFeel());
    std::vector<juce::Component*> all; collect (*editor, all);

    // The typeface is ours, embedded, in all three weights, and every control uses it.
    for (const auto weight : { strings::Weight::light, strings::Weight::book, strings::Weight::medium })
        check (strings::font (14.0f, weight).getTypefacePtr()->getName().startsWith ("Jost"), "the embedded typeface loads");
    check (juce::String::fromUTF8 (SattariAutoPitchFonts::OFL_txt, SattariAutoPitchFonts::OFL_txtSize).containsIgnoreCase ("SIL Open Font License"), "its licence is embedded with it");
    for (auto* tab : tabs (*editor))
    {
        choose (*tab);
        for (auto* c : all)
            if (auto* l = dynamic_cast<juce::Label*> (c); l != nullptr && onScreen (*l, *editor) && l->getText().isNotEmpty())
                check (look.getLabelFont (*l).getTypefacePtr()->getName().startsWith ("Jost"), "another typeface on \"" + l->getText() + "\"");
    }
    choose (*tabs (*editor).front());

    // The header carries the real logo.
    for (auto* c : all)
        if (auto* l = dynamic_cast<juce::Label*> (c); l != nullptr && l->getTitle() == (p.isPolyVariant() ? "POLY" : "Auto Pitch"))
        {
            const auto with = snapshot (*l, strings::body);
            juce::Image logo (juce::Image::ARGB, with.getWidth(), with.getHeight(), true);
            {
                juce::Graphics g (logo);
                g.addTransform (juce::AffineTransform::scale (2.0f));
                g.fillAll (strings::body);
                const float h = (float) juce::jmin (26, l->getHeight() - 4);
                sattari::branding::drawLogo (g, { 1.0f, 1.0f, (float) juce::roundToInt (h * 3.693f), (float) l->getHeight() - 2.0f });
            }
            int ink = 0, same = 0;
            for (int y = 0; y < logo.getHeight(); ++y)
                for (int x = 0; x < 2 * 96; ++x)
                    if (logo.getPixelAt (x, y).getBrightness() > 0.7f) { ++ink; if (with.getPixelAt (x, y).getBrightness() > 0.5f) ++same; }
            check (ink > 200 && same > ink * 9 / 10, "the header draws the Sattari logo (" + juce::String (same) + " of " + juce::String (ink) + " px)");
        }

    // Ring notes: a skipped note is readable, and not mistakable for an allowed one.
    const auto parameter = [&] (const char* id, float v) { set (p, id, v); pump (120); };
    parameter ("polyphonic", 0); parameter ("keyRoot", 0); parameter ("scale", 0); parameter ("scaleMode", 0);
    std::map<int, NoteButton*> ring;
    for (auto* c : all) if (auto* n = dynamic_cast<NoteButton*> (c)) ring[(int) ring.size()] = n;
    check (ring.size() == 12, "twelve ring notes");
    struct Look { double letter = 0.0; int accent = 0; };
    const auto read = [&] (NoteButton& n, float scale)
    {
        const auto image = snapshot (n, strings::body, scale);
        const auto mid = image.getBounds().withSizeKeepingCentre (image.getWidth() / 2, image.getHeight() / 3);
        Look result;
        for (int y = 0; y < image.getHeight(); ++y)
            for (int x = 0; x < image.getWidth(); ++x)
            {
                const auto pixel = image.getPixelAt (x, y);
                if (mid.contains (x, y)) result.letter = juce::jmax (result.letter, contrast (pixel, strings::body));
                const auto off = [] (int a, int b) { return std::abs (a - b); };
                if (juce::jmax (off (pixel.getRed(), strings::accent.getRed()), off (pixel.getGreen(), strings::accent.getGreen()), off (pixel.getBlue(), strings::accent.getBlue())) < 12) ++result.accent;
            }
        return result;
    };
    for (const auto& size : { juce::Point<int> { 960, 760 }, { 1600, 1100 } })
        for (const float scale : { 1.0f, 2.0f })
        {
            editor->setSize (size.x, size.y);
            const auto where = size.toString() + " at " + juce::String (scale) + "x";
            const auto allowed = read (*ring[4], scale), outside = read (*ring[1], scale);
            p.parameters().getParameter ("enabledNotes")->setValueNotifyingHost (p.parameters().getParameter ("enabledNotes")->convertTo0to1 (4095 ^ 16)); pump (120);
            const auto skipped = read (*ring[4], scale);
            set (p, "enabledNotes", 4095); pump (120);
            check (outside.letter >= 4.5 && skipped.letter >= 4.5, where + ": skipped note letters " + juce::String (outside.letter, 1) + ":1 and " + juce::String (skipped.letter, 1) + ":1");
            check (allowed.letter >= 7.0, where + ": allowed note letter");
            check (allowed.accent > 40 * scale && outside.accent == 0 && skipped.accent == 0, where + ": only allowed notes are lit ("
                   + juce::String (allowed.accent) + ", " + juce::String (outside.accent) + ", " + juce::String (skipped.accent) + " px)");
        }

    // The broken ring round a note that is not a target: visible, yet far weaker than an allowed one.
    for (const float scale : { 1.0f, 2.0f })
    {
        const auto ringOf = [&] (NoteButton& n)
        {
            const auto image = snapshot (n, strings::body, scale);
            const auto c = image.getBounds().toFloat().getCentre();
            const float radius = 0.5f * (float) image.getWidth() - 2.3f * scale;
            std::vector<double> seen;
            for (int degrees = 0; degrees < 360; degrees += 2)
            {
                double best = 1.0;
                for (float r = radius - 1.5f * scale; r <= radius + 1.5f * scale; r += 0.5f)
                {
                    const float a = juce::degreesToRadians ((float) degrees);
                    best = juce::jmax (best, contrast (image.getPixelAt ((int) (c.x + r * std::sin (a)), (int) (c.y - r * std::cos (a))), strings::body));
                }
                seen.push_back (best);
            }
            std::sort (seen.begin(), seen.end());
            return seen;
        };
        const auto weak = ringOf (*ring[1]), strong = ringOf (*ring[4]);
        double dashes = 0.0, all1 = 0.0, all2 = 0.0;
        const size_t part = weak.size() * 4 / 10;
        for (size_t i = 0; i < weak.size(); ++i) { all1 += weak[i] / weak.size(); all2 += strong[i] / weak.size(); if (i >= weak.size() - part) dashes += weak[i] / part; }
        check (dashes >= 3.0, "skipped ring " + juce::String (dashes, 2) + ":1 at " + juce::String (scale) + "x");
        check (all1 < 0.6 * all2, "a skipped ring is as strong as an allowed one at " + juce::String (scale) + "x: " + juce::String (all1, 2) + " and " + juce::String (all2, 2));
    }

    // A button that can be pressed is a filled plate; one that cannot (FAST in POLY) is hollow.
    int hollow = 0;
    for (auto* tab : tabs (*editor))
    {
        choose (*tab);
        pump (120);
        for (auto* c : all)
            if (auto* b = dynamic_cast<juce::TextButton*> (c); b != nullptr && onScreen (*b, *editor) && b->getProperties()["stringsRole"].toString() != "tab")
            {
                const auto image = b->createComponentSnapshot (b->getLocalBounds(), false, 1.0f);
                const bool filled = image.getPixelAt (4, b->getHeight() / 2).getAlpha() > 100;
                check (filled == b->isEnabled(), b->getButtonText() + (filled ? " looks pressable but is not" : " can be pressed but looks unavailable"));
                if (! b->isEnabled()) ++hollow;
                if (p.isPolyVariant() && b->getButtonText() == "FAST") check (! b->isEnabled() && ! filled, "FAST cannot be changed in POLY");
            }
    }
    check (hollow > 0, "an unavailable button was looked at");
    choose (*tabs (*editor).front());

    // Notes on a lane are as tall at their ends as in the middle.
    {
        const juce::Rectangle<float> r (10.0f, 10.0f, 80.0f, 30.0f);
        const auto shape = strings::span (r);
        for (const float x : { 12.5f, 50.0f, 87.5f })
            check (shape.contains (x, 12.0f) && shape.contains (x, 38.0f), "a note shape tapers at " + juce::String (x));
        PitchLens lens;
        if (! p.isPolyVariant())        // POLY has no Lens
            check (contrast (lens.targetBand, strings::body) >= 3.0 && PitchLens::kTargetBand > 4.0f, "the Target band is visible and no hairline");
        check (contrast (strings::text, lens.targetBand) >= 3.0 && contrast (strings::accent, lens.targetBand) >= 3.0, "both pitch lines show over the Target band");
    }

    // A skipped note still answers when it is sung, and a skipped root is still the root.
    {
        NoteButton a (9), b (9), c (9), plain (4);
        const auto accentPixels = [&] (NoteButton& n) { n.setSize (48, 48); return read (n, 2.0f).accent; };
        a.update (9, 1, false, false); b.update (9, 1, false, true);
        check (accentPixels (a) == 0 && accentPixels (b) > 40, "a skipped note that is sung is lit");
        c.update (9, 1, false, false); plain.update (9, 1, false, false); c.setSize (48, 48); plain.setSize (48, 48);
        const auto at = [] (NoteButton& n) { return contrast (snapshot (n, strings::body).getPixelAt (48, 13), strings::body); };   // the second ring, at the top
        check (at (c) > 2.5 && at (plain) < 1.5, "a skipped root keeps its second ring");
    }

    // The note timeline: a moving playhead repaints two thin strips, an edit all of it,
    // and the same notes again nothing.
    {
        PitchEditTimeline line;
        line.setSize (900, 400);
        line.setVisible (true);
        auto* seen = new DirtyRecorder (line);
        line.setCachedComponentImage (seen);
        std::vector<PitchEditTimeline::Entry> notes (2);
        notes[0].id = 1; notes[0].sourceMidi = notes[0].targetMidi = 60; notes[0].startSec = 0.5; notes[0].endSec = 1.5; notes[0].enabled = true;
        notes[1] = notes[0]; notes[1].id = 2; notes[1].startSec = 2.0; notes[1].endSec = 3.0;
        const auto area = [&] { int sum = 0; for (const auto& r : std::exchange (seen->dirty, {})) sum += r.getWidth() * r.getHeight(); return 100.0 * sum / (900 * 400); };
        line.setData (notes, 1.0);
        check (area() > 99.0, "new notes redraw the timeline");
        line.setData (notes, 1.0);
        check (area() == 0.0, "the same notes redraw nothing");
        line.setData (notes, 1.2);
        const double moved = area();
        check (moved > 0.5 && moved < 5.0, "a moving playhead redraws " + juce::String (moved, 1) + "% of the timeline");
        notes[1].timeOffsetSec = 0.1;
        line.setData (notes, 1.2);
        check (area() > 99.0, "a retimed note redraws the timeline");
    }

    // Correction off: said in the middle of the dial, with nothing lit.
    for (auto* c : all)
        if (auto* dial = dynamic_cast<OneDial*> (c))
        {
            const auto lit = [&]
            {
                const auto image = snapshot (*dial, strings::body, 1.0f);
                const auto middle = image.getBounds().withSizeKeepingCentre (image.getHeight() * 6 / 10, image.getHeight() * 6 / 10);
                int count = 0;
                for (int y = middle.getY(); y < middle.getBottom(); ++y)
                    for (int x = middle.getX(); x < middle.getRight(); ++x)
                    {
                        const auto c1 = image.getPixelAt (x, y), c2 = strings::accent;
                        if (std::abs (c1.getRed() - c2.getRed()) < 12 && std::abs (c1.getGreen() - c2.getGreen()) < 12 && std::abs (c1.getBlue() - c2.getBlue()) < 12) ++count;
                    }
                return count;
            };
            set (p, "enableCorrection", 1); pump (200);
            const int on = lit();
            check (! dial->isOff() && on > 200, "the dial is lit while correcting (" + juce::String (on) + " px)");
            set (p, "enableCorrection", 0); pump (200);
            const int off = lit();
            check (dial->isOff() && off * 5 < on, "the dial goes dark when Correction is off (" + juce::String (off) + " of " + juce::String (on) + " px)");
            bool said = false;
            for (auto* other : all) if (auto* b = dynamic_cast<juce::ToggleButton*> (other)) said = said || b->getButtonText() == "Correction Off";
            check (said, "the switch says Off");
            set (p, "enableCorrection", 1); pump (200);
            check (! dial->isOff(), "the dial comes back");
        }

    // The weave is drawn once per visible change and reused for everything else.
    editor->setSize (1120, 820);
    juce::Slider* amount = nullptr;
    for (auto* c : all) if (auto* s = dynamic_cast<juce::Slider*> (c); s != nullptr && s->getProperties()["stringsRole"].toString() == "dial") amount = s;
    check (amount != nullptr, "the Amount dial");
    if (amount != nullptr)
    {
        juce::Image canvas (juce::Image::ARGB, 1120, 820, true);
        amount->setValue (0.5, juce::dontSendNotification);
        timedPaint (*editor, canvas, 1.0f, nullptr);
        const int before = look.dialWeave().timesDrawn();
        for (int i = 0; i < 20; ++i) timedPaint (*editor, canvas, 1.0f, nullptr);
        check (look.dialWeave().timesDrawn() == before, "repainting does not redraw the weave");
        amount->setValue (0.501, juce::dontSendNotification);
        timedPaint (*editor, canvas, 1.0f, nullptr);
        check (look.dialWeave().timesDrawn() == before, "nor does a change too small to light another line");
        amount->setValue (0.6, juce::dontSendNotification);
        timedPaint (*editor, canvas, 1.0f, nullptr);
        check (look.dialWeave().timesDrawn() == before + 1, "a visible change redraws it once");
    }

    // Redrawing only the changed patch must leave what a full redraw leaves. The two
    // round a few thread edges differently; a missing or stale thread is hundreds of pixels.
    for (const float scale : { 1.0f, 1.5f, 2.0f })
    {
        const auto draw = [&] (strings::Weave& w, float proportion)
        {
            juce::Image image (juce::Image::ARGB, juce::roundToInt (401 * scale), juce::roundToInt (401 * scale), true);
            juce::Graphics g (image);
            g.addTransform (juce::AffineTransform::scale (scale));
            w.paint (g, { 0, 0, 401, 401 }, proportion, -2.5f, 2.5f, strings::accent);
            return image;
        };
        strings::Weave dragged;
        for (const float proportion : { 0.5f, 0.52f, 0.6f, 0.55f, 1.0f, 0.97f, 0.3f, 0.02f, 0.0f, 0.05f, 0.12f, 0.8f, 0.78f })
        {
            strings::Weave fresh;
            const auto a = draw (dragged, proportion), b = draw (fresh, proportion);
            int wrong = 0;
            for (int y = 0; y < a.getHeight(); ++y)
                for (int x = 0; x < a.getWidth(); ++x)
                {
                    const auto p1 = a.getPixelAt (x, y), p2 = b.getPixelAt (x, y);
                    if (juce::jmax (std::abs (p1.getAlpha() - p2.getAlpha()), std::abs (p1.getGreen() * p1.getAlpha() - p2.getGreen() * p2.getAlpha()) / 255) > 16) ++wrong;
                }
            check (wrong <= 3, "a dragged dial differs from a fresh one in " + juce::String (wrong) + " pixels at " + juce::String (proportion) + ", " + juce::String (scale) + "x");
        }
    }

    // Parked: nothing moves, so nothing asks to be painted.
    auto* recorder = new DirtyRecorder (*editor);
    editor->setCachedComponentImage (recorder);
    pump (500);
    for (auto* tab : tabs (*editor))
    {
        choose (*tab);
        pump (400);
        recorder->dirty.clear();
        pump (500);
        check (recorder->dirty.isEmpty(), tab->getButtonText() + " repaints while nothing changes: " + recorder->dirty.getBounds().toString());
    }

    // Singing: the dial page repaints its reading and the sung note, not the dial.
    choose (*tabs (*editor).front());
    double phase = 0.0;
    sing (p, head, 0.5, phase, editor.get());
    recorder->dirty.clear();
    double worst = 0.0;
    for (int i = 0; i < 12; ++i)
    {
        sing (p, head, 0.05, phase, editor.get());
        double pixels = 0.0;
        for (const auto& r : recorder->dirty) pixels += r.getWidth() * r.getHeight();
        worst = juce::jmax (worst, 100.0 * pixels / (editor->getWidth() * editor->getHeight()));
        recorder->dirty.clear();
    }
    check (worst > 0.0, "the dial page follows the singer");
    check (worst < 8.0, "singing repaints " + juce::String (worst, 1) + "% of the dial page at once");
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

    if (argc == 2 && juce::String (argv[1]) == "--paint-cost") return paintCost();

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
    checkLook();
    checkLayoutAndNames();
    checkBindings();
    checkLens();
    checkLifecycle();
    std::printf ("Editor contract (%s): %d checks, %d failures\n",
                 Processor::isPolyVariant() ? "POLY" : "Auto Pitch", checks, failures);
    return failures == 0 ? 0 : 1;
}
