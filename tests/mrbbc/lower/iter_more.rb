def stop_any(xs)
  xs.any? { |x| return x * 10 if x > 2; false }
end
def stop_all(xs)
  xs.all? { |x| return x + 100 if x == 2; true }
end
def stop_select(xs)
  xs.select { |x| return x * 20 if x == 3; x > 0 }
end
def stop_ewi(xs)
  xs.each_with_index { |x, i| return [x, i] if i == 1 }
end
def stop_ek(h)
  h.each_key { |k| return k if k == :b }
end
ewi = []
r_ewi = [10, 20, 30].each_with_index { |x, i| ewi << [x, i] }
ek = []
r_ek = {a: 1, b: 2, c: 3}.each_key { |k| ek << k }
brk = [1, 2, 3, 4].select { |x| break 99 if x == 3; x > 0 }
[[1, 2, 3].any? { |x| x > 2 }, [1, 2].any? { |x| x > 2 }, [].any? { |x| x > 0 }, [nil, 1].any?(&:nil?), [1, 2, 3].all? { |x| x > 0 }, [1, 0, 3].all? { |x| x > 0 }, [].all? { |x| x > 0 }, [1, 2, 3, 4].select { |x| x > 2 }, [1, nil, 2].select(&:nil?), ewi, r_ewi, ek, r_ek, brk, stop_any([1, 2, 3]), stop_all([1, 2, 3]), stop_select([1, 2, 3]), stop_ewi([10, 20, 30]), stop_ek({a: 1, b: 2})]
