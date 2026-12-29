struct HomeAnimEntry {
    std::string dir;
    std::string creditFile;
};
static std::vector<HomeAnimEntry> gHomeAnimEntries;
static int gHomeAnimIndex = -1;
static std::vector<MBAnimFrame> gHomeAnimFrames;  // Preloaded frames (PSP mode)
static size_t gHomeAnimFrameIndex = 0;
static unsigned long long gHomeAnimNextUs = 0;
static unsigned long long gHomeAnimMinDelayUs = 0;

// Streaming mode for Vita (to save memory) - stores paths/delays, loads one frame at a time
struct StreamFrameInfo { std::string path; uint32_t delayMs; };
static std::vector<StreamFrameInfo> gHomeAnimStreamInfo;  // Frame paths/delays for streaming/chunked
static Texture* gHomeAnimStreamTex = nullptr;             // Current streamed texture
static bool gHomeAnimStreaming = false;                   // True if using streaming mode (Vita)
static bool gHomeAnimChunked = false;                     // PSP: chunked preload mode
static int gHomeAnimChunkCur = -1;
static int gHomeAnimChunkNext = -1;
static int gHomeAnimChunkNextPos = -1;

// Legacy variables (kept for compatibility with unused helper functions)
static int gHomeAnimDeferFrames = 0;
static unsigned long long gHomeAnimRetryAtUs = 0;
static bool gHomeAnimPaused = false;
static int gHomeAnimLastGoodIndex = -1;

static const int CHECKBOX_PX      = 11;

// Reserve ~4–5 chars for sizes (e.g., "123M") so it clears the left tag.
static const int SIZE_FIELD_RIGHT_X = 72;               // <--- moved right

// Push checkbox to the right of the size field (add a little gap)
static const int CHECKBOX_X       = SIZE_FIELD_RIGHT_X + 10; // ~136px   <--- moved right
static const int CHECKBOX_Y_NUDGE = -6;

// Start filename a bit after the checkbox
static const int NAME_TEXT_X      = CHECKBOX_X + 14;     // ~154px     <--- new

// --- one-shot guard to avoid re-enforcing category naming more than once per root
static std::unordered_set<std::string> s_catNamingEnforced;

// NEW: run-once guard so we don't re-enforce on every return to the category list
static std::unordered_set<std::string> gclSchemeApplied; // keys like "ms0:/" or "ef0:/"

static std::string oppositeRootOf(const std::string& dev){
    if (strncasecmp(dev.c_str(), "ms0:/", 5) == 0) return "ef0:/";
    if (strncasecmp(dev.c_str(), "ef0:/", 5) == 0) return "ms0:/";
    return "";
}

// PSP exit callback APIs (psploadexec.h) — add explicit prototypes to avoid toolchain/header quirks.
#include <psploadexec.h>
#include <systemctrl.h>
#ifdef __cplusplus
extern "C" {
#endif
void sceKernelExitGame(void);
int sceKernelRegisterExitCallback(int cbid);
#ifdef __cplusplus
}
#endif

// ===== Exit callback (HOME menu) =====
static int ExitCallback(int, int, void*) { sceKernelExitGame(); return 0; }
static int CallbackThread(SceSize, void*) {
    int cb = sceKernelCreateCallback("ExitCallback", ExitCallback, nullptr);
    sceKernelRegisterExitCallback(cb);
    sceKernelSleepThreadCB();
    return 0;
}
static void SetupCallbacks() {
    int th = sceKernelCreateThread("CallbackThread", CallbackThread, 0x11, 0x1000, 0, nullptr);
    if (th >= 0) sceKernelStartThread(th, 0, nullptr);
}

static bool isAdrenaline() {
    // Adrenaline/TN report 0x00001000; treat that as Vita PSPemu.
    return sctrlHENGetVersion() == 0x00001000;
}

static bool gMsLedSuppressed = false;
static void setMsLedSuppressed(bool off) {
    if (isAdrenaline()) return; // no PSP LEDs on Vita PSPemu
    if (gMsLedSuppressed == off) return;
    if (off) {
        pspLedSuppressStart();
    } else {
        pspLedSuppressStop();
    }
    gMsLedSuppressed = off;
}
static void updateMsLedForHomeAnim() {
    setMsLedSuppressed(gHomeAnimStreaming);
}

static constexpr bool kfeLoggingEnabled = false;
static SceUID gLogFd = -1;
static std::string gLogBaseDir;
static inline void trimTrailingSpaces(char* s);
static void logInit() {
    if (!kfeLoggingEnabled) return;
    if (gLogFd >= 0) return;
    if (!gLogBaseDir.empty()) {
        std::string p = gLogBaseDir + "KFE_move.log";
        gLogFd = sceIoOpen(p.c_str(), PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0666);
    }
    if (gLogFd < 0) gLogFd = sceIoOpen("ms0:/KFE_move.log", PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0666);
    if (gLogFd < 0) gLogFd = sceIoOpen("ef0:/KFE_move.log", PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0666);
}
static void logWrite(const char* s) { if (kfeLoggingEnabled && gLogFd >= 0) sceIoWrite(gLogFd, s, (int)strlen(s)); }
static void logf(const char* fmt, ...) {
    if (!kfeLoggingEnabled) return;
    char buf[512];
    va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    logWrite(buf); logWrite("\r\n");
}
static void logClose(){ if (kfeLoggingEnabled && gLogFd >= 0) { sceIoClose(gLogFd); gLogFd = -1; } }

// Fallback to user-mode dir I/O if kernel bridge fails on some CFWs (LME).
static std::unordered_set<SceUID> gUserDirHandles;
static SceUID kfeIoOpenDir(const char* path) {
    SceUID d = pspIoOpenDir(path);
    if (d >= 0) return d;
    SceUID ud = sceIoDopen(path);
    if (ud >= 0) gUserDirHandles.insert(ud);
    return ud;
}
static int kfeIoReadDir(SceUID dir, SceIoDirent* ent) {
    if (gUserDirHandles.find(dir) != gUserDirHandles.end())
        return sceIoDread(dir, ent);
    return pspIoReadDir(dir, ent);
}
static int kfeIoCloseDir(SceUID dir) {
    if (gUserDirHandles.erase(dir))
        return sceIoDclose(dir);
    return pspIoCloseDir(dir);
}

// Debug: log a short directory listing when a scan comes back empty.
static void logDirSample(const std::string& path, int maxEntries = 20) {
    SceUID d = kfeIoOpenDir(path.c_str());
    if (d < 0) { logf("scanlog: open %s failed %d", path.c_str(), d); return; }
    logf("scanlog: listing %s", path.c_str());
    SceIoDirent ent; memset(&ent, 0, sizeof(ent));
    int count = 0;
    while (kfeIoReadDir(d, &ent) > 0 && count < maxEntries) {
        trimTrailingSpaces(ent.d_name);
        const int len = (int)strlen(ent.d_name);
        logf("  [%d] mode=0x%X len=%d name='%s'", count,
             (unsigned)ent.d_stat.st_mode, len, ent.d_name);
        memset(&ent, 0, sizeof(ent));
        ++count;
    }
    if (count == 0) logf("  (no entries)");
    kfeIoCloseDir(d);
}

static void logEmptyScanOnce(const std::string& root) {
    static std::unordered_set<std::string> seen;
    if (!seen.insert(root).second) return;
    logInit();
    logf("scanlog: empty scan for %s", root.c_str());
    logDirSample(root + "PSP/GAME/");
    logDirSample(root + "ISO/");
    logClose();
}


// --- path/device helpers ---
static inline bool sameDevice(const std::string& a, const std::string& b) {
    if (a.size() < 4 || b.size() < 4) return false;
    return strncasecmp(a.c_str(), b.c_str(), 4) == 0;   // "ms0:" vs "ef0:"
}
static inline std::string parentOf(const std::string& p) { return dirnameOf(p); }

// --- stat/exists ---
static inline bool pathExists(const std::string& p, SceIoStat* out=nullptr) {
    SceIoStat st{}; int rc = sceIoGetstat(p.c_str(), &st);
    if (rc >= 0 && out) *out = st;
    return rc >= 0;
}
static inline bool isDirMode(const SceIoStat& st){ return (st.st_mode & FIO_S_IFDIR) != 0; }

// --- mkdir (no error if already exists) ---
static bool ensureDir(const std::string& dirNoSlash) {
    if (dirExists(dirNoSlash)) return true;
    int rc = sceIoMkdir(dirNoSlash.c_str(), 0777);
    return (rc >= 0) || dirExists(dirNoSlash);
}
static bool ensureDirRecursive(const std::string& fullDir) {
    if (dirExists(fullDir)) return true;
    std::string cur; cur.reserve(fullDir.size());
    for (size_t i = 0; i < fullDir.size(); ++i) {
        char c = fullDir[i]; cur.push_back(c);
        if (c == '/' || i + 1 == fullDir.size()) {
            if (cur.size() >= 3 && cur[cur.size()-1] == '/') {
                // skip roots like "ms0:/"
                if (cur.size() <= 4) continue;
            }
            if (!dirExists(cur)) {
                if (!ensureDir(cur)) return false;
            }
        }
    }
    return true;
}

// --- dir empty? ---
static bool __attribute__((unused)) isDirEmpty(const std::string& dir) {
    SceUID d = kfeIoOpenDir(dir.c_str());
    if (d < 0) return true;
    bool empty = true;
    SceIoDirent ent; memset(&ent, 0, sizeof(ent));
    while (kfeIoReadDir(d, &ent) > 0) {
        if (strcmp(ent.d_name, ".") && strcmp(ent.d_name, "..")) { empty = false; break; }
        memset(&ent, 0, sizeof(ent));
    }
    kfeIoCloseDir(d);
    return empty;
}

// --- remove recursively (you already have a version; keep one) ---
static bool removeDirRecursive(const std::string& dir) {
    SceUID d = kfeIoOpenDir(dir.c_str());
    if (d < 0) return sceIoRmdir(dir.c_str()) >= 0;
    SceIoDirent ent; memset(&ent, 0, sizeof(ent));
    while (kfeIoReadDir(d, &ent) > 0) {
        if (!strcmp(ent.d_name, ".") || !strcmp(ent.d_name, "..")) { memset(&ent,0,sizeof(ent)); continue; }
        std::string child = joinDirFile(dir, ent.d_name);
        if (FIO_S_ISDIR(ent.d_stat.st_mode)) removeDirRecursive(child);
        else sceIoRemove(child.c_str());
        memset(&ent, 0, sizeof(ent));
        sceKernelDelayThread(0);
    }
    kfeIoCloseDir(d);
    return sceIoRmdir(dir.c_str()) >= 0;
}

// --- fast per-file rename based folder move (same device, no data copy) ---
static bool fastMoveDirByRenames(const std::string& srcDir, const std::string& dstDir) {
    logf("fastMoveDirByRenames: %s -> %s", srcDir.c_str(), dstDir.c_str());
    if (!ensureDirRecursive(dstDir)) { logf("  ensureDirRecursive(dst) FAILED"); return false; }

    SceUID d = kfeIoOpenDir(srcDir.c_str());
    if (d < 0) { logf("  open src failed %d", d); return false; }

    bool ok = true;
    SceIoDirent ent; memset(&ent, 0, sizeof(ent));
    while (ok && kfeIoReadDir(d, &ent) > 0) {
        if (!strcmp(ent.d_name, ".") || !strcmp(ent.d_name, "..")) { memset(&ent,0,sizeof(ent)); continue; }
        std::string s = joinDirFile(srcDir, ent.d_name);
        std::string t = joinDirFile(dstDir, ent.d_name);

        if (FIO_S_ISDIR(ent.d_stat.st_mode)) {
            // move subtree first
            ok = fastMoveDirByRenames(s, t);
            if (ok) sceIoRmdir(s.c_str());
        } else {
            // if target file exists, remove it (replace semantics)
            if (pathExists(t)) sceIoRemove(t.c_str());
            int rr = sceIoRename(s.c_str(), t.c_str());
            if (rr < 0) {
                // rename refused (some drivers); fall back to real copy for this file
                logf("  rename file -> %d; falling back to copy", rr);
                SceUID in = sceIoOpen(s.c_str(), PSP_O_RDONLY, 0);
                SceUID out = sceIoOpen(t.c_str(), PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0666);
                if (in < 0 || out < 0) { if (in >= 0) sceIoClose(in); if (out >= 0) sceIoClose(out); ok = false; }
                else {
                    const int BUF = 128 * 1024; std::vector<uint8_t> buf(BUF);
                    ok = true;
                    while (ok) {
                        int r = sceIoRead(in, buf.data(), BUF);
                        if (r < 0) { ok = false; break; }
                        if (r == 0) break;
                        int off = 0;
                        while (off < r) {
                            int w = sceIoWrite(out, buf.data() + off, r - off);
                            if (w <= 0) { ok = false; break; }
                            off += w;
                        }
                        sceKernelDelayThread(0);
                    }
                    sceIoClose(in); sceIoClose(out);
                    if (ok) sceIoRemove(s.c_str());
                }
            }
        }
        memset(&ent, 0, sizeof(ent));
        sceKernelDelayThread(0);
    }
    kfeIoCloseDir(d);
    logf("fastMoveDirByRenames: %s", ok ? "OK" : "FAIL");
    return ok;
}

// --- size calculators (for preflight) ---
static bool sumDirBytes(const std::string& dir, uint64_t& out) {
    logf("sumDirBytes: enter %s (start=%llu)", dir.c_str(), (unsigned long long)out);
    SceUID d = kfeIoOpenDir(dir.c_str()); if (d < 0) return false;
    SceIoDirent ent; memset(&ent, 0, sizeof(ent));
    while (kfeIoReadDir(d, &ent) > 0) {
        if (!strcmp(ent.d_name,".") || !strcmp(ent.d_name,"..")) { memset(&ent,0,sizeof(ent)); continue; }
        std::string p = joinDirFile(dir, ent.d_name);
        if (FIO_S_ISDIR(ent.d_stat.st_mode)) { if (!sumDirBytes(p, out)) { kfeIoCloseDir(d); return false; } }
        else out += (uint64_t)ent.d_stat.st_size;
        memset(&ent, 0, sizeof(ent));
    }
    kfeIoCloseDir(d);
    logf("sumDirBytes: leave %s (now=%llu)", dir.c_str(), (unsigned long long)out);
    return true;
}

// add near the other helpers
static void __attribute__((unused)) hexdump(const void* p, size_t n) {
    if (!p || n == 0) return;
    const uint8_t* b = (const uint8_t*)p;
    char line[96];
    for (size_t i = 0; i < n; i += 16) {
        int off = snprintf(line, sizeof(line), "%04X:", (unsigned)i);
        for (size_t j = 0; j < 16 && i + j < n; ++j) {
            off += snprintf(line + off, sizeof(line) - off, " %02X", b[i + j]);
        }
        logWrite(line);
        logWrite("\r\n");
    }
}



static const char* canonicalDev(const char* devPath) {
    static char dev[5] = {0};
    if (!devPath) return nullptr;
    // Expect "ms0:/", "ms0:", "ef0:/", or "ef0:"
    if (strlen(devPath) >= 4 && devPath[3] == ':') {
        memcpy(dev, devPath, 4);
        dev[4] = '\0';
        return dev;           // e.g., "ms0:" or "ef0:"
    }
    return nullptr;
}

// ===== CMFileManager-style free space probe (only) =====
typedef struct {
    unsigned long maxClusters;
    unsigned long freeClusters;
    int           unk1;
    unsigned int  sectorSize;
    u64           sectorCount;
} CMF_SystemDevCtl;

typedef struct {
    CMF_SystemDevCtl* devCtl;
} CMF_SystemDevCommand;

// Returns true on success; out = free bytes. Uses dev "ms0:" / "ef0:" (with or without slash OK).
static bool getFreeBytesCMF(const char* devMaybeSlash, uint64_t& outFree) {
    outFree = 0;
    if (!devMaybeSlash || std::strlen(devMaybeSlash) < 4) return false;

    char dev4[5];
    std::memcpy(dev4, devMaybeSlash, 4); // "ms0:" / "ef0:"
    dev4[4] = '\0';

    CMF_SystemDevCtl devctl{};
    CMF_SystemDevCommand cmd{ &devctl };

    int rc = pspIoDevctl(dev4, 0x02425818, &cmd, sizeof(cmd), nullptr, 0);
    if (rc < 0 || devctl.sectorSize == 0) return false;

    outFree = (u64)devctl.freeClusters * devctl.sectorCount * devctl.sectorSize;
    return true;
}

// Returns total capacity bytes for a device (ms0:/ or ef0:/).
static bool getTotalBytesCMF(const char* devMaybeSlash, uint64_t& outTotal) {
    outTotal = 0;
    if (!devMaybeSlash || std::strlen(devMaybeSlash) < 4) return false;

    char dev4[5];
    std::memcpy(dev4, devMaybeSlash, 4); // "ms0:" / "ef0:"
    dev4[4] = '\0';

    CMF_SystemDevCtl devctl{};
    CMF_SystemDevCommand cmd{ &devctl };

    int rc = pspIoDevctl(dev4, 0x02425818, &cmd, sizeof(cmd), nullptr, 0);
    if (rc < 0 || devctl.sectorSize == 0) return false;

    outTotal = (u64)devctl.maxClusters * devctl.sectorCount * devctl.sectorSize;
    return true;
}

// ===== Free-space background probe cache (non-blocking) =====
struct FreeSpaceCache {
    // cached bytes + success flags
    volatile uint64_t ms0Free = 0;
    volatile uint64_t ef0Free = 0;
    volatile int ms0Ok = 0;
    volatile int ef0Ok = 0;
    volatile int paused    = 0;  // 1 = pause worker
    volatile int pausedAck = 0;  // worker says "I am paused"

    // age bookkeeping (microseconds since boot)
    volatile unsigned long long lastUS = 0;

    // thread plumbing
    SceUID threadId = -1;
    SceUID semId    = -1;
    volatile int pending = 0;
    volatile int running = 0;

    // which devices are present (updated by detectRoots)
    volatile int hasMs0 = 0;
    volatile int hasEf0 = 0;
};

static FreeSpaceCache gFSC;

static inline unsigned long long nowUS() {
    return (unsigned long long)sceKernelGetSystemTimeWide();
}

// Non-blocking getter (returns whatever we have, ok==0 means "unknown")
static bool FreeSpaceGet(const char* dev4, uint64_t& outBytes, bool& ok, unsigned long long* outAgeUS = nullptr) {
    if (!dev4) { ok = false; outBytes = 0; return false; }
    if (!strncasecmp(dev4, "ms0:", 4)) {
        outBytes = gFSC.ms0Free; ok = (gFSC.ms0Ok != 0);
    } else if (!strncasecmp(dev4, "ef0:", 4)) {
        outBytes = gFSC.ef0Free; ok = (gFSC.ef0Ok != 0);
    } else {
        ok = false; outBytes = 0; return false;
    }
    if (outAgeUS) *outAgeUS = (gFSC.lastUS ? (nowUS() - gFSC.lastUS) : ~0ull);
    return true;
}

// Signal the worker to refresh ASAP (returns immediately)
static void FreeSpaceRequestRefresh() {
    gFSC.pending = 1;
    if (gFSC.semId >= 0) sceKernelSignalSema(gFSC.semId, 1);
}

// Update which devices exist (call from detectRoots)
static void FreeSpaceSetPresence(bool hasMs, bool hasEf) {
    gFSC.hasMs0 = hasMs ? 1 : 0;
    gFSC.hasEf0 = hasEf ? 1 : 0;
    // also nudge a refresh when availability changes
    FreeSpaceRequestRefresh();
}

static int FreeSpaceThread(SceSize, void*) {
    gFSC.running = 1;
    while (gFSC.running) {
        // Fast path: if paused, just yield until unpaused
        if (gFSC.paused) {
            gFSC.pausedAck = 1;
            sceKernelDelayThread(10000); // 10ms nap
            continue;
        } else {
            gFSC.pausedAck = 0;
        }

        // Wait until asked (no periodic wakeups).
        if (!gFSC.pending && !gFSC.paused) {
            if (gFSC.semId >= 0) {
                sceKernelWaitSema(gFSC.semId, 1, nullptr);
            } else {
                while (!gFSC.pending && !gFSC.paused) {
                    sceKernelDelayThread(10000); // 10ms
                }
            }
        }
        if (gFSC.paused) { gFSC.pausedAck = 1; continue; }
        if (!gFSC.pending) continue;

        gFSC.pending = 0;

        uint64_t ms0B = 0, ef0B = 0;
        int msOk = 0, efOk = 0;

        // Probe ms0, but bail out immediately if paused
        if (!gFSC.paused && gFSC.hasMs0) {
            uint64_t v = 0;
            if (getFreeBytesCMF("ms0:", v)) { ms0B = v; msOk = 1; }
        }
        if (gFSC.paused) { gFSC.pausedAck = 1; continue; }

        // Probe ef0, ditto
        if (!gFSC.paused && gFSC.hasEf0) {
            uint64_t v = 0;
            if (getFreeBytesCMF("ef0:", v)) { ef0B = v; efOk = 1; }
        }
        if (gFSC.paused) { gFSC.pausedAck = 1; continue; }

        gFSC.ms0Free = ms0B; gFSC.ms0Ok = msOk;
        gFSC.ef0Free = ef0B; gFSC.ef0Ok = efOk;
        gFSC.lastUS  = nowUS();
    }
    return 0;
}


