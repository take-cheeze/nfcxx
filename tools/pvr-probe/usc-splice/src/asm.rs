//! A small assembler for USC instruction groups, built on yakogl's tables and group builder.
//!
//! One group per line. `#` starts a comment. The forms:
//!
//! ```text
//! fmad r4 = r0, -r1, |sh3|        one phase-0 main-ALU operation, by yakogl's name (fadd, fmul, fmad,
//!                                 mbyp, frcp, imadd32, add64_32, ...), destination(s) before `=`
//! imadd32 r4 = r0, r1, r2 s=1     KEY=VALUE sets a field of the instruction (an enum name or a number)
//! int8_16 r4 = r0, r1, r2 op=mad_0_1 f=8bit s0ch=1 sat=1
//!                                 the 8/16-bit integer instruction of docs/notes/pvr-probe.md D8: the
//!                                 1-byte form, or the 3-byte ext_sel form when an ext field is given
//!                                 (never the 2-byte ext form, which the A733 runs as garbage)
//! nop                             a control nop group (4 bytes)
//! .hex 26 02 ea ...               one or more raw groups, decoded to check them
//! .hex ... map=r0:r12,sh1:r5      the same, with registers renamed: in the same section forms, or in
//!                                 wider ones (the group grows) when a new register doesn't fit them
//! .hex ... smap=r0:r12            the same, renaming sources only
//! .cc if(p0)                      the execution condition of the groups that follow (e1_zx is "always")
//! ```
//!
//! Header fields go on the operation line too: `rpt=N` (repeat), `olchk=1`, `atom=1`, `end=1`; a group
//! with none of them takes the 2-byte `main_brief` header, as the closed compiler's groups mostly do.
//! Operands: `rN` temporary, `shN` shared, `cN` coefficient, `viN` vertex input, `spN` special,
//! `i0:N` / `i1:N` indexed. `-x` negates, `|x|` takes the absolute value.

use yakogl::shaderc::online::powervr::assemble::{close, Parts};
use yakogl::shaderc::online::powervr::decode::{decode_group, Group, ALU_CONTROL, ALU_MAIN, MAX_INSTRS};
use yakogl::shaderc::online::powervr::encode::encode_group;
use yakogl::shaderc::online::powervr::instr::instr_region;
use yakogl::shaderc::online::powervr::isa::{bit_set, BitSetId, Region, PH_0, PH_CTRL};
use yakogl::shaderc::online::powervr::isa_tables::{ENUMS, OPS};
use yakogl::shaderc::online::powervr::legalise::{choose_dst_variant, choose_src_variant, fill_dsts, fill_srcs};
use yakogl::shaderc::online::powervr::operands::{dsts, srcs, Operand};
use yakogl::shaderc::online::powervr::pack;
use yakogl::shaderc::online::powervr::sel::Mods;

/// One assembled group, with the source line it came from.
pub struct Asm {
    pub line: usize,
    pub text: String,
    pub group: Group,
    /// Whether the line named its own execution condition (`.cc`), so a splice must not replace it.
    pub cc_given: bool,
}

pub fn leak(s: &str) -> &'static str {
    Box::leak(s.to_string().into_boxed_str())
}

/// The value of an enumeration element by name, for the enum a field of `set` uses.
fn field_value(set: BitSetId, field: &str, text: &str) -> Result<u32, String> {
    if let Some(v) = parse_num(text) {
        return Ok(v);
    }
    let s = bit_set(set);
    for v in s.variants {
        for u in v.uses {
            if u.name == field {
                if let Some(e) = s.fields[u.field].enum_id {
                    if let Some((val, _)) = ENUMS[e].elems.iter().find(|(_, n)| *n == text) {
                        return Ok(*val);
                    }
                    let names: Vec<_> = ENUMS[e].elems.iter().map(|(_, n)| *n).collect();
                    return Err(format!("{field}={text}: not one of {}", names.join(", ")));
                }
            }
        }
    }
    Err(format!("{field}={text}: not a number, and {field} has no named values"))
}

pub fn parse_num(t: &str) -> Option<u32> {
    if let Some(h) = t.strip_prefix("0x") {
        u32::from_str_radix(h, 16).ok()
    } else if let Some(n) = t.strip_prefix('-') {
        n.parse::<i64>().ok().map(|v| (-v) as u32)
    } else {
        t.parse().ok()
    }
}

pub fn enum_value(name: &str, elem: &str) -> Result<u32, String> {
    let e = ENUMS.iter().find(|e| e.name == name).ok_or(format!("no enum {name}"))?;
    e.elems.iter().find(|(_, n)| *n == elem).map(|(v, _)| *v).ok_or_else(|| {
        let names: Vec<_> = e.elems.iter().map(|(_, n)| *n).collect();
        format!("{name} {elem}: not one of {}", names.join(", "))
    })
}

