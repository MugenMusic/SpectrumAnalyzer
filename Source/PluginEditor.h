#pragma once
#include "PluginProcessor.h"
#include <juce_dsp/juce_dsp.h>
#include <array>
#include <functional>
#include <memory>
#include <vector>

// Row of colour circles: click one to pick a colour. Colours that are not allowed are crossed out.
class SwatchRow : public juce::Component, public juce::SettableTooltipClient
{
public:
    static const std::vector<juce::Colour>& palette()
    {
        static const std::vector<juce::Colour> colours = {
            juce::Colour (0xff35e0c2), juce::Colour (0xff3aa0ff), juce::Colour (0xff8a5cff),
            juce::Colour (0xffff4fb8), juce::Colour (0xffff4d4d), juce::Colour (0xffff9a3c),
            juce::Colour (0xffffd84a), juce::Colour (0xff7be04a), juce::Colour (0xffffffff),
            juce::Colour (0xff9aa5b1) };
        return colours;
    }

    std::function<void (juce::Colour)> onPick;

    void setSelectedFromColour (juce::Colour c)
    {
        selected = -1;
        for (size_t i = 0; i < palette().size(); ++i)
            if (palette()[i].getARGB() == c.getARGB())
                selected = (int) i;
        repaint();
    }

    void clearSelection()
    {
        selected = -1;
        repaint();
    }

    void setDisabledColours (std::vector<juce::Colour> colours)
    {
        disabled = std::move (colours);
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        for (size_t i = 0; i < palette().size(); ++i)
        {
            const auto r = swatchBounds ((int) i);
            const bool off = isDisabled ((int) i);

            g.setColour (palette()[i].withAlpha (off ? 0.25f : 1.0f));
            g.fillEllipse (r);

            if (off)
            {
                g.setColour (juce::Colours::white.withAlpha (0.6f));
                g.drawLine (r.getX() + 2.0f, r.getBottom() - 2.0f, r.getRight() - 2.0f, r.getY() + 2.0f, 1.2f);
            }

            if ((int) i == selected)
            {
                g.setColour (juce::Colours::white);
                g.drawEllipse (r.expanded (2.5f), 1.5f);
            }
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        for (size_t i = 0; i < palette().size(); ++i)
        {
            if (swatchBounds ((int) i).expanded (2.0f).contains (e.position))
            {
                if (isDisabled ((int) i))
                    return;

                selected = (int) i;
                if (onPick)
                    onPick (palette()[i]);
                repaint();
                return;
            }
        }
    }

private:
    bool isDisabled (int i) const
    {
        for (const auto& d : disabled)
            if (d.getARGB() == palette()[(size_t) i].getARGB())
                return true;
        return false;
    }

    juce::Rectangle<float> swatchBounds (int i) const
    {
        const float slot = (float) getWidth() / (float) palette().size();
        const float d = juce::jmin (slot - 5.0f, (float) getHeight() - 6.0f);
        return { (float) i * slot + (slot - d) * 0.5f, ((float) getHeight() - d) * 0.5f, d, d };
    }

    std::vector<juce::Colour> disabled;
    int selected = -1;
};

// Toggle button with a gear icon and the word "Settings"
class GearButton : public juce::Button
{
public:
    GearButton() : juce::Button ("Settings")
    {
        setClickingTogglesState (true);
    }

    void paintButton (juce::Graphics& g, bool isMouseOver, bool isButtonDown) override
    {
        const auto b = getLocalBounds().toFloat().reduced (0.5f);

        auto bg = getToggleState() ? juce::Colour (0xff3a4654) : juce::Colour (0xff262d36);
        if (isMouseOver) bg = bg.brighter (0.12f);
        if (isButtonDown) bg = bg.brighter (0.1f);

        g.setColour (bg);
        g.fillRoundedRectangle (b, 6.0f);
        g.setColour (juce::Colours::white.withAlpha (0.18f));
        g.drawRoundedRectangle (b, 6.0f, 1.0f);

        // gear icon: body + 8 teeth + hole
        const float r = 8.0f;
        const float cx = b.getX() + 12.0f + r;
        const float cy = b.getCentreY();

        g.setColour (juce::Colours::white.withAlpha (0.9f));
        g.fillEllipse (cx - r * 0.72f, cy - r * 0.72f, r * 1.44f, r * 1.44f);

        for (int i = 0; i < 8; ++i)
        {
            juce::Path tooth;
            tooth.addRectangle (-r * 0.2f, -r, r * 0.4f, r * 0.5f);
            g.fillPath (tooth, juce::AffineTransform::rotation ((float) i * juce::MathConstants<float>::pi / 4.0f)
                                   .translated (cx, cy));
        }

        g.setColour (bg);
        g.fillEllipse (cx - r * 0.3f, cy - r * 0.3f, r * 0.6f, r * 0.6f);

        // text
        g.setColour (juce::Colours::white.withAlpha (0.9f));
        g.setFont (13.0f);
        g.drawText ("Settings", getLocalBounds().withTrimmedLeft (40), juce::Justification::centredLeft);
    }
};

// Small round gear in the corner of a card: opens the settings of that card only
class CardGear : public juce::Button
{
public:
    CardGear() : juce::Button ("Card settings") {}

