//! The blocking NetherNet signaling transport.
//!
//! One worker thread owns one WebSocket. The worker's only jobs are I/O and reporting: it opens the
//! socket, sends the hello, feeds received frames to [`nethernet_core::signaling`], and publishes
//! every state change into a shared [`Handle`]. Every decision about *what a message means* lives in
//! `nethernet-core`, which is tested without a socket.
//!
//! The thread is deliberately dumb, because it is the part that cannot be tested on the build host.
//! It is also deliberately unable to panic out into the caller: the JNI entry points wrap it in
//! `catch_unwind`, and the worker itself turns a panic in a message handler into a `Failed` state
//! rather than an abort.
//!
//! ## Why blocking rather than async
//!
//! The JNI boundary is blocking — Java calls `connect`, later calls `poll`. A blocking worker on its
//! own thread therefore fits the caller with no runtime to own, no executor to shut down, and no
//! `tokio` in the game process. The cost is one thread per connection, which for a client with one
//! multiplayer session is the right trade.

use std::collections::VecDeque;
use std::net::{SocketAddr, TcpStream, ToSocketAddrs};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use nethernet_core::backoff::BackoffPolicy;
use nethernet_core::endpoint::{parse_endpoint, SignalingEndpoint};
use nethernet_core::session::{Session, TransportError, TransportState};
use nethernet_core::signaling::{self, Signal};
use tungstenite::client::IntoClientRequest;
use tungstenite::handshake::client::Response;
use tungstenite::handshake::HandshakeError;
use tungstenite::http::header::{HeaderValue, AUTHORIZATION};
use tungstenite::http::{HeaderName, Uri};
use tungstenite::stream::MaybeTlsStream;
use tungstenite::{Error as WsError, Message, WebSocket};

/// The bound on opening one TCP connection, so a host that accepts no packets cannot stall the
/// worker (and therefore `shutdown`) until the OS gives up, which can be minutes.
const CONNECT_TIMEOUT: Duration = Duration::from_secs(10);
/// The budget for the TLS and WebSocket handshake. This is deliberately separate from
/// [`IO_TIMEOUT`]: a mobile link to a distant signaling host routinely needs more than a second for
/// the TLS round trips, and applying the 250 ms poll timeout to the handshake failed those servers
/// before the first frame. It is still bounded, so a blackholed host cannot stall shutdown forever.
const HANDSHAKE_TIMEOUT: Duration = Duration::from_secs(15);
/// The socket read/write timeout for the frame loop, so it stays responsive to cancellation and to
/// the session's own timeout instead of blocking forever inside `read`.
const IO_TIMEOUT: Duration = Duration::from_millis(250);
/// A signaling service may redirect an outdated endpoint to the current one. Three hops is the same
/// bound tungstenite's own `connect` uses.
const MAX_REDIRECTS: usize = 3;
/// How many relayed ICE candidates may wait for the caller. A burst is normal (host, srflx, relay);
/// keeping only the last one dropped the relay candidate on NAT'd servers. The cap bounds a peer
/// that floods the queue.
const MAX_PENDING_CANDIDATES: usize = 64;

/// What the JNI layer reads. Guarded by a mutex and a condvar so `poll` can block until something
/// changes instead of spinning.
pub struct Shared {
    pub state: TransportState,
    pub error: Option<TransportError>,
    pub session_id: Option<String>,
    /// The candidate payloads the service relayed, waiting for the caller to take them. A queue, not
    /// a slot: a peer sends several candidates in one burst and overwriting them broke ICE on the
    /// servers that need the relay candidate.
    pub pending_candidates: VecDeque<String>,
    /// A monotonically increasing counter bumped on every change, so a caller can tell "nothing new"
    /// from "same value".
    pub revision: u64,
}

impl Default for Shared {
    fn default() -> Self {
        Self {
            state: TransportState::Idle,
            error: None,
            session_id: None,
            pending_candidates: VecDeque::new(),
            revision: 0,
        }
    }
}

/// The handle the caller holds. Owns the worker and the shared state.
pub struct Handle {
    shared: Arc<(Mutex<Shared>, Condvar)>,
    cancelled: Arc<AtomicBool>,
    worker: Mutex<Option<std::thread::JoinHandle<()>>>,
}

