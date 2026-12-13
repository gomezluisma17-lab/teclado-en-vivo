// Selah Keys — motor de audio nativo (ASIO/WASAPI, VST3, capas, buses FX, loops, metrónomo)
#pragma once
#include "Strip.h"
#include "PadPlayer.h"
#include "AudioWorkers.h"
#include <set>

namespace tev
{
using namespace juce;

/** Un bloque de la cadena de procesamiento: plugin VST3 de efecto o procesador nativo. */
struct ChainNode
{
    enum class Kind { plugin, eq, comp, lim };
    int id = 0; Kind kind = Kind::eq;
    std::atomic<bool> bypass { false };
    // plugin
    std::unique_ptr<AudioPluginInstance> plugin; String pluginId, pluginName;
    AudioBuffer<float> buf; MidiBuffer midi; int channels = 2;
    // nativos
    ParamEQ eq; CompNode comp; LimNode lim;

    void prepare (double sr, int block)
    {
        if (plugin != nullptr) { plugin->setRateAndBufferSizeDetails (sr, block); plugin->prepareToPlay (sr, block);
                                 channels = jmax (2, plugin->getTotalNumInputChannels(), plugin->getTotalNumOutputChannels()); }
        buf.setSize (channels, block, false, true, true); midi.ensureSize (512);
        eq.prepare (sr, block); comp.prepare (sr, block); lim.prepare (sr, block);
    }
    static String kindName (Kind k) { return k == Kind::plugin ? "plugin" : k == Kind::eq ? "eq" : k == Kind::comp ? "comp" : "lim"; }
};

/** Una ranura de sonido: capa, pad ambiental (drone) o bus de efectos. */
// Una de las tres opciones de sonido (A, B o C) de una capa: un VST con su preset guardado.
// Solo la activa procesa audio; las demás quedan "en espera" (cargadas, sin CPU) o descargadas (solo el estado guardado).
struct Variant
{
    String pluginId, pluginName, name;
    MemoryBlock state;                               // preset guardado (cuando no está cargada o como respaldo)
    std::unique_ptr<AudioPluginInstance> inst;       // instancia en espera (nunca la activa)
};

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
    std::vector<std::unique_ptr<ChainNode>> chain;   // inserciones en orden (capacidad reservada: no reserva memoria en audio)
    // Curva de velocidad propia de la capa (después de la curva general)
    std::atomic<bool> velCurveOn { false }; std::atomic<uint8_t> velLut[128]; var velPts;
    AudioBuffer<float> work; MidiBuffer midi;
    std::atomic<float> peakL { 0 }, peakR { 0 };
    int pluginChannels = 2;

    // Sonidos A, B y C (solo capas). La activa vive en `plugin`.
    Variant vars[3]; int activeVar = 0; int keepMask = 0;
    // Sonido anterior que sigue sonando un momento al cambiar (las notas sostenidas terminan con él)
    std::unique_ptr<AudioPluginInstance> tail; int tailVar = -1, tailChannels = 2;
    std::atomic<int> tailLeft { 0 }; int tailTotal = 1;
    AudioBuffer<float> tailWork; MidiBuffer tailMidi;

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
    // Cadena de procesamiento por canal
    var chainAdd (const String& slotId, const String& kind, const String& pluginIdentifier, int index, const MemoryBlock* state = nullptr);
    void chainRemove (const String& slotId, int nodeId);
    void chainMove (const String& slotId, int nodeId, int toIndex);
    void chainClear (const String& slotId);
    static constexpr int maxChain = 12;
    void setInputSource (const String& slotId, int inL, int inR);
    void clearSource (const String& slotId);
    // Presets de capa: toda la configuración de un canal (sonido con su ajuste, cadena, zona, curva…)
    var exportSlot (const String& slotId);
    String importSlot (const String& slotId, const var& preset, bool withZone);
    AudioPluginInstance* getPlugin (const String& key);   // "l0" = fuente, "l0:3" = bloque 3 de su cadena
    String getPluginName (const String& key);
    void uiNote (int note, int vel);
    void uiAllNotesOff();
    void panic();
    void setDroneNotes (const Array<int>& notes);
    void setMappedControls (const var& list);
    void sendMidiOut (const Array<var>& bytes);

