// The glue of the C-hosted link (tools/mmtk-mrbbc/mrustc.sh): mrustc writes the allocator shim (__rust_alloc ...), the
// alloc-error and panic_impl bindings only into an executable's C, so this program is built for them, and its C compiled
// with its main renamed away (the program that links the archive has its own).
extern crate mmtk_mrbbc;

fn main() {
    mmtk_mrbbc::mrbbc_mmtk_init as extern "C" fn();
}
