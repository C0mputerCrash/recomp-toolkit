use std::cell::{Cell, RefCell};
use std::sync::OnceLock;
use std::time::Instant;

#[derive(Debug, Default)]
pub(super) struct Counters {
    pub draws: u64,
    pub execute_ns: u64,
    pub draws_native: u64,
    pub draws_packed: u64,
    pub draws_interpreted: u64,
    pub packed_vertex_bytes: u64,
    pub streamed_geometry_bytes: u64,
    pub deferred_geometry_bytes: u64,
    pub deferred_geometry_source_bytes: u64,
    pub geometry_buffer_creates: u64,
    pub geometry_buffer_bytes: u64,
    pub selection_misses: u64,
    pub flushes: u64,
    pub flushed_draws: u64,
    pub flushed_bytes: u64,
    pub submit_queue_depth_max: u64,
    pub submit_sync_wait_ns: u64,
    pub batch_record_jobs: u64,
    pub batch_record_waits: u64,
    pub batch_record_wait_ns: u64,
    pub batch_cache_wait_ns: u64,
    pub batch_queue_wait_ns: u64,
    pub batch_record_ns: u64,
    pub binding_refreshes: u64,
    pub binding_refreshes_unchanged: u64,
    pub effect_pass_binding_refreshes: u64,
    pub effect_pass_binding_refreshes_unchanged: u64,
    pub memo_lookups: u64,
    pub memo_hits: u64,
    pub memo_misses: u64,
    pub memo_examined: u64,
    pub memo_fingerprint_matches: u64,
    pub memo_texture_rejects: u64,
    pub memo_evictions: u64,
    pub index_hits: u64,
    pub index_misses: u64,
    pub index_new_buffers: u64,
    pub index_scanned: u64,
    pub index_cleanup_scans: u64,
    pub index_cleanup_entries: u64,
    pub index_cleanup_removed: u64,
    pub index_buffer_evictions: u64,
    pub index_range_evictions: u64,
    pub native_layout_hits: u64,
    pub native_layout_misses: u64,
    pub native_layout_evictions: u64,
    pub texture_hits: u64,
    pub texture_cold_misses: u64,
    pub texture_changed_misses: u64,
    pub texture_epoch_invalidations: u64,
    pub texture_invalidated_slots: u64,
    pub effect_begins: u64,
    pub effect_begin_passes: u64,
    pub effect_commits: u64,
    pub effect_setters: u64,
    pub effect_texture_setters: u64,
    pub ctab_parses: u64,
    pub ctab_input_bytes: u64,
    pub saved_key_builds: u64,
    pub saved_ctab_parses: u64,
    pub constant_updates: u64,
    pub constant_registers: u64,
    pub constant_temp_bytes: u64,
    pub constant_scratch_grows: u64,
    pub buffer_uploads: u64,
    pub buffer_upload_bytes: u64,
    pub buffer_snapshot_copies: u64,
    pub buffer_snapshot_copy_bytes: u64,
    pub buffer_weak_detaches: u64,
    pub index_buffer_uploads: u64,
    pub index_buffer_snapshot_copies: u64,
    pub index_buffer_weak_detaches: u64,
    pub present_cpu_readbacks: u64,
    pub present_on_demand_readbacks: u64,
    pub present_readback_failures: u64,
    pub present_readback_bytes: u64,
    pub present_readback_ns: u64,
    pub present_readback_sync_ns: u64,
    pub present_readback_transfer_ns: u64,
}

struct Statistics {
    counters: Counters,
    dirty: bool,
    frames: u64,
    total_frames: u64,
    started: Instant,
}

impl Statistics {
    fn report(&mut self) {
        eprintln!(
            "[d3d9-stats] schema=1 thread={:?} frame={} frames={} elapsed_ms={:.3} {:?}",
            std::thread::current().id(),
            self.total_frames,
            self.frames,
            self.started.elapsed().as_secs_f64() * 1000.0,
            self.counters
        );
        self.counters = Counters::default();
        self.dirty = false;
        self.frames = 0;
        self.started = Instant::now();
    }
}

impl Drop for Statistics {
    fn drop(&mut self) {
        if self.frames != 0 || self.dirty {
            self.report();
        }
    }
}

thread_local! {
    // Per-thread completed D3D9 presents, even with statistics disabled.
    static PRESENTS: Cell<u64> = const { Cell::new(0) };
    static STATISTICS: RefCell<Statistics> = RefCell::new(Statistics {
        counters: Counters::default(),
        dirty: false,
        frames: 0,
        total_frames: 0,
        started: Instant::now(),
    });
}

#[inline]
pub(super) fn enabled() -> bool {
    static ENABLED: OnceLock<bool> = OnceLock::new();
    *ENABLED.get_or_init(|| std::env::var("RECOMP_D3D9_STATS").is_ok_and(|v| v == "1"))
}

#[inline]
pub(super) fn record(update: impl FnOnce(&mut Counters)) {
    if enabled() {
        STATISTICS.with_borrow_mut(|s| {
            update(&mut s.counters);
            s.dirty = true;
        });
    }
}

fn parse_frame_interval(value: Option<&str>) -> u64 {
    value
        .and_then(|v| v.parse::<u64>().ok())
        .filter(|&v| (1..=1_000_000).contains(&v))
        .unwrap_or(120)
}

fn frame_interval() -> u64 {
    static INTERVAL: OnceLock<u64> = OnceLock::new();
    *INTERVAL.get_or_init(|| {
        parse_frame_interval(std::env::var("RECOMP_D3D9_STATS_FRAMES").ok().as_deref())
    })
}

pub(super) fn completed_presents() -> u64 {
    PRESENTS.with(Cell::get)
}

pub(super) fn end_frame() {
    PRESENTS.with(|count| count.set(count.get().saturating_add(1)));
    if enabled() {
        STATISTICS.with_borrow_mut(|s| {
            s.frames += 1;
            s.total_frames += 1;
            if s.frames >= frame_interval() {
                s.report();
            }
        });
    }
}

#[cfg(test)]
mod interval_tests {
    use super::*;

    #[test]
    fn completed_present_counter_is_thread_local() {
        std::thread::spawn(|| {
            assert_eq!(completed_presents(), 0);
            end_frame();
            end_frame();
            assert_eq!(completed_presents(), 2);
            std::thread::spawn(|| assert_eq!(completed_presents(), 0))
                .join()
                .unwrap();
        })
        .join()
        .unwrap();
    }

    #[test]
    fn statistics_interval_is_bounded() {
        assert_eq!(parse_frame_interval(None), 120);
        assert_eq!(parse_frame_interval(Some("1")), 1);
        assert_eq!(parse_frame_interval(Some("600")), 600);
        assert_eq!(parse_frame_interval(Some("1000000")), 1000000);
        for invalid in ["0", "-1", "1000001", "abc", "", "18446744073709551616"] {
            assert_eq!(parse_frame_interval(Some(invalid)), 120);
        }
    }
}