static void FreeSpaceInit() {
    if (gFSC.threadId >= 0) return;
    gFSC.semId = sceKernelCreateSema("FSC_Sema", 0, 0, 1, nullptr);
    gFSC.threadId = sceKernelCreateThread("FSC_Worker", FreeSpaceThread, 0x18 /* fairly low prio */, 0x1000, 0, nullptr);
    if (gFSC.threadId >= 0) sceKernelStartThread(gFSC.threadId, 0, nullptr);
    // request an immediate first probe
    FreeSpaceRequestRefresh();
}


// Start (or reconfigure) the worker to probe exactly one device.
// Only used on PSP Go running from ms0:, after the user picks a destination device.
static void FreeSpaceProbeOppositeOf(const char* pickedDev4) {
    if (!pickedDev4) return;
    const bool pickedIsMs = (strncasecmp(pickedDev4, "ms0:", 4) == 0);
    const char* opp = pickedIsMs ? "ef0:" : "ms0:";

    // Lazily init the worker the first time we need it.
    FreeSpaceInit();

    // Configure presence so the worker only probes the opposite side.
    const bool hasMs = (strncasecmp(opp, "ms0:", 4) == 0);
    const bool hasEf = (strncasecmp(opp, "ef0:", 4) == 0);
    FreeSpaceSetPresence(hasMs, hasEf);   // sets hasMs0/hasEf0 bits accordingly

    // Kick it.
    FreeSpaceRequestRefresh();
}

static void FreeSpacePauseNow() {
    gFSC.paused = 1;
    // Best-effort wait (~10ms) for the worker to acknowledge
    for (int i = 0; i < 10; ++i) {
        if (gFSC.pausedAck) break;
        sceKernelDelayThread(1000); // 1ms
    }
}

static void FreeSpaceResume() {
    gFSC.paused = 0;
    gFSC.pausedAck = 0;
    // Optional: nudge the worker so it resumes quickly
    if (gFSC.semId >= 0) sceKernelSignalSema(gFSC.semId, 1);
}



#ifndef PSP_UTILITY_OSK_RESULT_OK
#define PSP_UTILITY_OSK_RESULT_OK PSP_UTILITY_OSK_RESULT_CHANGED
#endif

// ---- forward decls from iso_titles_extras.cpp (titles/icons) ----
bool readJsoTitle(const std::string& path, std::string& outTitle);
bool readDaxTitle(const std::string& path, std::string& outTitle);
bool readJsoIconPNG(const std::string& path, std::vector<uint8_t>& outPng);
bool readDaxIconPNG(const std::string& path, std::vector<uint8_t>& outPng);

// ---------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------
static const char* kCatSettingsLabel = "Game Categories Settings";

static const char* rootDisplayName(const char* r) {
    if (!r) return "";
    // Display text only: the sentinel row names (r) stay English for the logic.
    if (!strcmp(r, "__USB_MODE__"))     return TR("ty_usb_mode", "USB Mode");
    if (!strcmp(r, "__GCL_TOGGLE__"))   return TR("ty_game_categories_colon", "Game Categories:");
    if (!strcmp(r, "__GCL_SETTINGS__")) return TR("ty_game_categories_settings", "Game Categories Settings");
    if (!strcmp(r, "ms0:/"))            return TR("ty_root_ms0", "ms0:/ (Memory Stick)");
    if (!strcmp(r, "ef0:/"))            return TR("ty_root_ef0", "ef0:/ (System Storage)");
    return r;
}


static bool startsWithCAT(const char* name) {
    return name && name[0]=='C' && name[1]=='A' && name[2]=='T' && name[3]=='_';
}
static char toLowerC(char c){ return (c>='A'&&c<='Z')? (c-'A'+'a') : c; }
static bool endsWithNoCase(const std::string& s, const char* ext){
    size_t n = s.size(), m = strlen(ext);
    if (m>n) return false;
    for (size_t i=0;i<m;i++){ if (toLowerC(s[n-m+i]) != toLowerC(ext[i])) return false; }
    return true;
}
static bool isIsoLike(const std::string& n){
    return endsWithNoCase(n, ".iso") || endsWithNoCase(n, ".cso") ||
           endsWithNoCase(n, ".zso") || endsWithNoCase(n, ".dax") ||
           endsWithNoCase(n, ".jso");
}
static void sanitizeTitleInPlace(std::string& s) {
    if (s.empty()) return;
    std::string out; out.reserve(s.size() + 4);
    bool justWrotePipe = false;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '\r' || c == '\n') {
            if (!justWrotePipe) { out.append(" | "); justWrotePipe = true; }
            while (i + 1 < s.size() && (s[i + 1] == '\r' || s[i + 1] == '\n')) ++i;
        } else {
            out.push_back(c);
            justWrotePipe = false;
        }
    }
    s.swap(out);
}

// FAT-safe filename sanitizer
static std::string sanitizeFilename(const std::string& in) {
    std::string out; out.reserve(in.size());
    for (unsigned char c : in) {
        if (c < 0x20) continue;
        switch (c) {
            case '\"': case '<': case '>': case ':':
            case '/': case '\\': case '|': case '?': case '*':
                out.push_back('_'); break;
            default: out.push_back((char)c); break;
        }
    }
    while (!out.empty() && (out.back()==' ' || out.back()=='.')) out.pop_back();
    size_t i=0; while (i<out.size() && out[i]==' ') i++;
    if (i>0) out.erase(0,i);
    if (out.empty()) out = "_";
    return out;
}

// Some firmwares pad dirent names with trailing spaces; trim so path lookups work.
static inline void trimTrailingSpaces(char* s) {
    if (!s) return;
    size_t n = strlen(s);
    while (n > 0 && s[n - 1] == ' ') { s[--n] = '\0'; }
}

static bool isJunkHidden(const char* n) {
    if (!n || !*n) return false;
    if (n[0] == '.') {
        if (n[1] == '_') return true;
        if (!strcasecmp(n, ".ds_store")) return true;
        if (!strcasecmp(n, ".trashes")) return true;
        if (!strcasecmp(n, ".spotlight-v100")) return true;
        if (!strcasecmp(n, ".fseventsd")) return true;
    }
    if (!strncasecmp(n, "__macosx", 8)) return true;
    if (!strcasecmp(n, "thumbs.db")) return true;
    if (!strcasecmp(n, "desktop.ini")) return true;
    return false;
}

// case-insensitive PBP finder (EBOOT/PARAM/PBOOT) for presence checks only
static std::string findEbootCaseInsensitive(const std::string& dirMaybeSlash){
    std::string dpath = dirMaybeSlash;
    if (!dpath.empty() && dpath[dpath.size()-1]=='/') dpath.erase(dpath.size()-1);
    SceUID d = kfeIoOpenDir(dpath.c_str());
    if (d < 0) return {};
    SceIoDirent ent; memset(&ent, 0, sizeof(ent));
    std::string eboot, pboot, param;
    while (kfeIoReadDir(d, &ent) > 0) {
        trimTrailingSpaces(ent.d_name);
        if (!FIO_S_ISDIR(ent.d_stat.st_mode)) {
            if (eboot.empty() && strcasecmp(ent.d_name, "EBOOT.PBP") == 0)
                eboot = joinDirFile(dpath, ent.d_name);
            else if (pboot.empty() && strcasecmp(ent.d_name, "PBOOT.PBP") == 0)
                pboot = joinDirFile(dpath, ent.d_name);
            else if (param.empty() && strcasecmp(ent.d_name, "PARAM.PBP") == 0)
                param = joinDirFile(dpath, ent.d_name);
        }
        memset(&ent, 0, sizeof(ent));
    }
    kfeIoCloseDir(d);
    if (!eboot.empty()) return eboot;
    if (!pboot.empty()) return pboot;
    return param;
}

// Legacy-style date string
static std::string buildLegacySortKey(const ScePspDateTime& dt){
    unsigned y  = (dt.year  < 0) ? 0u : (dt.year  > 9999 ? 9999u : (unsigned)dt.year);
    unsigned mo = (dt.month < 0) ? 0u : ((unsigned)dt.month % 100u);
    unsigned d  = (dt.day   < 0) ? 0u : ((unsigned)dt.day   % 100u);
    unsigned h  = (dt.hour  < 0) ? 0u : ((unsigned)dt.hour  % 100u);
    unsigned mi = (dt.minute< 0) ? 0u : ((unsigned)dt.minute% 100u);
    unsigned s  = (dt.second< 0) ? 0u : ((unsigned)dt.second% 100u);
    unsigned us = (dt.microsecond < 0) ? 0u :
                  (dt.microsecond > 999999 ? 999999u : (unsigned)dt.microsecond);
    char buf[32];
    snprintf(buf, sizeof(buf), "%04u%02u%02u%02u%02u%02u%06u", y,mo,d,h,mi,s,us);
    return std::string(buf);
}
static void fmtDT(const ScePspDateTime& dt, char* out, size_t n){
    unsigned y  = (dt.year  < 0) ? 0u : (dt.year  > 9999 ? 9999u : (unsigned)dt.year);
    unsigned mo = (dt.month < 0) ? 0u : ((unsigned)dt.month % 100u);
    unsigned d  = (dt.day   < 0) ? 0u : ((unsigned)dt.day   % 100u);
    unsigned h  = (dt.hour  < 0) ? 0u : ((unsigned)dt.hour  % 100u);
    unsigned mi = (dt.minute< 0) ? 0u : ((unsigned)dt.minute% 100u);
    unsigned s  = (dt.second< 0) ? 0u : ((unsigned)dt.second% 100u);
    snprintf(out, n, "%04u/%02u/%02u %02u:%02u:%02u", y,mo,d,h,mi,s);
}

// Match Game Categories Lite ordering when sorting is OFF (mtime desc).
static u64 categoryFolderMtime(const std::string& dev, const std::string& catName) {
    if (dev.empty() || catName.empty()) return 0;
    const char* roots[] = {"PSP/GAME/","PSP/GAME150/","ISO/"};
    SceIoStat st{}; 
    for (auto r : roots) {
        std::string p = dev + std::string(r) + catName;
        if (sceIoGetstat(p.c_str(), &st) >= 0 && FIO_S_ISDIR(st.st_mode)) {
            u64 t = 0;
            sceRtcGetTick((ScePspDateTime *)&st.sce_st_mtime, &t);
            return t;
        }
    }
    return 0;
}

// dir iterator
template<typename F>
static void forEachEntry(const std::string& dir, F f){
    std::string dpath = dir;
    if (!dpath.empty() && dpath[dpath.size()-1]=='/') dpath.erase(dpath.size()-1);
    SceUID d = kfeIoOpenDir(dpath.c_str());
    if (d < 0) return;
    SceIoDirent ent; memset(&ent, 0, sizeof(ent));
    while (kfeIoReadDir(d, &ent) > 0) {
        trimTrailingSpaces(ent.d_name);
        if (!strcmp(ent.d_name, ".") || !strcmp(ent.d_name, "..")) { memset(&ent,0,sizeof(ent)); continue; }
        if (isJunkHidden(ent.d_name))                                 { memset(&ent,0,sizeof(ent)); continue; }
        f(ent);
        memset(&ent, 0, sizeof(ent));
    }
    kfeIoCloseDir(d);
}

struct AnimFileInfo {
    std::string path;
    int index = 0;
    uint32_t delayMs = 0;
};

static bool parseAnimFrameName(const char* name, int& outIndex, uint32_t& outDelayMs) {
    if (!name) return false;
    if (!endsWithNoCase(name, ".png")) return false;

    const char* prefix = "frame_";
    size_t prefixLen = strlen(prefix);
    if (strncmp(name, prefix, prefixLen) != 0) return false;

    const char* p = name + prefixLen;
    if (*p < '0' || *p > '9') return false;
    char* endIdx = nullptr;
    long idx = std::strtol(p, &endIdx, 10);
    if (endIdx == p || idx < 0) return false;

    const char* delayTag = strstr(endIdx, "delay-");
    if (!delayTag) delayTag = strstr(name, "delay-");
    if (!delayTag) return false;
    delayTag += strlen("delay-");
    char* endDelay = nullptr;
    double secs = std::strtod(delayTag, &endDelay);
    if (endDelay == delayTag || secs <= 0.0) return false;

    uint32_t ms = (uint32_t)(secs * 1000.0 + 0.5);
    if (ms < 1) ms = 1;
    outIndex = (int)idx;
    outDelayMs = ms;
    return true;
}

static void bleedTextureAlpha(Texture* t) {
    if (!t || !t->data || t->width <= 0 || t->height <= 0) return;
    uint32_t* px = (uint32_t*)t->data;
    const int w = t->width;
    const int h = t->height;
    const int s = t->stride;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            uint32_t c = px[y * s + x];
            if ((c >> 24) != 0) continue;

            uint32_t neighbor = 0;
            if (x > 0) {
                neighbor = px[y * s + (x - 1)];
                if ((neighbor >> 24) != 0) { px[y * s + x] = (c & 0xFF000000) | (neighbor & 0x00FFFFFF); continue; }
            }
            if (x + 1 < w) {
                neighbor = px[y * s + (x + 1)];
                if ((neighbor >> 24) != 0) { px[y * s + x] = (c & 0xFF000000) | (neighbor & 0x00FFFFFF); continue; }
            }
            if (y > 0) {
                neighbor = px[(y - 1) * s + x];
                if ((neighbor >> 24) != 0) { px[y * s + x] = (c & 0xFF000000) | (neighbor & 0x00FFFFFF); continue; }
            }
            if (y + 1 < h) {
                neighbor = px[(y + 1) * s + x];
                if ((neighbor >> 24) != 0) { px[y * s + x] = (c & 0xFF000000) | (neighbor & 0x00FFFFFF); continue; }
            }
        }
    }
}

static bool loadAnimationFrames(const std::string& dir,
                                std::vector<MBAnimFrame>& outFrames,
                                unsigned long long& outMinDelayUs,
                                unsigned long long& outTotalCycleUs) {
    outMinDelayUs = 0;
    outTotalCycleUs = 0;
    std::vector<AnimFileInfo> files;
    forEachEntry(dir, [&](const SceIoDirent& e){
        if (FIO_S_ISDIR(e.d_stat.st_mode)) return;
        int idx = 0;
        uint32_t delayMs = 0;
        if (!parseAnimFrameName(e.d_name, idx, delayMs)) return;
        AnimFileInfo info;
        info.path = joinDirFile(dir, e.d_name);
        info.index = idx;
        info.delayMs = delayMs;
        files.push_back(info);
    });

    if (files.empty()) return false;
    std::sort(files.begin(), files.end(),
              [](const AnimFileInfo& a, const AnimFileInfo& b){ return a.index < b.index; });

    outFrames.clear();
    outFrames.reserve(files.size());
    uint32_t minDelayMs = 0;
    uint32_t totalDelayMs = 0;
    for (const auto& f : files) {
        Texture* tex = texLoadPNG(f.path.c_str());
        if (!tex || !tex->data) { if (tex) texFree(tex); continue; }
        bleedTextureAlpha(tex);
        outFrames.push_back({tex, f.delayMs});
        if (minDelayMs == 0 || f.delayMs < minDelayMs) minDelayMs = f.delayMs;
        totalDelayMs += f.delayMs;
    }

    if (outFrames.empty()) return false;
    if (minDelayMs == 0) minDelayMs = 100;
    outMinDelayUs = (unsigned long long)minDelayMs * 1000ULL;
    outTotalCycleUs = (unsigned long long)totalDelayMs * 1000ULL;
    return true;
}

static void freeAnimationFrames(std::vector<MBAnimFrame>& frames) {
    for (auto& f : frames) {
        if (f.tex) { texFree(f.tex); f.tex = nullptr; }
    }
    frames.clear();
}

static constexpr size_t kHomeAnimChunkSize = 15;
static constexpr int kHomeAnimChunkPrefetchSteps = 2;

static void clearHomeAnimChunks() {
    gHomeAnimChunkCur = -1;
    gHomeAnimChunkNext = -1;
    gHomeAnimChunkNextPos = -1;
}

static void freeHomeAnimChunk(int start) {
    if (start < 0 || gHomeAnimFrames.empty()) return;
    size_t count = gHomeAnimFrames.size();
    size_t end = std::min(count, (size_t)start + kHomeAnimChunkSize);
    for (size_t i = (size_t)start; i < end; ++i) {
        if (gHomeAnimFrames[i].tex) {
            texFree(gHomeAnimFrames[i].tex);
            gHomeAnimFrames[i].tex = nullptr;
        }
    }
}

static void loadHomeAnimChunk(int start) {
    if (start < 0 || gHomeAnimFrames.empty()) return;
    size_t count = gHomeAnimFrames.size();
    size_t end = std::min(count, (size_t)start + kHomeAnimChunkSize);
    for (size_t i = (size_t)start; i < end; ++i) {
        if (gHomeAnimFrames[i].tex) continue;
        if (i >= gHomeAnimStreamInfo.size()) break;
        Texture* tex = texLoadPNG(gHomeAnimStreamInfo[i].path.c_str());
        if (!tex || !tex->data) { if (tex) texFree(tex); continue; }
        bleedTextureAlpha(tex);
        gHomeAnimFrames[i].tex = tex;
    }
}

static int chunkStartForIndex(size_t idx, size_t count) {
    if (count == 0) return -1;
    return (int)((idx / kHomeAnimChunkSize) * kHomeAnimChunkSize);
}

static void preloadNextHomeAnimChunkStep(int steps) {
    if (!gHomeAnimChunked || gHomeAnimChunkNext < 0 || gHomeAnimFrames.empty()) return;
    size_t count = gHomeAnimFrames.size();
    size_t start = (size_t)gHomeAnimChunkNext;
    if (start >= count) return;
    size_t end = std::min(count, start + kHomeAnimChunkSize);

    if (gHomeAnimChunkNextPos < 0) gHomeAnimChunkNextPos = (int)start;
    for (int s = 0; s < steps; ++s) {
        size_t i = (size_t)gHomeAnimChunkNextPos;
        while (i < end && gHomeAnimFrames[i].tex) ++i;
        if (i >= end) { gHomeAnimChunkNextPos = -1; return; }
        if (i < gHomeAnimStreamInfo.size()) {
            Texture* tex = texLoadPNG(gHomeAnimStreamInfo[i].path.c_str());
            if (tex && tex->data) {
                bleedTextureAlpha(tex);
                gHomeAnimFrames[i].tex = tex;
            } else if (tex) {
                texFree(tex);
            }
        }
        gHomeAnimChunkNextPos = (int)(i + 1);
    }
}

static void ensureHomeAnimChunkForIndex(size_t idx) {
    if (!gHomeAnimChunked || gHomeAnimFrames.empty()) return;
    size_t count = gHomeAnimFrames.size();
    int chunkStart = chunkStartForIndex(idx, count);
    if (chunkStart < 0) return;

    if (chunkStart == gHomeAnimChunkCur) {
        // nothing
    } else if (chunkStart == gHomeAnimChunkNext) {
        // Promote next to current, drop old current
        freeHomeAnimChunk(gHomeAnimChunkCur);
        gHomeAnimChunkCur = gHomeAnimChunkNext;
        gHomeAnimChunkNext = -1;
        gHomeAnimChunkNextPos = -1;
    } else {
        // Jumped to a chunk we don't have
        freeHomeAnimChunk(gHomeAnimChunkCur);
        freeHomeAnimChunk(gHomeAnimChunkNext);
        gHomeAnimChunkCur = chunkStart;
        gHomeAnimChunkNext = -1;
        gHomeAnimChunkNextPos = -1;
        loadHomeAnimChunk(gHomeAnimChunkCur);
    }

    if (count <= kHomeAnimChunkSize) return;
    size_t cur = (gHomeAnimChunkCur >= 0) ? (size_t)gHomeAnimChunkCur : 0;
    size_t nextStart = cur + kHomeAnimChunkSize;
    if (nextStart >= count) nextStart = 0;
    if ((int)nextStart != gHomeAnimChunkCur && (int)nextStart != gHomeAnimChunkNext) {
        freeHomeAnimChunk(gHomeAnimChunkNext);
        gHomeAnimChunkNext = (int)nextStart;
        gHomeAnimChunkNextPos = (int)nextStart;
    }
    preloadNextHomeAnimChunkStep(kHomeAnimChunkPrefetchSteps);
}

