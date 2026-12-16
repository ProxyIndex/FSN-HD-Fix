# FSN-HD-Fix — native high-res text, startup-warning skip and Fullscreen fix for Fate/stay night REMASTERED

> AI disclaimer: This patch (code, tests and documentation) was created 100% with AI.

Unofficial patch for *Fate/stay night REMASTERED* that fixes the three biggest
annoyances of the PC release: blurry upscaled text at high resolutions, the
unskippable startup health warning, and Fullscreen losing focus. It does not
modify the game's `.exe`, its assets, your saves or your achievements.

## Main features

1. **Fix the text — native high-resolution text.** The game draws all text at
   1080p and stretches the whole picture to your window, so at 1440p or 4K the
   letters are visibly blurry. FSN-HD-Fix makes the game draw the **text itself**
   at the real resolution of your window (2560×1440, 3840×2160, 3200×1800, ...)
   with the same layout, fonts, story and menus. It works automatically in any
   window wider than 1920 px; no setup needed.
2. **Skip the startup health warning.** The "work of fiction / graphic scenes /
   recording" notice shown on every launch is skipped, saving about ten seconds
   per launch. Can be turned off with `skip_notice=0` in `fsn_patch.ini`.
3. **Fix Fullscreen.** In Fullscreen the game no longer minimizes or hides
   itself when it loses focus: you can click the second monitor, Alt+Tab or use
   Win+Shift+S / the snipping overlay normally, and it stays visible and
   flicker-free (like borderless fullscreen). Can be turned off with
   `keep_fullscreen=0` in `fsn_patch.ini`.

### More fixes

- **Back to Title** no longer shows a glitched white/blue frame; the title flow
  and later scene reloads render normally.
