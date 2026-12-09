//! A USC program inside a larger binary: its groups, its branches, and replacing a run of its groups.

use crate::asm::{bytes_of, enum_value, Asm};
use yakogl::shaderc::online::powervr::decode::{decode_group, Group, ALU_CONTROL};
use yakogl::shaderc::online::powervr::isa::ops_for;
use yakogl::shaderc::online::powervr::isa_tables::ENUMS;
use yakogl::shaderc::online::powervr::listing::group_text;

/// One group of a program, at its offset from the program's start.
pub struct Placed {
    pub at: usize,
    pub group: Group,
}

/// What a control group does to the program counter.
pub enum Flow {
    None,
    /// A relative branch: `offset` from the branch group's own first byte.
    Rel { offset: i64 },
    /// Something whose meaning depends on where code sits that this tool does not rewrite.
    Positional(&'static str),
}

pub fn op_names(g: &Group) -> Vec<&'static str> {
    g.instrs().flat_map(|(_, ph, r)| ops_for(r, ph).map(|o| o.name).take(1)).collect()
}

pub fn flow(g: &Group) -> Flow {
    if g.alutype != ALU_CONTROL {
        return Flow::None;
    }
    for (_, _, r) in g.instrs() {
        match r.variant().name {
            "branch" => {
                if r.get("abs") == Some(1) {
                    return Flow::Positional("an absolute branch");
                }
                return Flow::Rel { offset: r.get("offset").unwrap_or(0) as i32 as i64 };
            }
            "sbo" => return Flow::Positional("sbo"),
            _ => {}
        }
    }
    match g.hdr.get("ctrlop").and_then(|v| ENUMS.iter().find(|e| e.name == "ctrlop")?.name_of(v)) {
        Some("lapc") => Flow::Positional("lapc (a return through the link register)"),
        Some("savl") => Flow::Positional("savl (saves the link register)"),
        _ => Flow::None,
    }
}

/// Decode a program from `code[0..]`: up to and including the first group with an end-of-program
/// alignment block, or `len` bytes, whichever comes first.
pub fn decode_program(code: &[u8], len: Option<usize>) -> Result<Vec<Placed>, String> {
    let limit = len.unwrap_or(code.len()).min(code.len());
    let mut out = Vec::new();
    let mut at = 0;
    while at < limit {
        let g = decode_group(&code[..limit], at).map_err(|e| {
            format!("no group decodes at +0x{at:x} ({e:?}); {} group(s) before it", out.len())
        })?;
        let total = g.total;
        let end = g.align_pad != 0;
        out.push(Placed { at, group: g });
        at += total;
        if end && len.is_none() {
            break;
        }
    }
    if len.is_none() && out.last().is_none_or(|p| p.group.align_pad == 0) {
        return Err(format!(
            "ran to the end of the file after {} groups without an end-of-program alignment block: give --len",
            out.len()
        ));
    }
    Ok(out)
}

pub fn cc_name(g: &Group) -> &'static str {
    g.hdr.get("cc").and_then(|v| ENUMS.iter().find(|e| e.name == "cc")?.name_of(v)).unwrap_or("?")
}

/// A listing: one block per group, with its bytes and, for a branch, where it lands.
pub fn listing(code: &[u8], prog: &[Placed], base: usize) -> String {
    let mut s = String::new();
    for p in prog {
        let bytes = &code[p.at..p.at + p.group.total];
        let hex: Vec<String> = bytes.iter().map(|b| format!("{b:02x}")).collect();
        s += &format!("# file 0x{:x}  cc={}  ops={}\n", base + p.at, cc_name(&p.group), op_names(&p.group).join("|"));
        let _ = group_text(&mut s, p.at, &p.group);
        match flow(&p.group) {
            Flow::Rel { offset } => s += &format!("    -> branch to [{:04x}]\n", p.at as i64 + offset),
            Flow::Positional(what) => s += &format!("    -> {what}: depends on where code sits\n"),
            Flow::None => {}
        }
        s += &format!("    .hex {}\n", hex.join(" "));
    }
    s
}

/// The result of a splice.
pub struct Spliced {
    pub code: Vec<u8>,
    pub report: Vec<String>,
}

