#include "PluginProcessor.h"
#include "PluginEditor.h"

ParallaxProcessor::ParallaxProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput  ("Input",     juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output",    juce::AudioChannelSet::stereo(), true)
                          .withInput  ("Sidechain", juce::AudioChannelSet::stereo(), false))
{
    for (auto& s : ringL)
        s.store (0.0f);
    for (auto& s : ringR)
        s.store (0.0f);
    for (auto& s : scopeRingLeft)
        s.store (0.0f);
    for (auto& s : scopeRingRight)
        s.store (0.0f);
    for (auto& s : scopeRingSide)
        s.store (0.0f);
}

void ParallaxProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate > 1000.0 ? sampleRate : 44100.0;
    cleanLeft.assign ((size_t) juce::jmax (samplesPerBlock, 8192), 0.0f);
    cleanRight.assign ((size_t) juce::jmax (samplesPerBlock, 8192), 0.0f);
    corrLL = corrRR = corrLR = 0.0;
    fastLL = fastRR = fastLR = 0.0;
    for (int c = 0; c < 2; ++c)
        for (int k = 0; k < 2; ++k)
            lowPassA[c][k] = lowPassB[c][k] = 0.0;
    for (int b = 0; b < 3; ++b)
        bandLL[b] = bandRR[b] = bandLR[b] = 0.0;
    loudness.prepare (sampleRate);
}

bool ParallaxProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto mainOut = layouts.getMainOutputChannelSet();
    if (mainOut != juce::AudioChannelSet::mono() && mainOut != juce::AudioChannelSet::stereo())
        return false;

    if (mainOut != layouts.getMainInputChannelSet())
        return false;

    // the sidechain input may be off, mono or stereo
    const auto sidechain = layouts.getChannelSet (true, 1);
    return sidechain.isDisabled()
        || sidechain == juce::AudioChannelSet::mono()
        || sidechain == juce::AudioChannelSet::stereo();
}

void ParallaxProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    // main input (the sidechain, if any, sits in extra channels of the same buffer)
    auto mainBuffer = getBusBuffer (buffer, true, 0);
    const int numChannels = mainBuffer.getNumChannels();
    const int numSamples  = mainBuffer.getNumSamples();
    if (numChannels == 0 || numSamples == 0)
        return;

    const float* left  = mainBuffer.getReadPointer (0);
    const float* right = numChannels > 1 ? mainBuffer.getReadPointer (1) : left;

    // a few hosts and plugins send NaN or infinity now and then; one such sample would
    // freeze every running average for good, so a clean copy is used for that block
    {
        bool bad = false;

        for (int i = 0; i < numSamples && ! bad; ++i)
            bad = ! std::isfinite (left[i]) || ! std::isfinite (right[i]);

        if (bad && (size_t) numSamples <= cleanLeft.size())
        {
            for (int i = 0; i < numSamples; ++i)
            {
                cleanLeft[(size_t) i]  = std::isfinite (left[i])  ? left[i]  : 0.0f;
                cleanRight[(size_t) i] = std::isfinite (right[i]) ? right[i] : 0.0f;
            }

            left = cleanLeft.data();
            right = cleanRight.data();
        }
    }

    // sidechain input (for example the kick drum)
    const float* sideLeft = nullptr;
    const float* sideRight = nullptr;
    bool sidechainOn = false;

    if (getBusCount (true) > 1)
    {
        if (auto* sideBus = getBus (true, 1))
        {
            if (sideBus->isEnabled())
            {
                auto sideBuffer = getBusBuffer (buffer, true, 1);

                if (sideBuffer.getNumChannels() > 0)
                {
                    sideLeft  = sideBuffer.getReadPointer (0);
                    sideRight = sideBuffer.getNumChannels() > 1 ? sideBuffer.getReadPointer (1) : sideLeft;
                    sidechainOn = true;
                }
            }
        }
    }

    sidechainActive.store (sidechainOn);

    // tempo and position from the DAW (used to line the scope up with the beat)
    const int64_t absStart = absWrite.load (std::memory_order_relaxed);

    {
        HostInfo info;
        info.absStart = absStart;

        if (auto* host = getPlayHead())
        {
            if (auto position = host->getPosition())
            {
                if (auto ppq = position->getPpqPosition())
                {
                    info.valid = true;
                    info.ppqStart = *ppq;
                }

                if (auto bpm = position->getBpm())
                    info.bpm = *bpm;

                info.playing = position->getIsPlaying();

                if (auto signature = position->getTimeSignature())
                {
                    info.sigNum = signature->numerator;
                    info.sigDen = signature->denominator;
                }
            }
        }

        const juce::SpinLock::ScopedTryLockType lock (hostLock);
        if (lock.isLocked())
            hostInfo = info;
    }

    // correlation: running averages with a time constant chosen in the settings
    static const double correlationTimes[] = { 0.1, 0.5, 2.0 };
    const double tau = correlationTimes[juce::jlimit (0, 2, settings.corrSpeed.load())];
    const double alpha = 1.0 - std::exp (-1.0 / (tau * currentSampleRate.load()));
    const double alphaFast = 1.0 - std::exp (-1.0 / (0.030 * currentSampleRate.load()));

    // crossovers for the band correlation (150 Hz and 2.5 kHz)
    const double twoPi = 6.283185307179586;
    const double coefA = 1.0 - std::exp (-twoPi * 150.0 / currentSampleRate.load());
    const double coefB = 1.0 - std::exp (-twoPi * 2500.0 / currentSampleRate.load());

    // Keeps the latest samples in circular buffers. The sound is NOT changed.

    for (int i = 0; i < numSamples; ++i)
    {
        const int64_t a = absStart + i;

        ringL[(size_t) (a & (maxFftSize - 1))].store (left[i],  std::memory_order_relaxed);
        ringR[(size_t) (a & (maxFftSize - 1))].store (right[i], std::memory_order_relaxed);

        // correlation
        const double l = (double) left[i];
        const double r = (double) right[i];
        corrLL += alpha * (l * l - corrLL);
        corrRR += alpha * (r * r - corrRR);
        corrLR += alpha * (l * r - corrLR);
        fastLL += alphaFast * (l * l - fastLL);
        fastRR += alphaFast * (r * r - fastRR);
        fastLR += alphaFast * (l * r - fastLR);

        // the same for three bands: low, mid and high
        {
            double lowValue[2], midValue[2], highValue[2];
            const double input[2] = { l, r };

            for (int c = 0; c < 2; ++c)
            {
                lowPassA[c][0] += coefA * (input[c] - lowPassA[c][0]);
                lowPassA[c][1] += coefA * (lowPassA[c][0] - lowPassA[c][1]);
                lowPassB[c][0] += coefB * (input[c] - lowPassB[c][0]);
                lowPassB[c][1] += coefB * (lowPassB[c][0] - lowPassB[c][1]);

                lowValue[c]  = lowPassA[c][1];
                midValue[c]  = lowPassB[c][1] - lowPassA[c][1];
                highValue[c] = input[c] - lowPassB[c][1];
            }

            const double* bandL[3] = { &lowValue[0], &midValue[0], &highValue[0] };
            const double* bandR[3] = { &lowValue[1], &midValue[1], &highValue[1] };

            for (int b = 0; b < 3; ++b)
            {
                bandLL[b] += alpha * (*bandL[b] * *bandL[b] - bandLL[b]);
                bandRR[b] += alpha * (*bandR[b] * *bandR[b] - bandRR[b]);
                bandLR[b] += alpha * (*bandL[b] * *bandR[b] - bandLR[b]);
            }
        }

        // scope signals: the real samples (mono sum), no filter and no decimation
        const size_t slot = (size_t) (a & (scopeRingSize - 1));
        scopeRingLeft[slot].store ((float) l, std::memory_order_relaxed);
        scopeRingRight[slot].store ((float) r, std::memory_order_relaxed);
        scopeRingSide[slot].store (sidechainOn ? 0.5f * (sideLeft[i] + sideRight[i]) : 0.0f, std::memory_order_relaxed);
    }

    // loudness (LUFS): the main input only, mono counts as one channel
    {
        const float* loudnessChannels[2] = { left, right };
        loudness.process (loudnessChannels, numChannels > 1 ? 2 : 1, numSamples);
    }

    absWrite.store (absStart + numSamples, std::memory_order_release);

    const double denominator = std::sqrt (corrLL * corrRR);
    if (denominator > 1.0e-9)
        correlation.store ((float) juce::jlimit (-1.0, 1.0, corrLR / denominator), std::memory_order_relaxed);

    {
        const double fastDenominator = std::sqrt (fastLL * fastRR);
        if (fastDenominator > 1.0e-9)
            correlationFast.store ((float) juce::jlimit (-1.0, 1.0, fastLR / fastDenominator), std::memory_order_relaxed);
    }

    for (int b = 0; b < 3; ++b)
    {
        const double d = std::sqrt (bandLL[b] * bandRR[b]);

        if (d > 1.0e-10)
            correlationBand[(size_t) b].store ((float) juce::jlimit (-1.0, 1.0, bandLR[b] / d), std::memory_order_relaxed);
    }
}

