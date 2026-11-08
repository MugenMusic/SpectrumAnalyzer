#include "PluginEditor.h"
#include <algorithm>
#include <cmath>

namespace
{
    constexpr const char* pluginVersionText = "v0.9.23";

    constexpr float minFreq = 20.0f;
    constexpr float maxFreq = 20000.0f;
    constexpr float floorDb = -120.0f;   // lowest level the analysis keeps
    constexpr float maxDb   = 0.0f;

    constexpr float rangeTable[]         = { -60.0f, -90.0f, -120.0f };
    constexpr float tiltTable[]          = { 0.0f, 3.0f, 4.5f };       // dB per octave
    constexpr float anaSlopeTable[]      = { 0.0f, 3.0f, 4.5f, 6.0f };   // analyzer slope, dB per octave (pivot at 1 kHz)
    constexpr float zoomLow[]            = { 20.0f, 20.0f, 20.0f, 150.0f, 2000.0f };      // spectrogram zoom presets
    constexpr float zoomHigh[]           = { 20000.0f, 500.0f, 150.0f, 5000.0f, 20000.0f };
    constexpr float columnsPerFrame[]    = { 0.5f, 1.0f, 2.0f };       // spectrogram scroll: slow, medium, fast
    constexpr float gonioGainDb[]        = { 0.0f, 6.0f, 12.0f, 18.0f, 0.0f };      // the last one is "Auto"
    constexpr float boostGamma[]         = { 1.0f, 0.78f, 0.62f };          // < 1 lifts the quiet colours
    constexpr float boostSaturation[]    = { 1.0f, 1.30f, 1.55f };          // richer colours
    constexpr float sharpAmount[]        = { 0.0f, 0.25f, 0.45f, 0.70f };   // edge boost along the frequency axis
    constexpr float sharpContrast[]      = { 0.0f, 0.20f, 0.35f, 0.50f };   // gentle S-curve: deeper blacks, brighter peaks

    // scope window: a fixed time, or a note length that follows the tempo of the DAW
    // (quarters < 0 means "bars": -1 = one bar, -2 = two bars)
    struct ScopeOption { const char* label; double quarters; double milliseconds; };

    constexpr ScopeOption scopeOptions[] = {
        { "10 ms",  0.0, 10.0 },  { "20 ms", 0.0, 20.0 },  { "50 ms", 0.0, 50.0 },  { "100 ms", 0.0, 100.0 },
        { "1/32",   0.125, 0.0 }, { "1/16T", 1.0 / 6.0, 0.0 }, { "1/16", 0.25, 0.0 },
        { "1/8T",   1.0 / 3.0, 0.0 }, { "1/8", 0.5, 0.0 }, { "1/4T", 2.0 / 3.0, 0.0 },
        { "1/4",    1.0, 0.0 },   { "1/2", 2.0, 0.0 },     { "1 bar", -1.0, 0.0 }, { "2 bars", -2.0, 0.0 },
        // added later: they go at the end so saved projects keep pointing at the same window
        { "1/128",  0.03125, 0.0 }, { "1/64", 0.0625, 0.0 },
        { "1/16 dotted", 0.375, 0.0 }, { "1/8 dotted", 0.75, 0.0 }, { "1/4 dotted", 1.5, 0.0 },
        { "3 bars", -3.0, 0.0 }, { "4 bars", -4.0, 0.0 }, { "6 bars", -6.0, 0.0 },
        { "8 bars", -8.0, 0.0 }, { "12 bars", -12.0, 0.0 }, { "16 bars", -16.0, 0.0 },
        { "200 ms", 0.0, 200.0 }, { "500 ms", 0.0, 500.0 }, { "1 s", 0.0, 1000.0 }, { "2 s", 0.0, 2000.0 },
        { "Tone (Hz or note)", 0.0, 1.0 }       // the length comes from the tone settings
    };
    constexpr int numScopeOptions = 30;
    constexpr int toneOptionIndex = 29;
    constexpr int toneCycleCounts[] = { 1, 2, 4 };

    // order in the menu (numbers are positions in scopeOptions)
    constexpr int scopeMenuOrder[] = { 0, 1, 2, 3, 25, 26, 27, 28, 29, -1,
                                       14, 15, 4, 5, 6, 16, 7, 8, 17, 9, 10, 18, 11, 12, 13, 19, 20, 21, 22, 23, 24 };

