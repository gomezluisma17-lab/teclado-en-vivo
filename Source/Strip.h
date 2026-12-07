// Selah Keys — procesadores nativos: canal (utility y fader), EQ paramétrico, compresor, limitador, delay
#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>

namespace tev
{
using namespace juce;

/** Parámetros fijos de un canal del mezclador. Todos atómicos: la interfaz escribe, el hilo de audio lee. */
struct StripParams
{
    // Fader 0..1 (0.8 = 0 dB), paneo -1..1, ganancia de entrada (trim) en dB, envíos A/B (post-fader)
    std::atomic<float> vol { 0.8f }, pan { 0.0f }, trim { 0.0f }, sendA { 0.0f }, sendB { 0.0f };
    std::atomic<bool> mute { false }, solo { false }, phase { false }, mono { false };

    std::atomic<float>* f (const String& k)
    {
        if (k == "vol") return &vol; if (k == "pan") return &pan; if (k == "trim") return &trim;
        if (k == "sendA") return &sendA; if (k == "sendB") return &sendB;
        return nullptr;
    }
    std::atomic<bool>* b (const String& k)
    {
        if (k == "mute") return &mute; if (k == "solo") return &solo; if (k == "phase") return &phase; if (k == "mono") return &mono;
        return nullptr;
    }
    var toVar()
    {
        auto* o = new DynamicObject();
        for (auto n : { "vol", "pan", "trim", "sendA", "sendB" }) o->setProperty (n, (double) f (n)->load());
        for (auto n : { "mute", "solo", "phase", "mono" }) o->setProperty (n, b (n)->load());
        return var (o);
    }
    void fromVar (const var& v)
    {
        if (auto* o = v.getDynamicObject())
            for (auto& p : o->getProperties())
            {
                if (auto* fp = f (p.name.toString())) fp->store ((float) (double) p.value);
                else if (auto* bp = b (p.name.toString())) bp->store ((bool) p.value);
            }
    }
};

/** Ley del fader: 0.8 = 0 dB, 1.0 ≈ +3.9 dB, 0 = silencio. */
inline float faderGain (float v) { const float x = v / 0.8f; return x * x; }

/** Utility (antes de la cadena) y fader + paneo (después de la cadena). */
class StripDSP
{
public:
    void prepare (double sampleRate, int)
    {
        gain.reset (sampleRate, 0.03); gain.setCurrentAndTargetValue (0.0f);
        panL.reset (sampleRate, 0.03); panR.reset (sampleRate, 0.03);
    }
    void pre (AudioBuffer<float>& buf, int n, StripParams& p)
    {
        const float trimG = Decibels::decibelsToGain (p.trim.load());
        if (trimG != 1.0f) buf.applyGain (0, n, trimG);
        if (p.phase.load()) buf.applyGain (0, n, -1.0f);
        if (p.mono.load())
        {
            auto* l = buf.getWritePointer (0); auto* r = buf.getWritePointer (1);
            for (int i = 0; i < n; ++i) { const float m = 0.5f * (l[i] + r[i]); l[i] = r[i] = m; }
        }
    }
    void post (AudioBuffer<float>& buf, int n, StripParams& p, bool silenced)
    {
        gain.setTargetValue (silenced ? 0.0f : faderGain (p.vol.load()));
        const float pan = jlimit (-1.0f, 1.0f, p.pan.load());
        const float ang = (pan + 1.0f) * MathConstants<float>::pi * 0.25f;
        panL.setTargetValue (std::cos (ang) * MathConstants<float>::sqrt2);
        panR.setTargetValue (std::sin (ang) * MathConstants<float>::sqrt2);
        auto* l = buf.getWritePointer (0); auto* r = buf.getWritePointer (1);
        for (int i = 0; i < n; ++i)
        {
            const float g = gain.getNextValue();
            l[i] *= g * panL.getNextValue();
            r[i] *= g * panR.getNextValue();
        }
    }
private:
    SmoothedValue<float> gain, panL, panR;
};

//==============================================================================
/** EQ paramétrico de 5 bandas. Tipos: 0 corte de graves, 1 estante graves, 2 campana, 3 estante agudos, 4 corte de agudos. */
class ParamEQ
{
public:
    static constexpr int numBands = 5;
    struct Band { std::atomic<int> type { 2 }; std::atomic<float> freq { 1000.0f }, gain { 0.0f }, q { 1.0f }; std::atomic<bool> on { true }; };
    Band bands[numBands];

    ParamEQ()
    {
        const int   t[] = { 0, 1, 2, 2, 3 };
        const float f[] = { 40.0f, 120.0f, 500.0f, 2500.0f, 8000.0f };
        const float q[] = { 0.71f, 0.7f, 1.0f, 1.0f, 0.7f };
        for (int i = 0; i < numBands; ++i) { bands[i].type = t[i]; bands[i].freq = f[i]; bands[i].q = q[i]; bands[i].on = i != 0; }
    }

