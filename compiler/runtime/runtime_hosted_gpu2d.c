/* Gpu2d in a hosted guest (docs/hosted-target.md "Gpu2d in a guest"): the window, the surface, the
 * time and the input Gpu2d and lib/ui ask the platform for, answered from the frame block the host
 * wrote (runtime_hosted.h, version 2 for the input), in place of runtime_gpu2d_stubs.c. The guest
 * has no GPU: its surface is never ready, so its canvas records (lib/Gpu2dCanvasRecord) and
 * endFrame publishes the render list here (rae_hosted_publish_list) for the host to read in place.
 * Fonts load as anywhere (runtime_sdf_atlas.c) and images decode as anywhere
 * (runtime_image_decode.c); the answer names both, with their pixels' addresses, so a host maps
 * the guest's handles to its own. Included by rae_runtime.c under RAE_HOSTED_GUEST with
 * RAE_HAS_WEBGPU (WebGPU itself: runtime_hosted_webgpu.c, no device). */
#include "runtime_hosted.h"
#include "runtime_sdf_atlas.c"
#include "runtime_gpu2d_text.c"

/* The input fields are the host's only from version 2 of the block */
static int rae_hosted_input(void) { return rae_hosted_in.version >= 2; }

static int rae_hosted_bit(const uint8_t* bits, int64_t index) {
  if (!rae_hosted_input() || index < 0 || index >= RAE_HOSTED_KEY_BYTES * 8) return 0;
  return (bits[index / 8] >> (index % 8)) & 1;
}

/* --- the window: the host's surface --- */
void rae_ext_Gpu2d_initWindow(int64_t w, int64_t h, rae_String t) { (void)w; (void)h; (void)t; }
rae_Bool rae_ext_Gpu2d_pollClose(void) { return 0; }
void rae_ext_Gpu2d_closeWindow(void) {}
rae_Bool rae_gpu_lost_message(rae_String title, rae_String text) { (void)title; (void)text; return 0; }
/* A guest's frame never waits: its wait is its wish. A wait of about a frame (it is animating)
 * asks for the next frame at once; a longer one (it is idle; a heartbeat) asks to be woken then,
 * and input wakes it before (the host runs a frame when input reaches its surface) */
