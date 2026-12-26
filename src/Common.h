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
    bool  controllers    = true;
    int   keyInventory   = 'I';
    int   keyMenu        = VK_ESCAPE;
    // Simulated headset, for development without hardware
    bool  simulate       = false;
    int   simWidth = 1440, simHeight = 1440;
    float simX = 0, simY = 0, simZ = 0, simYaw = 0, simPitch = 0, simIpd = 0.064f;
};
extern Config g_cfg;
void ConfigLoad();
void ConfigSaveFloat(const char* key, float v);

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
    extern HWND window;
    extern bool capturedThisPass;                       // set when Present was intercepted
    extern int  captureEye;                             // 0/1 while the engine renders an eye, else -1
    HANDLE SharedEyeHandle(int eye);
    void   FinishGpuWork();
    void   UpdateMirror(bool cropToWindow);
    void   DumpEyes();
    extern uint32_t eyeW, eyeH;
}
namespace engine {                                      // Engine.cpp
    bool Install();
    void SetResolution(uint32_t w, uint32_t h);
    extern Mat4  uiFrame;                               // UI plane -> recentred tracking space (metres)
    extern float uiHalfW, uiHalfH;                      // metres
}
namespace xr {                                          // OpenXR.cpp
    bool Init();                                        // instance + system; gives the eye size
    bool AttachDevice();                                // session + swapchains, after the D3D9 device exists
    extern bool active;                                 // Init succeeded
    void EyeSize(uint32_t& w, uint32_t& h);
    bool BeginFrame(EyeView eyes[2]);                   // false: not presenting right now
    void EndFrame(bool haveImages);
    void SubmitFlat();                                  // splash/loading screens shown on a floating panel
    void Recenter();
}
