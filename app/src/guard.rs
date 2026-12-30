//! Keeps the screen off Tailscale's relays. Tailscale itself uses one whenever it finds no direct
//! path, so cloudy-host sends to a viewer only while this says that the path is direct.
use crate::{engine::Speaker, setup, viewers::address_after};
use eframe::egui;
use std::{
    collections::BTreeMap,
    net::{Ipv4Addr, SocketAddrV4},
    sync::mpsc::{Receiver, RecvTimeoutError, Sender},
    thread,
    time::{Duration, Instant},
};

const PERIOD: Duration = Duration::from_secs(1);

/// Follows the lines of cloudy-host until it ends. This has its own thread because a hidden window
/// may not be drawn for a long time.
pub fn follow_host(
    lines: Receiver<String>,
    host: Speaker,
    report: Sender<(SocketAddrV4, bool)>,
    context: egui::Context,
) {
    thread::spawn(move || {
        let mut viewers = BTreeMap::<SocketAddrV4, Option<bool>>::new();
        let mut checked = Instant::now();
        loop {
            let line = if viewers.is_empty() {
                lines.recv().map_err(|_| RecvTimeoutError::Disconnected)
            } else {
                lines.recv_timeout(PERIOD)
            };
            match line {
                Ok(line) => note(&mut viewers, &line),
                Err(RecvTimeoutError::Timeout) => {}
                Err(RecvTimeoutError::Disconnected) => return,
            }
            let new = viewers.values().any(Option::is_none);
            if viewers.is_empty() || (!new && checked.elapsed() < PERIOD) {
                continue;
            }
            checked = Instant::now();
            for (viewer, direct) in changes(&mut viewers, &setup::direct_addresses()) {
                host.tell(&format!("{} {viewer}", if direct { "allow" } else { "block" }));
                let _ = report.send((viewer, direct)); // The window may show something else by now.
                context.request_repaint();
            }
        }
    });
}

fn note(viewers: &mut BTreeMap<SocketAddrV4, Option<bool>>, line: &str) {
    if let Some(viewer) = address_after(line, "Viewer joined: ") {
        viewers.insert(viewer, None);
    } else if let Some(viewer) = address_after(line, "Viewer left: ") {
        viewers.remove(&viewer);
    }
}

fn changes(
    viewers: &mut BTreeMap<SocketAddrV4, Option<bool>>,
    direct: &[Ipv4Addr],
) -> Vec<(SocketAddrV4, bool)> {
    let mut changed = Vec::new();
    for (viewer, before) in viewers {
        let now = direct.contains(viewer.ip());
        if before.replace(now) != Some(now) {
            changed.push((*viewer, now));
        }
    }
    changed
}

/// Says whether the path to a friend's PC is direct, until it is.
pub fn follow_path(host: Ipv4Addr, report: Sender<bool>, context: egui::Context) {
    thread::spawn(move || {
        thread::sleep(Duration::from_secs(4)); // Finding a direct path takes a moment.
        loop {
            let direct = setup::direct_addresses().contains(&host);
            if report.send(direct).is_err() || direct {
                return;
            }
            context.request_repaint();
            thread::sleep(2 * PERIOD);
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn allows_only_direct_viewers() {
        let [near, far]: [SocketAddrV4; 2] =
            ["100.64.0.1:1", "100.64.0.2:1"].map(|text| text.parse().unwrap());
        let mut viewers = BTreeMap::new();
        for line in [
            "Viewer joined: 100.64.0.1:1",
            "Viewer joined: 100.64.0.2:1",
            "Feedback: 1",
        ] {
            note(&mut viewers, line);
        }
        assert_eq!(changes(&mut viewers, &[*near.ip()]), [(near, true), (far, false)]);
        assert_eq!(changes(&mut viewers, &[*near.ip()]), []);
        // Tailscale lost the direct path, or did not answer.
        assert_eq!(changes(&mut viewers, &[]), [(near, false)]);
        note(&mut viewers, "Viewer left: 100.64.0.1:1");
        assert_eq!(changes(&mut viewers, &[*far.ip()]), [(far, true)]);
    }
}
