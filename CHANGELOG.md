## Xenos renderer telemetry and texture-cache fast path (2026-12-25)

- Added per-interval texture-cache hits, misses, last-entry fast hits, refreshes, successful updates, evictions and live-entry counts.
- Added an optional last-entry texture cache lookup, enabled by default and switchable with `texcachefast=0/1` for controlled A/B runs.
- Extended FPS All with Xenos draw counts, Direct3D draw calls, texture-cache activity, draw-submit %, texture-bind % and Present wait %.
- Extended Debug Mode with a texture-cache hit-rate row and added renderer cache/timing lines to the `[perf]` log.
- Added a repeatable A/B benchmark guide in `XENOS_RENDERER_BENCHMARK.md`.
- Timing labels distinguish CPU-side renderer submission and Present wait from precise GPU execution; no measured FPS improvement is claimed before testing on an RGH/JTAG console.

## KixCube360 fork — initial identity update (2026-12-25)

- Rebranded the on-screen product name and Xbox dashboard title to KixCube360.
- Introduced a dark graphite / deep-navy interface palette with cyan highlights.
- Recolored the existing logo layers and ambient backdrop to match the new theme.
- Updated the About screen to credit Mohamed Aymen (kernel64) as the original author and Khalil Xmodz as fork maintainer.
- Kept legacy settings and log file paths unchanged to preserve compatibility with existing installations.
- Audio worker shutdown is now joined before returning to the dashboard; the queue-time meter counts each queued slot's actual sample length.
- Shader bytecode cache writes are flushed in batches of 16 compiled shaders to reduce synchronous file-flush stalls during shader compilation.
- No emulation instruction semantics or GameCube/Wii hardware behaviour were changed. The performance changes still require testing on a real RGH/JTAG console; no FPS gain is claimed.

# Changes

## 0.2.0 beta (2026-12-18)

**Faster games**

- When the Xbox 360 cannot keep up, some games now get a slower emulated CPU, set to what the
  console can run. Their world still moves at the right pace, and they play at full speed.
- Donkey Kong Country Returns: the island map and level 1-1 at full speed. Super Mario Galaxy 2
  is faster too (its first town about 55% -> 65%). Both skip some of their pictures when the
  console falls behind; the game itself keeps its speed.
- Super Mario Sunshine: Delfino Plaza about 70% -> 88% (the game's drawing runs on a second
  emulated CPU; USA version).
