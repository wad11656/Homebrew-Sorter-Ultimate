#include "MessageBox.h"
#include <pspgu.h>
#include <pspdisplay.h>
#include <pspctrl.h>
#include <pspkernel.h>
#include <string>
#include <vector>
#include <cstring>
#include <cstdint>
#include <cmath>
#include "kfe_app_i18n.h"

// ---- time helper ----
static inline unsigned long long now_us() {
    // sceKernelGetSystemTimeWide returns microseconds since boot
    return sceKernelGetSystemTimeWide();
}

// Filled-rect helper (2-vertex sprite)
static void mbDrawRect(int x, int y, int w, int h, unsigned color) {
    struct V { unsigned color; short x, y, z; };
    V* v = (V*)sceGuGetMemory(2 * sizeof(V));
    v[0] = { color, (short)x,       (short)y,       0 };
    v[1] = { color, (short)(x + w), (short)(y + h), 0 };
    sceGuDisable(GU_TEXTURE_2D);
    sceGuShadeModel(GU_FLAT);
    sceGuAmbientColor(0xFFFFFFFF);
    sceGuDrawArray(GU_SPRITES,
                   GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D,
                   2, 0, v);
}

static void mbDrawTextureScaled(Texture* tex, float x, float y, float h, unsigned color) {
    // Whole-pixel position: a nearest-filtered sprite at a fractional x/y
    // samples one texel outside the image, so an icon's edge column showed up
    // on its other side.
    x = floorf(x + 0.5f); y = floorf(y + 0.5f);
    if (!tex || !tex->data || tex->width <= 0 || tex->height <= 0 || h <= 0.0f) return;
    const float scale = h / (float)tex->height;
    const float w = (float)tex->width * scale;

    sceKernelDcacheWritebackRange(tex->data, tex->stride * tex->height * 4);
    sceGuTexFlush();

    sceGuEnable(GU_TEXTURE_2D);
    sceGuTexMode(GU_PSM_8888, 0, 0, GU_FALSE);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
    sceGuTexImage(0, tex->stride, tex->stride, tex->stride, tex->data);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);

    const float u0 = 0.0f, v0 = 0.0f;
    const float u1 = (float)tex->width - 0.5f;
    const float v1 = (float)tex->height - 0.5f;

    struct V { float u, v; unsigned color; float x, y, z; };
    V* v = (V*)sceGuGetMemory(2 * sizeof(V));
    v[0] = { u0, v0, color, x,     y,     0.0f };
    v[1] = { u1, v1, color, x + w, y + h, 0.0f };
    sceGuDrawArray(GU_SPRITES, GU_TEXTURE_32BITF | GU_COLOR_8888 |
                              GU_VERTEX_32BITF  | GU_TRANSFORM_2D, 2, nullptr, v);
    sceGuDisable(GU_TEXTURE_2D);
}

static void mbDrawHFadeLine(int x, int y, int w, int h, unsigned char peakAlpha, int fadePx, unsigned rgbNoAlpha) {
    if (w <= 0 || h <= 0) return;
    if (fadePx < 1) fadePx = 1;
    for (int i = 0; i < w; ++i) {
        int left = i;
        int right = (w - 1) - i;
        int edgeDist = (left < right) ? left : right;
        float t = (edgeDist >= fadePx) ? 1.0f : ((float)edgeDist / (float)fadePx);
        unsigned a = (unsigned)(peakAlpha * t + 0.5f);
        if (a == 0) continue;
        mbDrawRect(x + i, y, 1, h, ((a & 0xFF) << 24) | (rgbNoAlpha & 0x00FFFFFF));
    }
}

// Decode one UTF-8 character; len gets its byte length (1 for a bad byte).
static uint32_t mbUtf8Decode(const char* p, size_t& len) {
    const unsigned char c = (unsigned char)p[0];
    len = 1;
    if (c < 0x80) return c;
    int n = 0; uint32_t cp = 0;
    if      ((c & 0xE0) == 0xC0) { n = 1; cp = c & 0x1F; }
    else if ((c & 0xF0) == 0xE0) { n = 2; cp = c & 0x0F; }
    else if ((c & 0xF8) == 0xF0) { n = 3; cp = c & 0x07; }
    else return c;
    for (int k = 1; k <= n; ++k) {
        const unsigned char cc = (unsigned char)p[k];
        if ((cc & 0xC0) != 0x80) return c;   // truncated: treat lead byte alone
        cp = (cp << 6) | (cc & 0x3F);
    }
    len = (size_t)n + 1;
    return cp;
}

// Width in "chars": 2 for CJK, kana, Hangul and full-width forms, else 1.
static int mbCpUnits(uint32_t cp) {
    if ((cp >= 0x1100 && cp <= 0x11FF) ||   // Hangul Jamo
        (cp >= 0x2E80 && cp <= 0x9FFF) ||   // CJK radicals, punctuation, kana, ideographs
        (cp >= 0xAC00 && cp <= 0xD7AF) ||   // Hangul syllables
        (cp >= 0xF900 && cp <= 0xFAFF) ||   // CJK compatibility ideographs
        (cp >= 0xFF00 && cp <= 0xFF60) ||   // full-width forms
        (cp >= 0xFFE0 && cp <= 0xFFE6))
        return 2;
    return 1;
}

// CJK punctuation that must not start a line.
static bool mbNoBreakBefore(uint32_t cp) {
    switch (cp) {
        case 0x3001: case 0x3002: case 0x300D: case 0x300F: case 0x3011:
        case 0xFF01: case 0xFF09: case 0xFF0C: case 0xFF0E: case 0xFF1A:
        case 0xFF1B: case 0xFF1F: case 0x30FC: case 0x2026:
        case 0x201D: case 0x2019:                                           // ” ’
        case 0x22EF:                                                        // ⋯ (CJK ellipsis)
            return true;
        default:
            return false;
    }
}

