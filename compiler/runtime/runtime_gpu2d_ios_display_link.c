/* iOS frame pacing: the window's drawables come from a CAMetalDisplayLink
 * (iOS 17), which sets the frame rate and the frame latency of the layer
 * (docs/ui-animation-design.md section 10, "A CAMetalDisplayLink holds
 * 120 Hz"). Without it iOS keeps a longer latency for the layer in some
 * animations (a frame shown about 23 ms after it is handed over), and the
 * layer's 3 drawables then give 80-90 frames a second on a 120 Hz screen.
 *
 * Platform reason: wgpu-native takes its drawable with -[CAMetalLayer
 * nextDrawable] and has no way to be handed one, so the one layer SDL made
 * gets a runtime subclass whose nextDrawable returns the display link's
 * drawable (the per-object technique key-value observing uses; no system
 * class is changed). The link is the delegate's to feed: its update callback
 * keeps the drawable it hands out until nextDrawable takes it.
 *
 * - wgpuSurfaceConfigure aborts while a display link is attached to the
 *   layer, so the link stops before every configure and starts after it.
 * - A drawable no frame takes is given back. After 6 such updates in a row
 *   the link pauses, so an app that is not drawing is not woken 120 times a
 *   second; the next nextDrawable starts it again.
 * - nextDrawable waits for the link's update by running the run loop (the
 *   link is on this thread's run loop, the render thread's), at most 34 ms,
 *   and then answers nil (wgpu: a Timeout status, the frame skipped). It
 *   never asks the layer itself while the link is attached: that raised an
 *   Objective-C exception inside wgpu's acquire whenever a slow frame missed
 *   the wait, which wgpu cannot unwind through, and the app aborted.
 * - An app slower than the screen (a 3D game at 30 fps on a 60 Hz link) keeps
 *   the link: its updates come only as fast as the app takes drawables
 *   (measured on an iPhone 15 Pro, iOS 27.2.1: none let go unused at 30 or
 *   60). It once stopped the link for good when the app asked for drawables
 *   on average more than 1.6 screen intervals apart, and took the layer's own
 *   nextDrawable from then on; on iOS 27.2.1 the screen then showed every
 *   other frame black, at the app's rate, until the app went to the
 *   background and back (a game falling to 30 fps for a moment, 2026-12-05).
 *   RAE_METAL_DISPLAY_LINK=giveup still does so, for comparisons.
 * - Every 5 s the log counts the updates, the drawables drawn and let go, and
 *   the waits that ended with none.
 * - RAE_METAL_DISPLAY_LINK=0 turns it off, for comparisons (=keep, the old
 *   word for never stopping it for a slow app, is the default now).
 * - An app built with RAE_IOS_DISPLAY_LINK=0 (tools/ios/gen-ios.sh: its
 *   Info.plist's RaeMetalDisplayLink false) has none, however it is launched;
 *   RAE_METAL_DISPLAY_LINK=1 or =keep turns it on there, to try it. */
#if defined(__APPLE__) && TARGET_OS_IOS && defined(__arm64__)
#include <CoreFoundation/CoreFoundation.h>
#include <objc/message.h>
#include <objc/runtime.h>

typedef struct { float minimum, maximum, preferred; } RaeDisplayLinkRange;

static void* g_g2d_display_link = NULL;
static void* g_g2d_display_link_drawable = NULL;
/* when the kept drawable is shown (its update's targetPresentationTimestamp, host time in s), and
 * that of the last drawable handed out, on nowNs's clock (rae_ext_Gpu2d_presentTargetNs) */
static double g_g2d_display_link_drawable_target = 0.0;
static int64_t g_g2d_present_target_ns = 0;
static int g_g2d_display_link_unused = 0;
/* For the slow-app check: the screen's interval (s), the last request's time,
 * the requests and their summed gaps since the last check, and whether the
 * link has been given up for good */
