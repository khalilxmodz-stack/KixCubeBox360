# KixCube360

**BY KHALIL XMODZ™**

## Development discontinued

KixCube360 development has been discontinued because the required development resources are not available. In particular, building and testing for Xbox 360 requires access to a suitable Windows environment and a properly licensed Xbox 360 XDK toolchain, which are currently unavailable to the maintainer.

There are no further development or release plans at this time. The repository remains available as-is for anyone interested in studying the source or continuing the project, subject to the GPL-2.0 license and the original project's credits.

## توقف التطوير

تم إيقاف تطوير KixCube360 بسبب عدم توفر الإمكانيات والموارد اللازمة لمواصلة العمل، وخاصة بيئة Windows وأدوات Xbox 360 XDK المطلوبة للبناء والاختبار. سيبقى المستودع متاحاً كما هو، ويمكن لمن تتوفر لديه الإمكانيات مواصلة المشروع مع احترام رخصة GPL-2.0 وحقوق أصحاب المشروع الأصلي.

A GameCube and Wii emulator for the Xbox 360 (RGH / JTAG consoles).

KixCube360 is in **early development** (this is a beta); its builds are shared to get
feedback from the community. Many GameCube games run at full speed, some are slow or have
graphical glitches, and Wii support is newer: a few games run well, others are slow or do
not start yet. Your reports are what will decide what gets fixed first.

## Download

