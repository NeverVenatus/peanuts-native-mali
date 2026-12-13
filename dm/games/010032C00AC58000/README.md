# Dragon's Dogma: Dark Arisen (`010032C00AC58000`)

Capcom MT Framework on Switch. Port target: Xiaomi Dimensity 8400 / **Mali-G720** stock Vulkan.

## Extract (2026-12-09)

| Field | Value |
|---|---|
| Title ID | `010032C00AC58000` |
| Display version | `1.0.0` (CNMT Application v0; cartridge base) |
| `main` Build ID | `deb6b520bb1e0352eaae90aac407fe08` |
| `sdk` | `e29be8ad6778527aa248310d0c71a8a5` |
| `rtld` | `09aa0f157b8cf44df373510612a0452a` |
| `subsdk0` | `b2bfdeddd143de2d821031fe668d097b` |
| `.arc` / loose `.spk` | 8528 / 0 (all ARC v7) |
| `shader_split` | **31902** shaders (15951 PS + 15951 VS) |

59 `wp/w2/*.arc` members failed zlib decompress (`incorrect header check`); headers still ARC v7 — core left unchanged.

## Mali-G720 flags (required)

```
DM_VK_MALI_STAGING=1
DM_VK_MALI_BC_DECODE=2
DM_VK_MALI_TEX_OUTPUT=1
```

Ship via Extra environment or `Android/data/dev.nxnative.peanutmali.ddda/files/env-010032C00AC58000.txt`.  
`game.tsv` options cover staging and ASTC output (`=1` only); BC decode `=2` must stay in the env file.

## Stage 1B switches (PC-built, to validate on the phone)

All of these are launcher switches (Settings › Advanced for DDDA) and default OFF; the launcher's boot guard turns the experimental ones off after two starts that do not reach 15 s. Sources and evidence: [`docs/UPSTREAM_AUDIT.md`](../../../docs/UPSTREAM_AUDIT.md).

| Switch | What it does | Fallback |
|---|---|---|
| `DM_VK_MALI_ASTC_ALPHA2P=1` / `DM_VK_MALI_ASTC_SKIP_ALPHA=1` | BC1/2/3/7 with alpha: ASTC with two weight planes (colour / alpha), or keep them RGBA8 (the Chimera's neck and mane) | the legacy single plane |
| `DM_VK_MALI_AHB_ALIAS=1` | guest pool parts as AHardwareBuffer dmabuf aliases (zero-copy) instead of the staging copies; exclusive with `DM_VK_MALI_STAGING` | a failed probe logs why and staging stays |
| `DM_VK_MALI_AHB_PROBE=1` | readiness report adds the read-only AHB alias probe (`memory.ahbAlias*`) | none (diagnostic) |
| `DM_VK_EXP_UB_PARTIAL=1` | deferred uniform updates keep only the bytes the shader reads | whole range |
| `DM_VK_MALI_KEEP_RTVIEW=1` | Arm erratum 3786926: render-target views are never destroyed (handles not recycled) | destroy all views |
| `DM_VK_TEX_MEMO_WAYS=2/4` | set-associative texture view memo | direct-mapped (1) |
| `DM_VK_COMPILER_BG_CORES=1/2` | shader / pipeline compiler threads off the prime core | system placement |

Not ported on purpose: `DM_VK_SKIP_CS_GMEM32` (skips compute passes: forbidden by the port rules) and `DM_VK_MALI_LOAD_DC` (turns `LOAD_OP_LOAD` into `DONT_CARE` for any 3-vertex draw: the triangle's geometry is shader-made and not known on the host, so "covers the whole target" cannot be proven; the viewport / scissor / blend checks alone do not make it safe).

Frame cap and screen (static analysis of 1.0.0, not yet confirmed on a device): `[main+0x24a6840]+0x4C` mMaxFps (row `MT Framework mMaxFps` in `hle_fpslock.c`, needs `DM_FPS_TARGET`; the launcher sets it for rates above 30), `DM_FPS_SCAN=1` logs `+0x48/+0x4c/+0x54/+0x78` of that object and the camera aspect `[[main+0x24a6828]+0xdb8]`, and the Screen selector (16:9 / soft zoom / Ultrawide 20:9 3D, experimental) logs that field's original value before writing it.

## Phone layout

Logs: `…/files/logs/<titleId>-*.log` (Share log works without ADB).

<!-- temporary -->