- Games whose graphics are the slow part draw on a second Xbox 360 core when it helps (Metroid
  Prime, Paper Mario, Melee's Fountain of Dreams, Four Swords...).
- Movies: Battle Stadium D.O.N's intro and the Resident Evil 4 Bonus Disc's trailers much faster;
  Soulcalibur II's opening movie a little faster (#45).
- Also faster: F-Zero GX races (about 59% -> 81%), Wave Race: Blue Storm, Soulcalibur II's fights,
  Animal Crossing: City Folk (#1), Batman: The Brave and the
  Bold (#33), Metal Slug Anthology (#6), SpongeBob's Atlantis SquarePantis, Paper Mario, Xenoblade's
  battles, Star Wars Rogue Leader.

**Games that start or work now**

- Animal Crossing (Europe, #2).
- Metal Gear Solid: The Twin Snakes (#55), Eternal Darkness, Nicktoons: Battle for Volcano
  Island (#17), Monster House (#18), Barnyard (GameCube, #14), Taz: Wanted (#19), Soulcalibur II
  (#45: no more long black screen), Rayman 3 and Rayman Arena.
- Wii: Pandora's Tower (#39, #48), Klonoa (#49), Kirby's Return to Dream Land (#10, #34), Batman:
  The Brave and the Bold (#33), Metal Slug Anthology (no more console freeze, #6), SpongeBob's
  Globs of Doom (no more frozen pictures, #15), Animal Crossing: City Folk (#1).
- New Super Mario Bros. Wii: coins and ? blocks turn, short shakes are no longer lost (#26, #31).
- Graphics fixed in Resident Evil 4, Metroid Prime, Wave Race (black squares), Need for Speed:
  Underground 2, Monster House, Paper Mario's boat, Battle Stadium D.O.N, Pokémon Colosseum, Star
  Wars Rogue Leader and others.
- Games on several discs (Resident Evil 4, for example) are one entry in the list; the
  disc changes by itself when the game asks, or from the menu (**Change disc**).
- A game that cannot start now says why: a file that cannot be read, an incomplete copy, or a
  crash. If a game's start ends the emulator twice, the next start uses a safe mode.

**New settings**

- **CPU clock** (per game): Auto, or 100% down to 30% (#57).
- **Render frame skip**: Off, Auto or 1/2, for games whose graphics are the slow part.
- **Disc speed**: Fast, or Accurate (loading times as on a real console, #59).
- **Log**: Full, Errors only or Off (#47). No log is written by default.
- **Games list view**: Covers or List (#51). LB filters the list: All, GameCube or Wii.
- Wii controls: **Pointer mode** Relative or Absolute (#52), **Invert** for the pointer, and
  **Tilt** with a stick (the tilting platforms of New Super Mario Bros. Wii, #23, #60).
- The in-game menu shows whether each save state slot is **Saved** or **Empty**.

**Game files**

- Wii games in every format: `.iso`, `.wbfs` (also split), `.ciso`, `.gcz` and `.wia`, as well as
  `.rvz`. No need to convert your games any more (#5, #58).
- `.wia` images also work for GameCube games.
- `.zip` files over 4 GB, and Wii games inside a `.zip`: a big image is split in pieces the hard
  disk accepts when it is unzipped.

**Other fixes**

- The games list shows about 2 seconds sooner when HarissaCube starts (from the second start on).
- No more console freeze when a game's sound starts (some games), when a game is closed after
  Barnyard, or after Rayman's intro.
- If the console hangs while a game closes, the step is written to `cache\exit_trace.txt`.

**Good to know**

- The first time a new scene appears, some parts of it can be missing for a moment and show up
  little by little: the graphics it needs are being prepared. They are saved for each game, so the
  next time the scene appears complete at once. After an update, some may be prepared again once.

## 0.1.0 beta (2026-11-29)

The first public build of HarissaCube.

**GameCube**

- Games start without a BIOS (IPL): HarissaCube boots them itself and brings free replacement
  fonts.
- A recompiler translates the GameCube's PowerPC code for the Xbox 360's, and the graphics are drawn
  by the Xbox 360's GPU (TEV, lighting, fog, render-to-texture copies, z freeze...).
- Sound: the AX and Zelda microcodes; movies (THP) decoded natively.
- Memory card (16 Mbit, `MemoryCardA.raw`), save states, up to 4 controllers with rumble.
- Disc images: `.rvz` (recommended), `.iso` / `.gcm`, `.zip` (unzipped on the first start); `.ciso` and
  `.gcz` are read but less tested.

**Wii (early support)**

- Wii discs in `.rvz`, also split in two files for images over 4 GB.
- Wii Remotes emulated from the Xbox controllers: buttons, pointer, shake, Nunchuk, Classic
  Controller, Wii MotionPlus; the right accessory plugged in by itself for each game.
- Wii saves in the emulator's own Wii system memory (`nand` folder).
- To change the accessory (Nunchuk or Classic Controller), do it on the game's title screen: like on a
  Wii, many games keep the one they found there.

**Interface**

- Game list with box art (GameTDB), favourites, letter jump; 7 languages.
- Settings for all games or per game: graphics presets and effects (FXAA, sharpening, CRT,
  scanlines...), 4:3 / 16:9, picture size and position, controls per player, **30 FPS mode** for
  the games that have one.
- In-game menu (BACK): save / load state, settings, reset, back to the list.
- A message when a newer release is out.

**Known issues**

- Many 3D games run below full speed in their heaviest scenes: see [COMPATIBILITY.md](COMPATIBILITY.md).
- New scenes can stutter the first time (shaders compiled, code translated).
- Wii motion controls are approximations; some Wii games do not start yet.
