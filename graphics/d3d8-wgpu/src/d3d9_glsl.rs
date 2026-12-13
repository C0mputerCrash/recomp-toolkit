use crate::RenderError;
use crate::shader::{program::Program, specialize};
use naga::ShaderStage;
use naga::back::glsl;
use naga::proc::BoundsCheckPolicies;
use naga::valid::{Capabilities, ModuleInfo, ValidationFlags, Validator};
use std::collections::HashMap;
use std::sync::Arc;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct GlslShaderSource {
    pub pixel: bool,
    pub uses_vpos: bool,
    pub source: String,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct GlslShaderVariant {
    pub unbound: u16,
    pub cube: u16,
    pub volume: u16,
    pub projected: u16,
    pub depth: u16,
    pub alpha: u16,
    pub raw_inputs: u16,
    pub dynamic_int: bool,
    pub dynamic_bool: bool,
}

impl From<GlslShaderVariant> for specialize::Variant {
    fn from(value: GlslShaderVariant) -> Self {
        Self {
            unbound: value.unbound,
            cube: value.cube,
            volume: value.volume,
            projected: value.projected,
            depth: value.depth,
            alpha: value.alpha,
            raw_inputs: value.raw_inputs,
            dynamic_int: value.dynamic_int,
            dynamic_bool: value.dynamic_bool,
        }
    }
}

fn shader_stage(pixel: bool) -> ShaderStage {
    if pixel {
        ShaderStage::Fragment
    } else {
        ShaderStage::Vertex
    }
}

fn validate_module(module: &naga::Module) -> Result<ModuleInfo, RenderError> {
    Validator::new(ValidationFlags::all(), Capabilities::empty())
        .validate(module)
        .map_err(|error| {
            RenderError::invalid_data("D3D9ToGLSL", format!("WGSL validation: {error:?}"))
        })
}

pub fn translate(bytecode: &[u32], pixel: bool) -> Result<GlslShaderSource, RenderError> {
    translate_variant(bytecode, pixel, GlslShaderVariant::default())
}

pub fn translate_variant(
    bytecode: &[u32],
    pixel: bool,
    variant: GlslShaderVariant,
) -> Result<GlslShaderSource, RenderError> {
    let program = Program::decode(bytecode, pixel)?;
    let wgsl = specialize::translate(&program, &variant.into())?;
    let module = naga::front::wgsl::parse_str(&wgsl).map_err(|error| {
        RenderError::invalid_data(
            "D3D9ToGLSL",
            format!("translated WGSL parse: {}", error.emit_to_string(&wgsl)),
        )
    })?;
    let module_info = validate_module(&module)?;
    let mut options = glsl::Options::default();
    options.version = glsl::Version::Desktop(430);
    options.writer_flags |= glsl::WriterFlags::ADJUST_COORDINATE_SPACE;
    for binding in 0..6 {
        options
            .binding_map
            .insert(naga::ResourceBinding { group: 0, binding }, binding as u8);
    }
    for stage in 0..16 {
        options.binding_map.insert(
            naga::ResourceBinding {
                group: 1,
                binding: 4 + stage,
            },
            stage as u8,
        );
        options.binding_map.insert(
            naga::ResourceBinding {
                group: 1,
                binding: 20 + stage,
            },
            stage as u8,
        );
    }
    let mut source = String::new();
    let entry_point = if pixel { "ps_main" } else { "vs_main" };
    let pipeline = glsl::PipelineOptions {
        shader_stage: shader_stage(pixel),
        entry_point: entry_point.to_owned(),
        multiview: None,
    };
    let mut writer = glsl::Writer::new(
        &mut source,
        &module,
        &module_info,
        &options,
        &pipeline,
        BoundsCheckPolicies::default(),
    )
    .map_err(|error| RenderError::new("D3D9ToGLSL", format!("GLSL writer setup: {error}")))?;
    writer
        .write()
        .map_err(|error| RenderError::new("D3D9ToGLSL", format!("GLSL emission: {error}")))?;
    let uses_vpos = pixel && program.misc_input_masks[0] != 0;
    if uses_vpos {
        let Some(position) = source.find("V2F vin = V2F(gl_FragCoord,") else {
            return Err(RenderError::invalid_data(
                "D3D9ToGLSL",
                "could not locate the fragment position input for VPOS adjustment",
            ));
        };
        source.replace_range(
            position..position + "V2F vin = V2F(gl_FragCoord,".len(),
            "V2F vin = V2F(vec4(gl_FragCoord.x, d9_viewport_height - gl_FragCoord.y, gl_FragCoord.zw),",
        );
        let version_end = source
            .find('\n')
            .ok_or_else(|| RenderError::invalid_data("D3D9ToGLSL", "missing GLSL version"))?;
        source.insert_str(
            version_end + 1,
            "layout(location = 0) uniform float d9_viewport_height;\n",
        );
    }
    Ok(GlslShaderSource {
        pixel,
        uses_vpos,
        source,
    })
}

#[derive(Default)]
pub struct GlslShaderSourceCache {
    entries: HashMap<(bool, GlslShaderVariant, Arc<[u32]>), Arc<str>>,
}

impl GlslShaderSourceCache {
    pub fn get_or_translate(
        &mut self,
        bytecode: &[u32],
        pixel: bool,
        variant: GlslShaderVariant,
    ) -> Result<Arc<str>, RenderError> {
        let key = (pixel, variant, Arc::<[u32]>::from(bytecode));
        if let Some(source) = self.entries.get(&key) {
            return Ok(Arc::clone(source));
        }
        let translated = Arc::<str>::from(translate_variant(&key.2, pixel, variant)?.source);
        self.entries.insert(key, Arc::clone(&translated));
        Ok(translated)
    }

    pub fn clear(&mut self) {
        self.entries.clear();
    }

    pub fn len(&self) -> usize {
        self.entries.len()
    }

    pub fn is_empty(&self) -> bool {
        self.entries.is_empty()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const END: u32 = 0x0000_ffff;
    const PARAMETER: u32 = 0x8000_0000;
    const SWIZZLE_IDENTITY: u32 = 0x00e4_0000;

    fn dst(register_type: u32, index: u32) -> u32 {
        PARAMETER
            | ((index & 0x7ff) << 0)
            | ((register_type & 7) << 28)
            | ((register_type & 0x18) << 8)
            | (0xf << 16)
    }

    fn src(register_type: u32, index: u32) -> u32 {
        PARAMETER
            | (index & 0x7ff)
            | ((register_type & 7) << 28)
            | ((register_type & 0x18) << 8)
            | SWIZZLE_IDENTITY
    }

    fn pixel_mov_constant() -> Vec<u32> {
        vec![0xffff_0200, (2 << 24) | 1, dst(8, 0), src(2, 0), END]
    }

    fn pixel_depth_output() -> Vec<u32> {
        vec![0xffff_0200, (2 << 24) | 1, dst(9, 0), src(2, 0), END]
    }

    fn vertex_position_passthrough() -> Vec<u32> {
        vec![
            0xfffe_0300,
            (2 << 24) | 31,
            0,
            dst(1, 0),
            (2 << 24) | 31,
            0,
            dst(6, 0),
            (2 << 24) | 1,
            dst(6, 0),
            src(1, 0),
            END,
        ]
    }

    fn pixel_misc_input(index: u32) -> Vec<u32> {
        let mask = if index == 0 { 3 } else { 1 };
        let mut declaration = dst(17, index);
        declaration = declaration & !(0xf << 16) | (mask << 16);
        vec![
            0xffff_0300,
            (2 << 24) | 31,
            0,
            declaration,
            (2 << 24) | 1,
            dst(8, 0),
            src(17, index),
            END,
        ]
    }

    fn pixel_misc_read_without_declaration(index: u32) -> Vec<u32> {
        vec![0xffff_0300, (2 << 24) | 1, dst(8, 0), src(17, index), END]
    }

    fn pixel_constant(register_type: u32) -> Vec<u32> {
        vec![
            0xffff_0200,
            (2 << 24) | 1,
            dst(8, 0),
            src(register_type, 0),
            END,
        ]
    }

    fn pixel_sample_2d() -> Vec<u32> {
        vec![
            0xffff_0200,
            (2 << 24) | 31,
            2 << 27,
            dst(10, 0),
            (3 << 24) | 66,
            dst(0, 0),
            src(3, 0),
            src(10, 0),
            (2 << 24) | 1,
            dst(8, 0),
            src(0, 0),
            END,
        ]
    }

    #[test]
    fn emits_glsl_430_pixel_shader() {
        let result = translate(&pixel_mov_constant(), true).unwrap();
        assert!(!result.uses_vpos);
        assert!(result.source.starts_with("#version 430"));
        assert!(result.source.contains("void main()"));
        assert!(result.source.contains("uniform"));
    }

    #[test]
    fn translates_d3d9_pixel_depth_output() {
        let result = translate(&pixel_depth_output(), true).unwrap();
        assert!(result.source.contains("gl_FragDepth"), "{}", result.source);
    }

    #[test]
    fn emits_glsl_430_vertex_shader() {
        let result = translate(&vertex_position_passthrough(), false).unwrap();
        assert!(!result.uses_vpos);
        assert!(result.source.starts_with("#version 430"));
        assert!(result.source.contains("gl_Position"));
        assert!(
            result
                .source
                .contains("gl_Position.z * 2.0 - gl_Position.w")
        );
    }

    #[test]
    fn maps_vertex_float_constant_255_and_gl_clip_range() {
        let code = vec![
            0xfffe_0300,
            (2 << 24) | 31,
            0,
            dst(1, 0),
            (2 << 24) | 31,
            0,
            dst(6, 0),
            (2 << 24) | 1,
            dst(6, 0),
            src(2, 255),
            END,
        ];
        let result = translate(&code, false).unwrap();
        assert!(result.source.contains("[256]"), "{}", result.source);
        assert!(
            result
                .source
                .contains("gl_Position.z * 2.0 - gl_Position.w")
        );
    }

    #[test]
    fn translates_vpos_as_top_left_screen_coordinates() {
        let result = translate(&pixel_misc_input(0), true).unwrap();
        assert!(result.uses_vpos);
        assert!(result.source.contains("d9_viewport_height"));
        assert!(
            result
                .source
                .contains("d9_viewport_height - gl_FragCoord.y")
        );
        assert!(result.source.contains("gl_FragCoord.x"));
    }

    #[test]
    fn translates_vface_with_d3d9_sign() {
        let result = translate(&pixel_misc_input(1), true).unwrap();
        assert!(!result.uses_vpos);
        assert!(result.source.contains("gl_FrontFacing"));
        assert!(result.source.contains("-1.0"));
    }

    #[test]
    fn rejects_miscellaneous_inputs_without_declarations() {
        let error = translate(&pixel_misc_read_without_declaration(0), true).unwrap_err();
        assert!(error.to_string().contains("read without a declaration"));
    }

    #[test]
    fn rejects_miscellaneous_input_declarations_with_invalid_masks() {
        let mut code = pixel_misc_input(1);
        code[3] = code[3] & !(0xf << 16) | (3 << 16);
        let error = translate(&code, true).unwrap_err();
        assert!(error.to_string().contains("invalid declaration mask"));
    }

    #[test]
    fn emits_runtime_integer_and_boolean_constant_blocks() {
        let variant = GlslShaderVariant {
            dynamic_int: true,
            dynamic_bool: true,
            ..GlslShaderVariant::default()
        };
        let integer = translate_variant(&pixel_constant(7), true, variant).unwrap();
        assert!(integer.source.contains("binding = 4"));
        let boolean = translate_variant(&pixel_constant(14), true, variant).unwrap();
        assert!(boolean.source.contains("binding = 5"));
        assert!(boolean.source.contains("!= 0u"));
    }

    #[test]
    fn assigns_texture_and_sampler_to_the_d3d9_stage_unit() {
        let result = translate(&pixel_sample_2d(), true).unwrap();
        assert!(
            result
                .source
                .contains("layout(binding = 0) uniform sampler2D")
        );
        assert!(result.source.contains("texture("));
    }

    #[test]
    fn source_cache_keys_stage_and_full_bytecode() {
        let code = pixel_mov_constant();
        let mut cache = GlslShaderSourceCache::default();
        let variant = GlslShaderVariant::default();
        let first = cache.get_or_translate(&code, true, variant).unwrap();
        let second = cache.get_or_translate(&code, true, variant).unwrap();
        assert!(Arc::ptr_eq(&first, &second));
        assert_eq!(cache.len(), 1);
        assert!(cache.get_or_translate(&code, false, variant).is_err());
        assert_eq!(cache.len(), 1);
        let another_variant = GlslShaderVariant {
            unbound: 1,
            ..variant
        };
        cache
            .get_or_translate(&code, true, another_variant)
            .unwrap();
        assert_eq!(cache.len(), 2);
        cache.clear();
        assert!(cache.is_empty());
    }
}
