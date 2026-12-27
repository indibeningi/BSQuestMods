// Puts the pieces together: data folder, settings, device, relay and tunnel. There is one engine per process.
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::{Arc, Mutex};

use serde::{Deserialize, Serialize};
use tokio::net::lookup_host;
use tokio::runtime::Runtime;

use crate::account::{self, Account};
use crate::http;
use crate::log::{info, warning};
use crate::relay::{self, Relay, Route, Stats};
use crate::tunnel::Tunnel;

/// Last event worth showing. The UI relies on the numbers (QwMessage in warp_core.h).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Message {
    None = 0,
    Registering = 1,
    Registered = 2,
    RegisterFailed = 3,
    Testing = 4,
    TestPassed = 5,
    TestFailed = 6,
    BadAccount = 7,
    HookFailed = 8,
}

#[derive(Serialize, Deserialize)]
#[serde(default)]
struct Settings {
    enabled: bool,
    fallback: bool,
}

impl Default for Settings {
    fn default() -> Self {
        Settings { enabled: true, fallback: true }
    }
}

/// The kill switch is a file of its own: it survives a damaged config.json, and deleting it turns it off.
pub const KILL_SWITCH_FILE: &str = "kill-switch";

pub struct Engine {
    runtime: Runtime,
    directory: PathBuf,
    pub relay: Relay,
    pub route: Arc<Route>,
    pub enabled: AtomicBool,
    pub hooked: AtomicBool,
    /// Whether UDP can be refused too, which the kill switch needs.
    pub udp_guarded: AtomicBool,
    pub busy: AtomicBool,
    message: Mutex<(Message, String)>,
}

impl Engine {
    pub fn start(directory: &Path) -> io::Result<Arc<Engine>> {
        let runtime = tokio::runtime::Builder::new_multi_thread()
            .worker_threads(2)
            .thread_name("quest-warp")
            // What the mod itself connects must not be redirected again.
            .on_thread_start(relay::bypass_this_thread)
            .enable_all()
            .build()?;
        let settings: Settings = fs::read_to_string(directory.join("config.json"))
            .ok()
            .and_then(|text| serde_json::from_str(&text).ok())
            .unwrap_or_default();
        let route = Arc::new(Route::default());
        route.fallback.store(settings.fallback, Relaxed);
        route.kill_switch.store(directory.join(KILL_SWITCH_FILE).exists(), Relaxed);
        let relay = runtime.block_on(Relay::start(route.clone()))?;
        let engine = Arc::new(Engine {
            runtime,
            directory: directory.to_owned(),
            relay,
            route,
            enabled: AtomicBool::new(settings.enabled),
            hooked: AtomicBool::new(false),
            udp_guarded: AtomicBool::new(false),
            busy: AtomicBool::new(false),
            message: Mutex::new((Message::None, String::new())),
        });
        engine.load_account();
        Ok(engine)
    }

    pub fn has_account(&self) -> bool {
        self.route.tunnel().is_some()
    }

    /// Whether new connections are to be redirected.
    pub fn redirecting(&self) -> bool {
        // With the kill switch on and no device, connections are still taken, to be refused.
        self.route.kill_switch.load(Relaxed) || (self.enabled.load(Relaxed) && self.has_account())
    }

    /// While on, the game reaches the internet through WARP or not at all. Only the user turns it off.
    pub fn set_kill_switch(&self, value: bool) {
        self.route.kill_switch.store(value, Relaxed);
        let file = self.directory.join(KILL_SWITCH_FILE);
        let saved = if value {
            write_atomically(&file, "Delete this file to turn the Quest WARP kill switch off.\n")
        } else {
            match fs::remove_file(&file) {
                Err(error) if error.kind() != io::ErrorKind::NotFound => Err(error),
                _ => Ok(()),
            }
        };
        if let Err(error) = saved {
            warning!("Cannot save the kill switch: {error}");
        }
        #[cfg(target_os = "android")]
        if value {
            crate::hook::sever_direct_connections();
        }
        info!("Kill switch {}", if value { "on" } else { "off" });
    }

    pub fn message(&self) -> (Message, String) {
        self.message.lock().map(|message| message.clone()).unwrap_or((Message::None, String::new()))
    }

    pub fn set_message(&self, kind: Message, detail: impl Into<String>) {
        if let Ok(mut message) = self.message.lock() {
            *message = (kind, detail.into());
        }
    }

    pub fn set_enabled(&self, value: bool) {
        self.enabled.store(value, Relaxed);
        self.save_settings();
        info!("Routing {}", if value { "on" } else { "off" });
    }

    pub fn set_fallback(&self, value: bool) {
        self.route.fallback.store(value, Relaxed);
        self.save_settings();
    }

