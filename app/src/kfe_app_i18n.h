// kfe_app_i18n.h -- UI translations.
//
// Text is read once at startup from
//     <app folder>/translations/hsu_<code>.txt
// where <code> follows the PSP system language (the same codes Game Categories
// Lite and XMB Item Hider use):
//     ja en fr es de it nl pt ru ko ch1 ch2
//
// File format (UTF-8, optional BOM):
//     # comment
//     key=Translated text
//   - One entry per line. Order does not matter; unknown keys are ignored.
//   - "\n" in the text is a line break, "\\" a backslash, "\|" a literal '|'.
//   - Optional size multiplier for text that would not fit: end the line with
//     "|<number>", e.g.  ty_pick_up_drop=Oppakken/neerzetten|0.9
//     (draws that text at 90% of its normal size; range 0.5 - 1.5).
//   - printf placeholders (%s, %d, %llu, ...) must appear in the same order as
//     in English, or that entry falls back to English (a mismatch would crash).
//
// In code:
//     TR("key", "English text")   -- string literals only; cached per call site
//     trText("key", englishStr)   -- for a non-literal English string
// Any key missing from the file shows the English text given in code.
//
// Do NOT call TR() from a static/global initializer: it would run before the
// translation file is loaded and keep the English text forever.
#pragma once

#include <psputility.h>
#include <cstring>
#include <pspiofilemgr.h>
#include <cstdlib>
#include <map>
#include "kfe_font_chain.h"
#include <string>
#include <vector>

namespace kfei18n {

struct State {
    std::map<std::string, std::string> table;
    std::map<std::string, float> scales;   // key -> size multiplier ("|0.9")
    int generation = 0;
    int langId = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
    std::string code = "en";
};

inline State& state() { static State s; return s; }

inline const char* codeForLang(int id) {
    switch (id) {
        case 0:  return "ja";
        case 1:  return "en";
        case 2:  return "fr";
        case 3:  return "es";
        case 4:  return "de";
        case 5:  return "it";
        case 6:  return "nl";
        case 7:  return "pt";
        case 8:  return "ru";
        case 9:  return "ko";
        case 10: return "ch1";  // Chinese (Traditional)
        case 11: return "ch2";  // Chinese (Simplified)
        default: return "en";
    }
}

// The printf conversions in s, in order ("%s", "%d", "%llu", "%.1f", ...).
// "%%" is a literal percent sign and is left out.
inline void placeholders(const char* s, std::vector<std::string>& out) {
    out.clear();
    if (!s) return;
    for (const char* p = s; *p; ++p) {
        if (*p != '%') continue;
        const char* start = p++;
        if (*p == '%') continue;
        while (*p && !strchr("diouxXeEfFgGaAcspn", *p)) ++p;
        if (!*p) break;
        out.emplace_back(start, (size_t)(p - start + 1));
    }
}

inline bool placeholdersMatch(const char* a, const char* b) {
    std::vector<std::string> pa, pb;
    placeholders(a, pa);
    placeholders(b, pb);
    return pa == pb;
}

inline std::string unescape(const std::string& v) {
    std::string out;
    out.reserve(v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] == '\\' && i + 1 < v.size()) {
            const char n = v[i + 1];
            if (n == 'n') { out.push_back('\n'); ++i; continue; }
            if (n == '\\') { out.push_back('\\'); ++i; continue; }
            if (n == '|') { out.push_back('|'); ++i; continue; }
        }
        out.push_back(v[i]);
    }
    return out;
}

inline bool readWholeFile(const std::string& path, std::string& out) {
    out.clear();
    SceUID fd = sceIoOpen(path.c_str(), PSP_O_RDONLY, 0);
    if (fd < 0) return false;
    char buf[4096];
    for (;;) {
        int rd = sceIoRead(fd, buf, sizeof(buf));
        if (rd <= 0) break;
        out.append(buf, (size_t)rd);
        if (out.size() > 512 * 1024) break;  // sanity cap
    }
    sceIoClose(fd);
    return true;
}