/// A register operand: `r4`, `sh3`, `c0`, `vi2`, `sp1`, `i0:5`.
pub fn parse_reg(t: &str) -> Result<Operand, String> {
    let banks: [(&str, u32); 7] =
        [("sh", 4), ("sp", 0), ("vi", 2), ("i0:", 6), ("i1:", 7), ("r", 1), ("c", 3)];
    for (p, bank) in banks {
        if let Some(n) = t.strip_prefix(p) {
            if let Ok(index) = n.parse::<u32>() {
                return Ok(Operand { bank, index });
            }
        }
    }
    Err(format!("{t}: not a register (rN, shN, cN, viN, spN, i0:N, i1:N)"))
}

pub fn reg_text(o: Operand) -> String {
    match o.bank {
        0 => format!("sp{}", o.index),
        1 => format!("r{}", o.index),
        2 => format!("vi{}", o.index),
        3 => format!("c{}", o.index),
        4 => format!("sh{}", o.index),
        5 => format!("ca{}", o.index),
        6 => format!("i0:{}", o.index),
        _ => format!("i1:{}", o.index),
    }
}

/// A source with its modifiers: `-r1`, `|r1|`, `-|r1|`.
fn parse_src(t: &str) -> Result<(Operand, Mods), String> {
    let mut m = Mods::default();
    let mut s = t;
    if let Some(r) = s.strip_prefix('-') {
        m.neg = true;
        s = r;
    }
    if let Some(r) = s.strip_prefix('|').and_then(|r| r.strip_suffix('|')) {
        m.abs = true;
        s = r;
    }
    Ok((parse_reg(s)?, m))
}

const HDR_KEYS: [&str; 4] = ["rpt", "olchk", "atom", "end"];
const INT8_16_EXT: [&str; 6] = ["sat", "s0ch", "s1ch", "s2ch", "s2neg", "s2abs"];

fn variant_named(set: BitSetId, name: &str) -> Result<u16, String> {
    bit_set(set).variants.iter().position(|v| v.name == name).map(|i| i as u16).ok_or(format!("no variant {name}"))
}

