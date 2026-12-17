/* rgos_gfx.c - RetroArch software video driver for the RGOS image: draws straight into /dev/fb0.
 *
 * The TrimUI Smart Pro panel is a portrait fbdev panel held in landscape (same rotation rule as
 * the launcher: yres > xres => rotate 90). The frame is scaled (nearest neighbour) to the full
 * panel height, keeping the aspect ratio. RGOS_ASPECT (float, set by the launcher per system)
 * overrides the aspect ratio, e.g. 1.3333 for the NES (8:7 pixels).
 *
 * RGOS_FB ("WxH:STRIDE:ROT", also set by the launcher) optionally describes a framebuffer layout
 * that differs from the kernel's reported geometry. The Smart Pro S target trusts fbdev by
 * default; an explicit board diagnostic can select a different layout. Without RGOS_FB, the
 * geometry fbdev reports is used.
 *
 * Hardware rendering (-DRGOS_HW_GLES, set by patch_retroarch.py): for cores that ask for an OpenGL ES context
 * (Flycast) the GPU vendor's libEGL.so / libGLESv2.so are dlopen()ed at run time (staged from the Knulli firmware by
 * tools/grab_gpu.sh, no link-time dependency, no Khronos headers). The core renders into an FBO that this driver
 * owns, inside an EGL pbuffer context. Every frame the finished image is read back with glReadPixels and goes through
 * the same scale/rotate/convert path as a software frame, so the panel code does not depend on how the vendor EGL
 * talks to the display. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>
#ifdef RGOS_HW_GLES
#include <dlfcn.h>
#include <stdio.h>
#endif

#include <retro_miscellaneous.h>

#include "../../config.h"
#include "../../driver.h"
#include "../../configuration.h"
#include "../../verbosity.h"
#include "../video_driver.h"

typedef struct
{
   int fd;
   unsigned char *fb;                    /* start of the visible page */
   unsigned char *bb;                    /* cached back buffer: frames are built here, then copied to fb */
   size_t fb_len;
   struct fb_var_screeninfo var;
   int w, h, bpp, stride;                /* physical */
   int ro, rl, go, gl, bo, bl;
   int rot;                              /* 0, 90, 180 or 270 */
   int lw, lh;                           /* logical (landscape) size */
   float aspect;
   uint32_t *conv;                       /* source frame converted to panel pixels */
   size_t conv_cap;
   int *xmap, *ymap;                     /* destination -> source index tables */
   int map_w, map_h, map_sw, map_sh;
   int rgb32;
   int quiet;                             /* launcher is playing the quit effect: leave the panel alone */
   long long next;                        /* frame pacing, ns */
#ifdef RGOS_HW_GLES
   struct retro_hw_render_callback *hwr;  /* non-NULL: the core renders with the GPU */
   void *egl_lib, *gles_lib;
   void *dpy, *cfg, *ctx, *surf;
   unsigned fbo, tex, rbo, fbo_w, fbo_h;
   unsigned char *rb;                     /* glReadPixels target, RGBA */
   size_t rb_cap;
   int hw_flip;                           /* core uses a bottom-left origin: image rows are bottom-up */
   int hw_rgba;                           /* this frame's source is the RGBA read-back */
#endif
} rgos_t;

static uint32_t rgos_pack(const rgos_t *g, int r, int gg, int b)
{
   uint32_t c = ((uint32_t)(r >> (8 - g->rl)) << g->ro)
              | ((uint32_t)(gg >> (8 - g->gl)) << g->go)
              | ((uint32_t)(b >> (8 - g->bl)) << g->bo);
   if (g->bpp == 32)                     /* alpha/padding bits on: alpha 0 would be transparent */
   {
      uint32_t m = (((1u << g->rl) - 1) << g->ro) | (((1u << g->gl) - 1) << g->go)
                 | (((1u << g->bl) - 1) << g->bo);
      c |= ~m;
   }
   return c;
}

static void rgos_put_px(const rgos_t *g, unsigned char *row, int x, uint32_t v)
{
   if (g->bpp == 16)
      ((uint16_t*)row)[x] = (uint16_t)v;
   else
      ((uint32_t*)row)[x] = v;
}

static void rgos_clear(rgos_t *g)
{
   uint32_t black = rgos_pack(g, 0, 0, 0);
   int y, x;
   for (y = 0; y < g->h; y++)
   {
      unsigned char *row = g->bb + (size_t)y * g->stride;
      for (x = 0; x < g->w; x++)
         rgos_put_px(g, row, x, black);
   }
   memcpy(g->fb, g->bb, (size_t)g->h * g->stride);
}


