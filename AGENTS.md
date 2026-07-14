# AGENTS.md

This file applies to the entire repository. It describes the expectations for
automated coding agents working on Evince Enhanced.

## Project intent

Evince Enhanced is a GNOME document viewer derived from Evince. The primary
target is Debian 13 on GNOME Wayland. Preserve the existing Evince behavior
unless a change is required for the enhanced tab, split-view, history, tool, or
annotation workflows.

macOS is a possible future target, but it is out of scope today. Keep document
and session logic independent from GNOME-specific window integration where
practical; do not add or test a macOS implementation unless explicitly asked.

## Product invariants

- The reader is local-only at runtime. Never fetch, upload, probe, thumbnail,
  monitor, or save a non-local URI in the Evince process. Filter remote recent
  entries before metadata work, and do not add telemetry, update checks, or
  other background network activity. User-requested external URLs remain
  supported by delegating them to the registered browser/handler; Evince must
  not retrieve them itself. Validate original URI strings before constructing
  `GFile` objects, and do not enable in-process embedded-media playback: local
  playlists and containers can reference network resources indirectly.
- Opening documents uses tabs by default.
- `EvTabbedWindow` is the host for tabs and split panes. Each document remains
  owned by its per-tab `EvWindow` controller.
- A tab can be reordered, moved between split panes, or detached into a new
  window. During every transfer, keep its controller, content, toolbar, action
  groups, title, and host-window reference together.
- The tab bar is centered in the top header row with the normal window controls.
  The compact document function bar is immediately below it. Do not allow a
  child such as the zoom control to vertically expand either row.
- Fullscreen hides the tab/header row but retains the document function bar.
  Presentation mode may hide the complete editing chrome.
- Split Right and Split Down must retain independent active tabs and toolbars.
  Actions must target the focused pane's controller.
- Internal PDF links add entries to Previous View/Next View history so users can
  return after following a link.
- The default interaction mode is Select Text. Pointer mode activates links,
  forms, and annotations without starting a text selection. Hand mode pans with
  a primary-button drag.
- Preserve middle-button panning and direct-touch scrolling, page swipes, and
  pinch zoom. Every gesture cancel, mode switch, view disposal, and rapid second
  drag must clear its state and GLib source IDs safely.
- Highlight, underline, and strikethrough use independently configurable colors.
  Underline and strikethrough shortcuts are configurable in Preferences.
- FreeText annotations render text directly on the PDF and open an inline framed
  editor as soon as they are created. Text color, font family, and point size
  must round-trip through the PDF backend.
- Synchronize a focused inline editor before modified-state checks, save/save-as,
  print, reload, document replacement, tab close, or window close. Never allow a
  focused editor to bypass the unsaved-changes prompt.

## Architecture map

- `shell/ev-tabbed-window.[ch]`: tab host, split panes, tab detach/transfer, and
  active-controller action proxying.
- `shell/ev-window.[ch]`: per-document controller, document actions, preferences,
  close/save/reload/print coordination.
- `shell/ev-toolbar.c`, `shell/evince-toolbar.ui`, `shell/evince.css`: top and
  function-bar chrome.
- `libview/ev-view.[ch]`, `libview/evince-view.ui`: document interaction modes,
  gestures, selection, link handling, and inline annotation editor.
- `libdocument/ev-annotation.[ch]`: annotation model and FreeText style data.
- `backend/pdf/ev-poppler.c`: Poppler persistence and annotation appearance.
- `data/io.github.chenkenbio.EvinceEnhanced.gschema.xml`: persistent preferences and shortcut/color
  defaults.
- `tests/`: focused regression tests for history and annotation persistence.
- `packaging/appimage/`: PDF-focused AppImage recipe and validation.

## Build and run

Follow `README.debian.md` for dependencies and first-time Meson configuration.
Use the existing `_build` directory when it is already configured:

```sh
meson compile -C _build
meson test -C _build --print-errorlogs
meson devenv -C _build ./shell/evince /absolute/path/to/document.pdf
```

Do not run `_build/shell/evince` outside `meson devenv`; it can load system
libraries or the wrong document backends. Never install this development build
over the distribution Evince.

For an explicit Wayland run:

```sh
GDK_BACKEND=wayland \
  meson devenv -C _build ./shell/evince /absolute/path/to/document.pdf
```

## Required validation

After a source change, run the checks relevant to the touched code. The default
completion gate is:

```sh
meson compile -C _build
meson test -C _build --print-errorlogs
xmllint --noout \
  shell/evince-toolbar.ui \
  shell/evince-zoom-action.ui \
  shell/help-overlay.ui \
  libview/evince-view.ui \
  data/io.github.chenkenbio.EvinceEnhanced.gschema.xml
git diff --check
```

For tab, split, header-bar, gesture, or editor changes, also exercise a native
GNOME Wayland launch. Use `G_DEBUG=fatal-warnings` when running a focused GTK
harness so ownership, stale source IDs, and invalid widget parenting fail
immediately. Test both normal and narrow/split widths.

Add a focused regression test when changing persistence, history, action state,
or a reproducible lifecycle bug. Tests must not depend on the user's documents
or overwrite source PDFs.

For changes touching URI ingress or file I/O, test local paths and `file:` URIs
plus rejected `http:`, `https:`, `sftp:`, `smb:`, `dav:`, `recent:`, and
remote-host `file:` URIs. A runtime syscall check must show no IPv4/IPv6 sockets
during ordinary local-document workflows.

## Coding and UI rules

- Use GTK 4 and libadwaita patterns already present in the repository. Avoid
  GTK 3 APIs and X11-only behavior.
- Keep user-facing strings translatable and provide accessible labels/tooltips
  for icon-only controls.
- Preserve action names, widget IDs, and GSettings keys unless all consumers and
  migration implications are handled.
- Stateful toolbar controls must update both the `GAction` state and the active
  document view. Validate activation through the actual `GtkActionable`, not
  only by calling a controller function directly.
- Treat widget reparenting as an ownership boundary: retain objects while they
  are unparented and update inserted action groups when their host changes.
- Clear timeout/idle IDs when a source is removed or finishes. A source holding
  a raw widget pointer must not outlive that widget.
- Respect Evince's document mutexes around backend annotation mutations. Capture
  needed annotation data before removal because a backend mapping may own the
  final reference.
- Keep generated output in `_build/` or `build/`; do not edit or commit generated
  Meson, AppDir, or AppImage contents as source.
- Preserve unrelated working-tree changes. This repository is often developed
  with an intentionally dirty tree.

## AppImage

The AppImage is deliberately PDF-focused and targets x86_64 Debian/GNOME. Build
it only when requested or when preparing a final distributable artifact:

```sh
APPIMAGE_SKIP_DOWNLOAD=1 packaging/appimage/build-appimage.sh
```

Offline mode requires the checksum-matching tools already cached under
`build/appimage/tools/`. Otherwise omit `APPIMAGE_SKIP_DOWNLOAD` and let the
script fetch its pinned tools. A successful package must pass
`packaging/appimage/validate-appdir.sh`, `--version`, and a short Wayland launch
with a real PDF. See `packaging/appimage/README.md` for the compatibility and
dependency boundary.

## Current boundaries

- The release AppImage supports PDF only; optional Comics, DjVu, DVI,
  PostScript, TIFF, and XPS backends are not part of that artifact.
- Tab and split-session restoration across application restarts is deferred.
- Debian system packaging and macOS support are deferred.