/// Replace the groups covering `[from, to)` of a program with `new`.
///
/// The program keeps its size, so nothing outside it (the container's offsets and lengths, other
/// programs) moves. When the new code is shorter by a multiple of 4 it is padded with nop groups; any
/// other change of size moves the rest of the program, fixes the relative branches that cross the
/// replaced range, and gives or takes the difference from the program's closing alignment block (as
/// docs/notes/pvr-probe.md D8 did by hand).
pub fn splice(code: &[u8], prog: &[Placed], from: usize, to: usize, new: &[Asm]) -> Result<Spliced, String> {
    let mut report = Vec::new();
    let idx = |at: usize, what: &str| {
        prog.iter().position(|p| p.at == at).ok_or(format!("{what} +0x{at:x} is not the start of a group"))
    };
    let first = idx(from, "--from")?;
    let end = if to == prog.last().map(|p| p.at + p.group.total).unwrap_or(0) {
        prog.len()
    } else {
        idx(to, "--to")?
    };
    if first >= end {
        return Err("--from must come before --to".into());
    }
    let old = &prog[first..end];
    if end == prog.len() {
        return Err("the replaced range includes the program's last group (its alignment block)".into());
    }
    for p in old {
        if !matches!(flow(&p.group), Flow::None) {
            return Err(format!(
                "the replaced range holds a branch or other control transfer at +0x{:x}; keep it outside",
                p.at
            ));
        }
    }
    /* Nothing may land inside the range: its groups are gone. */
    for p in prog {
        match flow(&p.group) {
            Flow::Rel { offset } => {
                let t = p.at as i64 + offset;
                if t > from as i64 && t < to as i64 {
                    return Err(format!("the branch at +0x{:x} lands at +0x{t:x}, inside the replaced range", p.at));
                }
            }
            Flow::Positional(_) | Flow::None => {}
        }
    }

    /* The execution condition: a line's own `.cc`, or else the one every replaced group shares. */
    let ccs: Vec<&str> = old.iter().map(|p| cc_name(&p.group)).collect();
    let shared = ccs.iter().all(|c| *c == ccs[0]).then_some(ccs[0]);
    let mut new_groups = Vec::new();
    for a in new {
        let mut g = a.group;
        if !a.cc_given {
            let c = shared.ok_or(format!(
                "the replaced groups run under different conditions ({}); give `.cc` in the source",
                ccs.join(", ")
            ))?;
            g.hdr.set("cc", enum_value("cc", c)?).map_err(|e| format!("{e:?}"))?;
        }
        new_groups.push(g);
    }
    if let Some(c) = shared {
        report.push(format!("condition: {c} (the replaced groups')"));
    }

    let old_len = to - from;
    let mut body = Vec::new();
    for g in &new_groups {
        body.extend(bytes_of(g)?);
    }
    let delta = body.len() as i64 - old_len as i64;
    report.push(format!(
        "replacing +0x{from:x}..+0x{to:x}: {} group(s), {old_len} bytes -> {} group(s), {} bytes",
        old.len(),
        new_groups.len(),
        body.len()
    ));
    if delta <= 0 && delta % 4 == 0 {
        let pad = (-delta) as usize / 4;
        let cc = match shared {
            Some(c) => enum_value("cc", c)?,
            None => 0,
        };
        for _ in 0..pad {
            let nop = crate::asm::nop_group(cc)?;
            let b = bytes_of(&nop)?;
            if b.len() != 4 {
                return Err(format!("a nop group came out {} bytes, not 4", b.len()));
            }
            body.extend(b);
        }
        if pad > 0 {
            report.push(format!("padded with {pad} nop group(s)"));
        }
        let mut out = code.to_vec();
        out[from..to].copy_from_slice(&body);
        return Ok(Spliced { code: out, report });
    }

    /* The rest of the program moves by `delta`: the closing alignment block absorbs it. */
    let last = prog.last().unwrap();
    let pad = last.group.align_pad as i64 - delta;
    let pad_ok = pad == 0 || (2..=255).contains(&pad);
    let last_total = last.group.total as i64 - last.group.align_pad as i64 + pad;
    if !pad_ok || last_total > 32 {
        return Err(format!(
            "the new code is {} bytes {} than the old, and the program's closing alignment block ({} bytes) \
             cannot {} that: the program would change size, and the container's offsets are not known",
            delta.abs(),
            if delta > 0 { "longer" } else { "shorter" },
            last.group.align_pad,
            if delta > 0 { "give" } else { "take" }
        ));
    }
    for p in prog {
        if let Flow::Positional(what) = flow(&p.group) {
            return Err(format!("+0x{:x} holds {what}; moving code past it is not safe", p.at));
        }
    }
    let moved = |x: usize| if x >= to { (x as i64 + delta) as usize } else { x };
    let mut out = code[..from].to_vec();
    out.extend(&body);
    for p in &prog[end..] {
        let mut g = p.group;
        let mut changed = false;
        if let Flow::Rel { offset } = flow(&g) {
            let t = (p.at as i64 + offset) as usize;
            let new_off = moved(t) as i64 - moved(p.at) as i64;
            if new_off != offset {
                set_branch(&mut g, new_off)?;
                changed = true;
                report.push(format!(
                    "branch at +0x{:x} (now +0x{:x}): offset {offset} -> {new_off}",
                    p.at,
                    moved(p.at)
                ));
            }
        }
        if std::ptr::eq(p, last) {
            let mut g2 = g;
            let pad = pad as usize;
            g2.total = g.total - g.align_pad as usize + pad;
            g2.align_pad = pad as u8;
            g2.hdr.set("length", (g2.total / 2) as u32).map_err(|e| format!("closing group length: {e:?}"))?;
            report.push(format!("closing alignment block: {} -> {pad} bytes", g.align_pad));
            g = g2;
            changed = true;
        }
        /* A group that does not change is copied, not re-encoded: its bytes stay the driver's own. */
        if changed {
            out.extend(bytes_of(&g)?);
        } else {
            out.extend(&code[p.at..p.at + p.group.total]);
        }
    }
    /* and the branches before the range that land after it */
    for p in &prog[..first] {
        let mut g = p.group;
        if let Flow::Rel { offset } = flow(&g) {
            let t = (p.at as i64 + offset) as usize;
            let new_off = moved(t) as i64 - p.at as i64;
            if new_off != offset {
                set_branch(&mut g, new_off)?;
                let b = bytes_of(&g)?;
                if b.len() != g.total {
                    return Err("a re-encoded branch changed size".into());
                }
                out[p.at..p.at + g.total].copy_from_slice(&b);
                report.push(format!("branch at +0x{:x}: offset {offset} -> {new_off}", p.at));
            }
        }
    }
    let prog_len = last.at + last.group.total;
    if out.len() != prog_len {
        return Err(format!("internal: the program came out {} bytes, not {prog_len}", out.len()));
    }
    out.extend(&code[prog_len..]);
    Ok(Spliced { code: out, report })
}

fn set_branch(g: &mut Group, offset: i64) -> Result<(), String> {
    for (_, r) in g.instrs.iter_mut().flatten() {
        if r.variant().name == "branch" {
            return r.set("offset", offset as i32 as u32).map_err(|e| format!("branch offset {offset}: {e:?}"));
        }
    }
    Err("not a branch".into())
}
