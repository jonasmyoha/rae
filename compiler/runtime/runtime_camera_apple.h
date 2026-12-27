/* The camera, for lib/Camera: its access (AVCaptureDevice's authorization) and a QR code scanner
 * (an AVCaptureSession with the default video camera, an AVCaptureMetadataOutput that reads QR
 * codes, and its AVCaptureVideoPreviewLayer over the program's window), on iOS and macOS.
 *
 * Platform reason: AVFoundation, through the Objective-C runtime (this header is C), and its
 * delegate and completion block, the only way it answers. Each rae_ext_Camera_* function makes
 * one call (or reads what a callback recorded); the callbacks only record (the access answered, a
 * code read) and wake the frame loop (rae_ext_EventLoop_wake); what an answer means is Rae's.
 *
 * The preview is a sublayer of the window's own layer (rae_gpu2d_host_layer: the layer the
 * program's frames are shown in), placed at a rectangle in points from the window's top left;
 * the program leaves that rectangle for it in its layout. The session starts and stops on a
 * queue of its own (startRunning blocks); the codes arrive on the main queue, the frame loop's.
 *
 * On macOS the system ends a program that asks for the camera without NSCameraUsageDescription in
 * its Info.plist; the scanner then does not start (rae_ext_Camera_start answers 5). Empty off
 * Apple. Header-only: included (`cheader`) by a program whose Rae imports lib/Camera; the
 * compiler then links AVFoundation. */
#ifndef RAE_RUNTIME_CAMERA_APPLE_H
#define RAE_RUNTIME_CAMERA_APPLE_H

#include <stdint.h>
#include <string.h>

#if defined(__APPLE__) && !defined(__wasm__) && !defined(__EMSCRIPTEN__)
#include <TargetConditionals.h>
#include <CoreGraphics/CGGeometry.h>
#include <dispatch/dispatch.h>
#include <objc/message.h>
#include <objc/runtime.h>

void rae_ext_EventLoop_wake(void);
void* rae_gpu2d_host_layer(void);

/* AVFoundation's string constants */
extern void* AVMediaTypeVideo;
extern void* AVMetadataObjectTypeQRCode;
extern void* AVLayerVideoGravityResizeAspectFill;

static void* rae_camera_session = NULL;
static void* rae_camera_preview = NULL;
static void* rae_camera_delegate = NULL;
static dispatch_queue_t rae_camera_queue = NULL;
/* Every answer a callback recorded (the access, a code): the frame loop compares the count */
static volatile int64_t rae_camera_events = 0;
/* The newest code read and whether it was taken; at most 4095 bytes are kept */
static char rae_camera_code[4096];
static volatile int64_t rae_camera_code_length = 0;
static volatile int64_t rae_camera_code_fresh = 0;

#define RAE_CAMERA_MSG(ret, ...) ((ret(*)(__VA_ARGS__))objc_msgSend)

static void* rae_camera_string(const char* text) {
  return RAE_CAMERA_MSG(void*, void*, SEL, const char*)((void*)objc_getClass("NSString"),
                                                        sel_registerName("stringWithUTF8String:"), text);
}

static void rae_camera_did_output(void* self, SEL cmd, void* output, void* objects, void* connection) {
  (void)self; (void)cmd; (void)output; (void)connection;
  long count = RAE_CAMERA_MSG(long, void*, SEL)(objects, sel_registerName("count"));
  for (long i = 0; i < count; i++) {
    void* object = RAE_CAMERA_MSG(void*, void*, SEL, unsigned long)(objects, sel_registerName("objectAtIndex:"), (unsigned long)i);
    if (!RAE_CAMERA_MSG(signed char, void*, SEL, SEL)(object, sel_registerName("respondsToSelector:"), sel_registerName("stringValue"))) continue;
    void* value = RAE_CAMERA_MSG(void*, void*, SEL)(object, sel_registerName("stringValue"));
    if (!value) continue;
    const char* text = RAE_CAMERA_MSG(const char*, void*, SEL)(value, sel_registerName("UTF8String"));
    if (!text) continue;
    size_t length = strlen(text);
    if (length >= sizeof rae_camera_code) length = sizeof rae_camera_code - 1;
    /* the same code seen again (the camera reads it many times a second) is no new answer */
    if (rae_camera_code_length == (int64_t)length && memcmp(rae_camera_code, text, length) == 0) return;
    memcpy(rae_camera_code, text, length);
    rae_camera_code[length] = 0;
    rae_camera_code_length = (int64_t)length;
    rae_camera_code_fresh = 1;
    rae_camera_events++;
    rae_ext_EventLoop_wake();
    return;
  }
}