    void paintButton (juce::Graphics& g, bool isMouseOver, bool isButtonDown) override
    {
        const auto b = getLocalBounds().toFloat().reduced (1.0f);
        const bool on = getToggleState();

        auto bg = on ? juce::Colour (0xff3a4654) : juce::Colour (0xff12161b);
        if (isMouseOver) bg = bg.brighter (0.15f);
        if (isButtonDown) bg = bg.brighter (0.1f);

        g.setColour (bg.withAlpha (0.92f));
        g.fillEllipse (b);
        g.setColour (juce::Colours::white.withAlpha (on || isMouseOver ? 0.35f : 0.18f));
        g.drawEllipse (b, 1.0f);

        const float r = b.getWidth() * 0.30f;
        const float cx = b.getCentreX(), cy = b.getCentreY();

        g.setColour (juce::Colours::white.withAlpha (isMouseOver || on ? 0.95f : 0.7f));
        g.fillEllipse (cx - r * 0.72f, cy - r * 0.72f, r * 1.44f, r * 1.44f);

        for (int i = 0; i < 8; ++i)
        {
            juce::Path tooth;
            tooth.addRectangle (-r * 0.2f, -r, r * 0.4f, r * 0.5f);
            g.fillPath (tooth, juce::AffineTransform::rotation ((float) i * juce::MathConstants<float>::pi / 4.0f)
                                   .translated (cx, cy));
        }

        g.setColour (bg);
        g.fillEllipse (cx - r * 0.3f, cy - r * 0.3f, r * 0.6f, r * 0.6f);
    }
};

// Small rounded on/off button used in the header to show or hide a section
class PillToggle : public juce::Button
{
public:
    explicit PillToggle (const juce::String& text) : juce::Button (text)
    {
        setButtonText (text);
        setClickingTogglesState (true);
    }

