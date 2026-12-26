- `scripts/uopgen/metis_gen.rb --axm`: the Metis streams fill the IMC and issue the next step's commands while a step computes, and keep
  the weights that are loaded most often in L2 (`--l2=MB`). Twelve models take 4 to 25% less time an image on one core.
