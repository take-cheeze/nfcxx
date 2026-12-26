- The copier of `scripts/veryl_litex.py` can write the registers of a kernel's runs itself, from a list in the SDRAM (`list_base`,
  `list_pairs`), and a kernel's arguments are registers that can only be written. With the NVDLA-style module the CPU read that list while
  the copier stored, and each of its reads held the copier up for about 10 cycles: a word took 1.30 cycles to store, and takes 1.07. Layers
  that have neither their input nor their weights in the module at once load the input half as often (`Plan::weights_wait`), and a pooling's or
  a sum's weights are loaded once (`Layer::pool`). MobileNetV2 on a Tang Nano 20K: 7.60 million cycles an image, not 8.25, 127 ms at 60 MHz;
  ResNet-8 263,254, not 286,769. `run.sh` asks for seed 2 with 4 kernels at a time: of 4 seeds 2 reach 60 MHz by the analyser.