    void paintButton (juce::Graphics& g, bool isMouseOver, bool) override
    {
        const auto b = getLocalBounds().toFloat().reduced (0.5f);
        const bool on = getToggleState();

        auto bg = on ? juce::Colour (0xff3a4654) : juce::Colour (0xff1b2128);
        if (isMouseOver)
            bg = bg.brighter (0.1f);

        g.setColour (bg);
        g.fillRoundedRectangle (b, b.getHeight() * 0.5f);
        g.setColour (juce::Colours::white.withAlpha (on ? 0.35f : 0.15f));
        g.drawRoundedRectangle (b, b.getHeight() * 0.5f, 1.0f);

        g.setColour (juce::Colours::white.withAlpha (on ? 0.95f : 0.5f));
        g.setFont (12.0f);
        g.drawText (getButtonText(), getLocalBounds(), juce::Justification::centred);
    }
};

// Visual part of Mugen Parallax: spectrogram, scope, goniometer + correlation meter and the settings panel.
class ParallaxEditor : public juce::AudioProcessorEditor,
                               private juce::Timer
{
public:
    explicit ParallaxEditor (ParallaxProcessor&);
    ~ParallaxEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    void mouseMove (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseUp (const juce::MouseEvent&) override;

private:
    static constexpr int maxFftSize = ParallaxProcessor::maxFftSize;
    static constexpr int maxBins = maxFftSize / 2;
    static constexpr int spectrogramCols = 1024;       // history kept (columns)
    static constexpr int spectrogramRows = 512;        // frequency resolution of the picture
    static constexpr int anaPoints = 720;              // points of the analyzer curve
    static constexpr int gonioSize = 560;              // goniometer picture (pixels)
    using Spectrum = std::array<float, maxBins>;
    static constexpr int scopeMaxPoints = 1 << 16;     // points kept for drawing the scope
    using ScopeBuffer = std::array<float, scopeMaxPoints>;

    void timerCallback() override;
    void rebuildFft (int newSize);
    void computeLevels (const float* samples);
    void addSpectrogramColumn();
    void rebuildColourLut();
    void repaintSpectrogramFromLevels();
    float displayValue (int col, int row, float displayMinDb) const;
    void updateScope();
    void updateAnalyzer();
    void updateGoniometer();
    float levelAt (const Spectrum& data, float f0, float f1, float binHz, float tiltDbPerOctave) const;
    juce::ColourGradient makeColourMapGradient (juce::Rectangle<float> area, float alpha) const;

    // layout (spectrogram, scope and the phase column share the window)
    juce::Rectangle<float> getContentBounds() const;
    juce::Rectangle<float> getMainArea() const;
    struct Rows { juce::Rectangle<float> analyzer, spectrogram, scope; };
    Rows computeRows() const;
    juce::Rectangle<float> getSpectrogramArea() const;
    juce::Rectangle<float> getPlotBounds() const;
    juce::Rectangle<float> getAnalyzerArea() const;
    juce::Rectangle<float> getAnalyzerBounds() const;
    juce::Rectangle<float> getLoudnessColumn() const;
    juce::Rectangle<float> getScopeBounds() const;
    juce::Rectangle<float> getPhaseColumn() const;
    juce::Rectangle<float> getGoniometerBounds() const;
    juce::Rectangle<float> getCorrelationBounds() const;

    void drawSignature (juce::Graphics& g);
    void drawSpectrogram (juce::Graphics& g);
    void getZoomRange (float& low, float& high) const;
    void getZoomSource (int& top, int& height) const;
    void drawAnalyzer (juce::Graphics& g);
    void drawLoudness (juce::Graphics& g);
    void drawScope (juce::Graphics& g, juce::Rectangle<float> area);
    void drawGoniometer (juce::Graphics& g, juce::Rectangle<float> area);
    void drawCorrelation (juce::Graphics& g, juce::Rectangle<float> area);

    juce::Colour corrColourFor (float correlationValue) const;
    juce::Colour loudColourFor (float level, float referenceOverride = 1000.0f) const;
    void updateLoudnessControls();
    void enforceScopeColours();
    void updatePanelVisibility();
    void openSection (int page);
    void closePanel();
    void updateGearButtons();
    void syncControlsFromSettings();
    void showPresetMenu();
    void applyPreset (const juce::XmlElement& xml);
    void askPresetName();
    static juce::File presetFolder();

    ParallaxProcessor& audioProcessor;

    // analysis (size changes with the "FFT size" setting)
    int fftSize = 4096;
    int numBins = 2048;
    std::unique_ptr<juce::dsp::FFT> fft;
    std::unique_ptr<juce::dsp::WindowingFunction<float>> window;

    std::array<float, maxFftSize * 2> fftData {};
    std::array<float, maxFftSize> bufL {};
    std::array<float, maxFftSize> bufR {};
    std::array<float, maxFftSize> bufMix {};

    // analyzer engine: its own FFT (zero padded x2, Hann), power averaged over time, calibrated so a full-scale sine reads 0 dB
    static constexpr int anaPad = 2;
    int anaN = 0;
    double anaFs = 0.0;
    std::unique_ptr<juce::dsp::FFT> anaFft;
    std::vector<float> anaWindowTable, anaFftData, anaPowerNow, anaPowerTmp, anaAlpha, anaDbBins;
    std::vector<float> anaPowerAvg[2];
    bool anaPrimed[2] = { false, false };
    void rebuildAnalyzerEngine (int n, double sampleRate);
    void analyzerPower (const float* samples, std::vector<float>& out);
    Spectrum levels {};                                  // dB per FFT bin, latest analysis

    // spectrogram: a picture used as a circular buffer of columns, plus the dB value of every pixel
    juce::Image spectrogramImage;
    std::vector<float> spectrogramLevels;
    int spectrogramWriteCol = 0;
    float columnAccumulator = 0.0f;
    std::array<juce::Colour, 256> colourLut;
    int lutMap = -1;
    juce::uint32 lutCustom = 0;
    int lutRange = -1;
    int lutFloor = -1;
    int lutSharp = -1;
    int lutBoost = -1;

    // scope: input (bass) and sidechain (kick)
    ScopeBuffer scopeData {}, scopeDataSide {}, scopeDataR {};
    int scopeCount = 0;
    int scopeFilled = 0;
    bool scopeSynced = false;
    bool scopeSideActive = false;
    juce::String scopeLabel;
    juce::String scopeFreeLabel;
    double scopeWindowSeconds = 0.1;
    double scopeViewStartSeconds = 0.0;
    int scopeModeShown = 2;
    float scopeZoomShown = 1.0f;
    float scopeZoom = 1.0f;            // 1 ... 64 (not saved)
    float scopeViewStart = 0.0f;       // where the zoomed part starts, 0 ... 1 of the window
    float panAnchorStart = 0.0f;
    int lastScopeTimeIdx = -1;

    // Freeze: a copy of the scope history, so the picture can be zoomed and re-timed while the sound goes on
    void setFrozen (bool shouldFreeze);
    std::vector<float> snapLeft, snapRight, snapSide;
    int64_t frozenAbs = 0;
    HostInfo frozenHost;
    bool snapValid = false;
    std::array<double, 10> lastFrozenSignature {};
    bool frozenSignatureValid = false;

    // colour by frequency: one colour per column of the picture (red = bass ... violet = highs)
    static constexpr int scopeTintCols = 240;
    std::array<juce::uint32, scopeTintCols> scopeTintA {}, scopeTintB {};
    bool scopeTintValid = false;
    int tintTick = 0;

    std::unique_ptr<juce::FileChooser> imageChooser;
    void saveScopeImage();

    // mini control bar inside the scope card
    juce::TextButton barLeft { "L" }, barRight { "R" }, barMono { "M" }, barStereo { "L/R" }, barDelta { "Delta" };
    juce::ComboBox barWindowBox;
    juce::Slider barGainSlider;
    float scopeBarHeight = 0.0f;
    void updateScopeBar();
    void syncScopeBar();
    juce::Rectangle<float> getScopePlotBounds() const;

    // tone window (free-run set by a frequency or a note)
    juce::Slider scopeToneSlider;
    juce::ComboBox scopeToneCyclesBox;
    bool lastToneSelected = false;
    bool toneSelected() const;

    // measuring with the mouse: drag on the scope
    bool measuring = false, measureActive = false;
    juce::Point<float> measureStart, measureEnd;
    std::array<juce::Rectangle<float>, 2> scopeLanes {};
    int scopeLaneCount = 1;
    float scopeGainLinearShown = 1.0f;
    bool scopeDeltaShown = false;
    bool exportingScope = false;

    std::unique_ptr<juce::FileChooser> settingsChooser;
    void exportSettings();
    void importSettings();

    bool offsetLocked = false;
    float autoOffsetMs = 0.0f;               // measured: fraction of a beat the kick is late (negative = the picture moves left)
    double autoBeatShift = 0.0;              // whole beats: the first kick after play becomes the start of the picture
    bool autoOffsetValid = false;
    bool autoPending = false;                // waiting for the first kick after play
    bool autoPlayingPrev = false;
    double autoLastPpq = 0.0;
    int64_t autoLastAbs = 0;
    int64_t autoScanStart = 0, autoDeadline = 0;
    int autoCounter = 0;
    int autoSourceRing (int64_t nowAbs, double fs, bool sideActive) const;
    bool findFirstKick (int64_t nowAbs, double nowPpq, double samplesPerQuarter, double fs, bool sideActive, double quarters, double bpm);
    void estimateKickDelay (int64_t nowAbs, double nowPpq, double samplesPerQuarter, double fs, bool sideActive, double bpm);
    juce::uint32 lastOffsetChange = 0;
    void applyOffsetLock();
    bool scopeLimited = false;

    // spectrum analyzer: smoothed curve and peak line (dB per point, log-spaced frequencies)
    std::array<float, anaPoints> anaSmoothDb {}, anaPeakDb {};
    std::array<int, anaPoints> anaHold {};
    std::array<float, anaPoints> anaRefDb {};             // saved reference curve
    bool anaRefOn = false;
    std::array<double, anaPoints> anaAvgPower {};         // long-term average (power, one value per point)
    std::array<float, anaPoints> anaAvgDb {};
    double anaAvgCount = 0.0;
    int anaAvgModeShown = -1, anaSlopeShown = -1, anaSourceShown = -1, anaResolutionShown = -1;
    std::array<float, anaPoints> anaSideDb {};            // second curve when mid and side are shown together
    juce::String anaReadout1, anaReadout2;
    float anaLastX = -1.0f;
    int anaTick = 0;

    // loudness display
    float shownMomentary = -120.0f, shownShort = -120.0f;
    float maxMomentary = -120.0f;
    int maxMomentaryHold = 0;
    int loudModeShown = -1;

    // goniometer and correlation
    juce::Image gonioImage;
    float corrShown = 1.0f;
    float gonioAutoGain = 1.0f;
    std::vector<float> gonioDensity;                       // how often the beam passed each pixel (fades away)
    static constexpr int polarBins = 90;                   // polar level: one bin per 2 degrees (left ... right)
    std::array<float, polarBins> polarShown {}, polarPeak {};
    float polarOffsetDb = 0.0f;
    int lastGonioView = -1, lastGonioStyle = -1;
    float gonioWidthShown = 0.0f, gonioBalanceDb = 0.0f, gonioBalanceAngle = 0.0f;
    bool gonioHasSignal = false;

    // colours of the analyzer, the scope and the goniometer: a scheme, or the custom colours
    juce::Colour analyzerColour() const;
    juce::Colour analyzerAccentColour() const;
    juce::Colour scopeInputColour() const;
    juce::Colour scopeSideColour() const;
    juce::Colour gonioMainColour() const;
    juce::Colour gonioAccentColour() const;
    float corrInstant = 1.0f;
    juce::Point<float> titleParallax, titleTarget;
    float corrMinHold = 1.0f;
    std::array<float, 3> bandShown { { 1.0f, 1.0f, 1.0f } };
    int corrMinFrames = 0;
    static constexpr int corrHistorySize = 300;           // 30 s at 10 values per second
    std::array<float, corrHistorySize> corrHistory {};
    int corrHistoryCount = 0;
    int corrHistoryTick = 0;

    // header: show / hide sections
    PillToggle spectrogramPill { juce::String ("Spectrogram") };
    PillToggle scopePill       { juce::String ("Scope") };
    PillToggle phasePill       { juce::String ("Phase") };
    PillToggle analyzerPill    { juce::String ("Analyzer") };
    PillToggle loudnessPill    { juce::String ("Loudness") };
    PillToggle freezePill      { juce::String ("Freeze") };
    bool frozen = false;                                 // spectrogram and scope stand still

    // settings panel
    juce::TooltipWindow tooltipWindow { this, 600 };
    GearButton settingsButton;
    juce::TextButton presetsButton { "Presets" };
    juce::TextButton tabLook, tabSpectro, tabScope, tabPhase, tabAnalyzer, tabLoudness;
    juce::TextButton resetLoudnessButton { "Reset" };
    juce::TextButton loudModeButtons[3];
    juce::TextButton loudGraphButton { "Graph" };
    int panelPage = 0;

    juce::ComboBox spectroZoomBox, scopeTriggerBox, anaSlopeBox, anaAverageBox, anaSourceBox, anaResolutionBox;
    juce::ComboBox colourMapBox, backgroundBox, signatureStyleBox, signatureColourBox,
                   floorBox, sharpnessBox, boostBox, fftBox, speedBox, rangeBox, tiltBox,
                   scopeTimeBox, scopeFilterBox, scopeClipBox, scopeChannelBox, scopeColourModeBox,
                   gonioStyleBox, gonioGainBox, gonioViewBox, gonioPersistBox, gonioSchemeBox, anaSchemeBox, scopeSchemeBox, corrSpeedBox, corrSchemeBox,
                   anaSmoothBox, anaPeakBox, anaFillBox, loudTargetBox, loudRangeBox, loudSchemeBox;
    SwatchRow swatchesCustom, swatchesSignature, swatchesScopeA, swatchesScopeB, swatchesGonio,
              swatchesCorrNeg, swatchesCorrPos, swatchesAna, swatchesLoudLow, swatchesLoudTarget, swatchesLoudOver;
    juce::Slider thicknessSlider, thicknessSliderB, scopeOffsetSlider, scopeGainSlider, scopeGlowSlider;
    CardGear gearAnalyzer, gearSpectro, gearScope, gearPhase, gearCorrelation, gearLoudness;
    juce::TextButton offsetLockButton { "Lock" }, autoAlignButton { "Auto" }, scopeSaveImageButton { "Save PNG..." };
    juce::TextButton anaRefSaveButton { "Save curve" }, anaRefClearButton { "Clear" }, anaAvgResetButton { "Restart average" };
    juce::Rectangle<int> panelBounds, scopeHintRect, colourMapPreviewRect;
    struct PanelLabel { juce::String text; juce::Rectangle<int> rect; int page; };
    std::vector<PanelLabel> panelLabels;

    // mouse position
    juce::Point<float> hoverPos;
    bool hoverActive = false;
    bool hoverAnalyzer = false;

    // readout text (updated a few times per second so it does not jitter)
    juce::String readoutLine1, readoutLine2;
    float lastReadoutX = -1.0f;
    int readoutTick = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ParallaxEditor)
};
