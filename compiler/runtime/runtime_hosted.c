/* A hosted guest's side of the guest ABI (docs/hosted-target.md): included by rae_runtime.c in a
 * `rae build --target hosted` build (RAE_HOSTED_GUEST). The program's `main` is compiled as
 * rae_hosted_program_main; guestCreate runs it up to its mainLoop, which hands the runtime its
 * frame (rae_hosted_set_frame, the lowering in compiler/src/c_stmt.c emit_main_loop), and
 * guestFrame runs one frame. Two blocks in the module's memory cross: the frame block the host
 * writes before every call (RaeHostedFrameIn) and the answer the guest leaves (RaeHostedFrameOut),
 * at the addresses guestFrameIn and guestFrameOut give (runtime_hosted.h). */

#include "runtime_hosted.h"

RaeHostedFrameIn rae_hosted_in;
RaeHostedFrameOut rae_hosted_out = { 3 };

/* The message channel (lib/hosted/Messages, docs/hosted-target.md "Sound and network"): what the
 * guest sends in a frame (its outbox, named in the answer) and what the host sends it for the next
 * one (its inbox, which the host writes through guestInbox before the call) */
static uint8_t* g_hosted_outbox = NULL;
static int64_t g_hosted_outbox_length = 0, g_hosted_outbox_cap = 0;
static uint8_t* g_hosted_inbox = NULL;
static int64_t g_hosted_inbox_length = 0, g_hosted_inbox_cap = 0;
static int64_t g_hosted_next_id = 0;

/* A message: its kind and `length` bytes, appended to this frame's outbox */
void rae_hosted_send(int64_t kind, const uint8_t* bytes, int64_t length) {
  if (length < 0) return;
  int64_t need = g_hosted_outbox_length + 8 + length;
  if (need > g_hosted_outbox_cap) {
    int64_t cap = g_hosted_outbox_cap > 0 ? g_hosted_outbox_cap : 256;
    while (cap < need) cap *= 2;
    uint8_t* grown = (uint8_t*)realloc(g_hosted_outbox, (size_t)cap);
    if (!grown) return;
    g_hosted_outbox = grown;
    g_hosted_outbox_cap = cap;
  }
  int32_t head[2] = { (int32_t)kind, (int32_t)length };
  memcpy(g_hosted_outbox + g_hosted_outbox_length, head, 8);
  if (length > 0) memcpy(g_hosted_outbox + g_hosted_outbox_length + 8, bytes, (size_t)length);
  g_hosted_outbox_length = need;
  rae_hosted_out.outbox = (int32_t)(intptr_t)g_hosted_outbox;
  rae_hosted_out.outboxLength = (int32_t)g_hosted_outbox_length;
}

/* A number the guest has not used before (a sound's voice, a request's id) */
int64_t rae_hosted_next_id(void) { return ++g_hosted_next_id; }

/* The host's messages for this frame: their length, and a copy */
int64_t rae_hosted_inbox_length(void) { return g_hosted_inbox_length; }
void rae_hosted_inbox_copy(uint8_t* into) {
  if (g_hosted_inbox_length > 0) memcpy(into, g_hosted_inbox, (size_t)g_hosted_inbox_length);
}

/* Room for `size` bytes of the host's messages for the next call: its address (0 when there is
 * none); the host writes the records there */
__attribute__((export_name("guestInbox"))) int32_t rae_hosted_inbox_room(int32_t size) {
  if (size < 0) return 0;
  if (size > g_hosted_inbox_cap) {
    uint8_t* grown = (uint8_t*)realloc(g_hosted_inbox, (size_t)size);
    if (!grown) return 0;
    g_hosted_inbox = grown;
    g_hosted_inbox_cap = size;
  }
  g_hosted_inbox_length = size;
  return (int32_t)(intptr_t)g_hosted_inbox;
}

/* A call begins: last frame's outbox was read by the host */
static void rae_hosted_call_begins(void) {
  g_hosted_outbox_length = 0;
  rae_hosted_out.outbox = (int32_t)(intptr_t)g_hosted_outbox;
  rae_hosted_out.outboxLength = 0;
}

/* A call ended: the inbox was this frame's */
static void rae_hosted_call_ends(void) { g_hosted_inbox_length = 0; }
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
  rae_hosted_out.version = 3;
  rae_hosted_out.listDrawn = 0;
  rae_hosted_out.wantsFrame = 0;
  rae_hosted_out.wakeAtMs = 0.0;
  rae_hosted_call_begins();
  int code = rae_hosted_program_main(1, argv);
  rae_hosted_call_ends();
#ifdef RAE_HAS_WEBGPU
  rae_hosted_note_tables();
#endif
  if (rae_hosted_tick) return 1;
  return code > 0 ? -code : code;
}

/* One frame: 1 while the guest goes on, 0 once its loop has ended (its state is dropped) */
__attribute__((export_name("guestFrame"))) int32_t rae_hosted_frame(void) {
  if (!rae_hosted_tick) return 0;
  rae_hosted_out.version = 3;
  rae_hosted_out.listDrawn = 0;
  rae_hosted_out.wantsFrame = 0;
  rae_hosted_out.wakeAtMs = 0.0;
  rae_hosted_call_begins();
  rae_Bool going = rae_hosted_tick(rae_hosted_state);
  rae_hosted_call_ends();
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
