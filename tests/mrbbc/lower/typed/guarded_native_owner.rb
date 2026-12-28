# shims: 1
# guarded receiver of a C++-defined gem class (no Ruby `class TypedPlane` body): mrbbc_cls_word_init populates the
# class-word cell once at the start of mrb_irep_0, and the send guards on it before calling the typed native directly.
def scale_it(o)
  o.scale(21)
end
scale_it(TypedPlane.new)
