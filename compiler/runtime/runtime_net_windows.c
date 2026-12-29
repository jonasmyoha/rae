/* Windows' half of runtime_net.c: the same functions over Winsock (included by it).
 *
 * Platform reason: Winsock is not POSIX sockets. Its handles are not file descriptors, its errors
 * come from WSAGetLastError and have numbers of their own (Rae compares them only through
 * rae_ext_NetSys_constant), a library start-up comes before the first call, and it has neither
 * fcntl nor recvmsg. Each function makes one call and answers its result or the negated error, as
 * runtime_net.c says.
 *
 * The readiness poller answers as the kqueue one does (lib/net/NetSystem.rae `hasInterestQueue`):
 * see "the poller" below. */

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <mstcpip.h>

/* The poller's event filters and flags: Rae only compares them, so any numbers do */
#define RAE_NET_FILTER_READ 1
#define RAE_NET_FILTER_WRITE 2
#define RAE_NET_FILTER_USER 3
#define RAE_NET_CHANGE_ADD 1
#define RAE_NET_CHANGE_DELETE 2
#define RAE_NET_FLAG_END_OF_FILE 1
#define RAE_NET_FLAG_ERROR 2

int64_t rae_ext_NetSys_constant(int64_t which) {
  switch (which) {
    case 0: return WSAEWOULDBLOCK;
    case 1: return WSAEWOULDBLOCK;
    case 2: return WSAEINTR;
    /* what a non-blocking connect that goes on answers */
    case 3: return WSAEWOULDBLOCK;
    case 4: return WSAEADDRINUSE;
    case 5: return WSAECONNREFUSED;
    case 6: return WSAECONNRESET;
    /* a send or receive on a connection that is gone */
    case 7: return WSAECONNABORTED;
    case 8: return WSAEADDRNOTAVAIL;
    case 9: return WSAEAFNOSUPPORT;
    case 10: return WSAEMFILE;
    case 11: return WSAENOBUFS;
    /* what accept answers for a peer that gave up first */
    case 12: return WSAECONNRESET;
    case 13: return SOL_SOCKET;
    /* SO_REUSEADDR lets another program take a listening port over here. A restarted server can
     * bind again without it, so a listener asks for the opposite: the port is its own */
    case 14: return (int)SO_EXCLUSIVEADDRUSE;
    case 15: return -1;
    case 16: return IPPROTO_TCP;
    case 17: return TCP_NODELAY;
    /* setFileFlags' one flag */
    case 18: return 1;
    case 19: return 0;
    case 20: return POLLIN;
    case 21: return POLLOUT;
    case 22: return RAE_NET_RECORD_BYTES;
    case 23: return RAE_NET_RESOLVE_FAILED;
    case 24: return RAE_NET_UNSUPPORTED;
    case 25: return SOMAXCONN;
    case 26: return RAE_NET_FILTER_READ;
    case 27: return RAE_NET_FILTER_WRITE;
    case 28: return RAE_NET_CHANGE_ADD;
    case 29: return RAE_NET_CHANGE_DELETE;
    case 30: return RAE_NET_FLAG_END_OF_FILE;
    case 31: return RAE_NET_FLAG_ERROR;
    case 32: return RAE_NET_MAX_WAIT_EVENTS;
    case 41: return RAE_NET_FILTER_USER;
    case 42: return RAE_NET_CHANGE_ADD;
    case 43: return WSAEMSGSIZE;
    default: return -1;
  }
}

static int64_t rae_net_error(void) { return -(int64_t)WSAGetLastError(); }

/* Winsock wants a start-up call before any other; the system ends it with the process */
static void rae_net_start_once(void) {
  WSADATA data;
  WSAStartup(MAKEWORD(2, 2), &data);
}

static void rae_net_start(void) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, rae_net_start_once);
}

