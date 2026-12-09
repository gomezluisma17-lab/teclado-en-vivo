// Selah Keys — pads atmosféricos desde archivos de audio (MP3, WAV…), un archivo por tonalidad.
// Se leen desde el disco en un hilo aparte (no se cargan enteros en memoria), con fundidos
// de igual potencia al cambiar de tono o de set y un loop sin cortes por fundido cruzado.
#pragma once
#include <juce_audio_utils/juce_audio_utils.h>

namespace tev
{
using namespace juce;

class PadPlayer
{
public:
    struct PadSet { int id = 0; String name; StringArray files; }; // files: 12 rutas (Do … Si), vacía si falta

    explicit PadPlayer (SpinLock& audioLock) : lock (audioLock)
    {
        fm.registerBasicFormats();
        voices.reserve (24); dying.reserve (24);
        readThread.startThread (Thread::Priority::high);
    }
    ~PadPlayer()
    {
        { const SpinLock::ScopedLockType sl (lock); dying.reserve (voices.size()); for (auto& v : voices) dying.push_back (std::move (v)); voices.clear(); }
        dying.clear();
        readThread.stopThread (3000);
    }

    // ===================== hilo de mensajes =====================
    Array<PadSet> sets; int activeSet = -1, curKey = -1, nextId = 1;
    std::atomic<float> fadeSec { 3.0f };

    static String audioWildcard() { return "*.mp3;*.wav;*.aif;*.aiff;*.flac;*.ogg;*.wma"; }

    /** Detecta la tonalidad en el nombre del archivo: "Warm Pad C#.mp3", "Pad_Db", "Re bemol", "Sol.mp3"… Devuelve 0..11 o -1. */
    static int keyFromName (const String& fileName)
    {
        String s = File (fileName).getFileNameWithoutExtension().toUpperCase()
                     .replace (CharPointer_UTF8 ("\xe2\x99\xaf"), "#").replace (CharPointer_UTF8 ("\xe2\x99\xad"), "B")
                     .replace ("SHARP", "#").replace ("FLAT", "B").replace (" BEMOL", "B").replace (" SOSTENIDO", "#");
        StringArray tok; tok.addTokens (s, " _-.,()[]{}+", {}); tok.removeEmptyStrings();
        for (int i = tok.size(); --i >= 0;)
        {
            String t = tok[i];
            for (auto suf : { "MAJOR", "MAJ", "MINOR", "MIN", "M" }) if (t.length() > 1 && t.endsWith (suf) && keyOf (t.dropLastCharacters ((int) strlen (suf))) >= 0) { t = t.dropLastCharacters ((int) strlen (suf)); break; }
            const int k = keyOf (t);
            if (k >= 0) return k;
        }
        return -1;
    }

    /** Agrega un set con los audios de una carpeta. Devuelve el resultado para la interfaz. */
    var addFolder (const File& dir)
    {
        Array<File> files = dir.findChildFiles (File::findFiles, false, audioWildcard());
        if (files.isEmpty()) files = dir.findChildFiles (File::findFiles, true, audioWildcard());
        PadSet s; s.id = nextId++; s.name = dir.getFileName(); for (int i = 0; i < 12; ++i) s.files.add ({});
        StringArray unknown, dup;
        files.sort();
        for (auto& f : files)
        {
            const int k = keyFromName (f.getFileName());
            if (k < 0) { unknown.add (f.getFileName()); continue; }
            if (s.files[k].isNotEmpty()) { dup.add (f.getFileName()); continue; }
            s.files.set (k, f.getFullPathName());
        }
        int found = 0; for (auto& p : s.files) if (p.isNotEmpty()) ++found;
        auto* o = new DynamicObject();
        if (found == 0 && unknown.isEmpty()) { o->setProperty ("error", "No encontré audios (MP3, WAV, AIFF, FLAC u OGG) en esa carpeta."); return var (o); }
        sets.add (s);
        if (activeSet < 0) activeSet = s.id;
        o->setProperty ("id", s.id); o->setProperty ("name", s.name); o->setProperty ("found", found);
        o->setProperty ("unknown", unknown); o->setProperty ("duplicates", dup);
        return var (o);
    }

    PadSet* findSet (int id) { for (auto& s : sets) if (s.id == id) return &s; return nullptr; }
    void removeSet (int id)
    {
        for (int i = sets.size(); --i >= 0;) if (sets.getReference (i).id == id) sets.remove (i);
        if (activeSet == id) { activeSet = sets.isEmpty() ? -1 : sets.getReference (0).id; if (curKey >= 0) stop (fadeSec.load()); }
    }