void ParallaxProcessor::copyLatestSamples (float* destination, int channel, int count, int offset) const
{
    const auto& ring = (channel == 0) ? ringL : ringR;
    const int64_t end = absWrite.load (std::memory_order_acquire) - offset;

    for (int i = 0; i < count; ++i)
        destination[i] = ring[(size_t) ((end - count + i + (int64_t) maxFftSize * 4) & (maxFftSize - 1))]
                             .load (std::memory_order_relaxed);
}

juce::XmlElement ParallaxProcessor::createSettingsXml() const
{
    juce::XmlElement xml ("MugenParallaxSettings");
    xml.setAttribute ("showSpectrogram",      settings.showSpectrogram.load() ? 1 : 0);
    xml.setAttribute ("showScope",            settings.showScope.load() ? 1 : 0);
    xml.setAttribute ("showPhase",            settings.showPhase.load() ? 1 : 0);
    xml.setAttribute ("showAnalyzer",         settings.showAnalyzer.load() ? 1 : 0);
    xml.setAttribute ("showLoudness",         settings.showLoudness.load() ? 1 : 0);
    xml.setAttribute ("anaSmoothing",         settings.anaSmoothing.load());
    xml.setAttribute ("anaPeak",              settings.anaPeak.load());
    xml.setAttribute ("anaFill",              settings.anaFill.load());
    xml.setAttribute ("anaColour",            juce::Colour (settings.anaColour.load()).toString());
    xml.setAttribute ("loudTarget",           settings.loudTarget.load());
    xml.setAttribute ("loudRange",            settings.loudRange.load());
    xml.setAttribute ("loudMode",             settings.loudMode.load());
    xml.setAttribute ("anaSource",            settings.anaSource.load());
    xml.setAttribute ("anaResolution",        settings.anaResolution.load());
    xml.setAttribute ("anaSlope",             settings.anaSlope.load());
    xml.setAttribute ("anaAverage",           settings.anaAverage.load());
    xml.setAttribute ("loudGraph",            settings.loudGraph.load() ? 1 : 0);
    xml.setAttribute ("spectroZoom",          settings.spectroZoom.load());
    xml.setAttribute ("scopeTrigger",         settings.scopeTrigger.load());
    xml.setAttribute ("loudScheme",           settings.loudScheme.load());
    xml.setAttribute ("loudColourLow",        juce::Colour (settings.loudColourLow.load()).toString());
    xml.setAttribute ("loudColourTarget",     juce::Colour (settings.loudColourTarget.load()).toString());
    xml.setAttribute ("loudColourOver",       juce::Colour (settings.loudColourOver.load()).toString());
    xml.setAttribute ("colourMap",            settings.colourMap.load());
    xml.setAttribute ("customColour",         juce::Colour (settings.customColour.load()).toString());
    xml.setAttribute ("background",           settings.background.load());
    xml.setAttribute ("lineThickness",        (double) settings.lineThickness.load());
    xml.setAttribute ("floorStyle",           settings.floorStyle.load());
    xml.setAttribute ("sharpness",            settings.sharpness.load());
    xml.setAttribute ("colourBoost",          settings.colourBoost.load());
    xml.setAttribute ("fftSizeIndex",         settings.fftSizeIndex.load());
    xml.setAttribute ("speed",                settings.speed.load());
    xml.setAttribute ("range",                settings.range.load());
    xml.setAttribute ("tilt",                 settings.tilt.load());
    xml.setAttribute ("scopeTime",            settings.scopeTime.load());
    xml.setAttribute ("scopeFilter",          settings.scopeFilter.load());
    xml.setAttribute ("scopeOffsetMs",        (double) settings.scopeOffsetMs.load());
    xml.setAttribute ("scopeGainDb",          (double) settings.scopeGainDb.load());
    xml.setAttribute ("scopeClip",            settings.scopeClip.load());
    xml.setAttribute ("scopeChannel",         settings.scopeChannel.load());
    xml.setAttribute ("scopeTint",            settings.scopeTint.load());
    xml.setAttribute ("gonioView",            settings.gonioView.load());
    xml.setAttribute ("gonioPersist",         settings.gonioPersist.load());
    xml.setAttribute ("gonioScheme",          settings.gonioScheme.load());
    xml.setAttribute ("anaScheme",            settings.anaScheme.load());
    xml.setAttribute ("scopeScheme",          settings.scopeScheme.load());
    xml.setAttribute ("scopeDelta",           settings.scopeDelta.load());
    xml.setAttribute ("scopeAutoAlign",       settings.scopeAutoAlign.load());
    xml.setAttribute ("scopeToneHz",          (double) settings.scopeToneHz.load());
    xml.setAttribute ("scopeToneCycles",      settings.scopeToneCycles.load());
    xml.setAttribute ("scopeGlow",            (double) settings.scopeGlow.load());
    xml.setAttribute ("scopeColour",          juce::Colour (settings.scopeColour.load()).toString());
    xml.setAttribute ("scopeColourSide",      juce::Colour (settings.scopeColourSide.load()).toString());
    xml.setAttribute ("gonioStyle",           settings.gonioStyle.load());
    xml.setAttribute ("gonioGain",            settings.gonioGain.load());
    xml.setAttribute ("gonioColour",          juce::Colour (settings.gonioColour.load()).toString());
    xml.setAttribute ("corrSpeed",            settings.corrSpeed.load());
    xml.setAttribute ("corrScheme",           settings.corrScheme.load());
    xml.setAttribute ("corrColourNeg",        juce::Colour (settings.corrColourNeg.load()).toString());
    xml.setAttribute ("corrColourPos",        juce::Colour (settings.corrColourPos.load()).toString());
    xml.setAttribute ("signatureStyle",       settings.signatureStyle.load());
    xml.setAttribute ("signatureColourMode",  settings.signatureColourMode.load());
    xml.setAttribute ("signatureColour",      juce::Colour (settings.signatureColour.load()).toString());
    return xml;
}

void ParallaxProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto xml = createSettingsXml();
    xml.setAttribute ("editorWidth",  settings.editorWidth.load());
    xml.setAttribute ("editorHeight", settings.editorHeight.load());
    copyXmlToBinary (xml, destData);
}

void ParallaxProcessor::applySettingsXml (const juce::XmlElement& xml, bool includeVisibility)
{
    auto colourOf = [&] (const char* name, const char* fallback)
    {
        return juce::Colour::fromString (xml.getStringAttribute (name, fallback)).getARGB();
    };

    if (includeVisibility) settings.showSpectrogram     = xml.getIntAttribute ("showSpectrogram", 1) != 0;
    if (includeVisibility) settings.showScope           = xml.getIntAttribute ("showScope", 0) != 0;
    if (includeVisibility) settings.showPhase           = xml.getIntAttribute ("showPhase", 1) != 0;
    if (includeVisibility) settings.showAnalyzer        = xml.getIntAttribute ("showAnalyzer", 1) != 0;
    if (includeVisibility) settings.showLoudness        = xml.getIntAttribute ("showLoudness", 1) != 0;
    settings.anaSmoothing        = juce::jlimit (0, 3, xml.getIntAttribute ("anaSmoothing", 0));
    settings.anaPeak             = juce::jlimit (0, 4, xml.getIntAttribute ("anaPeak", 1));
    settings.anaFill             = xml.getIntAttribute ("anaFill", 1);
    settings.anaColour           = colourOf ("anaColour", "ff35e0c2");
    settings.loudTarget          = xml.getIntAttribute ("loudTarget", 3);
    settings.loudRange           = xml.getIntAttribute ("loudRange", 0);
    settings.loudMode            = juce::jlimit (0, 2, xml.getIntAttribute ("loudMode", 0));
    settings.anaSource           = juce::jlimit (0, 3, xml.getIntAttribute ("anaSource", 3));
    settings.anaResolution       = juce::jlimit (0, 2, xml.getIntAttribute ("anaResolution", 1));
    settings.anaSlope            = juce::jlimit (0, 3, xml.getIntAttribute ("anaSlope", 0));
    settings.anaAverage          = juce::jlimit (0, 2, xml.getIntAttribute ("anaAverage", 0));
    settings.loudGraph           = xml.getIntAttribute ("loudGraph", 0) != 0;
    settings.spectroZoom         = juce::jlimit (0, 4, xml.getIntAttribute ("spectroZoom", 0));
    settings.scopeTrigger        = juce::jlimit (0, 3, xml.getIntAttribute ("scopeTrigger", 0));
    settings.loudScheme          = juce::jlimit (0, 9, xml.getIntAttribute ("loudScheme", 0));
    settings.loudColourLow       = colourOf ("loudColourLow", "ff3aa0ff");
    settings.loudColourTarget    = colourOf ("loudColourTarget", "ff3ddc84");
    settings.loudColourOver      = colourOf ("loudColourOver", "ffff4d4d");
    settings.colourMap           = xml.getIntAttribute ("colourMap", 0);
    settings.customColour        = colourOf ("customColour", "ff35e0c2");
    settings.background          = xml.getIntAttribute ("background", 1);
    settings.lineThickness       = (float) xml.getDoubleAttribute ("lineThickness", 1.6);
    settings.floorStyle          = xml.getIntAttribute ("floorStyle", 1);
    settings.sharpness           = xml.getIntAttribute ("sharpness", 2);
    settings.colourBoost         = xml.getIntAttribute ("colourBoost", 1);
    settings.fftSizeIndex        = xml.getIntAttribute ("fftSizeIndex", 1);
    settings.speed               = xml.getIntAttribute ("speed", 1);
    settings.range               = xml.getIntAttribute ("range", 1);
    settings.tilt                = xml.getIntAttribute ("tilt", 1);
    settings.scopeTime           = xml.getIntAttribute ("scopeTime", 10);
    settings.scopeFilter         = xml.getIntAttribute ("scopeFilter", 0);
    settings.scopeOffsetMs       = (float) xml.getDoubleAttribute ("scopeOffsetMs", 0.0);
    settings.scopeGainDb         = (float) juce::jlimit (-36.0, 36.0, xml.getDoubleAttribute ("scopeGainDb", -3.0));
    settings.scopeClip           = xml.getIntAttribute ("scopeClip", 1) != 0 ? 1 : 0;
    settings.scopeChannel        = juce::jlimit (0, 4, xml.getIntAttribute ("scopeChannel", 2));
    settings.scopeTint           = xml.getIntAttribute ("scopeTint", 0) != 0 ? 1 : 0;
    settings.gonioView           = juce::jlimit (0, 2, xml.getIntAttribute ("gonioView", 0));
    settings.gonioPersist        = juce::jlimit (0, 2, xml.getIntAttribute ("gonioPersist", 1));
    settings.gonioScheme         = juce::jlimit (0, 9, xml.getIntAttribute ("gonioScheme", 0));
    settings.anaScheme           = juce::jlimit (0, 10, xml.getIntAttribute ("anaScheme", 0));
    settings.scopeScheme         = juce::jlimit (0, 9, xml.getIntAttribute ("scopeScheme", 0));
    settings.scopeDelta          = xml.getIntAttribute ("scopeDelta", 0) != 0 ? 1 : 0;
    settings.scopeAutoAlign      = xml.getIntAttribute ("scopeAutoAlign", 0) != 0 ? 1 : 0;
    settings.scopeToneHz         = (float) juce::jlimit (10.0, 10000.0, xml.getDoubleAttribute ("scopeToneHz", 55.0));
    settings.scopeToneCycles     = juce::jlimit (0, 2, xml.getIntAttribute ("scopeToneCycles", 1));
    settings.scopeGlow           = (float) juce::jlimit (0.0, 1.0, xml.getDoubleAttribute ("scopeGlow", 0.0));
    settings.scopeColour         = colourOf ("scopeColour", "ff35e0c2");
    settings.scopeColourSide     = colourOf ("scopeColourSide", "ffff9a3c");
    settings.gonioStyle          = juce::jlimit (0, 2, xml.getIntAttribute ("gonioStyle", 2));
    settings.gonioGain           = xml.getIntAttribute ("gonioGain", 4);
    settings.gonioColour         = colourOf ("gonioColour", "ff3aa0ff");
    settings.corrSpeed           = xml.getIntAttribute ("corrSpeed", 1);
    settings.corrScheme          = juce::jlimit (0, 9, xml.getIntAttribute ("corrScheme", 0));
    settings.corrColourNeg       = colourOf ("corrColourNeg", "ffff4fb8");
    settings.corrColourPos       = colourOf ("corrColourPos", "ff35e0c2");
    settings.signatureStyle      = xml.getIntAttribute ("signatureStyle", 0);
    settings.signatureColourMode = xml.getIntAttribute ("signatureColourMode", 0);
    settings.signatureColour     = colourOf ("signatureColour", "ff35e0c2");
}

void ParallaxProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
    {
        if (xml->hasTagName ("MugenParallaxSettings"))
        {
            applySettingsXml (*xml, true);
            settings.editorWidth  = xml->getIntAttribute ("editorWidth", 0);
            settings.editorHeight = xml->getIntAttribute ("editorHeight", 0);
        }
    }
}

juce::AudioProcessorEditor* ParallaxProcessor::createEditor()
{
    return new ParallaxEditor (*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new ParallaxProcessor();
}
