<p align="center">
  <img src="assets/paner-source.png" width="820" alt="Ryvo Tool v1.1.10 banner">
</p>

# Ryvo Tool v1.1.10

Graphics + input + network latency tuning for BlueStacks (Free Fire),
packaged as a `dinput8.dll` proxy. Developed by **tx14**.

- GitHub: https://github.com/tx-14
- Discord: https://discord.gg/gXu2uyXFx

> A from-scratch rebuild of the emulator "graphics reduction" idea:
> forward the real system `dinput8.dll` and hook OpenGL to cut rendering
> cost (higher FPS, less distortion) while stabilizing mouse aim and
> trimming host-socket latency.

## Features (v1.1.10)

- **dinput8 proxy** — loads the real `%SystemRoot%\System32\dinput8.dll`
  and forwards all six exports.
- **Selective LOD bias** (applied once per texture at creation):
  - `min(w,h) >= LargeTexSize` → `BiasLarge` (default 2.00)
  - `min(w,h) >= MinTexSize` → `Bias` (default 1.50)
  - smaller (UI/HUD/fonts/icons) → `UIBias` (default 0 = sharp)
  - hooked entry points: `glTexImage2D`, `glCompressedTexImage2D`,
    `glTexStorage2D` (incl. runtime-resolved via `wglGetProcAddress`).
- **MSAA completely off** — legacy `GL_MULTISAMPLE` blocked and forced off,
  plus multisample renderbuffer/texture allocations clamped to 1 sample
  (`glRenderbufferStorageMultisample[EXT]`, `glTexImage2DMultisample[Array]`).
- Anisotropic filtering clamped to 1x, trilinear → bilinear mips,
  dither/polygon/line/point smoothing off.
- Fog & lighting kept **on** by default (keeps scene depth/colors).
- **Mouse input stabilizer** (legitimate, symmetric X/Y delta filter) —
  BlueStacks aims via polled `GetCursorPos` (qwindows), `WM_MOUSEMOVE`
  and possibly Raw Input; all three paths are filtered before they become
  touch swipes: spike clamp → deadzone → EMA smoothing, with snap on
  teleports/pointer-lock warps and resync after idle. No aim assist,
  no recoil logic, no target tracking. `Enabled=0` = perfect pass-through.
- **Network latency trim** (opt-in, shipped disabled via `[network] Enabled=0`) — when enabled, `TCP_NODELAY` attempted on host-process sockets
  after connect (small packets are not held by Nagle) plus 1 ms timer
  resolution (`timeBeginPeriod(1)`). Counters log while enabled; the log shows how
  many sockets actually accepted `TCP_NODELAY` (BlueStacks' engine sockets
  reject it in testing, so expect `nodelayApplied` to stay 0 there — the
  feature is a harmless no-op on such sockets; only TCP stream sockets are ever set — UDP sockets are skipped by design (TCP_NODELAY is invalid there, `setsockopt` err 10022) and pending nonblocking TCP connects are retried on first send, so `nodelayApplied` now counts real applications while `nodelaySkippedNonTcp` counts UDP skips. BlueStacks carries game traffic mostly over UDP, so this toggle does not change in-game ping by itself). Payloads are never modified
  or delayed; only connection/send counters are logged. Physical ping to the
  game server cannot go below the route RTT — this removes added
  jitter/delay only (timer resolution + reduced render/CPU load). DNS handling validates the emulator CONF's current resolver on every launch and keeps it while it answers (IPv6 literals are never overwritten); only a dead/missing resolver is replaced, and only by a measured-working one — no unmeasured forced fallback is ever persisted, and BlueStacks' `dns_server2` fallback is left untouched.
- **Adaptive bias governor** (opt-in, shipped off) — raises the
  effective world/large LOD bias in +0.25 debounced steps while fps is below
  `AdaptiveMinFps` (up to `AdaptiveMaxBias`) and eases it back when fps
  recovers; UI textures are never touched.
- **Time-weighted smoothing + calibration gains** — EMA weight adapts to
  the real time between input events (`dt`), and `HGain`/`VGain` provide
  static per-axis calibration (default 1.0 = neutral).
- **Low-latency input mode** (`LowLatency`) — effective smoothing forced
  to 0 for fastest pickup, input-calling threads raised to AboveNormal
  once, and background INI/window scans throttled.
- **Hot-reload config** — editing `tx14Graphico.ini` applies within
  ~0.5–2 s without restarting the emulator (timer toggle included).
