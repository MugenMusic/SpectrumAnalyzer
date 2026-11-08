#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include "LoudnessMeter.h"
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

// Simple second-order filter (used for the scope low-pass)
struct Biquad
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;

    double process (double x) noexcept
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }

    void reset() noexcept { z1 = 0.0; z2 = 0.0; }
};

// Second-order low-pass filter (RBJ cookbook)
inline void designLowpassBiquad (Biquad& bq, double fs, double fc, double q)
{
    const double w0 = 2.0 * juce::MathConstants<double>::pi * fc / fs;
    const double cosw = std::cos (w0);
    const double alpha = std::sin (w0) / (2.0 * q);
    const double a0 = 1.0 + alpha;

    bq.b0 = (1.0 - cosw) * 0.5 / a0;
    bq.b1 = (1.0 - cosw) / a0;
    bq.b2 = bq.b0;
    bq.a1 = -2.0 * cosw / a0;
    bq.a2 = (1.0 - alpha) / a0;
    bq.reset();
}

// Transport information from the DAW (tempo, position), sampled at the start of each audio block
struct HostInfo
{
    bool valid = false;           // the host gave us a musical position
    bool playing = false;
    double ppqStart = 0.0;        // position in quarter notes at the start of the block
    double bpm = 120.0;
    int sigNum = 4;
    int sigDen = 4;
    int64_t absStart = 0;         // absolute sample count at the start of the block
};

// Audio part: receives the sound (and the sidechain), keeps the latest samples, measures the
// stereo correlation and lets the sound pass untouched.
class ParallaxProcessor : public juce::AudioProcessor
{
public:
    static constexpr int maxFftOrder = 14;                 // largest analysis: 2^14 = 16384 samples
    static constexpr int maxFftSize  = 1 << maxFftOrder;
    static constexpr int scopeRingSize = 1 << 21;          // scope history: real samples, about 43 s at 48 kHz

    // scope filter: 0 = off (the real signal), then low-pass cut-off frequencies (applied without delay)
    static constexpr int numScopeFilters = 6;
    static constexpr float scopeCutoffs[numScopeFilters] = { 0.0f, 100.0f, 150.0f, 200.0f, 300.0f, 500.0f };

    ParallaxProcessor();
    ~ParallaxProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "Mugen Parallax"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    // Saves/loads the visual settings with the DAW project
    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    // all the settings as XML (used by the project state and by the presets) and the way back.
    // includeVisibility: also the on/off state of the sections (a preset leaves the sections as they are)
    juce::XmlElement createSettingsXml() const;
    void applySettingsXml (const juce::XmlElement& xml, bool includeVisibility);

    // Copies `count` samples of a channel (0 = left, 1 = right), oldest first, ending `offset`
    // samples before the most recent one (count + offset must not exceed maxFftSize)
    void copyLatestSamples (float* destination, int channel, int count, int offset = 0) const;
    double getCurrentSampleRate() const { return currentSampleRate.load(); }

    // Scope: the real samples (no filter). channel 0 = input mono sum, 1 = sidechain, 2 = left, 3 = right;
    // k = absolute sample index
    float readScopeSample (int channel, int64_t k) const
    {
        if (k < 0)
            return 0.0f;

        const auto slot = (size_t) (k & (scopeRingSize - 1));

        switch (channel)
        {
            case 1:  return scopeRingSide[slot].load (std::memory_order_relaxed);
            case 2:  return scopeRingLeft[slot].load (std::memory_order_relaxed);
            case 3:  return scopeRingRight[slot].load (std::memory_order_relaxed);
            default: return 0.5f * (scopeRingLeft[slot].load (std::memory_order_relaxed)
                                    + scopeRingRight[slot].load (std::memory_order_relaxed));
        }
    }

    // Freeze: copies the whole scope history (left, right, sidechain) so it can be looked at while the sound goes on
    int64_t snapshotScope (std::vector<float>& left, std::vector<float>& right, std::vector<float>& side) const
    {
        const int64_t now = absWrite.load (std::memory_order_acquire);
        left.resize ((size_t) scopeRingSize);
        right.resize ((size_t) scopeRingSize);
        side.resize ((size_t) scopeRingSize);

        for (size_t i = 0; i < (size_t) scopeRingSize; ++i)
        {
            left[i]  = scopeRingLeft[i].load (std::memory_order_relaxed);
            right[i] = scopeRingRight[i].load (std::memory_order_relaxed);
            side[i]  = scopeRingSide[i].load (std::memory_order_relaxed);
        }

        return now;
    }

    int64_t getAbsoluteWritePosition() const { return absWrite.load (std::memory_order_acquire); }
    bool isSidechainActive() const { return sidechainActive.load(); }

    HostInfo getHostInfo() const
    {
        const juce::SpinLock::ScopedLockType lock (hostLock);
        return hostInfo;
    }

