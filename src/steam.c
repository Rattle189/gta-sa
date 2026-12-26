/* steam.c: a "steam_api.dll" for plugins, backed by the Linux Steam library.
 *
 * A Windows steam_api.dll talks to the Windows Steam client and is of no use here. This gives the
 * 32-bit program the same flat functions (the subset that lobby and invite code uses) and passes
 * each call to the 64-bit libsteam_api.so of Valve's Steamworks SDK, which talks to the Steam
 * client running on this machine. Written from the SDK's public header steam_api_flat.h.
 *
 * What differs between the two sides and is converted here:
 *  - interface pointers are 64-bit: the program gets small numbers standing for them;
 *  - callback structures are packed to 4 bytes on Linux and to 8 on Windows, so LobbyEnter_t
 *    is 20 bytes here and 24 there, LobbyCreated_t 12 and 16 with the lobby at 4 and at 8;
 *  - a received message has its sender at 16 on 64 bits and at 12 on 32;
 *  - strings Steam returns live above 4 GiB and are copied down.
 *
 * The library is not part of this repository (its licence does not allow passing it on in source
 * form): put the SDK's redistributable_bin/linux64/libsteam_api.so beside the program (or in
 * third_party/steam/ there), or name it with SA_STEAM_LIB. Without it there simply is no steam_api.dll. */
#include "loader.h"
#include <dlfcn.h>
#include <libgen.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define FN(name) static uint64_t name(uint32_t *a)
static void *lib;
static int tried;

struct host_callback { int32_t user, callback; uint8_t *param; int32_t size; };
#define HOST_FUNCS(X) \
    X(int, InitFlat, (char *)) X(void, Shutdown, (void)) X(int32_t, GetHSteamPipe, (void)) \
    X(void, ManualDispatch_Init, (void)) X(void, ManualDispatch_RunFrame, (int32_t)) \
    X(_Bool, ManualDispatch_GetNextCallback, (int32_t, struct host_callback *)) X(void, ManualDispatch_FreeLastCallback, (int32_t)) \
    X(_Bool, ManualDispatch_GetAPICallResult, (int32_t, uint64_t, void *, int, int, _Bool *)) \
    X(void *, SteamMatchmaking_v009, (void)) X(void *, SteamFriends_v018, (void)) X(void *, SteamUser_v023, (void)) \
    X(void *, SteamUtils_v011, (void)) X(void *, SteamNetworkingMessages_SteamAPI_v002, (void)) X(void *, SteamNetworkingUtils_SteamAPI_v004, (void)) \
    X(uint64_t, ISteamMatchmaking_CreateLobby, (void *, int, int)) X(uint64_t, ISteamMatchmaking_JoinLobby, (void *, uint64_t)) \
    X(void, ISteamMatchmaking_LeaveLobby, (void *, uint64_t)) X(_Bool, ISteamMatchmaking_SetLobbyData, (void *, uint64_t, const char *, const char *)) \
    X(const char *, ISteamMatchmaking_GetLobbyData, (void *, uint64_t, const char *)) X(uint64_t, ISteamMatchmaking_GetLobbyOwner, (void *, uint64_t)) \
    X(int, ISteamMatchmaking_GetNumLobbyMembers, (void *, uint64_t)) X(uint64_t, ISteamMatchmaking_GetLobbyMemberByIndex, (void *, uint64_t, int)) \
    X(void, ISteamFriends_ActivateGameOverlayInviteDialog, (void *, uint64_t)) X(const char *, ISteamFriends_GetPersonaName, (void *)) \
    X(const char *, ISteamFriends_GetFriendPersonaName, (void *, uint64_t)) X(uint64_t, ISteamUser_GetSteamID, (void *)) \
    X(int, ISteamNetworkingMessages_SendMessageToUser, (void *, const void *, const void *, uint32_t, int, int)) \
    X(int, ISteamNetworkingMessages_ReceiveMessagesOnChannel, (void *, int, void **, int)) \
    X(_Bool, ISteamNetworkingMessages_AcceptSessionWithUser, (void *, const void *)) X(_Bool, ISteamNetworkingMessages_CloseSessionWithUser, (void *, const void *)) \
    X(void, SteamNetworkingMessage_t_Release, (void *)) X(void, SteamNetworkingIdentity_SetSteamID64, (void *, uint64_t)) \
    X(void, ISteamNetworkingUtils_InitRelayNetworkAccess, (void *))
