// Checks the core against the real Cloudflare, on a PC or on the headset (adb), without the game.
//
//   qwcheck <folder> [--register-accepting-cloudflare-terms]
//   qwcheck <folder> --kill-switch        on the headset: nothing leaves outside WARP, and the tunnel works
//   qwcheck <folder> --kill-switch-down   the same with a folder whose tunnel cannot work: nothing leaves at all
//
// The folder is the mod's data folder: it needs device.json.
#[cfg(target_os = "android")]
use std::io::{Read, Write};
use std::net::{Ipv4Addr, SocketAddr, ToSocketAddrs};
use std::path::Path;
use std::process::ExitCode;
use std::sync::atomic::Ordering::Relaxed;
use std::sync::Arc;
use std::time::{Duration, Instant};

use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpSocket;
use warp_core::engine::{trace, Engine};

fn main() -> ExitCode {
    let arguments: Vec<String> = std::env::args().skip(1).collect();
    #[cfg(target_os = "android")]
    if let [directory, mode] = arguments.as_slice() {
        if let Some(expect_warp) = match mode.as_str() {
            "--kill-switch" => Some(true),
            "--kill-switch-down" => Some(false),
            _ => None,
        } {
            return report(kill_switch::check(Path::new(directory), expect_warp));
        }
    }
    let Some(directory) = arguments.first() else {
        eprintln!("usage: qwcheck <data folder> [--register-accepting-cloudflare-terms]");
        return ExitCode::from(2);
    };
    report(run(Path::new(directory), arguments.iter().any(|value| value == "--register-accepting-cloudflare-terms")))
}

fn report(result: Result<(), String>) -> ExitCode {
    match result {
        Ok(()) => {
            println!("ALL CHECKS PASSED");
            ExitCode::SUCCESS
        }
        Err(error) => {
            println!("FAILED: {error}");
            ExitCode::FAILURE
        }
    }
}

fn run(directory: &Path, register: bool) -> Result<(), String> {
    let engine = Engine::start(directory).map_err(|error| error.to_string())?;
    if !engine.has_account() && register {
        engine.register();
        while engine.busy.load(Relaxed) {
            std::thread::sleep(Duration::from_millis(100));
        }
        println!("registration: {:?}", engine.message());
    }
    let tunnel = engine.route.tunnel().ok_or("there is no device.json in that folder")?;

    let started = Instant::now();
    println!("tunnel: {} ({} ms)", engine.block_on(trace(&tunnel))?, started.elapsed().as_millis());
    println!("server: {:?}", tunnel.server());

    // What the hook does: announce the source port and connect to the relay.
    let web = resolve("www.cloudflare.com", 80)?;
    let started = Instant::now();
    let text = engine.block_on(through_relay(&engine, web, "www.cloudflare.com", "/cdn-cgi/trace"))?;
    let text = String::from_utf8_lossy(&text);
    if !text.contains("warp=on") && !text.contains("warp=plus") {
        return Err(format!("the relay did not go through WARP: {text}"));
    }
    println!("relay: warp=on ({} ms)", started.elapsed().as_millis());

    let started = Instant::now();
    let failures = engine.block_on(async {
        let mut requests = tokio::task::JoinSet::new();
        for _ in 0..100 {
            let engine = engine.clone();
            requests.spawn(async move { through_relay(&engine, web, "www.cloudflare.com", "/cdn-cgi/trace").await });
        }
        let mut failures = 0;
        while let Some(result) = requests.join_next().await {
            if !matches!(result, Ok(Ok(body)) if String::from_utf8_lossy(&body).contains("warp=")) {
                failures += 1;
            }
        }
        failures
    });
    println!("100 parallel connections: {failures} failed ({} ms)", started.elapsed().as_millis());
    if failures > 0 {
        return Err("parallel connections failed".into());
    }

    // The reference: the same download without the tunnel, over the same network.
    let speed = resolve("speed.cloudflare.com", 80)?;
    let started = Instant::now();
    let direct = engine.block_on(async {
        let mut stream = tokio::net::TcpStream::connect(speed).await?;
        stream.write_all(request("speed.cloudflare.com", "/__down?bytes=30000000").as_bytes()).await?;
        let mut response = Vec::new();
        stream.read_to_end(&mut response).await?;
        Ok::<_, std::io::Error>(response.len())
    });
    let direct = direct.map_err(|error| error.to_string())?;
    println!("direct download: {:.0} Mbit/s", direct as f64 * 8.0 / 1e6 / started.elapsed().as_secs_f64());

    let started = Instant::now();
    let body = engine.block_on(through_relay(&engine, speed, "speed.cloudflare.com", "/__down?bytes=30000000"))?;
    let seconds = started.elapsed().as_secs_f64();
    println!(
        "download: {:.1} MB in {seconds:.2} s ({:.0} Mbit/s)",
        body.len() as f64 / 1e6,
        body.len() as f64 * 8.0 / 1e6 / seconds
    );
    if body.len() < 30_000_000 {
        return Err("the download was cut short".into());
    }

    #[cfg(target_os = "android")]
    hooked(&engine, web)?;

    let stats = &engine.route.stats;
    println!(
        "stats: warp {} direct {} failed {}",
        stats.through_warp.load(Relaxed),
        stats.direct.load(Relaxed),
        stats.failed.load(Relaxed)
    );
    if stats.direct.load(Relaxed) > 0 || stats.failed.load(Relaxed) > 0 {
        return Err("some connections did not go through WARP".into());
    }
    Ok(())
}

