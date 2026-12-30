/* gpu2d platform/window/input, design-coordinate, and offscreen-target state. Raw SDL3/WebGPU calls stay C; app/window policy can migrate later.
 *
 * Split from rae_runtime.c by runtime migration task #288.
 * This module is included by rae_runtime.c into one translation unit.
 * No behavior or ABI changes are intended here.
 */

/* gpu2d SDL3/WebGPU renderer implementation. Raw GPU calls stay C; render/resource policy is a future Rae migration candidate.
 *
 * Split from rae_runtime.c by runtime migration task #288.
 * This module is included by rae_runtime.c into one translation unit.
 * No behavior or ABI changes are intended here.
 */

/* ============================================================
 * GPU 2D renderer surface — lib/gpu2d.rae (#109,
 * docs/webgpu-2d-ui-renderer.md). Wraps the SDL3 window's
 * CAMetalLayer as a wgpu surface and presents frames on the GPU
 * (no CPU framebuffer round-trip, unlike sdl3.updatePixels).
 * Needs both SDL3 (window) and wgpu-native (surface); main.c links
 * both when lib/gpu2d.rae is imported. Window globals (g_sdl_win,
 * g_sdl_w/h) are shared with the SDL3 block so sdl3 input works.
 * Tier 0 slice: window + clear-color present.
 * ============================================================ */
/* The surface comes from a Metal layer on Apple, from the window's
 * ANativeWindow on Android (Vulkan, tools/android), from the window's HWND on
 * Windows and from the page's canvas in the browser */
#if !defined(__EMSCRIPTEN__) && !defined(__ANDROID__) && !defined(_WIN32)
#define RAE_G2D_METAL 1
#endif
#ifdef RAE_G2D_METAL
static SDL_MetalView g_g2d_metal_view = NULL;
#endif
static WGPUSurface   g_g2d_surface = NULL;
static WGPUTextureFormat g_g2d_fmt = WGPUTextureFormat_BGRA8Unorm;
#ifdef __ANDROID__
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>
/* Android destroys the window's ANativeWindow when the app goes to the
 * background and makes a new one when it comes back. The surface's window
 * is held here with its own reference, so the pointer stays valid, and a
 * configure first asks it whether Android still shows it: Java's thread can
 * destroy it in the middle of a frame, before the background event reaches
 * the poll loop, and a configure on a destroyed window aborts in wgpu. A dead
 * window's surface is released; the foreground event makes a new one. In
 * between there is no surface: Rae's frame finds a null handle and acquires
 * nothing. */
static ANativeWindow* g_g2d_android_window = NULL;

static void rae_g2d_android_release_surface(void) {
    if (g_g2d_surface) fprintf(stderr, "[gpu2d] the window is gone (background): surface released\n");
    if (g_g2d_surface) { wgpuSurfaceRelease(g_g2d_surface); g_g2d_surface = NULL; }
    if (g_g2d_android_window) { ANativeWindow_release(g_g2d_android_window); g_g2d_android_window = NULL; }
}

/* False (and the surface released) once Android abandoned the window */
static int rae_g2d_android_window_alive(void) {
    if (!g_g2d_android_window) return 0;
    if (ANativeWindow_getWidth(g_g2d_android_window) > 0) return 1;
    rae_g2d_android_release_surface();
    return 0;
}

/* The surface for the window's current ANativeWindow (at start and when the
 * app comes back to the foreground) */
/* The window Android shows now, with a reference of its own (ANativeWindow_fromSurface), or NULL
 * when there is none. Asked from Java (SDLActivity.getNativeSurface) and not read from SDL's
 * window property: SDL releases its window when Android destroys the surface but leaves the
 * property pointing at it until the next one is created, and a surface made in between (the app
 * runs on in the background) took a reference on a freed window. */
static ANativeWindow* rae_g2d_android_current_window(void) {
    JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
    jobject activity = (jobject)SDL_GetAndroidActivity();
    if (!env || !activity) return NULL;
    ANativeWindow* window = NULL;
    jclass activityClass = (*env)->GetObjectClass(env, activity);
    jmethodID getSurface = (*env)->GetStaticMethodID(env, activityClass, "getNativeSurface", "()Landroid/view/Surface;");
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); getSurface = NULL; }
    if (getSurface) {
        jobject surface = (*env)->CallStaticObjectMethod(env, activityClass, getSurface);
        if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); surface = NULL; }
        if (surface) {
            window = ANativeWindow_fromSurface(env, surface);
            (*env)->DeleteLocalRef(env, surface);
        }
    }
    (*env)->DeleteLocalRef(env, activityClass);
    (*env)->DeleteLocalRef(env, activity);
    return window;
}

static WGPUSurface rae_g2d_android_create_surface(void) {
    ANativeWindow* nativeWindow = rae_g2d_android_current_window();
    if (!nativeWindow) return NULL;
    if (ANativeWindow_getWidth(nativeWindow) <= 0) { ANativeWindow_release(nativeWindow); return NULL; }
    WGPUSurfaceSourceAndroidNativeWindow source; memset(&source, 0, sizeof(source));
    source.chain.sType = WGPUSType_SurfaceSourceAndroidNativeWindow;
    source.window = nativeWindow;
    WGPUSurfaceDescriptor descriptor; memset(&descriptor, 0, sizeof(descriptor));
    descriptor.nextInChain = &source.chain;
    WGPUSurface surface = wgpuInstanceCreateSurface(g_wgpu_inst, &descriptor);
    /* the reference fromSurface took is the one held while the surface lives */
    if (surface) g_g2d_android_window = nativeWindow;
    else ANativeWindow_release(nativeWindow);
    return surface;
}
#endif

/* Coordinate system (#112): draw coords are in DESIGN units; the renderer
 * maps them to physical pixels via a per-frame scale + offset. Default
 * (design w/h <= 0) is identity — 1 unit = 1 physical px. setDesignResolution
 * opts into a fixed virtual canvas fitted into the window (DPI-independent). */
static double g_g2d_design_w = 0.0, g_g2d_design_h = 0.0;
static int    g_g2d_fit_mode = 0;   /* 0=fit/contain, 1=fill/cover, 2=stretch */

/* Multitouch (#526): active fingers tracked from SDL_EVENT_FINGER_*, so a UI can
 * drive a virtual joystick with one thumb and rotate the camera with another.
 * Positions are window-normalized (0..1); exposed to Rae in design units. */
#define RAE_G2D_MAX_TOUCH 10
static struct { SDL_FingerID id; float nx, ny; unsigned char pressed; } g_g2d_touch[RAE_G2D_MAX_TOUCH];
static int g_g2d_touch_n = 0;
/* Per-frame mouse-wheel accumulator (reset + summed in pollClose, read by
 * gpu2d.wheelMove). Mirrors raylib's GetMouseWheelMove per-frame semantics. */
static float  g_g2d_wheel = 0.0f;
/* This frame's horizontal scroll (a trackpad's two fingers sideways, a tilted wheel) and pinch:
 * the product of the pinch's scale changes, 1 when there was none (lib/ui charts zoom by it) */
static float  g_g2d_wheel_x = 0.0f;
static float  g_g2d_pinch = 1.0f;
/* This frame's mouse motion as SDL measured it (its xrel / yrel, summed), which keeps coming
 * while the pointer is held (relative mode: hidden, kept in place); whether it is held, and
 * where it was when it was taken (it is put back there when let go) */
static float  g_g2d_motion_x = 0.0f;
static float  g_g2d_motion_y = 0.0f;
static int    g_g2d_pointer_held = 0;
static float  g_g2d_held_x = 0.0f;
static float  g_g2d_held_y = 0.0f;
/* What kind of scrolling came this frame (gpu2d.wheelKind): 0 none, 1 whole
 * steps only (a wheel's notches), 2 some in fractions (a precise surface: a
 * trackpad, or a mouse whose top is a touch surface; macOS gives their
 * precise deltas, which SDL scales down to fractions of a step). */
static int    g_g2d_wheel_kind = 0;
/* #976: UTF-8 text typed since the last poll (SDL_EVENT_TEXT_INPUT), drained
 * once per frame by rae_ext_Gpu2d_textInput. Backspace/enter arrive as key
 * edges (Sdl3.isKeyPressed) — this carries only the characters. */
static char   g_g2d_text_input[256];
static size_t g_g2d_text_input_len = 0;
/* Set when the OS reports a window resize; consumed (cleared) once by
 * gpu2d.windowResized() so the app rebuilds its layout for the new size. */
static int    g_g2d_win_resized = 0;
/* The kind of the last pointer event (lib/ui/InputKind.rae: 0 mouse or
 * trackpad, 1 touch, 2 pen). SDL turns a touch or a pen into mouse events
 * too, marked with SDL_TOUCH_MOUSEID / SDL_PEN_MOUSEID, so the mouse
 * events say which device produced them. */
static int    g_g2d_pointer_kind = 0;
/* A simulated finger's pointer (rae_ext_Gpu2d_simulateFingerPointer): once a
 * test has made one, the pointer stands where it put it (0..1 of the window). */
static int    g_g2d_sim_pointer = 0;
static float  g_g2d_sim_pointer_nx = 0.0f;
static float  g_g2d_sim_pointer_ny = 0.0f;

/* Live resize. macOS runs a window drag-resize in its own event loop, inside
 * whichever SDL call was pumping events when the drag began, so the app's
 * loop does not turn until the drag ends and the layout would only catch up
 * then. SDL sends live-resize SDL_EVENT_WINDOW_EXPOSED events (data1 = 1) to
 * event watchers meanwhile, and a watcher may draw. This one resizes the
 * surface and, when the app's loop is parked at a frame boundary (waiting in
 * waitEvents, or pumping in pollClose) and is a mainLoop (rae_set_live_frame),
 * runs one frame of it. A frame run from here pumps no events: its
 * waitEvents and pollClose return at once. */
static void rae_g2d_configure(int pw, int ph);
/* The render scale cap (rae_ext_Gpu2d_setRenderScaleCap, docs/gpu2d-quality.md): the window is
 * drawn at most this many pixels a point and shown scaled up by the compositor (0: the display's
 * own ratio). Platform reason: the drawable's size is the surface configuration, which is C. */
static float g_g2d_render_scale_cap = 0.0f;
/* The window's pixels, `*pw` x `*ph`, as the surface draws them under the cap. On Android the
 * window's units are pixels and its ratio is the display density: the surface is the pixels times
 * cap / density there (and rae_g2d_configure sets the native window's buffers to that size). */
static void rae_g2d_cap_pixels(int* pw, int* ph) {
    if (g_g2d_render_scale_cap <= 0.0f || !g_sdl_win) return;
#ifdef __ANDROID__
    float density = SDL_GetWindowDisplayScale(g_sdl_win);
    if (density <= g_g2d_render_scale_cap) return;
    float share = g_g2d_render_scale_cap / density;
    *pw = (int)((float)*pw * share + 0.5f);
    *ph = (int)((float)*ph * share + 0.5f);
#else
    int lw = 0, lh = 0;
    SDL_GetWindowSize(g_sdl_win, &lw, &lh);
    if (lw <= 0 || lh <= 0 || (float)*pw <= (float)lw * g_g2d_render_scale_cap) return;
    *pw = (int)((float)lw * g_g2d_render_scale_cap + 0.5f);
    *ph = (int)((float)lh * g_g2d_render_scale_cap + 0.5f);
#endif
}
/* macOS: the surface's own CAMetalLayer inside SDL's view layer
 * (rae_presentation_layer), NULL when it presents into SDL's layer */
static void* g_g2d_presentation_layer = NULL;

/* The layer the window's frames are shown in, for a native layer over them (lib/Camera's
 * preview, runtime_camera_apple.h): the presentation layer on macOS, else the Metal view's
 * layer; NULL before the window */
void* rae_gpu2d_host_layer(void) {
#ifdef RAE_G2D_METAL
    if (g_g2d_presentation_layer) return g_g2d_presentation_layer;
    if (g_g2d_metal_view) return SDL_Metal_GetLayer(g_g2d_metal_view);
#endif
    return NULL;
}
static int g_g2d_at_frame_boundary = 0;
static int g_g2d_live_frame_depth = 0;
/* The surface kept at the window's size, each frame, after the events: when the window's pixels
 * (under the render scale cap) or, on iOS, the Metal layer's drawable differ from the size the
 * surface was configured at (a size change with no event for its final size, or UIKit setting the
 * drawable size itself), the surface is made again at the window's size, and the app sees
 * windowResized(). At most once a second when it comes back at once (a layer that will not take
 * the size), and said in the log. A safety net beside the orientations hint
 * (rae_g2d_ios_orientations_hint), which fixed the screen half black after a screenshot. Platform
 * reason: the window and the layer are SDL's and UIKit's, and the surface configuration is C. */
#if defined(__APPLE__) && TARGET_OS_IOS && defined(RAE_G2D_METAL)
#include <objc/message.h>
#include <objc/runtime.h>
#endif
#if defined(__APPLE__) && TARGET_OS_IOS && defined(__arm64__)
/* Every size the window has, said in the log when SDL's changes: SDL's (points and pixels), its
 * view's, its UIWindow's, its scene's and the Metal layer's drawable, and the scene's orientation
 * (1 portrait, 2 upside down, 3 landscape right, 4 landscape left), so a window that turns wrong
 * says which of them did */
