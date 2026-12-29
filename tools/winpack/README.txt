GTA San Andreas 1.0 US on Windows 10/11: the fixes from gta_sa-linux, and DXVK
==============================================================================

Three separate things for the original 32-bit gta_sa.exe (1.0 US). Each works without the others. Nothing here
replaces or rebuilds the game: the plugin changes a few numbers in memory at start, the script sets one bit in the
exe's header (and keeps the file as it was), and DXVK is a file you put beside the exe.

Not run on a real Windows yet. The plugin's changes are the ones gta_sa-linux makes to the same exe every day, at
the same places, and they were checked against a stand-in for the game; the script was run with PowerShell 7 on test
files, not with the PowerShell 5.1 that Windows ships. So: first on a COPY of the game folder, and tell us what
safixes.log says.

You need an ASI loader for part 1. If you play co-op or use CLEO or any other .asi mod, you already have one.


Known clash: the CLEO script tramxtra.cs (tram extras; some mod packs ship it in the cleo folder). It hooks the
game's code that picks a vehicle's extra parts with code kept in its own script memory, then ends itself, and the
hooks stay behind pointing at memory that is free again. Alone the game often survives that; with co-op it crashes
as soon as the first car is built after loading in. Leave that script out.


1-fixes: safixes.asi and safixes.ini
------------------------------------
Copy both to where your other .asi files are (the game's folder, or its "scripts" folder).

What it does, each with its own line in safixes.ini:
  - More room in the game's pools (tasks, events, collision models, links, objects, dummies and others) and for its
    entity reference records, 3000 to 24000. Full pools are what crashes the game with more people, bigger maps and
    longer draw distances; the reference records running out is a known cause of crashes in explosions.
  - More room for the object types that map files define (plain 14000 to 30000, animated 92 to 500, timed 169 to 1000, breakable 70 to
    300, weapon models 51 to 200). A map mod that defines one too many crashes the game while it starts, at
    gta_sa.exe+0xc675a for animated objects. This is what Open Limit Adjuster was needed for in such packs.
  - More things in view at once, 1000 to 10000: past 1000 the game writes over its own memory and crashes.
  - More models drawn at once, 1000 to 6000, and more buildings, 13000 to 40000. With a dense map pack the game's
    own 1000 fill up and it keeps taking the model away from something still in view: ground, walls and buildings
    vanish and come back all the time.
  - More streaming memory (models and textures kept loaded): 256 MB instead of 50 with the usual 2 GB of address
    space, 512 MB once the exe has 4 GB (part 2). Fewer missing textures and "black" walls with texture mods.
    Every megabyte of it costs about three of address space on Windows, so it also watches what is free and pulls
    the limit down before the game runs out of room; safixes.log says when it had to.
  - The radio in the audio settings while a mod keeps the game unpaused in the menu (co-op does): it no longer
    restarts and loses its equaliser, and a station picked in the menu starts there, not after leaving it.
  - ImVehFt 2.1.1 and sirens: a vehicle whose model lacks the "light_em" parts that ImVehFt's .eml file lists for it
    (the game's own model, or an HD replacement) crashed the game at ImVehFt.asi+0x57fb when its siren came on.
    Those lights are now left out and the game goes on. Its second crash, at ImVehFt.asi+0x7986 when a car is blown
    up while another is being built (missions do that), is stepped over the same way. Nothing happens without
    ImVehFt or with another build of it.
  - A car door the game does not know: asked where a ped stands at door number -1 (seen after hours of co-op), the
    game read far outside its table and crashed at gta_sa.exe+0x2e3d17. Such a door now uses the driver's side.
  - Traffic variety: the more cars of one model are on the road, the less likely the next one is the same.

It checks the game's code before every change. Where another mod (a limit adjuster, SilentPatch, a streaming fix) or
another version of the game has something else, that place is left alone and safixes.log says which. To be sure a
limit adjuster keeps a pool, set that pool to 0 in safixes.ini.

After a start, read safixes.log beside the plugin. It lists every change, and its second line says how much address
space the game has and whether the large-address flag is set. Once the game is in the world it adds "in force" lines:
the pool sizes and the streaming limit the game really runs with. If those are not this plugin's numbers, another mod
changed them afterwards. If another mod sets the streaming memory, lower it there: with Direct3D 9, more than about
1024 MB does not fit in 4 GB. The low-space watch still guards that mod's limit.

If the game crashes, safixes.log has it: lines starting with "CRASH:" say what kind of fault, in which file and
where, and the trail of calls that led there. The plugin only notes the fault and passes it on. A last line about
"ExitProcess" means the game closed or something ended it on purpose; no such line and no CRASH means it was killed
outright. Send us the whole file.

If the game does not start with it: take safixes.asi out again, and send us safixes.log.


2-four-gigabytes: set-laa.bat and set-laa.ps1
---------------------------------------------
A 32-bit program gets 2 GB of address space on Windows unless its file says it can handle more. Big texture and
model packs, and co-op on top, can fill 2 GB; the game then crashes although the PC has memory left. That is our
suspect for the crashes with The Improved Classic and co-op together, not yet proven.

A plugin cannot change this: Windows reads the flag from gta_sa.exe before any plugin is loaded. So this is a script
that sets the flag in the file:

  1. Close the game.
  2. Copy set-laa.bat and set-laa.ps1 into the game's folder and double-click set-laa.bat,
     or leave them here and drag gta_sa.exe onto set-laa.bat.
  3. It keeps the exe as it was as gta_sa.exe.before-laa.bak and says "Done".

"set-laa.bat -Undo" in a command prompt takes the flag out again; so does putting the .bak file back.

It changes one bit and nothing else. It does not touch copy protection, and it will not make an exe run that did not
run before. On a 64-bit Windows the game then gets 4 GB. Steam's "verify files" or a reinstall undoes it.
If Windows refuses the write (game under Program Files), right-click set-laa.bat, "Run as administrator".
The script is plain text: open set-laa.ps1 in Notepad to see what it does.


3-dxvk: Direct3D 9 on Vulkan
----------------------------
DXVK draws the game through Vulkan instead of Microsoft's Direct3D 9. It can be smoother on some graphics cards and
does nothing for others. It is optional, and its makers do not support it on Windows, so try it last and on its own.
Do part 2 first: DXVK needs some address space of its own.

Copy ONE d3d9.dll into the game's folder, beside gta_sa.exe:
  - "dxvk-2.7.1 (try this first)": graphics cards with Vulkan 1.3 and current drivers.
  - "dxvk-3.1.1 (newest graphics cards and drivers)": needs Vulkan 1.4.
  - "dxvk-2.6.2 (older Intel graphics)": for example Intel HD 4000 to 6000 series, if 2.7.1 does not start.
Update the graphics driver first. If it works, a file gta_sa_d3d9.log appears in the game's folder at the next start.
To go back, delete d3d9.dll. LICENSE-DXVK.txt is DXVK's licence; keep it with the file if you pass it on.

If there is already a d3d9.dll in the game's folder, do not overwrite it before you know what it is:
  - An ASI loader named d3d9.dll (Ultimate ASI Loader can be): rename the loader to dinput8.dll or vorbisFile.dll,
    names it also answers to, then put DXVK's d3d9.dll in.
  - ENB: keep ENB's d3d9.dll, rename DXVK's to dxvk.dll, and in enbseries.ini set, under [PROXY],
    EnableProxyLibrary=true, InitProxyFunctions=true, ProxyLibrary=dxvk.dll.
  - ReShade: install ReShade again and pick Vulkan, or leave DXVK out.
  - Anything else: only one of the two can have the name. Keep the mod and leave DXVK out.
These three are from the mods' own descriptions, not tried by us.


extras-memory-overlay: memhud.asi and memhud.ini
------------------------------------------------
Optional. Shows the game's memory on screen: address space used and free, the largest free block, streaming memory
and how full each pool is. This is how to find out whether the 2 GB really is what crashes the game: watch
"Address space" climb before a crash, without and with part 2. Copy both files to where the .asi files are.
F9 switches between everything, one line and hidden; if F9 is taken (co-op uses it), set "key = 121" for F10 in
memhud.ini.


What to send back
-----------------
safixes.log, what you installed (1, 2, 3), which other mods, and for a crash: what you were doing and, if the overlay
was on, the last "Address space" line you saw.

Source and licence: the tools/winpack folder of the gta_sa-linux repository, MIT. DXVK: zlib/libpng licence.