static void rae_camera_start_running(void* session) {
  RAE_CAMERA_MSG(void, void*, SEL)(session, sel_registerName("startRunning"));
}

static void rae_camera_stop_running(void* session) {
  RAE_CAMERA_MSG(void, void*, SEL)(session, sel_registerName("stopRunning"));
  RAE_CAMERA_MSG(void, void*, SEL)(session, sel_registerName("release"));
}

/* AVAuthorizationStatus for video: 0 not asked, 1 restricted, 2 denied, 3 allowed; -1 without a
 * camera API */
int64_t rae_ext_Camera_access(void) {
  Class device = objc_getClass("AVCaptureDevice");
  if (!device) return -1;
  return (int64_t)RAE_CAMERA_MSG(long, void*, SEL, void*)((void*)device, sel_registerName("authorizationStatusForMediaType:"), AVMediaTypeVideo);
}

/* Whether this program may ask: on macOS only with NSCameraUsageDescription in its Info.plist */
static int rae_camera_may_ask(void) {
#if TARGET_OS_OSX
  void* bundle = RAE_CAMERA_MSG(void*, void*, SEL)((void*)objc_getClass("NSBundle"), sel_registerName("mainBundle"));
  void* text = bundle ? RAE_CAMERA_MSG(void*, void*, SEL, void*)(bundle, sel_registerName("objectForInfoDictionaryKey:"),
                                                                rae_camera_string("NSCameraUsageDescription")) : NULL;
  return text != NULL;
#else
  return 1;
#endif
}

/* Ask the person for the camera (the answer arrives as an event); 0 when it cannot be asked */
int64_t rae_ext_Camera_askAccess(void) {
  Class device = objc_getClass("AVCaptureDevice");
  if (!device || !rae_camera_may_ask()) return 0;
  void (^answered)(signed char) = ^(signed char granted) {
    (void)granted;
    rae_camera_events++;
    rae_ext_EventLoop_wake();
  };
  RAE_CAMERA_MSG(void, void*, SEL, void*, void*)((void*)device, sel_registerName("requestAccessForMediaType:completionHandler:"),
                                                 AVMediaTypeVideo, (void*)answered);
  return 1;
}

int64_t rae_ext_Camera_events(void) { return rae_camera_events; }

/* Where the preview is, in points from the window's top left */
static void rae_camera_place(double x, double y, double width, double height) {
  if (!rae_camera_preview) return;
  void* host = RAE_CAMERA_MSG(void*, void*, SEL)(rae_camera_preview, sel_registerName("superlayer"));
  double top = y;
  if (host && !RAE_CAMERA_MSG(signed char, void*, SEL)(host, sel_registerName("isGeometryFlipped"))) {
#if TARGET_OS_OSX
    /* a macOS layer counts from the bottom */
#if defined(__x86_64__)
    /* a struct this big comes back through objc_msgSend_stret on x86-64 */
    CGRect bounds = ((CGRect(*)(void*, SEL))objc_msgSend_stret)(host, sel_registerName("bounds"));
#else
    CGRect bounds = RAE_CAMERA_MSG(CGRect, void*, SEL)(host, sel_registerName("bounds"));
#endif
    top = bounds.size.height - y - height;
#endif
  }
  CGRect frame = CGRectMake(x, top, width, height);
  RAE_CAMERA_MSG(void, void*, SEL)((void*)objc_getClass("CATransaction"), sel_registerName("begin"));
  RAE_CAMERA_MSG(void, void*, SEL, signed char)((void*)objc_getClass("CATransaction"), sel_registerName("setDisableActions:"), 1);
  RAE_CAMERA_MSG(void, void*, SEL, CGRect)(rae_camera_preview, sel_registerName("setFrame:"), frame);
  RAE_CAMERA_MSG(void, void*, SEL)((void*)objc_getClass("CATransaction"), sel_registerName("commit"));
}

