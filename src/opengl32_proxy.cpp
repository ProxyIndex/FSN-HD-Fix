// opengl32.dll proxy (trace-only): forwards to opengl32s.dll (renamed real opengl32),
// hooks allocation/viewport/FBO calls and logs to <gamedir>\fsn_gl_trace.log
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <map>
#include <string>

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLboolean;
typedef unsigned char GLubyte;
typedef float GLfloat;
typedef unsigned int GLbitfield;
typedef void* GLsync;
typedef char GLchar;

static HMODULE g_real = nullptr;
static FILE* g_log = nullptr;
static CRITICAL_SECTION g_cs;
static bool g_csInit = false;

static std::map<GLenum, GLuint> g_boundTex;
static std::map<GLenum, GLuint> g_boundFbo;
static std::map<GLuint, bool> g_fboTexSet;
// Live framebuffer color attachments: logical FBO -> attachment -> texture, and
// texture level-0 upload format. Kept in sync with bind/attach/delete/texture
// upload so a recycled GL name is never mistaken for a scene FBO texture.
static std::map<GLuint, std::map<GLenum, GLuint>> g_fboAttach;
static std::map<GLuint, GLenum> g_texFormat;
static GLuint g_boundFboDraw = 0, g_boundFboRead = 0;
static FILE* g_slog = nullptr;
static void slogf(const char* fmt, ...);
static std::map<GLuint, std::pair<int,int>> g_texSize;
static long long g_flushCount = 0;
static volatile long g_genFboCount = 0;
static std::map<std::string, int> g_throttle;
static GLenum g_lastVp[4] = {0xFFFFFFFF, 0xFFFFFFFF, 0, 0};
static bool g_vpInit = false;

static void logf(const char* fmt, ...) {
    if (!g_log) return;
    EnterCriticalSection(&g_cs);
    va_list ap; va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
    LeaveCriticalSection(&g_cs);
}

// log first 12 occurrences per key, then every 1000th
static bool throttled(const std::string& key) {
    int c = ++g_throttle[key];
    return c <= 12 || (c % 1000) == 0;
}

static const char* fmtName(GLenum f) {
    switch (f) {
        case 0x1F00: return "GL_VENDOR";
        case 0x1F01: return "GL_RENDERER";
        case 0x1F02: return "GL_VERSION";
        case 0x1F03: return "GL_EXTENSIONS";
        case 0x0B70: return "GL_RGB8";
        case 0x8058: return "GL_RGBA8";
        case 0x8814: return "GL_RGBA32F";
        case 0x881A: return "GL_RGB32F";
        case 0x1908: return "GL_RGBA";
        case 0x1907: return "GL_RGB";
        case 0x80E0: return "GL_BGRA";
        case 0x80E1: return "GL_BGRA8";
        case 0x8C41: return "GL_SRGB8_ALPHA8";
        case 0x8C43: return "GL_SRGB_ALPHA";
        case 0x8071: return "GL_DEPTH_COMPONENT24";
        case 0x84FA: return "GL_DEPTH_COMPONENT32F";
        case 0x8D40: return "GL_FRAMEBUFFER";
        case 0x8D41: return "GL_READ_FRAMEBUFFER";
        case 0x8D42: return "GL_DRAW_FRAMEBUFFER";
        case 0x8CE1: return "GL_COLOR_ATTACHMENT1?";
        default: return "?";
    }
}

// ---------- real pointer helpers (filled by generated fills.inc in DllMain) ----------
#include "fills.inc"

// ---------- callsite fingerprinting (which engine RVA performs each GL call) ----------
#include <intrin.h>
static void logSiteAt(void* ra, const char* tag, const char* extra) {
    if (!g_log) return;
    HMODULE exe = GetModuleHandleA(nullptr);
    unsigned long long rva = (unsigned long long)((uintptr_t)ra - (uintptr_t)exe);
    char key[96];
    _snprintf_s(key, sizeof(key), _TRUNCATE, "%s@%llX", tag, rva);
    static std::map<std::string, int> cnt;
    if (++cnt[key] <= 2)
        logf("SITE %s rva=0x%llX %s", tag, rva, extra ? extra : "");
}
#define logSite1(tag) logSiteAt(_ReturnAddress(), tag, nullptr)
#define logSite2(tag, ex) logSiteAt(_ReturnAddress(), tag, ex)

// ---------- common log helpers ----------
static void logTexImage(const char* label, GLenum target, GLint level, GLint internalformat,
                        GLsizei w, GLsizei h, GLint border, GLenum format, GLenum type) {
    GLuint bound = 0;
    auto it = g_boundTex.find(target);
    if (it != g_boundTex.end()) bound = it->second;
    if (bound && level == 0) { g_texSize[bound] = {w, h}; g_texFormat[bound] = format; }
    if (g_log) logf("TexImage2D[%s] target=0x%X boundTex=%u level=%d ifmt=0x%X(%s) %dx%d border=%d fmt=0x%X type=0x%X",
         label, target, bound, level, internalformat, fmtName((GLenum)internalformat), w, h, border, format, type);
}
static void logViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    if (g_vpInit && g_lastVp[0] == (GLenum)x && g_lastVp[1] == (GLenum)y && g_lastVp[2] == (GLenum)w && g_lastVp[3] == (GLenum)h)
        return;
    g_vpInit = true;
    g_lastVp[0] = x; g_lastVp[1] = y; g_lastVp[2] = w; g_lastVp[3] = h;
    logf("Viewport x=%d y=%d %dx%d", x, y, w, h);
}
static void logBindFbo(const char* label, GLenum target, GLuint fbo) {
    if (target == 0x8D40) { g_boundFboDraw = fbo; g_boundFboRead = fbo; }
    else if (target == 0x8CA9 || target == 0x8D42) g_boundFboDraw = fbo;
    else if (target == 0x8CA8) g_boundFboRead = fbo;
    auto it = g_boundFbo.find(target);
    if (it != g_boundFbo.end() && it->second == fbo) return;
    g_boundFbo[target] = fbo;
    logf("BindFramebuffer[%s] target=0x%X fbo=%u", label, target, fbo);
}
static void rebuildFboTexSet() {
    g_fboTexSet.clear();
    for (const auto& fa : g_fboAttach)
        for (const auto& at : fa.second)
            if (at.second) g_fboTexSet[at.second] = true;
}
static void fboAttachTex(GLuint fbo, GLenum att, GLuint tex) {
    if (tex) {
        g_fboAttach[fbo][att] = tex;
    } else {
        auto it = g_fboAttach.find(fbo);
        if (it != g_fboAttach.end()) {
            it->second.erase(att);
            if (it->second.empty()) g_fboAttach.erase(it);
        }
    }
    rebuildFboTexSet();
}
static void fboDrop(GLuint fbo) {
    g_fboAttach.erase(fbo);
    if (g_boundFboDraw == fbo) g_boundFboDraw = 0;
    if (g_boundFboRead == fbo) g_boundFboRead = 0;
    rebuildFboTexSet();
}
static void texDrop(GLuint tex) {
    if (!tex) return;
    g_texSize.erase(tex);
    g_texFormat.erase(tex);
    for (auto& kv : g_boundTex) if (kv.second == tex) kv.second = 0;
    for (auto& fa : g_fboAttach) {
        for (auto it = fa.second.begin(); it != fa.second.end(); ) {
            if (it->second == tex) it = fa.second.erase(it); else ++it;
        }
    }
    for (auto it = g_fboAttach.begin(); it != g_fboAttach.end(); ) {
        if (it->second.empty()) it = g_fboAttach.erase(it); else ++it;
    }
    rebuildFboTexSet();
}
static void logFboTex(const char* label, GLenum target, GLenum att, GLenum textarget, GLuint tex, GLint level) {
    fboAttachTex((target == 0x8CA8) ? g_boundFboRead : g_boundFboDraw, att, tex);
    logf("FramebufferTexture2D[%s] target=0x%X att=0x%X textarget=0x%X tex=%u level=%d", label, target, att, textarget, tex, level);
}
static void logBlit(const char* label, GLint sx0, GLint sy0, GLint sx1, GLint sy1,
                    GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum filt) {
    char buf[256];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "Blit[%s] %d,%d->%d,%d => %d,%d->%d,%d mask=0x%X",
                label, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, mask);
    if (throttled(buf))
        logf("%s filt=0x%X", buf, filt);
}

// Resolve real driver function pointers (GL >1.1 are NOT in opengl32.dll exports; they come from the ICD)
static FARPROC realWglGP(const char* n) {
    static FARPROC (WINAPI* p)(const char*) = nullptr;
    if (!p) p = (FARPROC(WINAPI*)(const char*))GetProcAddress(g_real, "wglGetProcAddress");
    FARPROC r = p ? p(n) : nullptr;
    if (!r) r = GetProcAddress(g_real, n);  // GL 1.1 core lives in opengl32 exports; ICD returns NULL for those
    return r;
}

// ---------- GL call ring log (diagnostics) ----------
typedef double GLdouble;
static char g_ring[160][220];
static volatile LONG g_ringIdx = 0;
static volatile LONG g_inPresent = 0;
static void ringPush(const char* fmt, ...) {
    if (!g_log || g_inPresent) return;
    LONG i = InterlockedIncrement(&g_ringIdx) - 1;
    char* slot = g_ring[i % 160];
    va_list ap; va_start(ap, fmt);
    vsnprintf_s(slot, 220, _TRUNCATE, fmt, ap);
    va_end(ap);
}
static void dumpRing(const char* tag) {
    LONG end = g_ringIdx;
    LONG start = end > 110 ? end - 110 : 0;
    for (LONG i = start; i < end; i++) {
        char* s = g_ring[i % 160];
        logf("RING[%s] %s", tag, s);
    }
}

