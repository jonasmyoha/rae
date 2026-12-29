/* Windows' half of lib/net/NetworkConnection (docs/network-connections.md): the same functions as
 * runtime_network_apple.h and runtime_network_android.h, over Winsock and Schannel.
 *
 * Platform reason: TLS with the system's certificate store is a C API here (Schannel), driven by
 * the program itself on a socket of its own, and Windows' connections call nobody back. So each
 * connection has one thread, which connects, runs TLS and the WebSocket frames, and queues events:
 * what RaeNetwork.java does on Android, with the same events, times and texts. Rae takes the
 * events one at a time and decides what they mean.
 *
 * A part of the runtime, not a header the program's C includes: windows.h defines names as common
 * as `near`, `far` and `min`, which that C may use. Handles are integers (a pointer as int64_t,
 * 0 = none). */

#include <wincrypt.h>
#include <process.h>
#define SECURITY_WIN32
#include <security.h>
/* SCH_CREDENTIALS, the form with TLS 1.3, is behind this name; it needs UNICODE_STRING */
#include <subauth.h>
#define SCHANNEL_USE_BLACKLISTS
#include <schannel.h>

void rae_ext_EventLoop_wake(void);

/* The event kinds and modes, as lib/net/NetworkConnection.rae numbers them */
#define RAE_NW_EVENT_READY 1
#define RAE_NW_EVENT_MESSAGE 2
#define RAE_NW_EVENT_CLOSED 3
#define RAE_NW_EVENT_FAILED 4
#define RAE_NW_EVENT_PATH 5
#define RAE_NW_EVENT_WAITING 6
#define RAE_NW_EVENT_SEND_FAILED 7
#define RAE_NW_MODE_TLS 1
#define RAE_NW_MODE_WEB_SOCKET 2

#define RAE_NW_OPCODE_CLOSE 8
#define RAE_NW_OPCODE_PING 9
#define RAE_NW_OPCODE_PONG 10

/* One attempt's time, growing, and the pause between two: as on Android */
#define RAE_NW_FIRST_ATTEMPT_MS 3000
#define RAE_NW_LONGEST_ATTEMPT_MS 10000
#define RAE_NW_RETRY_EVERY_MS 1000
/* A name with several addresses (IPv6 and IPv4): the next is tried this much later, beside the
 * ones before it, so one that leads nowhere costs little */
#define RAE_NW_NEXT_ADDRESS_MS 250
#define RAE_NW_MAX_ADDRESSES 8
#define RAE_NW_LARGEST_MESSAGE (64 * 1024 * 1024)

/* What a step of the connection's thread answers */
#define RAE_NW_OK 0
#define RAE_NW_MORE 1       /* needs more bytes from the server */
#define RAE_NW_ENDED 2      /* the server closed */
#define RAE_NW_LOST 3       /* the network failed (`error`): worth another attempt */
#define RAE_NW_REFUSED 4    /* the connection is over (`error`) */
#define RAE_NW_RELEASED 5   /* Rae let go of it */
#define RAE_NW_TIMED_OUT 6

typedef struct {
  uint8_t* data;
  size_t length;
  size_t capacity;
} RaeNwBytes;

/* An event for Rae, or bytes from Rae to send (`kind` its WebSocket opcode, `code` a close code) */
typedef struct RaeNwItem {
  int64_t kind;
  int64_t code;
  uint8_t* data;
  int64_t length;
  struct RaeNwItem* next;
} RaeNwItem;

typedef struct RaeNwConnection {
  SRWLOCK lock;
  CONDITION_VARIABLE arrived;
  RaeNwItem* head;
  RaeNwItem* tail;
  RaeNwItem* current;
  RaeNwItem* outgoing;
  RaeNwItem* outgoingTail;
  /* A byte sent to it ends the thread's wait: something to send, or the release */
  SOCKET wake;
  /* The thread has ended; Rae has let go of the handle */
  int finished;
  int released;

  /* Set before the thread starts */
  char host[256];
  int port;
  char* path;
  int webSocket;
  int secure;
  int insecure;
  int handshakeMs;
  uint8_t* anchor;
  int64_t anchorCount;

  /* The thread's own */
  SOCKET socket;
  RaeNwBytes in;
  RaeNwBytes out;
  RaeNwBytes plain;
  RaeNwBytes message;
  int messageOpcode;
  char error[512];
  CredHandle credentials;
  CtxtHandle context;
  SecPkgContext_StreamSizes sizes;
  int haveCredentials;
  int haveContext;
  int handshaking;
  int handshakeStart;
} RaeNwConnection;

static int rae_nw_reserve(RaeNwBytes* bytes, size_t more) {
  if (bytes->capacity - bytes->length >= more) return 1;
  size_t grown = bytes->capacity ? bytes->capacity * 2 : 16384;
  while (grown - bytes->length < more) grown *= 2;
  uint8_t* moved = (uint8_t*)realloc(bytes->data, grown);
  if (!moved) return 0;
  bytes->data = moved;
  bytes->capacity = grown;
  return 1;
}

