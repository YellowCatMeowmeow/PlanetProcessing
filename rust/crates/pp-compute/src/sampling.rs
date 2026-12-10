use crate::sharpen::Shape;

#[derive(Clone, Copy)]
pub(crate) struct Raster<'a> {
    pub shape: Shape,
    pub pixels: &'a [f32],
}

impl Raster<'_> {
    pub fn contains(self, x: f64, y: f64) -> bool {
        x >= 0.
            && y >= 0.
            && x <= (self.shape.width - 1) as f64
            && y <= (self.shape.height - 1) as f64
    }

    pub fn sample(self, x: f32, y: f32, cubic: bool) -> [f32; 3] {
        let Shape {
            width,
            height,
            channels,
        } = self.shape;
        let x = x.clamp(0., (width - 1) as f32);
        let y = y.clamp(0., (height - 1) as f32);
        let (ix, iy) = (x as usize, y as usize);
        let (fx, fy) = (x - ix as f32, y - iy as f32);
        let (jx, jy) = ((ix + 1).min(width - 1), (iy + 1).min(height - 1));
        let at = |x, y| {
            let start = (y * width + x) * channels;
            &self.pixels[start..start + channels]
        };
        let (a, b, d, e) = (at(ix, iy), at(jx, iy), at(ix, jy), at(jx, jy));
        let mut values = [0.; 3];
        if !cubic {
            for c in 0..channels {
                values[c] = (1. - fy) * ((1. - fx) * a[c] + fx * b[c])
                    + fy * ((1. - fx) * d[c] + fx * e[c]);
            }
        } else if fx == 0. && fy == 0. {
            values[..channels].copy_from_slice(a);
        } else {
            fn weights(t: f32) -> [f32; 4] {
                let t2 = t * t;
                let t3 = t2 * t;
                [
                    -0.5 * t + t2 - 0.5 * t3,
                    1. - 2.5 * t2 + 1.5 * t3,
                    0.5 * t + 2. * t2 - 1.5 * t3,
                    -0.5 * t2 + 0.5 * t3,
                ]
            }
            let (wx, wy) = (weights(fx), weights(fy));
            let xs = [ix.saturating_sub(1), ix, jx, (ix + 2).min(width - 1)];
            for (j, w) in wy.into_iter().enumerate() {
                let y = (iy as isize + j as isize - 1).max(0) as usize;
                let mut line = [0.; 3];
                for (x, w) in xs.into_iter().zip(wx) {
                    let pixel = at(x, y.min(height - 1));
                    for c in 0..channels {
                        line[c] += w * pixel[c];
                    }
                }
                for c in 0..channels {
                    values[c] += w * line[c];
                }
            }
            for c in 0..channels {
                values[c] = values[c].clamp(
                    a[c].min(b[c]).min(d[c]).min(e[c]),
                    a[c].max(b[c]).max(d[c]).max(e[c]),
                );
            }
        }
        values
    }
}
