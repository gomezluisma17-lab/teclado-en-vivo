// Selah Keys — ventana principal: interfaz web (WebView2) + puente con el motor nativo
#pragma once
#include "Brand.h"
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
    void keepOnScreen();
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
    // Biblioteca de presets de capa
    static File presetDir()
    {
        auto d = File::getSpecialLocation (File::userApplicationDataDirectory).getChildFile (TEV_SHARED_FOLDER).getChildFile ("Presets de capa");
        d.createDirectory(); return d;
    }
    static void writePresetIndex (const Array<var>& arr) { presetDir().getChildFile ("biblioteca.json").replaceWithText (JSON::toString (var (arr), true)); }
    static Array<var> rebuildPresetIndex()
    {
        Array<var> arr;
        for (auto& f : presetDir().findChildFiles (File::findFiles, false, "*.selahcapa"))
        {
            const var p = JSON::parse (f.loadFileAsString());
            auto* e = new DynamicObject(); e->setProperty ("file", f.getFileName());
            e->setProperty ("name", p["name"].toString().isNotEmpty() ? p["name"].toString() : f.getFileNameWithoutExtension());
            e->setProperty ("category", p["category"]); e->setProperty ("plugin", p["pluginName"]);
            e->setProperty ("date", f.getLastModificationTime().toISO8601 (true));
            StringArray ch; if (auto* c = p["chain"].getArray()) for (auto& n : *c) ch.add (n["kind"].toString() == "plugin" ? n["name"].toString() : n["kind"].toString().toUpperCase());
            e->setProperty ("chain", ch.joinIntoString (" · "));
            arr.add (var (e));
        }
        return arr;
    }
    /** Índice de la biblioteca; con check=true descarta entradas cuyo archivo ya no existe y suma archivos nuevos. */
    static var presetIndex (bool check)
    {
        const File idxFile = presetDir().getChildFile ("biblioteca.json");
        var idx = idxFile.existsAsFile() ? JSON::parse (idxFile.loadFileAsString()) : var();
        if (! idx.isArray()) { auto arr = rebuildPresetIndex(); writePresetIndex (arr); return arr; }
        if (! check) return idx;
        Array<var> keep; StringArray seen; bool changed = false;
        for (auto& e : *idx.getArray()) { if (presetDir().getChildFile (e["file"].toString()).existsAsFile()) { keep.add (e); seen.add (e["file"].toString()); } else changed = true; }
        for (auto& f : presetDir().findChildFiles (File::findFiles, false, "*.selahcapa")) if (! seen.contains (f.getFileName())) changed = true;
        if (changed) { keep = rebuildPresetIndex(); writePresetIndex (keep); }
        return keep;
    }
    int saveCounter = 0;
};
} // namespace tev
