local source = assert(arg[1], "plugin directory required")

function tr(value) return value end
function import(name)
    return assert(loadfile(source .. "/" .. name:gsub("%.", "/") .. ".lua"))()
end

local wallpaper = import("wallpaper_engine.wallpaper")
local workshop = "/steamapps/workshop/content/431960/"
local base = "/library" .. workshop .. "1"
local preset = "/steam" .. workshop .. "2"
local scene = { wp_type = "scene", resource = base .. "/scene.pkg", library_root = "/library" }
local dependent = { wp_type = "scene", resource = preset .. "/project.json", library_root = "/steam" }
local picture = base .. "/assets/path/image.PNG"
local attachment = preset .. "/files/photo.png"
local paths = {
    [base] = base,
    [base .. "/assets"] = base .. "/assets",
    [picture] = picture,
    [base .. "/assets/alias.png"] = picture,
    [base .. "/assets/escape.png"] = base .. "/assets-old/photo.png",
    [base .. "/assets/folder.png"] = base .. "/assets/folder.png",
    [preset] = preset,
    [preset .. "/files"] = preset .. "/files",
    [attachment] = attachment,
}
local invalid_paths = {
    "https://example.org/image.png", "/assets/image.png", "files/image.png", "C:\\assets\\image.png",
    "assets/../assets/image.png", "assets/./image.png", "assets//image.png", "assets/bad:name.png",
    "assets/image.html", "assets/bad\0name.png",
}
for _, input in ipairs(invalid_paths) do
    paths[base .. "/" .. input:gsub("\\", "/")] = picture
end
local function properties()
    local rows = {
        banner = { type = "image", image = "assets\\path\\image.PNG", alignment = "fit" },
        alias = { type = "image", image = "assets/alias.png", alignment = "center" },
        missing = { type = "image", image = "assets/missing.png" },
        directory = { type = "image", image = "assets/folder.png" },
        escape = { type = "image", image = "assets/escape.png" },
        line = { type = "divider", style = "harmonicdrift", color = "0.1 0.2 0.3" },
        finish = { type = "groupend" },
        photo = { type = "file" },
        speed = { type = "slider", value = 2 },
        play = { type = "usershortcut", text = "Player", value = "next", order = 4, condition = "enabled" },
        ["waywallen.media_shortcut.play"] = { type = "textinput", value = "previous" },
        ["waywallen.media_shortcut.fake"] = { type = "textinput", value = "next" },
    }
    for i, input in ipairs(invalid_paths) do
        rows["invalid" .. i] = { type = "image", image = input }
    end
    return rows
end
local ctx = {
    config = { get = function() end },
    env = function() end,
    log = function() end,
    libraries = function() return { "/steam", "/library" } end,
    fs = {
        basename = function(path) return path:match("[^/]+$") end,
        parent = function(path) return path:match("^(.*)/") end,
        extension = function(path) return path:match("%.([^./]+)$") end,
        exists = function(path) return path == scene.resource end,
        read = function(path)
            if path == base .. "/project.json" or path == dependent.resource then return path end
        end,
        canonicalize = function(path) return paths[path] end,
        is_file = function(path) return path ~= base .. "/assets/folder.png" end,
    },
    json = { parse = function(path)
        if path == dependent.resource then
            return { dependency = "1", preset = {
                banner = "ignored", line = "ignored", finish = "ignored",
                photo = "files/photo.png", speed = 3, play = "previous",
                ["waywallen.media_shortcut.play"] = "next",
            } }
        end
        return { general = { properties = properties() } }
    end },
}

for _, entry in ipairs({ scene, dependent, { wp_type = "web", resource = base } }) do
    local schema = wallpaper.properties(entry, ctx)
    if entry.wp_type == "scene" then
        local shortcut = schema["waywallen.media_shortcut.play"]
        assert(not schema.play and not schema["waywallen.media_shortcut.fake"])
        assert(shortcut.type == "combo" and shortcut.value == "" and shortcut.text:match("Player$"))
        assert(shortcut.order == 4 and shortcut.condition == "enabled" and #shortcut.options == 4)
        for i, value in ipairs({ "", "play-pause", "previous", "next" }) do
            assert(shortcut.options[i].value == value and shortcut.options[i].label)
        end
    end
    assert(schema.banner.image == picture and schema.banner.alignment == "fit")
    assert(schema.alias.image == picture and schema.alias.alignment == "center")
    assert(not schema.missing and not schema.directory and not schema.escape)
    for i, input in ipairs(invalid_paths) do assert(not schema["invalid" .. i], input) end
    assert(schema.line.style == "harmonicdrift" and schema.line.color == "0.1 0.2 0.3")
    assert(schema.finish.type == "groupend")
    assert(not schema.banner.value and not schema.line.value and not schema.finish.value)
end
local defaults = wallpaper.apply(dependent, ctx).default_user_properties
assert(defaults.photo == attachment and defaults.speed == "3")
assert(not defaults.play and not defaults["waywallen.media_shortcut.play"])
assert(not defaults.banner and not defaults.line and not defaults.finish)

paths[base .. "/assets"] = base .. "-other/assets"
paths[picture] = base .. "-other/assets/image.png"
assert(not wallpaper.properties(scene, ctx).banner)

print("property display tests passed")
