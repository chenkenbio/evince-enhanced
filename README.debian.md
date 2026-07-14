# Developing Evince Enhanced on Debian 13

Evince Enhanced currently targets GNOME on Wayland, using Debian 13
(`trixie`) as the reference development system. The commands below build the
development application in the source tree; they do not replace Debian's
installed Evince.

## Install build dependencies

Install the compiler, Meson/Ninja, and the libraries needed for the viewer and
PDF backend:

```sh
sudo apt update
sudo apt install \
  build-essential meson ninja-build pkg-config gettext libxml2-utils \
  libglib2.0-dev libgtk-4-dev libadwaita-1-dev \
  libgdk-pixbuf-2.0-dev libcairo2-dev libexempi-dev \
  libpoppler-glib-dev libsecret-1-dev libgnome-desktop-4-dev \
  libdbus-1-dev gsettings-desktop-schemas-dev zlib1g-dev
```

The repository requires GLib 2.75+, GTK 4.8+, libadwaita 1.5+, and Poppler
25.02+. Debian 13 satisfies those versions. Poppler 25.02 or newer is required
for reliable inline-text font handling; older Poppler releases are not a
supported fallback for this feature.

The setup below deliberately enables PDF and disables optional document
backends. This keeps the development build small and covers PDF markup
(highlight, underline, strike-through, sticky notes, and inline-text
annotations). To work on
additional formats, install their development packages and change the
corresponding Meson option:

| Format | Debian package | Meson option |
| --- | --- | --- |
| Comics | `libarchive-dev` | `-Dcomics=enabled` |
| DVI/PostScript | `libkpathsea-dev`, `libspectre-dev` | `-Ddvi=enabled`, `-Dps=enabled` |
| TIFF | `libtiff-dev` | `-Dtiff=enabled` |
| XPS | `libgxps-dev` | `-Dxps=enabled` |

Debian 13 provides DjVuLibre 3.5.28, while this source tree requires 3.5.29 or
newer for the DjVu backend. Leave `-Ddjvu=disabled` unless a newer DjVuLibre is
provided separately.

## Configure and build

Run these commands from this directory (the directory containing
`meson.build`):

```sh
meson setup _build \
  -Dprofile=devel \
  -Dplatform=gnome \
  -Dpdf=enabled \
  -Dcomics=disabled \
  -Ddjvu=disabled \
  -Ddvi=disabled \
  -Dps=disabled \
  -Dtiff=disabled \
  -Dxps=disabled \
  -Dnautilus=false \
  -Dgtk_doc=false \
  -Duser_doc=false \
  -Dintrospection=false \
  -Dsystemduserunitdir=no

ninja -C _build
```

After changing Meson options, reconfigure with
`meson configure -Doption=value _build`.
To discard only generated build output and configure from scratch, remove the
untracked `_build/` directory and rerun `meson setup`.

The development profile sets the application ID to
`io.github.chenkenbio.EvinceEnhanced`. It avoids the normal application's D-Bus identity,
but it is not an installation prefix and does not make `ninja install` safe.
Do **not** install this build over Debian's Evince. Run it from `_build`
instead.

## Test and run from the build tree

Build before testing, then ask Meson to show complete failure output:

```sh
ninja -C _build
meson test -C _build --print-errorlogs
```

Use `meson devenv` to supply the in-tree shared-library and document-backend
paths. Launch the recent-documents view or pass a PDF path:

```sh
meson devenv -C _build ./shell/evince
meson devenv -C _build ./shell/evince /absolute/path/to/document.pdf
```

Do not invoke `_build/shell/evince` directly: without the Meson development
environment, it may load the system libraries or fail to find the backends in
`_build/backend`.

## Using the enhanced viewer

- The reader opens and saves local files only. It does not fetch remote
  documents or media, query remote recent entries, or perform update/telemetry
  checks. Clicking an external URL still works: Evince hands it to the system's
  registered browser or external handler instead of downloading it itself.
  Embedded multimedia playback is disabled so a local playlist or container
  cannot trigger an indirect network fetch.
- Opening more documents adds tabs to the current window by default. Use
  `Ctrl+T` for a blank tab and `Ctrl+Tab` / `Ctrl+Shift+Tab` to move between
  tabs.