    void prepare (double sampleRate, int maxBlock)
    {
        sr = sampleRate;
        dsp::ProcessSpec spec { sampleRate, (uint32) maxBlock, 2 };
        for (auto& f : filters) { f.prepare (spec); f.reset(); }
        for (auto& c : cache) c = {};
    }

    void process (AudioBuffer<float>& buf, int n)
    {
        dsp::AudioBlock<float> block (buf.getArrayOfWritePointers(), 2, (size_t) n);
        dsp::ProcessContextReplacing<float> ctx (block);
        for (int i = 0; i < numBands; ++i)
        {
            auto& b = bands[i];
            if (! b.on.load()) { cache[i].active = false; continue; }
            const int type = jlimit (0, 4, b.type.load());
            const float nyq = (float) sr * 0.45f;
            const float fr = jlimit (20.0f, jmin (20000.0f, nyq), b.freq.load());
            const float g = jlimit (-24.0f, 24.0f, b.gain.load()), q = jlimit (0.1f, 18.0f, b.q.load());
            if ((type == 1 || type == 2 || type == 3) && std::abs (g) < 0.01f) { cache[i].active = false; continue; }
            auto& c = cache[i];
            if (! c.active || c.type != type || c.f != fr || c.g != g || c.q != q)
            {
                if (! c.active) filters[i].reset();
                const float lin = Decibels::decibelsToGain (g);
                switch (type)
                {
                    case 0:  *filters[i].state = AC::makeHighPass (sr, fr, q); break;
                    case 1:  *filters[i].state = AC::makeLowShelf (sr, fr, q, lin); break;
                    case 3:  *filters[i].state = AC::makeHighShelf (sr, fr, q, lin); break;
                    case 4:  *filters[i].state = AC::makeLowPass (sr, fr, q); break;
                    default: *filters[i].state = AC::makePeakFilter (sr, fr, q, lin); break;
                }
                c = { true, type, fr, g, q };
            }
            filters[i].process (ctx);
        }
    }

    bool setParam (const String& k, const var& v)
    {
        // k = "b2.f" | "b2.g" | "b2.q" | "b2.t" | "b2.on"
        if (! k.startsWithChar ('b')) return false;
        const int i = k.substring (1, 2).getIntValue(); if (! isPositiveAndBelow (i, numBands)) return false;
        const String f = k.fromFirstOccurrenceOf (".", false, false);
        auto& b = bands[i];
        if (f == "f") { b.freq = (float) (double) v; return true; }
        if (f == "g") { b.gain = (float) (double) v; return true; }
        if (f == "q") { b.q = (float) (double) v; return true; }
        if (f == "t") { b.type = jlimit (0, 4, (int) v); return true; }
        if (f == "on") { b.on = (bool) v; return true; }
        return false;
    }
    var toVar()
    {
        Array<var> arr;
        for (auto& b : bands)
        {
            auto* o = new DynamicObject();
            o->setProperty ("t", b.type.load()); o->setProperty ("f", b.freq.load()); o->setProperty ("g", b.gain.load());
            o->setProperty ("q", b.q.load()); o->setProperty ("on", b.on.load());
            arr.add (var (o));
        }
        return arr;
    }
    void fromVar (const var& v)
    {
        if (auto* arr = v.getArray())
            for (int i = 0; i < jmin (numBands, arr->size()); ++i)
            {
                auto& o = arr->getReference (i);
                for (auto k : { "t", "f", "g", "q", "on" }) if (o.hasProperty (k)) setParam ("b" + String (i) + "." + k, o[k]);
            }
    }
private:
    using Filter = dsp::ProcessorDuplicator<dsp::IIR::Filter<float>, dsp::IIR::Coefficients<float>>;
    using AC = dsp::IIR::ArrayCoefficients<float>;
    Filter filters[numBands];
    struct Cache { bool active = false; int type = -1; float f = 0, g = 0, q = 0; } cache[numBands];
    double sr = 48000.0;
};

//==============================================================================
class CompNode
{
public:
    std::atomic<float> thr { -18.0f }, ratio { 3.0f }, atk { 10.0f }, rel { 150.0f }, makeup { 0.0f };
    std::atomic<float> grDb { 0.0f }; // reducción de ganancia (para el medidor)

