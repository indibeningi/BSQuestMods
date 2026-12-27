// All TCP traffic of the process through Cloudflare WARP, from inside the process itself: a MASQUE client plus a
// redirection of connect(). ring is the crypto backend that builds for Android without extra tools; WARP does not
// use a post-quantum key exchange.
#![allow(deprecated)]

pub mod account;
pub mod engine;
pub mod ffi;
pub mod h3;
pub mod hook;
mod http;
mod log;
pub mod relay;
pub mod tunnel;