#define X(ret, name, args) static ret (*h_##name) args;
HOST_FUNCS(X)
#undef X

/* Said once when the co-op plugin is loaded: whether its settings file asks for Steam, since with it off the plugin
 * never asks for the library and nothing else would be printed. */
void steam_notice(void)
{
    char path[PATH_MAX * 2]; char line[256]; int in = 0, on = -1;
    loader_host_path("coop\\coop.ini", path, 0);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *p = line; while (*p == ' ' || *p == '\t') p++;
        if (*p == '[') { in = !strncasecmp(p, "[steam]", 7); continue; }
        if (in && !strncasecmp(p, "enabled", 7)) { p = strchr(p, '='); if (p) on = atoi(p + 1); }
    }
    fclose(f);
    if (on != 1) LOG("Steam: off in %s ([steam] enabled = %s); set it to 1 for Steam invites as Spacewar", path, on < 0 ? "not set" : "0");
}
/* Is this file a 64-bit x86 Linux library? 0 = yes, otherwise why not. */
static const char *wrong_kind(const char *path)
{
    unsigned char h[20] = { 0 }; FILE *f = fopen(path, "rb");
    if (!f) return "it cannot be read";
    size_t n = fread(h, 1, sizeof h, f); fclose(f);
    if (n < sizeof h || memcmp(h, "\177ELF", 4)) return h[0] == 'M' && h[1] == 'Z' ? "it is a Windows library" : "it is not a Linux library";
    if (h[4] != 2) return "it is the 32-bit Linux library (the SDK's linux32 folder); the one in linux64 is needed";
    if ((h[18] | h[19] << 8) != 62) return "it is built for another kind of processor";
    return NULL;
}
/* The Linux Steam library belongs to the plugin that uses it: it is looked for where the plugin asks for its
 * steam_api.dll (`asked`, a Windows path, may be NULL), under the name libsteam_api.so. The Windows library lying
 * there is never loaded. Older places still work: SA_STEAM_LIB, beside the program, third_party/steam. */
int steam_bridge_available(const char *asked)
{
    static char first_place[PATH_MAX * 2];
    if (lib) return 1;
    if (tried && !asked) return 0;
    char self[PATH_MAX] = "", cand[5][PATH_MAX * 2]; int n = 0;
    const char *named = getenv("SA_STEAM_LIB");
    if (named) snprintf(cand[n++], sizeof cand[0], "%s", named);
    if (asked) {
        loader_host_path(asked, cand[n], 0);                 /* where the plugin's steam_api.dll is: the Linux library goes beside it */
        char *leaf = strrchr(cand[n], '/');
        snprintf(leaf ? leaf + 1 : cand[n], 32, "libsteam_api.so");
        if (!*first_place) snprintf(first_place, sizeof first_place, "%s", cand[n]);
        n++;
    }
    ssize_t len = readlink("/proc/self/exe", self, sizeof self - 1);
    const char *dir = len > 0 ? dirname(self) : ".";
    snprintf(cand[n++], sizeof cand[0], "%s/libsteam_api.so", dir);
    snprintf(cand[n++], sizeof cand[0], "%s/third_party/steam/libsteam_api.so", dir);
    static int said; const char *path = NULL;
    for (int i = 0; i < n && !path; i++) {
        if (access(cand[i], F_OK)) continue;
        const char *why = wrong_kind(cand[i]);
        if (why) { if (!said) LOG("Steam: %s is not used: %s", cand[i], why); continue; }
        path = cand[i];
    }
    if (!path) {
        if (asked && !said++) LOG("Steam: off, because the Linux Steam library was not found. Put libsteam_api.so (Steamworks SDK, redistributable_bin/linux64) at %s", *first_place ? first_place : cand[0]);
        tried = 1; return 0;
    }
    tried = 1;
    void *l = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!l) { if (!said++) LOG("Steam: off, %s did not load (%s)", path, dlerror()); return 0; }
    int missing = 0;
#define X(ret, name, args) if (!(h_##name = (ret (*) args)dlsym(l, "SteamAPI_" #name))) { LOG("Steam: the library has no SteamAPI_" #name); missing++; }
    HOST_FUNCS(X)
