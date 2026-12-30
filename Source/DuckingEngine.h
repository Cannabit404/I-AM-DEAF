#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

//==============================================================================
// The ducking DSP, extracted so that the real-time audio thread and the
// paused "preview" re-render in the editor share exactly the same maths.
//
// Header-only and free of JUCE dependencies so the headless TestHost can use
// it for an identity check (offline render == real-time output).
//
// State (filter + envelope followers) persists across processSpan() calls;
// call reset() to start from silence. Leaving bypass also starts from silence.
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
    float  frontCutMs  = 0.0f;        // > 0: max hold per engagement - the duck
                                      // never stays engaged longer than this
                                      // (0 = off)

    //--------------------------------------------------------------------------
    // State
    float hpfZ[2]     = { 0.0f, 0.0f };
    float lpfZ[2]     = { 0.0f, 0.0f };
    float prevScX[2]  = { 0.0f, 0.0f };
    float env[2]      = { 0.0f, 0.0f };
    float lastGainDb  = 0.0f;         // ducking gain (<= 0) of the last sample
    bool  wasBypassed = false;        // the previous span was bypassed
    bool  filterWasOn = false;        // the previous span ran the sidechain filter

    // Onset detector (runs on every sample, whatever frontCutMs is)
    float onsetLevel  = 0.0f;         // instant-attack / 20 ms release trigger level
    float onsetLow    = 0.0f;         // lowest level since the last hit built up
                                      // (0 after reset: a signal at t=0 is a hit)
    int   onsetHold   = 0;            // samples left of the last hit's build-up time
    bool  onsetAudible = false;       // the trigger level is at or above -40 dBFS

    // Front-cut state. sampleCounter runs on every sample; the rest is held
    // cleared while frontCutMs is 0, apart from cutAmount fading out.
    std::int64_t  sampleCounter         = 0;
    std::int64_t  engagementStartSample = -1;   // when the duck last engaged (level > thr)
    bool          cutLatched            = false;// hold used up: forced release, stay at unity
    float         cutAmount             = 0.0f; // smoothed cut: 0 = natural gain, 1 = unity
    std::uint64_t forceStartCount       = 0;    // monotonic: UI flash diagnostic, survives reset()

    void reset()
    {
        hpfZ[0] = hpfZ[1] = lpfZ[0] = lpfZ[1] = 0.0f;
        prevScX[0] = prevScX[1] = 0.0f;
        env[0] = env[1] = 0.0f;
        lastGainDb = 0.0f;
        wasBypassed = false;
        filterWasOn = false;
        onsetLevel = 0.0f;
        onsetLow = 0.0f;        // a signal at t=0 is an onset, not "already active"
        onsetHold = 0;
        onsetAudible = false;
        sampleCounter = 0;
        engagementStartSample = -1;
        cutLatched = false;
        cutAmount = 0.0f;
    }

    //--------------------------------------------------------------------------
    static float lpfCoeff (float cutoffHz, double sr)
    {
        const float rc = (float) (1.0f / (2.0f * 3.14159265358979323846f * cutoffHz));
        const float dt = (float) (1.0 / sr);
        return dt / (rc + dt);
    }

    static float decibelsToLinear (float db) { return std::pow (10.0f, db * 0.05f); }

    // Trigger samples beyond +/-triggerLimit (+36 dBFS) and NaN are not audio
    // and count as silence, so a bad sample from upstream can neither overflow
    // the detector (inf - inf = NaN gain on the main output), nor stick in its
    // recursive state, nor duck the output on its own. In-range samples are
    // returned unchanged. NaN is recognised by its bit pattern, which a
    // fast-math build cannot optimise away.
    static constexpr float triggerLimit = 64.0f;

    static float sanitiseTrigger (float x)
    {
        std::uint32_t bits;
        std::memcpy (&bits, &x, sizeof (bits));

        if ((bits & 0x7fffffffu) > 0x7f800000u)
            return 0.0f;

        return (x > triggerLimit || x < -triggerLimit) ? 0.0f : x;
    }

    // An onset is a rise of the trigger level by this factor (12 dB) above
    // its lowest value since the previous hit built up.
    static constexpr float onsetRatio = 4.0f;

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
            wasBypassed = true;
            return;
        }

        // The detector did not run while bypassed: start from silence instead
        // of resuming the envelope and Front Cut state frozen at bypass time.
        if (wasBypassed)
            reset();

        // With the filter off the high-pass runs as a pass-through that keeps
        // whatever offset it holds: drop the offset when the filter is
        // switched off, or it stays in the trigger as DC.
        if (filterWasOn && ! filterOn)
        {
            hpfZ[0] = prevScX[0];
            hpfZ[1] = prevScX[1];
        }
        filterWasOn = filterOn;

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

        // Front-cut forced release: glides to unity with an 8 ms time
        // constant (click-free). The way back to the envelope gain is a 2 ms
        // ramp, or half the Front Cut time if that is shorter, so the ramp is
        // over before the hold expires.
        const float  forceCoef   = 1.0f - std::exp (-1.0f / (float) (0.008 * sampleRate));
        const double fadeSeconds = frontCutMs > 0.0f ? std::min (0.002, 0.0005 * (double) frontCutMs)
                                                     : 0.002;
        const float  fadeStep    = 1.0f / (float) (fadeSeconds * sampleRate);
        const std::int64_t frontCutSamples =
            (std::int64_t) (frontCutMs * 0.001 * sampleRate);
        // Onset detector: instant attack, 20 ms release, and 20 ms for a hit
        // to build up. A hit that stays below the threshold cannot engage the
        // duck and is not an onset.
        const float onsetRelCoef = 1.0f - std::exp (-1.0f / (float) (0.020 * sampleRate));
        const float onsetFloor   = decibelsToLinear (thresholdDb);
        const int   onsetHoldSamples = (int) (0.020 * sampleRate);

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
            float tl = sanitiseTrigger (triggerL[i]);
            float tr = sanitiseTrigger (triggerR[i]);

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

            // ---- Onset detector ----
            // Follows the signal the detector hears, independent of the
            // attack / release envelope. Hits are told apart by level changes
            // relative to the signal itself (see onsetRatio), so bleed or
            // noise between hits does not hide the next one, and a loud hit
            // over a quieter bed counts, while a steady tone or drone is one
            // hit however long it lasts. The limits: a hit that rises less
            // than 12 dB out of the tail of the previous one (long,
            // overlapping tails) is not told apart from it, and a signal that
            // keeps climbing is a new hit every 12 dB.
            const float trigPeak = std::max (std::abs (tl), std::abs (tr));
            if (trigPeak > onsetLevel)
                onsetLevel = trigPeak;
            else
                onsetLevel += (trigPeak - onsetLevel) * onsetRelCoef;

            // While a hit builds up, the reference level follows it; after
            // that it only falls.
            bool onset = false;
            if (onsetHold > 0)
            {
                --onsetHold;
                onsetLow = onsetLevel;
            }
            else if (onsetLevel >= onsetFloor && onsetLevel > onsetLow * onsetRatio)
            {
                onset     = true;
                onsetHold = onsetHoldSamples;
                onsetLow  = onsetLevel;
            }
            else
            {
                onsetLow = std::min (onsetLow, onsetLevel);
            }

            // A trigger that comes up through -40 dBFS is a hit as well, even
            // if it rises less than 12 dB above a very quiet bed.
            const bool audible = onsetLevel >= 0.01f;
            if (audible && ! onsetAudible && onsetLevel >= onsetFloor && onsetHold == 0)
            {
                onset     = true;
                onsetHold = onsetHoldSamples;
                onsetLow  = onsetLevel;
            }
            onsetAudible = audible;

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

            // ---- Front Cut: max hold per engagement ----
            // While the level stays above the threshold the duck may never
            // stay engaged longer than frontCutMs; the forced release glides
            // to unity (click-free) and latches until the engagement ends
            // (level drops) or a new onset arrives.
            if (frontCutMs > 0.0f)
            {
                if (levelDb > thresholdDb)
                {
                    if (engagementStartSample < 0)
                        engagementStartSample = sampleCounter;
                }
                else
                {
                    engagementStartSample = -1;   // engagement over: re-arm
                    cutLatched = false;
                }

                // A new onset starts a fresh ducking event: the previous
                // event's unity latch and engagement budget must not survive
                // it, otherwise a tight loop with a slow release would never
                // duck again after the first cut. This holds mid-glide too.
                if (onset)
                {
                    cutLatched = false;
                    engagementStartSample = -1;
                }

                const bool holdExpired = engagementStartSample >= 0
                    && sampleCounter - engagementStartSample >= frontCutSamples;

                // One forced release per engagement: the latch keeps the
                // natural envelope gain from re-triggering it.
                if (! cutLatched && holdExpired && std::abs (gainDb) > 0.01f)
                {
                    cutLatched = true;
                    ++forceStartCount;            // UI flash diagnostic
                }
            }
            else
            {
                engagementStartSample = -1;       // Front Cut off: nothing is
                cutLatched = false;               // carried over to the next use
            }

            // The cut scales the natural envelope gain by a smoothed amount,
            // so the applied gain is continuous in both directions: towards
            // unity at the forced-release rate (ending within 0.01 dB of it),
            // and back to the envelope gain along the ramp when a new hit (or
            // switching Front Cut off) lifts the latch. The ramp does not
            // follow the Attack time: the envelope gain it returns to has
            // been through the attack already, and a slower way back would
            // leave every hit after the first one ducked less than the first.
            if (cutLatched)
            {
                cutAmount += (1.0f - cutAmount) * forceCoef;
                if (std::abs (gainDb) * (1.0f - cutAmount) < 0.01f)
                    cutAmount = 1.0f;
            }
            else if (cutAmount > 0.0f)
            {
                cutAmount = std::max (0.0f, cutAmount - fadeStep);
            }

            if (cutAmount > 0.0f)
                gainDb = cutAmount < 1.0f ? gainDb * (1.0f - cutAmount) : 0.0f;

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