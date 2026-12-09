#!/usr/bin/env python3
"""Layer check for the DingoEngine folders (.claude/rules/engine-invariants.md).

A file may include headers from its own layer or a lower one; siblings on one level may not
include each other; another layer's private src/ headers are off limits unless listed below.
Known violations live in scripts/layer-exceptions.txt, which may only shrink.
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXCEPTIONS = os.path.join(ROOT, "scripts", "layer-exceptions.txt")

LEVELS = {
    "Core": 0, "Events": 0,
    "Windowing": 1, "Audio": 1, "Physics": 1,
    "Graphics": 2,
    "Asset": 3,
    "Scene": 4,
    "UI": 5,
    "ImGui": 6,
    "Runtime": 7,
}
ROOT_LEVEL = 0

# Root headers that sit in the top layer; paths are relative to include/DingoEngine.
TOP_LAYER_FILES = {"EntryPoint.h"}

# src/ headers that higher layers may include, relative to src/DingoEngine.
ENGINE_INTERNAL = {
    "Core/AssetPath.h",
    "Core/CacheManager.h",
    "Core/Crc32.h",
    "Core/CrashHandler.h",
    "Core/CrashReportText.h",
    "Core/CrashReporter.h",
    "Core/FileReaders.h",
    "Core/FileWatch.h",
    "Core/FrameClock.h",
    "Core/IO.h",
    "Core/InputBackend.h",
    "Core/Jobs.h",
    "Core/LaunchFlags.h",
    "Core/LogLifecycle.h",
    "Core/PathText.h",
    "Core/SaveDirectory.h",
    "Core/StopSignals.h",
    "Core/VfsArchive.h",
    "Events/PostedEvents.h",
    "Windowing/WindowAccess.h",
    "Audio/AudioAccess.h",
    "Physics/3D/MeshColliderSource.h",
    "Graphics/AnimatorAccess.h",
    "Graphics/ColourGrade.h",
    "Graphics/DisplayHdrProbe.h",
    "Graphics/EngineShaders.h",
    "Graphics/EnvironmentAccess.h",
    "Graphics/EnvironmentLayout.h",
    "Graphics/FramebufferFormat.h",
    "Graphics/FullscreenPass.h",
    "Graphics/GIBaker.h",
    "Graphics/GICompose.h",
    "Graphics/GraphicsDevice.h",
    "Graphics/HdrOutputAccess.h",
    "Graphics/IrradianceVolumeAccess.h",
    "Graphics/LightMath.h",
    "Graphics/MSDFData.h",
    "Graphics/NVRHI/NvrhiCommandList.h",
    "Graphics/NVRHI/NvrhiFramebuffer.h",
    "Graphics/NVRHI/NvrhiGraphicsContext.h",
    "Graphics/NVRHI/NvrhiShader.h",
    "Graphics/NVRHI/Vulkan/VulkanGraphicsContext.h",
    "Graphics/ParticleRenderer.h",
    "Graphics/PbrShaders.h",
    "Graphics/PostProcessAccess.h",
    "Graphics/Renderer2DAccess.h",
    "Graphics/Renderer3DAccess.h",
    "Graphics/RendererBackend.h",
    "Graphics/SampleCount.h",
    "Graphics/SkinnedVisibility.h",
    "Graphics/SwapChain.h",
    "Graphics/TextLayout.h",
    "Graphics/TextureDestroyedHook.h",
    "Graphics/UnmanagedShaderWatch.h",
    "Scene/AnimationDebug.h",
    "Scene/SceneDebug.h",
    "Scene/SceneServices.h",
    "UI/DingoUI/DingoUIContext.h",
    "UI/DingoUI/DingoUIDebug.h",
    "UI/DingoUI/DingoUILayer.h",
    "ImGui/ImGuiLayer.h",
}

# Resolution order of a quoted include: the including file's directory, then premake's includedirs.
INCLUDE_ROOTS = ["include", "src"]
SCAN_DIRS = ["src", "include"]
EXTS = {".h", ".hpp", ".inl", ".c", ".cpp"}
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]')


def norm(p):
    return p.replace(os.sep, "/")


def engine_rel(path):
    for base in ("src/DingoEngine/", "include/DingoEngine/"):
        if path.startswith(base):
            return path[len(base):]
    return None


def classify(path):
    """Returns (level, layer) for an engine file, or None for files outside the layers.

    Level 0 (Core, Events, root headers, the pch) is one layer, so its folders may include each other."""
    rel = engine_rel(path)
    if rel is None:
        if path in ("src/depch.h", "src/depch.cpp"):
            return ROOT_LEVEL, "Core"
        return None
    if rel in TOP_LAYER_FILES:
        return LEVELS["Runtime"], "Runtime"
    if "/" not in rel:
        return ROOT_LEVEL, "Core"
    folder = rel.split("/", 1)[0]
    if folder not in LEVELS:
        sys.exit("unmapped engine folder %s: add it to LEVELS" % folder)
    return LEVELS[folder], "Core" if folder == "Events" else folder


def collect():
    files = []
    for d in SCAN_DIRS:
        for dp, _, names in os.walk(os.path.join(ROOT, d)):
            for n in names:
                if os.path.splitext(n)[1] in EXTS:
                    files.append(norm(os.path.relpath(os.path.join(dp, n), ROOT)))
    return sorted(files)


def resolve(includer, spec, known):
    cands = []
    if spec[0] == '"':
        cands.append(os.path.dirname(includer))
    cands += INCLUDE_ROOTS
    for c in cands:
        p = norm(os.path.normpath(os.path.join(c, spec[1:])))
        if p in known:
            return p
    return None


def scan(files):
    known = set(files)
    found = {}
    for f in files:
        src = classify(f)
        if src is None:
            continue
        slevel, slayer = src
        with open(os.path.join(ROOT, f), encoding="utf-8-sig", errors="replace") as fh:
            for line in fh:
                m = INCLUDE_RE.match(line)
                if not m:
                    continue
                kind_char, name = m.groups()
                if kind_char == "<" and not name.startswith("DingoEngine/"):
                    continue
                target = resolve(f, kind_char + name, known)
                if target is None:
                    continue
                dst = classify(target)
                if dst is None:
                    continue
                dlevel, dlayer = dst
                kinds = set()
                if dlevel > slevel:
                    kinds.add("upward")
                elif dlevel == slevel and slevel > 0 and dlayer != slayer:
                    kinds.add("sibling")
                if dlayer is not None and dlayer != slayer and target.startswith("src/DingoEngine/"):
                    if engine_rel(target) not in ENGINE_INTERNAL:
                        kinds.add("private")
                if kinds:
                    found.setdefault((f, target), set()).update(kinds)
    return found


def load_exceptions():
    listed = set()
    with open(EXCEPTIONS, encoding="utf-8-sig") as fh:
        for line in fh:
            body = line.partition("#")[0]
            body = body.strip()
            if not body:
                continue
            a, sep, b = body.partition("->")
            if not sep:
                sys.exit("layer-exceptions.txt: bad line: " + line.rstrip())
            listed.add((a.strip(), b.strip()))
    return listed


def main():
    found = scan(collect())
    listed = load_exceptions()

    new = sorted(p for p in found if p not in listed)
    stale = sorted(p for p in listed if p not in found)

    for f, h in new:
        print("VIOLATION (%s): %s -> %s" % (", ".join(sorted(found[(f, h)])), f, h))
    for f, h in stale:
        print("STALE exception (no longer occurs, delete the line): %s -> %s" % (f, h))

    counts = {"upward": 0, "sibling": 0, "private": 0}
    for p in found:
        for k in found[p]:
            counts[k] += 1
    summary = "%d includes in violation (upward %d, sibling %d, private %d), %d listed, %d new, %d stale" % (
        len(found), counts["upward"], counts["sibling"], counts["private"], len(listed), len(new), len(stale))
    if "--stats" in sys.argv:
        for p in sorted(found):
            print("%s: %s -> %s" % (",".join(sorted(found[p])), p[0], p[1]))
    if new or stale:
        print("layer check FAILED: " + summary)
        return 1
    print("layer check ok: " + summary)
    return 0


if __name__ == "__main__":
    sys.exit(main())