impl Handle {
    /// Starts a worker that connects to `endpoint` and announces `network_id`.
    ///
    /// Returns immediately. A connection failure is reported through the state, never as an error
    /// from this call, because the caller's UI is already showing "connecting". The endpoint has
    /// already been parsed, so the token is never part of the URL that reaches a log or a socket.
    pub fn connect(endpoint: SignalingEndpoint, network_id: String) -> Self {
        let shared = Arc::new((Mutex::new(Shared::default()), Condvar::new()));
        let cancelled = Arc::new(AtomicBool::new(false));
        let worker_shared = Arc::clone(&shared);
        let worker_cancelled = Arc::clone(&cancelled);

        crate::log_info(&format!(
            "connecting to {} as network id {network_id}",
            endpoint.display_url()
        ));

        let worker = std::thread::Builder::new()
            .name("nethernet-signaling".to_string())
            .spawn(move || {
                // A panic here would take down the process; turn it into a Failed state instead.
                let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                    run_worker(endpoint, network_id, &worker_shared, &worker_cancelled);
                }));
                if result.is_err() {
                    publish(
                        &worker_shared,
                        TransportState::Failed,
                        Some(TransportError::Malformed(
                            "the connection worker failed".into(),
                        )),
                        None,
                    );
                }
            });
        let worker = match worker {
            Ok(handle) => Some(handle),
            Err(e) => {
                // Out of threads or memory. Report it through the state the UI already watches
                // rather than panicking the caller.
                publish(
                    &shared,
                    TransportState::Failed,
                    Some(TransportError::SignalingUnreachable(format!(
                        "could not start the signaling worker: {e}"
                    ))),
                    None,
                );
                None
            }
        };

        Self {
            shared,
            cancelled,
            worker: Mutex::new(worker),
        }
    }

    /// A snapshot of the shared state.
    pub fn snapshot(&self) -> (TransportState, Option<TransportError>, Option<String>) {
        let (lock, _) = &*self.shared;
        let guard = lock.lock().unwrap_or_else(|e| e.into_inner());
        (guard.state, guard.error.clone(), guard.session_id.clone())
    }

    /// Blocks until the state changes or `timeout` passes. Returns the new state.
    pub fn wait_for_change(&self, timeout: Duration) -> TransportState {
        let (lock, condvar) = &*self.shared;
        let guard = lock.lock().unwrap_or_else(|e| e.into_inner());
        let (guard, _) = condvar
            .wait_timeout(guard, timeout)
            .unwrap_or_else(|e| e.into_inner());
        guard.state
    }

    /// Takes the oldest pending candidate payload, if any.
    ///
    /// One at a time, in arrival order. The caller polls, so the queue is what makes a burst of
    /// candidates survive until the ICE layer has consumed all of them.
    pub fn take_candidate(&self) -> Option<String> {
        let (lock, _) = &*self.shared;
        let mut guard = lock.lock().unwrap_or_else(|e| e.into_inner());
        let candidate = guard.pending_candidates.pop_front();
        if candidate.is_some() {
            guard.revision = guard.revision.wrapping_add(1);
        }
        candidate
    }

    /// How many candidates are still waiting. Exposed for tests and diagnostics.
    pub fn pending_candidate_count(&self) -> usize {
        let (lock, _) = &*self.shared;
        let guard = lock.lock().unwrap_or_else(|e| e.into_inner());
        guard.pending_candidates.len()
    }

    /// Asks the worker to stop and waits for it. Idempotent. Takes `&self` so a caller can shut the
    /// handle down without holding the connection lock for the join.
    pub fn shutdown(&self) {
        self.cancelled.store(true, Ordering::Release);
        {
            let (lock, condvar) = &*self.shared;
            let mut guard = lock.lock().unwrap_or_else(|e| e.into_inner());
            guard.revision = guard.revision.wrapping_add(1);
            condvar.notify_all();
        }
        let worker = self.worker.lock().unwrap_or_else(|e| e.into_inner()).take();
        if let Some(worker) = worker {
            // The connect is bounded and the frame loop polls, so this returns promptly.
            let _ = worker.join();
        }
    }

    /// True when the worker has been asked to stop.
    pub fn is_cancelled(&self) -> bool {
        self.cancelled.load(Ordering::Acquire)
    }
}

impl Drop for Handle {
    fn drop(&mut self) {
        self.shutdown();
    }
}

/// Publishes a state change and wakes any waiter.
fn publish(
    shared: &Arc<(Mutex<Shared>, Condvar)>,
    state: TransportState,
    error: Option<TransportError>,
    session_id: Option<String>,
) {
    let (lock, condvar) = &**shared;
    let mut guard = lock.lock().unwrap_or_else(|e| e.into_inner());
    guard.state = state;
    guard.error = error;
    if session_id.is_some() {
        guard.session_id = session_id;
    }
    guard.revision = guard.revision.wrapping_add(1);
    condvar.notify_all();
}

