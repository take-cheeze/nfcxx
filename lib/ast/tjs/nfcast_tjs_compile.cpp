// nfcast-tjs compiler (M3): AST -> simple IR.
#include "nfcast_tjs_compile.hpp"
#include "nfcast_tjs_parse.hpp"

#include <cstdio>
#include <string>

namespace nfcast {
namespace tjs {

static void compile_node(Code& c, Node* n);
static void compile_stmt(Code& c, Node* n);
static void compile_expr(Code& c, Node* n);

static void emit(Code& c, Op op, int line) {
  Instr i; i.op = op; i.line = line; c.ins.push_back(i);
}
static void emit(Code& c, Op op, const std::string& s, int line) {
  Instr i; i.op = op; i.s = s; i.line = line; c.ins.push_back(i);
}
static void emit(Code& c, Op op, std::int64_t iv, int line) {
  Instr i; i.op = op; i.iv = iv; i.line = line; c.ins.push_back(i);
}

static void compile_expr(Code& c, Node* n) {
  if (!n) { emit(c, OP_PUSH_CONST, 0); return; } // push nil-ish
  switch (n->k) {
    case N_LITERAL: {
      Instr i; i.op = OP_PUSH_CONST; i.s = n->strval; i.line = n->line;
      if (n->is_int) { i.iv = n->iv; i.is_int = true; }
      else { i.fv = n->fv; i.is_int = false; }
      c.ins.push_back(i);
      break;
    }
    case N_REF: {
      emit(c, OP_PUSH_VAR, n->s, n->line);
      break;
    }
    case N_THIS: {
      emit(c, OP_PUSH_VAR, "this", n->line);
      break;
    }
    case N_BINOP: {
      compile_expr(c, n->a.size() > 0 ? n->a[0] : nullptr);
      compile_expr(c, n->a.size() > 1 ? n->a[1] : nullptr);
      emit(c, OP_BINOP, n->s, n->line);
      break;
    }
    case N_UNARY: {
      if (n->a.size() > 0) compile_expr(c, n->a[0]);
      emit(c, OP_UNARY, n->s, n->line);
      break;
    }
    case N_TERNARY: {
      // cond ? then : else
      if (n->a.size() > 0) compile_expr(c, n->a[0]);
      size_t jif = c.ins.size();
      emit(c, OP_JUMP_IF_FALSE, (std::int64_t)-1, n->line);
      if (n->a.size() > 1) compile_expr(c, n->a[1]);
      size_t jmp = c.ins.size();
      emit(c, OP_JUMP, (std::int64_t)-1, n->line);
      size_t else_pos = c.ins.size();
      c.ins[jif].iv = (std::int64_t)else_pos;
      if (n->a.size() > 2) compile_expr(c, n->a[2]);
      size_t end_pos = c.ins.size();
      c.ins[jmp].iv = (std::int64_t)end_pos;
      break;
    }
    case N_ASSIGN: {
      // evaluate rhs
      if (n->a.size() > 1) compile_expr(c, n->a[1]);
      // store to target (lhs)
      if (n->a.size() > 0 && n->a[0]) {
        Node* tgt = n->a[0];
        if (tgt->k == N_REF) {
          // pop value, store to var
          // We need to keep value on stack? Assignment yields value in JS.
          // For simplicity: store and leave value.
          Instr st; st.op = OP_POP_VAR; st.s = tgt->s; st.line = n->line;
          // We'll push a copy first. Simpler: evaluate, store, then push var.
          // Actually, let's just store and re-push.
          c.ins.push_back(st);
          emit(c, OP_PUSH_VAR, tgt->s, n->line);
        } else if (tgt->k == N_MEMBER) {
          // obj.prop = val: evaluate obj, then store (simplified: just evaluate)
          if (tgt->a.size() > 0) compile_expr(c, tgt->a[0]);
          // leave as residual
        } else if (tgt->k == N_INDEX) {
          if (tgt->a.size() > 0) compile_expr(c, tgt->a[0]);
          if (tgt->a.size() > 1) compile_expr(c, tgt->a[1]);
        }
      }
      break;
    }
    case N_CALL: {
      // callee
      if (n->a.size() > 0) compile_expr(c, n->a[0]);
      // args
      int argc = 0;
      for (size_t i = 1; i < n->a.size(); i++) {
        compile_expr(c, n->a[i]);
        argc++;
      }
      Instr ci; ci.op = OP_CALL; ci.iv = argc; ci.line = n->line;
      c.ins.push_back(ci);
      break;
    }
    case N_MEMBER: {
      if (n->a.size() > 0) compile_expr(c, n->a[0]);
      emit(c, OP_PUSH_CONST, n->s, n->line); // property name as const
      // marker: member access
      Instr mi; mi.op = OP_BINOP; mi.s = "."; mi.line = n->line;
      c.ins.push_back(mi);
      break;
    }
    case N_INDEX: {
      if (n->a.size() > 0) compile_expr(c, n->a[0]);
      if (n->a.size() > 1) compile_expr(c, n->a[1]);
      Instr mi; mi.op = OP_BINOP; mi.s = "[]"; mi.line = n->line;
      c.ins.push_back(mi);
      break;
    }
    case N_ARRAY: {
      for (Node* e : n->a) {
        if (e) compile_expr(c, e);
        else emit(c, OP_PUSH_CONST, 0, n->line); // hole -> nil
      }
      Instr ai; ai.op = OP_UNARY; ai.s = "array"; ai.iv = (std::int64_t)n->a.size(); ai.line = n->line;
      c.ins.push_back(ai);
      break;
    }
    case N_OBJECT:
    case N_DICTIONARY: {
      for (Node* pair : n->a) {
        if (!pair) continue;
        if (pair->a.size() > 0) compile_expr(c, pair->a[0]); // key
        if (pair->a.size() > 1) compile_expr(c, pair->a[1]); // value
      }
      Instr oi; oi.op = OP_UNARY; oi.s = (n->k == N_DICTIONARY) ? "dict" : "object"; oi.iv = (std::int64_t)n->a.size(); oi.line = n->line;
      c.ins.push_back(oi);
      break;
    }
    case N_NEW: {
      if (n->a.size() > 0) compile_expr(c, n->a[0]);
      Instr ni; ni.op = OP_NEW; ni.line = n->line;
      c.ins.push_back(ni);
      break;
    }
    case N_POSTFIX: {
      if (n->a.size() > 0) compile_expr(c, n->a[0]);
      emit(c, OP_POSTFIX, n->s, n->line);
      break;
    }
    case N_REGEX: {
      Instr ri; ri.op = OP_PUSH_CONST; ri.s = "/" + n->strval + "/" + n->strval2; ri.line = n->line;
      c.ins.push_back(ri);
      break;
    }
    default: {
      Instr ui; ui.op = OP_NOP; ui.s = "/* unhandled node */"; ui.line = n->line;
      c.ins.push_back(ui);
      break;
    }
  }
}

static void compile_stmt(Code& c, Node* n) {
  if (!n) return;
  switch (n->k) {
    case N_VAR: {
      // n->a contains declarators (N_VAR nodes with s=name, a=[init])
      for (Node* decl : n->a) {
        if (decl && !decl->s.empty()) {
          if (!decl->a.empty()) compile_expr(c, decl->a[0]);
          else emit(c, OP_PUSH_CONST, 0, n->line); // nil
          Instr st; st.op = OP_POP_VAR; st.s = decl->s; st.line = n->line;
          c.ins.push_back(st);
        }
      }
      break;
    }
    case N_EXPR_STMT: {
      if (!n->a.empty()) compile_expr(c, n->a[0]);
      // pop result? In JS, expression statement result is discarded.
      // For simplicity, leave on stack (will be cleaned by caller).
      break;
    }
    case N_IF: {
      if (!n->a.empty()) compile_expr(c, n->a[0]);
      size_t jif = c.ins.size();
      emit(c, OP_JUMP_IF_FALSE, -1, n->line);
      if (n->a.size() > 1) compile_stmt(c, n->a[1]);
      if (n->a.size() > 2 && n->a[2]) {
        size_t jmp = c.ins.size();
        emit(c, OP_JUMP, -1, n->line);
        c.ins[jif].iv = (std::int64_t)c.ins.size();
        compile_stmt(c, n->a[2]);
        c.ins[jmp].iv = (std::int64_t)c.ins.size();
      } else {
        c.ins[jif].iv = (std::int64_t)c.ins.size();
      }
      break;
    }
    case N_WHILE: {
      size_t cond_pos = c.ins.size();
      if (!n->a.empty()) compile_expr(c, n->a[0]);
      size_t jif = c.ins.size();
      emit(c, OP_JUMP_IF_FALSE, -1, n->line);
      if (n->a.size() > 1) compile_stmt(c, n->a[1]);
      // jump back to condition
      Instr jmp; jmp.op = OP_JUMP; jmp.iv = (std::int64_t)cond_pos; jmp.line = n->line;
      c.ins.push_back(jmp);
      c.ins[jif].iv = (std::int64_t)c.ins.size();
      break;
    }
    case N_DO_WHILE: {
      size_t body_pos = c.ins.size();
      if (n->a.size() > 0) compile_stmt(c, n->a[0]);
      if (n->a.size() > 1) compile_expr(c, n->a[1]);
      // jump back to body if condition true
      Instr jif; jif.op = OP_JUMP_IF_FALSE; jif.iv = (std::int64_t)c.ins.size() + 2; jif.line = n->line;
      // Actually: if falsy, exit; if truthy, jump to body_pos
      // We already pushed condition. Now: if false, skip jump.
      // Simpler: emit JUMP_IF_FALSE to end, then JUMP to body_pos
      size_t jif_pos = c.ins.size();
      emit(c, OP_JUMP_IF_FALSE, -1, n->line);
      Instr jmp; jmp.op = OP_JUMP; jmp.iv = (std::int64_t)body_pos; jmp.line = n->line;
      c.ins.push_back(jmp);
      c.ins[jif_pos].iv = (std::int64_t)c.ins.size();
      break;
    }
    case N_FOR: {
      // init; cond; update; body
      // n->a: [init, cond, update, body] (some may be missing)
      // We store them in order but need to handle optional. Let's use indices.
      // init
      if (n->a.size() > 0 && n->a[0]) {
        if (n->a[0]->k == N_VAR) compile_stmt(c, n->a[0]);
        else compile_expr(c, n->a[0]);
      }
      size_t cond_pos = c.ins.size();
      if (n->a.size() > 1 && n->a[1]) compile_expr(c, n->a[1]);
      else emit(c, OP_PUSH_CONST, 1, n->line); // true
      size_t jif = c.ins.size();
      emit(c, OP_JUMP_IF_FALSE, -1, n->line);
      // body
      if (n->a.size() > 3 && n->a[3]) compile_stmt(c, n->a[3]);
      // update
      if (n->a.size() > 2 && n->a[2]) compile_expr(c, n->a[2]);
      // jump to cond
      Instr jmp; jmp.op = OP_JUMP; jmp.iv = (std::int64_t)cond_pos; jmp.line = n->line;
      c.ins.push_back(jmp);
      c.ins[jif].iv = (std::int64_t)c.ins.size();
      break;
    }
    case N_RETURN: {
      if (!n->a.empty()) compile_expr(c, n->a[0]);
      else emit(c, OP_PUSH_CONST, 0, n->line);
      emit(c, OP_RETURN, n->line);
      break;
    }
    case N_BREAK:
    case N_CONTINUE: {
      // residual: not handled in IR yet
      Instr ui; ui.op = OP_NOP; ui.s = "/* break/continue residual */"; ui.line = n->line;
      c.ins.push_back(ui);
      break;
    }
    case N_FUNCTION: {
      // Function definition: store as a const (simplified)
      Instr fi; fi.op = OP_NOP; fi.s = "/* function " + n->s + " */"; fi.line = n->line;
      c.ins.push_back(fi);
      // compile body
      if (!n->body.empty() && n->body[0]) compile_stmt(c, n->body[0]);
      break;
    }
    case N_BLOCK: {
      for (Node* st : n->a) compile_stmt(c, st);
      break;
    }
    case N_SWITCH: {
      // simplified: evaluate expr, then execute all cases (no fall-through optimization)
      if (!n->a.empty()) compile_expr(c, n->a[0]);
      for (size_t i = 1; i < n->a.size(); i++) {
        Node* cnode = n->a[i];
        if (!cnode) continue;
        if (cnode->k == N_CASE) {
          if (!cnode->a.empty()) compile_expr(c, cnode->a[0]);
          Instr cmp; cmp.op = OP_BINOP; cmp.s = "==="; cmp.line = cnode->line;
          c.ins.push_back(cmp);
          size_t jif = c.ins.size();
          emit(c, OP_JUMP_IF_FALSE, -1, cnode->line);
          for (size_t j = 1; j < cnode->a.size(); j++) compile_stmt(c, cnode->a[j]);
          c.ins[jif].iv = (std::int64_t)c.ins.size();
        } else if (cnode->k == N_DEFAULT) {
          for (Node* st : cnode->a) compile_stmt(c, st);
        }
      }
      break;
    }
    default: {
      compile_expr(c, n);
      break;
    }
  }
}

static void compile_node(Code& c, Node* n) {
  if (!n) return;
  if (n->k == N_PROGRAM) {
    for (Node* st : n->a) compile_stmt(c, st);
    return;
  }
  // top-level expression
  compile_expr(c, n);
}

Code compile(Node* root) {
  Code c;
  compile_node(c, root);
  // final return
  emit(c, OP_RETURN, 0);
  return c;
}

void print_code(const Code& c) {
  for (size_t i = 0; i < c.ins.size(); i++) {
    const Instr& in = c.ins[i];
    const char* opname = "NOP";
    switch (in.op) {
      case OP_NOP: opname = "NOP"; break;
      case OP_PUSH_CONST: opname = "PUSH_CONST"; break;
      case OP_PUSH_VAR: opname = "PUSH_VAR"; break;
      case OP_POP_VAR: opname = "POP_VAR"; break;
      case OP_BINOP: opname = "BINOP"; break;
      case OP_UNARY: opname = "UNARY"; break;
      case OP_CALL: opname = "CALL"; break;
      case OP_RETURN: opname = "RETURN"; break;
      case OP_JUMP: opname = "JUMP"; break;
      case OP_JUMP_IF_FALSE: opname = "JUMP_IF_FALSE"; break;
      case OP_LABEL: opname = "LABEL"; break;
      default: opname = "?"; break;
    }
    printf("%4zu: %-16s", i, opname);
    if (!in.s.empty()) printf(" %s", in.s.c_str());
    if (in.op == OP_PUSH_CONST) {
      if (in.is_int) printf(" %lld", (long long)in.iv);
      else printf(" %g", in.fv);
    }
    if (in.op == OP_CALL || in.op == OP_JUMP || in.op == OP_JUMP_IF_FALSE) printf(" %lld", (long long)in.iv);
    if (in.line > 0) printf("  ; line %d", in.line);
    printf("\n");
  }
}

} // namespace tjs
} // namespace nfcast
