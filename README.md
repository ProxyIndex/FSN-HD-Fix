# fsn-hd-text — texto nativo a alta resolución para Fate/stay night REMASTERED

Parche no oficial (proxy OpenGL `opengl32.dll`) que hace que el texto de
*Fate/stay night REMASTERED* (Steam app `2396980`) se renderice a la resolución
real de la ventana (1440p, 4K, etc.) en lugar de rasterizarse a 1080p y
escalarse. No modifica el `.exe`, ni los assets, ni los guardados/logros.

> **Español / English**: documentación en español; al final hay un resumen en inglés.

## Qué hace

El motor KirikiriZ/AGES de este juego renderiza internamente a 1920×1080 y
escala el framebuffer a la ventana con filtrado bilineal. Eso emborrona el texto
(a 2560×1440 el upscale es 1,33×; a 4K, 2×).

Este proxy:

1. **Escena**: mantiene el layout/render de la escena a 1920×1080 y la reescala
   en el presente final a la resolución de la ventana con Lanczos 5×5 +
   unsharp mask configurable (GLSL).
2. **Texto nativo**: redirige la capa de texto del motor (FBO 3 / textura 14) a
   un FBO propio del tamaño de la ventana y, en cada dibujo de glifos, sustituye
   el atlas FreeType de 1024² del motor (glifos a 40/44 px) por un atlas
   re-rasterizado en tiempo real a la escala de la ventana con **FreeType**
   (mismo modo *autohint* que usa el motor). Las UVs de los vértices se
   reescriben al vuelo; la geometría/layout del motor no cambia.
