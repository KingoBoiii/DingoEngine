-- Headless tests of the networking module (doctest): loopback sessions, no window or graphics device.
-- Generated only when the DingoNet package is present, like the module. Run from any directory.
project "Dingo-NetTests"
    kind "ConsoleApp"
    language "C++"
    cppdialect "C++20"
    staticruntime "off"

    targetdir ("%{wks.location}/build/bin/" .. outputdir .. "/%{prj.name}")
    objdir ("%{wks.location}/build/bin-int/" .. outputdir .. "/%{prj.name}")

    files {
        "src/**.h",
        "src/**.cpp"
    }

    includedirs {
        "%{wks.location}/include",
        "%{wks.location}/src",
        "%{wks.location}/vendor/doctest",
        "%{IncludeDir.glm}"
    }

    links {
        "DingoEngine"
    }

    -- doctest otherwise declares std::basic_ostream itself, which MSVC 14.44's <string_view> rejects.
    defines { "DOCTEST_CONFIG_USE_STD_HEADERS" }

    filter "system:windows"
        systemversion "latest"
        defines { "DE_PLATFORM_WINDOWS", "NOMINMAX" }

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

    copyAssimpRuntime()
    useDingoNetworking{ steam = true }
