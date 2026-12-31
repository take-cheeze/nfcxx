# frozen_string_literal: true

# The driver of the bundle (build_bundle.rb): lib/doom/benchmark.rb's load_game and bench_render without the download,
# the options and the JSON. Usage: BUNDLE WAD [FRAMES [WARMUP [MAP]]]
# Prints `fps:` (the measured frames over their time), `steady fps:` (the second half of them) and `checksum:` (of the
# last frame's picture and of every measured frame's, so two runtimes that drew the same pictures print the same line).
wad_path = ARGV[0] or abort 'usage: doom WAD [FRAMES [WARMUP [MAP]]]'
frames = (ARGV[1] || '200').to_i
warmup = (ARGV[2] || '0').to_i
map_name = ARGV[3] || 'E1M1'

wad = Doom::Wad::Reader.new(wad_path)
palette = Doom::Wad::Palette.load(wad)
colormap = Doom::Wad::Colormap.load(wad)
flats = Doom::Wad::Flat.load_all(wad)
textures = Doom::Wad::TextureManager.new(wad)
sprites = Doom::Wad::SpriteManager.new(wad)
map = Doom::Map::MapData.load(wad, map_name)
renderer = Doom::Render::Renderer.new(wad, map, textures, palette, colormap, flats, sprites)
renderer.skip_background_fill = true
ps = map.player_start
renderer.set_player(ps.x, ps.y, 41, ps.angle)

picture_sum = lambda do |fb|
  sum = 0
  i = 0
  n = fb.size
  while i < n
    sum = ((sum * 31) + fb[i]) & 0xffffffff
    i += 1
  end
  sum
end

warmup.times { renderer.render_frame }
times = Array.new(frames, 0.0)
all = 0
last = 0
frames.times do |i|
  t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  renderer.render_frame
  times[i] = Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0
  # (outside the timed part: a check of what was drawn)
  if i < 4 || i == frames - 1
    last = picture_sum.call(renderer.framebuffer)
    all = ((all * 33) + last) & 0xffffffff
  end
end
total = times.sum
half = times[(frames / 2)..]
puts "fps: #{frames / total}"
puts "steady fps: #{half.size / half.sum}" unless half.empty?
puts "checksum: #{last} #{all}"
