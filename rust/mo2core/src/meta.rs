//! Faithful Rust port of the byte-level meta.ini key/value extraction in
//! `components/organizer/src/modinforegular.cpp` (parseMetaIniFast and its
//! helpers metaReadLine / metaUnescapeKey / metaUnescapeValue /
//! metaCanonicalRootKey / metaInvalidColorVariant).
//!
//! Output is a deterministic UTF-8 TSV of `full_key\tvalue\n` in parse order.
//! Qt-typed interpretation (VersionInfo, QVariant, QColor, QDateTime) remains
//! in C++ so that no Qt semantic can drift.

const KNOWN_ROOT_KEYS: &[&str] = &[
    "comments", "notes", "gameName", "modid", "version", "newestVersion",
    "ignoredVersion", "installationFile", "nexusDescription", "nexusFileStatus",
    "nexusCategory", "repository", "converted", "validated", "url",
    "hasCustomURL", "lastNexusQuery", "lastNexusUpdate", "nexusLastModified",
    "color", "tracked", "endorsed", "category",
];

fn meta_invalid_color_variant() -> String {
    // QStringLiteral("@Variant(") + QChar units 0,0,0,0x43,0,0xff,0xff, 8x0 + ')'
    let units: [u16; 15] = [0, 0, 0, 0x43, 0, 0xff, 0xff, 0, 0, 0, 0, 0, 0, 0, 0];
    let mut s = String::from("@Variant(");
    for u in units {
        s.push(char::from_u32(u as u32).unwrap_or('\u{fffd}'));
    }
    s.push(')');
    s
}

#[inline]
fn is_space(c: u8) -> bool {
    c == b' ' || c == b'\t' || c == b'\n' || c == b'\r'
}

#[inline]
fn is_special(c: u8) -> bool {
    c == b'\n' || c == b'\r' || c == b'"' || c == b';' || c == b'=' || c == b'\\'
}

#[inline]
fn hex_digit(c: u8) -> Option<u32> {
    match c {
        b'0'..=b'9' => Some((c - b'0') as u32),
        b'a'..=b'f' => Some((c - b'a' + 10) as u32),
        b'A'..=b'F' => Some((c - b'A' + 10) as u32),
        _ => None,
    }
}

#[inline]
fn oct_digit(c: u8) -> Option<u32> {
    if (b'0'..=b'7').contains(&c) {
        Some((c - b'0') as u32)
    } else {
        None
    }
}

fn push_unit(u: u32, out: &mut String) -> Result<(), ()> {
    match char::from_u32(u) {
        Some(c) => { out.push(c); Ok(()) }
        None => Err(()),
    }
}

/// Mirrors metaReadLine: returns (lineStart, lineLen, equalsPos absolute, nextDataPos).
fn meta_read_line(data: &[u8], data_pos: usize) -> Option<(usize, usize, Option<usize>, usize)> {
    let data_len = data.len();
    let mut in_quotes = false;
    let mut equals_pos: Option<usize> = None;
    let mut line_start = data_pos;
    while line_start < data_len && is_space(data[line_start]) {
        line_start += 1;
    }
    let mut i = line_start;
    while i < data_len {
        let mut ch = data[i];
        while !is_special(ch) {
            i += 1;
            if i == data_len {
                return finish_line(line_start, i, equals_pos, i);
            }
            ch = data[i];
        }
        i += 1;
        if ch == b'=' {
            if !in_quotes && equals_pos.is_none() {
                equals_pos = Some(i - 1);
            }
        } else if ch == b'\n' || ch == b'\r' {
            if i == line_start + 1 {
                line_start += 1;
            } else if !in_quotes {
                i -= 1;
                return finish_line(line_start, i, equals_pos, i);
            }
        } else if ch == b'\\' {
            if i < data_len {
                let c1 = data[i];
                i += 1;
                if i < data_len {
                    let c2 = data[i];
                    if (c1 == b'\n' && c2 == b'\r') || (c1 == b'\r' && c2 == b'\n') {
                        i += 1;
                    }
                }
            }
        } else if ch == b'"' {
            in_quotes = !in_quotes;
        } else if i == line_start + 1 {
            while i < data_len && data[i] != b'\n' && data[i] != b'\r' {
                i += 1;
            }
            while i < data_len && is_space(data[i]) {
                i += 1;
            }
            line_start = i;
        } else if !in_quotes {
            i -= 1;
            return finish_line(line_start, i, equals_pos, i);
        }
    }
    finish_line(line_start, i, equals_pos, i)
}

