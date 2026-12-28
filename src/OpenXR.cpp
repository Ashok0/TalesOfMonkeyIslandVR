// OpenXR session, head tracking, frame submission and controller input.
#include "Common.h"
#include "MinHook.h"
#include <dxgi1_2.h>
#define XR_USE_GRAPHICS_API_D3D11
#define XR_USE_PLATFORM_WIN32
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

namespace xr {
bool active; float walkX, walkY, turn, swing; Mat4 hand[2]; bool handValid[2];
static XrInstance s_inst; static XrSystemId s_sys; static XrSession s_session; static XrSpace s_local, s_viewSpace;
static XrSessionState s_state = XR_SESSION_STATE_UNKNOWN; static bool s_running, s_inFrame, s_render;
static ID3D11Device* s_dev; static ID3D11DeviceContext* s_ctx; static ID3D11Texture2D* s_shared[2];
static XrSwapchain s_chain[2]; static std::vector<XrSwapchainImageD3D11KHR> s_img[2];
static uint32_t s_w, s_h; static XrFrameState s_frame{ XR_TYPE_FRAME_STATE }; static XrView s_views[2];
static Mat4 s_center = Mat4::Identity(); static bool s_needCenter = true, s_switchView;

static bool Ok(XrResult r, const char* what) {
    if (XR_SUCCEEDED(r)) return true;
    char n[XR_MAX_RESULT_STRING_SIZE] = "?"; if (s_inst) xrResultToString(s_inst, r, n);
    Log("%s failed: %s (%d)", what, n, r); return false;
}
static Mat4 ToMat(const XrPosef& p) { return PoseToMatrix(p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w, { p.position.x, p.position.y, p.position.z }); }
static XrPosef ToPose(const Mat4& a) {                   // upright (yaw-only) matrices
    float yaw = atan2f(a.m[2][0], a.m[2][2]);
    return { { 0, sinf(yaw / 2), 0, cosf(yaw / 2) }, { a.m[3][0], a.m[3][1], a.m[3][2] } };
}
void Recenter() { s_needCenter = true; }

// One stick clicked: recentre. Both together: first person on/off. A single click only counts once it is released,
// because two thumbs never press at exactly the same time.
static void StickClicks(bool left, bool right) {
    static bool held, both;
    if (left && right && !both) {
        both = s_switchView = true;
    }
    if (left || right) held = true;
    else { if (held && !both) Recenter(); held = both = false; }
}

// At the start of a frame, so that all of it belongs to one view.
static bool SwitchView() {
    if (!s_switchView) return false;
    s_switchView = false; g_cfg.firstPerson = !g_cfg.firstPerson;
    ConfigSaveFloat("Camera", "FirstPerson", g_cfg.firstPerson); Log("First person %s", g_cfg.firstPerson ? "on" : "off");
    return true;
}

// ---- controllers -----------------------------------------------------------------------
namespace input {
static XrActionSet set; static XrPath handPath[2];
static XrAction aim, grip, click, move, run, inventory, menu, stick, buzz; static XrSpace aimSpace[2], gripSpace[2]; static int active = 1;

static XrPath P(const char* s) { XrPath p = XR_NULL_PATH; xrStringToPath(s_inst, s, &p); return p; }
static void Make(XrAction& a, const char* name, XrActionType t) {
    XrActionCreateInfo i{ XR_TYPE_ACTION_CREATE_INFO }; strcpy_s(i.actionName, name); strcpy_s(i.localizedActionName, name);
    i.actionType = t; i.countSubactionPaths = 2; i.subactionPaths = handPath; Ok(xrCreateAction(set, &i, &a), name);
}
struct B { XrAction a; const char* path; };
static void Suggest(const char* profile, std::vector<B> b) {
    std::vector<XrActionSuggestedBinding> v;
    for (auto& e : b) for (const char* h : { "/user/hand/left", "/user/hand/right" }) {
        const char* p = e.path;                          // "L:" / "R:" restrict a binding to one hand
        if (p[1] == ':') { if ((p[0] == 'L') != (h[11] == 'l')) continue; p += 2; }
        v.push_back({ e.a, P((std::string(h) + p).c_str()) });
    }
    XrInteractionProfileSuggestedBinding s{ XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
    s.interactionProfile = P(profile); s.countSuggestedBindings = (uint32_t)v.size(); s.suggestedBindings = v.data();
    Ok(xrSuggestInteractionProfileBindings(s_inst, &s), profile);
}
static void Init() {
    handPath[0] = P("/user/hand/left"); handPath[1] = P("/user/hand/right");
    XrActionSetCreateInfo si{ XR_TYPE_ACTION_SET_CREATE_INFO }; strcpy_s(si.actionSetName, "tomi"); strcpy_s(si.localizedActionSetName, "Tales of Monkey Island");
    if (!Ok(xrCreateActionSet(s_inst, &si, &set), "xrCreateActionSet")) return;
    Make(aim, "aim", XR_ACTION_TYPE_POSE_INPUT); Make(grip, "grip", XR_ACTION_TYPE_POSE_INPUT); Make(click, "click", XR_ACTION_TYPE_FLOAT_INPUT);
    Make(move, "move", XR_ACTION_TYPE_VECTOR2F_INPUT);    Make(run, "run", XR_ACTION_TYPE_FLOAT_INPUT);
    Make(inventory, "inventory", XR_ACTION_TYPE_BOOLEAN_INPUT); Make(menu, "menu", XR_ACTION_TYPE_BOOLEAN_INPUT);
    Make(stick, "stick_click", XR_ACTION_TYPE_BOOLEAN_INPUT); Make(buzz, "vibration", XR_ACTION_TYPE_VIBRATION_OUTPUT);
    Suggest("/interaction_profiles/oculus/touch_controller", { { aim, "/input/aim/pose" }, { grip, "/input/grip/pose" }, { click, "/input/trigger/value" }, { move, "/input/thumbstick" }, { run, "/input/squeeze/value" },
        { inventory, "R:/input/a/click" }, { inventory, "L:/input/x/click" }, { menu, "R:/input/b/click" }, { menu, "L:/input/y/click" }, { stick, "/input/thumbstick/click" }, { buzz, "/output/haptic" } });
    Suggest("/interaction_profiles/valve/index_controller", { { aim, "/input/aim/pose" }, { grip, "/input/grip/pose" }, { click, "/input/trigger/value" }, { move, "/input/thumbstick" }, { run, "/input/squeeze/value" },
        { inventory, "/input/a/click" }, { menu, "/input/b/click" }, { stick, "/input/thumbstick/click" }, { buzz, "/output/haptic" } });
    Suggest("/interaction_profiles/microsoft/motion_controller", { { aim, "/input/aim/pose" }, { grip, "/input/grip/pose" }, { click, "/input/trigger/value" }, { move, "/input/thumbstick" }, { run, "/input/squeeze/click" },
        { inventory, "/input/trackpad/click" }, { menu, "/input/menu/click" }, { stick, "/input/thumbstick/click" }, { buzz, "/output/haptic" } });
    Suggest("/interaction_profiles/khr/simple_controller", { { aim, "/input/aim/pose" }, { grip, "/input/grip/pose" }, { click, "/input/select/click" }, { menu, "/input/menu/click" }, { buzz, "/output/haptic" } });
    XrSessionActionSetsAttachInfo ai{ XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO }; ai.countActionSets = 1; ai.actionSets = &set;
    Ok(xrAttachSessionActionSets(s_session, &ai), "xrAttachSessionActionSets");
    for (int h = 0; h < 2; h++) {
        XrActionSpaceCreateInfo ci{ XR_TYPE_ACTION_SPACE_CREATE_INFO }; ci.action = aim; ci.subactionPath = handPath[h]; ci.poseInActionSpace.orientation.w = 1;
        Ok(xrCreateActionSpace(s_session, &ci, &aimSpace[h]), "xrCreateActionSpace");
        ci.action = grip; Ok(xrCreateActionSpace(s_session, &ci, &gripSpace[h]), "xrCreateActionSpace");
    }
}
static float F(XrAction a, int h) { XrActionStateGetInfo g{ XR_TYPE_ACTION_STATE_GET_INFO, nullptr, a, handPath[h] }; XrActionStateFloat s{ XR_TYPE_ACTION_STATE_FLOAT }; return XR_SUCCEEDED(xrGetActionStateFloat(s_session, &g, &s)) && s.isActive ? s.currentState : 0; }
static bool Bo(XrAction a, int h) { XrActionStateGetInfo g{ XR_TYPE_ACTION_STATE_GET_INFO, nullptr, a, handPath[h] }; XrActionStateBoolean s{ XR_TYPE_ACTION_STATE_BOOLEAN }; return XR_SUCCEEDED(xrGetActionStateBoolean(s_session, &g, &s)) && s.isActive && s.currentState; }
static void Vibrate(int h, float strength, int ms) {
    if (!buzz || g_cfg.vibration <= 0) return;
    XrHapticActionInfo i{ XR_TYPE_HAPTIC_ACTION_INFO, nullptr, buzz, handPath[h] }; XrHapticVibration v{ XR_TYPE_HAPTIC_VIBRATION };
    v.amplitude = std::min(strength * g_cfg.vibration, 1.0f); v.duration = ms * 1000000LL; v.frequency = XR_FREQUENCY_UNSPECIFIED;
    xrApplyHapticFeedback(s_session, &i, (XrHapticBaseHeader*)&v);
}
static bool Bo(XrAction a) { return Bo(a, 0) || Bo(a, 1); }
static void ReleaseAll() { walkX = walkY = turn = 0; for (int k : std::initializer_list<int>{ VK_LBUTTON, 'W', 'A', 'S', 'D', VK_SHIFT, g_cfg.keyInventory, g_cfg.keyMenu }) focus::Press(k, false); }

static bool Locate(XrSpace space, Mat4& pose) {           // in recentred tracking space
    XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION };
    const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    if (XR_FAILED(xrLocateSpace(space, s_local, s_frame.predictedDisplayTime, &loc)) || (loc.locationFlags & need) != need) return false;
    pose = ToMat(loc.pose) * InverseRigid(s_center); return true;
}

// Steadies the pointer: heavily while the hand is nearly still, hardly at all while it moves fast ("1 euro" filter).
struct Smooth {
    Vec3 value{}, last{}, speed{};
    void Step(Vec3 v, float dt, float degrees) {         // degrees: what one unit moves the pointer
        auto weight = [&](float hz) { return dt / (dt + 1 / (6.2832f * hz)); };
        speed = speed + ((v - last) * (1 / dt) - speed) * weight(1); last = v;
        const float s = g_cfg.cursorSmoothing, moving = sqrtf(Dot(speed, speed)) * degrees;
        value = value + (v - value) * weight((1.2f + 0.7f * moving) / s);
    }
};
static Smooth at, dir; static Mat4 center;               // center: the one that they are relative to
static void Steady(Mat4& pointer) {
    static XrTime then; static int hand = -1;
    const float dt = (s_frame.predictedDisplayTime - then) * 1e-9f; then = s_frame.predictedDisplayTime;
    if (g_cfg.cursorSmoothing <= 0) { hand = -1; return; }
    if (hand != active || dt <= 0 || dt > 0.2f || memcmp(&center, &s_center, sizeof center)) {      // start afresh
        at = {}; dir = {}; at.value = at.last = pointer.Row(3); dir.value = dir.last = pointer.Row(2); hand = active; center = s_center; return;
    }
    at.Step(pointer.Row(3), dt, 57.3f / g_cfg.uiDistance); dir.Step(pointer.Row(2), dt, 57.3f);
    pointer.SetRow(3, at.value); pointer.SetRow(2, Normalize(dir.value));
}

// The pointer moves the window first and then the cursor in it.
static bool Update(const Mat4& head) {                   // returns whether there is a pointer
    handValid[0] = handValid[1] = false; focus::Update();
    if (!set || !g_cfg.controllers) return false;
    XrActiveActionSet as{ set, XR_NULL_PATH }; XrActionsSyncInfo si{ XR_TYPE_ACTIONS_SYNC_INFO }; si.countActiveActionSets = 1; si.activeActionSets = &as;
    if (xrSyncActions(s_session, &si) != XR_SUCCESS) { ReleaseAll(); return false; }
    static bool pulled[2], uses[2]; bool clicking = false;
    for (int h = 0; h < 2; h++) {
        const bool was = pulled[h]; pulled[h] = F(click, h) > 0.6f;
        if (script::touched >> h & 1) Vibrate(h, 0.35f, 30);           // his hand has just met something
        // While a hand touches something the cursor is hidden: its trigger uses that, and the other one does nothing.
        if (pulled[h] && !was && (uses[h] = script::touching != 0) && script::touching >> h & 1) { script::touch.use = h + 1; Vibrate(h, 0.8f, 70); }
        if (pulled[h] && !uses[h]) { active = h; clicking = true; }    // last hand to pull the trigger points
    }
    for (int h = 0; h < 2; h++) handValid[h] = Locate(gripSpace[h], hand[h]);
    Mat4 pointer;
    const bool pointing = Locate(aimSpace[active], pointer);
    if (pointing) {
        Steady(pointer);
        engine::AimWindow(&pointer, head);
        // Intersect the controller ray with the UI plane and put the mouse cursor there.
        Mat4 ray = pointer * InverseRigid(engine::uiFrame);
        Vec3 o = ray.Row(3), d = ray.Row(2) * -1.0f;
        float t = d.z < -1e-3f ? (-g_cfg.uiDistance - o.z) / d.z : -1;
        if (t > 0) {
            Vec3 p = o + d * t;
            float u = std::clamp(p.x / engine::uiHalfW * 0.5f + 0.5f, 0.0f, 1.0f), v = std::clamp(0.5f - p.y / engine::uiHalfH * 0.5f, 0.0f, 1.0f);
            focus::MoveCursor(u, v);
        }
    }
    focus::Press(VK_LBUTTON, clicking);
    float x = 0, y = 0, sx[2]{}, sy[2]{};
    for (int h = 0; h < 2; h++) { XrActionStateGetInfo g{ XR_TYPE_ACTION_STATE_GET_INFO, nullptr, move, handPath[h] }; XrActionStateVector2f s{ XR_TYPE_ACTION_STATE_VECTOR2F }; if (XR_SUCCEEDED(xrGetActionStateVector2f(s_session, &g, &s)) && s.isActive) { sx[h] = s.currentState.x; sy[h] = s.currentState.y; } }
    // Walking around: left stick steers Guybrush in any direction, right stick turns the view.
    // Everywhere else both sticks are the arrow keys of the game.
    const bool walk = script::walkMode;
    walkX = walk ? sx[0] : 0; walkY = walk ? sy[0] : 0; turn = walk ? sx[1] : 0;
    if (!walk) { x = sx[0] + sx[1]; y = sy[0] + sy[1]; }
    focus::Press('D', x > 0.5f); focus::Press('A', x < -0.5f); focus::Press('W', y > 0.5f); focus::Press('S', y < -0.5f);
    focus::Press(VK_SHIFT, std::max(F(run, 0), F(run, 1)) > 0.6f);
    focus::Press(g_cfg.keyInventory, Bo(inventory)); focus::Press(g_cfg.keyMenu, Bo(menu));
    StickClicks(Bo(stick, 0), Bo(stick, 1));
    return pointing;
}
}

// ---- end -------------------------------------------------------------------------------
// The runtime must be closed while its threads still live. Once the process is being torn down they are gone, and the
// runtime crashes on its own open session. So do it first thing when the game exits.
static DWORD s_thread;
static void Shutdown() {
    active = s_running = s_inFrame = false;
    XrSession session = s_session; XrInstance inst = s_inst; s_session = XR_NULL_HANDLE;
    if (session) Ok(xrDestroySession(session), "xrDestroySession");      // with its swapchains, spaces and actions
    for (auto& t : s_shared) if (t) { t->Release(); t = nullptr; }
    if (s_ctx) { s_ctx->ClearState(); s_ctx->Flush(); s_ctx->Release(); s_ctx = nullptr; }
    if (s_dev) { s_dev->Release(); s_dev = nullptr; }
    if (inst) { s_inst = XR_NULL_HANDLE; XrResult r = xrDestroyInstance(inst); Log("OpenXR closed (%d)", r); }
}
static VOID(WINAPI* oExitProcess)(UINT);
static VOID WINAPI hkExitProcess(UINT code) {
    if (GetCurrentThreadId() == s_thread) Shutdown();                    // another thread could interrupt a call into the runtime
    oExitProcess(code);
}
static void CloseOnExit() {
    s_thread = GetCurrentThreadId();
    void* at = (void*)GetProcAddress(GetModuleHandleA("kernel32.dll"), "ExitProcess");
    if (MH_CreateHook(at, (void*)&hkExitProcess, (void**)&oExitProcess) != MH_OK || MH_EnableHook(at) != MH_OK) Log("Exit hook failed");
}

// ---- setup -----------------------------------------------------------------------------
bool Init() {
    if (g_cfg.simulate) { s_w = (uint32_t)(g_cfg.simWidth * g_cfg.resolutionScale); s_h = (uint32_t)(g_cfg.simHeight * g_cfg.resolutionScale); Log("Simulated headset %ux%u", s_w, s_h); return true; }
    // openxr_loader is delay-loaded so that a missing file never stops the game from starting.
    if (!LoadLibraryA((g_dir + "openxr_loader.dll").c_str())) { Log("openxr_loader.dll is missing next to d3d9.dll"); return false; }
    XrInstanceCreateInfo ci{ XR_TYPE_INSTANCE_CREATE_INFO };
    strcpy_s(ci.applicationInfo.applicationName, "Tales of Monkey Island VR"); strcpy_s(ci.applicationInfo.engineName, "TomiVR");
    ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    const char* ext = XR_KHR_D3D11_ENABLE_EXTENSION_NAME; ci.enabledExtensionCount = 1; ci.enabledExtensionNames = &ext;
    if (!Ok(xrCreateInstance(&ci, &s_inst), "xrCreateInstance")) return false;
    CloseOnExit();
    XrInstanceProperties ip{ XR_TYPE_INSTANCE_PROPERTIES }; xrGetInstanceProperties(s_inst, &ip); Log("OpenXR runtime: %s", ip.runtimeName);
    XrSystemGetInfo gi{ XR_TYPE_SYSTEM_GET_INFO }; gi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (!Ok(xrGetSystem(s_inst, &gi, &s_sys), "xrGetSystem (is the headset connected?)")) return false;
    XrViewConfigurationView v[2]{ { XR_TYPE_VIEW_CONFIGURATION_VIEW }, { XR_TYPE_VIEW_CONFIGURATION_VIEW } }; uint32_t n = 0;
    if (!Ok(xrEnumerateViewConfigurationViews(s_inst, s_sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n, v), "xrEnumerateViewConfigurationViews")) return false;
    s_w = std::min((uint32_t)(v[0].recommendedImageRectWidth * g_cfg.resolutionScale), v[0].maxImageRectWidth) & ~1u;
    s_h = std::min((uint32_t)(v[0].recommendedImageRectHeight * g_cfg.resolutionScale), v[0].maxImageRectHeight) & ~1u;
    Log("Eye size %ux%u", s_w, s_h);
    return true;
}
void EyeSize(uint32_t& w, uint32_t& h) { w = s_w; h = s_h; }

bool AttachDevice() {
    if (g_cfg.simulate) return true;
    PFN_xrGetD3D11GraphicsRequirementsKHR getReq = nullptr; XrGraphicsRequirementsD3D11KHR req{ XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR };
    xrGetInstanceProcAddr(s_inst, "xrGetD3D11GraphicsRequirementsKHR", (PFN_xrVoidFunction*)&getReq);
    if (!getReq || !Ok(getReq(s_inst, s_sys, &req), "xrGetD3D11GraphicsRequirementsKHR")) return false;
    IDXGIFactory1* fac = nullptr; IDXGIAdapter1* ad = nullptr; bool found = false;
    CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&fac);
    for (UINT i = 0; fac && fac->EnumAdapters1(i, &ad) == S_OK; i++) { DXGI_ADAPTER_DESC1 d; ad->GetDesc1(&d); if (!memcmp(&d.AdapterLuid, &req.adapterLuid, sizeof(LUID))) { Log("GPU: %ls", d.Description); found = true; break; } ad->Release(); ad = nullptr; }
    D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    HRESULT h = found ? D3D11CreateDevice(ad, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, want, 2, D3D11_SDK_VERSION, &s_dev, nullptr, &s_ctx) : E_FAIL;
    if (ad) ad->Release(); if (fac) fac->Release();
    if (FAILED(h)) { Log("D3D11 device failed: %08lX", h); return false; }
    for (int i = 0; i < 2; i++) if (FAILED(h = s_dev->OpenSharedResource(d3d::SharedEyeHandle(i), __uuidof(ID3D11Texture2D), (void**)&s_shared[i]))) { Log("OpenSharedResource failed: %08lX (is the game on a different GPU than the headset?)", h); return false; }