int64_t rae_ext_NetSys_resolve(rae_String host, int64_t port, rae_Bool passive, rae_Bool datagram, uint8_t* records, int64_t maxRecords) {
  rae_net_start();
  char service[16];
  snprintf(service, sizeof service, "%lld", (long long)port);
  char name[256];
  const char* node = NULL;
  if (host.data && host.len > 0) {
    if (host.len >= (int64_t)sizeof name) return RAE_NET_RESOLVE_FAILED;
    memcpy(name, host.data, (size_t)host.len);
    name[host.len] = '\0';
    node = name;
  }
  struct addrinfo hints;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = datagram ? SOCK_DGRAM : SOCK_STREAM;
  hints.ai_protocol = datagram ? IPPROTO_UDP : IPPROTO_TCP;
  hints.ai_flags = passive ? AI_PASSIVE : 0;
  struct addrinfo* addresses = NULL;
  if (getaddrinfo(node, service, &hints, &addresses) != 0) return RAE_NET_RESOLVE_FAILED;
  int64_t count = 0;
  for (struct addrinfo* a = addresses; a && count < maxRecords; a = a->ai_next) {
    if (a->ai_addrlen > RAE_NET_RECORD_BYTES - RAE_NET_RECORD_HEADER) continue;
    uint8_t* record = records + count * RAE_NET_RECORD_BYTES;
    int32_t header[4] = { a->ai_family, a->ai_socktype, a->ai_protocol, (int32_t)a->ai_addrlen };
    memcpy(record, header, sizeof header);
    memcpy(record + RAE_NET_RECORD_HEADER, a->ai_addr, a->ai_addrlen);
    count++;
  }
  freeaddrinfo(addresses);
  return count;
}

static const int32_t* rae_net_record_header(const uint8_t* records, int64_t index) {
  return (const int32_t*)(const void*)(records + index * RAE_NET_RECORD_BYTES);
}

/* A socket that starts as it does on other systems: an IPv6 one takes IPv4 peers too, and a UDP
 * one does not fail its next receive because an earlier datagram reached nobody */
int64_t rae_ext_NetSys_socketFor(uint8_t* records, int64_t index) {
  const int32_t* header = rae_net_record_header(records, index);
  SOCKET made = socket(header[0], header[1], header[2]);
  if (made == INVALID_SOCKET) return rae_net_error();
  if (header[0] == AF_INET6) {
    DWORD only = 0;
    setsockopt(made, IPPROTO_IPV6, IPV6_V6ONLY, (const char*)&only, sizeof only);
  }
  if (header[1] == SOCK_DGRAM) {
    BOOL report = FALSE;
    DWORD unused = 0;
    WSAIoctl(made, SIO_UDP_CONNRESET, &report, sizeof report, NULL, 0, &unused, NULL, NULL);
  }
  return (int64_t)made;
}

int64_t rae_ext_NetSys_bindTo(int64_t fd, uint8_t* records, int64_t index) {
  const int32_t* header = rae_net_record_header(records, index);
  const uint8_t* address = records + index * RAE_NET_RECORD_BYTES + RAE_NET_RECORD_HEADER;
  return bind((SOCKET)fd, (const struct sockaddr*)(const void*)address, header[3]) == 0 ? 0 : rae_net_error();
}

/* Windows asks a port that refused it twice more, half a second apart, before it says so. On this
 * machine itself the first answer is the answer: a connect to it asks once. */
static void rae_net_refuse_at_once(SOCKET fd, const struct sockaddr* address) {
  const struct sockaddr_in* ipv4 = (const struct sockaddr_in*)(const void*)address;
  const struct sockaddr_in6* ipv6 = (const struct sockaddr_in6*)(const void*)address;
  int local = address->sa_family == AF_INET ? (ntohl(ipv4->sin_addr.s_addr) >> 24) == 127
              : address->sa_family == AF_INET6 && IN6_IS_ADDR_LOOPBACK(&ipv6->sin6_addr);
  if (!local) return;
  TCP_INITIAL_RTO_PARAMETERS once = { TCP_INITIAL_RTO_UNSPECIFIED_RTT, TCP_INITIAL_RTO_NO_SYN_RETRANSMISSIONS };
  DWORD unused = 0;
  WSAIoctl(fd, SIO_TCP_INITIAL_RTO, &once, sizeof once, NULL, 0, &unused, NULL, NULL);
}