fn resolve(host: &str, port: u16) -> Result<SocketAddr, String> {
    (host, port)
        .to_socket_addrs()
        .map_err(|error| error.to_string())?
        .find(SocketAddr::is_ipv4)
        .ok_or_else(|| format!("{host} has no IPv4 address"))
}

async fn through_relay(engine: &Arc<Engine>, target: SocketAddr, host: &str, path: &str) -> Result<Vec<u8>, String> {
    let error = |error: std::io::Error| error.to_string();
    let socket = TcpSocket::new_v4().map_err(error)?;
    socket.bind((Ipv4Addr::LOCALHOST, 0).into()).map_err(error)?;
    engine.relay.expect(false, socket.local_addr().map_err(error)?.port(), target);
    let mut stream = socket.connect((Ipv4Addr::LOCALHOST, engine.relay.v4).into()).await.map_err(error)?;
    stream.write_all(request(host, path).as_bytes()).await.map_err(error)?;
    let mut response = Vec::new();
    stream.read_to_end(&mut response).await.map_err(error)?;
    body_of(response)
}

fn request(host: &str, path: &str) -> String {
    format!("GET {path} HTTP/1.1\r\nHost: {host}\r\nUser-Agent: warp-client/1.0\r\nConnection: close\r\n\r\n")
}

fn body_of(mut response: Vec<u8>) -> Result<Vec<u8>, String> {
    if !response.starts_with(b"HTTP/1.1 200") {
        return Err(format!("unexpected answer: {}", String::from_utf8_lossy(&response[..response.len().min(100)])));
    }
    let start = response.windows(4).position(|window| window == b"\r\n\r\n").ok_or("no body")? + 4;
    response.drain(..start);
    Ok(response)
}

// On the headset, also: install the hook and connect with the standard library, as any program would.
#[cfg(target_os = "android")]
fn hooked(engine: &Arc<Engine>, target: SocketAddr) -> Result<(), String> {
    use std::net::{SocketAddrV6, TcpStream};

    warp_core::hook::install(engine)?;
    let fetch = |address: SocketAddr, stream: std::io::Result<TcpStream>| -> Result<(), String> {
        let mut stream = stream.map_err(|error| format!("connect to {address}: {error}"))?;
        stream.write_all(request("www.cloudflare.com", "/cdn-cgi/trace").as_bytes()).map_err(|error| error.to_string())?;
        let mut response = Vec::new();
        stream.read_to_end(&mut response).map_err(|error| error.to_string())?;
        let text = String::from_utf8_lossy(&body_of(response)?).into_owned();
        if !text.contains("warp=on") && !text.contains("warp=plus") {
            return Err(format!("the hooked connection did not use WARP: {text}"));
        }
        Ok(())
    };
    // Blocking, with a timeout (non-blocking inside) and through an IPv6 socket holding an IPv4 address.
    fetch(target, TcpStream::connect(target))?;
    println!("hook: blocking connect went through WARP");
    fetch(target, TcpStream::connect_timeout(&target, Duration::from_secs(5)))?;
    println!("hook: non-blocking connect went through WARP");
    if let SocketAddr::V4(v4) = target {
        let mapped = SocketAddr::V6(SocketAddrV6::new(v4.ip().to_ipv6_mapped(), v4.port(), 0, 0));
        fetch(mapped, TcpStream::connect(mapped))?;
        println!("hook: dual-stack connect went through WARP");
    }
    Ok(())
}

