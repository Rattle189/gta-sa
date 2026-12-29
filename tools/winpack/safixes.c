/* safixes.asi: the fixes gta_sa-linux makes to San Andreas 1.0 US, for the same game on Windows.
 *
 * A plugin for any ASI loader. It gives the game more room (pools, entity reference records, streaming
 * memory), keeps the radio right in the audio menu while a mod keeps the game unpaused, and varies the
 * traffic. Everything is a small change to a number or a test in the game's code, made at start, and
 * every change is only made when the bytes it expects are there: another version of the game, or a
 * limit adjuster that got to a place first, is left alone. Each fix has its own line in safixes.ini,
 * and safixes.log beside the plugin says what was done.
 *
 * What it cannot do is give the game more than 2 GB of address space: that is a flag in the header of
 * gta_sa.exe, read by Windows before any plugin runs. set-laa.bat in this folder sets it. The plugin
 * only looks at how much room the game was given and sizes the streaming memory to it.
 *
 * No C library and no Windows headers are used: the few declarations needed are below.
 * By Amelia; MIT licence like the loader. */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef __SIZE_TYPE__ uptr;
#define IMP(ret) __declspec(dllimport) ret __stdcall
IMP(u32) GetModuleHandleA(const char *);
IMP(u32) GetProcAddress(u32, const char *);
IMP(u32) GetModuleFileNameA(u32, char *, u32);
IMP(u32) GetPrivateProfileIntA(const char *, const char *, int, const char *);
IMP(int) VirtualProtect(void *, u32, u32, u32 *);
IMP(u32) VirtualAlloc(void *, u32, u32, u32);
IMP(u32) VirtualQuery(const void *, void *, u32);
IMP(void) GetSystemInfo(void *);
IMP(u32) GetTickCount(void);
IMP(u32) GetCurrentProcess(void);
IMP(u32) GetCurrentThreadId(void);
IMP(int) FlushInstructionCache(u32, const void *, u32);
IMP(u32) CreateFileA(const char *, u32, u32, void *, u32, u32, u32);
IMP(u32) SetFilePointer(u32, int, int *, u32);
IMP(int) WriteFile(u32, const void *, u32, u32 *, void *);
IMP(int) ReadFile(u32, void *, u32, u32 *, void *);
IMP(int) CloseHandle(u32);

void *memset(void *d, int c, uptr n) { volatile u8 *p = d; while (n--) *p++ = (u8)c; return d; }
void *memcpy(void *d, const void *s, uptr n) { volatile u8 *p = d; const u8 *q = s; while (n--) *p++ = *q++; return d; }
#define AT(a) ((u8 *)(uptr)(u32)(a))                         /* an address in the game */
static int same(const u8 *a, const u8 *b, u32 n) { while (n--) if (*a++ != *b++) return 0; return 1; }
static u32 rd32(u32 at) { u32 v; memcpy(&v, AT(at), 4); return v; }

/* ---- the log ---------------------------------------------------------------------------------- */
static char dir[600]; static u32 dir_len;                    /* the plugin's own path up to and with "safixes." */
static int cfg_log = 1;
struct out { char *p, *end; };
static void s(struct out *o, const char *t) { while (*t && o->p < o->end) *o->p++ = *t++; *o->p = 0; }
static void n(struct out *o, u32 v)
{
    char b[12]; int i = 0;
    do b[i++] = (char)('0' + v % 10); while (v /= 10);
    while (i && o->p < o->end) *o->p++ = b[--i];
    *o->p = 0;
}
static void say(const char *text, int fresh)
{
    static char path[620];
    if (!cfg_log || !dir_len) return;
    memcpy(path, dir, dir_len); memcpy(path + dir_len, "log", 4);
    /* GENERIC_WRITE, share read; CREATE_ALWAYS for the first line of a run, OPEN_ALWAYS and the end after that */
    u32 h = CreateFileA(path, 0x40000000, 1, 0, fresh ? 2 : 4, 0x80, 0), done, len = 0;
    if (!h || h == 0xffffffffu) return;
    if (!fresh) SetFilePointer(h, 0, 0, 2);
    while (text[len]) len++;
    WriteFile(h, text, len, &done, 0); WriteFile(h, "\r\n", 2, &done, 0);
    CloseHandle(h);
}
#define LINE(o) char line_[300]; struct out o = { line_, line_ + sizeof line_ - 1 }; line_[0] = 0
#define SAY(o) say(line_, 0)

/* ---- settings --------------------------------------------------------------------------------- */
static char ini[620];
static int setting(const char *section, const char *key, int def) { return ini[0] ? (int)GetPrivateProfileIntA(section, key, def, ini) : def; }

/* ---- changing the game's code ----------------------------------------------------------------- */
static int poke(u32 at, const void *bytes, u32 len)
{
    u32 old = 0;
    if (!VirtualProtect(AT(at), len, 0x40, &old)) return 0;
    memcpy(AT(at), bytes, len);
    VirtualProtect(AT(at), len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), AT(at), len);
    return 1;
}

/* ---- room: pools ------------------------------------------------------------------------------
 * The game sizes its pools with plain numbers in the routine that creates them ("push <count>"). Some are too small
 * once mods put more on the street or draw further than the game ever did: every person needs about five "task"
 * slots and the game has 500, so near 95 people the next task has nowhere to go and the game crashes. */
static const struct { u32 at, was, now; const char *key, *what; } limits[] = {
    { 0x55113e, 500, 2000, "Tasks", "tasks" },
    { 0x551176, 200, 800, "Events", "events" },
    { 0x551106, 10150, 20000, "CollisionModels", "collision models" },
    { 0x550f45, 70000, 100000, "Links", "links" },
    { 0x550f81, 3200, 6000, "DoubleLinks", "double links" },
    { 0x550fb9, 500, 2000, "EntryInfo", "entry info" },
    { 0x551096, 350, 700, "Objects", "objects" },
    { 0x5510ce, 2500, 5000, "Dummies", "dummies" },
    /* One for every building a map file places. A map pack that places more gets no building from the full pool, and the
     * game uses the nothing it got (seen: 0x5381a5, reading 0, while loading a streamed .ipl). */
    { 0x55105e, 13000, 40000, "Buildings", "buildings" },
    /* The list of model files in the archives that no object type names (special characters, models a script asks for by file name):
     * 550 places, made where streaming starts. A file past the last place is left out with "Too many objects without modelinfo
     * structures", and whatever asks for it later gets nothing. */
    { 0x5b8ddf, 550, 3000, "ModelFilesWithoutType", "model files without an object type" },
};
/* The list of map pieces, objects and people whose models are drawn right now ("instances"): 1000 places, set up where streaming starts
 * ("push 12000" bytes at 0x5b8e54, 12 a place, and the same 12000 in the loop that chains them at 0x5b8eaf). When it is full the game
 * makes room by taking the model away from the piece that has had one longest, which is usually still in view and asks for it back:
 * a dense map pack makes ground, walls and buildings vanish and return all the time. */
#define DRAWN_HEAD 0x9654F0u                                 /* the list: first link here, last at +0xC; a link is { entity, previous, next } */
static u32 drawn_room;
static void raise_drawn(void)
{
    LINE(o);
    drawn_room = 0;
    int want = setting("limits", "DrawnAtOnce", 6000);
    if (want > 0 && (want <= 1000 || want > 100000)) want = 6000;
    if (want <= 0) s(&o, "limits: models drawn at once left alone (safixes.ini)");
    else if (*AT(0x5b8e54) != 0x68 || rd32(0x5b8e55) != 12000 || *AT(0x5b8eaf) != 0xb9 || rd32(0x5b8eb0) != 12000)
        s(&o, "limits: models drawn at once left alone: the game's own 1000 are not there (another mod changed it, or this is not 1.0 US)");
    else {
        u32 v = (u32)want * 12;
        if (poke(0x5b8e55, &v, 4) && poke(0x5b8eb0, &v, 4)) { drawn_room = (u32)want; s(&o, "limits: models drawn at once raised from 1000 to "); n(&o, (u32)want); }
        else s(&o, "limits: models drawn at once NOT changed: Windows refused the write");
    }
    SAY(o);
}
static void drawn_tick(void)                                 /* says once when the game's own 1000 would have been full */
{
    static u32 last_ms, told;
    u32 now = GetTickCount(), count = 0;
    if (told || now - last_ms < 2000) return;
    last_ms = now;
    for (u32 at = rd32(DRAWN_HEAD + 8); at >= 0x10000 && at != DRAWN_HEAD + 0xC && count <= drawn_room; at = rd32(at + 8)) count++;
    if (count < 1000) return;
    told = 1;
    LINE(o); s(&o, "limits: models drawn at once: "); n(&o, count); s(&o, " in use, the game's own 1000 would be full. Without the raise, map pieces would vanish and return here"); SAY(o);
}
/* What is in view this frame: two arrays of 1000, entities at 0xB75898 and their distant stand-ins (LODs) at 0xB748F8, with nothing to stop
 * entry 1001. Past the entities lie the two counts, so a dense map pack writes an entity's address over a count and the next write goes
 * anywhere (seen: 0x5534f2). Every use is "[index*4 + array]": three for the LODs, four for the entities. Both move to larger memory. */
