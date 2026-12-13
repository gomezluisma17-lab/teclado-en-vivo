#include "MainComponent.h"
#include "BinaryData.h"

#if JUCE_WINDOWS
// Estado de la batería sin incluir windows.h (misma estructura que SYSTEM_POWER_STATUS)
struct TevPowerStatus { unsigned char acLine, batteryFlag, percent, saver; unsigned long lifeTime, fullLifeTime; };
extern "C" __declspec(dllimport) int __stdcall GetSystemPowerStatus (TevPowerStatus*);
#endif

static juce::var powerInfo()
{
    auto* o = new juce::DynamicObject();
   #if JUCE_WINDOWS
    TevPowerStatus st {};
    if (GetSystemPowerStatus (&st) && st.batteryFlag != 128 && st.batteryFlag != 255 && st.percent <= 100)
    {
        o->setProperty ("battery", true);
        o->setProperty ("percent", (int) st.percent);
        o->setProperty ("charging", st.acLine == 1);
    }
    else o->setProperty ("battery", false);
   #else
    o->setProperty ("battery", false);
   #endif
    return juce::var (o);
}

namespace tev
{
//==============================================================================
PluginWindow::PluginWindow (AudioPluginInstance& p, const String& title, std::function<void()> onCloseIn)
    : DocumentWindow (title, Colour (0xff18191c), DocumentWindow::closeButton | DocumentWindow::minimiseButton),
      onClose (std::move (onCloseIn))
{
    setUsingNativeTitleBar (true);
    AudioProcessorEditor* ed = p.hasEditor() ? p.createEditorIfNeeded() : nullptr;
    if (ed == nullptr) ed = new GenericAudioProcessorEditor (p);
    setContentOwned (ed, true);
    setResizable (ed->isResizable(), false);
    centreWithSize (getWidth(), getHeight());
    keepOnScreen();
    setVisible (true);
}

// Ubica la ventana dentro de la pantalla para que la barra de título (con el botón ✕)
// siempre quede visible, aunque el plugin sea más grande que la pantalla.
void PluginWindow::keepOnScreen()
{
    auto& displays = Desktop::getInstance().getDisplays();
    const auto* d = displays.getDisplayForPoint (Desktop::getMousePosition());
    if (d == nullptr) d = displays.getPrimaryDisplay();
    if (d == nullptr) return;
    int top = 32, left = 8, right = 8, bottom = 8;
    if (auto* peer = getPeer())
        if (auto fs = peer->getFrameSizeIfPresent()) { top = jmax (top, fs->getTop()); left = fs->getLeft(); right = fs->getRight(); bottom = fs->getBottom(); }
    const auto area = d->userArea.withTrimmedTop (top).withTrimmedLeft (left).withTrimmedRight (right).withTrimmedBottom (bottom);
    auto b = getBounds();
    if (isResizable()) b.setSize (jmin (b.getWidth(), area.getWidth()), jmin (b.getHeight(), area.getHeight()));
    b.setPosition (area.getCentreX() - b.getWidth() / 2, area.getCentreY() - b.getHeight() / 2);
    if (b.getRight() > area.getRight())   b.setX (area.getRight() - b.getWidth());
    if (b.getBottom() > area.getBottom()) b.setY (area.getBottom() - b.getHeight());
    if (b.getX() < area.getX()) b.setX (area.getX());
    if (b.getY() < area.getY()) b.setY (area.getY());   // la barra de título nunca queda por encima de la pantalla
    setBounds (b);
}

//==============================================================================
using Fn = WebBrowserComponent::NativeFunctionCompletion;
using Args = Array<var>;

MainComponent::MainComponent (AudioEngine& e, ApplicationProperties& p) : engine (e), props (p)
{
    engine.onPluginRemoved = [this] (const String& slotId) { closeEditor (slotId); };
    browser = std::make_unique<WebBrowserComponent> (makeOptions());
    addAndMakeVisible (*browser);
    browser->goToURL (WebBrowserComponent::getResourceProviderRoot());
    setSize (1366, 800);
    startTimerHz (30);
    if (JUCEApplicationBase::getCommandLineParameters().contains ("--selftest"))
        Timer::callAfterDelay (45000, [] {
            File::getSpecialLocation (File::tempDirectory).getChildFile ("tev-selftest.txt").replaceWithText ("FALLO: la interfaz no respondió en 45 s");
            JUCEApplicationBase::quit(); });
}

MainComponent::~MainComponent()
{
    stopTimer();
    engine.onPluginRemoved = nullptr;
    closeAllPluginWindows();
}

void MainComponent::resized() { if (browser != nullptr) browser->setBounds (getLocalBounds()); }

void MainComponent::closeAllPluginWindows() { pluginWindows.clear(); }

void MainComponent::timerCallback()
{
    if (scanner != nullptr) scanStep();
    engine.pads.tick();
    engine.tickVariants();
    auto* o = new DynamicObject();
    o->setProperty ("meters", engine.getMeters());
    Array<var> eds;
    for (auto& [id, w] : pluginWindows)
        if (w != nullptr) { auto* e = new DynamicObject(); e->setProperty ("id", id); e->setProperty ("title", w->getName()); eds.add (var (e)); }
    o->setProperty ("editors", eds);
    Array<var> midi; engine.popMidiForUi (midi);
    if (! midi.isEmpty()) o->setProperty ("midi", midi);
    browser->emitEventIfBrowserIsVisible ("tick", var (o));
    if (++saveCounter >= 30 * 120) { saveCounter = 0; engine.saveState(); } // respaldo cada 2 minutos
}

std::optional<WebBrowserComponent::Resource> MainComponent::getResource (const String& url)
{
    const String path = url.fromFirstOccurrenceOf ("/", false, false).upToFirstOccurrenceOf ("?", false, false);
    const char* data = nullptr; int size = 0; String mime = "text/html";
    if (path.isEmpty() || path == "index.html") { data = BinaryData::index_html; size = BinaryData::index_htmlSize; }
    else if (path == "icon.svg")                 { data = BinaryData::icon_svg;   size = BinaryData::icon_svgSize; mime = "image/svg+xml"; }
    if (data == nullptr) return std::nullopt;
    std::vector<std::byte> bytes ((size_t) size);
    std::memcpy (bytes.data(), data, (size_t) size);
    return WebBrowserComponent::Resource { std::move (bytes), mime };
}

WebBrowserComponent::Options MainComponent::makeOptions()
{
    const File userData = File::getSpecialLocation (File::userApplicationDataDirectory).getChildFile ("TecladoEnVivo").getChildFile ("WebView2");
    auto opts = WebBrowserComponent::Options {}
        .withBackend (WebBrowserComponent::Options::Backend::webview2)
        .withWinWebView2Options (WebBrowserComponent::Options::WinWebView2 {}
                                     .withUserDataFolder (userData)
                                     .withBackgroundColour (Colour (0xff0b0b0c))
                                     .withStatusBarDisabled()
                                     .withBuiltInErrorPageDisabled())
        .withNativeIntegrationEnabled()
        .withKeepPageLoadedWhenBrowserIsHidden()
        .withResourceProvider ([this] (const String& url) { return getResource (url); })
        .withInitialisationData ("native", true)
        .withInitialisationData ("selftest", JUCEApplicationBase::getCommandLineParameters().contains ("--selftest"));

    auto fn = [&opts] (const char* name, WebBrowserComponent::NativeFunction f) { opts = opts.withNativeFunction (name, std::move (f)); };

    fn ("getState",      [this] (const Args&, Fn done) { done (engine.getState()); });
    fn ("getDeviceInfo", [this] (const Args&, Fn done) { done (engine.getDeviceInfo()); });
    fn ("listPlugins",   [this] (const Args&, Fn done) { done (engine.listPlugins()); });
    fn ("setParam",      [this] (const Args& a, Fn done) { done (a.size() >= 2 && engine.setParam (a[0].toString(), a[1])); });
    fn ("setParams",     [this] (const Args& a, Fn done)
    {
        int count = 0;
        if (a.size() >= 1)
            if (auto* o = a[0].getDynamicObject())
                for (auto& pr : o->getProperties()) count += engine.setParam (pr.name.toString(), pr.value) ? 1 : 0;
        done (count);
    });
    fn ("loadPlugin",    [this] (const Args& a, Fn done) { done (a.size() >= 2 ? engine.loadPlugin (a[0].toString(), a[1].toString()) : String ("Faltan datos")); });
    fn ("chainAdd",      [this] (const Args& a, Fn done)
    {
        // (canal, tipo, idPlugin, posición)
        done (a.size() >= 2 ? engine.chainAdd (a[0].toString(), a[1].toString(), a.size() > 2 ? a[2].toString() : String(), a.size() > 3 ? (int) a[3] : -1) : var());
    });
    fn ("chainRemove",   [this] (const Args& a, Fn done) { if (a.size() >= 2) engine.chainRemove (a[0].toString(), (int) a[1]); done (true); });
    fn ("chainMove",     [this] (const Args& a, Fn done) { if (a.size() >= 3) engine.chainMove (a[0].toString(), (int) a[1], (int) a[2]); done (true); });
    fn ("setInput",      [this] (const Args& a, Fn done) { if (a.size() >= 3) engine.setInputSource (a[0].toString(), (int) a[1], (int) a[2]); done (true); });
    fn ("clearSource",   [this] (const Args& a, Fn done) { if (a.size() >= 1) engine.clearSource (a[0].toString()); done (true); });
    fn ("showEditor",    [this] (const Args& a, Fn done) { if (a.size() >= 1) showEditor (a[0].toString()); done (true); });
    fn ("closeEditor",   [this] (const Args& a, Fn done) { if (a.size() >= 1) closeEditor (a[0].toString()); done (true); });
    fn ("closeAllEditors", [this] (const Args&, Fn done) { closeAllPluginWindows(); done (true); });
    fn ("openAudioSettings", [this] (const Args&, Fn done) { showAudioSettings(); done (true); });
    fn ("openPluginScanner", [this] (const Args&, Fn done) { showPluginScanner(); done (true); });
    fn ("note",          [this] (const Args& a, Fn done) { if (a.size() >= 2) engine.uiNote ((int) a[0], (int) a[1]); done (true); });
    fn ("panic",         [this] (const Args&, Fn done) { engine.uiAllNotesOff(); engine.panic(); done (true); });
    fn ("uiAllOff",      [this] (const Args&, Fn done) { engine.uiAllNotesOff(); done (true); });
    fn ("drone",         [this] (const Args& a, Fn done)
    {
        Array<int> notes; if (a.size() >= 1) if (auto* arr = a[0].getArray()) for (auto& v : *arr) notes.add ((int) v);
        engine.setDroneNotes (notes); done (true);
    });
    fn ("setMapped",     [this] (const Args& a, Fn done) { if (a.size() >= 1) engine.setMappedControls (a[0]); done (true); });
    fn ("midiOutputs",   [this] (const Args&, Fn done) { done (engine.listMidiOutputs()); });
    fn ("setMidiOutput", [this] (const Args& a, Fn done) { engine.setMidiOutputByName (a.size() >= 1 ? a[0].toString() : String()); done (true); });
    fn ("midiOut",       [this] (const Args& a, Fn done) { if (a.size() >= 1) if (auto* arr = a[0].getArray()) engine.sendMidiOut (*arr); done (true); });
    fn ("loadLoop",      [this] (const Args& a, Fn done)
    {
        const int idx = a.size() >= 1 ? (int) a[0] : 0;
        chooser = std::make_unique<FileChooser> ("Elige un audio para el pad " + String (idx + 1), File(), "*.wav;*.aif;*.aiff;*.mp3;*.flac;*.ogg");
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles,
                              [this, idx, done] (const FileChooser& fc)
                              {
                                  const File f = fc.getResult();
                                  if (f == File()) { done (String()); return; }
                                  const String err = engine.loadLoop (idx, f);
                                  done (err.isEmpty() ? f.getFileNameWithoutExtension() : String ("!") + err);
                              });
    });
    // ---- Presets de capa (biblioteca en %APPDATA%/TecladoEnVivo/Presets de capa) ----
    fn ("presetList",    [this] (const Args&, Fn done) { done (presetIndex (true)); });
    fn ("presetSave",    [this] (const Args& a, Fn done)
    {
        if (a.size() < 3) { done (var()); return; }
        const var p = engine.exportSlot (a[0].toString());
        if (! p.isObject()) { done ("Capa desconocida"); return; }
        const String name = a[1].toString().trim().substring (0, 60), cat = a[2].toString().trim().substring (0, 40);
        if (auto* o = p.getDynamicObject()) { o->setProperty ("name", name); o->setProperty ("category", cat); o->setProperty ("app", "selah-keys"); }
        const String base = File::createLegalFileName (name.isEmpty() ? String ("Preset") : name);
        File f = presetDir().getChildFile (base + ".selahcapa");
        for (int i = 2; f.existsAsFile() && ! (a.size() > 3 && (bool) a[3]); ++i) f = presetDir().getChildFile (base + " (" + String (i) + ").selahcapa");
        if (! f.replaceWithText (JSON::toString (p, true))) { done ("No pude guardar el archivo del preset"); return; }
        var idx = presetIndex (false); Array<var> keep;
        if (auto* arr = idx.getArray()) for (auto& e : *arr) if (e["file"].toString() != f.getFileName()) keep.add (e);
        auto* e = new DynamicObject(); e->setProperty ("file", f.getFileName()); e->setProperty ("name", name); e->setProperty ("category", cat);
        e->setProperty ("plugin", p["pluginName"]); e->setProperty ("date", Time::getCurrentTime().toISO8601 (true));
        StringArray ch; if (auto* c = p["chain"].getArray()) for (auto& n : *c) ch.add (n["kind"].toString() == "plugin" ? n["name"].toString() : n["kind"].toString().toUpperCase());
        e->setProperty ("chain", ch.joinIntoString (" · "));
        keep.add (var (e)); writePresetIndex (keep);
        done (String());
    });
    fn ("presetLoad",    [this] (const Args& a, Fn done)
    {
        if (a.size() < 2) { done ("Faltan datos"); return; }
        const File f = presetDir().getChildFile (File::createLegalFileName (a[1].toString()));
        if (! f.existsAsFile()) { done ("No encuentro ese preset"); return; }
        const var p = JSON::parse (f.loadFileAsString());
        done (engine.importSlot (a[0].toString(), p, a.size() > 2 && (bool) a[2]));
    });
    fn ("presetDelete",  [this] (const Args& a, Fn done)
    {
        if (a.size() >= 1) presetDir().getChildFile (File::createLegalFileName (a[0].toString())).deleteFile();
        done (presetIndex (true));
    });
    fn ("presetRename",  [this] (const Args& a, Fn done)
    {
        var idx = presetIndex (false); Array<var> arr;
        if (auto* x = idx.getArray()) arr = *x;
        for (auto& e : arr) if (a.size() >= 3 && e["file"].toString() == a[0].toString()) if (auto* o = e.getDynamicObject()) { o->setProperty ("name", a[1]); o->setProperty ("category", a[2]); }
        writePresetIndex (arr); done (true);
    });
    fn ("presetFolder",  [this] (const Args&, Fn done) { presetDir().revealToUser(); done (true); });
    fn ("presetImport",  [this] (const Args&, Fn done)
    {
        chooser = std::make_unique<FileChooser> ("Importar preset de capa", File(), "*.selahcapa");
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles | FileBrowserComponent::canSelectMultipleItems,
                              [this, done] (const FileChooser& fc)
                              {
                                  int n = 0;
                                  for (auto& f : fc.getResults())
                                      if (f.existsAsFile() && f.copyFileTo (presetDir().getChildFile (f.getFileName()))) ++n;
                                  writePresetIndex (rebuildPresetIndex());
                                  done (n);
                              });
    });

    // ---- Pads atmosféricos (sets de audio por tonalidad) ----
    fn ("padAddFolder",  [this] (const Args&, Fn done)
    {
        chooser = std::make_unique<FileChooser> ("Elige la carpeta con los pads (un audio por tonalidad)", File::getSpecialLocation (File::userMusicDirectory));
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectDirectories,
                              [this, done] (const FileChooser& fc)
                              {
                                  const File d = fc.getResult();
                                  if (d == File() || ! d.isDirectory()) { done (var()); return; }
                                  const var r = engine.pads.addFolder (d);
                                  engine.saveState(); done (r);
                              });
    });
    fn ("padSetFile",    [this] (const Args& a, Fn done)
    {
        const int id = a.size() >= 2 ? (int) a[0] : -1, key = a.size() >= 2 ? jlimit (0, 11, (int) a[1]) : 0;
        if (engine.pads.findSet (id) == nullptr) { done (var()); return; }
        chooser = std::make_unique<FileChooser> ("Elige el audio para esta tonalidad", File(), PadPlayer::audioWildcard());
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles,
                              [this, id, key, done] (const FileChooser& fc)
                              {
                                  const File f = fc.getResult(); auto* set = engine.pads.findSet (id);
                                  if (f == File() || set == nullptr) { done (var()); return; }
                                  set->files.set (key, f.getFullPathName()); engine.saveState(); done (f.getFileName());
                              });
    });
    fn ("padClearFile",  [this] (const Args& a, Fn done) { if (a.size() >= 2) if (auto* set = engine.pads.findSet ((int) a[0])) set->files.set (jlimit (0, 11, (int) a[1]), {}); engine.saveState(); done (true); });
    fn ("padRemoveSet",  [this] (const Args& a, Fn done) { if (a.size() >= 1) engine.pads.removeSet ((int) a[0]); engine.saveState(); done (true); });
    fn ("padRenameSet",  [this] (const Args& a, Fn done) { if (a.size() >= 2) if (auto* set = engine.pads.findSet ((int) a[0])) set->name = a[1].toString().substring (0, 60); engine.saveState(); done (true); });
    fn ("padMoveSet",    [this] (const Args& a, Fn done)
    {
        auto& sets = engine.pads.sets;
        if (a.size() >= 2) for (int i = 0; i < sets.size(); ++i) if (sets.getReference (i).id == (int) a[0]) { const int j = jlimit (0, sets.size() - 1, i + (int) a[1]); sets.swap (i, j); break; }
        engine.saveState(); done (true);
    });
    fn ("padSelect",     [this] (const Args& a, Fn done) { const String e = a.size() >= 1 ? engine.pads.selectSet ((int) a[0]) : String(); engine.saveState(); done (e); });
    fn ("padPlay",       [this] (const Args& a, Fn done) { done (a.size() >= 1 ? engine.pads.play ((int) a[0]) : String()); });
    fn ("padStop",       [this] (const Args& a, Fn done) { engine.pads.stop (a.size() >= 1 ? (float) (double) a[0] : engine.pads.fadeSec.load()); done (true); });
    fn ("clearLoop",     [this] (const Args& a, Fn done) { if (a.size() >= 1) engine.clearLoop ((int) a[0]); done (true); });
    fn ("triggerLoop",   [this] (const Args& a, Fn done) { if (a.size() >= 1) engine.triggerLoop ((int) a[0]); done (true); });
    fn ("stopLoops",     [this] (const Args&, Fn done) { engine.stopLoops(); done (true); });
    fn ("saveUi",        [this] (const Args& a, Fn done)
    {
        if (a.size() >= 1) { props.getUserSettings()->setValue ("ui", a[0].toString()); props.saveIfNeeded(); }
        done (true);
    });
    fn ("loadUi",        [this] (const Args&, Fn done) { done (props.getUserSettings()->getValue ("ui")); });
    fn ("saveEngine",    [this] (const Args&, Fn done) { engine.saveState(); done (true); });
    fn ("exportFile",    [this] (const Args& a, Fn done)
    {
        const String text = a.size() >= 1 ? a[0].toString() : String();
        chooser = std::make_unique<FileChooser> ("Guardar configuración", File::getSpecialLocation (File::userDocumentsDirectory).getChildFile ("selah-keys.json"), "*.json");
        chooser->launchAsync (FileBrowserComponent::saveMode | FileBrowserComponent::warnAboutOverwriting,
                              [text, done] (const FileChooser& fc) { const File f = fc.getResult(); done (f != File() && f.replaceWithText (text)); });
    });
    fn ("importFile",    [this] (const Args&, Fn done)
    {
        chooser = std::make_unique<FileChooser> ("Abrir configuración", File::getSpecialLocation (File::userDocumentsDirectory), "*.json");
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles,
                              [done] (const FileChooser& fc) { const File f = fc.getResult(); done (f.existsAsFile() ? f.loadFileAsString() : String()); });
    });
    fn ("selfTest",      [] (const Args& a, Fn done)
    {
        // Prueba automática de arranque (la usa la compilación en GitHub): escribe el resultado y cierra
        File::getSpecialLocation (File::tempDirectory).getChildFile ("tev-selftest.txt").replaceWithText (a.size() >= 1 ? a[0].toString() : String ("sin datos"));
        done (true);
        Timer::callAfterDelay (500, [] { JUCEApplicationBase::quit(); });
    });
    fn ("scanPlugins",   [this] (const Args& a, Fn done) { startPluginScan (a.size() >= 1 && (bool) a[0]); done (true); });
    fn ("pluginDiagnostics", [this] (const Args&, Fn done) { done (pluginDiagnostics()); });
    fn ("addPluginFolder", [this] (const Args&, Fn done)
    {
        chooser = std::make_unique<FileChooser> ("Elige la carpeta donde están tus plugins VST3", File::getSpecialLocation (File::globalApplicationsDirectory));
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectDirectories,
                              [this, done] (const FileChooser& fc)
                              {
                                  const File f = fc.getResult();
                                  if (! f.isDirectory()) { done (String()); return; }
                                  auto* st = props.getUserSettings();
                                  StringArray extra; extra.addTokens (st->getValue ("pluginFolders"), ";", "");
                                  extra.addIfNotAlreadyThere (f.getFullPathName()); extra.removeEmptyStrings();
                                  st->setValue ("pluginFolders", extra.joinIntoString (";")); props.saveIfNeeded();
                                  done (f.getFullPathName());
                              });
    });
    fn ("removePluginFolder", [this] (const Args& a, Fn done)
    {
        auto* st = props.getUserSettings();
        StringArray extra; extra.addTokens (st->getValue ("pluginFolders"), ";", "");
        if (a.size() >= 1) extra.removeString (a[0].toString());
        st->setValue ("pluginFolders", extra.joinIntoString (";")); props.saveIfNeeded();
        done (true);
    });
    // Sonidos A/B/C por capa
    fn ("varLoad",   [this] (const Args& a, Fn done) { done (a.size() >= 3 ? var (engine.varLoad (a[0].toString(), (int) a[1], a[2].toString())) : var ("Faltan datos")); });
    fn ("varSelect", [this] (const Args& a, Fn done) { done (a.size() >= 2 ? var (engine.varSelect (a[0].toString(), (int) a[1])) : var ("Faltan datos")); });
    fn ("varClear",  [this] (const Args& a, Fn done) { if (a.size() >= 2) engine.varClear (a[0].toString(), (int) a[1]); done (true); });
    fn ("varCopy",   [this] (const Args& a, Fn done) { done (a.size() >= 3 ? var (engine.varCopy (a[0].toString(), (int) a[1], (int) a[2])) : var ("Faltan datos")); });
    fn ("varRename", [this] (const Args& a, Fn done) { if (a.size() >= 3) engine.varRename (a[0].toString(), (int) a[1], a[2].toString()); done (true); });
    fn ("varKeep",   [this] (const Args& a, Fn done) { if (a.size() >= 2) engine.varKeep (a[0].toString(), (int) a[1]); done (true); });
    fn ("power",         [] (const Args&, Fn done) { done (powerInfo()); });
    fn ("toggleFullScreen", [this] (const Args&, Fn done)
    {
        if (auto* w = findParentComponentOfClass<DocumentWindow>()) w->setFullScreen (! w->isFullScreen());
        done (true);
    });
    return opts;
}

