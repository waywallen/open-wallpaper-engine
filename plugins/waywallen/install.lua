-- Two packages come out of one build: a scene renderer and a web (CEF)
-- renderer. The Workshop source they used to share now ships inside waywallen,
-- so neither package carries Lua or the source modules any more.
local variant = lito.env("OWE_WAYWALLEN_VARIANT") or "scene"
local bundle_layout = lito.env("OWE_WAYWALLEN_PLUGIN_BUNDLE_LAYOUT") == "ON"

-- Each variant is its own plugin id, so it needs its own directory even in the
-- system layout; sharing one would make the two manifests overwrite each other.
local plugin = "share/waywallen/plugins/org.waywallen.open-wallpaper-engine"
local scene_bin = "../../../../bin/owe-scene"
local web_bin = "../../../../bin/weweb/owe-web"
if bundle_layout then
    plugin = ""
    scene_bin = "bin/owe-scene"
    web_bin = "bin/weweb/owe-web"
end
if variant == "web" and not bundle_layout then
    plugin = "share/waywallen/plugins/org.waywallen.open-wallpaper-engine.web"
end

local function plugin_path(path)
    if plugin == "" then
        return path
    end
    return plugin .. "/" .. path
end

local i18n = {
    { source = "i18n/ru.po", destination = plugin_path("i18n/ru.po") },
    { source = "i18n/zh-CN.po", destination = plugin_path("i18n/zh-CN.po") },
}

local files
local template
local values
if variant == "scene" then
    files = { i18n[1], i18n[2] }
    template = "plugin.toml.in"
    values = {
        OWE_WAYWALLEN_PLUGIN_ID = "org.waywallen.open-wallpaper-engine",
        OWE_PLUGIN_VERSION = lito.package_version,
        OWE_WAYWALLEN_PLUGIN_UPDATE_URL = "https://github.com/waywallen/open-wallpaper-engine/raw/refs/heads/main/update.json",
        OWE_WESCENE_BIN = scene_bin,
    }
elseif variant == "web" then
    files = { i18n[1], i18n[2] }
    template = "plugin-web.toml.in"
    values = {
        OWE_WAYWALLEN_PLUGIN_ID = "org.waywallen.open-wallpaper-engine.web",
        OWE_PLUGIN_VERSION = lito.package_version,
        OWE_WAYWALLEN_PLUGIN_UPDATE_URL = "https://github.com/waywallen/open-wallpaper-engine/raw/refs/heads/main/update-web.json",
        OWE_WEWEB_BIN = web_bin,
    }
else
    error("OWE_WAYWALLEN_VARIANT must be 'scene' or 'web', got '" .. variant .. "'")
end

lito.install({
    files = files,
    templates = {
        {
            input = template,
            destination = plugin_path("plugin.toml"),
            values = values,
        },
    },
    inventories = {
        {
            destination = plugin_path("files.txt"),
            relative_to = plugin,
        },
    },
})