static int g_g2d_said_w = 0, g_g2d_said_h = 0;
static void rae_g2d_say_window_sizes(int pixelsW, int pixelsH) {
    if (pixelsW == g_g2d_said_w && pixelsH == g_g2d_said_h) return;
    g_g2d_said_w = pixelsW; g_g2d_said_h = pixelsH;
    typedef struct { double x, y, width, height; } RaeSizeRect;
    typedef struct { double width, height; } RaeSizeSize;
    int pointsW = 0, pointsH = 0;
    SDL_GetWindowSize(g_sdl_win, &pointsW, &pointsH);
    RaeSizeRect view = {0}, window = {0}, scene = {0};
    RaeSizeSize drawable = {0};
    long orientation = 0;
    void* metal = (void*)g_g2d_metal_view;
    if (metal) {
        void* layer = SDL_Metal_GetLayer(g_g2d_metal_view);
        if (layer) drawable = ((RaeSizeSize (*)(void*, SEL))objc_msgSend)(layer, sel_registerName("drawableSize"));
        void* sdlView = ((void* (*)(void*, SEL))objc_msgSend)(metal, sel_registerName("superview"));
        if (sdlView) {
            view = ((RaeSizeRect (*)(void*, SEL))objc_msgSend)(sdlView, sel_registerName("frame"));
            void* uiWindow = ((void* (*)(void*, SEL))objc_msgSend)(sdlView, sel_registerName("window"));
            if (uiWindow) {
                window = ((RaeSizeRect (*)(void*, SEL))objc_msgSend)(uiWindow, sel_registerName("frame"));
                void* windowScene = ((void* (*)(void*, SEL))objc_msgSend)(uiWindow, sel_registerName("windowScene"));
                if (windowScene) {
                    void* space = ((void* (*)(void*, SEL))objc_msgSend)(windowScene, sel_registerName("coordinateSpace"));
                    if (space) scene = ((RaeSizeRect (*)(void*, SEL))objc_msgSend)(space, sel_registerName("bounds"));
                    orientation = ((long (*)(void*, SEL))objc_msgSend)(windowScene, sel_registerName("interfaceOrientation"));
                }
            }
        }
    }
    fprintf(stderr, "[gpu2d] the window's sizes: SDL %d x %d pt, %d x %d px; view %.0f x %.0f; window %.0f x %.0f; scene %.0f x %.0f, orientation %ld; drawable %.0f x %.0f; surface %d x %d\n",
            pointsW, pointsH, pixelsW, pixelsH, view.width, view.height, window.width, window.height,
            scene.width, scene.height, orientation, drawable.width, drawable.height, g_sdl_w, g_sdl_h);
}
#endif
static uint64_t g_g2d_size_heal_ms = 0;
static int g_g2d_size_heals = 0;
static void rae_g2d_keep_surface_size(void) {
#ifndef __ANDROID__
    if (!g_sdl_win || !g_g2d_surface || g_sdl_headless_ms > 0 || g_sdl_headless_frames > 0) return;
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(g_sdl_win, &pw, &ph);
#if defined(__APPLE__) && TARGET_OS_IOS && defined(__arm64__)
    rae_g2d_say_window_sizes(pw, ph);
#endif
    rae_g2d_cap_pixels(&pw, &ph);
    if (pw <= 0 || ph <= 0) return;
    int drawableW = pw, drawableH = ph;
#if defined(__APPLE__) && TARGET_OS_IOS && defined(RAE_G2D_METAL)
    if (g_g2d_metal_view) {
        void* layer = SDL_Metal_GetLayer(g_g2d_metal_view);
        if (layer) {
            typedef struct { double width, height; } RaeDrawableSize;
            RaeDrawableSize size = ((RaeDrawableSize (*)(void*, SEL))objc_msgSend)(layer, sel_registerName("drawableSize"));
            drawableW = (int)(size.width + 0.5);
            drawableH = (int)(size.height + 0.5);
        }
    }
#endif
    if (pw == g_sdl_w && ph == g_sdl_h && drawableW == g_sdl_w && drawableH == g_sdl_h) return;
    uint64_t now = SDL_GetTicks();
    if (g_g2d_size_heals > 0 && now - g_g2d_size_heal_ms < 1000) return;
    g_g2d_size_heal_ms = now;
    g_g2d_size_heals++;
    fprintf(stderr, "[gpu2d] the window is %dx%d px and its drawable %dx%d, but the surface was %dx%d: made again at the window's size (%d so far)\n",
            pw, ph, drawableW, drawableH, g_sdl_w, g_sdl_h, g_g2d_size_heals);
    rae_g2d_configure(pw, ph);
    g_g2d_win_resized = 1;
#endif
}
static bool SDLCALL rae_g2d_live_resize_watch(void* userdata, SDL_Event* e) {
    (void)userdata;
    if (e->type != SDL_EVENT_WINDOW_EXPOSED || e->window.data1 != 1 || !g_sdl_win) return true;
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(g_sdl_win, &pw, &ph);
    rae_g2d_cap_pixels(&pw, &ph);
    if (pw != g_sdl_w || ph != g_sdl_h) {
        rae_g2d_configure(pw, ph);
        g_g2d_win_resized = 1;
    }
    if (g_rae_live_frame_fn && g_g2d_at_frame_boundary && g_g2d_live_frame_depth == 0) {
        g_g2d_live_frame_depth++;
        (void)g_rae_live_frame_fn(g_rae_live_frame_state);
        g_g2d_live_frame_depth--;
    }
    return true;
}
static int rae_g2d_kind_of_mouse(SDL_MouseID which) {
    if (which == SDL_TOUCH_MOUSEID) return 1;
    if (which == SDL_PEN_MOUSEID) return 2;
    return 0;
}
static int    g_g2d_escape_quits = 1;
static int    g_g2d_cursor_kind = -1;
static SDL_Cursor* g_g2d_cursors[7] = {0};
/* Last endFrame surface-present result. Rendering always targets the offscreen
 * texture first, but startup/occlusion can make the surface drawable
 * unavailable; apps use this to keep their first visible frame dirty. */
static int    g_g2d_last_present_ok = 0;

/* Fill `out` (8 floats = 2*vec4): (physW,physH,scaleX,scaleY),(offX,offY,0,0). */
static void rae_g2d_compute_xform(float* out) {
    float physW = (float)g_sdl_w, physH = (float)g_sdl_h;
    float scaleX = 1.0f, scaleY = 1.0f, offX = 0.0f, offY = 0.0f;
    if (g_g2d_design_w > 0.0 && g_g2d_design_h > 0.0) {
        float dW = (float)g_g2d_design_w, dH = (float)g_g2d_design_h;
        float sx = physW / dW, sy = physH / dH;
        if (g_g2d_fit_mode == 2) { scaleX = sx; scaleY = sy; }       /* stretch */
        else {
            float s = (g_g2d_fit_mode == 1) ? (sx > sy ? sx : sy)    /* fill/cover */
                                            : (sx < sy ? sx : sy);   /* fit/contain */
            scaleX = s; scaleY = s;
            offX = (physW - dW * s) * 0.5f;
            offY = (physH - dH * s) * 0.5f;
        }
    }
    out[0] = physW; out[1] = physH; out[2] = scaleX; out[3] = scaleY;
    out[4] = offX;  out[5] = offY;  out[6] = 0.0f;   out[7] = 0.0f;
}
/* #915: the clip stack, per-run scissor and the rounded-clip uniform live on
 * the Rae canvas (lib/Gpu2dCanvas.rae); C only exposes the transform. */
void rae_g2d_xform(float* out) { if (out) rae_g2d_compute_xform(out); }

/* Frames render to this persistent OFFSCREEN texture, not directly to the
 * surface drawable. At endFrame we read it back for screenshots and copy it to
 * the surface drawable for present *best-effort* — so rendering + headless
 * screenshots work even when the OS won't vend a drawable (window occluded /
 * display asleep / headless), where wgpuSurfaceGetCurrentTexture returns no
 * texture. */
/* #920: the offscreen presentable target is the Rae canvas's texture (built
 * to the configured surface size, rebuilt on resize); C only configures the
 * surface and reports its size/format. */
/* What the surface's textures can be used for (wgpuSurfaceGetCapabilities):
 * when they can be sampled, the frame's drawable is too (lib/Gpu2dCanvasBackdrop
 * blurs what is drawn so far), so the configure asks for it */
static uint64_t g_g2d_surface_usages = 0;
static void rae_g2d_configure(int pw, int ph) {
#ifdef __ANDROID__
    if (!rae_g2d_android_window_alive()) return;
#endif
    if (!g_g2d_surface || pw <= 0 || ph <= 0) return;
#ifdef __ANDROID__
    /* Under the render scale cap the surface is smaller than the window: the native window's
     * buffers take that size, so the compositor scales them up to the window and the Vulkan
     * swapchain's extent (the window's current extent) matches it. 0 x 0 is the window's own. */
    if (g_g2d_android_window && g_sdl_win) {
        int windowW = 0, windowH = 0;
        SDL_GetWindowSizeInPixels(g_sdl_win, &windowW, &windowH);
        if (pw < windowW || ph < windowH) ANativeWindow_setBuffersGeometry(g_g2d_android_window, pw, ph, 0);
        else ANativeWindow_setBuffersGeometry(g_g2d_android_window, 0, 0, 0);
    }
#endif
    WGPUSurfaceConfiguration cfg; memset(&cfg, 0, sizeof(cfg));
    cfg.device = g_wgpu_dev;
    cfg.format = g_g2d_fmt;
    /* CopyDst so we can copy our offscreen render into the drawable to present. */
    cfg.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopyDst;
    if (g_g2d_surface_usages & WGPUTextureUsage_TextureBinding) cfg.usage |= WGPUTextureUsage_TextureBinding;
    cfg.width = (uint32_t)pw;
    cfg.height = (uint32_t)ph;
    /* Vsync (Fifo). RAE_PRESENT_MODE=immediate presents without waiting for
     * the display, for profiling: a frame then takes max(CPU, GPU) instead of
     * the display's interval, whatever its refresh rate (a 60 Hz monitor hides
     * whether a frame would fit 120 Hz). */
    cfg.presentMode = WGPUPresentMode_Fifo;
    const char* present_mode = getenv("RAE_PRESENT_MODE");
    if (present_mode && strcmp(present_mode, "immediate") == 0) cfg.presentMode = WGPUPresentMode_Immediate;
    cfg.alphaMode = WGPUCompositeAlphaMode_Auto;
#if defined(__APPLE__) && TARGET_OS_IOS && defined(__arm64__)
    /* The drawables come from a display link (runtime_gpu2d_ios_display_link.c),
     * which must not be attached while the surface is configured */
    rae_g2d_display_link_stop();
    wgpuSurfaceConfigure(g_g2d_surface, &cfg);
    rae_g2d_display_link_start(SDL_Metal_GetLayer(g_g2d_metal_view));
#else
    wgpuSurfaceConfigure(g_g2d_surface, &cfg);
#endif
    g_sdl_w = pw; g_sdl_h = ph;
#if defined(__APPLE__) && TARGET_OS_OSX
    if (g_g2d_presentation_layer && g_sdl_win) {
        int pointsW = 0, pointsH = 0;
        SDL_GetWindowSize(g_sdl_win, &pointsW, &pointsH);
        rae_presentation_layer_fit(g_g2d_presentation_layer, pointsW, pointsH);
    }
#endif
}

#ifdef __ANDROID__
/* `quiet`: a retry each frame until Android shows the window says nothing while it has none */
static void rae_g2d_android_make_surface(int quiet) {
    if (g_g2d_surface || !g_sdl_win || !g_wgpu_inst) return;
    g_g2d_surface = rae_g2d_android_create_surface();
    if (!g_g2d_surface) {
        if (!quiet) fprintf(stderr, "[gpu2d] no window to draw into yet: the surface is made when there is one\n");
        return;
    }
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(g_sdl_win, &pw, &ph);
    rae_g2d_cap_pixels(&pw, &ph);
    fprintf(stderr, "[gpu2d] back in the foreground: a new surface, %dx%d\n", pw, ph);
    /* a new surface has nothing on it: say the window changed, so an app that draws only when
     * something changed (106) draws it again, whatever its size */
    g_g2d_win_resized = 1;
    rae_g2d_configure(pw, ph);
}
#endif

/* The app lifecycle events. SDL does not queue them: it calls the event
 * watchers with them, at once, on the thread that noticed (on Android and
 * iOS the app's own, inside its poll), so they are handled here and never
 * reach the poll loop's switch.
 * - Going to the background, no touch carries on: drop every finger, whether
 *   or not the OS sent its cancel before the app was suspended.
 * - Android: the window goes with the background, so its surface is released
 *   (Android blocks the app in the poll until it comes back) and made again
 *   for the new window when it does. */
void rae_app_lifecycle_record(int64_t kind);   /* runtime_app_lifecycle.c */
void rae_audio_set_background(int background);   /* runtime_audio_sdl3.c */
static bool SDLCALL rae_g2d_lifecycle_watch(void* userdata, SDL_Event* e) {
    (void)userdata;
    /* the program's own record of them (runtime_app_lifecycle.c, lib/AppLifecycle) */
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) rae_app_lifecycle_record(0);
    else if (e->type == SDL_EVENT_DID_ENTER_BACKGROUND) rae_app_lifecycle_record(1);
    else if (e->type == SDL_EVENT_WILL_ENTER_FOREGROUND) rae_app_lifecycle_record(2);
    else if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) rae_app_lifecycle_record(3);
#ifdef __ANDROID__
    /* SDL pauses audio only when it blocks the app; the app runs on in the background here */
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) rae_audio_set_background(1);
    else if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) rae_audio_set_background(0);
#endif
    switch (e->type) {
        case SDL_EVENT_WILL_ENTER_BACKGROUND:
        case SDL_EVENT_DID_ENTER_BACKGROUND:
            g_g2d_touch_n = 0;
#ifdef __ANDROID__
            rae_g2d_android_release_surface();
#endif
            break;
#ifdef __ANDROID__
        case SDL_EVENT_DID_ENTER_FOREGROUND:
            rae_g2d_android_make_surface(0);
            break;
#endif
        default: break;
    }
    return true;
}

/* The configured surface, for the canvas that owns the presentable target:
 * ready once the device + surface exist and have a size; the physical size the
 * target must have (the format is rae_g2d_format). */
int64_t rae_g2d_surface_ready(void) { return (g_wgpu_dev && g_g2d_surface && g_sdl_w > 0 && g_sdl_h > 0) ? 1 : 0; }
int64_t rae_g2d_surface_width(void)  { return (int64_t)g_sdl_w; }
int64_t rae_g2d_surface_height(void) { return (int64_t)g_sdl_h; }
/* 1 when the frame's drawable can be sampled (configured with TextureBinding) */
int64_t rae_g2d_surface_bindable(void) { return (g_g2d_surface_usages & WGPUTextureUsage_TextureBinding) ? 1 : 0; }