#undef X
    if (missing) { LOG("Steam: %s is another version than the one this was written for (SDK 1.6x); Steam joining is off", path); said++; return 0; }
    lib = l;
    LOG("Steam: plugins that ask for steam_api.dll get the Linux Steam library (%s)", path);
    return 1;
}
/* Programs look into a library's header through its handle: give the handle a page that reads as an empty library. */
void steam_bridge_handle(uint32_t handle)
{
    static int done;
    if (done++) return;
    uint8_t *p = mmap((void *)(uintptr_t)handle, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != (void *)(uintptr_t)handle) return;
    p[0] = 'M'; p[1] = 'Z'; p[0x3c] = 0x40; memcpy(p + 0x40, "PE\0\0", 4);
    p[0x44] = 0x4c; p[0x45] = 0x01;                         /* machine: i386 */
    p[0x54] = 0xe0; p[0x58] = 0x0b; p[0x59] = 0x01;         /* optional header: 224 bytes, PE32; every directory empty */
}

/* interface pointers, as small numbers */
static void *ifaces[16]; static int niface;
static uint32_t iface_token(void *p)
{
    if (!p) return 0;
    for (int i = 0; i < niface; i++) if (ifaces[i] == p) return 0x51000 + i;
    if (niface == 16) return 0;
    ifaces[niface] = p; return 0x51000 + niface++;
}
static void *iface(uint32_t t) { return t >= 0x51000 && t < 0x51000 + (uint32_t)niface ? ifaces[t - 0x51000] : NULL; }
static uint64_t u64(const uint32_t *a) { return a[0] | (uint64_t)a[1] << 32; }
static uint32_t low_string(const char *s)                   /* a copy below 4 GiB, valid until eight more were made */
{
    static char *ring[8]; static int at;
    if (!s) return 0;
    size_t n = strlen(s) + 1;
    lfree(ring[at]); ring[at] = lalloc(n, 0); memcpy(ring[at], s, n);
    uint32_t r = G(ring[at]); at = (at + 1) % 8;
    return r;
}