/* Start reading QR codes, the preview at the rectangle. 0 started (or running already), 1 no
 * camera API, 2 not allowed, 3 no camera, 4 the camera could not be opened, 5 not allowed to ask
 * (macOS: no NSCameraUsageDescription), 6 no QR reading here, 7 no window to show it in */
int64_t rae_ext_Camera_start(double x, double y, double width, double height) {
  if (rae_camera_session) {
    rae_camera_place(x, y, width, height);
    return 0;
  }
  Class deviceClass = objc_getClass("AVCaptureDevice");
  Class outputClass = objc_getClass("AVCaptureMetadataOutput");
  if (!deviceClass || !objc_getClass("AVCaptureSession")) return 1;
  if (!rae_camera_may_ask()) return 5;
  if (rae_ext_Camera_access() != 3) return 2;
  if (!outputClass) return 6;
  void* host = rae_gpu2d_host_layer();
  if (!host) return 7;
  void* device = RAE_CAMERA_MSG(void*, void*, SEL, void*)((void*)deviceClass, sel_registerName("defaultDeviceWithMediaType:"), AVMediaTypeVideo);
  if (!device) return 3;
  void* error = NULL;
  void* input = RAE_CAMERA_MSG(void*, void*, SEL, void*, void**)((void*)objc_getClass("AVCaptureDeviceInput"),
                                                                 sel_registerName("deviceInputWithDevice:error:"), device, &error);
  if (!input) return 4;
  void* session = RAE_CAMERA_MSG(void*, void*, SEL)(
      RAE_CAMERA_MSG(void*, void*, SEL)((void*)objc_getClass("AVCaptureSession"), sel_registerName("alloc")), sel_registerName("init"));
  if (!RAE_CAMERA_MSG(signed char, void*, SEL, void*)(session, sel_registerName("canAddInput:"), input)) {
    RAE_CAMERA_MSG(void, void*, SEL)(session, sel_registerName("release"));
    return 4;
  }
  RAE_CAMERA_MSG(void, void*, SEL, void*)(session, sel_registerName("addInput:"), input);
  void* output = RAE_CAMERA_MSG(void*, void*, SEL)(
      RAE_CAMERA_MSG(void*, void*, SEL)((void*)outputClass, sel_registerName("alloc")), sel_registerName("init"));
  if (!RAE_CAMERA_MSG(signed char, void*, SEL, void*)(session, sel_registerName("canAddOutput:"), output)) {
    RAE_CAMERA_MSG(void, void*, SEL)(output, sel_registerName("release"));
    RAE_CAMERA_MSG(void, void*, SEL)(session, sel_registerName("release"));
    return 6;
  }
  RAE_CAMERA_MSG(void, void*, SEL, void*)(session, sel_registerName("addOutput:"), output);
  RAE_CAMERA_MSG(void, void*, SEL)(output, sel_registerName("release"));
  /* QR codes only, and only once the output is in the session (before, it offers no types) */
  void* available = RAE_CAMERA_MSG(void*, void*, SEL)(output, sel_registerName("availableMetadataObjectTypes"));
  if (!available || !RAE_CAMERA_MSG(signed char, void*, SEL, void*)(available, sel_registerName("containsObject:"), AVMetadataObjectTypeQRCode)) {
    RAE_CAMERA_MSG(void, void*, SEL)(session, sel_registerName("release"));
    return 6;
  }
  void* types = RAE_CAMERA_MSG(void*, void*, SEL, void*)((void*)objc_getClass("NSArray"), sel_registerName("arrayWithObject:"), AVMetadataObjectTypeQRCode);
  RAE_CAMERA_MSG(void, void*, SEL, void*)(output, sel_registerName("setMetadataObjectTypes:"), types);
  if (!rae_camera_delegate) {
    Class delegateClass = objc_getClass("RaeCameraCodeDelegate");
    if (!delegateClass) {
      delegateClass = objc_allocateClassPair(objc_getClass("NSObject"), "RaeCameraCodeDelegate", 0);
      class_addMethod(delegateClass, sel_registerName("captureOutput:didOutputMetadataObjects:fromConnection:"),
                      (IMP)rae_camera_did_output, "v@:@@@");
      Protocol* protocol = objc_getProtocol("AVCaptureMetadataOutputObjectsDelegate");
      if (protocol) class_addProtocol(delegateClass, protocol);
      objc_registerClassPair(delegateClass);
    }
    rae_camera_delegate = RAE_CAMERA_MSG(void*, void*, SEL)(
        RAE_CAMERA_MSG(void*, void*, SEL)((void*)delegateClass, sel_registerName("alloc")), sel_registerName("init"));
  }
  RAE_CAMERA_MSG(void, void*, SEL, void*, void*)(output, sel_registerName("setMetadataObjectsDelegate:queue:"), rae_camera_delegate,
                                                 (void*)dispatch_get_main_queue());
  void* preview = RAE_CAMERA_MSG(void*, void*, SEL, void*)((void*)objc_getClass("AVCaptureVideoPreviewLayer"),
                                                           sel_registerName("layerWithSession:"), session);
  RAE_CAMERA_MSG(void, void*, SEL, void*)(preview, sel_registerName("setVideoGravity:"), AVLayerVideoGravityResizeAspectFill);
  RAE_CAMERA_MSG(void, void*, SEL, double)(preview, sel_registerName("setCornerRadius:"), 16.0);
  RAE_CAMERA_MSG(void, void*, SEL, signed char)(preview, sel_registerName("setMasksToBounds:"), 1);
  RAE_CAMERA_MSG(void, void*, SEL, void*)(host, sel_registerName("addSublayer:"), preview);
  rae_camera_preview = RAE_CAMERA_MSG(void*, void*, SEL)(preview, sel_registerName("retain"));
  rae_camera_session = session;
  rae_camera_code_length = 0;
  rae_camera_code_fresh = 0;
  rae_camera_place(x, y, width, height);
  if (!rae_camera_queue) rae_camera_queue = dispatch_queue_create("rae.camera", DISPATCH_QUEUE_SERIAL);
  dispatch_async_f(rae_camera_queue, session, rae_camera_start_running);
  return 0;
}

