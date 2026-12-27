use crate::manifest::Origin;

use std::borrow::Borrow;
use std::cmp::Ordering;
use std::collections::{HashMap, HashSet};
use std::hash::{BuildHasher, Hash, Hasher};
use std::path::Path;
use std::sync::atomic::{AtomicI32, AtomicUsize, Ordering as AtomicOrdering};
use std::sync::Mutex;
use std::time::Instant;

/// One entry found while walking a single origin: a directory (emitted so
/// the first origin touching it fixes the display casing, like MO2's
/// DirectoryEntry created in onDirectoryStart even for empty directories) or a
/// loose file.
const INLINE_DISP: usize = 22;

/// Display info stored per raw entry: directories carry the full original-case
/// path; files only need their original-case file name (the directory casing is
/// rebuilt from the global dir-display map during merge). Short names are
/// stored inline, avoiding a heap allocation for almost every file.
pub(crate) enum DispName {
    Inline { len: u8, buf: [u8; INLINE_DISP] },
    Heap(InlinePath),
}

impl DispName {
    #[inline]
    fn from_name(name: &str) -> Self {
        let b = name.as_bytes();
        if b.len() <= INLINE_DISP {
            let mut buf = [0u8; INLINE_DISP];
            buf[..b.len()].copy_from_slice(b);
            DispName::Inline { len: b.len() as u8, buf }
        } else {
            DispName::Heap(InlinePath::from_str(name))
        }
    }

    #[inline]
    fn from_path(p: InlinePath) -> Self {
        let b = p.as_str().as_bytes();
        if b.len() <= INLINE_DISP {
            let mut buf = [0u8; INLINE_DISP];
            buf[..b.len()].copy_from_slice(b);
            DispName::Inline { len: b.len() as u8, buf }
        } else {
            DispName::Heap(p)
        }
    }

    #[inline]
    fn as_str(&self) -> &str {
        match self {
            DispName::Inline { len, buf } => {
                // built from valid UTF-8 file names only
                unsafe { std::str::from_utf8_unchecked(&buf[..*len as usize]) }
            }
            DispName::Heap(p) => p.as_str(),
        }
    }
}

/// Lowercase relative path with inline storage for the common case. Walks
/// emit ~207k entries per refresh; putting the path inline avoids 207k heap
/// allocations in walk and another 188k when building the merge map keys.
const INLINE_LC: usize = 48;

#[derive(Clone)]
pub(crate) enum InlinePath {
    Inline { len: u8, buf: [u8; INLINE_LC] },
    Heap(String),
}

impl InlinePath {
    #[inline]
    fn as_str(&self) -> &str {
        match self {
            InlinePath::Inline { len, buf } => {
                // built from valid UTF-8 path components only
                unsafe { std::str::from_utf8_unchecked(&buf[..*len as usize]) }
            }
            InlinePath::Heap(s) => s.as_str(),
        }
    }

    #[inline]
    fn from_str(s: &str) -> Self {
        let b = s.as_bytes();
        if b.len() <= INLINE_LC {
            let mut buf = [0u8; INLINE_LC];
            buf[..b.len()].copy_from_slice(b);
            InlinePath::Inline { len: b.len() as u8, buf }
        } else {
            InlinePath::Heap(s.to_string())
        }
    }

    /// Build `prefix + lowercased(name)` in one pass with no intermediate String.
    #[inline]
    fn from_ascii(prefix: &str, units: &[u16], lower: bool) -> Self {
        let need = prefix.len() + units.len();
        if need <= INLINE_LC {
            let mut buf = [0u8; INLINE_LC];
            buf[..prefix.len()].copy_from_slice(prefix.as_bytes());
            for (i, &u) in units.iter().enumerate() {
                let c = u as u8;
                buf[prefix.len() + i] = if lower { c.to_ascii_lowercase() } else { c };
            }
            InlinePath::Inline { len: need as u8, buf }
        } else {
            let mut s = String::with_capacity(need);
            s.push_str(prefix);
            for &u in units {
                let c = u as u8;
                s.push(if lower { c.to_ascii_lowercase() } else { c } as char);
            }
            InlinePath::Heap(s)
        }
    }

    #[inline]
    fn from_parts(prefix: &str, suffix: &str) -> Self {
        let need = prefix.len() + suffix.len();
        if need <= INLINE_LC {
            let mut buf = [0u8; INLINE_LC];
            buf[..prefix.len()].copy_from_slice(prefix.as_bytes());
            buf[prefix.len()..need].copy_from_slice(suffix.as_bytes());
            InlinePath::Inline { len: need as u8, buf }
        } else {
            let mut s = String::with_capacity(need);
            s.push_str(prefix);
            s.push_str(suffix);
            InlinePath::Heap(s)
        }
    }
}

impl Hash for InlinePath {
    #[inline]
    fn hash<H: Hasher>(&self, state: &mut H) {
        self.as_str().hash(state);
    }
}

impl PartialEq for InlinePath {
    #[inline]
    fn eq(&self, other: &Self) -> bool {
        self.as_str() == other.as_str()
    }
}

impl Eq for InlinePath {}

impl Borrow<str> for InlinePath {
    #[inline]
    fn borrow(&self) -> &str {
        self.as_str()
    }
}

pub(crate) struct RawEntry {
    /// lowercase relative path, '/' separated
    pub lc: InlinePath,
    /// display info: full original-case path for directories, original-case
    /// file name for files
    pub disp: DispName,
    pub is_dir: bool,
}

/// A unique file in the merged directory structure.
#[derive(Debug, Clone)]
pub struct FileNode {
    /// display path range inside the shard's display arena (first origin that
    /// created the directory components and the file wins, like
    /// DirectoryEntry/FileEntry's names)
    pub disp_off: u32,
    pub disp_len: u32,
    /// primary origin (FileEntry::m_Origin): the highest-priority origin after
    /// build_tree() sorted the origins (the only origin for most files)
    pub primary: u32,
    /// alternative origins (FileEntry::m_Alternatives), sorted ascending by
    /// origin priority. Empty for single-origin files (no heap allocation).
    pub alts: Vec<u32>,
}

