#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

//==============================================================================
// ITU-R BS.1770 K-weighted loudness meter: momentary (400 ms) and short-term
// (3 s) LUFS windows plus a decaying sample-peak hold.
//
// Header-only and free of JUCE dependencies so the headless TestHost can unit
// test it (same pattern as DuckingEngine.h). The processor feeds it the final
// output samples on the audio thread and publishes the results to the editor.
struct LoudnessMeter
{
    //--------------------------------------------------------------------------
    // K-weighting (BS.1770-4): high shelf (+3.9998 dB @ ~1682 Hz, Q ~0.707)
    // followed by a high-pass (~38.1 Hz). The biquads are designed from the
    // coefficients the standard publishes for 48 kHz (see prepare()).

    //--------------------------------------------------------------------------
    // State
    double shelfB[3] {}, shelfA[3] {}, hpfB[3] {}, hpfA[3] {};
    double shelfY[2][3] {}, hpfY[2][3] {};   // DF1 states per channel

    std::vector<float> momRing, stRing;      // per-sample energy windows
    int momPos = 0, stPos = 0, momCount = 0, stCount = 0;
    double momSum = 0.0, stSum = 0.0;

    double peakNow  = 0.0;                   // max |sample| since last decay
    double peakHold = 0.0;                   // decaying held peak (linear)

    //--------------------------------------------------------------------------
    // Design the K-weighting biquads for sample rate sr.
    //
    // Ground truth: the coefficients ITU-R BS.1770-4 publishes for 48 kHz.
    // The inverse bilinear transform recovers the analog prototype; the
    // forward transform at the target rate then yields its biquads. The 48 kHz
    // result is bit-identical with the standard, and every other rate gets the
    // same analog curve (standard bilinear behaviour, verified against the
    // published response: 0 dB low end, ~+0.7 dB @ 1 kHz, +4 dB high end).
    void prepare (double sr)
    {
        static constexpr double shelfB48[3] = { 1.53512485958697,
                                                -2.69169618940638,
                                                 1.19839281085285 };
        static constexpr double shelfA48[3] = { 1.0, -1.69065929318241, 0.73248077421585 };
        static constexpr double hpfB48[3]   = { 1.0, -2.0, 1.0 };
        static constexpr double hpfA48[3]   = { 1.0, -1.99004745483398, 0.99007225036621 };

        // Digital biquad (a0 = 1) -> analog (A2 s^2 + A1 s + A0)/(B2 s^2 + B1 s + B0).
        auto inverseBilinear = [] (const double b[3], const double a[3], double fs,
                                   double A[3], double B[3])
        {
            const double k2 = 4.0 * fs * fs;
            const double N0 = b[0] + b[1] + b[2];
            const double N1 = 2.0 * (b[0] - b[2]);
            const double N2 = b[0] - b[1] + b[2];
            const double D0 = a[0] + a[1] + a[2];
            const double D1 = 2.0 * (a[0] - a[2]);
            const double D2 = a[0] - a[1] + a[2];

            A[2] = N2 / k2;        A[1] = N1 / (2.0 * fs);        A[0] = N0;
            B[2] = D2 / k2;        B[1] = D1 / (2.0 * fs);        B[0] = D0;
        };

        // Analog prototype -> digital biquad at fs (s = 2 fs (z-1)/(z+1)).
        auto bilinear = [] (double A2, double A1, double A0,
                            double B2, double B1, double B0, double fs,
                            double b[3], double a[3])
        {
            const double k = 2.0 * fs;
            b[0] =  A2 * k * k + A1 * k + A0;
            b[1] = -2.0 * A2 * k * k + 2.0 * A0;
            b[2] =  A2 * k * k - A1 * k + A0;
            a[0] =  B2 * k * k + B1 * k + B0;
            a[1] = -2.0 * B2 * k * k + 2.0 * B0;
            a[2] =  B2 * k * k - B1 * k + B0;

            const double a0 = a[0];
            for (int i = 0; i < 3; ++i) { b[i] /= a0; a[i] /= a0; }
        };

        double As[3], Bs[3], Ah[3], Bh[3];
        inverseBilinear (shelfB48, shelfA48, 48000.0, As, Bs);
        inverseBilinear (hpfB48,   hpfA48,   48000.0, Ah, Bh);

        bilinear (As[2], As[1], As[0], Bs[2], Bs[1], Bs[0], sr, shelfB, shelfA);
        bilinear (Ah[2], Ah[1], Ah[0], Bh[2], Bh[1], Bh[0], sr, hpfB,   hpfA);

        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 3; ++i)
                shelfY[ch][i] = hpfY[ch][i] = 0.0;

        momRing.assign ((size_t) std::max (64, (int) (0.4 * sr)), 0.0f);
        stRing.assign  ((size_t) std::max (64, (int) (3.0 * sr)), 0.0f);
        momPos = stPos = 0;  momCount = stCount = 0;
        momSum = stSum = 0.0;
        peakNow = peakHold = 0.0;
    }

    //--------------------------------------------------------------------------
    // K-weight one sample of channel ch; returns z.
    double processSample (int ch, double x)
    {
        double* sy = shelfY[ch];
        const double y = shelfB[0] * x + sy[0];
        sy[0] = shelfB[1] * x + sy[1] - shelfA[1] * y;
        sy[1] = shelfB[2] * x - shelfA[2] * y;

        double* hy = hpfY[ch];
        const double z = hpfB[0] * y + hy[0];
        hy[0] = hpfB[1] * y + hy[1] - hpfA[1] * z;
        hy[1] = hpfB[2] * y - hpfA[2] * z;

        return z;
    }

    static void pushRing (std::vector<float>& ring, int& pos, double& sum,
                          int& count, double energy)
    {
        const int n = (int) ring.size();
        sum -= (double) ring[(size_t) pos];
        ring[(size_t) pos] = (float) energy;
        sum += (double) ring[(size_t) pos];
        pos = (pos + 1) % n;
        if (count < n) ++count;
    }

    // Feed one linear sample pair: K-weight both channels, push the energy
    // into both windows, track the running peak.
    void feed (double xL, double xR)
    {
        const double zl = processSample (0, xL);
        const double zr = processSample (1, xR);

        pushRing (momRing, momPos, momSum, momCount, zl * zl + zr * zr);
        pushRing (stRing,  stPos,  stSum,  stCount,  zl * zl + zr * zr);

        peakNow = std::max (peakNow, std::max (std::abs (xL), std::abs (xR)));
    }

    // Call once per block: fold the running peak into the hold with the given
    // decay factor (e.g. exp(-numSamples / (tau * sampleRate))) and reset it.
    double decayPeak (double decayFactor)
    {
        peakHold = std::max (peakNow, peakHold * decayFactor);
        peakNow = 0.0;
        return peakHold;
    }

    // LUFS from a window's accumulated energy (BS.1770 channel weighting and
    // the -0.691 normalisation are included); -70 is the "empty" floor.
    double lufsOf (double sum, int count) const
    {
        if (count <= 0)
            return -70.0;

        const double mean = sum / (double) count;
        return mean > 1e-20 ? -0.691 + 10.0 * std::log10 (mean) : -70.0;
    }
};