- **Session summary** — on normal emulator exit the DLL writes
  `tx14_session_stats.json` (avg/max fps, swaps, texture and MSAA totals)
  next to `HD-Player.exe` for before/after comparisons.
- **Smart installer** — `install.ps1` detects the emulator architecture,
  backs up existing files, verifies the copied DLL hash, and can uninstall.
- Live counters in `XAdyoGraphico.log` every `StatsSec` seconds:
  fps/swaps, textures per tier, `msaaSeen/msaaClamped`, input filters,
  `net:` connects/sends/small sends/nodelay applied, max frame gap.

## Choose your download

Two builds of the same `dinput8.dll` ship in each release — identical code
and features, different tuning in `tx14Graphico.ini`:

| Download | For which device? | Tuning |
|---|---|---|
| `ryvo-tool-v1.1.10-x64-OpenGL-Standard-Bluestacks5.zip` (**standard**) | Weak devices: integrated Intel HD/UHD, old entry GPUs (e.g. GT 730 / GeForce 210), ~8 GB RAM | `Bias=1.50`, `BiasLarge=2.00`, adaptive governor off (constant detail), MSAA clamped off, aniso clamped to 1x, cheap mips — balanced FPS/quality |
| `ryvo-tool-v1.1.10-x64-OpenGL-StrongPC-DiscreteGPU.zip` (**strong**) | Powerful devices: modern dedicated GPU (GTX 1650 / RTX / RX 5500 or better), 16 GB+ RAM | `Bias=1.0`, `BiasLarge=1.5`, `MinTexSize=256`, aniso & trilinear kept, MSAA left to the game — near-original quality with the input/network trims |

Both zips contain the same `dinput8.dll` binary; only the bundled
`tx14Graphico.ini` tuning differs (`variants/strong-pc/tx14Graphico.ini`
holds the strong preset in this repository).

## Install