    void prepare (double sampleRate, int maxBlock) { comp.prepare ({ sampleRate, (uint32) maxBlock, 2 }); comp.reset(); }
    void process (AudioBuffer<float>& buf, int n)
    {
        comp.setThreshold (jlimit (-60.0f, 0.0f, thr.load())); comp.setRatio (jlimit (1.0f, 20.0f, ratio.load()));
        comp.setAttack (jlimit (0.1f, 200.0f, atk.load())); comp.setRelease (jlimit (5.0f, 2000.0f, rel.load()));
        const float in = jmax (buf.getMagnitude (0, 0, n), buf.getMagnitude (1, 0, n));
        dsp::AudioBlock<float> block (buf.getArrayOfWritePointers(), 2, (size_t) n);
        comp.process (dsp::ProcessContextReplacing<float> (block));
        const float out = jmax (buf.getMagnitude (0, 0, n), buf.getMagnitude (1, 0, n));
        if (in > 1.0e-4f) { const float gr = Decibels::gainToDecibels (out / in); if (gr < grDb.load()) grDb = gr; }
        const float mg = Decibels::decibelsToGain (makeup.load());
        if (mg != 1.0f) buf.applyGain (0, n, mg);
    }
    bool setParam (const String& k, const var& v)
    {
        const float x = (float) (double) v;
        if (k == "thr") { thr = x; return true; } if (k == "ratio") { ratio = x; return true; }
        if (k == "atk") { atk = x; return true; } if (k == "rel") { rel = x; return true; }
        if (k == "makeup") { makeup = x; return true; }
        return false;
    }
    var toVar()
    {
        auto* o = new DynamicObject();
        o->setProperty ("thr", thr.load()); o->setProperty ("ratio", ratio.load()); o->setProperty ("atk", atk.load());
        o->setProperty ("rel", rel.load()); o->setProperty ("makeup", makeup.load());
        return var (o);
    }
    void fromVar (const var& v) { if (auto* o = v.getDynamicObject()) for (auto& p : o->getProperties()) setParam (p.name.toString(), p.value); }
private:
    dsp::Compressor<float> comp;
};

class LimNode
{
public:
    std::atomic<float> ceil { -0.5f }, rel { 80.0f };
    void prepare (double sampleRate, int maxBlock) { lim.prepare ({ sampleRate, (uint32) maxBlock, 2 }); lim.reset(); }
    void process (AudioBuffer<float>& buf, int n)
    {
        lim.setThreshold (jlimit (-30.0f, 0.0f, ceil.load())); lim.setRelease (jlimit (1.0f, 1000.0f, rel.load()));
        dsp::AudioBlock<float> block (buf.getArrayOfWritePointers(), 2, (size_t) n);
        lim.process (dsp::ProcessContextReplacing<float> (block));
    }
    bool setParam (const String& k, const var& v)
    {
        if (k == "ceil") { ceil = (float) (double) v; return true; }
        if (k == "rel")  { rel = (float) (double) v; return true; }
        return false;
    }
    var toVar() { auto* o = new DynamicObject(); o->setProperty ("ceil", ceil.load()); o->setProperty ("rel", rel.load()); return var (o); }
    void fromVar (const var& v) { if (auto* o = v.getDynamicObject()) for (auto& p : o->getProperties()) setParam (p.name.toString(), p.value); }
private:
    dsp::Limiter<float> lim;
};

//==============================================================================
/** Delay estéreo nativo sincronizado al tempo (respaldo del bus FX B cuando no hay plugin). */
class TempoDelay
{
public:
    std::atomic<float> division { 0.75f }; // en negras: 1 = negra, 0.75 = corchea con puntillo, 0.5 = corchea
    std::atomic<float> feedback { 0.4f };
    std::atomic<bool> pingPong { true };

    void prepare (double sampleRate)
    {
        sr = sampleRate;
        const int len = (int) (sr * 3.0) + 4;
        for (auto& b : lines) b.assign ((size_t) len, 0.0f);
        pos = 0; lpL = lpR = 0;
    }
    void process (AudioBuffer<float>& buf, int n, float bpm)
    {
        if (lines[0].empty()) return;
        const int len = (int) lines[0].size();
        const int d = jlimit (1, len - 2, (int) (sr * 60.0 / jmax (30.0f, bpm) * division.load()));
        const float fb = jlimit (0.0f, 0.92f, feedback.load());
        const bool pp = pingPong.load();
        auto* l = buf.getWritePointer (0); auto* r = buf.getWritePointer (1);
        const float a = 0.25f; // paso bajo suave en la realimentación
        for (int i = 0; i < n; ++i)
        {
            const int rp = (pos - d + len) % len;
            const float dl = lines[0][(size_t) rp], dr = lines[1][(size_t) rp];
            lpL += a * (dl - lpL); lpR += a * (dr - lpR);
            const float inL = l[i], inR = r[i];
            if (pp) { lines[0][(size_t) pos] = 0.5f * (inL + inR) + lpR * fb; lines[1][(size_t) pos] = lpL * fb; }
            else    { lines[0][(size_t) pos] = inL + lpL * fb;               lines[1][(size_t) pos] = inR + lpR * fb; }
            l[i] = dl; r[i] = dr;
            pos = (pos + 1) % len;
        }
    }
private:
    std::vector<float> lines[2];
    int pos = 0; double sr = 48000.0; float lpL = 0, lpR = 0;
};
} // namespace tev
