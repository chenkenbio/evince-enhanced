# ![evince-logo] Evince Enhanced

**Evince Enhanced** is a fork of the [GNOME Evince][upstream] document viewer that
adds tabbed browsing, split views, and a few workflow improvements, while keeping
Evince's fast, simple rendering of PDF, PostScript, DjVu, TIFF, XPS, DVI, and
Comic Book archives.

It ships under a distinct application identity (`io.github.chenkenbio.EvinceEnhanced`)
so it can be installed and run alongside a distribution's stock Evince.

This software is licensed under the [GPLv2][license]. Original Evince code is
© the Evince authors.

## Improvements over upstream Evince

- **Tabbed browsing** — open multiple documents as tabs in a single window, with
  a tab bar, drag-to-reorder, and **reopen closed tab** support.
- **Split view** — split the window **left / right / top / bottom** to view two
  documents, or two locations in one document, side by side. When only one tab is
  open a split opens immediately; with several tabs you choose which one fills the
  new pane.
- **Smarter link handling** — right-click an internal link to **Open in New Tab**
  or **Open in Split View**, in addition to Open in New Window. When the window is
  already split, links open in the adjacent pane instead of nesting another split.
- **Clearer cursor-mode icons** — the pointer / select-text / hand toolbar toggles
  use more legible icons.
- **AppImage packaging** — a self-contained, relocatable build recipe under
  [`packaging/appimage`](packaging/appimage).

### Keyboard shortcuts

| Action | Shortcut |
| --- | --- |
| New tab | <kbd>Ctrl</kbd>+<kbd>T</kbd> |
| Reopen closed tab | <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>T</kbd> |
| Next / previous tab | <kbd>Ctrl</kbd>+<kbd>Tab</kbd> / <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>Tab</kbd> |
| Split right | <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>E</kbd> |
| Split down | <kbd>Ctrl</kbd>+<kbd>Alt</kbd>+<kbd>D</kbd> |
| Close split | <kbd>Ctrl</kbd>+<kbd>Alt</kbd>+<kbd>U</kbd> |
| Focus other pane | <kbd>F6</kbd> |

## Building

An AppImage (bundling all runtime dependencies) can be built with:

```sh
bash packaging/appimage/build-appimage.sh
# result: build/appimage/dist/Evince-Enhanced-<version>-x86_64.AppImage
```

To build and run from source with Meson:

```sh
meson setup build
meson compile -C build
./build/shell/evince
```

See [`README.debian.md`](README.debian.md) for the Debian/Ubuntu build
dependencies.

## Requirements

* [GNOME Platform libraries][gnome]
* [Poppler for PDF viewing][poppler]

### Optional backend libraries

* [Spectre for PostScript (PS) viewing][ghostscript]
* [DjVuLibre for DjVu viewing][djvulibre]
* [Kpathsea for Device-independent file format (DVI) viewing][dvi]
* [Archive library for Comic Book Resources (CBR) viewing][comics]
* [LibTiff for Multipage TIFF viewing][tiff]
* [LibGXPS for XML Paper Specification (XPS) viewing][xps]

## Acknowledgments

Evince Enhanced builds on [GNOME Evince][upstream] by the Evince authors.

The enhancements in this fork were developed with the help of AI coding
assistants, credited as co-authors:

- **OpenAI Codex**
- **Claude Code**

[upstream]: https://gitlab.gnome.org/GNOME/evince/
[gnome]: https://www.gnome.org/
[poppler]: https://poppler.freedesktop.org/
[ghostscript]: https://www.freedesktop.org/wiki/Software/libspectre/
[djvulibre]: https://djvulibre.djvuzone.org/
[dvi]: https://tug.org/texinfohtml/kpathsea.html
[comics]: https://libarchive.org/
[tiff]: http://libtiff.org/
[xps]: https://wiki.gnome.org/Projects/libgxps
[license]: COPYING
[evince-logo]: data/icons/scalable/apps/io.github.chenkenbio.EvinceEnhanced.svg