int64_t rae_ext_NetSys_connectTo(int64_t fd, uint8_t* records, int64_t index) {
  const int32_t* header = rae_net_record_header(records, index);
  const uint8_t* address = records + index * RAE_NET_RECORD_BYTES + RAE_NET_RECORD_HEADER;
  rae_net_refuse_at_once((SOCKET)fd, (const struct sockaddr*)(const void*)address);
  return connect((SOCKET)fd, (const struct sockaddr*)(const void*)address, header[3]) == 0 ? 0 : rae_net_error();
}

int64_t rae_ext_NetSys_listen(int64_t fd, int64_t backlog) {
  return listen((SOCKET)fd, (int)backlog) == 0 ? 0 : rae_net_error();
}

int64_t rae_ext_NetSys_accept(int64_t fd) {
  SOCKET accepted = accept((SOCKET)fd, NULL, NULL);
  return accepted != INVALID_SOCKET ? (int64_t)accepted : rae_net_error();
}

/* A socket's mode can be set here, not read */
int64_t rae_ext_NetSys_getFileFlags(int64_t fd) {
  (void)fd;
  return 0;
}

int64_t rae_ext_NetSys_setFileFlags(int64_t fd, int64_t flags) {
  u_long nonBlocking = (flags & 1) != 0;
  return ioctlsocket((SOCKET)fd, FIONBIO, &nonBlocking) == 0 ? 0 : rae_net_error();
}

int64_t rae_ext_NetSys_setCloseOnExec(int64_t fd) {
  return SetHandleInformation((HANDLE)(intptr_t)fd, HANDLE_FLAG_INHERIT, 0) ? 0 : -(int64_t)GetLastError();
}

int64_t rae_ext_NetSys_setIntOption(int64_t fd, int64_t level, int64_t option, int64_t value) {
  int optionValue = (int)value;
  return setsockopt((SOCKET)fd, (int)level, (int)option, (const char*)&optionValue, sizeof optionValue) == 0
             ? 0 : rae_net_error();
}

int64_t rae_ext_NetSys_socketError(int64_t fd) {
  int code = 0;
  int length = sizeof code;
  return getsockopt((SOCKET)fd, SOL_SOCKET, SO_ERROR, (char*)&code, &length) == 0 ? code : rae_net_error();
}

/* A length is an int here: a larger one is cut, and the caller goes on with the rest */
static int rae_net_length(int64_t count) { return count > INT_MAX ? INT_MAX : (int)count; }

int64_t rae_ext_NetSys_receive(int64_t fd, uint8_t* buffer, int64_t offset, int64_t maxBytes) {
  int got = recv((SOCKET)fd, (char*)buffer + offset, rae_net_length(maxBytes), 0);
  return got >= 0 ? got : rae_net_error();
}

int64_t rae_ext_NetSys_send(int64_t fd, uint8_t* buffer, int64_t offset, int64_t count, int64_t flags) {
  int sent = send((SOCKET)fd, (const char*)buffer + offset, rae_net_length(count), (int)flags);
  return sent >= 0 ? sent : rae_net_error();
}

int64_t rae_ext_NetSys_sendText(int64_t fd, rae_String text, int64_t flags) {
  int sent = send((SOCKET)fd, (const char*)text.data, rae_net_length(text.len), (int)flags);
  return sent >= 0 ? sent : rae_net_error();
}

int64_t rae_ext_NetSys_pollOne(int64_t fd, int64_t events, int64_t timeoutMs) {
  WSAPOLLFD waitFor = { .fd = (SOCKET)fd, .events = (SHORT)events, .revents = 0 };
  int ready = WSAPoll(&waitFor, 1, (INT)timeoutMs);
  return ready >= 0 ? ready : rae_net_error();
}

static int rae_net_words_from_address(const struct sockaddr_storage* address, int64_t* words) {
  memset(words, 0, 5 * sizeof(int64_t));
  if (address->ss_family == AF_INET) {
    const struct sockaddr_in* ipv4 = (const struct sockaddr_in*)(const void*)address;
    words[0] = 4;
    words[2] = (int64_t)ntohl(ipv4->sin_addr.s_addr);
    words[3] = ntohs(ipv4->sin_port);
  } else if (address->ss_family == AF_INET6) {
    const struct sockaddr_in6* ipv6 = (const struct sockaddr_in6*)(const void*)address;
    uint64_t high = 0, low = 0;
    for (int i = 0; i < 8; i++) high = (high << 8) | ipv6->sin6_addr.s6_addr[i];
    for (int i = 8; i < 16; i++) low = (low << 8) | ipv6->sin6_addr.s6_addr[i];
    words[0] = 6;
    words[1] = (int64_t)high;
    words[2] = (int64_t)low;
    words[3] = ntohs(ipv6->sin6_port);
    words[4] = (int64_t)ipv6->sin6_scope_id;
  }
  return words[0] != 0;
}

