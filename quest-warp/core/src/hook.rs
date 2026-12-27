// Redirects connect() for the whole process: the game, Unity, curl in other mods and .NET all go through libc. With
// the kill switch on it also refuses whatever cannot go through WARP, which means hooking the calls that send UDP.
//
// On Android connect(), sendto(), sendmsg() and sendmmsg() are a few instructions that jump to a pointer (the table
// netd uses to step in). Swapping those pointers reaches every library, including those loaded later, without
// patching any code.
/// Location of the pointer a stub jumps to, read from three of its instructions: adrp, ldr and br (or blr).
pub fn dispatch_slot(address: u64, code: [u32; 3]) -> Option<u64> {
    let [adrp, ldr, br] = code;
    if adrp & 0x9f00_0000 != 0x9000_0000 || ldr & 0xffc0_0000 != 0xf940_0000 || (br & 0xffff_fc1f != 0xd61f_0000 && br & 0xffff_fc1f != 0xd63f_0000) {
        return None;
    }
    if (ldr >> 5) & 31 != adrp & 31 || (br >> 5) & 31 != ldr & 31 {
        return None;
    }
    let immediate = i64::from((((adrp >> 5) & 0x7ffff) << 2) | ((adrp >> 29) & 3));
    // 21-bit sign extension.
    let immediate = (immediate << 43) >> 43;
    let page = (address & !0xfff).wrapping_add_signed(immediate << 12);
    Some(page + u64::from((ldr >> 10) & 0xfff) * 8)
}

/// The same, looking for the three instructions anywhere in the first ones of a function, never past its return.
pub fn find_dispatch_slot(address: u64, code: &[u32]) -> Option<u64> {
    const RET: u32 = 0xd65f_03c0;
    let end = code.iter().position(|&instruction| instruction == RET).unwrap_or(code.len());
    code[..end]
        .windows(3)
        .enumerate()
        .find_map(|(index, three)| dispatch_slot(address + 4 * index as u64, [three[0], three[1], three[2]]))
}

#[cfg(target_os = "android")]
pub use android::{block_everything, install, sever_direct_connections};

