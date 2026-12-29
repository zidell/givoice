//! The GTK thread owns the session until stop, then transfers it to the job.
use super::Live;
use std::ffi::{c_char, c_void, CStr, CString};

unsafe fn value<'a>(s: *const c_char) -> &'a str {
    if s.is_null() {
        return "";
    }
    CStr::from_ptr(s).to_str().unwrap_or("")
}
fn export(text: Option<String>) -> *mut c_char {
    text.and_then(|s| CString::new(s).ok())
        .map_or(std::ptr::null_mut(), CString::into_raw)
}
#[no_mangle]
unsafe extern "C" fn gv_live_continuation(
    written: *const c_char,
    next: *const c_char,
) -> *mut c_char {
    export(super::continuation(value(written), value(next)).map(str::to_owned))
}
#[no_mangle]
unsafe extern "C" fn gv_live_new(
    model: *const c_char,
    key: *const c_char,
    language: *const c_char,
) -> *mut Live {
    Box::into_raw(Box::new(Live::start(
        value(model),
        value(key),
        value(language),
    )))
}
#[no_mangle]
unsafe extern "C" fn gv_live_push(session: &Live, bytes: *const u8, size: usize) {
    session
        .input()
        .push(std::slice::from_raw_parts(bytes, size))
}
#[no_mangle]
extern "C" fn gv_live_partial(session: &Live) -> *mut c_char {
    export(session.partial())
}
#[no_mangle]
extern "C" fn gv_live_failed(session: &Live) -> i32 {
    session.failed() as i32
}
#[no_mangle]
extern "C" fn gv_live_finish(
    session: &Live,
    cancelled: extern "C" fn(*mut c_void) -> i32,
    data: *mut c_void,
) -> *mut c_char {
    export(session.finish(|| cancelled(data) != 0).ok())
}
#[no_mangle]
unsafe extern "C" fn gv_live_release(text: *mut c_char) {
    if !text.is_null() {
        drop(CString::from_raw(text))
    }
}
#[no_mangle]
unsafe extern "C" fn gv_live_free(session: *mut Live) {
    if !session.is_null() {
        drop(Box::from_raw(session))
    }
}
