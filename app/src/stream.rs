//! One stream, from the first click until it stops, and what to say about it meanwhile.
use crate::{
    engine::{Process, value},
    invite::Invite,
    setup::{self, Share},
    video::Screen,
};
use eframe::egui;
use std::{
    sync::mpsc::{Receiver, TryRecvError, channel},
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
            Self::Connecting => (
                "Connecting…",
                "Is your friend sharing? Do you have their PC on Tailscale?",
            ),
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
        } else if line.starts_with("Viewer connected") {
            Self::Sharing
        } else if let Some(age) = value(line, "Feedback age ms: ") {
            // A viewer that left stops answering.
            if age < 3000 {
                Self::Sharing
            } else {
                Self::WaitingForFriend
            }
        } else {
            self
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

pub struct Stream {
    pub stage: Stage,
    pub code: Option<String>,
    pub screen: Screen,
    context: egui::Context,
    prepared: Option<Receiver<Result<Share, String>>>,
    process: Option<Process>,
    received: Received,
}

impl Stream {
    pub fn share(context: &egui::Context, fresh: bool) -> Self {
        let (sender, prepared) = channel();
        let wake = context.clone();
        thread::spawn(move || {
            // If the user already gave up, nobody receives this and nothing starts.
            let _ = sender.send(setup::share(fresh));
            wake.request_repaint();
        });
        Self {
            stage: Stage::Preparing,
            code: None,
            screen: Screen::default(),
            context: context.clone(),
            prepared: Some(prepared),
            process: None,
            received: Received::default(),
        }
    }

    pub fn watch(context: &egui::Context, invite: &Invite) -> Result<Self, String> {
        let key_file = setup::remember(invite)?;
        let screen = Screen::default();
        let mut arguments: Vec<String> = [
            "--pipe-h264",
            &invite.host.to_string(),
            &invite.port.to_string(),
            SECONDS,
            "--connect",
        ]
        .map(String::from)
        .into();
        arguments.extend(["--key-file".into(), key_file.display().to_string()]);
        Ok(Self {
            stage: Stage::Connecting,
            code: None,
            context: context.clone(),
            prepared: None,
            process: Some(start("cloudy-client", &arguments, Some(screen.clone()), context)?),
            screen,
            received: Received::default(),
        })
    }

    fn host(&mut self, share: &Share) -> Result<(), String> {
        let Invite { host, port, .. } = share.invite;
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
        arguments.extend(["--codec", share.codec, "--listen", "--key-file"].map(String::from));
        arguments.push(share.key_file.display().to_string());
        self.process = Some(start("cloudy-host", &arguments, None, &self.context)?);
        self.code = Some(share.invite.code());
        Ok(())
    }

    /// Reads what happened since the last call. Returns a result once the stream ended.
    pub fn update(&mut self) -> Option<Result<(), String>> {
        if let Some(prepared) = &self.prepared {
            let share = match prepared.try_recv() {
                Ok(share) => share,
                Err(TryRecvError::Empty) => return None,
                Err(TryRecvError::Disconnected) => Err("Cloudy could not get ready.".into()),
            };
            self.prepared = None;
            if let Err(error) = share.and_then(|share| self.host(&share)) {
                return Some(Err(error));
            }
        }
        let sharing = self.code.is_some();
        let process = self.process.as_mut()?;
        for line in process.lines() {
            self.stage = if sharing {
                self.stage.after_host(&line)
            } else {
                self.stage.after_viewer(&line, &mut self.received)
            };
        }
        if self.stage == Stage::Paused {
            self.screen.clear(); // So the old picture does not flash up when the video returns.
        }
        let Some(result) = process.result() else {
            // Its output can close just before it ends, and nothing announces the end itself.
            self.context.request_repaint_after(Duration::from_millis(250));
            return None;
        };
        Some(result.map_err(|message| explain(&message)))
    }
}

fn start(
    name: &str,
    arguments: &[String],
    screen: Option<Screen>,
    context: &egui::Context,
) -> Result<Process, String> {
    let context = context.clone();
    Process::start(name, arguments, screen, move |delay| {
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
        for (line, expected) in [
            ("Select a screen in the desktop portal.", Stage::ChoosingScreen),
            ("Waiting for a viewer.", Stage::WaitingForFriend),
            ("Viewer connected.", Stage::Sharing),
            ("Encoder: h264_vaapi 1920x1080", Stage::Sharing),
            (
                "Feedback: 9 RTT us: 8000 Feedback age ms: 240 Rejected feedback: 0",
                Stage::Sharing,
            ),
            (
                "Feedback: 9 RTT us: 8000 Feedback age ms: 3100 Rejected feedback: 0",
                Stage::WaitingForFriend,
            ),
            (
                "Feedback: 1 RTT us: 8000 Feedback age ms: 5 Rejected feedback: 0",
                Stage::Sharing,
            ),
        ] {
            stage = stage.after_host(line);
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