typedef void (WINAPI* PFN_glEnable_t)(GLenum);
extern "C" {
void WINAPI glEnable(GLenum cap) {
    static PFN_glEnable_t real = nullptr; if (!real) real = (PFN_glEnable_t)realWglGP("glEnable");
    ringPush("glEnable(0x%X)", cap); if (real) real(cap);
}
void WINAPI glDisable(GLenum cap) {
    static PFN_glEnable_t real = nullptr; if (!real) real = (PFN_glEnable_t)realWglGP("glDisable");
    ringPush("glDisable(0x%X)", cap); if (real) real(cap);
}
void WINAPI glEnableClientState(GLenum cap) {
    static PFN_glEnable_t real = nullptr; if (!real) real = (PFN_glEnable_t)realWglGP("glEnableClientState");
    ringPush("glEnableClientState(0x%X)", cap); if (real) real(cap);
}
void WINAPI glDisableClientState(GLenum cap) {
    static PFN_glEnable_t real = nullptr; if (!real) real = (PFN_glEnable_t)realWglGP("glDisableClientState");
    ringPush("glDisableClientState(0x%X)", cap); if (real) real(cap);
}
typedef void (WINAPI* PFN_TexEnvi_t)(GLenum, GLenum, GLint);
typedef void (WINAPI* PFN_TexEnvf_t)(GLenum, GLenum, GLfloat);
typedef void (WINAPI* PFN_TexEnviv_t)(GLenum, GLenum, const GLint*);
typedef void (WINAPI* PFN_TexEnvfv_t)(GLenum, GLenum, const GLfloat*);
void WINAPI glTexEnvi(GLenum t, GLenum p, GLint v) {
    static PFN_TexEnvi_t real = nullptr; if (!real) real = (PFN_TexEnvi_t)realWglGP("glTexEnvi");
    ringPush("glTexEnvi(t=0x%X,p=0x%X,v=%d/0x%X)", t, p, v, v); if (real) real(t, p, v);
}
void WINAPI glTexEnvf(GLenum t, GLenum p, GLfloat v) {
    static PFN_TexEnvf_t real = nullptr; if (!real) real = (PFN_TexEnvf_t)realWglGP("glTexEnvf");
    ringPush("glTexEnvf(t=0x%X,p=0x%X,v=%.3f)", t, p, (double)v); if (real) real(t, p, v);
}
void WINAPI glTexEnviv(GLenum t, GLenum p, const GLint* v) {
    static PFN_TexEnviv_t real = nullptr; if (!real) real = (PFN_TexEnviv_t)realWglGP("glTexEnviv");
    ringPush("glTexEnviv(t=0x%X,p=0x%X,v=%d/0x%X)", t, p, v ? v[0] : 0, v ? v[0] : 0); if (real) real(t, p, v);
}
void WINAPI glTexEnvfv(GLenum t, GLenum p, const GLfloat* v) {
    static PFN_TexEnvfv_t real = nullptr; if (!real) real = (PFN_TexEnvfv_t)realWglGP("glTexEnvfv");
    ringPush("glTexEnvfv(t=0x%X,p=0x%X,v=%.3f)", t, p, v ? (double)v[0] : 0.0); if (real) real(t, p, v);
}
typedef void (WINAPI* PFN_Pointer_t)(GLint, GLenum, GLsizei, const void*);
void WINAPI glVertexPointer(GLint size, GLenum type, GLsizei stride, const void* ptr) {
    static PFN_Pointer_t real = nullptr; if (!real) real = (PFN_Pointer_t)realWglGP("glVertexPointer");
    ringPush("glVertexPointer(size=%d,type=0x%X,stride=%d,ptr=%p)", size, type, stride, ptr); if (real) real(size, type, stride, ptr);
}
void WINAPI glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const void* ptr) {
    static PFN_Pointer_t real = nullptr; if (!real) real = (PFN_Pointer_t)realWglGP("glTexCoordPointer");
    ringPush("glTexCoordPointer(size=%d,type=0x%X,stride=%d,ptr=%p)", size, type, stride, ptr); if (real) real(size, type, stride, ptr);
}
void WINAPI glColorPointer(GLint size, GLenum type, GLsizei stride, const void* ptr) {
    static PFN_Pointer_t real = nullptr; if (!real) real = (PFN_Pointer_t)realWglGP("glColorPointer");
    ringPush("glColorPointer(size=%d,type=0x%X,stride=%d,ptr=%p)", size, type, stride, ptr); if (real) real(size, type, stride, ptr);
}
void WINAPI glMatrixMode(GLenum m) {
    static PFN_glEnable_t real = nullptr; if (!real) real = (PFN_glEnable_t)realWglGP("glMatrixMode");
    ringPush("glMatrixMode(0x%X)", m); if (real) real(m);
}
void WINAPI glLoadIdentity(void) {
    static void (WINAPI* real)(void) = nullptr; if (!real) real = (void (WINAPI*)(void))realWglGP("glLoadIdentity");
    ringPush("glLoadIdentity()"); if (real) real();
}
void WINAPI glLoadMatrixf(const GLfloat* m) {
    static void (WINAPI* real)(const GLfloat*) = nullptr; if (!real) real = (void (WINAPI*)(const GLfloat*))realWglGP("glLoadMatrixf");
    ringPush("glLoadMatrixf([%.2f %.2f %.2f %.2f | %.2f %.2f %.2f %.2f | %.2f %.2f %.2f %.2f | %.2f %.2f %.2f %.2f])",
             m ? m[0] : 0.f, m ? m[1] : 0.f, m ? m[2] : 0.f, m ? m[3] : 0.f, m ? m[4] : 0.f, m ? m[5] : 0.f, m ? m[6] : 0.f, m ? m[7] : 0.f,
             m ? m[8] : 0.f, m ? m[9] : 0.f, m ? m[10] : 0.f, m ? m[11] : 0.f, m ? m[12] : 0.f, m ? m[13] : 0.f, m ? m[14] : 0.f, m ? m[15] : 0.f);
    if (real) real(m);
}
void WINAPI glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) {
    static void (WINAPI* real)(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble) = nullptr;
    if (!real) real = (void (WINAPI*)(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble))realWglGP("glOrtho");
    ringPush("glOrtho(%.1f,%.1f,%.1f,%.1f,%.1f,%.1f)", l, r, b, t, n, f);
    if (real) real(l, r, b, t, n, f);
}
typedef void (WINAPI* PFN_Clear_t)(GLbitfield);
void WINAPI glClear(GLbitfield mask) {
    static PFN_Clear_t real = nullptr; if (!real) real = (PFN_Clear_t)realWglGP("glClear");
    ringPush("glClear(0x%X)", mask); if (real) real(mask);
}
typedef void (WINAPI* PFN_ClearColor_t)(GLfloat, GLfloat, GLfloat, GLfloat);
void WINAPI glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    static PFN_ClearColor_t real = nullptr; if (!real) real = (PFN_ClearColor_t)realWglGP("glClearColor");
    ringPush("glClearColor(%.2f,%.2f,%.2f,%.2f)", r, g, b, a); if (real) real(r, g, b, a);
}
typedef void (WINAPI* PFN_Scissor_t)(GLint, GLint, GLsizei, GLsizei);
void WINAPI glScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
    static PFN_Scissor_t real = nullptr; if (!real) real = (PFN_Scissor_t)realWglGP("glScissor");
    ringPush("glScissor(%d,%d,%d,%d)", x, y, w, h); if (real) real(x, y, w, h);
}
typedef void (WINAPI* PFN_BlendFunc_t)(GLenum, GLenum);
void WINAPI glBlendFunc(GLenum s, GLenum d) {
    static PFN_BlendFunc_t real = nullptr; if (!real) real = (PFN_BlendFunc_t)realWglGP("glBlendFunc");
    ringPush("glBlendFunc(0x%X,0x%X)", s, d); if (real) real(s, d);
}
void WINAPI glDrawBuffer(GLenum m) {
    static PFN_glEnable_t real = nullptr; if (!real) real = (PFN_glEnable_t)realWglGP("glDrawBuffer");
    ringPush("glDrawBuffer(0x%X)", m); if (real) real(m);
}
void WINAPI glReadBuffer(GLenum m) {
    static PFN_glEnable_t real = nullptr; if (!real) real = (PFN_glEnable_t)realWglGP("glReadBuffer");
    ringPush("glReadBuffer(0x%X)", m); if (real) real(m);
}
void WINAPI glBegin(GLenum m) {
    static PFN_glEnable_t real = nullptr; if (!real) real = (PFN_glEnable_t)realWglGP("glBegin");
    ringPush("glBegin(0x%X)", m); if (real) real(m);
}
void WINAPI glEnd(void) {
    static void (WINAPI* real)(void) = nullptr; if (!real) real = (void (WINAPI*)(void))realWglGP("glEnd");
    ringPush("glEnd()"); if (real) real();
}
typedef void (WINAPI* PFN_V2f_t)(GLfloat, GLfloat);
void WINAPI glVertex2f(GLfloat x, GLfloat y) {
    static PFN_V2f_t real = nullptr; if (!real) real = (PFN_V2f_t)realWglGP("glVertex2f");
    ringPush("glVertex2f(%.2f,%.2f)", x, y); if (real) real(x, y);
}
typedef void (WINAPI* PFN_V3f_t)(GLfloat, GLfloat, GLfloat);
void WINAPI glVertex3f(GLfloat x, GLfloat y, GLfloat z) {
    static PFN_V3f_t real = nullptr; if (!real) real = (PFN_V3f_t)realWglGP("glVertex3f");
    ringPush("glVertex3f(%.2f,%.2f,%.2f)", x, y, z); if (real) real(x, y, z);
}
void WINAPI glTexCoord2f(GLfloat s, GLfloat t) {
    static PFN_V2f_t real = nullptr; if (!real) real = (PFN_V2f_t)realWglGP("glTexCoord2f");
    ringPush("glTexCoord2f(%.4f,%.4f)", s, t); if (real) real(s, t);
}
typedef void (WINAPI* PFN_C4f_t)(GLfloat, GLfloat, GLfloat, GLfloat);
void WINAPI glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    static PFN_C4f_t real = nullptr; if (!real) real = (PFN_C4f_t)realWglGP("glColor4f");
    ringPush("glColor4f(%.2f,%.2f,%.2f,%.2f)", r, g, b, a); if (real) real(r, g, b, a);
}
void WINAPI glPushMatrix(void) {
    static void (WINAPI* real)(void) = nullptr; if (!real) real = (void (WINAPI*)(void))realWglGP("glPushMatrix");
    ringPush("glPushMatrix()"); if (real) real();
}
void WINAPI glPopMatrix(void) {
    static void (WINAPI* real)(void) = nullptr; if (!real) real = (void (WINAPI*)(void))realWglGP("glPopMatrix");
    ringPush("glPopMatrix()"); if (real) real();
}
void WINAPI glTranslatef(GLfloat x, GLfloat y, GLfloat z) {
    static PFN_V3f_t real = nullptr; if (!real) real = (PFN_V3f_t)realWglGP("glTranslatef");
    ringPush("glTranslatef(%.2f,%.2f,%.2f)", x, y, z); if (real) real(x, y, z);
}
void WINAPI glScalef(GLfloat x, GLfloat y, GLfloat z) {
    static PFN_V3f_t real = nullptr; if (!real) real = (PFN_V3f_t)realWglGP("glScalef");
    ringPush("glScalef(%.3f,%.3f,%.3f)", x, y, z); if (real) real(x, y, z);
}
} // extern C

typedef void (WINAPI* PFN_ActiveTex_t)(GLenum);
static void WINAPI w_ActiveTexture(GLenum tex) {
    static PFN_ActiveTex_t real = nullptr; if (!real) real = (PFN_ActiveTex_t)realWglGP("glActiveTexture");
    ringPush("glActiveTexture(0x%X)", tex);
    if (real) real(tex);
}
static void WINAPI w_ClientActiveTexture(GLenum tex) {
    static PFN_ActiveTex_t real = nullptr; if (!real) real = (PFN_ActiveTex_t)realWglGP("glClientActiveTexture");
    ringPush("glClientActiveTexture(0x%X)", tex);
    if (real) real(tex);
}
typedef void (WINAPI* PFN_BindBuffer_t)(GLenum, GLuint);
static void WINAPI w_BindBuffer(GLenum target, GLuint buf) {
    static PFN_BindBuffer_t real = nullptr; if (!real) real = (PFN_BindBuffer_t)realWglGP("glBindBuffer");
    ringPush("glBindBuffer(target=0x%X, buf=%u)", target, buf);
    if (real) real(target, buf);
}
struct VAPInfo { GLuint size = 0; GLenum type = 0; GLsizei stride = 0; const void* ptr = nullptr; bool enabled = false; GLboolean norm = 0; };
static VAPInfo g_vap[8];
typedef void (WINAPI* PFN_VAP_t)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
static void WINAPI w_VertexAttribPointer(GLuint idx, GLint size, GLenum type, GLboolean norm, GLsizei stride, const void* ptr) {
    static PFN_VAP_t real = nullptr; if (!real) real = (PFN_VAP_t)realWglGP("glVertexAttribPointer");
    ringPush("glVertexAttribPointer(idx=%u,size=%d,type=0x%X,stride=%d,ptr=%p)", idx, size, type, stride, ptr);
    if (idx < 8) { g_vap[idx].size = (GLuint)(size > 0 ? size : 0); g_vap[idx].type = type; g_vap[idx].stride = stride; g_vap[idx].ptr = ptr; g_vap[idx].norm = norm; }
    if (real) real(idx, size, type, norm, stride, ptr);
}
typedef void (WINAPI* PFN_EVAA_t)(GLuint);
static void WINAPI w_EnableVertexAttribArray(GLuint idx) {
    static PFN_EVAA_t real = nullptr; if (!real) real = (PFN_EVAA_t)realWglGP("glEnableVertexAttribArray");
    ringPush("glEnableVertexAttribArray(%u)", idx);
    if (idx < 8) g_vap[idx].enabled = true;
    if (real) real(idx);
}
static void WINAPI w_DisableVertexAttribArray(GLuint idx) {
    static PFN_EVAA_t real = nullptr; if (!real) real = (PFN_EVAA_t)realWglGP("glDisableVertexAttribArray");
    ringPush("glDisableVertexAttribArray(%u)", idx);
    if (idx < 8) g_vap[idx].enabled = false;
    if (real) real(idx);
}
typedef void (WINAPI* PFN_BFS_t)(GLenum, GLenum, GLenum, GLenum);
static void WINAPI w_BlendFuncSeparate(GLenum sr, GLenum dr, GLenum sa, GLenum da) {
    static PFN_BFS_t real = nullptr; if (!real) real = (PFN_BFS_t)realWglGP("glBlendFuncSeparate");
    ringPush("glBlendFuncSeparate(0x%X,0x%X,0x%X,0x%X)", sr, dr, sa, da);
    if (real) real(sr, dr, sa, da);
}


#include "hi_text.inc"
#include "boot_skip.inc"
#include "display_fix.inc"

// ---------- hooked static exports ----------
extern "C" {

__declspec(dllexport) void WINAPI glTexImage2D(GLenum target, GLint level, GLint internalformat,
    GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const void* pixels) {
    static auto real = (decltype(&glTexImage2D))realWglGP("glTexImage2D");
    { char ex[160]; _snprintf_s(ex, sizeof(ex), _TRUNCATE, "w=%d h=%d px=%p ifmt=0x%X", (int)width, (int)height, pixels, (unsigned)internalformat); logSite2("TexImage2D", ex); }
    hiOnTexImage(target, level, internalformat, width, height, border, format, type, pixels);
    logTexImage("static", target, level, internalformat, width, height, border, format, type);
    real(target, level, internalformat, width, height, border, format, type, pixels);
}
__declspec(dllexport) void WINAPI glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y,
    GLsizei w, GLsizei h, GLenum format, GLenum type, const void* pixels) {
    static auto real = (decltype(&glTexSubImage2D))realWglGP("glTexSubImage2D");
    GLuint bound = 0; auto it = g_boundTex.find(target); if (it != g_boundTex.end()) bound = it->second;
    { char ex[128]; _snprintf_s(ex, sizeof(ex), _TRUNCATE, "bound=%u %dx%d px=%p", bound, (int)w, (int)h, pixels); logSite2("TexSubImage2D", ex); }
    if (throttled("TexSubImage2D"))
        logf("TexSubImage2D target=0x%X boundTex=%u level=%d %dx%d @(%d,%d) fmt=0x%X", target, bound, level, w, h, x, y, format);
    hiOnTexSubImage(target, level, x, y, w, h, format, type, pixels);
    real(target, level, x, y, w, h, format, type, pixels);
}
__declspec(dllexport) void WINAPI glTexParameteri(GLenum target, GLenum pname, GLint param) {
    static auto real = (decltype(&glTexParameteri))realWglGP("glTexParameteri");
    if (pname == 0x2801 || pname == 0x2800 || pname == 0x2802 || pname == 0x2803 || pname == 0x813D || pname == 0x84E0) {
        GLuint bound = 0; auto it = g_boundTex.find(target); if (it != g_boundTex.end()) bound = it->second;
        logf("TexParameteri target=0x%X boundTex=%u pname=0x%X param=0x%X(%d)", target, bound, pname, param, param);
    }
    real(target, pname, param);
}
__declspec(dllexport) void WINAPI glViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    displayFixTick();
    bootSkipTick();
    logViewport(x, y, w, h);
    logSite1("Viewport");
    static auto real = (decltype(&glViewport))realWglGP("glViewport");
    GLint vx = x, vy = y; GLsizei vw = w, vh = h;
    hiOnViewport(vx, vy, vw, vh);
    real(vx, vy, vw, vh);
}
__declspec(dllexport) void WINAPI glBindTexture(GLenum target, GLuint texture) {
    static auto real = (decltype(&glBindTexture))realWglGP("glBindTexture");
    g_boundTex[target] = texture;
    real(target, texture);
}
__declspec(dllexport) void WINAPI glBindFramebuffer(GLenum target, GLuint framebuffer) {
    static auto real = (decltype(&glBindFramebuffer))realWglGP("glBindFramebuffer");
    { char ex[64]; _snprintf_s(ex, sizeof(ex), _TRUNCATE, "fbo=%u", (unsigned)framebuffer); logSite2("BindFramebuffer", ex); }
    logBindFbo("static", target, framebuffer);
    GLuint actual = hiMapBindFbo(target, framebuffer);
    real(target, actual);
}
__declspec(dllexport) void WINAPI glGenFramebuffers(GLsizei n, GLuint* framebuffers) {
    static auto real = (decltype(&glGenFramebuffers))realWglGP("glGenFramebuffers");
    real(n, framebuffers);
    g_genFboCount += n;
    if (framebuffers && n > 0) logf("GenFramebuffers n=%d first=%u", (int)n, framebuffers[0]);
}
__declspec(dllexport) void WINAPI glDeleteFramebuffers(GLsizei n, const GLuint* framebuffers) {
    static auto real = (decltype(&glDeleteFramebuffers))realWglGP("glDeleteFramebuffers");
    if (framebuffers) {
        for (GLsizei i = 0; i < n; i++) {
            GLuint f = framebuffers[i];
            fboDrop(f);
            if (g_curFbo == f) { g_curFbo = 0; g_hiBound = false; }
            if (f == g_engineTextFbo && g_textFboInit) {
                g_textFboInit = false;
                g_engineTextTex = 0;
                if (g_log) logf("hi: engine text FBO %u deleted; re-arming on next attach", f);
            }
        }
        if (g_log) logf("DeleteFramebuffers n=%d first=%u", (int)n, framebuffers[0]);
    }
    if (real) real(n, framebuffers);
}
__declspec(dllexport) void WINAPI glDeleteTextures(GLsizei n, const GLuint* textures) {
    static auto real = (decltype(&glDeleteTextures))realWglGP("glDeleteTextures");
    if (textures) {
        for (GLsizei i = 0; i < n; i++) {
            texDrop(textures[i]);
            hiOnDeleteTexture(textures[i]);
        }
        if (g_log) logf("DeleteTextures n=%d first=%u", (int)n, textures[0]);
    }
    if (real) real(n, textures);
}
__declspec(dllexport) void WINAPI glFramebufferTexture2D(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level) {
    static auto real = (decltype(&glFramebufferTexture2D))realWglGP("glFramebufferTexture2D");
    { char ex[96]; _snprintf_s(ex, sizeof(ex), _TRUNCATE, "tex=%u att=0x%X", (unsigned)texture, (unsigned)attachment); logSite2("FramebufferTexture2D", ex); }
    logFboTex("static", target, attachment, textarget, texture, level);
    hiOnAttachTex(attachment, texture);
    if (g_hiBound && g_curFbo == g_engineTextFbo) {
        static auto realBind = (decltype(&glBindFramebuffer))realWglGP("glBindFramebuffer");
        if (realBind) realBind(target, g_engineTextFbo);
        real(target, attachment, textarget, texture, level);
        if (realBind) realBind(target, g_hiFbo);
    } else {
        real(target, attachment, textarget, texture, level);
    }
}
__declspec(dllexport) void WINAPI glBlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1,
    GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum filter) {
    static auto real = (decltype(&glBlitFramebuffer))realWglGP("glBlitFramebuffer");
    logBlit("static", sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, mask, filter);
    real(sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, mask, filter);
}
__declspec(dllexport) const GLubyte* WINAPI glGetString(GLenum name) {
    static auto real = (decltype(&glGetString))realWglGP("glGetString");
    const GLubyte* r = real(name);
    if (name == 0x1F02 || name == 0x1F01) {
        static bool loggedV = false, loggedR = false;
        if (name == 0x1F02 && !loggedV) { loggedV = true; logf("GL_VERSION = %s", r ? (const char*)r : "(null)"); }
        if (name == 0x1F01 && !loggedR) { loggedR = true; logf("GL_RENDERER = %s", r ? (const char*)r : "(null)"); }
    }
    return r;
}
__declspec(dllexport) void WINAPI glFlush(void) {
    bootSkipTick();
    static auto real = (decltype(&glFlush))realWglGP("glFlush");
    long long c = ++g_flushCount;
    if ((c % 600) == 0) logf("glFlush count=%lld", c);
    real();
}
HGLRC WINAPI wglCreateContext(HDC hdc) {
    static auto real = (decltype(&wglCreateContext))GetProcAddress(g_real, "wglCreateContext");
    HGLRC r = real(hdc);
    logf("wglCreateContext hdc=%p -> %p", hdc, (void*)r);
    return r;
}
BOOL WINAPI wglMakeCurrent(HDC hdc, HGLRC ctx) {
    static auto real = (decltype(&wglMakeCurrent))GetProcAddress(g_real, "wglMakeCurrent");
    BOOL r = real(hdc, ctx);
    static HGLRC last = nullptr;
    if (ctx != last) { last = ctx; logf("wglMakeCurrent ctx=%p -> %d", (void*)ctx, (int)r); }
    return r;
}

} // extern "C"

