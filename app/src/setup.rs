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

/// The files of cloudy-link.
pub const LINK: &str = "link.json";
pub const LINK_KEY: &str = "link-session.key";
pub const LINK_OWN: &str = "link-viewer.key";
pub const LINK_VIDEO: &str = "link-watching.key";
const SETTINGS: &str = "settings.json";

/// How friends reach this PC. A friend's code says how to reach theirs.
#[derive(Clone, Copy, PartialEq, Eq, Debug, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Connection {
    /// With cloudy-link, which needs no account.
    Direct,
    Tailscale,
}

#[derive(Clone, Copy, Serialize, Deserialize)]
struct Settings {
    connection: Connection,
    #[serde(default = "Sound::default")]
    sound: Sound,
}

/// Sound choices, for sharing and for watching.
#[derive(Clone, Copy, PartialEq, Eq, Debug, Serialize, Deserialize)]
pub struct Sound {
    /// Whether friends hear this PC.
    pub share: bool,
    /// How loud a friend's PC is here, in percent.
    pub volume: u8,
    pub muted: bool,
}

impl Default for Sound {
    fn default() -> Self {
        Self {
            share: true,
            volume: 100,
            muted: false,
        }
    }
}

/// Those who already sent friends a code for Tailscale keep it until they choose otherwise.
pub fn connection() -> Connection {
    match load::<Settings>(SETTINGS) {
        Some(settings) => settings.connection,
        None if file(SHARE_KEY).is_ok_and(|key| key.exists()) => Connection::Tailscale,
        None => Connection::Direct,
    }
}

pub fn save_connection(connection: Connection) -> Result<(), String> {
    let sound = sound();
    save(SETTINGS, &Settings { connection, sound })
}

pub fn sound() -> Sound {
    load::<Settings>(SETTINGS)
        .map(|settings| settings.sound)
        .unwrap_or_default()
}

pub fn save_sound(sound: Sound) -> Result<(), String> {
    let connection = connection();
    save(SETTINGS, &Settings { connection, sound })
}

/// Someone who may watch this PC without asking.
#[derive(Clone, PartialEq, Eq, Debug, Serialize, Deserialize)]
pub struct Allowed {
    pub id: String,
    pub name: String,
}

pub fn allowed() -> Vec<Allowed> {
    load::<Value>(LINK)
        .and_then(|mut state| serde_json::from_value(state["friends"].take()).ok())
        .unwrap_or_default()
}

/// Only while cloudy-link is not running, because the file is its own.
pub fn forget_allowed(id: &str) -> Result<(), String> {
    let mut state: Value = load(LINK).ok_or("Can't read the list of friends.")?;
    if let Some(friends) = state["friends"].as_array_mut() {
        friends.retain(|friend| friend["id"] != id);
    }
    let text = serde_json::to_vec_pretty(&state).map_err(|error| error.to_string())?;
    save_secret(LINK, &text)
}

/// The code for friends, once cloudy-link is online.
pub fn direct_invite() -> Result<Invite, String> {
    load::<Value>(LINK)
        .and_then(|state| Invite::direct(state["address"].as_str()?))
        .ok_or("Cloudy could not make a code.".into())
}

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

/// The addresses of PCs that Tailscale reaches without a relay right now, and of this one. Empty if
/// Tailscale does not answer.
pub fn direct_addresses() -> Vec<Ipv4Addr> {
    tailscale(&["status", "--json"])
        .map(|output| parse_direct(&output.stdout))
        .unwrap_or_default()
}

fn parse_direct(json: &[u8]) -> Vec<Ipv4Addr> {
    let Ok(status) = serde_json::from_slice::<Value>(json) else {
        return Vec::new();
    };
    // CurAddr is empty exactly when Tailscale would send to a relay, and PeerRelay is one too.
    let direct = |peer: &&Value| {
        let text = |name| peer[name].as_str().unwrap_or_default();
        !text("CurAddr").is_empty() && text("PeerRelay").is_empty()
    };
    let peers = status["Peer"]
        .as_object()
        .into_iter()
        .flat_map(|peers| peers.values());
    peers
        .filter(direct)
        .chain([&status["Self"]])
        .filter_map(|peer| peer["TailscaleIPs"].as_array())
        .flatten()
        .filter_map(|address| address.as_str()?.parse().ok())
        .collect()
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
        invite: Invite::Tailscale {
            host,
            port: PORT,
            key,
        },
        key_file,
        codec: best_codec()?,
    })
}

/// Saves a file that only this user can read.
pub fn save_secret(name: &str, secret: &[u8]) -> Result<(), String> {
    let path = file(name)?;
    if fs::read(&path).is_ok_and(|old| old == secret) {
        return Ok(());
    }
    // Starts as a new key, because cloudy-keygen makes the file private on every system. Writing
    // into it keeps that.
    let new = path.with_extension("new");
    new_key(&new)?;
    fs::OpenOptions::new()
        .write(true)
        .truncate(true)
        .open(&new)
        .and_then(|mut file| file.write_all(secret))
        .and_then(|()| fs::rename(&new, &path))
        .map_err(|error| format!("Can't save {name}: {error}"))
}

pub fn forget_secret(name: &str) -> Result<(), String> {
    fs::remove_file(file(name)?).map_err(|error| format!("Can't delete the code: {error}"))
}

/// The one friend that older versions remembered.
pub fn remembered() -> Option<Invite> {
    let (address, key) = (file(FRIEND_ADDRESS).ok()?, file(FRIEND_KEY).ok()?);
    let text = fs::read_to_string(&address).ok()?;
    let (host, port) = text.trim().split_once(' ')?;
    Some(Invite::Tailscale {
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
    fn older_settings_share_sound() {
        let old: Settings = serde_json::from_str(r#"{"connection": "tailscale"}"#).unwrap();
        assert_eq!(old.connection, Connection::Tailscale);
        assert_eq!(old.sound, Sound::default());
        assert!(old.sound.share && !old.sound.muted);
    }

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
    fn knows_who_is_reached_directly() {
        let status = r#"{"Self": {"TailscaleIPs": ["100.64.0.1", "fd7a::1"]}, "Peer": {
            "a": {"TailscaleIPs": ["100.64.0.2"], "CurAddr": "192.0.2.1:41641", "PeerRelay": ""},
            "b": {"TailscaleIPs": ["100.64.0.3"], "CurAddr": "", "Relay": "sao"},
            "c": {"TailscaleIPs": ["100.64.0.4"], "CurAddr": "", "PeerRelay": "192.0.2.2:1:vni:2"},
            "d": {"TailscaleIPs": ["100.64.0.5"]}}}"#;
        let direct = ["100.64.0.2", "100.64.0.1"].map(|address| address.parse::<Ipv4Addr>().unwrap());
        assert_eq!(parse_direct(status.as_bytes()), direct);
        assert!(parse_direct(b"{}").is_empty() && parse_direct(b"off").is_empty());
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