    XrGraphicsBindingD3D11KHR gb{ XR_TYPE_GRAPHICS_BINDING_D3D11_KHR }; gb.device = s_dev;
    XrSessionCreateInfo sc{ XR_TYPE_SESSION_CREATE_INFO, &gb }; sc.systemId = s_sys;
    if (!Ok(xrCreateSession(s_inst, &sc, &s_session), "xrCreateSession")) return false;
    XrReferenceSpaceCreateInfo rs{ XR_TYPE_REFERENCE_SPACE_CREATE_INFO }; rs.poseInReferenceSpace.orientation.w = 1;
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL; if (!Ok(xrCreateReferenceSpace(s_session, &rs, &s_local), "LOCAL space")) return false;
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;  if (!Ok(xrCreateReferenceSpace(s_session, &rs, &s_viewSpace), "VIEW space")) return false;

    uint32_t n = 0; xrEnumerateSwapchainFormats(s_session, 0, &n, nullptr); std::vector<int64_t> f(n); xrEnumerateSwapchainFormats(s_session, n, &n, f.data());
    // The game writes gamma-encoded colour; the sRGB view tells the compositor so. Same typeless family = plain copy.
    if (std::find(f.begin(), f.end(), (int64_t)DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) == f.end()) { Log("Runtime lacks BGRA8 sRGB swapchains"); return false; }
    for (int i = 0; i < 2; i++) {
        XrSwapchainCreateInfo c{ XR_TYPE_SWAPCHAIN_CREATE_INFO }; c.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        c.format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB; c.sampleCount = 1; c.width = s_w; c.height = s_h; c.faceCount = c.arraySize = c.mipCount = 1;
        if (!Ok(xrCreateSwapchain(s_session, &c, &s_chain[i]), "xrCreateSwapchain")) return false;
        xrEnumerateSwapchainImages(s_chain[i], 0, &n, nullptr); s_img[i].assign(n, { XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR });
        if (!Ok(xrEnumerateSwapchainImages(s_chain[i], n, &n, (XrSwapchainImageBaseHeader*)s_img[i].data()), "xrEnumerateSwapchainImages")) return false;
    }
    if (g_cfg.controllers) input::Init();
    Log("OpenXR session ready"); return true;
}

