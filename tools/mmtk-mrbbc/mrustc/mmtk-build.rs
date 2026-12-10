// nfcxx (tools/mmtk-mrbbc/mrustc.sh): mmtk's own build script runs the `built` crate, whose git2 dependency (libgit2's C,
// through the cc crate) is not built here. This one writes the constants src/build_info.rs reads, without git's.
use std::io::Write;

fn main() {
    let out = std::env::var("OUT_DIR").unwrap();
    let mut f = std::fs::File::create(format!("{}/built.rs", out)).unwrap();
    let version = std::env::var("CARGO_PKG_VERSION").unwrap_or_default();
    writeln!(f, "pub const PKG_VERSION: &str = \"{}\";", version).unwrap();
    writeln!(f, "pub const FEATURES_STR: &str = \"\";").unwrap();
    writeln!(f, "pub const GIT_COMMIT_HASH: Option<&str> = None;").unwrap();
    writeln!(f, "pub const GIT_DIRTY: Option<bool> = None;").unwrap();
}
