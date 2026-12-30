/*
    Headless test host for the "I Am Deaf" VST3 sidechain ducker.

    Loads the built .vst3 binary through juce_audio_processors_headless,
    feeds it deterministic test signals and measures the ducking behaviour:

      Test A  internal trigger (Trigger = Internal): main signal ducks itself
      Test A2 below threshold: no ducking, unity gain
      Test B  sidechain bus connected: ducking driven by the sidechain only
      Test C  Bypass: bit-exact pass-through
      Test D  Output trim with no trigger source
      Test E  SC HPF/LPF filtering shapes the sidechain detector
      Test F  offline DuckingEngine reproduces the real-time DSP exactly
      Test G  Front Cut: max hold per engagement
      Test H  null paths (Mix 0 / silent sidechain) + polarity invert
      Test I  loudness meter (BS.1770 K-weighted LUFS + peak)

    Run:  TestHost.exe [path\to\I Am Deaf.vst3]
*/

#include <juce_core/juce_core.h>
#include <juce_audio_processors_headless/juce_audio_processors_headless.h>

#include "../Source/DuckingEngine.h"
#include "../Source/LoudnessMeter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

namespace
{
    //==============================================================================
    constexpr double testSampleRate = 44100.0;
    constexpr int    blockSize  = 4096;

    int failures = 0;
    int checks   = 0;

    void check (bool condition, const juce::String& what)
    {
        ++checks;
        std::printf ("  [%s] %s\n", condition ? "PASS" : "FAIL", what.toRawUTF8());
        if (! condition)
            ++failures;
    }

    void section (const juce::String& title)
    {
        std::printf ("\n=== %s ===\n", title.toRawUTF8());
    }

    //==============================================================================
    // Signal / measurement helpers

    double rmsDbOf (const float* data, int numSamples)
    {
        double sum = 0.0;
        for (int i = 0; i < numSamples; ++i)
            sum += (double) data[i] * (double) data[i];

        const double mean = sum / (double) juce::jmax (1, numSamples);
        return 10.0 * std::log10 (mean + 1e-20);
    }

    // Stereo sine with the given peak amplitude on the given channels.
    void fillSine (juce::AudioBuffer<float>& buf,
                   std::initializer_list<int> channels,
                   float peak, double freqHz)
    {
        const int n = buf.getNumSamples();

        for (int ch : channels)
        {
            auto* p = buf.getWritePointer (ch);
            for (int i = 0; i < n; ++i)
                p[i] = peak * (float) std::sin (2.0 * juce::MathConstants<double>::pi
                                                * freqHz * (double) i / testSampleRate);
        }
    }

    //==============================================================================
    // Parameter handling.
    //
    // The host sees the controller's VST3Parameter wrappers, whose values are
    // normalised 0..1. The plugin's NormalisableRange definitions are mirrored
    // here (they must stay in sync with Source/PluginProcessor.cpp) so actual
    // values can be converted to normalised form exactly, skew included.

    const juce::NormalisableRange<float> thresholdRange (-60.0f, 0.0f, 0.1f);
    const juce::NormalisableRange<float> ratioRange     (0.0f, 1000.0f, 1.0f);
    const juce::NormalisableRange<float> attackRange    (0.1f, 100.0f, 0.01f, 0.3f);
    const juce::NormalisableRange<float> releaseRange   (10.0f, 1000.0f, 0.1f, 0.3f);
    const juce::NormalisableRange<float> detectionRange (0.0f, 1.0f, 1.0f);
    const juce::NormalisableRange<float> triggerRange   (0.0f, 1.0f, 1.0f);
    const juce::NormalisableRange<float> hpfRange       (20.0f, 500.0f, 1.0f, 0.5f);
    const juce::NormalisableRange<float> lpfRange       (1000.0f, 16000.0f, 1.0f, 0.4f);
    const juce::NormalisableRange<float> mixRange       (0.0f, 100.0f, 0.1f);
    const juce::NormalisableRange<float> outputRange    (-24.0f, 24.0f, 0.1f);
    const juce::NormalisableRange<float> frontCutRange  (0.0f, 500.0f, 1.0f, 0.3f);

    // The processor overrides getBypassParameter(), so the VST3 wrapper does
    // NOT add its own 'byps' bool - the plugin's "Bypass" (hashed id) is the
    // single canonical bypass. The wrapper-provided id is kept here
    // defensively, in case a build ever exposes it again.
    const juce::String wrapperBypassId = "1652125811"; // 0x62797073

    // Hosted parameters (everything a hosted plugin exposes) carry a stable
    // format-specific id; the plain AudioProcessorParameter base does not.
    juce::String paramIdOf (juce::AudioProcessorParameter* p)
    {
        if (auto* hosted = dynamic_cast<juce::HostedAudioProcessorParameter*> (p))
            return hosted->getParameterID();

        return {};
    }

