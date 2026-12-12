local source = assert(arg[1], "plugin directory required")
local now, requests, responses = 0, {}, {}
local session = {
    generation = function() return 1 end,
    ensure_http = function(ctx) return ctx.http end,
    capture_profile = function() end,
}
local workshop = { state = function() return nil end }
function import(name)
    if name == "wallpaper_engine.session" then return session end
    assert(name == "wallpaper_engine.workshop")
    return workshop
end
local subscription = assert(loadfile(source .. "/wallpaper_engine/subscription.lua"))()
local ctx = {
    log = function() end,
    time = { now = function() return now end },
    url = { encode_component = function(value) return value end },
    html = { query = function(html)
        if html == "subscribed" then
            return { { attrs = { id = "account_pulldown" } }, { attrs = { id = "SubscribeItemOptionSubscribed" } } }
        end
        return {}
    end },
    http = {},
}
function ctx.http:get(url)
    local request = { url = url }
    function request:headers() return self end
    function request:timeout() return self end
    function request:send()
        requests[#requests + 1] = self
        return assert(table.remove(responses, 1), "unexpected request " .. self.url)
    end
    return request
end
local function response(status, body, retry_after)
    return {
        status = function() return status end,
        ok = function() return status == 200 end,
        text = function() return body end,
        header_values = function(_, name)
            assert(name == "retry-after")
            return { retry_after }
        end,
    }
end

-- One 429 stops the remaining ids of the same batch from reaching Steam.
responses = { response(429, "", "120") }
local result = subscription.status(ctx, { "1", "2", "3" })
assert(result["1"] == "unknown" and result["2"] == "unknown" and result["3"] == "unknown")
assert(#requests == 1)

-- Retrying before Retry-After has passed stays local.
now = 119000
result = subscription.status(ctx, { "1", "4" })
assert(result["1"] == "unknown" and result["4"] == "unknown" and #requests == 1)

now = 120000
responses = { response(200, "subscribed") }
result = subscription.status(ctx, { "4" })
assert(result["4"] == "subscribed" and #requests == 2)

-- A Retry-After date is not parsed, but the lookup still pauses.
responses = { response(429, "", "Sat, 12 Dec 2026 17:30:00 GMT") }
result = subscription.status(ctx, { "5" })
assert(result["5"] == "unknown" and #requests == 3)
now = now + 30000
result = subscription.status(ctx, { "6" })
assert(result["6"] == "unknown" and #requests == 3)
now = now + 30000
responses = { response(200, "subscribed") }
result = subscription.status(ctx, { "6" })
assert(result["6"] == "subscribed" and #requests == 4)
print("workshop subscription tests passed")