/// The worker body: connect, hello, then pump frames until cancelled or closed.
fn run_worker(
    endpoint: SignalingEndpoint,
    network_id: String,
    shared: &Arc<(Mutex<Shared>, Condvar)>,
    cancelled: &Arc<AtomicBool>,
) {
    let mut session = Session::new();
    session.transition(TransportState::Signaling);
    publish(shared, TransportState::Signaling, None, None);

    // The socket is opened with a bounded retry: a signaling host that is briefly unreachable is the
    // common case, and a single attempt would fail a session that a 500ms retry would have saved.
    // Only retryable failures are retried; a 401/404 is a real answer and retrying it can only
    // produce a rate-limit ban.
    let policy = BackoffPolicy::default();
    let mut socket = None;
    let mut last_error: Option<TransportError> = None;
    let mut attempt = 0u32;
    while socket.is_none() {
        if cancelled.load(Ordering::Acquire) {
            session.fail(TransportError::Cancelled);
            publish(
                shared,
                TransportState::Failed,
                session.error().cloned(),
                None,
            );
            return;
        }
        // The signaling budget covers the retry loop too, not only the frame loop.
        if let Some(error) = session.check_timeout() {
            publish(shared, TransportState::Failed, Some(error), None);
            return;
        }
        if attempt > 0 && policy.is_saturated(attempt) {
            // Two attempts at the cap is enough; past that the host is down, not busy.
            break;
        }
        match open_socket(&endpoint, &network_id) {
            Ok(ws) => socket = Some(ws),
            Err(error) if error.is_retryable() => {
                last_error = Some(error);
                let delay = policy.delay_ms(attempt, rng_fraction(attempt));
                if delay > 0 && !sleep_cancellable(Duration::from_millis(delay), cancelled) {
                    session.fail(TransportError::Cancelled);
                    publish(
                        shared,
                        TransportState::Failed,
                        session.error().cloned(),
                        None,
                    );
                    return;
                }
                attempt += 1;
                if attempt > 8 {
                    break;
                }
            }
            Err(error) => {
                session.fail(error);
                publish(
                    shared,
                    TransportState::Failed,
                    session.error().cloned(),
                    None,
                );
                return;
            }
        }
    }

    let Some(mut socket) = socket else {
        let error = last_error.unwrap_or(TransportError::SignalingUnreachable(String::new()));
        session.fail(error);
        publish(
            shared,
            TransportState::Failed,
            session.error().cloned(),
            None,
        );
        return;
    };

    // Hello, then await the welcome.
    let hello = match signaling::encode_client_signal(&signaling::hello(&network_id)) {
        Ok(message) => message,
        Err(e) => {
            session.fail(TransportError::SignalingUnreachable(format!(
                "could not encode the hello: {e}"
            )));
            publish(
                shared,
                TransportState::Failed,
                session.error().cloned(),
                None,
            );
            return;
        }
    };
    if let Err(e) = socket.send(Message::Text(hello)) {
        session.fail(TransportError::SignalingUnreachable(
            endpoint.redact(&e.to_string()),
        ));
        publish(
            shared,
            TransportState::Failed,
            session.error().cloned(),
            None,
        );
        return;
    }
    session.transition(TransportState::AwaitingWelcome);
    publish(shared, TransportState::AwaitingWelcome, None, None);

    // The read timeout (set on the underlying socket in `open_socket`) lets the loop notice
    // cancellation and the session's own timeout instead of blocking forever inside `read`.

    loop {
        if cancelled.load(Ordering::Acquire) {
            session.fail(TransportError::Cancelled);
            publish(
                shared,
                TransportState::Failed,
                session.error().cloned(),
                None,
            );
            let _ = socket.close(None);
            return;
        }
        if let Some(error) = session.check_timeout() {
            publish(shared, TransportState::Failed, Some(error), None);
            let _ = socket.close(None);
            return;
        }

        match socket.read() {
            Ok(Message::Text(text)) => {
                if !handle_frame(&mut session, text.as_bytes(), &endpoint, shared) {
                    let _ = socket.close(None);
                    return;
                }
            }
            Ok(Message::Binary(bytes)) => {
                if !handle_frame(&mut session, &bytes, &endpoint, shared) {
                    let _ = socket.close(None);
                    return;
                }
            }
            Ok(Message::Close(_)) => {
                session.fail(TransportError::PeerClosed(String::new()));
                publish(
                    shared,
                    TransportState::Failed,
                    session.error().cloned(),
                    None,
                );
                return;
            }
            Ok(_) => {}
            Err(tungstenite::Error::Io(e))
                if e.kind() == std::io::ErrorKind::WouldBlock
                    || e.kind() == std::io::ErrorKind::TimedOut =>
            {
                // The read timeout is how the loop stays responsive; not an error.
            }
            Err(tungstenite::Error::ConnectionClosed) => {
                session.fail(TransportError::PeerClosed(String::new()));
                publish(
                    shared,
                    TransportState::Failed,
                    session.error().cloned(),
                    None,
                );
                return;
            }
            Err(e) => {
                session.fail(TransportError::SignalingUnreachable(
                    endpoint.redact(&e.to_string()),
                ));
                publish(
                    shared,
                    TransportState::Failed,
                    session.error().cloned(),
                    None,
                );
                return;
            }
        }
    }
}

/// Applies one received frame. Returns false when the session should end.
fn handle_frame(
    session: &mut Session,
    frame: &[u8],
    endpoint: &SignalingEndpoint,
    shared: &Arc<(Mutex<Shared>, Condvar)>,
) -> bool {
    match signaling::parse_server_signal(frame) {
        Ok(Signal::Welcome { session: id, .. }) => {
            session.set_session_id(id.clone());
            session.transition(TransportState::Connecting);
            publish(shared, TransportState::Connecting, None, Some(id));
            true
        }
        Ok(Signal::Connect { session: id, .. }) => {
            session.set_session_id(id.clone());
            if session.state() == TransportState::AwaitingWelcome {
                session.transition(TransportState::Connecting);
            }
            if session.state() == TransportState::Connecting {
                session.transition(TransportState::Connected);
            }
            publish(shared, session.state(), None, Some(id));
            true
        }
        Ok(Signal::Candidate { payload, .. }) => {
            push_candidate(shared, payload);
            true
        }
        Ok(Signal::Keepalive) => true,
        Ok(Signal::Disconnect { reason, .. }) => {
            session.fail(TransportError::PeerClosed(reason));
            publish(
                shared,
                TransportState::Failed,
                session.error().cloned(),
                None,
            );
            false
        }
        Ok(Signal::ServiceError { code, message }) => {
            session.fail(TransportError::ServiceRefused { code, message });
            publish(
                shared,
                TransportState::Failed,
                session.error().cloned(),
                None,
            );
            false
        }
        Err(nethernet_core::signaling::SignalError::ProtocolMismatch { client, server }) => {
            session.fail(TransportError::ProtocolMismatch { client, server });
            publish(
                shared,
                TransportState::Failed,
                session.error().cloned(),
                None,
            );
            false
        }
        Err(e) => {
            let detail = endpoint.redact(&e.to_string());
            if session.state() == TransportState::Connected {
                // Once the session is live, a message this build does not understand is forward
                // compatibility, not a reason to tear down a working connection.
                crate::log_info(&format!("ignoring signaling frame: {detail}"));
                true
            } else {
                // During the handshake there is no session to protect. The old code dropped the
                // error and waited for a welcome that was never coming, which is exactly the 20s
                // "block" a server with a different message shape produced.
                crate::log_error(&format!(
                    "signaling frame rejected during the handshake: {detail}"
                ));
                session.fail(TransportError::Malformed(detail));
                publish(
                    shared,
                    TransportState::Failed,
                    session.error().cloned(),
                    None,
                );
                false
            }
        }
    }
}

/// Queues one relayed candidate, dropping the oldest if a peer floods the queue.
fn push_candidate(shared: &Arc<(Mutex<Shared>, Condvar)>, payload: String) {
    let (lock, condvar) = &**shared;
    let mut guard = lock.lock().unwrap_or_else(|e| e.into_inner());
    if guard.pending_candidates.len() >= MAX_PENDING_CANDIDATES {
        guard.pending_candidates.pop_front();
    }
    guard.pending_candidates.push_back(payload);
    guard.revision = guard.revision.wrapping_add(1);
    condvar.notify_all();
}

