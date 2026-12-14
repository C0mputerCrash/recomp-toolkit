use super::format;
use super::gpu::D3d9Gpu;
use super::{SurfaceView, TargetRect};
use crate::RenderError;
use wgpu::util::DeviceExt;

const D3DTEXF_NONE: u32 = 0;
const D3DTEXF_POINT: u32 = 1;
const D3DTEXF_LINEAR: u32 = 2;

const BLIT_WGSL: &str = r#"
struct CopyParams {
    src_min: vec2<f32>,
    src_size: vec2<f32>,
    dst_min: vec2<f32>,
    dst_size: vec2<f32>,
    options: vec4<f32>,
};
@group(0) @binding(0) var src_texture: texture_2d<f32>;
@group(0) @binding(1) var src_sampler: sampler;
@group(0) @binding(2) var<uniform> params: CopyParams;

@vertex
fn vs_main(@builtin(vertex_index) index: u32) -> @builtin(position) vec4<f32> {
    let positions = array<vec2<f32>, 3>(
        vec2<f32>(-1.0, -1.0),
        vec2<f32>(3.0, -1.0),
        vec2<f32>(-1.0, 3.0),
    );
    return vec4<f32>(positions[index], 0.0, 1.0);
}

@fragment
fn fs_main(@builtin(position) position: vec4<f32>) -> @location(0) vec4<f32> {
    let uv = params.src_min + (position.xy - params.dst_min) / params.dst_size * params.src_size;
    let texel = textureSample(src_texture, src_sampler, uv);
    return vec4<f32>(texel.rgb, mix(texel.a, 1.0, params.options.x));
}
"#;

const FILL_WGSL: &str = r#"
struct FillParams {
    color: vec4<f32>,
};
@group(0) @binding(0) var<uniform> params: FillParams;

@vertex
fn vs_main(@builtin(vertex_index) index: u32) -> @builtin(position) vec4<f32> {
    let positions = array<vec2<f32>, 3>(
        vec2<f32>(-1.0, -1.0),
        vec2<f32>(3.0, -1.0),
        vec2<f32>(-1.0, 3.0),
    );
    return vec4<f32>(positions[index], 0.0, 1.0);
}

@fragment
fn fs_main() -> @location(0) vec4<f32> {
    return params.color;
}
"#;

#[derive(Clone, Copy)]
struct Rect {
    left: u32,
    top: u32,
    right: u32,
    bottom: u32,
}

impl Rect {
    fn width(self) -> u32 {
        self.right - self.left
    }

    fn height(self) -> u32 {
        self.bottom - self.top
    }

    fn is_empty(self) -> bool {
        self.right <= self.left || self.bottom <= self.top
    }
}

fn clamp_rect(
    rect: Option<TargetRect>,
    width: u32,
    height: u32,
    op: &'static str,
) -> Result<Rect, RenderError> {
    let (left, top, right, bottom) = match rect {
        Some(rect) => (
            rect.left as i64,
            rect.top as i64,
            rect.right as i64,
            rect.bottom as i64,
        ),
        None => (0, 0, width as i64, height as i64),
    };
    if right < left || bottom < top {
        return Err(RenderError::invalid(op, "inverted rectangle"));
    }
    let clamp = |value: i64, limit: u32| value.clamp(0, limit as i64) as u32;
    Ok(Rect {
        left: clamp(left, width),
        top: clamp(top, height),
        right: clamp(right, width),
        bottom: clamp(bottom, height),
    })
}

fn overlaps(a: Rect, b: Rect) -> bool {
    a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom
}

fn same_subresource(a: &SurfaceView, b: &SurfaceView) -> bool {
    a.texture == b.texture && a.subresource == b.subresource
}

fn wgpu_format(view: &SurfaceView, op: &'static str) -> Result<wgpu::TextureFormat, RenderError> {
    format::d3d_to_wgpu(view.format)
        .map(|_| view.texture.format())
        .ok_or_else(|| {
            RenderError::new(
                op,
                format!("D3D format {} has no wgpu mapping", view.format),
            )
        })
}

fn opaque_format(format_value: u32) -> bool {
    matches!(
        format::info(format_value),
        Some(format::FormatInfo {
            conversion: format::Conversion::BgraOpaque | format::Conversion::RgbaOpaque,
            ..
        })
    )
}

pub(crate) fn supports_format_conversion(src: u32, dst: u32) -> bool {
    matches!(src, format::D3DFMT_A8R8G8B8 | format::D3DFMT_X8R8G8B8)
        && matches!(dst, format::D3DFMT_A8R8G8B8 | format::D3DFMT_X8R8G8B8)
}