#ifdef RGOS_HW_GLES
/* ---- minimal EGL / GLES2 ABI (stable, so no headers are needed) ---- */
typedef void *EGLDisplay; typedef void *EGLConfig; typedef void *EGLContext; typedef void *EGLSurface;
typedef int32_t EGLint; typedef unsigned EGLBoolean; typedef unsigned GLenum_t;
#define X_EGL_SURFACE_TYPE 0x3033
#define X_EGL_PBUFFER_BIT 0x0001
#define X_EGL_RENDERABLE_TYPE 0x3040
#define X_EGL_ES2_BIT 0x0004
#define X_EGL_ES3_BIT 0x0040
#define X_EGL_RED 0x3024
#define X_EGL_GREEN 0x3023
#define X_EGL_BLUE 0x3022
#define X_EGL_ALPHA 0x3021
#define X_EGL_DEPTH 0x3025
#define X_EGL_STENCIL 0x3026
#define X_EGL_NONE 0x3038
#define X_EGL_WIDTH 0x3057
#define X_EGL_HEIGHT 0x3056
#define X_EGL_CTX_VER 0x3098
#define X_EGL_ES_API 0x30A0
#define X_GL_FRAMEBUFFER 0x8D40
#define X_GL_RENDERBUFFER 0x8D41
#define X_GL_COLOR_ATT0 0x8CE0
#define X_GL_DEPTH_ATT 0x8D00
#define X_GL_DEPTH_STENCIL_ATT 0x821A
#define X_GL_DEPTH16 0x81A5
#define X_GL_DEPTH24_STENCIL8 0x88F0
#define X_GL_TEXTURE_2D 0x0DE1
#define X_GL_RGBA 0x1908
#define X_GL_UBYTE 0x1401
#define X_GL_MIN 0x2801
#define X_GL_MAG 0x2800
#define X_GL_NEAREST 0x2600
#define X_GL_FB_COMPLETE 0x8CD5
#define X_GL_PACK_ALIGN 0x0D05

