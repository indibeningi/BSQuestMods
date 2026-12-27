// Checks the core against the real Cloudflare, on a PC or on the headset (adb), without the game.
//
//   qwcheck <folder> [--register-accepting-cloudflare-terms]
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
    let Some(directory) = arguments.first() else {
        eprintln!("usage: qwcheck <data folder> [--register-accepting-cloudflare-terms]");
        return ExitCode::from(2);
    };
    match run(Path::new(directory), arguments.iter().any(|value| value == "--register-accepting-cloudflare-terms")) {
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
