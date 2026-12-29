#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]
mod engine;
mod invite;
mod setup;
mod stream;

use eframe::egui::{
    self, Align, Button, Color32, FontId, Label, Layout, RichText, TextEdit, Vec2, ViewportCommand, vec2,
};
use invite::Invite;
use stream::{Stage, Stream};

const ACCENT: Color32 = Color32::from_rgb(37, 99, 235);
const GOOD: Color32 = Color32::from_rgb(34, 160, 90);
const BAD: Color32 = Color32::from_rgb(210, 70, 60);
const TAILSCALE_DOWNLOAD: &str = "https://tailscale.com/download";
const TAILSCALE_MACHINES: &str = "https://login.tailscale.com/admin/machines";

enum Page {
    Home,
    Share { stream: Stream, copied: bool },
    Join,
    Watch(Stream),
}

struct App {
    page: Page,
    code: String,
    focus_code: bool,
    error: Option<String>,
}

fn main() -> eframe::Result {
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_app_id("larp")
            .with_inner_size([440.0, 460.0])
            .with_resizable(false),
        ..Default::default()
    };
    eframe::run_native(
        "LARP",
        options,
        Box::new(|cc| {
            cc.egui_ctx.all_styles_mut(|style| {
                style.spacing.item_spacing = vec2(10.0, 10.0);
                style.spacing.button_padding = vec2(14.0, 8.0);
                let text = style.visuals.widgets.inactive.fg_stroke.color;
                style.visuals.widgets.noninteractive.fg_stroke.color = text;
                for font in style.text_styles.values_mut() {
                    *font = FontId::new(font.size * 1.2, font.family.clone());
                }
            });
            Ok(Box::new(App {
                page: Page::Home,
                code: setup::remembered()
                    .map(|invite| invite.code())
                    .unwrap_or_default(),
                focus_code: false,
                error: None,
            }))
        }),
    )
}

fn primary(text: &str) -> Button<'_> {
    Button::new(RichText::new(text).color(Color32::WHITE).strong()).fill(ACCENT)
}

/// A line of fixed height, so that a changing message never moves what is below it.
fn message(ui: &mut egui::Ui, height: f32, text: RichText) {
    ui.allocate_ui_with_layout(
        vec2(ui.available_width(), height),
        Layout::top_down(Align::Min),
        |ui| {
            ui.set_min_height(height);
            ui.add(Label::new(text).wrap());
        },
    );
}

impl App {
    fn share(&mut self, ctx: &egui::Context, fresh: bool) {
        self.page = Page::Home; // Stops the running stream before the next one needs its port.
        self.error = None;
        self.page = Page::Share {
            stream: Stream::share(ctx, fresh),
            copied: false,
        };
    }

    fn watch(&mut self, ctx: &egui::Context) {
        let started = Invite::parse(&self.code)
            .map_err(String::from)
            .and_then(|invite| Stream::watch(ctx, &invite));
        match started {
            Ok(stream) => {
                self.error = None;
                self.page = Page::Watch(stream);
            }
            Err(error) => self.error = Some(error),
        }
    }

    fn error(&self, ui: &mut egui::Ui) {
        let text = self.error.as_deref().unwrap_or_default();
        message(ui, 66.0, RichText::new(text).color(BAD));
    }

    fn home(&mut self, ui: &mut egui::Ui) {
        ui.label("Share your screen with a friend, or watch theirs.");
        ui.add_space(12.0);
        let size = vec2(ui.available_width(), 64.0);
        if ui.add_sized(size, primary("Share my screen")).clicked() {
            self.share(ui.ctx(), false);
        }
        if ui.add_sized(size, Button::new("Watch a friend")).clicked() {
            self.error = None;
            self.focus_code = true;
            self.page = Page::Join;
        }
        ui.add_space(8.0);
        self.error(ui);
        ui.horizontal(|ui| {
            ui.label("You both need Tailscale.");
            ui.hyperlink_to("Get it", TAILSCALE_DOWNLOAD);
        });
    }

