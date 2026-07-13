#include "home/HomeSidebar.h"
#include "home/DAWColors.h"

// ============================================================================
// SectionHeader Implementation
// ============================================================================

HomeSidebar::SectionHeader::SectionHeader(const juce::String& t) : title(t) {
    setSize(SIDEBAR_WIDTH, 40);
}

void HomeSidebar::SectionHeader::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();

    // Hover background
    if (hovering) {
        g.setColour(DAWColors::sidebarHover);
        g.fillRect(bounds);
    }

    // Triangle indicator
    float triangleSize = 6.0f;
    float triangleX = 12.0f;
    float triangleY = bounds.getCentreY();

    juce::Path triangle;
    if (expanded) {
        // Pointing down
        triangle.addTriangle(
            triangleX - triangleSize * 0.5f, triangleY - triangleSize * 0.3f,
            triangleX + triangleSize * 0.5f, triangleY - triangleSize * 0.3f,
            triangleX, triangleY + triangleSize * 0.5f
        );
    } else {
        // Pointing right
        triangle.addTriangle(
            triangleX - triangleSize * 0.3f, triangleY - triangleSize * 0.5f,
            triangleX + triangleSize * 0.5f, triangleY,
            triangleX - triangleSize * 0.3f, triangleY + triangleSize * 0.5f
        );
    }

    g.setColour(DAWColors::textDim);
    g.fillPath(triangle);

    // Title text
    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(14.0f).withStyle("bold"));
    g.drawText(title.toUpperCase(), 26, 0, getWidth() - 32, getHeight(),
               juce::Justification::centredLeft);
}

void HomeSidebar::SectionHeader::mouseDown(const juce::MouseEvent&) {
    expanded = !expanded;
    if (onToggle) onToggle(expanded);
    repaint();
}

// ============================================================================
// SidebarItem Implementation
// ============================================================================

HomeSidebar::SidebarItem::SidebarItem(const juce::String& l, const juce::String& i)
    : label(l), icon(i) {
    setSize(SIDEBAR_WIDTH, 28);
}

void HomeSidebar::SidebarItem::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();

    // Background
    if (isActive) {
        g.setColour(accentColor.withAlpha(0.15f));
        g.fillRect(bounds);
        // Left accent border
        g.setColour(accentColor);
        g.fillRect(0.0f, 0.0f, 3.0f, bounds.getHeight());
    } else if (hovering) {
        g.setColour(DAWColors::sidebarHover);
        g.fillRect(bounds);
    }

    float textX = 24.0f;

    // Icon (if present)
    if (icon.isNotEmpty()) {
        g.setColour(isActive ? accentColor : DAWColors::textDim);
        g.setFont(juce::FontOptions().withHeight(12.0f));
        g.drawText(icon, 10, 0, 16, getHeight(), juce::Justification::centred);
    }

    // Label - calculate available width properly to ensure ellipsis truncation
    g.setColour(isActive ? DAWColors::text : (hovering ? DAWColors::text : DAWColors::textSecondary));
    g.setFont(juce::FontOptions().withHeight(12.0f));

    int rightPadding = secondaryText.isEmpty() ? 8 : 54;  // Leave room for secondary text
    int labelWidth = getWidth() - static_cast<int>(textX) - rightPadding;
    g.drawText(label, static_cast<int>(textX), 0, labelWidth, getHeight(),
               juce::Justification::centredLeft, true);

    // Secondary text (e.g., date, track count)
    if (secondaryText.isNotEmpty()) {
        g.setColour(DAWColors::textDim);
        g.setFont(juce::FontOptions().withHeight(10.0f));
        g.drawText(secondaryText, getWidth() - 50, 0, 42, getHeight(),
                   juce::Justification::centredRight);
    }
}

void HomeSidebar::SidebarItem::mouseDown(const juce::MouseEvent&) {
    if (onClick) onClick();
}

// ============================================================================
// SidebarButton Implementation
// ============================================================================

HomeSidebar::SidebarButton::SidebarButton(const juce::String& l, const juce::String& i)
    : label(l), icon(i) {
    setSize(SIDEBAR_WIDTH, 32);
}

void HomeSidebar::SidebarButton::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().reduced(8, 4).toFloat();

    // Button background
    g.setColour(hovering ? DAWColors::buttonHover : DAWColors::button);
    g.fillRoundedRectangle(bounds, 4.0f);

    // Border
    g.setColour(DAWColors::buttonBorder);
    g.drawRoundedRectangle(bounds, 4.0f, 1.0f);

    // Icon
    g.setColour(accentColor);
    g.setFont(juce::FontOptions().withHeight(14.0f).withStyle("bold"));
    g.drawText(icon, static_cast<int>(bounds.getX()), 0, 24, getHeight(),
               juce::Justification::centred);

    // Label
    g.setColour(DAWColors::textSecondary);
    g.setFont(juce::FontOptions().withHeight(11.0f));
    g.drawText(label, static_cast<int>(bounds.getX()) + 20, 0,
               static_cast<int>(bounds.getWidth()) - 24, getHeight(),
               juce::Justification::centredLeft);
}

void HomeSidebar::SidebarButton::mouseDown(const juce::MouseEvent&) {
    if (onClick) onClick();
}

// ============================================================================
// HomeSidebar Implementation
// ============================================================================

