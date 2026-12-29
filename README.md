# gta_sa-linux

Runs Grand Theft Auto: San Andreas for Windows on 64-bit Linux without Wine. The program `gta_sa`
maps your own 32-bit `gta_sa.exe` into memory, answers its Windows and Direct3D 9 calls itself, and
runs it in a 32-bit code segment inside a 64-bit process. It contains no game code and no game
data: you need your own copy of the game, and the game folder is never written to.

Developed against the 1.0 US exe. Other versions may start, but the limit changes, the memory
figures and `tools/memhud` are for 1.0 US only.

## Contents

1. [Quick start](#quick-start)
2. [What works and what does not](#what-works-and-what-does-not)
3. [Building](#building)
4. [Running](#running)
5. [Where things are kept](#where-things-are-kept)
6. [Graphics](#graphics)
7. [Sound](#sound)
8. [Mods](#mods)
9. [Co-op (SA:COOP)](#co-op-sacoop)
10. [Watching memory](#watching-memory)
11. [Tuning](#tuning)
12. [Notable fixes](#notable-fixes)
13. [Windows players (a rescue attempt)](#windows-players-a-rescue-attempt)
14. [For developers](#for-developers)

## Quick start

    tools/fetch-dxvk.sh                         # once: the pinned DXVK releases, checked by checksum
    ./build-dynamic.sh -o "/path/to/GTA San Andreas"
    cd "/path/to/GTA San Andreas" && ./gta_sa

`./gta_sa "/path/to/GTA San Andreas"` works from anywhere, and `./gta_sa --game /path` remembers the
place for later starts. `./gta_sa --help` lists every option.

## What works and what does not

Works: menus, a new game, saved games, keyboard and mouse, sound with reverb, the Vulkan renderer
(DXVK) and the loader's own OpenGL renderer, fullscreen and windowed modes, `.asi` plugins, CLEO 4 and 5,
Mod Loader, SilentPatch, the Widescreen Fix, the III.VC.SA Limit Adjuster, CrashInfo, and the SA:COOP
co-op mod with Steam invites and Discord status.

Not yet: intro movies (skipped), game controllers, internet radio from CLEO scripts. Steam's overlay works when the game is started from
Steam (see "Steam overlay" under Co-op), not when it is started from a terminal.

## Building

The build makes one program, `gta_sa`.

| Script | For | What it links |
| --- | --- | --- |
| `./build-dynamic.sh` | Arch-like systems that ship SDL3 | the system's shared libraries |
| `./build-static.sh` | Debian, Ubuntu, Mint, Fedora | the C++ runtime, Vorbis and Ogg inside the binary; SDL3 built into `third_party/sdl3-local` where the distribution has no package |

Both take the same options:

| Option | Effect |
| --- | --- |
| `--help`, `-h`, `-H` | list the options (an unknown option also stops with this list) |
| `--install-deps` | install the packages the build needs; without it the command is only printed |
| `--no-bundle-dxvk` | leave DXVK out of `gta_sa`, which then loads it from `third_party/` beside itself and says so at start when it is missing. Packing it in is the default |
| `-o DIR`, `--output DIR` | after a successful build, also put `gta_sa` into DIR (your game folder, for example). Only that one file is replaced |

Needed before the first build: `tools/fetch-dxvk.sh` (DXVK native 3.1.1, 2.7.1 and 2.6.2), SDL3 and
libvorbisfile. `tools/unpack-dxvk.sh` restores the DXVK files from the archives in `third_party` if
they were lost. When copying the source folder, keep symlinks (use tar).

With DXVK packed in, `gta_sa` is the single file to copy to another machine. It still uses that
machine's SDL3, FreeType, fontconfig, Vulkan or OpenGL and graphics driver. `./gta_sa --licenses`
prints the licences of what is packed in.

## Running

    ./gta_sa [options] [/path/to/gta_sa.exe or the game's folder]

Without a path the game is looked for in `SA_GAME_EXE`, the place saved with `--game`, the folder
`gta_sa` is in and the current folder.

| Option | Effect |
| --- | --- |
| `-fullscreen` | borderless fullscreen, the picture stretched to the screen (the default) |
| `-exclusive` | fullscreen that switches the screen to the game's resolution (on Wayland the desktop scales instead) |
| `--quiet`, `-Q` | print nothing in the terminal except what stops the game, such as a crash report; the sound is not affected |
| `-background` | keep the game and its sound running while another window has focus; keyboard and mouse do not reach it meanwhile (`SA_BACKGROUND=1` does the same) |
| `-audiodevice NAME` | play through the sound output whose name contains NAME instead of the default (`SA_AUDIO_DEVICE=NAME` too); an unknown name lists the outputs |
| `-windowed` | a window of the game's resolution |
| `-width N -height N` (`-w`, `-h`) | resolution for this run |
| `-colormode 16\|32` | colour depth for this run |
| `-opengl` | the loader's OpenGL renderer instead of DXVK |
| `-fps N` | hold the game to N evenly paced frames per second |
| `-reverb N` | strength of the indoor reverb in percent (0 turns it off) |
| `-memlog` | one line a second about the game's memory, see [Watching memory](#watching-memory) |
| `-streammem MB` | memory for loaded models and textures (default 1024, up to 3840; `0` keeps the game's own 50) |
| `-addrspace MB` | keep the game inside MB megabytes of address space (default 3840) |
| `-no-traffic-variety` | let the game pick traffic cars its own way |
| `-gamedir DIR ... -- args` | run a helper program that belongs to the game in DIR |
| `--game PATH` | remember where the game is |
| `--check-mods` | list what each plugin needs that the loader lacks, without starting the game |
| `--licenses`, `--help` | licences of the packed libraries; the option list |

Options may be written with one or two dashes, before or after the path.

Resolution: without `-width` and `-height` the game uses the mode chosen in its own display options.
San Andreas 1.0 only accepts 4:3, 5:4, 5:3 and 16:10 sizes and falls back to 800x600 otherwise; the
Widescreen Fix plugin lifts that (`-w 1920 -h 1080` then works).

The mouse is grabbed while the window has focus; `SA_NO_MOUSE_GRAB=1` turns that off.

## Where things are kept

| What | Where |
| --- | --- |
| Saves and the game's own settings | `GTA San Andreas User Files` in your Documents folder (the one your desktop names), as on Windows. `SA_USER_FILES=/some/folder` names another place |
| Mods, logs, the remembered video mode | `~/.local/share/gta_sa-linux` (or `$XDG_DATA_HOME`) |
| Small settings | `~/.config/gta_sa-linux` (or `$XDG_CONFIG_HOME`) |

Folders from the time the program was called sa-loader (`~/.local/share/sa-loader`,
`~/.config/sa-loader`) are no longer looked at.

## Graphics

**Vulkan (default).** The game's Direct3D 9 calls go to DXVK. Three versions are packed in, and the
loader picks by what the graphics card offers: 3.1.1 from Vulkan 1.4 on, 2.7.1 on Vulkan 1.3 with
descriptor indexing, 2.6.2 on Vulkan 1.3 without it (Intel Haswell and Broadwell).
`SA_DXVK_LIB=/path/libdxvk_d3d9.so` forces one.

**OpenGL (`-opengl`).** The loader's own Direct3D 9 on OpenGL 3.3. It is also used by itself when
no packed DXVK accepts the graphics card, which is the point of it: cards whose drivers stop short
of Vulkan 1.3. It sits at the same place as DXVK, so plugins keep working. At start it prints which
graphics chip it runs on and warns about a software renderer.

- The game's shader programs (Direct3D 9 shader versions 1.1 to 3.0, without loops and subroutines)
  are translated to GLSL. `SA_GL_NOSHADERS=1` tells the game there are none; `SA_GL_SHADERLOG=1`
  prints each translated program.
- Anti-aliasing: 2, 4 and 8 samples are offered to the game's own setting. `SA_GL_MSAA=4` forces a
  count, `SA_GL_MSAA=0` turns it off.
- Texture filtering: at least 4x anisotropic on mipmapped textures. `SA_ANISO=N` changes that,
  `SA_ANISO=1` leaves it as the game asks.
- `SA_VSYNC=0` or `1` overrides the vsync the game asks for.
- Not written yet: cube and volume textures, occlusion queries. Anything unwritten that a program
  calls is named once in the log.

**Frame rate.** `-fps N` works on either renderer. The game's physics misbehave at high frame rates
(swimming, jumping, car handling), so `-fps 60` is a sensible habit. `DXVK_FRAME_RATE` is not
reliable here.

## Sound

DirectSound buffers are mixed by the loader and played through SDL, with volume, pan, pitch and 3D
placement. The game's EAX 4 reverb is approximated by a small built-in reverb and its parametric
equalisers are applied (see [Notable fixes](#notable-fixes) for Radio EQ); there is no Doppler effect. `-reverb N` sets the strength,
`SA_NO_REVERB=1` turns it off, `SA_REVERB_ONLY=1` plays it alone, `SA_EAX_TRACE=1` logs the settings
the game sends.

Sound plugins that open an output of their own get one through the old wave output interface
(`waveOut`), which is an SDL stream beside the game's. WASAPI and XAudio2 are not provided, so such
plugins fall back to it. `SA_WAVE_TRACE=1` logs every five seconds how much they wrote and how loud.

## Mods

**Where they go.** `~/.local/share/gta_sa-linux/mods` is laid over the game folder: files in it are
found first, and anything a mod writes "into the game folder" lands there. Every `.asi` in it or in
its `scripts` folder is loaded before the game starts; no ASI Loader DLL is needed.

**CLEO.** CLEO 4 and CLEO 5 both run. Put `CLEO.asi` and its `cleo` folder into the mods folder. An
ASI Loader that comes in the same archive (`vorbisFile.dll` and the like) is not needed and is not
loaded; leaving it there does no harm. CLEO's `bass.dll` is not loaded either: the loader answers in
its place and plays the files scripts ask for itself (MP3, Ogg Vorbis and WAV, with volume, speed,
looping and 3D position). MP3 needs `libmpg123` on the system, which most desktops have (package
`mpg123`); without it MP3 files stay silent and everything else still works. Internet radio streams
are not played. Scripts kept in Mod Loader folders find their `.ini` files there, as on Windows.

**Mod Loader.** Put `modloader.asi` and its `modloader` folder into the mods folder as you would
into the game folder on Windows.

**Checking first.** `./gta_sa --check-mods` reads the import table of every `.asi`, `.cleo`, `.dll`
and `.flt` in the mods folder and every folder below it (Mod Loader's and CLEO's included) and
lists the Windows functions each one needs that the loader lacks. Nothing is loaded or run. A
plugin with missing functions still loads; the game only stops, naming the function, if the plugin
calls one.

**Cut-short archives.** The same check, and every start of the game, also reads the directory of
each `.img` archive below the mods folder and names any whose contents reach beyond the end of the
file: such an archive was cut short while being downloaded or unpacked, and the game waits forever
or crashes when it needs one of the missing files.

**Visual C++ runtimes.** A plugin that needs Microsoft's runtime as separate DLLs (`MSVCR100.dll`,
`MSVCP140.dll` and the like) is left out with a line that names it and the runtime, and the game
starts without it. Those DLLs are not part of this program.

**Shader mods and d3dx9.** Mods that bring their own Direct3D 9 shaders usually call Microsoft's
helper library `d3dx9_NN.dll` for more than the few functions this program has of its own (effect
files, meshes, texture loading). That library is not part of this program. A real one is used when
there is one, looked for in this order: the file named in `SA_D3DX_LIB`, a `d3dx9_NN.dll` beside the
mod or the game, the copy packed into `gta_sa` (see below), then the free build that Wine installs (`$WINEPREFIX` or `~/.wine` under
`drive_c/windows/syswow64`, then `/usr/lib/wine/i386-windows`). The file is only read, Wine itself
is not started, and the terminal names the file in use. Without one the plugin is left out with a
line that says so and the game starts without it; `SA_D3DX_LIB=none` forces that. PNG textures such
mods load are read with the system's libpng.

Wine's build of `d3dx9_43.dll` is free software (LGPL 2.1 or later) and can be packed into `gta_sa`
so that machines without Wine run such mods too. The build scripts do that when the file lies in
`third_party/dx9/d3dx9_43.dll`, or when `--d3dx FILE` names one (for example
`/usr/lib/wine/i386-windows/d3dx9_43.dll`); `--no-bundle-d3dx` leaves it out. Wine's `d3dcompiler_43.dll` and `wined3d.dll` from the same folder are packed in with it: mods that
compile their shaders when the game starts (ImVehFt, for one) need Wine's compiler, which lies in
those two, and it is looked for in the same places as d3dx9. Wine's renderer in `wined3d.dll` is
not started; only the compiler is called. Only a file built by
Wine is accepted: Microsoft's own may not be passed on and is refused. The licence text and the
Wine version go in with it and `./gta_sa --licenses` prints them. The file is not kept in this
repository.

Such mods need the Vulkan renderer (DXVK). The loader's own OpenGL renderer translates the game's
shaders, not shader model 3 with its extra inputs, so under `-opengl` the mod loads but its picture
stays black. Expect the frame rate these mods cost on Windows: deferred lighting, clouds and
ambient light at full resolution keep an integrated graphics chip fully busy. The mod's own
settings file is the place to turn effects down.

A plugin that opens `resources/file` without a folder gets the file from its own folder when the
game folder has none by that name.

**ImVehFt.** Its `.eml` files list the emergency lights of a vehicle model and expect a model made
for the mod, with a `light_em` part for each light. With any other model of that id the mod reads a
null pointer once such a vehicle's siren is on. `gta_sa` leaves those lights out instead (one line in
the terminal says so); removing the `.eml` of models you have not replaced avoids it altogether.

**Plugins finding each other.** `EnumProcessModules` lists the game and every loaded plugin, which
is how SilentPatch notices ImVehFt and leaves the licence plates to it.

**Plugins built with Visual C++ 2010.** These import `msvcr100.dll` and `msvcp100.dll`. The loader answers those names from its own C runtime as well, so no Microsoft runtime file is needed. A C++ exception that such a plugin throws ends the game with a line in the log, since nothing can catch it.

**Plugins built with MinGW.** These link against the older `msvcrt.dll` instead of the universal C
runtime. The loader answers both from the same built-in C runtime, so no Microsoft runtime is needed.

**Plugins that download.** `libcurl.dll` is provided for plugins that fetch a file, such as
CrashInfo's list of known crashes. The download is made by the system's curl, over http or https
only, and each one is named in the terminal ("a plugin downloads ..."). `SA_NO_PLUGIN_DOWNLOADS=1`
keeps plugins offline.

**Crash reports.** A crash in the game or a plugin is passed on the way Windows does it: first to
the exception handlers the crashed code set up itself, then to the routine a crash reporter
registered. Mod Loader writes its report (address, plugin, registers, stack) into
`modloader/modloader.log` this way, and CrashInfo gets its turn.

**Helper programs.** When a plugin starts `name.exe` and an executable file `name` (no ending) lies
beside it, that Linux program is started instead, with the Windows paths in its arguments turned
into real ones. The plugin stops it through its own stop signal (it receives SIGTERM) or by force
(SIGKILL). Without the native file, or when it cannot start, the `.exe` runs as before and the
terminal says why.

## Co-op (SA:COOP)

Plain SA:COOP works between Windows and Linux players as long as everyone has the same `main.scm`.

**Server.** The mod starts its own server when you host. With a Linux build of it named
`coop-server` next to `coop-server.exe`, that one is started (see "Helper programs" above);
otherwise the `.exe` runs inside the loader.

**Steam invites.** SA:COOP can host a Steam lobby as Spacewar (app 480). On Windows it uses
`coop\steam_api.dll`; here the loader answers in that file's place with the Linux library of Valve's
Steamworks SDK. Put `redistributable_bin/linux64/libsteam_api.so` from the SDK in the mod's own
folder beside its `steam_api.dll`, have Steam running, and set `enabled = 1` under `[steam]` in
`coop.ini`. Beside the program, `third_party/steam/` and `SA_STEAM_LIB=path` are looked at too. A
library of the wrong kind is refused with a line saying so, and without one the terminal names the
place it should go and the game runs on without Steam. The library is not in this repository and not
packed into `gta_sa`. Invites go through Steam's friends window.

**Steam overlay.** Add `gta_sa` to Steam with "Add a Non-Steam Game" and start it from there: Steam
then sets its overlay up itself and Shift+Tab opens it. Options such as `-background` or
`-streammem 2048` go in the "Launch Options" box of the game's Properties in Steam. Started from a
terminal with the overlay library preloaded by hand, Steam notices the game but the overlay stays
dark.

**Discord status.** The pipe the mod opens is connected to Discord's socket in the user's runtime
folder (Flatpak and Snap places included). `enabled = 0` under `[discord]` in `coop.ini` keeps it
off. For a status line of your own during chosen hours, make the file
`~/.config/gta_sa-linux/discord-status` with `text = ...` and optionally `from = 18:00`,
`to = 06:00`, `utc_offset = +8`. Without the file nothing is changed.

## Watching memory

**`-memlog`** writes one line a second to `~/.local/share/gta_sa-linux/memlog-<date>-<time>.csv` (or
the file named in `SA_MEMLOG`), flushed at once so the last line survives a crash. Columns: address
space mapped, resident and free on the game's side with the largest free block, the loader's heap,
resident memory outside the game's range (loader, renderer and graphics driver together), stack
depths, streaming memory against its limit, pool use and free entity reference records.

**`-addrspace 2048`** keeps everything for the game below 2048 MiB, which is what 32-bit Windows
gives an exe that is not large-address-aware. A mod set that only dies with this option runs out of
address space, not of anything else.

**`tools/memhud`** is a small plugin that draws the same figures over the game. A line turns amber
from 75 % and red from 90 %.

    tools/memhud/build.sh
    cp tools/memhud/memhud.asi tools/memhud/memhud.ini ~/.local/share/gta_sa-linux/mods/scripts/

F9 switches between everything, one line and hidden; `memhud.ini` changes the key, the place, the
size and how often it reads. The text is drawn by the game during its HUD pass, so it is absent in
menus and cutscenes. The same file runs on Windows with any ASI loader, where it reads Windows' own
figures, so the two can be compared. It is for 1.0 US and switches itself off on any other exe.
Under the loader it asks `sa_loader_memstats` (reached with `GetProcAddress` on `kernel32.dll`),
which other plugins may use too.

## Tuning

**Limits and traffic.** For 1.0 US the loader raises some of the game's fixed limits at start
(tasks 500 to 2000, events 200 to 800, collision models 10150 to 20000, vehicle structures 50 to
127, links 70000 to 100000, double links 3200 to 6000, entry info 500 to 2000, objects 350 to 700,
dummies 2500 to 5000; the last five are the ones Proper Shaders wants a limit adjuster for) and its streaming memory from 50 to 1024 MiB; `SA_STOCK_LIMITS=1` keeps the originals. For map packs it also raises the buildings pool from 13000 to 40000 and gives the five fixed model lists extra room (animated objects 92 to 500, timed 169 to 1000, breakable 70 to 300, weapon models 51 to 200, plain objects 14000 to 30000); a limit adjuster that repoints one of those lists keeps control of it.
`-streammem MB` picks another streaming size, from 50 to 3840 (the game's comparisons of this counter are made unsigned so that 2048 and more work). The counter adds up file sizes, mostly of textures, which live in graphics memory outside the game's address space. A plugin that sets the same values, or a `memory`
line in the game's `stream.ini`, still wins. It also makes car models that are already on the road less likely to be picked for the
next traffic car; `-no-traffic-variety` switches that off.

**Speed.** Each call from the game into the loader switches between 32-bit and 64-bit code. On
processors with FSGSBASE (Intel since Ivy Bridge, AMD since Zen) this needs no system call, and four
tiny Windows functions the game calls by the hundred thousand per frame are plain 32-bit code with no
switch at all. `SA_NO_FSGSBASE=1` and `SA_NO_FAST_CALLS=1` turn these off.

## Notable fixes

Places where `gta_sa` deliberately does more than pass the game's calls along, because the game or a
mod would otherwise misbehave. Each is only applied when the expected instructions are found and says so
in the terminal; where there is a switch to turn it off, it is named.

**Radio EQ.** The game puts two equaliser bands on the radio and stacks them: on a motorbike both cut
the bass (about 20 dB at 80 Hz, fading out by 600 Hz), in a car both lift it slightly (about 3 dB).
Both bands are applied. The effect is bass only, so talk stations hardly change, and small speakers
hide it. `SA_EQLOG=1` logs every equaliser call and the radio's state.

**Radio in the audio settings while the game keeps running.** The game only leaves a playing station
alone, and only handles the menu's station changes, when it is paused. A mod that keeps the game
running while the menu is open (co-op has to) made the radio restart in the audio settings without
its bass mode, lose Radio EQ for good, and ignore station changes there. An open menu now counts as a
pause for the four checks involved, so the music carries on into the menu, Radio EQ follows its switch live,
and stations can be changed. The menu's own question "is the radio still retuning?" follows the
same rule; without that, a retune under way when the menu opened never ended and the menu, a save's
"OK" screen for one, could not be left. Single player is unchanged. `SA_STOCK_RADIO=1` keeps the game's own
checks.

**Car door crash after long play.** The game's routine for where a ped stands to open a car door
knows five door numbers. Given any other, it used a leftover value from the stack as the door and
read far outside the vehicle's door table, a rare crash at `0x6E3D17`. An unknown door now counts as
the front door. `SA_STOCK_BUGS=1` keeps the game's own code.

**Game limits.** Several fixed-size pools are raised at start (see [Tuning](#tuning)), enough for
heavier mod sets and for Proper Shaders not to ask for a limit adjuster. `SA_STOCK_LIMITS=1` keeps
the game's own sizes.

**Streaming memory above 2 GiB.** The game compares its streaming counter as a signed number, which
goes wrong past 2047 MiB. Those comparisons are made unsigned, so `-streammem` takes up to 3840.

**ImVehFt emergency lights.** Vehicles whose model has no `light_em` parts for the lights an `.eml`
file lists made the mod read a null pointer as soon as their siren came on. Those lights are left
out instead (see [Mods](#mods)).

**Device reset with an overlay loaded.** DXVK refuses to reset the display while a plugin still
holds certain objects, which broke resolution changes with in-game overlays. DXVK is told not to
count those (`DXVK_CONFIG` is only set when you have not set it yourself).

## Windows players (a rescue attempt)

There is no Windows build of this loader and none is planned: Windows already runs `gta_sa.exe`, and
that turns out to be the problem. This section is for people whose co-op partners are on Windows,
and for those partners. Read it as first aid, not as a cure.

What we have seen: plain SA:COOP works between Windows and Linux players, as long as everyone has
the same `main.scm`. A heavy mod set on top of it (a large overhaul plus SA:COOP) ran with four
players under this loader, while the same files on Windows 10 and 11 crashed during loading or a few
seconds after spawning.

The likely reason, not proven: the 1.0 US exe is not large-address-aware, so Windows gives it 2 GiB
of address space, and Direct3D and the graphics driver's share come out of the same 2 GiB. Under
this loader the game gets almost 4 GiB, and DXVK and the driver live outside it. The other candidate
is one of the game's fixed limits, some of which this loader raises (see "Limits and traffic" under Tuning) and
Windows, naturally, does not.

Things to try on Windows, none of them tested by us:

- Set the large-address-aware flag on a **copy** of the exe (keep the original). Either
  `editbin /LARGEADDRESSAWARE gta_sa.exe` from the Visual Studio tools, or NTCore's 4GB Patch. On
  64-bit Windows the game then gets up to 4 GiB. `dumpbin /headers gta_sa.exe` says
  "Application can handle large (>2GB) addresses" when the flag is set.
- Take out the heaviest mods first: high-resolution texture packs, high-poly vehicles, raised
  streaming memory. They are what fills the address space.
- Read the crash before guessing. Event Viewer, Windows Logs, Application, the "Application Error"
  entry for `gta_sa.exe` names the faulting module, the exception code and the offset. The same
  address every time points at a limit or a bad mod; a different one every time, or a crash inside
  `d3d9.dll` or the graphics driver, points at memory. Sysinternals VMMap shows how full the
  address space is while the game runs.
- DXVK on Windows is not the trick it is here: its `d3d9.dll` is loaded into the game's own 32-bit
  address space, so it takes from the same budget.

What a Linux player can do for them: `./gta_sa -memlog -addrspace 2048` runs the same mod set inside
Windows' 2 GiB (see "Watching memory"). If it dies there the way it dies on Windows, it is address
space, and the flag above is the thing to try. If it survives, look for a limit instead.

If none of that helps, the honest remaining options are fewer mods or a Linux install next to
Windows. We did say first aid.

## For developers

**Source layout.**

| File | Holds |
| --- | --- |
| `src/main.c`, `src/thunk.S` | mapping the exe, binding imports, threads, the 32/64-bit switches, crash handling |
| `src/lowmem.c` | memory below 4 GiB |
| `src/win32.c`, `src/winx.c`, `src/compat.c` | Windows functions: the game's, those only plugins use, and what Visual C++ builds commonly import (the place to add more) |
| `src/sync.c`, `src/user.c`, `src/com.c` | threads and waiting, windows and messages, COM objects |
| `src/module.c` | loading 32-bit Windows libraries (plugins) |
| `src/dx9.cpp`, `src/gl9.cpp`, `src/gl9_shader.h`, `src/dx.c` | the Direct3D 9 bridge to DXVK, the OpenGL renderer, shader translation, DirectDraw and DirectInput probes |
| `src/dsound.c`, `src/vorbis.c`, `src/bass.c` | sound |
| `src/curl.c`, `src/dirs.c` | plugin downloads, folders |
| `tools/` | `peimports.py` (lists a PE file's imports), table generators, DXVK fetch and unpack, `memhud`, `sehtest` |

**Switches for looking inside.**

| Switch | Effect |
| --- | --- |
| `SA_TRACE=1` | log every call the game or a plugin makes into the loader |
| `SA_FPS=1` | frame rate and lock statistics every five seconds; with `SA_PROFILE=1` also where the time goes, with `SA_POOLS=1` pool use, streaming memory and loaded models |
| `SA_PEDLOG=1` | every ten seconds, a count of street pedestrians by kind and what decides whether they draw a weapon (read only) |
| `SA_EXIT_TRACE=1`, `SA_MSG_TRACE=1` | recent calls at exit; window messages |
| `SA_SHOT=/path/out%u.ppm` with `SA_SHOT_FRAME=120 SA_SHOT_EVERY=300` | save frames |
| `SA_AUTOKEYS="5000:13"` | press a virtual key after some milliseconds |
| `SDL_VIDEODRIVER=offscreen SDL_AUDIODRIVER=dummy` | run without a window or sound |

**Video modes.** The game picks its mode by a position stored in its settings file, so the mode
list it is served is arranged so that the wanted mode sits at that position; the position is
remembered in `~/.local/share/gta_sa-linux/video-mode`.

**What is not here.** This repository holds only the loader's own code. Nothing of the game, of
DXVK or of Valve's SDK is included; `tools/fetch-dxvk.sh` fetches the pinned DXVK releases.
