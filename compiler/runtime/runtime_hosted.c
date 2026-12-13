/* A hosted guest's side of the guest ABI (docs/hosted-target.md): included by rae_runtime.c in a
 * `rae build --target hosted` build (RAE_HOSTED_GUEST). The program's `main` is compiled as
 * rae_hosted_program_main; guestCreate runs it up to its mainLoop, which hands the runtime its
 * frame (rae_hosted_set_frame, the lowering in compiler/src/c_stmt.c emit_main_loop), and
 * guestFrame runs one frame. Two blocks in the module's memory cross: the frame block the host
 * writes before every call (RaeHostedFrameIn) and the answer the guest leaves (RaeHostedFrameOut),
 * at the addresses guestFrameIn and guestFrameOut give (runtime_hosted.h). */

#include "runtime_hosted.h"

RaeHostedFrameIn rae_hosted_in;
RaeHostedFrameOut rae_hosted_out = { 2 };
static rae_Bool (*rae_hosted_tick)(void*) = NULL;
static void* rae_hosted_state = NULL;

int rae_hosted_program_main(int argc, char** argv);
#ifdef RAE_HAS_WEBGPU
void rae_hosted_note_tables(void);  /* runtime_hosted_gpu2d.c */
#endif

void rae_hosted_set_frame(rae_Bool (*tick)(void*), void* state) {
  rae_hosted_tick = tick;
  rae_hosted_state = state;
}

__attribute__((export_name("guestFrameIn"))) int32_t rae_hosted_frame_in_address(void) {
  return (int32_t)(intptr_t)&rae_hosted_in;
}

__attribute__((export_name("guestFrameOut"))) int32_t rae_hosted_frame_out_address(void) {
  return (int32_t)(intptr_t)&rae_hosted_out;
}

/* Run main up to its mainLoop: 1 when the guest's frames run, else main's exit code negated
 * (0 for a main that ended at once with 0) */
__attribute__((export_name("guestCreate"))) int32_t rae_hosted_create(void) {
  static char name[] = "guest";
  static char* argv[] = { name, NULL };
  rae_hosted_out.version = 2;
  rae_hosted_out.listDrawn = 0;
  rae_hosted_out.wantsFrame = 0;
  rae_hosted_out.wakeAtMs = 0.0;
  int code = rae_hosted_program_main(1, argv);
#ifdef RAE_HAS_WEBGPU
  rae_hosted_note_tables();
#endif
  if (rae_hosted_tick) return 1;
  return code > 0 ? -code : code;
}

/* One frame: 1 while the guest goes on, 0 once its loop has ended (its state is dropped) */
__attribute__((export_name("guestFrame"))) int32_t rae_hosted_frame(void) {
  if (!rae_hosted_tick) return 0;
  rae_hosted_out.version = 2;
  rae_hosted_out.listDrawn = 0;
  rae_hosted_out.wantsFrame = 0;
  rae_hosted_out.wakeAtMs = 0.0;
  rae_Bool going = rae_hosted_tick(rae_hosted_state);
#ifdef RAE_HAS_WEBGPU
  rae_hosted_note_tables();
#endif
  if (!going) {
    rae_hosted_tick = NULL;
    rae_hosted_state = NULL;
  }
  return going ? 1 : 0;
}

/* The block's fields for lib/hosted/Guest.rae */
int64_t rae_hosted_in_int(int64_t field) {
  switch (field) {
    case 0: return rae_hosted_in.version;
    case 1: return rae_hosted_in.frame;
    case 2: return rae_hosted_in.shown;
    case 3: return rae_hosted_in.woke;
    default: return 0;
  }
}

double rae_hosted_in_number(int64_t field) {
  switch (field) {
    case 0: return rae_hosted_in.wallMs;
    case 1: return rae_hosted_in.seconds;
    case 2: return rae_hosted_in.width;
    case 3: return rae_hosted_in.height;
    case 4: return rae_hosted_in.scale;
    case 5: return rae_hosted_in.safeTop;
    case 6: return rae_hosted_in.safeRight;
    case 7: return rae_hosted_in.safeBottom;
    case 8: return rae_hosted_in.safeLeft;
    case 9: return rae_hosted_in.keyboardHeight;
    default: return 0.0;
  }
}

void rae_hosted_want_frame(rae_Bool wants) {
  rae_hosted_out.wantsFrame = wants ? 1 : 0;
}

void rae_hosted_wake_at(double wallMs) {
  rae_hosted_out.wakeAtMs = wallMs;
}
