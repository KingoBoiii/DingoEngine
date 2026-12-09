local pinMajor, pinMinor, pinPatch = DingoNetPin.version:match("^(%d+)%.(%d+)%.(%d+)$")

project "DingoEngine-Networking"
	kind "StaticLib"
	language "C++"
	cppdialect "C++20"
	staticruntime "off"

	-- N8: games link one lib with DingoNet merged in. On Windows the project's own Lib step merges it, and
	-- MSBuild re-runs that step when the package lib changes. On Linux this target is an intermediate that
	-- the post-build step below merges.
	filter "system:windows"
		targetname "DingoEngine-Networking"
		targetdir (DingoNetworkingLibDir)
	filter "system:linux"
		targetname "DingoEngine-NetworkingCore"
		targetdir ("%{wks.location}/build/bin-int/" .. outputdir .. "/%{prj.name}/core")
	filter {}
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

		-- A fresh archive every time: gmake's ar -rcs keeps an archive's old members, so merging in
		-- place would leave the previous DingoNet's objects behind.
		filter { "system:linux", "configurations:" .. config }
			postbuildcommands {
				'sh "' .. path.join(_MAIN_SCRIPT_DIR, "scripts/merge-static-libs.sh") .. '" "' .. DingoNetworkingLibDir
					.. '/libDingoEngine-Networking.a" "%{cfg.buildtarget.abspath}" "' .. packageLib .. '"'
			}
	end

	filter "system:windows"
		systemversion "latest"
		defines { "DE_PLATFORM_WINDOWS", "NOMINMAX" }
		buildoptions { "/utf-8" }

	filter "system:linux"
		defines { "DE_PLATFORM_LINUX" }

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