    fn join(&mut self, ui: &mut egui::Ui) {
        ui.label("Paste the code your friend sent you.");
        let code = ui.add(
            TextEdit::multiline(&mut self.code)
                .desired_rows(3)
                .desired_width(f32::INFINITY)
                .hint_text("LARP-…"),
        );
        if std::mem::take(&mut self.focus_code) {
            code.request_focus();
        }
        if code.changed() {
            self.error = None;
        }
        if ui.button("Paste").clicked() {
            self.code.clear();
            code.request_focus();
            ui.ctx().send_viewport_cmd(ViewportCommand::RequestPaste);
        }
        self.error(ui);
        let size = vec2(ui.available_width(), 48.0);
        let enter = code.has_focus() && ui.input(|input| input.key_pressed(egui::Key::Enter));
        if ui.add_sized(size, primary("Watch")).clicked() || enter {
            self.watch(ui.ctx());
        }
        if ui.add_sized(size, Button::new("Back")).clicked() {
            self.error = None;
            self.page = Page::Home;
        }
    }

    /// Follows the running stream, and returns home when it ends.
    fn update(&mut self) {
        let stream = match &mut self.page {
            Page::Share { stream, .. } | Page::Watch(stream) => stream,
            Page::Home | Page::Join => return,
        };
        if let Some(result) = stream.update() {
            self.error = result.err();
            self.page = match self.page {
                Page::Watch(_) => Page::Join,
                _ => Page::Home,
            };
        }
    }
}

fn status(ui: &mut egui::Ui, stage: Stage) {
    let (title, detail) = stage.text();
    let color = if stage.live() {
        GOOD
    } else {
        ui.visuals().strong_text_color()
    };
    message(ui, 30.0, RichText::new(title).size(20.0).strong().color(color));
    message(ui, 44.0, RichText::new(detail));
}

fn stop(ui: &mut egui::Ui, text: &str) -> bool {
    ui.add_sized(vec2(ui.available_width(), 48.0), Button::new(text))
        .clicked()
}

impl eframe::App for App {
    fn logic(&mut self, _ctx: &egui::Context, _frame: &mut eframe::Frame) {
        self.update();
    }

    fn ui(&mut self, ui: &mut egui::Ui, _frame: &mut eframe::Frame) {
        let frame = egui::Frame::central_panel(ui.style()).inner_margin(24);
        egui::CentralPanel::default().frame(frame).show(ui, |ui| {
            ui.label(RichText::new("LARP").size(30.0).strong());
            let (mut back, mut fresh) = (false, false);
            match &mut self.page {
                Page::Home => self.home(ui),
                Page::Join => self.join(ui),
                Page::Watch(stream) => {
                    status(ui, stream.stage);
                    ui.add_space(12.0);
                    back = stop(ui, "Stop watching");
                }
                Page::Share { stream, copied } => {
                    status(ui, stream.stage);
                    let code = stream.code.clone();
                    let size = Vec2::new(ui.available_width(), 48.0);
                    ui.add_enabled_ui(code.is_some(), |ui| {
                        let text = if *copied { "Code copied" } else { "Copy code" };
                        if ui.add_sized(size, primary(text)).clicked() {
                            ui.ctx().copy_text(code.unwrap_or_default());
                            *copied = true;
                        }
                    });
                    message(
                        ui,
                        66.0,
                        RichText::new(
                            "Send it to your friend privately. Anyone with the code who can \
                             reach this PC on Tailscale can watch.",
                        ),
                    );
                    back = stop(ui, "Stop sharing");
                    ui.horizontal(|ui| {
                        ui.label("New friend?");
                        ui.hyperlink_to("Share this PC on Tailscale", TAILSCALE_MACHINES);
                    });
                    fresh = ui
                        .add_enabled(stream.code.is_some(), Button::new("Make a new code"))
                        .on_hover_text("The old code stops working for everyone.")
                        .clicked();
                }
            }
            if back {
                self.page = Page::Home;
            } else if fresh {
                self.share(ui.ctx(), true);
            }
        });
    }
}
