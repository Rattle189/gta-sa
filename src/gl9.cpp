/* gl9.cpp: a Direct3D 9 that draws with OpenGL 3.3 core, for graphics cards without a usable
 * Vulkan. It implements the same C++ interfaces as DXVK's library (from the public d3d9.h), so
 * the 32/64-bit bridge in dx9.cpp drives either one without knowing which.
 *
 * Conventions
 *  - Everything is drawn into textures through one framebuffer object, with row 0 of a texture
 *    being the top row as in Direct3D. Seen from OpenGL the picture is therefore upside down; the
 *    vertex stage negates y, and Present flips while copying to the window.
 *  - Direct3D's clip space has z in 0..w and its pixel centres on whole numbers; the vertex stage
 *    converts both (see VS_TAIL).
 *  - The fixed-function pipeline (lights, fog, texture stages) becomes a generated GLSL program
 *    per combination of the states that change the code; the values travel as uniforms. */
#include "loader.h"
#include <SDL3/SDL.h>
#include <d3d9.h>
#include <GL/glcorearb.h>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#ifndef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif
#ifndef GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#endif

/* ---- OpenGL entry points, fetched from the context ------------------------------------------ */
#define GL_FUNCS(X) \
    X(ActiveTexture, ACTIVETEXTURE) X(AttachShader, ATTACHSHADER) X(BindBuffer, BINDBUFFER) X(BindFramebuffer, BINDFRAMEBUFFER) \
    X(BindRenderbuffer, BINDRENDERBUFFER) X(BindSampler, BINDSAMPLER) X(BindTexture, BINDTEXTURE) X(BindVertexArray, BINDVERTEXARRAY) \
    X(BlendColor, BLENDCOLOR) X(BlendEquation, BLENDEQUATION) X(BlendFunc, BLENDFUNC) X(BlendFuncSeparate, BLENDFUNCSEPARATE) \
    X(BlitFramebuffer, BLITFRAMEBUFFER) X(BufferData, BUFFERDATA) X(BufferSubData, BUFFERSUBDATA) X(CheckFramebufferStatus, CHECKFRAMEBUFFERSTATUS) \
    X(Clear, CLEAR) X(ClearColor, CLEARCOLOR) X(ClearDepth, CLEARDEPTH) X(ClearStencil, CLEARSTENCIL) X(ColorMask, COLORMASK) \
    X(CompileShader, COMPILESHADER) X(CompressedTexImage2D, COMPRESSEDTEXIMAGE2D) X(CreateProgram, CREATEPROGRAM) X(CreateShader, CREATESHADER) \
    X(CullFace, CULLFACE) X(DeleteBuffers, DELETEBUFFERS) X(DeleteProgram, DELETEPROGRAM) X(DeleteRenderbuffers, DELETERENDERBUFFERS) \
    X(DeleteShader, DELETESHADER) X(DeleteTextures, DELETETEXTURES) X(DepthFunc, DEPTHFUNC) X(DepthMask, DEPTHMASK) X(DepthRange, DEPTHRANGE) \
    X(Disable, DISABLE) X(DisableVertexAttribArray, DISABLEVERTEXATTRIBARRAY) X(DrawArrays, DRAWARRAYS) X(DrawElementsBaseVertex, DRAWELEMENTSBASEVERTEX) \
    X(Enable, ENABLE) X(EnableVertexAttribArray, ENABLEVERTEXATTRIBARRAY) X(FramebufferRenderbuffer, FRAMEBUFFERRENDERBUFFER) \
    X(FramebufferTexture2D, FRAMEBUFFERTEXTURE2D) X(FrontFace, FRONTFACE) X(GenBuffers, GENBUFFERS) X(GenFramebuffers, GENFRAMEBUFFERS) \
    X(GenRenderbuffers, GENRENDERBUFFERS) X(GenSamplers, GENSAMPLERS) X(GenTextures, GENTEXTURES) X(GenVertexArrays, GENVERTEXARRAYS) \
    X(GetError, GETERROR) X(GetProgramInfoLog, GETPROGRAMINFOLOG) X(GetProgramiv, GETPROGRAMIV) X(GetShaderInfoLog, GETSHADERINFOLOG) \
    X(GetShaderiv, GETSHADERIV) X(GetString, GETSTRING) X(GetUniformLocation, GETUNIFORMLOCATION) X(LinkProgram, LINKPROGRAM) \
    X(PixelStorei, PIXELSTOREI) X(PolygonMode, POLYGONMODE) X(PolygonOffset, POLYGONOFFSET) X(ReadPixels, READPIXELS) \
    X(RenderbufferStorage, RENDERBUFFERSTORAGE) X(SamplerParameterf, SAMPLERPARAMETERF) X(SamplerParameterfv, SAMPLERPARAMETERFV) \
    X(SamplerParameteri, SAMPLERPARAMETERI) X(Scissor, SCISSOR) X(ShaderSource, SHADERSOURCE) X(StencilFunc, STENCILFUNC) \
    X(StencilMask, STENCILMASK) X(StencilOp, STENCILOP) X(TexImage2D, TEXIMAGE2D) X(TexParameteri, TEXPARAMETERI) \
    X(TexParameteriv, TEXPARAMETERIV) X(TexSubImage2D, TEXSUBIMAGE2D) X(Uniform1f, UNIFORM1F) X(Uniform1i, UNIFORM1I) \
    X(Uniform3fv, UNIFORM3FV) X(Uniform4f, UNIFORM4F) X(Uniform4fv, UNIFORM4FV) X(UniformMatrix4fv, UNIFORMMATRIX4FV) \
    X(UseProgram, USEPROGRAM) X(VertexAttrib4f, VERTEXATTRIB4F) X(VertexAttribPointer, VERTEXATTRIBPOINTER) X(Viewport, VIEWPORT) \
    X(GetFloatv, GETFLOATV) X(BindAttribLocation, BINDATTRIBLOCATION) X(ReadBuffer, READBUFFER) X(DrawBuffer, DRAWBUFFER) X(Finish, FINISH) \
    X(GetIntegerv, GETINTEGERV) X(RenderbufferStorageMultisample, RENDERBUFFERSTORAGEMULTISAMPLE)
#define X(name, upper) static PFNGL##upper##PROC gl##name;
GL_FUNCS(X)
#undef X
static bool load_gl()
{
    bool ok = true;
#define X(name, upper) if (!(gl##name = (PFNGL##upper##PROC)SDL_GL_GetProcAddress("gl" #name))) { LOG("OpenGL: gl" #name " is missing"); ok = false; }
    GL_FUNCS(X)
#undef X
    return ok;
}

static HRESULT gl9_todo(const char *what, HRESULT r)
{
    static std::map<std::string, int> seen;
    if (!seen[what]++) LOG("OpenGL renderer: %s is not written yet (%s)", what, r == D3D_OK ? "accepted and ignored" : "refused");
    return r;
}
#include "gl9_stubs.inc"

/* ---- formats -------------------------------------------------------------------------------- */
struct Format { GLenum internal, format, type; int bytes; int block; const GLint *swizzle; };   /* block: bytes per 4x4 block if compressed */
static const GLint SW_A[4] = { GL_ZERO, GL_ZERO, GL_ZERO, GL_RED }, SW_L[4] = { GL_RED, GL_RED, GL_RED, GL_ONE }, SW_LA[4] = { GL_RED, GL_RED, GL_RED, GL_GREEN };
static bool format_of(D3DFORMAT f, Format *o)
{
    switch ((unsigned)f) {
    case D3DFMT_A8R8G8B8: *o = { GL_RGBA8, GL_BGRA, GL_UNSIGNED_BYTE, 4, 0, nullptr }; return true;
    case D3DFMT_X8R8G8B8: *o = { GL_RGB8, GL_BGRA, GL_UNSIGNED_BYTE, 4, 0, nullptr }; return true;
    case D3DFMT_R5G6B5: *o = { GL_RGB8, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 2, 0, nullptr }; return true;
    case D3DFMT_X1R5G5B5: *o = { GL_RGB5, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, 2, 0, nullptr }; return true;
    case D3DFMT_A1R5G5B5: *o = { GL_RGB5_A1, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, 2, 0, nullptr }; return true;
    case D3DFMT_A4R4G4B4: *o = { GL_RGBA4, GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV, 2, 0, nullptr }; return true;
    case D3DFMT_A8: *o = { GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1, 0, SW_A }; return true;
    case D3DFMT_L8: *o = { GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1, 0, SW_L }; return true;
    case D3DFMT_A8L8: *o = { GL_RG8, GL_RG, GL_UNSIGNED_BYTE, 2, 0, SW_LA }; return true;
    case D3DFMT_DXT1: *o = { GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 0, 0, 0, 8, nullptr }; return true;
    case D3DFMT_DXT2: case D3DFMT_DXT3: *o = { GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, 0, 0, 0, 16, nullptr }; return true;
    case D3DFMT_DXT4: case D3DFMT_DXT5: *o = { GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 0, 0, 0, 16, nullptr }; return true;
    }
    return false;
}
static bool depth_format(D3DFORMAT f) { return f == D3DFMT_D16 || f == D3DFMT_D24S8 || f == D3DFMT_D24X8 || f == D3DFMT_D32 || f == D3DFMT_D24X4S4 || f == D3DFMT_D15S1; }
static UINT level_pitch(const Format &f, UINT w) { return f.block ? ((w + 3) / 4) * f.block : w * f.bytes; }
static size_t level_size(const Format &f, UINT w, UINT h) { return f.block ? (size_t)((w + 3) / 4) * ((h + 3) / 4) * f.block : (size_t)w * h * f.bytes; }

struct Device;
static Device *the_device;
static void gl9_forget_texture(GLuint name);                /* a deleted name may be handed out again: drop it from the cache */
static void gl9_forget_buffers();

/* ---- surfaces and textures ------------------------------------------------------------------ */
struct Texture;
struct Surface : StubIDirect3DSurface9 {
    enum Kind { LEVEL, TARGET, DEPTH, MEMORY } kind;
    Texture *parent = nullptr; UINT level = 0;              /* LEVEL: a mip level of a texture */
    GLuint tex = 0, rbo = 0;                                /* TARGET: its own texture; DEPTH: a renderbuffer */
    UINT w = 0, h = 0; D3DFORMAT fmt = D3DFMT_UNKNOWN; DWORD usage = 0; D3DPOOL pool = D3DPOOL_DEFAULT;
    std::vector<uint8_t> mem; RECT locked{}; bool lock_ro = false;
    Surface(Kind k) : kind(k) {}
    ~Surface() override { if (tex) { gl9_forget_texture(tex); glDeleteTextures(1, &tex); } if (rbo) glDeleteRenderbuffers(1, &rbo); }
    ULONG AddRef() override;
    ULONG Release() override;
    HRESULT GetDesc(D3DSURFACE_DESC *d) override
    {
        d->Format = fmt; d->Type = D3DRTYPE_SURFACE; d->Usage = usage; d->Pool = pool;
        d->MultiSampleType = D3DMULTISAMPLE_NONE; d->MultiSampleQuality = 0; d->Width = w; d->Height = h;
        return D3D_OK;
    }
    HRESULT GetDevice(IDirect3DDevice9 **d) override;
    HRESULT GetContainer(REFIID, void **out) override;
    D3DRESOURCETYPE GetType() override { return D3DRTYPE_SURFACE; }
    HRESULT LockRect(D3DLOCKED_RECT *lr, const RECT *rc, DWORD flags) override;
    HRESULT UnlockRect() override;
    GLuint gl_texture() const;
    GLint gl_level() const { return kind == LEVEL ? (GLint)level : 0; }
};

struct Texture : StubIDirect3DTexture9 {
    GLuint tex = 0; UINT w, h, levels; D3DFORMAT fmt; DWORD usage; D3DPOOL pool; Format gf{};
    std::vector<Surface *> surf; bool autogen = false;
    Texture(UINT w_, UINT h_, UINT levels_, DWORD usage_, D3DFORMAT fmt_, D3DPOOL pool_) : w(w_), h(h_), levels(levels_), fmt(fmt_), usage(usage_), pool(pool_)
    {
        format_of(fmt, &gf);
        if (!levels) { levels = 1; for (UINT m = w > h ? w : h; m > 1; m >>= 1) levels++; }
        glGenTextures(1, &tex);
        glActiveTexture(GL_TEXTURE0 + 15); glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
        if (gf.swizzle) glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, gf.swizzle);
        for (UINT l = 0; l < levels; l++) {
            UINT lw = w >> l ? w >> l : 1, lh = h >> l ? h >> l : 1;
            Surface *s = new Surface(Surface::LEVEL);
            s->parent = this; s->level = l; s->w = lw; s->h = lh; s->fmt = fmt; s->usage = usage; s->pool = pool;
            surf.push_back(s);
            if (gf.block) { std::vector<uint8_t> zero(level_size(gf, lw, lh)); glCompressedTexImage2D(GL_TEXTURE_2D, l, gf.internal, lw, lh, 0, (GLsizei)zero.size(), zero.data()); }
            else glTexImage2D(GL_TEXTURE_2D, l, gf.internal, lw, lh, 0, gf.format, gf.type, nullptr);
        }
    }
    ~Texture() override { for (Surface *s : surf) delete s; gl9_forget_texture(tex); glDeleteTextures(1, &tex); }
    HRESULT GetDevice(IDirect3DDevice9 **d) override;
    D3DRESOURCETYPE GetType() override { return D3DRTYPE_TEXTURE; }
    DWORD GetLevelCount() override { return levels; }
    DWORD SetLOD(DWORD) override { return 0; }
    DWORD GetLOD() override { return 0; }
    HRESULT SetAutoGenFilterType(D3DTEXTUREFILTERTYPE) override { return D3D_OK; }
    void GenerateMipSubLevels() override { }
    void PreLoad() override { }
    HRESULT GetLevelDesc(UINT l, D3DSURFACE_DESC *d) override { return l < levels ? surf[l]->GetDesc(d) : D3DERR_INVALIDCALL; }
    HRESULT GetSurfaceLevel(UINT l, IDirect3DSurface9 **out) override { if (l >= levels) return D3DERR_INVALIDCALL; AddRef(); *out = surf[l]; return D3D_OK; }
    HRESULT LockRect(UINT l, D3DLOCKED_RECT *lr, const RECT *rc, DWORD flags) override { return l < levels ? surf[l]->LockRect(lr, rc, flags) : D3DERR_INVALIDCALL; }
    HRESULT UnlockRect(UINT l) override { return l < levels ? surf[l]->UnlockRect() : D3DERR_INVALIDCALL; }
    HRESULT AddDirtyRect(const RECT *) override { return D3D_OK; }
};

ULONG Surface::AddRef() { return parent ? parent->AddRef() : ++refs; }
ULONG Surface::Release() { if (parent) return parent->Release(); ULONG r = --refs; if (!r) delete this; return r; }
GLuint Surface::gl_texture() const { return kind == LEVEL ? parent->tex : tex; }
HRESULT Surface::GetContainer(REFIID, void **out) { if (!parent) return E_NOINTERFACE; parent->AddRef(); *out = parent; return S_OK; }
HRESULT Surface::LockRect(D3DLOCKED_RECT *lr, const RECT *rc, DWORD flags)
{
    Format f;
    if (kind == DEPTH || !format_of(fmt, &f)) return D3DERR_INVALIDCALL;
    if (mem.empty()) {
        mem.resize(level_size(f, w, h));
        if (kind == TARGET && !f.block) {                    /* a render target or the back buffer: fetch what was drawn */
            extern void gl9_read_target(Surface *s, void *dst);
            gl9_read_target(this, mem.data());
        }
    }
    locked = rc ? *rc : RECT{ 0, 0, (LONG)w, (LONG)h }; lock_ro = (flags & D3DLOCK_READONLY) != 0;
    lr->Pitch = level_pitch(f, w);
    lr->pBits = mem.data() + (f.block ? (size_t)(locked.top / 4) * lr->Pitch + (size_t)(locked.left / 4) * f.block
                                      : (size_t)locked.top * lr->Pitch + (size_t)locked.left * f.bytes);
    return D3D_OK;
}
HRESULT Surface::UnlockRect()
{
    Format f;
    if (mem.empty() || !format_of(fmt, &f)) return D3D_OK;
    if (!lock_ro && kind != MEMORY) {
        glActiveTexture(GL_TEXTURE0 + 15); glBindTexture(GL_TEXTURE_2D, gl_texture());
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        if (f.block) glCompressedTexImage2D(GL_TEXTURE_2D, gl_level(), f.internal, w, h, 0, (GLsizei)mem.size(), mem.data());
        else glTexSubImage2D(GL_TEXTURE_2D, gl_level(), 0, 0, w, h, f.format, f.type, mem.data());
    }
    if (kind == TARGET || (pool == D3DPOOL_DEFAULT && kind == LEVEL && (usage & D3DUSAGE_DYNAMIC))) { }   /* keep: locked again soon */
    if (kind == TARGET) { mem.clear(); mem.shrink_to_fit(); }
    return D3D_OK;
}

