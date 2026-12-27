// Receives the redirected connections inside the process and opens them through WARP to the destination they wanted.
// It is not a proxy for other programs: it only serves the source ports announced by the connect hook.
use std::cell::Cell;
use std::collections::HashMap;
use std::net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering::Relaxed};
use std::sync::{Arc, Mutex, RwLock};
use std::time::{Duration, Instant};

use quinn::{RecvStream, SendStream};
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};
use tokio::net::{TcpListener, TcpStream};
use tokio::time::timeout;

use crate::h3;
use crate::log::{info, warning};
use crate::tunnel::{self, Tunnel, TunnelError};

const CHUNK: usize = 16 * 1024;
const DIRECT_TIMEOUT: Duration = Duration::from_secs(10);
const PENDING_LIFETIME: Duration = Duration::from_secs(30);

thread_local! {
    static BYPASS: Cell<bool> = const { Cell::new(false) };
}

/// Marks the current thread so that its connections are not redirected: they are the mod's own.
pub fn bypass_this_thread() {
    BYPASS.with(|bypass| bypass.set(true));
}

pub fn is_bypassed() -> bool {
    BYPASS.try_with(Cell::get).unwrap_or(true)
}

/// This device, the local network and multicast always go direct.
pub fn is_local(address: IpAddr) -> bool {
    match address {
        IpAddr::V4(v4) => {
            let [a, b, ..] = v4.octets();
            matches!(a, 0 | 10 | 127 | 224..) || (a == 172 && (16..=31).contains(&b)) || (a == 192 && b == 168)
                // Link local and carrier-grade NAT (100.64/10).
                || (a == 169 && b == 254) || (a == 100 && (64..=127).contains(&b))
        }
        IpAddr::V6(v6) => match v6.to_ipv4_mapped() {
            Some(mapped) => is_local(IpAddr::V4(mapped)),
            None => {
                let first = v6.segments()[0];
                v6.is_loopback() || v6.is_unspecified() || v6.is_multicast()
                    || (first & 0xffc0) == 0xfe80 || (first & 0xfe00) == 0xfc00
            }
        },
    }
}

#[derive(Default)]
pub struct Stats {
    pub through_warp: AtomicU64,
    pub direct: AtomicU64,
    pub failed: AtomicU64,
    pub active: AtomicU64,
    pub sent: AtomicU64,
    pub received: AtomicU64,
}

/// What can be changed while the relay is running.
#[derive(Default)]
pub struct Route {
    pub tunnel: RwLock<Option<Arc<Tunnel>>>,
    pub fallback: AtomicBool,
    /// Nothing may reach the internet outside WARP, whatever `fallback` says.
    pub kill_switch: AtomicBool,
    pub stats: Stats,
}

impl Route {
    pub fn may_go_direct(&self) -> bool {
        self.fallback.load(Relaxed) && !self.kill_switch.load(Relaxed)
    }

    pub fn tunnel(&self) -> Option<Arc<Tunnel>> {
        self.tunnel.read().ok().and_then(|tunnel| tunnel.clone())
    }
}

type Pending = Mutex<HashMap<(bool, u16), (SocketAddr, Instant)>>;

pub struct Relay {
    pub v4: u16,
    pub v6: Option<u16>,
    pending: Arc<Pending>,
}

impl Relay {
    pub async fn start(route: Arc<Route>) -> std::io::Result<Relay> {
        let pending: Arc<Pending> = Arc::default();
        let v4 = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).await?;
        let v6 = TcpListener::bind((Ipv6Addr::LOCALHOST, 0)).await.ok();
        let relay = Relay {
            v4: v4.local_addr()?.port(),
            v6: v6.as_ref().and_then(|listener| listener.local_addr().ok()).map(|address| address.port()),
            pending: pending.clone(),
        };
        tokio::spawn(accept(v4, false, pending.clone(), route.clone()));
        if let Some(listener) = v6 {
            tokio::spawn(accept(listener, true, pending, route));
        }
        Ok(relay)
    }

    /// Announces that the connection coming from `port` wanted to reach `target`.
    pub fn expect(&self, six: bool, port: u16, target: SocketAddr) {
        if let Ok(mut pending) = self.pending.lock() {
            if pending.len() >= 256 {
                pending.retain(|_, (_, since)| since.elapsed() < PENDING_LIFETIME);
            }
            pending.insert((six, port), (target, Instant::now()));
        }
    }
}

async fn accept(listener: TcpListener, six: bool, pending: Arc<Pending>, route: Arc<Route>) {
    loop {
        match listener.accept().await {
            Ok((client, peer)) => {
                let entry = pending.lock().ok().and_then(|mut pending| pending.remove(&(six, peer.port())));
                match entry {
                    Some((target, since)) if peer.ip().is_loopback() && since.elapsed() < PENDING_LIFETIME => {
                        tokio::spawn(serve(client, target, route.clone()));
                    }
                    _ => drop(client),
                }
            }
            Err(error) => {
                warning!("Accept failed: {error}");
                tokio::time::sleep(Duration::from_millis(200)).await;
            }
        }
    }
}

enum Upstream {
    Warp(SendStream, RecvStream),
    Direct(TcpStream),
}

