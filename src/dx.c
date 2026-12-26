/* DirectX entry points. For now these are headless: enough of DirectDraw,
 * DirectInput and IDirect3D9 for the game to finish its start-up probing and
 * ask for a Direct3D 9 device. Rendering is not connected yet, so
 * CreateDevice reports the request and fails. */
#include "loader.h"
#include <string.h>

#define FN(name) uint64_t name(uint32_t *a)
#define SFN(name) static uint64_t name(uint32_t *a)
#define D3DERR_NOTAVAILABLE 0x8876086au
#define D3DERR_INVALIDCALL  0x8876086cu
#define E_NOINTERFACE 0x80004002u
#define FMT_X8R8G8B8 22
#define FMT_R5G6B5 23

static const struct com_method no_methods[1];

/* ---- version probe objects -------------------------------------------- */
FN(d_DirectDrawCreate) { *(uint32_t *)P(a[1]) = com_new("IDirectDraw", no_methods, 0, 30, 0); return 0; }
SFN(dd_GetAvailableVidMem) { if (a[2]) *(uint32_t *)P(a[2]) = 512u << 20; if (a[3]) *(uint32_t *)P(a[3]) = 512u << 20; return 0; }
static const struct com_method ddraw7_methods[] = { { 23, "GetAvailableVidMem", 4, dd_GetAvailableVidMem } };
FN(d_DirectDrawCreateEx) { *(uint32_t *)P(a[1]) = com_new("IDirectDraw7", ddraw7_methods, 1, 30, 0); return 0; }
FN(d_DirectInputCreateA) { *(uint32_t *)P(a[2]) = com_new("IDirectInputA", no_methods, 0, 12, 0); return 0; }
/* IDirectInput8 / IDirectInputDevice8: the system mouse, fed from SDL. Keyboard input reaches the game as window messages. */
SFN(di_Ok) { return 0; }
SFN(did_GetCapabilities) { uint32_t *c = P(a[1]); c[1] = 1; c[2] = 0x13; c[3] = 3; c[4] = 8; c[5] = 0; return 0; }
SFN(did_GetDeviceState)
{
    memset(P(a[2]), 0, a[1]);
    if (a[1] == 16 || a[1] == 20) {                         /* DIMOUSESTATE / DIMOUSESTATE2 */
        uint8_t buttons[8];
        user_mouse_state(P(a[2]), buttons);
        memcpy((uint8_t *)P(a[2]) + 12, buttons, a[1] - 12);
    }
    return 0;
}
SFN(did_GetDeviceData) { *(uint32_t *)P(a[3]) = 0; return 0; }
static const struct com_method didev_methods[] = {
    { 3, "GetCapabilities", 2, did_GetCapabilities }, { 4, "EnumObjects", 4, di_Ok }, { 6, "SetProperty", 3, di_Ok },
    { 7, "Acquire", 1, di_Ok }, { 8, "Unacquire", 1, di_Ok }, { 9, "GetDeviceState", 3, did_GetDeviceState },
    { 10, "GetDeviceData", 5, did_GetDeviceData }, { 11, "SetDataFormat", 2, di_Ok }, { 12, "SetEventNotification", 2, di_Ok },
    { 13, "SetCooperativeLevel", 3, di_Ok }, { 25, "Poll", 1, di_Ok },
};
SFN(di_CreateDevice)
{
    uint32_t *g = P(a[1]);
    LOG("IDirectInput8::CreateDevice({%08x-...})", g[0]);
    *(uint32_t *)P(a[2]) = com_new("IDirectInputDevice8A", didev_methods, sizeof didev_methods / sizeof *didev_methods, 30, 0);
    return 0;
}
static const struct com_method dinput8_methods[] = {
    { 3, "CreateDevice", 4, di_CreateDevice }, { 4, "EnumDevices", 5, di_Ok /* no game controllers */ },
};
FN(d_DirectInput8Create) { LOG("DirectInput8Create(version %#x)", a[1]); *(uint32_t *)P(a[3]) = com_new("IDirectInput8A", dinput8_methods, 2, 11, 0); return 0; }
FN(d_Direct3DCreate8) { return 0; }
FN(d_CoInitialize) { return 0; }
/* ---- DirectShow: the intro movies are skipped --------------------------
 * The game plays its logo and title videos through a filter graph. This
 * graph accepts the file and reports "playback complete" as soon as it is
 * run, so the game moves on as if the video had finished. */