/* Is the window in a state where rendering + presenting is worthwhile? False
 * when hidden / minimized / occluded (app switched away, another window fully
 * covers it, or the dock icon is all that is left). Rendering while dark is pure
 * waste and, on macOS specifically, leaks: the CAMetalLayer stops recycling its
 * drawable pool while backgrounded (so every acquired drawable is a fresh
 * IOSurface), and the deferred pipeline's per-frame GPU allocations pile up in
 * the driver. Apps should skip their render + park in waitEvents when this is
 * false; the present path also refuses to acquire a drawable while dark. */
rae_Bool rae_ext_AppLifecycle_inForeground(void);   /* runtime_app_lifecycle.c */
int rae_g2d_window_visible(void) {
    if (!g_sdl_win) return 1;
#ifdef __ANDROID__
    /* in the background the app runs on, without a window to draw into */
    if (!g_g2d_surface || !rae_ext_AppLifecycle_inForeground()) return 0;
#endif
    SDL_WindowFlags flags = SDL_GetWindowFlags(g_sdl_win);
    return (flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED)) ? 0 : 1;
}

/* Whether the window has the keyboard (the app is the one in front). */
rae_Bool rae_ext_Gpu2d_windowFocused(void) {
    return g_sdl_win && (SDL_GetWindowFlags(g_sdl_win) & SDL_WINDOW_INPUT_FOCUS) != 0;
}

/* ---- window MOVED, as an event flag ----------------------------------
 *
 * The mirror of the resize flag above, and that is all the C here does. An
 * earlier version of this file also owned window-geometry PERSISTENCE — it
 * chose the file path, decided when to write, and restored on startup before
 * any Rae code ran. That was the wrong place for it twice over: it is app
 * behavior written in C, and it was invisible, so every app got it whether or
 * not its author asked for anything. Persistence now lives in
 * lib/ui/window_geometry.rae and an app that does not call it does not have it.
 *
 * What C keeps is what only C can do: notice the SDL event. */
static int g_g2d_win_moved = 0;

/* True under ANY of the headless-budget envs (#983). Checking only
 * RAE_UI_HEADLESS would leave a run that sets just RAE_SDL_HEADLESS_MS /
 * RAE_HEADLESS_FRAMES (both legitimate ways to bound a capture — see
 * examples/111/112's own "BOTH headless vars" note) still stealing focus.
 * A non-empty value of any of the three counts, matching Headless.rae's
 * `headlessIsActive`. */
static int rae_g2d_headless_requested(void) {
    const char* h = getenv("RAE_UI_HEADLESS");
    if (h && h[0]) return 1;
    const char* hm = getenv("RAE_SDL_HEADLESS_MS");
    if (hm && hm[0]) return 1;
    const char* hf = getenv("RAE_HEADLESS_FRAMES");
    if (hf && hf[0]) return 1;
    return 0;
}

/* The same predicate for Rae (gpu2d.headlessRequested, #988). The render
 * decision in lib/Gpu2d.rae (shouldRenderFrame / renderGate) skips rendering
 * while the window is not visible -- the macOS backgrounded-drawable leak fix
 * -- but a headless window is created SDL_WINDOW_HIDDEN on purpose, so that
 * rule read "hidden" as "backgrounded" and a headless run never rendered a
 * single frame (it parked in waitEvents on a 250ms heartbeat until its budget
 * expired). Headless renders to the offscreen target and screenshots THAT;
 * the drawable it must never touch is already refused by the present path
 * (rae_g2d_present checks rae_g2d_window_visible itself), so telling the app
 * to go ahead and render costs nothing and leaks nothing. */
rae_Bool rae_ext_Gpu2d_headlessRequested(void) {
    return rae_g2d_headless_requested() ? 1 : 0;
}

#if defined(__APPLE__) && TARGET_OS_IOS && defined(__arm64__)
/* SDL told the orientations the app turns to, its Info.plist's (UISupportedInterfaceOrientations,
 * tools/ios/gen-ios.sh RAE_IOS_ORIENTATIONS), before the window. With no hint SDL lets a resizable
 * window take every orientation, so in a landscape-only app held in portrait a screenshot (its
 * preview swiped away) had SDL take the portrait size as its window's while the app stayed
 * landscape: the app laid itself out in portrait and the landscape screen showed the top of that
 * frame in its left part, the rest black (an iPhone 15 Pro, iOS 27). Platform reason: the
 * Info.plist is read through NSBundle and the hint is SDL's. */
static void rae_g2d_ios_orientations_hint(void) {
    void* bundle = ((void* (*)(void*, SEL))objc_msgSend)((void*)objc_getClass("NSBundle"), sel_registerName("mainBundle"));
    if (!bundle) return;
    void* key = ((void* (*)(void*, SEL, const char*))objc_msgSend)((void*)objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), "UISupportedInterfaceOrientations");
    void* list = ((void* (*)(void*, SEL, void*))objc_msgSend)(bundle, sel_registerName("objectForInfoDictionaryKey:"), key);
    if (!list) return;
    unsigned long count = ((unsigned long (*)(void*, SEL))objc_msgSend)(list, sel_registerName("count"));
    char hint[128] = {0};
    for (unsigned long i = 0; i < count; i++) {
        void* item = ((void* (*)(void*, SEL, unsigned long))objc_msgSend)(list, sel_registerName("objectAtIndex:"), i);
        const char* name = item ? ((const char* (*)(void*, SEL))objc_msgSend)(item, sel_registerName("UTF8String")) : NULL;
        if (!name) continue;
        const char* word = NULL;
        if (strcmp(name, "UIInterfaceOrientationLandscapeLeft") == 0) word = "LandscapeLeft";
        else if (strcmp(name, "UIInterfaceOrientationLandscapeRight") == 0) word = "LandscapeRight";
        else if (strcmp(name, "UIInterfaceOrientationPortrait") == 0) word = "Portrait";
        else if (strcmp(name, "UIInterfaceOrientationPortraitUpsideDown") == 0) word = "PortraitUpsideDown";
        if (!word || strlen(hint) + strlen(word) + 2 > sizeof(hint)) continue;
        if (hint[0]) strcat(hint, " ");
        strcat(hint, word);
    }
    if (!hint[0]) return;
    SDL_SetHint(SDL_HINT_ORIENTATIONS, hint);
    fprintf(stderr, "[gpu2d] the orientations the app turns to: %s\n", hint);
}
#endif

#ifdef _WIN32
/* SDL's window units are physical pixels on Windows, as on Android, and the display's scale (150 %)
 * is a number beside them: an app's sizes are in points, so they are multiplied by it. */
static float rae_g2d_windows_scale(void) {
    float scale = g_sdl_win ? SDL_GetWindowDisplayScale(g_sdl_win) : SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    return scale > 0.0f ? scale : 1.0f;
}
/* Windows may slow a process down to save power, and round its short sleeps up to 15.6 ms, while
 * its window is not in front: an app that draws asks for neither. Platform reason: a system call. */
static void rae_g2d_windows_full_speed(void) {
    PROCESS_POWER_THROTTLING_STATE state; memset(&state, 0, sizeof(state));
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | 0x4 /* IGNORE_TIMER_RESOLUTION */;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
}
#endif

void rae_ext_Gpu2d_initWindow(int64_t width, int64_t height, rae_String title) {
#ifdef __ANDROID__
    /* The app's thread keeps running while Android has it paused, so a frame reads
     * willEnterBackground (lib/AppLifecycle) and can still send its last message. In the
     * background there is no surface (rae_g2d_window_visible says so), the SDL audio device is
     * paused (rae_audio_set_background) and pollClose parks (rae_g2d_android_background_park). */
    SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE, "0");
#endif
#if defined(__APPLE__) && TARGET_OS_IOS && defined(__arm64__)
    rae_g2d_ios_orientations_hint();
#endif
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "[gpu2d] SDL init failed: %s\n", SDL_GetError());
        return;
    }
#ifdef _WIN32
    rae_g2d_windows_full_speed();
    width = (int64_t)((float)width * rae_g2d_windows_scale());
    height = (int64_t)((float)height * rae_g2d_windows_scale());
#endif
    int headless = rae_g2d_headless_requested();
    const char* t = title.data ? (const char*)title.data : "Rae (GPU 2D)";
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifdef RAE_G2D_METAL
    flags |= SDL_WINDOW_METAL;
#endif
    /* A headless run renders to the offscreen target and screenshots THAT
     * (rae_g2d_present, below) regardless of window visibility — the present-
     * to-drawable step is already best-effort and skipped for a hidden/
     * occluded window (the same path used to avoid the backgrounded-macOS
     * drawable leak) — so SDL_WINDOW_HIDDEN costs nothing here and keeps the
     * window from ever taking OS focus or Space. */
    if (headless) flags |= SDL_WINDOW_HIDDEN;
#if defined(__ANDROID__) && !defined(RAE_ANDROID_WINDOWED) && !defined(RAE_ANDROID_SYSTEM_BARS)
    /* The whole screen, as on iOS: SDL hides the status and navigation bars (sticky immersive),
     * and RaeActivity lets the app draw into the display cutout; the safe area (safeTop ...)
     * keeps the UI clear of it (tools/android/gen-android.sh, RAE_ANDROID_SYSTEM_BARS hidden) */
    flags |= SDL_WINDOW_FULLSCREEN;
#endif
    g_sdl_win = SDL_CreateWindow(t, (int)width, (int)height, flags);
    if (!g_sdl_win) { fprintf(stderr, "[gpu2d] window failed: %s\n", SDL_GetError()); return; }
#if defined(__ANDROID__) && !defined(RAE_ANDROID_WINDOWED) && defined(RAE_ANDROID_SYSTEM_BARS)
    /* The whole screen with system bars shown over it (1 the status bar, 2 both): RaeActivity sets
     * the window's flags after SDL's own for its window (one call; queued on the UI thread after
     * SDL's) */
    {
        JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
        jobject activity = (jobject)SDL_GetAndroidActivity();
        if (env && activity) {
            jclass activityClass = (*env)->GetObjectClass(env, activity);
            jmethodID show = (*env)->GetStaticMethodID(env, activityClass, "showSystemBars", "(I)V");
            if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); show = NULL; }
            if (show) (*env)->CallStaticVoidMethod(env, activityClass, show, (jint)RAE_ANDROID_SYSTEM_BARS);
            if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
            (*env)->DeleteLocalRef(env, activityClass);
            (*env)->DeleteLocalRef(env, activity);
        }
    }
#endif
    if (!headless) {
        SDL_RaiseWindow(g_sdl_win);
    }
    /* Text input is NOT started here. SDL3 delivers SDL_EVENT_TEXT_INPUT only
     * while text input is started for the window, and starting it makes the
     * whole window a text field to the OS: on macOS, holding a key then opens
     * the press-and-hold accent popover (e -> è é ê …) — in a game that reads
     * WASD. An app turns it on while a text field is on screen
     * (rae_ext_Gpu2d_setTextInput, Gpu2d.setTextInput) and off again. */
#ifdef RAE_G2D_METAL
    g_g2d_metal_view = SDL_Metal_CreateView(g_sdl_win);
    if (!g_g2d_metal_view) { fprintf(stderr, "[gpu2d] metal view failed: %s\n", SDL_GetError()); return; }
    void* layer = SDL_Metal_GetLayer(g_g2d_metal_view);
#if defined(__APPLE__) && TARGET_OS_OSX
    /* The surface's own layer, so wgpu's stale occlusion check never blacks
     * the window out (rae_presentation_layer, runtime_platform_apple.c) */
    {
        int pointsW = (int)width, pointsH = (int)height;
        SDL_GetWindowSize(g_sdl_win, &pointsW, &pointsH);
        layer = rae_presentation_layer(layer, pointsW, pointsH);
        g_g2d_presentation_layer = (layer != SDL_Metal_GetLayer(g_g2d_metal_view)) ? layer : NULL;
    }
#endif
#endif

    if (!rae_wgpu_init()) { fprintf(stderr, "[gpu2d] wgpu init failed\n"); return; }

#ifdef __EMSCRIPTEN__
    /* "#canvas" IS REQUIRED, not a default worth parameterizing.
     *
     * Emscripten special-cases this one selector: it is the canvas the runtime
     * treats as "the" canvas (Module.canvas). A surface created from any other
     * selector is accepted and then presents nothing -- measured, with the
     * selector plumbed correctly through to here and the element present and
     * correctly sized: id="canvas" renders, id="raeCanvas" and
     * id="example-viewer-canvas" produce a blank canvas and no error.
     *
     * So a host page embedding the modularized bundle must NAME ITS CANVAS
     * "canvas". Devtools' example viewer did not, which is why an embedded 3D
     * example started, logged normally and stayed blank. Making this
     * configurable was tried and removed: a knob whose every value but one
     * silently fails is worse than the constant it replaced.
     */
    WGPUEmscriptenSurfaceSourceCanvasHTMLSelector cs; memset(&cs, 0, sizeof(cs));
    cs.chain.sType = WGPUSType_EmscriptenSurfaceSourceCanvasHTMLSelector;
    cs.selector = rae_wgpu_sv("#canvas");
#elif defined(__ANDROID__)
    /* SDL's surface view is up (SDL_CreateWindow waits for it), so the
     * window has its ANativeWindow */
#elif defined(_WIN32)
    WGPUSurfaceSourceWindowsHWND ms; memset(&ms, 0, sizeof(ms));
    ms.chain.sType = WGPUSType_SurfaceSourceWindowsHWND;
    ms.hinstance = GetModuleHandleW(NULL);
    ms.hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(g_sdl_win), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
#else
    WGPUSurfaceSourceMetalLayer ms; memset(&ms, 0, sizeof(ms));
    ms.chain.sType = WGPUSType_SurfaceSourceMetalLayer;
    ms.layer = layer;
#endif
#ifdef __ANDROID__
    g_g2d_surface = rae_g2d_android_create_surface();
#else
    WGPUSurfaceDescriptor sd; memset(&sd, 0, sizeof(sd));
