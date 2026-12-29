/* A hosted guest's side of the guest ABI (docs/hosted-target.md): included by rae_runtime.c in a
 * `rae build --target hosted` build (RAE_HOSTED_GUEST), a WASM module, or with --native
 * (RAE_HOSTED_NATIVE) a shared library whose only visible symbols are the guest functions. The program's `main` is compiled as
 * rae_hosted_program_main; guestCreate runs it up to its mainLoop, which hands the runtime its
 * frame (rae_hosted_set_frame, the lowering in compiler/src/c_stmt.c emit_main_loop), and
 * guestFrame runs one frame. Two blocks in the module's memory cross: the frame block the host
 * writes before every call (RaeHostedFrameIn) and the answer the guest leaves (RaeHostedFrameOut),
 * at the addresses guestFrameIn and guestFrameOut give (runtime_hosted.h). */

#include "runtime_hosted.h"

RaeHostedFrameIn rae_hosted_in;
RaeHostedFrameOut rae_hosted_out = { RAE_HOSTED_ANSWER_VERSION };

/* A guest function: a module's export by its name; in a native library the same names are the
 * wrappers at the end of this file, the library's only visible symbols. An address crosses as a
 * module's 32-bit offset or a library's 64-bit pointer. */
#ifdef RAE_HOSTED_NATIVE
#define RAE_HOSTED_EXPORT(name)
typedef int64_t rae_hosted_address_t;
#else
#define RAE_HOSTED_EXPORT(name) __attribute__((export_name(name)))
typedef int32_t rae_hosted_address_t;
#endif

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
  rae_hosted_out.outbox = RAE_HOSTED_ADDRESS(g_hosted_outbox);
  rae_hosted_out.outboxLength = g_hosted_outbox_length;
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
RAE_HOSTED_EXPORT("guestInbox") rae_hosted_address_t rae_hosted_inbox_room(int32_t size) {
  if (size < 0) return 0;
  if (size > g_hosted_inbox_cap) {
    uint8_t* grown = (uint8_t*)realloc(g_hosted_inbox, (size_t)size);
    if (!grown) return 0;
    g_hosted_inbox = grown;
    g_hosted_inbox_cap = size;
  }
  g_hosted_inbox_length = size;
  return (rae_hosted_address_t)(intptr_t)g_hosted_inbox;
}

/* A call begins: last frame's outbox was read by the host */
static void rae_hosted_call_begins(void) {
  g_hosted_outbox_length = 0;
  rae_hosted_out.outbox = RAE_HOSTED_ADDRESS(g_hosted_outbox);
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

RAE_HOSTED_EXPORT("guestFrameIn") rae_hosted_address_t rae_hosted_frame_in_address(void) {
  return (rae_hosted_address_t)(intptr_t)&rae_hosted_in;
}

RAE_HOSTED_EXPORT("guestFrameOut") rae_hosted_address_t rae_hosted_frame_out_address(void) {
  return (rae_hosted_address_t)(intptr_t)&rae_hosted_out;
}

/* Run main up to its mainLoop: 1 when the guest's frames run, else main's exit code negated
 * (0 for a main that ended at once with 0) */
RAE_HOSTED_EXPORT("guestCreate") int32_t rae_hosted_create(void) {
  static char name[] = "guest";
  static char* argv[] = { name, NULL };
  rae_hosted_out.version = RAE_HOSTED_ANSWER_VERSION;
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
RAE_HOSTED_EXPORT("guestFrame") int32_t rae_hosted_frame(void) {
  if (!rae_hosted_tick) return 0;
  rae_hosted_out.version = RAE_HOSTED_ANSWER_VERSION;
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

#ifdef RAE_HOSTED_NATIVE
/* ---- a native library (rae build --target hosted --native, docs/hosted-target.md "The native
 * library"): the guest functions as the library's only visible symbols, each taking and giving
 * 8-byte Ints (lib/NativeLibrary calls them so); its log kept for its host, as a module's WASI
 * output is; its files under the folder its host gives it ---- */
#define RAE_HOSTED_VISIBLE __attribute__((visibility("default")))

/* The guest's log (rae_ext_rae_log_write), until its host takes it */
static uint8_t* g_hosted_log = NULL;
static int64_t g_hosted_log_length = 0, g_hosted_log_cap = 0;
void rae_hosted_log_append(const uint8_t* bytes, int64_t length) {
  if (length <= 0) return;
  if (g_hosted_log_length + length > g_hosted_log_cap) {
    int64_t cap = g_hosted_log_cap > 0 ? g_hosted_log_cap : 1024;
    while (cap < g_hosted_log_length + length) cap *= 2;
    uint8_t* grown = (uint8_t*)realloc(g_hosted_log, (size_t)cap);
    if (!grown) return;
    g_hosted_log = grown;
    g_hosted_log_cap = cap;
  }
  memcpy(g_hosted_log + g_hosted_log_length, bytes, (size_t)length);
  g_hosted_log_length += length;
}

/* The guest's folder: a relative path it opens is inside it ("" for none: the process's) */
static char g_hosted_folder[4096] = "";
const char* rae_hosted_path(const char* path, char* into, size_t cap) {
  if (!path || !g_hosted_folder[0] || path[0] == '/') return path;
#ifdef _WIN32
  if (path[0] && path[1] == ':') return path; /* C:/... is a full path too */
#endif
  snprintf(into, cap, "%s/%s", g_hosted_folder, path);
  return into;
}

/* The section a module carries as `rae.hosted` (the hosts it may reach), JSON, from the build */
extern const char rae_hosted_section_text[];

RAE_HOSTED_VISIBLE int64_t guestCreate(void) { return rae_hosted_create(); }
RAE_HOSTED_VISIBLE int64_t guestFrame(void) { return rae_hosted_frame(); }
RAE_HOSTED_VISIBLE int64_t guestFrameIn(void) { return rae_hosted_frame_in_address(); }
RAE_HOSTED_VISIBLE int64_t guestFrameOut(void) { return rae_hosted_frame_out_address(); }
RAE_HOSTED_VISIBLE int64_t guestInbox(int64_t size) {
  return size > INT32_MAX ? 0 : rae_hosted_inbox_room((int32_t)size);
}
/* The log's length, and its bytes' address (valid until the next call), emptied by the take */
RAE_HOSTED_VISIBLE int64_t guestLogLength(void) { return g_hosted_log_length; }
RAE_HOSTED_VISIBLE int64_t guestLogTake(void) {
  g_hosted_log_length = 0;
  return RAE_HOSTED_ADDRESS(g_hosted_log);
}
/* The folder, a path's NUL-terminated UTF-8 at `path` in the host's memory: 1 when kept */
RAE_HOSTED_VISIBLE int64_t guestFolder(int64_t path) {
  const char* text = (const char*)(intptr_t)path;
  if (!text || strlen(text) >= sizeof g_hosted_folder) return 0;
  snprintf(g_hosted_folder, sizeof g_hosted_folder, "%s", text);
  return 1;
}
/* The address of the section's NUL-terminated JSON */
RAE_HOSTED_VISIBLE int64_t guestSection(void) { return RAE_HOSTED_ADDRESS(rae_hosted_section_text); }
#endif