static u32 visible_room;
static void raise_visible(void)
{
    static const u32 lods[] = { 0x5534f5, 0x553923, 0x553cb3 }, ents[] = { 0x553529, 0x553944, 0x553a53, 0x553b03 };
    LINE(o);
    visible_room = 0;
    int want = setting("limits", "VisibleAtOnce", 10000);
    if (want > 0 && (want <= 1000 || want > 100000)) want = 10000;
    if (want <= 0) { say("limits: things in view at once left alone (safixes.ini)", 0); return; }
    for (u32 i = 0; i < 3; i++) if (rd32(lods[i]) != 0xB748F8) want = 0;
    for (u32 i = 0; i < 4; i++) if (rd32(ents[i]) != 0xB75898) want = 0;
    if (!want) { say("limits: things in view at once left alone: the game's own two lists of 1000 are not there (another mod changed it, or this is not 1.0 US)", 0); return; }
    u32 room = VirtualAlloc(0, (u32)want * 8 + 64, 0x3000, 4), ok = 1;
    if (!room) { say("limits: things in view at once NOT raised: no memory for the lists", 0); return; }
    u32 lod_at = room, ent_at = room + (u32)want * 4 + 32;
    for (u32 i = 0; i < 3; i++) ok &= poke(lods[i], &lod_at, 4) != 0;
    for (u32 i = 0; i < 4; i++) ok &= poke(ents[i], &ent_at, 4) != 0;
    if (ok) { visible_room = (u32)want; s(&o, "limits: things in view at once raised from 1000 to "); n(&o, (u32)want); s(&o, " (entities, and as many distant stand-ins)"); }
    else s(&o, "limits: things in view at once NOT fully changed: Windows refused a write");
    SAY(o);
}
static void visible_tick(void)                               /* says once when the game's own 1000 would have been passed */
{
    static u32 told;
    u32 ents = rd32(0xB76844), lods = rd32(0xB76840);
    if (told || (ents <= 1000 && lods <= 1000)) return;
    told = 1;
    LINE(o); s(&o, "limits: things in view at once: "); n(&o, ents); s(&o, " entities and "); n(&o, lods); s(&o, " distant stand-ins, past the game's own 1000. Without the raise this wrote over the game's memory"); SAY(o);
}
static void raise_limits(void)
{
    for (u32 i = 0; i < sizeof limits / sizeof limits[0]; i++) {
        LINE(o);
        int want = setting("limits", limits[i].key, (int)limits[i].now);
        if (want <= 0) { s(&o, "limits: "); s(&o, limits[i].what); s(&o, " left alone (safixes.ini)"); SAY(o); continue; }
        if ((u32)want <= limits[i].was || want > 1000000) want = (int)limits[i].now;
        if (*AT(limits[i].at) != 0x68 || rd32(limits[i].at + 1) != limits[i].was) {
            s(&o, "limits: "); s(&o, limits[i].what); s(&o, " left alone: the game's own "); n(&o, limits[i].was);
            s(&o, " is not there (another mod changed it, or this is not 1.0 US)"); SAY(o); continue;
        }
        u32 v = (u32)want;
        s(&o, "limits: "); s(&o, limits[i].what);
        if (poke(limits[i].at + 1, &v, 4)) { s(&o, " raised from "); n(&o, limits[i].was); s(&o, " to "); n(&o, v); }
        else s(&o, " NOT changed: Windows refused the write");
        SAY(o);
    }
    {   /* One structure per loaded vehicle model, 50 in the game: "push 50" with a one-byte operand, so 127 is the most it can say. */
        LINE(o);
        int want = setting("limits", "VehicleStructures", 127);
        if (want > 127 || (want > 0 && want <= 50)) want = 127;
        if (want <= 0) s(&o, "limits: vehicle structures left alone (safixes.ini)");
        else if (AT(0x5b8fe3)[0] != 0x6a || AT(0x5b8fe3)[1] != 50) s(&o, "limits: vehicle structures left alone: the game's own 50 is not there");
        else { u8 v = (u8)want; if (poke(0x5b8fe4, &v, 1)) { s(&o, "limits: vehicle structures raised from 50 to "); n(&o, v); } else s(&o, "limits: vehicle structures NOT changed: Windows refused the write"); }
        SAY(o);
    }
}

/* ---- room: model stores -----------------------------------------------------------------------
 * Every object type a map file defines gets a record from a fixed store, one store per kind: 92 for animated objects
 * ("anim" lines), 169 for timed ones, 70 for breakable ones, 14000 for plain ones, 51 for weapons. A map mod that defines one more makes the
 * game take the record after the last, which is the next store's memory; it then calls through a table pointer that
 * is not there and dies while reading its .ide files (seen: 0x4c675a, reading 0x18, at the 93rd animated object).
 * The stores are plain arrays that the game also walks when it shuts down, so they are not moved. Instead the
 * routine that hands out a record is taken over: while the game's own store has room it does exactly what the game
 * did; after that the record comes from extra room of ours, made as a copy of an unused record noted at the first
 * call. The game's own count never goes past its store, so its shutdown walk stays inside it.
 * The takeover sits on the five bytes after the routine's first instruction, where no number is that a limit
 * adjuster would change. If one moves the store after us, we see it at the next call and do just what it asks. */
