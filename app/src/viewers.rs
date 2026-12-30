//! Who watches this PC's screen.
use crate::{
    friends::Nicknames,
    setup::{self, Person},
};
use eframe::egui;
use std::{
    collections::BTreeMap,
    net::SocketAddrV4,
    sync::mpsc::{Receiver, Sender, channel},
    thread,
    time::{Duration, Instant},
};

/// After an answer, so that a double click does not answer for the next person too.
const REST: Duration = Duration::from_secs(1);

pub struct Viewer {
    address: SocketAddrV4,
    /// What they want to be called.
    chosen: Option<String>,
    /// Known once Tailscale answered.
    person: Option<Person>,
    pub here: bool,
    /// Whether the path to them is direct, once that is known. They get no video before.
    direct: Option<bool>,
}

/// Someone who wants to watch and is not a friend yet.
pub struct Ask {
    id: String,
    pub number: String,
    pub name: String,
}

/// The rows keep their places. Someone who leaves stays listed until another needs the row, so
/// nothing moves under the mouse.
pub struct Viewers {
    rows: Vec<Viewer>,
    pub nicknames: Nicknames,
    answers: Receiver<(SocketAddrV4, Option<Person>)>,
    answer: Sender<(SocketAddrV4, Option<Person>)>,
    asks: Vec<Ask>,
    answered: Option<Instant>,
    /// Viewers of cloudy-link, by the port that cloudy-host sees.
    linked: BTreeMap<u16, Person>,
}

impl Default for Viewers {
    fn default() -> Self {
        let (answer, answers) = channel();
        Self {
            rows: Vec::new(),
            nicknames: Nicknames::load(),
            answers,
            answer,
            asks: Vec::new(),
            answered: None,
            linked: BTreeMap::new(),
        }
    }
}

impl Viewers {
    /// Follows a line from cloudy-host.
    pub fn follow(&mut self, line: &str, context: &egui::Context) {
        if let Some(address) = address_after(line, "Viewer joined: ") {
            if self.join(address) {
                return; // cloudy-link already knows them.
            }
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
        } else if let Some(address) = address_after(line, "Viewer left: ") {
            for viewer in self.rows.iter_mut().filter(|viewer| viewer.address == address) {
                viewer.here = false;
            }
        }
    }

    /// Follows a line from cloudy-link.
    pub fn follow_link(&mut self, line: &str) {
        let person = |id: &str, name: &str| Person {
            id: id.into(),
            name: Some(setup::clean(name))
                .filter(|name| !name.is_empty())
                .unwrap_or("A friend".into()),
            pc: None,
        };
        if let Some(rest) = line.strip_prefix("Asks: ") {
            let mut parts = rest.splitn(4, ' ');
            let (Some(id), Some(first), Some(second)) = (parts.next(), parts.next(), parts.next()) else {
                return;
            };
            let ask = Ask {
                id: id.into(),
                number: format!("{first} {second}"),
                name: person(id, parts.next().unwrap_or_default()).name,
            };
            // The same person asking again has a new number.
            match self.asks.iter_mut().find(|other| other.id == ask.id) {
                Some(old) => *old = ask,
                None => self.asks.push(ask),
            }
        } else if let Some(rest) = line.strip_prefix("Friend: ") {
            let mut parts = rest.splitn(3, ' ');
            if let (Some(id), Some(Ok(port))) = (parts.next(), parts.next().map(str::parse)) {
                self.linked
                    .insert(port, person(id, parts.next().unwrap_or_default()));
            }
        } else if let Some(id) = line.strip_prefix("Gone: ") {
            if self.asks.first().is_some_and(|ask| ask.id == id) {
                self.answered = Some(Instant::now()); // The next one must not slip under a click.
            }
            self.asks.retain(|ask| ask.id != id);
            self.linked.retain(|_, person| person.id != id);
        }
    }

    /// Who to ask about now.
    pub fn asking(&self) -> Option<&Ask> {
        let resting = self.answered.is_some_and(|then| then.elapsed() < REST);
        self.asks.first().filter(|_| !resting)
    }

    /// What to tell cloudy-link about the person who is asking.
    pub fn decide(&mut self, allow: bool) -> Option<String> {
        self.asking()?;
        self.answered = Some(Instant::now());
        let ask = self.asks.remove(0);
        Some(format!("{} {}", if allow { "allow" } else { "decline" }, ask.id))
    }

