//! What has to be in place before a stream: this PC's Tailscale address and the keys.
use crate::{
    engine::{best_codec, program, quiet},
    invite::Invite,
};
use serde::{Deserialize, Serialize, de::DeserializeOwned};
use serde_json::Value;
use std::{
    fs,
    io::{ErrorKind, Write},
    net::Ipv4Addr,
    path::{Path, PathBuf},
    process::{Output, Stdio},
};

/// So that a name fits in the 128 bytes that cloudy-client sends, in any alphabet.
pub const NAME_LETTERS: usize = 32;
pub const PORT: u16 = 47100;
const SHARE_KEY: &str = "share.key";
const FRIEND_KEY: &str = "friend.key";
const FRIEND_ADDRESS: &str = "friend.txt";
const OWN_NAME: &str = "name.txt";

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
#[derive(Clone, PartialEq, Eq, Debug, Serialize, Deserialize)]
pub struct Person {
    /// Tailscale's lasting name for the PC. Addresses can move to another one.
    pub id: String,
    pub name: String,
    pub pc: Option<String>,
}

/// Who has this address on Tailscale.
pub fn owner(address: Ipv4Addr) -> Option<Person> {
    let output = tailscale(&["whois", "--json", &address.to_string()]).ok()?;
    parse_owner(&output.stdout)
}

/// One short line without invisible characters, which could disguise a name. Other people choose
/// some of the names.
pub fn clean(text: &str) -> String {
    let odd = |letter: char| {
        letter.is_control()
            || matches!(letter, '\u{200b}'..='\u{200f}' | '\u{2028}'..='\u{202e}' | '\u{2060}'..='\u{206f}' | '\u{feff}')
    };
    let text: String = text.chars().filter(|&letter| !odd(letter)).collect();
    text.trim().chars().take(NAME_LETTERS).collect()
}

fn parse_owner(json: &[u8]) -> Option<Person> {
    let answer: Value = serde_json::from_slice(json).ok()?;
    let text = |path| Some(clean(answer.pointer(path)?.as_str()?)).filter(|text| !text.is_empty());
    let person = text("/UserProfile/DisplayName").or_else(|| text("/UserProfile/LoginName"));
    let pc = text("/Node/ComputedName");
    let name = match (person, &pc) {
        (Some(person), Some(pc)) => format!("{person} on {pc}"),
        (person, pc) => person.or(pc.clone())?,
    };
    let id = text("/Node/StableID")?;
    Some(Person { id, name, pc })
}

/// A file in the settings folder.
pub fn file(name: &str) -> Result<PathBuf, String> {
    Ok(folder()?.join(name))
}

pub fn load<T: DeserializeOwned>(name: &str) -> Option<T> {
    serde_json::from_slice(&fs::read(file(name).ok()?).ok()?).ok()
}

pub fn save(name: &str, value: &impl Serialize) -> Result<(), String> {
    let json = serde_json::to_vec_pretty(value).map_err(|error| format!("Can't save {name}: {error}"))?;
    replace(name, &json)
}

/// A full disk or a crash in the middle must not cost the old contents.
fn replace(name: &str, contents: &[u8]) -> Result<(), String> {
    let path = file(name)?;
    let new = path.with_extension("new");
    fs::write(&new, contents)
        .and_then(|()| fs::rename(&new, &path))
        .map_err(|error| format!("Can't save {name}: {error}"))
}

/// What this user wants to be called.
pub fn own_name() -> String {
    let read = || fs::read_to_string(file(OWN_NAME).ok()?).ok();
    read().map(|name| clean(&name)).unwrap_or_default()
}

/// Saves it, and returns the file for cloudy-client unless the name is empty.
pub fn save_own_name(name: &str) -> Result<Option<PathBuf>, String> {
    let name = clean(name);
    replace(OWN_NAME, format!("{name}\n").as_bytes())?;
    Ok(if name.is_empty() {
        None
    } else {
        Some(file(OWN_NAME)?)
    })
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

/// Saves a friend's key where only this user can read it.
pub fn save_key(name: &str, key: &[u8; 32]) -> Result<(), String> {
    let path = file(name)?;
    if read_key(&path) == Some(*key) {
        return Ok(());
    }
    new_key(&path)?;
    // Writing into the existing file keeps its permissions.
    fs::OpenOptions::new()
        .write(true)
        .truncate(true)
        .open(&path)
        .and_then(|mut file| file.write_all(key))
        .map_err(|error| format!("Can't save the code: {error}"))
}

pub fn forget_key(name: &str) -> Result<(), String> {
    fs::remove_file(file(name)?).map_err(|error| format!("Can't delete the code: {error}"))
}

/// The one friend that older versions remembered.
pub fn remembered() -> Option<Invite> {
    let (address, key) = (file(FRIEND_ADDRESS).ok()?, file(FRIEND_KEY).ok()?);
    let text = fs::read_to_string(&address).ok()?;
    let (host, port) = text.trim().split_once(' ')?;
    Some(Invite {
        host: host.parse().ok()?,
        port: port.parse().ok()?,
        key: read_key(&key)?,
    })
}

pub fn forget_remembered() {
    // If this fails, the friend is only added again next time.
    for name in [FRIEND_ADDRESS, FRIEND_KEY] {
        let _ = file(name).map(fs::remove_file);
    }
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