// Opening brackets/quotes (and the full-width colon of "例：") must not end a line.
static bool mbNoBreakAfter(uint32_t cp) {
    switch (cp) {
        case 0x300C: case 0x300E: case 0x3010: case 0x3008: case 0x300A:  // 「『【〈《
        case 0xFF08: case 0x201C: case 0x2018:                              // （ “ ‘
        case 0xFF1A:                                                        // ：
            return true;
        default:
            return false;
    }
}

static void mbCountLinesMaxChars(const char* s, int& outMaxChars, int& outLines) {
    outMaxChars = 0;
    outLines = 1;
    if (!s || !*s) return;
    int cur = 0;
    for (const char* p = s; *p; ) {
        if (*p == '\n') {
            if (cur > outMaxChars) outMaxChars = cur;
            cur = 0;
            ++outLines;
            ++p;
        } else {
            size_t clen = 1;
            cur += mbCpUnits(mbUtf8Decode(p, clen));
            p += clen;
        }
    }
    if (cur > outMaxChars) outMaxChars = cur;
}

MessageBox::MessageBox(const char* message,
                       Texture* okIcon,
                       int screenW, int screenH,
                       float textScale,
                       int iconTargetH,
                       const char* okLabel,
                       int padX,   int padY,
                       int wrapTweakPx,
                       int forcedPxPerChar,
                       int panelW, int panelH,
                       unsigned closeButton)
: _msg(message),
  _okLabel(okLabel),
  _icon(okIcon),
  _screenW(screenW), _screenH(screenH),
  _x(0), _y(0), _w(panelW), _h(panelH),
  _padX(padX), _padY(padY),
  _wrapTweakPx(wrapTweakPx),
  _forcedPxPerChar(forcedPxPerChar),
  _textScale(textScale),
  _iconTargetH(iconTargetH),
  _visible(true),
  _closeButton(closeButton),
  _cancelButton(0),
  _canceled(false),
  _lastButtons(0),
  _holdStartUs(0),
  _holdMask(0),
  _armedForInput(true),
  _inputPrimed(false) {
    if (_w <= 0 || _h <= 0) {
        int maxChars = 0, lines = 1;
        mbCountLinesMaxChars(_msg, maxChars, lines);
        if (maxChars <= 0) maxChars = 1;
        int approxPxPerChar = (_forcedPxPerChar > 0)
                            ? _forcedPxPerChar
                            : (int)(14.0f * _textScale + 0.5f);
        if (approxPxPerChar < 6) approxPxPerChar = 6;
        const int lineH = (int)(24.0f * _textScale + 0.5f);
        const int textW = maxChars * approxPxPerChar;
        const int textH = lines * lineH;
        const int bottomAreaH = (_iconTargetH > 0 ? (_iconTargetH + 14) : 14);
        const int needW = textW + (_padX * 2);
        const int needH = _padY + textH + bottomAreaH + 6;
        if (_w <= 0) _w = needW;
        if (_h <= 0) _h = needH;
        const int maxW = _screenW - 20;
        const int maxH = _screenH - 20;
        if (_w > maxW) _w = maxW;
        if (_h > maxH) _h = maxH;
    }
    _x = (_screenW - _w) / 2;
    _y = (_screenH - _h) / 2;
}

bool MessageBox::update() {
    if (!_visible) return false;

    // --- Robust, non-blocking input sampling with debounce/hold fallback ---
    // Using "peek" avoids blocking frames and missing edges when heavy work happens elsewhere.
    SceCtrlData pad{}; 
    sceCtrlPeekBufferPositive(&pad, 1);
    unsigned now = pad.Buttons;

    // Per-instance input state: avoids cross-modal interference when multiple
    // MessageBox instances are updated in the same frame (e.g. msgBox + gUsbBox).
    if (!_inputPrimed) {
        _inputPrimed = true;
        _lastButtons = now;
        _holdStartUs = 0;
        _holdMask = 0;
        _armedForInput = false; // require one release after the modal appears
    }

    // Arm when the close button is fully released
    if (!_armedForInput) {
        unsigned gate = _closeButton | _cancelButton;
        if ((now & gate) == 0) {
            _armedForInput = true;
            _holdStartUs = 0;
            _holdMask = 0;
        }
        _lastButtons = now;
        return _visible;
    }

    // Edge detection + hold fallback (helps when edges are missed due to long frames)
    unsigned newlyPressed = now & ~_lastButtons;
    bool cancel = (_cancelButton != 0) && ((newlyPressed & _cancelButton) != 0);
    bool close = (!cancel) && ((newlyPressed & _closeButton) != 0);

    if (!close && !cancel) {
        unsigned curMask = 0;
        if (_cancelButton && (now & _cancelButton)) curMask = _cancelButton;
        else if (now & _closeButton) curMask = _closeButton;

        if (curMask == 0) {
            _holdStartUs = 0;
            _holdMask = 0;
        } else {
            if (curMask != _holdMask) {
                _holdMask = curMask;
                _holdStartUs = now_us();
            } else {
                if (_holdStartUs == 0) _holdStartUs = now_us();
                unsigned long long elapsed = now_us() - _holdStartUs;
                // 220ms hold fallback: feels snappy but forgiving
                if (elapsed >= 220000ULL) {
                    if (_holdMask == _cancelButton) cancel = true;
                    else if (_holdMask == _closeButton) close = true;
                }
            }
        }
    }

    _lastButtons = now;

    if (close || cancel) {
        _canceled = cancel;
        _visible = false;
        // If this instance is reused later, require a fresh release gate.
        _armedForInput = false;
        _inputPrimed = false;
    }
    return _visible;
}