#ifdef __EMSCRIPTEN__
    sd.nextInChain = &cs.chain;
#else
    sd.nextInChain = &ms.chain;
#endif
    g_g2d_surface = wgpuInstanceCreateSurface(g_wgpu_inst, &sd);
#endif
    if (!g_g2d_surface) { fprintf(stderr, "[gpu2d] surface failed\n"); return; }

    WGPUSurfaceCapabilities caps; memset(&caps, 0, sizeof(caps));
    wgpuSurfaceGetCapabilities(g_g2d_surface, g_wgpu_adapter, &caps);
    g_g2d_surface_usages = (uint64_t)caps.usages;
    if (caps.formatCount > 0) {
        g_g2d_fmt = caps.formats[0];
        for (size_t i = 0; i < caps.formatCount; i++) {
            if (caps.formats[i] == WGPUTextureFormat_BGRA8Unorm) { g_g2d_fmt = WGPUTextureFormat_BGRA8Unorm; break; }
            /* Android lists an sRGB format first: the shaders encode their own
             * output, and a surface that encodes again washes the picture out. */
            if (caps.formats[i] == WGPUTextureFormat_RGBA8Unorm) { g_g2d_fmt = WGPUTextureFormat_RGBA8Unorm; }
        }
    }
    /* The format/present-mode/alpha-mode arrays are wgpu-allocated and ours
     * to release; only the chosen format (a plain enum) is kept. */
    wgpuSurfaceCapabilitiesFreeMembers(caps);
    int pw = (int)width, ph = (int)height;
    SDL_GetWindowSizeInPixels(g_sdl_win, &pw, &ph);
    rae_g2d_cap_pixels(&pw, &ph);
    rae_g2d_configure(pw, ph);
#ifndef __EMSCRIPTEN__
    SDL_AddEventWatch(rae_g2d_live_resize_watch, NULL);
#endif
    SDL_AddEventWatch(rae_g2d_lifecycle_watch, NULL);

    /* Test hook: RAE_GPU2D_TEST_RESIZE=WxH resizes the window (logical
     * points) just after boot so the resize path can be exercised
     * headlessly. Fires a WINDOW_PIXEL_SIZE_CHANGED on the next poll. */
    const char* trs = getenv("RAE_GPU2D_TEST_RESIZE");
    if (trs) {
        int rw = 0, rh = 0;
        if (sscanf(trs, "%dx%d", &rw, &rh) == 2 && rw > 0 && rh > 0) {
            SDL_SetWindowSize(g_sdl_win, rw, rh);
        }
    }

    g_sdl_start_ms = rae_ext_nowMs();
    const char* hm = getenv("RAE_SDL_HEADLESS_MS");
    if (hm) g_sdl_headless_ms = (int64_t)atoll(hm);
    /* RAE_HEADLESS_FRAMES runs an EXACT number of frames instead of an
     * elapsed wall-clock budget. A duration budget lets frame count vary
     * with machine speed, so screenshots are not reproducible; a frame
     * budget plus RAE_FIXED_DT makes a headless capture byte-identical
     * across runs and across refactors. */
    const char* hf = getenv("RAE_HEADLESS_FRAMES");
    if (hf) g_sdl_headless_frames = (int64_t)atoll(hf);
}

/* Pump the OS event queue once per frame AND record input state into the
 * shared SDL3 input arrays (g_sdl_mouse / g_sdl_keydown / g_sdl_pressed) plus
 * the wheel accumulator, so gpu2d apps get working mouse/keyboard/wheel input.
 * (The bare SDL3 backend records this in sdl3_shouldClose, which the gpu2d
 * window path never calls — hence the duplication here.) Edge state
 * (g_sdl_pressed) and the wheel delta are reset each call so they describe
 * only this frame. */
#ifdef __EMSCRIPTEN__
static rae_Bool g_rae_browser_stop_requested = 0;

EMSCRIPTEN_KEEPALIVE void rae_browser_request_stop(void) {
    g_rae_browser_stop_requested = 1;
}
#endif

/* Set by runtime_gpu2d_frame.c / runtime_gpu3d_gbuffer.c: has any frame reached the
 * surface yet? Used only to explain a headless run that drew nothing. */
extern rae_Bool rae_frame_presented_any(void);

/* RAE_GPU2D_TEST_POINTER="x1,y1,x2,y2,frames" (test-only; inert unless set):
 * the reported pointer alternates between two DESIGN-space points, moving
 * every `frames` event polls, so a headless run drives the app's real frame
 * loop — hit-test, hover, outlines, paint — as a mouse sweeping between two
 * spots would. A memory-test/leak probe; logs its move count every 250 moves.
 *
 * RAE_GPU2D_TEST_POINTER="sweep:x,y0,y1,steps": instead of two points, the
 * pointer walks the column `x` from y0 to y1 in `steps` equal steps (one step
 * per event poll), then starts again at y0 — every node the column crosses is
 * hovered and left on every pass. */
static int g_g2d_test_pointer_state = 0;   /* 0 unread, 1 off, 2 two points, 3 sweep */
static long long g_g2d_test_pointer_steps = 2;
static double g_g2d_test_pointer[4];
static long long g_g2d_test_pointer_frames = 1, g_g2d_test_pointer_polls = 0, g_g2d_test_pointer_moves = 0;
/* Painted frames (endFrame calls, counted in rae_g2d_tick) while it is on. */
static long long g_g2d_test_pointer_paints = 0;
static int rae_g2d_test_pointer_on(void) {
    if (g_g2d_test_pointer_state == 0) {
        const char* e = getenv("RAE_GPU2D_TEST_POINTER");
        g_g2d_test_pointer_state = 1;
        if (e && strncmp(e, "sweep:", 6) == 0) {
            if (sscanf(e + 6, "%lf,%lf,%lf,%lld", &g_g2d_test_pointer[0], &g_g2d_test_pointer[1],
                       &g_g2d_test_pointer[2], &g_g2d_test_pointer_steps) == 4
                && g_g2d_test_pointer_steps > 1) {
                g_g2d_test_pointer_state = 3;
            }
        } else if (e && sscanf(e, "%lf,%lf,%lf,%lf,%lld", &g_g2d_test_pointer[0], &g_g2d_test_pointer[1],
                        &g_g2d_test_pointer[2], &g_g2d_test_pointer[3],
                        &g_g2d_test_pointer_frames) == 5 && g_g2d_test_pointer_frames > 0) {
            g_g2d_test_pointer_state = 2;
        }
    }
    return g_g2d_test_pointer_state >= 2;
}
static void rae_g2d_test_pointer_advance(void) {
    if (!rae_g2d_test_pointer_on()) return;
    g_g2d_test_pointer_polls++;
    if (g_g2d_test_pointer_polls % g_g2d_test_pointer_frames == 0) {
        g_g2d_test_pointer_moves++;
        if (g_g2d_test_pointer_moves % 250 == 0) {
            fprintf(stderr, "[gpu2d-test-pointer] %lld moves, %lld painted frames\n",
                    g_g2d_test_pointer_moves, g_g2d_test_pointer_paints);
        }
    }
}

/* RAE_LOOP_TRACE=1 (diagnostic; inert unless set): one "[loop-wake] <epoch ms>"
 * line on stderr per event poll, i.e. per main-loop iteration, so
 * compiler/tools/idle-wakeups.sh can count how often an idle app's loop really
 * runs. The process's context-switch count cannot tell: Metal, wgpu and the
 * display link keep their own threads busy while the loop is blocked. */
static int g_loop_trace = -1;
static void rae_loop_trace_tick(void) {
    if (g_loop_trace < 0) {
        const char* e = getenv("RAE_LOOP_TRACE");
        g_loop_trace = (e && e[0] && strcmp(e, "0") != 0) ? 1 : 0;
    }
    if (g_loop_trace) fprintf(stderr, "[loop-wake] %lld\n", (long long)rae_ext_nowMs());
}

#include "runtime_gpu2d_drops.c"

/* The GPU no more draws, so the OS says it (SDL's message box: an alert of the
 * platform's own); blocks until it is answered. Platform reason: a system call. */
rae_Bool rae_gpu_lost_message(rae_String title, rae_String text) {
    char titleC[256], textC[1024];
    snprintf(titleC, sizeof(titleC), "%.*s", (int)title.len, title.data ? (const char*)title.data : "");
    snprintf(textC, sizeof(textC), "%.*s", (int)text.len, text.data ? (const char*)text.data : "");
    return SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, titleC, textC, g_sdl_win);
}

#ifdef __ANDROID__
/* In the background (Android runs the app on, BLOCK_ON_PAUSE off) a frame loop that draws every
 * frame would spin with nothing to show. The first frames there run at once, so the program reads
 * willEnterBackground and sends what it must; after them each poll waits up to a second for an
 * event first (a wake from a socket, the foreground), one frame a second at most otherwise. */
static int g_g2d_background_polls = 0;
static void rae_g2d_android_background_park(void) {
    if (rae_ext_AppLifecycle_inForeground()) {
        g_g2d_background_polls = 0;
        /* In front with no surface: the window Android gave back was found dead after the
         * foreground event had already passed (the app was busy, loading, while it went away and
         * came back), so the surface is made here for the window Android shows now */
        if (!g_g2d_surface) rae_g2d_android_make_surface(1);
        return;
    }
    if (g_g2d_background_polls < 3) { g_g2d_background_polls++; return; }
    SDL_WaitEventTimeout(NULL, 1000);
}
#endif