#[cfg(target_os = "android")]
mod android {
    use std::net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr};
    use std::os::raw::{c_int, c_uint, c_void};
    use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering::Relaxed, Ordering::SeqCst};
    use std::sync::{Arc, OnceLock};

    use super::find_dispatch_slot;
    use crate::engine::Engine;
    use crate::relay::{is_bypassed, is_local};

    type Connect = unsafe extern "C" fn(c_int, *const libc::sockaddr, libc::socklen_t) -> c_int;
    type SendTo = unsafe extern "C" fn(
        c_int,
        *const c_void,
        usize,
        c_int,
        *const libc::sockaddr,
        libc::socklen_t,
    ) -> isize;
    type SendMsg = unsafe extern "C" fn(c_int, *const libc::msghdr, c_int) -> isize;
    type SendMmsg = unsafe extern "C" fn(c_int, *mut libc::mmsghdr, c_uint, c_int) -> c_int;

    static CONNECT: AtomicUsize = AtomicUsize::new(0);
    static SENDTO: AtomicUsize = AtomicUsize::new(0);
    static SENDMSG: AtomicUsize = AtomicUsize::new(0);
    static SENDMMSG: AtomicUsize = AtomicUsize::new(0);
    static ENGINE: OnceLock<Arc<Engine>> = OnceLock::new();
    // The kill switch without an engine to ask: it could not start and nothing may leave.
    static NOTHING_LEAVES: AtomicBool = AtomicBool::new(false);
    static INSTALLING: std::sync::Mutex<()> = std::sync::Mutex::new(());

    /// Installs the redirection once; afterwards the engine settings turn it on and off.
    pub fn install(engine: &Arc<Engine>) -> Result<(), String> {
        let _ = ENGINE.set(engine.clone());
        patch_connect()?;
        engine.hooked.store(true, SeqCst);
        match patch_senders() {
            Ok(()) => engine.udp_guarded.store(true, SeqCst),
            Err(error) => crate::log::warning!("UDP cannot be blocked: {error}"),
        }
        Ok(())
    }

    /// For a kill switch that is on while the engine failed to start.
    pub fn block_everything() {
        NOTHING_LEAVES.store(true, SeqCst);
        if let Err(error) = patch_connect().and_then(|()| patch_senders()) {
            crate::log::warning!("The kill switch could not be installed: {error}");
        }
    }

    fn patch_connect() -> Result<(), String> {
        patch(c"connect", &CONNECT, hooked_connect as Connect as usize)
    }

    fn patch_senders() -> Result<(), String> {
        patch(c"sendto", &SENDTO, hooked_sendto as SendTo as usize)?;
        patch(c"sendmsg", &SENDMSG, hooked_sendmsg as SendMsg as usize)?;
        patch(c"sendmmsg", &SENDMMSG, hooked_sendmmsg as SendMmsg as usize)
    }

    fn patch(name: &std::ffi::CStr, original: &AtomicUsize, replacement: usize) -> Result<(), String> {
        let _one_at_a_time = INSTALLING.lock().map_err(|_| "a previous attempt failed halfway")?;
        if original.load(SeqCst) != 0 {
            return Ok(());
        }
        let name_text = name.to_string_lossy();
        unsafe {
            let library = libc::dlopen(c"libc.so".as_ptr(), libc::RTLD_NOW);
            let symbol = libc::dlsym(library, name.as_ptr()) as usize;
            if symbol == 0 {
                return Err(format!("{name_text}() not found"));
            }
            let code = std::ptr::read(symbol as *const [u32; 8]);
            let slot = find_dispatch_slot(symbol as u64, &code)
                .ok_or_else(|| format!("unexpected {name_text}() in this system: {code:08x?}"))? as usize;
            let protection = protection_of(slot).ok_or("cannot read the memory map")?;
            let page_size = libc::sysconf(libc::_SC_PAGESIZE) as usize;
            let page = (slot & !(page_size - 1)) as *mut c_void;
            let writable = protection & libc::PROT_WRITE != 0;
            if !writable && libc::mprotect(page, page_size, protection | libc::PROT_WRITE) != 0 {
                return Err(format!("cannot unprotect the {name_text}() table"));
            }
            let pointer = &*(slot as *const AtomicUsize);
            // Store the original first: another thread can come in as soon as the pointer changes.
            original.store(pointer.load(SeqCst), SeqCst);
            pointer.store(replacement, SeqCst);
            if !writable {
                libc::mprotect(page, page_size, protection);
            }
        }
        Ok(())
    }

    fn protection_of(address: usize) -> Option<c_int> {
        let maps = std::fs::read_to_string("/proc/self/maps").ok()?;
        maps.lines().find_map(|line| {
            let mut fields = line.split_whitespace();
            let (start, end) = fields.next()?.split_once('-')?;
            let (start, end) = (usize::from_str_radix(start, 16).ok()?, usize::from_str_radix(end, 16).ok()?);
            if !(start..end).contains(&address) {
                return None;
            }
            let flags = fields.next()?.as_bytes();
            let mut protection = 0;
            for (flag, value) in [(b'r', libc::PROT_READ), (b'w', libc::PROT_WRITE), (b'x', libc::PROT_EXEC)] {
                if flags.contains(&flag) {
                    protection |= value;
                }
            }
            Some(protection)
        })
    }

    /// Whether only what goes through WARP may leave.
    fn sealed() -> bool {
        NOTHING_LEAVES.load(Relaxed) || ENGINE.get().is_some_and(|engine| engine.route.kill_switch.load(Relaxed))
    }

    enum Verdict {
        Pass,
        Redirect(libc::sockaddr_storage, libc::socklen_t),
        Block,
    }

    unsafe extern "C" fn hooked_connect(socket: c_int, address: *const libc::sockaddr, length: libc::socklen_t) -> c_int {
        let original: Connect = std::mem::transmute::<usize, Connect>(CONNECT.load(SeqCst));
        let errno = *libc::__errno();
        // A panic here would close the game. On any failure the connection leaves as it came, except with the kill
        // switch on.
        let verdict = std::panic::catch_unwind(|| judge_connect(socket, address, length))
            .unwrap_or_else(|_| if sealed() { Verdict::Block } else { Verdict::Pass });
        *libc::__errno() = errno;
        match verdict {
            Verdict::Pass => original(socket, address, length),
            Verdict::Redirect(storage, size) => original(socket, std::ptr::from_ref(&storage).cast(), size),
            Verdict::Block => {
                *libc::__errno() = libc::ENETUNREACH;
                -1
            }
        }
    }

    unsafe fn judge_connect(socket: c_int, address: *const libc::sockaddr, length: libc::socklen_t) -> Verdict {
        if is_bypassed() {
            return Verdict::Pass;
        }
        let sealed = sealed();
        let engine = ENGINE.get().filter(|engine| engine.redirecting());
        if !sealed && engine.is_none() {
            return Verdict::Pass;
        }
        // Anything that is not IPv4 or IPv6, such as the sockets Android uses between processes, is left alone.
        let Some(target) = read_address(address, length) else { return Verdict::Pass };
        if is_local(target.ip()) {
            return Verdict::Pass;
        }
        let Some(kind) = option(socket, libc::SOL_SOCKET, libc::SO_TYPE) else { return Verdict::Pass };
        let redirected = engine
            .filter(|_| kind == libc::SOCK_STREAM && target.port() != 0)
            .and_then(|engine| redirect(engine, socket, address, target));
        match redirected {
            Some((storage, size)) => Verdict::Redirect(storage, size),
            None if sealed => Verdict::Block,
            None => Verdict::Pass,
        }
    }

    /// The address to replace the destination with, or `None` if this connection cannot be carried.
    unsafe fn redirect(
        engine: &Arc<Engine>,
        socket: c_int,
        address: *const libc::sockaddr,
        target: SocketAddr,
    ) -> Option<(libc::sockaddr_storage, libc::socklen_t)> {
        // connect() is repeated on non-blocking sockets to poll them: by then it is already redirected.
        let six = (*address).sa_family as c_int == libc::AF_INET6;
        let mut bound = local_address(socket)?;
        // A socket bound to a specific interface cannot talk to 127.0.0.1.
        if !(bound.ip().is_unspecified() || is_loopback(bound.ip())) {
            return None;
        }
        if bound.port() == 0 {
            let any: IpAddr = if six { Ipv6Addr::UNSPECIFIED.into() } else { Ipv4Addr::UNSPECIFIED.into() };
            let (storage, size) = write_address(SocketAddr::new(any, 0));
            if libc::bind(socket, std::ptr::from_ref(&storage).cast(), size) != 0 {
                return None;
            }
            bound = local_address(socket)?;
        }
        let six_only = six && option(socket, libc::IPPROTO_IPV6, libc::IPV6_V6ONLY)? != 0;
        let (listener, replacement): (bool, SocketAddr) = if six_only {
            (true, SocketAddr::new(Ipv6Addr::LOCALHOST.into(), engine.relay.v6?))
        } else {
            let loopback: IpAddr =
                if six { Ipv4Addr::LOCALHOST.to_ipv6_mapped().into() } else { Ipv4Addr::LOCALHOST.into() };
            (false, SocketAddr::new(loopback, engine.relay.v4))
        };
        let destination = SocketAddr::new(target.ip().to_canonical(), target.port());
        engine.relay.expect(listener, bound.port(), destination);
        Some(write_address(replacement))
    }

    /// Whether a send that names its destination has to be refused. Sends on connected sockets name none: those were
    /// judged when they connected.
    unsafe fn refused(socket: c_int, address: *const libc::sockaddr, length: libc::socklen_t, flags: c_int) -> bool {
        if address.is_null() || !sealed() || is_bypassed() {
            return false;
        }
        let errno = *libc::__errno();
        let refused = read_address(address, length).is_some_and(|target| !is_local(target.ip()))
            // A connected TCP socket ignores the address, except when it uses it to open the connection.
            && (option(socket, libc::SOL_SOCKET, libc::SO_TYPE) != Some(libc::SOCK_STREAM)
                || flags & libc::MSG_FASTOPEN != 0);
        *libc::__errno() = errno;
        refused
    }

    unsafe fn refused_message(socket: c_int, message: *const libc::msghdr, flags: c_int) -> bool {
        !message.is_null()
            && refused(socket, (*message).msg_name.cast_const().cast(), (*message).msg_namelen as libc::socklen_t, flags)
    }

    unsafe extern "C" fn hooked_sendto(
        socket: c_int,
        data: *const c_void,
        size: usize,
        flags: c_int,
        address: *const libc::sockaddr,
        length: libc::socklen_t,
    ) -> isize {
        if refused(socket, address, length, flags) {
            *libc::__errno() = libc::ENETUNREACH;
            return -1;
        }
        let original: SendTo = std::mem::transmute::<usize, SendTo>(SENDTO.load(SeqCst));
        original(socket, data, size, flags, address, length)
    }

    unsafe extern "C" fn hooked_sendmsg(socket: c_int, message: *const libc::msghdr, flags: c_int) -> isize {
        if refused_message(socket, message, flags) {
            *libc::__errno() = libc::ENETUNREACH;
            return -1;
        }
        let original: SendMsg = std::mem::transmute::<usize, SendMsg>(SENDMSG.load(SeqCst));
        original(socket, message, flags)
    }

    unsafe extern "C" fn hooked_sendmmsg(
        socket: c_int,
        messages: *mut libc::mmsghdr,
        count: c_uint,
        flags: c_int,
    ) -> c_int {
        let blocked = !messages.is_null()
            && sealed()
            && (0..count.min(1024) as usize).any(|index| refused_message(socket, &(*messages.add(index)).msg_hdr, flags));
        if blocked {
            *libc::__errno() = libc::ENETUNREACH;
            return -1;
        }
        let original: SendMmsg = std::mem::transmute::<usize, SendMmsg>(SENDMMSG.load(SeqCst));
        original(socket, messages, count, flags)
    }

    /// Cuts the connections already open to the internet: turning the kill switch on must not leave them running.
    /// Redirected ones end at 127.0.0.1 and the tunnel's UDP socket is not connected, so neither is touched.
    pub fn sever_direct_connections() {
        let Ok(entries) = std::fs::read_dir("/proc/self/fd") else { return };
        let descriptors: Vec<c_int> =
            entries.filter_map(|entry| entry.ok()?.file_name().to_str()?.parse().ok()).collect();
        for descriptor in descriptors {
            unsafe {
                let mut storage: libc::sockaddr_storage = std::mem::zeroed();
                let mut size = std::mem::size_of_val(&storage) as libc::socklen_t;
                if libc::getpeername(descriptor, std::ptr::from_mut(&mut storage).cast(), &mut size) != 0 {
                    continue;
                }
                let Some(peer) = read_address(std::ptr::from_ref(&storage).cast(), size) else { continue };
                if is_local(peer.ip()) {
                    continue;
                }
                if option(descriptor, libc::SOL_SOCKET, libc::SO_TYPE) == Some(libc::SOCK_STREAM) {
                    libc::shutdown(descriptor, libc::SHUT_RDWR);
                } else {
                    // A UDP socket goes on sending after shutdown(): it has to lose its destination.
                    let mut none: libc::sockaddr = std::mem::zeroed();
                    none.sa_family = libc::AF_UNSPEC as libc::sa_family_t;
                    libc::connect(descriptor, &none, std::mem::size_of_val(&none) as libc::socklen_t);
                }
            }
        }
    }

    fn is_loopback(address: IpAddr) -> bool {
        address.to_canonical().is_loopback()
    }

    unsafe fn option(socket: c_int, level: c_int, name: c_int) -> Option<c_int> {
        let mut value: c_int = 0;
        let mut size = std::mem::size_of::<c_int>() as libc::socklen_t;
        (libc::getsockopt(socket, level, name, std::ptr::from_mut(&mut value).cast(), &mut size) == 0).then_some(value)
    }

    unsafe fn local_address(socket: c_int) -> Option<SocketAddr> {
        let mut storage: libc::sockaddr_storage = std::mem::zeroed();
        let mut size = std::mem::size_of_val(&storage) as libc::socklen_t;
        if libc::getsockname(socket, std::ptr::from_mut(&mut storage).cast(), &mut size) != 0 {
            return None;
        }
        read_address(std::ptr::from_ref(&storage).cast(), size)
    }

    unsafe fn read_address(address: *const libc::sockaddr, length: libc::socklen_t) -> Option<SocketAddr> {
        if address.is_null() || (length as usize) < std::mem::size_of::<libc::sa_family_t>() {
            return None;
        }
        match (*address).sa_family as c_int {
            libc::AF_INET if length as usize >= std::mem::size_of::<libc::sockaddr_in>() => {
                let value = std::ptr::read_unaligned(address.cast::<libc::sockaddr_in>());
                let ip = Ipv4Addr::from(value.sin_addr.s_addr.to_ne_bytes());
                Some(SocketAddr::new(ip.into(), u16::from_be(value.sin_port)))
            }
            libc::AF_INET6 if length as usize >= std::mem::size_of::<libc::sockaddr_in6>() => {
                let value = std::ptr::read_unaligned(address.cast::<libc::sockaddr_in6>());
                let ip = Ipv6Addr::from(value.sin6_addr.s6_addr);
                Some(SocketAddr::new(ip.into(), u16::from_be(value.sin6_port)))
            }
            _ => None,
        }
    }

    unsafe fn write_address(address: SocketAddr) -> (libc::sockaddr_storage, libc::socklen_t) {
        let mut storage: libc::sockaddr_storage = std::mem::zeroed();
        let size = match address {
            SocketAddr::V4(v4) => {
                let value = &mut *std::ptr::from_mut(&mut storage).cast::<libc::sockaddr_in>();
                value.sin_family = libc::AF_INET as libc::sa_family_t;
                value.sin_port = v4.port().to_be();
                value.sin_addr.s_addr = u32::from_ne_bytes(v4.ip().octets());
                std::mem::size_of::<libc::sockaddr_in>()
            }
            SocketAddr::V6(v6) => {
                let value = &mut *std::ptr::from_mut(&mut storage).cast::<libc::sockaddr_in6>();
                value.sin6_family = libc::AF_INET6 as libc::sa_family_t;
                value.sin6_port = v6.port().to_be();
                value.sin6_addr.s6_addr = v6.ip().octets();
                std::mem::size_of::<libc::sockaddr_in6>()
            }
        };
        (storage, size as libc::socklen_t)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn decodes_the_connect_stub_of_a_quest_2() {
        // cfa60: adrp x8, 0x153000 / ldr x3, [x8, #0xca8] / br x3
        assert_eq!(dispatch_slot(0xcfa60, [0x9000_0428, 0xf946_5503, 0xd61f_0060]), Some(0x15_3ca8));
        // A backwards offset.
        assert_eq!(dispatch_slot(0x2000, [0xf0ff_ffe8, 0xf940_0103, 0xd61f_0060]), Some(0x1000));
    }

    #[test]
    fn finds_the_longer_stub_of_sendto() {
        // cfa90: stp / mov / adrp x8, 0x153000 / ldr x8, [x8, #0xcc0] / blr x8 / sxtw / ldp / ret
        let code = [0xa9bf_7bfd, 0x9100_03fd, 0x9000_0428, 0xf946_6108, 0xd63f_0100, 0x9340_7c00, 0xa8c1_7bfd,
                    0xd65f_03c0];
        assert_eq!(find_dispatch_slot(0xcfa90, &code), Some(0x15_3cc0));
        // A function that returns first must not borrow the stub of the next one.
        assert_eq!(find_dispatch_slot(0, &[0xd65f_03c0, 0x9000_0428, 0xf946_5503, 0xd61f_0060]), None);
    }

    #[test]
    fn refuses_anything_else() {
        assert_eq!(dispatch_slot(0, [0xd503_201f, 0xf946_5503, 0xd61f_0060]), None);
        assert_eq!(dispatch_slot(0, [0x9000_0428, 0xf946_5523, 0xd61f_0060]), None);
        assert_eq!(dispatch_slot(0, [0x9000_0428, 0xf946_5503, 0xd61f_0080]), None);
    }
}