    // name of the note closest to a frequency, with the difference in cents (A4 = 440 Hz)
    juce::String noteNameFor (double hz)
    {
        if (hz <= 0.0)
            return {};

        static const char* names[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        const double midi = 69.0 + 12.0 * std::log2 (hz / 440.0);
        const int n = (int) std::lround (midi);
        const int cents = (int) std::lround ((midi - (double) n) * 100.0);

        juce::String text = juce::String (names[((n % 12) + 12) % 12]) + juce::String ((int) std::floor ((double) n / 12.0) - 1);

        if (cents != 0)
            text << (cents > 0 ? " +" : " ") << cents << "c";

        return text;
    }

    // "55", "1.5k", "440 Hz", "A1", "C#2", "Db2" -> frequency in Hz (0 if it cannot be read)
    double parseFrequencyText (juce::String text)
    {
        text = text.trim().toLowerCase().replace ("hz", "").trim();

        if (text.isEmpty())
            return 0.0;

        const auto first = text[0];

        if (first >= 'a' && first <= 'g')
        {
            static const int semitones[7] = { 9, 11, 0, 2, 4, 5, 7 };      // a b c d e f g
            int semitone = semitones[first - 'a'];
            int pos = 1;

            if (pos < text.length() && text[pos] == '#')
            {
                ++semitone;
                ++pos;
            }
            else if (pos + 1 < text.length() && text[pos] == 'b')
            {
                --semitone;
                ++pos;
            }

            if (pos < text.length() && (text[pos] == '-' || juce::CharacterFunctions::isDigit (text[pos])))
            {
                const int octave = text.substring (pos).getIntValue();
                const int midi = (octave + 1) * 12 + semitone;
                return 440.0 * std::pow (2.0, (double) (midi - 69) / 12.0);
            }
        }

        const bool kilo = text.endsWithChar ('k');
        const double value = text.getDoubleValue();
        return kilo ? value * 1000.0 : value;
    }

    // colour schemes (Classic, Neon, Sunset, Mono): [scheme][tool: analyzer, scope, goniometer][main, second colour]
    constexpr int numSchemes = 10;
    constexpr juce::uint32 schemeTable[10][3][2] =
    {
        { { 0xff35e0c2, 0xff35e0c2 }, { 0xff35e0c2, 0xffff9a3c }, { 0xff3aa0ff, 0xff35e0c2 } },     // classic
        { { 0xff3ad0ff, 0xffff4fb8 }, { 0xff3ad0ff, 0xffff4fb8 }, { 0xff3ad0ff, 0xffff4fb8 } },     // neon
        { { 0xffff9a3c, 0xff8a5cff }, { 0xffff9a3c, 0xff8a5cff }, { 0xffff9a3c, 0xff8a5cff } },     // sunset
        { { 0xffe8e8e8, 0xff8a8a8a }, { 0xffe8e8e8, 0xff8a8a8a }, { 0xffffffff, 0xff8a8a8a } },     // mono
        { { 0xff35e0c2, 0xffff9a3c }, { 0xff35e0c2, 0xffff9a3c }, { 0xff35e0c2, 0xffff9a3c } },     // aurora (green - orange)
        { { 0xffff5a3c, 0xffffd23c }, { 0xffff5a3c, 0xffffd23c }, { 0xffff5a3c, 0xffffd23c } },     // ember (red - yellow)
        { { 0xff3a7bff, 0xff7fe8ff }, { 0xff3a7bff, 0xff7fe8ff }, { 0xff3a7bff, 0xff7fe8ff } },     // ocean (blue - ice)
        { { 0xff8a5cff, 0xffff4fd8 }, { 0xff8a5cff, 0xffff4fd8 }, { 0xff8a5cff, 0xffff4fd8 } },     // orchid (violet - magenta)
        { { 0xff39ff14, 0xfff5ff1f }, { 0xff39ff14, 0xfff5ff1f }, { 0xff39ff14, 0xfff5ff1f } },     // toxic (neon green - neon yellow)
        { { 0xffbf00ff, 0xffff6a00 }, { 0xffbf00ff, 0xffff6a00 }, { 0xffbf00ff, 0xffff6a00 } }      // voltage (neon purple - neon orange)
    };

    constexpr float phaseColumnWidth = 270.0f;
    constexpr float loudnessColumnWidth = 250.0f;

    constexpr float anaSmoothOct[]       = { 0.0f, 1.0f / 12.0f, 1.0f / 6.0f, 1.0f / 3.0f };   // analyzer smoothing (octaves)
    constexpr int   anaResolutionSize[]  = { 4096, 8192, 16384 };                              // analyzer FFT sizes
    constexpr float loudTargets[]        = { 0.0f, -23.0f, -16.0f, -14.0f, -11.0f, -9.0f };  // index 0 = off
    constexpr float loudRangeBottom[]    = { -60.0f, -45.0f, -36.0f };
    constexpr float loudRangeTop[]       = { 0.0f, -5.0f, -6.0f };

    // places inside the loudness column (used for drawing and for the Reset button)
    struct LoudLayout
    {
        juce::Rectangle<float> header, numberLabel, number, delta, bars, stats;
        juce::Rectangle<int> resetButton;
        juce::Rectangle<int> modeButtons[4];
    };

    LoudLayout makeLoudLayout (juce::Rectangle<float> column)
    {
        LoudLayout l;
        auto inner = column.reduced (14.0f, 12.0f);

        l.header = inner.removeFromTop (14.0f);
        inner.removeFromTop (6.0f);

        {
            auto row = inner.removeFromTop (22.0f).toNearestInt();
            const int w = (row.getWidth() - 12) / 4;
            for (int i = 0; i < 4; ++i)
            {
                l.modeButtons[i] = row.removeFromLeft (w);
                row.removeFromLeft (4);
            }
        }

        inner.removeFromTop (8.0f);
        l.numberLabel = inner.removeFromTop (12.0f);
        l.number = inner.removeFromTop (40.0f);
        l.delta = inner.removeFromTop (16.0f);
        inner.removeFromTop (10.0f);

        l.resetButton = inner.removeFromBottom (24.0f).toNearestInt();
        inner.removeFromBottom (8.0f);
        l.stats = inner.removeFromBottom (66.0f);
        inner.removeFromBottom (8.0f);
        l.bars = inner;
        return l;
    }

    // look of the whole window: window colour, panel colour, edge colour of the cards and its strength
    struct UiTheme { juce::uint32 window, card, edge, panel; float edgeAlpha; };

    constexpr int numThemes = 8;
    constexpr UiTheme uiThemes[numThemes] =
    {
        { 0xff101418, 0xff000000, 0xffffffff, 0xf01a2027, 0.10f },    // graphite
        { 0xff000000, 0xff000000, 0xffffffff, 0xf01a2027, 0.10f },    // pure black
        { 0xff0b1226, 0xff000000, 0xffffffff, 0xf01a2027, 0.10f },    // midnight blue
        { 0xff170f26, 0xff000000, 0xffffffff, 0xf01a2027, 0.10f },    // dark purple
        { 0xff000000, 0xff000000, 0xff39ff14, 0xf00a140a, 0.60f },    // noir green (neon edges)
        { 0xff000000, 0xff000000, 0xffff6a00, 0xf0170d05, 0.60f },    // noir orange
        { 0xff03000a, 0xff000000, 0xffbf00ff, 0xf0130620, 0.60f },    // noir purple
        { 0xff000000, 0xff000000, 0xfff5ff1f, 0xf0141407, 0.55f }     // noir yellow
    };

    UiTheme currentTheme = uiThemes[1];     // set at the start of every paint of the editor

    const juce::Colour gonioBackground (0xff000000);

    juce::String frequencyText (float f)
    {
        if (f >= 1000.0f) return juce::String (f / 1000.0f, 2) + " kHz";
        if (f >= 100.0f)  return juce::String ((int) std::lround (f)) + " Hz";
        return juce::String (f, 1) + " Hz";
    }

    // nearest musical note (A4 = 440 Hz)
    juce::String noteName (float freq)
    {
        static const char* names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        const double exact = 69.0 + 12.0 * std::log2 ((double) freq / 440.0);
        const int midi = (int) std::lround (exact);
        const int cents = (int) std::lround ((exact - (double) midi) * 100.0);
        const int index = ((midi % 12) + 12) % 12;
        const int octave = (int) std::floor ((double) midi / 12.0) - 1;
        return juce::String (names[index]) + juce::String (octave) + "  " + (cents >= 0 ? "+" : "") + juce::String (cents) + " c";
    }

    // ---- colour maps -------------------------------------------------------------------------
    struct MapStop { float pos; int r, g, b; };

    const MapStop magmaStops[] = { { 0.00f, 0, 0, 4 }, { 0.13f, 28, 16, 68 }, { 0.25f, 79, 18, 123 }, { 0.38f, 129, 37, 129 },
                                   { 0.50f, 181, 54, 122 }, { 0.63f, 229, 80, 100 }, { 0.75f, 251, 135, 97 },
                                   { 0.88f, 254, 194, 135 }, { 1.00f, 252, 253, 191 } };
    // iZotope Insight style: black, deep blue, violet, magenta, orange, yellow, white
    const MapStop insightStops[] = { { 0.00f, 0, 0, 0 }, { 0.10f, 6, 10, 48 }, { 0.25f, 22, 50, 170 }, { 0.40f, 92, 40, 190 },
                                     { 0.55f, 200, 36, 150 }, { 0.70f, 255, 96, 60 }, { 0.84f, 255, 190, 60 },
                                     { 0.94f, 255, 244, 140 }, { 1.00f, 255, 255, 255 } };
    const MapStop infernoStops[] = { { 0.00f, 0, 0, 4 }, { 0.13f, 31, 12, 72 }, { 0.25f, 85, 15, 109 }, { 0.38f, 136, 34, 106 },
                                     { 0.50f, 186, 54, 85 }, { 0.63f, 227, 89, 51 }, { 0.75f, 249, 140, 10 },
                                     { 0.88f, 249, 201, 50 }, { 1.00f, 252, 255, 164 } };
    const MapStop viridisStops[] = { { 0.00f, 68, 1, 84 }, { 0.13f, 72, 40, 120 }, { 0.25f, 62, 74, 137 }, { 0.38f, 49, 104, 142 },
                                     { 0.50f, 38, 130, 142 }, { 0.63f, 31, 158, 137 }, { 0.75f, 53, 183, 121 },
                                     { 0.88f, 109, 205, 89 }, { 1.00f, 253, 231, 37 } };
    const MapStop plasmaStops[] = { { 0.00f, 13, 8, 135 }, { 0.13f, 75, 3, 161 }, { 0.25f, 125, 3, 168 }, { 0.38f, 168, 34, 150 },
                                    { 0.50f, 203, 70, 121 }, { 0.63f, 229, 107, 93 }, { 0.75f, 248, 148, 65 },
                                    { 0.88f, 253, 195, 40 }, { 1.00f, 240, 249, 33 } };
    const MapStop iceStops[]     = { { 0.00f, 0, 0, 0 }, { 0.30f, 10, 30, 90 }, { 0.60f, 30, 140, 220 },
                                     { 0.85f, 130, 230, 250 }, { 1.00f, 255, 255, 255 } };
    const MapStop fireStops[]    = { { 0.00f, 0, 0, 0 }, { 0.25f, 120, 10, 0 }, { 0.50f, 230, 70, 0 },
                                     { 0.75f, 255, 170, 0 }, { 1.00f, 255, 255, 200 } };
    const MapStop rainbowStops[] = { { 0.00f, 0, 0, 60 }, { 0.20f, 0, 60, 255 }, { 0.40f, 0, 220, 255 }, { 0.55f, 60, 255, 80 },
                                     { 0.70f, 255, 240, 0 }, { 0.85f, 255, 60, 0 }, { 1.00f, 255, 255, 255 } };
    const MapStop grayStops[]    = { { 0.00f, 0, 0, 0 }, { 1.00f, 255, 255, 255 } };

    template <size_t N>
    juce::Colour colourFromStops (const MapStop (&stops)[N], float t)
    {
        t = juce::jlimit (stops[0].pos, stops[N - 1].pos, t);

        for (size_t i = 1; i < N; ++i)
        {
            if (t <= stops[i].pos)
            {
                const float u = (t - stops[i - 1].pos) / (stops[i].pos - stops[i - 1].pos);

                auto mix = [u] (int a, int b)
                {
                    return (juce::uint8) juce::jlimit (0, 255, (int) std::lround ((float) a + u * (float) (b - a)));
                };

                return juce::Colour (mix (stops[i - 1].r, stops[i].r),
                                     mix (stops[i - 1].g, stops[i].g),
                                     mix (stops[i - 1].b, stops[i].b));
            }
        }

        return juce::Colour ((juce::uint8) stops[N - 1].r, (juce::uint8) stops[N - 1].g, (juce::uint8) stops[N - 1].b);
    }

    // t = 0 (quiet) ... 1 (loud)
    juce::Colour colourMapSample (int map, juce::Colour custom, float t)
    {
        switch (map)
        {
            case 0: return colourFromStops (magmaStops, t);
            case 1: return colourFromStops (infernoStops, t);
            case 2: return colourFromStops (viridisStops, t);
            case 3: return colourFromStops (plasmaStops, t);
            case 4: return colourFromStops (iceStops, t);
            case 5: return colourFromStops (fireStops, t);
            case 6: return colourFromStops (rainbowStops, t);
            case 7: return colourFromStops (grayStops, t);
            case 9: return colourFromStops (insightStops, t);
            default: break;
        }

        // custom: black -> the chosen colour -> a light tint of it
        t = juce::jlimit (0.0f, 1.0f, t);
        if (t < 0.7f)
            return juce::Colours::black.interpolatedWith (custom, t / 0.7f);

        return custom.interpolatedWith (custom.interpolatedWith (juce::Colours::white, 0.75f), (t - 0.7f) / 0.3f);
    }

    // correlation: red (opposite phase) -> amber -> yellow -> green (in phase / mono)
    juce::Colour correlationColour (float c)
    {
        static const MapStop stops[] = { { -1.0f, 255, 59, 59 }, { -0.3f, 255, 90, 60 }, { 0.0f, 255, 170, 60 },
                                         { 0.3f, 255, 216, 74 }, { 0.6f, 150, 224, 74 }, { 1.0f, 61, 220, 132 } };
        return colourFromStops (stops, c);
    }

    // infinity sign ("mugen" means infinity in Japanese), centred on 0,0
    juce::Path makeInfinityPath (float width, float height)
    {
        juce::Path p;
        const int steps = 90;

        for (int i = 0; i <= steps; ++i)
        {
            const float t = juce::MathConstants<float>::twoPi * (float) i / (float) steps;
            const float denominator = 1.0f + std::sin (t) * std::sin (t);
            const float x = std::cos (t) / denominator;                          // -1 ... 1
            const float y = std::sin (t) * std::cos (t) / denominator;           // -0.3536 ... 0.3536

            const float px = x * width * 0.5f;
            const float py = y / 0.35355f * height * 0.5f;

            if (i == 0) p.startNewSubPath (px, py);
            else        p.lineTo (px, py);
        }

        p.closeSubPath();
        return p;
    }

    void drawCard (juce::Graphics& g, juce::Rectangle<float> area, float radius = 10.0f)
    {
        g.setColour (juce::Colour (currentTheme.card));            // pure black, like the spectrogram
        g.fillRoundedRectangle (area, radius);

        if (currentTheme.edgeAlpha > 0.3f)                          // neon themes: a soft glow around the edge
        {
            g.setColour (juce::Colour (currentTheme.edge).withAlpha (0.14f));
            g.drawRoundedRectangle (area.expanded (1.5f), radius + 1.5f, 3.0f);
        }

        g.setColour (juce::Colour (currentTheme.edge).withAlpha (currentTheme.edgeAlpha));
        g.drawRoundedRectangle (area, radius, 1.0f);
    }
}

ParallaxEditor::ParallaxEditor (ParallaxProcessor& p)
    : AudioProcessorEditor (&p),
      audioProcessor (p)
{
    auto& s = audioProcessor.settings;

    rebuildFft (2048 << juce::jlimit (0, 3, s.fftSizeIndex.load()));

    spectrogramImage = juce::Image (juce::Image::ARGB, spectrogramCols, spectrogramRows, true);
    spectrogramLevels.assign ((size_t) spectrogramCols * (size_t) spectrogramRows, floorDb);


    // header: show / hide sections
    analyzerPill.setToggleState (s.showAnalyzer.load(), juce::dontSendNotification);
    analyzerPill.onClick = [this]
    {
        audioProcessor.settings.showAnalyzer = analyzerPill.getToggleState();
        hoverAnalyzer = false;
        resized();
        repaint();
    };
    addAndMakeVisible (analyzerPill);

    loudnessPill.setToggleState (s.showLoudness.load(), juce::dontSendNotification);
    loudnessPill.onClick = [this]
    {
        audioProcessor.settings.showLoudness = loudnessPill.getToggleState();
        resized();
        repaint();
    };
    addAndMakeVisible (loudnessPill);

    resetLoudnessButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff262d36));
    resetLoudnessButton.setColour (juce::TextButton::textColourOffId, juce::Colours::white.withAlpha (0.85f));
    resetLoudnessButton.onClick = [this]
    {
        audioProcessor.loudness.requestReset();
        maxMomentary = -120.0f;
    };
    addChildComponent (resetLoudnessButton);

    {
        const char* names[] = { "LUFS", "RMS", "TP" };
        const int current = juce::jlimit (0, 2, s.loudMode.load());

        for (int i = 0; i < 3; ++i)
        {
            auto& b = loudModeButtons[i];
            b.setButtonText (names[i]);
            b.setClickingTogglesState (true);
            b.setRadioGroupId (4711);
            b.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff1b2129));
            b.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff3a4656));
            b.setColour (juce::TextButton::textColourOffId, juce::Colours::white.withAlpha (0.6f));
            b.setColour (juce::TextButton::textColourOnId, juce::Colours::white);
            b.setConnectedEdges (0);
            b.setToggleState (i == current, juce::dontSendNotification);
            b.onClick = [this, i]
            {
                if (loudModeButtons[i].getToggleState())
                {
                    audioProcessor.settings.loudMode = i;
                    maxMomentary = -120.0f;
                    repaint();
                }
            };
            addChildComponent (b);
        }
    }

    loudGraphButton.setClickingTogglesState (true);
    loudGraphButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff1b2129));
    loudGraphButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff3a4656));
    loudGraphButton.setColour (juce::TextButton::textColourOffId, juce::Colours::white.withAlpha (0.6f));
    loudGraphButton.setColour (juce::TextButton::textColourOnId, juce::Colours::white);
    loudGraphButton.setToggleState (s.loudGraph.load(), juce::dontSendNotification);
    loudGraphButton.onClick = [this] { audioProcessor.settings.loudGraph = loudGraphButton.getToggleState(); repaint(); };
    addChildComponent (loudGraphButton);

    updateLoudnessControls();

    spectrogramPill.setToggleState (s.showSpectrogram.load(), juce::dontSendNotification);
    spectrogramPill.onClick = [this]
    {
        audioProcessor.settings.showSpectrogram = spectrogramPill.getToggleState();
        hoverActive = false;
        resized();
        repaint();
    };
    addAndMakeVisible (spectrogramPill);

    scopePill.setToggleState (s.showScope.load(), juce::dontSendNotification);
    scopePill.onClick = [this] { audioProcessor.settings.showScope = scopePill.getToggleState(); resized(); repaint(); };
    addAndMakeVisible (scopePill);

    phasePill.setToggleState (s.showPhase.load(), juce::dontSendNotification);
    phasePill.onClick = [this] { audioProcessor.settings.showPhase = phasePill.getToggleState(); resized(); repaint(); };
    addAndMakeVisible (phasePill);

    freezePill.onClick = [this] { setFrozen (freezePill.getToggleState()); };

    spectroZoomBox.addItem ("Full  (20 Hz - 20 kHz)", 1);
    spectroZoomBox.addItem ("Bass  (20 - 500 Hz)", 2);
    spectroZoomBox.addItem ("Sub  (20 - 150 Hz)", 3);
    spectroZoomBox.addItem ("Mids  (150 Hz - 5 kHz)", 4);
    spectroZoomBox.addItem ("Highs  (2 - 20 kHz)", 5);
    spectroZoomBox.setSelectedId (juce::jlimit (0, 4, s.spectroZoom.load()) + 1, juce::dontSendNotification);
    spectroZoomBox.onChange = [this] { audioProcessor.settings.spectroZoom = spectroZoomBox.getSelectedId() - 1; hoverActive = false; repaint(); };
    addChildComponent (spectroZoomBox);

    scopeTriggerBox.addItem ("Auto (beat grid, else rising 0)", 1);
    scopeTriggerBox.addItem ("Rising zero crossing", 2);
    scopeTriggerBox.addItem ("Falling zero crossing", 3);
    scopeTriggerBox.addItem ("Off (always the latest sound)", 4);
    scopeTriggerBox.setSelectedId (juce::jlimit (0, 3, s.scopeTrigger.load()) + 1, juce::dontSendNotification);
    scopeTriggerBox.onChange = [this] { audioProcessor.settings.scopeTrigger = scopeTriggerBox.getSelectedId() - 1; };
    addChildComponent (scopeTriggerBox);
    addAndMakeVisible (freezePill);

    presetsButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff262d36));
    presetsButton.setColour (juce::TextButton::textColourOffId, juce::Colours::white.withAlpha (0.9f));
    presetsButton.onClick = [this] { showPresetMenu(); };
    addAndMakeVisible (presetsButton);

    // "Settings" button with gear icon
    settingsButton.setClickingTogglesState (false);
    settingsButton.onClick = [this] { openSection (0); };
    addAndMakeVisible (settingsButton);

    // tabs inside the settings panel
    tabLook.setButtonText ("Look");
    tabSpectro.setButtonText ("Spectro");
    tabScope.setButtonText ("Scope");
    tabPhase.setButtonText ("Phase");
    tabAnalyzer.setButtonText ("Analyzer");
    tabLoudness.setButtonText ("Loudness");

    for (auto* tab : { &tabLook, &tabSpectro, &tabScope, &tabPhase, &tabAnalyzer, &tabLoudness })
    {
        tab->setClickingTogglesState (true);
        tab->setRadioGroupId (101);
        tab->setColour (juce::TextButton::buttonColourId, juce::Colour (0xff262d36));
        tab->setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff4a5868));
        addChildComponent (*tab);
    }

    tabLook.setToggleState (true, juce::dontSendNotification);
    tabLook.onClick    = [this] { panelPage = 0; updatePanelVisibility(); };
    tabSpectro.onClick = [this] { panelPage = 1; updatePanelVisibility(); };
    tabScope.onClick   = [this] { panelPage = 2; updatePanelVisibility(); };
    tabPhase.onClick   = [this] { panelPage = 3; updatePanelVisibility(); };
    tabAnalyzer.onClick = [this] { panelPage = 4; updatePanelVisibility(); };
    tabLoudness.onClick = [this] { panelPage = 5; updatePanelVisibility(); };

    // ---- Look: colour map, custom colour, background, line thickness, signature
    const char* mapNames[] = { "Magma", "Inferno", "Viridis", "Plasma", "Ice", "Fire", "Rainbow", "Grayscale", "Custom color", "Insight (blue - magenta - gold)" };
    for (int i = 0; i < 10; ++i)
        colourMapBox.addItem (mapNames[i], i + 1);
    colourMapBox.setSelectedId (juce::jlimit (0, 9, s.colourMap.load()) + 1, juce::dontSendNotification);
    colourMapBox.onChange = [this] { audioProcessor.settings.colourMap = colourMapBox.getSelectedId() - 1; };
    addChildComponent (colourMapBox);

    swatchesCustom.setSelectedFromColour (juce::Colour (s.customColour.load()));
    swatchesCustom.onPick = [this] (juce::Colour c)
    {
        audioProcessor.settings.customColour = c.getARGB();
        colourMapBox.setSelectedId (9, juce::sendNotification);
    };
    addChildComponent (swatchesCustom);

    backgroundBox.addItem ("Graphite", 1);
    backgroundBox.addItem ("Pure black", 2);
    backgroundBox.addItem ("Midnight blue", 3);
    backgroundBox.addItem ("Dark purple", 4);
    backgroundBox.addItem ("Noir green (neon)", 5);
    backgroundBox.addItem ("Noir orange (neon)", 6);
    backgroundBox.addItem ("Noir purple (neon)", 7);
    backgroundBox.addItem ("Noir yellow (neon)", 8);
    backgroundBox.setSelectedId (juce::jlimit (0, numThemes - 1, s.background.load()) + 1, juce::dontSendNotification);
    backgroundBox.onChange = [this] { audioProcessor.settings.background = backgroundBox.getSelectedId() - 1; };
    addChildComponent (backgroundBox);

    thicknessSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    thicknessSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    thicknessSlider.setRange (0.5, 4.0, 0.1);
    thicknessSlider.setColour (juce::Slider::backgroundColourId, juce::Colours::white.withAlpha (0.25f));
    thicknessSlider.setColour (juce::Slider::trackColourId, juce::Colours::white.withAlpha (0.85f));
    thicknessSlider.setColour (juce::Slider::thumbColourId, juce::Colours::white);
    thicknessSlider.setValue ((double) s.lineThickness.load(), juce::dontSendNotification);
    thicknessSlider.onValueChange = [this]
    {
        audioProcessor.settings.lineThickness = (float) thicknessSlider.getValue();
        thicknessSliderB.setValue (thicknessSlider.getValue(), juce::dontSendNotification);
    };
    addChildComponent (thicknessSlider);

    // same setting, second copy on the Analyzer page
    thicknessSliderB.setSliderStyle (juce::Slider::LinearHorizontal);
    thicknessSliderB.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    thicknessSliderB.setRange (0.5, 4.0, 0.1);
    thicknessSliderB.setColour (juce::Slider::backgroundColourId, juce::Colours::white.withAlpha (0.25f));
    thicknessSliderB.setColour (juce::Slider::trackColourId, juce::Colours::white.withAlpha (0.85f));
    thicknessSliderB.setColour (juce::Slider::thumbColourId, juce::Colours::white);
    thicknessSliderB.setValue ((double) s.lineThickness.load(), juce::dontSendNotification);
    thicknessSliderB.onValueChange = [this]
    {
        audioProcessor.settings.lineThickness = (float) thicknessSliderB.getValue();
        thicknessSlider.setValue (thicknessSliderB.getValue(), juce::dontSendNotification);
    };
    addChildComponent (thicknessSliderB);

    // gears in the corner of every card
    {
        struct G { CardGear* gear; int page; };
        for (auto item : { G { &gearAnalyzer, 4 }, G { &gearSpectro, 1 }, G { &gearScope, 2 },
                           G { &gearPhase, 3 }, G { &gearCorrelation, 6 }, G { &gearLoudness, 5 } })
        {
            const int page = item.page;
            item.gear->onClick = [this, page] { openSection (page); };
            item.gear->setMouseCursor (juce::MouseCursor::PointingHandCursor);
            addChildComponent (*item.gear);
        }
    }

    signatureStyleBox.addItem ("Logo + wordmark", 1);
    signatureStyleBox.addItem ("Wordmark only", 2);
    signatureStyleBox.addItem ("Classic text", 3);
    signatureStyleBox.setSelectedId (juce::jlimit (0, 2, s.signatureStyle.load()) + 1, juce::dontSendNotification);
    signatureStyleBox.onChange = [this] { audioProcessor.settings.signatureStyle = signatureStyleBox.getSelectedId() - 1; };
    addChildComponent (signatureStyleBox);

    signatureColourBox.addItem ("Follow color map", 1);
    signatureColourBox.addItem ("White", 2);
    signatureColourBox.addItem ("Solid color", 3);
    signatureColourBox.setSelectedId (juce::jlimit (0, 2, s.signatureColourMode.load()) + 1, juce::dontSendNotification);
    signatureColourBox.onChange = [this] { audioProcessor.settings.signatureColourMode = signatureColourBox.getSelectedId() - 1; };
    addChildComponent (signatureColourBox);

    swatchesSignature.setSelectedFromColour (juce::Colour (s.signatureColour.load()));
    swatchesSignature.onPick = [this] (juce::Colour c)
    {
        audioProcessor.settings.signatureColour = c.getARGB();
        signatureColourBox.setSelectedId (3, juce::sendNotification);
    };
    addChildComponent (swatchesSignature);

    // ---- Spectrogram page
    floorBox.addItem ("Pure black", 1);
    floorBox.addItem ("Color map", 2);
    floorBox.setSelectedId (s.floorStyle.load() != 0 ? 1 : 2, juce::dontSendNotification);
    floorBox.onChange = [this] { audioProcessor.settings.floorStyle = (floorBox.getSelectedId() == 1) ? 1 : 0; };
    addChildComponent (floorBox);

    sharpnessBox.addItem ("Off", 1);
    sharpnessBox.addItem ("Soft", 2);
    sharpnessBox.addItem ("Medium", 3);
    sharpnessBox.addItem ("Crisp", 4);
    sharpnessBox.setSelectedId (juce::jlimit (0, 3, s.sharpness.load()) + 1, juce::dontSendNotification);
    sharpnessBox.onChange = [this] { audioProcessor.settings.sharpness = sharpnessBox.getSelectedId() - 1; };
    addChildComponent (sharpnessBox);

    boostBox.addItem ("Natural", 1);
    boostBox.addItem ("Vivid", 2);
    boostBox.addItem ("Intense", 3);
    boostBox.setSelectedId (juce::jlimit (0, 2, s.colourBoost.load()) + 1, juce::dontSendNotification);
    boostBox.onChange = [this] { audioProcessor.settings.colourBoost = boostBox.getSelectedId() - 1; };
    addChildComponent (boostBox);

    fftBox.addItem ("2048", 1);
    fftBox.addItem ("4096", 2);
    fftBox.addItem ("8192", 3);
    fftBox.addItem ("16384", 4);
    fftBox.setSelectedId (s.fftSizeIndex.load() + 1, juce::dontSendNotification);
    fftBox.onChange = [this] { audioProcessor.settings.fftSizeIndex = fftBox.getSelectedId() - 1; };
    addChildComponent (fftBox);

    speedBox.addItem ("Slow (long history)", 1);
    speedBox.addItem ("Medium", 2);
    speedBox.addItem ("Fast (short history)", 3);
    speedBox.setSelectedId (s.speed.load() + 1, juce::dontSendNotification);
    speedBox.onChange = [this] { audioProcessor.settings.speed = speedBox.getSelectedId() - 1; };
    addChildComponent (speedBox);

    rangeBox.addItem ("60 dB", 1);
    rangeBox.addItem ("90 dB", 2);
    rangeBox.addItem ("120 dB", 3);
    rangeBox.setSelectedId (s.range.load() + 1, juce::dontSendNotification);
    rangeBox.onChange = [this] { audioProcessor.settings.range = rangeBox.getSelectedId() - 1; };
    addChildComponent (rangeBox);

    tiltBox.addItem ("Flat (0 dB/oct)", 1);
    tiltBox.addItem ("3 dB/oct", 2);
    tiltBox.addItem ("4.5 dB/oct", 3);
    tiltBox.setSelectedId (s.tilt.load() + 1, juce::dontSendNotification);
    tiltBox.onChange = [this] { audioProcessor.settings.tilt = tiltBox.getSelectedId() - 1; };
    addChildComponent (tiltBox);

    // ---- Scope page: window (time or note length), filter, solid colours only
    for (const int i : scopeMenuOrder)
    {
        if (i < 0)
            scopeTimeBox.addSeparator();
        else
            scopeTimeBox.addItem (scopeOptions[i].label, i + 1);
    }
    scopeTimeBox.setSelectedId (juce::jlimit (0, numScopeOptions - 1, s.scopeTime.load()) + 1, juce::dontSendNotification);
    scopeTimeBox.onChange = [this] { audioProcessor.settings.scopeTime = scopeTimeBox.getSelectedId() - 1; };
    addChildComponent (scopeTimeBox);

    for (int i = 0; i < ParallaxProcessor::numScopeFilters; ++i)
        scopeFilterBox.addItem (i == 0 ? juce::String ("Off (real signal)")
                                       : "Low-pass " + juce::String ((int) ParallaxProcessor::scopeCutoffs[i]) + " Hz", i + 1);
    scopeFilterBox.setSelectedId (juce::jlimit (0, ParallaxProcessor::numScopeFilters - 1, s.scopeFilter.load()) + 1,
                                  juce::dontSendNotification);
    scopeFilterBox.onChange = [this] { audioProcessor.settings.scopeFilter = scopeFilterBox.getSelectedId() - 1; };
    addChildComponent (scopeFilterBox);

    scopeChannelBox.addItem ("Left", 1);
    scopeChannelBox.addItem ("Right", 2);
    scopeChannelBox.addItem ("Mono  (L + R) / 2", 3);
    scopeChannelBox.addItem ("L / R  in two lanes", 4);
    scopeChannelBox.addItem ("L / R  in one lane", 5);
    scopeChannelBox.setSelectedId (juce::jlimit (0, 4, s.scopeChannel.load()) + 1, juce::dontSendNotification);
    scopeChannelBox.onChange = [this] { audioProcessor.settings.scopeChannel = scopeChannelBox.getSelectedId() - 1; };
    addChildComponent (scopeChannelBox);

    autoAlignButton.setClickingTogglesState (true);
    autoAlignButton.setToggleState (s.scopeAutoAlign.load() != 0, juce::dontSendNotification);
    autoAlignButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff262d36));
    autoAlignButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff2f7d6b));
    autoAlignButton.onClick = [this]
    {
        audioProcessor.settings.scopeAutoAlign = autoAlignButton.getToggleState() ? 1 : 0;
        autoOffsetValid = false;
        autoOffsetMs = 0.0f;
        autoBeatShift = 0.0;
        autoPending = false;
        autoPlayingPrev = false;        // looks for the kick again as soon as it plays
    };
    addChildComponent (autoAlignButton);

    scopeColourModeBox.addItem ("Solid colours", 1);
    scopeColourModeBox.addItem ("By frequency", 2);
    scopeColourModeBox.setSelectedId (s.scopeTint.load() != 0 ? 2 : 1, juce::dontSendNotification);
    scopeColourModeBox.onChange = [this]
    {
        audioProcessor.settings.scopeTint = scopeColourModeBox.getSelectedId() == 2 ? 1 : 0;
        scopeTintValid = false;
    };
    addChildComponent (scopeColourModeBox);

    scopeGlowSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    scopeGlowSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    scopeGlowSlider.setRange (0.0, 1.0, 0.01);
    scopeGlowSlider.setDoubleClickReturnValue (true, 0.0);
    scopeGlowSlider.setColour (juce::Slider::backgroundColourId, juce::Colours::white.withAlpha (0.25f));
    scopeGlowSlider.setColour (juce::Slider::trackColourId, juce::Colours::white.withAlpha (0.85f));
    scopeGlowSlider.setColour (juce::Slider::thumbColourId, juce::Colours::white);
    scopeGlowSlider.setValue ((double) s.scopeGlow.load(), juce::dontSendNotification);
    scopeGlowSlider.onValueChange = [this] { audioProcessor.settings.scopeGlow = (float) scopeGlowSlider.getValue(); };
    addChildComponent (scopeGlowSlider);

    scopeSaveImageButton.onClick = [this] { saveScopeImage(); };
    addChildComponent (scopeSaveImageButton);

    scopeClipBox.addItem ("On", 1);
    scopeClipBox.addItem ("Off", 2);
    scopeClipBox.setSelectedId (s.scopeClip.load() != 0 ? 1 : 2, juce::dontSendNotification);
    scopeClipBox.onChange = [this] { audioProcessor.settings.scopeClip = scopeClipBox.getSelectedId() == 1 ? 1 : 0; };
    addChildComponent (scopeClipBox);

    scopeGainSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    scopeGainSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 62, 20);
    scopeGainSlider.setRange (-36.0, 36.0, 0.1);
    scopeGainSlider.setTextValueSuffix (" dB");
    scopeGainSlider.setDoubleClickReturnValue (true, -3.0);
    scopeGainSlider.setColour (juce::Slider::backgroundColourId, juce::Colours::white.withAlpha (0.25f));
    scopeGainSlider.setColour (juce::Slider::trackColourId, juce::Colours::white.withAlpha (0.85f));
    scopeGainSlider.setColour (juce::Slider::thumbColourId, juce::Colours::white);
    scopeGainSlider.setColour (juce::Slider::textBoxTextColourId, juce::Colours::white.withAlpha (0.85f));
    scopeGainSlider.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    scopeGainSlider.setValue ((double) s.scopeGainDb.load(), juce::dontSendNotification);
    scopeGainSlider.onValueChange = [this] { audioProcessor.settings.scopeGainDb = (float) scopeGainSlider.getValue(); };
    addChildComponent (scopeGainSlider);

    scopeOffsetSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    scopeOffsetSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 84, 18);
    scopeOffsetSlider.setRange (-100.0, 100.0, 0.5);
    scopeOffsetSlider.textFromValueFunction = [] (double v) { return "Offset " + juce::String (v, 1) + " ms"; };
    scopeOffsetSlider.valueFromTextFunction = [] (const juce::String& txt) { return txt.retainCharacters ("-0123456789.").getDoubleValue(); };
    scopeOffsetSlider.setDoubleClickReturnValue (true, 0.0);
    scopeOffsetSlider.setColour (juce::Slider::backgroundColourId, juce::Colours::white.withAlpha (0.25f));
    scopeOffsetSlider.setColour (juce::Slider::trackColourId, juce::Colours::white.withAlpha (0.85f));
    scopeOffsetSlider.setColour (juce::Slider::thumbColourId, juce::Colours::white);
    scopeOffsetSlider.setColour (juce::Slider::textBoxTextColourId, juce::Colours::white.withAlpha (0.85f));
    scopeOffsetSlider.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    scopeOffsetSlider.setValue ((double) s.scopeOffsetMs.load(), juce::dontSendNotification);
    scopeOffsetSlider.onValueChange = [this]
    {
        audioProcessor.settings.scopeOffsetMs = (float) scopeOffsetSlider.getValue();
    };
    addChildComponent (scopeOffsetSlider);

    scopeSchemeBox.addItem ("Classic", 1);
    scopeSchemeBox.addItem ("Neon (cyan - pink)", 2);
    scopeSchemeBox.addItem ("Sunset (orange - purple)", 3);
    scopeSchemeBox.addItem ("Mono (white - grey)", 4);
    scopeSchemeBox.addItem ("Aurora (green - orange)", 5);
    scopeSchemeBox.addItem ("Ember (red - yellow)", 6);
    scopeSchemeBox.addItem ("Ocean (blue - ice)", 7);
    scopeSchemeBox.addItem ("Orchid (violet - magenta)", 8);
    scopeSchemeBox.addItem ("Toxic (neon green - yellow)", 9);
    scopeSchemeBox.addItem ("Voltage (neon purple - orange)", 10);
    scopeSchemeBox.setSelectedId (juce::jlimit (0, numSchemes - 1, s.scopeScheme.load()) + 1, juce::dontSendNotification);
    scopeSchemeBox.onChange = [this] { audioProcessor.settings.scopeScheme = scopeSchemeBox.getSelectedId() - 1; scopeTintValid = false; };
    addChildComponent (scopeSchemeBox);

    swatchesScopeA.onPick = [this] (juce::Colour c)
    {
        audioProcessor.settings.scopeColour = c.getARGB();
        audioProcessor.settings.scopeScheme = 4;
        scopeSchemeBox.setSelectedId (5, juce::dontSendNotification);
        enforceScopeColours();
    };
    addChildComponent (swatchesScopeA);

    swatchesScopeB.onPick = [this] (juce::Colour c)
    {
        audioProcessor.settings.scopeColourSide = c.getARGB();
        audioProcessor.settings.scopeScheme = 4;
        scopeSchemeBox.setSelectedId (5, juce::dontSendNotification);
        enforceScopeColours();
    };
    addChildComponent (swatchesScopeB);

    // ---- Phase page: goniometer and correlation meter
    gonioStyleBox.addItem ("Dots", 1);
    gonioStyleBox.addItem ("Lines", 2);
    gonioStyleBox.addItem ("Density (glow)", 3);
    gonioStyleBox.setSelectedId (juce::jlimit (0, 2, s.gonioStyle.load()) + 1, juce::dontSendNotification);
    gonioStyleBox.onChange = [this] { audioProcessor.settings.gonioStyle = gonioStyleBox.getSelectedId() - 1; };
    addChildComponent (gonioStyleBox);

    gonioViewBox.addItem ("Lissajous", 1);
    gonioViewBox.addItem ("Polar (half circle)", 2);
    gonioViewBox.addItem ("Polar level (shape)", 3);
    gonioViewBox.setSelectedId (juce::jlimit (0, 2, s.gonioView.load()) + 1, juce::dontSendNotification);
    gonioViewBox.onChange = [this] { audioProcessor.settings.gonioView = gonioViewBox.getSelectedId() - 1; };
    addChildComponent (gonioViewBox);

    gonioPersistBox.addItem ("Short", 1);
    gonioPersistBox.addItem ("Medium", 2);
    gonioPersistBox.addItem ("Long", 3);
    gonioPersistBox.setSelectedId (juce::jlimit (0, 2, s.gonioPersist.load()) + 1, juce::dontSendNotification);
    gonioPersistBox.onChange = [this] { audioProcessor.settings.gonioPersist = gonioPersistBox.getSelectedId() - 1; };
    addChildComponent (gonioPersistBox);

    gonioSchemeBox.addItem ("Classic", 1);
    gonioSchemeBox.addItem ("Neon (cyan - pink)", 2);
    gonioSchemeBox.addItem ("Sunset (orange - purple)", 3);
    gonioSchemeBox.addItem ("Mono (white - grey)", 4);
    gonioSchemeBox.addItem ("Aurora (green - orange)", 5);
    gonioSchemeBox.addItem ("Ember (red - yellow)", 6);
    gonioSchemeBox.addItem ("Ocean (blue - ice)", 7);
    gonioSchemeBox.addItem ("Orchid (violet - magenta)", 8);
    gonioSchemeBox.addItem ("Toxic (neon green - yellow)", 9);
    gonioSchemeBox.addItem ("Voltage (neon purple - orange)", 10);
    gonioSchemeBox.setSelectedId (juce::jlimit (0, numSchemes - 1, s.gonioScheme.load()) + 1, juce::dontSendNotification);
    gonioSchemeBox.onChange = [this] { audioProcessor.settings.gonioScheme = gonioSchemeBox.getSelectedId() - 1; };
    addChildComponent (gonioSchemeBox);


    gonioGainBox.addItem ("0 dB", 1);
    gonioGainBox.addItem ("+6 dB", 2);
    gonioGainBox.addItem ("+12 dB", 3);
    gonioGainBox.addItem ("+18 dB", 4);
    gonioGainBox.addItem ("Auto (always fills the picture)", 5);
    gonioGainBox.setSelectedId (juce::jlimit (0, 4, s.gonioGain.load()) + 1, juce::dontSendNotification);
    gonioGainBox.onChange = [this] { audioProcessor.settings.gonioGain = gonioGainBox.getSelectedId() - 1; };
    addChildComponent (gonioGainBox);

    swatchesGonio.setSelectedFromColour (juce::Colour (s.gonioColour.load()));
    swatchesGonio.onPick = [this] (juce::Colour c)
    {
        audioProcessor.settings.gonioColour = c.getARGB();
        audioProcessor.settings.gonioScheme = 4;
        gonioSchemeBox.setSelectedId (5, juce::dontSendNotification);
    };
    addChildComponent (swatchesGonio);

    corrSpeedBox.addItem ("Fast (0.1 s)", 1);
    corrSpeedBox.addItem ("Medium (0.5 s)", 2);
    corrSpeedBox.addItem ("Slow (2 s)", 3);
    corrSpeedBox.setSelectedId (juce::jlimit (0, 2, s.corrSpeed.load()) + 1, juce::dontSendNotification);
    corrSpeedBox.onChange = [this] { audioProcessor.settings.corrSpeed = corrSpeedBox.getSelectedId() - 1; };
    addChildComponent (corrSpeedBox);

    corrSchemeBox.addItem ("Classic (red - green)", 1);
    corrSchemeBox.addItem ("Neon (pink - cyan)", 2);
    corrSchemeBox.addItem ("Sunset (purple - orange)", 3);
    corrSchemeBox.addItem ("Mono (grey - white)", 4);
    corrSchemeBox.addItem ("Aurora (orange - green)", 5);
    corrSchemeBox.addItem ("Ember (yellow - red)", 6);
    corrSchemeBox.addItem ("Ocean (ice - blue)", 7);
    corrSchemeBox.addItem ("Orchid (magenta - violet)", 8);
    corrSchemeBox.addItem ("Toxic (yellow - neon green)", 9);
    corrSchemeBox.addItem ("Voltage (purple - orange)", 10);
    corrSchemeBox.setSelectedId (juce::jlimit (0, numSchemes - 1, s.corrScheme.load()) + 1, juce::dontSendNotification);
    corrSchemeBox.onChange = [this] { audioProcessor.settings.corrScheme = corrSchemeBox.getSelectedId() - 1; };
    addChildComponent (corrSchemeBox);

    swatchesCorrNeg.setSelectedFromColour (juce::Colour (s.corrColourNeg.load()));
    swatchesCorrNeg.onPick = [this] (juce::Colour c)
    {
        audioProcessor.settings.corrColourNeg = c.getARGB();
        corrSchemeBox.setSelectedId (4, juce::sendNotification);
    };
    addChildComponent (swatchesCorrNeg);

    swatchesCorrPos.setSelectedFromColour (juce::Colour (s.corrColourPos.load()));
    swatchesCorrPos.onPick = [this] (juce::Colour c)
    {
        audioProcessor.settings.corrColourPos = c.getARGB();
        corrSchemeBox.setSelectedId (4, juce::sendNotification);
    };
    addChildComponent (swatchesCorrPos);

    // ---- Analyzer page
    anaSmoothBox.addItem ("Off (exact levels)", 1);
    anaSmoothBox.addItem ("1/12 octave", 2);
    anaSmoothBox.addItem ("1/6 octave", 3);
    anaSmoothBox.addItem ("1/3 octave", 4);
    anaSmoothBox.setSelectedId (juce::jlimit (0, 3, s.anaSmoothing.load()) + 1, juce::dontSendNotification);
    anaSmoothBox.onChange = [this] { audioProcessor.settings.anaSmoothing = anaSmoothBox.getSelectedId() - 1; };
    addChildComponent (anaSmoothBox);

    anaPeakBox.addItem ("Off", 1);
    anaPeakBox.addItem ("Fast fall", 4);
    anaPeakBox.addItem ("Medium fall", 2);
    anaPeakBox.addItem ("Slow fall", 5);
    anaPeakBox.addItem ("Hold for ever (double-click resets)", 3);
    anaPeakBox.setSelectedId (juce::jlimit (0, 4, s.anaPeak.load()) + 1, juce::dontSendNotification);
    anaPeakBox.onChange = [this] { audioProcessor.settings.anaPeak = anaPeakBox.getSelectedId() - 1; };
    addChildComponent (anaPeakBox);

    anaFillBox.addItem ("Filled", 1);
    anaFillBox.addItem ("Line only", 2);
    anaFillBox.setSelectedId (s.anaFill.load() != 0 ? 1 : 2, juce::dontSendNotification);
    anaFillBox.onChange = [this] { audioProcessor.settings.anaFill = (anaFillBox.getSelectedId() == 1) ? 1 : 0; };
    addChildComponent (anaFillBox);

    anaSourceBox.addItem ("Mid  (L+R, what is in the centre)", 1);
    anaSourceBox.addItem ("Side  (L-R, what makes it wide)", 2);
    anaSourceBox.addItem ("Mid and Side together", 3);
    anaSourceBox.addItem ("Stereo  (left and right, true level)", 4);
    anaSourceBox.setSelectedId (juce::jlimit (0, 3, s.anaSource.load()) + 1, juce::dontSendNotification);
    anaSourceBox.onChange = [this] { audioProcessor.settings.anaSource = anaSourceBox.getSelectedId() - 1; };
    addChildComponent (anaSourceBox);

    anaResolutionBox.addItem ("Fast (4096)", 1);
    anaResolutionBox.addItem ("Balanced (8192)", 2);
    anaResolutionBox.addItem ("Detailed (16384)", 3);
    anaResolutionBox.setSelectedId (juce::jlimit (0, 2, s.anaResolution.load()) + 1, juce::dontSendNotification);
    anaResolutionBox.onChange = [this] { audioProcessor.settings.anaResolution = anaResolutionBox.getSelectedId() - 1; };
    addChildComponent (anaResolutionBox);

    anaSlopeBox.addItem ("Flat (0 dB/oct)", 1);
    anaSlopeBox.addItem ("3 dB/oct (pink-like)", 2);
    anaSlopeBox.addItem ("4.5 dB/oct (typical mix)", 3);
    anaSlopeBox.addItem ("6 dB/oct", 4);
    anaSlopeBox.setSelectedId (juce::jlimit (0, 3, s.anaSlope.load()) + 1, juce::dontSendNotification);
    anaSlopeBox.onChange = [this] { audioProcessor.settings.anaSlope = anaSlopeBox.getSelectedId() - 1; };
    addChildComponent (anaSlopeBox);

    anaAverageBox.addItem ("Off", 1);
    anaAverageBox.addItem ("Whole song (until restart)", 2);
    anaAverageBox.addItem ("Last 30 seconds", 3);
    anaAverageBox.setSelectedId (juce::jlimit (0, 2, s.anaAverage.load()) + 1, juce::dontSendNotification);
    anaAverageBox.onChange = [this] { audioProcessor.settings.anaAverage = anaAverageBox.getSelectedId() - 1; };
    addChildComponent (anaAverageBox);

    anaAvgResetButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff262d36));
    anaAvgResetButton.onClick = [this] { anaAvgCount = 0.0; };
    addChildComponent (anaAvgResetButton);

    anaRefSaveButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff262d36));
    anaRefClearButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff262d36));
    anaRefSaveButton.onClick = [this] { anaRefDb = anaSmoothDb; anaRefOn = true; repaint(); };
    anaRefClearButton.onClick = [this] { anaRefOn = false; repaint(); };
    addChildComponent (anaRefSaveButton);
    addChildComponent (anaRefClearButton);
    anaRefDb.fill (floorDb);

    swatchesAna.setSelectedFromColour (juce::Colour (s.anaColour.load()));
    anaSchemeBox.addItem ("Classic", 1);
    anaSchemeBox.addItem ("Neon (cyan - pink)", 2);
    anaSchemeBox.addItem ("Sunset (orange - purple)", 3);
    anaSchemeBox.addItem ("Mono (white - grey)", 4);
    anaSchemeBox.addItem ("Aurora (green - orange)", 5);
    anaSchemeBox.addItem ("Ember (red - yellow)", 6);
    anaSchemeBox.addItem ("Ocean (blue - ice)", 7);
    anaSchemeBox.addItem ("Orchid (violet - magenta)", 8);
    anaSchemeBox.addItem ("Toxic (neon green - yellow)", 9);
    anaSchemeBox.addItem ("Voltage (neon purple - orange)", 10);
    anaSchemeBox.addItem ("Custom", 11);
    anaSchemeBox.setSelectedId (juce::jlimit (0, numSchemes, s.anaScheme.load()) + 1, juce::dontSendNotification);
    anaSchemeBox.onChange = [this] { audioProcessor.settings.anaScheme = anaSchemeBox.getSelectedId() - 1; };
    addChildComponent (anaSchemeBox);
    swatchesAna.onPick = [this] (juce::Colour c)
    {
        audioProcessor.settings.anaColour = c.getARGB();
        audioProcessor.settings.anaScheme = numSchemes;
        anaSchemeBox.setSelectedId (numSchemes + 1, juce::dontSendNotification);
    };
    addChildComponent (swatchesAna);

    anaSmoothDb.fill (floorDb);
    anaPeakDb.fill (floorDb);

    // ---- Loudness page
    loudTargetBox.addItem ("Off", 1);
    loudTargetBox.addItem ("-23 LUFS (EBU R128)", 2);
    loudTargetBox.addItem ("-16 LUFS (Apple Music)", 3);
    loudTargetBox.addItem ("-14 LUFS (Spotify, YouTube)", 4);
    loudTargetBox.addItem ("-11 LUFS (loud master)", 5);
    loudTargetBox.addItem ("-9 LUFS (club master)", 6);
    loudTargetBox.setSelectedId (juce::jlimit (0, 5, s.loudTarget.load()) + 1, juce::dontSendNotification);
    loudTargetBox.onChange = [this] { audioProcessor.settings.loudTarget = loudTargetBox.getSelectedId() - 1; };
    addChildComponent (loudTargetBox);

    loudRangeBox.addItem ("Wide (-60 to 0)", 1);
    loudRangeBox.addItem ("Medium (-45 to -5)", 2);
    loudRangeBox.addItem ("Close (-36 to -6)", 3);
    loudRangeBox.setSelectedId (juce::jlimit (0, 2, s.loudRange.load()) + 1, juce::dontSendNotification);
    loudRangeBox.onChange = [this] { audioProcessor.settings.loudRange = loudRangeBox.getSelectedId() - 1; };
    addChildComponent (loudRangeBox);

    loudSchemeBox.addItem ("Classic (blue - green - red)", 1);
    loudSchemeBox.addItem ("Neon (purple - cyan - pink)", 2);
    loudSchemeBox.addItem ("Sunset (purple - orange - red)", 3);
    loudSchemeBox.addItem ("Mono (grey - white - red)", 4);
    loudSchemeBox.addItem ("Aurora (green - orange)", 5);
    loudSchemeBox.addItem ("Ember (yellow - orange - red)", 6);
    loudSchemeBox.addItem ("Ocean (blue - ice - red)", 7);
    loudSchemeBox.addItem ("Orchid (violet - magenta - red)", 8);
    loudSchemeBox.addItem ("Toxic (blue - neon green - yellow)", 9);
    loudSchemeBox.addItem ("Voltage (purple - orange - yellow)", 10);
    loudSchemeBox.setSelectedId (juce::jlimit (0, numSchemes - 1, s.loudScheme.load()) + 1, juce::dontSendNotification);
    loudSchemeBox.onChange = [this] { audioProcessor.settings.loudScheme = loudSchemeBox.getSelectedId() - 1; };
    addChildComponent (loudSchemeBox);

    swatchesLoudLow.setSelectedFromColour (juce::Colour (s.loudColourLow.load()));
    swatchesLoudLow.onPick = [this] (juce::Colour c)
    {
        audioProcessor.settings.loudColourLow = c.getARGB();
        loudSchemeBox.setSelectedId (4, juce::sendNotification);
    };
    addChildComponent (swatchesLoudLow);

    swatchesLoudTarget.setSelectedFromColour (juce::Colour (s.loudColourTarget.load()));
    swatchesLoudTarget.onPick = [this] (juce::Colour c)
    {
        audioProcessor.settings.loudColourTarget = c.getARGB();
        loudSchemeBox.setSelectedId (4, juce::sendNotification);
    };
    addChildComponent (swatchesLoudTarget);

    swatchesLoudOver.setSelectedFromColour (juce::Colour (s.loudColourOver.load()));
    swatchesLoudOver.onPick = [this] (juce::Colour c)
    {
        audioProcessor.settings.loudColourOver = c.getARGB();
        loudSchemeBox.setSelectedId (4, juce::sendNotification);
    };
    addChildComponent (swatchesLoudOver);

    rebuildColourLut();
    repaintSpectrogramFromLevels();

    enforceScopeColours();
    // help texts (they appear when the mouse rests on a control)
    analyzerPill.setTooltip ("Show or hide the Spectrum Analyzer");
    spectrogramPill.setTooltip ("Show or hide the spectrogram (frequency over time)");
    scopePill.setTooltip ("Show or hide the scope (the waveform of the bass and the kick)");
    phasePill.setTooltip ("Show or hide the goniometer and the correlation meter");
    loudnessPill.setTooltip ("Show or hide the loudness meters");
    freezePill.setTooltip ("Freezes the spectrogram, the analyzer and the scope so you can look closely");
    presetsButton.setTooltip ("Load a preset, or save your current settings as a preset");
    settingsButton.setTooltip ("General look of the window: theme and signature");
    gearAnalyzer.setTooltip ("Settings of the Spectrum Analyzer");
    gearSpectro.setTooltip ("Settings of the spectrogram");
    gearScope.setTooltip ("Settings of the scope");
    gearPhase.setTooltip ("Settings of the goniometer");
    gearCorrelation.setTooltip ("Settings of the correlation meter");
    gearLoudness.setTooltip ("Settings of the loudness meters");

    loudModeButtons[0].setTooltip ("LUFS: loudness as streaming services measure it (momentary, short-term, integrated)");
    loudModeButtons[1].setTooltip ("RMS: average level of the signal, left and right");
    loudModeButtons[2].setTooltip ("True Peak: the real highest peak, also between the samples (dBTP)");
    loudGraphButton.setTooltip ("Shows the last 10 minutes as a graph instead of the bars");
    resetLoudnessButton.setTooltip ("Clears the integrated loudness, the range, the peaks and the history");

    colourMapBox.setTooltip ("Colors used by the spectrogram");
    swatchesCustom.setTooltip ("Pick the color of the Custom color map");
    backgroundBox.setTooltip ("Look of the whole window: the colour behind the panels and the edges of the cards. The Noir themes are pure black with neon edges");
    thicknessSlider.setTooltip ("Thickness of the lines of the scope and the analyzer");
    thicknessSliderB.setTooltip ("Thickness of the lines of the scope and the analyzer");
    signatureStyleBox.setTooltip ("How the Made by Mugen signature looks");
    signatureColourBox.setTooltip ("Color of the signature: follows the spectrogram colors, white, or your own color");
    swatchesSignature.setTooltip ("Pick the color of the signature");
    spectroZoomBox.setTooltip ("Shows only a part of the frequency range, to see the details of the bass or the highs");
    floorBox.setTooltip ("How dark the quiet parts of the spectrogram are");
    sharpnessBox.setTooltip ("Makes thin lines and peaks of the spectrogram crisper");
    boostBox.setTooltip ("How strong the colors are");
    fftBox.setTooltip ("Bigger = more detail in the frequencies, but the picture reacts slower");
    speedBox.setTooltip ("How fast the spectrogram moves");
    rangeBox.setTooltip ("How many dB are shown: the quietest level that is still visible");
    tiltBox.setTooltip ("Compensates the natural slope of music so the highs are easier to see in the spectrogram");

    scopeTimeBox.setTooltip ("Length of the scope window: a time, or a note length that follows the tempo of your DAW");
    scopeFilterBox.setTooltip ("Low-pass filter without delay, to see only the bass of the signal");
    // ---- tone window: a frequency (or a note) and how many cycles fit in the window
    scopeToneSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    scopeToneSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 96, 20);
    scopeToneSlider.setRange (10.0, 10000.0, 0.1);
    scopeToneSlider.setSkewFactorFromMidPoint (440.0);
    scopeToneSlider.setDoubleClickReturnValue (true, 55.0);
    scopeToneSlider.textFromValueFunction = [] (double v)
    {
        return juce::String (v, v < 100.0 ? 1 : 0) + " Hz  " + noteNameFor (v);
    };
    scopeToneSlider.valueFromTextFunction = [] (const juce::String& text)
    {
        const double hz = parseFrequencyText (text);
        return hz > 0.0 ? hz : 55.0;
    };
    scopeToneSlider.setColour (juce::Slider::backgroundColourId, juce::Colours::white.withAlpha (0.25f));
    scopeToneSlider.setColour (juce::Slider::trackColourId, juce::Colours::white.withAlpha (0.85f));
    scopeToneSlider.setColour (juce::Slider::thumbColourId, juce::Colours::white);
    scopeToneSlider.setColour (juce::Slider::textBoxTextColourId, juce::Colours::white.withAlpha (0.85f));
    scopeToneSlider.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    scopeToneSlider.setValue ((double) s.scopeToneHz.load(), juce::dontSendNotification);
    scopeToneSlider.onValueChange = [this] { audioProcessor.settings.scopeToneHz = (float) scopeToneSlider.getValue(); };
    addChildComponent (scopeToneSlider);

    scopeToneCyclesBox.addItem ("x1", 1);
    scopeToneCyclesBox.addItem ("x2", 2);
    scopeToneCyclesBox.addItem ("x4", 3);
    scopeToneCyclesBox.setSelectedId (juce::jlimit (0, 2, s.scopeToneCycles.load()) + 1, juce::dontSendNotification);
    scopeToneCyclesBox.onChange = [this] { audioProcessor.settings.scopeToneCycles = scopeToneCyclesBox.getSelectedId() - 1; };
    addChildComponent (scopeToneCyclesBox);

    scopeToneSlider.setTooltip ("The window holds whole cycles of this tone. Click and type a frequency (55, 1.5k) or a note (A1, C#2). With the trigger on, the tone stands still");
    scopeToneCyclesBox.setTooltip ("How many cycles of the tone fit in the window (2 is best: one full cycle is always in view)");

    // ---- mini control bar inside the scope card
    {
        auto styleButton = [this] (juce::TextButton& b, const juce::String& tip)
        {
            b.setClickingTogglesState (false);
            b.setTooltip (tip);
            b.setColour (juce::TextButton::buttonColourId, juce::Colours::white.withAlpha (0.07f));
            b.setColour (juce::TextButton::buttonOnColourId, juce::Colours::white.withAlpha (0.30f));
            b.setColour (juce::TextButton::textColourOffId, juce::Colours::white.withAlpha (0.75f));
            b.setColour (juce::TextButton::textColourOnId, juce::Colours::white);
            addChildComponent (b);
        };

        styleButton (barLeft,   "Left channel only");
        styleButton (barRight,  "Right channel only");
        styleButton (barMono,   "Mono sum (L + R) / 2: what a phone or a club sub plays");
        styleButton (barStereo, "Both channels. Click again to switch between two lanes and one lane");
        styleButton (barDelta,  "Delta: the input minus the sidechain. A flat line means they are identical (needs the sidechain connected)");

        barLeft.onClick   = [this] { audioProcessor.settings.scopeChannel = 0; syncScopeBar(); };
        barRight.onClick  = [this] { audioProcessor.settings.scopeChannel = 1; syncScopeBar(); };
        barMono.onClick   = [this] { audioProcessor.settings.scopeChannel = 2; syncScopeBar(); };
        barStereo.onClick = [this]
        {
            audioProcessor.settings.scopeChannel = (audioProcessor.settings.scopeChannel.load() == 3) ? 4 : 3;
            syncScopeBar();
        };
        barDelta.onClick  = [this]
        {
            audioProcessor.settings.scopeDelta = audioProcessor.settings.scopeDelta.load() != 0 ? 0 : 1;
            syncScopeBar();
        };

        for (const int i : scopeMenuOrder)
        {
            if (i < 0)
                barWindowBox.addSeparator();
            else
                barWindowBox.addItem (scopeOptions[i].label, i + 1);
        }

        barWindowBox.setTooltip ("Length of the scope window");
        barWindowBox.onChange = [this] { audioProcessor.settings.scopeTime = barWindowBox.getSelectedId() - 1; };
        addChildComponent (barWindowBox);

        barGainSlider.setSliderStyle (juce::Slider::LinearHorizontal);
        barGainSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 76, 18);
        barGainSlider.setRange (-36.0, 36.0, 0.1);
        barGainSlider.textFromValueFunction = [] (double v) { return "Gain " + juce::String (v, 1) + " dB"; };
    barGainSlider.valueFromTextFunction = [] (const juce::String& txt) { return txt.retainCharacters ("-0123456789.").getDoubleValue(); };
        barGainSlider.setDoubleClickReturnValue (true, -3.0);
        barGainSlider.setColour (juce::Slider::backgroundColourId, juce::Colours::white.withAlpha (0.25f));
        barGainSlider.setColour (juce::Slider::trackColourId, juce::Colours::white.withAlpha (0.85f));
        barGainSlider.setColour (juce::Slider::thumbColourId, juce::Colours::white);
        barGainSlider.setColour (juce::Slider::textBoxTextColourId, juce::Colours::white.withAlpha (0.85f));
        barGainSlider.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        barGainSlider.setValue ((double) s.scopeGainDb.load(), juce::dontSendNotification);
        barGainSlider.setTooltip ("Makes the picture bigger or smaller (the sound is not changed). Double-click: back to -3 dB");
        barGainSlider.onValueChange = [this]
        {
            audioProcessor.settings.scopeGainDb = (float) barGainSlider.getValue();
            scopeGainSlider.setValue (barGainSlider.getValue(), juce::dontSendNotification);
        };
        addChildComponent (barGainSlider);
    }

    scopeColourModeBox.setTooltip ("Solid: one colour you pick. By frequency: the wave is tinted by what it contains (red bass, orange low-mids, green mids, blue and violet highs)");
    scopeGlowSlider.setTooltip ("Soft glow around the line, like the phosphor of an old oscilloscope (double-click: off)");
    scopeSaveImageButton.setTooltip ("Saves the scope as a high-resolution PNG image");
    scopeChannelBox.setTooltip ("What the scope draws: the left side, the right side, the mono sum (what a phone or club sub plays), or both");
    autoAlignButton.setTooltip ("Experimental. Tries to measure the delay of the kick by itself. With breaks and kicks off the grid it can be wrong, so it is off by default. The Offset slider on the scope bar always works");
    scopeGainSlider.setTooltip ("Makes the picture bigger or smaller. It only changes what you see, never the sound (double-click: back to -3 dB)");
    scopeClipBox.setTooltip ("Red marks where the sound goes above 0 dBFS (it would distort in a 16 or 24-bit export)");
    scopeOffsetSlider.setTooltip ("Moves the picture in time (only with beat sync), to line up the kick and the bass. Double-click: back to 0");
    scopeTriggerBox.setTooltip ("What keeps the picture still: the beat grid, a zero crossing, or nothing");
    swatchesScopeA.setTooltip ("Color of the input signal (the bass)");
    swatchesScopeB.setTooltip ("Color of the sidechain signal (the kick)");

    gonioStyleBox.setTooltip ("Dots or lines in the goniometer");
    gonioGainBox.setTooltip ("Zooms the goniometer, useful for quiet signals");
    swatchesGonio.setTooltip ("Color of the goniometer");
    corrSpeedBox.setTooltip ("How fast the correlation meter reacts");
    gonioViewBox.setTooltip ("Lissajous: the classic goniometer. Polar: the same picture folded into a half circle. Polar level: a shape that shows how much sound comes from each direction");
    gonioPersistBox.setTooltip ("How long the trail of the sound stays on the screen");
    gonioSchemeBox.setTooltip ("Colors of the goniometer");
    anaSchemeBox.setTooltip ("Colors of the spectrum analyzer: pick a scheme, or Custom to choose your own");
    scopeSchemeBox.setTooltip ("Colors of the scope");
    corrSchemeBox.setTooltip ("Colors of the correlation meter and its graph");
    swatchesCorrNeg.setTooltip ("Color for a signal out of phase (negative correlation)");
    swatchesCorrPos.setTooltip ("Color for a signal in phase (positive correlation)");

    anaSourceBox.setTooltip ("Mid is what is in the centre (L+R). Side is what makes the sound wide (L-R)");
    anaSmoothBox.setTooltip ("How much the curve is smoothed, in fractions of an octave");
    anaPeakBox.setTooltip ("A line that remembers the highest level of each frequency, then falls. Fast, Medium or Slow set how long it stays and how quickly it falls. It always falls quickly when the sound stops");
    anaFillBox.setTooltip ("Fill the area under the curve, or draw only the line");
    swatchesAna.setTooltip ("Color of the analyzer curve");
    anaResolutionBox.setTooltip ("Detail of the analysis. Detailed shows the bass more exactly but reacts slower; Fast reacts quicker");
    anaSlopeBox.setTooltip ("Tilts the curve (dB per octave, pivot at 1 kHz) to compare with commercial tracks");
    anaAverageBox.setTooltip ("Draws the average of the whole song, to see the tonal balance");
    anaAvgResetButton.setTooltip ("Starts the long-term average again");
    anaRefSaveButton.setTooltip ("Saves the current curve as a reference to compare with");
    anaRefClearButton.setTooltip ("Removes the reference curve");

    loudTargetBox.setTooltip ("The loudness you aim for (for example -14 LUFS for streaming)");
    loudRangeBox.setTooltip ("Which levels the meters show");
    loudSchemeBox.setTooltip ("Colors of the loudness meters");
    swatchesLoudLow.setTooltip ("Color below the target");
    swatchesLoudTarget.setTooltip ("Color on the target");
    swatchesLoudOver.setTooltip ("Color above the target");
    updatePanelVisibility();

    setResizable (true, true);
    updateResizeLimits();

    {
        const int savedWidth = s.editorWidth.load();
        const int savedHeight = s.editorHeight.load();
        setSize (savedWidth >= minWidthNow ? juce::jmin (savedWidth, 2200) : 1200,
                 savedHeight >= minHeightNow ? juce::jmin (savedHeight, 1300) : 680);
    }

    startTimerHz (30);   // refresh 30 times per second
}

