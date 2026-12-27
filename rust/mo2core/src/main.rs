use mo2core::{parse_manifest, run_scan};
use std::io::Write;
use std::time::Instant;

fn arg_value(args: &[String], key: &str, def: Option<&str>) -> Option<String> {
    let mut i = 0;
    while i + 1 < args.len() {
        if args[i] == key {
            return Some(args[i + 1].clone());
        }
        i += 1;
    }
    def.map(|s| s.to_string())
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() >= 2 && args[1] == "meta-parse" {
        let in_path = arg_value(&args, "--in", None).unwrap_or_else(|| {
            eprintln!("--in required");
            std::process::exit(1);
        });
        let out_path = arg_value(&args, "--out", None).unwrap_or_else(|| {
            eprintln!("--out required");
            std::process::exit(1);
        });
        let bytes = std::fs::read(&in_path).unwrap_or_else(|e| {
            eprintln!("cannot read {}: {}", in_path, e);
            std::process::exit(1);
        });
        let tsv = mo2core::meta::parse_meta_ini_kv(&bytes).unwrap_or_else(|_| {
            eprintln!("meta parse failed: {}", in_path);
            std::process::exit(1);
        });
        std::fs::write(&out_path, tsv.as_bytes()).unwrap_or_else(|e| {
            eprintln!("cannot write {}: {}", out_path, e);
            std::process::exit(1);
        });
        return;
    }
    if args.len() < 2 || args[1] != "scan" {
        eprintln!(
            "usage: mo2core_cli scan --manifest <tsv> --out <file> [--threads N] [--repeat K] [--quiet]\n       mo2core_cli meta-parse --in <meta.ini> --out <tsv>"
        );
        std::process::exit(1);
    }
    let manifest = match arg_value(&args, "--manifest", None) {
        Some(v) => v,
        None => {
            eprintln!("--manifest required");
            std::process::exit(1);
        }
    };
    let out = match arg_value(&args, "--out", None) {
        Some(v) => v,
        None => {
            eprintln!("--out required");
            std::process::exit(1);
        }
    };
    let threads: usize = arg_value(&args, "--threads", Some("1"))
        .and_then(|s| s.parse().ok())
        .unwrap_or(1);
    let repeat: usize = arg_value(&args, "--repeat", Some("1"))
        .and_then(|s| s.parse().ok())
        .unwrap_or(1);
    let quiet = args.iter().any(|a| a == "--quiet");

    let text = std::fs::read_to_string(&manifest).unwrap_or_else(|e| {
        eprintln!("cannot read {}: {}", manifest, e);
        std::process::exit(1);
    });
    let origins = parse_manifest(&text).unwrap_or_else(|e| {
        eprintln!("bad manifest: {}", e);
        std::process::exit(1);
    });

    let mut body = String::new();
    let mut tlines = String::new();
    let mut files = 0usize;
    let mut mods = 0usize;
    for iter in 0..repeat {
        let report = match run_scan(&origins, threads) {
            Ok(r) => r,
            Err(e) => {
                eprintln!("scan failed: {}", e);
                std::process::exit(1);
            }
        };
        let t = report.timing;
        if iter + 1 == repeat {
            body = report.body;
            files = report.files;
            mods = report.mods;
        }
        let tline = format!(
            "T\tmode=rust\titeration={}\tthreads={}\tadd_ms={:.3}\tsort_ms={:.3}\tclean_ms={:.3}\ttotal_ms={:.3}",
            iter, threads, t.add_ms, t.sort_ms, t.clean_ms, t.total_ms
        );
        println!("{}", tline);
        tlines.push_str(&tline);
        tlines.push('\n');
        if !quiet {
            eprintln!(
                "iter {}: add_ms={:.3} sort_ms={:.3} clean_ms={:.3} total_ms={:.3} files={} mods={}",
                iter, t.add_ms, t.sort_ms, t.clean_ms, t.total_ms, report.files, report.mods
            );
        }
        if report.skipped_names > 0 && !quiet {
            eprintln!("skipped non-UTF8/reparse entries: {}", report.skipped_names);
        }
    }
    body.push_str(&tlines);

    let t0 = Instant::now();
    let mut f = std::fs::File::create(&out).unwrap_or_else(|e| {
        eprintln!("cannot create {}: {}", out, e);
        std::process::exit(1);
    });
    f.write_all(body.as_bytes()).unwrap_or_else(|e| {
        eprintln!("write failed: {}", e);
        std::process::exit(1);
    });
    if !quiet {
        eprintln!(
            "wrote {} ({} bytes) in {:.1} ms, files={} mods={}",
            out,
            body.len(),
            t0.elapsed().as_secs_f64() * 1000.0,
            files,
            mods
        );
    }
}
