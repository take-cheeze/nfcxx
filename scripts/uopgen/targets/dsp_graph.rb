# frozen_string_literal: true
# The Hexagon graph program emitter of the tinygrad fork's DSP path in Ruby (docs/notes/uop-dsp-graph.md): a captured list of
# kernel calls becomes one standalone cDSP program -- k<n>.c per distinct kernel, graph.h (the call table, region plan, thread
# pool and HMX lock calls) and blob.bin (the weights) -- plus the FastRPC skel, the runner artifact (tghx) and the qemu harness.
#
# Ports, from onnxsim/tinygrad (branch q8b-qwen3-hmx-q4-threads, be988c8ef):
#   - tinygrad/runtime/support/dsp_graph_v65.py: emit (the region plan: weights blob, liveness-shared arena, VTCM placement, HMX /
#     HVX overlap, recurrent state, vgather tables), hmx_overlap_pairs, vgather_kernel, pack, compile_kernels / build, QEMU_MAIN
#   - examples/dsp_graph_onnx.py: the call reordering before emit (sink_calls, hoist_out_of_hmx_chains, pull_raw_tile_readers,
#     keep_attention_vtcm)
#   - tinygrad/runtime/support/dsp_graph_files: skel.c, client.c, tg_graph.idl (v65/) and hmx_runtime.h, verbatim
#   - tinygrad/runtime/ops_dsp.py mockdsp_boilerplate (the qemu program's syscalls)
# A capture is plain data: what tinygrad's dsp_graph.capture records, as tools/hexagon-llm/common/dump_dsp_capture.py writes it.
require "fileutils"
require "json"
require "set"
require_relative "../stream_plan"