#ifndef CALL_INIT
#define CALL_INIT(p) ((void (__thiscall *)(void *))(uptr)rd32(rd32((u32)(uptr)(p)) + 0x18))(p)   /* the record's seventh virtual function: Init */
#endif
#define MODEL_TABLE 0xA9B0C8u
static struct store {
    u32 fn, count_at, base, size, own; u8 mid_len, mid[6];   /* mid: the instructions between the routine's first and the one that holds the store's address */
    const char *key, *what; int def;
    u32 extra_at, extra_cap, extra_n, on; int have_tmpl, tried_tmpl, told, told_full, told_moved; u8 tmpl[0x28];
} stores[] = {
    { 0x4c6740, 0xB1E958, 0xB1E95C, 0x24, 92, 5, { 0x56, 0x8d, 0x34, 0xc0, 0x40 }, "AnimatedObjects", "animated objects", 500, 0, 0, 0, 0, 0, 0, 0, 0, 0, { 0 } },
    { 0x4c66b0, 0xB1C960, 0xB1C964, 0x24, 169, 5, { 0x56, 0x8d, 0x34, 0xc0, 0x40 }, "TimedObjects", "timed objects", 1000, 0, 0, 0, 0, 0, 0, 0, 0, 0, { 0 } },
    { 0x4c6650, 0xB1BF58, 0xB1BF5C, 0x24, 70, 5, { 0x56, 0x8d, 0x34, 0xc0, 0x40 }, "BreakableObjects", "breakable objects", 300, 0, 0, 0, 0, 0, 0, 0, 0, 0, { 0 } },
    { 0x4c6620, 0xAAE950, 0xAAE954, 0x20, 14000, 6, { 0x56, 0x8b, 0xf0, 0xc1, 0xe6, 0x05 }, "ObjectTypes", "plain object types", 30000, 0, 0, 0, 0, 0, 0, 0, 0, 0, { 0 } },
    { 0x4c6710, 0xB1E158, 0xB1E15C, 0x28, 51, 5, { 0x56, 0x8d, 0x34, 0x80, 0x40 }, "WeaponModels", "weapon models", 200, 0, 0, 0, 0, 0, 0, 0, 0, 0, { 0 } },
};
static u32 exe_top_for_stores;
static void *store_add(struct store *st, int id)
{
    u32 count_at = rd32(st->fn + 1), base = rd32(st->fn + 0xD), count = rd32(count_at), p = 0;
    if (count_at != st->count_at || base != st->base) {      /* another mod moved the store after us: its store, its rules */
        if (!st->told_moved) { st->told_moved = 1; LINE(o); s(&o, "limits: "); s(&o, st->what); s(&o, ": another mod moved this store after this plugin; left to it"); SAY(o); }
        p = base + count * st->size;
        count++; memcpy(AT(count_at), &count, 4);
    } else {
        if (!st->tried_tmpl && count < st->own) {            /* the first call ever: the store's last record is still as the game made it */
            st->tried_tmpl = 1;
            memcpy(st->tmpl, AT(base + (st->own - 1) * st->size), st->size);
            u32 table; memcpy(&table, st->tmpl, 4);
            st->have_tmpl = table >= 0x401000 && table < exe_top_for_stores;
        }
        if (count < st->own) {
            st->extra_n = 0;                                 /* the game started its stores afresh */
            p = base + count * st->size;
            count++; memcpy(AT(count_at), &count, 4);
        } else if (st->have_tmpl && st->extra_n < st->extra_cap) {
            p = st->extra_at + st->extra_n * st->size;
            memcpy(AT(p), st->tmpl, st->size);
            st->extra_n++;
            if (!st->told) { st->told = 1; LINE(o); s(&o, "limits: "); s(&o, st->what); s(&o, ": the game's own "); n(&o, st->own); s(&o, " are used up (model "); n(&o, (u32)id); s(&o, "); going on in this plugin's extra room. Without it the game would have crashed here"); SAY(o); }
        } else {
            if (!st->told_full) { st->told_full = 1; LINE(o); s(&o, "limits: "); s(&o, st->what); s(&o, " FULL at "); n(&o, st->own + st->extra_n); s(&o, " (model "); n(&o, (u32)id); s(&o, "): the game will crash now. Raise "); s(&o, st->key); s(&o, " in safixes.ini"); SAY(o); }
            p = base + count * st->size;                     /* what the game would have done */
            count++; memcpy(AT(count_at), &count, 4);
        }
    }
    CALL_INIT(AT(p));
    memcpy(AT(MODEL_TABLE + 4 * (u32)id), &p, 4);
    return AT(p);
}
static void *__cdecl add_animated(int id) { return store_add(&stores[0], id); }
static void *__cdecl add_timed(int id) { return store_add(&stores[1], id); }
static void *__cdecl add_breakable(int id) { return store_add(&stores[2], id); }
static void *__cdecl add_plain(int id) { return store_add(&stores[3], id); }
static void *__cdecl add_weapon(int id) { return store_add(&stores[4], id); }
static void widen_stores(u32 exe_end)
{
    static void *(__cdecl *const takers[])(int) = { add_animated, add_timed, add_breakable, add_plain, add_weapon };
    exe_top_for_stores = exe_end;
    for (u32 i = 0; i < sizeof stores / sizeof stores[0]; i++) {
        struct store *st = &stores[i];
        LINE(o); s(&o, "limits: "); s(&o, st->what);
        int want = setting("limits", st->key, st->def);
        if (want <= 0) { s(&o, " left alone (safixes.ini)"); SAY(o); continue; }
        if ((u32)want <= st->own || want > 100000) want = st->def;
        const u8 *q = AT(st->fn);
        if (q[0] != 0xa1 || rd32(st->fn + 1) != st->count_at || !same(q + 5, st->mid, st->mid_len) || rd32(st->fn + 0xD) != st->base) {
            s(&o, " left alone: the game's own "); n(&o, st->own); s(&o, " are not there (another mod changed the store, or this is not 1.0 US)"); SAY(o); continue;
        }
        st->extra_cap = (u32)want - st->own;
        st->extra_at = VirtualAlloc(0, st->extra_cap * st->size, 0x3000, 4);
        if (!st->extra_at) { s(&o, " NOT raised: no memory for the extra room"); SAY(o); continue; }
        u8 jmp[6] = { 0xe9, 0, 0, 0, 0, 0x90 };
        u32 rel = (u32)(uptr)takers[i] - (st->fn + 5 + 5);
        memcpy(jmp + 1, &rel, 4);
        if (poke(st->fn + 5, jmp, st->mid_len)) { st->on = 1; s(&o, " raised from "); n(&o, st->own); s(&o, " to "); n(&o, (u32)want); }
        else s(&o, " NOT changed: Windows refused the write");
        SAY(o);
    }
}

/* ---- room: entity reference records --------------------------------------------------------------
 * 3000 in a fixed table, used only as a linked list. The routine at 0x5719b0 strings them together:
 * "mov eax, table / mov [free], eax / mov edx, 3000 / ... / mov [last record], 0". When the list runs dry a pointer
 * to an entity goes unrecorded and dangles once the entity is deleted, which crashes later in whatever still uses
 * it. The routine is pointed at a larger table of our own. */
static u32 references_table, references_count;                /* what the routine was pointed at, when we did it */
static void raise_references(void)
{
    LINE(o);
    int want = setting("limits", "EntityReferences", 24000);
    if (want <= 0) { say("limits: entity reference records left alone (safixes.ini)", 0); return; }
    if (want <= 3000 || want > 1000000) want = 24000;
    const u8 *q = AT(0x5719b0);
    if (q[0] != 0xb8 || rd32(0x5719b0 + 1) != 0xB9B9A8 || q[10] != 0xba || rd32(0x5719b0 + 11) != 3000 || q[33] != 0xc7 || q[34] != 0x05 || rd32(0x5719b0 + 35) != 0xBA1760) {
        say("limits: entity reference records left alone: the game's own 3000 are not there (another mod changed it, or this is not 1.0 US)", 0); return;
    }
    u32 count = (u32)want, table = VirtualAlloc(0, count * 8, 0x3000, 4);      /* MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE: zeroed */
    if (!table) { say("limits: entity reference records NOT raised: no memory for the table", 0); return; }
    u32 last = table + 8 * (count - 1);
    if (poke(0x5719b0 + 1, &table, 4) && poke(0x5719b0 + 11, &count, 4) && poke(0x5719b0 + 35, &last, 4)) { references_table = table; references_count = count; s(&o, "limits: entity reference records raised from 3000 to "); n(&o, count); }
    else s(&o, "limits: entity reference records NOT fully changed: Windows refused a write");
    SAY(o);
}

/* ---- room: streaming memory ----------------------------------------------------------------------
 * How many bytes of models and textures the game keeps loaded before it throws some out. Its start-up routine sets
 * 50 MiB ("mov [limit], 0x3200000" at 0x5b8e64), which high-resolution mods overrun at once; the game then drops what
 * it has just loaded and things stay undrawn. A plugin that changes the same instruction or writes the limit later
 * still wins, and so does a "memory" line in the game's stream.ini.
 * On Windows the right size hangs on the address space: 2 GB for the stock exe, 4 GB (3 GB on a 32-bit Windows
 * started with more user space) once the exe carries the large-address flag. Every megabyte the game counts costs
 * about three of address space there: Direct3D 9 keeps its own copy of each texture in the process and the driver
 * another (measured: 1019 MB counted, 3099 MB committed, 144 MB of 4096 left). Hence 256, 384 and 512, and a watch
 * on what is left (below). */
