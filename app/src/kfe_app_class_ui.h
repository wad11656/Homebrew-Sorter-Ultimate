class KernelFileExplorer {
    friend struct KfeFileOps;
private:
    // View state
    std::vector<std::string> roots;
    bool showRoots = false;

    // Data for current device
    std::string currentDevice;
    std::map<std::string, std::vector<GameItem>> categories; // key = CAT_* or "Uncategorized"
    std::vector<GameItem> uncategorized;
    std::vector<GameItem> flatAll;
    std::vector<std::string> categoryNames;
    bool hasCategories = false;

    enum View { View_Categories, View_CategoryContents, View_AllFlat, View_GclSettings } view = View_AllFlat;
        std::string currentCategory;
        // Category sort-mode helpers
        bool        catPickActive = false;   // is a category "picked" for reordering?
        int         catPickIndex  = -1;      // picked row index (in entries)

    // Active list for content view (this is what we reorder & save)
    std::vector<GameItem> workingList;

    // Compare the visible order with the last loaded/saved order, including
    // undoing a move back to its starting position (which needs no prompt).
    std::vector<std::string> savedListOrder;
    std::vector<std::string> visibleListOrder() const {
        std::vector<std::string> order;
        if (view == View_Categories) {
            for (const auto& row : entries) {
                if (!strcasecmp(row.d_name, kCatSettingsLabel) ||
                    !strcasecmp(row.d_name, "Uncategorized")) continue;
                order.push_back(stripCategoryPrefixes(row.d_name));
            }
        } else {
            order = entryPaths;
        }
        return order;
    }
    void rememberListOrder() { savedListOrder = visibleListOrder(); }
    void remapSavedListItem(const std::string& oldPath, const std::string& newPath) {
        for (auto& path : savedListOrder) if (path == oldPath) path = newPath;
    }

    enum OrderExit { OE_None, OE_SortMode, OE_Categories, OE_Content, OE_Settings, OE_Move, OE_Copy };
    OrderExit pendingOrderExit = OE_None;

    void finishOrderExit(OrderExit target) {
        if (target == OE_SortMode) {
            setCategorySortMode(false);
        } else if (target == OE_Move || target == OE_Copy) {
            startAction(target == OE_Move ? AM_Move : AM_Copy);
        } else if (target == OE_Settings) {
            catSortMode = false;
            catPickActive = false;
            catPickIndex = -1;
            openGclSettingsScreen();
        } else if (target == OE_Content && view == View_CategoryContents) {
            checked.clear();
            buildCategoryRows();
            int idx = 0;
            for (int i = 0; i < (int)entries.size(); ++i) {
                if (!strcmp(entries[i].d_name, currentCategory.c_str())) { idx = i; break; }
            }
            selectedIndex = idx;
            const int visible = categoryVisibleRows();
            scrollOffset = std::max(0, selectedIndex - visible + 1);
        } else {
            checked.clear();
            catSortMode = false;
            catPickActive = false;
            catPickIndex = -1;
            MessageBox* retBox = pushReturningModal();
            buildRootRows();
            popModal(retBox);
        }
        inputWaitRelease = true;
    }

    void requestOrderExit(OrderExit target) {
        if (savedListOrder == visibleListOrder()) {
            finishOrderExit(target);
            return;
        }
        pendingOrderExit = target;
        menuContext = MC_SaveOrder;
        std::vector<FileOpsItem> choices = {
            { TR("ui_save_order_changes", "Save Order Changes"), false },
            { TR("ui_discard_order_changes", "Discard Order Changes"), false }
        };
        fileMenu = new FileOpsMenu(TR("ui_save_list_order_q", "Save list order?"), choices,
                                   SCREEN_WIDTH, SCREEN_HEIGHT, 270, 119, 4);
        SceCtrlData now{}; sceCtrlReadBufferPositive(&now, 1);
        fileMenu->primeButtons(now.Buttons);
        inputWaitRelease = true;
    }

    // UI cache
    std::vector<SceIoDirent> entries;
    std::vector<std::string> entryPaths;
    std::vector<GameItem::Kind> entryKinds;

    // Selected item icon cache
    Texture* selectionIconTex = nullptr;
    std::string selectionIconKey;

    // During rename we temporarily hold the current icon so refresh doesn't drop it.
    Texture* iconCarryTex = nullptr;
    std::string iconCarryForPath;
    Texture* categoryIconTex = nullptr;
    std::string categoryIconKey;
    bool categoryIconMissing = false;
    // Where each category's ICON0.PNG lives ("" = none), keyed by device + folder
    // name. Paths only, like the scan's per-item iconPath; spares a directory
    // listing of the category on every move. Filled and reset by scanDevice().
    std::unordered_map<std::string, std::string> categoryIconPathMemo;


    // Per-row flags (roots view)
    std::vector<uint8_t> rowFlags;
    static constexpr uint8_t ROW_DISABLED = 1 << 0;

    // NEW: reason + numbers for warning text in roots view
    enum RowDisableReason { RD_NONE = 0, RD_RUNNING_FROM_EF0 = 1, RD_NO_SPACE = 2 };
    std::vector<uint64_t> rowFreeBytes;
    std::vector<RowDisableReason> rowReason;   // <--- add
    std::vector<uint64_t>        rowNeedBytes; // <--- add
    std::vector<uint64_t>        rowTotalBytes;
    std::vector<uint8_t>        rowPresent;   // 1 if device row exists on hardware

    int selectedIndex = 0;
    int scrollOffset  = 0;
    bool scanAnimActive = false;
    unsigned long long scanAnimNextUs = 0;
    bool pendingLowMemHardResetBeforeScan = false;

    // Paths currently checked
    std::unordered_set<std::string> checked;

    // --- Game Categories Lite toggle state ---
    bool        gclArkOn = false;
    bool        gclProOn = false;

    // Which backend the UI presents when asked to name just one. ARK wins if a
    // pre-existing setup has category_lite.prx enabled in both PLUGINS.txt and
    // VSH.txt: choosing either mode in the menu always disables the other, so
    // both-on only ever comes from a config the app did not write. The values
    // double as row indices in the "Game Categories" menu, which is what keeps
    // the home-screen icon and the highlighted row from disagreeing.
    enum GclDisplayMode { GclDisplay_Off = 0, GclDisplay_Pro = 1, GclDisplay_Ark = 2 };
    GclDisplayMode gclDisplayMode() const {
        if (gclArkOn) return GclDisplay_Ark;
        if (gclProOn) return GclDisplay_Pro;
        return GclDisplay_Off;
    }
    bool        gclLegacyMode = false;  // true when using v1.6/v1.7 legacy plugin
    bool        lowMemMode = false;
    bool        gclLegacyFilterLoaded = false;
    std::vector<std::string> gclLegacyFilterCache;  // cached legacy filter names
    std::string gclDevice;   // "ef0:/" on PSP Go if present; else "ms0:/"
    std::string gclPrxPath;  // full path to found category_lite.prx (if any)
    std::string gclOldPrxPath;  // full path to category_lite_old.prx (if any)

    // --- NEW: in-memory gclite config (matches plugin) ---
    struct GclConfig {
        uint32_t mode;
        uint32_t prefix;
        uint32_t uncategorized;
        uint32_t selection;
        uint32_t catsort;
    };
    static GclConfig gclCfg;        // initialized out-of-class
    static bool      gclCfgLoaded;  // initialized out-of-class
    static std::unordered_map<std::string, std::vector<std::string>> gclBlacklistMap;        // key: root ("ms0:/", "ef0:/")
    static std::unordered_map<std::string, std::vector<std::string>> gclPendingUnblacklistMap;
    static std::unordered_map<std::string, std::vector<std::string>> gclCategoryFilterMap;   // key: filter root ("ms0:/", "ef0:/")
    static std::unordered_map<std::string, std::vector<std::string>> gclGameFilterMap;       // key: filter root ("ms0:/", "ef0:/")
    static bool gclFiltersLoaded;
    static bool gclFiltersScrubbed;
    // Category modes 2 and 3 are both Folders modes: "Folders" and "Folders (w/ EBOOT media)".
    static inline bool gclIsFolderMode(uint32_t m) { return m == 2 || m == 3; }
    // The bundled Categories Lite on 6.60/6.61 lifts the stock game_plugin's Folders-mode
    // limits (8 folders; 30 characters for "category" + "entry") and adds "Folders (w/ EBOOT
    // media)". A legacy plugin, or any other firmware, keeps the old limits and has no media mode.
    static bool gclFirmware66x() {
        const int fw = sceKernelDevkitVersion();
        return fw >= 0x06060010 && fw < 0x06070010;
    }
    bool gclBundledPluginExtras() const { return !gclLegacyMode && gclFirmware66x(); }
    int gclFoldersMaxCategories() const { return gclBundledPluginExtras() ? 0x7FFFFFFF : 8; }
    int gclFoldersMaxNameSum() const { return gclBundledPluginExtras() ? 126 : 30; }
    static inline bool blacklistActive() { return gclCfg.prefix != 0; }
    // "Compact Category Numbers": keep the "##" sort numbers 01..N with no gaps (default on).
    // Off while an empty no_compact_category_numbers file sits next to the EBOOT; read on first use.
    static bool gclCompactNumbers;
    static bool gclCompactLoaded;
    static bool hasCaseInsensitiveName(const std::vector<std::string>& names, const std::string& needle) {
        for (const auto& name : names) {
            if (!strcasecmp(name.c_str(), needle.c_str())) return true;
        }
        return false;
    }
    static bool isUncategorizedEnabledForSetting(uint32_t setting, const std::string& dev) {
        if (setting == 0) return false;
        if (setting == 3) return true;
        if (dev.empty()) return setting != 0;
        if (setting == 1) return strncasecmp(dev.c_str(), "ms0:/", 5) == 0;
        if (setting == 2) return strncasecmp(dev.c_str(), "ef0:/", 5) == 0;
        return true;
    }
    bool isUncategorizedEnabledForDevice(const std::string& dev) const {
        return isUncategorizedEnabledForSetting(gclCfg.uncategorized, dev);
    }
    static bool isBlacklistedCategoryFolderNoRename(const std::string& rootLabel, const std::string& sub,
                                                    const std::string& absRoot) {
        if (!strcasecmp(rootLabel.c_str(), "ISO/") && !strcasecmp(sub.c_str(), "VIDEO")) return true;
        if (!blacklistActive()) return false;
        std::string base = stripCategoryPrefixes(sub, gclCfg.catsort != 0);
        return isBlacklistedBaseNameFor(absRoot, base);
    }
    struct FolderModeDeviceState {
        std::string device;
        int realCategoryCount = 0;
        bool uncEnabled = false;
        bool hasTooLongCategory = false;
        std::string tooLongCategoryName;
    };
    struct FolderModeConstraints {
        bool foldersAllowed = true;
        bool overFolderLimit = false;
        bool tooLongCategory = false;
        std::string tooLongCategoryName;
    };
    void collectFolderModeDevices(std::vector<std::string>& out) const {
        out.clear();
        auto append = [&](const std::string& dev) {
            std::string root = rootPrefix(dev);
            if (root.empty()) return;
            if (!hasCaseInsensitiveName(out, root)) out.push_back(root);
        };
        for (const auto& root : roots) append(root);
        append(currentDevice);
        if (out.empty()) append(hasSystemStorage() ? "ef0:/" : "ms0:/");
    }
    static int folderModeCategoryNameLenForSettings(const std::string& baseName,
                                                    uint32_t prefixSetting,
                                                    uint32_t catsortSetting) {
        int len = (int)baseName.size();
        if (prefixSetting != 0) len += 4;   // "CAT_"
        if (catsortSetting != 0) len += 2;  // "01"
        return len;
    }
    static bool folderModeCanAssignUniqueTrimmedNamesInPath(const std::string& categoryPath, int allowedLeafLen) {
        if (allowedLeafLen < 1) return false;

        struct ChildEntry {
            std::string name;
            bool needsTrim = false;
        };

        std::vector<ChildEntry> allEntries;
        std::vector<ChildEntry> trimTargets;
        std::vector<std::string> reservedFinalNames;
        forEachEntry(categoryPath, [&](const SceIoDirent& e) {
            std::string entryName = e.d_name;
            if (entryName == "." || entryName == "..") return;

            ChildEntry child;
            child.name = entryName;
            if (FIO_S_ISDIR(e.d_stat.st_mode)) {
                std::string childPath = joinDirFile(categoryPath, entryName.c_str());
                if (!findEbootCaseInsensitive(childPath).empty()) {
                    child.needsTrim = ((int)child.name.size() > allowedLeafLen);
                }
            }
            allEntries.push_back(child);
        });

        for (const auto& child : allEntries) {
            if (child.needsTrim) trimTargets.push_back(child);
            else reservedFinalNames.push_back(child.name);
        }

        std::sort(trimTargets.begin(), trimTargets.end(),
                  [](const ChildEntry& a, const ChildEntry& b) {
                      return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
                  });

        for (const auto& child : trimTargets) {
            bool assigned = false;
            const int maxLen = std::min((int)child.name.size(), allowedLeafLen);
            for (int len = maxLen; len >= 1; --len) {
                std::string candidate = child.name.substr(0, (size_t)len);
                if (hasCaseInsensitiveName(reservedFinalNames, candidate)) continue;
                reservedFinalNames.push_back(candidate);
                assigned = true;
                break;
            }
            if (!assigned) return false;
        }

        return true;
    }
    FolderModeDeviceState scanFolderModeStateForDevice(const std::string& dev, uint32_t uncSetting,
                                                       uint32_t prefixSetting = gclCfg.prefix,
                                                       uint32_t catsortSetting = gclCfg.catsort) const {
        FolderModeDeviceState state;
        state.device = rootPrefix(dev);
        state.uncEnabled = isUncategorizedEnabledForSetting(uncSetting, state.device);

        const char* isoRoots[]  = {"ISO/"};
        const char* gameRoots[] = {"PSP/GAME/","PSP/GAME150/"};
        std::vector<std::pair<std::string, std::string>> scanRoots;
        for (auto r : isoRoots)  scanRoots.emplace_back(state.device + std::string(r), std::string(r));
        for (auto r : gameRoots) scanRoots.emplace_back(state.device + std::string(r), std::string(r));

        struct FolderModeCatInfo {
            std::string baseName;
            int longestChildLen = 1;
        };
        std::vector<FolderModeCatInfo> seenCats;
        bool hasTrimConflict = false;
        auto findCatInfo = [&](const std::string& baseName) -> FolderModeCatInfo* {
            for (auto& info : seenCats) {
                if (!strcasecmp(info.baseName.c_str(), baseName.c_str())) return &info;
            }
            return nullptr;
        };
        for (const auto& rp : scanRoots) {
            const std::string& absRoot = rp.first;
            const std::string& rootLabel = rp.second;
            std::vector<std::string> subs;
            listSubdirs(absRoot, subs);
            for (const auto& sub : subs) {
                if (isBlacklistedCategoryFolderNoRename(rootLabel, sub, absRoot)) continue;
                std::string subAbs = joinDirFile(absRoot, sub.c_str());
                if (isGameContentFolder(subAbs)) continue; // games + TG16 are never categories
                std::string baseName = stripCategoryPrefixes(sub, gclCfg.catsort != 0);
                FolderModeCatInfo* info = findCatInfo(baseName);
                if (!info) {
                    seenCats.push_back(FolderModeCatInfo());
                    seenCats.back().baseName = baseName;
                    seenCats.back().longestChildLen = 1;
                    info = &seenCats.back();
                }
                if (rootLabel.rfind("PSP/GAME", 0) == 0) {
                    const int categoryLen = folderModeCategoryNameLenForSettings(baseName, prefixSetting, catsortSetting);
                    if (!hasTrimConflict &&
                        !folderModeCanAssignUniqueTrimmedNamesInPath(subAbs, gclFoldersMaxNameSum() - categoryLen)) {
                        hasTrimConflict = true;
                        state.hasTooLongCategory = true;
                        state.tooLongCategoryName = baseName;
                    }
                    forEachEntry(subAbs, [&](const SceIoDirent& e) {
                        if (!FIO_S_ISDIR(e.d_stat.st_mode)) return;
                        std::string childName = e.d_name;
                        if (childName == "." || childName == "..") return;
                        std::string childPath = joinDirFile(subAbs, childName.c_str());
                        if (!findEbootCaseInsensitive(childPath).empty()) {
                            int childLen = (int)childName.size();
                            if (childLen > info->longestChildLen) info->longestChildLen = childLen;
                        }
                    });
                }
            }
        }
        state.realCategoryCount = (int)seenCats.size();
        if (!hasTrimConflict) {
            for (const auto& info : seenCats) {
                const int categoryLen = folderModeCategoryNameLenForSettings(info.baseName, prefixSetting, catsortSetting);
                if (!state.hasTooLongCategory &&
                    categoryLen + info.longestChildLen > gclFoldersMaxNameSum()) {
                    state.hasTooLongCategory = true;
                    state.tooLongCategoryName = info.baseName;
                }
            }
        }
        return state;
    }
    FolderModeConstraints computeFolderModeConstraints(uint32_t uncSetting,
                                                       uint32_t prefixSetting = gclCfg.prefix,
                                                       uint32_t catsortSetting = gclCfg.catsort) const {
        FolderModeConstraints constraints;
        // The bundled plugin on 6.60/6.61 has no folder count limit, and only a 126-character
        // one on names: don't spend a scan of every category folder on that.
        if (gclBundledPluginExtras()) return constraints;
        std::vector<std::string> devices;
        collectFolderModeDevices(devices);
        for (const auto& dev : devices) {
            FolderModeDeviceState state = scanFolderModeStateForDevice(dev, uncSetting, prefixSetting, catsortSetting);
            const int effectiveCount = state.realCategoryCount + (state.uncEnabled ? 1 : 0);
            if (effectiveCount > gclFoldersMaxCategories()) {
                constraints.foldersAllowed = false;
                constraints.overFolderLimit = true;
            }
            if (state.hasTooLongCategory) {
                constraints.foldersAllowed = false;
                constraints.tooLongCategory = true;
                if (constraints.tooLongCategoryName.empty()) {
                    constraints.tooLongCategoryName = state.tooLongCategoryName;
                }
            }
        }
        return constraints;
    }
    bool uncategorizedChoiceExceedsFoldersLimit(uint32_t uncSetting) const {
        if (gclBundledPluginExtras()) return false;   // no folder limit
        std::vector<std::string> devices;
        collectFolderModeDevices(devices);
        for (const auto& dev : devices) {
            FolderModeDeviceState state = scanFolderModeStateForDevice(dev, uncSetting);
            const int effectiveCount = state.realCategoryCount + (state.uncEnabled ? 1 : 0);
            if (effectiveCount > gclFoldersMaxCategories()) return true;
        }
        return false;
    }
    bool currentDeviceAtFoldersCategoryLimit() const {
        if (!gclIsFolderMode(gclCfg.mode) || gclBundledPluginExtras()) return false;
        FolderModeDeviceState state = scanFolderModeStateForDevice(currentDevice, gclCfg.uncategorized);
        const int effectiveCount = state.realCategoryCount + (state.uncEnabled ? 1 : 0);
        return effectiveCount >= gclFoldersMaxCategories();
    }
    int maxCategoryBaseCharsForFoldersMode(const std::string& dev, const std::string& categoryDisplayName) const {
        if (!gclIsFolderMode(gclCfg.mode) || gclBundledPluginExtras()) return 64;

        const std::string root = rootPrefix(dev);
        if (root.empty() || categoryDisplayName.empty()) return std::min(64, gclFoldersMaxNameSum() - 1);

        const char* gameRoots[] = {"PSP/GAME/","PSP/GAME150/"};
        int longestChildLen = 0;
        for (auto gameRoot : gameRoots) {
            const std::string catPath = root + std::string(gameRoot) + categoryDisplayName;
            forEachEntry(catPath, [&](const SceIoDirent& e) {
                if (!FIO_S_ISDIR(e.d_stat.st_mode)) return;
                std::string name = e.d_name;
                if (name == "." || name == "..") return;
                std::string childPath = joinDirFile(catPath, name.c_str());
                if (!findEbootCaseInsensitive(childPath).empty()) {
                    int len = (int)name.size();
                    if (len > longestChildLen) longestChildLen = len;
                }
            });
        }

        if (longestChildLen < 1) longestChildLen = 1;
        const std::string baseName = stripCategoryPrefixes(categoryDisplayName);
        int prefixLen = (int)categoryDisplayName.size() - (int)baseName.size();
        if (prefixLen < 0) prefixLen = 0;
        return std::min(64, gclFoldersMaxNameSum() - longestChildLen - prefixLen);
    }
    bool hasSameDeviceMoveCopyDestinationForCurrentSelection() const {
        const bool gclOn = (gclArkOn || gclProOn);
        if (!gclOn) return false;

        auto vecHasCaseInsensitive = [](const std::vector<std::string>& v, const std::string& s) -> bool {
            for (const auto& x : v) {
                if (!strcasecmp(x.c_str(), s.c_str())) return true;
            }
            return false;
        };
        auto parseCategoryFromFullPath = [](const std::string& full, GameItem::Kind kind) -> std::string {
            std::string sub = KfeFileOps::subrootFor(full, kind);
            std::string tail = KfeFileOps::afterSubroot(full, sub);
            std::string cat, leaf;
            KfeFileOps::parseCategoryFromPath(tail, cat, leaf);
            return cat; // "" => Uncategorized
        };

        std::vector<std::string> srcCats;
        bool srcHasUncategorized = false;
        auto addSource = [&](const std::string& path, GameItem::Kind kind) {
            std::string cat = parseCategoryFromFullPath(path, kind);
            if (cat.empty()) { srcHasUncategorized = true; return; }
            if (!vecHasCaseInsensitive(srcCats, cat)) srcCats.push_back(cat);
        };

        if (!checked.empty()) {
            for (const auto& gi : workingList) {
                if (checked.find(gi.path) == checked.end()) continue;
                addSource(gi.path, gi.kind);
            }
        } else if (selectedIndex >= 0 && selectedIndex < (int)workingList.size()) {
            addSource(workingList[selectedIndex].path, workingList[selectedIndex].kind);
        } else {
            return false;
        }

        bool hasRealCategoryDestination = false;
        for (const auto& cat : categoryNames) {
            if (!vecHasCaseInsensitive(srcCats, cat)) {
                hasRealCategoryDestination = true;
                break;
            }
        }
        const bool uncDest = isUncategorizedEnabledForDevice(currentDevice) && !srcHasUncategorized;
        return hasRealCategoryDestination || uncDest;
    }

    // ---- Lightweight cache patch: update in-memory categories without rescanning disk ----
    void patchCategoryCacheFromSettings(bool forceStripNumbers = false, bool preferOnDiskNames = false){
        const bool stripNumbers = forceStripNumbers || gclCfg.catsort;
        // 1) Collect bases and existing numbers from current cache keys (skip "Uncategorized")
        std::set<std::string, bool(*)(const std::string&, const std::string&)> baseSet(
            [](const std::string& a, const std::string& b){ return strcasecmp(a.c_str(), b.c_str()) < 0; }
        );
        std::map<std::string, std::vector<int>> baseExistingNums;

        const bool hasUncat = (categories.find("Uncategorized") != categories.end());
        (void)hasUncat; // silence unused warning if compiled out elsewhere

        for (const auto& kv : categories){
            const std::string& key = kv.first;
            if (!strcasecmp(key.c_str(), "Uncategorized")) continue; // never renumber/rename this pseudo-folder

            std::string base = stripCategoryPrefixes(key, stripNumbers);
            if (isBlacklistedBaseNameFor(currentDevice, base)) continue;
            baseSet.insert(base);
            int n = extractLeadingXXAfterOptionalCAT(key.c_str());
            if (n > 0) baseExistingNums[base].push_back(n);
        }

        if (baseSet.empty()){
            std::map<std::string, std::vector<GameItem>> keep;
            auto unc = categories.find("Uncategorized");
            if (unc != categories.end()) keep.emplace("Uncategorized", std::move(unc->second));
            categories.swap(keep);

            categoryNames.clear();
            hasCategories = false;

            std::string key = rootPrefix(currentDevice);
            auto &snap = deviceCache[key].snap;
            std::map<std::string, std::vector<GameItem>> snapKeep;
            auto uncSnap = snap.categories.find("Uncategorized");
            if (uncSnap != snap.categories.end()) snapKeep.emplace("Uncategorized", uncSnap->second);
            snap.categories.swap(snapKeep);
            snap.categoryNames.clear();
            snap.hasCategories = false;
            return;
        }

        // 2) Build sorted base list
        std::vector<std::string> baseList(baseSet.begin(), baseSet.end());
        std::sort(baseList.begin(), baseList.end(),
                [](const std::string& a, const std::string& b){ return strcasecmp(a.c_str(), b.c_str()) < 0; });

        // 3) Number them (see assignCategoryNumbers)
        std::map<std::string,int> assigned = assignCategoryNumbers(baseList, baseExistingNums);

        // Optional: use on-disk names as the source of truth (prevents cache drift if renames fail).
        std::unordered_map<std::string, std::string> diskNameByBase;
        if (preferOnDiskNames && !currentDevice.empty()) {
            auto chooseDiskName = [&](const std::string& base, const std::string& candidate){
                std::string& cur = diskNameByBase[base];
                if (cur.empty()) { cur = candidate; return; }

                const std::string want = formatCategoryNameFromBase(base, assigned[base]);
                if (!strcasecmp(candidate.c_str(), want.c_str())) { cur = candidate; return; }
                if (!strcasecmp(cur.c_str(), want.c_str())) return;

                const bool candNum = (extractLeadingXXAfterOptionalCAT(candidate.c_str()) > 0);
                const bool curNum  = (extractLeadingXXAfterOptionalCAT(cur.c_str()) > 0);

                if (gclCfg.catsort) {
                    if (candNum && !curNum) { cur = candidate; return; }
                } else {
                    if (!candNum && curNum) { cur = candidate; return; }
                }
            };
            auto scanRoot = [&](const char* r){
                std::string abs = currentDevice + std::string(r);
                std::vector<std::string> subs;
                listSubdirs(abs, subs);
                for (auto &sub : subs) {
                    std::string subAbs = joinDirFile(abs, sub.c_str());
                    if (isGameContentFolder(subAbs)) continue; // skip real games + TG16
                    std::string base = stripCategoryPrefixes(sub, stripNumbers);
                    if (base.empty()) continue;
                    chooseDiskName(base, sub);
                }
            };
            scanRoot("ISO/");
            scanRoot("PSP/GAME/");
            scanRoot("PSP/GAME150/");
        }

        // 4) Re-key the categories map (and each GameItem.path), carrying "Uncategorized" through unchanged.
        std::map<std::string, std::vector<GameItem>> newCats;
        std::vector<std::pair<std::string, std::string>> oldToNew; // capture display-name rewrites

        for (auto &kv : categories){
            const std::string& oldCat = kv.first;

            if (!strcasecmp(oldCat.c_str(), "Uncategorized")) {
                newCats.emplace("Uncategorized", std::move(kv.second));
                continue;
            }

            std::string base = stripCategoryPrefixes(oldCat, stripNumbers);
            if (isBlacklistedBaseNameFor(currentDevice, base)) continue;
            std::string want = formatCategoryNameFromBase(base, assigned[base]);
            if (preferOnDiskNames) {
                auto itDisk = diskNameByBase.find(base);
                if (itDisk != diskNameByBase.end()) want = itDisk->second;
            }

            if (strcasecmp(oldCat.c_str(), want.c_str()) != 0) {
                // Category display name changed -> update each GameItem.path
                std::vector<GameItem> moved = std::move(kv.second);
                for (auto &gi : moved) {
                    replaceCatSegmentInItem(oldCat, want, gi);
                }
                oldToNew.emplace_back(oldCat, want);
                newCats.emplace(want, std::move(moved));
            } else {
                newCats.emplace(want, std::move(kv.second));
            }
        }
        categories.swap(newCats);

        // --- Remap "no icon" memoization set after category display rewrites ---
        if (!oldToNew.empty() && !noIconPaths.empty()) {
            std::unordered_set<std::string> remapped;
            remapped.reserve(noIconPaths.size());
            for (const auto &p : noIconPaths) {
                std::string q = p;
                for (const auto &m : oldToNew) {
                    replaceCatSegmentInPath(m.first, m.second, q);
                }
                remapped.insert(std::move(q));
            }
            noIconPaths.swap(remapped);
        }
        // --- Carry currently selected ICON0 across the key rewrite ---
        if (!oldToNew.empty()
            && selectionIconTex
            && selectionIconTex != placeholderIconTexture
            && !selectionIconKey.empty())
        {
            std::string newKey = selectionIconKey;
            for (const auto &m : oldToNew) {
                replaceCatSegmentInPath(m.first, m.second, newKey);
            }
            if (newKey != selectionIconKey) {
                iconCarryTex     = selectionIconTex;     // ensureSelectionIcon() will reattach immediately
                iconCarryForPath = newKey;
                selectionIconTex = nullptr;
                selectionIconKey.clear();
            }
        }

        // Rebuild categoryNames (includes "Uncategorized" exactly as-is)
        categoryNames.clear();
        for (auto &kv : categories) {
            if (!strcasecmp(kv.first.c_str(), "Uncategorized")) continue; // never put this into categoryNames
            categoryNames.push_back(kv.first);
        }

        // Existing sorting code can remain; "Uncategorized" will sort by its plain name
        // and is unaffected by XX/CAT_ since it has none.
        if (gclCfg.catsort){
            std::sort(categoryNames.begin(), categoryNames.end(), [](const std::string& a, const std::string& b){
                auto parseXX = [](const std::string& s)->int{
                    const char* p = s.c_str();
                    if (startsWithCAT(p)) p += 4;
                    if (p[0] >= '0' && p[0] <= '9' && p[1] >= '0' && p[1] <= '9')
                        return (p[0]-'0')*10 + (p[1]-'0');
                    return 0;
                };
                int ax = parseXX(a), bx = parseXX(b);
                if (ax > 0 || bx > 0){
                    if (ax != bx) return ax < bx;
                    return strcasecmp(a.c_str(), b.c_str()) < 0;
                }
                return strcasecmp(a.c_str(), b.c_str()) < 0;
            });
        } else {
            sortCategoryNamesByMtime(categoryNames, currentDevice);
        }
        hasCategories = !categoryNames.empty();

        // --- Mirror into device snapshot so cached rebuilds keep the new order & paths ---
        {
            std::string key = rootPrefix(currentDevice);
            auto &snap = deviceCache[key].snap;

            // Re-key snapshot categories with the same mapping (and rewrite GameItem.path)
            std::map<std::string, std::vector<GameItem>> snapNewCats;
            for (auto &kv : snap.categories) {
                const std::string& disp = kv.first;
                if (!strcasecmp(disp.c_str(), "Uncategorized")) {
                    snapNewCats.emplace("Uncategorized", kv.second); // keep as-is
                    continue;
                }
                std::string base = stripCategoryPrefixes(disp, stripNumbers);
                if (isBlacklistedBaseNameFor(currentDevice, base)) continue;
                std::string want = formatCategoryNameFromBase(base, assigned[base]);

                if (strcasecmp(disp.c_str(), want.c_str()) != 0) {
                    std::vector<GameItem> moved = kv.second; // copy; snapshot not moved-from elsewhere
                    for (auto &gi : moved) {
                        replaceCatSegmentInItem(disp, want, gi);
                    }
                    snapNewCats.emplace(want, std::move(moved));
                } else {
                    snapNewCats.emplace(want, kv.second);
                }
            }
            snap.categories.swap(snapNewCats);

            // Rebuild snapshot categoryNames to match
            snap.categoryNames.clear();
            for (auto &kv : snap.categories) {
                if (!strcasecmp(kv.first.c_str(), "Uncategorized")) continue;
                snap.categoryNames.push_back(kv.first);
            }
            if (gclCfg.catsort) {
                std::sort(snap.categoryNames.begin(), snap.categoryNames.end(), [](const std::string& a, const std::string& b){
                    auto parseXX = [](const std::string& s)->int{
                        const char* p = s.c_str();
                        if (startsWithCAT(p)) p += 4;
                        if (p[0] >= '0' && p[0] <= '9' && p[1] >= '0' && p[1] <= '9')
                            return (p[0]-'0')*10 + (p[1]-'0');
                        return 0;
                    };
                    int ax = parseXX(a), bx = parseXX(b);
                    if (ax > 0 || bx > 0) return (ax != bx) ? ax < bx : (strcasecmp(a.c_str(), b.c_str()) < 0);
                    return strcasecmp(a.c_str(), b.c_str()) < 0;
                });
            } else {
                sortCategoryNamesByMtime(snap.categoryNames, currentDevice);
            }
            snap.hasCategories = !snap.categoryNames.empty();
        }
    }




    static bool isPspGo() {
        return kuKernelGetModel() == 4;
    }

    // Panel geometry measured from the text that has to fit, rather than guessed.
    struct UsbPanelMetrics { int w; int pxPerChar; int wrapTweak; };
    UsbPanelMetrics usbPanelMetrics() {
        const float subScale = 0.7f;          // matches setSubtitleStyle below
        const char* warnText = TR("ui_usb_warn_epinephrine", "Not compatible with Epinephrine <7.");
        const int   padX     = 10;
        const int   rightPad = 8;             // breathing room after the final period

        float iconW = 0.0f;
        if (warningIconTexture && warningIconTexture->data && warningIconTexture->height > 0)
            iconW = (float)warningIconTexture->width * (12.0f / (float)warningIconTexture->height);

        const float textW = measureTextWidth(subScale, warnText);
        const int   len   = (int)strlen(warnText);

        UsbPanelMetrics m;
        m.w = (int)((float)padX + iconW + 4.0f + textW + (float)rightPad + 0.5f);
        const int innerW = m.w - padX * 2;

        // Use the real per-character width of this text, so lines that do wrap end
        // up inside the panel instead of spilling past it.
        m.pxPerChar = (len > 0) ? (int)((textW / (float)len) + 0.5f) : 9;
        if (m.pxPerChar < 4) m.pxPerChar = 4;

        // Let exactly the warning line's character count through -- token, space and
        // text -- so it stays on one line while the longer lines still wrap.
        const int counted = (int)strlen(KFE_WARN_TOKEN) + 1 + len;
        const int tweak   = counted * m.pxPerChar - innerW;
        m.wrapTweak = (tweak > 0) ? tweak : 0;
        return m;
    }

    // The "not Vita-compatible" caveat only applies when there is no Adrenaline
    // USB bridge to fall back on. With one resolved, USB genuinely works on a
    // Vita, so the warning (and its icon) would be untrue.
    static const char* usbWaitingMessage() {
        if (AdrUsbAvailable())
            return TR("ui_usb_connect_adr", "Connect to PC...\nMounting the Memory Stick on the host. Keep this screen open until you are done.");
        // MessageBox keeps the pointer: rebuild only when the language changes.
        static std::string msg;
        static int msgGen = -1;
        if (msgGen != kfei18n::generation()) {
            msg = std::string(TR("ui_usb_connect", "Connect to PC...\nOn PSP Go, Bluetooth must be turned off in the System Settings.")) +
                  "\n" KFE_WARN_TOKEN " " + TR("ui_usb_warn_epinephrine", "Not compatible with Epinephrine <7.");
            msgGen = kfei18n::generation();
        }
        return msg.c_str();
    }

    // Adrenaline v8 can expose a configured Vita System Storage location as
    // ef0: to EFAWARE homebrew, even though the device is not a PSP Go.
    //
    // Probing the device alone is not enough: under ARK-4 and ARK-5 on a Vita the
    // ef0: node still answers while nothing backs it, so System Storage would be
    // listed and then fail in use. Only Adrenaline 8 / Epinephrine really provides
    // it, so once ef0: answers on something that is not a PSP Go, the CFW gets the
    // final say.
    static bool hasSystemStorage() {
        if (isPspGo()) return true;                  // real PSP Go: ef0 is its internal storage
        if (!DeviceExists("ef0:/")) return false;
        // Only the Adrenaline CEF backs System Storage. Under ARK the CEF is
        // replaced, so there is nothing to ask -- and checking here means ARK
        // never walks a module export table during boot just to answer this.
        if (!isAdrenaline()) return false;
        return AdrEfEnabled();
    }

    // Find the visible row index of a category name inside the current Categories screen.
    // This accounts for the top "Category Settings" row and the bottom "Uncategorized" row.
    int findCategoryRowByName(const std::string& name) const {
        for (int i = 0; i < (int)entries.size(); ++i) {
            if (!FIO_S_ISDIR(entries[i].d_stat.st_mode)) continue; // categories are shown as DIR rows
            if (!strcasecmp(entries[i].d_name, name.c_str())) return i;
        }
        return 0;
    }

    // ===== Category numbering & naming helpers/enforcement =====

    static inline bool hasTwoDigitsAfter(const char* p){
        return p && p[0] >= '0' && p[0] <= '9' && p[1] >= '0' && p[1] <= '9';
    }

    static int extractLeadingXXAfterOptionalCAT(const char* name){
        if (!name) return 0;
        const char* s = name;
        if (startsWithCAT(s)) s += 4;
        if (hasTwoDigitsAfter(s)) return (s[0]-'0')*10 + (s[1]-'0');
        return 0;
    }

    // Strip CAT_, XX, or CAT_XX from a display/category folder name to its base.
    static std::string stripCategoryPrefixes(const std::string& in, bool stripNumbers){
        std::string s = in;
        if (startsWithCAT(s.c_str())) {
            s.erase(0, 4); // remove "CAT_"
        }
        if (stripNumbers && hasTwoDigitsAfter(s.c_str())) {
            s.erase(0, 2);
        }
        return s;
    }
    static std::string stripCategoryPrefixes(const std::string& in){
        return stripCategoryPrefixes(in, gclCfg.catsort != 0);
    }

    void sortCategoryNamesByMtime(std::vector<std::string>& names, const std::string& dev) const {
        if (names.size() < 2) return;
        std::unordered_map<std::string, u64> mt;
        mt.reserve(names.size());
        for (const auto& n : names) {
            mt[n] = categoryFolderMtime(dev, n);
        }
        std::sort(names.begin(), names.end(),
            [&](const std::string& a, const std::string& b){
                u64 ta = mt[a], tb = mt[b];
                if (ta != tb) return ta > tb; // newest first
                return strcasecmp(a.c_str(), b.c_str()) < 0;
            });
    }

    // Find the enforced on-disk folder name for a base (e.g., base "ARPG" -> "CAT_03ARPG" or "03ARPG")
    static std::string findDisplayNameForCategoryBase(const std::string& dev, const std::string& base) {
        const char* roots[] = { "ISO/","PSP/GAME/","PSP/GAME150/" };
        for (auto r : roots) {
            std::string absRoot = dev + std::string(r);
            std::vector<std::string> subs;
            listSubdirs(absRoot, subs); // class-static helper
            for (auto& sub : subs) {
                // Skip real game folders; only consider category folders
                std::string subAbs = joinDirFile(absRoot, sub.c_str());
                if (isGameContentFolder(subAbs)) continue; // skip real games + TG16
                if (!strcasecmp(stripCategoryPrefixes(sub).c_str(), base.c_str())) {
                    return sub; // enforced on-disk name we want
                }
            }
        }
        return base; // fallback (shouldn't happen immediately after enforcement)
    }

    // The "##" each category base gets (0 = none: Sort is off). `existing` holds the numbers
    // its folders carry now. Compact (the default): 01..N with no gaps -- a number already in
    // 1..N is kept and the rest fill the gaps in alphabetical order. Not compact: every number
    // already there (01-99) is kept, and a category without one goes after the highest.
    // Either way all the folders of one base (ISO/, PSP/GAME/) share its number, and two bases
    // never share one: the alphabetically first keeps it and the other is renumbered.
    static std::map<std::string,int> assignCategoryNumbers(const std::vector<std::string>& baseList,
                                                           const std::map<std::string, std::vector<int>>& existing) {
        if (!gclCompactLoaded) gclLoadCompactSetting();
        const bool compact = gclCompactNumbers;
        const int most = compact ? (int)baseList.size() : 99;
        std::set<int> used;
        std::map<std::string,int> assigned;

        for (const auto& base : baseList) {
            auto it = existing.find(base);
            if (it == existing.end()) continue;
            int keep = 0;   // the smallest valid number this base has
            for (int n : it->second) {
                if (n >= 1 && n <= most) keep = (keep == 0) ? n : std::min(keep, n);
            }
            if (keep > 0 && !used.count(keep)) { assigned[base] = keep; used.insert(keep); }
        }

        if (!gclCfg.catsort) {
            // Sorting off: numbers aren't rendered, but keep the map complete
            for (const auto& base : baseList) if (!assigned.count(base)) assigned[base] = 0;
            return assigned;
        }

        int next = (compact || used.empty()) ? 1 : *used.rbegin() + 1;
        for (const auto& base : baseList) {
            if (assigned.count(base)) continue;
            while (next <= most && used.count(next)) ++next;
            if (next > most && !compact) {
                // past 99: take the lowest free number instead
                next = 1;
                while (next <= most && used.count(next)) ++next;
            }
            if (next > most) { assigned[base] = 0; continue; }
            assigned[base] = next;
            used.insert(next);
            ++next;
        }
        return assigned;
    }

    // Sort on and Compact Category Numbers off: a "##" the user types in front of a category
    // name (new or renamed) is kept instead of being replaced by the next free number.
    static bool gclKeepTypedNumbers() {
        if (!gclCompactLoaded) gclLoadCompactSetting();
        return gclCfg.catsort != 0 && !gclCompactNumbers;
    }

    // Numbers for categories in a new on-screen order when Compact is off. `old` is each
    // category's current number (0 = none) in the new order; the result rises strictly down the
    // list within 01..99. The categories the user didn't move (the longest run still in rising
    // order) keep their numbers whenever the order allows -- a 99 at the bottom stays 99. When
    // the order can't allow it, as few of them as possible are renumbered, by as little as
    // possible. The moved ones take the number nearest their old one that fits where they are
    // now; one with no number takes the lowest that fits.
    static std::vector<int> numbersKeepingOrder(const std::vector<int>& old) {
        const int n = (int)old.size();
        std::vector<int> out(n, 0);
        if (n == 0) return out;
        if (n > 99) { for (int i = 0; i < n; ++i) out[i] = i + 1; return out; }

        // Which categories stayed put: those in a longest strictly rising run of old numbers.
        // When more than one run is longest (a swap: either one could be the moved one), every
        // category in any of them counts, so the cheaper reading wins below.
        std::vector<int> upTo(n, 0), onFrom(n, 0);
        int longest = 0;
        for (int i = 0; i < n; ++i) {
            if (old[i] < 1 || old[i] > 99) continue;
            upTo[i] = 1;
            for (int j = 0; j < i; ++j)
                if (upTo[j] > 0 && old[j] < old[i] && upTo[j] + 1 > upTo[i]) upTo[i] = upTo[j] + 1;
            if (upTo[i] > longest) longest = upTo[i];
        }
        for (int i = n - 1; i >= 0; --i) {
            if (old[i] < 1 || old[i] > 99) continue;
            onFrom[i] = 1;
            for (int j = i + 1; j < n; ++j)
                if (onFrom[j] > 0 && old[j] > old[i] && onFrom[j] + 1 > onFrom[i]) onFrom[i] = onFrom[j] + 1;
        }
        std::vector<bool> stayed(n, false);
        for (int i = 0; i < n; ++i) stayed[i] = upTo[i] > 0 && upTo[i] + onFrom[i] - 1 == longest;

        const long long INF = (long long)1 << 60;
        auto cost = [&](int i, int v) -> long long {
            if (old[i] <= 0) return 0;                      // no number yet: lowest that fits (ties go low)
            const long long d = v > old[i] ? v - old[i] : old[i] - v;
            if (!stayed[i]) return d;                       // moved: nearest its old number
            return d ? 1000000 + d * 1000 : 0;              // stayed: renumber few, and by little
        };
        // best[i][v]: cheapest numbering of categories 0..i with category i on v (1..99)
        std::vector<std::vector<long long>> best(n, std::vector<long long>(100, INF));
        std::vector<std::vector<int>> from(n, std::vector<int>(100, 0));
        for (int v = 1; v <= 99; ++v) best[0][v] = cost(0, v);
        for (int i = 1; i < n; ++i) {
            long long low = INF; int lowAt = 0;             // cheapest best[i-1][u] with u < v
            for (int v = 2; v <= 99; ++v) {
                if (best[i - 1][v - 1] < low) { low = best[i - 1][v - 1]; lowAt = v - 1; }
                if (low < INF) { best[i][v] = low + cost(i, v); from[i][v] = lowAt; }
            }
        }
        int v = 1;
        for (int u = 1; u <= 99; ++u) if (best[n - 1][u] < best[n - 1][v]) v = u;
        for (int i = n - 1; i >= 0; --i) { out[i] = v; v = from[i][v]; }
        return out;
    }

    // Is sort number `n` already used on `dev` by a category other than `selfA` / `selfB`?
    // Only folders carrying that number are looked at, so this stays cheap.
    static bool categoryNumberTakenByOther(const std::string& dev, int n,
                                           const std::string& selfA, const std::string& selfB) {
        if (n <= 0) return false;
        const char* roots[] = {"ISO/", "PSP/GAME/", "PSP/GAME150/"};
        for (auto r : roots) {
            const std::string absRoot = dev + std::string(r);
            std::vector<std::string> subs;
            listSubdirs(absRoot, subs);
            for (auto& sub : subs) {
                if (extractLeadingXXAfterOptionalCAT(sub.c_str()) != n) continue;
                const std::string base = stripCategoryPrefixes(sub, true);
                if (!strcasecmp(base.c_str(), selfA.c_str()) || !strcasecmp(base.c_str(), selfB.c_str())) continue;
                if (isGameContentFolder(joinDirFile(absRoot, sub.c_str()))) continue;
                if (isBlacklistedCategoryFolderNoRename(std::string(r), sub, absRoot)) continue;
                return true;
            }
        }
        return false;
    }

    // Build the final folder name from a base + index according to current settings.
    static std::string formatCategoryNameFromBase(const std::string& base, int idx /*1-based*/){
        if (!strcasecmp(base.c_str(), "Uncategorized")) return "Uncategorized";

        char num[8]; num[0] = 0;
        if (gclCfg.catsort) snprintf(num, sizeof(num), "%02d", idx); // only when Sort=ON

        if (gclCfg.catsort) {
            // Sort ON -> numbers are part of the on-disk name
            if (gclCfg.prefix) return std::string("CAT_") + num + base; // CAT_XXbase
            else               return std::string(num) + base;          // XXbase
        } else {
            // Sort OFF -> numbers must not appear on disk
            if (gclCfg.prefix) return std::string("CAT_") + base;       // CAT_base
            else               return base;                             // base
        }
    }




    // Only blacklist ISO/VIDEO as a non-category (per plugin behavior) plus user-defined blacklist.
    static bool isBlacklistedCategoryFolder(const std::string& rootLabel, const std::string& sub,
                                            const std::string& absRoot, bool forceStripNumbers = false){
        // rootLabel is like "ISO/", "PSP/GAME/", etc.
        if (!strcasecmp(rootLabel.c_str(), "ISO/") && !strcasecmp(sub.c_str(), "VIDEO")) return true;
        if (!blacklistActive()) return false;

        const bool stripNumbers = forceStripNumbers || gclCfg.catsort;
        std::string base = stripCategoryPrefixes(sub, stripNumbers);
        if (isBlacklistedBaseNameFor(absRoot, base)) {
            if (strcasecmp(sub.c_str(), base.c_str()) != 0) {
                renameIfExists(absRoot, sub, base); // strip CAT_/## from blacklisted folders
            }
            return true;
        }
        return false;
    }

    // Enumerate immediate subfolders under a root.
    static void listSubdirs(const std::string& root, std::vector<std::string>& out){
        forEachEntry(root, [&](const SceIoDirent& e){
            if (FIO_S_ISDIR(e.d_stat.st_mode)){
                std::string n = e.d_name;
                if (n != "." && n != "..") out.push_back(n);
            }
        });
    }

    // Merge src -> dst, preferring existing entries in dst (src duplicates are deleted).
    static bool mergeDirPreferDest(const std::string& srcDir, const std::string& dstDir){
        if (!dirExists(srcDir) || !dirExists(dstDir)) return false;

        SceUID d = kfeIoOpenDir(srcDir.c_str());
        if (d < 0) return false;

        bool ok = true;
        SceIoDirent ent; memset(&ent, 0, sizeof(ent));
        while (kfeIoReadDir(d, &ent) > 0) {
            if (!strcmp(ent.d_name, ".") || !strcmp(ent.d_name, "..")) { memset(&ent,0,sizeof(ent)); continue; }

            std::string s = joinDirFile(srcDir, ent.d_name);
            std::string t = joinDirFile(dstDir, ent.d_name);

            if (FIO_S_ISDIR(ent.d_stat.st_mode)) {
                if (dirExists(t)) {
                    if (!mergeDirPreferDest(s, t)) ok = false;
                    int rr = sceIoRmdir(s.c_str());
                    if (rr < 0) { ok = false; logf("cat merge: rmdir fail %s rc=%d", s.c_str(), rr); }
                } else {
                    int rr = sceIoRename(s.c_str(), t.c_str());
                    if (rr < 0) { ok = false; logf("cat merge: rename dir fail %s -> %s rc=%d", s.c_str(), t.c_str(), rr); }
                }
            } else {
                if (pathExists(t)) {
                    logf("cat merge: conflict keep dst %s", t.c_str());
                    int rr = sceIoRemove(s.c_str());
                    if (rr < 0) { ok = false; logf("cat merge: remove src fail %s rc=%d", s.c_str(), rr); }
                } else {
                    int rr = sceIoRename(s.c_str(), t.c_str());
                    if (rr < 0) { ok = false; logf("cat merge: rename file fail %s -> %s rc=%d", s.c_str(), t.c_str(), rr); }
                }
            }

            memset(&ent, 0, sizeof(ent));
            sceKernelDelayThread(0);
        }
        kfeIoCloseDir(d);

        return ok;
    }

    static bool mergeCategoryFolders(const std::string& absRoot,
                                     const std::string& from,
                                     const std::string& to) {
        std::string src = joinDirFile(absRoot, from.c_str());
        std::string dst = joinDirFile(absRoot, to.c_str());
        if (!dirExists(src) || !dirExists(dst)) return false;
        // Never fold a TurboGrafx16 folder into anything, or anything into one.
        if (isTurboGrafx16Folder(src) || isTurboGrafx16Folder(dst)) return false;
        if (isIsoVideoFolder(absRoot, from) || isIsoVideoFolder(absRoot, to)) return false;

        logInit();
        logf("cat merge: %s -> %s", src.c_str(), dst.c_str());
        bool ok = mergeDirPreferDest(src, dst);
        if (ok) updateHiddenAppPathsForFolderRename(absRoot, from, to);
        int rr = sceIoRmdir(src.c_str());
        if (rr < 0) { ok = false; logf("cat merge: source not empty %s rc=%d", src.c_str(), rr); }
        logClose();

        return ok;
    }

    static bool normalizeCategoryFolderForBase(const std::string& absRoot,
                                               const std::vector<std::string>& subs,
                                               const std::string& base,
                                               const std::string& want,
                                               bool stripNumbers) {
        std::vector<std::string> matches;
        matches.reserve(subs.size());
        for (const auto &sub : subs) {
            if (strcasecmp(stripCategoryPrefixes(sub, stripNumbers).c_str(), base.c_str()) != 0) continue;
            std::string subAbs = joinDirFile(absRoot, sub.c_str());
            if (isGameContentFolder(subAbs)) continue; // skip real games + TG16 (never renamed)
            if (isIsoVideoFolder(absRoot, sub)) continue;
            matches.push_back(sub);
        }
        if (matches.empty()) return true;

        auto isWant = [&](const std::string& s){ return !strcasecmp(s.c_str(), want.c_str()); };
        bool haveWant = false;
        for (const auto& m : matches) {
            if (isWant(m)) { haveWant = true; break; }
        }

        std::string wantAbs = joinDirFile(absRoot, want.c_str());
        if (!haveWant) {
            if (dirExists(wantAbs)) {
                haveWant = true;
            } else {
                std::string primary = matches[0];
                renameIfExists(absRoot, primary, want);
                if (dirExists(wantAbs)) haveWant = true;
                else {
                    logInit();
                    logf("cat normalize: rename fail %s -> %s",
                         joinDirFile(absRoot, primary.c_str()).c_str(), wantAbs.c_str());
                    logClose();
                }
            }
        }

        bool ok = haveWant;
        if (haveWant) {
            for (const auto& m : matches) {
                if (isWant(m)) continue;
                // The primary match may already have been renamed above.
                if (!dirExists(joinDirFile(absRoot, m.c_str()))) continue;
                if (!mergeCategoryFolders(absRoot, m, want)) ok = false;
            }
        }
        return ok;
    }

    // Rename “from”→“to” if it exists and differs (ignores case-only changes).
    // TurboGrafx16 folders are never renamed, whatever the caller thinks they are.
    // Returns true only when the folder was actually renamed.
    static bool renameIfExists(const std::string& root, const std::string& from, const std::string& to){
        if (!strcasecmp(from.c_str(), to.c_str())) return false;
        std::string a = joinDirFile(root, from.c_str());
        std::string b = joinDirFile(root, to.c_str());
        if (!dirExists(a) || isIsoVideoFolder(root, from)) return false;
        if (isTurboGrafx16Folder(a)) {
            logInit();
            logf("renameIfExists SKIP (TG16): %s -> %s", a.c_str(), b.c_str());
            logClose();
            return false;
        }
        int rc = sceIoRename(a.c_str(), b.c_str());
        if (rc >= 0) {
            updateHiddenAppPathsForFolderRename(root, from, to);
            return true;
        }
        logInit();
        logf("renameIfExists FAIL: %s -> %s rc=%d", a.c_str(), b.c_str(), rc);
        logClose();
        return false;
    }

    // Enforce naming/numbering for category folders on a device, obeying rules:
    // • Leave folders that already have an XX number alone, UNLESS the number > total categories (then reassign).
    // • Never produce duplicate XX across different categories; if duplicates exist, keep the first by base (A→Z).
    // • Assign numbers to unnumbered bases in alphabetical order, filling the remaining 01..N slots without gaps.
    // • Respect "Use CAT prefix" (gclCfg.prefix) and "Sort Categories" (gclCfg.catsort).
    // • Skip game folders (subdirs that contain an EBOOT.PBP) and ISO/VIDEO.
    // • Skip game folders (subdirs that contain an EBOOT.PBP) and ISO/VIDEO.
    static void enforceCategorySchemeForDevice(const std::string& dev, bool forceStripNumbers = false){
        const char* isoRoots[]  = {"ISO/"};                // drop ISO/PSP/ as a root
        const char* gameRoots[] = {"PSP/GAME/","PSP/GAME150/"};

        // (absRoot, rootLabel)
        std::vector<std::pair<std::string,std::string>> roots;

        for (auto r : isoRoots)  roots.emplace_back(dev + std::string(r), std::string(r));
        for (auto r : gameRoots) roots.emplace_back(dev + std::string(r), std::string(r));

        // 1) Discover candidate bases (exclude EBOOT folders and blacklisted)
        std::unordered_set<std::string> baseSet;
        // Track existing numbers per base
        std::map<std::string, std::vector<int>> baseExistingNums;

        const bool stripNumbers = forceStripNumbers || gclCfg.catsort;

        for (auto &rp : roots){
            const std::string& absRoot  = rp.first;
            const std::string& rootLabel= rp.second;
            std::vector<std::string> subs;
            listSubdirs(absRoot, subs);
            for (auto &sub : subs){
                // Skip real game folders and TG16 folders first, so nothing below can rename them
                std::string subAbs = joinDirFile(absRoot, sub.c_str());
                if (isGameContentFolder(subAbs)) continue;
                if (isBlacklistedCategoryFolder(rootLabel, sub, absRoot, forceStripNumbers)) continue;

                std::string base = stripCategoryPrefixes(sub, stripNumbers);
                baseSet.insert(base);

                // Record any existing two-digit number (after optional CAT_)
                int n = extractLeadingXXAfterOptionalCAT(sub.c_str());
                if (n > 0) baseExistingNums[base].push_back(n);
            }
        }

        if (baseSet.empty()) return;

        // 2) Build sorted base list
        std::vector<std::string> baseList(baseSet.begin(), baseSet.end());
        std::sort(baseList.begin(), baseList.end(),
                [](const std::string& a, const std::string& b){ return strcasecmp(a.c_str(), b.c_str()) < 0; });

        // 3) Number them (see assignCategoryNumbers)
        std::map<std::string,int> assigned = assignCategoryNumbers(baseList, baseExistingNums);

        // 5) For each root, normalize any present variants → desired formatted name
        for (auto &rp : roots){
            const std::string& absRoot = rp.first;
            std::vector<std::string> subs;
            listSubdirs(absRoot, subs);

            for (const auto& base : baseList){
                const int idx = assigned[base];
                const std::string want = formatCategoryNameFromBase(base, idx);
                normalizeCategoryFolderForBase(absRoot, subs, base, want, stripNumbers);
            }
        }
    }






    static const char* gclConfigRoot() {
        // Category Lite keeps its central config on ms0: under Adrenaline,
        // even when the Vita's System Storage is exposed as ef0:.
        return isPspGo() ? "ef0:/" : "ms0:/";
    }

    static std::string gclConfigPath() {
        return std::string(gclConfigRoot()) + "seplugins/gclite.bin";
    }

    // Pick/drop state
    bool moving = false;

    intraFont*  font   = nullptr;
    intraFont*  fontJpn = nullptr;
    intraFont*  fontKr  = nullptr;
    intraFont*  fontChn = nullptr;   // gb3s1518.bwfon, loaded only for a Chinese UI
    MessageBox* msgBox = nullptr;
    FileOpsMenu* fileMenu = nullptr;
    OptionListMenu* optMenu = nullptr;   // ← NEW: modal option picker
    GroupedAlphaMenu* groupAlphaMenu = nullptr;  // R-hold "Grouped Alphabetize"

    // --- R-hold -> Grouped Alphabetize ---
    // Plain alphabetize moves to the *release* of R so that letting go at any
    // point during the countdown still performs the normal sort. Holding all the
    // way through opens the grouped modal instead and suppresses that sort.
    static const unsigned long long kGroupedAlphaPromptUs = 125000ULL;    // 0.125s before the prompt shows
    static const unsigned long long kGroupedAlphaCountUs  = 3000000ULL;   // then a 3..2..1 countdown
    bool rHoldActive = false;                 // R currently held in a content view
    unsigned long long rHoldStartUs = 0;
    bool rHoldSuppressAlpha = false;          // grouped modal opened; skip sort on release
    int  rHoldSecondsLeft = 0;                // >0 while the countdown box is up

    // The group ordering persists for the session so a second run starts from
    // whatever arrangement the user last chose.
    std::vector<int> groupedAlphaOrder;
    std::vector<std::string> optMenuOwnedLabels; // keep dynamic labels alive for OptionListMenu
    std::vector<std::string> optMenuOwnedWarnings; // keep dynamic warning text alive for OptionListMenu
    std::string msgBoxOwnedText; // keep transient MessageBox text alive
    static bool rootPickGcl;             // ← declaration only; no in-class initializer
    static bool rootKeepGclSelection;    // keep selection on "Game Categories:" after toggle
    bool inputWaitRelease = false;
    bool bulkSquareUncheck = false;

    // Which Categories Lite setting is currently being edited
    enum GclSettingKey { GCL_SK_None = -1, GCL_SK_LowMem = 0, GCL_SK_Mode = 1, GCL_SK_Prefix = 2, GCL_SK_Uncat = 3, GCL_SK_Sort = 4, GCL_SK_Blacklist = 5, GCL_SK_Compact = 6 };
    // What each Categories Settings row is. The rows above the divider only show when they apply
    // (Blacklist: CAT_ prefix on; Compact Category Numbers: Sort on), so rows are found by kind.
    enum GclRowKind { GCL_ROW_Blacklist, GCL_ROW_Compact, GCL_ROW_Mode, GCL_ROW_Prefix, GCL_ROW_Uncat, GCL_ROW_Sort };
    std::vector<int> gclRowKinds;
    int gclTopRowCount = 0;   // rows above the divider
    int gclRowKindAt(int i) const { return (i >= 0 && i < (int)gclRowKinds.size()) ? gclRowKinds[i] : -1; }
    int gclRowIndexOf(int kind) const {
        for (size_t i = 0; i < gclRowKinds.size(); ++i) if (gclRowKinds[i] == kind) return (int)i;
        return -1;
    }
    static GclSettingKey gclPending;
    bool gclBlacklistDirty = false;
    bool gclSettingsLowMemAtOpen = false;
    bool gclHardCheckDone = false;
    bool gclDeferredLegacyConvertPending = false;
    enum RunningAppWarningAction { RAW_None, RAW_Rename, RAW_Move, RAW_Copy };
    RunningAppWarningAction runningAppWarningPending = RAW_None;
    bool runningAppWarningBypass = false;

    // Track which kind of menu is open (content vs categories)
    enum MenuContext { MC_ContentOps, MC_CategoryOps, MC_SaveOrder };
    MenuContext menuContext = MC_ContentOps;

    // Debug overlay
    bool showDebugTimes = false; // ...
    bool showTitles     = false; // ...

    // ---- Categories sort mode (UI) ----
    bool catSortMode     = false;   // SELECT toggles this while in View_Categories
    int catScrollIndex = -1;
    unsigned long long catScrollStartUs = 0;
    int gameScrollIndex = -1;
    unsigned long long gameScrollStartUs = 0;
    int gclSettingsScrollIndex = -1;                  // marquee on Game Categories Settings rows
    unsigned long long gclSettingsScrollStartUs = 0;

    // Helper: is a visible row non-movable (header/footer)?
    bool isCategoryRowLocked(int row) const {
        if (row < 0 || row >= (int)entries.size()) return true;
        // Top row is Category Settings
        if (!strcasecmp(entries[row].d_name, kCatSettingsLabel)) return true;
        if (!strcasecmp(entries[row].d_name, "__GCL_SETTINGS__")) return true;
        // Bottom row is Uncategorized (when present)
        if (!strcasecmp(entries[row].d_name, "Uncategorized"))     return true;
        return false;
    }

    static constexpr float CAT_ROW_H = 16.0f;
    static constexpr float CAT_LIST_OFFSET_Y = 5.0f;
    static constexpr float CAT_SETTINGS_GAP = 9.0f;
    static constexpr float GAME_ROW_H = 16.0f;
    static constexpr float GAME_LIST_OFFSET_Y = CAT_LIST_OFFSET_Y - 5.0f;
    int categoryVisibleRows() const {
        const float panelH = 226.0f;
        float listH = panelH - 8.0f - CAT_LIST_OFFSET_Y;
        if (listH < CAT_ROW_H) listH = CAT_ROW_H;
        int visible = (int)(listH / CAT_ROW_H);
        if (!showRoots && view == View_Categories) {
            bool hasSettingsRow = false;
            if (!entries.empty()) {
                const char* nm = entries[0].d_name;
                hasSettingsRow = (!strcasecmp(nm, kCatSettingsLabel));
            }
            const bool opHeader = (!hasSettingsRow &&
                actionMode != AM_None && (opPhase == OP_SelectCategory || opPhase == OP_Confirm));
            if (hasSettingsRow || opHeader) {
                float scrollH = listH - (CAT_ROW_H + CAT_SETTINGS_GAP);
                if (scrollH < CAT_ROW_H) scrollH = CAT_ROW_H;
                visible = (int)(scrollH / CAT_ROW_H);
            }
            visible += 1;
        }
        if (visible < 1) visible = 1;
        return visible;
    }
    int gclSettingsVisibleRows() const {
        const float panelH = 226.0f;
        const float rowH = CAT_ROW_H + 3.0f;
        float listH = panelH - 8.0f - CAT_LIST_OFFSET_Y;
        if (listH < rowH) listH = rowH;
        int visible = (int)(listH / rowH);
        if (visible < 1) visible = 1;
        return visible;
    }
    int contentVisibleRows() const {
        const float panelH = 226.0f;
        float listH = panelH - 8.0f - GAME_LIST_OFFSET_Y;
        if (listH < GAME_ROW_H) listH = GAME_ROW_H;
        int visible = (int)(listH / GAME_ROW_H);
        if (visible < 1) visible = 1;
        return visible + 1;
    }
    const char* currentDeviceHeaderName() const {
        if (!currentDevice.empty()) {
            if (!strncasecmp(currentDevice.c_str(), "ms0:", 4)) return TR("ui_memory_stick", "Memory Stick");
            if (!strncasecmp(currentDevice.c_str(), "ef0:", 4)) return TR("ui_system_storage", "System Storage");
            return rootDisplayName(currentDevice.c_str());
        }
        return TR("ui_memory_stick", "Memory Stick");
    }
    int categoryDisplayCount() const {
        int count = 0;
        for (const auto& e : entries) {
            if (!strcasecmp(e.d_name, kCatSettingsLabel)) continue;
            if (!strcasecmp(e.d_name, "__GCL_SETTINGS__")) continue;
            count++;
        }
        return count;
    }


    // Edge detection for analog-stick up → debug toggle
    bool analogUpHeld = false;

    // Running location
    bool runningFromEf0 = false;

    // ====== Key repeat state ======
    unsigned lastButtons = 0;
    unsigned long long upHoldStartUS   = 0, upLastRepeatUS   = 0;
    unsigned long long downHoldStartUS = 0, downLastRepeatUS = 0;
    unsigned long long leftHoldStartUS  = 0, leftLastRepeatUS  = 0;
    unsigned long long rightHoldStartUS = 0, rightLastRepeatUS = 0;

    // Cache of entries that have no embedded icon; use placeholder and don't retry.
    std::unordered_set<std::string> noIconPaths;
    // Short grace period after self move/rename to avoid memoizing transient icon lookup failures.
    unsigned long long noIconMemoGraceUntilUs = 0;
    // Retry timer when selected icon is currently placeholder but not memoized-failed.
    unsigned long long selectionIconRetryAtUs = 0;

    void armIconReloadGraceWindow(unsigned int ms = 2000) {
        noIconMemoGraceUntilUs = (unsigned long long)sceKernelGetSystemTimeWide() +
                                 (unsigned long long)ms * 1000ULL;
    }

    static bool samePathKey(const std::string& a, const std::string& b) {
        return !strcasecmp(a.c_str(), b.c_str());
    }

    void clearIconFailureMemoization() {
        noIconPaths.clear();
        selectionIconRetryAtUs = 0;
    }

    void carryVisibleSelectionIconToPath(const std::string& oldPath, const std::string& newPath) {
        if (oldPath.empty() || newPath.empty()) return;

        noIconPaths.erase(newPath);

        if (!selectionIconTex || selectionIconTex == placeholderIconTexture || selectionIconKey.empty()) return;
        if (!samePathKey(selectionIconKey, oldPath)) return;

        if (iconCarryTex && iconCarryTex != selectionIconTex) texFree(iconCarryTex);
        iconCarryTex = selectionIconTex;
        iconCarryForPath = newPath;
        selectionIconTex = nullptr;
        selectionIconKey.clear();
        selectionIconRetryAtUs = 0;
    }

    // Apply current on-screen order of categories to XX numbering and on-disk names.
    // - Skips "Uncategorized" entirely.
    // - If catsort==ON: Compact on assigns 01..N in the exact visible order; Compact off keeps every
    //   number the new order allows (numbersKeepingOrder). Renames CAT folders across roots.
    // - If catsort==OFF: just patches the cache order (no XX, no renames).
    bool applyCategoryOrderAndPersist() {
        // 1) Build an ordered list of BASE names from the visible entries
        std::vector<std::string> orderedBases;
        std::vector<int> orderedOldNums;   // each one's current "##" (0 = none)
        orderedBases.reserve(entries.size());
        for (int i = 0; i < (int)entries.size(); ++i) {
            const char* nm = entries[i].d_name;
            if (!strcasecmp(nm, kCatSettingsLabel)) continue;
            if (!strcasecmp(nm, "Uncategorized"))     continue;
            orderedBases.push_back(stripCategoryPrefixes(nm));
            orderedOldNums.push_back(extractLeadingXXAfterOptionalCAT(nm));
        }
        if (orderedBases.empty()) return true;

        if (msgBox) { delete msgBox; msgBox = nullptr; }
        const char* savingText = TR("sc_saving", "Saving...");
        const char* returnText = TR("sc_returning", "Returning...");
        const float popScale = 1.0f;
        const int popPadX = 10;
        const int popPadY = 24;
        const int popLineH = (int)(24.0f * popScale + 0.5f);
        const float popTextW = measureTextWidth(popScale, returnText);
        const int popExtraW = 4;
        int popPanelW = (int)(popTextW + popPadX * 2 + popExtraW + 0.5f);
        popPanelW -= 6;
        popPanelW -= 27; // 20px narrower than the Returning modal
        if (popPanelW < 40) popPanelW = 40;
        // A longer translation of "Saving..." still has to fit on one line.
        const int popSaveMinW = (int)(measureTextWidth(popScale, savingText) + popPadX + 6 + 0.5f);
        if (popPanelW < popSaveMinW) popPanelW = popSaveMinW;
        const int popBottom = 14;
        const int popPanelH = popPadY + popLineH + popBottom - 24;
        const int popForcedPxPerChar = 8;
        const int popWrapTweak = std::max(32, (int)strlen(savingText) * popForcedPxPerChar);
        msgBox = new MessageBox(savingText, nullptr, SCREEN_WIDTH, SCREEN_HEIGHT,
                                popScale, 0, "", popPadX, popPadY, popWrapTweak, popForcedPxPerChar,
                                popPanelW, popPanelH);
        renderOneFrame();

        // 2) Make a base->index map according to the on-screen order
        std::map<std::string,int> assigned;
        if (gclCfg.catsort && gclKeepTypedNumbers()) {
            // Compact off: renumber only what the new order forces
            const std::vector<int> nums = numbersKeepingOrder(orderedOldNums);
            for (size_t i = 0; i < orderedBases.size(); ++i)
                assigned[orderedBases[i]] = nums[i];
        } else if (gclCfg.catsort) {
            for (size_t i = 0; i < orderedBases.size(); ++i)
                assigned[orderedBases[i]] = (int)i + 1; // 01..N visual order
        } else {
            for (auto& b : orderedBases) assigned[b] = 0; // numbers suppressed
        }

        // 3) Build desired final names for each base
        std::map<std::string,std::string> baseToWant;
        for (auto& b : orderedBases) {
            baseToWant[b] = formatCategoryNameFromBase(b, assigned[b]);
        }

        // 4) Rename on disk (for devices that exist) to match the new wanted names
        //    Only touch category folders inside ISO/ and PSP/GAME*/ roots. Never touch root-level PSP/.
        const char* isoRoots[]  = {"ISO/"};
        const char* gameRoots[] = {"PSP/GAME/","PSP/GAME150/"};
        bool allSaved = true;
        auto doDevice = [&](const std::string& dev){
            if (dev.empty() || dev[3] != ':') return;
            for (auto& kv : baseToWant) {
                const std::string& base = kv.first;
                const std::string& want = kv.second;

                // For each root, find any variant for this base and rename to the wanted name
                auto renameIn = [&](const char* r){
                    std::string abs = dev + std::string(r);
                    std::vector<std::string> subs; listSubdirs(abs, subs);
                    if (!normalizeCategoryFolderForBase(abs, subs, base, want, gclCfg.catsort)) {
                        allSaved = false;
                    }
                };
                for (const char* r : isoRoots)  renameIn(r);
                for (const char* r : gameRoots) renameIn(r);
            }
        };

        // Persist renames for the *current* device.
        doDevice(currentDevice);

        // Mirror to the other root (PSP Go: ms0 <-> ef0), if present.
        if (hasSystemStorage()) {
            const std::string cur = rootPrefix(currentDevice);   // "ms0:/" or "ef0:/"
            const std::string other = (!strcasecmp(cur.c_str(), "ms0:/")) ? "ef0:/" : "ms0:/";

            // Only touch the other root if it exists / is mounted.
            SceUID d = kfeIoOpenDir(other.c_str());
            if (d >= 0) {
                kfeIoCloseDir(d);
                doDevice(other);          // perform the same rename enforcement on the other root
                markDeviceDirty(other);   // if you already use a “dirty” flag in your cache
            }
        }

        if (!allSaved) {
            markAllDevicesDirty();
            delete msgBox;
            msgBox = new MessageBox(TR("ui_cat_order_save_failed", "Could not save every category's order.\nPlease retry before leaving this list."),
                                    okIconTexture, SCREEN_WIDTH, SCREEN_HEIGHT,
                                    0.9f, 15, TR("common_ok", "OK"));
            return false;
        }


        // 5) Patch the in-memory cache to reflect new names WITHOUT rescanning
        //    Re-key categories and rebuild categoryNames using the SAME mapping (baseToWant)
        {
            // Build a new categories map using the wanted display names
            // ... inside KernelFileExplorer::applyCategoryOrderAndPersist()

            // Declare these ONCE at the top of your “rebuild categories” section
            // ... inside KernelFileExplorer::applyCategoryOrderAndPersist()
            std::map<std::string, std::vector<GameItem>> newCats;
            std::vector<std::pair<std::string, std::string>> oldToNew;

            // re-key categories to wanted names and record old→new for patching icon caches
            for (auto &kv : categories) {
                const std::string& oldCat = kv.first;
                if (!strcasecmp(oldCat.c_str(), "Uncategorized")) {
                    newCats.emplace("Uncategorized", std::move(kv.second));
                    continue;
                }
                std::string base   = stripCategoryPrefixes(oldCat);
                std::string newCat = formatCategoryNameFromBase(base, assigned[base]);
                if (strcasecmp(oldCat.c_str(), newCat.c_str()) != 0) {
                    std::vector<GameItem> moved = std::move(kv.second);
                    for (auto &gi : moved) replaceCatSegmentInItem(oldCat, newCat, gi);
                    oldToNew.emplace_back(oldCat, newCat);
                    newCats.emplace(newCat, std::move(moved));
                } else {
                    newCats.emplace(newCat, std::move(kv.second));
                }
            }
            categories.swap(newCats);


            // --- Remap "no icon" memoization set after category display rewrites ---
            if (!oldToNew.empty() && !noIconPaths.empty()) {
                std::unordered_set<std::string> remapped;
                remapped.reserve(noIconPaths.size());
                for (const auto &p : noIconPaths) {
                    std::string q = p;
                    for (const auto &m : oldToNew) {
                        replaceCatSegmentInPath(m.first, m.second, q);
                    }
                    remapped.insert(std::move(q));
                }
                noIconPaths.swap(remapped);
            }
            // --- Carry currently selected ICON0 across the key rewrite ---
            if (!oldToNew.empty()
                && selectionIconTex
                && selectionIconTex != placeholderIconTexture
                && !selectionIconKey.empty())
            {
                std::string newKey = selectionIconKey;
                for (const auto &m : oldToNew) {
                    replaceCatSegmentInPath(m.first, m.second, newKey);
                }
                if (newKey != selectionIconKey) {
                    iconCarryTex     = selectionIconTex;
                    iconCarryForPath = newKey;
                    selectionIconTex = nullptr;
                    selectionIconKey.clear();
                }
            }


            // --- NEW: remap the "no icon" memoization set to the new paths
            if (!oldToNew.empty() && !noIconPaths.empty()) {
                std::unordered_set<std::string> remapped;
                remapped.reserve(noIconPaths.size());
                for (const auto &p : noIconPaths) {
                    std::string q = p;
                    for (const auto &m : oldToNew) {
                        replaceCatSegmentInPath(m.first, m.second, q);
                    }
                    remapped.insert(std::move(q));
                }
                noIconPaths.swap(remapped);
            }
            // --- NEW: carry the currently selected ICON0 across the key rewrite
            if (!oldToNew.empty() && selectionIconTex && selectionIconTex != placeholderIconTexture && !selectionIconKey.empty()) {
                std::string newKey = selectionIconKey;
                for (const auto &m : oldToNew) {
                    replaceCatSegmentInPath(m.first, m.second, newKey);
                }
                if (newKey != selectionIconKey) {
                    iconCarryTex     = selectionIconTex;     // let ensureSelectionIcon() reattach
                    iconCarryForPath = newKey;
                    selectionIconTex = nullptr;
                    selectionIconKey.clear();
                }
            }



            // Rebuild categoryNames to match (exclude "Uncategorized")
            categoryNames.clear();
            for (auto &kv : categories) {
                if (!strcasecmp(kv.first.c_str(), "Uncategorized")) continue;
                categoryNames.push_back(kv.first);
            }

            // Keep the on-screen order stable: if catsort is ON, sort numerically by XX (or CAT_XX),
            // otherwise alphabetical (your existing rule).
            if (gclCfg.catsort) {
                std::sort(categoryNames.begin(), categoryNames.end(), [](const std::string& a, const std::string& b){
                    auto parseXX = [](const std::string& s)->int{
                        const char* p = s.c_str();
                        if (startsWithCAT(p)) p += 4;
                        if (p[0] >= '0' && p[0] <= '9' && p[1] >= '0' && p[1] <= '9')
                            return (p[0]-'0')*10 + (p[1]-'0');
                        return 0;
                    };
                    int ax = parseXX(a), bx = parseXX(b);
                    if (ax > 0 || bx > 0){
                        if (ax != bx) return ax < bx;
                        return strcasecmp(a.c_str(), b.c_str()) < 0;
                    }
                    return strcasecmp(a.c_str(), b.c_str()) < 0;
                });
            } else {
                sortCategoryNamesByMtime(categoryNames, currentDevice);
            }

            // Mirror into the device snapshot so cache-based rebuilds reflect the new order
            {
                std::string key = rootPrefix(currentDevice);
                auto &snap = deviceCache[key].snap;
                snap.categories    = categories;
                snap.categoryNames = categoryNames;
                snap.hasCategories = hasCategories;
            }
        }

        // 6) Update on-screen entry names in-place (keeps current order/selection)
        if (!showRoots && view == View_Categories) {
            for (int i = 0; i < (int)entries.size(); ++i) {
                const char* nm = entries[i].d_name;
                if (!strcasecmp(nm, kCatSettingsLabel) || !strcasecmp(nm, "Uncategorized")) continue;
                std::string base = stripCategoryPrefixes(nm);
                auto it = baseToWant.find(base);
                if (it != baseToWant.end()) {
                    strncpy(entries[i].d_name, it->second.c_str(), sizeof(entries[i].d_name) - 1);
                    entries[i].d_name[sizeof(entries[i].d_name) - 1] = '\0';
                }
            }
        }

        refreshGclFilterFile();

        delete msgBox; msgBox = nullptr;
        rememberListOrder();
        return true;
    }



    // -----------------------------
    // New: Operation (Move/Copy) state
    // -----------------------------
    enum ActionMode { AM_None, AM_Move, AM_Copy };
    enum OpPhase    { OP_None, OP_SelectDevice, OP_SelectCategory, OP_Confirm };
    ActionMode actionMode = AM_None;
    OpPhase    opPhase    = OP_None;

    // Snapshot of source selection (paths + kinds)
    std::vector<std::string> opSrcPaths;
    std::vector<GameItem::Kind> opSrcKinds;
    int         opSrcCount = 0;
    uint64_t    opSrcTotalBytes = 0;

    // Destination selections
    std::string opDestDevice;     // "ms0:/" or "ef0:/"
    std::string opDestCategory;   // "" for Uncategorized, or "CAT_*"

    // NEW: set of category names disabled during category selection (e.g., source category on same device)
    std::unordered_set<std::string> opDisabledCategories;

    // Pre-op UI state to restore after operation/cancel
    std::string preOpDevice;
    View        preOpView = View_AllFlat;
    std::string preOpCategory;
    int         preOpSel = 0;
    int         preOpScroll = 0;

    // --- scan snapshot so we can instantly reuse current device contents ---
    // --- scan snapshot so we can instantly reuse current device contents ---
    struct ScanSnapshot {
        std::map<std::string, std::vector<GameItem>> categories;
        std::vector<GameItem> uncategorized;
        std::vector<GameItem> flatAll;
        std::vector<std::string> categoryNames;
        bool hasCategories = false;
    };

    // Used during a single Move/Copy UI flow
    ScanSnapshot preOpScan{};
    bool hasPreOpScan = false;

    static void clearScanSnapshot(ScanSnapshot& snap) {
        ScanSnapshot empty;
        snap.categories.swap(empty.categories);
        snap.uncategorized.swap(empty.uncategorized);
        snap.flatAll.swap(empty.flatAll);
        snap.categoryNames.swap(empty.categoryNames);
        snap.hasCategories = false;
    }

    void clearPreOpSnapshotState() {
        clearScanSnapshot(preOpScan);
        hasPreOpScan = false;
        preOpDevice.clear();
        preOpCategory.clear();
        preOpSel = 0;
        preOpScroll = 0;
    }

    // --- New: cache per device so switching devices is instant ---
    struct DeviceCacheEntry {
        ScanSnapshot snap;
        bool dirty = true;            // true ⇒ must rescan before reuse
        uint32_t lastTick = 0;        // optional (age, if you want to expire)
    };
    std::map<std::string, DeviceCacheEntry> deviceCache;  // key: "ms0:/" or "ef0:/"
   
    // Marks a device cache line as dirty so the next entry triggers one fresh scan.
    void markDeviceDirty(const std::string& devOrPath) {
        std::string key = rootPrefix(devOrPath);  // accepts "ms0:/", "ef0:/", or any full path
        if (!key.empty()) deviceCache[key].dirty = true;
    }

    void clearDeviceSnapshotCache(const std::string& devOrPath) {
        std::string key = rootPrefix(devOrPath);
        if (key.empty()) return;
        DeviceCacheEntry& entry = deviceCache[key];
        clearScanSnapshot(entry.snap);
        entry.dirty = true;
        entry.lastTick = 0;
    }

    void clearAllDeviceSnapshotCaches() {
        deviceCache.clear();
        for (const auto& r : roots) {
            std::string key = rootPrefix(r);
            if (!key.empty()) deviceCache[key].dirty = true;
        }
        std::string currentKey = rootPrefix(currentDevice);
        if (!currentKey.empty()) deviceCache[currentKey].dirty = true;
    }

    // Marks all device cache lines dirty so next device entry forces a rescan.
    void markAllDevicesDirty() {
        for (auto &kv : deviceCache) kv.second.dirty = true;
        for (const auto &r : roots) markDeviceDirty(r);
    }
    bool trimEbootFolderNamesForFoldersModeOnDevice(const std::string& dev, bool applyChanges = true) {
        struct RenameOp {
            std::string fromPath;
            std::string toPath;
            std::string tempPath;
        };

        const std::string root = rootPrefix(dev);
        if (root.empty()) return true;

        const char* gameRoots[] = {"PSP/GAME/","PSP/GAME150/"};
        const bool patchCurrentCache = !strcasecmp(root.c_str(), rootPrefix(currentDevice).c_str());

        auto makeTempPath = [&](const std::string& dir, const std::vector<std::string>& reservedNames) -> std::string {
            const unsigned long long seedUs = (unsigned long long)sceKernelGetSystemTimeWide();
            for (int i = 0; i < 64; ++i) {
                char tmpLeaf[64];
                snprintf(tmpLeaf, sizeof(tmpLeaf), ".__kfe_foldtrim_%08X_%02d",
                         (unsigned)(seedUs & 0xFFFFFFFFu), i);
                std::string leaf(tmpLeaf);
                if (hasCaseInsensitiveName(reservedNames, leaf)) continue;
                std::string tmpPath = joinDirFile(dir, leaf.c_str());
                SceIoStat st{};
                if (sceIoGetstat(tmpPath.c_str(), &st) < 0) return tmpPath;
            }
            return {};
        };

        for (auto rootLabel : gameRoots) {
            const std::string absRoot = root + std::string(rootLabel);
            std::vector<std::string> categoriesHere;
            listSubdirs(absRoot, categoriesHere);
            for (const auto& categoryName : categoriesHere) {
                if (isBlacklistedCategoryFolderNoRename(rootLabel, categoryName, absRoot)) continue;

                const std::string categoryPath = joinDirFile(absRoot, categoryName.c_str());
                if (isGameContentFolder(categoryPath)) continue;

                const int allowedLeafLen = gclFoldersMaxNameSum() - (int)categoryName.size();
                if (allowedLeafLen < 1) return false;

                struct ChildEntry {
                    std::string name;
                    std::string path;
                    bool needsTrim = false;
                };

                std::vector<ChildEntry> allEntries;
                std::vector<ChildEntry> trimTargets;
                std::vector<std::string> reservedFinalNames;
                forEachEntry(categoryPath, [&](const SceIoDirent& e) {
                    std::string entryName = e.d_name;
                    if (entryName == "." || entryName == "..") return;

                    ChildEntry child;
                    child.name = entryName;
                    child.path = joinDirFile(categoryPath, entryName.c_str());
                    if (FIO_S_ISDIR(e.d_stat.st_mode) && !findEbootCaseInsensitive(child.path).empty()) {
                        child.needsTrim = ((int)child.name.size() > allowedLeafLen);
                    }
                    allEntries.push_back(child);
                });

                for (const auto& child : allEntries) {
                    if (child.needsTrim) trimTargets.push_back(child);
                    else reservedFinalNames.push_back(child.name);
                }

                std::sort(trimTargets.begin(), trimTargets.end(),
                          [](const ChildEntry& a, const ChildEntry& b) {
                              return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
                          });

                std::vector<RenameOp> renameOps;
                renameOps.reserve(trimTargets.size());
                for (const auto& child : trimTargets) {
                    if (isCurrentExecFolderPath(child.path)) return false;

                    std::string targetLeaf;
                    const int maxLen = std::min((int)child.name.size(), allowedLeafLen);
                    for (int len = maxLen; len >= 1; --len) {
                        std::string candidate = child.name.substr(0, (size_t)len);
                        if (hasCaseInsensitiveName(reservedFinalNames, candidate)) continue;
                        targetLeaf = candidate;
                        break;
                    }
                    if (targetLeaf.empty()) return false;

                    reservedFinalNames.push_back(targetLeaf);
                    renameOps.push_back({child.path, joinDirFile(categoryPath, targetLeaf.c_str()), ""});
                }

                if (renameOps.empty()) continue;
                if (!applyChanges) continue;

                std::vector<std::string> tempReservedNames;
                tempReservedNames.reserve(allEntries.size() + renameOps.size());
                for (const auto& child : allEntries) tempReservedNames.push_back(child.name);
                for (auto& op : renameOps) {
                    std::string tempPath = makeTempPath(categoryPath, tempReservedNames);
                    if (tempPath.empty()) return false;
                    op.tempPath = tempPath;
                    tempReservedNames.push_back(basenameOf(tempPath));
                }

                for (const auto& op : renameOps) {
                    if (renamePathCaseAware(op.fromPath, op.tempPath) < 0) return false;
                }
                for (const auto& op : renameOps) {
                    if (renamePathCaseAware(op.tempPath, op.toPath) < 0) return false;

                    updateGameFilterOnItemRename(op.fromPath, op.toPath);
                    if (patchCurrentCache) {
                        cachePatchRenameItem(op.fromPath, op.toPath, GameItem::EBOOT_FOLDER);
                    } else {
                        markDeviceDirty(root);
                    }

                    if (checked.erase(op.fromPath) > 0) checked.insert(op.toPath);
                    noIconPaths.erase(op.toPath);
                }
            }
        }

        return true;
    }
    bool applyFoldersModeEbootNameLimits() {
        // The bundled plugin on 6.60/6.61 takes names up to 126 characters: no trimming pass
        if (gclBundledPluginExtras()) return true;
        std::vector<std::string> devices;
        collectFolderModeDevices(devices);
        for (const auto& dev : devices) {
            if (!trimEbootFolderNamesForFoldersModeOnDevice(dev, false)) return false;
        }
        for (const auto& dev : devices) {
            if (!trimEbootFolderNamesForFoldersModeOnDevice(dev, true)) return false;
        }
        return true;
    }

    void setCategorySortMode(bool enable, bool saveOnExit = false) {
        if (!gclCfg.catsort) return;
        if (enable == catSortMode) return;

        if (enable) {
            rememberListOrder();
            catSortMode   = true;
            catPickActive = false;
            catPickIndex  = -1;
            return;
        }

        std::string keepBase;
        if (selectedIndex >= 0 && selectedIndex < (int)entries.size()) {
            const char* disp = entries[selectedIndex].d_name;
            if (strcasecmp(disp, kCatSettingsLabel) != 0 && strcasecmp(disp, "Uncategorized") != 0) {
                keepBase = stripCategoryPrefixes(disp);
            }
        }

        catSortMode   = false;
        catPickActive = false;
        catPickIndex  = -1;

        if (saveOnExit) {
            applyCategoryOrderAndPersist();
        }
        buildCategoryRows();

        int idx = -1;
        if (!keepBase.empty()) {
            for (int i = 0; i < (int)entries.size(); ++i) {
                if (!strcasecmp(stripCategoryPrefixes(entries[i].d_name).c_str(), keepBase.c_str())) {
                    idx = i; break;
                }
            }
        }
        if (idx < 0) {
            idx = (selectedIndex >= 0 && selectedIndex < (int)entries.size())
                ? selectedIndex
                : (int)entries.size() - 1;
            if (idx < 0) idx = 0;
        }

        selectedIndex = idx;
        if (selectedIndex < scrollOffset) scrollOffset = selectedIndex;
        const int visible = categoryVisibleRows();
        const int lastVisible = scrollOffset + visible - 1;
        if (selectedIndex > lastVisible) scrollOffset = selectedIndex - (visible - 1);
    }


    void exitOpMode() {
        actionMode = AM_None;
        opPhase    = OP_None;
        opSrcPaths.clear();
        opSrcKinds.clear();
        opSrcCount = 0;
        opSrcTotalBytes = 0;
        opDestDevice.clear();
        opDestCategory.clear();
        moving = false;
    }

    // Restore pre-op UI and state after cancel/fail.
    // NOTE: MUST be called *after* exitOpMode().
    void cancelMoveRestore() {
        // Go back to where the user started
        currentDevice = preOpDevice;

        if (hasPreOpScan) {
            restoreScan(preOpScan);    // instant lists from the snapshot
        } else {
            // Fallback if no snapshot was taken (shouldn't happen in your flow)
            scanDevicePreferCache(currentDevice);
        }

        moving = false;

        // Return to the exact pre-op view
        const bool gclOn = (gclArkOn || gclProOn);
        if (!gclOn) {
            openDevice(preOpDevice);
        } else if (preOpView == View_Categories) {
            openCategory(preOpCategory);
        } else if (preOpView == View_CategoryContents) {
            currentCategory = preOpCategory;
            openCategory(preOpCategory);
        } else { // View_AllFlat (or anything else)
            rebuildFlatFromCache();
        }

        // Restore cursor/scroll
        selectedIndex = preOpSel;
        scrollOffset  = preOpScroll;

        // Clear transient UI
        freeSelectionIcon();
        fileMenu = nullptr;
        msgBox   = nullptr;
    }

    // Show the destination device/category immediately from cache (no re-scan)
    void showDestinationCategoryNow(const std::string& dstDev, const std::string& dstCat /* "" => Uncategorized */) {
        currentDevice = dstDev;

        // Use cached snapshot if present, otherwise scan once to seed it
        auto &dstEntry = deviceCache[rootPrefix(dstDev)];
        bool haveSnap = !dstEntry.snap.flatAll.empty() ||
                        !dstEntry.snap.uncategorized.empty() ||
                        !dstEntry.snap.categories.empty() ||
                        !dstEntry.snap.categoryNames.empty() ||
                        dstEntry.snap.hasCategories;

        if (!haveSnap || dstEntry.dirty) {
            scanDevice(dstDev);
            snapshotCurrentScan(dstEntry.snap);
            dstEntry.dirty = false;
        } else {
            restoreScan(dstEntry.snap);
        }

        // Normalize cat name ("Uncategorized" vs "")
        std::string cat = dstCat.empty() ? std::string("Uncategorized") : dstCat;

        const bool gclOn = (gclArkOn || gclProOn);
        if (gclOn) {
            // Open the real destination category with ALL entries (not just the moved ones)
            openCategory(cat);
        } else {
            // No categories on this device → show flat list that now includes the moved/copied items
            rebuildFlatFromCache();
        }

        // We are back to normal browsing now
        showRoots   = false;
        actionMode  = AM_None;
        opPhase     = OP_None;
        moving      = false;
        freeSelectionIcon();
    }

    void prepareUiForLowMemRepopulate(bool dropCarriedIcon = true) {
        clearPreOpSnapshotState();
        freeSelectionIcon();
        freeCategoryIcon();
        clearIconFailureMemoization();
        if (dropCarriedIcon) {
            if (iconCarryTex) {
                texFree(iconCarryTex);
                iconCarryTex = nullptr;
            }
            iconCarryForPath.clear();
        }
        pendingLowMemHardResetBeforeScan = true;
        armIconReloadGraceWindow();
    }

    void snapshotCurrentScan(ScanSnapshot& out) const {
        out.categories     = categories;
        out.uncategorized  = uncategorized;
        out.flatAll        = flatAll;
        out.categoryNames  = categoryNames;
        out.hasCategories  = hasCategories;
    }
    void restoreScan(const ScanSnapshot& in) {
        categories     = in.categories;
        uncategorized  = in.uncategorized;
        flatAll        = in.flatAll;
        categoryNames  = in.categoryNames;
        hasCategories  = in.hasCategories;
    }

    // Fetch prefix like "ms0:/" from any path or device string you use elsewhere
    // Fetch prefix like "ms0:/" or "ef0:/" from any path or device string you use elsewhere
    static std::string rootPrefix(const std::string& p) {
        // We expect "ms0:/..." or "ef0:/..." (colon at index 3, slash at index 4)
        // Also accept "ms0:" / "ef0:" (without trailing slash).
        if (p.size() >= 5 && p[3] == ':' && p[4] == '/')
            return p.substr(0, 5);
        if (p.size() >= 4 && p[3] == ':')
            return p.substr(0, 4) + "/";  // normalize to have a trailing slash
        // Fallback: try to locate a colon at pos 3 even for longer/odd inputs
        size_t colon = p.find(':');
        if (colon == 3) {
            if (colon + 1 < p.size() && p[colon + 1] == '/')
                return p.substr(0, colon + 2);
            return p.substr(0, colon + 1) + "/";
        }
        return "";
    }

    static std::string trimTrailingSlashCopy(std::string p) {
        while (!p.empty() && p[p.size() - 1] == '/') p.erase(p.size() - 1);
        return p;
    }

    bool isCurrentExecFolderPath(const std::string& path) const {
        std::string appDir = trimTrailingSlashCopy(currentExecBaseDir());
        std::string cand = trimTrailingSlashCopy(path);
        if (appDir.empty() || cand.empty()) return false;
        return !strcasecmp(appDir.c_str(), cand.c_str());
    }
    bool isCurrentExecCategoryRow(const std::string& rowName) const {
        if (rowName.empty()) return false;
        if (!strcasecmp(rowName.c_str(), kCatSettingsLabel)) return false;
        if (!strcasecmp(rowName.c_str(), "Uncategorized")) return false;

        std::string appDir = trimTrailingSlashCopy(currentExecBaseDir());
        if (appDir.empty()) return false;

        const std::string appRoot = rootPrefix(appDir);
        const std::string devRoot = rootPrefix(currentDevice);
        if (appRoot.empty() || devRoot.empty() || strcasecmp(appRoot.c_str(), devRoot.c_str()) != 0)
            return false;

        const std::string appCat = parseCategoryFromFullPath(appDir, GameItem::EBOOT_FOLDER);
        if (appCat.empty()) return false;
        return !strcasecmp(appCat.c_str(), rowName.c_str());
    }

    bool selectionIncludesCurrentAppFolder() const {
        if (showRoots || !(view == View_AllFlat || view == View_CategoryContents)) return false;
        if (!checked.empty()) {
            for (size_t i = 0; i < workingList.size(); ++i) {
                const GameItem& gi = workingList[i];
                if (checked.find(gi.path) == checked.end()) continue;
                if (gi.kind != GameItem::EBOOT_FOLDER) continue;
                if (isCurrentExecFolderPath(gi.path)) return true;
            }
            return false;
        }
        if (selectedIndex < 0 || selectedIndex >= (int)workingList.size()) return false;
        const GameItem& gi = workingList[selectedIndex];
        return gi.kind == GameItem::EBOOT_FOLDER && isCurrentExecFolderPath(gi.path);
    }

    void openCurrentAppActionWarning(RunningAppWarningAction action) {
        runningAppWarningPending = action;
        msgBox = new MessageBox(
            TR("ui_running_app_warning", "Attention\n"
               "Moving, copying, or renaming the currently-running app might fail or cause issues."),
            okIconTexture, SCREEN_WIDTH, SCREEN_HEIGHT, 1.0f, 15, TR("ui_continue", "Continue"),
            10, 18, 80, 9, 280, 102, PSP_CTRL_CROSS);
        msgBox->setCancel(circleIconTexture, TR("common_cancel", "Cancel"), PSP_CTRL_CIRCLE);
        msgBox->setOkAlignLeft(true);
        msgBox->setOkPosition(10, 7);
        msgBox->setOkStyle(0.7f, 0xFFBBBBBB);
        msgBox->setOkTextOffset(-2, -1);
        msgBox->setSubtitleStyle(0.7f, 0xFFBBBBBB);
        msgBox->setSubtitleGapAdjust(-8);
    }

    void resolveCurrentAppActionWarning(bool canceled) {
        const RunningAppWarningAction action = runningAppWarningPending;
        runningAppWarningPending = RAW_None;
        if (canceled || action == RAW_None) return;

        runningAppWarningBypass = true;
        if (action == RAW_Rename) {
            beginRenameSelected();
        } else if (action == RAW_Move) {
            startAction(AM_Move);
        } else if (action == RAW_Copy) {
            startAction(AM_Copy);
        }
        runningAppWarningBypass = false;
    }


    // Replace raw scan calls during navigation with this:
    void scanDevicePreferCache(const std::string& dev) {
        std::string key = rootPrefix(dev);
        auto &entry = deviceCache[key];  // creates if missing
        if (!entry.dirty) {
            // Reuse cached lists instantly
            restoreScan(entry.snap);
        } else {
            // Do the real scan and then cache it
            scanDevice(dev);
            snapshotCurrentScan(entry.snap);
            entry.dirty = false;
        }
    }

    // Remove a GameItem by exact path from all vectors in a snapshot.
    static void snapErasePath(ScanSnapshot& s, const std::string& path) {
        auto rmPath = [&](std::vector<GameItem>& v){
            v.erase(std::remove_if(v.begin(), v.end(),
                [&](const GameItem& gi){ return gi.path == path; }), v.end());
        };
        rmPath(s.flatAll);
        rmPath(s.uncategorized);
        for (auto &kv : s.categories) rmPath(kv.second);
    }

    // Remove a GameItem by case-insensitive full path from all vectors in a snapshot.
    static void snapErasePathCaseInsensitive(ScanSnapshot& s, const std::string& path) {
        auto rmPath = [&](std::vector<GameItem>& v){
            v.erase(std::remove_if(v.begin(), v.end(),
                [&](const GameItem& gi){ return !strcasecmp(gi.path.c_str(), path.c_str()); }), v.end());
        };
        rmPath(s.flatAll);
        rmPath(s.uncategorized);
        for (auto &kv : s.categories) rmPath(kv.second);
    }

    static void snapInsertSorted(std::vector<GameItem>& v, const GameItem& gi) {
        // Replace in place if present; otherwise insert at the first position
        // where gi.sortKey <= existing.sortKey to keep DESC order.
        for (auto &x : v) {
            if (x.path == gi.path) { x = gi; return; }
        }
        auto it = std::lower_bound(
            v.begin(), v.end(), gi,
            [](const GameItem& a, const GameItem& b){ return a.sortKey > b.sortKey; } // DESC
        );
        v.insert(it, gi);
    }

    static void snapUpsertItem(ScanSnapshot& s, const GameItem& gi, const std::string& category /*may be ""*/) {
        snapInsertSorted(s.flatAll, gi);
        if (category.empty()) {
            snapInsertSorted(s.uncategorized, gi);
        } else {
            snapInsertSorted(s.categories[category], gi);
            if (std::find(s.categoryNames.begin(), s.categoryNames.end(), category) == s.categoryNames.end())
                s.categoryNames.push_back(category);
            s.hasCategories = true;
        }
    }

    // ---- Cache patch helpers (categories & items) ----
    void cachePatchAddCategory(const std::string& cat) {
        // Patch live members directly
        (void)categories[cat];
        if (std::find(categoryNames.begin(), categoryNames.end(), cat) == categoryNames.end())
            categoryNames.push_back(cat);
        hasCategories = true;

        // Patch device snapshot
        std::string key = rootPrefix(currentDevice);
        auto &dc = deviceCache[key];  // creates entry if missing
        (void)dc.snap.categories[cat];
        if (std::find(dc.snap.categoryNames.begin(), dc.snap.categoryNames.end(), cat) == dc.snap.categoryNames.end())
            dc.snap.categoryNames.push_back(cat);
        dc.snap.hasCategories = true;
    }


    void cachePatchDeleteCategory(const std::string& cat) {
        // Live members
        {
            auto it = categories.find(cat);
            if (it != categories.end()) {
                for (const auto& gi : it->second) {
                    // remove any of those paths from flat/uncat too
                    // build a small pseudo-snapshot over live refs
                    ScanSnapshot tmp;
                    tmp.categories    = categories;
                    tmp.uncategorized = uncategorized;
                    tmp.flatAll       = flatAll;
                    tmp.categoryNames = categoryNames;
                    tmp.hasCategories = hasCategories;

                    snapErasePath(tmp, gi.path);

                    // write back the erased sets
                    uncategorized = std::move(tmp.uncategorized);
                    flatAll       = std::move(tmp.flatAll);
                }
                categories.erase(it);
            }
            categoryNames.erase(std::remove(categoryNames.begin(), categoryNames.end(), cat), categoryNames.end());
            hasCategories = !categoryNames.empty();
        }

        // Device snapshot
        {
            std::string key = rootPrefix(currentDevice);
            auto &s = deviceCache[key].snap;
            auto it = s.categories.find(cat);
            if (it != s.categories.end()) {
                for (const auto& gi : it->second) snapErasePath(s, gi.path);
                s.categories.erase(it);
            }
            s.categoryNames.erase(std::remove(s.categoryNames.begin(), s.categoryNames.end(), cat), s.categoryNames.end());
            s.hasCategories = !s.categoryNames.empty();
        }
    }


    // Category rename for a cached item: the scan-time icon paths live under the
    // same category folder, so they must follow gi.path or every icon load misses
    // and falls back to listing the folder on disk.
    static void replaceCatSegmentInItem(const std::string& oldCat,
                                        const std::string& newCat,
                                        GameItem& gi) {
        replaceCatSegmentInPath(oldCat, newCat, gi.path);
        if (!gi.iconPath.empty()) replaceCatSegmentInPath(oldCat, newCat, gi.iconPath);
        if (!gi.pbpPath.empty())  replaceCatSegmentInPath(oldCat, newCat, gi.pbpPath);
    }

    static void replaceCatSegmentInPath(const std::string& oldCat,
                                        const std::string& newCat,
                                        std::string& pathInOut) {
        if (oldCat.empty() || oldCat == newCat) return;

        // Helper: replace the *category* segment immediately following a given root
        auto replaceAfterRoot = [&](const char* root) -> bool {
            size_t rootPos = pathInOut.find(root);
            if (rootPos == std::string::npos) return false;

            // Start of the candidate segment (category folder name)
            size_t start = rootPos + strlen(root);
            size_t slash = pathInOut.find('/', start);
            if (slash == std::string::npos) return false;

            size_t segLen = slash - start;
            if (segLen != oldCat.size()) return false;
            if (pathInOut.compare(start, segLen, oldCat) != 0) return false;

            pathInOut.replace(start, segLen, newCat);
            return true;
        };

        // ISO categories: ms0:/ISO/<cat>/...
        const char* isoRoots[] = { "ISO/" };                  // drop ISO/PSP/ as a root
        for (int i = 0; i < 1; ++i) {
            if (replaceAfterRoot(isoRoots[i])) return;
        }

        // EBOOT folder categories: ms0:/PSP/GAME/<cat>/..., ms0:/PSP/GAME150/<cat>/...
        const char* gameRoots[] = {
            "PSP/GAME/",
            "PSP/GAME150/"
        };
        for (size_t i = 0; i < sizeof(gameRoots)/sizeof(gameRoots[0]); ++i) {
            if (replaceAfterRoot(gameRoots[i])) return;
        }


        // Fallback for any unexpected layouts: keep old behavior
        size_t pos = pathInOut.find(oldCat);
        if (pos != std::string::npos) {
            pathInOut.replace(pos, oldCat.size(), newCat);
        }
    }


    void cachePatchRenameCategory(const std::string& oldCat, const std::string& newCat) {
        auto doOne = [&](std::map<std::string, std::vector<GameItem>>& cats,
                        std::vector<std::string>& names,
                        bool& hasCats) {
            auto it = cats.find(oldCat);
            if (it == cats.end()) return;

            std::vector<GameItem> moved = std::move(it->second);
            cats.erase(it);
            for (auto &gi : moved) replaceCatSegmentInItem(oldCat, newCat, gi);
            auto& dst = cats[newCat];
            dst.clear();
            for (auto &gi : moved) snapInsertSorted(dst, gi);

            for (auto &n : names) if (n == oldCat) { n = newCat; break; }
            std::sort(names.begin(), names.end(),
                    [](const std::string& a, const std::string& b){ return strcasecmp(a.c_str(), b.c_str()) < 0; });
            hasCats = !names.empty();
        };

        // Live
        doOne(categories, categoryNames, hasCategories);

        // Snapshot
        std::string key = rootPrefix(currentDevice);
        auto &snap = deviceCache[key].snap;
        doOne(snap.categories, snap.categoryNames, snap.hasCategories);

        // NEW: remap the "no icon" set
        if (!noIconPaths.empty()) {
            std::unordered_set<std::string> remapped;
            remapped.reserve(noIconPaths.size());
            for (const auto &p : noIconPaths) {
                std::string q = p;
                replaceCatSegmentInPath(oldCat, newCat, q);
                remapped.insert(std::move(q));
            }
            noIconPaths.swap(remapped);
        }
        // NEW: carry selected icon if it’s inside the renamed category
        if (selectionIconTex && selectionIconTex != placeholderIconTexture && !selectionIconKey.empty()) {
            std::string newKey = selectionIconKey;
            replaceCatSegmentInPath(oldCat, newCat, newKey);
            if (newKey != selectionIconKey) {
                iconCarryTex     = selectionIconTex;
                iconCarryForPath = newKey;
                selectionIconTex = nullptr;
                selectionIconKey.clear();
            }
        }
        }



        void cachePatchRenameItem(const std::string& oldPath, const std::string& newPath, GameItem::Kind k) {
            remapSavedListItem(oldPath, newPath);
            auto apply = [&](ScanSnapshot& s){
                snapErasePath(s, oldPath);
                const std::string dstCat = parseCategoryFromFullPath(newPath, k);
                GameItem gi = makeItemFor(newPath, k);
                snapUpsertItem(s, gi, dstCat);
            };

            // Live members
            {
                ScanSnapshot tmp;
                tmp.categories    = categories;
                tmp.uncategorized = uncategorized;
                tmp.flatAll       = flatAll;
                tmp.categoryNames = categoryNames;
                tmp.hasCategories = hasCategories;

                apply(tmp);

                categories    = std::move(tmp.categories);
                uncategorized = std::move(tmp.uncategorized);
                flatAll       = std::move(tmp.flatAll);
                categoryNames = std::move(tmp.categoryNames);
                hasCategories = tmp.hasCategories;
            }

            // Device snapshot
            {
                std::string key = rootPrefix(currentDevice);
                apply(deviceCache[key].snap);
            }
        }




    // Derive CAT_* (or "") for a PSP path you already normalize elsewhere.
    static std::string deriveCategoryFromPath(const std::string& p) {
        // Examples:
        //   ms0:/ISO/CAT_ARPG/Title.iso          -> CAT_ARPG
        //   ms0:/PSP/GAME/CAT_RPG/MyGame/        -> CAT_RPG
        //   ms0:/ISO/Title.iso                    -> ""
        //   ms0:/PSP/GAME/MyGame/                 -> ""
        auto pos = p.find("CAT_");
        if (pos == std::string::npos) return "";
        // Read token until next slash
        size_t end = p.find('/', pos);
        return (end == std::string::npos) ? p.substr(pos) : p.substr(pos, end - pos);
    }

    // Minimal “make” from known info (kind + new path). Metadata like mtime/icon are resolved lazily in your UI.
    // Fully-populated item factory used by cache patching after Move/Copy.
    // Reads filename/label, extracted title, mtime, size, and sortKey so
    // the destination gets correctly ordered immediately.
    static GameItem makeItemFor(const std::string& newPath, GameItem::Kind k) {
        GameItem gi{};
        gi.path = newPath;
        gi.kind = k;

        // Label from filename or folder name
        gi.label = basenameOf(newPath);

        // Stat for mtime / size, respecting file-or-folder semantics
        SceIoStat st{};
        if (k == GameItem::ISO_FILE) {
            if (sceIoGetstat(newPath.c_str(), &st) >= 0) {
                gi.time     = st.sce_st_ctime;
                gi.sizeBytes= (uint64_t)st.st_size;
            }
        } else {
            // EBOOT folder: stat the directory (no trailing slash)
            if (getStatDirNoSlash(newPath, st)) {
                gi.time     = st.sce_st_mtime;
                uint64_t folderBytes = 0;
                sumDirBytes(newPath, folderBytes);
                gi.sizeBytes = folderBytes;
            }
            gi.isUpdateDlc = isUpdateDlcFolder(newPath);
            gi.isTurboGrafx = isTurboGrafx16Folder(newPath);
            fillEbootIconPaths(gi);
        }
        gi.sortKey = buildLegacySortKey(gi.time);

        // Title extraction (ISO/CSO/ZSO/DAX/JSO vs EBOOT folder)
        if (k == GameItem::ISO_FILE) {
            if      (endsWithNoCase(newPath, ".iso")) { std::string t; if (readIsoTitle(newPath, t))         gi.title = t; }
            else if (endsWithNoCase(newPath, ".cso") || endsWithNoCase(newPath, ".zso")) {
                std::string t; if (readCompressedIsoTitle(newPath, t)) gi.title = t;
            }
            else if (endsWithNoCase(newPath, ".dax")) { std::string t; if (readDaxTitle(newPath, t))         gi.title = t; }
            else if (endsWithNoCase(newPath, ".jso")) { std::string t; if (readJsoTitle(newPath, t))         gi.title = t; }
        } else {
            std::string t; if (getFolderTitle(newPath, t)) gi.title = t;
        }
        sanitizeTitleInPlace(gi.title);
        return gi;
    }


    // Patches both snapshots to reflect Move/Copy outcome.
    // When isMove==true: it erases from srcSnap and inserts into dstSnap.
    // When isMove==false: it leaves src as-is and inserts into dst.
    static void cacheApplyMoveOrCopy(ScanSnapshot& srcSnap, ScanSnapshot& dstSnap,
                                    const std::string& src, const std::string& dst,
                                    GameItem::Kind k, bool isMove) {
        // Remove from source lists first when moving
        if (isMove) snapErasePath(srcSnap, src);

        // Destination collision policy mirrors file ops: replace case-insensitive
        // duplicates at the destination path (e.g. BOOT vs boot).
        snapErasePathCaseInsensitive(dstSnap, dst);

        // Build fully refreshed metadata for the destination
        GameItem gi = makeItemFor(dst, k);

        // Insert into destination lists in correct category and sorted order
        const std::string dstCat = parseCategoryFromFullPath(dst, k);
        snapUpsertItem(dstSnap, gi, dstCat);
    }



    void rebuildFlatFromCache() {
        // Mirror openDevice() behavior when Categories Lite is Off
        workingList = (gclArkOn || gclProOn) ? flatAll : uncategorized;
        sortLikeLegacy(workingList);
        view = View_AllFlat;
        clearUI();
        for (const auto& gi : workingList){
            SceIoDirent e; memset(&e,0,sizeof(e));
            const char* name = (showTitles && !gi.title.empty()) ? gi.title.c_str() : gi.label.c_str();
            strncpy(e.d_name, name, sizeof(e.d_name)-1);
            entries.push_back(e);
            entryPaths.push_back(gi.path);
            entryKinds.push_back(gi.kind);
        }
        showRoots = false;
        rememberListOrder();
    }


    // -----------------------------
    // Drawing helpers (unchanged)
    // -----------------------------
    struct Vertex { unsigned int color; short x,y,z; };
    void drawRect(int x,int y,int w,int h,unsigned col) {
        Vertex* v = (Vertex*)sceGuGetMemory(2*sizeof(Vertex));
        v[0] = {col, (short)x,       (short)y,       0};
        v[1] = {col, (short)(x+w),   (short)(y+h),   0};
        sceGuDisable(GU_TEXTURE_2D);
        sceGuShadeModel(GU_FLAT);
        sceGuAmbientColor(0xFFFFFFFF);
        sceGuDrawArray(GU_SPRITES, GU_COLOR_8888|GU_VERTEX_16BIT|GU_TRANSFORM_2D, 2, 0, v);
        sceGuEnable(GU_TEXTURE_2D);
    }
    void drawHFadeLine(int x, int y, int w, int h, uint8_t midAlpha, int fadePx, uint32_t rgb) {
        if (w <= 0 || h <= 0) return;
        if (fadePx * 2 > w) fadePx = w / 2;
        if (fadePx < 1) fadePx = 1;

        const int steps = 6;
        auto colWithAlpha = [&](uint8_t a)->unsigned { return (unsigned(a) << 24) | (rgb & 0x00FFFFFF); };

        // Left fade
        for (int i = 0; i < steps; ++i) {
            int x0 = x + (fadePx * i) / steps;
            int x1 = x + (fadePx * (i + 1)) / steps;
            int segW = x1 - x0;
            if (segW <= 0) continue;
            uint8_t a = (uint8_t)((midAlpha * (i + 1)) / steps);
            drawRect(x0, y, segW, h, colWithAlpha(a));
        }

        // Middle solid
        int midW = w - (fadePx * 2);
        if (midW > 0) drawRect(x + fadePx, y, midW, h, colWithAlpha(midAlpha));

        // Right fade
        for (int i = 0; i < steps; ++i) {
            int x0 = x + w - fadePx + (fadePx * i) / steps;
            int x1 = x + w - fadePx + (fadePx * (i + 1)) / steps;
            int segW = x1 - x0;
            if (segW <= 0) continue;
            uint8_t a = (uint8_t)((midAlpha * (steps - i)) / steps);
            drawRect(x0, y, segW, h, colWithAlpha(a));
        }
    }
    void drawPieSlice(float cx, float cy, float r, float startRad, float endRad, unsigned col) {
        if (r <= 0.0f || endRad <= startRad) return;
        const float span = endRad - startRad;
        const float full = 6.2831853f;
        int segs = (int)(span / full * 40.0f + 0.5f);
        if (segs < 2) segs = 2;

        struct V { unsigned color; float x,y,z; };
        V* v = (V*)sceGuGetMemory((segs + 2) * sizeof(V));
        v[0] = { col, cx, cy, 0.0f };
        for (int i = 0; i <= segs; ++i) {
            float t = (float)i / (float)segs;
            float a = startRad + span * t;
            v[i + 1] = { col, cx + cosf(a) * r, cy + sinf(a) * r, 0.0f };
        }
        sceGuDisable(GU_TEXTURE_2D);
        sceGuShadeModel(GU_FLAT);
        sceGuAmbientColor(0xFFFFFFFF);
        sceGuDrawArray(GU_TRIANGLE_FAN, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D,
                       segs + 2, 0, v);
        sceGuEnable(GU_TEXTURE_2D);
    }
    void drawPieRingSegment(float cx, float cy, float rOuter, float rInner,
                            float startRad, float endRad, unsigned col) {
        if (rOuter <= rInner || endRad <= startRad) return;
        const float span = endRad - startRad;
        const float full = 6.2831853f;
        int segs = (int)(span / full * 40.0f + 0.5f);
        if (segs < 2) segs = 2;

        struct V { unsigned color; float x,y,z; };
        V* v = (V*)sceGuGetMemory((segs + 1) * 2 * sizeof(V));
        for (int i = 0; i <= segs; ++i) {
            float t = (float)i / (float)segs;
            float a = startRad + span * t;
            float ca = cosf(a);
            float sa = sinf(a);
            v[i * 2 + 0] = { col, cx + ca * rOuter, cy + sa * rOuter, 0.0f };
            v[i * 2 + 1] = { col, cx + ca * rInner, cy + sa * rInner, 0.0f };
        }
        sceGuDisable(GU_TEXTURE_2D);
        sceGuShadeModel(GU_FLAT);
        sceGuAmbientColor(0xFFFFFFFF);
        sceGuDrawArray(GU_TRIANGLE_STRIP, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D,
                       (segs + 1) * 2, 0, v);
        sceGuEnable(GU_TEXTURE_2D);
    }
    static bool utf8Next(const char* s, size_t len, size_t& i, uint32_t& cp) {
        if (i >= len) return false;
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) { cp = c; i += 1; return true; }
        if ((c & 0xE0) == 0xC0 && i + 1 < len) {
            cp = ((c & 0x1F) << 6) | (s[i + 1] & 0x3F);
            i += 2; return true;
        }
        if ((c & 0xF0) == 0xE0 && i + 2 < len) {
            cp = ((c & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F);
            i += 3; return true;
        }
        if ((c & 0xF8) == 0xF0 && i + 3 < len) {
            cp = ((c & 0x07) << 18) | ((s[i + 1] & 0x3F) << 12) |
                 ((s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F);
            i += 4; return true;
        }
        // invalid byte, skip
        cp = c;
        i += 1;
        return true;
    }
    static bool isJapaneseCp(uint32_t cp) {
        return (cp >= 0x3040 && cp <= 0x309F) || // Hiragana
               (cp >= 0x30A0 && cp <= 0x30FF) || // Katakana
               (cp >= 0x31F0 && cp <= 0x31FF) || // Katakana Phonetic Extensions
               (cp >= 0x3400 && cp <= 0x4DBF) || // CJK Ext A
               (cp >= 0x4E00 && cp <= 0x9FFF) || // CJK Unified
               (cp >= 0xFF66 && cp <= 0xFF9D);   // Halfwidth Katakana
    }
    static bool isKoreanCp(uint32_t cp) {
        return (cp >= 0x1100 && cp <= 0x11FF) || // Hangul Jamo
               (cp >= 0x3130 && cp <= 0x318F) || // Hangul Compatibility Jamo
               (cp >= 0xAC00 && cp <= 0xD7AF);   // Hangul Syllables
    }
    intraFont* pickFontForText(const char* s) {
        if (!font || !s || !*s) return font;
        if (!fontJpn && !fontKr) return font;
        bool wantKr = false, wantJpn = false;
        bool sawNonAscii = false;
        bool invalidUtf8 = false;
        size_t len = strlen(s);
        for (size_t i = 0; i < len; ) {
            if (((unsigned char)s[i]) & 0x80) sawNonAscii = true;
            uint32_t cp = 0;
            if (!utf8Next(s, len, i, cp)) { invalidUtf8 = true; break; }
            if (!wantKr && isKoreanCp(cp)) wantKr = true;
            if (!wantJpn && isJapaneseCp(cp)) wantJpn = true;
            if (wantKr || wantJpn) break;
        }
        // Text with Japanese/Korean/Chinese also goes through the Latin font: its
        // Latin letters, digits and punctuation come from ltn0 and every CJK
        // character falls through the alt-font chain (jpn0 -> kr0 -> gb), which
        // gets the same size/colour/glow (kfe_font_chain.h). Matches how popups
        // draw, and avoids jpn0's own ':' whose glow only covers the top dot.
        (void)wantKr; (void)wantJpn; (void)sawNonAscii;
        if (invalidUtf8 && fontJpn) return fontJpn;
        return font;
    }
    void drawTextAligned(float x,float y,const char* s,unsigned col,int align) {
        if (font) {
            intraFont* f = pickFontForText(s);
            if (f) {
                intraFontActivate(f);
                intraFontSetStyle(f,0.5f,col,0,0.0f,align);
                intraFontPrint(f,x,y,s);
                return;
            }
        } else {
            int cx = int(x/8);
            if (align == INTRAFONT_ALIGN_CENTER) {
                cx -= (int)strlen(s) / 2;
            } else if (align == INTRAFONT_ALIGN_RIGHT) {
                cx -= (int)strlen(s);
            }
            if (cx < 0) cx = 0;
            pspDebugScreenSetXY(cx, int(y/8));
            pspDebugScreenSetTextColor(col);
            pspDebugScreenPrintf("%s", s);
        }
    }
    void drawText(float x,float y,const char* s,unsigned col) {
        drawTextAligned(x, y, s, col, INTRAFONT_ALIGN_LEFT);
    }
    // drawText() is fixed at 0.5; this one takes the scale, for status-modal-sized text.
    void drawTextScaled(float x,float y,const char* s,unsigned col,float sc) {
        if (!s) return;
        if (font) {
            intraFont* f = pickFontForText(s);
            if (f) {
                intraFontActivate(f);
                intraFontSetStyle(f, sc, col, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
                intraFontPrint(f, x, y, s);
                return;
            }
        }
        drawTextAligned(x, y, s, col, INTRAFONT_ALIGN_LEFT);
    }
    float measureTextWidth(float size, const char* s) {
        if (!s) return 0.0f;
        if (!font) return (float)(strlen(s) * 8) * size;
        intraFont* f = pickFontForText(s);
        if (!f) return (float)(strlen(s) * 8) * size;
        intraFontActivate(f);
        intraFontSetStyle(f, size, COLOR_WHITE, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
        return intraFontMeasureText(f, s);
    }
    // Key-hint panels: every label in a panel shares one size. It starts at the
    // smallest "|0.9" multiplier among them (translation files) and shrinks
    // further until the widest label fits between its icon and the panel edge.
    struct HintFit { const char* label; float labelX; };
    float hintGroupScale(float baseSize, float rightX, std::initializer_list<HintFit> rows) {
        float sc = 1.0f;
        KfeTextScaleBypass raw;  // measure at the plain size
        for (const HintFit& r : rows) {
            if (!r.label) continue;
            sc = std::min(sc, kfeTextScaleFor(r.label));
            const float w = measureTextWidth(baseSize, r.label);
            const float avail = rightX - r.labelX;
            if (w > 0.0f && w * sc > avail) sc = avail / w;
        }
        return std::max(sc, 0.5f);
    }
    // Where a key-hint label starts (same arithmetic as the drawKeyRowLeft lambdas).
    float hintLabelX(float baseX, Texture* icon, float iconH, bool bumpRight) {
        float x = baseX + (bumpRight ? 10.0f : 0.0f);
        if (icon && icon->data && icon->height > 0)
            x += (float)icon->width * (iconH / (float)icon->height) + 6.0f + (bumpRight ? 4.0f : 0.0f);
        return x + (bumpRight ? 6.0f : 0.0f);
    }
    void drawTextStyled(float x, float y, const char* s, float size, unsigned col, unsigned shadow,
                        int align, bool bold) {
        if (!s) return;
        if (font) {
            intraFont* f = pickFontForText(s);
            if (f) {
                intraFontActivate(f);
                intraFontSetStyle(f, size, col, shadow, 0.0f, align);
                intraFontPrint(f, x, y, s);
                if (bold) intraFontPrint(f, x + 1.0f, y, s);
                return;
            }
        } else {
            drawTextAligned(x, y, s, col, align);
            if (bold) drawTextAligned(x + 1.0f, y, s, col, align);
        }
    }
    void drawTextureScaled(Texture* t, float x, float y, float targetH, unsigned color) {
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
        sceGuTexFilter(GU_LINEAR, GU_LINEAR);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        sceGuEnable(GU_TEXTURE_2D);

        struct V { float u,v; unsigned color; float x,y,z; };
        V* vtx = (V*)sceGuGetMemory(2 * sizeof(V));
        vtx[0] = { 0.0f,            0.0f,            color, x,      y,      0.0f };
        vtx[1] = { (float)w, (float)h, color, x + dw, y + dh, 0.0f };
        sceGuDrawArray(GU_SPRITES, GU_TEXTURE_32BITF | GU_COLOR_8888 |
                                  GU_VERTEX_32BITF  | GU_TRANSFORM_2D, 2, nullptr, vtx);
        sceGuDisable(GU_TEXTURE_2D);
    }
    void drawTextureScaledTight(Texture* t, float x, float y, float targetH, unsigned color) {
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
        sceGuTexFilter(GU_LINEAR, GU_LINEAR);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        sceGuEnable(GU_TEXTURE_2D);

        struct V { float u,v; unsigned color; float x,y,z; };
        V* vtx = (V*)sceGuGetMemory(2 * sizeof(V));
        // Full image (0..w, 0..h). The old half-texel inset squashed the
        // outermost rows/columns to half size -- the home animation's head got
        // clipped when it bobbed into the top row. Edge texels are replicated
        // into the padding at load (Texture.cpp), so linear filtering does not
        // fade the borders either.
        vtx[0] = { 0.0f,     0.0f,     color, x,      y,      0.0f };
        vtx[1] = { (float)w, (float)h, color, x + dw, y + dh, 0.0f };
        sceGuDrawArray(GU_SPRITES, GU_TEXTURE_32BITF | GU_COLOR_8888 |
                                  GU_VERTEX_32BITF  | GU_TRANSFORM_2D, 2, nullptr, vtx);
        sceGuDisable(GU_TEXTURE_2D);
    }
    // maxChars counts UTF-8 characters (not bytes), so a translated or non-ASCII
    // label is never cut in the middle of a character.
    static std::string ellipsizeText(const std::string& s, size_t maxChars) {
        auto byteOffsetOfChar = [&](size_t n) -> size_t {
            size_t i = 0, count = 0;
            while (i < s.size() && count < n) {
                ++i;
                while (i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) ++i;
                ++count;
            }
            return i;
        };
        if (byteOffsetOfChar(maxChars) >= s.size()) return s;
        if (maxChars <= 3) return s.substr(0, byteOffsetOfChar(maxChars));
        return s.substr(0, byteOffsetOfChar(maxChars - 3)) + "...";
    }
    std::string currentCategoryHeaderLabel() const {
        if (view == View_CategoryContents) {
            if (!strcasecmp(currentCategory.c_str(), "Uncategorized")) return TR("ui_uncategorized", "Uncategorized");
            if (!currentCategory.empty()) return currentCategory;
            return TR("ui_uncategorized", "Uncategorized");
        }
        if (view == View_AllFlat) {
            if (gclArkOn || gclProOn) return TR("ui_all_content", "All content");
            return TR("ui_uncategorized", "Uncategorized");
        }
        return currentDeviceHeaderName();
    }
    void drawHeader() {
        const int bannerH = 15;
        const float textY = (float)(bannerH - 4);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
        drawRect(0, 0, SCREEN_WIDTH, bannerH, COLOR_BANNER);

        std::string leftLabel = "Homebrew Sorter Ultimate";
        std::string leftLabelMutedSuffix = " v1.41";
        Texture* deviceIcon = nullptr;
        const bool opHeader = (actionMode != AM_None &&
                               (opPhase == OP_SelectDevice || opPhase == OP_SelectCategory ||
                                opPhase == OP_Confirm));

        auto pickDeviceIcon = [&]() {
            if (!strncasecmp(currentDevice.c_str(), "ms0:", 4)) {
                deviceIcon = memcardSmallIcon;
            } else if (!strncasecmp(currentDevice.c_str(), "ef0:", 4)) {
                deviceIcon = internalSmallIcon;
            }
        };
        auto pickDeviceIconFor = [&](const std::string& dev) {
            if (!strncasecmp(dev.c_str(), "ms0:", 4)) {
                deviceIcon = memcardSmallIcon;
            } else if (!strncasecmp(dev.c_str(), "ef0:", 4)) {
                deviceIcon = internalSmallIcon;
            }
        };

        if (opHeader) {
            leftLabel = (actionMode == AM_Copy) ? TR("ui_hdr_copy_operation", "Copy Operation")
                                                : TR("ui_hdr_move_operation", "Move Operation");
            leftLabelMutedSuffix.clear();
            deviceIcon = nullptr;
            if ((opPhase == OP_SelectCategory || opPhase == OP_Confirm) &&
                !opDestDevice.empty() && opDestDevice[0] != '_') {
                pickDeviceIconFor(opDestDevice);
            }
        } else if (!showRoots && (view == View_Categories || view == View_GclSettings)) {
            leftLabel = currentDeviceHeaderName();
            leftLabelMutedSuffix.clear();
            pickDeviceIcon();
        } else if (!showRoots && (view == View_CategoryContents || view == View_AllFlat)) {
            leftLabel = ellipsizeText(currentCategoryHeaderLabel(), 23);
            leftLabelMutedSuffix.clear();
            pickDeviceIcon();
        }

        float textX = 5.0f;
        // Draw device icon if applicable (11px tall, positioned 2px from top)
        if (deviceIcon && deviceIcon->data) {
            const float iconH = 11.0f;
            const float iconY = 2.0f;
            const float iconW = (float)deviceIcon->width * (iconH / (float)deviceIcon->height);
            drawTextureScaled(deviceIcon, textX, iconY, iconH, 0xFFFFFFFF);
            textX += iconW + 3.0f;  // Icon width + 3px gap
        }

        if (!leftLabelMutedSuffix.empty()) {
            // Draw app name in white and version suffix in the same muted color used by
            // "Animation by:" / "Change Animation".
            drawTextAligned(textX, textY, leftLabel.c_str(), COLOR_WHITE, INTRAFONT_ALIGN_LEFT);
            const float appW = measureTextWidth(0.5f, leftLabel.c_str());
            drawTextAligned(textX + appW, textY, leftLabelMutedSuffix.c_str(), 0xFFBBBBBB, INTRAFONT_ALIGN_LEFT);
        } else {
            drawTextAligned(textX, textY, leftLabel.c_str(), COLOR_WHITE, INTRAFONT_ALIGN_LEFT);
        }
        // Underscores get their line from the font wrapper (kfe_font_chain.h).

        // Where the left label ends -- the centred middle text must not run into it.
        float leftEndX = textX + measureTextWidth(0.5f, leftLabel.c_str());
        if (!leftLabelMutedSuffix.empty()) leftEndX += measureTextWidth(0.5f, leftLabelMutedSuffix.c_str());

        char mid[128];
        mid[0] = '\0';
        if (opHeader) {
            const int count = (opSrcCount > 0) ? opSrcCount : (int)opSrcPaths.size();
            const std::string total = humanSize3(opSrcTotalBytes);
            const char* appWord = (count == 1) ? TR("ui_app_singular", "App") : TR("common_apps", "Apps");
            snprintf(mid, sizeof(mid), "%d %s / %s", count, appWord, total.c_str());
        } else if (showRoots) {
            snprintf(mid, sizeof(mid), "%s", TR("ui_hdr_main_menu", "Main Menu"));
        } else if (view == View_Categories) {
            snprintf(mid, sizeof(mid), TR("ui_hdr_categories_n", "Categories: %d"), categoryDisplayCount());
        } else if (view == View_GclSettings) {
            snprintf(mid, sizeof(mid), "%s", TR("ui_hdr_categories_settings", "Categories Settings"));
        } else if (view == View_CategoryContents || view == View_AllFlat) {
            int appCount = (int)workingList.size();
            int selectedCount = 0;
            uint64_t selectedBytes = 0;
            if (!checked.empty()) {
                for (const auto& gi : workingList) {
                    if (checked.find(gi.path) != checked.end()) {
                        ++selectedCount;
                        selectedBytes += gi.sizeBytes;
                    }
                }
            }
            if (selectedCount > 0) {
                const std::string total = humanSize3(selectedBytes);
                snprintf(mid, sizeof(mid), TR("ui_hdr_n_selected", "%d Selected / %s"), selectedCount, total.c_str());
            } else {
                snprintf(mid, sizeof(mid), TR("ui_hdr_apps_found_n", "Apps Found: %d"), appCount);
            }
        }

        ScePspDateTime now{};
        sceRtcGetCurrentClockLocalTime(&now);
        char date[48];
        {
            // Most common local date/time style for the system language.
            const unsigned Y = (unsigned)now.year, M = (unsigned)now.month, D = (unsigned)now.day;
            const unsigned h = (unsigned)now.hour, mi = (unsigned)now.minute;
            unsigned hour12 = h % 12;
            if (hour12 == 0) hour12 = 12;
            const char* ampm = (h < 12) ? TR("ui_time_am", "AM") : TR("ui_time_pm", "PM");
            switch (kfei18n::languageId()) {
                case PSP_SYSTEMPARAM_LANGUAGE_JAPANESE:             // 2026/12/13 13:05
                case PSP_SYSTEMPARAM_LANGUAGE_CHINESE_SIMPLIFIED:
                    snprintf(date, sizeof(date), "%04u/%02u/%02u %02u:%02u", Y, M, D, h, mi);
                    break;
                case PSP_SYSTEMPARAM_LANGUAGE_CHINESE_TRADITIONAL:  // 2026/12/13 下午 01:05
                    snprintf(date, sizeof(date), "%04u/%02u/%02u %s %02u:%02u", Y, M, D, ampm, hour12, mi);
                    break;
                case PSP_SYSTEMPARAM_LANGUAGE_KOREAN:               // 2026.12.13 오후 1:05
                    snprintf(date, sizeof(date), "%04u.%02u.%02u %s %u:%02u", Y, M, D, ampm, hour12, mi);
                    break;
                case PSP_SYSTEMPARAM_LANGUAGE_GERMAN:               // 13.12.2026 13:05
                case PSP_SYSTEMPARAM_LANGUAGE_RUSSIAN:
                    snprintf(date, sizeof(date), "%02u.%02u.%04u %02u:%02u", D, M, Y, h, mi);
                    break;
                case PSP_SYSTEMPARAM_LANGUAGE_DUTCH:                // 13-12-2026 13:05
                    snprintf(date, sizeof(date), "%02u-%02u-%04u %02u:%02u", D, M, Y, h, mi);
                    break;
                case PSP_SYSTEMPARAM_LANGUAGE_FRENCH:               // 13/12/2026 13:05
                case PSP_SYSTEMPARAM_LANGUAGE_SPANISH:
                case PSP_SYSTEMPARAM_LANGUAGE_ITALIAN:
                case PSP_SYSTEMPARAM_LANGUAGE_PORTUGUESE:
                    snprintf(date, sizeof(date), "%02u/%02u/%04u %02u:%02u", D, M, Y, h, mi);
                    break;
                default:                                            // 12/13/2026 01:05 PM
                    snprintf(date, sizeof(date), "%02u/%02u/%04u %02u:%02u %s", M, D, Y, hour12, mi, ampm);
                    break;
            }
        }
        drawTextAligned(SCREEN_WIDTH - 5.0f, textY, date, COLOR_WHITE, INTRAFONT_ALIGN_RIGHT);

        // Middle text ("Apps Found: 3", "Main Menu", ...): the same place on
        // every page -- centred on the screen as a whole (label + value). Only
        // nudged (or, as a last resort, shrunk) if a long translation would
        // collide with the left label or the clock.
        if (mid[0]) {
            const float gap = 8.0f;
            const float minX = leftEndX + gap;
            const float maxX = SCREEN_WIDTH - 5.0f - measureTextWidth(0.5f, date) - gap;
            float sc = 0.5f;
            float w = measureTextWidth(sc, mid);
            if (w > maxX - minX && w > 0.0f) {
                sc = 0.5f * (maxX - minX) / w;
                if (sc < 0.35f) sc = 0.35f;
                w = measureTextWidth(sc, mid);
            }
            float x = SCREEN_WIDTH * 0.5f - w * 0.5f;
            if (x + w > maxX) x = maxX - w;
            if (x < minX) x = minX;
            drawTextStyled(x, textY, mid, sc, COLOR_WHITE, 0, INTRAFONT_ALIGN_LEFT, false);
        }

        if (showRoots) {
            if (actionMode != AM_None && !opHeader) {
                const char* msg = (actionMode == AM_Copy)
                    ? TR("ui_select_dest_storage_copy", "Select Destination Storage (Copy Mode)")
                    : TR("ui_select_dest_storage_move", "Select Destination Storage (Move Mode)");
                drawText(10, 25, msg, COLOR_WHITE);
            }
        } else if (!(view == View_CategoryContents || view == View_AllFlat)) {
            char buf[256];
            const char* lbl = showTitles ? "App Title" : "File/Folder";
            if (view == View_Categories || view == View_GclSettings) {
                buf[0] = '\0'; // no secondary header text on Categories screen
            } else if (view == View_CategoryContents) {
                snprintf(buf, sizeof(buf), "Category: %s — %s  | Label: %s", currentCategory.c_str(), rootDisplayName(currentDevice.c_str()), lbl);
            } else {
                snprintf(buf, sizeof(buf), "%s — All content  | Label: %s", rootDisplayName(currentDevice.c_str()), lbl);
            }
            drawText(10,25,buf,COLOR_WHITE);
        }

    }

    void freeSelectionIcon() {
        if (selectionIconTex && selectionIconTex != placeholderIconTexture) {
            texFree(selectionIconTex);
        }
        selectionIconTex = nullptr;
        selectionIconKey.clear();
    }

    void freeCategoryIcon() {
        if (categoryIconTex) {
            texFree(categoryIconTex);
        }
        categoryIconTex = nullptr;
        categoryIconKey.clear();
        categoryIconMissing = false;
    }

    std::string findCategoryIconPath(const std::string& cat) const {
        if (cat.empty()) return {};
        if (!strcasecmp(cat.c_str(), kCatSettingsLabel)) return {};
        if (!strcasecmp(cat.c_str(), "Uncategorized")) return {};
        if (currentDevice.empty()) return {};

        // Same order as scanDevice(), so the first ICON0 found matches what the scan recorded.
        const char* roots[] = {"ISO/","PSP/GAME/","PSP/GAME150/"};
        for (const char* r : roots) {
            std::string dir = currentDevice + std::string(r) + cat;
            if (!dirExists(dir)) continue;
            std::string iconPath = findFileCaseInsensitive(dir, "ICON0.PNG");
            if (!iconPath.empty()) return iconPath;
        }
        return {};
    }

    void ensureCategoryIcon() {
        if (msgBox || showRoots || view != View_Categories || selectedIndex < 0 || selectedIndex >= (int)entries.size()) {
            freeCategoryIcon();
            return;
        }
        const char* name = entries[selectedIndex].d_name;
        if (!name || !name[0]) { freeCategoryIcon(); return; }
        const std::string key(name);
        if (key == categoryIconKey && (categoryIconTex || categoryIconMissing)) return;

        freeCategoryIcon();
        const std::string memoKey = rootPrefix(currentDevice) + key;
        auto memo = categoryIconPathMemo.find(memoKey);
        std::string iconPath;
        if (memo != categoryIconPathMemo.end()) {
            iconPath = memo->second;
        } else {
            iconPath = findCategoryIconPath(key);
            categoryIconPathMemo[memoKey] = iconPath;
        }
        if (iconPath.empty()) {
            categoryIconKey = key;
            categoryIconMissing = true;
            return;
        }
        Texture* t = texLoadPNG(iconPath.c_str());
        if (!t || !t->data) {
            if (t) texFree(t);
            categoryIconKey = key;
            categoryIconMissing = true;
            return;
        }
        categoryIconTex = t;
        categoryIconKey = key;
        categoryIconMissing = false;
    }

    void drawCategoryIconLowerRight() {
        if (!categoryIconTex || !categoryIconTex->data) return;

        const int boxW = 144, boxH = 80;
        const float ctrlX = 290.0f;
        const float ctrlW = 185.0f;
        const int controlsTop = SCREEN_HEIGHT - 30;

        const int w   = categoryIconTex->width;
        const int h   = categoryIconTex->height;
        const int tbw = categoryIconTex->stride;

        float sx = (float)boxW / (float)w;
        float sy = (float)boxH / (float)h;
        float s  = (sx < sy) ? sx : sy;
        if (s > 1.0f) s = 1.0f;
        int dw = (int)(w * s), dh = (int)(h * s);

        const int boxX = (int)(ctrlX + (ctrlW - boxW) * 0.5f);
        const int boxY = controlsTop - 6 - boxH + 12;
        int x = boxX + (boxW - dw) / 2 + 1;
        int y = boxY + (boxH - dh) / 2;

        // Height must be the padded power-of-two, not the stride: for a portrait
        // image (height > stride) declaring tbw rows leaves the bottom rows outside
        // the texture, and GU_CLAMP then repeats the last valid row down the sprite.
        int th = 1; while (th < h) th <<= 1;
        sceKernelDcacheWritebackRange(categoryIconTex->data, tbw * h * 4);
        sceGuTexFlush();

        sceGuTexMode(GU_PSM_8888, 0, 0, GU_FALSE);
        sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
        sceGuTexImage(0, tbw, th, tbw, categoryIconTex->data);
        sceGuTexFilter(GU_LINEAR, GU_LINEAR);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        sceGuEnable(GU_TEXTURE_2D);

        const float u0 = 0.0f, v0 = 0.0f;
        const float u1 = (float)w - 0.5f;
        const float v1 = (float)h - 0.5f;

        struct V { float u,v; unsigned color; float x,y,z; };
        V* vtx = (V*)sceGuGetMemory(2 * sizeof(V));
        vtx[0] = { u0, v0, 0xFFFFFFFF, (float)x,      (float)y,      0.0f };
        vtx[1] = { u1, v1, 0xFFFFFFFF, (float)(x+dw), (float)(y+dh), 0.0f };
        sceGuDrawArray(GU_SPRITES, GU_TEXTURE_32BITF | GU_COLOR_8888 |
                                  GU_VERTEX_32BITF  | GU_TRANSFORM_2D, 2, nullptr, vtx);
        sceGuDisable(GU_TEXTURE_2D);
    }

    Texture* loadIconForGameItem(const GameItem& gi) {
        if (gi.kind == GameItem::EBOOT_FOLDER) {
            // TurboGrafx16 folders ship no ICON0.PNG and no PBP to pull one out of,
            // so stand in the TurboGrafx16 logo. Loaded from disk rather than reusing
            // the row-icon texture: the caller takes ownership of what we return and
            // frees it when the selection moves, which would destroy a shared one.
            if (gi.isTurboGrafx) {
                const std::string logo = currentExecBaseDir() + "resources/turbografx16_logo.png";
                if (Texture* t = texLoadPNG(logo.c_str())) return t;
                // Missing logo falls through; ebootHasIconSource() reports no source
                // for these folders, so the caller memoizes the miss instead of
                // retrying the same absent file every 250ms.
            }
            if (!gi.iconPath.empty()) {
                if (Texture* t = texLoadPNG(gi.iconPath.c_str())) return t;
            }
            if (!gi.pbpPath.empty()) {
                if (Texture* t = loadIconFromPBP(gi.pbpPath)) return t;
            }
            // Fallback: legacy scan if cached paths are empty/outdated
            std::string iconPath = findFileCaseInsensitive(gi.path, "ICON0.PNG");
            if (!iconPath.empty()) {
                if (Texture* t = texLoadPNG(iconPath.c_str())) return t;
            }
            std::string eboot = findEbootCaseInsensitive(gi.path);
            if (!eboot.empty()) {
                if (Texture* t = loadIconFromPBP(eboot)) return t;
            }
            return nullptr;
        }
        const std::string& p = gi.path;
        if (endsWithNoCase(p, ".iso")) {
            return loadIsoIconPNG(p);
        } else if (endsWithNoCase(p, ".cso") || endsWithNoCase(p, ".zso")) {
            return loadCompressedIsoIconPNG(p);
        } else if (endsWithNoCase(p, ".jso")) {
            std::vector<uint8_t> png;
            if (readJsoIconPNG(p, png) && !png.empty()) return texLoadPNGFromMemory(png.data(), (int)png.size());
            return nullptr;
        } else if (endsWithNoCase(p, ".dax")) {
            std::vector<uint8_t> png;
            if (readDaxIconPNG(p, png) && !png.empty()) return texLoadPNGFromMemory(png.data(), (int)png.size());
            return nullptr;
        }
        return nullptr;
    }

    bool ebootHasIconSource(const GameItem& gi) {
        if (gi.kind != GameItem::EBOOT_FOLDER) return false;
        if (!gi.iconPath.empty() || !gi.pbpPath.empty()) return true;
        if (!findFileCaseInsensitive(gi.path, "ICON0.PNG").empty()) return true;
        return !findEbootCaseInsensitive(gi.path).empty();
    }

    void ensureSelectionIcon() {
        if (msgBox || showRoots || !(view==View_AllFlat || view==View_CategoryContents)
            || selectedIndex < 0 || selectedIndex >= (int)entries.size()
            || FIO_S_ISDIR(entries[selectedIndex].d_stat.st_mode)) {
            freeSelectionIcon();
            return;
        }
        if (selectedIndex >= (int)workingList.size()) { freeSelectionIcon(); return; }

        const GameItem& gi = workingList[selectedIndex];
        const std::string key = gi.path;
        const unsigned long long nowUs = (unsigned long long)sceKernelGetSystemTimeWide();

        // If we just renamed this item, restore the previously displayed ICON0 immediately.
        if (iconCarryTex && key == iconCarryForPath) {
            selectionIconTex = iconCarryTex;
            selectionIconKey = iconCarryForPath;
            iconCarryTex = nullptr;
            iconCarryForPath.clear();
            selectionIconRetryAtUs = 0;
            return;
        }

        if (key == selectionIconKey && selectionIconTex) {
            if (selectionIconTex != placeholderIconTexture) return;
            if (noIconPaths.find(key) != noIconPaths.end()) return;
            if (nowUs < selectionIconRetryAtUs) return;
        } else {
            selectionIconRetryAtUs = 0;
        }

        freeSelectionIcon();

        if (noIconPaths.find(key) != noIconPaths.end()) {
            selectionIconTex = placeholderIconTexture;
            selectionIconKey = key;
            return;
        }

        Texture* t = loadIconForGameItem(gi);
        if (t) {
            selectionIconTex = t;
            selectionIconRetryAtUs = 0;
        } else {
            selectionIconTex = placeholderIconTexture;
            const bool cacheFailure = (gi.kind == GameItem::EBOOT_FOLDER) && !ebootHasIconSource(gi);
            if (cacheFailure) {
                if (nowUs >= noIconMemoGraceUntilUs) noIconPaths.insert(key);
                selectionIconRetryAtUs = 0;
            } else {
                // Transient miss: keep retrying while selected, but throttle retries.
                selectionIconRetryAtUs = nowUs + 250000ULL; // 250ms
            }
        }
        selectionIconKey = key;
    }


    void drawSelectedIconLowerRight() {
        if (!selectionIconTex || !selectionIconTex->data) return;

        const int boxW = 144, boxH = 80;
        const float ctrlX = 290.0f;
        const float ctrlW = 185.0f;
        const int controlsTop = SCREEN_HEIGHT - 30;

        const int w   = selectionIconTex->width;
        const int h   = selectionIconTex->height;
        const int tbw = selectionIconTex->stride;

        float sx = (float)boxW / (float)w;
        float sy = (float)boxH / (float)h;
        float s  = (sx < sy) ? sx : sy;
        if (s > 1.0f) s = 1.0f;
        int dw = (int)(w * s), dh = (int)(h * s);

        const int boxX = (int)(ctrlX + (ctrlW - boxW) * 0.5f);
        const int boxY = controlsTop - 6 - boxH + 12;
        int x = boxX + (boxW - dw) / 2 + 1;
        int y = boxY + (boxH - dh) / 2;

        // Height must be the padded power-of-two, not the stride: for a portrait
        // image (height > stride) declaring tbw rows leaves the bottom rows outside
        // the texture, and GU_CLAMP then repeats the last valid row down the sprite.
        int th = 1; while (th < h) th <<= 1;
        sceKernelDcacheWritebackRange(selectionIconTex->data, tbw * h * 4);
        sceGuTexFlush();

        sceGuTexMode(GU_PSM_8888, 0, 0, GU_FALSE);
        sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
        sceGuTexImage(0, tbw, th, tbw, selectionIconTex->data);
        sceGuTexFilter(GU_LINEAR, GU_LINEAR);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        sceGuEnable(GU_TEXTURE_2D);

        const float u0 = 0.0f, v0 = 0.0f;
        const float u1 = (float)w - 0.5f;
        const float v1 = (float)h - 0.5f;

        struct V { float u,v; unsigned color; float x,y,z; };
        V* vtx = (V*)sceGuGetMemory(2 * sizeof(V));
        vtx[0] = { u0, v0, 0xFFFFFFFF, (float)x,      (float)y,      0.0f };
        vtx[1] = { u1, v1, 0xFFFFFFFF, (float)(x+dw), (float)(y+dh), 0.0f };
        sceGuDrawArray(GU_SPRITES, GU_TEXTURE_32BITF | GU_COLOR_8888 |
                                  GU_VERTEX_32BITF  | GU_TRANSFORM_2D, 2, nullptr, vtx);
        sceGuDisable(GU_TEXTURE_2D);
    }

    void presentAfterModalClose() {
        renderOneFrame();
        renderOneFrame();
    }

    void drawRootMenu() {
        if (entries.empty()) return;

        intraFontActivate(font);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD,GU_SRC_ALPHA,GU_ONE_MINUS_SRC_ALPHA,0,0);

        const float panelX = 5.0f;
        const float panelY = 22.0f;
        const float panelW = 280.0f;
        const float panelH = 226.0f;
        drawRect((int)panelX, (int)(panelY - 1.0f), (int)panelW, (int)(panelH + 1.0f), COLOR_BANNER);

        const float ctrlX = 290.0f;
        const float ctrlY = 22.0f;
        const float ctrlW = 185.0f;
        const bool devicePicker =
            (opPhase == OP_SelectDevice) ||
            (actionMode != AM_None && showRoots && opPhase == OP_Confirm);

        if (devicePicker) {
            const float ctrlH = 39.0f;
            drawRect((int)ctrlX, (int)(ctrlY - 1.0f), (int)ctrlW, (int)(ctrlH + 1.0f), COLOR_BANNER);
            const unsigned keyTextCol = 0xFFBBBBBB;
            const float hintScale = hintGroupScale(0.7f, ctrlX + ctrlW - 4.0f, {
                { TR("common_select", "Select"), hintLabelX(ctrlX + 5.0f, okIconTexture, 15.0f, true) },
                { TR("common_back", "Back"),     hintLabelX(ctrlX + 5.0f, circleIconTexture, 15.0f, true) },
            });
            auto drawKeyRowLeft = [&](float baseX, float& y, Texture* icon, const char* label,
                                      bool bumpRight, unsigned textCol){
                float iconH = 15.0f;
                float iconW = 0.0f;
                if (icon && icon->data && icon->height > 0) {
                    iconW = (float)icon->width * (iconH / (float)icon->height);
                }
                const float gap = (iconW > 0.0f) ? (6.0f + (bumpRight ? 4.0f : 0.0f)) : 0.0f;
                float x = baseX + (bumpRight ? 6.0f : 0.0f);
                if (bumpRight) x += 4.0f;
                if (icon && icon->data && icon->height > 0) {
                    drawTextureScaled(icon, x, y - 10.0f, iconH, 0xFFFFFFFF);
                    x += iconW + gap;
                }
                const float labelPad = bumpRight ? 6.0f : 0.0f;
                { KfeTextScaleBypass b; drawTextStyled(x + labelPad, y + 2.0f, label, 0.7f * hintScale, textCol, 0, INTRAFONT_ALIGN_LEFT, false); }
                y += 17.0f;
            };

            float keyY = ctrlY + 13.0f;
            const float keyX = ctrlX + 5.0f;
            drawKeyRowLeft(keyX, keyY, okIconTexture, TR("common_select", "Select"), true, keyTextCol);
            drawKeyRowLeft(keyX, keyY, circleIconTexture, TR("common_back", "Back"), true, keyTextCol);

            const int rowCount = (int)entries.size();
            const float top = panelY + 4.0f;
            const float bottom = panelY + panelH - 4.0f;
            const float rowH = (rowCount > 0) ? ((bottom - top) / (float)rowCount) : 0.0f;
            const float deviceShiftX = 12.0f;
            const float textCenterX = panelX + (panelW * 0.5f) + deviceShiftX;
            const float iconGap = 10.0f;
            const float iconYOffsetBase = -6.0f;

            const unsigned freeCol = 0xFFBBBBBB;
            const unsigned usedCol = 0xFF17D0FD; // same as "Save List Order"
            const unsigned needWarnCol = COLOR_RED;
            const unsigned needOkCol = 0xFFFFC88C; // baby blue (ABGR)
            const unsigned pieBgCol = 0x66BBBBBB; // 40% gray

            for (int i = 0; i < rowCount; ++i) {
                const char* name = entries[i].d_name;
                if (!name || (!strcmp(name, "__USB_MODE__") || !strcmp(name, "__GCL_TOGGLE__"))) continue;

                const bool sel = (i == selectedIndex);
                const bool disabled = (i < (int)rowFlags.size() && (rowFlags[i] & ROW_DISABLED));
                const bool present = (i < (int)rowPresent.size()) ? (rowPresent[i] != 0) : !disabled;
                const unsigned baseCol = disabled ? COLOR_GRAY : COLOR_WHITE;
                const unsigned textCol = sel ? COLOR_BLACK : baseCol;
                const unsigned shadowCol = sel ? COLOR_WHITE : 0x40000000;
                const unsigned iconCol = disabled ? 0x66FFFFFF : 0xFFFFFFFF;

                const int rowIndex = i;
                const float rowTop = top + rowH * rowIndex;
                const float centerY = rowTop + rowH * 0.5f;
                float rowShift = 0.0f;
                if (!strcmp(name, "ms0:/")) rowShift = -3.0f;
                else if (!strcmp(name, "ef0:/")) rowShift = 3.0f;
                const float nameCenterY = (centerY - 28.0f) + rowShift;
                const float pieCenterY = (centerY + 25.0f) + rowShift;

                const char* lines[2] = { nullptr, nullptr };
                int lineCount = 1;
                float scale = 0.75f;
                Texture* icon = nullptr;
                float iconH = 0.0f;

                if (!strcmp(name, "ms0:/")) {
                    lines[0] = TR("ui_root_memory_stick_l1", "Memory"); lines[1] = TR("ui_root_memory_stick_l2", "Stick"); lineCount = 2;
                    scale = 0.95f; icon = rootMemIcon; iconH = 40.0f;
                } else if (!strcmp(name, "ef0:/")) {
                    lines[0] = TR("ui_root_system_storage_l1", "System"); lines[1] = TR("ui_root_system_storage_l2", "Storage"); lineCount = 2;
                    scale = 0.95f; icon = rootInternalIcon; iconH = 40.0f;
                } else {
                    lines[0] = rootDisplayName(name);
                    scale = 0.6f; icon = nullptr; iconH = 0.0f;
                }

                float rowYOffset = 0.0f;
                if (!strcmp(name, "ms0:/")) rowYOffset = 4.0f;
                else if (!strcmp(name, "ef0:/")) rowYOffset = 5.0f;

                const float lineH = 16.0f * scale;
                const float blockH = lineH * (float)lineCount;
                const float firstBaseline = (nameCenterY + rowYOffset) - (blockH * 0.5f) + (lineH * 0.75f);

                float maxW = 0.0f;
                for (int l = 0; l < lineCount; ++l) {
                    float w = measureTextWidth(scale, lines[l]);
                    if (w > maxW) maxW = w;
                }
                const float textLeftX = textCenterX - (maxW * 0.5f);

                if (icon && iconH > 0.0f && icon->height > 0) {
                    float iconW = (float)icon->width * (iconH / (float)icon->height);
                    float iconX = textLeftX - iconGap - iconW;
                    if (!strcmp(name, "ms0:/")) iconX -= 6.0f;
                    float iconY = (nameCenterY + rowYOffset) - (iconH * 0.5f) + iconYOffsetBase + 5.0f;
                    drawTextureScaled(icon, iconX, iconY, iconH, iconCol);
                }

                const float lineGap = (!strcmp(name, "ms0:/") || !strcmp(name, "ef0:/")) ? 2.0f : 0.0f;
                for (int l = 0; l < lineCount; ++l) {
                    drawTextStyled(textCenterX, firstBaseline + (lineH * l) + (lineGap * l),
                                   lines[l], scale, textCol, shadowCol, INTRAFONT_ALIGN_CENTER, true);
                }

                const bool hideCopyMsInfo =
                    (actionMode == AM_Copy && runningFromEf0 && !strcmp(name, "ms0:/"));
                const bool showStorageInfo = present && !hideCopyMsInfo;
                if (showStorageInfo) {
                    const float pieR = 22.0f;
                    const float pieX = panelX + 60.0f + deviceShiftX;
                    const float infoX = pieX + pieR + 8.0f;
                    const float infoScale = 0.6f;
                    const float infoLineH = 16.0f * infoScale + 3.0f;

                    uint64_t freeB = (i < (int)rowFreeBytes.size()) ? rowFreeBytes[i] : 0;
                    uint64_t needB = (i < (int)rowNeedBytes.size()) ? rowNeedBytes[i] : 0;
                    uint64_t totalB = (i < (int)rowTotalBytes.size()) ? rowTotalBytes[i] : 0;
                    if (present && totalB == 0) {
                        getTotalBytesCMF(name, totalB);
                        if (i < (int)rowTotalBytes.size()) rowTotalBytes[i] = totalB;
                    }
                    uint64_t usedB = (totalB > freeB) ? (totalB - freeB) : 0;

                    const bool isSameMove = (actionMode == AM_Move && !preOpDevice.empty() && !strcasecmp(preOpDevice.c_str(), name));
                    if (isSameMove) needB = 0;
                    const bool noSpace = (i < (int)rowReason.size()) && (rowReason[i] == RD_NO_SPACE);
                    const unsigned needCol = noSpace ? needWarnCol : needOkCol;

                    float usedRatio = (totalB > 0) ? (float)usedB / (float)totalB : 0.0f;
                    float needRatio = (totalB > 0) ? (float)needB / (float)totalB : 0.0f;
                    if (usedRatio < 0.0f) usedRatio = 0.0f;
                    if (usedRatio > 1.0f) usedRatio = 1.0f;
                    if (needRatio < 0.0f) needRatio = 0.0f;
                    if (needRatio > (1.0f - usedRatio)) needRatio = 1.0f - usedRatio;

                    const float startA = -1.5707963f;
                    drawPieSlice(pieX, pieCenterY, pieR, 0.0f, 6.2831853f, pieBgCol);
                    if (usedRatio > 0.0f) {
                        drawPieSlice(pieX, pieCenterY, pieR, startA, startA + usedRatio * 6.2831853f, usedCol);
                    }
                    if (needRatio > 0.0f) {
                        float needStart = startA + usedRatio * 6.2831853f;
                        drawPieSlice(pieX, pieCenterY, pieR, needStart, needStart + needRatio * 6.2831853f, needCol);
                    }

                    // Subtle perimeter highlights/shadows for a simple 3D look.
                    if (pieR > 6.0f) {
                        const float ringOuter = pieR;
                        const float ringInner = pieR - 2.0f;
                        drawPieRingSegment(pieX, pieCenterY, ringOuter, ringInner, -2.4f, -0.8f, 0x55FFFFFF);
                        drawPieRingSegment(pieX, pieCenterY, ringOuter, ringInner, 1.2f, 2.6f, 0x33000000);
                        drawPieRingSegment(pieX, pieCenterY, pieR - 1.0f, pieR - 5.0f,
                                           -0.9f, -0.2f, 0x88FFFFFF);
                    }

                    float infoY = pieCenterY - infoLineH;
                    const std::string freeStr = (freeB > 0 || totalB > 0) ? humanSize3(freeB) : std::string("--");
                    const std::string usedStr = (totalB > 0) ? humanSize3(usedB) : std::string("--");
                    const bool showNeed = (needB > 0) || isSameMove;

                    char freeLine[128];
                    snprintf(freeLine, sizeof(freeLine), TR("ui_free_space", "Free Space: %s"), freeStr.c_str());
                    drawTextStyled(infoX, infoY, freeLine, infoScale, freeCol, 0, INTRAFONT_ALIGN_LEFT, false);
                    infoY += infoLineH;
                    if (showNeed) {
                        char needLine[128];
                        if (isSameMove) {
                            snprintf(needLine, sizeof(needLine), "%s", TR("ui_space_needed_na", "Space Needed: N/A"));
                        } else {
                            snprintf(needLine, sizeof(needLine), TR("ui_space_needed", "Space Needed: %s"), humanSize3(needB).c_str());
                        }
                        drawTextStyled(infoX, infoY, needLine, infoScale, needCol, 0, INTRAFONT_ALIGN_LEFT, false);
                        infoY += infoLineH;
                    }
                    char usedLine[128];
                    snprintf(usedLine, sizeof(usedLine), TR("ui_used_space", "Used Space: %s"), usedStr.c_str());
                    drawTextStyled(infoX, infoY, usedLine, infoScale, usedCol, 0, INTRAFONT_ALIGN_LEFT, false);
                }
            }
            return;
        }
        const float keyH = 22.0f;
        drawRect((int)ctrlX, (int)(ctrlY - 1.0f), (int)ctrlW, (int)(keyH + 1.0f), COLOR_BANNER);
        const unsigned keyTextCol = 0xFFBBBBBB;
        float keyIconH = 15.0f;
        float keyIconW = 0.0f;
        if (okIconTexture && okIconTexture->data && okIconTexture->height > 0) {
            keyIconW = (float)okIconTexture->width * (keyIconH / (float)okIconTexture->height);
        }
        const float keyLabelScale = 0.7f;
        const float keyBaseX = ctrlX + 5.0f;
        const float keyIconX = keyBaseX + 10.0f;
        const float keyGap = (keyIconW > 0.0f) ? 10.0f : 0.0f;
        const float keyLabelPad = 6.0f;
        const float keyY = ctrlY + 13.0f;
        if (okIconTexture && okIconTexture->data && okIconTexture->height > 0) {
            drawTextureScaled(okIconTexture, keyIconX, keyY - 10.0f, keyIconH, 0xFFFFFFFF);
        }
        float keyTextX = (keyIconW > 0.0f)
            ? (keyIconX + keyIconW + keyGap + keyLabelPad)
            : (keyBaseX + keyLabelPad);
        float keyTextBaseline = keyY + 2.0f;
        drawTextStyled(keyTextX, keyTextBaseline, TR("common_select", "Select"), keyLabelScale, keyTextCol, 0, INTRAFONT_ALIGN_LEFT, false);

        const float creditGap = 6.0f;
        const float creditY = ctrlY + keyH + creditGap - 1.0f;
        const float creditH = 39.0f;
        drawRect((int)ctrlX, (int)(creditY - 1.0f), (int)ctrlW, (int)(creditH + 1.0f), COLOR_BANNER);
        const float creditTopLineY = creditY + 14.0f;
        const float creditBottomY = creditY + creditH - 6.0f;
        std::string credit = gHomeAnimEntries.empty() ? std::string(TR("ui_no_animations", "No animations")) : currentHomeAnimCredit();
        drawTextStyled(ctrlX + ctrlW * 0.5f, creditTopLineY, TR("ui_animation_by", "Animation by:"), 0.7f, keyTextCol, 0, INTRAFONT_ALIGN_CENTER, false);
        drawTextStyled(ctrlX + ctrlW * 0.5f, creditBottomY, credit.c_str(), 0.7f, COLOR_WHITE, 0, INTRAFONT_ALIGN_CENTER, false);

        const float switchGap = 5.0f;
        const float switchY = creditY + creditH + switchGap;
        const float switchH = 42.0f;
        drawRect((int)ctrlX, (int)(switchY - 1.0f), (int)ctrlW, (int)(switchH + 1.0f), COLOR_BANNER);

        const float switchPadY = switchY + 3.0f;
        const float switchIconH = 14.0f;
        const float switchMidX = ctrlX + ctrlW * 0.5f;
        if (lIconTexture && lIconTexture->data) {
            drawTextureScaled(lIconTexture, ctrlX + 5.0f, switchPadY, switchIconH, 0xFFFFFFFF);
        }
        if (rIconTexture && rIconTexture->data) {
            drawTextureScaled(rIconTexture, ctrlX + ctrlW - switchIconH - 5.0f, switchPadY, switchIconH, 0xFFFFFFFF);
        }
        drawTextStyled(switchMidX, switchPadY + 12.0f, TR("ui_change_animation", "Change Animation"), 0.7f, keyTextCol, 0, INTRAFONT_ALIGN_CENTER, false);
        char animBuf[32];
        int animCount = (int)gHomeAnimEntries.size();
        int animIdxOne = (gHomeAnimIndex >= 0 && gHomeAnimIndex < animCount) ? (gHomeAnimIndex + 1) : 0;
        if (animCount > 0) snprintf(animBuf, sizeof(animBuf), "%d/%d", animIdxOne, animCount);
        else snprintf(animBuf, sizeof(animBuf), "0/0");
        drawTextStyled(switchMidX, switchPadY + 32.0f, animBuf, 0.7f, COLOR_WHITE, 0, INTRAFONT_ALIGN_CENTER, false);

        const float animGap = 8.0f;
        const float animH = 108.0f;
        float animY = switchY + switchH + animGap - 3.0f;
        const float footerMargin = 18.0f + 4.0f;
        float maxAnimY = SCREEN_HEIGHT - footerMargin - animH;
        if (animY > maxAnimY) animY = maxAnimY;
        const float animX = ctrlX;
        const float animW = ctrlW;
        drawRect((int)animX, (int)(animY - 1.0f), (int)animW, (int)(animH + 1.0f), COLOR_BANNER);

        advanceHomeAnimationFrame();
        Texture* animTex = getCurrentHomeAnimTexture();
        if (animTex && animTex->data && animTex->width > 0 && animTex->height > 0) {
            const float pad = 8.0f;
            const float boxW = animW - pad * 2.0f;
            const float boxH = animH - pad * 2.0f;
            float sx = boxW / (float)animTex->width;
            float sy = boxH / (float)animTex->height;
            float s = (sx < sy) ? sx : sy;
            float drawH = (float)animTex->height * s;
            float drawW = (float)animTex->width * s;
            float drawX = animX + (animW - drawW) * 0.5f;
            float drawY = animY + (animH - drawH) * 0.5f;
            drawTextureScaledTight(animTex, drawX, drawY, drawH, 0xFFFFFFFF);
        } else {
            const char* noAnim = gHomeAnimEntries.empty() ? TR("ui_no_animations", "No animations") : TR("common_loading", "Loading...");
            drawTextStyled(animX + animW * 0.5f, animY + animH * 0.5f, noAnim,
                           0.7f, COLOR_GRAY, 0, INTRAFONT_ALIGN_CENTER, false);
        }

        const int rowCount = (int)entries.size();
        const float leftAreaShift = -4.0f;  // nudge the whole device column (rows + rule) up 4px
        const float top = panelY + 4.0f + leftAreaShift;
        const float bottom = panelY + panelH - 4.0f + leftAreaShift;
        const float rowH = (rowCount > 0) ? ((bottom - top) / (float)rowCount) : 0.0f;
        const float textCenterX = panelX + (panelW * 0.5f);
        const float iconGap = 10.0f;
        const float iconYOffsetBase = -6.0f;

        float internalCenterY = 0.0f;
        float usbCenterY = 0.0f;
        bool haveInternal = false;
        bool haveUsb = false;

        for (int i = 0; i < rowCount; ++i) {
            const char* name = entries[i].d_name;

            const char* lines[2] = { nullptr, nullptr };
            int lineCount = 1;
            float scale = 0.75f;
            Texture* icon = nullptr;
            float iconH = 0.0f;

            if (!strcmp(name, "ms0:/")) {
                lines[0] = TR("ui_root_memory_stick_l1", "Memory"); lines[1] = TR("ui_root_memory_stick_l2", "Stick"); lineCount = 2;
                scale = 0.95f; icon = rootMemIcon; iconH = 40.0f;
            } else if (!strcmp(name, "ef0:/")) {
                lines[0] = TR("ui_root_system_storage_l1", "System"); lines[1] = TR("ui_root_system_storage_l2", "Storage"); lineCount = 2;
                scale = 0.95f; icon = rootInternalIcon; iconH = 40.0f;
            } else if (!strcmp(name, "__USB_MODE__")) {
                lines[0] = rootDisplayName(name);   // "USB Mode" (translated there)
                scale = 0.7f; icon = rootUsbIcon; iconH = 21.0f;
            } else if (!strcmp(name, "__GCL_TOGGLE__")) {
                lines[0] = rootDisplayName(name);   // "Game Categories:" (translated there)
                scale = 0.7f; icon = rootCategoriesIcon; iconH = 25.0f;
            } else {
                lines[0] = rootDisplayName(name);
                scale = 0.6f; icon = nullptr; iconH = 0.0f;
            }

            const bool sel = (i == selectedIndex);
            const bool disabled = (i < (int)rowFlags.size() && (rowFlags[i] & ROW_DISABLED));
            const unsigned baseCol = disabled ? COLOR_GRAY : COLOR_WHITE;
            const unsigned textCol = sel ? COLOR_BLACK : baseCol;
            const unsigned shadowCol = sel ? COLOR_WHITE : 0x40000000;
            const unsigned iconCol = disabled ? 0x66FFFFFF : 0xFFFFFFFF;

            float rowYOffset = 0.0f;
            if (!strcmp(name, "ms0:/")) rowYOffset = 4.0f;
            else if (!strcmp(name, "ef0:/")) rowYOffset = 5.0f;
            else if (!strcmp(name, "__USB_MODE__")) rowYOffset = 7.0f;
            else if (!strcmp(name, "__GCL_TOGGLE__")) rowYOffset = -9.0f;  // text + icon together
            float textYOffset = (!strcmp(name, "__GCL_TOGGLE__")) ? -2.0f : 0.0f;
            float iconYOffset = iconYOffsetBase;
            if (!strcmp(name, "ms0:/") || !strcmp(name, "ef0:/") || !strcmp(name, "__USB_MODE__")) {
                iconYOffset += 5.0f;
            }
            const float centerY = top + rowH * (i + 0.5f) + rowYOffset;
            const float lineH = 16.0f * scale;
            const float blockH = lineH * (float)lineCount;
            const float firstBaseline = centerY - (blockH * 0.5f) + (lineH * 0.75f);

            if (!strcmp(name, "ef0:/")) { internalCenterY = centerY; haveInternal = true; }
            if (!strcmp(name, "__USB_MODE__")) { usbCenterY = centerY; haveUsb = true; }

            float maxW = 0.0f;
            for (int l = 0; l < lineCount; ++l) {
                float w = measureTextWidth(scale, lines[l]);
                if (w > maxW) maxW = w;
            }
            const float textLeftX = textCenterX - (maxW * 0.5f);

            if (icon && iconH > 0.0f && icon->height > 0) {
                float iconW = (float)icon->width * (iconH / (float)icon->height);
                float iconX = textLeftX - iconGap - iconW;
                if (!strcmp(name, "ms0:/")) iconX -= 6.0f;
                float iconY = centerY - (iconH * 0.5f) + iconYOffset;
                drawTextureScaled(icon, iconX, iconY, iconH, iconCol);
            }

            const float lineGap = (!strcmp(name, "ms0:/") || !strcmp(name, "ef0:/")) ? 2.0f : 0.0f;
            for (int l = 0; l < lineCount; ++l) {
                drawTextStyled(textCenterX, firstBaseline + (lineH * l) + (lineGap * l) + textYOffset, lines[l],
                               scale, textCol, shadowCol, INTRAFONT_ALIGN_CENTER, true);
            }

            if (!strcmp(name, "__GCL_TOGGLE__")) {
                const GclDisplayMode gclMode = gclDisplayMode();
                Texture* stateIcon = (gclMode == GclDisplay_Ark) ? rootArk4Icon :
                                     (gclMode == GclDisplay_Pro) ? rootProMeIcon : rootOffBulbIcon;
                const bool isOff = (!gclArkOn && !gclProOn);
                const float stateH = 23.0f;  // matches the _23h CFW state-icon art
                const float gap = 3.0f;
                const float stateYOffset = 2.0f;  // nudge image back down 2px after the -4px column shift
                const float stateCenterY = firstBaseline + (lineH * lineCount) + gap + (stateH * 0.5f) + stateYOffset;

                float stateIconW = 0.0f;
                if (stateIcon && stateIcon->height > 0) {
                    stateIconW = (float)stateIcon->width * (stateH / (float)stateIcon->height);
                }

                if (isOff) {
                    const char* stateText = TR("ui_gcl_turned_off", "Turned off");
                    const float stateScale = 0.6f;
                    const float stateLineH = 16.0f * stateScale;
                    const float stateBaseline = stateCenterY - (stateLineH * 0.5f) + (stateLineH * 0.75f) - 5.0f;
                    const unsigned stateCol = disabled ? COLOR_GRAY : COLOR_WHITE;

                    const float stateTextW = measureTextWidth(stateScale, stateText);
                    const float groupW = stateIconW + iconGap + stateTextW;
                    const float groupLeftX = textCenterX - (groupW * 0.5f);

                    if (stateIcon && stateH > 0.0f) {
                        drawTextureScaled(stateIcon, groupLeftX,
                                          stateCenterY - (stateH * 0.5f) + iconYOffset,
                                          stateH, iconCol);
                    }
                    drawTextStyled(groupLeftX + stateIconW + iconGap - 2.0f, stateBaseline + 1.0f, stateText,
                                   stateScale, stateCol, 0, INTRAFONT_ALIGN_LEFT, false);
                } else if (stateIcon && stateH > 0.0f) {
                    drawTextureScaled(stateIcon, textCenterX - (stateIconW * 0.5f),
                                      stateCenterY - (stateH * 0.5f) + iconYOffset,
                                      stateH, iconCol);
                }
            }
        }

        if (haveInternal && haveUsb) {
            const int lineY = (int)((internalCenterY + usbCenterY) * 0.5f);
            const int lineX = (int)(panelX + 24.0f);
            const int lineW = (int)(panelW - 24.0f);
            drawHFadeLine(lineX, lineY + 4, lineW - 30, 1, 0xA0, 20, 0x00C0C0C0);
        }
    }

    void drawCategoryMenu() {
        if (entries.empty()) return;

        const float panelX = 5.0f;
        const float panelY = 22.0f;
        const float panelW = 280.0f;
        const float panelH = 226.0f;
        drawRect((int)panelX, (int)(panelY - 1.0f), (int)panelW, (int)(panelH + 1.0f), COLOR_BANNER);

        const float ctrlX = 290.0f;
        const float ctrlY = 22.0f;
        const float ctrlW = 185.0f;
        const bool opCategoryMode =
            (actionMode != AM_None && (opPhase == OP_SelectCategory || opPhase == OP_Confirm));
        const float ctrlHFull = 94.0f;
        const float ctrlH = opCategoryMode ? 39.0f : (catSortMode ? (ctrlHFull - 17.0f - 19.0f) : (ctrlHFull - 19.0f));
        drawRect((int)ctrlX, (int)(ctrlY - 1.0f), (int)ctrlW, (int)(ctrlH + 1.0f), COLOR_BANNER);

        if (!opCategoryMode) {
            // Mode switcher block (L/R)
            const float modeY = ctrlY + ctrlHFull + 5.0f;
            const float modeH = 42.0f;
            drawRect((int)ctrlX, (int)(modeY - 1.0f), (int)ctrlW, (int)(modeH + 1.0f), COLOR_BANNER);

            // Mode switcher labels (L top-left, R top-right)
            const float modePadY = modeY + 3.0f;
            const float modeScale = 0.7f;
            const float modeIconH = 14.0f;
            unsigned stdCol  = catSortMode ? COLOR_GRAY : COLOR_WHITE;
            unsigned sortCol = catSortMode ? COLOR_WHITE : COLOR_GRAY;
            unsigned lIconCol = catSortMode ? 0xFFFFFFFF : 0x66FFFFFF; // dim L in Standard
            unsigned rIconCol = catSortMode ? 0x66FFFFFF : 0xFFFFFFFF; // dim R in Sort
            if (!gclCfg.catsort) {
                lIconCol = 0x66FFFFFF;
                rIconCol = 0x66FFFFFF;
            }
            const float lX = ctrlX + 5.0f;
            if (lIconTexture && lIconTexture->data) {
                drawTextureScaled(lIconTexture, lX, modePadY, modeIconH, lIconCol);
            }
            const float rX = ctrlX + ctrlW - modeIconH - 5.0f;
            if (rIconTexture && rIconTexture->data) {
                drawTextureScaled(rIconTexture, rX, modePadY, modeIconH, rIconCol);
            }
            drawTextStyled(ctrlX + ctrlW * 0.5f, modePadY + 12.0f, TR("ui_change_mode", "Change Mode"), modeScale, 0xFFBBBBBB, 0, INTRAFONT_ALIGN_CENTER, false);
            drawTextStyled(ctrlX + ctrlW * 0.5f, modePadY + 32.0f, catSortMode ? TR("ui_mode_sort", "Sort") : TR("ui_mode_standard", "Standard"),
                           modeScale, catSortMode ? sortCol : stdCol, 0, INTRAFONT_ALIGN_CENTER, false);
        }

        const unsigned keyTextCol = 0xFFBBBBBB;
        const unsigned saveTextCol = 0xFF17D0FD;
        const unsigned pickedGlowCol = 0xFF8CE8FE;

        // Controls box. One label size for every mode of this panel, so it
        // does not jump when switching between Standard and Sort.
        const float hintKeyX = ctrlX + 5.0f;
        const float hintScale = hintGroupScale(0.7f, ctrlX + ctrlW - 4.0f, {
            { TR("common_select", "Select"),                    hintLabelX(hintKeyX, okIconTexture, 15.0f, true) },
            { TR("common_rename", "Rename"),                    hintLabelX(hintKeyX, selectIconTexture, 18.0f, false) },
            { TR("ui_key_category_ops", "Category Ops."),       hintLabelX(hintKeyX, triangleIconTexture, 15.0f, true) },
            { TR("common_back", "Back"),                        hintLabelX(hintKeyX, circleIconTexture, 15.0f, true) },
            { TR("ty_pick_up_drop", "Pick Up/Drop"),            hintLabelX(hintKeyX, okIconTexture, 15.0f, true) },
            { TR("ui_key_save_list_order", "Save List Order"),  hintLabelX(hintKeyX, startIconTexture, 18.0f, false) },
        });
        auto drawKeyRowLeft = [&](float baseX, float& y, Texture* icon, const char* label,
                                  bool bumpRight, unsigned textCol, float rowStep){
            float iconH = 15.0f;
            if (!opCategoryMode && (icon == startIconTexture || icon == selectIconTexture)) iconH = 18.0f;
            float iconW = 0.0f;
            if (icon && icon->data && icon->height > 0) {
                iconW = (float)icon->width * (iconH / (float)icon->height);
            }
            const float gap = (iconW > 0.0f) ? (6.0f + (bumpRight ? 4.0f : 0.0f)) : 0.0f;
            float x = baseX + (bumpRight ? 6.0f : 0.0f);
            if (bumpRight) x += 4.0f;
            if (icon && icon->data && icon->height > 0) {
                drawTextureScaled(icon, x, y - 10.0f, iconH, 0xFFFFFFFF);
                x += iconW + gap;
            }
            const float labelPad = bumpRight ? 6.0f : 0.0f;
            { KfeTextScaleBypass b; drawTextStyled(x + labelPad, y + 2.0f, label, 0.7f * hintScale, textCol, 0, INTRAFONT_ALIGN_LEFT, false); }
            y += rowStep;
        };

        float keyY = ctrlY + 13.0f;
        const float keyX = ctrlX + 5.0f;
        if (opCategoryMode) {
            drawKeyRowLeft(keyX, keyY, okIconTexture, TR("common_select", "Select"), true, keyTextCol, 17.0f);
            drawKeyRowLeft(keyX, keyY, circleIconTexture, TR("common_back", "Back"), true, keyTextCol, 17.0f);
        } else if (!catSortMode) {
            drawKeyRowLeft(keyX, keyY, okIconTexture, TR("common_select", "Select"), true, keyTextCol, 18.0f);
            drawKeyRowLeft(keyX, keyY, selectIconTexture, TR("common_rename", "Rename"), false, keyTextCol, 18.0f);
            drawKeyRowLeft(keyX, keyY, triangleIconTexture, TR("ui_key_category_ops", "Category Ops."), true, keyTextCol, 18.0f);
            drawKeyRowLeft(keyX, keyY, circleIconTexture, TR("common_back", "Back"), true, keyTextCol, 18.0f);
        } else {
            drawKeyRowLeft(keyX, keyY, okIconTexture, TR("ty_pick_up_drop", "Pick Up/Drop"), true, keyTextCol, 18.0f);
            drawKeyRowLeft(keyX, keyY, startIconTexture, TR("ui_key_save_list_order", "Save List Order"), false, saveTextCol, 18.0f);
            drawKeyRowLeft(keyX, keyY, circleIconTexture, TR("common_back", "Back"), true, keyTextCol, 18.0f);
        }

        // Categories list
        const int rowCount = (int)entries.size();
        const float top = panelY + 4.0f + CAT_LIST_OFFSET_Y;
        const float rowH = CAT_ROW_H;
        const int visibleRows = categoryVisibleRows();
        int maxScroll = rowCount - visibleRows;
        if (maxScroll < 0) maxScroll = 0;
        if (scrollOffset > maxScroll) scrollOffset = maxScroll;
        if (scrollOffset < 0) scrollOffset = 0;
        const float iconGap = 10.0f;
        const float scrollTrackX = panelX + panelW - 6.0f;
        const float countRightX = scrollTrackX - 9.0f;
        const float countColLeftX = scrollTrackX - 50.0f;
        const float countCenterX = (countColLeftX + countRightX) * 0.5f;

        const bool hasSettingsRow = (rowCount > 0 && !strcasecmp(entries[0].d_name, kCatSettingsLabel));
        const bool inOpCategorySelect =
            (actionMode != AM_None && (opPhase == OP_SelectCategory || opPhase == OP_Confirm));
        const bool opHeader = (!hasSettingsRow && inOpCategorySelect);
        const bool headerShown = (hasSettingsRow || opHeader);
        const float listTop = headerShown ? (top + rowH + CAT_SETTINGS_GAP) : top;
        const int listCount = hasSettingsRow ? (rowCount - 1) : rowCount;
        const int listScrollOffset = hasSettingsRow ? std::max(0, scrollOffset - 1) : scrollOffset;
        const int listMaxScroll = (listCount > visibleRows) ? (listCount - visibleRows) : 0;
        const int startRow = hasSettingsRow ? std::max(1, scrollOffset) : scrollOffset;
        const int endRow = std::min(rowCount, startRow + visibleRows);
        const unsigned long long nowUs = (unsigned long long)sceKernelGetSystemTimeWide();
        if (catScrollIndex != selectedIndex) {
            catScrollIndex = selectedIndex;
            catScrollStartUs = nowUs;
        }
        auto clipTextToWidth = [&](const std::string& s, float maxW, float offsetPx, float scale)->std::string {
            if (s.empty() || maxW <= 0.0f) return std::string();
            float skip = (offsetPx > 0.0f) ? offsetPx : 0.0f;
            float used = 0.0f;
            std::string out;
            out.reserve(s.size());
            size_t ci = 0;
            while (ci < s.size()) {
                unsigned char lead = (unsigned char)s[ci];
                size_t charLen = (lead < 0x80) ? 1 : ((lead & 0xE0) == 0xC0) ? 2 : ((lead & 0xF0) == 0xE0) ? 3 : ((lead & 0xF8) == 0xF0) ? 4 : 1;
                if (ci + charLen > s.size()) break;
                std::string ch = s.substr(ci, charLen);
                float cw = measureTextWidth(scale, ch.c_str());
                if (skip > 0.0f) {
                    if (skip >= cw) { skip -= cw; ci += charLen; continue; }
                    skip = 0.0f;
                    ci += charLen;
                    continue;
                }
                if (used + cw > maxW) break;
                out += ch;
                used += cw;
                ci += charLen;
            }
            return out;
        };

        // "Apps" column header: its own (short) translation, shrunk if still
        // wider than the shaded count column behind it.
        const char* appsColLabel = TR("ui_apps_column", "Apps");
        float appsColScale = 0.6f;
        {
            const float maxW = 38.0f;
            const float w = measureTextWidth(0.6f, appsColLabel);
            if (w > maxW) appsColScale = 0.6f * maxW / w;
        }
        auto drawRow = [&](int i, float centerY, bool showCount, bool showAppsLabel) {
            const char* name = entries[i].d_name;
            const bool sel = (i == selectedIndex);
            const bool isUncategorizedRow = (strcasecmp(name, "Uncategorized") == 0);
            const bool isUncategorizedDisabled =
                (isUncategorizedRow && !inOpCategorySelect &&
                 !isUncategorizedEnabledForDevice(currentDevice));
            const bool disabled = (inOpCategorySelect &&
                                   opDisabledCategories.find(name) != opDisabledCategories.end())
                                   || isUncategorizedDisabled;

            const bool locked = isCategoryRowLocked(i);
            const bool isPicked = (catSortMode && catPickActive && i == catPickIndex && !locked);

            int appCount = -1;
            if (showCount || (!inOpCategorySelect && !isUncategorizedRow)) {
                if (isUncategorizedRow) {
                    appCount = (int)uncategorized.size();
                } else {
                    auto it = categories.find(name);
                    if (it != categories.end()) appCount = (int)it->second.size();
                    else {
                        for (const auto &kv : categories) {
                            if (!strcasecmp(kv.first.c_str(), name)) { appCount = (int)kv.second.size(); break; }
                        }
                    }
                }
            }

            const bool emptyFade = (!inOpCategorySelect && !isUncategorizedRow && appCount == 0);
            const bool dimmed = (disabled || emptyFade);

            unsigned baseCol = dimmed ? COLOR_GRAY : COLOR_WHITE;
            unsigned textCol = sel ? COLOR_BLACK : baseCol;
            unsigned shadowCol = sel ? COLOR_WHITE : 0x40000000;
            if (isPicked) shadowCol = pickedGlowCol;

            const float scale = 0.5f;
            const float lineH = 16.0f * scale;
            const float baseline = centerY + (lineH * 0.25f) - 2.0f;

            const float textLeftX = panelX + 32.0f; // left aligned
            const float textRightX = countColLeftX; // leave room for count column
            const float textAvailW = textRightX - textLeftX;

            // Icon
            const float iconHCat = 15.0f;
            const bool isSettingsRow = (strcasecmp(name, kCatSettingsLabel) == 0);
            if (isSettingsRow) {
                if (catSettingsIcon && catSettingsIcon->data && catSettingsIcon->height > 0) {
                    float iconW = (float)catSettingsIcon->width * (iconHCat / (float)catSettingsIcon->height);
                    float iconX = textLeftX - iconGap - iconW + 3.0f;
                    float iconY = centerY - (iconHCat * 0.5f) - 4.0f;
                    drawTextureScaled(catSettingsIcon, iconX, iconY, iconHCat, 0xFFFFFFFF);
                }
            } else {
            const bool gclOn = (gclArkOn || gclProOn);
            const bool isUncRow = (strcasecmp(name, "Uncategorized") == 0);
            const bool isFiltered = gclOn && (!isUncRow && isFilteredBaseName(stripCategoryPrefixes(name)));
            Texture* folderIcon = (isFiltered && catFolderIconGray) ? catFolderIconGray : catFolderIcon;
                if (folderIcon && folderIcon->data && folderIcon->height > 0) {
                    float iconW = (float)folderIcon->width * (iconHCat / (float)folderIcon->height);
                    float iconX = textLeftX - iconGap - iconW + 5.0f;
                    float iconY = centerY - (iconHCat * 0.5f) - 4.0f;
                    unsigned iconCol = dimmed ? 0x66FFFFFF : 0xFFFFFFFF;
                    if (isFiltered) iconCol = (iconCol & 0x00FFFFFF) | 0xB3000000; // 70% opacity
                    drawTextureScaled(folderIcon, iconX, iconY, iconHCat, iconCol);
                    // Overlay C
                    const float cX = (float)(int)(iconX + (iconW * 0.25f) - 4.0f + 0.5f);
                    const float cY = (float)(int)(iconY + 13.0f + 0.5f);
                    drawTextStyled(cX, cY, "C",
                                   0.5f, dimmed ? COLOR_GRAY : COLOR_BLACK, 0, INTRAFONT_ALIGN_LEFT, false);
                }
            }

            // The settings and "Uncategorized" rows keep their English names in
            // entries[] (other code matches on them); only the drawn text is translated.
            const char* shownName = name;
            if (isSettingsRow) shownName = TR("ty_game_categories_settings", "Game Categories Settings");
            else if (isUncategorizedRow) shownName = TR("ui_uncategorized", "Uncategorized");

            float textOffsetX = 0.0f;
            float textOverflow = 0.0f;
            if (textAvailW > 0.0f) {
                const float textW = measureTextWidth(scale, shownName);
                textOverflow = textW - textAvailW;
            }
            if (sel && textOverflow > 2.0f) {
                const float speed = 120.0f; // px/sec
                const double elapsed = (double)(nowUs - catScrollStartUs) / 1000000.0;
                textOffsetX = (float)(elapsed * speed);
                if (textOffsetX > textOverflow) textOffsetX = textOverflow;
            }

            std::string drawLabel = shownName;
            if (textAvailW > 0.0f) {
                const float clipOffset = (textOffsetX > 0.0f) ? textOffsetX : 0.0f;
                drawLabel = clipTextToWidth(drawLabel, textAvailW, clipOffset, scale);
            }

            drawTextStyled(textLeftX, baseline, drawLabel.c_str(),
                           scale, textCol, shadowCol, INTRAFONT_ALIGN_LEFT, false);

            if (showAppsLabel) {
                intraFontSetStyle(font, appsColScale, COLOR_GRAY, 0, 0.0f, INTRAFONT_ALIGN_CENTER);
                intraFontPrint(font, countCenterX, baseline + 1.0f, appsColLabel);
            }

            if (showCount) {
                if (appCount < 0) appCount = 0;
                char cnt[16];
                snprintf(cnt, sizeof(cnt), "%d", appCount);
                intraFontSetStyle(font, scale, COLOR_GRAY, 0, 0.0f, INTRAFONT_ALIGN_CENTER);
                intraFontPrint(font, countCenterX + 1.0f, baseline + 1.0f, cnt);
            }
        };

        auto drawAppsHeader = [&](float centerY, const char* label) {
            const float appsScale = 0.6f;
            const float lineH = 16.0f * appsScale;
            const float baseline = centerY + (lineH * 0.25f) - 2.0f;
            if (label && label[0] != '\0') {
                const float textLeftX = panelX + 32.0f;
                drawTextStyled(textLeftX, baseline, label, appsScale, COLOR_WHITE, 0x40000000,
                               INTRAFONT_ALIGN_LEFT, false);
            }
            intraFontSetStyle(font, appsColScale, COLOR_GRAY, 0, 0.0f, INTRAFONT_ALIGN_CENTER);
            intraFontPrint(font, countCenterX, baseline + 1.0f, appsColLabel);
        };

        if (hasSettingsRow) {
            const float centerY = top + rowH * 0.5f;
            drawRow(0, centerY, false, true);
            const int lineY = (int)(top + rowH + 0.0f);
            const int lineX = (int)(panelX + 13.0f);
            const int lineW = (int)(panelW - 70.0f);
            if (lineW > 0) {
                drawHFadeLine(lineX, lineY, lineW, 1, 0xA0, 20, 0x00C0C0C0);
            }
            const int solidW = 29;
            const int solidX = (int)(countCenterX - (solidW * 0.5f));
            drawRect(solidX, lineY, solidW, 1, COLOR_GRAY);
        } else if (opHeader) {
            const float centerY = top + rowH * 0.5f;
            drawAppsHeader(centerY, TR("ui_select_dest_category", "Select Destination Category"));
            const int lineY = (int)(top + rowH + 0.0f);
            const int lineX = (int)(panelX + 13.0f);
            const int lineW = (int)(panelW - 70.0f);
            if (lineW > 0) {
                drawHFadeLine(lineX, lineY, lineW, 1, 0xA0, 20, 0x00C0C0C0);
            }
            const int solidW = 29;
            const int solidX = (int)(countCenterX - (solidW * 0.5f));
            drawRect(solidX, lineY, solidW, 1, COLOR_GRAY);
        }

        for (int i = startRow; i < endRow; ++i) {
            const int rowIndex = i - startRow;
            const float centerY = listTop + rowH * (rowIndex + 0.5f);
            drawRow(i, centerY, true, false);
        }

        if (listCount > visibleRows) {
            const float trackX = scrollTrackX;
            const float trackY = listTop;
            const float trackH = rowH * visibleRows;
            drawRect((int)trackX, (int)trackY, 2, (int)trackH, 0x40000000);
            float thumbH = trackH * ((float)visibleRows / (float)listCount);
            if (thumbH < 6.0f) thumbH = 6.0f;
            const float t = (listMaxScroll > 0) ? ((float)listScrollOffset / (float)listMaxScroll) : 0.0f;
            const float thumbY = trackY + t * (trackH - thumbH);
            drawRect((int)trackX, (int)thumbY, 2, (int)thumbH, 0xFFBBBBBB);
        }
    }

    void drawGclSettingsMenu() {
        if (entries.empty()) return;

        const float panelX = 5.0f;
        const float panelY = 22.0f;
        const float panelW = 280.0f;
        const float panelH = 226.0f;
        drawRect((int)panelX, (int)(panelY - 1.0f), (int)panelW, (int)(panelH + 1.0f), COLOR_BANNER);

        const float ctrlX = 290.0f;
        const float ctrlY = 22.0f;
        const float ctrlW = 185.0f;
        const float ctrlH = 40.0f;
        drawRect((int)ctrlX, (int)(ctrlY - 1.0f), (int)ctrlW, (int)(ctrlH + 1.0f), COLOR_BANNER);

        const unsigned keyTextCol = 0xFFBBBBBB;
        const float hintScale = hintGroupScale(0.7f, ctrlX + ctrlW - 4.0f, {
            { TR("common_select", "Select"), hintLabelX(ctrlX + 5.0f, okIconTexture, 15.0f, true) },
            { TR("common_back", "Back"),     hintLabelX(ctrlX + 5.0f, circleIconTexture, 15.0f, true) },
        });
        auto drawKeyRowLeft = [&](float baseX, float& y, Texture* icon, const char* label,
                                  bool bumpRight, unsigned textCol){
            float iconH = 15.0f;
            if (icon == startIconTexture || icon == selectIconTexture) iconH = 18.0f;
            float iconW = 0.0f;
            if (icon && icon->data && icon->height > 0) {
                iconW = (float)icon->width * (iconH / (float)icon->height);
            }
            const float gap = (iconW > 0.0f) ? (6.0f + (bumpRight ? 4.0f : 0.0f)) : 0.0f;
            float x = baseX + (bumpRight ? 6.0f : 0.0f);
            if (bumpRight) x += 4.0f;
            if (icon && icon->data && icon->height > 0) {
                drawTextureScaled(icon, x, y - 10.0f, iconH, 0xFFFFFFFF);
                x += iconW + gap;
            }
            const float labelPad = bumpRight ? 6.0f : 0.0f;
            { KfeTextScaleBypass b; drawTextStyled(x + labelPad, y + 2.0f, label, 0.7f * hintScale, textCol, 0, INTRAFONT_ALIGN_LEFT, false); }
            y += 18.0f;
        };

        float keyY = ctrlY + 13.0f;
        const float keyX = ctrlX + 5.0f;
        drawKeyRowLeft(keyX, keyY, okIconTexture, TR("common_select", "Select"), true, keyTextCol);
        drawKeyRowLeft(keyX, keyY, circleIconTexture, TR("common_back", "Back"), true, keyTextCol);

        const int rowCount = (int)entries.size();
        const float top = panelY + 4.0f + CAT_LIST_OFFSET_Y;
        const float rowH = CAT_ROW_H + 3.0f;
        const float iconGap = 10.0f;
        const float textLeftX = panelX + 32.0f;
        const int topCount = std::min(gclTopRowCount, rowCount);
        const int lineY = (int)(top + rowH * (float)topCount - 2.0f);
        const int lineX = (int)(panelX + 13.0f);
        const int lineW = (int)(panelW - 25.0f);
        const float scrollTrackX = panelX + panelW - 6.0f;
        const float listTop = (topCount > 0) ? (float)lineY + 7.0f : top;
        const int rowStart = topCount;
        const int listCount = rowCount - rowStart;
        const int visibleRows = listCount;
        const int maxScroll = 0;
        scrollOffset = 0;
        const int startRow = rowStart;
        const int endRow = rowCount;

        const unsigned long long nowUs = (unsigned long long)sceKernelGetSystemTimeWide();
        if (gclSettingsScrollIndex != selectedIndex) {
            gclSettingsScrollIndex = selectedIndex;
            gclSettingsScrollStartUs = nowUs;
        }
        // Visible slice of s that fits maxW after skipping offsetPx (whole UTF-8 chars).
        auto clipTextToWidth = [&](const std::string& s, float maxW, float offsetPx, float scale)->std::string {
            if (s.empty() || maxW <= 0.0f) return std::string();
            float skip = (offsetPx > 0.0f) ? offsetPx : 0.0f;
            float used = 0.0f;
            std::string out;
            out.reserve(s.size());
            size_t ci = 0;
            while (ci < s.size()) {
                unsigned char lead = (unsigned char)s[ci];
                size_t charLen = (lead < 0x80) ? 1 : ((lead & 0xE0) == 0xC0) ? 2 : ((lead & 0xF0) == 0xE0) ? 3 : ((lead & 0xF8) == 0xF0) ? 4 : 1;
                if (ci + charLen > s.size()) break;
                std::string ch = s.substr(ci, charLen);
                float cw = measureTextWidth(scale, ch.c_str());
                if (skip > 0.0f) {
                    if (skip >= cw) { skip -= cw; ci += charLen; continue; }
                    skip = 0.0f;
                    ci += charLen;
                    continue;
                }
                if (used + cw > maxW) break;
                out += ch;
                used += cw;
                ci += charLen;
            }
            return out;
        };
        // Text may not run past the panel's right edge (leave room for the scrollbar).
        const float textRightX = panelX + panelW - 10.0f;

        auto drawStandardRow = [&](int i, float centerY) {
            const char* name = entries[i].d_name;
            const bool sel = (i == selectedIndex);
            const bool disabled = (i < (int)rowFlags.size() && (rowFlags[i] & ROW_DISABLED));
            unsigned shadowCol = sel ? COLOR_WHITE : 0x40000000;
            const unsigned labelCol = sel ? COLOR_BLACK : (disabled ? COLOR_GRAY : keyTextCol);
            const float scale = 0.57f;
            const float lineH = 16.0f * scale;
            const float baseline = centerY + (lineH * 0.25f) - 2.0f;
            const float iconH = 15.0f;

            // Row kinds, not row text: the text is translated.
            const int kind = gclRowKindAt(i);
            const bool isBlacklistRow = (kind == GCL_ROW_Blacklist);
            Texture* icon = catSettingsIcon;
            if (isBlacklistRow && blacklistIcon) icon = blacklistIcon;
            if (kind == GCL_ROW_Compact && compactIcon) icon = compactIcon;
            if (icon && icon->data && icon->height > 0) {
                float iconW = (float)icon->width * (iconH / (float)icon->height);
                float iconX = textLeftX - iconGap - iconW + 3.0f;
                if (isBlacklistRow) iconX -= 2.0f;
                float iconY = centerY - (iconH * 0.5f) - 4.0f;
                drawTextureScaled(icon, iconX, iconY, iconH, disabled ? 0x66FFFFFF : 0xFFFFFFFF);
            }

            // "Label: value" -- the label is drawn in the row colour, the value in
            // white. Accept a full-width colon too (CJK translations).
            const char* colon = strchr(name, ':');
            size_t colonLen = 1;
            if (!colon) {
                colon = strstr(name, "\xEF\xBC\x9A");  // U+FF1A
                colonLen = 3;
            }
            if (colon) {
                std::string left(name, (size_t)(colon - name) + colonLen);
                std::string right(colon + colonLen);
                const unsigned valueCol = disabled ? COLOR_GRAY : COLOR_WHITE;
                drawTextStyled(textLeftX, baseline, left.c_str(),
                               scale, labelCol, shadowCol, INTRAFONT_ALIGN_LEFT, true);
                const float leftW = measureTextWidth(scale, left.c_str());
                const float valueX = textLeftX + leftW;
                const float availW = textRightX - valueX;
                std::string drawValue = right;
                if (availW > 0.0f) {
                    // Too long (usually a translation): marquee the white value
                    // on the selected row like game titles, clip it otherwise.
                    const float overflow = measureTextWidth(scale, right.c_str()) - availW;
                    if (overflow > 2.0f) {
                        float offsetX = 0.0f;
                        if (sel) {
                            const float speed = 120.0f; // px/sec, same as the lists
                            const double elapsed = (double)(nowUs - gclSettingsScrollStartUs) / 1000000.0;
                            offsetX = (float)(elapsed * speed);
                            if (offsetX > overflow) offsetX = overflow;
                        }
                        drawValue = clipTextToWidth(right, availW, offsetX, scale);
                    }
                } else {
                    drawValue.clear();
                }
                drawTextStyled(valueX, baseline, drawValue.c_str(),
                               scale, valueCol, 0, INTRAFONT_ALIGN_LEFT, false);
            } else {
                drawTextStyled(textLeftX, baseline, name, scale, labelCol, shadowCol, INTRAFONT_ALIGN_LEFT, false);
            }
        };

        for (int i = 0; i < topCount; ++i) drawStandardRow(i, top + rowH * ((float)i + 0.5f));

        if (topCount > 0 && lineW > 0) {
            drawHFadeLine(lineX, lineY, lineW, 1, 0xA0, 20, 0x00C0C0C0);
        }

        for (int i = startRow; i < endRow; ++i) {
            const int rowIndex = i - rowStart;
            const float centerY = listTop + rowH * (rowIndex + 0.5f);
            drawStandardRow(i, centerY);
        }

        if (listCount > visibleRows) {
            const float trackX = scrollTrackX;
            const float trackY = listTop;
            const float trackH = rowH * visibleRows;
            drawRect((int)trackX, (int)trackY, 2, (int)trackH, 0x40000000);
            float thumbH = trackH * ((float)visibleRows / (float)listCount);
            if (thumbH < 6.0f) thumbH = 6.0f;
            const float t = (maxScroll > 0) ? ((float)scrollOffset / (float)maxScroll) : 0.0f;
            const float thumbY = trackY + t * (trackH - thumbH);
            drawRect((int)trackX, (int)thumbY, 2, (int)thumbH, 0xFFBBBBBB);
        }
    }

    void drawGameListMenu() {
        const float panelX = 5.0f;
        const float panelY = 22.0f;
        const float panelW = 280.0f;
        const float panelH = 226.0f;
        drawRect((int)panelX, (int)(panelY - 1.0f), (int)panelW, (int)(panelH + 1.0f), COLOR_BANNER);

        const float ctrlX = 290.0f;
        const float ctrlY = 22.0f;
        const float ctrlW = 185.0f;
        const float ctrlH = 94.0f + 5.0f + 42.0f; // match Categories controls + L/R block height
        drawRect((int)ctrlX, (int)(ctrlY - 1.0f), (int)ctrlW, (int)(ctrlH + 1.0f), COLOR_BANNER);

        const unsigned keyTextCol = 0xFFBBBBBB;
        const unsigned saveTextCol = 0xFF17D0FD;
        const unsigned pickedGlowCol = 0xFF8CE8FE;
        // One label size for the whole panel (both L-toggle wordings included,
        // so it does not change when L is pressed).
        const float hintKeyX = ctrlX + 5.0f;
        float markLabelX = hintKeyX;
        if (squareIconTexture && squareIconTexture->data && squareIconTexture->height > 0)
            markLabelX += (float)squareIconTexture->width * (15.0f / (float)squareIconTexture->height) + 3.0f;
        markLabelX += measureTextWidth(0.6f, "+") + 3.0f;
        if (updownIconTexture && updownIconTexture->data && updownIconTexture->height > 0)
            markLabelX += (float)updownIconTexture->width * (15.0f / (float)updownIconTexture->height) + 6.0f;
        const float hintScale = hintGroupScale(0.7f, ctrlX + ctrlW - 4.0f, {
            { TR("ty_pick_up_drop", "Pick Up/Drop"),               hintLabelX(hintKeyX, okIconTexture, 15.0f, true) },
            { TR("ui_key_toggle_filenames", "Toggle Filenames"),   hintLabelX(hintKeyX, lIconTexture, 15.0f, true) },
            { TR("ui_key_toggle_app_titles", "Toggle App Titles"), hintLabelX(hintKeyX, lIconTexture, 15.0f, true) },
            { TR("ui_key_alphabetize", "Alphabetize"),             hintLabelX(hintKeyX, rIconTexture, 15.0f, true) },
            { TR("ui_key_save_list_order", "Save List Order"),     hintLabelX(hintKeyX, startIconTexture, 18.0f, false) },
            { TR("common_rename", "Rename"),                       hintLabelX(hintKeyX, selectIconTexture, 18.0f, false) },
            { TR("ui_key_mark_for_app_ops", "Mark for App Ops."),  markLabelX },
            { TR("ui_key_app_operations", "App Operations"),       hintLabelX(hintKeyX, triangleIconTexture, 15.0f, true) },
            { TR("common_back", "Back"),                           hintLabelX(hintKeyX, circleIconTexture, 15.0f, true) },
        });
        auto drawKeyRowLeft = [&](float baseX, float& y, Texture* icon, const char* label,
                                  bool bumpRight, unsigned textCol){
            float iconH = 15.0f;
            if (icon == startIconTexture || icon == selectIconTexture) iconH = 18.0f;
            float iconW = 0.0f;
            if (icon && icon->data && icon->height > 0) {
                iconW = (float)icon->width * (iconH / (float)icon->height);
            }
            const float gap = (iconW > 0.0f) ? (6.0f + (bumpRight ? 4.0f : 0.0f)) : 0.0f;
            float x = baseX + (bumpRight ? 6.0f : 0.0f);
            if (bumpRight) x += 4.0f;
            if (icon && icon->data && icon->height > 0) {
                drawTextureScaled(icon, x, y - 10.0f, iconH, 0xFFFFFFFF);
                x += iconW + gap;
            }
            const float labelPad = bumpRight ? 6.0f : 0.0f;
            { KfeTextScaleBypass b; drawTextStyled(x + labelPad, y + 2.0f, label, 0.7f * hintScale, textCol, 0, INTRAFONT_ALIGN_LEFT, false); }
            y += 17.0f;
        };
        auto drawKeyRowSquarePlusUpDown = [&](float baseX, float& y, const char* label, unsigned textCol){
            float x = baseX; // align with start/select
            const float iconH = 15.0f;
            const float iconGap = 6.0f;
            const float plusGap = 3.0f;
            auto drawIcon = [&](Texture* icon){
                if (!icon || !icon->data || icon->height <= 0) return 0.0f;
                const float w = (float)icon->width * (iconH / (float)icon->height);
                drawTextureScaled(icon, x, y - 10.0f, iconH, 0xFFFFFFFF);
                x += w;
                return w;
            };
            if (drawIcon(squareIconTexture) > 0.0f) x += plusGap;
            const float plusScale = 0.6f;
            drawTextStyled(x, y + 1.0f, "+", plusScale, 0xFFFFFFFF, 0, INTRAFONT_ALIGN_LEFT, false);
            x += measureTextWidth(plusScale, "+") + plusGap;
            if (drawIcon(updownIconTexture) > 0.0f) x += iconGap;
            { KfeTextScaleBypass b; drawTextStyled(x, y + 2.0f, label, 0.7f * hintScale, textCol, 0, INTRAFONT_ALIGN_LEFT, false); }
            y += 17.0f;
        };

        float keyY = ctrlY + 13.0f;
        const float keyX = ctrlX + 5.0f;
        drawKeyRowLeft(keyX, keyY, okIconTexture, TR("ty_pick_up_drop", "Pick Up/Drop"), true, keyTextCol);
        const char* toggleLabel = showTitles ? TR("ui_key_toggle_filenames", "Toggle Filenames")
                                             : TR("ui_key_toggle_app_titles", "Toggle App Titles");
        drawKeyRowLeft(keyX, keyY, lIconTexture, toggleLabel, true, keyTextCol);
        drawKeyRowLeft(keyX, keyY, rIconTexture, TR("ui_key_alphabetize", "Alphabetize"), true, keyTextCol);
        drawKeyRowLeft(keyX, keyY, startIconTexture, TR("ui_key_save_list_order", "Save List Order"), false, saveTextCol);
        drawKeyRowLeft(keyX, keyY, selectIconTexture, TR("common_rename", "Rename"), false, keyTextCol);
        drawKeyRowSquarePlusUpDown(keyX, keyY, TR("ui_key_mark_for_app_ops", "Mark for App Ops."), keyTextCol);
        drawKeyRowLeft(keyX, keyY, triangleIconTexture, TR("ui_key_app_operations", "App Operations"), true, keyTextCol);
        drawKeyRowLeft(keyX, keyY, circleIconTexture, TR("common_back", "Back"), true, keyTextCol);

        if (entries.empty()) return;

        const float listTop = panelY + 4.0f + GAME_LIST_OFFSET_Y;
        const float rowH = GAME_ROW_H;
        const int visibleRows = contentVisibleRows();
        int maxScroll = (int)entries.size() - visibleRows;
        if (maxScroll < 0) maxScroll = 0;
        if (scrollOffset > maxScroll) scrollOffset = maxScroll;
        if (scrollOffset < 0) scrollOffset = 0;

        const int startRow = scrollOffset;
        const int endRow = std::min((int)entries.size(), startRow + visibleRows);
        intraFontActivate(font);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD,GU_SRC_ALPHA,GU_ONE_MINUS_SRC_ALPHA,0,0);
        const float debugRightX = panelX + panelW - 12.0f;
        const float scale = 0.5f;
        const float lineH = 16.0f * scale;
        const float labelIconH = 15.0f;
        const float listShiftX = -15.0f;
        const float scrollTrackX = panelX + panelW - 6.0f;
        const float sizeRightX = scrollTrackX - 9.0f;
        const float iconSlotW = labelIconH;
        const float checkGap = 4.0f;
        const float checkX = panelX + 18.0f + listShiftX;
        const float iconSlotX = checkX + CHECKBOX_PX + checkGap;
        const float textLeftX = iconSlotX + iconSlotW + 4.0f;
        const float textRightX = scrollTrackX - 43.0f;
        const float textAvailW = textRightX - textLeftX;

        const unsigned long long nowUs = (unsigned long long)sceKernelGetSystemTimeWide();
        if (gameScrollIndex != selectedIndex) {
            gameScrollIndex = selectedIndex;
            gameScrollStartUs = nowUs;
        }

        auto clipTextToWidth = [&](const std::string& s, float maxW, float offsetPx)->std::string {
            if (s.empty() || maxW <= 0.0f) return std::string();
            float skip = (offsetPx > 0.0f) ? offsetPx : 0.0f;
            float used = 0.0f;
            std::string out;
            out.reserve(s.size());
            size_t ci = 0;
            while (ci < s.size()) {
                unsigned char lead = (unsigned char)s[ci];
                size_t charLen = (lead < 0x80) ? 1 : ((lead & 0xE0) == 0xC0) ? 2 : ((lead & 0xF0) == 0xE0) ? 3 : ((lead & 0xF8) == 0xF0) ? 4 : 1;
                if (ci + charLen > s.size()) break;
                std::string ch = s.substr(ci, charLen);
                float cw = measureTextWidth(scale, ch.c_str());
                if (skip > 0.0f) {
                    if (skip >= cw) { skip -= cw; ci += charLen; continue; }
                    skip = 0.0f;
                    ci += charLen;
                    continue;
                }
                if (used + cw > maxW) break;
                out += ch;
                used += cw;
                ci += charLen;
            }
            return out;
        };

        for(int i = startRow; i < endRow; i++){
            bool sel  = (i == selectedIndex);
            bool isDir= FIO_S_ISDIR(entries[i].d_stat.st_mode);
            const bool picked = moving && sel;
            const GameItem* giPtr = (view == View_AllFlat || view == View_CategoryContents) &&
                                    i >= 0 && i < (int)workingList.size()
                                    ? &workingList[i] : nullptr;
            const bool gclOn = (gclArkOn || gclProOn);
            // TurboGrafx16 folders never show on the XMB, so they always get the
            // hidden treatment regardless of whether a categories plugin is active.
            const bool isHidden = (giPtr && giPtr->isTurboGrafx)
                                ? true
                                : (gclOn && giPtr ? isGameFilteredPath(giPtr->path) : false);

            unsigned baseCol = isDir ? COLOR_CYAN : COLOR_WHITE;
            unsigned textCol = sel ? COLOR_BLACK : baseCol;
            unsigned shadowCol = sel ? COLOR_WHITE : 0x40000000;
            if (picked) shadowCol = pickedGlowCol;

            uint32_t labelColor = baseCol;
            const char* labelText = "[FILE]";  // default

            if (isDir) {
                labelText = "[DIR]";
            } else {
                // Use CATEGORY to determine PS1 vs Homebrew (with per-frame cache)
                if ((view == View_AllFlat || view == View_CategoryContents) &&
                    !isDir && i >= 0 && i < (int)workingList.size()) {
                    const GameItem& gi = workingList[i];
                    if (gi.kind == GameItem::EBOOT_FOLDER) {
                        if (gi.isTurboGrafx) {
                            labelText = "[TG16]";
                        } else if (gi.isUpdateDlc) {
                            labelText = "[UPD]";
                        } else {
                        std::string ebootPath = gi.path + "/EBOOT.PBP";
                        std::string category;

                        // Check cache first
                        auto it = categoryCache.find(ebootPath);
                        if (it != categoryCache.end()) {
                            category = it->second;
                        } else {
                            // Read and cache
                            category = readEbootCategory(ebootPath);
                            categoryCache[ebootPath] = category;
                        }

                        if (category == "ME") {
                            labelText = "[PS1]";
                        } else if (category == "MG") {
                            labelText = "[HB]";
                        } else {
                            labelText = "[FILE]";  // fallback for unknown CATEGORY
                        }
                        }
                    } else {
                        labelText = "[FILE]";  // ISO files
                    }
                } else {
                    labelText = "[FILE]";
                }
            }

            const int rowIndex = i - startRow;
            const float rowTop = listTop + rowH * rowIndex;
            const float centerY = rowTop + (rowH * 0.5f);
            const float baseline = centerY + (lineH * 0.25f) - 2.0f;

            Texture* labelIcon = nullptr;
            if (!strcmp(labelText, "[PS1]")) labelIcon = isHidden ? ps1IconTextureGray : ps1IconTexture;
            else if (!strcmp(labelText, "[HB]")) labelIcon = isHidden ? homebrewIconTextureGray : homebrewIconTexture;
            else if (!strcmp(labelText, "[UPD]")) labelIcon = isHidden ? updateIconTextureGray : updateIconTexture;
            else if (!strcmp(labelText, "[TG16]")) labelIcon = turbografxIconTextureGray;
            else if (!strcmp(labelText, "[FILE]")) labelIcon = isHidden ? isoIconTextureGray : isoIconTexture;
            unsigned iconCol = labelColor;
            if (isHidden) iconCol = (iconCol & 0x00FFFFFF) | 0xB3000000; // 70% opacity

            if (labelIcon && labelIcon->data && labelIcon->height > 0) {
                float iconW = (float)labelIcon->width * (labelIconH / (float)labelIcon->height);
                float iconX = iconSlotX + (iconSlotW - iconW) * 0.5f;
                float iconY = centerY - (labelIconH * 0.5f) - 4.0f;
                // Snap to whole pixels to reduce shimmering/jagged edges.
                iconX = (float)((int)(iconX + 0.5f));
                iconY = (float)((int)(iconY + 0.5f));
                drawTextureScaled(labelIcon, iconX, iconY, labelIconH, iconCol);
            } else if (strcmp(labelText, "[UPD]") != 0 && strcmp(labelText, "[TG16]") != 0) {
                const float labelTextW = measureTextWidth(scale, labelText);
                const float labelTextX = iconSlotX + (iconSlotW - labelTextW) * 0.5f;
                drawText(labelTextX, baseline, labelText, labelColor);
            }

            // --- filesize column (content views only) ---
            if (view == View_AllFlat || view == View_CategoryContents) {
                if (!isDir && i >= 0 && i < (int)workingList.size()) {
                    const GameItem& gi = workingList[i];
                    const std::string sz = (gi.sizeBytes > 0) ? humanSize3(gi.sizeBytes) : std::string("");
                    intraFontSetStyle(font, 0.5f, COLOR_GRAY, 0, 0.0f, INTRAFONT_ALIGN_RIGHT);
                    intraFontPrint(font, sizeRightX, baseline + 1.0f, sz.c_str());
                }
            }

            // checkbox left of filename (content views only)
            if (view == View_AllFlat || view == View_CategoryContents) {
                if (!isDir && i >= 0 && i < (int)workingList.size()) {
                    const std::string& p = workingList[i].path;
                    bool isChecked = (checked.find(p) != checked.end());
                    const float checkboxY = rowTop + (rowH - ITEM_HEIGHT) * 0.5f + 3.0f;
                    drawCheckboxAt((int)checkX, (int)checkboxY, isChecked);
                }
            }

            std::string label = entries[i].d_name;
            std::string drawLabel = label;
            float textOffsetX = 0.0f;
            float textOverflow = 0.0f;
            if (textAvailW > 0.0f) {
                const float textW = measureTextWidth(scale, label.c_str());
                textOverflow = textW - textAvailW;
            }
            if (sel && textOverflow > 2.0f) {
                const float speed = 120.0f; // px/sec
                const double elapsed = (double)(nowUs - gameScrollStartUs) / 1000000.0;
                textOffsetX = (float)(elapsed * speed);
                if (textOffsetX > textOverflow) textOffsetX = textOverflow;
            }
            if (textAvailW > 0.0f) {
                const float clipOffset = (textOffsetX > 0.0f) ? textOffsetX : 0.0f;
                drawLabel = clipTextToWidth(label, textAvailW, clipOffset);
            }

            drawTextStyled(textLeftX, baseline, drawLabel.c_str(),
                           scale, textCol, shadowCol, INTRAFONT_ALIGN_LEFT, false);


            if ((view==View_AllFlat || view==View_CategoryContents) && showDebugTimes && !isDir) {
                if (i >= 0 && i < (int)workingList.size()) {
                    const GameItem& gi = workingList[i];
                    char right[64], buf[32];
                    fmtDT(gi.time, buf, sizeof(buf));
                    const char* tag = (gi.kind == GameItem::ISO_FILE) ? "C" : "F";
                    snprintf(right, sizeof(right), "%s [%s]", buf, tag);
                    intraFontSetStyle(font,0.5f,COLOR_GRAY,0,0.0f,INTRAFONT_ALIGN_RIGHT);
                    intraFontPrint(font, debugRightX, baseline - 0.5f, right);
                }
            }
        }

        if ((int)entries.size() > visibleRows) {
            const float trackX = panelX + panelW - 6.0f;
            const float trackY = listTop - 3.0f;
            const float trackH = rowH * visibleRows;
            drawRect((int)trackX, (int)trackY, 2, (int)trackH, 0x40000000);
            float thumbH = trackH * ((float)visibleRows / (float)entries.size());
            if (thumbH < 6.0f) thumbH = 6.0f;
            const float t = (maxScroll > 0) ? ((float)scrollOffset / (float)maxScroll) : 0.0f;
            const float thumbY = trackY + t * (trackH - thumbH);
            drawRect((int)trackX, (int)thumbY, 2, (int)thumbH, 0xFFBBBBBB);
        }
    }

    void drawFileList() {
        if (!showRoots && view == View_GclSettings) {
            drawGclSettingsMenu();
            return;
        }
        if (!showRoots && view == View_Categories) {
            drawCategoryMenu();
            return;
        }
        if (showRoots) {
            drawRootMenu();
            return;
        }
        if (!showRoots && (view == View_AllFlat || view == View_CategoryContents)) {
            drawGameListMenu();
            return;
        }
        int y = LIST_START_Y;
        int end = std::min((int)entries.size(), scrollOffset+MAX_DISPLAY);
        intraFontActivate(font);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD,GU_SRC_ALPHA,GU_ONE_MINUS_SRC_ALPHA,0,0);
        for(int i=scrollOffset; i<end; i++){
            bool sel  = (i==selectedIndex);
            bool isDir= FIO_S_ISDIR(entries[i].d_stat.st_mode);

            bool disabled = (showRoots && i < (int)rowFlags.size() && (rowFlags[i] & ROW_DISABLED));

            bool isMoveRow = (!isDir && !showRoots &&
                              (view==View_AllFlat || view==View_CategoryContents) &&
                              moving && sel);

            unsigned labelCol;
            if (showRoots) {
                labelCol = disabled ? COLOR_GRAY : COLOR_CYAN;
            } else {
                labelCol = isDir ? COLOR_CYAN : (isMoveRow ? COLOR_YELLOW : COLOR_WHITE);
            }
            if (!showRoots && view == View_GclSettings &&
                i < (int)rowFlags.size() && (rowFlags[i] & ROW_DISABLED)) {
                labelCol = COLOR_GRAY;
            }

            // NEW: when picking a destination category, gray out categories marked as disabled
            if (!showRoots && view==View_Categories && actionMode!=AM_None && opPhase==OP_SelectCategory) {
                bool disabledCat = (opDisabledCategories.find(entries[i].d_name) != opDisabledCategories.end());
                if (disabledCat) labelCol = COLOR_GRAY;
            }

            // When sorting categories: highlight the picked row as [MOVE] in yellow
            const bool isCatMoveRow =
                (!showRoots && view == View_Categories && catSortMode &&
                catPickActive && i == catPickIndex && !isCategoryRowLocked(i));

            uint32_t labelColor = labelCol;
            const char* labelText = "[FILE]";  // default

            if (isCatMoveRow) {
                labelText = "[MOVE]";
            } else if (isDir) {
                labelText = "[DIR]";
            } else if (isMoveRow) {
                labelText = "[MOVE]";
            } else {
                // Use CATEGORY to determine PS1 vs Homebrew (with per-frame cache)
                if (!showRoots && (view == View_AllFlat || view == View_CategoryContents) &&
                    !isDir && i >= 0 && i < (int)workingList.size()) {
                    const GameItem& gi = workingList[i];
                    if (gi.kind == GameItem::EBOOT_FOLDER) {
                        if (gi.isTurboGrafx) {
                            labelText = "[TG16]";
                        } else if (gi.isUpdateDlc) {
                            labelText = "[UPD]";
                        } else {
                        std::string ebootPath = gi.path + "/EBOOT.PBP";
                        std::string category;

                        // Check cache first
                        auto it = categoryCache.find(ebootPath);
                        if (it != categoryCache.end()) {
                            category = it->second;
                        } else {
                            // Read and cache
                            category = readEbootCategory(ebootPath);
                            categoryCache[ebootPath] = category;
                        }

                        if (category == "ME") {
                            labelText = "[PS1]";
                        } else if (category == "MG") {
                            labelText = "[HB]";
                        } else {
                            labelText = "[FILE]";  // fallback for unknown CATEGORY
                        }
                        }
                    } else {
                        labelText = "[FILE]";  // ISO files
                    }
                } else {
                    labelText = "[FILE]";
                }
            }

            if (isCatMoveRow) labelColor = COLOR_YELLOW;

            drawText(10, y+2, labelText, labelColor);

            // checkbox left of filename (content views only)
            // --- filesize column (content views only, to the LEFT of the checkbox) ---
            if (!showRoots && (view == View_AllFlat || view == View_CategoryContents)) {
                if (!isDir && i >= 0 && i < (int)workingList.size()) {
                    const GameItem& gi = workingList[i];
                    const std::string sz = (gi.sizeBytes > 0) ? humanSize3(gi.sizeBytes) : std::string("");
                    intraFontSetStyle(font, 0.5f, COLOR_GRAY, 0, 0.0f, INTRAFONT_ALIGN_RIGHT);
                    intraFontPrint(font, (float)SIZE_FIELD_RIGHT_X, (float)(y + 2.5f), sz.c_str());
                }
            }

            // checkbox left of filename (content views only)
            if (!showRoots && (view == View_AllFlat || view == View_CategoryContents)) {
                if (!isDir && i >= 0 && i < (int)workingList.size()) {
                    const std::string& p = workingList[i].path;
                    bool isChecked = (checked.find(p) != checked.end());
                    drawCheckboxAt(CHECKBOX_X, y, isChecked);
                }
            }


            if(sel) intraFontSetStyle(font, 0.5f, COLOR_BLACK, COLOR_WHITE, 0.0f, INTRAFONT_ALIGN_LEFT);
            else    intraFontSetStyle(font, 0.5f, labelCol, 0x40000000, 0.0f, INTRAFONT_ALIGN_LEFT);

            if (showRoots) intraFontPrint(font, (float)NAME_TEXT_X, y + 2.5f, rootDisplayName(entries[i].d_name));
            else           intraFontPrint(font, (float)NAME_TEXT_X, y + 2.5f, entries[i].d_name);


            if (showRoots && opPhase == OP_SelectDevice) {
                // numbers if we have them
                uint64_t freeB = (i < (int)rowFreeBytes.size()) ? rowFreeBytes[i] : 0;
                uint64_t needB = (i < (int)rowNeedBytes.size()) ? rowNeedBytes[i] : 0;

                // pick message
                std::string msg;
                RowDisableReason why = (i < (int)rowReason.size()) ? rowReason[i] : RD_NONE;

                if (disabled && why == RD_RUNNING_FROM_EF0) {
                    msg = "- Run this app from the Memory Stick to access";
                } else if (needB > 0) {
                    // cross-device move: we know the NEED
                    if (disabled && why == RD_NO_SPACE) {
                        if (freeB == 0)
                            msg = " - Not enough space (need " + humanBytes(needB) + ", cannot determine free space)";
                        else
                            msg = " - Not enough space (need " + humanBytes(needB) + ", free " + humanBytes(freeB) + ")";
                    } else {
                        if (freeB == 0)
                            msg = " - Need " + humanBytes(needB) + ", probing free…";
                        else
                            msg = " - Need " + humanBytes(needB) + ", free " + humanBytes(freeB);
                    }
                } else {
                    // same-device or we couldn't compute need — still show free if known
                    if (freeB > 0)
                        msg = " - Free " + humanBytes(freeB);
                    else if (disabled)
                        msg = "- Not selectable";
                    else
                        msg.clear();
                }

                if (!msg.empty()) {
                    intraFontSetStyle(font, 0.5f, COLOR_YELLOW, 0, 0.0f, INTRAFONT_ALIGN_LEFT);
                    intraFontPrint(font, 170.0f, y + 2, msg.c_str());
                }
            }


            if (!showRoots && (view==View_AllFlat || view==View_CategoryContents) && showDebugTimes && !isDir) {
                if (i >= 0 && i < (int)workingList.size()) {
                    const GameItem& gi = workingList[i];
                    char right[64], buf[32];
                    fmtDT(gi.time, buf, sizeof(buf));
                    const char* tag = (gi.kind == GameItem::ISO_FILE) ? "C" : "F";
                    snprintf(right, sizeof(right), "%s [%s]", buf, tag);
                    intraFontSetStyle(font,0.5f,COLOR_GRAY,0,0.0f,INTRAFONT_ALIGN_RIGHT);
                    intraFontPrint(font, SCREEN_WIDTH-20.0f, y+2, right);
                }
            }
            y += ITEM_HEIGHT;
        }

        if ((int)entries.size()>MAX_DISPLAY) {
            int h  = MAX_DISPLAY*180/entries.size();
            int yy = LIST_START_Y + scrollOffset*180/entries.size();
            drawRect(SCREEN_WIDTH-10, yy, 5, h, COLOR_WHITE);
        }
    }


    void drawControls() {
        if (!showRoots && (view == View_AllFlat || view == View_CategoryContents)) {
            return; // custom UI blocks handle controls in content views
        }
        int y = SCREEN_HEIGHT-30;
        const char* mode = showTitles ? "Title" : "Name";
        if (actionMode != AM_None) {
            if (showRoots || view == View_Categories) return;
            const char* v = (actionMode == AM_Copy) ? "Copy" : "Move";
            if (showRoots) {
                drawText(10,y, (std::string(v)+": X = Choose Destination Device   O: Cancel").c_str(), COLOR_WHITE);
            } else if (view == View_Categories) {
                drawText(10,y, (std::string(v)+": X = Choose Category   O: Cancel").c_str(), COLOR_WHITE);
            } else {
                drawText(10,y, (actionMode == AM_Copy)
                                   ? TR("ui_copy_mode_active_hint", "Copy mode active…   O: Cancel")
                                   : TR("ui_move_mode_active_hint", "Move mode active…   O: Cancel"),
                         COLOR_WHITE);
            }
            return;
        }


        if (view == View_Categories) {
            return; // custom UI block handles controls in Categories view
        }

        if (showRoots) {
            return;
        } else if (view == View_Categories) {
            if (!catSortMode) {
                std::string s = "X: Open Category | L: Rename CAT_ | ";
                if (gclCfg.catsort) s += "SELECT: Sort Mode | ";
                    s += "O: Back to Devices | △: Label Title/Name";
                    drawText(10, y, s.c_str(), COLOR_WHITE);
                } else {
                    drawText(10, y, "SORT MODE — X: Pick/Drop | ↑/↓: Move | SELECT: Done | O: Cancel (exit sort mode)", COLOR_WHITE);
                }
            } else if (view == View_CategoryContents || view == View_AllFlat) {
            char buf[256];
            snprintf(buf, sizeof(buf),
                "%s | START: Save | L: Rename | O: Back | □: Debug | △: Label (%s) | SELECT: A→Z (%s) | Hold ↑/↓: Fast",
                moving ? "X: Drop | ↑/↓: Swap" : "X: Pick | ↑/↓: Swap",
                mode, mode);
            drawText(10,y, buf, COLOR_WHITE);
        }
    }

    void drawFooter() {
        const int bannerH = 18;
        const int bannerY = SCREEN_HEIGHT - bannerH;
        const float textY = (float)(bannerY + bannerH - 5);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
        drawRect(0, bannerY, SCREEN_WIDTH, bannerH, COLOR_BANNER);
        drawTextAligned(SCREEN_WIDTH / 2.0f, textY,
                        TR("ui_footer_credits", "Original by Sakya, Valentin, & Suloku. Reimagined by wad11656. Thanks joel16."),
                        COLOR_WHITE, INTRAFONT_ALIGN_CENTER);
    }

    void openGroupedAlphaMenu() {
        // Default order matches the list the user asked for; a previous run in
        // this session wins so the arrangement sticks.
        std::vector<GroupedAlphaRow> rows = {
            { AppGroup_Iso,      "ISO",              &isoIconTexture,      nullptr,                nullptr, 0.0f },
            { AppGroup_Psx,      "PSX",              &ps1IconTexture,      nullptr,                nullptr, 0.0f },
            { AppGroup_Homebrew, TR("ui_group_homebrew", "Homebrew"), &homebrewIconTexture, nullptr,      nullptr, -1.0f },
            { AppGroup_UpdDlc,   TR("ui_group_supplemental", "Supplemental Data (DLC/Update/TG-16/PCE)"), &updateIconTexture, &turbografxIconTexture, "/", 0.0f },
        };
        if (!groupedAlphaOrder.empty()) {
            std::vector<GroupedAlphaRow> ordered;
            ordered.reserve(rows.size());
            for (int g : groupedAlphaOrder)
                for (const auto& r : rows)
                    if (r.group == g) { ordered.push_back(r); break; }
            // Anything not named in the saved order keeps its default position.
            for (const auto& r : rows) {
                bool have = false;
                for (const auto& o : ordered) if (o.group == r.group) { have = true; break; }
                if (!have) ordered.push_back(r);
            }
            if (ordered.size() == rows.size()) rows.swap(ordered);
        }

        delete groupAlphaMenu;
        groupAlphaMenu = new GroupedAlphaMenu(rows, SCREEN_WIDTH, SCREEN_HEIGHT);
        SceCtrlData now{}; sceCtrlReadBufferPositive(&now, 1);
        groupAlphaMenu->primeButtons(now.Buttons);
    }

    // Single-line prompt shown while R is held, counting 3 -> 2 -> 1. Sized and
    // styled like the "Loading..." status modal (1.0 text, 38px panel), with the
    // R button drawn inline from R.png in place of the letter. No screen dim: it
    // is a transient hint over a live list, not a modal that takes input.
    void drawGroupedAlphaCountdown() {
        if (rHoldSecondsLeft <= 0) return;

        const float sc     = 1.0f;   // "Loading..." text scale
        const int   padX   = 10;     // "Loading..." horizontal padding
        const int   panelH = 38;     // "Loading..." panel height
        const int   baseDY = 24;     // "Loading..." first-line baseline offset

        // One translatable sentence; "[R]" marks where the R button icon goes.
        char line[192];
        snprintf(line, sizeof(line), TR("ui_hold_r_grouped_alpha", "Hold [R] for %d sec. for Grouped Alphabetize"),
                 rHoldSecondsLeft);
        std::string preStr, postStr;
        const char* mark = strstr(line, "[R]");
        if (mark) {
            preStr.assign(line, (size_t)(mark - line));
            postStr.assign(mark + 3);
        } else {
            postStr.assign(line);   // translation dropped the marker: icon goes first
        }
        const char* pre = preStr.c_str();
        const char* post = postStr.c_str();

        // R.png is drawn at its native size -- deliberately not scaled up to the
        // 1.0 text, so the button glyph matches the one used elsewhere in the UI.
        float iconH = 0.0f, iconW = 0.0f;
        if (rIconTexture && rIconTexture->data && rIconTexture->height > 0) {
            iconH = (float)rIconTexture->height;
            iconW = (float)rIconTexture->width;
        }

        float scText = sc;
        float wPre  = measureTextWidth(scText, pre);
        float wPost = measureTextWidth(scText, post);

        // The line is long, so if it would run past the screen shrink the text to
        // fit rather than clamping the panel and letting the text spill outside it.
        const float maxW = (float)(SCREEN_WIDTH - 16);
        if (wPre + iconW + wPost + padX * 2 + 4 > maxW) {
            const float avail = maxW - iconW - padX * 2 - 4;
            const float textW = wPre + wPost;
            if (textW > 0.0f && avail > 0.0f) {
                scText *= (avail / textW);
                wPre  = measureTextWidth(scText, pre);
                wPost = measureTextWidth(scText, post);
            }
        }

        int boxW = (int)(wPre + iconW + wPost + padX * 2 + 4 + 0.5f);
        if (boxW > (int)maxW) boxW = (int)maxW;
        const int boxX = (SCREEN_WIDTH - boxW) / 2;
        const int boxY = (SCREEN_HEIGHT - panelH) / 2;

        drawRect(boxX - 1, boxY - 1, boxW + 2, panelH + 2, 0xFFFFFFFF);
        drawRect(boxX,     boxY,     boxW,     panelH,     0xD0303030);

        const float baseY = (float)(boxY + baseDY);
        float x = (float)(boxX + padX);
        drawTextScaled(x, baseY, pre, COLOR_WHITE, scText);
        x += wPre;
        if (iconW > 0.0f) {
            // Vertically centre the icon on the text it sits inline with. Glyphs run
            // from about the cap height above the baseline down to it, so the visual
            // middle of the line is half a cap height up. Derived from the scale
            // rather than a fixed offset, so it stays centred if the text shrinks to
            // fit above or the icon is swapped for a different size.
            const float capH  = 24.0f * scText * 0.62f;   // 24*scale is the app-wide line height
            const float midY  = baseY - capH * 0.5f;
            drawTextureScaled(rIconTexture, x, midY - iconH * 0.5f + 1.0f, iconH, COLOR_WHITE);
            x += iconW;
        }
        drawTextScaled(x, baseY, post, COLOR_WHITE, scText);
    }

    void drawMessage(const char* m,unsigned c) {
        int x=80,y=SCREEN_HEIGHT/2-20;
        drawRect(x-10,y-5,SCREEN_WIDTH-2*x+20,30,0xFF404040);
        drawRect(x-11,y-6,SCREEN_WIDTH-2*x+22,32,COLOR_WHITE);
        drawText(x,y,m,c);
    }

    void drawCheckboxAt(int x, int y, bool isChecked) {
        Texture* t = isChecked ? checkTexChecked : checkTexUnchecked;
        if (!t || !t->data) return;
        int w=t->width, h=t->height, tbw=t->stride;
        float sx = (float)CHECKBOX_PX / (float)w;
        float sy = (float)CHECKBOX_PX / (float)h;
        float s  = (sx < sy) ? sx : sy;
        int dw = (int)(w * s), dh = (int)(h * s);
        int xx = x;
        int yy = y + ((ITEM_HEIGHT - dh) / 2) + CHECKBOX_Y_NUDGE;

        // Height must be the padded power-of-two, not the stride: for a portrait
        // image (height > stride) declaring tbw rows leaves the bottom rows outside
        // the texture, and GU_CLAMP then repeats the last valid row down the sprite.
        int th = 1; while (th < h) th <<= 1;
        sceKernelDcacheWritebackRange(t->data, tbw * h * 4);
        sceGuTexFlush();
        sceGuTexMode(GU_PSM_8888, 0, 0, GU_FALSE);
        sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
        sceGuTexImage(0, tbw, th, tbw, t->data);
        sceGuTexFilter(GU_LINEAR, GU_LINEAR);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        sceGuEnable(GU_TEXTURE_2D);

        struct V { float u,v; unsigned color; float x,y,z; };
        V* vtx = (V*)sceGuGetMemory(2 * sizeof(V));
        vtx[0] = { 0.0f,            0.0f,            0xFFFFFFFF, (float)xx,        (float)yy,        0.0f };
        vtx[1] = { (float)w - 0.5f, (float)h - 0.5f, 0xFFFFFFFF, (float)(xx + dw), (float)(yy + dh), 0.0f };
        sceGuDrawArray(GU_SPRITES, GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 2, nullptr, vtx);
        sceGuDisable(GU_TEXTURE_2D);
    }

    void drawBackdropOnlyForOSK() {
        sceGuStart(GU_DIRECT, list);
        #if OSK_MINIMAL_BACKDROP
        sceGuClearColor(gOskBgColorABGR);
        sceGuClear(GU_COLOR_BUFFER_BIT);
        #else
        if (backgroundTexture && backgroundTexture->data) {
            sceGuTexMode(GU_PSM_8888, 0, 0, GU_FALSE);
            sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
            sceGuTexImage(0, backgroundTexture->stride, backgroundTexture->stride, backgroundTexture->stride, backgroundTexture->data);
            sceGuTexFilter(GU_NEAREST, GU_NEAREST);
            sceGuTexWrap(GU_CLAMP, GU_CLAMP);
            sceGuEnable(GU_TEXTURE_2D);
            struct { float u,v; uint32_t color; float x,y,z; } *vtx = (decltype(vtx))sceGuGetMemory(2 * sizeof(*vtx));
            vtx[0] = { 0.0f, 0.0f, 0xFFFFFFFF, 0.0f,             0.0f,              0.0f };
            vtx[1] = { (float)backgroundTexture->width, (float)backgroundTexture->height, 0xFFFFFFFF, (float)SCREEN_WIDTH, (float)SCREEN_HEIGHT, 0.0f };
            sceGuDrawArray(GU_SPRITES, GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_COLOR_8888 | GU_TRANSFORM_2D, 2, nullptr, vtx);
            sceGuDisable(GU_TEXTURE_2D);
        } else {
            sceGuClearColor(COLOR_BG);
            sceGuClear(GU_COLOR_BUFFER_BIT | GU_DEPTH_BUFFER_BIT);
        }
        #endif
        sceGuFinish();
        sceGuSync(0,0);
    }

    void restoreGuAfterUtility() {
        sceGuStart(GU_DIRECT, list);
        sceGuDrawBuffer(GU_PSM_8888, (void*)0x00000000, 512);
        sceGuDispBuffer(SCREEN_WIDTH, SCREEN_HEIGHT, (void*)0x00088000, 512);
        sceGuDepthBuffer((void*)0x00110000, 512);
        sceGuDisable(GU_DEPTH_TEST);
        sceGuDepthMask(GU_TRUE);
        sceGuDisable(GU_ALPHA_TEST);
        sceGuDisable(GU_STENCIL_TEST);
        sceGuDisable(GU_FOG);
        sceGuDisable(GU_LIGHTING);
        sceGuEnable(GU_SCISSOR_TEST);
        sceGuScissor(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);
        sceGuOffset(2048 - (SCREEN_WIDTH/2), 2048 - (SCREEN_HEIGHT/2));
        sceGuViewport(2048, 2048, SCREEN_WIDTH, SCREEN_HEIGHT);
        sceGuFinish();
        sceGuSync(0,0);
        sceDisplaySetMode(0, SCREEN_WIDTH, SCREEN_HEIGHT);
        sceDisplaySetFrameBuf((void*)0x00088000, 512, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_IMMEDIATE);
        sceGuDisplay(GU_TRUE);
        sceDisplayWaitVblankStart();
        sceGuSwapBuffers();
        sceDisplayWaitVblankStart();
        sceGuSwapBuffers();
    }
