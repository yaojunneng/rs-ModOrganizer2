use std::path::PathBuf;

/// One origin fed to the directory structure: the game data directory (name
/// "data", priority 0) or an enabled mod (priority = mod priority + 1).
#[derive(Clone, Debug)]
pub struct Origin {
    pub prio: i32,
    pub name: String,
    pub path: PathBuf,
}

/// Parses the TSV manifest: `<priority>\t<origin name>\t<absolute directory>`.
/// Lines starting with '#' and empty lines are ignored.
pub fn parse_manifest(text: &str) -> Result<Vec<Origin>, String> {
    let mut origins = Vec::new();
    for (n, raw) in text.lines().enumerate() {
        let line = raw.trim_end_matches('\r');
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let mut it = line.splitn(3, '\t');
        let prio_s = it.next().ok_or_else(|| format!("line {}: missing priority", n + 1))?;
        let name = it.next().ok_or_else(|| format!("line {}: missing name", n + 1))?;
        let path = it.next().ok_or_else(|| format!("line {}: missing path", n + 1))?;
        let prio: i32 = prio_s
            .trim()
            .parse()
            .map_err(|_| format!("line {}: bad priority '{}'", n + 1, prio_s))?;
        origins.push(Origin {
            prio,
            name: name.to_string(),
            path: PathBuf::from(path),
        });
    }
    if origins.is_empty() {
        return Err("manifest contains no origins".to_string());
    }
    Ok(origins)
}