// ---- frames ----------------------------------------------------------------------------
static void PollEvents() {
    XrEventDataBuffer e{ XR_TYPE_EVENT_DATA_BUFFER };
    while (xrPollEvent(s_inst, &e) == XR_SUCCESS) {
        if (e.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            s_state = ((XrEventDataSessionStateChanged&)e).state; Log("Session state %d", s_state);
            if (s_state == XR_SESSION_STATE_READY) { XrSessionBeginInfo b{ XR_TYPE_SESSION_BEGIN_INFO }; b.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO; s_running = Ok(xrBeginSession(s_session, &b), "xrBeginSession"); }
            else if (s_state == XR_SESSION_STATE_STOPPING) { s_running = false; xrEndSession(s_session); }
            else if (s_state == XR_SESSION_STATE_EXITING || s_state == XR_SESSION_STATE_LOSS_PENDING) s_running = false;
        } else if (e.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) s_needCenter = true;
        e = { XR_TYPE_EVENT_DATA_BUFFER };
    }
}
static bool WaitAndBegin() {
    PollEvents(); if (!s_running) return false;
    s_frame = { XR_TYPE_FRAME_STATE };
    if (!Ok(xrWaitFrame(s_session, nullptr, &s_frame), "xrWaitFrame")) return false;
    if (!Ok(xrBeginFrame(s_session, nullptr), "xrBeginFrame")) return false;
    s_inFrame = true; s_render = s_frame.shouldRender; return true;
}
static void End(const XrCompositionLayerBaseHeader* layer) {
    XrFrameEndInfo e{ XR_TYPE_FRAME_END_INFO }; e.displayTime = s_frame.predictedDisplayTime; e.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    e.layerCount = layer ? 1 : 0; e.layers = &layer; Ok(xrEndFrame(s_session, &e), "xrEndFrame"); s_inFrame = false;
}
static bool CopyEye(int i, int src) {
    uint32_t idx; XrSwapchainImageWaitInfo w{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO }; w.timeout = XR_INFINITE_DURATION;
    if (!Ok(xrAcquireSwapchainImage(s_chain[i], nullptr, &idx), "xrAcquireSwapchainImage")) return false;
    if (!Ok(xrWaitSwapchainImage(s_chain[i], &w), "xrWaitSwapchainImage")) return false;
    s_ctx->CopySubresourceRegion(s_img[i][idx].texture, 0, 0, 0, 0, s_shared[src], 0, nullptr);
    return Ok(xrReleaseSwapchainImage(s_chain[i], nullptr), "xrReleaseSwapchainImage");
}

