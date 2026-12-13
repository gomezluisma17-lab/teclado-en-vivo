#include "AudioEngine.h"

namespace tev
{
static const char* kSlotIds[] = { "l0", "l1", "l2", "l3", "l4", "l5", "l6", "l7", "drone", "fxA", "fxB" };

AudioEngine::AudioEngine()
{
    formatManager.addDefaultFormats();
    for (auto* id : kSlotIds)
    {
        auto* s = slots.add (new Slot());
        s->id = id;
        s->kind = String (id) == "drone" ? Slot::Kind::drone : String (id).startsWith ("fx") ? Slot::Kind::fx : Slot::Kind::layer;
        std::fill (std::begin (s->noteMap), std::end (s->noteMap), -1);
        s->midi.ensureSize (8192);
        if (s->kind == Slot::Kind::layer) { s->p.sendA = 0.2f; s->on = (s->id == "l0"); }
        if (s->kind == Slot::Kind::drone) { s->p.sendA = 0.5f; s->p.vol = 0.7f; }
        if (s->kind == Slot::Kind::fx)    { s->p.vol = 0.6f; }
        for (int i = 0; i < 128; ++i) s->velLut[i] = (uint8_t) i;
        s->chain.reserve (maxChain + 2);
        defaultChain (*s);
    }
    master.id = "master";
    master.chain.reserve (maxChain + 2);
    defaultChain (master);
    for (int i = 0; i < 8; ++i) loops.add (new LoopPlayer());
    loopsStrip.vol = 0.8f;
    droneTarget.ensureStorageAllocated (32); droneSounding.ensureStorageAllocated (32);
}

AudioEngine::~AudioEngine()
{
    keepAwake = false; applyKeepAwake();   // devolver a Windows el control del reposo
    deviceManager.removeAudioCallback (this);
    for (auto& d : MidiInput::getAvailableDevices()) deviceManager.removeMidiInputDeviceCallback (d.identifier, this);
    deviceManager.removeChangeListener (this);
    knownPlugins.removeChangeListener (this);
    const SpinLock::ScopedLockType sl (lock);
    for (auto* s : slots) { s->plugin.reset(); s->chain.clear(); }
    master.chain.clear();
}

void AudioEngine::defaultChain (Slot& s)
{
    // Capas y pad: EQ, compresor y limitador (estos dos en bypass). FX: EQ con corte de graves. Master: EQ (bypass) y limitador.
    auto add = [&] (ChainNode::Kind k, bool bypass)
    {
        auto n = std::make_unique<ChainNode>(); n->id = nextNodeId++; n->kind = k; n->bypass = bypass;
        n->prepare (sampleRate, blockSize);
        return n;
    };
    s.chain.clear();
    if (s.kind == Slot::Kind::fx && &s != &master)
    {
        auto e = add (ChainNode::Kind::eq, false); e->eq.bands[0].on = true; e->eq.bands[0].freq = 150.0f; s.chain.push_back (std::move (e));
        return;
    }
    s.chain.push_back (add (ChainNode::Kind::eq, false));
    if (&s == &master) { auto l = add (ChainNode::Kind::lim, false); l->lim.ceil = -0.3f; s.chain.push_back (std::move (l)); return; }
    s.chain.push_back (add (ChainNode::Kind::comp, true));
    s.chain.push_back (add (ChainNode::Kind::lim, true));
}

ChainNode* AudioEngine::findNode (Slot& s, int nodeId)
{
    for (auto& n : s.chain) if (n->id == nodeId) return n.get();
    return nullptr;
}

var AudioEngine::chainToVar (Slot& s, bool withState)
{
    Array<var> arr;
    for (auto& n : s.chain)
    {
        auto* o = new DynamicObject();
        o->setProperty ("id", n->id); o->setProperty ("kind", ChainNode::kindName (n->kind)); o->setProperty ("bypass", n->bypass.load());
        switch (n->kind)
        {
            case ChainNode::Kind::plugin:
                o->setProperty ("pluginId", n->pluginId); o->setProperty ("name", n->pluginName);
                o->setProperty ("hasEditor", n->plugin != nullptr && n->plugin->hasEditor());
                if (withState && n->plugin != nullptr) { MemoryBlock mb; n->plugin->getStateInformation (mb); o->setProperty ("state", mb.toBase64Encoding()); }
                break;
            case ChainNode::Kind::eq:   o->setProperty ("bands", n->eq.toVar()); break;
            case ChainNode::Kind::comp: o->setProperty ("p", n->comp.toVar()); break;
            case ChainNode::Kind::lim:  o->setProperty ("p", n->lim.toVar()); break;
        }
        arr.add (var (o));
    }
    return arr;
}

void AudioEngine::chainFromVar (Slot& s, const var& v)
{
    auto* arr = v.getArray(); if (arr == nullptr) return;
    chainClear (s.id);
    for (auto& nv : *arr)
    {
        const String kind = nv["kind"].toString();
        MemoryBlock mb; if (kind == "plugin") mb.fromBase64Encoding (nv["state"].toString());
        const var r = chainAdd (s.id, kind, nv["pluginId"].toString(), -1, mb.getSize() > 0 ? &mb : nullptr);
        auto* n = findNode (s, (int) r["id"]); if (n == nullptr) continue;
        n->bypass = (bool) nv["bypass"];
        if (kind == "eq") n->eq.fromVar (nv["bands"]);
        else if (kind == "comp") n->comp.fromVar (nv["p"]);
        else if (kind == "lim") n->lim.fromVar (nv["p"]);
    }
}

var AudioEngine::chainAdd (const String& slotId, const String& kind, const String& pluginIdentifier, int index, const MemoryBlock* state)
{
    auto* o = new DynamicObject(); var res (o);
    auto* s = find (slotId); if (s == nullptr) { o->setProperty ("error", "Canal desconocido"); return res; }
    if ((int) s->chain.size() >= maxChain) { o->setProperty ("error", "La cadena admite hasta " + String (maxChain) + " bloques"); return res; }
    auto n = std::make_unique<ChainNode>();
    n->kind = kind == "plugin" ? ChainNode::Kind::plugin : kind == "comp" ? ChainNode::Kind::comp : kind == "lim" ? ChainNode::Kind::lim : ChainNode::Kind::eq;
    if (n->kind == ChainNode::Kind::plugin)
    {
        auto desc = knownPlugins.getTypeForIdentifierString (pluginIdentifier);
        if (desc == nullptr) { o->setProperty ("error", "Ese plugin no está en la lista"); return res; }
        String err;
        auto inst = formatManager.createPluginInstance (*desc, sampleRate, blockSize, err);
        if (inst == nullptr) { o->setProperty ("error", err.isNotEmpty() ? err : String ("No se pudo cargar el plugin")); return res; }
        if (state != nullptr && state->getSize() > 0) inst->setStateInformation (state->getData(), (int) state->getSize());
        configureBuses (*inst, false);
        n->plugin = std::move (inst); n->pluginId = pluginIdentifier; n->pluginName = desc->name;
    }
    n->id = nextNodeId++;
    n->prepare (sampleRate, blockSize);
    const int id = n->id;
    {
        const SpinLock::ScopedLockType sl (lock);
        const int at = index < 0 || index > (int) s->chain.size() ? (int) s->chain.size() : index;
        s->chain.insert (s->chain.begin() + at, std::move (n));
    }
    if (! chainLoading) saveState();
    o->setProperty ("id", id);
    return res;
}

void AudioEngine::chainRemove (const String& slotId, int nodeId)
{
    auto* s = find (slotId); if (s == nullptr) return;
    if (onPluginRemoved) onPluginRemoved (slotId + ":" + String (nodeId));
    std::unique_ptr<ChainNode> old;
    {
        const SpinLock::ScopedLockType sl (lock);
        for (auto it = s->chain.begin(); it != s->chain.end(); ++it)
            if ((*it)->id == nodeId) { old = std::move (*it); s->chain.erase (it); break; }
    }
    if (old != nullptr && old->plugin != nullptr) old->plugin->releaseResources();
    if (! chainLoading) saveState();
}

void AudioEngine::chainMove (const String& slotId, int nodeId, int toIndex)
{
    auto* s = find (slotId); if (s == nullptr) return;
    const SpinLock::ScopedLockType sl (lock);
    int from = -1;
    for (int i = 0; i < (int) s->chain.size(); ++i) if (s->chain[(size_t) i]->id == nodeId) from = i;
    if (from < 0) return;
    toIndex = jlimit (0, (int) s->chain.size() - 1, toIndex);
    if (from < toIndex) std::rotate (s->chain.begin() + from, s->chain.begin() + from + 1, s->chain.begin() + toIndex + 1);
    else if (from > toIndex) std::rotate (s->chain.begin() + toIndex, s->chain.begin() + from, s->chain.begin() + from + 1);
}

void AudioEngine::chainClear (const String& slotId)
{
    auto* s = find (slotId); if (s == nullptr) return;
    for (auto& n : s->chain) if (onPluginRemoved && n->plugin != nullptr) onPluginRemoved (slotId + ":" + String (n->id));
    std::vector<std::unique_ptr<ChainNode>> old; old.reserve (maxChain + 2);
    {
        const SpinLock::ScopedLockType sl (lock);
        for (auto& n : s->chain) old.push_back (std::move (n));
        s->chain.clear();
    }
    for (auto& n : old) if (n->plugin != nullptr) n->plugin->releaseResources();
}

void AudioEngine::runChain (Slot& s, AudioBuffer<float>& w, int n)
{
    for (auto& node : s.chain)
    {
        if (node->bypass.load()) continue;
        switch (node->kind)
        {
            case ChainNode::Kind::eq:   node->eq.process (w, n); break;
            case ChainNode::Kind::comp: node->comp.process (w, n); break;
            case ChainNode::Kind::lim:  node->lim.process (w, n); break;
            case ChainNode::Kind::plugin:
                if (node->plugin != nullptr && node->buf.getNumSamples() >= n)
                {
                    auto& b = node->buf;
                    for (int c = 0; c < b.getNumChannels(); ++c) { if (c < 2) b.copyFrom (c, 0, w, c, 0, n); else b.clear (c, 0, n); }
                    AudioBuffer<float> view (b.getArrayOfWritePointers(), b.getNumChannels(), n);
                    node->midi.clear();
                    node->plugin->processBlock (view, node->midi);
                    w.copyFrom (0, 0, b, 0, 0, n);
                    w.copyFrom (1, 0, b, node->plugin->getTotalNumOutputChannels() > 1 ? 1 : 0, 0, n);
                }
                break;
        }
    }
}

Slot* AudioEngine::find (const String& id)
{
    if (id == "master") return &master;
    for (auto* s : slots) if (s->id == id) return s;
    return nullptr;
}

//==============================================================================
void AudioEngine::initialise (ApplicationProperties& p)
{
    props = &p;
    auto* settings = p.getUserSettings();
    std::unique_ptr<XmlElement> devXml (settings->getXmlValue ("audioDevice"));
    const String err = deviceManager.initialise (16, 16, devXml.get(), true);
    if (err.isNotEmpty()) { DBG ("Audio: " << err); }

    if (auto xml = settings->getXmlValue ("pluginList")) knownPlugins.recreateFromXml (*xml);
    knownPlugins.addChangeListener (this);
    deviceManager.addChangeListener (this);

    enableAllMidiInputs();
    midiDevConn = std::make_unique<MidiDeviceListConnection> (MidiDeviceListConnection::make ([this] { enableAllMidiInputs(); }));
    deviceManager.addAudioCallback (this);

    // Restaurar el estado del motor (plugins, entradas, canales)
    chainLoading = true;
    const var st = JSON::parse (settings->getValue ("engine"));
    if (auto* o = st.getDynamicObject())
    {
        for (auto k : { "tr", "bpm", "beats", "quant", "clickVol", "clickOn", "clickOut", "loopsVol", "velInMin", "velInMax", "velOutMin", "velOutMax", "velFixed", "velGamma", "susInvert" })
            if (o->hasProperty (k)) setParam (k, o->getProperty (k));
        master.p.fromVar (o->getProperty ("master"));
        if (o->hasProperty ("masterChain")) chainFromVar (master, o->getProperty ("masterChain"));
        if (auto* arr = o->getProperty ("slots").getArray())
            for (auto& sv : *arr)
            {
                auto* s = find (sv["id"].toString()); if (s == nullptr) continue;
                s->p.fromVar (sv["strip"]);
                if (sv.hasProperty ("activeVar")) s->activeVar = jlimit (0, 2, (int) sv["activeVar"]);
                if (auto* va = sv["vars"].getArray())
                    for (int k = 0; k < jmin (3, va->size()); ++k)
                    {
                        auto& vv = va->getReference (k); auto& v = s->vars[k];
                        v.name = vv["name"].toString();
                        if (k != s->activeVar && vv["pluginId"].toString().isNotEmpty())
                        {
                            v.pluginId = vv["pluginId"].toString(); v.pluginName = vv["pluginName"].toString();
                            v.state.reset(); v.state.fromBase64Encoding (vv["state"].toString());
                        }
                    }
                for (auto k : { "on", "lo", "hi", "oct", "semi", "outPair", "room", "dlyDiv", "dlyFb", "velLo", "velHi", "noSus", "midiCh", "velCurve" })
                    if (sv.hasProperty (k)) setParam (s->id + "." + k, sv[k]);
                if (sv.hasProperty ("chain")) chainFromVar (*s, sv["chain"]);
                const String src = sv["src"].toString();
                if (src == "plugin" && sv["pluginId"].toString().isNotEmpty())
                {
                    MemoryBlock mb; mb.fromBase64Encoding (sv["state"].toString());
                    const String e = loadPlugin (s->id, sv["pluginId"].toString(), mb.getSize() > 0 ? &mb : nullptr);
                    if (e.isNotEmpty()) { DBG ("No se pudo restaurar " << s->id << ": " << e); }
                }
                else if (src == "input") setInputSource (s->id, (int) sv["inL"], (int) sv["inR"]);
            }
        if (auto* arr = o->getProperty ("loops").getArray())
            for (int i = 0; i < jmin (8, arr->size()); ++i)
            {
                auto& lv = arr->getReference (i);
                loops[i]->loop = (bool) lv["loop"]; loops[i]->vol = (float) (double) lv["vol"];
                const File f (lv["path"].toString());
                if (lv["path"].toString().isNotEmpty() && f.existsAsFile()) loadLoop (i, f);
            }
        if (o->hasProperty ("pads")) pads.fromVar (o->getProperty ("pads"));
        if (o->hasProperty ("multicore")) multicore = (bool) o->getProperty ("multicore");
        if (o->hasProperty ("keepAwake")) keepAwake = (bool) o->getProperty ("keepAwake");
    }
    applyKeepAwake();
    // Los pads atmosféricos ya no usan plugins: se libera el que hubiera de versiones anteriores
    if (auto* d = find ("drone"); d != nullptr && d->src != Slot::Src::none) clearSource ("drone");
    chainLoading = false;
}

void AudioEngine::saveState()
{
    if (props == nullptr) return;
    auto* settings = props->getUserSettings();
    if (auto xml = deviceManager.createStateXml()) settings->setValue ("audioDevice", xml.get());
    if (auto xml = knownPlugins.createXml()) settings->setValue ("pluginList", xml.get());

    auto* o = new DynamicObject();
    o->setProperty ("tr", transpose.load()); o->setProperty ("bpm", bpm.load()); o->setProperty ("beats", beatsPerBar.load());
    o->setProperty ("quant", quant.load()); o->setProperty ("clickVol", clickVol.load()); o->setProperty ("clickOn", clickOn.load());
    o->setProperty ("clickOut", clickOutPair.load()); o->setProperty ("loopsVol", loopsStrip.vol.load());
    o->setProperty ("velInMin", velInMin.load()); o->setProperty ("velInMax", velInMax.load()); o->setProperty ("velOutMin", velOutMin.load());
    o->setProperty ("velOutMax", velOutMax.load()); o->setProperty ("velFixed", velFixed.load()); o->setProperty ("velGamma", velGamma.load());
    o->setProperty ("susInvert", susInvert.load());
    o->setProperty ("master", master.p.toVar());
    o->setProperty ("masterChain", chainToVar (master, true));
    Array<var> arr;
    for (auto* s : slots)
    {
        auto* so = new DynamicObject();
        so->setProperty ("id", s->id);
        so->setProperty ("src", s->src == Slot::Src::plugin ? "plugin" : s->src == Slot::Src::input ? "input" : "none");
        so->setProperty ("pluginId", s->pluginId);
        if (s->plugin != nullptr)
        {
            MemoryBlock mb; s->plugin->getStateInformation (mb);
            so->setProperty ("state", mb.toBase64Encoding());
        }
        so->setProperty ("inL", s->inL.load()); so->setProperty ("inR", s->inR.load()); so->setProperty ("outPair", s->outPair.load());
        so->setProperty ("on", s->on.load()); so->setProperty ("lo", s->lo.load()); so->setProperty ("hi", s->hi.load());
        so->setProperty ("oct", s->oct.load()); so->setProperty ("semi", s->semi.load());
        if (s->kind == Slot::Kind::layer)
        {
            so->setProperty ("activeVar", s->activeVar);
            Array<var> va;
            for (int k = 0; k < 3; ++k)
            {
                auto& v = s->vars[k]; auto* vo = new DynamicObject();
                vo->setProperty ("name", v.name);
                if (k != s->activeVar && v.pluginId.isNotEmpty())
                {
                    vo->setProperty ("pluginId", v.pluginId); vo->setProperty ("pluginName", v.pluginName);
                    MemoryBlock mb;
                    if (v.inst != nullptr) v.inst->getStateInformation (mb);
                    else if (s->tail != nullptr && s->tailVar == k) s->tail->getStateInformation (mb);
                    else mb = v.state;
                    vo->setProperty ("state", mb.toBase64Encoding());
                }
                va.add (var (vo));
            }
            so->setProperty ("vars", va);
        }
        so->setProperty ("velLo", s->velLo.load()); so->setProperty ("velHi", s->velHi.load()); so->setProperty ("noSus", s->noSus.load()); so->setProperty ("midiCh", s->midiCh.load());
        so->setProperty ("room", s->roomSize.load()); so->setProperty ("dlyDiv", s->delay.division.load()); so->setProperty ("dlyFb", s->delay.feedback.load());
        so->setProperty ("strip", s->p.toVar());
        so->setProperty ("chain", chainToVar (*s, true));
        so->setProperty ("velCurve", velCurveVar (*s, true));
        arr.add (var (so));
    }
    o->setProperty ("slots", arr);
    Array<var> la;
    for (auto* L : loops)
    {
        auto* lo = new DynamicObject();
        lo->setProperty ("path", L->data.getNumSamples() > 0 ? loopPaths[loops.indexOf (L)] : String());
        lo->setProperty ("loop", L->loop.load()); lo->setProperty ("vol", L->vol.load());
        la.add (var (lo));
    }
    o->setProperty ("loops", la);
    o->setProperty ("pads", pads.toVar (true));
    o->setProperty ("multicore", multicore.load());
    o->setProperty ("keepAwake", keepAwake.load());
    settings->setValue ("engine", JSON::toString (var (o), true));
    props->saveIfNeeded();
}

void AudioEngine::changeListenerCallback (ChangeBroadcaster* source)
{
    // Guardado liviano: no pide el estado completo de Kontakt/Nexus cada vez que cambia la lista o el dispositivo
    if (props == nullptr) return;
    if (source == &deviceManager) { if (auto xml = deviceManager.createStateXml()) props->getUserSettings()->setValue ("audioDevice", xml.get()); props->saveIfNeeded(); }
    else savePluginList();
}

void AudioEngine::savePluginList()
{
    if (props == nullptr) return;
    if (auto xml = knownPlugins.createXml()) props->getUserSettings()->setValue ("pluginList", xml.get());
    props->saveIfNeeded();
}

int AudioEngine::shapeVelocity (int v) const
{
    if (const int fixed = velFixed.load(); fixed > 0) return jlimit (1, 127, fixed);
    const int inMin = velInMin.load(), inMax = jmax (inMin + 1, velInMax.load());
    float x = jlimit (0.0f, 1.0f, (float) (v - inMin) / (float) (inMax - inMin));
    x = std::pow (x, jlimit (0.25f, 4.0f, velGamma.load()));
    const int outMin = velOutMin.load(), outMax = jmax (outMin, velOutMax.load());
    return jlimit (1, 127, (int) std::lround (outMin + x * (float) (outMax - outMin)));
}

void AudioEngine::configureBuses (AudioPluginInstance& inst, bool isInstrument)
{
    // Solo la salida principal en estéreo (Kontakt trae 16 salidas: procesarlas todas gasta CPU sin necesidad)
    auto layout = inst.getBusesLayout();
    for (int i = 0; i < layout.outputBuses.size(); ++i)
        layout.outputBuses.getReference (i) = i == 0 ? AudioChannelSet::stereo() : AudioChannelSet::disabled();
    for (int i = 0; i < layout.inputBuses.size(); ++i)
        layout.inputBuses.getReference (i) = (i == 0 && ! isInstrument) ? AudioChannelSet::stereo() : (isInstrument ? AudioChannelSet::disabled() : layout.inputBuses[i]);
    if (! inst.setBusesLayout (layout))
    {
        // Si el plugin no acepta ese formato, al menos asegura la salida principal
        if (auto* out = inst.getBus (false, 0)) out->enable (true);
        if (! isInstrument) if (auto* in = inst.getBus (true, 0)) in->enable (true);
    }
}

void AudioEngine::enableAllMidiInputs()
{
    for (auto& d : MidiInput::getAvailableDevices())
    {
        if (! deviceManager.isMidiInputDeviceEnabled (d.identifier)) deviceManager.setMidiInputDeviceEnabled (d.identifier, true);
        deviceManager.removeMidiInputDeviceCallback (d.identifier, this);
        deviceManager.addMidiInputDeviceCallback (d.identifier, this);
    }
    autoSelectMidiOutput();
}

// Si no hay salida MIDI elegida (o la elegida ya no existe), usa la de TouchOSC Bridge / loopMIDI / red,
// para que TouchOSC reciba los cambios hechos en el PC sin configurar nada.
void AudioEngine::autoSelectMidiOutput()
{
    const auto devs = MidiOutput::getAvailableDevices();
    const auto cur = deviceManager.getDefaultMidiOutputIdentifier();
    for (auto& d : devs) if (cur.isNotEmpty() && d.identifier == cur) return;
    for (const char* key : { "touchosc", "loopmidi", "rtpmidi", "network" })
        for (auto& d : devs)
            if (d.name.containsIgnoreCase (key)) { deviceManager.setDefaultMidiOutputDevice (d.identifier); return; }
}

var AudioEngine::listMidiOutputs()
{
    Array<var> names;
    for (auto& d : MidiOutput::getAvailableDevices()) names.add (d.name);
    String cur; const auto id = deviceManager.getDefaultMidiOutputIdentifier();
    for (auto& d : MidiOutput::getAvailableDevices()) if (d.identifier == id) cur = d.name;
    auto* o = new DynamicObject(); o->setProperty ("outputs", names); o->setProperty ("current", cur);
    return var (o);
}

void AudioEngine::setMidiOutputByName (const String& name)
{
    if (name.isEmpty()) { deviceManager.setDefaultMidiOutputDevice ({}); return; }
    for (auto& d : MidiOutput::getAvailableDevices())
        if (d.name == name) { deviceManager.setDefaultMidiOutputDevice (d.identifier); return; }
}

//==============================================================================
void AudioEngine::prepareSlot (Slot& s)
{
    s.dsp.prepare (sampleRate, blockSize);
    if (s.plugin != nullptr)
    {
        s.plugin->setRateAndBufferSizeDetails (sampleRate, blockSize);
        s.plugin->prepareToPlay (sampleRate, blockSize);
        s.pluginChannels = jmax (2, s.plugin->getTotalNumInputChannels(), s.plugin->getTotalNumOutputChannels());
    }
    s.work.setSize (jmax (2, s.pluginChannels), blockSize, false, true, true);
    if (s.tail != nullptr) { s.tail->setRateAndBufferSizeDetails (sampleRate, blockSize); s.tail->prepareToPlay (sampleRate, blockSize); }
    s.tailWork.setSize (jmax (2, s.tailChannels), blockSize, false, true, true);
    s.tailMidi.ensureSize (8192);
    for (auto& node : s.chain) node->prepare (sampleRate, blockSize);
    s.reverb.prepare ({ sampleRate, (uint32) blockSize, 2 }); s.reverb.reset();
    s.delay.prepare (sampleRate);
}

void AudioEngine::audioDeviceAboutToStart (AudioIODevice* d)
{
    const SpinLock::ScopedLockType sl (lock);
    sampleRate = d->getCurrentSampleRate();
    blockSize = jmax (32, d->getCurrentBufferSizeSamples());
    collector.reset (sampleRate);
    for (auto* b : { &masterBuf, &sendABuf, &sendBBuf, &loopsBuf, &clickBuf }) b->setSize (2, blockSize, false, true, true);
    filtered.ensureSize (8192);
    for (auto* s : slots) prepareSlot (*s);
    master.dsp.prepare (sampleRate, blockSize);
    for (auto& node : master.chain) node->prepare (sampleRate, blockSize);
    loopsDsp.prepare (sampleRate, blockSize);
    pads.prepare (sampleRate, blockSize);
    workers.start (blockSize, sampleRate);
}

void AudioEngine::audioDeviceStopped()
{
    workers.stop();
    const SpinLock::ScopedLockType sl (lock);
    for (auto* s : slots)
    {
        if (s->plugin != nullptr) s->plugin->releaseResources();
        for (auto& node : s->chain) if (node->plugin != nullptr) node->plugin->releaseResources();
    }
    for (auto& node : master.chain) if (node->plugin != nullptr) node->plugin->releaseResources();
}

void AudioEngine::handleIncomingMidiMessage (MidiInput*, const MidiMessage& m)
{
    if (m.isActiveSense() || m.isMidiClock() || m.isSysEx()) return;
    collector.addMessageToQueue (m);
    const auto* d = m.getRawData();
    const uint32 packed = (uint32) d[0] | ((uint32) (m.getRawDataSize() > 1 ? d[1] : 0) << 8) | ((uint32) (m.getRawDataSize() > 2 ? d[2] : 0) << 16);
    const SpinLock::ScopedLockType sl (uiFifoLock);
    if (uiFifo.getFreeSpace() > 0) { const auto w = uiFifo.write (1); if (w.blockSize1 > 0) uiBuf[(size_t) w.startIndex1] = packed; }
}

void AudioEngine::popMidiForUi (Array<var>& out)
{
    const auto r = uiFifo.read (uiFifo.getNumReady());
    auto add = [&] (int start, int size) { for (int i = 0; i < size; ++i) { const uint32 v = uiBuf[(size_t) (start + i)]; out.add (Array<var> { (int) (v & 0xff), (int) ((v >> 8) & 0xff), (int) ((v >> 16) & 0xff) }); } };
    add (r.startIndex1, r.blockSize1); add (r.startIndex2, r.blockSize2);
}

//==============================================================================
void AudioEngine::buildLayerMidi (Slot& s, const MidiBuffer& src)
{
    s.midi.clear();
    const int tr = transpose.load(), off = tr + s.oct.load() * 12 + s.semi.load();
    const bool on = s.on.load(); const int lo = s.lo.load(), hi = s.hi.load();
    const int vLo = s.velLo.load(), vHi = s.velHi.load(), ch = s.midiCh.load();
    const bool noSus = s.noSus.load();
    for (const auto meta : src)
    {
        auto m = meta.getMessage(); const int pos = meta.samplePosition;
        if (ch > 0 && m.getChannel() != ch && ! m.isNoteOff()) continue;
        if (m.isNoteOn())
        {
            const int nIn = m.getNoteNumber();
            if (! on || nIn < lo || nIn > hi) continue;
            int vel = shapeVelocity (m.getVelocity());
            if (s.velCurveOn.load()) vel = jlimit (1, 127, (int) s.velLut[vel].load());
            if (vel < vLo || vel > vHi) continue;
            const int nOut = nIn + off; if (nOut < 0 || nOut > 127) continue;
            if (s.noteMap[nIn] >= 0) s.midi.addEvent (MidiMessage::noteOff (1, s.noteMap[nIn]), pos);
            s.noteMap[nIn] = nOut;
            s.midi.addEvent (MidiMessage::noteOn (1, nOut, (uint8) vel), pos);
        }
        else if (m.isNoteOff())
        {
            const int nIn = m.getNoteNumber();
            if (s.noteMap[nIn] >= 0) { s.midi.addEvent (MidiMessage::noteOff (1, s.noteMap[nIn], m.getVelocity()), pos); s.noteMap[nIn] = -1; }
        }
        else if (m.isController() || m.isPitchWheel() || m.isChannelPressure() || m.isAftertouch())
        {
            if (noSus && m.isController() && (m.getControllerNumber() == 64 || m.getControllerNumber() == 66)) continue;
            if (m.isController() && m.getControllerNumber() == 64 && susInvert.load())
                m = MidiMessage::controllerEvent (m.getChannel(), 64, 127 - m.getControllerValue());
            m.setChannel (1); s.midi.addEvent (m, pos);
        }
    }
}

void AudioEngine::renderSlot (Slot& s, const float* const* in, int numIn, int n)
{
    auto& w = s.work;
    if (s.kind != Slot::Kind::fx) for (int c = 0; c < w.getNumChannels(); ++c) w.clear (c, 0, n);
    else for (int c = 2; c < w.getNumChannels(); ++c) w.clear (c, 0, n);

    // El sonido anterior (tras cambiar entre A/B/C) recibe todo menos notas nuevas, para que las sostenidas terminen bien
    const bool hasTail = s.tail != nullptr && s.tailLeft.load() > 0;
    if (hasTail)
    {
        s.tailMidi.clear();
        for (const auto m : s.midi) { const auto msg = m.getMessage(); if (! msg.isNoteOn()) s.tailMidi.addEvent (msg, m.samplePosition); }
    }
    if (s.src == Slot::Src::plugin && s.plugin != nullptr)
    {
        AudioBuffer<float> view (w.getArrayOfWritePointers(), jmin (w.getNumChannels(), s.pluginChannels), n);
        s.plugin->processBlock (view, s.midi);
        if (s.plugin->getTotalNumOutputChannels() == 1) w.copyFrom (1, 0, w, 0, 0, n);
    }
    if (hasTail && s.tailWork.getNumSamples() >= n)
    {
        auto& tw = s.tailWork;
        for (int c = 0; c < tw.getNumChannels(); ++c) tw.clear (c, 0, n);
        AudioBuffer<float> tv (tw.getArrayOfWritePointers(), jmin (tw.getNumChannels(), s.tailChannels), n);
        s.tail->processBlock (tv, s.tailMidi);
        if (s.tail->getTotalNumOutputChannels() == 1) tw.copyFrom (1, 0, tw, 0, 0, n);
        const int left = s.tailLeft.load(), fadeLen = jmax (1, s.tailTotal / 3);   // se desvanece en el último tercio
        const float g0 = jmin (1.0f, (float) left / (float) fadeLen), g1 = jmin (1.0f, (float) jmax (0, left - n) / (float) fadeLen);
        w.addFromWithRamp (0, 0, tw.getReadPointer (0), n, g0, g1);
        w.addFromWithRamp (1, 0, tw.getReadPointer (1), n, g0, g1);
        s.tailLeft = jmax (0, left - n);
    }
    else if (s.src == Slot::Src::input && s.kind != Slot::Kind::fx)
    {
        const int l = s.inL.load(), r = s.inR.load();
        if (l >= 0 && l < numIn && in[l] != nullptr) w.copyFrom (0, 0, in[l], n);
        if (r >= 0 && r < numIn && in[r] != nullptr) w.copyFrom (1, 0, in[r], n);
        else if (l >= 0 && l < numIn && in[l] != nullptr) w.copyFrom (1, 0, in[l], n);
    }
    else if (s.kind == Slot::Kind::fx)
    {
        if (s.id == "fxA")
        {
            dsp::Reverb::Parameters rp; rp.roomSize = jlimit (0.0f, 1.0f, s.roomSize.load()); rp.damping = 0.45f; rp.wetLevel = 1.0f; rp.dryLevel = 0.0f; rp.width = 1.0f;
            s.reverb.setParameters (rp);
            dsp::AudioBlock<float> blk (w.getArrayOfWritePointers(), 2, (size_t) n);
            s.reverb.process (dsp::ProcessContextReplacing<float> (blk));
        }
        else s.delay.process (w, n, bpm.load());
    }
}

void AudioEngine::peak (Slot& s, int n)
{
    const float l = s.work.getMagnitude (0, 0, n), r = s.work.getMagnitude (1, 0, n);
    if (l > s.peakL.load()) s.peakL = l;
    if (r > s.peakR.load()) s.peakR = r;
}

void AudioEngine::processJob (Slot& s)
{
    ScopedNoDenormals nd;   // también en los hilos de apoyo
    const int n = curN;
    if (s.kind == Slot::Kind::drone)
    {
        // Pads atmosféricos: audio de los sets (MP3/WAV), no un plugin
        s.work.clear (0, 0, n); s.work.clear (1, 0, n);
        pads.render (s.work, n);
    }
    else renderSlot (s, curIn, curNumIn, n);
    s.dsp.pre (s.work, n, s.p);
    runChain (s, s.work, n);
    s.dsp.post (s.work, n, s.p, s.p.mute.load() || (curAnySolo && ! s.p.solo.load()));
    peak (s, n);
}

void AudioEngine::mixInto (AudioBuffer<float>& dst, const AudioBuffer<float>& src, int n, float g)
{
    dst.addFrom (0, 0, src, 0, 0, n, g); dst.addFrom (1, 0, src, 1, 0, n, g);
}

void AudioEngine::audioDeviceIOCallbackWithContext (const float* const* in, int numIn, float* const* out, int numOut,
                                                    int numSamples, const AudioIODeviceCallbackContext&)
{
    ScopedNoDenormals nd;
    const auto t0 = Time::getHighResolutionTicks();
    for (int c = 0; c < numOut; ++c) if (out[c] != nullptr) FloatVectorOperations::clear (out[c], numSamples);
    struct LoadMeter
    {
        AudioEngine& e; int64 t0; int ns;
        ~LoadMeter()
        {
            const double used = Time::highResolutionTicksToSeconds (Time::getHighResolutionTicks() - t0);
            const double avail = ns / jmax (8000.0, e.sampleRate);
            const float load = (float) (used / avail);
            if (load > e.loadPeak.load()) e.loadPeak = load;
            if (load > 0.98f) ++e.overloads;
        }
    } loadMeter { *this, t0, numSamples };
    const SpinLock::ScopedTryLockType tl (lock);
    if (! tl.isLocked() || blockSize <= 0) return;

    // JUCE añade al buffer sin vaciarlo: hay que limpiarlo en cada bloque o las notas se repiten sin fin
    incoming.clear();
    collector.removeNextBlockOfMessages (incoming, numSamples);

    for (int done = 0; done < numSamples; )
    {
        const int n = jmin (blockSize, numSamples - done);

        // MIDI de este tramo, sin los controles asignados a la interfaz
        filtered.clear();
        {
            const SpinLock::ScopedTryLockType ml (mapLock);
            for (const auto meta : incoming)
            {
                if (meta.samplePosition < done || meta.samplePosition >= done + n) continue;
                const auto m = meta.getMessage();
                if (ml.isLocked() && ! mapped.empty())
                {
                    const int ch = m.getChannel();
                    if ((m.isNoteOnOrOff() && mapped.count (key (1, ch, m.getNoteNumber())))
                        || (m.isController() && mapped.count (key (2, ch, m.getControllerNumber())))) continue;
                }
                filtered.addEvent (m, meta.samplePosition - done);
            }
        }

        const bool doPanic = panicFlag.exchange (false);

        // Transporte y metrónomo
        clickBuf.clear (0, n);
        if (startRequested.exchange (false)) { transportPos = 0; nextBeatPos = 0; beatIndex = 0; }
        if (running.load())
        {
            const double beatLen = sampleRate * 60.0 / jmax (30.0f, bpm.load());
            auto* cl = clickBuf.getWritePointer (0);
            for (int i = 0; i < n; ++i)
            {
                if (transportPos >= nextBeatPos)
                {
                    const int b = beatIndex % jmax (1, beatsPerBar.load());
                    clickDown = (b == 0); clickLeft = (int) (sampleRate * 0.045); clickPhase = 0; lastBeat = b;
                    nextBeatPos += beatLen; ++beatIndex;
                }
                if (clickLeft > 0)
                {
                    const double f = clickDown ? 1600.0 : 1050.0;
                    const float env = (float) clickLeft / (float) (sampleRate * 0.045);
                    cl[i] = (float) std::sin (clickPhase) * env * env * (clickDown ? 0.9f : 0.55f);
                    clickPhase += MathConstants<double>::twoPi * f / sampleRate; --clickLeft;
                }
                transportPos += 1.0;
            }
            clickBuf.copyFrom (1, 0, clickBuf, 0, 0, n);
        }

        masterBuf.clear (0, n); sendABuf.clear (0, n); sendBBuf.clear (0, n);
        const float* inPtrs[64] = {};
        for (int c = 0; c < jmin (numIn, 64); ++c) inPtrs[c] = in[c] != nullptr ? in[c] + done : nullptr;

        // Capas y pad atmosférico
        bool anySolo = false;
        for (auto* s : slots) if (s->kind != Slot::Kind::fx && s->p.solo.load()) anySolo = true;
        int numJobs = 0;
        for (auto* s : slots)
        {
            if (s->kind == Slot::Kind::fx) continue;
            if (s->kind == Slot::Kind::layer) buildLayerMidi (*s, filtered);
            else s->midi.clear();
            if (doPanic)
            {
                s->midi.addEvent (MidiMessage::controllerEvent (1, 64, 0), 0);
                s->midi.addEvent (MidiMessage::allNotesOff (1), 0);
                s->midi.addEvent (MidiMessage::allSoundOff (1), 0);
                std::fill (std::begin (s->noteMap), std::end (s->noteMap), -1);
            }
            if (s->kind == Slot::Kind::drone || s->src != Slot::Src::none || s->tailLeft.load() > 0) jobs[numJobs++] = s;   // capa vacía: no gasta CPU
        }

        // Cada capa se procesa en su propio núcleo (el plugin, su cadena y su canal)
        curIn = inPtrs; curNumIn = jmin (numIn, 64); curN = n; curAnySolo = anySolo;
        if (multicore.load() && numJobs > 1) workers.run (numJobs, [this] (int i) { processJob (*jobs[i]); });
        else for (int i = 0; i < numJobs; ++i) processJob (*jobs[i]);

        // Suma al master, salidas directas y envíos (en orden, en este hilo)
        for (int i = 0; i < numJobs; ++i)
        {
            auto* s = jobs[i];
            const int op = s->outPair.load();
            if (op >= 0 && 2 * op + 1 < numOut)
            {
                if (out[2 * op] != nullptr) FloatVectorOperations::add (out[2 * op] + done, s->work.getReadPointer (0), n);
                if (out[2 * op + 1] != nullptr) FloatVectorOperations::add (out[2 * op + 1] + done, s->work.getReadPointer (1), n);
            }
            else mixInto (masterBuf, s->work, n);
            const float a = s->p.sendA.load(), b = s->p.sendB.load();
            if (a > 0.0001f) mixInto (sendABuf, s->work, n, a * a);
            if (b > 0.0001f) mixInto (sendBBuf, s->work, n, b * b);
        }

        // Buses de efectos
        for (auto* s : slots)
        {
            if (s->kind != Slot::Kind::fx) continue;
            auto& src = s->id == "fxA" ? sendABuf : sendBBuf;
            s->work.copyFrom (0, 0, src, 0, 0, n); s->work.copyFrom (1, 0, src, 1, 0, n);
            s->midi.clear();
            renderSlot (*s, inPtrs, 0, n);
            s->dsp.pre (s->work, n, s->p);
            runChain (*s, s->work, n);
            s->dsp.post (s->work, n, s->p, s->p.mute.load());
            peak (*s, n);
            mixInto (masterBuf, s->work, n);
        }

        // Loops
        loopsBuf.clear (0, n);
        const double beatLen = sampleRate * 60.0 / jmax (30.0f, bpm.load());
        for (auto* L : loops)
        {
            if (L->pendingStop.exchange (false)) { L->playing = false; }
            int startAt = -1;
            if (L->pendingStart.load())
            {
                const int q = quant.load();
                if (! running.load() || q == 0) startAt = 0;
                else
                {
                    const double unit = beatLen * (q == 2 ? jmax (1, beatsPerBar.load()) : 1);
                    const double p0 = transportPos - n; // posición al inicio del tramo
                    const double nb = std::ceil (p0 / unit - 1e-9) * unit;
                    if (nb - p0 < n) startAt = jmax (0, (int) (nb - p0));
                }
                if (startAt >= 0) { L->pendingStart = false; L->pos = 0.0; L->playing = true; }
            }
            if (! L->playing.load() || L->data.getNumSamples() < 2) continue;
            const int len = L->data.getNumSamples();
            const double ratio = L->fileRate / sampleRate;
            const float g = L->vol.load() * L->vol.load();
            const auto* dl = L->data.getReadPointer (0); const auto* dr = L->data.getReadPointer (L->data.getNumChannels() > 1 ? 1 : 0);
            auto* ol = loopsBuf.getWritePointer (0); auto* orr = loopsBuf.getWritePointer (1);
            for (int i = jmax (0, startAt); i < n; ++i)
            {
                int idx = (int) L->pos;
                if (idx >= len - 1)
                {
                    if (L->loop.load()) { L->pos -= (len - 1); idx = (int) L->pos; }
                    else { L->playing = false; break; }
                }
                const float fr = (float) (L->pos - idx);
                ol[i] += g * (dl[idx] + fr * (dl[idx + 1] - dl[idx]));
                orr[i] += g * (dr[idx] + fr * (dr[idx + 1] - dr[idx]));
                L->pos += ratio;
            }
        }
        loopsDsp.pre (loopsBuf, n, loopsStrip); loopsDsp.post (loopsBuf, n, loopsStrip, loopsStrip.mute.load());
        { const float m = loopsBuf.getMagnitude (0, n); if (m > loopsPeak.load()) loopsPeak = m; }
        mixInto (masterBuf, loopsBuf, n);

        // Master
        master.dsp.pre (masterBuf, n, master.p);
        runChain (master, masterBuf, n);
        master.dsp.post (masterBuf, n, master.p, master.p.mute.load());
        { const float l = masterBuf.getMagnitude (0, 0, n), r = masterBuf.getMagnitude (1, 0, n); if (l > masterPeakL.load()) masterPeakL = l; if (r > masterPeakR.load()) masterPeakR = r; }
        const int mp = jmax (0, master.outPair.load());
        if (2 * mp + 1 < numOut)
        {
            if (out[2 * mp] != nullptr) FloatVectorOperations::add (out[2 * mp] + done, masterBuf.getReadPointer (0), n);
            if (out[2 * mp + 1] != nullptr) FloatVectorOperations::add (out[2 * mp + 1] + done, masterBuf.getReadPointer (1), n);
        }
        else if (numOut > 0 && out[0] != nullptr) FloatVectorOperations::add (out[0] + done, masterBuf.getReadPointer (0), n);

        // Click (no pasa por el master: puede ir a una salida propia para los audífonos)
        if (running.load() && clickOn.load())
        {
            const float cg = clickVol.load() * clickVol.load();
            const int cp = clickOutPair.load() >= 0 ? clickOutPair.load() : mp;
            for (int c = 0; c < 2; ++c)
                if (2 * cp + c < numOut && out[2 * cp + c] != nullptr)
                    FloatVectorOperations::addWithMultiply (out[2 * cp + c] + done, clickBuf.getReadPointer (c), cg, n);
        }
        done += n;
    }
}

#if JUCE_WINDOWS
extern "C" __declspec(dllimport) unsigned long __stdcall SetThreadExecutionState (unsigned long esFlags);
#endif

// Mantiene la pantalla y el equipo despiertos mientras la app está abierta (si la opción está activa).
void AudioEngine::applyKeepAwake()
{
   #if JUCE_WINDOWS
    constexpr unsigned long ES_CONTINUOUS_ = 0x80000000ul, ES_SYSTEM_REQUIRED_ = 0x1ul, ES_DISPLAY_REQUIRED_ = 0x2ul;
    SetThreadExecutionState (keepAwake.load() ? (ES_CONTINUOUS_ | ES_SYSTEM_REQUIRED_ | ES_DISPLAY_REQUIRED_) : ES_CONTINUOUS_);
   #else
    Desktop::setScreenSaverEnabled (! keepAwake.load());
   #endif
}

//==============================================================================
bool AudioEngine::setParam (const String& path, const var& v)
{
    if (path == "tr")       { transpose = jlimit (-24, 24, (int) v); return true; }
    if (path == "multicore") { multicore = (bool) v; return true; }
    if (path == "keepAwake") { keepAwake = (bool) v; applyKeepAwake(); return true; }
    if (path.endsWith (".var")) { varSelect (path.upToFirstOccurrenceOf (".", false, false), (int) v); return true; }
    if (path == "resetLoad") { overloads = 0; return true; }
    if (path == "padFade")  { pads.fadeSec = jlimit (0.2f, 12.0f, (float) (double) v); return true; }
    if (path == "bpm")      { bpm = jlimit (30.0f, 300.0f, (float) (double) v); return true; }
    if (path == "beats")    { beatsPerBar = jlimit (1, 16, (int) v); return true; }
    if (path == "quant")    { quant = jlimit (0, 2, (int) v); return true; }
    if (path == "metro")    { const bool on = (bool) v; if (on && ! running.load()) startRequested = true; running = on; if (! on) lastBeat = -1; return true; }
    if (path == "clickVol") { clickVol = (float) (double) v; return true; }
    if (path == "clickOn")  { clickOn = (bool) v; return true; }
    if (path == "clickOut") { clickOutPair = (int) v; return true; }
    if (path == "loopsVol") { loopsStrip.vol = (float) (double) v; return true; }
    if (path == "loopsMute"){ loopsStrip.mute = (bool) v; return true; }
    if (path == "velInMin")  { velInMin = jlimit (1, 126, (int) v); return true; }
    if (path == "velInMax")  { velInMax = jlimit (2, 127, (int) v); return true; }
    if (path == "velOutMin") { velOutMin = jlimit (1, 127, (int) v); return true; }
    if (path == "velOutMax") { velOutMax = jlimit (1, 127, (int) v); return true; }
    if (path == "velFixed")  { velFixed = jlimit (0, 127, (int) v); return true; }
    if (path == "velGamma")  { velGamma = jlimit (0.25f, 4.0f, (float) (double) v); return true; }
    if (path == "susInvert") { susInvert = (bool) v; return true; }
    if (path.startsWith ("loop"))
    {
        const int i = path.fromFirstOccurrenceOf ("loop", false, false).upToFirstOccurrenceOf (".", false, false).getIntValue();
        const String f = path.fromFirstOccurrenceOf (".", false, false);
        if (! isPositiveAndBelow (i, loops.size())) return false;
        if (f == "vol")  { loops[i]->vol = (float) (double) v; return true; }
        if (f == "loop") { loops[i]->loop = (bool) v; return true; }
        return false;
    }

    auto* s = find (path.upToFirstOccurrenceOf (".", false, false));
    if (s == nullptr) return false;
    const String f = path.fromFirstOccurrenceOf (".", false, false);
    if (f.startsWithChar ('n') && f.containsChar ('.') && f.substring (1, 2).containsOnly ("0123456789"))
    {
        // Parámetro de un bloque de la cadena: "n<id>.<clave>"
        auto* node = findNode (*s, f.substring (1).upToFirstOccurrenceOf (".", false, false).getIntValue());
        if (node == nullptr) return false;
        const String k = f.fromFirstOccurrenceOf (".", false, false);
        if (k == "bypass") { node->bypass = (bool) v; return true; }
        switch (node->kind)
        {
            case ChainNode::Kind::eq:   return node->eq.setParam (k, v);
            case ChainNode::Kind::comp: return node->comp.setParam (k, v);
            case ChainNode::Kind::lim:  return node->lim.setParam (k, v);
            default: return false;
        }
    }
    if (f == "velCurve")
    {
        // { on, pts: [[x,y]...], lut: [128 valores] }
        s->velCurveOn = (bool) v["on"];
        s->velPts = v["pts"];
        if (auto* lut = v["lut"].getArray(); lut != nullptr && lut->size() >= 128)
            for (int i = 0; i < 128; ++i) s->velLut[i] = (uint8_t) jlimit (1, 127, (int) lut->getReference (i));
        return true;
    }
    if (auto* fp = s->p.f (f)) { fp->store ((float) (double) v); return true; }
    if (auto* bp = s->p.b (f)) { bp->store ((bool) v); return true; }
    if (f == "on")      { s->on = (bool) v; return true; }
    if (f == "lo")      { s->lo = jlimit (0, 127, (int) v); return true; }
    if (f == "hi")      { s->hi = jlimit (0, 127, (int) v); return true; }
    if (f == "oct")     { s->oct = jlimit (-4, 4, (int) v); return true; }
    if (f == "semi")    { s->semi = jlimit (-24, 24, (int) v); return true; }
    if (f == "outPair") { s->outPair = (int) v; return true; }
    if (f == "velLo")   { s->velLo = jlimit (1, 127, (int) v); return true; }
    if (f == "velHi")   { s->velHi = jlimit (1, 127, (int) v); return true; }
    if (f == "noSus")   { s->noSus = (bool) v; return true; }
    if (f == "midiCh")  { s->midiCh = jlimit (0, 16, (int) v); return true; }
    if (f == "inL")     { s->inL = (int) v; return true; }
    if (f == "inR")     { s->inR = (int) v; return true; }
    if (f == "room")    { s->roomSize = (float) (double) v; return true; }
    if (f == "dlyDiv")  { s->delay.division = (float) (double) v; return true; }
    if (f == "dlyFb")   { s->delay.feedback = (float) (double) v; return true; }
    return false;
}

var AudioEngine::getState()
{
    auto* o = new DynamicObject();
    o->setProperty ("tr", transpose.load()); o->setProperty ("bpm", bpm.load()); o->setProperty ("beats", beatsPerBar.load());
    o->setProperty ("quant", quant.load()); o->setProperty ("metro", running.load()); o->setProperty ("clickVol", clickVol.load());
    o->setProperty ("clickOn", clickOn.load()); o->setProperty ("clickOut", clickOutPair.load()); o->setProperty ("loopsVol", loopsStrip.vol.load());
    o->setProperty ("loopsMute", loopsStrip.mute.load());
    o->setProperty ("velInMin", velInMin.load()); o->setProperty ("velInMax", velInMax.load()); o->setProperty ("velOutMin", velOutMin.load());
    o->setProperty ("velOutMax", velOutMax.load()); o->setProperty ("velFixed", velFixed.load()); o->setProperty ("velGamma", velGamma.load());
    o->setProperty ("susInvert", susInvert.load());
    auto slotVar = [this] (Slot& s)
    {
        auto* so = new DynamicObject();
        so->setProperty ("id", s.id);
        so->setProperty ("src", s.src == Slot::Src::plugin ? "plugin" : s.src == Slot::Src::input ? "input" : "none");
        so->setProperty ("pluginName", s.pluginName); so->setProperty ("pluginId", s.pluginId);
        so->setProperty ("hasEditor", s.plugin != nullptr && s.plugin->hasEditor());
        if (s.kind == Slot::Kind::layer)
        {
            so->setProperty ("var", s.activeVar);
            Array<var> va;
            for (int k = 0; k < 3; ++k)
            {
                auto* vo = new DynamicObject(); auto& v = s.vars[k];
                const bool active = k == s.activeVar;
                vo->setProperty ("name", v.name); vo->setProperty ("plugin", active ? s.pluginName : v.pluginName);
                vo->setProperty ("has", active ? s.src == Slot::Src::plugin : v.pluginId.isNotEmpty());
                vo->setProperty ("loaded", active ? s.plugin != nullptr : (v.inst != nullptr || (s.tail != nullptr && s.tailVar == k)));
                va.add (var (vo));
            }
            so->setProperty ("vars", va);
        }
        so->setProperty ("inL", s.inL.load()); so->setProperty ("inR", s.inR.load()); so->setProperty ("outPair", s.outPair.load());
        so->setProperty ("on", s.on.load()); so->setProperty ("lo", s.lo.load()); so->setProperty ("hi", s.hi.load());
        so->setProperty ("oct", s.oct.load()); so->setProperty ("semi", s.semi.load());
        so->setProperty ("velLo", s.velLo.load()); so->setProperty ("velHi", s.velHi.load()); so->setProperty ("noSus", s.noSus.load()); so->setProperty ("midiCh", s.midiCh.load());
        so->setProperty ("room", s.roomSize.load()); so->setProperty ("dlyDiv", s.delay.division.load()); so->setProperty ("dlyFb", s.delay.feedback.load());
        so->setProperty ("strip", s.p.toVar());
        so->setProperty ("chain", chainToVar (s, false));
        so->setProperty ("velCurve", velCurveVar (s, false));
        return var (so);
    };
    Array<var> arr; for (auto* s : slots) arr.add (slotVar (*s));
    o->setProperty ("slots", arr);
    o->setProperty ("master", slotVar (master));
    Array<var> la;
    for (auto* L : loops) { auto* lo = new DynamicObject(); lo->setProperty ("name", L->name); lo->setProperty ("loop", L->loop.load()); lo->setProperty ("vol", L->vol.load()); lo->setProperty ("playing", L->playing.load() || L->pendingStart.load()); la.add (var (lo)); }
    o->setProperty ("loops", la);
    o->setProperty ("pads", pads.toVar (false));
    o->setProperty ("multicore", multicore.load());
    o->setProperty ("keepAwake", keepAwake.load());
    o->setProperty ("cores", SystemStats::getNumCpus());
    return var (o);
}

var AudioEngine::getDeviceInfo()
{
    auto* o = new DynamicObject();
    if (auto* d = deviceManager.getCurrentAudioDevice())
    {
        o->setProperty ("type", d->getTypeName()); o->setProperty ("name", d->getName());
        o->setProperty ("sampleRate", d->getCurrentSampleRate()); o->setProperty ("buffer", d->getCurrentBufferSizeSamples());
        const double lat = (d->getInputLatencyInSamples() + d->getOutputLatencyInSamples() + d->getCurrentBufferSizeSamples()) / jmax (1.0, d->getCurrentSampleRate()) * 1000.0;
        o->setProperty ("latencyMs", lat);
        Array<var> ins, outs;
        const auto inNames = d->getInputChannelNames(), outNames = d->getOutputChannelNames();
        const auto inAct = d->getActiveInputChannels(), outAct = d->getActiveOutputChannels();
        for (int i = 0; i < inNames.size(); ++i) if (inAct[i]) { auto* c = new DynamicObject(); c->setProperty ("index", i); c->setProperty ("name", inNames[i]); ins.add (var (c)); }
        for (int i = 0; i + 1 < outNames.size() + 1; i += 2) if (outAct[i]) { auto* c = new DynamicObject(); c->setProperty ("pair", i / 2); c->setProperty ("name", outNames[i] + (i + 1 < outNames.size() ? " / " + outNames[i + 1] : String())); outs.add (var (c)); }
        o->setProperty ("inputs", ins); o->setProperty ("outputs", outs);
    }
    else o->setProperty ("name", "Sin dispositivo de audio");
    Array<var> mi; for (auto& d : MidiInput::getAvailableDevices()) mi.add (d.name);
    o->setProperty ("midiInputs", mi);
    String outName; const auto outId = deviceManager.getDefaultMidiOutputIdentifier();
    for (auto& d : MidiOutput::getAvailableDevices()) if (d.identifier == outId) outName = d.name;
    o->setProperty ("midiOutput", outName);
    return var (o);
}

var AudioEngine::listPlugins()
{
    Array<var> arr;
    for (auto& t : knownPlugins.getTypes())
    {
        auto* o = new DynamicObject();
        o->setProperty ("id", t.createIdentifierString()); o->setProperty ("name", t.name); o->setProperty ("vendor", t.manufacturerName);
        o->setProperty ("instrument", t.isInstrument); o->setProperty ("format", t.pluginFormatName); o->setProperty ("category", t.category);
        arr.add (var (o));
    }
    return arr;
}

String AudioEngine::loadPlugin (const String& slotId, const String& identifier, const MemoryBlock* state)
{
    auto* s = find (slotId);
    if (s == nullptr || s == &master) return "Ranura desconocida";
    auto desc = knownPlugins.getTypeForIdentifierString (identifier);
    if (desc == nullptr) return "Ese plugin no está en la lista. Abre el escáner de plugins.";
    String err;
    auto inst = formatManager.createPluginInstance (*desc, sampleRate, blockSize, err);
    if (inst == nullptr) return err.isNotEmpty() ? err : "No se pudo cargar el plugin";
    if (state != nullptr && state->getSize() > 0) inst->setStateInformation (state->getData(), (int) state->getSize());
    configureBuses (*inst, desc->isInstrument);
    inst->setRateAndBufferSizeDetails (sampleRate, blockSize);
    inst->prepareToPlay (sampleRate, blockSize);
    const int ch = jmax (2, inst->getTotalNumInputChannels(), inst->getTotalNumOutputChannels());

    if (onPluginRemoved) onPluginRemoved (slotId);
    std::unique_ptr<AudioPluginInstance> old;
    {
        AudioBuffer<float> newWork (ch, blockSize); newWork.clear();
        const SpinLock::ScopedLockType sl (lock);
        old = std::move (s->plugin);
        s->plugin = std::move (inst);
        s->src = Slot::Src::plugin; s->pluginId = identifier; s->pluginName = desc->name; s->pluginChannels = ch;
        std::swap (s->work, newWork);
        std::fill (std::begin (s->noteMap), std::end (s->noteMap), -1);
    }
    {
        auto& v = s->vars[s->activeVar];
        if (v.name.isEmpty() || (v.pluginId.isNotEmpty() && v.pluginId != identifier)) v.name = desc->name;
        v.pluginId = identifier; v.pluginName = desc->name; v.state.reset(); v.inst.reset();
    }
    if (old != nullptr) old->releaseResources();
    if (! chainLoading) saveState();
    return {};
}

void AudioEngine::setInputSource (const String& slotId, int inL, int inR)
{
    auto* s = find (slotId); if (s == nullptr || s->kind == Slot::Kind::fx) return;
    if (onPluginRemoved) onPluginRemoved (slotId);
    std::unique_ptr<AudioPluginInstance> old;
    { const SpinLock::ScopedLockType sl (lock); old = std::move (s->plugin); s->src = Slot::Src::input; s->pluginName = {}; s->pluginId = {}; s->inL = inL; s->inR = inR; s->pluginChannels = 2; }
    { auto& v = s->vars[s->activeVar]; v.pluginId = {}; v.pluginName = {}; v.name = {}; v.state.reset(); v.inst.reset(); }
    if (old != nullptr) old->releaseResources();
    if (! chainLoading) saveState();
}


//==============================================================================
// Sonidos A/B/C por capa
std::unique_ptr<AudioPluginInstance> AudioEngine::makeInstance (const String& identifier, const MemoryBlock* state, String& err, String* nameOut)
{
    auto desc = knownPlugins.getTypeForIdentifierString (identifier);
    if (desc == nullptr) { err = "Ese plugin no está en la lista. Abre el escáner de plugins."; return {}; }
    auto inst = formatManager.createPluginInstance (*desc, sampleRate, blockSize, err);
    if (inst == nullptr) { if (err.isEmpty()) err = "No se pudo cargar el plugin"; return {}; }
    if (state != nullptr && state->getSize() > 0) inst->setStateInformation (state->getData(), (int) state->getSize());
    configureBuses (*inst, desc->isInstrument);
    inst->setRateAndBufferSizeDetails (sampleRate, blockSize);
    inst->prepareToPlay (sampleRate, blockSize);
    if (nameOut != nullptr) *nameOut = desc->name;
    return inst;
}

void AudioEngine::closeVarWindows (const String& slotId)
{
    if (! onPluginRemoved) return;
    onPluginRemoved (slotId);
    for (int k = 0; k < 3; ++k) onPluginRemoved (slotId + "@" + String (k));
}

String AudioEngine::varLoad (const String& slotId, int k, const String& identifier)
{
    auto* s = find (slotId); if (s == nullptr || s->kind != Slot::Kind::layer || k < 0 || k > 2) return "Capa desconocida";
    if (k == s->activeVar) return loadPlugin (slotId, identifier, nullptr);
    String err, nm;
    auto inst = makeInstance (identifier, nullptr, err, &nm);
    if (inst == nullptr) return err;
    closeVarWindows (slotId);
    auto& v = s->vars[k];
    if (v.name.isEmpty() || v.pluginId != identifier) v.name = nm;
    v.pluginId = identifier; v.pluginName = nm; v.state.reset();
    v.inst = std::move (inst);
    s->keepMask |= (1 << k);   // recién elegido: queda cargado para que puedas escoger el preset
    return {};
}

String AudioEngine::varSelect (const String& slotId, int k)
{
    auto* s = find (slotId); if (s == nullptr || s->kind != Slot::Kind::layer || k < 0 || k > 2) return "Capa desconocida";
    if (k == s->activeVar) return {};
    auto& nv = s->vars[k];
    const bool fromTail = s->tail != nullptr && s->tailVar == k;
    std::unique_ptr<AudioPluginInstance> next;
    if (nv.pluginId.isNotEmpty() && ! fromTail)
    {
        if (nv.inst != nullptr) next = std::move (nv.inst);
        else
        {
            String err; next = makeInstance (nv.pluginId, nv.state.getSize() > 0 ? &nv.state : nullptr, err);
            if (next == nullptr) return err;
        }
        next->setRateAndBufferSizeDetails (sampleRate, blockSize);
        next->prepareToPlay (sampleRate, blockSize);
    }
    // Guardar el preset del sonido que sale
    const int prev = s->activeVar;
    {
        auto& ov = s->vars[prev];
        if (s->plugin != nullptr && s->src == Slot::Src::plugin)
        {
            ov.state.reset(); s->plugin->getStateInformation (ov.state);
            if (ov.pluginId.isEmpty()) { ov.pluginId = s->pluginId; ov.pluginName = s->pluginName; if (ov.name.isEmpty()) ov.name = s->pluginName; }
        }
    }
    const int nextCh = fromTail ? s->tailChannels
                     : next != nullptr ? jmax (2, next->getTotalNumInputChannels(), next->getTotalNumOutputChannels()) : 2;
    const int outCh = s->pluginChannels;
    AudioBuffer<float> newWork (jmax (2, nextCh), blockSize); newWork.clear();
    AudioBuffer<float> newTail (jmax (2, outCh), blockSize); newTail.clear();
    s->tailMidi.ensureSize (8192);
    const bool hadSound = s->src == Slot::Src::plugin && s->plugin != nullptr;

    std::unique_ptr<AudioPluginInstance> leftover; int leftoverVar = -1;
    {
        const SpinLock::ScopedLockType sl (lock);
        if (fromTail) next = std::move (s->tail);
        else if (s->tail != nullptr) { leftover = std::move (s->tail); leftoverVar = s->tailVar; }
        if (hadSound)
        {
            s->tail = std::move (s->plugin); s->tailVar = prev; s->tailChannels = outCh;
            s->tailTotal = (int) (sampleRate * 4.0); s->tailLeft = s->tailTotal;
            std::swap (s->tailWork, newTail);
        }
        else { s->plugin.reset(); s->tailLeft = 0; }
        s->plugin = std::move (next);
        s->src = s->plugin != nullptr ? Slot::Src::plugin : Slot::Src::none;
        s->pluginId = nv.pluginId; s->pluginName = nv.pluginName; s->pluginChannels = jmax (2, nextCh);
        std::swap (s->work, newWork);
        s->activeVar = k;
    }
    if (leftover != nullptr)
    {
        leftover->reset();
        auto& lv = s->vars[leftoverVar];
        if (leftoverVar != s->activeVar && lv.pluginId.isNotEmpty() && lv.inst == nullptr) lv.inst = std::move (leftover);
        else { closeVarWindows (slotId); leftover->releaseResources(); leftover.reset(); }
    }
    enforceKeep (*s);
    return {};
}

void AudioEngine::varClear (const String& slotId, int k)
{
    auto* s = find (slotId); if (s == nullptr || s->kind != Slot::Kind::layer || k < 0 || k > 2) return;
    if (k == s->activeVar) { clearSource (slotId); return; }
    closeVarWindows (slotId);
    auto& v = s->vars[k]; v.inst.reset(); v.pluginId = {}; v.pluginName = {}; v.name = {}; v.state.reset();
}

String AudioEngine::varCopy (const String& slotId, int from, int to)
{
    auto* s = find (slotId); if (s == nullptr || s->kind != Slot::Kind::layer || from == to || from < 0 || from > 2 || to < 0 || to > 2) return "Capa desconocida";
    auto& f = s->vars[from];
    MemoryBlock st; String id = f.pluginId, pname = f.pluginName;
    if (from == s->activeVar) { if (s->plugin == nullptr || s->src != Slot::Src::plugin) return "Ese sonido está vacío"; s->plugin->getStateInformation (st); id = s->pluginId; pname = s->pluginName; }
    else if (f.inst != nullptr) f.inst->getStateInformation (st);
    else st = f.state;
    if (id.isEmpty()) return "Ese sonido está vacío";
    const String nm = (f.name.isNotEmpty() ? f.name : pname) + " (copia)";
    if (to == s->activeVar)
    {
        const String e = loadPlugin (slotId, id, &st); if (e.isNotEmpty()) return e;
        s->vars[to].name = nm; return {};
    }
    closeVarWindows (slotId);
    auto& t = s->vars[to]; t.inst.reset(); t.pluginId = id; t.pluginName = pname; t.name = nm; t.state = st;
    enforceKeep (*s);
    return {};
}

void AudioEngine::varRename (const String& slotId, int k, const String& name)
{
    auto* s = find (slotId); if (s == nullptr || k < 0 || k > 2) return;
    s->vars[k].name = name.substring (0, 60);
}

void AudioEngine::varKeep (const String& slotId, int mask)
{
    auto* s = find (slotId); if (s == nullptr || s->kind != Slot::Kind::layer) return;
    s->keepMask = mask & 7;
    enforceKeep (*s);
}

// Descarga los sonidos en espera que ya no se necesitan (guardando su preset). Los que faltan se cargan de a uno en tickVariants().
void AudioEngine::enforceKeep (Slot& s)
{
    for (int k = 0; k < 3; ++k)
    {
        if (k == s.activeVar) continue;
        auto& v = s.vars[k];
        if (v.inst != nullptr && ! ((s.keepMask >> k) & 1))
        {
            closeVarWindows (s.id);
            v.state.reset(); v.inst->getStateInformation (v.state);
            v.inst->releaseResources(); v.inst.reset();
        }
    }
}

void AudioEngine::tickVariants()
{
    // 1) El sonido anterior ya terminó: vuelve a quedar en espera (o se descarga)
    for (auto* s : slots)
    {
        if (s->kind != Slot::Kind::layer || s->tail == nullptr || s->tailLeft.load() > 0) continue;
        std::unique_ptr<AudioPluginInstance> t; int tv;
        { const SpinLock::ScopedLockType sl (lock); t = std::move (s->tail); tv = s->tailVar; s->tailVar = -1; }
        if (t == nullptr) continue;
        t->reset();
        auto& v = s->vars[jlimit (0, 2, tv)];
        if (tv >= 0 && tv != s->activeVar && v.pluginId.isNotEmpty() && v.inst == nullptr) v.inst = std::move (t);
        else { closeVarWindows (s->id); t->releaseResources(); }
        enforceKeep (*s);
    }
    // 2) Cargar en segundo plano un sonido que se va a necesitar (uno por vuelta para no trabar la interfaz)
    for (auto* s : slots)
    {
        if (s->kind != Slot::Kind::layer) continue;
        for (int k = 0; k < 3; ++k)
        {
            auto& v = s->vars[k];
            if (k == s->activeVar || ! ((s->keepMask >> k) & 1) || v.pluginId.isEmpty() || v.inst != nullptr) continue;
            if (s->tail != nullptr && s->tailVar == k) continue;
            String err; v.inst = makeInstance (v.pluginId, v.state.getSize() > 0 ? &v.state : nullptr, err);
            if (v.inst == nullptr) { DBG ("No se pudo precargar " << s->id << "@" << k << ": " << err); s->keepMask &= ~(1 << k); }
            return;
        }
    }
}

var AudioEngine::exportSlot (const String& slotId)
{
    auto* s = find (slotId); if (s == nullptr) return {};
    auto* o = new DynamicObject();
    o->setProperty ("v", 1);
    o->setProperty ("src", s->src == Slot::Src::plugin ? "plugin" : s->src == Slot::Src::input ? "input" : "none");
    if (s->src == Slot::Src::plugin && s->plugin != nullptr)
    {
        o->setProperty ("pluginId", s->pluginId); o->setProperty ("pluginName", s->pluginName);
        MemoryBlock mb; s->plugin->getStateInformation (mb); o->setProperty ("state", mb.toBase64Encoding());
    }
    o->setProperty ("inL", s->inL.load()); o->setProperty ("inR", s->inR.load());
    o->setProperty ("chain", chainToVar (*s, true));
    o->setProperty ("strip", s->p.toVar());
    o->setProperty ("velCurve", velCurveVar (*s, true));
    o->setProperty ("lo", s->lo.load()); o->setProperty ("hi", s->hi.load()); o->setProperty ("oct", s->oct.load()); o->setProperty ("semi", s->semi.load());
    o->setProperty ("velLo", s->velLo.load()); o->setProperty ("velHi", s->velHi.load()); o->setProperty ("noSus", s->noSus.load()); o->setProperty ("midiCh", s->midiCh.load());
    return var (o);
}

String AudioEngine::importSlot (const String& slotId, const var& p, bool withZone)
{
    auto* s = find (slotId); if (s == nullptr || ! p.isObject()) return "Preset no válido";
    const bool wasLoading = chainLoading; chainLoading = true;
    String err;
    const String src = p["src"].toString();
    if (src == "plugin")
    {
        MemoryBlock mb; mb.fromBase64Encoding (p["state"].toString());
        err = loadPlugin (slotId, p["pluginId"].toString(), mb.getSize() > 0 ? &mb : nullptr);
        if (err.isNotEmpty()) err = "No se pudo cargar " + p["pluginName"].toString() + ": " + err;
    }
    else if (src == "input") setInputSource (slotId, (int) p["inL"], (int) p["inR"]);
    else clearSource (slotId);
    if (p.hasProperty ("chain")) chainFromVar (*s, p["chain"]);
    const float keepVol = s->p.vol.load();
    s->p.fromVar (p["strip"]);
    s->p.vol = keepVol;   // el volumen del canal lo decide la mezcla, no el preset
    for (auto k : { "velLo", "velHi", "noSus", "midiCh", "velCurve" }) if (p.hasProperty (k)) setParam (slotId + "." + k, p[k]);
    if (withZone) for (auto k : { "lo", "hi", "oct", "semi" }) if (p.hasProperty (k)) setParam (slotId + "." + k, p[k]);
    chainLoading = wasLoading;
    if (! chainLoading) saveState();
    return err;
}

void AudioEngine::clearSource (const String& slotId)
{
    auto* s = find (slotId); if (s == nullptr || s == &master) return;
    if (onPluginRemoved) onPluginRemoved (slotId);
    std::unique_ptr<AudioPluginInstance> old;
    { const SpinLock::ScopedLockType sl (lock); old = std::move (s->plugin); s->src = Slot::Src::none; s->pluginName = {}; s->pluginId = {}; s->pluginChannels = 2; }
    { auto& v = s->vars[s->activeVar]; v.pluginId = {}; v.pluginName = {}; v.name = {}; v.state.reset(); v.inst.reset(); }
    if (old != nullptr) old->releaseResources();
    if (! chainLoading) saveState();
}

AudioPluginInstance* AudioEngine::getPlugin (const String& key)
{
    if (key.containsChar ('@'))
    {
        auto* s = find (key.upToFirstOccurrenceOf ("@", false, false)); if (s == nullptr) return nullptr;
        const int k = jlimit (0, 2, key.fromFirstOccurrenceOf ("@", false, false).getIntValue());
        if (k == s->activeVar) return s->plugin.get();
        auto& v = s->vars[k];
        if (s->tail != nullptr && s->tailVar == k) return s->tail.get();
        if (v.inst == nullptr && v.pluginId.isNotEmpty())
        {
            String err; v.inst = makeInstance (v.pluginId, v.state.getSize() > 0 ? &v.state : nullptr, err);
        }
        return v.inst.get();
    }
    auto* s = find (key.upToFirstOccurrenceOf (":", false, false)); if (s == nullptr) return nullptr;
    if (! key.containsChar (':')) return s->plugin.get();
    auto* n = findNode (*s, key.fromFirstOccurrenceOf (":", false, false).getIntValue());
    return n != nullptr ? n->plugin.get() : nullptr;
}
String AudioEngine::getPluginName (const String& key)
{
    if (key.containsChar ('@'))
    {
        auto* s = find (key.upToFirstOccurrenceOf ("@", false, false)); if (s == nullptr) return {};
        const int k = jlimit (0, 2, key.fromFirstOccurrenceOf ("@", false, false).getIntValue());
        const String l = String::charToString ((juce_wchar) ('A' + k));
        return l + " · " + (s->vars[k].name.isNotEmpty() ? s->vars[k].name : s->vars[k].pluginName);
    }
    auto* s = find (key.upToFirstOccurrenceOf (":", false, false)); if (s == nullptr) return {};
    if (! key.containsChar (':')) return s->pluginName;
    auto* n = findNode (*s, key.fromFirstOccurrenceOf (":", false, false).getIntValue());
    return n != nullptr ? n->pluginName : String();
}

var AudioEngine::velCurveVar (Slot& s, bool withLut)
{
    auto* o = new DynamicObject();
    o->setProperty ("on", s.velCurveOn.load()); o->setProperty ("pts", s.velPts);
    if (withLut) { Array<var> lut; for (int i = 0; i < 128; ++i) lut.add ((int) s.velLut[i].load()); o->setProperty ("lut", lut); }
    return var (o);
}

void AudioEngine::uiNote (int note, int vel)
{
    note = jlimit (0, 127, note);
    auto m = vel > 0 ? MidiMessage::noteOn (1, note, (uint8) jlimit (1, 127, vel)) : MidiMessage::noteOff (1, note);
    m.setTimeStamp (Time::getMillisecondCounterHiRes() * 0.001);
    collector.addMessageToQueue (m);
    if (vel > 0) uiHeld.insert (note); else uiHeld.erase (note);
}

void AudioEngine::uiAllNotesOff()
{
    for (auto n : uiHeld)
    {
        auto m = MidiMessage::noteOff (1, n);
        m.setTimeStamp (Time::getMillisecondCounterHiRes() * 0.001);
        collector.addMessageToQueue (m);
    }
    uiHeld.clear();
}

void AudioEngine::panic() { panicFlag = true; pads.stop (0.08f); const SpinLock::ScopedLockType dl (droneLock); droneTarget.clear(); droneDirty = true; }

void AudioEngine::setDroneNotes (const Array<int>& notes)
{
    const SpinLock::ScopedLockType dl (droneLock);
    droneTarget.clearQuick();
    for (auto nn : notes) if (isPositiveAndBelow (nn, 128) && droneTarget.size() < 32) droneTarget.add (nn);
    droneDirty = true;
}

void AudioEngine::setMappedControls (const var& list)
{
    std::set<int> m;
    if (auto* arr = list.getArray())
        for (auto& e : *arr) m.insert (key (e["t"].toString() == "n" ? 1 : 2, (int) e["ch"], (int) e["num"]));
    const SpinLock::ScopedLockType sl (mapLock);
    mapped.swap (m);
}

void AudioEngine::sendMidiOut (const Array<var>& bytes)
{
    if (bytes.isEmpty()) return;
    auto* outDev = deviceManager.getDefaultMidiOutput();
    if (outDev == nullptr) return;
    const int b0 = (int) bytes[0], b1 = bytes.size() > 1 ? (int) bytes[1] : 0, b2 = bytes.size() > 2 ? (int) bytes[2] : 0;
    outDev->sendMessageNow (bytes.size() >= 3 ? MidiMessage (b0, b1, b2) : bytes.size() == 2 ? MidiMessage (b0, b1) : MidiMessage (b0));
}

String AudioEngine::loadLoop (int index, const File& file)
{
    if (! isPositiveAndBelow (index, loops.size())) return "Pad inválido";
    AudioFormatManager afm; afm.registerBasicFormats();
    std::unique_ptr<AudioFormatReader> reader (afm.createReaderFor (file));
    if (reader == nullptr) return "Formato de audio no soportado";
    if (reader->lengthInSamples > (int64) (reader->sampleRate * 600)) return "El audio dura más de 10 minutos";
    const int chans = reader->numChannels > 1 ? 2 : 1;
    AudioBuffer<float> data (chans, (int) reader->lengthInSamples);
    reader->read (&data, 0, (int) reader->lengthInSamples, 0, true, data.getNumChannels() > 1);
    auto* L = loops[index];
    {
        const SpinLock::ScopedLockType sl (lock);
        std::swap (L->data, data); L->fileRate = reader->sampleRate; L->playing = false; L->pendingStart = false; L->pos = 0;
        L->name = file.getFileNameWithoutExtension();
    }
    loopPaths.set (index, file.getFullPathName());
    if (! chainLoading) saveState();
    return {};
}

void AudioEngine::clearLoop (int index)
{
    if (! isPositiveAndBelow (index, loops.size())) return;
    AudioBuffer<float> empty;
    { const SpinLock::ScopedLockType sl (lock); std::swap (loops[index]->data, empty); loops[index]->playing = false; loops[index]->name = {}; }
    loopPaths.set (index, {});
    saveState();
}

void AudioEngine::triggerLoop (int index)
{
    if (! isPositiveAndBelow (index, loops.size())) return;
    auto* L = loops[index];
    if (L->data.getNumSamples() == 0) return;
    if (L->playing.load() || L->pendingStart.load()) { L->pendingStart = false; L->pendingStop = true; return; }
    L->pendingStart = true;
}

void AudioEngine::stopLoops() { for (auto* L : loops) { L->pendingStart = false; L->pendingStop = true; } }

var AudioEngine::getMeters()
{
    auto* o = new DynamicObject();
    for (auto* s : slots) o->setProperty (s->id, Array<var> { s->peakL.exchange (0.0f), s->peakR.exchange (0.0f) });
    o->setProperty ("master", Array<var> { masterPeakL.exchange (0.0f), masterPeakR.exchange (0.0f) });
    auto* gr = new DynamicObject();
    auto addGr = [gr] (Slot& s) { for (auto& nd : s.chain) if (nd->kind == ChainNode::Kind::comp) gr->setProperty (s.id + ":" + String (nd->id), nd->comp.grDb.exchange (0.0f)); };
    for (auto* s : slots) addGr (*s);
    addGr (master);
    o->setProperty ("gr", var (gr));
    o->setProperty ("load", loadPeak.exchange (0.0f));
    o->setProperty ("over", overloads.load());
    if (auto* dev = deviceManager.getCurrentAudioDevice()) o->setProperty ("xruns", dev->getXRunCount());
    o->setProperty ("loops", loopsPeak.exchange (0.0f));
    o->setProperty ("beat", running.load() ? lastBeat.load() : -1);
    Array<var> lp; for (auto* L : loops) lp.add (L->playing.load() ? 2 : L->pendingStart.load() ? 1 : 0);
    o->setProperty ("loopState", lp);
    return var (o);
}
} // namespace tev