// very simple char-based wrapper with a better px/char estimate.
// UTF-8 aware: a character is never split, and CJK / Hangul / full-width
// characters count as two "chars" (they are about twice as wide as Latin
// letters). Lines may also break between CJK characters, which have no spaces.
// For plain ASCII text this wraps exactly as the old byte-based version did.
static void wrapTextByChars(const char* text, int maxCharsPerLine, std::vector<std::string>& outLines) {
    outLines.clear();
    if (!text || !*text) return;

    const char* s = text;
    while (*s) {
        size_t i = 0;
        int units = 0;
        long lastBreak = -1;
        bool lastBreakSpace = false;
        uint32_t prevCp = 0;
        bool hitNewline = false;
        bool overflow = false;
        while (s[i]) {
            if (s[i] == '\n') { hitNewline = true; break; }
            size_t clen = 1;
            const uint32_t cp = mbUtf8Decode(s + i, clen);
            const int w = mbCpUnits(cp);
            if (units + w > maxCharsPerLine) { overflow = true; break; }
            if (cp == ' ') { lastBreak = (long)i; lastBreakSpace = true; }
            else if (i > 0 && w == 2 && !mbNoBreakBefore(cp) && !mbNoBreakAfter(prevCp)) { lastBreak = (long)i; lastBreakSpace = false; }
            units += w;
            i += clen;
            prevCp = cp;
        }

        size_t cut = i;
        bool skipSpace = false;
        if (!hitNewline && overflow && lastBreak >= 0) {
            cut = (size_t)lastBreak;   // wrap at last space / CJK boundary
            skipSpace = lastBreakSpace;
        }

        outLines.emplace_back(std::string(s, s + cut));

        if (hitNewline && cut == i) {
            s += cut + 1;
        } else if (cut == 0) {
            // force progress on a long word (one whole character)
            size_t clen = 1;
            mbUtf8Decode(s, clen);
            s += clen;
        } else {
            s += cut + (skipSpace ? 1 : 0);
        }

        while (*s == ' ') ++s;   // trim leading spaces for next line
    }
}

static bool mbHasWideChars(const char* s) {
    if (!s) return false;
    for (const char* p = s; *p; ) {
        size_t clen = 1;
        if (mbCpUnits(mbUtf8Decode(p, clen)) == 2) return true;
        p += clen;
    }
    return false;
}

