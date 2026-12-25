// The memory lowering of scripts/pathb-ptx-emit.rb (class Fn's rval branches load, load.v, bitcast, offset and index,
// and the stmt branches store and store.v). Each function is the Ruby's branch, with the same order of fresh registers
// and emitted lines, so the PTX text is the same.
#include <algorithm>
#include "lower_arith.hpp"

namespace {

// x[i] of a list, or a static empty atom when out of range (the Ruby's nil, which the callers never reach).
const Node &at(const Node &x, size_t i) {
  static const Node none;
  if (x.kind != Node::List || i >= x.items.size()) return none;
  return x.items[i];
}

}  // namespace

std::string FnCtx::shared_access(const std::string &areg) {
  if (!shared_regs.count(areg)) return "";
  if (auto tw = shared_twin.find(areg); tw != shared_twin.end()) return "[" + tw->second + "]";
  // the generic address converted back: ptxas folds the pair with the cvta.shared that made it
  std::string s = fresh("rd");
  emit("cvta.to.shared.u64 " + s + ", " + areg + ";");
  return "[" + s + "]";
}

std::string FnCtx::local_access(const std::string &areg) {
  auto it = local_regs.find(areg);
  return it == local_regs.end() ? "" : "[" + it->second + "]";
}

std::string FnCtx::space_of(const std::string &areg, std::string &at) {
  if (std::string sh = shared_access(areg); !sh.empty()) {
    at = sh;
    return ".shared";
  }
  if (std::string lo = local_access(areg); !lo.empty()) {
    at = lo;
    return ".local";
  }
  if (global_regs.count(areg)) {
    // cvta.to.global of a generic address is the same bits: ptxas drops it
    std::string g = fresh("rd");
    emit("cvta.to.global.u64 " + g + ", " + areg + ";");
    at = "[" + g + "]";
    return ".global";
  }
  at = "[" + areg + "]";
  return "";
}

std::string FnCtx::load_space_of(const std::string &areg, std::string &at) {
  std::string sp = space_of(areg, at);
  return sp == ".global" && nc_regs.count(areg) ? ".global.nc" : sp;
}

const RegInfo *FnCtx::promoted_slot(const Node &addr) const {
  if (!(addr.kind == Node::Sym && addr.sig == '$')) return nullptr;
  auto it = promoted.find(addr.text);
  return it == promoted.end() ? nullptr : &it->second;
}

// The move that copies a value of type ty between two registers. A narrow integer's register holds its canonical 32-bit
// value, so it moves as 32 bits.
static std::string field_mov(const Ty &ty) { return reg_class(ty) == "r" ? "mov.u32" : "mov." + ptx_type(ty); }
// The move between a register of type ty and a promoted slot's of type slot: as bits when they are of two kinds.
static std::string slot_mov(const Ty &ty, const Ty &slot) {
  return reg_class(ty) == reg_class(slot) ? field_mov(ty) : type_size(ty) == 8 ? "mov.b64" : "mov.b32";
}

std::string FnCtx::token_value(const Node &x) const {
  if (x.kind == Node::Sym && x.sig == '$')
    return sra_slots.count(x.text) ? "@" + std::to_string(sra_scope) + ":" + x.text + "+0" : "";
  if (x.kind == Node::Atom) {
    auto it = regs.find(x.text);
    if (it != regs.end() && !it->second.ptx.empty() && it->second.ptx[0] == '@') return it->second.ptx;
  }
  return "";
}