void MainComponent::showAudioSettings()
{
    auto* sel = new AudioDeviceSelectorComponent (engine.deviceManager, 0, 32, 0, 32, true, true, true, false);
    sel->setSize (620, 640);
    DialogWindow::LaunchOptions o;
    o.content.setOwned (sel);
    o.dialogTitle = "Configuración de audio y MIDI";
    o.dialogBackgroundColour = Colour (0xff18191c);
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = true;
    o.launchAsync();
}

void MainComponent::showPluginScanner()
{
    const File dataDir = File::getSpecialLocation (File::userApplicationDataDirectory).getChildFile ("TecladoEnVivo");
    dataDir.createDirectory();
    auto* list = new PluginListComponent (engine.formatManager, engine.knownPlugins, dataDir.getChildFile ("escaneo-en-curso.txt"),
                                          props.getUserSettings(), true);
    list->setSize (760, 520);
    DialogWindow::LaunchOptions o;
    o.content.setOwned (list);
    o.dialogTitle = "Plugins VST3 — usa Opciones > Buscar plugins nuevos";
    o.dialogBackgroundColour = Colour (0xff18191c);
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = true;
    o.launchAsync();
}

void MainComponent::showEditor (const String& slotId)
{
    if (auto it = pluginWindows.find (slotId); it != pluginWindows.end()) { it->second->toFront (true); return; }
    auto* plug = engine.getPlugin (slotId);
    if (plug == nullptr) return;
    const String sid = slotId.upToFirstOccurrenceOf (":", false, false).upToFirstOccurrenceOf ("@", false, false);
    String title = engine.getPluginName (slotId);
    if (sid.startsWithChar ('l') && sid.length() == 2) title = "Capa " + String (sid.getTrailingIntValue() + 1) + " — " + title;
    if (sid == "drone") title = "Pad atmosférico — " + title;
    if (sid == "master") title = "Master — " + title;
    if (sid.startsWith ("fx")) title = "FX " + sid.getLastCharacters (1) + " — " + title;
    pluginWindows[slotId] = std::make_unique<PluginWindow> (*plug, title, [this, slotId]
    {
        MessageManager::callAsync ([this, slotId] { closeEditor (slotId); });
    });
}

