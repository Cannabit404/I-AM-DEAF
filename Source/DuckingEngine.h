#pragma once

#include <algorithm>
#include <array>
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
    float  tailCutMs   = 0.0f;        // > 0: once the trigger FALLS SILENT, the
                                      // release tail is capped from that moment
                                      // (budget runs from the sample END)
    float  frontCutMs  = 0.0f;        // > 0: max hold per engagement - the duck
                                      // never stays engaged longer than this
                                      // (0 = off)
    float  tailOffsetMs = 0.0f;       // manual fine-tune: shifts the predicted
                                      // sample end (and thus the cut boundary)
                                      // in ms steps, +/- range

    //--------------------------------------------------------------------------
    // State
    float hpfZ[2]     = { 0.0f, 0.0f };
    float lpfZ[2]     = { 0.0f, 0.0f };
    float prevScX[2]  = { 0.0f, 0.0f };
    float env[2]      = { 0.0f, 0.0f };
    float lastGainDb  = 0.0f;         // ducking gain (<= 0) of the last sample

    // Tail-cut state (only used when tailCutMs > 0)
    int64_t sampleCounter     = 0;
    int64_t releaseStartSample = -1;  // when the raw trigger last fell silent
    int64_t engagementStartSample = -1;// when the duck last engaged (level > thr)
    bool    forceActive       = false;// mid forced-release glide
    bool    tailCutLatched    = false;// forced release done: stay at unity
    float   forcedGainDb      = 0.0f;
    float   trigRawLevel      = 0.0f; // fast-attack / slow-release raw trigger level
    bool    rawWasActive      = true; // previous raw-active state (hit detection)
    uint64_t forceStartCount  = 0;    // monotonic: UI flash diagnostic, survives reset()

    // Cut causes: 0 none, 1 front cut, 2 tail cut (predicted or silent),
    // 3 safety release (next onset arrived while the previous duck was
    // still engaged).
    uint8_t forceSource = 0;
    uint8_t latchedBy   = 0;
    bool    forceSafety = false;   // mid safety-release glide (5 ms)

    // Tempo prediction: onset tracking + median hit-duration ring. The
    // predicted sample end (onset + median D + offset) is where the Tail
    // Cut boundary lands TailCut ms BEFORE - the cut runs right-to-left.
    int64_t lastOnsetSample = -1;
    int64_t prevOnsetSample = -1;
    std::array<int64_t, 16> hitDurs {};
    int     hitDurCount    = 0;
    int64_t medianHitDur   = -1;

    void reset()
    {
        hpfZ[0] = hpfZ[1] = lpfZ[0] = lpfZ[1] = 0.0f;
        prevScX[0] = prevScX[1] = 0.0f;
        env[0] = env[1] = 0.0f;
        lastGainDb = 0.0f;
        sampleCounter = 0;
        releaseStartSample = -1;
        engagementStartSample = -1;
        forceActive = false;
        tailCutLatched = false;
        forcedGainDb = 0.0f;
        trigRawLevel = 0.0f;
        rawWasActive = false;   // a signal at t=0 is an onset, not "already active"
        forceSource = 0;
        latchedBy = 0;
        forceSafety = false;
        lastOnsetSample = -1;
        prevOnsetSample = -1;
        hitDurCount = 0;
        medianHitDur = -1;
    }

    // Records one completed hit's duration and refreshes the median.
    void pushHitDur (int64_t d)
    {
        if (d <= 0)
            return;

        if (hitDurCount < (int) hitDurs.size ())
            hitDurs[(size_t) hitDurCount++] = d;
        else
        {
            for (size_t i = 1; i < hitDurs.size (); ++i)
                hitDurs[i - 1] = hitDurs[i];
            hitDurs[hitDurs.size () - 1] = d;
        }

        std::array<int64_t, 16> sorted {};
        for (int i = 0; i < hitDurCount; ++i)
            sorted[(size_t) i] = hitDurs[(size_t) i];
        std::sort (sorted.begin (), sorted.begin () + hitDurCount);
        medianHitDur = sorted[(size_t) (hitDurCount / 2)];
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
    //   cutFlagsOut   - per-sample cut flags (paused-preview shading):
    //     0x01 front cut acting (force or latch), 0x02 tail/safety acting,
    //     0x04 front budget counting, 0x08 tail budget counting,
    //     0x10 the truncated tail the predicted cut eats right-to-left
    void processSpan (const float* dryL, const float* dryR,
                      const float* scL, const float* scR,
                      int numSamples,
                      float* outL, float* outR,
                      float* trigL = nullptr, float* trigR = nullptr,
                      float* gainDbOut = nullptr, uint8_t* cutFlagsOut = nullptr)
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
                if (cutFlagsOut) cutFlagsOut[i] = 0;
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
        // The safety release (next onset) uses a faster ~5 ms glide.
        const float forceCoef    = 1.0f - std::exp (-1.0f / (float) (0.008 * sampleRate));
        const float safetyCoef   = 1.0f - std::exp (-1.0f / (float) (0.005 * sampleRate));
        const int64_t glideSamples = (int64_t) (0.008 * sampleRate);
        const int64_t tailCutSamples =
            (int64_t) (tailCutMs * 0.001 * sampleRate);
        const int64_t frontCutSamples =
            (int64_t) (frontCutMs * 0.001 * sampleRate);
        // Raw-trigger silence detector: fast attack, 20 ms release.
        const float rawDown = 1.0f - std::exp (-1.0f / (float) (0.020 * sampleRate));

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
                if (cutFlagsOut) cutFlagsOut[i] = 0;
                lastGainDb = 0.0f;
                continue;
            }

            // ---- Sidechain filtering (HPF -> LPF, one-pole each) ----
            float tl = triggerL[i];
            float tr = triggerR[i];

            // Raw trigger level (pre-filter): tells us when the trigger
            // signal itself ends, independent of the detector envelope.
            const float rawX = std::max (std::abs (tl), std::abs (tr));
            if (rawX > trigRawLevel)
                trigRawLevel = rawX;
            else
                trigRawLevel += (rawX - trigRawLevel) * rawDown;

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

            // ---- Front Cut + Tail Cut: two caps, one glide ----
            // Front Cut (max hold): while the level stays above the threshold
            //   the duck may never stay engaged longer than frontCutMs; it
            //   force-releases and re-arms when the level drops below.
            // Tail Cut (silent tail): once the raw trigger falls silent, the
            //   release tail is capped from that moment - the budget runs
            //   from the END of the sample/trigger.
            // Either cap forces the gain to unity with the ~8 ms glide; the
            // latch holds unity until the engagement ends (level drops).
            if (tailCutMs > 0.0f || frontCutMs > 0.0f)
            {
                if (levelDb > thresholdDb)
                {
                    if (engagementStartSample < 0)
                        engagementStartSample = sampleCounter;
                }
                else
                {
                    engagementStartSample = -1;   // engagement over: re-arm
                    tailCutLatched = false;
                    latchedBy   = 0;
                    forceSource = 0;
                    forceSafety = false;
                }

                const bool rawActive = trigRawLevel >= 0.01f;
                if (rawActive)
                {
                    // Only a silence -> active transition is a NEW HIT.
                    // Cancelling on every active sample would stall the glide
                    // on sustained material (the max-hold cap could never
                    // complete).
                    if (!rawWasActive)
                    {
                        releaseStartSample = -1;

                        prevOnsetSample = lastOnsetSample;
                        lastOnsetSample = sampleCounter;   // hit start

                        // Tail Cut part (b) - SAFETY RELEASE: a new onset
                        // arrives while the previous duck is still engaged
                        // (e.g. the next beat's sidechain stays below
                        // threshold while the old duck still rings). Cut it
                        // now with a fast click-free glide so nothing bleeds
                        // into the next beat.
                        bool safety = tailCutMs > 0.0f && !forceActive
                                    && !tailCutLatched && std::abs (gainDb) > 0.01f;

                        // With prediction history, the previous hit's
                        // predicted unity moment usually lands BEFORE this
                        // onset - then the predicted right-to-left cut
                        // already prevents the bleed and no safety release
                        // is needed.
                        if (safety && medianHitDur > 0 && prevOnsetSample >= 0)
                        {
                            const int64_t prevUnity =
                                prevOnsetSample + medianHitDur
                                + (int64_t) (tailOffsetMs * 0.001 * sampleRate)
                                - tailCutSamples - glideSamples;
                            if (prevUnity <= sampleCounter)
                                safety = false;
                        }

                        if (safety)
                        {
                            forceActive  = true;
                            forceSafety  = true;
                            forceSource  = 3;
                            forcedGainDb = gainDb;
                            ++forceStartCount;
                        }
                        else
                        {
                            forceActive = false;
                            forcedGainDb = 0.0f;
                            forceSafety = false;
                        }
                    }
                }
                else if (releaseStartSample < 0)
                {
                    releaseStartSample = sampleCounter;

                    // Hit ended: record its duration for the prediction.
                    if (tailCutMs > 0.0f && lastOnsetSample >= 0)
                        pushHitDur (releaseStartSample - lastOnsetSample);
                }
                rawWasActive = rawActive;

                // Tempo prediction: predicted sample end = last onset +
                // median hit duration + manual offset. The Tail Cut boundary
                // lands TailCut ms (+ 8 ms glide) BEFORE that end - the cut
                // runs right-to-left into the sample.
                int64_t predEnd = -1;
                if (tailCutMs > 0.0f && lastOnsetSample >= 0 && medianHitDur > 0)
                    predEnd = lastOnsetSample + medianHitDur
                            + (int64_t) (tailOffsetMs * 0.001 * sampleRate);

                const int64_t predForceAt  = predEnd - tailCutSamples - glideSamples;
                const bool predExpired = predEnd > 0 && sampleCounter >= predForceAt;

                const bool holdExpired = frontCutMs > 0.0f
                    && engagementStartSample >= 0
                    && sampleCounter - engagementStartSample >= frontCutSamples;
                // Retroactive after-end cap: fallback only while the
                // prediction has no history yet.
                const bool tailExpired = tailCutMs > 0.0f && predEnd < 0
                    && releaseStartSample >= 0
                    && sampleCounter - releaseStartSample >= tailCutSamples;

                // !tailCutLatched is essential: gainDb here is the NATURAL
                // envelope gain; without the latch guard the force would
                // re-trigger from it every sample after a completed cut
                // (sawtooth re-ducking).
                if (!forceActive && !tailCutLatched
                    && (holdExpired || predExpired || tailExpired)
                    && std::abs (gainDb) > 0.01f)
                {
                    forceActive  = true;
                    forceSafety  = false;
                    forceSource  = holdExpired ? 1 : 2;
                    forcedGainDb = gainDb;        // glide from the current gain
                    ++forceStartCount;            // UI flash diagnostic
                }

                if (forceActive)
                {
                    forcedGainDb += (0.0f - forcedGainDb)
                                   * (forceSafety ? safetyCoef : forceCoef);
                    if (std::abs (forcedGainDb) < 0.01f)
                    {
                        forcedGainDb   = 0.0f;
                        forceActive    = false;
                        forceSafety    = false;
                        tailCutLatched = true;
                        latchedBy      = forceSource;
                    }
                    gainDb = forcedGainDb;
                }
                else if (tailCutLatched)
                {
                    gainDb = 0.0f;
                }

                // Per-sample cut flags for the paused-preview shading.
                if (cutFlagsOut != nullptr)
                {
                    uint8_t f = 0;
                    if (forceActive)
                        f |= (forceSource == 1) ? 0x01 : 0x02;
                    else if (tailCutLatched)
                        f |= (latchedBy == 1) ? 0x01 : 0x02;

                    if (!forceActive && frontCutMs > 0.0f
                        && engagementStartSample >= 0
                        && sampleCounter - engagementStartSample < frontCutSamples)
                        f |= 0x04;
                    if (!forceActive && tailCutMs > 0.0f
                        && releaseStartSample >= 0
                        && sampleCounter - releaseStartSample < tailCutSamples)
                        f |= 0x08;
                    if (tailCutMs > 0.0f && predEnd > 0
                        && sampleCounter >= predForceAt && sampleCounter < predEnd)
                        f |= 0x10;   // the truncated tail (cut runs into it)

                    cutFlagsOut[i] = f;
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