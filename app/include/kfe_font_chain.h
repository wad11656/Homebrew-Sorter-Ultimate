// kfe_font_chain.h -- make intraFont's alt-font fallback look like one font.
//
// intraFont draws a character missing from a font (e.g. Japanese text drawn
// with ltn0.pgf) using that font's altFont -- but with the ALT font's own
// size, colour and shadow, i.e. whatever was last set on it. Result: CJK text
// comes out at a random size, always white, without the selection glow.
//
// Include this right after <intraFont.h>: every intraFontSetStyle() call then
// applies the same style to the whole alt-font chain.
//
// It also applies per-string size multipliers from the translation files
// ("key=text|0.9"): intraFontPrint / intraFontMeasureText of a registered
// translated string (matched by pointer, so copies and wrapped pieces are not
// affected) draw and measure it at that multiple of the current size.
// Related text should share one size: see kfeTextScaleMin / KfeTextScaleBypass.
//
// And: the firmware fonts' "_" is practically invisible, so every printed
// underscore gets a 1px line drawn under it in the text colour (only strings
// that contain '_' pay anything for this).
#pragma once

#include <intraFont.h>
#include <pspgu.h>
#include <cstring>
#include <initializer_list>
#include <utility>
#include <vector>

static inline void kfeIntraFontSetStyleChain(intraFont* font, float size, unsigned int color,
                                             unsigned int shadowColor, float angle, unsigned int options) {
    int guard = 0;
    for (intraFont* f = font; f && guard < 8; f = f->altFont, ++guard) {
        intraFontSetStyle(f, size, color, shadowColor, angle, options);
    }
}

// Registered (string pointer, size multiplier) pairs. Few entries: linear scan.
inline std::vector<std::pair<const char*, float> >& kfeTextScaleRegistry() {
    static std::vector<std::pair<const char*, float> > r;
    return r;
}
inline float kfeTextScaleFor(const char* s) {
    const std::vector<std::pair<const char*, float> >& r = kfeTextScaleRegistry();
    if (!s || r.empty()) return 1.0f;
    for (size_t i = 0; i < r.size(); ++i)
        if (r[i].first == s) return r[i].second;
    return 1.0f;
}

// Text drawn as part of a group (a panel's key hints, a menu's options) gets
// one size for the whole group, worked out by the caller. While a bypass is
// alive, print/measure ignore the per-string multiplier so it is not applied
// twice.
inline int& kfeTextScaleBypassDepth() { static int d = 0; return d; }
struct KfeTextScaleBypass {
    KfeTextScaleBypass() { ++kfeTextScaleBypassDepth(); }
    ~KfeTextScaleBypass() { --kfeTextScaleBypassDepth(); }
};
inline float kfeTextScaleActive(const char* s) {
    return kfeTextScaleBypassDepth() > 0 ? 1.0f : kfeTextScaleFor(s);
}
// Smallest multiplier among a group of strings.
inline float kfeTextScaleMin(std::initializer_list<const char*> group) {
    float m = 1.0f;
    for (const char* s : group) { const float v = kfeTextScaleFor(s); if (v < m) m = v; }
    return m;
}

// Lines under the underscores of the first line of text, as just printed at
// (x, y) with font's current style.
static inline void kfeDrawUnderscores(intraFont* font, float x, float y, const char* text) {
    if (!font || !text) return;
    const char* first = strchr(text, '_');
    if (!first) return;
    size_t len = strcspn(text, "\n");
    if ((size_t)(first - text) >= len) return;
    char buf[256];
    if (len > sizeof(buf) - 1) len = sizeof(buf) - 1;

    float startX = x;
    const unsigned align = font->options & 0x600u;   // PGF_ALIGN_MASK
    if (align == INTRAFONT_ALIGN_CENTER || align == INTRAFONT_ALIGN_RIGHT) {
        memcpy(buf, text, len); buf[len] = 0;
        const float w = intraFontMeasureText(font, buf);
        startX -= (align == INTRAFONT_ALIGN_RIGHT) ? w : w * 0.5f;
    }
    const float uw = intraFontMeasureText(font, "_");
    int lineW = (int)(uw + 1.0f);
    if (lineW < 1) lineW = 1;

    int count = 0;
    for (size_t i = 0; i < len; ++i) if (text[i] == '_') ++count;
    struct V { unsigned color; short x, y, z; };
    V* v = (V*)sceGuGetMemory((unsigned)(count * 2) * sizeof(V));
    int k = 0;
    for (size_t i = 0; i < len && k < count * 2; ++i) {
        if (text[i] != '_') continue;
        memcpy(buf, text, i); buf[i] = 0;
        const short ux = (short)(startX + intraFontMeasureText(font, buf));
        const short uy = (short)(y + 1.0f);
        v[k++] = { font->color, ux, uy, 0 };
        v[k++] = { font->color, (short)(ux + lineW), (short)(uy + 1), 0 };
    }
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, k, 0, v);
    sceGuEnable(GU_TEXTURE_2D);
}

// intraFont gives .bwfon characters (the Chinese gb3s1518 font: simplified
// characters missing from jpn0/kr0) no real glow -- just one small generic
// blob behind every character, which leaves most of the glyph un-haloed.
// For text with such characters and a visible shadow colour, draw the halo
// ourselves: the bwfon characters themselves in the shadow colour, offset by
// 1px all round (everything else invisible in that pass), then the text
// normally with the bwfon blob switched off.
extern "C" unsigned short intraFontGetID(intraFont* font, unsigned short ucs);

