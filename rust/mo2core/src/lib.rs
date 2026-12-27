//! Rust port of the Mod Organizer 2 (2.5.2) directory-refresh hot path.
//!
//! Scope (faithful subset of the original C++):
//!   * DirectoryRefresher / DirectoryEntry loose-file tree construction
//!   * FileEntry origin/priority resolution and FileRegister::sortOrigins
//!   * DirectoryRefresher::cleanStructure (meta.ini, readme.txt, fomod)
//!   * ModInfoWithConflictInfo::doConflictCheck (loose files, no archives)
//!
//! Archive parsing (BSA/BA2), hidden-file flags and profile bookkeeping are out
//! of scope; the C++ baseline harness compiles the original shared sources for
//! the same subset, so the two outputs are directly diffable.

pub mod abi;
pub mod env;
pub mod manifest;
pub mod meta;
pub mod scan;

pub use manifest::{parse_manifest, Origin};
pub use scan::{run_scan, ConflictRow, FileNode, ScanReport, Timing};