static double g_g2d_display_link_interval = 1.0 / 60.0;
static double g_g2d_display_link_last_request = 0.0;
static int g_g2d_display_link_requests = 0;
static double g_g2d_display_link_gaps = 0.0;
static int g_g2d_display_link_given_up = 0;
static IMP g_g2d_layer_next_drawable = NULL;
/* The app's frame rate cap (Gpu2d.setMaxFrameRate; 0: the screen's fastest) */
static long g_g2d_display_link_cap = 0;
/* Counted for the log, every 5 s while the link runs: its updates, the drawables the app took,
 * those let go unused, and the app's waits that ended with none */
static int g_g2d_link_updates = 0, g_g2d_link_taken = 0, g_g2d_link_dropped = 0, g_g2d_link_timeouts = 0;
static double g_g2d_link_counted_at = 0.0;

static void* rae_g2d_send(void* target, const char* selector) {
    return ((void* (*)(void*, SEL))objc_msgSend)(target, sel_registerName(selector));
}

static void rae_g2d_display_link_drop_drawable(void) {
    if (g_g2d_display_link_drawable) rae_g2d_send(g_g2d_display_link_drawable, "release");
    g_g2d_display_link_drawable = NULL;
}

/* -[RaeDisplayLinkDelegate metalDisplayLink:needsUpdate:] */
static void rae_g2d_display_link_update(void* self, SEL cmd, void* link, void* update) {
    (void)self; (void)cmd;
    g_g2d_link_updates++;
    if (g_g2d_display_link_drawable) {
        g_g2d_link_dropped++;
        rae_g2d_display_link_drop_drawable();
        g_g2d_display_link_unused++;
        if (g_g2d_display_link_unused >= 6) {
            ((void (*)(void*, SEL, signed char))objc_msgSend)(link, sel_registerName("setPaused:"), 1);
            return;
        }
    } else {
        g_g2d_display_link_unused = 0;
    }
    void* drawable = rae_g2d_send(update, "drawable");
    if (drawable) {
        g_g2d_display_link_drawable = rae_g2d_send(drawable, "retain");
        g_g2d_display_link_drawable_target =
            ((double (*)(void*, SEL))objc_msgSend)(update, sel_registerName("targetPresentationTimestamp"));
    }
}

static void rae_g2d_display_link_stop(void);

/* Has the app, over the last window of running updates, taken too few of the
 * link's drawables to gain by it? */
static int rae_g2d_display_link_app_is_slow(void) {
    const char* setting = getenv("RAE_METAL_DISPLAY_LINK");
    if (!setting || strcmp(setting, "giveup") != 0) return 0;
    double now = CFAbsoluteTimeGetCurrent();
    double gap = now - g_g2d_display_link_last_request;
    g_g2d_display_link_last_request = now;
    if (gap <= 0.0 || gap > 0.1) return 0;
    g_g2d_display_link_requests++;
    g_g2d_display_link_gaps += gap;
    if (g_g2d_display_link_requests < 120) return 0;
    int slow = g_g2d_display_link_gaps / g_g2d_display_link_requests > 1.6 * g_g2d_display_link_interval;
    g_g2d_display_link_requests = 0;
    g_g2d_display_link_gaps = 0.0;
    return slow;
}

/* One request of the app's counted, and every 5 s the counts said and begun again */
static void rae_g2d_display_link_count(int took) {
    if (took) g_g2d_link_taken++; else g_g2d_link_timeouts++;
    double now = CFAbsoluteTimeGetCurrent();
    if (g_g2d_link_counted_at == 0.0) g_g2d_link_counted_at = now;
    if (now - g_g2d_link_counted_at < 5.0) return;
    fprintf(stderr, "[display link] %.1f s at %.0f Hz: %d updates, %d drawables drawn, %d let go unused, %d waits with none\n",
            now - g_g2d_link_counted_at, 1.0 / g_g2d_display_link_interval,
            g_g2d_link_updates, g_g2d_link_taken, g_g2d_link_dropped, g_g2d_link_timeouts);
    g_g2d_link_updates = g_g2d_link_taken = g_g2d_link_dropped = g_g2d_link_timeouts = 0;
    g_g2d_link_counted_at = now;
}

