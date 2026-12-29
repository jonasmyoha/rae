# Client connections through the system's network stack

`lib/net/NetworkConnection` opens a client connection the way the platform
wants a client to. On Apple (iOS, macOS) that is Network.framework, not BSD
sockets: it brings up the cellular radio and VPN on demand, follows the
network from Wi-Fi to cellular, checks TLS against the system trust store, and
reports the path. On Android it is Java's sockets and TLS, which check the
system trust store and the name in the certificate. On Windows it is Winsock and
Schannel, Windows' own TLS, which check the system's certificate store and the
name. On Android and Windows a `pathChanged` event
comes once, when the connection is made (status satisfied, interface `other`):
it does not follow the network yet. `lib/net/HttpGet` fetches a URL over it. (`lib/net/Tcp` stays
the server side's BSD sockets.)

## Connections

| call | what |
|---|---|
| `networkConnectTls(host, port)` | TLS, certificate checked against the system trust store |
| `networkConnectWebSocket(url)` | a WebSocket client to `ws://` or `wss://`; pings answered on their own |
| `networkConnectWebSocketWithin(url, handshakeMs)` | the same, its upgrade allowed `handshakeMs` unanswered (15 s above) |
| `networkConnectTcp(host, port)` | plain TCP (a local server, a test) |
| `networkConnectTlsInsecure(host, port)` | TLS accepting any certificate: tests against a self-signed server only |
| `networkConnectTlsTrusting(host, port, anchorDer)`, `networkConnectWebSocketTrusting(url, anchorDer)` | TLS / a WebSocket that also trusts the CA certificate `anchorDer` (DER: `networkCertificateDer(pem)`), besides the system's trust store: a server with a CA of its own (a local test CA, a private host). The chain is checked as usual, name and dates; on Apple since 0.4.328, and on Windows (on Android it does not open: its Java side needs a TrustManager for it). A certificate it refuses is a `waiting` event with the reason, as Network.framework reports it, not `failed` (on Windows it is `failed`) |
| `networkSend` / `networkSendText` | bytes / text (a WebSocket: one binary / text message) |
| `networkSendClose(connection, code)` | a WebSocket close (1000: normal) |
| `networkNextEvent(connection, timeoutMs)` | the next event, waiting up to `timeoutMs` (0: do not wait) |
| `networkClose(connection)` | close now and let go |

Events (`NetworkEvent { kind, code, bytes, text }`):

- `ready`: connected, handshakes done; send now.
- `message`: bytes; on a WebSocket one whole message, `code` its kind
  (`webSocketText` / `webSocketBinary`), `text` the text.
- `closed`: the server closed (a WebSocket: `code` its close code).
- `failed`: over; `text` why. A WebSocket whose server refuses the upgrade (an
  HTTP answer that is not 101, such as `404 {"error":"account_not_found"}`)
  fails at once: `upgrade refused: 404 (HTTP/1.1 404 Not Found)`. On Android the
  handshake is the runtime's own; on Apple Network.framework aborts it without
  telling the status, so the runtime sends the same upgrade request once more
  over a plain TCP (or TLS) connection and reads the answer's first line (the
  server sees the refused request twice). With no answer to that in 3 s the
  text is `upgrade refused: the server did not accept the WebSocket`. One whose server
  takes the connection and never answers the upgrade fails after 15 s,
  `no answer to the WebSocket upgrade in 15 s`. Either way an app that
  reconnects on `failed` or `closed` does.
- `waiting`: no usable network (or the server refused); the framework
  connects when it can. A UI shows "offline"; a caller with a deadline gives
  up when it passes.
- `pathChanged`: `code` the path status (`networkPathSatisfied` 1,
  `Unsatisfied` 2, `Satisfiable` 3), `text` the interface (`wifi`,
  `cellular`, `wired`, `loopback`, `other`).
- `sendFailed`: a send did not go; `text` why.

## Threads and the UI loop

Each event also wakes the UI loop (`EventLoop.wake`), so a UI app reads them
in its next frame with `networkNextEvent(connection, timeoutMs: 0)` until it
answers `none`. A spawned worker waits instead (`timeoutMs` > 0; the call is
`blocking`). One connection is used from one thread. `httpGet` waits for its
events, so a UI app calls it in a worker.

`httpGet` sends `User-Agent: Rae`. A service that asks its clients to name
themselves (api.met.no wants an app name and a contact) gets the caller's
own header lines through `httpGetWith(url:, headers:, timeoutMs:)`:

    httpGetWith(url: forecastUrl, headers: ["User-Agent: SumuWeather/1.0 sumu@example.org"], timeoutMs: 15000)

A `User-Agent` or `Accept` line replaces the default one. `Host` and
`Connection` are the request's own, and a line with a line break or
without a colon is refused, before anything is sent. `httpGetRequestText`
gives the request text (case 1323).

## The C side

`compiler/runtime/runtime_network_apple.h` (platform reason: Network.framework's
C API delivers everything through blocks on a dispatch queue, which Rae cannot
pass). Each connection has a small event queue: the framework's handlers, on
the connection's own serial queue, append events, signal a condition for a
waiting worker and wake the UI loop; every other function is one framework
call. The request, the protocol on top and what an event means are Rae.

It is header-only and included by a program whose Rae imports the module
(`cheader`); the compiler then links `-framework Network -framework Security`,
so other programs neither compile nor link it. `tools/ios/gen-ios.sh` links
Network.framework into every app.

`compiler/runtime/runtime_network_android.h` is the same functions on Android
(platform reason: the NDK has no TLS and no way to the system's trust store). The
connection itself is `tools/android/java/org/rae/app/RaeNetwork.java`, on its own
threads, with the WebSocket frames, because Android has no public WebSocket client.
As on Apple, a connection that cannot be made says `waiting` and tries again until
it is closed, and a certificate that fails ends it. An attempt gets 3 s, then more, up
to 10 s, so one lost packet does not use up a caller's patience.

`compiler/runtime/runtime_network_windows.c` is the same functions on Windows, with TLS in
`runtime_network_windows_tls.h` (platform reason: Schannel and the certificate store are C
APIs that work on a socket of the program's own). It is a part of the runtime, not a header
the program's C includes, because windows.h defines names such as `near` and `far`. Each
connection has one thread, and behaves as on Android: the same events, times and texts.
Windows' TLS libraries are loaded at the first TLS connection, so nothing more is linked.

Elsewhere, connecting answers a `failed` event that says there is no system
connection yet.

## Checks

Case 1290 runs against a local Rae server on a worker thread: a WebSocket
echo and close, an HTTP GET, a refused connection waiting, chunked and URL
parsing; it is on the TSan gate. TLS needs the internet, so it is checked by
hand: `httpGet(url: "https://www.apple.com/robots.txt", timeoutMs: 15000)`
answers 200.

checks/networkTrustAnchor (`run.sh`: a test CA, a certificate it issued for localhost and
`openssl s_server`) checks the trust anchor: the system's store alone refuses that server, its CA
as the anchor connects and the server answers a request, another CA is refused. It passes on
Windows too (without `python3` or `nc`, start the server and Main.rae by hand).

Case 1720 has two local servers on a worker thread, one answering the upgrade
with a 404 and one silent: the client fails at once and after its 2 s
handshake time, and a port nobody listens to still waits. The refusal's text,
`upgrade refused: 404 (HTTP/1.1 404 Not Found)`, is the same on this Mac and on
an Android 15 emulator.

Case 1290 also runs on an Android emulator, with the same expected output:
`sh tools/android/gen-android.sh compiler/tests/cases/1290_network_connection`,
then `sh tools/android/run-android.sh 1290_network_connection 60`.
