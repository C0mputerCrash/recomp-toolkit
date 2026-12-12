use super::*;

const GEOMETRY_CACHE_ENTRIES: usize = 4096;
const GEOMETRY_CACHE_DEFAULT_BYTES: u64 = 128 << 20;

fn parse_geometry_budget(value: Option<&str>) -> u64 {
    value
        .and_then(|value| value.parse::<u64>().ok())
        .filter(|&mib| mib <= 128)
        .map_or(GEOMETRY_CACHE_DEFAULT_BYTES, |mib| mib << 20)
}

fn geometry_budget() -> u64 {
    static BUDGET: std::sync::OnceLock<u64> = std::sync::OnceLock::new();
    *BUDGET.get_or_init(|| {
        parse_geometry_budget(
            std::env::var("RECOMP_D3D9_GEOMETRY_CACHE_MIB")
                .ok()
                .as_deref(),
        )
    })
}

fn geometry_allocation_size(bytes: usize) -> u64 {
    if bytes == 0 {
        16
    } else {
        (bytes as u64).saturating_add(3) & !3
    }
}

pub(super) fn stream_for<'a>(
    command: &'a DrawCommand,
    stream: u32,
) -> Result<&'a StreamData, RenderError> {
    command
        .streams
        .iter()
        .find(|s| s.stream == stream)
        .ok_or_else(|| unsupported("Draw", format!("vertex stream {stream} is not bound")))
}

pub(super) struct VertexFetch<'a> {
    pub(super) bytes: &'a [u8],
    pub(super) stride: usize,
    pub(super) size: usize,
    pub(super) element_type: u8,
}

pub(crate) fn vertex_element_bytes(
    bytes: &[u8],
    stream: u32,
    stride: u32,
    stream_offset: u32,
    offset: u64,
    size: usize,
    index: u32,
) -> Result<&[u8], RenderError> {
    let base = (index as usize)
        .checked_mul(stride as usize)
        .and_then(|v| v.checked_add(stream_offset as usize))
        .and_then(|v| v.checked_add(offset as usize))
        .ok_or_else(|| invalid("Draw", "vertex offset overflow"))?;
    let end = base
        .checked_add(size)
        .ok_or_else(|| invalid("Draw", "vertex offset overflow"))?;
    if end > bytes.len() {
        return Err(invalid(
            "Draw",
            format!(
                "vertex fetch is outside stream {stream}: stride {stride}, stream offset {stream_offset}, element offset {offset}, element size {size}, index {index}, required end {end}, available {}",
                bytes.len()
            ),
        ));
    }
    Ok(&bytes[base..end])
}

impl<'a> VertexFetch<'a> {
    pub(super) fn prepare(
        command: &'a DrawCommand,
        stream: u16,
        offset: u16,
        element_type: u8,
        max_index: u32,
    ) -> Result<Self, RenderError> {
        let data = stream_for(command, stream as u32)?;
        let size = element_size(element_type)
            .ok_or_else(|| unsupported("Draw", "unsupported vertex element type"))?
            as usize;
        let start = (data.offset as usize)
            .checked_add(offset as usize)
            .ok_or_else(|| invalid("Draw", "vertex offset overflow"))?;
        let end = (max_index as usize)
            .checked_mul(data.stride as usize)
            .and_then(|v| v.checked_add(start))
            .and_then(|v| v.checked_add(size))
            .ok_or_else(|| invalid("Draw", "vertex offset overflow"))?;
        if end > data.bytes.len() {
            return Err(invalid(
                "Draw",
                format!(
                    "vertex fetch is outside stream {stream}: stride {}, stream offset {}, element offset {offset}, element size {size}, max index {max_index}, required end {end}, available {}; primitive {}, primitives {}, indexed {}, base vertex {}, min vertex {}, vertex count {}, start {}, index format {}",
                    data.stride,
                    data.offset,
                    data.bytes.len(),
                    command.primitive,
                    command.primitive_count,
                    command.indexed,
                    command.base_vertex,
                    command.min_vertex,
                    command.num_vertices,
                    command.start_vertex,
                    command.index_format
                ),
            ));
        }
        Ok(Self {
            bytes: &data.bytes[start..],
            stride: data.stride as usize,
            size,
            element_type,
        })
    }

    fn bytes(&self, index: u32) -> &[u8] {
        let base = index as usize * self.stride;
        &self.bytes[base..base + self.size]
    }

    pub(super) fn fetch(&self, index: u32) -> Result<[f32; 4], RenderError> {
        expand_element(self.element_type, self.bytes(index))
    }
}

pub(super) fn native_vertex_format(element_type: u8) -> Option<wgpu::VertexFormat> {
    use wgpu::VertexFormat as F;
    Some(match element_type {
        D3DDECLTYPE_FLOAT1 => F::Float32,
        D3DDECLTYPE_FLOAT2 => F::Float32x2,
        D3DDECLTYPE_FLOAT3 => F::Float32x3,
        D3DDECLTYPE_FLOAT4 => F::Float32x4,
        D3DDECLTYPE_D3DCOLOR => F::Unorm8x4Bgra,
        D3DDECLTYPE_UBYTE4N => F::Unorm8x4,
        D3DDECLTYPE_SHORT2N => F::Snorm16x2,
        D3DDECLTYPE_SHORT4N => F::Snorm16x4,
        D3DDECLTYPE_USHORT2N => F::Unorm16x2,
        D3DDECLTYPE_USHORT4N => F::Unorm16x4,
        D3DDECLTYPE_FLOAT16_2 => F::Float16x2,
        D3DDECLTYPE_FLOAT16_4 => F::Float16x4,
        _ => return None,
    })
}

pub(super) enum GeometryData {
    Buffer(wgpu::Buffer),
    Stream(Arc<Vec<u8>>),
    Upload,
}

impl GeometryData {
    pub(super) fn buffer<'a>(&'a self, upload: &'a wgpu::Buffer) -> &'a wgpu::Buffer {
        match self {
            GeometryData::Buffer(buffer) => buffer,
            _ => upload,
        }
    }
}

pub(super) struct NativeStream {
    pub(super) data: GeometryData,
    pub(super) offset: u64,
    pub(super) size: u64,
}

pub(super) type NativeLayoutKey = SmallVec<[(u32, u32, LayoutAttribute, wgpu::VertexStepMode); 8]>;

pub(super) struct NativeLayout {
    pub(super) streams: SmallVec<[u32; 2]>,
    pub(super) layouts: VertexLayouts,
}