Get the latest build from the [Releases](https://github.com/khalilxmodz-stack/KixCubeBox360/releases) page: the zip holds the
`KixCube360` folder to copy to the console and this documentation.

## What you need

- An Xbox 360 that runs unsigned code (RGH or JTAG) with a homebrew launcher
  (Aurora, FreeStyle Dash, XeXMenu...).
- Your own GameCube and Wii games, dumped from your discs.
- No GameCube BIOS (IPL) and no Wii system files are needed: KixCube360 starts games by itself
  and brings free replacement fonts.

## Installation

1. Extract the zip. You get a `KixCube360` folder with `default.xex`, a `data` folder (the fonts
   games need) and an empty `games` folder.
2. Copy the whole `KixCube360` folder to the console, for example to
   `Hdd:\Emulators\KixCube360` (with FTP or a USB stick).
3. Put your games in `KixCube360\games`.
4. Launch `default.xex` from your launcher (in Aurora: add the folder to the
   Homebrew paths, or browse to it with the file manager).

On the first start, choose your language. The game list then shows your games, with their
covers when the console has a network connection.

### Game formats

All formats work for GameCube and Wii games: no need to convert your games.

| Format | Notes |
|---|---|
| `.rvz` | Dolphin's compressed format. Small files and fast to read: the best choice. |
| `.iso`, `.gcm` | Plain disc images. |
| `.wbfs` | The Wii format of USB loaders, also split (`.wbfs` + `.wbf1`, `.wbf2`...). |
| `.ciso`, `.gcz` | Compressed disc images. |
| `.wia` | wit's format. Works, but loads are slower: LZMA about like a real Wii drive, bzip2 about half that. `.rvz` is better. |
| `.zip` | One disc image per archive (any format above, any size); unzipped once, next to the zip, on the first start. |

The Xbox 360's hard disk (FAT-X) does not take files over 4 GB, nor names over 42 characters or
with commas. For a bigger image (a Wii disc in `.iso`), split it: the first part in `Name.iso`,
the rest in `Name.iso.1` next to it (`Name.rvz` + `Name.rvz.1` for an RVZ); KixCube360 reads them
as one file. A `.zip` holding a bigger image is split this way by itself when unzipped.

## Controls

**Game list**: A play, Y settings, X about, LT / RT previous / next letter, LB show all games,
GameCube games or Wii games, B add or remove a favourite (favourites are listed first), RB check
the disc image, BACK quit to the dashboard. **Settings > Games list view** shows the games as
covers or as a list.

**Games on several discs** (Resident Evil 4, Metal Gear Solid...) are one entry in the list. The
disc changes by itself when the game asks for the other one; **Change disc** in the emulator
menu does it by hand.

**In game**:

| Buttons | Action |
|---|---|
| BACK | Emulator menu (resume, save / load state, state slot, settings, change disc, reset, back to the list, quit) |
| BACK + RB | Save state in the current slot |
| BACK + LB | Load state from the current slot |
| BACK + D-pad | Change the save state slot |
| BACK held (3 s) | Back to the game list |

Up to 4 controllers are supported: Xbox controller *n* is GameCube port *n*. Every GameCube
button can be remapped per player in **Settings > Controls** (select a button, press A, then
the Xbox input); the same page sets the sticks, their dead zone, sensitivity and inverted axes,
and rumble.

### Wii games

The Xbox controller plays a **Wii Remote**:

- The remote is held **sideways** by default (as for New Super Mario Bros. Wii); **upright** is in
  **Settings > Controls**. Games that use the Wii MotionPlus (Skyward Sword, Wii Sports Resort)
  hold it upright.
- The **pointer** is moved with a stick; a shake button shakes the remote. **Pointer mode**:
  Relative (the stick moves the pointer) or Absolute (the pointer sits where the stick points and
  goes back to the middle when the stick is let go);
  **Invert** turns its axes around.
- **Tilt**: a stick can tilt the remote (Off, Right stick or Left stick), for the tilting
  platforms of New Super Mario Bros. Wii.
- **Extensions**: the Nunchuk and the Classic Controller are emulated. **Auto** plugs in what each
  game needs (the Nunchuk for Super Mario Galaxy 2, for example); it can be changed in
  **Settings > Controls**.
- Every Wii Remote and extension button can be remapped there too (in a Wii game, or with LT / RT
  from the game list).

## Settings

From the game list (Y) and from the in-game menu:

- **Graphics**: presets (Original, Enhanced, Smooth, CRT), aspect ratio (4:3, 16:9, 16:9
  stretched), picture size and position, brightness, V-Sync, texture filter, smooth scaling, edge
  smoothing (FXAA), sharpening, blur, screen effects (scanlines, CRT, LCD grid).
  **16:9** widens the game's own 3D view; its 2D overlay is stretched.
- **30 FPS mode**: for the games that have such a mode (Mario Kart: Double Dash!!, Mario Kart Wii),
  the game's own 30 FPS mode: steadier on the heaviest courses.
- **Controls**: see above.
- **CPU** (recompiler or interpreter, at the next start), **CPU clock** (Auto, or 100% down to
  30%: a lower clock can make a slow game keep its pace), **Render frame skip** (Off, Auto or 1/2:
  for games whose graphics are the slow part), **Disc speed** (Fast, or Accurate: loading times as
  on a real console), **audio margin**, **Show FPS** (off, FPS, or a panel with speed, CPU, RAM and
  resolution), **Log** (Full, Errors only or Off), **language**, **box art downloads**.
- Settings are kept with **Save for all games** (or **Save for this game only** from the in-game
  menu).

## Box art

When the console has a network connection, the game list downloads covers from GameTDB and
keeps them in the `art` folder. **Settings > Box art downloads** turns it off; **Get box art for
all games** fetches everything at once.

## Updates

When a newer release is out on GitHub, the game list says so. Download it from the
[Releases](https://github.com/khalilxmodz-stack/KixCubeBox360/releases) page and replace `default.xex` (and
`data`): your saves, memory card, settings and games are kept.

## Files KixCube360 creates

| Folder / file | Contents |
|---|---|
| `config\` | Settings (all games, and per game), favourites |
| `states\` | Save states |
| `MemoryCardA.raw` | The GameCube memory card (16 Mbit, created on first use) |
| `nand\` | The Wii system memory: Wii game saves and settings |
| `art\` | Box art cache |
| `cache\` | Compiled shaders and other data that make the next start faster |
| `harissacube.log` | Log of the last session, when **Settings > Log** is on (attach it to bug reports) |

## Performance overlay and Xenos diagnostics

The existing **Settings → Show FPS** option offers Off, FPS Only, FPS + CPU and FPS All.
FPS All now includes Xenos draw / Direct3D call counts, texture-cache hits and misses, fast-cache
hits, plus CPU-side draw-submit, texture-bind and Present timing percentages. **Settings → Debug
Mode** adds a detailed texture-cache row.

The last-entry texture lookup optimization is on by default. For a same-console A/B test, set
`texcachefast=0` or `texcachefast=1` in `game:\\harissacube.ini` and restart the emulator.
Follow the repeatable procedure and timing definitions in
[Xenos renderer telemetry and benchmark](XENOS_RENDERER_BENCHMARK.md).

Present timing is a Direct3D Present wait/stall proxy, not a hardware GPU timestamp. Actual
before/after FPS gains must be measured on the same Xbox 360 and game scene.

## Compatibility

[COMPATIBILITY.md](COMPATIBILITY.md) lists the games tested so far and how they run.

## Known issues

- Many 3D games run below full speed in their heaviest scenes (F-Zero GX's races, Mario Golf,
  Star Wars Rogue Leader, Super Mario Galaxy 2, Mario Kart Wii's races, Xenoblade's battles).
- The first time a scene is shown, its shaders are compiled: pictures can be missing or stutter
  for a moment, then the shaders are kept for the next time.
- When a game reaches new areas, its code is translated for the Xbox 360: a short slowdown, the
  first time only in a session.
- Wii support is recent: the Wii Remote is emulated from the Xbox controller, motion controls are
  approximations, and some games do not start yet.

## Reporting problems

Please open an issue on <https://github.com/khalilxmodz-stack/KixCubeBox360/issues> with:

- the game, its region and its format (`.rvz`, `.iso`...);
- what happens and where (a photo or a video helps a lot);
- the `harissacube.log` file from the emulator folder, taken right after the problem (turn
  **Settings > Log** to Full first: no log is written by default).

A save state (BACK + RB) made just before the problem is very welcome too.

## Support the project

KixCube360 is a community fork maintained by Khalil Xmodz. The original emulator was created by Mohamed Aymen (kernel64); this fork preserves the original project credits and third-party notices while developing a distinct interface and future performance improvements.

Any amount helps, and thank you.

### Other ways to help

- Star the repository on GitHub: it helps other players find it.
- Report a bug in the [issues](https://github.com/khalilxmodz-stack/KixCubeBox360/issues), with a save state if you can: it is the fastest way to get a game fixed.
- Tell other Xbox 360 players about KixCube360.

## Help build KixCube360

The maintainer currently works from an Android phone and is looking for a volunteer with an
existing, legitimately licensed Xbox 360 XDK + Visual Studio 2010 setup to build the latest
`main` branch. See [BUILD_HELP_WANTED.md](BUILD_HELP_WANTED.md) for the exact build request.
No one should upload or redistribute XDK files.

## Build with GitHub Actions

The automated XEX workflow requires a Windows self-hosted runner with Visual Studio 2010 and a
licensed Xbox 360 XDK. See [GITHUB_ACTIONS_BUILD.md](GITHUB_ACTIONS_BUILD.md) for setup steps and
how to download the `default.xex` build artifact.

## Source code

The source code is in this repository, under the GNU GPL version 2 only (see `LICENSE`);
third-party components keep their own licenses (`THIRD_PARTY_NOTICES.txt`).
How to build it: [BUILDING.md](BUILDING.md).

## Credits

KixCube360 is maintained by Khalil Xmodz and is based on the original HarissaCube by Mohamed Aymen (kernel64). Dolphin was studied for reference and
the GameCube and Wii hardware behaviour, much of it ported and rewritten
(see [CREDITS.md](CREDITS.md)). The interface comes from Harissa64. Third-party components and
their notices are listed in `THIRD_PARTY_NOTICES.txt`.

GameCube and Wii are trademarks of Nintendo. This project is not affiliated with Nintendo. Only
play games you own.
