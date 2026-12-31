#include "hw_render.h"
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <dlfcn.h>

#define HWLOG(...) __android_log_print(ANDROID_LOG_INFO, "hw_render", __VA_ARGS__)

namespace {

// Layout of struct retro_hw_render_callback from the libretro API.
struct HwCallback {
    int context_type;
    void (*context_reset)(void);
    uintptr_t (*get_current_framebuffer)(void);
    void (*(*get_proc_address)(const char *))(void);
    bool depth;
    bool stencil;
    bool bottom_left_origin;
    unsigned version_major;
    unsigned version_minor;
    bool cache_context;
    void (*context_destroy)(void);
    bool debug_context;
};

enum { CTX_GLES2 = 2, CTX_GLES3 = 4, CTX_GLES_VERSION = 5 };

HwCallback g_cb = {};
bool g_active = false;
bool g_ready = false;
unsigned g_max_w = 640, g_max_h = 480;
EGLDisplay g_display = EGL_NO_DISPLAY;
EGLContext g_context = EGL_NO_CONTEXT;
GLuint g_fbo = 0, g_color = 0, g_depth = 0, g_copy_fbo = 0;
unsigned g_tex = 0, g_tex_w = 0, g_tex_h = 0;
bool g_made_current = false;

uintptr_t current_framebuffer() { return g_fbo; }

void (*proc_address(const char *sym))(void) {
    void (*p)(void) = (void (*)(void))eglGetProcAddress(sym);
    if (!p) p = (void (*)(void))dlsym(RTLD_DEFAULT, sym);
    return p;
}

// Put GL back into the state the frontend's own drawing code expects.
void restore_state() {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindVertexArray(0);
    GLint attribs = 0;
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &attribs);
    for (GLint i = 0; i < attribs; i++) {
        glDisableVertexAttribArray(i);
        glVertexAttribDivisor(i, 0);
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glBlendEquation(GL_FUNC_ADD);
    glClearColor(0.f, 0.f, 0.f, 1.f);
    for (int unit = 7; unit >= 0; unit--) {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindSampler(unit, 0);
    }
    glUseProgram(0);
}

// Objects from a lost context are gone already, so names are just dropped.
void create_target() {
    glGenTextures(1, &g_color);
    glBindTexture(GL_TEXTURE_2D, g_color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, g_max_w, g_max_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    glGenFramebuffers(1, &g_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_color, 0);
    g_depth = 0;
    if (g_cb.depth || g_cb.stencil) {
        glGenRenderbuffers(1, &g_depth);
        glBindRenderbuffer(GL_RENDERBUFFER, g_depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, g_max_w, g_max_h);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, g_depth);
        glBindRenderbuffer(GL_RENDERBUFFER, 0);
    }
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    HWLOG("framebuffer %ux%u status 0x%x", g_max_w, g_max_h, status);
    glClear(GL_COLOR_BUFFER_BIT);
    glGenFramebuffers(1, &g_copy_fbo);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

} // namespace

void hw_reset() {
    g_cb = {};
    g_active = g_ready = g_made_current = false;
    g_max_w = 640;
    g_max_h = 480;
    g_display = EGL_NO_DISPLAY;
    g_context = EGL_NO_CONTEXT;
    g_fbo = g_color = g_depth = g_copy_fbo = 0;
    g_tex = g_tex_w = g_tex_h = 0;
}

bool hw_set_callback(void *retro_callback) {
    HwCallback *cb = (HwCallback *)retro_callback;
    if (!cb) return false;
    if (cb->context_type != CTX_GLES2 && cb->context_type != CTX_GLES3 &&
        cb->context_type != CTX_GLES_VERSION) {
        HWLOG("unsupported context type %d", cb->context_type);
        return false;
    }
    cb->get_current_framebuffer = current_framebuffer;
    cb->get_proc_address = proc_address;
    g_cb = *cb;
    g_active = true;
    return true;
}

bool hw_active() { return g_active; }
bool hw_ready() { return g_ready; }

void hw_set_max_size(unsigned w, unsigned h) {
    if (w) g_max_w = w;
    if (h) g_max_h = h;
}

void hw_prepare() {
    if (!g_active) return;
    EGLContext now = eglGetCurrentContext();
    if (now == EGL_NO_CONTEXT || now == g_context) return;
    g_display = eglGetCurrentDisplay();
    g_context = now;
    g_tex = g_tex_w = g_tex_h = 0;
    create_target();
    if (g_cb.context_reset) g_cb.context_reset();
    restore_state();
    g_ready = true;
}

void hw_present(unsigned texture, unsigned w, unsigned h, bool new_frame) {
    if (!g_ready) return;
    restore_state();
    if (!new_frame || !w || !h) return;
    if (w > g_max_w) w = g_max_w;
    if (h > g_max_h) h = g_max_h;

    if (texture != g_tex || w != g_tex_w || h != g_tex_h) {
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        g_tex = texture;
        g_tex_w = w;
        g_tex_h = h;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_copy_fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    // The frontend's textures hold the top row first; GL cores draw bottom up.
    const bool flip = g_cb.bottom_left_origin;
    glBlitFramebuffer(0, 0, w, h, 0, flip ? h : 0, w, flip ? 0 : h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    // Cores leave arbitrary alpha behind; shaders expect opaque pixels.
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
    glClear(GL_COLOR_BUFFER_BIT);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void hw_make_current() {
    if (!g_active || g_context == EGL_NO_CONTEXT) return;
    if (eglGetCurrentContext() != EGL_NO_CONTEXT) return;
    // Paused: there is no window surface, so bind the context without one.
    g_made_current = eglMakeCurrent(g_display, EGL_NO_SURFACE, EGL_NO_SURFACE, g_context) == EGL_TRUE;
    if (!g_made_current) HWLOG("could not make context current: 0x%x", eglGetError());
}

void hw_release_current() {
    if (!g_active) return;
    if (eglGetCurrentContext() != EGL_NO_CONTEXT) restore_state();
    if (g_made_current) {
        eglMakeCurrent(g_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        g_made_current = false;
    }
}

void hw_read_frame(void *dst, unsigned w, unsigned h) {
    if (!g_ready || !g_tex || w != g_tex_w || h != g_tex_h) return;
    if (eglGetCurrentContext() == EGL_NO_CONTEXT) return;
    glBindFramebuffer(GL_FRAMEBUFFER, g_copy_fbo);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, dst);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}
