#pragma once

#include <algorithm>
#include <cmath>

//==============================================================================
// The ducking DSP, extracted so that the real-time audio thread and the
// paused "preview" re-render in the editor share exactly the same maths.
//
// Header-only and free of JUCE dependencies so the headless TestHost can use
// it for an identity check (offline render == real-time output).
//
// State (filter + envelope followers) persists across processSpan() calls;
// call reset() to start from silence.
struct DuckingEngine
{
    //--------------------------------------------------------------------------
    // Parameters (set these before calling processSpan)
    double sampleRate  = 44100.0;
    float  thresholdDb = -24.0f;
    float  ratio       = 200.0f;      // real ratio; >= 999 behaves as infinity
    float  attackMs    = 3.0f;
    float  releaseMs   = 120.0f;
    bool   useRms      = true;
    bool   internalTrigger = false;   // trigger from the main input, not the SC bus
    bool   filterOn    = false;
    float  hpfHz       = 120.0f;
    float  lpfHz       = 6000.0f;
    float  mix         = 1.0f;        // 0..1 ducking amount
    float  outputDb    = 0.0f;
    bool   bypass      = false;
    bool   scAvailable = false;       // sidechain bus is connected
    float  tailCutMs   = 0.0f;        // > 0: ducking is force-released after
                                      // this many ms from its start, even if
                                      // the sidechain stays loud (0 = off)

    //--------------------------------------------------------------------------
    // State
    float hpfZ[2]     = { 0.0f, 0.0f };
    float lpfZ[2]     = { 0.0f, 0.0f };
    float prevScX[2]  = { 0.0f, 0.0f };
    float env[2]      = { 0.0f, 0.0f };
    float lastGainDb  = 0.0f;         // ducking gain (<= 0) of the last sample

    // Tail-cut state (only used when tailCutMs > 0)
    int64_t sampleCounter  = 0;
    int64_t tailStartSample = -1;     // sample when the current ducking event started
    bool    forceActive    = false;   // mid forced-release glide
    bool    tailLatched    = false;   // event cut; no re-duck until trigger drops
    float   forcedGainDb   = 0.0f;

    void reset()
    {
        hpfZ[0] = hpfZ[1] = lpfZ[0] = lpfZ[1] = 0.0f;
        prevScX[0] = prevScX[1] = 0.0f;
        env[0] = env[1] = 0.0f;
        lastGainDb = 0.0f;
        sampleCounter = 0;
        tailStartSample = -1;
        forceActive = false;
        tailLatched = false;
        forcedGainDb = 0.0f;
    }

    //--------------------------------------------------------------------------
    static float lpfCoeff (float cutoffHz, double sr)
    {
        const float rc = (float) (1.0f / (2.0f * 3.14159265358979323846f * cutoffHz));
        const float dt = (float) (1.0 / sr);
        return dt / (rc + dt);
    }

    static float decibelsToLinear (float db) { return std::pow (10.0f, db * 0.05f); }

