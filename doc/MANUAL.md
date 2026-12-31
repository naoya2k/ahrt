# AHRT manual

English | [日本語](MANUAL.ja.md)

See the [README](../README.md) for installation. The Japanese manual goes into more detail in places, and
the design notes ([DESIGN.md](DESIGN.md)) and the list of effect values ([TUNING.md](TUNING.md)) are in Japanese.

- [Keys and mouse at a glance](#keys-and-mouse-at-a-glance)
- [Shell and command line](#shell-and-command-line)
- [Settings](#settings)
- [Light, brightness and text](#light-brightness-and-text)
- [Ligatures](#ligatures)
- [HDR output](#hdr-output)
- [Saving the window as an image](#saving-the-window-as-an-image)
- [Recording, playback and video](#recording-playback-and-video)
- [Differences on macOS](#differences-on-macos)
- [Terminal features](#terminal-features)

## Keys and mouse at a glance

| Action | Windows | macOS |
|---|---|---|
| Open the settings window | Alt+Space → Settings, or the right-click menu | Cmd+, or the right-click menu |
| Open a new window | Ctrl+Shift+N, or the right-click menu | Cmd+N (window), Cmd+T (tab) |
| Copy / paste | Select to copy, middle click to paste; Ctrl+Shift+C / V | Cmd+C / Cmd+V |
| Font size | Ctrl+wheel | Cmd+wheel, Cmd++ / Cmd+- (this window only) |
| Screen brightness | Ctrl+Shift+wheel | Cmd+Shift+wheel (this window only) |
| Scroll back | Wheel, Shift+PageUp / PageDown | Same, and Cmd+↑ / ↓ (a line), Cmd+PageUp / PageDown (a page), Cmd+Home / End (top / bottom) |
| Slow motion | Hold Right Ctrl (can be changed in Settings) | Same. Built-in Mac keyboards have no Right Control, so choose Left Control for the slow-motion key in the settings |
| Save the window as an image | Ctrl+Shift+F12 | Cmd+Shift+S, Ctrl+Shift+F12 |
| Reload settings.ini | Ctrl+Shift+F5 | Cmd+R |
| Frame graph | Ctrl+Shift+F11 | (not yet) |

## Shell and command line

The default shell is `C:\cygwin64\bin\bash.exe --login -i` if it exists, otherwise `powershell.exe -NoLogo`.
Change it in the settings window, or pass a command line:

```bash
ahrt.exe wsl.exe ~                    # start with this shell
ahrt.exe --defaults                   # start with the default settings
ahrt.exe --defaults wsl.exe ~
ahrt.exe --settings try.ini           # read and write try.ini instead of the usual settings.ini
```

- `--defaults` goes first. The settings file is neither read nor written, which is handy for comparing looks or taking screenshots.
- `--settings <file>` goes first too. If the file does not exist, AHRT starts with the defaults and creates it when you save.
  Use it to try settings without touching your own.
- `--capture-dir`, `--record`, `--play`, `--export`, `--fps`, `--ss` and `--t` are described
  [below](#saving-the-window-as-an-image).
- New window (Ctrl+Shift+N on Windows) starts another AHRT as a separate process, so one window hanging does not affect
  the other. It reads the saved settings and keeps `--defaults`, `--settings`, `--capture-dir` and the shell given at startup.
  On macOS, new windows and tabs stay in the same process instead (see [macOS](#macos)).

## Settings

Open the settings window from the system menu (Alt+Space → Settings) or the right-click menu. It opens with its top edge level
with the terminal's and shows the AHRT version at the bottom of the *Terminal* tab.
Changes apply immediately and are written to disk only when you press Save. The system menu and the right-click menu also have *Reset terminal…*.
The settings window, menus and messages are in English, or in Japanese when Windows' display language is Japanese;
*Language* at the top of the settings window switches it.

Sparks, lens flare and the new-text effect can each be switched on or off. Speed, brightness, spark brightness, how strongly
new text changes color, flare strength, exposure, fonts and the startup size are all there too.
When the bell rings, a blast of air follows the flash: the screen lunges toward you, warped and doubled, then settles back
(1 second in all). Untick **Blast warps the screen** (`bellShock=0`) to keep only the light.

**Slow motion:** hold Right Ctrl to slow every animation down (to 20 % by default), to see what is going on.

**Rainbow and keywords:** untick **Rainbow on typed text** (`typedRainbow=0`) and typed characters glow softly
in their own color; only finished keywords turn rainbow. Built-in keywords light up when your editor's syntax highlighting colors them.
Add your own in the `[settings]` section of settings.ini, separated by spaces or commas; those light up the moment you finish typing them,
even in a plain shell (case-sensitive, ASCII, two characters or more):

```ini
keywords=TODO, sudo, apt-get
```

**Fine-grained effect values** (spark shape and light, bloom, lens flare and more) are not in the settings window: write them in the
`[tuning]` section of settings.ini (listed in [TUNING.md](TUNING.md), in Japanese). For example, `bulk.intensity=0` and `bulk.white=0`
turn off the white flash of bulk output. **Ctrl+Shift+F5** reloads settings.ini and applies it at once.

**Frame graph:** **Ctrl+Shift+F11** shows or hides a frame graph in the bottom-right corner (or start with `AHRT_FRAMEGRAPH=1`).
It scrolls through the last 300 frames, drawn additively over the text: the cyan line is the frame interval and the orange bars are
the time each frame took to update and draw (0–50 ms, with marks at 60 and 30 fps). It stops when nothing is animating.

## Light, brightness and text

Ordinary text is never touched: tone mapping leaves everything below 0.8 exactly as it was, and bloom only
picks up values above 1.0. Only momentary events — a new glyph, sparks, the bell — go past white and glow.
An auto-exposure pass dims the frame briefly when a lot of light is on screen, like your eyes would.

Because the frame is rendered in HDR and tone-mapped at the end, brightness is a single knob:
**Ctrl+Shift+mouse wheel** scales the light itself (20–300 %), in linear light and before bloom, lifting text without
lifting the black background. Above 100 % ordinary text starts to glow, so it reads as brighter than white:
an orange line that clips to white at its core keeps its orange halo. Moving the window to a dimmer monitor or a
projector mid-talk is one flick of the wheel, and anti-aliased edges brighten cleanly instead of fattening.

The whole pipeline works in linear light: glyph anti-aliasing, fades, additive sparks and the cursor, bloom,
lens flare and exposure all mix as light, and sRGB gamma is applied once at the end. Untick *linear light* in the
settings to compare with gamma-space rendering.
**Bold is light, not thicker strokes**: a bold glyph is drawn with three times its contrast against its own cell
background, so bright bold text glows. Dark bold text on a light background goes below black — negative light —
and that darkness bleeds out like ink, absorbing the light around it. Some programs never switch bold off
(emacs-w32 in a console window, for one), which would make the whole screen glow; for those, set *Bold text* in
the settings to *Heavy* (a bold font) or *Bright* (the basic 8 colors turn bright, like Windows Terminal).
Bold and italic glyphs may overflow their cell rather than being squeezed.

Underlines come in five styles — single, double (`21`), curly, dotted and dashed (`4:1`–`4:5`) — with their own
color (`58`), and are drawn under blanks too.
**Ctrl+mouse wheel** changes the font size (the window resizes, columns × rows stay).
High-DPI screens are drawn sharp: the font size is the size at 100% scaling, and on a 150% screen the text is
rendered at 1.5× the pixels (effects follow, as they scale with the cell). Dragging the window to a screen with
a different scale keeps columns × rows and resizes the window.

## Ligatures

With a ligature font such as Cascadia Code or Fira Code, `->`, `=>`, `!=`, `===`, `<=` and friends are drawn
as joined shapes. When one forms while you type (`-` then `>`), AHRT shows what joined: the `-` and the `>`
hold their own shapes at 1.5× size a little apart for a moment, then snap together and peak as they touch
(the `>` you typed skips its usual 2× pop and firework). At the moment they touch, the arrow
shape appears, big rainbow sparks shoot up and down from the seam, and the whole ligature swells and flashes
through the rainbow as one shape (the whole ligature the same color at each moment). A ligature falling apart does the reverse, more quietly: sparks first,
then the pieces jump apart and settle back, with a small swell and a short glow in the text's own color. Joining and splitting each have their own `[tuning]` values
(`ligature.rainbow=0`, or unticking **Rainbow on typed text**, glows in the text's color instead of a rainbow).

While the cursor is inside a ligature, it turns from a block into a thin bar standing between the two characters.

Untick *Use ligatures* in the settings window (or `ligatures=0`) to turn them off.

## HDR output

On a display with Windows HDR turned on (Win+Alt+B toggles it), AHRT outputs HDR automatically. Ordinary text keeps the "SDR content brightness", while the bell, sparks, bold light and bloom cores glow brighter than white. At startup, on a switch and on reload, a badge such as "HDR 591 nit" shows in the top-right corner for a few seconds, and the title shows it while HDR is on. The `hdr.*` tuning keys set the peak brightness and more.

About the three HDR images in the README:
The middle image is an Ultra HDR JPEG: open it in Chrome or Edge on an HDR display and the bold text lights
up above the page's white (elsewhere it looks like the SDR one). The map on the right shows how far each
pixel goes. Gray is at or below SDR white (160 nit here), and orange, red and purple go above it. On this
591-nit display, ordinary text stays at 160 nit and bold text reaches 506 nit.
These come straight from **Ctrl+Shift+F12** with [`tools/hdr-demo.sh`](../tools/hdr-demo.sh) on screen.
The difference is easiest to see with a lower SDR content brightness, which leaves more room above white.

## Saving the window as an image

**Ctrl+Shift+F12** saves the window as it is shown (to Pictures\AHRT by default; `--capture-dir <folder>` at startup changes it).
In SDR it saves a `.png`. In HDR it keeps the HDR:

- `.jxr`: the raw HDR values
- `-ultrahdr.jpg`: an Ultra HDR JPEG: HDR in Chrome, Edge and other HDR-aware viewers, an ordinary JPEG elsewhere, so you can share it or put it in a README
- `-white.png`: an ordinary screenshot with SDR white as white
- `-peak.png`: the display peak as white
- `-nits.png`: a brightness map: yellow, red, purple above SDR white
- `.txt`: peak brightness and other numbers

The bundled `jxr2uhdr.exe` converts any HDR `.jxr` (such as an Xbox Game Bar Win+Alt+PrtScn capture) to an Ultra HDR JPEG: `jxr2uhdr input.jxr [output.jpg] [--white <SDR white nits>] [--crop x,y,w,h]`. `--crop` cuts out a part, and an output name ending in `.jxr` writes a cropped HDR `.jxr` instead.

## Recording, playback and video

**Recording:** "Start recording" in the system menu (right-click the title bar, or Alt+Space) or the right-click menu writes the shell output and window size changes, with times, to a file; choose it again to stop. It goes to the same folder as captures (Pictures\AHRT or `--capture-dir`) as a dated `.cast` file, and `--record <file>` at startup records from the start. The format is [asciicast v2](https://docs.asciinema.org/manual/asciicast/v2/) (asciinema's), so `asciinema play` can replay it too. AHRT-only events (when Enter was pressed, IME composition and commits, how far you scrolled back with the wheel and the like, cell size, terminal reset) are written as `"ahrt"` events, which asciinema ignores. Keystrokes themselves are not written, but everything that reached the screen is (IME commits included). While recording, the title starts with "● REC". A recording started midway begins with the screen as it was (without the scrollback). `ahrt.exe --play <file>` plays a recording back at its original timing, with no shell. It draws with your current settings and font, so you can watch the same session again with different effects (the motion will be close to, not exactly, what you saw). The window fits the recorded columns and rows; **Space** pauses and resumes, the slow-motion key slows playback too, and Shift+PageUp scrolls back. The title starts with "▶ Playing", "⏸ Paused" or "■ Ended". v2 recordings made with asciinema play as well.

**Exporting frames for video:** `ahrt.exe --play <file> --export <folder>` writes the playback one frame at a time as PNG files (`frame00000.png` on) into the folder, then tells you and closes. The clock advances exactly 1/60 s per frame, so every frame is evenly spaced however long drawing takes (`--fps <n>` changes the rate). On an HDR window the frames map SDR white to white. `--ss <time>` starts partway into the recording and `--t <length>` exports only that long (seconds or `1:30`; `-ss` / `-t` work too, and both also apply to plain `--play`). The folder also gets a `make-mp4.cmd` that turns the frames into `out.mp4` with ffmpeg. To keep thin terminal lines sharp it doubles the size without interpolation (the usual MP4 format, yuv420p, stores color at half resolution in each direction), raises the quality, and fixes the color conversion to BT.709. While exporting, the title starts with "⏺ Exporting" and the progress.

## Differences on macOS

- It starts your login shell (the one set for your account, such as `/bin/zsh`) as a login shell, so `PATH` is set up
  even when started from the Finder. To use another one, pick it in the settings or pass it on the command line:
  `bin/AHRT.app/Contents/MacOS/ahrt /opt/homebrew/bin/fish`.
- The command-line options are the same as on Windows (`--defaults`, `--settings`, `--record`, `--play`, `--export`,
  `--fps`, `--ss`, `--t`, `--capture-dir`); run `bin/AHRT.app/Contents/MacOS/ahrt` with them.
  `--export` draws without a window and writes a `make-mp4.sh` instead of `make-mp4.cmd`.
  Only on macOS: `--play <file> --capture-at <seconds>,<seconds>,…` saves the window image (as with Cmd+Shift+S) when
  playback passes each time, and quits after the last one, to check the HDR output of a recording.
- Settings are saved in `~/Library/Application Support/ahrt/settings.ini` (same format as on Windows).
  **Cmd+,** opens the settings window (also in the right-click menu), and **Cmd+R** reloads the file.
- Keys: **Option** is Meta (for emacs) by default. In the settings you can make only the left or the right Option Meta,
  or neither, so that Option types symbols as usual on macOS (Option+¥ for a backslash, and so on). The ¥ key on
  Japanese keyboards sends a backslash (also a setting). **Cmd+C / Cmd+V** copy and paste, **Cmd+wheel** (or **Cmd++ / Cmd+-**) changes the
  font size and **Cmd+Shift+wheel** the screen brightness. Holding a letter key repeats it instead of showing the accent menu.
- **Cmd+N** opens a new window and **Cmd+T** a new tab (macOS tabs: drag a tab out or in, Window → Merge All Windows).
  **Cmd+1** to **Cmd+8** select that tab, **Cmd+9** the last one, and **Cmd+Shift+]** / **Cmd+Shift+[** the next or
  previous one.
  All of them run in one AHRT; the new shell starts in the folder the front window's shell is in, and the shell given at
  startup is kept. `--record`, `--play` and `--capture-at` apply to the first window only. **Cmd+W** closes one window or
  tab, and **Cmd+Q** asks once about every program still running in any window.
- Font size and brightness changed with the keys or the wheel apply to that window only and are not saved, like the
  window size. The settings window shows and saves the settings new windows start with; changing the font size or the
  brightness there (or reloading the file) applies it to every window.
- On a display that can show brighter than white (EDR, such as a MacBook Pro or a Pro Display XDR), AHRT outputs HDR
  automatically. The badge and the title show the headroom as a multiple of SDR white (such as "HDR ×2.0").
- **Cmd+Shift+S** (or **Ctrl+Shift+F12**) saves the window to `~/Pictures/AHRT`. In HDR it writes `.exr` (the raw HDR values)
  instead of `.jxr`, plus the `-white`, `-peak` and `-nits` PNGs and the `.txt`. Recordings go to `~/Movies/AHRT`
  (Terminal menu → Start Recording).
- The language follows the macOS language. When *Language* in the settings is set to Japanese or English, the menus
  macOS adds itself (tabs, window tiling) follow it too, from the next start.
- Not on macOS yet: the frame graph.

The Homebrew formula lives in the [naoya2k/homebrew-ahrt](https://github.com/naoya2k/homebrew-ahrt) tap;
`tools/homebrew/ahrt.rb` is a copy of it.

## Terminal features

- ConPTY with bash (Cygwin), PowerShell, cmd or WSL; xterm-256color, 256 colors and true color
- The shell gets `TERM_PROGRAM=ahrt` and `TERM_PROGRAM_VERSION` (such as `0.15.0`), so `.bashrc` and other scripts can tell they run inside AHRT
- Alternate screen, scroll regions, bracketed paste, application cursor keys
- Mouse reporting for apps that ask for it: clicks, drags, hover and the wheel (`?1000` / `?1002` / `?1003`, SGR `?1006`).
  A click sent to the app throws a few small sparks. Hold Shift to select text instead; nothing is sent while the IME is composing
- Synchronized output (`CSI ? 2026 h/l`): a screen the app wraps in it animates as one update, not in pieces
- Full-width (CJK) characters, surrogate pairs and color emoji
- Character widths follow one of two rules, both built from Unicode data (`src/unicode_width.h`, regenerated with `tools/gen_unicode_width.py`): the **Unicode rule** (East Asian Width W/F = 2 cells, combining and format characters = 0, else 1; like wcwidth on Linux and macOS, used to play asciinema recordings) and the **ConPTY rule** (exactly what Windows ConPTY puts in its buffer: measured over every character, it differs from the Unicode rule only in that nothing is zero-width and the flag letters 🇦–🇿 take 2 cells; used for ConPTY output and AHRT's own recordings). 🕯 🌡 🖥 and other text-style emoji are 1 cell
- Bold (three ways, see above), italic, and underlines: single, double, curly, dotted, dashed, with their own color
  (`58`; colon forms like `4:3` and `58:2::r:g:b`)
- Programming-font ligatures (on by default; untick *Use ligatures* in the settings window, or `ligatures=0`).
  These fonts keep one glyph per cell and swap in contextual forms (OpenType `calt`), so AHRT shapes each run of
  same-style half-width text with DirectWrite and draws each cell with the glyph it gets; every character still
  slides, glows and fades on its own. Colors do not break a ligature; bold/italic boundaries and wide characters do
- Modifier combinations for arrows, editing keys and F1–F12, encoded the way xterm does
- Ctrl+Alt+letter sends ESC + control character (C-M-a is `ESC ^A`), even on keyboard layouts where Windows makes no character for Ctrl+Alt.
  Keys with no traditional encoding, such as Ctrl+Alt+% or Ctrl+;, send nothing by default; tick the modifyOtherKeys box in the settings window
  (`modifyOtherKeys=1` in `[settings]` of settings.ini) to send them in xterm's modifyOtherKeys form (`ESC [ 27 ; mod ; code ~`), which emacs reads (C-M-% for query-replace-regexp).
  ConPTY does not pass on the app's request for this form (`CSI > 4 ; 1 m`), so it is a setting; in bash those keys would type stray text
- Selection and copy/paste, with the same mouse defaults as mintty: selecting copies, middle click pastes,
  right click opens a menu (also Ctrl+Shift+C / V, or the system menu). Double-click selects a word,
  triple-click a whole line (a wrapped line as one). Drag to the top or bottom edge of the window to scroll and keep
  selecting (faster the further past the edge, and the longer you hold). The selection stays on its text when you
  scroll, and the minimap shows it as a blue band. To adjust it afterwards, move the mouse to either end: the end lights
  up and can be dragged (hold Shift while an app is using the mouse). Shift+click moves the nearer end there
- Closing the window while programs are running in the shell (background jobs too) asks first and names them; an idle shell
  closes at once. Programs detached from the terminal (`ssh-agent`, `setsid`) survive closing, so they don't count.
  Untick *Ask before closing while programs are running* in the settings (`confirmClose=0`) to turn it off
- Apps can write to the clipboard with OSC 52 (`ESC ] 52 ; c ; base64 BEL`), so copying in emacs, vim or tmux — even over ssh — puts the
  real text on the Windows clipboard, without the `\` continuation marks you get by selecting on screen. A tip shows how many characters
  were copied. Reading the clipboard is never answered (ConPTY does not pass the request on anyway), as in most terminals.
  Turn writing off on the Terminal tab of the settings window (`clipboardWrite=0`). For `emacs -nw`, add
  `(setq xterm-extra-capabilities '(setSelection))` to `~/.emacs`, since ConPTY answers emacs's capability query itself
- Apps can set the window title with OSC 0 / 2. The title bar is built from two formats on the Terminal tab of the settings window:
  one while the app has set a title (`titleFormat`, default `{title}{hdr}`) and one while it has not (`titleFormatEmpty`, default `{app}{hdr}`).
  `{title}` is the app's title, `{size}` cols×rows, `{app}` `AHRT`, `{hdr}` the HDR brightness while in HDR. Set both to `{app}` to keep the title fixed.
  Reading the title back (`CSI 21 t`) is never answered
- 10,000 lines of scrollback, with a minimap of the latest 2,000 lines on the right while you scroll back (`minimap.lines` in `[tuning]`; further back, the minimap follows you, and a thin bar at its right edge shows the place in the whole scrollback; colored text such as prompts, errors and diffs glows through the bloom, the viewed range is a band of light, and the minimap fades in and out; click or drag on it to jump around, drag past its top or bottom to go further, or use the thin bar to jump anywhere)
- While there is text in an IME composition, keys the IME lets through (such as Ctrl+B, which MS-IME doesn't use)
  are dropped instead of moving the shell's cursor out from under it

Not there yet: combining characters, mouse reporting in pixels (`?1016`).
