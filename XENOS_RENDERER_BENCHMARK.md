# Xenos Renderer Telemetry and A/B Benchmark

KixCube360 exposes renderer counters so changes can be measured on the same Xbox 360 rather than judged from source code alone.

## On-screen FPS and renderer information

Open **Settings → Show FPS** while browsing or in the emulator settings.

- **Off** — hide the overlay.
- **FPS Only** — show the emulated frame rate.
- **FPS + CPU** — show FPS, emulation speed, CPU use and memory.
- **FPS All** — also show VI output resolution plus Xenos renderer activity.

The FPS All overlay reports the most recent telemetry interval:

- **Xenos draws / DC** — emulated GX draw callbacks and Direct3D draw calls submitted by the Xenos backend.
- **Texture hit / miss** — lookups in the normal texture cache. EFB-copy and pre-copy hits remain separately represented by the existing EFB-copy counter.
- **Fast** — cache hits served by the last-entry lookup without searching the `std::map`.
- **Submit** — CPU-side time spent in the renderer's Direct3D draw submission path.
- **Bind** — time in texture binding and sampler setup.
- **Decode** — time spent decoding and uploading texture levels.
- **Present** — time spent inside the Direct3D `Present` call; this is a wait/stall proxy, not a hardware GPU timestamp.

The optional **Settings → Debug Mode** panel gives a more detailed view, including the texture-cache hit rate, live cache entries, refreshes, updates and evictions.

## Compare the texture lookup optimization

The fast last-entry cache is enabled by default. It is deliberately switchable for an A/B comparison:

- `texcachefast=0` — baseline lookup path (always use the normal ordered-map lookup).
- `texcachefast=1` — optimized path (reuse the most recently resolved texture entry when the key matches).

Set the key in `game:\\harissacube.ini` and restart KixCube360 before each run. The current config file name is retained for compatibility with existing installations.

### Repeatable test procedure

1. Use the same console, game dump and region, per-game settings, resolution, save state and in-game camera/scene for both runs.
2. Let the game run long enough to warm its shader cache. Do not compare a cold-shader first run against a warm-shader second run.
3. Run the same scene with `texcachefast=0`, record at least 30 seconds of telemetry, then repeat with `texcachefast=1`.
4. Compare average FPS / speed, draws and Direct3D calls, texture hits/misses/fast hits, texture binding %, decode %, draw submit %, and Present %.
5. Repeat each run at least twice and compare the median rather than a single short sample.

For detailed `[perf]` lines, set **Settings → Log → Full** and inspect `harissacube.log` after the session.

## Reading the timing values correctly

The counters are interval samples (normally about one second) and are reset after collection. The renderer uses the Xbox 360 time base to measure CPU-side work. **Present % is time spent in the XDK Direct3D Present call, not a precise measure of GPU execution.** The existing per-draw GPU diagnostic uses a blocking GPU-idle wait and is intended only for targeted debugging; it should not be used for normal FPS comparisons.

No FPS gain is guaranteed by the source change alone. A valid before/after result requires running both settings on the same RGH/JTAG console and game scene.