// Convert MBAnimFrame delay to microseconds, using minDelayUs as fallback
static inline unsigned long long frameDelayUs(const MBAnimFrame& f, unsigned long long minDelayUs) {
    if (f.delayMs > 0) return (unsigned long long)f.delayMs * 1000ULL;
    return minDelayUs ? minDelayUs : 100000ULL;  // default 100ms
}

static uint32_t popAnimRand() {
    static uint32_t seed = 0;
    if (seed == 0) {
        seed = (uint32_t)sceKernelGetSystemTimeWide();
        if (seed == 0) seed = 1;
    }
    seed = seed * 1664525u + 1013904223u;
    return seed;
}

static void shufflePopAnimOrder() {
    gPopAnimOrder.clear();
    gPopAnimOrder.reserve(gPopAnimDirs.size());
    for (size_t i = 0; i < gPopAnimDirs.size(); ++i) gPopAnimOrder.push_back(i);
    for (size_t i = gPopAnimOrder.size(); i > 1; --i) {
        size_t j = popAnimRand() % i;
        std::swap(gPopAnimOrder[i - 1], gPopAnimOrder[j]);
    }
    gPopAnimOrderIndex = 0;
}

static const std::string* nextPopAnimDir() {
    if (gPopAnimDirs.empty()) return nullptr;
    if (gPopAnimOrder.empty() || gPopAnimOrderIndex >= gPopAnimOrder.size()) {
        shufflePopAnimOrder();
    }
    if (gPopAnimOrder.empty()) return nullptr;
    size_t idx = gPopAnimOrder[gPopAnimOrderIndex++];
    return &gPopAnimDirs[idx];
}

static bool ensurePopAnimLoaded(const std::string& dir) {
    if (!gPopAnimLoadedDir.empty() && gPopAnimLoadedDir == dir && !gPopAnimFrames.empty()) {
        return true;
    }
    freeAnimationFrames(gPopAnimFrames);
    gPopAnimMinDelayUs = 0;
    gPopAnimTotalCycleUs = 0;
    if (!loadAnimationFrames(dir, gPopAnimFrames, gPopAnimMinDelayUs, gPopAnimTotalCycleUs)) {
        gPopAnimLoadedDir.clear();
        return false;
    }
    gPopAnimLoadedDir = dir;
    return true;
}

static void collectHomeAnimations(const std::string& animRoot) {
    gHomeAnimEntries.clear();
    if (!dirExists(animRoot)) return;

    forEachEntry(animRoot, [&](const SceIoDirent& e){
        if (!FIO_S_ISDIR(e.d_stat.st_mode)) return;
        std::string dir = joinDirFile(animRoot, e.d_name);
        bool hasFrame = false;
        std::string credit;
        forEachEntry(dir, [&](const SceIoDirent& f){
            if (FIO_S_ISDIR(f.d_stat.st_mode)) return;
            int idx = 0; uint32_t delayMs = 0;
            if (parseAnimFrameName(f.d_name, idx, delayMs)) {
                hasFrame = true;
            } else if (credit.empty() && endsWithNoCase(f.d_name, ".txt")) {
                credit = f.d_name;
            }
        });
        if (hasFrame) gHomeAnimEntries.push_back({dir, credit});
    });

    std::sort(gHomeAnimEntries.begin(), gHomeAnimEntries.end(),
              [](const HomeAnimEntry& a, const HomeAnimEntry& b){
                  return strcasecmp(basenameOf(a.dir).c_str(), basenameOf(b.dir).c_str()) < 0;
              });
}

// Load a single streaming frame texture
static Texture* loadStreamingFrameTexture(const std::string& path) {
    Texture* tex = texLoadPNG(path.c_str());
    if (tex && tex->data) bleedTextureAlpha(tex);
    return tex;
}

// Free streaming resources
static void freeHomeAnimStreaming() {
    if (gHomeAnimStreamTex) { texFree(gHomeAnimStreamTex); gHomeAnimStreamTex = nullptr; }
    gHomeAnimStreamInfo.clear();
}

// Collect frame info for streaming mode (paths and delays, no textures)
static bool collectStreamingFrameInfo(const std::string& dir, std::vector<StreamFrameInfo>& outInfo, unsigned long long& outMinDelayUs) {
    outMinDelayUs = 0;
    outInfo.clear();

    std::vector<AnimFileInfo> files;
    forEachEntry(dir, [&](const SceIoDirent& e){
        if (FIO_S_ISDIR(e.d_stat.st_mode)) return;
        int idx = 0;
        uint32_t delayMs = 0;
        if (!parseAnimFrameName(e.d_name, idx, delayMs)) return;
        AnimFileInfo info;
        info.path = joinDirFile(dir, e.d_name);
        info.index = idx;
        info.delayMs = delayMs;
        files.push_back(info);
    });

    if (files.empty()) return false;
    std::sort(files.begin(), files.end(),
              [](const AnimFileInfo& a, const AnimFileInfo& b){ return a.index < b.index; });

    uint32_t minDelayMs = 0;
    outInfo.reserve(files.size());
    for (const auto& f : files) {
        outInfo.push_back({f.path, f.delayMs});
        if (minDelayMs == 0 || f.delayMs < minDelayMs) minDelayMs = f.delayMs;
    }

    if (minDelayMs == 0) minDelayMs = 100;
    outMinDelayUs = (unsigned long long)minDelayMs * 1000ULL;
    return !outInfo.empty();
}

static bool loadHomeAnimationAt(int index) {
    if (index < 0 || index >= (int)gHomeAnimEntries.size()) return false;

    const std::string& dir = gHomeAnimEntries[index].dir;

    freeHomeAnimStreaming();
    freeAnimationFrames(gHomeAnimFrames);
    gHomeAnimStreaming = false;
    gHomeAnimChunked = false;
    clearHomeAnimChunks();
    updateMsLedForHomeAnim();

    std::vector<StreamFrameInfo> info;
    unsigned long long minDelay = 0;
    if (!collectStreamingFrameInfo(dir, info, minDelay) || info.empty()) {
        return false;
    }

    gHomeAnimStreamInfo.swap(info);
    gHomeAnimFrames.clear();
    gHomeAnimFrames.resize(gHomeAnimStreamInfo.size());
    gHomeAnimLastGoodIndex = -1;
    bool anyMissing = false;
    for (size_t i = 0; i < gHomeAnimFrames.size(); ++i) {
        gHomeAnimFrames[i].tex = nullptr;
        gHomeAnimFrames[i].delayMs = gHomeAnimStreamInfo[i].delayMs;
        Texture* tex = texLoadPNG(gHomeAnimStreamInfo[i].path.c_str());
        if (tex && tex->data) {
            bleedTextureAlpha(tex);
            gHomeAnimFrames[i].tex = tex;
            if (gHomeAnimLastGoodIndex < 0) gHomeAnimLastGoodIndex = (int)i;
        } else if (tex) {
            texFree(tex);
            anyMissing = true;
        } else {
            anyMissing = true;
        }
    }

    if (!anyMissing) {
        gHomeAnimMinDelayUs = minDelay;
        gHomeAnimFrameIndex = 0;
        gHomeAnimIndex = index;
        unsigned long long now = (unsigned long long)sceKernelGetSystemTimeWide();
        gHomeAnimNextUs = now + frameDelayUs(gHomeAnimFrames[0], gHomeAnimMinDelayUs);
        return true;
    }

    // Fall back to streaming if we couldn't preload all frames.
    freeAnimationFrames(gHomeAnimFrames);
    gHomeAnimLastGoodIndex = -1;
    gHomeAnimStreaming = false;

    if (gHomeAnimStreamInfo.empty()) return false;
    Texture* firstTex = loadStreamingFrameTexture(gHomeAnimStreamInfo[0].path);
    if (!firstTex || !firstTex->data) {
        if (firstTex) texFree(firstTex);
        return false;
    }
    gHomeAnimStreamTex = firstTex;
    gHomeAnimStreaming = true;
    updateMsLedForHomeAnim();
    gHomeAnimMinDelayUs = minDelay;
    gHomeAnimFrameIndex = 0;
    gHomeAnimIndex = index;
    unsigned long long now = (unsigned long long)sceKernelGetSystemTimeWide();
    uint32_t delayMs = gHomeAnimStreamInfo[0].delayMs;
    gHomeAnimNextUs = now + (delayMs > 0 ? (unsigned long long)delayMs * 1000ULL : gHomeAnimMinDelayUs);
    return true;
}

static void pickHomeAnimation(int preferredIndex) {
    if (gHomeAnimEntries.empty()) return;
    int count = (int)gHomeAnimEntries.size();
    int start = preferredIndex % count;
    if (start < 0) start += count;

    for (int i = 0; i < count; ++i) {
        int idx = (start + i) % count;
        if (loadHomeAnimationAt(idx)) return;
    }

    gHomeAnimIndex = -1;
    gHomeAnimFrameIndex = 0;
    gHomeAnimNextUs = 0;
    gHomeAnimMinDelayUs = 0;
    freeAnimationFrames(gHomeAnimFrames);
    freeHomeAnimStreaming();
    gHomeAnimStreaming = false;
    gHomeAnimChunked = false;
    clearHomeAnimChunks();
    updateMsLedForHomeAnim();
}

static void initHomeAnimations(const std::string& animRoot) {
    collectHomeAnimations(animRoot);
    if (gHomeAnimEntries.empty()) return;
    int start = (int)(popAnimRand() % gHomeAnimEntries.size());
    pickHomeAnimation(start);
}

static void maybeStartHomeAnimation() {
    if (gHomeAnimPaused) return;
    if (gHomeAnimIndex >= 0 || gHomeAnimEntries.empty()) return;
    if (gHomeAnimDeferFrames > 0) { --gHomeAnimDeferFrames; return; }
    if (gHomeAnimDeferFrames < 0) return;
    const unsigned long long now = (unsigned long long)sceKernelGetSystemTimeWide();
    if (now < gHomeAnimRetryAtUs) return;
    int start = (int)(popAnimRand() % gHomeAnimEntries.size());
    pickHomeAnimation(start);
    // A transient allocation/read failure must not disable the animation forever.
    // Back off between attempts so missing files do not stall every UI frame.
    gHomeAnimRetryAtUs = gHomeAnimIndex < 0
        ? (unsigned long long)sceKernelGetSystemTimeWide() + 2000000ULL : 0;
}

static void resetHomeAnimationState(bool armForRoot) {
    freeAnimationFrames(gHomeAnimFrames);
    freeHomeAnimStreaming();
    gHomeAnimIndex = -1;
    gHomeAnimFrameIndex = 0;
    gHomeAnimNextUs = 0;
    gHomeAnimMinDelayUs = 0;
    gHomeAnimPaused = false;
    gHomeAnimLastGoodIndex = -1;
    gHomeAnimStreaming = false;
    gHomeAnimChunked = false;
    clearHomeAnimChunks();
    updateMsLedForHomeAnim();
    gHomeAnimDeferFrames = (armForRoot && !gHomeAnimEntries.empty()) ? 2 : 0;
    gHomeAnimRetryAtUs = 0;
}

static void armHomeAnimationForRoot() {
    resetHomeAnimationState(true);
}

static void suspendHomeAnimation() {
    // Clearing textures must also invalidate the index, otherwise lazy startup
    // mistakes this for an already loaded animation and never reloads it.
    resetHomeAnimationState(false);
}


static void pauseHomeAnimationKeepFrame() {
    // With preloaded frames, just pause - all textures stay in memory
    gHomeAnimPaused = true;
}

static void cycleHomeAnimation(int dir) {
    if (gHomeAnimEntries.empty()) return;
    if (gHomeAnimIndex < 0) {
        pickHomeAnimation(0);
        return;
    }
    int count = (int)gHomeAnimEntries.size();
    int next = (gHomeAnimIndex + dir) % count;
    if (next < 0) next += count;
    pickHomeAnimation(next);
}

static void advanceHomeAnimationFrame() {
    if (gHomeAnimIndex < 0) {
        maybeStartHomeAnimation();
        if (gHomeAnimIndex < 0) return;
    }
    if (gHomeAnimPaused) return;
    if (gHomeAnimStreaming) {
        // Streaming mode (Vita): load frames one at a time
        if (gHomeAnimStreamInfo.empty()) return;
        size_t frameCount = gHomeAnimStreamInfo.size();
        if (gHomeAnimFrameIndex >= frameCount) gHomeAnimFrameIndex = 0;

        unsigned long long now = (unsigned long long)sceKernelGetSystemTimeWide();
        if (gHomeAnimNextUs == 0) {
            uint32_t delayMs = gHomeAnimStreamInfo[gHomeAnimFrameIndex].delayMs;
            gHomeAnimNextUs = now + (delayMs > 0 ? (unsigned long long)delayMs * 1000ULL : gHomeAnimMinDelayUs);
            return;
        }
        if (now < gHomeAnimNextUs) return;

        // Advance to next frame
        size_t nextIndex = (gHomeAnimFrameIndex + 1) % frameCount;

        // Load next frame texture
        Texture* nextTex = loadStreamingFrameTexture(gHomeAnimStreamInfo[nextIndex].path);
        if (nextTex && nextTex->data) {
            // Free old texture only after successfully loading new one
            if (gHomeAnimStreamTex) texFree(gHomeAnimStreamTex);
            gHomeAnimStreamTex = nextTex;
            gHomeAnimFrameIndex = nextIndex;
        } else if (nextTex) {
            texFree(nextTex);
        }
        // If load failed, keep showing current frame

        uint32_t delayMs = gHomeAnimStreamInfo[gHomeAnimFrameIndex].delayMs;
        gHomeAnimNextUs = now + (delayMs > 0 ? (unsigned long long)delayMs * 1000ULL : gHomeAnimMinDelayUs);
    } else {
        // Preload mode (PSP): all frames already in memory
        if (gHomeAnimFrames.empty()) return;
        if (gHomeAnimFrameIndex >= gHomeAnimFrames.size()) gHomeAnimFrameIndex = 0;
        ensureHomeAnimChunkForIndex(gHomeAnimFrameIndex);

        unsigned long long now = (unsigned long long)sceKernelGetSystemTimeWide();
        if (gHomeAnimNextUs == 0) {
            gHomeAnimNextUs = now + frameDelayUs(gHomeAnimFrames[gHomeAnimFrameIndex], gHomeAnimMinDelayUs);
            return;
        }
        if (now < gHomeAnimNextUs) return;

        gHomeAnimFrameIndex = (gHomeAnimFrameIndex + 1) % gHomeAnimFrames.size();
        ensureHomeAnimChunkForIndex(gHomeAnimFrameIndex);
        gHomeAnimNextUs = now + frameDelayUs(gHomeAnimFrames[gHomeAnimFrameIndex], gHomeAnimMinDelayUs);
    }
}

// Get current home animation texture (works for both streaming and preload modes)
static Texture* getCurrentHomeAnimTexture() {
    if (gHomeAnimStreaming) {
        return gHomeAnimStreamTex;
    } else {
        if (gHomeAnimFrameIndex < gHomeAnimFrames.size()) {
            Texture* tex = gHomeAnimFrames[gHomeAnimFrameIndex].tex;
            if (tex && tex->data) {
                gHomeAnimLastGoodIndex = (int)gHomeAnimFrameIndex;
                return tex;
            }
            if (gHomeAnimLastGoodIndex >= 0 && gHomeAnimLastGoodIndex < (int)gHomeAnimFrames.size()) {
                return gHomeAnimFrames[gHomeAnimLastGoodIndex].tex;
            }
        }
        return nullptr;
    }
}

static std::string currentHomeAnimCredit() {
    if (gHomeAnimIndex >= 0 && gHomeAnimIndex < (int)gHomeAnimEntries.size()) {
        std::string credit = gHomeAnimEntries[gHomeAnimIndex].creditFile;
        if (!credit.empty()) {
            if (endsWithNoCase(credit, ".txt")) {
                credit.erase(credit.size() - 4);
            }
            return credit;
        }
        return basenameOf(gHomeAnimEntries[gHomeAnimIndex].dir);
    }
    return std::string(TR("ty_unknown", "Unknown"));
}

// Dominant icon color calc (unchanged)
static uint32_t computeDominantColorABGRFromTexture(const Texture* t) {
    if (!t || !t->data || t->width <= 0 || t->height <= 0) return 0xFF000000;
    const int BITS = 4, SHIFT = 8 - BITS, BUCKETS = 1 << (BITS * 3);
    const uint32_t MIN_ALPHA = 8, MIN_LUMA  = 20, MIN_SAT = 28;
    static uint32_t counts[BUCKETS];
    static uint64_t rsum[BUCKETS], gsum[BUCKETS], bsum[BUCKETS];
    memset(counts, 0, sizeof(counts));
    memset(rsum,   0, sizeof(rsum));
    memset(gsum,   0, sizeof(gsum));
    memset(bsum,   0, sizeof(bsum));

    const int w = t->width, h = t->height, s = t->stride;
    const uint32_t* base = (const uint32_t*)t->data;
    uint64_t allAlpha = 0, brightAlpha = 0;

    for (int y = 0; y < h; ++y) {
        const uint32_t* row = base + y * s;
        for (int x = 0; x < w; ++x) {
            uint32_t c = row[x];
            uint32_t a = (c >> 24) & 0xFF;
            if (a < MIN_ALPHA) continue;
            allAlpha += a;
            uint32_t r =  c        & 0xFF;
            uint32_t g = (c >>  8) & 0xFF;
            uint32_t b = (c >> 16) & 0xFF;
            uint32_t y8 = (54*r + 183*g + 18*b + 128) >> 8;
            if (y8 < MIN_LUMA) continue;
            brightAlpha += a;
            uint32_t mx = r; if (g > mx) mx = g; if (b > mx) mx = b;
            uint32_t mn = r; if (g < mn) mn = g; if (b < mn) mn = b;
            uint32_t sat = (mx == 0) ? 0 : (255u * (mx - mn)) / mx;
            if (sat < MIN_SAT) continue;
            uint32_t wgt = (a * (32u + sat)) >> 5;

            int idx = ( (r >> SHIFT)        ) |
                      ( (g >> SHIFT) <<  BITS) |
                      ( (b >> SHIFT) << (BITS*2));
            counts[idx] += wgt;
            rsum[idx]   += (uint64_t)r * wgt;
            gsum[idx]   += (uint64_t)g * wgt;
            bsum[idx]   += (uint64_t)b * wgt;
        }
    }
    if (brightAlpha == 0 || (brightAlpha * 20 < allAlpha)) return 0xFF000000;
    int best = -1; uint32_t bestCount = 0;
    for (int i = 0; i < BUCKETS; ++i) if (counts[i] > bestCount) { bestCount = counts[i]; best = i; }
    if (best < 0 || bestCount == 0) return 0xFF000000;
    uint32_t r = (uint32_t)(rsum[best] / bestCount);
    uint32_t g = (uint32_t)(gsum[best] / bestCount);
    uint32_t b = (uint32_t)(bsum[best] / bestCount);
    return (0xFFu << 24) | (b << 16) | (g << 8) | r;
}


// ---------------------------------------------------------------
// PARAM.SFO / PBP / ISO helpers (titles)
// ---------------------------------------------------------------
#pragma pack(push,1)
struct SFOHeader {
    uint32_t magic;            // 'PSF\0' = 0x46535000 LE
    uint32_t version;          // 0x00000101
    uint32_t keyTableOffset;   // from start
    uint32_t dataTableOffset;  // from start
    uint32_t indexCount;
};
struct SFOIndex {
    uint16_t keyOffset;        // from key table start
    uint8_t  dataFmt;          // not used here
    uint8_t  pad;
    uint32_t dataLen;
    uint32_t dataMaxLen;
    uint32_t dataOffset;       // from data table start
};
#pragma pack(pop)

// Retry count for file I/O operations (helps on Adrenaline/Vita)
#define IO_MAX_RETRIES 5

