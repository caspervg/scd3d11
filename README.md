# SCD3D11 - a Direct3D 11 renderer for SimCity 4

SCD3D11 replaces SimCity 4's native DirectX 7 hardware renderer with a Direct3D 11 implementation, to improve
compatibility with modern GPUs, drivers, Windows versions, and high-resolution displays.

Compared with the game's own renderer, it offers:

* rendering on today's Direct3D 11 drivers instead of the long-deprecated DirectX 7 path
* borderless fullscreen, a vsync switch and flip-model presentation
* rendering on the high-performance GPU of laptops with both an integrated and a discrete GPU
* [ReShade](#reshade) effects that leave the UI untouched and get the city's depth buffer without any setup

It began as [SCGL](https://github.com/nsgomez/scgl) by Nelson Gomez, an OpenGL driver for the same interface, and was
renamed once the backend became Direct3D 11.

Not affiliated with or endorsed by EA Games.

## Requirements

* SimCity 4 Deluxe Edition 1.1.641 (Windows).
* Windows 10 or later.
* A GPU supporting Direct3D 11 or better.

## Installing

Download `SCD3D11-<version>.zip` from the [releases page](https://github.com/caspervg/scd3d11/releases) and copy
`SCD3D11.dll` and `SCD3D11.ini` into a SimCity 4 plugins folder — either `Documents\SimCity 4\Plugins` or the
`Plugins` folder of whatever user directory you launch with. The INI holds the [settings](#settings). Without it, the
defaults below apply.

The driver registers GZCOM class `0xBADB6906` — the class ID of the game's own DirectX driver — at a higher version,
so SC4 selects it automatically. No `-d:` switch is needed. Do not launch with `-d:Software`, which bypasses it.

SC4 changes to its software driver after a hardware driver fails one time, and stays there. If that happened before
you installed SCD3D11, SCD3D11 changes it back on the next start. If SCD3D11 itself cannot start, it tells you why
and SC4 stays in software mode. Start one time with `-d:DirectX` to try again.

With [SC4 Options API](https://github.com/aspctt/sc4-options-api) installed, the renderer is chosen in its Graphic
Options window, and SC4 asks for it at every start. DirectX 11 there is SCD3D11. Any other choice, Software and Legacy
Hardware included, is left as it is, and after a failed start SCD3D11 is tried again at the next one. SC4 Options API
also leaves SC4GraphicsOptions out, so the doctor no longer reads `SC4GraphicsOptions.ini` then.

If you keep plugins outside `Documents\SimCity 4`, pass `-UserDir:` and **quote it**. SC4 splits an unquoted value at
the first space, silently loads the wrong plugin folder, and falls back to its built-in DirectX driver.

To check that it is active, start the game and open `SCD3D11.log` in the `Logs` folder next to the plugins folder
(normally `Documents\SimCity 4\Logs\SCD3D11.log`). Its `adapter:` line names the GPU in use.

`SCD3D11.dll` is signed with a Certum code signing certificate. Its Properties window in Windows shows the signer as
"Open Source Developer Casper Van Gheluwe".

Each release is built by GitHub Actions, and the archive, `SCD3D11.dll` and the debug symbols beside it all carry a
signed build attestation. To check a download with the [GitHub CLI](https://cli.github.com):

```sh
gh attestation verify SCD3D11-<version>.zip --repo caspervg/scd3d11 --deny-self-hosted-runners
```

The same command works on `SCD3D11.dll` — the file that sits in your plugins folder — and on `SCD3D11.pdb`. The
command names the workflow that produced the file: it is the shared, reviewed [attested build workflow](https://github.com/memo33/sc4-dll-actions)
that our [CI](.github/workflows/cmake.yml) calls, pinned to an exact commit. For now that is a commit of
[our fork](https://github.com/caspervg/sc4-dll-actions/tree/feat/certum-signing), which adds the Certum signature. If the workflow it reports is not
that one, do not install the download.

## Uninstalling

Delete `SCD3D11.dll` and `SCD3D11.ini` from the plugins folder. SimCity 4 goes back to its built-in DirectX driver on the next launch.

## Settings

Set these in `SCD3D11.ini` next to `SCD3D11.dll`, as `Name=value` under `[SCD3D11]`. A launch argument of the same
name overrides the INI for one session: `-Name:value`, or `-Name` alone for `on`. Values are `on` or `off` (also
`enabled`/`disabled`, `true`/`false` and `1`/`0`), in any case. `Logs\SCD3D11.log` lists every setting in effect and
where it came from.

| Setting | Default | Effect |
|---------|---------|--------|
| `Borderless` | off | A monitor-sized borderless window instead of exclusive fullscreen. Needs no `-f`, and wins over `-w` |
| `VSync` | on | Wait for vsync before presenting. Off does not wait: Windows shows the newest frame at the next refresh. Exclusive fullscreen can tear with off |
| `Tearing` | off | With `VSync=off` in a window or borderless: show each frame at once, in the middle of a refresh. This has the lowest delay, but the picture can tear on screens without variable refresh |
| `MaxFPS` | `screen` | The highest frame rate. `screen` only matters with `VSync=off`, where a cheap view otherwise runs at over 1000 frames a second: it is twice the refresh rate of your screen, so that each refresh has a new frame. `off` sets no limit. A number from 10 to 1000 is held with VSync on or off |
| `FlipModel` | on | Windowed and borderless: present with the flip model. Off uses the legacy DISCARD swap chain |
| `GPU` | `high-performance` | `default` uses the adapter Windows picks instead of the high-performance one. A number picks that GPU from the list in `SCD3D11.log` |
| `ViewportCull` | on | Drop the draws of a scroll redraw that lie entirely outside its small scissored viewport |
| `BATDepthShift` | off | Experimental. SC4 sorts a building by a simple box around it (its LOD), and the ground, lot textures and flat shadows can cut into the foot of the building. On sorts buildings and other prerendered models as if they stood a little closer to the camera, in the two closest zooms. It does not add pixels that an LOD cuts off, and it does not change how two such models overlap. Based on an idea and patch by Barroco Hispano |
| `BATDepthShiftCm` | 30 | With `BATDepthShift`, how much closer, in centimetres (1-50). Lower it if parts of a model below the ground show, or if a True3D prop close in front of a building disappears |
| `LiveShadows` | off | Real cast shadows along SC4's own sun: buildings, trees, props and network pieces shade each other, slopes and walls, and hills shade the land behind them. Off by default because of the rendering cost. In a game, the `LiveShadows` cheat (Ctrl+X) pauses them to compare with SC4's own shadows, and resumes them |
| `NetworkShadowMasks` | off | With `LiveShadows`, keep the flat FSH shadow masks of prebuilt network pieces (the NAM ships thousands). They are removed by default because those pieces already cast live, and the two would darken the same ground twice |
| `ReShade` | on | Off leaves ReShade at its default behaviour (effects over the whole frame, UI included). See [ReShade](#reshade) |
| `VertexCacheSegments` | 8 | How many segments (1-16) the vertex cache keeps SC4's geometry in on the GPU. With less than 768 MB of address space free, the vertex and index caches shrink to 2 segments until there is room again |
| `VertexCacheSize` | 16 | Size of each vertex cache segment in MB (4-64). Lower both if the game runs out of memory; some drivers use twice the cache's size in the game's 4 GB address space |

Standard SimCity 4 switches that SCD3D11 reacts to:

| Switch | Effect |
|--------|--------|
| `-w` / `-f` | Windowed / fullscreen |
| `-CustomResolution:enabled` `-r<width>x<height>x32` | Render at an arbitrary resolution |
| `-UserDir:"<path>"` | User directory. With `SCD3D11.dll` in its `Plugins` folder, the log goes to its `Logs` folder |

Cheats, typed in SC4's cheat box (Ctrl+X):

| Cheat | Effect |
|-------|--------|
| `FrameRate` | Shows or hides a small frame rate counter in the top right corner |
| `LiveShadows` | With `LiveShadows=on`, pauses live shadows and brings back SC4's own, or resumes them |

### Presentation modes

SCD3D11 implements SC4's native windowed and exclusive-fullscreen modes. Add `-Borderless` (or scvk's `-b` or
`-FullscreenMode:Borderless`) to get a monitor-sized borderless window instead. It needs no `-f`, and wins over `-w`.
A resolution below the screen's own size is scaled up to fill the screen.

With SC4 Options API installed, its Graphic Options window picks fullscreen, borderless or windowed, and `Borderless`
stands aside. A new screen size or window mode chosen there takes effect at once, without a restart. A window too large
for the screen with its frame waits for the next start, where SC4 makes it full screen.

On systems with both an integrated and a discrete GPU, SCD3D11 renders on the high-performance GPU. Set `GPU=default`
to use the adapter Windows picks instead. The doctor's `GPUs in this machine:` line in `SCD3D11.log` numbers every GPU
and marks the one in use. `GPU=2` picks the second one.

### CPU options

SCD3D11 does not touch CPU scheduling, the render cull or the simulation tick. Process priority, P-core/E-core
scheduling, power throttling, the parallel render cull and the sim tick budget are handled by the separate
[SC4 CPU Options](https://github.com/0xC0000054/sc4-cpu-options) plugin.

## ReShade

Install [ReShade](https://reshade.me) 6.0 or later for `SimCity 4.exe` and pick the **Direct3D 10/11/12** API. The
regular build is enough. The "full add-on support" build is not needed. SCD3D11 registers itself with ReShade as an
add-on and:

- renders the effects as soon as the city view is drawn, so the UI stays sharp and untouched
- supplies the city's depth buffer, so depth effects (ambient occlusion, depth of field, fog) work without setting
  anything up. SC4's camera is orthographic, and the depth is encoded to match whatever
  `RESHADE_DEPTH_LINEARIZATION_FAR_PLANE` is set to. Leave the other `RESHADE_DEPTH_INPUT_*` definitions at `0`.

In the ReShade overlay's Add-ons tab, disable **Generic Depth**. SCD3D11 overrides its choice anyway. Outside the city
view (menus, region view) ReShade behaves as usual, except that effects can stay off in the region view after leaving
a city. Requires SimCity 4 1.1.641. Check `SCD3D11.log` for `reshade: add-on registered`. `ReShade=off` turns the
integration off.

## Known issues

* With ReShade, effects can stay off in the region view after leaving a city.
* `LiveShadows` costs some frame rate. While scrolling a large city, about a tenth of each frame goes to shadows.

## Reporting bugs

[Open an issue](https://github.com/caspervg/scd3d11/issues/new/choose) and attach `Logs\SCD3D11.log` from the session
that went wrong. The log is recreated each time the game starts, so copy it before relaunching. If the game crashed,
also paste its crash report.

## Development

### Building

CMake is the only build. Install [Visual Studio 2022](https://visualstudio.microsoft.com/#vs-section) or later with
the desktop C++ components, then from an **x86** Developer Command Prompt:

```
git submodule update --init
cmake -S . -B build\debug -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build\debug
ctest --test-dir build\debug --output-on-failure
```

### Diagnostics

The driver writes `SCD3D11.log` to the `Logs` folder next to the plugins folder holding `SCD3D11.dll` (normally
`Documents\SimCity 4\Logs`), tagged by category: `init`, `caps`, `swapchain`, `resource`, `grid`, `unsupported`,
`window`. The log is recreated each session. Each release also carries `SCD3D11.pdb`, which turns the addresses in a
crash report into function names.

`window` records focus, activation, size, visibility and system-command messages on the game window (Alt+Tab and the
Windows key included), and `swapchain` records changes in the Present result, paused presentation and the exclusive
fullscreen state. A watchdog logs `watchdog: no frame for N ms` with the render thread's current phase, instruction
pointer and likely return addresses when no frame completes for 5 seconds once rendering is under way (the startup
plugin load is ignored), and `watchdog: frames resumed` afterwards. Debug builds also forward D3D11 debug-layer
messages and record each newly observed render-state, vertex-format and texture-format combination, tagged `state`.

These settings add more detail:

| Setting | Effect |
|---------|--------|
| `DrawStats` | Log a per-second summary of frame times, draws, culled draws, scroll and full redraws and texture churn, plus a line for each frame over 100 ms (`stats` category) |
| `LogLevel=trace` | Also log high-volume events: geometry cache segment recycling, capture changes, window z-order moves |

The scripts in `scripts/` launch, debug and capture the game with these switches.

### Frame callback API

Other plugins can observe the live D3D11 device, context, swap chain and back-buffer RTV through the exports in
[`scd3d11/SCD3D11Service.h`](scd3d11/SCD3D11Service.h):

```c
BOOL __stdcall SCD3D11RegisterFrameCallback(SCD3D11FrameCallback callback, void* userData);
BOOL __stdcall SCD3D11UnregisterFrameCallback(SCD3D11FrameCallback callback, void* userData);
```

The callback receives an `SCD3D11FrameContext` for either `SCD3D11_EVENT_RENDER` (once per presented frame, with the
immediate context borrowed for the duration of the call) or `SCD3D11_EVENT_BEFORE_DEVICE_DESTROY`. `deviceGeneration`
increments whenever the device is recreated, so stale resources can be detected and dropped.

## Third-party components

Included in the `vendor` folder:

* [gzcom-dll](https://github.com/nsgomez/gzcom-dll) (LGPLv2.1) — registers the graphics implementation with the game.
* [sc4-dll-utilities](https://github.com/0xC0000054/sc4-dll-utilities) (LGPLv2.1) — game version detection and
  reading `SCD3D11.ini`.
* [SC4 Options API](https://github.com/aspctt/sc4-options-api) headers (LGPLv2.1) — its renderer choice.
* [Windows Implementation Library](https://github.com/microsoft/wil) (MIT) — used by sc4-dll-utilities.
* [xxHash](https://github.com/Cyan4973/xxHash) (BSD 2-Clause) — fingerprints geometry for the upload cache.
* [ReShade](https://github.com/crosire/reshade) add-on API headers (BSD 3-Clause) — the [ReShade](#reshade) integration.

Their license notices are reproduced in [`THIRD_PARTY_NOTICES.txt`](THIRD_PARTY_NOTICES.txt), which ships with every
release.

## License

Licensed under the [GNU Lesser General Public License, version 2.1](https://www.gnu.org/licenses/old-licenses/lgpl-2.1.en.html)
or, at your option, any later version published by the Free Software Foundation.

You may dynamically link it with proprietary software such as SimCity 4, but changes you make to SCD3D11 must also be
shared under the LGPLv2.1 or later.