/* ---- vertex and index buffers --------------------------------------------------------------- */
struct VertexBuffer : StubIDirect3DVertexBuffer9 {
    GLuint buf = 0; std::vector<uint8_t> mem; UINT size; DWORD usage, fvf; D3DPOOL pool; UINT lo = 0, hi = 0; int locks = 0;
    VertexBuffer(UINT size_, DWORD usage_, DWORD fvf_, D3DPOOL pool_) : mem(size_), size(size_), usage(usage_), fvf(fvf_), pool(pool_)
    {
        glGenBuffers(1, &buf); glBindBuffer(GL_ARRAY_BUFFER, buf);
        glBufferData(GL_ARRAY_BUFFER, size, nullptr, (usage & D3DUSAGE_DYNAMIC) ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW);
    }
    ~VertexBuffer() override { gl9_forget_buffers(); glDeleteBuffers(1, &buf); }
    HRESULT GetDevice(IDirect3DDevice9 **d) override;
    D3DRESOURCETYPE GetType() override { return D3DRTYPE_VERTEXBUFFER; }
    HRESULT Lock(UINT off, UINT len, void **data, DWORD flags) override
    {
        if (off > size) return D3DERR_INVALIDCALL;
        if (!len || off + len > size) len = size - off;
        if (!(flags & D3DLOCK_READONLY)) { if (!locks || off < lo) lo = locks && lo < off ? lo : off; if (off + len > hi || !locks) hi = off + len > hi || !locks ? off + len : hi; locks++; }
        *data = mem.data() + off;
        return D3D_OK;
    }
    HRESULT Unlock() override
    {
        if (locks) {
            glBindBuffer(GL_ARRAY_BUFFER, buf);
            if (lo == 0 && hi == size) glBufferData(GL_ARRAY_BUFFER, size, mem.data(), (usage & D3DUSAGE_DYNAMIC) ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW);
            else glBufferSubData(GL_ARRAY_BUFFER, lo, hi - lo, mem.data() + lo);
            locks = 0; lo = hi = 0;
        }
        return D3D_OK;
    }
    HRESULT GetDesc(D3DVERTEXBUFFER_DESC *d) override { d->Format = D3DFMT_VERTEXDATA; d->Type = D3DRTYPE_VERTEXBUFFER; d->Usage = usage; d->Pool = pool; d->Size = size; d->FVF = fvf; return D3D_OK; }
};
struct IndexBuffer : StubIDirect3DIndexBuffer9 {
    GLuint buf = 0; std::vector<uint8_t> mem; UINT size; DWORD usage; D3DFORMAT fmt; D3DPOOL pool; bool dirty = false;
    IndexBuffer(UINT size_, DWORD usage_, D3DFORMAT fmt_, D3DPOOL pool_) : mem(size_), size(size_), usage(usage_), fmt(fmt_), pool(pool_) { glGenBuffers(1, &buf); }
    ~IndexBuffer() override { gl9_forget_buffers(); glDeleteBuffers(1, &buf); }
    HRESULT GetDevice(IDirect3DDevice9 **d) override;
    D3DRESOURCETYPE GetType() override { return D3DRTYPE_INDEXBUFFER; }
    HRESULT Lock(UINT off, UINT, void **data, DWORD flags) override { if (off > size) return D3DERR_INVALIDCALL; if (!(flags & D3DLOCK_READONLY)) dirty = true; *data = mem.data() + off; return D3D_OK; }
    HRESULT Unlock() override { return D3D_OK; }
    HRESULT GetDesc(D3DINDEXBUFFER_DESC *d) override { d->Format = fmt; d->Type = D3DRTYPE_INDEXBUFFER; d->Usage = usage; d->Pool = pool; d->Size = size; return D3D_OK; }
};

/* ---- vertex layouts ------------------------------------------------------------------------- */
enum { A_POS, A_WEIGHT, A_NORMAL, A_COLOR0, A_COLOR1, A_TEX0, A_PSIZE = A_TEX0 + 8, A_INDICES, A_COUNT };
struct Layout { std::vector<D3DVERTEXELEMENT9> el; bool rhw = false, has[A_COUNT] = {}; uint8_t tcsize[8] = {}; uint32_t id = 0; };
static int attrib_of(const D3DVERTEXELEMENT9 &e)
{
    switch (e.Usage) {
    case D3DDECLUSAGE_POSITION: case D3DDECLUSAGE_POSITIONT: return e.UsageIndex ? -1 : A_POS;
    case D3DDECLUSAGE_BLENDWEIGHT: return A_WEIGHT;
    case D3DDECLUSAGE_BLENDINDICES: return A_INDICES;
    case D3DDECLUSAGE_NORMAL: return e.UsageIndex ? -1 : A_NORMAL;
    case D3DDECLUSAGE_COLOR: return e.UsageIndex == 0 ? A_COLOR0 : e.UsageIndex == 1 ? A_COLOR1 : -1;
    case D3DDECLUSAGE_TEXCOORD: return e.UsageIndex < 8 ? A_TEX0 + e.UsageIndex : -1;
    case D3DDECLUSAGE_PSIZE: return A_PSIZE;
    }
    return -1;
}
static void finish_layout(Layout &l)
{
    static const uint8_t comps[] = { 1, 2, 3, 4, 4, 4, 2, 4, 4, 2, 4, 2, 4, 3, 3, 2, 4 };
    static uint32_t next_id; l.id = ++next_id;               /* tells layouts apart in the vertex-setup cache */
    for (auto &e : l.el) {
        int a = attrib_of(e);
        if (a < 0) continue;
        l.has[a] = true;
        if (e.Usage == D3DDECLUSAGE_POSITIONT) l.rhw = true;
        if (a >= A_TEX0 && a < A_TEX0 + 8 && e.Type < sizeof comps) l.tcsize[a - A_TEX0] = comps[e.Type];
    }
}
struct VertexDeclaration : StubIDirect3DVertexDeclaration9 {
    Layout l;
    HRESULT GetDevice(IDirect3DDevice9 **d) override;
    HRESULT GetDeclaration(D3DVERTEXELEMENT9 *out, UINT *n) override
    {
        if (out) { memcpy(out, l.el.data(), l.el.size() * sizeof *out); out[l.el.size()] = D3DVERTEXELEMENT9 D3DDECL_END(); }
        *n = (UINT)l.el.size() + 1;
        return D3D_OK;
    }
};
static Layout layout_from_fvf(DWORD fvf)
{
    Layout l; WORD off = 0;
    auto add = [&](BYTE type, BYTE usage, BYTE index, WORD size) { l.el.push_back({ 0, off, type, 0, usage, index }); off += size; };
    DWORD pos = fvf & D3DFVF_POSITION_MASK;
    if (pos == D3DFVF_XYZRHW) add(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITIONT, 0, 16);
    else if (pos == D3DFVF_XYZW) add(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITION, 0, 16);
    else if (pos) {
        add(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION, 0, 12);
        int betas = pos >= D3DFVF_XYZB1 && pos <= D3DFVF_XYZB5 ? (int)(pos - D3DFVF_XYZB1) / 2 + 1 : 0;
        if (betas) {
            bool idx = (fvf & (D3DFVF_LASTBETA_UBYTE4 | D3DFVF_LASTBETA_D3DCOLOR)) != 0; int w = betas - (idx ? 1 : 0);
            if (w > 0) add((BYTE)(D3DDECLTYPE_FLOAT1 + w - 1), D3DDECLUSAGE_BLENDWEIGHT, 0, (WORD)(4 * w));
            if (idx) add(D3DDECLTYPE_UBYTE4, D3DDECLUSAGE_BLENDINDICES, 0, 4);
        }
    }
    if (fvf & D3DFVF_NORMAL) add(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_NORMAL, 0, 12);
    if (fvf & D3DFVF_PSIZE) add(D3DDECLTYPE_FLOAT1, D3DDECLUSAGE_PSIZE, 0, 4);
    if (fvf & D3DFVF_DIFFUSE) add(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 0, 4);
    if (fvf & D3DFVF_SPECULAR) add(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 1, 4);
    int ntex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    for (int i = 0; i < ntex && i < 8; i++) {
        static const BYTE type[4] = { D3DDECLTYPE_FLOAT2, D3DDECLTYPE_FLOAT3, D3DDECLTYPE_FLOAT4, D3DDECLTYPE_FLOAT1 }; static const WORD size[4] = { 8, 12, 16, 4 };
        int f = (fvf >> (16 + 2 * i)) & 3;
        add(type[f], D3DDECLUSAGE_TEXCOORD, (BYTE)i, size[f]);
    }
    finish_layout(l);
    return l;
}

/* ---- shaders the game brings along: translated to GLSL when created (gl9_shader.h) ---------- */
#include "gl9_shader.h"
static uint32_t next_shader_id;
struct VertexShader : StubIDirect3DVertexShader9 {
    std::vector<DWORD> code; Translated tr; uint32_t id = ++next_shader_id;
    HRESULT GetDevice(IDirect3DDevice9 **d) override;
    HRESULT GetFunction(void *out, UINT *n) override { if (out) memcpy(out, code.data(), code.size() * 4); *n = (UINT)code.size() * 4; return D3D_OK; }
};
struct PixelShader : StubIDirect3DPixelShader9 {
    std::vector<DWORD> code; Translated tr; uint32_t id = ++next_shader_id;
    HRESULT GetDevice(IDirect3DDevice9 **d) override;
    HRESULT GetFunction(void *out, UINT *n) override { if (out) memcpy(out, code.data(), code.size() * 4); *n = (UINT)code.size() * 4; return D3D_OK; }
};
static std::vector<DWORD> copy_shader(const DWORD *f) { size_t n = 0; while (f[n] != 0x0000ffff && n < 65536) n++; return std::vector<DWORD>(f, f + n + 1); }
static void translate_shader(const std::vector<DWORD> &code, Translated *tr)
{
    sh9::translate(code.data(), code.size(), tr);
    if (!tr->ok) LOG("OpenGL renderer: a %s shader of version %d.%d is not translated (%s); what is drawn with it is left out",
                     tr->is_ps ? "pixel" : "vertex", tr->major, tr->minor, tr->why.c_str());
}

/* ---- device state --------------------------------------------------------------------------- */
struct Stream { VertexBuffer *vb; UINT offset, stride; };
struct State {
    DWORD rs[256]; DWORD tss[8][33]; DWORD ss[16][14];
    D3DMATRIX world, view, proj, texmat[8];
    D3DMATERIAL9 material; D3DLIGHT9 light[8]; BOOL light_on[8];
    D3DVIEWPORT9 vp; RECT scissor;
    DWORD fvf; VertexDeclaration *decl;
    Stream stream[4]; IndexBuffer *indices; IDirect3DBaseTexture9 *tex[8];
    VertexShader *vs; PixelShader *ps;
    float vsc[256][4], psc[224][4];
};
struct StateBlock : StubIDirect3DStateBlock9 {
    State s; Device *dev;
    HRESULT GetDevice(IDirect3DDevice9 **d) override;
    HRESULT Capture() override;
    HRESULT Apply() override;
};

/* ---- generated fixed-function programs ------------------------------------------------------ */
struct StageKey { uint8_t cop, ca1, ca2, ca0, aop, aa1, aa2, aa0, tci_index, tci_gen, ttf, tcsize, has_tex, result_temp; };
struct FFKey {
    uint8_t rhw, lighting, has_normal, has_c0, has_c1, normalize, specular, colorvertex;
    uint8_t src_diffuse, src_specular, src_ambient, src_emissive;
    uint8_t fog, fog_mode, alpha_func, nstages, light_type[8];
    uint8_t fog_vs, pad[3];          /* fog_vs: the vertex shader gives the fog factor itself */
    uint32_t vs_id, ps_id;           /* the game's own shaders, 0 for the fixed pipeline */
    StageKey st[8];
};
struct Program {
    GLuint id = 0;
    GLint u_wv, u_proj, u_vp, u_texmat, u_mat_diffuse, u_mat_ambient, u_mat_specular, u_mat_emissive, u_mat_power, u_ambient,
          u_lpos, u_ldir, u_ldiff, u_lspec, u_lamb, u_latt, u_lspot, u_fog, u_fogcolor, u_alpharef, u_tfactor, u_vc, u_pc;
    uint64_t vc_gen = 0, pc_gen = 0;
    /* what was last sent, so that unchanged values are not sent again */
    bool sent = false, uses_texmat = false;
    float vp[4]; D3DMATRIX wv, proj, texmat[8], view; D3DMATERIAL9 mat; DWORD ambient, fogcolor, tfactor, alpharef; float fog[4];
    D3DLIGHT9 light[8]; uint8_t light_type[8];
};
static const char *const VS_TAIL =
    /* Direct3D clip space to OpenGL's: half a pixel right and down, y negated (the picture is kept upside down), z from 0..w to -w..w */
    "    gl_Position = vec4(clip.x + clip.w * u_vp.z, -clip.y + clip.w * u_vp.w, 2.0 * clip.z - clip.w, clip.w);\n";

static std::string arg_expr(int arg, int stage, bool alpha)
{
    std::string s;
    switch (arg & 0xf) {
    case D3DTA_DIFFUSE: s = "diffuse"; break;
    case D3DTA_CURRENT: s = "cur"; break;
    case D3DTA_TEXTURE: s = "tex" + std::to_string(stage); break;
    case D3DTA_TFACTOR: s = "u_tfactor"; break;
    case D3DTA_SPECULAR: s = "specular"; break;
    case D3DTA_TEMP: s = "temp"; break;
    default: s = "vec4(1.0)";
    }
    if (arg & D3DTA_COMPLEMENT) s = "(vec4(1.0) - " + s + ")";
    if (alpha) return s + ".a";
    return (arg & D3DTA_ALPHAREPLICATE) ? s + ".aaa" : s + ".rgb";
}
static std::string op_expr(int op, const std::string &a1, const std::string &a2, const std::string &a0, int stage, bool alpha)
{
    const char *sat = alpha ? "clamp(%s, 0.0, 1.0)" : "clamp(%s, vec3(0.0), vec3(1.0))";
    std::string e, t = "tex" + std::to_string(stage) + ".a";
    switch (op) {
    case D3DTOP_SELECTARG1: e = a1; break;
    case D3DTOP_SELECTARG2: e = a2; break;
    case D3DTOP_MODULATE: e = a1 + " * " + a2; break;
    case D3DTOP_MODULATE2X: e = a1 + " * " + a2 + " * 2.0"; break;
    case D3DTOP_MODULATE4X: e = a1 + " * " + a2 + " * 4.0"; break;
    case D3DTOP_ADD: e = a1 + " + " + a2; break;
    case D3DTOP_ADDSIGNED: e = a1 + " + " + a2 + " - 0.5"; break;
    case D3DTOP_ADDSIGNED2X: e = "(" + a1 + " + " + a2 + " - 0.5) * 2.0"; break;
    case D3DTOP_SUBTRACT: e = a1 + " - " + a2; break;
    case D3DTOP_ADDSMOOTH: e = a1 + " + " + a2 + " - " + a1 + " * " + a2; break;
    case D3DTOP_BLENDDIFFUSEALPHA: e = "mix(" + a2 + ", " + a1 + ", diffuse.a)"; break;
    case D3DTOP_BLENDTEXTUREALPHA: e = "mix(" + a2 + ", " + a1 + ", " + t + ")"; break;
    case D3DTOP_BLENDFACTORALPHA: e = "mix(" + a2 + ", " + a1 + ", u_tfactor.a)"; break;
    case D3DTOP_BLENDTEXTUREALPHAPM: e = a1 + " + " + a2 + " * (1.0 - " + t + ")"; break;
    case D3DTOP_BLENDCURRENTALPHA: e = "mix(" + a2 + ", " + a1 + ", cur.a)"; break;
    case D3DTOP_MODULATEALPHA_ADDCOLOR: e = alpha ? a1 : a1 + " + " + a2 + " * " + arg_expr(D3DTA_CURRENT, stage, true); break;
    case D3DTOP_MODULATECOLOR_ADDALPHA: e = alpha ? a1 : a1 + " * " + a2 + " + " + arg_expr(D3DTA_CURRENT, stage, true); break;
    case D3DTOP_DOTPRODUCT3: e = alpha ? a1 : "vec3(4.0 * dot(" + a1 + " - 0.5, " + a2 + " - 0.5))"; break;
    case D3DTOP_MULTIPLYADD: e = a0 + " + " + a1 + " * " + a2; break;
    case D3DTOP_LERP: e = "mix(" + a2 + ", " + a1 + ", " + a0 + ")"; break;
    default: e = a1;
    }
    char buf[1024]; snprintf(buf, sizeof buf, sat, e.c_str());
    return buf;
}