static bool readAll(SceUID fd, void* buf, size_t n) {
    uint8_t* p = (uint8_t*)buf;
    size_t got = 0;
    int retries = 0;
    while (got < n) {
        int r = sceIoRead(fd, p + got, (uint32_t)(n - got));
        if (r <= 0) {
            if (++retries >= IO_MAX_RETRIES) return false;
            sceKernelDelayThread(10000); // 10ms delay before retry
            continue;
        }
        retries = 0;
        got += r;
    }
    return true;
}
static bool readAt(SceUID fd, uint32_t off, void* buf, size_t n) {
    for (int retries = 0; retries < IO_MAX_RETRIES; ++retries) {
        if (sceIoLseek32(fd, (int)off, PSP_SEEK_SET) >= 0) {
            return readAll(fd, buf, n);
        }
        sceKernelDelayThread(10000); // 10ms delay before retry
    }
    return false;
}

bool sfoExtractTitle(const uint8_t* data, size_t size, std::string& outTitle) {
    if (!data || size < sizeof(SFOHeader)) return false;
    const SFOHeader* h = (const SFOHeader*)data;
    if (h->magic != 0x46535000) return false; // 'PSF\0'
    if (sizeof(SFOHeader) + h->indexCount * sizeof(SFOIndex) > size) return false;

    const SFOIndex* idx = (const SFOIndex*)(data + sizeof(SFOHeader));
    const char* keys = (const char*)(data + h->keyTableOffset);
    const uint8_t* vals = data + h->dataTableOffset;

    for (uint32_t i=0;i<h->indexCount;i++) {
        const char* key = keys + idx[i].keyOffset;
        if (!key) continue;
        if (strcmp(key, "TITLE") == 0) {
            const uint8_t* v = vals + idx[i].dataOffset;
            uint32_t len = idx[i].dataLen;
            if ((size_t)(v - data) + len <= size) {
                std::string s((const char*)v, (const char*)v + len);
                while (!s.empty() && (s.back() == '\0' || s.back() == ' ')) s.pop_back();
                outTitle = s;
                sanitizeTitleInPlace(outTitle);
                return !outTitle.empty();
            }
        }
    }
    return false;
}

// PARAM.SFO CATEGORY ("ME" = PS1, "MG" = homebrew, ...), parsed from memory.
static bool sfoExtractCategory(const uint8_t* data, size_t size, std::string& outCategory) {
    if (!data || size < sizeof(SFOHeader)) return false;
    const SFOHeader* h = (const SFOHeader*)data;
    if (h->magic != 0x46535000) return false; // 'PSF\0'
    if (sizeof(SFOHeader) + h->indexCount * sizeof(SFOIndex) > size) return false;
    if (h->keyTableOffset >= size || h->dataTableOffset >= size) return false;

    const SFOIndex* idx = (const SFOIndex*)(data + sizeof(SFOHeader));
    for (uint32_t i = 0; i < h->indexCount; i++) {
        const size_t keyAt = (size_t)h->keyTableOffset + idx[i].keyOffset;
        if (keyAt + sizeof("CATEGORY") > size) continue;
        if (memcmp(data + keyAt, "CATEGORY", sizeof("CATEGORY")) != 0) continue;
        const size_t valAt = (size_t)h->dataTableOffset + idx[i].dataOffset;
        size_t len = idx[i].dataLen;
        if (len > 15) len = 15;
        if (valAt + len > size) return false;
        outCategory.assign((const char*)data + valAt, len);
        while (!outCategory.empty() && outCategory.back() == '\0') outCategory.pop_back();
        return true;
    }
    return false;
}

// CATEGORY per "<folder>/EBOOT.PBP", for the [PS1]/[HB] row labels. Seeded by the
// scan from the PARAM.SFO it already reads for the title, so scrolling a list
// never has to open an EBOOT.
static std::map<std::string, std::string> categoryCache;

static std::string findFileCaseInsensitive(const std::string& dirNoSlash, const char* wantName) {
    std::string dpath = dirNoSlash;
    if (!dpath.empty() && dpath.back() == '/') dpath.pop_back();
    SceUID d = kfeIoOpenDir(dpath.c_str());
    if (d < 0) return {};
    SceIoDirent ent; memset(&ent, 0, sizeof(ent));
    std::string out;
    while (kfeIoReadDir(d, &ent) > 0) {
        trimTrailingSpaces(ent.d_name);
        if (!FIO_S_ISDIR(ent.d_stat.st_mode) && strcasecmp(ent.d_name, wantName) == 0) {
            out = joinDirFile(dpath, ent.d_name);
            break;
        }
        memset(&ent, 0, sizeof(ent));
    }
    kfeIoCloseDir(d);
    return out;
}

static bool folderHasPbpNamed(const std::string& dirNoSlash, const char* name) {
    return !findFileCaseInsensitive(dirNoSlash, name).empty();
}

static bool isUpdateDlcFolder(const std::string& folderNoSlash) {
    if (folderHasPbpNamed(folderNoSlash, "EBOOT.PBP")) return false;
    return folderHasPbpNamed(folderNoSlash, "PBOOT.PBP")
        || folderHasPbpNamed(folderNoSlash, "PARAM.PBP");
}

// TurboGrafx16 / PC Engine game data folders (PSN downloads) live in PSP/GAME but
// carry no PBP at all -- just an encrypted CONTENT.DAT and its PSP-KEY.EDAT.
// Without this check they look like empty category folders to the scanner.
//
// There is no marker to key off inside the files: CONTENT.DAT is AES-encrypted
// end to end (all 12 US NPUF3xxxx and JP NPJJ-3xxxx retail releases share no
// bytes anywhere in the header, and the footer is only zero padding), so the
// pair of filenames is what identifies the folder. Every ordinary game, update
// and DLC folder carries a PBP, which is checked first; across 460 folders of
// ordinary PSP content this produced no false positives.
//
// One directory pass, no file reads.
static bool isTurboGrafx16Folder(const std::string& folderNoSlash) {
    std::string dpath = folderNoSlash;
    if (!dpath.empty() && dpath[dpath.size()-1] == '/') dpath.erase(dpath.size()-1);
    SceUID d = kfeIoOpenDir(dpath.c_str());
    if (d < 0) return false;

    bool hasPbp = false, hasContent = false, hasKey = false;
    SceIoDirent ent; memset(&ent, 0, sizeof(ent));
    while (kfeIoReadDir(d, &ent) > 0) {
        trimTrailingSpaces(ent.d_name);
        if (!FIO_S_ISDIR(ent.d_stat.st_mode)) {
            if (strcasecmp(ent.d_name, "EBOOT.PBP") == 0 ||
                strcasecmp(ent.d_name, "PBOOT.PBP") == 0 ||
                strcasecmp(ent.d_name, "PARAM.PBP") == 0) {
                hasPbp = true;   // an ordinary game, update or DLC folder
                break;
            }
            if (strcasecmp(ent.d_name, "CONTENT.DAT") == 0)       hasContent = true;
            else if (strcasecmp(ent.d_name, "PSP-KEY.EDAT") == 0) hasKey = true;
        }
        memset(&ent, 0, sizeof(ent));
    }
    kfeIoCloseDir(d);

    return !hasPbp && hasContent && hasKey;
}

// A folder in PSP/GAME that holds actual content rather than being a category.
// Reports TurboGrafx16 through an out-param so callers do not have to re-scan
// the directory just to classify what they already identified.
static bool isGameContentFolder(const std::string& folderNoSlash,
                                bool* outIsTurboGrafx = nullptr) {
    if (outIsTurboGrafx) *outIsTurboGrafx = false;
    if (!findEbootCaseInsensitive(folderNoSlash).empty()) return true;
    const bool tg = isTurboGrafx16Folder(folderNoSlash);
    if (outIsTurboGrafx) *outIsTurboGrafx = tg;
    return tg;
}

// Read title from folder
static bool getFolderTitle(const std::string& folderNoSlash, std::string& outTitle) {
    // Record CATEGORY from the same SFO bytes, so the row labels need no disk access.
    auto noteCategory = [&](const uint8_t* data, size_t size) {
        std::string cat;
        if (sfoExtractCategory(data, size, cat)) categoryCache[folderNoSlash + "/EBOOT.PBP"] = cat;
    };
    std::string sfoPath = findFileCaseInsensitive(folderNoSlash, "PARAM.SFO");
    if (!sfoPath.empty()) {
        SceUID fd = sceIoOpen(sfoPath.c_str(), PSP_O_RDONLY, 0);
        if (fd >= 0) {
            SceIoStat st{}; if (sceIoGetstat(sfoPath.c_str(), &st) >= 0 && st.st_size > 0 && st.st_size < 1*1024*1024) {
                std::vector<uint8_t> buf((size_t)st.st_size);
                if (readAll(fd, buf.data(), buf.size())) {
                    sceIoClose(fd);
                    noteCategory(buf.data(), buf.size());
                    if (sfoExtractTitle(buf.data(), buf.size(), outTitle)) return true;
                } else sceIoClose(fd);
            } else sceIoClose(fd);
        }
    }
    std::string eboot = findEbootCaseInsensitive(folderNoSlash);
    if (!eboot.empty()) {
        SceUID fd = sceIoOpen(eboot.c_str(), PSP_O_RDONLY, 0);
        if (fd >= 0) {
            uint8_t hdr[4 + 4 + 8*4];
            if (readAll(fd, hdr, sizeof(hdr))) {
                bool isPBP = (memcmp(hdr, "\0PBP", 4) == 0) || (memcmp(hdr, "PBP\0", 4) == 0);
                if (isPBP) {
                    auto r32 = [](const uint8_t* p)->uint32_t {
                        return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
                    };
                    uint32_t offs[8];
                    for (int i = 0; i < 8; ++i) offs[i] = r32(hdr + 8 + i*4);

                    SceIoStat st{}; sceIoGetstat(eboot.c_str(), &st);
                    uint32_t fileSize = (uint32_t)st.st_size;

                    uint32_t start = offs[0]; // PARAM.SFO
                    if (start < sizeof(hdr) || start >= fileSize) start = sizeof(hdr);

                    uint32_t end = fileSize;
                    for (int i = 1; i < 8; ++i) if (offs[i] && offs[i] > start && offs[i] < end) end = offs[i];

                    const uint32_t MAX_SCAN = 1024*1024;
                    if (end - start > MAX_SCAN) end = start + MAX_SCAN;
                    if (end > fileSize) end = fileSize;
                    if (end <= start) { sceIoClose(fd); return false; }

                    std::vector<uint8_t> buf(end - start);
                    if (!readAt(fd, start, buf.data(), buf.size())) { sceIoClose(fd); return false; }
                    sceIoClose(fd);

                    noteCategory(buf.data(), buf.size());
                    if (sfoExtractTitle(buf.data(), buf.size(), outTitle)) return true;

                    static const uint8_t PSF_MAGIC[4] = { 'P','S','F','\0' };
                    for (size_t i = 0; i + 4 <= buf.size(); i += 4) {
                        if (memcmp(&buf[i], PSF_MAGIC, 4) == 0) {
                            noteCategory(buf.data() + i, buf.size() - i);
                            if (sfoExtractTitle(buf.data() + i, buf.size() - i, outTitle)) return true;
                        }
                    }
                }
                sceIoClose(fd);
            }
            sceIoClose(fd);
        }
    }
    return false;
}

// Minimal ISO9660 reader for ICON (unchanged)
struct IsoDirRec { uint32_t lba; uint32_t size; uint8_t flags; };
static bool isoReadDirRec(const uint8_t* p, size_t n, size_t off, IsoDirRec& out, std::string& name, bool& isDir) {
    if (off + 1 > n) return false;
    uint8_t len = p[off + 0];
    if (len == 0) return false;
    if (off + len > n) return false;
    const uint8_t* r = p + off;
    auto le32 = [](const uint8_t* q)->uint32_t{ return (uint32_t)q[0] | ((uint32_t)q[1]<<8) | ((uint32_t)q[2]<<16) | ((uint32_t)q[3]<<24); };
    uint32_t lba = le32(r + 2);
    uint32_t size = le32(r + 10);
    uint8_t flags = r[25];
    uint8_t nameLen = r[32];
    const char* nm = (const char*)(r + 33);
    name.assign(nm, nm + nameLen);
    if (nameLen == 1 && (nm[0] == 0 || nm[0] == 1)) name = "";
    size_t sc = name.find(';'); if (sc != std::string::npos) name.resize(sc);
    isDir = (flags & 0x02) != 0;
    out.lba = lba; out.size = size; out.flags = flags;
    return true;
}
static bool isoFindEntry(SceUID fd, const IsoDirRec& dir, const char* target, IsoDirRec& out) {
    uint32_t bytes = ((dir.size + ISO_SECTOR - 1)/ISO_SECTOR)*ISO_SECTOR;
    std::vector<uint8_t> buf(bytes);
    if (!readAt(fd, dir.lba * ISO_SECTOR, buf.data(), bytes)) return false;

    size_t pos = 0;
    while (pos < bytes) {
        if (buf[pos] == 0) {
            pos = ((pos / ISO_SECTOR) + 1) * ISO_SECTOR;
            continue;
        }
        IsoDirRec r{}; std::string nm; bool isDir=false;
        if (!isoReadDirRec(buf.data(), bytes, pos, r, nm, isDir)) break;
        if (!nm.empty() && strcasecmp(nm.c_str(), target) == 0) { out = r; return true; }
        pos += buf[pos];
    }
    return false;
}


// CSO / ZSO (v1 and v2)
static Texture* loadCompressedIsoIconPNG(const std::string& path) {
    std::vector<uint8_t> png;
    if (ExtractIcon0PNG(path, png) && !png.empty())
        return texLoadPNGFromMemory(png.data(), (int)png.size());
    return nullptr;
}


// === ICON0 helpers ===================================================
static Texture* loadIconFromPBP(const std::string& ebootPath) {
    SceUID fd = sceIoOpen(ebootPath.c_str(), PSP_O_RDONLY, 0);
    if (fd < 0) return nullptr;
    uint8_t hdr[4 + 4 + 8*4];
    if (!readAll(fd, hdr, sizeof(hdr))) { sceIoClose(fd); return nullptr; }
    bool isPBP = (memcmp(hdr, "\0PBP", 4) == 0) || (memcmp(hdr, "PBP\0", 4) == 0);
    if (!isPBP) { sceIoClose(fd); return nullptr; }
    auto r32 = [](const uint8_t* p)->uint32_t {
        return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    };
    uint32_t offs[8]; for (int i=0;i<8;i++) offs[i] = r32(hdr + 8 + i*4);
    SceIoStat st{}; if (sceIoGetstat(ebootPath.c_str(), &st) < 0) { sceIoClose(fd); return nullptr; }
    uint32_t fileSize = (uint32_t)st.st_size;
    uint32_t start = offs[1]; // ICON0.PNG
    if (start == 0 || start >= fileSize) { sceIoClose(fd); return nullptr; }
    uint32_t end = fileSize;
    for (int i=2;i<8;i++) if (offs[i] && offs[i] > start && offs[i] < end) end = offs[i];
    if (end <= start || end - start > 1024*1024) { sceIoClose(fd); return nullptr; }
    std::vector<uint8_t> buf(end - start);
    if (!readAt(fd, start, buf.data(), buf.size())) { sceIoClose(fd); return nullptr; }
    sceIoClose(fd);
    return texLoadPNGFromMemory(buf.data(), (int)buf.size());
}

// Uncompressed ISO
static Texture* loadIsoIconPNG(const std::string& isoPath) {
    SceUID fd = sceIoOpen(isoPath.c_str(), PSP_O_RDONLY, 0);
    if (fd < 0) return nullptr;
    uint8_t pvd[ISO_SECTOR];
    if (!readAt(fd, 16 * ISO_SECTOR, pvd, sizeof(pvd))) { sceIoClose(fd); return nullptr; }
    if (!(pvd[0]==1 && memcmp(pvd+1,"CD001",5)==0 && pvd[6]==1)) { sceIoClose(fd); return nullptr; }
    IsoDirRec root{}; { std::string nm; bool isDir=false;
        if (!isoReadDirRec(pvd, sizeof(pvd), 156, root, nm, isDir)) { sceIoClose(fd); return nullptr; } }
    IsoDirRec pspGame{}; if (!isoFindEntry(fd, root, "PSP_GAME", pspGame)) { sceIoClose(fd); return nullptr; }
    IsoDirRec icon{};    if (!isoFindEntry(fd, pspGame, "ICON0.PNG", icon)) { sceIoClose(fd); return nullptr; }
    if (!icon.size || icon.size > 1024*1024) { sceIoClose(fd); return nullptr; }
    std::vector<uint8_t> png(icon.size);
    if (!readAt(fd, icon.lba * ISO_SECTOR, png.data(), (uint32_t)png.size())) { sceIoClose(fd); return nullptr; }
    sceIoClose(fd);
    return texLoadPNGFromMemory(png.data(), (int)png.size());
}

// Returns how many "games" are inside a category folder (across ISO and GAME roots)
// on the given device. Category names may or may not have a CAT_ prefix.
// Games = ISO-like files (.iso/.cso/.zso/.dax/.jso) in ISO roots,
//      or folders under PSP/GAME.../<category> that contain a PBP (EBOOT/PARAM/PBOOT, case-insensitive).
// Count games in a named <category> across both ISO and EBOOT schemes (case-insensitive).
static int countGamesInCategory(const std::string& device, const std::string& cat) {
    const char* isoRoots[]  = {"ISO/"};                // drop ISO/PSP/ as a root
    const char* gameRoots[] = {"PSP/GAME/","PSP/GAME150/"}; // drop PSX/ and Utility/ as roots

    int count = 0;

    // ISO-like files
    for (auto r : isoRoots) {
        std::string base = device + std::string(r) + cat + "/";
        if (!dirExists(base)) continue;
        forEachEntry(base, [&](const SceIoDirent& e){
            if (!FIO_S_ISDIR(e.d_stat.st_mode)) {

                std::string n = e.d_name;
                if (isIsoLike(n)) count++;
            }
        });
    }

    // EBOOT folders (only immediate children of the category directory)
    for (auto r : gameRoots) {
        std::string base = device + std::string(r) + cat + "/";
        if (!dirExists(base)) continue;
        forEachEntry(base, [&](const SceIoDirent& e){
            if (FIO_S_ISDIR(e.d_stat.st_mode)) {
                std::string child = base + e.d_name;
                std::string eboot = findEbootCaseInsensitive(child);
                if (!eboot.empty()) count++;
            }
        });
    }
    return count;
}


// ISO/VIDEO is the CFW's UMD Video folder, never a category: nothing creates, renames, merges or deletes it as one
// (a PSP/GAME/VIDEO category may still exist from before the name was reserved).
static bool isIsoVideoFolder(const std::string& absRoot, const std::string& name) {
    return !strcasecmp(name.c_str(), "VIDEO") && absRoot.size() >= 4 &&
           !strcasecmp(absRoot.c_str() + absRoot.size() - 4, "ISO/");
}

// Create the CAT_ folder across standard ISO/GAME roots (silently skips parents that don't exist)
// Create the CAT_ folder tree across ISO/GAME roots (skips parents that don't exist)
static void createCategoryDirs(const std::string& device, const std::string& cat) {
    const char* isoRoots[]  = {"ISO/"};                // drop ISO/PSP/ as a root
    const char* gameRoots[] = {"PSP/GAME/","PSP/GAME150/"}; // drop PSX/ and Utility/ as roots
    for (auto r : isoRoots) {
        std::string p = device + std::string(r) + cat;
        if (dirExists(parentOf(p))) sceIoMkdir(p.c_str(), 0777);
    }
    for (auto r : gameRoots) {
        std::string p = device + std::string(r) + cat;
        if (dirExists(parentOf(p))) sceIoMkdir(p.c_str(), 0777);
    }
}

// Remove the CAT_ folder tree across ISO/GAME roots (recursive)
static void deleteCategoryDirs(const std::string& device, const std::string& cat) {
    const char* isoRoots[]  = {"ISO/"};                // drop ISO/PSP/ as a root
    const char* gameRoots[] = {"PSP/GAME/","PSP/GAME150/"}; // drop PSX/ and Utility/ as roots
    for (auto r : isoRoots) {
        std::string root = device + std::string(r), p = root + cat;
        if (!isIsoVideoFolder(root, cat) && dirExists(p)) removeDirRecursive(p);
    }
    for (auto r : gameRoots) { std::string p = device + std::string(r) + cat; if (dirExists(p)) removeDirRecursive(p); }
}




