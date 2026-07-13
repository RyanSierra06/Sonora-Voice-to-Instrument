#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "project/Project.h"
#include <vector>
#include <functional>

class HomeSidebar : public juce::Component {
public:
    HomeSidebar();
    ~HomeSidebar() override = default;

    void paint(juce::Graphics& g) override;
    void resized() override;

    // Update recent projects list
    void setRecentProjects(const std::vector<Project>& projects);

    // Callbacks
    std::function<void(const Project&)> onProjectSelected;
    std::function<void(const juce::String&)> onFolderSelected;
    std::function<void()> onTrashSelected;

    // Update trash count badge
    void setTrashCount(int count);

    // Update "All Projects" count badge
    void setAllProjectsCount(int count);

    // Set accent color
    void setAccentColor(juce::Colour color);

    static constexpr int SIDEBAR_WIDTH = 150;

private:
    // === SECTION HEADER ===
    class SectionHeader : public juce::Component {
    public:
        SectionHeader(const juce::String& title);
        void paint(juce::Graphics& g) override;
        void mouseDown(const juce::MouseEvent& e) override;
        void mouseEnter(const juce::MouseEvent&) override { hovering = true; repaint(); }
        void mouseExit(const juce::MouseEvent&) override { hovering = false; repaint(); }

        bool isExpanded() const { return expanded; }
        void setExpanded(bool exp) { expanded = exp; repaint(); }
        std::function<void(bool)> onToggle;

    private:
        juce::String title;
        bool expanded = true;
        bool hovering = false;
    };

    // === SIDEBAR ITEM ===
    class SidebarItem : public juce::Component {
    public:
        SidebarItem(const juce::String& label, const juce::String& icon = "");
        void paint(juce::Graphics& g) override;
        void mouseDown(const juce::MouseEvent& e) override;
        void mouseEnter(const juce::MouseEvent&) override { hovering = true; repaint(); }
        void mouseExit(const juce::MouseEvent&) override { hovering = false; repaint(); }

        void setActive(bool active) { isActive = active; repaint(); }
        void setSecondaryText(const juce::String& text) { secondaryText = text; repaint(); }
        void setAccentColor(juce::Colour color) { accentColor = color; repaint(); }

        std::function<void()> onClick;

    private:
        juce::String label;
        juce::String icon;
        juce::String secondaryText;
        bool hovering = false;
        bool isActive = false;
        juce::Colour accentColor = juce::Colour(0xff4a9eff);
    };

    // === BUTTON ITEM (for actions) ===
    class SidebarButton : public juce::Component {
    public:
        SidebarButton(const juce::String& label, const juce::String& icon = "+");
        void paint(juce::Graphics& g) override;
        void mouseDown(const juce::MouseEvent& e) override;
        void mouseEnter(const juce::MouseEvent&) override { hovering = true; repaint(); }
        void mouseExit(const juce::MouseEvent&) override { hovering = false; repaint(); }

        void setAccentColor(juce::Colour color) { accentColor = color; repaint(); }
        std::function<void()> onClick;

    private:
        juce::String label;
        juce::String icon;
        bool hovering = false;
        juce::Colour accentColor = juce::Colour(0xff4a9eff);
    };

    juce::Colour accentColor = juce::Colour(0xff4a9eff);

    // Sections
    std::unique_ptr<SectionHeader> recentHeader;
    std::unique_ptr<SectionHeader> foldersHeader;

    // Recent project items
    std::vector<std::unique_ptr<SidebarItem>> recentItems;
    std::vector<Project> recentProjects;

    // Folder items
    std::vector<std::unique_ptr<SidebarItem>> folderItems;

    // Trash item
    std::unique_ptr<SidebarItem> trashItem;
    int trashCount = 0;
    int allProjectsCount = 0;

    // Section expansion states
    bool recentExpanded = true;
    bool foldersExpanded = true;

    // Layout
    void updateLayout();

    // Scroll support
    std::unique_ptr<juce::Viewport> viewport;
    std::unique_ptr<juce::Component> contentContainer;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HomeSidebar)
};