/// Files of one merge shard plus the contiguous byte arena holding their
/// display paths. Keeping the paths in one buffer avoids ~185k small String
/// allocations during the merge and frees them with the map.
#[derive(Default)]
pub struct FileShard {
    pub files: FastMap<InlinePath, FileNode>,
    pub arena: Vec<u8>,
}

impl FileShard {
    #[inline]
    fn disp_bytes(&self, node: &FileNode) -> &[u8] {
        let start = node.disp_off as usize;
        &self.arena[start..start + node.disp_len as usize]
    }

    #[inline]
    fn disp_str(&self, node: &FileNode) -> &str {
        // display paths are built from valid UTF-8 (&str) components only
        unsafe { std::str::from_utf8_unchecked(self.disp_bytes(node)) }
    }
}

impl FileNode {
    #[inline]
    fn single(disp_off: u32, disp_len: u32, origin: u32) -> Self {
        FileNode {
            disp_off,
            disp_len,
            primary: origin,
            alts: Vec::new(),
        }
    }

    #[inline]
    fn has_alts(&self) -> bool {
        !self.alts.is_empty()
    }

    /// Sorts the origins by priority so `primary` becomes the highest-priority
    /// one and `alts` holds the remaining ones in ascending priority order.
    fn sort_origins(&mut self, prio: &[i32]) {
        if self.alts.is_empty() {
            return;
        }
        let mut all = Vec::with_capacity(self.alts.len() + 1);
        all.push(self.primary);
        all.extend(self.alts.drain(..));
        all.sort_by_key(|&o| prio[o as usize]);
        self.primary = all.pop().unwrap();
        self.alts = all;
    }
}

// Fast non-cryptographic hasher for the merge maps: the keys are file paths from
// the local filesystem, hashed millions of times during the merge (the default
// SipHash of std HashMap shows up in the profile).
const FX_K: u64 = 0x517c_c1b7_2722_0a95;

#[derive(Default, Clone, Copy)]
struct FxBuildHasher;

struct FxHasher {
    hash: u64,
}

impl FxHasher {
    #[inline]
    fn add(&mut self, w: u64) {
        self.hash = (self.hash.rotate_left(5) ^ w).wrapping_mul(FX_K);
    }
}

impl Hasher for FxHasher {
    #[inline]
    fn finish(&self) -> u64 {
        self.hash
    }

    #[inline]
    fn write(&mut self, bytes: &[u8]) {
        let mut b = bytes;
        while b.len() >= 8 {
            self.add(u64::from_le_bytes(b[..8].try_into().unwrap()));
            b = &b[8..];
        }
        if !b.is_empty() {
            let mut t = [0u8; 8];
            t[..b.len()].copy_from_slice(b);
            self.add(u64::from_le_bytes(t));
        }
    }

    #[inline]
    fn write_u8(&mut self, i: u8) {
        self.add(i as u64);
    }

    #[inline]
    fn write_u32(&mut self, i: u32) {
        self.add(i as u64);
    }

    #[inline]
    fn write_u64(&mut self, i: u64) {
        self.add(i);
    }

    #[inline]
    fn write_usize(&mut self, i: usize) {
        self.add(i as u64);
    }
}

impl BuildHasher for FxBuildHasher {
    type Hasher = FxHasher;

    #[inline]
    fn build_hasher(&self) -> FxHasher {
        FxHasher { hash: 0 }
    }
}

type FastMap<K, V> = HashMap<K, V, FxBuildHasher>;

#[derive(Debug, Clone)]
pub struct ConflictRow {
    pub name: String,
    pub state: &'static str,
    pub overwrite: Vec<String>,
    pub overwritten: Vec<String>,
}

#[derive(Debug, Clone, Copy, Default)]
pub struct Timing {
    pub add_ms: f64,
    pub sort_ms: f64,
    pub clean_ms: f64,
    pub total_ms: f64,
}

pub struct ScanReport {
    /// F/M/S lines (UTF-8)
    pub body: String,
    pub files: usize,
    pub mods: usize,
    pub timing: Timing,
    pub skipped_names: u64,
}

pub(crate) struct WalkCtx {
    pub out: Vec<RawEntry>,
    pub skipped: u64,
}

fn walk_dir(ctx: &mut WalkCtx, fs_dir: &Path, lc_prefix: &InlinePath, disp_prefix: &InlinePath) {
    let rd = match std::fs::read_dir(fs_dir) {
        Ok(r) => r,
        Err(_) => return,
    };
    let mut subdirs: Vec<(String, String, std::path::PathBuf)> = Vec::new();
    for ent in rd.flatten() {
        let ft = match ent.file_type() {
            Ok(t) => t,
            Err(_) => continue,
        };
        let os = ent.file_name();
        let name = match os.to_str() {
            Some(s) => s,
            None => {
                ctx.skipped += 1;
                continue;
            }
        };
        if ft.is_dir() {
            let lc = name.to_lowercase();
            subdirs.push((name.to_string(), lc, ent.path()));
        } else if ft.is_file() {
            let lc = name.to_lowercase();
            let lc_path = InlinePath::from_parts(lc_prefix.as_str(), &lc);
            ctx.out.push(RawEntry {
                lc: lc_path,
                disp: DispName::from_name(name),
                is_dir: false,
            });
        } else {
            // symlink / reparse point: not a regular file or directory
            ctx.skipped += 1;
        }
    }
    for (name, lc, path) in subdirs {
        let dir_lc = InlinePath::from_parts(lc_prefix.as_str(), &lc);
        let dir_disp = InlinePath::from_parts(disp_prefix.as_str(), &name);
        ctx.out.push(RawEntry {
            lc: dir_lc.clone(),
            disp: DispName::from_path(dir_disp.clone()),
            is_dir: true,
        });
        let child_lc = InlinePath::from_parts(dir_lc.as_str(), "/");
        let child_disp = InlinePath::from_parts(dir_disp.as_str(), "/");
        walk_dir(ctx, &path, &child_lc, &child_disp);
    }
}

#[cfg(windows)]
mod ntdll {
    #![allow(non_snake_case, non_camel_case_types)]
    use std::ffi::c_void;
    use std::ptr::null_mut;

    pub type Handle = *mut c_void;
    pub type Status = i32;