static u32 address_space_mb, address_top;
static u32 stream_set;                                       /* bytes we gave the game; 0 when the limit is not ours */
static u32 exe_top;                                          /* end of the game's image in memory */
#define STREAM_USED  0x8E4CB4u
#define STREAM_LIMIT 0x8A5A80u
static void raise_streaming(void)
{
    LINE(o);
    int want = setting("streaming", "MemoryMB", -1);          /* -1: by the address space; 0: the game's own 50 */
    if (want == 0) { say("streaming: memory left alone (safixes.ini)", 0); return; }
    if (want > 0 && want < 50) want = 50;
    if (want > 3840) want = 3840;
    u32 mb = want > 0 ? (u32)want : address_space_mb >= 3800 ? 512 : address_space_mb >= 2900 ? 384 : 256;
    const u8 *q = AT(0x5b8e64);
    if (q[0] != 0xc7 || q[1] != 0x05 || rd32(0x5b8e64 + 2) != 0x8A5A80 || rd32(0x5b8e64 + 6) != 0x3200000) {
        say("streaming: memory left alone: the game's own 50 MB is not there (another mod sets it, or this is not 1.0 US); MemoryMB in safixes.ini has no effect", 0); return;
    }
    if (want > 0 && mb > address_space_mb / 3) {             /* it cannot fit: the game would load until Windows has no room left, and the watch below sleeps while a game loads */
        LINE(w); s(&w, "streaming: "); n(&w, mb); s(&w, " MB asked for, cut to "); n(&w, address_space_mb / 3); s(&w, ": with "); n(&w, address_space_mb);
        s(&w, " MB of address space and each MB costing two to three with Direct3D 9, more cannot fit"); SAY(w);
        mb = address_space_mb / 3;
    } else if (want > 0 && mb > address_space_mb / 6) {
        LINE(w); s(&w, "streaming: WARNING: "); n(&w, mb); s(&w, " MB asked for with "); n(&w, address_space_mb);
        s(&w, " MB of address space. Each MB costs two to three with Direct3D 9, so the game can run out of room before it gets there"); SAY(w);
    }
    /* Seven places compare the bytes in use with a target as signed numbers ("cmp eax, reg / jl" after reading
     * 0x8E4CB4), which goes wrong from 2048 MiB on: a target of 2 GiB or more counts as negative, so the clean-up
     * routines never think they are done and throw out all they can reach. Make them unsigned (jl -> jb, jge -> jae);
     * the routine that calls them (0x40e125) compares unsigned already. Only needed, and only done, above 2047. */
    static const struct { u32 at; u8 len, was[2], now[2]; } cmp[] = {
        { 0x4099c0, 1, { 0x7c, 0 }, { 0x72, 0 } }, { 0x409a69, 1, { 0x7c, 0 }, { 0x72, 0 } }, { 0x40d2c8, 1, { 0x7c, 0 }, { 0x72, 0 } },
        { 0x40d3a7, 1, { 0x7c, 0 }, { 0x72, 0 } }, { 0x40d7ce, 2, { 0x0f, 0x8c }, { 0x0f, 0x82 } },
        { 0x40e0ff, 1, { 0x7c, 0 }, { 0x72, 0 } }, { 0x40e115, 1, { 0x7d, 0 }, { 0x73, 0 } } };
    if (mb > 2047) {
        int ok = 1;
        for (u32 i = 0; i < sizeof cmp / sizeof cmp[0]; i++) if (!same(AT(cmp[i].at), cmp[i].was, cmp[i].len)) ok = 0;
        if (ok) for (u32 i = 0; i < sizeof cmp / sizeof cmp[0]; i++) ok &= poke(cmp[i].at, cmp[i].now, cmp[i].len);
        if (!ok) { say("streaming: kept to 2047 MB: this executable's comparisons are not the known ones", 0); mb = 2047; }
    }
    u32 v = mb << 20;
    if (poke(0x5b8e64 + 6, &v, 4)) { stream_set = v; s(&o, "streaming: memory raised from 50 to "); n(&o, mb); s(&o, want > 0 ? " MB (safixes.ini)" : " MB (chosen for "); if (want <= 0) { n(&o, address_space_mb); s(&o, " MB of address space)"); } }
    else s(&o, "streaming: memory NOT changed: Windows refused the write");
    SAY(o);
}

/* ---- the radio in the audio menu -----------------------------------------------------------------
 * The radio leaves a playing station alone (same track, same bass mode) when the game is paused and something starts
 * the station that is already on: that is how the music carries on into the pause menu's audio settings, with a
 * motorbike's equaliser intact. Mods that keep the game running while the menu is open (co-op has to) defeat the
 * check: the radio restarts there with no bass mode and never gets it back, and a station picked in the menu only
 * starts back in the game. Count the menu being open as paused, in the three places that ask. */
static void radio_menu_guard(void)
{
    /* Two places read "mov al,[user pause] / test / jne paused / mov al,[code pause] / test / jcc": 18 bytes, rewritten as
     * "mov ax,[code pause, user pause] / or al,ah / or al,[menu open] / jcc / nop nop".
     * 0x4eb3d3, starting a station: when paused, the station already playing is left alone.
     * 0x4eb9d9, the radio's service: when paused it runs the menu's station changes, otherwise the in-game retune. */
    static const struct { u32 at; u8 jcc_was[4], jcc_now[2]; } spots[] = {
        { 0x4eb3d3, { 0x75, 0x09, 0x74, 0x3d }, { 0x74, 0x3f } },
        { 0x4eb9d9, { 0x75, 0x19, 0x75, 0x10 }, { 0x75, 0x12 } },
    };
    u32 done = 0;
    if (!setting("radio", "MenuCountsAsPause", 1)) { say("radio: left alone (safixes.ini)", 0); return; }
    for (u32 i = 0; i < sizeof spots / sizeof spots[0]; i++) {
        const u8 was[18] = { 0xa0,0x49,0xcb,0xb7,0x00, 0x84,0xc0, spots[i].jcc_was[0],spots[i].jcc_was[1],
                             0xa0,0x48,0xcb,0xb7,0x00, 0x84,0xc0, spots[i].jcc_was[2],spots[i].jcc_was[3] };
        const u8 now[18] = { 0x66,0xa1,0x48,0xcb,0xb7,0x00, 0x0a,0xc4, 0x0a,0x05,0xa4,0x67,0xba,0x00,
                             spots[i].jcc_now[0],spots[i].jcc_now[1], 0x90,0x90 };
        if (same(AT(spots[i].at), was, sizeof was) && poke(spots[i].at, now, sizeof now)) done++;
    }
    {   /* 0x4e82a4, a station picked by the player: when paused it goes to the menu's handler and starts at once,
         * otherwise to the in-game retune, which does not run while the menu is open. Same test with dl, 20 bytes. */
        static const u8 was[20] = { 0x8a,0x15,0x49,0xcb,0xb7,0x00, 0x84,0xd2, 0x75,0x13, 0x8a,0x15,0x48,0xcb,0xb7,0x00, 0x84,0xd2, 0x75,0x09 };
        static const u8 now[20] = { 0x66,0x8b,0x15,0x48,0xcb,0xb7,0x00,  /* mov dx, [code pause, user pause] */
                                    0x0a,0xd6,                           /* or  dl, dh */
                                    0x0a,0x15,0xa4,0x67,0xba,0x00,       /* or  dl, [menu open] */
                                    0x75,0x0c, 0x90,0x90,0x90 };         /* jnz paused */
        if (same(AT(0x4e82a4), was, sizeof was) && poke(0x4e82a4, now, sizeof now)) done++;
    }
    LINE(o); s(&o, "radio: an open menu counts as a pause in "); n(&o, done); s(&o, " of 3 checks");
    if (done < 3) s(&o, " (the others are not the game's own code: another mod changed them, or this is not 1.0 US)");
    SAY(o);
}

/* ---- traffic variety -----------------------------------------------------------------------------
 * The game picks the model of each new traffic car from the car models it has loaded, weighted by each model's
 * "frequency" number and nothing else, so the same common car comes up again and again. Once a second this lowers
 * the weight of every model by how many of it are already on the road and restores it as they leave. Only that one
 * number per model is touched: no game code, nothing that is saved. It runs from the call that draws the HUD. */