fn reject_depth(src: &SurfaceView, dst: &SurfaceView, op: &'static str) -> Result<(), RenderError> {
    if format::is_depth(src.format) || format::is_depth(dst.format) {
        return Err(RenderError::new(
            op,
            "depth/stencil surfaces are not valid copy operands",
        ));
    }
    Ok(())
}

fn reject_volume(
    src: &SurfaceView,
    dst: Option<&SurfaceView>,
    op: &'static str,
) -> Result<(), RenderError> {
    if src.volume || dst.is_some_and(|view| view.volume) {
        return Err(RenderError::new(
            op,
            "volume texture subresources are not supported for copies",
        ));
    }
    Ok(())
}

fn reject_block(src: &SurfaceView, dst: &SurfaceView, op: &'static str) -> Result<(), RenderError> {
    if format::is_block(src.format) || format::is_block(dst.format) {
        return Err(RenderError::new(
            op,
            "block-compressed formats are not valid copy operands",
        ));
    }
    Ok(())
}

fn subresource_view(
    source: &SurfaceView,
    op: &'static str,
    label: &'static str,
) -> Result<wgpu::TextureView, RenderError> {
    if source.volume {
        return Err(RenderError::new(
            op,
            "volume texture subresources are not supported for copies",
        ));
    }
    let (face, level, _slice) = source.subresource;
    Ok(source.texture.create_view(&wgpu::TextureViewDescriptor {
        label: Some(label),
        format: None,
        dimension: Some(wgpu::TextureViewDimension::D2),
        aspect: wgpu::TextureAspect::All,
        base_mip_level: level,
        mip_level_count: Some(1),
        base_array_layer: if source.cube { face } else { 0 },
        array_layer_count: Some(1),
        usage: None,
    }))
}

fn raw_copy(
    gpu: &D3d9Gpu,
    src: &SurfaceView,
    src_rect: Rect,
    dst: &SurfaceView,
    dst_rect: Rect,
    op: &'static str,
) -> Result<(), RenderError> {
    let src_format = wgpu_format(src, op)?;
    let dst_format = wgpu_format(dst, op)?;
    if src_format != dst_format {
        return Err(RenderError::new(
            op,
            "raw copy requires identical wgpu formats",
        ));
    }
    if !src.texture.usage().contains(wgpu::TextureUsages::COPY_SRC)
        || !dst.texture.usage().contains(wgpu::TextureUsages::COPY_DST)
    {
        return Err(RenderError::new(op, "texture lacks copy usage"));
    }
    let (src_face, src_level, src_slice) = src.subresource;
    let (dst_face, dst_level, dst_slice) = dst.subresource;
    let src_z = if src.volume { src_slice } else { src_face };
    let dst_z = if dst.volume { dst_slice } else { dst_face };
    let src_texture = src.texture.clone();
    let dst_texture = dst.texture.clone();
    gpu.validate(op, || {
        gpu.record_async(move |encoder, _| {
            encoder.copy_texture_to_texture(
                wgpu::TexelCopyTextureInfo {
                    texture: &src_texture,
                    mip_level: src_level,
                    origin: wgpu::Origin3d {
                        x: src_rect.left,
                        y: src_rect.top,
                        z: src_z,
                    },
                    aspect: wgpu::TextureAspect::All,
                },
                wgpu::TexelCopyTextureInfo {
                    texture: &dst_texture,
                    mip_level: dst_level,
                    origin: wgpu::Origin3d {
                        x: dst_rect.left,
                        y: dst_rect.top,
                        z: dst_z,
                    },
                    aspect: wgpu::TextureAspect::All,
                },
                wgpu::Extent3d {
                    width: src_rect.width(),
                    height: src_rect.height(),
                    depth_or_array_layers: 1,
                },
            );
        });
        Ok(())
    })
}

#[derive(Clone)]
pub(super) struct CopyPipeline {
    layout: wgpu::BindGroupLayout,
    pipeline: wgpu::RenderPipeline,
}

#[derive(Default)]
pub(super) struct CopyPipelines {
    entries: Vec<(bool, wgpu::TextureFormat, CopyPipeline)>,
}