static int rae_net_address_from_words(struct sockaddr_storage* address, int64_t family, int64_t high, int64_t low, int64_t port, int64_t scopeId) {
  memset(address, 0, sizeof *address);
  if (family == 4) {
    struct sockaddr_in* ipv4 = (struct sockaddr_in*)(void*)address;
    ipv4->sin_family = AF_INET;
    ipv4->sin_port = htons((uint16_t)port);
    ipv4->sin_addr.s_addr = htonl((uint32_t)low);
    return sizeof *ipv4;
  }
  if (family == 6) {
    struct sockaddr_in6* ipv6 = (struct sockaddr_in6*)(void*)address;
    ipv6->sin6_family = AF_INET6;
    ipv6->sin6_port = htons((uint16_t)port);
    ipv6->sin6_scope_id = (uint32_t)scopeId;
    for (int i = 0; i < 8; i++) ipv6->sin6_addr.s6_addr[i] = (uint8_t)((uint64_t)high >> (56 - 8 * i));
    for (int i = 0; i < 8; i++) ipv6->sin6_addr.s6_addr[8 + i] = (uint8_t)((uint64_t)low >> (56 - 8 * i));
    return sizeof *ipv6;
  }
  return 0;
}

int64_t rae_ext_NetSys_recordAddress(uint8_t* records, int64_t index, int64_t* words) {
  const int32_t* header = rae_net_record_header(records, index);
  struct sockaddr_storage address;
  memset(&address, 0, sizeof address);
  size_t length = (size_t)header[3] < sizeof address ? (size_t)header[3] : sizeof address;
  memcpy(&address, records + index * RAE_NET_RECORD_BYTES + RAE_NET_RECORD_HEADER, length);
  return rae_net_words_from_address(&address, words) ? 0 : -WSAEAFNOSUPPORT;
}

int64_t rae_ext_NetSys_sendTo(int64_t fd, uint8_t* buffer, int64_t offset, int64_t count, int64_t flags, int64_t family, int64_t high, int64_t low, int64_t port, int64_t scopeId) {
  struct sockaddr_storage address;
  int length = rae_net_address_from_words(&address, family, high, low, port, scopeId);
  if (length == 0) return -WSAEAFNOSUPPORT;
  int sent = sendto((SOCKET)fd, (const char*)buffer + offset, rae_net_length(count), (int)flags,
                    (struct sockaddr*)&address, length);
  return sent >= 0 ? sent : rae_net_error();
}

/* A datagram that did not fit is an error here (WSAEMSGSIZE) with the buffer filled */
int64_t rae_ext_NetSys_receiveFrom(int64_t fd, uint8_t* buffer, int64_t offset, int64_t maxBytes, int64_t* words) {
  struct sockaddr_storage address;
  memset(&address, 0, sizeof address);
  int length = sizeof address;
  int got = recvfrom((SOCKET)fd, (char*)buffer + offset, rae_net_length(maxBytes), 0, (struct sockaddr*)&address, &length);
  int cut = got < 0 && WSAGetLastError() == WSAEMSGSIZE;
  if (got < 0 && !cut) return rae_net_error();
  rae_net_words_from_address(&address, words);
  words[5] = cut;
  return cut ? rae_net_length(maxBytes) : got;
}

int64_t rae_ext_NetSys_localPort(int64_t fd) {
  struct sockaddr_storage address;
  int length = sizeof address;
  if (getsockname((SOCKET)fd, (struct sockaddr*)&address, &length) != 0) return rae_net_error();
  if (address.ss_family == AF_INET) return ntohs(((struct sockaddr_in*)&address)->sin_port);
  if (address.ss_family == AF_INET6) return ntohs(((struct sockaddr_in6*)&address)->sin6_port);
  return -WSAEAFNOSUPPORT;
}