static struct
{
   EGLDisplay (*GetDisplay)(void*); EGLBoolean (*Initialize)(EGLDisplay, EGLint*, EGLint*);
   EGLBoolean (*BindAPI)(unsigned); EGLBoolean (*ChooseConfig)(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*);
   EGLContext (*CreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint*);
   EGLSurface (*CreatePbuffer)(EGLDisplay, EGLConfig, const EGLint*);
   EGLBoolean (*MakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
   EGLBoolean (*DestroyContext)(EGLDisplay, EGLContext); EGLBoolean (*DestroySurface)(EGLDisplay, EGLSurface);
   EGLBoolean (*Terminate)(EGLDisplay); void *(*GetProc)(const char*); EGLint (*GetError)(void);
   void (*GenFramebuffers)(int, unsigned*); void (*BindFramebuffer)(unsigned, unsigned);
   void (*GenTextures)(int, unsigned*); void (*BindTexture)(unsigned, unsigned);
   void (*TexImage2D)(unsigned, int, int, int, int, int, unsigned, unsigned, const void*);
   void (*TexParameteri)(unsigned, unsigned, int);
   void (*FramebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int);
   unsigned (*CheckFramebufferStatus)(unsigned);
   void (*GenRenderbuffers)(int, unsigned*); void (*BindRenderbuffer)(unsigned, unsigned);
   void (*RenderbufferStorage)(unsigned, unsigned, int, int);
   void (*FramebufferRenderbuffer)(unsigned, unsigned, unsigned, unsigned);
   void (*ReadPixels)(int, int, int, int, unsigned, unsigned, void*);
   void (*PixelStorei)(unsigned, int);
   void (*DeleteFramebuffers)(int, const unsigned*); void (*DeleteTextures)(int, const unsigned*);
   void (*DeleteRenderbuffers)(int, const unsigned*);
} X;

static void *rgos_try_open(const char *const *names, const char *dir)
{
   char path[256];
   void *h = NULL;
   int i;
   for (i = 0; names[i] && !h; i++)
   {
      if (dir && *dir)
      {
         snprintf(path, sizeof path, "%s/%s", dir, names[i]);
         h = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
      }
      if (!h)
         h = dlopen(names[i], RTLD_NOW | RTLD_GLOBAL);
   }
   return h;
}

static void *rgos_sym(rgos_t *g, const char *name)
{
   void *p = g->gles_lib ? dlsym(g->gles_lib, name) : NULL;
   if (!p && g->egl_lib)
      p = dlsym(g->egl_lib, name);
   if (!p && X.GetProc)
      p = X.GetProc(name);
   return p;
}

static void rgos_hw_free(rgos_t *g)
{
   if (g->dpy && X.MakeCurrent)
   {
      if (g->ctx && g->fbo)
      {
         X.MakeCurrent(g->dpy, g->surf, g->surf, g->ctx);
         if (g->fbo) X.DeleteFramebuffers(1, &g->fbo);
         if (g->tex) X.DeleteTextures(1, &g->tex);
         if (g->rbo) X.DeleteRenderbuffers(1, &g->rbo);
      }
      X.MakeCurrent(g->dpy, NULL, NULL, NULL);
      if (g->ctx)  X.DestroyContext(g->dpy, g->ctx);
      if (g->surf) X.DestroySurface(g->dpy, g->surf);
      X.Terminate(g->dpy);
   }
   /* the vendor libraries stay loaded: unloading a PowerVR/Mali user-space driver is not safe */
   free(g->rb);
   g->rb = NULL; g->ctx = g->surf = g->dpy = NULL; g->fbo = g->tex = g->rbo = 0; g->hwr = NULL;
}

static uintptr_t rgos_hw_get_fbo(void *data)
{
   rgos_t *g = (rgos_t*)data;
   return g ? (uintptr_t)g->fbo : 0;
}

static retro_proc_address_t rgos_hw_get_proc(void *data, const char *sym)
{
   rgos_t *g = (rgos_t*)data;
   return g ? (retro_proc_address_t)rgos_sym(g, sym) : NULL;
}

/* Bring up EGL + GLES and the FBO the core renders into. Returns 1 on success. */
static int rgos_hw_init(rgos_t *g, const video_info_t *video, struct retro_hw_render_callback *hwr)
{
   static const char *const egl_names[]  = { "libEGL.so.1", "libEGL.so", NULL };
   static const char *const gles_names[] = { "libGLESv2.so.2", "libGLESv2.so", NULL };
   const char *dir = getenv("RGOS_GPU_LIBDIR");
   EGLint maj = 0, min = 0, n = 0;
   EGLint cfg_attr[] = { X_EGL_SURFACE_TYPE, X_EGL_PBUFFER_BIT, X_EGL_RENDERABLE_TYPE, X_EGL_ES3_BIT,
      X_EGL_RED, 8, X_EGL_GREEN, 8, X_EGL_BLUE, 8, X_EGL_ALPHA, 8, X_EGL_NONE };
   EGLint pb_attr[] = { X_EGL_WIDTH, 1, X_EGL_HEIGHT, 1, X_EGL_NONE };
   int want3 = hwr->context_type != RETRO_HW_CONTEXT_OPENGLES2, ver = 2, attempt;
   unsigned scale = video && video->input_scale ? video->input_scale : 2;
   unsigned long long ms;

   memset(&X, 0, sizeof X);
   g->egl_lib  = rgos_try_open(egl_names, dir);
   g->gles_lib = rgos_try_open(gles_names, dir);
   if (!g->egl_lib || !g->gles_lib)
   {
      RARCH_ERR("[RG OS] GPU libraries missing (%s%s): stage them with tools/grab_gpu.sh. dlerror: %s\n",
            g->egl_lib ? "" : "libEGL ", g->gles_lib ? "" : "libGLESv2", dlerror());
      return 0;
   }
#define LOADX(f, n) do { *(void**)&X.f = rgos_sym(g, n); if (!X.f) { RARCH_ERR("[RG OS] GPU library lacks %s\n", n); return 0; } } while (0)
   *(void**)&X.GetProc = dlsym(g->egl_lib, "eglGetProcAddress");
   LOADX(GetDisplay, "eglGetDisplay");           LOADX(Initialize, "eglInitialize");
   LOADX(BindAPI, "eglBindAPI");                 LOADX(ChooseConfig, "eglChooseConfig");
   LOADX(CreateContext, "eglCreateContext");     LOADX(CreatePbuffer, "eglCreatePbufferSurface");
   LOADX(MakeCurrent, "eglMakeCurrent");         LOADX(DestroyContext, "eglDestroyContext");
   LOADX(DestroySurface, "eglDestroySurface");   LOADX(Terminate, "eglTerminate");
   LOADX(GetError, "eglGetError");
   LOADX(GenFramebuffers, "glGenFramebuffers");  LOADX(BindFramebuffer, "glBindFramebuffer");
   LOADX(GenTextures, "glGenTextures");          LOADX(BindTexture, "glBindTexture");
   LOADX(TexImage2D, "glTexImage2D");            LOADX(TexParameteri, "glTexParameteri");
   LOADX(FramebufferTexture2D, "glFramebufferTexture2D");
   LOADX(CheckFramebufferStatus, "glCheckFramebufferStatus");
   LOADX(GenRenderbuffers, "glGenRenderbuffers"); LOADX(BindRenderbuffer, "glBindRenderbuffer");
   LOADX(RenderbufferStorage, "glRenderbufferStorage");
   LOADX(FramebufferRenderbuffer, "glFramebufferRenderbuffer");
   LOADX(ReadPixels, "glReadPixels");            LOADX(PixelStorei, "glPixelStorei");
   LOADX(DeleteFramebuffers, "glDeleteFramebuffers"); LOADX(DeleteTextures, "glDeleteTextures");
   LOADX(DeleteRenderbuffers, "glDeleteRenderbuffers");
#undef LOADX

   g->dpy = X.GetDisplay(NULL);                  /* EGL_DEFAULT_DISPLAY */
   if (!g->dpy || !X.Initialize(g->dpy, &maj, &min))
   {
      RARCH_ERR("[RG OS] eglInitialize failed (egl error 0x%x): is the GPU kernel module loaded (/dev/pvrsrvkm)?\n",
            (unsigned)X.GetError());
      g->dpy = NULL;
      return 0;
   }
   RARCH_LOG("[RG OS] EGL %d.%d initialised\n", (int)maj, (int)min);
   X.BindAPI(X_EGL_ES_API);

   /* Try ES3 first when the core allows it, then ES2; if no pbuffer config has a depth/stencil buffer the core's
    * own FBO attachment is used (see below), so none is requested here. */
   for (attempt = 0; attempt < 2 && !g->ctx; attempt++)
   {
      ver = (want3 && attempt == 0) ? 3 : 2;
      cfg_attr[3] = ver == 3 ? X_EGL_ES3_BIT : X_EGL_ES2_BIT;
      n = 0;
      if (!X.ChooseConfig(g->dpy, cfg_attr, &g->cfg, 1, &n) || n < 1)
      {
         RARCH_WARN("[RG OS] no pbuffer config for GLES %d\n", ver);
         continue;
      }
      {
         EGLint ca[] = { X_EGL_CTX_VER, ver, X_EGL_NONE };
         g->ctx = X.CreateContext(g->dpy, g->cfg, NULL, ca);
      }
      if (!g->ctx)
         RARCH_WARN("[RG OS] eglCreateContext GLES %d failed (0x%x)\n", ver, (unsigned)X.GetError());
   }
   if (!g->ctx)
      return 0;
   g->surf = X.CreatePbuffer(g->dpy, g->cfg, pb_attr);
   if (!g->surf || !X.MakeCurrent(g->dpy, g->surf, g->surf, g->ctx))
   {
      RARCH_ERR("[RG OS] cannot make the GLES context current (0x%x)\n", (unsigned)X.GetError());
      return 0;
   }

   /* The FBO is the maximum size the core announced: RARCH_SCALE_BASE (256) * input_scale on both axes. */
   g->fbo_w = g->fbo_h = scale * 256u;
   if (g->fbo_w < 640) g->fbo_w = g->fbo_h = 640;
   X.GenTextures(1, &g->tex);
   X.BindTexture(X_GL_TEXTURE_2D, g->tex);
   X.TexParameteri(X_GL_TEXTURE_2D, X_GL_MIN, X_GL_NEAREST);
   X.TexParameteri(X_GL_TEXTURE_2D, X_GL_MAG, X_GL_NEAREST);
   X.TexImage2D(X_GL_TEXTURE_2D, 0, X_GL_RGBA, (int)g->fbo_w, (int)g->fbo_h, 0, X_GL_RGBA, X_GL_UBYTE, NULL);
   X.GenFramebuffers(1, &g->fbo);
   X.BindFramebuffer(X_GL_FRAMEBUFFER, g->fbo);
   X.FramebufferTexture2D(X_GL_FRAMEBUFFER, X_GL_COLOR_ATT0, X_GL_TEXTURE_2D, g->tex, 0);
   if (hwr->depth || hwr->stencil)
   {
      X.GenRenderbuffers(1, &g->rbo);
      X.BindRenderbuffer(X_GL_RENDERBUFFER, g->rbo);
      X.RenderbufferStorage(X_GL_RENDERBUFFER, hwr->stencil ? X_GL_DEPTH24_STENCIL8 : X_GL_DEPTH16,
            (int)g->fbo_w, (int)g->fbo_h);
      X.FramebufferRenderbuffer(X_GL_FRAMEBUFFER, hwr->stencil ? X_GL_DEPTH_STENCIL_ATT : X_GL_DEPTH_ATT,
            X_GL_RENDERBUFFER, g->rbo);
   }
   if (X.CheckFramebufferStatus(X_GL_FRAMEBUFFER) != X_GL_FB_COMPLETE)
   {
      RARCH_ERR("[RG OS] the %ux%u render target is not complete\n", g->fbo_w, g->fbo_h);
      return 0;
   }
   ms = (unsigned long long)g->fbo_w * g->fbo_h * 4;
   g->rb = (unsigned char*)malloc((size_t)ms);
   if (!g->rb)
      return 0;
   g->rb_cap  = (size_t)ms;
   g->hwr     = hwr;
   g->hw_flip = hwr->bottom_left_origin ? 1 : 0;
   RARCH_LOG("[RG OS] hardware rendering: GLES %d, %ux%u target, %s origin\n", ver, g->fbo_w, g->fbo_h,
         g->hw_flip ? "bottom-left" : "top-left");
   if (hwr->context_reset)
      hwr->context_reset();          /* the GL drivers do this themselves; the core now creates its GL objects */
   return 1;
}
#define RGOS_POKE_FB  rgos_hw_get_fbo
#define RGOS_POKE_GPA rgos_hw_get_proc
#else
#define RGOS_POKE_FB  NULL
#define RGOS_POKE_GPA NULL
#endif /* RGOS_HW_GLES */

static void *rgos_init(const video_info_t *video)
{
   struct fb_fix_screeninfo fix;
   const char *env;
   rgos_t *g = (rgos_t*)calloc(1, sizeof(*g));
   if (!g)
      return NULL;
   g->rgb32 = video ? (int)video->rgb32 : 0;

   g->fd = open("/dev/fb0", O_RDWR);
   if (g->fd < 0)
      g->fd = open("/dev/graphics/fb0", O_RDWR);
   if (g->fd < 0 || ioctl(g->fd, FBIOGET_VSCREENINFO, &g->var)
         || ioctl(g->fd, FBIOGET_FSCREENINFO, &fix))
   {
      RARCH_ERR("[RG OS] cannot open /dev/fb0\n");
      goto fail;
   }
   g->fb_len = (size_t)fix.line_length * g->var.yres_virtual;
   {
      void *m = mmap(0, g->fb_len, PROT_READ | PROT_WRITE, MAP_SHARED, g->fd, 0);
      if (m == MAP_FAILED)
         goto fail;
      g->fb = (unsigned char*)m + (size_t)g->var.yoffset * fix.line_length;
   }
   g->w      = (int)g->var.xres;
   g->h      = (int)g->var.yres;
   g->bpp    = (int)g->var.bits_per_pixel;
   g->stride = (int)fix.line_length;
   g->ro = g->var.red.offset;   g->rl = g->var.red.length;
   g->go = g->var.green.offset; g->gl = g->var.green.length;
   g->bo = g->var.blue.offset;  g->bl = g->var.blue.length;
   if (!g->rl || !g->gl || !g->bl)
   {
      if (g->bpp == 16) { g->ro = 11; g->rl = 5; g->go = 5; g->gl = 6; g->bo = 0; g->bl = 5; }
      else              { g->ro = 16; g->rl = 8; g->go = 8; g->gl = 8; g->bo = 0; g->bl = 8; }
   }
   if (g->bpp != 16 && g->bpp != 32)
   {
      RARCH_ERR("[RG OS] unsupported framebuffer depth %d\n", g->bpp);
      goto fail;
   }
   g->rot = g->h > g->w ? 90 : 0;
   env    = getenv("RGOS_FB");
   if (env)
   {
      int ew, eh, es, er;
      size_t used = (size_t)g->var.yoffset * fix.line_length;
      if (sscanf(env, "%dx%d:%d:%d", &ew, &eh, &es, &er) == 4
            && ew > 0 && eh > 0 && es >= ew * (g->bpp / 8)
            && (er == 0 || er == 90 || er == 180 || er == 270)
            && used + (size_t)es * (size_t)eh <= g->fb_len)
      {
         g->w = ew; g->h = eh; g->stride = es; g->rot = er;
      }
      else
         RARCH_ERR("[RG OS] ignoring RGOS_FB=%s (does not fit the framebuffer)\n", env);
   }
   g->bb = (unsigned char*)calloc(1, (size_t)g->h * g->stride);
   if (!g->bb)
      goto fail;
   g->lw  = (g->rot == 90 || g->rot == 270) ? g->h : g->w;
   g->lh  = (g->rot == 90 || g->rot == 270) ? g->w : g->h;
   env = getenv("RGOS_ASPECT");
   g->aspect = env ? (float)atof(env) : 0.0f;
   rgos_clear(g);
#ifdef RGOS_HW_GLES
   if (video_driver_is_hw_context())
   {
      struct retro_hw_render_callback *hwr = video_driver_get_hw_context();
      if (!hwr || !rgos_hw_init(g, video, hwr))
      {
         rgos_hw_free(g);
         goto fail;
      }
   }
#endif
   return g;

fail:
   if (g->fd >= 0)
      close(g->fd);
   free(g);
   return NULL;
}

static bool rgos_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   rgos_t *g       = (rgos_t*)data;
   unsigned sw     = VIDEO_SCALE_W(dims);
   unsigned sh     = VIDEO_SCALE_H(dims);
   int dw, dh, dx0, dy0, x, y;
   (void)frame_count; (void)msg; (void)video_info;

