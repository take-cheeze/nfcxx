mrbbc: an `A::B` read goes through the constant cache, as an unscoped read already did. RPG Maker 2000's event
interpreter reads `Cmd::X` once per `when` of its command dispatch, and each read walked the long constant list of the
class; on the desktop build of rpg-maker-clone those lookups were about a fifth of the CPU on a map. A native's
`mrb_const_get` and `mrb_class_get_under` take any name, so they use the new uncached `mrbbc_getmcnst_dyn`.
