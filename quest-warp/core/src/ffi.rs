// The C interface used by the C++ side of the mod (include/warp_core.h).
use std::ffi::CStr;
use std::os::raw::{c_char, c_int};
use std::path::Path;
use std::sync::atomic::Ordering::Relaxed;
use std::sync::{Arc, OnceLock};

#[cfg(target_os = "android")]
use crate::engine::Message;
use crate::engine::Engine;
use crate::log::{info, warning};

static ENGINE: OnceLock<Arc<Engine>> = OnceLock::new();

#[repr(C)]
pub struct QwStatus {
    enabled: u8,
    fallback: u8,
    has_account: u8,
    hooked: u8,
    busy: u8,
    kill_switch: u8,
    udp_guarded: u8,
    message: i32,
    through_warp: u64,
    direct: u64,
    failed: u64,
    active: u64,
    sent: u64,
    received: u64,
    server: [u8; 64],
    detail: [u8; 192],
    failure: [u8; 128],
}

/// Starts the engine with the mod's data folder and installs the redirection. Returns 0 on success.
///
/// # Safety
/// `directory` is a valid C string.
#[no_mangle]
pub unsafe extern "C" fn qw_start(directory: *const c_char) -> c_int {
    let result = std::panic::catch_unwind(|| {
        if ENGINE.get().is_some() {
            return 0;
        }
        let Ok(directory) = (unsafe { CStr::from_ptr(directory) }).to_str() else { return 1 };
        let engine = match Engine::start(Path::new(directory)) {
            Ok(engine) => engine,
            Err(error) => {
                warning!("Cannot start: {error}");
                #[cfg(target_os = "android")]
                if Path::new(directory).join(crate::engine::KILL_SWITCH_FILE).exists() {
                    crate::hook::block_everything();
                }
                return 1;
            }
        };
        let _ = ENGINE.set(engine.clone());
        #[cfg(target_os = "android")]
        if let Err(error) = crate::hook::install(&engine) {
            warning!("Cannot redirect connections: {error}");
            engine.set_message(Message::HookFailed, error);
            return 2;
        }
        info!(
            "Started; device {}, routing {}",
            if engine.has_account() { "loaded" } else { "not registered" },
            if engine.redirecting() { "on" } else { "off" }
        );
        0
    });
    result.unwrap_or(1)
}

fn with_engine(action: impl FnOnce(&Arc<Engine>) + std::panic::UnwindSafe) {
    let _ = std::panic::catch_unwind(|| {
        if let Some(engine) = ENGINE.get() {
            action(engine);
        }
    });
}

#[no_mangle]
pub extern "C" fn qw_set_enabled(value: c_int) {
    with_engine(move |engine| engine.set_enabled(value != 0));
}

#[no_mangle]
pub extern "C" fn qw_set_kill_switch(value: c_int) {
    with_engine(move |engine| engine.set_kill_switch(value != 0));
}

#[no_mangle]
pub extern "C" fn qw_set_fallback(value: c_int) {
    with_engine(move |engine| engine.set_fallback(value != 0));
}

/// Registers the device in the background. Calling it accepts Cloudflare's terms on behalf of the user.
#[no_mangle]
pub extern "C" fn qw_register() {
    with_engine(|engine| engine.register());
}

#[no_mangle]
pub extern "C" fn qw_test() {
    with_engine(|engine| engine.test());
}

/// # Safety
/// `status` points to a writable `QwStatus`.
#[no_mangle]
pub unsafe extern "C" fn qw_status(status: *mut QwStatus) {
    if status.is_null() {
        return;
    }
    unsafe { status.write_bytes(0, 1) };
    with_engine(move |engine| {
        let status = unsafe { &mut *status };
        let stats = &engine.route.stats;
        let (message, detail) = engine.message();
        status.enabled = engine.enabled.load(Relaxed).into();
        status.fallback = engine.route.fallback.load(Relaxed).into();
        status.has_account = engine.has_account().into();
        status.hooked = engine.hooked.load(Relaxed).into();
        status.busy = engine.busy.load(Relaxed).into();
        status.kill_switch = engine.route.kill_switch.load(Relaxed).into();
        status.udp_guarded = engine.udp_guarded.load(Relaxed).into();
        status.message = message as i32;
        status.through_warp = stats.through_warp.load(Relaxed);
        status.direct = stats.direct.load(Relaxed);
        status.failed = stats.failed.load(Relaxed);
        status.active = stats.active.load(Relaxed);
        status.sent = stats.sent.load(Relaxed);
        status.received = stats.received.load(Relaxed);
        if let Some(server) = engine.route.tunnel().and_then(|tunnel| tunnel.server()) {
            copy_text(&mut status.server, &server.to_string());
        }
        copy_text(&mut status.detail, &detail);
        if let Some(failure) = engine.route.tunnel().and_then(|tunnel| tunnel.failure()) {
            copy_text(&mut status.failure, &failure);
        }
    });
}

// Cuts at a character boundary and always keeps the final zero.
fn copy_text(target: &mut [u8], text: &str) {
    let mut length = text.len().min(target.len() - 1);
    while !text.is_char_boundary(length) {
        length -= 1;
    }
    target[..length].copy_from_slice(&text.as_bytes()[..length]);
    target[length] = 0;
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn text_is_cut_between_characters() {
        let mut buffer = [1u8; 4];
        copy_text(&mut buffer, "abñ");
        assert_eq!(&buffer[..3], b"ab\0");
    }
}
