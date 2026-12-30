//! The friends whose screens this user watches, and what the user calls people.
use crate::{
    invite::Invite,
    setup::{self, Person},
};
use eframe::egui;
use serde::{Deserialize, Serialize};
use std::{
    collections::BTreeMap,
    net::Ipv4Addr,
    path::PathBuf,
    sync::mpsc::{Receiver, channel},
    thread,
};

const NICKNAMES: &str = "nicknames.json";
const FRIENDS: &str = "friends.json";

/// What the user calls the PCs of friends, both as viewers and as hosts.
#[derive(Default)]
pub struct Nicknames(BTreeMap<String, String>);

impl Nicknames {
    pub fn load() -> Self {
        Self(setup::load(NICKNAMES).unwrap_or_default())
    }

    pub fn get(&self, id: &str) -> Option<&str> {
        self.0.get(id).map(String::as_str)
    }

    #[cfg(test)]
    pub fn with(id: &str, name: &str) -> Self {
        Self(BTreeMap::from([(id.into(), name.into())]))
    }

    /// An empty name brings back the original one.
    pub fn set(&mut self, id: String, name: &str) -> Result<(), String> {
        let name = setup::clean(name);
        if name.is_empty() {
            self.0.remove(&id);
        } else {
            self.0.insert(id, name);
        }
        setup::save(NICKNAMES, &self.0)
    }
}

/// Where a friend's PC is.
#[derive(Clone, PartialEq, Eq, Debug, Serialize, Deserialize)]
#[serde(untagged)]
pub enum Place {
    Tailscale {
        host: Ipv4Addr,
        port: u16,
    },
    /// The identity in its Tailcat address.
    Direct {
        identity: String,
    },
}

/// The secret part of the code is not in here. It has its own file, which only this user can read.
#[derive(Clone, PartialEq, Eq, Debug, Serialize, Deserialize)]
pub struct Friend {
    #[serde(flatten)]
    pub place: Place,
    /// From Tailscale or from the friend, once it answered.
    person: Option<Person>,
}

impl Friend {
    /// The file with the session key, or with the Tailcat address.
    pub fn secret_name(&self) -> String {
        match &self.place {
            Place::Tailscale { host, port } => format!("friend-{host}-{port}.key"),
            // Not a choice of the friend: it is hexadecimal.
            Place::Direct { identity } => format!("friend-{}.address", &identity[..16]),
        }
    }

    /// What a nickname belongs to.
    pub fn id(&self) -> String {
        match (&self.person, &self.place) {
            (_, Place::Direct { identity }) => identity.clone(),
            (Some(person), _) => person.id.clone(),
            (None, Place::Tailscale { host, .. }) => host.to_string(),
        }
    }

    pub fn full_name(&self) -> String {
        match (&self.person, &self.place) {
            (Some(person), _) => person.name.clone(),
            (None, Place::Tailscale { host, .. }) => format!("Friend at {host}"),
            (None, Place::Direct { identity }) => format!("New friend {}", &identity[..4]),
        }
    }
}

pub struct Friends {
    list: Vec<Friend>,
    pub nicknames: Nicknames,
    answers: Receiver<(Ipv4Addr, Person)>,
}

impl Friends {
    pub fn load(context: &egui::Context) -> Self {
        let mut list: Vec<Friend> = setup::load(FRIENDS).unwrap_or_default();
        // The app remembered only one friend before.
        if let Some(invite) = setup::remembered()
            && add(&mut list, &invite).is_ok()
        {
            setup::forget_remembered();
        }
        let (answer, answers) = channel();
        let unknown: Vec<_> = list
            .iter()
            .filter(|friend| friend.person.is_none())
            .filter_map(|friend| match friend.place {
                Place::Tailscale { host, .. } => Some(host),
                Place::Direct { .. } => None,
            })
            .collect();
        let wake = context.clone();
        thread::spawn(move || {
            for host in unknown {
                if let Some(person) = setup::owner(host)
                    && answer.send((host, person)).is_err()
                {
                    return; // Nobody shows the list anymore.
                }
                wake.request_repaint();
            }
        });
        Self {
            list,
            nicknames: Nicknames::load(),
            answers,
        }
    }