rae_Bool rae_ext_Gpu2d_waitEvents(float timeoutSec) {
  if (timeoutSec <= 0.034f) {
    rae_hosted_out.wantsFrame = 1;
  } else {
    rae_hosted_out.wantsFrame = 0;
    rae_hosted_out.wakeAtMs = rae_hosted_in.wallMs + (double)timeoutSec * 1000.0;
  }
  return 0;
}
rae_Bool rae_ext_Gpu2d_wakePending(void) { return 0; }
void rae_ext_Gpu2d_setMaxFrameRate(int64_t fps) { (void)fps; }
int64_t rae_ext_Gpu2d_maxDisplayFrameRate(void) { return 60; }
int64_t rae_ext_Gpu2d_frameRateCap(void) { return 0; }
int64_t rae_ext_Gpu2d_refreshMilliHz(void) { return 60000; }
int64_t rae_ext_Gpu2d_presentTargetNs(void) { return 0; }
rae_Bool rae_ext_Gpu2d_headlessRequested(void) { return 0; }
double rae_ext_Gpu2d_nowSeconds(void) { return rae_hosted_in.seconds; }
float rae_ext_Gpu2d_designWidth(void) { return rae_hosted_in.width; }
float rae_ext_Gpu2d_designHeight(void) { return rae_hosted_in.height; }
float rae_ext_Gpu2d_dpr(void) { return rae_hosted_in.scale > 0.0f ? rae_hosted_in.scale : 1.0f; }
/* the surface's size is the host's: a guest's design resolution is its surface */
void rae_ext_Gpu2d_setDesignResolution(float w, float h, int64_t fit) { (void)w; (void)h; (void)fit; }
int64_t rae_ext_Gpu2d_windowWidth(void) { return (int64_t)(rae_hosted_in.width * rae_ext_Gpu2d_dpr() + 0.5f); }
int64_t rae_ext_Gpu2d_windowHeight(void) { return (int64_t)(rae_hosted_in.height * rae_ext_Gpu2d_dpr() + 0.5f); }
static float g_hosted_last_width = -1.0f, g_hosted_last_height = -1.0f;
rae_Bool rae_ext_Gpu2d_windowResized(void) {
  rae_Bool resized = g_hosted_last_width >= 0.0f &&
    (g_hosted_last_width != rae_hosted_in.width || g_hosted_last_height != rae_hosted_in.height);
  g_hosted_last_width = rae_hosted_in.width;
  g_hosted_last_height = rae_hosted_in.height;
  return resized;
}
rae_Bool rae_ext_Gpu2d_windowMoved(void) { return 0; }
int64_t rae_ext_Gpu2d_windowPositionX(void) { return 0; }
int64_t rae_ext_Gpu2d_windowPositionY(void) { return 0; }
void rae_ext_Gpu2d_setWindowPosition(int64_t x, int64_t y) { (void)x; (void)y; }
void rae_ext_Gpu2d_setWindowSize(int64_t w, int64_t h) { (void)w; (void)h; }
int64_t rae_ext_Gpu2d_screenExtent(int64_t side) { (void)side; return 0; }
void rae_ext_Gpu2d_setWindowFullscreen(rae_Bool on) { (void)on; }
rae_Bool rae_ext_Gpu2d_isWindowFullscreen(void) { return 0; }
static int g_g2d_over_all = 0;
void rae_ext_Gpu2d_setWindowOverAll(rae_Bool on) { g_g2d_over_all = on ? 1 : 0; }
rae_Bool rae_ext_Gpu2d_isWindowOverAll(void) { return (rae_Bool)g_g2d_over_all; }
float rae_ext_Gpu2d_systemIdleSeconds(void) { return -1.0f; }
rae_Bool rae_ext_Gpu2d_screenTaken(void) { return 0; }
int64_t rae_ext_Gpu2d_setWindowIcon(rae_String path) { (void)path; return 0; }
void rae_ext_Gpu2d_setRenderScaleCap(float cap) { (void)cap; }
float rae_ext_Gpu2d_renderScaleCap(void) { return 0.0f; }
rae_Bool rae_ext_Gpu2d_windowFocused(void) { return rae_hosted_input() && rae_hosted_in.focused != 0; }
float rae_ext_Gpu2d_safeTop(void) { return rae_hosted_in.safeTop; }
float rae_ext_Gpu2d_safeBottom(void) { return rae_hosted_in.safeBottom; }
float rae_ext_Gpu2d_safeLeft(void) { return rae_hosted_in.safeLeft; }
float rae_ext_Gpu2d_safeRight(void) { return rae_hosted_in.safeRight; }
float rae_ext_Gpu2d_keyboardHeight(void) { return rae_hosted_in.keyboardHeight; }
float rae_ext_Gpu2d_keyboardSeconds(void) { return 0.0f; }
int rae_g2d_window_visible(void) { return rae_hosted_in.shown != 0; }
/* the web target's questions, which a guest (os web) asks too */
float rae_ext_Display_browserPixelRatio(void) { return rae_ext_Gpu2d_dpr(); }
rae_Bool rae_ext_Device_mediaMatches(rae_String query) { (void)query; return 0; }