#define HUD_CALL 0x53E4FFu                                   /* the call to CHud::Draw in the 2D pass */
#define HUD_DRAW 0x58FAE0u
static void (__cdecl *hud_draw_before)(void);
static int traffic_told, traffic_bad;
static void traffic_tick(void)
{
    static short orig[212]; static u8 have[212]; static u32 last_ms;
    u32 now = GetTickCount();
    if (traffic_bad || now - last_ms < 1000) return;
    last_ms = now;
    if (!traffic_told) {
        /* Before the first write: is the model table the game's own? A limit adjuster may have moved it and left this
         * one stale. Every vehicle model must be an object of one class (same first word, a table inside the exe) in
         * memory that can be written. Otherwise nothing is touched, now or later. */
        u32 cls = 0, seen = 0, m[7];
        for (u32 i = 0; i < 212 && !traffic_bad; i++) {
            u32 model = rd32(0xA9B0C8 + 4 * (400 + i));
            if (!model) continue;
            if (model < 0x10000 || VirtualQuery(AT(model), m, 28) < 28 || m[4] != 0x1000 || !(m[5] & 0xCC) || (m[5] & 0x100)) { traffic_bad = 1; break; }
            u32 c = rd32(model);
            if (!cls) cls = c;
            if (c != cls || c < 0x401000 || c >= exe_top) traffic_bad = 1;
            seen++;
        }
        if (traffic_bad) { say("traffic: variety off: the game's vehicle model table is not as 1.0 US has it (a limit adjuster may have moved it); nothing was touched", 0); return; }
        if (!seen) return;                                   /* nothing loaded yet: look again next second */
    }
    u32 pool = rd32(0xB74494);                               /* vehicle pool: { objects, flags, size }, 2584 bytes each, model at +0x22 */
    if (pool < 0x10000) return;
    u32 objects = rd32(pool), flags = rd32(pool + 4), size = rd32(pool + 8);
    if (objects < 0x10000 || flags < 0x10000 || size > 4096) return;
    u8 count[212]; memset(count, 0, sizeof count);
    for (u32 k = 0; k < size; k++) {
        if ((signed char)*AT(flags + k) < 0) continue;
        u32 id = *(u16 *)AT(objects + k * 2584 + 0x22);
        if (id >= 400 && id <= 611 && count[id - 400] < 255) count[id - 400]++;
    }
    for (u32 i = 0; i < 212; i++) {                          /* model table at 0xA9B0C8; a vehicle model keeps its frequency at +0x52 */
        u32 model = rd32(0xA9B0C8 + 4 * (400 + i));
        if (model < 0x10000) continue;
        short *freq = (short *)AT(model + 0x52);
        if (!have[i]) { orig[i] = *freq; have[i] = 1; }
        if (orig[i] <= 0) continue;                          /* a model the game never picks stays that way */
        int w = orig[i] * 4 / (1 + 3 * count[i]);            /* none on the road: 4x; one: 1x; two: about half; ... */
        *freq = (short)(w < 1 ? 1 : w);
    }
    if (!traffic_told) { traffic_told = 1; say("traffic: variety is running (first pass over the cars on the road done)", 0); }
}

/* ---- streaming memory when the address space runs low --------------------------------------------
 * The limit above is a guess at what fits. Every two seconds this adds up what is still free in the address space.
 * When little is left, or no large piece is, the game's limit is pulled below what it has loaded, so that it throws
 * models and textures out as it loads the next ones; when plenty is free again the limit creeps back up to what was
 * set. It does this for whatever limit is in force, this plugin's or another mod's: with 87% of the address space
 * gone under another mod's 1535 MB there is nothing else between the game and the wall. It cannot give back room that
 * something else holds, and it sleeps while the HUD is not drawn (loading screens, menus). */
static int guard_free_mb = 400, guard_block_mb = 64;
static void address_space_free(u32 *free_mb, u32 *largest_mb)
{
    u32 m[7], at = 0x10000, fre = 0, largest = 0;            /* [3] size, [4] state: 0x10000 is free */
    while (at < address_top && VirtualQuery(AT(at), m, 28) >= 28 && m[3]) {
        if (m[4] == 0x10000) { fre += m[3] >> 10; if (m[3] > largest) largest = m[3]; }
        if (at + m[3] <= at) break;
        at += m[3];
    }
    *free_mb = fre >> 10; *largest_mb = largest >> 20;
}
static void streaming_guard(void)
{
    static u32 last_ms, told, ours, ceiling;                 /* ours: the last limit this watch wrote; ceiling: the limit as set by whoever owns it */
    u32 now = GetTickCount(), free_mb, largest_mb, limit, used;
    if (now - last_ms < 2000) return;
    last_ms = now;
    memcpy(&limit, AT(STREAM_LIMIT), 4); memcpy(&used, AT(STREAM_USED), 4);
    if (!limit) return;
    if (limit != ours) ceiling = limit;                      /* set by the game's start, by us there, or by another mod since we last looked */
    address_space_free(&free_mb, &largest_mb);
    u32 to = limit;
    if (free_mb < (u32)guard_free_mb || largest_mb < (u32)guard_block_mb) {
        u32 base = used < limit ? used : limit;              /* an eighth below what is loaded, never under 96 MB */
        to = base - base / 8;
        if (to < (96u << 20)) to = 96u << 20;
        if (to > limit) to = limit;
    } else if (limit < ceiling && free_mb > (u32)guard_free_mb * 2 && largest_mb > (u32)guard_block_mb * 2) {
        to = limit + (16u << 20) > ceiling ? ceiling : limit + (16u << 20);
    }
    if (to == limit) return;
    memcpy(AT(STREAM_LIMIT), &to, 4);
    ours = to;
    if (to < limit && told < 40) {
        told++;
        LINE(o); s(&o, "streaming: address space low ("); n(&o, free_mb); s(&o, " MB free, largest piece "); n(&o, largest_mb);
        s(&o, " MB) with "); n(&o, used >> 20); s(&o, " MB loaded; limit lowered from "); n(&o, limit >> 20); s(&o, " to "); n(&o, to >> 20); s(&o, " MB");
        if (told == 40) s(&o, " (not reported again)");
        SAY(o);
    }
}

/* ---- what is in force --------------------------------------------------------------------------
 * Written once, when the game first draws its HUD: the sizes the game really made its pools with and its streaming
 * limit. Where another mod changed a number after this plugin did, this is where it shows. */
static void report_in_force(void)
{
    static const struct { u32 at; const char *name; } pools[] = {
        { 0xB74490, "peds" }, { 0xB74494, "vehicles" }, { 0xB74498, "buildings" }, { 0xB7449C, "objects" }, { 0xB744A0, "dummies" }, { 0xB744A4, "collision models" },
        { 0xB744A8, "tasks" }, { 0xB744AC, "events" }, { 0xB7448C, "entry info" }, { 0xB74484, "links" }, { 0xB74488, "double links" } };
    {
        int any = 0;
        LINE(o); s(&o, "in force: pools:");
        for (u32 i = 0; i < sizeof pools / sizeof pools[0]; i++) {
            u32 p = rd32(pools[i].at);
            if (p < 0x10000) continue;
            s(&o, any++ ? ", " : " "); s(&o, pools[i].name); s(&o, " "); n(&o, rd32(p + 8));
        }
        SAY(o);
    }
    {
        u32 limit = rd32(STREAM_LIMIT);
        LINE(o); s(&o, "in force: streaming memory "); n(&o, limit >> 20); s(&o, " MB");
        s(&o, stream_set && limit == stream_set ? " (ours)" : stream_set ? " (changed by another mod after this plugin set it)" : " (not set by this plugin)");
        SAY(o);
    }
    {   /* how many object types each kind has defined, against the room for it */
        static const struct { u32 count_at, own; const char *what; } fixed[] = { { 0xB1F650, 212, "vehicles" }, { 0xB478F8, 278, "peds" } };
        LINE(o); s(&o, "in force: model stores:");
        for (u32 i = 0; i < sizeof fixed / sizeof fixed[0]; i++) { s(&o, i ? ", " : " "); s(&o, fixed[i].what); s(&o, " "); n(&o, rd32(fixed[i].count_at)); s(&o, "/"); n(&o, fixed[i].own); }
        for (u32 i = 0; i < sizeof stores / sizeof stores[0]; i++) {
            const struct store *st = &stores[i];
            s(&o, ", "); s(&o, st->what); s(&o, " "); n(&o, rd32(rd32(st->fn + 1)) + st->extra_n); s(&o, "/"); n(&o, st->own + (st->on ? st->extra_cap : 0));
        }
        SAY(o);
    }
    if (references_table) {
        /* The routine was pointed at our table. If its three numbers no longer agree, another mod changed some of them afterwards. */
        u32 table = rd32(0x5719b0 + 1), count = rd32(0x5719b0 + 11), last = rd32(0x5719b0 + 35);
        LINE(o);
        if (table == references_table && count == references_count && last == table + 8 * (count - 1)) { s(&o, "in force: entity reference records "); n(&o, count); s(&o, " (ours)"); }
        else if (table == references_table || last == references_table + 8 * (references_count - 1)) {
            s(&o, "in force: WARNING: another mod changed the entity reference routine after this plugin (records "); n(&o, count);
            s(&o, ") but it still uses this plugin's table. That mix can crash the game: set EntityReferences = 0 in safixes.ini");
        } else { s(&o, "in force: entity reference records "); n(&o, count); s(&o, " (another mod's; this plugin's table is unused)"); }
        SAY(o);
    }
}

