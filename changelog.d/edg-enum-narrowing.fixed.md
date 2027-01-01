- A braced conversion from an unscoped enum without a fixed underlying type is no longer rejected as narrowing when
  the destination holds all of its values, as in `unsigned u{e}`.