void MainComponent::closeEditor (const String& slotId)
{
    if (auto it = pluginWindows.find (slotId); it != pluginWindows.end()) pluginWindows.erase (it);
}
//==============================================================================
static AudioPluginFormat* findVst3 (AudioPluginFormatManager& fm)
{
    for (int i = 0; i < fm.getNumFormats(); ++i)
        if (fm.getFormat (i)->getName() == "VST3") return fm.getFormat (i);
    return nullptr;
}

FileSearchPath MainComponent::pluginSearchPath()
{
    FileSearchPath path;
    if (auto* f = findVst3 (engine.formatManager)) path = f->getDefaultLocationsToSearch();
   #if JUCE_WINDOWS
    path.addIfNotAlreadyThere (File (SystemStats::getEnvironmentVariable ("CommonProgramFiles", "C:\\Program Files\\Common Files")).getChildFile ("VST3"));
    path.addIfNotAlreadyThere (File::getSpecialLocation (File::windowsLocalAppData).getChildFile ("Programs").getChildFile ("Common").getChildFile ("VST3"));
   #endif
    StringArray extra; extra.addTokens (props.getUserSettings()->getValue ("pluginFolders"), ";", ""); extra.removeEmptyStrings();
    for (auto& e : extra) path.addIfNotAlreadyThere (File (e));
    path.removeNonExistentPaths();
    return path;
}

