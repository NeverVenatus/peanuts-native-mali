# Auditoría upstream (100 % en PC) — rama `feat/ddda-mali-g720` @ `e9995be`

Fecha: 2026-12-12. Alcance: 0 corridas en teléfono, sin ADB, sin tocar código de la rama. Este es el único archivo escrito en el repo.

Repos de referencia (clonados `--depth 1` fuera del repo, en `%TEMP%\peanuts-audit\`):

| Repo | Versión real clonada | Nota |
|---|---|---|
| `igawa6/peanuts-native` | **0.2.1** (badge del README; el pedido decía 0.2.0) | núcleo Peanuts oficial, 197 perfiles de juego |
| `NeeKinG-bot/valhall-native` | 2.0.0 | basado en Peanuts **0.2.0**, fork Mali |
| `aidencantcode/SwitchUNative` | 1.0.0 | basado en Peanuts 0.1.10/0.1.11, probado en Odin/Adreno, no Mali |

Nuestra base es Peanuts **0.1.7** (`719d4f7`, ya no está en nuestro historial git: 35 commits) + fork "MaliPeanutGPT" + trabajo DDDA.

Convención de confianza: **[V]** verificado leyendo código; **[H]** hipótesis; **[N]** no encontrado / no verificable sin dispositivo.

---

## 1. Divergencia de código (hash md5 de archivos con saltos de línea normalizados)

| Comparación | difieren | solo ellos | solo nosotros |
|---|---|---|---|
| nosotros vs peanuts-native 0.2.1 | 1216 | 1425 | 956 |
| nosotros vs SwitchUNative | 273 | 371 | 588 |

Desglose vs peanuts-native: `dm/gfx/vk_android` 69 / 16 / 33; `dm/host` 97 / 46 / 26; `dm/gfx/nvn` 9 / 1 / 20; `android/app/.../java` 213 / 103 / 6; `dm/games` 292 / 430 / 40; `dm/tools` 109 / 41 / 46; `docs` 276 solo nuestros (upstream movió la doc a `peanuts-docs`).

Lectura correcta: casi toda la divergencia es **upstream que avanzó de 0.1.7 a 0.2.1**, no código nuestro. No se puede calcular "nuestros parches vs upstream" con git (la base `719d4f7` no está en el historial); el delta propio real está en:

- Archivos solo nuestros en `vk_android` (Mali): `astc_ref_dec.*`, `astc_spv/*`, `bcn_spv/*`, `vka_astc_gpu.c/.h`, `vka_bc_alias.h`, `vka_bc_dec.cpp/.h`, `vka_bc_gpu.c/.h`, `vka_crumb.*`, `vka_lowram.h`, `vka_zerofg.*`, `dm/peanuts/third_party/zerofg/*`.
- Java solo nuestro: `CpuAffinity`, `DddaBootstrap*`, `PowerMonitor`, `RecommendedProfiles`, `RenderLabels`.
- Parches dentro de archivos compartidos: `DM_VK_MALI_STAGING` (`seg_t.mali_mapped`, `vka_mali_sync_*`), `DM_VK_MALI_CLIP_EMU`, `DM_OFFLINE`, env-seed del bootstrap, fila `recommend` Mali, perfil DDDA.
- `rot_wanted()` **ya existe** en `vka_present.c` de los 3 upstream [V] (no es parche nuestro único). `DM_VK_MALI_CLIP_EMU` y `DM_OFFLINE` **no existen** en ninguno de los 3 [V]. `PN_AUDIO_FOLLOW` existe en los 3 (upstream) [V].
- Confirmado: 0.2.x ya **eliminó Metal/iOS/Mac** (`dm/gfx/metal`, `dm/gfx/msl`, `nvn_mtl.m`, `front_mac.m`, `t_*.m` solo existen en nuestro árbol) [V].

---

## 2. Frente 1 — Rendimiento / memoria Mali-G720

### 2.1 AHB alias (zero-copy) de valhall-native — la única técnica Mali realmente nueva

- Archivos: `dm/gfx/vk_android/vka_fd_alias.h`, `vka_mem.c` (`place()`, `join_alias()`), `vka_dev.c` (orden de sondeo), `vka_readiness.c` (`ahb_alias_probe`). [V]
- Mecanismo: crea un `AHardwareBuffer` BLOB (`GPU_DATA_BUFFER|CPU_READ_RARELY|CPU_WRITE_RARELY`), obtiene su fd dmabuf (`AHardwareBuffer_getNativeHandle`), lo importa como memoria Vulkan (`VK_ANDROID_external_memory_android_hardware_buffer`, tipo HOST_VISIBLE|COHERENT) y hace `mmap(MAP_SHARED|MAP_FIXED)` del mismo fd **sobre la dirección del pool guest**. Resultado: sin shadow buffers ni `memcpy` (justo lo que hoy hace nuestro `DM_VK_MALI_STAGING`).
- Sondeo (`V.fd_alias=2`): `placed` → OPAQUE_FD alias (`fd_alias=1`) → AHB alias. Solo se elige si `!placed && !fd alias OPAQUE_FD` y la extensión AHB está presente. Incluye `vka_ahb_probe` (64 KiB: MAP_FIXED + mprotect + alias CPU) y sonda de coherencia GPU (`memory.ahbAlias`, `memory.ahbGpuCoherent`).
- Slabs de 64 MiB (`DM_VK_AHB_SLAB`), suballoc máx 32 MiB, máx 64 slabs, páginas de 4 KiB; `V.max_alloc` se limita a 256 MiB. Switches: `DM_VK_AHB_ALIAS` (def. 1), `DM_VK_AHB_SLAB`, `DM_VK_FD_ALIAS`.
- No existe en peanuts-native 0.2.1 ni en SwitchUNative. **[N] No está validado en G720 r49p1**: la evidencia de valhall es Mali-G615 r44p1.
- Nuestro `STATE.md` registra "AHB ext: 1" en el teléfono (la extensión existe en el driver stock), pero allí se interpretó como "gralloc propio"; valhall hace lo inverso (mmap del dmabuf sobre el rango guest). Es la ruta de menor riesgo para eliminar el staging, y se puede validar con una sonda corta sin el juego completo.
- Efecto sobre GPU busy / "Replay rec." / write-faults `768x64`: **[N] desconocido** hasta medir.
- Riesgos a resolver antes de portar: límite de gralloc/dmabuf en Android 17/HyperOS; coherencia real (`ahbGpuCoherent`); `join()/compact()` de nuestros segmentos no conoce `fd_alias` (valhall excluye esos segmentos de join/compact); límite de 256 MiB por alocación.

### 2.2 Otras optimizaciones Mali de valhall-native (todas por `driver_id` ARM/PanVK, ninguna en peanuts 0.2.1) [V]

| Switch | Qué hace | Estado en nuestro árbol | Veredicto |
|---|---|---|---|
| `DM_VK_MALI_LOAD_DC` (def. 1 en ARM) | `LOAD_OP_LOAD`→`DONT_CARE` en draws a pantalla completa (triángulo de 3 vértices; modo 2 = quads) con comprobaciones de viewport/scissor/discard (`vka_draw.c` ~954 y ~3731) | no existe | portable, pequeño; **revisar antes** que cubra blend/color-write-mask |
| `DM_VK_MALI_KEEP_RTVIEW` (Erratum 3786926) | conserva image views de RT | no existe | portable, bajo riesgo |
| `DM_VK_MALI_NO_AFBC` | `VK_EXT_image_compression_control` para evitar AFBC en formatos concretos (evidencia G615 r44p1) | no existe | solo si hay artefactos AFBC en G720; **no portar a ciegas** |
| `DM_VK_ASTC_UNORM8` | `VK_EXT_astc_decode_mode` UNORM8 en vistas ASTC 4x4 | no existe | candidato barato, bajo riesgo |
| `vka_vmemo.h` (`DM_VK_TEX_MEMO_WAYS=4`) | memo de views de textura 4-way | no existe | portable (cherry-native 7fe510d1) |
| `DM_VK_RP_SCOPED_BAR`, `DM_VK_UB_DEFER_CROSS_PASS` | barreras con alcance + UB diferido entre pases en TBDR | no existe | candidato, hay que leer `vka_gbar.c` |
| `DM_VK_THERMAL_BG_C=72`, `DM_VK_COMPILER_BG_CORES` (`vka_perf.c`), ADPF solo-CPU (`DM_VK_ADPF_CAP_PCT`) | compilación de shaders en cores no-prime, guarda térmica | no existe (nuestro `CpuAffinity.java` es distinto) | portable, útil |
| `DM_VK_SKIP_CS_GMEM32` (def. 1) | **omite dispatches de compute** de local 32 con gmem en Mali de subgrupo 16 (`vka_draw.c` ~4586-4756) | no existe | **NO PORTAR**: viola nuestra regla anti-trampa (saltar operaciones no soportadas); solo diagnóstico |
| `DM_MEM_FILEBACK` anti-OOM | pools respaldados por archivo | nuestros docs lo rechazaron para este teléfono de 11 GiB | no aplica |

### 2.3 UBO parciales (SwitchUNative)

- `vka_ubuse.h` (`vkub_spv_scan`): escanea SPIR-V para saber cuántos bytes de cada UBO set-0 lee un shader con índices constantes; `vka_shader.c vka_shader_make` y `vka_draw.c ubo_desc` copian solo esos bytes en el shadow del UB diferido. `DM_VK_UB_USED=0` lo desactiva. CHANGELOG de SwitchU reporta ~160 MiB/frame ahorrados en DOOM Eternal. [V]
- Nuestro árbol ya tiene `DM_VK_UB_DEFER`, así que el parche aplica. Beneficio en DDDA: **[N] sin medir**; es mejora de ancho de banda, no de corrección. Coste de portar: bajo/medio (3 archivos), sin dependencias Java.

### 2.4 BCn → ASTC y el agujero de cuello/melena de la Quimera

- valhall (`vka_tex.c fmt_of_slow`): BC1/2/3/7 → ASTC 4x4 UNORM por transcodificación directa de bloques en CPU (`vka_bc_astc.cpp`, ~1080 líneas; `bc_to_astc.comp`); BC4/BC5 (incl. SNORM) → decodificación a R8/R8G8 (no ASTC); BC6H → RGBA16F; `DM_VK_BC_ASTC=0` → RGBA8. [V]
- Nuestro árbol: `vka_astc_eligible()` (`vka_tex.c` ~6392) ya excluye BC4/BC5 SNORM y BC6H del camino ASTC, así que "ASTC corrompe SNORM" **ya está descartado por construcción** [V]. La causa del agujero debe buscarse en el alfa de BC1_RGBA/BC2/BC3/BC7 en nuestro codificador GPU (`vka_astc_gpu.c`, `astc_spv/astc_4x4.comp`, `mali_astc_out`, `DM_VK_MALI_TEX_OUTPUT=1`) [H].
- El transcodificador directo de valhall es una implementación alternativa comparable para contrastar alfa **offline** (decodificando una textura BC3/BC7 con ambos caminos en PC) antes de tocar el teléfono.

### 2.5 MaliSX2 0.7.0 (Valhall Fix)

- Driver Vulkan basado en Mesa (`libvulkan_malisx2.so`, zip incluido en valhall), soporta CSF v10/v11/v12 = G310/G510/G610/G710/G615/G715/G620/G720 según su README; excluye G725/G925. Se autoselecciona solo para BOTW, TOTK y Super Mario Odyssey sin elección explícita (`shouldUseBundledMaliSx2`, `SocAutoTune.java`) y se carga vía `DM_VK_DRIVER=<dir>`; también toca `Readiness.customDriversFit`, `Prefs`, `GameActivity`. [V]
- **[N]** No sabemos si carga sin root en Android 17/HyperOS ni si funciona con DDDA. Nuestra regla es "driver stock, sin root". Tratar como experimento opcional aparte, no como base.

### 2.6 Fix de "core de CPU atascado tras boot" (reportado en 0.2.0)

- **[N] No localizado** en el código de los tres clones: las notas de release no viajan en el repo (`ReleaseNotes.java` solo renderiza). Hay `DM_VK_AFF_ALL` / `DM_VK_AFF_REPLAY` y `nxlaunch.c` (3 menciones de afinidad), idénticos a nuestro árbol. No se puede portar lo que no se localiza.
- **[N]** "Retraducción incremental de shaders / compilación en N-2 cores": no localizado como mecanismo único; lo más cercano es `vka_perf.c` de valhall (`DM_VK_COMPILER_BG_CORES`) y la "build queue / incremental builds" de peanuts 0.2.1.

### 2.7 Archivos de `vk_android` solo en 0.2.x (no los tenemos)

`vka_cubeview.h`, `vka_dgate.h/dgates.h`, `vka_dynsrc.h`, `vka_imgfam.h`, `vka_imgstore.h`, `vka_oqsys.h` (occlusion queries), `vka_pend.h`, `vka_ppcover.h`, `vka_presentpin.h`, `vka_rcgpu.c/.h`, `vka_relist.h`, `vka_texfollow.h`, `vka_linger.h` (0.2.1), `plat_thread_name.h` (0.2.1; sanea nombres de hilo por un crash de touch en MediaTek, valhall dice tener el mismo arreglo en `plat_android.c`). Host: `hle_eos.c`, `hle_mod.c`, `map_limit.h`, `sa_align.h`, `ue_malloc_row.h`. Relevancia para DDDA: la sanitización de nombres de hilo puede importar en Dimensity (**[H]**).

---

## 3. Frente 2 — Consola, saves, parches

Lo que **nuestra base ya trae** (no es trabajo nuevo) [V]: `dev.peanuts.mods.{ModImporter,ModRuntime,CheatsPage,CheatSources}`, `.pchtxt`/IPS (`dm/tools/ips*.py`, `patch_ips.py`), saves por usuario (`UserSaves`, `UserSaveDirs`), recovery journal básico (`SaveStore.pending`, marcadores `.pend`), `NspDirect.java`, Peanuts Local (`hle_coop.c`), `dev.peanuts.users`.

Lo que **solo existe en 0.2.1** [V]: `SaveGuard.java` (swap con journal al `Commit`), `SaveCompare`, `SavesFolder`, `DefaultSaves`; "cheats siguen funcionando tras actualizar el juego", guardar cheats como ZIP, `hle_mod.c` (LayeredFS), `dm/peanuts/net/*` + mbedtls (Online, desactivado), 430 perfiles de juego más, Build queue.

Solo en **SwitchUNative** [V]: `CheatsDb.java` (base HamletDuFromage bundleada, cheats en vivo, master codes), `fps_smooth.h` + `t_fps_smooth.c` (frame pacing), `FastForward*.java`, `DM_UE_UNCAP`, `DM_SOCK_LOOPBACK`.

Lectura para DDDA:

- **Cheats vivos y `.pchtxt` directos NO simplifican el 60 FPS ni el 20:9** de forma automática: ambos requieren el offset/valor correcto, que aún no está validado (ver §6). Pueden ser el vehículo de entrega una vez validado (parche IPS/pchtxt ligado al BID `DEB6B520BB1E0352`).
- **`DM_OFFLINE=1` es solo nuestro**; no hay equivalente upstream [V]. Peanuts Local no lo sustituye (es juego en red local, no modo sin red).
- Saves con journal: lo básico ya está; `SaveGuard` añade robustez, acoplamiento medio (`SaveStore`, `GameActivity`, `ExitWatch`).
- Carga directa NSP/XCI: ya existe `NspDirect.java` en nuestro árbol.
- Whether el juego DDDA 1.0.0 BID está en `CheatsDb` de SwitchU: **[N]** (la base se descarga/embebe como datos, no verificable offline).

---

## 4. Frente 3 — Touch / mando / HUD

Evidencia en peanuts-native 0.2.1 (`dev/nxnative/android/{TouchControls,TouchPage,StickFloat}.java`, `dev/peanuts/touch/*`) [V]:

| Función | ¿Existe? | Dónde / nota |
|---|---|---|
| Stick flotante | **Sí** | `StickFloat` modos `FIXED/FLOATING/HIDDEN/SWIPE` por stick |
| Touch camera / Swipe-to-look | **Sí** | modo `SWIPE` del stick derecho ("turns the camera as you swipe its half"), ajuste "Swipe sensitivity" (`ControllerSettings.SWIPE`) |
| Botones combo (varios a la vez) | **Sí** | README + `OverlayImport` |
| Editor por elemento, escala 0.5x–4x, layouts por juego, `.pnc` (import/export, RetroArch/Armsx2/overlay) | **Sí** | `Pnc.java`, `EditorModel`, `Presets`, `Armsx2Import`, `OverlayImport` (no los tenemos) |
| Pantalla de Mandos / probador de botones | **Sí** | README "Controllers page" |
| HUD/overlay (frametime, 1% low, temperatura) | **Sí** | `dev/peanuts/overlay/Hud.java` (nosotros también tenemos `Hud.java`/`HudSettings.java`, versión más vieja) |
| Gestos de borde | **[N]** no localizados | |
| ZL/ZR "pegajosos" (tap-to-hold) | **No** | `Armsx2Import` los lista como omitidos: "tap to hold, which we have no switch for" |
| Fast-Forward | solo SwitchUNative | `FastForward.java`, `FastForwardUi.java` |
| MEMC ligero | **No** | upstream solo ofrece LSFG (necesita `Lossless.dll`; nuestra regla pide LSFG OFF) |
| Save Slots con nombre | **No encontrado** | 0 coincidencias de "slot" en `Save*.java`; existen copias entre usuarios |

Acoplamiento: Java de touch es el bloque más acoplado (213 archivos Java difieren, 103 solo upstream). Portarlo por cherry-pick requiere traer `ControllerSettings`, `Prefs`, `GameActivity`, `ControlsDoc`, layouts y recursos: coste medio-alto.

---

## 5. Frente 4 — Decisión de arquitectura

Opciones:

- **A**: quedarnos en la rama MaliPeanutGPT (0.1.7) y hacer cherry-pick.
- **B**: rama nueva sobre peanuts-native 0.2.1 (o valhall-native) y portar nuestros parches DDDA/Mali probados.

Datos:

- Delta propio real (no los 1216 archivos): ~33 archivos Mali solo nuestros en `vk_android` + `DM_VK_MALI_STAGING`/`CLIP_EMU` en archivos compartidos + 5 Java + bootstrap/env-seed/`recommend`/perfil DDDA + `DM_OFFLINE`. Es portable, pero cada pieza toca archivos que upstream cambió mucho (`vka_tex.c`, `vka_draw.c`, `vka_mem.c`, `GameActivity`, `Prefs`).
- Upstream 0.2.x aporta de golpe: stick flotante, swipe-camera, combos, `.pnc`, mandos, `SaveGuard`, perfiles, sin Metal. Todo eso **no** es trabajo nuestro si migramos.
- valhall-native como base **no es mejor** que peanuts 0.2.1: es 0.2.0 + ~20 líneas Mali en `vk_android` + AHB + transcodificador BC→ASTC + `SocAutoTune`/`MaliDriver`; su evidencia Mali es G615 (r44p1), no G720. Sus ideas se pueden extraer sin heredar su base (y su `SKIP_CS_GMEM32` es contrario a nuestras reglas).

**Veredicto: Opción A ahora, con migración planificada a B por subsistemas, no rebase completo.**

1. Cerrar los hitos DDDA (FPS, 20:9, Quimera) en la rama actual: cada uno es una cirugía pequeña en un perfil/host que no depende de la versión.
2. Cherry-pick de bajo acoplamiento primero: `vka_ubuse.h` (UBO parciales), `DM_VK_MALI_LOAD_DC` (tras revisar cobertura), `KEEP_RTVIEW`, `vka_vmemo.h`, `vka_perf.c` (bg cores / térmica), y **sonda AHB alias** (solo `vka_fd_alias.h` + sondas + switch, detrás de `DM_VK_AHB_ALIAS`).
3. Decidir B después de esas piezas: si traer Touch/saves de 0.2.1 por cherry-pick supera ~40 archivos Java o rompe `GameActivity`/`Prefs`, abrir rama `feat/ddda-on-0.2.1` y portar nuestros 6–7 parches probados (staging Mali, ASTC/BCn GPU, CLIP_EMU, `DM_OFFLINE`, env-seed, `recommend`, perfil DDDA). Criterio de disparo explícito, no por gusto.

Por qué no B ya: ningún hito DDDA depende de las novedades de 0.2.x; migrar ahora mezclaría regresiones de base con las de Mali (la regla de anti-bucle de 5 iteraciones se agotaría reconciliando, no avanzando) y no podemos validar nada en teléfono en esta sesión.

---

## 6. Fase 3 — Análisis estático ARM64 de `main` DDDA 1.0.0 (`DEB6B520BB1E0352`)

Método: lectura solo-lectura de `C:\ddda-assets\extracted\ddda\ExeFS\main` con el lector NSO del repo y capstone; scripts auxiliares en `%TEMP%\peanuts-audit\p3_*.py`. Direcciones = offsets de `main` (`.text` 0x0–0x1592420, `.rodata` 0x1593000+, `.data` 0x1e80000+, `.bss` hasta ~0x2cd8000).

### 6.1 Lo descartado (para no repetirlo)

- `+0x504C`: 0 referencias de código en `main` 1.0.0 [V]. `+0x304C`: 9 referencias, pero el lector (0x850074) es una **interpolación de cámara tipo spline** (usa `+0x3010..+0x3038`, polinomio cúbico, `+0x50/+0x54/+0x58`), no un límite de FPS [V]. Los `str 40.0/30.0/60.0` a `+0x3040` son punteros/otros campos de clases grandes [V].
- `nvnWindowSetPresentInterval` (cadena 0x1b2d987, global 0x24cb298): **un solo uso** (0x11c9010) en la inicialización del renderizador; el argumento es un booleano `(*(this+0x86f8a0) != 0)` (0/1) que corresponde a la propiedad `VSYNC`. No es el limitador de 30 FPS [V].
- `RenderFps` (getter 0x11d01a0): calcula `1/([renderer+0x86f8c8])`; ese campo lo escriben ~17 sitios a partir de **intervalos medidos de timestamps** (×1.625); es una lectura, no un ajuste [V].

### 6.2 Hallazgo: singleton de tiempo `S = [main + 0x24a6840]`

- El constructor (0x121f590–0x121f700) ejecuta `str x19, [0x24a6840]` (0x121f61c) y `stp w8,w9,[x19,#0x48]` con **`0x42700000` (60.0f) en `+0x48` y `0x453b8000` (3000.0f) en `+0x4C`** (0x121f6cc–0x121f6fc) [V].
- El registro de propiedades MT Framework de la misma clase (0x121fe40) enlaza esas posiciones con nombres: `mFps` (+0x48), `mMaxFps` (+0x4C), `mActualFps` (+0x54), `mFrameTimer` (+0x40) [V]. Otras propiedades de la clase: `mAvgFPS`, `mPrevAvgFPS`, `mFrameTime`, `mMaxFrameTime` (0x122e1fc–0x122e5ec).
- `+0x48` se lee como float en **127 sitios** (escala de tiempo/dt); `+0x4C` se escribe en pocos: **`30.0f`** en 0x2fe35c y 0xaa6fb8/0xaa7068 (justo tras `blr [vtbl+0xf0]` con tres flotantes), **`120.0f`** (`0x42f00000`) en 0x2fe088, 0xaa6f08 y 0x14ad0c (parecen par entrar/salir de un modo), y `10000.0f` (`0x461c4000`) en la máquina de calibración 0x122e7xx, que guarda `+0x4C` en `[obj+0x2850]` y lo restaura en 0x122e958/0x122e95c [V]. Lectores directos de `+0x4C`: 0x1499bc (`fdiv` de un contador por `mMaxFps`) y 0x122e804.
- `+0x78` (285 lectores) se reinicia a `1.0f` al empezar escenas (0x1494cc, 0x2f50dc, 0x320f94…) y es el escalón de tiempo por frame (en unidades de frames), acumulado por la rutina 0x122e870 [H].

### 6.3 TOP 3 candidatos FPSLocker (para `DM_FPS_SCAN` / `ctl.txt`, próxima sesión)

Todos son `[main + A] + B` con **A = 0x24a6840** (puntero al singleton, no la dirección del campo). Ninguno está validado en vivo (**[H]**); el candidato anterior `[main+0x2328a90]+0x504c` ya fue refutado en vivo.

| # | Candidato | Por qué | Cómo probarlo (sin editar código) |
|---|---|---|---|
| 1 | `[main+0x24a6840]+0x4C` (float, `mMaxFps`) | default 3000.0; el juego lo fija a 30.0f en 3 sitios y lo restaura tras calibrar; semántica de "tope de FPS" | leer en gameplay (¿30.0?) y escribir 60.0f en vivo; vigilar `mActualFps` (+0x54) |
| 2 | `[main+0x24a6840]+0x48` (float, `mFps`) | default 60.0f, 127 lectores de dt | **no escribir solo**: acelera la simulación; observar si se lee 30.0 o 60.0 en gameplay |
| 3 | `[main+0x24a6840]+0x78` (float, escalón de tiempo) | 1.0 al iniciar escena; debería ser ~2.0 a 30 FPS sobre 60 Hz | solo telemetría: confirma qué FPS cree el motor; útil para decidir 1 vs 2 |

Las direcciones de código a parchear/vigilar (para parche estático alternativo): 0x2fe35c, 0xaa6fb8, 0xaa7068 (`mov w9,#0x41f00000`; un parche IPS a `0x42700000` cambiaría esos 30.0f a 60.0f) — también marcado **[H]**.

### 6.4 Ultrawide 20:9

- La constante `1.7777778f` (`0x3FE38E39`) aparece **una sola vez** en `main`, en rodata **0x1a69b68** (única palabra alineada; `4/3 = 0x3FAAAAAB` en 0x1a694f0; `9/16` no existe). No hay construcción inmediata `mov/movk` de esa constante [V].
- Referencias a 0x1a69b68 (3 sitios de código):
  1. **0x339f5c** (cámara/proyección): `s0 = [obj+0x88]*k; …; s1 = 16/9; s1 *= [[main+0x24a6828]+0xdb8]; s0 *= s1; …; [dst+0x4c] = s0` [V].
  2. **0x342fb4** (misma fórmula, otra variante de cámara): `[dst+0x4c] = [[0x24a6828]+0xdb8] * (s0 * 16/9)` [V].
  3. **0x13add48** (viewport/escalado 2D o 3D con letterbox; usa `fdiv`, `fcsel` con 0.5, `tst w10,#2`): más cercano a **UI/viewport**, no cámara [H].
- `[main+0x24a6828]` (puntero a un gestor de pantalla) + `+0xdb8` es un float de **escala de aspecto**: 60 referencias globales a `+0xdb8`; en 0x321cd0/0x326604 la rutina de viewport calcula `max(0, (s2*altura − anchura)/2)` con `s2 = [obj+0xdb8]` y rect `+0xd40..+0xd4c`, es decir, pillarboxing [V]. No se puede decidir estáticamente si `+0xdb8` vale 1.0 (factor sobre 16/9) o 1.7778 (aspecto absoluto): en cámara multiplica por 16/9, lo que apunta a un factor ≈ 1.0 [H].

TOP 3 20:9:

| # | Candidato | Acción posible | Riesgo |
|---|---|---|---|
| 1 | float `[[main+0x24a6828]+0xdb8]` | leer en vivo (¿1.0 o 1.7778?); si es factor, escribir `(20/9)/(16/9)=1.25` | afecta pillarbox (0x321cd0) y cámara a la vez; los 4 lectores son 0x321cf0, 0x326604, 0x339f68, 0x342fc4 |
| 2 | rodata `0x1a69b68` (`0x3FE38E39` → `0x400E38E4` = 2.2222223) | parche de datos en `.rodata` del NSO | afecta cámara (2 sitios) **y** el cálculo de viewport 0x13add48 a la vez, sin posibilidad de separar |
| 3 | resolución interna: estructura de la clase 0x122641c (`+0x48 = 0x2d0_00000500` = 1280×720, `+0x50 = 3`) | revisar si la resolución base 1280×720 se deriva de otro lugar para obtener 20:9 nativo en vez de pillarbox | alto; toca render targets y NVN |

Aviso: aun con la proyección corregida, la UI/HUD del juego está maquetada para 16:9; sin parche de UI se verán estirados o desplazados. Esto es parte del frente "pantalla 20:9 sin estirar" de la Etapa 1.

---

## 7. Qué ya existe vs qué construiremos

| Función | Estado | Fuente / nota |
|---|---|---|
| Stick flotante | **Existe, listo para portar** | peanuts 0.2.1 `StickFloat`, `TouchControls` |
| Touch Camera / Swipe-to-look | **Existe, listo para portar** | stick derecho modo `SWIPE` |
| Botones combo | **Existe** | peanuts 0.2.1 |
| Editor/layouts por juego/`.pnc` | **Existe** (acoplamiento alto) | `dev/peanuts/touch/*`, `TouchPage` |
| Cheats vivos / `.pchtxt` | **Ya los tenemos** en la base | `dev.peanuts.mods` |
| NSP/XCI directo | **Ya lo tenemos** | `NspDirect.java` |
| Saves con journal | básico en nuestra base; `SaveGuard` solo en 0.2.1 | acoplamiento medio |
| UBO parciales | **Existe, listo** | SwitchU `vka_ubuse.h` |
| LOAD_DC / KEEP_RTVIEW / TEX_MEMO / bg-cores | **Existe, portable tras revisar** | valhall `vk_android` |
| AHB alias zero-copy | **Existe, requiere sonda en G720** | valhall `vka_fd_alias.h` |
| Fast-Forward | existe en SwitchU, baja prioridad | `FastForward*.java` |
| ZL/ZR pegajosos (tap-to-hold) | **Lo construimos nosotros** | upstream lo omite expresamente |
| Save Slots con nombre | **Lo construimos nosotros** (no encontrado) | |
| MEMC ligero | **Lo construimos nosotros** (upstream solo LSFG con DLL ajena) | regla actual: LSFG OFF |
| FPS 60 y 20:9 de DDDA | **Lo construimos nosotros** | §6 |
| Fix Quimera | **Lo construimos nosotros** (con ayuda del transcodificador valhall como referencia) | §2.4 |
| `DM_OFFLINE`, `CLIP_EMU`, staging Mali | solo nuestros | no existen en los 3 repos |

---

## 8. Limitaciones y próximos pasos (sin teléfono hasta autorizarse)

- Nada de lo anterior está medido en el Mali-G720 r49p1: AHB, LOAD_DC, UBO parciales y MaliSX2 son **hipótesis de beneficio**, no resultados.
- No se localizó en código el arreglo del "core atascado tras boot" ni la retraducción incremental de shaders.
- Análisis estático: 1.0.0 solo; los offsets de 1.0.1 (`+0x504C` / `+0x304C`) no sirven para esta build (§6.1).
- Orden sugerido para la siguiente sesión con teléfono (≤5 iteraciones): (1) leer en vivo `[main+0x24a6840]+{0x48,0x4C,0x54,0x78}` y `[[main+0x24a6828]+0xdb8]` con `DM_FPS_SCAN`/`ctl.txt`; (2) sonda AHB alias aislada; (3) comparar BC3/BC7 con alfa offline en PC antes del teléfono.
- Rutas temporales (fuera del repo): `%TEMP%\peanuts-audit\` (clones, `cmp_*.txt`, `p3_*.py`).