static int traffic_on, guard_on;
static void __cdecl hud_hook(void)
{
    static int reported;
    hud_draw_before();
    if (!reported) { reported = 1; report_in_force(); }
    if (traffic_on) traffic_tick();
    if (guard_on) streaming_guard();
    if (drawn_room) drawn_tick();
    if (visible_room) visible_tick();
}
static void take_hud_call(u32 exe, u32 exe_end)
{
    traffic_on = setting("traffic", "Variety", 1) != 0;
    guard_free_mb = setting("streaming", "LowSpaceFreeMB", 400);
    if (guard_free_mb > 0 && guard_free_mb < 100) guard_free_mb = 100;
    if (guard_free_mb > 2000) guard_free_mb = 2000;
    guard_on = guard_free_mb > 0;
    if (!traffic_on) say("traffic: variety off (safixes.ini)", 0);
    if (!guard_on) say("streaming: low-space watch off (safixes.ini)", 0);
    if (!traffic_on && !guard_on && !drawn_room && !visible_room) return;
    /* The call must be there, going to CHud::Draw or to another plugin that took it first (which is then called in turn). */
    u32 target = HUD_CALL + 5 + rd32(HUD_CALL + 1);
    u32 rel = (u32)(uptr)hud_hook - (HUD_CALL + 5);
    const char *why = 0;
    if (*AT(HUD_CALL) != 0xE8 || (target != HUD_DRAW && target >= exe && target < exe_end)) why = "the game's HUD call is not where 1.0 US has it";
    else { hud_draw_before = (void (__cdecl *)(void))(uptr)target; if (!poke(HUD_CALL + 1, &rel, 4)) why = "Windows refused the write"; }
    if (traffic_on) { LINE(o); s(&o, why ? "traffic: variety off: " : "traffic: variety on (it reports once more when the game first draws its HUD)"); if (why) s(&o, why); SAY(o); }
    if (guard_on) {
        LINE(o);
        if (why) { s(&o, "streaming: low-space watch off: "); s(&o, why); }
        else { s(&o, "streaming: low-space watch on (the limit comes down when less than "); n(&o, (u32)guard_free_mb); s(&o, " MB of address space is free)"); }
        SAY(o);
    }
    if (why) traffic_on = guard_on = 0;
}

/* ---- crash recorder ----------------------------------------------------------------------------
 * Windows tells this handler about every fault in the process before anyone else gets it. For the kinds that end a
 * game (a bad read or write, a bad instruction, a division by zero, a stack that ran out) it writes to safixes.log
 * what Windows' Event Viewer would have said, and more: where, in which module, what was touched, the registers and
 * the trail of calls on the stack. Then it passes the fault on untouched, so the game, a crash reporter or Windows
 * deals with it exactly as before. A mod that tests memory by faulting on purpose and carrying on shows up here too:
 * such a record is followed by more log lines or by more play. Twelve records at most. */
static void hex(struct out *o, u32 v) { static const char d[] = "0123456789abcdef"; s(o, "0x"); for (int i = 28; i >= 0 && o->p < o->end; i -= 4) *o->p++ = d[(v >> i) & 15]; *o->p = 0; }
static int where(struct out *o, u32 addr)                    /* "module+0xoffset", or the bare address; 1 when it is code in a module */
{
    static char path[300];
    u32 m[7];
    if (VirtualQuery(AT(addr), m, 28) < 28 || m[4] != 0x1000 || m[6] != 0x1000000 || !m[1]) { hex(o, addr); return 0; }
    u32 len = GetModuleFileNameA(m[1], path, sizeof path - 1), from = 0;
    if (!len || len >= sizeof path) { hex(o, addr); return 0; }
    for (u32 i = 0; i < len; i++) if (path[i] == '\\' || path[i] == '/') from = i + 1;
    s(o, path + from); s(o, "+"); hex(o, addr - m[1]);
    return (m[5] & 0xF0) != 0;                               /* one of the execute protections */
}
static int crash_seen;

/* What the game's code and tables look like now against gta_sa.exe on disk: a difference is a mod's (or this plugin's) change, and a jump or
 * call in it names the module it leads to. Asked only for the stretch a crash went through, so the list stays short. */
static u8 disk_head[0x400], disk_part[0x200];
static u32 disk_file, disk_lines;
static int disk_read(u32 off, void *to, u32 len) { u32 got = 0; SetFilePointer(disk_file, (int)off, 0, 0); return ReadFile(disk_file, to, len, &got, 0) && got == len; }
static int disk_open(void)
{
    static char path[300];
    u32 len = GetModuleFileNameA(0x400000, path, sizeof path - 1);
    if (!len || len >= sizeof path - 1) return 0;
    path[len] = 0;
    disk_file = CreateFileA(path, 0x80000000u, 3, 0, 3, 0x80, 0);
    if (!disk_file || disk_file == 0xffffffffu) { disk_file = 0; return 0; }
    if (!disk_read(0, disk_head, sizeof disk_head)) { CloseHandle(disk_file); disk_file = 0; return 0; }
    return 1;
}
static u32 disk_offset(u32 va, u32 len)                      /* where the file keeps these bytes of the loaded game; 0 when it does not */
{
    u32 pe; memcpy(&pe, disk_head + 0x3c, 4);
    if (pe > sizeof disk_head - 0x100) return 0;
    u32 count = disk_head[pe + 6], at = pe + 24 + (disk_head[pe + 20] | disk_head[pe + 21] << 8);
    for (u32 i = 0; i < count && at + 40 <= sizeof disk_head; i++, at += 40) {
        u32 rva, raw_size, raw; memcpy(&rva, disk_head + at + 12, 4); memcpy(&raw_size, disk_head + at + 16, 4); memcpy(&raw, disk_head + at + 20, 4);
        if (va - 0x400000 >= rva && va - 0x400000 + len <= rva + raw_size) return raw + (va - 0x400000 - rva);
    }
    return 0;
}
static void disk_compare(u32 va, u32 len)
{
    while (len && disk_file && disk_lines < 14) {
        u32 cnt = len < sizeof disk_part ? len : sizeof disk_part, off = disk_offset(va, cnt);
        if (!off || !disk_read(off, disk_part, cnt)) return;
        const u8 *now = AT(va);
        for (u32 i = 0; i < cnt && disk_lines < 14; i++) {
            if (now[i] == disk_part[i]) continue;
            u32 end = i + 1, last = i;                           /* one change: differing bytes no more than three equal ones apart */
            for (; end < cnt && end - last <= 3; end++) if (now[end] != disk_part[end]) last = end;
            u32 size = last - i + 1, op = i;
            if (i && (now[i - 1] == 0xe8 || now[i - 1] == 0xe9) && now[i] != 0xe8 && now[i] != 0xe9) op = i - 1;   /* only the target was changed */
            LINE(o); s(&o, "CRASH: the game at "); hex(&o, va + i); s(&o, " is not what gta_sa.exe holds ("); n(&o, size); s(&o, " bytes):");
            for (u32 k = 0; k < size && k < 8; k++) { static const char d[] = "0123456789abcdef"; char t[4] = { ' ', d[now[i + k] >> 4], d[now[i + k] & 15], 0 }; s(&o, t); }
            if ((now[op] == 0xe8 || now[op] == 0xe9) && op + 5 <= cnt) { u32 rel; memcpy(&rel, now + op + 1, 4); s(&o, now[op] == 0xe8 ? ", a call to " : ", a jump to "); where(&o, va + op + 5 + rel); }
            else if (size <= 4 && !((va + i) & 3) && i + 4 <= cnt) { u32 v; memcpy(&v, now + (i & ~3u), 4); s(&o, ", as an address: "); where(&o, v); }
            SAY(o); disk_lines++;
            i = last;
        }
        va += cnt; len -= cnt;
    }
}
static u32 near[3], model_table;
/* ImVehFt 2.1.1 (the build whose emergency-light loop is at +0x57d3): its .eml files list the flashing lights of a model, and it expects
 * that model to carry a "light_em" part for every one of them, as the vehicle models made for the mod do. For any other model of that id
 * (the game's own, or an HD replacement) the entries keep a null pointer, and the loop reads through it as soon as such a vehicle's siren
 * is on: ImVehFt.asi+0x57fb reading 2, or +0x5804. That one light is left out and the loop goes on with the next. The same guard as in
 * gta_sa-linux, with the same check of the bytes around it. Returns 1 when the fault was this one and has been dealt with. */