void MoveCenter(Vec3 by, EyeView eyes[2]) {
    const bool same = !memcmp(&input::center, &s_center, sizeof s_center);
    s_center.SetRow(3, TransformPoint(by, s_center));
    for (int i = 0; i < 2; i++) { eyes[i].pose.SetRow(3, eyes[i].pose.Row(3) - by); hand[i].SetRow(3, hand[i].Row(3) - by); }
    if (same) { input::center = s_center; input::at.value = input::at.value - by; input::at.last = input::at.last - by; }     // the cursor stays steady
}
bool BeginFrame(EyeView eyes[2]) {
    if (g_cfg.simulate) {
        walkX = g_cfg.simStickX; walkY = g_cfg.simStickY; turn = g_cfg.simTurn; StickClicks(g_cfg.simLeftClick, g_cfg.simRightClick); SwitchView();
        const float r = 3.14159265f / 180, y = g_cfg.simYaw * r, p = g_cfg.simPitch * r;
        Mat4 head = PoseToMatrix(sinf(p / 2), 0, 0, cosf(p / 2), { 0, 0, 0 }) * PoseToMatrix(0, sinf(y / 2), 0, cosf(y / 2), { g_cfg.simX, g_cfg.simY, g_cfg.simZ });
        for (int i = 0; i < 2; i++) {
            const float* v = g_cfg.simHand[i]; auto axis = [&](float d, int k) { float s = sinf(d * r / 2); return PoseToMatrix(k == 0 ? s : 0, k == 1 ? s : 0, k == 2 ? s : 0, cosf(d * r / 2), { 0, 0, 0 }); };
            handValid[i] = g_cfg.simHandValid[i]; hand[i] = axis(v[5], 2) * axis(v[4], 0) * axis(v[3], 1); hand[i].SetRow(3, { v[0], v[1], v[2] });
            Mat4 off = Mat4::Identity(); off.m[3][0] = (i ? 0.5f : -0.5f) * g_cfg.simIpd;
            eyes[i].pose = off * head; eyes[i].fov = i ? Fov{ -40 * r, 52 * r, 45 * r, -52 * r } : Fov{ -52 * r, 40 * r, 45 * r, -52 * r };
        }
        engine::AimWindow(handValid[1] ? &hand[1] : nullptr, head);
        return true;
    }
    if (!WaitAndBegin()) return false;
    XrViewLocateInfo li{ XR_TYPE_VIEW_LOCATE_INFO }; li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO; li.displayTime = s_frame.predictedDisplayTime; li.space = s_local;
    XrViewState vs{ XR_TYPE_VIEW_STATE }; uint32_t n = 0; s_views[0] = s_views[1] = { XR_TYPE_VIEW };
    bool ok = Ok(xrLocateViews(s_session, &li, &vs, 2, &n, s_views), "xrLocateViews") && (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT);
    if (!ok) { End(nullptr); return false; }
    // Between first and third person: start from where the player stands now, still looking the same way.
    const bool switched = SwitchView(); if (switched) s_needCenter = true;
    if (vs.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) {
        static Vec3 last; Mat4 a = ToMat(s_views[0].pose); a.SetRow(3, (a.Row(3) + ToMat(s_views[1].pose).Row(3)) * 0.5f);
        // Nobody moves this far in a frame: the headset was put on again or its own recentring was used. That is not walking.
        Vec3 jump = a.Row(3) - last; jump.y = 0; last = a.Row(3);
        if (g_cfg.roomscale && script::firstPerson && Dot(jump, jump) > 0.3f * 0.3f) s_center.SetRow(3, s_center.Row(3) + jump);
        if (s_needCenter) {
            const Mat4 center = YawOnly(a), turned = center * InverseRigid(s_center);
            if (switched && script::walkMode) swing = atan2f(turned.m[2][0], turned.m[2][2]) * -57.29578f;
            s_center = center; s_needCenter = false; Log("Recentred");
        }
    }
    Mat4 inv = InverseRigid(s_center);
    for (int i = 0; i < 2; i++) { auto& f = s_views[i].fov; eyes[i].pose = ToMat(s_views[i].pose) * inv; eyes[i].fov = { f.angleLeft, f.angleRight, f.angleUp, f.angleDown }; }
    if (!input::Update(eyes[0].pose)) engine::AimWindow(nullptr, eyes[0].pose);
    return true;
}
void EndFrame(bool have) {
    if (g_cfg.simulate || !s_inFrame) return;
    if (!have || !s_render) { End(nullptr); return; }
    d3d::FinishGpuWork();
    bool ok = CopyEye(0, 0) && CopyEye(1, 1);
    XrCompositionLayerProjectionView pv[2]{};
    for (int i = 0; i < 2; i++) { pv[i].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW; pv[i].pose = s_views[i].pose; pv[i].fov = s_views[i].fov; pv[i].subImage.swapchain = s_chain[i]; pv[i].subImage.imageRect.extent = { (int)s_w, (int)s_h }; }
    XrCompositionLayerProjection l{ XR_TYPE_COMPOSITION_LAYER_PROJECTION }; l.space = s_local; l.viewCount = 2; l.views = pv;
    End(ok ? (XrCompositionLayerBaseHeader*)&l : nullptr);
}
void SubmitFlat() {
    if (g_cfg.simulate || s_inFrame || !WaitAndBegin()) return;
    if (!s_render) { End(nullptr); return; }
    d3d::FinishGpuWork();
    bool ok = CopyEye(0, 0);
    RECT rc{ 0, 0, 16, 9 }; GetClientRect(d3d::window, &rc); float aspect = rc.bottom ? (float)rc.right / rc.bottom : 1.78f;
    Mat4 fwd = Mat4::Identity(); fwd.m[3][2] = -2.5f;
    XrCompositionLayerQuad q{ XR_TYPE_COMPOSITION_LAYER_QUAD }; q.space = s_local; q.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    q.pose = ToPose(fwd * s_center); q.size = { 3.0f, 3.0f / aspect }; q.subImage.swapchain = s_chain[0]; q.subImage.imageRect.extent = { (int)s_w, (int)s_h };
    if (s_needCenter) { q.space = s_viewSpace; q.pose = ToPose(fwd); }
    End(ok ? (XrCompositionLayerBaseHeader*)&q : nullptr);
}
}