    juce::AudioProcessorParameter* findParam (juce::AudioPluginInstance& inst,
                                              const juce::String& name)
    {
        for (auto* p : inst.getParameters())
        {
            if (p->getName (256) != name)
                continue;

            if (name == "Bypass" && paramIdOf (p) == wrapperBypassId)
                continue; // wrapper-provided bypass, not the plugin's

            return p;
        }
        return nullptr;
    }

    void setParam (juce::AudioPluginInstance& inst, const juce::String& name, float actualValue)
    {
        auto* p = findParam (inst, name);
        jassert (p != nullptr);

        if (p == nullptr)
            return;

        float normalised = 0.0f;

        if (name == "Threshold")       normalised = thresholdRange.convertTo0to1 (actualValue);
        else if (name == "Ratio")      normalised = ratioRange.convertTo0to1 (actualValue);
        else if (name == "Attack")     normalised = attackRange.convertTo0to1 (actualValue);
        else if (name == "Release")    normalised = releaseRange.convertTo0to1 (actualValue);
        else if (name == "Detection")  normalised = detectionRange.convertTo0to1 (actualValue);
        else if (name == "Trigger")    normalised = triggerRange.convertTo0to1 (actualValue);
        else if (name == "SC HPF")     normalised = hpfRange.convertTo0to1 (actualValue);
        else if (name == "SC LPF")     normalised = lpfRange.convertTo0to1 (actualValue);
        else if (name == "Mix")        normalised = mixRange.convertTo0to1 (actualValue);
        else if (name == "Output")     normalised = outputRange.convertTo0to1 (actualValue);
        else if (name == "Front Cut")  normalised = frontCutRange.convertTo0to1 (actualValue);
        else if (name == "Filter On" || name == "Bypass" || name == "Polarity")
            normalised = actualValue > 0.5f ? 1.0f : 0.0f;
        else
            jassertfalse; // unknown parameter

        p->setValueNotifyingHost (normalised);
    }

    //==============================================================================
    // Plugin loading

    std::unique_ptr<juce::AudioPluginInstance> loadPlugin (const juce::String& path,
                                                           juce::String& errorMessage)
    {
        juce::AudioPluginFormatManager formats;
        juce::addHeadlessDefaultFormatsToManager (formats);

        juce::OwnedArray<juce::PluginDescription> descriptions;
        for (auto* format : formats.getFormats())
            format->findAllTypesForFile (descriptions, path);

        if (descriptions.isEmpty())
        {
            errorMessage = "No plugin types found in file: " + path;
            return nullptr;
        }

        // Prefer the VST3 description if the file happens to contain several.
        juce::PluginDescription* chosen = descriptions[0];
        for (auto* d : descriptions)
            if (d->fileOrIdentifier.endsWithIgnoreCase (".vst3"))
                chosen = d;

        return formats.createPluginInstance (*chosen, testSampleRate, blockSize, errorMessage);
    }

    //==============================================================================
    // Test A / A2: internal trigger mode.
    //
    // With Trigger = Internal the main input drives the detector itself.
    // A -6 dBFS-peak sine has an RMS of -9.03 dBFS. In RMS detection the
    // envelope follows the squared waveform, whose 880 Hz ripple is fast
    // compared with the 3 ms attack, so the follower settles near the peak
    // of the square: the detector reads about -6 dBFS rather than the true
    // -9.03 dBFS RMS. With Threshold -24 and Ratio 200 (real ratio
    // 1 + 200^2/1000 = 41) that predicts a steady-state gain reduction of
    // about 17.6 dB; the measured value sits in the 12..18 dB window below.

    void testInternalTrigger (juce::AudioPluginInstance& inst)
    {
        section ("Test A: internal trigger ducking");

        setParam (inst, "Trigger",   1.0f);   // Internal
        setParam (inst, "Threshold", -24.0f);
        setParam (inst, "Ratio",     200.0f); // ~401 : 1
        setParam (inst, "Detection", 1.0f);   // RMS
        setParam (inst, "Mix",       100.0f);
        setParam (inst, "Output",    0.0f);

        inst.prepareToPlay (testSampleRate, blockSize);

        // Parameter round-trip: the normalised value the host sees must match
        // the normalised form of the actual value we asked for.
        auto* thr = findParam (inst, "Threshold");
        check (thr != nullptr && std::abs (thr->getValue() - thresholdRange.convertTo0to1 (-24.0f)) < 1e-4f,
               "Threshold parameter round-trips through the host");

        juce::AudioBuffer<float> probe (2, blockSize);
        fillSine (probe, { 0, 1 }, 0.5f, 440.0); // -6 dBFS peak
        const double inRms = rmsDbOf (probe.getReadPointer (0), blockSize);

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buf (2, blockSize);

        fillSine (buf, { 0, 1 }, 0.5f, 440.0);   // settling block
        inst.processBlock (buf, midi);

        fillSine (buf, { 0, 1 }, 0.5f, 440.0);   // measured block
        inst.processBlock (buf, midi);

        const double outRms = rmsDbOf (buf.getReadPointer (0), blockSize);

        std::printf ("  input RMS      : %6.2f dBFS\n", inRms);
        std::printf ("  output RMS     : %6.2f dBFS\n", outRms);
        std::printf ("  gain reduction : %6.2f dB\n", inRms - outRms);

        check (std::abs (inRms - (-9.03)) < 0.5,
               "input RMS is about -9 dBFS (-6 dBFS peak sine)");

        const double dropDb = inRms - outRms;
        check (dropDb > 12.0 && dropDb < 18.0,
               "internal trigger ducks by ~15 dB (12..18 dB window)");
        check (outRms < -18.0, "output level clearly reduced");
    }