static int lights_on, recorder_on;
static int imvehft_light_guard(const u32 *rec, u32 *ctx)
{
    static const u8 sig[] = { 0x8b,0x50,0x0c, 0x88,0x58,0x08, 0x8a,0x52,0x02, 0x88,0x50,0x09, 0x8b,0x70,0x0c, 0x38,0x5e,0x03 };
    static int told;
    u8 *c = (u8 *)ctx;
    u32 ip = rec[3], off = ip & 0xffff, base = ip - off, edx, esi, q[7];
    if (rec[0] != 0xC0000005u || !ctx || (off != 0x57fb && off != 0x5804)) return 0;
    memcpy(&edx, c + 0xA8, 4); memcpy(&esi, c + 0xA0, 4);
    if (off == 0x57fb ? edx != 0 : esi != 0) return 0;
    if (VirtualQuery(AT(ip), q, 28) < 28 || q[4] != 0x1000 || q[6] != 0x1000000 || q[1] != base || q[0] + q[3] < base + 0x5858) return 0;   /* code of a module that starts there */
    for (u32 i = 0; i < sizeof sig; i++) if (*AT(base + 0x57f5 + i) != sig[i]) return 0;
    const u8 *next = AT(base + 0x5848);
    if (next[0] != 0x8b || next[1] != 0x15 || next[6] != 0x33 || next[7] != 0xdb || next[8] != 0x42) return 0;
    u32 to = base + 0x5848;                                  /* "mov edx, [light counter] / xor ebx, ebx / inc edx": on to the next light */
    memcpy(c + 0xB8, &to, 4);
    if (!told) { told = 1; say("ImVehFt: a vehicle with its siren on has no \"light_em\" parts for the lights its .eml file lists (the model is not one made for ImVehFt). "
                               "Those lights are left out instead of crashing the game; removing that model's .eml from ImVehFt\\eml stops this message", 0); }
    return 1;
}
/* The same build, its routine for each material of a vehicle being prepared for drawing (+0x76f0). It works out the address of its own
 * record for "the vehicle now being drawn", which it noted earlier, and at +0x7986 reads a flag in it. When that vehicle is gone by then
 * (blown up and removed while another one is being built, as a mission does) the record's address comes out as null. The flag only chooses
 * extra treatment for certain materials: take the "flag is off" way, which is where the instruction's own branch leads. As in gta_sa-linux. */
static int imvehft_record_guard(const u32 *rec, u32 *ctx)
{
    static const u8 sig[] = { 0x8b,0x45,0xf8, 0x80,0x78,0x20,0x00, 0x0f,0x84,0x9d,0x00,0x00,0x00 };
    static int told;
    u8 *c = (u8 *)ctx;
    u32 ip = rec[3], off = ip & 0xffff, base = ip - off, eax, q[7];
    if (rec[0] != 0xC0000005u || !ctx || off != 0x7986) return 0;
    memcpy(&eax, c + 0xB0, 4);
    if (eax != 0) return 0;
    if (VirtualQuery(AT(ip), q, 28) < 28 || q[4] != 0x1000 || q[6] != 0x1000000 || q[1] != base || q[0] + q[3] < base + 0x7a30) return 0;
    for (u32 i = 0; i < sizeof sig; i++) if (*AT(base + 0x7983 + i) != sig[i]) return 0;
    u32 to = base + 0x7a2d;
    memcpy(c + 0xB8, &to, 4);
    if (!told) { told = 1; say("ImVehFt: it had no record for the vehicle it believed was being drawn (that vehicle is gone); its extra material treatment "
                               "is left out for this one instead of crashing the game", 0); }
    return 1;
}
static int __stdcall on_fault(u32 **info)
{
    const u32 *rec = info[0], *ctx = info[1];
    u32 code = rec[0];
    if (lights_on && (imvehft_light_guard(rec, info[1]) || imvehft_record_guard(rec, info[1]))) return -1;   /* -1: go on where the registers now point */
    if (!recorder_on) return 0;
    const char *kind = code == 0xC0000005u ? "bad memory access" : code == 0xC00000FDu ? "stack ran out" : code == 0xC000001Du ? "bad instruction" :
                       code == 0xC0000094u ? "division by zero" : code == 0xC0000096u ? "instruction not allowed" : code == 0xC0000006u ? "a file's page could not be read" :
                       code == 0xC0000409u ? "stack check failed" : code == 0xC0000374u ? "heap damaged" : 0;
    if (!kind || crash_seen >= 12) return 0;                 /* 0: keep looking for a handler, as if this one were not here */
    crash_seen++;
    {   LINE(o); s(&o, "CRASH: "); s(&o, kind); s(&o, " ("); hex(&o, code); s(&o, ") at "); where(&o, rec[3]);
        if (code == 0xC0000005u && rec[4] >= 2) { s(&o, rec[5] == 1 ? ", writing " : rec[5] == 8 ? ", running " : ", reading "); hex(&o, rec[6]); }
        s(&o, ", thread "); n(&o, GetCurrentThreadId()); SAY(o); }
    if (code == 0xC00000FDu || !ctx) return 0;               /* with the stack gone, say no more */
    const u8 *c = (const u8 *)ctx;
#define REG(off) (*(const u32 *)(c + (off)))
    {   LINE(o); s(&o, "CRASH: eax "); hex(&o, REG(0xB0)); s(&o, " ebx "); hex(&o, REG(0xA4)); s(&o, " ecx "); hex(&o, REG(0xAC)); s(&o, " edx "); hex(&o, REG(0xA8));
        s(&o, " esi "); hex(&o, REG(0xA0)); s(&o, " edi "); hex(&o, REG(0x9C)); s(&o, " ebp "); hex(&o, REG(0xB4)); s(&o, " esp "); hex(&o, REG(0xC4)); SAY(o); }
    {   /* the trail: every word on the stack that points into a module's code, nearest first. Some are stale leftovers, most are the callers. */
        u32 sp = REG(0xC4) & ~3u, m[7], found = 0;
        near[0] = near[1] = near[2] = 0;
        if (VirtualQuery(AT(sp), m, 28) >= 28 && m[4] == 0x1000 && !(m[5] & 0x101)) {
            u32 end = m[0] + m[3]; if (end - sp > 4096 * 4) end = sp + 4096 * 4;
            LINE(o); s(&o, "CRASH: called from");
            for (u32 at = sp; at + 4 <= end && found < 14 && o.p + 48 < o.end; at += 4) {
                u32 v = rd32(at), q[7];
                if (v < 0x10000 || VirtualQuery(AT(v), q, 28) < 28 || q[4] != 0x1000 || q[6] != 0x1000000 || !(q[5] & 0xF0)) continue;
                if (found < 3 && v >= 0x401000 && v < exe_top) near[found] = v;
                s(&o, found++ ? ", " : " "); where(&o, v);
            }
            if (found) SAY(o);
        }
    }
    {   /* code outside every module (made at run time by a mod's hook): its bytes are the only way to tell whose it is */
        u32 ip = rec[3], q[7];
        if (VirtualQuery(AT(ip), q, 28) >= 28 && q[4] == 0x1000 && q[6] != 0x1000000 && !(q[5] & 0x101) && q[0] + q[3] - ip >= 24 && ip - q[0] >= 16) {
            LINE(o); s(&o, "CRASH: that code is in no module (memory block from "); hex(&o, q[1]); s(&o, "). Bytes from 16 before it:");
            for (u32 i = 0; i < 40; i++) { static const char d[] = "0123456789abcdef"; u8 v = *(const u8 *)AT(ip - 16 + i); char t[3] = { d[v >> 4], d[v & 15], 0 }; s(&o, i == 16 ? " | " : " "); s(&o, t); }
            SAY(o);
        }
    }
    {   /* a register that holds a model's record: say which model, and whether its data is in memory (a model used before it is loaded is a classic) */
        static const u16 regs[] = { 0xA4, 0xA0, 0xAC, 0xB4, 0x9C, 0xB0 }; u32 told_rec = 0; model_table = 0;
        for (u32 r = 0; r < 6; r++) {
            u32 v = REG(regs[r]); if (v < 0x10000 || v == told_rec) continue;
            for (u32 id = 0; id < 20000; id++) if (rd32(0xA9B0C8 + id * 4) == v) {
                u32 q[7]; told_rec = v;
                if (VirtualQuery(AT(v), q, 28) < 28 || q[4] != 0x1000 || (q[5] & 0x101)) break;
                LINE(o); s(&o, "CRASH: a register holds the record of model "); n(&o, id); s(&o, "; its data in memory: "); s(&o, rd32(v + 0x1C) ? "yes" : "NO (nothing loaded for it)");
                s(&o, ", load state "); n(&o, *(const u8 *)AT(0x8E4CC0 + id * 20 + 0x10)); s(&o, " (1 is loaded)"); SAY(o);
                model_table = rd32(v); break;
            }
        }
    }
    if (crash_seen <= 3 && disk_open()) {                     /* which mods changed the code this went through */
        disk_lines = 0;
        if (model_table) {
            if (model_table < 0x401000 || model_table >= exe_top || !disk_offset(model_table, 64)) { LINE(o); s(&o, "CRASH: that model's record has a table of routines that is not the game's: "); where(&o, model_table); SAY(o); }
            else { disk_compare(model_table, 64); disk_compare(0x4C4000, 0x6000); }   /* the table, then all the code that handles model records */
        }
        for (u32 i = 0; i < 3; i++) if (near[i] >= 0x401100) disk_compare(near[i] - 0x100, 0x200);
        { LINE(o); s(&o, "CRASH: "); n(&o, disk_lines); s(&o, disk_lines >= 14 ? " or more changes" : disk_lines == 1 ? " change" : " changes"); s(&o, " found in the game's code around this, against gta_sa.exe on disk"); SAY(o); }
        CloseHandle(disk_file); disk_file = 0;
    }
#undef REG
    say("CRASH: passed on unchanged. If nothing follows, that was the end; lines after this mean something caught it and the game went on.", 0);
    return 0;
}
static void record_crashes(void)
{
    recorder_on = setting("log", "Crashes", 1) != 0;
    lights_on = setting("imvehft", "LightGuard", 1) != 0;
    if (!recorder_on) say("crash recorder off (safixes.ini)", 0);
    if (!lights_on) say("ImVehFt: guards off (safixes.ini)", 0);
    if (!recorder_on && !lights_on) return;
    /* looked up by name, so that a system without it still loads the plugin */
    u32 (__stdcall *add)(u32, void *) = (u32 (__stdcall *)(u32, void *))(uptr)GetProcAddress(GetModuleHandleA("kernel32.dll"), "AddVectoredExceptionHandler");
    if (add && add(1, (void *)on_fault)) {
        if (recorder_on) say("crash recorder on (a fault is written here, then passed on unchanged)", 0);
        if (lights_on) say("ImVehFt: guards on (a siren light whose model part is missing, and a vehicle that is gone while its materials are prepared, no longer crash; they act only on ImVehFt 2.1.1's own code)", 0);
    }
    else say("crash recorder and ImVehFt light guard off: this system does not offer the handler", 0);
}

