// nfcast-js: the syntax tree the parser hands to the compiler (nfcast_js_parse.cpp, nfcast_js_compile.cpp).
#pragma once
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace nfcast {
namespace js {

enum NodeType : unsigned char {
  // expressions
  N_NUM, N_STR, N_TEMPLATE, N_IDENT, N_THIS, N_SUPER, N_NULL, N_TRUE, N_FALSE, N_REGEX,
  N_ARRAY,     // k: elements (null: a hole), N_SPREAD
  N_OBJECT,    // k: N_PROP
  N_PROP,      // op: PropKind; flags: PF_*; a: key (N_STR / N_NUM, or any expression when computed); b: value
  N_FUNC,      // s: name; k: N_PARAM; a: body (N_BLOCK, or an expression for an arrow); flags: FF_*
  N_PARAM,     // a: target (N_IDENT or a pattern); b: default; flags: 1 = rest
  N_CLASS,     // s: name; a: heritage; b: constructor (N_FUNC or null); k: N_PROP members
  N_UNARY,     // op: Tok; a
  N_UPDATE,    // op: '+' / '-'; flags: 1 = prefix; a
  N_BINARY,    // op: Tok; a, b
  N_LOGICAL,   // op: '&' (&&), '|' (||), '?' (??); a, b
  N_ASSIGN,    // op: 0 (=), a binary Tok, or '&' '|' '?' (logical assignment); a: target, b: value; flags: 1 = the target was in parentheses
  N_COND,      // a ? b : c
  N_CALL,      // a: callee; k: arguments; flags: 1 = optional (?.())
  N_NEW,       // a: callee; k: arguments
  N_MEMBER,    // a.s; flags: 1 = optional
  N_INDEX,     // a[b]; flags: 1 = optional, 2 = a.#b (b: N_IDENT "#b", the class scope's variable holding the private name)
  N_SEQ,       // k
  N_SPREAD,    // ...a
  N_OPTCHAIN,  // a: a chain holding an optional link: a null link makes the whole chain undefined
  N_NEWTARGET, // new.target
  N_YIELD,     // a: the operand or null; flags: 1 = yield*
  N_AWAIT,     // a
  N_TAGGED,    // a: the tag; b: N_TEMPLATE (strs: the cooked strings, then the raw ones, then, if any, "x" for each cooked one that is undefined)
  // statements
  N_VAR,       // op: 'v' (var), 'l' (let), 'c' (const); k: N_DECL
  N_DECL,      // a: target; b: init
  N_FUNCDECL,  // a: N_FUNC
  N_CLASSDECL, // a: N_CLASS
  N_RETURN, N_IF, N_FOR, N_FORIN, N_FOROF /* flags: 1 = for await */, N_WHILE, N_DOWHILE, N_BREAK, N_CONTINUE, N_THROW,
  N_TRY,       // a: block; b: catch parameter (or null); c: catch block (or null); d: finally block (or null)
  N_SWITCH,    // a: discriminant; k: N_CASE
  N_CASE,      // a: test (null: default); k: statements
  N_BLOCK, N_EXPR, N_EMPTY,
  N_LABELED,   // s: label; a: statement
  N_WITH,      // a: the object; b: the statement
  N_HELPERCALL // s: a prelude helper; k: its arguments; flags 1: a truthy result is awaited
};

// PK_FIELD: a class field (b: the initializer or null); PK_STATIC_BLOCK: b is the block.
enum PropKind { PK_INIT, PK_GET, PK_SET, PK_METHOD, PK_SPREAD, PK_FIELD, PK_STATIC_BLOCK };
// PF_PRIVATE: the name (a: N_STR "#x") is a private one.
enum { PF_COMPUTED = 1, PF_STATIC = 2, PF_SHORTHAND = 4, PF_PRIVATE = 8 };
enum { FF_ARROW = 1, FF_METHOD = 2, FF_EXPR_BODY = 4, FF_CLASS_CTOR = 8, FF_DERIVED = 16, FF_STRICT = 32, FF_GENERATOR = 64, FF_ASYNC = 128,
       FF_EVAL_PARAMS = 256, FF_EVAL_BODY = 512 };  // a call written eval(...) in the parameters' defaults or the body

// Binary and unary operators are numbered by this enum (Node::op).
enum Tok : int {
  O_ADD = 256, O_SUB, O_MUL, O_DIV, O_MOD, O_POW, O_BAND, O_BOR, O_BXOR, O_SHL, O_SHR, O_USHR,
  O_EQ, O_NE, O_SEQ, O_SNE, O_LT, O_LE, O_GT, O_GE, O_IN, O_INSTANCEOF,
  O_NOT, O_NEG, O_PLUS, O_BNOT, O_TYPEOF, O_VOID, O_DELETE
};

struct Node {
  NodeType t{};
  int line = 0;
  int op = 0;
  int flags = 0;
  int src_pos = -1, src_end = -1;  // N_FUNC: its text in the source (bytes), when known
  double num = 0;
  std::u16string s;
  Node *a = nullptr, *b = nullptr, *c = nullptr, *d = nullptr;
  std::vector<Node*> k;
  std::vector<std::u16string> strs;  // N_TEMPLATE: the text between the substitutions (k)
};

// The "name" of an import or export that is a module's namespace: not well-formed, as an exported name (which may be "*") must be.
constexpr const char16_t* kNamespace = u"\xD800";

// A module's imports and exports (nfcast_js_module.cpp links them).
struct ModuleImport {
  std::u16string local, name;  // name "*": the module's namespace
  int request = 0;             // index in Ast::requests
  int line = 0;
};
struct ModuleExport {
  std::u16string exported;  // empty: export * from
  std::u16string local;     // a binding of this module, or
  std::u16string name;      // the name in module REQUEST ("*": its namespace)
  int request = -1;
  int line = 0;
};

struct Ast {
  static constexpr int kChunk = 128;
  std::vector<std::unique_ptr<Node[]>> chunks;
  int used = kChunk;
  Node* make() {
    if (used == kChunk) chunks.emplace_back(new Node[kChunk]), used = 0;
    return &chunks.back()[used++];
  }
  bool is_module = false, has_tla = false;  // has_tla: the module's body awaits at its top level
  bool has_tagged = false;
  std::vector<std::u16string> requests;
  std::vector<std::u16string> types;  // by request: its `type` import attribute
  std::vector<bool> deferred;  // by request: `import defer` (the same module imported both ways is two requests)
  std::vector<ModuleImport> imports;
  std::vector<ModuleExport> exports;
  Node* root = nullptr;  // N_BLOCK
  bool strict = false;
  std::string error;  // empty when the parse worked
  int error_line = 0;
};

// Where the program is parsed: a script, or eval code inside a function.
struct ParseContext {
  bool strict = false;      // the code around a direct eval is strict
  bool in_function = false; // new.target is allowed
  bool super_prop = false, super_call = false;  // super.x, super() are allowed
  bool no_arguments = false;  // in a class field's initializer
  bool module = false;      // module code: strict, import and export declarations, await at the top level
  std::size_t c_stack = 0;  // bytes of C stack the parser may recurse on (0: only the count of nested constructs limits it)
};

void parse_program(std::string_view src, Ast& ast, const ParseContext& where = ParseContext());

}  // namespace js
}  // namespace nfcast