static GLuint compile(GLenum type, const std::string &src)
{
    GLuint s = glCreateShader(type); const char *p = src.c_str();
    glShaderSource(s, 1, &p, nullptr); glCompileShader(s);
    GLint ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[2048]; glGetShaderInfoLog(s, sizeof log, nullptr, log); LOG("OpenGL renderer: a generated shader does not compile: %s\n%s", log, src.c_str()); }
    return s;
}
static Program build_program(const FFKey &k, const Translated *vst, const Translated *pst)
{
    std::string vs = "#version 330 core\n"
        "layout(location=0) in vec4 a_pos; layout(location=2) in vec3 a_normal; layout(location=3) in vec4 a_color0; layout(location=4) in vec4 a_color1;\n"
        "layout(location=5) in vec4 a_tex[8];\n"
        "uniform mat4 u_wv, u_proj, u_texmat[8]; uniform vec4 u_vp;\n"
        "uniform vec4 u_mat_diffuse, u_mat_ambient, u_mat_specular, u_mat_emissive, u_ambient; uniform float u_mat_power;\n"
        "uniform vec4 u_lpos[8], u_ldir[8], u_ldiff[8], u_lspec[8], u_lamb[8], u_latt[8], u_lspot[8];\n"
        "out vec4 v_diffuse, v_specular; out vec4 v_tc[8]; out float v_fogz;\n"
        "void main() {\n";
    if (k.rhw) {
        /* already in screen pixels: x, y, depth 0..1 and 1/w; u_vp.xy holds 2/width and 2/height of the target */
        vs += "    float w = a_pos.w != 0.0 ? 1.0 / a_pos.w : 1.0;\n"
              "    vec4 clip = vec4((a_pos.x * u_vp.x - 1.0) * w, (1.0 - a_pos.y * u_vp.y) * w, a_pos.z * w, w);\n"
              "    vec3 eye = vec3(0.0), n = vec3(0.0, 0.0, 1.0);\n";
    } else {
        vs += "    vec4 eye4 = u_wv * vec4(a_pos.xyz, 1.0); vec3 eye = eye4.xyz;\n"
              "    vec4 clip = u_proj * eye4;\n";
        vs += k.has_normal ? (k.normalize ? "    vec3 n = normalize(mat3(u_wv) * a_normal);\n" : "    vec3 n = mat3(u_wv) * a_normal;\n") : "    vec3 n = vec3(0.0, 0.0, 1.0);\n";
    }
    vs += std::string("    vec4 c0 = ") + (k.has_c0 ? "a_color0" : "vec4(1.0)") + ", c1 = " + (k.has_c1 ? "a_color1" : "vec4(0.0)") + ";\n";
    if (k.lighting && !k.rhw) {
        auto src = [&](int which, const char *mat) { return std::string(which == D3DMCS_COLOR1 && k.colorvertex && k.has_c0 ? "c0" : which == D3DMCS_COLOR2 && k.colorvertex && k.has_c1 ? "c1" : mat); };
        vs += "    vec4 md = " + src(k.src_diffuse, "u_mat_diffuse") + ", ma = " + src(k.src_ambient, "u_mat_ambient") + ", ms = " + src(k.src_specular, "u_mat_specular") + ", me = " + src(k.src_emissive, "u_mat_emissive") + ";\n"
              "    vec3 amb = u_ambient.rgb, dif = vec3(0.0), spc = vec3(0.0);\n";
        for (int i = 0; i < 8; i++) {
            if (!k.light_type[i]) continue;
            std::string I = std::to_string(i);
            if (k.light_type[i] == D3DLIGHT_DIRECTIONAL) vs += "    { vec3 L = -u_ldir[" + I + "].xyz; float att = 1.0;\n";
            else {
                vs += "    { vec3 L = u_lpos[" + I + "].xyz - eye; float d = length(L); L /= max(d, 1e-6);\n"
                      "      float att = d > u_latt[" + I + "].w ? 0.0 : 1.0 / max(u_latt[" + I + "].x + u_latt[" + I + "].y * d + u_latt[" + I + "].z * d * d, 1e-6);\n";
                if (k.light_type[i] == D3DLIGHT_SPOT)
                    vs += "      float rho = dot(-L, u_ldir[" + I + "].xyz); att *= rho <= u_lspot[" + I + "].y ? 0.0 : rho >= u_lspot[" + I + "].x ? 1.0 : pow((rho - u_lspot[" + I + "].y) / max(u_lspot[" + I + "].x - u_lspot[" + I + "].y, 1e-6), u_lspot[" + I + "].z);\n";
            }
            vs += "      float nl = max(dot(n, L), 0.0); amb += att * u_lamb[" + I + "].rgb; dif += att * nl * u_ldiff[" + I + "].rgb;\n";
            if (k.specular) vs += "      vec3 H = normalize(L + vec3(0.0, 0.0, -1.0)); if (nl > 0.0) spc += att * pow(max(dot(n, H), 0.0), max(u_mat_power, 0.0001)) * u_lspec[" + I + "].rgb;\n";
            vs += "    }\n";
        }
        vs += "    v_diffuse = vec4(clamp(me.rgb + ma.rgb * amb + md.rgb * dif, 0.0, 1.0), md.a);\n"
              "    v_specular = vec4(clamp(ms.rgb * spc, 0.0, 1.0), 0.0);\n";
    } else vs += "    v_diffuse = c0; v_specular = c1;\n";
    for (int i = 0; i < k.nstages; i++) {
        const StageKey &s = k.st[i]; std::string I = std::to_string(i), in;
        switch (s.tci_gen) {
        case 1: in = "vec4(n, 1.0)"; break;
        case 2: in = "vec4(eye, 1.0)"; break;
        case 3: in = "vec4(reflect(normalize(eye), n), 1.0)"; break;
        default: {
            std::string a = "a_tex[" + std::to_string(s.tci_index) + "]";
            /* Direct3D pads a short coordinate with a 1 right after its last component when a texture matrix is applied */
            in = s.ttf && s.tcsize == 2 ? "vec4(" + a + ".xy, 1.0, 0.0)" : s.ttf && s.tcsize == 1 ? "vec4(" + a + ".x, 1.0, 0.0, 0.0)" : s.ttf && s.tcsize == 3 ? "vec4(" + a + ".xyz, 1.0)" : a;
        }
        }
        vs += "    v_tc[" + I + "] = " + (s.ttf ? "u_texmat[" + I + "] * " + in : in) + ";\n";
    }
    vs += "    v_fogz = eye.z;\n";
    vs += VS_TAIL;
    vs += "}\n";

    std::string fs = "#version 330 core\n"
        "in vec4 v_diffuse, v_specular; in vec4 v_tc[8]; in float v_fogz;\n"
        "uniform sampler2D u_tex[8]; uniform vec4 u_tfactor, u_fog, u_fogcolor; uniform float u_alpharef;\n"
        "out vec4 o_color;\n"
        "void main() {\n"
        "    vec4 diffuse = v_diffuse, specular = v_specular, cur = v_diffuse, temp = vec4(0.0);\n";
    for (int i = 0; i < k.nstages; i++) {
        const StageKey &s = k.st[i]; std::string I = std::to_string(i);
        if (s.has_tex) {
            int count = s.ttf & 7;
            if (s.ttf & 0x80) { static const char *c[] = { "w", "x", "y", "z", "w" }; fs += "    vec4 tex" + I + " = texture(u_tex[" + I + "], v_tc[" + I + "].xy / v_tc[" + I + "]." + c[count > 4 ? 4 : count] + ");\n"; }
            else fs += "    vec4 tex" + I + " = texture(u_tex[" + I + "], v_tc[" + I + "].xy);\n";
        } else fs += "    vec4 tex" + I + " = vec4(1.0);\n";       /* no texture bound: the stage sees white, so MODULATE passes the other argument on */
        std::string c = op_expr(s.cop, arg_expr(s.ca1, i, false), arg_expr(s.ca2, i, false), arg_expr(s.ca0, i, false), i, false);
        std::string a = s.aop == D3DTOP_DISABLE ? "cur.a" : op_expr(s.aop, arg_expr(s.aa1, i, true), arg_expr(s.aa2, i, true), arg_expr(s.aa0, i, true), i, true);
        fs += std::string("    { vec3 c = ") + c + "; float a = " + a + "; " + (s.result_temp ? "temp" : "cur") + " = vec4(c, a); }\n";
    }
    if (k.specular) fs += "    cur.rgb += specular.rgb;\n";
    /* D3DCMP_NEVER, LESS, EQUAL, LESSEQUAL, GREATER, NOTEQUAL, GREATEREQUAL, ALWAYS: the list holds the opposite of each, the case to discard */
    static const char *const cmp[] = { "", "true", "a8 >= u_alpharef", "a8 != u_alpharef", "a8 > u_alpharef", "a8 <= u_alpharef", "a8 == u_alpharef", "a8 < u_alpharef", "false" };
    if (k.alpha_func && k.alpha_func != D3DCMP_ALWAYS) fs += std::string("    { float a8 = floor(clamp(cur.a, 0.0, 1.0) * 255.0 + 0.5); if (") + cmp[k.alpha_func] + ") discard; }\n";
    if (k.fog && !k.rhw) {
        fs += k.fog_vs ? "    float f = v_fogz;\n" : k.fog_mode == D3DFOG_LINEAR ? "    float f = (u_fog.y - abs(v_fogz)) * u_fog.z;\n" : k.fog_mode == D3DFOG_EXP ? "    float f = exp(-u_fog.w * abs(v_fogz));\n" : "    float f = exp(-u_fog.w * u_fog.w * v_fogz * v_fogz);\n";
        fs += "    cur.rgb = mix(u_fogcolor.rgb, cur.rgb, clamp(f, 0.0, 1.0));\n";
    }
    fs += "    o_color = cur;\n}\n";
    if (pst) {                                               /* the game's pixel shader, then the same alpha test and fog */
        size_t tail = fs.find(k.alpha_func && k.alpha_func != D3DCMP_ALWAYS ? "    { float a8" : (k.fog && !k.rhw) ? "    float f = " : "    o_color = cur;");
        fs = "#version 330 core\n"
             "in vec4 v_diffuse, v_specular; in vec4 v_tc[8]; in float v_fogz;\n"
             "uniform sampler2D u_tex[8]; uniform vec4 pc[224]; uniform vec4 u_tfactor, u_fog, u_fogcolor; uniform float u_alpharef;\n"
             "out vec4 o_color;\n"
             "void main() {\n    vec4 cur = vec4(0.0), oC0 = vec4(0.0), oX = vec4(0.0);\n" + pst->body + fs.substr(tail);
    }
    if (vst) {
        vs = "#version 330 core\n";
        for (int i = 0; i < 16; i++) if (vst->inputs >> i & 1) vs += "layout(location=" + std::to_string(i) + ") in vec4 in" + std::to_string(i) + ";\n";
        vs += "uniform vec4 vc[256]; uniform vec4 u_vp;\n"
              "out vec4 v_diffuse, v_specular; out vec4 v_tc[8]; out float v_fogz;\n"
              "void main() {\n"
              "    vec4 oPos = vec4(0.0, 0.0, 0.0, 1.0), oFog = vec4(1.0), oPts = vec4(1.0), oX = vec4(0.0); ivec4 a0 = ivec4(0);\n"
              "    vec4 oD[2] = vec4[2](vec4(1.0), vec4(0.0)); vec4 oT[8]; for (int i = 0; i < 8; i++) oT[i] = vec4(0.0, 0.0, 0.0, 1.0);\n"
              + vst->body +
              "    v_diffuse = clamp(oD[0], 0.0, 1.0); v_specular = clamp(oD[1], 0.0, 1.0);\n"
              "    for (int i = 0; i < 8; i++) v_tc[i] = oT[i];\n" +
              (k.fog_vs ? "    v_fogz = oFog.x;\n" : "    v_fogz = oPos.w;\n") +
              "    vec4 clip = oPos;\n" + VS_TAIL + "}\n";
    }

    if ((vst || pst) && getenv("SA_GL_SHADERLOG")) LOG("OpenGL renderer: program with %s vertex and %s pixel stage\n%s\n%s", vst ? "the game's" : "our", pst ? "the game's" : "our", vst ? vs.c_str() : "", pst ? fs.c_str() : "");
    Program p; p.id = glCreateProgram();
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
    glAttachShader(p.id, v); glAttachShader(p.id, f); glLinkProgram(p.id);
    GLint ok = 0; glGetProgramiv(p.id, GL_LINK_STATUS, &ok);
    if (!ok) { char log[2048]; glGetProgramInfoLog(p.id, sizeof log, nullptr, log); LOG("OpenGL renderer: a generated program does not link: %s", log); }
    glDeleteShader(v); glDeleteShader(f);
    glUseProgram(p.id);
    for (int i = 0; i < 8; i++) { GLint l = glGetUniformLocation(p.id, ("u_tex[" + std::to_string(i) + "]").c_str()); if (l >= 0) glUniform1i(l, i); }
#define U(n) p.n = glGetUniformLocation(p.id, #n)
    U(u_wv); U(u_proj); U(u_vp); U(u_texmat); U(u_mat_diffuse); U(u_mat_ambient); U(u_mat_specular); U(u_mat_emissive); U(u_mat_power); U(u_ambient);
    U(u_lpos); U(u_ldir); U(u_ldiff); U(u_lspec); U(u_lamb); U(u_latt); U(u_lspot); U(u_fog); U(u_fogcolor); U(u_alpharef); U(u_tfactor); U(u_vc); U(u_pc);
#undef U
    p.u_vc = glGetUniformLocation(p.id, "vc"); p.u_pc = glGetUniformLocation(p.id, "pc");
    for (int i = 0; i < k.nstages; i++) if (k.st[i].ttf) p.uses_texmat = true;
    return p;
}