ParallaxEditor::~ParallaxEditor()
{
    stopTimer();
}

// Sets up the FFT for a new analysis size
void ParallaxEditor::rebuildFft (int newSize)
{
    fftSize = newSize;
    numBins = newSize / 2;

    int order = 0;
    while ((1 << order) < newSize)
        ++order;

    fft = std::make_unique<juce::dsp::FFT> (order);
    // normalise = false: a full-scale sine wave then reads exactly 0 dB
    window = std::make_unique<juce::dsp::WindowingFunction<float>> ((size_t) newSize,
                                                                    juce::dsp::WindowingFunction<float>::hann,
                                                                    false);
    levels.fill (floorDb);
    lastReadoutX = -1.0f;
}

// The two scope colours (input and sidechain) can never be the same. A colour that is not
// allowed is crossed out in the swatches, and changed automatically if needed.
juce::Colour ParallaxEditor::analyzerColour() const
{
    const int scheme = audioProcessor.settings.anaScheme.load();
    return scheme < numSchemes ? juce::Colour (schemeTable[juce::jlimit (0, numSchemes - 1, scheme)][0][0]) : juce::Colour (audioProcessor.settings.anaColour.load());
}

juce::Colour ParallaxEditor::analyzerAccentColour() const
{
    const int scheme = audioProcessor.settings.anaScheme.load();
    return scheme < numSchemes ? juce::Colour (schemeTable[juce::jlimit (0, numSchemes - 1, scheme)][0][1]) : analyzerColour();
}

juce::Colour ParallaxEditor::scopeInputColour() const
{
    const int scheme = audioProcessor.settings.scopeScheme.load();
    return juce::Colour (schemeTable[juce::jlimit (0, numSchemes - 1, scheme)][1][0]);
}

juce::Colour ParallaxEditor::scopeSideColour() const
{
    const int scheme = audioProcessor.settings.scopeScheme.load();
    return juce::Colour (schemeTable[juce::jlimit (0, numSchemes - 1, scheme)][1][1]);
}

juce::Colour ParallaxEditor::gonioMainColour() const
{
    const int scheme = audioProcessor.settings.gonioScheme.load();
    return juce::Colour (schemeTable[juce::jlimit (0, numSchemes - 1, scheme)][2][0]);
}

juce::Colour ParallaxEditor::gonioAccentColour() const
{
    const int scheme = audioProcessor.settings.gonioScheme.load();
    return juce::Colour (schemeTable[juce::jlimit (0, numSchemes - 1, scheme)][2][1]);
}

void ParallaxEditor::enforceScopeColours()
{
    auto& s = audioProcessor.settings;
    const auto& palette = SwatchRow::palette();

    const juce::Colour input (s.scopeColour.load());
    juce::Colour side (s.scopeColourSide.load());

    if (side.getARGB() == input.getARGB())
    {
        for (const auto& c : palette)
        {
            if (c.getARGB() != input.getARGB())
            {
                side = c;
                break;
            }
        }
    }

    s.scopeColourSide = side.getARGB();

    swatchesScopeA.setDisabledColours ({ side });
    swatchesScopeB.setDisabledColours ({ input });
    swatchesScopeA.setSelectedFromColour (input);
    swatchesScopeB.setSelectedFromColour (side);
}

// puts every control in line with the settings again (after a preset was loaded)
void ParallaxEditor::syncControlsFromSettings()
{
    const auto& s = audioProcessor.settings;
    const auto quiet = juce::dontSendNotification;

    const int mode = juce::jlimit (0, 2, s.loudMode.load());
    for (int i = 0; i < 3; ++i)
        loudModeButtons[i].setToggleState (i == mode, quiet);

    loudGraphButton.setToggleState (s.loudGraph.load(), quiet);
    spectroZoomBox.setSelectedId (juce::jlimit (0, 4, s.spectroZoom.load()) + 1, quiet);
    scopeTriggerBox.setSelectedId (juce::jlimit (0, 3, s.scopeTrigger.load()) + 1, quiet);

    colourMapBox.setSelectedId (juce::jlimit (0, 9, s.colourMap.load()) + 1, quiet);
    swatchesCustom.setSelectedFromColour (juce::Colour (s.customColour.load()));
    backgroundBox.setSelectedId (juce::jlimit (0, numThemes - 1, s.background.load()) + 1, quiet);
    thicknessSlider.setValue ((double) s.lineThickness.load(), quiet);
    thicknessSliderB.setValue ((double) s.lineThickness.load(), quiet);
    signatureStyleBox.setSelectedId (juce::jlimit (0, 2, s.signatureStyle.load()) + 1, quiet);
    signatureColourBox.setSelectedId (juce::jlimit (0, 2, s.signatureColourMode.load()) + 1, quiet);
    swatchesSignature.setSelectedFromColour (juce::Colour (s.signatureColour.load()));

    floorBox.setSelectedId (s.floorStyle.load() != 0 ? 1 : 2, quiet);
    sharpnessBox.setSelectedId (juce::jlimit (0, 3, s.sharpness.load()) + 1, quiet);
    boostBox.setSelectedId (juce::jlimit (0, 2, s.colourBoost.load()) + 1, quiet);
    fftBox.setSelectedId (juce::jlimit (0, 3, s.fftSizeIndex.load()) + 1, quiet);
    speedBox.setSelectedId (juce::jlimit (0, 2, s.speed.load()) + 1, quiet);
    rangeBox.setSelectedId (juce::jlimit (0, 2, s.range.load()) + 1, quiet);
    tiltBox.setSelectedId (juce::jlimit (0, 2, s.tilt.load()) + 1, quiet);

    scopeTimeBox.setSelectedId (juce::jlimit (0, numScopeOptions - 1, s.scopeTime.load()) + 1, quiet);
    scopeFilterBox.setSelectedId (juce::jlimit (0, ParallaxProcessor::numScopeFilters - 1, s.scopeFilter.load()) + 1, quiet);
    scopeOffsetSlider.setValue ((double) s.scopeOffsetMs.load(), quiet);
    autoAlignButton.setToggleState (s.scopeAutoAlign.load() != 0, quiet);
    scopeGainSlider.setValue ((double) s.scopeGainDb.load(), quiet);
    scopeChannelBox.setSelectedId (juce::jlimit (0, 4, s.scopeChannel.load()) + 1, quiet);
    scopeColourModeBox.setSelectedId (s.scopeTint.load() != 0 ? 2 : 1, quiet);
    scopeToneSlider.setValue ((double) s.scopeToneHz.load(), quiet);
    scopeToneCyclesBox.setSelectedId (juce::jlimit (0, 2, s.scopeToneCycles.load()) + 1, quiet);
    syncScopeBar();
    scopeGlowSlider.setValue ((double) s.scopeGlow.load(), quiet);
    scopeClipBox.setSelectedId (s.scopeClip.load() != 0 ? 1 : 2, quiet);
    enforceScopeColours();

    gonioStyleBox.setSelectedId (juce::jlimit (0, 2, s.gonioStyle.load()) + 1, quiet);
    gonioViewBox.setSelectedId (juce::jlimit (0, 2, s.gonioView.load()) + 1, quiet);
    gonioPersistBox.setSelectedId (juce::jlimit (0, 2, s.gonioPersist.load()) + 1, quiet);
    gonioSchemeBox.setSelectedId (juce::jlimit (0, numSchemes - 1, s.gonioScheme.load()) + 1, quiet);
    anaSchemeBox.setSelectedId (juce::jlimit (0, numSchemes, s.anaScheme.load()) + 1, quiet);
    scopeSchemeBox.setSelectedId (juce::jlimit (0, numSchemes - 1, s.scopeScheme.load()) + 1, quiet);
    gonioGainBox.setSelectedId (juce::jlimit (0, 4, s.gonioGain.load()) + 1, quiet);
    swatchesGonio.setSelectedFromColour (juce::Colour (s.gonioColour.load()));
    corrSpeedBox.setSelectedId (juce::jlimit (0, 2, s.corrSpeed.load()) + 1, quiet);
    corrSchemeBox.setSelectedId (juce::jlimit (0, numSchemes - 1, s.corrScheme.load()) + 1, quiet);
    swatchesCorrNeg.setSelectedFromColour (juce::Colour (s.corrColourNeg.load()));
    swatchesCorrPos.setSelectedFromColour (juce::Colour (s.corrColourPos.load()));

    anaSmoothBox.setSelectedId (juce::jlimit (0, 3, s.anaSmoothing.load()) + 1, quiet);
    anaResolutionBox.setSelectedId (juce::jlimit (0, 2, s.anaResolution.load()) + 1, quiet);
    anaPeakBox.setSelectedId (juce::jlimit (0, 4, s.anaPeak.load()) + 1, quiet);
    anaFillBox.setSelectedId (s.anaFill.load() != 0 ? 1 : 2, quiet);
    anaSourceBox.setSelectedId (juce::jlimit (0, 3, s.anaSource.load()) + 1, quiet);
    anaSlopeBox.setSelectedId (juce::jlimit (0, 3, s.anaSlope.load()) + 1, quiet);
    anaAverageBox.setSelectedId (juce::jlimit (0, 2, s.anaAverage.load()) + 1, quiet);
    swatchesAna.setSelectedFromColour (juce::Colour (s.anaColour.load()));

    loudTargetBox.setSelectedId (juce::jlimit (0, 5, s.loudTarget.load()) + 1, quiet);
    loudRangeBox.setSelectedId (juce::jlimit (0, 2, s.loudRange.load()) + 1, quiet);
    loudSchemeBox.setSelectedId (juce::jlimit (0, numSchemes - 1, s.loudScheme.load()) + 1, quiet);
    swatchesLoudLow.setSelectedFromColour (juce::Colour (s.loudColourLow.load()));
    swatchesLoudTarget.setSelectedFromColour (juce::Colour (s.loudColourTarget.load()));
    swatchesLoudOver.setSelectedFromColour (juce::Colour (s.loudColourOver.load()));

    maxMomentary = -120.0f;
    repaint();
}

// ---------------------------------------------------------------- presets

namespace
{
    struct FactoryPreset { const char* name; std::initializer_list<std::pair<const char*, const char*>> values; };

    // a preset only lists what is different from the default look; everything else goes back to the default
    const std::initializer_list<FactoryPreset> factoryPresets =
    {
        { "Default", {} },
        { "Insight", { { "colourMap", "9" }, { "background", "1" }, { "sharpness", "2" }, { "colourBoost", "2" } } },
        { "Neon Night", { { "colourMap", "3" }, { "background", "2" }, { "anaColour", "ff3ad0ff" }, { "scopeColour", "ff3ad0ff" },
                          { "scopeColourSide", "ffff4fb8" }, { "gonioColour", "ff3ad0ff" }, { "corrScheme", "1" }, { "loudScheme", "1" },
                          { "anaScheme", "1" }, { "scopeScheme", "1" }, { "gonioScheme", "1" } } },
        { "Sunset", { { "colourMap", "1" }, { "background", "3" }, { "anaColour", "ffff9a3c" }, { "scopeColour", "ffff9a3c" },
                      { "scopeColourSide", "ff8a5cff" }, { "gonioColour", "ffff9a3c" }, { "corrScheme", "2" }, { "loudScheme", "2" },
                      { "anaScheme", "2" }, { "scopeScheme", "2" }, { "gonioScheme", "2" } } },
        { "Clean Mono", { { "colourMap", "7" }, { "background", "1" }, { "anaColour", "ffffffff" }, { "scopeColour", "ffe8e8e8" },
                          { "scopeColourSide", "ff8a8a8a" }, { "gonioColour", "ffffffff" }, { "corrScheme", "3" },
                          { "corrColourNeg", "ff9a9a9a" }, { "corrColourPos", "ffffffff" }, { "loudScheme", "3" },
                          { "loudColourLow", "ff6a6a6a" }, { "loudColourTarget", "ffffffff" }, { "loudColourOver", "ffff4d4d" },
                          { "signatureColourMode", "1" }, { "anaScheme", "3" }, { "scopeScheme", "3" }, { "gonioScheme", "3" } } },
        { "Mastering", { { "fftSizeIndex", "2" }, { "anaSmoothing", "2" }, { "range", "1" }, { "speed", "0" },
                         { "loudTarget", "3" }, { "loudRange", "1" } } },
        { "Kick and Bass", { { "fftSizeIndex", "3" }, { "anaSmoothing", "1" }, { "anaResolution", "2" }, { "spectroZoom", "1" }, { "scopeTime", "8" }, { "speed", "1" } } }
    };
}

juce::File ParallaxEditor::presetFolder()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
               .getChildFile ("Mugen").getChildFile ("Mugen Parallax").getChildFile ("Presets");
}

void ParallaxEditor::applyPreset (const juce::XmlElement& xml)
{
    audioProcessor.applySettingsXml (xml, false);        // the sections that are on or off stay as they are
    syncControlsFromSettings();
}

void ParallaxEditor::askPresetName()
{
    auto* window = new juce::AlertWindow ("Save preset", "Name of the preset:", juce::MessageBoxIconType::NoIcon, this);
    window->addTextEditor ("name", "My preset");
    window->addButton ("Save", 1, juce::KeyPress (juce::KeyPress::returnKey));
    window->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::Component::SafePointer<ParallaxEditor> safeThis (this);

    window->enterModalState (true, juce::ModalCallbackFunction::create ([safeThis, window] (int result)
    {
        if (result != 1 || safeThis == nullptr)
            return;

        const auto name = window->getTextEditorContents ("name").trim();

        if (name.isEmpty())
            return;

        const auto folder = presetFolder();
        folder.createDirectory();

        auto xml = safeThis->audioProcessor.createSettingsXml();
        xml.setAttribute ("presetName", name);
        xml.writeTo (folder.getChildFile (juce::File::createLegalFileName (name) + ".xml"));
    }), true);
}

void ParallaxEditor::showPresetMenu()
{
    juce::PopupMenu menu;

    menu.addSectionHeader ("Factory presets");
    int id = 1;
    for (const auto& preset : factoryPresets)
        menu.addItem (id++, preset.name);

    juce::Array<juce::File> userFiles;
    presetFolder().findChildFiles (userFiles, juce::File::findFiles, false, "*.xml");
    userFiles.sort();

    if (userFiles.size() > 0)
    {
        menu.addSeparator();
        menu.addSectionHeader ("My presets");

        for (int i = 0; i < userFiles.size(); ++i)
            menu.addItem (1000 + i, userFiles[i].getFileNameWithoutExtension());
    }

    menu.addSeparator();
    menu.addItem (3000, "Save current settings as a preset...");
    menu.addItem (3100, "Export settings to a file...");
    menu.addItem (3101, "Import settings from a file...");

    if (userFiles.size() > 0)
    {
        juce::PopupMenu removeMenu;
        for (int i = 0; i < userFiles.size(); ++i)
            removeMenu.addItem (2000 + i, userFiles[i].getFileNameWithoutExtension());

        menu.addSubMenu ("Delete a preset", removeMenu);
    }

    juce::Component::SafePointer<ParallaxEditor> safeThis (this);

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&presetsButton),
                        [safeThis, userFiles] (int choice)
    {
        if (safeThis == nullptr || choice == 0)
            return;

        if (choice >= 1 && choice < 1000)
        {
            int index = 1;
            for (const auto& preset : factoryPresets)
            {
                if (index++ == choice)
                {
                    juce::XmlElement xml ("MugenParallaxSettings");
                    for (const auto& pair : preset.values)
                        xml.setAttribute (pair.first, pair.second);

                    safeThis->applyPreset (xml);
                    break;
                }
            }
        }
        else if (choice >= 1000 && choice < 2000)
        {
            if (auto xml = juce::XmlDocument::parse (userFiles[choice - 1000]))
                if (xml->hasTagName ("MugenParallaxSettings"))
                    safeThis->applyPreset (*xml);
        }
        else if (choice >= 2000 && choice < 3000)
        {
            userFiles[choice - 2000].deleteFile();
        }
        else if (choice == 3000)
        {
            safeThis->askPresetName();
        }
        else if (choice == 3100)
        {
            safeThis->exportSettings();
        }
        else if (choice == 3101)
        {
            safeThis->importSettings();
        }
    });
}

// Shows the controls of the current page of the settings panel (or hides everything)
void ParallaxEditor::updatePanelVisibility()
{
    const bool open = settingsButton.getToggleState();

    auto show = [] (std::initializer_list<juce::Component*> list, bool visible)
    {
        for (auto* c : list)
            c->setVisible (visible);
    };

    show ({ &tabLook, &tabSpectro, &tabScope, &tabPhase, &tabAnalyzer, &tabLoudness }, false);   // not used any more: every card has its own gear

    // the Reset button of the loudness column would show through the settings panel
    updateLoudnessControls();

    show ({ &backgroundBox, &signatureStyleBox, &signatureColourBox, &swatchesSignature }, open && panelPage == 0);

    show ({ &spectroZoomBox, &colourMapBox, &swatchesCustom, &floorBox, &sharpnessBox, &boostBox, &fftBox, &speedBox, &rangeBox, &tiltBox },
          open && panelPage == 1);

    show ({ &scopeToneSlider, &scopeToneCyclesBox }, open && panelPage == 2 && toneSelected());
    show ({ &scopeTriggerBox, &scopeTimeBox, &scopeFilterBox, &scopeChannelBox, &scopeGainSlider, &scopeClipBox, &autoAlignButton, &thicknessSlider, &scopeGlowSlider, &scopeColourModeBox, &scopeSchemeBox, &scopeSaveImageButton }, open && panelPage == 2);

    show ({ &gonioStyleBox, &gonioGainBox, &gonioViewBox, &gonioPersistBox, &gonioSchemeBox },
          open && panelPage == 3);

    show ({ &corrSpeedBox, &corrSchemeBox }, open && panelPage == 6);

    show ({ &anaSmoothBox, &anaResolutionBox, &anaPeakBox, &anaFillBox, &anaSchemeBox, &thicknessSliderB, &swatchesAna, &anaRefSaveButton, &anaRefClearButton, &anaSlopeBox, &anaAverageBox, &anaAvgResetButton, &anaSourceBox }, open && panelPage == 4);

    show ({ &loudTargetBox, &loudRangeBox, &loudSchemeBox },
          open && panelPage == 5);

    resized();
    repaint();
}

// Opens the settings of one card (page 0 = global look); a second click on the same gear closes the panel
void ParallaxEditor::openSection (int page)
{
    const bool same = settingsButton.getToggleState() && panelPage == page;

    panelPage = page;
    settingsButton.setToggleState (! same, juce::dontSendNotification);
    updatePanelVisibility();
}

void ParallaxEditor::closePanel()
{
    if (! settingsButton.getToggleState())
        return;

    settingsButton.setToggleState (false, juce::dontSendNotification);
    updatePanelVisibility();
}

// a click on an empty place of the window closes the settings panel
void ParallaxEditor::mouseDown (const juce::MouseEvent& e)
{
    panAnchorStart = scopeViewStart;

    // drag on the scope: measure (time, frequency, note and level between two points)
    {
        const auto plot = getScopePlotBounds();
        const bool overPanel = settingsButton.getToggleState() && panelBounds.contains (e.getPosition());

        measuring = ! overPanel && audioProcessor.settings.showScope.load() && ! e.mods.isCommandDown() && plot.contains (e.position);

        if (measuring)
        {
            measureStart = measureEnd = e.position;
            measureActive = false;
        }
    }

    if (settingsButton.getToggleState() && ! panelBounds.contains (e.getPosition()))
        closePanel();
}

// gears: top-right corner of each visible card (hidden while the panel would cover them)
void ParallaxEditor::updateGearButtons()
{
    const auto& s = audioProcessor.settings;
    const bool open = settingsButton.getToggleState();

    struct Item { CardGear* gear; juce::Rectangle<float> card; bool on; int page; };

    const Item items[] = {
        { &gearAnalyzer, getAnalyzerBounds(), s.showAnalyzer.load(), 4 },
        { &gearSpectro, getPlotBounds(), s.showSpectrogram.load(), 1 },
        { &gearScope, getScopeBounds(), s.showScope.load(), 2 },
        { &gearPhase, getGoniometerBounds(), s.showPhase.load(), 3 },
        { &gearCorrelation, getCorrelationBounds(), s.showPhase.load(), 6 },
        { &gearLoudness, getLoudnessColumn(), s.showLoudness.load(), 5 } };

    for (const auto& item : items)
    {
        const bool valid = item.on && ! item.card.isEmpty();
        const auto bounds = juce::Rectangle<int> ((int) item.card.getRight() - 30, (int) item.card.getY() + 6, 22, 22);

        item.gear->setBounds (bounds);
        item.gear->setToggleState (open && panelPage == item.page, juce::dontSendNotification);
        item.gear->setVisible (valid && ! (open && panelBounds.intersects (bounds)));
        item.gear->toFront (false);
    }
}

// ---------------------------------------------------------------- layout

juce::Rectangle<float> ParallaxEditor::getContentBounds() const
{
    auto bounds = getLocalBounds().toFloat();
    bounds.removeFromTop (32.0f);
    return bounds;
}

// everything except the phase and loudness columns
juce::Rectangle<float> ParallaxEditor::getMainArea() const
{
    auto area = getContentBounds();

    if (audioProcessor.settings.showLoudness.load())
        area.removeFromRight (loudnessColumnWidth);

    if (audioProcessor.settings.showPhase.load())
        area.removeFromRight (phaseColumnWidth);

    return area;
}

// the main area is shared by the analyzer (top), the spectrogram (middle) and the scope (bottom)
ParallaxEditor::Rows ParallaxEditor::computeRows() const
{
    const auto& s = audioProcessor.settings;
    const auto main = getMainArea();

    const bool showA = s.showAnalyzer.load();
    const bool showS = s.showSpectrogram.load();
    const bool showC = s.showScope.load();

    const float wA = showA ? 1.0f : 0.0f;
    const float wS = showS ? 1.25f : 0.0f;
    const float wC = showC ? 0.85f : 0.0f;
    const float total = wA + wS + wC;

    Rows rows;
    if (total <= 0.0f)
        return rows;

    auto area = main;
    const float height = main.getHeight();
    int remaining = (showA ? 1 : 0) + (showS ? 1 : 0) + (showC ? 1 : 0);

    auto take = [&] (float weight)
    {
        --remaining;
        return remaining == 0 ? area : area.removeFromTop (height * weight / total);
    };

    if (showA) rows.analyzer = take (wA);
    if (showS) rows.spectrogram = take (wS);
    if (showC) rows.scope = take (wC);

    return rows;
}

juce::Rectangle<float> ParallaxEditor::getSpectrogramArea() const
{
    return computeRows().spectrogram;
}

// the part of the spectrogram area that holds the picture (labels live in the margins)
juce::Rectangle<float> ParallaxEditor::getPlotBounds() const
{
    const auto area = getSpectrogramArea();

    if (area.isEmpty())
        return {};

    auto plot = area.reduced (10.0f);
    plot.removeFromLeft (34.0f);
    plot.removeFromBottom (18.0f);
    plot.removeFromRight (40.0f);
    return plot;
}

juce::Rectangle<float> ParallaxEditor::getAnalyzerArea() const
{
    return computeRows().analyzer;
}

juce::Rectangle<float> ParallaxEditor::getAnalyzerBounds() const
{
    const auto area = getAnalyzerArea();

    if (area.isEmpty())
        return {};

    auto plot = area.reduced (10.0f);
    plot.removeFromLeft (34.0f);
    plot.removeFromBottom (18.0f);
    plot.removeFromRight (40.0f);
    return plot;
}

juce::Rectangle<float> ParallaxEditor::getScopeBounds() const
{
    const auto& s = audioProcessor.settings;
    const auto area = computeRows().scope;

    if (area.isEmpty())
        return {};

    auto bounds = area.reduced (10.0f, 6.0f);

    if (s.showSpectrogram.load() || s.showAnalyzer.load())
    {
        bounds.removeFromLeft (34.0f);      // lines up with the pictures above
        bounds.removeFromRight (40.0f);
    }

    return bounds;
}

juce::Rectangle<float> ParallaxEditor::getLoudnessColumn() const
{
    if (! audioProcessor.settings.showLoudness.load())
        return {};

    auto content = getContentBounds();
    return content.removeFromRight (loudnessColumnWidth).reduced (4.0f, 6.0f);
}

juce::Rectangle<float> ParallaxEditor::getPhaseColumn() const
{
    if (! audioProcessor.settings.showPhase.load())
        return {};

    auto content = getContentBounds();

    if (audioProcessor.settings.showLoudness.load())
        content.removeFromRight (loudnessColumnWidth);

    return content.removeFromRight (phaseColumnWidth).reduced (4.0f, 6.0f);
}

juce::Rectangle<float> ParallaxEditor::getGoniometerBounds() const
{
    auto column = getPhaseColumn();

    if (column.isEmpty())
        return {};

    const float height = juce::jmax (150.0f, juce::jmin (column.getWidth(), column.getHeight() - 104.0f));
    return column.removeFromTop (height);
}

juce::Rectangle<float> ParallaxEditor::getCorrelationBounds() const
{
    auto column = getPhaseColumn();

    if (column.isEmpty())
        return {};

    const float height = juce::jmax (150.0f, juce::jmin (column.getWidth(), column.getHeight() - 104.0f));
    column.removeFromTop (height + 8.0f);
    return column;
}

// with only one analyzer on screen the window may shrink much more
void ParallaxEditor::updateResizeLimits()
{
    const auto& s = audioProcessor.settings;
    const int shown = (s.showSpectrogram.load() ? 1 : 0) + (s.showScope.load() ? 1 : 0) + (s.showPhase.load() ? 1 : 0)
                    + (s.showAnalyzer.load() ? 1 : 0) + (s.showLoudness.load() ? 1 : 0);

    if (shown == lastShownCount)
        return;

    lastShownCount = shown;
    const bool single = shown <= 1;
    minWidthNow = single ? 820 : 1000;
    minHeightNow = single ? 380 : 600;
    setResizeLimits (minWidthNow, minHeightNow, 2200, 1300);

    if (getWidth() < minWidthNow || getHeight() < minHeightNow)
        setSize (juce::jmax (getWidth(), minWidthNow), juce::jmax (getHeight(), minHeightNow));
}

void ParallaxEditor::resized()
{
    if (getWidth() >= minWidthNow && getHeight() >= minHeightNow)     // remember the size of the window
    {
        audioProcessor.settings.editorWidth = getWidth();
        audioProcessor.settings.editorHeight = getHeight();
    }

    presetsButton.setBounds (638, 6, 58, 22);

    settingsButton.setBounds (getWidth() - 116, 4, 106, 26);

    analyzerPill.setBounds (196, 6, 78, 22);
    spectrogramPill.setBounds (278, 6, 90, 22);
    scopePill.setBounds (372, 6, 56, 22);
    phasePill.setBounds (432, 6, 54, 22);
    loudnessPill.setBounds (490, 6, 76, 22);
    freezePill.setBounds (570, 6, 64, 22);

    {
        const auto l = makeLoudLayout (getLoudnessColumn());
        resetLoudnessButton.setBounds (l.resetButton);
        for (int i = 0; i < 3; ++i)
            loudModeButtons[i].setBounds (l.modeButtons[i]);
        loudGraphButton.setBounds (l.modeButtons[3]);
    }

    panelBounds = juce::Rectangle<int> (getWidth() - 290, 38, 280, 700);        // height is trimmed below

    auto inner = panelBounds.reduced (14, 12);
    inner.removeFromTop (26);                                                  // title

    panelLabels.clear();
    int pageBottom[7] = { 0, 0, 0, 0, 0, 0, 0 };

    auto label = [&] (juce::Rectangle<int>& column, int page, const char* text)
    {
        panelLabels.push_back ({ juce::String (text), column.removeFromTop (16), page });
    };

    // page 0: global look
    {
        auto col = inner;

        label (col, 0, "Window theme");
        backgroundBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 0, "Signature style");
        signatureStyleBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 0, "Signature color");
        signatureColourBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (4);
        swatchesSignature.setBounds (col.removeFromTop (24));
        pageBottom[0] = col.getY();
    }

    // page 1: spectrogram
    {
        auto col = inner;

        label (col, 1, "Zoom (frequency range)");
        spectroZoomBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 1, "Color map");
        colourMapBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (4);
        colourMapPreviewRect = col.removeFromTop (8);
        col.removeFromTop (8);

        label (col, 1, "Custom color (for the Custom map)");
        swatchesCustom.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 1, "Spectrogram background");
        floorBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 1, "Sharpness");
        sharpnessBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 1, "Color intensity");
        boostBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 1, "FFT size (spectrogram + analyzer)");
        fftBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 1, "Scroll speed");
        speedBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 1, "Range");
        rangeBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 1, "Tilt");
        tiltBox.setBounds (col.removeFromTop (24));
        pageBottom[1] = col.getY();
    }

    // page 2: scope
    {
        auto col = inner;

        label (col, 2, "Scope window");
        scopeTimeBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        if (toneSelected())
        {
            label (col, 2, "Tone (type Hz or a note: 55, 1.5k, A1)");
            auto row = col.removeFromTop (22);
            scopeToneCyclesBox.setBounds (row.removeFromRight (56));
            row.removeFromRight (4);
            scopeToneSlider.setBounds (row);
            col.removeFromTop (8);
        }

        {
            auto row = col.removeFromTop (16 + 24 + 8);
            auto left = row.removeFromLeft (row.getWidth() / 2 - 4);
            row.removeFromLeft (8);

            label (left, 2, "Scope filter");
            scopeFilterBox.setBounds (left.removeFromTop (24));
            label (row, 2, "Clip marks");
            scopeClipBox.setBounds (row.removeFromTop (24));
        }

        label (col, 2, "Trigger (what keeps the picture still)");
        scopeTriggerBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 2, "Channels");
        scopeChannelBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 2, "Scope gain (picture only)");
        scopeGainSlider.setBounds (col.removeFromTop (22));
        col.removeFromTop (8);

        label (col, 2, "Auto-align (experimental; the Offset slider is on the scope bar)");
        autoAlignButton.setBounds (col.removeFromTop (22).removeFromLeft (60));
        col.removeFromTop (8);

        {
            auto row = col.removeFromTop (16 + 18 + 8);
            auto left = row.removeFromLeft (row.getWidth() / 2 - 4);
            row.removeFromLeft (8);

            label (left, 2, "Line thickness");
            thicknessSlider.setBounds (left.removeFromTop (18));
            label (row, 2, "Glow");
            scopeGlowSlider.setBounds (row.removeFromTop (18));
        }

        {
            auto row = col.removeFromTop (16 + 24 + 8);
            auto left = row.removeFromLeft (row.getWidth() / 2 - 4);
            row.removeFromLeft (8);

            label (left, 2, "Colour of the wave");
            scopeColourModeBox.setBounds (left.removeFromTop (24));
            label (row, 2, "Colour scheme");
            scopeSchemeBox.setBounds (row.removeFromTop (24));
        }

        scopeSaveImageButton.setBounds (col.getX(), col.getY(), 110, 22);
        col.removeFromTop (30);

        scopeHintRect = col.removeFromTop (44);
        pageBottom[2] = col.getY();
    }

    // page 3: goniometer and correlation
    {
        auto col = inner;

        {
            auto row = col.removeFromTop (16 + 24 + 8);
            auto left = row.removeFromLeft (row.getWidth() / 2 - 4);
            row.removeFromLeft (8);

            label (left, 3, "Goniometer view");
            gonioViewBox.setBounds (left.removeFromTop (24));
            label (row, 3, "Style");
            gonioStyleBox.setBounds (row.removeFromTop (24));
        }

        {
            auto row = col.removeFromTop (16 + 24 + 8);
            auto left = row.removeFromLeft (row.getWidth() / 2 - 4);
            row.removeFromLeft (8);

            label (left, 3, "Gain");
            gonioGainBox.setBounds (left.removeFromTop (24));
            label (row, 3, "Trail");
            gonioPersistBox.setBounds (row.removeFromTop (24));
        }

        label (col, 3, "Goniometer colours");
        gonioSchemeBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        pageBottom[3] = col.getY();
    }

    // page 6: correlation meter
    {
        auto col = inner;

        label (col, 6, "Correlation speed");
        corrSpeedBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 6, "Correlation colours");
        corrSchemeBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        pageBottom[6] = col.getY();
    }

    // page 4: spectrum analyzer
    {
        auto col = inner;

        label (col, 4, "Signal shown");
        anaSourceBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        {
            auto row = col.removeFromTop (16 + 24 + 8);
            auto left = row.removeFromLeft (row.getWidth() / 2 - 4);
            row.removeFromLeft (8);

            label (left, 4, "Smoothing");
            anaSmoothBox.setBounds (left.removeFromTop (24));
            label (row, 4, "Resolution");
            anaResolutionBox.setBounds (row.removeFromTop (24));
        }

        {
            auto row = col.removeFromTop (16 + 24 + 8);
            auto left = row.removeFromLeft (row.getWidth() / 2 - 4);
            row.removeFromLeft (8);

            label (left, 4, "Peak line");
            anaPeakBox.setBounds (left.removeFromTop (24));
            label (row, 4, "Under the curve");
            anaFillBox.setBounds (row.removeFromTop (24));
        }

        label (col, 4, "Slope (compensation, pivot at 1 kHz)");
        anaSlopeBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 4, "Long-term average (tonal balance)");
        anaAverageBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (4);
        anaAvgResetButton.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 4, "Line thickness");
        thicknessSliderB.setBounds (col.removeFromTop (18));
        col.removeFromTop (8);

        label (col, 4, "Curve colours");
        anaSchemeBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (4);
        swatchesAna.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 4, "Reference curve (compare with the live curve)");
        {
            auto row = col.removeFromTop (24);
            anaRefSaveButton.setBounds (row.removeFromLeft (row.getWidth() / 2 - 3));
            row.removeFromLeft (6);
            anaRefClearButton.setBounds (row);
        }
        pageBottom[4] = col.getY();
    }

    // page 5: loudness
    {
        auto col = inner;

        label (col, 5, "Target");
        loudTargetBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 5, "Meter range");
        loudRangeBox.setBounds (col.removeFromTop (24));
        col.removeFromTop (8);

        label (col, 5, "Meter colors");
        loudSchemeBox.setBounds (col.removeFromTop (24));
        pageBottom[5] = col.getY();
    }

    panelBounds.setHeight (pageBottom[juce::jlimit (0, 6, panelPage)] - panelBounds.getY() + 12);
    updateGearButtons();
    updateScopeBar();
}

