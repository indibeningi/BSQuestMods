// The QUIC session with WARP (MASQUE proxy mode): one connection carries every TCP one, each in an HTTP/3 CONNECT.
use std::net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr, UdpSocket};
use std::sync::Arc;
use std::time::{Duration, Instant};

use quinn::crypto::rustls::QuicClientConfig;
use quinn::{Connection, Endpoint, RecvStream, SendStream, VarInt};
use rcgen::{CertificateParams, DistinguishedName, KeyPair, PKCS_ECDSA_P256_SHA256};
use rustls::client::danger::{HandshakeSignatureValid, ServerCertVerified, ServerCertVerifier};
use rustls::pki_types::{CertificateDer, PrivateKeyDer, PrivatePkcs8KeyDer, ServerName, SubjectPublicKeyInfoDer, UnixTime};
use rustls::{DigitallySignedStruct, SignatureScheme};
use socket2::{Domain, Protocol, Socket, Type};
use tokio::sync::Mutex;
use tokio::task::JoinSet;
use tokio::time::timeout;

use crate::account::Account;
use crate::h3;
use crate::log::{info, warning};

/// WARP's entry point for its proxy mode.
const SNI: &str = "consumer-masque-proxy.cloudflareclient.com";
// Registration gives no fixed ports: 443 is the usual one and the rest are the alternatives Cloudflare documents.
const PORTS: [u16; 7] = [443, 500, 1701, 4500, 4443, 8443, 8095];
const STAGGER: Duration = Duration::from_millis(800);
const SESSION_TIMEOUT: Duration = Duration::from_secs(8);
const STREAM_TIMEOUT: Duration = Duration::from_secs(10);
// After a failed attempt, incoming connections do not wait again for this long.
const DOWN_FOR: Duration = Duration::from_secs(20);
const MAX_HEADER_BLOCK: u64 = 64 * 1024;
const UDP_BUFFER: usize = 7 << 20;
const REQUEST_CANCELLED: VarInt = VarInt::from_u32(0x10c);

#[derive(Debug)]
pub enum TunnelError {
    /// WARP answered but did not open the connection to the destination.
    Refused(u16),
    /// There is no tunnel.
    Unavailable(String),
}

impl std::fmt::Display for TunnelError {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            TunnelError::Refused(status) => write!(formatter, "WARP could not connect to the destination (status {status})"),
            TunnelError::Unavailable(reason) => write!(formatter, "WARP is not available: {reason}"),
        }
    }
}

enum OpenError {
    Refused(u16),
    Lost(String),
}

struct Session {
    connection: Connection,
    // Closing the control stream is a protocol error: it lives as long as the session.
    _control: SendStream,
    server: SocketAddr,
}

#[derive(Default)]
struct State {
    session: Option<Arc<Session>>,
    down: Option<(Instant, String)>,
}

pub struct Tunnel {
    config: quinn::ClientConfig,
    addresses: Vec<IpAddr>,
    ports: Vec<u16>,
    state: Mutex<State>,
}

impl Tunnel {
    pub fn new(account: &Account) -> Result<Tunnel, String> {
        let mut addresses: Vec<IpAddr> = account.endpoints.iter().filter_map(|value| value.parse().ok()).collect();
        if addresses.is_empty() {
            addresses.push(IpAddr::V4(Ipv4Addr::new(162, 159, 198, 2)));
        }
        Ok(Tunnel {
            config: client_config(account)?,
            addresses,
            ports: PORTS.to_vec(),
            state: Mutex::default(),
        })
    }

    /// The server of the current session, if one is open. Never waits: the UI asks from the game thread.
    pub fn server(&self) -> Option<SocketAddr> {
        let state = self.state.try_lock().ok()?;
        state.session.as_ref().filter(|session| session.connection.close_reason().is_none()).map(|session| session.server)
    }

    /// Why the last attempt to reach WARP failed, if there has been no session since. Never waits either.
    pub fn failure(&self) -> Option<String> {
        let state = self.state.try_lock().ok()?;
        match &state.session {
            Some(session) if session.connection.close_reason().is_none() => None,
            _ => state.down.as_ref().map(|(_, reason)| reason.clone()),
        }
    }

