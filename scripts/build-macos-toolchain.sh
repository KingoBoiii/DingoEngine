#!/bin/bash
# Sets up what the engine needs to build on macOS (Apple silicon): Homebrew's Vulkan loader, MoltenVK,
# shaderc, SPIRV-Cross and validation layers, plus premake 5.0.0-beta8 (the version vendor/premake/bin
# carries for Windows and Linux; Homebrew's premake 5.0.0 rejects the workspace) and the static
# assimp 6.0.4 the other platforms use, both built from source.
#
# Usage: scripts/build-macos-toolchain.sh [cache-dir]   (default: ~/.cache/dingo-toolchain)
# Prints the toolchain directory as the last line of stdout: VULKAN_SDK=<dir>/vulkan,
# VK_ADD_LAYER_PATH=<dir>/vulkan/share/vulkan/explicit_layer.d, <dir>/bin/premake5, and
# <dir>/assimp/libassimp.a belongs in vendor/assimp/lib/macosx-arm64/. A finished toolchain is
# reused; changing a version below builds a new one beside it. Progress goes to stderr.
set -euo pipefail

PREMAKE_TAG=v5.0.0-beta8
ASSIMP_TAG=v6.0.4
BREW_PACKAGES=(vulkan-headers vulkan-loader molten-vk shaderc spirv-cross vulkan-validationlayers cmake ninja)

step() { echo "[toolchain] $*" >&2; }

if ! command -v brew >/dev/null; then
	echo "Homebrew is required: https://brew.sh" >&2
	exit 1
fi
BREW=$(brew --prefix)

missing=()
for package in "${BREW_PACKAGES[@]}"; do
	brew list --versions "$package" >/dev/null || missing+=("$package")
done
if ((${#missing[@]})); then
	step "brew install ${missing[*]}"
	brew install "${missing[@]}" >&2
fi

CACHE=${1:-$HOME/.cache/dingo-toolchain}
DEST=$CACHE/macos-$(uname -m)-premake-$PREMAKE_TAG-assimp-$ASSIMP_TAG-vulkan-$(brew list --versions vulkan-loader | awk '{print $2}')

if [[ -f $DEST/.complete ]]; then
	echo "$DEST"
	exit 0
fi

STAGE=$DEST.partial
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
rm -rf "$STAGE"
mkdir -p "$STAGE/vulkan/include" "$STAGE/vulkan/lib" "$STAGE/bin" "$STAGE/assimp"

# A VULKAN_SDK of its own rather than $BREW itself, so the engine's include path doesn't pick up every
# other Homebrew header (an older spdlog or fmt among them).
step "Vulkan SDK view of $BREW"
for dir in vulkan vk_video shaderc spirv_cross; do
	ln -s "$BREW/include/$dir" "$STAGE/vulkan/include/$dir"
done
for lib in libvulkan.dylib libvulkan.1.dylib libshaderc_combined.a libspirv-cross-core.a libspirv-cross-glsl.a libspirv-cross-hlsl.a; do
	ln -s "$BREW/lib/$lib" "$STAGE/vulkan/lib/$lib"
done

# Homebrew's manifest names the layer library without a path, which dyld doesn't search for under
# $BREW/lib: this copy names it in full, for VK_ADD_LAYER_PATH.
LAYERS=$(brew --prefix vulkan-validationlayers)
mkdir -p "$STAGE/vulkan/share/vulkan/explicit_layer.d"
sed "s|\"library_path\": \"[^\"/]*\"|\"library_path\": \"$LAYERS/lib/libVkLayer_khronos_validation.dylib\"|" \
	"$LAYERS/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json" \
	> "$STAGE/vulkan/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json"

cd "$WORK"

step "premake $PREMAKE_TAG"
git clone -q --depth 1 -b "$PREMAKE_TAG" https://github.com/premake/premake-core.git
make -C premake-core -f Bootstrap.mak osx PLATFORM=ARM64 -j"$(sysctl -n hw.ncpu)" >&2
cp premake-core/bin/release/premake5 "$STAGE/bin/"

step "assimp $ASSIMP_TAG"
git clone -q --depth 1 -b "$ASSIMP_TAG" https://github.com/assimp/assimp.git
cmake -S assimp -B build-assimp -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
	-DCMAKE_OSX_ARCHITECTURES="$(uname -m)" -DBUILD_SHARED_LIBS=OFF -DASSIMP_BUILD_TESTS=OFF \
	-DASSIMP_BUILD_ASSIMP_TOOLS=OFF -DASSIMP_WARNINGS_AS_ERRORS=OFF >&2
cmake --build build-assimp >&2
cp build-assimp/lib/libassimp.a "$STAGE/assimp/"

touch "$STAGE/.complete"
rm -rf "$DEST"
mv "$STAGE" "$DEST"
step "done: $DEST"
echo "$DEST"