// ---------- present-draw intercept: Lanczos upscale of the 1920x1080 FBO ----------
extern "C" {
GLenum WINAPI glGetError();
void WINAPI glGetIntegerv(GLenum, GLint*);
unsigned char WINAPI glIsEnabled(GLenum);
void WINAPI glEnable(GLenum);
void WINAPI glDisable(GLenum);
}
typedef void (WINAPI* PFN_AT)(GLenum);
typedef void (WINAPI* PFN_DrawArrays)(GLenum, GLint, GLsizei);
typedef PFN_DrawArrays (*PFN_RealDrawArraysFn)();
static PFN_DrawArrays realDrawArraysPtr() {
    static PFN_DrawArrays p = (PFN_DrawArrays)realWglGP("glDrawArrays");
    return p;
}
static GLuint g_prog = 0, g_vao = 0;
static GLint g_uTex = -1, g_uTex2 = -1, g_uSub = -1, g_uSub2 = -1, g_uTexel = -1, g_uTexel2 = -1, g_uSceneV = -1, g_uCanvas = -1, g_uVp = -1, g_uSharp = -1, g_uHas2 = -1, g_uNative2 = -1, g_uLanczos = -1;
static bool g_shaderTried = false, g_shaderOk = false;
static int g_presentCount = 0;

static bool ensurePresentShader() {
    if (g_shaderTried) return g_shaderOk;
    g_shaderTried = true;
    typedef GLuint (WINAPI* PFN_CS)(GLenum);
    typedef void (WINAPI* PFN_SS)(GLuint, GLsizei, const char* const*, const GLint*);
    typedef void (WINAPI* PFN_C)(GLuint);
    typedef void (WINAPI* PFN_GSI)(GLuint, GLenum, GLint*);
    typedef void (WINAPI* PFN_GIL)(GLuint, GLsizei, GLsizei*, char*);
    typedef GLuint (WINAPI* PFN_CP)();
    typedef void (WINAPI* PFN_AS)(GLuint, GLuint);
    typedef void (WINAPI* PFN_LP)(GLuint);
    auto pCreateShader = (PFN_CS)realWglGP("glCreateShader");
    auto pShaderSource = (PFN_SS)realWglGP("glShaderSource");
    auto pCompile = (PFN_C)realWglGP("glCompileShader");
    auto pGetShaderiv = (PFN_GSI)realWglGP("glGetShaderiv");
    auto pGetShaderLog = (PFN_GIL)realWglGP("glGetShaderInfoLog");
    auto pCreateProg = (PFN_CP)realWglGP("glCreateProgram");
    auto pAttach = (PFN_AS)realWglGP("glAttachShader");
    auto pLink = (PFN_LP)realWglGP("glLinkProgram");
    auto pGetProgiv = (PFN_GSI)realWglGP("glGetProgramiv");
    auto pGetProgLog = (PFN_GIL)realWglGP("glGetProgramInfoLog");
    typedef void (WINAPI* PFN_GVA)(GLsizei, GLuint*);
    typedef void (WINAPI* PFN_BVA)(GLuint);
    typedef GLint (WINAPI* PFN_GUL)(GLuint, const char*);
    if (!pCreateShader || !pShaderSource || !pCompile || !pCreateProg || !pAttach || !pLink) {
        logf("present: missing shader entry points");
        return false;
    }
    static const char* VS =
        "#version 140\n"
        "out vec2 vUv;\n"
        "void main(){ vec2 p = vec2(float((gl_VertexID<<1)&2), float(gl_VertexID&2));"
        " vUv = vec2(p.x, p.y); gl_Position = vec4(p*2.0-1.0, 0.0, 1.0); }\n";
    static const char* FS =
        "#version 140\n"
        "uniform sampler2D uTex; uniform sampler2D uTex2; uniform vec2 uSub; uniform vec2 uSub2; uniform vec2 uTexel; uniform vec2 uTexel2; uniform vec2 uSceneV; uniform vec2 uCanvas; uniform vec2 uVp; uniform float uSharp; uniform float uHas2; uniform float uNative2; uniform float uLanczos;\n"
        "in vec2 vUv; out vec4 frag;\n"
        "float lanc(float x){ const float PI=3.14159265; if(abs(x)<1e-4) return 1.0;"
        " if(abs(x)>=3.0) return 0.0; float px=PI*x; float q=px/3.0; return (sin(px)*sin(q))/(px*q); }\n"
        "vec4 recon(sampler2D t, vec2 center, vec2 f, vec2 ipos, vec2 texel){\n"
        " vec4 sum = vec4(0.0); float wsum = 0.0;\n"
        " for(int y=-2;y<=2;y++) for(int x=-2;x<=2;x++){\n"
        "   vec2 off = vec2(float(x),float(y))-f;\n"
        "   float wgt = lanc(off.x)*lanc(off.y);\n"
        "   sum += texture(t,(ipos+vec2(float(x),float(y)))*texel)*wgt; wsum += wgt;\n"
        " }\n"
        " return sum/max(wsum,1e-6);\n"
        "}\n"
        "void main(){\n"
        " float cx = (gl_FragCoord.x - uVp.x) / max(uVp.y - uVp.x, 1.0);\n"
        " float cy = (gl_FragCoord.y - uCanvas.x) / max(uCanvas.y - uCanvas.x, 1.0);\n"
        " if (cx < 0.0 || cx > 1.0 || cy < 0.0 || cy > 1.0) discard;\n"
        " vec2 cuv = vec2(cx, cy);\n"
        " vec2 uv = vec2(uSub.x + cuv.x * uSub.y, uSceneV.x + cuv.y * uSceneV.y);\n"
        " vec2 center = uv/uTexel;\n"
        " vec2 f = fract(center)-0.5;\n"
        " vec2 ipos = floor(center)+0.5;\n"
        " vec4 scene = (uLanczos > 0.5) ? recon(uTex, center, f, ipos, uTexel) : texture(uTex, uv);\n"
        " vec4 rawS = texture(uTex, uv);\n"
        " vec3 base = clamp(scene.rgb + (scene.rgb - rawS.rgb)*uSharp, 0.0, 1.0);\n"
        " if (uHas2 > 0.5) {\n"
        "   vec4 ov;\n"
        "   vec2 uv2 = vec2(cuv.x * uSub2.x, cuv.y * uSub2.y);\n"
        "   if (uNative2 > 0.5) { ov = texture(uTex2, uv2); }\n"
        "   else {\n"
        "     vec2 c2 = uv2/uTexel2; vec2 f2 = fract(c2)-0.5; vec2 ip2 = floor(c2)+0.5;\n"
        "     ov = (uLanczos > 0.5) ? recon(uTex2, c2, f2, ip2, uTexel2) : texture(uTex2, uv2);\n"
        "   }\n"
        "   float a = clamp(ov.a, 0.0, 1.0);\n"
        "   vec3 ovc = clamp(ov.rgb, 0.0, 1.0);\n"
        "   base = mix(base, ovc, a);\n"
        " }\n"
        " frag = vec4(base, 1.0);\n"
        "}\n";
    auto compileOne = [&](GLenum type, const char* src) -> GLuint {
        GLuint s = pCreateShader(type);
        pShaderSource(s, 1, &src, nullptr);
        pCompile(s);
        GLint ok = 0;
        pGetShaderiv(s, 0x8B81, &ok);
        if (!ok) {
            char buf[1024] = {0};
            pGetShaderLog(s, sizeof(buf), nullptr, buf);
            logf("present: shader compile failed type=0x%X: %s", type, buf);
            return 0;
        }
        return s;
    };
    GLuint vs = compileOne(0x8B31, VS);
    GLuint fs = compileOne(0x8B30, FS);
    if (!vs || !fs) return false;
    GLuint prog = pCreateProg();
    pAttach(prog, vs);
    pAttach(prog, fs);
    pLink(prog);
    GLint ok = 0;
    pGetProgiv(prog, 0x8B82, &ok);
    if (!ok) {
        char buf[1024] = {0};
        if (pGetProgLog) pGetProgLog(prog, sizeof(buf), nullptr, buf);
        logf("present: program link failed: %s", buf);
        return false;
    }
    auto pGenVAO = (PFN_GVA)realWglGP("glGenVertexArrays");
    auto pBindVAO = (PFN_BVA)realWglGP("glBindVertexArray");
    auto pGetUL = (PFN_GUL)realWglGP("glGetUniformLocation");
    if (!pGenVAO || !pBindVAO || !pGetUL) { logf("present: missing VAO/uniform entry points"); return false; }
    GLint vaoBefore = 0;
    glGetIntegerv(0x8074, &vaoBefore);
    pGenVAO(1, &g_vao);
    pBindVAO(g_vao);
    pBindVAO((GLuint)vaoBefore);
    g_prog = prog;
    g_uTex = pGetUL(prog, "uTex");
    g_uTex2 = pGetUL(prog, "uTex2");
    g_uSub = pGetUL(prog, "uSub");
    g_uSub2 = pGetUL(prog, "uSub2");
    g_uTexel = pGetUL(prog, "uTexel");
    g_uTexel2 = pGetUL(prog, "uTexel2");
    g_uSceneV = pGetUL(prog, "uSceneV");
    g_uCanvas = pGetUL(prog, "uCanvas");
    g_uVp = pGetUL(prog, "uVp");
    g_uSharp = pGetUL(prog, "uSharp");
    g_uHas2 = pGetUL(prog, "uHas2");
    g_uNative2 = pGetUL(prog, "uNative2");
    g_uLanczos = pGetUL(prog, "uLanczos");
    logf("present: shader ready prog=%u vao=%u uTex=%d uTex2=%d uSub=%d uSub2=%d uTexel=%d uTexel2=%d uSceneV=%d uCanvas=%d uVp=%d uSharp=%d uHas2=%d uNative2=%d uLanczos=%d",
         prog, g_vao, g_uTex, g_uTex2, g_uSub, g_uSub2, g_uTexel, g_uTexel2, g_uSceneV, g_uCanvas, g_uVp, g_uSharp, g_uHas2, g_uNative2, g_uLanczos);
    g_shaderOk = true;
    return true;
}

