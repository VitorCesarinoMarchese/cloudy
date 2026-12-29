#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]
mod engine;
mod invite;
mod setup;
mod sky;
mod stream;

use eframe::egui::{
    self, Align, Color32, CursorIcon, FontData, FontDefinitions, FontFamily, FontId, IconData, Label, Layout,
    Rect, Response, RichText, Role, Sense, Stroke, StrokeKind, TextEdit, TextureHandle, TextureOptions,
    Theme, ViewportCommand, WidgetInfo, pos2, vec2,
};
use eframe::egui::{ScrollArea, text::LayoutJob};
use invite::Invite;
use sky::{CREAM, INK, Sky};
use std::{sync::Arc, time::Duration};
use stream::{Stage, Stream};

const TEAL: Color32 = Color32::from_rgb(18, 92, 104);
const MIST: Color32 = Color32::from_rgb(219, 229, 216);
const BRICK: Color32 = Color32::from_rgb(166, 45, 34);
const TAILSCALE_DOWNLOAD: &str = "https://tailscale.com/download";
const TAILSCALE_MACHINES: &str = "https://login.tailscale.com/admin/machines";

const WINDOW: [f32; 2] = [460.0, 620.0];
/// Points per dither dot.
const DOT: f32 = 2.0;
const SKY_HEIGHT: f32 = 276.0;
const CODE_HEIGHT: f32 = 88.0;
const MARGIN: f32 = 28.0;
/// The pixel font is drawn for multiples of 11.
const BODY: f32 = 16.5;
const LARGE: f32 = 22.0;
const LOGO: f32 = 66.0;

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
    sky: Sky,
    clouds: TextureHandle,
}

fn main() -> eframe::Result {
    let icon = Sky::new(64, 64).draw(0.0);
    let icon = IconData {
        rgba: icon.as_raw().to_vec(),
        width: 64,
        height: 64,
    };
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_app_id("larp")
            .with_icon(icon)
            .with_inner_size(WINDOW)
            .with_resizable(false),
        ..Default::default()
    };
    eframe::run_native(
        "LARP",
        options,
        Box::new(|cc| {
            style(&cc.egui_ctx);
            let sky = Sky::new((WINDOW[0] / DOT) as usize, (SKY_HEIGHT / DOT) as usize);
            let clouds = cc
                .egui_ctx
                .load_texture("clouds", sky.draw(0.0), TextureOptions::NEAREST);
            Ok(Box::new(App {
                page: Page::Home,
                code: setup::remembered()
                    .map(|invite| invite.code())
                    .unwrap_or_default(),
                focus_code: false,
                error: None,
                sky,
                clouds,
            }))
        }),
    )
}

fn style(context: &egui::Context) {
    let mut fonts = FontDefinitions::default();
    let font = FontData::from_static(include_bytes!("../assets/DepartureMono-Regular.otf"));
    fonts.font_data.insert("departure".into(), Arc::new(font));
    for family in [FontFamily::Proportional, FontFamily::Monospace] {
        fonts
            .families
            .entry(family)
            .or_default()
            .insert(0, "departure".into());
    }
    context.set_fonts(fonts);
    context.set_theme(Theme::Light); // The clouds are the theme.
    context.all_styles_mut(|style| {
        style.spacing.item_spacing = vec2(10.0, 10.0);
        for font in style.text_styles.values_mut() {
            *font = FontId::proportional(BODY);
        }
        let visuals = &mut style.visuals;
        visuals.override_text_color = Some(INK);
        visuals.panel_fill = CREAM;
        visuals.hyperlink_color = TEAL;
        visuals.extreme_bg_color = Color32::from_rgb(255, 254, 246);
        visuals.selection.bg_fill = Color32::from_rgb(168, 205, 200);
        visuals.selection.stroke = Stroke::new(2.0, TEAL);
        for widget in [
            &mut visuals.widgets.inactive,
            &mut visuals.widgets.hovered,
            &mut visuals.widgets.active,
        ] {
            widget.corner_radius = 0.into();
            widget.bg_stroke = Stroke::new(2.0, INK);
            widget.expansion = 0.0;
        }
    });
}

