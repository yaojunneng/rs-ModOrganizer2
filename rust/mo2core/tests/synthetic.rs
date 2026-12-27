use mo2core::{parse_manifest, run_scan};
use std::collections::HashMap;
use std::fs;
use std::path::{Path, PathBuf};

fn tmpdir(tag: &str) -> PathBuf {
    let p = std::env::temp_dir().join(format!("mo2core_test_{}_{}", std::process::id(), tag));
    let _ = fs::remove_dir_all(&p);
    fs::create_dir_all(&p).unwrap();
    p
}

fn put(root: &Path, rel: &str) {
    let p = root.join(rel);
    if let Some(parent) = p.parent() {
        fs::create_dir_all(parent).unwrap();
    }
    fs::write(p, b"x").unwrap();
}

struct Parsed {
    files: HashMap<String, (String, String, Vec<String>)>, // lc -> (disp, primary, alts)
    mods: HashMap<String, (String, Vec<String>, Vec<String>)>, // name -> (state, overwrite, overwritten)
    summary: String,
}

fn parse_report(body: &str) -> Parsed {
    let mut files = HashMap::new();
    let mut mods = HashMap::new();
    let mut summary = String::new();
    for line in body.lines() {
        let p: Vec<&str> = line.split('\t').collect();
        if p[0] == "F" {
            let alts: Vec<String> = p.get(4).unwrap_or(&"").split(';').filter(|s| !s.is_empty()).map(|s| s.to_string()).collect();
            files.insert(p[1].to_string(), (p[2].to_string(), p[3].to_string(), alts));
        } else if p[0] == "M" {
            let ow: Vec<String> = p.get(3).unwrap_or(&"").split(';').filter(|s| !s.is_empty()).map(|s| s.to_string()).collect();
            let od: Vec<String> = p.get(4).unwrap_or(&"").split(';').filter(|s| !s.is_empty()).map(|s| s.to_string()).collect();
            mods.insert(p[1].to_string(), (p[2].to_string(), ow, od));
        } else if p[0] == "S" {
            summary = line.to_string();
        }
    }
    Parsed { files, mods, summary }
}

fn manifest(root: &Path, mods: &[(&str, i32)]) -> String {
    let mut m = format!("0\tdata\t{}\n", root.join("data").display());
    for (name, prio) in mods {
        m.push_str(&format!("{}\t{}\t{}\n", prio, name, root.join(name).display()));
    }
    m
}

fn scan(root: &Path, manifest_text: &str) -> Parsed {
    let origins = parse_manifest(manifest_text).unwrap();
    let report = run_scan(&origins, 2).unwrap();
    parse_report(&report.body)
}