pub(super) struct NativeGeometryPlan {
    pub(super) layout: Arc<NativeLayout>,
    pub(super) topology: wgpu::PrimitiveTopology,
    pub(super) strip_format: Option<wgpu::IndexFormat>,
    pub(super) first: u64,
    pub(super) span: u64,
    pub(super) index_offset: u64,
    pub(super) index_size: u64,
    pub(super) index_format: wgpu::IndexFormat,
    pub(super) base_vertex: i32,
    pub(super) count: u32,
    pub(super) instances: u32,
}

pub(super) struct NativeGeometry {
    pub(super) vertices: SmallVec<[NativeStream; 2]>,
    pub(super) layout: Arc<NativeLayout>,
    pub(super) topology: wgpu::PrimitiveTopology,
    pub(super) strip_format: Option<wgpu::IndexFormat>,
    pub(super) index: GeometryData,
    pub(super) index_offset: u64,
    pub(super) index_size: u64,
    pub(super) index_format: wgpu::IndexFormat,
    pub(super) first_index: u32,
    pub(super) base_vertex: i32,
    pub(super) count: u32,
    pub(super) instances: u32,
}

impl NativeGeometry {
    // The box is recycled, not its old geometry sources.
    pub(super) fn release_sources(&mut self) {
        self.vertices.clear();
        self.index = GeometryData::Upload;
    }
}

pub(super) struct CachedGeometry {
    pub(super) bytes: Weak<Vec<u8>>,
    pub(super) buffer: wgpu::Buffer,
}

pub(super) struct CachedIndexBounds {
    pub(super) bytes: Weak<Vec<u8>>,
    pub(super) ranges: FastMap<(u32, u32, u32), (u32, u32)>,
}

pub(super) struct PackedVertices {
    pub(super) bytes: Vec<u8>,
    pub(super) attributes: Vec<wgpu::VertexAttribute>,
    pub(super) stride: u64,
}

pub(super) fn packed_shader_layout(
    linked: &[LinkedInput],
    canonical: bool,
) -> Result<(Vec<wgpu::VertexAttribute>, u64), RenderError> {
    let mut stride = 0;
    let mut attributes = Vec::with_capacity(linked.len());
    for input in linked {
        let format = if canonical {
            None
        } else {
            native_vertex_format(input.element_type)
        }
        .unwrap_or(wgpu::VertexFormat::Float32x4);
        attributes.push(wgpu::VertexAttribute {
            format,
            offset: stride,
            shader_location: input.location,
        });
        stride += format.size();
    }
    if canonical {
        let target = crate::shader::uber::VERTEX_STRIDE;
        if stride > target {
            return Err(invalid("Draw", "canonical vertex input capacity exceeded"));
        }
        while attributes.len() < crate::shader::uber::VERTEX_INPUTS as usize {
            attributes.push(wgpu::VertexAttribute {
                format: wgpu::VertexFormat::Float32x4,
                offset: attributes.len() as u64 * 16,
                shader_location: attributes.len() as u32,
            });
        }
        stride = target;
    }
    Ok((attributes, stride))
}

pub(super) fn pack_shader_vertices(
    command: &DrawCommand,
    linked: &[LinkedInput],
    order: &[u32],
    canonical: bool,
) -> Result<PackedVertices, RenderError> {
    struct Copy<'a> {
        fetch: VertexFetch<'a>,
        constant: Option<[f32; 4]>,
        native: bool,
        stream: u16,
        offset: usize,
    }
    let mut copies: Vec<Copy<'_>> = Vec::with_capacity(linked.len());
    let (attributes, stride) = packed_shader_layout(linked, canonical)?;
    let mut copied_stride = 0u64;
    let max_index = order.iter().copied().max();
    for input in linked {
        let native = (!canonical)
            .then(|| native_vertex_format(input.element_type))
            .flatten();
        copied_stride += native.unwrap_or(wgpu::VertexFormat::Float32x4).size();
        if let Some(max_index) = max_index {
            let fetch = VertexFetch::prepare(
                command,
                input.stream,
                input.offset,
                input.element_type,
                max_index,
            )?;
            if let Some(last) = copies.last_mut() {
                if native.is_some()
                    && last.native
                    && last.stream == input.stream
                    && last.offset + last.fetch.size == input.offset as usize
                {
                    last.fetch.size += fetch.size;
                    continue;
                }
            }
            // The indexed-instancing reference path uses stride zero for
            // per-instance streams. Decode these once for this draw, rather
            // than once per vertex (including repeated indices).
            let constant = if !order.is_empty() && native.is_none() && fetch.stride == 0 {
                Some(fetch.fetch(0)?)
            } else {
                None
            };
            copies.push(Copy {
                fetch,
                constant,
                native: native.is_some(),
                stream: input.stream,
                offset: input.offset as usize,
            });
        }
    }
    let padding = (stride - copied_stride) as usize;
    let total = order
        .len()
        .checked_mul(stride as usize)
        .ok_or_else(|| invalid("Draw", "vertex buffer size overflow"))?;
    let mut bytes = Vec::new();
    bytes
        .try_reserve_exact(total)
        .map_err(|_| RenderError::out_of_memory("Draw", "vertex repack allocation failed"))?;
    if let [copy] = copies.as_slice() {
        if copy.native
            && copy.fetch.stride == copy.fetch.size
            && order
                .windows(2)
                .all(|pair| u64::from(pair[0]) + 1 == u64::from(pair[1]))
        {
            if let Some(&first) = order.first() {
                let start = first as usize * copy.fetch.stride;
                bytes.extend_from_slice(&copy.fetch.bytes[start..start + total]);
            }
            return Ok(PackedVertices {
                bytes,
                attributes,
                stride,
            });
        }
    }
    for &index in order {
        for copy in &copies {
            if copy.native {
                bytes.extend_from_slice(copy.fetch.bytes(index));
            } else if let Some(value) = &copy.constant {
                append_f32_le(&mut bytes, value);
            } else {
                append_f32_le(&mut bytes, &copy.fetch.fetch(index)?);
            }
        }
        bytes.resize(bytes.len() + padding, 0);
    }
    Ok(PackedVertices {
        bytes,
        attributes,
        stride,
    })
}