std::string FnCtx::token_rhs(const Node &v) const {
  if (v.kind == Node::Atom) return token_value(v);  // a copy of an alias register (a returned reference)
  if (v.kind != Node::List || v.items.empty() || v.items[0].kind != Node::Atom) return "";
  const std::string &h = v.items[0].text;
  if (h == "bitcast" && v.items.size() == 3) return token_value(v.items[2]);
  if (h == "offset" && v.items.size() == 3) {
    std::string base = token_value(v.items[1]);
    if (base.empty()) return "";
    size_t plus = base.rfind('+');
    long long off = std::stoll(base.substr(plus + 1)) + static_cast<long long>(as_int(&v.items[2]));
    return base.substr(0, plus + 1) + std::to_string(off);
  }
  if (h == "index" && v.items.size() == 4) {
    // an element of an object at a constant index: a literal, or a counter of an unrolled copy
    std::string base = token_value(v.items[1]);
    if (base.empty()) return "";
    i128 k = 0;
    if (!literal_int(&v.items[2], &k)) {
      if (v.items[2].kind != Node::Atom || !regs.count(v.items[2].text)) return "";
      auto c = const_regs.find(regs.at(v.items[2].text).ptx);
      if (c == const_regs.end()) return "";
      k = c->second;
    }
    size_t plus = base.rfind('+');
    long long off = std::stoll(base.substr(plus + 1)) + static_cast<long long>(k) * static_cast<long long>(as_int(&v.items[3]));
    return base.substr(0, plus + 1) + std::to_string(off);
  }
  if (h == "load" && v.items.size() == 3 && v.items[2].kind == Node::Sym && v.items[2].sig == '$' &&
      carrier_slots.count(v.items[2].text)) {
    auto it = carrier_val.find(v.items[2].text);
    if (it == carrier_val.end()) throw BadIR("pointer slot " + v.items[2].text + " is loaded before it is stored");
    // where the paths here do not agree on the token, every store so far must be of the same one (scan_aliases checked it)
    if (auto k = slot_consts.find(v.items[2].text); k == slot_consts.end() || k->second.second != kCarrierSize)
      if (auto all = carrier_vals.find(v.items[2].text); all != carrier_vals.end() && all->second.size() > 1)
        throw BadIR("pointer slot " + v.items[2].text + " holds one of several addresses");
    return it->second;
  }
  return "";
}

const RegInfo *FnCtx::sra_field(const Node &addr, const Ty &ty) const {
  std::string t = token_value(addr);
  if (t.empty()) return nullptr;
  size_t plus = t.rfind('+');
  std::string key = t.substr(0, plus) + "|" + t.substr(plus + 1) + "|" + ptx_type(ty);
  auto it = sra_fields.find(key);
  if (it == sra_fields.end()) throw BadIR("access through " + t + " has no field register (" + ptx_type(ty) + ")");
  return &it->second;
}

// An integer zero store through an alias of a struct slot with no field of its type at its offset (the zero fill of an
// aggregate initializer): every field register inside the stored bytes is set to zero (plan_struct_slots checked that
// none crosses them). Returns the first field set, or null when this is not such a store.
const RegInfo *FnCtx::sra_zero_store(const Node &addr, const Ty &ty, const Node &val) {
  i128 zv = 1;
  if (ty.kind != "int" || ty.is_bool || !literal_int(&val, &zv) || zv != 0) return nullptr;
  std::string t = token_value(addr);
  if (t.empty()) return nullptr;
  size_t plus = t.rfind('+');
  const std::string base = t.substr(0, plus);
  const long long off = std::stoll(t.substr(plus + 1));
  if (sra_fields.count(base + "|" + std::to_string(off) + "|" + ptx_type(ty))) return nullptr;  // a field of its own
  return sra_zero_range(t, type_size(ty));
}

// Every field register of a struct slot in registers inside the n bytes at the token's address is set to zero (a zero
// store, or the memset of an object before its constructor runs). Returns the first field set, or an empty one.
const RegInfo *FnCtx::sra_zero_range(const std::string &t, long long n) {
  size_t plus = t.rfind('+');
  const std::string base = t.substr(0, plus);
  const long long off = std::stoll(t.substr(plus + 1));
  const RegInfo *first = nullptr;
  const std::string prefix = base + "|";
  for (auto it = sra_fields.lower_bound(prefix); it != sra_fields.end() && it->first.compare(0, prefix.size(), prefix) == 0; ++it) {
    const std::string rest = it->first.substr(prefix.size());
    // a pair of halves is set by its halves' keys
    if (!it->second.ptx.empty() && it->second.ptx[0] == '{') continue;
    const long long fo = std::stoll(rest.substr(0, rest.find('|')));
    if (fo < off || fo + type_size(it->second.ty) > off + n) continue;
    const Ty &fty = it->second.ty;
    if (rest.size() > 4 && rest.compare(rest.size() - 4, 4, "|h16") == 0) {
      emit("mov.b16 " + it->second.ptx + ", 0;");
      if (!first) first = &it->second;
      continue;
    }
    emit((reg_class(fty) == "r" ? std::string("mov.u32") : "mov." + ptx_type(fty)) + " " + it->second.ptx + ", " +
         (fty.kind == "float" ? (fty.size == 4 ? std::string("0f00000000") : std::string("0d0000000000000000")) : std::string("0")) + ";");
    if (!first) first = &it->second;
  }
  static const RegInfo none{"", Ty{"int", 4, false, false}};
  return first ? first : &none;
}

