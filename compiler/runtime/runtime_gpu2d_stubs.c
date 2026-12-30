/* gpu2d disabled-capability stubs. Temporary bridge for builds without SDL3/WebGPU capability.
 *
 * Split from rae_runtime.c by runtime migration task #288.
 * This module is included by rae_runtime.c into one translation unit.
 * No behavior or ABI changes are intended here.
 */

void rae_ext_Gpu2d_initWindow(int64_t w, int64_t h, rae_String t) { (void)w; (void)h; (void)t; }
rae_Bool rae_ext_Gpu2d_pollClose(void) { return 1; }
rae_Bool rae_gpu_lost_message(rae_String title, rae_String text) { (void)title; (void)text; return 0; }
#ifndef RAE_HAS_WEBGPU
int64_t rae_wgpu_device_is_lost(void) { return 0; }
int64_t rae_wgpu_device_generation(void) { return 1; }
int64_t rae_wgpu_adopt_new_device(void) { return 0; }
void rae_wgpu_allow_new_device(void) {}
int64_t rae_wgpu_new_device_allowed(void) { return 0; }
void rae_wgpu_keep_buffer_write(void* buffer, int64_t offset, const void* data, int64_t size) {
    (void)buffer; (void)offset; (void)data; (void)size;
}
int64_t rae_wgpu_kept_buffer_again(void* old, void* fresh) { (void)old; (void)fresh; return 0; }
void rae_wgpu_kept_buffer_forget(void* buffer) { (void)buffer; }
#endif
rae_Bool rae_ext_Gpu2d_waitEvents(float timeoutSec){ (void)timeoutSec; return 0; }
void rae_ext_Gpu2d_setMaxFrameRate(int64_t fps){ (void)fps; }
int64_t rae_ext_Gpu2d_maxDisplayFrameRate(void){ return 60; }
int64_t rae_ext_Gpu2d_frameRateCap(void){ return 0; }
rae_Bool rae_ext_Gpu2d_headlessRequested(void) { return 0; }
int64_t rae_ext_Gpu2d_decodeImageProbe(rae_String path) { (void)path; return 0; }
float rae_ext_Gpu2d_pointerX(void){ return 0.0; }
rae_String rae_ext_Gpu2d_textInput(void){ return (rae_String){(uint8_t*)"", 0, 0, RAE_STRING_STATIC}; }
rae_String rae_ext_Gpu2d_clipboardText(void){ return rae_ext_rae_str_from_cstr(""); }
rae_Bool rae_ext_Gpu2d_setClipboardText(rae_String text) { (void)text; return 0; }
void rae_ext_Gpu2d_showEditMenu(float x, float y, rae_Bool canPaste, rae_Bool canCopy) { (void)x; (void)y; (void)canPaste; (void)canCopy; }
int64_t rae_ext_Gpu2d_editMenuChoice(void) { return 0; }
float rae_ext_Gpu2d_pointerY(void){ return 0.0; }
int64_t rae_ext_Gpu2d_touchCount(void) { return 0; }
float rae_ext_Gpu2d_touchX(int64_t i) { (void)i; return 0.0; }
float rae_ext_Gpu2d_touchY(int64_t i) { (void)i; return 0.0; }
int64_t rae_ext_Gpu2d_touchId(int64_t i) { (void)i; return -1; }
rae_Bool rae_ext_Gpu2d_touchPressed(int64_t i) { (void)i; return 0; }
void rae_ext_Gpu2d_simulateTouch(int64_t kind, int64_t id, float x, float y) { (void)kind; (void)id; (void)x; (void)y; }
void rae_ext_Gpu2d_simulateFingerPointer(int64_t kind, float x, float y) { (void)kind; (void)x; (void)y; }
void rae_ext_Gpu2d_simulateMouseButton(int64_t kind, int64_t button, float x, float y, int64_t clicks) { (void)kind; (void)button; (void)x; (void)y; (void)clicks; }
/* Without a window the simulated lifecycle goes straight to the program's record */
void rae_app_lifecycle_record(int64_t kind);
void rae_ext_Gpu2d_simulateEnterBackground(void) { rae_app_lifecycle_record(0); rae_app_lifecycle_record(1); }
void rae_ext_Gpu2d_simulateEnterForeground(void) { rae_app_lifecycle_record(2); rae_app_lifecycle_record(3); }
rae_Bool rae_ext_Gpu2d_wakePending(void) { return 0; }
float rae_ext_Gpu2d_safeTop(void){ return 0.0; }
float rae_ext_Gpu2d_safeBottom(void){ return 0.0; }
float rae_ext_Gpu2d_safeLeft(void){ return 0.0; }
float rae_ext_Gpu2d_safeRight(void){ return 0.0; }
rae_Bool rae_ext_Gpu2d_buttonDown(int64_t button) { (void)button; return 0; }
rae_Bool rae_ext_Gpu2d_buttonPressed(int64_t button) { (void)button; return 0; }
rae_Bool rae_ext_Gpu2d_buttonReleased(int64_t button) { (void)button; return 0; }
int64_t rae_ext_Gpu2d_buttonClicks(int64_t button) { (void)button; return 0; }
static int g_g2d_escape_quits = 1;
void rae_ext_Gpu2d_setEscapeQuits(rae_Bool on) { g_g2d_escape_quits = on ? 1 : 0; }
rae_Bool rae_ext_Gpu2d_dropOver(void) { return 0; }
rae_Bool rae_ext_Gpu2d_dropDone(void) { return 0; }
rae_Bool rae_ext_Gpu2d_dropIsText(void) { return 0; }
int64_t rae_ext_Gpu2d_dropCount(void) { return 0; }
rae_String rae_ext_Gpu2d_dropValue(int64_t index) { (void)index; return rae_ext_rae_str_from_cstr(""); }
float rae_ext_Gpu2d_dropX(void) { return 0.0f; }
float rae_ext_Gpu2d_dropY(void) { return 0.0f; }
rae_Bool rae_ext_Gpu2d_windowFocused(void) { return 0; }
rae_Bool rae_ext_Gpu2d_escapeQuits(void) { return g_g2d_escape_quits != 0; }
rae_Bool rae_ext_Gpu2d_pointerDown(void) { return 0; }
int64_t rae_ext_Gpu2d_pointerKind(void) { return 0; }
rae_Bool rae_ext_Gpu2d_pointerPressed(void) { return 0; }
rae_Bool rae_ext_Gpu2d_pointerReleased(void) { return 0; }
float rae_ext_Gpu2d_wheelMove(void){ return 0.0; }
float rae_ext_Gpu2d_wheelMoveX(void){ return 0.0f; }
float rae_ext_Gpu2d_pinchScale(void){ return 1.0f; }
void rae_ext_Gpu2d_setPointerHeld(rae_Bool on) { (void)on; }
rae_Bool rae_ext_Gpu2d_pointerHeld(void) { return 0; }
float rae_ext_Gpu2d_pointerMotionX(void){ return 0.0f; }
float rae_ext_Gpu2d_pointerMotionY(void){ return 0.0f; }
int64_t rae_ext_Gpu2d_wheelKind(void){ return 0; }
void rae_ext_Gpu2d_setMouseCursor(int64_t kind) { (void)kind; }
double rae_ext_Gpu2d_nowSeconds(void){ return 0.0; }
int64_t rae_ext_Gpu2d_windowWidth(void) { return 0; }
int64_t rae_ext_Gpu2d_refreshMilliHz(void) { return 0; }
int64_t rae_ext_Gpu2d_presentTargetNs(void) { return 0; }
int64_t rae_ext_Gpu2d_windowHeight(void) { return 0; }
void rae_ext_Gpu2d_setWindowPosition(int64_t x, int64_t y) { (void)x; (void)y; }
void rae_ext_Gpu2d_setWindowSize(int64_t w, int64_t h) { (void)w; (void)h; }
int64_t rae_ext_Gpu2d_screenExtent(int64_t side) { (void)side; return 0; }
static int g_g2d_fullscreen = 0;
void rae_ext_Gpu2d_setWindowFullscreen(rae_Bool on) { g_g2d_fullscreen = on ? 1 : 0; }
rae_Bool rae_ext_Gpu2d_isWindowFullscreen(void) { return (rae_Bool)g_g2d_fullscreen; }
static int g_g2d_over_all = 0;
void rae_ext_Gpu2d_setWindowOverAll(rae_Bool on) { g_g2d_over_all = on ? 1 : 0; }
rae_Bool rae_ext_Gpu2d_isWindowOverAll(void) { return (rae_Bool)g_g2d_over_all; }
float rae_ext_Gpu2d_systemIdleSeconds(void) { return -1.0f; }
rae_Bool rae_ext_Gpu2d_screenTaken(void) { return 0; }
int64_t rae_ext_Gpu2d_windowPositionX(void) { return 0; }
int64_t rae_ext_Gpu2d_windowPositionY(void) { return 0; }
rae_Bool rae_ext_Gpu2d_windowResized(void) { return 0; }
rae_Bool rae_ext_Gpu2d_windowMoved(void) { return 0; }
void rae_ext_Gpu2d_setDesignResolution(float w, float h, int64_t fit){ (void)w; (void)h; (void)fit; }
float rae_ext_Gpu2d_designWidth(void){ return 0.0; }
float rae_ext_Gpu2d_designHeight(void){ return 0.0; }
float rae_ext_Gpu2d_dpr(void){ return 1.0; }
void rae_ext_Gpu2d_setRenderScaleCap(float cap){ (void)cap; }
float rae_ext_Gpu2d_renderScaleCap(void){ return 0.0f; }
/* Frame lifecycle moved to Rae (#504); these back it, no-op without a GPU. */
void rae_g2d_frame_reset(void) {}
void rae_g2d_present(void* texture, int64_t width, int64_t height) { (void)texture; (void)width; (void)height; }
void* rae_surface_handle(void) { return (void*)0; }
int64_t rae_surface_window_visible(void) { return 0; }
void rae_surface_reconfigure(void) {}
void rae_surface_note_presented(void) {}
int64_t rae_g2d_surface_ready(void) { return 0; }
int64_t rae_g2d_surface_width(void) { return 0; }
int64_t rae_g2d_surface_height(void) { return 0; }
int64_t rae_g2d_surface_bindable(void) { return 0; }
void rae_g2d_tick(void) {}
void rae_g2d_xform(float* out) { if (out) { for (int i = 0; i < 8; i++) out[i] = (i == 2 || i == 3) ? 1.0f : 0.0f; } }
void* rae_g2d_decode_image(rae_String path) { (void)path; return (void*)0; }
void* rae_g2d_decode_image16(rae_String path) { (void)path; return (void*)0; }
int64_t rae_g2d_decoded_width(void) { return 0; }
int64_t rae_g2d_decoded_height(void) { return 0; }
void rae_g2d_decode_free(void* rgba) { (void)rgba; }
rae_Bool rae_ext_Gpu2d_lastPresentOk(void) { return 0; }
int64_t rae_g2d_text_atlas_max(void) { return 8; }
void* rae_sdf_atlas_pixels(int64_t handle) { (void)handle; return (void*)0; }
int64_t rae_sdf_atlas_width(int64_t handle) { (void)handle; return 0; }
int64_t rae_sdf_atlas_height(int64_t handle) { (void)handle; return 0; }
void rae_ext_Gpu2d_closeWindow(void) {}

/* No window: no frame is ever presented (lib/gpu/PipelineWatch.rae). */
rae_Bool rae_frame_presented_any(void) { return 0; }