    // Loudness (LUFS, EBU R128): momentary, short-term, integrated, range, peak
    LoudnessMeter loudness;

    // Stereo correlation between left and right: -1 (opposite phase) ... 0 ... +1 (identical / mono)
    std::atomic<float> correlation { 1.0f };
    std::atomic<float> correlationFast { 1.0f };      // same, but only 30 ms of memory: the marker of the meter

    // The same, for three bands: 0 = low (below 150 Hz), 1 = mid, 2 = high (above 2.5 kHz)
    std::array<std::atomic<float>, 3> correlationBand { { { 1.0f }, { 1.0f }, { 1.0f } } };

    // Visual settings (changed in the interface, saved with the project)
    struct Settings
    {
        // what is shown
        std::atomic<bool>     showSpectrogram { true };
        std::atomic<bool>     showScope       { false };
        std::atomic<bool>     showPhase       { true };         // goniometer + correlation meter
        std::atomic<bool>     showAnalyzer    { true };         // spectrum analyzer (curve)
        std::atomic<bool>     showLoudness    { true };         // loudness meters (LUFS)

        // look
        std::atomic<int>      colourMap       { 0 };            // 0 magma, 1 inferno, 2 viridis, 3 plasma, 4 ice,
                                                                // 5 fire, 6 rainbow, 7 grayscale, 8 custom
        std::atomic<uint32_t> customColour    { 0xff35e0c2 };
        std::atomic<int>      background      { 1 };            // 0 graphite, 1 pure black, 2 midnight blue, 3 dark purple
        std::atomic<float>    lineThickness   { 1.6f };

        // spectrogram
        std::atomic<int>      floorStyle      { 1 };            // 0 = colour map, 1 = pure black where there is no sound
        std::atomic<int>      sharpness       { 2 };            // 0 = off, 1 = soft, 2 = medium, 3 = crisp
        std::atomic<int>      colourBoost     { 1 };            // 0 = natural, 1 = vivid, 2 = intense
        std::atomic<int>      fftSizeIndex    { 1 };            // 0..3 = 2048, 4096, 8192, 16384
        std::atomic<int>      speed           { 1 };            // scroll: 0 = slow, 1 = medium, 2 = fast
        std::atomic<int>      range           { 1 };            // 0 = 60 dB, 1 = 90 dB, 2 = 120 dB
        std::atomic<int>      tilt            { 1 };            // 0 = flat, 1 = 3 dB/oct, 2 = 4.5 dB/oct

        // spectrum analyzer (curve)
        std::atomic<int>      anaSmoothing    { 0 };            // 0 = off, 1 = 1/12 octave, 2 = 1/6 octave, 3 = 1/3 octave
        std::atomic<int>      anaPeak         { 1 };            // 0 = off, 1 = medium fall, 2 = hold for ever (double-click resets), 3 = fast fall, 4 = slow fall
        std::atomic<int>      anaFill         { 1 };            // 0 = line only, 1 = filled under the curve
        std::atomic<uint32_t> anaColour       { 0xff35e0c2 };

        // loudness meters
        std::atomic<int>      loudTarget      { 3 };            // 0 off, 1 -23, 2 -16, 3 -14, 4 -11, 5 -9 LUFS
        std::atomic<int>      loudRange       { 0 };            // 0 = -60...0, 1 = -45...-5, 2 = -36...-6
        std::atomic<int>      anaResolution   { 1 };            // analyzer FFT: 0 = 4096, 1 = 8192, 2 = 16384 samples
        std::atomic<int>      anaSource       { 3 };            // analyzer: 0 mid (L+R), 1 side (L-R), 2 both, 3 stereo (L and R)
        std::atomic<int>      anaSlope        { 0 };            // analyzer slope: 0 flat, 1 = 3 dB/oct, 2 = 4.5 dB/oct, 3 = 6 dB/oct
        std::atomic<int>      anaAverage      { 0 };            // analyzer long-term average: 0 off, 1 whole song, 2 last 30 s
        std::atomic<int>      editorWidth     { 0 };            // size of the window (0 = not saved yet)
        std::atomic<int>      editorHeight    { 0 };
        std::atomic<bool>     loudGraph       { false };        // loudness: graph of the last 10 minutes instead of the bars
        std::atomic<int>      spectroZoom     { 0 };            // 0 full, 1 bass, 2 sub, 3 mids, 4 highs
        std::atomic<int>      scopeTrigger    { 0 };            // 0 auto, 1 rising zero, 2 falling zero, 3 off
        std::atomic<int>      loudMode        { 0 };            // 0 LUFS, 1 RMS, 2 True Peak
        std::atomic<int>      loudScheme      { 0 };            // 0 classic, 1 neon, 2 sunset, 3 custom
        std::atomic<uint32_t> loudColourLow   { 0xff3aa0ff };   // custom: below the target
        std::atomic<uint32_t> loudColourTarget{ 0xff3ddc84 };   // custom: on the target
        std::atomic<uint32_t> loudColourOver  { 0xffff4d4d };   // custom: above the target