static int rae_nw_append(RaeNwBytes* bytes, const void* data, size_t count) {
  if (count == 0) return 1;
  if (!rae_nw_reserve(bytes, count)) return 0;
  memcpy(bytes->data + bytes->length, data, count);
  bytes->length += count;
  return 1;
}

static void rae_nw_consume(RaeNwBytes* bytes, size_t count) {
  if (count == 0) return;
  memmove(bytes->data, bytes->data + count, bytes->length - count);
  bytes->length -= count;
}

/* The system's text for an error (Winsock's or TLS's), in English when Windows has it */
static void rae_nw_error_text(RaeNwConnection* c, DWORD code) {
  wchar_t text[256];
  DWORD flags = FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
  DWORD length = FormatMessageW(flags, NULL, code, MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), text, 256, NULL);
  if (!length) length = FormatMessageW(flags, NULL, code, 0, text, 256, NULL);
  while (length > 0 && (text[length - 1] == L'\n' || text[length - 1] == L'\r' || text[length - 1] == L' ')) length--;
  int written = length ? WideCharToMultiByte(CP_UTF8, 0, text, (int)length, c->error, sizeof c->error - 1, NULL, NULL) : 0;
  c->error[written] = '\0';
  if (!written) snprintf(c->error, sizeof c->error, "error %lu", (unsigned long)code);
}

#include "runtime_network_windows_tls.h"

static void rae_nw_free_item(RaeNwItem* item) {
  if (!item) return;
  free(item->data);
  free(item);
}

static void rae_nw_free_items(RaeNwItem* item) {
  while (item) {
    RaeNwItem* next = item->next;
    rae_nw_free_item(item);
    item = next;
  }
}

static RaeNwItem* rae_nw_item(int64_t kind, int64_t code, const void* data, size_t length) {
  RaeNwItem* item = (RaeNwItem*)calloc(1, sizeof *item);
  if (!item) return NULL;
  item->kind = kind;
  item->code = code;
  if (length > 0) {
    item->data = (uint8_t*)malloc(length);
    if (!item->data) {
      free(item);
      return NULL;
    }
    memcpy(item->data, data, length);
    item->length = (int64_t)length;
  }
  return item;
}

static void rae_nw_free_connection(RaeNwConnection* c) {
  rae_nw_free_item(c->current);
  rae_nw_free_items(c->head);
  rae_nw_free_items(c->outgoing);
  if (c->wake != INVALID_SOCKET) closesocket(c->wake);
  free(c->path);
  free(c->anchor);
  free(c);
}

/* One side lets go: the thread, or Rae. The one that finds the other gone frees the connection. */
static void rae_nw_let_go(RaeNwConnection* c, int threadSide) {
  AcquireSRWLockExclusive(&c->lock);
  if (threadSide) {
    c->finished = 1;
  } else {
    c->released = 1;
    rae_net_wake(c->wake);
  }
  int last = c->finished && c->released;
  ReleaseSRWLockExclusive(&c->lock);
  if (last) rae_nw_free_connection(c);
}

static int rae_nw_is_released(RaeNwConnection* c) {
  AcquireSRWLockShared(&c->lock);
  int released = c->released;
  ReleaseSRWLockShared(&c->lock);
  return released;
}

static void rae_nw_event(RaeNwConnection* c, int64_t kind, int64_t code, const void* data, size_t length) {
  RaeNwItem* item = rae_nw_item(kind, code, data, length);
  if (!item) return;
  AcquireSRWLockExclusive(&c->lock);
  int released = c->released;
  if (!released) {
    if (c->tail) c->tail->next = item; else c->head = item;
    c->tail = item;
    WakeConditionVariable(&c->arrived);
  }
  ReleaseSRWLockExclusive(&c->lock);
  if (released) rae_nw_free_item(item); else rae_ext_EventLoop_wake();
}

static void rae_nw_event_error(RaeNwConnection* c, int64_t kind) {
  rae_nw_event(c, kind, 0, c->error, strlen(c->error));
}

/* ---- the connection's thread: connecting ---- */

static int rae_nw_left_ms(ULONGLONG deadline) {
  ULONGLONG now = GetTickCount64();
  return now < deadline ? (int)(deadline - now) : 0;
}

