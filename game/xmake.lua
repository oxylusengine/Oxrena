local root_dir = path.normalize(path.join(os.scriptdir(), ".."))

target("Oxrena")
    set_kind("binary")
    set_languages("cxx23")
    -- Release builds ship their shared deps next to the executable, so look there first.
    if is_plat("linux") then
        add_rpathdirs("$ORIGIN")
    else
        add_rpathdirs("@executable_path")
    end

    add_includedirs("./src")
    add_files("./src/**.cpp")

    add_packages("oxylus")

    add_files(path.join(root_dir, "Assets", "**|.DS_Store|**/.DS_Store|.cooked/**|Maps/**"))
    add_rules("@oxylus/install_resources", {
        root_dir = path.join(root_dir, "Assets"),
        output_dir = "Assets",
    })
    add_rules("@oxylus/install_shaders", {
        output_dir = "Assets/Shaders",
    })
    add_rules("@oxylus/cook_assets", { root_dir = path.join(root_dir, "Assets") })

    -- Hell's Gate is a Quake 3 .bsp that can't be shipped with the game, drop it into Assets/Maps to play it
    after_build(function (target)
        local maps = os.files(path.join(root_dir, "Assets", "Maps", "*.bsp"))
        if #maps > 0 then
            local output = path.join(target:targetdir(), "Assets", "Maps")
            os.mkdir(output)
            for _, map in ipairs(maps) do
                os.cp(map, output)
            end
        end
    end)
target_end()