        // scope
        std::atomic<int>      scopeTime       { 10 };           // index in the scope time list (10 = 1/4 note)
        std::atomic<int>      scopeFilter     { 0 };            // index in scopeCutoffs (0 = off, the real signal)
        std::atomic<float>    scopeGainDb     { -3.0f };        // scope: display gain only (-36 ... +36 dB)
        std::atomic<int>      scopeChannel    { 2 };            // scope: 0 left, 1 right, 2 mono, 3 L/R in two lanes, 4 L/R in one lane
        std::atomic<int>      scopeTint       { 0 };            // scope: 1 = colour of the wave follows its frequency content
        std::atomic<float>    scopeGlow       { 0.0f };         // scope: phosphor-style glow, 0 ... 1
        std::atomic<int>      scopeAutoAlign  { 0 };            // scope: 1 = measure the delay of the kick and line it up with the beat
        std::atomic<int>      scopeDelta      { 0 };            // scope: 1 = draw input minus sidechain
        std::atomic<float>    scopeToneHz     { 55.0f };        // scope window by tone: frequency
        std::atomic<int>      scopeToneCycles { 1 };            // scope window by tone: 0 = x1, 1 = x2, 2 = x4 cycles
        std::atomic<int>      scopeClip       { 1 };            // scope: red clip indicators (0 = off)
        std::atomic<float>    scopeOffsetMs   { 0.0f };         // scope: shifts the picture in time (beat sync), -100 ... +100 ms
        std::atomic<uint32_t> scopeColour     { 0xff35e0c2 };   // scope: input (bass)
        std::atomic<uint32_t> scopeColourSide { 0xffff9a3c };   // scope: sidechain (kick)

        // goniometer and correlation meter
        std::atomic<int>      gonioStyle      { 2 };            // 0 = dots, 1 = lines, 2 = density (persistence glow)
        std::atomic<int>      gonioView       { 0 };            // 0 = Lissajous (L/R at 45 degrees), 1 = polar (half circle), 2 = polar level (shape)
        std::atomic<int>      gonioPersist    { 1 };            // 0 short, 1 medium, 2 long trail
        std::atomic<int>      gonioScheme     { 0 };            // 0 classic, 1 neon, 2 sunset, 3 mono, 4 custom
        std::atomic<int>      anaScheme       { 0 };
        std::atomic<int>      scopeScheme     { 4 };
        std::atomic<int>      gonioGain       { 4 };            // 0..3 = 0, +6, +12, +18 dB
        std::atomic<uint32_t> gonioColour     { 0xff3aa0ff };
        std::atomic<int>      corrSpeed       { 1 };            // 0 = fast, 1 = medium, 2 = slow
        std::atomic<int>      corrScheme      { 0 };            // 0 classic, 1 neon, 2 sunset, 3 custom
        std::atomic<uint32_t> corrColourNeg   { 0xffff4fb8 };   // custom: colour at -1 (opposite phase)
        std::atomic<uint32_t> corrColourPos   { 0xff35e0c2 };   // custom: colour at +1 (mono)

        // signature
        std::atomic<int>      signatureStyle      { 0 };        // 0 = logo + wordmark, 1 = wordmark, 2 = classic text
        std::atomic<int>      signatureColourMode { 0 };        // 0 = follow colour map, 1 = white, 2 = solid
        std::atomic<uint32_t> signatureColour     { 0xff35e0c2 };
    } settings;

private:
    std::array<std::atomic<float>, maxFftSize> ringL;
    std::array<std::atomic<float>, maxFftSize> ringR;
    std::array<std::atomic<float>, scopeRingSize> scopeRingLeft;
    std::array<std::atomic<float>, scopeRingSize> scopeRingRight;
    std::array<std::atomic<float>, scopeRingSize> scopeRingSide;

    std::atomic<int64_t> absWrite { 0 };                    // samples written so far
    std::atomic<double> currentSampleRate { 44100.0 };
    std::vector<float> cleanLeft, cleanRight;      // copies without NaN (see processBlock)
    std::atomic<bool> sidechainActive { false };

    mutable juce::SpinLock hostLock;
    HostInfo hostInfo;

    // correlation (audio thread only): running averages of L*L, R*R and L*R
    double corrLL = 0.0, corrRR = 0.0, corrLR = 0.0;
    double fastLL = 0.0, fastRR = 0.0, fastLR = 0.0;

    // per band (audio thread only): two one-pole low-pass stages per channel and per crossover
    double lowPassA[2][2] = {}, lowPassB[2][2] = {};
    double bandLL[3] = {}, bandRR[3] = {}, bandLR[3] = {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ParallaxProcessor)
};
