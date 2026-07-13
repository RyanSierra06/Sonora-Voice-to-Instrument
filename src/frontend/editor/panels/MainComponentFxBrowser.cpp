#include "editor/core/MainComponent.h"
#include "app/ViewManager.h"
#include "project/ProjectManager.h"
#include "common/ColorPalette.h"
#include "common/TitleLogo.h"
#include "editor/effects/FLStudioEffectsDialog.h"
#include "fx/effects/ReverbEffect.h"
#include "fx/effects/DelayEffect.h"
#include "fx/effects/PitchShiftEffect.h"
#include "fx/effects/CompressorEffect.h"
#include "fx/effects/EqualizerEffect.h"
#include "fx/effects/ChorusEffect.h"
#include "fx/effects/DistortionEffect.h"
#include "fx/effects/FilterEffect.h"
#include "fx/effects/LimiterEffect.h"
#include "fx/effects/NoiseGateEffect.h"
#include "fx/CppFxChain.h"
#include <signalsmith-stretch.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <portaudio.h>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <functional>
#include "editor/internal/EditorColors.h"
#include "editor/internal/AudioMath.h"
#include "editor/internal/FadeGeometry.h"
#include "editor/internal/FxNames.h"
#include "editor/internal/DAWLookAndFeel.h"

// ==================== FXClipBrowserPanel (bundled FX clip browser) ====================
// Mirrors InstrumentPickerPanel: non-modal, floats over the track area, dismisses on
// click-off. First click on a row previews the clip (outline + speaker + lit +); clicking the
// per-row + button, or clicking the already-previewing row again, inserts it onto the track and
// closes the menu (reopen the FX browser to add another clip).
MainComponent::FXClipBrowserPanel::FXClipBrowserPanel(MainComponent& parent) : owner(parent) {
    setOpaque(false);
    setInterceptsMouseClicks(true, true);
    accentColor = owner.getAccentColor();

    buildRows();

    list.setModel(this);
    list.setRowHeight(32);
    list.setColour(juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
    list.setColour(juce::ListBox::outlineColourId, juce::Colours::transparentBlack);
    list.getViewport()->setScrollBarThickness(8);
    list.getVerticalScrollBar().setColour(juce::ScrollBar::thumbColourId, accentColor.withAlpha(0.5f));
    list.getVerticalScrollBar().setColour(juce::ScrollBar::trackColourId, juce::Colours::transparentBlack);
    addAndMakeVisible(list);
}

MainComponent::FXClipBrowserPanel::~FXClipBrowserPanel() {
    juce::Desktop::getInstance().removeGlobalMouseListener(this);
}

// Build header + item rows by scanning resources/fxclips/<category>/*.wav. Categories
// are listed in a fixed display order; any folder present but not listed is appended
// under its own name, and the reserved custom/ folder lands at the very bottom as
// "Imported". Drop a WAV into a category folder and it shows up here automatically.
void MainComponent::FXClipBrowserPanel::buildRows() {
    rows.clear();
    struct Cat { const char* folder; const char* label; };
    static const Cat known[] = {
        { "risers",      "Risers" },
        { "uplifters",   "Uplifters" },
        { "downlifters", "Downlifters & Drops" },
        { "impacts",     "Impacts & Booms" },
        { "sweeps",      "Sweeps & Transitions" },
        { "lofi",        "Lo-Fi & Tape" },
        { "electronic",  "Electronic & EDM" },
        { "drones",      "Drones & Atmospheres" },
    };

    juce::File base = owner.resolveResourceDir("fxclips");
    if (!base.isDirectory()) return;

    auto addFolder = [&](const juce::File& dir, const juce::String& label, const juce::String& folderName) {
        auto files = dir.findChildFiles(juce::File::findFiles, false, "*.wav");
        if (files.isEmpty()) return;
        files.sort();
        rows.push_back({ true, label, {}, {} });
        for (const auto& f : files) {
            juce::String rel = folderName + "/" + f.getFileName();
            rows.push_back({ false, prettifyFxName(f.getFileNameWithoutExtension()), rel.toStdString(), rel });
        }
    };

    juce::StringArray seen;
    for (const auto& c : known) {
        juce::File dir = base.getChildFile(c.folder);
        if (dir.isDirectory()) { addFolder(dir, c.label, c.folder); seen.add(c.folder); }
    }
    // Any other category folders the user dropped in. "custom" is reserved for
    // the user section below (case-insensitive: APFS is case-insensitive).
    for (const auto& dir : base.findChildFiles(juce::File::findDirectories, false)) {
        if (!seen.contains(dir.getFileName())
            && !dir.getFileName().equalsIgnoreCase("custom"))
            addFolder(dir, dir.getFileName(), dir.getFileName());
    }

    // User-added FX: resources/fxclips/custom/. Appended last as "Imported", only
    // when it contains WAVs (addFolder no-ops on empty). One level of subfolders
    // is supported so a dropped sample pack keeps its grouping.
    juce::File customDir = base.getChildFile("custom");
    if (customDir.isDirectory()) {
        addFolder(customDir, "Custom", "custom");
        auto subs = customDir.findChildFiles(juce::File::findDirectories, false);
        subs.sort();
        for (const auto& sub : subs)
            addFolder(sub, "Custom - " + sub.getFileName(),
                      "custom/" + sub.getFileName());
    }
}

bool MainComponent::FXClipBrowserPanel::rowEntry(int row, FXClipEntry& out) const {
    if (row < 0 || row >= static_cast<int>(rows.size())) return false;
    const auto& r = rows[static_cast<size_t>(row)];
    if (r.isHeader) return false;
    out = FXClipEntry{ r.key, r.text, r.file };
    return true;
}

void MainComponent::FXClipBrowserPanel::applyWindowBounds() {
    // Same fixed region as the instrument picker, slightly wider for clip labels.
    const int x = 8;
    const int y = TRANSPORT_HEIGHT + TIMELINE_HEIGHT - 16;
    const int w = 340;
    const int h = juce::jmax(0, owner.getHeight() - y - 36);
    setBounds(x, y, w, h);
}

void MainComponent::FXClipBrowserPanel::show() {
    hoveredRow = -1;
    selectedRow = -1;
    accentColor = owner.getAccentColor();
    list.getVerticalScrollBar().setColour(juce::ScrollBar::thumbColourId, accentColor.withAlpha(0.5f));

    buildRows();  // rescan so newly-added clips appear without an app restart

    applyWindowBounds();

    shown = true;
    setVisible(true);
    toFront(false);
    list.updateContent();
    list.getViewport()->setViewPosition(0, 0);
    repaint();

    juce::Desktop::getInstance().removeGlobalMouseListener(this);
    juce::Desktop::getInstance().addGlobalMouseListener(this);
}

void MainComponent::FXClipBrowserPanel::hide() {
    juce::Desktop::getInstance().removeGlobalMouseListener(this);
    owner.player.closePreview();  // tear down the persistent preview stream when the panel closes
    shown = false;
    setVisible(false);
}

bool MainComponent::FXClipBrowserPanel::hitTest(int x, int y) {
    return getLocalBounds().contains(x, y);
}

void MainComponent::FXClipBrowserPanel::mouseDown(const juce::MouseEvent& e) {
    // Ignore clicks on the FX toolbar button so it can toggle us closed itself
    // (otherwise this global listener hides on mouse-down and the button's
    // mouse-up handler would immediately re-open the panel).
    if (e.eventComponent == owner.fxClipsButton.get()) return;

    const bool clickInside = e.eventComponent == this ||
                             (e.eventComponent != nullptr && isParentOf(e.eventComponent));
    if (! clickInside) {
        if (e.mods.isRightButtonDown()) return;
        hide();
    }
}

// Per-row "+" add button shown on the right of every FX row. The SAME rect is used for
// painting (paintListBoxItem), hover detection (mouseMove), and hit-testing (listBoxItemClicked
// / DoubleClicked) so the drawn button and its clickable area never drift out of sync.
static juce::Rectangle<float> fxPlusButtonArea(int width, int height) {
    const float sz = 18.0f;
    return { (float) width - sz - 9.0f, ((float) height - sz) * 0.5f, sz, sz };
}

void MainComponent::FXClipBrowserPanel::mouseMove(const juce::MouseEvent& e) {
    auto listPos = list.getLocalPoint(nullptr, e.getScreenPosition());
    int row = list.getLocalBounds().contains(listPos)
                  ? list.getRowContainingPosition(listPos.x, listPos.y) : -1;
    if (row >= 0 && row < static_cast<int>(rows.size()) && rows[static_cast<size_t>(row)].isHeader)
        row = -1;
    if (row != hoveredRow) {
        int old = hoveredRow;
        hoveredRow = row;
        if (old >= 0) list.repaintRow(old);
        if (hoveredRow >= 0) list.repaintRow(hoveredRow);
    }
}

void MainComponent::FXClipBrowserPanel::paint(juce::Graphics& g) {
    auto b = getLocalBounds().toFloat();
    const float radius = 10.0f;
    g.setColour(DAWColors::panel);
    g.fillRoundedRectangle(b, radius);
    g.setColour(juce::Colour(0x10000000));
    g.fillRoundedRectangle(b.reduced(1.0f), radius - 1.0f);
    g.setColour(DAWColors::border.withAlpha(0.6f));
    g.drawRoundedRectangle(b.reduced(0.5f), radius, 1.0f);
}

void MainComponent::FXClipBrowserPanel::resized() {
    list.setBounds(getLocalBounds().reduced(8));
}

void MainComponent::FXClipBrowserPanel::paintListBoxItem(int rowNumber, juce::Graphics& g,
                                                         int width, int height, bool /*rowIsSelected*/) {
    if (rowNumber < 0 || rowNumber >= static_cast<int>(rows.size())) return;
    const auto& row = rows[static_cast<size_t>(rowNumber)];
    auto area = juce::Rectangle<int>(0, 0, width, height);

    if (row.isHeader) {
        if (rowNumber > 0) {
            g.setColour(juce::Colours::white.withAlpha(0.15f));
            g.drawLine(16.0f, 5.0f, static_cast<float>(width - 16), 5.0f, 1.0f);
        }
        g.setColour(accentColor);
        g.setFont(juce::FontOptions().withHeight(17.0f).withStyle("bold"));
        g.drawText(row.text, area.withTrimmedLeft(16).withTrimmedTop(6),
                   juce::Justification::centredLeft, true);
        return;
    }

    const bool isSelected = (rowNumber == selectedRow);
    const bool isHovered = (rowNumber == hoveredRow);
    auto itemBounds = area.toFloat().reduced(6.0f, 2.0f);
    if (isSelected) {
        g.setColour(accentColor.withAlpha(0.14f).overlaidWith(DAWColors::trackBg.brighter(0.08f)));
        g.fillRoundedRectangle(itemBounds, 6.0f);
        g.setColour(accentColor.withAlpha(0.55f));
        g.drawRoundedRectangle(itemBounds, 6.0f, 1.0f);
    } else if (isHovered) {
        g.setColour(accentColor.withAlpha(0.14f).overlaidWith(DAWColors::trackBg.brighter(0.08f)));
        g.fillRoundedRectangle(itemBounds, 6.0f);
    }

    g.setColour(isSelected ? accentColor.brighter(0.15f) : DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
    // Reserve the right gutter (always) so the label never runs under the + button.
    g.drawText(row.text, area.reduced(28, 0).withTrimmedRight(30), juce::Justification::centredLeft, true);

    // Speaker glyph + sound waves on the previewing row to signal "this is playing".
    if (isSelected) {
        const float x = static_cast<float>(area.getX() + 9);
        // The label text renders just below the row's geometric centre (JUCE centres the
        // full font box, and the line-leading pushes the visible glyphs down), so push the
        // speaker glyph DOWN by half a pixel to sit level with the text.
        const float y = static_cast<float>(area.getCentreY()) + 0.5f;

        // Speaker body: back box + flaring cone as ONE clean filled silhouette
        // (replaces the old rect + two overlapping triangles, which left a seam).
        juce::Path spk;
        spk.startNewSubPath(x,        y - 2.5f);
        spk.lineTo(x + 3.0f, y - 2.5f);
        spk.lineTo(x + 7.0f, y - 6.0f);   // cone mouth top
        spk.lineTo(x + 7.0f, y + 6.0f);   // cone mouth bottom
        spk.lineTo(x + 3.0f, y + 2.5f);
        spk.lineTo(x,        y + 2.5f);
        spk.closeSubPath();
        g.setColour(accentColor);
        g.fillPath(spk);

        // Three ")))" sound-wave arcs emanating from the cone mouth, fading outward.
        // JUCE angles run clockwise from 12 o'clock, so 52deg..128deg traces the
        // right-facing ")" through 3 o'clock.
        const float waveCx = x + 7.5f, waveCy = y;
        const float from = juce::degreesToRadians(52.0f);
        const float to   = juce::degreesToRadians(128.0f);
        const float radii[3]  = { 3.4f, 5.8f, 8.2f };
        const float alphas[3] = { 1.0f, 0.65f, 0.40f };
        for (int i = 0; i < 3; ++i) {
            juce::Path wave;
            wave.addCentredArc(waveCx, waveCy, radii[i], radii[i], 0.0f, from, to, true);
            g.setColour(accentColor.withAlpha(alphas[i]));
            g.strokePath(wave, juce::PathStrokeType(1.1f, juce::PathStrokeType::curved,
                                                    juce::PathStrokeType::rounded));
        }
    }

    // Always-visible "+" add button on the far right of every clip row: click it to add this
    // FX to the track. Styled like the app's dark buttons so it stays quiet; it only lights up
    // with the accent colour when the cursor is over the + itself (clear hover target).
    auto pb = fxPlusButtonArea(width, height);
    // While nothing is previewing yet, the + lights up on hover (shows the add affordance).
    // Once a row is previewing, ONLY that row keeps a lit + ; hovering the others gives them
    // just the ghost row highlight, not a lit +.
    const bool plusHot = (selectedRow < 0) ? isHovered : isSelected;
    if (plusHot) {
        g.setColour(accentColor.withAlpha(0.30f));
        g.fillEllipse(pb.expanded(2.5f));            // soft accent glow ring
        g.setColour(accentColor);
        g.fillEllipse(pb);
    } else {
        g.setColour(DAWColors::button);              // #252525, matches the app's dark buttons
        g.fillEllipse(pb);
        g.setColour(DAWColors::buttonBorder.withAlpha(0.8f));
        g.drawEllipse(pb, 1.0f);
    }
    g.setColour(plusHot ? juce::Colours::white : DAWColors::textDim);
    const float cx = pb.getCentreX(), cy = pb.getCentreY(), arm = 4.0f, th = 1.8f;
    g.fillRect(cx - arm, cy - th * 0.5f, arm * 2.0f, th);   // horizontal bar of +
    g.fillRect(cx - th * 0.5f, cy - arm, th, arm * 2.0f);   // vertical bar of +
}

void MainComponent::FXClipBrowserPanel::listBoxItemClicked(int row, const juce::MouseEvent& e) {
    FXClipEntry entry;
    if (!rowEntry(row, entry)) return;  // headers / out-of-range
    // e is the RowComponent's own event: e.position is row-local and e.eventComponent->getWidth()
    // matches the width passed to paintListBoxItem, so this hit-tests the painted + exactly.
    const int w = (e.eventComponent != nullptr) ? e.eventComponent->getWidth() : list.getWidth();
    const bool onPlus = fxPlusButtonArea(w, list.getRowHeight()).contains(e.position);

    // Click the + OR click the already-previewing row again -> place it on the track and close
    // the menu (reopen the FX browser to add another clip). That's two deliberate presses (no
    // fast double-click needed); a fast double-click still adds exactly once because the 2nd
    // mouse-down on a selected row defers to mouse-up, which lands here with row == selectedRow.
    if (onPlus || row == selectedRow) {
        owner.insertFXClip(entry);
        hide();
        return;
    }

    selectedRow = row;               // first press: preview / hear it
    list.repaint();
    owner.previewFXClip(entry);
}

// Decode a bundled FX clip once and cache it (keyed by relative path). Returns a ref to the
// cached samples (empty vector if the file is missing/unreadable).
const std::vector<float>& MainComponent::fxClipSamples(const FXClipEntry& entry) {
    std::string key = entry.file.toStdString();
    auto it = fxClipCache.find(key);
    if (it != fxClipCache.end())
        return it->second;
    juce::File f = resolveResourceFile("fxclips/" + entry.file);
    std::vector<float> samples = f.existsAsFile() ? loadAudioFileToMono44k(f) : std::vector<float>{};
    return fxClipCache.emplace(std::move(key), std::move(samples)).first->second;
}

void MainComponent::previewFXClip(const FXClipEntry& entry) {
    const std::vector<float>& samples = fxClipSamples(entry);  // cached; instant on repeat
    if (samples.empty()) {
        statusLabel->setText("Could not load: " + entry.label, juce::dontSendNotification);
        return;
    }
    player.previewClip(samples);  // cheap buffer swap on the persistent preview stream
}

void MainComponent::insertFXClip(const FXClipEntry& entry) {
    player.stopPreview();
    const std::vector<float>& cached = fxClipSamples(entry);
    if (cached.empty()) {
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,
            "Add Clip Error", "Could not load bundled clip: " + entry.label);
        return;
    }
    // The clip's identity badge shows the effect's own name (Title Case, already
    // prettified in buildRows -> entry.label). Pass it as both the clip name and the
    // serialized fxLabel the badge reads.
    std::vector<float> copy = cached;  // insertClipFromSamples moves; keep the cache intact
    insertClipFromSamples(std::move(copy), entry.label, /*isFxClip=*/true, /*fxLabel=*/entry.label);
}
