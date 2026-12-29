Game Categories Lite v1.86

The main differences in this version are:
1. Epinephrine 8 System Storage support
2. Compatibility with latest fork of "XMB Item Hider" (https://github.com/wad11656/XMB-Item-Hider-PSP)
3. Stabilization of the Game Categories menus within System Settings
4. Enhancements to the gclite_filter.txt file, including hiding entire categories on the XMB.
   - You can hide games and categories (and configure all other Categories Lite settings) via the GUI in "Homebrew Sorter Ultimate" (https://github.com/wad11656/Homebrew-Sorter-Ultimate)
5. The Folders mode restrictions have been lifted on FW 6.60/6.61.
6. A new "Folders (w/ EBOOT media)" mode on 6.60/6.61: A Folders mode where the EBOOT backgrounds/sounds play.

------------------------------------------
Enhanced gclite_filter.txt Info:
------------------------------------------
If you want to hide certain update/game/dlc on the XMB (no ISOs), create a file named gclite_filter.txt
and add sectioned entries as outlined below. Put the file in your SEPLUGINS folder.

>> Sections supported:
===HIDDEN CATEGORIES=== (category names, optional "ms0," or "ef0," prefix.)
===HIDDEN APPS=== (filepaths, optional "ms0:/" or "ef0:/" prefix. ISOs not supported.)


>> Example /SEPLUGINS/gclite_filter.txt:
===HIDDEN CATEGORIES===
Emulators
ms0, PSP
ef0, Homebrew

===HIDDEN APPS===
ef0:/PSP/GAME/Emulators/s9xTYLme_mod
/PSP/GAME/UCUS98744
ms0:/PSP/GAME/PS1/Final Fantasy VII


These enhancements were made to add the ability to specify the device and/or filepath where 
the category/game/update/dlc folder you want to hide resides. The goal in adding this granularity 
in filtering was to avoid the admittedly rare and relatively inconsequential accident of 
unintentionally hiding folders with the same name stored across multiple devices/categories. But it 
was important for my "Homebrew Sorter Ultimate" app to have the ability to define the exact filepath 
of apps you want to hide, and on which PSP Go storage device (Memory Stick vs. Internal Storage).


Alternatively, you can still use the legacy gclite_filter.txt file format, where you simply enter the 
folder name of an update/game/dlc folder per line. But unlike past versions of the plugin, the folder 
names are case-INsensitive (so a line that says "ucus98744" will still hide folders named "UCUS98744").


>> Example legacy-format /SEPLUGINS/gclite_filter.txt:
UCUS98744
ISO_TOOL
UCES01264


NOTE: Legacy-format gclite_filter.txt files will be auto-converted to the new "===SECTION NAME==="
gclite_filter.txt format if you run my "Homebrew Sorter Ultimate" app. (You can make adjustments
to the entries in gclite_filter.txt/decide what apps & categories to hide on the XMB directly 
from the "Homebrew Sorter Ultimate" app's GUI.)

------------------------------------------
Additional Info:
------------------------------------------
>> For best functionality:
Make this the 1st plugin listed in vsh.txt (legacy CFWs) or plugins.txt (ARK CFW).

>> Plugin System Settings translations:
Language ".txt" files can be placed in any of the following locations (checked in this order):
  1. A "translations" folder next to category_lite.prx
  2. The same folder as category_lite.prx
  3. A "translations" folder in /SEPLUGINS (i.e., ms0:/SEPLUGINS/translations, or ef0:/SEPLUGINS/translations on the PSP Go)
  4. /SEPLUGINS (i.e., ms0:/SEPLUGINS, or ef0:/SEPLUGINS on the PSP Go)

Activate the translation text by selecting the corresponding language in the XMB System Settings. 
All 12 system languages are supported: "ja", "en", "fr", "es", "de", "it", "nl", "pt", "ru", "ko", "ch1", "ch2"

..................................................................................
Extra translations: "bg" (Bulgarian), "pl" (Polish)
The PSP has no Bulgarian or Polish system language, so these two files are never
loaded on their own. To use one, rename it after the language your PSP is set to,
e.g. category_lite_pl.txt -> category_lite_en.txt with the PSP set to English.

To translate the rest of the XMB to match, use the Localizer plugin by Draan. It
translates the English XMB, so keep the PSP set to English:
  - Polish: Localizer includes a ready-made Polish translation.
    https://www.gamebrew.org/wiki/Localizer_PSP
    On ARK-5, use this updated version of the plugin with the Polish file
    from the original: https://github.com/semihnoir/PSP-XMB-Localizer-ARK5
  - Bulgarian: no currently known ready-made translation exists, but Localizer 
    comes with the tools ("Paxor") to make one.
..................................................................................

>> Custom folder emblems:
In both "Folders" category modes, you can add an ICON0.png to the root of a Category folder to grant that Category's folder icon a custom centered and shrunk-to-fit 26x15px ICON0.png emblem. Some sample ICON0.pngs to use as Folder emblems are bundled in the release.

------------------------------------------
Known issues:
------------------------------------------
>> Unknown if fixable:
* Changing plugin System Settings on PSP Go normally requires a VSH reset.
* Vanilla (non-ARK) Adrenaline may require temporarily enabling the "Category prefix" setting in System Settings.

>> Unrelated to gclite:
* ME & vanilla (non-ARK) Adrenaline don't merge the categories with the same name between /ISO and /PSP/GAME.

------------------------------------------
Changelog:
------------------------------------------
v1.86:
[+]Folders mode: Removed category+app folder name character limit (was 30) on 6.60/6.61.
[+]Folders mode: Removed category limit (was 8) on 6.60/6.61.
[+]Folders mode: Added support for 26x15px centered ICON0.png folder emblems on 6.60/6.61. (Placed in category folder root.)
[+]Added "Folders (w/ EBOOT media)" mode on 6.60/6.61. (A Folders category mode where the EBOOT backgrounds/sounds play.)
v1.85:
[+]Enhanced compatibility with XMB Item Hider: xmbih.ini does not necessarily need to be in the SEPLUGINS folder root.
v1.84:
[+]Enhanced support for all 12 official PSP system languages (in the plugin's System Settings menus)
v1.83:
[!]Restore legacy CFW compatibility
[!]Fix occasional crashes when selecting Game>System Storage on Epinephrine 8
v1.82:
[+]Epinephrine (Adrenaline) System Storage compatibility.
v1.81:
[+]Compatibility with hidden XMB categories set with github.com/wad11656/XMB-Item-Hider-PSP
v1.8:
[+]Option to divide gclite_filter.txt into sections (Categories & Apps) with optional device specification (ms0/ef0) and full filepaths for specifying hidden apps. (See "Enhanced gclite_filter.txt Info" section above.)
[!]Stabilize gclite System Settings menus.
v1.7-js1 (October 17, 2017):
[!]Fix labels not showing on PSP go internal storage.
v1.6:
[+]Added new option to sort categories: Use CAT_XX or XXcategory_name (XX between 00 and 99).
v1.5-r4
[+]Added polish translation.
v1.5-r3
[!]Fix duplicated entries on iso category in folder mode (PRO).
v1.5:
[+]Support for categories in folder mode like Bubbletune's GCL (thx Nekmo for betatesting).
[+]Support to hide certain homebrews/games/dlc from the categories.
[+]Added subtitles to the config options.
[+]Empty categories are hidden by default.
[+]Non game folders are hidden by default on uncategorized content.
[+]Added folder mode benchmark (compile with BENCHMARK=1)
[+]Added bulgarian translation by Xian Nox.
[+]Added simple chinese translation by phoe-nix.
[+]Added Traditional-Chinese translation by Raiyou.
[+]Added Russian translation by Frostegater.
[+]Added italian translation by stevealexanderames.
[!]Force the uncategorized content to be the last item by default.
[!]Fixed UMD icon malfunction bug introduced in 1.4-r2.
v1.4:
[+]6.60 firmware support
[+]Allow the uncategorized folder to be sorted with your favorite app.
[+]Multiple language support.
[+]Added ja translation by popsdeco.
[+]Added de translation by KOlle and The Z.
v1.3:
[+]Support for categories in contextual menu.
[+]Support for plugin configuration in system settings.
[+]Added runtime detection for ME, so category games are now shown.
[!]Fixed issues with PSPGo (big thanks to raing3 to help me with the debugging).
v1.2:
[!]Fixed PSPGo categories, again (thx RUSTII for the tests).
[!]Fixed the free space display when the psp returns from sleep.
v1.1:
[!]Fixed PSPGo categories (thx RUSTII for the tests).
v1.0:
[+]First release.
