//! Keeps the window the same shape as the video, so nothing else shows in it.
use eframe::egui::{Context, Vec2, ViewportCommand, vec2};
use std::time::Duration;

/// The longest side of the window when a video starts.
const START: f32 = 960.0;
/// Room for the clouds, the status, and a button while the video pauses.
const SMALLEST: Vec2 = vec2(480.0, 270.0);
/// Seconds without a new size before a resize by the user counts as finished.
const SETTLED: f64 = 0.3;
/// Seconds for the desktop to follow a request. The window can already look right here
/// before the desktop has seen the limits.
const PATIENCE: f64 = 0.5;

pub struct Fit {
    size: Vec2,
    since: f64,
    asked: Option<f64>,
    /// The result of the last request. Asking again would not change it.
    settled: Vec2,
}

impl Fit {
    pub fn new(context: &Context, video: Vec2) -> Self {
        context.send_viewport_cmd(ViewportCommand::Resizable(true));
        let mut fit = Self {
            size: Vec2::ZERO,
            since: 0.0,
            asked: None,
            settled: Vec2::ZERO,
        };
        fit.ask(
            context,
            (video * (START / video.max_elem())).max(Vec2::splat(1.0)),
        );
        fit
    }

    /// Hyprland ignores a new size, but obeys limits. So allow only that size for a moment.
    fn ask(&mut self, context: &Context, size: Vec2) {
        let size = size.round();
        for command in [
            ViewportCommand::MinInnerSize(size),
            ViewportCommand::MaxInnerSize(size),
            ViewportCommand::InnerSize(size),
        ] {
            context.send_viewport_cmd(command);
        }
        self.asked = Some(context.input(|input| input.time));
    }

    /// Call this in every frame while a video shows.
    pub fn follow(&mut self, context: &Context, video: Vec2) {
        let size = context.viewport_rect().size();
        let (time, free) = context.input(|input| {
            let window = input.viewport();
            // Hyprland calls ordinary windows maximized too.
            let maximized =
                window.maximized == Some(true) && std::env::var_os("HYPRLAND_INSTANCE_SIGNATURE").is_none();
            let filled = window.fullscreen == Some(true) || maximized;
            (input.time, !filled)
        });
        if let Some(since) = self.asked {
            if time - since < PATIENCE {
                context.request_repaint_after(Duration::from_millis(50));
                return;
            }
            self.asked = None;
            self.settled = size;
            context.send_viewport_cmd(ViewportCommand::MinInnerSize(SMALLEST));
            context.send_viewport_cmd(ViewportCommand::MaxInnerSize(Vec2::INFINITY));
        }
        if size != self.size {
            (self.size, self.since) = (size, time);
        }
        let wanted = shaped(size, video);
        if free && !close(size, wanted) && !close(size, self.settled) {
            if time - self.since >= SETTLED {
                self.ask(context, wanted);
            } else {
                context.request_repaint_after(Duration::from_millis(50));
            }
        }
    }
}

/// The window with its width kept, unless that makes it too small.
fn shaped(window: Vec2, video: Vec2) -> Vec2 {
    let width = window.x.max(SMALLEST.y * video.x / video.y).max(SMALLEST.x);
    vec2(width, width * video.y / video.x)
}

fn close(a: Vec2, b: Vec2) -> bool {
    (a - b).abs().max_elem() < 1.5
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn follows_the_width_of_the_window() {
        let video = vec2(1920.0, 1080.0);
        assert_eq!(shaped(vec2(1280.0, 1000.0), video), vec2(1280.0, 720.0));
        assert_eq!(shaped(vec2(460.0, 620.0), video), vec2(480.0, 270.0));
        assert!(close(shaped(vec2(960.0, 540.0), video), vec2(960.0, 540.0)));
        let tall = shaped(vec2(480.0, 480.0), vec2(1080.0, 1920.0));
        assert!(close(tall, vec2(480.0, 853.3)));
    }
}