/* --- the input: the host's, for this frame --- */
float rae_ext_Gpu2d_pointerX(void) { return rae_hosted_input() ? rae_hosted_in.pointerX : 0.0f; }
float rae_ext_Gpu2d_pointerY(void) { return rae_hosted_input() ? rae_hosted_in.pointerY : 0.0f; }
rae_Bool rae_ext_Gpu2d_pointerDown(void) { return rae_hosted_input() && rae_hosted_in.pointerDown != 0; }
rae_Bool rae_ext_Gpu2d_pointerPressed(void) { return rae_hosted_input() && rae_hosted_in.pointerPressed != 0; }
rae_Bool rae_ext_Gpu2d_pointerReleased(void) { return rae_hosted_input() && rae_hosted_in.pointerReleased != 0; }
int64_t rae_ext_Gpu2d_pointerKind(void) { return rae_hosted_input() ? rae_hosted_in.pointerKind : 0; }
static int rae_hosted_button(int32_t mask, int64_t button) {
  return rae_hosted_input() && button >= 0 && button < 31 && ((mask >> button) & 1);
}
rae_Bool rae_ext_Gpu2d_buttonDown(int64_t button) { return rae_hosted_button(rae_hosted_in.buttonsDown, button); }
rae_Bool rae_ext_Gpu2d_buttonPressed(int64_t button) { return rae_hosted_button(rae_hosted_in.buttonsPressed, button); }
rae_Bool rae_ext_Gpu2d_buttonReleased(int64_t button) { return rae_hosted_button(rae_hosted_in.buttonsReleased, button); }
int64_t rae_ext_Gpu2d_buttonClicks(int64_t button) {
  return rae_hosted_button(rae_hosted_in.buttonsPressed, button) || rae_hosted_button(rae_hosted_in.buttonsReleased, button)
    ? rae_hosted_in.clicks : 0;
}
float rae_ext_Gpu2d_wheelMove(void) { return rae_hosted_input() ? rae_hosted_in.wheelY : 0.0f; }
float rae_ext_Gpu2d_wheelMoveX(void) { return rae_hosted_input() ? rae_hosted_in.wheelX : 0.0f; }
int64_t rae_ext_Gpu2d_wheelKind(void) { return rae_hosted_input() ? rae_hosted_in.wheelKind : 0; }
/* A hosted module has no pointer of its own to hold: the host's motion is not passed yet */
void rae_ext_Gpu2d_setPointerHeld(rae_Bool on) { (void)on; }
rae_Bool rae_ext_Gpu2d_pointerHeld(void) { return 0; }
float rae_ext_Gpu2d_pointerMotionX(void) { return 0.0f; }
float rae_ext_Gpu2d_pointerMotionY(void) { return 0.0f; }
float rae_ext_Gpu2d_pinchScale(void) {
  return rae_hosted_input() && rae_hosted_in.pinchScale > 0.0f ? rae_hosted_in.pinchScale : 1.0f;
}
static int64_t rae_hosted_touches(void) {
  if (!rae_hosted_input()) return 0;
  int32_t count = rae_hosted_in.touchCount;
  return count < 0 ? 0 : count > RAE_HOSTED_TOUCHES ? RAE_HOSTED_TOUCHES : count;
}
int64_t rae_ext_Gpu2d_touchCount(void) { return rae_hosted_touches(); }
float rae_ext_Gpu2d_touchX(int64_t i) { return i >= 0 && i < rae_hosted_touches() ? rae_hosted_in.touches[i].x : 0.0f; }
float rae_ext_Gpu2d_touchY(int64_t i) { return i >= 0 && i < rae_hosted_touches() ? rae_hosted_in.touches[i].y : 0.0f; }
int64_t rae_ext_Gpu2d_touchId(int64_t i) { return i >= 0 && i < rae_hosted_touches() ? rae_hosted_in.touches[i].id : -1; }
rae_Bool rae_ext_Gpu2d_touchPressed(int64_t i) {
  return i >= 0 && i < rae_hosted_touches() && rae_hosted_in.touches[i].pressed != 0;
}
rae_Bool rae_ext_Sdl3_isKeyDown(int64_t key) { return rae_hosted_bit(rae_hosted_in.keysDown, key); }
rae_Bool rae_ext_Sdl3_isKeyPressed(int64_t key) { return rae_hosted_bit(rae_hosted_in.keysPressed, key); }
rae_Bool rae_ext_Sdl3_isKeyRepeated(int64_t key) { return rae_hosted_bit(rae_hosted_in.keysRepeated, key); }
rae_String rae_ext_Gpu2d_textInput(void) {
  int32_t length = rae_hosted_input() ? rae_hosted_in.textLength : 0;
  if (length <= 0) return (rae_String){(uint8_t*)"", 0, 0, RAE_STRING_STATIC};
  if (length > RAE_HOSTED_TEXT_BYTES) length = RAE_HOSTED_TEXT_BYTES;
  char text[RAE_HOSTED_TEXT_BYTES + 1];
  memcpy(text, rae_hosted_in.text, (size_t)length);
  text[length] = '\0';
  return rae_ext_rae_str_from_cstr(text);
}
void rae_ext_Gpu2d_setTextInput(rae_Bool on) { (void)on; }
void rae_ext_Gpu2d_setMouseCursor(int64_t kind) { (void)kind; }
/* the clipboard, the edit menu and dropped files are the host's own; a guest has none yet */
rae_String rae_ext_Gpu2d_clipboardText(void) { return rae_ext_rae_str_from_cstr(""); }
rae_Bool rae_ext_Gpu2d_setClipboardText(rae_String text) { (void)text; return 0; }
void rae_ext_Gpu2d_showEditMenu(float x, float y, rae_Bool canPaste, rae_Bool canCopy) { (void)x; (void)y; (void)canPaste; (void)canCopy; }
int64_t rae_ext_Gpu2d_editMenuChoice(void) { return 0; }
rae_Bool rae_ext_Gpu2d_dropOver(void) { return 0; }
rae_Bool rae_ext_Gpu2d_dropDone(void) { return 0; }
rae_Bool rae_ext_Gpu2d_dropIsText(void) { return 0; }
int64_t rae_ext_Gpu2d_dropCount(void) { return 0; }
rae_String rae_ext_Gpu2d_dropValue(int64_t index) { (void)index; return rae_ext_rae_str_from_cstr(""); }
float rae_ext_Gpu2d_dropX(void) { return 0.0f; }
float rae_ext_Gpu2d_dropY(void) { return 0.0f; }
static int g_hosted_escape_quits = 0;
void rae_ext_Gpu2d_setEscapeQuits(rae_Bool on) { g_hosted_escape_quits = on ? 1 : 0; }
rae_Bool rae_ext_Gpu2d_escapeQuits(void) { return g_hosted_escape_quits != 0; }
/* a self-test's scripted input goes through the host's frame block, not these */
void rae_ext_Gpu2d_simulateTouch(int64_t kind, int64_t id, float x, float y) { (void)kind; (void)id; (void)x; (void)y; }
void rae_ext_Gpu2d_simulateFingerPointer(int64_t kind, float x, float y) { (void)kind; (void)x; (void)y; }
void rae_ext_Gpu2d_simulateMouseButton(int64_t kind, int64_t button, float x, float y, int64_t clicks) { (void)kind; (void)button; (void)x; (void)y; (void)clicks; }
void rae_app_lifecycle_record(int64_t kind);
void rae_ext_Gpu2d_simulateEnterBackground(void) { rae_app_lifecycle_record(0); rae_app_lifecycle_record(1); }
void rae_ext_Gpu2d_simulateEnterForeground(void) { rae_app_lifecycle_record(2); rae_app_lifecycle_record(3); }

