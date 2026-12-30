//! Receives decoded pictures from cloudy-client and draws them with the GPU.
#![allow(unsafe_code)] // Every OpenGL call is unsafe. This is the only module that needs it.
use eframe::{
    egui::{self, Rect, vec2},
    egui_glow::{CallbackFn, ShaderVersion},
    glow::{self, HasContext},
};
use std::{
    io::{ErrorKind, Read},
    sync::{Arc, Mutex, MutexGuard, PoisonError},
    time::{Duration, Instant},
};

const MAGIC: u32 = 0x4c56_4944; // LVID
const LIMIT: (u32, u32) = (1920, 1080);
/// A picture drawn this long after it arrived had to wait for a screen refresh.
const LATE: Duration = Duration::from_millis(8);
const LATE_IN_A_ROW: u32 = 10;
/// Longer than one picture lasts at 60 FPS.
const PAUSE: Duration = Duration::from_millis(20);

/// The three planes of an I420 picture, one after another.
#[derive(Default)]
struct Picture {
    width: u32,
    height: u32,
    planes: Vec<u8>,
    arrived: Option<Instant>,
}

impl Picture {
    /// Reads the next picture into this one. False at the end of the stream.
    fn read(&mut self, stream: &mut impl Read) -> std::io::Result<bool> {
        let mut header = [0; 16];
        match stream.read_exact(&mut header) {
            Err(error) if error.kind() == ErrorKind::UnexpectedEof => return Ok(false),
            result => result?,
        }
        let field = |i: usize| u32::from_be_bytes([header[i], header[i + 1], header[i + 2], header[i + 3]]);
        let (width, height, size) = (field(4), field(8), field(12));
        let whole = width > 0 && height > 0 && width % 2 == 0 && height % 2 == 0;
        if field(0) != MAGIC
            || !whole
            || width > LIMIT.0
            || height > LIMIT.1
            || size != width * height / 2 * 3
        {
            return Err(ErrorKind::InvalidData.into());
        }
        (self.width, self.height) = (width, height);
        self.planes.resize(size as usize, 0);
        stream.read_exact(&mut self.planes)?;
        self.arrived = Some(Instant::now());
        Ok(true)
    }
}

#[derive(Default)]
struct Slot {
    /// The newest picture, until it is drawn.
    next: Option<Picture>,
    /// Memory for a later picture.
    spare: Option<Picture>,
    size: Option<(u32, u32)>,
    late: u32,
}

impl Slot {
    /// When a stream and a screen both run at 60 Hz, one missed refresh makes every later
    /// picture wait for the next one. Leaving out one redraw gets back in step.
    fn delay(&mut self) -> Duration {
        if self.late < LATE_IN_A_ROW {
            return Duration::ZERO;
        }
        self.late = 0;
        PAUSE
    }

    fn drew(&mut self, picture: Picture, waited: Duration) {
        self.late = if waited > LATE { self.late + 1 } else { 0 };
        self.spare = Some(picture);
    }
}

/// Holds the newest picture between the thread that reads and the one that draws.
#[derive(Clone, Default)]
pub struct Screen(Arc<Mutex<Slot>>);

impl Screen {
    fn slot(&self) -> MutexGuard<'_, Slot> {
        self.0.lock().unwrap_or_else(PoisonError::into_inner)
    }

    /// Runs until the stream ends. wake is called after each picture, with how long to wait
    /// before drawing it.
    pub fn follow(&self, mut stream: impl Read, wake: impl Fn(Duration)) {
        loop {
            let mut picture = self.slot().spare.take().unwrap_or_default();
            if !matches!(picture.read(&mut stream), Ok(true)) {
                return;
            }
            let delay = {
                let mut slot = self.slot();
                slot.size = Some((picture.width, picture.height));
                // An undrawn picture is late now. Keep only its memory.
                if let Some(late) = slot.next.replace(picture) {
                    slot.spare = Some(late);
                }
                slot.delay()
            };
            wake(delay);
        }
    }

    /// The size of the current picture, once there is one.
    pub fn size(&self) -> Option<(u32, u32)> {
        self.slot().size
    }

    /// Hides the current picture until another arrives.
    pub fn clear(&self) {
        let mut slot = self.slot();
        slot.size = None;
        slot.next = None;
    }
}

/// The OpenGL objects that draw pictures.
#[derive(Clone)]
pub struct Renderer(Arc<Mutex<Objects>>);

