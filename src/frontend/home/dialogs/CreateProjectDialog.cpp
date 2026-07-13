#include "home/HomeScreenComponent.h"
#include "app/ViewManager.h"
#include "home/DAWColors.h"
#include "common/ColorPalette.h"
#include "common/TitleLogo.h"
#include "home/HomeLookAndFeel.h"
#include "home/dialogs/DialogButton.h"

HomeScreenComponent::CreateProjectDialog::CreateProjectDialog(HomeScreenComponent& parent)
    : owner(parent) {
    setOpaque(false);
    setInterceptsMouseClicks(true, true);
    setWantsKeyboardFocus(true);

    // Create text editor for project name
    nameEditor = std::make_unique<juce::TextEditor>();
    nameEditor->setMultiLine(false);
    nameEditor->setReturnKeyStartsNewLine(false);
    nameEditor->setText("Untitled Project");
    nameEditor->setSelectAllWhenFocused(true);
    nameEditor->setColour(juce::TextEditor::backgroundColourId, DAWColors::backgroundDeep);
    nameEditor->setColour(juce::TextEditor::textColourId, DAWColors::text);
    nameEditor->setColour(juce::TextEditor::highlightedTextColourId, DAWColors::text);
    nameEditor->setColour(juce::TextEditor::outlineColourId, DAWColors::border);
    nameEditor->setFont(juce::FontOptions().withHeight(14.0f));
    nameEditor->setJustification(juce::Justification::centred);
    nameEditor->setBorder(juce::BorderSize<int>(0)); // Remove border to allow proper centering
    nameEditor->setIndents(4, 0); // Small horizontal indent, no vertical indent for proper centering
    nameEditor->addListener(this);
    addAndMakeVisible(nameEditor.get());

    // Create buttons
    auto* createBtn = new DialogButton("Create", true);
    createBtn->onClick = [this]() { createProject(); };
    createButton.reset(createBtn);
    addAndMakeVisible(createButton.get());

    auto* cancelBtn = new DialogButton("Cancel", false);
    cancelBtn->onClick = [this]() { cancel(); };
    cancelButton.reset(cancelBtn);
    addAndMakeVisible(cancelButton.get());
}

void HomeScreenComponent::CreateProjectDialog::paint(juce::Graphics& g) {
    if (animationProgress < 0.01f) return;

    auto bounds = getLocalBounds().toFloat();

    // Dim background overlay
    g.setColour(juce::Colours::black.withAlpha(0.6f * animationProgress));
    g.fillRect(bounds);

    // Dialog box centered
    float dialogX = (bounds.getWidth() - DIALOG_WIDTH) / 2.0f;
    float dialogY = (bounds.getHeight() - DIALOG_HEIGHT) / 2.0f;

    // Animate from slightly above
    float yOffset = (1.0f - animationProgress) * 20.0f;
    juce::Rectangle<float> dialogBounds(dialogX, dialogY + yOffset, DIALOG_WIDTH, DIALOG_HEIGHT);

    // Dialog shadow
    g.setColour(juce::Colours::black.withAlpha(0.3f * animationProgress));
    g.fillRoundedRectangle(dialogBounds.translated(0, 4), 12.0f);

    // Dialog background
    g.setColour(DAWColors::panel);
    g.fillRoundedRectangle(dialogBounds, 12.0f);

    // Border
    g.setColour(DAWColors::border.withAlpha(0.6f));
    g.drawRoundedRectangle(dialogBounds.reduced(0.5f), 12.0f, 1.0f);

    // Title
    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(18.0f).withStyle("bold"));
    g.drawText("New Project", dialogBounds.getX() + 24, dialogBounds.getY() + 20,
               dialogBounds.getWidth() - 48, 24, juce::Justification::centredLeft);

    // Subtitle
    g.setColour(DAWColors::textSecondary);
    g.setFont(juce::FontOptions().withHeight(12.0f));
    g.drawText("Enter a name for your new project", dialogBounds.getX() + 24, dialogBounds.getY() + 46,
               dialogBounds.getWidth() - 48, 16, juce::Justification::centredLeft);

    // Inline duplicate-name error, shown centered under the input field
    if (nameTaken) {
        g.setColour(owner.homeAccentColor);
        g.setFont(juce::FontOptions().withHeight(12.0f));
        juce::String msg = "A project named \"" + nameEditor->getText().trim()
                           + "\" already exists";
        g.drawFittedText(msg, (int) dialogBounds.getX() + 24,
                         (int) dialogBounds.getY() + 108,
                         DIALOG_WIDTH - 48, 30,
                         juce::Justification::centredTop, 2);
    }
}

void HomeScreenComponent::CreateProjectDialog::resized() {
    updateChildPositions();
}

