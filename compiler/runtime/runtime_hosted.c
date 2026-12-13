/* A hosted guest's side of the guest ABI (docs/hosted-target.md): included by rae_runtime.c in a
 * `rae build --target hosted` build (RAE_HOSTED_GUEST). The program's `main` is compiled as
 * rae_hosted_program_main; guestCreate runs it up to its mainLoop, which hands the runtime its
 * frame (rae_hosted_set_frame, the lowering in compiler/src/c_stmt.c emit_main_loop), and
 * guestFrame runs one frame. Two blocks in the module's memory cross: the frame block the host
 * writes before every call (RaeHostedFrameIn) and the answer the guest leaves (RaeHostedFrameOut),
 * at the addresses guestFrameIn and guestFrameOut give. Their layouts are fixed and versioned:
 * a field is only ever added at the end. */

/* The frame block, version 1: 64 bytes, little-endian */
typedef struct RaeHostedFrameIn {
  int32_t version;          /*  0: the block's version the host wrote (1) */
  int32_t frame;            /*  4: the host's count of this guest's frames, 0 in guestCreate */
  double wallMs;            /*  8: the wall clock, ms since 1970 (a self-test's test clock) */
  double seconds;           /* 16: a monotonic clock, seconds */
  float width;              /* 24: the surface, in its design units */
  float height;             /* 28 */
  float scale;              /* 32: design units to pixels */
  float safeTop;            /* 36: the safe area's insets, design units */
  float safeRight;          /* 40 */
  float safeBottom;         /* 44 */
  float safeLeft;           /* 48 */
  float keyboardHeight;     /* 52: the on-screen keyboard over the surface's bottom, design units */
  int32_t shown;            /* 56: 1 when the surface is on screen */
  int32_t woke;             /* 60: 1 when this frame is the wake the guest asked for */
} RaeHostedFrameIn;

/* The answer, version 1: 16 bytes */
typedef struct RaeHostedFrameOut {
  int32_t version;          /*  0: 1 */
  int32_t wantsFrame;       /*  4: 1: run the next frame as soon as the host can (animating) */
  double wakeAtMs;          /*  8: the wall clock time to be run again at, 0 for none */
} RaeHostedFrameOut;

static RaeHostedFrameIn rae_hosted_in;
static RaeHostedFrameOut rae_hosted_out = { 1, 0, 0.0 };
static rae_Bool (*rae_hosted_tick)(void*) = NULL;
static void* rae_hosted_state = NULL;

int rae_hosted_program_main(int argc, char** argv);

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
  rae_hosted_out.version = 1;
  rae_hosted_out.wantsFrame = 0;
  rae_hosted_out.wakeAtMs = 0.0;
  int code = rae_hosted_program_main(1, argv);
  if (rae_hosted_tick) return 1;
  return code > 0 ? -code : code;
}

/* One frame: 1 while the guest goes on, 0 once its loop has ended (its state is dropped) */
__attribute__((export_name("guestFrame"))) int32_t rae_hosted_frame(void) {
  if (!rae_hosted_tick) return 0;
  rae_hosted_out.version = 1;
  rae_hosted_out.wantsFrame = 0;
  rae_hosted_out.wakeAtMs = 0.0;
  rae_Bool going = rae_hosted_tick(rae_hosted_state);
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
