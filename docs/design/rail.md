# Monis design language — "Rail"

Chosen by the user on 2026-09-27. Monis is not a copy of Windows, macOS or a Linux desktop:
no taskbar, no Start button, no dock, no menu bar. Calm graphite surfaces, ONE warm accent
(amber), content first, keyboard and mouse equally first-class.

## 1. Tokens (include/monis/theme.h is the single source of truth)

| token            | value      | use |
|------------------|------------|-----|
| bg.base          | #0E0F11    | wallpaper base, lock screen |
| surface.rail     | #16171A    | the rail, sheets attached to it |
| surface.window   | #1B1C20    | window body + top region (one surface, no separate title bar) |
| surface.raised   | #23252A    | controls, fields, list hover, command bar results |
| surface.overlay  | #1F2024 @ 96% | command bar, toasts, popovers |
| line             | #2A2C32    | 1 px separators / window outline |
| text.hi          | #ECEDEF    | focused titles, headings |
| text             | #C9CBD0    | body |
| text.dim         | #8C8F97    | secondary, unfocused titles, idle glyphs |
| text.faint       | #5C5F67    | hints, placeholders, window dots |
| accent           | #F5A524    | the only brand colour: focus, selection, running marks, primary buttons |
| accent.hover     | #FFB84D    | |
| accent.press     | #D98B10    | |
| accent.ink       | #1A1204    | text on accent |
| accent.soft      | accent @ 14% | selection backgrounds, focus halos |
| danger           | #F2706B    | close hover, destructive |
| ok / info        | #4ADE80 / #60A5FA | status only |