    //--------------------------------------------------------------------------
    // Processes one span. dryL/dryR is the main input, scL/scR the raw sidechain
    // bus (may be nullptr when not connected). Writes the processed main output
    // to outL/outR. Optionally writes:
    //   trigL/trigR   - the (filtered) trigger signal actually used for detection
    //   gainDbOut     - per-sample ducking gain in dB (<= 0)
    void processSpan (const float* dryL, const float* dryR,
                      const float* scL, const float* scR,
                      int numSamples,
                      float* outL, float* outR,
                      float* trigL = nullptr, float* trigR = nullptr,
                      float* gainDbOut = nullptr)
    {
        lastGainDb = 0.0f;

        if (bypass)
        {
            // Pure pass-through: bypass means fully transparent (no output trim).
            for (int i = 0; i < numSamples; ++i)
            {
                outL[i] = dryL[i];
                outR[i] = dryR[i];
                if (trigL) trigL[i] = 0.0f;
                if (trigR) trigR[i] = 0.0f;
                if (gainDbOut) gainDbOut[i] = 0.0f;
            }
            return;
        }

        // Trigger source: sidechain bus, or the main input (internal trigger).
        const float* triggerL = nullptr;
        const float* triggerR = nullptr;
        if (internalTrigger)
        {
            triggerL = dryL;
            triggerR = dryR;
        }
        else if (scAvailable && scL != nullptr && scR != nullptr)
        {
            triggerL = scL;
            triggerR = scR;
        }

        // Coefficients (identical derivation as the real-time path).
        const float atkCoef = 1.0f - std::exp (-1.0f / (float) (attackMs  * 0.001 * sampleRate));
        const float relCoef = 1.0f - std::exp (-1.0f / (float) (releaseMs * 0.001 * sampleRate));
        const float aLpf    = filterOn ? lpfCoeff (lpfHz, sampleRate) : 1.0f;
        // One-pole high-pass in the form y = a * (y_prev + x - x_prev) uses
        // a = rc / (rc + dt) = 1 - lpfCoeff() at its own cutoff frequency.
        const float aHpf    = filterOn ? (1.0f - lpfCoeff (hpfHz, sampleRate)) : 1.0f;
        const bool  triggerFiltered = ! internalTrigger && triggerL != nullptr;

        // Tail-cut force-release glide: ~8 ms to unity (click-free).
        const float forceCoef = 1.0f - std::exp (-1.0f / (float) (0.008 * sampleRate));
        const int64_t tailCutSamples =
            (int64_t) (tailCutMs * 0.001 * sampleRate);

        for (int i = 0; i < numSamples; ++i)
        {
            ++sampleCounter;

            if (triggerL == nullptr)
            {
                // No trigger source: dry signal with output trim only.
                const float g = decibelsToLinear (outputDb);
                outL[i] = dryL[i] * g;
                outR[i] = dryR[i] * g;
                if (trigL) trigL[i] = 0.0f;
                if (trigR) trigR[i] = 0.0f;
                if (gainDbOut) gainDbOut[i] = 0.0f;
                lastGainDb = 0.0f;
                continue;
            }

            // ---- Sidechain filtering (HPF -> LPF, one-pole each) ----
            float tl = triggerL[i];
            float tr = triggerR[i];

            if (triggerFiltered)
            {
                const float yl = aHpf * (hpfZ[0] + tl - prevScX[0]);
                hpfZ[0] = yl;
                prevScX[0] = tl;
                tl = yl;

                const float yr = aHpf * (hpfZ[1] + tr - prevScX[1]);
                hpfZ[1] = yr;
                prevScX[1] = tr;
                tr = yr;

                lpfZ[0] += aLpf * (tl - lpfZ[0]);
                lpfZ[1] += aLpf * (tr - lpfZ[1]);
                tl = lpfZ[0];
                tr = lpfZ[1];
            }

            // ---- Envelope follower (Peak or RMS) ----
            const float rl = useRms ? tl * tl : std::abs (tl);
            const float rr = useRms ? tr * tr : std::abs (tr);

            env[0] += (rl > env[0] ? atkCoef : relCoef) * (rl - env[0]);
            env[1] += (rr > env[1] ? atkCoef : relCoef) * (rr - env[1]);

            const float levelL = useRms ? std::sqrt (env[0]) : env[0];
            const float levelR = useRms ? std::sqrt (env[1]) : env[1];
            const float levelDb = 20.0f * std::log10 (std::max (levelL, levelR) + 1e-6f);

            // ---- Gain computer (threshold + ratio) ----
            float targetDb = 0.0f;
            if (levelDb > thresholdDb)
            {
                const float over = levelDb - thresholdDb;
                const float outDb = (ratio >= 999.0f) ? thresholdDb : thresholdDb + over / ratio;
                targetDb = outDb - levelDb;
            }

            // Mix: 0% = no ducking, 100% = full ducking.
            float gainDb = mix * targetDb;

            // ---- Tail cut: cap the ducking event ----
            // Budget starts when the trigger first exceeds the threshold. When
            // it runs out, the gain glides to unity (~8 ms) even if the
            // sidechain is still loud, and stays cut until the trigger drops
            // below threshold again (no re-duck pumping on sustained signals).
            if (tailCutMs > 0.0f)
            {
                if (levelDb <= thresholdDb)
                {
                    tailLatched = false;
                    tailStartSample = -1;
                }
                else if (!forceActive && !tailLatched && tailStartSample < 0)
                {
                    tailStartSample = sampleCounter;
                }

                if (!forceActive && tailStartSample >= 0 && !tailLatched
                    && sampleCounter - tailStartSample >= tailCutSamples)
                {
                    forceActive  = true;
                    forcedGainDb = gainDb;   // glide from the current gain
                }

                if (forceActive)
                {
                    forcedGainDb += (0.0f - forcedGainDb) * forceCoef;
                    if (std::abs (forcedGainDb) < 0.01f)
                    {
                        forcedGainDb = 0.0f;
                        forceActive  = false;
                        tailLatched  = true;
                    }
                    gainDb = forcedGainDb;
                }
                else if (tailLatched)
                {
                    gainDb = 0.0f;   // event is cut until the trigger ends
                }
            }

            lastGainDb = gainDb;

            // ---- Apply gain + output trim to the main signal ----
            const float g = decibelsToLinear (gainDb + outputDb);
            outL[i] = dryL[i] * g;
            outR[i] = dryR[i] * g;

            if (trigL) trigL[i] = tl;
            if (trigR) trigR[i] = tr;
            if (gainDbOut) gainDbOut[i] = gainDb;
        }
    }
};