    /// True if cloudy-link knows this viewer.
    fn join(&mut self, address: SocketAddrV4) -> bool {
        let person = self
            .linked
            .get(&address.port())
            .filter(|_| address.ip().is_loopback());
        let known = person.is_some();
        let new = Viewer {
            address,
            chosen: None,
            direct: known.then_some(true),
            person: person.cloned(),
            here: true,
        };
        let same_pc = |viewer: &Viewer| match (&viewer.person, &new.person) {
            // Someone who reconnected can come back before the old connection counts as gone.
            (Some(old), Some(new)) => old.id == new.id,
            _ => !viewer.here && viewer.address.ip() == address.ip(),
        };
        let free = self
            .rows
            .iter()
            .position(same_pc)
            .or_else(|| self.rows.iter().position(|viewer| !viewer.here));
        match free {
            Some(row) => self.rows[row] = new,
            None => self.rows.push(new),
        }
        known
    }

    pub fn set_direct(&mut self, address: SocketAddrV4, direct: bool) {
        for viewer in self.rows.iter_mut().filter(|viewer| viewer.address == address) {
            viewer.direct = Some(direct);
        }
    }

    pub fn left(&mut self, id: &str) {
        for viewer in self.rows.iter_mut().filter(|viewer| viewer.id() == Some(id)) {
            viewer.here = false;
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

    /// Those who get the video.
    pub fn count(&self) -> usize {
        self.rows
            .iter()
            .filter(|viewer| viewer.here && viewer.direct == Some(true))
            .count()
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
    /// Only a relay could carry the video to them, so it is not sent.
    pub fn unreachable(&self) -> bool {
        self.here && self.direct == Some(false)
    }

    /// What a nickname belongs to. Unknown viewers have none.
    pub fn id(&self) -> Option<&str> {
        self.person.as_ref().map(|person| person.id.as_str())
    }

    /// The name from Tailscale, which a nickname covers.
    pub fn full_name(&self) -> Option<&str> {
        self.person.as_ref().map(|person| person.name.as_str())
    }
}

pub fn address_after(line: &str, start: &str) -> Option<SocketAddrV4> {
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
        assert_eq!((viewers.count(), viewers.rows().len()), (0, 3)); // Nobody checked the path yet.
        viewers.set_direct(address("100.64.0.3:1"), true);
        assert_eq!(viewers.count(), 1);
        viewers.set_direct(address("100.64.0.3:1"), false);
        assert!(viewers.rows()[2].unreachable());
        // A returning PC takes its own row, and a new one takes a free row.
        viewers.join(address("100.64.0.2:9"));
        viewers.join(address("100.64.0.4:1"));
        let ports: Vec<_> = viewers.rows().iter().map(|viewer| viewer.address).collect();
        assert_eq!(
            ports,
            ["100.64.0.4:1", "100.64.0.2:9", "100.64.0.3:1"].map(address)
        );
        assert!(viewers.rows().iter().all(|viewer| viewer.here));
    }

    #[test]
    fn asks_about_one_person_at_a_time() {
        let mut viewers = viewers();
        for line in [
            "Asks: aa 123 456 nina",
            "Asks: bb 000 001",
            "Asks: aa 654 321 nina \u{202e}l",
        ] {
            viewers.follow_link(line);
        }
        let ask = viewers.asking().unwrap();
        assert_eq!((ask.name.as_str(), ask.number.as_str()), ("nina l", "654 321"));
        assert_eq!(viewers.decide(true).as_deref(), Some("allow aa"));
        assert_eq!(
            viewers.decide(true),
            None,
            "a double click also let the next one in"
        );
        viewers.answered = None;
        assert_eq!(viewers.asking().unwrap().name, "A friend");
        viewers.follow_link("Gone: bb");
        assert!(viewers.asking().is_none());
    }

    #[test]
    fn names_the_friends_of_cloudy_link() {
        let mut viewers = viewers();
        let context = egui::Context::default();
        viewers.follow_link("Friend: aa 4000 nina");
        viewers.follow("Viewer joined: 127.0.0.1:4000", &context);
        assert_eq!(
            (viewers.count(), viewers.name(&viewers.rows()[0])),
            (1, "nina".into())
        );
        // A new connection of the same friend takes the same row, before the old one counts as gone.
        viewers.follow_link("Friend: aa 4001 nina");
        viewers.follow("Viewer joined: 127.0.0.1:4001", &context);
        viewers.follow("Viewer left: 127.0.0.1:4000", &context);
        assert_eq!((viewers.count(), viewers.rows().len()), (1, 1));
        viewers.left("aa");
        assert_eq!(viewers.count(), 0);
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
        assert_eq!(address_after("Viewer joined: nobody", "Viewer joined: "), None);
        assert_eq!(address_after("Feedback: 1", "Viewer joined: "), None);
    }
}