pub(super) fn native_topology(command: &DrawCommand) -> Option<wgpu::PrimitiveTopology> {
    if !command.indexed {
        return None;
    }
    Some(match command.primitive {
        D3DPT_POINTLIST => wgpu::PrimitiveTopology::PointList,
        D3DPT_LINELIST => wgpu::PrimitiveTopology::LineList,
        D3DPT_LINESTRIP => wgpu::PrimitiveTopology::LineStrip,
        D3DPT_TRIANGLELIST => wgpu::PrimitiveTopology::TriangleList,
        D3DPT_TRIANGLESTRIP => wgpu::PrimitiveTopology::TriangleStrip,
        _ => return None,
    })
}

pub(super) fn native_layout(
    gpu: &D3d9Gpu,
    draw: &mut D3d9DrawState,
    command: &DrawCommand,
    linked: &[LinkedInput],
    allow_raw_inputs: bool,
    instance_streams: &[u32],
) -> Result<Option<Arc<NativeLayout>>, RenderError> {
    let mut key = NativeLayoutKey::new();
    for input in linked {
        let format = if allow_raw_inputs && input.element_type == D3DDECLTYPE_UBYTE4 {
            Some(wgpu::VertexFormat::Uint8x4)
        } else {
            native_vertex_format(input.element_type)
        };
        let Some(format) = format else {
            return Ok(None);
        };
        let stream_id = u32::from(input.stream);
        let stream = stream_for(command, stream_id)?;
        if stream.stride == 0
            || stream.stride % 4 != 0
            || stream.offset % 4 != 0
            || stream.stride > gpu.limits().max_vertex_buffer_array_stride
        {
            return Ok(None);
        }
        let stride = stream.stride;
        if u64::from(input.offset) % format.size().min(4) != 0
            || u64::from(input.offset) + format.size() > u64::from(stride)
        {
            return Ok(None);
        }
        key.push((
            stream_id,
            stride,
            LayoutAttribute {
                format,
                offset: u32::from(input.offset),
                location: input.location,
            },
            if instance_streams.contains(&stream_id) {
                wgpu::VertexStepMode::Instance
            } else {
                wgpu::VertexStepMode::Vertex
            },
        ));
    }
    Ok(Some(match draw.native_layouts.get(&key) {
        Some(layout) => {
            stats::record(|s| s.native_layout_hits += 1);
            Arc::clone(layout)
        }
        None => {
            stats::record(|s| s.native_layout_misses += 1);
            let mut streams = SmallVec::new();
            let mut layouts = VertexLayouts::new();
            for &(stream, stride, attribute, step_mode) in &key {
                let slot = match streams.iter().position(|id| *id == stream) {
                    Some(slot) => slot,
                    None => {
                        streams.push(stream);
                        layouts.push((u64::from(stride), VertexAttributes::new(), step_mode));
                        streams.len() - 1
                    }
                };
                layouts[slot].1.push(attribute);
            }
            if streams.len() as u32 > gpu.limits().max_vertex_buffers {
                return Ok(None);
            }
            let layout = Arc::new(NativeLayout { streams, layouts });
            let evicted = draw.native_layouts.insert(key, Arc::clone(&layout), 0);
            stats::record(|s| s.native_layout_evictions += evicted as u64);
            layout
        }
    }))
}

pub(super) fn raw_input_mask(linked: &[LinkedInput]) -> Option<u16> {
    linked
        .iter()
        .filter(|input| input.element_type == D3DDECLTYPE_UBYTE4)
        .try_fold(0u16, |mask, input| {
            Some(mask | 1u16.checked_shl(input.location)?)
        })
}

type NativeShape = SmallVec<[(u32, u32); 2]>;

pub(super) struct LinkPlan {
    linked: Arc<[LinkedInput]>,
    raw_inputs: Option<u16>,
    streams: SmallVec<[u32; 2]>,
    native: Option<(NativeShape, Option<Arc<NativeLayout>>)>,
}

impl D3d9DrawState {
    pub(super) fn link_plan(
        &mut self,
        key: LinkKey,
        declaration: &[VertexElement],
        program: &wgsl::Program,
    ) -> Result<(Arc<[LinkedInput]>, Option<u16>), RenderError> {
        if let Some(plan) = self.link_plans.get(&key) {
            return Ok((Arc::clone(&plan.linked), plan.raw_inputs));
        }
        let mut linked = Vec::new();
        link_inputs(declaration, program, &mut linked)?;
        if key.2 {
            linked.sort_by_key(|input| input.location);
        }
        let mut streams = SmallVec::new();
        for input in &linked {
            if !streams.contains(&u32::from(input.stream)) {
                streams.push(u32::from(input.stream));
            }
        }
        let plan = LinkPlan {
            raw_inputs: raw_input_mask(&linked),
            linked: linked.into(),
            streams,
            native: None,
        };
        let result = (Arc::clone(&plan.linked), plan.raw_inputs);
        if self.link_plans.len() >= 1024 {
            self.link_plans.clear();
        }
        self.link_plans.insert(key, plan);
        Ok(result)
    }

    pub(super) fn linked_native_layout(
        &mut self,
        gpu: &D3d9Gpu,
        key: LinkKey,
        command: &DrawCommand,
    ) -> Result<Option<Arc<NativeLayout>>, RenderError> {
        let plan = &self.link_plans[&key];
        let shape = plan
            .streams
            .iter()
            .map(|&stream| {
                command
                    .streams
                    .iter()
                    .find(|s| s.stream == stream)
                    .map(|s| (s.stride, s.offset % 4))
            })
            .collect::<Option<NativeShape>>();
        if let (Some(shape), Some((cached, layout))) = (&shape, &plan.native) {
            if shape == cached {
                return Ok(layout.clone());
            }
        }
        let linked = Arc::clone(&plan.linked);
        let layout = native_layout(gpu, self, command, &linked, true, &[])?;
        if let Some(shape) = shape {
            self.link_plans.get_mut(&key).unwrap().native = Some((shape, layout.clone()));
        }
        Ok(layout)
    }
}

fn fetch_fits(command: &DrawCommand, input: &LinkedInput, max_index: u32) -> bool {
    let Some(data) = command
        .streams
        .iter()
        .find(|s| s.stream == u32::from(input.stream))
    else {
        return false;
    };
    let Some(size) = element_size(input.element_type) else {
        return false;
    };
    u64::from(max_index) * u64::from(data.stride)
        + u64::from(data.offset)
        + u64::from(input.offset)
        + u64::from(size)
        <= data.bytes.len() as u64
}