/// The header of a main-ALU group: `main_brief` unless a field only `main` has is wanted.
fn main_header(hdr_extra: &[(&'static str, u32)], cc: u32) -> Result<Region, String> {
    let brief = hdr_extra.iter().all(|(k, v)| *v == 0 || *k == "olchk");
    let mut h = Region::new(BitSetId::IgrpHdr, variant_named(BitSetId::IgrpHdr, if brief { "main_brief" } else { "main" })?);
    let oporg = pack::oporg_for(&[PH_0]).ok_or("no oporg for phase 0")?;
    h.set("oporg", oporg).map_err(|e| format!("{e:?}"))?;
    h.set("cc", cc).map_err(|e| format!("{e:?}"))?;
    for (k, v) in hdr_extra {
        h.set(k, *v).map_err(|e| format!("header {k}: {e:?}"))?;
    }
    Ok(h)
}

/// The narrowest upper source variant: the empty placeholder every main-ALU group carries.
fn narrowest_upper() -> Result<u16, String> {
    bit_set(BitSetId::Src)
        .variants
        .iter()
        .enumerate()
        .filter(|(_, v)| v.upper_src == Some(true))
        .min_by_key(|(_, v)| v.bytes)
        .map(|(i, _)| i as u16)
        .ok_or("no upper source variant".into())
}

/// A main-ALU group of one phase-0 instruction `instr`, as yakogl's `assemble::build_group` makes one.
fn main_group(
    instr: Region,
    dst: &[Operand],
    src: &[Operand],
    hdr_extra: &[(&'static str, u32)],
    cc: u32,
) -> Result<Group, String> {
    let mut src_ops: [Option<Operand>; 6] = [None; 6];
    for (i, s) in src.iter().enumerate() {
        src_ops[i] = Some(*s);
    }
    let mut dst_ops: [Option<Operand>; 2] = [None; 2];
    for (i, d) in dst.iter().enumerate() {
        dst_ops[i] = Some(*d);
    }
    let mut instrs: [Option<(u8, Region)>; MAX_INSTRS] = [None; MAX_INSTRS];
    let slot = pack::slot_of(PH_0).ok_or("no slot for phase 0")?;
    instrs[slot as usize] = Some((PH_0, instr));
    let lower = if src.is_empty() {
        None
    } else {
        let v = choose_src_variant(&src_ops, 0).map_err(|e| format!("sources {e:?}"))?;
        let mut r = Region::new(BitSetId::Src, v);
        fill_srcs(&mut r, &src_ops, 0).map_err(|e| format!("sources {e:?}"))?;
        Some(r)
    };
    let dstr = if dst.is_empty() {
        None
    } else {
        let v = choose_dst_variant(&dst_ops).map_err(|e| format!("destinations {e:?}"))?;
        let mut r = Region::new(BitSetId::Dst, v);
        fill_dsts(&mut r, &dst_ops).map_err(|e| format!("destinations {e:?}"))?;
        Some(r)
    };
    let has_lower = lower.is_some();
    let upper = if pack::upper_present(has_lower) { Some(Region::new(BitSetId::Src, narrowest_upper()?)) } else { None };
    let iss = pack::iss_present(ALU_MAIN, has_lower).then(|| Region::new(BitSetId::Iss, 0));
    let mut hdr = main_header(hdr_extra, cc)?;
    if !dst.is_empty() {
        hdr.set("w0p", 1).map_err(|e| format!("{e:?}"))?;
    }
    if dst.len() > 1 {
        hdr.set("w1p", 1).map_err(|e| format!("{e:?}"))?;
    }
    let parts = Parts { alutype: ALU_MAIN, instrs, lower, upper, iss, dst: dstr, align_pad: 0 };
    close(&parts, hdr).map_err(|e| format!("{e:?}"))
}

/// A control `nop` group under condition `cc`.
pub fn nop_group(cc: u32) -> Result<Group, String> {
    let r = instr_region("nop", PH_CTRL, &[Mods::default(); 3], &[]).map_err(|e| format!("{e:?}"))?;
    let mut instrs: [Option<(u8, Region)>; MAX_INSTRS] = [None; MAX_INSTRS];
    instrs[pack::slot_of(PH_CTRL).ok_or("no control slot")? as usize] = Some((PH_CTRL, r));
    let mut hdr = Region::new(BitSetId::IgrpHdr, pack::header_variant_of(ALU_CONTROL).ok_or("no control header")?);
    hdr.set("cc", cc).map_err(|e| format!("{e:?}"))?;
    hdr.set("ctrlop", enum_value("ctrlop", "nop")?).map_err(|e| format!("{e:?}"))?;
    let parts = Parts { alutype: ALU_CONTROL, instrs, lower: None, upper: None, iss: None, dst: None, align_pad: 0 };
    close(&parts, hdr).map_err(|e| format!("{e:?}"))
}

/// The `int8_16` instruction region: the 1-byte form, or the 3-byte `ext_sel` one when any of its
/// fields or a source modifier is wanted.
fn int8_16_region(keys: &[(String, String)], mods: &[Mods; 3]) -> Result<Region, String> {
    let ext = keys.iter().any(|(k, _)| INT8_16_EXT.contains(&k.as_str())) || mods.iter().any(|m| m.neg || m.abs);
    let mut r = Region::new(BitSetId::Main, variant_named(BitSetId::Main, if ext { "int8_16_ext_sel" } else { "int8_16" })?);
    let mut op_given = false;
    for (k, v) in keys {
        let name = match k.as_str() {
            "op" => "int8_16_op",
            k => leak(k),
        };
        op_given |= name == "int8_16_op";
        let val = field_value(BitSetId::Main, name, v)?;
        r.set(name, val).map_err(|e| format!("int8_16 {k}: {e:?}"))?;
    }
    if !op_given {
        return Err("int8_16 needs op=add|mul|mad_0_1|mad_2_3".into());
    }
    for (slot, m) in mods.iter().enumerate() {
        for (want, name) in [(m.neg, ["s0neg", "s1neg", "s2neg"][slot]), (m.abs, ["s0abs", "s1abs", "s2abs"][slot])] {
            if want {
                r.set(name, 1).map_err(|_| format!("int8_16 has no {name}"))?;
            }
        }
    }
    Ok(r)
}

/// Rename registers in a decoded group, keeping every section's form.
/// With `srcs_only`, destinations keep their registers.
pub fn remap(g: &mut Group, map: &[(Operand, Operand)], srcs_only: bool) -> Result<(), String> {
    let look = |o: Operand| map.iter().find(|(f, _)| *f == o).map(|(_, t)| *t);
    const SB: [&str; 6] = ["sb0", "sb1", "sb2", "sb3", "sb4", "sb5"];
    const S: [&str; 6] = ["s0", "s1", "s2", "s3", "s4", "s5"];
    for r in [&mut g.lower, &mut g.upper].into_iter().flatten() {
        for (slot, o) in srcs(r).iter().enumerate() {
            if let Some(to) = o.and_then(look) {
                r.set(SB[slot], to.bank).map_err(|e| format!("{} -> {}: {e:?}", reg_text(o.unwrap()), reg_text(to)))?;
                r.set(S[slot], to.index).map_err(|e| format!("{} -> {}: {e:?}", reg_text(o.unwrap()), reg_text(to)))?;
            }
        }
    }
    if let Some(r) = g.dst.as_mut().filter(|_| !srcs_only) {
        let names = if r.variant().uses.iter().any(|u| u.name == "dN") { [("dbN", "dN"), ("", "")] } else { [("db0", "d0"), ("db1", "d1")] };
        for (slot, o) in dsts(r).iter().enumerate() {
            if let Some(to) = o.and_then(look) {
                let (bn, dn) = names[slot];
                r.set(bn, to.bank).map_err(|e| format!("{} -> {}: {e:?}", reg_text(o.unwrap()), reg_text(to)))?;
                r.set(dn, to.index).map_err(|e| format!("{} -> {}: {e:?}", reg_text(o.unwrap()), reg_text(to)))?;
            }
        }
    }
    Ok(())
}

/// `remap` for when a new register doesn't fit the group's source or destination form: rebuild those
/// sections in the narrowest form that holds the renamed operands (keeping the source mux `is0`), and
/// close the group again, so it can grow.
pub fn remap_wide(g: &Group, map: &[(Operand, Operand)], srcs_only: bool) -> Result<Group, String> {
    let look = |o: Operand| map.iter().find(|(f, _)| *f == o).map(|(_, t)| *t).unwrap_or(o);
    let mut parts = Parts {
        alutype: g.alutype,
        instrs: g.instrs,
        lower: g.lower,
        upper: g.upper,
        iss: g.iss,
        dst: g.dst,
        align_pad: g.align_pad,
    };
    for r in [&mut parts.lower, &mut parts.upper].into_iter().flatten() {
        let ops = srcs(r).map(|o| o.map(look));
        let mux = r.get("is0").unwrap_or(0);
        let v = choose_src_variant(&ops, mux).map_err(|e| format!("sources {e:?}"))?;
        let mut n = Region::new(BitSetId::Src, v);
        fill_srcs(&mut n, &ops, mux).map_err(|e| format!("sources {e:?}"))?;
        *r = n;
    }
    if let Some(r) = parts.dst.as_mut().filter(|_| !srcs_only) {
        let ops = dsts(r).map(|o| o.map(look));
        let v = choose_dst_variant(&ops).map_err(|e| format!("destinations {e:?}"))?;
        let mut n = Region::new(BitSetId::Dst, v);
        fill_dsts(&mut n, &ops).map_err(|e| format!("destinations {e:?}"))?;
        *r = n;
    }
    close(&parts, g.hdr).map_err(|e| format!("{e:?}"))
}

/// Encode one group.
pub fn bytes_of(g: &Group) -> Result<Vec<u8>, String> {
    let mut out = vec![0u8; g.total];
    encode_group(g, &mut out, 0).map_err(|e| format!("encode: {e:?}"))?;
    Ok(out)
}

fn parse_hex(words: &[&str]) -> Result<Vec<u8>, String> {
    let mut out = Vec::new();
    for w in words {
        let w = w.trim_end_matches(',');
        if w.len() % 2 != 0 {
            return Err(format!("{w}: hex bytes come in pairs"));
        }
        for i in (0..w.len()).step_by(2) {
            out.push(u8::from_str_radix(&w[i..i + 2], 16).map_err(|_| format!("{w}: not hex"))?);
        }
    }
    Ok(out)
}

/// Assemble a whole source.
pub fn assemble(src: &str) -> Result<Vec<Asm>, String> {
    let mut out = Vec::new();
    let mut cc: Option<u32> = None;
    for (n, raw) in src.lines().enumerate() {
        let line = n + 1;
        let text = raw.split('#').next().unwrap().trim();
        if text.is_empty() {
            continue;
        }
        let err = |e: String| format!("line {line}: {e}\n    {raw}");
        let words: Vec<&str> = text.split_whitespace().collect();
        let groups: Vec<Group> = match words[0] {
            ".cc" => {
                cc = Some(enum_value("cc", words.get(1).ok_or_else(|| err("`.cc` needs a condition".into()))?).map_err(err)?);
                continue;
            }
            ".hex" => {
                let (hex, map): (Vec<&str>, Vec<&str>) =
                    words[1..].iter().partition(|w| !w.starts_with("map=") && !w.starts_with("smap="));
                let srcs_only = map.iter().any(|m| m.starts_with("smap="));
                if srcs_only && map.iter().any(|m| m.starts_with("map=")) {
                    return Err(err("give map= or smap=, not both".into()));
                }
                let bytes = parse_hex(&hex).map_err(err)?;
                let mut pairs = Vec::new();
                for m in map {
                    for p in m[m.find('=').unwrap() + 1..].split(',').filter(|p| !p.is_empty()) {
                        let (a, b) = p.split_once(':').ok_or_else(|| err(format!("{p}: a rename is FROM:TO")))?;
                        pairs.push((parse_reg(a).map_err(err)?, parse_reg(b).map_err(err)?));
                    }
                }
                let mut gs = Vec::new();
                let mut off = 0;
                while off < bytes.len() {
                    let mut g = decode_group(&bytes, off).map_err(|e| err(format!("byte {off}: {e:?}")))?;
                    off += g.total;
                    let mut h = g;
                    if remap(&mut h, &pairs, srcs_only).is_ok() {
                        g = h;
                    } else {
                        g = remap_wide(&g, &pairs, srcs_only).map_err(err)?;
                    }
                    if let Some(c) = cc {
                        g.hdr.set("cc", c).map_err(|e| err(format!("{e:?}")))?;
                    }
                    gs.push(g);
                }
                gs
            }
            "nop" => vec![nop_group(cc.unwrap_or(0)).map_err(err)?],
            op => vec![op_group(op, &words[1..], cc.unwrap_or(0)).map_err(err)?],
        };
        for g in groups {
            /* Every group must read back as itself: the decoder is the check that the hardware's
             * reading of the header (its length above all) agrees with what was built. */
            let b = bytes_of(&g).map_err(err)?;
            let back = decode_group(&b, 0).map_err(|e| err(format!("does not decode: {e:?}")))?;
            if back.total != g.total || bytes_of(&back).map_err(err)? != b {
                return Err(err("does not read back as built".into()));
            }
            out.push(Asm { line, text: text.to_string(), group: g, cc_given: cc.is_some() });
        }
    }
    Ok(out)
}

/// `OP DST[, DST] = SRC, SRC, SRC KEY=VALUE ...`
fn op_group(op: &str, rest: &[&str], cc: u32) -> Result<Group, String> {
    /* Destinations are what comes before a standalone `=`; without one there are none. */
    let (lhs, rhs) = match rest.iter().position(|w| *w == "=") {
        Some(i) => (rest[..i].join(" "), rest[i + 1..].join(" ")),
        None => (String::new(), rest.join(" ")),
    };
    let dst: Vec<Operand> =
        lhs.split(',').map(str::trim).filter(|s| !s.is_empty()).map(parse_reg).collect::<Result<_, _>>()?;
    let mut src = Vec::new();
    let mut mods = [Mods::default(); 3];
    let mut keys: Vec<(String, String)> = Vec::new();
    for w in rhs.split([',', ' ']).map(str::trim).filter(|s| !s.is_empty()) {
        if let Some((k, v)) = w.split_once('=') {
            keys.push((k.to_string(), v.to_string()));
        } else {
            let (o, m) = parse_src(w)?;
            if src.len() == 3 {
                return Err("more than three sources".into());
            }
            mods[src.len()] = m;
            src.push(o);
        }
    }
    if dst.len() > 2 {
        return Err("more than two destinations".into());
    }
    let mut hdr_extra = Vec::new();
    keys.retain(|(k, v)| {
        if let Some(h) = HDR_KEYS.iter().find(|h| *h == k) {
            hdr_extra.push((*h, parse_num(v).unwrap_or(u32::MAX)));
            false
        } else {
            true
        }
    });
    if let Some((k, _)) = hdr_extra.iter().find(|(_, v)| *v == u32::MAX) {
        return Err(format!("{k}: needs a number"));
    }
    let instr = if op == "int8_16" {
        int8_16_region(&keys, &mods)?
    } else {
        let name = OPS
            .iter()
            .find(|o| o.name == op && o.phase == PH_0 && o.set == BitSetId::Main as u8)
            .map(|o| o.name)
            .ok_or_else(|| format!("{op}: not a phase-0 main-ALU operation yakogl knows (or int8_16, nop, .hex)"))?;
        let mut extra = Vec::new();
        for (k, v) in &keys {
            let k = leak(k);
            extra.push((k, field_value(BitSetId::Main, k, v)?));
        }
        instr_region(name, PH_0, &mods, &extra).map_err(|e| format!("{e:?}"))?
    };
    main_group(instr, &dst, &src, &hdr_extra, cc)
}