    /// Takes the names that Tailscale found since the last call.
    pub fn update(&mut self) {
        let mut changed = false;
        for (address, person) in self.answers.try_iter() {
            let here = |friend: &&mut Friend| matches!(friend.place, Place::Tailscale { host, .. } if host == address);
            for friend in self.list.iter_mut().filter(here) {
                // A nickname given before now belongs to the PC, not to its address.
                if let Some(name) = self.nicknames.get(&friend.id()).map(String::from) {
                    let _ = self.nicknames.set(friend.id(), "");
                    let _ = self.nicknames.set(person.id.clone(), &name);
                }
                friend.person = Some(person.clone());
                changed = true;
            }
        }
        if changed {
            let _ = setup::save(FRIENDS, &self.list); // Tailscale can be asked again.
        }
    }

    pub fn list(&self) -> &[Friend] {
        &self.list
    }

    pub fn name(&self, friend: &Friend) -> String {
        match self.nicknames.get(&friend.id()) {
            Some(name) => name.into(),
            None => friend.full_name(),
        }
    }

    /// Saves a friend, or the new code of one who is already here.
    pub fn add(&mut self, invite: &Invite) -> Result<Friend, String> {
        add(&mut self.list, invite)
    }

    pub fn remove(&mut self, friend: &Friend) -> Result<(), String> {
        self.list.retain(|other| other != friend);
        setup::save(FRIENDS, &self.list)?;
        setup::forget_secret(&friend.secret_name())
    }
}

fn add(list: &mut Vec<Friend>, invite: &Invite) -> Result<Friend, String> {
    let (place, secret) = match invite {
        &Invite::Tailscale { host, port, key } => (Place::Tailscale { host, port }, key.to_vec()),
        Invite::Direct(bytes) => {
            let identity = Invite::identity(bytes);
            (Place::Direct { identity }, Invite::address(bytes).into_bytes())
        }
    };
    let new = Friend { place, person: None };
    setup::save_secret(&new.secret_name(), &secret)?;
    if let Some(friend) = list.iter().find(|friend| friend.place == new.place) {
        return Ok(friend.clone());
    }
    list.push(new.clone());
    setup::save(FRIENDS, list)?;
    Ok(new)
}

/// Remembers what a friend without Tailscale calls themselves.
pub fn introduce(friend: &Friend, name: &str) {
    let name = setup::clean(name);
    let mut list: Vec<Friend> = setup::load(FRIENDS).unwrap_or_default();
    for known in list.iter_mut().filter(|known| known.place == friend.place) {
        let person = Some(Person {
            id: known.id(),
            name: name.clone(),
            pc: None,
        });
        if !name.is_empty() && known.person != person {
            known.person = person;
            let _ = setup::save(FRIENDS, &list); // They say it again next time.
            return;
        }
    }
}

/// Where cloudy-client or cloudy-link finds the secret.
pub fn secret_file(friend: &Friend) -> Result<PathBuf, String> {
    setup::file(&friend.secret_name())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_the_list_from_before_direct_friends() {
        let old = r#"[{"host":"100.64.0.1","port":47100,"person":null}]"#;
        let list: Vec<Friend> = serde_json::from_str(old).unwrap();
        assert_eq!(list[0].secret_name(), "friend-100.64.0.1-47100.key");
        assert_eq!(serde_json::to_string(&list).unwrap(), old);
        let new = Friend {
            place: Place::Direct {
                identity: "ab".repeat(32),
            },
            person: None,
        };
        let text = serde_json::to_string(&new).unwrap();
        assert_eq!(serde_json::from_str::<Friend>(&text).unwrap(), new);
        assert_eq!(new.secret_name(), "friend-abababababababab.address");
    }
}
