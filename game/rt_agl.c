// AGL (Carbon OpenGL) on top of the host's single GL context.
//
// Aspyr's D3D9->GL layer creates its context with aglCreatePixelFormat / aglCreateContext / aglSetWindowRef and
// presents with aglSwapBuffers. The host already owns the window and a GL context, so, like the framework's
// NSOpenGLContext and CGL shims, every AGL context is a handle for that one context: making it current binds the
// host context on the calling thread (the game's render thread) and swapping presents through the host.
#include "rt.h"
#include "game32.h"
#include "glq.h"
#include <OpenGL/OpenGL.h>
#include <stdio.h>
#include <stdlib.h>

void *host_cgl_context(void);
void host_note_gl_bind(void);

#define AGL_PIXFMT 0x7A00u
#define AGL_CTX0 0x7A10u
#define AGL_SWAP_INTERVAL 222
#define RET(v) (c->eax = (uint32_t)(v))

static uint32_t nctx;
static uint32_t ctx_window[16];
static _Thread_local uint32_t cur_ctx;

void I__aglCreatePixelFormat(CPU *c) {
    RET(AGL_PIXFMT);
}

void I__aglDestroyPixelFormat(CPU *c) { RET(1); }

void I__aglCreateContext(CPU *c) {
    uint32_t h = AGL_CTX0 + (nctx < 15 ? nctx++ : 15);
    if (ARG(1)) fprintf(stderr, "[agl] warning: shared contexts all map to the host's one context\n");
    RET(h);
}

void I__aglDestroyContext(CPU *c) {
    if (cur_ctx == ARG(0)) cur_ctx = 0;
    RET(1);
}

void I__aglSetCurrentContext(CPU *c) {
    uint32_t h = ARG(0);
    CGLError e = kCGLNoError;
    if (!glq_bind(h != 0)) {   // with the GL thread the context stays bound there
        if (h) host_note_gl_bind();
        e = CGLSetCurrentContext(h ? (CGLContextObj)host_cgl_context() : NULL);
    }
    if (e != kCGLNoError) fprintf(stderr, "[agl] aglSetCurrentContext(0x%x) failed: %d\n", h, (int)e);
    cur_ctx = e == kCGLNoError ? h : cur_ctx;
    RET(e == kCGLNoError);
}

void I__aglGetCurrentContext(CPU *c) { RET(cur_ctx); }

void I__aglSetWindowRef(CPU *c) {
    uint32_t h = ARG(0);
    if (h >= AGL_CTX0 && h < AGL_CTX0 + 16) ctx_window[h - AGL_CTX0] = ARG(1);
    RET(1);
}

void I__aglGetWindowRef(CPU *c) {
    uint32_t h = ARG(0);
    RET(h >= AGL_CTX0 && h < AGL_CTX0 + 16 ? ctx_window[h - AGL_CTX0] : 0);
}

void I__aglSwapBuffers(CPU *c) {
    glq_present();
    RET(1);
}

void I__aglUpdateContext(CPU *c) { RET(1); }

void I__aglSetInteger(CPU *c) {
    RET(1);
}

void I__aglGetInteger(CPU *c) {
    if (ARG(2)) wr32(ARG(2), ARG(1) == AGL_SWAP_INTERVAL ? 1 : 0);
    RET(1);
}

void I__aglEnable(CPU *c) { RET(1); }
void I__aglDisable(CPU *c) { RET(1); }
void I__aglIsEnabled(CPU *c) { RET(0); }
void I__aglGetError(CPU *c) { RET(0); }
void I__aglDestroyPBuffer(CPU *c) { RET(1); }
void I__aglUseFont(CPU *c) { RET(0); } // bitmap fonts from Font Manager: not available
void I__CGLClearDrawable(CPU *c) { RET(0); }
