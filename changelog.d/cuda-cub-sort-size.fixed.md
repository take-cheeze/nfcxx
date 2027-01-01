- CUDA: `cub::DeviceRadixSort::SortPairs` asked for its size without arrays gave the size of a sort of keys alone, and the sort
  itself then failed.
