//! Runs the C++ programs that capture, send, receive and show the video.
use crate::video::Screen;
use std::{
    io::{BufRead, BufReader, Read, Write},
    path::PathBuf,
    process::{Child, ChildStdin, Command, Stdio},
    sync::{
        Arc, Mutex,
        mpsc::{Receiver, Sender, channel},
    },
    thread,
    time::Duration,
};

/// The programs sit next to this one. CLOUDY_BIN points elsewhere during development.
pub fn program(name: &str) -> Result<PathBuf, String> {
    let directory = match std::env::var_os("CLOUDY_BIN") {
        Some(path) => PathBuf::from(path),
        None => std::env::current_exe()
            .ok()
            .and_then(|path| path.parent().map(Into::into))
            .ok_or("Cloudy can't find its own folder.")?,
    };
    let path = directory.join(format!("{name}{}", std::env::consts::EXE_SUFFIX));
    if path.is_file() {
        Ok(path)
    } else {
        Err(format!(
            "Cloudy is missing a file: {}. Install it again.",
            path.display()
        ))
    }
}

/// A command that opens no console window on Windows.
pub fn quiet(program: impl AsRef<std::ffi::OsStr>) -> Command {
    #[allow(unused_mut)]
    let mut command = Command::new(program);
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        command.creation_flags(CREATE_NO_WINDOW);
    }
    command
}

/// Writes lines to a program's standard input. That closes when this app ends, however that
/// happens, and the program then stops.
#[derive(Clone)]
pub struct Speaker(Arc<Mutex<ChildStdin>>);

impl Speaker {
    pub fn tell(&self, line: &str) {
        if let Ok(mut input) = self.0.lock() {
            let _ = writeln!(input, "{line}"); // If the program ended, that is noticed elsewhere.
        }
    }
}

/// A running program. Dropping it stops the program, and with it the stream.
pub struct Process {
    child: Child,
    speaker: Speaker,
    lines: Receiver<String>,
    last_line: String,
}

impl Process {
    /// wake runs on another thread after each line and when the program ends. With a screen,
    /// standard output carries pictures for it, and the lines come from standard error. With a tap,
    /// that gets a copy of each line.
    pub fn start(
        name: &str,
        arguments: &[String],
        screen: Option<Screen>,
        tap: Option<Sender<String>>,
        wake: impl Fn(Duration) + Clone + Send + 'static,
    ) -> Result<Self, String> {
        let mut child = quiet(program(name)?)
            .args(arguments)
            .arg("--stop-on-eof")
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .map_err(|error| format!("{name} did not start: {error}"))?;
        let (sender, lines) = channel();
        let input = child.stdin.take().expect("stdin is piped");
        let output = child.stdout.take().expect("stdout is piped");
        let errors = child.stderr.take().expect("stderr is piped");
        match screen {
            Some(screen) => {
                let wake = wake.clone();
                thread::spawn(move || screen.follow(output, wake));
            }
            None => forward(output, sender.clone(), tap, wake.clone()),
        }
        forward(errors, sender, None, wake);
        Ok(Self {
            child,
            speaker: Speaker(Arc::new(Mutex::new(input))),
            lines,
            last_line: String::new(),
        })
    }

    pub fn speaker(&self) -> &Speaker {
        &self.speaker
    }

    /// Lines printed since the last call, without waiting.
    pub fn lines(&mut self) -> Vec<String> {
        let lines: Vec<_> = self.lines.try_iter().collect();
        if std::env::var_os("CLOUDY_LOG").is_some() {
            lines.iter().for_each(|line| eprintln!("{line}"));
        }
        // The video encoder logs here too, and never the reason for stopping.
        if let Some(line) = lines
            .iter()
            .rfind(|line| !line.starts_with('[') && !line.is_empty())
        {
            self.last_line.clone_from(line);
        }
        lines
    }

    /// Once the program ended: nothing if it went well, otherwise its last message.
    pub fn result(&mut self) -> Option<Result<(), String>> {
        let status = self.child.try_wait().ok()??;
        // Its last lines may still be on their way from the other threads.
        while let Ok(line) = self.lines.recv() {
            if !line.starts_with('[') && !line.is_empty() {
                self.last_line = line;
            }
        }
        Some(if status.success() {
            Ok(())
        } else {
            Err(self.last_line.clone())
        })
    }
}

impl Drop for Process {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

fn forward(
    stream: impl Read + Send + 'static,
    sender: Sender<String>,
    tap: Option<Sender<String>>,
    wake: impl Fn(Duration) + Send + 'static,
) {
    thread::spawn(move || {
        for line in BufReader::new(stream).split(b'\n').map_while(Result::ok) {
            let line = String::from_utf8_lossy(&line).trim_end().to_owned();
            if let Some(tap) = &tap {
                let _ = tap.send(line.clone());
            }
            if sender.send(line).is_err() {
                return;
            }
            wake(Duration::ZERO);
        }
        drop(sender);
        wake(Duration::ZERO);
    });
}

/// The number after a label in a status line, such as `Packets: 12`.
pub fn value(line: &str, label: &str) -> Option<u64> {
    let rest = line.split_once(label)?.1.trim_start();
    let digits = rest.find(|c: char| !c.is_ascii_digit()).unwrap_or(rest.len());
    rest[..digits].parse().ok()
}

/// The fastest encoder that works here, found by encoding one picture with each.
pub fn best_codec() -> Result<&'static str, String> {
    let host = program("cloudy-host")?;
    for codec in ["nvidia", "vaapi", "software"] {
        // The picture goes to this machine's discard port, where nothing listens.
        let works = quiet(&host)
            .args([
                "--h264-synthetic",
                "127.0.0.1",
                "9",
                "1",
                "30",
                "--size",
                "1280x720",
            ])
            .args(["--adaptive", "4000", "--codec", codec])
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .status()
            .is_ok_and(|status| status.success());
        if works {
            return Ok(codec);
        }
    }
    Err("Cloudy can't encode video on this computer.".into())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_status_lines() {
        let line = "FPS: 59.83 Packets: 6073 Observed packet loss: 0.10%";
        assert_eq!(value(line, "Packets: "), Some(6073));
        assert_eq!(value(line, "Sessions: "), None);
        assert_eq!(
            value("Feedback age ms: 12 Rejected", "Feedback age ms: "),
            Some(12)
        );
        assert_eq!(value("Packets: N/A", "Packets: "), None);
    }
}