struct Objects {
    program: glow::Program,
    vertices: glow::VertexArray,
    textures: [glow::Texture; 3],
    size: (u32, u32),
}

const VERTEX: &str = "
out vec2 at;
void main() {
    vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1);
    at = vec2(corner.x, 1.0 - corner.y);
    gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
}";

// BT.601 with limited range, which is what the encoder writes.
const FRAGMENT: &str = "
precision highp float;
uniform sampler2D plane_y;
uniform sampler2D plane_u;
uniform sampler2D plane_v;
in vec2 at;
out vec4 color;
void main() {
    float y = 1.164384 * (texture(plane_y, at).r - 0.062745);
    float u = texture(plane_u, at).r - 0.501961;
    float v = texture(plane_v, at).r - 0.501961;
    color = vec4(y + 1.596027 * v, y - 0.391762 * u - 0.812968 * v, y + 2.017232 * u, 1.0);
}";

impl Renderer {
    pub fn new(gl: &glow::Context) -> Result<Self, String> {
        let version = ShaderVersion::get(gl).version_declaration();
        // SAFETY: eframe made this context current, and each object is used only with it.
        unsafe {
            let program = gl.create_program()?;
            for (kind, source) in [(glow::VERTEX_SHADER, VERTEX), (glow::FRAGMENT_SHADER, FRAGMENT)] {
                let shader = gl.create_shader(kind)?;
                gl.shader_source(shader, &format!("{version}\n{source}"));
                gl.compile_shader(shader);
                if !gl.get_shader_compile_status(shader) {
                    return Err(gl.get_shader_info_log(shader));
                }
                gl.attach_shader(program, shader);
                gl.delete_shader(shader); // Freed together with the program.
            }
            gl.link_program(program);
            if !gl.get_program_link_status(program) {
                return Err(gl.get_program_info_log(program));
            }
            gl.use_program(Some(program));
            for (unit, name) in (0..).zip(["plane_y", "plane_u", "plane_v"]) {
                gl.uniform_1_i32(gl.get_uniform_location(program, name).as_ref(), unit);
            }
            gl.use_program(None);
            let textures = [gl.create_texture()?, gl.create_texture()?, gl.create_texture()?];
            let vertices = gl.create_vertex_array()?;
            Ok(Self(Arc::new(Mutex::new(Objects {
                program,
                vertices,
                textures,
                size: (0, 0),
            }))))
        }
    }

    /// Draws the picture in the middle of area, as large as fits.
    pub fn show(&self, ui: &egui::Ui, area: Rect, screen: &Screen) {
        let Some((width, height)) = screen.size() else {
            return;
        };
        let (width, height) = (width as f32, height as f32);
        let scale = (area.width() / width).min(area.height() / height);
        let rect = Rect::from_center_size(area.center(), vec2(width, height) * scale);
        let (objects, screen) = (self.0.clone(), screen.clone());
        ui.painter().add(egui::PaintCallback {
            rect,
            callback: Arc::new(CallbackFn::new(move |_, painter| {
                let mut objects = objects.lock().unwrap_or_else(PoisonError::into_inner);
                let next = screen.slot().next.take();
                objects.draw(painter.gl(), next.as_ref());
                if let Some(picture) = next {
                    let waited = picture
                        .arrived
                        .map_or(Duration::ZERO, |arrived| arrived.elapsed());
                    screen.slot().drew(picture, waited);
                }
            })),
        });
    }

    pub fn destroy(&self, gl: &glow::Context) {
        let objects = self.0.lock().unwrap_or_else(PoisonError::into_inner);
        // SAFETY: the app is closing, so nothing draws with these again.
        unsafe {
            for texture in objects.textures {
                gl.delete_texture(texture);
            }
            gl.delete_vertex_array(objects.vertices);
            gl.delete_program(objects.program);
        }
    }
}

impl Objects {
    fn draw(&mut self, gl: &glow::Context, picture: Option<&Picture>) {
        // SAFETY: egui calls this with its context current, and restores its own state after.
        // Picture::read made planes exactly as long as the uploads below read.
        unsafe {
            let bind = |unit: u32, texture| {
                gl.active_texture(glow::TEXTURE0 + unit);
                gl.bind_texture(glow::TEXTURE_2D, Some(texture));
            };
            for (unit, texture) in (0..).zip(self.textures) {
                bind(unit, texture);
            }
            if let Some(picture) = picture {
                self.upload(gl, picture);
            }
            gl.disable(glow::BLEND);
            gl.use_program(Some(self.program));
            gl.bind_vertex_array(Some(self.vertices));
            gl.draw_arrays(glow::TRIANGLE_STRIP, 0, 4);
            gl.bind_vertex_array(None);
            gl.active_texture(glow::TEXTURE0);
        }
    }