int64_t rae_ext_NetSys_peerAddress(int64_t fd, uint8_t* out, int64_t cap) {
  struct sockaddr_storage address;
  int length = sizeof address;
  if (!out || cap <= 0) return -WSAEINVAL;
  if (getpeername((SOCKET)fd, (struct sockaddr*)&address, &length) != 0) return rae_net_error();
  char text[INET6_ADDRSTRLEN];
  const char* written = NULL;
  if (address.ss_family == AF_INET) {
    written = inet_ntop(AF_INET, &((struct sockaddr_in*)&address)->sin_addr, text, sizeof text);
  } else if (address.ss_family == AF_INET6) {
    struct in6_addr* six = &((struct sockaddr_in6*)&address)->sin6_addr;
    written = IN6_IS_ADDR_V4MAPPED(six) ? inet_ntop(AF_INET, &six->s6_addr[12], text, sizeof text)
                                        : inet_ntop(AF_INET6, six, text, sizeof text);
  } else {
    return -WSAEAFNOSUPPORT;
  }
  if (!written) return rae_net_error();
  size_t count = strlen(text);
  if ((int64_t)count > cap) count = (size_t)cap;
  memcpy(out, text, count);
  return (int64_t)count;
}

/* ---- the poller --------------------------------------------------------------------------------
 *
 * Windows has no kernel object that keeps a set of sockets to watch, as kqueue and epoll do (the
 * documented one, ProcessSocketNotifications, needs Windows 11): WSAPoll takes the whole list with
 * every call. So the list is kept here, with what the kernel does for the other two: a change from
 * another thread reaches a wait that is going on, and a closed socket leaves every poller. A wait
 * looks at every watched socket, so its cost grows with their number. */

typedef struct RaeNetPoller {
  pthread_mutex_t lock;
  /* A UDP socket connected to itself, first in `polls`: a byte sent to it ends a wait */
  SOCKET wake;
  WSAPOLLFD* polls;
  int count;
  int capacity;
  /* The wait's own copy of `polls`, so changes need not wait for it */
  WSAPOLLFD* waited;
  int waitedCapacity;
  /* Where the next wait's report starts, so many busy sockets all get their turn */
  int first;
  int waiting;
  int triggered;
  struct RaeNetPoller* next;
} RaeNetPoller;

static pthread_mutex_t g_rae_net_pollers_lock = PTHREAD_MUTEX_INITIALIZER;
static RaeNetPoller* g_rae_net_pollers = NULL;

/* A loopback UDP socket connected to itself, non-blocking: INVALID_SOCKET when there is none */
static SOCKET rae_net_wake_socket(void) {
  SOCKET wake = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (wake == INVALID_SOCKET) return wake;
  struct sockaddr_in address;
  memset(&address, 0, sizeof address);
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int length = sizeof address;
  u_long nonBlocking = 1;
  if (bind(wake, (struct sockaddr*)&address, sizeof address) != 0 ||
      getsockname(wake, (struct sockaddr*)&address, &length) != 0 ||
      connect(wake, (struct sockaddr*)&address, sizeof address) != 0 ||
      ioctlsocket(wake, FIONBIO, &nonBlocking) != 0) {
    closesocket(wake);
    return INVALID_SOCKET;
  }
  SetHandleInformation((HANDLE)wake, HANDLE_FLAG_INHERIT, 0);
  return wake;
}

static void rae_net_wake(SOCKET wake) { send(wake, "", 1, 0); }

static void rae_net_wake_drain(SOCKET wake) {
  char bytes[16];
  while (recv(wake, bytes, sizeof bytes, 0) > 0) {}
}

static int rae_net_poller_grow(WSAPOLLFD** list, int* capacity, int needed) {
  if (needed <= *capacity) return 1;
  int grown = *capacity ? *capacity * 2 : 16;
  while (grown < needed) grown *= 2;
  WSAPOLLFD* moved = (WSAPOLLFD*)realloc(*list, (size_t)grown * sizeof **list);
  if (!moved) return 0;
  *list = moved;
  *capacity = grown;
  return 1;
}

static int rae_net_poller_find(const RaeNetPoller* poller, SOCKET fd) {
  for (int i = 1; i < poller->count; i++) {
    if (poller->polls[i].fd == fd) return i;
  }
  return -1;
}

