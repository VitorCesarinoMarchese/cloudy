//! What has to be in place before a stream: this PC's Tailscale address and the keys.
use crate::{
    engine::{best_codec, program, quiet},
    invite::Invite,
};
use serde_json::Value;
use std::{
    collections::BTreeMap,
    fs,
    io::{ErrorKind, Write},
    net::Ipv4Addr,
    path::{Path, PathBuf},
    process::{Output, Stdio},
};

pub const PORT: u16 = 47100;
const SHARE_KEY: &str = "share.key";
const FRIEND_KEY: &str = "friend.key";
const FRIEND_ADDRESS: &str = "friend.txt";
const NICKNAMES: &str = "nicknames.json";

pub struct Share {
    pub invite: Invite,
    pub key_file: PathBuf,
    pub codec: &'static str,
}

fn folder() -> Result<PathBuf, String> {
    let variable = |name| {
        std::env::var_os(name)
            .filter(|value| !value.is_empty())
            .map(PathBuf::from)
    };
    let base = if cfg!(windows) {
        variable("LOCALAPPDATA")
    } else {
        variable("XDG_CONFIG_HOME").or_else(|| variable("HOME").map(|home| home.join(".config")))
    };
    folder_in(&base.ok_or("Cloudy can't find a folder for its settings.")?)
}

fn folder_in(base: &Path) -> Result<PathBuf, String> {
    let folder = base.join("cloudy");
    // The app was called LARP before. Keep the codes from then.
    let old = base.join("larp");
    if !folder.exists() && old.is_dir() {
        fs::rename(&old, &folder).map_err(|error| format!("Can't move {}: {error}", old.display()))?;
    }
    fs::create_dir_all(&folder).map_err(|error| format!("Can't create {}: {error}", folder.display()))?;
    Ok(folder)
}

fn tailscale(arguments: &[&str]) -> Result<Output, String> {
    let mut candidates = vec![PathBuf::from("tailscale")];
    if cfg!(windows) {
        candidates.push(r"C:\Program Files\Tailscale\tailscale.exe".into());
    }
    for candidate in candidates {
        match quiet(candidate).args(arguments).stdin(Stdio::null()).output() {
            Ok(output) => return Ok(output),
            Err(error) if error.kind() == ErrorKind::NotFound => {}
            Err(error) => return Err(format!("Tailscale did not start: {error}")),
        }
    }
    Err("Cloudy needs Tailscale. Install it, sign in, and try again.".into())
}

/// This PC's address on Tailscale.
pub fn address() -> Result<Ipv4Addr, String> {
    let output = tailscale(&["ip", "-4"])?;
    String::from_utf8_lossy(&output.stdout)
        .lines()
        .find_map(|line| line.trim().parse().ok())
        .filter(|_| output.status.success())
        .ok_or_else(|| "Tailscale is off. Open it, sign in, and try again.".into())
}

/// A friend's PC on Tailscale.
pub struct Person {
    /// Tailscale's lasting name for the PC. Addresses can move to another one.
    pub id: String,
    pub name: String,
}

/// Who has this address on Tailscale.
pub fn owner(address: Ipv4Addr) -> Option<Person> {
    let output = tailscale(&["whois", "--json", &address.to_string()]).ok()?;
    parse_owner(&output.stdout)
}

/// One line without odd characters. Other people choose some names.
pub fn clean(text: &str) -> String {
    let text: String = text.chars().filter(|letter| !letter.is_control()).collect();
    text.trim().into()
}

fn parse_owner(json: &[u8]) -> Option<Person> {
    let answer: Value = serde_json::from_slice(json).ok()?;
    let text = |path| Some(clean(answer.pointer(path)?.as_str()?)).filter(|text| !text.is_empty());
    let person = text("/UserProfile/DisplayName").or_else(|| text("/UserProfile/LoginName"));
    let name = match (person, text("/Node/ComputedName")) {
        (Some(person), Some(pc)) => format!("{person} on {pc}"),
        (person, pc) => person.or(pc)?,
    };
    let id = text("/Node/StableID")?;
    Some(Person { id, name })
}

/// What the user calls the PCs of friends.
pub fn nicknames() -> BTreeMap<String, String> {
    let read = || fs::read(folder().ok()?.join(NICKNAMES)).ok();
    read()
        .and_then(|json| serde_json::from_slice(&json).ok())
        .unwrap_or_default()
}

pub fn save_nicknames(names: &BTreeMap<String, String>) -> Result<(), String> {
    let failed = |error: std::io::Error| format!("Can't save the name: {error}");
    let path = folder()?.join(NICKNAMES);
    let json = serde_json::to_vec_pretty(names).map_err(|error| failed(error.into()))?;
    // A full disk or a crash must not cost the other names.
    let new = path.with_extension("new");
    fs::write(&new, json)
        .and_then(|()| fs::rename(&new, &path))
        .map_err(failed)
}

