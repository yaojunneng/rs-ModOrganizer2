//! C ABI used to load the Rust core from native code (MO2 C++ integration / harness).
use crate::manifest::parse_manifest;
use crate::scan::{run_scan, run_scan_binary};
use std::ffi::{CStr, CString};
use std::os::raw::c_char;
use std::panic::{catch_unwind, AssertUnwindSafe};

static VERSION: &[u8] = b"mo2core 0.2.0 (MO2 2.5.2 directory-refresh port)\0";

#[no_mangle]
pub extern "C" fn mo2core_version() -> *const c_char {
    VERSION.as_ptr() as *const c_char
}

/// Sets worker thread priority (-2..2, Windows SetThreadPriority values).
/// MO2 calls this before each scan: below-normal while the UI is still
/// starting, above-normal for user-triggered refreshes.
#[no_mangle]
pub extern "C" fn mo2core_set_worker_priority(priority: i32) {
    crate::scan::set_worker_priority(priority);
}

fn scan_text_to_report(manifest_text: &str, threads: u32) -> Result<String, String> {
    let origins = parse_manifest(manifest_text)?;
    let t = threads.max(1) as usize;
    let report = run_scan(&origins, t)?;
    let tm = report.timing;
    Ok(format!(
        "{}T\tmode=rust\titeration=0\tthreads={}\tadd_ms={:.3}\tsort_ms={:.3}\tclean_ms={:.3}\ttotal_ms={:.3}\n",
        report.body, t, tm.add_ms, tm.sort_ms, tm.clean_ms, tm.total_ms
    ))
}

fn to_c_string(result: Result<String, String>) -> *mut c_char {
    match result {
        Ok(s) => CString::new(s)
            .map(CString::into_raw)
            .unwrap_or(std::ptr::null_mut()),
        Err(_) => std::ptr::null_mut(),
    }
}

/// Reads a UTF-8 manifest file, runs one scan pass (walk + merge + sort +
/// clean + loose conflicts) and returns the report body (F/M/S/T lines) as a
/// heap-allocated NUL-terminated UTF-8 string. Free it with
/// `mo2core_free_string`. Returns null on error.
///
/// # Safety
/// `manifest_path_utf8` must be null or a NUL-terminated UTF-8 C string that
/// stays valid for the duration of this call. The returned pointer must be
/// released with `mo2core_free_string` (or ignored when null).
#[no_mangle]
pub unsafe extern "C" fn mo2core_scan_manifest_file(
    manifest_path_utf8: *const c_char,
    threads: u32,
) -> *mut c_char {
    let result = catch_unwind(AssertUnwindSafe(|| -> Result<String, String> {
        if manifest_path_utf8.is_null() {
            return Err("null manifest path".into());
        }
        let path = unsafe { CStr::from_ptr(manifest_path_utf8) }
            .to_str()
            .map_err(|_| "manifest path is not UTF-8".to_string())?;
        let text = std::fs::read_to_string(path).map_err(|e| format!("read {}: {}", path, e))?;
        scan_text_to_report(&text, threads)
    }));
    to_c_string(result.unwrap_or_else(|_| Err("panic".into())))
}

/// Same as `mo2core_scan_manifest_file`, but the manifest (`<priority>\t<name>\t<dir>`
/// lines, UTF-8) is passed directly in memory. Used by the in-MO2 integration so
/// no temporary manifest file is needed.
///
/// # Safety
/// `manifest_utf8` must be null or a NUL-terminated UTF-8 C string that stays
/// valid for the duration of this call. The returned pointer must be released
/// with `mo2core_free_string` (or ignored when null).
#[no_mangle]
pub unsafe extern "C" fn mo2core_scan_manifest_text(
    manifest_utf8: *const c_char,
    threads: u32,
) -> *mut c_char {
    let result = catch_unwind(AssertUnwindSafe(|| -> Result<String, String> {
        if manifest_utf8.is_null() {
            return Err("null manifest".into());
        }
        let text = unsafe { CStr::from_ptr(manifest_utf8) }
            .to_str()
            .map_err(|_| "manifest is not UTF-8".to_string())?;
        scan_text_to_report(text, threads)
    }));
    to_c_string(result.unwrap_or_else(|_| Err("panic".into())))
}