static uint32_t notify_hwnd, notify_msg, notify_lparam; static int event_pending;
SFN(ms_Ok) { return 0; }
SFN(mc_Run) { event_pending = 1; if (notify_hwnd) user_post_message(notify_hwnd, notify_msg, 0, notify_lparam); return 0; }
SFN(mc_GetState) { *(uint32_t *)P(a[2]) = 0; return 0; }   /* State_Stopped */
SFN(me_GetEvent)
{
    if (!event_pending) return 0x80004004;                  /* E_ABORT: no more events */
    event_pending = 0;
    *(uint32_t *)P(a[1]) = 1;                               /* EC_COMPLETE */
    *(uint32_t *)P(a[2]) = 0; *(uint32_t *)P(a[3]) = 0;
    return 0;
}
SFN(me_WaitForCompletion) { if (a[2]) *(uint32_t *)P(a[2]) = 1; event_pending = 0; return 0; }
SFN(me_SetNotifyWindow) { notify_hwnd = a[1]; notify_msg = a[2]; notify_lparam = a[3]; return 0; }
static const struct com_method mcontrol_methods[] = {
    { 7, "Run", 1, mc_Run }, { 8, "Pause", 1, ms_Ok }, { 9, "Stop", 1, ms_Ok }, { 10, "GetState", 3, mc_GetState },
};
static const struct com_method mevent_methods[] = {
    { 8, "GetEvent", 5, me_GetEvent }, { 9, "WaitForCompletion", 3, me_WaitForCompletion }, { 12, "FreeEventParams", 4, ms_Ok }, { 13, "SetNotifyWindow", 4, me_SetNotifyWindow },
};
SFN(ms_Fail) { (void)a; return 0x80004005u; }
static const struct com_method vwindow_methods[] = {
    { 9, "put_WindowStyle", 2, ms_Ok }, { 19, "put_Visible", 2, ms_Ok }, { 29, "put_Owner", 2, ms_Ok }, { 30, "get_Owner", 2, ms_Fail },   /* asked by a widescreen plugin; no movie window exists */
    { 31, "put_MessageDrain", 2, ms_Ok }, { 36, "put_FullScreenMode", 2, ms_Ok }, { 37, "SetWindowForeground", 2, ms_Ok },
    { 39, "SetWindowPosition", 5, ms_Ok },
    /* the rest of the interface, so that a plugin asking about the movie window is told "no" instead of stopping the game */
    { 7, "put_Caption", 2, ms_Ok }, { 8, "get_Caption", 2, ms_Fail }, { 10, "get_WindowStyle", 2, ms_Fail }, { 11, "put_WindowStyleEx", 2, ms_Ok }, { 12, "get_WindowStyleEx", 2, ms_Fail },
    { 13, "put_AutoShow", 2, ms_Ok }, { 14, "get_AutoShow", 2, ms_Fail }, { 15, "put_WindowState", 2, ms_Ok }, { 16, "get_WindowState", 2, ms_Fail },
    { 17, "put_BackgroundPalette", 2, ms_Ok }, { 18, "get_BackgroundPalette", 2, ms_Fail }, { 20, "get_Visible", 2, ms_Fail },
    { 21, "put_Left", 2, ms_Ok }, { 22, "get_Left", 2, ms_Fail }, { 23, "put_Width", 2, ms_Ok }, { 24, "get_Width", 2, ms_Fail },
    { 25, "put_Top", 2, ms_Ok }, { 26, "get_Top", 2, ms_Fail }, { 27, "put_Height", 2, ms_Ok }, { 28, "get_Height", 2, ms_Fail },
    { 32, "get_MessageDrain", 2, ms_Fail }, { 33, "get_BorderColor", 2, ms_Fail }, { 34, "put_BorderColor", 2, ms_Ok }, { 35, "get_FullScreenMode", 2, ms_Fail },
    { 38, "NotifyOwnerMessage", 5, ms_Ok }, { 40, "GetWindowPosition", 5, ms_Fail }, { 41, "GetMinIdealImageSize", 3, ms_Fail }, { 42, "GetMaxIdealImageSize", 3, ms_Fail },
    { 43, "GetRestorePosition", 5, ms_Fail }, { 44, "HideCursor", 2, ms_Ok },
};
SFN(graph_QueryInterface)
{
    uint32_t iid = *(uint32_t *)P(a[1]), obj = 0;
    if (iid == 0x56a868b1) obj = com_new("IMediaControl", mcontrol_methods, 4, 18, 0);
    else if (iid == 0x56a868b6 || iid == 0x56a868c0) obj = com_new("IMediaEventEx", mevent_methods, 4, 16, 0);
    else if (iid == 0x56a868b4) obj = com_new("IVideoWindow", vwindow_methods, (int)(sizeof vwindow_methods / sizeof vwindow_methods[0]), 46, 0);
    else if (iid == 0x36b73880) obj = com_new("IMediaSeeking", no_methods, 0, 20, 0);
    *(uint32_t *)P(a[2]) = obj;
    if (!obj) LOG("filter graph: unknown interface {%08x-...} requested", iid);
    return obj ? 0 : E_NOINTERFACE;
}
SFN(graph_RenderFile)
{
    char name[260]; uint16_t *w = P(a[1]); int i = 0;
    for (; w[i] && i < 259; i++) name[i] = (char)w[i];
    name[i] = 0;
    LOG("movie \"%s\" is skipped (video playback is not implemented)", name);
    return 0;
}
static const struct com_method graph_methods[] = { { 0, "QueryInterface", 3, graph_QueryInterface }, { 13, "RenderFile", 3, graph_RenderFile } };