// cloudy-keygen makes a file that only this user can read, on Linux and on Windows.
fn new_key(path: &Path) -> Result<(), String> {
    match fs::remove_file(path) {
        Err(error) if error.kind() != ErrorKind::NotFound => {
            return Err(format!("Can't replace {}: {error}", path.display()));
        }
        _ => {}
    }
    let output = quiet(program("cloudy-keygen")?)
        .arg(path)
        .stdin(Stdio::null())
        .output()
        .map_err(|error| format!("cloudy-keygen did not start: {error}"))?;
    if output.status.success() {
        Ok(())
    } else {
        Err(format!(
            "Can't create a key: {}",
            String::from_utf8_lossy(&output.stderr).trim()
        ))
    }
}

fn read_key(path: &Path) -> Option<[u8; 32]> {
    fs::read(path).ok()?.try_into().ok()
}

/// Prepares to share. The code stays the same between runs, so friends paste it once,
/// until fresh asks for a new one.
pub fn share(fresh: bool) -> Result<Share, String> {
    let host = address()?;
    let key_file = folder()?.join(SHARE_KEY);
    if fresh || read_key(&key_file).is_none() {
        new_key(&key_file)?;
    }
    let key = read_key(&key_file).ok_or("Can't read the new key.")?;
    Ok(Share {
        invite: Invite {
            host,
            port: PORT,
            key,
        },
        key_file,
        codec: best_codec()?,
    })
}

/// Saves a friend's code for next time and returns the key file for the viewer.
pub fn remember(invite: &Invite) -> Result<PathBuf, String> {
    let folder = folder()?;
    let path = folder.join(FRIEND_KEY);
    if read_key(&path) != Some(invite.key) {
        new_key(&path)?;
        // Writing into the existing file keeps its permissions.
        fs::OpenOptions::new()
            .write(true)
            .truncate(true)
            .open(&path)
            .and_then(|mut file| file.write_all(&invite.key))
            .map_err(|error| format!("Can't save the code: {error}"))?;
    }
    fs::write(
        folder.join(FRIEND_ADDRESS),
        format!("{} {}\n", invite.host, invite.port),
    )
    .map_err(|error| format!("Can't save the code: {error}"))?;
    Ok(path)
}

/// The friend's code from last time.
pub fn remembered() -> Option<Invite> {
    let folder = folder().ok()?;
    let address = fs::read_to_string(folder.join(FRIEND_ADDRESS)).ok()?;
    let (host, port) = address.trim().split_once(' ')?;
    Some(Invite {
        host: host.parse().ok()?,
        port: port.parse().ok()?,
        key: read_key(&folder.join(FRIEND_KEY))?,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names_a_viewer() {
        let parse = |json: &str| parse_owner(json.as_bytes()).map(|person| (person.id, person.name));
        let known = |name: &str| Some(("n1".to_owned(), name.to_owned()));
        assert_eq!(
            parse(
                r#"{"Node": {"StableID": "n1", "ComputedName": "den-pc"},
                    "UserProfile": {"DisplayName": "Ana\n Lima"}}"#
            ),
            known("Ana Lima on den-pc")
        );
        assert_eq!(
            parse(
                r#"{"Node": {"StableID": "n1", "ComputedName": "den-pc"},
                    "UserProfile": {"DisplayName": ""}}"#
            ),
            known("den-pc")
        );
        for unknown in ["", "peer not found", "127.0.0.1", "{}"] {
            assert_eq!(parse(unknown), None, "{unknown}");
        }
    }

    #[test]
    fn keeps_the_codes_from_before_the_rename() {
        let base = std::env::temp_dir().join(format!("cloudy-settings-{}", std::process::id()));
        fs::create_dir_all(base.join("larp")).unwrap();
        fs::write(base.join("larp").join(SHARE_KEY), "old").unwrap();
        let folder = folder_in(&base).unwrap();
        assert_eq!(fs::read_to_string(folder.join(SHARE_KEY)).unwrap(), "old");
        assert!(!base.join("larp").exists());

        // Later runs leave the new folder alone, even if the old app ran again.
        fs::create_dir_all(base.join("larp")).unwrap();
        fs::write(base.join("larp").join(SHARE_KEY), "older").unwrap();
        assert_eq!(folder_in(&base).unwrap(), folder);
        assert_eq!(fs::read_to_string(folder.join(SHARE_KEY)).unwrap(), "old");
        fs::remove_dir_all(&base).unwrap();
    }
}