void ParallaxEditor::setFrozen (bool shouldFreeze)
{
    frozen = shouldFreeze;

    if (frozen)
    {
        frozenHost = audioProcessor.getHostInfo();
        frozenAbs = audioProcessor.snapshotScope (snapLeft, snapRight, snapSide);
        snapValid = true;
        frozenSignatureValid = false;
    }
    else
    {
        snapValid = false;
        std::vector<float>().swap (snapLeft);
        std::vector<float>().swap (snapRight);
        std::vector<float>().swap (snapSide);
    }

    repaint();
}

// saves the scope card as a PNG (three times the size on screen, so it stays sharp)
void ParallaxEditor::saveScopeImage()
{
    const auto bounds = getScopeBounds();

    if (bounds.isEmpty())
    {
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon, "Scope image",
                                                "Turn the Scope on first, then save the picture.");
        return;
    }

    constexpr float scale = 3.0f;
    juce::Image image (juce::Image::ARGB, (int) std::ceil (bounds.getWidth() * scale), (int) std::ceil (bounds.getHeight() * scale), true);

    {
        juce::Graphics g (image);
        g.addTransform (juce::AffineTransform::scale (scale));
        exportingScope = true;                      // no control bar and no measurement in the picture
        drawScope (g, bounds.withZeroOrigin());
        exportingScope = false;
    }

    const auto start = juce::File::getSpecialLocation (juce::File::userPicturesDirectory).getChildFile ("Mugen Parallax scope.png");
    imageChooser = std::make_unique<juce::FileChooser> ("Save the scope as an image", start, "*.png");

    imageChooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                                   | juce::FileBrowserComponent::warnAboutOverwriting,
                               [image] (const juce::FileChooser& chooser)
    {
        auto file = chooser.getResult();

        if (file == juce::File())
            return;

        file = file.withFileExtension ("png");
        file.deleteFile();

        if (auto stream = std::unique_ptr<juce::FileOutputStream> (file.createOutputStream()))
        {
            juce::PNGImageFormat png;
            png.writeImageToStream (image, *stream);
        }
    });
}

bool ParallaxEditor::toneSelected() const
{
    return audioProcessor.settings.scopeTime.load() == toneOptionIndex;
}

// the part of the scope card where the picture is drawn (no bar, no strip with the numbers)
juce::Rectangle<float> ParallaxEditor::getScopePlotBounds() const
{
    auto bounds = getScopeBounds();

    if (bounds.isEmpty())
        return {};

    return bounds.withTrimmedBottom (scopeBarHeight).withTrimmedLeft (30.0f);
}

// places the mini bar at the bottom of the scope card (hidden when the card is small or the panel covers it)
void ParallaxEditor::updateScopeBar()
{
    const auto card = getScopeBounds();
    const bool wanted = audioProcessor.settings.showScope.load() && ! card.isEmpty() && card.getHeight() >= 120.0f && card.getWidth() >= 330.0f;
    scopeBarHeight = wanted ? 26.0f : 0.0f;

    auto bar = wanted ? card.withTop (card.getBottom() - scopeBarHeight).reduced (8.0f, 3.0f) : juce::Rectangle<float>();
    const bool covered = wanted && settingsButton.getToggleState() && panelBounds.toFloat().intersects (bar);
    const bool visible = wanted && ! covered;

    juce::Component* all[] = { &barLeft, &barRight, &barMono, &barStereo, &barDelta, &barWindowBox, &barGainSlider, &scopeOffsetSlider };

    if (! wanted)
    {
        for (auto* comp : all)
            comp->setVisible (false);

        return;
    }

    auto place = bar.toNearestInt();
    barLeft.setBounds (place.removeFromLeft (28));   place.removeFromLeft (3);
    barRight.setBounds (place.removeFromLeft (28));  place.removeFromLeft (3);
    barMono.setBounds (place.removeFromLeft (28));   place.removeFromLeft (3);
    barStereo.setBounds (place.removeFromLeft (44)); place.removeFromLeft (10);
    barDelta.setBounds (place.removeFromLeft (46));  place.removeFromLeft (10);
    barWindowBox.setBounds (place.removeFromLeft (118)); place.removeFromLeft (10);
    const int each = (place.getWidth() - 8) / 2;
    const bool bothFit = each >= 120;
    barGainSlider.setBounds (place.removeFromLeft (bothFit ? juce::jmin (190, each) : juce::jmin (190, place.getWidth())));
    place.removeFromLeft (8);
    scopeOffsetSlider.setBounds (place.removeFromLeft (juce::jmin (190, place.getWidth())));

    const bool gainFits = barGainSlider.getWidth() >= 120;
    const bool offsetFits = scopeOffsetSlider.getWidth() >= 120;

    for (auto* comp : all)
        comp->setVisible (visible);

    barGainSlider.setVisible (visible && gainFits);
    scopeOffsetSlider.setVisible (visible && offsetFits);
    syncScopeBar();
}

void ParallaxEditor::syncScopeBar()
{
    const auto& s = audioProcessor.settings;
    const int channel = s.scopeChannel.load();

    barLeft.setToggleState (channel == 0, juce::dontSendNotification);
    barRight.setToggleState (channel == 1, juce::dontSendNotification);
    barMono.setToggleState (channel == 2, juce::dontSendNotification);
    barStereo.setToggleState (channel >= 3, juce::dontSendNotification);
    barStereo.setButtonText (channel == 3 ? "L/R 2" : (channel == 4 ? "L/R 1" : "L/R"));

    const bool sideOn = audioProcessor.isSidechainActive();
    barDelta.setToggleState (s.scopeDelta.load() != 0 && sideOn, juce::dontSendNotification);
    barDelta.setEnabled (sideOn);

    if (barWindowBox.getSelectedId() != s.scopeTime.load() + 1 && ! barWindowBox.isPopupActive())
        barWindowBox.setSelectedId (s.scopeTime.load() + 1, juce::dontSendNotification);

    if (! barGainSlider.isMouseButtonDown() && std::abs (barGainSlider.getValue() - (double) s.scopeGainDb.load()) > 0.05)
        barGainSlider.setValue ((double) s.scopeGainDb.load(), juce::dontSendNotification);

    if (! scopeOffsetSlider.isMouseButtonDown() && std::abs (scopeOffsetSlider.getValue() - (double) s.scopeOffsetMs.load()) > 0.05)
        scopeOffsetSlider.setValue ((double) s.scopeOffsetMs.load(), juce::dontSendNotification);
}

// ---- settings in a file (to move a setup between computers or to share it)
void ParallaxEditor::exportSettings()
{
    const auto start = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("Mugen Parallax settings.mugenparallax");
    settingsChooser = std::make_unique<juce::FileChooser> ("Save the settings to a file", start, "*.mugenparallax");

    juce::Component::SafePointer<ParallaxEditor> safeThis (this);

    settingsChooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                                      | juce::FileBrowserComponent::warnAboutOverwriting,
                                  [safeThis] (const juce::FileChooser& chooser)
    {
        auto file = chooser.getResult();

        if (file == juce::File() || safeThis == nullptr)
            return;

        file = file.withFileExtension ("mugenparallax");
        auto xml = safeThis->audioProcessor.createSettingsXml();
        xml.writeTo (file);
    });
}

void ParallaxEditor::importSettings()
{
    const auto start = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);
    settingsChooser = std::make_unique<juce::FileChooser> ("Choose a settings file", start, "*.mugenparallax;*.xml");

    juce::Component::SafePointer<ParallaxEditor> safeThis (this);

    settingsChooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                  [safeThis] (const juce::FileChooser& chooser)
    {
        const auto file = chooser.getResult();

        if (file == juce::File() || safeThis == nullptr)
            return;

        // check the file before changing anything
        auto xml = juce::XmlDocument::parse (file);

        if (xml == nullptr || ! xml->hasTagName ("MugenParallaxSettings"))
        {
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Import settings",
                                                    "This file is not a Mugen Parallax settings file. Nothing was changed.");
            return;
        }

        safeThis->audioProcessor.applySettingsXml (*xml, true);
        safeThis->syncControlsFromSettings();
        safeThis->resized();
        safeThis->repaint();
    });
}

// ---------------------------------------------------------------- mouse

// wheel over the scope: zoom in on the point under the mouse (up to 64x)
void ParallaxEditor::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    const auto bounds = getScopePlotBounds().withLeft (getScopeBounds().getX());
    const bool overPanel = settingsButton.getToggleState() && panelBounds.contains (e.getPosition());

    if (bounds.isEmpty() || ! audioProcessor.settings.showScope.load() || ! bounds.contains (e.position) || overPanel)
    {
        Component::mouseWheelMove (e, wheel);
        return;
    }

    const auto plot = bounds.withTrimmedLeft (30.0f);
    const float p = juce::jlimit (0.0f, 1.0f, (e.position.x - plot.getX()) / juce::jmax (1.0f, plot.getWidth()));
    const float z1 = scopeZoom;
    const float z2 = juce::jlimit (1.0f, 64.0f, z1 * std::exp (wheel.deltaY * 3.0f));

    if (z2 <= 1.001f)
    {
        scopeZoom = 1.0f;
        scopeViewStart = 0.0f;
    }
    else
    {
        const float under = scopeViewStart + p / z1;                     // the moment under the mouse (0 ... 1 of the window)
        scopeZoom = z2;
        scopeViewStart = juce::jlimit (0.0f, 1.0f - 1.0f / z2, under - p / z2);
    }
}

void ParallaxEditor::mouseMove (const juce::MouseEvent& e)
{
    const bool overPanel = settingsButton.getToggleState() && panelBounds.contains (e.getPosition());
    const bool wasActive = hoverActive;

    hoverPos = e.position;
    hoverActive = getPlotBounds().contains (e.position) && ! overPanel;


    const bool wasAnalyzer = hoverAnalyzer;
    hoverAnalyzer = getAnalyzerBounds().contains (e.position) && ! overPanel;

    if (hoverActive && ! wasActive)
        lastReadoutX = -1.0f;

    if (hoverAnalyzer && ! wasAnalyzer)
        anaLastX = -1.0f;

    setMouseCursor ((hoverActive || hoverAnalyzer) ? juce::MouseCursor::CrosshairCursor : juce::MouseCursor::NormalCursor);
}

void ParallaxEditor::mouseDrag (const juce::MouseEvent& e)
{
    // Cmd-drag (Ctrl-drag on Windows) on the scope: move the zoomed part left and right
    if (e.mods.isCommandDown() && scopeZoom > 1.001f && getScopeBounds().contains (e.getMouseDownPosition().toFloat()))
    {
        const auto plot = getScopeBounds().withTrimmedLeft (30.0f);
        const float moved = (float) e.getOffsetFromDragStart().x / juce::jmax (1.0f, plot.getWidth());
        scopeViewStart = juce::jlimit (0.0f, 1.0f - 1.0f / scopeZoom, panAnchorStart - moved / scopeZoom);
        return;
    }

    if (measuring)
    {
        const auto plot = getScopePlotBounds();
        measureEnd = { juce::jlimit (plot.getX(), plot.getRight(), e.position.x), juce::jlimit (plot.getY(), plot.getBottom(), e.position.y) };
        measureActive = measureStart.getDistanceFrom (measureEnd) > 3.0f;
        repaint (getScopeBounds().toNearestInt());
        return;
    }

    mouseMove (e);
}

void ParallaxEditor::mouseUp (const juce::MouseEvent& e)
{
    juce::ignoreUnused (e);

    // a click without dragging clears the measurement
    if (measuring && measureStart.getDistanceFrom (measureEnd) <= 3.0f)
    {
        measureActive = false;
        repaint (getScopeBounds().toNearestInt());
    }

    measuring = false;
}

// double-click on the analyzer: clears the peak line
void ParallaxEditor::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (getScopeBounds().contains (e.position) && audioProcessor.settings.showScope.load())
    {
        scopeZoom = 1.0f;
        scopeViewStart = 0.0f;
        measureActive = false;
    }

    if (getAnalyzerBounds().contains (e.position))
    {
        anaPeakDb.fill (floorDb);
        anaHold.fill (0);
        anaAvgCount = 0.0;
    }
}

void ParallaxEditor::mouseExit (const juce::MouseEvent&)
{
    titleTarget = { 0.0f, 0.0f };
    hoverActive = false;
    hoverAnalyzer = false;
    lastReadoutX = -1.0f;
    setMouseCursor (juce::MouseCursor::NormalCursor);
}

// ---------------------------------------------------------------- analysis

// FFT -> dB per bin
void ParallaxEditor::computeLevels (const float* samples)
{
    std::copy (samples, samples + fftSize, fftData.begin());
    std::fill (fftData.begin() + fftSize, fftData.begin() + 2 * fftSize, 0.0f);

    window->multiplyWithWindowingTable (fftData.data(), (size_t) fftSize);
    fft->performFrequencyOnlyForwardTransform (fftData.data());

    const float scale = 4.0f / (float) fftSize;

    for (int i = 0; i < numBins; ++i)
        levels[(size_t) i] = juce::Decibels::gainToDecibels (fftData[(size_t) i] * scale, floorDb);
}

// Level (in dB) for a frequency range, including the tilt setting
float ParallaxEditor::levelAt (const Spectrum& data, float f0, float f1, float binHz, float tiltDbPerOctave) const
{
    const float b0 = f0 / binHz;
    const float b1 = f1 / binHz;
    float m;

    if (b1 - b0 < 1.0f)
    {
        // low frequencies: several rows per bin -> interpolate
        const float b = juce::jlimit (0.0f, (float) (numBins - 2), 0.5f * (b0 + b1));
        const int i = (int) b;
        const float frac = b - (float) i;
        m = data[(size_t) i] * (1.0f - frac) + data[(size_t) i + 1] * frac;
    }
    else
    {
        // high frequencies: several bins per row -> keep the largest
        const int lo = juce::jlimit (0, numBins - 1, (int) std::ceil (b0));
        const int hi = juce::jlimit (0, numBins - 1, (int) std::floor (b1));

        m = floorDb;
        for (int i = lo; i <= hi; ++i)
            m = std::max (m, data[(size_t) i]);
    }

    return m + tiltDbPerOctave * std::log2 (std::sqrt (f0 * f1) / 1000.0f);
}

// The colour for each level comes from a table of 256 colours
void ParallaxEditor::rebuildColourLut()
{
    const auto& s = audioProcessor.settings;

    lutMap = s.colourMap.load();
    lutCustom = s.customColour.load();
    lutFloor = s.floorStyle.load();
    lutSharp = s.sharpness.load();
    lutBoost = juce::jlimit (0, 2, s.colourBoost.load());

    for (size_t i = 0; i < colourLut.size(); ++i)
    {
        const float t = (float) i / 255.0f;
        // colour intensity: lift the quiet colours and make them richer, so the colours stand out
        auto c = colourMapSample (lutMap, juce::Colour (lutCustom), std::pow (t, boostGamma[lutBoost]));

        if (lutBoost > 0)
            c = juce::Colour::fromHSV (c.getHue(), juce::jmin (1.0f, c.getSaturation() * boostSaturation[lutBoost]),
                                       c.getBrightness(), 1.0f);

        // pure black floor: where there is no sound the picture fades to true black, whatever the colour map
        if (lutFloor != 0)
        {
            const float u = juce::jlimit (0.0f, 1.0f, t / 0.07f);
            c = juce::Colours::black.interpolatedWith (c, u * u * (3.0f - 2.0f * u));
        }

        colourLut[i] = c;
    }
}

// Colours the whole picture again from the stored dB values (when the colour map or the range changes)
void ParallaxEditor::repaintSpectrogramFromLevels()
{
    const int rangeIndex = juce::jlimit (0, 2, audioProcessor.settings.range.load());
    const float displayMinDb = rangeTable[rangeIndex];
    lutRange = rangeIndex;

    juce::Image::BitmapData data (spectrogramImage, juce::Image::BitmapData::writeOnly);

    for (int c = 0; c < spectrogramCols; ++c)
    {
        for (int r = 0; r < spectrogramRows; ++r)
        {
            const float t = displayValue (c, r, displayMinDb);
            data.setPixelColour (c, r, colourLut[(size_t) (t * 255.0f + 0.5f)]);
        }
    }
}

// Brightness (0..1) of one cell of the picture. Sharpness boosts the difference between a cell and its
// neighbours along the frequency axis (like an unsharp mask), so thin lines and peaks look crisper.
float ParallaxEditor::displayValue (int col, int row, float displayMinDb) const
{
    const int sharp = juce::jlimit (0, 3, audioProcessor.settings.sharpness.load());
    const size_t base = (size_t) col * (size_t) spectrogramRows;

    float db = spectrogramLevels[base + (size_t) row];

    if (sharp > 0)
    {
        const float up   = spectrogramLevels[base + (size_t) juce::jmax (0, row - 1)];
        const float down = spectrogramLevels[base + (size_t) juce::jmin (spectrogramRows - 1, row + 1)];
        db += sharpAmount[sharp] * (db - 0.5f * (up + down));
    }

    float t = juce::jlimit (0.0f, 1.0f, (db - displayMinDb) / (maxDb - displayMinDb));

    if (sharp > 0)
        t += sharpContrast[sharp] * (t * t * (3.0f - 2.0f * t) - t);

    return juce::jlimit (0.0f, 1.0f, t);
}

// frequency range shown by the spectrogram (zoom setting)
void ParallaxEditor::getZoomRange (float& low, float& high) const
{
    const int z = juce::jlimit (0, 4, audioProcessor.settings.spectroZoom.load());
    low = zoomLow[z];
    high = zoomHigh[z];
}

// the part of the stored picture (rows, 0 = highest frequency) that holds the zoomed range
void ParallaxEditor::getZoomSource (int& top, int& height) const
{
    float low, high;
    getZoomRange (low, high);

    const float span = std::log (maxFreq / minFreq);
    const float rows = (float) spectrogramRows;
    const int rowHigh = juce::jlimit (0, spectrogramRows - 16, (int) std::lround (rows * (1.0f - std::log (high / minFreq) / span)));
    const int rowLow  = juce::jlimit (rowHigh + 16, spectrogramRows, (int) std::lround (rows * (1.0f - std::log (low / minFreq) / span)));

    top = rowHigh;
    height = rowLow - rowHigh;
}

// Adds one column (the latest analysis) to the picture. Row 0 is the highest frequency.
void ParallaxEditor::addSpectrogramColumn()
{
    const float displayMinDb = rangeTable[juce::jlimit (0, 2, audioProcessor.settings.range.load())];
    const float binHz = (float) (audioProcessor.getCurrentSampleRate() / (double) fftSize);
    const float ratio = maxFreq / minFreq;

    // 1) the real dB values of this column (these are what the hover readout shows)
    for (int r = 0; r < spectrogramRows; ++r)
    {
        const float fTop    = minFreq * std::pow (ratio, (float) (spectrogramRows - r) / (float) spectrogramRows);
        const float fBottom = minFreq * std::pow (ratio, (float) (spectrogramRows - r - 1) / (float) spectrogramRows);

        spectrogramLevels[(size_t) spectrogramWriteCol * (size_t) spectrogramRows + (size_t) r] = levelAt (levels, fBottom, fTop, binHz, tiltTable[juce::jlimit (0, 2, audioProcessor.settings.tilt.load())]);
    }

    // 2) the colours (with the sharpness setting applied)
    juce::Image::BitmapData data (spectrogramImage, spectrogramWriteCol, 0, 1, spectrogramRows,
                                  juce::Image::BitmapData::writeOnly);

    for (int r = 0; r < spectrogramRows; ++r)
    {
        const float t = displayValue (spectrogramWriteCol, r, displayMinDb);
        data.setPixelColour (0, r, colourLut[(size_t) (t * 255.0f + 0.5f)]);
    }

    spectrogramWriteCol = (spectrogramWriteCol + 1) % spectrogramCols;
}

// Scope: the input (bass) and the sidechain (kick), shown as the real samples. With a note length
// (1/4, 1/8 ...) and the DAW playing, the window is placed on the exact beat grid: the sample that
// plays on the beat is drawn exactly on the beat line. Otherwise the window is aligned on a rising
// zero crossing so it stays still. An optional low-pass filter is applied without any delay.
// ---- Auto-align ---------------------------------------------------------------------------------
// Goal: the kick (and the bass) starts exactly at the left edge of the picture, on the first beat.
// 1) When the DAW starts playing, the first kick that arrives is found and the picture is moved so that kick is the start
//    (any amount: a fraction of a beat for latency, or whole beats when the sound starts later than the grid).
// 2) While it plays, the delay of the kick against every beat line is measured (up to half a beat) and followed, so the
//    start stays on the kick when plugins with latency are added.

// the sidechain (the kick alone) if it carries signal, otherwise the mono sum
int ParallaxEditor::autoSourceRing (int64_t nowAbs, double fs, bool sideActive) const
{
    if (sideActive)
    {
        float peak = 0.0f;
        const int64_t span = (int64_t) std::llround (0.5 * fs);

        for (int64_t i = 0; i < span; i += 16)
            peak = std::max (peak, std::abs (audioProcessor.readScopeSample (1, nowAbs - 1 - i)));

        if (peak > 0.003f)
            return 1;
    }

    return 0;
}

// First strong attack since the DAW started: sets the whole-beat shift and the fraction of a beat
bool ParallaxEditor::findFirstKick (int64_t nowAbs, double nowPpq, double samplesPerQuarter, double fs, bool sideActive,
                                    double quarters, double bpm)
{
    auto ms = [&] (double v) { return (int64_t) std::llround (v * 0.001 * fs); };

    const int64_t settle = ms (20.0);
    const int64_t from = autoScanStart - settle;
    const int64_t total = nowAbs - from;

    if (total > ms (14000.0) || nowAbs > autoDeadline)
    {
        autoPending = false;                                   // nothing clear came: leave the picture as it is
        return false;
    }

    if (from < 0 || total < ms (150.0))
        return false;

    const int ring = autoSourceRing (nowAbs, fs, sideActive);
    const float coefficient = 1.0f - std::exp (-juce::MathConstants<float>::twoPi * 300.0f / (float) fs);

    std::vector<float> envelope ((size_t) total);
    float e = 0.0f, loudest = 0.0f;

    for (int64_t i = 0; i < total; ++i)
    {
        e += coefficient * (std::abs (audioProcessor.readScopeSample (ring, from + i)) - e);
        envelope[(size_t) i] = e;

        if (i >= settle)
            loudest = std::max (loudest, e);
    }

    if (loudest < 0.02f)
        return false;                                          // still silent: wait

    int64_t crossing = -1;
    for (int64_t i = settle; i < total; ++i)
    {
        if (envelope[(size_t) i] >= 0.3f * loudest)
        {
            crossing = i;
            break;
        }
    }

    if (crossing < 0 || total - crossing < ms (120.0))
        return false;                                          // wait until the attack is over, so the level is the real one

    // the attack starts where the envelope was still below 10% of this level
    const float level = envelope[(size_t) crossing];
    int64_t onset = crossing;
    while (onset > settle && envelope[(size_t) (onset - 1)] > 0.1f * level)
        --onset;

    const int64_t onsetAbs = from + onset;
    const double onsetPpq = nowPpq - (double) (nowAbs - onsetAbs) / samplesPerQuarter;

    const double window = std::max (1.0, quarters);
    double phase = std::fmod (onsetPpq, window);               // beats from the start of the grid window to the kick
    if (phase < 0.0)
        phase += window;

    double beats = std::round (phase);
    const double fraction = phase - beats;                      // -0.5 ... 0.5 beat: latency

    if (beats > window * 0.5)
        beats -= window;

    autoBeatShift = -beats;
    autoOffsetMs = (float) (-fraction * 60000.0 / bpm);
    autoOffsetValid = true;
    autoPending = false;
    return true;
}

// Delay of the kick against the beat lines (searching half a beat each way), typical value of the last beats
void ParallaxEditor::estimateKickDelay (int64_t nowAbs, double nowPpq, double samplesPerQuarter, double fs, bool sideActive, double bpm)
{
    auto ms = [&] (double v) { return (int64_t) std::llround (v * 0.001 * fs); };

    const int ring = autoSourceRing (nowAbs, fs, sideActive);
    const double halfBeatMs = juce::jmin (300.0, 0.5 * 60000.0 / bpm);
    const double settleMs = 20.0;
    const float coefficient = 1.0f - std::exp (-juce::MathConstants<float>::twoPi * 300.0f / (float) fs);
    const int64_t settle = ms (settleMs), win = juce::jmax<int64_t> (2, ms (5.0));

    std::vector<float> envelope;
    std::vector<double> delays;
    const double lastBoundary = std::floor (nowPpq);

    for (int j = 1; j <= 12; ++j)
    {
        const int64_t boundary = nowAbs - (int64_t) std::llround ((nowPpq - (lastBoundary - (double) j)) * samplesPerQuarter);
        const int64_t start = boundary - ms (halfBeatMs) - settle;

        if (start < 0 || nowAbs - boundary < ms (halfBeatMs + 60.0))
            continue;

        const int n = (int) (ms (2.0 * halfBeatMs) + ms (60.0) + settle);
        envelope.assign ((size_t) n, 0.0f);

        float e = 0.0f, loudest = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            e += coefficient * (std::abs (audioProcessor.readScopeSample (ring, start + i)) - e);
            envelope[(size_t) i] = e;

            if (i >= settle)
                loudest = std::max (loudest, e);
        }

        if (loudest < 0.01f)
            continue;

        const int lastIndex = (int) (settle + ms (2.0 * halfBeatMs));
        float bestRise = 0.0f;
        int bestIndex = -1;

        for (int i = (int) (settle + win); i <= lastIndex; ++i)
        {
            const float rise = envelope[(size_t) i] - envelope[(size_t) (i - win)];

            if (rise > bestRise)
            {
                bestRise = rise;
                bestIndex = i;
            }
        }

        if (bestIndex < 0 || bestRise < 0.25f * loudest)
            continue;

        const float threshold = envelope[(size_t) (bestIndex - win)] + 0.1f * bestRise;
        int onset = bestIndex;

        while (onset > settle && envelope[(size_t) (onset - 1)] > threshold)
            --onset;

        delays.push_back ((double) ((start + onset) - boundary) * 1000.0 / fs);
    }

    if (delays.size() < 4)
        return;

    std::sort (delays.begin(), delays.end());
    const double median = delays[delays.size() / 2];

    std::vector<double> deviations;
    for (const double d : delays)
        deviations.push_back (std::abs (d - median));
    std::sort (deviations.begin(), deviations.end());

    if (deviations[deviations.size() / 2] > 6.0)               // the beats disagree: do not trust it
        return;

    const float target = (float) -median;

    if (! autoOffsetValid)
    {
        autoOffsetMs = target;
        autoOffsetValid = true;
    }
    else if (std::abs (target - autoOffsetMs) > 0.3f)
    {
        autoOffsetMs += (target - autoOffsetMs) * 0.4f;
    }
}

