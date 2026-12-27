//! Faithful Rust port of `splitExeAndArguments` in
//! `components/organizer/src/env.cpp` (startup-layer pure string logic).
//!
//! Input is UTF-16 code units (QString::utf16()); output is length-prefixed
//! UTF-8 binary: `[u32 LE exe_len][exe][u32 LE args_len][args]`.
//! Returns None on a missing terminating quote (matching C++'s empty pair).

fn decode_utf16_lossy(units: &[u16]) -> Vec<char> {
    char::decode_utf16(units.iter().copied())
        .map(|r| r.unwrap_or('\u{fffd}'))
        .collect()
}

/// Qt's QRegularExpression("\\s") and QString::trimmed()/QChar::isSpace()
/// both use Unicode White_Space semantics in Qt 6 / PCRE2.
#[inline]
fn is_space(c: char) -> bool {
    c.is_whitespace()
}

fn trim_chars(chars: &[char]) -> &[char] {
    let mut s = 0;
    let mut e = chars.len();
    while s < e && is_space(chars[s]) {
        s += 1;
    }
    while e > s && is_space(chars[e - 1]) {
        e -= 1;
    }
    &chars[s..e]
}

pub fn split_exe_and_arguments_utf16(units: &[u16]) -> Option<(String, String)> {
    let chars = decode_utf16_lossy(units);
    if chars.is_empty() {
        return Some((String::new(), String::new()));
    }
    let (exe_begin, exe_end) = if chars[0] == '"' {
        let begin = 1;
        let end = chars[begin..].iter().position(|&c| c == '"')? + begin;
        (begin, end)
    } else {
        let end = chars.iter().position(|&c| is_space(c)).unwrap_or(chars.len());
        (0, end)
    };
    let exe: String = trim_chars(&chars[exe_begin..exe_end]).iter().collect();
    let args_slice = if exe_end + 1 <= chars.len() {
        &chars[exe_end + 1..]
    } else {
        &[][..]
    };
    let args: String = trim_chars(args_slice).iter().collect();
    Some((exe, args))
}

pub fn split_exe_and_arguments_binary(units: &[u16]) -> Option<Vec<u8>> {
    let (exe, args) = split_exe_and_arguments_utf16(units)?;
    let mut out = Vec::with_capacity(8 + exe.len() + args.len());
    out.extend_from_slice(&(exe.len() as u32).to_le_bytes());
    out.extend_from_slice(exe.as_bytes());
    out.extend_from_slice(&(args.len() as u32).to_le_bytes());
    out.extend_from_slice(args.as_bytes());
    Some(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn u16s(s: &str) -> Vec<u16> {
        s.encode_utf16().collect()
    }

    fn split(s: &str) -> (String, String) {
        split_exe_and_arguments_utf16(&u16s(s)).unwrap()
    }

    #[test]
    fn quoted_and_unquoted() {
        assert_eq!(split(r#""C:\Program Files\App\app.exe" --flag "a b""#),
                   (r"C:\Program Files\App\app.exe".into(), r#"--flag "a b""#.into()));
        // C++ semantics: leading whitespace makes the first \s match at index 0,
        // so exe is empty and the rest becomes args (trimmed).
        assert_eq!(split("  C:\\app.exe   --flag  "), ("".into(), "C:\\app.exe   --flag".into()));
        assert_eq!(split("C:\\app.exe   --flag  "), ("C:\\app.exe".into(), "--flag".into()));
        assert_eq!(split("\"D:\\中文 路径\\工具.exe\" /q"), ("D:\\中文 路径\\工具.exe".into(), "/q".into()));
        assert_eq!(split("only.exe"), ("only.exe".into(), "".into()));
    }

    #[test]
    fn missing_closing_quote_returns_none() {
        assert!(split_exe_and_arguments_utf16(&u16s("\"C:\\app.exe --flag")).is_none());
    }
}
