//! Who watches this PC's screen.
use crate::{
    friends::Nicknames,
    setup::{self, Person},
};
use eframe::egui;
use std::{
    net::SocketAddrV4,
    sync::mpsc::{Receiver, Sender, channel},
    thread,
};

pub struct Viewer {
    address: SocketAddrV4,
    /// What they want to be called.
    chosen: Option<String>,
    /// Known once Tailscale answered.
    person: Option<Person>,
    pub here: bool,
}

/// The rows keep their places. Someone who leaves stays listed until another needs the row, so
/// nothing moves under the mouse.
pub struct Viewers {
    rows: Vec<Viewer>,
    pub nicknames: Nicknames,
    answers: Receiver<(SocketAddrV4, Option<Person>)>,
    answer: Sender<(SocketAddrV4, Option<Person>)>,
}

impl Default for Viewers {
    fn default() -> Self {
        let (answer, answers) = channel();
        Self {
            rows: Vec::new(),
            nicknames: Nicknames::load(),
            answers,
            answer,
        }
    }
}

impl Viewers {
    /// Follows a line from cloudy-host.
    pub fn follow(&mut self, line: &str, context: &egui::Context) {
        if let Some(address) = after(line, "Viewer joined: ") {
            self.join(address);
            let (answer, wake) = (self.answer.clone(), context.clone());
            thread::spawn(move || {
                // If the stream ended meanwhile, nobody receives this.
                let _ = answer.send((address, setup::owner(*address.ip())));
                wake.request_repaint();
            });
        } else if let Some((address, name)) = line
            .strip_prefix("Viewer named: ")
            .and_then(|rest| rest.split_once(' '))
        {
            let name = Some(setup::clean(name)).filter(|name| !name.is_empty());
            for viewer in &mut self.rows {
                if Ok(viewer.address) == address.parse() {
                    viewer.chosen.clone_from(&name);
                }
            }
        } else if let Some(address) = after(line, "Viewer left: ") {
            for viewer in self.rows.iter_mut().filter(|viewer| viewer.address == address) {
                viewer.here = false;
            }
        }
    }

    fn join(&mut self, address: SocketAddrV4) {
        let new = Viewer {
            address,
            chosen: None,
            person: None,
            here: true,
        };
        let same_pc = |viewer: &Viewer| !viewer.here && viewer.address.ip() == address.ip();
        let free = self
            .rows
            .iter()
            .position(same_pc)
            .or_else(|| self.rows.iter().position(|viewer| !viewer.here));
        match free {
            Some(row) => self.rows[row] = new,
            None => self.rows.push(new),
        }
    }

    /// Takes the names that Tailscale found since the last call.
    pub fn update(&mut self) {
        for (address, person) in self.answers.try_iter() {
            if let Some(viewer) = self.rows.iter_mut().find(|viewer| viewer.address == address) {
                viewer.person = person;
            }
        }
    }

    pub fn rows(&self) -> &[Viewer] {
        &self.rows
    }

    pub fn count(&self) -> usize {
        self.rows.iter().filter(|viewer| viewer.here).count()
    }

    pub fn name(&self, viewer: &Viewer) -> String {
        let person = viewer.person.as_ref();
        if let Some(name) = person.and_then(|person| self.nicknames.get(&person.id)) {
            return name.into();
        }
        // Anyone can call themselves anything, so the PC's name stays next to it.
        match (&viewer.chosen, person.and_then(|person| person.pc.as_ref())) {
            (Some(name), Some(pc)) => format!("{name} on {pc}"),
            (Some(name), None) => name.clone(),
            (None, _) => person.map_or("A friend".into(), |person| person.name.clone()),
        }
    }
}

impl Viewer {
    /// What a nickname belongs to. Unknown viewers have none.
    pub fn id(&self) -> Option<&str> {
        self.person.as_ref().map(|person| person.id.as_str())
    }

    /// The name from Tailscale, which a nickname covers.
    pub fn full_name(&self) -> Option<&str> {
        self.person.as_ref().map(|person| person.name.as_str())
    }
}

fn after(line: &str, start: &str) -> Option<SocketAddrV4> {
    line.strip_prefix(start)?.parse().ok()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn address(text: &str) -> SocketAddrV4 {
        text.parse().unwrap()
    }

    fn viewers() -> Viewers {
        Viewers {
            nicknames: Nicknames::default(),
            ..Default::default()
        }
    }

    #[test]
    fn keeps_each_row_in_place() {
        let mut viewers = viewers();
        for viewer in ["100.64.0.1:1", "100.64.0.2:1", "100.64.0.3:1"] {
            viewers.join(address(viewer));
        }
        let context = egui::Context::default();
        viewers.follow("Viewer left: 100.64.0.1:1", &context);
        viewers.follow("Viewer left: 100.64.0.2:1", &context);
        assert_eq!((viewers.count(), viewers.rows().len()), (1, 3));
        // A returning PC takes its own row, and a new one takes a free row.
        viewers.join(address("100.64.0.2:9"));
        viewers.join(address("100.64.0.4:1"));
        let ports: Vec<_> = viewers.rows().iter().map(|viewer| viewer.address).collect();
        assert_eq!(
            ports,
            ["100.64.0.4:1", "100.64.0.2:9", "100.64.0.3:1"].map(address)
        );
        assert_eq!(viewers.count(), 3);
    }

    #[test]
    fn prefers_the_nickname() {
        let mut viewers = viewers();
        viewers.join(address("100.64.0.1:1"));
        assert_eq!(viewers.name(&viewers.rows()[0]), "A friend");
        let person = Person {
            id: "node1".into(),
            name: "Ana Lima on den-pc".into(),
            pc: Some("den-pc".into()),
        };
        viewers
            .answer
            .send((address("100.64.0.1:1"), Some(person)))
            .unwrap();
        viewers.update();
        assert_eq!(viewers.name(&viewers.rows()[0]), "Ana Lima on den-pc");
        viewers.follow(
            "Viewer named: 100.64.0.1:1 Ana the \u{202e}Great",
            &egui::Context::default(),
        );
        assert_eq!(viewers.name(&viewers.rows()[0]), "Ana the Great on den-pc");
        viewers.nicknames = Nicknames::with("node1", "Nina");
        assert_eq!(viewers.name(&viewers.rows()[0]), "Nina");
        assert_eq!(viewers.rows()[0].full_name(), Some("Ana Lima on den-pc"));
    }

    #[test]
    fn ignores_other_lines() {
        assert_eq!(after("Viewer joined: nobody", "Viewer joined: "), None);
        assert_eq!(after("Feedback: 1", "Viewer joined: "), None);
    }
}