#[cfg(target_os = "android")]
mod kill_switch {
    use std::io::{Read, Write};
    use std::net::{SocketAddr, TcpStream, UdpSocket};
    use std::os::fd::AsRawFd;
    use std::path::Path;
    use std::sync::atomic::Ordering::Relaxed;
    use std::time::Duration;

    use tokio::net::TcpSocket;
    use warp_core::engine::Engine;

    use super::{request, resolve};

    fn expect(holds: bool, what: &str) -> Result<(), String> {
        println!("{} {what}", if holds { "ok  " } else { "FAIL" });
        if holds { Ok(()) } else { Err(what.to_string()) }
    }

    fn unreachable<T>(result: std::io::Result<T>) -> bool {
        matches!(result, Err(error) if error.raw_os_error() == Some(libc::ENETUNREACH))
    }

    // What comes back from a plain request on an already open connection; empty if it was cut.
    fn answer(stream: &mut TcpStream) -> String {
        let _ = stream.set_read_timeout(Some(Duration::from_secs(20)));
        let _ = stream.write_all(request("www.cloudflare.com", "/cdn-cgi/trace").as_bytes());
        let mut response = Vec::new();
        let _ = stream.read_to_end(&mut response);
        String::from_utf8_lossy(&response).into_owned()
    }

    fn address_of(socket: &SocketAddr) -> libc::sockaddr_in {
        let SocketAddr::V4(v4) = socket else { panic!("IPv4 only") };
        let mut value: libc::sockaddr_in = unsafe { std::mem::zeroed() };
        value.sin_family = libc::AF_INET as libc::sa_family_t;
        value.sin_port = v4.port().to_be();
        value.sin_addr.s_addr = u32::from_ne_bytes(v4.ip().octets());
        value
    }

    fn errno() -> Option<i32> {
        std::io::Error::last_os_error().raw_os_error()
    }

