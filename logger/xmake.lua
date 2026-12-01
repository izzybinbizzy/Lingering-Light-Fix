-- Lingering Light Logger - SKSE plugin, a debugging file for Lingering Light Fix (no download of the mod: sent on a report).
-- GPL-3.0-or-later, see LICENSE.
-- Logs each light the scene drops while floors still list it and something still holds it, and what let go of it last.
set_xmakever("3.0.0")
set_project("LingeringLightLogger")
set_version("1.0.0")
set_license("GPL-3.0-or-later")
set_arch("x64")
set_languages("c++23")
set_runtimes("MT")
add_rules("mode.releasedbg")
set_defaultmode("releasedbg")

-- the games the Floor Light Fix's call sites were read in; no VR build
set_config("skyrim_se", true)
set_config("skyrim_ae", true)
set_config("skyrim_vr", false)

-- REPRODUCIBLE BUILDS: the same source gives the same DLL, byte for byte, in whatever folder it is built. MSVC only.
add_cxflags("/Brepro", "/experimental:deterministic", "/pathmap:" .. os.projectdir() .. "=.", { force = true, tools = "cl" })
add_shflags("/Brepro", "/PDBALTPATH:%_PDB%", { force = true, tools = "link" })

includes("lib/commonlibsse-ng")

target("LingeringLightLogger", function()
    add_deps("commonlibsse-ng")
    add_defines("NOMINMAX")  -- windows.h min/max macros break std::min/max and numeric_limits::max
    add_rules("commonlibsse-ng.plugin", {
        name = "LingeringLightLogger",
        author = "izzydoingit",
        description = "Lingering Light Logger - logs each light left on the floors after the scene drops it, and what held it",
        options = { address_library = true },
    })
    add_files("src/*.cpp")
    add_headerfiles("src/*.h")
    add_includedirs("src")
    set_pcxxheader("src/PCH.h")
    set_warnings("allextra", "error")
end)
