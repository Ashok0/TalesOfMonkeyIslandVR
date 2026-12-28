// TomiVR - native stereo VR mod for Tales of Monkey Island
#pragma once
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <d3d11.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <string>
#include <vector>

// ---- logging -------------------------------------------------------------
void LogInit(HMODULE self);
void Log(const char* fmt, ...);
extern std::string g_dir;            // folder that contains the DLL (with trailing backslash)

// ---- configuration (TomiVR.ini) -------------------------------------------
struct Config {
    bool  enabled        = true;
    float worldScale     = 1.0f;     // game units per real metre
    float uiDistance     = 3.0f;     // metres from the viewer to the UI/cursor plane
    float uiScale        = 1.0f;
    bool  levelHorizon   = true;     // ignore the game camera's pitch/roll for the world
    float maxLookAngle   = 35.0f;    // steeper shots tilt the world by the excess
    bool  depthOfField   = false;
    float resolutionScale = 1.0f;    // multiplies the runtime's recommended eye size
    float nearClip       = 0.05f;    // metres
    float shadows        = 0.6f;     // darkness of the characters' shadows, 0 = the game's round spots
    // Over-the-shoulder camera while walking around
    bool  followCamera   = true;
    float followDistance = 2.0f, followHeight = 1.6f, followShoulder = 0.45f;   // game units (about metres)
    bool  firstPerson    = false;    // through his eyes instead of over his shoulder
    float eyeHeight      = 1.55f;    // game units above the ground
    bool  roomscale      = true;     // first person: he walks along when the player walks around the room
    bool  showBody       = true;     // his body and arms in first person
    float followAutoTurn = 45.0f;    // degrees/s with which the view swings round behind Guybrush
    float turnSpeed      = 120.0f;   // degrees/s, right stick or Q/E
    float snapTurn       = 0;        // degrees per flick, 0 = smooth
    bool  controllers    = true;
    float cursorSmoothing = 1.0f;    // 0 = none
    float vibration      = 1.0f;     // of the controllers, 0 = none
    int   keyInventory   = 'I';
    int   keyMenu        = VK_ESCAPE;
    // Simulated headset, for development without hardware
    bool  simulate       = false;
    int   simWidth = 1440, simHeight = 1440;
    float simX = 0, simY = 0, simZ = 0, simYaw = 0, simPitch = 0, simIpd = 0.064f;
    float simStickX = 0, simStickY = 0, simTurn = 0;
    bool  simLeftClick = false, simRightClick = false;
    float simHand[2][6]{}; bool simHandValid[2]{};   // x, y, z, yaw, pitch, roll
};
extern Config g_cfg;
void ConfigLoad();
void ConfigSaveFloat(const char* section, const char* key, float v);

