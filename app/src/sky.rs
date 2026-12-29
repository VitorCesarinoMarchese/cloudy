//! Draws the clouds behind the controls. Each cloud is a pile of lit balls, and an ordered
//! dither turns the light into dots of one light ink on a dark ground.
use eframe::egui::{Color32, ColorImage};

pub const INK: Color32 = Color32::from_rgb(5, 11, 32);
pub const CREAM: Color32 = Color32::from_rgb(250, 247, 226);
const SHADE: [f32; 3] = [92.0, 146.0, 150.0]; // Dots in the shadows are teal.

const BAYER: [[u8; 4]; 4] = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]];

struct Puff {
    x: f32,
    y: f32,
    radius: f32,
    /// How much light reaches the cloud it belongs to.
    light: f32,
    /// Cells per second.
    speed: f32,
}

/// A small fixed random sequence, so that the sky looks the same on every start.
struct Random(u32);

impl Random {
    fn next(&mut self, low: f32, high: f32) -> f32 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 17;
        self.0 ^= self.0 << 5;
        low + (high - low) * (self.0 >> 8) as f32 / (1 << 24) as f32
    }
}

pub struct Sky {
    width: usize,
    height: usize,
    puffs: Vec<Puff>,
}

impl Sky {
    pub fn size(&self) -> (usize, usize) {
        (self.width, self.height)
    }

    /// The bottom rows are solid cream, so the sky joins a cream panel below it.
    pub fn new(width: usize, height: usize) -> Self {
        let (w, h) = (width as f32, height as f32);
        // A wide sky needs more puffs to fill the same clouds.
        let crowd = (w / h / 1.67).clamp(1.0, 4.0);
        let mut random = Random(0x1a2b_3c4d);
        let mut puffs = Vec::new();
        // Each cloud: centre, half width, height, light, speed, number of puffs.
        let mut cloud = |cx: f32, base: f32, half: f32, rise: f32, light: f32, speed: f32, count: usize| {
            let mut pile: Vec<Puff> = (0..(count as f32 * crowd) as usize)
                .map(|_| {
                    let across = random.next(-1.0, 1.0);
                    let top = rise * (1.0 - across * across).sqrt();
                    let up = random.next(0.0, 1.0).sqrt() * top;
                    let radius = rise * random.next(0.12, 0.27) * (1.25 - 0.6 * up / rise);
                    Puff {
                        x: cx + across * half,
                        y: base - up,
                        radius,
                        light,
                        speed,
                    }
                })
                .collect();
            pile.sort_by(|a, b| a.y.total_cmp(&b.y)); // Lower puffs are nearer.
            puffs.extend(pile);
        };
        cloud(w * 0.10, h * 0.62, w * 0.30, h * 0.26, 0.42, 0.35, 34);
        cloud(w * 0.80, h * 0.95, w * 0.30, h * 0.80, 0.80, 0.6, 70);
        cloud(w * 0.22, h * 1.08, w * 0.42, h * 0.52, 1.0, 1.0, 60);
        cloud(w * 0.72, h * 1.12, w * 0.40, h * 0.40, 1.0, 1.0, 46);
        cloud(w * 1.15, h * 1.10, w * 0.30, h * 0.46, 1.0, 1.0, 40);
        Self { width, height, puffs }
    }

    pub fn draw(&self, seconds: f32) -> ColorImage {
        let (w, h) = (self.width as f32, self.height as f32);
        // Clear sky: nearly black at the top, a little haze lower down.
        let mut light: Vec<f32> = (0..self.width * self.height)
            .map(|i| 0.02 + 0.16 * ((i / self.width) as f32 / h).powi(2))
            .collect();
        for puff in &self.puffs {
            // Wrap around well outside the picture.
            let span = w * 1.7;
            let x = (puff.x + seconds * puff.speed + w * 0.35).rem_euclid(span) - w * 0.35;
            let r = puff.radius;
            let rows = (puff.y - r).max(0.0) as usize..((puff.y + r).max(0.0) as usize + 1).min(self.height);
            for row in rows {
                let columns = (x - r).max(0.0) as usize..((x + r).max(0.0) as usize + 1).min(self.width);
                for column in columns {
                    let (dx, dy) = ((column as f32 - x) / r, (row as f32 - puff.y) / r);
                    let inside = 1.0 - dx * dx - dy * dy;
                    if inside <= 0.0 {
                        continue;
                    }
                    // Sunlight from the upper left.
                    let facing = (-0.45 * dx - 0.72 * dy + 0.53 * inside.sqrt()).max(0.0);
                    let value = puff.light * (0.14 + 0.94 * facing);
                    let edge = (inside * 5.0).min(1.0);
                    let cell = &mut light[row * self.width + column];
                    *cell += (value - *cell) * edge;
                }
            }
        }
        let mut image = ColorImage::filled([self.width, self.height], INK);
        for (i, pixel) in image.pixels_mut().iter_mut().enumerate() {
            let (column, row) = (i % self.width, i / self.width);
            // Fades into the panel over the last quarter.
            let depth = ((row as f32 + 1.0) / h - 0.72).max(0.0) / 0.26;
            let value = light[i] + (1.05 - light[i]) * depth.min(1.0).powf(1.6);
            if value > (f32::from(BAYER[row % 4][column % 4]) + 0.5) / 16.0 {
                let warmth = ((value - 0.25) / 0.4).clamp(0.0, 1.0);
                let mix = |shade: f32, cream: u8| (shade + (f32::from(cream) - shade) * warmth) as u8;
                *pixel = Color32::from_rgb(
                    mix(SHADE[0], CREAM.r()),
                    mix(SHADE[1], CREAM.g()),
                    mix(SHADE[2], CREAM.b()),
                );
            }
        }
        image
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ends_in_solid_cream_at_any_time() {
        let sky = Sky::new(220, 120);
        for seconds in [0.0, 60.0, 100_000.0] {
            let image = sky.draw(seconds);
            assert!(image.pixels()[..220].contains(&INK));
            assert!(image.pixels()[220 * 119..].iter().all(|pixel| *pixel == CREAM));
        }
    }
}
