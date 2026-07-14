#!/usr/bin/env bash

set -euo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
source_root="$(cd -- "$script_dir/../.." && pwd)"

if (($# != 1)); then
	echo "Usage: $0 PATH/TO/Evince-Enhanced.AppDir" >&2
	exit 2
fi

APPDIR="$(realpath "$1")"
required_files=(
	"AppRun"
	"usr/bin/evince"
	"usr/lib/libevdocument-4.0.so.6"
	"usr/lib/libevview-4.0.so.6"
	"usr/lib/evince/6/backends/libpdfdocument.so"
	"usr/lib/evince/6/backends/pdfdocument.evince-backend"
	"usr/share/applications/io.github.chenkenbio.EvinceEnhanced.desktop"
	"usr/share/metainfo/io.github.chenkenbio.EvinceEnhanced.appdata.xml"
	"usr/share/glib-2.0/schemas/io.github.chenkenbio.EvinceEnhanced.gschema.xml"
	"usr/share/glib-2.0/schemas/gschemas.compiled"
)

for relative_path in "${required_files[@]}"; do
	if [[ ! -e "$APPDIR/$relative_path" ]]; then
		echo "Missing required AppDir file: $relative_path" >&2
		exit 1
	fi
done

if [[ -d "$APPDIR/apprun-hooks" ]] &&
	find "$APPDIR/apprun-hooks" -type f -print -quit | grep -q .; then
	echo "AppRun hooks are not allowed in the local-only runtime." >&2
	exit 1
fi
if ! grep -qx 'export GIO_USE_VFS=local' "$APPDIR/AppRun"; then
	echo "AppRun must force GIO's local VFS." >&2
	exit 1
fi
if grep -q 'apprun-hooks' "$APPDIR/AppRun"; then
	echo "AppRun must not execute extension hooks." >&2
	exit 1
fi

desktop-file-validate \
	"$APPDIR/usr/share/applications/io.github.chenkenbio.EvinceEnhanced.desktop"
appstreamcli validate --no-net \
	"$APPDIR/usr/share/metainfo/io.github.chenkenbio.EvinceEnhanced.appdata.xml"

schema_dir="$APPDIR/usr/share/glib-2.0/schemas"
installed_schema="$schema_dir/io.github.chenkenbio.EvinceEnhanced.gschema.xml"
source_schema="$source_root/data/io.github.chenkenbio.EvinceEnhanced.gschema.xml"
if [[ -f "$source_schema" ]] && ! cmp -s "$source_schema" "$installed_schema"; then
	echo "The AppDir contains a stale Evince schema; rebuild it from the current source tree." >&2
	exit 1
fi

# Recompiling the installed schema set is deterministic. Comparing the result
# detects a stale or corrupt gschemas.compiled even when the XML copy is fresh.
schema_scratch="$(mktemp -d)"
trap 'rm -rf "$schema_scratch"' EXIT
cp -a "$schema_dir/." "$schema_scratch/"
rm -f "$schema_scratch/gschemas.compiled"
glib-compile-schemas --strict "$schema_scratch"
if ! cmp -s "$schema_scratch/gschemas.compiled" "$schema_dir/gschemas.compiled"; then
	echo "The compiled GSettings cache does not match the installed schema XML." >&2
	exit 1
fi

mapfile -t backend_descriptors < <(
	find "$APPDIR/usr/lib/evince/6/backends" -maxdepth 1 \
		-type f -name '*.evince-backend' -printf '%f\n' | sort
)
if [[ "${backend_descriptors[*]}" != "pdfdocument.evince-backend" ]]; then
	echo "Expected exactly the PDF backend; found: ${backend_descriptors[*]:-(none)}" >&2
	exit 1
fi

export LD_LIBRARY_PATH="$APPDIR/usr/lib"

# linuxdeploy deliberately leaves a known platform-library set to the
# Debian/GNOME host. Everything else must resolve inside the AppDir. Keeping
# the contract explicit makes a newly introduced host dependency fail review.
allowed_host_sonames=(
	libX11.so.6
	libc.so.6
	libcom_err.so.2
	libdl.so.2
	libexpat.so.1
	libfontconfig.so.1
	libfreetype.so.6
	libfribidi.so.0
	libgcc_s.so.1
	libgmp.so.10
	libgpg-error.so.0
	libharfbuzz.so.0
	libm.so.6
	libpthread.so.0
	libresolv.so.2
	librt.so.1
	libstdc++.so.6
	libutil.so.1
	libwayland-client.so.0
	libxcb.so.1
	libz.so.1
)
declare -A allowed_host_lookup=()
declare -A unexpected_host_lookup=()
for soname in "${allowed_host_sonames[@]}"; do
	allowed_host_lookup["$soname"]=1
done

while IFS= read -r -d '' elf_file; do
	if [[ "$(file -b "$elf_file")" != ELF* ]]; then
		continue
	fi

	ldd_output="$(ldd "$elf_file" 2>&1 || true)"
	missing="$(grep 'not found' <<<"$ldd_output" || true)"
	if [[ -n "$missing" ]]; then
		echo "Unresolved libraries for $elf_file:" >&2
		echo "$missing" >&2
		exit 1
	fi

	while read -r soname arrow resolved_path _; do
		if [[ "$arrow" != "=>" || "$resolved_path" != /* || "$resolved_path" == "$APPDIR/"* ]]; then
			continue
		fi
		if [[ ! -v allowed_host_lookup["$soname"] ]]; then
			unexpected_host_lookup["$soname"]="$resolved_path"
		fi
	done <<<"$ldd_output"
done < <(
	find "$APPDIR/usr" \
		-path "$APPDIR/usr/share" -prune -o \
		-type f -print0
)

if ((${#unexpected_host_lookup[@]})); then
	echo "Unexpected dependencies resolved from the build host:" >&2
	for soname in "${!unexpected_host_lookup[@]}"; do
		printf '  %s => %s\n' "$soname" "${unexpected_host_lookup[$soname]}"
	done | sort >&2
	exit 1
fi

GSETTINGS_SCHEMA_DIR="$APPDIR/usr/share/glib-2.0/schemas" \
EV_BACKENDS_DIR="$APPDIR/usr/lib/evince/6/backends" \
"$APPDIR/usr/bin/evince" --version >/dev/null

echo "AppDir validation passed: PDF backend, metadata, schemas, and ELF dependencies are present."
