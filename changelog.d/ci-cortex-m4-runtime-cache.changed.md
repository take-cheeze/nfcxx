The Cortex-M4 lowering legs keep each fixture's trimmed runtime object by a digest of its preprocessed source
(`MRBBC_RT_OBJ_CACHE`, cached in CI between runs), and `scripts/mrbbc-used-builtins.rb` takes 0.3 s a program, not 1.9 s.
