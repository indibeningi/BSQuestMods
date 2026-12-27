// Redirects connect() for the whole process: the game, Unity, curl in other mods and .NET all go through libc.
//
// On Android connect() is three instructions that jump to a pointer (the table netd uses to step in). Swapping that
// pointer reaches every library, including those loaded later, without patching any code.
/// Location of the pointer `connect` jumps to, read from its three instructions: adrp, ldr and br.
pub fn dispatch_slot(address: u64, code: [u32; 3]) -> Option<u64> {
    let [adrp, ldr, br] = code;
    if adrp & 0x9f00_0000 != 0x9000_0000 || ldr & 0xffc0_0000 != 0xf940_0000 || br & 0xffff_fc1f != 0xd61f_0000 {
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

#[cfg(target_os = "android")]
pub use android::install;

#[cfg(target_os = "android")]
mod android {
    use std::net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr};
    use std::os::raw::c_int;
    use std::sync::{Arc, OnceLock};

    use std::sync::atomic::{AtomicUsize, Ordering::SeqCst};

    use super::dispatch_slot;
    use crate::engine::Engine;
    use crate::relay::{is_bypassed, is_local};

    type Connect = unsafe extern "C" fn(c_int, *const libc::sockaddr, libc::socklen_t) -> c_int;

    static ORIGINAL: AtomicUsize = AtomicUsize::new(0);
    static ENGINE: OnceLock<Arc<Engine>> = OnceLock::new();

    /// Installs the redirection once; afterwards the engine settings turn it on and off.
    pub fn install(engine: &Arc<Engine>) -> Result<(), String> {
        if ENGINE.set(engine.clone()).is_err() {
            return Ok(());
        }
        unsafe {
            let library = libc::dlopen(c"libc.so".as_ptr(), libc::RTLD_NOW);
            let symbol = libc::dlsym(library, c"connect".as_ptr()) as usize;
            if symbol == 0 {
                return Err("connect() not found".into());
            }
            let code = std::ptr::read(symbol as *const [u32; 3]);
            let slot = dispatch_slot(symbol as u64, code)
                .ok_or_else(|| format!("unexpected connect() in this system: {code:08x?}"))? as usize;
            let protection = protection_of(slot).ok_or("cannot read the memory map")?;
            let page_size = libc::sysconf(libc::_SC_PAGESIZE) as usize;
            let page = (slot & !(page_size - 1)) as *mut libc::c_void;
            let writable = protection & libc::PROT_WRITE != 0;
            if !writable && libc::mprotect(page, page_size, protection | libc::PROT_WRITE) != 0 {
                return Err("cannot unprotect the connect() table".into());
            }
            let pointer = &*(slot as *const AtomicUsize);
            // Store the original first: another thread can come in as soon as the pointer changes.
            ORIGINAL.store(pointer.load(SeqCst), SeqCst);
            pointer.store(hooked as Connect as usize, SeqCst);
            if !writable {
                libc::mprotect(page, page_size, protection);
            }
        }
        engine.hooked.store(true, SeqCst);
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

    unsafe extern "C" fn hooked(socket: c_int, address: *const libc::sockaddr, length: libc::socklen_t) -> c_int {
        let original: Connect = std::mem::transmute::<usize, Connect>(ORIGINAL.load(SeqCst));
        let errno = *libc::__errno();
        // A panic here would close the game: on any failure the connection leaves as it came.
        let replacement = std::panic::catch_unwind(|| redirect(socket, address, length)).unwrap_or(None);
        *libc::__errno() = errno;
        match replacement {
            Some((storage, size)) => original(socket, std::ptr::from_ref(&storage).cast(), size),
            None => original(socket, address, length),
        }
    }

    /// The address to replace the destination with, or `None` to leave it as it is.
    unsafe fn redirect(
        socket: c_int,
        address: *const libc::sockaddr,
        length: libc::socklen_t,
    ) -> Option<(libc::sockaddr_storage, libc::socklen_t)> {
        let engine = ENGINE.get()?;
        if is_bypassed() || !engine.redirecting() {
            return None;
        }
        let target = read_address(address, length)?;
        if target.port() == 0 || is_local(target.ip()) || option(socket, libc::SOL_SOCKET, libc::SO_TYPE)? != libc::SOCK_STREAM {
            return None;
        }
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
    fn refuses_anything_else() {
        assert_eq!(dispatch_slot(0, [0xd503_201f, 0xf946_5503, 0xd61f_0060]), None);
        assert_eq!(dispatch_slot(0, [0x9000_0428, 0xf946_5523, 0xd61f_0060]), None);
        assert_eq!(dispatch_slot(0, [0x9000_0428, 0xf946_5503, 0xd61f_0080]), None);
    }
}
