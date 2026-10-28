#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

// Loudness meter following ITU-R BS.1770-4 / EBU R128 (EBU Tech 3341 / 3342).
//   - K-weighting (shelf + high-pass) for every channel, channels summed with weight 1 (mono or stereo)
//   - Momentary (400 ms), Short-term (3 s), Integrated (gated: -70 LUFS absolute, -10 LU relative)
//   - Loudness range (LRA, from short-term values: -70 LUFS absolute, -20 LU relative, 10th to 95th percentile)
//   - Sample peak and a clip flag
// Plain C++ (no JUCE), so it can be tested on its own. process() is called from the audio thread only.
class LoudnessMeter
{
public:
    static constexpr float silence = -120.0f;

    // results, read by the interface
    std::atomic<float> momentary   { silence };     // LUFS
    std::atomic<float> shortTerm   { silence };     // LUFS
    std::atomic<float> integrated  { silence };     // LUFS
    std::atomic<float> range       { 0.0f };        // LU
    std::atomic<float> peakDb      { silence };     // highest sample in the latest audio block, dBFS
    std::atomic<float> peakHoldDb  { silence };     // highest sample since reset, dBFS
    std::atomic<bool>  clipped     { false };       // a sample reached 0 dBFS or more since reset

    void prepare (double sampleRate)
    {
        fs = sampleRate;
        microSamples = std::max (1, (int) std::lround (fs * 0.01));       // 10 ms steps

        resetAll();
    }

    // clears integrated loudness, range and peaks (can be called from any thread)
    void requestReset() { resetRequested.store (true); }

    // channels: 1 or 2 pointers to the samples (the sound is not changed)
    void process (const float* const* channels, int numChannels, int numSamples)
    {
        if (resetRequested.exchange (false))
            resetStatistics();

        numChannels = std::min (numChannels, 2);
        float blockPeak = 0.0f;

        for (int i = 0; i < numSamples; ++i)
        {
            for (int c = 0; c < numChannels; ++c)
            {
                const float x = channels[c][i];
                const float a = std::abs (x);
                blockPeak = std::max (blockPeak, a);

                const double y = filters[c].run ((double) x);
                microSum += y * y;
            }

            if (++microCount >= microSamples)
            {
                finishMicroBlock();
                microCount = 0;
                microSum = 0.0;
            }
        }

        const float db = toDb ((double) blockPeak);
        peakDb.store (db, std::memory_order_relaxed);

        if (db > peakHoldDb.load (std::memory_order_relaxed))
            peakHoldDb.store (db, std::memory_order_relaxed);

        if (blockPeak >= 1.0f)
            clipped.store (true, std::memory_order_relaxed);
    }

private:
    // ------------------------------------------------------------------ K-weighting filters
    struct Coeffs { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };

    static Coeffs makeShelf (double fs)
    {
        const double f0 = 1681.974450955533;
        const double G  = 3.999843853973347;
        const double Q  = 0.7071752369554196;
        const double pi = 3.14159265358979323846;

        const double K  = std::tan (pi * f0 / fs);
        const double Vh = std::pow (10.0, G / 20.0);
        const double Vb = std::pow (Vh, 0.4996667741545416);
        const double a0 = 1.0 + K / Q + K * K;

        Coeffs c;
        c.b0 = (Vh + Vb * K / Q + K * K) / a0;
        c.b1 = 2.0 * (K * K - Vh) / a0;
        c.b2 = (Vh - Vb * K / Q + K * K) / a0;
        c.a1 = 2.0 * (K * K - 1.0) / a0;
        c.a2 = (1.0 - K / Q + K * K) / a0;
        return c;
    }

    static Coeffs makeHighpass (double fs)
    {
        const double f0 = 38.13547087602444;
        const double Q  = 0.5003270373238773;
        const double pi = 3.14159265358979323846;

        const double K  = std::tan (pi * f0 / fs);
        const double a0 = 1.0 + K / Q + K * K;

        Coeffs c;
        c.b0 = 1.0;
        c.b1 = -2.0;
        c.b2 = 1.0;
        c.a1 = 2.0 * (K * K - 1.0) / a0;
        c.a2 = (1.0 - K / Q + K * K) / a0;
        return c;
    }

    struct Stage
    {
        Coeffs c;
        double z1 = 0.0, z2 = 0.0;

        double run (double x)
        {
            const double y = c.b0 * x + z1;
            z1 = c.b1 * x - c.a1 * y + z2;
            z2 = c.b2 * x - c.a2 * y;
            return y;
        }
    };

    // K-weighting of one channel: shelf, then high-pass
    struct Filters
    {
        Stage shelf, highpass;
        double run (double x) { return highpass.run (shelf.run (x)); }
    };

    // ------------------------------------------------------------------ helpers
    static float toDb (double amplitude)
    {
        return amplitude > 1.0e-6 ? (float) (20.0 * std::log10 (amplitude)) : silence;
    }

    static double energyToLufs (double energy)
    {
        return energy > 1.0e-12 ? -0.691 + 10.0 * std::log10 (energy) : (double) silence;
    }

    static double lufsToEnergy (double lufs)
    {
        return std::pow (10.0, (lufs + 0.691) / 10.0);
    }

    // histogram of loudness values: 0.1 LU steps from -70 to +30 LUFS
    static constexpr int numBins = 1000;
    static constexpr double binStart = -70.0;

    struct Histogram
    {
        std::array<uint32_t, numBins> count {};
        std::array<double, numBins> energy {};
        uint64_t total = 0;

        void clear()
        {
            count.fill (0);
            energy.fill (0.0);
            total = 0;
        }