const RegInfo *FnCtx::sra_half(const std::string &tok, long long off) const {
  size_t plus = tok.rfind('+');
  if (plus == std::string::npos) return nullptr;
  auto it = sra_fields.find(tok.substr(0, plus) + "|" + std::to_string(std::stoll(tok.substr(plus + 1)) + off) + "|h16");
  return it == sra_fields.end() ? nullptr : &it->second;
}

std::string FnCtx::field_get32(const RegInfo &f) {
  if (f.ptx.empty() || f.ptx[0] != '{') return f.ptx;
  std::string t = fresh("r");
  emit("mov.b32 " + t + ", " + f.ptx + ";");
  return t;
}

void FnCtx::field_put32(const RegInfo &f, const std::string &v) {
  emit("mov.b32 " + f.ptx + ", " + v + ";");
}

const RegInfo *FnCtx::sra_word(const std::string &tok, long long off, long long w) const {
  size_t plus = tok.rfind('+');
  const std::string key = tok.substr(0, plus) + "|" + std::to_string(std::stoll(tok.substr(plus + 1)) + off) + "|";
  for (const char *ty : {"f32", "s32", "u32"}) {
    auto it = sra_fields.find(key + ty);
    if (it != sra_fields.end() && type_size(it->second.ty) == w) return &it->second;
  }
  throw BadIR("copy through " + tok + " has no " + std::to_string(w) + "-byte field register at " + std::to_string(off));
}