pub(super) fn plan_native_geometry(
    draw: &mut D3d9DrawState,
    command: &DrawCommand,
    linked: &[LinkedInput],
    topology: wgpu::PrimitiveTopology,
    layout: Arc<NativeLayout>,
    instances: u32,
) -> Result<Option<NativeGeometryPlan>, RenderError> {
    if !matches!(command.index_format, 101 | 102) {
        return Err(invalid("Draw", "invalid index format"));
    }
    let count = primitive_vertex_count(command.primitive, command.primitive_count)?;
    if count == 0 {
        return Ok(None);
    }
    let start = command.start_vertex as usize;
    let end = start
        .checked_add(count as usize)
        .ok_or_else(|| invalid("Draw", "index range overflow"))?;
    if end > index_count(command.index_format, &command.index_bytes) {
        return Err(invalid("Draw", "index range exceeds the index stream"));
    }
    let (min_raw, max_raw) = draw.index_bounds(command, count);
    let max_index = i64::from(max_raw) + i64::from(command.base_vertex);
    if i64::from(min_raw) + i64::from(command.base_vertex) < 0 || max_index > i64::from(u32::MAX) {
        return Err(invalid(
            "Draw",
            "index plus base vertex is outside the vertex window",
        ));
    }
    let max_index = max_index as u32;
    if instances == 1 {
        if !linked
            .iter()
            .all(|input| fetch_fits(command, input, max_index))
        {
            for input in linked {
                VertexFetch::prepare(
                    command,
                    input.stream,
                    input.offset,
                    input.element_type,
                    max_index,
                )?;
            }
        }
    } else {
        for input in linked {
            let slot = layout
                .streams
                .iter()
                .position(|&stream| stream == u32::from(input.stream))
                .expect("linked input has a native buffer");
            let last = if layout.layouts[slot].2 == wgpu::VertexStepMode::Instance {
                instances
                    .checked_sub(1)
                    .ok_or_else(|| invalid("Draw", "zero instances"))?
            } else {
                max_index
            };
            if !fetch_fits(command, input, last) {
                VertexFetch::prepare(
                    command,
                    input.stream,
                    input.offset,
                    input.element_type,
                    last,
                )?;
            }
        }
    }
    let strip = matches!(
        topology,
        wgpu::PrimitiveTopology::TriangleStrip | wgpu::PrimitiveTopology::LineStrip
    );
    let (index_stride, index_format, restart) = if command.index_format == 101 {
        (2, wgpu::IndexFormat::Uint16, u32::from(u16::MAX))
    } else {
        (4, wgpu::IndexFormat::Uint32, u32::MAX)
    };
    if (strip && max_raw >= restart) || max_raw > i32::MAX as u32 {
        return Ok(None);
    }
    let first = (i64::from(command.base_vertex) + i64::from(min_raw)) as u64;
    let span = u64::from(max_raw - min_raw + 1);
    Ok(Some(NativeGeometryPlan {
        layout,
        topology,
        strip_format: strip.then_some(index_format),
        first,
        span,
        index_offset: start as u64 * index_stride,
        index_size: u64::from(count) * index_stride,
        index_format,
        base_vertex: -(min_raw as i32),
        count,
        instances,
    }))
}

pub(super) fn upload_native_geometry(
    gpu: &D3d9Gpu,
    draw: &mut D3d9DrawState,
    command: &DrawCommand,
    plan: NativeGeometryPlan,
) -> Result<Box<NativeGeometry>, RenderError> {
    let index = draw.geometry_source(gpu, &command.index_bytes)?;
    let mut vertices: SmallVec<[NativeStream; 2]> = SmallVec::new();
    for (&stream_id, (_, _, step_mode)) in plan.layout.streams.iter().zip(&plan.layout.layouts) {
        let stream = stream_for(command, stream_id)?;
        let stride = u64::from(stream.stride);
        let (first, span) = if *step_mode == wgpu::VertexStepMode::Instance {
            (0, u64::from(plan.instances))
        } else {
            (plan.first, plan.span)
        };
        let offset = u64::from(stream.offset) + first * stride;
        let data = draw.geometry_source(gpu, &stream.bytes)?;
        let size = if matches!(data, GeometryData::Stream(_)) {
            span * stride
        } else {
            stream.bytes.len() as u64 - offset
        };
        vertices.push(NativeStream { data, offset, size });
    }
    let mut base_vertex = plan.base_vertex;
    let whole_vertex = i64::from(base_vertex) + plan.first as i64;
    if (0..=i64::from(i32::MAX)).contains(&whole_vertex)
        && vertices
            .iter()
            .all(|vertex| matches!(vertex.data, GeometryData::Buffer(_)))
    {
        for (vertex, &stream_id) in vertices.iter_mut().zip(&plan.layout.streams) {
            let stream = stream_for(command, stream_id)?;
            vertex.offset = u64::from(stream.offset);
            vertex.size = stream.bytes.len() as u64 - vertex.offset;
        }
        base_vertex = whole_vertex as i32;
    }
    let (index_offset, index_size, first_index) = match &index {
        GeometryData::Buffer(buffer) => {
            let stride = if plan.index_format == wgpu::IndexFormat::Uint16 {
                2
            } else {
                4
            };
            (0, buffer.size(), (plan.index_offset / stride) as u32)
        }
        _ => (plan.index_offset, plan.index_size, 0),
    };
    let geometry = NativeGeometry {
        vertices,
        layout: plan.layout,
        topology: plan.topology,
        strip_format: plan.strip_format,
        index,
        index_offset,
        index_size,
        index_format: plan.index_format,
        first_index,
        base_vertex,
        count: plan.count,
        instances: plan.instances,
    };
    Ok(match draw.native_geometry_pool.pop() {
        Some(mut slot) => {
            *slot = geometry;
            slot
        }
        None => Box::new(geometry),
    })
}

