//! One stream, from the first click until it stops, and what to say about it meanwhile.
use crate::{
    engine::{Process, best_codec, value},
    friends::{self, Friend, Place},
    guard,
    invite::Invite,
    setup::{self, Connection, PORT, Share, Sound},
    video::Screen,
    viewers::Viewers,
};
use eframe::egui;
use std::{
    net::{Ipv4Addr, SocketAddrV4},
    path::Path,
    sync::mpsc::{Receiver, Sender, TryRecvError, channel},
    thread,
    time::Duration,
};

// A day, the most that the programs accept.
const SECONDS: &str = "86400";
// cloudy-client reports once per second. A shorter gap is only a hiccup.
const QUIET_REPORTS: u32 = 3;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Stage {
    Preparing,
    ChoosingScreen,
    WaitingForFriend,
    Sharing,
    Connecting,
    Watching,
    Paused,
}

impl Stage {
    pub fn text(self) -> (&'static str, &'static str) {
        match self {
            Self::Preparing => ("Getting ready…", "This takes a few seconds."),
            Self::ChoosingScreen => ("Choose a screen", "Your desktop is asking."),
            Self::WaitingForFriend => (
                "Waiting for your friend",
                "Send them the code. They can join any time.",
            ),
            Self::Sharing => ("Your friend is watching", "They see everything on that screen."),
            Self::Connecting => ("Connecting…", "This takes a few seconds."),
            Self::Watching => ("Watching", "The picture is on its way."),
            Self::Paused => ("Waiting for your friend", "The video resumes by itself."),
        }
    }

    pub fn live(self) -> bool {
        matches!(self, Self::Sharing | Self::Watching)
    }

    /// The stage after a line from cloudy-host.
    fn after_host(self, line: &str) -> Self {
        if line.starts_with("Select a screen") {
            Self::ChoosingScreen
        } else if line.starts_with("Waiting for a viewer") {
            Self::WaitingForFriend
        } else {
            self
        }
    }

    /// The stage with this many viewers, once the screen is chosen.
    fn with(self, viewers: usize) -> Self {
        match self {
            Self::WaitingForFriend | Self::Sharing if viewers > 0 => Self::Sharing,
            Self::Sharing => Self::WaitingForFriend,
            stage => stage,
        }
    }

    /// The stage after a line from cloudy-client.
    fn after_viewer(self, line: &str, received: &mut Received) -> Self {
        let Some(total) = value(line, " Packets: ") else {
            return self;
        };
        if total > received.packets {
            *received = Received {
                packets: total,
                quiet: 0,
            };
            return Self::Watching;
        }
        received.quiet += 1;
        if self == Self::Watching && received.quiet >= QUIET_REPORTS {
            Self::Paused
        } else {
            self
        }
    }
}

#[derive(Default)]
struct Received {
    packets: u64,
    /// Reports in a row without a new packet.
    quiet: u32,
}

/// Why there is no video yet.
#[derive(Clone, PartialEq, Eq, Debug)]
enum Hint {
    NotFound,
    NotDirect,
    /// The friend has to let this user in, and compares this number.
    Number(String),
}

/// What a thread finds out before sharing starts.
enum Prepared {
    Tailscale(Share),
    Direct { codec: &'static str },
}

pub struct Stream {
    pub stage: Stage,
    pub code: Option<String>,
    pub screen: Screen,
    /// Only filled while sharing.
    pub viewers: Viewers,
    context: egui::Context,
    sharing: bool,
    /// Whether this replaces the old code.
    fresh: bool,
    name: String,
    prepared: Option<Receiver<Result<Prepared, String>>>,
    codec: &'static str,
    /// The friend to watch.
    friend: Option<Friend>,
    /// cloudy-link, unless Tailscale connects the PCs.
    link: Option<Process>,
    /// cloudy-host or cloudy-client.
    process: Option<Process>,
    paths: Receiver<(SocketAddrV4, bool)>,
    report_path: Sender<(SocketAddrV4, bool)>,
    path: Option<Receiver<bool>>,
    hint: Option<Hint>,
    received: Received,
    sound: Sound,
    /// cloudy-host could not start the sound.
    silent: bool,
}

impl Stream {
    fn new(context: &egui::Context, name: &str) -> Self {
        let (report_path, paths) = channel();
        Self {
            stage: Stage::Preparing,
            code: None,
            screen: Screen::default(),
            viewers: Viewers::default(),
            context: context.clone(),
            sharing: false,
            fresh: false,
            name: name.into(),
            prepared: None,
            codec: "",
            friend: None,
            link: None,
            process: None,
            paths,
            report_path,
            path: None,
            hint: None,
            received: Received::default(),
            sound: setup::sound(),
            silent: false,
        }
    }

