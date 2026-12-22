add_rules("mode.debug", "mode.release")
add_rules("plugin.compile_commands.autoupdate", {outputdir = "."})

add_repositories("levimc-repo https://github.com/LiteLDev/xmake-repo.git")

-- add_requires("levilamina x.x.x") for a specific version
-- add_requires("levilamina develop") to use develop version
-- please note that you should add bdslibrary yourself if using dev version
if is_config("target_type", "server") then
    add_requires("levilamina 26.60.14", {configs = {target_type = "server"}})
else
    add_requires("levilamina", {configs = {target_type = "client"}})
end

add_requires("levibuildscript")

if not has_config("vs_runtime") then
    set_runtimes("MD")
end

option("target_type")
    set_default("server")
    set_showmenu(true)
    set_values("server", "client")
option_end()

target("TerraReshape")
    add_rules("@levibuildscript/linkrule")
    add_rules("@levibuildscript/modpacker")
    if is_plat("windows") then
        add_defines("NOMINMAX", "UNICODE", "_HAS_CXX23=1")
        set_exceptions("none") -- To avoid conflicts with /EHa.
        add_cxflags( "/EHa", "/utf-8", "/W4", "/w44265", "/w44289", "/w44296", "/w45263", "/w44738", "/w45204")
        add_cxflags(
            "/EHs",
            "-Wno-microsoft-cast",
            "-Wno-invalid-offsetof",
            "-Wno-c++2b-extensions",
            "-Wno-microsoft-include",
            "-Wno-overloaded-virtual",
            "-Wno-ignored-qualifiers",
            "-Wno-missing-field-initializers",
            "-Wno-potentially-evaluated-expression",
            "-Wno-pragma-system-header-outside-header",
            {tools = {"clang_cl"}}
        )
        set_toolchains("clang-cl")
    end
    add_packages("levilamina")

    set_kind("shared")
    set_languages("c++20")
    set_symbols("debug")
    add_headerfiles("src/**.h")
    add_files("src/**.cpp")
    add_includedirs("src")
    if is_config("target_type", "server") then
        add_defines("LL_PLAT_S")
    --  add_includedirs("src-server")
    --  add_files("src-server/**.cpp")
    else
        add_defines("LL_PLAT_C")
    --  add_includedirs("src-client")
    --  add_files("src-client/**.cpp")
    end
    after_build(function (target)
        local output_dir = path.join(os.projectdir(), "bin", target:name())
        os.mkdir(output_dir)
        os.cp(path.join(os.projectdir(), "config.jsonc"), path.join(output_dir, "config.jsonc"))
        for pack_dir, pack_name in pairs({
            behavior_packs = "TerraReshape_BP",
            resource_packs = "TerraReshape_RP"
        }) do
            local destination = path.join(output_dir, pack_dir, pack_name)
            os.mkdir(destination)
            os.cp(path.join(os.projectdir(), "packs", pack_name, "*"), destination)
        end

        local lang_src = path.join(os.projectdir(), "lang")
        local lang_dst = path.join(output_dir, "lang")
        if os.isdir(lang_src) then
            os.mkdir(lang_dst)
            os.cp(path.join(lang_src, "*"), lang_dst)
            print("Copied lang folder to " .. lang_dst)
        end
    end)

target("terrain-preview")
    set_default(false)
    set_kind("binary")
    set_languages("c++20")
    set_toolchains("clang-cl")
    set_exceptions("cxx")
    add_defines("NOMINMAX", "UNICODE", "_UNICODE")
    add_cxflags("/utf-8")
    add_packages("levilamina", {links = {}})
    add_syslinks("gdiplus", "bcrypt")
    add_includedirs("src")
    add_files("tools/preview/*.cpp", "src/Core/Noise/Noise.cpp")
    add_files("src/WorldGen/Overworld/Landforms.cpp", "src/WorldGen/Overworld/LandformShapes.cpp",
              "src/WorldGen/Overworld/LandformVariants.cpp", "src/WorldGen/Overworld/MacroTerrain.cpp",
              "src/WorldGen/Overworld/TerrainErosion.cpp", "src/WorldGen/Overworld/TerrainPresets.cpp",
              "src/WorldGen/Overworld/Coastline.cpp", "src/WorldGen/Overworld/Hydrology.cpp",
              "src/WorldGen/Overworld/RiverNetwork.cpp", "src/WorldGen/Overworld/DensitySculpt.cpp")