    #[repr(C)]
    pub struct UnicodeString {
        pub length: u16,
        pub maximum_length: u16,
        pub buffer: *mut u16,
    }

    #[repr(C)]
    pub struct ObjectAttributes {
        pub length: u32,
        pub root_directory: Handle,
        pub object_name: *const UnicodeString,
        pub attributes: u32,
        pub security_descriptor: *mut c_void,
        pub security_quality_of_service: *mut c_void,
    }

    #[repr(C)]
    pub struct IoStatusBlock {
        pub status: isize,
        pub information: usize,
    }

    #[repr(C)]
    pub struct FileDirInfo {
        pub next_entry_offset: u32,
        pub file_index: u32,
        pub creation_time: i64,
        pub last_access_time: i64,
        pub last_write_time: i64,
        pub change_time: i64,
        pub end_of_file: i64,
        pub allocation_size: i64,
        pub file_attributes: u32,
        pub file_name_length: u32,
        pub file_name: u16,
    }

    #[link(name = "ntdll")]
    extern "system" {
        pub fn NtOpenFile(
            file_handle: *mut Handle,
            desired_access: u32,
            object_attributes: *mut ObjectAttributes,
            io_status_block: *mut IoStatusBlock,
            share_access: u32,
            open_options: u32,
        ) -> Status;
        pub fn NtQueryDirectoryFile(
            file_handle: Handle,
            event: Handle,
            apc_routine: *mut c_void,
            apc_context: *mut c_void,
            io_status_block: *mut IoStatusBlock,
            file_information: *mut c_void,
            length: u32,
            file_information_class: u32,
            return_single_entry: u8,
            file_name: *const UnicodeString,
            restart_scan: u8,
        ) -> Status;
        pub fn NtClose(handle: Handle) -> Status;
    }

    pub const FILE_GENERIC_READ: u32 = 0x0012_0089;
    pub const FILE_SHARE_VALID_FLAGS: u32 = 7;
    pub const OPEN_OPTIONS: u32 = 0x0000_0020 | 0x0040_0000; // SYNCHRONOUS_IO_NONALERT | OPEN_FOR_BACKUP_INTENT
    pub const FILE_DIRECTORY_INFORMATION: u32 = 1;
    pub const STATUS_NO_MORE_FILES: Status = 0x8000_0006u32 as Status;
    pub const FILE_ATTRIBUTE_DIRECTORY: u32 = 0x10;
    pub const FILE_NAME_OFFSET: usize = std::mem::offset_of!(FileDirInfo, file_name);

    unsafe fn open_relative(parent: Handle, name_units: &[u16]) -> Option<Handle> {
        let us = UnicodeString {
            length: (name_units.len() * 2) as u16,
            maximum_length: (name_units.len() * 2) as u16,
            buffer: name_units.as_ptr() as *mut u16,
        };
        let mut oa = ObjectAttributes {
            length: std::mem::size_of::<ObjectAttributes>() as u32,
            root_directory: parent,
            object_name: &us as *const UnicodeString,
            attributes: 0,
            security_descriptor: null_mut(),
            security_quality_of_service: null_mut(),
        };
        let mut h: Handle = null_mut();
        let mut iosb = IoStatusBlock { status: 0, information: 0 };
        let st = NtOpenFile(
            &mut h,
            FILE_GENERIC_READ,
            &mut oa as *mut ObjectAttributes,
            &mut iosb,
            FILE_SHARE_VALID_FLAGS,
            OPEN_OPTIONS,
        );
        if st < 0 { None } else { Some(h) }
    }

    /// Opens the root directory from a normal Win32 path by converting it to an
    /// NT path (\??\C:\... or \??\UNC\server\share\...).
    pub unsafe fn open_root(path: &std::path::Path) -> Option<Handle> {
        use std::os::windows::ffi::OsStrExt;
        let raw: Vec<u16> = path.as_os_str().encode_wide().collect();
        if raw.is_empty() {
            return None;
        }
        let mut nt: Vec<u16> = Vec::with_capacity(raw.len() + 8);
        let prefix: &[u16] = if raw.len() >= 2 && raw[0] == b'\\' as u16 && raw[1] == b'\\' as u16 {
            &[b'\\' as u16, b'?' as u16, b'?' as u16, b'\\' as u16, b'U' as u16, b'N' as u16, b'C' as u16, b'\\' as u16]
        } else {
            &[b'\\' as u16, b'?' as u16, b'?' as u16, b'\\' as u16]
        };
        nt.extend_from_slice(prefix);
        let skip = if prefix.len() == 8 { 2 } else { 0 };
        nt.extend_from_slice(&raw[skip..]);
        let us = UnicodeString {
            length: (nt.len() * 2) as u16,
            maximum_length: (nt.len() * 2) as u16,
            buffer: nt.as_ptr() as *mut u16,
        };
        let mut oa = ObjectAttributes {
            length: std::mem::size_of::<ObjectAttributes>() as u32,
            root_directory: null_mut(),
            object_name: &us as *const UnicodeString,
            attributes: 0,
            security_descriptor: null_mut(),
            security_quality_of_service: null_mut(),
        };
        let mut h: Handle = null_mut();
        let mut iosb = IoStatusBlock { status: 0, information: 0 };
        let st = NtOpenFile(
            &mut h,
            FILE_GENERIC_READ,
            &mut oa as *mut ObjectAttributes,
            &mut iosb,
            FILE_SHARE_VALID_FLAGS,
            OPEN_OPTIONS,
        );
        if st < 0 { None } else { Some(h) }
    }

    fn utf16_to_string(units: &[u16]) -> Option<String> {
        // fast path for the overwhelmingly common ASCII names
        if units.iter().all(|&u| u < 128) {
            let mut s = String::with_capacity(units.len());
            for &u in units {
                s.push(u as u8 as char);
            }
            return Some(s);
        }
        String::from_utf16(units).ok()
    }