rae_Bool rae_ext_Gpu2d_pollClose(void) {
    if (g_g2d_live_frame_depth > 0) return 0;   /* a live-resize frame pumps nothing */
#ifdef __ANDROID__
    rae_g2d_android_background_park();
#endif
    rae_g2d_test_pointer_advance();
    rae_mem_stats_live_tick();
    rae_loop_trace_tick();
#ifdef __EMSCRIPTEN__
    /* Browser WebGPU presents at requestAnimationFrame boundaries. Asyncify
     * lets the current Rae loop await that boundary without source changes.
     * A mainLoop program (RAE_WEB_FRAME_CALLBACK) is already called once
     * per browser frame, so it does not wait here. */
#ifndef RAE_WEB_FRAME_CALLBACK
    rae_browser_next_frame();
#endif
    if (g_rae_browser_stop_requested) return 1;
#endif
    memset(g_sdl_pressed, 0, sizeof(g_sdl_pressed));
    memset(g_sdl_repeated, 0, sizeof(g_sdl_repeated));
    memset(g_sdl_mouse_pressed, 0, sizeof(g_sdl_mouse_pressed));
    memset(g_sdl_mouse_released, 0, sizeof(g_sdl_mouse_released));
    for (int ti = 0; ti < g_g2d_touch_n; ti++) g_g2d_touch[ti].pressed = 0;   /* clear edge */
    g_g2d_wheel = 0.0f;
    g_g2d_wheel_x = 0.0f;
    g_g2d_pinch = 1.0f;
    g_g2d_motion_x = 0.0f;
    g_g2d_motion_y = 0.0f;
    g_g2d_wheel_kind = 0;
    g_g2d_text_input_len = 0; g_g2d_text_input[0] = 0;
    rae_g2d_drop_poll_begin();
    SDL_Event e;
    rae_Bool quit = 0;
    g_g2d_at_frame_boundary = 1;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
            case SDL_EVENT_QUIT: quit = 1; break;
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED: quit = 1; break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            case SDL_EVENT_WINDOW_RESIZED: {
                int pw = 0, ph = 0; SDL_GetWindowSizeInPixels(g_sdl_win, &pw, &ph);
                rae_g2d_cap_pixels(&pw, &ph);
                rae_g2d_configure(pw, ph);
                g_g2d_win_resized = 1;   /* consumed once by gpu2d.windowResized() */
                break;
            }
            case SDL_EVENT_WINDOW_MOVED:
                g_g2d_win_moved = 1;   /* consumed once by gpu2d.windowMoved() */
                break;
            case SDL_EVENT_KEY_DOWN:
                if (e.key.key == SDLK_ESCAPE && g_g2d_escape_quits && !e.key.repeat) quit = 1;
                if (e.key.scancode < SDL_SCANCODE_COUNT) {
                    g_sdl_keydown[e.key.scancode] = 1;
                    if (!e.key.repeat) g_sdl_pressed[e.key.scancode] = 1;  /* edge */
                    else g_sdl_repeated[e.key.scancode] = 1;
                }
                break;
            case SDL_EVENT_KEY_UP:
                if (e.key.scancode < SDL_SCANCODE_COUNT) g_sdl_keydown[e.key.scancode] = 0;
                break;
            case SDL_EVENT_TEXT_INPUT: {
                size_t n = strlen(e.text.text);
                if (g_g2d_text_input_len + n < sizeof(g_g2d_text_input)) {
                    memcpy(g_g2d_text_input + g_g2d_text_input_len, e.text.text, n);
                    g_g2d_text_input_len += n;
                    g_g2d_text_input[g_g2d_text_input_len] = 0;
                }
                break;
            }
            case SDL_EVENT_FINGER_DOWN:
                g_g2d_pointer_kind = 1;
                if (g_g2d_touch_n < RAE_G2D_MAX_TOUCH) {
                    g_g2d_touch[g_g2d_touch_n].id = e.tfinger.fingerID;
                    g_g2d_touch[g_g2d_touch_n].nx = e.tfinger.x;
                    g_g2d_touch[g_g2d_touch_n].ny = e.tfinger.y;
                    g_g2d_touch[g_g2d_touch_n].pressed = 1;   /* edge, cleared next frame */
                    g_g2d_touch_n++;
                }
                break;
            case SDL_EVENT_FINGER_MOTION:
                g_g2d_pointer_kind = 1;
                for (int ti = 0; ti < g_g2d_touch_n; ti++) {
                    if (g_g2d_touch[ti].id == e.tfinger.fingerID) {
                        g_g2d_touch[ti].nx = e.tfinger.x;
                        g_g2d_touch[ti].ny = e.tfinger.y;
                        break;
                    }
                }
                break;
            /* A finger leaves the list however its touch ends: lifted, or
             * canceled by the OS (iOS cancels every touch in progress when
             * the app goes to the background, or a call or the system's
             * gesture takes it). A canceled finger that stayed was held by
             * a stick or a camera for good, and took one of the list's
             * places. */
            case SDL_EVENT_FINGER_UP:
            case SDL_EVENT_FINGER_CANCELED:
                for (int ti = 0; ti < g_g2d_touch_n; ti++) {
                    if (g_g2d_touch[ti].id == e.tfinger.fingerID) {
                        g_g2d_touch[ti] = g_g2d_touch[g_g2d_touch_n - 1];
                        g_g2d_touch_n--;
                        break;
                    }
                }
                break;
            case SDL_EVENT_MOUSE_MOTION:
                g_g2d_pointer_kind = rae_g2d_kind_of_mouse(e.motion.which);
                g_g2d_motion_x += e.motion.xrel;
                g_g2d_motion_y += e.motion.yrel;
                break;
            case SDL_EVENT_PEN_DOWN:
            case SDL_EVENT_PEN_MOTION:
                g_g2d_pointer_kind = 2;
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                g_g2d_pointer_kind = rae_g2d_kind_of_mouse(e.button.which);
                if (e.button.button < 8) {
                    g_sdl_mouse[e.button.button] = 1;
                    g_sdl_mouse_pressed[e.button.button] = 1;
                    g_sdl_mouse_clicks[e.button.button] = e.button.clicks;
                }
                if (!g_sdl_mouse_captured) { SDL_CaptureMouse(true); g_sdl_mouse_captured = true; }
                break;
            case SDL_EVENT_MOUSE_BUTTON_UP: {
                if (e.button.button < 8) {
                    g_sdl_mouse[e.button.button] = 0;
                    g_sdl_mouse_released[e.button.button] = 1;
                }
                bool any = false;
                for (int b = 0; b < 8; b++) if (g_sdl_mouse[b]) any = true;
                if (!any && g_sdl_mouse_captured) { SDL_CaptureMouse(false); g_sdl_mouse_captured = false; }
                break;
            }
            case SDL_EVENT_DROP_BEGIN:
            case SDL_EVENT_DROP_POSITION:
            case SDL_EVENT_DROP_FILE:
            case SDL_EVENT_DROP_TEXT:
            case SDL_EVENT_DROP_COMPLETE:
                rae_g2d_drop_event(&e);
                break;
            case SDL_EVENT_PINCH_UPDATE:
                if (e.pinch.scale > 0.0f) g_g2d_pinch *= e.pinch.scale;
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                g_g2d_wheel += e.wheel.y;
                g_g2d_wheel_x += e.wheel.x;
                if (e.wheel.y != 0.0f || e.wheel.x != 0.0f) {
                    int fractional = e.wheel.y != (float)(int)e.wheel.y || e.wheel.x != (float)(int)e.wheel.x;
                    if (fractional) g_g2d_wheel_kind = 2;
                    else if (g_g2d_wheel_kind == 0) g_g2d_wheel_kind = 1;
                }
                break;
            /* Going to the background: rae_g2d_lifecycle_watch (SDL does
             * not queue the app lifecycle events) */
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                g_g2d_touch_n = 0;
                memset(g_sdl_keydown, 0, sizeof(g_sdl_keydown));
                memset(g_sdl_mouse, 0, sizeof(g_sdl_mouse));
                memset(g_sdl_mouse_pressed, 0, sizeof(g_sdl_mouse_pressed));
                memset(g_sdl_mouse_released, 0, sizeof(g_sdl_mouse_released));
                if (g_sdl_mouse_captured) { SDL_CaptureMouse(false); g_sdl_mouse_captured = false; }
                break;
            default: break;
        }
    }
    rae_g2d_keep_surface_size();
    g_g2d_at_frame_boundary = 0;
    if (quit) return 1;
    if (g_sdl_headless_frames > 0) {
        if (g_sdl_frames_done >= g_sdl_headless_frames) return 1;
        g_sdl_frames_done++;
        return 0;   /* frame budget takes precedence over the ms budget */
    }
    if (g_sdl_headless_ms > 0) {
        int64_t now = rae_ext_nowMs();
        if (!rae_frame_presented_any()) {
            /* The budget is wall clock from WINDOW CREATION, so it normally
             * covers asset loading as well as the loop. But startup (asset
             * loading, shader pipeline build) can occasionally outrun that
             * budget on a loaded/shared machine even though the app goes on
             * to render fine (#986) -- the budget is meant to bound RENDER
             * time, not contention on the box. Give startup a generous grace
             * (see RAE_HEADLESS_STARTUP_GRACE_MS in runtime_image_sdl3.c)
             * before giving up: an app that still loads for longer than that
             * exits having drawn nothing, writes no screenshot and returns 0
             * -- which is indistinguishable from a broken renderer. Say what
             * actually happened rather than leaving a silent black run. */
            int64_t startupCap = g_sdl_headless_ms + RAE_HEADLESS_STARTUP_GRACE_MS;
            if (now - g_sdl_start_ms >= startupCap) {
                fprintf(stderr,
                    "warning: RAE_SDL_HEADLESS_MS=%lld elapsed (grace extended to %lldms) "
                    "before the first frame. Startup alone took longer than the budget "
                    "even with grace, so nothing rendered and no screenshot was written. "
                    "The budget is wall clock from window creation and includes asset "
                    "loading -- raise it.\n",
                    (long long)g_sdl_headless_ms, (long long)startupCap);
                fflush(stderr);
                return 1;
            }
            return 0;
        }
        /* Rendering has started: give the app its full configured budget
         * measured from the first presented frame, so a slow-starting run
         * still gets the number of rendered frames the example expects. */
        if (g_sdl_first_frame_ms == 0) g_sdl_first_frame_ms = now;
        if (now - g_sdl_first_frame_ms >= g_sdl_headless_ms) return 1;
    }
    return 0;
}

/* Block up to timeoutSec for the next OS event (or wake immediately if one is
 * already queued), leaving events in the queue for the following pollClose to
 * drain. Passing NULL means SDL doesn't dequeue the event. This is the idle
 * half of the hybrid loop: busy-render while animating, park here when idle so
 * the app sits at ~0% CPU until input arrives. timeoutSec <= 0 returns at once.
 *
 * Headless runs never receive real OS events (the window is hidden and has no
 * interactive session), so an app whose "animating" flag goes false before its
 * first/deterministic frame -- e.g. before RAE_SDL_HEADLESS_MS's own budget
 * check next runs -- would otherwise block here for lib/ui/EventLoop.rae's
 * idleCapSec (30s), a single OS call our headless-quit check in pollClose
 * cannot interrupt because it only runs BETWEEN loop iterations (#986: this,
 * not slow asset loading, is why widening RAE_SDL_HEADLESS_MS's own grace
 * period alone did not fix the flaky GPU3D/deferred gates -- the process was
 * stuck inside this single call, never returning to let pollClose re-check
 * the deadline). Clamp the wait to a short, frequent poll instead so a
 * headless run's own loop -- and therefore its RAE_SDL_HEADLESS_MS budget --
 * stays in control regardless of the app's idle policy. */
#define RAE_HEADLESS_WAIT_EVENTS_CAP_MS 20
/* 1 when an event ended the wait (input, a resize, an OS redraw request, a lifecycle change, a
 * posted wake), 0 when the timeout did: an event-driven loop draws on 1 only. A live-resize frame
 * waits for nothing and answers 1 (the resize is the event). */
rae_Bool rae_ext_Gpu2d_waitEvents(float timeoutSec){
    int ms = (int)(timeoutSec * 1000.0);
    if (ms < 0) ms = 0;
    if (rae_g2d_headless_requested() && ms > RAE_HEADLESS_WAIT_EVENTS_CAP_MS) {
        ms = RAE_HEADLESS_WAIT_EVENTS_CAP_MS;
    }
    if (g_g2d_live_frame_depth > 0) return 1;
    /* RAE_GPU2D_TEST_POINTER: the scripted pointer moves on every poll, as a real one sends a move
     * event; an event-driven loop would otherwise sleep through it and never see it move */
    if (rae_g2d_test_pointer_on()) return 1;
    g_g2d_at_frame_boundary = 1;
    bool woke = SDL_WaitEventTimeout(NULL, ms);
    g_g2d_at_frame_boundary = 0;
    return woke ? 1 : 0;
}

/* Thread-safe waker (#950, lib/ui/EventLoop.rae `wake`): post a user event so
 * a `waitEvents` blocked on the UI thread returns at once. A `spawn`'d worker
 * calls this right after it posts its result on a Channel, so an idle loop
 * reacts to the completion instead of noticing it on its next timeout tick.
 * SDL_PushEvent is documented thread-safe; SDL_EVENT_USER needs no
 * registration and the pump's default arm drops it unread. Before SDL is
 * initialized the push simply fails, which is the right no-op for a headless
 * run. Builds without an SDL3 window get the no-op in rae_runtime.c. */
void rae_ext_EventLoop_wake(void){
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = SDL_EVENT_USER;
    SDL_PushEvent(&ev);
}

/* Simulated touches (lib/Gpu2dSimulatedInput.rae):
 * push the SDL events a touch screen and a phone's app lifecycle send, so a
 * headless test goes through the same event loop as a real finger. */
void rae_ext_Gpu2d_simulateTouch(int64_t kind, int64_t id, float x, float y){
    SDL_Event ev;
    SDL_zero(ev);
    if (kind == 0) ev.type = SDL_EVENT_FINGER_DOWN;
    else if (kind == 1) ev.type = SDL_EVENT_FINGER_MOTION;
    else if (kind == 2) ev.type = SDL_EVENT_FINGER_UP;
    else ev.type = SDL_EVENT_FINGER_CANCELED;
    ev.tfinger.touchID = 1;
    ev.tfinger.fingerID = (SDL_FingerID)id;
    ev.tfinger.x = x;
    ev.tfinger.y = y;
    ev.tfinger.pressure = 1.0f;
    SDL_PushEvent(&ev);
}

/* The pointer SDL makes of a finger (kind 0 down, 1 motion, 2 up; x, y 0..1
 * of the window): the mouse moved there, and its button events marked
 * SDL_TOUCH_MOUSEID, as SDL sends them for the first finger on a touch
 * screen. Pushed events do not make SDL's own pointer, so a test that wants
 * one finger to be the pointer too sends both. */
void rae_ext_Gpu2d_simulateFingerPointer(int64_t kind, float x, float y){
    if (!g_sdl_win) return;
    int lw = 0, lh = 0; SDL_GetWindowSize(g_sdl_win, &lw, &lh);
    /* Not SDL_WarpMouseInWindow: on a desktop that moves the real cursor */
    g_g2d_sim_pointer = 1;
    g_g2d_sim_pointer_nx = x;
    g_g2d_sim_pointer_ny = y;
    if (kind == 1) return;
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = (kind == 0) ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    ev.button.which = SDL_TOUCH_MOUSEID;
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.down = (kind == 0);
    ev.button.clicks = 1;
    ev.button.x = x * (float)lw;
    ev.button.y = y * (float)lh;
    if (g_sdl_win) ev.button.windowID = SDL_GetWindowID(g_sdl_win);
    SDL_PushEvent(&ev);
}

/* A mouse button's event (kind 0 down, 1 motion, 2 up; button as SDL numbers
 * it; x, y 0..1 of the window) with its click count, as SDL sends it. */
void rae_ext_Gpu2d_simulateMouseButton(int64_t kind, int64_t button, float x, float y, int64_t clicks){
    g_g2d_sim_pointer = 1;
    g_g2d_sim_pointer_nx = x;
    g_g2d_sim_pointer_ny = y;
    if (kind == 1) return;
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = (kind == 0) ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    ev.button.button = (Uint8)button;
    ev.button.down = (kind == 0);
    ev.button.clicks = (Uint8)clicks;
    if (g_sdl_win) ev.button.windowID = SDL_GetWindowID(g_sdl_win);
    SDL_PushEvent(&ev);
}

void rae_ext_Gpu2d_simulateEnterBackground(void){
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = SDL_EVENT_WILL_ENTER_BACKGROUND;
    SDL_PushEvent(&ev);
    ev.type = SDL_EVENT_DID_ENTER_BACKGROUND;
    SDL_PushEvent(&ev);
}
/* Whether a wake (EventLoop.wake's user event) waits in the event queue, for a test to see that
 * something woke the frame loop */
rae_Bool rae_ext_Gpu2d_wakePending(void){
    return SDL_HasEvent(SDL_EVENT_USER) ? 1 : 0;
}
void rae_ext_Gpu2d_simulateEnterForeground(void){
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = SDL_EVENT_WILL_ENTER_FOREGROUND;
    SDL_PushEvent(&ev);
    ev.type = SDL_EVENT_DID_ENTER_FOREGROUND;
    SDL_PushEvent(&ev);
}

/* Pointer position in DESIGN units (the same coordinate space drawRect etc.
 * take), so hit-testing matches what was drawn. SDL reports logical window
 * points; we scale to physical px (× dpr) then invert the design fit transform
 * (subtract the letterbox offset, divide by scale). */