impl CopyPipelines {
    fn get(
        &mut self,
        gpu: &D3d9Gpu,
        dst_format: wgpu::TextureFormat,
        fill: bool,
        op: &'static str,
    ) -> Result<CopyPipeline, RenderError> {
        if let Some((_, _, cached)) = self
            .entries
            .iter()
            .find(|(f, fmt, _)| *f == fill && *fmt == dst_format)
        {
            return Ok(cached.clone());
        }
        let cached = gpu.validate(op, || {
            if fill {
                let module = gpu
                    .device
                    .create_shader_module(wgpu::ShaderModuleDescriptor {
                        label: Some("d3d9-fill"),
                        source: wgpu::ShaderSource::Wgsl(FILL_WGSL.into()),
                    });
                let layout =
                    gpu.device
                        .create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                            label: Some("d3d9-fill"),
                            entries: &[wgpu::BindGroupLayoutEntry {
                                binding: 0,
                                visibility: wgpu::ShaderStages::FRAGMENT,
                                ty: wgpu::BindingType::Buffer {
                                    ty: wgpu::BufferBindingType::Uniform,
                                    has_dynamic_offset: false,
                                    min_binding_size: None,
                                },
                                count: None,
                            }],
                        });
                let pipeline_layout =
                    gpu.device
                        .create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                            label: Some("d3d9-fill"),
                            bind_group_layouts: &[Some(&layout)],
                            immediate_size: 0,
                        });
                let pipeline = gpu
                    .device
                    .create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                        label: Some("d3d9-fill"),
                        layout: Some(&pipeline_layout),
                        vertex: wgpu::VertexState {
                            module: &module,
                            entry_point: Some("vs_main"),
                            buffers: &[],
                            compilation_options: Default::default(),
                        },
                        fragment: Some(wgpu::FragmentState {
                            module: &module,
                            entry_point: Some("fs_main"),
                            targets: &[Some(wgpu::ColorTargetState {
                                format: dst_format,
                                blend: Some(wgpu::BlendState::REPLACE),
                                write_mask: wgpu::ColorWrites::ALL,
                            })],
                            compilation_options: Default::default(),
                        }),
                        primitive: wgpu::PrimitiveState::default(),
                        depth_stencil: None,
                        multisample: wgpu::MultisampleState::default(),
                        multiview_mask: None,
                        cache: None,
                    });

                Ok(CopyPipeline { layout, pipeline })
            } else {
                let module = gpu
                    .device
                    .create_shader_module(wgpu::ShaderModuleDescriptor {
                        label: Some("d3d9-copy"),
                        source: wgpu::ShaderSource::Wgsl(BLIT_WGSL.into()),
                    });
                let layout =
                    gpu.device
                        .create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                            label: Some("d3d9-copy"),
                            entries: &[
                                wgpu::BindGroupLayoutEntry {
                                    binding: 0,
                                    visibility: wgpu::ShaderStages::FRAGMENT,
                                    ty: wgpu::BindingType::Texture {
                                        sample_type: wgpu::TextureSampleType::Float {
                                            filterable: true,
                                        },
                                        view_dimension: wgpu::TextureViewDimension::D2,
                                        multisampled: false,
                                    },
                                    count: None,
                                },
                                wgpu::BindGroupLayoutEntry {
                                    binding: 1,
                                    visibility: wgpu::ShaderStages::FRAGMENT,
                                    ty: wgpu::BindingType::Sampler(
                                        wgpu::SamplerBindingType::Filtering,
                                    ),
                                    count: None,
                                },
                                wgpu::BindGroupLayoutEntry {
                                    binding: 2,
                                    visibility: wgpu::ShaderStages::FRAGMENT,
                                    ty: wgpu::BindingType::Buffer {
                                        ty: wgpu::BufferBindingType::Uniform,
                                        has_dynamic_offset: false,
                                        min_binding_size: None,
                                    },
                                    count: None,
                                },
                            ],
                        });
                let pipeline_layout =
                    gpu.device
                        .create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                            label: Some("d3d9-copy"),
                            bind_group_layouts: &[Some(&layout)],
                            immediate_size: 0,
                        });
                let pipeline = gpu
                    .device
                    .create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                        label: Some("d3d9-copy"),
                        layout: Some(&pipeline_layout),
                        vertex: wgpu::VertexState {
                            module: &module,
                            entry_point: Some("vs_main"),
                            buffers: &[],
                            compilation_options: Default::default(),
                        },
                        fragment: Some(wgpu::FragmentState {
                            module: &module,
                            entry_point: Some("fs_main"),
                            targets: &[Some(wgpu::ColorTargetState {
                                format: dst_format,
                                blend: Some(wgpu::BlendState::REPLACE),
                                write_mask: wgpu::ColorWrites::ALL,
                            })],
                            compilation_options: Default::default(),
                        }),
                        primitive: wgpu::PrimitiveState::default(),
                        depth_stencil: None,
                        multisample: wgpu::MultisampleState::default(),
                        multiview_mask: None,
                        cache: None,
                    });

                Ok(CopyPipeline { layout, pipeline })
            }
        })?;
        // Never retain failed pipelines; bound the per-device cache.
        if self.entries.len() >= 16 {
            self.entries.remove(0);
        }
        self.entries.push((fill, dst_format, cached.clone()));
        Ok(cached)
    }
}