// ---------------------------------------------------------------
// EBOOT.PBP Category Reader (for PS1 vs Homebrew detection)
// ---------------------------------------------------------------
// Fallback for EBOOTs the scan did not see (the scan normally seeds categoryCache).
// Two reads -- PBP header, then the whole PARAM.SFO -- instead of seeking around
// the file a few bytes at a time.
static std::string readEbootCategory(const std::string& ebootPath) {
    SceUID fd = sceIoOpen(ebootPath.c_str(), PSP_O_RDONLY, 0);
    if (fd < 0) return "";
    uint8_t hdr[4 + 4 + 8*4];
    if (!readAll(fd, hdr, sizeof(hdr)) || memcmp(hdr, "\0PBP", 4) != 0) { sceIoClose(fd); return ""; }
    auto r32 = [](const uint8_t* p)->uint32_t {
        return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    };
    const uint32_t start = r32(hdr + 8);    // PARAM.SFO
    const uint32_t next  = r32(hdr + 12);   // ICON0.PNG follows it
    if (start < sizeof(hdr) || next <= start || next - start > 64 * 1024) { sceIoClose(fd); return ""; }
    std::vector<uint8_t> sfo(next - start);
    const bool ok = readAt(fd, start, sfo.data(), sfo.size());
    sceIoClose(fd);
    std::string cat;
    if (ok) sfoExtractCategory(sfo.data(), sfo.size(), cat);
    return cat;
}


// ---------------------------------------------------------------
// Model types + label mode
// ---------------------------------------------------------------
struct GameItem {
    enum Kind { ISO_FILE, EBOOT_FOLDER } kind;
    std::string    label;      // filename/folder name (default)
    std::string    title;      // app title (if found)
    std::string    path;       // ISO file OR ***EBOOT PARENT FOLDER PATH*** (no trailing slash)
    ScePspDateTime time{};     // the time we sort by (EBOOT folder mtime; ISO ctime)
    std::string    sortKey;    // legacy sort string (desc)
    uint64_t       sizeBytes = 0;  // <--- NEW: bytes for size column
    bool           isUpdateDlc = false; // folder has PBOOT/PARAM but no EBOOT
    bool           isTurboGrafx = false; // TurboGrafx16/PC Engine data folder (CONTENT.DAT + PSP-KEY.EDAT)
    std::string    iconPath;   // cached ICON0.PNG path (if any)
    std::string    pbpPath;    // cached EBOOT/PBOOT/PARAM path (if any)
};

static void fillEbootIconPaths(GameItem& gi) {
    if (gi.kind != GameItem::EBOOT_FOLDER) return;
    gi.iconPath = findFileCaseInsensitive(gi.path, "ICON0.PNG");
    if (gi.iconPath.empty()) {
        gi.pbpPath = findEbootCaseInsensitive(gi.path);
    } else {
        gi.pbpPath.clear();
    }
}


// Verbose, unified "need" calculator for Move/Copy
static uint64_t bytesNeededForOp(const std::vector<std::string>& srcPaths,
                                 const std::vector<GameItem::Kind>& kinds,
                                 const std::string& dstDev,
                                 bool isCopy)
{
    uint64_t need = 0;
    for (size_t i = 0; i < srcPaths.size(); ++i) {
        const bool sameDev = sameDevice(srcPaths[i], dstDev);

        // Move: same-device needs 0 extra space; Copy: counts regardless of device
        if (!isCopy && sameDev) {
            logf("need: %s -> %s (same device MOVE) need+=0",
                 srcPaths[i].c_str(), dstDev.c_str());
            continue;
        }

        if (kinds[i] == GameItem::ISO_FILE) {
            SceIoStat st{};
            if (sceIoGetstat(srcPaths[i].c_str(), &st) >= 0) {
                need += (uint64_t)st.st_size;
                logf("need: ISO %s size=%llu total=%llu",
                     srcPaths[i].c_str(),
                     (unsigned long long)st.st_size,
                     (unsigned long long)need);
            } else {
                logf("need: ISO %s stat FAIL", srcPaths[i].c_str());
            }
        } else {
            uint64_t before = need;
            if (!sumDirBytes(srcPaths[i], need)) {
                logf("need: DIR %s sum FAIL", srcPaths[i].c_str());
            } else {
                logf("need: DIR %s added=%llu total=%llu",
                     srcPaths[i].c_str(),
                     (unsigned long long)(need - before),
                     (unsigned long long)need);
            }
        }
    }
    logf("need: FINAL need=%llu for dstDev=%s (mode=%s)",
         (unsigned long long)need, dstDev.c_str(), isCopy ? "COPY" : "MOVE");
    return need;
}

// Back-compat wrapper: preserves your original function name/signature for MOVE
static __attribute__((unused))
uint64_t bytesNeededForMove(const std::vector<std::string>& srcPaths,
                            const std::vector<GameItem::Kind>& kinds,
                            const std::string& dstDev) {
    return bytesNeededForOp(srcPaths, kinds, dstDev, /*isCopy=*/false);
}

class KernelFileExplorer;

struct KfeFileOps {
    static void renderProgress(KernelFileExplorer* self) ;
    static void resetCriticalGuardFailure() ;
    static bool hasCriticalGuardFailure() ;
    static bool sameDevice(const std::string& a, const std::string& b) ;
    static bool ensureDir(const std::string& path) ;
    static bool ensureDirRecursive(const std::string& full) ;
    static bool isDirectoryPath(const std::string& path) ;
    static bool copyFile(const std::string& src, const std::string& dst, KernelFileExplorer* self) ;
    static bool removeDirRecursive(const std::string& dir) ;
    static bool copyDirRecursive(const std::string& src, const std::string& dst, KernelFileExplorer* self) ;
    static std::string subrootFor(const std::string& path, GameItem::Kind kind) ;
    static bool parseCategoryFromPath(const std::string& pathAfterSubroot, std::string& outCat, std::string& outLeaf) ;
    static std::string afterSubroot(const std::string& full, const std::string& subroot) ;
    static std::string buildDestPath(const std::string& srcPath,
                                     GameItem::Kind kind,
                                     const std::string& destDevice,
                                     const std::string& destCategory /* "" for Uncategorized */) ;
    static int kfeFastMoveDevctl(const char* src, const char* dst) ;
    static bool moveOne(const std::string& src, const std::string& dst, GameItem::Kind kind, KernelFileExplorer* self) ;
    static bool removeFileWithProgress(const std::string& path, KernelFileExplorer* self) ;
    static bool removeDirRecursiveProgress(const std::string& dir, KernelFileExplorer* self) ;
    static bool deleteOne(const std::string& path, GameItem::Kind kind, KernelFileExplorer* self) ;
    static void performDelete(KernelFileExplorer* self) ;
    static bool copyOne(const std::string& src, const std::string& dst, GameItem::Kind kind, KernelFileExplorer* self) ;
};




struct ClockGuard {
    int cpu, bus;
    ClockGuard() {
        cpu = scePowerGetCpuClockFrequencyInt();
        bus = scePowerGetBusClockFrequencyInt();
    }
    void boost333() { scePowerSetClockFrequency(333, 333, 166); }
    ~ClockGuard()   { scePowerSetClockFrequency(cpu, cpu, bus); }
};

// Held for the length of a move/copy/delete: HOME and the power switch do nothing
// until it ends (and the card is flushed), so an operation can't be cut off halfway. scePowerLock only queues
// a power-switch press, so the queued sleep is cancelled before the lock is released.
extern "C" int scePowerCancelRequest(void);
struct FileOpGuard {
    bool powerLocked = false;
    FileOpGuard() {
        pspSetHomePopup(0);
        powerLocked = (scePowerLock(0) >= 0);
    }
    ~FileOpGuard() {
        // Commit the FAT's cached directory/table writes before power can be cut;
        // otherwise a hard power-off right after "done" can lose the new entries.
        sceIoSync("ms0:", 0);
        sceIoSync("ef0:", 0);
        if (powerLocked) {
            scePowerCancelRequest();
            scePowerUnlock(0);
        }
        pspSetHomePopup(1);
    }
};

// Slightly higher priority while OSK is active (lower number = higher prio)
struct ThreadPrioGuard {
    SceUID th{};
    int old{};
    ThreadPrioGuard(int newPrio = 0x10) {
        th = sceKernelGetThreadId();
        SceKernelThreadInfo ti{}; ti.size = sizeof(ti);
        if (sceKernelReferThreadStatus(th, &ti) >= 0) old = ti.currentPriority;
        sceKernelChangeThreadPriority(th, newPrio);
    }
    ~ThreadPrioGuard() {
        if (old) sceKernelChangeThreadPriority(th, old);
    }
};

#ifdef HAVE_SCEPOWERLOCK
struct PowerLockGuard {
    bool locked = false;
    PowerLockGuard()  { if (scePowerLock(0)   == 0) locked = true; }
    ~PowerLockGuard() { if (locked) scePowerUnlock(0); }
};
#endif

static void sortLikeLegacy(std::vector<GameItem>& v){
    std::sort(v.begin(), v.end(),
              [](const GameItem& a, const GameItem& b){ return a.sortKey > b.sortKey; }); // descending
}

// Case-insensitive A→Z sort of the working list.
// ---------------------------------------------------------------
// Grouped alphabetize
// ---------------------------------------------------------------
// The groups mirror exactly what the row icon shows, so what the user sees in
// the list is what they are reordering. Note that anything whose icon falls back
// to iso.png -- real ISOs and EBOOT folders with an unrecognised CATEGORY -- lands
// in the ISO group, which keeps grouping consistent with the displayed icon.
enum AppGroup {
    AppGroup_Iso      = 0,
    AppGroup_Psx      = 1,
    AppGroup_Homebrew = 2,
    AppGroup_UpdDlc   = 3,   // updates, DLC and TurboGrafx16 data folders
    AppGroup_Count    = 4
};

static int appGroupOfItem(const GameItem& gi) {
    if (gi.kind != GameItem::EBOOT_FOLDER) return AppGroup_Iso;   // ISO/CSO/ZSO/DAX/JSO
    if (gi.isTurboGrafx) return AppGroup_UpdDlc;
    if (gi.isUpdateDlc)  return AppGroup_UpdDlc;

    // Same CATEGORY lookup and per-frame cache the row renderer uses.
    const std::string ebootPath = gi.path + "/EBOOT.PBP";
    std::string category;
    auto it = categoryCache.find(ebootPath);
    if (it != categoryCache.end()) {
        category = it->second;
    } else {
        category = readEbootCategory(ebootPath);
        categoryCache[ebootPath] = category;
    }
    if (category == "ME") return AppGroup_Psx;
    if (category == "MG") return AppGroup_Homebrew;
    return AppGroup_Iso;
}

// Shared so plain and grouped alphabetize order names identically.
static bool appNameLess(const GameItem& a, const GameItem& b, bool byTitle) {
    const std::string& sa = (byTitle && !a.title.empty()) ? a.title : a.label;
    const std::string& sb = (byTitle && !b.title.empty()) ? b.title : b.label;

    int c = strcasecmp(sa.c_str(), sb.c_str());
    if (c != 0) return c < 0;

    int c2 = strcasecmp(a.label.c_str(), b.label.c_str());
    if (c2 != 0) return c2 < 0;
    return a.path < b.path;
}

// Alphabetize within each group, then lay the groups out in the caller's order.
// groupOrder lists AppGroup values best-first; any group missing from it keeps a
// stable position after the ones that are listed.
void sortWorkingListGroupedAlpha(bool byTitle,
                                 const std::vector<int>& groupOrder,
                                 std::vector<GameItem>& workingList,
                                 int& selectedIndex,
                                 int& scrollOffset,
                                 int visibleRows) {
    if (workingList.empty()) return;

    int rank[AppGroup_Count];
    for (int i = 0; i < AppGroup_Count; ++i) rank[i] = AppGroup_Count + i;  // unlisted: stable, after listed
    for (int i = 0; i < (int)groupOrder.size(); ++i) {
        const int g = groupOrder[i];
        if (g >= 0 && g < AppGroup_Count) rank[g] = i;
    }

    std::string keepPath;
    if (selectedIndex >= 0 && selectedIndex < (int)workingList.size())
        keepPath = workingList[selectedIndex].path;

    // Classify once up front rather than inside the comparator, which would
    // otherwise re-hit the CATEGORY cache O(n log n) times.
    std::vector<std::pair<int, const GameItem*>> keyed;
    keyed.reserve(workingList.size());
    for (const auto& gi : workingList) keyed.push_back({ rank[appGroupOfItem(gi)], &gi });

    std::stable_sort(keyed.begin(), keyed.end(),
        [byTitle](const std::pair<int, const GameItem*>& a,
                  const std::pair<int, const GameItem*>& b) {
            if (a.first != b.first) return a.first < b.first;
            return appNameLess(*a.second, *b.second, byTitle);
        });

    std::vector<GameItem> out;
    out.reserve(workingList.size());
    for (const auto& k : keyed) out.push_back(*k.second);
    workingList.swap(out);

    if (!keepPath.empty()) {
        for (int i = 0; i < (int)workingList.size(); ++i) {
            if (workingList[i].path == keepPath) { selectedIndex = i; break; }
        }
        if (selectedIndex < scrollOffset) scrollOffset = selectedIndex;
        if (selectedIndex >= scrollOffset + visibleRows)
            scrollOffset = selectedIndex - visibleRows + 1;
        if (scrollOffset < 0) scrollOffset = 0;
    }
}

void sortWorkingListAlpha(bool byTitle,
                          std::vector<GameItem>& workingList,
                          int& selectedIndex,
                          int& scrollOffset,
                          int visibleRows) {
    if (workingList.empty()) return;

    std::string keepPath;
    if (selectedIndex >= 0 && selectedIndex < (int)workingList.size())
        keepPath = workingList[selectedIndex].path;

    std::stable_sort(workingList.begin(), workingList.end(),
        [byTitle](const GameItem& a, const GameItem& b) { return appNameLess(a, b, byTitle); });

    if (!keepPath.empty()) {
        for (int i = 0; i < (int)workingList.size(); ++i) {
            if (workingList[i].path == keepPath) { selectedIndex = i; break; }
        }
        if (selectedIndex < scrollOffset) scrollOffset = selectedIndex;
        if (selectedIndex >= scrollOffset + visibleRows)
            scrollOffset = selectedIndex - visibleRows + 1;
        if (scrollOffset < 0) scrollOffset = 0;
    }
}

// ---------------------------------------------------------------
// App
// ---------------------------------------------------------------
static const char *gExecPath = nullptr;
static std::string gExecBaseOverride;

static std::string getBaseDir(const char* execPath) {
    if (!execPath) return std::string("ms0:/");
    std::string p(execPath);
    size_t pos = p.find_last_of("/\\");
    if (pos == std::string::npos) return p + "/";
    return p.substr(0, pos + 1);
}

static std::string currentExecBaseDir() {
    if (!gExecBaseOverride.empty()) return gExecBaseOverride;
    return getBaseDir(gExecPath);
}

static void setExecBaseOverrideFromAppDir(const std::string& appDir) {
    if (appDir.empty()) return;
    std::string norm = appDir;
    if (norm.back() != '/') norm.push_back('/');
    gExecBaseOverride = norm;
}

static void setExecBaseOverrideFromAnimRoot(const std::string& animRoot) {
    if (animRoot.empty()) return;
    std::string resDir = parentOf(animRoot);
    std::string appDir = parentOf(resDir);
    setExecBaseOverrideFromAppDir(appDir);
}

static bool remapResourcePathUnderFolder(std::string& path, std::string from, std::string to) {
    while (!from.empty() && from.back() == '/') from.pop_back();
    while (!to.empty() && to.back() == '/') to.pop_back();
    if (from.empty() || to.empty() || path.size() < from.size()) return false;
    if (strncasecmp(path.c_str(), from.c_str(), from.size()) != 0) return false;
    if (path.size() > from.size() && path[from.size()] != '/') return false;
    path.replace(0, from.size(), to);
    return true;
}

// Category sorting/prefix changes rename ancestor folders of the running app.
// Keep resource paths current at the point of rename; a later home load must
// not depend on USB's directory search to rediscover where the app moved.
static void remapExecResourcesForFolderRename(const std::string& from, const std::string& to) {
    std::string base = currentExecBaseDir();
    if (!remapResourcePathUnderFolder(base, from, to)) return;
    setExecBaseOverrideFromAppDir(base);
    for (auto& entry : gHomeAnimEntries) remapResourcePathUnderFolder(entry.dir, from, to);
    for (auto& frame : gHomeAnimStreamInfo) remapResourcePathUnderFolder(frame.path, from, to);
    for (auto& dir : gPopAnimDirs) remapResourcePathUnderFolder(dir, from, to);
    remapResourcePathUnderFolder(gPopAnimLoadedDir, from, to);
    gHomeAnimRetryAtUs = 0;
}

static void disableHomeAnimationForUsb() {
    suspendHomeAnimation();
    // Keep entries but prevent auto-start so UI shows "Loading..."
    gHomeAnimPaused = true;
    gHomeAnimDeferFrames = -1;
}

static void reloadHomeAnimationsForExec() {
    gHomeAnimPaused = false;
    gHomeAnimDeferFrames = 0;
    std::string baseDir = currentExecBaseDir();
    std::string animRoot = baseDir + "resources/animations";
    if (dirExists(animRoot)) {
        initHomeAnimations(animRoot);
        setExecBaseOverrideFromAnimRoot(animRoot);
        return;
    }

    // If the app folder was renamed, recursively search <dev>/PSP/GAME for a folder with our resources.
    auto isAnimRootMatch = [&](const std::string& candidate)->bool{
        std::string candAnim = joinDirFile(candidate, "resources/animations");
        if (!dirExists(candAnim)) return false;
        if (!pathExists(joinDirFile(candidate, "EBOOT.PBP"))) return false;
        if (!pathExists(joinDirFile(candidate, "resources/bkg.png"))) return false;
        return true;
    };

    std::string devRoot;
    if (baseDir.size() >= 4 && baseDir[3] == ':') {
        devRoot = baseDir.substr(0, (baseDir.size() >= 5 && baseDir[4] == '/') ? 5 : 4);
        if (devRoot.size() == 4) devRoot.push_back('/');
    }
    std::string searchRoot = devRoot.empty() ? std::string() : (devRoot + "PSP/GAME");
    std::string foundAnimRoot;
    if (!searchRoot.empty() && dirExists(searchRoot)) {
        std::vector<std::string> stack;
        stack.push_back(searchRoot);
        while (!stack.empty() && foundAnimRoot.empty()) {
            std::string dir = stack.back();
            stack.pop_back();
            forEachEntry(dir, [&](const SceIoDirent& e){
                if (!FIO_S_ISDIR(e.d_stat.st_mode) || !foundAnimRoot.empty()) return;
                std::string candidate = joinDirFile(dir, e.d_name);
                if (isAnimRootMatch(candidate)) {
                    foundAnimRoot = joinDirFile(candidate, "resources/animations");
                    return;
                }
                stack.push_back(candidate);
            });
        }
    }

    if (!foundAnimRoot.empty()) {
        initHomeAnimations(foundAnimRoot);
        setExecBaseOverrideFromAnimRoot(foundAnimRoot);
        return;
    }

    // Fallback: leave entries as-is so UI stays in "Loading..." state.
}

