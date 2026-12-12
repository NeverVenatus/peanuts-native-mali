# PORT_PROGRESS — Dragon's Dogma: Dark Arisen → Android (Mali-G720)

Base: `Elphari97/peanuts-native-mali` (MaliPeanutGPT)  
Rama: `feat/ddda-mali-g720`  
Ruta: `C:\ddda-port\peanuts-native-mali`  
Assets: `C:\ddda-assets\` (fuera de Git)

Última actualización: 2026-12-11 (HyperOS 4 / Android 17)

---

## Resumen ejecutivo

- Bring-up 1.0.0 `DEB6B520BB1E0352` completo hasta prólogo 3D; banda negra cerrada (`d4bf095`).
- **Android 17**: mismo r49p1 (build hash nuevo); sin placed/fd_alias; native_clip=0 → **CLIP_EMU=1** default.
- **Blindaje**: backup auto saves; modo offline HLE + skip Updater en APK `.ddda`.
- **Perf**: FPS30 fresco (~32 °C); GPU busy p50 ~24–25 ms; TBDR store_dont_care bloqueado por classic RP Mali; skinning 768x64 abierto; subgroups toolchain 64-lane.
- `MEM_FILEBACK` medido y **rechazado** en este dispositivo (11 GiB).
- **Etapa 1B (PC, sin ADB)**: motor y launcher listos en un APK debug limpio: alfa BC->ASTC de 2 planos para la Quimera, escalas 0.65x/0.85x, limite FPS por `mMaxFps` (estatico), selector de pantalla y color, interruptores experimentales OFF con guard de arranque (`AHB_ALIAS`, `UB_PARTIAL`, `KEEP_RTVIEW`, `TEX_MEMO_WAYS`, `COMPILER_BG_CORES`). Todo pendiente de validacion en el telefono; `LOAD_DC` y `SKIP_CS_GMEM32` descartados. Ver `dm/games/010032C00AC58000/README.md`.
- **Etapa 1 (2026-12-12)**: bootstrap = seed (`env-seed-<id>.txt`), las prefs del launcher ganan; perfil Mali por `recommend gpu.vendor=0x13b5`. Límite FPS 1.0.0: candidato `[main+0x2328a90]+0x504c` **descartado** en run real (`docs/ddda_fps_cheats.md`). Pendiente: aspect/brillo, fix Quimera. Informe: `docs/MORNING_REPORT_STAGE1.md`.

---

## Checklist

| Requisito | Estado |
|---|---|
| HyperOS 4 / Android 17 smoke | **OK** |
| Memory limiter | **disabled** |
| Save backup auto | **OK** (`save_backups/latest`) |
| Offline / local | **OK** (`DM_OFFLINE=1` + skip Updater) |
| CLIP_EMU default | **ON** |
| PN_AUDIO_FOLLOW | **0** (sin deriva) |
| MEM_FILEBACK | **OFF** (A/B negativo) |
| APK limpio | `@0ce3ca1` |

Detalle: `docs/MORNING_REPORT.md`, `docs/ddda_fps_cheats.md`.
