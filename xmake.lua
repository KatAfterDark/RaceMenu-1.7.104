-- xmake port of CMakeLists.txt (skee64 only), targeting the 1.7-capable CommonLibSSE-NG.
-- Shaders are not built here: RaceMenu.bsa already ships every source and compiled .cso.
set_xmakever("3.0.5")

set_config("skyrim_se", false)
set_config("skyrim_vr", false)
set_config("skse_xbyak", true)

includes(os.getenv("CommonLibSSE-NG"))

set_project("skee64")
set_version("0.5.0")

set_languages("c++23")
set_warnings("allextra")
set_defaultmode("releasedbg")

add_rules("mode.debug", "mode.releasedbg")

add_requires("directxtex", "jsoncpp")

target("skee64")
    add_deps("commonlibsse-ng")
    add_packages("directxtex", "jsoncpp")

    add_rules("commonlibsse-ng.plugin", {
        name = "skee",
        author = "Expired6978",
        email = "expired6978@gmail.com"
    })

    add_files("skee64/*.cpp")
    add_headerfiles("skee64/*.h")
    add_includedirs("skee64")
    set_pcxxheader("skee64/pch.h")

    add_defines("NOMINMAX", "WIN32_LEAN_AND_MEAN", "XBYAK_NO_OP_NAMES")
    add_cxxflags("/permissive-", "/bigobj")
    add_syslinks("shlwapi")