static void dumpVAP(const char* tag) {
    for (int idx = 0; idx < 4; idx++) {
        VAPInfo& v = g_vap[idx];
        if (!v.enabled || !v.ptr) { logf("VAP[%s] idx%d enabled=%d ptr=%p (no data)", tag, idx, (int)v.enabled, v.ptr); continue; }
        int stride = v.stride > 0 ? v.stride : (int)(v.size * (v.type == 0x1406 ? 4 : 1));
        char buf[1400]; int o = 0;
        for (int i = 0; i < 10; i++) {
            const unsigned char* b = (const unsigned char*)v.ptr + i * stride;
            o += _snprintf_s(buf + o, sizeof(buf) - o, _TRUNCATE, "[%d](", i);
            if (v.type == 0x1406) {
                const float* f = (const float*)b;
                for (GLuint k = 0; k < v.size && k < 4; k++) o += _snprintf_s(buf + o, sizeof(buf) - o, _TRUNCATE, "%s%.3f", k ? "," : "", (double)f[k]);
            } else if (v.type == 0x1401) {
                for (GLuint k = 0; k < v.size && k < 4; k++) o += _snprintf_s(buf + o, sizeof(buf) - o, _TRUNCATE, "%s%u", k ? "," : "", (unsigned)b[k]);
            } else {
                o += _snprintf_s(buf + o, sizeof(buf) - o, _TRUNCATE, "type0x%X", (unsigned)v.type);
            }
            o += _snprintf_s(buf + o, sizeof(buf) - o, _TRUNCATE, ") ");
        }
        logf("VAP[%s] idx%d size=%u type=0x%X stride=%d ptr=%p: %s", tag, idx, v.size, v.type, v.stride, v.ptr, buf);
    }
}


static void textDrawDiag(const char* via, GLenum mode, GLint first, GLsizei count) {
    static int td = 0;
    if (td >= 40) return;
    auto bf = g_boundFbo.find(0x8D40);
    if (bf == g_boundFbo.end() || bf->second != 3) return;
    if (!g_vpInit) return;
    td++;
    typedef void (WINAPI* PFN_GSI2)(GLenum, GLint*);
    static PFN_GSI2 pGI = (PFN_GSI2)realWglGP("glGetIntegerv");
    typedef void (WINAPI* PFN_AT3)(GLenum);
    static PFN_AT3 pAT = (PFN_AT3)realWglGP("glActiveTexture");
    GLint prog = 0, act = 0; pGI(0x8B8D, &prog); pGI(0x84E0, &act);
    pAT(0x84C0); GLint b0 = 0; pGI(0x8069, &b0);
    GLint b1 = 0; pAT(0x84C1); pGI(0x8069, &b1); pAT((GLenum)act);
    logf("TDRAW[%s] #%d prog=%d mode=0x%X first=%d count=%d bf=%u unit0=%u unit1=%u vp=%ux%u", via, td, (int)prog, (unsigned)mode, (int)first, (int)count, bf->second, (unsigned)b0, (unsigned)b1, (unsigned)g_lastVp[2], (unsigned)g_lastVp[3]);
}

static void progInfoDiag(GLuint prog) {
    static std::map<GLuint, bool> done;
    if (done.count(prog)) return;
    done[prog] = true;
    typedef void (WINAPI* PFN_GPIV)(GLuint, GLenum, GLint*);
    typedef void (WINAPI* PFN_GAS)(GLuint, GLsizei, GLsizei*, GLuint*);
    typedef void (WINAPI* PFN_GSS)(GLuint, GLsizei, GLsizei*, char*);
    static PFN_GPIV pPiv = (PFN_GPIV)realWglGP("glGetProgramiv");
    static PFN_GAS pGas = (PFN_GAS)realWglGP("glGetAttachedShaders");
    static PFN_GSS pGss = (PFN_GSS)realWglGP("glGetShaderSource");
    if (!pPiv || !pGas || !pGss) return;
    GLint n = 0; pPiv(prog, 0x8B85, &n);
    GLuint sh[8] = {0}; GLsizei got = 0;
    if (n > 8) n = 8;
    pGas(prog, n, &got, sh);
    for (GLsizei i = 0; i < got; i++) {
        GLint t = 0; typedef void (WINAPI* PFN_GSIV)(GLuint, GLenum, GLint*);
        static PFN_GSIV pSiv = (PFN_GSIV)realWglGP("glGetShaderiv");
        pSiv(sh[i], 0x8B4E, &t);
        char buf[2048] = {0}; GLsizei len = 0; pGss(sh[i], 2047, &len, buf);
        logf("PROGINFO prog=%u shader=%u type=0x%X: %s", (unsigned)prog, (unsigned)sh[i], (unsigned)t, buf);
    }
}

static void diagGlyphDraw(const char* via, GLenum mode, GLsizei count) {
    static int n = 0;
    if (n >= 3) return;
    if (!(mode == 0x0004 && count == 318)) return;
    n++;
    typedef void (WINAPI* PFN_GSI)(GLenum, GLint*);
    static PFN_GSI pGI = (PFN_GSI)realWglGP("glGetIntegerv");
    typedef void (WINAPI* PFN_GETUNI)(GLuint, GLuint, GLsizei, GLsizei*, GLint*, GLenum*, GLchar*);
    static PFN_GETUNI pGetActiveUniform = (PFN_GETUNI)realWglGP("glGetActiveUniform");
    typedef void (WINAPI* PFN_GPIV)(GLuint, GLenum, GLint*);
    static PFN_GPIV pGPiv = (PFN_GPIV)realWglGP("glGetProgramiv");
    typedef GLint (WINAPI* PFN_GUL)(GLuint, const GLchar*);
    static PFN_GUL pGUL = (PFN_GUL)realWglGP("glGetUniformLocation");
    typedef void (WINAPI* PFN_GUFV)(GLuint, GLint, GLfloat*);
    static PFN_GUFV pGUFv = (PFN_GUFV)realWglGP("glGetUniformfv");
    GLint prog = 0, bf = 0, vp[4] = {0,0,0,0};
    pGI(0x8B8D, &prog);
    pGI(0x8CA6, &bf); // GL_FRAMEBUFFER_BINDING
    pGI(0x0BA2, vp);   // GL_VIEWPORT
    GLint actTex = 0; pGI(0x84E0, &actTex);
    typedef void (WINAPI* PFN_AT2)(GLenum);
    static PFN_AT2 pAT = (PFN_AT2)realWglGP("glActiveTexture");
    GLint binds[4] = {0,0,0,0};
    for (int u = 0; u < 4; u++) { pAT((GLenum)(0x84C0 + u)); pGI(0x8069, &binds[u]); }
    pAT((GLenum)actTex);
    GLint tw[4] = {0,0,0,0}, th[4] = {0,0,0,0};
    typedef void (WINAPI* PFN_GTLP)(GLenum, GLint, GLenum, GLint*);
    static PFN_GTLP pGTLP = nullptr; if (!pGTLP) pGTLP = (PFN_GTLP)realWglGP("glGetTexLevelParameteriv");
    for (int u = 0; u < 4; u++) if (binds[u] && pGTLP) { pAT((GLenum)(0x84C0 + u)); pGTLP(0x0DE1, 0, 0x1000, &tw[u]); pGTLP(0x0DE1, 0, 0x1001, &th[u]); }
    pAT((GLenum)actTex);
    if (tw[0] <= 0) tw[0] = 0;
    logf("glyphdiag[%s]: prog=%d fbo=%d viewport=%d,%d,%d,%d active=0x%X units=[%u(%dx%d) %u(%dx%d) %u(%dx%d) %u(%dx%d)]",
         via, prog, bf, vp[0], vp[1], vp[2], vp[3], (unsigned)actTex,
         (unsigned)binds[0], tw[0], th[0], (unsigned)binds[1], tw[1], th[1], (unsigned)binds[2], tw[2], th[2], (unsigned)binds[3], tw[3], th[3]);
    if (n == 1) {
        char exeP[MAX_PATH] = {0}; GetModuleFileNameA(nullptr, exeP, MAX_PATH);
        std::string dd(exeP); size_t sl = dd.find_last_of("\\/"); dd = sl == std::string::npos ? "." : dd.substr(0, sl);
        std::string vp = dd + "\\fsn_glyphverts.txt";
        FILE* vf = fopen(vp.c_str(), "w");
        if (vf) {
            for (GLsizei i = 0; i < count; i++) {
                float p[4] = {0,0,0,0}, uv[2] = {0,0}; unsigned char col[4] = {0,0,0,0};
                if (g_vap[0].ptr) memcpy(p, (const unsigned char*)g_vap[0].ptr + i * g_vap[0].stride, 16);
                if (g_vap[1].ptr) memcpy(uv, (const unsigned char*)g_vap[1].ptr + i * g_vap[1].stride, 8);
                if (g_vap[2].ptr) memcpy(col, (const unsigned char*)g_vap[2].ptr + i * g_vap[2].stride, 4);
                fprintf(vf, "%d %.4f %.4f %.4f %.4f %.6f %.6f %u %u %u %u\n", (int)i, p[0], p[1], p[2], p[3], uv[0], uv[1], col[0], col[1], col[2], col[3]);
            }
            fclose(vf);
            logf("glyphdiag: dumped %d verts -> %s", (int)count, vp.c_str());
        }
    }
    if (n == 1 && binds[0] && tw[0] > 0 && th[0] > 0 && tw[0] <= 4096 && th[0] <= 4096) {
        typedef void (WINAPI* PFN_GETTEX)(GLenum, GLint, GLenum, GLenum, void*);
        static PFN_GETTEX pGetTexImage = nullptr; if (!pGetTexImage) pGetTexImage = (PFN_GETTEX)realWglGP("glGetTexImage");
        if (pGetTexImage) {
            size_t nn = (size_t)tw[0] * (size_t)th[0] * 4;
            unsigned char* b = (unsigned char*)malloc(nn);
            if (b) {
                pAT(0x84C0); glBindTexture(0x0DE1, (GLuint)binds[0]);
                pGetTexImage(0x0DE1, 0, 0x1908, 0x1401, b);
                char fp[MAX_PATH]; char exeP[MAX_PATH] = {0}; GetModuleFileNameA(nullptr, exeP, MAX_PATH);
                std::string dd(exeP); size_t sl = dd.find_last_of("\\/"); dd = sl == std::string::npos ? "." : dd.substr(0, sl);
                _snprintf_s(fp, sizeof(fp), _TRUNCATE, "%s\\fsn_glyphatlas_tex%u_%dx%d.raw", dd.c_str(), (unsigned)binds[0], tw[0], th[0]);
                FILE* ff = fopen(fp, "wb"); if (ff) { fwrite(b, 1, nn, ff); fclose(ff); logf("glyphdiag: dumped atlas -> %s", fp); }
                free(b);
                pAT((GLenum)actTex);
            }
        }
    }
    if (prog && pGetActiveUniform && pGPiv) {
        GLint nuni = 0; pGPiv((GLuint)prog, 0x8B86, &nuni);
        for (GLint i = 0; i < nuni && i < 12; i++) {
            char nm[64] = {0}; GLsizei len = 0; GLint sz = 0; GLenum ty = 0;
            pGetActiveUniform((GLuint)prog, (GLuint)i, 63, &len, &sz, &ty, nm);
            GLint loc = pGUL ? pGUL((GLuint)prog, nm) : -1;
            float vals[16] = {0};
            int nv = 1;
            if (ty == 0x8B5C || ty == 0x8B5D) nv = 16; // FLOAT_MAT4 / SAMPLER_2D
            if (pGUFv && loc >= 0) pGUFv((GLuint)prog, loc, vals);
            if (ty == 0x8B5C || ty == 0x8B5E || ty == 0x8B5F || ty == 0x8B60) { // matrices
                logf("  uniform %s type=0x%X loc=%d: [%.1f %.1f %.1f %.1f | %.1f %.1f %.1f %.1f | %.1f %.1f %.1f %.1f | %.1f %.1f %.1f %.1f]",
                     nm, ty, loc, vals[0], vals[1], vals[2], vals[3], vals[4], vals[5], vals[6], vals[7],
                     vals[8], vals[9], vals[10], vals[11], vals[12], vals[13], vals[14], vals[15]);
            } else if (ty == 0x8B52 || ty == 0x8B5A || ty == 0x8B57) { // vec4/float/int/bool/sampler
                logf("  uniform %s type=0x%X loc=%d: [%.3f %.3f %.3f %.3f]", nm, ty, loc, vals[0], vals[1], vals[2], vals[3]);
            } else {
                logf("  uniform %s type=0x%X loc=%d: vals[0..3]=%.3f %.3f %.3f %.3f", nm, ty, loc, vals[0], vals[1], vals[2], vals[3]);
            }
        }
    }
    // first vertices
    for (int idx = 0; idx < 3; idx++) {
        VAPInfo& v = g_vap[idx];
        if (!v.enabled || !v.ptr) continue;
        int stride = v.stride > 0 ? v.stride : (int)(v.size * (v.type == 0x1406 ? 4 : 1));
        char buf[900]; int o = 0;
        for (int i = 0; i < 6; i++) {
            const unsigned char* b = (const unsigned char*)v.ptr + i * stride;
            o += _snprintf_s(buf + o, sizeof(buf) - o, _TRUNCATE, "[%d](", i);
            if (v.type == 0x1406) { const float* f = (const float*)b; for (GLuint k = 0; k < v.size && k < 4; k++) o += _snprintf_s(buf + o, sizeof(buf) - o, _TRUNCATE, "%s%.3f", k ? "," : "", (double)f[k]); }
            else if (v.type == 0x1401) { for (GLuint k = 0; k < v.size && k < 4; k++) o += _snprintf_s(buf + o, sizeof(buf) - o, _TRUNCATE, "%s%u", k ? "," : "", (unsigned)b[k]); }
            o += _snprintf_s(buf + o, sizeof(buf) - o, _TRUNCATE, ") ");
        }
        logf("  glyph attr%d size=%u type=0x%X stride=%d: %s", idx, v.size, v.type, v.stride, buf);
    }
}