    fn save_settings(&self) {
        let settings = Settings { enabled: self.enabled.load(Relaxed), fallback: self.route.fallback.load(Relaxed) };
        let text = serde_json::to_string_pretty(&settings).unwrap_or_default();
        if let Err(error) = write_atomically(&self.directory.join("config.json"), &text) {
            warning!("Cannot save the settings: {error}");
        }
    }

    /// Reads device.json if present. One copied from elsewhere works.
    fn load_account(&self) {
        let Ok(text) = fs::read_to_string(self.directory.join("device.json")) else { return };
        match Account::from_json(&text).and_then(|account| Tunnel::new(&account)) {
            Ok(tunnel) => self.use_tunnel(tunnel),
            Err(error) => {
                warning!("device.json: {error}");
                self.set_message(Message::BadAccount, error);
            }
        }
    }

    fn use_tunnel(&self, tunnel: Tunnel) {
        if let Ok(mut current) = self.route.tunnel.write() {
            *current = Some(Arc::new(tunnel));
        }
    }

    /// Registers this device. Only if the user has accepted Cloudflare's terms.
    pub fn register(self: &Arc<Self>) {
        if self.has_account() || self.busy.swap(true, Relaxed) {
            return;
        }
        self.set_message(Message::Registering, "");
        let engine = self.clone();
        self.runtime.spawn(async move {
            match engine.create_account().await {
                Ok(()) => {
                    engine.busy.store(false, Relaxed);
                    engine.set_message(Message::Registered, "");
                }
                Err(error) => {
                    warning!("Registration failed: {error}");
                    engine.set_message(Message::RegisterFailed, error);
                    engine.busy.store(false, Relaxed);
                }
            }
        });
    }

    async fn create_account(&self) -> Result<(), String> {
        let account = account::register().await?;
        write_atomically(&self.directory.join("device.json"), &account.to_json())
            .map_err(|error| format!("Cannot save the device: {error}"))?;
        self.use_tunnel(Tunnel::new(&account)?);
        info!("Device registered");
        Ok(())
    }

    /// Checks the whole path by asking Cloudflare how it sees the connection.
    pub fn test(self: &Arc<Self>) {
        if !self.has_account() {
            self.load_account();
        }
        let Some(tunnel) = self.route.tunnel() else { return };
        if self.busy.swap(true, Relaxed) {
            return;
        }
        self.set_message(Message::Testing, "");
        let engine = self.clone();
        self.runtime.spawn(async move {
            tunnel.retry_now().await;
            match trace(&tunnel).await {
                Ok(summary) => {
                    info!("Test passed: {summary}");
                    engine.set_message(Message::TestPassed, summary);
                }
                Err(error) => {
                    warning!("Test failed: {error}");
                    engine.set_message(Message::TestFailed, error);
                }
            }
            engine.busy.store(false, Relaxed);
        });
    }

    /// For the diagnostic tool, which can wait.
    pub fn block_on<F: std::future::Future>(&self, future: F) -> F::Output {
        self.runtime.block_on(future)
    }
}

/// `warp=on colo=… ip=…` as seen from the other end of the tunnel.
pub async fn trace(tunnel: &Arc<Tunnel>) -> Result<String, String> {
    const HOST: &str = "www.cloudflare.com";
    let addresses: Vec<_> = lookup_host((HOST, 443)).await.map_err(|error| error.to_string())?.collect();
    let address = addresses
        .iter()
        .find(|address| address.is_ipv4())
        .or(addresses.first())
        .ok_or("the name did not resolve")?;
    let (send, recv) = tunnel.connect(*address, false).await.map_err(|error| error.to_string())?;
    let (ours, mut theirs) = tokio::io::duplex(64 * 1024);
    let pumping = tokio::spawn(async move { relay::pump(&mut theirs, send, recv, &Stats::default()).await });
    let response = http::request(ours, HOST, "GET", "/cdn-cgi/trace", &[("User-Agent", "warp-client/1.0")], &[]).await;
    pumping.abort();
    let response = response?;
    let text = String::from_utf8_lossy(&response.body);
    let field = |name: &str| text.lines().find_map(|line| line.strip_prefix(name)?.strip_prefix('=')).unwrap_or("?");
    let summary = format!("warp={} colo={} ip={}", field("warp"), field("colo"), field("ip"));
    if response.status == 200 && matches!(field("warp"), "on" | "plus") {
        Ok(summary)
    } else {
        Err(format!("unexpected answer {} {summary}", response.status))
    }
}

fn write_atomically(path: &Path, text: &str) -> io::Result<()> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)?;
    }
    let temporary = path.with_extension("tmp");
    fs::write(&temporary, text)?;
    fs::rename(&temporary, path)
}