module UopGen
  module DSPGraph
    class Error < StandardError; end

    ALIGN = 128
    VTAB_BYTES = 65_536 * 2
    KERNEL_FRAME_LIMIT = 160 * 1024
    BOILER_SPLIT = "/* DSP boilerplate */"

    # a region: one base buffer (nbytes, and its bytes when it is a weight: a String, or a lambda returning one that emit calls once
    # as it writes the blob); a call: one kernel launch over views of regions
    Region = Struct.new(:nbytes, :data) do
      def bytes = data.respond_to?(:call) ? data.call : data
    end
    Call = Struct.new(:name, :src, :args, :outs, :nthreads) do # args: [[region, byte offset, nbytes], ...]
      def writes = outs.map { |o| span(args[o]) }
      def touches = args.map { |a| span(a) }
      def span(a) = [a[0], a[1], a[1] + a[2]]
      def hmx? = src.include?("__hmx_")
    end
    Capture = Struct.new(:regions, :calls, :inputs, :output, :state, :env, :order, :arch)

    # capture.json + regions.bin (dump_dsp_capture.py) -> Capture; calls in capture order (`order`: the emit order the fork used)
    def self.load_capture(json_text, region_bytes)
      d = JSON.parse(json_text)
      regions = d["regions"].map do |r|
        Region.new(r["nbytes"], r["data"] && region_bytes.byteslice(r["data"], r["nbytes"]))
      end
      calls = d["calls"].map { |c| Call.new(c["name"], c["src"], c["args"], c["outs"], c["nthreads"]) }
      Capture.new(regions, calls, d["inputs"], d["output"], d["state"] || [], d["env"] || {}, d["order"], d["arch"])
    end

    def self.rnd(n) = (n + ALIGN - 1) / ALIGN * ALIGN + ALIGN # + ALIGN: a final HVX load may run past the end
    def self.env_on(env, key, default) = env.fetch(key, default) != "0"

    def self.hit(xs, ys)
      xs.any? { |a, lo, hi| ys.any? { |c, lo2, hi2| a == c && lo < hi2 && lo2 < hi } }
    end

    # Python's sorted(xs, key=...): stable, so ties keep the input order
    def self.stable_sort(xs, &key) = xs.each_with_index.sort_by { |x, i| [*key.call(x), i] }.map(&:first)

    # ***** kernel source scans *****

    ELEM = { "float" => 4, "int" => 4, "unsigned_int" => 4, "__fp16" => 2, "half" => 2, "short" => 2, "unsigned_short" => 2,
             "char" => 1, "unsigned_char" => 1, "signed_char" => 1, "_Bool" => 1 }.freeze
    VEC_ACCESS = /\*\(\((#{ELEM.keys.sort_by { |k| -k.size }.join("|")})(\d+)(?:_u)?\*\)\(+(?=\n?\z)/

    def self.body(src) = src.split(BOILER_SPLIT, 2)[0] || ""

    # the parameter indices a kernel's source lists in a /* tag: 1,2 */ comment
    def self.listed(src, tag)
      src.scan(%r{/\* #{Regexp.escape(tag)}: ([\d,]+) \*/}).flat_map { |(d)| d.split(",").map(&:to_i) }.to_set
    end

    # /* vtcm-resident: j=p,... */ -> {j => p}
    def self.resident(src)
      src.scan(%r{/\* vtcm-resident: ([\d=,-]+) \*/}).flat_map { |(d)| d.split(",").map { |x| x.split("=").map(&:to_i) } }.to_h
    end

    # every access the kernel makes to its j-th buffer is a whole HVX vector (>= 128 bytes) or an HMX helper's
    def self.vtcm_access_ok?(src, j)
      b = body(src)
      m = b.match(/\bdata#{j}_\d+\b/)
      return false if m.nil?
      return true if (listed(b, "vtcm-params") | listed(b, "vtcm-access")).include?(j)
      name, hmx, seen = m[0], b.include?("__hmx_"), false
      b.to_enum(:scan, /\b#{Regexp.escape(name)}\b/).each do
        st = Regexp.last_match.begin(0)
        pre = b[[0, st - 48].max...st]
        next if pre.end_with?("align_value(128))) ", "(char*)(", "__tg_l2box((const char*)(")
        seen = true
        if (v = VEC_ACCESS.match(pre))
          return false if ELEM.fetch(v[1], 0) * v[2].to_i < 128
        elsif pre.end_with?("*(") || !hmx
          return false
        end
      end
      seen
    end

    # the position of a threaded kernel's core id (its `const int` parameter) among its parameters (default: after the buffers)
    def self.core_param(src, nbufs)
      m = body(src).match(/noinline\)\) void\s+\w+\(([^{]*)\)\s*\{/)
      return nbufs if m.nil?
      m[1].split(",").map(&:strip).index { |p| p.start_with?("const int") } || nbufs
    end

    VG_HEADER = /void (\w+)\(unsigned short\* restrict [^,]*?data0_(\d+), unsigned short\* restrict [^,]*?data1_(\d+), unsigned short\* restrict [^,]*?data2_65536(, const int data3_)?\)/
    VG_LOOP = /for \(int Lidx1 = 0; Lidx1 < (\d+); Lidx1\+\+\) \{\n\s+int alu0 = (?:\(\(data3_(?:\*(\d+)|<<(\d+))\)\+\(Lidx1<<7\)\)|\(Lidx1<<7\));/

    # DSP_V65_VGATHER: a u16 table-lookup kernel over a 65536-entry table as HVX vgathers from the table resident in VTCM (the
    # original scalar loop kept as kn_scalar, the path without VTCM). nil when the kernel is not that shape
    def self.vgather_kernel(kn, body, nthreads)
      m, l = VG_HEADER.match(body), VG_LOOP.match(body)
      return nil if !m || !l || !m[4].nil? != !nthreads.to_i.zero? || m[2] != m[3]
      n, loops = m[2].to_i, l[1].to_i
      stride = if l[2] then l[2].to_i elsif l[3] then 1 << l[3].to_i else n end
      nt = [nthreads.to_i, 1].max
      return nil if n % nt != 0 || stride != n / nt || loops * 128 != stride || stride % 256 != 0
      return nil if body.scan("(data2_65536+(((unsigned short*)(data1_").size != 128 || !body.include?("*((unsigned_short128*)((data0_")
      scalar = body.sub(/\bvoid #{Regexp.escape(kn)}\(/, "static void #{kn}_scalar(")
      core_p, core_a, core_s = nthreads.to_i.zero? ? ["", "", "0"] : [", const int core", ", core", "core"]
      <<~C
        #include <hexagon_types.h>
        #include <hvx_hexagon_protos.h>
        #{scalar}
        /* #{stride} elements per core in #{stride / 64} vectors of 64: four gathers in flight, each into its own 128-byte VTCM slot (the skel
         * keeps 512 bytes per core after the tables) */
        void #{kn}(unsigned char* out, unsigned char* idx, unsigned char* tab#{core_p}, unsigned char* vtab, unsigned char* vslot) {
          if (!vtab) { #{kn}_scalar((unsigned short*)out, (unsigned short*)idx, (unsigned short*)tab#{core_a}); return; }
          const HVX_Vector* ip = (const HVX_Vector*)(idx + #{core_s} * #{stride * 2});
          HVX_Vector* op = (HVX_Vector*)(out + #{core_s} * #{stride * 2});
          HVX_Vector* t = (HVX_Vector*)(vslot + #{core_s} * 512);
          unsigned rt = (unsigned)(unsigned long)vtab;
          for (int i = 0; i < #{stride / 64}; i += 4) {
            for (int j = 0; j < 4; j++) {
              HVX_VectorPair w = Q6_Wuw_vzxt_Vuh(ip[i + j]);
              HVX_Vector lo = Q6_V_lo_W(w), hi = Q6_V_hi_W(w);
              Q6_vgather_ARMWw(t + j, rt, #{VTAB_BYTES - 1}, Q6_W_vcombine_VV(Q6_Vw_vadd_VwVw(hi, hi), Q6_Vw_vadd_VwVw(lo, lo)));
            }
            for (int j = 0; j < 4; j++) op[i + j] = t[j];
          }
        }
      C
    end

    # ***** call reordering (examples/dsp_graph_onnx.py, before emit) *****

    # each call moved to just before the first later call that depends on it, last calls first: shorter live ranges
    def self.sink_calls(calls)
      out = calls.dup
      (out.size - 2).downto(0) do |i|
        c = out[i]
        w, t = c.writes, c.touches
        j = ((i + 1)...out.size).find { |jj| hit(out[jj].touches, w) || hit(out[jj].writes, t) } || out.size
        out.insert(j - 1, out.delete_at(i)) if j > i + 1
      end
      out
    end

    # the calls between an HMX producer and its HMX consumer that don't depend on the chain move before the producer
    def self.hoist_out_of_hmx_chains(calls)
      out, i = calls.dup, 0
      while i < out.size
        c = out[i]
        if c.hmx?
          chain, j = c.writes, nil
          general = !(listed(c.src, "hmx-tile") & c.outs.to_set).empty?
          ((i + 1)...[i + 32, out.size].min).each do |k|
            next unless hit(out[k].touches, chain)
            unless general
              j = out[k].hmx? ? k : nil
              next
            end
            chain += out[k].writes
            j = k if out[k].hmx?
          end
          unless j.nil?
            wrote, keep, move = c.writes, [], []
            out[(i + 1)...j].each do |d|
              if hit(d.touches, wrote) || hit(d.writes, keep.flat_map(&:touches) + c.touches)
                keep << d
                wrote += d.writes
              else
                move << d
              end
            end
            unless move.empty?
              out[i...j] = move + [c] + keep
              i += move.size
            end
          end
        end
        i += 1
      end
      out
    end

    # each call reading a raw-tile buffer (/* hmx-tile: j */) moved up to just after the last call it depends on
    def self.pull_raw_tile_readers(calls)
      out = calls.dup
      out.size.times do |j|
        c = out[j]
        next if (listed(c.src, "hmx-tile") - c.outs.to_set).empty?
        i = (0...j).select { |ii| hit(c.touches, out[ii].writes) || hit(c.writes, out[ii].touches) }.max || -1
        out[(i + 1)..j] = [c] + out[(i + 1)...j] if i + 1 < j
      end
      out
    end

    # the split hand attention's S -> softmax -> P @ V calls kept together (their S tiles live only in VTCM)
    def self.keep_attention_vtcm(calls)
      wr = ->(c) { c.outs.map { |o| c.args[o][0] }.to_set }
      rd = ->(c) { c.args.each_with_index.reject { |_, k| c.outs.include?(k) }.map { |a, _| a[0] }.to_set }
      out, i = calls.dup, 0
      while i < out.size
        if out[i].name.start_with?("hmx_attn_s_")
          j = ((i + 1)...out.size).find { |jj| out[jj].name.start_with?("hmx_attn_pv_") }
          raise Error, "call #{i}: an attention S call without its P @ V" if j.nil?
          wrote, used, keep, move = wr.(out[i]), rd.(out[i]), [], []
          out[(i + 1)...j].each do |c|
            if c.name.start_with?("attn_sm_") || !(rd.(c) & wrote).empty?
              keep << c
              wrote |= wr.(c)
              used |= rd.(c)
            else
              move << c
            end
          end
          used |= rd.(out[j])
          raise Error, "call #{i}: a call between an attention S and P @ V writes their input" if move.any? { |c| !(wr.(c) & used).empty? }
          out[i...j] = move + [out[i]] + keep
          i += move.size
        end
        i += 1
      end
      out
    end

    # dsp_graph_onnx.py's order: sink (DSP_GRAPH_SINK), hoist (DSP_GRAPH_HMX_HOIST), pull (DSP_GRAPH_RAW_PULL), attention
    def self.schedule(calls, env = ENV)
      calls = sink_calls(calls) if env_on(env, "DSP_GRAPH_SINK", "1")
      calls = hoist_out_of_hmx_chains(calls) if env_on(env, "DSP_GRAPH_HMX_HOIST", "1")
      calls = pull_raw_tile_readers(calls) if env_on(env, "DSP_GRAPH_RAW_PULL", "1")
      keep_attention_vtcm(calls)
    end

    # ***** the region plan and graph.h *****

    # DSP_GRAPH_HMX_OVERLAP: HMX call h and a threaded HVX call t run together (the pool takes t's slices while the graph thread
    # runs h). -> {where => [t, h]}
    def self.hmx_overlap_pairs(calls, rid, sizes, window: 16, budget: 0)
      acc = calls.map { |c| c.args.each_with_index.map { |a, j| [rid[a[0]], a[1], a[1] + a[2], c.outs.include?(j)] } }
      first = {}
      acc.each_with_index { |a, n| a.each { |r, *| first[r] = n unless first.key?(r) } }
      written = acc.flat_map { |a| a.select { |*, w| w }.map(&:first) }.to_set
      dep = lambda do |x, y|
        acc[x].any? { |r1, lo1, hi1, w1| acc[y].any? { |r2, lo2, hi2, w2| r1 == r2 && lo1 < hi2 && lo2 < hi1 && (w1 || w2) } }
      end
      hidden = ->(n) { calls[n].name.start_with?("hmx_attn_s_", "attn_sm_", "hmx_attn_pv_") }
      is_t = ->(n) { calls[n].nthreads.to_i != 0 && !calls[n].hmx? && !hidden.(n) }
      cost = lambda do |e, m|
        acc[m].map(&:first).uniq.select { |r| e < first[r] && written.include?(r) }.sum { |r| sizes[r] * (first[r] - e) }
      end
      pairs, done = {}, -1
      calls.size.times do |h|
        next if h <= done || !calls[h].hmx? || hidden.(h)
        best = nil
        ([done + 1, h - window].max...[calls.size, h + window + 1].min).each do |t|
          next if t == h || !is_t.(t)
          e, m = [t, h].min, [t, h].max
          next if (e..m).any? { |x| hidden.(x) } || (e...m).any? { |x| dep.(m, x) }
          c = cost.(e, m)
          best = [[c, (t - h).abs], e, m, t] if c <= budget && (best.nil? || ([c, (t - h).abs] <=> best[0]).negative?)
        end
        next if best.nil?
        _, e, m, t = best
        pairs[e] = [t, h]
        done = m
      end
      pairs
    end

    # cap.calls in emit order -> writes outdir/k<n>.c, graph.h, blob.bin; returns emit()'s info. env: the DSP_GRAPH_* / HMX_VTCM_KB
    # / DSP_V65_* settings the fork reads from its environment
    def self.emit(outdir, cap, env = ENV)
      FileUtils.mkdir_p(outdir)
      Dir.glob(File.join(outdir, "k*.c")).each { |p| File.delete(p) }
      calls, regs = cap.calls, cap.regions
      regions = calls.flat_map { |c| c.args.map(&:first) }.uniq # region ids in first-use order
      rid = regions.each_with_index.to_h
      nb = ->(r) { regs[r].nbytes }
      written = calls.flat_map { |c| c.outs.map { |o| c.args[o][0] } }.to_set
      in_ids, out_id = cap.inputs, cap.output[0]
      missing = [*in_ids, out_id].reject { |r| rid.key?(r) }
      raise Error, "#{missing.size} graph input/output buffers are not used by any captured kernel" unless missing.empty?
      # the weights blob's layout; its bytes are written region by region at the end (a region's data may be a lambda that makes
      # them then, see Region)
      blob_bytes, blob_off = 0, {}
      regions.each do |r|
        next if written.include?(r) || in_ids.include?(r)
        raise Error, "region #{r} (a weight) has no data" if regs[r].data.nil?
        blob_off[r] = blob_bytes
        blob_bytes += nb.(r) + (-nb.(r) % ALIGN)
      end

      vg = {}
      vtabs = {}
      if env_on(env, "DSP_V65_VGATHER", "0")
        calls.each do |c|
          next if vg.key?(c.src)
          b = body(c.src)
          m = b.match(/noinline\)\) void\s+(\w+)\(/)
          alt = m && vgather_kernel("kK", b.sub(/\bvoid\s+#{Regexp.escape(m[1])}\(/, "void kK("), c.nthreads)
          same = calls.select { |x| x.src == c.src }
          const_table = same.all? { |x| x.args.size == 3 && blob_off.key?(x.args[2][0]) && x.nthreads == c.nthreads }
          vg[c.src] = alt && const_table ? alt : nil
        end
      end
      hmx = calls.any?(&:hmx?)
      calls.each { |c| raise Error, "#{c.name}: an HMX kernel can't run on the DSP_THREADS pool" if c.nthreads.to_i != 0 && c.hmx? }
      pairs = if hmx && env_on(env, "DSP_GRAPH_HMX_OVERLAP", "0")
                hmx_overlap_pairs(calls, rid, regions.map { |r| rnd(nb.(r)) },
                                  budget: Integer(env.fetch("DSP_GRAPH_HMX_OVERLAP_BUDGET", (1 << 20).to_s)))
              else
                {}
              end
      ran_at = pairs.to_h { |e, (t, h)| [h == e ? t : h, e] }

      # DSP_GRAPH_REUSE: the scratch regions share one arena, placed by liveness (first fit)
      reg_off, arena = {}, 0
      if env_on(env, "DSP_GRAPH_REUSE", "0")
        live = {}
        calls.each_with_index do |c, n|
          c.args.each do |a|
            r = rid[a[0]]
            lv = (live[r] ||= [ran_at.fetch(n, n), n])
            lv[0] = [lv[0], ran_at.fetch(n, n)].min
            lv[1] = [lv[1], n].max
          end
        end
        pinned = [*in_ids.map { |i| rid[i] }, rid[out_id]].to_set
        placed = []
        stable_sort(live.keys.reject { |r| blob_off.key?(regions[r]) || pinned.include?(r) }) { |r| [live[r][0]] }.each do |r|
          size, (f, l) = rnd(nb.(regions[r])), live[r]
          off = Arena.first_fit(placed.reject { |_, _, f2, l2| l2 < f || l < f2 }.map { |o, sz, *| [o, o + sz] }, size)
          placed << [off, size, f, l]
          reg_off[r] = off
          arena = [arena, off + size].max
        end
      end

      # DSP_GRAPH_VTCM_KB (HMX programs): intermediates placed in VTCM past the HMX tile pool, by liveness
      vtcm_off, vtcm_bytes = {}, 0
      vkb = hmx ? Integer(env.fetch("DSP_GRAPH_VTCM_KB", "0")) : 0
      if vkb.positive?
        uses, whole, narrow, weight, rawt, res, paged = {}, Set.new, Set.new, Hash.new(0), Set.new, {}, Set.new
        calls.each_with_index do |c, n|
          resident(c.src).each do |j, p|
            next if j >= c.args.size
            r = rid[c.args[j][0]]
            cur = res.fetch(r, 0)
            res[r] = p.negative? || cur.negative? ? [cur, p].min : [cur, p].max
          end
          heavy = %w[vtcm-params vtcm-gathered].flat_map do |tag|
            m = c.src.match(%r{/\* #{tag}: ([\d,]+) \*/})
            m ? m[1].split(",").map(&:to_i) : []
          end.to_set
          tiles = listed(c.src, "hmx-tile")
          listed(c.src, "vtcm-page").each { |j| paged << rid[c.args[j][0]] } # (a vgather's table: in one page of VTCM's mapping)
          c.args.each_with_index do |a, j|
            r = rid[a[0]]
            (uses[r] ||= []) << n
            uses[r] << ran_at[n] if ran_at.key?(n)
            weight[r] += heavy.include?(j) ? 16 : 1
            whole << r if c.outs.include?(j) && a[1].zero? && a[2] == nb.(a[0])
            rawt << r if tiles.include?(j)
            narrow << r unless vtcm_access_ok?(c.src, j)
          end
        end
        uses.each_value(&:sort!)
        pinned = [*in_ids.map { |i| rid[i] }, rid[out_id]].to_set
        cand = uses.keys.select do |r|
          (whole.include?(r) || res.fetch(r, 0).positive?) && res.fetch(r, 0) >= 0 && !narrow.include?(r) && !pinned.include?(r) &&
            !blob_off.key?(regions[r]) && rnd(nb.(regions[r])) <= vkb * 1024
        end
        vplaced = {}
        align = ->(r) { paged.include?(r) ? VTAB_BYTES : rawt.include?(r) ? 2048 : ALIGN }
        fit = lambda do |size, f, l, al|
          off = Arena.first_fit(vplaced.reject { |_, (_, _, f2, l2)| l2 < f || l < f2 }.values.map { |o, sz, *| [o, o + sz] }, size, al)
          off + size <= vkb * 1024 ? off : nil
        end
        traffic = ->(r) { weight[r] * nb.(regions[r]) }
        stable_sort(cand) do |r|
          [align.(r) == 2048 ? 0 : 1, -res.fetch(r, 0), weight[r] < 16 ? 1 : 0,
           -weight[r].to_f / (nb.(regions[r]) * (uses[r][-1] - uses[r][0] + 1)), uses[r][0]]
        end.each do |r|
          size, f, l = rnd(nb.(regions[r])), uses[r][0], uses[r][-1]
          off = fit.(size, f, l, align.(r))
          vplaced[r] = [off, size, f, l] unless off.nil?
        end
        stable_sort(cand.reject { |r| vplaced.key?(r) }) { |r| [-traffic.(r)] }.each do |r|
          size, f, l = rnd(nb.(regions[r])), uses[r][0], uses[r][-1]
          over = vplaced.reject { |_, v| v[3] < f || l < v[2] }
          best = nil
          offs = ([0] + over.values.map { |o, sz, *| -((-(o + sz)).div(align.(r))) * align.(r) }).uniq.sort
          offs.each do |off|
            break if off + size > vkb * 1024
            hits = over.select { |_, (o, sz, *)| o < off + size && off < o + sz }.keys
            next if hits.any? { |x| res.fetch(x, 0) > res.fetch(r, 0) }
            cost = hits.sum { |x| traffic.(x) }
            lift = res.fetch(r, 0) > (hits.map { |x| res.fetch(x, 0) }.max || 0)
            best = [cost, off, hits] if (cost < traffic.(r) || lift) && (best.nil? || cost < best[0])
          end
          next if best.nil?
          best[2].each { |x| vplaced.delete(x) }
          vplaced[r] = [best[1], size, f, l]
        end
        if env_on(env, "DSP_GRAPH_VTCM_REFILL", "1")
          stable_sort(cand.reject { |r| vplaced.key?(r) }) { |r| [-traffic.(r)] }.each do |r|
            size, f, l = rnd(nb.(regions[r])), uses[r][0], uses[r][-1]
            off = fit.(size, f, l, align.(r))
            vplaced[r] = [off, size, f, l] unless off.nil?
          end
        end
        vplaced.each do |r, (off, size, _, _)|
          vtcm_off[r] = off
          vtcm_bytes = [vtcm_bytes, off + size].max
        end
        vtcm_off.each_key { |r| reg_off.delete(r) }
      end

      knames, thunks, cases = {}, [], []
      nofetch = env_on(env, "DSP_GRAPH_VTCM_NOFETCH", "1")
      calls.each_with_index do |c, n|
        vset = nofetch ? c.args.each_index.select { |j| vtcm_off.key?(rid[c.args[j][0]]) } : []
        key = [c.src, vset]
        unless knames.key?(key)
          kn = knames[key] = "k#{knames.size}"
          b = body(c.src)
          m = b.match(/noinline\)\) void\s+(\w+)\(/) || b.match(/^void\s+(\w+)\(/)
          raise Error, "no kernel function in #{c.name}" if m.nil?
          text = b.sub(/\bvoid\s+#{Regexp.escape(m[1])}\(/, "void #{kn}(")
          text = vg[c.src].gsub("kK", kn) if vg[c.src]
          unless vset.empty?
            vset.each do |j|
              text = text.gsub(/__builtin_HEXAGON_Y2_dcfetch\(\(char\*\)(\(?)data#{j}_/) { "__tg_nofetch((char*)#{Regexp.last_match(1)}data#{j}_" }
              text = text.gsub("__tg_l2box((const char*)(data#{j}_", "__tg_nobox((const char*)(data#{j}_")
            end
            text = "#define __tg_nofetch(p) ((void)0)\n#define __tg_nobox(...) ((void)0)\n" + text
          end
          File.write(File.join(outdir, "#{kn}.c"), text)
        end
        k = knames[key]
        argl = c.args.map { |a| "R[#{rid[a[0]]}]+#{a[1]}" }
        args = argl.join(", ")
        nt = c.nthreads.to_i
        if vg[c.src]
          tb = c.args[2]
          slot = (vtabs[[rid[tb[0]], tb[1]]] ||= vtabs.size)
          if nt != 0
            thunks << "static void g_t#{n}(unsigned char** R, int core) { #{k}(#{args}, core, G_VTAB(#{slot}), G_VSLOT); }"
            cases << "  case #{n}: G_PARALLEL(g_t#{n}, R, #{nt}); break;  /* #{c.name} (vgather) */"
          else
            cases << "  case #{n}: #{k}(#{args}, G_VTAB(#{slot}), G_VSLOT); break;  /* #{c.name} (vgather) */"
          end
        elsif nt != 0
          a = argl.dup.insert(core_param(c.src, c.args.size), "core")
          thunks << "static void g_t#{n}(unsigned char** R, int core) { #{k}(#{a.join(", ")}); }"
          cases << if ran_at.key?(n) then "  case #{n}: break;  /* #{c.name}: run with call #{ran_at[n]} */"
                   else "  case #{n}: G_PARALLEL(g_t#{n}, R, #{nt}); break;  /* #{c.name} */" end
        elsif pairs.key?(n) || ran_at.key?(n)
          thunks << "static void g_h#{n}(unsigned char** R) { #{k}(#{args}); }"
          cases << "  case #{n}: break;  /* #{c.name}: run with call #{pairs.key?(n) ? pairs[n][0] : ran_at[n]} */"
        elsif c.hmx?
          cases << "  case #{n}: g_hmx_lock(); #{k}(#{args}); g_hmx_unlock(); break;  /* #{c.name} */"
        else
          cases << "  case #{n}: #{k}(#{args}); break;  /* #{c.name} */"
        end
      end
      pairs.each do |e, (t, hh)|
        cases[e] = "  case #{e}: G_PARALLEL_HMX(g_t#{t}, R, #{calls[t].nthreads}, g_h#{hh}); break;  /* #{calls[t].name} (#{t}) + #{calls[hh].name} (#{hh}) */"
      end
      arr = ->(xs) { xs.join(", ") }
      st = cap.state
      h = ["/* generated by tinygrad/runtime/support/dsp_graph_v65.py: #{calls.size} calls, #{knames.size} kernels, #{regions.size} regions */",
           "#define G_NCALLS #{calls.size}", "#define G_NREG #{regions.size}", "#define G_BLOB_BYTES #{blob_bytes}",
           "#define G_NIN #{in_ids.size}", "#define G_OUT_REG #{rid[out_id]}", "#define G_OUT_OFF #{cap.output[1]}",
           "#define G_OUT_BYTES #{cap.output[2]}"]
      h += ["#define G_HMX 1", "#define G_VTCM_KB #{Integer(env.fetch("HMX_VTCM_KB", "256"))}", "void g_hmx_lock(void);", "void g_hmx_unlock(void);"] if hmx
      h << "#define G_KEEP_HMX 1" if hmx && env_on(env, "DSP_GRAPH_KEEP_HMX", "0")
      h << "static const unsigned G_REG_BYTES[G_NREG] = {#{arr.(regions.map { |r| rnd(nb.(r)) })}};"
      h << "static const int G_REG_BLOB[G_NREG] = {#{arr.(regions.map { |r| blob_off.fetch(r, -1) })}};"
      unless reg_off.empty?
        h += ["#define G_ARENA_BYTES #{arena}", "static const int G_REG_OFF[G_NREG] = {#{arr.(regions.size.times.map { |i| reg_off.fetch(i, -1) })}};"]
      end
      unless vtcm_off.empty?
        h += ["#define G_GVTCM_BYTES #{vtcm_bytes}",
              "static const int G_REG_VTCM[G_NREG] = {#{arr.(regions.size.times.map { |i| vtcm_off.fetch(i, -1) })}};"]
      end
      h << "static const int G_IN_REG[G_NIN] = {#{arr.(in_ids.map { |i| rid[i] })}};"
      h << "static const unsigned G_IN_BYTES[G_NIN] = {#{arr.(in_ids.map { |i| nb.(i) })}};"
      unless vtabs.empty?
        h += ["#define G_NVTAB #{vtabs.size}", "#define G_VTCM_BYTES (#{vtabs.size} * #{VTAB_BYTES} + 4096)",
              "static const int G_VTAB_BLOB[G_NVTAB] = {#{arr.(vtabs.keys.map { |(ri, off)| blob_off[regions[ri]] + off })}};",
              "extern unsigned char* g_vtcm;", "#define G_VTAB_BYTES #{VTAB_BYTES}",
              "#define G_VTAB(s) (g_vtcm ? g_vtcm + (s) * #{VTAB_BYTES} : 0)", "#define G_VSLOT (g_vtcm ? g_vtcm + G_NVTAB * #{VTAB_BYTES} : 0)"]
      end
      unless st.empty?
        h += ["#define G_NSTATE #{st.size}",
              "static const int G_ST_IN[G_NSTATE] = {#{arr.(st.map { |x| x[0] })}};",
              "static const int G_ST_OFF[G_NSTATE] = {#{arr.(st.map { |x| x[1] })}};",
              "static const int G_ST_LEN[G_NSTATE] = {#{arr.(st.map { |x| x[2] })}};",
              "static const int G_ST_INPLACE[G_NSTATE] = {#{arr.(st.map { |x| x.size > 3 ? x[3] : 0 })}};"]
      end
      h += knames.values.map { |k| "void #{k}();" }
      vote = Integer(env.fetch("DSP_V65_PERF_VOTE", "0"))
      h << "#define G_PERF_VOTE #{vote}" unless vote.zero?
      h << "#ifndef G_PARALLEL\n#define G_PARALLEL(f, R, n) for (int _c = 0; _c < (n); _c++) f(R, _c)\n#endif"
      h << "#ifndef G_PARALLEL_HMX\n#define G_PARALLEL_HMX(f, R, n, h) do { G_PARALLEL(f, R, n); g_hmx_lock(); h(R); g_hmx_unlock(); } while (0)\n#endif"
      h += thunks
      h += ["static void g_call(int i, unsigned char** R) {", "  switch (i) {", *cases, "  }", "}"]
      File.write(File.join(outdir, "graph.h"), h.join("\n") + "\n")
      File.open(File.join(outdir, "blob.bin"), "wb") do |f|
        blob_off.each_key do |r|
          d = regs[r].bytes
          raise Error, "region #{r}: #{d.bytesize} bytes of data, not #{nb.(r)}" unless d.bytesize == nb.(r)
          f.write(d, "\0" * (-nb.(r) % ALIGN))
        end
      end
      scratch = regions.each_with_index.reject { |r, i| blob_off.key?(r) || reg_off.key?(i) || vtcm_off.key?(i) }.sum { |r, _| rnd(nb.(r)) } + arena
      { calls: calls.size, kernels: knames.size, regions: regions.size, blob: blob_bytes, hmx: hmx,
        threaded_calls: calls.count { |c| c.nthreads.to_i != 0 }, input_bytes: in_ids.map { |i| nb.(i) }, output_bytes: cap.output[2],
        scratch: scratch, vtcm_regions: vtcm_off.size, vtcm_bytes: vtcm_bytes, hmx_overlap: pairs.size }
    end

    # the capture as dsp_graph_onnx.py runs it: reordered (schedule), then emitted
    def self.emit_capture(outdir, cap, env = ENV)
      emit(outdir, cap.dup.tap { |c| c.calls = schedule(cap.calls, env) }, env)
    end

    # ***** the runner artifact, the qemu harness, the build *****

    # tg_graph.so, blob.bin and program.txt in one little-endian container: magic TGHXV65\0 (TGHX<ARCH>\0 for other archs),
    # u32 file count, then per file u32 name length, name, u64 size, bytes
    def self.pack_container(files, arch = "v65")
      magic = arch == "v65" ? "TGHXV65\0" : "TGHX#{arch.upcase}\0"
      out = +"#{magic}#{[files.size].pack("V")}".b
      files.each { |name, data| out << [name.bytesize].pack("V") << name.b << [data.bytesize].pack("Q<") << data.b }
      out
    end

    def self.unpack_container(bytes)
      magic_end = bytes.index("\0") + 1
      n, at, files = bytes.byteslice(magic_end, 4).unpack1("V"), magic_end + 4, {}
      n.times do
        l = bytes.byteslice(at, 4).unpack1("V")
        name = bytes.byteslice(at + 4, l)
        size = bytes.byteslice(at + 4 + l, 8).unpack1("Q<")
        files[name] = bytes.byteslice(at + 12 + l, size)
        at += 12 + l + size
      end
      [bytes.byteslice(0, magic_end), files]
    end

    # (the container pack_container makes, written file by file: blob.bin is copied, not read whole)
    def self.pack(outdir, artifact_path, program_lines, arch = "v65")
      magic = arch == "v65" ? "TGHXV65\0" : "TGHX#{arch.upcase}\0"
      files = [["tg_graph.so", File.join(outdir, "tg_graph.so")], ["blob.bin", File.join(outdir, "blob.bin")],
               ["program.txt", program_lines.join("\n") + "\n"]]
      File.open(artifact_path, "wb") do |f|
        f.write(magic.b, [files.size].pack("V"))
        files.each do |name, src|
          size = name == "program.txt" ? src.bytesize : File.size(src)
          f.write([name.bytesize].pack("V"), name.b, [size].pack("Q<"))
          name == "program.txt" ? f.write(src.b) : File.open(src, "rb") { |io| IO.copy_stream(io, f) }
        end
      end
      File.size(artifact_path)
    end

    # the inputs as the qemu program and the phone client read them: back to back, each 128-byte aligned
    def self.input_blob(xs) = xs.map { |x| x.b + ("\0" * (-x.bytesize % ALIGN)) }.join

    def self.hvx_args(arch = "v65") = ["--target=hexagon", "-mcpu=hexagon#{arch}", "-mhvx=#{arch}", "-mhvx-length=128b"]

    def self.kernel_flags(arch = "v65")
      [*hvx_args(arch), "-O2", "-fPIC", "-ffreestanding", "-nostdlib", "-fno-stack-protector", "-Wno-deprecated-non-prototype",
       "-Wframe-larger-than=#{KERNEL_FRAME_LIMIT}", "-Werror=frame-larger-than"]
    end

    def self.run!(cmd, dir)
      ok = system(*cmd, chdir: dir)
      raise Error, "failed: #{cmd.join(" ")}" unless ok
    end

    # k<n>.c -> k<n>.o in outdir (same flags for the qemu program and the skel), largest sources first, cached by source, flags
    # and compiler under DSP_GRAPH_OBJ_CACHE (default ~/.cache/nfcxx/dsp_graph)
    def self.compile_kernels(outdir, arch: "v65", cc: nil, extra: [], jobs: 8)
      require "digest"
      cc ||= ENV.fetch("CC", "clang")
      cache = ENV.fetch("DSP_GRAPH_OBJ_CACHE", File.join(Dir.home, ".cache/nfcxx/dsp_graph"))
      FileUtils.mkdir_p(cache)
      flags = [*kernel_flags(arch), *extra]
      ver = IO.popen([cc, "--version"], &:read).lines.first.to_s.chomp
      ks = Dir.glob(File.join(outdir, "k*.c")).sort_by { |p| -File.size(p) }
      queue = Queue.new
      ks.each { |k| queue << k }
      errors = Queue.new
      Array.new([jobs, ks.size].min) do
        Thread.new do
          while (k = (queue.pop(true) rescue nil))
            key = Digest::SHA256.hexdigest([ver, *flags, File.read(k)].join("\0"))
            cached = File.join(cache, "#{key}.o")
            unless File.exist?(cached)
              tmp = "#{cached}.#{Process.pid}.#{Thread.current.object_id}.tmp"
              system(cc, "-c", *flags, "-o", tmp, k) ? File.rename(tmp, cached) : errors << k
            end
            FileUtils.cp(cached, k.sub(/\.c\z/, ".o")) if File.exist?(cached)
          end
        end
      end.each(&:join)
      raise Error, "kernels failed to compile: #{errors.size.times.map { errors.pop }.join(", ")}" unless errors.empty?
      ks.map { |k| File.basename(k, ".c") + ".o" }.sort
    end

    # the FastRPC skel (tg_graph.so) and the Android client, as dsp_graph_v65.build: HEXAGON_SDK_ROOT, HEXAGON_TOOLCHAIN and an NDK
    # clang (NDK_CLANG; no client when it is missing). kernel_arch v68+ builds the kernels and the skel with the SDK's hexagon-clang
    # (-mhmx when graph.h has G_HMX, -DG_SKEL_POOL, and kernel_extra); v65 kernels keep $CC
    def self.build(outdir, skel_arch: "v68", kernel_arch: "v65", client: true, kernel_extra: [])
      sdk, tc = ENV.fetch("HEXAGON_SDK_ROOT"), ENV.fetch("HEXAGON_TOOLCHAIN")
      ndk = ENV.fetch("NDK_CLANG", "/usr/lib/android-ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android29-clang")
      write_skel_files(outdir)
      new_arch = kernel_arch.delete_prefix("v").to_i >= 68
      hmx = new_arch && File.read(File.join(outdir, "graph.h")).include?("#define G_HMX 1")
      skel_arch = kernel_arch if new_arch
      File.write(File.join(outdir, "hmx_runtime.h"), emit_hmx_runtime_h) if hmx
      inc = ["-I", ".", "-I", File.join(sdk, "incs"), "-I", File.join(sdk, "incs/stddef")]
      qurt = ["-I", File.join(sdk, "rtos/qurt/compute#{skel_arch}/include/qurt"), "-I", File.join(sdk, "rtos/qurt/compute#{skel_arch}/include/posix")]
      run!([File.join(sdk, "ipc/fastrpc/qaic/Ubuntu/qaic"), "-I", File.join(sdk, "incs"), "-I", File.join(sdk, "incs/stddef"), "tg_graph.idl"], outdir)
      hc = [File.join(tc, "bin/hexagon-clang"), "-c", "-O2", "-fPIC", "-mcpu=hexagon#{skel_arch}"]
      run!([*hc, *inc, "-o", "skel_rpc.o", "tg_graph_skel.c"], outdir)
      run!([*hc, "-mhvx=#{skel_arch}", "-mhvx-length=128b", *(hmx ? ["-mhmx"] : []), "-Wno-deprecated-non-prototype", *inc, *qurt,
            "-fvisibility=hidden", "-o", "impl.o", "skel.c"], outdir)
      objs = if new_arch
               compile_kernels(outdir, arch: kernel_arch, cc: File.join(tc, "bin/hexagon-clang"),
                               extra: [*(hmx ? ["-mhmx"] : []), "-fvisibility=hidden", "-DG_SKEL_POOL", *kernel_extra])
             else
               compile_kernels(outdir, arch: kernel_arch)
             end
      lib = File.join(tc, "target/hexagon/lib/#{skel_arch}/G0")
      run!([File.join(tc, "bin/hexagon-link"), "-Bdynamic", "-shared", "-export-dynamic", "-o", "tg_graph.so", "skel_rpc.o", "impl.o",
            *objs, File.join(lib, "pic/libgcc.a"), File.join(lib, "pic/libgcc.so")], outdir)
      if client && File.executable?(ndk)
        run!([ndk, "-O2", *inc, "-o", "client", "client.c", "tg_graph_stub.c", "-L", File.join(sdk, "ipc/fastrpc/remote/ship/android_aarch64"),
              "-lcdsprpc"], outdir)
      end
      [File.join(outdir, "tg_graph.so"), File.join(outdir, "client")]
    end

    def self.write_skel_files(outdir)
      File.write(File.join(outdir, "skel.c"), emit_skel_c)
      File.write(File.join(outdir, "client.c"), emit_client_c)
      File.write(File.join(outdir, "tg_graph.idl"), emit_tg_graph_idl)
    end

    # the whole program under qemu-hexagon (v65 kernels; DSP_THREADS slices run in turn): the source of qemu_main.c
    def self.qemu_main_c
      "#{MOCKDSP_BOILERPLATE}\nunsigned char* g_vtcm = 0;  /* the vgather kernels take their scalar path here */\n#{QEMU_MAIN}"
    end

    QEMU_MAIN = <<~'C'

      #include "graph.h"
      static unsigned char* R[G_NREG];
      static void rd(void* d, unsigned n) { for (unsigned r = 0; r < n; ) { int k = read(0, (unsigned char*)d + r, n - r); if (k <= 0) exit(2); r += k; } }
      void _start(void) {
        unsigned char* blob = mmap2(0, G_BLOB_BYTES + 4096, 3, 0x21, -1, 0);
        rd(blob, G_BLOB_BYTES);
      #ifdef G_ARENA_BYTES
        unsigned char* arena = mmap2(0, G_ARENA_BYTES + 4096, 3, 0x21, -1, 0);
        for (int i = 0; i < G_NREG; i++) R[i] = G_REG_BLOB[i] >= 0 ? blob + G_REG_BLOB[i] : G_REG_OFF[i] >= 0 ? arena + G_REG_OFF[i] : mmap2(0, G_REG_BYTES[i] + 4096, 3, 0x21, -1, 0);
      #else
        for (int i = 0; i < G_NREG; i++) R[i] = G_REG_BLOB[i] >= 0 ? blob + G_REG_BLOB[i] : mmap2(0, G_REG_BYTES[i] + 4096, 3, 0x21, -1, 0);
      #endif
        for (int i = 0; i < G_NIN; i++) {
          rd(R[G_IN_REG[i]], G_IN_BYTES[i]);
          if (G_IN_BYTES[i] % 128) { unsigned char pad[128]; rd(pad, 128 - G_IN_BYTES[i] % 128); }
        }
        for (int i = 0; i < G_NCALLS; i++) g_call(i, R);
        write(1, R[G_OUT_REG] + G_OUT_OFF, G_OUT_BYTES);
        exit(0);
      }
    C

    # ops_dsp.py's mockdsp_boilerplate as run_qemu writes it ({{ }} unescaped)
    MOCKDSP_BOILERPLATE = <<~'C'.chomp
      /* DSP boilerplate */ static long syscall(long r0, long r1, long r2, long r3, long r4, long r5, long r6) {
      long retval; __asm__ volatile("r0 = %1; r1 = %2; r2 = %3; r3 = %4; r4 = %5; r5 = %6; r6 = %7; trap0(#1); %0 = r0" : "=r" (retval)
        : "r" (r0), "r" (r1), "r" (r2), "r" (r3), "r" (r4), "r" (r5), "r" (r6) : "r0", "r1", "r2", "r3", "r4", "r5", "r6"); return retval; }
      static int read(int fd, void* buf, int len) { return syscall(fd, (long)buf, len, 0, 0, 0, 63); }
      static int write(int fd, void* buf, int len) { return syscall(fd, (long)buf, len, 0, 0, 0, 64); }
      static int exit(int ret) { return syscall(ret, 0, 0, 0, 0, 0, 93); }
      static unsigned int inscount(void) { unsigned int ret; __asm__ volatile(".word 0x6a15c000; %0 = R0" : "=r" (ret) : : "r0"); return ret; }
      static void *mmap2(void *addr, unsigned int length, int prot, int flags, int fd, unsigned long offset) {
      return (void*)syscall((long)addr, length, prot, flags, fd, offset, 222); }
    C

    # dsp_graph_files/v65/skel.c: the FastRPC skel (tg_graph_open/load/run/close, the qurt thread pool, VTCM and HMX)
    def self.emit_skel_c
      <<~'C'
        /* FastRPC skel around a dsp_graph_v65.py program (k<n>.c + graph.h). The weights (blob.bin) are uploaded once by load() and read
         * in place; every other region is allocated once and zeroed. run() executes a batch of calls on a graph thread with a large stack
         * (generated kernels can need 20+ KB of frame; FastRPC's own thread has 16 KB). A DSP_THREADS kernel's core_id slices go to a
         * pool: the graph thread and threads-1 helpers, that poll, then sleep on a futex. From v65 on QuRT context-switches HVX itself, so every
         * participant can take an HVX context without deadlocking on the two a v65 cDSP has. */
        #include <stdlib.h>
        #include <string.h>
        #include "qurt.h"
        #include "qurt_futex.h"
        #include "AEEStdErr.h"
        #ifdef G_HMX
        #include "HAP_power.h"
        #endif
        #include "tg_graph.h"
        extern unsigned long long HAP_perf_get_time_us(void);

        static void g_parallel(void (*f)(unsigned char**, int), unsigned char** R, int n);
        #define G_PARALLEL(f, R, n) g_parallel(f, R, n)
        static void g_parallel_hmx(void (*f)(unsigned char**, int), unsigned char** R, int n, void (*h)(unsigned char**));
        #define G_PARALLEL_HMX(f, R, n, h) g_parallel_hmx(f, R, n, h)
        #include "graph.h"
        #ifndef G_NSTATE
        #define G_NSTATE 0
        static const int G_ST_IN[1] = {0}, G_ST_OFF[1] = {0}, G_ST_LEN[1] = {0}, G_ST_INPLACE[1] = {0};
        #endif

        static unsigned char* g_blob;
        #ifdef G_HMX
        /* a program with HMX kernels (graph.h G_HMX, built for v69 with -mhmx): HMX power is voted once, and VTCM + the HMX context are
         * acquired for each run and released after it -- one HMX context per protection domain, and the runner keeps several programs
         * loaded in one PD. HMX calls run on the graph thread, never sliced over the pool (dsp_graph_v65.emit refuses a threaded HMX
         * call). __hmx_vtcm / __hmx_gen are the kernels' tile pool and its generation. */
        #include "hmx_runtime.h"
        /* the HMX lock is held only around an HMX call (graph.h calls g_hmx_lock / g_hmx_unlock around each): held for the whole run, the threaded HVX kernels around the
         * HMX ones (fp16 casts of a Gemm's operands) ran ~70x slower and wrote NaN on the phone */
        unsigned char* __hmx_vtcm;
        unsigned int __hmx_gen;
        unsigned int __hmx_vtcm_size;  /* bytes from __hmx_vtcm this run holds: the tile pool + the regions placed in VTCM */
        static char g_hmx_power_ctx;
        static int g_hmx_powered;
        static hmx_rt_t g_hmx_rt;
        #ifdef G_KEEP_HMX
        static int g_hmx_held;
        static unsigned char* g_hmx_gv;
        #endif
        void g_hmx_lock(void) { HAP_compute_res_hmx_lock(g_hmx_rt.ctx); }
        void g_hmx_unlock(void) { HAP_compute_res_hmx_unlock(g_hmx_rt.ctx); }
        /* can a vgather read a table there: VTCM, and within one page */
        int g_in_vtcm(const void* p) { return (uintptr_t)p - (uintptr_t)__hmx_vtcm < __hmx_vtcm_size && !((uintptr_t)p & (128 * 1024 - 1)); }
        static volatile int g_dyn;
        /* a buffer for slice core (0 .. 3) of a threaded HVX kernel while it runs: a quarter of the HMX kernels' pool, or null. The HMX kernels
         * that keep tables in the pool make them again */
        void* g_scratch(int core, unsigned bytes) {
          const unsigned part = G_VTCM_KB * 1024 / 4;
          if (!__hmx_vtcm || g_dyn || bytes > part) return 0;
          __hmx_gen++;
          return __hmx_vtcm + core * part;
        }
        #else
        int g_in_vtcm(const void* p) { (void)p; return 0; }
        void* g_scratch(int core, unsigned bytes) { (void)core; (void)bytes; return 0; }
        #endif
        #ifdef G_VTCM_BYTES
        /* a program with vgather kernels (DSP_V65_VGATHER): the constant 128 KB tables they look up are copied into VTCM once, after the
         * weights are in, and the kernels read them there (G_VTAB(slot) is null without VTCM: they run their scalar loops). vgather reads
         * only VTCM and a region must sit in one page, so the tables need a 128 KB-aligned base. */
        #include "HAP_compute_res.h"
        unsigned char* g_vtcm;
        static unsigned g_vtcm_ctx;
        static int g_vtab_ok;
        static void vtcm_release(void) { if (g_vtcm) { HAP_compute_res_release(g_vtcm_ctx); g_vtcm = 0; g_vtcm_ctx = 0; g_vtab_ok = 0; } }
        static void vtab_setup(void) {
          if (!g_vtcm) {
            compute_res_attr_t attr;
            HAP_compute_res_attr_init(&attr);
            HAP_compute_res_attr_set_vtcm_param_v2(&attr, (G_VTCM_BYTES + 0xFFFF) & ~0xFFFFu, 0, 0);
            if (!(g_vtcm_ctx = HAP_compute_res_acquire(&attr, 100000))) return;
            void* p = 0; unsigned n = 0;
            HAP_compute_res_attr_get_vtcm_ptr_v2(&attr, &p, &n);
            if (!p || n < G_VTCM_BYTES || ((uintptr_t)p & (G_VTAB_BYTES - 1))) { HAP_compute_res_release(g_vtcm_ctx); g_vtcm_ctx = 0; return; }
            g_vtcm = (unsigned char*)p;
          }
          if (g_vtab_ok) return;
          for (int s = 0; s < G_NVTAB; s++) memcpy(g_vtcm + (size_t)s * G_VTAB_BYTES, g_blob + G_VTAB_BLOB[s], G_VTAB_BYTES);
          g_vtab_ok = 1;
        }
        #define G_VTCM_SETUP() vtab_setup()
        #define G_VTCM_RELEASE() vtcm_release()
        #define G_VTCM_RELOAD() (g_vtab_ok = 0)
        #else
        #define G_VTCM_SETUP()
        #define G_VTCM_RELEASE()
        #define G_VTCM_RELOAD()
        #endif

        static char* g_blob_raw;  /* no memalign in the DSP libc: aligned by hand */
        static int g_blob_total, g_blob_loaded;
        static unsigned char* g_R[G_NREG];
        static char* g_raw;

        /* ----- thread pool ----- */
        #define POOL_MAX 8
        /* 192 KB: a 32 x 32 transposing copy (heuristic HVX_TRANSPOSE) spills a 97 KB frame, which overran 96 KB on a pool thread */
        #define HELPER_STACK (192 * 1024)
        static char g_hstack[POOL_MAX][HELPER_STACK] __attribute__((aligned(128)));
        static qurt_thread_t g_htid[POOL_MAX];
        static int g_pool_n = 1;  /* participants, the graph thread included */
        /* A call is short and the next one follows at once, so a thread that waits polls for ~50 us before it sleeps on the futex (a
         * qurt_barrier_wait each way cost ~4 us a call). The polls are bounded: with more threads than the cDSP has, the others get theirs. */
        #define SPINS 3000
        static unsigned g_seq, g_left;  /* the work's number; the helpers that are not done with it */
        static unsigned g_seq_sleepers, g_left_sleepers;
        static void wait_change(unsigned* p, unsigned* sleepers, unsigned old) {
          for (int i = 0; i < SPINS; i++) {
            if (__atomic_load_n(p, __ATOMIC_ACQUIRE) != old) return;
            __asm__ volatile("pause(#8)");
          }
          __atomic_fetch_add(sleepers, 1, __ATOMIC_SEQ_CST);
          while (__atomic_load_n(p, __ATOMIC_SEQ_CST) == old) qurt_futex_wait(p, (int)old);
          __atomic_fetch_sub(sleepers, 1, __ATOMIC_SEQ_CST);
        }
        static void changed(unsigned* p, unsigned* sleepers) { if (__atomic_load_n(sleepers, __ATOMIC_SEQ_CST)) qurt_futex_wake(p, 8); }
        static qurt_sem_t g_gate;  /* the helpers wait here until all of them exist */
        static void (*volatile g_fn)(unsigned char**, int);
        static unsigned char** volatile g_fR;
        static volatile int g_fn_n, g_quit;
        static volatile int g_dyn;  /* slices claimed one at a time from g_next (g_parallel_hmx) instead of strided */
        static int g_next;
        static inline int g_claim(void) { return __atomic_fetch_add(&g_next, 1, __ATOMIC_RELAXED); }

        static void helper(void* arg) {
          int me = (int)(uintptr_t)arg;
          qurt_sem_down(&g_gate);
          if (g_quit) qurt_thread_exit(0);  /* not every helper could be created */
          qurt_hvx_lock(QURT_HVX_MODE_128B);
          for (unsigned seq = 0;; seq++) {
            wait_change(&g_seq, &g_seq_sleepers, seq);
            if (g_quit) break;
            if (g_dyn) for (int c; (c = g_claim()) < g_fn_n; ) g_fn(g_fR, c);
            else for (int c = me; c < g_fn_n; c += g_pool_n) g_fn(g_fR, c);
            __atomic_fetch_sub(&g_left, 1, __ATOMIC_SEQ_CST);
            changed(&g_left, &g_left_sleepers);
          }
          qurt_hvx_unlock();
          qurt_thread_exit(0);
        }

        static void pool_go(void) {
          __atomic_store_n(&g_left, g_pool_n - 1, __ATOMIC_RELAXED);
          __atomic_fetch_add(&g_seq, 1, __ATOMIC_SEQ_CST);
          changed(&g_seq, &g_seq_sleepers);
        }
        static void pool_wait(void) { for (unsigned n; (n = __atomic_load_n(&g_left, __ATOMIC_ACQUIRE)); ) wait_change(&g_left, &g_left_sleepers, n); }

        static void g_parallel(void (*f)(unsigned char**, int), unsigned char** R, int n) {
          if (g_pool_n <= 1) { for (int c = 0; c < n; c++) f(R, c); return; }
          g_fn = f, g_fR = R, g_fn_n = n;
          pool_go();
          for (int c = 0; c < n; c += g_pool_n) f(R, c);
          pool_wait();
        }

        #ifdef G_HMX
        /* an HMX call h alongside f's slices (dsp_graph_v65 DSP_GRAPH_HMX_OVERLAP): the helpers start on the slices, this thread runs h
         * under the HMX lock, then claims what slices are left */
        static void g_parallel_hmx(void (*f)(unsigned char**, int), unsigned char** R, int n, void (*h)(unsigned char**)) {
          if (g_pool_n <= 1) { g_parallel(f, R, n); g_hmx_lock(); h(R); g_hmx_unlock(); return; }
          g_fn = f, g_fR = R, g_fn_n = n, g_next = 0, g_dyn = 1;
          pool_go();
          g_hmx_lock(); h(R); g_hmx_unlock();
          for (int c; (c = g_claim()) < n; ) f(R, c);
          pool_wait();
          g_dyn = 0;
        }

        #endif

        /* for a kernel that runs its own producer/consumer pipeline (hmx_q4.h): f's slices are claimed in increasing order by the
         * helpers while this thread (holding whatever locks its caller took) runs h, then claims what is left */
        int g_pool_size(void) { return g_pool_n; }
        void g_pool_run(void (*f)(unsigned char**, int), unsigned char** R, int n, void (*h)(unsigned char**), unsigned char** hR) {
          if (g_pool_n <= 1) { h(hR); for (int c = 0; c < n; c++) f(R, c); return; }
          g_fn = f, g_fR = R, g_fn_n = n, g_next = 0, g_dyn = 1;
          pool_go();
          h(hR);
          for (int c; (c = g_claim()) < n; ) f(R, c);
          pool_wait();
          g_dyn = 0;
        }

        static void pool_stop(void) {
          if (g_pool_n <= 1) return;
          g_quit = 1;
          pool_go();
          for (int i = 1; i < g_pool_n; i++) { int st; qurt_thread_join(g_htid[i], &st); }
          qurt_sem_destroy(&g_gate);
          g_pool_n = 1, g_quit = 0;
        }

        static int pool_start(int n) {
          if (n < 1) n = 1;
          if (n > POOL_MAX) n = POOL_MAX;
          if (n == g_pool_n) return 0;
          pool_stop();
          if (n == 1) return 0;
          g_seq = 0; qurt_sem_init_val(&g_gate, 0);
          for (int i = 1; i < n; i++) {
            qurt_thread_attr_t ta; qurt_thread_attr_init(&ta);
            qurt_thread_attr_set_stack_addr(&ta, g_hstack[i]); qurt_thread_attr_set_stack_size(&ta, HELPER_STACK);
            qurt_thread_attr_set_priority(&ta, qurt_thread_get_priority(qurt_thread_get_id()));
            if (qurt_thread_create(&g_htid[i], &ta, helper, (void*)(uintptr_t)i)) {  /* the DSP process is out of threads */
              g_quit = 1;
              if (i > 1) qurt_sem_add(&g_gate, i - 1);
              for (int k = 1; k < i; k++) { int st; qurt_thread_join(g_htid[k], &st); }
              qurt_sem_destroy(&g_gate);
              g_quit = 0;
              return -1;
            }
          }
          g_pool_n = n;
          qurt_sem_add(&g_gate, n - 1);
          return 0;
        }

        /* ----- FastRPC methods ----- */
        #ifdef G_PERF_VOTE
        #include "HAP_power.h"
        /* G_PERF_VOTE (DSP_V65_PERF_VOTE): 1 = HVX power up + DCVS performance mode, 2 = also pin the TURBO corner, 3 = pin the MAX corner.
         * A light FastRPC client otherwise runs at whatever DCVS picks: a PMU probe measured ~360 MHz effective and driving ranged from 144 to
         * 192 ms between identical runs. Pinned (driving DSP ms / DM): none 144-192 / 72-96, TURBO 147-149 / 76.4, MAX 139.2-139.7 / 71.6.
         * The vote is held while any program is open and released when the last one closes. */
        static int g_perf_refs;
        static char g_perf_ctx;
        static void perf_vote(void) {
          if (g_perf_refs++) return;
          HAP_power_request_t req = {0};
          req.type = HAP_power_set_HVX, req.hvx.power_up = 1;
          HAP_power_set(&g_perf_ctx, &req);
          HAP_power_request_t d = {0};
          d.type = HAP_power_set_DCVS_v2, d.dcvs_v2.dcvs_enable = 0, d.dcvs_v2.set_dcvs_params = 1, d.dcvs_v2.dcvs_option = HAP_DCVS_V2_PERFORMANCE_MODE;
          if (G_PERF_VOTE >= 2) {
            int c = G_PERF_VOTE >= 3 ? HAP_DCVS_VCORNER_MAX : HAP_DCVS_VCORNER_TURBO;
            d.dcvs_v2.dcvs_params.target_corner = c;
            d.dcvs_v2.dcvs_params.min_corner = c;
            d.dcvs_v2.dcvs_params.max_corner = c;
          }
          HAP_power_set(&g_perf_ctx, &d);
        }
        static void perf_release(void) { if (g_perf_refs > 0 && --g_perf_refs == 0) HAP_power_destroy(&g_perf_ctx); }
        #define G_PERF() perf_vote()
        #define G_PERF_RELEASE() perf_release()
        #else
        #define G_PERF()
        #define G_PERF_RELEASE()
        #endif
        static int g_opens;  /* handles on this program: its memory and threads go with the last one */
        static void release_memory(void);
        int tg_graph_open(const char* uri, remote_handle64* h) { G_PERF(); g_opens++; *h = (remote_handle64)(uintptr_t)malloc(1); return 0; }
        int tg_graph_close(remote_handle64 h) {
          G_VTCM_RELEASE(); G_PERF_RELEASE();
        #ifdef G_KEEP_HMX
          if (g_hmx_held) { hmx_rt_release(&g_hmx_rt); g_hmx_held = 0; }
        #endif
        #ifdef G_HMX
          if (g_hmx_powered) { HAP_power_destroy(&g_hmx_power_ctx); g_hmx_powered = 0; }
        #endif
          if (g_opens > 0 && --g_opens == 0) { pool_stop(); release_memory(); }
          free((void*)(uintptr_t)h); return 0;
        }

        int tg_graph_load(remote_handle64 h, int offset, int total, const uint8* chunk, int chunkLen) {
          if (total != G_BLOB_BYTES) return AEE_EBADPARM;
          if (offset == 0) {
            if (g_blob && g_blob_total != total) { free(g_blob_raw); g_blob = 0; }
            if (!g_blob && (g_blob_raw = malloc(total + 128))) g_blob = (unsigned char*)(((uintptr_t)g_blob_raw + 127) & ~(uintptr_t)127);
            if (!g_blob) return AEE_ENOMEMORY;
            g_blob_total = total, g_blob_loaded = 0;
            G_VTCM_RELOAD();
          }
          if (offset != g_blob_loaded || offset + chunkLen > total) return AEE_EBADPARM;
          memcpy(g_blob + offset, chunk, chunkLen);
          g_blob_loaded += chunkLen;
          return 0;
        }

        #ifndef G_GVTCM_BYTES
        #define G_GVTCM_BYTES 0
        static const int G_REG_VTCM[G_NREG] = {[0 ... G_NREG - 1] = -1};
        #endif
        #ifdef G_HMX
        static unsigned char *g_gvtcm_ddr, *g_gvtcm_raw;  /* the VTCM regions' DDR fallback, once a larger VTCM request was refused */
        #endif
        static unsigned char* g_iter_out;  /* the outputs of a call's runs (tg_graph_run flags bits 24-30) */
        static void release_memory(void) {
          free(g_blob_raw), g_blob_raw = 0, g_blob = 0, g_blob_total = g_blob_loaded = 0;
          free(g_raw), g_raw = 0;
          free(g_iter_out), g_iter_out = 0;
        #ifdef G_HMX
          free(g_gvtcm_raw), g_gvtcm_raw = g_gvtcm_ddr = 0;
        #endif
        }

        static int regions(void) {
          if (g_raw) return 0;
          size_t total = 128;
        #ifdef G_ARENA_BYTES
          total += G_ARENA_BYTES;  /* the reused regions (G_REG_OFF >= 0) share one arena at the start of the block */
          for (int i = 0; i < G_NREG; i++) if (G_REG_BLOB[i] < 0 && G_REG_OFF[i] < 0 && G_REG_VTCM[i] < 0) total += G_REG_BYTES[i];
        #else
          for (int i = 0; i < G_NREG; i++) if (G_REG_BLOB[i] < 0 && G_REG_VTCM[i] < 0) total += G_REG_BYTES[i];
        #endif
          if (!(g_raw = malloc(total))) return -1;
          memset(g_raw, 0, total);
          unsigned char* p = (unsigned char*)(((uintptr_t)g_raw + 127) & ~(uintptr_t)127);
        #ifdef G_ARENA_BYTES
          unsigned char* arena = p;
          p += G_ARENA_BYTES;
        #endif
          for (int i = 0; i < G_NREG; i++) {
            if (G_REG_BLOB[i] >= 0) g_R[i] = g_blob + G_REG_BLOB[i];
        #ifdef G_ARENA_BYTES
            else if (G_REG_OFF[i] >= 0) g_R[i] = arena + G_REG_OFF[i];
        #endif
            else if (G_REG_VTCM[i] >= 0) g_R[i] = 0;  /* in VTCM past the HMX tile pool: set on every run, after the acquire */
            else g_R[i] = p, p += G_REG_BYTES[i];
          }
          return 0;
        }

        /* Copy on the graph thread (it holds the HVX lock): 128-byte vector loads and stores with a prefetch ahead. The libc memcpy ran at
         * about 1 GB/s here (the 2.2 MB state loop-back took 2.45 ms). Sources may be unaligned, destinations are region bases. */
        typedef unsigned char g_v128 __attribute__((vector_size(128), aligned(128)));
        typedef unsigned char g_v128u __attribute__((vector_size(128), aligned(1)));
        static void g_copy(unsigned char* d, const unsigned char* s, size_t n) {
          size_t i = 0;
          if (((uintptr_t)d & 127) == 0) {
            for (; i + 512 <= n; i += 512) {
              __builtin_HEXAGON_Y2_dcfetch((char*)s + i + 1024);
              __builtin_HEXAGON_Y2_dcfetch((char*)s + i + 1152);
              __builtin_HEXAGON_Y2_dcfetch((char*)s + i + 1280);
              __builtin_HEXAGON_Y2_dcfetch((char*)s + i + 1408);
              g_v128 a = *(const g_v128u*)(s + i), b = *(const g_v128u*)(s + i + 128), c = *(const g_v128u*)(s + i + 256), e = *(const g_v128u*)(s + i + 384);
              *(g_v128*)(d + i) = a, *(g_v128*)(d + i + 128) = b, *(g_v128*)(d + i + 256) = c, *(g_v128*)(d + i + 384) = e;
            }
            for (; i + 128 <= n; i += 128) *(g_v128*)(d + i) = *(const g_v128u*)(s + i);
          }
          if (i < n) memcpy(d + i, s + i, n - i);
        }

        typedef struct { int start, count, threads, rc; uint64* t; int tLen; int flags; const uint8* in; int inLen; int iters; } job_t;
        #define G_ITERS_MAX 128
        static unsigned char* g_iter_out;
        static int g_nonstate_bytes(void) {
          int n = G_OUT_BYTES;
          for (int k = 0; k < G_NSTATE; k++) n -= G_ST_LEN[k];
          return n;
        }
        /* which state pairs skip the transfer: flags bit k = state input k is on the DSP (left out of the input), bit 16+k = state
         * output k's slice is left out of the output (k < 16). For more states flags bit 23 says the input begins with a header of
         * G_NSTATE bytes (padded to 128): byte k bit 0 / bit 1 = the same two facts for state k. */
        #define G_FLAG_STATE_HDR (1 << 23)
        #define G_STATE_HDR_BYTES ((G_NSTATE + 127) & ~127)
        static int g_st_skip(int flags, const uint8* in, int inLen, int k, int out) {
          if (flags & G_FLAG_STATE_HDR) return in && k < inLen ? (in[k] >> out) & 1 : 0;
          return k < 16 ? (flags >> (out ? 16 + k : k)) & 1 : 0;
        }
        #define GRAPH_STACK (256 * 1024)
        static char g_gstack[GRAPH_STACK] __attribute__((aligned(128)));

        static void graph_thread(void* p) {
          job_t* j = (job_t*)p;
          qurt_hvx_lock(QURT_HVX_MODE_128B);
          j->rc = pool_start(j->threads) ? AEE_EBUSY : 0;  /* the helper threads did not start */
          if (j->rc == 0 && j->start == 0 && j->inLen > 0) {
            int off = j->flags & G_FLAG_STATE_HDR ? G_STATE_HDR_BYTES : 0;
            for (int i = 0; i < G_NIN; i++) {
              int skip = 0;
              for (int k = 0; k < G_NSTATE; k++) if (G_ST_IN[k] == i && g_st_skip(j->flags, j->in, j->inLen, k, 0)) skip = 1;
              if (skip) continue;  /* on the DSP since the last run */
              if (off + (int)G_IN_BYTES[i] > j->inLen) { j->rc = AEE_EBADPARM; break; }
              g_copy(g_R[G_IN_REG[i]], j->in + off, G_IN_BYTES[i]);
              off += (G_IN_BYTES[i] + 127) & ~127u;
            }
          }
          /* flags bits 24-30: a whole-program run repeated that many more times (G_ITERS_MAX in all), the recurrent state looped back
           * after each; the outputs other than the state are kept per run (g_iter_out), and returned one run after another */
          const int iters = j->start == 0 && j->count == G_NCALLS ? ((j->flags >> 24) & 0x7f) + 1 : 1;
          if (j->rc == 0 && iters > 1 && !g_iter_out && !(g_iter_out = (unsigned char*)malloc((size_t)G_ITERS_MAX * g_nonstate_bytes() + 128)))
            j->rc = AEE_ENOMEMORY;
          unsigned long long t0 = HAP_perf_get_time_us();
          for (int it = 0; j->rc == 0 && it < iters; it++) {
            unsigned long long last = HAP_perf_get_time_us();
            for (int i = 0; i < j->count; i++) {
              g_call(j->start + i, g_R);
              if (it == 0 && 1 + i < j->tLen) { unsigned long long now = HAP_perf_get_time_us(); j->t[1 + i] = now - last; last = now; }
            }
            if (j->start + j->count == G_NCALLS)
              for (int k = 0; k < G_NSTATE; k++)  /* state loop-back (an in-place state was written into its input by its last kernel) */
                if (!G_ST_INPLACE[k]) g_copy(g_R[G_IN_REG[G_ST_IN[k]]], g_R[G_OUT_REG] + G_OUT_OFF + G_ST_OFF[k], G_IN_BYTES[G_ST_IN[k]]);
            if (iters > 1) {  /* this run's outputs other than the state */
              const unsigned char* o = g_R[G_OUT_REG] + G_OUT_OFF;
              unsigned char* d = g_iter_out + (size_t)it * g_nonstate_bytes();
              int cur = 0;
              for (int k = 0; k < G_NSTATE; k++) { memcpy(d, o + cur, G_ST_OFF[k] - cur); d += G_ST_OFF[k] - cur; cur = G_ST_OFF[k] + G_ST_LEN[k]; }
              memcpy(d, o + cur, G_OUT_BYTES - cur);
            }
          }
          j->t[0] = HAP_perf_get_time_us() - t0;
          j->iters = iters;
          qurt_hvx_unlock();
          qurt_thread_exit(0);
        }

        int tg_graph_run(remote_handle64 h, int start, int count, int threads, int flags, const uint8* in, int inLen, uint8* out, int outLen,
                         uint64* t, int tLen) {
          if (!g_blob || g_blob_loaded != G_BLOB_BYTES) return AEE_EBADSTATE;
          if (start < 0 || count < 0 || start + count > G_NCALLS || tLen < 1) return AEE_EBADPARM;
          if (regions()) return AEE_ENOMEMORY;
          G_VTCM_SETUP();
        #ifdef G_HMX
          if (!g_hmx_powered) { if (hmx_rt_power(&g_hmx_power_ctx, 1)) return AEE_EFAILED; g_hmx_powered = 1; }
          /* the intermediates placed in VTCM (G_REG_VTCM) sit past the tile pool; + 4 KB: an HVX load may run past the last one (an
           * unmapped address faults, unlike DDR slack). A cDSP that doesn't grant that much: the tile pool alone, and those regions in
           * one DDR block instead (same results, without the speed) */
          unsigned char* gv = 0;
        #ifdef G_KEEP_HMX
          /* G_KEEP_HMX (DSP_GRAPH_KEEP_HMX, a program alone in its PD): VTCM and the HMX context stay acquired from the first run to
           * close, ~0.18 ms a run less */
          if (g_hmx_held) gv = g_hmx_gv;
          else {
        #endif
          if (G_GVTCM_BYTES && !g_gvtcm_ddr) {
            if (hmx_rt_acquire(&g_hmx_rt, G_VTCM_KB * 1024 + G_GVTCM_BYTES + 4096) == 0) gv = g_hmx_rt.vtcm + G_VTCM_KB * 1024;
            else if (g_hmx_rt.ctx) hmx_rt_release(&g_hmx_rt);  /* granted without a VTCM pointer */
          }
          if (!gv) {
            if (G_GVTCM_BYTES && !g_gvtcm_ddr) {
              if (!(g_gvtcm_raw = malloc(G_GVTCM_BYTES + 4096 + 128))) return AEE_ENOMEMORY;
              g_gvtcm_ddr = (unsigned char*)(((uintptr_t)g_gvtcm_raw + 127) & ~(uintptr_t)127);
            }
            if (hmx_rt_acquire(&g_hmx_rt, G_VTCM_KB * 1024)) { if (g_hmx_rt.ctx) hmx_rt_release(&g_hmx_rt); return AEE_ERESOURCENOTFOUND; }
            gv = g_gvtcm_ddr;
          }
        #ifdef G_KEEP_HMX
          g_hmx_held = 1, g_hmx_gv = gv;
          }
        #endif
          __hmx_vtcm = g_hmx_rt.vtcm; __hmx_gen++;
          __hmx_vtcm_size = G_VTCM_KB * 1024 + (gv && gv != g_gvtcm_ddr ? G_GVTCM_BYTES : 0);
          for (int i = 0; i < G_NREG; i++) if (G_REG_VTCM[i] >= 0) g_R[i] = gv + G_REG_VTCM[i];
        #endif
          memset(t, 0, tLen * sizeof(uint64));
          job_t j = {start, count, threads, 0, t, tLen, flags, in, inLen, 1};
          qurt_thread_attr_t ta; qurt_thread_attr_init(&ta);
          qurt_thread_attr_set_stack_addr(&ta, g_gstack); qurt_thread_attr_set_stack_size(&ta, GRAPH_STACK);
          qurt_thread_attr_set_priority(&ta, qurt_thread_get_priority(qurt_thread_get_id()));
          qurt_thread_t tid; int st;
          int created = qurt_thread_create(&tid, &ta, graph_thread, &j);
          if (created == 0) qurt_thread_join(tid, &st);
        #if defined(G_HMX) && !defined(G_KEEP_HMX)
          hmx_rt_release(&g_hmx_rt);
        #endif
          if (created) return AEE_EITEMBUSY;  /* the graph thread did not start */
          if (j.rc) return j.rc;               /* AEE_EBUSY / AEE_EBADPARM / AEE_ENOMEMORY from the graph thread */
          if (j.iters > 1) {  /* the runs' outputs other than the state, one run after another */
            const int n = j.iters * g_nonstate_bytes();
            memcpy(out, g_iter_out, n < outLen ? n : outLen);
          } else if (start + count == G_NCALLS) {
            const unsigned char* o = g_R[G_OUT_REG] + G_OUT_OFF;
            if (outLen > 0) {
              /* the output without the state slices the caller left out; G_ST_OFF is ascending */
              int at = 0, cur = 0;
        #define G_OUT_COPY(from, len) do { int n_ = (len); if (at + n_ > outLen) n_ = outLen - at; if (n_ > 0) { memcpy(out + at, o + (from), n_); at += n_; } } while (0)
              for (int k = 0; k < G_NSTATE; k++) {
                G_OUT_COPY(cur, G_ST_OFF[k] - cur);
                if (!g_st_skip(flags, in, inLen, k, 1)) {
                  if (G_ST_INPLACE[k]) g_copy((unsigned char*)o + G_ST_OFF[k], g_R[G_IN_REG[G_ST_IN[k]]], G_IN_BYTES[G_ST_IN[k]]);  /* its value is in the input */
                  G_OUT_COPY(G_ST_OFF[k], G_ST_LEN[k]);
                }
                cur = G_ST_OFF[k] + G_ST_LEN[k];
              }
              G_OUT_COPY(cur, G_OUT_BYTES - cur);
            }
          }
          return 0;
        }
      C
    end

    # dsp_graph_files/v65/client.c: the Android test client
    def self.emit_client_c
      <<~'C'
        /* Android client for a dsp_graph_v65.py skel: uploads blob.bin in chunks, runs the graph once on input.bin and compares the
         * output with ref.bin byte for byte, then times `iters` inferences.
         *   client <uri> <dir: blob.bin input.bin ref.bin> [iters] [threads] [batch] [prof]
         * batch > 0 splits the graph into RPCs of that many calls (the input goes with the first, the output comes with the last); prof
         * prints the slowest calls, measured on the DSP. */
        #include <stdio.h>
        #include <stdlib.h>
        #include <string.h>
        #include <time.h>
        #include "remote.h"
        #include "tg_graph.h"
        static unsigned char* rd(const char* dir, const char* nm, long* n) {
          char p[512]; snprintf(p, sizeof p, "%s/%s", dir, nm);
          FILE* f = fopen(p, "rb"); if (!f) { printf("no %s\n", p); exit(1); }
          fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
          unsigned char* b = malloc(*n ? *n : 1); if (fread(b, 1, *n, f) != (size_t)*n) exit(1); fclose(f); return b;
        }
        static double now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6; }
        #define CHUNK (8 << 20)
        #define MAXCALLS 4096
        static unsigned long long g_call_us[MAXCALLS];

        static int run_graph(remote_handle64 h, int ncalls, int threads, int batch, const unsigned char* in, long nin, unsigned char* out,
                             long nout, int prof) {
          static unsigned long long t[1 + MAXCALLS];
          if (batch <= 0) batch = ncalls;
          for (int s = 0; s < ncalls; s += batch) {
            int n = s + batch > ncalls ? ncalls - s : batch;
            int rc = tg_graph_run(h, s, n, threads, 0, s == 0 ? in : NULL, s == 0 ? nin : 0, s + n == ncalls ? out : NULL,
                                  s + n == ncalls ? nout : 0, t, prof ? 1 + n : 1);
            if (rc) { printf("run [%d, %d) failed %d (0x%x)\n", s, s + n, rc, rc); return rc; }
            if (prof) for (int i = 0; i < n && s + i < MAXCALLS; i++) g_call_us[s + i] += t[1 + i];
          }
          return 0;
        }

        int main(int argc, char** argv) {
          if (argc < 3) { fprintf(stderr, "usage: %s uri dir [iters] [threads] [batch] [prof]\n", argv[0]); return 2; }
          int iters = argc > 3 ? atoi(argv[3]) : 5, threads = argc > 4 ? atoi(argv[4]) : 1, batch = argc > 5 ? atoi(argv[5]) : 0;
          int prof = argc > 6 && !strcmp(argv[6], "prof");
          struct remote_rpc_control_unsigned_module um = {CDSP_DOMAIN_ID, 1};
          remote_session_control(DSPRPC_CONTROL_UNSIGNED_MODULE, &um, sizeof(um));
          remote_handle64 h; int rc = tg_graph_open(argv[1], &h);
          if (rc) { printf("open failed %d\n", rc); return 1; }
          long nb, ni, nr;
          unsigned char *blob = rd(argv[2], "blob.bin", &nb), *in = rd(argv[2], "input.bin", &ni), *ref = rd(argv[2], "ref.bin", &nr);
          unsigned char* out = malloc(nr);
          double t0 = now_ms();
          for (long off = 0; off < nb || off == 0; off += CHUNK) {
            long n = nb - off < CHUNK ? nb - off : CHUNK;
            if ((rc = tg_graph_load(h, (int)off, (int)nb, blob + off, (int)n))) { printf("load at %ld failed %d\n", off, rc); return 1; }
            if (nb == 0) break;
          }
          printf("loaded %ld weight bytes in %.1f ms\n", nb, now_ms() - t0);
          /* the number of calls is not in the client: ask for more than any graph has and let the skel's bound check answer */
          int ncalls = 0;
          for (int lo = 1, hi = MAXCALLS; lo <= hi; ) {
            int mid = (lo + hi) / 2; unsigned long long t;
            if (tg_graph_run(h, mid, 0, threads, 0, NULL, 0, NULL, 0, &t, 1) == 0) ncalls = mid, lo = mid + 1; else hi = mid - 1;
          }
          printf("graph has %d calls\n", ncalls);
          memset(g_call_us, 0, sizeof g_call_us);
          t0 = now_ms();
          if ((rc = run_graph(h, ncalls, threads, batch, in, ni, out, nr, prof))) return 1;
          double first = now_ms() - t0;
          long bad = 0; for (long i = 0; i < nr; i++) bad += out[i] != ref[i];
          printf("first run %.2f ms, %ld/%ld output bytes differ from the reference: %s\n", first, bad, nr, bad ? "FAIL" : "bit-exact");
          if (prof) memset(g_call_us, 0, sizeof g_call_us);
          double best = 1e30, sum = 0;
          for (int it = 0; it < iters; it++) {
            t0 = now_ms();
            if ((rc = run_graph(h, ncalls, threads, batch, in, ni, out, nr, prof))) return 1;
            double ms = now_ms() - t0; sum += ms; if (ms < best) best = ms;
          }
          if (iters) printf("%d iters, %d threads: best %.2f ms, mean %.2f ms per inference (RPC-inclusive)\n", iters, threads, best, sum / iters);
          if (prof && iters) {
            unsigned long long tot = 0; for (int i = 0; i < ncalls; i++) tot += g_call_us[i];
            int top = getenv("PROF_TOP") ? atoi(getenv("PROF_TOP")) : 15;  /* PROF_TOP=N lists the N slowest calls */
            for (int k = 0; k < top; k++) {
              int m = -1; for (int i = 0; i < ncalls; i++) if (g_call_us[i] && (m < 0 || g_call_us[i] > g_call_us[m])) m = i;
              if (m < 0) break;
              printf("  call %4d %9.1f us %5.1f%%\n", m, (double)g_call_us[m] / iters, 100.0 * g_call_us[m] / tot);
              g_call_us[m] = 0;
            }
          }
          tg_graph_close(h);
          return bad != 0;
        }
      C
    end

    # dsp_graph_files/v65/tg_graph.idl: the FastRPC interface
    def self.emit_tg_graph_idl
      <<~'C'
        #include "AEEStdDef.idl"
        #include "remote.idl"
        interface tg_graph : remote_handle64 {
          // copy one chunk of blob.bin (the weights, `total` bytes) to `offset`; chunks arrive in order, the first allocates
          long load(in long offset, in long total, in sequence<uint8> chunk);
          // run graph calls [start, start+count) on `threads` hardware threads; start == 0 takes the inputs (input.bin), the batch
          // that ends the graph returns the output. times[0] = us for the batch, times[1+i] = us for call start+i (if room).
          // Recurrent state (graph.h G_NSTATE: an input fed by an output slice) is looped back on the DSP after every run. flags bit k
          // (k < 16): state input k is already on the DSP, so `input` leaves it out; bit 16+k: state output k's slice is left out of
          // `output`. Both packed without the skipped ranges. Bit 23 (any number of states): `input` begins with G_NSTATE bytes
          // (padded to 128), byte k bit 0 / bit 1 the same two facts for state k, and bits 0-22 are not read. Bits 24-30: run the
          // whole program that many more times, looping the state back each time.
          long run(in long start, in long count, in long threads, in long flags, in sequence<uint8> input,
                   rout sequence<uint8> output, rout sequence<uint64> times);
        };
      C
    end

    # dsp_graph_files/hmx_runtime.h: HMX power, VTCM and lock (programs with G_HMX)
    def self.emit_hmx_runtime_h
      <<~'C'
        /* HMX runtime setup for an unsigned FastRPC skel on V69 -- kept apart from the kernels (hmx_block.h).
         *
         *   hmx_rt_power();                                   // once per session: HVX + HMX power, DCVS turbo
         *   hmx_rt_t rt; hmx_rt_acquire(&rt, bytes);          // VTCM + HMX context (one per PD: a second HMX
         *                                                     //   acquire in the same PD returns ctx 0)
         *   // on the thread that issues HMX ops (a QuRT worker with >= 64 KB stack, not the FastRPC thread):
         *   hmx_rt_lock(&rt);  ... hmx_blk_* on rt.vtcm ...  hmx_rt_unlock(&rt);
         *   hmx_rt_release(&rt);
         *
         * HAP_power_set_HMX is mandatory: without it the first HMX tile op hung the cDSP until the phone was
         * rebooted (scripts/android/hmx_probe, PRs #1890 / #1905). */
        #ifndef HMX_RUNTIME_H
        #define HMX_RUNTIME_H
        #include "HAP_compute_res.h"
        #include "HAP_power.h"
        #include "qurt.h"

        typedef struct {
          unsigned int ctx;
          unsigned char* vtcm;
          unsigned int vtcm_bytes;
        } hmx_rt_t;

        static inline int hmx_rt_power(void* client_ctx, int turbo) {
          HAP_power_request_t r = {0};
          r.type = HAP_power_set_HVX;
          r.hvx.power_up = 1;
          int rc = HAP_power_set(client_ctx, &r);
          HAP_power_request_t d = {0};
          d.type = HAP_power_set_DCVS_v2;
          d.dcvs_v2.dcvs_enable = 0;
          d.dcvs_v2.set_dcvs_params = 1;
          d.dcvs_v2.dcvs_option = HAP_DCVS_V2_PERFORMANCE_MODE;
          if (turbo) {
            d.dcvs_v2.dcvs_params.target_corner = HAP_DCVS_VCORNER_TURBO;
            d.dcvs_v2.dcvs_params.min_corner = HAP_DCVS_VCORNER_TURBO;
            d.dcvs_v2.dcvs_params.max_corner = HAP_DCVS_VCORNER_TURBO;
          }
          rc |= HAP_power_set(client_ctx, &d);
          HAP_power_request_t x = {0};
          x.type = HAP_power_set_HMX;
          x.hmx.power_up = 1;
          return rc | HAP_power_set(client_ctx, &x);
        }

        /* bytes: VTCM size (rounded up to 64 KB); returns 0 on success */
        static inline int hmx_rt_acquire(hmx_rt_t* rt, unsigned int bytes) {
          compute_res_attr_t attr;
          HAP_compute_res_attr_init(&attr);
          HAP_compute_res_attr_set_vtcm_param_v2(&attr, (bytes + 0xFFFF) & ~0xFFFFu, 0, 0);
          HAP_compute_res_attr_set_hmx_param(&attr, 1);
          rt->ctx = HAP_compute_res_acquire(&attr, 100000);
          if (!rt->ctx) return -1;
          void* p = 0;
          HAP_compute_res_attr_get_vtcm_ptr_v2(&attr, &p, &rt->vtcm_bytes);
          rt->vtcm = (unsigned char*)p;
          return p ? 0 : -1;
        }
        static inline int hmx_rt_lock(hmx_rt_t* rt) {
          int rc = qurt_hvx_lock(QURT_HVX_MODE_128B);
          return rc ? rc : HAP_compute_res_hmx_lock(rt->ctx);
        }
        static inline void hmx_rt_unlock(hmx_rt_t* rt) {
          HAP_compute_res_hmx_unlock(rt->ctx);
          qurt_hvx_unlock();
        }
        static inline void hmx_rt_release(hmx_rt_t* rt) { HAP_compute_res_release(rt->ctx); }
        #endif
      C
    end
  end
end