    /// Same traversal order/semantics as MO2's env::DirectoryWalker: enumerate
    /// with NtQueryDirectoryFile into a large buffer, recurse into relative
    /// handles, emit a RawEntry for every non-dot directory and file.
    pub unsafe fn walk_dir(
        dir_handle: Handle,
        depth: usize,
        lc_prefix: &crate::scan::InlinePath,
        disp_prefix: &crate::scan::InlinePath,
        out: &mut Vec<crate::scan::RawEntry>,
        skipped: &mut u64,
        bufs: &mut Vec<Vec<u64>>,
    ) {
        const BUF_BYTES: usize = 256 * 1024;
        if bufs.len() <= depth {
            bufs.push(vec![0u64; BUF_BYTES / 8]);
        }
        loop {
            {
                let buf = &mut bufs[depth];
                let mut iosb = IoStatusBlock { status: 0, information: 0 };
                let st = NtQueryDirectoryFile(
                    dir_handle,
                    null_mut(),
                    null_mut(),
                    null_mut(),
                    &mut iosb,
                    buf.as_mut_ptr() as *mut c_void,
                    (buf.len() * 8) as u32,
                    FILE_DIRECTORY_INFORMATION,
                    0,
                    std::ptr::null(),
                    0,
                );
                if st < 0 {
                    // STATUS_NO_MORE_FILES or a read error: stop this directory
                    break;
                }
            }
            // raw pointer into the query buffer; recursion only uses bufs[depth+1..]
            // and never reallocates the inner Vec, so this stays valid
            let mut base = bufs[depth].as_ptr() as *const u8;
            loop {
                let info = &*(base as *const FileDirInfo);
                let units = &*(std::ptr::slice_from_raw_parts(
                    base.add(FILE_NAME_OFFSET) as *const u16,
                    (info.file_name_length / 2) as usize,
                ));
                let is_dot = (units.len() == 1 && units[0] == 46)
                    || (units.len() == 2 && units[0] == 46 && units[1] == 46);
                if !is_dot {
                    let ascii = units.iter().all(|&u| u < 128);
                    if ascii {
                        // fast path: build lowercase and display strings directly
                        // from the UTF-16 units without intermediate Strings
                        if info.file_attributes & FILE_ATTRIBUTE_DIRECTORY != 0 {
                            let dir_lc = crate::scan::InlinePath::from_ascii(lc_prefix.as_str(), units, true);
                            let dir_disp = crate::scan::InlinePath::from_ascii(disp_prefix.as_str(), units, false);
                            if let Some(child) = open_relative(dir_handle, units) {
                                let child_lc = crate::scan::InlinePath::from_parts(dir_lc.as_str(), "/");
                                let child_disp = crate::scan::InlinePath::from_parts(dir_disp.as_str(), "/");
                                out.push(crate::scan::RawEntry {
                                    lc: dir_lc,
                                    disp: crate::scan::DispName::from_path(dir_disp),
                                    is_dir: true,
                                });
                                walk_dir(child, depth + 1, &child_lc, &child_disp, out, skipped, bufs);
                                NtClose(child);
                            } else {
                                out.push(crate::scan::RawEntry {
                                    lc: dir_lc,
                                    disp: crate::scan::DispName::from_path(dir_disp),
                                    is_dir: true,
                                });
                            }
                        } else {
                            let lc_path = crate::scan::InlinePath::from_ascii(lc_prefix.as_str(), units, true);
                            let disp = if units.len() <= crate::scan::INLINE_DISP {
                                let mut buf = [0u8; crate::scan::INLINE_DISP];
                                for (i, &u) in units.iter().enumerate() {
                                    buf[i] = u as u8;
                                }
                                crate::scan::DispName::Inline { len: units.len() as u8, buf }
                            } else {
                                let s: String = units.iter().map(|&u| u as u8 as char).collect();
                                crate::scan::DispName::Heap(crate::scan::InlinePath::from_str(&s))
                            };
                            out.push(crate::scan::RawEntry { lc: lc_path, disp, is_dir: false });
                        }
                    } else {
                        match utf16_to_string(units) {
                            Some(name) => {
                                let lc = name.to_lowercase();
                                if info.file_attributes & FILE_ATTRIBUTE_DIRECTORY != 0 {
                                    let dir_lc = crate::scan::InlinePath::from_parts(lc_prefix.as_str(), &lc);
                                    let dir_disp = crate::scan::InlinePath::from_parts(disp_prefix.as_str(), &name);
                                    if let Some(child) = open_relative(dir_handle, units) {
                                        let child_lc = crate::scan::InlinePath::from_parts(dir_lc.as_str(), "/");
                                        let child_disp = crate::scan::InlinePath::from_parts(dir_disp.as_str(), "/");
                                        out.push(crate::scan::RawEntry {
                                            lc: dir_lc,
                                            disp: crate::scan::DispName::from_path(dir_disp),
                                            is_dir: true,
                                        });
                                        walk_dir(child, depth + 1, &child_lc, &child_disp, out, skipped, bufs);
                                        NtClose(child);
                                    } else {
                                        out.push(crate::scan::RawEntry {
                                            lc: dir_lc,
                                            disp: crate::scan::DispName::from_path(dir_disp),
                                            is_dir: true,
                                        });
                                    }
                                } else {
                                    let lc_path = crate::scan::InlinePath::from_parts(lc_prefix.as_str(), &lc);
                                    out.push(crate::scan::RawEntry {
                                        lc: lc_path,
                                        disp: crate::scan::DispName::from_name(&name),
                                        is_dir: false,
                                    });
                                }
                            }
                            None => {
                                *skipped += 1;
                            }
                        }
                    }
                }
                if info.next_entry_offset == 0 {
                    break;
                }
                base = base.add(info.next_entry_offset as usize);
            }
        }
    }
}

pub(crate) fn walk_origin(origin: &Origin, bufs: &mut Vec<Vec<u64>>) -> WalkCtx {
    let mut ctx = WalkCtx {
        out: Vec::new(),
        skipped: 0,
    };
    if origin.path.as_os_str().is_empty() {
        return ctx;
    }
    let empty = InlinePath::from_str("");
    #[cfg(windows)]
    {
        unsafe {
            if let Some(h) = ntdll::open_root(&origin.path) {
                ntdll::walk_dir(h, 0, &empty, &empty, &mut ctx.out, &mut ctx.skipped, bufs);
                ntdll::NtClose(h);
                return ctx;
            }
        }
        // NT open failed: fall back to the std walker
        walk_dir(&mut ctx, &origin.path, &empty, &empty);
    }
    #[cfg(not(windows))]
    {
        let _ = bufs;
        walk_dir(&mut ctx, &origin.path, &empty, &empty);
    }
    ctx
}