    /** Toca la tonalidad k (0..11) del set activo; -1 detiene con fundido. Devuelve un error legible o vacío. */
    String play (int k)
    {
        if (k < 0) { stop (fadeSec.load()); return {}; }
        auto* s = findSet (activeSet);
        if (s == nullptr) return "Primero agrega un set de pads (Pads atmosféricos → Sets).";
        const File f (s->files[jlimit (0, 11, k)]);
        static const char* es[] = { "Do","Do#","Re","Re#","Mi","Fa","Fa#","Sol","Sol#","La","La#","Si" };
        if (s->files[k].isEmpty()) return "El set \"" + s->name + "\" no tiene audio para " + es[k] + ".";
        if (! f.existsAsFile()) return "No encuentro el archivo de " + String (es[k]) + ": " + f.getFullPathName();
        auto v = makeVoice (f, k);
        if (v == nullptr) return "No pude abrir " + f.getFileName() + " (formato no soportado o archivo dañado).";
        const float sec = jmax (0.3f, fadeSec.load());
        v->setFade (1.0f, curKey < 0 ? jmin (sec, 2.0f) : sec, sampleRate);
        for (auto& o : voices) o->setFade (0.0f, sec, sampleRate);
        {
            const SpinLock::ScopedLockType sl (lock);
            if (voices.size() >= voices.capacity()) voices.front()->dead = true; // no debería pasar
            else voices.push_back (std::move (v));
        }
        curKey = k;
        return {};
    }

    void stop (float seconds)
    {
        for (auto& v : voices) v->setFade (0.0f, jmax (0.02f, seconds), sampleRate);
        curKey = -1;
    }

    String selectSet (int id)
    {
        if (findSet (id) == nullptr) return "Ese set ya no existe.";
        activeSet = id;
        return curKey >= 0 ? play (curKey) : String();
    }

    /** 30 veces por segundo: loop con fundido cruzado y limpieza de voces que ya se apagaron. */
    void tick()
    {
        for (size_t i = 0; i < voices.size(); ++i)
        {
            auto& v = *voices[i];
            if (v.dead.load() || v.target.load() <= 0.0f || v.looped || v.hardLoop) continue;
            const double xf = jlimit (2.0, 8.0, (double) fadeSec.load() + 1.0);
            const int64 pos = v.buf->getNextReadPosition();
            if (pos >= v.length - (int64) ((xf + 0.3) * v.fileRate))
            {
                v.looped = true;
                if (auto nv = makeVoice (v.file, v.key))
                {
                    nv->setFade (1.0f, (float) xf, sampleRate);
                    v.setFade (0.0f, (float) xf, sampleRate);
                    const SpinLock::ScopedLockType sl (lock);
                    if (voices.size() < voices.capacity()) voices.push_back (std::move (nv));
                }
            }
        }
        {
            const SpinLock::ScopedLockType sl (lock);
            for (auto it = voices.begin(); it != voices.end();)
                if ((*it)->dead.load()) { dying.push_back (std::move (*it)); it = voices.erase (it); } else ++it;
        }
        dying.clear(); // se destruyen fuera del bloqueo
    }

    var toVar (bool fullPaths)
    {
        Array<var> arr;
        for (auto& s : sets)
        {
            auto* o = new DynamicObject(); o->setProperty ("id", s.id); o->setProperty ("name", s.name);
            Array<var> fl;
            for (auto& p : s.files)
            {
                if (fullPaths) { fl.add (p); continue; }
                auto* f = new DynamicObject(); const File file (p);
                f->setProperty ("name", p.isEmpty() ? String() : file.getFileName()); f->setProperty ("ok", p.isNotEmpty() && file.existsAsFile());
                fl.add (var (f));
            }
            o->setProperty ("files", fl);
            arr.add (var (o));
        }
        auto* r = new DynamicObject();
        r->setProperty ("sets", arr); r->setProperty ("active", activeSet); r->setProperty ("key", curKey); r->setProperty ("fade", fadeSec.load());
        return var (r);
    }
    void fromVar (const var& v)
    {
        sets.clear();
        if (auto* arr = v["sets"].getArray())
            for (auto& sv : *arr)
            {
                PadSet s; s.id = (int) sv["id"]; s.name = sv["name"].toString();
                if (auto* fl = sv["files"].getArray()) for (auto& p : *fl) s.files.add (p.toString());
                while (s.files.size() < 12) s.files.add ({});
                sets.add (s); nextId = jmax (nextId, s.id + 1);
            }
        activeSet = v.hasProperty ("active") ? (int) v["active"] : -1;
        if (findSet (activeSet) == nullptr) activeSet = sets.isEmpty() ? -1 : sets.getReference (0).id;
        if (v.hasProperty ("fade")) fadeSec = (float) (double) v["fade"];
    }