// -------- Word wrap for modal text (UTF-8 aware) --------
// Breaks at spaces and '\n'. Translated text may be CJK, which has no spaces, so
// each CJK / kana / Hangul / full-width character is also a break point (and is
// joined to its neighbours without a space); closing punctuation stays with the
// character before it. Plain ASCII text wraps exactly as the old space-only code.
static uint32_t kfeUiUtf8Decode(const char* p, size_t& len) {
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
        if ((cc & 0xC0) != 0x80) return c;
        cp = (cp << 6) | (cc & 0x3F);
    }
    len = (size_t)n + 1;
    return cp;
}
static bool kfeUiIsWideCp(uint32_t cp) {
    return (cp >= 0x1100 && cp <= 0x11FF) || (cp >= 0x2E80 && cp <= 0x9FFF) ||
           (cp >= 0xAC00 && cp <= 0xD7AF) || (cp >= 0xF900 && cp <= 0xFAFF) ||
           (cp >= 0xFF00 && cp <= 0xFF60) || (cp >= 0xFFE0 && cp <= 0xFFE6);
}
static bool kfeUiNoBreakBefore(uint32_t cp) {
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
// Opening brackets/quotes (and the full-width colon of "例：") must not end a
// line: they stay with whatever follows.
static bool kfeUiNoBreakAfter(uint32_t cp) {
    switch (cp) {
        case 0x300C: case 0x300E: case 0x3010: case 0x3008: case 0x300A:  // 「『【〈《
        case 0xFF08: case 0x201C: case 0x2018:                              // （ “ ‘
        case 0xFF1A:                                                        // ：
            return true;
        default:
            return false;
    }
}
static float kfeUiMeasureText(intraFont* font, float size, const char* s) {
    if (!s) return 0.0f;
    if (!font) return (float)(strlen(s) * 8) * size;
    intraFontSetStyle(font, size, COLOR_WHITE, 0, 0.f, INTRAFONT_ALIGN_LEFT);
    return intraFontMeasureText(font, s);
}
static void kfeWrapUiText(intraFont* font, float size, const char* text, int maxW,
                          std::vector<std::string>& out) {
    out.clear();
    if (!text || !*text) return;
    const char* p = text;
    std::string line;
    while (*p) {
        if (*p == '\n') {
            out.push_back(line);
            line.clear();
            ++p;
            continue;
        }
        while (*p == ' ') ++p;
        if (!*p) break;
        const char* start = p;
        size_t clen = 1;
        for (;;) {
            uint32_t lastCp = 0;
            const uint32_t first = kfeUiUtf8Decode(p, clen);
            if (kfeUiIsWideCp(first)) {
                lastCp = first;
                p += clen;                   // a wide character is a word by itself
            } else {
                while (*p && *p != ' ' && *p != '\n') {
                    const uint32_t cp = kfeUiUtf8Decode(p, clen);
                    if (kfeUiIsWideCp(cp)) break;
                    lastCp = cp;
                    p += clen;
                }
            }
            while (*p && *p != ' ' && *p != '\n') {
                const uint32_t cp = kfeUiUtf8Decode(p, clen);
                if (!kfeUiNoBreakBefore(cp)) break;
                lastCp = cp;
                p += clen;                   // keep closing punctuation attached
            }
            // An opening bracket ends the unit: pull in what follows it.
            if (*p && *p != ' ' && *p != '\n' && kfeUiNoBreakAfter(lastCp)) continue;
            break;
        }
        std::string word(start, p);
        // Glued to the previous word when nothing separated them (a CJK boundary).
        const bool glue = (start > text && start[-1] != ' ' && start[-1] != '\n');

        std::string candidate = line.empty() ? word : (line + (glue ? "" : " ") + word);
        float w = kfeUiMeasureText(font, size, candidate.c_str());
        // Hanging punctuation: a full-width closing mark (」。、 etc.) at the end of
        // a line is half blank, so only its inked half has to fit.
        if (w > (float)maxW && !candidate.empty()) {
            size_t lastPos = candidate.size() - 1;
            while (lastPos > 0 && (((unsigned char)candidate[lastPos]) & 0xC0) == 0x80) --lastPos;
            size_t lastLen = 1;
            const uint32_t lastCp = kfeUiUtf8Decode(candidate.c_str() + lastPos, lastLen);
            if (kfeUiIsWideCp(lastCp) && kfeUiNoBreakBefore(lastCp))
                w -= kfeUiMeasureText(font, size, candidate.c_str() + lastPos) * 0.5f;
        }
        if (w <= (float)maxW || line.empty()) {
            line = candidate;
        } else {
            out.push_back(line);
            line = word;
        }
    }
    if (!line.empty()) out.push_back(line);
}

// -------- Simple File Ops Menu (modal) --------
struct FileOpsItem { const char* label; bool disabled; };

class FileOpsMenu {
public:
    FileOpsMenu(const char* title, const std::vector<FileOpsItem>& items,
                int screenW, int screenH, int w, int h, int spacingReduction = 0)
    : _title(title ? title : ""), _items(items), _screenW(screenW), _screenH(screenH) {
        _w = w; _h = h; _x = (_screenW - _w)/2; _y = (_screenH - _h)/2;
        _spacingReduction = spacingReduction;
        if (!_items.empty() && _items[_sel].disabled) {
            for (int i = 0; i < (int)_items.size(); ++i) {
                if (!_items[i].disabled) { _sel = i; break; }
            }
        }
    }
    void primeButtons(unsigned buttons) { _lastButtons = buttons; }
    
    bool update() {
        if (!_visible) return false;
        const KfePad kp = kfePollPad();
        unsigned pressed = kp.pressed;
        _lastButtons = kp.buttons;

        if (pressed & PSP_CTRL_UP) {
            do { _sel = (_sel + (int)_items.size() - 1) % (int)_items.size(); } while (_items[_sel].disabled && _hasEnabled());
        } else if (pressed & PSP_CTRL_DOWN) {
            do { _sel = (_sel + 1) % (int)_items.size(); } while (_items[_sel].disabled && _hasEnabled());
        } else if (pressed & PSP_CTRL_CIRCLE) {
            _choice = -1; _visible = false;
        } else if (pressed & PSP_CTRL_CROSS) {
            if (!_items[_sel].disabled) { _choice = _sel; _visible = false; }
        }
        return _visible;
    }

    void render(intraFont* font) {
        if (!_visible) return;

        sceGuDisable(GU_DEPTH_TEST);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
        _rect(0, 0, _screenW, _screenH, 0x88000000);

        const unsigned COLOR_PANEL  = 0xD0303030;
        const unsigned COLOR_BORDER = 0xFFFFFFFF;
        const unsigned COLOR_GLOW   = 0x80FFFFFF;
        if (font && !_fitDone) _fit(font);
        _rect(_x-1, _y-1, _w+2, _h+2, COLOR_BORDER);
        _rect(_x,   _y,   _w,   _h,   COLOR_PANEL);

        if (font) {
            const int textOffsetY = 4;
            const int titleOffsetY = 2;
            const int controlsOffsetY = 0;
            const int padX = 10;
            const float titleScale = 0.9f * _titleFit;
            const float itemScale  = 0.8f * _itemFit;

            // Title
            const int titleY = _y + 12 + textOffsetY + titleOffsetY;
            intraFontSetStyle(font, titleScale, COLOR_WHITE, 0, 0.f, INTRAFONT_ALIGN_LEFT);
            intraFontPrint(font, (float)(_x + padX), (float)titleY, _title.c_str());

            // Divider directly under the title (no subtitle block).
            const int hrY = titleY + 12 - _spacingReduction;
            _hFadeLine(_x + padX, hrY, _w - (padX * 2), 1, 0x90, 16, 0x00C0C0C0);

            const int startY = hrY + 23 - _spacingReduction;
            const int lineH  = 18;
            for (int i = 0; i < (int)_items.size(); ++i) {
                bool sel = (i == _sel);
                unsigned col = _items[i].disabled ? COLOR_GRAY : COLOR_WHITE;
                unsigned shadow = (sel && !_items[i].disabled) ? COLOR_GLOW : 0;
                intraFontSetStyle(font, itemScale, col, shadow, 0.f, INTRAFONT_ALIGN_LEFT);
                float itemY = (float)(startY + i*lineH);
                intraFontPrint(font, (float)(_x + 16), itemY, _items[i].label);
                if (sel && !_items[i].disabled) {
                    intraFontPrint(font, (float)(_x + 17), itemY, _items[i].label);
                }
            }

            // Controls
            const float iconH = 15.0f;
            const float controlsY = (float)(_y + _h - 18 + textOffsetY + controlsOffsetY);
            const float controlsTextY = controlsY + 1.0f;
            float cx = (float)(_x + padX);
            _drawTextureScaled(okIconTexture, cx, controlsY - 11.0f, iconH, 0xFFFFFFFF);
            cx += iconH + 6.0f;
            const float ctrlScale = 0.7f * _ctrlFit;
            intraFontSetStyle(font, ctrlScale, 0xFFBBBBBB, 0, 0.f, INTRAFONT_ALIGN_LEFT);
            const char* selectLabel = TR("common_select", "Select");
            intraFontPrint(font, cx - 2.0f, controlsTextY, selectLabel);
            cx += _measureText(font, ctrlScale, selectLabel) + 12.0f;
            _drawTextureScaled(circleIconTexture, cx, controlsY - 11.0f, iconH, 0xFFFFFFFF);
            cx += iconH + 6.0f;
            intraFontSetStyle(font, ctrlScale, 0xFFBBBBBB, 0, 0.f, INTRAFONT_ALIGN_LEFT);
            intraFontPrint(font, cx - 2.0f, controlsTextY, TR("common_close", "Close"));
        }
    }

    bool visible() const { return _visible; }
    int  choice()  const { return _choice; }

private:
    static void _rect(int x, int y, int w, int h, unsigned color) {
        struct V { unsigned color; short x,y,z; };
        V* v = (V*)sceGuGetMemory(2*sizeof(V));
        v[0] = { color, (short)x, (short)y, 0 };
        v[1] = { color, (short)(x+w), (short)(y+h), 0 };
        sceGuDisable(GU_TEXTURE_2D);
        sceGuShadeModel(GU_FLAT);
        sceGuAmbientColor(0xFFFFFFFF);
        sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, v);
    }
    bool _hasEnabled() const {
        for (auto& it : _items) if (!it.disabled) return true;
        return false;
    }

    static float _measureText(intraFont* font, float size, const char* s) {
        if (!s) return 0.0f;
        if (!font) return (float)(strlen(s) * 8) * size;
        intraFontSetStyle(font, size, COLOR_WHITE, 0, 0.f, INTRAFONT_ALIGN_LEFT);
        return intraFontMeasureText(font, s);
    }
    static void _drawTextureScaled(Texture* t, float x, float y, float targetH, unsigned color) {
        // Whole-pixel position: a nearest-filtered sprite at a fractional x/y
        // samples one texel outside the image, so an icon's edge column showed up
        // on its other side.
        x = floorf(x + 0.5f); y = floorf(y + 0.5f);
        if (!t || !t->data || targetH <= 0.0f) return;
        const int w = t->width;
        const int h = t->height;
        const int tbw = t->stride;
        if (w <= 0 || h <= 0) return;
        int th = 1; while (th < h) th <<= 1;
        float s = targetH / (float)h;
        float dw = (float)w * s;
        float dh = targetH;

        sceKernelDcacheWritebackRange(t->data, tbw * h * 4);
        sceGuTexFlush();
        sceGuTexMode(GU_PSM_8888, 0, 0, GU_FALSE);
        sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
        sceGuTexImage(0, tbw, th, tbw, t->data);
        sceGuTexFilter(GU_NEAREST, GU_NEAREST);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        sceGuEnable(GU_TEXTURE_2D);

        struct V { float u, v; unsigned color; float x, y, z; };
        V* vtx = (V*)sceGuGetMemory(2 * sizeof(V));
        vtx[0].u = 0.0f;         vtx[0].v = 0.0f;
        vtx[0].x = x;            vtx[0].y = y;            vtx[0].z = 0.0f; vtx[0].color = color;
        vtx[1].u = (float)w;     vtx[1].v = (float)h;
        vtx[1].x = x + dw;       vtx[1].y = y + dh;       vtx[1].z = 0.0f; vtx[1].color = color;
        sceGuDrawArray(GU_SPRITES, GU_TEXTURE_32BITF | GU_COLOR_8888 |
                                  GU_VERTEX_32BITF  | GU_TRANSFORM_2D, 2, nullptr, vtx);
        sceGuDisable(GU_TEXTURE_2D);
    }
    static void _hFadeLine(int x, int y, int w, int h, uint8_t midAlpha, int fadePx, uint32_t rgb) {
        if (w <= 0 || h <= 0) return;
        if (fadePx * 2 > w) fadePx = w / 2;
        if (fadePx < 1) fadePx = 1;

        const int steps = 6;
        auto colWithAlpha = [&](uint8_t a)->unsigned { return (unsigned(a) << 24) | (rgb & 0x00FFFFFF); };

        for (int i = 0; i < steps; ++i) {
            int x0 = x + (fadePx * i) / steps;
            int x1 = x + (fadePx * (i + 1)) / steps;
            int segW = x1 - x0;
            if (segW <= 0) continue;
            uint8_t a = (uint8_t)((midAlpha * (i + 1)) / steps);
            _rect(x0, y, segW, h, colWithAlpha(a));
        }

        int midW = w - (fadePx * 2);
        if (midW > 0) _rect(x + fadePx, y, midW, h, colWithAlpha(midAlpha));

        for (int i = 0; i < steps; ++i) {
            int x0 = x + w - fadePx + (fadePx * i) / steps;
            int x1 = x + w - fadePx + (fadePx * (i + 1)) / steps;
            int segW = x1 - x0;
            if (segW <= 0) continue;
            uint8_t a = (uint8_t)((midAlpha * (steps - i)) / steps);
            _rect(x0, y, segW, h, colWithAlpha(a));
        }
    }

    // Once per menu: widen (centered) so the title, every item and the
    // controls row fit; past the screen width, shrink the offending text.
    void _fit(intraFont* font) {
        _fitDone = true;
        const float padX = 10.0f, margin = 8.0f;
        const float titleW = _measureText(font, 0.9f, _title.c_str()) + padX * 2.0f;
        float itemsW = 0.0f;
        for (const auto& it : _items) {
            float w = _measureText(font, 0.8f, it.label) + 1.0f;
            if (w > itemsW) itemsW = w;
        }
        itemsW += 16.0f + padX;
        const float ctrlW = padX + (15.0f + 6.0f - 2.0f) + _measureText(font, 0.7f, TR("common_select", "Select"))
                          + 12.0f + (15.0f + 6.0f - 2.0f) + _measureText(font, 0.7f, TR("common_close", "Close")) + padX;
        float need = titleW;
        if (itemsW > need) need = itemsW;
        if (ctrlW > need) need = ctrlW;
        const float maxW = (float)_screenW - margin * 2.0f;
        if (need > (float)_w) {
            _w = (int)(need < maxW ? need + 0.999f : maxW);
            _x = (_screenW - _w) / 2;
        }
        const float avail = (float)_w;
        if (titleW > avail) _titleFit = (avail - padX * 2.0f) / (titleW - padX * 2.0f);
        if (itemsW > avail) _itemFit  = (avail - 16.0f - padX) / (itemsW - 16.0f - padX);
        if (ctrlW  > avail) _ctrlFit  = avail / ctrlW;
    }

    std::string _title;
    std::vector<FileOpsItem> _items;
    int _screenW{}, _screenH{};
    bool _fitDone = false;
    float _titleFit = 1.0f, _itemFit = 1.0f, _ctrlFit = 1.0f;
    int _spacingReduction = 0;
    int _x{}, _y{}, _w{}, _h{};
    int _sel = 0;
    bool _visible = true;
    int  _choice  = -1;
    unsigned _lastButtons = 0;
};
// -----------------------------------------------

// -------- Grouped Alphabetize (modal: reorder the app groups, then sort) --------
// Rows carry one or two icons and are reordered in place with Pick Up/Drop, the
// same interaction the categories and app sorting screens use, down to the gold
// pick glow. Geometry for the rows deliberately matches the app list: 0.5 text
// scale, 15px icons, 4px between icon and label.
struct GroupedAlphaRow {
    int         group;      // AppGroup value
    const char* label;
    Texture**   icon;       // pointer-to-global: textures load after this is built
    Texture**   icon2;      // optional second icon, drawn right of the first
    const char* sep;        // text drawn between the two icons, e.g. "/"
    float       iconDY;     // per-row nudge for the icon group (negative = up), to
                            // optically seat an icon against its label. Moving the
                            // icon rather than the text keeps every label on the
                            // same baseline across rows.
};

class GroupedAlphaMenu {
public:
    GroupedAlphaMenu(const std::vector<GroupedAlphaRow>& rows, int screenW, int screenH)
    : _rows(rows), _screenW(screenW), _screenH(screenH) {
        _w = 364; _h = 178;   // wide enough for the full control row
        _x = (_screenW - _w)/2; _y = (_screenH - _h)/2;
    }

    void primeButtons(unsigned buttons) { _lastButtons = buttons; }

    // false once dismissed; accepted() then says whether to sort.
    bool update() {
        if (!_visible) return false;
        const KfePad kp = kfePollPad();
        unsigned pressed = kp.pressed;
        _lastButtons = kp.buttons;

        const int n = (int)_rows.size();
        if (n <= 0) { _visible = false; return false; }

        if (pressed & PSP_CTRL_UP) {
            const int dst = (_sel + n - 1) % n;
            if (_picked) std::swap(_rows[_sel], _rows[dst]);
            _sel = dst;
        } else if (pressed & PSP_CTRL_DOWN) {
            const int dst = (_sel + 1) % n;
            if (_picked) std::swap(_rows[_sel], _rows[dst]);
            _sel = dst;
        } else if (pressed & PSP_CTRL_CROSS) {
            _picked = !_picked;              // Pick Up / Drop
        } else if (pressed & PSP_CTRL_START) {
            _accepted = true; _visible = false;
        } else if (pressed & PSP_CTRL_CIRCLE) {
            _accepted = false; _visible = false;
        }
        return _visible;
    }

    bool visible()  const { return _visible; }
    bool accepted() const { return _accepted; }

    // Group values in the order the user arranged them.
    std::vector<int> order() const {
        std::vector<int> o;
        o.reserve(_rows.size());
        for (const auto& r : _rows) o.push_back(r.group);
        return o;
    }