FN(d_CoCreateInstance)
{
    uint32_t *g = P(a[0]);
    if (g[0] == 0xe436ebb3) {                               /* CLSID_FilterGraph */
        *(uint32_t *)P(a[4]) = com_new("IGraphBuilder", graph_methods, 2, 17, 0);
        return 0;
    }
    LOG("CoCreateInstance({%08x-%04x-%04x-...}) -> class not registered", g[0], g[1] & 0xffff, g[1] >> 16);
    *(uint32_t *)P(a[4]) = 0;
    return 0x80040154;
}

/* ---- IDirect3D9 ------------------------------------------------------- */
static const struct { uint32_t w, h; } modes[] = { {640,480}, {800,600}, {1024,768}, {1280,720}, {1280,1024}, {1600,900}, {1920,1080} };
#define NMODES (int)(sizeof modes / sizeof *modes)

SFN(d3d_GetAdapterCount) { return 1; }
SFN(d3d_GetAdapterIdentifier)
{
    uint8_t *id = P(a[3]);
    memset(id, 0, 1100);
    strcpy((char *)id, "gta_sa-linux.dll");
    strcpy((char *)id + 512, "gta_sa-linux Direct3D 9 bridge (no renderer attached)");
    strcpy((char *)id + 1024, "\\\\.\\DISPLAY1");
    *(uint32_t *)(id + 1064) = 0x1002;                      /* vendor */
    *(uint32_t *)(id + 1068) = 0x1;
    return 0;
}
SFN(d3d_GetAdapterModeCount) { return (a[2] == FMT_X8R8G8B8 || a[2] == FMT_R5G6B5) ? NMODES : 0; }
SFN(d3d_EnumAdapterModes)
{
    if (a[3] >= (uint32_t)NMODES || (a[2] != FMT_X8R8G8B8 && a[2] != FMT_R5G6B5)) return D3DERR_INVALIDCALL;
    uint32_t *m = P(a[4]); m[0] = modes[a[3]].w; m[1] = modes[a[3]].h; m[2] = 60; m[3] = a[2];
    return 0;
}
SFN(d3d_GetAdapterDisplayMode) { uint32_t *m = P(a[2]); m[0] = 1920; m[1] = 1080; m[2] = 60; m[3] = FMT_X8R8G8B8; return 0; }
SFN(d3d_Ok) { return 0; }
SFN(d3d_GetDeviceCaps)
{
    /* Placeholder capabilities of an ordinary shader-model-3 card. The real values will
     * come from the rendering backend. Indices are D3DCAPS9 fields in 32-bit units. */
    uint32_t *c = P(a[3]); float one = 1.0f, big = 1e10f, guard = 32768.0f, psz = 256.0f;
    memset(c, 0, 304);
    c[0] = a[2]; c[1] = a[1];
    c[3] = 0x60020000; c[4] = 0x320; c[5] = 0x8000000f; c[6] = 1;
    c[7] = 0x001bbef0;                                      /* DevCaps incl. hardware T&L, pure device */
    c[8] = 0x002fcef2; c[9] = 0x07732191; c[10] = 0xff; c[11] = 0x3fff; c[12] = 0x3fff; c[13] = 0xff;
    c[14] = 0x00084208; c[15] = 0x0001ecc5; c[16] = c[17] = c[18] = 0x03030700; c[19] = c[20] = 0x3f; c[21] = 0x1f;
    c[22] = c[23] = 8192; c[24] = 2048; c[25] = 8192; c[26] = 8192; c[27] = 16;
    memcpy(&c[28], &big, 4);
    float gb[4] = { -guard, -guard, guard, guard }; memcpy(&c[29], gb, 16);
    c[34] = 0x1ff; c[35] = 0x00180008; c[36] = 0x03feffff; c[37] = 8; c[38] = 8;
    c[39] = 0x17b; c[40] = 8; c[41] = 6; c[42] = 4; c[43] = 0;
    memcpy(&c[44], &psz, 4);
    c[45] = 0x555555; c[46] = 0xffffff; c[47] = 16; c[48] = 508;
    c[49] = 0xfffe0300; c[50] = 256; c[51] = 0xffff0300;
    memcpy(&c[52], &big, 4);
    c[53] = 0x51; memcpy(&c[54], &one, 4);
    c[58] = 1; c[59] = 0x30f; c[60] = 4; c[61] = 0x03000300;
    c[62] = 1; c[63] = 24; c[64] = 32; c[65] = 4;
    c[66] = 0x1f; c[67] = 24; c[68] = 32; c[69] = 4; c[70] = 512;
    c[71] = 0x03000300; c[72] = c[73] = 0xffff; c[74] = c[75] = 32768;
    return 0;
}
SFN(d3d_GetAdapterMonitor) { return 0x00010001; }
SFN(d3d_CreateDevice)
{
    uint32_t *pp = P(a[5]);
    LOG("IDirect3D9::CreateDevice(adapter %u, type %u, hwnd %#x, behaviour %#x)", a[1], a[2], a[3], a[4]);
    LOG("  back buffer %ux%u format %u count %u, multisample %u, swap effect %u, %s, depth/stencil %s format %u, refresh %u, interval %#x",
        pp[0], pp[1], pp[2], pp[3], pp[4], pp[6], pp[8] ? "windowed" : "fullscreen", pp[9] ? "auto" : "none", pp[10], pp[12], pp[13]);
    LOG("  no renderer is attached yet, so the device request is refused here");
    *(uint32_t *)P(a[6]) = 0;
    return D3DERR_NOTAVAILABLE;
}

