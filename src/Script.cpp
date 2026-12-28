// Over-the-shoulder and first person camera. The game's logic is Lua, and so is this: a script of ours runs once per
// frame inside the game's own Lua state, adds a camera to the scene and keeps it on top of the
// engine's camera stack while the player walks around. Because it is a real game camera, walking
// directions, mouse picking and hotspots all follow it. The game's cameras keep changing underneath
// and are back in charge as soon as ours is popped (cutscenes, conversations, close-ups).
#include "Common.h"

static const char* const kFollowScript = R"LUA(
local reg = debug.getregistry()
local CAM = 'tomivr_cam'
local orig = reg.TomiVR_orig                    -- survives a reload of this script
if not orig then
    orig = { push = CameraPush, delay = RenderDelay, save = SaveGame }
    reg.TomiVR_orig = orig
end
local following, walking, dialogReleased = false, false, false
local yaw, dist, pos = 0, 0, nil
local keepView = false
local stuckFor = 0                              -- seconds for which the game has not let him walk

local function sceneOf(player) return player and AgentGetScene(player) end
local function activeName(scene) local c = SceneGetCamera(scene) return c and AgentGetName(c) or '' end
local function isCutsceneCam(name)
    return name ~= '' and AgentExists(name) and PropertyHasGlobal(AgentGetProperties(name), 'cam_cutscene.prop')
end
local function headingOf(player)
    local f = AgentGetForwardVec(player, true)
    return math.deg(math.atan2(f.x, f.z))
end
local function wrap(a) return (a + 180) % 360 - 180 end

-- First person without a body: nothing of Guybrush may be drawn, neither he nor what is attached to him (hook, shadow).
-- To the game he must stay visible, or it treats him as absent, so only draw them too small to see.
local shrunk, attachedCheck = {}, 0
local function belongsTo(name, player)
    for i = 1, 5 do
        if name == player then return true end
        local parent = AgentGetParent(name)
        if not parent then return false end
        name = AgentGetName(parent)
    end
end
local function showPlayer()
    for name, scale in pairs(shrunk) do if AgentExists(name) then AgentSetProperty(name, 'Render Global Scale', scale) end end
    shrunk, attachedCheck = {}, 0
end
local function shrinkPlayer(scene, player, dt)
    attachedCheck = attachedCheck - dt
    if attachedCheck > 0 then return end
    attachedCheck = 0.1                         -- he may be handed something at any time
    for _, agent in ipairs(SceneGetAgents(scene)) do
        local name = type(agent) == 'string' and agent or AgentGetName(agent)
        if not shrunk[name] and name ~= CAM and belongsTo(name, AgentGetName(player)) then
            local scale = AgentGetProperty(name, 'Render Global Scale')
            if scale then shrunk[name] = scale AgentSetProperty(name, 'Render Global Scale', 0.0001) end
        end
    end
end

local function stopWalking()
    if walking then walking = false DirectControl_Stop() end
end
local function release()
    showPlayer()
    if following then
        following = false
        stopWalking()
        if AgentExists(CAM) then CameraPop(CAM) end
    end
end

-- Camera triggers push the next fixed camera while Guybrush walks. Let them, but stay on top, and
-- skip the short render freeze that hides the cut.
CameraPush = function(cam, ...)
    orig.push(cam, ...)
    if following and Game_GetMode() == eModeNavigate and AgentExists(CAM) then
        local name = type(cam) == 'string' and cam or AgentGetName(cam)
        if name ~= CAM and not isCutsceneCam(name) then orig.push(CAM) end
    end
end
RenderDelay = function(...)
    if following and Game_GetMode() == eModeNavigate then return end
    return orig.delay(...)