/* Move the preview (the layout changed) */
int64_t rae_ext_Camera_move(double x, double y, double width, double height) {
  rae_camera_place(x, y, width, height);
  return rae_camera_session ? 1 : 0;
}

/* Stop reading: the preview goes, the session stops on its queue and is released there */
int64_t rae_ext_Camera_stop(void) {
  if (!rae_camera_session) return 0;
  if (rae_camera_preview) {
    RAE_CAMERA_MSG(void, void*, SEL)(rae_camera_preview, sel_registerName("removeFromSuperlayer"));
    RAE_CAMERA_MSG(void, void*, SEL)(rae_camera_preview, sel_registerName("release"));
    rae_camera_preview = NULL;
  }
  dispatch_async_f(rae_camera_queue, rae_camera_session, rae_camera_stop_running);
  rae_camera_session = NULL;
  return 1;
}

int64_t rae_ext_Camera_running(void) { return rae_camera_session ? 1 : 0; }

/* The newest code read, byte by byte: its length (0 when none is new since the last take), then
 * each byte; taking marks it read */
int64_t rae_ext_Camera_codeLength(void) { return rae_camera_code_fresh ? rae_camera_code_length : 0; }

int64_t rae_ext_Camera_codeByte(int64_t index) {
  if (index < 0 || index >= rae_camera_code_length) return 0;
  return (int64_t)(unsigned char)rae_camera_code[index];
}

void rae_ext_Camera_codeTaken(void) { rae_camera_code_fresh = 0; }
#endif

#endif