fn finish_line(
    line_start: usize,
    line_end: usize,
    equals_pos: Option<usize>,
    next_pos: usize,
) -> Option<(usize, usize, Option<usize>, usize)> {
    if line_end > line_start {
        Some((line_start, line_end - line_start, equals_pos, next_pos))
    } else {
        None
    }
}

/// Mirrors metaUnescapeKey operating on QString::fromUtf8(key).
fn meta_unescape_key(bytes: &[u8]) -> String {
    let decoded = String::from_utf8_lossy(bytes);
    let chars: Vec<char> = decoded.chars().collect();
    let size = chars.len();
    let mut out = String::with_capacity(size);
    let mut i = 0;
    while i < size {
        let ch = chars[i];
        if ch == '\\' {
            out.push('/');
            i += 1;
            continue;
        }
        if ch != '%' || i == size - 1 {
            out.push(ch);
            i += 1;
            continue;
        }
        let mut first_digit = i + 1;
        let mut num_digits = 2;
        if chars[first_digit] == 'U' {
            first_digit += 1;
            num_digits = 4;
        }
        if first_digit + num_digits > size {
            out.push('%');
            i += 1;
            continue;
        }
        let mut value: u32 = 0;
        let mut ok = true;
        for c in &chars[first_digit..first_digit + num_digits] {
            match c.to_digit(16) {
                Some(d) => value = (value << 4) | d,
                None => { ok = false; break; }
            }
        }
        if !ok {
            out.push('%');
            i += 1;
            continue;
        }
        // QChar(char16_t) keeps UTF-16 code units; surrogate units cannot be
        // represented as scalar Rust chars and are treated as invalid here.
        match char::from_u32(value) {
            Some(c) => out.push(c),
            None => out.push('%'),
        }
        i = first_digit + num_digits;
    }
    out
}

/// Mirrors metaUnescapeValue.
fn meta_unescape_value(bytes: &[u8]) -> Result<String, ()> {
    let size = bytes.len();
    let mut i = 0;
    while i < size && (bytes[i] == b' ' || bytes[i] == b'\t') {
        i += 1;
    }
    let mut in_quotes = false;
    let mut current_quoted = false;
    let mut out = String::new();
    while i < size {
        let ch = bytes[i];
        if ch == b'\\' {
            i += 1;
            if i >= size {
                break;
            }
            let e = bytes[i];
            i += 1;
            match e {
                b'a' => out.push('\u{7}'),
                b'b' => out.push('\u{8}'),
                b'f' => out.push('\u{c}'),
                b'n' => out.push('\n'),
                b'r' => out.push('\r'),
                b't' => out.push('\t'),
                b'v' => out.push('\u{b}'),
                b'"' => out.push('"'),
                b'?' => out.push('?'),
                b'\'' => out.push('\''),
                b'\\' => out.push('\\'),
                b'x' => {
                    let mut value: u32 = 0;
                    let mut any = false;
                    while i < size {
                        match hex_digit(bytes[i]) {
                            Some(h) => { value = (value << 4) | h; i += 1; any = true; }
                            None => break,
                        }
                    }
                    if any {
                        push_unit(value, &mut out)?;
                    }
                }
                _ => {
                    if let Some(o) = oct_digit(e) {
                        let mut value = o;
                        while i < size {
                            match oct_digit(bytes[i]) {
                                Some(d) => { value = (value << 3) | d; i += 1; }
                                None => break,
                            }
                        }
                        push_unit(value, &mut out)?;
                    } else if e == b'\n' || e == b'\r' {
                        if i < size && (bytes[i] == b'\n' || bytes[i] == b'\r') && bytes[i] != e {
                            i += 1;
                        }
                    }
                }
            }
            continue;
        }
        if ch == b'"' {
            i += 1;
            current_quoted = true;
            in_quotes = !in_quotes;
            if !in_quotes {
                while i < size && (bytes[i] == b' ' || bytes[i] == b'\t') {
                    i += 1;
                }
            }
            continue;
        }
        if ch == b',' {
            if !in_quotes {
                return Err(());
            }
            out.push(',');
            i += 1;
            continue;
        }
        let mut j = i + 1;
        while j < size {
            let c = bytes[j];
            if c == b'\\' || c == b'"' || c == b',' {
                break;
            }
            j += 1;
        }
        out.push_str(&String::from_utf8_lossy(&bytes[i..j]));
        i = j;
    }
    if !current_quoted {
        while out.ends_with(' ') || out.ends_with('\t') {
            out.pop();
        }
    }
    Ok(out)
}