    void testBelowThreshold (juce::AudioPluginInstance& inst)
    {
        section ("Test A2: below threshold, no ducking");

        setParam (inst, "Threshold", 0.0f); // -9 dBFS RMS is below 0 dBFS

        juce::AudioBuffer<float> buf (2, blockSize);
        fillSine (buf, { 0, 1 }, 0.5f, 440.0);

        const double inRms = rmsDbOf (buf.getReadPointer (0), blockSize);

        juce::MidiBuffer midi;
        inst.processBlock (buf, midi); // envelope already settled from Test A

        const double outRms = rmsDbOf (buf.getReadPointer (0), blockSize);

        std::printf ("  input RMS  : %6.2f dBFS\n", inRms);
        std::printf ("  output RMS : %6.2f dBFS\n", outRms);

        check (std::abs (inRms - outRms) < 0.5,
               "signal below threshold passes through unchanged");
    }

    //==============================================================================
    // Test B: the real sidechain bus.
    //
    // The layout is switched to two stereo input buses (main + sidechain)
    // while the instance is still deactivated, then prepared again. Host
    // buffer layout: ch0-1 main in, ch2-3 sidechain in, ch0-1 main out.

    void testSidechainBus (juce::AudioPluginInstance& inst)
    {
        section ("Test B: sidechain bus routing");

        // The bus layout can only be changed while the plug-in is inactive:
        // Test A prepared (and thus activated) the instance, so deactivate
        // it first - exactly what a real host does before setBusArrangements.
        inst.releaseResources();

        juce::AudioProcessor::BusesLayout layout;
        layout.inputBuses.add  (juce::AudioChannelSet::stereo());
        layout.inputBuses.add  (juce::AudioChannelSet::stereo());
        layout.outputBuses.add (juce::AudioChannelSet::stereo());

        check (inst.setBusesLayout (layout), "sidechain layout accepted");
        check (inst.getTotalNumInputChannels() == 4, "host buffer has 4 input channels");

        setParam (inst, "Trigger",   0.0f);   // Sidechain
        setParam (inst, "Threshold", -24.0f);
        setParam (inst, "Ratio",     200.0f);
        setParam (inst, "Detection", 1.0f);   // RMS
        setParam (inst, "Filter On", 0.0f);
        setParam (inst, "Mix",       100.0f);
        setParam (inst, "Output",    0.0f);

        inst.prepareToPlay (testSampleRate, blockSize);

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buf (4, blockSize);

        // -30 dBFS-peak main (RMS -33.0 dB), loud sidechain (-6 dBFS peak).
        auto runBlock = [&] (float mainPeak, float scPeak)
        {
            buf.clear();
            fillSine (buf, { 0, 1 }, mainPeak, 440.0);
            if (scPeak > 0.0f)
                fillSine (buf, { 2, 3 }, scPeak, 440.0);
            inst.processBlock (buf, midi);
        };

        // Phase 1: loud sidechain ducks the (quiet) main signal.
        runBlock (0.0316f, 0.5f); // settling
        runBlock (0.0316f, 0.5f); // measured

        const double inRms  = -33.01; // -30 dBFS peak sine RMS, computed analytically
        const double outRms = rmsDbOf (buf.getReadPointer (0), blockSize);

        std::printf ("  main RMS in    : %6.2f dBFS\n", inRms);
        std::printf ("  main RMS out   : %6.2f dBFS\n", outRms);
        std::printf ("  sidechain gain reduction: %6.2f dB\n", inRms - outRms);

        const double dropDb = inRms - outRms;
        check (dropDb > 10.0 && dropDb < 18.0,
               "sidechain drives ducking (~15 dB, 10..18 dB window)");

        // Phase 2: sidechain silent -> envelope releases, gain returns to 0.
        // In RMS detection the envelope follows the squared signal, so the
        // level (= sqrt(envelope)) decays at half the envelope's dB rate:
        // release 120 ms at 44.1 kHz gives ~3.36 dB per 4096-sample block.
        // Eight blocks pull the level ~27 dB down, well below the -24 dB
        // threshold, so the gain must be back at unity.
        for (int i = 0; i < 8; ++i)
            runBlock (0.0316f, 0.0f);

        const double outRms2 = rmsDbOf (buf.getReadPointer (0), blockSize);

        std::printf ("  main RMS out (SC silent): %6.2f dBFS\n", outRms2);
        check (std::abs (inRms - outRms2) < 0.5,
               "ducking releases when the sidechain goes silent");
    }