#[allow(clippy::too_many_arguments)]
fn blit(
    gpu: &D3d9Gpu,
    src: &SurfaceView,
    src_rect: Rect,
    dst: &SurfaceView,
    dst_rect: Rect,
    filter: u32,
    op: &'static str,
) -> Result<(), RenderError> {
    let src_format = wgpu_format(src, op)?;
    let dst_format = wgpu_format(dst, op)?;
    let src_features = src_format.guaranteed_format_features(gpu.features());
    if !src_features
        .flags
        .contains(wgpu::TextureFormatFeatureFlags::FILTERABLE)
    {
        return Err(RenderError::new(op, "source format is not filterable"));
    }
    let dst_features = dst_format.guaranteed_format_features(gpu.features());
    if !dst_features
        .allowed_usages
        .contains(wgpu::TextureUsages::RENDER_ATTACHMENT)
    {
        return Err(RenderError::new(
            op,
            "destination format is not a valid render attachment",
        ));
    }
    if !dst
        .texture
        .usage()
        .contains(wgpu::TextureUsages::RENDER_ATTACHMENT)
    {
        return Err(RenderError::new(
            op,
            "destination texture lacks render-attachment usage",
        ));
    }
    let src_view = subresource_view(src, op, "d3d9-copy-source")?;
    let dst_view = subresource_view(dst, op, "d3d9-copy-target")?;
    let params = [
        src_rect.left as f32 / src.width as f32,
        src_rect.top as f32 / src.height as f32,
        src_rect.width() as f32 / src.width as f32,
        src_rect.height() as f32 / src.height as f32,
        dst_rect.left as f32,
        dst_rect.top as f32,
        dst_rect.width() as f32,
        dst_rect.height() as f32,
        if opaque_format(src.format) || opaque_format(dst.format) {
            1.0
        } else {
            0.0
        },
        0.0,
        0.0,
        0.0,
    ];
    let filter_mode = if filter == D3DTEXF_LINEAR {
        wgpu::FilterMode::Linear
    } else {
        wgpu::FilterMode::Nearest
    };
    let cached = gpu
        .copy_pipelines
        .lock()
        .unwrap()
        .get(gpu, dst_format, false, op)?;
    let layout = cached.layout;
    let pipeline = cached.pipeline;
    gpu.validate(op, || {
        let uniform = gpu
            .device
            .create_buffer_init(&wgpu::util::BufferInitDescriptor {
                label: Some("d3d9-copy-params"),
                contents: bytemuck::cast_slice(&params),
                usage: wgpu::BufferUsages::UNIFORM,
            });
        let sampler = gpu.device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("d3d9-copy-sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            address_mode_w: wgpu::AddressMode::ClampToEdge,
            mag_filter: filter_mode,
            min_filter: filter_mode,
            mipmap_filter: wgpu::MipmapFilterMode::Nearest,
            lod_min_clamp: 0.0,
            lod_max_clamp: 0.0,
            ..Default::default()
        });
        let bind_group = gpu.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("d3d9-copy"),
            layout: &layout,
            entries: &[
                wgpu::BindGroupEntry {
                    binding: 0,
                    resource: wgpu::BindingResource::TextureView(&src_view),
                },
                wgpu::BindGroupEntry {
                    binding: 1,
                    resource: wgpu::BindingResource::Sampler(&sampler),
                },
                wgpu::BindGroupEntry {
                    binding: 2,
                    resource: uniform.as_entire_binding(),
                },
            ],
        });
        gpu.record(|encoder, _| {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("d3d9-copy"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: &dst_view,
                    resolve_target: None,
                    ops: wgpu::Operations {
                        load: wgpu::LoadOp::Load,
                        store: wgpu::StoreOp::Store,
                    },
                    depth_slice: None,
                })],
                depth_stencil_attachment: None,
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            pass.set_pipeline(&pipeline);
            pass.set_bind_group(0, &bind_group, &[]);
            pass.set_scissor_rect(
                dst_rect.left,
                dst_rect.top,
                dst_rect.width(),
                dst_rect.height(),
            );
            pass.draw(0..3, 0..1);
        });
        Ok(())
    })
}