static void rae_net_poller_drop(RaeNetPoller* poller, int index) {
  poller->polls[index] = poller->polls[--poller->count];
}

int64_t rae_ext_NetSys_pollerCreate(void) {
  rae_net_start();
  RaeNetPoller* poller = (RaeNetPoller*)calloc(1, sizeof *poller);
  if (!poller) return -WSAENOBUFS;
  poller->wake = rae_net_wake_socket();
  if (poller->wake == INVALID_SOCKET || !rae_net_poller_grow(&poller->polls, &poller->capacity, 1)) {
    int64_t error = poller->wake == INVALID_SOCKET ? rae_net_error() : -WSAENOBUFS;
    if (poller->wake != INVALID_SOCKET) closesocket(poller->wake);
    free(poller);
    return error;
  }
  poller->polls[0] = (WSAPOLLFD){ .fd = poller->wake, .events = POLLIN, .revents = 0 };
  poller->count = 1;
  pthread_mutex_init(&poller->lock, NULL);
  pthread_mutex_lock(&g_rae_net_pollers_lock);
  poller->next = g_rae_net_pollers;
  g_rae_net_pollers = poller;
  pthread_mutex_unlock(&g_rae_net_pollers_lock);
  return (int64_t)(intptr_t)poller;
}

int64_t rae_ext_NetSys_pollerClose(int64_t queue) {
  RaeNetPoller* poller = (RaeNetPoller*)(intptr_t)queue;
  pthread_mutex_lock(&g_rae_net_pollers_lock);
  RaeNetPoller** link = &g_rae_net_pollers;
  while (*link && *link != poller) link = &(*link)->next;
  if (*link) *link = poller->next;
  pthread_mutex_unlock(&g_rae_net_pollers_lock);
  closesocket(poller->wake);
  pthread_mutex_destroy(&poller->lock);
  free(poller->polls);
  free(poller->waited);
  free(poller);
  return 0;
}

int64_t rae_ext_NetSys_pollerChange(int64_t queue, int64_t fd, int64_t filter, int64_t flags) {
  RaeNetPoller* poller = (RaeNetPoller*)(intptr_t)queue;
  /* the poller's user event needs no adding: a trigger is always reported */
  if (filter == RAE_NET_FILTER_USER) return 0;
  SHORT direction = filter == RAE_NET_FILTER_READ ? POLLIN : POLLOUT;
  int64_t answer = 0;
  pthread_mutex_lock(&poller->lock);
  int index = rae_net_poller_find(poller, (SOCKET)fd);
  if (flags == RAE_NET_CHANGE_ADD) {
    if (index >= 0) {
      poller->polls[index].events |= direction;
    } else if (rae_net_poller_grow(&poller->polls, &poller->capacity, poller->count + 1)) {
      poller->polls[poller->count++] = (WSAPOLLFD){ .fd = (SOCKET)fd, .events = direction, .revents = 0 };
    } else {
      answer = -WSAENOBUFS;
    }
  } else if (index < 0 || (poller->polls[index].events & direction) == 0) {
    answer = -WSAENOTSOCK;
  } else {
    poller->polls[index].events &= (SHORT)~direction;
    if (poller->polls[index].events == 0) rae_net_poller_drop(poller, index);
  }
  if (poller->waiting) rae_net_wake(poller->wake);
  pthread_mutex_unlock(&poller->lock);
  return answer;
}

int64_t rae_ext_NetSys_pollerTrigger(int64_t queue, int64_t ident) {
  RaeNetPoller* poller = (RaeNetPoller*)(intptr_t)queue;
  (void)ident;
  pthread_mutex_lock(&poller->lock);
  poller->triggered = 1;
  rae_net_wake(poller->wake);
  pthread_mutex_unlock(&poller->lock);
  return 0;
}