    //==============================================================================
    // Test C: bypass.
    //
    // The processor overrides getBypassParameter(), so the host sees exactly
    // one "Bypass" parameter - the plugin's own - and it must route to the
    // DSP (bit-exact pass-through when on).
    //
    // The layout is still the 4-channel sidechain one from Test B, with a
    // loud sidechain: without bypass the main would be ducked, with bypass
    // the output must be bit-exact input.

    void testBypass (juce::AudioPluginInstance& inst)
    {
        section ("Test C: bypass pass-through");

        int bypassCount = 0;
        juce::AudioProcessorParameter* pluginBypass = nullptr;

        for (auto* p : inst.getParameters())
        {
            if (p->getName (256) != "Bypass")
                continue;

            ++bypassCount;
            if (paramIdOf (p) != wrapperBypassId)
                pluginBypass = p;
        }

        check (bypassCount == 1, "host sees exactly one Bypass parameter");
        check (pluginBypass != nullptr, "that Bypass is the plugin's own (not the wrapper's)");

        setParam (inst, "Trigger",   1.0f);   // would duck loudly without bypass
        setParam (inst, "Threshold", -24.0f);
        setParam (inst, "Ratio",     200.0f);
        setParam (inst, "Mix",       100.0f);
        setParam (inst, "Output",    0.0f);

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buf (4, blockSize);
        juce::AudioBuffer<float> saved (2, blockSize);

        fillSine (buf, { 0, 1 }, 0.5f, 440.0);
        fillSine (buf, { 2, 3 }, 0.5f, 440.0); // loud sidechain

        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < blockSize; ++i)
                saved.getWritePointer (ch)[i] = buf.getReadPointer (ch)[i];

        setParam (inst, "Bypass", 1.0f);
        inst.processBlock (buf, midi);