bool FnCtx::memory(const std::string &h, const Node &x, const std::string &dest, const Ty &dty) {
  const Ty ptr{"ptr", -1, false, false};
  if (h == "load") {
    Ty ty = parse_type(&at(x, 1));
    expect(dty, ty);
    if (at(x, 2).kind == Node::Sym && at(x, 2).sig == '$' && const_slots.count(at(x, 2).text)) {
      emit("mov." + ptx_type(ty) + " " + dest + ", " + imm(ty, const_slots.at(at(x, 2).text)) + ";");
      const_regs[dest] = const_slots.at(at(x, 2).text);
      return true;
    }
    if (at(x, 2).kind == Node::Sym && at(x, 2).sig == '$' && ty.kind == "int" && !ty.is_bool) {
      // the constant the last store put in the slot on this path
      auto k = slot_consts.find(at(x, 2).text);
      if (k != slot_consts.end() && k->second.second == type_size(ty)) {
        const long long v = norm_int(k->second.first, ty);  // the bits as the load's type reads them
        emit("mov." + ptx_type(ty) + " " + dest + ", " + imm(ty, v) + ";");
        const_regs[dest] = v;
        return true;
      }
    }
    if (ty.kind == "int" && type_size(ty) == 2) {
      // a 2-byte field's 16-bit register, extended as the type says (the canonical value)
      if (const std::string t = token_value(at(x, 2)); !t.empty())
        if (const RegInfo *c = sra_half(t, 0)) {
          emit(std::string(ty.is_signed ? "cvt.s32.s16 " : "cvt.u32.u16 ") + dest + ", " + c->ptx + ";");
          return true;
        }
    }
    if (const RegInfo *f = sra_field(at(x, 2), ty)) {
      // (a pair of halves is packed)
      emit((f->ptx[0] == '{' ? std::string("mov.b32") : field_mov(ty)) + " " + dest + ", " + f->ptx + ";");
      return true;
    }
    if (const RegInfo *p = promoted_slot(at(x, 2))) {
      if (ty.kind == "int" && ty.is_bool) emit("setp.ne.u32 " + dest + ", " + p->ptx + ", 0;");
      else emit(slot_mov(ty, p->ty) + " " + dest + ", " + p->ptx + ";");
      if (ty.kind == "int" && !ty.is_bool && p->ty.kind == "int" && !p->ty.is_bool && ty.size == p->ty.size && ty.is_signed == p->ty.is_signed)
        canonical_ = dest;   // (the slot's register holds canonical values: store_stmt, asm_stmt)
      if (const Lin *a = lin_get(p->ptx)) lin_set(dest, *a);
      // a pointer read from its slot is the slot's register while no store changes it (the store gives the register
      // its next generation): an address part made from it inside an if is the same in the next if and can move up
      // before them (hoist_part), where a copy made in the branch could not
      else if (g_hoist_parts && ty.kind == "ptr") lin_set(dest, Lin{p->ptx, {}, 0});
      return true;
    }
    Operand addr = operand(at(x, 2));
    if (auto pa = param_addr.find(reg_of(addr.text, addr.ty)); pa != param_addr.end()) {
      // a byval kernel parameter read in place: the bytes are in the parameter space
      const std::string at_ = "[" + pa->second.first + "+" + std::to_string(pa->second.second) + "]";
      if (ty.kind == "int" && ty.is_bool) {
        std::string b = fresh("r");
        emit("ld.param.u8 " + b + ", " + at_ + ";");
        emit("setp.ne.u32 " + dest + ", " + b + ", 0;");
      } else {
        emit("ld.param." + mem_type(ty) + " " + dest + ", " + at_ + ";");
      }
      return true;
    }
    if (g_local_trace && frame_origin.count(reg_of(addr.text, addr.ty))) emit("// frame " + frame_origin[reg_of(addr.text, addr.ty)] + " load");
    if (ty.kind == "int" && ty.is_bool) {
      std::string b = fresh("r");
      emit("ld.u8 " + b + ", [" + reg_of(addr.text, addr.ty) + "];");
      emit("setp.ne.u32 " + dest + ", " + b + ", 0;");
    } else {
      std::string areg = reg_of(addr.text, addr.ty);
      if (g_local_trace && frame_origin.count(areg)) emit("// frame " + frame_origin[areg] + " load");
      std::string at_;
      const std::string sp_ = load_space_of(areg, at_);
      emit("ld" + sp_ + "." + mem_type(ty) + " " + dest + ", " + at_ + ";");
    }
    return true;
  }
  if (h == "load.v") {
    // (load.v TYPE PTR): a volatile load of a 4- or 8-byte integer or a float (the mirror of store.v)
    Ty ty = parse_type(&at(x, 1));
    if (!((ty.kind == "int" && !ty.is_bool && (ty.size == 4 || ty.size == 8)) || ty.kind == "float"))
      throw Refused("volatile load of " + ty.kind);
    expect(dty, ty);
    Operand addr = operand(at(x, 2));
    emit("ld.volatile." + mem_type(ty) + " " + dest + ", [" + reg_of(addr.text, addr.ty) + "];");
    return true;
  }
  if (h == "bitcast") {
    Ty ty = parse_type(&at(x, 1));
    expect(dty, ty);
    if (!(ty.kind == "ptr" && dty.kind == "ptr")) throw Refused("bitcast to a non-pointer");
    Operand v = operand(at(x, 2));
    if (v.ty.kind != "ptr") throw Refused("bitcast of a non-pointer");
    emit("mov.u64 " + dest + ", " + reg_of(v.text, v.ty) + ";");
    if (auto pa = param_addr.find(reg_of(v.text, v.ty)); pa != param_addr.end()) param_addr[dest] = pa->second;
    if (shared_regs.count(reg_of(v.text, v.ty))) shared_regs.insert(dest);
    if (auto tw = shared_twin.find(reg_of(v.text, v.ty)); tw != shared_twin.end()) shared_twin[dest] = tw->second;
    if (global_regs.count(reg_of(v.text, v.ty))) global_regs.insert(dest);
    if (nc_regs.count(reg_of(v.text, v.ty))) nc_regs.insert(dest);
    if (auto lt = local_regs.find(reg_of(v.text, v.ty)); lt != local_regs.end()) local_regs[dest] = lt->second;
    return true;
  }
  if (h == "offset") {
    // (offset ADDR N): the address of a field, N bytes past ADDR (pathb-stage2 section 5)
    expect(dty, ptr);
    Operand base = operand(at(x, 1));
    i128 n = as_int(&at(x, 2));
    if (base.ty.kind != "ptr") throw Refused("offset of a non-pointer");
    std::string breg0 = reg_of(base.text, base.ty);
    emit("add.s64 " + dest + ", " + breg0 + ", " + i128_text(n) + ";");
    if (g_local_trace && frame_origin.count(breg0)) frame_origin[dest] = frame_origin[breg0];
    if (auto pa = param_addr.find(breg0); pa != param_addr.end())
      param_addr[dest] = {pa->second.first, pa->second.second + static_cast<long long>(n)};
    if (shared_regs.count(breg0)) shared_regs.insert(dest);
    if (auto tw = shared_twin.find(breg0); tw != shared_twin.end()) {
      std::string t = fresh("r");
      emit("add.s32 " + t + ", " + tw->second + ", " + std::to_string(static_cast<int>(static_cast<long long>(n))) + ";");
      shared_twin[dest] = t;
    }
    if (global_regs.count(breg0)) global_regs.insert(dest);
    if (nc_regs.count(breg0)) nc_regs.insert(dest);
    if (auto lt = local_regs.find(breg0); lt != local_regs.end()) {
      std::string tl = fresh("rd");
      emit("add.s64 " + tl + ", " + lt->second + ", " + i128_text(n) + ";");
      local_regs[dest] = tl;
    }
    return true;
  }
  if (h == "index") {
    expect(dty, ptr);
    Operand base = operand(at(x, 1));
    std::string breg = reg_of(base.text, base.ty);
    Operand idx = operand(at(x, 2));
    std::string ireg = reg_of(idx.text, idx.ty);
    if (idx.ty.kind == "int" && idx.ty.is_bool) {  // a bool index (`digits[last]`): 0 or 1
      const std::string b = fresh("r");
      emit("selp.u32 " + b + ", 1, 0, " + ireg + ";");
      ireg = b;
      idx.ty = Ty{"int", 4, true, false};
    }
    i128 size = as_int(&at(x, 3));
    if (auto pa = param_addr.find(breg); pa != param_addr.end()) {
      // an element of an array in a byval kernel parameter read in place: its address in the parameter space
      const std::pair<std::string, long long> base_at = pa->second;
      const std::string b = fresh("rd"), off = fresh("rd"), t = fresh("rd");
      emit("mov.b64 " + b + ", " + base_at.first + ";");
      emit(std::string(reg_class(idx.ty) == "r" ? "mul.wide.s32 " : "mul.lo.s64 ") + off + ", " + ireg + ", " + i128_text(size) + ";");
      emit("add.s64 " + t + ", " + b + ", " + off + ";");
      param_addr[dest] = {t, base_at.second};
      emit("mov.b64 " + dest + ", " + t + ";");   // (a cast of it copies the register)
      return true;
    }
    // The base and the index as sums (add_regs, Lin: emit_fn's value_facts), when either is known as one: the address is
    // the base's W plus the index's W times the size, then each term M * S (mad.wide.s32), then the constants, where
    // ptxas makes them the load's immediate offset. The terms that vary between unrolled copies (x * n's K * n) go last,
    // the others in the order their registers were made (one made earlier, a value from before a loop, first), so
    // that ptxas shares the leading parts among the copies and hoists the invariant ones. The address is the same
    // (modulo 2^64): only the order of the sums differs, and each part is the exact value of the source's.
    Lin lb{breg, {}, 0}, li;
    bool fb = false, fi = false;
    if (const Lin *pb = base.ty.kind == "ptr" && !param_addr.count(breg) ? lin_get(breg) : nullptr) {
      lb = *pb;
      fb = true;
    }
    if (const Lin *a = idx.ty.kind == "int" ? lin_get(ireg) : nullptr) {
      li = *a;
      fi = true;
    } else if (reg_class(idx.ty) == "r") {
      li = Lin{"", {{ireg, 1, false}}, 0};
    } else {
      li = Lin{ireg, {}, 0};
    }
    const long long z = static_cast<long long>(size);
    auto small = [](long long v, int bits) { return v > -(1LL << bits) && v < (1LL << bits); };
    bool lin = (fb || fi) && small(z, 20) && !lb.w.empty() && small(li.k, 40);
    Lin all{lb.w, {}, lb.k + li.k * z};
    if (lin) {
      for (const LinTerm &t : li.t) {
        if (!small(t.m, 31) || !small(t.m * z, 31)) lin = false;
        lin_add(all, t.s, t.m * z, t.varies);
      }
      for (const LinTerm &t : lb.t) lin_add(all, t.s, t.m, t.varies);
      std::vector<LinTerm> kept;
      for (const LinTerm &t : all.t) {
        if (!small(t.m, 31)) lin = false;
        if (t.m != 0 || t.varies) kept.push_back(t);
      }
      all.t = kept;
      if (all.t.size() > kLinTerms + 1 || !small(all.k, 40)) lin = false;
    }
    if (lin) {
      auto num = [](const std::string &r) {
        size_t i = r.size();
        while (i > 0 && r[i - 1] >= '0' && r[i - 1] <= '9') i--;
        return i < r.size() ? std::stoll(r.substr(i)) : 0LL;
      };
      std::stable_sort(all.t.begin(), all.t.end(), [&](const LinTerm &a, const LinTerm &b) {
        if (a.varies != b.varies) return !a.varies;
        return num(a.s) < num(b.s);
      });
      if (!li.w.empty()) {
        std::string t = li.w;
        if (z != 1)
          t = memo_wide("mul64|" + gname(li.w) + "|" + std::to_string(z), [&] {
            std::string r = fresh("rd");
            emit("mul.lo.s64 " + r + ", " + li.w + ", " + std::to_string(z) + ";");
            return r;
          }, {li.w});
        const std::string w0 = all.w;
        all.w = memo_wide("add64|" + gname(w0) + "|" + gname(t), [&] {
          std::string r = fresh("rd");
          emit("add.s64 " + r + ", " + w0 + ", " + t + ";");
          return r;
        }, {w0, t});
      }
      // each term as mul.wide.s32 and add.s64, which ptxas makes one IMAD.WIDE (it splits a mad.wide.s32 by a power of
      // two into a shift, an IMAD.HI and a 64-bit add); the same part of an earlier address is reused (wide_memo). A term
      // that varies between unrolled copies, after the same terms before it, is the previous copy's address plus the
      // difference (row_steps): one 64-bit add of the sign-extended S a row, as nvcc's code steps flash_attn_ext_vec's K
      // rows by nb11.
      std::string cur = all.w;
      for (const LinTerm &t : all.t) {
        if (t.varies) {
          const std::string rk = gname(cur) + "|" + gname(t.s);
          auto rs = row_steps.find(rk);
          std::string r = cur;
          if (rs != row_steps.end() && t.m != rs->second.first) {
            // the previous copy's address plus (M - M') * S, a 64-bit register computed once
            const long long d = t.m - rs->second.first;
            const std::string step = d == 1 ? wide_of(t.s) : memo_wide("step|" + gname(t.s) + "|" + std::to_string(d), [&] {
              std::string q = fresh("rd");
              emit("mul.wide.s32 " + q + ", " + t.s + ", " + std::to_string(d) + ";");
              return q;
            }, {t.s});
            r = fresh("rd");
            emit("add.s64 " + r + ", " + rs->second.second + ", " + step + ";");
          } else if (rs != row_steps.end()) {
            r = rs->second.second;
          } else if (t.m != 0) {
            std::string p = fresh("rd");
            r = fresh("rd");
            emit("mul.wide.s32 " + p + ", " + t.s + ", " + std::to_string(t.m) + ";");
            emit("add.s64 " + r + ", " + cur + ", " + p + ";");
          }
          row_steps[rk] = {t.m, r};
          cur = r;
          continue;
        }
        const std::string c0 = cur;
        cur = memo_wide("term|" + gname(c0) + "|" + gname(t.s) + "|" + std::to_string(t.m), [&] {
          std::string p = fresh("rd"), r = fresh("rd");
          emit("mul.wide.s32 " + p + ", " + t.s + ", " + std::to_string(t.m) + ";");
          emit("add.s64 " + r + ", " + c0 + ", " + p + ";");
          return r;
        }, {c0, t.s});
      }
      if (all.k != 0) emit("add.s64 " + dest + ", " + cur + ", " + std::to_string(all.k) + ";");
      else emit("mov.u64 " + dest + ", " + cur + ";");
      lin_set(dest, all);
    } else {
      std::string off = fresh("rd");
      std::string b64 = breg;
      i128 bk = 0;
      if (fb && lb.t.empty() && !lb.w.empty()) {
        // the base is a pointer plus a constant: the element is taken from the pointer, the constant added last
        b64 = lb.w;
        bk = lb.k;
      }
      auto sum = [&](const std::string &o, i128 k) {
        if (k == 0) {
          emit("add.s64 " + dest + ", " + b64 + ", " + o + ";");
          return;
        }
        std::string at_ = fresh("rd");
        emit("add.s64 " + at_ + ", " + b64 + ", " + o + ";");
        emit("add.s64 " + dest + ", " + at_ + ", " + i128_text(k) + ";");
      };
      if (reg_class(idx.ty) == "r") {
        emit("mul.wide.s32 " + off + ", " + ireg + ", " + i128_text(size) + ";");
        sum(off, bk);
      } else {
        emit("mul.lo.s64 " + off + ", " + ireg + ", " + i128_text(size) + ";");
        sum(off, bk);
      }
    }
    if (g_local_trace && frame_origin.count(breg)) frame_origin[dest] = frame_origin[breg];
    if (shared_regs.count(breg)) shared_regs.insert(dest);
    if (auto tw = shared_twin.find(breg); tw != shared_twin.end()) {
      // the element's shared-state address: the index times the size, in 32 bits (a shared address is below 2^32)
      const std::string sz = std::to_string(static_cast<int>(static_cast<long long>(size)));
      std::string t = fresh("r");
      bool sum32 = fi && li.w.empty() && !li.t.empty() && small(li.k * z, 31);
      for (const LinTerm &lt : li.t) sum32 = sum32 && small(lt.m * z, 31);
      if (sum32) {
        // the index's sum: its terms, then its constant (a 32-bit sum: the shared address is below 2^32)
        std::string cur = tw->second;
        for (const LinTerm &lt : li.t) {
          std::string u = fresh("r");
          emit("mad.lo.s32 " + u + ", " + lt.s + ", " + std::to_string(lt.m * z) + ", " + cur + ";");
          cur = u;
        }
        emit("add.s32 " + t + ", " + cur + ", " + std::to_string(static_cast<int>(li.k * z)) + ";");
      } else if (reg_class(idx.ty) == "r") {
        emit("mad.lo.s32 " + t + ", " + ireg + ", " + sz + ", " + tw->second + ";");
      } else {
        std::string i32 = fresh("r");
        emit("cvt.u32.u64 " + i32 + ", " + ireg + ";");
        emit("mad.lo.s32 " + t + ", " + i32 + ", " + sz + ", " + tw->second + ";");
      }
      shared_twin[dest] = t;
    }
    if (global_regs.count(breg)) global_regs.insert(dest);
    if (nc_regs.count(breg)) nc_regs.insert(dest);
    if (auto lt = local_regs.find(breg); lt != local_regs.end()) {
      // the same element of the local address: dest - breg is the byte offset the lines above computed
      std::string d = fresh("rd"), tl = fresh("rd");
      emit("sub.s64 " + d + ", " + dest + ", " + breg + ";");
      emit("add.s64 " + tl + ", " + lt->second + ", " + d + ";");
      local_regs[dest] = tl;
    }
    return true;
  }
  if (h == "pdiff") {
    // (pdiff A B SIZE): (A - B) / SIZE, the difference of two pointers in elements of SIZE bytes (a constant, as for
    // index); the result is the 8-byte pointer difference type
    if (!(dty.kind == "int" && type_size(dty) == 8)) throw Refused("pdiff of type " + dty.kind);
    Operand a = operand(at(x, 1)), b = operand(at(x, 2));
    if (a.ty.kind != "ptr" || b.ty.kind != "ptr") throw Refused("pdiff of a non-pointer");
    i128 size = as_int(&at(x, 3));
    if (size <= 0) throw Refused("pdiff with element size " + i128_text(size));
    if (size == 1) {
      emit("sub.s64 " + dest + ", " + reg_of(a.text, a.ty) + ", " + reg_of(b.text, b.ty) + ";");
    } else {
      std::string d = fresh("rd");
      emit("sub.s64 " + d + ", " + reg_of(a.text, a.ty) + ", " + reg_of(b.text, b.ty) + ";");
      emit("div.s64 " + dest + ", " + d + ", " + i128_text(size) + ";");
    }
    return true;
  }
  return false;
}

