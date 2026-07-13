#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <vector>

// How much to THIN the logo glyph's strokes, as a fraction of its font height,
// so its "line density" matches the title text beside it. The fallback glyph is
// heavier than "SONORA", so we erode it. ONE knob for both the home screen and
// the project view: bigger = slimmer strokes, 0 = the glyph's natural weight.
inline constexpr float kLogoThinFactor = 0.01f;

// The Sonora logo mark is the "ð" (eth) glyph's OUTLINE, rendered in the logo colour
// and slimmed to match the title text (the same mark the app icon is built from — see
// tools/generate_app_icon.cpp). macOS reaches that glyph via the U+1F4C4 codepoint its
// font stack substitutes to the mark; Windows' font substitution renders U+1F4C4 as
// replacement boxes ("tofu") instead. So on Windows we render the eth character (U+00F0)
// directly — the identical mark, via the identical outline machinery, just a codepoint
// the Windows font can actually draw. macOS keeps rendering its original glyph unchanged.
inline juce::String logoGlyphFor (const juce::String& glyph)
{
   #if JUCE_WINDOWS
    juce::ignoreUnused (glyph);
    return juce::String::fromUTF8 ("\xc3\xb0");   // "ð" (U+00F0, UTF-8 C3 B0)
   #else
    return glyph;
   #endif
}

// The Windows eth glyph (Segoe UI Bold) is heavier than the macOS mark, so render it at
// the regular (non-bold) weight — the same height — so its stroke density matches the
// slimmer macOS logo. macOS keeps drawing with its original (bold) font unchanged.
inline juce::Font logoFontFor (const juce::Font& f)
{
   #if JUCE_WINDOWS
    return juce::Font (juce::FontOptions().withHeight (f.getHeight()));
   #else
    return f;
   #endif
}

// Morphological erosion of an ARGB image's alpha channel by `radius` pixels
// (separable min-filter). Shrinks the opaque region inward, slimming strokes.
inline void erodeGlyphAlpha (juce::Image& img, int radius)
{
    if (radius <= 0)
        return;

    const int W = img.getWidth();
    const int H = img.getHeight();
    if (W <= 0 || H <= 0)
        return;

    juce::Image::BitmapData data (img, juce::Image::BitmapData::readWrite);

    std::vector<juce::uint8> a ((size_t) (W * H));
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            a[(size_t) (y * W + x)] = data.getPixelColour (x, y).getAlpha();

    std::vector<juce::uint8> hPass = a;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
        {
            int m = 255;
            for (int k = -radius; k <= radius; ++k)
            {
                const int xx = x + k;
                if (xx >= 0 && xx < W) m = juce::jmin (m, (int) a[(size_t) (y * W + xx)]);
            }
            hPass[(size_t) (y * W + x)] = (juce::uint8) m;
        }

    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
        {
            int m = 255;
            for (int k = -radius; k <= radius; ++k)
            {
                const int yy = y + k;
                if (yy >= 0 && yy < H) m = juce::jmin (m, (int) hPass[(size_t) (yy * W + x)]);
            }
            data.setPixelColour (x, y, data.getPixelColour (x, y).withAlpha ((juce::uint8) m));
        }
}

// ----------------------------------------------------------------------------
// LogoMark — a small non-interactive component that draws the app logo glyph and
// THINS its strokes to match the title text. The glyph is a font fallback whose
// strokes are heavier than "SONORA", so a plain juce::Label looks too dense next
// to it. We render the glyph (placed exactly like a centred-left label, so the
// shared layout maths below still position it correctly) into a supersampled
// mask, erode its alpha to slim the strokes, then draw it back — this works on
// the glyph's own coverage, so it's correct over any background (incl. the
// project view's gradient header).
// ----------------------------------------------------------------------------
class LogoMark : public juce::Component
{
public:
    LogoMark() { setInterceptsMouseClicks (false, false); }

    void setGlyph       (const juce::String& g) { glyph  = g; repaint(); }
    void setGlyphFont   (juce::Font f)          { font   = f; repaint(); }
    void setGlyphColour (juce::Colour c)        { colour = c; repaint(); }

    const juce::String& getGlyphText() const { return glyph; }
    juce::Font          getGlyphFont() const { return font; }