pub(crate) fn stretch_rect(
    gpu: &D3d9Gpu,
    src: &SurfaceView,
    src_rect: Option<TargetRect>,
    dst: &SurfaceView,
    dst_rect: Option<TargetRect>,
    filter: u32,
) -> Result<(), RenderError> {
    const OP: &str = "StretchRect";
    if !matches!(filter, D3DTEXF_NONE | D3DTEXF_POINT | D3DTEXF_LINEAR) {
        return Err(RenderError::new(
            OP,
            format!("D3DTEXF filter {filter} is not supported by StretchRect"),
        ));
    }
    if format::is_depth(src.format) || format::is_depth(dst.format) {
        if src.format != dst.format
            || src.width != dst.width
            || src.height != dst.height
            || filter != D3DTEXF_NONE
        {
            return Err(RenderError::invalid(
                OP,
                "depth copy requires matching whole surfaces and D3DTEXF_NONE",
            ));
        }
        let full = |r: Option<TargetRect>, w: u32, h: u32| {
            r.is_none_or(|r| {
                r.left == 0 && r.top == 0 && r.right == w as i32 && r.bottom == h as i32
            })
        };
        if !full(src_rect, src.width, src.height) || !full(dst_rect, dst.width, dst.height) {
            return Err(RenderError::invalid(
                OP,
                "depth subrectangle copies are invalid",
            ));
        }
        if src.texture == dst.texture {
            return Err(RenderError::invalid(
                OP,
                "source and destination depth surfaces must differ",
            ));
        }
        let region = Rect {
            left: 0,
            top: 0,
            right: src.width,
            bottom: src.height,
        };
        return raw_copy(gpu, src, region, dst, region, OP);
    }
    reject_depth(src, dst, OP)?;
    reject_volume(src, Some(dst), OP)?;
    reject_block(src, dst, OP)?;
    let src_rect = clamp_rect(src_rect, src.width, src.height, OP)?;
    let dst_rect = clamp_rect(dst_rect, dst.width, dst.height, OP)?;
    if src_rect.is_empty() || dst_rect.is_empty() {
        return Ok(());
    }
    if same_subresource(src, dst) && overlaps(src_rect, dst_rect) {
        return Err(RenderError::invalid(
            OP,
            "source and destination rectangles overlap on the same surface",
        ));
    }
    let same_format = src.format == dst.format;
    let same_extent =
        src_rect.width() == dst_rect.width() && src_rect.height() == dst_rect.height();
    if same_format && same_extent {
        return raw_copy(gpu, src, src_rect, dst, dst_rect, OP);
    }
    if !same_format && !supports_format_conversion(src.format, dst.format) {
        return Err(RenderError::new(
            OP,
            format!(
                "format conversion from D3DFORMAT {} to {} is not supported",
                src.format, dst.format
            ),
        ));
    }
    if src.texture == dst.texture {
        return Err(RenderError::new(
            OP,
            "same-surface scaling is not supported",
        ));
    }
    blit(gpu, src, src_rect, dst, dst_rect, filter, OP)
}

