import Lean.LabelAttribute

/-- A theorem `Rust.Holds (f ...) P` that `progress` may use for a call of `f`. (An attribute is declared in a module
of its own: it cannot be used where it is declared.) -/
register_label_attr rust_spec