static inline intraFont* kfeBwfonInChain(intraFont* font) {
    int guard = 0;
    for (intraFont* f = font; f && guard < 8; f = f->altFont, ++guard)
        if (f->fileType == FILETYPE_BWFON) return f;
    return nullptr;
}
// True when some character of text is drawn by bw (no earlier font has it).
static inline bool kfeTextUsesFont(intraFont* font, intraFont* bw, const char* text) {
    for (const unsigned char* p = (const unsigned char*)text; *p; ) {
        unsigned cp = *p;
        int n = 0;
        if (cp < 0x80) { ++p; continue; }
        else if ((cp & 0xE0) == 0xC0) { n = 1; cp &= 0x1F; }
        else if ((cp & 0xF0) == 0xE0) { n = 2; cp &= 0x0F; }
        else { ++p; continue; }
        ++p;
        for (int k = 0; k < n && *p; ++k, ++p) cp = (cp << 6) | (*p & 0x3F);
        if (cp < 0x2E80) continue;
        int guard = 0;
        for (intraFont* f = font; f && guard < 8; f = f->altFont, ++guard) {
            if (f == bw) return true;
            if (intraFontGetID(f, (unsigned short)cp) != 65535) break;
        }
    }
    return false;
}
static inline float kfeIntraFontPrintGlow(intraFont* font, float x, float y, const char* text) {
    intraFont* bw = font ? kfeBwfonInChain(font) : nullptr;
    if (!bw || !text || (bw->shadowColor >> 24) == 0 || !kfeTextUsesFont(font, bw, text))
        return intraFontPrint(font, x, y, text);

    unsigned col[8], sh[8];
    int n = 0;
    for (intraFont* f = font; f && n < 8; f = f->altFont, ++n) { col[n] = f->color; sh[n] = f->shadowColor; }
    const unsigned glow = bw->shadowColor;
    const unsigned ga = glow >> 24;
    n = 0;
    for (intraFont* f = font; f && n < 8; f = f->altFont, ++n) { f->color = 0; f->shadowColor = 0; }
    // Soft glow like the PGF fonts' own: three rings of faint copies out to
    // ~3px (at size 0.8; it grows with the text size, as theirs does), so it
    // is brightest at the character and fades out -- and reaches far enough
    // to merge with the neighbouring characters' glow. Faint shadows
    // (unselected rows) only get the inner ring.
    struct Ring { int n; signed char o[16][2]; unsigned pct; };
    static const Ring rings[3] = {
        { 8,  { {-1,-1},{0,-1},{1,-1},{-1,0},{1,0},{-1,1},{0,1},{1,1} }, 12 },
        { 12, { {-1,-2},{0,-2},{1,-2},{-1,2},{0,2},{1,2},{-2,-1},{-2,0},{-2,1},{2,-1},{2,0},{2,1} }, 7 },
        { 16, { {-1,-3},{0,-3},{1,-3},{-1,3},{0,3},{1,3},{-3,-1},{-3,0},{-3,1},{3,-1},{3,0},{3,1},
                {-2,-2},{2,-2},{-2,2},{2,2} }, 4 },
    };
    float k = bw->size / 0.8f;                     // spread follows text size
    if (k < 0.75f) k = 0.75f;
    const int nRings = (ga >= 0x80) ? 3 : 1;
    for (int r = nRings - 1; r >= 0; --r) {
        const unsigned ra = (ga * (nRings == 1 ? 30u : rings[r].pct)) / 100;
        if (!ra) continue;
        bw->color = (ra << 24) | (glow & 0x00FFFFFF);
        for (int i = 0; i < rings[r].n; ++i)
            intraFontPrint(font, x + rings[r].o[i][0] * k, y + rings[r].o[i][1] * k, text);
    }
    n = 0;
    for (intraFont* f = font; f && n < 8; f = f->altFont, ++n) { f->color = col[n]; f->shadowColor = sh[n]; }

    bw->shadowColor = 0;                                  // no generic blob
    const float r = intraFontPrint(font, x, y, text);
    bw->shadowColor = glow;
    return r;
}

static inline float kfeIntraFontPrintScaled(intraFont* font, float x, float y, const char* text) {
    const float m = kfeTextScaleActive(text);
    if (m == 1.0f || !font) {
        const float r = kfeIntraFontPrintGlow(font, x, y, text);
        kfeDrawUnderscores(font, x, y, text);
        return r;
    }
    float saved[8];
    int n = 0;
    for (intraFont* f = font; f && n < 8; f = f->altFont) { saved[n++] = f->size; f->size *= m; }
    const float r = kfeIntraFontPrintGlow(font, x, y, text);
    kfeDrawUnderscores(font, x, y, text);
    n = 0;
    for (intraFont* f = font; f && n < 8; f = f->altFont) f->size = saved[n++];
    return r;
}
static inline float kfeIntraFontMeasureScaled(intraFont* font, const char* text) {
    return intraFontMeasureText(font, text) * kfeTextScaleActive(text);
}

#define intraFontSetStyle(font, size, color, shadowColor, angle, options) \
    kfeIntraFontSetStyleChain((font), (size), (color), (shadowColor), (angle), (options))
#define intraFontPrint(font, x, y, text) kfeIntraFontPrintScaled((font), (x), (y), (text))
#define intraFontMeasureText(font, text) kfeIntraFontMeasureScaled((font), (text))
