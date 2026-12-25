- cuda: a member reference chosen by a `switch` or a branch in an inlined function (`v[i]` of a `vec3` whose `operator[]`
  is a `switch`) reads and writes that member; it was the last one named.
- cuda: finding a device variable does not leave an error for the next `cudaGetLastError`.
