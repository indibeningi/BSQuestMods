// To the Android log on the headset, to stderr on a PC.
#[cfg(target_os = "android")]
pub fn write(warning: bool, text: &str) {
    #[link(name = "log")]
    extern "C" {
        fn __android_log_write(priority: i32, tag: *const libc::c_char, text: *const libc::c_char) -> i32;
    }
    if let Ok(text) = std::ffi::CString::new(text) {
        // 4 = INFO, 5 = WARN.
        unsafe { __android_log_write(if warning { 5 } else { 4 }, c"QuestWARP".as_ptr(), text.as_ptr()) };
    }
}

#[cfg(not(target_os = "android"))]
pub fn write(warning: bool, text: &str) {
    eprintln!("{}QuestWARP: {text}", if warning { "[!] " } else { "" });
}

macro_rules! info {
    ($($argument:tt)*) => { $crate::log::write(false, &format!($($argument)*)) };
}
macro_rules! warning {
    ($($argument:tt)*) => { $crate::log::write(true, &format!($($argument)*)) };
}
pub(crate) use {info, warning};
