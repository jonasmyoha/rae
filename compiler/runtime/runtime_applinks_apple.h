/* A link that opens the app on iOS, for lib/AppLinks.
 *
 * Platform reason: UIKit hands a link to the scene delegate, and only there.
 * SDL's delegate has no scene:continueUserActivity: (a universal link while
 * the app runs), and at launch it passes links on as drop events before the
 * event queue exists, where they are lost. So this header adds that method
 * to SDL's delegate and wraps the other two: each only reads the URLs out and
 * pushes them (rae_app_links_push). A universal link is an NSUserActivity
 * with a webpageURL; a custom scheme is a UIOpenURLContext with a URL.
 *
 * On macOS a link comes as the GURL Apple Event (kInternetEventClass,
 * kAEGetURL), to the app whose Info.plist lists the link's scheme
 * (CFBundleURLTypes; tools/macos/make-app.sh makes such a bundle): this header
 * registers a handler for it when the program loads and again when the app has
 * finished launching (AppKit may install its own then), and pushes the URL. A
 * program with SDL's window gets SDL's handler instead once launched (it
 * installs one in applicationDidFinishLaunching), which sends the URL as a
 * file drop with no window: runtime_gpu2d_drops.c hands such a "file" that is a
 * link (a scheme, ://, not file://) to the same queue.
 *
 * Header-only: included (`cheader`) by a program whose Rae imports
 * lib/AppLinks. Written through the Objective-C runtime, because this header
 * is C. Empty off iOS and macOS. */
#ifndef RAE_RUNTIME_APPLINKS_APPLE_H
#define RAE_RUNTIME_APPLINKS_APPLE_H

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && TARGET_OS_IPHONE
#include <objc/message.h>
#include <objc/runtime.h>

void rae_app_links_push(const char* url);
void rae_ext_EventLoop_wake(void);

static IMP rae_app_links_sdl_will_connect = NULL;
static IMP rae_app_links_sdl_open_urls = NULL;

static void* rae_app_links_send(void* object, const char* selector) {
  return ((void* (*)(void*, SEL))objc_msgSend)(object, sel_registerName(selector));
}

static void rae_app_links_push_url(void* url) {
  if (!url) return;
  void* text = rae_app_links_send(url, "absoluteString");
  const char* utf8 = text ? (const char*)rae_app_links_send(text, "UTF8String") : NULL;
  if (utf8) rae_app_links_push(utf8);
}

/* Each object of the set, by its URL property `urlSelector` */
static void rae_app_links_push_set(void* set, const char* urlSelector) {
  if (!set) return;
  void* items = rae_app_links_send(set, "allObjects");
  unsigned long count = ((unsigned long (*)(void*, SEL))objc_msgSend)(items, sel_registerName("count"));
  for (unsigned long i = 0; i < count; i++) {
    void* item = ((void* (*)(void*, SEL, unsigned long))objc_msgSend)(items, sel_registerName("objectAtIndex:"), i);
    rae_app_links_push_url(rae_app_links_send(item, urlSelector));
  }
}

/* The links that launched the app. Its main has not started: no wake. */
static void rae_app_links_will_connect(void* self, SEL cmd, void* scene, void* session, void* options) {
  rae_app_links_push_set(rae_app_links_send(options, "userActivities"), "webpageURL");
  rae_app_links_push_set(rae_app_links_send(options, "URLContexts"), "URL");
  ((void (*)(void*, SEL, void*, void*, void*))rae_app_links_sdl_will_connect)(self, cmd, scene, session, options);
}

/* A custom scheme link while the app runs */
static void rae_app_links_open_urls(void* self, SEL cmd, void* scene, void* contexts) {
  rae_app_links_push_set(contexts, "URL");
  rae_ext_EventLoop_wake();
  ((void (*)(void*, SEL, void*, void*))rae_app_links_sdl_open_urls)(self, cmd, scene, contexts);
}

/* A universal link while the app runs */
static void rae_app_links_continue_activity(void* self, SEL cmd, void* scene, void* activity) {
  (void)self; (void)cmd; (void)scene;
  rae_app_links_push_url(rae_app_links_send(activity, "webpageURL"));
  rae_ext_EventLoop_wake();
}

