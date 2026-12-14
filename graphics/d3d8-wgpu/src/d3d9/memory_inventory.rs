use super::*;
use std::collections::HashSet;
use std::sync::OnceLock;

// Payload estimate, excluding driver alignment, tiling and metadata.
fn texture_bytes(
    size: wgpu::Extent3d,
    dimension: wgpu::TextureDimension,
    levels: u32,
    samples: u32,
    format: wgpu::TextureFormat,
) -> Option<u64> {
    let block_bytes = u64::from(format.block_copy_size(None)?);
    let (bw, bh) = format.block_dimensions();
    let mut total = 0u64;
    for level in 0..levels {
        let mip = |v: u32| v.checked_shr(level).unwrap_or(0).max(1);
        let width = mip(size.width);
        let height = mip(size.height);
        let layers = if dimension == wgpu::TextureDimension::D3 {
            mip(size.depth_or_array_layers)
        } else {
            size.depth_or_array_layers
        };
        let bytes = u64::from(width.div_ceil(bw))
            .checked_mul(u64::from(height.div_ceil(bh)))?
            .checked_mul(u64::from(layers))?
            .checked_mul(u64::from(samples))?
            .checked_mul(block_bytes)?;
        total = total.checked_add(bytes)?;
    }
    Some(total)
}

#[derive(Default)]
struct FormatTotals {
    textures: u64,
    known_bytes: u64,
    unknown_textures: u64,
}

#[derive(Default)]
struct Inventory<'a> {
    seen: HashSet<&'a wgpu::Texture>,
    formats: BTreeMap<String, FormatTotals>,
}

impl<'a> Inventory<'a> {
    fn add(&mut self, texture: &'a wgpu::Texture) {
        if !self.seen.insert(texture) {
            return;
        }
        let format = texture.format();
        let row = self.formats.entry(format!("{format:?}")).or_default();
        row.textures += 1;
        match texture_bytes(
            texture.size(),
            texture.dimension(),
            texture.mip_level_count(),
            texture.sample_count(),
            format,
        ) {
            Some(bytes) => row.known_bytes = row.known_bytes.saturating_add(bytes),
            None => row.unknown_textures += 1,
        }
    }
}

fn interval() -> Option<u64> {
    static INTERVAL: OnceLock<Option<u64>> = OnceLock::new();
    *INTERVAL.get_or_init(|| {
        let value = std::env::var("RECOMP_D3D9_MEMORY_FRAMES").ok()?;
        value
            .parse::<u64>()
            .ok()
            .filter(|v| (1..=1_000_000).contains(v))
    })
}

pub(super) fn report_if_due(device: &D3d9Device) {
    let Some(interval) = interval() else { return };
    let frame = device.draw.trace_frame();
    if frame % interval != 0 {
        return;
    }
    let mut inventory = Inventory::default();
    let mut buffer_ids = HashSet::new();
    let mut buffer_bytes = 0u64;
    let mut buffer_capacity = 0u64;
    for entry in device.registry.values() {
        if let Some(texture) = registry_texture(entry) {
            inventory.add(texture);
        }
        if let GpuRegistryEntry::Buffer { uploaded, .. } = entry {
            let bytes = uploaded.lock().unwrap();
            if buffer_ids.insert(Arc::as_ptr(&*bytes)) {
                buffer_bytes = buffer_bytes.saturating_add(bytes.len() as u64);
                buffer_capacity = buffer_capacity.saturating_add(bytes.capacity() as u64);
            }
        }
    }
    if let Some(targets) = &device.targets {
        for target in [&targets.target, &targets.presented, &targets.pending] {
            inventory.add(&target.texture);
            if let Some(depth) = &target.depth {
                inventory.add(&depth.texture);
            }
        }
    }
    let known_bytes = inventory
        .formats
        .values()
        .fold(0u64, |sum, row| sum.saturating_add(row.known_bytes));
    let unknown_textures = inventory
        .formats
        .values()
        .map(|row| row.unknown_textures)
        .sum::<u64>();
    eprintln!(
        "[d3d9-memory] schema=1 frame={} thread={:?} registered_resources={} registry_entries={} unique_textures={} known_texture_payload_bytes={} unknown_textures={} uploaded_cpu_buffers={} uploaded_cpu_bytes={} uploaded_cpu_capacity={}",
        frame,
        std::thread::current().id(),
        device.resources.len(),
        device.registry.len(),
        inventory.seen.len(),
        known_bytes,
        unknown_textures,
        buffer_ids.len(),
        buffer_bytes,
        buffer_capacity,
    );
    for (format, row) in &inventory.formats {
        eprintln!(
            "[d3d9-memory-format] frame={} format={} textures={} known_payload_bytes={} unknown_textures={}",
            frame, format, row.textures, row.known_bytes, row.unknown_textures
        );
    }
    device.draw.report_memory_inventory();
}

#[cfg(test)]
mod tests {
    use super::*;
    use wgpu::{Extent3d, TextureDimension as D, TextureFormat as F};

    #[test]
    fn texture_inventory_deduplicates_cloned_gpu_handles() {
        let request = DeviceRequest {
            adapter: 0,
            device_type: D3DDEVTYPE_HAL,
            behavior_flags: D3DCREATE_SOFTWARE_VERTEXPROCESSING,
            full_detail_mips: false,
            present: PresentParams {
                width: 4,
                height: 4,
                format: D3DFMT_A8R8G8B8,
                count: 1,
                swap_effect: D3DSWAPEFFECT_DISCARD,
                windowed: 1,
                ..Default::default()
            },
            display_mode: DisplayMode {
                width: 4,
                height: 4,
                format: D3DFMT_X8R8G8B8,
                ..Default::default()
            },
        };
        let (device, _) = D3d9Device::new_owned(&request).expect("headless D3D9 device");
        let target = &device.targets.as_ref().unwrap().target.texture;
        let alias = target.clone();
        let mut inventory = Inventory::default();
        inventory.add(target);
        inventory.add(&alias);
        assert_eq!(inventory.seen.len(), 1);
        assert_eq!(
            inventory
                .formats
                .values()
                .map(|row| row.textures)
                .sum::<u64>(),
            1
        );
        assert_eq!(
            inventory
                .formats
                .values()
                .map(|row| row.known_bytes)
                .sum::<u64>(),
            64
        );
    }

    #[test]
    fn texture_payload_accounts_for_mips_blocks_layers_and_samples() {
        let size = |width, height, depth_or_array_layers| Extent3d {
            width,
            height,
            depth_or_array_layers,
        };
        assert_eq!(
            texture_bytes(size(8, 4, 6), D::D2, 4, 1, F::Rgba8Unorm),
            Some(6 * (128 + 32 + 8 + 4))
        );
        assert_eq!(
            texture_bytes(size(8, 4, 4), D::D3, 4, 1, F::Rgba8Unorm),
            Some(512 + 64 + 8 + 4)
        );
        assert_eq!(
            texture_bytes(size(5, 5, 1), D::D2, 3, 1, F::Bc1RgbaUnorm),
            Some(32 + 8 + 8)
        );
        assert_eq!(
            texture_bytes(size(8, 4, 1), D::D2, 1, 4, F::Rgba8Unorm),
            Some(512)
        );
        assert_eq!(
            texture_bytes(size(8, 4, 1), D::D2, 1, 1, F::Depth24PlusStencil8),
            None
        );
        assert_eq!(
            texture_bytes(
                size(u32::MAX, u32::MAX, u32::MAX),
                D::D2,
                1,
                4,
                F::Rgba8Unorm
            ),
            None
        );
    }
}