    pub fn share(context: &egui::Context, name: &str, fresh: bool) -> Self {
        let (sender, prepared) = channel();
        let (wake, connection) = (context.clone(), setup::connection());
        thread::spawn(move || {
            // If the user already gave up, nobody receives this and nothing starts.
            let _ = sender.send(match connection {
                Connection::Tailscale => setup::share(fresh).map(Prepared::Tailscale),
                Connection::Direct => best_codec().map(|codec| Prepared::Direct { codec }),
            });
            wake.request_repaint();
        });
        Self {
            sharing: true,
            fresh,
            prepared: Some(prepared),
            ..Self::new(context, name)
        }
    }

    pub fn watch(context: &egui::Context, friend: &Friend, name: &str) -> Result<Self, String> {
        let secret = friends::secret_file(friend)?;
        let mut stream = Self {
            stage: Stage::Connecting,
            friend: Some(friend.clone()),
            ..Self::new(context, name)
        };
        match friend.place {
            Place::Tailscale { host, port } => {
                stream.view(host, port, &secret)?;
                let (report, path) = channel();
                guard::follow_path(host, report, context.clone());
                stream.path = Some(path);
            }
            Place::Direct { .. } => {
                let mut arguments = vec!["watch".into(), text(&setup::file(setup::LINK_OWN)?)];
                arguments.extend([text(&secret), text(&setup::file(setup::LINK_VIDEO)?)]);
                stream.start_link(arguments)?;
            }
        }
        Ok(stream)
    }

    fn start_link(&mut self, mut arguments: Vec<String>) -> Result<(), String> {
        arguments.extend(self.name_file()?);
        self.link = Some(start("cloudy-link", &arguments, None, None, &self.context)?);
        Ok(())
    }

    fn name_file(&self) -> Result<Vec<String>, String> {
        Ok(match setup::save_own_name(&self.name)? {
            Some(file) => vec!["--name-file".into(), text(&file)],
            None => Vec::new(),
        })
    }

    /// Starts to receive from cloudy-host, or from cloudy-link in its place.
    fn view(&mut self, host: Ipv4Addr, port: u16, key_file: &Path) -> Result<(), String> {
        let mut arguments: Vec<String> = [
            "--pipe-h264",
            &host.to_string(),
            &port.to_string(),
            SECONDS,
            "--connect",
            "--key-file",
        ]
        .map(String::from)
        .into();
        arguments.push(text(key_file));
        arguments.push("--sound".into());
        arguments.extend(self.name_file()?);
        let screen = Some(self.screen.clone());
        self.process = Some(start("cloudy-client", &arguments, screen, None, &self.context)?);
        self.play(self.sound);
        Ok(())
    }

    /// Changes how loud the friend's sound is.
    pub fn play(&mut self, sound: Sound) {
        self.sound = sound;
        if let Some(process) = &self.process {
            let volume = if sound.muted { 0 } else { sound.volume };
            process.speaker().tell(&format!("volume {volume}"));
        }
    }

    fn prepare(&mut self, prepared: Prepared) -> Result<(), String> {
        match prepared {
            Prepared::Tailscale(share) => {
                let Invite::Tailscale { host, port, .. } = share.invite else {
                    return Err("Cloudy could not make a code.".into());
                };
                self.codec = share.codec;
                self.host(host, port, &share.key_file, &["--ask-parent"])?;
                self.code = Some(share.invite.code());
                Ok(())
            }
            Prepared::Direct { codec } => {
                self.codec = codec;
                let mut arguments = vec!["share".into(), text(&setup::file(setup::LINK)?)];
                arguments.extend([text(&setup::file(setup::LINK_KEY)?), PORT.to_string()]);
                if self.fresh {
                    arguments.push("--new".into());
                }
                self.start_link(arguments)
            }
        }
    }

    fn host(&mut self, host: Ipv4Addr, port: u16, key_file: &Path, more: &[&str]) -> Result<(), String> {
        let mut arguments: Vec<String> = [
            "--h264",
            &host.to_string(),
            &port.to_string(),
            SECONDS,
            "60",
            "--adaptive",
            "4000",
        ]
        .map(String::from)
        .into();
        arguments.extend(["--codec", self.codec, "--listen", "--key-file"].map(String::from));
        arguments.push(text(key_file));
        arguments.extend(more.iter().map(|&option| option.into()));
        if self.sound.share {
            arguments.push("--sound".into());
        }
        let (tap, lines) = channel();
        let process = start("cloudy-host", &arguments, None, Some(tap), &self.context)?;
        if more.contains(&"--ask-parent") {
            let speaker = process.speaker().clone();
            guard::follow_host(lines, speaker, self.report_path.clone(), self.context.clone());
        }
        self.process = Some(process);
        Ok(())
    }