static SOCKET rae_nw_start_connect(RaeNwConnection* c, const struct addrinfo* address) {
  SOCKET made = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
  if (made == INVALID_SOCKET) {
    rae_nw_error_text(c, (DWORD)WSAGetLastError());
    return made;
  }
  SetHandleInformation((HANDLE)made, HANDLE_FLAG_INHERIT, 0);
  u_long nonBlocking = 1;
  BOOL noDelay = TRUE;
  ioctlsocket(made, FIONBIO, &nonBlocking);
  setsockopt(made, IPPROTO_TCP, TCP_NODELAY, (const char*)&noDelay, sizeof noDelay);
  rae_net_refuse_at_once(made, address->ai_addr);
  if (connect(made, address->ai_addr, (int)address->ai_addrlen) == 0 || WSAGetLastError() == WSAEWOULDBLOCK) return made;
  rae_nw_error_text(c, (DWORD)WSAGetLastError());
  closesocket(made);
  return INVALID_SOCKET;
}

/* Connect `socket` to the first of the host's addresses that answers */
static int rae_nw_connect_socket(RaeNwConnection* c, ULONGLONG deadline) {
  struct addrinfo hints;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  char service[16];
  snprintf(service, sizeof service, "%d", c->port);
  struct addrinfo* addresses = NULL;
  int resolved = getaddrinfo(c->host, service, &hints, &addresses);
  if (resolved != 0) {
    rae_nw_error_text(c, (DWORD)resolved);
    return RAE_NW_LOST;
  }
  /* polls[0] is the wake socket, the rest the attempts that go on */
  WSAPOLLFD polls[RAE_NW_MAX_ADDRESSES + 1];
  polls[0] = (WSAPOLLFD){ .fd = c->wake, .events = POLLIN, .revents = 0 };
  int count = 1;
  struct addrinfo* next = addresses;
  ULONGLONG nextAt = 0;
  int answer = RAE_NW_MORE;
  rae_nw_error_text(c, WSAETIMEDOUT);
  while (answer == RAE_NW_MORE) {
    ULONGLONG now = GetTickCount64();
    if (rae_nw_is_released(c)) {
      answer = RAE_NW_RELEASED;
    } else if (next && count <= RAE_NW_MAX_ADDRESSES && (count == 1 || now >= nextAt)) {
      SOCKET made = rae_nw_start_connect(c, next);
      if (made != INVALID_SOCKET) polls[count++] = (WSAPOLLFD){ .fd = made, .events = POLLOUT, .revents = 0 };
      next = next->ai_next;
      nextAt = now + RAE_NW_NEXT_ADDRESS_MS;
    } else if (count == 1 || now >= deadline) {
      answer = RAE_NW_LOST;
    } else {
      int left = rae_nw_left_ms(next && nextAt < deadline ? nextAt : deadline);
      WSAPoll(polls, (ULONG)count, left);
      if (polls[0].revents) rae_net_wake_drain(c->wake);
      for (int i = count - 1; i > 0 && answer == RAE_NW_MORE; i--) {
        if (!polls[i].revents) continue;
        int code = 0;
        int length = sizeof code;
        getsockopt(polls[i].fd, SOL_SOCKET, SO_ERROR, (char*)&code, &length);
        if (code == 0 && !(polls[i].revents & (POLLERR | POLLHUP | POLLNVAL))) {
          c->socket = polls[i].fd;
          answer = RAE_NW_OK;
        } else {
          rae_nw_error_text(c, code ? (DWORD)code : WSAECONNREFUSED);
          closesocket(polls[i].fd);
          nextAt = 0;
        }
        polls[i] = polls[--count];
      }
    }
  }
  for (int i = 1; i < count; i++) closesocket(polls[i].fd);
  freeaddrinfo(addresses);
  return answer;
}

/* One wait on the socket: send what `out` holds, take what came (into `in` under TLS, else
 * `plain`). RAE_NW_OK also when only the wake socket ended the wait. `deadline` 0: none. */
static int rae_nw_exchange(RaeNwConnection* c, ULONGLONG deadline) {
  WSAPOLLFD polls[2] = {
    { .fd = c->socket, .events = (SHORT)(POLLIN | (c->out.length > 0 ? POLLOUT : 0)), .revents = 0 },
    { .fd = c->wake, .events = POLLIN, .revents = 0 },
  };
  int ready = WSAPoll(polls, 2, deadline ? rae_nw_left_ms(deadline) : -1);
  if (ready < 0) {
    rae_nw_error_text(c, (DWORD)WSAGetLastError());
    return RAE_NW_LOST;
  }
  if (polls[1].revents) rae_net_wake_drain(c->wake);
  if (rae_nw_is_released(c)) return RAE_NW_RELEASED;
  if (ready == 0) return RAE_NW_TIMED_OUT;
  if ((polls[0].revents & POLLOUT) && c->out.length > 0) {
    int sent = send(c->socket, (const char*)c->out.data, rae_net_length((int64_t)c->out.length), 0);
    if (sent > 0) {
      rae_nw_consume(&c->out, (size_t)sent);
    } else if (WSAGetLastError() != WSAEWOULDBLOCK) {
      /* Reading goes on: what the server sent before it closed still counts */
      rae_nw_error_text(c, (DWORD)WSAGetLastError());
      rae_nw_event_error(c, RAE_NW_EVENT_SEND_FAILED);
      c->out.length = 0;
    }
  }
  if (polls[0].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) {
    RaeNwBytes* into = c->secure ? &c->in : &c->plain;
    if (!rae_nw_reserve(into, 65536)) {
      rae_nw_error_text(c, ERROR_NOT_ENOUGH_MEMORY);
      return RAE_NW_REFUSED;
    }
    int got = recv(c->socket, (char*)into->data + into->length, 65536, 0);
    if (got == 0) return RAE_NW_ENDED;
    if (got > 0) {
      into->length += (size_t)got;
    } else if (WSAGetLastError() != WSAEWOULDBLOCK) {
      rae_nw_error_text(c, (DWORD)WSAGetLastError());
      return RAE_NW_LOST;
    }
  }
  return RAE_NW_OK;
}

