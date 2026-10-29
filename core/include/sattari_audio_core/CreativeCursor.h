#pragma once
#include <juce_gui_basics/juce_gui_basics.h>

namespace tcc::ui {
/** Passive app/editor-local decoration. Never replaces a native cursor or grabs input.
    Static drawing honors reduced motion by construction; glyphs supplement color. */
class CreativeCursor final : private juce::MouseListener, private juce::ComponentListener, private juce::FocusChangeListener {
public:
    enum class Cue { idle, recognized, snapped, direction, processing };
    explicit CreativeCursor(juce::Component& owner) : root(owner) {
        halo.setInterceptsMouseClicks(false, false); halo.setAccessible(false);
        toggle.setButtonText("Cursor halo"); toggle.setTitle("Cursor halo");
        toggle.setDescription("Optional pointer halo; native text, slider and resize cursors are preserved");
        toggle.onClick = [this] { enabled = toggle.getToggleState(); hide(); };
        root.addAndMakeVisible(toggle); root.addChildComponent(halo);
        root.addMouseListener(this, true); root.addComponentListener(this);
        juce::Desktop::getInstance().addFocusChangeListener(this);
        componentMovedOrResized(root, true, true);
    }
    ~CreativeCursor() override { juce::Desktop::getInstance().removeFocusChangeListener(this); root.removeMouseListener(this); root.removeComponentListener(this); }
    void setToggleBounds(juce::Rectangle<int> bounds) { toggle.setBounds(bounds); }
    void setCue(Cue cue) { halo.cue=cue; halo.repaint(); }
    void setEnabled(bool value) { enabled=value; toggle.setToggleState(value,juce::dontSendNotification); hide(); }
    static bool accepts(bool enabled, bool mouse, bool nativeArrow, bool fallback) { return enabled && mouse && nativeArrow && !fallback; }
private:
    struct Halo final : juce::Component {
        juce::Point<float> point; Cue cue= Cue::idle;
        void paint(juce::Graphics& g) override {
            g.setColour(findColour(juce::ResizableWindow::backgroundColourId).contrasting(0.8f));
            g.drawEllipse(point.x-13,point.y-13,26,26,1.5f);
            const char* mark=cue==Cue::recognized ? "<>" : cue==Cue::snapped ? "+" : cue==Cue::direction ? "->" : cue==Cue::processing ? "..." : "";
            g.drawText(mark,juce::Rectangle<int>((int)point.x+16,(int)point.y-23,28,18),juce::Justification::centredLeft,false);
        }
    } halo;
    juce::Component& root; juce::ToggleButton toggle; bool enabled=false;
    void hide() { halo.setVisible(false); }
    void track(const juce::MouseEvent& event) {
        auto* target=event.originalComponent; bool fallback=false;
        for(auto* p=target;p!=nullptr;p=p->getParentComponent())
            fallback=fallback || dynamic_cast<juce::TextEditor*>(p)!=nullptr || dynamic_cast<juce::Slider*>(p)!=nullptr || dynamic_cast<juce::ResizableCornerComponent*>(p)!=nullptr || dynamic_cast<juce::ResizableBorderComponent*>(p)!=nullptr || p==&toggle;
        if(!target || !accepts(enabled,event.source.isMouse(),target->getMouseCursor()==juce::MouseCursor::NormalCursor,fallback) || !root.isShowing()) { hide(); return; }
        const auto p=event.getEventRelativeTo(&root).position;
        if(!root.getLocalBounds().reduced(8).toFloat().contains(p)) { hide(); return; }
        halo.point=p; halo.setVisible(true); halo.toFront(false); halo.repaint();
    }
    void globalFocusChanged(juce::Component*) override { hide(); }
    void mouseMove(const juce::MouseEvent& e) override { track(e); }
    void mouseDrag(const juce::MouseEvent& e) override { track(e); }
    void mouseExit(const juce::MouseEvent&) override { hide(); }
    void componentMovedOrResized(juce::Component&,bool,bool) override { halo.setBounds(root.getLocalBounds()); hide(); }
    void componentVisibilityChanged(juce::Component&) override { hide(); }
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CreativeCursor)
};
}
