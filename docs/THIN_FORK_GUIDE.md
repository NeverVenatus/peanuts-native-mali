# THIN_FORK_GUIDE — MaliPeanutGPT sobre `igawa6/peanuts-native`

Esta rama (`feat/base-0.2.1-mali`) es un **Thin Fork**: el código de upstream se queda tal cual y lo nuestro vive en carpetas propias, enganchado con líneas
`// [MALI-EXT]`. Así cada versión nueva de upstream se fusiona con pocos o ningún conflicto.

- Base: upstream `v0.2.1-1` (commit `8d8214e`), anotada en `UPSTREAM_VERSION`.
- Versión de la app: `<upstream>-mali.<rev>` (`0.2.1-mali.1`), con `MALI_REVISION` (1–2 dígitos) en la raíz. `versionCode` = `100000000 + X·10^7 + Y·10^5 + Z·10^2 + rev`
  (el offset `1e8` evita que Android rechace la instalación como *downgrade* sobre builds anteriores del fork).
- `applicationId`: `dev.nxnative.peanutmali.ddda` (o `-PnxFullPackageId=...`): instala encima del que ya está en el teléfono y conserva saves y packs.
- Respaldo intacto: `feat/ddda-mali-g720` @ `2046437` no se toca.

## 1. Archivos propios (cero conflictos con upstream)

