# NetherNet signaling transport (`libsweetloader_nethernet.so`)

This is the native side of the NetherNet signaling client. It is a blocking WebSocket worker in
`rust/nethernet-jni`, with every decision that can be tested without a socket in
`rust/nethernet-core`.

## What the launcher hands it

The launcher's `JoinTarget.NetherNet(signalingUrl, networkId)` passes the signaling URL through
`NativeNetherNet.nativeConnect(url, networkId)`. The URL may carry the Microsoft/PlayFab Minecraft
services token as a query parameter:

```
wss://signal.example/ws?token=<MCToken>
```

That shape is pinned by CaramelClient's `ConnectionManagerTest`
(`a signalling url never lands in the buffer`). It is also the credential the real service wants in
the WebSocket handshake, not in the body.

## The contract the transport now keeps

- **The token becomes a header.** `nethernet-core::endpoint::parse_endpoint` removes `token`,
  `access_token`, `mc_token`, `mcToken`, `authorization` and `auth_token` from the URL (and accepts
  `wss://<token>@host/…` as a fallback), and `nethernet-jni` sends it as `Authorization: <token>`
  with the `session-id` and `request-id` headers the service expects.
- **The token never reaches a log.** The raw URL is not logged. The display URL has every
  credential-shaped query value redacted, `Debug` is hand-written to redact the token, and library
  error strings are run through `SignalingEndpoint::redact`.
- **The handshake has its own budget.** `HANDSHAKE_TIMEOUT` (15 s) covers the TCP connect, TLS and
  HTTP upgrade. `IO_TIMEOUT` (250 ms) is applied only after the upgrade, to the frame loop. Before
  this, the 250 ms poll timeout was set before the TLS/WebSocket handshake, so a distant or busy
  signaling host failed before its first frame.
- **Redirects are followed only when safe.** A same-host redirect is followed up to three hops. A
  redirect to another host, or a `wss` → `ws` downgrade, is refused rather than forwarding the
  credential.
- **HTTP statuses are not all "unreachable".** `401`/`403` become a `service_refused` with code
  `unauthorized` (the PlayFab/Microsoft sign-in was rejected); `404` becomes `http_404` (wrong
  endpoint); `5xx` becomes `http_<status>` (service failure). Only retryable failures are retried.
- **An unreadable frame during the handshake fails immediately.** The old code dropped the error and
  waited out the 20 s welcome budget, which is the "block" a server with a different message shape
  produced. After `Connected`, an unknown message is still ignored for forward compatibility, and
  keepalives (`ping`/`pong`/`heartbeat`/`keepalive`) never fail a handshake.
- **Relayed ICE candidates are queued.** A peer sends several (host, srflx, relay); keeping only the
  last dropped the relay candidate on NAT'd servers. The queue is bounded at 64 and drained one at a
  time by `nativeTakeCandidate`.

## Verification

```sh
cd rust && cargo test -p nethernet-core -p nethernet-jni
```

The transport tests stand up loopback WebSocket servers for the cases that matter: a 400 ms
handshake (longer than the poll timeout), a same-host 302, a 401, a 404, and header capture that
asserts the token arrived in `Authorization` and not in the request line.

On a device, the launcher's logcat tag is `SweetLoader`. A good connect logs
`connecting to wss://<host>/<path> as network id <id>` with no token. A rejected sign-in logs the
`service_refused` error with `HTTP 401`, not `could not reach`.

## The honest boundary: what this cannot fix

A Terracotta error is the game's generic "unspecified error" for a NetherNet join. It has three
common causes, and only the first is in this repository:

1. **The signaling handshake itself** — an unauthenticated WebSocket, a 250 ms handshake cut-off, a
   redirect, or a message shape the client drops. This transport now fails those with a real reason
   and, where the launcher's token is present, authenticates the handshake.
2. **The token is absent or expired.** The MCToken is minted and exported by CaramelClient's XAL
   path (`MsftAuthManager` / `XalExporter`), not by SweetLoader. If `Authorization` is missing or
   stale, the service answers 401 and this transport reports `unauthorized`; the fix is to refresh
   and re-export the account, not to change the socket.
3. **The server does not speak NetherNet, or its signaling port is unreachable.** A Geyser server
   still on `transport: raknet`, a closed TCP 19132, or a NAT without `advertise-addresses` produces
   Terracotta before any client transport can help. Those are server-side settings; no launcher
   change can make a RakNet-only server answer a NetherNet handshake. The server-side checklist is:

   - Geyser build 1273 or newer (2.12.1), which is the first build that supports Bedrock 26.60;
   - `bedrock.transport: nethernet` (or `both` while RakNet clients remain);
   - `bedrock.port: 19132` open for **both TCP and UDP** — signaling is TCP, gameplay is UDP;
   - `bedrock.signaling.advertise-addresses: ["<public IPv4>"]` when the server is behind NAT or in
     a container;
   - with `transport: both`, a `webrtc-port` different from the Bedrock port and open for UDP.

   `InitialConnection-149` is the Terracotta case above. `InitialConnection-83` ("Door") is the
   second stage failing — UDP blocked or a missing `advertise-addresses` — and `InitialConnection-13`
   means the address answered neither transport.

The game also implements its own NetherNet client. CaramelClient's `core/nethernet` package is not
on the launch path (see its README), so this transport only matters when the launcher actually
selects it. This document describes what the native side does when it is used; it does not claim the
game's own transport is replaced.