pub(crate) fn copy_to_cpu(
    gpu: &D3d9Gpu,
    src: &SurfaceView,
    rect: Option<TargetRect>,
    out: &mut [u8],
) -> Result<(), RenderError> {
    const OP: &str = "GetRenderTargetData";
    reject_volume(src, None, OP)?;
    if format::is_depth(src.format) && !format::depth_readback_supported(src.format) {
        return Err(RenderError::new(OP, "depth format cannot be read back"));
    }
    // Reject invalid or empty destinations before any synchronous GPU work.
    let region = if let Some(rect) = rect {
        if format::is_block(src.format) {
            return Err(RenderError::new(
                OP,
                "rectangle readback of block-compressed formats is not supported",
            ));
        }
        let rect = clamp_rect(Some(rect), src.width, src.height, OP)?;
        if rect.is_empty() {
            return Ok(());
        }
        Some(rect)
    } else {
        None
    };
    let (width, height) = region.map_or((src.width, src.height), |r| (r.width(), r.height()));
    let needed = format::level_size(src.format, width, height)
        .ok_or_else(|| RenderError::invalid(OP, "destination layout overflow"))?
        as usize;
    if out.len() < needed {
        return Err(RenderError::invalid(
            OP,
            "destination is smaller than the requested region",
        ));
    }
    let (face, level, slice) = src.subresource;
    let layer = if src.volume { slice } else { face };
    // For byte-compatible color formats the GPU can copy the requested rectangle
    // directly into the caller's packed output. No full-size intermediate Vec,
    // no second CPU copy. Keep depth, BC and converted formats on the old path.
    if !format::is_block(src.format)
        && !format::is_depth(src.format)
        && matches!(
            format::info(src.format).map(|f| f.conversion),
            Some(
                format::Conversion::Direct
                    | format::Conversion::BgraOpaque
                    | format::Conversion::RgbaOpaque
            )
        )
        && format::physical_bpp(src.format) == format::bpp(src.format)
        && format::d3d_to_wgpu(src.format) == Some(src.texture.format())
    {
        let origin = region.map_or((0, 0), |r| (r.left, r.top));
        return gpu.read_texture_region(
            &src.texture,
            src.format,
            level,
            layer,
            origin,
            (width, height),
            &mut out[..needed],
        );
    }
    let physical = format::physical_total(src.format, src.width, src.height, 1)
        .ok_or_else(|| RenderError::new(OP, "source layout overflow"))?;
    let mut raw = Vec::new();
    raw.try_reserve_exact(physical as usize)
        .map_err(|_| RenderError::out_of_memory(OP, "readback allocation failed"))?;
    raw.resize(physical as usize, 0);
    gpu.read_texture(
        &src.texture,
        src.format,
        level,
        src.width,
        src.height,
        1,
        layer,
        src.volume,
        &mut raw,
    )?;
    let packed = match format::info(src.format).map(|f| f.conversion) {
        Some(
            format::Conversion::Direct
            | format::Conversion::DepthDirect
            | format::Conversion::BgraOpaque
            | format::Conversion::RgbaOpaque,
        ) => raw,
        _ => format::readback_bytes(src.format, src.width, src.height, 1, &raw)?,
    };
    match region {
        None => {
            if out.len() < packed.len() {
                return Err(RenderError::invalid(
                    OP,
                    "destination is smaller than the source level",
                ));
            }
            out[..packed.len()].copy_from_slice(&packed);
            Ok(())
        }
        Some(rect) => {
            let src_pitch = format::row_pitch(src.format, src.width)
                .ok_or_else(|| RenderError::new(OP, "invalid source pitch"))?
                as usize;
            let row_bytes = format::row_pitch(src.format, rect.width())
                .ok_or_else(|| RenderError::new(OP, "invalid rectangle pitch"))?
                as usize;
            let needed = row_bytes
                .checked_mul(rect.height() as usize)
                .ok_or_else(|| RenderError::new(OP, "readback size overflow"))?;
            if out.len() < needed {
                return Err(RenderError::invalid(
                    OP,
                    "destination is smaller than the rectangle",
                ));
            }
            let bpp = format::bpp(src.format) as usize;
            for row in 0..rect.height() as usize {
                let src_at = (rect.top as usize + row) * src_pitch + rect.left as usize * bpp;
                let dst_at = row * row_bytes;
                out[dst_at..dst_at + row_bytes]
                    .copy_from_slice(&packed[src_at..src_at + row_bytes]);
            }
            Ok(())
        }
    }
}

pub(crate) fn color_fill(
    gpu: &D3d9Gpu,
    dst: &SurfaceView,
    rect: Option<TargetRect>,
    color: u32,
) -> Result<(), RenderError> {
    const OP: &str = "ColorFill";
    reject_volume(dst, None, OP)?;
    if format::is_depth(dst.format) {
        return Err(RenderError::new(
            OP,
            "depth/stencil surfaces cannot be color filled",
        ));
    }
    if format::is_block(dst.format) {
        return Err(RenderError::new(
            OP,
            "block-compressed surfaces cannot be color filled",
        ));
    }
    let rect = clamp_rect(rect, dst.width, dst.height, OP)?;
    if rect.is_empty() {
        return Ok(());
    }
    let dst_format = wgpu_format(dst, OP)?;
    let features = dst_format.guaranteed_format_features(gpu.features());
    if !features
        .allowed_usages
        .contains(wgpu::TextureUsages::RENDER_ATTACHMENT)
    {
        return Err(RenderError::new(
            OP,
            "destination format is not a valid render attachment",
        ));
    }
    if !dst
        .texture
        .usage()
        .contains(wgpu::TextureUsages::RENDER_ATTACHMENT)
    {
        return Err(RenderError::new(
            OP,
            "destination texture lacks render-attachment usage",
        ));
    }
    let dst_view = subresource_view(dst, OP, "d3d9-fill-target")?;
    let alpha = if opaque_format(dst.format) {
        1.0
    } else {
        ((color >> 24) & 0xff) as f32 / 255.0
    };
    let params = [
        ((color >> 16) & 0xff) as f32 / 255.0,
        ((color >> 8) & 0xff) as f32 / 255.0,
        (color & 0xff) as f32 / 255.0,
        alpha,
    ];
    let cached = gpu
        .copy_pipelines
        .lock()
        .unwrap()
        .get(gpu, dst_format, true, OP)?;
    let layout = cached.layout;
    let pipeline = cached.pipeline;
    gpu.validate(OP, || {
        let uniform = gpu
            .device
            .create_buffer_init(&wgpu::util::BufferInitDescriptor {
                label: Some("d3d9-fill-params"),
                contents: bytemuck::cast_slice(&params),
                usage: wgpu::BufferUsages::UNIFORM,
            });
        let bind_group = gpu.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("d3d9-fill"),
            layout: &layout,
            entries: &[wgpu::BindGroupEntry {
                binding: 0,
                resource: uniform.as_entire_binding(),
            }],
        });
        gpu.record(|encoder, _| {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("d3d9-fill"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: &dst_view,
                    resolve_target: None,
                    ops: wgpu::Operations {
                        load: wgpu::LoadOp::Load,
                        store: wgpu::StoreOp::Store,
                    },
                    depth_slice: None,
                })],
                depth_stencil_attachment: None,
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            pass.set_pipeline(&pipeline);
            pass.set_bind_group(0, &bind_group, &[]);
            pass.set_scissor_rect(rect.left, rect.top, rect.width(), rect.height());
            pass.draw(0..3, 0..1);
        });
        Ok(())
    })
}