end

)LUA" R"LUA(
-- Shadows. The engine can cast them, but the game never does: it puts a round spot under everyone. Add a black light, which
-- brightens nothing and only casts shadows, let the characters cast them and hide the spots.
local LAMP = 'tomivr_shadow'
local FAR = { 'sky', 'cloud', 'ocean', 'water', 'ripple', 'star', '^sun', 'fx', 'glow', 'rain', 'logo', 'fog', 'halo', 'shimmer', 'transition' }
local casters, spots, lamps = {}, {}, {}        -- agent -> what it was like; the spots that we hid; the lights of this scene
local shadowCheck, shadowDir, lampLeaves = 0, nil, false
local function isFar(group)                      -- what is far away, glows or is water has no use for shadows
    for _, word in ipairs(FAR) do if group:lower():find(word) then return true end end
    return false
end
local function luminance(c) return 0.3 * c.r + 0.6 * c.g + 0.1 * c.b end
local function agentName(a) return type(a) == 'string' and a or AgentGetName(a) end
local function setShadow(name, on)              -- its own, instead of the round spot
    local was = casters[name]
    if was.on == on then return end
    was.on = on
    AgentSetProperty(name, 'Cast Shadow', on)
    AgentSetProperty(name, 'Receive Shadows', not on and was.receive)       -- on themselves they are blotchy
end
local function removeShadows()
    for name in pairs(casters) do if AgentExists(name) then setShadow(name, false) end end
    for spot in pairs(spots) do if AgentExists(spot) then AgentHide(spot, false) end end
    casters, spots, lamps, shadowCheck, shadowDir = {}, {}, {}, 0, nil
    if AgentExists(LAMP) then lampLeaves = true AgentDestroy(LAMP) end
end
local function addLamp(scene)
    casters, spots, lamps, shadowDir = {}, {}, {}, nil      -- a new scene has new agents
    AgentCreate(LAMP, 'module_light.prop', Vector(0, 10, 0), Vector(60, 0, 0), scene, false, false)
    AgentSetProperty(LAMP, 'Light Type', 'Directional casting shadows')
    AgentSetProperty(LAMP, 'Light Color', Color(0, 0, 0, 1))
    AgentSetProperty(LAMP, 'Light Turned On', true)
    RenderSetFXShadowsRenderingQuality(2)       -- soft edges
    local seen = {}
    for _, agent in ipairs(SceneGetAgents(scene)) do
        local name = agentName(agent)
        local groups = name ~= LAMP and AgentGetProperty(name, 'Light Intensity') and AgentGetProperty(name, 'Light Groups')
        if groups then
            local lit = 0                       -- does it light characters?
            for i = 0, ContainerGetNumElements(groups) - 1 do
                local group = ContainerGetElement(groups, i)
                if type(group) == 'string' then
                    local g = group:lower()
                    if g:find('^guybrush') and not g:find('eye') then lit = 1 elseif g == 'default' then lit = math.max(lit, 0.3) end
                    if not seen[group] and not isFar(group) then seen[group] = true LightAddGroup(LAMP, group) end
                end
            end
            local n = name:lower()
            if lit > 0 and not (n:find('amb') or n:find('bounce') or n:find('eye') or n:find('lightning')) then lamps[name] = lit end
        end
    end
end
local function characterOf(name)                -- the player and everyone with a spot
    local player = AgentGetName(Game_GetPlayer())
    for i = 1, 5 do
        if name == player or AgentExists(name .. '_shadow') then return name end
        local parent = AgentGetParent(name)
        if not parent then return nil end
        name = AgentGetName(parent)
    end
end
local function updateShadows(strength, dt)
    local scene, player = Game_GetScene(), Game_GetPlayer()
    if strength == 0 or not scene or not player or not RenderSetFXShadowsRenderingQuality then
        if next(casters) or AgentExists(LAMP) and not lampLeaves then removeShadows() end
        return
    end
    if lampLeaves and AgentExists(LAMP) then return end     -- it goes at the end of the frame
    lampLeaves = false
    if not AgentExists(LAMP) then addLamp(scene) shadowCheck = 0 end
    shadowCheck = shadowCheck - dt
    local at = AgentGetWorldPos(player)
    if shadowCheck <= 0 then                    -- people come and go, and pick things up
        shadowCheck = 0.25
        -- The engine draws one shadow map for each, up to 8. If there are more it draws none at all.
        local near = {}
        for _, agent in ipairs(SceneGetAgents(scene)) do
            local name = agentName(agent)
            if not casters[name] and not name:find('^fx') and not name:find('_shadow$') and AgentGetProperty(name, 'Cast Shadow') == false and characterOf(name) then
                casters[name] = { on = false, receive = AgentGetProperty(name, 'Receive Shadows') }
            end
            if casters[name] and not AgentIsHidden(name) then
                local p = AgentGetWorldPos(name)
                local far = (p.x - at.x) ^ 2 + (p.y - at.y) ^ 2 + (p.z - at.z) ^ 2
                near[#near + 1] = { name = name, far = AgentExists(name .. '_shadow') and far or far + 1 }     -- people before what they hold
            end
        end
        table.sort(near, function(a, b) return a.far < b.far end)
        local on = {}
        for i = 1, math.min(8, #near) do on[near[i].name] = true end
        for name in pairs(casters) do if not on[name] and AgentExists(name) then setShadow(name, false) end end
        for name in pairs(casters) do
            if on[name] then setShadow(name, true) end
            local spot = name .. '_shadow'
            if AgentExists(spot) then
                if on[name] and not AgentIsHidden(spot) then spots[spot] = true AgentHide(spot, true)
                elseif not on[name] and spots[spot] then spots[spot] = nil AgentHide(spot, false) end
            end
        end
    end
    -- Away from the lights that fall on him, the brightest counting most; from high enough for a short shadow.
    local x, y, z = 0, 0, 0
    for name, lit in pairs(lamps) do
        if AgentExists(name) and AgentGetProperty(name, 'Light Turned On') then
            local d
            if name:lower():find('directional') then d = AgentGetForwardVec(name, true)
            else local l = AgentGetWorldPos(name) d = Vector(at.x - l.x, at.y + 1 - l.y, at.z - l.z) end
            local far = math.sqrt(d.x * d.x + d.y * d.y + d.z * d.z)
            if far > 0.1 and d.y < 0 then
                local near, limit = AgentGetProperty(name, 'Light Min Distance') or 0, AgentGetProperty(name, 'Light Max Distance') or 0
                local fade = limit > near and math.max(0, math.min(1, (limit - far) / (limit - near))) or 1
                local w = lit * fade * (AgentGetProperty(name, 'Light Intensity') or 0) * (AgentGetProperty(name, 'Light Dimmer') or 1) * luminance(AgentGetProperty(name, 'Light Color'))
                w = w * w / far
                x, y, z = x + d.x * w, y + d.y * w, z + d.z * w
            end
        end
    end
    local flat = math.sqrt(x * x + z * z)
    if flat < 1e-6 then x, z, flat = 0.6, 0.8, 1 y = -1.4 end
    local slope = math.max(0.8, math.min(2.5, -y / flat))
    local want = Vector(x / flat, -slope, z / flat)
    if not shadowDir then shadowDir = want end
    local k = 1 - math.exp(-dt * 2)
    shadowDir = Vector(shadowDir.x + (want.x - shadowDir.x) * k, shadowDir.y + (want.y - shadowDir.y) * k, shadowDir.z + (want.z - shadowDir.z) * k)
    AgentSetWorldRot(LAMP, Vector(math.deg(math.atan2(-shadowDir.y, math.sqrt(shadowDir.x * shadowDir.x + shadowDir.z * shadowDir.z))), math.deg(math.atan2(shadowDir.x, shadowDir.z)), 0))
    AgentSetProperty(LAMP, 'Light Intensity', strength)
end

)LUA" R"LUA(
-- Touching things in first person. What his hand touches lights up, and the trigger of that hand uses it: the game is
-- told that it was clicked. A light of ours shines on nothing but our own light group, which the object joins meanwhile.
-- Doors and the like are often part of the scenery, with only an invisible object to click; there a lamp lights the spot. So it
-- does if the object has light groups that differ from those of its kind, because they could not be put back.
local GLOW, SPOTLIGHT, GROUPS = 'tomivr_glow', 'tomivr_spot', 'Render Lighting Groups'
local NAMES, POPUP = { 'tomivr_name1', 'tomivr_name2' }, 'ui_subtitle_popUp'
local touched, glowing, touchCheck, touchScene = {}, {}, 0, nil     -- hand -> agent; the agents in our light group
local glowLeaves = false
local function setGlow(name, on)
    glowing[name] = on or nil
    if on then ShaderSetLightGroup(name, GLOW, false)       -- false: only this object, not all of its kind
    else PropertyRemove(AgentGetProperties(name), GROUPS) end
end
-- What the game calls it, as it does when the cursor points at it. The text has a virtual screen of 1088 lines for the left hand
-- and 1092 for the right one, by which the renderer (hkScreenCam) knows that it belongs above that hand.
local function showName(i, name)
    local label = NAMES[i]
    local text = name and AgentExists(name) and Game_GetPopUpText(AgentFind(name)) or ''
    if text == '' then if AgentExists(label) then AgentHide(label, true) end return end
    if not AgentExists(POPUP) then return end
    if not AgentExists(label) then
        AgentCreate(label, 'module_text.prop', Vector(0, 0, 0), Vector(0, 0, 0), AgentGetScene(POPUP), false, false)
        for _, key in ipairs({ 'Text Font', 'Text Alignment Horizontal', 'Text Alignment Vertical', 'Text Shadow Color', 'Text Shadow Height', 'Text Extrude X', 'Text Extrude Y' }) do
            local value = AgentGetProperty(POPUP, key)
            if value ~= nil then AgentSetProperty(label, key, value) end
        end
        local lines = 1084 + 4 * i
        local size = AgentGetProperty(label, 'Text Reference Screen Size')
        size.x, size.y = 1920 * lines / 1080, lines
        AgentSetProperty(label, 'Text Reference Screen Size', size)
        AgentSetProperty(label, 'Text Color', Color(1, 0.85, 0.5, 1))
    end
    AgentSetProperty(label, 'Text String', text)
    AgentHide(label, false)
end
-- While a hand touches something the cursor is hidden, so do not name what is under it.
local quiet = false
local function quietPopUp(on)
    if not on and not quiet then return end
    quiet = on
    if AgentExists(POPUP) then AgentHide(POPUP, on or (AgentGetProperty(POPUP, 'Text String') or '') == '') end
end
local function stopTouching()
    quietPopUp(false)
    for i = 1, 2 do showName(i) end
    for name in pairs(glowing) do if AgentExists(name) then setGlow(name, false) end end
    touched, glowing, touchCheck = {}, {}, 0
    if AgentExists(SPOTLIGHT) and not glowLeaves then AgentSetProperty(SPOTLIGHT, 'Light Turned On', false) end
end
local function removeTouchLights()
    stopTouching()
    for _, name in ipairs({ GLOW, SPOTLIGHT, NAMES[1], NAMES[2] }) do if AgentExists(name) then glowLeaves = true AgentDestroy(name) end end
end
local function addTouchLights(scene)
    for _, name in ipairs({ GLOW, SPOTLIGHT }) do
        AgentCreate(name, 'module_light.prop', Vector(0, 0, 0), Vector(0, 0, 0), scene, false, false)
        AgentSetProperty(name, 'Light Color', Color(1, 0.85, 0.5, 1))
        AgentSetProperty(name, 'Dynamic on LightMap', true)         -- also on scenery with baked light
    end
    AgentSetProperty(GLOW, 'Light Type', 'Local Ambient Light')
    AgentSetProperty(GLOW, 'Light Intensity', 1.3)
    AgentSetProperty(GLOW, 'Light Min Distance', 100000)
    AgentSetProperty(GLOW, 'Light Max Distance', 200000)
    AgentSetProperty(GLOW, 'Light Turned On', true)
    LightAddGroup(GLOW, GLOW)
    AgentSetProperty(SPOTLIGHT, 'Light Type', 'Point Light')
    AgentSetProperty(SPOTLIGHT, 'Light Intensity', 3)
    AgentSetProperty(SPOTLIGHT, 'Light Min Distance', 0.3)
    AgentSetProperty(SPOTLIGHT, 'Light Max Distance', 1.8)
    AgentSetProperty(SPOTLIGHT, 'Light Turned On', false)
    local seen = {}
    for _, agent in ipairs(SceneGetAgents(scene)) do
        local name = agentName(agent)
        local groups = AgentGetProperty(name, 'Light Intensity') and AgentGetProperty(name, 'Light Groups')
        for i = 0, groups and ContainerGetNumElements(groups) - 1 or -1 do
            local group = ContainerGetElement(groups, i)
            if type(group) == 'string' and group ~= GLOW and not seen[group] and not group:lower():find('^guybrush') and not isFar(group) then seen[group] = true LightAddGroup(SPOTLIGHT, group) end
        end
    end
end
-- The object whose box is nearest to the fingers. Whatever he stands in the middle of cannot be meant.
local function objectAt(scene, player, hand, head, last)
    local best, bestFar = nil, 1000
    for _, agent in ipairs(SceneGetSelectableAgents(scene)) do
        local name = agentName(agent)
        local lo, hi = AgentGetProperty(name, kExtentsMin), AgentGetProperty(name, kExtentsMax)
        if lo and hi and AgentGetProperty(name, 'Selectable') and AgentGetProperty(name, kGameSelectable) and not AgentIsHidden(name)
           and Game_IsUseable(name) and not belongsTo(name, player) then
            local h, e = AgentWorldToLocal(name, hand), AgentWorldToLocal(name, head)
            local far, size, inside = 0, 1, true
            for _, axis in ipairs({ 'x', 'y', 'z' }) do
                local out = math.max(lo[axis] - h[axis], h[axis] - hi[axis], 0)
                far, size = far + out * out, size * (hi[axis] - lo[axis] + 0.05)
                inside = inside and e[axis] > lo[axis] and e[axis] < hi[axis]
            end
            far = math.sqrt(far)
            if not inside and far < (name == last and 0.28 or 0.2) then
                far = far + size * 0.001 - (name == last and 0.04 or 0)     -- the smaller of two, and no flicker between them
                if far < bestFar then best, bestFar = name, far end
            end
        end
    end
    return best, bestFar
end
-- hands: 1 left, 2 right, 3 both are there; use: the hand whose trigger was pulled, or 0. Returns which of them touch something, + 4 * those that have just begun to.
local function updateTouch(canTouch, dt, hands, lx, ly, lz, rx, ry, rz, use)
    local scene = Game_GetScene()
    if touchScene ~= scene then touched, glowing, touchScene = {}, {}, scene end
    if not canTouch or hands == 0 then if next(touched) then stopTouching() end return 0 end
    if glowLeaves and AgentExists(GLOW) then return 0 end   -- it goes at the end of the frame
    glowLeaves = false
    local player = Game_GetPlayer()
    if use ~= 0 and touched[use] and AgentExists(touched[use]) then
        stopWalking()
        Game_OnMouseLUp({ agent = AgentFind(touched[use]), x = 0.5, y = 0.5 })
    end
    local new = 0
    touchCheck = touchCheck - dt
    if touchCheck <= 0 then
        touchCheck = 0.05
        local head, at, spot = AgentGetWorldPos(CAM), { Vector(lx, ly, lz), Vector(rx, ry, rz) }, nil
        local found, far = {}, {}
        for i = 1, 2 do if hands == i or hands == 3 then found[i], far[i] = objectAt(scene, AgentGetName(player), at[i], head, touched[i]) end end
        if found[1] and found[2] then                       -- one hand at a time: the one that was first, or else is nearer
            local first = touched[1] and 1 or touched[2] and 2 or far[1] <= far[2] and 1 or 2
            found[3 - first] = nil
        end
        for i = 1, 2 do
            local name = found[i]
            if name ~= touched[i] then touched[i] = name showName(i, name) if name then new = new + 4 * i end end
        end
        if next(touched) and not AgentExists(GLOW) then addTouchLights(scene) end
        for name in pairs(glowing) do if name ~= touched[1] and name ~= touched[2] and AgentExists(name) then setGlow(name, false) end end
        for i, name in pairs(touched) do
            if glowing[name] then
            elseif AgentGetProperty(name, 'D3D Mesh') and not PropertyIsLocal(AgentGetProperties(name), GROUPS) then setGlow(name, true)
            else spot = at[i] end
        end
        if AgentExists(SPOTLIGHT) then
            AgentSetProperty(SPOTLIGHT, 'Light Turned On', spot ~= nil)
            if spot then                                    -- a little on his side of it
                local x, y, z = head.x - spot.x, head.y - spot.y, head.z - spot.z
                local k = 0.35 / math.max(math.sqrt(x * x + y * y + z * z), 0.35)
                AgentSetWorldPos(SPOTLIGHT, Vector(spot.x + x * k, spot.y + y * k, spot.z + z * k))
            end
        end
    end
    quietPopUp(next(touched) ~= nil)
    return (touched[1] and 1 or 0) + (touched[2] and 2 or 0) + new
end

)LUA" R"LUA(
local buried, leavingGrave = false, false        -- see hideInGrave
-- Saved games must not know about our camera, lights or a hidden Guybrush, so that they also load without the mod.
SaveGame = function(...)
    if buried then buried = false AgentHide(Game_GetPlayer(), false) end
    keepView = following
    release()
    removeShadows()
    removeTouchLights()
    if AgentExists(CAM) then
        if AgentGetProperty('logic_camera', 'Camera - Last Active') == CAM then
            AgentSetProperty('logic_camera', 'Camera - Last Active', activeName(AgentGetScene(CAM)))
        end
        AgentDestroy(CAM)
    end
    return orig.save(...)
end

local function upvalue(func, name)
    for i = 1, 60 do
        local k, v = debug.getupvalue(func, i)
        if not k then return nil end
        if k == name then return v end
    end
end
-- Off in set pieces that are played from a fixed spot, such as the sword fight that opens episode 2.
local function canPath()
    local counter = upvalue(Game_EnablePathing, 'mEnableCounterPathing')
    return not counter or counter:IsEnabled()
end

-- One-line remarks ("That's a mast.") keep our view; real cutscenes and conversations do not.
local function isRemark()
    local solo, main = upvalue(Dialog_OnBegin, 'mSoloItemIDs'), upvalue(Dialog_OnBegin, 'mDialogID')
    if not solo or main ~= 0 or #solo == 0 then return false end
    for _, id in ipairs(solo) do if DialogIsSoloItemCutscene(id) then return false end end
    return true
end

-- How far the camera can back off before it leaves the area around the walkable floor (= walls).
local function freeDistance(player, p, fx, fz, side, want)
    local boxes = PathAgentGetWalkBoxes(player)
    local free = 1                              -- any closer and his head fills the view
    while free < want do
        local d = math.min(free + 0.3, want)
        local q = Vector(p.x - fx * d - fz * side, p.y, p.z - fz * d + fx * side)
        local n = WalkBoxesPosOnWalkBoxes(q, 0, boxes, 1)
        local dx, dz = n.x - q.x, n.z - q.z
        if dx * dx + dz * dz > 1 then break end
        free = d
    end
    return free
end

-- Seen from behind, a door or an invisible blocker would catch every click meant for the room, so stop
-- in front of the bounding box of anything clickable between Guybrush's head and the camera.
local function clickableLimit(scene, player, p, fx, fz, side, height, want)
    local head = Vector(p.x, p.y + height, p.z)
    local cam = Vector(p.x - fx * want - fz * side, p.y + height, p.z - fz * want + fx * side)
    local playerName, limit = AgentGetName(player), want
    for _, agent in ipairs(SceneGetSelectableAgents(scene)) do
        local name = type(agent) == 'string' and agent or AgentGetName(agent)
        local lo, hi = AgentGetProperty(name, kExtentsMin), AgentGetProperty(name, kExtentsMax)
        if name ~= playerName and lo and hi then
            local a, b = AgentWorldToLocal(name, head), AgentWorldToLocal(name, cam)
            local enter, leave = 0, 1
            for _, axis in ipairs({ 'x', 'y', 'z' }) do
                local from, delta = a[axis], b[axis] - a[axis]
                if math.abs(delta) < 1e-5 then
                    if from < lo[axis] or from > hi[axis] then leave = -1 end
                else
                    local t0, t1 = (lo[axis] - from) / delta, (hi[axis] - from) / delta
                    enter, leave = math.max(enter, math.min(t0, t1)), math.min(leave, math.max(t0, t1))
                end
            end
            if enter > 0 and enter <= leave then limit = math.min(limit, want * enter - 0.15) end
        end
    end
    return math.max(limit, 0.75)
end
local clickLimit, clickCheck = 10, 0

-- Fades are the black background of a text that just covers the screen. Text has a virtual screen of 1920 x 1080;
-- a slightly different one tells the renderer (hkScreenCam) to fill the whole view with this one.
local function markFade()
    if not AgentExists('ui_overlay') then return end
    local size = AgentGetProperty('ui_overlay', 'Text Reference Screen Size')
    if size and size.y == 1080 then
        size.x, size.y = size.x * 1084 / 1080, 1084
        AgentSetProperty('ui_overlay', 'Text Reference Screen Size', size)
    end
end

-- The inventory dims the game with the same kind of background, a gray rectangle in mid-air here. Leave out only that
-- background: the object itself may also keep clicks away from the scene.
local function hideInventoryDimmer()
    local name = 'ui_inventory_fadeOutBlocker'
    if AgentExists(name) and AgentGetProperty(name, 'Text Background') then AgentSetProperty(name, 'Text Background', false) end
end

-- Episode 5 starts with Guybrush in his grave, while his model waits in plain sight next to the grog machine, where only
-- the original camera does not look. The scene that lets him out first puts him under the dirt: show him from there on.
local function hideInGrave(player)
    local dirt = 'obj_dirtGraveGuybrush'
    if not player or not AgentExists(dirt) then buried, leavingGrave = false, false return end
    if LogicGet('bEscapedGrave') then leavingGrave = true
    elseif Game_GetMode() == eModeCloseUp then leavingGrave = false                  -- waiting for a click
    elseif not leavingGrave then
        local grave, head = AgentGetWorldPos(dirt), AgentGetWorldPos(player, 'Head')
        leavingGrave = head.y < grave.y and VectorDistance(head, grave) < 2
    end
    if buried == leavingGrave then
        buried = not leavingGrave
        AgentHide(player, buried)
    end
end

-- Roomscale: take him along with the player, in small steps that stay on the floor, so that he goes around things and up and
-- down stairs, but not through a wall that the player walks through. Returns how far he went.
local function stepAlong(player, x, z)
    local boxes, p = PathAgentGetWalkBoxes(player), AgentGetWorldPos(player)
    local goal, at = Vector(p.x + x, p.y, p.z + z), VectorCopy(p)
    local from = WalkBoxesPosOnWalkBoxes(p, 0, boxes, 1)
    local floor, left = from.y, math.sqrt(x * x + z * z)
    local astray = math.abs(from.x - p.x) + math.abs(from.z - p.z)
    if astray > 0.4 then return 0, 0 end                    -- the game has put him somewhere else on purpose
    for i = 1, 10 do
        local k = math.min(0.05 / left, 1)
        local n = WalkBoxesPosOnWalkBoxes(Vector(at.x + (goal.x - at.x) * k, at.y, at.z + (goal.z - at.z) * k), 0, boxes, 1)
        local still = math.sqrt((goal.x - n.x) ^ 2 + (goal.z - n.z) ^ 2)
        if still > left - 0.001 or math.abs(n.x - at.x) + math.abs(n.z - at.z) > 0.15 + astray then break end
        astray = 0
        at.x, at.y, at.z, left = n.x, at.y + n.y - floor, n.z, still
        floor = n.y
        if left < 0.001 then break end
    end
    if walking and left > 0.02 then return 0, 0 end         -- the stick may be taking him away from where he cannot follow
    if at.x == p.x and at.z == p.z then return 0, 0 end
    AgentSetWorldPos(player, at)
    if not walking then AgentSetWalkAnimatorPrevPos(player, at) end       -- the player's own legs do the walking: keep his still
    return at.x - p.x, at.z - p.z
end

-- The game turns him before he walks: on the spot when he reverses, which takes most of a second, and otherwise in a curve. In first
-- person that is only a delay, as his drawn body follows the view, so face him at once where the stick or the keys send him.
local function faceAtOnce(player, x, y, heading, pitch)
    if x == 0 and y == 0 then
        local n, s, e, w = DirectControl_GetDPadState()
        x, y = (e and 1 or 0) - (w and 1 or 0), (n and 1 or 0) - (s and 1 or 0)
    end
    if x == 0 and y == 0 or DirectControl_IsMovingSpecial() or PathAgentIsPathing(player) then return end
    local fx, fz = math.sin(math.rad(heading)), math.cos(math.rad(heading))
    y = y * math.cos(math.rad(pitch))                       -- as the game has it, relative to the camera
    AgentSetWorldRot(player, Vector(0, math.deg(math.atan2(fx * y - fz * x, fz * y + fx * x)), 0))
end

-- wantDist = 0: first person
local function frame(enabled, dt, turn, stickX, stickY, wantDist, height, side, autoTurn, showBody, windowYaw, windowPitch, stepX, stepZ)
    markFade()
    hideInventoryDimmer()
    local mode = Game_GetMode()
    local player, scene = Game_GetPlayer(), Game_GetScene()
    hideInGrave(player)
    if enabled == 0 or not player or not scene or AgentIsHidden(player) or not PathAgentGetWalkBoxes(player) then release() keepView = false return '' end
    if following and not AgentExists(CAM) then following, walking = false, false showPlayer() end    -- the scene was changed

    if mode == eModeDialog then
        if not following or not isRemark() then release() return '' end
    elseif mode == eModeInventory or mode == eModeExamine or mode == eModeMenu or mode == eModeDialogBox or mode == eModePaused then
        if not following then return '' end                                         -- overlays: leave the view alone
    elseif mode ~= eModeNavigate then
        release() return ''
    end

    if mode == eModeNavigate then
        stuckFor = canPath() and 0 or stuckFor + dt
        if stuckFor > (following and 0.5 or 0) then release() return '' end             -- short interruptions are normal
    end

    local active = activeName(scene)
    if active ~= CAM then
        if mode ~= eModeNavigate or isCutsceneCam(active) then release() return '' end
        if not AgentExists(CAM) then
            AgentCreate(CAM, 'module_camera.prop', AgentGetWorldPos(player), Vector(0, 0, 0), scene, false, false)
        end
        if not following and not keepView then yaw, dist, pos = headingOf(player), wantDist, nil end
        orig.push(CAM)
        following, keepView = true, false
        -- Keys that are already held were bound to the previous camera's heading.
        local n, s, e, w = DirectControl_GetDPadState()
        if n or s or e or w then DirectControl_Stop() DirectControl_SetDPadState(n, s, e, w) end
    end

    local canWalk = mode == eModeNavigate and InputMapperIsActive('Game.imap')
    if canWalk and (stickX ~= 0 or stickY ~= 0) then
        if not walking then Game_OnLeftStick({ x = 0, y = 0 }) walking = true end      -- cancels a click-to-walk path
        DirectControl_SetDPadState(true, false, false, false)
        DirectControl_SetJoystickDirection(Vector(stickX, stickY, 0))
    elseif canWalk then
        stopWalking()
    else
        walking = false                                                             -- the game has stopped him itself
    end

    if mode == eModeNavigate then
        yaw = yaw - turn
        if turn == 0 and (DirectControl_IsMoving() or PathAgentIsPathing(player)) then
            -- Swing round behind him, unless he walks towards the camera.
            local off = wrap(headingOf(player) - yaw)
            if math.abs(off) < 135 then yaw = yaw + math.sin(math.rad(off)) * autoTurn * dt end
        end
        yaw = wrap(yaw)
    end
    if canWalk and wantDist == 0 then faceAtOnce(player, stickX, stickY, yaw + windowYaw, windowPitch) end

    local movedX, movedZ = 0, 0
    if canWalk and wantDist == 0 and dist == 0 and (stepX ~= 0 or stepZ ~= 0) and not PathAgentIsPathing(player) then
        movedX, movedZ = stepAlong(player, stepX, stepZ)
        if pos then pos.x, pos.z = pos.x + movedX, pos.z + movedZ end
    end

    local p = AgentGetWorldPos(player)
    if not pos or VectorDistance(p, pos) > 3 then pos = VectorCopy(p) end
    local k, ky = 1 - math.exp(-dt * (wantDist == 0 and 40 or 15)), 1 - math.exp(-dt * 6)
    pos.x, pos.y, pos.z = pos.x + (p.x - pos.x) * k, pos.y + (p.y - pos.y) * ky, pos.z + (p.z - pos.z) * k
    local fx, fz = math.sin(math.rad(yaw)), math.cos(math.rad(yaw))
    if wantDist == 0 then
        dist = 0
        if showBody == 0 then shrinkPlayer(scene, player, dt) elseif next(shrunk) then showPlayer() end
    else
        if dist == 0 then dist, clickCheck = wantDist, 0 showPlayer() end           -- back from first person
        clickCheck = clickCheck - dt
        if clickCheck <= 0 then
            clickCheck, clickLimit = 0.1, clickableLimit(scene, player, p, fx, fz, side, height, wantDist)
        end
        local free = math.min(freeDistance(player, p, fx, fz, side, wantDist), clickLimit)
        dist = dist + (free - dist) * (1 - math.exp(-dt * (free < dist and 10 or 2)))
    end
    local at = Vector(pos.x - fx * dist - fz * side, pos.y + height, pos.z - fz * dist + fx * side)
    AgentSetWorldPos(CAM, at)
    AgentSetWorldRot(CAM, Vector(-windowPitch, yaw + windowYaw, 0))                  -- the picture's window; the view does not turn
    return string.format('%s %f %f %f %f %d %f %f %d %s', mode == eModeNavigate and 'walk' or 'panel', at.x, at.y, at.z, math.rad(yaw),
                         dist == 0 and 1 or 0, movedX, movedZ, (DirectControl_IsMoving() or movedX * movedX + movedZ * movedZ > (0.3 * dt) ^ 2) and 1 or 0, AgentGetName(player))
end
-- First whether the cursor points at the scene (1), or at buttons, items or answers in front of it (0); then what updateTouch returns.
local noShadows, noTouch = 0, 0
reg[5524822] = function(hands, lx, ly, lz, rx, ry, rz, use, shadows, enabled, dt, ...)
    local view, mode = frame(enabled, dt, ...), Game_GetMode()
    noShadows = noShadows - dt
    if noShadows <= 0 then
        local ok, problem = pcall(updateShadows, shadows, dt)
        if not ok then noShadows = 1 reg.TomiVR_problem = tostring(problem) end     -- e.g. a scene is half loaded
    end
    local touch = 0
    noTouch = noTouch - dt
    if noTouch <= 0 then
        local canTouch = dist == 0 and view:find('^walk') and InputMapperIsActive('Game.imap')
        local ok, result = pcall(updateTouch, canTouch, dt, hands, lx, ly, lz, rx, ry, rz, use)
        if ok then touch = result else noTouch = 1 reg.TomiVR_problem = tostring(result) end
    end
    local front = mode == eModeMenu or mode == eModeDialog or mode == eModeDialogBox or mode == eModeInventory or mode == eModeExamine or mode == eModePaused
    return (front and '0' or '1') .. string.char(48 + touch) .. view
end
)LUA";

namespace script {
bool walkMode, firstPerson, moving, pointsAtScene; int touching, touched; Touch touch; State state; Vec3 eye, stepped; float eyeYaw; char player[64];
static const int kRegistry = -10000, kFrameKey = 5524822;                          // LUA_REGISTRYINDEX, our function's slot
static void** s_state;
static int  (__cdecl* loadString)(void* L, const char* s);
static int  (__cdecl* pcall)(void* L, int args, int results, int errFunc);
static void (__cdecl* setTop)(void* L, int idx);
static const char* (__cdecl* toLString)(void* L, int idx, size_t* len);
static void (__cdecl* pushNumber)(void* L, float n);                               // this Lua is built with float numbers
static void (__cdecl* rawGetI)(void* L, int idx, int n);
static int  (__cdecl* type)(void* L, int idx);

bool Install(uint8_t* run, uint8_t* top, uint8_t* str, uint8_t* num, uint8_t* raw, uint8_t* typ) {
    if (!run || !top || !str || !num || !raw || !typ) { Log("Script interface not found - follow camera unavailable"); return false; }
    loadString = decltype(loadString)(run + 7 + *(int32_t*)(run + 3));
    s_state    = *(void***)(run + 19);
    pcall      = decltype(pcall)(run + 33 + *(int32_t*)(run + 29));
    setTop     = decltype(setTop)(top); toLString = decltype(toLString)(str);
    pushNumber = decltype(pushNumber)(num); rawGetI = decltype(rawGetI)(raw); type = decltype(type)(typ);
    return true;
}

static void LogError(void* L, const char* what) {
    static int n; if (n++ >= 20) return;
    const char* s = toLString(L, -1, nullptr); Log("%s: %s", what, s ? s : "?");
}

void Frame(bool presenting, float dt, float turnDegrees, float stickX, float stickY, float windowYawDegrees, float windowPitchDegrees, Vec3 step) {
    static float retry; walkMode = firstPerson = pointsAtScene = false; touching = touched = 0; state = GAME_CAMERA; stepped = {};
    const Touch t = touch; touch = {};
    void* L = s_state ? *s_state : nullptr; if (!L) return;
    if (retry > 0) { retry -= dt; return; }
    rawGetI(L, kRegistry, kFrameKey);
    if (type(L, -1) != 6) {                              // not a function: the game starts with a fresh Lua state now and then
        setTop(L, -2);
        if (loadString(L, kFollowScript) || pcall(L, 0, 0, 0)) { LogError(L, "Follow camera script"); setTop(L, -2); retry = 1; return; }
        Log("Follow camera script loaded");
        rawGetI(L, kRegistry, kFrameKey);
    }
    const bool first = g_cfg.firstPerson;                // the view never turns by itself then: that makes people sick
    const float args[] = { (float)t.hands, t.at[0].x, t.at[0].y, t.at[0].z, t.at[1].x, t.at[1].y, t.at[1].z, (float)t.use,
                           presenting ? g_cfg.shadows : 0, presenting && (g_cfg.followCamera || first) ? 1.0f : 0.0f, dt, turnDegrees, stickX, stickY,
                           first ? 0 : g_cfg.followDistance, first ? g_cfg.eyeHeight : g_cfg.followHeight, first ? 0 : g_cfg.followShoulder, first ? 0 : g_cfg.followAutoTurn, g_cfg.showBody && body::available ? 1.0f : 0.0f, windowYawDegrees, windowPitchDegrees, step.x, step.z };
    for (float a : args) pushNumber(L, a);
    if (pcall(L, _countof(args), 1, 0)) { LogError(L, "Follow camera"); retry = 1; }   // e.g. a scene is half loaded
    else if (const char* s = toLString(L, -1, nullptr)) {
        int m = 0, f = 0; pointsAtScene = *s == '1'; if (*s) s++; if (*s) { touching = (*s - '0') & 3; touched = (*s++ - '0') >> 2; }
        if (sscanf_s(s, "%*s %f %f %f %f %d %f %f %d %63s", &eye.x, &eye.y, &eye.z, &eyeYaw, &f, &stepped.x, &stepped.z, &m, player, (unsigned)sizeof player) == 9) {
            walkMode = !strncmp(s, "walk", 4); state = walkMode ? WALK : PANEL; firstPerson = f != 0; moving = m != 0;
        }
    }
    setTop(L, -2);
}
}
