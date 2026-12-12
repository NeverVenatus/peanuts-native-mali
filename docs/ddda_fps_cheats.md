# DDDA engine FPS cheats (1.0.0 base)

**Active build:** `DEB6B520BB1E0352` (`main=deb6b520bb1e0352eaae90aac407fe08`, CNMT v0 / display 1.0.0).  
**v1.0.1** (`010032C00AC58800` / `2CDB9B9D70010E88` / v65536) was **not** present under `C:\ddda-assets\` (only the cartridge XCI base). Do not use 1.0.1 offsets on this dump.

## Host pacing (default — overnight winner)

Bootstrap + `game.tsv`:

- `DM_FPS_TARGET=30`
- `DM_FPS_LIMIT=30` (required for ADPF **33.33 ms**; target alone can leave window/ADPF at 60 if Prefs cap is 60)
- `fps_limit 30` / `fps_limit_max 60` / `present_interval game`

Measured: battery **32–34 °C** vs ~42 °C when chasing 60 with ADPF 16.67 ms. Engine already sits near 30 fps in 3D (GPU busy p50 ~23–25 ms).

Also set launcher **Frame rate cap = 30** so Prefs do not fight the env on next cold start.

## Atmosphere cheats layout (Peanuts)

Place files at:

```
<app files>/cheats/deb6b520bb1e0352.txt
```

(or Atmosphère tree under `DM_CHEATS` / `DM_ROOT/cheats`). First 16 hex digits of the build ID, lowercase. See `docs/reference/cheats.md` and `hle_cheats.c`.

## Known 1.0.1 tip (NOT for this dump)

Community tip for **v1.0.1** only: `main+0x024924D8` → object `+0x504C` float (`30.0f`=`41F00000`, `40.0f`=`42200000`, `60.0f`=`42700000`).

## 1.0.0 research status

NSO segments (this extract):

| Seg | file off | mem off | size |
|---|---|---|---|
| text | `0x101` | `0x0` | `0x1592420` |
| rodata | `0xbadc0d` | `0x1593000` | `0x8ec90c` |
| data | `0xf3cce4` | `0x1e80000` | `0x3c4738` |

`fps_target.py` is for Intelligent Systems engines (int32 field + 60/target step) — **does not** match MT Framework float limiter. (The earlier note that a `FrameRate` string sits at `0x1796504` was wrong: that address is a relocation table; the real strings are `FrameRateMode` @ `0x1b62448` etc.) **No verified write address for 1.0.0 yet** — do not ship an enabled 40/60 cheat until a pointer chain is confirmed in a live session.

### Stage 1 findings (2026-12-12) — candidate `[main+0x2328a90]+0x504c` REJECTED

- `DM_FPS_SCAN` (research aid in `dm/host/hle_fpslock.c`, `docs/env_switches.tsv`) scanned main's data/bss globals and their objects (depth 1) for a `30.0f` field and then the heap. The 1.0.1 equivalent `+0x504c` of the object in global `main+0x2328a90` read `30.0f` in gameplay.
- A live run with `DM_FPS_TARGET=60 DM_FPS_LIMIT=60` and a temporary lock row writing 60.0f there (log `logs/device_logs/20261212-004137`, local) showed the field changing on its own between host writes (10, 50, 25, 24, 37), and gameplay stayed at 29.7 fps with GPU busy p50 5–23 ms (so GPU headroom existed). It is a live frame-rate figure, not the cap. No crash, no logic speed-up; the row was removed.
- The generic object with a per-unit `30/60` float at `+0x168` (~115 classes) was also discarded (per-unit field, not global).
- Next step (needs a debugger or an Atmosphère-style pointer chain for BID `DEB6B520BB1E0352`): find the reader of the frame limiter (compare the 1.0.1 function that reads `[main+0x024924D8]+0x504C` with `nso_fnmap.py` against 1.0.0, and `nvnWindowSetPresentInterval` call sites).

### Stage 1B (2026-12-12, static, unconfirmed on a device)

`docs/UPSTREAM_AUDIT.md` section 6 resolved the MT Framework time manager of 1.0.0 by disassembly: its constructor (`main+0x121f590`) stores the object at `[main+0x24a6840]`; `+0x48` mFps (60.0f, read as a float by 127 sites: never written here), `+0x4c` mMaxFps (the limiter), `+0x54` mActualFps, `+0x78` a frame-time scale. `hle_fpslock.c` now has a `MT Framework mMaxFps` row for BID `DEB6B520BB1E0352` (it writes only `+0x4c`, never `+0x48`) and the launcher passes `DM_FPS_TARGET` with `DM_FPS_LIMIT` for rates above 30. First phone run: set 40 or 60, read the `DDDA probe` lines (`DM_FPS_SCAN=1`) before and after: `mMaxFps` must read 30 and change to the target, and `mFps` must stay 60. If the field is not a plain cap (logic speeds up, or the value drifts like the rejected `+0x504c`), remove the row.

## Profiles (manual)

| Profile | Host | Engine cheat | When |
|---|---|---|---|
| 1 Stable/cool (**default**) | `DM_FPS_TARGET=30` + `DM_FPS_LIMIT=30` | none | Always — overnight pick |
| 2 Native 40 @ 120 Hz | `DM_FPS_TARGET=40` (host may reject; prefer LIMIT) + cheat `40.0f` | write once address known | Only if GPU busy p50 ≲ 20 ms (**not met**: ~23–25 ms) |
| 3 30 + LSFG 2× | `DM_FPS_TARGET=30` + `DM_LSFG=1` | none | Only with real GPU margin (p50 ≲ 18 ms) — **not met** |

Optional cooler render (launcher, not bootstrap pins): Resolution scale **0.75×** + Upscaler **SGSR1** (~−1–2 ms GPU busy).

Quimera clip glitch: try Extra env `DM_VK_MALI_CLIP_EMU=1` (native_clip=0 on G720); overnight run had no FPS cost but no chimera on screen — leave off until visual A/B.