#[cfg(test)]
mod gpu_copy_tests {
    use super::*;
    use crate::backend::GpuContext;
    use crate::d3d9::gpu::D3d9Gpu;

    fn surface(gpu: &D3d9Gpu, width: u32, height: u32) -> SurfaceView {
        let texture = gpu
            .create_texture(
                width,
                height,
                1,
                1,
                wgpu::TextureFormat::Bgra8Unorm,
                wgpu::TextureDimension::D2,
                wgpu::TextureUsages::COPY_SRC
                    | wgpu::TextureUsages::COPY_DST
                    | wgpu::TextureUsages::TEXTURE_BINDING
                    | wgpu::TextureUsages::RENDER_ATTACHMENT,
            )
            .expect("test texture");
        let view = texture.create_view(&Default::default());
        SurfaceView {
            texture,
            view,
            format: format::D3DFMT_A8R8G8B8,
            width,
            height,
            cube: false,
            volume: false,
            subresource: (0, 0, 0),
        }
    }

    #[test]
    fn cpu_readback_subrect_empty_and_invalid_destination() {
        let context = pollster::block_on(GpuContext::new_headless_d3d9()).expect("headless GPU");
        let gpu = D3d9Gpu::from_context(&context);
        let source = surface(&gpu, 3, 2);
        let pixels = [
            1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24,
        ];
        gpu.write_texture(
            &source.texture,
            source.format,
            0,
            3,
            2,
            1,
            0,
            false,
            &pixels,
        )
        .expect("upload source pixels");

        let mut subrect = [0; 8];
        copy_to_cpu(
            &gpu,
            &source,
            Some(TargetRect {
                left: 1,
                top: 0,
                right: 3,
                bottom: 1,
            }),
            &mut subrect,
        )
        .expect("subrect readback");
        assert_eq!(subrect, [5, 6, 7, 8, 9, 10, 11, 12]);

        let mut empty = [];
        copy_to_cpu(
            &gpu,
            &source,
            Some(TargetRect {
                left: 1,
                top: 1,
                right: 1,
                bottom: 2,
            }),
            &mut empty,
        )
        .expect("empty readback");
        assert!(copy_to_cpu(&gpu, &source, None, &mut [0; 23]).is_err());
        assert!(
            copy_to_cpu(
                &gpu,
                &source,
                Some(TargetRect {
                    left: 2,
                    top: 0,
                    right: 1,
                    bottom: 1
                }),
                &mut [0; 4],
            )
            .is_err()
        );
    }

