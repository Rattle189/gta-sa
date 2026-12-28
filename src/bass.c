/* A stand-in for the BASS sound library, which CLEO links against for the
 * script commands that play audio files. This one is silent: it starts up,
 * describes one output device, and declines to open streams, which scripts
 * see as "the file could not be played". */
#include "loader.h"
#include <string.h>

#define SFN(name) static uint64_t name(uint32_t *a)
static int last_error;
enum { BASS_OK = 0, BASS_ERROR_HANDLE = 5, BASS_ERROR_FILEFORM = 41 };

SFN(b_true) { (void)a; last_error = BASS_OK; return 1; }
SFN(b_no_handle) { (void)a; last_error = BASS_ERROR_HANDLE; return 0; }
SFN(b_no_stream)
{
    static int told;
    (void)a;
    if (!told++) LOG("a script asked to play an audio file; script audio is not available yet");
    last_error = BASS_ERROR_FILEFORM;
    return 0;
}
SFN(b_GetVersion) { (void)a; return 0x02041203; }           /* 2.4.18.3, the least CLEO 5 accepts */
SFN(b_ErrorGetCode) { (void)a; return (uint32_t)last_error; }
SFN(b_GetDeviceInfo)                          /* { name, driver, flags } */
{
    static char *name;
    if (a[0] != 1) { last_error = 23; return 0; }
    if (!name) { name = lalloc(16, 1); strcpy(name, "Default"); }
    uint32_t *d = P(a[1]);
    d[0] = G(name); d[1] = G(name + 7); d[2] = 1 | 2;       /* enabled, default */
    return 1;
}
SFN(b_GetInfo) { uint32_t *d = P(a[0]); memset(d, 0, 56); d[12] = 2; d[13] = 44100; return 1; }
SFN(b_double) { (void)a; last_error = BASS_ERROR_HANDLE; return_double(-1.0); return 0; }
SFN(b_GetLength) { (void)a; last_error = BASS_ERROR_HANDLE; return ~0ull; }

#define B "bass.dll"
const struct import_def bass_defs[] = {
    {B,"BASS_Init",5,b_true}, {B,"BASS_Free",0,b_true}, {B,"BASS_GetVersion",0,b_GetVersion}, {B,"BASS_ErrorGetCode",0,b_ErrorGetCode},
    {B,"BASS_GetDeviceInfo",2,b_GetDeviceInfo}, {B,"BASS_GetInfo",1,b_GetInfo},
    {B,"BASS_Set3DPosition",4,b_true}, {B,"BASS_Set3DFactors",3,b_true}, {B,"BASS_Apply3D",0,b_true},
    {B,"BASS_StreamCreate",5,b_no_handle}, {B,"BASS_StreamCreateURL",5,b_no_stream}, {B,"BASS_StreamCreateFile",7,b_no_stream},
    {B,"BASS_StreamFree",1,b_no_handle}, {B,"BASS_ChannelPlay",2,b_no_handle}, {B,"BASS_ChannelPause",1,b_no_handle},
    {B,"BASS_ChannelFlags",3,b_no_handle}, {B,"BASS_ChannelSetPosition",4,b_no_handle}, {B,"BASS_ChannelSet3DPosition",4,b_no_handle},
    {B,"BASS_ChannelSetAttribute",3,b_no_handle}, {B,"BASS_ChannelGetAttribute",3,b_no_handle}, {B,"BASS_ChannelIsActive",1,b_no_handle},
    {B,"BASS_ChannelSet3DAttributes",7,b_no_handle}, {B,"BASS_ChannelBytes2Seconds",3,b_double}, {B,"BASS_ChannelGetLength",2,b_GetLength},
    {B,"BASS_SetConfig",2,b_true}, {B,"BASS_ChannelSeconds2Bytes",3,b_GetLength}, {B,"BASS_ChannelGetPosition",2,b_GetLength},
};
const int bass_def_count = sizeof bass_defs / sizeof bass_defs[0];
