#!/bin/bash
# Sets up the macOS toolchain (scripts/build-macos-toolchain.sh: Homebrew's Vulkan loader, MoltenVK and
# shader tools, premake 5.0.0-beta8 and a static assimp), writes build/macos-env.sh, then the makefiles.
# Source build/macos-env.sh in each shell that builds or runs: make needs VULKAN_SDK, and the
# validation layer needs VK_ADD_LAYER_PATH.
set -euo pipefail
cd "$(dirname "$0")"

TOOLCHAIN=$(scripts/build-macos-toolchain.sh | tail -n 1)
mkdir -p vendor/assimp/lib/macosx-arm64 build
cp -f "$TOOLCHAIN/assimp/libassimp.a" vendor/assimp/lib/macosx-arm64/

export VULKAN_SDK=${VULKAN_SDK:-$TOOLCHAIN/vulkan}
{
	echo "export VULKAN_SDK=\"$VULKAN_SDK\""
	echo "export VK_ADD_LAYER_PATH=\"$TOOLCHAIN/vulkan/share/vulkan/explicit_layer.d\""
} > build/macos-env.sh
echo "Wrote build/macos-env.sh: run 'source build/macos-env.sh' before make and before running a game." >&2

exec "$TOOLCHAIN/bin/premake5" gmake "$@"