HomeSidebar::HomeSidebar() {
    // Create viewport for scrolling
    contentContainer = std::make_unique<juce::Component>();
    viewport = std::make_unique<juce::Viewport>();
    viewport->setViewedComponent(contentContainer.get(), false);
    viewport->setScrollBarsShown(true, false);
    viewport->getVerticalScrollBar().setColour(juce::ScrollBar::thumbColourId, DAWColors::border);
    viewport->getVerticalScrollBar().setColour(juce::ScrollBar::trackColourId, juce::Colours::transparentBlack);
    addAndMakeVisible(viewport.get());

    // Recent Projects section
    recentHeader = std::make_unique<SectionHeader>("Recent");
    recentHeader->onToggle = [this](bool exp) {
        recentExpanded = exp;
        updateLayout();
    };
    contentContainer->addAndMakeVisible(recentHeader.get());

    // Folders section
    foldersHeader = std::make_unique<SectionHeader>("Folders");
    foldersHeader->onToggle = [this](bool exp) {
        foldersExpanded = exp;
        updateLayout();
    };
    contentContainer->addAndMakeVisible(foldersHeader.get());

    // Default folders
    auto allProjectsItem = std::make_unique<SidebarItem>("All Projects");
    allProjectsItem->setActive(true);
    allProjectsItem->onClick = [this]() {
        // Deselect trash
        if (trashItem) trashItem->setActive(false);
        for (auto& item : folderItems) {
            item->setActive(item.get() == folderItems[0].get());
        }
        if (onFolderSelected) onFolderSelected("All");
    };
    contentContainer->addAndMakeVisible(allProjectsItem.get());
    folderItems.push_back(std::move(allProjectsItem));

    // Trash folder
    trashItem = std::make_unique<SidebarItem>("Trash");
    trashItem->onClick = [this]() {
        // Deselect other folders
        for (auto& item : folderItems) {
            item->setActive(false);
        }
        trashItem->setActive(true);
        if (onTrashSelected) onTrashSelected();
    };
    contentContainer->addAndMakeVisible(trashItem.get());

    updateLayout();
}

void HomeSidebar::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();

    // Sidebar background
    g.setColour(DAWColors::sidebar);
    g.fillRect(bounds);

    // Right border
    g.setColour(DAWColors::sidebarDivider);
    g.drawVerticalLine(getWidth() - 1, 0.0f, static_cast<float>(getHeight()));
}

void HomeSidebar::resized() {
    viewport->setBounds(getLocalBounds().reduced(0, 8));
    updateLayout();
}

void HomeSidebar::setRecentProjects(const std::vector<Project>& projects) {
    recentProjects = projects;

    // Clear old items
    for (auto& item : recentItems) {
        contentContainer->removeChildComponent(item.get());
    }
    recentItems.clear();

    // Hide the Recent section completely when there are no projects
    if (projects.empty()) {
        recentExpanded = false;
        recentHeader->setExpanded(false);
        recentHeader->setVisible(false);
    } else {
        recentExpanded = true;
        recentHeader->setExpanded(true);
        recentHeader->setVisible(true);
    }

    // Create new items (max 3)
    int count = std::min(static_cast<int>(projects.size()), 3);
    for (int i = 0; i < count; i++) {
        const auto& project = projects[i];
        auto item = std::make_unique<SidebarItem>(juce::String(project.name));
        item->setSecondaryText(project.modifiedDate.formatted("%b %d"));
        item->setAccentColor(accentColor);

        // Capture project by value for the callback
        Project proj = project;
        item->onClick = [this, proj]() {
            if (onProjectSelected) onProjectSelected(proj);
        };

        contentContainer->addAndMakeVisible(item.get());
        recentItems.push_back(std::move(item));
    }

    updateLayout();
}

void HomeSidebar::updateLayout() {
    int y = 8;
    int width = SIDEBAR_WIDTH - 8;  // Account for scrollbar

    // Recent section - only show if there are projects
    if (recentHeader->isVisible()) {
        recentHeader->setBounds(0, y, width, 40);
        y += 40;

        if (recentExpanded) {
            for (auto& item : recentItems) {
                item->setVisible(true);
                item->setBounds(0, y, width, 28);
                y += 28;
            }
        } else {
            for (auto& item : recentItems) {
                item->setVisible(false);
            }
        }

        y += 8;  // Section spacing
    } else {
        // Hide all recent items when section is hidden
        for (auto& item : recentItems) {
            item->setVisible(false);
        }
    }

    // Folders section
    foldersHeader->setBounds(0, y, width, 40);
    y += 40;

    if (foldersExpanded) {
        for (auto& item : folderItems) {
            item->setVisible(true);
            item->setBounds(0, y, width, 28);
            y += 28;
        }

        // Trash item (always visible when folders expanded)
        if (trashItem) {
            trashItem->setVisible(true);
            trashItem->setBounds(0, y, width, 28);
            y += 28;
        }
    } else {
        for (auto& item : folderItems) {
            item->setVisible(false);
        }
        if (trashItem) {
            trashItem->setVisible(false);
        }
    }

    y += 16;  // Bottom padding

    // Update container size
    contentContainer->setSize(width, y);
}

void HomeSidebar::setTrashCount(int count) {
    trashCount = count;
    if (trashItem) {
        if (count > 0) {
            trashItem->setSecondaryText(juce::String(count));
        } else {
            trashItem->setSecondaryText("");
        }
    }
}

void HomeSidebar::setAllProjectsCount(int count) {
    allProjectsCount = count;
    // folderItems[0] is the "All Projects" item
    if (!folderItems.empty() && folderItems[0]) {
        if (count > 0) {
            folderItems[0]->setSecondaryText(juce::String(count));
        } else {
            folderItems[0]->setSecondaryText("");
        }
    }
}

void HomeSidebar::setAccentColor(juce::Colour color) {
    accentColor = color;

    // Update all recent items
    for (auto& item : recentItems) {
        item->setAccentColor(color);
    }

    // Update all folder items
    for (auto& item : folderItems) {
        item->setAccentColor(color);
    }

    // Update trash item
    if (trashItem) {
        trashItem->setAccentColor(color);
    }

    repaint();
}
