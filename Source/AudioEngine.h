// Selah Keys — motor de audio nativo (ASIO/WASAPI, VST3, capas, buses FX, loops, metrónomo)
#pragma once
#include "Strip.h"
#include <set>

namespace tev
{
using namespace juce;

/** Una ranura de sonido: capa, pad ambiental (drone) o bus de efectos. */
struct Slot
{
    enum class Kind { layer, drone, fx };
    enum class Src  { none, plugin, input };

    String id; Kind kind = Kind::layer;
    Src src = Src::none;
    std::unique_ptr<AudioPluginInstance> plugin;
    String pluginId, pluginName;
    std::atomic<int> inL { -1 }, inR { -1 };   // entradas de audio (si src == input)
    std::atomic<int> outPair { -1 };           // -1 = al master; n = salida directa (par n)

    // Solo capas
    std::atomic<bool> on { true };
    std::atomic<int> lo { 0 }, hi { 127 }, oct { 0 }, semi { 0 };
    std::atomic<int> velLo { 1 }, velHi { 127 };   // rango de velocidad (para capas por intensidad)
    std::atomic<bool> noSus { false };             // ignorar el pedal de sustain
    std::atomic<int> midiCh { 0 };                 // canal MIDI de entrada: 0 = todos
    int noteMap[128];

    StripParams p; StripDSP dsp;
    AudioBuffer<float> work; MidiBuffer midi;
    std::atomic<float> peakL { 0 }, peakR { 0 };
    int pluginChannels = 2;

    // Respaldo nativo para los buses FX
    dsp::Reverb reverb; std::atomic<float> roomSize { 0.75f };
    TempoDelay delay;
};

struct LoopPlayer
{
    AudioBuffer<float> data; double fileRate = 48000.0; String name;
    std::atomic<bool> loop { true }, playing { false }, pendingStart { false }, pendingStop { false };
    std::atomic<float> vol { 0.8f };
    double pos = 0.0; float fade = 0.0f;
};

class AudioEngine : public AudioIODeviceCallback,
                    public MidiInputCallback,
                    private ChangeListener
{
public:
    AudioEngine();
    ~AudioEngine() override;

    void initialise (ApplicationProperties& props);
    void saveState();

    AudioDeviceManager deviceManager;
    AudioPluginFormatManager formatManager;
    KnownPluginList knownPlugins;

    // ---- API para la interfaz (hilo de mensajes)
    bool setParam (const String& path, const var& value);
    var getState();
    var getDeviceInfo();
    var listPlugins();
    String loadPlugin (const String& slotId, const String& pluginIdentifier, const MemoryBlock* state = nullptr);
    void setInputSource (const String& slotId, int inL, int inR);
    void clearSource (const String& slotId);
    AudioPluginInstance* getPlugin (const String& slotId);
    String getPluginName (const String& slotId);
    void uiNote (int note, int vel);
    void uiAllNotesOff();
    void panic();
    void setDroneNotes (const Array<int>& notes);
    void setMappedControls (const var& list);
    void sendMidiOut (const Array<var>& bytes);
    String loadLoop (int index, const File& file);
    void clearLoop (int index);
    void triggerLoop (int index);
    void stopLoops();
    var getMeters();
    void popMidiForUi (Array<var>& out);
    int  getBeat() const { return lastBeat.load(); }
    bool isTransportRunning() const { return running.load(); }

    std::function<void (const String& slotId)> onPluginRemoved; // para cerrar su ventana

private:
    // ---- audio
    void audioDeviceIOCallbackWithContext (const float* const* in, int numIn, float* const* out, int numOut,
                                           int n, const AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart (AudioIODevice*) override;
    void audioDeviceStopped() override;
    void handleIncomingMidiMessage (MidiInput*, const MidiMessage&) override;
    void changeListenerCallback (ChangeBroadcaster*) override;

    void renderSlot (Slot& s, const float* const* in, int numIn, int n);
    void buildLayerMidi (Slot& s, const MidiBuffer& src);
    void prepareSlot (Slot& s);
    void enableAllMidiInputs();
    Slot* find (const String& id);
    void mixInto (AudioBuffer<float>& dst, const AudioBuffer<float>& src, int n, float g = 1.0f);
    static void peak (Slot& s, int n);

    ApplicationProperties* props = nullptr;
    OwnedArray<Slot> slots;   // l0..l5, drone, fxA, fxB
    Slot master;
    AudioBuffer<float> masterBuf, sendABuf, sendBBuf, loopsBuf, clickBuf;
    StripParams loopsStrip; StripDSP loopsDsp; std::atomic<float> loopsPeak { 0 };
    std::atomic<float> clickVol { 0.7f }; std::atomic<int> clickOutPair { -1 }; std::atomic<bool> clickOn { true };
    OwnedArray<LoopPlayer> loops;

    SpinLock lock;
    MidiMessageCollector collector;
    double sampleRate = 48000.0; int blockSize = 512;
    std::atomic<int> transpose { 0 };
    std::atomic<float> bpm { 72.0f };
    std::atomic<int> beatsPerBar { 4 }, quant { 2 }; // 0 = inmediato, 1 = tiempo, 2 = compás
    std::atomic<bool> running { false }, startRequested { false }; std::atomic<int> lastBeat { -1 };
    double transportPos = 0.0, nextBeatPos = 0.0, clickPhase = 0.0; int64 beatIndex = 0; int clickLeft = 0; bool clickDown = false;
    MidiBuffer incoming, filtered;
    StringArray loopPaths { "", "", "", "", "", "", "", "" };
    std::atomic<bool> panicFlag { false };

    // Sensibilidad (curva de velocidad global): entrada mínima/máxima del teclado, curva y rango de salida
    std::atomic<int> velInMin { 1 }, velInMax { 127 }, velOutMin { 1 }, velOutMax { 127 }, velFixed { 0 };
    std::atomic<float> velGamma { 1.0f };
    std::atomic<bool> susInvert { false }; // pedal de polaridad invertida
    int shapeVelocity (int v) const;
    void savePluginList();
    void configureBuses (AudioPluginInstance& inst, bool isInstrument);
    std::set<int> uiHeld; // notas tocadas desde la pantalla (hilo de mensajes)

    // Drone
    SpinLock droneLock; Array<int> droneTarget, droneSounding; bool droneDirty = false;

    // Controles asignados por la interfaz (no llegan a los plugins)
    SpinLock mapLock; std::set<int> mapped; // clave = tipo<<16 | canal<<8 | número
    static int key (int type, int ch, int num) { return (type << 16) | (ch << 8) | num; }

    // MIDI hacia la interfaz
    SpinLock uiFifoLock; AbstractFifo uiFifo { 2048 }; std::vector<uint32> uiBuf = std::vector<uint32> (2048);
    std::unique_ptr<MidiDeviceListConnection> midiDevConn;
    std::atomic<float> masterPeakL { 0 }, masterPeakR { 0 };
};
} // namespace tev