/* Write one socket's result as (handle, filter, flags), once per watched direction: how many */
static int rae_net_poller_report(const WSAPOLLFD* polled, int64_t* events, int room) {
  int64_t flags = 0;
  if (polled->revents & POLLHUP) flags |= RAE_NET_FLAG_END_OF_FILE;
  if (polled->revents & POLLERR) flags |= RAE_NET_FLAG_ERROR | RAE_NET_FLAG_END_OF_FILE;
  int count = 0;
  for (int64_t filter = RAE_NET_FILTER_READ; filter <= RAE_NET_FILTER_WRITE && count < room; filter++) {
    SHORT direction = filter == RAE_NET_FILTER_READ ? POLLIN : POLLOUT;
    if ((polled->events & direction) == 0) continue;
    if ((polled->revents & direction) == 0 && flags == 0) continue;
    events[count * 3] = (int64_t)polled->fd;
    events[count * 3 + 1] = filter;
    events[count * 3 + 2] = flags;
    count++;
  }
  return count;
}

int64_t rae_ext_NetSys_pollerWait(int64_t queue, int64_t* events, int64_t maxEvents, int64_t timeoutMs) {
  RaeNetPoller* poller = (RaeNetPoller*)(intptr_t)queue;
  int capacity = maxEvents < RAE_NET_MAX_WAIT_EVENTS ? (int)maxEvents : RAE_NET_MAX_WAIT_EVENTS;
  ULONGLONG deadline = GetTickCount64() + (ULONGLONG)(timeoutMs > 0 ? timeoutMs : 0);
  for (;;) {
    pthread_mutex_lock(&poller->lock);
    int watched = poller->count;
    if (!rae_net_poller_grow(&poller->waited, &poller->waitedCapacity, watched)) {
      pthread_mutex_unlock(&poller->lock);
      return -WSAENOBUFS;
    }
    memcpy(poller->waited, poller->polls, (size_t)watched * sizeof *poller->polls);
    poller->waiting = 1;
    pthread_mutex_unlock(&poller->lock);

    ULONGLONG now = GetTickCount64();
    int left = timeoutMs < 0 ? -1 : now < deadline ? (int)(deadline - now) : 0;
    int ready = WSAPoll(poller->waited, (ULONG)watched, left);
    int64_t error = ready < 0 ? rae_net_error() : 0;

    pthread_mutex_lock(&poller->lock);
    poller->waiting = 0;
    if (ready > 0 && poller->waited[0].revents) rae_net_wake_drain(poller->wake);
    int count = 0;
    if (error == 0 && poller->triggered && capacity > 0) {
      poller->triggered = 0;
      events[0] = 0;
      events[1] = RAE_NET_FILTER_USER;
      events[2] = 0;
      count = 1;
    }
    int others = watched - 1;
    for (int step = 0; ready > 0 && step < others; step++) {
      int index = 1 + (poller->first + step) % others;
      const WSAPOLLFD* polled = &poller->waited[index];
      if (!polled->revents) continue;
      if (count >= capacity) {
        poller->first = index - 1;
        break;
      }
      /* Forgotten or closed while this waited: nothing to report */
      int current = rae_net_poller_find(poller, polled->fd);
      if (current < 0) continue;
      if (polled->revents & POLLNVAL) {
        rae_net_poller_drop(poller, current);
        continue;
      }
      WSAPOLLFD still = *polled;
      still.events &= poller->polls[current].events;
      count += rae_net_poller_report(&still, events + count * 3, capacity - count);
    }
    pthread_mutex_unlock(&poller->lock);
    if (error != 0) return error;
    if (count > 0) return count;
    if (timeoutMs >= 0 && GetTickCount64() >= deadline) return 0;
  }
}

/* closesocket; and, as the other kernels do, the socket leaves every poller (first, so its number
 * cannot be a new socket's before it has) */
int64_t rae_ext_NetSys_close(int64_t fd) {
  pthread_mutex_lock(&g_rae_net_pollers_lock);
  for (RaeNetPoller* poller = g_rae_net_pollers; poller; poller = poller->next) {
    pthread_mutex_lock(&poller->lock);
    int index = rae_net_poller_find(poller, (SOCKET)fd);
    if (index >= 0) rae_net_poller_drop(poller, index);
    if (index >= 0 && poller->waiting) rae_net_wake(poller->wake);
    pthread_mutex_unlock(&poller->lock);
  }
  pthread_mutex_unlock(&g_rae_net_pollers_lock);
  return closesocket((SOCKET)fd) == 0 ? 0 : rae_net_error();
}
