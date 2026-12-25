- The NVDLA-style module on the LiteX SoC with 4 kernels at a time (`docs/notes/veryl-nvdla.md`) waits less for its copies: the input's
  memory has 16 KiB and the output's 8, the 6 block RAMs that were free, and `plan()` estimates a layer by its runs (a run takes the longer of
  its computing and the copies beside it; the first load and the last store are alone; fewer lines a strip where that is quicker). A layer whose
  input is an image takes 8 kernels a step as the others do. MobileNetV2 on a Tang Nano 20K: 9.17 million cycles an image, not 10.92, ResNet-8
  287,292, not 299,356. With these memories 4 of 4 seeds reached 60 MHz by the analyser, so `run.sh` asks for 60 again: 153 ms and 4.8 ms.