#[cfg(windows)]
static WORKER_PRIORITY: AtomicI32 = AtomicI32::new(1);

/// Sets the priority used by every worker thread spawned by the scanner.
/// 1 = THREAD_PRIORITY_ABOVE_NORMAL (user-triggered idle refresh),
/// -1 = THREAD_PRIORITY_BELOW_NORMAL (startup: never starve the UI thread),
/// 0 = normal.
pub(crate) fn set_worker_priority(priority: i32) {
    #[cfg(windows)]
    WORKER_PRIORITY.store(priority.clamp(-2, 2), AtomicOrdering::Relaxed);
    #[cfg(not(windows))]
    let _ = priority;
}

#[cfg(windows)]
fn boost_thread_priority() {
    #[link(name = "kernel32")]
    extern "system" {
        fn GetCurrentThread() -> *mut std::ffi::c_void;
        fn SetThreadPriority(handle: *mut std::ffi::c_void, priority: i32) -> i32;
    }
    unsafe {
        SetThreadPriority(GetCurrentThread(), WORKER_PRIORITY.load(AtomicOrdering::Relaxed));
    }
}

#[cfg(not(windows))]
fn boost_thread_priority() {}

fn walk_all(origins: &[Origin], threads: usize) -> Vec<WalkCtx> {
    let n = origins.len();
    let workers = threads.max(1).min(n.max(1));
    if workers <= 1 || n <= 1 {
        let mut bufs: Vec<Vec<u64>> = Vec::new();
        return origins.iter().map(|o| walk_origin(o, &mut bufs)).collect();
    }

    let next = AtomicUsize::new(0);
    let slots: Vec<Mutex<Option<WalkCtx>>> = (0..n).map(|_| Mutex::new(None)).collect();
    std::thread::scope(|s| {
        for _ in 0..workers {
            s.spawn(|| {
                boost_thread_priority();
                let mut bufs: Vec<Vec<u64>> = Vec::new();
                loop {
                    let i = next.fetch_add(1, AtomicOrdering::Relaxed);
                    if i >= n {
                        break;
                    }
                    let ctx = walk_origin(&origins[i], &mut bufs);
                    *slots[i].lock().unwrap() = Some(ctx);
                }
            });
        }
    });
    slots
        .into_iter()
        .map(|m| m.into_inner().unwrap().unwrap_or(WalkCtx { out: Vec::new(), skipped: 0 }))
        .collect()
}

/// Display path for a not-yet-seen file. Directories keep the casing of the
/// origin that created them first (MO2: DirectoryEntry name from first creator).
fn display_path_for(lc: &str, disp: &str, dir_disp: &mut FastMap<String, String>) -> String {
    let Some(pos) = lc.rfind('/') else {
        return disp.to_string();
    };
    let parent_lc = &lc[..pos];
    let fname = &disp[disp.rfind('/').map(|p| p + 1).unwrap_or(0)..];
    if !dir_disp.contains_key(parent_lc) {
        // directory events normally created this first; keep a safe fallback
        ensure_dir_display(parent_lc, &disp[..disp.rfind('/').unwrap()], dir_disp);
    }
    let pd = dir_disp.get(parent_lc).map(String::as_str).unwrap_or("");
    let mut out = String::with_capacity(pd.len() + 1 + fname.len());
    if !pd.is_empty() {
        out.push_str(pd);
        out.push('/');
    }
    out.push_str(fname);
    out
}

fn fnv1a(bytes: &[u8]) -> u64 {
    // 8-byte chunked mixing (hash is only used to pick a merge shard, so any
    // well-distributed function over the identical bytes is fine)
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    let mut chunks = bytes.chunks_exact(8);
    for c in &mut chunks {
        let v = u64::from_ne_bytes([c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7]]);
        h = (h ^ v).wrapping_mul(0x0000_0100_0000_01b3);
        h ^= h >> 29;
    }
    let rem = chunks.remainder();
    if !rem.is_empty() {
        let mut tail: u64 = 0;
        for (i, &b) in rem.iter().enumerate() {
            tail |= (b as u64) << (i * 8);
        }
        h = (h ^ tail).wrapping_mul(0x0000_0100_0000_01b3);
    }
    h ^ (h >> 32)
}

/// Appends the display path for a not-yet-seen file to `arena` and returns its
/// range. Same casing rules as the old display_from_map(): directory casing
/// comes from the global dir-display map (first origin wins), the file name
/// from the origin that provides the file first.
fn append_display(
    lc: &str,
    name: &str,
    dir_disp: &FastMap<String, String>,
    arena: &mut Vec<u8>,
) -> (u32, u32) {
    let start = arena.len();
    let mut composed = false;
    if let Some(pos) = lc.rfind('/') {
        let parent = &lc[..pos];
        if let Some(pd) = dir_disp.get(parent) {
            arena.reserve(pd.len() + 1 + name.len());
            arena.extend_from_slice(pd.as_bytes());
            arena.push(b'/');
            arena.extend_from_slice(name.as_bytes());
            composed = true;
        }
    }
    if !composed {
        arena.extend_from_slice(name.as_bytes());
    }
    (start as u32, (arena.len() - start) as u32)
}

fn merge_bucket(entries: Vec<(u32, RawEntry)>, dir_disp: &FastMap<String, String>) -> FileShard {
    let mut files: FastMap<InlinePath, FileNode> =
        FastMap::with_capacity_and_hasher(entries.len() + entries.len() / 8, FxBuildHasher);
    let mut arena: Vec<u8> = Vec::with_capacity(entries.len() * 64);
    for (oi, e) in entries {
        match files.entry(e.lc) {
            std::collections::hash_map::Entry::Vacant(v) => {
                // cleanStructure() removes the root meta.ini / readme.txt and
                // everything directly under a root fomod/ directory; skipping
                // them at insertion time avoids a later scan of all keys.
                let key = v.key().as_str();
                if key == "meta.ini" || key == "readme.txt" || key.starts_with("fomod/") {
                    continue;
                }
                let (off, len) = append_display(key, e.disp.as_str(), dir_disp, &mut arena);
                v.insert(FileNode::single(off, len, oi));
            }
            std::collections::hash_map::Entry::Occupied(mut o) => {
                o.get_mut().alts.push(oi);
            }
        }
    }
    FileShard { files, arena }
}

