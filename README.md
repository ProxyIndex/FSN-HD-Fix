# FSN-HD-text — native high-resolution text for Fate/stay night REMASTERED

> **AI disclaimer / Aviso de IA:** This patch (code, tests and documentation) was created 100% with AI. / Este parche (código, pruebas y documentación) fue creado 100% con IA.

Unofficial patch that makes *Fate/stay night REMASTERED* render text at the
real window resolution (1440p, 4K, etc.) instead of rasterizing it at 1080p and
upscaling it. It does not modify the `.exe`, the game assets, saves or
achievements.

> **English / Español**: main documentation in English; a Spanish summary is at
> the end of this file.

## What it does

The KirikiriZ/AGES engine of this game renders internally at 1920×1080 and
stretches the framebuffer to the window with bilinear filtering. That blurs the
text (1.33× upscale at 2560×1440, 2× at 4K).

This proxy:

1. **Scene**: keeps the engine's 1920×1080 layout/render and upscales it in the
   final present pass to the window resolution with 5×5 Lanczos + configurable
   unsharp mask (GLSL).
2. **Native text**: redirects the engine's text layer (FBO 3 / texture 14) to a
   window-sized FBO and, on every glyph draw, replaces the engine's 1024²
   FreeType atlas (40/44 px glyphs) with an atlas re-rasterized in real time at
   window scale using **FreeType** (same *autohint* mode as the engine). Vertex
   UVs are rewritten on the fly; the engine's geometry/layout is untouched.
