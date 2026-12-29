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

    fn pair(a: &str, b: &str) -> (String, String) {
        (a.to_string(), b.to_string())
    }

    #[test]
    fn quoted_and_unquoted() {
        assert_eq!(
            split(r#""C:\Program Files\App\app.exe" --flag "a b""#),
            pair(r"C:\Program Files\App\app.exe", r#"--flag "a b""#)
        );
        // C++ semantics: leading whitespace makes the first \s match at index 0,
        // so exe is empty and the rest becomes args (trimmed).
        assert_eq!(split("  C:\\app.exe   --flag  "), pair("", "C:\\app.exe   --flag"));
        assert_eq!(split("C:\\app.exe   --flag  "), pair("C:\\app.exe", "--flag"));
        assert_eq!(
            split("\"D:\\中文 路径\\工具.exe\" /q"),
            pair("D:\\中文 路径\\工具.exe", "/q")
        );
        assert_eq!(split("only.exe"), pair("only.exe", ""));
    }

    #[test]
    fn missing_closing_quote_returns_none() {
        assert!(split_exe_and_arguments_utf16(&u16s("\"C:\\app.exe --flag")).is_none());
    }

    fn decode_cmdline_binary(buf: &[u8]) -> (String, String) {
        assert!(buf.len() >= 8, "buffer smaller than header");
        let el = u32::from_le_bytes(buf[0..4].try_into().unwrap()) as usize;
        assert!(4 + el + 4 <= buf.len());
        let exe = String::from_utf8(buf[4..4 + el].to_vec()).unwrap();
        let p = 4 + el;
        let al = u32::from_le_bytes(buf[p..p + 4].try_into().unwrap()) as usize;
        assert!(p + 4 + al == buf.len(), "trailing or truncated arg bytes");
        let args = String::from_utf8(buf[p + 4..p + 4 + al].to_vec()).unwrap();
        (exe, args)
    }

    #[test]
    fn cpp_samples_and_empty_cases_match_mid_semantics() {
        assert_eq!(split(""), pair("", ""));
        assert_eq!(split("\"\""), pair("", ""));
        assert_eq!(split("\"\" --arg"), pair("", "--arg"));
        assert_eq!(split("   C:\\app.exe   /q"), pair("", "C:\\app.exe   /q"));
        assert_eq!(split("a\tb"), pair("a", "b"));
        assert_eq!(split("a\t b"), pair("a", "b"));
        assert_eq!(split("a   "), pair("a", ""));
    }

    #[test]
    fn quoted_args_and_multiline_whitespace_preserved_inside() {
        assert_eq!(
            split("\"C:\\a b\\e.exe\"   /q  \"x  y\"  "),
            pair("C:\\a b\\e.exe", "/q  \"x  y\"")
        );
        assert_eq!(
            split("\"C:\\dir\nname\\a.exe\" -f"),
            pair("C:\\dir\nname\\a.exe", "-f")
        );
    }

    #[test]
    fn non_bmp_surrogate_pairs_and_binary_roundtrip() {
        let src = "\"C:\\表情\\u{1F600}\\tool.exe\" --emoji 🚀";
        let (exe, args) = split(src);
        assert_eq!(exe, "C:\\表情\\u{1F600}\\tool.exe");
        assert_eq!(args, "--emoji 🚀");
        let bin = split_exe_and_arguments_binary(&u16s(src)).unwrap();
        assert_eq!(decode_cmdline_binary(&bin), (exe, args));

        // lone UTF-16 surrogate is replaced lossily (U+FFFD), never panics
        let lone: Vec<u16> = vec![b'a' as u16, 0xD800, b' ' as u16, b'b' as u16];
        let (le, la) = split_exe_and_arguments_utf16(&lone).unwrap();
        assert_eq!(le, "a\u{fffd}");
        assert_eq!(la, "b");
    }
}
