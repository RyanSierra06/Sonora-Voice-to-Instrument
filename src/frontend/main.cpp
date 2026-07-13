#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_core/juce_core.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <memory>
#include "app/ViewManager.h"
#include "home/HomeScreenComponent.h"
#include "audio/AudioRecorder.hpp"

class SonoraApplication : public juce::JUCEApplication {
public:
    SonoraApplication() {}

    const juce::String getApplicationName() override { return "Sonora"; }
    const juce::String getApplicationVersion() override { return "1.0.3"; }
    bool moreThanOneInstanceAllowed() override { return false; }

    void initialise(const juce::String& commandLine) override {
        // Request microphone permission at startup by opening a test audio stream
        // This triggers the macOS permission dialog BEFORE the main window appears
        AudioRecorder::requestMicrophonePermission();

        // Now create the main window - permission should already be granted
        createMainWindow();
    }

    void createMainWindow() {
        mainWindow = std::make_unique<MainWindow>(getApplicationName());
    }

    void shutdown() override {
        mainWindow = nullptr;
    }

    void systemRequestedQuit() override {
        quit();
    }

    void anotherInstanceStarted(const juce::String& commandLine) override {}

    class MainWindow : public juce::DocumentWindow {
    public:
        MainWindow(juce::String name)
            : DocumentWindow(name, juce::Desktop::getInstance().getDefaultLookAndFeel().findColour(juce::ResizableWindow::backgroundColourId),
                            DocumentWindow::allButtons) {
            setUsingNativeTitleBar(true);

            // Use ViewManager as the main content (manages home screen and editor views)
            setContentOwned(new ViewManager(), true);

            #if JUCE_IOS || JUCE_ANDROID
            setFullScreen(true);
            #else
            setResizable(true, true);
            setResizeLimits(700, 500, 10000, 10000);  // Min: 700x500 for home, overlap protection handles editor

            // Restore the home window to the size the user last left it at (saved
            // in home_settings.json); fall back to the default if none saved.
            int startW = 700, startH = 500;  // Home screen default
            if (auto* vm = dynamic_cast<ViewManager*>(getContentComponent())) {
                if (auto* home = vm->getHomeScreen()) {
                    int w = 0, h = 0;
                    if (home->getSavedWindowSize(w, h)) {
                        startW = juce::jmax(700, w);
                        startH = juce::jmax(500, h);
                    }
                }
            }
            centreWithSize(startW, startH);
            #endif

            setVisible(true);

            // Force the app to the foreground / make this the key window. When the binary
            // is launched directly (not via Launch Services) macOS may start it as a
            // non-activated process, which leaves the Dock bouncing and the window
            // non-key — and a non-key window can't hold a right-click popup menu open
            // (it flashes then closes). Activating here fixes that regardless of how it
            // was launched.
            juce::Process::makeForegroundProcess();
            toFront(true);
        }

        void closeButtonPressed() override {
            if (auto* viewManager = dynamic_cast<ViewManager*>(getContentComponent())) {
                if (viewManager->handleCloseRequest()) {
                    JUCEApplication::getInstance()->systemRequestedQuit();
                }
                // Otherwise ViewManager navigated us back to home
            } else {
                JUCEApplication::getInstance()->systemRequestedQuit();
            }
        }

    private:
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainWindow)
    };

private:
    std::unique_ptr<MainWindow> mainWindow;
};

START_JUCE_APPLICATION(SonoraApplication)