#[test]
fn conflict_states_match_mo2_semantics() {
    // data(0), M1(2), M2(3), M3(4), M4(5), M5(6), M6(7), M7(8), M8(9)
    let root = tmpdir("conflicts");
    put(&root.join("data"), "gamedata.txt");
    for (m, rel) in [
        ("M1", "gamedata.txt"),
        ("M1", "shared.txt"),
        ("M2", "shared.txt"),
        ("M2", "only_m2.txt"),
        ("M2", "z.txt"),
        ("M3", "shared.txt"),
        ("M4", "dup.txt"),
        ("M5", "dup.txt"),
        ("M5", "unique5.txt"),
        ("M6", "z.txt"),
        ("M6", "y.txt"),
        ("M7", "y.txt"),
        ("M7", "both.txt"),
        ("M8", "both.txt"),
        ("M8", "only_m8.txt"),
        ("data", "both.txt"),
    ] {
        put(&root.join(m), rel);
    }
    let m = manifest(&root, &[
        ("M1", 2), ("M2", 3), ("M3", 4), ("M4", 5), ("M5", 6),
        ("M6", 7), ("M7", 8), ("M8", 9),
    ]);
    let p = scan(&root, &m);

    // shared.txt: origins M1, M2, M3 -> primary M3, alts [M1, M2] ascending
    assert_eq!(p.files["shared.txt"].1, "M3");
    assert_eq!(p.files["shared.txt"].2, vec!["M1", "M2"]);
    // gamedata.txt: data + M1 -> primary M1, alt [data]
    assert_eq!(p.files["gamedata.txt"].1, "M1");
    assert_eq!(p.files["gamedata.txt"].2, vec!["data"]);
    // both.txt: data, M7, M8 -> primary M8, alts [data, M7]
    assert_eq!(p.files["both.txt"].1, "M8");
    assert_eq!(p.files["both.txt"].2, vec!["data", "M7"]);

    // M1: gamedata.txt only overrides base game data (no conflict), but shared.txt
    // is overwritten by M3 and below M2 -> OVERWRITTEN
    assert_eq!(p.mods["M1"].0, "OVERWRITTEN");
    assert_eq!(p.mods["M1"].2, vec!["M2", "M3"]);
    // M2: overwrites M1 on shared.txt, is overwritten by M3 (shared) and M6 (z.txt),
    // and only_m2.txt is unique -> MIXED
    assert_eq!(p.mods["M2"].0, "MIXED");
    assert_eq!(p.mods["M2"].1, vec!["M1"]);
    assert_eq!(p.mods["M2"].2, vec!["M3", "M6"]);
    // M3 overwrites M1,M2 on shared.txt -> OVERWRITE
    assert_eq!(p.mods["M3"].0, "OVERWRITE");
    assert!(p.mods["M3"].1.iter().any(|x| x == "M1"));
    assert!(p.mods["M3"].1.iter().any(|x| x == "M2"));
    // M4: dup.txt fully covered by higher M5 -> REDUNDANT
    assert_eq!(p.mods["M4"].0, "REDUNDANT");
    assert_eq!(p.mods["M4"].2, vec!["M5"]);
    // M5: dup.txt primary + unique5 -> OVERWRITE
    assert_eq!(p.mods["M5"].0, "OVERWRITE");
    assert_eq!(p.mods["M5"].1, vec!["M4"]);
    // M6: z.txt primary over M2, y.txt overwritten by M7 -> MIXED
    assert_eq!(p.mods["M6"].0, "MIXED");
    assert_eq!(p.mods["M6"].1, vec!["M2"]);
    assert_eq!(p.mods["M6"].2, vec!["M7"]);
    // M7: y.txt primary (over M6), both.txt overwritten by M8 -> MIXED
    assert_eq!(p.mods["M7"].0, "MIXED");
    // M8: only_m8 unique, both.txt primary -> OVERWRITE (over M7 and data)
    assert_eq!(p.mods["M8"].0, "OVERWRITE");
    assert!(p.mods["M8"].1.contains(&"M7".to_string()));
    // summary counts
    assert_eq!(p.summary, "S\tfiles=9\tmods=8");
    let _ = fs::remove_dir_all(&root);
}

#[test]
fn display_casing_first_origin_wins_even_for_empty_dirs() {
    let root = tmpdir("casing");
    fs::create_dir_all(root.join("data").join("foo")).unwrap(); // empty dir, lowercase
    put(&root.join("M1"), "Foo/x.txt");
    put(&root.join("M1"), "Bar/y.txt");
    put(&root.join("M2"), "bar/Z.txt");
    let p = scan(&root, &manifest(&root, &[("M1", 2), ("M2", 3)]));
    assert_eq!(p.files["foo/x.txt"].0, "foo/x.txt");
    assert_eq!(p.files["bar/y.txt"].0, "Bar/y.txt");
    assert_eq!(p.files["bar/z.txt"].0, "Bar/Z.txt"); // dir from M1, file name from M2
    let _ = fs::remove_dir_all(&root);
}

#[test]
fn clean_structure_only_touches_root_specials() {
    let root = tmpdir("clean");
    put(&root.join("data"), "keep.txt");
    for rel in [
        "meta.ini", "Meta.ini", "readme.txt", "fomod/info.xml", "fomod/sub/a.txt",
        "sub/meta.ini", "fomodx/keep.txt", "readme.txt.bak",
    ] {
        put(&root.join("M1"), rel);
    }
    let p = scan(&root, &manifest(&root, &[("M1", 2)]));
    assert!(!p.files.contains_key("meta.ini"));
    assert!(!p.files.contains_key("readme.txt"));
    assert!(!p.files.keys().any(|k| k.starts_with("fomod/")));
    assert!(p.files.contains_key("sub/meta.ini"));
    assert!(p.files.contains_key("fomodx/keep.txt"));
    assert!(p.files.contains_key("readme.txt.bak"));
    assert!(p.files.contains_key("keep.txt"));
    let _ = fs::remove_dir_all(&root);
}

#[test]
fn manifest_parsing_rejects_bad_lines() {
    assert!(parse_manifest("").is_err());
    assert!(parse_manifest("# only comment\n").is_err());
    assert!(parse_manifest("x\tname\tpath\n").is_err());
    assert!(parse_manifest("1\tonlytwo\n").is_err());
    let origins = parse_manifest("# c\n0\tdata\tC:/d\n2\tMod A\tC:/m/a\n").unwrap();
    assert_eq!(origins.len(), 2);
    assert_eq!(origins[1].prio, 2);
    assert_eq!(origins[1].name, "Mod A");
}
