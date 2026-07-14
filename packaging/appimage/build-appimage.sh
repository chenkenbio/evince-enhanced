#!/usr/bin/env bash

set -Eeuo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
source_root="$(cd -- "$script_dir/../.." && pwd)"

host_arch="$(uname -m)"
if [[ "$host_arch" != "x86_64" ]]; then
	echo "This packaging recipe currently pins and verifies x86_64 AppImage tools; got $host_arch." >&2
	exit 1
fi

output_dir="${APPIMAGE_OUTPUT_DIR:-$source_root/build/appimage}"
build_dir="${APPIMAGE_BUILD_DIR:-$output_dir/meson-$host_arch}"
appdir="${APPIMAGE_APPDIR:-$output_dir/Evince-Enhanced.AppDir}"
tools_dir="$output_dir/tools"
dist_dir="$output_dir/dist"

linuxdeploy="$tools_dir/linuxdeploy-$host_arch.AppImage"
appimagetool="$tools_dir/appimagetool-$host_arch.AppImage"
appimage_runtime="$tools_dir/runtime-$host_arch"

linuxdeploy_url="https://github.com/linuxdeploy/linuxdeploy/releases/download/1-alpha-20251107-1/linuxdeploy-$host_arch.AppImage"
appimagetool_url="https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-$host_arch.AppImage"
appimage_runtime_url="https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-$host_arch"

linuxdeploy_sha256="c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d"
appimagetool_sha256="ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0"
appimage_runtime_sha256="2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d"

require_command () {
	if ! command -v "$1" >/dev/null 2>&1; then
		echo "Missing required command: $1" >&2
		exit 1
	fi
}

for command_name in \
	meson ninja curl sha256sum file jq pkg-config dpkg-architecture \
	desktop-file-validate appstreamcli glib-compile-schemas gio-querymodules \
	gtk4-update-icon-cache; do
	require_command "$command_name"
done

pixbuf_query="$(pkg-config --variable=gdk_pixbuf_query_loaders gdk-pixbuf-2.0)"
if [[ ! -x "$pixbuf_query" ]]; then
	echo "Unable to locate gdk-pixbuf-query-loaders via pkg-config." >&2
	exit 1
fi

download_tool () {
	local url="$1"
	local destination="$2"
	local expected_sha256="$3"
	local actual_sha256

	if [[ -f "$destination" ]]; then
		actual_sha256="$(sha256sum "$destination" | awk '{print $1}')"
		if [[ "$actual_sha256" == "$expected_sha256" ]]; then
			chmod +x "$destination"
			return
		fi
		if [[ "${APPIMAGE_SKIP_DOWNLOAD:-0}" == "1" ]]; then
			echo "Checksum mismatch for offline tool: $destination" >&2
			exit 1
		fi
		rm -f "$destination"
	fi

	if [[ "${APPIMAGE_SKIP_DOWNLOAD:-0}" == "1" ]]; then
		echo "Offline mode requested, but tool is missing: $destination" >&2
		exit 1
	fi

	echo "Downloading $(basename "$destination")"
	curl --fail --location --retry 3 --output "$destination.part" "$url"
	actual_sha256="$(sha256sum "$destination.part" | awk '{print $1}')"
	if [[ "$actual_sha256" != "$expected_sha256" ]]; then
		rm -f "$destination.part"
		echo "Checksum mismatch for $url" >&2
		exit 1
	fi
	mv "$destination.part" "$destination"
	chmod +x "$destination"
}

mkdir -p "$tools_dir" "$dist_dir"
download_tool "$linuxdeploy_url" "$linuxdeploy" "$linuxdeploy_sha256"
download_tool "$appimagetool_url" "$appimagetool" "$appimagetool_sha256"
download_tool "$appimage_runtime_url" "$appimage_runtime" "$appimage_runtime_sha256"

meson_options=(
	--wrap-mode=nodownload
	--prefix=/usr
	--libdir=lib
	--buildtype=release
	-Dstrip=true
	-Dprofile=devel
	-Dplatform=gnome
	-Dviewer=true
	-Dpreviewer=false
	-Dthumbnailer=false
	-Dpdf=enabled
	-Dcomics=disabled
	-Ddjvu=disabled
	-Ddvi=disabled
	-Dps=disabled
	-Dtiff=disabled
	-Dxps=disabled
	-Ddbus=false
	-Dkeyring=disabled
	-Dgtk_unix_print=disabled
	-Dthumbnail_cache=disabled
	-Dnautilus=false
	-Dgtk_doc=false
	-Duser_doc=false
	-Dintrospection=false
	-Dsystemduserunitdir=no
)

if [[ -f "$build_dir/meson-private/coredata.dat" ]]; then
	meson setup --reconfigure "$build_dir" "$source_root" "${meson_options[@]}"
else
	meson setup "$build_dir" "$source_root" "${meson_options[@]}"
fi

rm -rf "$appdir"
DESTDIR="$appdir" meson install -C "$build_dir"

# Keep runtime data and remove development-only install output.
rm -rf \
	"$appdir/usr/include" \
	"$appdir/usr/share/man" \
	"$appdir/usr/lib/pkgconfig"

desktop_file="$appdir/usr/share/applications/io.github.chenkenbio.EvinceEnhanced.desktop"
icon_file="$appdir/usr/share/icons/hicolor/scalable/apps/io.github.chenkenbio.EvinceEnhanced.svg"
metainfo_dir="$appdir/usr/share/metainfo"
metainfo_file="$metainfo_dir/io.github.chenkenbio.EvinceEnhanced.metainfo.xml"
appdata_file="$metainfo_dir/io.github.chenkenbio.EvinceEnhanced.appdata.xml"

