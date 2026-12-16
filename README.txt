fsn-hd-text - native high-resolution text for Fate/stay night REMASTERED
=======================================================================

INSTALL (drag & drop):
  1. Copy opengl32.dll into the game folder:
       ...\Steam\steamapps\common\Blade\
     (optional: copy fsn_patch.ini to customize; copy uninstall.bat to remove it later)
  2. Launch the game in a window/fullscreen wider than 1920 px (2560x1440, 3840x2160, ...).
     Scale is automatic: window_width / 1920. 1920x1080 and below keep the normal renderer.

WHAT IT DOES:
  - Draws the game text at the real window resolution (2560x1440, 4K, ...) instead
    of upscaling it from 1080p.
  - Skips the startup notice/warning screen (fiction / content notice shown when
    the game launches). Enabled by default; set skip_notice=0 in [boot] inside
    fsn_patch.ini to see the notice again.
  - Fullscreen fix: in Fullscreen mode the game stays visible and flicker-free
    when it loses focus (second monitor, Alt+Tab, Win+Shift+S snip overlay)
    instead of minimizing itself. Enabled by default; set keep_fullscreen=0 in
    [display] inside fsn_patch.ini for the original behaviour.
  - Back to Title fix: returning to the title flow no longer glitches with a
    white/blue frame; the scene reloads normally with native text intact.
  - Scene transition polish: the picture no longer jumps a couple of pixels
    when the "Scene loaded." label fades out (upscaler matches the engine's
    own composite geometry).

UNINSTALL:
  Run uninstall.bat (deletes opengl32.dll, fsn_patch.ini, debug logs and the
  %TEMP%\fsn_hd_text cache), or just close the game and delete opengl32.dll
  (and fsn_patch.ini if you copied it) from the game folder.

NOTES:
  - No game files, saves or Steam data are modified. Saves/achievements intact.
  - Native text is provided for the English/Latin US font; other languages use a
    scaled fallback that keeps the correct layout.
  - In Fullscreen the game shows "-" on the Display Resolution row (the game uses
    the desktop resolution and disables that row in Fullscreen); switch to
    Windowed to pick a resolution.
  - fsn_patch.ini is optional; defaults are used when missing (scale=auto,
    sharpness=0.60, sizes=44,40,38,20,18, skip_notice=1, keep_fullscreen=1).
  - Code: MIT license. Embedded FreeType: FreeType Project License (see NOTICE /
    third_party/freetype/FTL.TXT in the repository).
  - Unofficial fan project, not affiliated with TYPE-MOON / Aniplex / Nitroplus / Steam.