   if (!g || !frame || !sw || !sh)
      return true;
#ifdef RGOS_HW_GLES
   g->hw_rgba = 0;
   if (frame == RETRO_HW_FRAME_BUFFER_VALID)
   {
      if (!g->hwr || sw > g->fbo_w || sh > g->fbo_h)
         return true;
      if (!g->quiet)
      {
         X.BindFramebuffer(X_GL_FRAMEBUFFER, g->fbo);
         X.PixelStorei(X_GL_PACK_ALIGN, 4);
         X.ReadPixels(0, 0, (int)sw, (int)sh, X_GL_RGBA, X_GL_UBYTE, g->rb);   /* blocks until the GPU is done */
      }
      frame      = g->rb;
      pitch      = sw * 4;
      g->hw_rgba = 1;
   }
   else if (g->hwr)
      return true;                       /* a hardware core never hands over a software frame */
#endif

   /* The launcher creates this file the moment the quit combo is pressed and plays its effect over the last frame
    * while RetroArch is still shutting down. Keep pacing, but stop drawing over the effect. */
   if (!g->quiet && access("/tmp/rgos-quitfx", F_OK) == 0)
      g->quiet = 1;
   if (g->quiet)
      goto pace;

   /* source -> panel pixel format. 32-bit sources are XRGB8888, 16-bit are RGB565 */
   if ((size_t)sw * sh > g->conv_cap)
   {
      uint32_t *t = (uint32_t*)realloc(g->conv, (size_t)sw * sh * sizeof(uint32_t));
      if (!t)
         return true;
      g->conv     = t;
      g->conv_cap = (size_t)sw * sh;
   }
#ifdef RGOS_HW_GLES
   if (g->hw_rgba)
   {
      for (y = 0; y < (int)sh; y++)
      {
         const uint32_t *s = (const uint32_t*)((const unsigned char*)frame
               + (size_t)(g->hw_flip ? (int)sh - 1 - y : y) * pitch);
         for (x = 0; x < (int)sw; x++)      /* bytes are R, G, B, A */
            g->conv[(size_t)y * sw + x] = rgos_pack(g, s[x] & 255, (s[x] >> 8) & 255, (s[x] >> 16) & 255);
      }
   }
   else
#endif
   if (g->rgb32)
   {
      for (y = 0; y < (int)sh; y++)
      {
         const uint32_t *s = (const uint32_t*)((const unsigned char*)frame + (size_t)y * pitch);
         for (x = 0; x < (int)sw; x++)
            g->conv[(size_t)y * sw + x] = rgos_pack(g, (s[x] >> 16) & 255, (s[x] >> 8) & 255, s[x] & 255);
      }
   }
   else
   {
      for (y = 0; y < (int)sh; y++)
      {
         const uint16_t *s = (const uint16_t*)((const unsigned char*)frame + (size_t)y * pitch);
         for (x = 0; x < (int)sw; x++)
         {
            unsigned p = s[x];
            int r = (int)((p >> 11) & 31), gg = (int)((p >> 5) & 63), b = (int)(p & 31);
            g->conv[(size_t)y * sw + x] = rgos_pack(g, (r << 3) | (r >> 2), (gg << 2) | (gg >> 4), (b << 3) | (b >> 2));
         }
      }
   }