/* ---- a door the game does not know ------------------------------------------------------------------
 * The routine that works out where a ped stands at a car's door (0x64e740) turns the door's number into 0, 1 or 2 for the car's table of
 * door positions: 8 and 10 give 0, 9 and 11 give 1, 18 gives 2. For any other number ("mov eax,[esp+0x48]" at 0x64e7d1) it takes whatever
 * lies in a slot it has just filled with a distance from the car's handling data, a decimal number such as 0.36, and uses those bits as
 * the index: a read a billion entries past the table (seen: gta_sa.exe+0x2e3d17 reading 0xf165a518, door -1, after hours of co-op).
 * Such a door gets entry 0, the driver's side, which is what the game itself reads when that distance happens to be zero. */
static void door_guard(void)
{
    static const u8 was[] = { 0x8b, 0x44, 0x24, 0x48, 0x0f, 0xb6, 0x89, 0xde }, now[] = { 0x33, 0xc0, 0x90, 0x90 };
    if (!setting("doors", "UnknownDoorGuard", 1)) { say("doors: guard for an unknown door number off (safixes.ini)", 0); return; }
    for (u32 i = 0; i < sizeof was; i++) if (*AT(0x64e7d1 + i) != was[i]) { say("doors: guard left out: the game's own code is not there (another mod changed it, or this is not 1.0 US)", 0); return; }
    say(poke(0x64e7d1, now, 4) ? "doors: a door number the game does not know now uses the driver's side position instead of a wild read"
                               : "doors: guard NOT set: Windows refused the write", 0);
}

/* ---- start ------------------------------------------------------------------------------------ */
int __stdcall DllMain(u32 self, u32 reason, void *reserved)
{
    /* 0: the plugin is being unloaded. With "reserved" set that is the process ending through ExitProcess: the game closing, or a mod or crash
     * reporter ending it. A process that is killed outright, or dies in a crash nobody caught, never gets here. */
    if (reason == 0 && reserved && dir_len) say(crash_seen ? "the process is ending through ExitProcess, after the fault above" : "the process is ending through ExitProcess (the game closed, or something ended it on purpose)", 0);
    if (reason != 1) return 1;
    u32 len = GetModuleFileNameA(self, dir, 520);
    if (len && len < 520) {
        while (len && dir[len - 1] != '.' && dir[len - 1] != '\\' && dir[len - 1] != '/') len--;
        if (len && dir[len - 1] == '.') { dir_len = len; memcpy(ini, dir, len); memcpy(ini + len, "ini", 4); }
    }
    cfg_log = setting("log", "Write", 1);
    say("safixes: gta_sa-linux's fixes for San Andreas 1.0 US on Windows (build 15: a door the game does not know)", 1);

    u32 exe = GetModuleHandleA(0);
    if (exe != 0x400000 || *(u16 *)AT(exe) != 0x5a4d || rd32(exe + rd32(exe + 0x3c)) != 0x4550 || rd32(exe + rd32(exe + 0x3c) + 0x50) < 0x800000) {
        say("this is not San Andreas 1.0 (wrong place or size in memory); nothing was changed", 0); return 1;
    }
    u32 pe = exe + rd32(exe + 0x3c), exe_end = exe + rd32(pe + 0x50);
    exe_top = exe_end;
    if (GetProcAddress(GetModuleHandleA("kernel32.dll"), "sa_loader_memstats")) {
        say("this is gta_sa-linux, which does all of this itself; nothing was changed. The plugin is for Windows.", 0); return 1;
    }
    {
        u32 si[9]; memset(si, 0, sizeof si);
        GetSystemInfo(si);                                   /* [3] is the highest address a program may use */
        address_top = si[3] ? si[3] : 0x7ffeffffu;
        address_space_mb = (address_top >> 20) + 1;
        int flag = (*(u16 *)AT(pe + 22) & 0x20) != 0;
        LINE(o); s(&o, "address space: "); n(&o, address_space_mb); s(&o, " MB; large-address flag in the exe: "); s(&o, flag ? "set" : "NOT set");
        if (address_space_mb < 2100) s(&o, flag ? " (Windows still gives 2 GB: a 32-bit Windows needs its own switch for more)" : " (run set-laa.bat to give the game 4 GB)");
        SAY(o);
    }
    record_crashes();
    raise_limits();
    raise_drawn();
    raise_visible();
    widen_stores(exe_end);
    raise_references();
    raise_streaming();
    radio_menu_guard();
    door_guard();
    take_hud_call(exe, exe_end);
    say("done", 0);
    return 1;
}