        double maxDiff = 0.0;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < blockSize; ++i)
                maxDiff = juce::jmax (maxDiff,
                                      (double) std::abs (buf.getReadPointer (ch)[i]
                                                         - saved.getReadPointer (ch)[i]));

        std::printf ("  max |out - in|: %.3e\n", maxDiff);
        check (maxDiff < 1e-6, "bypassed output is bit-exact input");

        setParam (inst, "Bypass", 0.0f);
    }

    //==============================================================================
    // Test D: output trim with no ducking.

    void testOutputTrim (juce::AudioPluginInstance& inst)
    {
        section ("Test D: output trim");

        setParam (inst, "Trigger",   1.0f);   // internal
        setParam (inst, "Threshold", 0.0f);   // -9 dBFS RMS stays below -> no ducking
        setParam (inst, "Mix",       100.0f);
        setParam (inst, "Output",    -12.0f);

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buf (4, blockSize);

        // Fresh input for every block: the output is written into the same
        // buffer, so re-processing without refilling would attenuate twice.
        for (int block = 0; block < 2; ++block)
        {
            fillSine (buf, { 0, 1 }, 0.5f, 440.0); // -6 dBFS peak, RMS -9.03 dBFS
            inst.processBlock (buf, midi);
        }

        const double outRms = rmsDbOf (buf.getReadPointer (0), blockSize);

        std::printf ("  input RMS  : %6.2f dBFS\n", -9.03);
        std::printf ("  output RMS : %6.2f dBFS\n", outRms);

        check (std::abs ((-9.03 - outRms) - 12.0) < 0.5,
               "Output -12 dB trims the level by 12 dB");
    }

    //==============================================================================
    // Test E: sidechain filtering.
    //
    // With Filter On, the sidechain passes through a one-pole HPF (SC HPF)
    // and a one-pole LPF (SC LPF) before detection. A 100 Hz trigger below
    // the HPF cutoff must be heavily attenuated, producing much less ducking
    // than with the filter wide open.

    void testSidechainFilter (juce::AudioPluginInstance& inst)
    {
        section ("Test E: sidechain HPF/LPF filtering");

        setParam (inst, "Trigger",   0.0f);   // Sidechain
        setParam (inst, "Threshold", -24.0f);
        setParam (inst, "Ratio",     200.0f);
        setParam (inst, "Detection", 1.0f);   // RMS
        setParam (inst, "Filter On", 1.0f);
        setParam (inst, "SC LPF",    16000.0f); // wide open
        setParam (inst, "Mix",       100.0f);
        setParam (inst, "Output",    0.0f);

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buf (4, blockSize);

        // Returns the steady-state gain reduction (dB) for a 100 Hz sidechain.
        auto duckingFor = [&] (float hpfHz) -> double
        {
            setParam (inst, "SC HPF", hpfHz);

            // Six blocks let the envelope settle from its previous state
            // (release 120 ms needs ~4.5 blocks to travel the full distance).
            for (int block = 0; block < 6; ++block)
            {
                buf.clear();
                fillSine (buf, { 0, 1 }, 0.0316f, 440.0); // quiet main
                fillSine (buf, { 2, 3 }, 0.5f, 100.0);    // 100 Hz trigger
                inst.processBlock (buf, midi);
            }

            return -33.01 - rmsDbOf (buf.getReadPointer (0), blockSize);
        };

        const double grFiltered = duckingFor (500.0f); // 100 Hz below cutoff
        const double grOpen     = duckingFor (20.0f);  // HPF wide open

        std::printf ("  GR, SC HPF 500 Hz (100 Hz trigger filtered): %6.2f dB\n", grFiltered);
        std::printf ("  GR, SC HPF  20 Hz (100 Hz trigger passes) : %6.2f dB\n", grOpen);

        check (grFiltered < 8.0, "HPF above the trigger frequency kills most of the ducking");
        check (grOpen > 12.0, "open HPF lets the trigger duck normally");
        check (grOpen - grFiltered > 8.0, "SC HPF measurably shapes the detector");
    }

    //==============================================================================
    // Test F: offline engine identity.
    //
    // The editor's paused "preview" re-renders the frozen audio through
    // DuckingEngine. This check proves the engine reproduces the real-time
    // DSP sample-exact for identical input and settings, so the preview can
    // never drift away from what the plugin actually does.

    void testEngineIdentity (juce::AudioPluginInstance& inst)
    {
        section ("Test F: offline engine matches real-time DSP");

        constexpr int numBlocks = 4;
        const int total = numBlocks * blockSize;

        // Fresh engine state inside the plugin.
        inst.releaseResources();
        inst.prepareToPlay (testSampleRate, blockSize);

        const double w = 2.0 * juce::MathConstants<double>::pi;

        auto maxDiffOf = [&] (const std::vector<float>& a, const std::vector<float>& b)
        {
            double m = 0.0;
            for (int i = 0; i < total; ++i)
                m = std::max (m, (double) std::abs (a[(size_t) i] - b[(size_t) i]));
            return m;
        };

        // ---- Variant 1: external sidechain, filter on ----
        setParam (inst, "Trigger",   0.0f);
        setParam (inst, "Threshold", -24.0f);
        setParam (inst, "Ratio",     200.0f);
        setParam (inst, "Detection", 1.0f);   // RMS
        setParam (inst, "Filter On", 1.0f);
        setParam (inst, "SC HPF",    120.0f);
        setParam (inst, "SC LPF",    6000.0f);
        setParam (inst, "Attack",    3.0f);
        setParam (inst, "Release",   120.0f);
        setParam (inst, "Mix",       100.0f);
        setParam (inst, "Output",    -3.0f);
        setParam (inst, "Bypass",    0.0f);

        std::vector<float> mainL ((size_t) total), mainR ((size_t) total);
        std::vector<float> scL ((size_t) total),   scR ((size_t) total);
        std::vector<float> hostL ((size_t) total), hostR ((size_t) total);

        for (int i = 0; i < total; ++i)
        {
            const double t = (double) i / testSampleRate;
            mainL[(size_t) i] = 0.0316f * (float) std::sin (w * 440.0 * t);
            mainR[(size_t) i] = 0.0316f * (float) std::sin (w * 440.0 * t);
            scL[(size_t) i]   = 0.5f * (float) std::sin (w * 100.0 * t) * (float) std::cos (w * 7.0 * t);
            scR[(size_t) i]   = 0.25f * (float) std::sin (w * 233.0 * t);
        }

        juce::MidiBuffer midi;
        juce::AudioBuffer<float> buf (4, blockSize);

        for (int b = 0; b < numBlocks; ++b)
        {
            const int off = b * blockSize;
            for (int i = 0; i < blockSize; ++i)
            {
                buf.getWritePointer (0)[i] = mainL[(size_t) off + i];
                buf.getWritePointer (1)[i] = mainR[(size_t) off + i];
                buf.getWritePointer (2)[i] = scL[(size_t) off + i];
                buf.getWritePointer (3)[i] = scR[(size_t) off + i];
            }

            inst.processBlock (buf, midi);

            for (int i = 0; i < blockSize; ++i)
            {
                hostL[(size_t) off + i] = buf.getReadPointer (0)[i];
                hostR[(size_t) off + i] = buf.getReadPointer (1)[i];
            }
        }

        std::vector<float> offL ((size_t) total), offR ((size_t) total);

        DuckingEngine eng;
        eng.reset();
        eng.sampleRate      = testSampleRate;
        eng.thresholdDb     = -24.0f;
        eng.ratio           = 1.0f + 200.0f * 200.0f / 1000.0f; // param 200 -> 41
        eng.attackMs        = 3.0f;
        eng.releaseMs       = 120.0f;
        eng.useRms          = true;
        eng.internalTrigger = false;
        eng.filterOn        = true;
        eng.hpfHz           = 120.0f;
        eng.lpfHz           = 6000.0f;
        eng.mix             = 1.0f;
        eng.outputDb        = -3.0f;
        eng.bypass          = false;
        eng.scAvailable     = true;

        eng.processSpan (mainL.data(), mainR.data(), scL.data(), scR.data(), total,
                         offL.data(), offR.data());

        const double diffSC = std::max (maxDiffOf (offL, hostL), maxDiffOf (offR, hostR));

        std::printf ("  max |offline - realtime| (sidechain, filtered): %.3e\n", diffSC);
        check (diffSC < 1e-5, "offline engine reproduces real-time DSP (sidechain, filtered)");

        // ---- Variant 2: internal trigger, filter off ----
        inst.releaseResources();
        inst.prepareToPlay (testSampleRate, blockSize);

        setParam (inst, "Trigger",   1.0f);   // Internal
        setParam (inst, "Filter On", 0.0f);
        setParam (inst, "Output",    0.0f);

        for (int i = 0; i < total; ++i)
        {
            const double t = (double) i / testSampleRate;
            mainL[(size_t) i] = 0.5f * (float) std::sin (w * 440.0 * t);
            mainR[(size_t) i] = 0.5f * (float) std::sin (w * 440.0 * t);
            scL[(size_t) i] = 0.0f;
            scR[(size_t) i] = 0.0f;
        }

        for (int b = 0; b < numBlocks; ++b)
        {
            const int off = b * blockSize;
            for (int i = 0; i < blockSize; ++i)
            {
                buf.getWritePointer (0)[i] = mainL[(size_t) off + i];
                buf.getWritePointer (1)[i] = mainR[(size_t) off + i];
                buf.getWritePointer (2)[i] = 0.0f;
                buf.getWritePointer (3)[i] = 0.0f;
            }

            inst.processBlock (buf, midi);

            for (int i = 0; i < blockSize; ++i)
            {
                hostL[(size_t) off + i] = buf.getReadPointer (0)[i];
                hostR[(size_t) off + i] = buf.getReadPointer (1)[i];
            }
        }

        eng.reset();
        eng.internalTrigger = true;
        eng.filterOn        = false;
        eng.outputDb        = 0.0f;

        eng.processSpan (mainL.data(), mainR.data(), scL.data(), scR.data(), total,
                         offL.data(), offR.data());

        const double diff2 = std::max (maxDiffOf (offL, hostL), maxDiffOf (offR, hostR));

        std::printf ("  max |offline - realtime| (internal trigger) : %.3e\n", diff2);
        check (diff2 < 1e-5, "offline engine reproduces real-time DSP (internal trigger)");
    }

    //==============================================================================
    // Test G: Front Cut - max hold per engagement.
    //
    // Case 1 - sustained sidechain: the duck may never stay engaged longer
    //   than the budget; without the cut a drone holds it indefinitely.
    // Case 2 - burst then silence: a one-shot longer than the knob is cut
    // mid-body; without the cut the slow release drags the duck on.
    // Parameter export check.


    void testTailCut (juce::AudioPluginInstance& inst)
    {
        section ("Test G: front cut max hold per engagement");

        constexpr int numBlocks = 6;

        // burstBlocks = loud sidechain blocks (numBlocks = fully sustained).
        // Returns the last block's RMS (comfortably past burst end + budget).
        auto runCase = [&] (float frontCutMs, int burstBlocks) -> double
        {
            inst.releaseResources();
            inst.prepareToPlay (testSampleRate, blockSize);

            setParam (inst, "Trigger",   0.0f);    // Sidechain
            setParam (inst, "Threshold", -24.0f);
            setParam (inst, "Ratio",     200.0f);
            setParam (inst, "Detection", 1.0f);    // RMS
            setParam (inst, "Filter On", 0.0f);
            setParam (inst, "Attack",    3.0f);
            setParam (inst, "Release",   1000.0f); // slow: the tail drags without cut
            setParam (inst, "Mix",       100.0f);
            setParam (inst, "Output",    0.0f);
            setParam (inst, "Bypass",    0.0f);
            setParam (inst, "Front Cut", frontCutMs);

            juce::MidiBuffer midi;
            juce::AudioBuffer<float> buf (4, blockSize);
            double lastRms = 0.0;

            for (int b = 0; b < numBlocks; ++b)
            {
                buf.clear();
                fillSine (buf, { 0, 1 }, 0.0316f, 440.0);   // quiet main
                if (b < burstBlocks)
                    fillSine (buf, { 2, 3 }, 0.5f, 440.0);  // trigger burst

                inst.processBlock (buf, midi);

                if (b == numBlocks - 1)
                    lastRms = rmsDbOf (buf.getReadPointer (0), blockSize);
            }

            return lastRms;
        };

        const double inRms = -33.01;

        // ---- Case 1: sustained sidechain, max hold ----
        const double susFront = runCase (100.0f, numBlocks);
        const double susNone  = runCase (0.0f,   numBlocks);

        std::printf ("  sustained, Front Cut 100 ms : %6.2f dBFS\n", susFront);
        std::printf ("  sustained, no cut           : %6.2f dBFS\n", susNone);

        check (std::abs (inRms - susFront) < 0.5,
               "Front Cut force-releases a sustained duck within the budget");
        check (inRms - susNone > 10.0,
               "sustained sidechain holds the duck without any cut");

        // ---- Case 2: burst then silence ----
        const double bsFront = runCase (100.0f, 2);
        const double bsNone  = runCase (0.0f,   2);

        std::printf ("  burst+silence, Front Cut 100 : %6.2f dBFS\n", bsFront);
        std::printf ("  burst+silence, no cut        : %6.2f dBFS\n", bsNone);

        check (std::abs (inRms - bsFront) < 0.5,
               "Front Cut cuts a one-shot longer than the knob");
        check (inRms - bsNone > 7.0,
               "slow release keeps the duck alive after the trigger ended");
    }

    //==============================================================================
    // Test H: null paths + polarity invert.
    //
    // Case 1 - active duck, Mix = 0: the gain computer's output is scaled by
    //   zero, so the dry path must survive bit-exactly (null-test transparency).
    // Case 2 - silent sidechain, Mix = 100: the duck never engages, unity gain
    //   must pass the dry signal through bit-exactly.
    // Case 3 - Polarity on vs off: the inverted output must be the exact
    //   negation of the non-inverted one.

    void testNullAndPolarity (juce::AudioPluginInstance& inst)
    {
        section ("Test H: null paths + polarity invert");

        constexpr int numBlocks = 3;

        // Runs numBlocks blocks: sine on main, the given sidechain peak.
        // Returns the max |out - in| residual (0 = bit-exact null) and
        // optionally captures the output samples for comparison.
        auto runCase = [&] (float mixPct, float scPeak, bool polarity,
                            std::vector<float>* capture) -> double
        {
            inst.releaseResources();
            inst.prepareToPlay (testSampleRate, blockSize);

            setParam (inst, "Trigger",   0.0f);    // Sidechain
            setParam (inst, "Threshold", -24.0f);
            setParam (inst, "Ratio",     200.0f);
            setParam (inst, "Detection", 1.0f);    // RMS
            setParam (inst, "Filter On", 0.0f);
            setParam (inst, "Attack",    3.0f);
            setParam (inst, "Release",   120.0f);
            setParam (inst, "Mix",       mixPct);
            setParam (inst, "Output",    0.0f);
            setParam (inst, "Front Cut", 0.0f);
            setParam (inst, "Bypass",    0.0f);
            setParam (inst, "Polarity",  polarity ? 1.0f : 0.0f);

            juce::MidiBuffer midi;
            juce::AudioBuffer<float> buf (4, blockSize);
            double maxResidual = 0.0;

            for (int b = 0; b < numBlocks; ++b)
            {
                buf.clear();
                fillSine (buf, { 0, 1 }, 0.0316f, 440.0);       // quiet main
                if (scPeak > 0.0f)
                    fillSine (buf, { 2, 3 }, scPeak, 440.0);    // trigger

                const float* inL = buf.getReadPointer (0);
                const float* inR = buf.getReadPointer (1);
                std::vector<float> copyL (inL, inL + blockSize);
                std::vector<float> copyR (inR, inR + blockSize);

                inst.processBlock (buf, midi);

                const float* outL = buf.getReadPointer (0);
                const float* outR = buf.getReadPointer (1);

                for (int i = 0; i < blockSize; ++i)
                {
                    maxResidual = std::max (maxResidual,
                                            (double) std::abs (outL[i] - copyL[(size_t) i]));
                    maxResidual = std::max (maxResidual,
                                            (double) std::abs (outR[i] - copyR[(size_t) i]));

                    if (capture != nullptr)
                    {
                        capture->push_back (outL[i]);
                        capture->push_back (outR[i]);
                    }
                }
            }

            return maxResidual;
        };

        // ---- Case 1: active duck, Mix = 0 -> dry path must be bit-exact ----
        const double resMix0 = runCase (0.0f, 0.5f, false, nullptr);
        std::printf ("  Mix 0%%, duck active, max residual : %.3e\n", resMix0);
        check (resMix0 < 1e-9, "Mix 0% passes the dry signal bit-exactly (null)");

        // ---- Case 2: silent sidechain, Mix = 100 -> unity gain, bit-exact ----
        const double resUnity = runCase (100.0f, 0.0f, false, nullptr);
        std::printf ("  silent SC, Mix 100%%, max residual : %.3e\n", resUnity);
        check (resUnity < 1e-9, "silent sidechain passes unity gain bit-exactly (null)");

        // ---- Case 3: polarity on vs off -> exact negation ----
        std::vector<float> capOff, capOn;
        runCase (100.0f, 0.0f, false, &capOff);
        runCase (100.0f, 0.0f, true,  &capOn);

        bool inverted = ! capOff.empty () && capOff.size () == capOn.size ();
        for (size_t i = 0; inverted && i < capOff.size (); ++i)
            inverted = capOn[i] == -capOff[i];

        std::printf ("  polarity on == -off               : %s\n",
                     inverted ? "yes" : "no");
        check (inverted, "Polarity inverts the output exactly (null-test aid)");
    }

    //==============================================================================
    // Test I: loudness meter (ITU-R BS.1770 K-weighting).
    //
    // Unit test on the shared LoudnessMeter DSP (the processor feeds it the
    // final output on the audio thread). Checks: silence reads the floor, a
    // 0 dBFS 1 kHz sine reads a sane momentary LUFS, halving the amplitude
    // drops the reading by exactly 20*log10(2) = 6.02 dB (K-weighting is
    // linear, so the level difference carries through), and the peak hold
    // matches the sine's true peak.

    void testLoudnessMeter ()
    {
        section ("Test I: loudness meter (BS.1770 K-weighted)");

        // Feeds the given stereo sine peak (0 = silence) through the meter
        // and returns { momentary LUFS, short-term LUFS, peak dBFS }.
        auto runMeter = [] (double peak, int numBlocks) -> std::array<double, 3>
        {
            LoudnessMeter m;
            m.prepare (testSampleRate);

            const double w = 2.0 * juce::MathConstants<double>::pi
                           * 1000.0 / testSampleRate;

            for (int b = 0; b < numBlocks; ++b)
                for (int i = 0; i < blockSize; ++i)
                {
                    const double x = peak > 0.0
                        ? peak * std::sin (w * (double) (b * blockSize + i))
                        : 0.0;

                    m.feed (x, x);
                    m.decayPeak (1.0);   // no decay inside a test run
                }

            return { m.lufsOf (m.momSum, m.momCount),
                     m.lufsOf (m.stSum,  m.stCount),
                     m.peakHold > 1e-9 ? 20.0 * std::log10 (m.peakHold) : -70.0 };
        };

        const int nBlocks = (int) (0.6 * testSampleRate / blockSize) + 1;

        // ---- Silence reads the floor ----
        const auto sil = runMeter (0.0, nBlocks);
        std::printf ("  silence         : M %.1f  S %.1f  PK %.1f\n",
                     sil[0], sil[1], sil[2]);
        check (sil[0] <= -69.0 && sil[2] <= -69.0,
               "meter reads the floor on silence");

        // ---- 0 dBFS 1 kHz sine: sane momentary reading ----
        const auto full = runMeter (1.0, nBlocks);
        std::printf ("  0 dBFS 1 kHz    : M %.2f  S %.2f  PK %.2f\n",
                     full[0], full[1], full[2]);
        check (full[0] > -4.0 && full[0] < 3.0,
               "0 dBFS 1 kHz sine reads a sane momentary LUFS");

        // ---- Amplitude halving drops the reading by exactly 6.02 dB ----
        const auto half = runMeter (0.5, nBlocks);
        const double drop = full[0] - half[0];
        std::printf ("  -6 dB amplitude : drop %.3f dB (expect 6.021)\n", drop);
        check (std::abs (drop - 6.0206) < 0.15,
               "meter is linear: halving amplitude drops 6.02 dB");

        // ---- Peak hold matches the sine's true peak ----
        check (std::abs (full[2]) < 0.5,
               "peak readout matches a 0 dBFS sine");
    }

    void testParameterExport (juce::AudioPluginInstance& inst)
    {
        section ("Parameter export");

        std::printf ("  %d parameters visible to the host:\n",
                     (int) inst.getParameters().size());

        for (auto* p : inst.getParameters())
            std::printf ("    %-24s id %s\n",
                         p->getName (256).toRawUTF8(), paramIdOf (p).toRawUTF8());

        const juce::StringArray expected
            { "Threshold", "Ratio", "Attack", "Release", "Detection", "Trigger",
              "Filter On", "SC HPF", "SC LPF", "Mix", "Output",
              "Front Cut", "Bypass", "Polarity",
              "Scope Grid", "Scope Amp Scale", "Scope Window", "Scope Zoom",
              "Scope Stack", "Scope Sync", "Matrix FX" };

        for (const auto& name : expected)
            check (findParam (inst, name) != nullptr, name + " is exposed to the host");
    }
}

