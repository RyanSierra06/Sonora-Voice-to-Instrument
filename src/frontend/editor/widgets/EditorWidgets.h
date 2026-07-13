#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <string>
#include <vector>
#include <functional>

// Shared instrument list — single source of truth, iterated by both the track combo
// and the non-modal InstrumentPickerPanel. `label` is the display string (already
// "… (VST)" / "Voice (Original)"); `key` is the backend instrument key.
struct InstrumentEntry   { std::string key; juce::String label; };
struct InstrumentSection { juce::String heading; std::vector<InstrumentEntry> entries; };
const std::vector<InstrumentSection>& instrumentCatalog();

// User-added instruments, scanned from resources/instruments/custom/
// at CALL time (fresh on every menu open, so drop-ins appear without a restart).
// heading = "Custom"; entries is empty when the folder is absent or has
// no valid instruments — callers then append nothing and the menu is unchanged.
// Keys are "custom:<FolderName>" and resolve in the Python registry's custom:
// branch (pipeline/instruments/resolvers.py), which scans the same folder.
InstrumentSection customInstrumentSection();

// One built-in FX clip. `label` is the display string, `file` a path relative to
// resources/fxclips/ (e.g. "risers/airiser.wav"). The FXClipBrowserPanel builds
// these by scanning the resources/fxclips/<category>/ folders at startup, so the
// library is data-driven (drop a WAV in a category folder and it appears).
struct FXClipEntry { std::string key; juce::String label; juce::String file; };

// ComboBox that shows our custom non-modal picker instead of JUCE's modal popup.
// We hijack mouseDown (not showPopup) and defer via callAsync so JUCE's own modal
// dismissal can run first — and so we never get stuck in ComboBox's `menuActive`
// state (showPopup would set it and never clear it without a real modal menu).
class InstrumentComboBox : public juce::ComboBox {
public:
    using juce::ComboBox::ComboBox;
    std::function<void()> onOpenRequested;
    void mouseDown(const juce::MouseEvent& e) override {
        if (! isEnabled() || e.mods.isPopupMenu()) return;
        juce::Component::SafePointer<InstrumentComboBox> self(this);
        juce::MessageManager::callAsync([self] {
            if (self != nullptr && self->onOpenRequested) self->onOpenRequested();
        });
    }
};

// ComboBox that repaints on hover. juce::ComboBox doesn't repaint on
// mouseEnter/mouseExit (its default look has no hover state), but our styled
// LookAndFeel does — without these repaints the accent hover gets stuck on,
// lags, or paints highlighted when it shouldn't.
class HoverComboBox : public juce::ComboBox {
public:
    using juce::ComboBox::ComboBox;
    void mouseEnter(const juce::MouseEvent& e) override { juce::ComboBox::mouseEnter(e); repaint(); }
    void mouseExit(const juce::MouseEvent& e) override  { juce::ComboBox::mouseExit(e);  repaint(); }
};