void MainComponent::startPluginScan (bool retryIgnored)
{
    if (scanner != nullptr) return;
    auto* vst3 = findVst3 (engine.formatManager);
    if (vst3 == nullptr) { browser->emitEventIfBrowserIsVisible ("scanDone", var ("Este programa se compiló sin soporte VST3")); return; }
    if (retryIgnored) engine.knownPlugins.clearBlacklistedFiles();
    const File dataDir = File::getSpecialLocation (File::userApplicationDataDirectory).getChildFile ("TecladoEnVivo");
    dataDir.createDirectory();
    scanTypesBefore = engine.knownPlugins.getNumTypes();
    scanner = std::make_unique<PluginDirectoryScanner> (engine.knownPlugins, *vst3, pluginSearchPath(), true,
                                                        dataDir.getChildFile ("escaneo-en-curso.txt"), false);
}

void MainComponent::scanStep()
{
    const String next = File (scanner->getNextPluginFileThatWillBeScanned()).getFileNameWithoutExtension();
    auto* o = new DynamicObject();
    o->setProperty ("progress", scanner->getProgress()); o->setProperty ("current", next);
    o->setProperty ("found", engine.knownPlugins.getNumTypes());
    browser->emitEventIfBrowserIsVisible ("scan", var (o));
    String nameScanned;
    if (scanner->scanNextFile (true, nameScanned)) return;   // queda más por buscar (un archivo por ciclo)

    Array<var> failed; for (auto& f : scanner->getFailedFiles()) failed.add (File (f).getFileName());
    scanner.reset();
    engine.saveState();
    auto diag = pluginDiagnostics();
    if (auto* d = diag.getDynamicObject()) { d->setProperty ("failed", failed); d->setProperty ("newCount", engine.knownPlugins.getNumTypes() - scanTypesBefore); }
    browser->emitEventIfBrowserIsVisible ("scanDone", diag);
}

