// Selah Keys — reparto de las capas entre varios núcleos del procesador.
// En cada ciclo de audio el hilo principal publica N trabajos; los hilos de apoyo y el propio
// hilo de audio los toman con un contador atómico y el hilo de audio espera a que terminen.
// No se reserva memoria ni se usan bloqueos dentro del ciclo.
#pragma once
#include <juce_core/juce_core.h>
#include <atomic>
#include <thread>
#if JUCE_INTEL
 #include <immintrin.h>
#endif

namespace tev
{
using namespace juce;

class AudioWorkers
{
public:
    ~AudioWorkers() { stop(); }

    /** Arranca los hilos de apoyo (n = núcleos − 1, máx. 7). */
    void start (int samplesPerBlock, double sampleRate)
    {
        stop();
        const int n = jlimit (0, 7, SystemStats::getNumCpus() - 1);
        for (int i = 0; i < n; ++i)
        {
            auto* w = workers.add (new Worker (*this, i));
            const auto opts = Thread::RealtimeOptions{}.withPriority (9).withApproximateAudioProcessingTime (jmax (32, samplesPerBlock), sampleRate);
            if (! w->startRealtimeThread (opts)) w->startThread (Thread::Priority::highest);
        }
    }
    void stop()
    {
        for (auto* w : workers) w->signalThreadShouldExit();
        for (auto* w : workers) w->go.signal();
        for (auto* w : workers) w->stopThread (1000);
        workers.clear();
    }
    int numWorkers() const { return workers.size(); }

    /** Hilo de audio: ejecuta job(0..count-1) repartido entre los núcleos y vuelve cuando todos terminaron. */
    template <typename Fn>
    void run (int count, Fn&& fn)
    {
        if (count <= 0) return;
        if (count == 1 || workers.isEmpty()) { for (int i = 0; i < count; ++i) fn (i); return; }
        job = [&fn] (int i) { fn (i); };            // sin reserva: el lambda captura una referencia
        jobCount.store (count, std::memory_order_relaxed);
        remaining.store (count, std::memory_order_relaxed);
        next.store (0, std::memory_order_release);  // a partir de aquí los trabajos son visibles
        const int wake = jmin (workers.size(), count - 1);
        for (int i = 0; i < wake; ++i) workers.getUnchecked (i)->go.signal();
        drain();
        int spins = 0;
        while (remaining.load (std::memory_order_acquire) > 0)
        {
            if (++spins < 4000) pause(); else std::this_thread::yield();
        }
        next.store (1 << 30, std::memory_order_release); // los hilos que lleguen tarde no toman nada
    }

private:
    struct Worker : public Thread
    {
        Worker (AudioWorkers& o, int i) : Thread ("Selah audio " + String (i + 1)), owner (o) {}
        void run() override
        {
            while (! threadShouldExit())
                if (go.wait (100)) owner.drain();
        }
        AudioWorkers& owner;
        WaitableEvent go;
    };

    void drain()
    {
        for (;;)
        {
            const int i = next.fetch_add (1, std::memory_order_acq_rel);
            if (i >= jobCount.load (std::memory_order_relaxed)) break;
            job (i);
            remaining.fetch_sub (1, std::memory_order_acq_rel);
        }
    }
    static inline void pause() noexcept
    {
       #if JUCE_INTEL
        _mm_pause();
       #endif
    }

    // Referencia a la función del ciclo actual (FixedSizeFunction: copiar no reserva memoria)
    FixedSizeFunction<64, void (int)> job;
    std::atomic<int> next { 1 << 30 }, jobCount { 0 }, remaining { 0 };
    OwnedArray<Worker> workers;
};
} // namespace tev