    /// Opens a TCP connection from Cloudflare to `target`. What is sent and received goes in DATA frames.
    /// `may_skip`: the caller has another way out, so after a failure it does not wait for a reconnection.
    pub async fn connect(self: &Arc<Self>, target: SocketAddr, may_skip: bool) -> Result<(SendStream, RecvStream), TunnelError> {
        let authority = target.to_string();
        let mut reason = String::new();
        for _ in 0..2 {
            let session = self.session(may_skip).await?;
            let heard = session.connection.stats().udp_rx.datagrams;
            match timeout(STREAM_TIMEOUT, open(&session.connection, &authority)).await {
                Ok(Ok(streams)) => return Ok(streams),
                Ok(Err(OpenError::Refused(status))) => return Err(TunnelError::Refused(status)),
                Ok(Err(OpenError::Lost(why))) => reason = why,
                // If WARP kept talking, the session is alive and it is the destination that is slow.
                Err(_) if session.connection.stats().udp_rx.datagrams > heard => return Err(TunnelError::Refused(0)),
                Err(_) => reason = "no answer".into(),
            }
            // The session may have died unnoticed (network change, sleep): a new one, only once.
            self.drop_session(&session).await;
        }
        let mut state = self.state.lock().await;
        state.down = Some((Instant::now() + DOWN_FOR, reason.clone()));
        Err(TunnelError::Unavailable(reason))
    }

    /// Forgets a recent failure so that the next attempt connects right away.
    pub async fn retry_now(&self) {
        self.state.lock().await.down = None;
    }

    async fn drop_session(&self, dead: &Arc<Session>) {
        let mut state = self.state.lock().await;
        if state.session.as_ref().is_some_and(|session| Arc::ptr_eq(session, dead)) {
            state.session = None;
            dead.connection.close(VarInt::from_u32(0x100), b"");
        }
    }

    async fn session(self: &Arc<Self>, may_skip: bool) -> Result<Arc<Session>, TunnelError> {
        let mut state = self.state.lock().await;
        if let Some(session) = &state.session {
            if session.connection.close_reason().is_none() {
                return Ok(session.clone());
            }
            state.session = None;
        }
        if let Some((until, reason)) = &state.down {
            let reason = reason.clone();
            if Instant::now() < *until {
                return Err(TunnelError::Unavailable(reason));
            }
            if may_skip {
                // Postponed before the lock is released: one retry at a time.
                state.down = Some((Instant::now() + DOWN_FOR, reason.clone()));
                tokio::spawn(self.clone().revive());
                return Err(TunnelError::Unavailable(reason));
            }
        }
        let attempt = self.attempt().await;
        Self::settle(&mut state, attempt)
    }

    // The retry no connection waits for: it does not hold the lock while it connects.
    async fn revive(self: Arc<Self>) {
        let attempt = self.attempt().await;
        let mut state = self.state.lock().await;
        if state.session.is_none() {
            let _ = Self::settle(&mut state, attempt);
        }
    }

    async fn attempt(&self) -> Result<Session, String> {
        let started = Instant::now();
        let attempt = timeout(SESSION_TIMEOUT, self.race()).await.unwrap_or_else(|_| Err("no server answered in time".into()));
        match &attempt {
            Ok(session) => info!("Connected to WARP at {} in {} ms", session.server, started.elapsed().as_millis()),
            Err(reason) => warning!("Cannot connect to WARP: {reason}"),
        }
        attempt
    }

    fn settle(state: &mut State, attempt: Result<Session, String>) -> Result<Arc<Session>, TunnelError> {
        match attempt {
            Ok(session) => {
                let session = Arc::new(session);
                state.session = Some(session.clone());
                state.down = None;
                Ok(session)
            }
            Err(reason) => {
                state.down = Some((Instant::now() + DOWN_FOR, reason.clone()));
                Err(TunnelError::Unavailable(reason))
            }
        }
    }

    fn candidates(&self) -> Vec<SocketAddr> {
        let usable: Vec<IpAddr> = self.addresses.iter().copied().filter(|address| reachable(*address)).collect();
        self.ports.iter().flat_map(|&port| usable.iter().map(move |&address| SocketAddr::new(address, port))).collect()
    }

    // Each candidate gets a short head start over the next; a failure moves on without waiting.
    async fn race(&self) -> Result<Session, String> {
        let candidates = self.candidates();
        if candidates.is_empty() {
            return Err("no network route to any WARP server".into());
        }
        let mut attempts = JoinSet::new();
        let mut next = 0;
        let mut failure = String::from("no server answered");
        loop {
            if next < candidates.len() {
                attempts.spawn(dial(self.config.clone(), candidates[next]));
                next += 1;
            }
            let finished = if next < candidates.len() {
                match timeout(STAGGER, attempts.join_next()).await {
                    Ok(finished) => finished,
                    Err(_) => continue,
                }
            } else {
                attempts.join_next().await
            };
            match finished {
                Some(Ok(Ok(session))) => return Ok(session),
                Some(Ok(Err(reason))) => failure = reason,
                Some(Err(error)) => failure = error.to_string(),
                None if next >= candidates.len() => return Err(failure),
                None => {}
            }
        }
    }
}