void HomeScreenComponent::CreateProjectDialog::updateChildPositions() {
    auto bounds = getLocalBounds().toFloat();
    float dialogX = (bounds.getWidth() - DIALOG_WIDTH) / 2.0f;
    float dialogY = (bounds.getHeight() - DIALOG_HEIGHT) / 2.0f;

    // Apply animation offset to match the painted dialog position
    float yOffset = (1.0f - animationProgress) * 20.0f;
    dialogY += yOffset;

    // Text editor
    nameEditor->setBounds(static_cast<int>(dialogX + 24), static_cast<int>(dialogY + 72),
                          DIALOG_WIDTH - 48, 32);

    // Buttons
    int buttonWidth = 100;
    int buttonHeight = 34;
    int buttonY = static_cast<int>(dialogY + DIALOG_HEIGHT - buttonHeight - 20);

    cancelButton->setBounds(static_cast<int>(dialogX + DIALOG_WIDTH - 24 - buttonWidth * 2 - 12),
                            buttonY, buttonWidth, buttonHeight);
    createButton->setBounds(static_cast<int>(dialogX + DIALOG_WIDTH - 24 - buttonWidth),
                            buttonY, buttonWidth, buttonHeight);
}

bool HomeScreenComponent::CreateProjectDialog::keyPressed(const juce::KeyPress& key) {
    if (key.isKeyCode(juce::KeyPress::returnKey)) {
        createProject();
        return true;
    }
    if (key.isKeyCode(juce::KeyPress::escapeKey)) {
        cancel();
        return true;
    }
    return false;
}

void HomeScreenComponent::CreateProjectDialog::timerCallback() {
    float target = visible ? 1.0f : 0.0f;
    float diff = target - animationProgress;

    if (std::abs(diff) < 0.02f) {
        animationProgress = target;
        if (!visible) {
            setVisible(false);
        }
        stopTimer();
    } else {
        // Quick but smooth animation
        animationProgress += diff * 0.25f;
    }

    nameEditor->setAlpha(animationProgress);
    createButton->setAlpha(animationProgress);
    cancelButton->setAlpha(animationProgress);
    updateChildPositions();
    repaint();
}

void HomeScreenComponent::CreateProjectDialog::textEditorTextChanged(juce::TextEditor&) {
    refreshNameValidity();
}

void HomeScreenComponent::CreateProjectDialog::refreshNameValidity() {
    auto name = nameEditor->getText().trim();
    nameTaken = name.isNotEmpty()
                && ProjectManager::getInstance().projectNameExists(name.toStdString());
    if (auto* btn = dynamic_cast<DialogButton*>(createButton.get()))
        btn->setEnabled(! nameTaken);  // disabled JUCE components ignore mouse clicks
    repaint();
}

void HomeScreenComponent::CreateProjectDialog::show() {
    // Update accent colors to match current user selection
    juce::Colour accent = owner.homeAccentColor;
    nameEditor->setColour(juce::TextEditor::highlightColourId, accent.withAlpha(0.4f));
    nameEditor->setColour(juce::TextEditor::focusedOutlineColourId, accent);
    nameEditor->setColour(juce::CaretComponent::caretColourId, accent);

    if (auto* createBtn = dynamic_cast<DialogButton*>(createButton.get()))
        createBtn->setAccentColor(accent);
    if (auto* cancelBtn = dynamic_cast<DialogButton*>(cancelButton.get()))
        cancelBtn->setAccentColor(accent);

    // Pre-fill with the next available untitled name: "Untitled Project",
    // then "Untitled Project 1", "Untitled Project 2", ...
    auto& pm = ProjectManager::getInstance();
    juce::String defaultName = "Untitled Project";
    int counter = 1;
    while (pm.projectNameExists(defaultName.toStdString())) {
        defaultName = "Untitled Project " + juce::String(counter);
        counter++;
    }
    nameEditor->setText(defaultName);
    nameEditor->selectAll();
    setVisible(true);
    visible = true;
    animationProgress = 0.15f;  // Start with subtle fade-in
    nameEditor->setAlpha(animationProgress);
    createButton->setAlpha(animationProgress);
    cancelButton->setAlpha(animationProgress);
    updateChildPositions();
    toFront(true);
    nameEditor->grabKeyboardFocus();
    refreshNameValidity();
    startTimer(16);
}

void HomeScreenComponent::CreateProjectDialog::hide() {
    visible = false;
    setVisible(false);  // Hide instantly on close
}

void HomeScreenComponent::CreateProjectDialog::createProject() {
    juce::String name = nameEditor->getText().trim();
    if (name.isEmpty())
        return;  // ignore empty names

    // Block duplicates: the inline red error + disabled Create button already inform the user.
    // This guard also covers the Enter key, which calls createProject() directly via keyPressed.
    if (ProjectManager::getInstance().projectNameExists(name.toStdString())) {
        nameEditor->grabKeyboardFocus();
        nameEditor->selectAll();
        return;  // keep the dialog open so the user can fix the name
    }

    hide();
    // Capture values before async call to avoid use-after-free
    juce::Colour accentColor = owner.homeAccentColor;
    ViewManager& vm = owner.viewManager;
    // Use callAsync to ensure dialog is hidden before opening project
    juce::MessageManager::callAsync([&vm, name, accentColor]() {
        Project newProject = ProjectManager::getInstance().createNewProject(
            name.toStdString(),
            accentColor
        );
        vm.showEditor(newProject);
    });
}

void HomeScreenComponent::CreateProjectDialog::cancel() {
    hide();
}