static int rae_nw_connect_tls(RaeNwConnection* c, ULONGLONG deadline) {
  if (!rae_nw_tls_begin(c)) return RAE_NW_REFUSED;
  int step = rae_nw_tls_handshake(c);
  while (step == RAE_NW_MORE) {
    int waited = rae_nw_exchange(c, deadline);
    if (waited == RAE_NW_ENDED) {
      snprintf(c->error, sizeof c->error, "the server closed during the TLS handshake");
      return RAE_NW_REFUSED;
    }
    if (waited == RAE_NW_TIMED_OUT) {
      rae_nw_error_text(c, WSAETIMEDOUT);
      return RAE_NW_LOST;
    }
    if (waited != RAE_NW_OK) return waited;
    step = rae_nw_tls_handshake(c);
  }
  if (step == RAE_NW_REFUSED && c->out.length > 0) {
    /* the alert that tells the server why, if it goes out at once */
    send(c->socket, (const char*)c->out.data, rae_net_length((int64_t)c->out.length), 0);
  }
  if (step == RAE_NW_OK && c->anchor && !rae_nw_check_anchor(c)) return RAE_NW_REFUSED;
  return step;
}

static void rae_nw_disconnect(RaeNwConnection* c) {
  rae_nw_tls_end(c);
  if (c->socket != INVALID_SOCKET) closesocket(c->socket);
  c->socket = INVALID_SOCKET;
  c->in.length = 0;
  c->out.length = 0;
  c->plain.length = 0;
}

/* A connected socket, its TLS done. A connection that cannot be made says so once and is tried
 * again until Rae lets go; a certificate does not get better by trying again. */
static int rae_nw_connect_until_released(RaeNwConnection* c) {
  int told = 0;
  int attemptMs = RAE_NW_FIRST_ATTEMPT_MS;
  for (;;) {
    ULONGLONG started = GetTickCount64();
    int made = rae_nw_connect_socket(c, started + (ULONGLONG)attemptMs);
    if (made == RAE_NW_OK && c->secure) made = rae_nw_connect_tls(c, GetTickCount64() + (ULONGLONG)attemptMs);
    if (made != RAE_NW_LOST) return made;
    rae_nw_disconnect(c);
    if (!told) rae_nw_event_error(c, RAE_NW_EVENT_WAITING);
    told = 1;
    attemptMs = attemptMs + attemptMs / 2;
    if (attemptMs > RAE_NW_LONGEST_ATTEMPT_MS) attemptMs = RAE_NW_LONGEST_ATTEMPT_MS;
    /* An attempt that timed out has waited already; a refused one comes back at once */
    ULONGLONG again = started + RAE_NW_RETRY_EVERY_MS;
    while (!rae_nw_is_released(c) && rae_nw_left_ms(again) > 0) {
      WSAPOLLFD wake = { .fd = c->wake, .events = POLLIN, .revents = 0 };
      if (WSAPoll(&wake, 1, rae_nw_left_ms(again)) > 0) rae_net_wake_drain(c->wake);
    }
    if (rae_nw_is_released(c)) return RAE_NW_RELEASED;
  }
}

/* ---- the connection's thread: sending and receiving ---- */

/* Put bytes on the way to the server, encrypted under TLS */
static int rae_nw_put(RaeNwConnection* c, const void* bytes, size_t count) {
  return c->secure ? rae_nw_tls_encrypt(c, (const uint8_t*)bytes, count) : rae_nw_append(&c->out, bytes, count);
}

