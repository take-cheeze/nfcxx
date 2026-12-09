//! yakogl's own compiler, as a source of groups to splice: a GLSL ES shader compiled for the AM62P's
//! BXS-4-64 and printed as `.hex` lines, each with its listing as comments.
//!
//! The program around the groups follows yakogl's ABI (its shared-register layout, its PDS programs,
//! its output registers), not the closed driver's. What can be lifted out of it is ALU code, with its
//! registers renamed to the ones the closed driver's program uses (`.hex ... map=`).

use crate::prog;
use std::ffi::{c_char, CStr};
use yakogl::shaderc::online::SHC_ONLINE;
use yakogl::shaderc::{ShcShader, SHC_STAGE_FRAGMENT, SHC_STAGE_VERTEX};

pub fn compile(stage: &str, src: &str) -> Result<String, String> {
    let st = match stage {
        "frag" => SHC_STAGE_FRAGMENT,
        "vert" => SHC_STAGE_VERTEX,
        _ => return Err(format!("{stage}: the stage is frag or vert")),
    };
    let text = format!("{src}\0");
    let mut out = ShcShader::ZERO;
    let mut log = [0 as c_char; 2048];
    let f = SHC_ONLINE.compile.ok_or("yakogl was built without its online compiler")?;
    // SAFETY: a NUL-terminated source, a real output, a log of the size given.
    let rc = unsafe { f(st, text.as_ptr() as *const c_char, &mut out, log.as_mut_ptr(), log.len()) };
    if rc != 0 {
        // SAFETY: the compiler NUL-terminates its log.
        let why = unsafe { CStr::from_ptr(log.as_ptr()) }.to_string_lossy().into_owned();
        return Err(format!("yakogl refused it (rc {rc}): {why}"));
    }
    let bytes: Vec<u8> = out.usc_words().iter().flat_map(|w| w.to_le_bytes()).collect();
    let p = prog::decode_program(&bytes, Some(bytes.len()))?;
    let mut s = format!("# yakogl {stage} shader: {} groups, {} bytes\n", p.len(), bytes.len());
    for line in prog::listing(&bytes, &p, 0).lines() {
        if line.trim_start().starts_with(".hex") {
            s += line.trim_start();
        } else {
            s += "# ";
            s += line;
        }
        s += "\n";
    }
    Ok(s)
}