impl D3d9DrawState {
    fn index_bounds(&mut self, command: &DrawCommand, count: u32) -> (u32, u32) {
        let key = Arc::as_ptr(&command.index_bytes) as usize;
        let range = (command.start_vertex, count, command.index_format);
        if let Some(&bounds) = self
            .index_bounds
            .get(&key)
            .and_then(|cached| cached.ranges.get(&range))
        {
            stats::record(|s| s.index_hits += 1);
            return bounds;
        }
        stats::record(|s| {
            s.index_misses += 1;
            s.index_scanned += u64::from(count);
            s.index_new_buffers += u64::from(!self.index_bounds.contains_key(&key));
        });
        let mut min = u32::MAX;
        let mut max = 0;
        let start = command.start_vertex as usize;
        for index in start..start + count as usize {
            let raw = indexed_vertex_index(&command.index_bytes, command.index_format, index);
            min = min.min(raw);
            max = max.max(raw);
        }
        if !self.index_bounds.contains_key(&key) {
            if self.index_bounds.len() >= 4096 {
                let mut removed = 0;
                let mut evicted = 0;
                for _ in 0..256 {
                    let oldest = self.index_bounds_order.pop_front().unwrap();
                    let cached = self.index_bounds.remove(&oldest).unwrap();
                    if cached.bytes.strong_count() == 0 {
                        removed += 1;
                    } else {
                        evicted += 1;
                    }
                }
                stats::record(|s| {
                    s.index_cleanup_scans += 1;
                    s.index_cleanup_entries += 256;
                    s.index_cleanup_removed += removed;
                    s.index_buffer_evictions += evicted;
                });
            }
            self.index_bounds_order.push_back(key);
        }
        let cached = self
            .index_bounds
            .entry(key)
            .or_insert_with(|| CachedIndexBounds {
                bytes: Arc::downgrade(&command.index_bytes),
                ranges: FastMap::default(),
            });
        if cached.ranges.len() >= 256 {
            stats::record(|s| s.index_range_evictions += 1);
            evict_one(&mut cached.ranges);
        }
        cached.ranges.insert(range, (min, max));
        (min, max)
    }

    pub(super) fn geometry_source(
        &mut self,
        gpu: &D3d9Gpu,
        bytes: &Arc<Vec<u8>>,
    ) -> Result<GeometryData, RenderError> {
        self.geometry_source_with_budget(gpu, bytes, geometry_budget())
    }

    fn geometry_source_with_budget(
        &mut self,
        gpu: &D3d9Gpu,
        bytes: &Arc<Vec<u8>>,
        budget: u64,
    ) -> Result<GeometryData, RenderError> {
        let size = geometry_allocation_size(bytes.len());
        if budget == 0 || size > budget || size > gpu.limits().max_buffer_size {
            stats::record(|s| s.geometry_budget_streams += 1);
            return Ok(GeometryData::Stream(Arc::clone(bytes)));
        }
        let key = Arc::as_ptr(bytes) as usize;
        if let Some(cached) = self.geometry.get(&key) {
            return Ok(GeometryData::Buffer(cached.buffer.clone()));
        }
        match self.geometry_seen.get(&key) {
            Some((seen, frame)) if seen.strong_count() != 0 => {
                if *frame == self.frame {
                    return Ok(GeometryData::Stream(Arc::clone(bytes)));
                }
                self.geometry_seen.remove(&key);
                return self
                    .geometry_buffer(gpu, bytes, budget)
                    .map(GeometryData::Buffer);
            }
            _ => {}
        }
        self.remember_geometry_source(bytes);
        Ok(GeometryData::Stream(Arc::clone(bytes)))
    }

    fn remember_geometry_source(&mut self, bytes: &Arc<Vec<u8>>) {
        if self.geometry_seen.len() < GEOMETRY_CACHE_ENTRIES {
            self.geometry_seen.insert(
                Arc::as_ptr(bytes) as usize,
                (Arc::downgrade(bytes), self.frame),
            );
        }
    }

    pub(super) fn reclaim_dead_index_bounds(&mut self) {
        let before = self.index_bounds.len();
        if before == 0 {
            return;
        }
        self.index_bounds
            .retain(|_, cached| cached.bytes.strong_count() != 0);
        self.index_bounds_order
            .retain(|key| self.index_bounds.contains_key(key));
        stats::record(|s| {
            s.index_cleanup_scans += 1;
            s.index_cleanup_entries += before as u64;
            s.index_cleanup_removed += (before - self.index_bounds.len()) as u64;
        });
    }

    pub(super) fn reclaim_dead_geometry(&mut self) {
        let before = self.geometry.len();
        let bytes_before = self.geometry_bytes;
        self.geometry
            .retain(|_, cached| cached.bytes.strong_count() != 0);
        self.geometry_bytes = self
            .geometry
            .values()
            .map(|cached| cached.buffer.size())
            .sum();
        self.geometry_seen
            .retain(|_, (seen, _)| seen.strong_count() != 0);
        stats::record(|s| {
            s.geometry_reclaimed_entries += (before - self.geometry.len()) as u64;
            s.geometry_reclaimed_bytes += bytes_before.saturating_sub(self.geometry_bytes);
        });
    }

    fn geometry_buffer(
        &mut self,
        gpu: &D3d9Gpu,
        bytes: &Arc<Vec<u8>>,
        budget: u64,
    ) -> Result<wgpu::Buffer, RenderError> {
        let key = Arc::as_ptr(bytes) as usize;
        if let Some(cached) = self.geometry.get(&key) {
            return Ok(cached.buffer.clone());
        }
        let size = geometry_allocation_size(bytes.len());
        if size > gpu.limits().max_buffer_size || size > budget {
            return Err(RenderError::out_of_memory(
                "Draw",
                "geometry exceeds the persistent buffer budget",
            ));
        }
        if self.geometry_bytes.saturating_add(size) > budget
            || self.geometry.len() >= GEOMETRY_CACHE_ENTRIES
        {
            self.reclaim_dead_geometry();
            if self.geometry_bytes.saturating_add(size) > budget
                || self.geometry.len() >= GEOMETRY_CACHE_ENTRIES
            {
                self.geometry.clear();
                self.geometry_bytes = 0;
            }
        }
        let buffer = gpu.validate("Draw", || {
            Ok(make_buffer(
                gpu,
                "d3d9-geometry",
                bytes,
                wgpu::BufferUsages::VERTEX | wgpu::BufferUsages::INDEX,
            ))
        })?;
        if trace_compilation() {
            self.geometry_upload_bytes += bytes.len() as u64;
        }
        self.geometry_bytes += buffer.size();
        stats::record(|s| {
            s.geometry_buffer_creates += 1;
            s.geometry_buffer_bytes += buffer.size();
        });
        self.geometry.insert(
            key,
            CachedGeometry {
                bytes: Arc::downgrade(bytes),
                buffer: buffer.clone(),
            },
        );
        Ok(buffer)
    }
}

#[cfg(test)]
mod lifetime_tests {
    use super::*;