/* One WebSocket frame (RFC 6455); a client's are masked */
static int rae_nw_put_frame(RaeNwConnection* c, int opcode, const uint8_t* payload, size_t count) {
  uint8_t* frame = (uint8_t*)malloc(count + 14);
  if (!frame) return 0;
  size_t at = 0;
  frame[at++] = (uint8_t)(0x80 | opcode);
  if (count < 126) {
    frame[at++] = (uint8_t)(0x80 | count);
  } else if (count < 65536) {
    frame[at++] = 0x80 | 126;
    frame[at++] = (uint8_t)(count >> 8);
    frame[at++] = (uint8_t)count;
  } else {
    frame[at++] = 0x80 | 127;
    for (int shift = 56; shift >= 0; shift -= 8) frame[at++] = (uint8_t)((uint64_t)count >> shift);
  }
  uint8_t mask[4] = { 0 };
  getentropy(mask, sizeof mask);
  memcpy(frame + at, mask, sizeof mask);
  at += sizeof mask;
  for (size_t i = 0; i < count; i++) frame[at + i] = payload[i] ^ mask[i % 4];
  int put = rae_nw_put(c, frame, at + count);
  free(frame);
  return put;
}

static int rae_nw_put_outgoing(RaeNwConnection* c) {
  AcquireSRWLockExclusive(&c->lock);
  RaeNwItem* items = c->outgoing;
  c->outgoing = NULL;
  c->outgoingTail = NULL;
  ReleaseSRWLockExclusive(&c->lock);
  int put = 1;
  for (RaeNwItem* item = items; item && put; item = item->next) {
    if (!c->webSocket) {
      put = rae_nw_put(c, item->data, (size_t)item->length);
    } else if (item->kind == RAE_NW_OPCODE_CLOSE) {
      uint8_t code[2] = { (uint8_t)(item->code >> 8), (uint8_t)item->code };
      put = rae_nw_put_frame(c, RAE_NW_OPCODE_CLOSE, code, sizeof code);
    } else {
      put = rae_nw_put_frame(c, (int)item->kind, item->data, (size_t)item->length);
    }
  }
  rae_nw_free_items(items);
  return put;
}

/* Take the whole WebSocket frames out of `plain`: RAE_NW_ENDED after the server's close */
static int rae_nw_take_frames(RaeNwConnection* c) {
  size_t used = 0;
  int answer = RAE_NW_OK;
  while (answer == RAE_NW_OK) {
    uint8_t* head = c->plain.data + used;
    size_t left = c->plain.length - used;
    if (left < 2) break;
    int opcode = head[0] & 0x0f;
    int masked = (head[1] & 0x80) != 0;
    uint64_t length = head[1] & 0x7f;
    size_t at = 2;
    int extended = length == 126 ? 2 : length == 127 ? 8 : 0;
    if (left < at + (size_t)extended) break;
    if (extended) {
      length = 0;
      for (int i = 0; i < extended; i++) length = (length << 8) | head[at++];
    }
    if (length > RAE_NW_LARGEST_MESSAGE || length + c->message.length > RAE_NW_LARGEST_MESSAGE) {
      snprintf(c->error, sizeof c->error, "a WebSocket message is too long");
      answer = RAE_NW_REFUSED;
      break;
    }
    uint8_t mask[4] = { 0 };
    if (left < at + (masked ? 4 : 0) + (size_t)length) break;
    if (masked) {
      memcpy(mask, head + at, 4);
      at += 4;
    }
    uint8_t* payload = head + at;
    if (masked) {
      for (uint64_t i = 0; i < length; i++) payload[i] ^= mask[i % 4];
    }
    used += at + (size_t)length;
    if (opcode == RAE_NW_OPCODE_PING) {
      rae_nw_put_frame(c, RAE_NW_OPCODE_PONG, payload, (size_t)length);
    } else if (opcode == RAE_NW_OPCODE_CLOSE) {
      rae_nw_event(c, RAE_NW_EVENT_CLOSED, length >= 2 ? (payload[0] << 8) | payload[1] : 1005, NULL, 0);
      answer = RAE_NW_ENDED;
    } else if (opcode != RAE_NW_OPCODE_PONG) {
      if (opcode != 0) c->messageOpcode = opcode;
      rae_nw_append(&c->message, payload, (size_t)length);
      if (head[0] & 0x80) {
        rae_nw_event(c, RAE_NW_EVENT_MESSAGE, c->messageOpcode, c->message.data, c->message.length);
        c->message.length = 0;
      }
    }
  }
  rae_nw_consume(&c->plain, used);
  return answer;
}

/* Hand what `plain` holds to Rae */
static int rae_nw_deliver(RaeNwConnection* c) {
  if (c->webSocket) return rae_nw_take_frames(c);
  if (c->plain.length > 0) rae_nw_event(c, RAE_NW_EVENT_MESSAGE, 0, c->plain.data, c->plain.length);
  c->plain.length = 0;
  return RAE_NW_OK;
}

static void rae_nw_base64(const uint8_t* bytes, size_t count, char* text) {
  static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  for (size_t i = 0; i < count; i += 3) {
    uint32_t group = (uint32_t)bytes[i] << 16 | (i + 1 < count ? (uint32_t)bytes[i + 1] << 8 : 0) |
                     (i + 2 < count ? bytes[i + 2] : 0);
    *text++ = digits[group >> 18];
    *text++ = digits[(group >> 12) & 63];
    *text++ = i + 1 < count ? digits[(group >> 6) & 63] : '=';
    *text++ = i + 2 < count ? digits[group & 63] : '=';
  }
  *text = '\0';
}

