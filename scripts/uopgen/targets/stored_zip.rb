# frozen_string_literal: true
require "zlib"

# A zip of stored files whose sizes are known: the contents are written at their places by several processes.
class StoredZip
  Entry = Struct.new(:name, :size, :make, :header, :crc)

  def initialize = @entries = []

  # group: entries of one group are made in one process, in order
  def add(name, size, group = name, &make) = (@entries << [group, Entry.new(name, size, make)])

  def write(path, jobs)
    at = 0
    all = @entries.map(&:last)
    all.each do |e|
      e.header = at
      at += 30 + e.name.bytesize + e.size
    end
    raise "#{path}: #{at} bytes, over 4 GB" if at + all.sum { |e| 46 + e.name.bytesize } + 22 >= 1 << 32
    File.open(path, "wb") { |f| f.truncate(at) }
    groups = @entries.group_by(&:first).values.map { |g| g.map(&:last) }
    index = all.each_with_index.to_h { |e, i| [e.name, i] }
    raise "two entries of one name" if index.size != all.size
    parts = Array.new(jobs) { [] }
    groups.sort_by { |g| -g.sum(&:size) }.each { |g| parts.min_by { |p| p.sum { |x| x.sum(&:size) } } << g }
    pipes = parts.reject(&:empty?).map do |part|
      r, w = IO.pipe(binmode: true)
      pid = fork do
        r.close
        w.write(Marshal.dump(File.open(path, "r+b") { |f| part.flatten(1).map { |e| [index[e.name], put(f, e)] } }))
        w.close
        exit!(0)
      end
      w.close
      [pid, r]
    end
    done = pipes.map { |pid, r| [r.read, Process.wait2(pid)[1]] }
    raise "a worker failed" unless done.all? { |_, s| s.success? }
    done.each { |d, _| Marshal.load(d).each { |i, crc| all[i].crc = crc } }
    File.open(path, "r+b") do |f|
      f.seek(at)
      all.each { |e| f << ["PK\x01\x02", 20, *fields(e), 0, 0, 0, 0, e.header].pack("a4vv5V3v5VV") << e.name }
      size = f.pos - at
      f << ["PK\x05\x06", 0, 0, all.size, all.size, size, at, 0].pack("a4v4VVv")
    end
  end

  private

  def put(f, e)
    data = e.make.call
    raise "#{e.name}: #{data.bytesize} bytes, not #{e.size}" unless data.bytesize == e.size
    e.crc = Zlib.crc32(data)
    f.seek(e.header)
    f << ["PK\x03\x04", *fields(e)].pack("a4v5V3v2") << e.name << data
    e.crc
  end

  # needed version, flags, stored, time, date (1980-01-01), crc, sizes, the name's bytes, no extra field
  def fields(e) = [20, 0, 0, 0, 33, e.crc, e.size, e.size, e.name.bytesize, 0]
end
