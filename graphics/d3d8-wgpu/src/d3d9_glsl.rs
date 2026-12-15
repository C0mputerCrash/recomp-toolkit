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
    pub uses_viewport_size: bool,
    pub inputs: Vec<GlslShaderInput>,
    pub sampled_stages: u16,
    pub bound_stages: u16,
    pub cube_stages: u16,
    pub volume_stages: u16,
    pub depth_stages: u16,
    pub source: String,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct GlslShaderInput {
    pub usage: u32,
    pub usage_index: u32,
    pub register: u32,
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
    pub mrt: bool,
    pub fog: bool,
    pub srgb_write: bool,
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

fn insert_after_version(source: &mut String, declaration: &str) -> Result<(), RenderError> {
    let version_end = source
        .find('\n')
        .ok_or_else(|| RenderError::invalid_data("D3D9ToGLSL", "missing GLSL version"))?;
    source.insert_str(version_end + 1, declaration);
    Ok(())
}

fn insert_before_main_returns(source: &mut String, statement: &str) -> Result<(), RenderError> {
    let main = source
        .find("void main(")
        .ok_or_else(|| RenderError::invalid_data("D3D9ToGLSL", "missing GLSL main entry point"))?;
    let open = source[main..]
        .find('{')
        .map(|offset| main + offset)
        .ok_or_else(|| RenderError::invalid_data("D3D9ToGLSL", "missing GLSL main body"))?;
    let mut depth = 0u32;
    let close = source.as_bytes()[open..]
        .iter()
        .enumerate()
        .find_map(|(offset, byte)| match byte {
            b'{' => {
                depth += 1;
                None
            }
            b'}' => {
                depth -= 1;
                (depth == 0).then_some(open + offset)
            }
            _ => None,
        })
        .ok_or_else(|| RenderError::invalid_data("D3D9ToGLSL", "unterminated GLSL main body"))?;
    let returns: Vec<usize> = source.as_bytes()[open + 1..close]
        .windows(b"return;".len())
        .enumerate()
        .filter_map(|(offset, window)| (window == b"return;").then_some(open + 1 + offset))
        .collect();
    if returns.is_empty() {
        return Err(RenderError::invalid_data(
            "D3D9ToGLSL",
            "missing GLSL main return statement",
        ));
    }
    for position in returns.into_iter().rev() {
        let line_start = source[..position]
            .rfind('\n')
            .map_or(open + 1, |offset| offset + 1);
        let indent = &source[line_start..position];
        if !indent.bytes().all(|byte| matches!(byte, b' ' | b'\t')) {
            return Err(RenderError::invalid_data(
                "D3D9ToGLSL",
                "GLSL main return is not on its own line",
            ));
        }
        source.insert_str(line_start, &format!("{indent}{statement}\n"));
    }
    Ok(())
}

fn fragment_color_output_name_at(source: &str, location: u32) -> Result<String, RenderError> {
    let declaration = format!("layout(location = {location}) out vec4 ");
    let output = source
        .split(&declaration)
        .nth(1)
        .and_then(|tail| tail.split(';').next())
        .ok_or_else(|| RenderError::invalid_data("D3D9ToGLSL", "missing fragment color output"))?;
    let output = output.trim().to_owned();
    if output.is_empty()
        || output
            .bytes()
            .any(|byte| !(byte.is_ascii_alphanumeric() || byte == b'_'))
    {
        return Err(RenderError::invalid_data(
            "D3D9ToGLSL",
            "invalid fragment color output name",
        ));
    }
    Ok(output)
}

fn fragment_color_output_name(source: &str) -> Result<String, RenderError> {
    fragment_color_output_name_at(source, 0)
}

fn fragment_color_output_names(source: &str) -> Result<Vec<String>, RenderError> {
    let mut outputs = Vec::new();
    for location in 0..4 {
        let declaration = format!("layout(location = {location}) out vec4 ");
        if source.contains(&declaration) {
            outputs.push(fragment_color_output_name_at(source, location)?);
        }
    }
    if outputs.is_empty() {
        return Err(RenderError::invalid_data(
            "D3D9ToGLSL",
            "missing fragment color output",
        ));
    }
    Ok(outputs)
}

fn inject_pixel_alpha_test(source: &mut String) -> Result<(), RenderError> {
    let output = fragment_color_output_name(source)?;
    insert_after_version(
        source,
        "layout(location = 2) uniform float d9_alpha_test_enable;\nlayout(location = 3) uniform float d9_alpha_test_func;\nlayout(location = 4) uniform float d9_alpha_test_ref;\n",
    )?;
    let main = source
        .find("void main(")
        .ok_or_else(|| RenderError::invalid_data("D3D9ToGLSL", "missing GLSL main entry point"))?;
    source.insert_str(
        main,
        "bool d9_alpha_test_failed(float alpha) {\n    if (d9_alpha_test_enable <= 0.5) return false;\n    float a = floor(clamp(alpha, 0.0, 1.0) * 255.0 + 0.5);\n    float r = d9_alpha_test_ref;\n    if (d9_alpha_test_func == 1.0) return true;\n    if (d9_alpha_test_func == 2.0) return a >= r;\n    if (d9_alpha_test_func == 3.0) return a != r;\n    if (d9_alpha_test_func == 4.0) return a > r;\n    if (d9_alpha_test_func == 5.0) return a <= r;\n    if (d9_alpha_test_func == 6.0) return a == r;\n    if (d9_alpha_test_func == 7.0) return a < r;\n    return false;\n}\n\n",
    );
    insert_before_main_returns(
        source,
        &format!("if (d9_alpha_test_failed({output}.a)) discard;"),
    )
}

fn inject_pixel_fog(source: &mut String) -> Result<(), RenderError> {
    let output = fragment_color_output_name(source)?;
    if !source.contains("_vs2fs_location10") || !source.contains("_vs2fs_location11") {
        return Err(RenderError::invalid_data(
            "D3D9ToGLSL",
            "missing fragment fog varyings",
        ));
    }
    insert_after_version(
        source,
        "layout(location = 5) uniform vec4 d9_fog_color;\nlayout(location = 6) uniform vec4 d9_fog_params;\n",
    )?;
    let main = source
        .find("void main(")
        .ok_or_else(|| RenderError::invalid_data("D3D9ToGLSL", "missing GLSL main entry point"))?;
    source.insert_str(
        main,
        "vec3 d9_apply_fog(vec3 color, float fog_factor, float fog_z) {\n    float mode = d9_fog_params.x;\n    float f = fog_factor;\n    float z = abs(fog_z);\n    if (mode == 1.0) {\n        f = exp(-d9_fog_params.w * z);\n    } else if (mode == 2.0) {\n        float d = d9_fog_params.w * z;\n        f = exp(-d * d);\n    } else if (mode == 3.0) {\n        float span = d9_fog_params.z - d9_fog_params.y;\n        f = span != 0.0 ? (d9_fog_params.z - z) / span : 0.0;\n    }\n    return mix(d9_fog_color.rgb, color, clamp(f, 0.0, 1.0));\n}\n\n",
    );
    insert_before_main_returns(
        source,
        &format!(
            "{output}.rgb = d9_apply_fog({output}.rgb, _vs2fs_location10, _vs2fs_location11);"
        ),
    )
}

fn inject_pixel_srgb_write(source: &mut String) -> Result<(), RenderError> {
    let outputs = fragment_color_output_names(source)?;
    let main = source
        .find("void main(")
        .ok_or_else(|| RenderError::invalid_data("D3D9ToGLSL", "missing GLSL main entry point"))?;
    source.insert_str(
        main,
        "vec3 d9_linear_to_srgb(vec3 linear_rgb) {\n    vec3 c = clamp(linear_rgb, vec3(0.0), vec3(1.0));\n    vec3 low = 12.92 * c;\n    vec3 high = 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055;\n    return vec3(\n        c.r <= 0.0031308 ? low.r : high.r,\n        c.g <= 0.0031308 ? low.g : high.g,\n        c.b <= 0.0031308 ? low.b : high.b);\n}\n\n",
    );
    let statements = outputs
        .iter()
        .map(|output| format!("{output}.rgb = d9_linear_to_srgb({output}.rgb);"))
        .collect::<Vec<_>>()
        .join("\n");
    insert_before_main_returns(source, &statements)
}

fn initialize_pixel_alpha(wgsl: &mut String) -> Result<(), RenderError> {
    // D3D9 leaves unwritten oC0 channels undefined. Choose opaque alpha so
    // conditional writes and alpha testing do not depend on zero initialization.
    let declaration = "    var oc: array<vec4<f32>, 4>;\n";
    let Some(offset) = wgsl.find(declaration) else {
        return Err(RenderError::invalid_data(
            "D3D9ToGLSL",
            "missing pixel color-output register declaration",
        ));
    };
    wgsl.insert_str(offset + declaration.len(), "    oc[0].w = 1.0;\n");
    Ok(())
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
    let (mut wgsl, samplers) = if pixel && variant.mrt {
        specialize::translate_with_sampler_usage_mrt(&program, &variant.into())?
    } else {
        specialize::translate_with_sampler_usage(&program, &variant.into())?
    };
    if pixel {
        initialize_pixel_alpha(&mut wgsl)?;
    }
    if !pixel && samplers.sampled != 0 {
        return Err(RenderError::invalid_data(
            "D3D9ToGLSL",
            "vertex texture sampling is not implemented",
        ));
    }
    let module = naga::front::wgsl::parse_str(&wgsl).map_err(|error| {
        RenderError::invalid_data(
            "D3D9ToGLSL",
            format!("translated WGSL parse: {}", error.emit_to_string(&wgsl)),
        )
    })?;
    let module_info = validate_module(&module)?;
    let mut options = glsl::Options::default();
    options.version = glsl::Version::Desktop(430);
    // The source WGSL retains D3D9 clip-space coordinates. GLSL's generic
    // WebGPU-to-OpenGL adjustment flips Y, but the D3D9 viewport/readback path
    // already uses matching top-left screen coordinates. Convert only Z here.
    options
        .writer_flags
        .remove(glsl::WriterFlags::ADJUST_COORDINATE_SPACE);
    let uniform_bindings = if pixel {
        [(2, 4), (3, 5), (4, 6), (5, 7)]
    } else {
        [(0, 0), (1, 1), (2, 2), (3, 3)]
    };
    for (binding, gl_binding) in uniform_bindings {
        options
            .binding_map
            .insert(naga::ResourceBinding { group: 0, binding }, gl_binding);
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
    let uses_viewport_size = !pixel;
    if uses_viewport_size {
        insert_before_main_returns(
            &mut source,
            "gl_Position.z = gl_Position.z * 2.0 - gl_Position.w;",
        )?;
        insert_after_version(
            &mut source,
            "layout(location = 1) uniform vec2 d9_viewport_size;\n",
        )?;
        insert_before_main_returns(
            &mut source,
            "gl_Position.xy += vec2(-1.0 / d9_viewport_size.x, 1.0 / d9_viewport_size.y) * gl_Position.w;",
        )?;
    }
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
        insert_after_version(
            &mut source,
            "layout(location = 0) uniform float d9_viewport_height;\n",
        )?;
    }
    if pixel {
        inject_pixel_alpha_test(&mut source)?;
        if variant.fog {
            inject_pixel_fog(&mut source)?;
        }
        if variant.srgb_write {
            inject_pixel_srgb_write(&mut source)?;
        }
    }
    let inputs = if pixel {
        Vec::new()
    } else {
        program
            .inputs
            .iter()
            .filter(|input| input.ty == crate::shader::program::R_INPUT)
            .map(|input| GlslShaderInput {
                usage: input.usage,
                usage_index: input.usage_index,
                register: input.index,
            })
            .collect()
    };
    Ok(GlslShaderSource {
        pixel,
        uses_vpos,
        uses_viewport_size,
        inputs,
        sampled_stages: samplers.sampled,
        bound_stages: samplers.bound,
        cube_stages: samplers.cube,
        volume_stages: samplers.volume,
        depth_stages: samplers.depth,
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
        dst_mask(register_type, index, 0xf)
    }

    fn dst_mask(register_type: u32, index: u32, mask: u32) -> u32 {
        PARAMETER
            | ((index & 0x7ff) << 0)
            | ((register_type & 7) << 28)
            | ((register_type & 0x18) << 8)
            | ((mask & 0xf) << 16)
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

    fn pixel_mov_rgb_constant() -> Vec<u32> {
        vec![
            0xffff_0200,
            (2 << 24) | 1,
            dst_mask(8, 0, 0x7),
            src(2, 0),
            END,
        ]
    }

    fn pixel_mov_constant_sm3() -> Vec<u32> {
        let mut code = pixel_mov_constant();
        code[0] = 0xffff_0300;
        code
    }

    fn pixel_mrt_outputs() -> Vec<u32> {
        vec![
            0xffff_0300,
            (2 << 24) | 1,
            dst(8, 0),
            src(2, 0),
            (2 << 24) | 1,
            dst(8, 1),
            src(2, 1),
            (2 << 24) | 1,
            dst(8, 2),
            src(2, 2),
            (2 << 24) | 1,
            dst(8, 3),
            src(2, 3),
            END,
        ]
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

    fn vertex_position_passthrough_sm2() -> Vec<u32> {
        vec![
            0xfffe_0200,
            (2 << 24) | 31,
            0,
            dst(1, 0),
            (2 << 24) | 1,
            dst(4, 0),
            src(1, 0),
            END,
        ]
    }

    fn vertex_mova() -> Vec<u32> {
        vec![
            0xfffe_0300,
            (2 << 24) | 31,
            0,
            dst(6, 0),
            (2 << 24) | 46,
            dst(3, 0),
            src(2, 0),
            (3 << 24) | 1,
            dst(6, 0),
            src(2, 0) | (1 << 13),
            src(3, 0) & !(0xff << 16),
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

    fn vertex_constant(register_type: u32) -> Vec<u32> {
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

    fn pixel_sample_3d() -> Vec<u32> {
        let mut bytecode = pixel_sample_2d();
        bytecode[2] = 4 << 27;
        bytecode
    }

    #[test]
    fn emits_glsl_430_pixel_shader() {
        let result = translate(&pixel_mov_constant(), true).unwrap();
        assert!(!result.uses_vpos);
        assert!(result.source.starts_with("#version 430"));
        assert!(result.source.contains("void main()"));
        assert!(result.source.contains("uniform"));
        assert!(
            result
                .source
                .contains("layout(location = 2) uniform float d9_alpha_test_enable;")
        );
        assert!(
            result
                .source
                .contains("if (d9_alpha_test_failed(_fs2p_location0.a)) discard;")
        );
    }

    #[test]
    fn gl_mrt_translation_emits_each_written_color_register() {
        let bytecode = pixel_mrt_outputs();
        let gl = translate_variant(
            &bytecode,
            true,
            GlslShaderVariant {
                mrt: true,
                ..GlslShaderVariant::default()
            },
        )
        .unwrap();
        assert!(
            gl.source.contains("layout(location = 0) out vec4"),
            "{}",
            gl.source
        );
        assert!(
            gl.source.contains("layout(location = 1) out vec4"),
            "{}",
            gl.source
        );
        assert!(
            gl.source.contains("layout(location = 2) out vec4")
                && gl.source.contains("layout(location = 3) out vec4"),
            "{}",
            gl.source
        );

        let wgpu = translate(&bytecode, true).unwrap();
        assert!(wgpu.source.contains("layout(location = 0) out vec4"));
        assert!(!wgpu.source.contains("layout(location = 1) out vec4"));

        let srgb = translate_variant(
            &bytecode,
            true,
            GlslShaderVariant {
                mrt: true,
                srgb_write: true,
                ..GlslShaderVariant::default()
            },
        )
        .unwrap();
        assert!(srgb.source.matches("d9_linear_to_srgb(").count() >= 3);
    }

    #[test]
    fn rgb_only_pixel_shader_has_opaque_alpha_for_alpha_test() {
        let result = translate(&pixel_mov_rgb_constant(), true).unwrap();
        let initialization = result.source.find("oc[0].w = 1.0;").unwrap();
        let shader_write = result.source.find("oc[0].x =").unwrap();
        assert!(initialization < shader_write, "{}", result.source);
        assert!(
            result
                .source
                .contains("if (d9_alpha_test_failed(_fs2p_location0.a)) discard;"),
            "{}",
            result.source
        );
    }

    #[test]
    fn pixel_alpha_default_precedes_explicit_shader_writes() {
        let result = translate(&pixel_mov_constant(), true).unwrap();
        let initialization = result.source.find("oc[0].w = 1.0;").unwrap();
        let explicit_write = result.source.find("oc[0] = ").unwrap();
        assert!(initialization < explicit_write, "{}", result.source);
    }

    #[test]
    fn translates_d3d9_pixel_depth_output() {
        let result = translate(&pixel_depth_output(), true).unwrap();
        assert!(result.source.contains("gl_FragDepth"), "{}", result.source);
    }

    #[test]
    fn emits_glsl_430_vertex_shader() {
        let result = translate(&vertex_position_passthrough(), false).unwrap();
        assert_eq!(
            result.inputs,
            vec![GlslShaderInput {
                usage: 0,
                usage_index: 0,
                register: 0,
            }]
        );
        assert!(!result.uses_vpos);
        assert!(result.uses_viewport_size);
        assert!(result.source.starts_with("#version 430"));
        assert!(result.source.contains("gl_Position"));
        assert!(
            result
                .source
                .contains("gl_Position.z = gl_Position.z * 2.0 - gl_Position.w;")
        );
        assert!(
            !result
                .source
                .contains("gl_Position.yz = vec2(-gl_Position.y")
        );
        let clip_z = result
            .source
            .find("gl_Position.z * 2.0 - gl_Position.w")
            .unwrap();
        let half_pixel = result.source.find("gl_Position.xy +=").unwrap();
        assert!(half_pixel > clip_z, "{}", result.source);
        let main = result.source.find("void main(").unwrap();
        let main_return = main + result.source[main..].find("return;").unwrap();
        assert!(half_pixel < main_return, "{}", result.source);
        assert!(
            result
                .source
                .contains("layout(location = 1) uniform vec2 d9_viewport_size;")
        );
        assert!(result.source.contains("-1.0 / d9_viewport_size.x"));
        assert!(result.source.contains("1.0 / d9_viewport_size.y"));
    }

    #[test]
    fn desktop_gl_fixtures_match_d3d9_translation() {
        let vertex_sm2 = translate(&vertex_position_passthrough_sm2(), false).unwrap();
        let vertex_sm3 = translate(&vertex_position_passthrough(), false).unwrap();
        let pixel_sm2 = translate(&pixel_mov_constant(), true).unwrap();
        let pixel_sm3 = translate(&pixel_mov_constant_sm3(), true).unwrap();
        let matches_fixture =
            |actual: &str, expected: &str| actual.trim() == expected.replace("\r\n", "\n").trim();
        let fixture_difference = |actual: &str, expected: &str| {
            let actual_lines: Vec<_> = actual.trim().lines().collect();
            let expected = expected.replace("\r\n", "\n");
            let expected_lines: Vec<_> = expected.trim().lines().collect();
            actual_lines
                .iter()
                .zip(&expected_lines)
                .enumerate()
                .find(|(_, (actual, expected))| actual != expected)
                .map_or_else(
                    || {
                        format!(
                            "line counts: actual {}, expected {}",
                            actual_lines.len(),
                            expected_lines.len()
                        )
                    },
                    |(line, (actual, expected))| {
                        format!(
                            "line {}: actual {:?}, expected {:?}",
                            line + 1,
                            actual,
                            expected
                        )
                    },
                )
        };
        assert!(
            matches_fixture(
                &vertex_sm2.source,
                include_str!("../../d3d9-gl/tests/fixtures/d3d9_vs2_passthrough.glsl")
            ),
            "SM2 vertex GLSL fixture drift"
        );
        assert!(
            matches_fixture(
                &vertex_sm3.source,
                include_str!("../../d3d9-gl/tests/fixtures/d3d9_vs3_passthrough.glsl")
            ),
            "SM3 vertex GLSL fixture drift"
        );
        assert!(
            matches_fixture(
                &pixel_sm2.source,
                include_str!("../../d3d9-gl/tests/fixtures/d3d9_ps2_mov_constant.glsl")
            ),
            "SM2 pixel GLSL fixture drift: {}",
            fixture_difference(
                &pixel_sm2.source,
                include_str!("../../d3d9-gl/tests/fixtures/d3d9_ps2_mov_constant.glsl")
            )
        );
        assert!(
            matches_fixture(
                &pixel_sm3.source,
                include_str!("../../d3d9-gl/tests/fixtures/d3d9_ps3_mov_constant.glsl")
            ),
            "SM3 pixel GLSL fixture drift"
        );
        let pixel_mrt = translate_variant(
            &pixel_mrt_outputs(),
            true,
            GlslShaderVariant {
                mrt: true,
                ..GlslShaderVariant::default()
            },
        )
        .unwrap();
        assert!(
            matches_fixture(
                &pixel_mrt.source,
                include_str!("../../d3d9-gl/tests/fixtures/d3d9_ps3_mrt_outputs.glsl")
            ),
            "SM3 MRT pixel GLSL fixture drift: {}",
            fixture_difference(
                &pixel_mrt.source,
                include_str!("../../d3d9-gl/tests/fixtures/d3d9_ps3_mrt_outputs.glsl")
            )
        );
    }

    #[test]
    fn vertex_input_semantic_maps_to_shader_register_location() {
        let code = vec![
            0xfffe_0300,
            (2 << 24) | 31,
            0,
            dst(1, 0),
            (2 << 24) | 31,
            5 | (3 << 16),
            dst(1, 2),
            (2 << 24) | 31,
            0,
            dst(6, 0),
            (2 << 24) | 1,
            dst(6, 0),
            src(1, 2),
            (2 << 24) | 1,
            dst(6, 0),
            src(1, 0),
            END,
        ];
        let shader = translate(&code, false).unwrap();
        assert_eq!(
            shader.inputs,
            vec![
                GlslShaderInput {
                    usage: 0,
                    usage_index: 0,
                    register: 0,
                },
                GlslShaderInput {
                    usage: 5,
                    usage_index: 3,
                    register: 2,
                },
            ]
        );
        assert!(shader.source.contains("layout(location = 0) in vec4"));
        assert!(shader.source.contains("layout(location = 2) in vec4"));
    }

    #[test]
    fn inserts_vertex_adjustment_before_every_main_return() {
        let mut source =
            "void main() {\n    if (flag) {\n        return;\n    }\n    return;\n}\n".to_owned();
        insert_before_main_returns(&mut source, "adjust();").unwrap();
        assert_eq!(source.matches("adjust();").count(), 2);
        assert!(source.contains("        adjust();\n        return;"));
        assert!(source.contains("    adjust();\n    return;"));
    }

    #[test]
    fn translates_mova_with_rounding() {
        let result = translate(&vertex_mova(), false).unwrap();
        assert!(result.source.contains("round("), "{}", result.source);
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
                .contains("gl_Position.z = gl_Position.z * 2.0 - gl_Position.w;")
        );
    }

    #[test]
    fn translates_vpos_as_top_left_screen_coordinates() {
        let result = translate(&pixel_misc_input(0), true).unwrap();
        assert!(result.uses_vpos);
        assert!(!result.uses_viewport_size);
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
        assert!(integer.source.contains("binding = 6"));
        let boolean = translate_variant(&pixel_constant(14), true, variant).unwrap();
        assert!(boolean.source.contains("binding = 7"));
        assert!(boolean.source.contains("!= 0u"));
    }

    #[test]
    fn vertex_and_pixel_constant_blocks_have_distinct_gl_bindings() {
        let variant = GlslShaderVariant {
            dynamic_int: true,
            dynamic_bool: true,
            ..GlslShaderVariant::default()
        };
        let vertex_float = translate_variant(&vertex_constant(2), false, variant).unwrap();
        let vertex_int = translate_variant(&vertex_constant(7), false, variant).unwrap();
        let vertex_bool = translate_variant(&vertex_constant(14), false, variant).unwrap();
        let pixel_float = translate_variant(&pixel_constant(2), true, variant).unwrap();
        let pixel_int = translate_variant(&pixel_constant(7), true, variant).unwrap();
        let pixel_bool = translate_variant(&pixel_constant(14), true, variant).unwrap();

        assert!(vertex_float.source.contains("binding = 0"));
        assert!(vertex_float.source.contains("binding = 1"));
        assert!(vertex_int.source.contains("binding = 2"));
        assert!(vertex_bool.source.contains("binding = 3"));
        assert!(pixel_float.source.contains("binding = 4"));
        let pixel_sampler_state = translate(&pixel_sample_2d(), true).unwrap();
        assert!(pixel_sampler_state.source.contains("binding = 5"));
        assert!(pixel_int.source.contains("binding = 6"));
        assert!(pixel_bool.source.contains("binding = 7"));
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
    fn emits_volume_sampler_usage_for_d3d9_volume_declarations() {
        let result = translate(&pixel_sample_3d(), true).unwrap();
        assert!(
            result
                .source
                .contains("layout(binding = 0) uniform sampler3D")
        );
        assert_eq!((result.sampled_stages, result.bound_stages), (1, 1));
        assert_eq!(result.volume_stages, 1);
        assert_eq!(result.cube_stages | result.depth_stages, 0);
    }

    #[test]
    fn sampler_usage_tracks_sampled_not_declared_and_unbound_variants() {
        let code = pixel_sample_2d();
        let base = translate(&code, true).unwrap();
        assert_eq!((base.sampled_stages, base.bound_stages), (1, 1));
        assert_eq!(base.cube_stages | base.volume_stages | base.depth_stages, 0);
        let unbound = translate_variant(
            &code,
            true,
            GlslShaderVariant {
                unbound: 1,
                ..GlslShaderVariant::default()
            },
        )
        .unwrap();
        assert_eq!((unbound.sampled_stages, unbound.bound_stages), (1, 0));
        assert!(!unbound.source.contains("uniform sampler2D"));
        let mut unused = pixel_mov_constant();
        unused.splice(1..1, [(2 << 24) | 31, 2 << 27, dst(10, 5)]);
        let unused = translate(&unused, true).unwrap();
        assert_eq!((unused.sampled_stages, unused.bound_stages), (0, 0));
        let mut sparse = code;
        sparse[3] = dst(10, 7);
        sparse[7] = src(10, 7);
        let sparse = translate(&sparse, true).unwrap();
        assert_eq!(sparse.bound_stages, 1 << 7);
        assert!(
            sparse
                .source
                .contains("layout(binding = 7) uniform sampler2D")
        );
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

    #[test]
    fn pixel_fog_and_srgb_wrappers_are_opt_in_and_ordered_after_alpha_test() {
        let code = pixel_mov_constant();
        let base = translate(&code, true).unwrap();
        assert!(!base.source.contains("d9_apply_fog"));
        assert!(!base.source.contains("d9_linear_to_srgb"));

        let wrapped = translate_variant(
            &code,
            true,
            GlslShaderVariant {
                fog: true,
                srgb_write: true,
                ..GlslShaderVariant::default()
            },
        )
        .unwrap();
        assert!(
            wrapped
                .source
                .contains("layout(location = 5) uniform vec4 d9_fog_color;")
        );
        assert!(
            wrapped
                .source
                .contains("layout(location = 6) uniform vec4 d9_fog_params;")
        );
        assert!(wrapped.source.contains("c.r <= 0.0031308 ? low.r : high.r"));
        assert!(!wrapped.source.contains("lessThanEqual(c, vec3(0.0031308))"));
        let alpha_pos = wrapped
            .source
            .find("if (d9_alpha_test_failed(_fs2p_location0.a)) discard;")
            .expect("alpha test call");
        let fog_pos = wrapped
            .source
            .find("_fs2p_location0.rgb = d9_apply_fog(_fs2p_location0.rgb, _vs2fs_location10, _vs2fs_location11);")
            .expect("fog call");
        let srgb_pos = wrapped
            .source
            .find("_fs2p_location0.rgb = d9_linear_to_srgb(_fs2p_location0.rgb);")
            .expect("srgb call");
        assert!(alpha_pos < fog_pos && fog_pos < srgb_pos);

        let vs = translate_variant(
            &vertex_constant(0),
            false,
            GlslShaderVariant {
                fog: true,
                srgb_write: true,
                ..GlslShaderVariant::default()
            },
        )
        .unwrap();
        assert!(!vs.source.contains("d9_apply_fog"));
        assert!(!vs.source.contains("d9_linear_to_srgb"));

        let mut cache = GlslShaderSourceCache::default();
        let a = cache
            .get_or_translate(&code, true, GlslShaderVariant::default())
            .unwrap();
        let b = cache
            .get_or_translate(
                &code,
                true,
                GlslShaderVariant {
                    fog: true,
                    ..GlslShaderVariant::default()
                },
            )
            .unwrap();
        let c = cache
            .get_or_translate(
                &code,
                true,
                GlslShaderVariant {
                    srgb_write: true,
                    ..GlslShaderVariant::default()
                },
            )
            .unwrap();
        assert!(!Arc::ptr_eq(&a, &b));
        assert!(!Arc::ptr_eq(&b, &c));
        assert_eq!(cache.len(), 3);
    }
}
