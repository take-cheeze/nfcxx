# frozen_string_literal: true
# split, hstack and vstack.
require_relative "options"

module UopGen
  module Vision
    Nodes.written("hstack") { |g, planes, _a| [g.beside(*planes)] }
    Nodes.written("vstack") { |g, planes, _a| [planes.drop(1).reduce(planes[0]) { |v, p| g.stack(v, p) }] }

    module FFmpeg
      module Multi
        module_function

        def split(f, o)
          n = FFmpeg.int_option(o, "outputs", 2, 1, 100)
          f.flush
          Array.new(n) { f.fork }
        end

        def hstack(fs, _o)
          FFmpeg.alike(fs, size: false)
          f = fs[0]
          raise Error, "inputs of different heights" if fs.any? { |g| g.h != f.h }
          raise Error, "an odd width before the last" if fs[0...-1].any? { |g| g.w % (1 << f.sub.map(&:first).max) != 0 }

          f.sub.size.times { |p| f.on([p], "hstack", others: fs.drop(1)) }
          f.w = fs.sum(&:w)
          f
        end

        def vstack(fs, _o)
          FFmpeg.alike(fs, size: false)
          f = fs[0]
          raise Error, "inputs of different widths" if fs.any? { |g| g.w != f.w }
          raise Error, "an odd height before the last" if fs[0...-1].any? { |g| g.h % (1 << f.sub.map(&:last).max) != 0 }

          f.sub.size.times { |p| f.on([p], "vstack", others: fs.drop(1)) }
          f.h = fs.sum(&:h)
          f
        end
      end

      filter("split", [*ALL, *ALPHA, "bgr0"], ["outputs"], &one { |f, o| Multi.split(f, o) })
      filter("hstack", [*ALL, *ALPHA], %w[inputs shortest]) { |fs, o| Multi.hstack(fs, o) }
      filter("vstack", [*ALL, *ALPHA], %w[inputs shortest]) { |fs, o| Multi.vstack(fs, o) }
    end
  end
end
