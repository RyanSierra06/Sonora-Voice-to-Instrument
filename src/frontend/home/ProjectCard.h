#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_graphics/juce_graphics.h>
#include "project/Project.h"
#include <functional>
#include <memory>

class ProjectCard : public juce::Component, private juce::Timer {
public:
    ProjectCard(const Project& project);
    ~ProjectCard() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    void mouseEnter(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;

    // Update project data
    void setProject(const Project& project);
    const Project& getProject() const { return project; }

    // Reload thumbnail.png from disk without recreating the card (used after
    // an async save completes for this project). Silent: keeps the current
    // image on screen until the new one is decoded, so there's no placeholder
    // flicker.
    void reloadThumbnailAsync();

    // Apply an already-decoded thumbnail image directly (no disk I/O). Used to
    // refresh the card instantly when leaving the editor, before the background
    // save has written the PNG to disk.
    void setThumbnailImage(const juce::Image& img);

    // Update display stats (trackCount, durationSeconds, bpm, modifiedDate)
    // and repaint, without touching the thumbnail.
    void updateMetadata(const Project& project);

    // Selection state
    void setSelected(bool selected);
    bool isSelected() const { return selected; }

    // List mode (horizontal layout vs grid card)
    void setListMode(bool listMode);
    bool isListMode() const { return listMode; }

    // Accent color for selected state
    void setAccentColor(juce::Colour color);

    // Callbacks
    std::function<void(const Project&)> onDoubleClick;
    std::function<void(const Project&)> onClick;
    std::function<void(const Project&, const juce::Point<int>&)> onRightClick;

    // Card dimensions - sized to fit 2 per row
    static constexpr int CARD_WIDTH = 220;
    static constexpr int CARD_HEIGHT = 185;
    static constexpr int THUMBNAIL_HEIGHT = 105;

private:
    Project project;
    bool hovering = false;
    bool selected = false;
    bool listMode = false;
    juce::Colour accentColor = juce::Colour(0xff4a9eff);  // Default blue

    // Animation support
    float hoverProgress = 0.0f;

    // Load thumbnail async
    void loadThumbnailAsync();

    // Timer for animation updates
    void timerCallback() override;

    // Weak flag to detect if this object has been destroyed
    // Shared with async callbacks to prevent use-after-free
    std::shared_ptr<bool> aliveFlag = std::make_shared<bool>(true);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProjectCard)
};