/// A square button. Its size and text never move, whatever its state.
fn button(ui: &mut egui::Ui, text: &str, primary: bool, height: f32) -> Response {
    let (rect, response) = ui.allocate_exact_size(vec2(ui.available_width(), height), Sense::click());
    let enabled = ui.is_enabled();
    response.widget_info(|| WidgetInfo::labeled(Role::Button, enabled, text));
    let pressed = response.is_pointer_button_down_on();
    let (fill, color) = match (primary, response.hovered(), pressed) {
        (true, _, true) | (false, _, true) => (TEAL, CREAM),
        (true, true, _) => (Color32::from_rgb(20, 48, 74), CREAM),
        (true, false, _) => (INK, CREAM),
        (false, true, _) => (MIST, INK),
        (false, false, _) => (CREAM, INK),
    };
    let painter = ui.painter();
    painter.rect(rect, 0, fill, Stroke::new(2.0, INK), StrokeKind::Inside);
    if response.has_focus() {
        painter.rect_stroke(rect.shrink(5.0), 0, Stroke::new(2.0, color), StrokeKind::Inside);
    }
    painter.text(
        rect.center(),
        egui::Align2::CENTER_CENTER,
        text,
        FontId::proportional(LARGE),
        color,
    );
    response.on_hover_cursor(CursorIcon::PointingHand)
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
        message(ui, 44.0, RichText::new(text).color(BRICK));
    }

    fn home(&mut self, ui: &mut egui::Ui) {
        ui.label("Share your screen with a friend, or watch theirs.");
        ui.add_space(6.0);
        if button(ui, "Share my screen", true, 64.0).clicked() {
            self.share(ui.ctx(), false);
        }
        if button(ui, "Watch a friend", false, 64.0).clicked() {
            self.error = None;
            self.focus_code = true;
            self.page = Page::Join;
        }
        ui.add_space(4.0);
        self.error(ui);
        ui.horizontal(|ui| {
            ui.label("You both need Tailscale.");
            ui.hyperlink_to("Get it", TAILSCALE_DOWNLOAD);
        });
    }

    fn join(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            ui.label("Paste your friend's code.");
            if ui.link("Paste").clicked() {
                self.code.clear();
                self.error = None;
                self.focus_code = true;
                ui.ctx().send_viewport_cmd(ViewportCommand::RequestPaste);
            }
        });
        // Codes contain dashes, and breaking lines there would change the number of lines.
        let mut layout = |ui: &egui::Ui, text: &dyn egui::TextBuffer, width: f32| {
            let mut job = LayoutJob::simple(text.as_str().into(), FontId::proportional(BODY), INK, width);
            job.wrap.break_anywhere = true;
            ui.fonts_mut(|fonts| fonts.layout_job(job))
        };
        let code = ScrollArea::vertical()
            .max_height(CODE_HEIGHT)
            .min_scrolled_height(CODE_HEIGHT)
            .auto_shrink(false)
            .show(ui, |ui| {
                let field = TextEdit::multiline(&mut self.code)
                    .desired_rows(3)
                    .margin(egui::Margin::same(10))
                    .layouter(&mut layout)
                    .hint_text("LARP-…");
                ui.add_sized(vec2(ui.available_width(), CODE_HEIGHT), field)
            })
            .inner;
        if std::mem::take(&mut self.focus_code) {
            code.request_focus();
        }
        if code.changed() {
            self.error = None;
        }
        self.error(ui);
        let enter = code.has_focus() && ui.input(|input| input.key_pressed(egui::Key::Enter));
        if button(ui, "Watch", true, 52.0).clicked() || enter {
            self.watch(ui.ctx());
        }
        if button(ui, "Back", false, 52.0).clicked() {
            self.error = None;
            self.page = Page::Home;
        }
    }

    /// The clouds drift while the window is in use, and rest otherwise.
    fn sky(&mut self, ui: &egui::Ui) {
        let (time, focused) = ui.input(|input| (input.time, input.focused));
        if focused {
            self.clouds
                .set(self.sky.draw(time as f32), TextureOptions::NEAREST);
            ui.ctx().request_repaint_after(Duration::from_millis(200));
        }
        let origin = ui.max_rect().min;
        let picture = Rect::from_min_size(origin, vec2(WINDOW[0], SKY_HEIGHT));
        let whole = Rect::from_min_max(pos2(0.0, 0.0), pos2(1.0, 1.0));
        ui.painter()
            .image(self.clouds.id(), picture, whole, Color32::WHITE);
        let logo = origin + vec2(MARGIN, 20.0);
        ui.painter().text(
            logo,
            egui::Align2::LEFT_TOP,
            "LARP",
            FontId::proportional(LOGO),
            CREAM,
        );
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
    let color = if stage.live() { TEAL } else { INK };
    message(ui, 28.0, RichText::new(title).size(LARGE).color(color));
    message(ui, 44.0, RichText::new(detail));
}

impl eframe::App for App {
    fn logic(&mut self, _ctx: &egui::Context, _frame: &mut eframe::Frame) {
        self.update();
    }

    fn ui(&mut self, ui: &mut egui::Ui, _frame: &mut eframe::Frame) {
        self.sky(ui);
        let content = ui
            .max_rect()
            .shrink2(vec2(MARGIN, 0.0))
            .with_min_y(ui.max_rect().min.y + SKY_HEIGHT + 12.0);
        ui.painter().rect_filled(
            ui.max_rect().with_min_y(ui.max_rect().min.y + SKY_HEIGHT),
            0,
            CREAM,
        );
        ui.scope_builder(egui::UiBuilder::new().max_rect(content), |ui| {
            let (mut back, mut fresh) = (false, false);
            match &mut self.page {
                Page::Home => self.home(ui),
                Page::Join => self.join(ui),
                Page::Watch(stream) => {
                    status(ui, stream.stage);
                    ui.add_space(6.0);
                    back = button(ui, "Stop watching", false, 52.0).clicked();
                }
                Page::Share { stream, copied } => {
                    status(ui, stream.stage);
                    let code = stream.code.clone();
                    ui.add_enabled_ui(code.is_some(), |ui| {
                        let text = if *copied { "Code copied" } else { "Copy code" };
                        if button(ui, text, true, 52.0).clicked() {
                            ui.ctx().copy_text(code.unwrap_or_default());
                            *copied = true;
                        }
                    });
                    back = button(ui, "Stop sharing", false, 52.0).clicked();
                    ui.add_space(4.0);
                    message(
                        ui,
                        44.0,
                        RichText::new("Keep the code private. Anyone who has it can watch."),
                    );
                    ui.horizontal(|ui| {
                        ui.hyperlink_to("Add a friend", TAILSCALE_MACHINES)
                            .on_hover_text("Share this PC with them on Tailscale, once.");
                        ui.add_space(12.0);
                        fresh = ui
                            .add_enabled(stream.code.is_some(), egui::Link::new("Make a new code"))
                            .on_hover_text("The old code stops working for everyone.")
                            .clicked();
                    });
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
