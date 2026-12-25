/* gl9_shader.h: Direct3D 9 shader bytecode (versions 1.1 to 3.0) into the body of a GLSL 3.30 main().
 *
 * Written from Microsoft's public description of the bytecode (the "Direct3D shader codes" pages of
 * the driver kit documentation and the shader assembly reference). Subroutines and loops are not
 * handled: a shader that uses them is reported as not translated and its draws are skipped.
 *
 * Names the body uses, which gl9.cpp declares around it:
 *   vertex:  inputs inN (attribute location N), constants vc[256]; results oPos, oFog, oPts, oD[2], oT[8]
 *   pixel:   inputs v_diffuse, v_specular, v_tc[8], v_fogz, constants pc[224], samplers u_tex[8]; result in "cur" */
#include <set>

struct Translated {
    bool ok = false, is_ps = false; int major = 0, minor = 0;
    std::string body, why;
    int nconst = 0;                 /* how many constants to send (all of them when indexed by a register) */
    uint32_t inputs = 0;            /* vertex: attribute locations read */
};

namespace sh9 {
enum { R_TEMP, R_INPUT, R_CONST, R_ADDR, R_RASTOUT, R_ATTROUT, R_OUTPUT, R_CONSTINT, R_COLOROUT, R_DEPTHOUT, R_SAMPLER,
       R_CONST2, R_CONST3, R_CONST4, R_CONSTBOOL, R_LOOP, R_TEMPF16, R_MISC, R_LABEL, R_PRED };
enum { U_POSITION, U_BLENDWEIGHT, U_BLENDINDICES, U_NORMAL, U_PSIZE, U_TEXCOORD, U_TANGENT, U_BINORMAL, U_TESSFACTOR, U_POSITIONT, U_COLOR, U_FOG, U_DEPTH, U_SAMPLE };
struct Param { DWORD tok = 0, rel = 0; bool has_rel = false; };
struct Ctx {
    Translated *out; bool ps; int major, minor, max_const;
    std::set<int> defs, temps, texregs;
    std::string in_name[32], out_name[32], decl, code; int indent = 1;
    void fail(const std::string &w) { if (out->why.empty()) out->why = w; }
    static int type(DWORD t) { return (int)(((t >> 28) & 7) | ((t >> 8) & 0x18)); }
    static int num(DWORD t) { return (int)(t & 0x7ff); }
    static std::string fl(float f)
    {
        if (f != f) return "0.0";
        if (f > 3e38f) return "3.0e38"; if (f < -3e38f) return "-3.0e38";
        char b[48]; snprintf(b, sizeof b, "%.9g", f);
        if (!strpbrk(b, ".e")) strcat(b, ".0");
        return b;
    }
    /* the register as a vec4 expression, before swizzle and modifier */
    std::string reg(const Param &p, int add = 0)
    {
        int ty = type(p.tok), n = num(p.tok) + add; std::string N = std::to_string(n);
        switch (ty) {
        case R_TEMP: temps.insert(n); return "r" + N;
        case R_INPUT:
            if (ps && major < 3) return n == 0 ? "v_diffuse" : n == 1 ? "v_specular" : (fail("pixel input v" + N), "vec4(0.0)");
            if (n < 32 && !in_name[n].empty()) return in_name[n];
            fail("input v" + N + " was not declared"); return "vec4(0.0)";
        case R_CONST: {
            const char *arr = ps ? "pc" : "vc"; int limit = ps ? 224 : 256;
            if (p.tok & 0x2000) {                            /* indexed by a register: a0, in version 1 always a0.x */
                out->nconst = limit;
                if (ps) { fail("indexed constants in a pixel shader"); return "vec4(0.0)"; }
                if (p.has_rel && type(p.rel) != R_ADDR) { fail("constants indexed by the loop register"); return "vec4(0.0)"; }
                char comp = p.has_rel ? "xyzw"[(p.rel >> 16) & 3] : 'x';
                return std::string(arr) + "[clamp(" + N + " + a0." + comp + ", 0, " + std::to_string(limit - 1) + ")]";
            }
            if (defs.count(n)) return "lc" + N;
            if (n >= limit) { fail("constant " + N + " is out of range"); return "vec4(0.0)"; }
            if (n + 1 > out->nconst) out->nconst = n + 1;
            return std::string(arr) + "[" + N + "]";
        }
        case R_ADDR:
            if (!ps) return "vec4(a0)";
            if (n > 7) { fail("texture register " + N); return "vec4(0.0)"; }
            texregs.insert(n); return "t" + N;
        case R_RASTOUT: return n == 0 ? "oPos" : n == 1 ? "oFog" : "oPts";
        case R_ATTROUT: return n < 2 ? "oD[" + N + "]" : "oX";
        case R_OUTPUT:
            if (major < 3) return n < 8 ? "oT[" + N + "]" : "oX";
            return n < 32 && !out_name[n].empty() ? out_name[n] : "oX";
        case R_COLOROUT: return n == 0 ? "oC0" : "oX";
        case R_DEPTHOUT: return "oX";                        /* depth written by the shader is not carried over */
        }
        fail("register type " + std::to_string(ty)); return "vec4(0.0)";
    }
    std::string src(const Param &p, int add = 0)
    {
        std::string e = reg(p, add);
        int mod = (p.tok >> 24) & 15, sw = (p.tok >> 16) & 0xff;
        if (mod == 9) e = "(" + e + " / " + e + ".z)"; else if (mod == 10) e = "(" + e + " / " + e + ".w)";
        if (sw != 0xe4) { e += "."; for (int i = 0; i < 4; i++) e += "xyzw"[(sw >> (2 * i)) & 3]; }
        switch (mod) {
        case 0: case 9: case 10: break;
        case 1: e = "(-" + e + ")"; break;
        case 2: e = "(" + e + " - 0.5)"; break;
        case 3: e = "(0.5 - " + e + ")"; break;
        case 4: e = "(" + e + " * 2.0 - 1.0)"; break;
        case 5: e = "(1.0 - " + e + " * 2.0)"; break;
        case 6: e = "(1.0 - " + e + ")"; break;
        case 7: e = "(" + e + " * 2.0)"; break;
        case 8: e = "(" + e + " * -2.0)"; break;
        case 11: e = "abs(" + e + ")"; break;
        case 12: e = "(-abs(" + e + "))"; break;
        default: fail("source modifier " + std::to_string(mod));
        }
        return e;
    }
    void line(const std::string &s) { code += std::string((size_t)indent * 4, ' ') + s + "\n"; }
    static std::string mask(DWORD t) { int m = (t >> 16) & 15; std::string s; for (int i = 0; i < 4; i++) if (m >> i & 1) s += "xyzw"[i]; return s; }
    /* store a vec4 expression through the destination's write mask, saturation and shift */
    void store(const Param &d, std::string e)
    {
        int shift = (d.tok >> 24) & 15; if (shift > 7) shift -= 16;
        if (shift > 0) e = "(" + e + ") * " + fl((float)(1 << shift)); else if (shift < 0) e = "(" + e + ") / " + fl((float)(1 << -shift));
        if ((d.tok >> 20) & 1) e = "clamp(" + e + ", 0.0, 1.0)";
        std::string m = mask(d.tok);
        if (!ps && type(d.tok) == R_ADDR) { line("a0." + m + " = ivec4(floor(" + e + (major >= 2 ? " + 0.5" : "") + "))." + m + ";"); return; }
        std::string name = reg(d);
        if (name.compare(0, 4, "vec4") == 0 || name == "v_diffuse" || name == "v_specular") { fail("write to a register that cannot be written"); return; }
        if (m == "xyzw") line(name + " = " + e + ";"); else line(name + "." + m + " = (" + e + ")." + m + ";");
    }
};

static inline void translate(const DWORD *t, size_t count, Translated *out)
{
    Ctx c; c.out = out; c.ps = (t[0] >> 16) == 0xffff; c.major = (t[0] >> 8) & 255; c.minor = t[0] & 255; c.max_const = 0;
    out->is_ps = c.ps; out->major = c.major; out->minor = c.minor;
    if ((t[0] >> 16) != 0xffff && (t[0] >> 16) != 0xfffe) { out->why = "not a shader"; return; }
    if (c.major < 1 || c.major > 3) { out->why = "shader version " + std::to_string(c.major); return; }
    static const int loc_of_usage[] = { 0, 1, 13, 2, 14, 5, -1, -1, -1, 0, 3, -1, -1, -1 };
    size_t i = 1;
    while (i < count && out->why.empty()) {
        DWORD w = t[i]; int op = w & 0xffff;
        if (w == 0x0000ffff) break;
        if (op == 0xfffe) { i += 1 + ((w >> 16) & 0x7fff); continue; }                   /* comment */
        if (op == 81) {                                                                    /* def: a constant of the shader's own */
            if (i + 5 >= count) break;
            int n = Ctx::num(t[i + 1]); float f[4]; memcpy(f, &t[i + 2], 16);
            c.defs.insert(n);
            c.decl += "    vec4 lc" + std::to_string(n) + " = vec4(" + Ctx::fl(f[0]) + ", " + Ctx::fl(f[1]) + ", " + Ctx::fl(f[2]) + ", " + Ctx::fl(f[3]) + ");\n";
            i += 6; continue;
        }
        if (op == 47 || op == 48) { i += op == 47 ? 3 : 6; continue; }                    /* defb, defi: only used by flow control */
        /* parameters: version 2 and later give their number; version 1 parameters are the words with the top bit set */
        size_t n = 0;
        if (c.major >= 2) n = (w >> 24) & 15; else while (i + 1 + n < count && (t[i + 1 + n] & 0x80000000u)) n++;
        if (i + n >= count) break;
        if (op == 31) {                                                                    /* dcl */
            if (n < 2) { i += 1 + n; continue; }
            DWORD u = t[i + 1], r = t[i + 2]; int usage = u & 31, index = (u >> 16) & 15, ty = Ctx::type(r), rn = Ctx::num(r);
            if (ty == R_SAMPLER) { int kind = (u >> 27) & 15; if (kind > 2) c.fail("cube and volume textures in shaders"); }
            else if (ty == R_INPUT && !c.ps && rn < 32) {
                int loc = usage < 14 ? loc_of_usage[usage] : -1;
                if (usage == U_TEXCOORD) loc = index < 8 ? 5 + index : -1;
                else if (usage == U_COLOR) loc = index < 2 ? 3 + index : -1;
                else if (index) loc = -1;
                if (loc < 0) c.in_name[rn] = "vec4(0.0, 0.0, 0.0, 1.0)";                  /* tangents and the like: the fixed layouts carry none */
                else { c.in_name[rn] = "in" + std::to_string(loc); out->inputs |= 1u << loc; }
            } else if (ty == R_INPUT && c.ps && rn < 32) {
                c.in_name[rn] = usage == U_COLOR ? (index ? "v_specular" : "v_diffuse") : usage == U_TEXCOORD && index < 8 ? "v_tc[" + std::to_string(index) + "]" : usage == U_FOG ? "vec4(v_fogz)" : "vec4(0.0, 0.0, 0.0, 1.0)";
            } else if (ty == R_OUTPUT && !c.ps && c.major >= 3 && rn < 32) {
                c.out_name[rn] = usage == U_POSITION && !index ? "oPos" : usage == U_COLOR && index < 2 ? "oD[" + std::to_string(index) + "]" : usage == U_TEXCOORD && index < 8 ? "oT[" + std::to_string(index) + "]" : usage == U_FOG ? "oFog" : usage == U_PSIZE ? "oPts" : "oX";
            }
            i += 1 + n; continue;
        }
        Param p[6]; int np = 0;
        for (size_t j = i + 1; j < i + 1 + n && np < 6; j++) {
            p[np].tok = t[j];
            if (c.major >= 2 && (t[j] & 0x2000) && j + 1 < i + 1 + n) { p[np].rel = t[++j]; p[np].has_rel = true; }
            np++;
        }
        auto S = [&](int k, int add = 0) { return k < np ? c.src(p[k], add) : (c.fail("missing parameter"), std::string("vec4(0.0)")); };
        auto rows = [&](int nrows, bool three) {
            std::string a = S(1), e = "vec4(";
            for (int r = 0; r < 4; r++) {
                if (r) e += ", ";
                e += r < nrows ? (three ? "dot(" + a + ".xyz, " + S(2, r) + ".xyz)" : "dot(" + a + ", " + S(2, r) + ")") : "0.0";
            }
            return e + ")";
        };
        std::string N = np ? std::to_string(Ctx::num(p[0].tok)) : "0";
        switch (op) {
        case 0: case 0xfffd: break;
        case 1: case 46: c.store(p[0], S(1)); break;
        case 2: c.store(p[0], S(1) + " + " + S(2)); break;
        case 3: c.store(p[0], S(1) + " - " + S(2)); break;
        case 4: c.store(p[0], S(1) + " * " + S(2) + " + " + S(3)); break;
        case 5: c.store(p[0], S(1) + " * " + S(2)); break;
        case 6: c.store(p[0], "1.0 / " + S(1)); break;
        case 7: c.store(p[0], "inversesqrt(abs(" + S(1) + "))"); break;
        case 8: c.store(p[0], "vec4(dot(" + S(1) + ".xyz, " + S(2) + ".xyz))"); break;
        case 9: c.store(p[0], "vec4(dot(" + S(1) + ", " + S(2) + "))"); break;
        case 10: c.store(p[0], "min(" + S(1) + ", " + S(2) + ")"); break;
        case 11: c.store(p[0], "max(" + S(1) + ", " + S(2) + ")"); break;
        case 12: c.store(p[0], "vec4(lessThan(" + S(1) + ", " + S(2) + "))"); break;
        case 13: c.store(p[0], "vec4(greaterThanEqual(" + S(1) + ", " + S(2) + "))"); break;
        case 14: case 78: c.store(p[0], "exp2(" + S(1) + ")"); break;
        case 15: case 79: c.store(p[0], "log2(abs(" + S(1) + "))"); break;
        case 16: { std::string a = S(1); c.store(p[0], "vec4(1.0, max(" + a + ".x, 0.0), " + a + ".x > 0.0 ? pow(max(" + a + ".y, 0.0), clamp(" + a + ".w, -127.9961, 127.9961)) : 0.0, 1.0)"); break; }
        case 17: { std::string a = S(1), b = S(2); c.store(p[0], "vec4(1.0, " + a + ".y * " + b + ".y, " + a + ".z, " + b + ".w)"); break; }
        case 18: c.store(p[0], "mix(" + S(3) + ", " + S(2) + ", " + S(1) + ")"); break;
        case 19: c.store(p[0], "fract(" + S(1) + ")"); break;
        case 20: c.store(p[0], rows(4, false)); break;
        case 21: c.store(p[0], rows(3, false)); break;
        case 22: c.store(p[0], rows(4, true)); break;
        case 23: c.store(p[0], rows(3, true)); break;
        case 24: c.store(p[0], rows(2, true)); break;
        case 32: c.store(p[0], "pow(abs(" + S(1) + "), " + S(2) + ")"); break;
        case 33: c.store(p[0], "vec4(cross(" + S(1) + ".xyz, " + S(2) + ".xyz), 0.0)"); break;
        case 34: c.store(p[0], "sign(" + S(1) + ")"); break;
        case 35: c.store(p[0], "abs(" + S(1) + ")"); break;
        case 36: { std::string a = S(1); c.store(p[0], a + " * inversesqrt(dot(" + a + ".xyz, " + a + ".xyz))"); break; }
        case 37: { std::string a = S(1); c.store(p[0], "vec4(cos(" + a + ".x), sin(" + a + ".x), 0.0, 0.0)"); break; }
        case 41: {                                                                         /* ifc: compare two values */
            static const char *const cmp[] = { "", ">", "==", ">=", "<", "!=", "<=" }; int k = (w >> 16) & 7;
            if (k < 1 || k > 6 || np < 2) { c.fail("comparison"); break; }
            c.line("if (" + c.src(p[0]) + ".x " + cmp[k] + " " + c.src(p[1]) + ".x) {"); c.indent++; break;
        }
        case 42: if (c.indent > 1) { c.indent--; c.line("} else {"); c.indent++; } break;
        case 43: if (c.indent > 1) { c.indent--; c.line("}"); } break;
        case 64:                                                                           /* texcoord / texcrd */
            if (!c.ps) { c.fail("texcoord in a vertex shader"); break; }
            if (c.major == 1 && c.minor < 4) { c.texregs.insert(Ctx::num(p[0].tok)); c.line("t" + N + " = vec4(clamp(v_tc[" + N + "].xyz, 0.0, 1.0), 1.0);"); }
            else c.store(p[0], S(1));
            break;
        case 65: c.line("if (any(lessThan(" + c.reg(p[0]) + ".xyz, vec3(0.0)))) discard;"); break;
        case 66: {                                                                         /* tex / texld */
            if (!c.ps) { c.fail("texture read in a vertex shader"); break; }
            if (c.major == 1 && c.minor < 4) {
                if (Ctx::num(p[0].tok) > 7) { c.fail("sampler"); break; }
                c.texregs.insert(Ctx::num(p[0].tok)); c.line("t" + N + " = texture(u_tex[" + N + "], v_tc[" + N + "].xy);");
            } else if (c.major == 1) {
                if (Ctx::num(p[0].tok) > 7) { c.fail("sampler"); break; }
                c.store(p[0], "texture(u_tex[" + N + "], " + S(1) + ".xy)");
            } else {
                if (np < 3 || Ctx::num(p[2].tok) > 7) { c.fail("sampler above 7"); break; }
                std::string a = S(1), smp = "u_tex[" + std::to_string(Ctx::num(p[2].tok)) + "]";
                c.store(p[0], (w & 0x10000) ? "texture(" + smp + ", " + a + ".xy / " + a + ".w)" : (w & 0x20000) ? "texture(" + smp + ", " + a + ".xy, " + a + ".w)" : "texture(" + smp + ", " + a + ".xy)");
            }
            break;
        }
        case 80:
            if (c.major == 1 && c.minor < 4) { c.temps.insert(0); c.store(p[0], "(r0.a > 0.5 ? " + S(2) + " : " + S(3) + ")"); }
            else c.store(p[0], "mix(" + S(3) + ", " + S(2) + ", vec4(greaterThan(" + S(1) + ", vec4(0.5))))");
            break;
        case 88: c.store(p[0], "mix(" + S(3) + ", " + S(2) + ", vec4(greaterThanEqual(" + S(1) + ", vec4(0.0))))"); break;
        case 90: c.store(p[0], "vec4(dot(" + S(1) + ".xy, " + S(2) + ".xy) + " + S(3) + ".x)"); break;
        case 91: c.store(p[0], "dFdx(" + S(1) + ")"); break;
        case 92: c.store(p[0], "(-dFdy(" + S(1) + "))"); break;                           /* the picture is kept upside down */
        case 93: if (np < 5 || Ctx::num(p[2].tok) > 7) { c.fail("sampler above 7"); break; }
                 c.store(p[0], "textureGrad(u_tex[" + std::to_string(Ctx::num(p[2].tok)) + "], " + S(1) + ".xy, " + S(3) + ".xy, " + S(4) + ".xy)"); break;
        case 95: { if (np < 3 || Ctx::num(p[2].tok) > 7) { c.fail("sampler above 7"); break; }
                   std::string a = S(1); c.store(p[0], "textureLod(u_tex[" + std::to_string(Ctx::num(p[2].tok)) + "], " + a + ".xy, " + a + ".w)"); break; }
        default: c.fail("instruction " + std::to_string(op));
        }
        i += 1 + n;
    }
    if (c.indent != 1) c.fail("unbalanced if");
    if (!out->why.empty()) return;
    if (c.ps && c.major < 2) c.temps.insert(0);             /* version 1 pixel shaders leave their result in r0 */
    std::string head = c.decl;
    for (int r : c.temps) head += "    vec4 r" + std::to_string(r) + " = vec4(0.0);\n";
    for (int r : c.texregs) head += "    vec4 t" + std::to_string(r) + " = v_tc[" + std::to_string(r) + "];\n";
    out->body = head + c.code;
    if (c.ps) out->body += c.major < 2 ? "    cur = r0;\n" : "    cur = oC0;\n";
    out->ok = true;
}
}
