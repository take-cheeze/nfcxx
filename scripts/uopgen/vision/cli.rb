#!/usr/bin/env ruby
# frozen_string_literal: true
# The filters of an ffmpeg command as a model or as native code, without Python:
#   cli.rb -o OUT.onnx|OUT.c|OUT.so [--size WxH] [--custom] [--like FFMPEG] 'ffmpeg -s 1920x1080 -pix_fmt yuv420p -i in.yuv -vf "hflip,unsharp" out.yuv'
require "optparse"
require_relative "../vision"
require_relative "probe"

out = size = like = nil
custom = false
OptionParser.new do |o|
  o.on("-o FILE") { |v| out = v }
  o.on("--size WxH") { |v| size = v }
  o.on("--custom") { custom = true }
  o.on("--like FFMPEG") { |v| like = v }
end.parse!
abort "usage: cli.rb -o OUT.onnx|OUT.c|OUT.so [--size WxH] [--custom] [--like FFMPEG] COMMAND" unless out && !ARGV.empty?

begin
  v = UopGen::Vision
  model = v::FFmpeg.to_model(ARGV.size == 1 ? ARGV[0] : ARGV, size: size && v::FFmpeg.parse_size(size),
                                                        custom: custom, like: like ? v::FFmpeg.probe(like) : v::FFmpeg::STOCK)
  raise v::Error, "a model with custom nodes is not compiled: give -o OUT.onnx" if custom && File.extname(out) != ".onnx"
  case File.extname(out)
  when ".so" then v::Host.build(v::Host.render(model), out)
  when ".c" then File.write(out, v::Host.render(model))
  else File.binwrite(out, custom ? model : v::Onnx.serialize(model))
  end
rescue UopGen::Vision::Error => e
  abort "vision: #{e.message}"
end