fn meta_canonical_root_key(key: &str) -> Option<&'static str> {
    for k in KNOWN_ROOT_KEYS {
        if key.eq_ignore_ascii_case(k) {
            return Some(k);
        }
    }
    None
}

/// Parses raw meta.ini bytes into ordered (full_key, value) pairs.
/// Qt-typed fields are intentionally left for the C++ consumer.
fn parse_meta_ini_entries(raw_data: &[u8]) -> Result<Vec<(String, String)>, ()> {
    let data = if raw_data.starts_with(b"\xef\xbb\xbf") {
        &raw_data[3..]
    } else {
        raw_data
    };
    let invalid_color = meta_invalid_color_variant();
    let mut vals: Vec<(String, String)> = Vec::new();
    let mut section = String::new();
    let mut pos = 0;
    while let Some((line_start, line_len, equals_abs, next_pos)) = meta_read_line(data, pos) {
        pos = next_pos;
        let line = &data[line_start..line_start + line_len];
        let equals_rel = equals_abs.map(|p| p - line_start);
        if line.starts_with(b"[") {
            let close = line.iter().position(|&c| c == b']').ok_or(())?;
            let raw_sec = trim_bytes(&line[1..close]);
            if raw_sec.eq_ignore_ascii_case(b"general") {
                section.clear();
            } else {
                let sec = meta_unescape_key(raw_sec);
                if sec.eq_ignore_ascii_case("installedFiles") {
                    section = "installedFiles/".to_string();
                } else if sec.eq_ignore_ascii_case("Plugins") {
                    section = "Plugins/".to_string();
                } else {
                    section = "<other>/".to_string();
                }
            }
            continue;
        }
        let eq = match equals_rel {
            Some(v) => v,
            None => continue,
        };
        let raw_key = trim_bytes(&line[..eq]);
        let key = meta_unescape_key(raw_key);
        let full_key = if section.is_empty() {
            match meta_canonical_root_key(&key) {
                Some(k) => k.to_string(),
                None => continue,
            }
        } else if section == "installedFiles/" || section == "Plugins/" {
            format!("{}{}", section, key)
        } else {
            continue;
        };
        let value = meta_unescape_value(&line[eq + 1..])?;
        if value.starts_with('@') && !(full_key == "color" && value == invalid_color) {
            return Err(());
        }
        vals.push((full_key, value));
    }
    Ok(vals)
}

/// Deterministic `full_key\tvalue\n` text form for CLI inspection / diffing.
pub fn parse_meta_ini_kv(raw_data: &[u8]) -> Result<String, ()> {
    let mut out = String::new();
    for (k, v) in parse_meta_ini_entries(raw_data)? {
        out.push_str(&k);
        out.push('\t');
        out.push_str(&v);
        out.push('\n');
    }
    Ok(out)
}