/* -[RaeLinkedMetalLayer nextDrawable] */
static void* rae_g2d_linked_next_drawable(void* self, SEL cmd) {
    if (g_g2d_display_link && rae_g2d_display_link_app_is_slow()) {
        rae_g2d_display_link_stop();
        g_g2d_display_link_given_up = 1;
        fprintf(stderr, "[display link] the app is slower than the screen: drawables from the layer from now on\n");
    }
    if (g_g2d_display_link) {
        if (((signed char (*)(void*, SEL))objc_msgSend)(g_g2d_display_link, sel_registerName("isPaused"))) {
            g_g2d_display_link_unused = 0;
            ((void (*)(void*, SEL, signed char))objc_msgSend)(g_g2d_display_link, sel_registerName("setPaused:"), 0);
        }
        for (int i = 0; i < 34 && !g_g2d_display_link_drawable; i++) {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.001, true);
        }
        void* drawable = g_g2d_display_link_drawable;
        g_g2d_display_link_drawable = NULL;
        rae_g2d_display_link_count(drawable != NULL);
        if (drawable) {
            /* host time (CLOCK_UPTIME_RAW) to nowNs's clock, the two read together */
            int64_t offset = rae_ext_nowNs() - (int64_t)clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            g_g2d_present_target_ns = (int64_t)(g_g2d_display_link_drawable_target * 1e9) + offset;
            return rae_g2d_send(drawable, "autorelease");
        }
        /* never the layer's own while the link is attached */
        return NULL;
    }
    return ((void* (*)(void*, SEL))g_g2d_layer_next_drawable)(self, cmd);
}

/* Before wgpuSurfaceConfigure */
static void rae_g2d_display_link_stop(void) {
    if (!g_g2d_display_link) return;
    rae_g2d_send(g_g2d_display_link, "invalidate");
    rae_g2d_send(g_g2d_display_link, "release");
    g_g2d_display_link = NULL;
    rae_g2d_display_link_drop_drawable();
}

/* The screen's fastest rate (UIScreen.maximumFramesPerSecond: 120 on ProMotion, 60 elsewhere) */
static long rae_g2d_screen_fastest(void) {
    void* screen = rae_g2d_send((void*)objc_getClass("UIScreen"), "mainScreen");
    long fastest = ((long (*)(void*, SEL))objc_msgSend)(screen, sel_registerName("maximumFramesPerSecond"));
    return fastest > 0 ? fastest : 60;
}

/* The link's rate: the app's cap, else the screen's fastest (at most that). Without the app's
 * Info.plist key (RAE_IOS_HIGH_REFRESH=1) iOS holds 60 whatever is asked. */
static void rae_g2d_display_link_apply_rate(void* link) {
    long fastest = rae_g2d_screen_fastest();
    long wanted = g_g2d_display_link_cap > 0 && g_g2d_display_link_cap < fastest ? g_g2d_display_link_cap : fastest;
    float rate = (float)wanted;
    g_g2d_display_link_interval = 1.0 / rate;
    RaeDisplayLinkRange range = { rate, rate, rate };
    ((void (*)(void*, SEL, RaeDisplayLinkRange))objc_msgSend)(link, sel_registerName("setPreferredFrameRateRange:"), range);
}

/* Gpu2d.setMaxFrameRate: kept for the next link, and set on the running one at once */
static void rae_g2d_display_link_set_cap(long fps) {
    g_g2d_display_link_cap = fps;
    g_g2d_display_link_requests = 0;
    g_g2d_display_link_gaps = 0.0;
    if (g_g2d_display_link) rae_g2d_display_link_apply_rate(g_g2d_display_link);
}

/* Was the app built without the link (RAE_IOS_DISPLAY_LINK=0: Info.plist's
 * RaeMetalDisplayLink false)? Said once */