        void add (double lufs, double e)
        {
            const int bin = std::min (numBins - 1, std::max (0, (int) std::floor ((lufs - binStart) * 10.0)));
            ++count[(size_t) bin];
            energy[(size_t) bin] += e;
            ++total;
        }
    };

    static int binOf (double lufs)
    {
        return std::min (numBins - 1, std::max (0, (int) std::floor ((lufs - binStart) * 10.0)));
    }

    // mean energy of all values from a bin on (returns false if there is none)
    static bool meanEnergyFrom (const Histogram& h, int firstBin, double& mean)
    {
        double sum = 0.0;
        uint64_t n = 0;

        for (int b = firstBin; b < numBins; ++b)
        {
            sum += h.energy[(size_t) b];
            n += h.count[(size_t) b];
        }

        if (n == 0)
            return false;

        mean = sum / (double) n;
        return true;
    }

    // ------------------------------------------------------------------ the measurement
    void resetAll()
    {
        for (auto& f : filters)
        {
            f.shelf.z1 = f.shelf.z2 = 0.0;
            f.highpass.z1 = f.highpass.z2 = 0.0;
        }

        // coefficients (set here because prepare() fills them once)
        for (auto& f : filters)
        {
            f.shelf.c = makeShelf (fs);
            f.highpass.c = makeHighpass (fs);
        }

        micro.fill (0.0);
        microWrite = 0;
        microTotal = 0;
        microCount = 0;
        microSum = 0.0;
        sinceBlock = 0;
        sinceShort = 0;
        statsStart = 0;

        momentary.store (silence);
        shortTerm.store (silence);
        resetStatistics();
    }

    void resetStatistics()
    {
        statsStart = microTotal;                    // the first block after a reset needs 400 ms of new sound
        sinceBlock = 0;
        sinceShort = 0;
        blockHistogram.clear();
        shortHistogram.clear();
        integrated.store (silence);
        range.store (0.0f);
        peakHoldDb.store (silence);
        peakDb.store (silence);
        clipped.store (false);
    }

    // average of the last n ten-millisecond energies
    double averageEnergy (int n) const
    {
        n = std::min<int> (n, (int) std::min<uint64_t> (microTotal, (uint64_t) microRing));
        if (n <= 0)
            return 0.0;

        double sum = 0.0;
        for (int k = 1; k <= n; ++k)
            sum += micro[(size_t) ((microWrite - k + microRing * 2) % microRing)];

        return sum / (double) n;
    }

    void finishMicroBlock()
    {
        micro[(size_t) microWrite] = microSum / (double) microSamples;
        microWrite = (microWrite + 1) % microRing;
        ++microTotal;

        // momentary: 400 ms, short-term: 3 s
        const double e400 = averageEnergy (40);
        const double e3s  = averageEnergy (300);

        momentary.store ((float) energyToLufs (e400), std::memory_order_relaxed);
        shortTerm.store ((float) energyToLufs (e3s), std::memory_order_relaxed);

        // gating blocks: 400 ms long, a new one every 100 ms
        if (++sinceBlock >= 10)
        {
            sinceBlock = 0;

            if (microTotal - statsStart >= 40)
            {
                const double l = energyToLufs (e400);

                if (l >= -70.0)
                {
                    blockHistogram.add (l, e400);
                    updateIntegrated();
                }
            }
        }

        // loudness range: one short-term value per second
        if (++sinceShort >= 100)
        {
            sinceShort = 0;

            if (microTotal - statsStart >= 300)
            {
                const double l = energyToLufs (e3s);

                if (l >= -70.0)
                {
                    shortHistogram.add (l, e3s);
                    updateRange();
                }
            }
        }
    }

    void updateIntegrated()
    {
        double meanAbs = 0.0;
        if (! meanEnergyFrom (blockHistogram, 0, meanAbs))
            return;

        const double relativeThreshold = energyToLufs (meanAbs) - 10.0;

        double meanGated = 0.0;
        if (meanEnergyFrom (blockHistogram, std::max (0, binOf (relativeThreshold)), meanGated))
            integrated.store ((float) energyToLufs (meanGated), std::memory_order_relaxed);
    }

    void updateRange()
    {
        double meanAbs = 0.0;
        if (! meanEnergyFrom (shortHistogram, 0, meanAbs))
            return;

        const int first = std::max (0, binOf (energyToLufs (meanAbs) - 20.0));

        uint64_t n = 0;
        for (int b = first; b < numBins; ++b)
            n += shortHistogram.count[(size_t) b];

        if (n == 0)
            return;

        auto percentile = [&] (double p)
        {
            const double target = p * (double) (n - 1);
            uint64_t seen = 0;

            for (int b = first; b < numBins; ++b)
            {
                seen += shortHistogram.count[(size_t) b];
                if ((double) seen > target)
                    return binStart + (double) b * 0.1;
            }

            return binStart + (double) (numBins - 1) * 0.1;
        };

        range.store ((float) std::max (0.0, percentile (0.95) - percentile (0.10)), std::memory_order_relaxed);
    }

    // ------------------------------------------------------------------ data
    static constexpr int microRing = 512;          // 5.12 s of ten-millisecond energies

    double fs = 48000.0;
    int microSamples = 480;
    int microCount = 0;
    double microSum = 0.0;

    std::array<Filters, 2> filters;
    std::array<double, microRing> micro {};
    int microWrite = 0;
    uint64_t microTotal = 0;
    uint64_t statsStart = 0;
    int sinceBlock = 0;
    int sinceShort = 0;

    Histogram blockHistogram, shortHistogram;
    std::atomic<bool> resetRequested { false };
};
