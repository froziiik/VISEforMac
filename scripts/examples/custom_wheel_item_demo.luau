-- VISE Example: Custom weapon-wheel item (`scripts/examples/custom_wheel_item_demo.luau`)
-- Clones one GTA VI 1.0.2.1 wheel row into the live catalogs. The four-table
-- layout (items, extras, records, looks) is from stinkysmegma.
-- template_id is omitted, so the row is copied from weaponspec_tool_camera_default.
-- A custom name is published as text label VISE_WHEEL_<eight hex digits>.
-- Rows stay until VISE shuts down. This script does not remove them on unload.

local ITEM_NAME = "WEAPON_VISE_FIELD_KIT"
local registered = false
local logged_idle = false

vise.on_tick(function(_dt)
    if registered then
        return
    end
    if not vise.item.is_available() then
        if not logged_idle then
            logged_idle = true
            vise.log("custom_wheel_item_demo: wheel catalogs are not readable yet")
        end
        return
    end

    local ok, status = vise.item.register_wheel_item({
        item_id = vise.joaat(ITEM_NAME),
        name = "Field Kit",
    })
    registered = true
    if not ok then
        vise.log("custom_wheel_item_demo: register refused (" .. tostring(status) .. ")")
        return
    end

    local listed = vise.item.list_registered()
    vise.log(string.format(
        "custom_wheel_item_demo: %s is_registered=%s listed=%d",
        ITEM_NAME,
        tostring(vise.item.is_registered(ITEM_NAME)),
        #listed
    ))
end)