   {
      float asp = g->aspect > 0.1f ? g->aspect : (float)sw / (float)sh;
      dh = g->lh;
      dw = (int)((float)dh * asp + 0.5f);
      if (dw > g->lw)
      {
         dw = g->lw;
         dh = (int)((float)dw / asp + 0.5f);
      }
      dx0 = (g->lw - dw) / 2;
      dy0 = (g->lh - dh) / 2;
   }

   if (g->map_w != dw || g->map_h != dh || g->map_sw != (int)sw || g->map_sh != (int)sh)
   {
      free(g->xmap); free(g->ymap);
      g->xmap = (int*)malloc(sizeof(int) * (size_t)dw);
      g->ymap = (int*)malloc(sizeof(int) * (size_t)dh);
      if (!g->xmap || !g->ymap)
         return true;
      for (x = 0; x < dw; x++) g->xmap[x] = (int)((long)x * sw / dw);
      for (y = 0; y < dh; y++) g->ymap[y] = (int)((long)y * sh / dh) * (int)sw;
      g->map_w = dw; g->map_h = dh; g->map_sw = (int)sw; g->map_sh = (int)sh;
      rgos_clear(g);                     /* borders */
   }

   {
      /* Build rows in the cached back buffer (identical neighbouring rows are plain memcpy),
       * then push each finished row to the uncached panel memory with one sequential memcpy. */
      const int bp = g->bpp / 8;
      if (g->rot == 90 || g->rot == 270)
      {
         /* 90:  logical (x, y) -> physical (w - 1 - y, x)
          * 270: logical (x, y) -> physical (y, h - 1 - x)
          * either way one physical row per logical column */
         const int r270 = (g->rot == 270);
         int prev_sx = -1;
         unsigned char *prev = NULL;
         for (x = 0; x < dw; x++)
         {
            size_t off = r270
               ? (size_t)(g->h - 1 - (dx0 + x)) * g->stride + (size_t)dy0 * bp
               : (size_t)(dx0 + x) * g->stride + (size_t)(g->w - dy0 - dh) * bp;
            unsigned char *d = g->bb + off;
            int sx = g->xmap[x];
            if (sx == prev_sx)
               memcpy(d, prev, (size_t)dh * bp);
            else
            {
               if (bp == 4)
               {
                  uint32_t *o = (uint32_t*)d;
                  for (y = 0; y < dh; y++)
                     o[r270 ? y : dh - 1 - y] = g->conv[g->ymap[y] + sx];
               }
               else
               {
                  uint16_t *o = (uint16_t*)d;
                  for (y = 0; y < dh; y++)
                     o[r270 ? y : dh - 1 - y] = (uint16_t)g->conv[g->ymap[y] + sx];
               }
               prev = d;
               prev_sx = sx;
            }
            memcpy(g->fb + off, d, (size_t)dh * bp);
         }
      }
      else
      {
         /* 0:   logical (x, y) -> physical (x, y)
          * 180: logical (x, y) -> physical (w - 1 - x, h - 1 - y) */
         const int r180 = (g->rot == 180);
         int prev_sy = -1;
         unsigned char *prev = NULL;
         for (y = 0; y < dh; y++)
         {
            size_t off = r180
               ? (size_t)(g->h - 1 - (dy0 + y)) * g->stride + (size_t)(g->w - dx0 - dw) * bp
               : (size_t)(dy0 + y) * g->stride + (size_t)dx0 * bp;
            unsigned char *d = g->bb + off;
            int sy = g->ymap[y];
            if (sy == prev_sy)
               memcpy(d, prev, (size_t)dw * bp);
            else
            {
               const uint32_t *src = g->conv + sy;
               if (bp == 4)
               {
                  uint32_t *o = (uint32_t*)d;
                  for (x = 0; x < dw; x++)
                     o[r180 ? dw - 1 - x : x] = src[g->xmap[x]];
               }
               else
               {
                  uint16_t *o = (uint16_t*)d;
                  for (x = 0; x < dw; x++)
                     o[r180 ? dw - 1 - x : x] = (uint16_t)src[g->xmap[x]];
               }
               prev = d;
               prev_sy = sy;
            }
            memcpy(g->fb + off, d, (size_t)dw * bp);
         }
      }
   }
   ioctl(g->fd, FBIOPAN_DISPLAY, &g->var);
pace:
   {                                     /* safety pacing at ~60 Hz in case audio does not block */
      struct timespec ts;
      long long t;
      clock_gettime(CLOCK_MONOTONIC, &ts);
      t = ts.tv_sec * 1000000000LL + ts.tv_nsec;
      if (!g->next || t - g->next > 100000000LL)
         g->next = t;
      g->next += 16639000LL;
      if (g->next > t)
      {
         ts.tv_sec  = (time_t)(g->next / 1000000000LL);
         ts.tv_nsec = (long)(g->next % 1000000000LL);
         clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
      }
   }
   return true;
}