FN(s_InitFlat)
{
    char err[1024] = "";
    setenv("SteamAppId", "480", 1); setenv("SteamGameId", "480", 1);     /* Spacewar, as the Windows side of the plugin sets it */
    int r = h_InitFlat(err);
    if (a[0]) memcpy(P(a[0]), err, sizeof err);
    LOG("Steam: start as application 480 -> %d%s%s", r, *err ? ": " : "", err);
    return (uint32_t)r;
}
FN(s_Shutdown) { h_Shutdown(); return 0; }
FN(s_GetHSteamPipe) { return (uint32_t)h_GetHSteamPipe(); }
FN(s_DispatchInit) { h_ManualDispatch_Init(); return 0; }
FN(s_RunFrame) { h_ManualDispatch_RunFrame((int32_t)a[0]); return 0; }
/* Linux layout of a callback's data -> the Windows layout the program expects; returns its size there */
static int to_windows(int callback, const uint8_t *in, int size, uint8_t *out)
{
    if (callback == 513 && size == 12) { memset(out, 0, 16); memcpy(out, in, 4); memcpy(out + 8, in + 4, 8); return 16; }   /* LobbyCreated_t */
    if (callback == 504 && size == 20) { memset(out, 0, 24); memcpy(out, in, 20); return 24; }                              /* LobbyEnter_t */
    memcpy(out, in, size);
    return size;
}
FN(s_GetNextCallback)
{
    static uint8_t *buf; static int cap;
    struct host_callback cb = { 0 };
    if (!h_ManualDispatch_GetNextCallback((int32_t)a[0], &cb)) return 0;
    if (cb.size + 16 > cap) { lfree(buf); cap = cb.size + 256; buf = lalloc(cap, 1); }
    int size = cb.param && cb.size > 0 ? to_windows(cb.callback, cb.param, cb.size, buf) : 0;
    uint32_t *g = P(a[1]);
    g[0] = (uint32_t)cb.user; g[1] = (uint32_t)cb.callback; g[2] = G(buf); g[3] = (uint32_t)size;
    return 1;
}
FN(s_FreeLastCallback) { h_ManualDispatch_FreeLastCallback((int32_t)a[0]); return 0; }
FN(s_GetAPICallResult)
{
    int expected = (int)a[5], want = (int)a[4], host_size = expected == 513 && want == 16 ? 12 : expected == 504 && want == 24 ? 20 : want;
    uint8_t tmp[1024]; _Bool failed = 0;
    if (host_size < 0 || host_size > (int)sizeof tmp) return 0;
    _Bool ok = h_ManualDispatch_GetAPICallResult((int32_t)a[0], u64(a + 1), tmp, host_size, expected, &failed);
    if (ok && a[3]) to_windows(expected, tmp, host_size, P(a[3]));
    if (a[6]) *(uint8_t *)P(a[6]) = failed;
    return ok;
}
FN(s_Matchmaking) { return iface_token(h_SteamMatchmaking_v009()); }
FN(s_Friends) { return iface_token(h_SteamFriends_v018()); }
FN(s_User) { return iface_token(h_SteamUser_v023()); }
FN(s_Utils) { return iface_token(h_SteamUtils_v011()); }
FN(s_Messages) { return iface_token(h_SteamNetworkingMessages_SteamAPI_v002()); }
FN(s_NetUtils) { return iface_token(h_SteamNetworkingUtils_SteamAPI_v004()); }
FN(s_CreateLobby) { return h_ISteamMatchmaking_CreateLobby(iface(a[0]), (int)a[1], (int)a[2]); }
FN(s_JoinLobby) { return h_ISteamMatchmaking_JoinLobby(iface(a[0]), u64(a + 1)); }
FN(s_LeaveLobby) { h_ISteamMatchmaking_LeaveLobby(iface(a[0]), u64(a + 1)); return 0; }
FN(s_SetLobbyData) { return h_ISteamMatchmaking_SetLobbyData(iface(a[0]), u64(a + 1), P(a[3]), P(a[4])); }
FN(s_GetLobbyData) { return low_string(h_ISteamMatchmaking_GetLobbyData(iface(a[0]), u64(a + 1), P(a[3]))); }
FN(s_GetLobbyOwner) { return h_ISteamMatchmaking_GetLobbyOwner(iface(a[0]), u64(a + 1)); }
FN(s_GetNumLobbyMembers) { return (uint32_t)h_ISteamMatchmaking_GetNumLobbyMembers(iface(a[0]), u64(a + 1)); }
FN(s_GetLobbyMemberByIndex) { return h_ISteamMatchmaking_GetLobbyMemberByIndex(iface(a[0]), u64(a + 1), (int)a[3]); }
FN(s_InviteDialog) { h_ISteamFriends_ActivateGameOverlayInviteDialog(iface(a[0]), u64(a + 1)); return 0; }
FN(s_GetPersonaName) { return low_string(h_ISteamFriends_GetPersonaName(iface(a[0]))); }
FN(s_GetFriendPersonaName) { return low_string(h_ISteamFriends_GetFriendPersonaName(iface(a[0]), u64(a + 1))); }
FN(s_GetSteamID) { return h_ISteamUser_GetSteamID(iface(a[0])); }
FN(s_IsOverlayEnabled) { return 0; }                        /* Steam's overlay is not drawn into our window: invites go through the friends window */
FN(s_SendMessageToUser) { return (uint32_t)h_ISteamNetworkingMessages_SendMessageToUser(iface(a[0]), P(a[1]), P(a[2]), a[3], (int)a[4], (int)a[5]); }
/* A received message is copied down as the 32-bit structure: data pointer, size, connection, then the sender. */
FN(s_ReceiveMessages)
{
    void *msgs[64]; int max = (int)a[3] < 64 ? (int)a[3] : 64;
    int n = h_ISteamNetworkingMessages_ReceiveMessagesOnChannel(iface(a[0]), (int)a[1], msgs, max);
    uint32_t *out = P(a[2]);
    for (int i = 0; i < n; i++) {
        const uint8_t *m = msgs[i]; const void *data; int32_t size;
        memcpy(&data, m, 8); memcpy(&size, m + 8, 4);
        if (size < 0) size = 0;
        uint8_t *g = lalloc(160 + (size_t)size, 1);
        uint32_t at = G(g + 160);
        memcpy(g, &at, 4); memcpy(g + 4, &size, 4); memcpy(g + 8, m + 12, 4); memcpy(g + 12, m + 16, 136);
        if (data && size) memcpy(g + 160, data, (size_t)size);
        out[i] = G(g);
        h_SteamNetworkingMessage_t_Release(msgs[i]);
    }
    return (uint32_t)(n > 0 ? n : 0);
}
FN(s_ReleaseMessage) { if (a[0]) lfree(P(a[0])); return 0; }
FN(s_AcceptSession) { return h_ISteamNetworkingMessages_AcceptSessionWithUser(iface(a[0]), P(a[1])); }
FN(s_CloseSession) { return h_ISteamNetworkingMessages_CloseSessionWithUser(iface(a[0]), P(a[1])); }
FN(s_SetSteamID64) { h_SteamNetworkingIdentity_SetSteamID64(P(a[0]), u64(a + 1)); return 0; }
FN(s_InitRelay) { h_ISteamNetworkingUtils_InitRelayNetworkAccess(iface(a[0])); return 0; }