    void render(intraFont* font) {
        if (!_visible) return;

        const unsigned COLOR_PANEL  = 0xD0303030;
        const unsigned COLOR_BORDER = 0xFFFFFFFF;
        const unsigned COLOR_DESC   = 0xFFBBBBBB;
        const unsigned COLOR_PICKED = 0xFF8CE8FE;   // gold, as on the sorting screens

        const int   textOffsetY = 4;
        const int   padX        = 10;
        const float titleScale  = 0.9f;
        const float descScale   = 0.7f;
        const float rowScale    = 0.7f;   // app list is 0.5, which reads small in a modal;
                                          // 0.7 matches the subtitle and clears the 18px row pitch
        const float rowIconH    = 15.0f;  // same as the app list
        const float iconTextGap = 6.0f;   // app list uses 4; a touch more room here
        const float lineH       = 18.0f;

        const char* kSubtitle =
            TR("ty_grouped_alpha_desc", "Re-order the app groupings below to sort the groups of alphabetized apps in the defined order.");
        const char* kTitle      = TR("ty_grouped_alphabetize", "Grouped Alphabetize");
        const char* kPickLabel  = TR("ty_pick_up_drop", "Pick Up/Drop");
        const char* kAlphaLabel = TR("ty_alphabetize", "Alphabetize");
        const char* kCloseLabel = TR("common_close", "Close");

        // Related text shares one size: the smallest "|0.9" multiplier in its
        // group (translation files) applies to the whole group.
        KfeTextScaleBypass groupSizes;
        float rowsMin = 1.0f;
        for (const auto& r : _rows) rowsMin = std::min(rowsMin, kfeTextScaleFor(r.label));
        const float rowTextScale  = rowScale * rowsMin;
        const float keyTextScale  = 0.7f * kfeTextScaleMin({kPickLabel, kAlphaLabel, kCloseLabel});
        const float titleTextScale = titleScale * kfeTextScaleFor(kTitle);
        const float descTextScale = descScale * kfeTextScaleFor(kSubtitle);

        const float kSepPad  = 2.0f;   // around the "/" between the two icons
        auto sepWidth = [&](const GroupedAlphaRow& r)->float {
            if (!r.icon2) return 0.0f;
            const char* sp = r.sep ? r.sep : "/";
            return kSepPad + _measureTextG(font, rowScale, sp) + kSepPad;
        };
        auto groupWidth = [&](const GroupedAlphaRow& r)->float {
            float w = _iconWidth(r.icon, rowIconH);
            if (r.icon2) w += sepWidth(r) + _iconWidth(r.icon2, rowIconH);
            return w;
        };

        // Measure before drawing so the panel is sized to the wrapped subtitle
        // rather than a guess -- otherwise an extra wrapped line pushes the rows
        // down into the control strip.
        // Layout is measured once, not every frame. Wrapping the subtitle alone costs
        // one intraFontMeasureText per word, and re-doing it (plus the slot widths and
        // the control labels) each frame is what dragged the modal well below the
        // frame rate of the list behind it -- slow enough that a quick tap could land
        // entirely between two polls and never register as an edge.
        const int descLineH = (int)(22.0f * descTextScale + 0.5f);
        if (font && !_layoutReady) {
            // Widen the panel (never narrow it) when the title, the control row or
            // a row label needs more room than the default -- translations run
            // longer than English, which fits the default width as before.
            _kwPick  = _measureTextG(font, keyTextScale, kPickLabel);
            _kwAlpha = _measureTextG(font, keyTextScale, kAlphaLabel);
            _kwClose = _measureTextG(font, keyTextScale, kCloseLabel);
            auto keyW = [](Texture* tex, float texH, float textW)->float {
                float tw = 0.0f;
                if (tex && tex->data && tex->height > 0)
                    tw = (float)tex->width * (texH / (float)tex->height);
                return tw + 6.0f + textW + 10.0f;
            };
            float needW = padX + keyW(okIconTexture, 15.0f, _kwPick)
                               + keyW(startIconTexture, 18.0f, _kwAlpha)
                               + keyW(circleIconTexture, 15.0f, _kwClose) - 10.0f + padX;
            needW = std::max(needW, padX + _measureTextG(font, titleTextScale, kTitle) + padX);
            if (_slotW <= 0.0f) {
                for (const auto& r : _rows) _slotW = std::max(_slotW, groupWidth(r));
            }
            for (const auto& r : _rows) {
                needW = std::max(needW, 16.0f + _slotW + iconTextGap
                                        + _measureTextG(font, rowTextScale, r.label) + padX);
            }
            const int maxW = _screenW - 8;
            const int want = std::min((int)(needW + 0.99f), maxW);
            if (want > _w) { _w = want; _x = (_screenW - _w) / 2; }

            _wrapTextG(font, descTextScale, kSubtitle, _w - (padX * 2), _descLines);
            _layoutReady = true;
        }
        const std::vector<std::string>& descLines = _descLines;
        const int nDesc = descLines.empty() ? 2 : (int)descLines.size();

        // The rows sit a few px further below the divider. The nudge is part of the
        // layout maths rather than draw-only, so everything below shifts with it and
        // the same padding is kept after the last row -- the panel grows by 5px.
        const int kRowsNudgeY  = 5;
        const int descTopRel   = 30 + textOffsetY;
        const int descBotRel   = descTopRel + nDesc * descLineH;
        const int rowsTopRel   = descBotRel + 12 + kRowsNudgeY;
        const int rowsBotRel   = rowsTopRel + (int)_rows.size() * (int)lineH;
        const int controlsRel  = rowsBotRel + 12;
        _h = controlsRel + 10;
        _y = (_screenH - _h) / 2;

        sceGuDisable(GU_DEPTH_TEST);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
        _rect(0, 0, _screenW, _screenH, 0x88000000);
        _rect(_x-1, _y-1, _w+2, _h+2, COLOR_BORDER);
        _rect(_x,   _y,   _w,   _h,   COLOR_PANEL);
        if (!font) return;

        // Divider
        _hFadeLineG(_x + padX, _y + descBotRel - 5, _w - (padX * 2), 1, 0x90, 16, 0x00C0C0C0);

        // Rows. Icons keep their app-list size (15px tall, native aspect, so ps1 is
        // 18 wide), which makes the groups different widths -- the two-icon row most
        // of all. Each group is therefore centred on a shared axis and the gap to the
        // text absorbs the difference, so every label starts at the same x.
        const float iconX    = (float)(_x + 16);
        // Carried from the texture pass into the text pass below.
        unsigned rowCol[8] = {0}, rowShadow[8] = {0};
        float rowSepX[8], rowIconYs[8] = {0};
        for (int i = 0; i < 8; ++i) rowSepX[i] = -1.0f;
        if (_slotW <= 0.0f) {
            for (const auto& r : _rows) {
                const float w = groupWidth(r);
                if (w > _slotW) _slotW = w;
            }
        }
        const float slotW = _slotW;          // max over rows, so reordering cannot change it
        const float textX = iconX + slotW + iconTextGap;

        for (int i = 0; i < (int)_rows.size(); ++i) {
            const bool sel    = (i == _sel);
            const bool picked = sel && _picked;
            const float rowY  = (float)(_y + rowsTopRel) + i * lineH;

            // Same treatment as a selected row on the app listing screens -- the glow
            // carries the colour, white when selected and gold once picked up -- but
            // the knocked-out label takes the panel's own grey rather than black.
            // Derived from COLOR_PANEL (forced opaque) so the two stay in step.
            const unsigned COLOR_PANEL_TEXT = (COLOR_PANEL & 0x00FFFFFF) | 0xFF000000;
            unsigned col    = sel ? COLOR_PANEL_TEXT : COLOR_WHITE;
            unsigned shadow = sel ? COLOR_WHITE : 0;
            if (picked) shadow = COLOR_PICKED;

            const float w1 = _iconWidth(_rows[i].icon, rowIconH);
            const float w2 = _rows[i].icon2 ? _iconWidth(_rows[i].icon2, rowIconH) : 0.0f;
            const float gx = iconX + (slotW - groupWidth(_rows[i])) * 0.5f;

            // The icon group -- both icons and the "/" between them -- always draws
            // at its natural colour with no glow. Tinting it with the row colour
            // would modulate gold over the artwork when a row is picked up; only
            // the label should react to selection.
            const float iconY = rowY + _rows[i].iconDY;
            _drawRowIcon(_rows[i].icon, gx, iconY, rowIconH, COLOR_WHITE);
            if (w2 > 0.0f)
                _drawRowIcon(_rows[i].icon2, gx + w1 + sepWidth(_rows[i]), iconY, rowIconH, COLOR_WHITE);

            if (i < 8) {
                rowCol[i]    = col;
                rowShadow[i] = shadow;
                rowSepX[i]   = (w2 > 0.0f) ? (gx + w1 + kSepPad) : -1.0f;
                rowIconYs[i] = iconY;
            }
        }

        // Controls
        const float controlsY     = (float)(_y + controlsRel);
        const float controlsTextY = controlsY + 1.0f;
        struct KeyText { const char* label; float x; };
        KeyText keyText[3];
        {
            float cx = (float)(_x + padX);
            auto keyIcon = [&](Texture* tex, const char* label, float texH, float* cachedW, int idx) {
                _drawTextureScaledG(tex, cx, controlsY - 11.0f, texH, 0xFFFFFFFF);
                float tw = 0.0f;
                if (tex && tex->data && tex->height > 0)
                    tw = (float)tex->width * (texH / (float)tex->height);
                cx += tw + 6.0f;
                keyText[idx] = { label, cx - 2.0f };
                if (*cachedW <= 0.0f) *cachedW = _measureTextG(font, keyTextScale, label);
                cx += *cachedW + 10.0f;
            };
            keyIcon(okIconTexture,     kPickLabel,  15.0f, &_kwPick,  0);
            keyIcon(startIconTexture,  kAlphaLabel, 18.0f, &_kwAlpha, 1);
            keyIcon(circleIconTexture, kCloseLabel, 15.0f, &_kwClose, 2);
        }

        // ---- text pass -----------------------------------------------------
        // Every texture is drawn above, so the font atlas is bound exactly once
        // here. Interleaving them re-activated the font up to eight times a frame,
        // which is what held the modal at ~14fps against the list's 60 -- slow
        // enough that a quick tap fell between two polls and was never seen.
        intraFontActivate(font);

        intraFontSetStyle(font, titleTextScale, COLOR_WHITE, 0, 0.f, INTRAFONT_ALIGN_LEFT);
        intraFontPrint(font, (float)(_x + padX), (float)(_y + 12 + textOffsetY + 2),
                       kTitle);

        int descY = _y + descTopRel;
        intraFontSetStyle(font, descTextScale, COLOR_DESC, 0, 0.f, INTRAFONT_ALIGN_LEFT);
        for (const auto& line : descLines) {
            intraFontPrint(font, (float)(_x + padX), (float)descY, line.c_str());
            descY += descLineH;
        }

        for (int i = 0; i < (int)_rows.size() && i < 8; ++i) {
            const float rowY = (float)(_y + rowsTopRel) + i * lineH;
            if (rowSepX[i] >= 0.0f) {
                const char* sp = _rows[i].sep ? _rows[i].sep : "/";
                intraFontSetStyle(font, rowScale, COLOR_WHITE, 0, 0.f, INTRAFONT_ALIGN_LEFT);
                intraFontPrint(font, rowSepX[i], rowIconYs[i], sp);
            }
            intraFontSetStyle(font, rowTextScale, rowCol[i], rowShadow[i], 0.f, INTRAFONT_ALIGN_LEFT);
            intraFontPrint(font, textX, rowY, _rows[i].label);
        }

        intraFontSetStyle(font, keyTextScale, 0xFFBBBBBB, 0, 0.f, INTRAFONT_ALIGN_LEFT);
        for (int k = 0; k < 3; ++k)
            intraFontPrint(font, keyText[k].x, controlsTextY, keyText[k].label);
    }

private:
    static float _iconWidth(Texture** slot, float h) {
        Texture* t = slot ? *slot : nullptr;
        if (!t || !t->data || t->height <= 0) return 0.0f;
        return (float)t->width * (h / (float)t->height);
    }
    static void _drawRowIcon(Texture** slot, float x, float baselineY, float h, unsigned col) {
        Texture* t = slot ? *slot : nullptr;
        if (!t || !t->data || t->height <= 0) return;
        // baselineY is a text baseline; lift the icon to sit centred on the row.
        _drawTextureScaledG(t, x, baselineY - h + 3.0f, h, col);
    }

    static void _rect(int x, int y, int w, int h, unsigned color) {
        struct V { unsigned color; short x,y,z; };
        V* v = (V*)sceGuGetMemory(2*sizeof(V));
        v[0] = { color, (short)x, (short)y, 0 };
        v[1] = { color, (short)(x+w), (short)(y+h), 0 };
        sceGuDisable(GU_TEXTURE_2D);
        sceGuShadeModel(GU_FLAT);
        sceGuAmbientColor(0xFFFFFFFF);
        sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, v);
    }

    static float _measureTextG(intraFont* font, float size, const char* s) {
        if (!s) return 0.0f;
        if (!font) return (float)(strlen(s) * 8) * size;
        intraFontSetStyle(font, size, COLOR_WHITE, 0, 0.f, INTRAFONT_ALIGN_LEFT);
        return intraFontMeasureText(font, s);
    }

    static void _wrapTextG(intraFont* font, float scale, const char* text, int maxW,
                           std::vector<std::string>& out) {
        kfeWrapUiText(font, scale, text, maxW, out);
    }

    static void _drawTextureScaledG(Texture* t, float x, float y, float targetH, unsigned color) {
        // Whole-pixel position: a nearest-filtered sprite at a fractional x/y
        // samples one texel outside the image, so an icon's edge column showed up
        // on its other side.
        x = floorf(x + 0.5f); y = floorf(y + 0.5f);
        if (!t || !t->data || targetH <= 0.0f) return;
        const int w = t->width, h = t->height, tbw = t->stride;
        if (w <= 0 || h <= 0) return;
        int th = 1; while (th < h) th <<= 1;
        const float s = targetH / (float)h;
        const float dw = (float)w * s, dh = targetH;

        sceKernelDcacheWritebackRange(t->data, tbw * h * 4);
        sceGuTexFlush();
        sceGuTexMode(GU_PSM_8888, 0, 0, GU_FALSE);
        sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
        sceGuTexImage(0, tbw, th, tbw, t->data);
        sceGuTexFilter(GU_LINEAR, GU_LINEAR);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        sceGuEnable(GU_TEXTURE_2D);

        struct V { float u, v; unsigned color; float x, y, z; };
        V* vtx = (V*)sceGuGetMemory(2 * sizeof(V));
        vtx[0] = { 0.0f, 0.0f, color, x, y, 0.0f };
        vtx[1] = { (float)w, (float)h, color, x + dw, y + dh, 0.0f };
        sceGuDrawArray(GU_SPRITES, GU_TEXTURE_32BITF | GU_COLOR_8888 |
                                  GU_VERTEX_32BITF  | GU_TRANSFORM_2D, 2, nullptr, vtx);
        sceGuDisable(GU_TEXTURE_2D);
    }

    static void _hFadeLineG(int x, int y, int w, int h, uint8_t midAlpha, int fadePx, uint32_t rgb) {
        if (w <= 0 || h <= 0) return;
        if (fadePx * 2 > w) fadePx = w / 2;
        if (fadePx < 1) fadePx = 1;
        const int steps = 6;
        auto colWithAlpha = [&](uint8_t a)->unsigned { return (unsigned(a) << 24) | (rgb & 0x00FFFFFF); };
        for (int i = 0; i < steps; ++i) {
            int x0 = x + (fadePx * i) / steps, x1 = x + (fadePx * (i + 1)) / steps;
            if (x1 - x0 > 0) _rect(x0, y, x1 - x0, h, colWithAlpha((uint8_t)((midAlpha * (i + 1)) / steps)));
        }
        int midW = w - (fadePx * 2);
        if (midW > 0) _rect(x + fadePx, y, midW, h, colWithAlpha(midAlpha));
        for (int i = 0; i < steps; ++i) {
            int x0 = x + w - fadePx + (fadePx * i) / steps, x1 = x + w - fadePx + (fadePx * (i + 1)) / steps;
            if (x1 - x0 > 0) _rect(x0, y, x1 - x0, h, colWithAlpha((uint8_t)((midAlpha * (steps - i)) / steps)));
        }
    }

    std::vector<GroupedAlphaRow> _rows;
    // Measured once on the first render and reused; none of it depends on state
    // that changes while the modal is open.
    bool _layoutReady = false;
    std::vector<std::string> _descLines;
    float _slotW  = 0.0f;
    float _kwPick = 0.0f, _kwAlpha = 0.0f, _kwClose = 0.0f;
    int _screenW{}, _screenH{};
    int _x{}, _y{}, _w{}, _h{};
    int  _sel      = 0;
    bool _picked   = false;
    bool _visible  = true;
    bool _accepted = false;
    unsigned _lastButtons = 0;
};
// -----------------------------------------------

// -------- Generic Option List Menu (modal with title + description) --------
struct OptionItem {
    const char* label;
    bool disabled;
    const char* warning;
    const char* suffix;   // gray annotation drawn right of the label; never glows
    int suffixDX;         // per-item horizontal nudge (px) for the suffix
    OptionItem(const char* l, bool d = false, const char* w = nullptr, const char* sfx = nullptr, int sdx = 0)
        : label(l), disabled(d), warning(w), suffix(sfx), suffixDX(sdx) {}
};

class OptionListMenu {
public:
    OptionListMenu(const char* title,
                   const char* description,
                   const std::vector<OptionItem>& items,
                   int screenW, int screenH)
    : _title(title), _desc(description), _items(items),
      _screenW(screenW), _screenH(screenH) {
        // A bit taller to fit the description
        _w = 340; _h = 160; _x = (_screenW - _w)/2; _y = (_screenH - _h)/2;
    }

    void primeButtons(unsigned buttons) { _lastButtons = buttons; }
    void setOptionsOffsetAdjust(int dy) { _optionsOffsetAdjust = dy; }
    void setMinVisibleRows(int rows) { _minVisibleRows = rows; }
    void setAllowTriangleDelete(bool allow) { _allowTriangleDelete = allow; }
    bool deleteRequested() const { return _deleteRequested; }

    void setHeightOverride(int h) {
        _h = h;
        _y = (_screenH - _h) / 2;
    }

    // Once, before the first frame: when the description (top) and the
    // checkbox + footer note (anchored to the bottom) wrap to more lines than
    // the layout was tuned for -- longer translations -- grow the panel so the
    // checkbox never rides up into the options. Mirrors render()'s layout math.
    void _fitHeight(intraFont* font) {
        if (_fitDone) return;
        _fitDone = true;
        if (!font || !_hasCheckbox || _items.empty()) return;
        const int padX = 10;
        const float descScale = 0.7f * kfeTextScaleMin({_desc, _footerNote});
        std::vector<std::string> lines;
        _wrapText(font, descScale, _desc, _w - padX * 2, lines);
        const int descLineH = (int)(22.0f * descScale + 0.5f);
        const float descEnd = 30.0f + 4.0f + (float)((int)lines.size() * descLineH);
        const float lastItemY = descEnd + 10.0f + 6.0f + (float)_optionsOffsetAdjust
                              + (float)(((int)_items.size() - 1) * 18);
        const float controlsY = (float)_h - 18.0f + 4.0f + 3.0f;
        float cbY = controlsY - 34.0f;
        if (_footerNote && _footerNote[0]) {
            float noteIconW = 0.0f;
            if (warningIconTexture && warningIconTexture->data && warningIconTexture->height > 0)
                noteIconW = (float)warningIconTexture->width * (11.0f / (float)warningIconTexture->height);
            const float noteTextX = 17.0f + (noteIconW > 0.0f ? noteIconW + 4.0f : 0.0f);
            const float noteScale = 0.7f * kfeTextScaleMin({_desc, _footerNote});
            _wrapText(font, noteScale, _footerNote, _w - padX - (int)noteTextX, lines);
            const int noteLineH = (int)(22.0f * noteScale + 0.5f);
            const float noteFirst = controlsY - 26.0f - (float)(((int)lines.size() - 1) * noteLineH);
            cbY = noteFirst - (float)noteLineH - 23.0f;
        }
        const float minGap = 14.0f;  // last option baseline -> checkbox (English layout)
        const int deficit = (int)(lastItemY + minGap - cbY + 0.99f);
        if (deficit > 0) setHeightOverride(std::min(_h + deficit, _screenH - 4));
    }
    void setWidthOverride(int w) {
        _w = w;
        _x = (_screenW - _w) / 2;
    }
    void setCheckbox(const char* label, bool checked, bool disabled) {
        _hasCheckbox = true;
        _checkboxLabel = label;
        _checkboxChecked = checked;
        _checkboxDisabled = disabled;
        _checkboxToggled = false;
        _onCheckbox = false;
    }
    bool checkboxToggled() const { return _checkboxToggled; }
    bool checkboxChecked() const { return _checkboxChecked; }

    // Left-aligned note drawn below the checkbox (description-styled, supports '\n').
    void setFooterNote(const char* note) { _footerNote = note; }
    // Underline '<' / '>' in option labels so they read as '≤' / '≥'.
    void setUnderlineComparators(bool on) { _underlineComparators = on; }

    // NEW: pre-position the highlight on the currently-selected option
    void setSelected(int idx) {
        if (idx >= 0 && idx < (int)_items.size() && !_items[idx].disabled) {
            _sel = idx;
        }
    }

    bool update() {
        if (!_visible) return false;
        _deleteRequested = false;
        const KfePad kp = kfePollPad();
        unsigned pressed = kp.pressed;
        _lastButtons = kp.buttons;


        if (pressed & PSP_CTRL_UP) {
            if (_hasCheckbox && _onCheckbox) {
                // Move from checkbox back to last enabled item
                _onCheckbox = false;
                if (_hasEnabled()) {
                    _sel = (int)_items.size() - 1;
                    while (_sel > 0 && _items[_sel].disabled) --_sel;
                }
            } else if (_hasCheckbox && !_checkboxDisabled && _sel == 0) {
                // Wrap from first item to checkbox (only if checkbox is enabled)
                _onCheckbox = true;
            } else {
                do { _sel = (_sel + (int)_items.size() - 1) % (int)_items.size(); } while (_items[_sel].disabled && _hasEnabled());
            }
        } else if (pressed & PSP_CTRL_DOWN) {
            if (_hasCheckbox && !_checkboxDisabled && !_onCheckbox && _sel == (int)_items.size() - 1) {
                // Move from last item to checkbox (only if checkbox is enabled)
                _onCheckbox = true;
            } else if (_hasCheckbox && _onCheckbox) {
                // Wrap from checkbox to first enabled item
                _onCheckbox = false;
                if (_hasEnabled()) {
                    _sel = 0;
                    while (_sel < (int)_items.size() - 1 && _items[_sel].disabled) ++_sel;
                }
            } else {
                do { _sel = (_sel + 1) % (int)_items.size(); } while (_items[_sel].disabled && _hasEnabled());
            }
        } else if (pressed & PSP_CTRL_CIRCLE) {
            _choice = -1; _visible = false;
        } else if (pressed & PSP_CTRL_CROSS) {
            if (_hasCheckbox && _onCheckbox) {
                // Toggle checkbox (don't close modal)
                if (!_checkboxDisabled) {
                    _checkboxChecked = !_checkboxChecked;
                    _checkboxToggled = true;
                }
            } else if (!_items[_sel].disabled) {
                _choice = _sel; _visible = false;
            }
        } else if ((pressed & PSP_CTRL_TRIANGLE) && _allowTriangleDelete) {
            if (!_onCheckbox && !_items[_sel].disabled && _sel > 0) {
                _choice = _sel; _deleteRequested = true; _visible = false;
            }
        }
        if (!_items.empty()) {
            _ensureSelVisible(_lastVisibleRows > 0 ? _lastVisibleRows : (int)_items.size());
        }
        return _visible;
    }