3. **Fuente**: no se distribuye ninguna fuente. FreeType está embebido en
   `opengl32.dll` (licencia FTL) y el proxy localiza el OTF `Helvetica Neue
   World / Roman` que el propio juego ya tiene cargado en memoria (o, como
   alternativa, un fichero indicado en `fsn_patch.ini` o en `fsn_fonts\`).
4. **Fallbacks**: si un glifo no coincide (otros idiomas/fuentes), se reescala
   bilinealmente la celda original manteniendo el layout. Si la ventana mide
   ≤1920 px de ancho, el texto nativo se desactiva y queda el presente con
   Lanczos.

Probado con los textos en inglés/latino (fuente US). Japonés/chino usan el
fallback escalado (no nativo).

## Instalación (arrastrar y jugar)

1. Descarga la release y descomprímela.
2. Copia estos archivos en la carpeta del juego
   (`...\Steam\steamapps\common\Blade\`):
   - **`opengl32.dll`** (obligatorio; el parche completo con FreeType embebido)
   - `fsn_patch.ini` (opcional; valores por defecto si no está)
   - `uninstall.bat` (opcional; para desinstalar con doble clic)
3. Inicia el juego. Para el modo nativo, usa una ventana/ventana completa de más
   de 1920 px de ancho (2560×1440, 3840×2160, 3200×1800, etc.); la escala se
   calcula automáticamente (`ancho_ventana / 1920`).

No hace falta instalar Python, ni `opengl32s.dll`, ni extraer fuentes.

## Configuración (`fsn_patch.ini`)

Todas las claves son opcionales. Ejemplo completo comentado en
[`fsn_patch.ini`](fsn_patch.ini):

```ini
[text]
enabled=1
scale=auto              ; auto = ancho_ventana/1920; o fijo (p.ej. 2.0)
sizes=44,40,38,20,18    ; tamaños base del motor (KAGTextConfig US)
;font=fsn_fonts\HelveticaNeueWorld-55Roman.otf   ; opcional (si no, autodetección en memoria)
;char_ranges=0x20-0x24F,0x2000-0x206F,...

[present]
lanczos=1               ; 1 = Lanczos 5x5 + sharpen en la escena, 0 = bilineal
sharpness=0.60

[debug]
log=0                   ; 1 = escribe fsn_gl_trace.log / fsn_shaders.log
```

Cambios de resolución en caliente: el proxy recrea el FBO de overlay y el atlas
hi-res automáticamente.

## Desinstalación

- **Automática**: ejecuta `uninstall.bat` (en la carpeta del juego). Borra
  `opengl32.dll`, `fsn_patch.ini`, logs de depuración, y la caché temporal
  `%TEMP%\fsn_hd_text`; después puedes borrar `uninstall.bat`.
- **Manual**: cierra el juego y borra `opengl32.dll` (y `fsn_patch.ini` si lo
  añadiste) de `...\common\Blade`. Opcionalmente borra `%TEMP%\fsn_hd_text`.

El `.exe` y el resto de archivos del juego no se tocan: al quitar el proxy el
juego vuelve a usar el `opengl32.dll` del sistema. Guardados, configuración y
logros no se modifican.

## Compilar desde fuente

Requisitos: Windows x64, Visual Studio Build Tools (MSVC x64, `rc.exe`,
`ml64.exe`) y Python 3 (solo para generar exports/stubs en el build).

```bat
build.bat
```

Genera `dist\opengl32.dll` (con `libfreetype.dll` embebido como recurso 101) y
copia el `.ini`, `uninstall.bat` y `README.txt` a `dist\`. El workflow de GitHub
Actions (`.github/workflows/build.yml`) compila y sube `dist/` como artefacto.

Estructura:

- `src/opengl32_proxy.cpp`: proxy OpenGL (hooks, presente GLSL, carga del GL real
  desde `%TEMP%`).
- `src/hi_text.inc`: capa de texto nativa (FreeType en runtime, escaneo de la
  fuente en memoria, matching de glifos, atlas hi-res, `.ini`).
- `src/gen_all.py`, `src/exports.json`, `src/embed.rc`: generación de exports,
  stubs MASM y recurso de FreeType.
- `third_party/freetype/`: `libfreetype.dll` (x64, 2.14.3) y licencia FTL.

## Cómo funciona (detalles técnicos)

- Motor: OpenGL 3.1 compat + GLFW; 5 FBOs 2048²; capa de texto = FBO 3/textura
  14 (atlas de glifos 1024² subido desde CPU, glifos FreeType *autohint* a
  40/44/38/20/18 px); presente propio con 2 capas (escena + overlay).
- El proxy intercepta `glViewport`, `glBindFramebuffer`,
  `glFramebufferTexture2D`, `glTexImage2D/glTexSubImage2D` (espejo del atlas
  del motor), `glDrawArrays` (reescritura de UVs), y sustituye el draw final.
- Identificación de glifos: se generan máscaras de referencia low-res con
  FreeType (`FT_LOAD_FORCE_AUTOHINT`) para los tamaños de `sizes` y los rangos
  de `char_ranges`; cada celda nueva del atlas se compara por dimensiones +
  NCC (≈0,994–0,997 con la fuente del juego).
- Rasterizado hi-res: `FT_Set_Char_Size(px_base * k)` en 26.6 + autohint; el
  resultado se empaqueta en un atlas 4096² y se sube por zonas.
- La fuente se localiza la primera vez que hace falta: escaneo de memoria del
  proceso buscando OTF (`OTTO`), validación con `FT_New_Memory_Face` y nombre de
  familia `Helvetica Neue World`; ~0,5 s una sola vez. Fallback: fichero del
  `.ini` o `fsn_fonts\HelveticaNeueWorld-55Roman.otf`.
- El `opengl32.dll` real del sistema se copia a `%TEMP%\fsn_hd_text\` con otro
  nombre (el cargador de Windows no permite cargar dos `opengl32.dll` con el
  mismo nombre base) y FreeType se extrae del recurso embebido a esa misma
  carpeta.

## Validación (2560×1440)

Medido sobre `glReadPixels` real del framebuffer con la línea de diálogo del
prólogo, ROI de texto (1472×65 px):

| Versión | grad p99 | lap_var | FFT HF r>0.5 | borde mediano | ≥3 px | ≥4 px |
|---|---|---|---|---|---|---|
| Original 1080p → 1440p (bilineal del motor) | 109 | — | — | 3 px | 54 % | — |
| Proxy solo cosmético (Lanczos+sharpen) | 133 | 1756 | 0,0237 | 2 px | 47,9 % | 4,5 % |
| **Texto nativo (runtime FreeType)** | **173** | **3234** | **0,0461** | **2 px** | **25,6 %** | **0,87 %** |
| Referencia 1920×1080 nativo | 192 | — | — | 2 px | 17 % | — |

Probado: 2560×1440 (`scale=auto`, k=4/3), ruta k=2 forzada con `scale=2.0`
(overlay 3840×2160, válido para 4K), avance de líneas con glifos nuevos
(`. , d u E v m`), sin fallbacks.

## Limitaciones

- Solo texto en inglés/latino (fuente US HelveticaNeueWorld) es nativo. Otros
  idiomas (JP/CN) o fuentes distintas caen al fallback escalado.
- El modo nativo requiere ancho de ventana > 1920 px; a ≤1080p no hay ganancia
  (se desactiva).
- Efectos que emborronen/modifiquen glifos (negrita sintética, contornos raros)
  pueden caer al fallback si el NCC baja del umbral.
- Probado en Windows 10/11 x64 con GPU NVIDIA y ventana 2560×1440. Otros
  tamaños funcionan por diseño (`scale=auto`), pero reporta cualquier problema.

## Licencia y avisos

- Código: licencia MIT (ver [`LICENSE`](LICENSE)).
- FreeType embebido: FreeType Project License (ver
  [`third_party/freetype/FTL.TXT`](third_party/freetype/FTL.TXT) y
  [`NOTICE`](NOTICE)).
- Proyecto no oficial, sin afiliación con TYPE-MOON, Aniplex, Nitroplus ni
  Steam. No se incluye ningún archivo, fuente, código ni clave del juego; usa tu
  propia copia legal. *Fate/stay night* y sus assets son propiedad de sus
  respectivos titulares.

---

## English summary

Unofficial OpenGL proxy (`opengl32.dll`) for *Fate/stay night REMASTERED*
(Steam app 2396980). It keeps the engine's 1920×1080 layout and presents the
scene with Lanczos 5×5 + unsharp, while the text layer (FBO 3) is redirected to
a window-sized FBO and glyphs are re-rasterized at runtime with FreeType
(`FT_LOAD_FORCE_AUTOHINT`) at `window_width / 1920` scale. The game's own loaded
`Helvetica Neue World` OTF is located in process memory, so no font files are
redistributed. English/Latin glyphs are native; other fonts/languages fall back
to bilinear upscale. Drop `opengl32.dll` (plus optional `fsn_patch.ini` /
`uninstall.bat`) into the game folder; edit `fsn_patch.ini` if you need to
override scale/sharpness (defaults are automatic for any width > 1920). Run
`uninstall.bat` or delete the added files to remove it. MIT licensed code;
embedded FreeType under the FTL. Not affiliated with the game's rights holders.