// Splits a trailing unescaped "|<number>" off raw (before unescape). Returns
// the multiplier, or 1 when there is none.
inline float splitScale(std::string& raw) {
    const size_t bar = raw.rfind('|');
    if (bar == std::string::npos) return 1.0f;
    size_t bs = 0;
    for (size_t i = bar; i > 0 && raw[i - 1] == '\\'; --i) ++bs;
    if (bs & 1) return 1.0f;  // "\|" is a literal bar
    std::string num = raw.substr(bar + 1);
    while (!num.empty() && (num.back() == ' ' || num.back() == '\t')) num.pop_back();
    size_t a = 0;
    while (a < num.size() && (num[a] == ' ' || num[a] == '\t')) ++a;
    num = num.substr(a);
    if (num.empty()) return 1.0f;
    int dots = 0;
    for (char c : num) {
        if (c == '.') { if (++dots > 1) return 1.0f; }
        else if (c < '0' || c > '9') return 1.0f;
    }
    float m = (float)atof(num.c_str());
    if (m < 0.5f) m = 0.5f;
    if (m > 1.5f) m = 1.5f;
    raw.erase(bar);
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t')) raw.pop_back();
    return m;
}

inline void parse(const std::string& txt, std::map<std::string, std::string>& table,
                  std::map<std::string, float>& scales) {
    size_t pos = 0;
    if (txt.size() >= 3 && (unsigned char)txt[0] == 0xEF &&
        (unsigned char)txt[1] == 0xBB && (unsigned char)txt[2] == 0xBF) pos = 3;
    while (pos < txt.size()) {
        size_t eol = txt.find('\n', pos);
        if (eol == std::string::npos) eol = txt.size();
        std::string line = txt.substr(pos, eol - pos);
        pos = eol + 1;
        while (!line.empty() && (line.back() == '\r')) line.pop_back();

        size_t k0 = 0;
        while (k0 < line.size() && (line[k0] == ' ' || line[k0] == '\t')) ++k0;
        if (k0 >= line.size() || line[k0] == '#') continue;
        size_t eq = line.find('=', k0);
        if (eq == std::string::npos) continue;
        size_t k1 = eq;
        while (k1 > k0 && (line[k1 - 1] == ' ' || line[k1 - 1] == '\t')) --k1;
        if (k1 == k0) continue;
        std::string key = line.substr(k0, k1 - k0);
        std::string raw = line.substr(eq + 1);
        const float m = splitScale(raw);
        std::string val = unescape(raw);
        if (val.empty()) continue;  // blank entry: keep English
        table[key] = val;
        if (m != 1.0f) scales[key] = m; else scales.erase(key);
    }
}

// Load the file for the current system language. baseDir ends with '/'.
inline void load(const std::string& baseDir) {
    State& s = state();
    int lang = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
    if (sceUtilityGetSystemParamInt(PSP_SYSTEMPARAM_ID_INT_LANGUAGE, &lang) < 0)
        lang = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
    s.langId = lang;
    s.code = codeForLang(lang);
    s.table.clear();
    s.scales.clear();

    std::string txt;
    const std::string path = baseDir + "translations/hsu_" + s.code + ".txt";
    if (readWholeFile(path, txt)) parse(txt, s.table, s.scales);

    // Size multipliers follow the translated string itself (by pointer).
    std::vector<std::pair<const char*, float> >& reg = kfeTextScaleRegistry();
    reg.clear();
    for (const auto& kv : s.scales) {
        auto it = s.table.find(kv.first);
        if (it != s.table.end()) reg.push_back(std::make_pair(it->second.c_str(), kv.second));
    }
    ++s.generation;
}

inline int generation() { return state().generation; }
inline int languageId() { return state().langId; }
inline const char* languageCode() { return state().code.c_str(); }
// Size multiplier of a string returned by TR()/trText() (1 when none).
inline float textScale(const char* s) { return kfeTextScaleFor(s); }

// Returned pointer stays valid for the life of the app (the table is only
// rebuilt by load(), which runs once at startup).
inline const char* lookup(const char* key, const char* english) {
    State& s = state();
    if (s.table.empty() || !key) return english;
    auto it = s.table.find(key);
    if (it == s.table.end()) return english;
    if (!placeholdersMatch(english, it->second.c_str())) return english;
    return it->second.c_str();
}

}  // namespace kfei18n

inline const char* trText(const char* key, const char* english) {
    return kfei18n::lookup(key, english);
}

// Cached per call site: one map lookup per language load, not per frame.
#define TR(key, english) ([]() -> const char* {                                  \
        static const char* tr_s_ = nullptr;                                       \
        static int tr_g_ = -1;                                                    \
        const int tr_now_ = ::kfei18n::generation();                             \
        if (tr_g_ != tr_now_) { tr_s_ = ::kfei18n::lookup((key), (english)); tr_g_ = tr_now_; } \
        return tr_s_;                                                             \
    }())