    /** Con el bloqueo del motor tomado (inicio del dispositivo de audio). */
    void prepare (double sr, int bs)
    {
        sampleRate = sr; blockSize = bs;
        tmp.setSize (2, bs, false, true, true);
        for (auto& v : voices) { v->rs->setResamplingRatio (v->fileRate / sr); v->rs->prepareToPlay (bs, sr); }
    }

    // ===================== hilo de audio =====================
    void render (AudioBuffer<float>& out, int n)
    {
        if (tmp.getNumSamples() < n) return;
        auto* ol = out.getWritePointer (0); auto* orr = out.getWritePointer (1);
        for (auto& v : voices)
        {
            if (v->dead.load()) continue;
            tmp.clear (0, n);
            AudioSourceChannelInfo info (&tmp, 0, n);
            v->rs->getNextAudioBlock (info);
            if (v->mono) tmp.copyFrom (1, 0, tmp, 0, 0, n);
            const float* l = tmp.getReadPointer (0); const float* r = tmp.getReadPointer (1);
            float g = v->gain; const float t = v->target.load(), st = v->step.load();
            for (int i = 0; i < n; ++i)
            {
                if (g < t) g = jmin (t, g + st); else if (g > t) g = jmax (t, g - st);
                const float a = std::sin (g * MathConstants<float>::halfPi); // fundido de igual potencia
                ol[i] += l[i] * a; orr[i] += r[i] * a;
            }
            v->gain = g;
            if (t <= 0.0f && g <= 0.0f) v->dead = true;
        }
    }

private:
    struct Voice
    {
        std::unique_ptr<BufferingAudioSource> buf;   // es dueño del lector
        std::unique_ptr<ResamplingAudioSource> rs;   // se destruye antes que buf
        File file; int key = -1; int64 length = 0; double fileRate = 44100.0; bool mono = false, hardLoop = false, looped = false;
        float gain = 0.0f; std::atomic<float> target { 0.0f }, step { 0.001f }; std::atomic<bool> dead { false };
        void setFade (float to, float seconds, double sr) { step = (float) (1.0 / jmax (1.0, seconds * sr)); target = to; }
    };

    static int keyOf (const String& t)
    {
        static const std::pair<const char*, int> map[] = {
            { "C",0 },{ "C#",1 },{ "CS",1 },{ "DB",1 },{ "D",2 },{ "D#",3 },{ "DS",3 },{ "EB",3 },{ "E",4 },{ "FB",4 },{ "E#",5 },{ "F",5 },
            { "F#",6 },{ "FS",6 },{ "GB",6 },{ "G",7 },{ "G#",8 },{ "GS",8 },{ "AB",8 },{ "A",9 },{ "A#",10 },{ "AS",10 },{ "BB",10 },{ "B",11 },{ "CB",11 },
            { "DO",0 },{ "DO#",1 },{ "REB",1 },{ "RE",2 },{ "RE#",3 },{ "MIB",3 },{ "MI",4 },{ "FA",5 },{ "FA#",6 },{ "SOLB",6 },{ "SOL",7 },
            { "SOL#",8 },{ "LAB",8 },{ "LA",9 },{ "LA#",10 },{ "SIB",10 },{ "SI",11 } };
        for (auto& m : map) if (t == m.first) return m.second;
        return -1;
    }

    std::unique_ptr<Voice> makeVoice (const File& f, int key)
    {
        std::unique_ptr<AudioFormatReader> r (fm.createReaderFor (f));
        if (r == nullptr || r->lengthInSamples <= 0 || r->sampleRate <= 0) return nullptr;
        auto v = std::make_unique<Voice>();
        v->file = f; v->key = key; v->length = r->lengthInSamples; v->fileRate = r->sampleRate; v->mono = r->numChannels < 2;
        v->hardLoop = v->length < (int64) (v->fileRate * 20.0);   // audios cortos: loop directo
        auto* src = new AudioFormatReaderSource (r.release(), true);
        src->setLooping (v->hardLoop);
        v->buf = std::make_unique<BufferingAudioSource> (src, readThread, true, (int) (v->fileRate * 4), 2);
        v->rs = std::make_unique<ResamplingAudioSource> (v->buf.get(), false, 2);
        v->rs->setResamplingRatio (v->fileRate / sampleRate);
        v->rs->prepareToPlay (blockSize, sampleRate);
        AudioBuffer<float> probe (2, blockSize); AudioSourceChannelInfo info (&probe, 0, blockSize);
        v->buf->waitForNextAudioBlockReady (info, 400);   // que empiece con audio, no con silencio
        return v;
    }

    SpinLock& lock;
    AudioFormatManager fm;
    TimeSliceThread readThread { "Selah pads" };
    std::vector<std::unique_ptr<Voice>> voices, dying;
    AudioBuffer<float> tmp { 2, 512 };
    double sampleRate = 48000.0; int blockSize = 512;
};
} // namespace tev
