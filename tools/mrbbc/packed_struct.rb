# Struct.packed for CRuby: what tools/mrbbc lowers natively (PACKED_STRUCT; docs/notes/mrbbc-packed-struct.md), so that a
# program using it runs under CRuby too (ruby -r ./tools/mrbbc/packed_struct.rb program.rb). The members are kept as
# ordinary values here; only what a program can observe is the same: the checks, the conversions, the errors and the bytes.
# A packed array keeps one instance a record here and gives that same one each time, where mrbbc gives a new view: so equal?,
# and freeze or an instance variable of one view, are not the same.
# Klass.shared keeps the bytes in an IO::Buffer that forked processes share: a record copies its members from there before a
# read and back after a write (a frozen one keeps what it had when it was made). The atomic operations hold a lock, one for
# the program, against each other only, and a process killed inside one keeps it.
class Struct
  # The bytes of Klass.shared's records, and the lock: a pipe with one byte in it, which the holder has taken out
  class PackedShared
    def self.lock
      @take.readpartial(1)
      begin
        yield
      ensure
        @give.syswrite("x")
      end
    end

    def initialize(size)
      warned, $VERBOSE = $VERBOSE, nil # (IO::Buffer warns that it is experimental)
      raise NotImplementedError, "shared memory is not on this host" unless defined?(IO::Buffer::SHARED) && Process.respond_to?(:fork)
      @buffer = IO::Buffer.new([size, 1].max, IO::Buffer::MAPPED | IO::Buffer::SHARED)
      self.class.instance_eval { @take, @give = IO.pipe.each(&:binmode).tap { |_, w| w.syswrite("x") } unless @take }
    ensure
      $VERBOSE = warned
    end

    def read(at, n) = @buffer.get_string(at, n)
    def write(at, bytes) = @buffer.set_string(bytes, at)

    # What a record of Klass.shared does before it reads itself (extend, on the instance)
    module Record
      def packed_share(shared, at)
        @packed_shared = shared
        @packed_at = at
        self
      end

      def packed_sync
        return if frozen?
        self.class.packed_layout.each do |m, (at, size, code)|
          Struct.instance_method(:[]=).bind_call(self, m, @packed_shared.read(@packed_at + at, size).unpack1(code))
        end
      end
      private :packed_sync

      %i[[] == eql? hash to_a deconstruct to_h deconstruct_keys values each each_pair inspect to_s values_at dig select filter
         to_bytes].each do |name|
        define_method(name) do |*args, &blk|
          packed_sync
          super(*args, &blk)
        end
      end

      def packed_store(m, v)
        super
        at, _, code = self.class.packed_layout[m]
        @packed_shared.write(@packed_at + at, [v].pack(code))
      end
      private :packed_store

      def packed_load(m)
        packed_sync
        super
      end

      def packed_atomic = PackedShared.lock { yield }
      private :packed_load, :packed_atomic

      # (an instance of its own, as a view's copy is)
      def dup = self.class.from_bytes(to_bytes)
      def clone(freeze: nil) = freeze || (freeze.nil? && frozen?) ? dup.freeze : dup
      def instance_variables = super - [:@packed_shared, :@packed_at]
    end
  end

  # Klass.array and Klass.array_from
  class PackedArray
    def initialize(cls, rows) = (@cls = cls; @rows = rows)
    def initialize_copy(other) = @rows = other.to_a.map(&:dup)
    def size = @rows.size
    def length = @rows.size
    def to_a = frozen? ? @rows.map { |r| r.dup.freeze } : @rows.dup
    def to_bytes = @rows.map(&:to_bytes).join.b
    def instance_variables = super - [:@cls, :@rows]

    def [](i)
      raise TypeError, "index of a packed array that is not an Integer" unless i.is_a?(Integer)
      row = @rows[i]
      row && frozen? ? row.dup.freeze : row
    end

    def []=(i, v)
      raise FrozenError.new("can't modify frozen #{self.class}: #{inspect}", receiver: self) if frozen?
      raise TypeError, "index of a packed array that is not an Integer" unless i.is_a?(Integer)
      raise IndexError, "index #{i} outside of a packed array of #{size}" unless i.between?(-size, size - 1)
      raise TypeError, "#{v.nil? ? "nil" : v.class} is not a #{@cls}" unless v.is_a?(@cls)
      @cls.packed_types.each_key { |m| @rows[i].__send__(:packed_store, m, Struct.instance_method(:[]).bind_call(v, m)) }
    end

    def each(&blk)
      raise NotImplementedError, "blockless Array iteration is not lowered yet" unless blk
      size.times { |i| blk.call(self[i]) }
      self
    end

    def each_with_index(&blk)
      raise NotImplementedError, "blockless Array iteration is not lowered yet" unless blk
      size.times { |i| blk.call(self[i], i) }
      self
    end
  end

  PACKED_TYPES = {
    u8: [1, "C", 0, 2**8 - 1], i8: [1, "c", -2**7, 2**7 - 1], u16: [2, "S", 0, 2**16 - 1], i16: [2, "s", -2**15, 2**15 - 1],
    u32: [4, "L", 0, 2**32 - 1], i32: [4, "l", -2**31, 2**31 - 1], u64: [8, "Q", 0, 2**64 - 1], i64: [8, "q", -2**63, 2**63 - 1],
    f32: [4, "f"], f64: [8, "d"]
  }.freeze

  def self.packed(**types)
    raise ArgumentError, "wrong number of arguments (given 0, expected 1+)" if types.empty?
    types.each_value { |t| raise ArgumentError, "unknown type of a packed Struct member" unless PACKED_TYPES.key?(t) }
    offsets = []
    last = 0
    types.each_value do |t|
      size = PACKED_TYPES[t][0]
      offsets << (last + size - 1) / size * size
      last = offsets.last + size
    end
    align = types.each_value.map { |t| PACKED_TYPES[t][0] }.max
    bytes = (last + align - 1) / align * align
    cls = Struct.new(*types.keys)
    cls.class_eval do
      define_singleton_method(:bytesize) { bytes }
      define_singleton_method(:packed_types) { types }
      define_singleton_method(:packed_bytes_arg) do |string, offset, what, need|
        raise TypeError, "#{what} of a value that is not a String" unless string.is_a?(String)
        raise TypeError, "#{what} at an offset that is not an Integer" unless offset.is_a?(Integer)
        if offset < 0 || offset > string.bytesize || string.bytesize - offset < need
          raise ArgumentError, "#{what} of #{string.bytesize} bytes at offset #{offset}: #{name} is #{bytes} bytes"
        end
      end
      private_class_method :packed_bytes_arg
      define_singleton_method(:view) do |string, offset = 0|
        packed_bytes_arg(string, offset, "view", bytes)
        raise ArgumentError, "view of a String that is not frozen" unless string.frozen?
        from_bytes(string, offset).freeze
      end
      define_singleton_method(:array) do |n|
        raise TypeError, "array of a count that is not an Integer" unless n.is_a?(Integer)
        raise ArgumentError, "negative array size" if n < 0
        PackedArray.new(self, Array.new(n) { from_bytes("\0" * bytes) })
      end
      define_singleton_method(:packed_layout) do
        types.keys.each_with_index.to_h { |m, i| [m, [offsets[i], *PACKED_TYPES[types[m]].first(2)]] }
      end
      readers = Module.new do
        types.each_key do |m|
          define_method(m) do
            packed_sync
            super()
          end
        end
      end
      define_singleton_method(:shared) do |n|
        raise TypeError, "shared of a count that is not an Integer" unless n.is_a?(Integer)
        raise ArgumentError, "negative array size" if n < 0
        memory = PackedShared.new(n * bytes)
        PackedArray.new(self, Array.new(n) { |i|
          from_bytes("\0" * bytes).extend(readers, PackedShared::Record).packed_share(memory, i * bytes)
        })
      end
      define_singleton_method(:array_from) do |string, offset = 0, count = (rest = true; 0)|
        packed_bytes_arg(string, offset, "array_from", 0)
        max = (string.bytesize - offset) / bytes
        count = max if rest
        raise TypeError, "array_from of a count that is not an Integer" unless count.is_a?(Integer)
        raise ArgumentError, "negative array size" if count < 0
        if count > max
          raise ArgumentError, "array_from of #{string.bytesize} bytes at offset #{offset}: #{count} of #{name} do not fit"
        end
        PackedArray.new(self, Array.new(count) { |i| from_bytes(string, offset + i * bytes) })
      end
      define_singleton_method(:from_bytes) do |string, offset = 0|
        packed_bytes_arg(string, offset, "from_bytes", bytes)
        obj = allocate
        types.each_with_index do |(m, t), i|
          obj.__send__(:packed_store, m, string.byteslice(offset + offsets[i], PACKED_TYPES[t][0]).unpack1(PACKED_TYPES[t][1]))
        end
        obj
      end
      define_method(:initialize) do |*args, **kw|
        raise ArgumentError, "struct size differs" if args.size > types.size
        types.each_key { |m| packed_store(m, PACKED_TYPES[types[m]].size == 2 ? 0.0 : 0) }
        if args.empty? && !kw.empty?
          unknown = kw.keys - types.keys
          raise ArgumentError, "unknown keywords: #{unknown.join(", ")}" unless unknown.empty?
          kw.each { |m, v| self[m] = v }
        else
          args << kw unless kw.empty?
          raise ArgumentError, "struct size differs" if args.size > types.size
          types.keys.zip(args).first(args.size).each { |m, v| self[m] = v }
        end
      end
      define_method(:packed_store) { |m, v| Struct.instance_method(:[]=).bind_call(self, m, v) }
      private :packed_store
      define_method(:packed_check) do |m, v|
        packed_store(m, v) if frozen? # (FrozenError, before the value is looked at)
        type = types.fetch(m)
        _, code, lo, hi = PACKED_TYPES[type]
        if lo.nil?
          raise TypeError, "#{v.nil? ? "nil" : v.class} is not a Float for the packed member #{m} (#{type})" unless v.is_a?(Float) || v.is_a?(Integer)
          [v.to_f].pack(code).unpack1(code)
        else
          raise TypeError, "#{v.nil? ? "nil" : v.class} is not an Integer for the packed member #{m} (#{type})" unless v.is_a?(Integer)
          unless v.between?(lo, hi)
            raise RangeError, "#{v.between?(-2**63, 2**63 - 1) ? v : "bignum"} is out of range for the packed member #{m} (#{type})"
          end
          v
        end
      end
      private :packed_check
      types.each_key do |m|
        define_method("#{m}=") { |v| packed_store(m, packed_check(m, v)) }
      end
      define_method(:[]=) do |key, v|
        m = key.is_a?(Integer) ? members.fetch(key) { super(key, v) } : key.to_sym
        types.key?(m) ? packed_store(m, packed_check(m, v)) : super(key, v)
      end
      define_method(:packed_load) { |m| Struct.instance_method(:[]).bind_call(self, m) }
      define_method(:packed_atomic) { |&blk| blk.call }
      define_method(:packed_atomic_member) do |key|
        self[key] # (NameError or IndexError for no member)
        m = key.is_a?(Integer) ? members[key] : key.to_sym
        raise TypeError, "no atomic operation for the packed member #{m} (#{types[m]})" if PACKED_TYPES[types[m]].size == 2
        m
      end
      private :packed_load, :packed_atomic, :packed_atomic_member
      define_method(:atomic_get) { |key| packed_load(packed_atomic_member(key)) }
      define_method(:atomic_set) do |key, v|
        m = packed_atomic_member(key)
        packed_atomic { packed_store(m, packed_check(m, v)) }
        v
      end
      define_method(:fetch_add) do |key, n|
        m = packed_atomic_member(key)
        packed_store(m, n) if frozen?
        packed_check(m, n) unless n.is_a?(Integer)
        raise RangeError, "bignum is out of range for the packed member #{m} (#{types[m]})" unless n.between?(-2**63, 2**63 - 1)
        packed_atomic do
          old = packed_load(m)
          packed_store(m, packed_check(m, old + n))
          old
        end
      end
      define_method(:compare_and_set) do |key, old, v|
        m = packed_atomic_member(key)
        packed_store(m, v) if frozen?
        packed_check(m, old)
        packed_check(m, v)
        packed_atomic { packed_load(m) == old && (packed_store(m, v); true) }
      end
      define_method(:to_bytes) do
        out = "\0".b * bytes
        types.each_with_index { |(m, t), i| out[offsets[i], PACKED_TYPES[t][0]] = [self[m]].pack(PACKED_TYPES[t][1]) }
        out
      end
    end
    cls
  end
end
