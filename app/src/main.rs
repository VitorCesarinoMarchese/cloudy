#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]
mod engine;
mod fit;
mod friends;
mod guard;
mod invite;
mod setup;
mod sky;
mod stream;
mod video;
mod viewers;

use eframe::egui::{
    self, Align, Color32, CursorIcon, FontData, FontDefinitions, FontFamily, FontId, IconData, Label, Layout,
    Rect, Response, RichText, Role, Sense, Stroke, StrokeKind, TextEdit, TextureHandle, TextureOptions,
    Theme, ViewportCommand, WidgetInfo, pos2, vec2,
};
use eframe::egui::{ScrollArea, text_selection::CCursorRange};
use fit::Fit;
use friends::{Friend, Friends, Nicknames};
use invite::Invite;
use setup::{Allowed, Connection, Sound};
use sky::{CREAM, INK, Sky};
use std::{sync::Arc, time::Duration};
use stream::Stream;
use video::{Renderer, Screen};
use viewers::Viewers;

const TEAL: Color32 = Color32::from_rgb(18, 92, 104);
const MIST: Color32 = Color32::from_rgb(219, 229, 216);
const MUTED: Color32 = Color32::from_rgb(92, 106, 116);
const BRICK: Color32 = Color32::from_rgb(166, 45, 34);
const TAILSCALE_DOWNLOAD: &str = "https://tailscale.com/download";
const TAILSCALE_MACHINES: &str = "https://login.tailscale.com/admin/machines";

const WINDOW: [f32; 2] = [460.0, 620.0];
/// Points per dither dot.
const DOT: f32 = 2.0;
const SKY_HEIGHT: f32 = 276.0;
/// The room that the controls need below the sky, and the status alone.
const CONTROLS: f32 = 344.0;
const STATUS: f32 = 190.0;
/// Three rows of a list of people. More of them scroll.
const ROWS: f32 = 3.0 * ROW;
const ROW: f32 = 28.0;
const COLUMN: f32 = 404.0;
/// The height of the volume slider over a video, and of the gap below it.
const SOUND: f32 = 28.0;
const GAP: f32 = 10.0;
/// Seconds that the video controls stay after the mouse moved.
const LINGER: f32 = 2.5;
const MARGIN: f32 = 28.0;
/// The pixel font is drawn for multiples of 11.
const BODY: f32 = 16.5;
const LARGE: f32 = 22.0;
const LOGO: f32 = 44.0;

enum Page {
    Home,
    Share {
        stream: Stream,
        copied: bool,
        renaming: Option<Renaming>,
    },
    Join(JoinPage),
    Watch(Stream),
    Settings(SettingsPage),
}

struct JoinPage {
    friends: Friends,
    renaming: Option<Renaming>,
    code: String,
    focus_code: bool,
}

impl JoinPage {
    fn new(context: &egui::Context) -> Self {
        let friends = Friends::load(context);
        Self {
            focus_code: friends.list().is_empty(),
            friends,
            renaming: None,
            code: String::new(),
        }
    }
}

struct SettingsPage {
    connection: Connection,
    /// Who can watch without asking, and whether that was just taken back. Their rows stay, so a
    /// second click never removes someone else.
    allowed: Vec<(Allowed, bool)>,
    nicknames: Nicknames,
}

impl SettingsPage {
    fn new() -> Self {
        Self {
            connection: setup::connection(),
            allowed: setup::allowed()
                .into_iter()
                .map(|friend| (friend, false))
                .collect(),
            nicknames: Nicknames::load(),
        }
    }
}

/// A new nickname that is being typed.
struct Renaming {
    row: usize,
    id: String,
    text: String,
    focus: bool,
}

impl Renaming {
    fn new(row: usize, id: &str, nicknames: &Nicknames) -> Self {
        Self {
            row,
            id: id.into(),
            text: nicknames.get(id).unwrap_or_default().into(),
            focus: true,
        }
    }
}