static const struct com_method d3d9_methods[] = {
    { 3, "RegisterSoftwareDevice", 2, d3d_Ok }, { 4, "GetAdapterCount", 1, d3d_GetAdapterCount },
    { 5, "GetAdapterIdentifier", 4, d3d_GetAdapterIdentifier }, { 6, "GetAdapterModeCount", 3, d3d_GetAdapterModeCount },
    { 7, "EnumAdapterModes", 5, d3d_EnumAdapterModes }, { 8, "GetAdapterDisplayMode", 3, d3d_GetAdapterDisplayMode },
    { 9, "CheckDeviceType", 6, d3d_Ok }, { 10, "CheckDeviceFormat", 7, d3d_Ok },
    { 11, "CheckDeviceMultiSampleType", 7, d3d_Ok }, { 12, "CheckDepthStencilMatch", 6, d3d_Ok },
    { 13, "CheckDeviceFormatConversion", 5, d3d_Ok }, { 14, "GetDeviceCaps", 4, d3d_GetDeviceCaps },
    { 15, "GetAdapterMonitor", 2, d3d_GetAdapterMonitor }, { 16, "CreateDevice", 7, d3d_CreateDevice },
};

FN(d_Direct3DCreate9)
{
    LOG("Direct3DCreate9(SDK version %u)", a[0]);
    uint32_t real = d3d9_bridge_create(a[0]);
    if (real) return real;
    return com_new("IDirect3D9", d3d9_methods, sizeof d3d9_methods / sizeof *d3d9_methods, 17, 0);
}
