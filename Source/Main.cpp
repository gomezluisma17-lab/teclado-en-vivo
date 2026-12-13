// Selah Keys — punto de entrada
#include "MainComponent.h"
#include "Brand.h"

namespace tev
{
class MainWindow : public DocumentWindow
{
public:
    MainWindow (AudioEngine& e, ApplicationProperties& p)
        : DocumentWindow (TEV_APP_NAME, Colour ((juce::uint32) TEV_WINDOW_BG), DocumentWindow::allButtons)
    {
        setUsingNativeTitleBar (true);
        setContentOwned (new MainComponent (e, p), true);
        setResizable (true, true);
        setResizeLimits (1024, 640, 10000, 10000);
        if (auto* d = Desktop::getInstance().getDisplays().getPrimaryDisplay()) setBounds (d->userArea.reduced (8));
        else centreWithSize (1366, 800);
        setVisible (true);
    }
    void closeButtonPressed() override { JUCEApplication::getInstance()->systemRequestedQuit(); }
};

class TecladoEnVivoApp : public JUCEApplication
{
public:
    const String getApplicationName() override    { return TEV_APP_NAME; }
    const String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    bool moreThanOneInstanceAllowed() override    { return false; }

    void initialise (const String&) override
    {
        PropertiesFile::Options o;
        o.applicationName = TEV_DATA_FOLDER;
        o.folderName = TEV_DATA_FOLDER;
        o.filenameSuffix = ".settings";
        o.osxLibrarySubFolder = "Application Support";
        props.setStorageParameters (o);
       #if TEV_SONUSKEY
        // Primera vez: trae de Selah Keys la lista de plugins escaneados, sus carpetas y el dispositivo de audio
        if (auto* mine = props.getUserSettings(); mine != nullptr && ! mine->containsKey ("pluginList"))
        {
            PropertiesFile::Options so = o; so.applicationName = "TecladoEnVivo"; so.folderName = "TecladoEnVivo";
            PropertiesFile selah (so);
            for (auto key : { "pluginList", "pluginFolders", "audioDevice" })
                if (selah.containsKey (key)) mine->setValue (key, selah.getValue (key));
            mine->saveIfNeeded();
        }
       #endif
        engine = std::make_unique<AudioEngine>();
        engine->initialise (props);
        window = std::make_unique<MainWindow> (*engine, props);
    }

    void shutdown() override
    {
        if (engine != nullptr) engine->saveState();
        if (window != nullptr)
            if (auto* mc = dynamic_cast<MainComponent*> (window->getContentComponent())) mc->closeAllPluginWindows();
        window = nullptr;
        engine = nullptr;
    }

    void systemRequestedQuit() override { quit(); }
    void anotherInstanceStarted (const String&) override { if (window != nullptr) window->toFront (true); }

private:
    ApplicationProperties props;
    std::unique_ptr<AudioEngine> engine;
    std::unique_ptr<MainWindow> window;
};
} // namespace tev

START_JUCE_APPLICATION (tev::TecladoEnVivoApp)