/// Why one dial attempt did not produce a socket.
enum DialError {
    /// The service answered with a redirect; the caller may follow it.
    Redirect(String),
    /// A final failure.
    Transport(TransportError),
}

/// Opens a WebSocket with a bounded TCP connect, the signaling credential as a header, and a
/// handshake budget separate from the frame-loop poll timeout.
///
/// `tungstenite::connect` calls `TcpStream::connect` with no timeout, so a host that blackholes
/// packets stalls the worker for the OS default (minutes) and, because `shutdown` joins the worker,
/// the caller blocks with it. The address is dialled here with [`CONNECT_TIMEOUT`], the TLS and
/// upgrade run under [`HANDSHAKE_TIMEOUT`], and only the established socket is given [`IO_TIMEOUT`].
fn open_socket(
    endpoint: &SignalingEndpoint,
    network_id: &str,
) -> Result<WebSocket<MaybeTlsStream<TcpStream>>, TransportError> {
    let mut current = endpoint.dial_url().to_string();
    for _ in 0..=MAX_REDIRECTS {
        match dial_once(&current, endpoint, network_id) {
            Ok(socket) => return Ok(socket),
            Err(DialError::Transport(error)) => return Err(error),
            Err(DialError::Redirect(location)) => {
                current = resolve_redirect(endpoint.dial_url(), &current, &location)?;
            }
        }
    }
    Err(TransportError::ServiceRefused {
        code: "too_many_redirects".into(),
        message: "the signaling service redirected too many times".into(),
    })
}

/// One attempt at `url`. A redirect is reported to [`open_socket`] rather than followed here.
fn dial_once(
    url: &str,
    endpoint: &SignalingEndpoint,
    network_id: &str,
) -> Result<WebSocket<MaybeTlsStream<TcpStream>>, DialError> {
    let mut request = url.into_client_request().map_err(|e| {
        DialError::Transport(TransportError::Malformed(
            endpoint.redact(&format!("the signaling url is unusable: {e}")),
        ))
    })?;
    apply_auth_headers(&mut request, endpoint, network_id)?;

    let uri = request.uri().clone();
    let host = uri.host().ok_or_else(|| {
        DialError::Transport(TransportError::Malformed(
            "the signaling url has no host".into(),
        ))
    })?;
    let host = host.strip_prefix('[').unwrap_or(host);
    let host = host.strip_suffix(']').unwrap_or(host);
    let tls = uri.scheme_str() == Some("wss");
    let port = uri.port_u16().unwrap_or(if tls { 443 } else { 80 });
    let addrs: Vec<SocketAddr> = (host, port)
        .to_socket_addrs()
        .map_err(|e| {
            DialError::Transport(TransportError::SignalingUnreachable(
                endpoint.redact(&format!("the signaling host could not be resolved: {e}")),
            ))
        })?
        .collect();
    let mut last = "no address".to_string();
    let mut stream = None;
    for addr in &addrs {
        match TcpStream::connect_timeout(addr, CONNECT_TIMEOUT) {
            Ok(s) => {
                stream = Some(s);
                break;
            }
            Err(e) => last = e.to_string(),
        }
    }
    let Some(stream) = stream else {
        return Err(DialError::Transport(TransportError::SignalingUnreachable(
            endpoint.redact(&format!("could not connect to {host}:{port}: {last}")),
        )));
    };
    let _ = stream.set_nodelay(true);
    let _ = stream.set_read_timeout(Some(HANDSHAKE_TIMEOUT));
    let _ = stream.set_write_timeout(Some(HANDSHAKE_TIMEOUT));

    match tungstenite::client_tls_with_config(request, stream, None, None) {
        Ok((mut socket, _response)) => {
            set_poll_timeouts(socket.get_mut());
            Ok(socket)
        }
        Err(HandshakeError::Failure(WsError::Http(response))) => {
            Err(classify_http_response(&response))
        }
        Err(HandshakeError::Failure(e)) => {
            let timed_out = matches!(
                &e,
                WsError::Io(io)
                    if io.kind() == std::io::ErrorKind::WouldBlock
                        || io.kind() == std::io::ErrorKind::TimedOut
            );
            if timed_out {
                Err(DialError::Transport(TransportError::Timeout(
                    "opening the connection",
                )))
            } else {
                Err(DialError::Transport(TransportError::SignalingUnreachable(
                    endpoint.redact(&format!("the websocket handshake failed: {e}")),
                )))
            }
        }
        Err(HandshakeError::Interrupted(_)) => {
            // The stream is blocking, so an interrupted handshake is a library invariant break,
            // not a state the caller can resume.
            Err(DialError::Transport(TransportError::SignalingUnreachable(
                "the websocket handshake was interrupted".into(),
            )))
        }
    }
}

/// Turns a non-101 HTTP answer into the error the UI should see.
///
/// A 401/403 is the PlayFab/Microsoft sign-in being rejected, not the network being down; a 404 is
/// the wrong endpoint; a 503 is the service being busy. Reporting all three as "could not reach"
/// sent the user chasing the wrong thing, so each gets its own code.
fn classify_http_response(response: &Response) -> DialError {
    let status = response.status();
    if status.is_redirection() {
        return match response
            .headers()
            .get("Location")
            .and_then(|value| value.to_str().ok())
        {
            Some(location) => DialError::Redirect(location.to_string()),
            None => DialError::Transport(TransportError::ServiceRefused {
                code: "redirect_without_location".into(),
                message: "the signaling service redirected without a location".into(),
            }),
        };
    }
    if status == 401 || status == 403 {
        return DialError::Transport(TransportError::ServiceRefused {
            code: "unauthorized".into(),
            message: format!("the signaling service rejected the sign-in (HTTP {status})"),
        });
    }
    let code = status.as_u16();
    DialError::Transport(TransportError::ServiceRefused {
        code: format!("http_{code}"),
        message: format!("the signaling service answered HTTP {code}"),
    })
}

