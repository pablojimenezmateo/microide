# Colour themes

A colour theme is one text file that sets every colour microide paints. Nothing
is derived from another theme and nothing is optional, so a file either paints
exactly what it says or it is refused.

## The file

```
dark My Theme
# a comment line
window_background        #080b11
overlay_backdrop         #000000aa
...
```

- The first line that is not blank or a comment is the header: the polarity,
  then the display name. The polarity is one of `dark`, `light`,
  `dark-contrast` and `light-contrast`. It decides which way `toggle-theme`
  goes and which built-in stands in for the file when it is refused.
- Every other line is `key colour`. A colour is `#rrggbb`, or `#rrggbbaa`
  for a role drawn over something else. The terminal colours and the project
  colours must be opaque.
- A line starting with `#` is a comment; blank lines are skipped.
- A file over 64 KiB is refused.

### Keys

All 78 keys are required:

- Every `render::Theme` role by its field name, for example `window_background`,
  `chrome_text`, `editor_background`, `syntax_keyword`, `diff_added`,
  `diagnostic_error` and `breakpoint`. `selection_strong` is not a key: it is
  `selection_fill` composited over `surface_background`.
- `terminal.foreground`, `terminal.background`, `terminal.cursor`,
  `terminal.selection`: the terminal's default text and background, its caret
  and its selection.
- `terminal.ansi0` … `terminal.ansi15`: the terminal's sixteen palette colours.
  A cell coloured from the palette keeps the entry, not the colour, so a theme
  switch recolours text already written (see `ui-design-system` spec).
- `project.0` … `project.9`: the project colours. A project's root picks one by
  a stable hash of its path (`ProjectColorIndex`); its tab badge and its accent
  use that colour of the current theme.

`assets/themes/dark.theme` is the reference: copy it to start a theme.

### Refusal

A missing key, an unknown key, a key set twice, a colour that does not parse, an
alpha on an opaque key, or a bad header refuses the whole file. The reason names
the line and the key, for example
`Theme not loaded: mine.theme: line 16: unknown key 'boarder'`. The file is named
alone: every user theme is in the one folder, and a full path pushes the line and
key off the end of the toast.
Missing keys are counted, and the first one is named.

The reason is a warning toast, told once:

- when the file is picked (`colorscheme mine`, the picker, the setting), and the
  current theme stays;
- on `theme-reload`, for every refused file. If the refused file is the theme in
  use, nothing on screen changes: its last good colours stay until the file
  loads again (edit, reload, typo must not flip the window to another theme);
- at startup only when the refused file is the saved theme. There are no last
  good colours then, so the first built-in of the file's polarity paints
  instead (`ThemeCatalog::FallbackFor`): High Contrast Dark for a
  `dark-contrast` file, Soft Dark or Light otherwise, and Light for a
  `light-contrast` file while there is no such built-in.

A saved theme with no file paints the default, Soft Dark, and startup says so
once: `Theme 'paper' was not found in the themes folder; using Soft Dark.`

The saved choice is kept while another theme stands in for it, and
`theme-reload` paints it as soon as its file loads. The setting's value, the
Settings row, the picker's current theme and the paint always name the theme on
screen (`ThemeService::ActiveId`).

## Where themes come from

- **Built-ins.** `dark-soft` (Soft Dark, the default), `dark` (Dark), `light`
  (Light) and `dark-contrast` (High Contrast Dark): `assets/themes/<id>.theme`
  for each id in
  `MICROIDE_BUILTIN_THEME_IDS` (`CMakeLists.txt`), embedded at build time by
  `cmake/EmbedThemes.cmake` into `BuiltinThemes.cpp`. A built-in that does not
  parse aborts at startup, and `ThemeTests` parses every one. They come first, in
  that fixed order.
- **User themes.** `<config dir>/microide/themes/*.theme`
  (`render::UserThemeDirectory()`; `~/.config/microide/themes/` on Linux). The id
  is the file name without `.theme`, and they follow the built-ins, ordered by
  display name. A user file with a built-in's id replaces that built-in in its
  place; a refused one leaves the built-in.
- **Not plugins.** `ctx.themes.add` was removed. A plugin calling it fails to load
  with a message saying a theme is a file.

`theme-reload` reads the folder again and re-applies the current theme, so an
edited file shows without a restart.

## The contrast gate

`render::CheckThemeGate` (`src/render/ThemeGate.cpp`) holds every pair a theme
must keep readable, each with its minimum WCAG ratio: text roles on each surface
they are drawn on, the accent as text and as a fill, the gutter, syntax on the
editor and on the selection, current-row and find washes, text on those washes,
each diagnostic and diff tone on its 14% wash, borders, raised surfaces, and the
terminal palette. A `*-contrast` polarity is held to a second, stricter column.
The gate holds minimums only: how strong a wash or fill may be is the theme's
choice, and the text rules on the washes already keep them behind the text.
ThemeTests runs it on every built-in, which must pass. A user file that parses
but fails it still loads and can be chosen: the built-ins sit close to the
minimums, so almost any edit of a background trips some pair, and refusing the
file would make its author fix one pair per reload. The app warns instead, with
one toast naming the file, the count and the first failing pair:

```
dim.theme: 3 contrast warnings, first: no project open: text_muted on editor_background 1.82 < 4.50
```

It warns on `theme-reload`, one toast per file with failing pairs (more than
three files give one toast, `N themes have contrast warnings`), and when the
theme is chosen (`colorscheme`, the picker's Enter, the Settings row, not a
preview). Startup says nothing about contrast, even for the saved theme: the app
keeps no record of what it warned about, so a warning at every start for an
unchanged file is the alternative. Each toast's Details opens the `Theme contrast`
output channel, which lists every failing pair of every user file, one per line
as `microide_theme_check` prints them, and is rewritten at each reload. Only
format faults and missing files are refused (see Refusal).

With a folder open, the project's colour (`project.0` to `project.9`, picked by a
hash of the root) is blended into `accent` and replaces `chrome_active`,
`row_highlight`, `selection_fill`, `search_match`, `search_match_active` and
`terminal.selection` (`render::ApplyProjectAccent`). A file's own values for
those six apply only with no folder open. So the gate checks the file as written
("no project open"), then once per project colour the pairs that read a rewritten
role ("project 4: …"). To change a project window's selection or find washes,
change `project.N`; each built-in file says so in its header comment.

`microide_theme_check <file.theme>...` (built with the app) prints every failing
pair, the same lines as the Details channel, without starting the app: the loop for a palette is to edit the
file, run the check, then shoot it with the gallery.

## The gallery

`tools/qa/theme-gallery.py` shoots every theme over the same scenes and writes
contact sheets: the editor with syntax, a selection, find and a diagnostic of
each severity; a diff and a merge; Changes; the command palette; a menu; a toast
of each tone; a hover card; Settings; the markdown reading view; and a terminal
running a 16-colour, 256-colour and true-colour test with bold, dim, italic,
underline, inverse and strike.

```sh
tools/qa/theme-gallery.py                                    # every theme, every scene
tools/qa/theme-gallery.py --theme-file ~/try/dark-soft.theme --theme dark-soft --scene editor
```

Each scene starts its own app (private Xvfb, config and HOME) on capture-media's
taskflow fixture, then shoots it once per theme. A `--theme-file` goes into that
app's themes folder and loads through `theme-reload`, the path a user's file takes,
so a palette is tried on the built binary without a rebuild; a refused file stops
the run with the app's reason. The toasts, the diagnostics and the hover card come
from the QA-only `qa-gallery` plugin (a scripted language server for the card), so
no clangd is needed and every theme shows the same marks. The output is
`build/theme-gallery/`: `<scene>/<theme>.png`, `theme-<id>.png` (every scene in one
theme) and `scene-<name>.png` (one scene across themes).

## The setting

`editor.colorscheme` is a user setting, global to every project. It stores the
id; the picker and the settings view show the display name. Its default is
`dark-soft` (`render::kDefaultThemeId`), which is also the first built-in, so
it is the first built-in of the dark polarity every dark fallback picks. Older
names still resolve: `default` and the old dark schemes map to `dark-soft`, and
`bubblegum`, `dukelight-tc` and `sunny-day` map to `light`; `dark` by its id is
Dark. A user file with an old name is that file, not the mapping. An unknown id
paints `dark-soft`.

`toggle-theme` goes to the theme of the other polarity used last in the session,
or `dark-soft` or `light` if none was.

The picker (Select Theme…) previews each theme as the selection moves without
choosing it: Escape puts back the theme painted before the picker opened, and
only Enter changes the saved choice and the pair `toggle-theme` remembers.

### Migration from project-local schemes

Older versions saved the scheme in each project's config (tag 5) and a project
colour (tag 6). On the first start with no user-level value, the front project's
saved name, mapped, becomes the user-level value (`dark-soft` if there is none); the
project records are never read for it again, and the next project save drops
both tags. A user-level value already present wins. See the
`persisted-state-format` spec.

## Code

- `render/ThemeFile`: `ParseThemeFile`, `ParseHexColor`, the polarity.
- `render/ThemeCatalog`: built-ins plus the user folder, refusals, each user
  file's contrast warnings and their wording, `Resolve`, legacy names.
- `workspace/services/ThemeService`: the active theme, selection, reload,
  toggle, the refusal and contrast-warning toasts, the `Theme contrast` channel,
  and the project accent.
- `workspace/persistence/WorkspacePersistenceCoordinatorConfig.cpp`: the setting
  and the one-time migration.