bool FnCtx::store_stmt(const std::string &h, const Node &s) {
  if (h == "store") {
    Ty ty = parse_type(&at(s, 1));
    if (at(s, 2).kind == Node::Sym && at(s, 2).sig == '$' && carrier_slots.count(at(s, 2).text)) {
      std::string v = token_value(at(s, 3));
      if (v.empty()) throw Refused("a pointer slot holds an address that is not an alias");
      carrier_val[at(s, 2).text] = v;
      carrier_vals[at(s, 2).text].insert(v);
      slot_consts[at(s, 2).text] = {static_cast<long long>(std::hash<std::string>{}(v)), kCarrierSize};
      return true;
    }
    if (ty.kind == "int" && type_size(ty) == 2) {
      // a 2-byte field's 16-bit register: the value's low bits
      if (const std::string t = token_value(at(s, 2)); !t.empty())
        if (const RegInfo *c = sra_half(t, 0)) {
          Operand val = operand(at(s, 3));
          expect(ty, val.ty);
          emit("cvt.u16.u32 " + c->ptx + ", " + reg_of(val.text, ty) + ";");
          return true;
        }
    }
    if (const RegInfo *f = sra_zero_store(at(s, 2), ty, at(s, 3))) {
      (void)f;
      return true;
    }
    if (const RegInfo *f = sra_field(at(s, 2), ty)) {
      Operand val = operand(at(s, 3));
      expect(ty, val.ty);
      // (a pair of halves is unpacked)
      emit((f->ptx[0] == '{' ? std::string("mov.b32") : field_mov(ty)) + " " + f->ptx + ", " + reg_of(val.text, ty) + ";");
      return true;
    }
    if (const RegInfo *p = promoted_slot(at(s, 2))) {
      slot_stores[p->ptx]++;
      // a new value: the facts and parts made from the old one no longer hold (with --hoist-parts a load's fact names the
      // slot's register)
      if (g_hoist_parts) reg_gen[p->ptx]++;
      Operand val = operand(at(s, 3));
      expect(ty, val.ty);
      if (ty.kind == "int" && ty.is_bool) emit("selp.u32 " + p->ptx + ", 1, 0, " + val.text + ";");
      else emit(slot_mov(ty, p->ty) + " " + p->ptx + ", " + reg_of(val.text, ty) + ";");
      // the slot holds what the value is (a value plus a constant: an inlined callee's index parameter)
      if (const Lin *a = val.text[0] == '%' ? lin_get(reg_of(val.text, ty)) : nullptr) {
        lin_set(p->ptx, *a);
        add_slot_regs.insert(p->ptx);
      } else {
        add_regs.erase(p->ptx);
      }
      return true;
    }
    Operand addr = operand(at(s, 2));
    Operand val = operand(at(s, 3));
    if (ty.kind == "int" && ty.is_bool) {
      // a bool is one byte in memory, 0 or 1 (the IR's bool layout); the value is a predicate here
      expect(ty, val.ty);
      std::string b = fresh("r");
      emit("selp.u32 " + b + ", 1, 0, " + val.text + ";");
      emit("st.u8 [" + reg_of(addr.text, addr.ty) + "], " + b + ";");
    } else {
      std::string areg = reg_of(addr.text, addr.ty);
      if (g_local_trace && frame_origin.count(areg)) emit("// frame " + frame_origin[areg] + " store");
      std::string at_;
      const std::string sp_ = space_of(areg, at_);
      emit("st" + sp_ + "." + mem_type(ty) + " " + at_ + ", " + reg_of(val.text, ty) + ";");
    }
    return true;
  }
  if (h == "store.v") {
    // (store.v TYPE PTR VALUE): a volatile store of a 4- or 8-byte integer or a float, through a generic pointer
    Ty ty = parse_type(&at(s, 1));
    if (!((ty.kind == "int" && !ty.is_bool && (ty.size == 4 || ty.size == 8)) || ty.kind == "float"))
      throw Refused("volatile store of " + ty.kind);
    Operand addr = operand(at(s, 2));
    Operand val = operand(at(s, 3));
    expect(ty, val.ty);
    std::string areg = reg_of(addr.text, addr.ty);
    emit("st.volatile." + mem_type(ty) + " [" + areg + "], " + reg_of(val.text, ty) + ";");
    return true;
  }
  return false;
}