- Right-click a tab for close, bulk-close, move, pin, and copy-location actions.
  Middle-click closes a tab. `Ctrl+Shift+T` reopens the most recently closed
  local tab (up to ten are remembered).
- The primary menu provides **Split Right**, **Split Down**, **Move Tab to
  Other Pane**, and **Close Split**. A split displays two open tabs at once.
  Use `Ctrl+Shift+E` for Split Right, `Ctrl+Alt+D` for Split Down,
  `Ctrl+Alt+U` to close the split, and `F6` to focus the other pane. The
  **Split With…** submenu retains the explicit tab chooser.
- **Previous View** and **Next View** are available in the toolbar and with
  `Alt+Left` / `Alt+Right`, including after following an internal PDF link.
- The compact function bar below the tab/title row provides **Pointer**,
  **Select Text**, and **Hand Tool** modes. Select Text is the default; Pointer
  follows links and activates annotations without starting a selection, while
  Hand Tool pans with a primary-button drag. Direct touchscreen gestures remain
  available for native scrolling and pinch zoom.
- Text selections support highlight, underline, and strikethrough markup.
  Text notes remain available from the annotation toolbar.
- Underline defaults to `Ctrl+U`; strikethrough defaults to
  `Ctrl+Shift+X`. Change either shortcut under **Preferences → Annotations**.
  Enter GTK shortcut syntax such as `<Ctrl>U`, then press Enter or the Apply
  button. Clearing a field disables that shortcut. Shortcuts already used by
  another Evince action are rejected so an annotation binding cannot hide a
  core command such as `Ctrl+W`.
- **Preferences → Annotations → Annotation Colors** sets independent default
  colors for new highlight, underline, and strikethrough annotations. Changing
  a default does not recolor annotations that are already saved in a document.
- The annotation toolbar's **Text** tool places text directly on the PDF page.
  Click for a default text box or drag to choose its size, then type in the
  visible framed editor on the page. Press `Ctrl+Enter` or `Escape`, or move
  focus away, to finish editing. The text itself is rendered in the document
  instead of appearing as a sticky-note icon; existing sticky notes remain
  supported.
- **Preferences → Annotations → Inline Text** sets the default text color,
  font family, and point size for newly created inline-text annotations. To
  restyle one existing annotation, open its **Properties** and change its text
  color, font family, or font size. These settings persist when the PDF is
  saved and reopened.

## Wayland and debugging

In a GNOME terminal, confirm the session type:

```sh
printf '%s\n' "$XDG_SESSION_TYPE"
```

It should print `wayland`. GTK normally selects Wayland automatically. To make
the backend choice explicit and include GLib debug messages:

```sh
GDK_BACKEND=wayland G_MESSAGES_DEBUG=all \
  meson devenv -C _build ./shell/evince /absolute/path/to/document.pdf
```

If the forced launch fails while the normal launch works, check that the
command is running inside the graphical GNOME session and that
`WAYLAND_DISPLAY` and `XDG_RUNTIME_DIR` are set. For a native backtrace, install
`gdb` and run:

```sh
GDK_BACKEND=wayland \
  meson devenv -C _build gdb --args \
  ./shell/evince /absolute/path/to/document.pdf
```

Inside GDB, enter `run`, reproduce the problem, and use `thread apply all bt`
after a crash or interrupt.

## Build a PDF-focused AppImage

For a relocatable Debian/GNOME bundle that does not install over the system
Evince, use the packaging recipe in
[`packaging/appimage/README.md`](packaging/appimage/README.md). Its default
command is:

```sh
packaging/appimage/build-appimage.sh
```

The generated AppImage and its unpacked AppDir are written below
`build/appimage/`. This package is deliberately PDF-focused and uses the
development application ID so it can run alongside Debian's Evince.

## Current platform boundaries

- Debian packaging and system installation are deferred; development uses the
  build-tree workflow above.
- Tab and split-view session restoration after application restart is deferred.
- macOS support is a future goal, but is not built, tested, or documented in
  this phase. Keep platform-specific GNOME/D-Bus integration isolated so a
  later macOS backend can be added without changing document-session behavior.
