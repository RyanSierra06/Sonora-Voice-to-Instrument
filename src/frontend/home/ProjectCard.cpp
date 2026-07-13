#include "home/ProjectCard.h"
#include "project/ProjectManager.h"
#include "home/DAWColors.h"

namespace {
    // Shared, bounded pool for decoding card thumbnail PNGs: a small fixed pool keeps a couple
    // of decodes in flight and queues the rest, so opening a home screen with many projects
    // doesn't thrash the disk with one thread per card.
    juce::ThreadPool& thumbnailLoadPool() {
        static juce::ThreadPool pool { 3 };
        return pool;
    }
}

ProjectCard::ProjectCard(const Project& proj) : project(proj) {
    setSize(CARD_WIDTH, CARD_HEIGHT);
    loadThumbnailAsync();
}

ProjectCard::~ProjectCard() {
    // Signal to any running async callbacks that this object is being destroyed
    *aliveFlag = false;
}

void ProjectCard::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();

    // === ANIMATED BACKGROUND ===
    juce::Colour bgColor;
    if (selected) {
        bgColor = DAWColors::cardSelected;
    } else {
        bgColor = DAWColors::cardBg.interpolatedWith(DAWColors::cardHover, hoverProgress);
    }

    // Subtle gradient for depth
    juce::ColourGradient bgGradient(
        bgColor.brighter(0.03f), bounds.getX(), bounds.getY(),
        bgColor.darker(0.02f), bounds.getX(), bounds.getBottom(),
        false
    );
    g.setGradientFill(bgGradient);
    g.fillRoundedRectangle(bounds, 4.0f);

    // === ANIMATED BORDER ===
    if (selected) {
        g.setColour(accentColor);
        g.drawRoundedRectangle(bounds.reduced(1.0f), 4.0f, 2.0f);
    } else {
        auto borderColor = DAWColors::cardBorder.interpolatedWith(
            DAWColors::cardBorder.brighter(0.3f), hoverProgress);
        g.setColour(borderColor);
        g.drawRoundedRectangle(bounds.reduced(0.5f), 4.0f, 1.0f);
    }

    if (listMode) {
        // === LIST MODE: Horizontal layout ===
        auto contentBounds = bounds.reduced(8.0f);
        float thumbnailSize = (contentBounds.getHeight() - 4.0f) * 1.8f;  // Larger thumbnail (1.8x height)

        // Thumbnail on the left
        auto thumbnailBounds = contentBounds.removeFromLeft(thumbnailSize).reduced(2.0f);

        if (project.thumbnailLoaded && project.thumbnail.isValid()) {
            g.saveState();
            juce::Path clipPath;
            clipPath.addRoundedRectangle(thumbnailBounds, 4.0f);
            g.reduceClipRegion(clipPath);
            g.drawImage(project.thumbnail, thumbnailBounds,
                        juce::RectanglePlacement::centred | juce::RectanglePlacement::onlyReduceInSize);
            g.restoreState();
        } else {
            // Placeholder
            g.setColour(DAWColors::backgroundDeep);
            g.fillRoundedRectangle(thumbnailBounds, 4.0f);

            // Small waveform icon
            float waveAlpha = 0.4f + 0.2f * hoverProgress;
            g.setColour(DAWColors::waveform.withAlpha(waveAlpha));
            float centerY = thumbnailBounds.getCentreY();
            float iconWidth = thumbnailSize * 0.6f;
            float iconX = thumbnailBounds.getCentreX() - iconWidth / 2;

            juce::Path waveform;
            waveform.startNewSubPath(iconX, centerY);
            waveform.lineTo(iconX + iconWidth * 0.2f, centerY - 8);
            waveform.lineTo(iconX + iconWidth * 0.4f, centerY + 6);
            waveform.lineTo(iconX + iconWidth * 0.6f, centerY - 10);
            waveform.lineTo(iconX + iconWidth * 0.8f, centerY + 8);
            waveform.lineTo(iconX + iconWidth, centerY);
            g.strokePath(waveform, juce::PathStrokeType(2.0f, juce::PathStrokeType::curved));

            g.setColour(DAWColors::border.withAlpha(0.3f));
            g.drawRoundedRectangle(thumbnailBounds, 4.0f, 1.0f);
        }

        // Text content on the right
        contentBounds.removeFromLeft(12.0f);  // Spacing
        auto textBounds = contentBounds.reduced(0.0f, 4.0f);

        // Project name
        g.setColour(DAWColors::text);
        g.setFont(juce::FontOptions().withHeight(15.0f).withStyle("bold"));
        g.drawText(juce::String(project.name), textBounds.removeFromTop(22.0f),
                   juce::Justification::centredLeft, true);

        // Metadata row
        g.setColour(DAWColors::textSecondary);
        g.setFont(juce::FontOptions().withHeight(12.0f));

        juce::String metaText;
        if (project.trackCount > 0) {
            metaText = juce::String(project.trackCount) + (project.trackCount == 1 ? " track" : " tracks");
        }
        if (project.durationSeconds > 0) {
            int mins = static_cast<int>(project.durationSeconds) / 60;
            int secs = static_cast<int>(project.durationSeconds) % 60;
            if (metaText.isNotEmpty()) metaText += " \xe2\x80\xa2 ";
            metaText += juce::String(mins) + ":" + juce::String(secs).paddedLeft('0', 2);
        }
        if (metaText.isEmpty()) {
            metaText = "Empty project";
        }
        g.drawText(metaText, textBounds.removeFromTop(18.0f), juce::Justification::centredLeft, true);

        // Date row
        g.setColour(DAWColors::textDim);
        g.setFont(juce::FontOptions().withHeight(11.0f));
        g.drawText("Modified: " + project.getModifiedDateString(), textBounds.removeFromTop(16.0f),
                   juce::Justification::centredLeft, true);

    } else {
        // === GRID MODE: Vertical card layout ===
        auto thumbnailBounds = bounds.removeFromTop(THUMBNAIL_HEIGHT).reduced(8.0f, 8.0f);
        thumbnailBounds.removeFromBottom(4.0f);

        if (project.thumbnailLoaded && project.thumbnail.isValid()) {
            g.saveState();
            juce::Path clipPath;
            clipPath.addRoundedRectangle(thumbnailBounds, 4.0f);
            g.reduceClipRegion(clipPath);
            g.drawImage(project.thumbnail, thumbnailBounds,
                        juce::RectanglePlacement::centred | juce::RectanglePlacement::onlyReduceInSize);
            g.restoreState();
        } else {
            // Stylized placeholder with gradient background
            juce::ColourGradient placeholderGradient(
                DAWColors::backgroundDeep, thumbnailBounds.getCentreX(), thumbnailBounds.getY(),
                DAWColors::background, thumbnailBounds.getCentreX(), thumbnailBounds.getBottom(),
                false
            );
            g.setGradientFill(placeholderGradient);
            g.fillRoundedRectangle(thumbnailBounds, 4.0f);

            // Animated waveform with hover brightness
            float waveAlpha = 0.4f + 0.2f * hoverProgress;
            g.setColour(DAWColors::waveform.withAlpha(waveAlpha));
            float centerY = thumbnailBounds.getCentreY();
            float iconWidth = 100.0f;
            float iconX = thumbnailBounds.getCentreX() - iconWidth / 2;

            juce::Path waveform;
            waveform.startNewSubPath(iconX, centerY);
            waveform.lineTo(iconX + 12, centerY - 14);
            waveform.lineTo(iconX + 25, centerY + 10);
            waveform.lineTo(iconX + 38, centerY - 22);
            waveform.lineTo(iconX + 50, centerY + 18);
            waveform.lineTo(iconX + 62, centerY - 16);
            waveform.lineTo(iconX + 75, centerY + 12);
            waveform.lineTo(iconX + 88, centerY - 8);
            waveform.lineTo(iconX + 100, centerY);

            g.strokePath(waveform, juce::PathStrokeType(3.0f, juce::PathStrokeType::curved));

            g.setColour(DAWColors::border.withAlpha(0.3f));
            g.drawRoundedRectangle(thumbnailBounds, 4.0f, 1.0f);
        }

        // Text content area
        auto contentBounds = getLocalBounds().toFloat();
        contentBounds.removeFromTop(THUMBNAIL_HEIGHT);
        contentBounds = contentBounds.reduced(10.0f, 6.0f);

        // Project name
        g.setColour(DAWColors::text);
        g.setFont(juce::FontOptions().withHeight(14.0f).withStyle("bold"));
        g.drawText(juce::String(project.name), contentBounds.removeFromTop(22.0f),
                   juce::Justification::centredLeft, true);

        // Metadata row
        g.setColour(DAWColors::textSecondary);
        g.setFont(juce::FontOptions().withHeight(11.0f));

        juce::String metaText;
        if (project.trackCount > 0) {
            metaText = juce::String(project.trackCount) + (project.trackCount == 1 ? " track" : " tracks");
        }
        if (project.durationSeconds > 0) {
            int mins = static_cast<int>(project.durationSeconds) / 60;
            int secs = static_cast<int>(project.durationSeconds) % 60;
            if (metaText.isNotEmpty()) metaText += " \xe2\x80\xa2 ";
            metaText += juce::String(mins) + ":" + juce::String(secs).paddedLeft('0', 2);
        }
        if (metaText.isEmpty()) {
            metaText = "Empty project";
        }
        g.drawText(metaText, contentBounds.removeFromTop(18.0f), juce::Justification::centredLeft, true);

        // Date row
        g.setColour(DAWColors::textDim);
        g.setFont(juce::FontOptions().withHeight(10.0f));
        g.drawText("Modified: " + project.getModifiedDateString(), contentBounds.removeFromTop(16.0f),
                   juce::Justification::centredLeft, true);

        // Animated hover glow (only in grid mode)
        if (hoverProgress > 0.01f && !selected) {
            auto glowBounds = getLocalBounds().toFloat().removeFromBottom(3.0f);
            juce::ColourGradient glowGradient(
                accentColor.withAlpha(0.0f), glowBounds.getCentreX(), glowBounds.getY(),
                accentColor.withAlpha(0.4f * hoverProgress), glowBounds.getCentreX(), glowBounds.getBottom(),
                false
            );
            g.setGradientFill(glowGradient);
            g.fillRect(glowBounds);
        }
    }
}

