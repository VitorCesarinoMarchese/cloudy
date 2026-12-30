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

/// The key is not in here. It has its own file, which only this user can read.
#[derive(Clone, PartialEq, Eq, Debug, Serialize, Deserialize)]
pub struct Friend {
    pub host: Ipv4Addr,
    pub port: u16,
    /// From Tailscale, once it answered.
    person: Option<Person>,
}

impl Friend {
    pub fn key_name(&self) -> String {
        format!("friend-{}-{}.key", self.host, self.port)
    }

    /// What a nickname belongs to.
    pub fn id(&self) -> String {
        match &self.person {
            Some(person) => person.id.clone(),
            None => self.host.to_string(),
        }
    }

    pub fn full_name(&self) -> String {
        match &self.person {
            Some(person) => person.name.clone(),
            None => format!("Friend at {}", self.host),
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
            .map(|friend| friend.host)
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
        for (host, person) in self.answers.try_iter() {
            for friend in self.list.iter_mut().filter(|friend| friend.host == host) {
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
        setup::forget_key(&friend.key_name())
    }
}

fn add(list: &mut Vec<Friend>, invite: &Invite) -> Result<Friend, String> {
    let new = Friend {
        host: invite.host,
        port: invite.port,
        person: None,
    };
    setup::save_key(&new.key_name(), &invite.key)?;
    let same = |friend: &&Friend| (friend.host, friend.port) == (new.host, new.port);
    if let Some(friend) = list.iter().find(same) {
        return Ok(friend.clone());
    }
    list.push(new.clone());
    setup::save(FRIENDS, list)?;
    Ok(new)
}

/// Where cloudy-client finds the key.
pub fn key_file(friend: &Friend) -> Result<PathBuf, String> {
    setup::file(&friend.key_name())
}