/// Partitioned merge: the global dir-display map is built in one serial pass
/// (origin order preserved), then file shards are merged in parallel.
fn merge_walked(walked: &mut [WalkCtx], threads: usize) -> Vec<FileShard> {
    let shard_count = if threads <= 1 { 1 } else { threads.min(8).max(1) };
    let raw_entries: usize = walked.iter().map(|c| c.out.len()).sum();
    let mut dir_disp: FastMap<String, String> = FastMap::with_capacity_and_hasher(
        (raw_entries / 8).max(64),
        FxBuildHasher,
    );
    let mut buckets: Vec<Vec<(u32, RawEntry)>> = (0..shard_count).map(|_| Vec::new()).collect();
    let est_bucket = (raw_entries / shard_count).max(16) + 1024;
    for b in &mut buckets {
        b.reserve(est_bucket);
    }

    let t_ser = Instant::now();
    for (oi, ctx) in walked.iter_mut().enumerate() {
        let oi = oi as u32;
        for e in ctx.out.drain(..) {
            if e.is_dir {
                ensure_dir_display(e.lc.as_str(), e.disp.as_str(), &mut dir_disp);
                continue;
            }
            let s = if shard_count == 1 {
                0
            } else {
                (fnv1a(e.lc.as_str().as_bytes()) % shard_count as u64) as usize
            };
            buckets[s].push((oi, e));
        }
    }
    let ser_ms = t_ser.elapsed().as_secs_f64() * 1000.0;
    let t_par = Instant::now();
    if shard_count == 1 {
        let b = buckets.pop().unwrap_or_default();
        let res = vec![merge_bucket(b, &dir_disp)];
        trace_line(format_args!(
            "merge: raw {} entries, serial {:.1} ms, parallel {:.1} ms",
            raw_entries,
            ser_ms,
            t_par.elapsed().as_secs_f64() * 1000.0
        ));
        return res;
    }
    let slots: Vec<Mutex<Option<FileShard>>> =
        (0..shard_count).map(|_| Mutex::new(None)).collect();
    let dir_disp_ref = &dir_disp;
    std::thread::scope(|s| {
        for (bucket, slot) in buckets.into_iter().zip(slots.iter()) {
            s.spawn(move || {
                boost_thread_priority();
                let merged = merge_bucket(bucket, dir_disp_ref);
                *slot.lock().unwrap() = Some(merged);
            });
        }
    });
    trace_line(format_args!(
        "merge: raw {} entries, serial {:.1} ms, parallel {:.1} ms",
        raw_entries,
        ser_ms,
        t_par.elapsed().as_secs_f64() * 1000.0
    ));
    slots
        .into_iter()
        .map(|m| m.into_inner().unwrap().unwrap_or_default())
        .collect()
}

fn trace_line(msg: std::fmt::Arguments<'_>) {
    if let Some(path) = std::env::var_os("MO2CORE_TRACE_FILE") {
        use std::io::Write;
        if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(path) {
            let _ = writeln!(f, "{}", msg);
        }
    }
}

/// First origin to touch a directory fixes its display casing for every
/// missing prefix (MO2: DirectoryEntry name assigned on creation).
fn ensure_dir_display(lc_dir: &str, disp_dir: &str, dir_disp: &mut FastMap<String, String>) {
    if dir_disp.contains_key(lc_dir) {
        return;
    }
    // fast path: directories are emitted parent-first, so the immediate parent
    // is normally already mapped; only the last component has to be composed
    if let Some(pos) = lc_dir.rfind('/') {
        if let Some(parent_disp) = dir_disp.get(&lc_dir[..pos]) {
            let fname = &disp_dir[disp_dir.rfind('/').map(|p| p + 1).unwrap_or(0)..];
            let mut val = String::with_capacity(parent_disp.len() + 1 + fname.len());
            val.push_str(parent_disp);
            val.push('/');
            val.push_str(fname);
            dir_disp.insert(lc_dir.to_string(), val);
            return;
        }
    } else if !disp_dir.is_empty() {
        dir_disp.insert(lc_dir.to_string(), disp_dir.to_string());
        return;
    }
    let lparts: Vec<&str> = lc_dir.split('/').collect();
    let dparts: Vec<&str> = disp_dir.split('/').collect();
    let mut key = String::new();
    let mut parent_disp = String::new();
    for i in 0..lparts.len() {
        if i > 0 {
            key.push('/');
        }
        key.push_str(lparts[i]);
        if let Some(v) = dir_disp.get(&key) {
            parent_disp = v.clone();
        } else {
            // missing prefix: compose from the (first-wins) parent display name
            let mut val = String::with_capacity(parent_disp.len() + 1 + dparts[i].len());
            if !parent_disp.is_empty() {
                val.push_str(&parent_disp);
                val.push('/');
            }
            val.push_str(dparts[i]);
            dir_disp.insert(key.clone(), val.clone());
            parent_disp = val;
        }
    }
}

pub(crate) fn utf16_cmp(a: &str, b: &str) -> Ordering {
    a.encode_utf16().cmp(b.encode_utf16())
}

