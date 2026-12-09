//! usc-splice: list, assemble and splice PowerVR Rogue USC instruction groups with yakogl's encoder and
//! decoder. See README.md.

mod asm;
mod compile;
mod prog;

use std::process::exit;

const USAGE: &str = "usage:
  usc-splice scan FILE
      find the runs of groups in FILE that decode up to an end-of-program alignment block, longest first
  usc-splice list FILE --at OFF [--len N]
      decode and list the program at byte OFF of FILE (to its closing alignment block, or N bytes)
  usc-splice asm SRC.s
      assemble SRC.s and list what it made
  usc-splice splice FILE --at OFF --from A --to B SRC.s -o OUT
      replace the groups covering [A, B) of the program at OFF (A and B relative to OFF) with SRC.s
  usc-splice compile frag|vert SHADER.glsl
      compile a GLSL ES shader with yakogl and print its groups as a .s of .hex lines
numbers take 0x for hex";

fn die(msg: impl AsRef<str>) -> ! {
    eprintln!("usc-splice: {}", msg.as_ref());
    exit(1)
}

fn num(s: &str) -> usize {
    asm::parse_num(s).unwrap_or_else(|| die(format!("{s}: not a number"))) as usize
}

struct Args {
    pos: Vec<String>,
    at: Option<usize>,
    len: Option<usize>,
    from: Option<usize>,
    to: Option<usize>,
    out: Option<String>,
}

fn args() -> Args {
    let mut a = Args { pos: vec![], at: None, len: None, from: None, to: None, out: None };
    let mut it = std::env::args().skip(1);
    while let Some(w) = it.next() {
        let mut val = || it.next().unwrap_or_else(|| die(format!("{w} needs a value")));
        match w.as_str() {
            "--at" => a.at = Some(num(&val())),
            "--len" => a.len = Some(num(&val())),
            "--from" => a.from = Some(num(&val())),
            "--to" => a.to = Some(num(&val())),
            "-o" => a.out = Some(val()),
            "-h" | "--help" => {
                println!("{USAGE}");
                exit(0)
            }
            _ if w.starts_with("--") => die(format!("{w}: unknown option\n{USAGE}")),
            _ => a.pos.push(w),
        }
    }
    a
}

fn read(path: &str) -> Vec<u8> {
    std::fs::read(path).unwrap_or_else(|e| die(format!("{path}: {e}")))
}

fn main() {
    let a = args();
    let cmd = a.pos.first().map(String::as_str).unwrap_or_else(|| die(USAGE));
    match cmd {
        "scan" => {
            let file = read(a.pos.get(1).unwrap_or_else(|| die(USAGE)));
            /* Every start offset whose groups decode, one after another, to a group with an alignment block.
             * Starts inside a longer run that end at the same place are the same program: keep the first. */
            let mut runs: Vec<(usize, usize, usize)> = Vec::new();
            for s in 0..file.len() {
                if let Ok(p) = prog::decode_program(&file[s..], None) {
                    let end = s + p.last().map(|x| x.at + x.group.total).unwrap_or(0);
                    if !runs.iter().any(|r| r.2 == end) {
                        runs.push((s, p.len(), end));
                    }
                }
            }
            runs.sort_by_key(|r| std::cmp::Reverse(r.1));
            for (s, n, e) in runs.iter().take(8) {
                println!("0x{s:x}: {n} groups, to 0x{e:x}");
            }
        }
        "list" => {
            let file = read(a.pos.get(1).unwrap_or_else(|| die(USAGE)));
            let at = a.at.unwrap_or_else(|| die("list needs --at"));
            if at >= file.len() {
                die("--at is past the end of the file");
            }
            let code = &file[at..];
            let prog = prog::decode_program(code, a.len).unwrap_or_else(|e| die(e));
            print!("{}", prog::listing(code, &prog, at));
            let end = prog.last().map(|p| p.at + p.group.total).unwrap_or(0);
            println!("# {} groups, {end} bytes (file 0x{at:x}..0x{:x})", prog.len(), at + end);
        }
        "asm" => {
            let path = a.pos.get(1).unwrap_or_else(|| die(USAGE));
            let src = String::from_utf8(read(path)).unwrap_or_else(|_| die("not UTF-8"));
            let groups = asm::assemble(&src).unwrap_or_else(|e| die(format!("{path}: {e}")));
            let mut code = Vec::new();
            for g in &groups {
                code.extend(asm::bytes_of(&g.group).unwrap_or_else(|e| die(e)));
            }
            let prog = prog::decode_program(&code, Some(code.len())).unwrap_or_else(|e| die(e));
            for (p, g) in prog.iter().zip(&groups) {
                println!("# line {}: {}", g.line, g.text);
                print!("{}", prog::listing(&code, std::slice::from_ref(p), 0));
            }
            println!("# {} groups, {} bytes", groups.len(), code.len());
        }
        "splice" => {
            let path = a.pos.get(1).unwrap_or_else(|| die(USAGE));
            let src_path = a.pos.get(2).unwrap_or_else(|| die("splice needs SRC.s"));
            let (at, from, to) = match (a.at, a.from, a.to) {
                (Some(x), Some(y), Some(z)) => (x, y, z),
                _ => die("splice needs --at, --from and --to"),
            };
            let out_path = a.out.as_deref().unwrap_or_else(|| die("splice needs -o OUT"));
            let file = read(path);
            if at >= file.len() {
                die("--at is past the end of the file");
            }
            let src = String::from_utf8(read(src_path)).unwrap_or_else(|_| die("not UTF-8"));
            let new = asm::assemble(&src).unwrap_or_else(|e| die(format!("{src_path}: {e}")));
            let code = &file[at..];
            let prog = prog::decode_program(code, a.len).unwrap_or_else(|e| die(e));
            let s = prog::splice(code, &prog, from, to, &new).unwrap_or_else(|e| die(e));
            /* The result must decode as a program again, group for group, to the same end. */
            let back = prog::decode_program(&s.code, a.len).unwrap_or_else(|e| die(format!("the result: {e}")));
            let end = |p: &[prog::Placed]| p.last().map(|p| p.at + p.group.total).unwrap_or(0);
            if end(&back) != end(&prog) {
                die("the result's program ends somewhere else");
            }
            let mut out = file[..at].to_vec();
            out.extend(&s.code);
            assert_eq!(out.len(), file.len());
            std::fs::write(out_path, &out).unwrap_or_else(|e| die(format!("{out_path}: {e}")));
            for r in &s.report {
                println!("{r}");
            }
            let changed: Vec<usize> = (0..out.len()).filter(|&i| out[i] != file[i]).collect();
            println!(
                "{out_path}: {} bytes differ, file 0x{:x}..0x{:x}",
                changed.len(),
                changed.first().copied().unwrap_or(0),
                changed.last().map(|x| x + 1).unwrap_or(0)
            );
        }
        "compile" => {
            let stage = a.pos.get(1).unwrap_or_else(|| die(USAGE));
            let path = a.pos.get(2).unwrap_or_else(|| die(USAGE));
            let src = String::from_utf8(read(path)).unwrap_or_else(|_| die("not UTF-8"));
            print!("{}", compile::compile(stage, &src).unwrap_or_else(|e| die(format!("{path}: {e}"))));
        }
        _ => die(USAGE),
    }
}