Per-app accent (appears ONLY as the 3 px top edge of the app's windows and its toast edge):
Terminal #A3E635 · Web #60A5FA · Files #F5A524 · Notes #F472B6 · Calculator #A78BFA ·
Monitor #34D399 · Settings #94A3B8 · Snake #FB923C · About #F5A524.

Radii: window 12 · command bar 12 · controls 8 · list rows 8 · chips/pills 999.
Elevation: focused window shadow 0/12/32 px black 45%; unfocused 0/8/20 black 25%; popovers 0/10/28 black 40%.
Spacing unit 4 px; standard paddings 8/12/16/24.

Type: Inter (UI) — 11 caps (tracking +1.5, window titles/section labels), 13 body, 15 emphasis,
20 section title, 28 display, 72 lock clock (Light). JetBrains Mono (OFL) for time, numbers in
the rail, terminal, code. No other fonts.

Icons: one line-glyph family, 2 px strokes, round caps/joins, 24 px grid (rendered 20/24/28),
monochrome text.dim; tinted text.hi on hover, app accent when that app is focused. No coloured
app tiles anywhere. Glyphs: orbit (Monis mark), terminal, globe, folder, note, calculator,
pulse (monitor), sliders (settings), snake, info, wifi(0-3), battery, volume, moon, power,
search, close, minimise, maximise, back, forward, reload, home, plus.

## 2. The Rail (left edge, full height)

- Width 56 px at >=900 px screen height, 52 px below. surface.rail, 1 px line on its right.
- Top: the Monis mark (orbit glyph, amber) 28 px — click/Super/Ctrl+Space opens the Command bar.
- Pinned apps: glyph buttons 40x40 (radius 8), gap 4. Running app: a 3x18 px amber bar on the
  rail's left edge beside the glyph. Focused app: glyph tinted with its app accent.
  Hover: surface.raised background + a label chip (Inter 13, surface.overlay, radius 8) to the
  right of the rail after 400 ms.
  Several windows of one app: click cycles them.
- Workspaces (middle, above the status block): 4 bars 12x3 px stacked with 6 px gaps; current one
  amber, occupied ones text.dim, empty ones text.faint. Click switches.
- Status block (bottom): wifi glyph, battery (if present), volume, then the time in JetBrains Mono
  on two lines ("14" / "32", 13 px text) and the day number in 11 px text.dim.
  Click anywhere in it opens the Status sheet.

## 3. Command bar (replaces any start menu)

- Centred horizontally, 18% from the top; 600 x 48 px, radius 12, surface.overlay, amber caret,
  placeholder "Ask Monis or run anything…" text.faint. Opens with a 140 ms fade + 8 px drop.
- Results (max 8 rows, 40 px each, radius 8, selected row surface.raised with a 2 px amber bar):
  apps (fuzzy name match), settings pages ("wifi", "wallpaper", "display"…), files under /home,
  inline calculator ("21*2" → "= 42", Enter copies), "> cmd" runs a shell command in a new
  Terminal, "? words" or any unmatched text → "Search the web for …" (opens the browser).
- Keys: Up/Down, Enter, Esc, Tab cycles result groups. Mouse works on everything.

## 4. Windows

- Frameless cards, radius 12, surface.window, 1 px line outline, elevation per focus.
- Top region 34 px is part of the window surface (not a separate bar) and is the drag handle.
  A 3 px app-accent edge runs along the very top inside the rounded corners.
- Title: Inter 11 caps, tracking +1.5, left at 16 px; text.hi when focused, text.dim otherwise.
- Controls: three 8 px dots at the right (minimise, maximise, close), text.faint. When the
  pointer is over the top region the dots become glyph buttons (−, ▢, ×) 24x24; close hover
  = danger background, white glyph.
- Double-click top region = maximise (inside the area right of the rail). Snapping to left/right
  halves and top = maximise, with an accent.soft preview.
- Motion: open 160 ms (scale .96→1, fade), close 120 ms, minimise 180 ms toward the app's rail
  glyph, workspace switch 220 ms horizontal slide. Ease-out cubic everywhere.

## 5. Sheets, toasts, lock screen

- Status sheet: slides out from the rail (anchored to the status block), 320 px wide, surface.rail,
  radius 12 on its right side only. Sections: Network (current SSID + signal, list, "Settings…"),
  Sound (volume slider), Display (brightness slider, "Dim" toggle), Power (Lock, Restart, Shut down).
  Section labels in 11 px caps text.dim.
- Toasts: slide out horizontally from the rail near the bottom, 320 px, surface.overlay, radius 12,
  3 px app-accent left edge, title 13 text.hi + body 13 text.dim, auto-dismiss 5 s, stack upward.
  Kernel API for apps: WINCTL_NOTIFY(title, body).
- Lock / sign-in: bg.base with the wallpaper glow, Inter 72 Light clock centred, date 15 text.dim
  below, small amber orbit mark + "Monis" 13 caps at the bottom; any key/click → the orbit ring
  animates and the desktop fades in (240 ms).

## 6. Wallpaper "Graphite Glow" (default, generated at build time)

bg.base, one large soft amber radial glow top-right (~9% opacity, radius 70% of width), a faint
cool blue glow bottom-left (~5%), film grain ±2 LSB. Alternates: Ember (warmer, glow centre),
Slate (neutral, no glow), Night (near-black, thin amber horizon line). No photos.

## 7. Apps (libgui follows the tokens)

- Buttons: radius 8, surface.raised, text; primary = accent bg + accent.ink text; hover lightens.
- Text fields: surface.raised, 1 px line, focus = 2 px accent ring, placeholder text.faint.
- Toggles: pill, off = surface.raised, on = accent. Sliders: 4 px track line, accent fill, 14 px knob.
- Lists: rows 32-40 px, radius 8 hover surface.raised, selection accent.soft + text.hi.
- Section headers: 11 px caps text.dim. Sidebars (Settings, Files): surface.rail colour, 200 px.
- Browser chrome: tabs are text labels with a 2 px amber underline for the active tab (no boxes);
  address field pill surface.raised; toolbar uses the line glyphs; loading = thin amber line under
  the toolbar.
- Terminal: bg #121316, text #C9CBD0, cursor amber, JetBrains Mono.

## 8. Familiar & finished (user direction, 2026-10-01)

The Rail, command bar and window cards stay exactly as designed. Everything AROUND them must feel
like a mature, familiar OS — "OK, that is a decent-looking OS" — familiar to Windows users without
copying Windows' look. Concretely:

- Familiar behaviour (Windows muscle memory works): Alt+Tab switcher (a centred overlay of live
  window thumbnails + titles, amber focus ring), Alt+F4 closes, Super opens the command bar,
  Super+D shows the desktop, Super+E opens Files, Super+Left/Right/Up snap/maximise, Ctrl+C/V/X/Z
  everywhere text exists, right-click context menus (desktop: Change wallpaper / Display settings /
  Open Terminal here; files: Open, Rename, Delete, Copy path, Properties), drag-and-drop in Files,
  double-click to open, F2 rename, Delete key, Enter to open.
- Pointer: a modern cursor set (arrow, hand, I-beam, resize ↔ ↕ ⤡ ⤢, move, wait spinner) drawn
  crisp and anti-aliased with a soft 1 px dark outline + small shadow, at 1x and 2x.
- Context menus & popovers: surface.overlay, radius 10, 6 px padding, rows 32 px with icon + label
  + right-aligned shortcut in text.faint, separators, hover surface.raised, 120 ms fade.
- Files app = a proper explorer: navigation sidebar (Home, Desktop, Documents, Downloads,
  Pictures, Music, Linux files, Trash), a path/breadcrumb bar with back/forward/up, search field,
  view switcher (grid with large file-type icons / list with columns Name · Modified · Type · Size,
  sortable), a details/status strip, file-type icons in the line-glyph family with a coloured
  type badge (image, video, audio, document, archive, code, executable, folder).
  Image thumbnails in grid view.
- Settings = a real settings app: left navigation with glyph + label (System, Display, Network &
  Wi-Fi, Bluetooth, Personalisation, Apps, Accounts, Time & language, Accessibility, Privacy,
  Update, About), content as cards (radius 12, surface.raised) with title, description and the
  control on the right — the familiar modern-settings layout in Monis colours.
- Dialogs: modal sheets (radius 12) with a dimmed backdrop, title, body, right-aligned buttons
  (primary amber), Enter/Esc work. Used for confirmations ("Delete 3 files?"), errors, and app
  "Save changes?" prompts.
- Every app gets: a real app icon in the rail glyph style, a window minimum size, remembered size
  and position, keyboard focus visible, scrolling with smooth wheel + scrollbar that appears on
  hover (6 px, rounded), no clipped or overlapping text anywhere, empty states with a glyph and a
  sentence ("This folder is empty") instead of blank space.
- Desktop: the wallpaper must look rich, not empty: a refined Graphite Glow (deeper amber/blue glow,
  subtle grain) plus 2–3 more polished presets; optional desktop clock/date widget top-right
  (Inter 72 light / 15 dim) toggled in Personalisation. Desktop shows icons for Home and Trash
  only if enabled.
- Text polish: consistent sizes from §1 only, sentence case, ellipsis for overflow, tabular
  numbers in clocks/tables, never default-looking monospace in UI except where code/time.
- Motion: everything that appears animates (popovers, menus, dialogs, toasts, Alt+Tab) with the
  §4 timings; nothing pops.
- Sound later: subtle notification/error sounds once the audio driver exists.

## 9. Do / don't
- Do keep amber rare: focus, selection, running marks, primary actions. Never large amber areas.
- Don't add borders to separate things that spacing can separate.
- Don't reintroduce taskbars, start menus, docks, traffic lights or Windows caption buttons.