1. Close BlueStacks completely.
2. Copy `dinput8.dll` and `tx14Graphico.ini` next to `HD-Player.exe`
   (e.g. `C:\Program Files\BlueStacks_msi5\`) — **never** into `System32`.
3. Start BlueStacks. Config hot-reloads when the INI changes on disk.
4. Log file: `XAdyoGraphico.log` next to the DLL.

## Compatibility — which download?

| Package | Architecture | Renderer | Config | Notes |
|---|---|---|---|---|
| `ryvo-tool-v1.1.10-x64-OpenGL-Standard-Bluestacks5.zip` | **64-bit** | OpenGL (AGA/GL) | Standard (`Bias=1.50`, adaptive off) | Default for BlueStacks 5 Pie64 on 64-bit Windows |
| `ryvo-tool-v1.1.10-x86-32bit-OpenGL-Standard.zip` | **32-bit (x86)** | OpenGL | Standard | For 32-bit apps/BlueStacks 32-bit only — **never** mix architectures (`0xc000007b`) |
| `ryvo-tool-v1.1.10-x64-DirectX-Vulkan-InputNetwork.zip` | 64-bit | DirectX / Vulkan modes | Standard | Same DLL: input + network features work in every mode; **OpenGL graphics features are inactive** under DX/Vulkan (use OpenGL mode for full effect) |
| `ryvo-tool-v1.1.10-x64-OpenGL-StrongPC-DiscreteGPU.zip` | 64-bit | OpenGL | **Strong preset** (`Bias=1.0`, MSAA/aniso kept) | Same DLL, quality-first INI for discrete GPUs (≥4 GB VRAM, 16 GB+ RAM) |

All packages contain `dinput8.dll` + `tx14Graphico.ini`. The DLL file
name itself never changes (the proxy must be named `dinput8.dll`).

## Config

### `[graphics]`
| Key | Default | Meaning |
|---|---|---|
| `Bias` | `1.50` | LOD bias for world textures |
| `BiasLarge` | `2.00` | LOD bias for huge textures (≥ `LargeTexSize`) |
| `LargeTexSize` | `768` | min side for the large tier |
| `MinTexSize` | `256` | min side for the world tier |
| `UIBias` | `0.0` | LOD bias for UI textures (0 = sharp) |
| `DisableMsaaClamp` | `1` | clamp multisample allocations to 1 sample |
| `Adaptive` | `0` | adaptive bias governor, opt-in (raise bias when fps is low; shipped off so detail stays constant) |
| `AdaptiveMinFps` | `50` | fps threshold for the governor |
| `AdaptiveMaxBias` | `2.25` | ceiling for world-tier effective bias |
| `DisableMultisample` | `1` | block legacy `GL_MULTISAMPLE` |
| `DisableAniso` | `1` | clamp anisotropic filtering to 1x |
| `CheapMips` | `1` | trilinear → bilinear mips |
| `DisableDither` / `DisableSmoothing` | `1` / `1` | state blocks (forced off) |
| `DisableFog` / `DisableLighting` | `0` / `0` | keep scene depth (1 = block) |
| `Nearest` | `0` | force `GL_NEAREST` (normally off) |
| `SamplerBias` | `1` | also bias sampler objects (shipped enabled; set 0 to disable) |
| `StatsSec` | `15` | seconds between stats lines |

### `[input]`
| Key | Default | Meaning |
|---|---|---|
| `Enabled` | `1` | master switch (0 = pass-through) |
| `Deadzone` | `0` | per-axis deltas ≤ this accumulate with residual carry instead of being discarded (counts; held events emit later) |
| `Smooth` | `0.03` | EMA smoothing 0..0.95 (higher = smoother, more lag; forced 0 under LowLatency) |
| `HGain` / `VGain` | `1.0` / `1.0` | per-axis calibration gains (1.0 = neutral) |
| `LowLatency` | `0` | fastest pickup: no smoothing delay, AboveNormal input threads, throttled background scans (opt-in) |
| `SpikeClamp` | `0` | clamp single-event deltas to ±this (0 = off) |
| `CursorFilter` | `1` | filter `GetCursorPos` polls (qwindows only) |
| `WmFilter` | `1` | filter `WM_MOUSEMOVE` |
| `CursorSnap` | `400` | jump (px) that snaps reported = real |
| `CursorResyncMs` | `600` | idle ms after which the next poll snaps to real |
| `LogStats` | `1` | input counters in the log |

### `[network]`
| Key | Default | Meaning |
|---|---|---|
| `Enabled` | `0` | install network hooks (NoDelay+counters); timer is controlled by `TimerRes` alone |
| `NoDelay` | `0` | `TCP_NODELAY` after connect (shipped off; GUI Ping toggle enables) |
| `TimerRes` | `0` | `timeBeginPeriod(1)` while loaded (shipped off) |
| `PriorityBoost` | `0` | also raise process priority to High |
| `LogStats` | `1` | `net:` counters in the log |

Presets: Balanced (defaults above) · Performance gain (`Bias=3.0`,
`BiasLarge=3.5`) · Quality (`Bias=1.75`, `BiasLarge=2.25`,
`DisableMsaaClamp=0`) · Strong PC zip (quality-first INI).

## Build

Uses a portable w64devkit (MinGW) toolchain. Point the scripts at it with
`-ToolchainRoot` or `$env:RYVO_TOOLCHAIN` (otherwise common
`%TEMP%\opencode\toolchain` layouts are auto-detected). MinHook 1.3.3 is
vendored under `third_party\minhook` (override with `-MinHookRoot` /
`$env:RYVO_MINHOOK`):

```
powershell -ExecutionPolicy Bypass -File build.ps1        (x64)
powershell -ExecutionPolicy Bypass -File build-x86.ps1    (x86)
```

Output: `dinput8.dll` (x64, version info 1.1.10.0 embedded);
`build32\dinput8.dll` for x86.

Tests: `test\build-tests.ps1` builds all harnesses (`-RunPure` also runs
the pure ones). `test\gltest.exe [path-to-dll]` is the WGL harness
(selective bias tiers, aniso clamp, mip downgrade, dither/fog state,
MSAA clamp 4→1, TCP_NODELAY vs the INI beside the DLL); default DLL path
is `..\dinput8.dll` relative to the test executable.

Release zips: build both architectures, then
`powershell -ExecutionPolicy Bypass -File package.ps1` (verifies embedded
versions, one Setup template, per-variant substitution).

## Safety

- **Unsigned** injected DLL — antivirus/anti-cheat may flag it.
- Modifying a game/emulator may violate terms of service and lead to bans.
  Test on a non-critical account first and keep backups.
- No network payloads are altered; the DLL only reads its INI and appends
  a log file. Winsock hooks only count traffic and set `TCP_NODELAY`.

## Author

**tx14** — GitHub: https://github.com/tx-14 · Discord: https://discord.gg/gXu2uyXFx

License: MIT (see `LICENSE`).
