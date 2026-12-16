local pinMajor, pinMinor, pinPatch = DingoNetPin.version:match("^(%d+)%.(%d+)%.(%d+)$")

project "DingoEngine-Networking"
	kind "StaticLib"
	language "C++"
	cppdialect "C++20"
	staticruntime "off"

	-- N8: games link one lib with DingoNet merged in. On Windows the project's own Lib step merges it, and
	-- MSBuild re-runs that step when the package lib changes. On Linux the post-build step below merges it
	-- into this same target, so a game linking the project relinks whenever the merged lib changes.
	targetname "DingoEngine-Networking"
	targetdir (DingoNetworkingLibDir)
	objdir ("%{wks.location}/build/bin-int/" .. outputdir .. "/%{prj.name}")

	files {
		"include/**.h",
		"src/**.h",
		"src/**.cpp"
	}

	includedirs {
		"include",
		"src",
		"%{wks.location}/include",
		"%{IncludeDir.glm}",
		path.join(DingoNetPackageDir, "include")
	}

	defines {
		"DE_DINGONET_PIN_MAJOR=" .. pinMajor,
		"DE_DINGONET_PIN_MINOR=" .. pinMinor,
		"DE_DINGONET_PIN_PATCH=" .. pinPatch
	}

	for config, packageConfig in pairs(DingoNetPackageConfigs) do
		local packageLib = path.join(DingoNetPackageDir, "lib", packageConfig, DingoNetLibName)

		filter { "system:windows", "configurations:" .. config }
			links { packageLib }

		-- gmake's ar -rcs keeps an archive's old members, so the archive is deleted before each
		-- archive step: the merge never sees the previous DingoNet's objects.
		filter { "system:linux", "configurations:" .. config }
			prelinkcommands { 'rm -f "%{cfg.buildtarget.abspath}"' }
			postbuildcommands {
				'sh "' .. path.join(_MAIN_SCRIPT_DIR, "scripts/merge-static-libs.sh") .. '" "%{cfg.buildtarget.abspath}" "%{cfg.buildtarget.abspath}" "' .. packageLib .. '" || { rm -f "%{cfg.buildtarget.abspath}"; exit 1; }'
			}
	end

	filter "system:windows"
		systemversion "latest"
		defines { "DE_PLATFORM_WINDOWS", "NOMINMAX" }
		buildoptions { "/utf-8" }

	filter "system:linux"
		defines { "DE_PLATFORM_LINUX" }

	filter "system:macosx"
		defines { "DE_PLATFORM_MACOS" }

	filter "configurations:Debug or configurations:Debug-ASan"
		runtime "Debug"
		symbols "On"
		defines { "DE_DEBUG" }

	filter "configurations:Release"
		runtime "Release"
		optimize "On"
		defines { "DE_RELEASE" }

	filter "configurations:Distribution"
		runtime "Release"
		optimize "On"
		symbols "Off"
		defines { "DE_DISTRIBUTION" }

	filter {}

include "test"