fn compute_conflicts(shards: &[FileShard], origins: &[Origin]) -> Vec<ConflictRow> {
    let nodes: Vec<&FileNode> = shards.iter().flat_map(|s| s.files.values()).collect();
    let mut per_origin: Vec<Vec<u32>> = vec![Vec::new(); origins.len()];
    for (fi, node) in nodes.iter().enumerate() {
        for o in std::iter::once(node.primary).chain(node.alts.iter().copied()) {
            per_origin[o as usize].push(fi as u32);
        }
    }

    const DATA_ORIGIN: u32 = 0; // manifest line 1 ("data", priority 0)
    let mut rows = Vec::with_capacity(origins.len().saturating_sub(1));
    for (oi, origin) in origins.iter().enumerate().skip(1) {
        let mut overwrite: HashSet<u32> = HashSet::new();
        let mut overwritten: HashSet<u32> = HashSet::new();
        let mut provides_anything = false;

        for &fi in &per_origin[oi] {
            let node = nodes[fi as usize];
            let alts = &node.alts;
            let primary = node.primary;

            if alts.is_empty() || *alts.last().unwrap() == DATA_ORIGIN {
                provides_anything = true;
                continue;
            }
            if primary != oi as u32 {
                overwritten.insert(primary);
            } else {
                provides_anything = true;
            }
            for &alt in alts {
                if alt == oi as u32 {
                    continue;
                }
                if origin.prio > origins[alt as usize].prio {
                    overwrite.insert(alt);
                } else {
                    overwritten.insert(alt);
                }
            }
        }

        let state = if per_origin[oi].is_empty() {
            "NONE"
        } else if !provides_anything {
            "REDUNDANT"
        } else if !overwrite.is_empty() && !overwritten.is_empty() {
            "MIXED"
        } else if !overwrite.is_empty() {
            "OVERWRITE"
        } else if !overwritten.is_empty() {
            "OVERWRITTEN"
        } else {
            "NONE"
        };

        let mut ow: Vec<String> = overwrite.iter().map(|&i| origins[i as usize].name.clone()).collect();
        ow.sort_by(|a, b| utf16_cmp(a, b));
        let mut od: Vec<String> =
            overwritten.iter().map(|&i| origins[i as usize].name.clone()).collect();
        od.sort_by(|a, b| utf16_cmp(a, b));

        rows.push(ConflictRow {
            name: origin.name.clone(),
            state,
            overwrite: ow,
            overwritten: od,
        });
    }
    rows
}

/// Runs one full refresh pass, mirroring DirectoryRefresher::refresh() for
/// loose files (data origin first, mods ascending by priority), then emits the
/// normalized F/M/S report body.
pub(crate) struct TreeBuild {
    pub shards: Vec<FileShard>,
    pub timing: Timing,
    pub skipped_names: u64,
}

/// Loose-file tree construction shared by the text report and the binary export:
/// parallel walk, merge, FileRegister::sortOrigins and cleanStructure.
pub(crate) fn build_tree(origins: &[Origin], threads: usize) -> Result<TreeBuild, String> {
    if origins.is_empty() {
        return Err("no origins".into());
    }
    let t0 = Instant::now();
    let mut walked = walk_all(origins, threads);
    let t_walk = t0.elapsed();
    let t_m = Instant::now();
    let mut shards = merge_walked(&mut walked, threads);
    let t_add = t0.elapsed();
    {
        let walk_ms = t_walk.as_secs_f64() * 1000.0;
        let merge_ms = t_m.elapsed().as_secs_f64() * 1000.0;
        if std::env::var_os("MO2CORE_TRACE").is_some() {
            eprintln!("mo2core trace: walk {:.1} ms, merge {:.1} ms", walk_ms, merge_ms);
        }
        if let Some(path) = std::env::var_os("MO2CORE_TRACE_FILE") {
            use std::io::Write;
            if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(path) {
                let _ = writeln!(f, "build_tree walk {:.1} ms, merge {:.1} ms", walk_ms, merge_ms);
            }
        }
    }

    let skipped_names: u64 = walked.iter().map(|w| w.skipped).sum();
    drop(walked);

    // FileRegister::sortOrigins
    let t1 = Instant::now();
    let prio: Vec<i32> = origins.iter().map(|o| o.prio).collect();
    for shard in shards.iter_mut() {
        for node in shard.files.values_mut() {
            if node.has_alts() {
                node.sort_origins(&prio);
            }
        }
    }
    let t_sort = t1.elapsed();

    // cleanStructure() exclusions are applied during the merge (see merge_bucket)
    let t_clean = std::time::Duration::from_secs(0);

    let add_ms = t_add.as_secs_f64() * 1000.0;
    let sort_ms = t_sort.as_secs_f64() * 1000.0;
    let clean_ms = t_clean.as_secs_f64() * 1000.0;
    Ok(TreeBuild {
        shards,
        timing: Timing {
            add_ms,
            sort_ms,
            clean_ms,
            total_ms: add_ms + sort_ms + clean_ms,
        },
        skipped_names,
    })
}