/// Adds the signaling credential and the two NetherNet session headers.
///
/// The real service authenticates the WebSocket with the Minecraft services token in
/// `Authorization` (not a `Bearer` prefix) and expects `session-id` and `request-id`. A URL that
/// carries the token as a query parameter is the launcher's form; by this point the token has left
/// the URL, so it cannot be echoed by a library error or a log line.
fn apply_auth_headers(
    request: &mut tungstenite::http::Request<()>,
    endpoint: &SignalingEndpoint,
    network_id: &str,
) -> Result<(), DialError> {
    let invalid = |what: &str| {
        DialError::Transport(TransportError::Malformed(format!(
            "the signaling {what} is not a valid header value"
        )))
    };
    if let Some(token) = endpoint.token() {
        let value = HeaderValue::from_str(token).map_err(|_| invalid("token"))?;
        request.headers_mut().insert(AUTHORIZATION, value);
    }
    let session_id = endpoint.session_id().unwrap_or(network_id);
    let value = HeaderValue::from_str(session_id).map_err(|_| invalid("session id"))?;
    request
        .headers_mut()
        .insert(HeaderName::from_static("session-id"), value);
    let request_id = endpoint
        .request_id()
        .map(str::to_string)
        .unwrap_or_else(now_millis);
    let value = HeaderValue::from_str(&request_id).map_err(|_| invalid("request id"))?;
    request
        .headers_mut()
        .insert(HeaderName::from_static("request-id"), value);
    Ok(())
}

/// Resolves a `Location` against the URL that produced it.
///
/// Two refusals are security rules, not limitations: a redirect to another host would forward the
/// `Authorization` header to a party the caller did not choose, and a `wss` to `ws` downgrade would
/// put the token on the wire in clear text. Both are refused rather than followed.
fn resolve_redirect(original: &str, base: &str, location: &str) -> Result<String, TransportError> {
    let refuse = |code: &str, message: &str| TransportError::ServiceRefused {
        code: code.into(),
        message: message.into(),
    };
    let original_uri: Uri = original
        .parse()
        .map_err(|_| refuse("bad_redirect", "the signaling url is unusable"))?;
    let base_uri: Uri = base
        .parse()
        .map_err(|_| refuse("bad_redirect", "the signaling redirect could not be read"))?;
    let base_scheme = base_uri
        .scheme_str()
        .ok_or_else(|| refuse("bad_redirect", "the signaling url has no scheme"))?;
    let base_authority = base_uri
        .authority()
        .map(|a| a.as_str())
        .ok_or_else(|| refuse("bad_redirect", "the signaling url has no host"))?;
    let location = location.split('#').next().unwrap_or(location).trim();
    if location.is_empty() {
        return Err(refuse("bad_redirect", "the signaling redirect is empty"));
    }

    // `http::Uri` parses a bare relative reference such as `b` as an authority, not a path, so the
    // form of the Location is decided here before any `Uri` parsing. Getting this wrong turned a
    // normal `Location: /v2/ws` style relative hop into a "different host" refusal.
    let (scheme, authority, path_and_query) = if let Some(rest) = location.strip_prefix("//") {
        let (authority, path) = match rest.split_once('/') {
            Some((authority, path)) => (authority, format!("/{path}")),
            None => (rest, "/".to_string()),
        };
        (base_scheme.to_string(), authority.to_string(), path)
    } else if location.contains("://") {
        let uri: Uri = location
            .parse()
            .map_err(|_| refuse("bad_redirect", "the signaling redirect could not be read"))?;
        let scheme = uri
            .scheme_str()
            .ok_or_else(|| refuse("bad_redirect", "the signaling redirect has no scheme"))?;
        let authority = uri
            .authority()
            .map(|a| a.as_str())
            .ok_or_else(|| refuse("bad_redirect", "the signaling redirect has no host"))?;
        (
            scheme.to_string(),
            authority.to_string(),
            uri.path_and_query()
                .map(|p| p.as_str())
                .unwrap_or("/")
                .to_string(),
        )
    } else {
        let path = if location.starts_with('/') {
            location.to_string()
        } else if location.starts_with('?') {
            let base_path = if base_uri.path().is_empty() {
                "/"
            } else {
                base_uri.path()
            };
            format!("{base_path}{location}")
        } else {
            let directory = base_uri
                .path()
                .rsplit_once('/')
                .map(|(directory, _)| directory)
                .unwrap_or("");
            format!("{directory}/{location}")
        };
        (base_scheme.to_string(), base_authority.to_string(), path)
    };

    if scheme != "ws" && scheme != "wss" {
        return Err(refuse(
            "redirect_scheme",
            "the signaling service redirected to a scheme this transport does not speak",
        ));
    }
    if authority.is_empty() {
        return Err(refuse("bad_redirect", "the signaling redirect has no host"));
    }

    let resolved = format!("{scheme}://{authority}{path_and_query}");
    let resolved_uri: Uri = resolved
        .parse()
        .map_err(|_| refuse("bad_redirect", "the signaling redirect could not be read"))?;
    let original_host = original_uri.host().unwrap_or("");
    let resolved_host = resolved_uri.host().unwrap_or("");
    if !original_host.eq_ignore_ascii_case(resolved_host) {
        return Err(refuse(
            "redirect_foreign_host",
            "the signaling service redirected to another host; the credential was not forwarded",
        ));
    }
    if original_uri.scheme_str() == Some("wss") && resolved_uri.scheme_str() == Some("ws") {
        return Err(refuse(
            "redirect_insecure",
            "the signaling service redirected from wss to ws; the credential was not sent in clear text",
        ));
    }

    // A redirect may itself carry a token query. Strip it the same way as the original URL so it
    // cannot be logged; the original credential is still what the headers carry.
    parse_endpoint(&resolved)
        .map(|endpoint| endpoint.dial_url().to_string())
        .map_err(|e| {
            refuse(
                "bad_redirect",
                &format!("the signaling redirect is unusable: {e}"),
            )
        })
}

