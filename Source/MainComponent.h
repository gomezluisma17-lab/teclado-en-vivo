// Teclado en Vivo — ventana principal: interfaz web (WebView2) + puente con el motor nativo
#pragma once
#include "AudioEngine.h"
#include <juce_gui_extra/juce_gui_extra.h>

namespace tev
{
using namespace juce;

class PluginWindow : public DocumentWindow
{
public:
    PluginWindow (AudioPluginInstance& p, const String& title, std::function<void()> onCloseIn);
    ~PluginWindow() override { clearContentComponent(); }
    void closeButtonPressed() override { if (onClose) onClose(); }
private:
    std::function<void()> onClose;
};

class MainComponent : public Component, private Timer
{
public:
    MainComponent (AudioEngine& e, ApplicationProperties& p);
    ~MainComponent() override;
    void resized() override;
    void closeAllPluginWindows();

private:
    void timerCallback() override;
    std::optional<WebBrowserComponent::Resource> getResource (const String& url);
    WebBrowserComponent::Options makeOptions();
    void showAudioSettings();
    void showPluginScanner();
    void showEditor (const String& slotId);
    void closeEditor (const String& slotId);

    // Buscador de plugins propio (en español, con progreso en la interfaz)
    FileSearchPath pluginSearchPath();
    void startPluginScan (bool retryIgnored);
    void scanStep();
    var pluginDiagnostics();
    std::unique_ptr<PluginDirectoryScanner> scanner;
    int scanTypesBefore = 0;

    AudioEngine& engine;
    ApplicationProperties& props;
    std::unique_ptr<WebBrowserComponent> browser;
    std::map<String, std::unique_ptr<PluginWindow>> pluginWindows;
    std::unique_ptr<FileChooser> chooser;
    int saveCounter = 0;
};
} // namespace tev