    void paint (juce::Graphics& g) override
    {
        if (glyph.isEmpty())
            return;

        // Build the glyph path placed like a centred-left label: left-justify on
        // the ink, centre the font-metric box vertically (matches juce::Label, so
        // layoutTitleWithLogo positions us the same as it would a label).
        juce::GlyphArrangement ga;
        ga.addLineOfText (font, logoGlyphFor (glyph), 0.0f, 0.0f);
        const auto bb = ga.getBoundingBox (0, -1, true);
        juce::Path p;
        ga.createPath (p);
        p.applyTransform (juce::AffineTransform::translation (
            -bb.getX(), (getHeight() - bb.getHeight()) * 0.5f - bb.getY()));

        const float thinPx = font.getHeight() * kLogoThinFactor;   // slim per side, in display px

        if (thinPx <= 0.05f)
        {
            g.setColour (colour);
            g.fillPath (p);
            return;
        }

        // Supersample → fill → erode alpha → draw back, for smooth sub-pixel slimming.
        const int ss = 4;
        const int w  = juce::jmax (1, getWidth()  * ss);
        const int h  = juce::jmax (1, getHeight() * ss);

        juce::Image img (juce::Image::ARGB, w, h, true);
        {
            juce::Graphics ig (img);
            ig.addTransform (juce::AffineTransform::scale ((float) ss));
            ig.setColour (colour);
            ig.fillPath (p);
        }

        erodeGlyphAlpha (img, juce::roundToInt (thinPx * (float) ss));

        g.setImageResamplingQuality (juce::Graphics::highResamplingQuality);
        g.drawImageTransformed (img, juce::AffineTransform::scale (1.0f / (float) ss));
    }

private:
    juce::String glyph;
    juce::Font   font   { juce::FontOptions().withHeight (26.0f).withStyle ("bold") };
    juce::Colour colour { juce::Colours::white };
};

// ----------------------------------------------------------------------------
// Shared "[logo] SONORA" header-title layout, used by both the home screen and
// the project view so they look identical.
//
// `icon` is a pre-styled LogoMark (caller sets glyph/font/colour; make it a bit
// larger than the text — the home page uses a 26/20 ratio) and `text` is a
// pre-styled label. Only their BOUNDS are set here:
//   * the logo sits at (x, ...) centred on the text's caps. JUCE centres the
//     font-metric box, so a taller glyph's visible ink would otherwise spill above
//     & below the caps and look like it hangs low. We measure the glyph's true ink
//     (createPath) and the text baseline (font metrics), then place the logo so its
//     ink centre lands on the caps' centre (then nudge a hair down for optics).
//   * the text sits immediately to the logo's right with a small gap.
//
// Returns the total width consumed (logo + gap + text) so callers can place the
// following controls without colliding.
// ----------------------------------------------------------------------------
inline int layoutTitleWithLogo (LogoMark& icon, juce::Label& text,
                                int x, int y, int height,
                                int gap = 5, float nudgeDown = -0.75f)
{
    auto inkBounds = [] (const juce::Font& f, const juce::String& s)
    {
        juce::GlyphArrangement ga;
        ga.addLineOfText (f, s, 0.0f, 0.0f);     // baseline at y = 0
        juce::Path p; ga.createPath (p);
        return p.getBounds();                    // visible ink, relative to baseline
    };

    const juce::Font iconFont = icon.getGlyphFont();
    const juce::Font textFont = text.getFont();
    const auto tInk = inkBounds (textFont, text.getText());

    // Text advance width so the label never clips the title text.
    juce::GlyphArrangement textGa;
    textGa.addLineOfText (textFont, text.getText(), 0.0f, 0.0f);
    const int textW = juce::jmax (1, juce::roundToInt (textGa.getBoundingBox (0, -1, true).getRight()));

    // Vertically CENTRE the logo on the caps' ink so it sits level with the text — a
    // tall glyph bottom-aligned looks like it floats high. Baseline of a
    // vertically-centred line = top + (boxH - fontHeight)/2 + ascent.
    const float textBaseline = y + (height - textFont.getHeight()) * 0.5f + textFont.getAscent();
    const float capsCentre   = textBaseline + (tInk.getY() + tInk.getBottom()) * 0.5f;

    const int iconBoxH = 48;   // generous box so the bigger mark never clips

    // Measure the glyph's true ink (the same mark LogoMark draws — see logoGlyphFor) and
    // solve the box top so the glyph's ink centre lands on the caps' centre, then nudge
    // for optics. The ink width keeps the following text tight.
    const auto  gInk        = inkBounds (iconFont, logoGlyphFor (icon.getGlyphText()));
    const int   glyphW      = juce::jmax (1, juce::roundToInt (gInk.getRight()));
    const float glyphCentre = (gInk.getY() + gInk.getBottom()) * 0.5f;    // rel. to glyph baseline
    const float iconTop     = capsCentre - glyphCentre
                            - (iconBoxH - iconFont.getHeight()) * 0.5f
                            - iconFont.getAscent()
                            + nudgeDown;

    icon.setBounds (x, juce::roundToInt (iconTop), glyphW + 2, iconBoxH);
    text.setBounds (x + glyphW + gap, y, textW + 2, height);

    return glyphW + gap + textW;
}