// Connecting a UDP socket sends nothing but tells whether there is a route (the local network may lack IPv6).
fn reachable(address: IpAddr) -> bool {
    let local: IpAddr = if address.is_ipv4() { Ipv4Addr::UNSPECIFIED.into() } else { Ipv6Addr::UNSPECIFIED.into() };
    UdpSocket::bind((local, 0)).and_then(|socket| socket.connect((address, 443))).is_ok()
}

async fn dial(config: quinn::ClientConfig, server: SocketAddr) -> Result<Session, String> {
    let local: IpAddr = if server.is_ipv4() { Ipv4Addr::UNSPECIFIED.into() } else { Ipv6Addr::UNSPECIFIED.into() };
    let endpoint = endpoint(SocketAddr::new(local, 0)).map_err(|error| error.to_string())?;
    let connection = endpoint
        .connect_with(config, server, SNI)
        .map_err(|error| error.to_string())?
        .await
        .map_err(|error| error.to_string())?;
    let mut control = connection.open_uni().await.map_err(|error| error.to_string())?;
    control.write_all(&h3::CONTROL_PREFACE).await.map_err(|error| error.to_string())?;
    // The server's control and QPACK streams have to be read, although nothing in them is used.
    let server_streams = connection.clone();
    tokio::spawn(async move {
        while let Ok(mut stream) = server_streams.accept_uni().await {
            tokio::spawn(async move {
                let mut buffer = [0u8; 512];
                while let Ok(Some(_)) = stream.read(&mut buffer).await {}
            });
        }
    });
    Ok(Session { connection, _control: control, server })
}

// With the default UDP buffer whole bursts are lost and WARP slows down. The system trims any excess.
fn endpoint(local: SocketAddr) -> std::io::Result<Endpoint> {
    let socket = Socket::new(Domain::for_address(local), Type::DGRAM, Some(Protocol::UDP))?;
    let _ = socket.set_recv_buffer_size(UDP_BUFFER);
    let _ = socket.set_send_buffer_size(UDP_BUFFER);
    socket.bind(&local.into())?;
    Endpoint::new(Default::default(), None, socket.into(), Arc::new(quinn::TokioRuntime))
}

async fn open(connection: &Connection, authority: &str) -> Result<(SendStream, RecvStream), OpenError> {
    let lost = |error: &dyn std::fmt::Display| OpenError::Lost(error.to_string());
    let (mut send, mut recv) = connection.open_bi().await.map_err(|error| lost(&error))?;
    send.write_all(&h3::connect_request(authority)).await.map_err(|error| lost(&error))?;
    let status = match read_status(&mut recv).await {
        Ok(status) => status,
        // A refused stream does not spoil the session; losing the connection does.
        Err(reason) => {
            return Err(match connection.close_reason() {
                Some(closed) => OpenError::Lost(closed.to_string()),
                None => {
                    info!("WARP refused {authority}: {reason}");
                    OpenError::Refused(0)
                }
            })
        }
    };
    if !(200..=299).contains(&status) {
        return Err(OpenError::Refused(status));
    }
    Ok((send, recv))
}

async fn read_status(recv: &mut RecvStream) -> Result<u16, String> {
    loop {
        let (kind, length) = read_frame_header(recv).await?.ok_or("closed without answering")?;
        if length > MAX_HEADER_BLOCK || kind == h3::DATA {
            return Err("invalid HTTP/3 response".into());
        }
        let mut payload = vec![0; length as usize];
        recv.read_exact(&mut payload).await.map_err(|error| error.to_string())?;
        if kind == h3::HEADERS {
            return Ok(h3::read_status(&payload));
        }
    }
}

/// Type and length of the next frame, or `None` if the other end finished right between two.
pub async fn read_frame_header(recv: &mut RecvStream) -> Result<Option<(u64, u64)>, String> {
    let Some(kind) = read_varint(recv).await? else { return Ok(None) };
    let length = read_varint(recv).await?.ok_or("truncated HTTP/3 frame")?;
    Ok(Some((kind, length)))
}

