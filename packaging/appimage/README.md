# PDF-focused AppImage

This recipe creates an x86_64 AppImage for Evince Enhanced on the Debian/GNOME
Wayland baseline. It installs into an AppDir under the build output and never
uses `sudo` or installs files into the host system.

The bundle contains the viewer, the PDF backend, Evince's two shared libraries,
GTK/libadwaita and Poppler runtime dependencies, GSettings schemas, DConf's
settings module, the Adwaita icon theme, MIME data, and the SVG pixbuf loader.
It deliberately omits optional document backends, the previewer, thumbnailer,
Nautilus extension, Evince D-Bus daemon, keyring integration, and Unix printing.
At runtime, AppRun selects GIO's local VFS, ignores inherited GIO module paths,
and executes no extension hooks. External URLs are still handed to the desktop's
registered handler; the bundled reader does not retrieve them.

The AppImage uses `io.github.chenkenbio.EvinceEnhanced` as its application ID.
This distinct reverse-DNS identity keeps the bundle from handing its command
line to an already-running distro Evince (`org.gnome.Evince`) instead of
starting the enhanced build.

## Prerequisites

Install the build dependencies from `README.debian.md`, plus the small set of
packaging utilities used by this recipe:

```sh
sudo apt install \
  curl file jq appstream desktop-file-utils dpkg-dev \
  adwaita-icon-theme dconf-gsettings-backend ibus-gtk4 \
  librsvg2-common shared-mime-info
```

The recipe pins linuxdeploy, appimagetool, and the AppImage type-2 runtime.
Downloaded inputs are checksum-verified and stored only in
`build/appimage/tools/`; no tool binary is committed to the repository. The
experimental linuxdeploy GTK plugin is not used because its runtime hook
currently forces X11. The recipe instead deploys the GTK 4 resources and
modules needed by this PDF build.

## Build

From the repository root:

```sh
packaging/appimage/build-appimage.sh
```

Generated files are placed under `build/appimage/`:

- `dist/Evince-Enhanced-<version>-x86_64.AppImage` — distributable image
- `Evince-Enhanced.AppDir/` — unpacked bundle for inspection
- `meson-x86_64/` — dedicated release build
- `tools/` — downloaded packaging tools

To choose another generated-output location:

```sh
APPIMAGE_OUTPUT_DIR="$PWD/out/appimage" \
  packaging/appimage/build-appimage.sh
```

For an offline rebuild, pre-populate the three checksum-matching files in the
chosen `tools/` directory, then use:

```sh
APPIMAGE_SKIP_DOWNLOAD=1 packaging/appimage/build-appimage.sh
```

The Meson configure step also uses `--wrap-mode=nodownload`, so source
subprojects cannot add an implicit download to this path.

## Run and validate

Run normally from a graphical GNOME session:

```sh
./build/appimage/dist/Evince-Enhanced-*-x86_64.AppImage document.pdf
```

GTK selects Wayland automatically. To make that choice explicit while
debugging:

```sh
GDK_BACKEND=wayland \
  ./build/appimage/dist/Evince-Enhanced-*-x86_64.AppImage document.pdf
```

If FUSE is unavailable, the AppImage runtime can extract to a temporary
directory instead:

```sh
./build/appimage/dist/Evince-Enhanced-*-x86_64.AppImage \
  --appimage-extract-and-run document.pdf
```

Validate an unpacked AppDir independently with:

```sh
packaging/appimage/validate-appdir.sh \
  build/appimage/Evince-Enhanced.AppDir
```

The validator checks the PDF-only backend set, absence of AppRun hooks, desktop
and AppStream metadata, source/compiled schema freshness, every bundled ELF
dependency, and a headless `--version` launch. AppStream validation is deliberately offline; packaging
should not depend on whether an upstream project URL is reachable at build
time. Its host-library allowlist documents the ABI boundary intentionally left
to the Debian/GNOME runtime; any new host dependency fails validation until it
is either bundled or reviewed and explicitly allowed.

## Compatibility boundary

AppImages do not make a binary independent of its build-time glibc baseline.
Build release artifacts on the oldest Debian version you intend to support.
The currently tested artifact is built on Debian 13 and targets Debian 13 or
newer systems, with GNOME/Wayland as the primary desktop. It remains possible
to use GTK's X11 backend when running outside Wayland.
