// Teclado en Vivo — canal de procesamiento nativo (EQ, compresor, limitador, utility)
#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>

namespace tev
{
using namespace juce;

/** Parámetros de un canal. Todos atómicos: la interfaz los escribe, el hilo de audio los lee. */
struct StripParams
{
    // Fader 0..1 (0.8 = 0 dB), paneo -1..1, ganancia de entrada (trim) en dB
    std::atomic<float> vol { 0.8f }, pan { 0.0f }, trim { 0.0f };
    // EQ: corte de graves (Hz), corte de agudos (Hz), graves/medios/agudos en dB, frecuencia de medios
    std::atomic<float> hpf { 20.0f }, lpf { 20000.0f }, eqLow { 0.0f }, eqMid { 0.0f }, eqMidF { 1000.0f }, eqHigh { 0.0f };
    // Compresor
    std::atomic<float> compThr { -18.0f }, compRatio { 3.0f }, compAtk { 10.0f }, compRel { 150.0f }, compGain { 0.0f };
    // Limitador (techo en dB)
    std::atomic<float> limCeil { -0.5f };
    // Envíos a los buses de efectos A y B (0..1, post-fader)
    std::atomic<float> sendA { 0.0f }, sendB { 0.0f };
    std::atomic<bool> mute { false }, eqOn { true }, compOn { false }, limOn { false }, phase { false }, mono { false };

    std::atomic<float>* f (const String& k)
    {
        static const char* names[] = { "vol","pan","trim","hpf","lpf","eqLow","eqMid","eqMidF","eqHigh","compThr","compRatio","compAtk","compRel","compGain","limCeil","sendA","sendB" };
        std::atomic<float>* ptrs[] = { &vol,&pan,&trim,&hpf,&lpf,&eqLow,&eqMid,&eqMidF,&eqHigh,&compThr,&compRatio,&compAtk,&compRel,&compGain,&limCeil,&sendA,&sendB };
        for (size_t i = 0; i < std::size (names); ++i) if (k == names[i]) return ptrs[i];
        return nullptr;
    }
    std::atomic<bool>* b (const String& k)
    {
        static const char* names[] = { "mute","eqOn","compOn","limOn","phase","mono" };
        std::atomic<bool>* ptrs[] = { &mute,&eqOn,&compOn,&limOn,&phase,&mono };
        for (size_t i = 0; i < std::size (names); ++i) if (k == names[i]) return ptrs[i];
        return nullptr;
    }
    static StringArray floatNames() { return { "vol","pan","trim","hpf","lpf","eqLow","eqMid","eqMidF","eqHigh","compThr","compRatio","compAtk","compRel","compGain","limCeil","sendA","sendB" }; }
    static StringArray boolNames()  { return { "mute","eqOn","compOn","limOn","phase","mono" }; }

    var toVar()
    {
        auto* o = new DynamicObject();
        for (auto& n : floatNames()) o->setProperty (n, (double) f (n)->load());
        for (auto& n : boolNames())  o->setProperty (n, b (n)->load());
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

class StripDSP
{
public:
    void prepare (double sampleRate, int maxBlock)
    {
        sr = sampleRate;
        dsp::ProcessSpec spec { sampleRate, (uint32) maxBlock, 2 };
        for (auto* f : { &hp, &ls, &pk, &hs, &lp }) { f->prepare (spec); f->reset(); }
        comp.prepare (spec); lim.prepare (spec);
        gain.reset (sampleRate, 0.03); gain.setCurrentAndTargetValue (0.0f);
        panL.reset (sampleRate, 0.03); panR.reset (sampleRate, 0.03);
        cache = {};
    }

    /** Procesa `buf` (2 canales) in-place. */
    void process (AudioBuffer<float>& buf, int n, StripParams& p)
    {
        if (n <= 0) return;
        const float trimG = Decibels::decibelsToGain (p.trim.load());
        if (trimG != 1.0f) buf.applyGain (0, n, trimG);
        if (p.phase.load()) buf.applyGain (0, n, -1.0f);
        if (p.mono.load())
        {
            auto* l = buf.getWritePointer (0); auto* r = buf.getWritePointer (1);
            for (int i = 0; i < n; ++i) { const float m = 0.5f * (l[i] + r[i]); l[i] = r[i] = m; }
        }

        dsp::AudioBlock<float> block (buf.getArrayOfWritePointers(), 2, (size_t) n);
        dsp::ProcessContextReplacing<float> ctx (block);

        if (p.eqOn.load())
        {
            updateEq (p);
            if (cache.hpf > 21.0f)    hp.process (ctx);
            if (cache.low != 0.0f)    ls.process (ctx);
            if (cache.mid != 0.0f)    pk.process (ctx);
            if (cache.high != 0.0f)   hs.process (ctx);
            if (cache.lpf < 19900.0f) lp.process (ctx);
        }
        if (p.compOn.load())
        {
            comp.setThreshold (p.compThr.load()); comp.setRatio (jmax (1.0f, p.compRatio.load()));
            comp.setAttack (jmax (0.1f, p.compAtk.load())); comp.setRelease (jmax (5.0f, p.compRel.load()));
            comp.process (ctx);
            const float mg = Decibels::decibelsToGain (p.compGain.load());
            if (mg != 1.0f) buf.applyGain (0, n, mg);
        }
        if (p.limOn.load())
        {
            lim.setThreshold (p.limCeil.load()); lim.setRelease (80.0f);
            lim.process (ctx);
        }

        gain.setTargetValue (p.mute.load() ? 0.0f : faderGain (p.vol.load()));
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
    using Filter = dsp::ProcessorDuplicator<dsp::IIR::Filter<float>, dsp::IIR::Coefficients<float>>;
    using AC = dsp::IIR::ArrayCoefficients<float>;
    Filter hp, ls, pk, hs, lp;
    dsp::Compressor<float> comp;
    dsp::Limiter<float> lim;
    SmoothedValue<float> gain, panL, panR;
    double sr = 48000.0;
    struct { float hpf = -1, lpf = -1, low = 99, mid = 99, midF = -1, high = 99; } cache;

    void updateEq (StripParams& p)
    {
        const float nyq = (float) sr * 0.45f;
        const float hpf = jlimit (20.0f, 2000.0f, p.hpf.load()), lpf = jlimit (1000.0f, jmin (20000.0f, nyq), p.lpf.load());
        const float low = jlimit (-18.0f, 18.0f, p.eqLow.load()), mid = jlimit (-18.0f, 18.0f, p.eqMid.load()),
                    midF = jlimit (100.0f, 8000.0f, p.eqMidF.load()), high = jlimit (-18.0f, 18.0f, p.eqHigh.load());
        if (hpf != cache.hpf)  { *hp.state = AC::makeHighPass (sr, hpf, 0.707f); cache.hpf = hpf; }
        if (lpf != cache.lpf)  { *lp.state = AC::makeLowPass (sr, lpf, 0.707f); cache.lpf = lpf; }
        if (low != cache.low)  { *ls.state = AC::makeLowShelf (sr, 120.0f, 0.7f, Decibels::decibelsToGain (low)); cache.low = low; }
        if (mid != cache.mid || midF != cache.midF) { *pk.state = AC::makePeakFilter (sr, midF, 0.9f, Decibels::decibelsToGain (mid)); cache.mid = mid; cache.midF = midF; }
        if (high != cache.high) { *hs.state = AC::makeHighShelf (sr, 7000.0f, 0.7f, Decibels::decibelsToGain (high)); cache.high = high; }
    }
};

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