static void rae_g2d_window_to_design(float wx, float wy, double* dx, double* dy) {
    int lw = 0, lh = 0; if (g_sdl_win) SDL_GetWindowSize(g_sdl_win, &lw, &lh);
    double sclx = (lw > 0) ? (double)g_sdl_w / (double)lw : 1.0;
    double scly = (lh > 0) ? (double)g_sdl_h / (double)lh : 1.0;
    float xf[8]; rae_g2d_compute_xform(xf);
    double physX = (double)wx * sclx, physY = (double)wy * scly;
    *dx = (xf[2] != 0.0f) ? (physX - xf[4]) / xf[2] : physX;
    *dy = (xf[3] != 0.0f) ? (physY - xf[5]) / xf[3] : physY;
}
static void rae_g2d_pointer_design(double* dx, double* dy) {
    if (rae_g2d_test_pointer_on() && g_g2d_test_pointer_state == 3) {
        long long step = g_g2d_test_pointer_moves % g_g2d_test_pointer_steps;
        *dx = g_g2d_test_pointer[0];
        *dy = g_g2d_test_pointer[1]
            + (g_g2d_test_pointer[2] - g_g2d_test_pointer[1]) * (double)step
              / (double)(g_g2d_test_pointer_steps - 1);
        return;
    }
    if (rae_g2d_test_pointer_on()) {
        int second = (int)(g_g2d_test_pointer_moves % 2);
        *dx = g_g2d_test_pointer[second ? 2 : 0];
        *dy = g_g2d_test_pointer[second ? 3 : 1];
        return;
    }
    float mx = 0, my = 0; SDL_GetMouseState(&mx, &my);
    if (g_g2d_sim_pointer) {
        int lw = 0, lh = 0; if (g_sdl_win) SDL_GetWindowSize(g_sdl_win, &lw, &lh);
        mx = g_g2d_sim_pointer_nx * (float)lw; my = g_g2d_sim_pointer_ny * (float)lh;
    }
    rae_g2d_window_to_design(mx, my, dx, dy);
}
/* Where an OS drop is held (runtime_gpu2d_drops.c). */
float rae_ext_Gpu2d_dropX(void) { double x, y; rae_g2d_window_to_design(g_g2d_drop_x, g_g2d_drop_y, &x, &y); return (float)x; }
float rae_ext_Gpu2d_dropY(void) { double x, y; rae_g2d_window_to_design(g_g2d_drop_x, g_g2d_drop_y, &x, &y); return (float)y; }
float rae_ext_Gpu2d_pointerX(void){ double x, y; rae_g2d_pointer_design(&x, &y); return x; }
/* The characters typed since the last event poll, as one UTF-8 String. */
/* (a frame with nothing typed returns a static "", no allocation) */
rae_String rae_ext_Gpu2d_textInput(void) {
    if (g_g2d_text_input[0] == '\0') return (rae_String){(uint8_t*)"", 0, 0, RAE_STRING_STATIC};
    return rae_ext_rae_str_from_cstr(g_g2d_text_input);
}

/* The system clipboard's text (NSPasteboard on macOS, UIPasteboard on iOS,
 * through SDL3), "" when it holds none. Never read headless: an automated
 * run must not depend on, or change, the person's clipboard. */
rae_String rae_ext_Gpu2d_clipboardText(void) {
    if (rae_g2d_headless_requested()) return rae_ext_rae_str_from_cstr("");
    char* text = SDL_GetClipboardText();
    rae_String out = rae_ext_rae_str_from_cstr(text ? text : "");
    SDL_free(text);
    return out;
}

/* Put `text` on the system clipboard; false when SDL could not (or headless). */
rae_Bool rae_ext_Gpu2d_setClipboardText(rae_String text) {
    if (rae_g2d_headless_requested()) return 0;
    char* copy = (char*)malloc((size_t)text.len + 1);
    if (!copy) return 0;
    if (text.len > 0) memcpy(copy, text.data, (size_t)text.len);
    copy[text.len] = 0;
    bool ok = SDL_SetClipboardText(copy);
    free(copy);
    return ok ? 1 : 0;
}

/* Start / stop SDL text input for the window: on while a text field is on
 * screen, off otherwise (see the note at window creation). Idempotent — the
 * app calls it every frame with its current state. Never started headless
 * (#983): a text-input window accepts stray terminal keystrokes during an
 * automated run. */
static int g_g2d_text_input_active = 0;
void rae_ext_Gpu2d_setTextInput(rae_Bool active) {
    if (!g_sdl_win) return;
    int want = active ? 1 : 0;
    if (want && rae_g2d_headless_requested()) want = 0;
    if (want == g_g2d_text_input_active) return;
    g_g2d_text_input_active = want;
    if (want) SDL_StartTextInput(g_sdl_win); else SDL_StopTextInput(g_sdl_win);
}

/* The on-screen keyboard's height in points, for a layout that keeps a text
 * field above it (lib/ui/textFieldSystem). SDL3 reports that the keyboard was
 * shown or hidden but not its size, so on iOS this is UIKit's own
 * UIKeyboardWillChangeFrameNotification: the part of the screen below the
 * top of the keyboard's end frame (0 once it has left the screen). Elsewhere
 * there is no on-screen keyboard and it is 0. The observer is added on the
 * first read; UIKit posts the notification on the main (UI) thread. */
#if defined(__APPLE__) && TARGET_OS_IOS && defined(__arm64__)
#include <CoreFoundation/CoreFoundation.h>
#include <objc/message.h>
#include <objc/runtime.h>
typedef struct { double x, y, width, height; } RaeKeyboardRect;
static _Atomic double g_g2d_keyboard_height = 0.0;
/* How long the keyboard's last move takes, as UIKit says (UIKeyboardAnimationDurationUserInfoKey,
 * about 0.25 s), so a layout can move with it (lib/ui layoutKeyboardMoves). */
static _Atomic double g_g2d_keyboard_seconds = 0.0;
static void rae_g2d_keyboard_frame(CFNotificationCenterRef center, void* observer, CFNotificationName name,
                                   const void* object, CFDictionaryRef info) {
    (void)center; (void)observer; (void)name; (void)object;
    if (!info) return;
    const void* end = CFDictionaryGetValue(info, CFSTR("UIKeyboardFrameEndUserInfoKey"));
    if (!end) return;
    RaeKeyboardRect frame = ((RaeKeyboardRect (*)(const void*, SEL))objc_msgSend)(end, sel_registerName("CGRectValue"));
    void* screen = ((void* (*)(void*, SEL))objc_msgSend)((void*)objc_getClass("UIScreen"), sel_registerName("mainScreen"));
    RaeKeyboardRect bounds = ((RaeKeyboardRect (*)(void*, SEL))objc_msgSend)(screen, sel_registerName("bounds"));
    double covered = bounds.height - frame.y;
    g_g2d_keyboard_height = covered > 0.0 ? covered : 0.0;
    const void* duration = CFDictionaryGetValue(info, CFSTR("UIKeyboardAnimationDurationUserInfoKey"));
    double seconds = 0.0;
    if (duration && CFNumberGetValue((CFNumberRef)duration, kCFNumberDoubleType, &seconds)) {
        g_g2d_keyboard_seconds = seconds > 0.0 ? seconds : 0.0;
    }
}
/* The system edit menu over a text field (lib/ui/textFieldSystem
 * textFieldMenuSystem): UIEditMenuInteraction (iOS 16+) on the SDL Metal view,
 * shown at a point with Paste / Copy / Cut as asked. The item the person
 * picks is recorded and read once by rae_ext_Gpu2d_editMenuChoice (1 paste,
 * 2 copy, 3 cut), so nothing calls back into Rae. Made with the Objective-C
 * runtime, as the keyboard observer above is: a delegate class registered
 * once, whose editMenuInteraction:menuForConfiguration:suggestedActions:
 * answers the menu, each UIAction's handler a block that sets the choice.
 * Platform reason: a UIKit API with no SDL equivalent. */
typedef struct { double x, y; } RaeEditMenuPoint;
static _Atomic int g_g2d_edit_menu_choice = 0;
static int g_g2d_edit_menu_paste = 0, g_g2d_edit_menu_copy = 0;
static void* g_g2d_edit_menu_interaction = NULL;
static void* rae_g2d_edit_menu_action(const char* title, int choice) {
    void (^handler)(void*) = ^(void* action) { (void)action; g_g2d_edit_menu_choice = choice; };
    CFStringRef text = CFStringCreateWithCString(NULL, title, kCFStringEncodingUTF8);
    void* made = ((void* (*)(void*, SEL, const void*, void*, void*, void*))objc_msgSend)(
        (void*)objc_getClass("UIAction"), sel_registerName("actionWithTitle:image:identifier:handler:"),
        text, NULL, NULL, (void*)handler);
    CFRelease(text);
    return made;
}
static void* rae_g2d_edit_menu_for(void* self, SEL cmd, void* interaction, void* configuration, void* suggested) {
    (void)self; (void)cmd; (void)interaction; (void)configuration; (void)suggested;
    void* items = ((void* (*)(void*, SEL))objc_msgSend)((void*)objc_getClass("NSMutableArray"), sel_registerName("array"));
    SEL add = sel_registerName("addObject:");
    if (g_g2d_edit_menu_copy) {
        ((void (*)(void*, SEL, void*))objc_msgSend)(items, add, rae_g2d_edit_menu_action("Cut", 3));
        ((void (*)(void*, SEL, void*))objc_msgSend)(items, add, rae_g2d_edit_menu_action("Copy", 2));
    }
    if (g_g2d_edit_menu_paste)
        ((void (*)(void*, SEL, void*))objc_msgSend)(items, add, rae_g2d_edit_menu_action("Paste", 1));
    return ((void* (*)(void*, SEL, void*))objc_msgSend)((void*)objc_getClass("UIMenu"), sel_registerName("menuWithChildren:"), items);
}
void rae_ext_Gpu2d_showEditMenu(float x, float y, rae_Bool canPaste, rae_Bool canCopy) {
    if (!g_g2d_metal_view || (!canPaste && !canCopy)) return;
    if (!objc_getClass("UIEditMenuInteraction")) return;  /* before iOS 16 */
    g_g2d_edit_menu_paste = canPaste ? 1 : 0;
    g_g2d_edit_menu_copy = canCopy ? 1 : 0;
    void* view = (void*)g_g2d_metal_view;
    if (!g_g2d_edit_menu_interaction) {
        Class delegateClass = objc_getClass("RaeEditMenuDelegate");
        if (!delegateClass) {
            delegateClass = objc_allocateClassPair(objc_getClass("NSObject"), "RaeEditMenuDelegate", 0);
            class_addMethod(delegateClass, sel_registerName("editMenuInteraction:menuForConfiguration:suggestedActions:"),
                            (IMP)rae_g2d_edit_menu_for, "@@:@@@");
            Protocol* protocol = objc_getProtocol("UIEditMenuInteractionDelegate");
            if (protocol) class_addProtocol(delegateClass, protocol);
            objc_registerClassPair(delegateClass);
        }
        void* delegate = ((void* (*)(void*, SEL))objc_msgSend)(
            ((void* (*)(void*, SEL))objc_msgSend)((void*)delegateClass, sel_registerName("alloc")), sel_registerName("init"));
        void* made = ((void* (*)(void*, SEL))objc_msgSend)((void*)objc_getClass("UIEditMenuInteraction"), sel_registerName("alloc"));
        g_g2d_edit_menu_interaction = ((void* (*)(void*, SEL, void*))objc_msgSend)(made, sel_registerName("initWithDelegate:"), delegate);
        ((void (*)(void*, SEL, void*))objc_msgSend)(view, sel_registerName("addInteraction:"), g_g2d_edit_menu_interaction);
    }
    /* design units -> drawable pixels -> the view's points */
    float xf[8]; rae_g2d_compute_xform(xf);
    int lw = 0, lh = 0; if (g_sdl_win) SDL_GetWindowSize(g_sdl_win, &lw, &lh);
    double pointsPerPixelX = (g_sdl_w > 0 && lw > 0) ? (double)lw / (double)g_sdl_w : 1.0;
    double pointsPerPixelY = (g_sdl_h > 0 && lh > 0) ? (double)lh / (double)g_sdl_h : 1.0;
    RaeEditMenuPoint at = { ((double)x * xf[2] + xf[4]) * pointsPerPixelX, ((double)y * xf[3] + xf[5]) * pointsPerPixelY };
    void* configuration = ((void* (*)(void*, SEL, void*, RaeEditMenuPoint))objc_msgSend)(
        (void*)objc_getClass("UIEditMenuConfiguration"), sel_registerName("configurationWithIdentifier:sourcePoint:"), NULL, at);
    ((void (*)(void*, SEL, void*))objc_msgSend)(g_g2d_edit_menu_interaction,
                                                 sel_registerName("presentEditMenuWithConfiguration:"), configuration);
}
int64_t rae_ext_Gpu2d_editMenuChoice(void) {
    int choice = g_g2d_edit_menu_choice;
    g_g2d_edit_menu_choice = 0;
    return (int64_t)choice;
}
static void rae_g2d_keyboard_observe(void) {
    static int observing = 0;
    if (!observing) {
        observing = 1;
        CFNotificationCenterAddObserver(CFNotificationCenterGetLocalCenter(), NULL, rae_g2d_keyboard_frame,
                                        CFSTR("UIKeyboardWillChangeFrameNotification"), NULL,
                                        CFNotificationSuspensionBehaviorDeliverImmediately);
    }
}
/* SDL's own view kept at its window's whole bounds. SDL moves its view for the keyboard
 * (SDL_uikitviewcontroller updateKeyboard, on each show and hide) and sets its frame from
 * UIKit_ComputeViewFrame, whose landscape test is the status bar's orientation: in a landscape-only
 * app that can say portrait, the frame's width and height are swapped, and the app drew in about
 * half the screen from the first keyboard on, after it had gone too. An app here lays itself out
 * round the keyboard (keyboardHeight), so the view never moves: read each frame with the keyboard's
 * height, a frame that is not the window's bounds is put back. */
