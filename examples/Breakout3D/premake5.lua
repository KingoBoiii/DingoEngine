project "Breakout3D"
    kind "ConsoleApp"

    targetdir ("%{wks.location}/build/bin/" .. outputdir .. "/%{prj.name}")
    objdir ("%{wks.location}/build/bin-int/" .. outputdir .. "/%{prj.name}")

    files {
        "src/**.h",
        "src/**.c",
        "src/**.hpp",
        "src/**.cpp"
    }

    includedirs {
        "%{wks.location}/include",
        "src",
        "%{IncludeDir.glm}"
    }

    links {
        "DingoEngine"
    }

    filter "system:windows"
        systemversion "latest"
        defines { "DE_PLATFORM_WINDOWS", "NOMINMAX" }

    filter "system:linux"
        defines { "DE_PLATFORM_LINUX" }

    filter "system:macosx"
        defines { "DE_PLATFORM_MACOS" }

    filter "configurations:Debug or configurations:Debug-ASan"
        symbols "On"
        defines { "DE_DEBUG" }

    filter "configurations:Release"
        optimize "On"
        defines { "DE_RELEASE" }

    filter "configurations:Distribution"
        kind "WindowedApp"
        optimize "On"
        symbols "Off"
        defines { "DE_DISTRIBUTION" }

    distributionSymbols()
    copyAssimpRuntime()
	exeMetadata {
		Name = "Breakout 3D",
		Description = "Brick breaker in 3D, an example made with Dingo Engine.",
		Company = "Codevyn Games",
		Copyright = "Copyright (c) 2024 Victor Hansen. MIT License; see THIRD-PARTY-NOTICES.md.",
	}
	embedPackKey()
