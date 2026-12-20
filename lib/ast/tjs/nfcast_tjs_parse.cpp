// nfcast-tjs parser (M2): recursive-descent parser, port of tjs_parser.rb.
#include "nfcast_tjs_parse.hpp"
#include "nfcast_tjs_lex.hpp"

#include <cstdio>
#include <string>

namespace nfcast {
namespace tjs {

static bool can_start_expr(const Token& t) {
  if (t.kind == TK_EOF) return false;
  if (t.kind == TK_IDENT || t.kind == TK_KEYWORD || t.kind == TK_NUMBER || t.kind == TK_STRING || t.kind == TK_REGEX) return true;
  if (t.kind == TK_OP) {
    std::string v = t.value;
    return v == "(" || v == "[" || v == "{" || v == "%" || v == "!" || v == "-" || v == "+" || v == "~" || v == "++" || v == "--" || v == "&" || v == "*";
  }
  if (t.kind == TK_UNKNOWN) return true;
  return false;
}

Node* parse(std::string_view src) {
  auto* toks = new std::vector<Token>(tokenize(src));
  Token eof; eof.kind = TK_EOF; eof.line = toks->empty() ? 1 : toks->back().line;
  toks->push_back(eof);
  Parser* p = new Parser(*toks);
  return p->parse_program();
}

Node* Parser::parse_program() {
  Node* prog = mk(N_PROGRAM, 1);
  while (!eof() && cur().kind != TK_EOF) {
    Node* st = parse_statement();
    if (st) prog->a.push_back(st);
  }
  return prog;
}

Node* Parser::parse_statement() {
  if (eof() || cur().kind == TK_EOF) return nullptr;
  const Token& t = cur();
  if (t.kind == TK_OP) {
    if (t.value == ";") { advance(); return nullptr; }
    if (t.value == "{") return parse_block();
  }
  if (t.kind == TK_KEYWORD) {
    std::string w = t.value;
    if (w == "var") return parse_var();
    if (w == "if") return parse_if();
    if (w == "while") return parse_while();
    if (w == "do") return parse_do();
    if (w == "for") return parse_for();
    if (w == "return") return parse_return();
    if (w == "function") return parse_function();
    if (w == "break") { int l = t.line; advance(); return mk(N_BREAK, l); }
    if (w == "continue") { int l = t.line; advance(); return mk(N_CONTINUE, l); }
    if (w == "switch") return parse_switch();
    if (w == "class") return parse_class();
    if (w == "try") return parse_try();
    if (w == "invalidate") return parse_invalidate();
    if (w == "property") return parse_property();
    if (w == "throw") return parse_throw();
    static const char* unsup[] = {"const","let","with","debugger","enum","export","import","extends"};
    for (int i = 0; i < 9; i++) if (w == unsup[i]) {
      int l = t.line;
      diagnostics.push_back(std::string("residual: unsupported statement '") + w + "'");
      advance();
      int depth = 0;
      while (!eof() && cur().kind != TK_EOF) {
        if (depth == 0 && cur().kind == TK_OP) {
          if (cur().value == "}") return mk(N_SKIP_STMT, l);
          if (cur().value == ";") { advance(); return mk(N_SKIP_STMT, l); }
        }
        if (cur().kind == TK_OP) {
          std::string v = cur().value;
          if (v == "{" || v == "(" || v == "[") depth++;
          else if (v == "}" || v == ")" || v == "]") {
            if (depth > 0) depth--;
            else if (v == "}") return mk(N_SKIP_STMT, l);
          }
        }
        advance();
      }
      return mk(N_SKIP_STMT, l);
    }
  }
  return parse_expression_statement();
}

Node* Parser::parse_block() {
  int line = cur().line;
  if (!at_op("{")) { diagnostics.push_back("error: expected '{'"); return mk(N_BLOCK, line); }
  advance();
  Node* blk = mk(N_BLOCK, line);
  while (!eof() && !at_op("}")) {
    Node* st = parse_statement();
    if (st) blk->a.push_back(st);
  }
  if (at_op("}")) advance();
  return blk;
}

Node* Parser::parse_paren_expr() {
  if (at_op("(")) {
    advance();
    Node* e = parse_expression();
    if (at_op(")")) advance();
    return e;
  }
  diagnostics.push_back("error: expected '('");
  return mk(N_UNKNOWN_EXPR, cur().line);
}

Node* Parser::parse_var() {
  int line = cur().line;
  advance();
  Node* varnode = mk(N_VAR, line);
  while (true) {
    if (at_op(";") || at_op("}") || eof()) break;
    std::string name = "";
    if (cur().kind == TK_IDENT || cur().kind == TK_KEYWORD) {
      name = cur().value;
      advance();
    } else {
      diagnostics.push_back("error: expected variable name");
      if (at_op(";") || at_op("}") || eof()) break;
      advance();
      continue;
    }
    Node* init = nullptr;
    if (at_op("=")) { advance(); init = parse_expression(); }
    Node* decl = mk(N_VAR, line);
    decl->s = name;
    if (init) decl->a.push_back(init);
    varnode->a.push_back(decl);
    if (at_op(",")) { advance(); continue; }
    break;
  }
  if (at_op(";")) advance();
  return varnode;
}

Node* Parser::parse_if() {
  int line = cur().line;
  advance();
  Node* cond = parse_paren_expr();
  Node* then_stmt = parse_statement();
  Node* else_stmt = nullptr;
  if (at_kw("else")) { advance(); else_stmt = parse_statement(); }
  Node* n = mk(N_IF, line);
  n->a.push_back(cond);
  if (then_stmt) n->a.push_back(then_stmt);
  if (else_stmt) n->a.push_back(else_stmt);
  return n;
}

Node* Parser::parse_while() {
  int line = cur().line;
  advance();
  Node* cond = parse_paren_expr();
  Node* body = parse_statement();
  Node* n = mk(N_WHILE, line);
  n->a.push_back(cond);
  if (body) n->a.push_back(body);
  return n;
}

Node* Parser::parse_do() {
  int line = cur().line;
  advance();
  Node* body = parse_statement();
  if (at_kw("while")) advance();
  else diagnostics.push_back("error: expected 'while' after do body");
  Node* cond = parse_paren_expr();
  if (at_op(";")) advance();
  Node* n = mk(N_DO_WHILE, line);
  if (body) n->a.push_back(body);
  n->a.push_back(cond);
  return n;
}

Node* Parser::parse_for() {
  int line = cur().line;
  advance();
  if (!at_op("(")) {
    diagnostics.push_back("error: expected '(' after for");
    Node* n = mk(N_FOR, line);
    n->a.push_back(parse_statement());
    return n;
  }
  advance();
  bool has_var = at_kw("var");
  const Token* ti = has_var ? (i + 1 < T.size() ? &T[i+1] : nullptr) : &cur();
  const Token* tn = has_var ? (i + 2 < T.size() ? &T[i+2] : nullptr) : (i + 1 < T.size() ? &T[i+1] : nullptr);
  bool is_in = ti && (ti->kind == TK_IDENT || ti->kind == TK_KEYWORD) && tn && tn->kind == TK_KEYWORD && tn->value == "in";
  bool is_of = ti && (ti->kind == TK_IDENT || ti->kind == TK_KEYWORD) && tn && tn->kind == TK_KEYWORD && tn->value == "of";
  if (is_in || is_of) {
    if (has_var) advance();
    std::string var_name = cur().value;
    advance();
    advance(); // consume in/of
    Node* iterable = parse_expression();
    if (at_op(")")) advance();
    Node* body = parse_statement();
    Node* n = mk(is_in ? N_FOR_IN : N_FOR_OF, line);
    n->s = var_name;
    n->iv = has_var ? 1 : 0;
    n->a.push_back(iterable);
    if (body) n->a.push_back(body);
    return n;
  }
  Node* init = nullptr;
  if (at_op(";")) advance();
  else if (at_kw("var")) init = parse_var();
  else { init = parse_expression(); if (at_op(";")) advance(); }
  Node* cond = nullptr;
  if (!at_op(";")) cond = parse_expression();
  if (at_op(";")) advance();
  Node* update = nullptr;
  if (!at_op(")")) update = parse_expression();
  if (at_op(")")) advance();
  Node* body = parse_statement();
  Node* n = mk(N_FOR, line);
  if (init) n->a.push_back(init);
  if (cond) n->a.push_back(cond);
  if (update) n->a.push_back(update);
  if (body) n->a.push_back(body);
  return n;
}

Node* Parser::parse_return() {
  int line = cur().line;
  advance();
  Node* expr = nullptr;
  if (!at_op(";") && !at_op("}") && !eof()) expr = parse_expression();
  if (at_op(";")) advance();
  Node* n = mk(N_RETURN, line);
  if (expr) n->a.push_back(expr);
  return n;
}

Node* Parser::parse_function() {
  int line = cur().line;
  advance();
  std::string name = "";
  if (cur().kind == TK_IDENT || cur().kind == TK_KEYWORD) { name = cur().value; advance(); }
  std::vector<Node*> params;
  if (at_op("(")) {
    advance();
    while (!eof() && !at_op(")")) {
      if (at_op(",") || at_op(")")) {
        Node* nilnode = mk(N_LITERAL, cur().line);
        nilnode->strval = "void";
        params.push_back(nilnode);
      } else {
        const Token& pt = cur();
        if (pt.kind == TK_IDENT || pt.kind == TK_KEYWORD) {
          Node* p = mk(N_REF, pt.line);
          p->s = pt.value;
          advance();
          if (at_op("=")) {
            advance();
            Node* def = parse_expression();
            Node* asg = mk(N_ASSIGN, pt.line);
            asg->s = "=";
            asg->a.push_back(p);
            asg->a.push_back(def);
            params.push_back(asg);
          } else {
            params.push_back(p);
          }
        } else {
          diagnostics.push_back("error: expected parameter name");
          advance();
        }
      }
      if (at_op(",")) advance();
      else if (at_op(")") || eof()) break;
    }
    if (at_op(")")) advance();
  }
  Node* body = parse_block();
  Node* n = mk(N_FUNCTION, line);
  n->s = name;
  for (Node* p : params) n->a.push_back(p);
  n->body.push_back(body);
  return n;
}

Node* Parser::parse_expression_statement() {
  int line = cur().line;
  Node* expr = parse_expression();
  if (at_op(";")) advance();
  Node* n = mk(N_EXPR_STMT, line);
  n->a.push_back(expr);
  return n;
}


Node* Parser::parse_expression() { return parse_assignment(); }

Node* Parser::parse_assignment() {
  Node* left = parse_ternary();
  const Token& t = cur();
  if (t.kind == TK_OP && is_assign_op(t.value)) {
    std::string op = t.value;
    int line = t.line;
    advance();
    Node* rhs = parse_assignment();
    Node* n = mk(N_ASSIGN, line);
    n->s = op;
    n->a.push_back(left);
    n->a.push_back(rhs);
    return n;
  }
  return left;
}

Node* Parser::parse_ternary() {
  Node* cond = parse_binary(0);
  if (at_op("?")) {
    int line = cur().line;
    advance();
    Node* then_e = parse_assignment();
    if (at_op(":")) advance();
    else diagnostics.push_back("error: expected ':' in ternary");
    Node* else_e = parse_assignment();
    Node* n = mk(N_TERNARY, line);
    n->a.push_back(cond);
    n->a.push_back(then_e);
    n->a.push_back(else_e);
    return n;
  }
  return cond;
}

Node* Parser::parse_binary(int min_prec) {
  Node* left = parse_unary();
  while (true) {
    std::string op;
    if (cur().kind == TK_OP) op = cur().value;
    else if (cur().kind == TK_KEYWORD && is_binary_keyword(cur().value)) op = cur().value;
    else break;
    int p = prec(op);
    if (p == -1 || p < min_prec) break;
    int line = cur().line;
    advance();
    int next_min = (op == "**") ? p : p + 1;
    Node* right = parse_binary(next_min);
    Node* n = mk(N_BINOP, line);
    n->s = op;
    n->a.push_back(left);
    n->a.push_back(right);
    left = n;
  }
  return left;
}

Node* Parser::parse_unary() {
  const Token& t = cur();
  if (t.kind == TK_OP && (t.value == "!" || t.value == "-" || t.value == "+" || t.value == "~" || t.value == "++" || t.value == "--" || t.value == "&" || t.value == "*")) {
    std::string op = t.value;
    int line = t.line;
    advance();
    Node* operand = parse_unary();
    Node* n = mk(N_UNARY, line);
    n->s = op;
    n->a.push_back(operand);
    return n;
  }
  if (t.kind == TK_KEYWORD && is_unary_keyword(t.value)) {
    if (t.value == "void") {
      Token nxt = (i + 1 < T.size()) ? T[i+1] : T.back();
      bool can_start = (nxt.kind == TK_IDENT || nxt.kind == TK_NUMBER || nxt.kind == TK_STRING || nxt.kind == TK_KEYWORD || nxt.kind == TK_UNKNOWN ||
                        (nxt.kind == TK_OP && (nxt.value == "(" || nxt.value == "[" || nxt.value == "{" || nxt.value == "%" || nxt.value == "!" || nxt.value == "-" || nxt.value == "+" || nxt.value == "~" || nxt.value == "++" || nxt.value == "--" || nxt.value == "&" || nxt.value == "*")));
      if (!can_start) {
        int line = t.line;
        advance();
        Node* n = mk(N_LITERAL, line);
        n->strval = "void";
        return n;
      }
    }
    std::string op = t.value;
    int line = t.line;
    advance();
    Node* operand = parse_unary();
    Node* n = mk(N_UNARY, line);
    n->s = op;
    n->a.push_back(operand);
    return n;
  }
  return parse_postfix();
}

Node* Parser::parse_postfix() {
  Node* expr = parse_primary();
  while (true) {
    const Token& t = cur();
    if (t.kind == TK_OP && t.value == ".") {
      int line = t.line;
      advance();
      if (cur().kind == TK_IDENT || cur().kind == TK_KEYWORD) {
        std::string prop = cur().value;
        advance();
        Node* n = mk(N_MEMBER, line);
        n->s = prop;
        n->a.push_back(expr);
        expr = n;
      } else {
        diagnostics.push_back("error: expected property name after '.'");
        break;
      }
    } else if (t.kind == TK_OP && t.value == "[") {
      int line = t.line;
      advance();
      Node* idx = parse_expression();
      if (at_op("]")) advance();
      Node* n = mk(N_INDEX, line);
      n->a.push_back(expr);
      n->a.push_back(idx);
      expr = n;
    } else if (t.kind == TK_OP && t.value == "(") {
      Node* al = parse_arg_list();
      Node* n = mk(N_CALL, t.line);
      n->a.push_back(expr);
      if (al) for (Node* a : al->a) n->a.push_back(a);
      expr = n;
    } else if (t.kind == TK_OP && (t.value == "++" || t.value == "--")) {
      std::string op = t.value;
      int line = t.line;
      advance();
      Node* n = mk(N_POSTFIX, line);
      n->s = op;
      n->a.push_back(expr);
      expr = n;
    } else break;
  }
  return expr;
}

Node* Parser::parse_primary() {
  if (eof() || cur().kind == TK_EOF) { diagnostics.push_back("error: unexpected end of input"); return mk(N_UNKNOWN_EXPR, 1); }
  const Token& t = cur();
  int line = t.line;
  switch (t.kind) {
    case TK_NUMBER:
      advance();
      {
        Node* n = mk(N_LITERAL, line);
        if (t.is_int) { n->iv = (long long)t.num; n->is_int = true; }
        else { n->fv = t.num; n->is_int = false; }
        return n;
      }
    case TK_STRING:
      advance();
      { Node* n = mk(N_LITERAL, line); n->strval = t.value; n->is_int = false; n->is_str = true; return n; }
    case TK_REGEX:
      advance();
      { Node* n = mk(N_REGEX, line); n->strval = t.value; n->strval2 = ""; return n; }
    case TK_IDENT:
      advance();
      { Node* n = mk(N_REF, line); n->s = t.value; return n; }
    case TK_KEYWORD:
      if (t.value == "true") { advance(); Node* n = mk(N_LITERAL, line); n->strval = "true"; return n; }
      if (t.value == "false") { advance(); Node* n = mk(N_LITERAL, line); n->strval = "false"; return n; }
      if (t.value == "null" || t.value == "undefined" || t.value == "void") { advance(); Node* n = mk(N_LITERAL, line); n->strval = "void"; return n; }
      if (t.value == "this") { advance(); return mk(N_THIS, line); }
      if (t.value == "super") { advance(); return mk(N_SUPER, line); }
      if (t.value == "function") return parse_function();
      if (t.value == "new") return parse_new();
      {
        advance();
        diagnostics.push_back("error: unexpected keyword " + t.value);
        Node* n = mk(N_UNKNOWN_EXPR, line); n->s = "unexpected keyword"; return n;
      }
    case TK_OP:
      if (t.value == "(") {
        advance();
        Node* e = parse_expression();
        if (at_op(")")) advance();
        return e;
      }
      if (t.value == "[") return parse_array_literal();
      if (t.value == "{") return parse_object_literal();
      if (t.value == "%") return parse_dictionary_literal(line);
      {
        advance();
        diagnostics.push_back("error: unexpected operator " + t.value);
        return mk(N_UNKNOWN_EXPR, line);
      }
    case TK_UNKNOWN:
      advance();
      diagnostics.push_back("error: unknown character");
      return mk(N_UNKNOWN_EXPR, line);
    default:
      advance();
      return mk(N_UNKNOWN_EXPR, line);
  }
}

Node* Parser::parse_array_literal() {
  int line = cur().line;
  advance();
  Node* n = mk(N_ARRAY, line);
  while (!eof() && !at_op("]")) {
    if (at_op(",")) { advance(); continue; }
    Node* e = parse_expression();
    n->a.push_back(e);
    if (at_op(",")) advance();
    else if (at_op("]") || eof()) break;
    else { diagnostics.push_back("error: expected ',' or ']'"); advance(); }
  }
  if (at_op("]")) advance();
  return n;
}

Node* Parser::parse_object_literal() {
  int line = cur().line;
  advance();
  Node* n = mk(N_OBJECT, line);
  while (!eof() && !at_op("}")) {
    std::string key = "";
    const Token& kt = cur();
    if (kt.kind == TK_IDENT || kt.kind == TK_KEYWORD || kt.kind == TK_STRING || kt.kind == TK_NUMBER) {
      key = kt.value;
      advance();
    } else {
      diagnostics.push_back("error: expected object key");
      advance();
      continue;
    }
    if (at_op(":")) advance();
    else diagnostics.push_back("error: expected ':' after object key");
    Node* val = parse_expression();
    Node* pair = mk(N_BLOCK, line);
    pair->s = key;
    pair->a.push_back(val);
    n->a.push_back(pair);
    if (at_op(",")) advance();
    else if (at_op("}") || eof()) break;
    else { diagnostics.push_back("error: expected ',' or '}'"); advance(); }
  }
  if (at_op("}")) advance();
  return n;
}

Node* Parser::parse_dictionary_literal(int line) {
  advance(); // consume %
  if (!at_op("[")) {
    diagnostics.push_back("error: expected '[' after %");
    return mk(N_UNKNOWN_EXPR, line);
  }
  advance(); // consume [
  Node* n = mk(N_DICTIONARY, line);
  while (!eof() && !at_op("]")) {
    Node* key = parse_expression();
    Node* val = nullptr;
    if (at_op(":") || at_op("=>")) {
      advance();
      val = parse_expression();
    } else if (at_op(",")) {
      advance();
      if (at_op("]") || eof()) {
        Node* nilnode = mk(N_LITERAL, line);
        nilnode->strval = "void";
        val = nilnode;
      } else {
        val = parse_expression();
      }
    } else {
      diagnostics.push_back("error: expected ':' or ',' after dictionary key");
      if (at_op("]") || eof()) val = nullptr;
      else { advance(); val = parse_expression(); }
    }
    Node* pair = mk(N_BLOCK, line);
    pair->a.push_back(key);
    if (val) pair->a.push_back(val);
    n->a.push_back(pair);
    if (at_op(",")) { advance(); if (at_op("]") || eof()) break; }
    else if (at_op("]") || eof()) break;
    else { diagnostics.push_back("error: expected ',' or ']' in dictionary"); advance(); }
  }
  if (at_op("]")) advance();
  return n;
}

Node* Parser::parse_new() {
  int line = cur().line;
  advance(); // consume new
  Node* callee = parse_primary();
  while (true) {
    if (at_op(".")) {
      advance();
      if (cur().kind == TK_IDENT || cur().kind == TK_KEYWORD) {
        std::string prop = cur().value;
        advance();
        Node* m = mk(N_MEMBER, line);
        m->s = prop;
        m->a.push_back(callee);
        callee = m;
      } else break;
    } else if (at_op("[")) {
      advance();
      Node* idx = parse_expression();
      if (at_op("]")) advance();
      Node* n = mk(N_INDEX, line);
      n->a.push_back(callee);
      n->a.push_back(idx);
      callee = n;
    } else if (at_op("(")) {
      Node* al = parse_arg_list();
      Node* n = mk(N_CALL, line);
      n->a.push_back(callee);
      if (al) for (Node* a : al->a) n->a.push_back(a);
      callee = n;
      break;
    } else break;
  }
  Node* n = mk(N_NEW, line);
  n->a.push_back(callee);
  return n;
}

Node* Parser::parse_arg_list() {
  if (!at_op("(")) return nullptr;
  advance(); // consume (
  Node* container = mk(N_BLOCK, cur().line > 0 ? cur().line : 1);
  while (!eof() && !at_op(")")) {
    if (at_op(",") || at_op(")")) {
      Node* nilnode = mk(N_LITERAL, cur().line);
      nilnode->strval = "void";
      container->a.push_back(nilnode);
    } else {
      container->a.push_back(parse_expression());
    }
    if (at_op(",")) advance();
    else if (at_op(")") || eof()) break;
    else { diagnostics.push_back("error: expected ',' or ')' in arguments"); advance(); }
  }
  if (at_op(")")) advance();
  return container;
}

Node* Parser::parse_switch() {
  int line = cur().line;
  advance(); // consume switch
  Node* expr = parse_paren_expr();
  Node* n = mk(N_SWITCH, line);
  n->a.push_back(expr);
  if (at_op("{")) {
    advance();
    while (!eof() && !at_op("}")) {
      const Token& t = cur();
      if (t.kind == TK_KEYWORD && t.value == "case") {
        advance();
        Node* val = parse_expression();
        if (at_op(":")) advance();
        Node* c = mk(N_CASE, t.line);
        c->a.push_back(val);
        while (!eof() && !at_op("}") && !(cur().kind == TK_KEYWORD && (cur().value == "case" || cur().value == "default"))) {
          Node* st = parse_statement();
          if (st) c->a.push_back(st);
        }
        n->a.push_back(c);
      } else if (t.kind == TK_KEYWORD && t.value == "default") {
        advance();
        if (at_op(":")) advance();
        Node* d = mk(N_DEFAULT, t.line);
        while (!eof() && !at_op("}") && !(cur().kind == TK_KEYWORD && cur().value == "case")) {
          Node* st = parse_statement();
          if (st) d->a.push_back(st);
        }
        n->a.push_back(d);
      } else {
        diagnostics.push_back("error: unexpected token in switch");
        advance();
      }
    }
    if (at_op("}")) advance();
  } else {
    diagnostics.push_back("error: expected '{' after switch expression");
  }
  return n;
}

Node* Parser::parse_try() {
  int line = cur().line;
  advance(); // consume try
  Node* try_body = parse_statement();
  std::string catch_param = "";
  Node* catch_body = nullptr;
  Node* finally_body = nullptr;
  if (at_kw("catch")) {
    advance(); // consume catch
    if (at_op("(")) {
      advance();
      if (cur().kind == TK_IDENT || cur().kind == TK_KEYWORD) { catch_param = cur().value; advance(); }
      if (at_op(")")) advance();
    }
    catch_body = parse_statement();
  }
  if (at_kw("finally")) {
    advance(); // consume finally
    finally_body = parse_statement();
  }
  Node* n = mk(N_TRY, line);
  if (try_body) n->a.push_back(try_body);
  Node* cp = mk(N_BLOCK, line); cp->s = catch_param; // store param name in s
  if (catch_body) cp->a.push_back(catch_body);
  n->a.push_back(cp);
  if (finally_body) n->a.push_back(finally_body);
  return n;
}

Node* Parser::parse_throw() {
  int line = cur().line;
  advance(); // consume throw
  Node* expr = nullptr;
  if (!at_op(";") && !at_op("}") && !eof()) expr = parse_expression();
  if (at_op(";")) advance();
  Node* n = mk(N_THROW, line);
  if (expr) n->a.push_back(expr);
  return n;
}

Node* Parser::parse_class() {
  int line = cur().line;
  advance(); // consume class
  std::string name = "";
  if (cur().kind == TK_IDENT || cur().kind == TK_KEYWORD) { name = cur().value; advance(); }
  std::string base = "";
  if (at_kw("extends")) {
    advance();
    if (cur().kind == TK_IDENT || cur().kind == TK_KEYWORD) { base = cur().value; advance(); }
  }
  Node* body = nullptr;
  if (at_op("{")) body = parse_block();
  else diagnostics.push_back("error: expected '{' after class name");
  Node* n = mk(N_CLASS, line);
  n->s = name;
  n->strval = base; // base class name
  if (body) n->a.push_back(body);
  return n;
}

Node* Parser::parse_invalidate() {
  int line = cur().line;
  advance(); // consume invalidate
  Node* expr = parse_expression();
  if (at_op(";")) advance();
  Node* n = mk(N_INVALIDATE, line);
  n->a.push_back(expr);
  return n;
}

Node* Parser::parse_property() {
  int line = cur().line;
  advance(); // consume property
  std::string name = "";
  if (cur().kind == TK_IDENT || cur().kind == TK_KEYWORD) { name = cur().value; advance(); }
  Node* n = mk(N_PROPERTY, line);
  n->s = name;
  // a[0] = getter (function node or null), a[1] = setter
  Node* getter = nullptr;
  Node* setter = nullptr;
  if (at_op("{")) {
    advance();
    while (!eof() && !at_op("}")) {
      if (cur().kind == TK_KEYWORD && (cur().value == "getter" || cur().value == "setter")) {
        bool is_get = (cur().value == "getter");
        int fl = cur().line; advance();
        // optional name (ignored) and param list
        if (cur().kind == TK_IDENT || (cur().kind == TK_KEYWORD && cur().value != "function")) {
          // could be 'getter()' or 'getter name()' - consume stray name if followed by '('
          Token nxt = (i + 1 < T.size()) ? T[i+1] : T.back();
          if (nxt.kind == TK_OP && nxt.value == "(") { /* name before params */ }
        }
        std::vector<Node*> params;
        if (at_op("(")) {
          advance();
          while (!eof() && !at_op(")")) {
            if (at_op(",")) { advance(); continue; }
            if (cur().kind == TK_IDENT || cur().kind == TK_KEYWORD) {
              Node* p = mk(N_REF, cur().line); p->s = cur().value; advance();
              params.push_back(p);
            } else { advance(); }
            if (at_op(",")) advance();
          }
          if (at_op(")")) advance();
        }
        Node* body = parse_block();
        Node* fn = mk(N_FUNCTION, fl);
        fn->s = is_get ? (name + "_getter") : (name + "_setter");
        for (Node* p : params) fn->a.push_back(p);
        if (body) fn->body.push_back(body);
        if (is_get) getter = fn; else setter = fn;
      } else {
        // skip unknown token inside property block
        advance();
      }
    }
    if (at_op("}")) advance();
  }
  n->a.push_back(getter);
  n->a.push_back(setter);
  if (at_op(";")) advance();
  return n;
}

void print_ast(Node* n, int indent) {
  if (!n) { printf("%*s<null>\n", indent, ""); return; }
  const char* names[] = {"PROGRAM","BLOCK","VAR","EXPR_STMT","IF","WHILE","DO_WHILE","FOR","FOR_IN","FOR_OF","RETURN","BREAK","CONTINUE","FUNCTION","SWITCH","CASE","DEFAULT","TRY","CATCH","FINALLY","THROW","CLASS","INVALIDATE","PROPERTY","LITERAL","REF","THIS","SUPER","ARRAY","OBJECT","DICTIONARY","MEMBER","INDEX","CALL","OPT_CHAIN","NEW","BINOP","TERNARY","UNARY","POSTFIX","ASSIGN","REGEX","UNKNOWN_EXPR","SKIP_STMT","ERROR_STMT"};
  printf("%*s%s", indent, "", names[n->k]);
  if (!n->s.empty()) printf(" %s", n->s.c_str());
  if (n->k == N_LITERAL && !n->strval.empty()) printf(" %s", n->strval.c_str());
  printf("\n");
  for (Node* c : n->a) print_ast(c, indent + 2);
  for (Node* c : n->body) print_ast(c, indent + 2);
}

} // namespace tjs
} // namespace nfcast