/// Sets the established socket's read/write timeout to the frame-loop poll interval.
fn set_poll_timeouts(stream: &mut MaybeTlsStream<TcpStream>) {
    fn set(stream: &mut TcpStream) {
        let _ = stream.set_read_timeout(Some(IO_TIMEOUT));
        let _ = stream.set_write_timeout(Some(IO_TIMEOUT));
    }
    match stream {
        MaybeTlsStream::Plain(stream) => set(stream),
        MaybeTlsStream::Rustls(stream) => set(&mut stream.sock),
        _ => {}
    }
}

/// The wall-clock milliseconds used for `request-id`.
fn now_millis() -> String {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|duration| duration.as_millis())
        .unwrap_or(0)
        .to_string()
}

/// Sleeps in small slices so a cancel is honoured promptly. Returns false when cancelled.
fn sleep_cancellable(total: Duration, cancelled: &Arc<AtomicBool>) -> bool {
    let deadline = Instant::now() + total;
    while Instant::now() < deadline {
        if cancelled.load(Ordering::Acquire) {
            return false;
        }
        let remaining = deadline.saturating_duration_since(Instant::now());
        std::thread::sleep(remaining.min(Duration::from_millis(50)));
    }
    !cancelled.load(Ordering::Acquire)
}

/// A cheap fraction in `[0, 1)` for jitter.
///
/// Seeded from the wall clock and a per-process counter. The previous version read
/// `Instant::now().elapsed()`, which is essentially zero by construction, so every client on every
/// attempt got the same value and a lobby retried in lockstep. The counter guarantees two calls in
/// the same clock tick still differ.
fn rng_fraction(attempt: u32) -> f64 {
    static COUNTER: AtomicU64 = AtomicU64::new(0);
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|duration| duration.as_nanos() as u64)
        .unwrap_or(0);
    let tick = COUNTER.fetch_add(1, Ordering::Relaxed);
    let mixed = nanos
        .wrapping_mul(6_364_136_223_846_793_005)
        .wrapping_add((attempt as u64) ^ tick)
        .rotate_left(17);
    (mixed % 1_000_000) as f64 / 1_000_000.0
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{Read, Write};
    use std::net::TcpListener;
    use tungstenite::handshake::derive_accept_key;

    /// Starts a one-shot server that runs `handler` on the first connection and returns its port.
    fn spawn_server(handler: impl FnOnce(TcpStream) + Send + 'static) -> u16 {
        let listener = TcpListener::bind("127.0.0.1:0").expect("bind a loopback listener");
        let port = listener.local_addr().unwrap().port();
        std::thread::spawn(move || {
            if let Ok((stream, _)) = listener.accept() {
                handler(stream);
            }
        });
        port
    }

    /// Reads the HTTP upgrade request, byte by byte, up to its blank line.
    fn read_http_request(stream: &mut TcpStream) -> String {
        let mut buffer = Vec::new();
        let mut byte = [0u8; 1];
        loop {
            match stream.read(&mut byte) {
                Ok(0) => break,
                Ok(_) => {
                    buffer.push(byte[0]);
                    if buffer.ends_with(b"\r\n\r\n") {
                        break;
                    }
                }
                Err(_) => break,
            }
        }
        String::from_utf8_lossy(&buffer).into_owned()
    }

    fn header_value<'a>(request: &'a str, name: &str) -> Option<&'a str> {
        request.lines().find_map(|line| {
            let (key, value) = line.split_once(':')?;
            if key.eq_ignore_ascii_case(name) {
                Some(value.trim())
            } else {
                None
            }
        })
    }

    /// Completes the WebSocket upgrade, then holds the socket open briefly so the client can finish.
    fn respond_upgrade(stream: &mut TcpStream, request: &str) {
        let key = header_value(request, "Sec-WebSocket-Key").unwrap_or("");
        let accept = derive_accept_key(key.as_bytes());
        let response = format!(
            "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: {accept}\r\n\r\n"
        );
        let _ = stream.write_all(response.as_bytes());
        let _ = stream.flush();
        std::thread::sleep(Duration::from_millis(150));
    }

    fn session_in(state: TransportState) -> Session {
        let mut session = Session::new();
        for step in [
            TransportState::Signaling,
            TransportState::AwaitingWelcome,
            TransportState::Connecting,
            TransportState::Connected,
        ] {
            if session.state() == state {
                break;
            }
            assert!(session.transition(step), "could not reach {state:?}");
        }
        assert_eq!(session.state(), state);
        session
    }

    #[test]
    fn a_slow_handshake_is_not_killed_by_the_poll_timeout() {
        // The server takes longer than IO_TIMEOUT (250 ms) but far less than HANDSHAKE_TIMEOUT.
        // The old code applied the 250 ms poll timeout before the TLS/upgrade, so a distant or busy
        // signaling host failed before its first frame.
        let port = spawn_server(|mut stream| {
            let request = read_http_request(&mut stream);
            std::thread::sleep(Duration::from_millis(400));
            respond_upgrade(&mut stream, &request);
        });
        let endpoint = parse_endpoint(&format!("ws://127.0.0.1:{port}/ws")).unwrap();
        let socket = open_socket(&endpoint, "1");
        assert!(
            socket.is_ok(),
            "a 400 ms handshake must not be cut at 250 ms: {:?}",
            socket.err()
        );
    }

    #[test]
    fn the_signaling_token_and_session_headers_reach_the_handshake() {
        let (tx, rx) = std::sync::mpsc::channel();
        let port = spawn_server(move |mut stream| {
            let request = read_http_request(&mut stream);
            let _ = tx.send(request.clone());
            respond_upgrade(&mut stream, &request);
        });
        let endpoint =
            parse_endpoint(&format!("ws://127.0.0.1:{port}/ws?token=token-value-12345")).unwrap();
        let socket = open_socket(&endpoint, "network-9");
        assert!(socket.is_ok(), "{:?}", socket.err());
        let request = rx
            .recv_timeout(Duration::from_secs(2))
            .expect("the server saw the handshake");
        assert_eq!(
            header_value(&request, "Authorization"),
            Some("token-value-12345"),
            "{request}"
        );
        assert_eq!(header_value(&request, "session-id"), Some("network-9"));
        assert!(header_value(&request, "request-id").is_some());
        assert!(
            !request.contains("token=token-value-12345"),
            "the credential must not remain in the request line: {request}"
        );
    }

    #[test]
    fn a_401_is_a_service_refusal_not_an_unreachable_host() {
        let port = spawn_server(|mut stream| {
            let _ = read_http_request(&mut stream);
            let _ = stream.write_all(b"HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n\r\n");
        });
        let endpoint =
            parse_endpoint(&format!("ws://127.0.0.1:{port}/ws?token=token-value-12345")).unwrap();
        let error = open_socket(&endpoint, "1").unwrap_err();
        assert!(
            matches!(&error, TransportError::ServiceRefused { code, .. } if code == "unauthorized"),
            "{error:?}"
        );
        assert!(!error.user_message().contains("token-value-12345"));
    }

    #[test]
    fn a_404_is_reported_as_its_own_http_status() {
        let port = spawn_server(|mut stream| {
            let _ = read_http_request(&mut stream);
            let _ = stream.write_all(b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n");
        });
        let endpoint = parse_endpoint(&format!("ws://127.0.0.1:{port}/ws")).unwrap();
        let error = open_socket(&endpoint, "1").unwrap_err();
        assert!(
            matches!(&error, TransportError::ServiceRefused { code, .. } if code == "http_404"),
            "{error:?}"
        );
    }

    #[test]
    fn a_same_host_redirect_is_followed() {
        let target_port = spawn_server(|mut stream| {
            let request = read_http_request(&mut stream);
            respond_upgrade(&mut stream, &request);
        });
        let redirect_port = spawn_server(move |mut stream| {
            let _ = read_http_request(&mut stream);
            let response = format!(
                "HTTP/1.1 302 Found\r\nLocation: ws://127.0.0.1:{target_port}/ws\r\nContent-Length: 0\r\n\r\n"
            );
            let _ = stream.write_all(response.as_bytes());
        });
        let endpoint = parse_endpoint(&format!("ws://127.0.0.1:{redirect_port}/old")).unwrap();
        let socket = open_socket(&endpoint, "1");
        assert!(socket.is_ok(), "{:?}", socket.err());
    }

    #[test]
    fn a_redirect_to_another_host_is_refused_without_forwarding_the_token() {
        let port = spawn_server(|mut stream| {
            let _ = read_http_request(&mut stream);
            let _ = stream.write_all(
                b"HTTP/1.1 302 Found\r\nLocation: ws://example.com/ws\r\nContent-Length: 0\r\n\r\n",
            );
        });
        let endpoint =
            parse_endpoint(&format!("ws://127.0.0.1:{port}/ws?token=token-value-12345")).unwrap();
        let error = open_socket(&endpoint, "1").unwrap_err();
        assert!(
            matches!(&error, TransportError::ServiceRefused { code, .. } if code == "redirect_foreign_host"),
            "{error:?}"
        );
    }

    #[test]
    fn resolve_redirect_combines_paths_and_refuses_unsafe_hops() {
        assert_eq!(
            resolve_redirect("ws://h/a/ws", "ws://h/a/ws", "/b").unwrap(),
            "ws://h/b"
        );
        assert_eq!(
            resolve_redirect("ws://h/a/ws", "ws://h/a/ws", "b").unwrap(),
            "ws://h/a/b"
        );
        assert_eq!(
            resolve_redirect("ws://h/a", "ws://h/a", "wss://h/b").unwrap(),
            "wss://h/b"
        );
        assert!(resolve_redirect("wss://h/a", "wss://h/a", "ws://h/b").is_err());
        assert!(resolve_redirect("ws://h/a", "ws://h/a", "ws://other/b").is_err());
        assert!(resolve_redirect("ws://h/a", "ws://h/a", "https://h/b").is_err());
    }

    #[test]
    fn an_unparseable_frame_during_the_handshake_fails_the_session() {
        let shared = Arc::new((Mutex::new(Shared::default()), Condvar::new()));
        let endpoint = parse_endpoint("wss://signal.example/ws").unwrap();
        let mut session = session_in(TransportState::AwaitingWelcome);
        let keep = handle_frame(
            &mut session,
            br#"{"type":"teleport","x":1}"#,
            &endpoint,
            &shared,
        );
        assert!(!keep, "an unknown frame during the handshake must end it");
        assert_eq!(session.state(), TransportState::Failed);
        assert!(matches!(
            session.error(),
            Some(TransportError::Malformed(_))
        ));
    }

    #[test]
    fn an_unparseable_frame_after_connected_is_ignored_for_forward_compatibility() {
        let shared = Arc::new((Mutex::new(Shared::default()), Condvar::new()));
        let endpoint = parse_endpoint("wss://signal.example/ws").unwrap();
        let mut session = session_in(TransportState::Connected);
        let keep = handle_frame(
            &mut session,
            br#"{"type":"teleport","x":1}"#,
            &endpoint,
            &shared,
        );
        assert!(
            keep,
            "an established session must survive a future message type"
        );
        assert_eq!(session.state(), TransportState::Connected);
    }

    #[test]
    fn a_keepalive_does_not_fail_the_handshake() {
        let shared = Arc::new((Mutex::new(Shared::default()), Condvar::new()));
        let endpoint = parse_endpoint("wss://signal.example/ws").unwrap();
        let mut session = session_in(TransportState::AwaitingWelcome);
        assert!(handle_frame(
            &mut session,
            br#"{"type":"ping"}"#,
            &endpoint,
            &shared
        ));
        assert_eq!(session.state(), TransportState::AwaitingWelcome);
    }

    #[test]
    fn a_handle_starts_idle_and_shuts_down_cleanly() {
        // No worker is started here: the handle is constructed directly so the test never opens a
        // socket. What is under test is the shared state and the shutdown contract.
        let shared = Arc::new((Mutex::new(Shared::default()), Condvar::new()));
        let handle = Handle {
            shared: Arc::clone(&shared),
            cancelled: Arc::new(AtomicBool::new(false)),
            worker: Mutex::new(None),
        };
        let (state, error, session) = handle.snapshot();
        assert_eq!(state, TransportState::Idle);
        assert!(error.is_none());
        assert!(session.is_none());
        handle.shutdown();
        assert!(handle.is_cancelled());
    }

    #[test]
    fn publishing_wakes_a_waiter() {
        let shared = Arc::new((Mutex::new(Shared::default()), Condvar::new()));
        let waiter = Arc::clone(&shared);
        let thread = std::thread::spawn(move || {
            let (lock, condvar) = &*waiter;
            let guard = lock.lock().unwrap();
            let (guard, _) = condvar.wait_timeout(guard, Duration::from_secs(5)).unwrap();
            guard.state
        });
        std::thread::sleep(Duration::from_millis(50));
        publish(&shared, TransportState::AwaitingWelcome, None, None);
        assert_eq!(thread.join().unwrap(), TransportState::AwaitingWelcome);
    }

    #[test]
    fn a_candidate_is_taken_exactly_once() {
        let shared = Arc::new((Mutex::new(Shared::default()), Condvar::new()));
        let handle = Handle {
            shared: Arc::clone(&shared),
            cancelled: Arc::new(AtomicBool::new(false)),
            worker: Mutex::new(None),
        };
        push_candidate(&shared, "payload".into());
        assert_eq!(handle.take_candidate().as_deref(), Some("payload"));
        assert_eq!(handle.take_candidate(), None);
    }

    #[test]
    fn a_burst_of_candidates_is_kept_in_arrival_order() {
        let shared = Arc::new((Mutex::new(Shared::default()), Condvar::new()));
        let handle = Handle {
            shared: Arc::clone(&shared),
            cancelled: Arc::new(AtomicBool::new(false)),
            worker: Mutex::new(None),
        };
        for candidate in ["host", "srflx", "relay"] {
            push_candidate(&shared, candidate.into());
        }
        assert_eq!(handle.pending_candidate_count(), 3);
        assert_eq!(handle.take_candidate().as_deref(), Some("host"));
        assert_eq!(handle.take_candidate().as_deref(), Some("srflx"));
        assert_eq!(handle.take_candidate().as_deref(), Some("relay"));
        assert_eq!(handle.take_candidate(), None);
    }

    #[test]
    fn a_candidate_flood_is_bounded_and_drops_the_oldest() {
        let shared = Arc::new((Mutex::new(Shared::default()), Condvar::new()));
        let handle = Handle {
            shared: Arc::clone(&shared),
            cancelled: Arc::new(AtomicBool::new(false)),
            worker: Mutex::new(None),
        };
        for index in 0..(MAX_PENDING_CANDIDATES + 4) {
            push_candidate(&shared, format!("candidate-{index}"));
        }
        assert_eq!(handle.pending_candidate_count(), MAX_PENDING_CANDIDATES);
        assert_eq!(handle.take_candidate().as_deref(), Some("candidate-4"));
    }

    #[test]
    fn a_url_without_a_scheme_is_refused_without_connecting() {
        // Fail-closed on a bad URL: no DNS, no dial. This exercises the parser only.
        let error = parse_endpoint("not-a-url").unwrap_err();
        assert_eq!(
            error,
            nethernet_core::endpoint::EndpointError::MissingScheme
        );
    }

    #[test]
    fn the_rng_fraction_is_in_range() {
        for attempt in 0..100 {
            let value = rng_fraction(attempt);
            assert!((0.0..1.0).contains(&value), "attempt {attempt}: {value}");
        }
    }

    #[test]
    fn the_rng_fraction_varies_rather_than_retrying_in_lockstep() {
        let values: std::collections::HashSet<u64> = (0..64)
            .map(|attempt| (rng_fraction(attempt) * 1_000_000.0) as u64)
            .collect();
        assert!(
            values.len() > 1,
            "jitter must vary, otherwise every client retries together: {values:?}"
        );
    }

    #[test]
    fn a_cancelled_sleep_returns_immediately() {
        let cancelled = Arc::new(AtomicBool::new(true));
        let start = Instant::now();
        assert!(!sleep_cancellable(Duration::from_secs(30), &cancelled));
        assert!(
            start.elapsed() < Duration::from_secs(1),
            "cancel must not wait"
        );
    }

    #[test]
    fn an_uncancelled_short_sleep_returns_true() {
        let cancelled = Arc::new(AtomicBool::new(false));
        assert!(sleep_cancellable(Duration::from_millis(20), &cancelled));
    }
}