    // Sonidos A/B/C por capa
    String varLoad (const String& slotId, int k, const String& identifier);
    String varSelect (const String& slotId, int k);
    void varClear (const String& slotId, int k);
    String varCopy (const String& slotId, int from, int to);
    void varRename (const String& slotId, int k, const String& name);
    void varKeep (const String& slotId, int mask);
    void tickVariants();
    void autoSelectMidiOutput();
    var listMidiOutputs();
    void setMidiOutputByName (const String& name);
    String loadLoop (int index, const File& file);
    void clearLoop (int index);
    void triggerLoop (int index);
    void stopLoops();
    var getMeters();
    void popMidiForUi (Array<var>& out);
    int  getBeat() const { return lastBeat.load(); }
    bool isTransportRunning() const { return running.load(); }

    std::function<void (const String& key)> onPluginRemoved; // para cerrar su ventana

private:
    // ---- audio
    void audioDeviceIOCallbackWithContext (const float* const* in, int numIn, float* const* out, int numOut,
                                           int n, const AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart (AudioIODevice*) override;
    void audioDeviceStopped() override;
    void handleIncomingMidiMessage (MidiInput*, const MidiMessage&) override;
    void changeListenerCallback (ChangeBroadcaster*) override;

    void renderSlot (Slot& s, const float* const* in, int numIn, int n);
    void runChain (Slot& s, AudioBuffer<float>& w, int n);
    void processJob (Slot& s);
    AudioWorkers workers;
    Slot* jobs[16] = {};
    const float* const* curIn = nullptr; int curNumIn = 0, curN = 0; bool curAnySolo = false;
    var velCurveVar (Slot& s, bool withLut);
    ChainNode* findNode (Slot& s, int nodeId);
    var chainToVar (Slot& s, bool withState);
    void chainFromVar (Slot& s, const var& arr);
    void defaultChain (Slot& s);
    int nextNodeId = 1;
    bool chainLoading = false;
    void buildLayerMidi (Slot& s, const MidiBuffer& src);
    void prepareSlot (Slot& s);
    void enableAllMidiInputs();
    Slot* find (const String& id);
    void mixInto (AudioBuffer<float>& dst, const AudioBuffer<float>& src, int n, float g = 1.0f);
    static void peak (Slot& s, int n);

    ApplicationProperties* props = nullptr;
    OwnedArray<Slot> slots;   // l0..l7, drone, fxA, fxB
    Slot master;
    AudioBuffer<float> masterBuf, sendABuf, sendBBuf, loopsBuf, clickBuf;
    StripParams loopsStrip; StripDSP loopsDsp; std::atomic<float> loopsPeak { 0 };
    std::atomic<float> clickVol { 0.7f }; std::atomic<int> clickOutPair { -1 }; std::atomic<bool> clickOn { true };
    OwnedArray<LoopPlayer> loops;

    SpinLock lock;
public:
    PadPlayer pads { lock };
    std::atomic<bool> multicore { true };     // repartir las capas entre núcleos
    std::atomic<bool> keepAwake { true };     // no dejar que la pantalla o el PC entren en reposo
    void applyKeepAwake();
    std::unique_ptr<AudioPluginInstance> makeInstance (const String& identifier, const MemoryBlock* state, String& err, String* nameOut = nullptr);
    void enforceKeep (Slot& s);
    void closeVarWindows (const String& slotId);
    std::atomic<float> loadPeak { 0.0f };     // carga máxima del ciclo de audio (1 = todo el tiempo disponible)
    std::atomic<int> overloads { 0 };         // ciclos que se pasaron del tiempo
    int numWorkers() const { return workers.numWorkers(); }   // pads atmosféricos desde archivos de audio (sin VST)
private:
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