| Ruta | Contenido | Archivos / líneas |
|---|---|---|
| `dm/mali_ext/` | Nativo Mali: decodificación BCn/ASTC en GPU (`vka_bc_*`, `vka_astc_gpu.*`, `astc_ref_dec.*`, `astc_spv/`, `bcn_spv/`), alias BCn, `vka_ubuse.h`, gradación (`vka_present_grade.h`, `grade/`), breadcrumbs Vulkan (`vka_crumb.*`), ZeroFG (`vka_zerofg.*`), shaders `selftest/rt_*`, sondas DDDA (`hle_ddda_probe.inc`) | 36 / ~8 360 |
| `android/app/src/mali_ext/java/dev/nxnative/android/` | `DddaOptions` (pantalla, gradación, alfa de textura, interruptores experimentales, guarda anti-bootloop), `MaliUpdater`, `MaliUpdateLogic`, `MaliFileProvider` (mismo paquete que el launcher para llegar a lo package-private) | 4 / ~670 |
| `android/app/src/mali_ext/jvmtest/` | Prueba JVM de `MaliUpdateLogic` (la lanza `dm/tools/tests/test_mali_update.py`) | 1 / 79 |
| `android/app/mali_ext.gradle` | `applicationId`, `versionName/Code`, `BuildConfig.MALI_UPDATE_REPO`, srcDir Java extra | 1 |
| `android/host/mali_ext.cmake` | Fuentes y defines de `dm/mali_ext/` (`MALI_EXT_INCLUDES`, `NX_ZEROFG`) | 1 |
| `dm/games/010032C00AC58000/` | Perfil DDDA (`game.tsv`, `fps_lock`, `recommend`, README, tablas de shaders) | 5 |
| `.cursor/rules/`, `docs/PORT_PROGRESS.md`, `docs/UPSTREAM_AUDIT.md`, `docs/ddda_fps_cheats.md`, `docs/THIN_FORK_GUIDE.md` | Reglas del agente y bitácora | — |
| `scripts/deploy_ddda_adb.py`, `scripts/ci_*.py`, `dm/tools/astc_alpha_model.py` | Despliegue por USB (con copia automática de saves a `C:\ddda-assets\save_backups\latest\`), guardas de CI, modelo ASTC | — |
| `.github/workflows/ci-build.yml`, `mali-build-apk.yml`, `upstream-sync.yml` | CI, compilación del APK y sincronización con upstream | 3 |
| `UPSTREAM_VERSION`, `MALI_REVISION` | Versión base y revisión propia | 2 |

## 2. Archivos de upstream que tocamos

Cifras `+añadidas / −quitadas` frente a `v0.2.1-1` (regenerar con `git diff --numstat --diff-filter=M v0.2.1-1`).

**A. Ganchos de 1–3 líneas con `// [MALI-EXT]`** (lo que pide la arquitectura):

| Archivo | + / − |
|---|---|
| `android/app/src/main/java/dev/nxnative/android/MainActivity.java` | 5 / 1 |
| `android/app/src/main/java/dev/nxnative/android/GameActivity.java` | 4 / 1 |
| `android/app/src/main/java/dev/nxnative/android/GameSettings.java` | 2 / 0 |
| `android/app/src/main/AndroidManifest.xml` | 1 / 0 |
| `android/app/build.gradle` | 3 / 2 |
| `android/host/CMakeLists.txt` | 9 / 7 |
| `dm/host/hle_fpslock.c`, `dm/host/fpslocker_rows.h` | 7 / 0 · 3 / 3 |
| `dm/host/crash.c`, `dm/host/hle_net.c` | 3 / 0 · 10 / 1 |
| `dm/gfx/nvn/hle_nvn.c`, `nvn_mtl.h`, `nvn_dirty.c` | 66 / 0 · 1 / 0 · 45 / 7 |
| `dm/gfx/vk_android/` `vka_ctl.c`, `vka_tbuf.c`, `vka_tf.c`, `vka_memu.c`, `vka_gprof.c`, `vka_t2tpath.h`, `vka_resscale.inc`, `vk_android.h`, `vka_fps.c`, `sgsr/sgsr_present.frag` | ≤ 25 por archivo |

**B. Ediciones en el sitio, grandes (no son ganchos).** Son el motor Vulkan para Mali (staging, decodificación BCn/ASTC, emulación de `ClipDistance`, parches SPIR-V, SGSR).
No se pudieron extraer a `dm/mali_ext/` sin cambiar la estructura de datos de upstream; se movieron a `dm/mali_ext/` todas las hojas independientes. **Aquí es donde saldrán los conflictos
de cada sincronización**:

| Archivo | + / − |
|---|---|
| `dm/gfx/vk_android/vka_tex.c` | 2091 / 123 |
| `dm/gfx/vk_android/vka_selftest.c` | 1621 / 242 |
| `dm/gfx/vk_android/vka_spvpatch.c` | 1184 / 0 (+ `vka_spvpatch.h` 61) |
| `dm/gfx/vk_android/vka_mem.c` | 1044 / 13 |
| `dm/gfx/vk_android/vka_present_sgsr.h` | 881 / 816 |
| `dm/gfx/vk_android/vka_exec.c` | 717 / 29 |
| `dm/gfx/vk_android/vka_shader.c` | 592 / 14 |
| `dm/gfx/vk_android/vka_draw.c` | 553 / 73 |
| `dm/gfx/vk_android/vka_readiness.c` | 537 / 7 |
| `dm/gfx/vk_android/vka_framegen.c` | 397 / 9 |
| `dm/gfx/vk_android/vka_present.c` | 392 / 27 |
| `dm/gfx/vk_android/vka_dev.c` | 319 / 13 |
| `dm/gfx/vk_android/vka.h` | 241 / 9 |
| `dm/gfx/vk_android/vka_fd_alias.h`, `vka_pso.c`, `vka_perf.c` | 159 / 2 · 154 / 19 · 47 / 0 |
| `dm/host/loader.c` | 18 / 6 |

**C. Datos y documentación** que los tests de upstream exigen: `peanuts-docs/reference/env_switches.tsv` (79 / 1), `advanced_settings.tsv` (78 / 0),
`peanuts-docs/agents/game-patches.md`, `dm/tools/docs_patches.py`, `dm/tools/tests/test_docs.py`, `dm/games/README.md`, `dm/gfx/tests/Makefile`, `.gitignore`, `android/NOTICE.md`.

## 3. Tabla de ganchos `// [MALI-EXT]` (lista viva: `git grep -n "MALI-EXT"`)

| Archivo | Gancho | Motivo |
|---|---|---|
| `MainActivity.java` ×5 | `MaliUpdater.onStart` / `.enabled()` en la fila de actualización / `.addSettings` / `.versionLine` / `.resume` | Actualizador propio (el de upstream solo funciona con su `applicationId`) |
| `GameActivity.java` ×4 | `DddaOptions.fpsTarget` (línea de límite), `.env`, `.startFailed` (en `fail()`), `.cleanExit` (en `end()`) | Entorno DDDA, tasa objetivo, guarda anti-bootloop |
| `GameSettings.java` ×2 | `DddaOptions.pictureRows`, `.advancedRows` | Filas de Pantalla / gradación y de opciones avanzadas DDDA |
| `AndroidManifest.xml` | `<provider ... MaliFileProvider>` | Instalar el APK descargado sin AndroidX |
| `build.gradle` | `apply from: 'mali_ext.gradle'`; regex `fps_lock` `{16,32}` | Versión / appId / repo del actualizador; build id de 16 dígitos (DDDA 1.0.1) |
| `android/host/CMakeLists.txt` | `include(mali_ext.cmake)`, `project(... CXX ASM)`, `MALI_EXT_INCLUDES`, `NX_ZEROFG`, `zerofg::zerofg` | Compilar `dm/mali_ext/` |
| `hle_fpslock.c` | `#include "../mali_ext/hle_ddda_probe.inc"` | Sondas FPS/cámara DDDA fuera del archivo upstream |
| `fpslocker_rows.h` ×3 | build id corto, `fps_f32` sin bajar el límite del juego, prefijo | `fps_lock` de DDDA 1.0.0 / 1.0.1 |
| `loader.c` | `text_rx_bytes()` | `mprotect` de `.text` con página de 4 KiB (SEGV_ACCERR en módulos pequeños) |
| `crash.c` ×2 | `g_vk_dump` / llamada en `on_crash` | Anillo de breadcrumbs Vulkan en el informe de crash |
| `hle_net.c` | log `DM_OFFLINE` en `nifm::Initialize` | Modo offline explícito |
| `hle_nvn.c`, `nvn_mtl.h` | `mtl_pool_set_cpu_no_access` | Pools `CPU_NO_ACCESS` sin sombra en staging |
| `vka_*.c/h` (ver B) | Marcas `[MALI-EXT]` en cada bloque | Motor Mali |
| `docs_patches.py`, `dm/games/README.md`, `dm/gfx/tests/Makefile` | Entradas DDDA / pruebas Mali | Pruebas de documentación y de GPU |

## 4. Cómo se sincroniza con upstream

1. `upstream-sync.yml` corre cada día (04:17 UTC) y a mano. Compara la última release de `igawa6/peanuts-native` con `UPSTREAM_VERSION`.
2. Igual → termina en segundos en verde.
3. Nueva y la fusión es limpia → rama `sync/upstream-<tag>`, pruebas, APK firmado + `SHA256SUMS.txt`, PR y **pre-release** `v<X.Y.Z>-mali.1`. El actualizador de la app **no** ve pre-releases:
   tras probar el APK, publícalo con `gh release edit v<X.Y.Z>-mali.1 --prerelease=false` y fusiona el PR **sin squash** (la etiqueta apunta a la cabeza de la rama).
4. Conflicto → no se sube nada; se abre/actualiza un Issue con la etiqueta `upstream-sync` con los archivos y los comandos exactos. En Cursor: `git merge <tag>`, quedarte con `dm/mali_ext/`,
   `android/app/src/mali_ext/`, `*mali_ext*` y volver a poner el gancho de una línea en cada archivo de upstream; `python scripts/ci_python_tests.py`; push; relanzar con el *input* `tag`.
5. El bot no puede subir cambios en `.github/workflows/`: tras fusionar deja los workflows como están en la rama base.

## 5. Configuración única (4 pasos)

1. **Repositorio de releases** (`MALI_UPDATE_REPO`): el CI lo fija solo a `owner/repo` del repositorio. Para compilar en local sin remoto `origin` de GitHub: `-PnxMaliUpdateRepo=owner/repo` o variable de entorno
   `MALI_UPDATE_REPO`. Vacío = actualizador desactivado en silencio.
2. **Permisos de Actions** (Settings → Actions → General): *Workflow permissions* = «Read and write» y marcar «Allow GitHub Actions to create and approve pull requests». Desactiva ahí también
   los workflows heredados de upstream (`catalog`, `fuzz`, `game-lane`, `lint-python`, `peanuts`, `protected-files`): no son nuestros y, o fallan sin sus secretos, o gastan minutos.
3. **Secrets de firma** (Settings → Secrets and variables → Actions), todos opcionales: `SIGNING_KEYSTORE_BASE64` (`base64 -w0 mi.jks`; en PowerShell `[Convert]::ToBase64String([IO.File]::ReadAllBytes("mi.jks"))`),
   `SIGNING_STORE_PASS`, `SIGNING_KEY_ALIAS`, `SIGNING_KEY_PASS` (debe ser igual a la del almacén). Nunca se imprimen ni se guardan en el repo.
4. **Misma firma que el teléfono**: Android solo actualiza encima si la firma coincide. Si tu instalación actual salió de tu PC en modo debug, usa ese `~/.android/debug.keystore`
   (alias `androiddebugkey`, contraseña `android`) como keystore del secret; con la clave de debug de un runner cada APK tendría una firma distinta y no se podría instalar encima sin desinstalar (y perder saves).

## 6. Actualizador en la app (`MaliUpdater`)

- Lee `https://api.github.com/repos/<repo>/releases/latest` en un hilo de fondo (24 h de enfriamiento, tiempos cortos, sin token). Independiente de `DM_OFFLINE`.
- Compara `BuildConfig.VERSION_NAME` con el `tag_name` (`X.Y.Z-mali.R`). Diálogo con notas y **Actualizar**.
- Descarga `.apk` y `SHA256SUMS.txt` solo por HTTPS desde `github.com`, `objects.githubusercontent.com` y `release-assets.githubusercontent.com` (GitHub redirige los assets ahí; cada salto se valida),
  comprueba el SHA-256 **antes** de llamar al instalador y lo lanza con un `FileProvider` propio de solo lectura.
- Ajustes: «Buscar actualizaciones de la app» (activado) y «Buscar actualización ahora».

## 7. Qué no se porta

`SKIP_CS_GMEM32`, `DM_VK_MALI_LOAD_DC` y la losa AHB (probados y descartados en el fork anterior). Las optimizaciones opt-in (`AHB_ALIAS`, `UB_PARTIAL`, `KEEP_RTVIEW`, `TEX_WAYS`, `BG_PIN`) llegan **apagadas**
y bajo la guarda `exp_boot_failures` (2 fallos de arranque < 15 s las desactivan).