    #[test]
    fn recycling_native_geometry_drops_owned_source_references() {
        let source = Arc::new(vec![1u8; 64]);
        let weak = Arc::downgrade(&source);
        let mut geometry = NativeGeometry {
            vertices: smallvec![NativeStream {
                data: GeometryData::Stream(Arc::clone(&source)),
                offset: 0,
                size: 64,
            }],
            layout: Arc::new(NativeLayout {
                streams: SmallVec::new(),
                layouts: VertexLayouts::new(),
            }),
            topology: wgpu::PrimitiveTopology::TriangleList,
            strip_format: None,
            index: GeometryData::Stream(Arc::clone(&source)),
            index_offset: 0,
            index_size: 6,
            index_format: wgpu::IndexFormat::Uint16,
            first_index: 0,
            base_vertex: 0,
            count: 3,
            instances: 1,
        };
        drop(source);
        assert_eq!(weak.strong_count(), 2);
        geometry.release_sources();
        assert_eq!(weak.strong_count(), 0);
        assert!(geometry.vertices.is_empty());
        assert!(matches!(geometry.index, GeometryData::Upload));
        geometry.release_sources();
    }

    #[test]
    fn reclaim_drops_dead_gpu_cache_entries_but_keeps_live_entries() {
        use super::super::super::*;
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
        let gpu = device.resource_gpu().unwrap();
        let mut draw = D3d9DrawState::default();
        let live = Arc::new(vec![1u8; 64]);
        let dead = Arc::new(vec![2u8; 128]);
        let live_buffer = draw
            .geometry_buffer(gpu, &live, GEOMETRY_CACHE_DEFAULT_BYTES)
            .unwrap();
        let retained = draw
            .geometry_buffer(gpu, &dead, GEOMETRY_CACHE_DEFAULT_BYTES)
            .unwrap();
        assert_eq!(draw.geometry.len(), 2);
        assert_eq!(draw.geometry_bytes, live_buffer.size() + retained.size());
        drop(dead);
        draw.reclaim_dead_geometry();
        assert_eq!(draw.geometry.len(), 1);
        assert_eq!(draw.geometry_bytes, live_buffer.size());
        assert_eq!(retained.size(), 128);
        assert_eq!(
            draw.geometry_buffer(gpu, &live, GEOMETRY_CACHE_DEFAULT_BYTES)
                .unwrap(),
            live_buffer
        );
        drop(live);
        draw.reclaim_dead_geometry();
        assert!(draw.geometry.is_empty());
        assert_eq!(draw.geometry_bytes, 0);
    }

    #[test]
    fn reclaim_removes_only_dead_seen_sources() {
        let mut draw = D3d9DrawState::default();
        let live = Arc::new(vec![1u8]);
        let dead = Arc::new(vec![2u8]);
        draw.geometry_seen
            .insert(Arc::as_ptr(&live) as usize, (Arc::downgrade(&live), 0));
        draw.geometry_seen
            .insert(Arc::as_ptr(&dead) as usize, (Arc::downgrade(&dead), 0));
        drop(dead);
        draw.reclaim_dead_geometry();
        assert_eq!(draw.geometry_seen.len(), 1);
        assert!(
            draw.geometry_seen
                .contains_key(&(Arc::as_ptr(&live) as usize))
        );
        assert_eq!(draw.geometry_bytes, 0);
    }
}

#[cfg(test)]
mod constant_instance_pack_tests {
    use super::*;

    #[test]
    fn zero_stride_decoded_fields_match_expanded_vertex_streams() {
        let varying: Vec<u8> = [1.0f32, 2.0, 3.0]
            .into_iter()
            .flat_map(f32::to_le_bytes)
            .collect();
        let constant = [7u8, 21, 129, 255];
        let command = DrawCommand {
            primitive: D3DPT_TRIANGLELIST,
            primitive_count: 2,
            start_vertex: 0,
            base_vertex: 0,
            indexed: true,
            index_format: 101,
            index_bytes: Arc::new(Vec::new()),
            min_vertex: 0,
            num_vertices: 3,
            streams: smallvec::smallvec![
                StreamData {
                    stream: 0,
                    stride: 4,
                    offset: 0,
                    bytes: Arc::new(varying)
                },
                StreamData {
                    stream: 1,
                    stride: 0,
                    offset: 4,
                    bytes: Arc::new([&[0u8; 4][..], &constant[..]].concat())
                },
            ],
        };
        let linked = [
            LinkedInput {
                location: 0,
                stream: 0,
                offset: 0,
                element_type: D3DDECLTYPE_FLOAT1,
            },
            LinkedInput {
                location: 1,
                stream: 1,
                offset: 0,
                element_type: D3DDECLTYPE_UBYTE4,
            },
        ];
        let order = [2, 0, 1, 2, 1, 0];
        let mut expanded = command.clone();
        expanded.streams[1].stride = 4;
        expanded.streams[1].offset = 0;
        expanded.streams[1].bytes = Arc::new(constant.repeat(3));
        for canonical in [false, true] {
            let actual = pack_shader_vertices(&command, &linked, &order, canonical).unwrap();
            let expected = pack_shader_vertices(&expanded, &linked, &order, canonical).unwrap();
            assert_eq!(actual.bytes, expected.bytes);
            assert_eq!(actual.stride, expected.stride);
            assert_eq!(actual.attributes, expected.attributes);
            let empty = pack_shader_vertices(&command, &linked, &[], canonical).unwrap();
            assert!(empty.bytes.is_empty());
            let mut short = command.clone();
            short.streams[1].offset = 5;
            assert!(pack_shader_vertices(&short, &linked, &order, canonical).is_err());
            let empty_short = pack_shader_vertices(&short, &linked, &[], canonical).unwrap();
            assert!(empty_short.bytes.is_empty());
        }
    }
}

#[cfg(test)]
mod native_instance_tests {
    use super::*;
    use crate::backend::GpuContext;

    fn command() -> (DrawCommand, [LinkedInput; 3]) {
        let mut positions = vec![0; 4];
        append_f32_le(&mut positions, &[-0.4, -0.5, 0.4, -0.5, 0.0, 0.5]);
        let mut instances = vec![0; 4];
        append_f32_le(&mut instances, &[-0.5, 0.0, 1.0, 0.0, 0.0, 1.0]);
        append_f32_le(&mut instances, &[0.5, 0.0, 0.0, 1.0, 0.0, 1.0]);
        (
            DrawCommand {
                primitive: D3DPT_TRIANGLELIST,
                primitive_count: 1,
                start_vertex: 1,
                base_vertex: -1,
                indexed: true,
                index_format: 101,
                index_bytes: Arc::new(
                    [0u16, 1, 2, 3]
                        .into_iter()
                        .flat_map(u16::to_le_bytes)
                        .collect(),
                ),
                min_vertex: 1,
                num_vertices: 3,
                streams: smallvec![
                    StreamData {
                        stream: 0,
                        stride: 8,
                        offset: 4,
                        bytes: Arc::new(positions)
                    },
                    StreamData {
                        stream: 1,
                        stride: 24,
                        offset: 4,
                        bytes: Arc::new(instances)
                    },
                ],
            },
            [
                LinkedInput {
                    location: 0,
                    stream: 0,
                    offset: 0,
                    element_type: D3DDECLTYPE_FLOAT2,
                },
                LinkedInput {
                    location: 1,
                    stream: 1,
                    offset: 0,
                    element_type: D3DDECLTYPE_FLOAT2,
                },
                LinkedInput {
                    location: 2,
                    stream: 1,
                    offset: 8,
                    element_type: D3DDECLTYPE_FLOAT4,
                },
            ],
        )
    }