/* ---- small maths ---------------------------------------------------------------------------- */
static D3DMATRIX mul(const D3DMATRIX &a, const D3DMATRIX &b)
{
    D3DMATRIX r;
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j] + a.m[i][3] * b.m[3][j];
    return r;
}
static const D3DMATRIX IDENTITY = { { { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 } } };
static void color4(GLint loc, DWORD c) { if (loc >= 0) glUniform4f(loc, ((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, (c >> 24) / 255.f); }
static float as_float(DWORD v) { float f; memcpy(&f, &v, 4); return f; }
static DWORD as_dword(float f) { DWORD v; memcpy(&v, &f, 4); return v; }

static GLenum blend_factor(DWORD b)
{
    switch (b) {
    case D3DBLEND_ZERO: return GL_ZERO; case D3DBLEND_ONE: return GL_ONE;
    case D3DBLEND_SRCCOLOR: return GL_SRC_COLOR; case D3DBLEND_INVSRCCOLOR: return GL_ONE_MINUS_SRC_COLOR;
    case D3DBLEND_SRCALPHA: return GL_SRC_ALPHA; case D3DBLEND_INVSRCALPHA: return GL_ONE_MINUS_SRC_ALPHA;
    case D3DBLEND_DESTALPHA: return GL_DST_ALPHA; case D3DBLEND_INVDESTALPHA: return GL_ONE_MINUS_DST_ALPHA;
    case D3DBLEND_DESTCOLOR: return GL_DST_COLOR; case D3DBLEND_INVDESTCOLOR: return GL_ONE_MINUS_DST_COLOR;
    case D3DBLEND_SRCALPHASAT: return GL_SRC_ALPHA_SATURATE;
    case D3DBLEND_BLENDFACTOR: return GL_CONSTANT_COLOR; case D3DBLEND_INVBLENDFACTOR: return GL_ONE_MINUS_CONSTANT_COLOR;
    }
    return GL_ONE;
}
static GLenum compare(DWORD f)
{
    static const GLenum t[] = { GL_ALWAYS, GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };
    return f <= 8 ? t[f] : GL_ALWAYS;
}
static GLenum stencil_op(DWORD o)
{
    static const GLenum t[] = { GL_KEEP, GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP };
    return o <= 8 ? t[o] : GL_KEEP;
}
static GLenum address_mode(DWORD a)
{
    switch (a) { case D3DTADDRESS_MIRROR: return GL_MIRRORED_REPEAT; case D3DTADDRESS_CLAMP: return GL_CLAMP_TO_EDGE; case D3DTADDRESS_BORDER: return GL_CLAMP_TO_BORDER; }
    return GL_REPEAT;
}

/* ---- the device ----------------------------------------------------------------------------- */
struct Direct3D;
struct Device : StubIDirect3DDevice9 {
    Direct3D *d3d; SDL_Window *window = nullptr; SDL_GLContext ctx = nullptr;
    D3DPRESENT_PARAMETERS pp{}; D3DDEVICE_CREATION_PARAMETERS creation{};
    State s{};
    Surface *backbuffer = nullptr, *autodepth = nullptr, *rt = nullptr, *ds = nullptr;
    GLuint fbo = 0, fbo2 = 0, vao = 0, scratch_vb = 0, scratch_ib = 0, samplers[8] = {};
    struct KeyHash { size_t operator()(const std::string &k) const { uint64_t h = 1469598103934665603ull; for (unsigned char c : k) h = (h ^ c) * 1099511628211ull; return (size_t)h; } };
    std::unordered_map<std::string, Program, KeyHash> programs; Program *current = nullptr; FFKey last_key; bool last_key_valid = false;
    /* What OpenGL was last told, so a draw only sends what differs. forget() after anything that sets state behind its back. */
    struct Cache {
        bool valid;
        DWORD vp[4]; float zr[2]; int scissor_on; LONG sc[4]; int depth_on; DWORD zfunc, zwrite; int blend_on; DWORD sb, db, bop; int cull; DWORD cw;
        int stencil_on; DWORD st[7]; DWORD fill; float bias, slope;
        GLuint tex[8]; DWORD samp[8][8]; bool samp_valid[8];
        GLuint program; uint32_t layout; GLuint vbuf[4]; UINT voff[4], vstride[4]; GLuint ovb; UINT ostride; bool attribs_valid; GLuint ib;
    } c{};
    void forget() { c.valid = false; c.attribs_valid = false; c.program = 0; c.ib = 0; for (int i = 0; i < 8; i++) { c.tex[i] = ~0u; } }
    Layout fvf_layout; DWORD fvf_layout_for = ~0u;
    bool fb_dirty = true; float anisotropy_max = 1; DWORD force_aniso = 0;   /* SA_ANISO=N: at least N-times anisotropic filtering on mipmapped textures (default 4, 1 = as the game asks) */
    uint64_t draws = 0, skipped_shader_draws = 0, vsc_gen = 1, psc_gen = 1;

    /* SA_VSYNC=0 or 1 overrides what the game asks for */
    int vsync() { const char *e = getenv("SA_VSYNC"); return e ? atoi(e) : pp.PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE ? 0 : 1; }
    bool init(SDL_Window *w, D3DPRESENT_PARAMETERS *p);
    void make_targets();
    void defaults();
    void bind_fb();
    /* Anti-aliasing: with it on, drawing to the back buffer goes to a multisampled copy, which is resolved into the
     * back buffer's texture whenever that is read, shown or drawn to by other means. */
    int msaa = 0; GLuint ms_fbo = 0, ms_color = 0, ms_depth = 0; bool ms_newer = false, tex_newer = false;
    void ms_resolve(); void ms_refill(); void make_ms();
    bool prepare_draw(const Layout &l, const Stream *streams, GLuint override_vb, UINT override_stride);
    void apply_states(bool rhw);
    const Layout &layout() { if (s.decl) return s.decl->l; if (fvf_layout_for != s.fvf) { fvf_layout = layout_from_fvf(s.fvf); fvf_layout_for = s.fvf; } return fvf_layout; }

    HRESULT TestCooperativeLevel() override { return D3D_OK; }
    UINT GetAvailableTextureMem() override { return 1024u << 20; }
    HRESULT EvictManagedResources() override { return D3D_OK; }
    HRESULT GetDirect3D(IDirect3D9 **out) override;
    HRESULT GetDeviceCaps(D3DCAPS9 *caps) override;
    HRESULT GetDisplayMode(UINT, D3DDISPLAYMODE *m) override { m->Width = pp.BackBufferWidth; m->Height = pp.BackBufferHeight; m->RefreshRate = 60; m->Format = D3DFMT_X8R8G8B8; return D3D_OK; }
    HRESULT GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS *p) override { *p = creation; return D3D_OK; }
    WINBOOL ShowCursor(WINBOOL) override { return FALSE; }
    UINT GetNumberOfSwapChains() override { return 1; }
    HRESULT Reset(D3DPRESENT_PARAMETERS *p) override;
    HRESULT Present(const RECT *, const RECT *, HWND, const RGNDATA *) override;
    HRESULT GetBackBuffer(UINT, UINT, D3DBACKBUFFER_TYPE, IDirect3DSurface9 **out) override { backbuffer->AddRef(); *out = backbuffer; return D3D_OK; }
    HRESULT GetRasterStatus(UINT, D3DRASTER_STATUS *r) override { r->InVBlank = FALSE; r->ScanLine = 0; return D3D_OK; }
    void SetGammaRamp(UINT, DWORD, const D3DGAMMARAMP *) override { }
    void GetGammaRamp(UINT, D3DGAMMARAMP *r) override { for (int i = 0; i < 256; i++) r->red[i] = r->green[i] = r->blue[i] = (WORD)(i * 257); }
    HRESULT CreateTexture(UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, IDirect3DTexture9 **out, HANDLE *) override
    {
        Format f;
        if (!format_of(fmt, &f) || !w || !h) { *out = nullptr; return D3DERR_INVALIDCALL; }
        *out = new Texture(w, h, (usage & D3DUSAGE_RENDERTARGET) ? 1 : levels, usage, fmt, pool);
        return D3D_OK;
    }
    HRESULT CreateVertexBuffer(UINT len, DWORD usage, DWORD fvf, D3DPOOL pool, IDirect3DVertexBuffer9 **out, HANDLE *) override { *out = new VertexBuffer(len, usage, fvf, pool); return D3D_OK; }
    HRESULT CreateIndexBuffer(UINT len, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, IDirect3DIndexBuffer9 **out, HANDLE *) override { *out = new IndexBuffer(len, usage, fmt, pool); return D3D_OK; }
    Surface *new_target(UINT w, UINT h, D3DFORMAT fmt)
    {
        Format f; if (!format_of(fmt, &f) || f.block) return nullptr;
        Surface *t = new Surface(Surface::TARGET); t->w = w; t->h = h; t->fmt = fmt; t->usage = D3DUSAGE_RENDERTARGET;
        glGenTextures(1, &t->tex); glActiveTexture(GL_TEXTURE0 + 15); glBindTexture(GL_TEXTURE_2D, t->tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexImage2D(GL_TEXTURE_2D, 0, f.internal, w, h, 0, f.format, f.type, nullptr);
        return t;
    }
    Surface *new_depth(UINT w, UINT h, D3DFORMAT fmt)
    {
        Surface *d = new Surface(Surface::DEPTH); d->w = w; d->h = h; d->fmt = fmt; d->usage = D3DUSAGE_DEPTHSTENCIL;
        glGenRenderbuffers(1, &d->rbo); glBindRenderbuffer(GL_RENDERBUFFER, d->rbo);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
        return d;
    }
    HRESULT CreateRenderTarget(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE, DWORD, WINBOOL, IDirect3DSurface9 **out, HANDLE *) override { *out = new_target(w, h, fmt); return *out ? D3D_OK : D3DERR_INVALIDCALL; }
    HRESULT CreateDepthStencilSurface(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE, DWORD, WINBOOL, IDirect3DSurface9 **out, HANDLE *) override { *out = new_depth(w, h, fmt); return D3D_OK; }
    HRESULT CreateOffscreenPlainSurface(UINT w, UINT h, D3DFORMAT fmt, D3DPOOL pool, IDirect3DSurface9 **out, HANDLE *) override
    {
        Format f; if (!format_of(fmt, &f)) { *out = nullptr; return D3DERR_INVALIDCALL; }
        Surface *m = new Surface(Surface::MEMORY); m->w = w; m->h = h; m->fmt = fmt; m->pool = pool; m->mem.resize(level_size(f, w, h));
        *out = m; return D3D_OK;
    }
    HRESULT GetRenderTargetData(IDirect3DSurface9 *src, IDirect3DSurface9 *dst) override;
    HRESULT GetFrontBufferData(UINT, IDirect3DSurface9 *dst) override { return GetRenderTargetData(backbuffer, dst); }
    HRESULT StretchRect(IDirect3DSurface9 *src, const RECT *sr, IDirect3DSurface9 *dst, const RECT *dr, D3DTEXTUREFILTERTYPE filter) override;
    HRESULT ColorFill(IDirect3DSurface9 *surface, const RECT *rc, D3DCOLOR color) override;
    HRESULT SetRenderTarget(DWORD i, IDirect3DSurface9 *t) override
    {
        if (i) return t ? D3DERR_INVALIDCALL : D3D_OK;
        if (!t) return D3DERR_INVALIDCALL;
        t->AddRef(); if (rt) rt->Release();
        rt = (Surface *)t; fb_dirty = true;
        s.vp = { 0, 0, rt->w, rt->h, 0, 1 }; s.scissor = { 0, 0, (LONG)rt->w, (LONG)rt->h };
        return D3D_OK;
    }
    HRESULT GetRenderTarget(DWORD i, IDirect3DSurface9 **out) override { if (i || !rt) { *out = nullptr; return D3DERR_NOTFOUND; } rt->AddRef(); *out = rt; return D3D_OK; }
    HRESULT SetDepthStencilSurface(IDirect3DSurface9 *d) override { if (d) d->AddRef(); if (ds) ds->Release(); ds = (Surface *)d; fb_dirty = true; return D3D_OK; }
    HRESULT GetDepthStencilSurface(IDirect3DSurface9 **out) override { if (!ds) { *out = nullptr; return D3DERR_NOTFOUND; } ds->AddRef(); *out = ds; return D3D_OK; }
    HRESULT BeginScene() override { return D3D_OK; }
    HRESULT EndScene() override { return D3D_OK; }
    HRESULT Clear(DWORD count, const D3DRECT *rects, DWORD flags, D3DCOLOR color, float z, DWORD stencil) override;
    HRESULT SetTransform(D3DTRANSFORMSTATETYPE t, const D3DMATRIX *m) override
    {
        if (t == D3DTS_VIEW) s.view = *m; else if (t == D3DTS_PROJECTION) s.proj = *m; else if (t == D3DTS_WORLD) s.world = *m;
        else if (t >= D3DTS_TEXTURE0 && t <= D3DTS_TEXTURE7) s.texmat[t - D3DTS_TEXTURE0] = *m;
        return D3D_OK;
    }
    HRESULT GetTransform(D3DTRANSFORMSTATETYPE t, D3DMATRIX *m) override
    {
        *m = t == D3DTS_VIEW ? s.view : t == D3DTS_PROJECTION ? s.proj : t == D3DTS_WORLD ? s.world : t >= D3DTS_TEXTURE0 && t <= D3DTS_TEXTURE7 ? s.texmat[t - D3DTS_TEXTURE0] : IDENTITY;
        return D3D_OK;
    }
    HRESULT MultiplyTransform(D3DTRANSFORMSTATETYPE t, const D3DMATRIX *m) override { D3DMATRIX cur; GetTransform(t, &cur); cur = mul(*m, cur); return SetTransform(t, &cur); }
    HRESULT SetViewport(const D3DVIEWPORT9 *v) override { s.vp = *v; return D3D_OK; }
    HRESULT GetViewport(D3DVIEWPORT9 *v) override { *v = s.vp; return D3D_OK; }
    HRESULT SetMaterial(const D3DMATERIAL9 *m) override { s.material = *m; return D3D_OK; }
    HRESULT GetMaterial(D3DMATERIAL9 *m) override { *m = s.material; return D3D_OK; }
    HRESULT SetLight(DWORD i, const D3DLIGHT9 *l) override { if (i < 8) s.light[i] = *l; return D3D_OK; }
    HRESULT GetLight(DWORD i, D3DLIGHT9 *l) override { if (i >= 8) return D3DERR_INVALIDCALL; *l = s.light[i]; return D3D_OK; }
    HRESULT LightEnable(DWORD i, WINBOOL on) override { if (i < 8) s.light_on[i] = on; return D3D_OK; }
    HRESULT GetLightEnable(DWORD i, WINBOOL *on) override { if (i >= 8) return D3DERR_INVALIDCALL; *on = s.light_on[i]; return D3D_OK; }
    HRESULT SetClipPlane(DWORD, const float *) override { return D3D_OK; }
    HRESULT SetRenderState(D3DRENDERSTATETYPE r, DWORD v) override { if ((unsigned)r < 256) s.rs[r] = v; return D3D_OK; }
    HRESULT GetRenderState(D3DRENDERSTATETYPE r, DWORD *v) override { *v = (unsigned)r < 256 ? s.rs[r] : 0; return D3D_OK; }
    HRESULT CreateStateBlock(D3DSTATEBLOCKTYPE, IDirect3DStateBlock9 **out) override { StateBlock *b = new StateBlock; b->dev = this; b->s = s; *out = b; return D3D_OK; }
    HRESULT BeginStateBlock() override { return gl9_todo("Device::BeginStateBlock (recorded state blocks)", D3D_OK); }
    HRESULT EndStateBlock(IDirect3DStateBlock9 **out) override { return CreateStateBlock(D3DSBT_ALL, out); }
    HRESULT GetTexture(DWORD i, IDirect3DBaseTexture9 **out) override { if (i >= 8) { *out = nullptr; return D3D_OK; } *out = s.tex[i]; if (*out) (*out)->AddRef(); return D3D_OK; }
    HRESULT SetTexture(DWORD i, IDirect3DBaseTexture9 *t) override
    {
        if (i >= 8) return D3D_OK;
        if (t) t->AddRef();
        if (s.tex[i]) s.tex[i]->Release();
        s.tex[i] = t; return D3D_OK;
    }
    HRESULT GetTextureStageState(DWORD st, D3DTEXTURESTAGESTATETYPE t, DWORD *v) override { *v = st < 8 && (unsigned)t < 33 ? s.tss[st][t] : 0; return D3D_OK; }
    HRESULT SetTextureStageState(DWORD st, D3DTEXTURESTAGESTATETYPE t, DWORD v) override { if (st < 8 && (unsigned)t < 33) s.tss[st][t] = v; return D3D_OK; }
    HRESULT GetSamplerState(DWORD i, D3DSAMPLERSTATETYPE t, DWORD *v) override { *v = i < 16 && (unsigned)t < 14 ? s.ss[i][t] : 0; return D3D_OK; }
    HRESULT SetSamplerState(DWORD i, D3DSAMPLERSTATETYPE t, DWORD v) override { if (i < 16 && (unsigned)t < 14) s.ss[i][t] = v; return D3D_OK; }
    HRESULT ValidateDevice(DWORD *passes) override { *passes = 1; return D3D_OK; }
    HRESULT SetScissorRect(const RECT *r) override { s.scissor = *r; return D3D_OK; }
    HRESULT GetScissorRect(RECT *r) override { *r = s.scissor; return D3D_OK; }
    HRESULT SetSoftwareVertexProcessing(WINBOOL) override { return D3D_OK; }
    HRESULT SetNPatchMode(float) override { return D3D_OK; }
    HRESULT DrawPrimitive(D3DPRIMITIVETYPE type, UINT start, UINT count) override;
    HRESULT DrawIndexedPrimitive(D3DPRIMITIVETYPE type, INT base, UINT min, UINT nverts, UINT start, UINT count) override;
    HRESULT DrawPrimitiveUP(D3DPRIMITIVETYPE type, UINT count, const void *data, UINT stride) override;
    HRESULT DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE type, UINT min, UINT nverts, UINT count, const void *idx, D3DFORMAT ifmt, const void *data, UINT stride) override;
    HRESULT CreateVertexDeclaration(const D3DVERTEXELEMENT9 *el, IDirect3DVertexDeclaration9 **out) override
    {
        VertexDeclaration *d = new VertexDeclaration;
        for (; el->Stream != 0xff; el++) d->l.el.push_back(*el);
        finish_layout(d->l); *out = d; return D3D_OK;
    }
    HRESULT SetVertexDeclaration(IDirect3DVertexDeclaration9 *d) override { s.decl = (VertexDeclaration *)d; return D3D_OK; }
    HRESULT GetVertexDeclaration(IDirect3DVertexDeclaration9 **out) override { *out = s.decl; if (s.decl) s.decl->AddRef(); return D3D_OK; }
    HRESULT SetFVF(DWORD fvf) override { s.fvf = fvf; s.decl = nullptr; return D3D_OK; }
    HRESULT GetFVF(DWORD *fvf) override { *fvf = s.decl ? 0 : s.fvf; return D3D_OK; }
    HRESULT CreateVertexShader(const DWORD *f, IDirect3DVertexShader9 **out) override { VertexShader *v = new VertexShader; v->code = copy_shader(f); translate_shader(v->code, &v->tr); *out = v; return D3D_OK; }
    HRESULT SetVertexShader(IDirect3DVertexShader9 *v) override { s.vs = (VertexShader *)v; return D3D_OK; }
    HRESULT GetVertexShader(IDirect3DVertexShader9 **out) override { *out = s.vs; if (s.vs) s.vs->AddRef(); return D3D_OK; }
    HRESULT SetVertexShaderConstantF(UINT r, const float *v, UINT n) override { if (r + n <= 256) { memcpy(s.vsc[r], v, n * 16); vsc_gen++; } return D3D_OK; }
    HRESULT GetVertexShaderConstantF(UINT r, float *v, UINT n) override { if (r + n > 256) return D3DERR_INVALIDCALL; memcpy(v, s.vsc[r], n * 16); return D3D_OK; }
    HRESULT SetStreamSource(UINT i, IDirect3DVertexBuffer9 *vb, UINT off, UINT stride) override
    {
        if (i >= 4) return D3DERR_INVALIDCALL;
        if (vb) vb->AddRef();
        if (s.stream[i].vb) s.stream[i].vb->Release();
        s.stream[i] = { (VertexBuffer *)vb, off, stride }; return D3D_OK;
    }
    HRESULT GetStreamSource(UINT i, IDirect3DVertexBuffer9 **vb, UINT *off, UINT *stride) override
    {
        if (i >= 4) return D3DERR_INVALIDCALL;
        *vb = s.stream[i].vb; if (*vb) (*vb)->AddRef(); *off = s.stream[i].offset; *stride = s.stream[i].stride; return D3D_OK;
    }
    HRESULT SetStreamSourceFreq(UINT, UINT) override { return D3D_OK; }
    HRESULT SetIndices(IDirect3DIndexBuffer9 *ib) override { if (ib) ib->AddRef(); if (s.indices) s.indices->Release(); s.indices = (IndexBuffer *)ib; return D3D_OK; }
    HRESULT GetIndices(IDirect3DIndexBuffer9 **ib) override { *ib = s.indices; if (s.indices) s.indices->AddRef(); return D3D_OK; }
    HRESULT CreatePixelShader(const DWORD *f, IDirect3DPixelShader9 **out) override { PixelShader *p = new PixelShader; p->code = copy_shader(f); translate_shader(p->code, &p->tr); *out = p; return D3D_OK; }
    HRESULT SetPixelShader(IDirect3DPixelShader9 *p) override { s.ps = (PixelShader *)p; return D3D_OK; }
    HRESULT GetPixelShader(IDirect3DPixelShader9 **out) override { *out = s.ps; if (s.ps) s.ps->AddRef(); return D3D_OK; }
    HRESULT SetPixelShaderConstantF(UINT r, const float *v, UINT n) override { if (r + n <= 224) { memcpy(s.psc[r], v, n * 16); psc_gen++; } return D3D_OK; }
    HRESULT GetPixelShaderConstantF(UINT r, float *v, UINT n) override { if (r + n > 224) return D3DERR_INVALIDCALL; memcpy(v, s.psc[r], n * 16); return D3D_OK; }
    HRESULT CreateQuery(D3DQUERYTYPE, IDirect3DQuery9 **out) override { if (out) *out = nullptr; return D3DERR_NOTAVAILABLE; }
};

static void gl9_forget_texture(GLuint name) { if (the_device) for (int i = 0; i < 8; i++) if (the_device->c.tex[i] == name) the_device->c.tex[i] = ~0u; }
static void gl9_forget_buffers() { if (the_device) { the_device->c.attribs_valid = false; the_device->c.ib = 0; } }
HRESULT StateBlock::GetDevice(IDirect3DDevice9 **d) { dev->AddRef(); *d = dev; return D3D_OK; }
HRESULT StateBlock::Capture() { s = dev->s; return D3D_OK; }
HRESULT StateBlock::Apply()
{
    /* the device counts references on what is bound: move them over before the plain copy */
    for (int i = 0; i < 8; i++) dev->SetTexture(i, s.tex[i]);
    for (int i = 0; i < 4; i++) dev->SetStreamSource(i, s.stream[i].vb, s.stream[i].offset, s.stream[i].stride);
    dev->SetIndices(s.indices);
    dev->s = s; dev->vsc_gen++; dev->psc_gen++;
    return D3D_OK;
}
#define GET_DEVICE(T) HRESULT T::GetDevice(IDirect3DDevice9 **d) { the_device->AddRef(); *d = the_device; return D3D_OK; }
GET_DEVICE(Surface) GET_DEVICE(Texture) GET_DEVICE(VertexBuffer) GET_DEVICE(IndexBuffer) GET_DEVICE(VertexDeclaration) GET_DEVICE(VertexShader) GET_DEVICE(PixelShader)

void Device::defaults()
{
    memset(&s, 0, sizeof s);
    DWORD *r = s.rs;
    r[D3DRS_ZENABLE] = pp.EnableAutoDepthStencil ? TRUE : FALSE; r[D3DRS_FILLMODE] = D3DFILL_SOLID; r[D3DRS_SHADEMODE] = D3DSHADE_GOURAUD;
    r[D3DRS_ZWRITEENABLE] = TRUE; r[D3DRS_LASTPIXEL] = TRUE; r[D3DRS_SRCBLEND] = D3DBLEND_ONE; r[D3DRS_DESTBLEND] = D3DBLEND_ZERO;
    r[D3DRS_CULLMODE] = D3DCULL_CCW; r[D3DRS_ZFUNC] = D3DCMP_LESSEQUAL; r[D3DRS_ALPHAFUNC] = D3DCMP_ALWAYS; r[D3DRS_DITHERENABLE] = FALSE;
    r[D3DRS_SPECULARENABLE] = FALSE; r[D3DRS_FOGDENSITY] = as_dword(1.0f); r[D3DRS_FOGEND] = as_dword(1.0f);
    r[D3DRS_STENCILFAIL] = r[D3DRS_STENCILZFAIL] = r[D3DRS_STENCILPASS] = D3DSTENCILOP_KEEP; r[D3DRS_STENCILFUNC] = D3DCMP_ALWAYS;
    r[D3DRS_STENCILMASK] = r[D3DRS_STENCILWRITEMASK] = 0xffffffff; r[D3DRS_TEXTUREFACTOR] = 0xffffffff;
    r[D3DRS_CLIPPING] = TRUE; r[D3DRS_LIGHTING] = TRUE; r[D3DRS_COLORVERTEX] = TRUE; r[D3DRS_LOCALVIEWER] = TRUE;
    r[D3DRS_DIFFUSEMATERIALSOURCE] = D3DMCS_COLOR1; r[D3DRS_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2; r[D3DRS_AMBIENTMATERIALSOURCE] = D3DMCS_MATERIAL; r[D3DRS_EMISSIVEMATERIALSOURCE] = D3DMCS_MATERIAL;
    r[D3DRS_POINTSIZE] = as_dword(1.0f); r[D3DRS_POINTSCALE_A] = as_dword(1.0f); r[D3DRS_MULTISAMPLEANTIALIAS] = TRUE; r[D3DRS_MULTISAMPLEMASK] = 0xffffffff;
    r[D3DRS_COLORWRITEENABLE] = 0xf; r[D3DRS_BLENDOP] = D3DBLENDOP_ADD; r[D3DRS_POINTSIZE_MAX] = as_dword(64.0f);
    for (int i = 0; i < 8; i++) {
        DWORD *t = s.tss[i];
        t[D3DTSS_COLOROP] = i ? D3DTOP_DISABLE : D3DTOP_MODULATE; t[D3DTSS_COLORARG1] = D3DTA_TEXTURE; t[D3DTSS_COLORARG2] = D3DTA_CURRENT;
        t[D3DTSS_ALPHAOP] = i ? D3DTOP_DISABLE : D3DTOP_SELECTARG1; t[D3DTSS_ALPHAARG1] = D3DTA_TEXTURE; t[D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
        t[D3DTSS_TEXCOORDINDEX] = i; t[D3DTSS_COLORARG0] = t[D3DTSS_ALPHAARG0] = D3DTA_CURRENT; t[D3DTSS_RESULTARG] = D3DTA_CURRENT;
        s.texmat[i] = IDENTITY;
    }
    for (int i = 0; i < 16; i++) {
        DWORD *q = s.ss[i];
        q[D3DSAMP_ADDRESSU] = q[D3DSAMP_ADDRESSV] = q[D3DSAMP_ADDRESSW] = D3DTADDRESS_WRAP;
        q[D3DSAMP_MAGFILTER] = q[D3DSAMP_MINFILTER] = D3DTEXF_POINT; q[D3DSAMP_MIPFILTER] = D3DTEXF_NONE; q[D3DSAMP_MAXANISOTROPY] = 1;
    }
    s.world = s.view = s.proj = IDENTITY;
    s.vp = { 0, 0, pp.BackBufferWidth, pp.BackBufferHeight, 0, 1 };
    s.scissor = { 0, 0, (LONG)pp.BackBufferWidth, (LONG)pp.BackBufferHeight };
}
void Device::make_targets()
{
    if (backbuffer) { if (rt == backbuffer) { rt->Release(); rt = nullptr; } backbuffer->Release(); }
    if (autodepth) { if (ds == autodepth) { ds->Release(); ds = nullptr; } autodepth->Release(); }
    backbuffer = new_target(pp.BackBufferWidth, pp.BackBufferHeight, D3DFMT_X8R8G8B8);
    backbuffer->fmt = pp.BackBufferFormat == D3DFMT_A8R8G8B8 ? D3DFMT_A8R8G8B8 : D3DFMT_X8R8G8B8;
    autodepth = pp.EnableAutoDepthStencil ? new_depth(pp.BackBufferWidth, pp.BackBufferHeight, pp.AutoDepthStencilFormat) : nullptr;
    if (rt) rt->Release();
    if (ds) ds->Release();
    rt = backbuffer; rt->AddRef();
    ds = autodepth; if (ds) ds->AddRef();
    fb_dirty = true;
    make_ms();
}
void Device::make_ms()
{
    if (ms_color) { glDeleteRenderbuffers(1, &ms_color); ms_color = 0; }
    if (ms_depth) { glDeleteRenderbuffers(1, &ms_depth); ms_depth = 0; }
    ms_newer = tex_newer = false;
    GLint most = 0; glGetIntegerv(GL_MAX_SAMPLES, &most);
    const char *env = getenv("SA_GL_MSAA");                 /* SA_GL_MSAA=N: N samples whatever the game asks; 0 = never */
    msaa = env ? atoi(env) : (int)pp.MultiSampleType;
    if (msaa > most) msaa = most;
    if (msaa < 2) { msaa = 0; return; }
    if (!ms_fbo) glGenFramebuffers(1, &ms_fbo);
    glGenRenderbuffers(1, &ms_color); glBindRenderbuffer(GL_RENDERBUFFER, ms_color);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, msaa, GL_RGBA8, backbuffer->w, backbuffer->h);
    glGenRenderbuffers(1, &ms_depth); glBindRenderbuffer(GL_RENDERBUFFER, ms_depth);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, msaa, GL_DEPTH24_STENCIL8, backbuffer->w, backbuffer->h);
    glBindFramebuffer(GL_FRAMEBUFFER, ms_fbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, ms_color);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, ms_depth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { LOG("OpenGL renderer: anti-aliasing with %d samples is not possible here; drawing without", msaa); msaa = 0; }
    else { glEnable(GL_MULTISAMPLE); LOG("OpenGL renderer: anti-aliasing with %d samples", msaa); }
    glBindFramebuffer(GL_FRAMEBUFFER, 0); c.valid = false;
}
/* Bring the back buffer's texture up to date with what was drawn into the multisampled copy. */
void Device::ms_resolve()
{
    if (!msaa || !ms_newer) return;
    ms_newer = false;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, ms_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo2);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, backbuffer->tex, 0);
    glDisable(GL_SCISSOR_TEST); glColorMask(1, 1, 1, 1);
    glBlitFramebuffer(0, 0, backbuffer->w, backbuffer->h, 0, 0, backbuffer->w, backbuffer->h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0); c.valid = false; fb_dirty = true;
}
/* The other way round, after something wrote to the texture directly. */
void Device::ms_refill()
{
    if (!msaa || !tex_newer) return;
    tex_newer = false;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo2);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, backbuffer->tex, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ms_fbo);
    glDisable(GL_SCISSOR_TEST); glColorMask(1, 1, 1, 1);
    glBlitFramebuffer(0, 0, backbuffer->w, backbuffer->h, 0, 0, backbuffer->w, backbuffer->h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0); c.valid = false; fb_dirty = true;
}
bool Device::init(SDL_Window *w, D3DPRESENT_PARAMETERS *p)
{
    window = w; pp = *p;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3); SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1); SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    setenv("mesa_glthread", "true", 0);                     /* Mesa: hand OpenGL calls to a second thread; worth a lot with this many small draws */
    ctx = SDL_GL_CreateContext(window);
    if (!ctx) { LOG("OpenGL renderer: no OpenGL 3.3 context (%s)", SDL_GetError()); return false; }
    SDL_GL_MakeCurrent(window, ctx);
    if (!load_gl()) return false;
    const char *renderer = (const char *)glGetString(GL_RENDERER), *version = (const char *)glGetString(GL_VERSION);
    LOG("OpenGL renderer on %s, OpenGL %s", renderer ? renderer : "?", version ? version : "?");
    if (renderer && (strstr(renderer, "llvmpipe") || strstr(renderer, "softpipe") || strstr(renderer, "SwiftShader")))
        LOG("WARNING: that is a software renderer: the processor draws the picture, not the graphics card, and the game will be very slow. Check the graphics driver.");
    SDL_GL_SetSwapInterval(vsync());
    if (SDL_GL_ExtensionSupported("GL_EXT_texture_filter_anisotropic") || SDL_GL_ExtensionSupported("GL_ARB_texture_filter_anisotropic")) {
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &anisotropy_max);
        force_aniso = getenv("SA_ANISO") ? atoi(getenv("SA_ANISO")) : 4;
    }
    if (!pp.BackBufferWidth || !pp.BackBufferHeight) { int ww, wh; SDL_GetWindowSizeInPixels(window, &ww, &wh); pp.BackBufferWidth = ww; pp.BackBufferHeight = wh; }
    glGenFramebuffers(1, &fbo); glGenFramebuffers(1, &fbo2); glGenVertexArrays(1, &vao); glBindVertexArray(vao);
    glGenBuffers(1, &scratch_vb); glGenBuffers(1, &scratch_ib); glGenSamplers(8, samplers);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_PACK_ALIGNMENT, 1);
    for (int i = 0; i < 8; i++) glBindSampler(i, samplers[i]);
    make_targets(); defaults(); forget();
    return true;
}
HRESULT Device::Reset(D3DPRESENT_PARAMETERS *p)
{
    pp = *p;
    if (!pp.BackBufferWidth || !pp.BackBufferHeight) { int ww, wh; SDL_GetWindowSizeInPixels(window, &ww, &wh); pp.BackBufferWidth = ww; pp.BackBufferHeight = wh; }
    for (int i = 0; i < 8; i++) SetTexture(i, nullptr);
    for (int i = 0; i < 4; i++) SetStreamSource(i, nullptr, 0, 0);
    SetIndices(nullptr);
    make_targets(); defaults(); forget();
    SDL_GL_SetSwapInterval(vsync());
    return D3D_OK;
}
void Device::bind_fb()
{
    if (msaa && rt == backbuffer && ds == autodepth && autodepth) {      /* the usual case: scene and interface drawn to the back buffer */
        ms_refill();
        glBindFramebuffer(GL_FRAMEBUFFER, ms_fbo); fb_dirty = false; ms_newer = true;
        return;
    }
    if (msaa) { ms_resolve(); if (rt == backbuffer) tex_newer = true; }
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    if (!fb_dirty) return;
    fb_dirty = false;
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rt->gl_texture(), rt->gl_level());
    bool fits = ds && ds->w >= rt->w && ds->h >= rt->h;
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, fits ? ds->rbo : 0);
}
void gl9_read_target(Surface *sf, void *dst)
{
    Device *d = the_device; Format f; format_of(sf->fmt, &f);
    if (sf == d->backbuffer) d->ms_resolve();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, d->fbo2);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sf->gl_texture(), sf->gl_level());
    glReadPixels(0, 0, sf->w, sf->h, f.format == GL_RGB ? GL_RGB : GL_BGRA, f.type, dst);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0); d->c.valid = false;
}
HRESULT Device::GetRenderTargetData(IDirect3DSurface9 *src_, IDirect3DSurface9 *dst_)
{
    Surface *src = (Surface *)src_, *dst = (Surface *)dst_; Format f;
    if (!src || !dst || src->kind == Surface::DEPTH || !format_of(dst->fmt, &f) || f.block || dst->w != src->w || dst->h != src->h) return D3DERR_INVALIDCALL;
    if (dst->mem.empty()) dst->mem.resize(level_size(f, dst->w, dst->h));
    if (src == backbuffer) ms_resolve();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo2);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src->gl_texture(), src->gl_level());
    glReadPixels(0, 0, src->w, src->h, f.format == GL_RGB ? GL_RGB : GL_BGRA, f.type, dst->mem.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0); c.valid = false;
    if (dst->kind != Surface::MEMORY) { dst->lock_ro = false; dst->UnlockRect(); }
    return D3D_OK;
}
HRESULT Device::StretchRect(IDirect3DSurface9 *src_, const RECT *sr, IDirect3DSurface9 *dst_, const RECT *dr, D3DTEXTUREFILTERTYPE filter)
{
    Surface *src = (Surface *)src_, *dst = (Surface *)dst_;
    if (!src || !dst || src->kind == Surface::DEPTH || dst->kind == Surface::DEPTH || src->kind == Surface::MEMORY || dst->kind == Surface::MEMORY) return gl9_todo("Device::StretchRect between these surface kinds", D3D_OK);
    RECT a = sr ? *sr : RECT{ 0, 0, (LONG)src->w, (LONG)src->h }, b = dr ? *dr : RECT{ 0, 0, (LONG)dst->w, (LONG)dst->h };
    if (msaa && (src == backbuffer || dst == backbuffer)) { ms_resolve(); if (dst == backbuffer) tex_newer = true; }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo2);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src->gl_texture(), src->gl_level());
    static GLuint fbo3; if (!fbo3) glGenFramebuffers(1, &fbo3);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo3);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst->gl_texture(), dst->gl_level());
    glDisable(GL_SCISSOR_TEST); glColorMask(1, 1, 1, 1);
    glBlitFramebuffer(a.left, a.top, a.right, a.bottom, b.left, b.top, b.right, b.bottom, GL_COLOR_BUFFER_BIT, filter >= D3DTEXF_LINEAR ? GL_LINEAR : GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0); c.valid = false;
    return D3D_OK;
}
HRESULT Device::ColorFill(IDirect3DSurface9 *surface, const RECT *rc, D3DCOLOR c)
{
    Surface *t = (Surface *)surface;
    if (!t || t->kind == Surface::DEPTH || t->kind == Surface::MEMORY) return gl9_todo("Device::ColorFill on this surface kind", D3D_OK);
    if (msaa && t == backbuffer) { ms_resolve(); tex_newer = true; }
    glBindFramebuffer(GL_FRAMEBUFFER, fbo2);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->gl_texture(), t->gl_level());
    if (rc) { glEnable(GL_SCISSOR_TEST); glScissor(rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top); } else glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1);
    glClearColor(((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, (c >> 24) / 255.f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0); this->c.valid = false;
    return D3D_OK;
}
HRESULT Device::Clear(DWORD count, const D3DRECT *rects, DWORD flags, D3DCOLOR c, float z, DWORD stencil)
{
    bind_fb(); this->c.valid = false;
    GLbitfield mask = 0;
    if (flags & D3DCLEAR_TARGET) { mask |= GL_COLOR_BUFFER_BIT; glClearColor(((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, (c >> 24) / 255.f); glColorMask(1, 1, 1, 1); }
    if ((flags & D3DCLEAR_ZBUFFER) && ds) { mask |= GL_DEPTH_BUFFER_BIT; glClearDepth(z); glDepthMask(GL_TRUE); }
    if ((flags & D3DCLEAR_STENCIL) && ds) { mask |= GL_STENCIL_BUFFER_BIT; glClearStencil(stencil); glStencilMask(0xff); }
    glEnable(GL_SCISSOR_TEST);
    if (!count || !rects) { glScissor(s.vp.X, s.vp.Y, s.vp.Width, s.vp.Height); glClear(mask); }
    else for (DWORD i = 0; i < count; i++) {                 /* each rectangle, cut to the viewport */
        LONG x1 = rects[i].x1 > (LONG)s.vp.X ? rects[i].x1 : (LONG)s.vp.X, y1 = rects[i].y1 > (LONG)s.vp.Y ? rects[i].y1 : (LONG)s.vp.Y;
        LONG x2 = rects[i].x2 < (LONG)(s.vp.X + s.vp.Width) ? rects[i].x2 : (LONG)(s.vp.X + s.vp.Width), y2 = rects[i].y2 < (LONG)(s.vp.Y + s.vp.Height) ? rects[i].y2 : (LONG)(s.vp.Y + s.vp.Height);
        if (x2 > x1 && y2 > y1) { glScissor(x1, y1, x2 - x1, y2 - y1); glClear(mask); }
    }
    return D3D_OK;
}
HRESULT Device::Present(const RECT *, const RECT *, HWND, const RGNDATA *)
{
    int ww = pp.BackBufferWidth, wh = pp.BackBufferHeight;
    SDL_GetWindowSizeInPixels(window, &ww, &wh);
    ms_resolve();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo2);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, backbuffer->tex, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST); glColorMask(1, 1, 1, 1);
    /* the picture is stored top row first, which OpenGL takes for the bottom: flip it on the way out */
    glBlitFramebuffer(0, 0, backbuffer->w, backbuffer->h, 0, wh, ww, 0, GL_COLOR_BUFFER_BIT, (ww == (int)backbuffer->w && wh == (int)backbuffer->h) ? GL_NEAREST : GL_LINEAR);
    SDL_GL_SwapWindow(window);
    c.valid = false;
    GLenum e = glGetError();
    if (e) { static int n; if (n++ < 5) LOG("OpenGL renderer: the driver reported error %#x during this frame", e); }
    return D3D_OK;
}

/* Everything a draw call depends on apart from the vertices. Each group is sent only when it differs from what was sent last. */
void Device::apply_states(bool rhw)
{
    const DWORD *r = s.rs;
    bool all = !c.valid;
    if (fb_dirty || all) bind_fb();
    if (all || c.vp[0] != s.vp.X || c.vp[1] != s.vp.Y || c.vp[2] != s.vp.Width || c.vp[3] != s.vp.Height) {
        glViewport(s.vp.X, s.vp.Y, s.vp.Width, s.vp.Height); c.vp[0] = s.vp.X; c.vp[1] = s.vp.Y; c.vp[2] = s.vp.Width; c.vp[3] = s.vp.Height;
    }
    if (all || c.zr[0] != s.vp.MinZ || c.zr[1] != s.vp.MaxZ) { glDepthRange(s.vp.MinZ, s.vp.MaxZ); c.zr[0] = s.vp.MinZ; c.zr[1] = s.vp.MaxZ; }
    int scissor_on = r[D3DRS_SCISSORTESTENABLE] != 0;
    if (all || c.scissor_on != scissor_on || (scissor_on && memcmp(c.sc, &s.scissor, sizeof c.sc))) {
        if (scissor_on) { glEnable(GL_SCISSOR_TEST); glScissor(s.scissor.left, s.scissor.top, s.scissor.right - s.scissor.left, s.scissor.bottom - s.scissor.top); memcpy(c.sc, &s.scissor, sizeof c.sc); }
        else glDisable(GL_SCISSOR_TEST);
        c.scissor_on = scissor_on;
    }
    int depth_on = r[D3DRS_ZENABLE] && ds;
    if (all || c.depth_on != depth_on || (depth_on && (c.zfunc != r[D3DRS_ZFUNC] || c.zwrite != r[D3DRS_ZWRITEENABLE]))) {
        if (depth_on) { glEnable(GL_DEPTH_TEST); glDepthFunc(compare(r[D3DRS_ZFUNC])); glDepthMask(r[D3DRS_ZWRITEENABLE] ? GL_TRUE : GL_FALSE); c.zfunc = r[D3DRS_ZFUNC]; c.zwrite = r[D3DRS_ZWRITEENABLE]; }
        else glDisable(GL_DEPTH_TEST);
        c.depth_on = depth_on;
    }
    int blend_on = r[D3DRS_ALPHABLENDENABLE] != 0;
    if (all || c.blend_on != blend_on || (blend_on && (c.sb != r[D3DRS_SRCBLEND] || c.db != r[D3DRS_DESTBLEND] || c.bop != r[D3DRS_BLENDOP]))) {
        if (blend_on) {
            glEnable(GL_BLEND);
            glBlendFunc(blend_factor(r[D3DRS_SRCBLEND]), blend_factor(r[D3DRS_DESTBLEND]));
            DWORD op = r[D3DRS_BLENDOP];
            glBlendEquation(op == D3DBLENDOP_SUBTRACT ? GL_FUNC_SUBTRACT : op == D3DBLENDOP_REVSUBTRACT ? GL_FUNC_REVERSE_SUBTRACT : op == D3DBLENDOP_MIN ? GL_MIN : op == D3DBLENDOP_MAX ? GL_MAX : GL_FUNC_ADD);
            c.sb = r[D3DRS_SRCBLEND]; c.db = r[D3DRS_DESTBLEND]; c.bop = op;
        } else glDisable(GL_BLEND);
        c.blend_on = blend_on;
    }
    /* Direct3D's clockwise front faces look counter-clockwise in the upside-down picture, which is OpenGL's default front */
    int cull = r[D3DRS_CULLMODE] == D3DCULL_NONE || rhw ? 0 : r[D3DRS_CULLMODE] == D3DCULL_CCW ? 1 : 2;
    if (all || c.cull != cull) {
        if (!cull) glDisable(GL_CULL_FACE); else { glEnable(GL_CULL_FACE); glFrontFace(GL_CCW); glCullFace(cull == 1 ? GL_BACK : GL_FRONT); }
        c.cull = cull;
    }
    DWORD cw = r[D3DRS_COLORWRITEENABLE];
    if (all || c.cw != cw) { glColorMask(cw & 1, (cw >> 1) & 1, (cw >> 2) & 1, (cw >> 3) & 1); c.cw = cw; }
    int stencil_on = r[D3DRS_STENCILENABLE] && ds;
    DWORD st[7] = { r[D3DRS_STENCILFUNC], r[D3DRS_STENCILREF], r[D3DRS_STENCILMASK], r[D3DRS_STENCILFAIL], r[D3DRS_STENCILZFAIL], r[D3DRS_STENCILPASS], r[D3DRS_STENCILWRITEMASK] };
    if (all || c.stencil_on != stencil_on || (stencil_on && memcmp(c.st, st, sizeof st))) {
        if (stencil_on) {
            glEnable(GL_STENCIL_TEST);
            glStencilFunc(compare(st[0]), st[1], st[2]); glStencilOp(stencil_op(st[3]), stencil_op(st[4]), stencil_op(st[5])); glStencilMask(st[6]);
            memcpy(c.st, st, sizeof st);
        } else glDisable(GL_STENCIL_TEST);
        c.stencil_on = stencil_on;
    }
    if (all || c.fill != r[D3DRS_FILLMODE]) { glPolygonMode(GL_FRONT_AND_BACK, r[D3DRS_FILLMODE] == D3DFILL_WIREFRAME ? GL_LINE : r[D3DRS_FILLMODE] == D3DFILL_POINT ? GL_POINT : GL_FILL); c.fill = r[D3DRS_FILLMODE]; }
    float bias = as_float(r[D3DRS_DEPTHBIAS]), slope = as_float(r[D3DRS_SLOPESCALEDEPTHBIAS]);
    if (all || c.bias != bias || c.slope != slope) {
        if (bias != 0 || slope != 0) { glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(slope, bias * 16777216.0f); } else glDisable(GL_POLYGON_OFFSET_FILL);
        c.bias = bias; c.slope = slope;
    }
    for (int i = 0; i < 8; i++) {
        Texture *t = (Texture *)s.tex[i];
        GLuint name = t && t->GetType() == D3DRTYPE_TEXTURE ? t->tex : 0;
        if (c.tex[i] != name) { glActiveTexture(GL_TEXTURE0 + i); glBindTexture(GL_TEXTURE_2D, name); c.tex[i] = name; }
        if (!t) continue;
        const DWORD *q = s.ss[i]; GLuint sm = samplers[i];
        bool mip = q[D3DSAMP_MIPFILTER] != D3DTEXF_NONE && t->levels > 1;
        DWORD aniso = q[D3DSAMP_MINFILTER] == D3DTEXF_ANISOTROPIC || q[D3DSAMP_MAGFILTER] == D3DTEXF_ANISOTROPIC ? (q[D3DSAMP_MAXANISOTROPY] ? q[D3DSAMP_MAXANISOTROPY] : 1) : 1;
        if (force_aniso > aniso && mip && q[D3DSAMP_MINFILTER] >= D3DTEXF_LINEAR) aniso = force_aniso;   /* sharper ground at a slant */
        DWORD want[8] = { q[D3DSAMP_ADDRESSU], q[D3DSAMP_ADDRESSV], q[D3DSAMP_MINFILTER], q[D3DSAMP_MAGFILTER], mip ? q[D3DSAMP_MIPFILTER] : 0, q[D3DSAMP_BORDERCOLOR], aniso, q[D3DSAMP_MIPMAPLODBIAS] };
        if (c.samp_valid[i] && !memcmp(c.samp[i], want, sizeof want)) continue;
        memcpy(c.samp[i], want, sizeof want); c.samp_valid[i] = true;
        glSamplerParameteri(sm, GL_TEXTURE_WRAP_S, address_mode(want[0])); glSamplerParameteri(sm, GL_TEXTURE_WRAP_T, address_mode(want[1]));
        bool lin = want[2] >= D3DTEXF_LINEAR, miplin = want[4] >= D3DTEXF_LINEAR;
        glSamplerParameteri(sm, GL_TEXTURE_MIN_FILTER, !mip ? (lin ? GL_LINEAR : GL_NEAREST) : lin ? (miplin ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR_MIPMAP_NEAREST) : (miplin ? GL_NEAREST_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST));
        glSamplerParameteri(sm, GL_TEXTURE_MAG_FILTER, want[3] >= D3DTEXF_LINEAR ? GL_LINEAR : GL_NEAREST);
        if (anisotropy_max > 1) glSamplerParameterf(sm, GL_TEXTURE_MAX_ANISOTROPY_EXT, (float)want[6] < anisotropy_max ? (float)want[6] : anisotropy_max);
        glSamplerParameterf(sm, GL_TEXTURE_LOD_BIAS, as_float(want[7]));
        if (want[0] == D3DTADDRESS_BORDER || want[1] == D3DTADDRESS_BORDER) {
            DWORD b = want[5]; float bc[4] = { ((b >> 16) & 255) / 255.f, ((b >> 8) & 255) / 255.f, (b & 255) / 255.f, (b >> 24) / 255.f };
            glSamplerParameterfv(sm, GL_TEXTURE_BORDER_COLOR, bc);
        }
    }
    c.valid = true;
}

bool Device::prepare_draw(const Layout &l, const Stream *streams, GLuint override_vb, UINT override_stride)
{
    draws++;
    VertexShader *vsh = l.rhw ? nullptr : s.vs;             /* vertices already in screen space bypass the vertex shader */
    PixelShader *psh = s.ps;
    if ((vsh && !vsh->tr.ok) || (psh && !psh->tr.ok)) { skipped_shader_draws++; return false; }
    const DWORD *r = s.rs;
    FFKey k; memset(&k, 0, sizeof k);
    k.rhw = l.rhw; k.has_normal = l.has[A_NORMAL]; k.has_c0 = l.has[A_COLOR0]; k.has_c1 = l.has[A_COLOR1];
    k.lighting = r[D3DRS_LIGHTING] && !l.rhw; k.normalize = r[D3DRS_NORMALIZENORMALS] != 0; k.specular = r[D3DRS_SPECULARENABLE] != 0; k.colorvertex = r[D3DRS_COLORVERTEX] != 0;
    k.src_diffuse = (uint8_t)r[D3DRS_DIFFUSEMATERIALSOURCE]; k.src_specular = (uint8_t)r[D3DRS_SPECULARMATERIALSOURCE]; k.src_ambient = (uint8_t)r[D3DRS_AMBIENTMATERIALSOURCE]; k.src_emissive = (uint8_t)r[D3DRS_EMISSIVEMATERIALSOURCE];
    k.fog = r[D3DRS_FOGENABLE] && !l.rhw; k.fog_mode = (uint8_t)(r[D3DRS_FOGTABLEMODE] ? r[D3DRS_FOGTABLEMODE] : r[D3DRS_FOGVERTEXMODE]); if (k.fog && !k.fog_mode) k.fog = 0;
    k.alpha_func = r[D3DRS_ALPHATESTENABLE] ? (uint8_t)r[D3DRS_ALPHAFUNC] : 0;
    if (vsh) {
        k.vs_id = vsh->id; k.lighting = k.has_normal = k.has_c0 = k.has_c1 = k.normalize = k.colorvertex = 0;
        k.src_diffuse = k.src_specular = k.src_ambient = k.src_emissive = 0;
        k.fog = r[D3DRS_FOGENABLE] != 0; k.fog_vs = !r[D3DRS_FOGTABLEMODE]; if (k.fog_vs) k.fog_mode = 0;
    }
    if (psh) { k.ps_id = psh->id; k.specular = 0; if (psh->tr.major >= 3) k.fog = 0; }
    if (k.lighting) for (int i = 0; i < 8; i++) k.light_type[i] = s.light_on[i] ? (uint8_t)s.light[i].Type : 0;
    for (int i = 0; i < 8 && !(vsh && psh); i++) {
        const DWORD *t = s.tss[i];
        if (psh) {                                           /* a pixel shader reads every texture coordinate: pass all of them on */
            StageKey &q = k.st[k.nstages++];
            q.tci_index = (uint8_t)(t[D3DTSS_TEXCOORDINDEX] & 7); q.tci_gen = l.rhw ? 0 : (uint8_t)((t[D3DTSS_TEXCOORDINDEX] >> 16) & 3);
            q.ttf = l.rhw ? 0 : (uint8_t)(t[D3DTSS_TEXTURETRANSFORMFLAGS] & 7); q.tcsize = l.tcsize[q.tci_index];
            continue;
        }
        if (t[D3DTSS_COLOROP] == D3DTOP_DISABLE) break;
        StageKey &q = k.st[k.nstages++];
        q.cop = (uint8_t)t[D3DTSS_COLOROP]; q.ca1 = (uint8_t)t[D3DTSS_COLORARG1]; q.ca2 = (uint8_t)t[D3DTSS_COLORARG2]; q.ca0 = (uint8_t)t[D3DTSS_COLORARG0];
        q.aop = (uint8_t)t[D3DTSS_ALPHAOP]; q.aa1 = (uint8_t)t[D3DTSS_ALPHAARG1]; q.aa2 = (uint8_t)t[D3DTSS_ALPHAARG2]; q.aa0 = (uint8_t)t[D3DTSS_ALPHAARG0];
        q.tci_index = (uint8_t)(t[D3DTSS_TEXCOORDINDEX] & 7); q.tci_gen = l.rhw ? 0 : (uint8_t)((t[D3DTSS_TEXCOORDINDEX] >> 16) & 3);
        q.ttf = l.rhw ? 0 : (uint8_t)(t[D3DTSS_TEXTURETRANSFORMFLAGS] & 7) | (uint8_t)((t[D3DTSS_TEXTURETRANSFORMFLAGS] & D3DTTFF_PROJECTED) ? 0x80 : 0);
        q.tcsize = l.tcsize[q.tci_index]; q.has_tex = s.tex[i] != nullptr; q.result_temp = t[D3DTSS_RESULTARG] == D3DTA_TEMP;
    }
    Program *p = current;
    if (!last_key_valid || memcmp(&k, &last_key, sizeof k)) {
        std::string key((const char *)&k, sizeof k);
        auto it = programs.find(key);
        if (it == programs.end()) { it = programs.emplace(key, build_program(k, vsh ? &vsh->tr : nullptr, psh ? &psh->tr : nullptr)).first; c.program = it->second.id; }   /* building leaves it in use */
        p = current = &it->second; last_key = k; last_key_valid = true;
    }
    if (c.program != p->id) { glUseProgram(p->id); c.program = p->id; }

    apply_states(l.rhw);
    /* uniforms */
    bool first = !p->sent; p->sent = true;
    /* Direct3D 9 puts pixel centres on whole coordinates and OpenGL on halves, for vertices given in screen pixels as much
     * as for transformed ones: without the half pixel a screen-sized textured rectangle samples between texels and softens the picture. */
    float vp[4] = { l.rhw ? 2.0f / s.vp.Width : 0, l.rhw ? 2.0f / s.vp.Height : 0, 1.0f / s.vp.Width, 1.0f / s.vp.Height };
    if (p->u_vp >= 0 && (first || memcmp(vp, p->vp, sizeof vp))) { glUniform4fv(p->u_vp, 1, vp); memcpy(p->vp, vp, sizeof vp); }
    if (vsh && p->u_vc >= 0 && (first || p->vc_gen != vsc_gen)) { glUniform4fv(p->u_vc, vsh->tr.nconst ? vsh->tr.nconst : 1, s.vsc[0]); p->vc_gen = vsc_gen; }
    if (psh && p->u_pc >= 0 && (first || p->pc_gen != psc_gen)) { glUniform4fv(p->u_pc, psh->tr.nconst ? psh->tr.nconst : 1, s.psc[0]); p->pc_gen = psc_gen; }
    if (!l.rhw && !vsh) {
        D3DMATRIX wv = mul(s.world, s.view);
        if (p->u_wv >= 0 && (first || memcmp(&wv, &p->wv, sizeof wv))) { glUniformMatrix4fv(p->u_wv, 1, GL_FALSE, &wv.m[0][0]); p->wv = wv; }
        if (p->u_proj >= 0 && (first || memcmp(&s.proj, &p->proj, sizeof s.proj))) { glUniformMatrix4fv(p->u_proj, 1, GL_FALSE, &s.proj.m[0][0]); p->proj = s.proj; }
        if (p->uses_texmat && p->u_texmat >= 0 && (first || memcmp(s.texmat, p->texmat, sizeof s.texmat))) { glUniformMatrix4fv(p->u_texmat, 8, GL_FALSE, &s.texmat[0].m[0][0]); memcpy(p->texmat, s.texmat, sizeof s.texmat); }
    }
    if (k.lighting) {
        const D3DMATERIAL9 &m = s.material;
        if (first || memcmp(&m, &p->mat, sizeof m)) {
            if (p->u_mat_diffuse >= 0) glUniform4fv(p->u_mat_diffuse, 1, &m.Diffuse.r);
            if (p->u_mat_ambient >= 0) glUniform4fv(p->u_mat_ambient, 1, &m.Ambient.r);
            if (p->u_mat_specular >= 0) glUniform4fv(p->u_mat_specular, 1, &m.Specular.r);
            if (p->u_mat_emissive >= 0) glUniform4fv(p->u_mat_emissive, 1, &m.Emissive.r);
            if (p->u_mat_power >= 0) glUniform1f(p->u_mat_power, m.Power);
            p->mat = m;
        }
        if (first || p->ambient != r[D3DRS_AMBIENT]) { color4(p->u_ambient, r[D3DRS_AMBIENT]); p->ambient = r[D3DRS_AMBIENT]; }
        bool lights_same = !first && !memcmp(&s.view, &p->view, sizeof s.view);
        for (int i = 0; i < 8 && lights_same; i++) if (k.light_type[i] && memcmp(&s.light[i], &p->light[i], sizeof s.light[i])) lights_same = false;
        if (!lights_same) {
            float lpos[8][4] = {}, ldir[8][4] = {}, ldiff[8][4] = {}, lspec[8][4] = {}, lamb[8][4] = {}, latt[8][4] = {}, lspot[8][4] = {};
            const D3DMATRIX &v = s.view;
            for (int i = 0; i < 8; i++) {
                if (!k.light_type[i]) continue;
                const D3DLIGHT9 &L = s.light[i]; p->light[i] = L;
                for (int j = 0; j < 3; j++) {                /* into view space, where the lighting is worked out */
                    lpos[i][j] = L.Position.x * v.m[0][j] + L.Position.y * v.m[1][j] + L.Position.z * v.m[2][j] + v.m[3][j];
                    ldir[i][j] = L.Direction.x * v.m[0][j] + L.Direction.y * v.m[1][j] + L.Direction.z * v.m[2][j];
                }
                float n = sqrtf(ldir[i][0] * ldir[i][0] + ldir[i][1] * ldir[i][1] + ldir[i][2] * ldir[i][2]);
                if (n > 0) for (int j = 0; j < 3; j++) ldir[i][j] /= n;
                memcpy(ldiff[i], &L.Diffuse, 16); memcpy(lspec[i], &L.Specular, 16); memcpy(lamb[i], &L.Ambient, 16);
                latt[i][0] = L.Attenuation0; latt[i][1] = L.Attenuation1; latt[i][2] = L.Attenuation2; latt[i][3] = L.Range;
                lspot[i][0] = cosf(L.Theta / 2); lspot[i][1] = cosf(L.Phi / 2); lspot[i][2] = L.Falloff;
            }
            p->view = s.view;
            if (p->u_lpos >= 0) glUniform4fv(p->u_lpos, 8, lpos[0]);
            if (p->u_ldir >= 0) glUniform4fv(p->u_ldir, 8, ldir[0]);
            if (p->u_ldiff >= 0) glUniform4fv(p->u_ldiff, 8, ldiff[0]);
            if (p->u_lspec >= 0) glUniform4fv(p->u_lspec, 8, lspec[0]);
            if (p->u_lamb >= 0) glUniform4fv(p->u_lamb, 8, lamb[0]);
            if (p->u_latt >= 0) glUniform4fv(p->u_latt, 8, latt[0]);
            if (p->u_lspot >= 0) glUniform4fv(p->u_lspot, 8, lspot[0]);
        }
    }
    if (k.fog && p->u_fog >= 0) {
        float start = as_float(r[D3DRS_FOGSTART]), end = as_float(r[D3DRS_FOGEND]);
        float fog[4] = { start, end, end != start ? 1.0f / (end - start) : 0.0f, as_float(r[D3DRS_FOGDENSITY]) };
        if (first || memcmp(fog, p->fog, sizeof fog)) { glUniform4fv(p->u_fog, 1, fog); memcpy(p->fog, fog, sizeof fog); }
        if (first || p->fogcolor != r[D3DRS_FOGCOLOR]) { color4(p->u_fogcolor, r[D3DRS_FOGCOLOR]); p->fogcolor = r[D3DRS_FOGCOLOR]; }
    }
    if (p->u_alpharef >= 0 && (first || p->alpharef != (r[D3DRS_ALPHAREF] & 255))) { glUniform1f(p->u_alpharef, (float)(r[D3DRS_ALPHAREF] & 255)); p->alpharef = r[D3DRS_ALPHAREF] & 255; }
    if (p->u_tfactor >= 0 && (first || p->tfactor != r[D3DRS_TEXTUREFACTOR])) { color4(p->u_tfactor, r[D3DRS_TEXTUREFACTOR]); p->tfactor = r[D3DRS_TEXTUREFACTOR]; }

    /* vertex attributes: unchanged if the layout and the buffers behind it are the same as for the last draw */
    bool same = c.attribs_valid && c.layout == l.id && c.ovb == override_vb && c.ostride == override_stride;
    if (same && !override_vb) for (int i = 0; i < 4; i++) if (c.vbuf[i] != (streams[i].vb ? streams[i].vb->buf : 0) || c.voff[i] != streams[i].offset || c.vstride[i] != streams[i].stride) same = false;
    if (same) return true;
    c.attribs_valid = true; c.layout = l.id; c.ovb = override_vb; c.ostride = override_stride;
    for (int i = 0; i < 4; i++) { c.vbuf[i] = streams[i].vb ? streams[i].vb->buf : 0; c.voff[i] = streams[i].offset; c.vstride[i] = streams[i].stride; }
    bool used[16] = {};
    for (const auto &e : l.el) {
        int a = attrib_of(e);
        if (a < 0) continue;
        GLuint loc = a == A_POS ? 0 : a == A_WEIGHT ? 1 : a == A_NORMAL ? 2 : a == A_COLOR0 ? 3 : a == A_COLOR1 ? 4 : a == A_INDICES ? 13 : a == A_PSIZE ? 14 : 5 + (a - A_TEX0);
        GLuint buf; UINT stride; size_t base;
        if (override_vb) { if (e.Stream) continue; buf = override_vb; stride = override_stride; base = 0; }
        else { const Stream &st = streams[e.Stream < 4 ? e.Stream : 0]; if (!st.vb) continue; buf = st.vb->buf; stride = st.stride; base = st.offset; }
        glBindBuffer(GL_ARRAY_BUFFER, buf);
        const void *ptr = (const void *)(base + e.Offset);
        switch (e.Type) {
        case D3DDECLTYPE_FLOAT1: glVertexAttribPointer(loc, 1, GL_FLOAT, GL_FALSE, stride, ptr); break;
        case D3DDECLTYPE_FLOAT2: glVertexAttribPointer(loc, 2, GL_FLOAT, GL_FALSE, stride, ptr); break;
        case D3DDECLTYPE_FLOAT3: glVertexAttribPointer(loc, 3, GL_FLOAT, GL_FALSE, stride, ptr); break;
        case D3DDECLTYPE_FLOAT4: glVertexAttribPointer(loc, 4, GL_FLOAT, GL_FALSE, stride, ptr); break;
        case D3DDECLTYPE_D3DCOLOR: glVertexAttribPointer(loc, GL_BGRA, GL_UNSIGNED_BYTE, GL_TRUE, stride, ptr); break;
        case D3DDECLTYPE_UBYTE4: glVertexAttribPointer(loc, 4, GL_UNSIGNED_BYTE, GL_FALSE, stride, ptr); break;
        case D3DDECLTYPE_UBYTE4N: glVertexAttribPointer(loc, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, ptr); break;
        case D3DDECLTYPE_SHORT2: glVertexAttribPointer(loc, 2, GL_SHORT, GL_FALSE, stride, ptr); break;
        case D3DDECLTYPE_SHORT4: glVertexAttribPointer(loc, 4, GL_SHORT, GL_FALSE, stride, ptr); break;
        case D3DDECLTYPE_SHORT2N: glVertexAttribPointer(loc, 2, GL_SHORT, GL_TRUE, stride, ptr); break;
        case D3DDECLTYPE_SHORT4N: glVertexAttribPointer(loc, 4, GL_SHORT, GL_TRUE, stride, ptr); break;
        case D3DDECLTYPE_USHORT2N: glVertexAttribPointer(loc, 2, GL_UNSIGNED_SHORT, GL_TRUE, stride, ptr); break;
        case D3DDECLTYPE_USHORT4N: glVertexAttribPointer(loc, 4, GL_UNSIGNED_SHORT, GL_TRUE, stride, ptr); break;
        case D3DDECLTYPE_FLOAT16_2: glVertexAttribPointer(loc, 2, GL_HALF_FLOAT, GL_FALSE, stride, ptr); break;
        case D3DDECLTYPE_FLOAT16_4: glVertexAttribPointer(loc, 4, GL_HALF_FLOAT, GL_FALSE, stride, ptr); break;
        default: continue;
        }
        glEnableVertexAttribArray(loc); used[loc] = true;
    }
    for (GLuint loc = 0; loc < 15; loc++) if (!used[loc]) glDisableVertexAttribArray(loc);
    return true;
}
static GLenum gl_mode(D3DPRIMITIVETYPE t) { static const GLenum m[] = { GL_POINTS, GL_POINTS, GL_LINES, GL_LINE_STRIP, GL_TRIANGLES, GL_TRIANGLE_STRIP, GL_TRIANGLE_FAN }; return (unsigned)t <= 6 ? m[t] : GL_TRIANGLES; }
static UINT vertex_count(D3DPRIMITIVETYPE t, UINT prims)
{
    switch (t) { case D3DPT_POINTLIST: return prims; case D3DPT_LINELIST: return prims * 2; case D3DPT_LINESTRIP: return prims + 1; case D3DPT_TRIANGLELIST: return prims * 3; default: return prims + 2; }
}
HRESULT Device::DrawPrimitive(D3DPRIMITIVETYPE type, UINT start, UINT count)
{
    if (!prepare_draw(layout(), s.stream, 0, 0)) return D3D_OK;
    glDrawArrays(gl_mode(type), start, vertex_count(type, count));
    return D3D_OK;
}
HRESULT Device::DrawIndexedPrimitive(D3DPRIMITIVETYPE type, INT base, UINT, UINT, UINT start, UINT count)
{
    IndexBuffer *ib = s.indices;
    if (!ib || !prepare_draw(layout(), s.stream, 0, 0)) return D3D_OK;
    if (c.ib != ib->buf) { glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib->buf); c.ib = ib->buf; }
    if (ib->dirty) { glBufferData(GL_ELEMENT_ARRAY_BUFFER, ib->size, ib->mem.data(), (ib->usage & D3DUSAGE_DYNAMIC) ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW); ib->dirty = false; }
    bool wide = ib->fmt == D3DFMT_INDEX32;
    glDrawElementsBaseVertex(gl_mode(type), vertex_count(type, count), wide ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, (const void *)(size_t)(start * (wide ? 4 : 2)), base);
    return D3D_OK;
}
HRESULT Device::DrawPrimitiveUP(D3DPRIMITIVETYPE type, UINT count, const void *data, UINT stride)
{
    UINT n = vertex_count(type, count);
    glBindBuffer(GL_ARRAY_BUFFER, scratch_vb); glBufferData(GL_ARRAY_BUFFER, (size_t)n * stride, data, GL_STREAM_DRAW);
    if (prepare_draw(layout(), s.stream, scratch_vb, stride)) glDrawArrays(gl_mode(type), 0, n);
    SetStreamSource(0, nullptr, 0, 0);                       /* as Direct3D does after a "UP" draw */
    return D3D_OK;
}
HRESULT Device::DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE type, UINT min, UINT nverts, UINT count, const void *idx, D3DFORMAT ifmt, const void *data, UINT stride)
{
    UINT n = vertex_count(type, count); bool wide = ifmt == D3DFMT_INDEX32;
    glBindBuffer(GL_ARRAY_BUFFER, scratch_vb); glBufferData(GL_ARRAY_BUFFER, (size_t)(min + nverts) * stride, data, GL_STREAM_DRAW);
    if (prepare_draw(layout(), s.stream, scratch_vb, stride)) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, scratch_ib); c.ib = scratch_ib; glBufferData(GL_ELEMENT_ARRAY_BUFFER, (size_t)n * (wide ? 4 : 2), idx, GL_STREAM_DRAW);
        glDrawElementsBaseVertex(gl_mode(type), n, wide ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, nullptr, 0);
    }
    SetStreamSource(0, nullptr, 0, 0); SetIndices(nullptr);
    return D3D_OK;
}