    #[test]
    fn direct_color_region_reads_nonzero_origin_and_padded_rows() {
        let context = pollster::block_on(GpuContext::new_headless_d3d9()).expect("headless GPU");
        let gpu = D3d9Gpu::from_context(&context);
        let source = surface(&gpu, 131, 3);
        let mut pixels = Vec::new();
        for y in 0..3u8 {
            for x in 0..131u8 {
                pixels.extend_from_slice(&[x, y, x ^ y, 77]);
            }
        }
        gpu.write_texture(
            &source.texture,
            source.format,
            0,
            131,
            3,
            1,
            0,
            false,
            &pixels,
        )
        .expect("upload distinct source texels");
        let mut out = vec![0xa5; 65 * 2 * 4 + 8];
        copy_to_cpu(
            &gpu,
            &source,
            Some(TargetRect {
                left: 2,
                top: 1,
                right: 67,
                bottom: 3,
            }),
            &mut out,
        )
        .expect("read cropped rows");
        let expected: Vec<u8> = (1..3usize)
            .flat_map(|y| {
                pixels[(y * 131 + 2) * 4..(y * 131 + 67) * 4]
                    .iter()
                    .copied()
            })
            .collect();
        assert_eq!(&out[..expected.len()], expected.as_slice());
        assert_eq!(&out[expected.len()..], &[0xa5; 8]);
        let mut full = vec![0xa5; pixels.len() + 8];
        copy_to_cpu(&gpu, &source, None, &mut full).expect("direct full readback");
        assert_eq!(&full[..pixels.len()], pixels.as_slice());
        assert_eq!(&full[pixels.len()..], &[0xa5; 8]);
        assert!(
            gpu.read_texture_region(
                &source.texture,
                source.format,
                0,
                0,
                (130, 0),
                (2, 1),
                &mut out
            )
            .is_err()
        );
    }

    #[test]
    fn direct_region_keeps_cube_face_and_mip() {
        let context = pollster::block_on(GpuContext::new_headless_d3d9()).expect("headless GPU");
        let gpu = D3d9Gpu::from_context(&context);
        let texture = gpu
            .create_texture(
                8,
                8,
                6,
                2,
                wgpu::TextureFormat::Bgra8Unorm,
                wgpu::TextureDimension::D2,
                wgpu::TextureUsages::COPY_SRC | wgpu::TextureUsages::COPY_DST,
            )
            .expect("cube backing");
        let face = 3;
        let level = 1;
        let pixel = [10, 20, 30, 40];
        gpu.write_texture(
            &texture,
            format::D3DFMT_A8R8G8B8,
            level,
            4,
            4,
            1,
            face,
            false,
            &pixel.repeat(16),
        )
        .expect("upload selected face/mip");
        let mut out = [0; 8];
        gpu.read_texture_region(
            &texture,
            format::D3DFMT_A8R8G8B8,
            level,
            face,
            (2, 1),
            (2, 1),
            &mut out,
        )
        .expect("read selected face/mip");
        assert_eq!(out.as_slice(), pixel.repeat(2).as_slice());
        assert!(
            gpu.read_texture_region(
                &texture,
                format::D3DFMT_A8R8G8B8,
                2,
                face,
                (0, 0),
                (1, 1),
                &mut out
            )
            .is_err()
        );
    }

    #[test]
    fn scaled_blit_and_color_fill_match_expected_pixels() {
        let context = pollster::block_on(GpuContext::new_headless_d3d9()).expect("headless GPU");
        let gpu = D3d9Gpu::from_context(&context);
        let source = surface(&gpu, 2, 2);
        let destination = surface(&gpu, 4, 4);
        let pixel = [10, 20, 30, 255];
        gpu.write_texture(
            &source.texture,
            source.format,
            0,
            2,
            2,
            1,
            0,
            false,
            &pixel.repeat(4),
        )
        .expect("upload source pixels");
        stretch_rect(&gpu, &source, None, &destination, None, D3DTEXF_NONE)
            .expect("scaled same-format blit");
        stretch_rect(&gpu, &source, None, &destination, None, D3DTEXF_NONE)
            .expect("repeat cached same-format blit");
        let mut full = [0; 64];
        copy_to_cpu(&gpu, &destination, None, &mut full).expect("blit readback");
        assert!(full.chunks_exact(4).all(|value| value == pixel));

        color_fill(
            &gpu,
            &destination,
            Some(TargetRect {
                left: 1,
                top: 1,
                right: 3,
                bottom: 3,
            }),
            0xffc86432,
        )
        .expect("cached color fill");
        color_fill(
            &gpu,
            &destination,
            Some(TargetRect {
                left: 1,
                top: 1,
                right: 3,
                bottom: 3,
            }),
            0xffc86432,
        )
        .expect("reuse cached color fill");
        let mut after_fill = [0; 64];
        copy_to_cpu(&gpu, &destination, None, &mut after_fill).expect("fill readback");
        for y in 0..4 {
            for x in 0..4 {
                let at = (y * 4 + x) * 4;
                let expected = if (1..3).contains(&x) && (1..3).contains(&y) {
                    [0x32, 0x64, 0xc8, 0xff]
                } else {
                    pixel
                };
                assert_eq!(&after_fill[at..at + 4], expected);
            }
        }
    }
}