    #[test]
    fn native_instance_layout_and_geometry_match_two_separate_gpu_draws() {
        let context = pollster::block_on(GpuContext::new_headless_d3d9()).expect("headless GPU");
        let gpu = D3d9Gpu::from_context(&context);
        let mut draw = D3d9DrawState::default();
        let (command, linked) = command();
        let layout = native_layout(&gpu, &mut draw, &command, &linked, true, &[1])
            .unwrap()
            .unwrap();
        let ordinary = native_layout(&gpu, &mut draw, &command, &linked, true, &[])
            .unwrap()
            .unwrap();
        assert_ne!(layout.layouts, ordinary.layouts);
        assert_eq!(layout.layouts[0].2, wgpu::VertexStepMode::Vertex);
        assert_eq!(layout.layouts[1].2, wgpu::VertexStepMode::Instance);
        assert!(Arc::ptr_eq(
            &layout,
            &native_layout(&gpu, &mut draw, &command, &linked, true, &[1])
                .unwrap()
                .unwrap()
        ));
        let plan = plan_native_geometry(
            &mut draw,
            &command,
            &linked,
            wgpu::PrimitiveTopology::TriangleList,
            Arc::clone(&layout),
            2,
        )
        .unwrap()
        .unwrap();
        assert_eq!(plan.first, 0);
        assert_eq!(plan.span, 3);
        assert_eq!(plan.instances, 2);
        draw.geometry_buffer(&gpu, &command.index_bytes, GEOMETRY_CACHE_DEFAULT_BYTES)
            .unwrap();
        for stream in &command.streams {
            draw.geometry_buffer(&gpu, &stream.bytes, GEOMETRY_CACHE_DEFAULT_BYTES)
                .unwrap();
        }
        let geometry = upload_native_geometry(&gpu, &mut draw, &command, plan).unwrap();
        assert_eq!(geometry.vertices[0].offset, 4);
        assert_eq!(geometry.vertices[1].offset, 4);
        assert_eq!(geometry.first_index, 1);
        assert_eq!(geometry.base_vertex, -1);

        let source = "struct Out { @builtin(position) p:vec4<f32>, @location(0) c:vec4<f32> } @vertex fn vs_main(@location(0) p:vec2<f32>, @location(1) d:vec2<f32>, @location(2) c:vec4<f32>)->Out { var o:Out; o.p=vec4<f32>(p+d,0.0,1.0); o.c=c; return o; } @fragment fn ps_main(input:Out)->@location(0) vec4<f32>{return input.c;}";
        let shader = draw.shader(&gpu, source).unwrap();
        let layout = BindingLayouts::create(&gpu.device, &[], false, "native-instance-test");
        let group = gpu.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: None,
            layout: &layout.uniforms,
            entries: &[],
        });
        let pipeline = PipelineKey {
            entry_points: ["vs_main", "ps_main"],
            modules: [shader.clone(), shader],
            layout,
            buffers: geometry.layout.layouts.clone(),
            target: Some(wgpu::ColorTargetState {
                format: wgpu::TextureFormat::Bgra8Unorm,
                blend: None,
                write_mask: wgpu::ColorWrites::ALL,
            }),
            primitive: Default::default(),
            depth: None,
            multisample: Default::default(),
        };
        let pipeline = gpu
            .validate("native-instance-test", || {
                Ok(pipeline.create(&gpu.device, "native-instance-test", None))
            })
            .unwrap();
        let render = |instanced: bool| {
            let texture = gpu
                .create_texture(
                    32,
                    16,
                    1,
                    1,
                    wgpu::TextureFormat::Bgra8Unorm,
                    wgpu::TextureDimension::D2,
                    wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::COPY_SRC,
                )
                .unwrap();
            let view = texture.create_view(&Default::default());
            gpu.record(|encoder, _| {
                let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                    label: None,
                    color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                        view: &view,
                        resolve_target: None,
                        depth_slice: None,
                        ops: wgpu::Operations {
                            load: wgpu::LoadOp::Clear(wgpu::Color::BLACK),
                            store: wgpu::StoreOp::Store,
                        },
                    })],
                    depth_stencil_attachment: None,
                    timestamp_writes: None,
                    occlusion_query_set: None,
                    multiview_mask: None,
                });
                pass.set_pipeline(&pipeline);
                pass.set_bind_group(0, &group, &[]);
                let GeometryData::Buffer(index) = &geometry.index else {
                    panic!("cached index");
                };
                pass.set_index_buffer(
                    index.slice(geometry.index_offset..geometry.index_offset + geometry.index_size),
                    geometry.index_format,
                );
                let GeometryData::Buffer(vertex) = &geometry.vertices[0].data else {
                    panic!("cached vertex");
                };
                let GeometryData::Buffer(instance) = &geometry.vertices[1].data else {
                    panic!("cached instance");
                };
                let v = &geometry.vertices[0];
                let i = &geometry.vertices[1];
                pass.set_vertex_buffer(0, vertex.slice(v.offset..v.offset + v.size));
                let range = geometry.first_index..geometry.first_index + geometry.count;
                if instanced {
                    pass.set_vertex_buffer(1, instance.slice(i.offset..i.offset + i.size));
                    pass.draw_indexed(range, geometry.base_vertex, 0..geometry.instances);
                } else {
                    for n in 0..2u64 {
                        let start = i.offset + n * 24;
                        pass.set_vertex_buffer(1, instance.slice(start..start + 24));
                        pass.draw_indexed(range.clone(), geometry.base_vertex, 0..1);
                    }
                }
            });
            let mut out = vec![0; 32 * 16 * 4];
            gpu.read_texture(
                &texture,
                super::super::super::D3DFMT_A8R8G8B8,
                0,
                32,
                16,
                1,
                0,
                false,
                &mut out,
            )
            .unwrap();
            out
        };
        let native = render(true);
        assert_eq!(native, render(false));
        assert!(native.chunks_exact(4).any(|p| p == [0, 0, 255, 255]));
        assert!(native.chunks_exact(4).any(|p| p == [0, 255, 0, 255]));
    }

    #[test]
    fn native_instance_plan_checks_instance_range_not_vertex_range() {
        let context = pollster::block_on(GpuContext::new_headless_d3d9()).expect("headless GPU");
        let gpu = D3d9Gpu::from_context(&context);
        let mut draw = D3d9DrawState::default();
        let (mut command, linked) = command();
        let layout = native_layout(&gpu, &mut draw, &command, &linked, true, &[1])
            .unwrap()
            .unwrap();
        let plan = plan_native_geometry(
            &mut draw,
            &command,
            &linked,
            wgpu::PrimitiveTopology::TriangleList,
            Arc::clone(&layout),
            2,
        )
        .unwrap()
        .unwrap();
        let geometry = upload_native_geometry(&gpu, &mut draw, &command, plan).unwrap();
        assert_eq!(geometry.vertices[0].size, 24);
        assert_eq!(geometry.vertices[1].size, 48);
        assert!(
            plan_native_geometry(
                &mut draw,
                &command,
                &linked,
                wgpu::PrimitiveTopology::TriangleList,
                Arc::clone(&layout),
                3
            )
            .is_err()
        );
        command.streams[1].offset = 5;
        assert!(
            native_layout(&gpu, &mut draw, &command, &linked, true, &[1])
                .unwrap()
                .is_none()
        );
    }
}