/* --- the surface: never ready (no GPU), so the canvas records --- */
void rae_g2d_frame_reset(void) {}
static int g_hosted_published = 0;
void rae_g2d_present(void* texture, int64_t width, int64_t height) { (void)texture; (void)width; (void)height; }
rae_Bool rae_ext_Gpu2d_lastPresentOk(void) { return g_hosted_published != 0; }
rae_Bool rae_frame_presented_any(void) { return g_hosted_published != 0; }
void* rae_surface_handle(void) { return (void*)0; }
int64_t rae_surface_window_visible(void) { return rae_hosted_in.shown != 0; }
void rae_surface_reconfigure(void) {}
void rae_surface_note_presented(void) {}
int64_t rae_g2d_surface_ready(void) { return 0; }
int64_t rae_g2d_surface_width(void) { return rae_ext_Gpu2d_windowWidth(); }
int64_t rae_g2d_surface_height(void) { return rae_ext_Gpu2d_windowHeight(); }
int64_t rae_g2d_surface_bindable(void) { return 0; }
void rae_g2d_tick(void) {}
void rae_g2d_xform(float* out) {
  if (!out) return;
  float scale = rae_ext_Gpu2d_dpr();
  out[0] = (float)rae_ext_Gpu2d_windowWidth(); out[1] = (float)rae_ext_Gpu2d_windowHeight();
  out[2] = scale; out[3] = scale; out[4] = 0.0f; out[5] = 0.0f; out[6] = 0.0f; out[7] = 0.0f;
}

/* --- the answer: the render list, the font atlases, the images --- */

/* Gpu2d.endFrame's list (lib/Gpu2d/Frame.rae): its four arrays stay where they are (the canvas's
 * record, until the next frame's begins), and the answer says where */