/* The Sec-WebSocket-Accept a server answers `key` with: its SHA-1 with the protocol's constant */
static int rae_nw_accept_of(const char* key, char* text) {
  char joined[128];
  int length = snprintf(joined, sizeof joined, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
  HCRYPTPROV provider = 0;
  HCRYPTHASH hash = 0;
  BYTE digest[20];
  DWORD size = sizeof digest;
  int made = CryptAcquireContextW(&provider, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) &&
             CryptCreateHash(provider, CALG_SHA1, 0, 0, &hash) &&
             CryptHashData(hash, (const BYTE*)joined, (DWORD)length, 0) &&
             CryptGetHashParam(hash, HP_HASHVAL, digest, &size, 0);
  if (hash) CryptDestroyHash(hash);
  if (provider) CryptReleaseContext(provider, 0);
  if (made) rae_nw_base64(digest, sizeof digest, text);
  return made;
}

/* Judge the server's answer to the upgrade, its header lines in `headers` (changed here) */
static int rae_nw_judge_upgrade(RaeNwConnection* c, char* headers, const char* accept) {
  char* line = headers;
  char* end = strstr(line, "\r\n");
  if (end) *end = '\0';
  if (strncmp(line, "HTTP/1.1 101", 12) != 0 || (line[12] != ' ' && line[12] != '\0')) {
    const char* space = strchr(line, ' ');
    int digits = space ? (int)strcspn(space + 1, " ") : 0;
    snprintf(c->error, sizeof c->error, "upgrade refused: %.*s (%.200s)", digits ? digits : 1,
             digits ? space + 1 : "?", line);
    return RAE_NW_REFUSED;
  }
  while (end) {
    line = end + 2;
    end = strstr(line, "\r\n");
    if (end) *end = '\0';
    if (_strnicmp(line, "Sec-WebSocket-Accept:", 21) != 0) continue;
    line += 21;
    line += strspn(line, " \t");
    size_t length = strcspn(line, " \t");
    if (length == strlen(accept) && memcmp(line, accept, length) == 0) return RAE_NW_OK;
  }
  snprintf(c->error, sizeof c->error, "the server's WebSocket answer has no good Sec-WebSocket-Accept");
  return RAE_NW_REFUSED;
}

static int rae_nw_web_socket_handshake(RaeNwConnection* c) {
  uint8_t nonce[16];
  char key[32], accept[32], port[16] = "";
  getentropy(nonce, sizeof nonce);
  rae_nw_base64(nonce, sizeof nonce, key);
  if (!rae_nw_accept_of(key, accept)) {
    rae_nw_error_text(c, GetLastError());
    return RAE_NW_REFUSED;
  }
  if (c->port != (c->secure ? 443 : 80)) snprintf(port, sizeof port, ":%d", c->port);
  int literal = strchr(c->host, ':') != NULL;
  size_t room = strlen(c->path) + sizeof c->host + 256;
  char* request = (char*)malloc(room);
  if (!request) return RAE_NW_REFUSED;
  int length = snprintf(request, room,
                        "GET %s HTTP/1.1\r\nHost: %s%s%s%s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                        "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n",
                        c->path, literal ? "[" : "", c->host, literal ? "]" : "", port, key);
  int put = rae_nw_put(c, request, (size_t)length);
  free(request);
  if (!put) return RAE_NW_REFUSED;
  ULONGLONG deadline = c->handshakeMs > 0 ? GetTickCount64() + (ULONGLONG)c->handshakeMs : 0;
  int waited = RAE_NW_OK;
  for (;;) {
    int read = c->secure ? rae_nw_tls_decrypt(c) : RAE_NW_OK;
    if (read == RAE_NW_REFUSED) return read;
    size_t size = 0;
    for (size_t i = 3; i < c->plain.length && !size; i++) {
      if (memcmp(c->plain.data + i - 3, "\r\n\r\n", 4) == 0) size = i + 1;
    }
    if (size) {
      /* what follows the headers is the first frame, and stays */
      char* headers = (char*)malloc(size + 1);
      if (!headers) return RAE_NW_REFUSED;
      memcpy(headers, c->plain.data, size);
      headers[size] = '\0';
      rae_nw_consume(&c->plain, size);
      int judged = rae_nw_judge_upgrade(c, headers, accept);
      free(headers);
      return judged;
    }
    if (c->plain.length > 65536) {
      snprintf(c->error, sizeof c->error, "the server's WebSocket answer is too long");
      return RAE_NW_REFUSED;
    }
    if (read == RAE_NW_ENDED || waited == RAE_NW_ENDED) {
      snprintf(c->error, sizeof c->error, "the server closed during the WebSocket handshake");
      return RAE_NW_REFUSED;
    }
    waited = rae_nw_exchange(c, deadline);
    if (waited == RAE_NW_TIMED_OUT) {
      snprintf(c->error, sizeof c->error, "no answer to the WebSocket upgrade in %d s", c->handshakeMs / 1000);
      return RAE_NW_REFUSED;
    }
    if (waited != RAE_NW_OK && waited != RAE_NW_ENDED) return waited;
  }
}

/* Send and receive until the server closes, the connection fails or Rae lets go */
static int rae_nw_converse(RaeNwConnection* c) {
  int waited = RAE_NW_OK;
  for (;;) {
    int read = c->secure ? rae_nw_tls_decrypt(c) : RAE_NW_OK;
    int delivered = rae_nw_deliver(c);
    if (delivered == RAE_NW_ENDED) return RAE_NW_OK;
    if (delivered != RAE_NW_OK) return delivered;
    if (read == RAE_NW_REFUSED) return read;
    if (read == RAE_NW_ENDED || waited == RAE_NW_ENDED) {
      if (c->webSocket) {
        snprintf(c->error, sizeof c->error, "the server closed in the middle of a WebSocket frame");
        return RAE_NW_REFUSED;
      }
      rae_nw_event(c, RAE_NW_EVENT_CLOSED, 0, NULL, 0);
      return RAE_NW_OK;
    }
    /* nothing of the program's goes out while TLS changes its keys */
    if (!c->handshaking && !rae_nw_put_outgoing(c)) return RAE_NW_REFUSED;
    waited = rae_nw_exchange(c, 0);
    if (waited != RAE_NW_OK && waited != RAE_NW_ENDED) return waited;
  }
}

/* (_beginthreadex holds the module the code is in, so an app's library stays until this ends) */
static unsigned __stdcall rae_nw_thread(void* argument) {
  RaeNwConnection* c = (RaeNwConnection*)argument;
  int answer = rae_nw_connect_until_released(c);
  if (answer == RAE_NW_OK && c->webSocket) answer = rae_nw_web_socket_handshake(c);
  if (answer == RAE_NW_OK) {
    /* The path is told once, as on Android: Windows' changes of network are not followed yet */
    rae_nw_event(c, RAE_NW_EVENT_PATH, 1, "other", 5);
    rae_nw_event(c, RAE_NW_EVENT_READY, 0, NULL, 0);
    answer = rae_nw_converse(c);
  }
  if (answer != RAE_NW_OK && answer != RAE_NW_RELEASED) rae_nw_event_error(c, RAE_NW_EVENT_FAILED);
  rae_nw_disconnect(c);
  free(c->in.data);
  free(c->out.data);
  free(c->plain.data);
  free(c->message.data);
  rae_nw_let_go(c, 1);
  return 0;
}

/* ---- what lib/net/NetworkConnection.rae calls ---- */

/* Split a ws:// or wss:// URL into the connection's parts: 0 when it is not one */
static int rae_nw_read_url(RaeNwConnection* c, const char* url) {
  if (strncmp(url, "wss://", 6) == 0) {
    c->secure = 1;
    url += 6;
  } else if (strncmp(url, "ws://", 5) == 0) {
    url += 5;
  } else {
    return 0;
  }
  size_t authority = strcspn(url, "/?#");
  const char* host = url;
  size_t length = strcspn(url, ":/?#");
  const char* after = url + length;
  if (url[0] == '[') {
    /* an IPv6 address */
    host = url + 1;
    length = strcspn(host, "]");
    after = host + length + 1;
    if (length + 2 > authority) return 0;
  }
  if (length == 0 || length >= sizeof c->host) return 0;
  memcpy(c->host, host, length);
  c->host[length] = '\0';
  c->port = *after == ':' ? atoi(after + 1) : c->secure ? 443 : 80;
  const char* path = url + authority;
  size_t pathLength = strcspn(path, "#");
  c->path = (char*)malloc(pathLength + 2);
  if (!c->path) return 0;
  snprintf(c->path, pathLength + 2, "%s%.*s", path[0] == '/' ? "" : "/", (int)pathLength, path);
  return 1;
}

static int64_t rae_nw_open(const char* host, int64_t port, const char* url, int64_t mode, int insecure,
                           const uint8_t* anchor, int64_t anchorCount, int64_t handshakeMs) {
  rae_net_start();
  RaeNwConnection* c = (RaeNwConnection*)calloc(1, sizeof *c);
  if (!c) return 0;
  InitializeSRWLock(&c->lock);
  InitializeConditionVariable(&c->arrived);
  c->socket = INVALID_SOCKET;
  c->insecure = insecure;
  c->handshakeMs = (int)handshakeMs;
  int usable = 1;
  if (mode == RAE_NW_MODE_WEB_SOCKET) {
    c->webSocket = 1;
    usable = rae_nw_read_url(c, url);
  } else {
    c->secure = mode == RAE_NW_MODE_TLS;
    c->port = (int)port;
    usable = snprintf(c->host, sizeof c->host, "%s", host) < (int)sizeof c->host;
  }
  if (usable && anchor) {
    c->anchor = (uint8_t*)malloc((size_t)anchorCount);
    if (c->anchor) memcpy(c->anchor, anchor, (size_t)anchorCount);
    c->anchorCount = anchorCount;
    usable = c->anchor != NULL;
  }
  c->wake = usable ? rae_net_wake_socket() : INVALID_SOCKET;
  uintptr_t thread = 0;
  if (c->wake != INVALID_SOCKET) {
    thread = _beginthreadex(NULL, 1024 * 1024, rae_nw_thread, c, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
  }
  if (!thread) {
    rae_nw_free_connection(c);
    return 0;
  }
  CloseHandle((HANDLE)thread);
  return (int64_t)(intptr_t)c;
}

int64_t rae_ext_Nw_connect(uint8_t* hostZ, int64_t port, uint8_t* urlZ, int64_t mode, int64_t insecure, int64_t handshakeMs) {
  return rae_nw_open((const char*)hostZ, port, (const char*)urlZ, mode, insecure != 0, NULL, 0, handshakeMs);
}

/* The server's certificate is also trusted when `anchor` (a CA certificate, DER) issued its chain.
 * 0 when the anchor is not a certificate, so a caller never connects checked less than it asked. */
int64_t rae_ext_Nw_connectTrusting(uint8_t* hostZ, int64_t port, uint8_t* urlZ, int64_t mode, uint8_t* anchor, int64_t anchorCount, int64_t handshakeMs) {
  if (!anchor || anchorCount <= 0 || !rae_nw_is_certificate(anchor, anchorCount)) return 0;
  return rae_nw_open((const char*)hostZ, port, (const char*)urlZ, mode, 0, anchor, anchorCount, handshakeMs);
}

int64_t rae_ext_Nw_send(int64_t handle, uint8_t* bytes, int64_t offset, int64_t count, int64_t opcode, int64_t closeCode) {
  RaeNwConnection* c = (RaeNwConnection*)(intptr_t)handle;
  if (!c || count < 0) return -1;
  RaeNwItem* item = rae_nw_item(opcode, closeCode, count > 0 ? bytes + offset : NULL, (size_t)count);
  if (!item) return -1;
  AcquireSRWLockExclusive(&c->lock);
  int finished = c->finished;
  if (!finished) {
    if (c->outgoingTail) c->outgoingTail->next = item; else c->outgoing = item;
    c->outgoingTail = item;
    rae_net_wake(c->wake);
  }
  ReleaseSRWLockExclusive(&c->lock);
  if (finished) rae_nw_free_item(item);
  return finished ? -1 : 0;
}

int64_t rae_ext_Nw_nextEvent(int64_t handle, int64_t timeoutMs) {
  RaeNwConnection* c = (RaeNwConnection*)(intptr_t)handle;
  if (!c) return 0;
  ULONGLONG deadline = GetTickCount64() + (ULONGLONG)(timeoutMs > 0 ? timeoutMs : 0);
  AcquireSRWLockExclusive(&c->lock);
  rae_nw_free_item(c->current);
  c->current = NULL;
  while (!c->head) {
    int left = rae_nw_left_ms(deadline);
    if (left <= 0) break;
    SleepConditionVariableSRW(&c->arrived, &c->lock, (DWORD)left, 0);
  }
  int64_t kind = 0;
  if (c->head) {
    c->current = c->head;
    c->head = c->head->next;
    if (!c->head) c->tail = NULL;
    kind = c->current->kind;
  }
  ReleaseSRWLockExclusive(&c->lock);
  return kind;
}

int64_t rae_ext_Nw_eventCode(int64_t handle) {
  RaeNwConnection* c = (RaeNwConnection*)(intptr_t)handle;
  return c && c->current ? c->current->code : 0;
}

int64_t rae_ext_Nw_eventLength(int64_t handle) {
  RaeNwConnection* c = (RaeNwConnection*)(intptr_t)handle;
  return c && c->current ? c->current->length : 0;
}

void rae_ext_Nw_eventCopy(int64_t handle, uint8_t* into) {
  RaeNwConnection* c = (RaeNwConnection*)(intptr_t)handle;
  if (c && c->current && c->current->length > 0) memcpy(into, c->current->data, (size_t)c->current->length);
}

/* Close now: the events stop, and the memory goes when the thread has ended */
void rae_ext_Nw_release(int64_t handle) {
  RaeNwConnection* c = (RaeNwConnection*)(intptr_t)handle;
  if (c) rae_nw_let_go(c, 0);
}
