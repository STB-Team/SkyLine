# SkyLine

SKSE plugin, built on CommonLibSSE-NG.

Adds a splash screen with the progress bar before the Skyrim window appears.

Adds a progress bar and shows what is loading while the game starts.

STB adaptation of SkyLine for Skyrim SE 1.5.97: Russian startup status, a live
estimate based on the previous comparable stages and the time spent so far, and
optional synchronization with STB's first main-menu presentation via
`STB_GetStartupMenuState`. Without that export, normal MainMenu detection is used.
With `bGameSplash=1`, a full-resolution image covers the windowed/borderless game
from window creation until the menu is ready, without waiting for DirectX.
The cover belongs to the game window, does not take focus or intercept input,
and is removed before the normal menu is shown. Exclusive fullscreen is not supported.
A Skyrim message box or Windows dialog dismisses the startup overlay for the
rest of that launch. Once game data is loaded and MainMenu opens, SkyLine waits
at most 10 seconds for STB. The overall limit remains 180 seconds after data
loading. Neither a dialog nor a timeout waits for `iLingerSeconds`.
The cover can load the actual STB main-menu DDS artwork from the virtual Data
directory, switching to the wide artwork for the same 21:9 aspect range as STB.
It preserves proportions by cropping from the center.
The full-window cover uses a viewport-scaled, frameless status panel: header and
subdued timing above the progress track, current stage and file details below.
For Community Shaders 2.0.x, the startup cover composites the native shader
status cards from the game window over the artwork using Windows Graphics
Capture. Only the card area is read back and no frames are saved to disk.
If window capture cannot recognize a fresh status card for one second
(including after a successful capture), the native status card is revealed
directly through its last measured contour until the stage ends. If no card
could be measured, the entire native status area is revealed only during
blocking shader compilation or water-cache generation, not before the
first game frames during startup.
Blocking shader waits pause the ordinary startup clock, and cold compilation
runs do not replace ETA history.

## Settings
Settings are in `SKSE/Plugins/SkyLine.ini`. Keys set in `SKSE/Plugins/SkyLine_Custom.ini` will override it.

| Setting | Description |
|---|---|
| `bEnabled` | turns the plugin on or off |
| `bSplash` | 0 skips the splash window |
| `bGameSplash` | 1 keeps the splash image over the windowed game during startup |
| `sGameSplashImage`, `sGameSplashWideImage` | optional full-resolution game artwork (normal and 21:9), paths relative to Data or absolute; empty uses the splash image |
| `iSplashWidth` | splash window width |
| `sSplashImage` | path to a custom splash picture or a folder to pick from randomly |
| `bBarOnly` | 1 shows only the progress bar |
| `bShowDetail` | 0 hides the line with detailed info |
| `iFontSize`, `sTextColor` | text size and color |
| `sFont` | name of an installed font |
| `bTextShadow` | 0 removes the shadow behind the text |
| `bDpiScaling` | 0 ignores Windows display scaling |
| `iBarHeight`, `iBarLength`, `sBarColor` | bar size and color |
| `sPosition`, `iOffsetX`, `iOffsetY` | position and offset |
| `bLoadingScreens` | 1 also shows the bar on in-game loading screens (test feature) |
| `iLingerSeconds` | for how many seconds to keep the overlay after the game is loaded |
| `bLog` | enable/disable log |
| `bVerboseLog` | enable per-file logging and call-stack attribution for troubleshooting (off by default) |

The last start's timings and the splash position are kept in `SKSE/Plugins/SkyLine.yaml`

## Requirements
- [SKSE64](https://skse.silverlock.org/)
- [Address Library for SKSE Plugins](https://www.nexusmods.com/skyrimspecialedition/mods/32444)

## Building
The STB build requires CMake ≥ 3.21, MSVC with C++23, and vcpkg. CMake fetches
the same pinned CommonLibSSE revision as STB itself. Build for the static CRT,
using the `x64-windows-static` triplet.
```
cmake -S plugin -B build -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows-static
cmake --build build --config Release
```

## Credits
- **Bethesda Game Studios**: Skyrim, key art in the default splash picture
- **ianpatt, behippo and the SKSE team**: [SKSE64](https://skse.silverlock.org/)
- **meh321**: [Address Library for SKSE Plugins](https://www.nexusmods.com/skyrimspecialedition/mods/32444)
- [CommonLibSSE-NG](https://github.com/CharmedBaryon/CommonLibSSE-NG) and its contributors
- [spdlog](https://github.com/gabime/spdlog)
- **ahzaab**: [Skyrim Load Progress](https://github.com/ahzaab/sky-load-progress) ([Clean Loading Transitions](https://www.nexusmods.com/skyrimspecialedition/mods/190193)), the algorithm behind load queue counters on loading screens