/// Length-prefixed binary form used by the C ABI: repeating
/// `[u32 LE key_len][key utf8][u32 LE value_len][value utf8]`.
/// Handles embedded newlines, tabs and NULs in values with zero ambiguity.
pub fn parse_meta_ini_kv_binary(raw_data: &[u8]) -> Result<Vec<u8>, ()> {
    let entries = parse_meta_ini_entries(raw_data)?;
    let total: usize = entries.iter().map(|(k, v)| 8 + k.len() + v.len()).sum();
    let mut out = Vec::with_capacity(total);
    for (k, v) in entries {
        out.extend_from_slice(&(k.len() as u32).to_le_bytes());
        out.extend_from_slice(k.as_bytes());
        out.extend_from_slice(&(v.len() as u32).to_le_bytes());
        out.extend_from_slice(v.as_bytes());
    }
    Ok(out)
}

fn trim_bytes(mut b: &[u8]) -> &[u8] {
    while let Some(&first) = b.first() {
        if is_space(first) { b = &b[1..]; } else { break; }
    }
    while let Some(&last) = b.last() {
        if is_space(last) { b = &b[..b.len() - 1]; } else { break; }
    }
    b
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_bom_sections_and_escapes() {
        let raw = b"\xef\xbb\xbf[General]\r\ncomments = hello\\nworld\r\nmodid=42\r\n[InstalledFiles]\r\n1/modid=7\r\n[Plugins]\r\nFoo\\Bar=1\r\n";
        let out = parse_meta_ini_kv(raw).unwrap();
        assert_eq!(
            out,
            "comments\thello\nworld\nmodid\t42\ninstalledFiles/1/modid\t7\nPlugins/Foo/Bar\t1\n"
        );
    }

    #[test]
    fn rejects_quoted_comma_and_variant() {
        assert!(parse_meta_ini_kv(b"comments=a,b\n").is_err());
        assert!(parse_meta_ini_kv(b"comments=@Variant(0)\n").is_err());
        assert!(parse_meta_ini_kv(b"[General\ncomments=x\n").is_err());
    }

    fn decode_kv_binary(buf: &[u8]) -> Vec<(String, String)> {
        let mut pos = 0usize;
        let mut out = Vec::new();
        while pos < buf.len() {
            assert!(pos + 4 <= buf.len(), "truncated key length");
            let kl = u32::from_le_bytes(buf[pos..pos + 4].try_into().unwrap()) as usize;
            pos += 4;
            assert!(pos + kl + 4 <= buf.len(), "truncated key bytes");
            let key = String::from_utf8(buf[pos..pos + kl].to_vec()).unwrap();
            pos += kl;
            let vl = u32::from_le_bytes(buf[pos..pos + 4].try_into().unwrap()) as usize;
            pos += 4;
            assert!(pos + vl <= buf.len(), "truncated value bytes");
            let val = String::from_utf8(buf[pos..pos + vl].to_vec()).unwrap();
            pos += vl;
            out.push((key, val));
        }
        assert_eq!(pos, buf.len());
        out
    }

    #[test]
    fn comment_lines_with_equals_are_skipped() {
        let out = parse_meta_ini_kv(b"; fake modid=999\nmodid=7\n; another\r\nMODID=8\n").unwrap();
        assert_eq!(out, "modid\t7\nmodid\t8\n");
    }

    #[test]
    fn quoted_and_unquoted_value_rules() {
        assert_eq!(
            parse_meta_ini_kv(b"notes=\"  a,b=c  \"  \n").unwrap(),
            "notes\t  a,b=c  \n"
        );
        assert_eq!(
            parse_meta_ini_kv(b"version=  1.2.3  \t\n").unwrap(),
            "version\t1.2.3\n"
        );
        assert_eq!(
            parse_meta_ini_kv(b"url=\"https://nexus.example/mod?a=b").unwrap(),
            "url\thttps://nexus.example/mod?a=b\n"
        );
    }

    #[test]
    fn escape_sequences_hex_octal_and_line_continuation() {
        let out = parse_meta_ini_kv(b"comments=\\a\\b\\f\\n\\r\\t\\v\\\"\\?\\'\\\\\n").unwrap();
        assert_eq!(
            out,
            format!("comments\t{}\n", "\u{7}\u{8}\u{c}\n\r\t\u{b}\"?'\\")
        );
        assert_eq!(
            parse_meta_ini_kv(b"version=\\x41\\x4a\\x6c\\101\\070\n").unwrap(),
            "version\tAJlA8\n"
        );
        assert_eq!(
            parse_meta_ini_kv(b"version=\\x41\\x\n").unwrap(),
            "version\tA\n"
        );
        assert_eq!(
            parse_meta_ini_kv(b"notes=ab\\\r\ncd\\\nef\n").unwrap(),
            "notes\tabcdef\n"
        );
    }

    #[test]
    fn key_unescape_and_canonical_root_filtering() {
        let raw = b"MoDiD=11\nGameName=SkyrimSE\nunknownKey=ignored\nversion%20x=1\n";
        assert_eq!(parse_meta_ini_kv(raw).unwrap(), "modid\t11\ngameName\tSkyrimSE\n");

        let plugins = parse_meta_ini_kv(b"[Plugins]\nFoo\\Bar%20Baz%U4E2D=value\n").unwrap();
        assert_eq!(plugins, "Plugins/Foo/Bar Baz中\tvalue\n");
        assert_eq!(
            parse_meta_ini_kv(b"[Plugins]\nA%ZZ%=1\n").unwrap(),
            "Plugins/A%ZZ%\t1\n"
        );
    }

    #[test]
    fn sections_and_duplicate_key_order_in_binary() {
        let raw = b"[GENERAL]\nmodid=1\n[other]\nmodid=99\n[InstalledFiles]\n1\\installedFileID=3\n[plugins]\nFoo=bar\n[General]\nmodid=2\n";
        assert_eq!(
            parse_meta_ini_kv(raw).unwrap(),
            "modid\t1\ninstalledFiles/1/installedFileID\t3\nPlugins/Foo\tbar\nmodid\t2\n"
        );

        let bin = parse_meta_ini_kv_binary(b"modid=1\nmodid=2\n").unwrap();
        assert_eq!(
            decode_kv_binary(&bin),
            vec![
                ("modid".to_string(), "1".to_string()),
                ("modid".to_string(), "2".to_string()),
            ]
        );
    }

    #[test]
    fn binary_roundtrip_preserves_nul_tabs_and_newlines() {
        let bin = parse_meta_ini_kv_binary(b"comments=a\\0b\\t\\n\\101\n").unwrap();
        assert_eq!(
            decode_kv_binary(&bin),
            vec![("comments".to_string(), "a\0b\t\nA".to_string())]
        );
    }

    #[test]
    fn variant_whitelist_and_surrogate_fallback() {
        let good = meta_invalid_color_variant();
        let mut raw_val = Vec::new();
        // fixed 4 hex digits prevent greedy \x parsing from eating adjacent letters
        for ch in good.chars() {
            raw_val.extend_from_slice(format!("\\x{:04x}", ch as u32).as_bytes());
        }
        let mut input = b"color=".to_vec();
        input.extend_from_slice(&raw_val);
        input.push(b'\n');
        assert_eq!(
            decode_kv_binary(&parse_meta_ini_kv_binary(&input).unwrap()),
            vec![("color".to_string(), good)]
        );

        assert!(parse_meta_ini_kv(b"url=@foo\n").is_err());
        assert!(parse_meta_ini_kv(b"version=@foo\n").is_err());
        assert!(parse_meta_ini_kv(b"comments=\\xD800\n").is_err());
    }
}