# The distinct reverse-DNS application ID (io.github.chenkenbio.EvinceEnhanced)
# already keeps this bundle from being redirected to a system Evince; the
# visible name comes from the desktop file. Drop TryExec so the launcher does
# not require the binary to also exist on the host PATH.
sed -i \
	-e '/^TryExec=/d' \
	"$desktop_file"
sed -i "/^\[Desktop Action new-window\]/i X-AppImage-Name=Evince Enhanced\nX-AppImage-Arch=$host_arch\n" \
	"$desktop_file"

# appimagetool still looks for the legacy .appdata.xml filename. Rename Meson's
# installed application metadata accordingly, and drop the PDF backend add-on
# metadata: the backend is private to this PDF-only bundle, while its upstream
# component ID is not a valid reverse-DNS AppStream ID.
if [[ ! -f "$metainfo_file" ]]; then
	echo "Missing installed AppStream metadata: $metainfo_file" >&2
	exit 1
fi
mv "$metainfo_file" "$appdata_file"
rm -f "$metainfo_dir/evince-pdfdocument.metainfo.xml"

# Bundle data GTK/GLib otherwise expects below /usr. The AppRun script points
# XDG and module lookup at these relocatable copies.
schema_dir="$appdir/usr/share/glib-2.0/schemas"
mkdir -p "$schema_dir"
for schema in /usr/share/glib-2.0/schemas/*.xml /usr/share/glib-2.0/schemas/*.override; do
	[[ -e "$schema" ]] || continue
	# Debian's Evince installs a schema with the same filename. Never let host
	# schemas replace files installed from this source tree.
	[[ -e "$schema_dir/$(basename "$schema")" ]] || cp -a "$schema" "$schema_dir/"
done
glib-compile-schemas --strict "$schema_dir"

mkdir -p "$appdir/usr/share/icons"
cp -a /usr/share/icons/Adwaita "$appdir/usr/share/icons/"
gtk4-update-icon-cache --force --ignore-theme-index \
	"$appdir/usr/share/icons/Adwaita" >/dev/null

if [[ -d /usr/share/gtk-4.0/emoji ]]; then
	mkdir -p "$appdir/usr/share/gtk-4.0"
	cp -a /usr/share/gtk-4.0/emoji "$appdir/usr/share/gtk-4.0/"
fi
if [[ -d /usr/share/mime ]]; then
	cp -a /usr/share/mime "$appdir/usr/share/"
fi

gio_modules_source="$(pkg-config --variable=giomoduledir gio-2.0)"
gio_modules_dest="$appdir/usr/lib/gio/modules"
mkdir -p "$gio_modules_dest"
cp -a "$gio_modules_source/libdconfsettings.so" "$gio_modules_dest/"
gio-querymodules "$gio_modules_dest"

gtk_libdir="$(pkg-config --variable=libdir gtk4)"
gtk_binary_version="$(pkg-config --variable=gtk_binary_version gtk4)"
gtk_modules_source="$gtk_libdir/gtk-4.0/$gtk_binary_version/immodules"
gtk_modules_dest="$appdir/usr/lib/gtk-4.0/$gtk_binary_version/immodules"
if [[ -d "$gtk_modules_source" ]]; then
	mkdir -p "$gtk_modules_dest"
	cp -a "$gtk_modules_source"/*.so "$gtk_modules_dest/"
fi

pixbuf_modules_source="$(pkg-config --variable=gdk_pixbuf_moduledir gdk-pixbuf-2.0)"
pixbuf_root_dest="$appdir/usr/lib/gdk-pixbuf-2.0/2.10.0"
pixbuf_modules_dest="$pixbuf_root_dest/loaders"
mkdir -p "$pixbuf_modules_dest"
cp -a "$pixbuf_modules_source/libpixbufloader_svg.so" "$pixbuf_modules_dest/"
"$pixbuf_query" "$pixbuf_modules_dest/libpixbufloader_svg.so" \
	| sed "s|$pixbuf_modules_dest/||g" >"$pixbuf_root_dest/loaders.cache"

LD_LIBRARY_PATH="$appdir/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
APPIMAGE_EXTRACT_AND_RUN=1 "$linuxdeploy" \
	--appdir "$appdir" \
	--deploy-deps-only "$appdir/usr/bin/evince" \
	--deploy-deps-only "$appdir/usr/lib/libevdocument-4.0.so.6" \
	--deploy-deps-only "$appdir/usr/lib/libevview-4.0.so.6" \
	--deploy-deps-only "$appdir/usr/lib/evince/6/backends/libpdfdocument.so" \
	--deploy-deps-only "$gio_modules_dest" \
	--deploy-deps-only "$pixbuf_modules_dest" \
	--deploy-deps-only "$appdir/usr/lib/gtk-4.0" \
	--desktop-file "$desktop_file" \
	--icon-file "$icon_file" \
	--custom-apprun "$script_dir/AppRun"

chmod +x "$appdir/AppRun"
"$script_dir/validate-appdir.sh" "$appdir"

version="$(meson introspect "$build_dir" --projectinfo | jq -r '.version')"
appimage="$dist_dir/Evince-Enhanced-$version-$host_arch.AppImage"
rm -f "$appimage"
ARCH="$host_arch" VERSION="$version" APPIMAGE_EXTRACT_AND_RUN=1 \
	"$appimagetool" --no-appstream --runtime-file "$appimage_runtime" \
	"$appdir" "$appimage"
chmod +x "$appimage"

APPIMAGE_EXTRACT_AND_RUN=1 "$appimage" --version >/dev/null

echo
echo "Created: $appimage"
echo "AppDir:  $appdir"