static void rae_g2d_keep_view_frame(void) {
    if (!g_g2d_metal_view) return;
    void* metal = (void*)g_g2d_metal_view;
    void* view = ((void* (*)(void*, SEL))objc_msgSend)(metal, sel_registerName("superview"));
    if (!view) return;
    void* window = ((void* (*)(void*, SEL))objc_msgSend)(view, sel_registerName("window"));
    if (!window) return;
    RaeKeyboardRect bounds = ((RaeKeyboardRect (*)(void*, SEL))objc_msgSend)(window, sel_registerName("bounds"));
    RaeKeyboardRect frame = ((RaeKeyboardRect (*)(void*, SEL))objc_msgSend)(view, sel_registerName("frame"));
    if (bounds.width <= 0.0 || bounds.height <= 0.0) return;
    if (frame.x == bounds.x && frame.y == bounds.y && frame.width == bounds.width && frame.height == bounds.height) return;
    ((void (*)(void*, SEL, RaeKeyboardRect))objc_msgSend)(view, sel_registerName("setFrame:"), bounds);
    fprintf(stderr, "[gpu2d] the view was moved to (%.0f, %.0f) %.0f x %.0f; back to its window's %.0f x %.0f\n",
            frame.x, frame.y, frame.width, frame.height, bounds.width, bounds.height);
}
float rae_ext_Gpu2d_keyboardHeight(void) {
    rae_g2d_keyboard_observe();
    rae_g2d_keep_view_frame();
    return (float)g_g2d_keyboard_height;
}
float rae_ext_Gpu2d_keyboardSeconds(void) {
    rae_g2d_keyboard_observe();
    return (float)g_g2d_keyboard_seconds;
}
#else
float rae_ext_Gpu2d_keyboardHeight(void) { return 0.0f; }
float rae_ext_Gpu2d_keyboardSeconds(void) { return 0.0f; }
/* No system edit menu off iOS: the keys copy and paste there. */
void rae_ext_Gpu2d_showEditMenu(float x, float y, rae_Bool canPaste, rae_Bool canCopy) {
    (void)x; (void)y; (void)canPaste; (void)canCopy;
}
int64_t rae_ext_Gpu2d_editMenuChoice(void) { return 0; }
#endif
float rae_ext_Gpu2d_pointerY(void){ double x, y; rae_g2d_pointer_design(&x, &y); return y; }

/* Multitouch fingers in design units (#526). touchX/Y clamp to 0 out of range. */
static void rae_g2d_touch_design(int i, double* dx, double* dy) {
    float xf[8]; rae_g2d_compute_xform(xf);
    double physX = (double)g_g2d_touch[i].nx * (double)g_sdl_w;
    double physY = (double)g_g2d_touch[i].ny * (double)g_sdl_h;
    *dx = (xf[2] != 0.0f) ? (physX - xf[4]) / xf[2] : physX;
    *dy = (xf[3] != 0.0f) ? (physY - xf[5]) / xf[3] : physY;
}
int64_t rae_ext_Gpu2d_touchCount(void) { return (int64_t)g_g2d_touch_n; }
float rae_ext_Gpu2d_touchX(int64_t i) {
    if (i < 0 || i >= g_g2d_touch_n) return 0.0f;
    double x, y; rae_g2d_touch_design((int)i, &x, &y); return (float)x;
}
float rae_ext_Gpu2d_touchY(int64_t i) {
    if (i < 0 || i >= g_g2d_touch_n) return 0.0f;
    double x, y; rae_g2d_touch_design((int)i, &x, &y); return (float)y;
}
/* A stable per-finger id (SDL_FingerID) so a widget can grab a finger at press
 * and hold it for the whole drag, and whether it went down THIS frame. */
int64_t rae_ext_Gpu2d_touchId(int64_t i) {
    if (i < 0 || i >= g_g2d_touch_n) return -1;
    return (int64_t)g_g2d_touch[(int)i].id;
}
rae_Bool rae_ext_Gpu2d_touchPressed(int64_t i) {
    if (i < 0 || i >= g_g2d_touch_n) return 0;
    return g_g2d_touch[(int)i].pressed ? 1 : 0;
}

/* OS safe-area insets (notch / home indicator / rounded corners) in DESIGN units
 * (#525). SDL_GetWindowSafeArea reports the safe rect in window points; the inset
 * distances scale to physical px then design units the same way the pointer does. */
static void rae_g2d_safe_insets_design(double* it, double* ib, double* il, double* ir) {
    *it = *ib = *il = *ir = 0.0;
    if (!g_sdl_win) return;
    SDL_Rect safe;
    if (!SDL_GetWindowSafeArea(g_sdl_win, &safe)) return;
    int lw = 0, lh = 0; SDL_GetWindowSize(g_sdl_win, &lw, &lh);
    if (lw <= 0 || lh <= 0) return;
    double topL = (double)safe.y;
    double botL = (double)lh - (double)(safe.y + safe.h);
    double leftL = (double)safe.x;
    double rightL = (double)lw - (double)(safe.x + safe.w);
    double sx = (double)g_sdl_w / (double)lw, sy = (double)g_sdl_h / (double)lh;
    float xf[8]; rae_g2d_compute_xform(xf);
    double scaleX = (xf[2] != 0.0f) ? (double)xf[2] : 1.0;
    double scaleY = (xf[3] != 0.0f) ? (double)xf[3] : 1.0;
    *it = topL * sy / scaleY;
    *ib = botL * sy / scaleY;
    *il = leftL * sx / scaleX;
    *ir = rightL * sx / scaleX;
}
float rae_ext_Gpu2d_safeTop(void){ double t,b,l,r; rae_g2d_safe_insets_design(&t,&b,&l,&r); return (float)t; }
float rae_ext_Gpu2d_safeBottom(void){ double t,b,l,r; rae_g2d_safe_insets_design(&t,&b,&l,&r); return (float)b; }
float rae_ext_Gpu2d_safeLeft(void){ double t,b,l,r; rae_g2d_safe_insets_design(&t,&b,&l,&r); return (float)l; }
float rae_ext_Gpu2d_safeRight(void){ double t,b,l,r; rae_g2d_safe_insets_design(&t,&b,&l,&r); return (float)r; }
/* A mouse button (SDL's index: 1 left, 2 middle, 3 right): held, its edges
 * this frame, and the click count of its last press. */
rae_Bool rae_ext_Gpu2d_buttonDown(int64_t button) { return button > 0 && button < 8 && g_sdl_mouse[button] != 0; }
rae_Bool rae_ext_Gpu2d_buttonPressed(int64_t button) { return button > 0 && button < 8 && g_sdl_mouse_pressed[button] != 0; }
rae_Bool rae_ext_Gpu2d_buttonReleased(int64_t button) { return button > 0 && button < 8 && g_sdl_mouse_released[button] != 0; }
int64_t rae_ext_Gpu2d_buttonClicks(int64_t button) { return button > 0 && button < 8 ? g_sdl_mouse_clicks[button] : 0; }
/* Whether the Escape key closes the window (it does unless told not to). */
void rae_ext_Gpu2d_setEscapeQuits(rae_Bool on) { g_g2d_escape_quits = on ? 1 : 0; }
rae_Bool rae_ext_Gpu2d_escapeQuits(void) { return g_g2d_escape_quits != 0; }
/* Left mouse button held this frame (button index 1 in SDL). */
rae_Bool rae_ext_Gpu2d_pointerDown(void) { return g_sdl_mouse[SDL_BUTTON_LEFT] != 0; }
int64_t rae_ext_Gpu2d_pointerKind(void) { return g_g2d_pointer_kind; }
rae_Bool rae_ext_Gpu2d_pointerPressed(void) { return g_sdl_mouse_pressed[SDL_BUTTON_LEFT] != 0; }
rae_Bool rae_ext_Gpu2d_pointerReleased(void) { return g_sdl_mouse_released[SDL_BUTTON_LEFT] != 0; }
/* Per-frame wheel delta (positive = wheel/scroll up). */
float rae_ext_Gpu2d_wheelMove(void){ return (double)g_g2d_wheel; }
float rae_ext_Gpu2d_wheelMoveX(void){ return g_g2d_wheel_x; }
float rae_ext_Gpu2d_pinchScale(void){ return g_g2d_pinch; }
/* The pointer held (a control's slow drag, lib/ui ColorControls): SDL's relative mouse mode hides
 * it and keeps it in place while its motion still comes (pointerMotionX/Y); let go, it is shown
 * again where it was taken. A touch has no pointer to hold: its motion is its finger's. */
void rae_ext_Gpu2d_setPointerHeld(rae_Bool on) {
    if (!g_sdl_win) return;
    if (on && !g_g2d_pointer_held) {
        SDL_GetMouseState(&g_g2d_held_x, &g_g2d_held_y);
        SDL_SetWindowRelativeMouseMode(g_sdl_win, true);
        g_g2d_pointer_held = 1;
    } else if (!on && g_g2d_pointer_held) {
        SDL_SetWindowRelativeMouseMode(g_sdl_win, false);
        SDL_WarpMouseInWindow(g_sdl_win, g_g2d_held_x, g_g2d_held_y);
        g_g2d_pointer_held = 0;
    }
}
rae_Bool rae_ext_Gpu2d_pointerHeld(void){ return g_g2d_pointer_held != 0; }
float rae_ext_Gpu2d_pointerMotionX(void){ return g_g2d_motion_x; }
float rae_ext_Gpu2d_pointerMotionY(void){ return g_g2d_motion_y; }
int64_t rae_ext_Gpu2d_wheelKind(void){ return (int64_t)g_g2d_wheel_kind; }

void rae_ext_Gpu2d_setMouseCursor(int64_t kind) {
    if (!g_sdl_win) return;
    if (kind < 0 || kind > 6) kind = 0;
    if ((int)kind == g_g2d_cursor_kind) return;

    SDL_SystemCursor cursor = SDL_SYSTEM_CURSOR_DEFAULT;
    switch (kind) {
        case 1: cursor = SDL_SYSTEM_CURSOR_POINTER; break;
        case 2: cursor = SDL_SYSTEM_CURSOR_TEXT; break;
        case 3: cursor = SDL_SYSTEM_CURSOR_EW_RESIZE; break;
        case 4: cursor = SDL_SYSTEM_CURSOR_NS_RESIZE; break;
        case 5: cursor = SDL_SYSTEM_CURSOR_CROSSHAIR; break;
        case 6: cursor = SDL_SYSTEM_CURSOR_NOT_ALLOWED; break;
        default: cursor = SDL_SYSTEM_CURSOR_DEFAULT; break;
    }

    if (!g_g2d_cursors[kind]) {
        g_g2d_cursors[kind] = SDL_CreateSystemCursor(cursor);
    }
    if (g_g2d_cursors[kind]) {
        SDL_SetCursor(g_g2d_cursors[kind]);
        g_g2d_cursor_kind = (int)kind;
    }
}
/* Monotonic wall-clock seconds since process start — for scroll timing without
 * pulling in the raylib-backed getTime. */
/* Deterministic virtual clock for reproducible rendering tests.
 *
 * Animated examples derive everything from nowSeconds(), so a headless
 * capture lands on an arbitrary frame and screenshots are not reproducible
 * — which makes byte-identical regression testing of the renderer
 * impossible. With RAE_FIXED_DT=<seconds> the clock instead advances by
 * exactly that step once per presented frame, so frame N is identical
 * across runs and across refactors.
 *
 * The base is an arbitrary fixed epoch rather than 0 so that code treating
 * the value as a real timestamp still sees a plausible one, and so f32
 * misuse of it stays as visible as it would be in production. */
static double g_g2d_fixed_dt = -1.0;   /* <0 = real clock */
static double g_g2d_virtual_now = 1700000000.0;
static bool   g_g2d_fixed_dt_read = false;

static void g2d_fixed_dt_init(void) {
    if (g_g2d_fixed_dt_read) return;
    g_g2d_fixed_dt_read = true;
    const char* e = getenv("RAE_FIXED_DT");
    if (e && *e) {
        double v = atof(e);
        if (v > 0.0) g_g2d_fixed_dt = v;
    }
}

/* Called once per presented frame by the frame path. */
void rae_g2d_tick_virtual_clock(void) {
    g2d_fixed_dt_init();
    if (g_g2d_fixed_dt > 0.0) g_g2d_virtual_now += g_g2d_fixed_dt;
}

double rae_ext_Gpu2d_nowSeconds(void){
    g2d_fixed_dt_init();
    if (g_g2d_fixed_dt > 0.0) return g_g2d_virtual_now;
    return (double)rae_ext_nowMs() / 1000.0;
}

int64_t rae_ext_Gpu2d_windowWidth(void) { return g_sdl_w; }
/* The window's screen's refresh rate in thousandths of a hertz (0: unknown, or no window), for
 * the frame pacer's missed refreshes (lib/gpu/FramePacer) */
int64_t rae_ext_Gpu2d_refreshMilliHz(void) {
    if (!g_sdl_win) return 0;
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(g_sdl_win));
    return mode ? (int64_t)(mode->refresh_rate * 1000.0f) : 0;
}
int64_t rae_ext_Gpu2d_windowHeight(void) { return g_sdl_h; }
void rae_ext_Gpu2d_setWindowPosition(int64_t x, int64_t y) {
    if (g_sdl_win) SDL_SetWindowPosition(g_sdl_win, (int)x, (int)y);
}
/* Counterpart to setWindowPosition, so an app can restore the whole
 * placement it saved. Restoring the position without the size drops the
 * window back in the right corner at the wrong shape, which looks more
 * broken than not restoring at all. */
void rae_ext_Gpu2d_setWindowSize(int64_t w, int64_t h) {
    if (!g_sdl_win) return;
    if (w <= 0 || h <= 0) return;
#ifdef _WIN32
    w = (int64_t)((float)w * rae_g2d_windows_scale());
    h = (int64_t)((float)h * rae_g2d_windows_scale());
#endif
    SDL_SetWindowSize(g_sdl_win, (int)w, (int)h);
}
/* The window's screen (before there is a window: the main one) in points, all of it: its width
 * (side 0) or height (side 1); 0 not known.
 * Platform reason: a system call, whose answer is in pixels on Windows and Android. */
int64_t rae_ext_Gpu2d_screenExtent(int64_t side) {
    if (!g_sdl_win && !SDL_Init(SDL_INIT_VIDEO)) return 0;
    SDL_DisplayID display = g_sdl_win ? SDL_GetDisplayForWindow(g_sdl_win) : SDL_GetPrimaryDisplay();
    SDL_Rect bounds;
    if (!display || !SDL_GetDisplayBounds(display, &bounds)) return 0;
    float scale = 1.0f;
#if defined(_WIN32) || defined(__ANDROID__)
    scale = SDL_GetDisplayContentScale(display);
    if (scale <= 0.0f) scale = 1.0f;
#endif
    return (int64_t)((float)(side == 0 ? bounds.w : bounds.h) / scale + 0.5f);
}
/* Fullscreen: SDL3's borderless desktop fullscreen (no fullscreen mode set), which on macOS is
 * the native fullscreen Space. SDL keeps the windowed size and place and gives them back on the
 * way out; the size change arrives as the usual resize event, so the canvas follows through
 * rae_g2d_configure like any resize. A headless window (hidden on purpose) only keeps the flag,
 * so a check can read it without a window going fullscreen under the suite. */