void ProjectCard::resized() {
}

void ProjectCard::mouseEnter(const juce::MouseEvent&) {
    hovering = true;
    startTimerHz(60);  // 60fps animation
}

void ProjectCard::mouseExit(const juce::MouseEvent&) {
    hovering = false;
    startTimerHz(60);
}

void ProjectCard::timerCallback() {
    float target = hovering ? 1.0f : 0.0f;
    float diff = target - hoverProgress;

    if (std::abs(diff) < 0.01f) {
        hoverProgress = target;
        stopTimer();
    } else {
        // Smooth easing - 20% of remaining distance per frame
        hoverProgress += diff * 0.2f;
    }
    repaint();
}

void ProjectCard::mouseDown(const juce::MouseEvent& e) {
    if (e.mods.isPopupMenu()) {
        if (onRightClick) {
            onRightClick(project, e.getScreenPosition());
        }
    } else {
        if (onClick) {
            onClick(project);
        }
    }
}

void ProjectCard::mouseDoubleClick(const juce::MouseEvent&) {
    if (onDoubleClick) {
        onDoubleClick(project);
    }
}

void ProjectCard::setProject(const Project& proj) {
    project = proj;
    loadThumbnailAsync();
    repaint();
}

void ProjectCard::setSelected(bool sel) {
    if (selected != sel) {
        selected = sel;
        repaint();
    }
}

