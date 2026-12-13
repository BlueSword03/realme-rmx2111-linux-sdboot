/* shm3d.c - On-screen 3D through Mesa Zink (Mali-G57) with wl_shm presentation.
 *
 * Rationale: this device's mtk_drm exposes no render node (no DRIVER_RENDER) and the
 * running phoc uses WLR_RENDERER=pixman, so no zwp_linux_dmabuf_v1 global exists.
 * Any dmabuf-based swapchain (vulkan-wsi-layer, wlroots GLES2) therefore cannot create
 * a surface today. To still prove GPU rasterization reaches the panel, this test renders
 * a spinning textured-lit cube with GLES2 on Zink into an FBO, glReadPixels into a
 * wl_shm buffer, and commits that to a real xdg_toplevel on the live Phosh compositor.
 */
#define _DEFAULT_SOURCE
#include <wayland-client.h>
#include <xdg-shell-client-protocol.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <math.h>

static struct wl_display *dpy;
static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static int W = 360, H = 800;

static void wm_ping(void *d, struct xdg_wm_base *w, uint32_t serial) { xdg_wm_base_pong(w, serial); }
static int g_configured = 0;
static void xs_configure(void *d, struct xdg_surface *xs, uint32_t serial)
{ xdg_surface_ack_configure(xs, serial); g_configured = 1; }
static const struct xdg_surface_listener xs_l = { xs_configure };
static const struct xdg_wm_base_listener wm_l = { wm_ping };

static void reg_glob(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver)
{
    if (!strcmp(iface, "wl_compositor")) comp = wl_registry_bind(r, name, &wl_compositor_interface, ver > 4 ? 4 : ver);
    else if (!strcmp(iface, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, "xdg_wm_base")) { wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1); xdg_wm_base_add_listener(wm, &wm_l, NULL); }
}
static void reg_rem(void *d, struct wl_registry *r, uint32_t name) {}
static const struct wl_registry_listener reg_l = { reg_glob, reg_rem };

struct buf { struct wl_buffer *b; void *data; size_t size; };

static struct buf make_buf(int w, int h)
{
    struct buf r = {0};
    int stride = w * 4;
    r.size = (size_t)stride * h;
    char p[64]; snprintf(p, sizeof p, "/tmp/shm3d-%d", getpid());
    int fd = open(p, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (ftruncate(fd, r.size) < 0) { perror("ftruncate"); exit(1); }
    r.data = mmap(NULL, r.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    unlink(p);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, r.size);
    r.b = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool); close(fd);
    return r;
}

static GLuint prog, vbo, ibo, fbo, rb, depthrb;
static const float verts[] = {
    /* cube: 8 corners, 3 floats each, plus normal 3 */
    -1,-1,-1, 0,0,-1,  1,-1,-1, 0,0,-1,  1, 1,-1, 0,0,-1,  -1, 1,-1, 0,0,-1,
    -1,-1, 1, 0,0, 1,  1,-1, 1, 0,0, 1,  1, 1, 1, 0,0, 1,  -1, 1, 1, 0,0, 1,
};
static const unsigned short idx[] = {0,1,2,0,2,3, 4,6,5,4,7,6, 0,4,5,0,5,1, 1,5,6,1,6,2, 2,6,7,2,7,3, 3,7,4,3,4,0};

static const char *VS =
"attribute vec3 p; attribute vec3 n; uniform mat4 mvp; varying vec3 vn; varying vec3 vp;\n"
"void main(){ vp = p; vn = n; gl_Position = mvp * vec4(p,1.0); }\n";
static const char *FS =
"precision mediump float; varying vec3 vn; varying vec3 vp;\n"
"void main(){ vec3 L = normalize(vec3(0.4,0.7,0.7));\n"
"  float d = max(dot(normalize(vn), L), 0.0);\n"
"  vec3 c = vec3(0.15,0.55,0.95) * (0.25 + 0.75*d) + vec3(0.25,0.1,0.0) * vp.z;\n"
"  gl_FragColor = vec4(c,1.0); }\n";

static GLuint mk(GLenum t, const char *src)
{
    GLuint s = glCreateShader(t); glShaderSource(s, 1, &src, NULL); glCompileShader(s);
    GLint ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char b[1024]; glGetShaderInfoLog(s, sizeof b, NULL, b); fprintf(stderr, "shader: %s\n", b); }
    return s;
}

static void m_identity(float m[16]) { memset(m, 0, 64); m[0]=m[5]=m[10]=m[15]=1.0f; }

static void m_mul(float o[16], const float a[16], const float b[16])
{
    /* column-major: o = a * b */
    float t[16];
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++) {
            float s = 0;
            for (int k = 0; k < 4; k++) s += a[k*4+r] * b[c*4+k];
            t[c*4+r] = s;
        }
    memcpy(o, t, sizeof t);
}

static void m_perspective(float m[16], float fovy, float aspect, float zn, float zf)
{
    memset(m, 0, 64);
    float f = 1.0f / tanf(fovy * 0.5f * (float)M_PI / 180.0f);
    m[0] = f / aspect; m[5] = f;
    m[10] = (zf + zn) / (zn - zf); m[11] = -1.0f;
    m[14] = (2.0f * zf * zn) / (zn - zf);
}

static void m_translate(float m[16], float x, float y, float z)
{
    m_identity(m); m[12] = x; m[13] = y; m[14] = z;
}

static void m_rotate_y(float m[16], float a)
{
    m_identity(m);
    float c = cosf(a), s = sinf(a);
    m[0] = c; m[2] = -s; m[8] = s; m[10] = c;
}