struct App {
    page: Page,
    /// What friends see.
    name: String,
    connection: Connection,
    sound: Sound,
    error: Option<String>,
    sky: Sky,
    clouds: TextureHandle,
    renderer: Renderer,
    /// Set once the window grew for a video.
    fit: Option<Fit>,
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
            .with_app_id("cloudy")
            .with_icon(icon)
            .with_inner_size(WINDOW)
            .with_resizable(false)
            // It never is transparent. But Hyprland can hand an opaque full-screen window
            // straight to the monitor, and its other windows flickered after that ended.
            .with_transparent(cfg!(target_os = "linux")),
        // Pictures are drawn when they arrive, as in cloudy-client. On Wayland, the compositor
        // paces the window either way.
        glow_options: eframe::egui_glow::GlowConfiguration {
            vsync: false,
            ..Default::default()
        },
        ..Default::default()
    };
    eframe::run_native(
        "Cloudy",
        options,
        Box::new(|cc| {
            style(&cc.egui_ctx);
            let gl = cc.gl.as_ref().ok_or("Cloudy needs OpenGL")?;
            let renderer = Renderer::new(gl)?;
            let sky = Sky::new((WINDOW[0] / DOT) as usize, (SKY_HEIGHT / DOT) as usize);
            let clouds = cc
                .egui_ctx
                .load_texture("clouds", sky.draw(0.0), TextureOptions::NEAREST);
            Ok(Box::new(App {
                page: Page::Home,
                name: setup::own_name(),
                connection: setup::connection(),
                sound: setup::sound(),
                error: None,
                sky,
                clouds,
                renderer,
                fit: None,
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
        style.spacing.item_spacing = vec2(GAP, GAP);
        style.spacing.icon_spacing = 8.0;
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
            stream: Stream::share(ctx, &self.name, fresh),
            copied: false,
            renaming: None,
        };
    }

    fn watch(&mut self, ctx: &egui::Context, friend: &Friend) {
        match Stream::watch(ctx, friend, &self.name) {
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
            self.page = Page::Join(JoinPage::new(ui.ctx()));
        }
        let sound = ui
            .checkbox(&mut self.sound.share, "Share sound too, except voice chat")
            .on_hover_text(
                "Friends hear your games, music and browser. Discord and other call apps stay out.",
            );
        if sound.changed() {
            self.error = setup::save_sound(self.sound).err();
        }
        self.error(ui);
        ui.horizontal(|ui| {
            match self.connection {
                Connection::Direct => {
                    ui.label("Your friend only needs Cloudy.");
                }
                Connection::Tailscale => {
                    ui.label("Needs Tailscale.");
                    web_link(ui, "Get it", TAILSCALE_DOWNLOAD);
                }
            }
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                if ui.link("Settings").clicked() {
                    self.error = None;
                    self.page = Page::Settings(SettingsPage::new());
                }
            });
        });
    }

    fn settings(&mut self, ui: &mut egui::Ui) {
        let Page::Settings(page) = &mut self.page else {
            return;
        };
        name_field(ui, &mut self.name);
        let before = page.connection;
        ui.radio_value(
            &mut page.connection,
            Connection::Direct,
            "Connect with Cloudy alone",
        );
        ui.radio_value(
            &mut page.connection,
            Connection::Tailscale,
            "Connect with Tailscale",
        );
        if page.connection != before {
            self.error = setup::save_connection(page.connection).err();
            self.connection = setup::connection();
        }
        let about = match page.connection {
            Connection::Direct => "Friends need no account. You let each one in once.",
            Connection::Tailscale => "You both need Tailscale, and share your PC there.",
        };
        let text = match &self.error {
            Some(error) => RichText::new(error).color(BRICK),
            None => RichText::new(format!(
                "{about} Each way has its own code. Video never uses a relay."
            )),
        };
        message(ui, 92.0, text);
        ui.label("Can watch without asking:");
        let empty = match page.connection {
            Connection::Direct => "No one yet.",
            Connection::Tailscale => "Everyone who has your code.",
        };
        let count = match page.connection {
            Connection::Direct => page.allowed.len(),
            Connection::Tailscale => 0,
        };
        ui.scope(|ui| {
            rows(ui, count, empty, |ui, row| {
                let (friend, removed) = &mut page.allowed[row];
                if !*removed && ui.link("Remove").clicked() {
                    self.error = setup::forget_allowed(&friend.id).err();
                    *removed = self.error.is_none();
                }
                let name = page.nicknames.get(&friend.id).unwrap_or(&friend.name);
                let name = if name.is_empty() { "A friend" } else { name };
                let text = if *removed {
                    RichText::new(format!("Removed: {name}")).color(MUTED)
                } else {
                    RichText::new(name).color(INK)
                };
                ui.with_layout(Layout::left_to_right(Align::Center), |ui| {
                    ui.add(Label::new(text).truncate());
                });
            });
        });
        ui.add_space(4.0);
        if button(ui, "Back", false, 52.0).clicked() {
            self.error = setup::save_own_name(&self.name).err();
            self.page = Page::Home;
        }
    }

    fn join(&mut self, ui: &mut egui::Ui) {
        let Page::Join(page) = &mut self.page else {
            return;
        };
        page.friends.update();
        let (mut watch, mut back) = (None, false);
        name_field(ui, &mut self.name);
        ui.scope(
            |ui| match friend_list(ui, &mut page.friends, &mut page.renaming) {
                Some(Chosen::Watch(friend)) => watch = Some(Ok(friend)),
                Some(Chosen::Remove(friend)) => self.error = page.friends.remove(&friend).err(),
                None => {}
            },
        );
        ui.horizontal(|ui| {
            ui.label("New friend? Paste their code.");
            if ui.link("Paste").clicked() {
                page.code.clear();
                self.error = None;
                page.focus_code = true;
                ui.ctx().send_viewport_cmd(ViewportCommand::RequestPaste);
            }
        });
        let code = TextEdit::singleline(&mut page.code)
            .margin(egui::Margin::same(8))
            .hint_text("CLOUDY-…")
            .desired_width(f32::INFINITY)
            .show(ui)
            .response
            .response;
        if std::mem::take(&mut page.focus_code) {
            code.request_focus();
        }
        if code.changed() {
            self.error = None;
        }
        let enter = code.lost_focus() && ui.input(|input| input.key_pressed(egui::Key::Enter));
        let text = self.error.as_deref().unwrap_or_default();
        message(ui, 44.0, RichText::new(text).color(BRICK));
        ui.columns(2, |columns| {
            if button(&mut columns[1], "Add & watch", true, 52.0).clicked() || enter {
                let invite = Invite::parse(&page.code).map_err(String::from);
                watch = Some(invite.and_then(|invite| page.friends.add(&invite)));
            }
            if button(&mut columns[0], "Back", false, 52.0).clicked() {
                back = true;
            }
        });
        if back {
            self.error = None;
            self.page = Page::Home;
            return;
        }
        match watch {
            Some(Ok(friend)) => self.watch(ui.ctx(), &friend),
            Some(Err(error)) => self.error = Some(error),
            None => {}
        }
    }

    /// Draws the sky and returns where the controls go. The clouds drift while the window is
    /// in use, and rest otherwise.
    fn sky(&mut self, ui: &egui::Ui) -> Rect {
        let window = ui.max_rect();
        let height = match self.page {
            Page::Watch(_) => window.height() - STATUS,
            Page::Share { .. } | Page::Join(_) | Page::Settings(_) => {
                SKY_HEIGHT.min(window.height() - CONTROLS) - ROWS - 10.0
            }
            _ => SKY_HEIGHT.min(window.height() - CONTROLS),
        }
        .max(60.0);
        let dots = (
            (window.width() / DOT).ceil() as usize,
            (height / DOT).ceil() as usize,
        );
        let (time, focused) = ui.input(|input| (input.time, input.focused));
        let resized = self.sky.size() != dots;
        if resized {
            self.sky = Sky::new(dots.0, dots.1);
        }
        if focused || resized {
            self.clouds
                .set(self.sky.draw(time as f32), TextureOptions::NEAREST);
        }
        if focused {
            ui.ctx().request_repaint_after(Duration::from_millis(200));
        }
        ui.painter().rect_filled(window, 0, CREAM);
        let picture = self.paint_clouds(ui, window.min);
        let logo = window.min + vec2(MARGIN, 20.0);
        ui.painter().text(
            logo,
            egui::Align2::LEFT_TOP,
            "Cloudy",
            FontId::proportional(LOGO),
            CREAM,
        );
        let width = COLUMN.min(window.width() - 2.0 * MARGIN);
        let top = pos2(window.center().x - width / 2.0, picture.max.y + 12.0);
        Rect::from_min_max(top, pos2(top.x + width, window.max.y))
    }

    fn paint_clouds(&self, ui: &egui::Ui, corner: egui::Pos2) -> Rect {
        let (width, height) = self.sky.size();
        let picture = Rect::from_min_size(corner, vec2(width as f32, height as f32) * DOT);
        let whole = Rect::from_min_max(pos2(0.0, 0.0), pos2(1.0, 1.0));
        ui.painter()
            .image(self.clouds.id(), picture, whole, Color32::WHITE);
        picture
    }

    /// Gives a video a window of its own shape, and takes it back afterwards.
    fn fit_window(&mut self, context: &egui::Context) {
        if let Page::Watch(stream) = &self.page {
            if let Some((width, height)) = stream.screen.size() {
                let video = vec2(width as f32, height as f32);
                self.fit
                    .get_or_insert_with(|| Fit::new(context, video))
                    .follow(context, video);
            }
        } else if self.fit.take().is_some() {
            for command in [
                ViewportCommand::Fullscreen(false),
                ViewportCommand::InnerSize(WINDOW.into()),
                // This allows only the current size, which Hyprland has not changed yet.
                ViewportCommand::Resizable(false),
                ViewportCommand::MinInnerSize(WINDOW.into()),
                ViewportCommand::MaxInnerSize(WINDOW.into()),
            ] {
                context.send_viewport_cmd(command);
            }
        }
    }

    /// The video over the whole window. True when the user is done watching.
    fn video(&mut self, ui: &mut egui::Ui, screen: Screen) -> bool {
        let window = ui.max_rect();
        let whole = ui.interact(window, ui.scope_id().with("video"), Sense::CLICK);
        let context = ui.ctx().clone();
        let (fullscreen, by_key) = ui.input(|input| {
            let fullscreen = input.viewport().fullscreen.unwrap_or(false);
            let leave = fullscreen && input.key_pressed(egui::Key::Escape);
            (fullscreen, leave || input.key_pressed(egui::Key::F))
        });
        ui.painter().rect_filled(window, 0, INK); // Seen only if the window has another shape.
        self.renderer.show(ui, window, &screen);
        let mut toggle = by_key || whole.double_clicked();
        let bar = Rect::from_center_size(
            pos2(window.center().x, window.max.y - 50.0),
            vec2(COLUMN.min(window.width() - 32.0), 52.0),
        );
        let bar = bar.with_min_y(bar.min.y - SOUND - GAP);
        let (still, inside, on_bar) = ui.input(|input| {
            let pointer = &input.pointer;
            let on_bar = pointer.hover_pos().is_some_and(|position| bar.contains(position));
            (pointer.time_since_last_movement(), pointer.has_pointer(), on_bar)
        });
        let by_keyboard = context.memory(|memory| memory.focused().is_some())
            || ui.input(|input| input.key_pressed(egui::Key::Tab));
        let mut done = false;
        let mut sound = self.sound;
        if ui.input(|input| input.key_pressed(egui::Key::M)) {
            sound.muted = !sound.muted;
        }
        if (inside && still < LINGER) || on_bar || by_keyboard {
            context.request_repaint_after(Duration::from_secs_f32((LINGER - still).max(0.1)));
            ui.painter().rect_filled(bar.expand(6.0), 0, CREAM); // Visible on any picture.
            ui.scope_builder(egui::UiBuilder::new().max_rect(bar), |ui| {
                volume(ui, &mut sound);
                ui.columns(2, |columns| {
                    let text = if fullscreen { "Window" } else { "Full screen" };
                    toggle |= button(&mut columns[0], text, false, 52.0).clicked();
                    done = button(&mut columns[1], "Stop", true, 52.0).clicked();
                });
            });
        } else if inside {
            context.set_cursor_icon(CursorIcon::None);
        }
        if sound != self.sound {
            self.sound = sound;
            if let Page::Watch(stream) = &mut self.page {
                stream.play(sound);
            }
        }
        if toggle {
            context.send_viewport_cmd(ViewportCommand::Fullscreen(!fullscreen));
        }
        done
    }

    /// Saves the volume for the next time. Losing it is no reason to bother anyone.
    fn keep_volume(&self) {
        if self.sound != setup::sound()
            && let Err(error) = setup::save_sound(self.sound)
        {
            eprintln!("{error}");
        }
    }

    /// Follows the running stream, and returns home when it ends.
    fn update(&mut self, context: &egui::Context) {
        let stream = match &mut self.page {
            Page::Share { stream, .. } | Page::Watch(stream) => stream,
            Page::Home | Page::Join(_) | Page::Settings(_) => return,
        };
        if let Some(result) = stream.update() {
            self.keep_volume();
            self.error = result.err();
            self.page = match self.page {
                Page::Watch(_) => Page::Join(JoinPage::new(context)),
                _ => Page::Home,
            };
        }
    }
}

/// egui's own links ask xdg-settings for the browser, which can name an unrelated program.
/// xdg-open follows the desktop's default.
fn web_link(ui: &mut egui::Ui, text: &str, url: &str) -> egui::Response {
    let link = ui.link(text);
    if link.clicked() && !(cfg!(target_os = "linux") && open_with_desktop(url)) {
        ui.ctx().open_url(egui::OpenUrl::new_tab(url));
    }
    link
}

fn open_with_desktop(url: &str) -> bool {
    use std::process::{Command, Stdio};
    let mut command = Command::new("xdg-open");
    command.arg(url).stdin(Stdio::null()).stdout(Stdio::null());
    let Ok(mut opener) = command.spawn() else {
        return false;
    };
    // It can last as long as the browser, so something has to wait for it.
    std::thread::spawn(move || opener.wait());
    true
}

/// How loud the friend's PC is. The word keeps its width, so the slider never moves.
fn volume(ui: &mut egui::Ui, sound: &mut Sound) {
    let size = vec2(ui.available_width(), SOUND);
    ui.allocate_ui_with_layout(size, Layout::left_to_right(Align::Center), |ui| {
        ui.set_min_height(SOUND);
        let text = if sound.muted { "Unmute" } else { "Mute" };
        ui.allocate_ui_with_layout(vec2(70.0, SOUND), Layout::left_to_right(Align::Center), |ui| {
            ui.set_min_width(70.0);
            if ui.link(text).clicked() {
                sound.muted = !sound.muted;
            }
        });
        ui.spacing_mut().slider_width = ui.available_width() - 12.0;
        let slider = egui::Slider::new(&mut sound.volume, 0..=100)
            .show_value(false)
            .trailing_fill(true);
        if ui.add(slider).on_hover_text("Volume").changed() {
            sound.muted = false;
        }
    });
}

fn name_field(ui: &mut egui::Ui, name: &mut String) {
    ui.horizontal(|ui| {
        ui.label("Your name");
        TextEdit::singleline(name)
            .char_limit(setup::NAME_LETTERS)
            .hint_text("What friends see")
            .desired_width(f32::INFINITY)
            .show(ui);
    });
}

fn status(ui: &mut egui::Ui, stream: &mut Stream) {
    let (title, detail) = stream.text();
    let asking = stream.viewers.asking().is_some();
    let color = if stream.stage.live() || asking { TEAL } else { INK };
    ui.allocate_ui(vec2(ui.available_width(), 28.0), |ui| {
        ui.set_min_height(28.0);
        ui.add(Label::new(RichText::new(title).size(LARGE).color(color)).truncate());
    });
    // The question takes the place of the second line, which is empty otherwise.
    ui.allocate_ui(vec2(ui.available_width(), 44.0), |ui| {
        ui.set_min_height(44.0);
        ui.spacing_mut().item_spacing.y = 0.0;
        ui.add(Label::new(detail).wrap());
        if asking {
            ui.horizontal(|ui| {
                if ui.link("Let them in").clicked() {
                    stream.answer(true);
                }
                ui.add_space(12.0);
                if ui.link("Decline").clicked() {
                    stream.answer(false);
                }
            });
        }
    });
}

/// A list of people, of fixed height.
fn rows(ui: &mut egui::Ui, count: usize, empty: &str, mut row: impl FnMut(&mut egui::Ui, usize)) {
    ui.spacing_mut().item_spacing.y = 0.0;
    ScrollArea::vertical()
        .max_height(ROWS)
        .min_scrolled_height(ROWS)
        .auto_shrink(false)
        .show(ui, |ui| {
            if count == 0 {
                ui.label(RichText::new(empty).color(MUTED));
            }
            for index in 0..count {
                let size = vec2(ui.available_width(), ROW);
                ui.push_id(index, |ui| {
                    ui.allocate_ui_with_layout(size, Layout::right_to_left(Align::Center), |ui| {
                        ui.set_min_height(ROW);
                        ui.add_space(12.0); // The scroll bar appears here.
                        row(ui, index);
                    });
                });
            }
        });
}

/// The field for a new nickname. Returns the name once it was entered or clicked away from. With
/// remove, a link sets it instead.
fn rename_field(
    ui: &mut egui::Ui,
    renaming: &mut Option<Renaming>,
    remove: Option<&mut bool>,
) -> Option<Renaming> {
    let edit = renaming.as_mut()?;
    // Save takes the place of the link that opened this, so a double click is harmless.
    let save = ui.link("Save").clicked();
    let mut keep = false;
    if let Some(remove) = remove {
        ui.add_space(6.0);
        let link = ui.link("Remove");
        *remove = link.clicked();
        // The press takes the focus from the field, but must not end the renaming yet.
        keep = link.is_pointer_button_down_on();
    }
    let mut output = TextEdit::singleline(&mut edit.text)
        .char_limit(setup::NAME_LETTERS)
        .hint_text("Nickname")
        .desired_width(f32::INFINITY)
        .show(ui);
    let field = output.response.response;
    if std::mem::take(&mut edit.focus) {
        field.request_focus();
        // Typing replaces the old name.
        let all = CCursorRange::select_all(&output.galley);
        output.state.cursor.set_char_range(Some(all));
        output.state.store(ui.ctx(), field.id);
    }
    if ui.input(|input| input.key_pressed(egui::Key::Escape)) {
        *renaming = None;
        return None;
    }
    // Taken here, because the same click can start to rename another row.
    if save || (field.lost_focus() && !keep) {
        renaming.take()
    } else {
        None
    }
}

fn is_renaming(renaming: &Option<Renaming>, row: usize, id: &str) -> bool {
    renaming
        .as_ref()
        .is_some_and(|edit| edit.row == row && edit.id == id)
}

fn finish_renaming(nicknames: &mut Nicknames, finished: Option<Renaming>) {
    if let Some(Renaming { id, text, .. }) = finished {
        // The name is used either way. Only the next start would miss it.
        if let Err(error) = nicknames.set(id, &text) {
            eprintln!("{error}");
        }
    }
}

/// Who is watching. Names can be changed in place. Returns the one to remove, if single ones can be.
fn viewer_list(
    ui: &mut egui::Ui,
    viewers: &mut Viewers,
    renaming: &mut Option<Renaming>,
    can_remove: bool,
) -> Option<String> {
    let (mut finished, mut removed) = (None, None);
    rows(ui, viewers.rows().len(), "No one is watching yet.", |ui, row| {
        let viewer = &viewers.rows()[row];
        if viewer.id().is_some_and(|id| is_renaming(renaming, row, id)) {
            let mut remove = false;
            finished = rename_field(ui, renaming, can_remove.then_some(&mut remove)).or(finished.take());
            if remove {
                removed = viewer.id().map(String::from);
                (*renaming, finished) = (None, None);
            }
            return;
        }
        if let Some(id) = viewer.id()
            && ui
                .link(if can_remove { "Edit" } else { "Rename" })
                .on_hover_text("Only you see this name. Clear it to get the original back.")
                .clicked()
        {
            *renaming = Some(Renaming::new(row, id, &viewers.nicknames));
        }
        ui.with_layout(Layout::left_to_right(Align::Center), |ui| {
            let (dot, _) = ui.allocate_exact_size(vec2(8.0, 8.0), Sense::hover());
            let name = viewers.name(viewer);
            let (color, text) = if viewer.unreachable() {
                (MUTED, format!("Not direct: {name}"))
            } else if viewer.here {
                ui.painter().rect_filled(dot, 0, TEAL);
                (INK, name)
            } else {
                (MUTED, format!("Left: {name}"))
            };
            let label = ui.add(Label::new(RichText::new(text).color(color)).truncate());
            if let Some(full) = viewer.full_name() {
                label.on_hover_text(full);
            }
        });
    });
    finish_renaming(&mut viewers.nicknames, finished);
    removed
}

enum Chosen {
    Watch(Friend),
    Remove(Friend),
}

/// The saved friends. Removing one takes two clicks, because it needs their code to undo.
fn friend_list(ui: &mut egui::Ui, friends: &mut Friends, renaming: &mut Option<Renaming>) -> Option<Chosen> {
    let (mut finished, mut chosen) = (None, None);
    rows(
        ui,
        friends.list().len(),
        "Your friends will be listed here.",
        |ui, row| {
            let friend = &friends.list()[row];
            let id = friend.id();
            if is_renaming(renaming, row, &id) {
                let mut remove = false;
                finished = rename_field(ui, renaming, Some(&mut remove)).or(finished.take());
                if remove {
                    chosen = Some(Chosen::Remove(friend.clone()));
                    (*renaming, finished) = (None, None);
                }
                return;
            }
            if ui.link("Edit").clicked() {
                *renaming = Some(Renaming::new(row, &id, &friends.nicknames));
            }
            ui.add_space(6.0);
            let watch = ui.link("Watch").clicked();
            ui.with_layout(Layout::left_to_right(Align::Center), |ui| {
                let name = Label::new(RichText::new(friends.name(friend)).color(INK))
                    .truncate()
                    .sense(Sense::click());
                let name = ui
                    .add(name)
                    .on_hover_text(friend.full_name())
                    .on_hover_cursor(CursorIcon::PointingHand);
                if watch || name.clicked() {
                    chosen = Some(Chosen::Watch(friend.clone()));
                }
            });
        },
    );
    finish_renaming(&mut friends.nicknames, finished);
    chosen
}

impl eframe::App for App {
    fn logic(&mut self, context: &egui::Context, _frame: &mut eframe::Frame) {
        self.update(context);
        self.fit_window(context);
    }

    fn clear_color(&self, _: &egui::Visuals) -> [f32; 4] {
        INK.to_normalized_gamma_f32()
    }

    fn on_exit(&mut self, gl: Option<&eframe::glow::Context>) {
        if let Some(gl) = gl {
            self.renderer.destroy(gl);
        }
    }

    fn ui(&mut self, ui: &mut egui::Ui, _frame: &mut eframe::Frame) {
        if let Page::Watch(stream) = &self.page
            && stream.screen.size().is_some()
        {
            let screen = stream.screen.clone();
            if self.video(ui, screen) {
                self.keep_volume();
                self.page = Page::Home;
                self.fit_window(ui.ctx());
            }
            return;
        }
        let controls = self.sky(ui);
        ui.scope_builder(egui::UiBuilder::new().max_rect(controls), |ui| {
            let (mut back, mut fresh) = (false, false);
            match &mut self.page {
                Page::Home => self.home(ui),
                Page::Join(_) => self.join(ui),
                Page::Settings(_) => self.settings(ui),
                Page::Watch(stream) => {
                    status(ui, stream);
                    ui.add_space(6.0);
                    back = button(ui, "Stop watching", false, 52.0).clicked();
                }
                Page::Share {
                    stream,
                    copied,
                    renaming,
                } => {
                    status(ui, stream);
                    let can_remove = stream.can_remove();
                    let removed = ui.scope(|ui| viewer_list(ui, &mut stream.viewers, renaming, can_remove));
                    if let Some(id) = removed.inner {
                        stream.remove(&id);
                    }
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
                    let tailscale = self.connection == Connection::Tailscale;
                    let about = if tailscale {
                        "Keep the code private. Anyone who has it can watch."
                    } else {
                        "Send the code to friends only. You let each one in once."
                    };
                    message(ui, 44.0, RichText::new(about));
                    ui.horizontal(|ui| {
                        if tailscale {
                            web_link(ui, "Add a friend", TAILSCALE_MACHINES)
                                .on_hover_text("Share this PC with them on Tailscale, once.");
                            ui.add_space(12.0);
                        }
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