static void dumpFF(const char* tag) {
    typedef void (WINAPI* PFN_GSI)(GLenum, GLint*);
    static PFN_GSI pGI = (PFN_GSI)realWglGP("glGetIntegerv");
    static PFN_AT pAT = (PFN_AT)realWglGP("glActiveTexture");
    typedef void (WINAPI* PFN_GETENVI)(GLenum, GLenum, GLint*);
    static PFN_GETENVI pEnvI = (PFN_GETENVI)realWglGP("glGetTexEnviv");
    typedef void (WINAPI* PFN_GETENVFV)(GLenum, GLenum, GLfloat*);
    static PFN_GETENVFV pEnvF = (PFN_GETENVFV)realWglGP("glGetTexEnvfv");
    typedef void (WINAPI* PFN_GETPTR)(GLenum, void**);
    static PFN_GETPTR pGP = (PFN_GETPTR)realWglGP("glGetPointerv");
    typedef void (WINAPI* PFN_GFV)(GLenum, GLfloat*);
    static PFN_GFV pGF = (PFN_GFV)realWglGP("glGetFloatv");
    if (!pGI || !pAT) return;
    GLint act = 0; pGI(0x84E0, &act);
    GLint blend = 0, srcRGB = 0, dstRGB = 0, srcA = 0, dstA = 0, alphaTest = 0, alphaFunc = 0, alphaRef = 0, logicOp = 0;
    pGI(0x0BE2, &blend); pGI(0x80C9, &srcRGB); pGI(0x80C8, &dstRGB); pGI(0x80CB, &srcA); pGI(0x80CA, &dstA);
    pGI(0x0BC0, &alphaTest); pGI(0x0BC1, &alphaFunc); pGI(0x0BC2, &alphaRef); pGI(0x0BF2, &logicOp);
    GLint curprog = -1; pGI(0x8B8F, &curprog);
    logf("FF[%s]: active=0x%X prog=%d blend=%d srcRGB=0x%X dstRGB=0x%X srcA=0x%X dstA=0x%X alphaTest=%d func=0x%X ref=%d logic=0x%X",
         tag, act, (int)curprog, blend, srcRGB, dstRGB, srcA, dstA, alphaTest, alphaFunc, alphaRef, logicOp);
    if (pGF) {
        GLfloat mv[16] = {0}, pr[16] = {0};
        pGF(0x0BA6, mv); pGF(0x0BA7, pr);
        logf("FF[%s]: modelview=[%.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f]",
             tag, mv[0], mv[1], mv[2], mv[3], mv[4], mv[5], mv[6], mv[7], mv[8], mv[9], mv[10], mv[11], mv[12], mv[13], mv[14], mv[15]);
        logf("FF[%s]: projection=[%.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f]",
             tag, pr[0], pr[1], pr[2], pr[3], pr[4], pr[5], pr[6], pr[7], pr[8], pr[9], pr[10], pr[11], pr[12], pr[13], pr[14], pr[15]);
    }
    for (int u = 0; u < 3; u++) {
        pAT((GLenum)(0x84C0 + u));
        GLint en = glIsEnabled(0x0DE1);
        GLint mode = 0, crgb = 0, calpha = 0, s0rgb = 0, s1rgb = 0, s2rgb = 0, s0a = 0, s1a = 0, s2a = 0;
        GLint o0rgb = 0, o1rgb = 0, o2rgb = 0, o0a = 0, o1a = 0, o2a = 0, rs = 0, as = 0;
        pEnvI(0x2300, 0x2200, &mode);
        pEnvI(0x2300, 0x8571, &crgb); pEnvI(0x2300, 0x8572, &calpha);
        pEnvI(0x2300, 0x8580, &s0rgb); pEnvI(0x2300, 0x8581, &s1rgb); pEnvI(0x2300, 0x8582, &s2rgb);
        pEnvI(0x2300, 0x8588, &s0a); pEnvI(0x2300, 0x8589, &s1a); pEnvI(0x2300, 0x858A, &s2a);
        pEnvI(0x2300, 0x8590, &o0rgb); pEnvI(0x2300, 0x8591, &o1rgb); pEnvI(0x2300, 0x8592, &o2rgb);
        pEnvI(0x2300, 0x8598, &o0a); pEnvI(0x2300, 0x8599, &o1a); pEnvI(0x2300, 0x859A, &o2a);
        pEnvI(0x2300, 0x8573, &rs); pEnvI(0x2300, 0x0D1C, &as);
        GLfloat col[4] = {0,0,0,0}; pEnvF(0x2300, 0x2201, col);
        GLint tb = 0; pGI(0x8069, &tb);
        logf("FF[%s] unit%d: tex2d=%d bind=%u mode=0x%X combRGB=0x%X combA=0x%X srcRGB=(0x%X,0x%X,0x%X) srcA=(0x%X,0x%X,0x%X) opRGB=(0x%X,0x%X,0x%X) opA=(0x%X,0x%X,0x%X) scRGB=%d scA=%d envCol=(%.2f,%.2f,%.2f,%.2f)",
             tag, u, en, tb, mode, crgb, calpha, s0rgb, s1rgb, s2rgb, s0a, s1a, s2a, o0rgb, o1rgb, o2rgb, o0a, o1a, o2a, rs, as, col[0], col[1], col[2], col[3]);
    }
    pAT((GLenum)act);
    // client arrays: vertex + per-unit texcoords
    if (pGP) {
        void* vp = nullptr; pGP(0x808E, &vp);
        GLint vs = 0, vt = 0, vstr = 0; pGI(0x807A, &vs); pGI(0x807B, &vt); pGI(0x807C, &vstr);
        if (vp) {
            int step = (vstr ? vstr : vs * 4) / 4; if (step <= 0) step = vs > 0 ? vs : 2;
            float* f = (float*)vp; char buf[1024]; int o = 0;
            for (int i = 0; i < 10 && i * step + 1 < 40; i++)
                o += _snprintf_s(buf + o, sizeof(buf) - o, _TRUNCATE, "[%d]=(%.2f,%.2f,%.2f) ", i, f[i * step], f[i * step + 1], (vs >= 3 ? f[i * step + 2] : 0.0f));
            logf("FF[%s] vertices size=%d type=0x%X stride=%d: %s", tag, vs, vt, vstr, buf);
        } else logf("FF[%s] vertices: (null pointer)", tag);
        typedef void (WINAPI* PFN_CAT)(GLenum);
        static PFN_CAT pCAT = (PFN_CAT)realWglGP("glClientActiveTexture");
        for (int u = 0; u < 2; u++) {
            if (pCAT) pCAT((GLenum)(0x84C0 + u));
            GLint cc = 0; pGI(0x84E1, &cc);
            void* tp = nullptr; pGP(0x8090, &tp);
            GLint ts = 0, tt = 0, tstr = 0; pGI(0x8088, &ts); pGI(0x8089, &tt); pGI(0x808A, &tstr);
            if (tp) {
                int step = (tstr ? tstr : ts * 4) / 4; if (step <= 0) step = 2;
                float* f = (float*)tp; char buf[1024]; int o = 0;
                for (int i = 0; i < 10 && i * step + 1 < 40; i++)
                    o += _snprintf_s(buf + o, sizeof(buf) - o, _TRUNCATE, "[%d]=(%.4f,%.4f) ", i, f[i * step], f[i * step + 1]);
                logf("FF[%s] unit%d texcoords clientActive=0x%X size=%d type=0x%X stride=%d: %s", tag, u, cc, ts, tt, tstr, buf);
            } else logf("FF[%s] unit%d texcoords: (null pointer) clientActive=0x%X", tag, u, cc);
        }
        if (pCAT) pCAT(0x84C0);
    }
    dumpVAP(tag);
    dumpRing(tag);
}

static bool isPresentSceneTex(GLuint t) {
    if (!t || !g_fboTexSet.count(t)) return false;
    if (t == g_engineTextTex) return false;       // text-layer output, never the scene
    auto f = g_texFormat.find(t);
    if (f != g_texFormat.end()) {
        GLenum fm = f->second;
        if (fm != 0x1908 && fm != 0x1907 && fm != 0x80E0) return false; // color render targets only (not LA/L/depth atlases)
    }
    auto s = g_texSize.find(t);
    if (s != g_texSize.end() && (s->second.first < 256 || s->second.second < 256)) return false;
    return true;
}
static bool tryPresentDraw(GLenum mode, GLint first, GLsizei count) {
    if (first != 0 || count > 16) return false;
    auto bf = g_boundFbo.find(0x8D40);
    if (bf == g_boundFbo.end() || bf->second != 0) return false;
    if (!g_vpInit) return false;
    typedef void (WINAPI* PFN_UP)(GLuint);
    typedef void (WINAPI* PFN_1I)(GLint, GLint);
    typedef void (WINAPI* PFN_2F)(GLint, GLfloat, GLfloat);
    typedef void (WINAPI* PFN_1F)(GLint, GLfloat);
    typedef void (WINAPI* PFN_BVA)(GLuint);
    static auto pUse = (PFN_UP)realWglGP("glUseProgram");
    static auto pU1i = (PFN_1I)realWglGP("glUniform1i");
    static auto pU2f = (PFN_2F)realWglGP("glUniform2f");
    static auto pU1f = (PFN_1F)realWglGP("glUniform1f");
    static auto pBindVAO = (PFN_BVA)realWglGP("glBindVertexArray");
    static PFN_AT pActiveTex = (PFN_AT)realWglGP("glActiveTexture");
    PFN_DrawArrays real = realDrawArraysPtr();
    if (!pUse || !pU1i || !pU2f || !pU1f || !pBindVAO || !pActiveTex || !real) return false;

    // snapshot state we are going to touch
    GLint oldProg = 0, oldActive = 0x84C0, oldVao = 0;
    glGetIntegerv(0x8B8F, &oldProg);
    glGetIntegerv(0x84E0, &oldActive);
    glGetIntegerv(0x8074, &oldVao);
    GLint bindings[4] = {0, 0, 0, 0};
    for (int u = 0; u < 4; u++) { pActiveTex((GLenum)(0x84C0 + u)); glGetIntegerv(0x8069, &bindings[u]); }
    GLuint t0 = (GLuint)bindings[0];
    GLuint t1 = (GLuint)bindings[1];
    bool has2 = (t1 != 0 && t1 != t0);
    if (!isPresentSceneTex(t0)) {
        auto bt = g_boundTex.find(0x0DE1);
        t0 = (bt != g_boundTex.end()) ? bt->second : 0;
        if (!isPresentSceneTex(t0)) { pActiveTex((GLenum)oldActive); return false; }
        t1 = 0;
        has2 = false;
    }
    if (!ensurePresentShader()) { pActiveTex((GLenum)oldActive); return false; }
    if (g_presentCount == 0 || g_presentCount == 1 || g_presentCount == 50 || g_presentCount == 500 || g_presentCount == 1500 || g_presentCount == 3000 || g_presentCount == 7000) {
        char tg[64]; _snprintf_s(tg, sizeof(tg), _TRUNCATE, "p%d", (int)g_presentCount);
        dumpFF(tg);
    }

    unsigned char wasBlend = glIsEnabled(0x0BE2), wasDepth = glIsEnabled(0x0B71);
    auto sz = g_texSize.find(t0);
    int sw = sz != g_texSize.end() ? sz->second.first : 2048;
    int sh = sz != g_texSize.end() ? sz->second.second : 2048;
    bool nativeOverlay = (g_hiOverlayTex != 0 && g_hiEnabled && t1 != 0 && t1 == g_engineTextTex);
    int sw2 = sw, sh2 = sh;
    if (has2 && t1) { auto sz2 = g_texSize.find(t1); if (sz2 != g_texSize.end()) { sw2 = sz2->second.first; sh2 = sz2->second.second; } }

    // Match the engine's own final-composite geometry: the engine renders a
    // 16:9 canvas inside the viewport (for example 2560x1440 at GL rows 0..1439
    // of a 2560x1441 fullscreen window; the 1 px row above stays untouched) and
    // samples the scene from texel rows 2..1080 of the 2048x2048 scene texture.
    // Read the actual pos/UV ranges from the engine's present vertex arrays so
    // our replacement lands on exactly the same pixels (no jump when the engine
    // draws the toast batch itself and our shader draws the next frame).
    GLint vpNow[4] = {0, 0, (GLint)g_lastVp[2], (GLint)g_lastVp[3]};
    glGetIntegerv(0x0BA2, vpNow);
    float vpW = vpNow[2] > 0 ? (float)vpNow[2] : 1920.0f;
    float vpH = vpNow[3] > 0 ? (float)vpNow[3] : 1080.0f;
    float canL = 0.0f, canR = vpW, canB = 0.0f, canT = floorf(vpW * 9.0f / 16.0f + 0.5f);
    if (canT > vpH) canT = vpH;
    float u0 = 0.0f, u1s = 1920.0f / (float)sw, v0 = 2.0f / (float)sh, v1s = 1080.0f / (float)sh;
    float u20 = 0.0f, u21s = 1920.0f / (float)sw2, v20s = 0.0f, v21s = 1080.0f / (float)sh2;
    bool gotGeo = false;
    if (g_vap[0].ptr && g_vap[0].type == 0x1406 && g_vap[0].size >= 2 && g_vap[0].stride >= 8 && g_vap[0].stride <= 256 && (size_t)g_vap[0].ptr > 0x10000u) {
        float xmin = 1e30f, xmax = -1e30f, ymin = 1e30f, ymax = -1e30f;
        for (int i = 0; i < 4; i++) {
            const float* p = (const float*)((const char*)g_vap[0].ptr + (size_t)i * (size_t)g_vap[0].stride);
            if (p[0] < xmin) xmin = p[0];
            if (p[0] > xmax) xmax = p[0];
            if (p[1] < ymin) ymin = p[1];
            if (p[1] > ymax) ymax = p[1];
        }
        if (xmax > xmin + 16.0f && ymax > ymin + 16.0f && xmax <= vpW + 8.0f && xmin >= -8.0f && ymax <= vpH + 8.0f && ymin >= -8.0f) {
            canL = xmin < 0.0f ? 0.0f : xmin;
            canR = xmax > vpW ? vpW : xmax;
            canB = (vpH - ymax) < 0.0f ? 0.0f : (vpH - ymax);
            canT = (vpH - ymin) > vpH ? vpH : (vpH - ymin);
            gotGeo = (canR - canL > 16.0f && canT - canB > 16.0f);
        }
    }
    if (g_vap[2].ptr && g_vap[2].type == 0x1406 && g_vap[2].size >= 2 && g_vap[2].stride >= 8 && g_vap[2].stride <= 256 && (size_t)g_vap[2].ptr > 0x10000u) {
        float a0 = 1e30f, a1 = -1e30f, b0 = 1e30f, b1 = -1e30f;
        for (int i = 0; i < 4; i++) {
            const float* p = (const float*)((const char*)g_vap[2].ptr + (size_t)i * (size_t)g_vap[2].stride);
            if (p[0] < a0) a0 = p[0];
            if (p[0] > a1) a1 = p[0];
            if (p[1] < b0) b0 = p[1];
            if (p[1] > b1) b1 = p[1];
        }
        if (a1 > a0 && b1 > b0 && a0 >= -0.01f && b0 >= -0.01f && a1 <= 1.0f && b1 <= 1.0f) { u0 = a0; u1s = a1; v0 = b0; v1s = b1; }
        if (count >= 10) {
            float c0 = 1e30f, c1 = -1e30f, d0 = 1e30f, d1 = -1e30f;
            for (int i = 6; i < 10; i++) {
                const float* p = (const float*)((const char*)g_vap[2].ptr + (size_t)i * (size_t)g_vap[2].stride);
                if (p[0] < c0) c0 = p[0];
                if (p[0] > c1) c1 = p[0];
                if (p[1] < d0) d0 = p[1];
                if (p[1] > d1) d1 = p[1];
            }
            if (c1 > c0 && d1 > d0 && c0 >= -0.01f && d0 >= -0.01f && c1 <= 1.0f && d1 <= 1.0f) { u20 = c0; u21s = c1; v20s = d0; v21s = d1; }
        }
    }
    (void)gotGeo;

    pUse(g_prog);
    pActiveTex(0x84C0);
    glBindTexture(0x0DE1, t0);
    pU1i(g_uTex, 0);
    pU1i(g_uTex2, 1);
    pU1f(g_uHas2, has2 ? 1.0f : 0.0f);
    pU2f(g_uSub, u0, u1s - u0);
    pU2f(g_uSceneV, v0, v1s - v0);
    pU2f(g_uSub2, nativeOverlay ? 1.0f : (u21s - u20), nativeOverlay ? 1.0f : (v21s - v20s));
    pU2f(g_uCanvas, canB, canT);
    pU2f(g_uVp, canL, canR);
    pU2f(g_uTexel, 1.0f / (float)sw, 1.0f / (float)sh);
    pU2f(g_uTexel2, nativeOverlay ? 1.0f / (float)(g_hiFbW > 0 ? g_hiFbW : sw) : 1.0f / (float)sw2,
                    nativeOverlay ? 1.0f / (float)(g_hiFbH > 0 ? g_hiFbH : sh) : 1.0f / (float)sh2);
    pU1f(g_uSharp, g_hiCfg.sharpness);
    pU1f(g_uNative2, nativeOverlay ? 1.0f : 0.0f);
    pU1f(g_uLanczos, g_hiCfg.lanczos ? 1.0f : 0.0f);
    pActiveTex(0x84C1);
    glBindTexture(0x0DE1, nativeOverlay ? g_hiOverlayTex : (has2 ? t1 : 0));
    pBindVAO(g_vao);
    glDisable(0x0BE2); glDisable(0x0B71);
    real(0x0004, 0, 3);
    if (g_log && (g_presentCount == 1500 || g_presentCount == 3000)) {
        typedef void (WINAPI* PFN_READPIX)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);
        typedef void (WINAPI* PFN_READBUF)(GLenum);
        static PFN_READPIX pReadPixels = nullptr; if (!pReadPixels) pReadPixels = (PFN_READPIX)realWglGP("glReadPixels");
        static PFN_READBUF pReadBuf = nullptr; if (!pReadBuf) pReadBuf = (PFN_READBUF)realWglGP("glReadBuffer");
        if (pReadPixels && pReadBuf) {
            int ww = (int)g_lastVp[2], wh = (int)g_lastVp[3];
            size_t nn = (size_t)ww * (size_t)wh * 4;
            unsigned char* rb = (unsigned char*)malloc(nn);
            if (rb) {
                pReadBuf(0x0405);
                pReadPixels(0, 0, ww, wh, 0x1908, 0x1401, rb);
                char exeP[MAX_PATH] = {0}; GetModuleFileNameA(nullptr, exeP, MAX_PATH);
                std::string dd(exeP); size_t sl = dd.find_last_of("\\/"); if (sl == std::string::npos) dd = "."; else dd = dd.substr(0, sl);
                char fp[1024]; _snprintf_s(fp, sizeof(fp), _TRUNCATE, "%s\\fsn_comp_p%d.raw", dd.c_str(), (int)g_presentCount);
                FILE* ff = fopen(fp, "wb");
                if (ff) { fwrite(rb, 1, nn, ff); fclose(ff); }
                logf("comp readback: #%d %dx%d -> %s", (int)g_presentCount, ww, wh, fp);
                free(rb);
            }
        }
    }
    if (g_log && (g_presentCount == 1500 || g_presentCount == 3000)) {
        typedef void (WINAPI* PFN_READPIX)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);
        typedef void (WINAPI* PFN_READBUF)(GLenum);
        static PFN_READPIX pReadPixels = nullptr; if (!pReadPixels) pReadPixels = (PFN_READPIX)realWglGP("glReadPixels");
        static PFN_READBUF pReadBuf = nullptr; if (!pReadBuf) pReadBuf = (PFN_READBUF)realWglGP("glReadBuffer");
        if (pReadPixels && pReadBuf) {
            int ww = (int)g_lastVp[2], wh = (int)g_lastVp[3];
            size_t nn = (size_t)ww * (size_t)wh * 4;
            unsigned char* rb = (unsigned char*)malloc(nn);
            if (rb) {
                pReadBuf(0x0405);
                pReadPixels(0, 0, ww, wh, 0x1908, 0x1401, rb);
                char exeP[MAX_PATH] = {0}; GetModuleFileNameA(nullptr, exeP, MAX_PATH);
                std::string dd(exeP); size_t sl = dd.find_last_of("\\/"); dd = (sl == std::string::npos) ? std::string(".") : dd.substr(0, sl);
                char fp[1024]; _snprintf_s(fp, sizeof(fp), _TRUNCATE, "%s\\fsn_comp_p%d.raw", dd.c_str(), (int)g_presentCount);
                FILE* ff = fopen(fp, "wb");
                if (ff) { fwrite(rb, 1, nn, ff); fclose(ff); }
                logf("comp readback: #%d %dx%d -> %s", (int)g_presentCount, ww, wh, fp);
                free(rb);
            }
        }
    }
    if (wasBlend) glEnable(0x0BE2); else glDisable(0x0BE2);
    if (wasDepth) glEnable(0x0B71); else glDisable(0x0B71);
    // restore bindings on units 0..3 and active unit/program/vao
    for (int u = 0; u < 4; u++) { pActiveTex((GLenum)(0x84C0 + u)); glBindTexture(0x0DE1, (GLuint)bindings[u]); }
    pActiveTex((GLenum)oldActive);
    pBindVAO((GLuint)oldVao);
    pUse((GLuint)oldProg);
    g_presentCount++;
    if (g_presentCount <= 5 || (g_presentCount % 1000) == 0)
        logf("present intercept #%d scene=%u overlay=%u has2=%d native=%d storage=%dx%d mode=0x%X count=%d", g_presentCount, t0, t1, (int)has2, (int)nativeOverlay, sw, sh, mode, (int)count);
    return true;
}