//==============================================================================
int main (int argc, char* argv[])
{
    // The thread that first touches the MessageManager becomes the message
    // thread; everything below runs synchronously on it, so no dispatch
    // loop is needed.
    juce::MessageManager::getInstance();

    juce::String pluginPath = argc > 1
        ? juce::String::fromUTF8 (argv[1])
        : juce::String ("build\\IAMDeaf_artefacts\\Release\\VST3\\I Am Deaf.vst3");

    juce::String errorMessage;
    auto plugin = loadPlugin (pluginPath, errorMessage);

    if (plugin == nullptr)
    {
        std::printf ("ERROR: could not load '%s': %s\n",
                     pluginPath.toRawUTF8(), errorMessage.toRawUTF8());
        return 2;
    }

    std::printf ("Loaded '%s' from %s\n",
                 plugin->getPluginDescription().name.toRawUTF8(), pluginPath.toRawUTF8());

    testParameterExport (*plugin);
    testInternalTrigger (*plugin);
    testBelowThreshold (*plugin);
    testSidechainBus (*plugin);
    testBypass (*plugin);
    testOutputTrim (*plugin);
    testSidechainFilter (*plugin);
    testEngineIdentity (*plugin);
    testTailCut (*plugin);
    testNullAndPolarity (*plugin);
    testLoudnessMeter ();

    std::printf ("\n%d / %d checks passed\n", checks - failures, checks);
    return failures == 0 ? 0 : 1;
}
