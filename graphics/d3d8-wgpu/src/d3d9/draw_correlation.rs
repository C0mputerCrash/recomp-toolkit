use super::*;
use std::sync::OnceLock;

struct Window {
    first: u64,
    last: u64,
    limit: u32,
}

impl Window {
    fn parse(first: &str, last: &str, limit: Option<&str>) -> Option<Self> {
        let first = first.parse().ok()?;
        let last = last.parse().ok()?;
        let limit = match limit {
            Some(value) => value.parse().ok()?,
            None => 8192,
        };
        (first <= last && (1..=1_000_000).contains(&limit)).then_some(Self { first, last, limit })
    }

    fn includes(&self, frame: u64) -> bool {
        self.first <= frame && frame <= self.last
    }
}

fn shader_hash(words: &[u32]) -> u64 {
    words
        .iter()
        .flat_map(|word| word.to_le_bytes())
        .fold(0xcbf29ce484222325u64, |hash, byte| {
            (hash ^ u64::from(byte)).wrapping_mul(0x100000001b3)
        })
}

fn window() -> Option<&'static Window> {
    static WINDOW: OnceLock<Option<Window>> = OnceLock::new();
    WINDOW
        .get_or_init(|| {
            if !std::env::var("RECOMP_D3D9_DRAW_CORRELATION").is_ok_and(|v| v == "1") {
                return None;
            }
            let first = std::env::var("RECOMP_D3D9_EFFECT_TRACE_START_FRAME").unwrap_or_default();
            let last = std::env::var("RECOMP_D3D9_EFFECT_TRACE_END_FRAME").unwrap_or_default();
            let limit = std::env::var("RECOMP_D3D9_DRAW_CORRELATION_LIMIT").ok();
            let parsed = Window::parse(&first, &last, limit.as_deref());
            if parsed.is_none() {
                eprintln!(
                    "[d3d9-draw-correlation] disabled: invalid/missing frame window or limit"
                );
            }
            parsed
        })
        .as_ref()
}

pub(super) fn record(device: &D3d9Device, snapshot: &draw::DrawSnapshot) {
    static COUNT: AtomicU32 = AtomicU32::new(0);
    let Some(window) = window() else { return };
    let frame = device.draw.trace_frame();
    if !window.includes(frame) || snapshot.command.primitive_count == 0 {
        return;
    }
    let Ok(seq) = COUNT.fetch_update(Ordering::Relaxed, Ordering::Relaxed, |count| {
        (count < window.limit).then_some(count + 1)
    }) else {
        return;
    };
    let bindings = device.state.bindings();
    let hash = |pixel| {
        let id = device.state.shader(pixel);
        device
            .objects
            .shader(pixel, id)
            .ok()
            .map(|shader| shader_hash(&shader.code))
    };
    eprintln!(
        "[d3d9-draw-correlation] accepted frame={} thread={:?} seq={} vs={} ps={} vs_hash={:016x?} ps_hash={:016x?} textures={:?} rt={} depth={} target_format={} target_size={}x{} target_subresource={:?} primitive={} primitives={} indexed={} viewport={:?} z_enable={} z_write={} z_func={} blend={} src_blend={} dst_blend={} cull={} color_write={}",
        frame,
        std::thread::current().id(),
        seq,
        bindings.vertex_shader,
        bindings.pixel_shader,
        hash(false),
        hash(true),
        bindings.textures,
        device.render_target_id,
        device.depth_target_id,
        snapshot.target.format,
        snapshot.target.width,
        snapshot.target.height,
        snapshot.target.subresource,
        snapshot.command.primitive,
        snapshot.command.primitive_count,
        snapshot.command.indexed,
        device.state.viewport(),
        device.state.render_state(7).unwrap_or(0),
        device.state.render_state(14).unwrap_or(0),
        device.state.render_state(23).unwrap_or(0),
        device.state.render_state(27).unwrap_or(0),
        device.state.render_state(19).unwrap_or(0),
        device.state.render_state(20).unwrap_or(0),
        device.state.render_state(22).unwrap_or(0),
        device.state.render_state(168).unwrap_or(0),
    );
    if seq + 1 == window.limit {
        eprintln!("[d3d9-draw-correlation] limit={}", window.limit);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn window_is_explicit_and_bounded() {
        let w = Window::parse("10", "20", None).unwrap();
        assert_eq!(w.limit, 8192);
        assert!(!w.includes(9));
        assert!(w.includes(10));
        assert!(w.includes(20));
        assert!(!w.includes(21));
        for (start, end, limit) in [
            ("", "1", "1"),
            ("2", "1", "1"),
            ("0", "1", "0"),
            ("0", "1", "1000001"),
        ] {
            assert!(Window::parse(start, end, Some(limit)).is_none());
        }
    }

    #[test]
    fn shader_hash_is_fnv1a_of_little_endian_bytes() {
        assert_eq!(shader_hash(&[]), 0xcbf29ce484222325);
        assert_eq!(shader_hash(&[0x64636261]), 0xfc179f83ee0724dd);
    }
}