void ParallaxEditor::updateScope()
{
    const auto& settings = audioProcessor.settings;
    auto& proc = audioProcessor;

    const double fs = proc.getCurrentSampleRate();
    const int64_t nowAbs = snapValid ? frozenAbs : proc.getAbsoluteWritePosition();
    const HostInfo host = snapValid ? frozenHost : proc.getHostInfo();

    // reads one sample; while frozen it comes from the copy made when Freeze was pressed
    // ring: 0 = mono sum, 1 = sidechain, 2 = left, 3 = right
    auto readRaw = [&] (int ring, int64_t k) -> float
    {
        if (! snapValid)
            return proc.readScopeSample (ring, k);

        if (k < 0 || k >= frozenAbs || frozenAbs - k > (int64_t) ParallaxProcessor::scopeRingSize)
            return 0.0f;

        const auto slot = (size_t) (k & (ParallaxProcessor::scopeRingSize - 1));

        switch (ring)
        {
            case 1:  return snapSide[slot];
            case 2:  return snapLeft[slot];
            case 3:  return snapRight[slot];
            default: return 0.5f * (snapLeft[slot] + snapRight[slot]);
        }
    };

    // ring 10 + x = ring x minus the sidechain (delta)
    auto read = [&] (int ring, int64_t k) -> float
    {
        return ring >= 10 ? readRaw (ring - 10, k) - readRaw (1, k) : readRaw (ring, k);
    };

    // a new window length starts again at full view
    if (settings.scopeTime.load() != lastScopeTimeIdx)
    {
        lastScopeTimeIdx = settings.scopeTime.load();
        scopeZoom = 1.0f;
        scopeViewStart = 0.0f;
    }

    // frozen: only draw again when something that changes the picture was touched
    if (frozen)
    {
        const std::array<double, 10> signature = { (double) settings.scopeTime.load(), (double) settings.scopeFilter.load(),
                                                   (double) settings.scopeTrigger.load(), (double) settings.scopeOffsetMs.load() + (double) autoOffsetMs * 1000.0 + autoBeatShift * 1.0e6,
                                                   (double) settings.scopeChannel.load(), (double) scopeZoom, (double) scopeViewStart,
                                                   proc.isSidechainActive() ? 1.0 : 0.0, (double) settings.scopeDelta.load(),
                                                   (double) settings.scopeToneHz.load() * 4.0 + (double) settings.scopeToneCycles.load() };

        if (frozenSignatureValid && signature == lastFrozenSignature)
            return;

        lastFrozenSignature = signature;
        frozenSignatureValid = true;
    }

    const auto& option = scopeOptions[juce::jlimit (0, numScopeOptions - 1, settings.scopeTime.load())];
    const int maxWindow = ParallaxProcessor::scopeRingSize / 2 - 8192;
    const double bpm = (host.valid && host.bpm > 1.0) ? host.bpm : 120.0;
    const double samplesPerQuarter = 60.0 / bpm * fs;

    // length of the window
    double quarters = 0.0;
    double windowSeconds;

    const bool toneWindow = settings.scopeTime.load() == toneOptionIndex;
    const double toneHz = (double) juce::jlimit (10.0f, 10000.0f, settings.scopeToneHz.load());
    const int toneCycles = toneCycleCounts[juce::jlimit (0, 2, settings.scopeToneCycles.load())];

    if (toneWindow)
    {
        windowSeconds = (double) toneCycles / toneHz;
    }
    else if (option.milliseconds > 0.0)
    {
        windowSeconds = option.milliseconds * 0.001;
    }
    else
    {
        quarters = option.quarters;
        if (quarters < 0.0)                                              // bars
            quarters = -quarters * (double) host.sigNum * 4.0 / (double) juce::jmax (1, host.sigDen);

        windowSeconds = quarters * 60.0 / bpm;
    }

    const bool tooLong = windowSeconds * fs > (double) maxWindow;      // does not fit in the history
    const int windowSamples = juce::jlimit (64, maxWindow, (int) std::llround (windowSeconds * fs));
    // zoom: only a part of the window is read and drawn
    const float zoom = juce::jlimit (1.0f, 64.0f, scopeZoom);
    const int viewLen = juce::jlimit (juce::jmin (64, windowSamples), windowSamples, (int) ((float) windowSamples / zoom));
    const int viewOffset = juce::jlimit (0, windowSamples - viewLen, (int) std::lround ((double) scopeViewStart * (double) windowSamples));

    const int triggerMode = juce::jlimit (0, 3, settings.scopeTrigger.load());      // 0 auto, 1 rising, 2 falling, 3 off
    const bool beatSynced = (triggerMode == 0) && ! tooLong && (option.milliseconds <= 0.0) && host.valid && host.playing && host.bpm > 1.0;
    const bool sideActive = proc.isSidechainActive();

    int64_t startAbs = nowAbs - windowSamples;      // absolute index of the first sample of the window
    int64_t filledRaw = windowSamples;              // how much of the window is already drawn with fresh data

    // auto-align: follow the transport. A start, a jump or a loop means the first kick has to be found again
    const bool autoOn = settings.scopeAutoAlign.load() != 0;

    if (autoOn && ! snapValid)
    {
        const bool playingNow = host.valid && host.playing && host.bpm > 1.0;

        if (playingNow)
        {
            const double ppqNow = host.ppqStart + (double) (nowAbs - host.absStart) / samplesPerQuarter;
            const double expected = autoLastPpq + (double) (nowAbs - autoLastAbs) / samplesPerQuarter;

            if (! autoPlayingPrev || std::abs (ppqNow - expected) > 0.25)
            {
                autoPending = true;
                autoScanStart = nowAbs - (int64_t) std::llround (0.15 * fs);
                autoDeadline = nowAbs + (int64_t) std::llround (12.0 * fs);
            }

            autoPlayingPrev = true;
            autoLastPpq = ppqNow;
            autoLastAbs = nowAbs;

            if (autoPending)
            {
                if ((++autoCounter % 3) == 0)
                    findFirstKick (nowAbs, ppqNow, samplesPerQuarter, fs, sideActive, quarters > 0.0 ? quarters : 4.0, bpm);
            }
            else if ((++autoCounter % 12) == 0)
            {
                estimateKickDelay (nowAbs, ppqNow, samplesPerQuarter, fs, sideActive, bpm);
            }
        }
        else
        {
            autoPlayingPrev = false;
        }
    }

    if (beatSynced)
    {
        // exact position of "now" on the beat grid, then the start of the current window on that grid
        const double nowPpq = host.ppqStart + (double) (nowAbs - host.absStart) / samplesPerQuarter;
        // offset: moves the picture in time (positive = to the right). The window that is current is the one
        // whose shifted start has already been reached.
        // the auto-align moves the picture so the kick starts at the left edge (see findFirstKick)
        const double totalOffsetMs = (double) settings.scopeOffsetMs.load() + ((autoOn && autoOffsetValid) ? (double) autoOffsetMs : 0.0);
        const double beatShiftSamples = (autoOn && autoOffsetValid) ? autoBeatShift * samplesPerQuarter : 0.0;
        const int64_t offsetSamples = (int64_t) std::llround (totalOffsetMs * 0.001 * fs + beatShiftSamples);
        const double startPpq = std::floor ((nowPpq + (double) offsetSamples / samplesPerQuarter) / quarters) * quarters;

        const int64_t gridStartAbs = nowAbs - (int64_t) std::llround ((nowPpq - startPpq) * samplesPerQuarter);
        startAbs = gridStartAbs - offsetSamples;
        filledRaw = juce::jlimit<int64_t> (0, windowSamples, nowAbs - startAbs);
    }
    else
    {
        // trigger on the sidechain (kick) if it carries signal, otherwise on the input
        int triggerChannel = 0;

        if (sideActive)
        {
            float peak = 0.0f;
            for (int i = 0; i < windowSamples; i += 8)
                peak = std::max (peak, std::abs (read (1, nowAbs - 1 - i)));

            if (peak > 0.003f)
                triggerChannel = 1;
        }

        // rising zero crossing; the average of a few samples before and after must agree (ignores noise)
        auto average = [&] (int64_t from, int n)
        {
            float sum = 0.0f;
            for (int j = 0; j < n; ++j)
                sum += read (triggerChannel, from + j);
            return sum / (float) n;
        };

        const bool falling = (triggerMode == 2);

        for (int64_t c = nowAbs - windowSamples; triggerMode != 3 && c >= nowAbs - 2 * (int64_t) windowSamples && c > 32; --c)
        {
            const float before = read (triggerChannel, c - 1);
            const float at = read (triggerChannel, c);

            const bool crossing = falling ? (before > 0.0f && at <= 0.0f && average (c - 16, 16) > 0.0f && average (c, 16) < 0.0f)
                                          : (before < 0.0f && at >= 0.0f && average (c - 16, 16) < 0.0f && average (c, 16) > 0.0f);

            if (crossing)
            {
                startAbs = c;
                break;
            }
        }
    }

    // sample i of the window: in beat sync, the part not reached yet shows the previous cycle
    auto absOf = [&] (int64_t i) -> int64_t
    {
        return (beatSynced && i >= filledRaw) ? startAbs + i - windowSamples : startAbs + i;
    };

    const float cutoff = ParallaxProcessor::scopeCutoffs[juce::jlimit (0, ParallaxProcessor::numScopeFilters - 1,
                                                                       settings.scopeFilter.load())];
    int count = 0;
    int filledOut = 0;

    const int channelMode = juce::jlimit (0, 4, settings.scopeChannel.load());     // 0 L, 1 R, 2 mono, 3/4 L and R
    const int primaryRing = channelMode == 0 ? 2 : (channelMode == 1 ? 3 : (channelMode == 2 ? 0 : 2));

    struct Slot { int ring; ScopeBuffer* out; bool enabled; };
    const bool delta = settings.scopeDelta.load() != 0 && sideActive;          // input minus sidechain
    const int deltaShift = delta ? 10 : 0;

    const Slot slots[3] = { { primaryRing + deltaShift, &scopeData, true },
                            { 1, &scopeDataSide, sideActive && ! delta },
                            { 3 + deltaShift, &scopeDataR, channelMode >= 3 } };

    const int64_t filledView = juce::jlimit<int64_t> (0, viewLen, filledRaw - viewOffset);

    for (const auto& slot : slots)
    {
        if (! slot.enabled)
            continue;

        const int channel = slot.ring;
        auto& out = *slot.out;

        if (cutoff <= 0.0f)
        {
            // ---- the real signal
            const int step = (viewLen + scopeMaxPoints / 2 - 1) / (scopeMaxPoints / 2);   // samples per block

            if (step <= 1)
            {
                for (int i = 0; i < viewLen; ++i)
                    out[(size_t) i] = read (channel, absOf (viewOffset + i));

                count = viewLen;
                filledOut = (int) filledView;
            }
            else
            {
                // many samples per point: keep the lowest and highest sample of every block (no peak is lost)
                const int blocks = (viewLen + step - 1) / step;

                for (int b = 0; b < blocks; ++b)
                {
                    float lo = read (channel, absOf (viewOffset + (int64_t) b * step));
                    float hi = lo;

                    for (int j = 1; j < step && (int64_t) b * step + j < viewLen; ++j)
                    {
                        const float v = read (channel, absOf (viewOffset + (int64_t) b * step + j));
                        lo = std::min (lo, v);
                        hi = std::max (hi, v);
                    }

                    out[(size_t) (2 * b)]     = lo;
                    out[(size_t) (2 * b + 1)] = hi;
                }

                count = 2 * blocks;
                filledOut = 2 * (int) ((filledView + step - 1) / step);
            }
        }
        else
        {
            // ---- low-pass without delay: filter forwards and backwards (zero phase)
            const int avg = juce::jmax (1, (viewLen + 39999) / 40000);       // block average for long windows
            const int n = (viewLen + avg - 1) / avg;
            const double rate = fs / (double) avg;
            const int pre = juce::jlimit (32, 20000, (int) std::ceil (4.0 * rate / (double) cutoff));
            const int pad = juce::jmin (pre, n - 1);

            std::vector<double> x ((size_t) (pre + n + pad));

            for (int b = -pre; b < n; ++b)
            {
                double sum = 0.0;
                int used = 0;

                for (int j = 0; j < avg; ++j)
                {
                    const int64_t i = (int64_t) b * avg + j;
                    if (i >= viewLen)
                        break;

                    sum += (double) read (channel, absOf (viewOffset + i));
                    ++used;
                }

                x[(size_t) (b + pre)] = used > 0 ? sum / (double) used : 0.0;
            }

            // odd reflection at the right end, so the backwards pass does not start from silence
            const double last = x[(size_t) (pre + n - 1)];
            for (int k = 0; k < pad; ++k)
                x[(size_t) (pre + n + k)] = 2.0 * last - x[(size_t) (pre + n - 2 - k)];

            Biquad stage1, stage2;
            auto pass = [&]
            {
                designLowpassBiquad (stage1, rate, juce::jmin ((double) cutoff, 0.45 * rate), 0.70710678);
                designLowpassBiquad (stage2, rate, juce::jmin ((double) cutoff, 0.45 * rate), 0.70710678);

                for (auto& v : x)
                    v = stage2.process (stage1.process (v));
            };

            pass();
            std::reverse (x.begin(), x.end());
            pass();
            std::reverse (x.begin(), x.end());

            for (int i = 0; i < n; ++i)
                out[(size_t) i] = (float) x[(size_t) (pre + i)];

            count = n;
            filledOut = (int) ((filledView + avg - 1) / avg);
        }
    }

    // colour by frequency: one colour per column, from how the energy is spread over five bands
    if (settings.scopeTint.load() != 0 && (frozen || (++tintTick & 1) == 0 || ! scopeTintValid))
    {
        static constexpr double edges[4] = { 80.0, 250.0, 1000.0, 5000.0 };
        static constexpr float palette[5][3] = { { 255.0f, 50.0f, 50.0f },  { 255.0f, 150.0f, 30.0f }, { 70.0f, 220.0f, 100.0f },
                                                 { 70.0f, 150.0f, 255.0f }, { 180.0f, 110.0f, 255.0f } };

        const int segment = juce::jlimit (256, 2048, (int) (fs / 40.0));
        const int settle = segment / 4;
        const double nyquistLimit = 0.45 * fs;

        auto computeTint = [&] (int ring, std::array<juce::uint32, scopeTintCols>& out)
        {
            Biquad lp[4][2];
            for (int k = 0; k < 4; ++k)
                for (int st = 0; st < 2; ++st)
                    designLowpassBiquad (lp[k][st], fs, juce::jmin (edges[k], nyquistLimit), 0.70710678);

            const auto fallback = scopeInputColour();
            juce::Colour previous = fallback;

            for (int col = 0; col < scopeTintCols; ++col)
            {
                for (auto& pair : lp)
                    for (auto& f : pair)
                        f.reset();

                const int64_t centre = absOf (viewOffset + (int64_t) (((double) col + 0.5) / (double) scopeTintCols * (double) viewLen));
                double energy[5] = { 0.0, 0.0, 0.0, 0.0, 0.0 };

                for (int j = 0; j < segment; ++j)
                {
                    const double x = (double) read (ring, centre - segment / 2 + j);
                    double level[4];

                    for (int k = 0; k < 4; ++k)
                        level[k] = lp[k][1].process (lp[k][0].process (x));

                    if (j < settle)
                        continue;

                    // energy of the signal low-passed at each edge (cumulative); the bands come from the differences
                    const double cumulative[5] = { level[0], level[1], level[2], level[3], x };
                    for (int b = 0; b < 5; ++b)
                        energy[b] += cumulative[b] * cumulative[b];
                }

                double weight[5], total = 0.0;
                for (int b = 0; b < 5; ++b)
                {
                    weight[b] = b == 0 ? energy[0] : std::max (0.0, energy[b] - energy[b - 1]);
                    total += weight[b];
                }

                total = (energy[4] / (double) (segment - settle) > 1.0e-8) ? total : 0.0;      // silence keeps the last colour

                juce::Colour colour = previous;

                if (total > 1.0e-4)
                {
                    float r = 0.0f, g2 = 0.0f, b2 = 0.0f;
                    for (int b = 0; b < 5; ++b)
                    {
                        const float w = (float) (weight[b] / total);
                        r += w * palette[b][0];
                        g2 += w * palette[b][1];
                        b2 += w * palette[b][2];
                    }

                    colour = juce::Colour ((juce::uint8) juce::jlimit (0.0f, 255.0f, r), (juce::uint8) juce::jlimit (0.0f, 255.0f, g2),
                                           (juce::uint8) juce::jlimit (0.0f, 255.0f, b2));
                }

                previous = colour;
                out[(size_t) col] = colour.getARGB();
            }
        };

        computeTint (primaryRing + deltaShift, scopeTintA);

        if (channelMode >= 3)
            computeTint (3 + deltaShift, scopeTintB);

        scopeTintValid = true;
    }

    scopeCount = count;
    scopeFilled = juce::jlimit (0, count, filledOut);
    scopeSynced = beatSynced;
    scopeSideActive = sideActive && ! delta;
    scopeDeltaShown = delta;
    scopeLabel = toneWindow ? juce::String (toneHz, toneHz < 100.0 ? 1 : 0) + " Hz x" + juce::String (toneCycles) : juce::String (option.label);
    scopeLimited = tooLong;
    scopeWindowSeconds = (double) viewLen / fs;
    scopeViewStartSeconds = (double) viewOffset / fs;
    scopeZoomShown = zoom;
    scopeModeShown = channelMode;
    scopeFreeLabel = triggerMode == 1 ? "(free, rising 0)" : (triggerMode == 2 ? "(free, falling 0)" : (triggerMode == 3 ? "(free, no trigger)" : "(free)"));
}

// ---- analyzer engine -------------------------------------------------------------------------------
// Own FFT for the analyzer (the size can differ from the spectrogram): Hann window, zero padded x2 (the peak of a tone
// no longer depends on where it falls between two bins), calibrated so that a full-scale sine wave reads exactly 0 dB.
void ParallaxEditor::rebuildAnalyzerEngine (int n, double sampleRate)
{
    anaN = n;
    anaFs = sampleRate;

    int order = 0;
    while ((1 << order) < n * anaPad)
        ++order;

    anaFft = std::make_unique<juce::dsp::FFT> (order);
    anaWindowTable.assign ((size_t) n, 0.0f);

    for (int i = 0; i < n; ++i)
        anaWindowTable[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) (n - 1));

    const int bins = n * anaPad / 2;
    anaFftData.assign ((size_t) (n * anaPad * 2), 0.0f);
    anaPowerNow.assign ((size_t) bins, 0.0f);
    anaPowerTmp.assign ((size_t) bins, 0.0f);
    anaDbBins.assign ((size_t) bins, floorDb);
    anaPowerAvg[0].assign ((size_t) bins, 0.0f);
    anaPowerAvg[1].assign ((size_t) bins, 0.0f);
    anaPrimed[0] = anaPrimed[1] = false;

    // how much each new analysis counts in the running average: the bass reacts fast, the treble (noisy by nature)
    // is averaged more, so noise looks flat instead of rising towards the top
    anaAlpha.assign ((size_t) bins, 0.5f);
    const double binHz = sampleRate / (double) (n * anaPad);

    for (int k = 0; k < bins; ++k)
    {
        const double f = juce::jmax (1.0, (double) k * binHz);
        const double u = juce::jlimit (0.0, 1.0, std::log (f / 150.0) / std::log (6000.0 / 150.0));
        anaAlpha[(size_t) k] = (float) (0.55 + (0.12 - 0.55) * u);
    }
}

// power (linear, amplitude squared) of every padded bin; a sine wave of amplitude A gives A^2
void ParallaxEditor::analyzerPower (const float* samples, std::vector<float>& out)
{
    const int total = anaN * anaPad;
    float sum = 0.0f;

    for (int i = 0; i < anaN; ++i)
    {
        anaFftData[(size_t) i] = samples[i] * anaWindowTable[(size_t) i];
        sum += anaWindowTable[(size_t) i];
    }

    std::fill (anaFftData.begin() + anaN, anaFftData.begin() + total * 2, 0.0f);
    anaFft->performFrequencyOnlyForwardTransform (anaFftData.data());

    const float scale = 2.0f / sum;
    const int bins = total / 2;

    for (int k = 0; k < bins; ++k)
    {
        const float m = anaFftData[(size_t) k] * scale;
        out[(size_t) k] = m * m;
    }
}

// Spectrum analyzer: the latest block of sound as a smooth curve (mix of left and right), with an
// optional peak line. Frequencies are log-spaced, the smoothing works over a fraction of an octave.
void ParallaxEditor::updateAnalyzer()
{
    const auto& s = audioProcessor.settings;

    if (! frozen)
    {
        const int wantedSize = anaResolutionSize[juce::jlimit (0, 2, s.anaResolution.load())];
        const double sampleRate = audioProcessor.getCurrentSampleRate();

        if (wantedSize != anaN || std::abs (sampleRate - anaFs) > 0.5)
        {
            rebuildAnalyzerEngine (wantedSize, sampleRate);
            anaPeakDb.fill (floorDb);
            anaAvgCount = 0.0;
        }

        audioProcessor.copyLatestSamples (bufL.data(), 0, anaN);
        audioProcessor.copyLatestSamples (bufR.data(), 1, anaN);

        const float binHz = (float) (anaFs / (double) (anaN * anaPad));
        const int analysisBins = anaN * anaPad / 2;
        const float ratio = maxFreq / minFreq;

        // slope, average mode or source changed: the saved curves no longer match
        {
            const int slopeNow = juce::jlimit (0, 3, s.anaSlope.load());
            const int averageNow = juce::jlimit (0, 2, s.anaAverage.load());
            const int sourceNow = juce::jlimit (0, 3, s.anaSource.load());

            if (slopeNow != anaSlopeShown || sourceNow != anaSourceShown)
            {
                if (anaSlopeShown >= 0)
                    anaRefOn = false;
                anaAvgCount = 0.0;
                anaPeakDb.fill (floorDb);
                anaSideDb.fill (floorDb);
                anaPrimed[0] = anaPrimed[1] = false;
                anaSlopeShown = slopeNow;
                anaSourceShown = sourceNow;
            }

            if (averageNow != anaAvgModeShown)
            {
                anaAvgCount = 0.0;
                anaAvgModeShown = averageNow;
            }
        }

        // the curve (dB at every point, with slope and smoothing). mode: 0 mid (L+R), 1 side (L-R), 3 stereo (power of L and R)
        auto analyse = [&] (int mode, int slot, std::array<float, anaPoints>& out)
        {
            if (mode == 3)
            {
                analyzerPower (bufL.data(), anaPowerNow);
                analyzerPower (bufR.data(), anaPowerTmp);

                for (int k = 0; k < analysisBins; ++k)
                    anaPowerNow[(size_t) k] = 0.5f * (anaPowerNow[(size_t) k] + anaPowerTmp[(size_t) k]);
            }
            else
            {
                for (int i = 0; i < anaN; ++i)
                    bufMix[(size_t) i] = 0.5f * (bufL[(size_t) i] + (mode == 1 ? -bufR[(size_t) i] : bufR[(size_t) i]));

                analyzerPower (bufMix.data(), anaPowerNow);
            }

            // running average of the power (the trebles more than the bass)
            auto& average = anaPowerAvg[slot];

            if (! anaPrimed[slot])
            {
                average = anaPowerNow;
                anaPrimed[slot] = true;
            }
            else
            {
                for (int k = 0; k < analysisBins; ++k)
                    average[(size_t) k] += anaAlpha[(size_t) k] * (anaPowerNow[(size_t) k] - average[(size_t) k]);
            }

            // 3-bin mean (about one real bin wide: a tone keeps its height, noise gets calmer), then dB.
            // +1.0 dB makes up for what the 3-bin mean takes from the top of a tone: a full-scale sine reads 0 dB
            for (int k = 0; k < analysisBins; ++k)
            {
                const float left = average[(size_t) juce::jmax (0, k - 1)];
                const float right = average[(size_t) juce::jmin (analysisBins - 1, k + 1)];
                const float mean = (left + average[(size_t) k] + right) * (1.0f / 3.0f);
                anaDbBins[(size_t) k] = juce::jmax (floorDb, 10.0f * std::log10 (mean + 1.0e-12f) + 1.0f);
            }

            const float tilt = anaSlopeTable[juce::jlimit (0, 3, s.anaSlope.load())];
            std::array<float, anaPoints> raw {};

            for (int p = 0; p < anaPoints; ++p)
            {
                const float f0 = minFreq * std::pow (ratio, (float) p / (float) anaPoints);
                const float f1 = minFreq * std::pow (ratio, (float) (p + 1) / (float) anaPoints);
                const float b0 = f0 / binHz, b1 = f1 / binHz;
                float m;

                if (b1 - b0 < 1.0f)
                {
                    // narrow point (bass): interpolate between the two nearest bins
                    const float b = juce::jlimit (0.0f, (float) (analysisBins - 2), 0.5f * (b0 + b1));
                    const int i = (int) b;
                    const float frac = b - (float) i;
                    m = anaDbBins[(size_t) i] * (1.0f - frac) + anaDbBins[(size_t) i + 1] * frac;
                }
                else
                {
                    // wide point (treble): the highest bin, so a tone always shows its true level
                    const int lo = juce::jlimit (0, analysisBins - 1, (int) std::ceil (b0));
                    const int hi = juce::jlimit (0, analysisBins - 1, (int) std::floor (b1));
                    m = floorDb;

                    for (int i = lo; i <= hi; ++i)
                        m = std::max (m, anaDbBins[(size_t) i]);
                }

                raw[(size_t) p] = m + tilt * std::log2 (std::sqrt (f0 * f1) / 1000.0f);
            }

            out = raw;

            const int smoothing = juce::jlimit (0, 3, s.anaSmoothing.load());
            const float pointsPerOctave = (float) anaPoints / std::log2 (ratio);
            const int half = (int) std::lround (pointsPerOctave * anaSmoothOct[smoothing] * 0.5f);

            if (half > 0)
            {
                std::array<double, anaPoints + 1> prefix {};

                for (int p = 0; p < anaPoints; ++p)
                    prefix[(size_t) p + 1] = prefix[(size_t) p] + std::pow (10.0, (double) raw[(size_t) p] / 10.0);

                for (int p = 0; p < anaPoints; ++p)
                {
                    const int lo = juce::jmax (0, p - half);
                    const int hi = juce::jmin (anaPoints - 1, p + half);
                    const double mean = (prefix[(size_t) hi + 1] - prefix[(size_t) lo]) / (double) (hi - lo + 1);

                    out[(size_t) p] = (float) juce::jmax ((double) floorDb, 10.0 * std::log10 (mean + 1.0e-14));
                }
            }
        };

        const int source = anaSourceShown;                       // 0 mid, 1 side, 2 both (main curve = mid)
        std::array<float, anaPoints> target {};
        analyse (source == 3 ? 3 : (source == 1 ? 1 : 0), 0, target);

        if (source == 2)
        {
            std::array<float, anaPoints> sideTarget {};
            analyse (1, 1, sideTarget);

            for (size_t p = 0; p < (size_t) anaPoints; ++p)
                anaSideDb[p] += (sideTarget[p] - anaSideDb[p]) * (sideTarget[p] > anaSideDb[p] ? 0.65f : 0.18f);
        }

        // long-term average: only while there is sound, so silence does not pull the picture down
        if (anaAvgModeShown > 0)
        {
            float loudest = floorDb;
            for (const float v : target)
                loudest = std::max (loudest, v);

            if (loudest > -75.0f)
            {
                const double blend = (anaAvgModeShown == 1) ? 1.0 / (anaAvgCount + 1.0) : (anaAvgCount < 1.0 ? 1.0 : 1.0 - std::exp (-1.0 / (30.0 * 30.0)));

                for (size_t p = 0; p < (size_t) anaPoints; ++p)
                {
                    const double power = std::pow (10.0, (double) target[p] / 10.0);
                    anaAvgPower[p] += (power - anaAvgPower[p]) * blend;
                    anaAvgDb[p] = (float) juce::jmax ((double) floorDb, 10.0 * std::log10 (anaAvgPower[p] + 1.0e-14));
                }

                anaAvgCount += 1.0;
            }
        }

        // movement: fast up, slower down; peak line: hold, then fall (or hold for ever)
        const int peakMode = juce::jlimit (0, 4, s.anaPeak.load());

        // how long the peak stays (frames at 30 per second) and how fast it falls (dB per frame) in each mode
        struct PeakShape { int hold; float fall; };
        const PeakShape shapes[5] = { { 0, 0.0f }, { 45, 0.6f }, { 0, 0.0f }, { 6, 2.0f }, { 90, 0.25f } };
        const PeakShape shape = shapes[peakMode];

        // when the sound stops, the peaks do not wait: they drop away quickly (except in "hold for ever")
        float loudestNow = floorDb;
        for (const float v : target)
            loudestNow = std::max (loudestNow, v);

        const bool silent = loudestNow < -70.0f;

        for (size_t p = 0; p < (size_t) anaPoints; ++p)
        {
            float& current = anaSmoothDb[p];
            current += (target[p] - current) * (target[p] > current ? 0.65f : 0.18f);

            if (peakMode == 0)
            {
                anaPeakDb[p] = floorDb;
            }
            else if (current >= anaPeakDb[p])
            {
                anaPeakDb[p] = current;
                anaHold[p] = shape.hold;
            }
            else if (peakMode != 2)
            {
                if (silent)
                {
                    anaHold[p] = 0;
                    anaPeakDb[p] = std::max (current, anaPeakDb[p] - 4.0f);
                }
                else if (anaHold[p] > 0)
                {
                    --anaHold[p];
                }
                else
                {
                    anaPeakDb[p] = std::max (current, anaPeakDb[p] - shape.fall);
                }
            }
        }
    }

    // hover readout: frequency, note and level (a few updates per second, so it does not jitter)
    if (hoverAnalyzer)
    {
        const auto plot = getAnalyzerBounds();

        if (! plot.isEmpty())
        {
            const bool moved = std::abs (hoverPos.x - anaLastX) > 0.5f;
            anaLastX = hoverPos.x;

            if (moved || ++anaTick >= 6)
            {
                anaTick = 0;

                const float u = juce::jlimit (0.0f, 0.9999f, (hoverPos.x - plot.getX()) / plot.getWidth());
                const size_t index = (size_t) (u * (float) anaPoints);
                const float freq = minFreq * std::pow (maxFreq / minFreq, u);

                anaReadout1 = frequencyText (freq) + "   " + noteName (freq);
                anaReadout2 = juce::String (anaSmoothDb[index], 1) + " dB";

                if (anaSourceShown == 2)
                    anaReadout2 += "   side " + juce::String (anaSideDb[index], 1);

                if (anaAvgModeShown > 0 && anaAvgCount > 0.0)
                    anaReadout2 += "   avg " + juce::String (anaAvgDb[index], 1);

                if (anaRefOn)
                {
                    const float diff = anaSmoothDb[index] - anaRefDb[index];
                    anaReadout2 += "   vs ref " + juce::String (diff >= 0.0f ? "+" : "") + juce::String (diff, 1);
                }

                if (s.anaPeak.load() != 0)
                    anaReadout2 += "   peak " + juce::String (anaPeakDb[index], 1);
            }
        }
    }
}

// Goniometer: every sample is a dot. Vertical = what is the same in both channels (mono / mid),
// horizontal = what is different (side). The picture fades slowly, like a phosphor screen.
namespace
{
    // where the middle of the goniometer circle is, inside the square picture (view 0 = full circle, 1 and 2 = half circle)
    void gonioGeometry (int view, float size, float& cx, float& cy, float& radius)
    {
        radius = size * 0.5f - 8.0f;
        cx = size * 0.5f;
        cy = view == 0 ? size * 0.5f : size * 0.5f + radius * 0.5f;
    }

    // keeps a point inside the circle (a soft knee near the edge): the sound never leaves the picture
    void keepInCircle (float& x, float& y)
    {
        const float r = std::sqrt (x * x + y * y);
        constexpr float knee = 0.92f;

        if (r > knee)
        {
            const float limited = knee + (1.0f - knee) * std::tanh ((r - knee) / (1.0f - knee));
            x *= limited / r;
            y *= limited / r;
        }
    }
}

