#include <sattari_audio_core/CreativeCursor.h>
#include <cassert>
int main() {
    using Cursor=tcc::ui::CreativeCursor;
    assert(Cursor::accepts(true,true,true,false));
    assert(!Cursor::accepts(false,true,true,false));
    assert(!Cursor::accepts(true,false,true,false));
    assert(!Cursor::accepts(true,true,false,false));
    assert(!Cursor::accepts(true,true,true,true));
    juce::ScopedJuceInitialiser_GUI gui;
    juce::Component owner;
    const auto before=owner.getNumChildComponents();
    {
        Cursor cursor(owner); assert(owner.getNumChildComponents()==before+2);
        cursor.setEnabled(true); cursor.setCue(Cursor::Cue::snapped);
        assert(owner.getMouseCursor()==juce::MouseCursor::NormalCursor);
        cursor.setToggleBounds({0,0,110,24}); owner.setSize(300,200);
    }
    assert(owner.getNumChildComponents()==before);
    return 0;
}