__attribute__((constructor)) static void rae_app_links_install(void) {
  Class delegate = objc_getClass("SDLUIKitSceneDelegate");
  if (!delegate) return;
  Method willConnect = class_getInstanceMethod(delegate, sel_registerName("scene:willConnectToSession:options:"));
  Method openUrls = class_getInstanceMethod(delegate, sel_registerName("scene:openURLContexts:"));
  if (!willConnect || !openUrls) return;
  rae_app_links_sdl_will_connect = method_setImplementation(willConnect, (IMP)rae_app_links_will_connect);
  rae_app_links_sdl_open_urls = method_setImplementation(openUrls, (IMP)rae_app_links_open_urls);
  class_addMethod(delegate, sel_registerName("scene:continueUserActivity:"),
                  (IMP)rae_app_links_continue_activity, "v@:@@");
}
#elif defined(__APPLE__) && TARGET_OS_OSX
#include <objc/message.h>
#include <objc/runtime.h>

void rae_app_links_push(const char* url);
void rae_ext_EventLoop_wake(void);

static void* rae_app_links_handler = NULL;

static void* rae_app_links_mac_send(void* object, const char* selector) {
  return ((void* (*)(void*, SEL))objc_msgSend)(object, sel_registerName(selector));
}

/* The GURL event: its direct object ('----') is the URL as text */
static void rae_app_links_get_url(void* self, SEL cmd, void* event, void* reply) {
  (void)self; (void)cmd; (void)reply;
  void* descriptor = ((void* (*)(void*, SEL, unsigned int))objc_msgSend)(
      event, sel_registerName("paramDescriptorForKeyword:"), (unsigned int)0x2D2D2D2D);
  void* text = descriptor ? rae_app_links_mac_send(descriptor, "stringValue") : NULL;
  const char* utf8 = text ? (const char*)rae_app_links_mac_send(text, "UTF8String") : NULL;
  if (utf8) {
    rae_app_links_push(utf8);
    rae_ext_EventLoop_wake();
  }
}

/* The handler for GURL ('GURL', 'GURL') on the shared Apple Event manager */
static void rae_app_links_mac_register(void) {
  Class managerClass = objc_getClass("NSAppleEventManager");
  if (!managerClass || !rae_app_links_handler) return;
  void* manager = rae_app_links_mac_send((void*)managerClass, "sharedAppleEventManager");
  ((void (*)(void*, SEL, void*, SEL, unsigned int, unsigned int))objc_msgSend)(
      manager, sel_registerName("setEventHandler:andSelector:forEventClass:andEventID:"), rae_app_links_handler,
      sel_registerName("handleGetURLEvent:withReplyEvent:"), (unsigned int)0x4755524C, (unsigned int)0x4755524C);
}

static void rae_app_links_launched(void* self, SEL cmd, void* notification) {
  (void)self; (void)cmd; (void)notification;
  rae_app_links_mac_register();
}

__attribute__((constructor)) static void rae_app_links_install(void) {
  Class base = objc_getClass("NSObject");
  if (!base || !objc_getClass("NSAppleEventManager")) return;
  /* the program's C is several files, each with this constructor: the first one installs it */
  if (objc_getClass("RaeAppLinksHandler")) return;
  Class handlerClass = objc_allocateClassPair(base, "RaeAppLinksHandler", 0);
  {
    class_addMethod(handlerClass, sel_registerName("handleGetURLEvent:withReplyEvent:"), (IMP)rae_app_links_get_url, "v@:@@");
    class_addMethod(handlerClass, sel_registerName("appLaunched:"), (IMP)rae_app_links_launched, "v@:@");
    objc_registerClassPair(handlerClass);
  }
  rae_app_links_handler = rae_app_links_mac_send(rae_app_links_mac_send((void*)handlerClass, "alloc"), "init");
  rae_app_links_mac_register();
  /* once launched (and while launching): again, over any handler AppKit installed */
  void* center = rae_app_links_mac_send((void*)objc_getClass("NSNotificationCenter"), "defaultCenter");
  const char* names[2] = {"NSApplicationWillFinishLaunchingNotification", "NSApplicationDidFinishLaunchingNotification"};
  for (int i = 0; i < 2; i++) {
    void* name = ((void* (*)(void*, SEL, const char*))objc_msgSend)(
        (void*)objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), names[i]);
    ((void (*)(void*, SEL, void*, SEL, void*, void*))objc_msgSend)(
        center, sel_registerName("addObserver:selector:name:object:"), rae_app_links_handler,
        sel_registerName("appLaunched:"), name, NULL);
  }
}
#endif /* iOS, macOS */

#endif