- The picture no longer jumps a couple of pixels when the "Scene loaded." label
  fades out (the upscaler matches the engine's own composite geometry).
- Scene upscaling uses 5×5 Lanczos + configurable sharpening.
- Native sharp text is available for **English/Latin** text (the game's US
  font). Other languages (Japanese/Chinese) keep the original look, just
  slightly scaled; nothing breaks.
- It does not modify the game's `.exe`, saves, achievements or assets.

![Original game vs FSN-HD-Fix text comparison at 2560×1440](docs/comparison.png)

*Top: original game (text drawn at 1080p and stretched to 2560×1440). Bottom:
FSN-HD-Fix (text drawn natively at 2560×1440). Same frame and dialogue line;
the lower strip in each panel is a 4× pixel zoom of “lightning —”.*

## Requirements

- Windows 10 or Windows 11 (64-bit).
- *Fate/stay night REMASTERED* from Steam.
- A window/fullscreen **wider than 1920 px** to enjoy sharp text (2560×1440,
  3840×2160, 3200×1800, ...). At 1920×1080 or lower the game already looks the
  same, so the sharp-text part simply disables itself (the startup-notice skip
  still works at any resolution).
- Nothing else to install: no Python, no extra DLLs, no font extraction.

## Installation (drag and drop)

1. Download the release ZIP and extract it anywhere.
2. Open your game folder. In Steam: right-click **Fate/stay night REMASTERED**
   → **Manage** → **Browse local files** (usually
   `...\Steam\steamapps\common\Blade\`).
3. Copy these files from the extracted ZIP into that folder:
   - **`opengl32.dll`** — required. This is the whole patch.
   - `fsn_patch.ini` — optional. Only needed if you want to change settings.
   - `uninstall.bat` — optional. Lets you remove the patch with a double-click.
4. Start the game in fullscreen (or a window) at 2560×1440, 4K, etc. The
   startup notice screen is skipped and, once text appears, it is drawn natively.
   That's it.

> The very first time text appears, the game may pause for about one second
> while the patch looks for the game's font. This is normal and happens only
> once per launch.

## Configuration (optional)

You do **not** need to edit anything: the defaults work for 1440p, 4K and any
other window wider than 1920 px. If you want to tweak it, edit
[`fsn_patch.ini`](fsn_patch.ini) (it lives next to `opengl32.dll`).

Common things you may want to change:

```ini
[text]
enabled=1               ; 1 = on, 0 = turn the patch off (cosmetic scaling only)
scale=auto              ; auto = window width / 1920 (1440p -> 1.33, 4K -> 2.0)

[present]
lanczos=1               ; 1 = smoother scene upscaling + sharpening, 0 = basic
sharpness=0.60          ; 0 = off ... higher = crisper scene (0.4 – 0.9 typical)

[boot]
skip_notice=1           ; 1 = skip the startup notice screen, 0 = show it normally

[display]
keep_fullscreen=1       ; 1 = Fullscreen stays visible when losing focus, 0 = original

[debug]
log=0                   ; 1 = write diagnostic logs (only if asked to report a bug)
```

Advanced keys (`sizes`, `font`, `char_ranges`) are explained with comments
inside [`fsn_patch.ini`](fsn_patch.ini).

## Uninstall

- **Easy way**: double-click `uninstall.bat` inside the game folder (if you
  copied it there). It removes `opengl32.dll`, `fsn_patch.ini`, debug logs and
  the temporary cache, and tells you when it is done. Then delete
  `uninstall.bat` too.
- **Manual way**: close the game and delete `opengl32.dll` (and
  `fsn_patch.ini` if you copied it) from the game folder. You can also delete
  the folder `%TEMP%\fsn_hd_fix` to remove the temporary cache.

That's all: the game's `.exe` and files are never changed, so the game goes
back to normal immediately. Saves, settings and achievements are untouched.

## Troubleshooting / FAQ

- **The text still looks soft.** Check that the game is really running at a
  window wider than 1920 px (for example 2560×1440 fullscreen or 3840×2160) and
  that `enabled=1` and `scale=auto` in `fsn_patch.ini` (or no `.ini` at all,
  which uses the defaults).
- **The first line of text freezes for a second.** Normal: the patch is
  locating the font the game already loaded in memory. It only happens once
  per launch.
- **Text in another language (Japanese/Chinese) is not sharper.** That is
  expected in this version: only the English/Latin font gets native sharp
  text; other languages keep the original look so the layout is never broken.
- **The startup notice / warning no longer appears.** That is intended: the
  patch skips it by default. To see it again, set `skip_notice=0` under `[boot]`
  in `fsn_patch.ini`.
- **In Fullscreen the game hides/minimizes or flickers when I use the second
  monitor or Win+Shift+S.** Fixed by default: the patch disables the game's
  auto-minimize on focus loss and keeps the fullscreen window composed so DWM
  does not flicker on focus changes (`keep_fullscreen=1` under `[display]`). Set
  it to `0` to get the original behaviour back.
- **When the "Scene loaded." label disappears the picture jumps up a couple
  of pixels.** Fixed: the engine composites a 16:9 canvas inside the window
  (2560×1440 in a 2560×1441 fullscreen window) and samples the scene
  texture from a slightly inset UV range. The engine draws that frame itself
  while the toast is visible, then the patch's upscaler takes over when the
  dialogue starts; the old shader stretched the full window and sampled from
  UV 0, showing a ~2 px jump. The present shader now uses the engine's actual
  present-quad position/UV ranges and the same canvas rectangle, so the switch
  is seamless.
- **After choosing Back to Title the screen turned white or blue with a black
  stripe.** Fixed: returning to the title flow makes the engine delete and
  recreate its FBOs/textures, and OpenGL recycles the freed texture names. The
  proxy now tracks live framebuffer attachments and texture deletions, and also
  rejects non-color/small textures as the scene, so a new glyph atlas is never
  mistaken for the old 1920×1080 scene. The title return and later reloads render
  normally.
- **In Fullscreen, Display Resolution shows `-`.** That is the game's own
  design: in Fullscreen it uses the desktop resolution and that row is disabled.
  Switch Display Mode to Windowed to choose a resolution (e.g. 2560×1440).
- **The game does not start or crashes.** Remove `opengl32.dll` from the game
  folder to go back to normal. If you can, re-add it with `[debug] log=1` in
  `fsn_patch.ini` and open an issue with the log and your Windows/GPU details.
- **My antivirus shows a warning.** It is a small OpenGL wrapper DLL; the full
  source code is in this repository. You can always delete the file to revert.
- **Will I lose saves or achievements?** No. The patch only adds three files to
  the game folder; it never edits the game's `.exe`, saves or Steam data.

## Known Limitations

- Native sharp text covers English/Latin text only (the US font
  `Helvetica Neue World`). Other languages/fonts use a scaled fallback that
  keeps the correct layout.
- Sharp text needs a window wider than 1920 px. At 1920×1080 or lower there is
  nothing to gain, so the patch stays out of the way (scene upscaling remains
  available).
- Rare effects that alter glyph shapes (for example synthetic bold/outlines)
  may use the scaled fallback if they cannot be identified safely.
- The startup-notice skip is matched to the current Steam build of the game. If
  the game is updated, it turns itself off automatically (the notice is shown
  again) while the rest of the patch keeps working.
- The Fullscreen focus fix is also matched to the current Steam build (one
  embedded GLFW instruction patched in memory after a signature check). If the
  game is updated it disables itself and Fullscreen returns to the original
  minimize-on-focus-loss behaviour.
- Tested on Windows 10/11 x64 with an NVIDIA GPU at 2560×1440. Other sizes are
  handled automatically (`scale=auto`); please report any issue.

## License and notices

- Code: MIT license (see [`LICENSE`](LICENSE)).
- Embedded FreeType: FreeType Project License (see
  [`third_party/freetype/FTL.TXT`](third_party/freetype/FTL.TXT) and
  [`NOTICE`](NOTICE)).
- Unofficial project, not affiliated with TYPE-MOON, Aniplex, Nitroplus or
  Steam. No game files, fonts, code or keys are included; use your own legal
  copy. *Fate/stay night* and its assets are property of their respective
  owners.

---

## Technical details

*The sections below are for developers and advanced users; you do not need any
of this to play.*

### How it works (technical notes)

- Engine: OpenGL 3.1 compat + GLFW; five 2048² FBOs; text layer = FBO 3/texture
  14 (1024² glyph atlas uploaded from CPU, FreeType *autohint* glyphs at
  40/44/38/20/18 px); custom present pass with two layers (scene + overlay).
- The patch is an OpenGL proxy `opengl32.dll`. It hooks `glViewport`,
  `glBindFramebuffer`, `glFramebufferTexture2D`, `glTexImage2D/glTexSubImage2D`
  (mirror of the engine atlas) and `glDrawArrays` (UV rewriting), and replaces
  the final present draw.
- Scene: the engine's 1920×1080 render is upscaled in the final present pass
  with 5×5 Lanczos + configurable unsharp mask (GLSL).
- Text layer: the engine's text FBO (FBO 3 / texture 14) is redirected to a
  window-sized FBO. On every glyph draw, the engine's 1024² atlas is replaced
  by a hi-res atlas and the vertex UVs are rewritten on the fly; the engine's
  geometry/layout is untouched.
- Glyph identification: low-res reference masks are generated with FreeType
  (`FT_LOAD_FORCE_AUTOHINT`) for the sizes in `sizes` and the ranges in
  `char_ranges`; every new atlas cell is matched by size + NCC (≈0.994–0.997
  with the game font).
- Hi-res rasterization: `FT_Set_Char_Size(px_base * k)` in 26.6 + autohint; the
  result is packed into a 4096² atlas and uploaded in regions.
- Font discovery happens once on first use: private process memory scan looking
  for OTF (`OTTO`), validated with `FT_New_Memory_Face` and family name
  `Helvetica Neue World`; ~0.6–0.85 s one time. Fallback: file from `.ini` or
  `fsn_fonts\HelveticaNeueWorld-55Roman.otf`.
- FreeType is embedded in `opengl32.dll` as resource 101 (FTL license) and
  extracted to `%TEMP%\fsn_hd_fix\`. The real system `opengl32.dll` is copied
  to the same folder under a different base name (Windows' loader does not
  allow loading two `opengl32.dll` with the same base name).
- Startup notice: the engine's boot-logo controller (`MainFrame` global at exe
  RVA `0xC71028` → object `+0x320`, state byte `+0x68`) is completed as soon as
  it is ready (state `2 → 6`) from the proxy's GL draw hooks; the engine's own
  completion handler then sets its "done" flag (`+0x6f`) and the boot sequence
  continues without ever rendering the notice (state `3` is not entered). Later
  in the boot the engine's logo stage re-arms the notice overlay fields directly
  (`+0x8c = 1`, duration 0); the patch keeps guarding the idle controller and
  clears those fields again (same cleanup as the state 6 handler) so the notice
  background never stays on screen. Guarded
  by an in-memory exe signature check (RVAs `0x3C02A0` / `0x3C0840`) and
  SEH-protected reads; independent of the text layer and window size.
- Fullscreen focus loss: the statically linked GLFW window procedure minimizes a
  fullscreen window on `WM_KILLFOCUS` (`ShowWindow(hwnd, SW_MINIMIZE)` at exe
  RVA `0x4810BA`). After an in-memory signature check of the surrounding code,
  the patch changes the conditional jump at RVA `0x4810A6` (`74 18` → `EB 18`)
  so that path is skipped: losing focus no longer minimizes the window. Applied
  lazily from the first GL call (the exe unpacks its code after `DllMain`); in
  memory only, 1 byte. In addition, when the engine's fullscreen window matches
  the monitor rect exactly, the patch makes it 1 px taller than the monitor (the
  extra row is off-screen). A window covering the monitor exactly is promoted by
  DWM to fullscreen direct flip; on focus loss DWM falls back to normal
  composition, which shows up as a brief screen flicker. With the 1 px overflow
  the window stays composed all the time (like Windowed mode), so losing focus
  and Win+Shift+S do not flicker. The check runs every 200 ms from the GL hook
  and re-applies the size if the engine resets it.
- Back to Title / scene teardown: returning to the title flow deletes and
  recreates the engine's FBOs and textures, and OpenGL recycles the freed
  names. The proxy tracks live color attachments per logical FBO plus every
  `glDeleteTextures` / `glDeleteFramebuffers` call (hooked both in the export
  table and in the GLEW/`wglGetProcAddress` path). The present pass only accepts
  a texture that is still attached to a live FBO, has a color render-target
  format (not luminance-alpha glyph atlases), is at least 256×256 and is not
  the engine text-layer output. The native-text layer resets its glyph cell
  cache and atlas packer when the engine font atlas is deleted/re-uploaded and
  re-arms its FBO-3 mapping when that FBO is recreated. Previously the old
  `g_fboTexSet` was never cleaned, so a recycled texture ID (a 1613×108
  luminance-alpha glyph atlas used on the title flow) was hijacked as the
  scene and stretched to the window — the white / blue-with-a-black-stripe
  glitch after Back to Title.
- Present geometry / "Scene loaded." jump: the engine's final composite is a
  triangle-strip batch drawn with a pixel-space MVP (for 2560×1441 fullscreen:
  16:9 canvas at GL rows 0..1439, vertices y 1..1441), sampling the scene
  texture at U [0, 1920/2048] × V [2/2048, 1080/2048] and the overlay at
  V [0, 1080/2048], with GL scissor 0,0,2560,1440. While the "Scene loaded."
  toast is visible the engine adds toast quads to that batch (`count=28` > 16),
  so the proxy leaves the frame to the engine; once the toast disappears the
  batch is `count=10` and the proxy's upscaler takes over. The old shader drew
  a full-viewport triangle sampling V 0..1080/2048, 1 px taller and ~2 px
  higher than the engine's output. `tryPresentDraw` now reads the canvas
  rectangle and UV ranges from the engine's present vertex arrays (`POSITION` /
  `TEXCOORD0`, 16:9 bottom-anchored fallback), keeps the engine scissor state
  intact and discards fragments outside the canvas. Native and fallback
  overlays use the same canvas mapping. Result: the scene before and after the
  toast is registered at shift (0,0) px.

### Validation (2560×1440)

Measured on real framebuffer `glReadPixels` with the prologue dialogue line,
text ROI (1472×65 px):

| Version | grad p99 | lap_var | FFT HF r>0.5 | median edge | ≥3 px | ≥4 px |
|---|---|---|---|---|---|---|
| Original 1080p → 1440p (engine bilinear) | 109 | — | — | 3 px | 54 % | — |
| Cosmetic-only proxy (Lanczos+sharpen) | 133 | 1756 | 0.0237 | 2 px | 47.9 % | 4.5 % |
| **Native text (runtime FreeType)** | **173** | **3234** | **0.0461** | **2 px** | **25.6 %** | **0.87 %** |
| Native 1920×1080 reference | 192 | — | — | 2 px | 17 % | — |

Tested: 2560×1440 (`scale=auto`, k=4/3), forced k=2 path with `scale=2.0`
(3840×2160 overlay, valid for 4K), advancing dialogue lines with new glyphs
(`. , d u E v m`), 0 fallbacks.

Boot notice skip (`[boot] skip_notice=1`, 2560×1440): the boot-logo controller
goes `0 → 1 → 2 → (forced 6) → 0` with the done flag set ≈1.9 s after the first
GL frame; state `3` (display) is never entered. The engine's logo stage later
re-arms the notice overlay fields directly (`+0x8c = 1`, ≈2.3 s); the guard
clears them again so the notice background never covers the screen (live memory
check with default config and no `.ini`: overlay stays off, MainFrame reaches
its normal application state). With `skip_notice=0` the notice enters state `3`
at ≈9.7 s and finishes naturally at ≈22.2 s (unchanged). Also verified with
`[text] enabled=0` and the prologue + native text afterwards. The game's `.exe`
was not modified.

Fullscreen focus fix (`[display] keep_fullscreen=1`, 2560×1440, game started in
Fullscreen): the engine's 2560×1440 fullscreen window is resized to 2560×1441
(the extra 1 px row is off-screen) and stays composed: screen grabs while
focused return the game content (without the fix they return black because of
DWM direct flip), and a ~48 fps screen-capture loop around a click on the second
monitor shows 0 anomalies / max frame gap 33 ms with steady content (without
the fix: ~150–800 ms capture stall and black→composed transition, which is the
visible flicker). Foreground moves to the other monitor while the game stays
visible (`IsIconic=false`, same rect). Win+Shift+S opens the Windows snipping
overlay over the game without minimizing or flickering it; refocus works. With
`keep_fullscreen=0` the same click minimizes the game (`IsIconic=true`, window
at (-32000,-32000)), the window stays 2560×1440 and the log has no `displayfix`
lines: original behaviour. Re-checked on the final build: 117 frames around
the second-monitor click, 0 anomalies, max frame gap 34 ms; Win+Shift+S still
opens the snipping overlay with the game visible (`IsIconic=false`).

Back to Title regression check (final build): after resuming the prologue, ESC
menu → Back to Title fades to black and shows the normal suspended-prologue
prompt (mean 2.2; no white/blue frames), and choosing Yes reloads the scene
(screen grab mean 63.2) with native text intact. Two consecutive
Back-to-Title cycles were run. The log shows FBO 3 and the text texture being
deleted and re-armed with new texture names each time (`hi: engine text FBO 3
deleted; re-arming on next attach`, `hi: engine text layer ready fbo=3 tex=...`),
and every present intercept stayed on a 2048×2048 RGBA scene (`native=1`); no
small luminance-alpha texture was intercepted. Final build:
`dist\opengl32.dll` 1,866,752 bytes, SHA256
`38E578BA45D39AF61F72C80835B332F84DCA960AE7F9CFF53CDB2A2C10ED961B`.

Scene load / "Scene loaded." transition check (final build): after resuming the
prologue, full-resolution frames captured while the toast is visible and after
it disappears (dialogue visible) have a 0 px registration shift (best
`(dy,dx)=(0,0)`, residual 0.33–0.50 from Lanczos/sharpening and the new text;
before the fix the best shift was `(dy=-2, dx=0)`, residual 0.43). Screen row 0
is the engine's untouched black row in both phases (mean 0.0). Two Back-to-Title
→ Yes cycles repeated the 0-shift result; Windowed 2560×1440 and the
`[text] enabled=0` fallback overlay render normally. Focus-loss re-check on the
final build: 120 frames, 0 anomalies, max gap 31.8 ms, game stays visible.
Final build: `dist\opengl32.dll` 1,866,752 bytes, SHA256
`38E578BA45D39AF61F72C80835B332F84DCA960AE7F9CFF53CDB2A2C10ED961B`.

### Build from source

Requirements: Windows x64, Visual Studio Build Tools (MSVC x64, `rc.exe`,
`ml64.exe`) and Python 3 (only to generate exports/stubs at build time).

```bat
build.bat
```

It produces `dist\opengl32.dll` (with `libfreetype.dll` embedded as resource
101) and copies the `.ini`, `uninstall.bat` and `README.txt` into `dist\`. The
GitHub Actions workflow (`.github/workflows/build.yml`) builds and uploads
`dist/` as an artifact.

Layout:

- `src/opengl32_proxy.cpp`: OpenGL proxy (hooks, GLSL present, loading the real
  GL driver from `%TEMP%`).
- `src/hi_text.inc`: native text layer (runtime FreeType, memory font scan,
  glyph matching, hi-res atlas, `.ini` parser).
- `src/boot_skip.inc`: startup-notice skip (boot-logo state shortcut, exe
  signature check).
- `src/display_fix.inc`: Fullscreen focus fix (skips GLFW's auto-minimize on
  `WM_KILLFOCUS`, exe signature check).
- `src/gen_all.py`, `src/exports.json`, `src/embed.rc`: export/stub generation
  and FreeType resource embedding.
- `third_party/freetype/`: `libfreetype.dll` (x64, 2.14.3) and FTL license.

---

## Resumen en español

**FSN-HD-Fix** es un parche no oficial para *Fate/stay night REMASTERED* (Steam)
que reúne las tres mejoras principales que faltan en el juego base. No modifica
el `.exe`, los archivos del juego, tus partidas guardadas ni los logros.

**Features principales:**

1. **Arreglar el texto:** el juego dibuja todo el texto a 1080p y estira la
   imagen a la ventana, por lo que en 1440p o 4K las letras se ven borrosas.
   FSN-HD-Fix hace que el **texto** se dibuje a la resolución real de la ventana
   (2560×1440, 3840×2160, etc.) manteniendo intactos el diseño, la historia, los
   menús y los fondos. Funciona automáticamente en ventanas de más de 1920 px de
   ancho, sin configuración. El texto nítido nativo está disponible para
   inglés/latino (la fuente US del juego); otros idiomas conservan el aspecto
   original (escalado) sin romper nada.
2. **Saltar el aviso de salud:** salta la pantalla de aviso del inicio («esta
   obra es ficción / escenas gráficas / normas de grabación»), que dura unos
   10 segundos y no se puede saltar con clic o teclado. Se activa por defecto y
   funciona a cualquier resolución; si prefieres verla, pon `skip_notice=0` en
   `fsn_patch.ini`. Si el juego se actualiza, esta función se desactiva sola y
   el aviso vuelve a salir.
3. **Arreglar la pantalla completa (Fullscreen):** el juego ya no se minimiza
   ni se oculta al perder el foco (al usar el segundo monitor, Alt+Tab o la
   captura de pantalla Win+Shift+S), y se mantiene visible y sin parpadeos,
   comportándose como pantalla completa sin bordes. Se activa por defecto
   (`keep_fullscreen=1` en `fsn_patch.ini`); con `keep_fullscreen=0` vuelve el
   comportamiento original. Nota: en Fullscreen la fila «Display Resolution»
   del menú muestra `-` de forma intencionada (el juego usa la resolución del
   escritorio y esa opción está desactivada en ese modo); para elegir
   resolución, usa el modo Windowed.

**Otros arreglos:** «Back to Title» ya no muestra una pantalla blanca o azul
con una franja negra al recargarse la escena (vuelve al flujo normal con el
texto nítido intacto), y la imagen ya no da un pequeño salto (~2 px hacia
arriba) al desaparecer la etiqueta «Scene loaded.» (el escalador usa la misma
geometría y coordenadas UV que el composite original del juego).

**Instalación (arrastrar y soltar):** descarga el ZIP de la release y
descomprímelo. En Steam, clic derecho en el juego → *Administrar* → *Ver
archivos locales* (normalmente `...\Steam\steamapps\common\Blade\`). Copia
`opengl32.dll` (obligatorio), y opcionalmente `fsn_patch.ini` (para ajustes) y
`uninstall.bat` (para desinstalar). Inicia el juego en pantalla completa o
ventana de más de 1920 px de ancho (2560×1440, 4K, etc.). No hace falta
instalar Python ni nada más; la primera vez que aparece texto puede haber una
pausa de ~1 segundo mientras localiza la fuente del juego (solo ocurre una vez
por partida).

**Configuración opcional:** no hace falta tocar nada; los valores por defecto
funcionan para 1440p, 4K y cualquier ventana de más de 1920 px (`scale=auto`).
Si quieres ajustar algo, edita `fsn_patch.ini`: `enabled` (activar/desactivar),
`scale`, `sharpness` (nitidez de la escena), `lanczos`, `skip_notice` (1 = saltar
el aviso del inicio, 0 = mostrarlo), `keep_fullscreen` (1 = mantener Fullscreen
visible al perder el foco, 0 = comportamiento original) y `log`.

**Desinstalación:** ejecuta `uninstall.bat` en la carpeta del juego (borra
`opengl32.dll`, `fsn_patch.ini`, logs y la caché temporal `%TEMP%\fsn_hd_fix`;
luego puedes borrar el propio `uninstall.bat`), o simplemente borra
`opengl32.dll` (y `fsn_patch.ini` si lo copiaste). El juego vuelve al instante
a usar el OpenGL del sistema; guardados, configuración y logros no se tocan.

**Detalles técnicos, compilación, validación y límites:** al final del README
en inglés (secciones *Technical details*, *Build from source*).

Código bajo licencia MIT; FreeType embebido bajo licencia FTL (ver `LICENSE`,
`NOTICE` y `third_party/freetype/FTL.TXT`). Proyecto no oficial, sin afiliación
con TYPE-MOON, Aniplex, Nitroplus ni Steam; no incluye archivos, fuentes ni
claves del juego.