    pub fn check(directory: &Path, expect_warp: bool) -> Result<(), String> {
        let io = |error: std::io::Error| error.to_string();
        let engine = Engine::start(directory).map_err(io)?;
        println!("kill switch at start: {}", engine.route.kill_switch.load(Relaxed));
        warp_core::hook::install(&engine)?;
        expect(engine.udp_guarded.load(Relaxed), "connect, sendto, sendmsg and sendmmsg are hooked")?;

        let web = resolve("www.cloudflare.com", 80)?;
        let dns: SocketAddr = "1.1.1.1:53".parse().map_err(|_| "address")?;
        engine.set_kill_switch(false);
        engine.set_enabled(false);
        let mut before = TcpStream::connect(web).map_err(io)?;
        let before_udp = UdpSocket::bind("0.0.0.0:0").map_err(io)?;
        before_udp.connect(dns).map_err(io)?;
        expect(before_udp.send(b"x").is_ok(), "switch off: UDP leaves as usual")?;

        engine.set_kill_switch(true);
        expect(answer(&mut before).is_empty(), "the direct TCP connection opened before is cut")?;
        expect(before_udp.send(b"x").is_err(), "the UDP socket connected before cannot send")?;
        expect(unsafe { libc::write(before_udp.as_raw_fd(), b"x".as_ptr().cast(), 1) } < 0, "nor with write()")?;

        let udp = UdpSocket::bind("0.0.0.0:0").map_err(io)?;
        expect(unreachable(udp.send_to(b"x", dns)), "sendto a public address is refused")?;
        expect(unreachable(udp.connect(dns)), "connecting a UDP socket to a public address is refused")?;
        let six = UdpSocket::bind("[::]:0").map_err(io)?;
        expect(unreachable(six.send_to(b"x", "[2606:4700:4700::1111]:53")), "the same over IPv6")?;
        expect(unreachable(six.send_to(b"x", "[::ffff:1.1.1.1]:53")), "and with a mapped IPv4 address")?;
        let mut target = address_of(&dns);
        let mut byte = *b"x";
        let mut part = libc::iovec { iov_base: byte.as_mut_ptr().cast(), iov_len: 1 };
        let mut message: libc::mmsghdr = unsafe { std::mem::zeroed() };
        message.msg_hdr.msg_name = std::ptr::from_mut(&mut target).cast();
        message.msg_hdr.msg_namelen = std::mem::size_of_val(&target) as libc::socklen_t;
        message.msg_hdr.msg_iov = &mut part;
        message.msg_hdr.msg_iovlen = 1;
        let sent = unsafe { libc::sendmsg(udp.as_raw_fd(), &message.msg_hdr, 0) };
        expect(sent < 0 && errno() == Some(libc::ENETUNREACH), "sendmsg is refused")?;
        let sent = unsafe { libc::sendmmsg(udp.as_raw_fd(), &mut message, 1, 0) };
        expect(sent < 0 && errno() == Some(libc::ENETUNREACH), "sendmmsg is refused")?;

        // The local network is not the internet.
        expect(udp.send_to(b"x", "192.168.5.1:9").is_ok(), "UDP to the local network still leaves")?;
        let local = TcpStream::connect_timeout(&"192.168.5.1:80".parse().map_err(|_| "address")?, Duration::from_secs(3));
        expect(!unreachable(local), "TCP to the local network is not refused")?;

        // Ways around the redirection.
        let ours = {
            let probe = UdpSocket::bind("0.0.0.0:0").map_err(io)?;
            probe.connect("192.168.5.1:9").map_err(io)?;
            probe.local_addr().map_err(io)?.ip()
        };
        let bound = engine.block_on(async {
            let socket = TcpSocket::new_v4()?;
            socket.bind((ours, 0).into())?;
            socket.connect(web).await.map(drop)
        });
        expect(unreachable(bound), "a socket bound to the Wi-Fi address cannot reach the internet")?;
        let fast = socket2::Socket::new(socket2::Domain::IPV4, socket2::Type::STREAM, None).map_err(io)?;
        let target = address_of(&web);
        let sent = unsafe {
            libc::sendto(fast.as_raw_fd(), b"x".as_ptr().cast(), 1, libc::MSG_FASTOPEN,
                         std::ptr::from_ref(&target).cast(), std::mem::size_of_val(&target) as libc::socklen_t)
        };
        expect(sent < 0 && errno() == Some(libc::ENETUNREACH), "TCP fast open is refused")?;

        // The switch wins over "Use WARP: off" and "connect directly: on".
        engine.set_fallback(true);
        let direct = engine.route.stats.direct.load(Relaxed);
        for (name, stream) in [("blocking", TcpStream::connect(web)),
                               ("non-blocking", TcpStream::connect_timeout(&web, Duration::from_secs(5)))] {
            let text = stream.map(|mut stream| answer(&mut stream)).unwrap_or_default();
            if expect_warp {
                expect(text.contains("warp=on") || text.contains("warp=plus"), &format!("{name} connect goes through WARP"))?;
            } else {
                expect(text.is_empty(), &format!("{name} connect gets nothing: WARP cannot be used"))?;
            }
        }
        expect(engine.route.stats.direct.load(Relaxed) == direct, "no connection left directly")?;
        if !expect_warp {
            println!("failure: {:?}", engine.route.tunnel().and_then(|tunnel| tunnel.failure()));
        }

        engine.set_kill_switch(false);
        let mut after = TcpStream::connect(web).map_err(io)?;
        expect(answer(&mut after).contains("warp=off"), "switch off again: back to direct")?;
        expect(udp.send_to(b"x", dns).is_ok(), "and UDP leaves again")?;
        engine.set_kill_switch(true);
        // Left on: the next run must find it on.
        Ok(())
    }
}