    /// Needs the three textures bound to the first three units.
    unsafe fn upload(&mut self, gl: &glow::Context, picture: &Picture) {
        let resized = self.size != (picture.width, picture.height);
        self.size = (picture.width, picture.height);
        let luma = (picture.width * picture.height) as usize;
        let (y, chroma) = picture.planes.split_at(luma);
        let (u, v) = chroma.split_at(luma / 4);
        // SAFETY: the caller guarantees the context, and each slice holds width x height bytes.
        unsafe {
            gl.pixel_store_i32(glow::UNPACK_ALIGNMENT, 1);
            for (unit, (plane, shrink)) in (0..).zip([(y, 1), (u, 2), (v, 2)]) {
                let (width, height) = ((picture.width / shrink) as i32, (picture.height / shrink) as i32);
                gl.active_texture(glow::TEXTURE0 + unit);
                let data = glow::PixelUnpackData::Slice(Some(plane));
                let (target, red, bytes) = (glow::TEXTURE_2D, glow::RED, glow::UNSIGNED_BYTE);
                if resized {
                    for (parameter, value) in [
                        (glow::TEXTURE_MIN_FILTER, glow::LINEAR),
                        (glow::TEXTURE_MAG_FILTER, glow::LINEAR),
                        (glow::TEXTURE_WRAP_S, glow::CLAMP_TO_EDGE),
                        (glow::TEXTURE_WRAP_T, glow::CLAMP_TO_EDGE),
                    ] {
                        gl.tex_parameter_i32(target, parameter, value as i32);
                    }
                    gl.tex_image_2d(target, 0, glow::R8 as i32, width, height, 0, red, bytes, data);
                } else {
                    gl.tex_sub_image_2d(target, 0, 0, 0, width, height, red, bytes, data);
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;

    fn piped(width: u32, height: u32, value: u8) -> Vec<u8> {
        let size = width * height / 2 * 3;
        let mut bytes: Vec<u8> = [MAGIC, width, height, size]
            .iter()
            .flat_map(|n| n.to_be_bytes())
            .collect();
        bytes.resize(16 + size as usize, value);
        bytes
    }

    #[test]
    fn keeps_only_the_newest_picture() {
        let (screen, wakes) = (Screen::default(), Cell::new(0));
        let stream = [piped(4, 2, 1), piped(8, 4, 2), piped(2, 2, 3)].concat();
        screen.follow(&stream[..], |_| wakes.set(wakes.get() + 1));
        assert_eq!((wakes.get(), screen.size()), (3, Some((2, 2))));
        assert_eq!(screen.slot().next.as_ref().unwrap().planes, [3; 6]);
        screen.clear();
        assert!(screen.size().is_none() && screen.slot().next.is_none());
    }

    #[test]
    fn leaves_out_one_redraw_after_repeated_delays() {
        let mut slot = Slot::default();
        for _ in 1..LATE_IN_A_ROW {
            slot.drew(Picture::default(), LATE * 2);
            assert_eq!(slot.delay(), Duration::ZERO);
        }
        slot.drew(Picture::default(), Duration::ZERO); // In time, so the count starts again.
        for _ in 0..LATE_IN_A_ROW {
            assert_eq!(slot.delay(), Duration::ZERO);
            slot.drew(Picture::default(), LATE * 2);
        }
        assert_eq!((slot.delay(), slot.delay()), (PAUSE, Duration::ZERO));
    }

    #[test]
    fn stops_at_damaged_or_cut_off_pictures() {
        let mut wrong_size = piped(4, 2, 0);
        wrong_size[15] += 1;
        let mut cut_off = piped(4, 2, 0);
        cut_off.pop();
        for bytes in [
            vec![],
            vec![0; 64],
            wrong_size,
            cut_off,
            piped(1922, 2, 0),
            piped(0, 2, 0),
            piped(3, 2, 0),
        ] {
            let screen = Screen::default();
            screen.follow(&bytes[..], |_| panic!("showed a damaged picture"));
            assert!(screen.size().is_none());
        }
    }
}