/// Binary variant used by the in-MO2 integration: parses the manifest and
/// returns the loose-file tree (display paths + origin indices, see
/// `scan::run_scan_binary` for the layout) without building the text report or
/// conflict rows. The buffer is allocated with Box<[u8]>; release it with
/// `mo2core_free_buffer`. Returns null on error (out_len is then 0).
///
/// # Safety
/// `manifest_utf8` must be null or a NUL-terminated UTF-8 C string; `out_len`
/// must be null or point to a writable `usize`.
#[no_mangle]
pub unsafe extern "C" fn mo2core_scan_manifest_binary(
    manifest_utf8: *const c_char,
    threads: u32,
    out_len: *mut usize,
) -> *mut u8 {
    if !out_len.is_null() {
        unsafe { *out_len = 0 };
    }
    let result = catch_unwind(AssertUnwindSafe(|| -> Result<(Vec<u8>, usize), String> {
        if manifest_utf8.is_null() {
            return Err("null manifest".into());
        }
        let text = unsafe { CStr::from_ptr(manifest_utf8) }
            .to_str()
            .map_err(|_| "manifest is not UTF-8".to_string())?;
        let origins = parse_manifest(text)?;
        let (bytes, _timing, count) = run_scan_binary(&origins, threads.max(1) as usize)?;
        Ok((bytes, count))
    }));
    match result {
        Ok(Ok((bytes, _count))) => {
            let boxed: Box<[u8]> = bytes.into_boxed_slice();
            let len = boxed.len();
            if !out_len.is_null() {
                unsafe { *out_len = len };
            }
            Box::into_raw(boxed) as *mut u8
        }
        _ => std::ptr::null_mut(),
    }
}

/// Parses raw meta.ini bytes into length-prefixed binary entries
/// (`[u32 LE key_len][key][u32 LE value_len][value]`).
/// Mirrors the byte-level extraction layer of `parseMetaIniFast` in C++;
/// Qt-typed interpretation stays in C++. Release with `mo2core_free_buffer`.
/// Returns null on error (out_len is then 0).
///
/// # Safety
/// `raw` must point to `raw_len` readable bytes (or be null when `raw_len == 0`);
/// `out_len` must be null or point to a writable `usize`.
#[no_mangle]
pub unsafe extern "C" fn mo2core_meta_parse_kv(
    raw: *const u8,
    raw_len: usize,
    out_len: *mut usize,
) -> *mut u8 {
    if !out_len.is_null() {
        unsafe { *out_len = 0 };
    }
    let result = catch_unwind(AssertUnwindSafe(|| -> Result<Vec<u8>, ()> {
        let bytes = if raw.is_null() {
            if raw_len != 0 { return Err(()); }
            &[][..]
        } else {
            unsafe { std::slice::from_raw_parts(raw, raw_len) }
        };
        crate::meta::parse_meta_ini_kv_binary(bytes)
    }));
    match result {
        Ok(Ok(bytes)) => {
            let boxed: Box<[u8]> = bytes.into_boxed_slice();
            let len = boxed.len();
            if !out_len.is_null() {
                unsafe { *out_len = len };
            }
            Box::into_raw(boxed) as *mut u8
        }
        _ => std::ptr::null_mut(),
    }
}

/// Splits a Windows command line into (exe, args) using the same rules as
/// `env.cpp::splitExeAndArguments`. Input is `len` UTF-16 code units; output is
/// `[u32 LE exe_len][exe utf8][u32 LE args_len][args utf8]`.
/// Returns null on a missing terminating quote. Release with `mo2core_free_buffer`.
///
/// # Safety
/// `cmd_utf16` must point to `len` readable u16 values (or be null when `len == 0`);
/// `out_len` must be null or point to a writable `usize`.
#[no_mangle]
pub unsafe extern "C" fn mo2core_env_split_cmdline(
    cmd_utf16: *const u16,
    len: usize,
    out_len: *mut usize,
) -> *mut u8 {
    if !out_len.is_null() {
        unsafe { *out_len = 0 };
    }
    let result = catch_unwind(AssertUnwindSafe(|| -> Option<Vec<u8>> {
        let units = if cmd_utf16.is_null() {
            if len != 0 { return None; }
            &[][..]
        } else {
            unsafe { std::slice::from_raw_parts(cmd_utf16, len) }
        };
        crate::env::split_exe_and_arguments_binary(units)
    }));
    match result {
        Ok(Some(bytes)) => {
            let boxed: Box<[u8]> = bytes.into_boxed_slice();
            let n = boxed.len();
            if !out_len.is_null() {
                unsafe { *out_len = n };
            }
            Box::into_raw(boxed) as *mut u8
        }
        _ => std::ptr::null_mut(),
    }
}

/// Frees a buffer returned by `mo2core_scan_manifest_binary`,
/// `mo2core_meta_parse_kv` or `mo2core_env_split_cmdline`.
///
/// # Safety
/// `p` and `len` must be exactly what the export returned and not freed before.
#[no_mangle]
pub unsafe extern "C" fn mo2core_free_buffer(p: *mut u8, len: usize) {
    if !p.is_null() {
        unsafe {
            let slice = std::ptr::slice_from_raw_parts_mut(p, len);
            let _ = Box::from_raw(slice);
        }
    }
}

/// Frees a string returned by `mo2core_scan_manifest_file` or
/// `mo2core_scan_manifest_text`.
///
/// # Safety
/// `p` must be null or a pointer previously returned by one of the scan
/// functions that has not been freed yet.
#[no_mangle]
pub unsafe extern "C" fn mo2core_free_string(p: *mut c_char) {
    if !p.is_null() {
        unsafe {
            let _ = CString::from_raw(p);
        }
    }
}