static void rgos_set_nonblock_state(void *a, bool b, bool c, unsigned d) { }
static bool rgos_alive(void *data) { return true; }
static bool rgos_focus(void *data) { return true; }
static bool rgos_suppress_screensaver(void *data, bool enable) { return false; }
static bool rgos_has_windowed(void *data) { return false; }

static void rgos_free(void *data)
{
   rgos_t *g = (rgos_t*)data;
   if (!g)
      return;
   /* The last frame is deliberately left on the panel: when a game quits, the launcher grabs it and plays the
    * static / CRT switch-off effect over it, so clearing here would leave it nothing to play on. */
#ifdef RGOS_HW_GLES
   rgos_hw_free(g);
#endif
   close(g->fd);
   free(g->bb); free(g->conv); free(g->xmap); free(g->ymap);
   free(g);
}

static bool rgos_set_shader(void *data, enum rarch_shader_type type, const char *path) { return false; }
static void rgos_set_rotation(void *data, unsigned rotation) { }
static void rgos_set_viewport(void *data, unsigned dims, bool force_full, bool allow_rotate) { }

static const video_poke_interface_t rgos_poke_interface = {
   NULL, /* get_flags */
   NULL, /* load_texture */
   NULL, /* unload_texture */
   NULL, /* set_video_mode */
   NULL, /* get_refresh_rate */
   NULL, /* set_filtering */
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   RGOS_POKE_FB,  /* get_current_framebuffer */
   RGOS_POKE_GPA, /* get_proc_address */
   NULL, /* set_aspect_ratio */
   NULL, /* apply_state_changes */
   NULL, /* set_texture_frame */
   NULL, /* set_texture_enable */
   NULL, /* set_osd_msg */
   NULL, /* show_mouse */
   NULL, /* grab_mouse_toggle */
   NULL, /* get_current_shader */
   NULL, /* get_current_software_framebuffer */
   NULL, /* get_hw_render_interface */
   NULL, /* set_hdr_menu_nits */
   NULL, /* set_hdr_paper_white_nits */
   NULL, /* set_hdr_expand_gamut */
   NULL, /* set_hdr_scanlines */
   NULL  /* set_hdr_subpixel_layout */
};

static void rgos_get_poke_interface(void *data, const video_poke_interface_t **iface)
{
   (void)data;
   *iface = &rgos_poke_interface;
}

video_driver_t video_rgos = {
   rgos_init,
   rgos_frame,
   rgos_set_nonblock_state,
   rgos_alive,
   rgos_focus,
   rgos_suppress_screensaver,
   rgos_has_windowed,
   rgos_set_shader,
   rgos_free,
   "rgos",
   rgos_set_viewport,
   rgos_set_rotation,
   NULL, /* viewport_info */
   NULL, /* read_viewport */
#ifdef HAVE_OVERLAY
   NULL, /* get_overlay_interface */
#endif
   rgos_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   NULL, /* shader_load_begin */
   NULL, /* shader_load_step */
#ifdef HAVE_GFX_WIDGETS
   NULL  /* gfx_widgets_enabled */
#endif
};