static void debugDraw(const char* via, GLenum mode, GLint first, GLsizei count) {
    if (!g_log) return;
    GLuint bf = 0, bt = 0;
    auto i1 = g_boundFbo.find(0x8D40); if (i1 != g_boundFbo.end()) bf = i1->second;
    auto i2 = g_boundTex.find(0x0DE1); if (i2 != g_boundTex.end()) bt = i2->second;
    bool isFboTex = bt && g_fboTexSet.count(bt);
    char key[128];
    _snprintf_s(key, sizeof(key), _TRUNCATE, "drawdbg-%s-%x-%d-%u-%u", via, mode, (int)count, bf, bt);
    if (!throttled(key)) return;
    logf("draw[%s] mode=0x%X first=%d count=%d boundFbo=%u boundTex=%u texIsFbo=%d vpInit=%d vp=%ux%u",
         via, mode, first, (int)count, bf, bt, (int)isFboTex, (int)g_vpInit,
         g_vpInit ? (unsigned)g_lastVp[2] : 0, g_vpInit ? (unsigned)g_lastVp[3] : 0);
}

extern "C" __declspec(dllexport) void WINAPI glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    bootSkipTick();
    { char ex[96]; _snprintf_s(ex, sizeof(ex), _TRUNCATE, "mode=0x%X count=%d", (unsigned)mode, (int)count); logSite2("DrawArrays-static", ex); }
    debugDraw("static", mode, first, count);
    ringPush("glDrawArrays(mode=0x%X,first=%d,count=%d)", mode, first, (int)count);
    if (hiTryTextDraw(mode, first, count)) return;
    InterlockedExchange(&g_inPresent, 1);
    bool h = tryPresentDraw(mode, first, count);
    InterlockedExchange(&g_inPresent, 0);
    if (h) return;
    PFN_DrawArrays real = realDrawArraysPtr();
    if (real) real(mode, first, count);
}
static void WINAPI w_DrawArrays(GLenum mode, GLint first, GLsizei count) {
    bootSkipTick();
    { char ex[96]; _snprintf_s(ex, sizeof(ex), _TRUNCATE, "mode=0x%X count=%d", (unsigned)mode, (int)count); logSite2("DrawArrays-glew", ex); }
    debugDraw("glew", mode, first, count);
    ringPush("glDrawArrays(mode=0x%X,first=%d,count=%d)", mode, first, (int)count);
    if (hiTryTextDraw(mode, first, count)) return;
    InterlockedExchange(&g_inPresent, 1);
    bool h = tryPresentDraw(mode, first, count);
    InterlockedExchange(&g_inPresent, 0);
    if (h) return;
    PFN_DrawArrays real = realDrawArraysPtr();
    if (real) real(mode, first, count);
}
typedef void (WINAPI* PFN_DrawElements)(GLenum, GLsizei, GLenum, const void*);
static PFN_DrawElements realDrawElementsPtr() {
    static PFN_DrawElements p = (PFN_DrawElements)realWglGP("glDrawElements");
    return p;
}
extern "C" __declspec(dllexport) void WINAPI glDrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    bootSkipTick();
    { char ex[96]; _snprintf_s(ex, sizeof(ex), _TRUNCATE, "mode=0x%X count=%d", (unsigned)mode, (int)count); logSite2("DrawElements-static", ex); }
    debugDraw("static-el", mode, 0, count);
    ringPush("glDrawElements(count=%d)", (int)count);
    InterlockedExchange(&g_inPresent, 1);
    bool h = tryPresentDraw(mode, 0, count);
    InterlockedExchange(&g_inPresent, 0);
    if (h) return;
    PFN_DrawElements real = realDrawElementsPtr();
    if (real) real(mode, count, type, indices);
}
static void WINAPI w_DrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    bootSkipTick();
    { char ex[96]; _snprintf_s(ex, sizeof(ex), _TRUNCATE, "mode=0x%X count=%d", (unsigned)mode, (int)count); logSite2("DrawElements-glew", ex); }
    debugDraw("glew-el", mode, 0, count);
    ringPush("glDrawElements(count=%d)", (int)count);
    InterlockedExchange(&g_inPresent, 1);
    bool h = tryPresentDraw(mode, 0, count);
    InterlockedExchange(&g_inPresent, 0);
    if (h) return;
    PFN_DrawElements real = realDrawElementsPtr();
    if (real) real(mode, count, type, indices);
}