async fn upstream(target: SocketAddr, route: &Route) -> Result<Upstream, String> {
    let reason = match route.tunnel() {
        Some(tunnel) => match tunnel.connect(target, route.may_go_direct()).await {
            Ok((send, recv)) => return Ok(Upstream::Warp(send, recv)),
            Err(error @ TunnelError::Unavailable(_)) | Err(error @ TunnelError::Refused(_)) => error.to_string(),
        },
        None => "no WARP device yet".into(),
    };
    if !route.may_go_direct() {
        return Err(reason);
    }
    warning!("{target} leaves directly: {reason}");
    match timeout(DIRECT_TIMEOUT, TcpStream::connect(target)).await {
        // The kill switch may have been turned on while this was connecting.
        Ok(Ok(_)) if !route.may_go_direct() => Err(reason),
        Ok(Ok(stream)) => {
            let _ = stream.set_nodelay(true);
            Ok(Upstream::Direct(stream))
        }
        Ok(Err(error)) => Err(error.to_string()),
        Err(_) => Err("timed out".into()),
    }
}

// With a zero linger, closing sends an RST at once without blocking.
fn reset(socket: &TcpStream) {
    let _ = socket2::SockRef::from(socket).set_linger(Some(Duration::ZERO));
}

async fn serve(mut client: TcpStream, target: SocketAddr, route: Arc<Route>) {
    let _ = client.set_nodelay(true);
    let stats = &route.stats;
    let upstream = match upstream(target, &route).await {
        Ok(upstream) => upstream,
        Err(reason) => {
            warning!("{target} failed: {reason}");
            stats.failed.fetch_add(1, Relaxed);
            // The application already believes it is connected: cut it off hard, like a refused connection.
            reset(&client);
            return;
        }
    };
    stats.active.fetch_add(1, Relaxed);
    let result = match upstream {
        Upstream::Warp(send, recv) => {
            stats.through_warp.fetch_add(1, Relaxed);
            info!("{target} via WARP");
            pump(&mut client, send, recv, stats).await
        }
        Upstream::Direct(mut server) => {
            stats.direct.fetch_add(1, Relaxed);
            tokio::io::copy_bidirectional(&mut client, &mut server)
                .await
                .map(|(sent, received)| {
                    stats.sent.fetch_add(sent, Relaxed);
                    stats.received.fetch_add(received, Relaxed);
                })
                .map_err(|error| error.to_string())
        }
    };
    if result.is_err() {
        reset(&client);
    }
    stats.active.fetch_sub(1, Relaxed);
}

/// Copies both ways between `local` and an open CONNECT. Each direction ends on its own, to honor half closes; an
/// error cuts both.
pub async fn pump<S: AsyncRead + AsyncWrite + Unpin>(
    local: &mut S,
    mut send: SendStream,
    mut recv: RecvStream,
    stats: &Stats,
) -> Result<(), String> {
    let result = {
        let (reader, writer) = tokio::io::split(local);
        tokio::try_join!(upload(reader, &mut send, &stats.sent), download(&mut recv, writer, &stats.received))
    };
    if result.is_err() {
        tunnel::abort(&mut send, &mut recv);
    }
    result.map(|_| ())
}

async fn upload<R: AsyncRead + Unpin>(mut local: R, send: &mut SendStream, total: &AtomicU64) -> Result<(), String> {
    let mut buffer = vec![0u8; CHUNK];
    let mut frame = Vec::with_capacity(CHUNK + 8);
    loop {
        let count = local.read(&mut buffer).await.map_err(|error| error.to_string())?;
        if count == 0 {
            let _ = send.finish();
            return Ok(());
        }
        frame.clear();
        h3::data_header(&mut frame, count);
        frame.extend_from_slice(&buffer[..count]);
        send.write_all(&frame).await.map_err(|error| error.to_string())?;
        total.fetch_add(count as u64, Relaxed);
    }
}

async fn download<W: AsyncWrite + Unpin>(recv: &mut RecvStream, mut local: W, total: &AtomicU64) -> Result<(), String> {
    let mut buffer = vec![0u8; CHUNK];
    while let Some((kind, mut remaining)) = tunnel::read_frame_header(recv).await? {
        // Frames other than DATA are read and ignored.
        while remaining > 0 {
            let wanted = remaining.min(CHUNK as u64) as usize;
            let count = recv
                .read(&mut buffer[..wanted])
                .await
                .map_err(|error| error.to_string())?
                .ok_or("truncated HTTP/3 data")?;
            remaining -= count as u64;
            if kind == h3::DATA {
                local.write_all(&buffer[..count]).await.map_err(|error| error.to_string())?;
                total.fetch_add(count as u64, Relaxed);
            }
        }
    }
    let _ = local.shutdown().await;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn local_destinations_stay_direct() {
        for address in ["127.0.0.1", "10.1.2.3", "172.16.0.1", "172.31.255.1", "192.168.1.20", "169.254.1.1",
                        "100.64.0.1", "224.0.0.251", "255.255.255.255", "0.0.0.0", "::1", "::", "fe80::1", "fd00::1",
                        "ff02::fb", "::ffff:192.168.1.1"] {
            assert!(is_local(address.parse().unwrap()), "{address}");
        }
        for address in ["1.1.1.1", "172.32.0.1", "100.128.0.1", "188.114.96.3", "162.159.198.2", "2606:4700::1",
                        "::ffff:104.16.0.1"] {
            assert!(!is_local(address.parse().unwrap()), "{address}");
        }
    }
}
