local source = assert(arg[1], "plugin directory required")

function tr(value) return value end

local modules = {}
function import(name)
    if not modules[name] then
        local file = source .. "/" .. (name:gsub("%.", "/")) .. ".lua"
        modules[name] = assert(loadfile(file))()
    end
    return modules[name]
end

local language = import("wallpaper_engine.language")

local env = {}
local settings = {}
local ctx = {
    env = function(name) return env[name] end,
    config = { get = function(name) return settings[name] end },
}

local function scene()
    return {
        language = { text = "Language", type = "combo", value = "1", options = {
            { label = "English", value = "1" },
            { label = "Spanish", value = "4" },
            { label = "French", value = "5" },
        } },
        barcolor = { text = "Bar Color", type = "color", value = "1 1 1", condition = "language.value == 1" },
        barcolor3 = { text = "Color de la barra", type = "color", value = "0.2 0.2 0.2", condition = "language.value == 4" },
        barcolor4 = { text = "Couleur de la barre", type = "color", value = "0 0 0", condition = "language.value == 5" },
        hdr = { text = "HDR", type = "bool", value = true, condition = "" },
        extra = { type = "bool", value = true, condition = "(language.value == 5 && hdr.value)" },
    }
end

env = { LANG = "es_CL.UTF-8" }
assert(language.preferred_value(scene(), ctx) == "4")
settings.wallpaper_engine_locale = "fr-fr"
assert(language.preferred_value(scene(), ctx) == "5")
settings.wallpaper_engine_locale = nil

local props = scene()
props.language.options[2].label = "Español"
assert(language.preferred_value(props, ctx) == "4")
props.language.options[2].label = "Spanish (Latin America)"
assert(language.preferred_value(props, ctx) == "4")
props.language.options[3] = { label = "Spanish", value = "7" }
assert(language.preferred_value(props, ctx) == "7")
assert(language.preferred_value({}, ctx) == nil)

local wallpaper = import("wallpaper_engine.wallpaper")
local workshop = "/steam/steamapps/workshop/content/431960/"
local entry = { wp_type = "scene", library_root = "/steam", resource = workshop .. "1/scene.pkg" }
local preset = { wp_type = "scene", library_root = "/steam", resource = workshop .. "2/project.json" }
local base = workshop .. "1/project.json"
local projects = {
    [base] = function() return { general = { properties = scene() } } end,
    [preset.resource] = function() return { dependency = "1", preset = { language = "5" } } end,
}
ctx.libraries = function() return { "/steam" } end
ctx.fs = {
    basename = function(path) return path:match("[^/]+$") end,
    parent = function(path) return path:match("^(.*)/") end,
    exists = function(path) return path == entry.resource end,
    read = function(path) if projects[path] then return path end end,
}
ctx.json = { parse = function(path) return projects[path]() end }

local function check_scene(item, expected, wire)
    local schema = wallpaper.properties(item, ctx)
    assert(schema.language.value == expected)
    for key, field in pairs(scene()) do
        assert(schema[key], "missing property " .. key)
        assert(schema[key].condition == field.condition, "changed condition for " .. key)
    end
    assert(schema["waywallen.enable_audio"] and schema["waywallen.playback_speed"])
    assert(schema["waywallen.mouse_parallax"])
    local applied = wallpaper.apply(item, ctx)
    assert(applied.default_user_properties.language == wire)
end

-- The panel needs every variant when a saved or pending value overrides the default.
check_scene(entry, "4", "4")
check_scene(preset, "5", "5")
env = { LANG = "fr_FR.UTF-8" }
check_scene(entry, "5", "5")
env = { LANG = "de_DE.UTF-8" }
check_scene(entry, "1", nil)

env = { LANG = "es_CL.UTF-8" }
projects[base] = function()
    local fields = scene()
    fields.language.options[2].value = 4
    return { general = { properties = fields } }
end
check_scene(entry, 4, "4")

local web = { wp_type = "web", resource = workshop .. "1" }
assert(wallpaper.properties(web, ctx).language.value == "1")
assert(wallpaper.apply(web, ctx).default_user_properties.language == nil)

projects[base] = nil
local video = { wp_type = "video", resource = workshop .. "1/movie.mp4" }
assert(wallpaper.properties(video, ctx) == nil)
assert(next(wallpaper.apply(video, ctx).default_user_properties) == nil)

print("scene language tests passed")