static int g_g2d_fullscreen = 0;
void rae_ext_Gpu2d_setWindowFullscreen(rae_Bool on) {
    g_g2d_fullscreen = on ? 1 : 0;
    if (!g_sdl_win || rae_g2d_headless_requested()) return;
    SDL_SetWindowFullscreen(g_sdl_win, on ? true : false);
    SDL_SyncWindow(g_sdl_win);
}
rae_Bool rae_ext_Gpu2d_isWindowFullscreen(void) {
    if (!g_sdl_win || rae_g2d_headless_requested()) return (rae_Bool)g_g2d_fullscreen;
    return (SDL_GetWindowFlags(g_sdl_win) & SDL_WINDOW_FULLSCREEN) ? 1 : 0;
}
/* The window over every other app, as a screensaver has it (Gpu2d.setWindowOverAll): in front,
 * always on top, fullscreen and with no pointer; off gives everything back as it was: windowed or
 * maximized, minimized if it was, in its place among the other windows, and the app that was in
 * front in front again. Headless it only keeps the flag. Platform reason: the order of the windows
 * and the app in front are the OS's. */
static int g_g2d_over_all = 0, g_g2d_over_was_fullscreen = 0;
#ifdef _WIN32
static HWND g_g2d_over_front = NULL, g_g2d_over_above = NULL;
static int g_g2d_over_was_minimized = 0;
/* The nearest window of another app that can be seen above `window` and is not always on top; NULL
 * when there is none. The one right above it is often a hidden one of its own (an input method's),
 * which goes wherever `window` goes. */
static HWND rae_g2d_windows_above(HWND window) {
    DWORD own = GetCurrentProcessId();
    for (HWND above = GetWindow(window, GW_HWNDPREV); above; above = GetWindow(above, GW_HWNDPREV)) {
        DWORD process = 0;
        GetWindowThreadProcessId(above, &process);
        if (process != own && IsWindowVisible(above) && !IsIconic(above) && !(GetWindowLongPtrW(above, GWL_EXSTYLE) & WS_EX_TOPMOST)) return above;
    }
    return NULL;
}
static HWND rae_g2d_windows_handle(void) {
    return (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(g_sdl_win), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
}
#endif
void rae_ext_Gpu2d_setWindowOverAll(rae_Bool on) {
    if ((on ? 1 : 0) == g_g2d_over_all) return;
    g_g2d_over_all = on ? 1 : 0;
    if (!g_sdl_win || rae_g2d_headless_requested()) return;
    if (on) {
        g_g2d_over_was_fullscreen = rae_ext_Gpu2d_isWindowFullscreen() ? 1 : 0;
#ifdef _WIN32
        HWND window = rae_g2d_windows_handle();
        g_g2d_over_front = GetForegroundWindow();
        g_g2d_over_above = rae_g2d_windows_above(window);
        g_g2d_over_was_minimized = IsIconic(window) ? 1 : 0;
        if (g_g2d_over_was_minimized) { SDL_RestoreWindow(g_sdl_win); SDL_SyncWindow(g_sdl_win); }
#elif defined(__APPLE__) && TARGET_OS_OSX
        rae_front_app_remember();
#endif
        SDL_SetWindowAlwaysOnTop(g_sdl_win, true);
        SDL_RaiseWindow(g_sdl_win);
        rae_ext_Gpu2d_setWindowFullscreen(1);
        SDL_HideCursor();
        return;
    }
    SDL_ShowCursor();
    if (!g_g2d_over_was_fullscreen) rae_ext_Gpu2d_setWindowFullscreen(0);
    SDL_SetWindowAlwaysOnTop(g_sdl_win, false);
#ifdef _WIN32
    HWND window = rae_g2d_windows_handle();
    if (g_g2d_over_was_minimized) {
        SDL_MinimizeWindow(g_sdl_win);
    } else if (g_g2d_over_front && g_g2d_over_front != window) {
        /* under the window it was under, placed by hand: the app in front may never have lost the
         * keyboard, and then making it the one in front again raises nothing. A window that is
         * always on top would make this one so too. NOOWNERZORDER: without it the hidden windows this
         * one owns (an input method's) stay above, and Windows leaves it there, saying it worked. */
        HWND above = g_g2d_over_above && IsWindow(g_g2d_over_above) ? g_g2d_over_above : g_g2d_over_front;
        if (IsWindow(above) && !(GetWindowLongPtrW(above, GWL_EXSTYLE) & WS_EX_TOPMOST))
            SetWindowPos(window, above, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
    if (g_g2d_over_front && g_g2d_over_front != window && IsWindow(g_g2d_over_front)) SetForegroundWindow(g_g2d_over_front);
#elif defined(__APPLE__) && TARGET_OS_OSX
    rae_front_app_restore();
#endif
}
rae_Bool rae_ext_Gpu2d_isWindowOverAll(void) { return (rae_Bool)g_g2d_over_all; }

/* Seconds since the last key, click or pointer move anywhere on the computer, whichever app had it
 * (Gpu2d.systemIdleSeconds); -1 where it is not known (a phone, Linux, headless).
 * Platform reason: another app's input is only the OS's to count. */
float rae_ext_Gpu2d_systemIdleSeconds(void) {
    if (rae_g2d_headless_requested()) return -1.0f;
#ifdef _WIN32
    LASTINPUTINFO last; memset(&last, 0, sizeof(last));
    last.cbSize = sizeof(last);
    if (!GetLastInputInfo(&last)) return -1.0f;
    return (float)(GetTickCount() - last.dwTime) / 1000.0f;
#elif defined(__APPLE__) && TARGET_OS_OSX
    /* kCGEventSourceStateHIDSystemState, kCGAnyInputEventType */
    extern double CGEventSourceSecondsSinceLastEventType(int32_t state, uint32_t type);
    return (float)CGEventSourceSecondsSinceLastEventType(1, 0xFFFFFFFFu);
#else
    return -1.0f;
#endif
}

/* Another app has the whole screen (a film, a game, a presentation), or nobody is there to see it
 * (locked, another user's session): Gpu2d.screenTaken. Windows only; false elsewhere.
 * Platform reason: a system call. */
rae_Bool rae_ext_Gpu2d_screenTaken(void) {
#ifdef _WIN32
    QUERY_USER_NOTIFICATION_STATE state;
    if (SUCCEEDED(SHQueryUserNotificationState(&state)))
        return state == QUNS_NOT_PRESENT || state == QUNS_BUSY || state == QUNS_RUNNING_D3D_FULL_SCREEN || state == QUNS_PRESENTATION_MODE;
#endif
    return 0;
}
int64_t rae_ext_Gpu2d_windowPositionX(void) {
    int x = 0, y = 0;
    if (g_sdl_win) SDL_GetWindowPosition(g_sdl_win, &x, &y);
    (void)y;
    return (int64_t)x;
}
int64_t rae_ext_Gpu2d_windowPositionY(void) {
    int x = 0, y = 0;
    if (g_sdl_win) SDL_GetWindowPosition(g_sdl_win, &x, &y);
    (void)x;
    return (int64_t)y;
}
/* True once per OS resize (edge-triggered): returns the pending flag and
 * clears it, so the app rebuilds its layout extent for the new window. */
rae_Bool rae_ext_Gpu2d_windowResized(void) {
    rae_Bool r = (rae_Bool)g_g2d_win_resized;
    g_g2d_win_resized = 0;
    return r;
}

/* One-shot, same contract as windowResized: reading it clears it. */
rae_Bool rae_ext_Gpu2d_windowMoved(void) {
    int v = g_g2d_win_moved;
    g_g2d_win_moved = 0;
    return v ? 1 : 0;
}

/* Coordinate system (#112). */
void rae_ext_Gpu2d_setDesignResolution(float w, float h, int64_t fit){
    g_g2d_design_w = w; g_g2d_design_h = h; g_g2d_fit_mode = (int)fit;
}
float rae_ext_Gpu2d_designWidth(void){ return (g_g2d_design_w > 0.0) ? g_g2d_design_w : (double)g_sdl_w; }
float rae_ext_Gpu2d_designHeight(void){ return (g_g2d_design_h > 0.0) ? g_g2d_design_h : (double)g_sdl_h; }
/* Set the render scale cap (0: none). Before the window, it is the size the surface is first
 * made; after, the surface is made again at once and the app sees windowResized(). */
void rae_ext_Gpu2d_setRenderScaleCap(float cap){
    g_g2d_render_scale_cap = cap > 0.0f ? cap : 0.0f;
    if (!g_sdl_win || !g_g2d_surface) return;
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(g_sdl_win, &pw, &ph);
    rae_g2d_cap_pixels(&pw, &ph);
    if (pw != g_sdl_w || ph != g_sdl_h) {
        rae_g2d_configure(pw, ph);
        g_g2d_win_resized = 1;
    }
}

float rae_ext_Gpu2d_renderScaleCap(void){ return g_g2d_render_scale_cap; }

/* The frame rate (Gpu2d.setMaxFrameRate, docs/gpu2d-quality.md): the app's cap, 0 for the
 * screen's fastest. On iOS the display link's rate is set at once (and kept when the link is made
 * again around a configure); on Android the activity asks for the display mode of that rate
 * (RaeActivity.preferFrameRate: the window's preferredDisplayModeId and the surface's frame rate);
 * without the link, and elsewhere, the frame pacer holds a cap below the screen's rate
 * (rae_ext_Gpu2d_frameRateCap). */
static int64_t g_g2d_max_frame_rate = 0;

#ifdef __ANDROID__
/* RaeActivity's static `name` with `signature`, called with one int (a void method) or none (an
 * int one); -1 when there is no activity or method (an app without RaeActivity) */
static int rae_g2d_activity_int_call(const char* name, const char* signature, int argument, int hasArgument){
    JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
    jobject activity = (jobject)SDL_GetAndroidActivity();
    int result = -1;
    if (!env || !activity) return -1;
    jclass activityClass = (*env)->GetObjectClass(env, activity);
    jmethodID method = (*env)->GetStaticMethodID(env, activityClass, name, signature);
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); method = NULL; }
    if (method) {
        if (hasArgument) {
            (*env)->CallStaticVoidMethod(env, activityClass, method, (jint)argument);
            result = 0;
        } else {
            result = (int)(*env)->CallStaticIntMethod(env, activityClass, method);
        }
        if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); result = -1; }
    }
    (*env)->DeleteLocalRef(env, activityClass);
    (*env)->DeleteLocalRef(env, activity);
    return result;
}

/* The fastest mode's rate, asked once (RaeActivity.fastestRefreshRate; 0: not asked yet) */
static int64_t g_g2d_android_fastest_rate = 0;
#endif

void rae_ext_Gpu2d_setMaxFrameRate(int64_t fps){
    g_g2d_max_frame_rate = fps > 0 ? fps : 0;
#if defined(__APPLE__) && TARGET_OS_IOS && defined(__arm64__)
    rae_g2d_display_link_set_cap((long)g_g2d_max_frame_rate);
#endif
#ifdef __ANDROID__
    rae_g2d_activity_int_call("preferFrameRate", "(I)V", (int)g_g2d_max_frame_rate, 1);
#endif
}

/* The screen's fastest rate: UIScreen.maximumFramesPerSecond on iOS, the display mode's refresh
 * rate elsewhere; 60 when it is not known */
int64_t rae_ext_Gpu2d_maxDisplayFrameRate(void){
#if defined(__APPLE__) && TARGET_OS_IOS && defined(__arm64__)
    return (int64_t)rae_g2d_screen_fastest();
#else
#ifdef __ANDROID__
    /* the fastest mode of the screen's size, not only the current one (which is 60 until the app
     * asks for more) */
    if (g_g2d_android_fastest_rate == 0) {
        int fastest = rae_g2d_activity_int_call("fastestRefreshRate", "()I", 0, 0);
        g_g2d_android_fastest_rate = fastest > 1 ? fastest : -1;
    }
    if (g_g2d_android_fastest_rate > 1) return g_g2d_android_fastest_rate;
#endif
    SDL_DisplayID display = g_sdl_win ? SDL_GetDisplayForWindow(g_sdl_win) : SDL_GetPrimaryDisplay();
    const SDL_DisplayMode* mode = display ? SDL_GetCurrentDisplayMode(display) : NULL;
    if (mode && mode->refresh_rate > 1.0f) return (int64_t)(mode->refresh_rate + 0.5f);
    return 60;
#endif
}

/* The rate the frame pacer holds (0: none): the app's cap where it is below the screen's fastest
 * and no display link already holds it */
int64_t rae_ext_Gpu2d_frameRateCap(void){
    if (g_g2d_max_frame_rate <= 0) return 0;
    if (g_g2d_max_frame_rate >= rae_ext_Gpu2d_maxDisplayFrameRate()) return 0;
#if defined(__APPLE__) && TARGET_OS_IOS && defined(__arm64__)
    if (g_g2d_display_link) return 0;
#endif
    return g_g2d_max_frame_rate;
}

float rae_ext_Gpu2d_dpr(void){
#if defined(__ANDROID__) || defined(_WIN32)
    /* SDL's window units are physical pixels on Android and Windows, so the ratio below is
     * always 1, and a UI laid out in points came out at a third of its size. The
     * screen's density is the display scale there. */
    float density = g_sdl_win ? SDL_GetWindowDisplayScale(g_sdl_win) : 0.0f;
#ifdef __ANDROID__
    /* (under the render scale cap: the capped ratio, the surface's size over the window's. On
     * Windows the surface is always the window's pixels, rae_g2d_cap_pixels) */
    if (density > 0.0f && g_g2d_render_scale_cap > 0.0f && density > g_g2d_render_scale_cap) return g_g2d_render_scale_cap;
#endif
    if (density > 0.0f) return density;
#endif
    int lw = 0, lh = 0; if (g_sdl_win) SDL_GetWindowSize(g_sdl_win, &lw, &lh);
    (void)lh; return (lw > 0) ? (double)g_sdl_w / (double)lw : 1.0;
}
