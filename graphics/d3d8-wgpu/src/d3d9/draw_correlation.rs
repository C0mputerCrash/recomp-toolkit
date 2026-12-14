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

fn reserve(window: &Window, frame: u64, primitive_count: u32, count: &AtomicU32) -> Option<u32> {
    if !window.includes(frame) || primitive_count == 0 {
        return None;
    }
    count
        .fetch_update(Ordering::Relaxed, Ordering::Relaxed, |n| {
            (n < window.limit).then_some(n + 1)
        })
        .ok()
}

pub(super) fn record_gl(device: &D3d9Device, trace: &crate::bridge::D3d9GlDrawTrace) {
    static COUNT: AtomicU32 = AtomicU32::new(0);
    let Some(window) = window() else { return };
    let frame = device.draw.trace_frame();
    let Some(seq) = reserve(window, frame, trace.primitives, &COUNT) else {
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
    let state = |id| device.state.render_state(id).unwrap_or(0);
    eprintln!(
        "[d3d9-gl-draw-correlation] frame={} thread={:?} seq={} vs={} ps={} vs_hash={:016x?} ps_hash={:016x?} textures={:?} rt={} depth={} fbo={} color_object={} depth_object={} color_resource={} color_face={} color_level={} depth_format={} resolved_textures={:?} target_format={} target_size={}x{} primitive={} primitives={} indexed={} inline={} viewport={:?} z_enable={} z_write={} z_func={} blend={} src_blend={} dst_blend={} cull={} color_write={} alpha_enable={} alpha_func={} alpha_ref={} sampled=0x{:04x} bound=0x{:04x} unbound=0x{:04x} program={} result={:?} session={} geometry={} may_have_submitted={} gl_error=0x{:x}",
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
        trace.framebuffer,
        trace.color_object,
        trace.depth_object,
        trace.color_resource,
        trace.color_face,
        trace.color_level,
        trace.depth_format,
        trace.resolved_textures,
        trace.format,
        trace.width,
        trace.height,
        trace.primitive,
        trace.primitives,
        trace.indexed,
        trace.inline_geometry,
        device.state.viewport(),
        state(7),
        state(14),
        state(23),
        state(27),
        state(19),
        state(20),
        state(22),
        state(168),
        state(15),
        state(25),
        state(24),
        trace.sampled,
        trace.bound,
        trace.unbound,
        trace.program,
        trace.result,
        trace.session,
        trace.geometry,
        trace.may_have_submitted,
        trace.gl_error,
    );
    if seq + 1 == window.limit {
        eprintln!("[d3d9-gl-draw-correlation] limit={}", window.limit);
    }
}

pub(super) fn record(device: &D3d9Device, snapshot: &draw::DrawSnapshot) {
    static COUNT: AtomicU32 = AtomicU32::new(0);
    let Some(window) = window() else { return };
    let frame = device.draw.trace_frame();
    let Some(seq) = reserve(window, frame, snapshot.command.primitive_count, &COUNT) else {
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
    fn external_present_clock_and_bounded_draw_reservation() {
        let mut device = new_d3d9_device();
        let w = Window::parse("2", "3", Some("2")).unwrap();
        let count = AtomicU32::new(0);
        assert_eq!(device.draw.trace_frame(), 0);
        assert_eq!(reserve(&w, device.draw.trace_frame(), 1, &count), None);
        d3d9_note_gl_present(&mut device);
        assert_eq!(device.draw.trace_frame(), 1);
        assert_eq!(reserve(&w, device.draw.trace_frame(), 1, &count), None);
        d3d9_note_gl_present(&mut device);
        assert_eq!(reserve(&w, device.draw.trace_frame(), 0, &count), None);
        assert_eq!(reserve(&w, device.draw.trace_frame(), 3, &count), Some(0));
        d3d9_note_gl_present(&mut device);
        assert_eq!(reserve(&w, device.draw.trace_frame(), 1, &count), Some(1));
        assert_eq!(reserve(&w, device.draw.trace_frame(), 1, &count), None);
        d3d9_note_gl_present(&mut device);
        assert_eq!(reserve(&w, device.draw.trace_frame(), 1, &count), None);
        assert_eq!(count.load(Ordering::Relaxed), 2);
    }

    #[test]
    fn shader_hash_is_fnv1a_of_little_endian_bytes() {
        assert_eq!(shader_hash(&[]), 0xcbf29ce484222325);
        assert_eq!(shader_hash(&[0x64636261]), 0xfc179f83ee0724dd);
    }
}
