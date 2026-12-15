#![no_std]

extern crate alloc;

use alloc::collections::BTreeMap;
use alloc::format;
use alloc::string::String;
use alloc::vec::Vec;
use core::alloc::{GlobalAlloc, Layout};

unsafe extern "C" {
    fn malloc(size: usize) -> *mut u8;
    fn memalign(align: usize, size: usize) -> *mut u8;
    fn free(ptr: *mut u8);
    fn abort() -> !;
}

const MALLOC_ALIGN: usize = 16;

struct NewlibAlloc;

unsafe impl GlobalAlloc for NewlibAlloc {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        unsafe {
            if layout.align() <= MALLOC_ALIGN {
                malloc(layout.size())
            } else {
                memalign(layout.align(), layout.size())
            }
        }
    }

    unsafe fn dealloc(&self, ptr: *mut u8, _layout: Layout) {
        unsafe { free(ptr) }
    }
}

#[global_allocator]
static ALLOCATOR: NewlibAlloc = NewlibAlloc;

#[panic_handler]
fn panic(_info: &core::panic::PanicInfo) -> ! {
    unsafe { abort() }
}

struct Report {
    text: String,
    failures: u32,
}

impl Report {
    fn check(&mut self, label: &str, pass: bool, detail: String) {
        self.text.push_str(&format!(
            "{} {label} {detail}\n",
            if pass { "PASS" } else { "FAIL" }
        ));
        if !pass {
            self.failures += 1;
        }
    }
}

fn lcg(state: &mut u64) -> u64 {
    *state = state
        .wrapping_mul(6364136223846793005)
        .wrapping_add(1442695040888963407);
    *state
}

fn sort_large(report: &mut Report) {
    let mut state = 0x1234_5678_9abc_def0u64;
    let mut values: Vec<u64> = (0..(1usize << 20)).map(|_| lcg(&mut state)).collect();
    let sum_before = values.iter().fold(0u64, |acc, v| acc.wrapping_add(*v));
    values.sort_unstable();
    let sorted = values.windows(2).all(|w| w[0] <= w[1]);
    let sum_after = values.iter().fold(0u64, |acc, v| acc.wrapping_add(*v));
    report.check(
        "vec_sort_1m",
        sorted && sum_before == sum_after && values.len() == 1 << 20,
        format!("len={} sum={sum_after:#018x}", values.len()),
    );
}

fn btree(report: &mut Report) {
    let mut map = BTreeMap::new();
    let mut state = 7u64;
    for i in 0..10_000u32 {
        map.insert(lcg(&mut state) % 50_000, i);
    }
    let ordered = map.keys().zip(map.keys().skip(1)).all(|(a, b)| a < b);
    report.check(
        "btreemap",
        ordered && !map.is_empty(),
        format!("entries={}", map.len()),
    );
}

fn wide_integers(report: &mut Report) {
    let a: u128 = 0x0123_4567_89ab_cdef_fedc_ba98_7654_3210;
    let b: u128 = 0x0000_0000_0000_0001_0000_0000_0000_0007;
    let product = a.wrapping_mul(b);
    let quotient = a / b;
    let shifted = (a << 67) >> 67;
    report.check(
        "u128_mul_div_shift",
        product == 0x06d3_a06d_3a06_d39f_f809_1a2b_3c4d_5e70
            && quotient == 0x0123_4567_89ab_cdef
            && shifted == 0x1edc_ba98_7654_3210,
        format!("product={product:#034x} quotient={quotient:#x}"),
    );
}

fn floats(report: &mut Report) {
    let mut acc = 0.0f64;
    for i in 1..=1000 {
        acc += 1.0 / (i as f64 * i as f64);
    }
    let expected = 1.6439345666815615;
    report.check(
        "f64_series",
        acc - expected < 1e-12 && expected - acc < 1e-12,
        format!("value={acc:.15}"),
    );
}

fn aligned_allocation(report: &mut Report) {
    #[repr(align(4096))]
    struct Page([u8; 4096]);
    let pages: Vec<Page> = (0..8).map(|i| Page([i as u8; 4096])).collect();
    let aligned = pages
        .iter()
        .all(|p| (p as *const Page as usize) % 4096 == 0);
    let intact = pages
        .iter()
        .enumerate()
        .all(|(i, p)| p.0.iter().all(|b| *b == i as u8));
    report.check(
        "page_aligned_alloc",
        aligned && intact,
        format!("first={:p}", pages.as_ptr()),
    );
}

/// Runs every check and copies the report, NUL-terminated and truncated to
/// `cap`, into `out`. Returns the number of failed checks.
///
/// # Safety
/// `out` must point to `cap` writable bytes.
#[no_mangle]
pub unsafe extern "C" fn recomp_rust_probe_run(out: *mut u8, cap: usize) -> u32 {
    let mut report = Report {
        text: String::from("rust_probe v1 target=aarch64-nintendo-switch-freestanding\n"),
        failures: 0,
    };
    sort_large(&mut report);
    btree(&mut report);
    wide_integers(&mut report);
    floats(&mut report);
    aligned_allocation(&mut report);
    report
        .text
        .push_str(&format!("rust_probe failures={}\n", report.failures));
    if !out.is_null() && cap > 0 {
        let bytes = report.text.as_bytes();
        let n = bytes.len().min(cap - 1);
        unsafe {
            core::ptr::copy_nonoverlapping(bytes.as_ptr(), out, n);
            *out.add(n) = 0;
        }
    }
    report.failures
}