/* ---- the Direct3D object -------------------------------------------------------------------- */
struct Direct3D : StubIDirect3D9 {
    HRESULT RegisterSoftwareDevice(void *) override { return D3D_OK; }
    UINT GetAdapterCount() override { return 1; }
    HRESULT GetAdapterIdentifier(UINT, DWORD, D3DADAPTER_IDENTIFIER9 *id) override
    {
        memset(id, 0, 1100);                                 /* the 32-bit caller's structure ends 4 bytes before ours */
        snprintf(id->Driver, sizeof id->Driver, "gta_sa-linux OpenGL"); snprintf(id->Description, sizeof id->Description, "OpenGL 3.3 renderer"); snprintf(id->DeviceName, sizeof id->DeviceName, "\\\\.\\DISPLAY1");
        id->VendorId = 0x1002; id->DeviceId = 0x7300;
        return D3D_OK;
    }
    UINT GetAdapterModeCount(UINT, D3DFORMAT f) override { return f == D3DFMT_X8R8G8B8 ? 1 : 0; }
    HRESULT EnumAdapterModes(UINT a, D3DFORMAT f, UINT i, D3DDISPLAYMODE *m) override { if (i || f != D3DFMT_X8R8G8B8) return D3DERR_INVALIDCALL; return GetAdapterDisplayMode(a, m); }
    HRESULT GetAdapterDisplayMode(UINT, D3DDISPLAYMODE *m) override
    {
        const SDL_DisplayMode *dm = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay());
        m->Width = dm ? dm->w : 1920; m->Height = dm ? dm->h : 1080; m->RefreshRate = dm && dm->refresh_rate > 1 ? (UINT)(dm->refresh_rate + 0.5f) : 60; m->Format = D3DFMT_X8R8G8B8;
        return D3D_OK;
    }
    HRESULT CheckDeviceType(UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, WINBOOL) override { return D3D_OK; }
    HRESULT CheckDeviceFormat(UINT, D3DDEVTYPE, D3DFORMAT, DWORD usage, D3DRESOURCETYPE type, D3DFORMAT f) override
    {
        Format g;
        if (usage & D3DUSAGE_DEPTHSTENCIL) return depth_format(f) && type == D3DRTYPE_SURFACE ? D3D_OK : D3DERR_NOTAVAILABLE;
        if (type != D3DRTYPE_TEXTURE && type != D3DRTYPE_SURFACE) return D3DERR_NOTAVAILABLE;      /* cube and volume textures come later */
        if (!format_of(f, &g)) return D3DERR_NOTAVAILABLE;
        if ((usage & D3DUSAGE_RENDERTARGET) && (g.block || g.swizzle)) return D3DERR_NOTAVAILABLE;
        return D3D_OK;
    }
    HRESULT CheckDeviceMultiSampleType(UINT, D3DDEVTYPE, D3DFORMAT, WINBOOL, D3DMULTISAMPLE_TYPE t, DWORD *q) override { if (q) *q = 1; return t == D3DMULTISAMPLE_NONE || t == D3DMULTISAMPLE_2_SAMPLES || t == D3DMULTISAMPLE_4_SAMPLES || t == D3DMULTISAMPLE_8_SAMPLES ? D3D_OK : D3DERR_NOTAVAILABLE;   /* clamped to what the card has when the device is made */ }
    HRESULT CheckDepthStencilMatch(UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, D3DFORMAT d) override { return depth_format(d) ? D3D_OK : D3DERR_NOTAVAILABLE; }
    HRESULT CheckDeviceFormatConversion(UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT) override { return D3D_OK; }
    HRESULT GetDeviceCaps(UINT, D3DDEVTYPE, D3DCAPS9 *c) override
    {
        memset(c, 0, sizeof *c);
        c->DeviceType = D3DDEVTYPE_HAL;
        c->Caps2 = D3DCAPS2_FULLSCREENGAMMA | D3DCAPS2_DYNAMICTEXTURES | D3DCAPS2_CANAUTOGENMIPMAP;
        c->Caps3 = D3DCAPS3_ALPHA_FULLSCREEN_FLIP_OR_DISCARD | D3DCAPS3_COPY_TO_VIDMEM | D3DCAPS3_COPY_TO_SYSTEMMEM;
        c->PresentationIntervals = D3DPRESENT_INTERVAL_IMMEDIATE | D3DPRESENT_INTERVAL_ONE;
        c->DevCaps = D3DDEVCAPS_EXECUTESYSTEMMEMORY | D3DDEVCAPS_EXECUTEVIDEOMEMORY | D3DDEVCAPS_TLVERTEXSYSTEMMEMORY | D3DDEVCAPS_TLVERTEXVIDEOMEMORY | D3DDEVCAPS_TEXTUREVIDEOMEMORY |
                     D3DDEVCAPS_DRAWPRIMTLVERTEX | D3DDEVCAPS_CANRENDERAFTERFLIP | D3DDEVCAPS_DRAWPRIMITIVES2 | D3DDEVCAPS_DRAWPRIMITIVES2EX | D3DDEVCAPS_HWTRANSFORMANDLIGHT | D3DDEVCAPS_HWRASTERIZATION | D3DDEVCAPS_PUREDEVICE;
        c->PrimitiveMiscCaps = D3DPMISCCAPS_MASKZ | D3DPMISCCAPS_CULLNONE | D3DPMISCCAPS_CULLCW | D3DPMISCCAPS_CULLCCW | D3DPMISCCAPS_COLORWRITEENABLE | D3DPMISCCAPS_BLENDOP | D3DPMISCCAPS_TSSARGTEMP;
        c->RasterCaps = D3DPRASTERCAPS_ZTEST | D3DPRASTERCAPS_FOGVERTEX | D3DPRASTERCAPS_FOGTABLE | D3DPRASTERCAPS_MIPMAPLODBIAS | D3DPRASTERCAPS_ZFOG | D3DPRASTERCAPS_WFOG | D3DPRASTERCAPS_FOGRANGE |
                        D3DPRASTERCAPS_ANISOTROPY | D3DPRASTERCAPS_SCISSORTEST | D3DPRASTERCAPS_DEPTHBIAS | D3DPRASTERCAPS_SLOPESCALEDEPTHBIAS | D3DPRASTERCAPS_DITHER;
        c->ZCmpCaps = c->AlphaCmpCaps = 0xff;
        c->SrcBlendCaps = c->DestBlendCaps = 0x3fff;
        c->ShadeCaps = D3DPSHADECAPS_COLORGOURAUDRGB | D3DPSHADECAPS_SPECULARGOURAUDRGB | D3DPSHADECAPS_ALPHAGOURAUDBLEND | D3DPSHADECAPS_FOGGOURAUD;
        c->TextureCaps = D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_ALPHA | D3DPTEXTURECAPS_PROJECTED | D3DPTEXTURECAPS_MIPMAP | D3DPTEXTURECAPS_TEXREPEATNOTSCALEDBYSIZE;
        c->TextureFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR | D3DPTFILTERCAPS_MINFANISOTROPIC | D3DPTFILTERCAPS_MIPFPOINT | D3DPTFILTERCAPS_MIPFLINEAR |
                               D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR | D3DPTFILTERCAPS_MAGFANISOTROPIC;
        c->TextureAddressCaps = D3DPTADDRESSCAPS_WRAP | D3DPTADDRESSCAPS_MIRROR | D3DPTADDRESSCAPS_CLAMP | D3DPTADDRESSCAPS_BORDER | D3DPTADDRESSCAPS_INDEPENDENTUV;
        c->LineCaps = D3DLINECAPS_TEXTURE | D3DLINECAPS_ZTEST | D3DLINECAPS_BLEND | D3DLINECAPS_ALPHACMP | D3DLINECAPS_FOG;
        c->MaxTextureWidth = c->MaxTextureHeight = 8192; c->MaxVolumeExtent = 0; c->MaxTextureRepeat = 8192; c->MaxTextureAspectRatio = 8192; c->MaxAnisotropy = 16;
        c->MaxVertexW = 1e10f; c->GuardBandLeft = c->GuardBandTop = -32768; c->GuardBandRight = c->GuardBandBottom = 32768;
        c->StencilCaps = 0xff;
        c->FVFCaps = D3DFVFCAPS_PSIZE | 8;
        c->TextureOpCaps = 0x03feffff;
        c->MaxTextureBlendStages = 8; c->MaxSimultaneousTextures = 8;
        c->VertexProcessingCaps = D3DVTXPCAPS_TEXGEN | D3DVTXPCAPS_MATERIALSOURCE7 | D3DVTXPCAPS_DIRECTIONALLIGHTS | D3DVTXPCAPS_POSITIONALLIGHTS | D3DVTXPCAPS_LOCALVIEWER;
        c->MaxActiveLights = 8; c->MaxUserClipPlanes = 0; c->MaxVertexBlendMatrices = 0; c->MaxVertexBlendMatrixIndex = 0;
        c->MaxPointSize = 64; c->MaxPrimitiveCount = 0xfffff; c->MaxVertexIndex = 0xffffff; c->MaxStreams = 4; c->MaxStreamStride = 255;
        if (getenv("SA_GL_NOSHADERS")) { c->VertexShaderVersion = D3DVS_VERSION(0, 0); c->PixelShaderVersion = D3DPS_VERSION(0, 0); }
        else {                                               /* the game's shaders are translated to GLSL (gl9_shader.h) */
            c->VertexShaderVersion = D3DVS_VERSION(3, 0); c->MaxVertexShaderConst = 256;
            c->PixelShaderVersion = D3DPS_VERSION(3, 0); c->PixelShader1xMaxValue = 8.0f;
            c->VS20Caps.NumTemps = 32; c->PS20Caps.NumTemps = 32; c->MaxVShaderInstructionsExecuted = 65535; c->MaxPShaderInstructionsExecuted = 65535;
            c->MaxVertexShader30InstructionSlots = 32768; c->MaxPixelShader30InstructionSlots = 32768;
        }
        c->DevCaps2 = D3DDEVCAPS2_STREAMOFFSET; c->NumSimultaneousRTs = 1; c->StretchRectFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR | D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR;
        c->DeclTypes = D3DDTCAPS_UBYTE4 | D3DDTCAPS_UBYTE4N | D3DDTCAPS_SHORT2N | D3DDTCAPS_SHORT4N | D3DDTCAPS_USHORT2N | D3DDTCAPS_USHORT4N | D3DDTCAPS_FLOAT16_2 | D3DDTCAPS_FLOAT16_4;
        return D3D_OK;
    }
    HMONITOR GetAdapterMonitor(UINT) override { return (HMONITOR)1; }
    HRESULT CreateDevice(UINT, D3DDEVTYPE, HWND focus, DWORD flags, D3DPRESENT_PARAMETERS *pp, IDirect3DDevice9 **out) override
    {
        SDL_Window *w = (SDL_Window *)(pp->hDeviceWindow ? pp->hDeviceWindow : focus);
        Device *d = new Device; d->d3d = this;
        d->creation = { 0, D3DDEVTYPE_HAL, focus, flags };
        if (!w || !d->init(w, pp)) { delete d; *out = nullptr; return D3DERR_NOTAVAILABLE; }
        *pp = d->pp;
        the_device = d; *out = d;
        return D3D_OK;
    }
};
HRESULT Device::GetDirect3D(IDirect3D9 **out) { d3d->AddRef(); *out = d3d; return D3D_OK; }
HRESULT Device::GetDeviceCaps(D3DCAPS9 *caps) { return d3d->GetDeviceCaps(0, D3DDEVTYPE_HAL, caps); }

extern "C" IDirect3D9 *gl9_create(unsigned sdk_version) { (void)sdk_version; return new Direct3D; }