#define S "steam_api.dll"
const struct import_def steam_defs[] = {                    /* all cdecl */
    {S,"SteamAPI_InitFlat",-1,s_InitFlat}, {S,"SteamAPI_Shutdown",-1,s_Shutdown}, {S,"SteamAPI_GetHSteamPipe",-1,s_GetHSteamPipe},
    {S,"SteamAPI_ManualDispatch_Init",-1,s_DispatchInit}, {S,"SteamAPI_ManualDispatch_RunFrame",-1,s_RunFrame},
    {S,"SteamAPI_ManualDispatch_GetNextCallback",-1,s_GetNextCallback}, {S,"SteamAPI_ManualDispatch_FreeLastCallback",-1,s_FreeLastCallback},
    {S,"SteamAPI_ManualDispatch_GetAPICallResult",-1,s_GetAPICallResult},
    {S,"SteamAPI_SteamMatchmaking_v009",-1,s_Matchmaking}, {S,"SteamAPI_SteamFriends_v018",-1,s_Friends}, {S,"SteamAPI_SteamUser_v023",-1,s_User},
    {S,"SteamAPI_SteamUtils_v011",-1,s_Utils}, {S,"SteamAPI_SteamNetworkingMessages_SteamAPI_v002",-1,s_Messages},
    {S,"SteamAPI_SteamNetworkingUtils_SteamAPI_v004",-1,s_NetUtils},
    {S,"SteamAPI_ISteamMatchmaking_CreateLobby",-1,s_CreateLobby}, {S,"SteamAPI_ISteamMatchmaking_JoinLobby",-1,s_JoinLobby},
    {S,"SteamAPI_ISteamMatchmaking_LeaveLobby",-1,s_LeaveLobby}, {S,"SteamAPI_ISteamMatchmaking_SetLobbyData",-1,s_SetLobbyData},
    {S,"SteamAPI_ISteamMatchmaking_GetLobbyData",-1,s_GetLobbyData}, {S,"SteamAPI_ISteamMatchmaking_GetLobbyOwner",-1,s_GetLobbyOwner},
    {S,"SteamAPI_ISteamMatchmaking_GetNumLobbyMembers",-1,s_GetNumLobbyMembers}, {S,"SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex",-1,s_GetLobbyMemberByIndex},
    {S,"SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog",-1,s_InviteDialog}, {S,"SteamAPI_ISteamFriends_GetPersonaName",-1,s_GetPersonaName},
    {S,"SteamAPI_ISteamFriends_GetFriendPersonaName",-1,s_GetFriendPersonaName}, {S,"SteamAPI_ISteamUser_GetSteamID",-1,s_GetSteamID},
    {S,"SteamAPI_ISteamUtils_IsOverlayEnabled",-1,s_IsOverlayEnabled},
    {S,"SteamAPI_ISteamNetworkingMessages_SendMessageToUser",-1,s_SendMessageToUser},
    {S,"SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel",-1,s_ReceiveMessages},
    {S,"SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser",-1,s_AcceptSession},
    {S,"SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser",-1,s_CloseSession},
    {S,"SteamAPI_SteamNetworkingMessage_t_Release",-1,s_ReleaseMessage}, {S,"SteamAPI_SteamNetworkingIdentity_SetSteamID64",-1,s_SetSteamID64},
    {S,"SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess",-1,s_InitRelay},
};
const int steam_def_count = sizeof steam_defs / sizeof steam_defs[0];