void ParallaxEditor::updateGoniometer()
{
    const auto& s = audioProcessor.settings;

    const int view = juce::jlimit (0, 2, s.gonioView.load());
    const int style = juce::jlimit (0, 2, s.gonioStyle.load());      // 0 dots, 1 lines, 2 density
    const int persist = juce::jlimit (0, 2, s.gonioPersist.load());

    if (gonioImage.isNull())
    {
        gonioImage = juce::Image (juce::Image::ARGB, gonioSize, gonioSize, false, juce::SoftwareImageType());
        juce::Graphics ig (gonioImage);
        ig.fillAll (gonioBackground);
    }

    if (gonioDensity.size() != (size_t) (gonioSize * gonioSize))
        gonioDensity.assign ((size_t) (gonioSize * gonioSize), 0.0f);

    // a different view or style: start with a clean picture
    if (view != lastGonioView || style != lastGonioStyle)
    {
        juce::Graphics ig (gonioImage);
        ig.fillAll (gonioBackground);
        std::fill (gonioDensity.begin(), gonioDensity.end(), 0.0f);
        polarShown.fill (0.0f);
        polarPeak.fill (0.0f);
        lastGonioView = view;
        lastGonioStyle = style;
    }

    const int n = 2048;
    audioProcessor.copyLatestSamples (bufL.data(), 0, n);
    audioProcessor.copyLatestSamples (bufR.data(), 1, n);

    constexpr float k = 0.70710678f;

    // what the sound does: how far it reaches, and the stereo width and balance (shown above the picture)
    float peakRadius = 0.0f;
    double energyL = 0.0, energyR = 0.0, energyMid = 0.0, energySide = 0.0;

    for (int i = 0; i < n; ++i)
    {
        const float l = bufL[(size_t) i], r = bufR[(size_t) i];
        const float u = (r - l) * k, v = (l + r) * k;
        peakRadius = std::max (peakRadius, std::sqrt (u * u + v * v));
        energyL += (double) l * l;
        energyR += (double) r * r;
        energyMid += (double) v * v;
        energySide += (double) u * u;
    }

    gonioHasSignal = peakRadius > 1.0e-4f;

    if (gonioHasSignal)
    {
        const float width = (float) (100.0 * energySide / juce::jmax (1.0e-12, energyMid + energySide));
        gonioWidthShown += (width - gonioWidthShown) * 0.15f;
        gonioBalanceDb += ((float) (10.0 * std::log10 (juce::jmax (1.0e-12, energyR) / juce::jmax (1.0e-12, energyL))) - gonioBalanceDb) * 0.15f;
        const float angle = (float) (std::atan2 (std::sqrt (energyR), std::sqrt (energyL)) - juce::MathConstants<double>::pi * 0.25);
        gonioBalanceAngle += (angle - gonioBalanceAngle) * 0.15f;
    }

    // gain: a fixed value, or "Auto": the picture uses most of the circle (moves slowly, so it does not pump)
    const int gainIndex = juce::jlimit (0, 4, s.gonioGain.load());
    float gain;

    if (gainIndex < 4)
    {
        gain = std::pow (10.0f, gonioGainDb[gainIndex] / 20.0f);
    }
    else
    {
        // the circle stands for the loudest possible signal (both sides at full scale = radius 1.41)
        const float wanted = gonioHasSignal ? juce::jlimit (1.0f, 60.0f, 0.85f * 1.41421356f / peakRadius) : gonioAutoGain;
        gonioAutoGain += (wanted - gonioAutoGain) * (wanted < gonioAutoGain ? 0.35f : 0.04f);     // down fast, up slowly
        gain = gonioAutoGain;
    }

    float cx, cy, radius;
    gonioGeometry (view, (float) gonioSize, cx, cy, radius);

    const juce::Colour colour = gonioMainColour();
    const juce::Colour accent = gonioAccentColour();
    juce::Graphics ig (gonioImage);

    // ------------------------------------------------------------ polar level: the shape of the stereo image
    if (view == 2)
    {
        std::array<float, polarBins> power {};

        for (int i = 0; i < n; ++i)
        {
            const float l = bufL[(size_t) i], r = bufR[(size_t) i];
            float u = (r - l) * k, v = (l + r) * k;

            if (v < 0.0f)
            {
                u = -u;
                v = -v;
            }

            const float angle = std::atan2 (u, v);                       // -90 (side) ... 0 (mono) ... +90 (side)
            const int bin = juce::jlimit (0, polarBins - 1, (int) ((angle + juce::MathConstants<float>::halfPi) / juce::MathConstants<float>::pi * (float) polarBins));
            power[(size_t) bin] += (u * u + v * v) / (float) n;
        }

        // smooth over the neighbours (a clean shape instead of spikes)
        for (int pass = 0; pass < 2; ++pass)
        {
            auto copy = power;
            for (int b = 0; b < polarBins; ++b)
                power[(size_t) b] = 0.25f * copy[(size_t) juce::jmax (0, b - 1)] + 0.5f * copy[(size_t) b] + 0.25f * copy[(size_t) juce::jmin (polarBins - 1, b + 1)];
        }

        float maxDb = -120.0f;
        for (const float p : power)
            maxDb = std::max (maxDb, 10.0f * std::log10 (juce::jmax (p, 1.0e-12f)));

        float offsetDb;
        if (gainIndex < 4)
        {
            offsetDb = gonioGainDb[gainIndex];
        }
        else
        {
            const float wanted = gonioHasSignal ? juce::jlimit (0.0f, 42.0f, -3.0f - maxDb) : polarOffsetDb;
            polarOffsetDb += (wanted - polarOffsetDb) * (wanted < polarOffsetDb ? 0.35f : 0.04f);
            offsetDb = polarOffsetDb;
        }

        constexpr float rangeDb = 54.0f;
        const float decay = persist == 0 ? 0.55f : (persist == 1 ? 0.28f : 0.12f);       // how fast the shape falls back

        for (int b = 0; b < polarBins; ++b)
        {
            const float db = 10.0f * std::log10 (juce::jmax (power[(size_t) b], 1.0e-12f)) + offsetDb;
            const float level = juce::jlimit (0.0f, 1.0f, (db + rangeDb) / rangeDb);

            auto& shown = polarShown[(size_t) b];
            shown += (level - shown) * (level > shown ? 0.65f : decay);
            polarPeak[(size_t) b] = std::max (shown, polarPeak[(size_t) b] - 0.010f);
        }

        ig.fillAll (gonioBackground);

        auto shapePath = [&] (const std::array<float, polarBins>& levels, bool closed)
        {
            juce::Path path;

            if (closed)
                path.startNewSubPath (cx, cy);

            for (int b = 0; b < polarBins; ++b)
            {
                const float angle = -juce::MathConstants<float>::halfPi + ((float) b + 0.5f) / (float) polarBins * juce::MathConstants<float>::pi;
                const float rr = levels[(size_t) b] * radius;
                const float px = cx + std::sin (angle) * rr, py = cy - std::cos (angle) * rr;

                if (! closed && b == 0)
                    path.startNewSubPath (px, py);
                else
                    path.lineTo (px, py);
            }

            if (closed)
                path.closeSubPath();

            return path;
        };

        // the filled shape, with a glow that gets stronger towards the edge
        juce::ColourGradient fill (colour.withAlpha (0.10f), cx, cy, accent.withAlpha (0.70f), cx, cy - radius, true);
        ig.setGradientFill (fill);
        ig.fillPath (shapePath (polarShown, true));

        // peak line (slowly falling), then the bright outline
        ig.setColour (accent.withAlpha (0.55f));
        ig.strokePath (shapePath (polarPeak, false), juce::PathStrokeType (1.2f));

        ig.setColour (colour.withAlpha (0.25f));
        ig.strokePath (shapePath (polarShown, false), juce::PathStrokeType (6.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        ig.setGradientFill (juce::ColourGradient (colour.brighter (0.5f), cx, cy, accent.brighter (0.4f), cx, cy - radius, true));
        ig.strokePath (shapePath (polarShown, false), juce::PathStrokeType (2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        return;
    }

    // ------------------------------------------------------------ Lissajous and polar: the sound as a moving point
    int lastFlip = 0;
    auto pointOf = [&] (int i, float& px, float& py, int& flip, float& rad)
    {
        const float l = bufL[(size_t) i], r = bufR[(size_t) i];
        float x = (r - l) * 0.5f * gain;                 // 0.5 = 0.7071 (rotation) / 1.4142 (the circle is the loudest possible signal)
        float y = (l + r) * 0.5f * gain;
        keepInCircle (x, y);
        rad = juce::jlimit (0.0f, 1.0f, std::sqrt (x * x + y * y));
        flip = 0;

        if (view == 1 && y < 0.0f)                       // polar: the lower half is folded up
        {
            x = -x;
            y = -y;
            flip = 1;
        }

        px = cx + x * radius;
        py = cy - y * radius;
    };

    if (style == 2)
    {
        // density: the beam leaves a glow where it spends time; the glow fades slowly. Shapes become clear.
        const float keep = persist == 0 ? 0.55f : (persist == 1 ? 0.78f : 0.90f);
        const int size = gonioSize;

        for (auto& d : gonioDensity)
            d *= keep;

        float lastX = 0.0f, lastY = 0.0f;

        for (int i = 0; i < n; ++i)
        {
            float px, py, rad;
            int flip;
            pointOf (i, px, py, flip, rad);

            if (i > 0 && flip == lastFlip)
            {
                const float length = std::sqrt ((px - lastX) * (px - lastX) + (py - lastY) * (py - lastY));
                const int steps = juce::jlimit (1, 48, (int) std::ceil (length));
                const float deposit = 0.055f / (float) steps;           // slow beam (short step) = bright

                for (int st = 0; st < steps; ++st)
                {
                    const float t = (float) (st + 1) / (float) steps;
                    const float x = lastX + (px - lastX) * t, y = lastY + (py - lastY) * t;
                    const int ix = (int) std::floor (x), iy = (int) std::floor (y);
                    const float fx = x - (float) ix, fy = y - (float) iy;

                    if (ix < 0 || iy < 0 || ix >= size - 1 || iy >= size - 1)
                        continue;

                    auto* cell = &gonioDensity[(size_t) (iy * size + ix)];
                    cell[0]        += deposit * (1.0f - fx) * (1.0f - fy);
                    cell[1]        += deposit * fx * (1.0f - fy);
                    cell[size]     += deposit * (1.0f - fx) * fy;
                    cell[size + 1] += deposit * fx * fy;
                }
            }

            lastX = px;
            lastY = py;
            lastFlip = flip;
        }

        // colours: black -> the colour -> bright. The colour moves from the main colour (centre) to the second colour (edge)
        constexpr int lutSize = 1024;
        constexpr float densityMax = 3.0f;
        static std::array<float, lutSize> lut;

        for (int i = 0; i < lutSize; ++i)
        {
            const float d = (float) i / (float) (lutSize - 1) * densityMax;
            lut[(size_t) i] = std::log (1.0f + d * 40.0f) / std::log (1.0f + densityMax * 40.0f);
        }

        constexpr int radialSteps = 64;
        std::array<juce::Colour, radialSteps> radial;
        for (int i = 0; i < radialSteps; ++i)
            radial[(size_t) i] = colour.interpolatedWith (accent, (float) i / (float) (radialSteps - 1)).withMultipliedBrightness (0.85f);

        std::vector<float> dx2 ((size_t) size);
        for (int x = 0; x < size; ++x)
            dx2[(size_t) x] = ((float) x - cx) * ((float) x - cx);

        const float invRadius = 1.0f / radius;
        const float bgR = (float) gonioBackground.getRed(), bgG = (float) gonioBackground.getGreen(), bgB = (float) gonioBackground.getBlue();

        juce::Image::BitmapData data (gonioImage, juce::Image::BitmapData::writeOnly);

        for (int y = 0; y < size; ++y)
        {
            auto* line = reinterpret_cast<juce::PixelARGB*> (data.getLinePointer (y));
            const float* row = &gonioDensity[(size_t) (y * size)];
            const float dy2 = ((float) y - cy) * ((float) y - cy);

            for (int x = 0; x < size; ++x)
            {
                const int index = juce::jmin (lutSize - 1, (int) (row[x] * ((float) (lutSize - 1) / densityMax)));
                const float t = lut[(size_t) index];

                if (t <= 0.0005f)
                {
                    line[x] = juce::PixelARGB (255, gonioBackground.getRed(), gonioBackground.getGreen(), gonioBackground.getBlue());
                    continue;
                }

                const float r = std::sqrt (dx2[(size_t) x] + dy2) * invRadius;
                const auto base = radial[(size_t) juce::jlimit (0, radialSteps - 1, (int) (r * (float) (radialSteps - 1)))];
                const float body = juce::jmin (1.0f, t / 0.55f);                       // dark -> the colour
                const float hot = juce::jmax (0.0f, (t - 0.55f) / 0.45f);              // the colour -> bright
                float rr = bgR + ((float) base.getRed()   - bgR) * body;
                float gg = bgG + ((float) base.getGreen() - bgG) * body;
                float bb = bgB + ((float) base.getBlue()  - bgB) * body;
                rr += (255.0f - rr) * hot * 0.6f;
                gg += (255.0f - gg) * hot * 0.6f;
                bb += (255.0f - bb) * hot * 0.6f;
                line[x] = juce::PixelARGB (255, (juce::uint8) juce::jlimit (0, 255, (int) rr),
                                                (juce::uint8) juce::jlimit (0, 255, (int) gg),
                                                (juce::uint8) juce::jlimit (0, 255, (int) bb));
            }
        }

        return;
    }

    // dots or lines, with a fading trail
    const float fade = persist == 0 ? 0.45f : (persist == 1 ? 0.28f : 0.12f);
    ig.setColour (gonioBackground.withAlpha (fade));
    ig.fillAll();

    const bool lines = (style == 1);
    float lastX = 0.0f, lastY = 0.0f;

    // two passes: a soft halo, then a bright core. The colour goes from the main colour (centre) to the second colour (edge)
    for (int pass = 0; pass < 2; ++pass)
    {
        const bool halo = (pass == 0);
        float lastRad = 0.0f;

        for (int i = 0; i < n; ++i)
        {
            float px, py, rad;
            int flip;
            pointOf (i, px, py, flip, rad);

            const auto base = colour.interpolatedWith (accent, lines ? 0.5f * (rad + lastRad) : rad);
            const auto shown = halo ? base : base.brighter (0.35f);

            if (lines)
            {
                ig.setColour (shown.withAlpha (halo ? 0.22f : 0.85f));

                if (i > 0 && flip == lastFlip)
                    ig.drawLine (lastX, lastY, px, py, halo ? 3.0f : 1.3f);

                lastX = px;
                lastY = py;
                lastFlip = flip;
                lastRad = rad;
            }
            else
            {
                ig.setColour (shown.withAlpha (halo ? 0.28f : 0.95f));
                const float size = halo ? 4.2f : 2.1f;
                ig.fillEllipse (px - size * 0.5f, py - size * 0.5f, size, size);
            }
        }
    }
}

void ParallaxEditor::timerCallback()
{
    const auto& settings = audioProcessor.settings;

    // FFT size changed in the settings? (shared by the spectrogram and the analyzer)
    if (settings.showSpectrogram.load() || settings.showAnalyzer.load())
    {
        const int wantedSize = 2048 << juce::jlimit (0, 3, settings.fftSizeIndex.load());
        if (wantedSize != fftSize)
            rebuildFft (wantedSize);
    }

    // ---- spectrogram
    if (settings.showSpectrogram.load())
    {
        // colour map or range changed? colour the whole picture again
        const int rangeIndex = juce::jlimit (0, 2, settings.range.load());
        if (settings.colourMap.load() != lutMap || settings.customColour.load() != lutCustom || rangeIndex != lutRange
            || settings.floorStyle.load() != lutFloor || settings.sharpness.load() != lutSharp
            || juce::jlimit (0, 2, settings.colourBoost.load()) != lutBoost)
        {
            rebuildColourLut();
            repaintSpectrogramFromLevels();
        }

        const int speedIndex = juce::jlimit (0, 2, settings.speed.load());

        // how many columns this frame (0.5 = one every two frames, 2 = two per frame)
        columnAccumulator += columnsPerFrame[speedIndex];
        int count = (int) columnAccumulator;
        columnAccumulator -= (float) count;

        if (frozen)
            count = 0;                                              // standing still

        const int hop = (int) std::lround (audioProcessor.getCurrentSampleRate() / 30.0);

        for (int k = 0; k < count; ++k)
        {
            // when two columns are added, the older one looks a little further back in time
            const int offset = juce::jmin (maxFftSize - fftSize, (count - 1 - k) * hop / count);

            audioProcessor.copyLatestSamples (bufL.data(), 0, fftSize, offset);
            audioProcessor.copyLatestSamples (bufR.data(), 1, fftSize, offset);

            // signal to analyse: the mix of left and right (the result goes into bufL)
            for (int i = 0; i < fftSize; ++i)
                bufL[(size_t) i] = 0.5f * (bufL[(size_t) i] + bufR[(size_t) i]);

            computeLevels (bufL.data());
            addSpectrogramColumn();
        }

        // hover readout: frequency, note, level and how long ago (a few updates per second)
        if (hoverActive)
        {
            const auto plot = getPlotBounds();

            if (! plot.isEmpty())
            {
                const bool moved = std::abs (hoverPos.x - lastReadoutX) > 0.5f;
                lastReadoutX = hoverPos.x;

                if (moved || ++readoutTick >= 6)
                {
                    readoutTick = 0;

                    const float u = juce::jlimit (0.0f, 0.9999f, (hoverPos.x - plot.getX()) / plot.getWidth());
                    const float v = juce::jlimit (0.0f, 0.9999f, (hoverPos.y - plot.getY()) / plot.getHeight());
                    const int displayCol = (int) (u * (float) spectrogramCols);
                    const int col = (spectrogramWriteCol + displayCol) % spectrogramCols;
                    int zoomTop, zoomHeight;
                    getZoomSource (zoomTop, zoomHeight);
                    const float rowFraction = ((float) zoomTop + v * (float) zoomHeight) / (float) spectrogramRows;
                    const int row = juce::jlimit (0, spectrogramRows - 1, (int) (rowFraction * (float) spectrogramRows));

                    const float db = spectrogramLevels[(size_t) col * (size_t) spectrogramRows + (size_t) row];
                    const float freq = minFreq * std::pow (maxFreq / minFreq, 1.0f - rowFraction);
                    const float secondsAgo = (float) (spectrogramCols - 1 - displayCol) / (30.0f * columnsPerFrame[speedIndex]);

                    readoutLine1 = frequencyText (freq) + "   " + noteName (freq);
                    readoutLine2 = juce::String (db, 1) + " dB   "
                                 + (secondsAgo < 0.05f ? juce::String ("now") : "-" + juce::String (secondsAgo, 1) + " s");
                }
            }
        }
    }

    // ---- name in the header: smooth movement of the parallax
    {
        // the mouse is followed even over the buttons (the position is read here, not from mouse events)
        const float spacing = 14.0f;
        const juce::Rectangle<float> titleBounds ((float) getWidth() - 116.0f - 66.0f - 8.0f - 8.0f * spacing, 4.0f, 8.0f * spacing, 26.0f);
        const auto zone = titleBounds.expanded (170.0f, 70.0f);
        const auto mouse = getLocalPoint (nullptr, juce::Desktop::getInstance().getMainMouseSource().getScreenPosition());

        if (isShowing() && zone.contains (mouse))
            titleTarget = { juce::jlimit (-1.0f, 1.0f, (mouse.x - titleBounds.getCentreX()) / (zone.getWidth() * 0.5f) * 1.6f),
                            juce::jlimit (-1.0f, 1.0f, (mouse.y - titleBounds.getCentreY()) / (zone.getHeight() * 0.5f) * 1.6f) };
        else
            titleTarget = { 0.0f, 0.0f };
    }

    titleParallax += (titleTarget - titleParallax) * 0.30f;

    // ---- analyzer
    if (settings.showAnalyzer.load())
        updateAnalyzer();

    // ---- loudness (the values are measured in the audio thread; here only the display is smoothed)
    if (settings.showLoudness.load())
    {
        const auto& lm = audioProcessor.loudness;
        const int mode = juce::jlimit (0, 2, settings.loudMode.load());

        if (mode != loudModeShown)
        {
            loudModeShown = mode;
            shownMomentary = shownShort = maxMomentary = -120.0f;
            maxMomentaryHold = 0;
        }

        float m, st;                                               // left bar, right bar

        if (mode == 0)
        {
            m = lm.momentary.load();
            st = lm.shortTerm.load();
            shownMomentary += (m - shownMomentary) * 0.5f;
            shownShort += (st - shownShort) * 0.35f;
        }
        else if (mode == 1)
        {
            m = lm.rmsLeft.load();
            st = lm.rmsRight.load();
            shownMomentary += (m - shownMomentary) * 0.45f;
            shownShort += (st - shownShort) * 0.45f;
            m = std::max (m, st);                                  // the hold line follows the louder channel
        }
        else
        {
            const float l = lm.tpLeft.load();
            const float r = lm.tpRight.load();
            shownMomentary = std::max (l, shownMomentary - 1.2f);   // peaks jump up and fall slowly
            shownShort = std::max (r, shownShort - 1.2f);
            shownMomentary = std::max (shownMomentary, -120.0f);
            shownShort = std::max (shownShort, -120.0f);
            m = std::max (l, r);
        }

        if (m > maxMomentary)
        {
            maxMomentary = m;
            maxMomentaryHold = 90;                              // hold the highest momentary value for 3 s
        }
        else if (maxMomentaryHold > 0)
        {
            --maxMomentaryHold;
        }
        else
        {
            maxMomentary = std::max (m, maxMomentary - 0.4f);
        }
    }

    // ---- scope
    if (settings.showScope.load())
        updateScope();

    if (settings.showScope.load())
        syncScopeBar();

    updateResizeLimits();

    // the tone controls only show up when that window is chosen
    if (toneSelected() != lastToneSelected)
    {
        lastToneSelected = toneSelected();
        resized();
        updatePanelVisibility();
    }

    // the offset padlock closes by itself ten seconds after the last change

    // ---- goniometer and correlation
    if (settings.showPhase.load())
    {
        updateGoniometer();

        const float target = audioProcessor.correlation.load();
        corrShown += (target - corrShown) * 0.35f;
        corrInstant = corrShown;                                   // the marker moves exactly with the bar

        for (size_t b = 0; b < 3; ++b)
            bandShown[b] += (audioProcessor.correlationBand[b].load() - bandShown[b]) * 0.25f;

        if (++corrHistoryTick >= 3)                             // 10 values per second
        {
            corrHistoryTick = 0;
            std::move (corrHistory.begin() + 1, corrHistory.end(), corrHistory.begin());
            corrHistory.back() = corrShown;
            corrHistoryCount = std::min (corrHistoryCount + 1, corrHistorySize);
        }

        if (corrShown < corrMinHold)
        {
            corrMinHold = corrShown;
            corrMinFrames = 12;                                 // hold the lowest value for 0.4 s
        }
        else if (corrMinFrames > 0)
        {
            --corrMinFrames;
        }
        else
        {
            corrMinHold = std::min (corrShown, corrMinHold + 0.07f);     // then it follows the bar quickly
        }
    }

    repaint();
}

// Colour of the correlation meter at a value from -1 (opposite phase) to +1 (mono)
juce::Colour ParallaxEditor::corrColourFor (float c) const
{
    const auto& s = audioProcessor.settings;
    const int scheme = juce::jlimit (0, numSchemes - 1, s.corrScheme.load());

    if (scheme == 0)
        return correlationColour (c);

    juce::Colour negative, positive;

    if (scheme == 1)      { negative = juce::Colour (0xffff4fb8); positive = juce::Colour (0xff3ad0ff); }   // neon
    else if (scheme == 2) { negative = juce::Colour (0xff8a5cff); positive = juce::Colour (0xffff9a3c); }   // sunset
    else if (scheme == 3) { negative = juce::Colour (0xff9a9a9a); positive = juce::Colour (0xffffffff); }   // mono
    else if (scheme == 4) { negative = juce::Colour (0xffff9a3c); positive = juce::Colour (0xff35e0c2); }   // aurora
    else if (scheme == 5) { negative = juce::Colour (0xffffd23c); positive = juce::Colour (0xffff4d2e); }   // ember
    else if (scheme == 6) { negative = juce::Colour (0xff7fe8ff); positive = juce::Colour (0xff3a7bff); }   // ocean
    else if (scheme == 7) { negative = juce::Colour (0xffff4fd8); positive = juce::Colour (0xff8a5cff); }   // orchid
    else if (scheme == 8) { negative = juce::Colour (0xfff5ff1f); positive = juce::Colour (0xff39ff14); }   // toxic
    else                  { negative = juce::Colour (0xffbf00ff); positive = juce::Colour (0xffff6a00); }   // voltage

    return negative.interpolatedWith (positive, juce::jlimit (0.0f, 1.0f, (c + 1.0f) * 0.5f));
}

void ParallaxEditor::updateLoudnessControls()
{
    const bool show = audioProcessor.settings.showLoudness.load() && ! settingsButton.getToggleState();
    const int mode = juce::jlimit (0, 2, audioProcessor.settings.loudMode.load());

    resetLoudnessButton.setVisible (show);

    for (int i = 0; i < 3; ++i)
        loudModeButtons[i].setVisible (show);

    loudGraphButton.setVisible (show);

    juce::ignoreUnused (mode);
}

// Colour of the loudness meters at a level: below the target, on the target, above the target
juce::Colour ParallaxEditor::loudColourFor (float lufs, float referenceOverride) const
{
    const auto& s = audioProcessor.settings;
    const int scheme = juce::jlimit (0, numSchemes - 1, s.loudScheme.load());

    juce::Colour low, target, over;

    if (scheme == 0)      { low = juce::Colour (0xff3aa0ff); target = juce::Colour (0xff3ddc84); over = juce::Colour (0xffff4d4d); }   // classic
    else if (scheme == 1) { low = juce::Colour (0xff8a5cff); target = juce::Colour (0xff3ad0ff); over = juce::Colour (0xffff4fb8); }   // neon
    else if (scheme == 2) { low = juce::Colour (0xff8a5cff); target = juce::Colour (0xffff9a3c); over = juce::Colour (0xffff3b3b); }   // sunset
    else if (scheme == 3) { low = juce::Colour (0xff6a6a6a); target = juce::Colour (0xffffffff); over = juce::Colour (0xffff4d4d); }   // mono
    else if (scheme == 4) { low = juce::Colour (0xff35e0c2); target = juce::Colour (0xff95bd7c); over = juce::Colour (0xffff9a3c); }   // aurora
    else if (scheme == 5) { low = juce::Colour (0xffffd23c); target = juce::Colour (0xffff8a3c); over = juce::Colour (0xffff3b3b); }   // ember
    else if (scheme == 6) { low = juce::Colour (0xff3a7bff); target = juce::Colour (0xff7fe8ff); over = juce::Colour (0xffff4d4d); }   // ocean
    else if (scheme == 7) { low = juce::Colour (0xff8a5cff); target = juce::Colour (0xffff4fd8); over = juce::Colour (0xffff4d4d); }   // orchid
    else if (scheme == 8) { low = juce::Colour (0xff14c8ff); target = juce::Colour (0xff39ff14); over = juce::Colour (0xfff5ff1f); }   // toxic
    else                  { low = juce::Colour (0xffbf00ff); target = juce::Colour (0xffff6a00); over = juce::Colour (0xfff5ff1f); }   // voltage

    const int targetIndex = juce::jlimit (0, 5, s.loudTarget.load());
    float reference = targetIndex > 0 ? loudTargets[targetIndex] : -14.0f;

    if (referenceOverride < 999.0f)
        reference = referenceOverride;

    const float x = lufs - reference;

    if (x <= 0.0f)
        return low.interpolatedWith (target, juce::jlimit (0.0f, 1.0f, (x + 12.0f) / 12.0f));

    return target.interpolatedWith (over, juce::jlimit (0.0f, 1.0f, x / 3.0f));
}

// Colour of the signature taken from the colour map
juce::ColourGradient ParallaxEditor::makeColourMapGradient (juce::Rectangle<float> area, float alpha) const
{
    // the dark end of most maps is left out so the text stays readable
    auto colourAt = [this, alpha] (float k)
    {
        const float t = 0.35f + 0.65f * k;
        return colourLut[(size_t) (t * 255.0f + 0.5f)].withAlpha (alpha);
    };

    juce::ColourGradient grad (colourAt (0.0f), area.getX(), 0.0f, colourAt (1.0f), area.getRight(), 0.0f, false);

    for (int i = 1; i < 8; ++i)
        grad.addColour ((double) i / 8.0, colourAt ((float) i / 8.0f));

    return grad;
}

// ---------------------------------------------------------------- drawing

// "Made by Mugen": infinity logo + wide-spaced capitals ("mugen" means infinity in Japanese)
void ParallaxEditor::drawSignature (juce::Graphics& g)
{
    const auto& s = audioProcessor.settings;
    const int style = juce::jlimit (0, 2, s.signatureStyle.load());
    const int colourMode = juce::jlimit (0, 2, s.signatureColourMode.load());

    float x = 14.0f;
    const float cy = 16.0f;                                   // middle of the 32 px header

    const float totalWidth = (style == 0) ? 160.0f : (style == 1 ? 110.0f : 124.0f);
    const juce::Rectangle<float> bounds (x, 0.0f, totalWidth, 32.0f);

    auto applyColour = [&] (float alpha)
    {
        if (colourMode == 0)
            g.setGradientFill (makeColourMapGradient (bounds, alpha));
        else if (colourMode == 1)
            g.setColour (juce::Colours::white.withAlpha (alpha));
        else
            g.setColour (juce::Colour (s.signatureColour.load()).withAlpha (alpha));
    };

    if (style == 2)
    {
        applyColour (0.95f);
        g.setFont (14.0f);
        g.drawText ("Made by Mugen", juce::Rectangle<int> ((int) x, 0, 124, 32), juce::Justification::centredLeft);
        return;
    }

    if (style == 0)
    {
        g.setColour (juce::Colours::white.withAlpha (0.45f));
        g.setFont (8.5f);
        g.drawText ("MADE BY", juce::Rectangle<int> ((int) x, 10, 46, 12), juce::Justification::centredLeft);
        x += 50.0f;
    }

    // logo: infinity sign with a soft glow
    {
        juce::Path logo = makeInfinityPath (26.0f, 13.0f);
        logo.applyTransform (juce::AffineTransform::translation (x + 13.0f, cy));

        applyColour (0.22f);
        g.strokePath (logo, juce::PathStrokeType (4.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        applyColour (1.0f);
        g.strokePath (logo, juce::PathStrokeType (1.8f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        x += 34.0f;
    }

    // wordmark: wide-spaced capitals, each letter in its own cell (drawn twice, slightly apart, to look bolder)
    g.setFont (15.0f);
    applyColour (0.95f);

    const char* letters[] = { "M", "U", "G", "E", "N" };
    for (int i = 0; i < 5; ++i)
    {
        const float lx = x + (float) i * 15.0f;
        g.drawText (letters[i], juce::Rectangle<float> (lx, 0.0f, 15.0f, 32.0f), juce::Justification::centred);
        g.drawText (letters[i], juce::Rectangle<float> (lx + 0.5f, 0.0f, 15.0f, 32.0f), juce::Justification::centred);
    }
}

void ParallaxEditor::drawSpectrogram (juce::Graphics& g)
{
    const auto plot = getPlotBounds();

    if (plot.isEmpty())
        return;

    const auto& s = audioProcessor.settings;
    const auto dest = plot.toNearestInt();

    // pure black behind the picture, with softly rounded corners
    juce::Path frame;
    frame.addRoundedRectangle (plot, 8.0f);

    g.setColour (juce::Colours::black);
    g.fillPath (frame);

    {
        juce::Graphics::ScopedSaveState clipState (g);
        g.reduceClipRegion (frame);

        // the picture is a circular buffer: the oldest column sits at the write position
        g.setImageResamplingQuality (juce::Graphics::highResamplingQuality);

        int zoomTop, zoomHeight;
        getZoomSource (zoomTop, zoomHeight);

        const int partA = spectrogramCols - spectrogramWriteCol;
        const int destA = (int) std::lround ((double) dest.getWidth() * (double) partA / (double) spectrogramCols);

        g.drawImage (spectrogramImage, dest.getX(), dest.getY(), destA, dest.getHeight(),
                     spectrogramWriteCol, zoomTop, partA, zoomHeight);

        if (spectrogramWriteCol > 0)
            g.drawImage (spectrogramImage, dest.getX() + destA, dest.getY(), dest.getWidth() - destA, dest.getHeight(),
                         0, zoomTop, spectrogramWriteCol, zoomHeight);

        // soft shading at the top and bottom edges
        g.setGradientFill (juce::ColourGradient (juce::Colours::black.withAlpha (0.35f), 0.0f, plot.getY(),
                                                 juce::Colours::transparentBlack, 0.0f, plot.getY() + 18.0f, false));
        g.fillRect (plot.withHeight (18.0f));

        g.setGradientFill (juce::ColourGradient (juce::Colours::black.withAlpha (0.35f), 0.0f, plot.getBottom(),
                                                 juce::Colours::transparentBlack, 0.0f, plot.getBottom() - 18.0f, false));
        g.fillRect (plot.withTop (plot.getBottom() - 18.0f));
    }

    g.setColour (juce::Colour (currentTheme.edge).withAlpha (juce::jmax (0.14f, currentTheme.edgeAlpha)));
    g.drawRoundedRectangle (plot, 8.0f, 1.0f);

    if (frozen)
    {
        g.setColour (juce::Colour (0xffffb84a));
        g.setFont (juce::FontOptions (11.0f).withStyle ("Bold"));
        g.drawText ("FROZEN", plot.toNearestInt().reduced (10, 6).removeFromTop (14), juce::Justification::centredRight);
    }

    // frequency grid and labels
    {
        float zoomLo, zoomHi;
        getZoomRange (zoomLo, zoomHi);

        const float freqs[] = { 20, 30, 40, 50, 60, 80, 100, 150, 200, 300, 400, 500, 700, 1000, 1500, 2000, 3000, 4000, 5000, 7000, 10000, 15000, 20000 };
        float lastLabelY = 1.0e9f;

        g.setFont (11.0f);
        for (const float f : freqs)
        {
            if (f < zoomLo * 0.999f || f > zoomHi * 1.001f)
                continue;

            const float y = plot.getBottom() - plot.getHeight() * std::log (f / zoomLo) / std::log (zoomHi / zoomLo);

            if (std::abs (lastLabelY - y) < 17.0f)
                continue;                                      // too close to the previous label

            lastLabelY = y;
            g.setColour (juce::Colours::white.withAlpha (0.10f));
            g.drawHorizontalLine ((int) y, plot.getX(), plot.getRight());
            g.setColour (juce::Colours::white.withAlpha (0.6f));
            g.drawText (f >= 1000.0f ? juce::String (f / 1000.0f, f == 1500.0f ? 1 : 0) + "k" : juce::String ((int) f),
                        juce::Rectangle<int> ((int) plot.getX() - 36, (int) y - 7, 32, 14), juce::Justification::centredRight);
        }
    }

    // time labels
    const float columnsPerSecond = 30.0f * columnsPerFrame[juce::jlimit (0, 2, s.speed.load())];
    const float span = (float) spectrogramCols / columnsPerSecond;

    {
        g.setColour (juce::Colours::white.withAlpha (0.5f));
        g.drawText ("-" + juce::String ((int) std::lround (span)) + " s",
                    juce::Rectangle<int> ((int) plot.getX(), (int) plot.getBottom() + 3, 60, 14), juce::Justification::centredLeft);
        g.drawText ("now", juce::Rectangle<int> ((int) plot.getRight() - 60, (int) plot.getBottom() + 3, 60, 14),
                    juce::Justification::centredRight);
    }

    // colour scale on the right
    const float displayMinDb = rangeTable[juce::jlimit (0, 2, s.range.load())];
    const float barX = plot.getRight() + 8.0f;
    const int barHeight = (int) plot.getHeight();

    for (int y = 0; y < barHeight; ++y)
    {
        const float t = 1.0f - (float) y / (float) juce::jmax (1, barHeight - 1);
        g.setColour (colourLut[(size_t) (t * 255.0f + 0.5f)]);
        g.fillRect (barX, plot.getY() + (float) y, 8.0f, 1.0f);
    }

    g.setFont (10.0f);
    g.setColour (juce::Colours::white.withAlpha (0.55f));
    g.drawText ("0", juce::Rectangle<int> ((int) barX + 10, (int) plot.getY() - 2, 26, 12), juce::Justification::centredLeft);
    g.drawText (juce::String ((int) displayMinDb), juce::Rectangle<int> ((int) barX + 10, (int) plot.getBottom() - 10, 30, 12),
                juce::Justification::centredLeft);
    g.drawText ("dB", juce::Rectangle<int> ((int) barX + 10, (int) plot.getCentreY() - 6, 26, 12), juce::Justification::centredLeft);

    // hover readout: the box follows the mouse
    if (hoverActive)
    {
        g.setColour (juce::Colours::white.withAlpha (0.35f));
        g.drawHorizontalLine ((int) hoverPos.y, plot.getX(), plot.getRight());
        g.drawVerticalLine ((int) hoverPos.x, plot.getY(), plot.getBottom());

        juce::Rectangle<float> box (0.0f, 0.0f, 168.0f, 40.0f);
        float bx = hoverPos.x + 16.0f;
        if (bx + box.getWidth() > plot.getRight())
            bx = hoverPos.x - 16.0f - box.getWidth();
        float by = hoverPos.y - box.getHeight() - 12.0f;
        if (by < plot.getY())
            by = hoverPos.y + 18.0f;
        box.setPosition (bx, by);

        g.setColour (juce::Colour (0xee1a2027));
        g.fillRoundedRectangle (box, 6.0f);
        g.setColour (juce::Colours::white.withAlpha (0.18f));
        g.drawRoundedRectangle (box, 6.0f, 1.0f);

        auto inner = box.toNearestInt().reduced (9, 5);
        g.setFont (12.0f);
        g.setColour (juce::Colours::white);
        g.drawText (readoutLine1, inner.removeFromTop (16), juce::Justification::centredLeft);
        g.setColour (juce::Colours::white.withAlpha (0.7f));
        g.drawText (readoutLine2, inner, juce::Justification::centredLeft);
    }
}

void ParallaxEditor::drawScope (juce::Graphics& g, juce::Rectangle<float> area)
{
    const auto& s = audioProcessor.settings;

    // solid colours only: input (bass) and sidechain (kick)
    const auto colourInput = scopeInputColour();
    const auto colourSide  = scopeSideColour();
    const int mode = juce::jlimit (0, 4, scopeModeShown);       // 0 L, 1 R, 2 mono, 3 L/R two lanes, 4 L/R one lane
    const float barHeight = exportingScope ? 0.0f : scopeBarHeight;
    const auto plotArea = area.withTrimmedBottom (barHeight);   // the mini bar sits under it

    g.setColour (juce::Colours::black);
    g.fillRoundedRectangle (area, 8.0f);
    g.setColour (juce::Colour (currentTheme.edge).withAlpha (juce::jmax (0.14f, currentTheme.edgeAlpha)));
    g.drawRoundedRectangle (area, 8.0f, 1.0f);

    using Tint = std::array<juce::uint32, scopeTintCols>;
    struct Trace { const ScopeBuffer* data; juce::Colour colour; bool isInput; const Tint* tint = nullptr; };

    const bool tinted = s.scopeTint.load() != 0 && scopeTintValid;
    const float glow = juce::jlimit (0.0f, 1.0f, s.scopeGlow.load());

    // title
    const int filterIndex = juce::jlimit (0, ParallaxProcessor::numScopeFilters - 1, s.scopeFilter.load());
    juce::String title = "SCOPE   " + scopeLabel + (scopeSynced ? juce::String ("  (beat sync)")
                                                                 : (scopeLimited ? "  (too long for the history, showing the last " + juce::String (scopeWindowSeconds, 0) + " s)"
                                                                                 : "  " + scopeFreeLabel))
                         + (filterIndex == 0 ? juce::String ("   real signal")
                                             : "   low-pass " + juce::String ((int) ParallaxProcessor::scopeCutoffs[filterIndex]) + " Hz");

    if (scopeDeltaShown)
        title += "   DELTA: input - sidechain";

    if (scopeSynced && s.scopeAutoAlign.load() != 0)
    {
        if (autoPending)
            title += "   auto-align: waiting for the first kick...";
        else if (autoOffsetValid)
            title += "   auto-align " + juce::String (autoOffsetMs >= 0.0f ? "+" : "") + juce::String (autoOffsetMs, 1) + " ms"
                     + (std::abs (autoBeatShift) > 0.01 ? "  " + juce::String (autoBeatShift > 0.0 ? "+" : "") + juce::String (autoBeatShift, 0) + " beat" + (std::abs (autoBeatShift) > 1.5 ? "s" : "") : juce::String());
    }

    if (scopeZoomShown > 1.01f)
        title += "   ZOOM x" + juce::String (scopeZoomShown, scopeZoomShown < 10.0f ? 1 : 0) + "  (double-click: back)";

    g.setColour (juce::Colours::white.withAlpha (0.45f));
    g.setFont (11.0f);
    g.drawText (title, area.toNearestInt().reduced (8, 3).removeFromTop (14), juce::Justification::centredLeft);

    // legend (top right)
    const auto colourLeft  = (mode == 4) ? colourInput.darker (0.35f) : colourInput;
    const auto colourRight = (mode == 4) ? colourInput.brighter (0.35f) : colourInput;
    {
        auto legend = area.toNearestInt().reduced (8, 3).removeFromTop (14);
        auto entry = [&] (const juce::String& name, juce::Colour c, bool rainbow = false)
        {
            auto r = legend.removeFromRight (74);
            g.setColour (c);

            if (rainbow)
            {
                static const juce::uint32 stripe[5] = { 0xffff3232, 0xffff961e, 0xff46dc64, 0xff4696ff, 0xffb46eff };
                for (int k = 0; k < 5; ++k)
                {
                    g.setColour (juce::Colour (stripe[k]));
                    g.fillRect ((float) r.getX() + 3.0f * (float) k, (float) r.getCentreY() - 1.25f, 3.0f, 2.5f);
                }
            }
            else
            {
                g.drawLine ((float) r.getX(), (float) r.getCentreY(), (float) r.getX() + 14.0f, (float) r.getCentreY(), 2.5f);
            }

            g.setColour (juce::Colours::white.withAlpha (0.7f));
            g.drawText (name, r.withTrimmedLeft (18), juce::Justification::centredLeft);
        };

        if (scopeSideActive)
            entry ("Sidechain", colourSide);

        if (mode == 4)
        {
            entry ("Right", colourRight);
            entry ("Left", colourLeft);
        }
        else
        {
            entry (scopeDeltaShown ? "Delta" : (mode == 0 ? "Left" : (mode == 1 ? "Right" : (mode == 3 ? "L / R" : "Input"))), colourInput, tinted);
        }
    }

    if (frozen)
    {
        g.setColour (juce::Colour (0xffffb84a));
        g.setFont (juce::FontOptions (11.0f).withStyle ("Bold"));
        g.drawText ("FROZEN", plotArea.toNearestInt().reduced (8, 4).removeFromBottom (14), juce::Justification::centredRight);
    }

    const float gainLinear = std::pow (10.0f, juce::jlimit (-36.0f, 36.0f, s.scopeGainDb.load()) / 20.0f);

    // where the lanes are (the mouse measurement needs it)
    if (! exportingScope)
    {
        scopeGainLinearShown = gainLinear;
        scopeLaneCount = (mode == 3) ? 2 : 1;

        if (mode == 3)
        {
            auto top = plotArea;
            auto bottom = top.removeFromBottom (plotArea.getHeight() * 0.5f);
            scopeLanes = { top, bottom };
        }
        else
        {
            scopeLanes = { plotArea, plotArea };
        }
    }

    const float thickness = juce::jmax (1.2f, s.lineThickness.load());



    // one lane: the dB grid, the time labels (top lane only), the traces and the clip marks
    auto drawLane = [&] (juce::Rectangle<float> lane, bool withTimeLabels, const char* tag, const std::vector<Trace>& traces)
    {
        // without a sidechain the wave uses both colours of the scheme: first colour near the zero line, second colour at the peaks
        const bool ampGradient = ! tinted && ! scopeSideActive && mode != 4 && s.scopeScheme.load() != 0 && colourSide.getARGB() != colourInput.getARGB();
        const float cy = lane.getCentreY();
        // the numbers live in a strip on the left; the picture is drawn to the right of it, never over the numbers
        const auto plot = lane.withTrimmedLeft (30.0f);
        const float half = lane.getHeight() * 0.5f - 8.0f;

        // vertical lines: the (visible part of the) window split in four, with the time at each line
        {
            const double startMs = scopeViewStartSeconds * 1000.0;
            const double windowMs = scopeWindowSeconds * 1000.0;
            auto timeText = [] (double ms)
            {
                if (ms >= 1000.0)  return juce::String (ms / 1000.0, 2) + " s";
                if (ms >= 100.0)   return juce::String ((int) std::lround (ms)) + " ms";
                return juce::String (ms, 1) + " ms";
            };

            g.setFont (9.0f);

            for (int k = 1; k <= 4; ++k)
            {
                const float x = plot.getX() + plot.getWidth() * (float) k / 4.0f;

                if (k < 4)
                {
                    g.setColour (juce::Colours::white.withAlpha (0.06f));
                    g.drawVerticalLine ((int) x, lane.getY() + (withTimeLabels ? 16.0f : 2.0f), lane.getBottom());
                }

                if (k == 4 || ! withTimeLabels)
                    continue;                                   // the settings gear is in that corner

                g.setColour (juce::Colours::white.withAlpha (0.32f));
                g.drawText (timeText (startMs + windowMs * (double) k / 4.0),
                            juce::Rectangle<float> (x - 62.0f, lane.getY() + 15.0f, 58.0f, 11.0f).toNearestInt(),
                            juce::Justification::centredRight);
            }
        }

        // grid calibrated in dB: the centre line is silence, the other lines are real levels (dBFS) and follow the gain
        g.setColour (juce::Colours::white.withAlpha (0.16f));
        g.drawHorizontalLine ((int) cy, plot.getX(), lane.getRight());

        {
            static constexpr float levelsDb[] = { 0.0f, -6.0f, -12.0f, -18.0f, -24.0f, -36.0f, -48.0f };
            float lastLineOffset = 0.0f;
            float lastLabelOffset = -100.0f;
            g.setFont (9.0f);

            for (const float db : levelsDb)
            {
                const float offset = std::pow (10.0f, db / 20.0f) * gainLinear * half;

                // outside the card, or too close to the line before (crowded): skip it
                if (offset > half + 0.5f || offset < 5.0f || (lastLineOffset > 0.0f && lastLineOffset - offset < 5.0f))
                    continue;

                lastLineOffset = offset;

                const bool full = (db == 0.0f);
                g.setColour (juce::Colours::white.withAlpha (full ? 0.20f : 0.07f));
                g.drawHorizontalLine ((int) (cy - offset), plot.getX(), lane.getRight());
                g.drawHorizontalLine ((int) (cy + offset), plot.getX(), lane.getRight());

                if (offset >= 13.0f && (lastLabelOffset < 0.0f || lastLabelOffset - offset >= 12.0f))
                {
                    lastLabelOffset = offset;
                    g.setColour (juce::Colours::white.withAlpha (0.45f));
                    const auto text = juce::String ((int) db);
                    g.drawText (text, juce::Rectangle<float> (lane.getX() + 4.0f, cy - offset - 5.5f, 24.0f, 11.0f).toNearestInt(), juce::Justification::centredRight);
                    g.drawText (text, juce::Rectangle<float> (lane.getX() + 4.0f, cy + offset - 5.5f, 24.0f, 11.0f).toNearestInt(), juce::Justification::centredRight);
                }
            }

            g.setColour (juce::Colours::white.withAlpha (0.30f));
            g.drawText ("dB", juce::Rectangle<float> (lane.getX() + 4.0f, cy - 5.5f, 24.0f, 11.0f).toNearestInt(), juce::Justification::centredRight);
        }

        if (scopeCount < 2)
            return;

        juce::Graphics::ScopedSaveState state (g);
        g.reduceClipRegion (plot.toNearestInt());

        auto xFor = [&] (int i)
        {
            return plot.getX() + plot.getWidth() * (float) i / (float) (scopeCount - 1);
        };
        auto yFor = [&] (float v)
        {
            // up to the very border of the card, so a signal above 0 dBFS is still drawn as a shape
            const float limit = half + 7.0f;
            return cy - juce::jlimit (-limit, limit, v * gainLinear * half);
        };

        // draws samples [i0, i1) as a line (few samples per pixel) or as a min/max band (many samples per pixel)
        auto fillFor = [&] (juce::Colour c, float alphaMul)
        {
            if (ampGradient && c.withAlpha (1.0f) == colourInput.withAlpha (1.0f))
            {
                const float a = c.getFloatAlpha() * alphaMul;
                juce::ColourGradient gr (colourSide.withAlpha (a), 0.0f, cy - half, colourSide.withAlpha (a), 0.0f, cy + half, false);
                gr.addColour (0.5, colourInput.withAlpha (a));
                g.setGradientFill (gr);
            }
            else
            {
                g.setColour (c.withMultipliedAlpha (alphaMul));
            }
        };

        auto drawRange = [&] (const ScopeBuffer& data, int i0, int i1, juce::Colour colour, const Tint* tint)
        {
            if (i1 - i0 < 2)
                return;

            const float alpha = colour.getFloatAlpha();
            auto columnOf = [&] (int i) { return juce::jmin (scopeTintCols - 1, (int) ((int64_t) i * scopeTintCols / juce::jmax (1, scopeCount))); };
            auto colourOfColumn = [&] (int col) { return tint != nullptr ? juce::Colour ((*tint)[(size_t) col]).withAlpha (alpha) : colour; };

            fillFor (colour, 1.0f);

            if (plot.getWidth() / (float) scopeCount >= 0.5f)
            {
                // soft halo (stronger with the Glow slider), then the line itself
                auto strokeLine = [&] (const juce::Path& p, juce::Colour c)
                {
                    const auto curved = juce::PathStrokeType::curved;
                    const auto rounded = juce::PathStrokeType::rounded;

                    if (glow > 0.0f)
                    {
                        fillFor (c, 0.10f * glow);
                        g.strokePath (p, juce::PathStrokeType (thickness * 9.0f, curved, rounded));
                        fillFor (c, 0.18f * glow);
                        g.strokePath (p, juce::PathStrokeType (thickness * 5.5f, curved, rounded));
                        fillFor (c, 0.30f * glow);
                        g.strokePath (p, juce::PathStrokeType (thickness * 2.8f, curved, rounded));
                    }

                    fillFor (c, 0.16f);
                    g.strokePath (p, juce::PathStrokeType (thickness * 3.4f, curved, rounded));
                    fillFor (c, 1.0f);
                    g.strokePath (p, juce::PathStrokeType (thickness, curved, rounded));
                };

                juce::Path p;
                int runColumn = tint != nullptr ? columnOf (i0) : 0;

                for (int i = i0; i < i1; ++i)
                {
                    const float x = xFor (i), y = yFor (data[(size_t) i]);

                    if (i == i0)
                    {
                        p.startNewSubPath (x, y);
                    }
                    else if (tint != nullptr && columnOf (i) != runColumn)
                    {
                        p.lineTo (x, y);
                        strokeLine (p, colourOfColumn (runColumn));
                        p.clear();
                        p.startNewSubPath (x, y);
                        runColumn = columnOf (i);
                    }
                    else
                    {
                        p.lineTo (x, y);
                    }
                }

                strokeLine (p, tint != nullptr ? colourOfColumn (runColumn) : colour);
            }
            else
            {
                const int x0 = (int) std::floor (xFor (i0));
                const int x1 = (int) std::ceil (xFor (i1 - 1));

                for (int px = x0; px <= x1; ++px)
                {
                    const int s0 = juce::jlimit (i0, i1 - 1, (int) std::floor (((float) px - plot.getX()) / plot.getWidth() * (float) (scopeCount - 1)));
                    const int s1 = juce::jlimit (i0, i1 - 1, (int) std::ceil (((float) (px + 1) - plot.getX()) / plot.getWidth() * (float) (scopeCount - 1)));

                    float lo = data[(size_t) s0], hi = lo;
                    for (int i = s0; i <= s1; ++i)
                    {
                        lo = std::min (lo, data[(size_t) i]);
                        hi = std::max (hi, data[(size_t) i]);
                    }

                    if (tint != nullptr)
                        g.setColour (colourOfColumn (columnOf (s0)));

                    const float yTop = yFor (hi);
                    g.fillRect ((float) px, yTop, 1.0f, juce::jmax (1.0f, yFor (lo) - yTop));
                }
            }
        };

        auto drawTrace = [&] (const ScopeBuffer& data, juce::Colour colour, const Tint* tint)
        {
            if (scopeSynced && scopeFilled < scopeCount)
            {
                drawRange (data, scopeFilled, scopeCount, colour.withAlpha (0.3f), tint);   // previous cycle, dimmed
                drawRange (data, 0, scopeFilled, colour, tint);                              // current cycle
            }
            else
            {
                drawRange (data, 0, scopeCount, colour, tint);
            }
        };

        for (const auto& t : traces)
            drawTrace (*t.data, t.colour, tinted ? t.tint : nullptr);

        // clip indicators: the part above 0 dBFS in red, and the border of the card where it happens
        if (s.scopeClip.load() != 0)
        {
            const juce::Colour red (0xffff3b3b);
            const float yTop0 = yFor (1.0f), yBot0 = yFor (-1.0f);
            const float dx = juce::jmax (1.0f, plot.getWidth() / (float) (scopeCount - 1));
            bool clipped = false;

            g.setColour (red.withAlpha (0.55f));

            for (const auto& t : traces)
            {
                if (! t.isInput)
                    continue;

                for (int i = 0; i < scopeCount; ++i)
                {
                    const float v = (*t.data)[(size_t) i];

                    if (v > 1.0f)
                    {
                        const float y = yFor (v);
                        if (y < yTop0)
                            g.fillRect (xFor (i) - dx * 0.5f, y, dx, yTop0 - y);

                        g.fillRect (xFor (i) - dx * 0.5f, lane.getY() + 1.0f, dx, 2.0f);
                        clipped = true;
                    }
                    else if (v < -1.0f)
                    {
                        const float y = yFor (v);
                        if (y > yBot0)
                            g.fillRect (xFor (i) - dx * 0.5f, yBot0, dx, y - yBot0);

                        g.fillRect (xFor (i) - dx * 0.5f, lane.getBottom() - 3.0f, dx, 2.0f);
                        clipped = true;
                    }
                }
            }

            if (clipped)
            {
                g.setColour (red);
                g.setFont (juce::FontOptions (10.0f).withStyle ("Bold"));
                g.drawText ("CLIP", lane.toNearestInt().reduced (8, 4).removeFromBottom (14), juce::Justification::centredLeft);
            }
        }

        // lane tag (L / R)
        if (tag[0] != '\0')
        {
            g.setColour (juce::Colours::white.withAlpha (0.6f));
            g.setFont (juce::FontOptions (10.0f).withStyle ("Bold"));
            g.drawText (tag, juce::Rectangle<float> (plot.getX() + 4.0f, lane.getY() + (withTimeLabels ? 28.0f : 3.0f), 14.0f, 12.0f).toNearestInt(),
                        juce::Justification::centredLeft);
        }

        // position marker while the DAW plays
        if (scopeSynced && scopeFilled > 0 && scopeFilled < scopeCount)
        {
            g.setColour (juce::Colours::white.withAlpha (0.35f));
            g.drawVerticalLine ((int) xFor (scopeFilled), lane.getY(), lane.getBottom());
        }
    };

    auto withSide = [&] (std::vector<Trace> v)
    {
        if (scopeSideActive)
            v.insert (v.begin(), { &scopeDataSide, colourSide, false });      // the kick goes underneath

        return v;
    };

    if (mode == 3)
    {
        auto top = plotArea;
        auto bottom = top.removeFromBottom (plotArea.getHeight() * 0.5f);

        drawLane (top, true, "L", withSide ({ { &scopeData, colourInput, true, &scopeTintA } }));
        drawLane (bottom, false, "R", withSide ({ { &scopeDataR, colourInput, true, &scopeTintB } }));

        g.setColour (juce::Colours::white.withAlpha (0.14f));
        g.drawHorizontalLine ((int) bottom.getY(), area.getX() + 1.0f, area.getRight() - 1.0f);
    }
    else if (mode == 4)
    {
        drawLane (plotArea, true, "", withSide ({ { &scopeData, colourLeft, true, &scopeTintA }, { &scopeDataR, colourRight, true, &scopeTintB } }));
    }
    else
    {
        drawLane (plotArea, true, "", withSide ({ { &scopeData, colourInput, true, &scopeTintA } }));
    }

    // measurement: drag with the mouse to read the time, frequency, note and level between two points
    if (measureActive && ! exportingScope)
    {
        const auto plotX = plotArea.withTrimmedLeft (30.0f);
        const float dx = std::abs (measureEnd.x - measureStart.x);
        const double seconds = (double) dx / (double) juce::jmax (1.0f, plotX.getWidth()) * scopeWindowSeconds;

        auto levelAt = [&] (juce::Point<float> p, double& db)
        {
            const auto& lane = (scopeLaneCount == 2 && p.y > scopeLanes[1].getY()) ? scopeLanes[1] : scopeLanes[0];
            const float half = lane.getHeight() * 0.5f - 8.0f;
            const float value = (lane.getCentreY() - p.y) / juce::jmax (1.0f, half * scopeGainLinearShown);
            db = std::abs (value) > 1.0e-5f ? 20.0 * std::log10 (std::abs (value)) : -100.0;
        };

        double dbStart = 0.0, dbEnd = 0.0;
        levelAt (measureStart, dbStart);
        levelAt (measureEnd, dbEnd);

        juce::String text;
        if (seconds > 0.0)
        {
            const double hz = 1.0 / seconds;
            text = (seconds >= 1.0 ? juce::String (seconds, 2) + " s" : juce::String (seconds * 1000.0, 2) + " ms")
                   + "   " + juce::String (hz, hz < 100.0 ? 1 : 0) + " Hz   " + noteNameFor (hz) + "   ";
        }

        text += juce::String (dbEnd, 1) + " dBFS   (" + juce::String (dbEnd - dbStart, 1) + " dB)";

        g.setColour (juce::Colours::white.withAlpha (0.55f));
        g.drawVerticalLine ((int) measureStart.x, plotArea.getY() + 2.0f, plotArea.getBottom() - 2.0f);
        g.drawVerticalLine ((int) measureEnd.x, plotArea.getY() + 2.0f, plotArea.getBottom() - 2.0f);
        g.setColour (juce::Colours::white.withAlpha (0.9f));
        g.drawLine (measureStart.x, measureStart.y, measureEnd.x, measureEnd.y, 1.2f);
        g.fillEllipse (measureStart.x - 3.0f, measureStart.y - 3.0f, 6.0f, 6.0f);
        g.fillEllipse (measureEnd.x - 3.0f, measureEnd.y - 3.0f, 6.0f, 6.0f);

        g.setFont (juce::FontOptions (11.0f).withStyle ("Bold"));
        const float width = (float) juce::GlyphArrangement::getStringWidthInt (juce::Font (juce::FontOptions (11.0f)), text) + 16.0f;
        juce::Rectangle<float> box (juce::jlimit (area.getX() + 4.0f, area.getRight() - width - 4.0f, measureEnd.x + 10.0f),
                                    juce::jlimit (area.getY() + 4.0f, area.getBottom() - 24.0f - barHeight, measureEnd.y - 28.0f), width, 20.0f);
        g.setColour (juce::Colours::black.withAlpha (0.85f));
        g.fillRoundedRectangle (box, 4.0f);
        g.setColour (juce::Colours::white.withAlpha (0.35f));
        g.drawRoundedRectangle (box, 4.0f, 1.0f);
        g.setColour (juce::Colours::white);
        g.drawText (text, box.toNearestInt(), juce::Justification::centred);
    }
}

void ParallaxEditor::drawGoniometer (juce::Graphics& g, juce::Rectangle<float> area)
{
    drawCard (g, area);

    const auto& s = audioProcessor.settings;
    const int view = juce::jlimit (0, 2, s.gonioView.load());

    g.setFont (11.0f);
    g.setColour (juce::Colours::white.withAlpha (0.5f));
    auto header = area.toNearestInt().reduced (12, 8).removeFromTop (14);
    g.drawText ("GONIOMETER", header, juce::Justification::centredLeft);

    // readouts: stereo width and balance
    if (gonioHasSignal)
    {
        const float balance = gonioBalanceDb;
        const juce::String balanceText = std::abs (balance) < 0.5f ? juce::String ("Centre")
                                         : juce::String (balance < 0 ? "L " : "R ") + juce::String (std::abs (balance), 1) + " dB";
        header.removeFromRight (22);                                   // room for the gear
        g.setColour (gonioAccentColour().withAlpha (0.9f));
        g.drawText ("Width " + juce::String (juce::roundToInt (gonioWidthShown)) + "%   " + balanceText,
                    header, juce::Justification::centredRight);
    }

    // square picture in the middle of the card
    const float side = juce::jmax (40.0f, juce::jmin (area.getWidth(), area.getHeight()) - 36.0f);
    const juce::Rectangle<float> square (area.getCentreX() - side * 0.5f, area.getCentreY() - side * 0.5f + 8.0f, side, side);

    if (! gonioImage.isNull())
    {
        g.setImageResamplingQuality (juce::Graphics::highResamplingQuality);
        g.drawImage (gonioImage, square, juce::RectanglePlacement::stretchToFit);
    }

    float icx, icy, iradius;
    gonioGeometry (view, (float) gonioSize, icx, icy, iradius);
    const float scale = side / (float) gonioSize;
    const float radius = iradius * scale;
    const juce::Point<float> centre (square.getX() + icx * scale, square.getY() + icy * scale);

    auto line = [&] (float x1, float y1, float x2, float y2, float alpha)
    {
        g.setColour (juce::Colours::white.withAlpha (alpha));
        g.drawLine (centre.x + x1, centre.y + y1, centre.x + x2, centre.y + y2, 1.0f);
    };

    auto arc = [&] (float r, float alpha)
    {
        g.setColour (juce::Colours::white.withAlpha (alpha));

        if (view == 0)
        {
            g.drawEllipse (centre.x - r, centre.y - r, r * 2.0f, r * 2.0f, 1.0f);
        }
        else
        {
            juce::Path p;
            p.addCentredArc (centre.x, centre.y, r, r, 0.0f, -juce::MathConstants<float>::halfPi, juce::MathConstants<float>::halfPi, true);
            g.strokePath (p, juce::PathStrokeType (1.0f));
        }
    };

    auto label = [&] (const juce::String& text, float x, float y)
    {
        g.drawText (text, juce::Rectangle<float> (centre.x + x - 14.0f, centre.y + y - 7.0f, 28.0f, 14.0f), juce::Justification::centred);
    };

    g.setFont (11.0f);

    if (view == 0)
    {
        // full circle: rings, mid and side axes, left and right diagonals
        arc (radius, 0.18f);
        arc (radius * 0.5f, 0.07f);
        line (0, -radius, 0, radius, 0.10f);
        line (-radius, 0, radius, 0, 0.10f);
        const float d = radius * 0.70710678f;
        line (-d, -d, d, d, 0.10f);
        line (-d, d, d, -d, 0.10f);

        g.setColour (juce::Colours::white.withAlpha (0.65f));
        label ("L", -d - 9.0f, -d - 7.0f);
        label ("R", d + 9.0f, -d - 7.0f);
        label ("M", 0.0f, -radius - 9.0f);
        label ("S", -radius - 10.0f, 0.0f);
        label ("S", radius + 10.0f, 0.0f);
    }
    else
    {
        // half circle: fan of lines every 30 degrees, rings
        arc (radius, 0.18f);
        arc (radius * 0.66f, 0.07f);
        arc (radius * 0.33f, 0.07f);
        line (-radius, 0, radius, 0, 0.14f);

        for (int deg = -60; deg <= 60; deg += 30)
        {
            const float a = (float) deg * juce::MathConstants<float>::pi / 180.0f;
            line (0, 0, std::sin (a) * radius, -std::cos (a) * radius, deg == 0 ? 0.12f : 0.08f);
        }

        g.setColour (juce::Colours::white.withAlpha (0.65f));
        label ("L", -radius * 0.70710678f - 9.0f, -radius * 0.70710678f - 7.0f);
        label ("R", radius * 0.70710678f + 9.0f, -radius * 0.70710678f - 7.0f);
        label ("M", 0.0f, -radius - 9.0f);
        label ("S", -radius - 10.0f, 0.0f);
        label ("S", radius + 10.0f, 0.0f);

        if (view == 2)
        {
            g.setFont (9.0f);
            g.setColour (juce::Colours::white.withAlpha (0.35f));
            label ("-18", 0.0f, -radius * 0.66f + 7.0f);
            label ("-36", 0.0f, -radius * 0.33f + 7.0f);
        }
    }

    // balance marker: a small triangle on the edge shows where the energy leans (left / right)
    if (gonioHasSignal && view != 2)
    {
        const float a = juce::jlimit (-0.7853f, 0.7853f, gonioBalanceAngle * 1.0f);
        const float mx = centre.x + std::sin (a) * (radius + 4.0f);
        const float my = centre.y - std::cos (a) * (radius + 4.0f);
        juce::Path tri;
        tri.addTriangle (mx, my, mx - 4.0f, my - 7.0f, mx + 4.0f, my - 7.0f);
        tri.applyTransform (juce::AffineTransform::rotation (a, mx, my));
        g.setColour (gonioAccentColour());
        g.fillPath (tri);
    }
}

void ParallaxEditor::drawCorrelation (juce::Graphics& g, juce::Rectangle<float> area)
{
    drawCard (g, area);

    const float value = juce::jlimit (-1.0f, 1.0f, corrShown);
    const juce::Colour valueColour = corrColourFor (value);

    auto inner = area.toNearestInt().reduced (14, 10);

    // header: title and status
    auto header = inner.removeFromTop (14);
    g.setFont (11.0f);
    g.setColour (juce::Colours::white.withAlpha (0.5f));
    g.drawText ("CORRELATION", header, juce::Justification::centredLeft);
    header.removeFromRight (22);                               // room for the gear

    const juce::String status = (value >= 0.5f) ? "Mono-safe" : (value >= 0.0f ? "Wide stereo" : "Out of phase");
    g.setColour (valueColour);
    g.drawText (status, header, juce::Justification::centredRight);

    // big number
    auto numberRow = inner.removeFromTop (30);
    g.setFont (22.0f);
    g.setColour (valueColour);
    g.drawText ((value >= 0.0f ? "+" : "") + juce::String (value, 2), numberRow, juce::Justification::centred);

    // bar: small blocks lit from the centre (0) towards the value
    auto barArea = inner.removeFromTop (18).toFloat();
    const int segments = 48;
    const float segmentWidth = barArea.getWidth() / (float) segments;
    const float gap = juce::jmax (1.0f, segmentWidth * 0.22f);

    for (int i = 0; i < segments; ++i)
    {
        const float segmentValue = -1.0f + ((float) i + 0.5f) * 2.0f / (float) segments;
        const bool lit = (value >= 0.0f) ? (segmentValue >= 0.0f && segmentValue <= value)
                                         : (segmentValue <= 0.0f && segmentValue >= value);

        const juce::Rectangle<float> block (barArea.getX() + (float) i * segmentWidth + gap * 0.5f, barArea.getY(),
                                            segmentWidth - gap, barArea.getHeight());

        if (lit)
        {
            const auto c = corrColourFor (segmentValue);
            g.setColour (c.withAlpha (0.20f));
            g.fillRoundedRectangle (block.expanded (1.5f, 2.0f), 2.0f);     // glow
            g.setColour (c);
            g.fillRoundedRectangle (block, 1.5f);
        }
        else
        {
            g.setColour (corrColourFor (segmentValue).withAlpha (0.16f));
            g.fillRoundedRectangle (block, 1.5f);
        }
    }

    // markers: centre line and the live value (a bright line that follows the sound without delay)
    g.setColour (juce::Colours::white.withAlpha (0.35f));
    g.drawVerticalLine ((int) barArea.getCentreX(), barArea.getY() - 3.0f, barArea.getBottom() + 3.0f);

    {
        const float x = barArea.getX() + (juce::jlimit (-1.0f, 1.0f, corrInstant) + 1.0f) * 0.5f * barArea.getWidth();
        g.setColour (juce::Colours::white.withAlpha (0.25f));
        g.fillRoundedRectangle (x - 3.0f, barArea.getY() - 5.0f, 6.0f, barArea.getHeight() + 10.0f, 3.0f);
        g.setColour (juce::Colours::white);
        g.fillRoundedRectangle (x - 1.0f, barArea.getY() - 4.0f, 2.0f, barArea.getHeight() + 8.0f, 1.0f);
    }

    // scale
    auto scaleRow = inner.removeFromTop (14);
    g.setFont (10.0f);
    g.setColour (juce::Colours::white.withAlpha (0.45f));
    g.drawText ("-1", scaleRow, juce::Justification::centredLeft);
    g.drawText ("0", scaleRow, juce::Justification::centred);
    g.drawText ("+1", scaleRow, juce::Justification::centredRight);

    // explanation line
    g.setColour (juce::Colours::white.withAlpha (0.35f));
    g.drawText ("+1 mono   0 wide   -1 opposite phase", inner.removeFromTop (14), juce::Justification::centred);

    // correlation per band: low, mid and high
    inner.removeFromTop (8);

    if (inner.getHeight() >= 100)
    {
        const char* names[] = { "LOW  < 150 Hz", "MID", "HIGH  > 2.5 kHz" };

        for (int b = 0; b < 3; ++b)
        {
            auto row = inner.removeFromTop (18);
            const float v = juce::jlimit (-1.0f, 1.0f, bandShown[(size_t) b]);
            const auto c = corrColourFor (v);

            auto labelArea = row.removeFromLeft (92);
            g.setFont (10.0f);
            g.setColour (juce::Colours::white.withAlpha (0.5f));
            g.drawText (names[b], labelArea, juce::Justification::centredLeft);

            auto valueArea = row.removeFromRight (36);
            g.setFont (juce::FontOptions (11.0f).withStyle ("Bold"));
            g.setColour (c);
            g.drawText ((v >= 0.0f ? "+" : "") + juce::String (v, 2), valueArea, juce::Justification::centredRight);

            const auto track = row.toFloat().reduced (2.0f, 6.0f);
            g.setColour (juce::Colours::white.withAlpha (0.08f));
            g.fillRoundedRectangle (track, track.getHeight() * 0.5f);

            const float centreX = track.getCentreX();
            const float valueX = track.getX() + (v + 1.0f) * 0.5f * track.getWidth();
            g.setColour (c);
            g.fillRoundedRectangle (juce::Rectangle<float> (juce::jmin (centreX, valueX), track.getY(),
                                                            std::abs (valueX - centreX) + 1.0f, track.getHeight()),
                                    track.getHeight() * 0.5f);

            g.setColour (juce::Colours::white.withAlpha (0.5f));
            g.drawVerticalLine ((int) centreX, track.getY() - 2.0f, track.getBottom() + 2.0f);
        }

        inner.removeFromTop (6);
    }

    // history of the last 30 seconds fills the rest of the card
    inner.setBottom ((int) area.getBottom() - 8);

    if (inner.getHeight() >= 40)
    {
        auto titleRow = inner.removeFromTop (14);
        g.setFont (10.0f);
        g.setColour (juce::Colours::white.withAlpha (0.45f));
        g.drawText ("LAST 30 SECONDS", titleRow, juce::Justification::centredLeft);

        inner.removeFromTop (2);
        const auto graph = inner.toFloat();

        g.setColour (juce::Colours::white.withAlpha (0.04f));
        g.fillRoundedRectangle (graph, 4.0f);

        auto yFor = [&] (float v) { return graph.getBottom() - (juce::jlimit (-1.0f, 1.0f, v) + 1.0f) * 0.5f * graph.getHeight(); };

        // faint lines at +1, 0 and -1 (0 a bit stronger)
        g.setColour (juce::Colours::white.withAlpha (0.06f));
        g.drawHorizontalLine ((int) yFor (0.5f), graph.getX(), graph.getRight());
        g.drawHorizontalLine ((int) yFor (-0.5f), graph.getX(), graph.getRight());
        g.setColour (juce::Colours::white.withAlpha (0.22f));
        g.drawHorizontalLine ((int) yFor (0.0f), graph.getX(), graph.getRight());

        g.setFont (9.0f);
        g.setColour (juce::Colours::white.withAlpha (0.35f));
        g.drawText ("+1", juce::Rectangle<float> (graph.getX() + 3.0f, graph.getY() + 1.0f, 20.0f, 11.0f).toNearestInt(), juce::Justification::centredLeft);
        g.drawText ("-1", juce::Rectangle<float> (graph.getX() + 3.0f, graph.getBottom() - 12.0f, 20.0f, 11.0f).toNearestInt(), juce::Justification::centredLeft);

        if (corrHistoryCount >= 2)
        {
            const float stepX = graph.getWidth() / (float) (corrHistorySize - 1);
            const int first = corrHistorySize - corrHistoryCount;
            const float zeroY = yFor (0.0f);

            for (int i = first; i < corrHistorySize - 1; ++i)
            {
                const float x0 = graph.getX() + (float) i * stepX;
                const float x1 = x0 + stepX;
                const float v0 = corrHistory[(size_t) i];
                const float v1 = corrHistory[(size_t) i + 1];
                const auto c = corrColourFor (0.5f * (v0 + v1));

                // soft area between the line and the zero line
                juce::Path area;
                area.startNewSubPath (x0, zeroY);
                area.lineTo (x0, yFor (v0));
                area.lineTo (x1, yFor (v1));
                area.lineTo (x1, zeroY);
                area.closeSubPath();
                g.setColour (c.withAlpha (0.18f));
                g.fillPath (area);

                g.setColour (c);
                g.drawLine (x0, yFor (v0), x1, yFor (v1), 1.5f);
            }
        }
    }
}

void ParallaxEditor::drawAnalyzer (juce::Graphics& g)
{
    const auto plot = getAnalyzerBounds();

    if (plot.isEmpty())
        return;

    const auto& s = audioProcessor.settings;
    const float displayMinDb = rangeTable[juce::jlimit (0, 2, s.range.load())];
    const juce::Colour colour = analyzerColour();
    const juce::Colour accentColour = analyzerAccentColour();
    const bool heightGradient = (s.anaScheme.load() == 4);      // Aurora: first colour low in the picture, second colour at the peaks
    auto curveGradient = [&] (float alpha)
    {
        return heightGradient ? juce::ColourGradient (colour.withAlpha (alpha), 0.0f, plot.getBottom(), accentColour.withAlpha (alpha), 0.0f, plot.getY(), false)
                              : juce::ColourGradient (colour.withAlpha (alpha), plot.getX(), 0.0f, accentColour.withAlpha (alpha), plot.getRight(), 0.0f, false);
    };

    auto xForFreq = [&] (float f)
    {
        return plot.getX() + plot.getWidth() * std::log (f / minFreq) / std::log (maxFreq / minFreq);
    };
    auto yForDb = [&] (float db)
    {
        return plot.getY() + plot.getHeight() * juce::jlimit (0.0f, 1.0f, (maxDb - db) / (maxDb - displayMinDb));
    };

    juce::Path frame;
    frame.addRoundedRectangle (plot, 8.0f);

    g.setColour (juce::Colours::black);
    g.fillPath (frame);

    const float freqs[]      = { 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000 };
    const char* freqLabels[] = { "20", "50", "100", "200", "500", "1k", "2k", "5k", "10k", "20k" };
    const float dbStep = -displayMinDb / 6.0f;

    {
        juce::Graphics::ScopedSaveState clipState (g);
        g.reduceClipRegion (frame);

        // grid
        for (int k = 1; k < 6; ++k)
        {
            g.setColour (juce::Colours::white.withAlpha (0.07f));
            g.drawHorizontalLine ((int) yForDb (-dbStep * (float) k), plot.getX(), plot.getRight());
        }

        for (int i = 1; i < 9; ++i)
        {
            g.setColour (juce::Colours::white.withAlpha (0.07f));
            g.drawVerticalLine ((int) xForFreq (freqs[i]), plot.getY(), plot.getBottom());
        }

        // the curve
        juce::Path line;
        float firstX = 0.0f, lastX = 0.0f;

        for (int p = 0; p < anaPoints; ++p)
        {
            const float x = plot.getX() + plot.getWidth() * ((float) p + 0.5f) / (float) anaPoints;
            const float y = yForDb (anaSmoothDb[(size_t) p]);

            if (p == 0) { line.startNewSubPath (x, y); firstX = x; }
            else        { line.lineTo (x, y); }

            lastX = x;
        }

        if (s.anaFill.load() != 0)
        {
            juce::Path fill (line);
            fill.lineTo (lastX, plot.getBottom());
            fill.lineTo (firstX, plot.getBottom());
            fill.closeSubPath();

            // colour across the frequencies (low = first colour, high = second colour), fading out towards the bottom
            g.setGradientFill (curveGradient (0.55f));
            g.fillPath (fill);
            g.setGradientFill (juce::ColourGradient (juce::Colours::black.withAlpha (0.0f), 0.0f, plot.getY(),
                                                     juce::Colours::black.withAlpha (0.94f), 0.0f, plot.getBottom(), false));
            g.fillPath (fill);
        }

        // side curve (when mid and side are shown together) and the names of the curves
        {
            const juce::Colour sideColour (0xffff4fb8);

            if (anaSourceShown == 2)
            {
                juce::Path sidePath;

                for (int p = 0; p < anaPoints; ++p)
                {
                    const float x = plot.getX() + plot.getWidth() * ((float) p + 0.5f) / (float) anaPoints;
                    const float y = yForDb (anaSideDb[(size_t) p]);

                    if (p == 0) sidePath.startNewSubPath (x, y);
                    else        sidePath.lineTo (x, y);
                }

                g.setColour (sideColour.withAlpha (0.16f));
                g.strokePath (sidePath, juce::PathStrokeType (5.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
                g.setColour (sideColour);
                g.strokePath (sidePath, juce::PathStrokeType (1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            }

            if ((anaSourceShown == 1 || anaSourceShown == 2))
            {
                g.setFont (juce::FontOptions (10.0f).withStyle ("Bold"));

                if (anaSourceShown == 2)
                {
                    g.setColour (colour);
                    g.drawText ("MID", juce::Rectangle<int> ((int) plot.getRight() - 120, (int) plot.getY() + 24, 50, 12), juce::Justification::centredRight);
                    g.setColour (sideColour);
                    g.drawText ("SIDE", juce::Rectangle<int> ((int) plot.getRight() - 66, (int) plot.getY() + 24, 50, 12), juce::Justification::centredRight);
                }
                else
                {
                    g.setColour (colour);
                    g.drawText ("SIDE (L-R)", juce::Rectangle<int> ((int) plot.getRight() - 120, (int) plot.getY() + 24, 104, 12), juce::Justification::centredRight);
                }
            }
        }

        // long-term average
        if (anaAvgModeShown > 0 && anaAvgCount > 0.0)
        {
            juce::Path average;

            for (int p = 0; p < anaPoints; ++p)
            {
                const float x = plot.getX() + plot.getWidth() * ((float) p + 0.5f) / (float) anaPoints;
                const float y = yForDb (anaAvgDb[(size_t) p]);

                if (p == 0) average.startNewSubPath (x, y);
                else        average.lineTo (x, y);
            }

            const juce::Colour amber (0xffffb84a);
            g.setColour (amber.withAlpha (0.18f));
            g.strokePath (average, juce::PathStrokeType (5.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            g.setColour (amber);
            g.strokePath (average, juce::PathStrokeType (1.8f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

            g.setFont (juce::FontOptions (10.0f).withStyle ("Bold"));
            g.drawText (anaAvgModeShown == 1 ? "AVG song" : "AVG 30 s", juce::Rectangle<int> ((int) plot.getRight() - 170, (int) plot.getY() + 8, 60, 12),
                        juce::Justification::centredRight);
        }

        // saved reference curve
        if (anaRefOn)
        {
            juce::Path ref;

            for (int p = 0; p < anaPoints; ++p)
            {
                const float x = plot.getX() + plot.getWidth() * ((float) p + 0.5f) / (float) anaPoints;
                const float y = yForDb (anaRefDb[(size_t) p]);

                if (p == 0) ref.startNewSubPath (x, y);
                else        ref.lineTo (x, y);
            }

            juce::Path dashed;
            const float pattern[] = { 6.0f, 4.0f };
            juce::PathStrokeType (1.4f).createDashedStroke (dashed, ref, pattern, 2);
            g.setColour (juce::Colours::white.withAlpha (0.8f));
            g.fillPath (dashed);

            g.setFont (10.0f);
            g.drawText ("REF", juce::Rectangle<int> ((int) plot.getRight() - 90, (int) plot.getY() + 8, 30, 12), juce::Justification::centredRight);
        }

        // peak line
        if (s.anaPeak.load() != 0)
        {
            juce::Path peak;

            for (int p = 0; p < anaPoints; ++p)
            {
                const float x = plot.getX() + plot.getWidth() * ((float) p + 0.5f) / (float) anaPoints;
                const float y = yForDb (anaPeakDb[(size_t) p]);

                if (p == 0) peak.startNewSubPath (x, y);
                else        peak.lineTo (x, y);
            }

            g.setColour (juce::Colours::white.withAlpha (0.45f));
            g.strokePath (peak, juce::PathStrokeType (1.0f));
        }

        const float thickness = juce::jmax (1.2f, s.lineThickness.load());

        g.setGradientFill (curveGradient (0.16f));
        g.strokePath (line, juce::PathStrokeType (thickness * 3.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setGradientFill (curveGradient (1.0f));
        g.strokePath (line, juce::PathStrokeType (thickness, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        // hover: cursor line and a dot on the curve
        if (hoverAnalyzer)
        {
            const float u = juce::jlimit (0.0f, 0.9999f, (hoverPos.x - plot.getX()) / plot.getWidth());
            const float y = yForDb (anaSmoothDb[(size_t) (u * (float) anaPoints)]);

            g.setColour (juce::Colours::white.withAlpha (0.35f));
            g.drawVerticalLine ((int) hoverPos.x, plot.getY(), plot.getBottom());
            g.setColour (juce::Colours::white);
            g.fillEllipse (hoverPos.x - 3.5f, y - 3.5f, 7.0f, 7.0f);
        }
    }

    g.setColour (juce::Colour (currentTheme.edge).withAlpha (juce::jmax (0.14f, currentTheme.edgeAlpha)));
    g.drawRoundedRectangle (plot, 8.0f, 1.0f);

    // title
    g.setFont (11.0f);
    g.setColour (juce::Colours::white.withAlpha (0.45f));
    g.drawText ("SPECTRUM ANALYZER", plot.toNearestInt().reduced (10, 6).removeFromTop (14), juce::Justification::centredLeft);

    if (frozen)
    {
        g.setColour (juce::Colour (0xffffb84a));
        g.setFont (juce::FontOptions (11.0f).withStyle ("Bold"));
        g.drawText ("FROZEN", plot.toNearestInt().reduced (10, 6).removeFromTop (14), juce::Justification::centredRight);
    }

    // labels: dB on the left, frequencies below
    g.setFont (10.0f);
    g.setColour (juce::Colours::white.withAlpha (0.55f));

    for (int k = 0; k <= 6; ++k)
    {
        const float db = -dbStep * (float) k;
        g.drawText (juce::String ((int) std::lround (db)),
                    juce::Rectangle<int> ((int) plot.getX() - 36, (int) yForDb (db) - 6, 30, 12),
                    juce::Justification::centredRight);
    }

    g.setFont (11.0f);
    for (int i = 0; i < 10; ++i)
        g.drawText (freqLabels[i], juce::Rectangle<int> ((int) xForFreq (freqs[i]) - 18, (int) plot.getBottom() + 3, 36, 14),
                    juce::Justification::centred);

    // hover readout box
    if (hoverAnalyzer)
    {
        juce::Rectangle<float> box (0.0f, 0.0f, 190.0f, 40.0f);
        float bx = hoverPos.x + 16.0f;
        if (bx + box.getWidth() > plot.getRight())
            bx = hoverPos.x - 16.0f - box.getWidth();
        float by = hoverPos.y - box.getHeight() - 12.0f;
        if (by < plot.getY())
            by = hoverPos.y + 18.0f;
        box.setPosition (bx, by);

        g.setColour (juce::Colour (0xee1a2027));
        g.fillRoundedRectangle (box, 6.0f);
        g.setColour (juce::Colours::white.withAlpha (0.18f));
        g.drawRoundedRectangle (box, 6.0f, 1.0f);

        auto inner = box.toNearestInt().reduced (9, 5);
        g.setFont (12.0f);
        g.setColour (juce::Colours::white);
        g.drawText (anaReadout1, inner.removeFromTop (16), juce::Justification::centredLeft);
        g.setColour (juce::Colours::white.withAlpha (0.7f));
        g.drawText (anaReadout2, inner, juce::Justification::centredLeft);
    }
}

// Loudness meters (LUFS): big integrated value, two vertical meters (momentary and short-term),
// target line, loudness range, peak and clip lamp
void ParallaxEditor::drawLoudness (juce::Graphics& g)
{
    const auto column = getLoudnessColumn();

    if (column.isEmpty())
        return;

    const auto& s = audioProcessor.settings;
    const auto& meter = audioProcessor.loudness;
    const auto layout = makeLoudLayout (column);
    const int mode = juce::jlimit (0, 2, s.loudMode.load());          // 0 LUFS, 1 RMS, 2 True Peak

    drawCard (g, column);

    const int targetIndex = juce::jlimit (0, 5, s.loudTarget.load());
    const bool hasTarget = mode == 0 && targetIndex > 0;
    const float targetLufs = loudTargets[targetIndex];
    const int rangeIndex = juce::jlimit (0, 2, s.loudRange.load());
    const float lo = loudRangeBottom[rangeIndex];
    const float hi = loudRangeTop[rangeIndex];

    // colour of a level: LUFS follows the chosen target, RMS and True Peak use fixed references
    auto colourFor = [&] (float v)
    {
        if (mode == 1) return loudColourFor (v, -12.0f);
        if (mode == 2) return loudColourFor (v, -1.0f);
        return loudColourFor (v);
    };

    auto valueText = [&] (float v, int decimals = 1)
    {
        return v <= -119.0f ? juce::String ("--.-") : juce::String (v, decimals);
    };

    const char* unitNames[] = { "LUFS", "dBFS", "dBTP" };

    // header
    g.setFont (11.0f);
    g.setColour (juce::Colours::white.withAlpha (0.5f));
    g.drawText ("LOUDNESS", layout.header.toNearestInt(), juce::Justification::centredLeft);
    g.drawText (unitNames[mode], layout.header.toNearestInt().withTrimmedRight (22), juce::Justification::centredRight);

    // big number
    float big;
    const char* bigLabel;

    if (mode == 0)      { big = meter.integrated.load();  bigLabel = "INTEGRATED"; }
    else if (mode == 1) { big = meter.rmsMix.load();      bigLabel = "RMS  (3 s AVERAGE)"; }
    else                { big = meter.tpHold.load();      bigLabel = "TRUE PEAK  (HIGHEST)"; }

    const bool hasValue = big > -119.0f;

    g.setFont (10.0f);
    g.setColour (juce::Colours::white.withAlpha (0.45f));
    g.drawText (bigLabel, layout.numberLabel.toNearestInt(), juce::Justification::centredLeft);

    g.setFont (juce::FontOptions (34.0f).withStyle ("Bold"));
    g.setColour (hasValue ? colourFor (big) : juce::Colours::white.withAlpha (0.3f));
    g.drawText (valueText (big), layout.number.toNearestInt(), juce::Justification::centredLeft);

    g.setFont (11.0f);

    if (mode == 0 && hasTarget && hasValue)
    {
        const float difference = big - targetLufs;
        g.setColour (colourFor (big).withAlpha (0.9f));
        g.drawText ((difference >= 0.0f ? "+" : "") + juce::String (difference, 1) + " LU vs " + juce::String ((int) targetLufs) + " target",
                    layout.delta.toNearestInt(), juce::Justification::centredLeft);
    }
    else
    {
        juce::String text;

        if (mode == 0)       text = hasTarget ? "play something to measure" : "no target set";
        else if (! hasValue) text = "play something to measure";
        else if (mode == 1)  text = "max " + valueText (meter.rmsMaxHold.load()) + " dBFS (300 ms)";
        else                 text = (big > 0.0f ? "over by " : "headroom ") + juce::String (std::abs (big), 1) + " dB";

        g.setColour (mode == 2 && big > 0.0f ? juce::Colour (0xffff4d4d) : juce::Colours::white.withAlpha (0.35f));
        g.drawText (text, layout.delta.toNearestInt(), juce::Justification::centredLeft);
    }

    const bool graphView = s.loudGraph.load();

    if (graphView)
    {
        // history of the last 10 minutes (one point per second, measured in the audio thread)
        auto area = layout.bars;
        area.removeFromTop (4.0f);
        auto timeRow = area.removeFromBottom (16.0f);
        auto scale = area.removeFromLeft (30.0f);
        const auto plotArea = area.reduced (2.0f, 0.0f);

        g.setColour (juce::Colours::white.withAlpha (0.04f));
        g.fillRoundedRectangle (plotArea, 4.0f);

        auto yForLevel = [&] (float level)
        {
            return plotArea.getBottom() - plotArea.getHeight() * juce::jlimit (0.0f, 1.0f, (level - lo) / (hi - lo));
        };

        g.setFont (10.0f);
        for (float v = std::ceil (lo / 10.0f) * 10.0f; v <= hi + 0.01f; v += 10.0f)
        {
            const float y = yForLevel (v);
            g.setColour (juce::Colours::white.withAlpha (0.07f));
            g.drawHorizontalLine ((int) y, plotArea.getX(), plotArea.getRight());
            g.setColour (juce::Colours::white.withAlpha (0.5f));
            g.drawText (juce::String ((int) v), juce::Rectangle<int> (scale.getX(), (int) y - 6, 26, 12), juce::Justification::centredRight);
        }

        if (hasTarget && targetLufs > lo && targetLufs < hi)
        {
            g.setColour (juce::Colours::white.withAlpha (0.8f));
            g.drawLine (plotArea.getX(), yForLevel (targetLufs), plotArea.getRight(), yForLevel (targetLufs), 1.2f);
        }

        if (mode == 2 && 0.0f > lo && 0.0f <= hi)
        {
            g.setColour (juce::Colour (0xffff4d4d).withAlpha (0.7f));
            g.drawLine (plotArea.getX(), yForLevel (0.0f), plotArea.getRight(), yForLevel (0.0f), 1.0f);
        }

        const int count = meter.historyCount.load (std::memory_order_acquire);
        const int head = meter.historyHead.load (std::memory_order_acquire);
        const int size = LoudnessMeter::historySize;

        if (count >= 2)
        {
            const float stepX = plotArea.getWidth() / (float) (size - 1);

            auto valueAt = [&] (const std::array<std::atomic<float>, LoudnessMeter::historySize>& series, int k)   // k = 0 oldest
            {
                return series[(size_t) ((head - count + k + size * 2) % size)].load (std::memory_order_relaxed);
            };

            // thin line: momentary (LUFS mode only)
            if (mode == 0)
            {
                juce::Path thin;
                bool started = false;

                for (int k = 0; k < count; ++k)
                {
                    const float v = valueAt (meter.historyMomentary, k);
                    const float x = plotArea.getRight() - (float) (count - 1 - k) * stepX;

                    if (v <= -119.0f) { started = false; continue; }

                    if (! started) { thin.startNewSubPath (x, yForLevel (v)); started = true; }
                    else           { thin.lineTo (x, yForLevel (v)); }
                }

                g.setColour (juce::Colours::white.withAlpha (0.28f));
                g.strokePath (thin, juce::PathStrokeType (1.0f));
            }

            const auto& series = mode == 0 ? meter.historyShort : (mode == 1 ? meter.historyRms : meter.historyTp);

            for (int k = 0; k + 1 < count; ++k)
            {
                const float v0 = valueAt (series, k);
                const float v1 = valueAt (series, k + 1);

                if (v0 <= -119.0f || v1 <= -119.0f)
                    continue;

                const float x0 = plotArea.getRight() - (float) (count - 1 - k) * stepX;
                const float x1 = x0 + stepX;
                const auto c = colourFor (0.5f * (v0 + v1));

                juce::Path fillArea;
                fillArea.startNewSubPath (x0, plotArea.getBottom());
                fillArea.lineTo (x0, yForLevel (v0));
                fillArea.lineTo (x1, yForLevel (v1));
                fillArea.lineTo (x1, plotArea.getBottom());
                fillArea.closeSubPath();
                g.setColour (c.withAlpha (0.14f));
                g.fillPath (fillArea);

                g.setColour (c);
                g.drawLine (x0, yForLevel (v0), x1, yForLevel (v1), 1.6f);
            }
        }
        else
        {
            g.setFont (11.0f);
            g.setColour (juce::Colours::white.withAlpha (0.35f));
            g.drawText ("play something to see the history", plotArea.toNearestInt(), juce::Justification::centred);
        }

        g.setFont (9.0f);
        g.setColour (juce::Colours::white.withAlpha (0.45f));
        const auto timeArea = timeRow.toNearestInt();
        g.drawText ("-10 min", timeArea.withTrimmedLeft (30), juce::Justification::centredLeft);
        g.drawText (mode == 0 ? "short-term (thin line: momentary)" : (mode == 1 ? "RMS 300 ms" : "true peak per second"),
                    timeArea, juce::Justification::centred);
        g.drawText ("now", timeArea, juce::Justification::centredRight);
    }
    else
    {
    // meters
    auto bars = layout.bars;
    auto labelRow = bars.removeFromBottom (34.0f);
    bars.removeFromTop (4.0f);
    auto scale = bars.removeFromLeft (30.0f);

    const float barWidth = juce::jmin (56.0f, (bars.getWidth() - 14.0f) * 0.5f);
    const float gap = 14.0f;
    const float startX = bars.getX() + (bars.getWidth() - (2.0f * barWidth + gap)) * 0.5f;
    const juce::Rectangle<float> barM (startX, bars.getY(), barWidth, bars.getHeight());
    const juce::Rectangle<float> barS (startX + barWidth + gap, bars.getY(), barWidth, bars.getHeight());

    auto yFor = [&] (float level)
    {
        return bars.getBottom() - bars.getHeight() * juce::jlimit (0.0f, 1.0f, (level - lo) / (hi - lo));
    };

    // scale: a number and a faint line every 10 dB
    g.setFont (10.0f);
    for (float v = std::ceil (lo / 10.0f) * 10.0f; v <= hi + 0.01f; v += 10.0f)
    {
        const float y = yFor (v);
        g.setColour (juce::Colours::white.withAlpha (0.06f));
        g.drawHorizontalLine ((int) y, barM.getX() - 6.0f, barS.getRight() + 6.0f);
        g.setColour (juce::Colours::white.withAlpha (0.5f));
        g.drawText (juce::String ((int) v), juce::Rectangle<int> (scale.getX(), (int) y - 6, 26, 12), juce::Justification::centredRight);
    }

    // segmented bars, lit from the bottom
    auto drawBar = [&] (juce::Rectangle<float> bar, float value)
    {
        const int segments = juce::jmax (8, (int) (bar.getHeight() / 6.0f));
        const float step = bar.getHeight() / (float) segments;
        const float segmentHeight = juce::jmax (2.0f, step - 2.0f);

        for (int i = 0; i < segments; ++i)
        {
            const float level = lo + ((float) i + 0.5f) / (float) segments * (hi - lo);
            const juce::Rectangle<float> block (bar.getX(), bar.getBottom() - (float) (i + 1) * step + (step - segmentHeight) * 0.5f,
                                                bar.getWidth(), segmentHeight);
            const auto c = colourFor (level);

            if (level <= value)
            {
                g.setColour (c.withAlpha (0.20f));
                g.fillRoundedRectangle (block.expanded (2.0f, 1.5f), 2.5f);       // glow
                g.setColour (c);
                g.fillRoundedRectangle (block, 1.8f);
            }
            else
            {
                g.setColour (c.withAlpha (0.10f));
                g.fillRoundedRectangle (block, 1.8f);
            }
        }
    };

    drawBar (barM, shownMomentary);
    drawBar (barS, shownShort);

    // hold line: highest value of the last seconds (on the left bar in LUFS, across both bars otherwise)
    if (maxMomentary > lo)
    {
        const float y = yFor (maxMomentary);
        const float x0 = barM.getX() - 3.0f;
        const float x1 = (mode == 0 ? barM.getRight() : barS.getRight()) + 3.0f;
        g.setColour (juce::Colours::white.withAlpha (0.9f));
        g.fillRoundedRectangle (x0, y - 1.0f, x1 - x0, 2.0f, 1.0f);
    }

    // True Peak: line at 0 dBTP
    if (mode == 2 && 0.0f > lo && 0.0f <= hi)
    {
        const float y = yFor (0.0f);
        g.setColour (juce::Colour (0xffff4d4d).withAlpha (0.7f));
        g.drawLine (barM.getX() - 8.0f, y, barS.getRight() + 8.0f, y, 1.0f);
    }

    // target line (LUFS only)
    if (hasTarget && targetLufs > lo && targetLufs < hi)
    {
        const float y = yFor (targetLufs);

        g.setColour (juce::Colours::white.withAlpha (0.85f));
        g.drawLine (barM.getX() - 8.0f, y, barS.getRight() + 8.0f, y, 1.2f);

        juce::Path arrow;
        arrow.addTriangle (barS.getRight() + 8.0f, y, barS.getRight() + 14.0f, y - 4.0f, barS.getRight() + 14.0f, y + 4.0f);
        g.fillPath (arrow);
    }

    // names and values under the meters
    auto nameAndValue = [&] (juce::Rectangle<float> bar, const char* name, float value)
    {
        auto area = juce::Rectangle<float> (bar.getCentreX() - 40.0f, labelRow.getY(), 80.0f, labelRow.getHeight()).toNearestInt();

        g.setFont (9.0f);
        g.setColour (juce::Colours::white.withAlpha (0.45f));
        g.drawText (name, area.removeFromTop (12), juce::Justification::centred);

        g.setFont (juce::FontOptions (14.0f).withStyle ("Bold"));
        g.setColour (value > -119.0f ? colourFor (value) : juce::Colours::white.withAlpha (0.3f));
        g.drawText (valueText (value), area, juce::Justification::centred);
    };

    if (mode == 0)
    {
        nameAndValue (barM, "MOMENTARY", meter.momentary.load());
        nameAndValue (barS, "SHORT-TERM", meter.shortTerm.load());
    }
    else if (mode == 1)
    {
        nameAndValue (barM, "LEFT", meter.rmsLeft.load());
        nameAndValue (barS, "RIGHT", meter.rmsRight.load());
    }
    else
    {
        nameAndValue (barM, "LEFT", shownMomentary);
        nameAndValue (barS, "RIGHT", shownShort);
    }

    }

    // three lines of numbers at the bottom
    auto stats = layout.stats.toNearestInt();
    auto rowOne = stats.removeFromTop (22);
    auto rowTwo = stats.removeFromTop (22);
    auto rowThree = stats;

    const float samplePeak = meter.peakHoldDb.load();
    const bool clipped = meter.clipped.load();
    const bool over = meter.tpHold.load() > 0.0f;

    juce::String labelOne, labelTwo, textOne, textTwo;
    bool alarmTwo = false;

    if (mode == 0)
    {
        labelOne = "LRA";   textOne = hasValue ? juce::String (meter.range.load(), 1) + " LU" : juce::String ("--.- LU");
        labelTwo = "PEAK";  textTwo = valueText (samplePeak) + " dBFS";
        alarmTwo = clipped;
    }
    else if (mode == 1)
    {
        const float rmsNow = meter.rmsMix.load();
        labelOne = "MAX";    textOne = valueText (meter.rmsMaxHold.load()) + " dBFS";
        labelTwo = "CREST";  textTwo = (samplePeak > -119.0f && rmsNow > -119.0f) ? juce::String (samplePeak - rmsNow, 1) + " dB" : juce::String ("--.- dB");
        alarmTwo = false;
    }
    else
    {
        labelOne = "SAMPLE PEAK";  textOne = valueText (samplePeak) + " dBFS";
        labelTwo = "HEADROOM";     textTwo = meter.tpHold.load() > -119.0f ? juce::String (-meter.tpHold.load(), 1) + " dB" : juce::String ("--.- dB");
        alarmTwo = over;
    }

    g.setFont (11.0f);
    g.setColour (juce::Colours::white.withAlpha (0.5f));
    g.drawText (labelOne, rowOne, juce::Justification::centredLeft);
    g.drawText (labelTwo, rowTwo, juce::Justification::centredLeft);

    g.setFont (juce::FontOptions (13.0f).withStyle ("Bold"));
    g.setColour (juce::Colours::white.withAlpha (0.9f));
    g.drawText (textOne, rowOne, juce::Justification::centredRight);

    g.setColour (alarmTwo ? juce::Colour (0xffff4d4d) : juce::Colours::white.withAlpha (0.9f));
    g.drawText (textTwo, rowTwo, juce::Justification::centredRight);

    // PLR: peak to loudness ratio (highest true peak minus integrated loudness)
    {
        const float highestPeak = meter.tpHold.load();
        const float integratedNow = meter.integrated.load();

        g.setFont (11.0f);
        g.setColour (juce::Colours::white.withAlpha (0.5f));
        g.drawText ("PLR", rowThree, juce::Justification::centredLeft);

        g.setFont (juce::FontOptions (13.0f).withStyle ("Bold"));
        g.setColour (juce::Colours::white.withAlpha (0.9f));
        g.drawText ((highestPeak > -119.0f && integratedNow > -119.0f) ? juce::String (highestPeak - integratedNow, 1) + " dB" : juce::String ("--.- dB"),
                    rowThree, juce::Justification::centredRight);
    }

    if (alarmTwo)
    {
        const juce::Rectangle<float> pill ((float) rowTwo.getX() + 70.0f, (float) rowTwo.getY() + 3.0f, 40.0f, 16.0f);
        g.setColour (juce::Colour (0xffff4d4d).withAlpha (0.25f));
        g.fillRoundedRectangle (pill.expanded (2.0f), 8.0f);
        g.setColour (juce::Colour (0xffff4d4d));
        g.fillRoundedRectangle (pill, 8.0f);
        g.setColour (juce::Colours::white);
        g.setFont (juce::FontOptions (10.0f).withStyle ("Bold"));
        g.drawText (mode == 2 ? "OVER" : "CLIP", pill.toNearestInt(), juce::Justification::centred);
    }
}

void ParallaxEditor::paint (juce::Graphics& g)
{
    const auto& s = audioProcessor.settings;
    currentTheme = uiThemes[juce::jlimit (0, numThemes - 1, s.background.load())];
    g.fillAll (juce::Colour (currentTheme.window));

    const bool spectrogramOn = s.showSpectrogram.load();
    const bool scopeOn = s.showScope.load();
    const bool phaseOn = s.showPhase.load();
    const bool analyzerOn = s.showAnalyzer.load();
    const bool loudnessOn = s.showLoudness.load();

    drawSignature (g);

    // product name: bold capitals with depth. The layers behind slide when the mouse moves near the name (parallax)
    {
        const char* letters[] = { "P", "A", "R", "A", "L", "L", "A", "X" };
        const float spacing = 14.0f;
        const float startX = (float) getWidth() - 116.0f - 66.0f - 8.0f - 8.0f * spacing;
        const juce::Rectangle<float> titleBounds (startX, 4.0f, 8.0f * spacing, 26.0f);

        // symbol of the name: nested diamonds at different depths; they slide with the mouse like the letters
        {
            const float size = 11.0f;
            const float lx = startX - 20.0f, ly = 17.0f;

            auto diamond = [] (float x, float y, float r)
            {
                juce::Path p;
                p.startNewSubPath (x, y - r);
                p.lineTo (x + r, y);
                p.lineTo (x, y + r);
                p.lineTo (x - r, y);
                p.closeSubPath();
                return p;
            };

            const juce::Rectangle<float> logoBounds (lx - size, ly - size, size * 2.0f, size * 2.0f);
            const float px0 = titleParallax.x, py0 = titleParallax.y;

            g.setColour (juce::Colours::white.withAlpha (0.22f));
            g.strokePath (diamond (lx - px0 * 0.6f, ly - py0 * 0.4f, size), juce::PathStrokeType (1.0f));
            g.setColour (juce::Colours::white.withAlpha (0.45f));
            g.strokePath (diamond (lx - px0 * 0.2f, ly - py0 * 0.1f, size * 0.72f), juce::PathStrokeType (1.2f));

            g.setGradientFill (makeColourMapGradient (logoBounds, 1.0f));
            g.fillPath (diamond (lx + px0 * 0.5f, ly + py0 * 0.4f, size * 0.42f));
            g.setColour (juce::Colours::white.withAlpha (0.9f));
            g.fillEllipse (lx + px0 * 0.5f - 1.5f, ly + py0 * 0.4f - 1.5f, 3.0f, 3.0f);
        }

        g.setFont (juce::FontOptions (15.0f).withStyle ("Bold"));

        // layer 0 is the front, the last layer is the back. The back stays still, the front moves the most.
        const float px = titleParallax.x, py = titleParallax.y;
        constexpr int layers = 8;

        for (int k = layers; k >= 0; --k)
        {
            const bool front = (k == 0);

            if (front)
                g.setGradientFill (makeColourMapGradient (titleBounds, 1.0f));
            else
                g.setGradientFill (makeColourMapGradient (titleBounds, 0.60f - 0.06f * (float) k));

            const float reach = (float) (layers - k);                      // how far this layer is from the back
            const float offsetX = 0.40f * (float) k + px * reach * 1.5f;
            const float offsetY = 0.60f * (float) k + py * reach * 1.0f;

            for (int i = 0; i < 8; ++i)
                g.drawText (letters[i], juce::Rectangle<float> (startX + (float) i * spacing + offsetX, 4.0f + offsetY, spacing, 26.0f),
                            juce::Justification::centred);
        }

        g.setColour (juce::Colours::white.withAlpha (0.35f));
        g.setFont (11.0f);
        g.drawText (pluginVersionText, juce::Rectangle<int> (getWidth() - 116 - 66, 4, 60, 26), juce::Justification::centredRight);
    }

    if (analyzerOn)
        drawAnalyzer (g);

    if (spectrogramOn)
        drawSpectrogram (g);

    if (scopeOn)
    {
        if (spectrogramOn || analyzerOn)
        {
            g.setColour (juce::Colours::white.withAlpha (0.10f));
            g.drawHorizontalLine ((int) getScopeBounds().getY() - 6, 0.0f, getMainArea().getRight());
        }

        drawScope (g, getScopeBounds());
    }

    if (phaseOn)
    {
        drawGoniometer (g, getGoniometerBounds());
        drawCorrelation (g, getCorrelationBounds());
    }

    if (loudnessOn)
        drawLoudness (g);

    if (! spectrogramOn && ! scopeOn && ! phaseOn && ! analyzerOn && ! loudnessOn)
    {
        g.setColour (juce::Colours::white.withAlpha (0.4f));
        g.setFont (14.0f);
        g.drawText ("Turn on a section above", getContentBounds().toNearestInt(), juce::Justification::centred);
    }

    // settings panel (background and texts; the controls are drawn on top)
    if (settingsButton.getToggleState())
    {
        g.setColour (juce::Colour (currentTheme.panel));
        g.fillRoundedRectangle (panelBounds.toFloat(), 10.0f);
        g.setColour (juce::Colour (currentTheme.edge).withAlpha (juce::jmax (0.14f, currentTheme.edgeAlpha)));
        g.drawRoundedRectangle (panelBounds.toFloat(), 10.0f, 1.0f);

        const int page = juce::jlimit (0, 6, panelPage);

        const char* titles[] = { "Look  (whole window)", "Spectrogram", "Scope", "Goniometer", "Spectrum Analyzer", "Loudness", "Correlation meter" };
        g.setColour (juce::Colours::white.withAlpha (0.95f));
        g.setFont (juce::FontOptions (14.0f).withStyle ("Bold"));
        g.drawText (juce::String (titles[page]) + " settings", panelBounds.reduced (14, 12).removeFromTop (22), juce::Justification::centredLeft);

        g.setColour (juce::Colours::white.withAlpha (0.7f));
        g.setFont (12.0f);
        for (const auto& l : panelLabels)
            if (l.page == page)
                g.drawText (l.text, l.rect, juce::Justification::centredLeft);

        // preview of the colour map
        if (page == 1)
        {
            const auto preview = colourMapPreviewRect.toFloat();
            const int steps = juce::jmax (1, (int) preview.getWidth());

            for (int x = 0; x < steps; ++x)
            {
                const float t = (float) x / (float) juce::jmax (1, steps - 1);
                g.setColour (colourLut[(size_t) (t * 255.0f + 0.5f)]);
                g.fillRect (preview.getX() + (float) x, preview.getY(), 1.0f, preview.getHeight());
            }
        }

        // sidechain hint (Scope page)
        if (page == 2)
        {
            g.setColour (juce::Colours::white.withAlpha (0.45f));
            g.setFont (11.0f);
            g.drawFittedText ("Sidechain: in your DAW, send the kick to this plugin's sidechain input. "
                              "The kick is drawn under the bass.",
                              scopeHintRect, juce::Justification::topLeft, 4);
        }
    }
}