// ---------- wrappers returned through wglGetProcAddress ----------
typedef void (WINAPI* PFN_TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
typedef void (WINAPI* PFN_TexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*);
typedef void (WINAPI* PFN_TexParameteri)(GLenum, GLenum, GLint);
typedef void (WINAPI* PFN_BindTexture)(GLenum, GLuint);
typedef void (WINAPI* PFN_BindFramebuffer)(GLenum, GLuint);
typedef void (WINAPI* PFN_GenFramebuffers)(GLsizei, GLuint*);
typedef void (WINAPI* PFN_DeleteFramebuffers)(GLsizei, const GLuint*);
typedef void (WINAPI* PFN_FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef void (WINAPI* PFN_FramebufferTexture1D)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef void (WINAPI* PFN_FramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
typedef void (WINAPI* PFN_BlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
typedef void (WINAPI* PFN_GenRenderbuffers)(GLsizei, GLuint*);
typedef void (WINAPI* PFN_DeleteRenderbuffers)(GLsizei, const GLuint*);
typedef void (WINAPI* PFN_BindRenderbuffer)(GLenum, GLuint);
typedef void (WINAPI* PFN_RenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
typedef void (WINAPI* PFN_RenderbufferStorageMS)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
typedef GLenum (WINAPI* PFN_CheckFramebufferStatus)(GLenum);
typedef void (WINAPI* PFN_GenerateMipmap)(GLenum);
typedef const GLubyte* (WINAPI* PFN_GetString)(GLenum);
typedef HGLRC (WINAPI* PFN_CreateCtxAttribs)(HDC, HGLRC, const int*);
static PFN_CreateCtxAttribs g_realAttribs = nullptr;  // cached at query time (context current then)
static void WINAPI w_TexImage2D(GLenum t, GLint l, GLint f, GLsizei w, GLsizei h, GLint b, GLenum fmt, GLenum ty, const void* px) {
    static PFN_TexImage2D real = (PFN_TexImage2D)realWglGP( "glTexImage2D");
    { char ex[160]; _snprintf_s(ex, sizeof(ex), _TRUNCATE, "w=%d h=%d px=%p ifmt=0x%X", (int)w, (int)h, px, (unsigned)f); logSite2("TexImage2D", ex); }
    hiOnTexImage(t, l, f, w, h, b, fmt, ty, px);
    logTexImage("glew", t, l, f, w, h, b, fmt, ty);
    if (real) real(t, l, f, w, h, b, fmt, ty, px);
}
static void WINAPI w_TexSubImage2D(GLenum t, GLint l, GLint x, GLint y, GLsizei w, GLsizei h_, GLenum fmt, GLenum ty, const void* px) {
    static PFN_TexSubImage2D real = (PFN_TexSubImage2D)realWglGP( "glTexSubImage2D");
    GLuint bound = 0; auto it = g_boundTex.find(t); if (it != g_boundTex.end()) bound = it->second;
    { char ex[128]; _snprintf_s(ex, sizeof(ex), _TRUNCATE, "bound=%u %dx%d px=%p", bound, (int)w, (int)h_, px); logSite2("TexSubImage2D", ex); }
    if (throttled("TexSubImage2D[g]")) logf("TexSubImage2D[glew] target=0x%X boundTex=%u level=%d %dx%d @(%d,%d)", t, bound, l, w, h_, x, y);
    hiOnTexSubImage(t, l, x, y, w, h_, fmt, ty, px);
    if (real) real(t, l, x, y, w, h_, fmt, ty, px);
}
static void WINAPI w_TexParameteri(GLenum t, GLenum p, GLint v) {
    static PFN_TexParameteri real = (PFN_TexParameteri)realWglGP( "glTexParameteri");
    glTexParameteri(t, p, v); (void)real;
}
static void WINAPI w_BindTexture(GLenum t, GLuint tex) { glBindTexture(t, tex); }
static void WINAPI w_BindFramebuffer(GLenum t, GLuint fbo) {
    static PFN_BindFramebuffer realEXT = nullptr, realCORE = nullptr;
    if (!realEXT) realEXT = (PFN_BindFramebuffer)realWglGP( "glBindFramebufferEXT");
    if (!realCORE) realCORE = (PFN_BindFramebuffer)realWglGP( "glBindFramebuffer");
    { char ex[64]; _snprintf_s(ex, sizeof(ex), _TRUNCATE, "fbo=%u", (unsigned)fbo); logSite2("BindFramebuffer", ex); }
    logBindFbo("glew", t, fbo);
    GLuint actualFbo = hiMapBindFbo(t, fbo);
    if (realCORE) realCORE(t, actualFbo); else if (realEXT) realEXT(t, actualFbo);
}
static void WINAPI w_GenFramebuffers(GLsizei n, GLuint* fb) {
    static PFN_GenFramebuffers rC = nullptr, rE = nullptr;
    if (!rC) rC = (PFN_GenFramebuffers)realWglGP( "glGenFramebuffers");
    if (!rE) rE = (PFN_GenFramebuffers)realWglGP( "glGenFramebuffersEXT");
    if (rC) rC(n, fb); else if (rE) rE(n, fb);
    g_genFboCount += n;
    if (fb && n > 0) logf("GenFramebuffers[glew] n=%d first=%u", (int)n, fb[0]);
}
static void WINAPI w_DeleteFramebuffers(GLsizei n, const GLuint* fb) {
    glDeleteFramebuffers(n, fb);
}
static void WINAPI w_DeleteTextures(GLsizei n, const GLuint* textures) {
    glDeleteTextures(n, textures);
}
static void WINAPI w_FramebufferTexture2D(GLenum t, GLenum a, GLenum tt, GLuint tex, GLint lvl) {
    static PFN_FramebufferTexture2D rC = nullptr, rE = nullptr;
    if (!rC) rC = (PFN_FramebufferTexture2D)realWglGP( "glFramebufferTexture2D");
    if (!rE) rE = (PFN_FramebufferTexture2D)realWglGP( "glFramebufferTexture2DEXT");
    { char ex[96]; _snprintf_s(ex, sizeof(ex), _TRUNCATE, "tex=%u att=0x%X", (unsigned)tex, (unsigned)a); logSite2("FramebufferTexture2D", ex); }
    logFboTex("glew", t, a, tt, tex, lvl);
    hiOnAttachTex(a, tex);
    if (g_hiBound && g_curFbo == g_engineTextFbo) {
        static PFN_BindFramebuffer rBF = nullptr, rBE = nullptr;
        if (!rBF) rBF = (PFN_BindFramebuffer)realWglGP("glBindFramebuffer");
        if (!rBE) rBE = (PFN_BindFramebuffer)realWglGP("glBindFramebufferEXT");
        PFN_BindFramebuffer rb = rBF ? rBF : rBE;
        if (rb) rb(t, g_engineTextFbo);
        if (rC) rC(t, a, tt, tex, lvl); else if (rE) rE(t, a, tt, tex, lvl);
        if (rb) rb(t, g_hiFbo);
    } else {
        if (rC) rC(t, a, tt, tex, lvl); else if (rE) rE(t, a, tt, tex, lvl);
    }
}
static void WINAPI w_FramebufferTexture1D(GLenum t, GLenum a, GLenum tt, GLuint tex, GLint lvl) {
    static PFN_FramebufferTexture1D rE = (PFN_FramebufferTexture1D)realWglGP( "glFramebufferTexture1DEXT");
    logf("FramebufferTexture1D[glew] att=0x%X tex=%u level=%d", a, tex, lvl);
    if (rE) rE(t, a, tt, tex, lvl);
}
static void WINAPI w_FramebufferRenderbuffer(GLenum t, GLenum a, GLenum rt, GLuint rb) {
    static PFN_FramebufferRenderbuffer rC = nullptr, rE = nullptr;
    if (!rC) rC = (PFN_FramebufferRenderbuffer)realWglGP( "glFramebufferRenderbuffer");
    if (!rE) rE = (PFN_FramebufferRenderbuffer)realWglGP( "glFramebufferRenderbufferEXT");
    logf("FramebufferRenderbuffer[glew] att=0x%X rbtype=0x%X rb=%u", a, rt, rb);
    if (rC) rC(t, a, rt, rb); else if (rE) rE(t, a, rt, rb);
}
static void WINAPI w_BlitFramebuffer(GLint a, GLint b, GLint c, GLint d, GLint e, GLint f, GLint g, GLint h, GLbitfield m, GLenum filt) {
    static PFN_BlitFramebuffer rC = nullptr, rE = nullptr;
    if (!rC) rC = (PFN_BlitFramebuffer)realWglGP( "glBlitFramebuffer");
    if (!rE) rE = (PFN_BlitFramebuffer)realWglGP( "glBlitFramebufferEXT");
    logBlit("glew", a, b, c, d, e, f, g, h, m, filt);
    if (rC) rC(a, b, c, d, e, f, g, h, m, filt); else if (rE) rE(a, b, c, d, e, f, g, h, m, filt);
}
static void WINAPI w_GenRenderbuffers(GLsizei n, GLuint* rb) {
    static PFN_GenRenderbuffers rC = nullptr, rE = nullptr;
    if (!rC) rC = (PFN_GenRenderbuffers)realWglGP( "glGenRenderbuffers");
    if (!rE) rE = (PFN_GenRenderbuffers)realWglGP( "glGenRenderbuffersEXT");
    if (rC) rC(n, rb); else if (rE) rE(n, rb);
    if (rb && n > 0) logf("GenRenderbuffers n=%d first=%u", (int)n, rb[0]);
}
static void WINAPI w_DeleteRenderbuffers(GLsizei n, const GLuint* rb) {
    static PFN_DeleteRenderbuffers rC = nullptr, rE = nullptr;
    if (!rC) rC = (PFN_DeleteRenderbuffers)realWglGP( "glDeleteRenderbuffers");
    if (!rE) rE = (PFN_DeleteRenderbuffers)realWglGP( "glDeleteRenderbuffersEXT");
    if (rC) rC(n, rb); else if (rE) rE(n, rb);
}
static void WINAPI w_BindRenderbuffer(GLenum t, GLuint rb) {
    static PFN_BindRenderbuffer rC = nullptr, rE = nullptr;
    if (!rC) rC = (PFN_BindRenderbuffer)realWglGP( "glBindRenderbuffer");
    if (!rE) rE = (PFN_BindRenderbuffer)realWglGP( "glBindRenderbufferEXT");
    if (rC) rC(t, rb); else if (rE) rE(t, rb);
}
static void WINAPI w_RenderbufferStorage(GLenum t, GLenum f, GLsizei w, GLsizei h) {
    static PFN_RenderbufferStorage rC = nullptr, rE = nullptr;
    if (!rC) rC = (PFN_RenderbufferStorage)realWglGP( "glRenderbufferStorage");
    if (!rE) rE = (PFN_RenderbufferStorage)realWglGP( "glRenderbufferStorageEXT");
    logf("RenderbufferStorage target=0x%X ifmt=0x%X %dx%d", t, f, w, h);
    if (rC) rC(t, f, w, h); else if (rE) rE(t, f, w, h);
}
static void WINAPI w_RenderbufferStorageMS(GLenum t, GLsizei s, GLenum f, GLsizei w, GLsizei h) {
    static PFN_RenderbufferStorageMS rC = nullptr, rE = nullptr;
    if (!rC) rC = (PFN_RenderbufferStorageMS)realWglGP( "glRenderbufferStorageMultisample");
    if (!rE) rE = (PFN_RenderbufferStorageMS)realWglGP( "glRenderbufferStorageMultisampleEXT");
    logf("RenderbufferStorageMS target=0x%X samples=%d ifmt=0x%X %dx%d", t, (int)s, f, w, h);
    if (rC) rC(t, s, f, w, h); else if (rE) rE(t, s, f, w, h);
}
static GLenum WINAPI w_CheckFramebufferStatus(GLenum t) {
    static PFN_CheckFramebufferStatus rC = nullptr, rE = nullptr;
    if (!rC) rC = (PFN_CheckFramebufferStatus)realWglGP( "glCheckFramebufferStatus");
    if (!rE) rE = (PFN_CheckFramebufferStatus)realWglGP( "glCheckFramebufferStatusEXT");
    GLenum r = 0;
    if (rC) r = rC(t); else if (rE) r = rE(t);
    if (throttled("CheckFB")) logf("CheckFramebufferStatus target=0x%X -> 0x%X", t, r);
    return r;
}
static void WINAPI w_GenerateMipmap(GLenum t) {
    static PFN_GenerateMipmap rC = nullptr, rE = nullptr;
    if (!rC) rC = (PFN_GenerateMipmap)realWglGP( "glGenerateMipmap");
    if (!rE) rE = (PFN_GenerateMipmap)realWglGP( "glGenerateMipmapEXT");
    GLuint bound = 0; auto it = g_boundTex.find(t); if (it != g_boundTex.end()) bound = it->second;
    logf("GenerateMipmap target=0x%X boundTex=%u", t, bound);
    if (rC) rC(t); else if (rE) rE(t);
}
static HGLRC WINAPI w_CreateCtxAttribs(HDC hdc, HGLRC share, const int* attribs) {
    static PFN_CreateCtxAttribs real = nullptr;
    if (!real) real = g_realAttribs ? g_realAttribs : (PFN_CreateCtxAttribs)realWglGP("wglCreateContextAttribsARB");
    logf("wglCreateContextAttribsARB real=%p hdc=%p share=%p", (void*)real, hdc, (void*)share);
    if (attribs) {
        char buf[512]; int o = 0;
        for (int i = 0; i < 24 && attribs[i] != 0; i += 2)
            o += _snprintf_s(buf + o, sizeof(buf) - o, _TRUNCATE, "0x%X=%d ", attribs[i], attribs[i + 1]);
        logf("wglCreateContextAttribsARB attribs: %s", buf);
    } else {
        logf("wglCreateContextAttribsARB attribs: (null)");
    }
    HGLRC r = real ? real(hdc, share, attribs) : nullptr;
    logf("wglCreateContextAttribsARB -> %p", (void*)r);
    return r;
}

// ---------- shader source dump + program tracking ----------
static std::map<GLuint, std::string> g_shaderSrc;
static std::map<GLuint, GLenum> g_shaderType;
static void slogf(const char* fmt, ...) {
    if (!g_slog) return;
    EnterCriticalSection(&g_cs);
    va_list ap; va_start(ap, fmt); vfprintf(g_slog, fmt, ap); va_end(ap);
    fputc('\n', g_slog); fflush(g_slog);
    LeaveCriticalSection(&g_cs);
}
typedef GLuint (WINAPI* PFN_CreateShader_t)(GLenum);
typedef void (WINAPI* PFN_ShaderSource_t)(GLuint, GLsizei, const char* const*, const GLint*);
typedef void (WINAPI* PFN_CompileShader_t)(GLuint);
typedef void (WINAPI* PFN_UseProgram_t)(GLuint);
static GLuint WINAPI w_CreateShader(GLenum type) {
    static PFN_CreateShader_t real = nullptr;
    if (!real) real = (PFN_CreateShader_t)realWglGP("glCreateShader");
    GLuint sh = real ? real(type) : 0;
    g_shaderType[sh] = type;
    return sh;
}
static void WINAPI w_ShaderSource(GLuint sh, GLsizei count, const char* const* str, const GLint* len) {
    static PFN_ShaderSource_t real = nullptr;
    if (!real) real = (PFN_ShaderSource_t)realWglGP("glShaderSource");
    std::string src;
    if (str) for (GLsizei i = 0; i < count; i++) {
        if (!str[i]) continue;
        if (len && len[i] >= 0) src.append(str[i], (size_t)len[i]); else src.append(str[i]);
    }
    g_shaderSrc[sh] += src;
    if (real) real(sh, count, str, len);
}
static void WINAPI w_CompileShader(GLuint sh) {
    static PFN_CompileShader_t real = nullptr;
    if (!real) real = (PFN_CompileShader_t)realWglGP("glCompileShader");
    if (real) real(sh);
    typedef void (WINAPI* PFN_GSI2)(GLuint, GLenum, GLint*);
    static PFN_GSI2 pGSI = nullptr; if (!pGSI) pGSI = (PFN_GSI2)realWglGP("glGetShaderiv");
    GLint ok = -1; if (pGSI) pGSI(sh, 0x8B81, &ok);
    slogf("===== SHADER id=%u type=0x%X compiled=%d len=%zu at present#%d =====", sh, (unsigned)g_shaderType[sh], (int)ok, g_shaderSrc[sh].size(), (int)g_presentCount);
    slogf("%s", g_shaderSrc[sh].c_str());
    slogf("===== END SHADER id=%u =====", sh);
}
static void WINAPI w_UseProgram(GLuint prog) {
    static PFN_UseProgram_t real = nullptr;
    if (!real) real = (PFN_UseProgram_t)realWglGP("glUseProgram");
    { char ex[64]; _snprintf_s(ex, sizeof(ex), _TRUNCATE, "prog=%u", (unsigned)prog); logSite2("UseProgram", ex); }
    if (g_log) progInfoDiag(prog);
    if (real) real(prog);
    static GLuint last = 0xFFFFFFFEu;
    if (prog != last) { last = prog; slogf("UseProgram %u (t=%lu, present#%d)", prog, (unsigned)GetTickCount(), (int)g_presentCount); }
}

extern "C" FARPROC WINAPI wglGetProcAddress(const char* name) {
    static FARPROC (WINAPI* real)(const char*) = nullptr;
    if (!real) real = (FARPROC(WINAPI*)(const char*))GetProcAddress(g_real, "wglGetProcAddress");
    FARPROC orig = real ? real(name) : nullptr;
    { static int qc = 0; if (++qc <= 3000) logf("wglGetProcAddress(%s) -> %p", name ? name : "(null)", (void*)orig); }
    if (!name) return orig;
    struct Wrap { const char* n; FARPROC p; };
    static const Wrap wraps[] = {
        {"glTexImage2D", (FARPROC)w_TexImage2D},
        {"glTexSubImage2D", (FARPROC)w_TexSubImage2D},
        {"glTexParameteri", (FARPROC)w_TexParameteri},
        {"glBindTexture", (FARPROC)w_BindTexture},
        {"glBindFramebuffer", (FARPROC)w_BindFramebuffer},
        {"glBindFramebufferEXT", (FARPROC)w_BindFramebuffer},
        {"glGenFramebuffers", (FARPROC)w_GenFramebuffers},
        {"glGenFramebuffersEXT", (FARPROC)w_GenFramebuffers},
        {"glDeleteFramebuffers", (FARPROC)w_DeleteFramebuffers},
        {"glDeleteFramebuffersEXT", (FARPROC)w_DeleteFramebuffers},
        {"glDeleteTextures", (FARPROC)w_DeleteTextures},
        {"glFramebufferTexture2D", (FARPROC)w_FramebufferTexture2D},
        {"glFramebufferTexture2DEXT", (FARPROC)w_FramebufferTexture2D},
        {"glFramebufferTexture1DEXT", (FARPROC)w_FramebufferTexture1D},
        {"glFramebufferRenderbuffer", (FARPROC)w_FramebufferRenderbuffer},
        {"glFramebufferRenderbufferEXT", (FARPROC)w_FramebufferRenderbuffer},
        {"glBlitFramebuffer", (FARPROC)w_BlitFramebuffer},
        {"glBlitFramebufferEXT", (FARPROC)w_BlitFramebuffer},
        {"glGenRenderbuffers", (FARPROC)w_GenRenderbuffers},
        {"glGenRenderbuffersEXT", (FARPROC)w_GenRenderbuffers},
        {"glDeleteRenderbuffers", (FARPROC)w_DeleteRenderbuffers},
        {"glDeleteRenderbuffersEXT", (FARPROC)w_DeleteRenderbuffers},
        {"glBindRenderbuffer", (FARPROC)w_BindRenderbuffer},
        {"glBindRenderbufferEXT", (FARPROC)w_BindRenderbuffer},
        {"glRenderbufferStorage", (FARPROC)w_RenderbufferStorage},
        {"glRenderbufferStorageEXT", (FARPROC)w_RenderbufferStorage},
        {"glRenderbufferStorageMultisample", (FARPROC)w_RenderbufferStorageMS},
        {"glRenderbufferStorageMultisampleEXT", (FARPROC)w_RenderbufferStorageMS},
        {"glCheckFramebufferStatus", (FARPROC)w_CheckFramebufferStatus},
        {"glCheckFramebufferStatusEXT", (FARPROC)w_CheckFramebufferStatus},
        {"glGenerateMipmap", (FARPROC)w_GenerateMipmap},
        {"glGenerateMipmapEXT", (FARPROC)w_GenerateMipmap},
        {"wglCreateContextAttribsARB", (FARPROC)w_CreateCtxAttribs},
        {"glCreateShader", (FARPROC)w_CreateShader},
        {"glShaderSource", (FARPROC)w_ShaderSource},
        {"glCompileShader", (FARPROC)w_CompileShader},
        {"glUseProgram", (FARPROC)w_UseProgram},
        {"glActiveTexture", (FARPROC)w_ActiveTexture},
        {"glClientActiveTexture", (FARPROC)w_ClientActiveTexture},
        {"glBindBuffer", (FARPROC)w_BindBuffer},
        {"glVertexAttribPointer", (FARPROC)w_VertexAttribPointer},
        {"glEnableVertexAttribArray", (FARPROC)w_EnableVertexAttribArray},
        {"glDisableVertexAttribArray", (FARPROC)w_DisableVertexAttribArray},
        {"glBlendFuncSeparate", (FARPROC)w_BlendFuncSeparate},
        {"glDrawArrays", (FARPROC)w_DrawArrays},
        {"glDrawElements", (FARPROC)w_DrawElements},
        {"glViewport", (FARPROC)&glViewport},
    };
    for (auto& w : wraps) {
        if (strcmp(name, w.n) == 0) {
            if (orig && strcmp(name, "wglCreateContextAttribsARB") == 0)
                g_realAttribs = (PFN_CreateCtxAttribs)orig;
            return w.p; // return wrapper even if driver lookup failed; wrapper resolves via ICD at call time
        }
    }
    return orig;
}

static std::string g_gameDir;
static LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep) {
    char path[MAX_PATH] = {0};
    _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\fsn_gl_crash.log", g_gameDir.c_str());
    HANDLE hf = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER z; z.QuadPart = 0; SetFilePointerEx(hf, z, nullptr, FILE_END);
        char mod[MAX_PATH] = {0};
        void* addr = ep->ExceptionRecord->ExceptionAddress;
        GetModuleFileNameA((HMODULE)addr, mod, MAX_PATH);
        char buf[1024];
        int n = _snprintf_s(buf, sizeof(buf), _TRUNCATE,
            "CRASH pid=%u code=0x%08X addr=%p module=%s rip=%p rsp=%p\r\n",
            (unsigned)GetCurrentProcessId(), (unsigned)ep->ExceptionRecord->ExceptionCode,
            addr, mod, (void*)ep->ContextRecord->Rip, (void*)ep->ContextRecord->Rsp);
        DWORD wr = 0; WriteFile(hf, buf, (DWORD)n, &wr, nullptr);
        CloseHandle(hf);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

static DWORD WINAPI DumpThread(LPVOID) {
    Sleep(25000);
    HMODULE base = GetModuleHandleA(nullptr);
    if (!base) return 0;
    BYTE* b = (BYTE*)base;
    LONG e_lfanew = *(LONG*)(b + 0x3C);
    DWORD sizeOfImage = *(DWORD*)(b + e_lfanew + 24 + 56);  // NT headers: optional header SizeOfImage offset (PE32+ 56)
    char exePath[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, exePath, MAX_PATH);
    std::string dir(exePath);
    size_t slash = dir.find_last_of("\\/");
    dir = (slash == std::string::npos) ? std::string(".") : dir.substr(0, slash);
    std::string path = dir + "\\fsn_image_dump.bin";
    HANDLE hf = CreateFileA(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) { logf("dump: create failed err=%u", (unsigned)GetLastError()); return 0; }
    logf("dump: writing %u bytes from %p to %s", sizeOfImage, (void*)base, path.c_str());
    const DWORD CH = 65536;
    BYTE* buf = (BYTE*)HeapAlloc(GetProcessHeap(), 0, CH);
    DWORD total = 0; int fails = 0;
    for (DWORD off = 0; off < sizeOfImage; off += CH) {
        DWORD chunk = sizeOfImage - off > CH ? CH : sizeOfImage - off;
        SIZE_T rd = 0;
        BOOL ok = ReadProcessMemory(GetCurrentProcess(), b + off, buf, chunk, &rd);
        if (!ok || rd < chunk) { fails++; memset(buf + rd, 0, chunk - rd); }
        DWORD wr = 0; WriteFile(hf, buf, chunk, &wr, nullptr);
        total += chunk;
    }
    HeapFree(GetProcessHeap(), 0, buf);
    CloseHandle(hf);
    logf("dump: done %u bytes fails=%d", total, fails);
    return 0;
}

struct PatchSite { DWORD rva; BYTE orig[10]; BYTE repl[10]; int len; const char* label; };
static const PatchSite kSites[] = {
    // SetSize(1920,1080) call in init func 0x1B31B0
    {0x1B3984, {0xBA,0x80,0x07,0x00,0x00}, {0xBA,0x00,0x0A,0x00,0x00}, 5, "SetSize.argW"},
    {0x1B3989, {0x41,0xB8,0x38,0x04,0x00,0x00}, {0x41,0xB8,0xA0,0x05,0x00,0x00}, 6, "SetSize.argH"},
};
static DWORD WINAPI PatchThread(LPVOID) {
    HMODULE base = GetModuleHandleA(nullptr);
    if (!base) return 0;
    const int N = (int)(sizeof(kSites) / sizeof(kSites[0]));
    bool done[8] = {false};
    int remaining = N;
    DWORD tStart = GetTickCount();
    for (int iter = 0; iter < 2000000 && remaining > 0; iter++) {
        for (int s = 0; s < N; s++) {
            if (done[s]) continue;
            BYTE* p = (BYTE*)base + kSites[s].rva;
            if (memcmp(p, kSites[s].orig, kSites[s].len) == 0) {
                LPVOID page = (LPVOID)((uintptr_t)p & ~0xFFF);
                DWORD oldProt = 0;
                if (VirtualProtect(page, 0x2000, PAGE_EXECUTE_READWRITE, &oldProt)) {
                    memcpy(p, kSites[s].repl, kSites[s].len);
                    DWORD tmp = 0;
                    VirtualProtect(page, 0x2000, oldProt, &tmp);
                    logf("codepatch: %s patched iter=%d t=%lu", kSites[s].label, iter, (unsigned)GetTickCount());
                } else {
                    logf("codepatch: %s VirtualProtect failed err=%u", kSites[s].label, (unsigned)GetLastError());
                }
                done[s] = true;
                remaining--;
            }
        }
        if (remaining > 0) Sleep(GetTickCount() - tStart < 10000 ? 0 : 1);
    }
    logf("codepatch: done remaining=%d", remaining);
    // Enforcer: once the 2560-sized FBOs exist, keep the stage-size globals
    // BC8624/BC8620 pinned at 1920/1080 so layer projection (which divides by
    // BC8624) treats the frame as a 1920 stage rendered into the larger FBO.
    // Later SetSize calls (splash etc.) may overwrite them; re-pin within 20ms.
    float* rendW = (float*)((BYTE*)base + 0xBC8624);
    float* rendH = (float*)((BYTE*)base + 0xBC8620);
    int writes = 0;
    while (true) {
        if (g_genFboCount >= 4 && (*rendW != 1920.0f || *rendH != 1080.0f)) {
            float ow = *rendW, oh = *rendH;
            *rendW = 1920.0f;
            *rendH = 1080.0f;
            if (++writes <= 8)
                logf("codepatch: BC8624/BC8620 %.1fx%.1f -> 1920x1080 (write #%d genFbo=%ld)",
                     (double)ow, (double)oh, writes, g_genFboCount);
        }
        Sleep(20);
    }
}

static void patchTableInMemory() {
    HMODULE exe = GetModuleHandleA(nullptr);
    if (!exe) return;
    BYTE* entry = (BYTE*)exe + 0x9E9CD0 + 2 * 8;  // preset table entry 2 (1920x1080)
    LPVOID page = (LPVOID)((uintptr_t)entry & ~0xFFF);
    DWORD oldProt = 0;
    if (VirtualProtect(page, 0x2000, PAGE_READWRITE, &oldProt)) {
        DWORD* e = (DWORD*)entry;
        logf("runtime table patch: entry2 %ux%u -> 2560x1440 at %p", e[0], e[1], (void*)e);
        e[0] = 2560; e[1] = 1440;
        DWORD tmp = 0;
        VirtualProtect(page, 0x2000, oldProt, &tmp);
    } else {
        logf("runtime table patch: VirtualProtect failed err=%u", (unsigned)GetLastError());
    }
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        InitializeCriticalSection(&g_cs);
        g_csInit = true;
        g_selfModule = hModule;
        hiLoadConfig();
        char exePath[MAX_PATH] = {0};
        GetModuleFileNameA(nullptr, exePath, MAX_PATH);
        std::string dir(exePath);
        size_t slash = dir.find_last_of("\\/");
        dir = (slash == std::string::npos) ? std::string(".") : dir.substr(0, slash);
        g_gameDir = dir;
        // Real OpenGL: legacy opengl32s.dll next to the game if present, otherwise a
        // renamed copy of the system opengl32.dll in %TEMP%\fsn_hd_text.
        g_real = nullptr;
        std::string realPath = dir + "\\opengl32s.dll";
        if (GetFileAttributesA(realPath.c_str()) != INVALID_FILE_ATTRIBUTES) g_real = LoadLibraryA(realPath.c_str());
        if (!g_real) {
            char sysDir[MAX_PATH] = {0};
            GetSystemDirectoryA(sysDir, MAX_PATH);
            std::string src = std::string(sysDir) + "\\opengl32.dll";
            std::string dst = hiTempSubDir() + "\\fsn_gl_native_x64.dll";
            WIN32_FILE_ATTRIBUTE_DATA sa, da;
            bool needCopy = true;
            if (GetFileAttributesExA(src.c_str(), GetFileExInfoStandard, &sa) &&
                GetFileAttributesExA(dst.c_str(), GetFileExInfoStandard, &da)) {
                if (sa.nFileSizeLow == da.nFileSizeLow && sa.nFileSizeHigh == da.nFileSizeHigh) needCopy = false;
            }
            if (needCopy) { DeleteFileA(dst.c_str()); CopyFileA(src.c_str(), dst.c_str(), TRUE); }
            g_real = LoadLibraryA(dst.c_str());
            if (!g_real) {
                DeleteFileA(dst.c_str());
                if (CopyFileA(src.c_str(), dst.c_str(), TRUE)) g_real = LoadLibraryA(dst.c_str());
            }
            if (!g_real) g_real = LoadLibraryA(src.c_str());
        }
        SetUnhandledExceptionFilter(CrashFilter);
        if (g_real) fillRealPointers();
        if (g_hiCfg.debugLog) {
            std::string logPath = dir + "\\fsn_gl_trace.log";
            g_slog = fopen((dir + "\\fsn_shaders.log").c_str(), "w");
            g_log = fopen(logPath.c_str(), "a");
            if (g_log) logf("=== fsn hd-text proxy attached pid=%u real=%p cfg: enabled=%d scale=%s sizes=%zu lanczos=%d sharp=%.2f skip_notice=%d keep_fullscreen=%d ===",
                            (unsigned)GetCurrentProcessId(), (void*)g_real, (int)g_hiCfg.enabled,
                            g_hiCfg.scaleAuto ? "auto" : "fixed", g_hiCfg.sizes.size(), (int)g_hiCfg.lanczos, (double)g_hiCfg.sharpness,
                            (int)g_hiCfg.skipNotice, (int)g_hiCfg.keepFullscreen);
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_log) { logf("=== detach flushcount=%lld", g_flushCount); fclose(g_log); g_log = nullptr; }
        if (g_csInit) DeleteCriticalSection(&g_cs);
    }
    return TRUE;
}
