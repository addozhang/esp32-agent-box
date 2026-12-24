use std::sync::OnceLock;

use ab_glyph::{point, Font, FontRef, PxScale, ScaleFont};
use base64::engine::general_purpose::STANDARD as BASE64_STANDARD;
use base64::Engine;
use tracing::{info, warn};

const FONT_PATHS: &[&str] = &[
    "/System/Library/Fonts/STHeiti Medium.ttc",
    "/System/Library/Fonts/Hiragino Sans GB.ttc",
    "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
];

const BITMAP_H: usize = 16;
const MAX_BITMAP_W: usize = 640;

static FONT_BYTES: OnceLock<Option<Vec<u8>>> = OnceLock::new();

fn load_font() -> Option<FontRef<'static>> {
    let bytes = FONT_BYTES.get_or_init(|| {
        for path in FONT_PATHS {
            if let Ok(data) = std::fs::read(path) {
                if FontRef::try_from_slice_and_index(&data, 0).is_ok() {
                    info!("Loaded CJK font for title bitmaps: {}", path);
                    return Some(data);
                }
            }
        }
        warn!("No system CJK font found; non-ASCII titles will fall back to ASCII");
        None
    });
    FontRef::try_from_slice_and_index(bytes.as_ref()?, 0).ok()
}

/// Renders a non-ASCII title into an MSB-first row-major 1-bit monochrome bitmap.
/// Returns `Some((width, height, base64_bytes))` when `text` contains non-ASCII chars.
pub fn render_title_mono1(text: &str) -> Option<(u16, u16, String)> {
    let trimmed = text.trim();
    if trimmed.is_empty() || trimmed.is_ascii() {
        return None;
    }

    let font = load_font()?;
    let scale = PxScale::from(15.0);
    let scaled = font.as_scaled(scale);

    // First pass: lay out glyphs and measure bounding width.
    let mut glyphs = Vec::new();
    let mut caret_x: f32 = 0.0;
    let baseline_y: f32 = scaled.ascent().clamp(11.0, 14.0);
    let mut prev_id = None;

    for ch in trimmed.chars() {
        let gid = font.glyph_id(ch);
        if let Some(prev) = prev_id {
            caret_x += scaled.kern(prev, gid);
        }
        let adv = scaled.h_advance(gid);
        if caret_x + adv > MAX_BITMAP_W as f32 {
            break;
        }
        glyphs.push(gid.with_scale_and_position(scale, point(caret_x, baseline_y)));
        caret_x += adv;
        prev_id = Some(gid);
    }

    let w = (caret_x.ceil() as usize).clamp(1, MAX_BITMAP_W);
    let h = BITMAP_H;
    let stride = (w + 7) / 8;
    let mut buf = vec![0u8; stride * h];

    let mut max_x_drawn: usize = 0;
    for glyph in glyphs {
        if let Some(outlined) = font.outline_glyph(glyph) {
            let bounds = outlined.px_bounds();
            outlined.draw(|gx, gy, cov| {
                if cov < 0.35 {
                    return;
                }
                let px = bounds.min.x as isize + gx as isize;
                let py = bounds.min.y as isize + gy as isize;
                if px >= 0 && px < w as isize && py >= 0 && py < h as isize {
                    let ux = px as usize;
                    let uy = py as usize;
                    buf[uy * stride + (ux >> 3)] |= 0x80 >> (ux & 7);
                    if ux + 1 > max_x_drawn {
                        max_x_drawn = ux + 1;
                    }
                }
            });
        }
    }

    if max_x_drawn == 0 {
        return None;
    }

    let b64 = BASE64_STANDARD.encode(&buf);
    Some((w as u16, h as u16, b64))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_ascii_returns_none() {
        assert!(render_title_mono1("ESP32 Board Info").is_none());
    }

    #[test]
    fn test_cjk_title_rasterizes() {
        let res = render_title_mono1("ESP32 自动旋转调试");
        let (w, h, b64) = res.expect("expected system CJK font to rasterize title");
        assert!(w > 40 && w <= MAX_BITMAP_W as u16);
        assert_eq!(h, BITMAP_H as u16);
        let decoded = BASE64_STANDARD.decode(b64).unwrap();
        let stride = ((w as usize) + 7) / 8;
        assert_eq!(decoded.len(), stride * h as usize);
        let lit_bytes = decoded.iter().filter(|&&b| b != 0).count();
        assert!(lit_bytes > 10, "expected lit pixels in CJK bitmap");
    }
}