void ProjectCard::setListMode(bool mode) {
    if (listMode != mode) {
        listMode = mode;
        repaint();
    }
}

void ProjectCard::setAccentColor(juce::Colour color) {
    if (accentColor != color) {
        accentColor = color;
        repaint();
    }
}

void ProjectCard::loadThumbnailAsync() {
    if (project.thumbnailFile.existsAsFile()) {
        // Capture a weak reference to detect if this object is destroyed
        std::weak_ptr<bool> weakAlive = aliveFlag;

        thumbnailLoadPool().addJob([this, weakAlive, thumbnailFile = project.thumbnailFile]() {
            // Load image on a shared pool thread
            juce::Image img = juce::ImageFileFormat::loadFrom(thumbnailFile);

            // Post to message thread, but check if object still exists
            juce::MessageManager::callAsync([this, weakAlive, img]() {
                // Check if the ProjectCard is still alive before accessing it
                if (auto alive = weakAlive.lock()) {
                    if (*alive) {
                        project.thumbnail = img;
                        project.thumbnailLoaded = img.isValid();
                        repaint();
                    }
                }
            });
        });
    }
}

void ProjectCard::reloadThumbnailAsync() {
    // Silent reload: don't blank the current thumbnail first. loadThumbnailAsync
    // decodes off-thread and swaps the image in when ready, so the card keeps
    // showing the previous (or in-memory-pushed) image with no placeholder flicker.
    loadThumbnailAsync();
}

void ProjectCard::setThumbnailImage(const juce::Image& img) {
    project.thumbnail = img;
    project.thumbnailLoaded = img.isValid();
    repaint();
}

void ProjectCard::updateMetadata(const Project& p) {
    project.name = p.name;
    project.trackCount = p.trackCount;
    project.durationSeconds = p.durationSeconds;
    project.bpm = p.bpm;
    project.timeSignatureNum = p.timeSignatureNum;
    project.timeSignatureDenom = p.timeSignatureDenom;
    project.modifiedDate = p.modifiedDate;
    project.accentColor = p.accentColor;
    project.playheadColor = p.playheadColor;
    repaint();
}