async fn read_varint(recv: &mut RecvStream) -> Result<Option<u64>, String> {
    let mut byte = [0u8; 1];
    match recv.read(&mut byte).await.map_err(|error| error.to_string())? {
        Some(1) => {}
        _ => return Ok(None),
    }
    let mut value = u64::from(byte[0] & 0x3f);
    for _ in 1..(1u8 << (byte[0] >> 6)) {
        recv.read_exact(&mut byte).await.map_err(|error| error.to_string())?;
        value = (value << 8) | u64::from(byte[0]);
    }
    Ok(Some(value))
}

/// Aborts a half-done connection so that the other end does not take it as complete.
pub fn abort(send: &mut SendStream, recv: &mut RecvStream) {
    let _ = send.reset(REQUEST_CANCELLED);
    let _ = recv.stop(REQUEST_CANCELLED);
}

// The tunnel certificate is not signed by any public authority: only the key given at registration is trusted. The
// handshake signature is verified with that key, so it does not matter which certificate is presented.
#[derive(Debug)]
struct Pinned {
    server_key: Vec<u8>,
    algorithms: rustls::crypto::WebPkiSupportedAlgorithms,
}

impl ServerCertVerifier for Pinned {
    fn verify_server_cert(
        &self,
        _: &CertificateDer<'_>,
        _: &[CertificateDer<'_>],
        _: &ServerName<'_>,
        _: &[u8],
        _: UnixTime,
    ) -> Result<ServerCertVerified, rustls::Error> {
        Ok(ServerCertVerified::assertion())
    }

    fn verify_tls12_signature(
        &self,
        _: &[u8],
        _: &CertificateDer<'_>,
        _: &DigitallySignedStruct,
    ) -> Result<HandshakeSignatureValid, rustls::Error> {
        Err(rustls::Error::General("TLS 1.2 is not used".into()))
    }

    fn verify_tls13_signature(
        &self,
        message: &[u8],
        _: &CertificateDer<'_>,
        signature: &DigitallySignedStruct,
    ) -> Result<HandshakeSignatureValid, rustls::Error> {
        rustls::crypto::verify_tls13_signature_with_raw_key(
            message,
            &SubjectPublicKeyInfoDer::from(self.server_key.as_slice()),
            signature,
            &self.algorithms,
        )
    }

    fn supported_verify_schemes(&self) -> Vec<SignatureScheme> {
        self.algorithms.supported_schemes()
    }
}

// The device authenticates with a self-signed certificate of the key it enrolled.
fn client_config(account: &Account) -> Result<quinn::ClientConfig, String> {
    let provider = Arc::new(rustls::crypto::ring::default_provider());
    let der = account.private_key_der()?;
    let key = KeyPair::from_pkcs8_der_and_sign_algo(&PrivatePkcs8KeyDer::from(der.clone()), &PKCS_ECDSA_P256_SHA256)
        .map_err(|error| format!("Invalid private key: {error}"))?;
    let mut params = CertificateParams::default();
    params.distinguished_name = DistinguishedName::new();
    let certificate = params.self_signed(&key).map_err(|error| error.to_string())?;

    let verifier = Pinned { server_key: account.server_key_der()?, algorithms: provider.signature_verification_algorithms };
    let mut tls = rustls::ClientConfig::builder_with_provider(provider)
        .with_protocol_versions(&[&rustls::version::TLS13])
        .map_err(|error| error.to_string())?
        .dangerous()
        .with_custom_certificate_verifier(Arc::new(verifier))
        .with_client_auth_cert(vec![certificate.der().clone()], PrivateKeyDer::Pkcs8(PrivatePkcs8KeyDer::from(der)))
        .map_err(|error| format!("Invalid private key: {error}"))?;
    tls.alpn_protocols = vec![b"h3".to_vec()];

    let mut transport = quinn::TransportConfig::default();
    transport
        .max_concurrent_bidi_streams(VarInt::from_u32(0))
        .max_concurrent_uni_streams(VarInt::from_u32(8))
        .max_idle_timeout(Some(VarInt::from_u32(40_000).into()))
        .keep_alive_interval(Some(Duration::from_secs(15)))
        .stream_receive_window(VarInt::from_u32(2 << 20))
        .receive_window(VarInt::from_u32(16 << 20));
    let quic = QuicClientConfig::try_from(tls).map_err(|error| error.to_string())?;
    let mut config = quinn::ClientConfig::new(Arc::new(quic));
    config.transport_config(Arc::new(transport));
    Ok(config)
}
