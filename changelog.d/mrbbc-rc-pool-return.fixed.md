mrbbc: with precise roots or reference counting, the object pool joins its free cells and returns empty chunks to
`malloc` again, as the conservative collector does (about 10 KB less heap at the peak on a Wio Terminal).