// ---- maths: row-major storage, row vectors (p' = p * M), right handed -------
struct Vec3 { float x, y, z; };
inline Vec3  operator+(Vec3 a, Vec3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline Vec3  operator-(Vec3 a, Vec3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline Vec3  operator*(Vec3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
inline float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3  Cross(Vec3 a, Vec3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
inline Vec3  Normalize(Vec3 v) { float l = sqrtf(Dot(v, v)); return l > 1e-9f ? v * (1.0f / l) : v; }

struct Mat4 {
    float m[4][4];
    static Mat4 Identity() { Mat4 r{}; r.m[0][0] = r.m[1][1] = r.m[2][2] = r.m[3][3] = 1; return r; }
    Vec3 Row(int i) const { return { m[i][0], m[i][1], m[i][2] }; }
    void SetRow(int i, Vec3 v) { m[i][0] = v.x; m[i][1] = v.y; m[i][2] = v.z; }
};
Mat4 operator*(const Mat4& a, const Mat4& b);
Mat4 InverseRigid(const Mat4& a);                       // rotation + translation only
Vec3 TransformPoint(Vec3 p, const Mat4& m);
Vec3 TransformDir(Vec3 d, const Mat4& m);
Mat4 PoseToMatrix(float qx, float qy, float qz, float qw, Vec3 p);
Mat4 YawOnly(const Mat4& pose);                         // same position, upright, same heading
struct Fov { float l, r, u, d; };                       // radians, OpenXR signs
Mat4 ProjectionRH(const Fov& f, float zn, float zf);    // D3D clip space (z 0..1)

// ---- modules ---------------------------------------------------------------
struct EyeView { Mat4 pose; Fov fov; };                 // pose: eye -> tracking space, metres

namespace d3d {                                         // D3D9.cpp
    IDirect3D9* CreateD3D9(UINT sdk);
    extern IDirect3DDevice9Ex* device;
    extern HWND window; SIZE ClientSize();
    extern bool capturedThisPass;                       // set when Present was intercepted
    extern int  captureEye;                             // 0/1 while the engine renders an eye, else -1
    HANDLE SharedEyeHandle(int eye);
    void   FinishGpuWork();
    bool   DrawingShadows();                            // the engine is drawing what a light sees
    void   UpdateMirror(bool cropToWindow);
    void   DumpEyes();
    // Blacks out everything around a rectangle in the z = -distance plane of the given space, in later captures.
    void   MaskAround(const Mat4& toClip, float halfW, float halfH, float distance);
    void   MaskOff();
    // Which of these points (pixels and depth in the second eye) does the scene hide? Tested once it is drawn, before the
    // depth is cleared for the scenes on top of it, whose number is given.
    enum { PROBES = 128 };
    void   ProbeDepth(const Vec3* points, int scenesOnTop);
    bool   ProbeRead(bool* hidden);                     // after the frame; false: no answer
    extern uint32_t eyeW, eyeH;
}
namespace focus {                                       // Focus.cpp
    void Install(); void Update();                      // Update once a frame while the controllers are read
    void Press(int key, bool down); void MoveCursor(float u, float v); bool CursorOffset(float& x, float& y); void Cursor(float& x, float& y); bool Ignore(UINT message, LPARAM l);
}
namespace engine {                                      // Engine.cpp
    RECT Picture();                                     // the part of the window that the game draws in
    bool Install();
    void SetResolution(uint32_t w, uint32_t h);
    extern Mat4  uiFrame;                               // UI plane -> recentred tracking space (metres)
    extern float uiHalfW, uiHalfH;                      // metres
    // The UI plane is a window that only covers the game camera's narrow view. While walking around it turns along when
    // the pointer (or without one the head) leaves it. Once per frame, before the cursor is placed.
    void AimWindow(const Mat4* pointer, const Mat4& head);
}
namespace body {                                        // Body.cpp
    struct View { Mat4 rig, head, hand[2]; bool handValid[2], moving; char player[64]; };   // world space, game units; rig: the unmoved viewer
    bool Install(uint8_t* animate, uint8_t* palette);
    extern bool available;                              // false: hide all of him instead
    void Begin(const View& view, float dt);             // before a frame is drawn in first person
    extern Vec3 fingers[2]; extern bool posed[2];       // where the hands ended up, in the last frame drawn
    void End();                                         // after it: the game gets its own pose back
}
namespace script {                                      // Script.cpp
    bool Install(uint8_t* run, uint8_t* top, uint8_t* str, uint8_t* num, uint8_t* raw, uint8_t* typ);
    // Once per frame, before the cameras are read. Turning right is positive, a window turned left is positive.
    void Frame(bool presenting, float dt, float turnDegrees, float stickX, float stickY, float windowYawDegrees, float windowPitchDegrees, Vec3 step);
    enum State { GAME_CAMERA, WALK, PANEL };            // PANEL: our camera stays, under a menu, the inventory or a remark
    extern State state;
    extern bool firstPerson; extern Vec3 eye; extern float eyeYaw; extern bool moving; extern char player[64];   // our camera's place (game units, radians, without the window's turn) and whose
    extern bool pointsAtScene;                          // the cursor is for things in the scene, not for a menu, the inventory or a choice of answers
    struct Touch { Vec3 at[2]; int hands, use; };       // first person: his fingers (world space), 1 left + 2 right are there, the hand (1, 2) that uses what it touches
    extern Touch touch; extern int touching, touched;   // for the next Frame; 1 left or 2 right touches something that can be used, or has just begun to
    extern Vec3 stepped;                                // how much of the step (world space, level) he could take; the camera has moved along
    extern bool walkMode;                               // the follow camera is on and Guybrush can be steered
}
namespace xr {                                          // OpenXR.cpp
    extern float walkX, walkY, turn;                    // sticks, -1..1, only while script::walkMode
    bool Init();                                        // instance + system; gives the eye size
    bool AttachDevice();                                // session + swapchains, after the D3D9 device exists
    extern bool active;                                 // Init succeeded
    void EyeSize(uint32_t& w, uint32_t& h);
    bool BeginFrame(EyeView eyes[2]);                   // false: not presenting right now
    void EndFrame(bool haveImages);
    void SubmitFlat();                                  // splash/loading screens shown on a floating panel
    void Recenter();
    void MoveCenter(Vec3 by, EyeView eyes[2]);          // in recentred tracking space, during a frame
    extern float swing;                                 // degrees by which the view must turn right to make up for a recentring; the reader resets it
    extern Mat4 hand[2]; extern bool handValid[2];      // grip poses in recentred tracking space, metres
}
