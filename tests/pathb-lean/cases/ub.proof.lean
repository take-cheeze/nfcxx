
namespace Ub

theorem add_overflows : add 2147483647 1 = Rust.fail .overflow := rfl
theorem negate_min : negate Int32.minValue = Rust.fail .overflow := rfl
theorem quot_zero : quot 1 0 = Rust.fail .divByZero := rfl
theorem quot_min : quot Int32.minValue (-1) = Rust.fail .divOverflow := rfl
theorem rest_min : rest Int32.minValue (-1) = Rust.fail .divOverflow := rfl
/-- `unsigned short` operands are promoted to `int`, so their product can overflow. -/
theorem squares_overflows : squares 65535 = Rust.fail .overflow := rfl
theorem shift_wide : shift 1 32 = Rust.fail .undefined := rfl
theorem shift_negative : shift 1 (-1) = Rust.fail .undefined := rfl
theorem no_return : positive 0 = Rust.fail .undefined := rfl
theorem unreachable : never 1 = Rust.fail .undefined := rfl
theorem next_overflows : next 2147483647 = Rust.fail .overflow := rfl
theorem scale_overflows : scale 65536 65536 = Rust.fail .overflow := rfl
/-- Arithmetic on a `short` is done in `int` and converted, which is defined. -/
theorem narrow_wraps : narrow 32767 = Rust.ok (-2768) := rfl

end Ub
