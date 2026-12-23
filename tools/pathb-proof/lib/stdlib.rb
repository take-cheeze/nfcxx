# Built-in contracts for C++ standard library functions (matched by Itanium mangled name).
require_relative "spec"

module PathbProof
  module Stdlib
    StdEntry = Struct.new(:pattern, :name, :clauses, :qualifier, :note, :result_label)

    def self.entry(pattern, name, clauses, note = "", result_label = "", qualifier = "")
      StdEntry.new(Regexp.new(pattern), name, clauses, qualifier, note, result_label)
    end

    LOCKABLE = "(?:mutex|timed_mutex|recursive_mutex|recursive_timed_mutex|shared_mutex|shared_timed_mutex)"

    ENTRIES = [
      entry("^_ZNSt(?:3__1)?\\d*#{LOCKABLE}4lockEv$", "std::mutex::lock", [["acquires", "this"]], "acquires the mutex"),
      entry("^_ZNSt(?:3__1)?\\d*#{LOCKABLE}6unlockEv$", "std::mutex::unlock", [["releases", "this"]], "requires the caller to hold the mutex"),
      entry("^_ZNSt(?:3__1)?\\d*(?:lock_guard|scoped_lock)I.*C[12]", "std::lock_guard", [["acquires", "arg1"], ["owns", "arg1"]], "acquires mutex on construction, releases on destruction"),
      entry("^_ZNSt(?:3__1)?\\d*(?:lock_guard|scoped_lock)I.*D[012]", "std::lock_guard::~lock_guard", [["releases", "owned"]]),
      entry("^_ZNSt(?:3__1)?\\d*unique_lockI.*C[12]", "std::unique_lock", [["acquires", "arg1"], ["owns", "arg1"]], "acquires mutex on construction, releases on destruction"),
      entry("^_ZNSt(?:3__1)?\\d*unique_lockI.*D[012]", "std::unique_lock::~unique_lock", [["releases", "owned"]]),
      entry("^_Znw[mj]$", "operator new", [["allocates", "result"]], "allocated storage must be released with operator delete", "storage allocated by new", "[single]"),
      entry("^_Zna[mj]$", "operator new[]", [["allocates", "result"]], "allocated storage must be released with operator delete[]", "storage allocated by new[]", "[array]"),
      entry("^_ZdlPv(?:[mj]|St11align_val_t.*)?$", "operator delete", [["frees", "arg0"]], "", "", "[single]"),
      entry("^_ZdaPv(?:[mj]|St11align_val_t.*)?$", "operator delete[]", [["frees", "arg0"]], "", "", "[array]"),
      entry("^_ZNSt(?:3__1)?\\d*unique_ptrI.*C[12]", "std::unique_ptr", [["owns", "arg1"]], "takes ownership of pointer, frees on destruction"),
      entry("^_ZNSt(?:3__1)?\\d*unique_ptrI.*D[012]", "std::unique_ptr::~unique_ptr", [["frees", "owned"]]),
      entry("^_ZN[KR]*St(?:3__1)?\\d*(?:optional|expected|__optional_storage_base)I.*E(?:cvb|9has_value)", "std::optional::has_value", [["returns", "engaged"]], "returns whether a value is held"),
      entry("^_ZN[KR]*St(?:3__1)?\\d*(?:optional|expected)I.*Ede", "std::optional::operator*", [["requires", "engaged this"]], "dereferencing an empty optional is undefined behaviour"),
      entry("^_ZN[KR]*St(?:3__1)?\\d*(?:optional|expected)I.*Ept", "std::optional::operator->", [["requires", "engaged this"]], "dereferencing an empty optional is undefined behaviour"),
      entry("^_ZNSt(?:3__1)?\\d*(?:optional|expected)I.*EC[12]Ev$", "std::optional::optional()", [["clears", "engaged"]], "constructs empty optional"),
      entry("^_ZNSt(?:3__1)?\\d*optionalI.*E5reset", "std::optional::reset", [["clears", "engaged"]]),
      entry("^_ZNSt(?:3__1)?\\d*optionalI.*E7emplace", "std::optional::emplace", [["sets", "engaged"]]),
      entry("^_ZN[KR]*St(?:3__1)?\\d*(?:optional|expected|__optional_storage_base)I.*E5value", "std::optional::value", [["throws", "¬ engaged this"]], "throws std::bad_optional_access when empty"),
      entry("^_ZNK?St(?:3__1)?\\d*(?:vector|array|span|basic_string|basic_string_view)I.*E4size", "std::vector::size", [["counts", "size"]], "returns element count"),
      entry("^_ZNK?St(?:3__1)?\\d*(?:vector|array|span|basic_string|basic_string_view)I.*Eix", "std::vector::operator[]", [["requires", "arg1 < size this"], ["derives", "this"]], "out-of-bounds subscript is UB; returned reference is invalidated on mutation"),
      entry("^_ZNK?St(?:3__1)?\\d*(?:vector|basic_string)I.*E(?:5front|4back|4data|5begin|3end)", "std::vector::front / back / data / begin / end", [["derives", "this"]], "returned reference/iterator is invalidated on mutation"),
      entry("^_ZNSt(?:3__1)?\\d*(?:vector|basic_string)I.*E(?:9push_back|12emplace_back|6insert|5erase|5clear|6resize|7reserve|6assign)", "std::vector::push_back / insert / erase / ...", [["invalidates", "this"]], "may reallocate and invalidate references/iterators"),
      entry("^_ZNK?St(?:3__1)?\\d*(?:vector|array|basic_string)I.*E2at", "std::vector::at", [["throws", "size this ≤ arg1"], ["derives", "this"]], "throws std::out_of_range when out of bounds")
    ].freeze

    @lookup_cache = {}
    def self.lookup(mangled)
      return @lookup_cache[mangled] if @lookup_cache.key?(mangled)

      ENTRIES.each do |ent|
        next unless ent.pattern.match?(mangled)

        clauses = ent.clauses.map do |kind, body|
          expr = Spec::Parser.new(Spec.tokenize(body)).parse_expr
          Spec::Clause.new(kind, expr, nil, body, 0, nil, "stdlib", ent.qualifier)
        end
        fs = Spec::FunctionSpec.new(ent.name, [], nil, clauses)
        res = [fs, ent]
        @lookup_cache[mangled] = res
        return res
      end
      @lookup_cache[mangled] = nil
    end
  end
end
