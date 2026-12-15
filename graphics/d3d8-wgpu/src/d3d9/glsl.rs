use crate::RenderError;
use crate::shader::program::Program;
use crate::shader::specialize::Variant;
use naga::back::glsl;
use naga::valid::{Capabilities, ValidationFlags, Validator};

pub fn translate(program: &Program, variant: &Variant) -> Result<String, RenderError> {
    let wgsl = super::wgsl::translate(program, variant)?;
    let module = naga::front::wgsl::parse_str(&wgsl)
        .map_err(|error| RenderError::new("D3D9 GLSL translation", error.emit_to_string(&wgsl)))?;
    let info = Validator::new(ValidationFlags::all(), Capabilities::all())
        .validate(&module)
        .map_err(|error| RenderError::new("D3D9 GLSL translation", format!("{error:?}")))?;
    let mut options = glsl::Options::default();
    options.version = glsl::Version::Desktop(430);
    let pipeline = glsl::PipelineOptions {
        entry_point: if program.pixel { "ps_main" } else { "vs_main" }.into(),
        shader_stage: if program.pixel {
            naga::ShaderStage::Fragment
        } else {
            naga::ShaderStage::Vertex
        },
        multiview: None,
    };
    let mut source = String::new();
    glsl::Writer::new(
        &mut source,
        &module,
        &info,
        &options,
        &pipeline,
        naga::proc::BoundsCheckPolicies::default(),
    )
    .map_err(|error| RenderError::new("D3D9 GLSL translation", format!("{error:?}")))?
    .write()
    .map_err(|error| RenderError::new("D3D9 GLSL translation", format!("{error:?}")))?;
    Ok(source)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn emits_desktop_glsl_430_from_shared_d3d9_program_ir() {
        let code = [
            0xfffe_0200,
            0x0200_0001,
            0x400f_0000,
            0x20e4_0000,
            0x0000_ffff,
        ];
        let program = Program::decode(&code, false).unwrap();
        let source = translate(&program, &Variant::default()).unwrap();
        assert!(source.starts_with("#version 430 core\n"), "{source}");
        assert!(source.contains("void main()"), "{source}");
        assert!(source.contains("gl_Position"), "{source}");
        assert!(!source.contains("#version 310 es"), "{source}");
    }
}