#[cfg(test)]
mod geometry_budget_tests {
    use super::*;
    use crate::backend::GpuContext;

    #[test]
    fn budget_is_bounded_and_accounts_for_buffer_padding() {
        assert_eq!(parse_geometry_budget(None), 128 << 20);
        assert_eq!(parse_geometry_budget(Some("0")), 0);
        assert_eq!(parse_geometry_budget(Some("32")), 32 << 20);
        for invalid in ["129", "-1", "", "abc"] {
            assert_eq!(parse_geometry_budget(Some(invalid)), 128 << 20);
        }
        assert_eq!(geometry_allocation_size(0), 16);
        assert_eq!(geometry_allocation_size(1), 4);
        assert_eq!(geometry_allocation_size(5), 8);
    }

    #[test]
    fn oversized_sources_stream_without_promotion_or_eviction() {
        let context = pollster::block_on(GpuContext::new_headless_d3d9()).expect("headless GPU");
        let gpu = D3d9Gpu::from_context(&context);
        let mut draw = D3d9DrawState::default();
        let small = Arc::new(vec![1; 5]);
        let large = Arc::new(vec![2; 9]);
        assert!(matches!(
            draw.geometry_source_with_budget(&gpu, &small, 8).unwrap(),
            GeometryData::Stream(_)
        ));
        draw.frame += 1;
        assert!(matches!(
            draw.geometry_source_with_budget(&gpu, &small, 8).unwrap(),
            GeometryData::Buffer(_)
        ));
        assert_eq!(draw.geometry_bytes, 8);
        for _ in 0..3 {
            draw.frame += 1;
            assert!(matches!(
                draw.geometry_source_with_budget(&gpu, &large, 8).unwrap(),
                GeometryData::Stream(_)
            ));
            assert_eq!(draw.geometry_bytes, 8);
            assert!(draw.geometry_seen.is_empty());
        }
        let other = Arc::new(vec![3; 5]);
        assert!(matches!(
            draw.geometry_source_with_budget(&gpu, &other, 8).unwrap(),
            GeometryData::Stream(_)
        ));
        draw.frame += 1;
        assert!(matches!(
            draw.geometry_source_with_budget(&gpu, &other, 8).unwrap(),
            GeometryData::Buffer(_)
        ));
        assert_eq!(draw.geometry_bytes, 8);
        assert_eq!(draw.geometry.len(), 1);
        let mut disabled = D3d9DrawState::default();
        for _ in 0..3 {
            disabled.frame += 1;
            assert!(matches!(
                disabled
                    .geometry_source_with_budget(&gpu, &small, 0)
                    .unwrap(),
                GeometryData::Stream(_)
            ));
        }
        assert!(disabled.geometry_seen.is_empty());
        assert_eq!(disabled.geometry_bytes, 0);
    }

    #[test]
    fn seen_table_has_a_hard_limit_and_reclaims_dead_sources() {
        let mut draw = D3d9DrawState::default();
        let mut sources: Vec<_> = (0..GEOMETRY_CACHE_ENTRIES + 2)
            .map(|_| Arc::new(vec![1u8]))
            .collect();
        for source in &sources {
            draw.remember_geometry_source(source);
        }
        assert_eq!(draw.geometry_seen.len(), GEOMETRY_CACHE_ENTRIES);
        assert!(
            !draw
                .geometry_seen
                .contains_key(&(Arc::as_ptr(sources.last().unwrap()) as usize))
        );
        sources.drain(..2);
        draw.reclaim_dead_geometry();
        assert_eq!(draw.geometry_seen.len(), GEOMETRY_CACHE_ENTRIES - 2);
        draw.remember_geometry_source(sources.last().unwrap());
        assert_eq!(draw.geometry_seen.len(), GEOMETRY_CACHE_ENTRIES - 1);
    }

    #[test]
    fn dead_index_bounds_are_reclaimed_with_fifo_order_intact() {
        let mut draw = D3d9DrawState::default();
        let live = Arc::new(vec![1u8]);
        let dead = Arc::new(vec![2u8]);
        let live_key = Arc::as_ptr(&live) as usize;
        for bytes in [&dead, &live] {
            let key = Arc::as_ptr(bytes) as usize;
            draw.index_bounds_order.push_back(key);
            draw.index_bounds.insert(
                key,
                CachedIndexBounds {
                    bytes: Arc::downgrade(bytes),
                    ranges: FastMap::default(),
                },
            );
        }
        drop(dead);
        draw.reclaim_dead_index_bounds();
        assert_eq!(draw.index_bounds.len(), 1);
        assert_eq!(
            draw.index_bounds_order.iter().copied().collect::<Vec<_>>(),
            vec![live_key]
        );
        drop(live);
        draw.reclaim_dead_index_bounds();
        assert!(draw.index_bounds.is_empty());
        assert!(draw.index_bounds_order.is_empty());
    }
}
