#!/usr/bin/env bash
# Vendors the DingoNet release pinned in modules/Networking/DingoNet.pin into vendor/DingoNet: the Linux
# twin of fetch-dingonet.ps1, into the same tree (libDingoNet.a sits beside the Windows DingoNet.lib).
#
#   scripts/fetch-dingonet.sh                         # Debug, Release and Distribution
#   scripts/fetch-dingonet.sh Release                 # only some configs
#   scripts/fetch-dingonet.sh --source ../DingoNet    # package a local checkout (scripts/linux/Package.sh)
#   scripts/fetch-dingonet.sh --force                 # fetch again even when up to date
#
# Each zip is checked against its SHA-256 in the pin file and cached in vendor/cache. A different version
# wipes vendor/DingoNet first, so no lib of the old version stays behind for the other OS.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PIN="$ROOT/modules/Networking/DingoNet.pin"
NET="$ROOT/vendor/DingoNet"
CACHE="$ROOT/vendor/cache"

pin()
{
	sed -n "s/^[[:space:]]*$1[[:space:]]*=[[:space:]]*\([^[:space:]]*\).*/\1/p" "$PIN" | head -n1
}
VERSION="$(pin version)"
BUILD="$(pin build)"
if [[ -z "$VERSION" || -z "$BUILD" ]]; then
	echo "$PIN has no version or build" >&2
	exit 1
fi
WANTED="$VERSION.$BUILD"

SOURCE=""
FORCE=0
CONFIGS=()
while [[ $# -gt 0 ]]; do
	case "$1" in
		--source) SOURCE="${2:?--source needs a path}"; shift 2 ;;
		--source=*) SOURCE="${1#*=}"; shift ;;
		--force) FORCE=1; shift ;;
		Debug | Release | Distribution) CONFIGS+=("$1"); shift ;;
		*) echo "Unknown argument '$1' (--source <path>, --force, Debug, Release, Distribution)" >&2; exit 1 ;;
	esac
done
if [[ ${#CONFIGS[@]} -eq 0 ]]; then
	CONFIGS=(Debug Release Distribution)
fi

current=""
if [[ -f "$NET/VERSION.txt" ]]; then
	current="$(head -n1 "$NET/VERSION.txt" | tr -d '[:space:]')"
fi
have_all=1
for cfg in "${CONFIGS[@]}"; do
	[[ -f "$NET/lib/$cfg/libDingoNet.a" ]] || have_all=0
done
if [[ -z "$SOURCE" && $FORCE -eq 0 && "$current" == "$WANTED" && $have_all -eq 1 ]]; then
	echo "DingoNet $WANTED is up to date in vendor/DingoNet"
	exit 0
fi

unpack()
{
	if command -v unzip >/dev/null 2>&1; then
		unzip -q -o "$1" -d "$2"
	else
		python3 -m zipfile -e "$1" "$2"
	fi
}

release_zip()
{
	local cfg=$1
	local name="DingoNet-$WANTED-$cfg-linux-x86_64.zip"
	local archive="$CACHE/$name"
	local hash
	hash="$(pin "sha256.$cfg-linux-x86_64")"
	if [[ -z "$hash" ]]; then
		echo "$PIN has no sha256.$cfg-linux-x86_64" >&2
		exit 1
	fi
	if [[ -f "$archive" ]]; then
		echo "[cache]    $name" >&2
	else
		echo "[download] $name" >&2
		curl -fsSL --retry 3 -o "$archive.part" "https://github.com/KingoBoiii/DingoNet/releases/download/v$VERSION/$name"
		mv "$archive.part" "$archive"
	fi
	local actual
	actual="$(sha256sum "$archive" | cut -d' ' -f1)"
	if [[ "$actual" != "$hash" ]]; then
		rm -f "$archive"
		echo "$name has SHA-256 $actual, the pin says $hash (deleted it from vendor/cache)" >&2
		exit 1
	fi
	echo "$archive"
}

source_zip()
{
	local cfg=$1
	local zip
	zip="$(ls -t "$SOURCE"/build/package/DingoNet-*-"$cfg"-linux-x86_64.zip 2>/dev/null | head -n1 || true)"
	if [[ -z "$zip" ]]; then
		echo "$SOURCE/scripts/linux/Package.sh wrote no $cfg zip" >&2
		exit 1
	fi
	echo "[source]   $(basename "$zip")" >&2
	echo "$zip"
}

mkdir -p "$CACHE"
if [[ -n "$SOURCE" ]]; then
	SOURCE="$(cd "$SOURCE" && pwd)"
	if [[ ! -f "$SOURCE/scripts/linux/Package.sh" ]]; then
		echo "No DingoNet checkout at $SOURCE (no scripts/linux/Package.sh)" >&2
		exit 1
	fi
	echo "=== DingoNet from $SOURCE (${CONFIGS[*]}) ==="
	sh "$SOURCE/scripts/linux/Package.sh" "${CONFIGS[@]}"
else
	echo "=== DingoNet $WANTED, linux-x86_64 ==="
fi

shared=0
vendored=""
for cfg in "${CONFIGS[@]}"; do
	if [[ -n "$SOURCE" ]]; then
		archive="$(source_zip "$cfg")"
	else
		archive="$(release_zip "$cfg")"
	fi

	stage="$CACHE/stage-dingonet-linux-$cfg"
	rm -rf "$stage"
	mkdir -p "$stage"
	unpack "$archive" "$stage"
	if [[ ! -f "$stage/lib/$cfg/libDingoNet.a" ]]; then
		echo "$archive has no lib/$cfg/libDingoNet.a" >&2
		exit 1
	fi
	vendored="$(head -n1 "$stage/VERSION.txt" | tr -d '[:space:]')"

	if [[ $shared -eq 0 && -n "$current" && "$current" != "$vendored" && -d "$NET" ]]; then
		echo "           replacing DingoNet $current"
		rm -rf "$NET"
	fi
	mkdir -p "$NET/lib/$cfg"

	# A zip's timestamps can predate the module's objects: stamp them now, so the module recompiles
	# against the new headers and its post-build step merges the new archive.
	find "$stage" -exec touch {} +

	cp -f "$stage/lib/$cfg/libDingoNet.a" "$NET/lib/$cfg/"
	if [[ $shared -eq 0 ]]; then
		for d in include steam; do
			rm -rf "${NET:?}/$d"
			cp -r "$stage/$d" "$NET/$d"
		done
		if [[ -n "$SOURCE" ]]; then
			origin="built from $SOURCE"
		else
			origin="https://github.com/KingoBoiii/DingoNet/releases/tag/v$VERSION"
		fi
		printf '%s\n%s\n' "$vendored" "$origin" > "$NET/VERSION.txt"
		shared=1
	fi
	echo "[$cfg] libDingoNet.a ($(du -k "$NET/lib/$cfg/libDingoNet.a" | cut -f1) KB)"
	rm -rf "$stage"
done

echo "DingoNet $vendored vendored in vendor/DingoNet"