/// Binary tree export used by the in-MO2 integration: no text formatting, no
/// conflict lines. Layout (little-endian u32):
///   header: magic 0x4D4F3243, version 1, originCount, fileCount, altPoolCount
///   table:  fileCount x { dispOffset, dispLength, primaryOrigin, altCount, altStart }
///   pool:   altPoolCount x origin index (ascending priority)
///   blob:   UTF-8 display paths, '/' separators
pub fn run_scan_binary(origins: &[Origin], threads: usize) -> Result<(Vec<u8>, Timing, usize), String> {
    const MAGIC: u32 = 0x4D4F3243;
    let t_all = Instant::now();
    let tb = build_tree(origins, threads)?;
    let t_tree = t_all.elapsed();
    // No ordering is required: the C++ side shards files by parent directory
    // and caches DirectoryEntry objects per thread.
    // Per-shard file / alt-pool / display-blob counts; each shard then owns a
    // disjoint slice of the table, pool and blob regions of the output buffer.
    let mut metas: Vec<(usize, usize, usize)> = Vec::with_capacity(tb.shards.len());
    let mut file_count = 0usize;
    let mut pool_total = 0usize;
    let mut blob_total = 0usize;
    for shard in &tb.shards {
        let mut sf = 0usize;
        let mut sp = 0usize;
        let mut sb = 0usize;
        for (_, node) in &shard.files {
            sf += 1;
            sp += node.alts.len();
            sb += node.disp_len as usize;
        }
        metas.push((sf, sp, sb));
        file_count += sf;
        pool_total += sp;
        blob_total += sb;
    }
    let table_off = 20usize;
    let pool_off = table_off + file_count * 20;
    let blob_off = pool_off + pool_total * 4;
    let out_len = blob_off + blob_total;
    let mut out: Vec<u8> = Vec::with_capacity(out_len);
    #[inline(always)]
    unsafe fn put32(base: *mut u8, at: usize, v: u32) {
        std::ptr::write_unaligned(base.add(at) as *mut u32, v.to_le());
    }
    let base_addr = out.as_mut_ptr() as usize;
    unsafe {
        let base = base_addr as *mut u8;
        put32(base, 0, MAGIC);
        put32(base, 4, 1);
        put32(base, 8, origins.len() as u32);
        put32(base, 12, file_count as u32);
        put32(base, 16, pool_total as u32);
    }
    let mut ranges: Vec<(usize, usize, usize)> = Vec::with_capacity(metas.len());
    {
        let mut t_cursor = table_off;
        let mut p_cursor = pool_off;
        let mut b_cursor = blob_off;
        for &(sf, sp, sb) in &metas {
            ranges.push((t_cursor, p_cursor, b_cursor));
            t_cursor += sf * 20;
            p_cursor += sp * 4;
            b_cursor += sb;
        }
    }
    let write_shard = |shard_idx: usize, table_start: usize, pool_start: usize, blob_start: usize| {
        let shard = &tb.shards[shard_idx];
        let mut ti = table_start;
        let mut pi = pool_start;
        let mut bi = blob_start;
        unsafe {
            let base = base_addr as *mut u8;
            for (_, node) in &shard.files {
                let disp = shard.disp_bytes(node);
                std::ptr::copy_nonoverlapping(disp.as_ptr(), base.add(bi), disp.len());
                let primary = node.primary;
                let alts = &node.alts;
                put32(base, ti, (bi - blob_off) as u32);
                put32(base, ti + 4, disp.len() as u32);
                put32(base, ti + 8, primary);
                put32(base, ti + 12, alts.len() as u32);
                put32(base, ti + 16, ((pi - pool_off) / 4) as u32);
                ti += 20;
                for &a in alts {
                    put32(base, pi, a);
                    pi += 4;
                }
                bi += disp.len();
            }
        }
    };
    if ranges.len() > 1 && file_count > 8192 {
        std::thread::scope(|s| {
            for (i, &(t0, p0, b0)) in ranges.iter().enumerate() {
                let w = &write_shard;
                s.spawn(move || w(i, t0, p0, b0));
            }
        });
    } else {
        for (i, &(t0, p0, b0)) in ranges.iter().enumerate() {
            write_shard(i, t0, p0, b0);
        }
    }
    unsafe {
        out.set_len(out_len);
    }
    let timing = tb.timing;
    let t_drop = Instant::now();
    // free the per-shard maps in parallel: each shard owns ~1/8 of the nodes
    // and their keys/display strings/origin vectors, so the teardown cost
    // scales with the number of freeing threads instead of blocking return
    let mut drop_slots: Vec<Option<FileShard>> =
        tb.shards.into_iter().map(Some).collect();
    let drop_workers = drop_slots.len().min(threads.max(1));
    if drop_workers > 1 {
        std::thread::scope(|s| {
            let mut rest = drop_slots.iter_mut();
            for _ in 0..drop_workers {
                if let Some(slot) = rest.next() {
                    s.spawn(move || {
                        drop(slot.take());
                    });
                }
            }
            // any remaining maps (shouldn't happen) are freed inline below
        });
        for slot in drop_slots.iter_mut() {
            drop(slot.take());
        }
    } else {
        drop(drop_slots);
    }
    let drop_ms = t_drop.elapsed().as_secs_f64() * 1000.0;
    if let Some(path) = std::env::var_os("MO2CORE_TRACE_FILE") {
        use std::io::Write;
        if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(path) {
            let total_ms = t_all.elapsed().as_secs_f64() * 1000.0;
            let _ = writeln!(
                f,
                "binary export total {:.1} ms (build_tree {:.1} ms, serialize {:.1} ms, drop {:.1} ms), files {}, bytes {}",
                total_ms,
                t_tree.as_secs_f64() * 1000.0,
                total_ms - t_tree.as_secs_f64() * 1000.0 - drop_ms,
                drop_ms,
                file_count,
                out_len
            );
        }
    }
    Ok((out, timing, file_count))
}

pub fn run_scan(origins: &[Origin], threads: usize) -> Result<ScanReport, String> {
    let tb = build_tree(origins, threads)?;
    let shards = tb.shards;
    let timing = tb.timing;
    let skipped_names = tb.skipped_names;

    let conflicts = compute_conflicts(&shards, origins);

    // ---- report body ----
    let mut flines: Vec<(&str, String)> =
        Vec::with_capacity(shards.iter().map(|s| s.files.len()).sum());
    for shard in &shards {
    for (lc, node) in &shard.files {
        let primary = node.primary;
        let lc = lc.as_str();
        let mut line = String::with_capacity(lc.len() * 2 + 64);
        line.push_str("F\t");
        line.push_str(lc);
        line.push('\t');
        line.push_str(shard.disp_str(node));
        line.push('\t');
        line.push_str(&origins[primary as usize].name);
        line.push('\t');
        let alts = &node.alts;
        for (i, &a) in alts.iter().enumerate() {
            if i > 0 {
                line.push(';');
            }
            line.push_str(&origins[a as usize].name);
        }
        flines.push((lc, line));
    }
    }
    flines.sort_by(|a, b| utf16_cmp(a.0, b.0));

    let mut body = String::with_capacity(flines.iter().map(|x| x.1.len() + 1).sum::<usize>() + conflicts.len() * 128 + 64);
    for (_, line) in &flines {
        body.push_str(line);
        body.push('\n');
    }
    for row in &conflicts {
        body.push_str("M\t");
        body.push_str(&row.name);
        body.push('\t');
        body.push_str(row.state);
        body.push('\t');
        for (i, s) in row.overwrite.iter().enumerate() {
            if i > 0 {
                body.push(';');
            }
            body.push_str(s);
        }
        body.push('\t');
        for (i, s) in row.overwritten.iter().enumerate() {
            if i > 0 {
                body.push(';');
            }
            body.push_str(s);
        }
        body.push('\n');
    }
    body.push_str(&format!("S\tfiles={}\tmods={}\n", flines.len(), conflicts.len()));

    Ok(ScanReport {
        body,
        files: flines.len(),
        mods: conflicts.len(),
        timing,
        skipped_names,
    })
}