    /// Lets the person who is asking in, or not.
    pub fn answer(&mut self, allow: bool) {
        if let (Some(order), Some(link)) = (self.viewers.decide(allow), &self.link) {
            link.speaker().tell(&order);
        }
    }

    /// Whether single friends can be removed. With Tailscale, all share one key.
    pub fn can_remove(&self) -> bool {
        self.link.is_some()
    }

    pub fn remove(&mut self, id: &str) {
        if let Some(link) = &self.link {
            link.speaker().tell(&format!("remove {id}"));
            self.viewers.left(id);
        }
    }

    /// What to tell the user now.
    pub fn text(&self) -> (String, String) {
        let say = |title: &str, detail: &str| (title.to_owned(), detail.to_owned());
        if let Some(ask) = self.viewers.asking() {
            let title = format!("{} wants to watch", ask.name);
            return (title, format!("They should read you {}.", ask.number));
        }
        let (title, detail) = match self.stage.text() {
            (title, _) if self.stage == Stage::Sharing && self.silent => {
                (title, "They see that screen. The sound didn't start.")
            }
            (title, _) if self.stage == Stage::Sharing && self.sound.share => (
                title,
                "They see that screen and hear your apps, but not your voice chat.",
            ),
            text => text,
        };
        match (self.stage, &self.hint) {
            (Stage::Sharing, _) if self.viewers.count() > 1 => (
                format!("{} friends are watching", self.viewers.count()),
                detail.into(),
            ),
            (Stage::WaitingForFriend, _) if self.viewers.rows().iter().any(|viewer| viewer.unreachable()) => {
                say(
                    "No direct connection",
                    "Nothing is sent without one. Tailscale keeps trying.",
                )
            }
            (Stage::Connecting | Stage::Paused, Some(Hint::NotFound)) => say(
                "Looking for your friend…",
                "They may not be sharing yet. Cloudy keeps trying.",
            ),
            (Stage::Connecting | Stage::Paused, Some(Hint::NotDirect)) => say(
                "No direct connection yet",
                "Nothing is sent without one. Cloudy keeps trying.",
            ),
            (Stage::Connecting | Stage::Paused, Some(Hint::Number(number))) => {
                let detail = "Read it to your friend, so they know it's you and let you in.";
                (format!("Your number: {number}"), detail.into())
            }
            _ => say(title, detail),
        }
    }

    fn follow_link(&mut self, line: &str) -> Result<(), String> {
        if self.sharing {
            if line == "Online." && self.process.is_none() {
                self.code = Some(setup::direct_invite()?.code());
                self.host(Ipv4Addr::LOCALHOST, PORT, &setup::file(setup::LINK_KEY)?, &[])?;
            }
            self.viewers.follow_link(line);
        } else if line == "Not found." || line == "Lost." {
            self.hint = Some(Hint::NotFound);
        } else if line == "Not direct." {
            self.hint = Some(Hint::NotDirect);
        } else if let Some(number) = line.strip_prefix("Number: ") {
            self.hint = Some(Hint::Number(number.into()));
        } else if let (Some(name), Some(friend)) = (line.strip_prefix("Host: "), &self.friend) {
            friends::introduce(friend, name);
        } else if let Some(port) = line.strip_prefix("Ready: ") {
            self.hint = None;
            // After a new connection, the same cloudy-client continues on the same port.
            if let (None, Ok(port)) = (&self.process, port.parse()) {
                self.view(Ipv4Addr::LOCALHOST, port, &setup::file(setup::LINK_VIDEO)?)?;
            }
        }
        Ok(())
    }