int main(int argc, char **argv)
{
    int frames = argc > 1 ? atoi(argv[1]) : 240;
    dpy = wl_display_connect(NULL);
    if (!dpy) { fprintf(stderr, "no wayland display\n"); return 1; }
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_l, NULL);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !wm) { fprintf(stderr, "missing globals comp=%p shm=%p wm=%p\n", (void*)comp, (void*)shm, (void*)wm); return 1; }

    struct wl_surface *surf = wl_compositor_create_surface(comp);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, surf);
    xdg_surface_add_listener(xs, &xs_l, NULL);
    struct xdg_toplevel *tl = xdg_surface_get_toplevel(xs);
    xdg_toplevel_set_title(tl, "GPU Phase1: zink 3D (wl_shm)");
    wl_surface_set_buffer_scale(surf, 1);
    xdg_toplevel_set_app_id(tl, "rmx-gpu-test");
    struct buf b = make_buf(W, H);
    xdg_surface_set_window_geometry(xs, 0, 0, W, H);
    wl_surface_commit(surf);
    while (!g_configured) wl_display_dispatch(dpy);

    /* ---- EGL / zink ---- */
    PFNEGLGETPLATFORMDISPLAYEXTPROC gpd = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay ed = gpd ? gpd(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL) : eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint maj, min;
    if (!eglInitialize(ed, &maj, &min)) { fprintf(stderr, "eglInitialize 0x%x\n", eglGetError()); return 1; }
    EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                    EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
    EGLConfig cfg; EGLint n = 0;
    if (!eglChooseConfig(ed, ca, &cfg, 1, &n) || !n) {
        EGLint ca2[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
        if (!eglChooseConfig(ed, ca2, &cfg, 1, &n) || !n) { fprintf(stderr, "no EGLConfig\n"); return 1; }
    }
    EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext ctx = eglCreateContext(ed, cfg, EGL_NO_CONTEXT, xa);
    if (!eglMakeCurrent(ed, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) { fprintf(stderr, "makeCurrent 0x%x\n", eglGetError()); return 1; }
    printf("GL_VENDOR   = %s\n", glGetString(GL_VENDOR));
    printf("GL_RENDERER = %s\n", glGetString(GL_RENDERER));
    printf("GL_VERSION  = %s\n", glGetString(GL_VERSION));
    fflush(stdout);

    glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenRenderbuffers(1, &rb); glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA4, W, H);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    glGenRenderbuffers(1, &depthrb); glBindRenderbuffer(GL_RENDERBUFFER, depthrb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, W, H);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depthrb);
    printf("FBO status = 0x%x (complete=0x%x)\n", glCheckFramebufferStatus(GL_FRAMEBUFFER), GL_FRAMEBUFFER_COMPLETE);
    glViewport(0, 0, W, H);

    prog = glCreateProgram();
    glAttachShader(prog, mk(GL_VERTEX_SHADER, VS));
    glAttachShader(prog, mk(GL_FRAGMENT_SHADER, FS));
    glBindAttribLocation(prog, 0, "p"); glBindAttribLocation(prog, 1, "n");
    glLinkProgram(prog); glUseProgram(prog);
    glGenBuffers(1, &vbo); glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof verts, verts, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 24, (void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 24, (void*)12);
    glGenBuffers(1, &ibo); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof idx, idx, GL_STATIC_DRAW);
    glEnable(GL_DEPTH_TEST);

    int stride = W * 4, fds = -1;
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    int ok = 0;
    for (int f = 0; f < frames; f++) {
        float rot[16], trans[16], persp[16], tmp[16], mvp[16];
        m_rotate_y(rot, f * 0.03f);
        m_translate(trans, 0.0f, 0.0f, -6.5f);
        m_perspective(persp, 45.0f, (float)W / (float)H, 0.5f, 60.0f);
        m_mul(tmp, persp, trans);
        m_mul(mvp, tmp, rot);
        glClearColor(0.06f, 0.07f, 0.10f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glUniformMatrix4fv(glGetUniformLocation(prog, "mvp"), 1, GL_FALSE, mvp);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
        glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, (void*)0);
        glFinish();
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, b.data);
        /* XRGB8888 wants BGRX byte order; RGBA read gives R,G,B,A -> swap R/B in place */
        unsigned char *p = b.data;
        for (int i = 0; i < W * H; i++) { unsigned char t = p[i*4]; p[i*4] = p[i*4+2]; p[i*4+2] = t; p[i*4+3] = 0; }
        wl_surface_attach(surf, b.b, 0, 0);
        wl_surface_damage_buffer(surf, 0, 0, W, H);
        wl_surface_commit(surf);
        wl_display_flush(dpy);
        if ((f % 30) == 0) wl_display_roundtrip(dpy);
        ok++;
    }
    wl_display_roundtrip(dpy);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double dt = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    printf("presented %d frames in %.3f s = %.2f FPS on %dx%d (wl_shm, zink GPU raster)\n", ok, dt, ok / dt, W, H);
    printf("GL_ERROR = 0x%x\n", glGetError());
    {
        unsigned char *p = b.data; long nonbg = 0; unsigned mx = 0, my = 0;
        for (int i = 0; i < W * H; i++) {
            unsigned lum = p[i*4] + p[i*4+1] + p[i*4+2];
            if (lum > 60) nonbg++;
            if (lum > mx) { mx = lum; my = i; }
        }
        printf("non-background pixels = %ld / %d (%.1f%%), max luminance sum = %u at (%d,%d)\n",
               nonbg, W * H, 100.0 * nonbg / (W * H), mx, my % W, my / W);
        fflush(stdout);
    }
    fflush(stdout);
    /* hold the last frame visible for the screenshot */
    sleep(argc > 2 ? atoi(argv[2]) : 0);
    return 0;
}
