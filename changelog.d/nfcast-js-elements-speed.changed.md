- nfcast-js: typed array elements and property reads take about a third less time, `map` half, and callbacks written as
  arrow functions are called as fast as others. Fixed: lowered code (`tools/nfcast-js-aot`) could store into a typed array
  over an immutable ArrayBuffer.