3. **Font**: no font is distributed. FreeType is embedded in `opengl32.dll`
   (FTL license) and the proxy locates the `Helvetica Neue World / Roman` OTF
   that the game itself already has loaded in memory (or, as a fallback, a file
   configured in `fsn_patch.ini` or placed in `fsn_fonts\`).
4. **Fallbacks**: if a glyph does not match (other languages/fonts), the
   original cell is bilinearly upscaled while keeping the layout. If the window
   is ≤1920 px wide, native text is disabled and only the Lanczos present pass
   remains.

Tested with English/Latin text (US font). Japanese/Chinese use the scaled
fallback (not native).

## Requirements

- Windows 10/11 x64.
- *Fate/stay night REMASTERED* from Steam (app `2396980`).
- Window/fullscreen width **greater than 1920 px** for the native text path
  (2560×1440, 3840×2160, 3200×1800, ...). Scale is automatic:
  `window_width / 1920`.

## Installation (drag and drop)

1. Download the release and extract it.
2. Copy these files into the game folder
   (`...\Steam\steamapps\common\Blade\`):
   - **`opengl32.dll`** (required; the full patch with embedded FreeType)
   - `fsn_patch.ini` (optional; defaults are used if missing)
   - `uninstall.bat` (optional; double-click to uninstall)
3. Launch the game. No Python, no `opengl32s.dll`, no font extraction needed.

## Configuration (`fsn_patch.ini`)

All keys are optional. Full commented example in [`fsn_patch.ini`](fsn_patch.ini):

```ini
[text]
enabled=1
scale=auto              ; auto = window_width/1920; or fixed (e.g. 2.0)
sizes=44,40,38,20,18    ; engine base text sizes (KAGTextConfig US)
;font=fsn_fonts\HelveticaNeueWorld-55Roman.otf   ; optional (else auto-detected in memory)
;char_ranges=0x20-0x24F,0x2000-0x206F,...

[present]
lanczos=1               ; 1 = 5x5 Lanczos + sharpen for the scene, 0 = bilinear
sharpness=0.60

[debug]
log=0                   ; 1 = writes fsn_gl_trace.log / fsn_shaders.log
```

Hot resolution changes: the proxy recreates the overlay FBO and the hi-res
atlas automatically.

## Uninstall

- **Automatic**: run `uninstall.bat` (in the game folder). It deletes
  `opengl32.dll`, `fsn_patch.ini`, debug logs and the `%TEMP%\fsn_hd_text`
  cache; afterwards you can delete `uninstall.bat` too.
- **Manual**: close the game and delete `opengl32.dll` (and `fsn_patch.ini` if
  you added it) from `...\common\Blade`. Optionally delete
  `%TEMP%\fsn_hd_text`.

The `.exe` and the rest of the game files are never touched: once the proxy is
removed the game uses the system `opengl32.dll` again. Saves, settings and
achievements are left intact.

## Build from source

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
- `src/gen_all.py`, `src/exports.json`, `src/embed.rc`: export/stub generation
  and FreeType resource embedding.
- `third_party/freetype/`: `libfreetype.dll` (x64, 2.14.3) and FTL license.

## How it works (technical notes)

- Engine: OpenGL 3.1 compat + GLFW; five 2048² FBOs; text layer = FBO 3/texture
  14 (1024² glyph atlas uploaded from CPU, FreeType *autohint* glyphs at
  40/44/38/20/18 px); custom present pass with two layers (scene + overlay).
- The proxy hooks `glViewport`, `glBindFramebuffer`,
  `glFramebufferTexture2D`, `glTexImage2D/glTexSubImage2D` (mirror of the
  engine atlas) and `glDrawArrays` (UV rewriting), and replaces the final
  present draw.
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
- The real system `opengl32.dll` is copied to `%TEMP%\fsn_hd_text\` under a
  different base name (Windows' loader does not allow loading two
  `opengl32.dll` with the same base name) and FreeType is extracted from the
  embedded resource into the same folder.

## Validation (2560×1440)

![Original game vs FSN-HD-text text comparison at 2560×1440](docs/comparison.png)

*Top: original game (1080p text layer bilinearly upscaled to 2560×1440). Bottom:
FSN-HD-text (native 2560×1440 text). Same frame and dialogue line; the lower
strip in each panel is a 2× pixel zoom of the same crop.*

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

## Known limitations

- Only English/Latin text (US font HelveticaNeueWorld) is native. Other
  languages (JP/CN) or different fonts fall back to the scaled path.
- Native mode requires a window wider than 1920 px; at ≤1080p there is no gain
  (native path is disabled).
- Effects that blur/modify glyphs (synthetic bold, unusual outlines) may fall
  back if NCC drops below the threshold.
- Tested on Windows 10/11 x64 with an NVIDIA GPU and a 2560×1440 window. Other
  sizes work by design (`scale=auto`), but please report any issue.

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

## Resumen en español

Parche no oficial (proxy OpenGL `opengl32.dll`) para *Fate/stay night
REMASTERED* (Steam app 2396980). Mantiene el layout/render de la escena a
1920×1080 y la presenta con Lanczos 5×5 + unsharp configurable, mientras que la
capa de texto (FBO 3) se redirige a un FBO del tamaño de la ventana y los
glifos se re-rasterizan en tiempo real con FreeType (`FT_LOAD_FORCE_AUTOHINT`) a
escala `ancho_ventana / 1920`. La fuente OTF `Helvetica Neue World` se localiza
en la memoria del propio juego, por lo que no se redistribuye ninguna fuente.
El texto en inglés/latino es nativo; otros idiomas/fuentes usan un fallback
escalado que conserva el layout. Instalación: arrastrar `opengl32.dll` (y
opcionalmente `fsn_patch.ini` y `uninstall.bat`) a la carpeta del juego
(`...\Steam\steamapps\common\Blade\`). El `.ini` permite ajustar escala,
tamaños, nitidez y modo Lanczos (por defecto `scale=auto`, válido para 1440p,
4K, etc.; se requiere un ancho de ventana >1920 px para el modo nativo). Para
desinstalar, ejecuta `uninstall.bat` o borra `opengl32.dll` y `fsn_patch.ini`
de la carpeta del juego; no se tocan el `.exe`, guardados, logros ni archivos
de Steam. Código bajo licencia MIT; FreeType embebido bajo licencia FTL (ver
`LICENSE` y `NOTICE`). Proyecto no oficial, sin afiliación con los titulares de
los derechos; no incluye archivos ni claves del juego.