// Wrap by real pixel width (for CJK text, where the char-count estimate is
// too far off). Same break rules as wrapTextByChars. Line 0 is measured at
// titleScale, later lines at subScale -- the scales render() draws them at.
static void wrapTextMeasured(intraFont* font, const char* text, float maxW,
                             float titleScale, float subScale,
                             std::vector<std::string>& outLines) {
    outLines.clear();
    if (!text || !*text || !font) return;
    char ch[8];
    const char* s = text;
    while (*s) {
        const float scale = outLines.empty() ? titleScale : subScale;
        intraFontSetStyle(font, scale, 0xFFFFFFFF, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
        size_t i = 0;
        float used = 0.0f;
        long lastBreak = -1;
        bool lastBreakSpace = false;
        uint32_t prevCp = 0;
        bool hitNewline = false;
        bool overflow = false;
        while (s[i]) {
            if (s[i] == '\n') { hitNewline = true; break; }
            size_t clen = 1;
            const uint32_t cp = mbUtf8Decode(s + i, clen);
            std::memcpy(ch, s + i, clen);
            ch[clen] = '\0';
            const float cw = intraFontMeasureText(font, ch);
            if (i > 0 && used + cw > maxW) { overflow = true; break; }
            if (cp == ' ') { lastBreak = (long)i; lastBreakSpace = true; }
            else if (i > 0 && mbCpUnits(cp) == 2 && !mbNoBreakBefore(cp) && !mbNoBreakAfter(prevCp)) { lastBreak = (long)i; lastBreakSpace = false; }
            used += cw;
            i += clen;
            prevCp = cp;
        }

        size_t cut = i;
        bool skipSpace = false;
        if (!hitNewline && overflow && lastBreak > 0) {
            cut = (size_t)lastBreak;
            skipSpace = lastBreakSpace;
        } else if (!hitNewline && overflow) {
            // One word wider than the line: never split it mid-word; let it
            // run to its end (the next space / line break / CJK character).
            while (s[i] && s[i] != ' ' && s[i] != '\n') {
                size_t clen = 1;
                if (mbCpUnits(mbUtf8Decode(s + i, clen)) == 2) break;
                i += clen;
            }
            cut = i;
            if (s[i] == '\n') hitNewline = true;
        }
        outLines.emplace_back(std::string(s, s + cut));
        if (hitNewline && cut == i) s += cut + 1;
        else s += cut + (skipSpace ? 1 : 0);
        while (*s == ' ') ++s;
    }
}

void MessageBox::render(intraFont* font) {
    if (!_visible) return;

    // Activate font to properly bind font texture to GPU
    if (font) intraFontActivate(font);

    // Dim overlay
    sceGuDisable(GU_DEPTH_TEST);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    mbDrawRect(0, 0, _screenW, _screenH, 0x88000000);

    // Panel + border
    const unsigned COLOR_PANEL    = 0xD0303030;
    const unsigned COLOR_BORDER   = 0xFFFFFFFF;
    const unsigned COLOR_TEXT     = 0xFFFFFFFF;
    const unsigned PROG_BAR_BG    = 0xFF666666;
    const unsigned PROG_BAR_FILL  = 0xFFFFFFFF; // white fill; simple and readable

    // Icon-led lines (the USB warning) never wrap: widen the box, centred,
    // if one is wider than the panel. Once per text.
    if (font && _inlineToken && *_inlineToken && _msg && _tokenFitSrc != _msg) {
        _tokenFitSrc = _msg;
        _tokenFit = 1.0f;
        const float sc = (_useSubtitleStyle && _subtitleScale > 0.0f) ? _subtitleScale : _textScale;
        const std::string tok = std::string(_inlineToken) + " ";
        int need = 0;
        float needIcon = 0.0f, needText = 0.0f;
        for (const char* ls = _msg;;) {
            const char* le = std::strchr(ls, '\n');
            const std::string ln = le ? std::string(ls, le) : std::string(ls);
            if (ln.compare(0, tok.size(), tok) == 0) {
                float iconH = 12.0f * (sc / 0.7f);
                if (iconH < 8.0f) iconH = 8.0f;
                float iconW = 0.0f;
                if (_inlineIcon && _inlineIcon->data && _inlineIcon->height > 0)
                    iconW = (float)_inlineIcon->width * (iconH / (float)_inlineIcon->height) + 4.0f;
                intraFontSetStyle(font, sc, 0xFFFFFFFF, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
                const float tw = intraFontMeasureText(font, ln.c_str() + tok.size());
                const int w = (int)(iconW + tw + 0.99f) + 2 * _padX;
                if (w > need) { need = w; needIcon = iconW; needText = tw; }
            }
            if (!le) break;
            ls = le + 1;
        }
        if (need > _w) {
            _w = std::min(need, _screenW - 8);
            _x = (_screenW - _w) / 2;
            // Past the screen width: draw those lines smaller instead.
            const float room = (float)(_w - 2 * _padX) - needIcon;
            if (need > _w && needText > 0.0f && room > 0.0f) _tokenFit = room / needText;
        }
    }

    // Content box (respect padding; padY lowers the first line)
    const int innerW = _w - 2 * _padX;

    // px/char estimate (override if forcedPxPerChar > 0)
    int approxPxPerChar = (_forcedPxPerChar > 0)
                        ? _forcedPxPerChar
                        : (int)(14.0f * _textScale + 0.5f);
    if (approxPxPerChar < 6) approxPxPerChar = 6;
    // Give some slack so it wraps later if desired
    int maxChars = (innerW + _wrapTweakPx) / approxPxPerChar;
    if (maxChars < 8) maxChars = 8;

    // ---- Title / message (existing) ----
    // Title + subtitle boxes: the first line ("Uncategorized Disabled") is the
    // title. It stays one line and, when a translation is wider than the
    // panel, is drawn smaller to fit (_titleFit). The rest wraps as body text.
    // Lines are worked out once per text/width/scales and cached.
    std::vector<std::string> lines;
    const char* msgText = _msg ? _msg : "";
    const float subScaleW = (_useSubtitleStyle && _subtitleScale > 0.0f) ? _subtitleScale : _textScale;
    const char* titleNl = _useSubtitleStyle ? std::strchr(msgText, '\n') : nullptr;
    // Button-less status boxes ("Loading...", "Returning..."): one line per
    // explicit line of text, never wrapped. A translation wider than the box
    // widens it (staying centred); only past the screen width does it shrink.
    const bool statusBox = !_progEnabled && !_icon && !(_animFrames && _animCount > 0) &&
                           !(_okLabel && *_okLabel) && !_cancelIcon &&
                           !(_cancelLabel && *_cancelLabel);
    if (!font) {
        wrapTextByChars(msgText, maxChars, lines);
    } else {
        const float key = _textScale * 1000.0f + subScaleW + (statusBox ? 0.5f : 0.0f);
        if (_wrapSrcW != innerW || _wrapSrc != msgText || _wrapScaleKey != key) {
            _wrapLines.clear();
            _titleFit = 1.0f;
            _statusFit = 1.0f;
            const char* body = msgText;
            if (statusBox) {
                float widest = 0.0f;
                const char* ls = msgText;
                for (;;) {
                    const char* le = std::strchr(ls, '\n');
                    _wrapLines.push_back(le ? std::string(ls, le) : std::string(ls));
                    intraFontSetStyle(font, (_wrapLines.size() == 1) ? _textScale : subScaleW,
                                      0xFFFFFFFF, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
                    const float w = intraFontMeasureText(font, _wrapLines.back().c_str());
                    if (w > widest) widest = w;
                    if (!le) break;
                    ls = le + 1;
                }
                const int margin = 8;                        // each side (English boxes have ~10)
                const int need = (int)(widest + 0.99f) + margin * 2;
                if (need > _w) {
                    _w = std::min(need, _screenW - 8);
                    _x = (_screenW - _w) / 2;
                    if (need > _w && widest > 0.0f) _statusFit = (float)(_w - margin * 2) / widest;
                }
                body = "";
            } else if (titleNl) {
                const std::string title(msgText, titleNl);
                _wrapLines.push_back(title);
                intraFontSetStyle(font, _textScale, 0xFFFFFFFF, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
                const float tw = intraFontMeasureText(font, title.c_str());
                if (tw > (float)innerW && tw > 0.0f) _titleFit = (float)innerW / tw;
                body = titleNl + 1;
            }
            const float firstScale = titleNl ? subScaleW : _textScale;
            std::vector<std::string> bodyLines;
            // Lines led by the inline icon token (the USB box's warning) are
            // always one line -- the panel is sized to them -- so only the
            // text before them wraps.
            std::string bodyHead;
            std::vector<std::string> tokenLines;
            if (*body && _inlineToken && *_inlineToken) {
                const std::string marker = std::string("\n") + _inlineToken + " ";
                const char* at = std::strstr(body, marker.c_str());
                if (at) {
                    bodyHead.assign(body, at);
                    for (const char* ls = at + 1;;) {
                        const char* le = std::strchr(ls, '\n');
                        tokenLines.push_back(le ? std::string(ls, le) : std::string(ls));
                        if (!le) break;
                        ls = le + 1;
                    }
                    body = bodyHead.c_str();
                }
            }
            if (!*body) {
                // status box: lines already set
            } else if (mbHasWideChars(body)) {
                // CJK: the per-char estimate (+ the English-tuned wrap slack)
                // overruns the panel, so wrap to the real inner width.
                wrapTextMeasured(font, body, (float)innerW, firstScale, subScaleW, bodyLines);
            } else {
                wrapTextByChars(body, maxChars, bodyLines);
                // The per-char estimate is tuned for English; a longer-worded
                // translation can overrun the panel. Then wrap by real width.
                const float tokenW = (_inlineToken && _inlineIcon) ? 18.0f : 0.0f;
                for (size_t i = 0; i < bodyLines.size(); ++i) {
                    const float sc = (i == 0) ? firstScale : subScaleW;
                    intraFontSetStyle(font, sc, 0xFFFFFFFF, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
                    const char* t = bodyLines[i].c_str();
                    float extra = 0.0f;
                    if (_inlineToken) {
                        const size_t tl = std::strlen(_inlineToken);
                        if (tl && std::strncmp(t, _inlineToken, tl) == 0 && t[tl] == ' ') { t += tl + 1; extra = tokenW; }
                    }
                    if (intraFontMeasureText(font, t) + extra > (float)innerW) {
                        const bool bodyHasToken = _inlineToken && *_inlineToken && std::strstr(body, _inlineToken);
                        wrapTextMeasured(font, body, (float)innerW - (bodyHasToken ? tokenW : 0.0f), firstScale, subScaleW, bodyLines);
                        break;
                    }
                }
            }
            bodyLines.insert(bodyLines.end(), tokenLines.begin(), tokenLines.end());
            _wrapLines.insert(_wrapLines.end(), bodyLines.begin(), bodyLines.end());
            _wrapSrc = msgText;
            _wrapSrcW = innerW;
            _wrapScaleKey = key;
        }
        lines = _wrapLines;

        // Longer translations can wrap to more lines than the box was sized
        // for: grow it (once, staying centred) instead of dropping lines.
        const bool hasButton = _icon || (_animFrames && _animCount > 0) || (_okLabel && *_okLabel) ||
                               _cancelIcon || (_cancelLabel && *_cancelLabel);
        if (!_grewToFit && hasButton && !_progEnabled && lines.size() > 1) {
            _grewToFit = true;
            const int iconH2 = (_animFrames && _animCount > 0 && _animTargetH > 0) ? _animTargetH : _iconTargetH;
            int lastY = _padY;
            for (size_t i = 0; i + 1 < lines.size(); ++i) {
                int lh = (int)(24.0f * ((i == 0) ? _textScale : subScaleW) + 0.5f);
                if (i == 0 && _useSubtitleStyle) { lh += _subtitleGapAdjust; if (lh < 8) lh = 8; }
                lastY += lh;
            }
            // An icon-led last line (the USB warning) is drawn 5px lower and
            // reads crowded right on top of the button: give it room.
            int tokenDrop = 0;
            if (_inlineToken && *_inlineToken) {
                const std::string tok = std::string(_inlineToken) + " ";
                if (lines.back().compare(0, tok.size(), tok) == 0) tokenDrop = 5 + 9;   // same 15px gap as English
            }
            const int needH = lastY + tokenDrop + iconH2 + _okBottomPad + 6;
            if (needH > _h) {
                _h = std::min(needH, _screenH - 4);
                _y = (_screenH - _h) / 2;
            }
        }
    }

    mbDrawRect(_x - 1, _y - 1, _w + 2, _h + 2, COLOR_BORDER);
    mbDrawRect(_x, _y, _w, _h, COLOR_PANEL);
    const int innerX = _x + _padX;
    const int innerY = _y + _padY;

    int y = innerY + (_progEnabled ? 2 : 0);
    if (font) {
        const float titleScale = _textScale;
        const float subtitleScale = (_useSubtitleStyle && _subtitleScale > 0.0f)
                                    ? _subtitleScale : _textScale;
        const unsigned titleColor = COLOR_TEXT;
        const unsigned subtitleColor = _useSubtitleStyle ? _subtitleColor : COLOR_TEXT;
        auto lineHFor = [](float scale) {
            return (int)(24.0f * scale + 0.5f);
        };

        // reserve bottom area for icon/OK OR for the progress bar, whichever is larger
        const int iconTargetH = (_animFrames && _animCount > 0 && _animTargetH > 0) ? _animTargetH : _iconTargetH;
        const int titleLineH = lineHFor(titleScale);
        const int bottomAreaH = (_progEnabled ? (titleLineH + 16 /*filename*/ + 10 /*gap*/ + 4 /*bar*/) : (iconTargetH + _okBottomPad));
        const int maxY = _y + _h - bottomAreaH - 6;

        // Status boxes ("Loading...", "Saving...", ...): no button, icon or
        // progress bar -- just text. Center the text block in the panel both
        // ways, so it sits right whatever the language/text width.
        const bool statusOnly = !_progEnabled && !_icon && !(_animFrames && _animCount > 0) &&
                                !(_okLabel && *_okLabel) && !_cancelIcon &&
                                !(_cancelLabel && *_cancelLabel) && !lines.empty();
        if (statusOnly) {
            float blockH = 0.0f;                      // first baseline -> last baseline
            for (size_t i = 0; i + 1 < lines.size(); ++i) {
                const bool isTitle = (i == 0);
                int lh = lineHFor(isTitle ? titleScale : subtitleScale);
                if (isTitle && _useSubtitleStyle) { lh += _subtitleGapAdjust; if (lh < 8) lh = 8; }
                blockH += (float)lh;
            }
            const float capHalf = 5.5f * titleScale;  // ~half the cap height at this scale
            float by = (float)_y + (float)_h * 0.5f - blockH * 0.5f + capHalf;
            const float cx = (float)_x + (float)_w * 0.5f;
            for (size_t i = 0; i < lines.size(); ++i) {
                const bool isTitle = (i == 0);
                const float scale = isTitle ? titleScale : subtitleScale;
                const float drawScale = scale * _statusFit;
                intraFontSetStyle(font, drawScale, isTitle ? titleColor : subtitleColor, 0, 0.0f, INTRAFONT_ALIGN_CENTER);
                intraFontPrint(font, cx, by, lines[i].c_str());
                int lh = lineHFor(scale);
                if (isTitle && _useSubtitleStyle) { lh += _subtitleGapAdjust; if (lh < 8) lh = 8; }
                by += (float)lh;
            }
            lines.clear();  // drawn; skip the left-aligned layout below
        }

        for (size_t i = 0; i < lines.size(); ++i) {
            const bool isTitle = (i == 0);
            const float scale = isTitle ? titleScale : subtitleScale;
            const unsigned color = isTitle ? titleColor : subtitleColor;
            const float drawScale = (isTitle && titleNl) ? scale * _titleFit : scale;
            intraFontSetStyle(font, drawScale, color, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
            const char* raw = lines[i].c_str();
            const char* text = raw;
            bool hadToken = false;
            if (_inlineToken) {
                size_t tokLen = std::strlen(_inlineToken);
                if (tokLen > 0 && std::strncmp(raw, _inlineToken, tokLen) == 0 && raw[tokLen] == ' ') {
                    text = raw + tokLen + 1;
                    hadToken = true;
                }
            }
            float textX = (float)innerX;
            float textY = (float)y;
            if (hadToken && _tokenFit < 1.0f)
                intraFontSetStyle(font, drawScale * _tokenFit, color, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
            if (hadToken) {
                float iconH = 12.0f * (scale / 0.7f);
                if (iconH < 8.0f) iconH = 8.0f;
                if (_inlineIcon && _inlineIcon->data) {
                    float iconY = (float)y - iconH + (float)(22.0f * scale * 0.75f) - 5.0f;
                    mbDrawTextureScaled(_inlineIcon, textX, iconY, iconH, 0xFFFFFFFF);
                    float iconW = (float)_inlineIcon->width * (iconH / (float)_inlineIcon->height);
                    textX += iconW + 4.0f;
                }
                textY += 5.0f;
            }
            intraFontPrint(font, textX, textY, text);
            if (_underlineComparators && text) {
                // Same trick the Game Categories picker uses: print a plain '<' or
                // '>' and rule a line under it so it reads as the comparator with
                // the bar. Measuring each prefix keeps it aligned at any scale.
                const std::string ln(text);
                for (size_t c = 0; c < ln.size(); ++c) {
                    if (ln[c] != '<' && ln[c] != '>') continue;
                    intraFontSetStyle(font, hadToken ? drawScale * _tokenFit : drawScale, color, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
                    const float x0 = textX + intraFontMeasureText(font, ln.substr(0, c).c_str());
                    const float x1 = textX + intraFontMeasureText(font, ln.substr(0, c + 1).c_str());
                    int uw = (int)(x1 - x0 + 0.5f);
                    if (uw < 1) uw = 1;
                    mbDrawRect((int)(x0 + 0.5f), (int)(textY + 1.0f), uw, 1, color);
                }
            }
            int lineH = lineHFor(scale);
            if (isTitle && _useSubtitleStyle) {
                lineH += _subtitleGapAdjust;
                if (lineH < 8) lineH = 8;
            }
            y += lineH;
            if (y > maxY) break;
        }
    }

    // ---- Progress UI ----
    if (_progEnabled) {
        const int sepW = _w - 6;
        if (sepW > 0) {
            mbDrawHFadeLine(_x + 3, y - 16, sepW, 1, 0xA0, 20, 0x00C0C0C0);
            y += 7;
        }

        const int barH = 12;
        const int barW = innerW;
        const int barX = innerX;
        const float textMaxW = (float)barW;
        if (font) {
            float cx = _x + _w * 0.5f;
            const float titleScale = _textScale * 0.85f;
            const float detailScale = (_useSubtitleStyle && _subtitleScale > 0.0f)
                                      ? _subtitleScale : 0.7f;
            const unsigned detailColor = _useSubtitleStyle ? _subtitleColor : 0xFFBBBBBB;

            auto trimToWidth = [&](const std::string& s, float scale, float maxW)->std::string {
                if (s.empty() || maxW <= 0.0f) return s;
                if (!font) {
                    const float pxPerChar = 12.0f * scale;
                    int maxChars = (pxPerChar > 0.0f) ? (int)(maxW / pxPerChar) : 0;
                    if (maxChars <= 0) return std::string();
                    if ((int)s.size() <= maxChars) return s;
                    if (maxChars <= 3) return s.substr(0, maxChars);
                    return s.substr(0, maxChars - 3) + "...";
                }
                intraFontSetStyle(font, scale, COLOR_TEXT, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
                if (intraFontMeasureText(font, s.c_str()) <= maxW) return s;
                const char* ell = "...";
                const float ellW = intraFontMeasureText(font, ell);
                if (ellW > maxW) return std::string();
                size_t lo = 0, hi = s.size();
                while (lo < hi) {
                    size_t mid = (lo + hi) / 2;
                    std::string cand = s.substr(0, mid) + ell;
                    if (intraFontMeasureText(font, cand.c_str()) <= maxW) lo = mid + 1;
                    else hi = mid;
                }
                size_t fit = (lo == 0) ? 0 : (lo - 1);
                while (fit > 0 && fit < s.size() && (((unsigned char)s[fit]) & 0xC0) == 0x80) --fit;  // whole UTF-8 chars only
                std::string out = s.substr(0, fit);
                out += ell;
                return out;
            };

            // Line 1: app title (headline), if any
            if (!_progTitle.empty()) {
                std::string t = trimToWidth(_progTitle, titleScale, textMaxW);
                float cy = (float)(y + 6);
                intraFontSetStyle(font, titleScale, COLOR_TEXT, 0, 0.0f, INTRAFONT_ALIGN_CENTER);
                intraFontPrint(font, cx, cy, t.c_str());
                y = (int)(cy + (int)(22.0f * titleScale + 0.5f));
            }

            // Line 2: filename (detail), if any
            if (_progDetailVisible && !_progDetail.empty()) {
                std::string d = trimToWidth(_progDetail, detailScale, textMaxW);
                float cy = (float)(y + 2);
                intraFontSetStyle(font, detailScale, detailColor, 0, 0.0f, INTRAFONT_ALIGN_CENTER);
                intraFontPrint(font, cx, cy, d.c_str());
                y = (int)(cy + (int)(22.0f * detailScale + 0.5f));
            } else {
                // keep some breathing room even if no detail
                y += (int)(16.0f * _textScale + 0.5f);
            }
        }

        // progress bar
        int barY = y + 6;

        mbDrawRect(barX, barY, barW, barH, PROG_BAR_BG);

        // Fill
        uint64_t sz = (_progSize == 0) ? 1 : _progSize;
        uint64_t off = _progOffset;
        if (off > sz) off = sz;
        int fillW = (int)((barW * (double)off) / (double)sz + 0.5);
        if (fillW > 0) mbDrawRect(barX, barY, fillW, barH, PROG_BAR_FILL);

        y = barY + barH + 6;
    }


    // ---- Original bottom icon + "OK" (only when not in progress mode) ----
    Texture* iconTex = _icon;
    float iconH = (float)_iconTargetH;
    if (_animFrames && _animCount > 0) {
        unsigned long long now = now_us();
        if (_animNextUs == 0) {
            _animIndex = 0;
            _animNextUs = now + (unsigned long long)_animFrames[_animIndex].delayMs * 1000ULL;
        } else if (now >= _animNextUs) {
            _animIndex = (_animIndex + 1) % _animCount;
            _animNextUs = now + (unsigned long long)_animFrames[_animIndex].delayMs * 1000ULL;
        }
        iconTex = _animFrames[_animIndex].tex;
        if (_animTargetH > 0) iconH = (float)_animTargetH;
    }
    float drawW = 0.0f;

    if (iconTex && iconTex->data && iconTex->height > 0) {
        float scale = iconH / (float)iconTex->height;
        drawW = iconTex->width * scale;
    }

    // Approx text width for short labels like "OK"
    float okScale = (_okScale > 0.0f) ? _okScale : _textScale;
    float fontPx = 24.0f * okScale;
    auto measureTextW = [&](const char* s)->float {
        if (!s || !*s) return 0.0f;
        if (font) {
            intraFontSetStyle(font, okScale, COLOR_TEXT, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
            return intraFontMeasureText(font, s);
        }
        return (float)std::strlen(s) * (fontPx * 0.55f);
    };
    // The default label ("OK", from MessageBox.h or passed literally) is
    // translated here; any other label is drawn as given.
    const char* okLabel = (_okLabel && std::strcmp(_okLabel, "OK") == 0)
                        ? TR("common_ok", "OK") : _okLabel;
    float okTextW = measureTextW(okLabel ? okLabel : TR("common_ok", "OK"));
    float gap = 6.0f;
    float groupGap = 12.0f;

    // Cancel measurements (optional)
    Texture* cancelTex = _cancelIcon;
    float cancelDrawW = 0.0f;
    if (cancelTex && cancelTex->data && cancelTex->height > 0 && iconH > 0.0f) {
        float scale = iconH / (float)cancelTex->height;
        cancelDrawW = cancelTex->width * scale;
    }
    float cancelTextW = measureTextW(_cancelLabel ? _cancelLabel : "");

    const bool showOk = ((_okLabel && *_okLabel) || drawW > 0.0f);
    const bool showCancel = ((_cancelLabel && *_cancelLabel) || cancelDrawW > 0.0f);
    float okGroupW = showOk ? (drawW + (drawW > 0 ? gap : 0) + okTextW) : 0.0f;
    float cancelGroupW = showCancel ? (cancelDrawW + (cancelDrawW > 0 ? gap : 0) + cancelTextW) : 0.0f;

    // Center the whole (ok + cancel) group horizontally
    float totalW = okGroupW + ((showOk && showCancel) ? groupGap : 0.0f) + cancelGroupW;
    int okLeftPad = (_okLeftPad >= 0) ? _okLeftPad : _padX;
    float startX = _okAlignLeft ? (float)(_x + okLeftPad) : (_x + (_w - totalW) * 0.5f);

    // Baseline Y so text vertically centers against the icon
    const int bottomAreaTop = _y + _h - (int)(iconH + _okBottomPad);
    float iy0 = (float)bottomAreaTop;
    float iy1 = iy0 + iconH;
    float textBaseline = iy0 + iconH * 0.5f + fontPx * 0.35f; // nudge factor

    // OK icon + label
    float okStartX = startX;
    if (showOk) {
        if (iconTex && iconTex->data && drawW > 0.0f) {
            sceGuEnable(GU_TEXTURE_2D);
            sceGuTexMode(GU_PSM_8888, 0, 0, GU_FALSE);
            sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
            sceGuTexImage(0, iconTex->stride, iconTex->stride, iconTex->stride, iconTex->data);
            sceGuTexFilter(GU_NEAREST, GU_NEAREST);
            sceGuTexWrap(GU_CLAMP, GU_CLAMP);

            float ix0 = floorf(okStartX + 0.5f);    // whole pixel
            float ix1 = ix0 + drawW;

            struct V { float u, v; unsigned color; float x, y, z; };
            V* v = (V*)sceGuGetMemory(2 * sizeof(V));
            v[0].u = 0.0f;                 v[0].v = 0.0f;
            v[0].x = ix0;                  v[0].y = iy0;  v[0].z = 0.0f; v[0].color = 0xFFFFFFFF;
            v[1].u = (float)iconTex->width  - 0.5f;
            v[1].v = (float)iconTex->height - 0.5f;
            v[1].x = ix1;                  v[1].y = iy1;  v[1].z = 0.0f; v[1].color = 0xFFFFFFFF;

            sceGuDrawArray(GU_SPRITES,
                           GU_TEXTURE_32BITF | GU_VERTEX_32BITF |
                           GU_COLOR_8888    | GU_TRANSFORM_2D,
                           2, nullptr, v);

            sceGuDisable(GU_TEXTURE_2D);

            if (font && okLabel && *okLabel) {
                intraFontSetStyle(font, okScale, _okColor, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
                float okX = ix1 + gap + _okTextOffsetX;
                float okY = textBaseline + _okTextOffsetY;
                intraFontPrint(font, okX, okY, okLabel);
            }
        } else if (font && okLabel && *okLabel) {
            intraFontSetStyle(font, okScale, _okColor, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
            float okX = okStartX + _okTextOffsetX;
            float okY = textBaseline + _okTextOffsetY;
            intraFontPrint(font, okX, okY, okLabel);
        }
    }

    // Cancel icon + label
    if (showCancel) {
        float cancelStartX = okStartX + okGroupW + (showOk ? groupGap : 0.0f);
        if (cancelTex && cancelTex->data && cancelDrawW > 0.0f) {
            sceGuEnable(GU_TEXTURE_2D);
            sceGuTexMode(GU_PSM_8888, 0, 0, GU_FALSE);
            sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
            sceGuTexImage(0, cancelTex->stride, cancelTex->stride, cancelTex->stride, cancelTex->data);
            sceGuTexFilter(GU_NEAREST, GU_NEAREST);
            sceGuTexWrap(GU_CLAMP, GU_CLAMP);

            float ix0 = floorf(cancelStartX + 0.5f);
            float ix1 = ix0 + cancelDrawW;

            struct V { float u, v; unsigned color; float x, y, z; };
            V* v = (V*)sceGuGetMemory(2 * sizeof(V));
            v[0].u = 0.0f;                  v[0].v = 0.0f;
            v[0].x = ix0;                   v[0].y = iy0;  v[0].z = 0.0f; v[0].color = 0xFFFFFFFF;
            v[1].u = (float)cancelTex->width  - 0.5f;
            v[1].v = (float)cancelTex->height - 0.5f;
            v[1].x = ix1;                   v[1].y = iy1;  v[1].z = 0.0f; v[1].color = 0xFFFFFFFF;

            sceGuDrawArray(GU_SPRITES,
                           GU_TEXTURE_32BITF | GU_VERTEX_32BITF |
                           GU_COLOR_8888    | GU_TRANSFORM_2D,
                           2, nullptr, v);

            sceGuDisable(GU_TEXTURE_2D);

            if (font && _cancelLabel && *_cancelLabel) {
                intraFontSetStyle(font, okScale, _okColor, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
                float cx = ix1 + gap + _okTextOffsetX;
                float cy = textBaseline + _okTextOffsetY;
                intraFontPrint(font, cx, cy, _cancelLabel);
            }
        } else if (font && _cancelLabel && *_cancelLabel) {
            intraFontSetStyle(font, okScale, _okColor, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
            float cx = cancelStartX + _okTextOffsetX;
            float cy = textBaseline + _okTextOffsetY;
            intraFontPrint(font, cx, cy, _cancelLabel);
        }
    }
    if (!showOk && showCancel) {
        // If only cancel is shown, keep its label centered when not left-aligned.
        if (!_okAlignLeft && font && _cancelLabel && *_cancelLabel && cancelDrawW <= 0.0f) {
            intraFontSetStyle(font, okScale, _okColor, 0, 0.0f, INTRAFONT_ALIGN_CENTER);
            float cx = _x + _w * 0.5f + _okTextOffsetX;
            float cy = textBaseline + _okTextOffsetY;
            intraFontPrint(font, cx, cy, _cancelLabel);
        }
    }
}

void MessageBox::setAnimation(const MBAnimFrame* frames, size_t count, int targetH) {
    _animFrames = frames;
    _animCount = count;
    _animIndex = 0;
    _animNextUs = 0;
    _animTargetH = targetH;
}

void MessageBox::setOkStyle(float scale, unsigned color) {
    _okScale = scale;
    _okColor = color;
}

void MessageBox::setOkAlignLeft(bool left) {
    _okAlignLeft = left;
}

void MessageBox::setOkPosition(int leftPadPx, int bottomPadPx) {
    _okLeftPad = leftPadPx;
    _okBottomPad = bottomPadPx;
}

void MessageBox::setOkTextOffset(int dx, int dy) {
    _okTextOffsetX = dx;
    _okTextOffsetY = dy;
}

void MessageBox::setSubtitleStyle(float scale, unsigned color) {
    _subtitleScale = scale;
    _subtitleColor = color;
    _useSubtitleStyle = true;
}

void MessageBox::setSubtitleGapAdjust(int px) {
    _subtitleGapAdjust = px;
}

void MessageBox::setInlineIcon(Texture* icon, const char* token) {
    _inlineIcon = icon;
    _inlineToken = token;
}

void MessageBox::setUnderlineComparators(bool on) { _underlineComparators = on; }

void MessageBox::setCancel(Texture* icon, const char* label, unsigned button) {
    _cancelIcon = icon;
    _cancelLabel = label;
    _cancelButton = button;
    _canceled = false;
}

// ---- New: progress API impl ----
void MessageBox::showProgress(const char* fileMessage, uint64_t offset, uint64_t size) {
    _progEnabled = true;
    _progDetail  = (fileMessage ? fileMessage : "");
    _progOffset  = offset;
    _progSize    = (size == 0) ? 1 : size;
}

void MessageBox::updateProgress(uint64_t offset, uint64_t size, const char* fileMessage) {
    _progOffset = offset;
    _progSize   = (size == 0) ? 1 : size;
    if (fileMessage) _progDetail = fileMessage;
}

void MessageBox::setProgressTitle(const char* title) {
    _progTitle = title ? title : "";
    _progEnabled = true; // ensure progress UI shows when we set a title first
}

void MessageBox::setProgressDetailVisible(bool visible) {
    _progDetailVisible = visible;
}

void MessageBox::setMessage(const char* message) {
    _msg = message ? message : "";
}

void MessageBox::hideProgress() {
    _progEnabled = false;
    _progTitle.clear();
    _progDetail.clear();
    _progDetailVisible = true;
    _progOffset = 0;
    _progSize   = 1;
}
