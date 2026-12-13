local M = {}

-- Primary language code to the names authors use in the selector. The label is
-- authored text rather than a stable key, so English and native spellings are
-- both listed; an unknown spelling keeps the authored default.
local LANGUAGE_NAMES = {
    ar = { "arabic", "العربية" },
    bg = { "bulgarian", "български" },
    cs = { "czech", "čeština" },
    da = { "danish", "dansk" },
    de = { "german", "deutsch" },
    el = { "greek", "ελληνικά" },
    en = { "english" },
    es = { "spanish", "español", "espanol" },
    fi = { "finnish", "suomi" },
    fr = { "french", "français", "francais" },
    he = { "hebrew", "עברית" },
    hu = { "hungarian", "magyar" },
    id = { "indonesian" },
    it = { "italian", "italiano" },
    ja = { "japanese", "日本語" },
    ko = { "korean", "한국어" },
    nb = { "norwegian", "norsk" },
    nl = { "dutch", "nederlands" },
    pl = { "polish", "polski" },
    pt = { "portuguese", "português", "portugues" },
    ro = { "romanian", "română" },
    ru = { "russian", "russia", "русский" },
    sk = { "slovak", "slovenčina" },
    sv = { "swedish", "svenska" },
    th = { "thai", "ไทย" },
    tr = { "turkish", "türkçe" },
    uk = { "ukrainian", "українська" },
    vi = { "vietnamese", "tiếng việt" },
    zh = { "chinese", "中文", "简体中文", "繁體中文" },
}

local LANGUAGE_CODES = {}
for code, names in pairs(LANGUAGE_NAMES) do
    for _, name in ipairs(names) do
        LANGUAGE_CODES[name] = code
    end
end

-- The primary language code the host UI is in. An explicit
-- `wallpaper_engine_locale` setting wins; otherwise the daemon's environment
-- decides, in POSIX precedence.
local function ui_language_code(ctx)
    local configured = ctx.config.get("wallpaper_engine_locale")
    if type(configured) == "string" and configured ~= "" then
        local code = string.match(string.lower(configured), "^(%a+)")
        if code then return code end
    end
    for _, name in ipairs({ "LC_ALL", "LC_MESSAGES", "LANG" }) do
        local value = ctx.env(name)
        if type(value) == "string" and value ~= "" then
            local code = string.match(value, "^(%a+)")
            if code then
                code = string.lower(code)
                if code ~= "c" and code ~= "posix" then return code end
            end
        end
    end
    return nil
end

-- The value of the scene's own language selector that matches the host UI, or
-- nil when the scene has no selector or offers no matching language; the
-- authored default then stays untouched.
function M.preferred_value(props, ctx)
    local selector = props["language"]
    if type(selector) ~= "table" or selector.type ~= "combo" or
        type(selector.options) ~= "table" then
        return nil
    end
    local code = ui_language_code(ctx)
    if not code then return nil end
    local fallback = nil
    for _, option in ipairs(selector.options) do
        if type(option) == "table" then
            local label = string.lower(tostring(option.label or ""))
            if LANGUAGE_CODES[label] == code then return option.value end
            local base = string.match(label, "^(.-)%s*%(")
            if fallback == nil and base and LANGUAGE_CODES[base] == code then
                fallback = option.value
            end
        end
    end
    return fallback
end

return M