static int rae_g2d_display_link_app_off(void) {
    static int known = -1;
    if (known < 0) {
        CFBundleRef bundle = CFBundleGetMainBundle();
        CFTypeRef value = bundle ? CFBundleGetValueForInfoDictionaryKey(bundle, CFSTR("RaeMetalDisplayLink")) : NULL;
        known = value && CFGetTypeID(value) == CFBooleanGetTypeID() && !CFBooleanGetValue((CFBooleanRef)value) ? 1 : 0;
        if (known) fprintf(stderr, "[display link] none: the app is built without it (RAE_IOS_DISPLAY_LINK=0)\n");
    }
    return known;
}

/* After wgpuSurfaceConfigure: give the layer its subclass once, and a new link */
static void rae_g2d_display_link_start(void* layer) {
    const char* setting = getenv("RAE_METAL_DISPLAY_LINK");
    if (!layer || (setting && strcmp(setting, "0") == 0) || g_g2d_display_link_given_up) return;
    int asked_on = setting && (strcmp(setting, "1") == 0 || strcmp(setting, "keep") == 0);
    if (!asked_on && rae_g2d_display_link_app_off()) return;
    Class linkClass = objc_getClass("CAMetalDisplayLink");
    if (!linkClass) return;
    static Class delegateClass = NULL;
    static void* delegate = NULL;
    if (!delegateClass) {
        delegateClass = objc_allocateClassPair(objc_getClass("NSObject"), "RaeDisplayLinkDelegate", 0);
        class_addMethod(delegateClass, sel_registerName("metalDisplayLink:needsUpdate:"), (IMP)rae_g2d_display_link_update, "v@:@@");
        objc_registerClassPair(delegateClass);
        delegate = rae_g2d_send(rae_g2d_send((void*)delegateClass, "alloc"), "init");
    }
    Class layerClass = object_getClass((id)layer);
    if (strcmp(class_getName(layerClass), "RaeLinkedMetalLayer") != 0) {
        Class linked = objc_getClass("RaeLinkedMetalLayer");
        if (!linked) {
            linked = objc_allocateClassPair(layerClass, "RaeLinkedMetalLayer", 0);
            Method next = class_getInstanceMethod(layerClass, sel_registerName("nextDrawable"));
            class_addMethod(linked, sel_registerName("nextDrawable"), (IMP)rae_g2d_linked_next_drawable, method_getTypeEncoding(next));
            objc_registerClassPair(linked);
            g_g2d_layer_next_drawable = method_getImplementation(next);
        }
        object_setClass((id)layer, linked);
    }
    void* link = rae_g2d_send((void*)linkClass, "alloc");
    link = ((void* (*)(void*, SEL, void*))objc_msgSend)(link, sel_registerName("initWithMetalLayer:"), layer);
    if (!link) return;
    ((void (*)(void*, SEL, void*))objc_msgSend)(link, sel_registerName("setDelegate:"), delegate);
    rae_g2d_display_link_apply_rate(link);
    ((void (*)(void*, SEL, float))objc_msgSend)(link, sel_registerName("setPreferredFrameLatency:"), 1.0f);
    void* runLoop = rae_g2d_send((void*)objc_getClass("NSRunLoop"), "currentRunLoop");
    ((void (*)(void*, SEL, void*, const void*))objc_msgSend)(link, sel_registerName("addToRunLoop:forMode:"), runLoop, CFSTR("kCFRunLoopDefaultMode"));
    g_g2d_display_link = link;
}
#endif

/* The time the last drawable the display link handed out is shown (its target presentation
 * time, on nowNs's clock), for the frame pacer's "presented" mark (lib/gpu/FramePacer); 0 where
 * there is no display link, or it handed none out */
int64_t rae_ext_Gpu2d_presentTargetNs(void) {
#if defined(__APPLE__) && TARGET_OS_IOS && defined(__arm64__)
    return g_g2d_display_link ? g_g2d_present_target_ns : 0;
#else
    return 0;
#endif
}
