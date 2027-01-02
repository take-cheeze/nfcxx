# CORE_RESULTS: Math's lines (the pinned mruby has no Math, so core_results_math.want holds the output)
def f(x) = [Math.sin(x), Math.cos(x), Math.tan(x), Math.atan2(x, 2), Math.hypot(x, 4)].map { |v| v.is_a?(Float) }
[f(0), f(3.5), f(1 << 70), Math.hypot(3, 4)]