void rae_hosted_publish_list(int64_t version, float width, float height,
                             const int64_t* batches, int64_t batchInts, const int64_t* items, int64_t itemInts,
                             const float* floats, int64_t floatCount, const float* clips, int64_t clipFloats,
                             int64_t dropped) {
  rae_hosted_out.listVersion = (int32_t)version;
  rae_hosted_out.listDrawn = 1;
  rae_hosted_out.listWidth = width;
  rae_hosted_out.listHeight = height;
  rae_hosted_out.batches = RAE_HOSTED_ADDRESS(batches);
  rae_hosted_out.batchInts = batchInts;
  rae_hosted_out.items = RAE_HOSTED_ADDRESS(items);
  rae_hosted_out.itemInts = itemInts;
  rae_hosted_out.floats = RAE_HOSTED_ADDRESS(floats);
  rae_hosted_out.floatCount = floatCount;
  rae_hosted_out.clips = RAE_HOSTED_ADDRESS(clips);
  rae_hosted_out.clipFloats = clipFloats;
  rae_hosted_out.dropped = dropped;
  /* a frame that drew goes on as a window's loop would after a present: the next frame at once,
   * unless it then waits (rae_ext_Gpu2d_waitEvents) */
  rae_hosted_out.wantsFrame = 1;
  g_hosted_published = 1;
}

/* The font atlases, made again when another was loaded (handles are never reused) */
static RaeHostedAtlas* g_hosted_atlases = NULL;
static int64_t g_hosted_atlas_count = 0;
static void rae_hosted_note_atlases(void) {
  int64_t count = rae_sdf_atlas_count();
  if (count == g_hosted_atlas_count) return;
  RaeHostedAtlas* grown = (RaeHostedAtlas*)realloc(g_hosted_atlases, (size_t)(count > 0 ? count : 1) * sizeof *grown);
  if (!grown) return;
  g_hosted_atlases = grown;
  pthread_mutex_lock(&g_sdf_atlas_lock);
  for (int64_t i = 0; i < count; i++) {
    grown[i].path = RAE_HOSTED_ADDRESS(g_sdf_atlas_path[i]);
    grown[i].pathLength = (int64_t)strlen(g_sdf_atlas_path[i]);
    grown[i].width = g_sdf_atlas_w[i];
    grown[i].height = g_sdf_atlas_h[i];
    grown[i].pixels = RAE_HOSTED_ADDRESS(g_sdf_atlas[i]);
  }
  pthread_mutex_unlock(&g_sdf_atlas_lock);
  g_hosted_atlas_count = count;
}

/* The canvas's images (lib/Gpu2dCanvasImage: a guest keeps their pixels, it has no textures) */
static RaeHostedImage* g_hosted_images = NULL;
static int64_t g_hosted_image_count = 0;
static int64_t g_hosted_image_cap = 0;
void rae_hosted_note_image(int64_t handle, int64_t width, int64_t height, const uint8_t* pixels) {
  for (int64_t i = 0; i < g_hosted_image_count; i++) {
    if (g_hosted_images[i].handle == handle) {
      g_hosted_images[i].width = width;
      g_hosted_images[i].height = height;
      g_hosted_images[i].pixels = RAE_HOSTED_ADDRESS(pixels);
      return;
    }
  }
  if (g_hosted_image_count == g_hosted_image_cap) {
    int64_t cap = g_hosted_image_cap > 0 ? g_hosted_image_cap * 2 : 8;
    RaeHostedImage* grown = (RaeHostedImage*)realloc(g_hosted_images, (size_t)cap * sizeof *grown);
    if (!grown) return;
    g_hosted_images = grown;
    g_hosted_image_cap = cap;
  }
  g_hosted_images[g_hosted_image_count++] = (RaeHostedImage){ handle, width, height, RAE_HOSTED_ADDRESS(pixels) };
}
void rae_hosted_forget_image(int64_t handle) {
  for (int64_t i = 0; i < g_hosted_image_count; i++) {
    if (g_hosted_images[i].handle == handle) {
      g_hosted_images[i] = g_hosted_images[--g_hosted_image_count];
      return;
    }
  }
}

/* Called by runtime_hosted.c after every guest call: the tables as they are now */
void rae_hosted_note_tables(void) {
  rae_hosted_note_atlases();
  rae_hosted_out.atlases = RAE_HOSTED_ADDRESS(g_hosted_atlases);
  rae_hosted_out.atlasCount = g_hosted_atlas_count;
  rae_hosted_out.images = RAE_HOSTED_ADDRESS(g_hosted_images);
  rae_hosted_out.imageCount = g_hosted_image_count;
}