    /// Reads what happened since the last call. Returns a result once the stream ended.
    pub fn update(&mut self) -> Option<Result<(), String>> {
        // Nothing announces the end of a program, and its output can close just before.
        self.context.request_repaint_after(Duration::from_millis(250));
        if let Some(prepared) = &self.prepared {
            let prepared = match prepared.try_recv() {
                Ok(prepared) => prepared,
                Err(TryRecvError::Empty) => return None,
                Err(TryRecvError::Disconnected) => Err("Cloudy could not get ready.".into()),
            };
            self.prepared = None;
            if let Err(error) = prepared.and_then(|prepared| self.prepare(prepared)) {
                return Some(Err(error));
            }
        }
        // Before the lines of cloudy-host, which knows its viewers only by their ports.
        for line in self.link.as_mut().map(Process::lines).unwrap_or_default() {
            if let Err(error) = self.follow_link(&line) {
                return Some(Err(error));
            }
        }
        if let Some(result) = self.link.as_mut().and_then(Process::result) {
            return Some(result); // Its messages are already meant for people.
        }
        for line in self.process.as_mut().map(Process::lines).unwrap_or_default() {
            self.stage = if self.sharing {
                self.viewers.follow(&line, &self.context);
                self.silent |= line.starts_with("Sound: unavailable");
                self.stage.after_host(&line)
            } else {
                self.stage.after_viewer(&line, &mut self.received)
            };
        }
        for (viewer, direct) in self.paths.try_iter() {
            self.viewers.set_direct(viewer, direct);
        }
        for direct in self.path.iter().flat_map(Receiver::try_iter) {
            self.hint = (!direct).then_some(Hint::NotDirect);
        }
        self.viewers.update();
        if self.sharing {
            self.stage = self.stage.with(self.viewers.count());
        }
        if self.stage == Stage::Paused {
            self.screen.clear(); // So the old picture does not flash up when the video returns.
        }
        let result = self.process.as_mut()?.result()?;
        Some(result.map_err(|message| explain(&message)))
    }
}

fn text(path: &Path) -> String {
    path.display().to_string()
}

fn start(
    name: &str,
    arguments: &[String],
    screen: Option<Screen>,
    tap: Option<Sender<String>>,
    context: &egui::Context,
) -> Result<Process, String> {
    let context = context.clone();
    Process::start(name, arguments, screen, tap, move |delay| {
        context.request_repaint_after(delay)
    })
}

/// Says what to do about the failures that people will meet.
fn explain(message: &str) -> String {
    if message.contains("selection cancelled") || message.contains("selection timed out") {
        "You didn't choose a screen, so nothing was shared.".into()
    } else if message.contains("session closed") {
        "Your desktop stopped the sharing.".into()
    } else if message.contains("bind: Address already in use")
        // Windows words the reason in its own language. The address was just found, so it is good.
        || (cfg!(windows) && message.contains("bind: "))
    {
        "Cloudy is already sharing. Stop the other one first.".into()
    } else {
        format!("The stream stopped: {message}")
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn follows_a_host() {
        let mut stage = Stage::Preparing;
        for (line, viewers, expected) in [
            ("Select a screen in the desktop portal.", 0, Stage::ChoosingScreen),
            ("Waiting for a viewer.", 0, Stage::WaitingForFriend),
            ("Viewer joined: 100.64.0.1:4000", 1, Stage::Sharing),
            ("Encoder: h264_vaapi 1920x1080", 1, Stage::Sharing),
            ("Viewer joined: 100.64.0.2:4000", 2, Stage::Sharing),
            ("Viewer left: 100.64.0.1:4000", 1, Stage::Sharing),
            ("Viewer left: 100.64.0.2:4000", 0, Stage::WaitingForFriend),
        ] {
            stage = stage.after_host(line).with(viewers);
            assert_eq!(stage, expected, "{line}");
        }
    }

    #[test]
    fn follows_a_viewer() {
        let (mut stage, mut received) = (Stage::Connecting, Received::default());
        for (line, expected) in [
            ("Listening: 40000", Stage::Connecting),
            (
                "FPS: 0.00 Packets: 0 Observed packet loss: N/A",
                Stage::Connecting,
            ),
            (
                "FPS: 58.00 Packets: 900 Observed packet loss: 0.00%",
                Stage::Watching,
            ),
            (
                "FPS: 0.00 Packets: 900 Observed packet loss: 0.00%",
                Stage::Watching,
            ),
            (
                "FPS: 0.00 Packets: 900 Observed packet loss: 0.00%",
                Stage::Watching,
            ),
            (
                "FPS: 0.00 Packets: 900 Observed packet loss: 0.00%",
                Stage::Paused,
            ),
            (
                "FPS: 2.00 Packets: 904 Observed packet loss: 0.00%",
                Stage::Watching,
            ),
        ] {
            stage = stage.after_viewer(line, &mut received);
            assert_eq!(stage, expected, "{line}");
        }
    }

    #[test]
    fn explains_failures() {
        assert!(explain("bind: Address already in use").contains("already sharing"));
        assert!(explain("screen selection cancelled or denied").contains("didn't choose"));
        assert_eq!(explain("odd"), "The stream stopped: odd");
    }
}
