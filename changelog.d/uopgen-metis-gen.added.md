- uopgen: `scripts/uopgen/metis_gen.rb`, the Axelera Metis program generator in Ruby. It lowers a traced int8 CNN
  graph to the Metis IR (stem, fused residual, offset storage, MVM bias), then emits the AxScript program and its
  constants. It is a port of the mtg Python generator, identical on 18 models (`--compare`). It also applies the
  MVM-bias guard to real channels only, and offset-stores relu adds whatever their readers' fold (basic-block
  ResNets). See `docs/notes/uop-metis-gen.md` and `tests/uop/metis/test_metis_gen.rb`.