var MainComponent::pluginDiagnostics()
{
    auto* o = new DynamicObject();
    Array<var> folders;
    const auto path = pluginSearchPath();
    StringArray extra; extra.addTokens (props.getUserSettings()->getValue ("pluginFolders"), ";", ""); extra.removeEmptyStrings();
    for (int i = 0; i < path.getNumPaths(); ++i)
    {
        const File dir = path[i];
        auto* f = new DynamicObject();
        f->setProperty ("path", dir.getFullPathName()); f->setProperty ("extra", extra.contains (dir.getFullPathName()));
        const auto found = dir.findChildFiles (File::findFilesAndDirectories | File::ignoreHiddenFiles, true, "*.vst3");
        StringArray names; for (auto& v : found) if (! v.getParentDirectory().hasFileExtension ("vst3")) names.addIfNotAlreadyThere (v.getFileNameWithoutExtension());
        f->setProperty ("count", names.size());
        Array<var> list; for (auto& n : names) list.add (n);
        f->setProperty ("files", list);
        folders.add (var (f));
    }
    o->setProperty ("folders", folders);
    Array<var> bl; for (auto& b : engine.knownPlugins.getBlacklistedFiles()) bl.add (File (b).getFileName().isNotEmpty() ? File (b).getFileName() : b);
    o->setProperty ("ignored", bl);
    o->setProperty ("known", engine.knownPlugins.getNumTypes());

    // ¿Nexus o Kontakt instalados solo como VST2 (.dll)?
    Array<var> vst2;
   #if JUCE_WINDOWS
    const File pf = File::getSpecialLocation (File::globalApplicationsDirectory);
    const File common (SystemStats::getEnvironmentVariable ("CommonProgramFiles", "C:\\Program Files\\Common Files"));
    for (auto dir : { pf.getChildFile ("VSTPlugins"), pf.getChildFile ("Steinberg").getChildFile ("VSTPlugins"), pf.getChildFile ("Common Files").getChildFile ("VST2"),
                      common.getChildFile ("Steinberg").getChildFile ("VST2"), pf.getChildFile ("Native Instruments").getChildFile ("VSTPlugins 64 bit"), pf.getChildFile ("reFX"),
                      pf.getChildFile ("VstPlugins") })
        if (dir.isDirectory())
            for (auto& dll : dir.findChildFiles (File::findFiles, true, "*.dll"))
            {
                const String n = dll.getFileNameWithoutExtension().toLowerCase();
                if (n.contains ("nexus") || n.contains ("kontakt")) vst2.add (dll.getFullPathName());
            }
   #endif
    o->setProperty ("vst2", vst2);
    return var (o);
}
} // namespace tev
