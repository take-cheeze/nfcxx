- CUDA: a null check inside an inlined function tests its pointer argument's root, so checks of one pointer merge; the
  caller's checks after an inlined call keep their roots too.
