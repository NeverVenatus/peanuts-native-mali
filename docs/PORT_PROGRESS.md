# PORT_PROGRESS — Dragon's Dogma: Dark Arisen → Android (Mali-G720)

Repositorio: `NeverVenatus/peanuts-native-mali` (MaliPeanutGPT, público: MaliUpdater lee sus Releases sin token; `Elphari97/...` queda como referencia, remoto `elphari`)  
Rama: `feat/base-0.2.1-mali` (Thin Fork sobre upstream `v0.2.1-1`; respaldo: `feat/ddda-mali-g720` @ `2046437`)  
Ruta: `C:\ddda-port\peanuts-native-mali`  
Assets: `C:\ddda-assets\` (fuera de Git)

Última actualización: 2026-12-12 (migración Thin Fork 0.2.1; teléfono: HyperOS 4 / Android 17)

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

## Migración Thin Fork sobre `igawa6/peanuts-native` v0.2.1-1 (2026-12-12, 100 % PC, sin ADB)

Rama `feat/base-0.2.1-mali` (desde el tag exacto `v0.2.1-1`). `feat/ddda-mali-g720` @ `2046437` queda como respaldo y fuente. Guía completa: `docs/THIN_FORK_GUIDE.md`.

**Mapa de archivos propios y líneas tocadas en upstream** (detalle por archivo en la guía, sección 2):

| Zona | Archivos | Líneas |
|---|---|---|
| Propio nativo `dm/mali_ext/` | 36 | ~8 360 |
| Propio Java `android/app/src/mali_ext/` (+ prueba JVM) | 5 | ~750 |
| Propio build: `mali_ext.gradle`, `mali_ext.cmake`, `MALI_REVISION`, `UPSTREAM_VERSION` | 4 | — |
| Perfil `dm/games/010032C00AC58000/` | 5 | ~63 900 (tablas de shaders) |
| Upstream con ganchos `[MALI-EXT]` de 1–3 líneas (MainActivity, GameActivity, GameSettings, AndroidManifest, build.gradle, CMakeLists, hle_fpslock, fpslocker_rows, crash, hle_net, loader, hle_nvn…) | ~25 | +260 / −30 aprox. |
| Upstream con **ediciones grandes en el sitio** (`vka_tex.c` +2091, `vka_selftest.c` +1621, `vka_spvpatch.c` +1184, `vka_mem.c` +1044, `vka_present_sgsr.h` +881/−816, `vka_exec.c`, `vka_shader.c`, `vka_draw.c`, `vka_readiness.c`, `vka_framegen.c`, `vka_present.c`, `vka_dev.c`, `vka.h`, `vka_fd_alias.h`, `vka_pso.c`) | 15 | ~9 300 / ~1 400 |

Las ediciones grandes en `dm/gfx/vk_android/` **no** son ganchos finos: ahí caerán los conflictos de cada sincronización.

**Etapa 2: qué llega gratis con 0.2.1 y qué sigue pendiente**

- Gratis (no se duplica): StickFloat, cámara SWIPE, botones combo, `.pnc`, SaveGuard, limpieza Metal/iOS.
- Pendiente: ZL/ZR pegajosos, Save Slots 1–5, prototipo ligero de MEMC.
- Aparcado (en `.mali-dev/parked/`, fuera de Git): UI Java de ZeroFG (el nativo sí está fusionado), overlay de bootstrap, iconos de marca, afinidad de CPU / monitor de energía, arreglo del relleno negro de vídeo.
- No portado a propósito: `SKIP_CS_GMEM32`, `DM_VK_MALI_LOAD_DC`, losa AHB.

**Automatización**: `ci-build.yml` (pruebas + APK ligero como artefacto), `upstream-sync.yml` (diario: rama `sync/upstream-<tag>`, pruebas, APK firmado, PR, pre-release; con conflicto, Issue `upstream-sync`), `mali-build-apk.yml` (reutilizable). Actualizador en la app: `MaliUpdater`.

**Configurar firma y actualizador (4 pasos)**

1. `MALI_UPDATE_REPO`: lo fija el CI; en local `-PnxMaliUpdateRepo=owner/repo` (vacío = actualizador apagado).
2. Settings → Actions → General: permisos «Read and write» + «Allow GitHub Actions to create and approve pull requests»; desactivar los workflows heredados de upstream.
3. Secrets: `SIGNING_KEYSTORE_BASE64`, `SIGNING_STORE_PASS`, `SIGNING_KEY_ALIAS`, `SIGNING_KEY_PASS` (opcionales; sin ellos, clave debug del runner).
4. Usar como keystore el mismo con el que se firmó la instalación del teléfono (p. ej. `~/.android/debug.keystore`), o el actualizador no podrá instalar encima.

Estado: APK debug y release firmado compilan sobre 0.2.1 (0 errores Gradle, ARM64 nativo incluido); suites `test_docs`, `test_env_switches`, `test_advanced_settings`, `test_android_recommend`, `test_mali_update` y `recommend.py` en verde.
Sin verificar en este entorno: pruebas C del host (`make` no existe en Windows) y cualquier ejecución en teléfono.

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