    void render(intraFont* font) {
        if (!_visible) return;

        sceGuDisable(GU_DEPTH_TEST);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
        _rect(0, 0, _screenW, _screenH, 0x88000000);

        const unsigned COLOR_PANEL  = 0xD0303030;
        const unsigned COLOR_BORDER = 0xFFFFFFFF;
        const unsigned COLOR_DESC   = 0xFFBBBBBB;
        const unsigned COLOR_GLOW   = 0x80FFFFFF;

        _fitHeight(font);
        _rect(_x-1, _y-1, _w+2, _h+2, COLOR_BORDER);
        _rect(_x,   _y,   _w,   _h,   COLOR_PANEL);

        if (font) {
            // Related text shares one size: the smallest "|0.9" multiplier in
            // its group (translation files) applies to the whole group.
            KfeTextScaleBypass groupSizes;
            float optScale = kfeTextScaleFor(_hasCheckbox ? _checkboxLabel : nullptr);
            for (const auto& it : _items) optScale = std::min(optScale, kfeTextScaleFor(it.label));
            const float bodyScale = kfeTextScaleMin({_desc, _footerNote});
            const char* selectLabel = TR("common_select", "Select");
            const char* delLabel = TR("common_delete", "Delete");
            const char* closeLabel = TR("common_close", "Close");
            const float ctrlScale = _allowTriangleDelete ? kfeTextScaleMin({selectLabel, delLabel, closeLabel})
                                                         : kfeTextScaleMin({selectLabel, closeLabel});
            const int textOffsetY = 4;
            const int titleOffsetY = 2;
            const int hrOffsetY = -9;
            const int optionsOffsetY = 6 + _optionsOffsetAdjust;
            const int controlsOffsetY = 3;
            const int padX = 10;
            const float titleScale = 0.9f * kfeTextScaleFor(_title);
            const float descScale  = 0.7f;
            const float itemScale  = 0.8f * optScale;

            // Title
            intraFontSetStyle(font, titleScale, COLOR_WHITE, 0, 0.f, INTRAFONT_ALIGN_LEFT);
            intraFontPrint(font, (float)(_x + padX), (float)(_y + 12 + textOffsetY + titleOffsetY), _title ? _title : "");

            // Description
            int descY = _y + 30 + textOffsetY;
            const int descX = _x + padX;
            const int descW = _w - (padX * 2);
            std::vector<std::string> descLines;
            const float descTextScale = descScale * bodyScale;
            _wrapText(font, descTextScale, _desc, descW, descLines);
            const int descLineH = (int)(22.0f * descTextScale + 0.5f);
            intraFontSetStyle(font, descTextScale, COLOR_DESC, 0, 0.f, INTRAFONT_ALIGN_LEFT);
            for (const auto& line : descLines) {
                intraFontPrint(font, (float)descX, (float)descY, line.c_str());
                descY += descLineH;
            }

            // Divider
            int hrY = descY + 4 + hrOffsetY;
            _hFadeLine(_x + padX, hrY, _w - (padX * 2), 1, 0x90, 16, 0x00C0C0C0);

            const int startY = descY + 10 + optionsOffsetY;
            int lineH  = 18;
            const float iconH = 15.0f;
            const float controlsY = (float)(_y + _h - 18 + textOffsetY + controlsOffsetY);
            const float controlsTextY = controlsY + 1.0f;
            const int listBottom = (int)(controlsY - 6.0f);
            const int availH = listBottom - startY;
            if (_minVisibleRows > 0 && availH > 0) {
                int testRows = availH / lineH;
                if (testRows < _minVisibleRows) {
                    int adj = availH / _minVisibleRows;
                    if (adj < 14) adj = 14;
                    lineH = adj;
                }
            }
            int visibleRows = (availH > 0) ? (availH / lineH) : 1;
            if (_minVisibleRows > 0 && visibleRows < _minVisibleRows) visibleRows = _minVisibleRows;
            if (visibleRows < 1) visibleRows = 1;
            _lastVisibleRows = visibleRows;
            _ensureSelVisible(visibleRows);

            // Items
            const int startIdx = _scroll;
            const int endIdx = std::min((int)_items.size(), startIdx + visibleRows);
            for (int i = startIdx; i < endIdx; ++i) {
                bool sel = (i == _sel) && !_onCheckbox;
                bool disabled = _items[i].disabled;
                unsigned col = disabled ? COLOR_GRAY : COLOR_WHITE;
                unsigned shadow = (sel && !disabled) ? COLOR_GLOW : 0;
                intraFontSetStyle(font, itemScale, col, shadow, 0.f, INTRAFONT_ALIGN_LEFT);
                float itemY = (float)(startY + (i - startIdx) * lineH);
                intraFontPrint(font, (float)(_x + 16), itemY, _items[i].label);
                if (sel && !disabled) intraFontPrint(font, (float)(_x + 17), itemY, _items[i].label);
                if (_underlineComparators)
                    _drawComparatorUnderlines(font, itemScale, _items[i].label, (float)(_x + 16), itemY, col, shadow);

                if (_items[i].suffix && _items[i].suffix[0]) {
                    // Gray annotation (e.g. "(PLUGINS.TXT)"). Smaller, no glow, so it
                    // stays visually separate from the selectable option label.
                    const float labelW = _measureText(font, itemScale, _items[i].label);
                    const float sfxX = (float)(_x + 16) + labelW + 5.0f + (float)_items[i].suffixDX;
                    intraFontSetStyle(font, descScale, disabled ? COLOR_GRAY : COLOR_DESC, 0, 0.f, INTRAFONT_ALIGN_LEFT);
                    intraFontPrint(font, sfxX, itemY, _items[i].suffix);
                }

                if (_items[i].warning && _items[i].warning[0]) {
                    const char* warnText = _items[i].warning;
                    const float warnScale = descScale;
                    const float warnIconH = 12.0f;
                    const float labelW = _measureText(font, itemScale, _items[i].label);
                    float warnIconW = 0.0f;
                    if (warningIconTexture && warningIconTexture->data && warningIconTexture->height > 0) {
                        warnIconW = (float)warningIconTexture->width * (warnIconH / (float)warningIconTexture->height);
                    }
                    float warnX = (float)(_x + 16) + labelW + 4.0f;
                    float warnTextY = itemY - 1.0f;
                    if (warnIconW > 0.0f) {
                        _drawTextureScaled(warningIconTexture, warnX, warnTextY - 10.0f, warnIconH, 0xFFFFFFFF);
                        warnX += warnIconW + 4.0f;
                    }
                    // Shrink the whole note (all its lines, one size) when its widest
                    // line would run past the panel's right padding -- translations.
                    float warnFit = warnScale;
                    {
                        const float availW = (float)(_x + _w - padX) - warnX;
                        float widest = 0.0f;
                        const char* ls = warnText;
                        for (;;) {
                            const char* le = strchr(ls, '\n');
                            const std::string ln = le ? std::string(ls, le) : std::string(ls);
                            widest = std::max(widest, _measureText(font, warnScale, ln.c_str()));
                            if (!le) break;
                            ls = le + 1;
                        }
                        if (availW > 0.0f && widest > availW) warnFit = warnScale * availW / widest;
                    }
                    intraFontSetStyle(font, warnFit, disabled ? COLOR_GRAY : COLOR_DESC, 0, 0.f, INTRAFONT_ALIGN_LEFT);
                    intraFontPrint(font, warnX, warnTextY, warnText);
                }
            }

            if ((int)_items.size() > visibleRows) {
                const float trackX = (float)(_x + _w - 6);
                const float trackY = (float)startY;
                const float trackH = (float)(visibleRows * lineH);
                _rect((int)trackX, (int)trackY, 2, (int)trackH, 0x40000000);
                float thumbH = trackH * ((float)visibleRows / (float)_items.size());
                if (thumbH < 6.0f) thumbH = 6.0f;
                int maxScroll = (int)_items.size() - visibleRows;
                if (maxScroll < 0) maxScroll = 0;
                const float t = (maxScroll > 0) ? ((float)_scroll / (float)maxScroll) : 0.0f;
                const float thumbY = trackY + t * (trackH - thumbH);
                _rect((int)trackX, (int)thumbY, 2, (int)thumbH, 0xFFBBBBBB);
            }

            // Footer note (description-styled) rendered below the checkbox, with an
            // alert icon to the left of the first line and both lines indented past
            // it. Anchored above the controls row and growing upward. noteBottomGap
            // is enlarged to pull the checkbox+note up (closing the item->checkbox
            // gap) while the controls row stays put.
            std::vector<std::string> noteLines;
            int noteLineH = 0;
            const float noteScale = descScale * bodyScale;
            float noteFirstBaseline = 0.0f;
            // Align the note's alert icon left edge with the checkbox box (cbX = _x + 17).
            const float noteLeftX = (float)(_x + 17);
            float noteTextX = noteLeftX;
            float noteIconW = 0.0f;
            const float noteIconH = 11.0f;
            if (_footerNote && _footerNote[0]) {
                if (warningIconTexture && warningIconTexture->data && warningIconTexture->height > 0) {
                    noteIconW = (float)warningIconTexture->width * (noteIconH / (float)warningIconTexture->height);
                }
                const float noteIconGap = 4.0f;
                noteTextX = noteLeftX + (noteIconW > 0.0f ? noteIconW + noteIconGap : 0.0f);
                const int noteWrapW = _w - padX - (int)(noteTextX - (float)_x);  // right margin = padX
                _wrapText(font, noteScale, _footerNote, noteWrapW, noteLines);
                noteLineH = (int)(22.0f * noteScale + 0.5f);
                const float noteBottomGap = 26.0f;   // space above controls (was 14; +12 displaced gap)
                float lastBaseline = controlsY - noteBottomGap;
                noteFirstBaseline = lastBaseline - (float)((int)noteLines.size() - 1) * noteLineH;
            }

            // Checkbox (drawn between items and, when present, the footer note)
            if (_hasCheckbox && _checkboxLabel) {
                float cbY = controlsY - 34.0f;
                if (!noteLines.empty()) {
                    // Sit the checkbox just above the note block (tunable gap).
                    cbY = noteFirstBaseline - (float)noteLineH - 23.0f;
                }
                const int cbX = _x + 17;
                const int cbSize = 11;
                const bool cbSel = _onCheckbox;
                const unsigned cbBorderColor = _checkboxDisabled ? 0xFF777777 : COLOR_WHITE;
                const unsigned cbLabelColor = _checkboxDisabled ? 0xFF777777 : COLOR_WHITE;  // white = selectable
                const unsigned cbGlow = (cbSel && !_checkboxDisabled) ? COLOR_GLOW : 0;

                // 1px border square (shifted up 2px relative to label)
                const int boxY = (int)cbY - 2;
                _rect(cbX, boxY, cbSize, 1, cbBorderColor);
                _rect(cbX, boxY + cbSize - 1, cbSize, 1, cbBorderColor);
                _rect(cbX, boxY, 1, cbSize, cbBorderColor);
                _rect(cbX + cbSize - 1, boxY, 1, cbSize, cbBorderColor);

                // Checkmark fill if checked
                if (_checkboxChecked) {
                    _rect(cbX + 2, boxY + 2, cbSize - 4, cbSize - 4, cbBorderColor);
                }

                // Label
                intraFontSetStyle(font, 0.65f * optScale, cbLabelColor, cbGlow, 0.f, INTRAFONT_ALIGN_LEFT);
                intraFontPrint(font, (float)(cbX + cbSize + 4), cbY + 8.0f, _checkboxLabel);
                if (cbSel && !_checkboxDisabled) {
                    intraFontPrint(font, (float)(cbX + cbSize + 5), cbY + 8.0f, _checkboxLabel);
                }
            }

            // Footer note text (below the checkbox), indented past the alert icon.
            if (!noteLines.empty()) {
                // Alert icon to the left of the first line (vertically ~centered on it).
                if (noteIconW > 0.0f) {
                    _drawTextureScaled(warningIconTexture, noteLeftX,
                                       noteFirstBaseline - 10.0f, noteIconH, 0xFFFFFFFF);
                }
                intraFontSetStyle(font, noteScale, COLOR_DESC, 0, 0.f, INTRAFONT_ALIGN_LEFT);
                float ny = noteFirstBaseline;
                for (const auto& line : noteLines) {
                    intraFontPrint(font, noteTextX, ny, line.c_str());
                    ny += noteLineH;
                }
            }

            // Controls
            float cx = (float)(_x + padX);
            _drawTextureScaled(okIconTexture, cx, controlsY - 11.0f, iconH, 0xFFFFFFFF);
            cx += iconH + 6.0f;
            const float ctrlTextScale = 0.7f * ctrlScale;
            intraFontSetStyle(font, ctrlTextScale, 0xFFBBBBBB, 0, 0.f, INTRAFONT_ALIGN_LEFT);
            intraFontPrint(font, cx - 2.0f, controlsTextY, selectLabel);
            cx += _measureText(font, ctrlTextScale, selectLabel) + 12.0f;
            if (_allowTriangleDelete) {
                _drawTextureScaled(triangleIconTexture, cx, controlsY - 11.0f, iconH, 0xFFFFFFFF);
                cx += iconH + 6.0f;
                intraFontSetStyle(font, ctrlTextScale, 0xFFBBBBBB, 0, 0.f, INTRAFONT_ALIGN_LEFT);
                intraFontPrint(font, cx - 2.0f, controlsTextY, delLabel);
                cx += _measureText(font, ctrlTextScale, delLabel) + 12.0f;
            }
            _drawTextureScaled(circleIconTexture, cx, controlsY - 11.0f, iconH, 0xFFFFFFFF);
            cx += iconH + 6.0f;
            intraFontSetStyle(font, ctrlTextScale, 0xFFBBBBBB, 0, 0.f, INTRAFONT_ALIGN_LEFT);
            intraFontPrint(font, cx - 2.0f, controlsTextY, closeLabel);
        }
    }

    bool visible() const { return _visible; }
    int  choice()  const { return _choice; }

private:
    void _ensureSelVisible(int visible) {
        if (visible < 1) visible = 1;
        int maxScroll = (int)_items.size() - visible;
        if (maxScroll < 0) maxScroll = 0;
        if (_sel < _scroll) _scroll = _sel;
        if (_sel >= _scroll + visible) _scroll = _sel - visible + 1;
        if (_scroll < 0) _scroll = 0;
        if (_scroll > maxScroll) _scroll = maxScroll;
    }
    static float _measureText(intraFont* font, float size, const char* s) {
        if (!s) return 0.0f;
        if (!font) return (float)(strlen(s) * 8) * size;
        intraFontSetStyle(font, size, COLOR_WHITE, 0, 0.f, INTRAFONT_ALIGN_LEFT);
        return intraFontMeasureText(font, s);
    }
    static void _wrapText(intraFont* font, float size, const char* text, int maxW, std::vector<std::string>& out) {
        kfeWrapUiText(font, size, text, maxW, out);
    }
    static void _rect(int x, int y, int w, int h, unsigned color) {
        struct V { unsigned color; short x,y,z; };
        V* v = (V*)sceGuGetMemory(2*sizeof(V));
        v[0] = { color, (short)x, (short)y, 0 };
        v[1] = { color, (short)(x+w), (short)(y+h), 0 };
        sceGuDisable(GU_TEXTURE_2D);
        sceGuShadeModel(GU_FLAT);
        sceGuAmbientColor(0xFFFFFFFF);
        sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, v);
    }
    static void _drawTextureScaled(Texture* t, float x, float y, float targetH, unsigned color) {
        // Whole-pixel position: a nearest-filtered sprite at a fractional x/y
        // samples one texel outside the image, so an icon's edge column showed up
        // on its other side.
        x = floorf(x + 0.5f); y = floorf(y + 0.5f);
        if (!t || !t->data || targetH <= 0.0f) return;
        const int w = t->width;
        const int h = t->height;
        const int tbw = t->stride;
        if (w <= 0 || h <= 0) return;
        int th = 1; while (th < h) th <<= 1;
        float s = targetH / (float)h;
        float dw = (float)w * s;
        float dh = targetH;

        sceKernelDcacheWritebackRange(t->data, tbw * h * 4);
        sceGuTexFlush();
        sceGuTexMode(GU_PSM_8888, 0, 0, GU_FALSE);
        sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
        sceGuTexImage(0, tbw, th, tbw, t->data);
        sceGuTexFilter(GU_NEAREST, GU_NEAREST);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        sceGuEnable(GU_TEXTURE_2D);

        struct V { float u, v; unsigned color; float x, y, z; };
        V* vtx = (V*)sceGuGetMemory(2 * sizeof(V));
        vtx[0].u = 0.0f;         vtx[0].v = 0.0f;
        vtx[0].x = x;            vtx[0].y = y;            vtx[0].z = 0.0f; vtx[0].color = color;
        vtx[1].u = (float)w;     vtx[1].v = (float)h;
        vtx[1].x = x + dw;       vtx[1].y = y + dh;       vtx[1].z = 0.0f; vtx[1].color = color;

        sceGuDrawArray(GU_SPRITES,
                       GU_TEXTURE_32BITF | GU_VERTEX_32BITF |
                       GU_COLOR_8888    | GU_TRANSFORM_2D,
                       2, nullptr, vtx);
        sceGuDisable(GU_TEXTURE_2D);
    }
    static void _hFadeLine(int x, int y, int w, int h, uint8_t midAlpha, int fadePx, uint32_t rgb) {
        if (w <= 0 || h <= 0) return;
        if (fadePx * 2 > w) fadePx = w / 2;
        if (fadePx < 1) fadePx = 1;

        const int steps = 6;
        auto colWithAlpha = [&](uint8_t a)->unsigned { return (unsigned(a) << 24) | (rgb & 0x00FFFFFF); };

        for (int i = 0; i < steps; ++i) {
            int x0 = x + (fadePx * i) / steps;
            int x1 = x + (fadePx * (i + 1)) / steps;
            int segW = x1 - x0;
            if (segW <= 0) continue;
            uint8_t a = (uint8_t)((midAlpha * (i + 1)) / steps);
            _rect(x0, y, segW, h, colWithAlpha(a));
        }

        int midW = w - (fadePx * 2);
        if (midW > 0) _rect(x + fadePx, y, midW, h, colWithAlpha(midAlpha));

        for (int i = 0; i < steps; ++i) {
            int x0 = x + w - fadePx + (fadePx * i) / steps;
            int x1 = x + w - fadePx + (fadePx * (i + 1)) / steps;
            int segW = x1 - x0;
            if (segW <= 0) continue;
            uint8_t a = (uint8_t)((midAlpha * (steps - i)) / steps);
            _rect(x0, y, segW, h, colWithAlpha(a));
        }
    }
    bool _hasEnabled() const {
        for (auto& it : _items) if (!it.disabled) return true;
        return false;
    }
    // Underline every '<' / '>' in `label` with a 1px rule so it reads as '≤' / '≥'
    // (the Latin PSP font has no such glyph). `x`/`baselineY` match the label print.
    // When `glow` is non-zero (row selected) a soft halo is drawn under the rule so it
    // glows together with its label, matching the text's selected glow.
    static void _drawComparatorUnderlines(intraFont* font, float size, const char* label,
                                          float x, float baselineY, unsigned color, unsigned glow) {
        if (!label) return;
        std::string s(label);
        // Sit the rule just under the operator's lower vertex (pixel-tuned).
        const float underlineDY = 1.0f;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] != '<' && s[i] != '>') continue;
            float x0 = x + _measureText(font, size, s.substr(0, i).c_str());
            float x1 = x + _measureText(font, size, s.substr(0, i + 1).c_str());
            int w = (int)(x1 - x0 + 0.5f);
            if (w < 1) w = 1;
            const int ux = (int)(x0 + 0.5f);
            const int uy = (int)(baselineY + underlineDY);
            if (glow) _rect(ux - 1, uy - 1, w + 2, 3, glow);  // soft halo (behind the rule)
            _rect(ux, uy, w, 1, color);
        }
    }

    const char* _title{};
    const char* _desc{};
    std::vector<OptionItem> _items;

    int _screenW{}, _screenH{};
    int _x{}, _y{}, _w{}, _h{};
    int _sel = 0;
    bool _visible = true;
    int  _choice  = -1;
    unsigned _lastButtons = 0;
    int _optionsOffsetAdjust = 0;
    bool _fitDone = false;
    int _minVisibleRows = 0;
    int _scroll = 0;
    int _lastVisibleRows = 0;
    bool _allowTriangleDelete = false;
    bool _deleteRequested = false;

    // Checkbox support
    bool _hasCheckbox = false;
    const char* _checkboxLabel = nullptr;
    bool _checkboxChecked = false;
    bool _checkboxDisabled = false;
    bool _checkboxToggled = false;
    bool _onCheckbox = false;

    // Optional left-aligned note rendered below the checkbox (styled like the
    // description). Supports '\n'. Used for the Game Categories CFW picker.
    const char* _footerNote = nullptr;
    // When true, any '<' / '>' in an option label is underlined with a 1px rule
    // to read as '≤' / '≥' (ltn0.pgf has no such glyph).
    bool _underlineComparators = false;
};
// --------------------------------------------------------------------------
