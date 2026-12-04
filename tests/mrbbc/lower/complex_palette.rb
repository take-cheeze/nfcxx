# optcarrot's NTSC palette (Nestopia's, made with Complex.polar, +=, * and conjugate): its 512 RGB triples, and the Float before each rounding (to_s, so a different bit shows) for every 9th color; the .want is CRuby's (the pinned mruby has no Complex)
floats = []
palette = (0..511).map do |n|
  tint, level, color = n >> 6 & 7, n >> 4 & 3, n & 0x0f
  level0, level1 = [[-0.12, 0.40], [0.00, 0.68], [0.31, 1.00], [0.72, 1.00]][level]
  level0 = level1 if color == 0x00
  level1 = level0 if color == 0x0d
  level0 = level1 = 0 if color >= 0x0e
  y = (level1 + level0) * 0.5
  s = (level1 - level0) * 0.5
  iq = Complex.polar(s, Math::PI / 6 * (color - 3))
  if tint != 0 && color <= 0x0d
    if tint == 7
      y = (y * 0.79399 - 0.0782838) * 1.13
    else
      level1 = (level1 * (1 - 0.79399) + 0.0782838) * 0.5
      y -= level1 * 0.5
      y -= level1 *= 0.6 if [3, 5, 6].include?(tint)
      iq += Complex.polar(level1, Math::PI / 12 * ([0, 6, 10, 8, 2, 4, 0, 0][tint] * 2 - 7))
    end
  end
  [[105, 0.570], [251, 0.351], [15, 1.015]].map do |angle, gain|
    clr = y + (Complex.polar(gain * 2, (angle - 33) * Math::PI / 180) * iq.conjugate).real
    floats << clr.to_s if n % 9 == 0
    [0, (clr * 255).round, 255].sort[1]
  end
end
[palette, floats]
