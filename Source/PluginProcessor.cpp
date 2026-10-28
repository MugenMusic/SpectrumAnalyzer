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
    for (auto& s : scopeRingMain)
        s.store (0.0f);
    for (auto& s : scopeRingSide)
        s.store (0.0f);
}

void ParallaxProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate;
    scopeDecimation = juce::jmax (1, (int) std::lround (sampleRate / 6000.0));   // scope runs at about 6 kHz
    appliedScopeFilter = -1;                                                      // redesign the scope filters

    for (int i = 0; i < 2; ++i)
    {
        scopeLpMain[i].reset();
        scopeLpSide[i].reset();
    }

    corrLL = corrRR = corrLR = 0.0;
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

    // scope filters: redesign when the setting changes
    const int wantedFilter = juce::jlimit (0, numScopeFilters - 1, settings.scopeFilter.load());
    if (wantedFilter != appliedScopeFilter)
    {
        const double fs = currentSampleRate.load();
        const double cutoff = juce::jmin ((double) scopeCutoffs[wantedFilter], 0.45 * fs);

        for (int i = 0; i < 2; ++i)
        {
            designLowpassBiquad (scopeLpMain[i], fs, cutoff, 0.70710678);
            designLowpassBiquad (scopeLpSide[i], fs, cutoff, 0.70710678);
        }

        appliedScopeFilter = wantedFilter;
    }

    // tempo and position from the DAW (used to line the scope up with the beat)
    const int64_t absStart = absWrite.load (std::memory_order_relaxed);

    {
        HostInfo info;
        info.absStart = absStart;

        if (auto* playHead = getPlayHead())
        {
            if (auto position = playHead->getPosition())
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

    // Keeps the latest samples in circular buffers. The sound is NOT changed.
    const int decimation = scopeDecimation.load();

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

        // scope signals: mono sum, low-passed
        const double inputMono = 0.5 * (l + r);
        const double inputFiltered = scopeLpMain[1].process (scopeLpMain[0].process (inputMono));

        double sideFiltered = 0.0;
        if (sidechainOn)
        {
            const double sideMono = 0.5 * ((double) sideLeft[i] + (double) sideRight[i]);
            sideFiltered = scopeLpSide[1].process (scopeLpSide[0].process (sideMono));
        }

        if ((a % decimation) == 0)
        {
            const size_t k = (size_t) ((a / decimation) & (scopeRingSize - 1));
            scopeRingMain[k].store ((float) inputFiltered, std::memory_order_relaxed);
            scopeRingSide[k].store ((float) sideFiltered,  std::memory_order_relaxed);
        }
    }

    absWrite.store (absStart + numSamples, std::memory_order_release);

    const double denominator = std::sqrt (corrLL * corrRR);
    if (denominator > 1.0e-9)
        correlation.store ((float) juce::jlimit (-1.0, 1.0, corrLR / denominator), std::memory_order_relaxed);
}

void ParallaxProcessor::copyLatestSamples (float* destination, int channel, int count, int offset) const
{
    const auto& ring = (channel == 0) ? ringL : ringR;
    const int64_t end = absWrite.load (std::memory_order_acquire) - offset;

    for (int i = 0; i < count; ++i)
        destination[i] = ring[(size_t) ((end - count + i + (int64_t) maxFftSize * 4) & (maxFftSize - 1))]
                             .load (std::memory_order_relaxed);
}

void ParallaxProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    juce::XmlElement xml ("MugenParallaxSettings");
    xml.setAttribute ("showSpectrogram",      settings.showSpectrogram.load() ? 1 : 0);
    xml.setAttribute ("showScope",            settings.showScope.load() ? 1 : 0);
    xml.setAttribute ("showPhase",            settings.showPhase.load() ? 1 : 0);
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
    xml.setAttribute ("scopeColour",          juce::Colour (settings.scopeColour.load()).toString());
    xml.setAttribute ("scopeColourSide",      juce::Colour (settings.scopeColourSide.load()).toString());
    xml.setAttribute ("gonioStyle",           settings.gonioStyle.load());
    xml.setAttribute ("gonioGain",            settings.gonioGain.load());
    xml.setAttribute ("gonioColour",          juce::Colour (settings.gonioColour.load()).toString());
    xml.setAttribute ("corrSpeed",            settings.corrSpeed.load());
    xml.setAttribute ("signatureStyle",       settings.signatureStyle.load());
    xml.setAttribute ("signatureColourMode",  settings.signatureColourMode.load());
    xml.setAttribute ("signatureColour",      juce::Colour (settings.signatureColour.load()).toString());
    copyXmlToBinary (xml, destData);
}

void ParallaxProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
    {
        if (xml->hasTagName ("MugenParallaxSettings"))
        {
            auto colourOf = [&] (const char* name, const char* fallback)
            {
                return juce::Colour::fromString (xml->getStringAttribute (name, fallback)).getARGB();
            };

            settings.showSpectrogram     = xml->getIntAttribute ("showSpectrogram", 1) != 0;
            settings.showScope           = xml->getIntAttribute ("showScope", 0) != 0;
            settings.showPhase           = xml->getIntAttribute ("showPhase", 1) != 0;
            settings.colourMap           = xml->getIntAttribute ("colourMap", 0);
            settings.customColour        = colourOf ("customColour", "ff35e0c2");
            settings.background          = xml->getIntAttribute ("background", 1);
            settings.lineThickness       = (float) xml->getDoubleAttribute ("lineThickness", 1.6);
            settings.floorStyle          = xml->getIntAttribute ("floorStyle", 1);
            settings.sharpness           = xml->getIntAttribute ("sharpness", 2);
            settings.colourBoost         = xml->getIntAttribute ("colourBoost", 1);
            settings.fftSizeIndex        = xml->getIntAttribute ("fftSizeIndex", 1);
            settings.speed               = xml->getIntAttribute ("speed", 1);
            settings.range               = xml->getIntAttribute ("range", 1);
            settings.tilt                = xml->getIntAttribute ("tilt", 1);
            settings.scopeTime           = xml->getIntAttribute ("scopeTime", 10);
            settings.scopeFilter         = xml->getIntAttribute ("scopeFilter", 2);
            settings.scopeColour         = colourOf ("scopeColour", "ff35e0c2");
            settings.scopeColourSide     = colourOf ("scopeColourSide", "ffff9a3c");
            settings.gonioStyle          = xml->getIntAttribute ("gonioStyle", 0);
            settings.gonioGain           = xml->getIntAttribute ("gonioGain", 0);
            settings.gonioColour         = colourOf ("gonioColour", "ff3aa0ff");
            settings.corrSpeed           = xml->getIntAttribute ("corrSpeed", 1);
            settings.signatureStyle      = xml->getIntAttribute ("signatureStyle", 0);
            settings.signatureColourMode = xml->getIntAttribute ("signatureColourMode", 0);
            settings.signatureColour     = colourOf ("signatureColour", "ff35e0c2");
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
