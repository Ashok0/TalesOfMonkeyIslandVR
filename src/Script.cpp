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
local buried, leavingGrave = false, false        -- see hideInGrave
-- Saved games must not know about our camera or a hidden Guybrush, so that they also load without the mod.
SaveGame = function(...)
    if buried then buried = false AgentHide(Game_GetPlayer(), false) end
    keepView = following
    release()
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

-- wantDist = 0: first person
local function frame(enabled, dt, turn, stickX, stickY, headYaw, wantDist, height, side, autoTurn, showBody, windowYaw, windowPitch)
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
            local off = wrap(headingOf(player) - yaw - (walking and headYaw or 0))
            if math.abs(off) < 135 then yaw = yaw + math.sin(math.rad(off)) * autoTurn * dt end
        end
        yaw = wrap(yaw)
    end

    local p = AgentGetWorldPos(player)
    if not pos or VectorDistance(p, pos) > 3 then pos = VectorCopy(p) end
    local k, ky = 1 - math.exp(-dt * 15), 1 - math.exp(-dt * 6)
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
    return string.format('%s %f %f %f %f %d %d %s', mode == eModeNavigate and 'walk' or 'panel', at.x, at.y, at.z, math.rad(yaw),
                         dist == 0 and 1 or 0, DirectControl_IsMoving() and 1 or 0, AgentGetName(player))
end
-- First whether the cursor points at the scene (1), or at buttons, items or answers in front of it (0).
reg[5524822] = function(...)
    local view, mode = frame(...), Game_GetMode()
    local front = mode == eModeMenu or mode == eModeDialog or mode == eModeDialogBox or mode == eModeInventory or mode == eModeExamine or mode == eModePaused
    return (front and '0' or '1') .. view
end
)LUA";

namespace script {
bool walkMode, firstPerson, moving, pointsAtScene; State state; Vec3 eye; float eyeYaw; char player[64];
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

void Frame(bool presenting, float dt, float turnDegrees, float stickX, float stickY, float headYawDegrees, float windowYawDegrees, float windowPitchDegrees) {
    static float retry; walkMode = firstPerson = pointsAtScene = false; state = GAME_CAMERA;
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
    const float args[] = { presenting && (g_cfg.followCamera || first) ? 1.0f : 0.0f, dt, turnDegrees, stickX, stickY, headYawDegrees,
                           first ? 0 : g_cfg.followDistance, first ? g_cfg.eyeHeight : g_cfg.followHeight, first ? 0 : g_cfg.followShoulder, first ? 0 : g_cfg.followAutoTurn, g_cfg.showBody && body::available ? 1.0f : 0.0f, windowYawDegrees, windowPitchDegrees };
    for (float a : args) pushNumber(L, a);
    if (pcall(L, _countof(args), 1, 0)) { LogError(L, "Follow camera"); retry = 1; }   // e.g. a scene is half loaded
    else if (const char* s = toLString(L, -1, nullptr)) {
        int m = 0, f = 0; pointsAtScene = *s == '1'; if (*s) s++;
        if (sscanf_s(s, "%*s %f %f %f %f %d %d %63s", &eye.x, &eye.y, &eye.z, &eyeYaw, &f, &m, player, (unsigned)sizeof player) == 7) {
            walkMode = !strncmp(s, "walk", 4); state = walkMode ? WALK : PANEL; firstPerson = f != 0; moving = m != 0;
        }
    }
    setTop(L, -2);
}
}
