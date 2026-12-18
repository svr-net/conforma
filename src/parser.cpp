// Conforma - recursive-descent parser and the formatter (`fmt`).
//
// Grammar (informal; the formatter prints exactly this shape):
//
//   program  := item*
//   item     := import | const | space | actor | def | gate | defcal | config | struct | enum | stmt
//   import   := "import" STRING ";"
//   const    := "const" NAME [":" type] "=" expr ";"
//   struct   := "struct" NAME "{" (NAME ":" type [","])* "}"
//   enum     := "enum" NAME "{" (NAME ["(" type {"," type} ")"] [","])* "}"
//   space    := "space" NAME "{" (KEY ":" expr [","|";"])* "}"
//   config   := ("quantum" | "system") "{" (KEY ":" expr [","|";"])* "}"
//   actor    := "actor" NAME ["[" KEY ":" expr {"," ...} "]"] "{" member* "}"
//   member   := "state" NAME ":" type "=" expr ";"
//             | "on" NAME "(" params ")" ["->" type] ["with" effects] block
//             | "on" ("activate" | "passivate") block
//             | "on" "failure" "(" NAME "," NAME ")" block
//   def      := "def" NAME "(" params ")" ["->" type] ["with" effects] block
//   params   := [["inout"] NAME ":" type {"," ["inout"] NAME ":" type}]
//   gate     := "gate" NAME "(" NAME [":" type] {"," ...} ")" block
//   defcal   := "defcal" NAME ["(" NAME {"," NAME} ")"] "[" KEY ":" expr ... "]" (";" | block)
//   stmt     := "let" NAME [":" type] ["=" expr] ";"  |  "var" NAME [":" type] "=" expr ";"
//             | place assign expr ";"  |  "if" "(" expr ")" block ["else" (block | if)]
//             | "break" ";"  |  "continue" ";"
//             | "match" "(" expr ")" "{" (pattern "=>" block [","])* "}"
//             | "while" "(" expr ")" block  |  "for" NAME "in" expr [".." expr] block
//             | "return" [expr] ";"  |  "reset" operands ";"  |  "delay" postfix operands ";"
//             | "barrier" operands ";"  |  "box" "[" "duration" ":" expr "]" block
//             | "channel" NAME "(" expr ")" operands ";"
//             | {modifier "@"} NAME ["(" args ")"] operands ";"          (gate application)
//             | expr "!" NAME "(" args ")" ";"                           (tell)
//             | expr ";"
//   place    := NAME {"[" expr "]" | "." NAME}
//   assign   := "=" | "+=" | "-=" | "*=" | "/=" | "%=" | "&=" | "|=" | "^=" | "<<=" | ">>="
//   pattern  := NAME ["(" NAME {"," NAME} ")"] | "_"
//   modifier := ("ctrl" | "negctrl") ["(" expr ")"] | "inv" | "pow" "(" expr ")"
//   expr     := or;  or := and {"||" and};  and := cmp {"&&" cmp}
//   cmp      := sim [("==" | "!=" | "<" | "<=" | ">" | ">=") sim];  sim := bitor ["~" bitor]
//   bitor    := bitxor {"|" bitxor};  bitxor := bitand {"^" bitand};  bitand := shift {"&" shift}
//   shift    := add {("<<" | ">>") add}
//   add      := mul {("+" | "-") mul};  mul := unary {("*" | "/" | "%") unary}
//   unary    := ("-" | "!" | "~") unary | "measure" unary | "await" unary | "try" unary | "inout" place | postfix
//   postfix  := primary {"(" callargs ")" | "[" expr "]" | "." NAME | "?" NAME "(" args ")"}
//   callargs := [NAME ":"] expr {"," [NAME ":"] expr}
//   primary  := literal | NAME | "(" expr ")" | "[" args "]" | "durationof" "(" block ")"
//
// A statement is a gate application when it starts with a modifier, with
// NAME NAME, or with NAME "(" ... ")" NAME: none of these can start an
// expression, so gate names need not be reserved words.
#include <algorithm>
#include <cstdio>

#include "conforma/ast.hpp"
#include "conforma/common.hpp"

namespace conforma {

namespace ast {

std::string TypeRef::str() const {
  if (name.empty()) return "";
  if (is_fn) {
    std::string out = "Fn(";
    for (std::size_t i = 0; i < fn_params.size(); ++i) out += (i == 0 ? "" : ", ") + fn_params[i].str();
    return out + ")" + (elem ? " -> " + elem->str() : "");
  }
  if (!args.empty()) {
    std::string out = name + "<";
    for (std::size_t i = 0; i < args.size(); ++i) out += (i == 0 ? "" : ", ") + args[i].str();
    return out + ">";
  }
  if (!arg.empty()) return name + "<" + arg + ">";
  if (n >= 0) return name + "<" + std::to_string(n) + ">";
  if (elem && elem2) return name + "<" + elem->str() + ", " + elem2->str() + ">";
  if (elem) return name + "<" + elem->str() + ">";
  return name;
}

}  // namespace ast

namespace {

using namespace ast;

bool is_keyword(std::string_view text) noexcept {
  static const char* const kWords[] = {"let",   "var",     "if",    "else",  "while",  "for",    "in",
                                       "return", "true",   "false", "measure", "reset", "delay",  "barrier",
                                       "box",   "await",   "def",   "gate",  "defcal", "space",  "actor",
                                       "state", "on",      "with",  "channel", "durationof", "break", "continue",
                                       "match", "struct",  "enum",  "try",   "fn"};
  for (const char* word : kWords) {
    if (text == word) return true;
  }
  return false;
}

class Parser {
 public:
  Parser(std::vector<Token> tokens, std::vector<Diagnostic>& diagnostics)
      : toks_(std::move(tokens)), diags_(diagnostics) {}

  std::unique_ptr<Program> program() {
    auto prog = std::make_unique<Program>();
    while (!at_end()) {
      const std::size_t before = pos_;
      Item item;
      item.comments = peek().comments;
      try {
        parse_item(item);
        prog->items.push_back(std::move(item));
      } catch (const Bail&) {
        synchronize();
      }
      if (pos_ == before) ++pos_;  // never loop on one token
    }
    prog->trailing_comments = peek().comments;
    return prog;
  }

 private:
  struct Bail {};

  // --- token helpers ---------------------------------------------------------
  const Token& peek(std::size_t ahead = 0) const {
    const std::size_t index = pos_ + ahead < toks_.size() ? pos_ + ahead : toks_.size() - 1;
    return toks_[index];
  }
  bool at_end() const { return peek().kind == Token::Kind::End; }
  bool is_punct(std::string_view text, std::size_t ahead = 0) const {
    const Token& t = peek(ahead);
    return t.kind == Token::Kind::Punct && t.text == text;
  }
  bool is_word(std::string_view text, std::size_t ahead = 0) const {
    const Token& t = peek(ahead);
    return t.kind == Token::Kind::Ident && t.text == text;
  }
  bool is_name(std::size_t ahead = 0) const {
    const Token& t = peek(ahead);
    return t.kind == Token::Kind::Ident && !is_keyword(t.text);
  }
  Token take() { return toks_[pos_ < toks_.size() - 1 ? pos_++ : pos_]; }
  bool accept(std::string_view punct) {
    if (!is_punct(punct)) return false;
    ++pos_;
    return true;
  }
  bool accept_word(std::string_view word) {
    if (!is_word(word)) return false;
    ++pos_;
    return true;
  }

  static std::string describe(const Token& t) {
    switch (t.kind) {
      case Token::Kind::End: return "the end of the file";
      case Token::Kind::String: return "the string \"" + t.text + "\"";
      default: return "`" + t.text + "`";
    }
  }

  [[noreturn]] void fail(const Token& at, std::string code, std::string message, std::string hint = {}) {
    Diagnostic d;
    d.code = std::move(code);
    d.message = std::move(message);
    d.span = at.span;
    d.hint = std::move(hint);
    diags_.push_back(std::move(d));
    throw Bail{};
  }

  void expect(std::string_view punct, std::string_view where) {
    if (accept(punct)) return;
    fail(peek(), "E0201",
         "expected `" + std::string(punct) + "` " + std::string(where) + ", found " + describe(peek()));
  }
  void expect_word(std::string_view word, std::string_view where) {
    if (accept_word(word)) return;
    fail(peek(), "E0201", "expected `" + std::string(word) + "` " + std::string(where) + ", found " + describe(peek()));
  }
  Token expect_name(std::string_view what) {
    if (is_name()) return take();
    if (peek().kind == Token::Kind::Ident) {
      fail(peek(), "E0202", "`" + peek().text + "` is a reserved word and cannot be " + std::string(what));
    }
    fail(peek(), "E0201", "expected " + std::string(what) + ", found " + describe(peek()));
  }

  /// Skips to the start of the next statement after a syntax error.
  void synchronize() {
    int depth = 0;
    while (!at_end()) {
      if (is_punct("{")) ++depth;
      if (is_punct("}")) {
        if (depth == 0) {
          ++pos_;
          return;
        }
        --depth;
      }
      if (is_punct(";") && depth == 0) {
        ++pos_;
        return;
      }
      ++pos_;
    }
  }

  /// Index just past the `)` matching the `(` at `ahead`, or 0 if unbalanced.
  std::size_t after_parens(std::size_t ahead) const {
    int depth = 0;
    for (std::size_t k = ahead; pos_ + k < toks_.size(); ++k) {
      if (is_punct("(", k)) ++depth;
      if (is_punct(")", k) && --depth == 0) return k + 1;
      if (peek(k).kind == Token::Kind::End || is_punct(";", k) || is_punct("{", k)) break;
    }
    return 0;
  }

  // --- items -------------------------------------------------------------------
  void parse_item(Item& item) {
    if (is_word("space") && is_name(1)) {
      item.kind = Item::Kind::Space;
      item.space = parse_space();
    } else if (is_word("actor")) {
      item.kind = Item::Kind::Actor;
      item.actor = parse_actor();
    } else if (is_word("import") && peek(1).kind == Token::Kind::String) {
      item.kind = Item::Kind::Import;
      item.import = std::make_unique<ImportDecl>();
      item.import->span = take().span;
      item.import->path = take().text;
      expect(";", "after the import");
    } else if (is_word("const") && is_name(1) && (is_punct(":", 2) || is_punct("=", 2))) {
      item.kind = Item::Kind::Const;
      item.constant = std::make_unique<ConstDecl>();
      (void)take();
      const Token name = expect_name("a constant's name");
      item.constant->name = name.text;
      item.constant->span = name.span;
      if (accept(":")) item.constant->type = parse_type();
      expect("=", "a constant needs its value: `const " + name.text + " = ...;`");
      item.constant->init = parse_expr();
      expect(";", "after the constant");
    } else if (is_word("def")) {
      item.func = std::make_unique<FuncDecl>(parse_func(true));
      const bool takes_fn = std::any_of(item.func->params.begin(), item.func->params.end(), [](const Param& p) { return p.type.is_fn; });
      item.kind = item.func->type_params.empty() && !takes_fn ? Item::Kind::Func : Item::Kind::Generic;
      item.comments.clear();  // the function carries them
    } else if (is_word("struct")) {
      item.kind = Item::Kind::Struct;
      item.record = parse_struct();
    } else if (is_word("enum")) {
      item.kind = Item::Kind::Enum;
      item.choice = parse_enum();
    } else if (is_word("gate")) {
      item.kind = Item::Kind::Gate;
      item.gate = parse_gate();
    } else if (is_word("defcal")) {
      item.kind = Item::Kind::Defcal;
      item.defcal = parse_defcal();
    } else if ((is_word("quantum") || is_word("system")) && is_punct("{", 1)) {
      item.kind = Item::Kind::Config;
      item.config = std::make_unique<ConfigDecl>();
      item.config->span = peek().span;
      item.config->section = take().text;
      item.config->props = parse_props("{", "}");
    } else {
      item.kind = Item::Kind::Stmt;
      item.stmt = parse_stmt();
      item.comments.clear();  // the statement carries them
    }
  }

  /// `open KEY: expr {sep KEY: expr} close`, separators `,` or `;`, optional at the end.
  std::vector<KeyValue> parse_props(std::string_view open, std::string_view close) {
    expect(open, "to open the settings");
    std::vector<KeyValue> props;
    while (!is_punct(close)) {
      if (at_end()) fail(peek(), "E0203", "the settings are not closed with `" + std::string(close) + "`");
      KeyValue kv;
      kv.span = peek().span;
      kv.key = expect_name("a setting name").text;
      expect(":", "after the setting name");
      kv.value = parse_expr();
      props.push_back(std::move(kv));
      if (!accept(",") && !accept(";")) break;
    }
    expect(close, "to close the settings");
    return props;
  }

  std::unique_ptr<SpaceDecl> parse_space() {
    auto decl = std::make_unique<SpaceDecl>();
    decl->span = take().span;  // space
    decl->name = expect_name("a space name").text;
    decl->props = parse_props("{", "}");
    return decl;
  }

  /// The `>` that closes a type argument. `List<List<Int>>` ends in the one token `>>`
  /// (and `Option<Int>= ...` in `>=`): the first character is taken, the rest stays.
  void close_angle() {
    if (accept(">")) return;
    if (is_punct(">>") || is_punct(">=") || is_punct(">>=")) {
      Token& t = toks_[pos_];
      t.text.erase(0, 1);
      ++t.span.col;
      --t.span.len;
      return;
    }
    expect(">", "to close the type argument");
  }

  TypeRef parse_type() {
    TypeRef type;
    const Token name = expect_name("a type");
    type.name = name.text;
    type.span = name.span;
    if (type.name == "Fn" && accept("(")) {  // Fn(Int, String) -> Bool
      type.is_fn = true;
      while (!is_punct(")")) {
        type.fn_params.push_back(parse_type());
        if (!accept(",")) break;
      }
      expect(")", "to close the types the function takes");
      if (accept("->")) type.elem = std::make_shared<TypeRef>(parse_type());
      return type;
    }
    if (accept("<")) {
      if (peek().kind == Token::Kind::Int) {
        type.n = static_cast<int>(take().integer);
      } else if (type.name == "List" || type.name == "Future" || type.name == "Option") {
        type.elem = std::make_shared<TypeRef>(parse_type());
      } else if (type.name == "Map" || type.name == "Result") {
        type.elem = std::make_shared<TypeRef>(parse_type());
        expect(",", "between the two type arguments of `" + type.name + "`");
        type.elem2 = std::make_shared<TypeRef>(parse_type());
      } else if (type.name == "Point" || type.name == "Hit" || type.name == "Route" || type.name == "Actor") {
        type.arg = expect_name("a name inside `<` `>`").text;
      } else {  // Pair<Int, String>: a struct or an enum with type parameters, and the types it is used with
        do {
          type.args.push_back(parse_type());
        } while (accept(","));
      }
      close_angle();
    }
    return type;
  }

  /// `<A, B>` after the name of a function, a struct or an enum: the names that stand for types.
  std::vector<std::string> parse_type_params() {
    std::vector<std::string> names;
    do {
      const Token param = expect_name("a name that stands for a type");
      if (std::find(names.begin(), names.end(), param.text) != names.end()) {
        fail(param, "E0305", "`" + param.text + "` stands for a type twice");
      }
      names.push_back(param.text);
    } while (accept(","));
    expect(">", "to close the names that stand for types");
    return names;
  }

  std::unique_ptr<StructDecl> parse_struct() {
    auto decl = std::make_unique<StructDecl>();
    take();  // struct
    const Token name = expect_name("a struct name");
    decl->name = name.text;
    decl->span = name.span;
    if (accept("<")) decl->type_params = parse_type_params();
    expect("{", "to open the struct");
    while (!is_punct("}")) {
      if (at_end()) fail(peek(), "E0203", "the struct `" + decl->name + "` is not closed with `}`");
      Param field;
      const Token fname = expect_name("a field name");
      field.name = fname.text;
      field.span = fname.span;
      expect(":", "after the field name");
      field.type = parse_type();
      decl->fields.push_back(std::move(field));
      if (!accept(",") && !accept(";")) break;
    }
    expect("}", "to close the struct");
    return decl;
  }

  std::unique_ptr<EnumDecl> parse_enum() {
    auto decl = std::make_unique<EnumDecl>();
    take();  // enum
    const Token name = expect_name("an enum name");
    decl->name = name.text;
    decl->span = name.span;
    if (accept("<")) decl->type_params = parse_type_params();
    expect("{", "to open the enum");
    while (!is_punct("}")) {
      if (at_end()) fail(peek(), "E0203", "the enum `" + decl->name + "` is not closed with `}`");
      VariantDecl variant;
      const Token vname = expect_name("a variant name");
      variant.name = vname.text;
      variant.span = vname.span;
      if (accept("(")) {
        while (!is_punct(")")) {
          variant.fields.push_back(parse_type());
          if (!accept(",")) break;
        }
        expect(")", "to close what the variant holds");
      }
      decl->variants.push_back(std::move(variant));
      if (!accept(",") && !accept(";")) break;
    }
    expect("}", "to close the enum");
    return decl;
  }

  std::vector<Param> parse_params(bool types_required) {
    std::vector<Param> params;
    expect("(", "to open the parameter list");
    while (!is_punct(")")) {
      Param p;
      // `inout` is a word of its own only in front of a name: `inout xs: List<Int>`.
      if (is_word("inout") && is_name(1)) {
        if (!types_required) fail(peek(), "E0320", "only a function takes an `inout` parameter");
        take();
        p.inout = true;
      }
      const Token name = expect_name("a parameter name");
      p.name = name.text;
      p.span = name.span;
      if (accept(":")) {
        p.type = parse_type();
      } else if (types_required) {
        fail(peek(), "E0204", "the parameter `" + p.name + "` needs a type", "write `" + p.name + ": Int`, for example");
      }
      params.push_back(std::move(p));
      if (!accept(",")) break;
    }
    expect(")", "to close the parameter list");
    return params;
  }

  void parse_effects(FuncDecl& fn) {
    if (!accept_word("with")) return;
    fn.has_effects = true;
    do {
      const Token name = expect_name("an effect name");
      unsigned effect = kPure;
      if (!parse_effect(name.text, effect)) {
        fail(name, "E0205", "`" + name.text + "` is not an effect",
             "the effects are pure, actor_io, approx_route, quantum_stochastic and io");
      }
      fn.effects |= effect;
    } while (accept(","));
  }

  FuncDecl parse_func(bool is_def) {
    FuncDecl fn;
    fn.comments = peek().comments;
    fn.span = take().span;  // def / on
    const Token name = expect_name(is_def ? "a function name" : "a message name");
    fn.name = name.text;
    fn.span = name.span;
    if (is_def && is_punct(".") && is_name(1)) {  // def Tally.note(...): a function of the type
      take();
      fn.name += "." + take().text;
    }
    if (is_def && accept("<")) fn.type_params = parse_type_params();  // def first<T>(xs: List<T>)
    if (!is_def && (fn.name == "activate" || fn.name == "passivate") && is_punct("{")) {
      fn.body = parse_block();
      return fn;
    }
    if (!is_def && fn.name == "failure") {
      expect("(", "after `on failure`");
      for (int i = 0; i < 2; ++i) {
        Param p;
        const Token param = expect_name("a parameter name");
        p.name = param.text;
        p.span = param.span;
        p.type.name = "String";
        fn.params.push_back(std::move(p));
        if (i == 0) expect(",", "between the two parameters of `on failure`");
      }
      expect(")", "to close `on failure(child, error)`");
      fn.ret.name = "String";
      fn.body = parse_block();
      return fn;
    }
    fn.params = parse_params(true);
    if (accept("->")) fn.ret = parse_type();
    parse_effects(fn);
    fn.body = parse_block();
    return fn;
  }

  std::unique_ptr<ActorDecl> parse_actor() {
    auto decl = std::make_unique<ActorDecl>();
    decl->span = take().span;  // actor
    const Token name = expect_name("an actor type name");
    decl->name = name.text;
    decl->span = name.span;
    if (is_punct("[")) decl->options = parse_props("[", "]");
    expect("{", "to open the actor");
    while (!is_punct("}")) {
      if (at_end()) fail(peek(), "E0203", "the actor `" + decl->name + "` is not closed with `}`");
      if (is_word("state")) {
        StateDecl state;
        state.comments = peek().comments;
        take();
        const Token sname = expect_name("a state variable name");
        state.name = sname.text;
        state.span = sname.span;
        expect(":", "after the state variable name");
        state.type = parse_type();
        expect("=", "(a state variable needs its initial value)");
        state.init = parse_expr();
        expect(";", "after the state variable");
        decl->state.push_back(std::move(state));
      } else if (is_word("on")) {
        decl->handlers.push_back(parse_func(false));
      } else {
        fail(peek(), "E0206", "expected `state` or `on` inside an actor, found " + describe(peek()));
      }
    }
    decl->trailing_comments = peek().comments;
    take();  // }
    return decl;
  }

  std::unique_ptr<GateDecl> parse_gate() {
    auto decl = std::make_unique<GateDecl>();
    take();  // gate
    const Token name = expect_name("a gate name");
    decl->name = name.text;
    decl->span = name.span;
    decl->params = parse_params(false);
    decl->body = parse_block();
    return decl;
  }

  std::unique_ptr<DefcalDecl> parse_defcal() {
    auto decl = std::make_unique<DefcalDecl>();
    take();  // defcal
    const Token name = expect_name("a gate name");
    decl->name = name.text;
    decl->span = name.span;
    if (is_punct("(")) decl->params = parse_params(false);
    decl->props = parse_props("[", "]");
    if (is_punct("{")) {
      decl->body = std::make_unique<Block>(parse_block());
    } else {
      expect(";", "after the calibration");
    }
    return decl;
  }

  // --- statements ----------------------------------------------------------------
  Block parse_block() {
    Block block;
    block.span = peek().span;
    expect("{", "to open a block");
    while (!is_punct("}")) {
      if (at_end()) fail(peek(), "E0203", "this block is not closed with `}`");
      const std::size_t before = pos_;
      try {
        block.stmts.push_back(parse_stmt());
      } catch (const Bail&) {
        synchronize_in_block();
      }
      if (pos_ == before) ++pos_;
    }
    block.trailing_comments = peek().comments;
    take();  // }
    return block;
  }

  /// Like synchronize, but leaves the `}` that closes the enclosing block.
  void synchronize_in_block() {
    int depth = 0;
    while (!at_end()) {
      if (is_punct("{")) ++depth;
      if (is_punct("}")) {
        if (depth == 0) return;
        --depth;
        if (depth == 0) {
          ++pos_;
          return;
        }
      }
      if (is_punct(";") && depth == 0) {
        ++pos_;
        return;
      }
      ++pos_;
    }
  }

  bool starts_modifier() const {
    if (!(is_word("ctrl") || is_word("negctrl") || is_word("inv") || is_word("pow"))) return false;
    if (is_punct("@", 1)) return true;
    if (!is_punct("(", 1)) return false;
    const std::size_t after = after_parens(1);
    return after != 0 && is_punct("@", after);
  }

  bool starts_gate() const {
    if (starts_modifier()) return true;
    if (!is_name()) return false;
    if (is_name(1)) return true;
    if (!is_punct("(", 1)) return false;
    const std::size_t after = after_parens(1);
    return after != 0 && is_name(after);
  }

  std::vector<ExprPtr> parse_operands() {
    std::vector<ExprPtr> operands;
    do {
      operands.push_back(parse_postfix());
    } while (accept(","));
    return operands;
  }

  std::vector<ExprPtr> parse_args(std::string_view close) {
    std::vector<ExprPtr> args;
    while (!is_punct(close)) {
      args.push_back(parse_expr());
      if (!accept(",")) break;
    }
    expect(close, "to close the list");
    return args;
  }

  std::unique_ptr<Stmt> parse_gate_stmt(std::unique_ptr<Stmt> stmt) {
    stmt->kind = Stmt::Kind::Gate;
    while (starts_modifier()) {
      Modifier mod;
      mod.span = peek().span;
      const std::string word = take().text;
      mod.kind = word == "ctrl" ? Modifier::Kind::Ctrl
                 : word == "negctrl" ? Modifier::Kind::NegCtrl
                 : word == "inv" ? Modifier::Kind::Inv
                                 : Modifier::Kind::Pow;
      if (accept("(")) {
        mod.arg = parse_expr();
        expect(")", "to close the modifier's argument");
      }
      expect("@", "after the modifier");
      stmt->mods.push_back(std::move(mod));
    }
    const Token name = expect_name("a gate name");
    stmt->name = name.text;
    if (stmt->mods.empty()) stmt->span = name.span;
    if (accept("(")) stmt->args = parse_args(")");
    stmt->operands = parse_operands();
    expect(";", "after the gate application");
    return stmt;
  }

  std::unique_ptr<Stmt> parse_stmt() {
    depth_ = 0;  // an earlier syntax error may have left the counter raised
    auto stmt = std::make_unique<Stmt>();
    stmt->comments = peek().comments;
    stmt->span = peek().span;
    if (is_word("let") || is_word("var")) {
      stmt->kind = take().text == "let" ? Stmt::Kind::Let : Stmt::Kind::Var;
      stmt->name = expect_name("a variable name").text;
      if (accept(":")) stmt->type = parse_type();
      if (accept("=")) {
        stmt->value = parse_expr();
      } else if (stmt->kind == Stmt::Kind::Var) {
        fail(peek(), "E0207", "`var " + stmt->name + "` needs an initial value");
      }
      expect(";", "after the declaration");
    } else if (accept_word("if")) {
      stmt->kind = Stmt::Kind::If;
      expect("(", "after `if`");
      stmt->value = parse_expr();
      expect(")", "to close the condition");
      stmt->body = std::make_unique<Block>(parse_block());
      if (accept_word("else")) {
        if (is_word("if")) {
          auto nested = std::make_unique<Block>();
          nested->span = peek().span;
          nested->stmts.push_back(parse_stmt());
          stmt->orelse = std::move(nested);
        } else {
          stmt->orelse = std::make_unique<Block>(parse_block());
        }
      }
    } else if (accept_word("while")) {
      stmt->kind = Stmt::Kind::While;
      expect("(", "after `while`");
      stmt->value = parse_expr();
      expect(")", "to close the condition");
      stmt->body = std::make_unique<Block>(parse_block());
    } else if (accept_word("for")) {
      stmt->name = expect_name("a loop variable").text;
      expect_word("in", "after the loop variable");
      stmt->value = parse_expr();
      if (accept("..")) {
        stmt->kind = Stmt::Kind::ForRange;
        stmt->value2 = parse_expr();
      } else {
        stmt->kind = Stmt::Kind::ForIn;
      }
      stmt->body = std::make_unique<Block>(parse_block());
    } else if (accept_word("return")) {
      stmt->kind = Stmt::Kind::Return;
      if (!is_punct(";")) stmt->value = parse_expr();
      expect(";", "after `return`");
    } else if (accept_word("break")) {
      stmt->kind = Stmt::Kind::Break;
      expect(";", "after `break`");
    } else if (accept_word("continue")) {
      stmt->kind = Stmt::Kind::Continue;
      expect(";", "after `continue`");
    } else if (accept_word("match")) {
      stmt->kind = Stmt::Kind::Match;
      expect("(", "after `match`");
      stmt->value = parse_expr();
      expect(")", "to close the value of `match`");
      expect("{", "to open the cases of `match`");
      while (!is_punct("}")) {
        if (at_end()) fail(peek(), "E0203", "this `match` is not closed with `}`");
        MatchArm arm;
        arm.comments = peek().comments;
        arm.span = peek().span;
        if (peek().kind != Token::Kind::Ident || (is_keyword(peek().text))) {
          fail(peek(), "E0201", "expected a variant name or `_` to start a case, found " + describe(peek()));
        }
        arm.variant = take().text;
        if (accept("(")) {
          arm.has_binds = true;
          while (!is_punct(")")) {
            arm.binds.push_back(expect_name("a name for the value the variant holds").text);
            if (!accept(",")) break;
          }
          expect(")", "to close the names of the case");
        }
        expect("=>", "after the case");
        arm.body = std::make_unique<Block>(parse_block());
        accept(",");
        stmt->arms.push_back(std::move(arm));
      }
      take();  // }
    } else if (accept_word("reset")) {
      stmt->kind = Stmt::Kind::Reset;
      stmt->operands = parse_operands();
      expect(";", "after `reset`");
    } else if (accept_word("delay")) {
      stmt->kind = Stmt::Kind::Delay;
      if (accept("[")) {  // OpenQASM's form: delay[50ns] q;
        stmt->value = parse_expr();
        expect("]", "to close the duration of `delay`");
      } else {
        stmt->value = parse_postfix();
      }
      stmt->operands = parse_operands();
      expect(";", "after `delay`");
    } else if (accept_word("barrier")) {
      stmt->kind = Stmt::Kind::Barrier;
      stmt->operands = parse_operands();
      expect(";", "after `barrier`");
    } else if (accept_word("box")) {
      stmt->kind = Stmt::Kind::Box;
      expect("[", "after `box`");
      expect_word("duration", "inside `box [...]`");
      expect(":", "after `duration`");
      stmt->value = parse_expr();
      expect("]", "to close `box [duration: ...]`");
      stmt->body = std::make_unique<Block>(parse_block());
    } else if (accept_word("channel")) {
      stmt->kind = Stmt::Kind::Channel;
      stmt->name = expect_name("a channel name").text;
      expect("(", "after the channel name");
      stmt->value = parse_expr();
      expect(")", "to close the channel's parameter");
      stmt->operands = parse_operands();
      expect(";", "after the channel");
    } else if (starts_gate()) {
      return parse_gate_stmt(std::move(stmt));
    } else {
      stmt->value = parse_expr();
      static const char* const kAssign[] = {"=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>="};
      for (const char* op : kAssign) {
        if (!is_punct(op)) continue;
        const Token at = take();
        stmt->kind = Stmt::Kind::Assign;
        stmt->op = at.text.substr(0, at.text.size() - 1);  // empty for `=`
        if (stmt->value->kind == Expr::Kind::Ident) {
          stmt->name = stmt->value->text;
        } else if (stmt->value->kind == Expr::Kind::Index || stmt->value->kind == Expr::Kind::Field) {
          stmt->target = std::move(stmt->value);
        } else {
          fail(at, "E0211", "the left side of `" + at.text + "` is not something that can be assigned",
               "a variable, an item `xs[i]`, a field `s.name`, an entry `m[key]`, or a chain of these");
        }
        stmt->value = parse_expr();
        expect(";", "after the assignment");
        return stmt;
      }
      if (is_punct("!") && is_name(1) && is_punct("(", 2)) {
        take();  // !
        stmt->kind = Stmt::Kind::Tell;
        stmt->name = take().text;
        take();  // (
        stmt->args = parse_args(")");
      }
      expect(";", "after the statement");
    }
    return stmt;
  }

  // --- expressions ---------------------------------------------------------------
  static ExprPtr make(Expr::Kind kind, Span span) {
    auto e = std::make_unique<Expr>();
    e->kind = kind;
    e->span = span;
    return e;
  }

  static ExprPtr binary(std::string op, ExprPtr lhs, ExprPtr rhs) {
    auto e = make(Expr::Kind::Binary, lhs->span);
    e->span.len = rhs->span.line == lhs->span.line ? rhs->span.col + rhs->span.len - lhs->span.col : lhs->span.len;
    e->text = std::move(op);
    e->args.push_back(std::move(lhs));
    e->args.push_back(std::move(rhs));
    return e;
  }

  ExprPtr parse_expr() {
    if (++depth_ > 200) fail(peek(), "E0208", "this expression is nested too deeply");
    ExprPtr e = parse_or();
    --depth_;
    return e;
  }

  ExprPtr parse_or() {
    ExprPtr lhs = parse_and();
    while (is_punct("||")) {
      take();
      lhs = binary("||", std::move(lhs), parse_and());
    }
    return lhs;
  }

  ExprPtr parse_and() {
    ExprPtr lhs = parse_cmp();
    while (is_punct("&&")) {
      take();
      lhs = binary("&&", std::move(lhs), parse_cmp());
    }
    return lhs;
  }

  ExprPtr parse_cmp() {
    ExprPtr lhs = parse_sim();
    for (const char* op : {"==", "!=", "<=", ">=", "<", ">"}) {
      if (is_punct(op)) {
        take();
        return binary(op, std::move(lhs), parse_sim());
      }
    }
    return lhs;
  }

  ExprPtr parse_sim() {
    ExprPtr lhs = parse_bitor();
    if (is_punct("~")) {
      take();
      return binary("~", std::move(lhs), parse_bitor());
    }
    return lhs;
  }

  ExprPtr parse_bitor() {
    ExprPtr lhs = parse_bitxor();
    while (is_punct("|")) {
      take();
      lhs = binary("|", std::move(lhs), parse_bitxor());
    }
    return lhs;
  }

  ExprPtr parse_bitxor() {
    ExprPtr lhs = parse_bitand();
    while (is_punct("^")) {
      take();
      lhs = binary("^", std::move(lhs), parse_bitand());
    }
    return lhs;
  }

  ExprPtr parse_bitand() {
    ExprPtr lhs = parse_shift();
    while (is_punct("&")) {
      take();
      lhs = binary("&", std::move(lhs), parse_shift());
    }
    return lhs;
  }

  ExprPtr parse_shift() {
    ExprPtr lhs = parse_add();
    while (is_punct("<<") || is_punct(">>")) {
      const std::string op = take().text;
      lhs = binary(op, std::move(lhs), parse_add());
    }
    return lhs;
  }

  ExprPtr parse_add() {
    ExprPtr lhs = parse_mul();
    while (is_punct("+") || is_punct("-")) {
      const std::string op = take().text;
      lhs = binary(op, std::move(lhs), parse_mul());
    }
    return lhs;
  }

  ExprPtr parse_mul() {
    ExprPtr lhs = parse_unary();
    while (is_punct("*") || is_punct("/") || is_punct("%")) {
      const std::string op = take().text;
      lhs = binary(op, std::move(lhs), parse_unary());
    }
    return lhs;
  }

  ExprPtr parse_unary() {
    if (++depth_ > 200) fail(peek(), "E0208", "this expression is nested too deeply");
    ExprPtr result;
    if (is_punct("-") || is_punct("!") || is_punct("~")) {
      const Token op = take();
      result = make(Expr::Kind::Unary, op.span);
      result->text = op.text;
      result->args.push_back(parse_unary());
    } else if (is_word("measure") || is_word("await") || is_word("try")) {
      const Token op = take();
      result = make(op.text == "measure" ? Expr::Kind::Measure : op.text == "await" ? Expr::Kind::Await : Expr::Kind::Try,
                    op.span);
      result->args.push_back(parse_unary());
    } else if (is_word("inout") && is_name(1)) {  // `fill(inout buffer, 64)`: two names in a row are nothing else
      const Token op = take();
      result = make(Expr::Kind::InOut, op.span);
      result->args.push_back(parse_postfix());
    } else {
      result = parse_postfix();
    }
    --depth_;
    return result;
  }

  /// The arguments of a call, after its `(`; the `)` is taken.
  void parse_call_args(Expr& call) {
    bool named = false;
    while (!is_punct(")")) {
      if (is_name() && is_punct(":", 1)) {  // Fact(subject: "a", weight: 2)
        call.names.push_back(take().text);
        take();  // :
        named = true;
      } else {
        call.names.emplace_back();
      }
      call.args.push_back(parse_expr());
      if (!accept(",")) break;
    }
    expect(")", "to close the list");
    if (!named) call.names.clear();
  }

  ExprPtr parse_postfix() {
    ExprPtr e = parse_primary();
    for (;;) {
      if (is_punct("(") && e->kind == Expr::Kind::Ident) {
        take();
        auto call = make(Expr::Kind::Call, e->span);
        call->text = e->text;
        parse_call_args(*call);
        e = std::move(call);
      } else if (is_punct(".") && is_name(1) && is_punct("(", 2)) {  // x.name(args): x is the first argument
        take();
        auto call = make(Expr::Kind::Call, e->span);
        call->text = take().text;
        call->method = 1;
        take();  // (
        call->args.push_back(std::move(e));
        call->names.emplace_back();
        parse_call_args(*call);
        e = std::move(call);
      } else if (is_punct("[")) {
        take();
        auto index = make(Expr::Kind::Index, e->span);
        index->args.push_back(std::move(e));
        index->args.push_back(parse_expr());
        expect("]", "to close the index");
        e = std::move(index);
      } else if (is_punct(".") && peek(1).kind == Token::Kind::Ident) {  // a field may be spelt like a reserved word: p.space
        take();
        auto field = make(Expr::Kind::Field, e->span);
        field->text = take().text;
        field->args.push_back(std::move(e));
        e = std::move(field);
      } else if (is_punct("?") && is_name(1) && is_punct("(", 2)) {
        take();
        auto ask = make(Expr::Kind::Ask, e->span);
        ask->text = take().text;
        take();  // (
        ask->args.push_back(std::move(e));
        for (ExprPtr& arg : parse_args(")")) ask->args.push_back(std::move(arg));
        e = std::move(ask);
      } else {
        return e;
      }
    }
  }

  ExprPtr parse_primary() {
    const Token& t = peek();
    switch (t.kind) {
      case Token::Kind::Int: {
        auto e = make(Expr::Kind::Int, t.span);
        e->integer = t.integer;
        e->number = t.number;
        e->text = t.text;
        take();
        return e;
      }
      case Token::Kind::Float:
      case Token::Kind::Duration:
      case Token::Kind::Angle: {
        auto e = make(t.kind == Token::Kind::Float ? Expr::Kind::Float
                      : t.kind == Token::Kind::Duration ? Expr::Kind::Duration
                                                        : Expr::Kind::Angle,
                      t.span);
        e->number = t.number;
        e->text = t.text;
        take();
        return e;
      }
      case Token::Kind::String: {
        auto e = make(Expr::Kind::String, t.span);
        e->text = t.text;
        take();
        return e;
      }
      case Token::Kind::Ident: {
        if (t.text == "true" || t.text == "false") {
          auto e = make(Expr::Kind::Bool, t.span);
          e->boolean = t.text == "true";
          take();
          return e;
        }
        if (t.text == "durationof") {
          auto e = make(Expr::Kind::DurationOf, t.span);
          take();
          expect("(", "after `durationof`");
          e->block = std::make_unique<Block>(parse_block());
          expect(")", "to close `durationof(...)`");
          return e;
        }
        if (t.text == "fn") {  // fn(a, b) => a < b   fn(x: Int) -> Int { return x + 1; }
          auto e = make(Expr::Kind::Lambda, t.span);
          take();
          e->lambda = std::make_unique<FuncDecl>();
          e->lambda->span = t.span;
          e->lambda->params = parse_params(false);
          if (accept("->")) e->lambda->ret = parse_type();
          if (accept("=>")) {
            e->lambda->arrow = true;
            auto gives = std::make_unique<Stmt>();
            gives->kind = Stmt::Kind::Return;
            gives->span = peek().span;
            gives->value = parse_expr();
            e->lambda->body.span = gives->span;
            e->lambda->body.stmts.push_back(std::move(gives));
          } else {
            e->lambda->body = parse_block();
          }
          return e;
        }
        if (is_keyword(t.text)) {
          fail(t, "E0209", "`" + t.text + "` cannot start an expression");
        }
        auto e = make(Expr::Kind::Ident, t.span);
        e->text = t.text;
        take();
        return e;
      }
      case Token::Kind::Punct:
        if (t.text == "(") {
          take();
          ExprPtr inner = parse_expr();
          expect(")", "to close the parenthesis");
          return inner;
        }
        if (t.text == "[") {
          auto e = make(Expr::Kind::List, t.span);
          take();
          e->args = parse_args("]");
          return e;
        }
        break;
      case Token::Kind::End: break;
    }
    fail(t, "E0210", "expected an expression, found " + describe(t));
  }

  std::vector<Token> toks_;
  std::vector<Diagnostic>& diags_;
  std::size_t pos_ = 0;
  int depth_ = 0;
};

// ---------------------------------------------------------------------------
// Formatter
// ---------------------------------------------------------------------------
constexpr int kUnaryLevel = 11;
constexpr int kPostfixLevel = 13;

int precedence(const Expr& e) noexcept {
  if (e.kind == Expr::Kind::Unary || e.kind == Expr::Kind::Measure || e.kind == Expr::Kind::Await ||
      e.kind == Expr::Kind::Try || e.kind == Expr::Kind::InOut) {
    return kUnaryLevel;
  }
  if (e.kind != Expr::Kind::Binary) return kPostfixLevel;
  const std::string& op = e.text;
  if (op == "||") return 1;
  if (op == "&&") return 2;
  if (op == "==" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=") return 3;
  if (op == "~") return 4;
  if (op == "|") return 5;
  if (op == "^") return 6;
  if (op == "&") return 7;
  if (op == "<<" || op == ">>") return 8;
  if (op == "+" || op == "-") return 9;
  return 10;
}

/// Whether bytes are UTF-8 text: what a string literal may hold as it is.
bool is_utf8(std::string_view text) {
  std::size_t i = 0;
  while (i < text.size()) {
    const auto c = static_cast<unsigned char>(text[i]);
    const std::size_t more = c < 0x80 ? 0 : (c >> 5) == 0x6 ? 1 : (c >> 4) == 0xE ? 2 : (c >> 3) == 0x1E ? 3 : 4;
    if (more == 4 || (more > 0 && i + more >= text.size())) return false;
    for (std::size_t k = 1; k <= more; ++k) {
      if ((static_cast<unsigned char>(text[i + k]) >> 6) != 0x2) return false;
    }
    i += more + 1;
  }
  return true;
}

/// A string literal that reads back as exactly these bytes. Text stays text; a control
/// character, and every byte above 0x7f of a string that is not UTF-8, is written `\xHH`.
std::string quote(std::string_view text) {
  static const char kHex[] = "0123456789abcdef";
  const bool plain = is_utf8(text);
  std::string out = "\"";
  for (const char raw : text) {
    const auto c = static_cast<unsigned char>(raw);
    if (c == '"' || c == '\\') {
      out += '\\';
      out += raw;
    } else if (c == '\n') {
      out += "\\n";
    } else if (c == '\t') {
      out += "\\t";
    } else if (c == '\r') {
      out += "\\r";
    } else if (c == 0) {
      out += "\\0";
    } else if (c < 0x20 || c == 0x7f || (c >= 0x80 && !plain)) {
      out += "\\x";
      out += kHex[c >> 4];
      out += kHex[c & 15];
    } else {
      out += raw;
    }
  }
  return out + "\"";
}

class Formatter {
 public:
  std::string program(const Program& prog) {
    bool first = true;
    Item::Kind last = Item::Kind::Stmt;
    for (const Item& item : prog.items) {
      if (item.kind == Item::Kind::Func && item.func->instance) continue;  // made by the checker, not written
      // A blank line around every declaration; statements stay together.
      const bool together = item.kind == last && (item.kind == Item::Kind::Stmt || item.kind == Item::Kind::Import ||
                                                  item.kind == Item::Kind::Const);
      if (!first && !together) out_ += "\n";
      first = false;
      last = item.kind;
      comments(item.comments);
      switch (item.kind) {
        case Item::Kind::Space:
          line("space " + item.space->name + " {");
          props_block(item.space->props);
          line("}");
          break;
        case Item::Kind::Config:
          line(item.config->section + " {");
          props_block(item.config->props);
          line("}");
          break;
        case Item::Kind::Actor: actor(*item.actor); break;
        case Item::Kind::Func:
        case Item::Kind::Generic: func("def", *item.func); break;
        case Item::Kind::Gate:
          line("gate " + item.gate->name + "(" + params(item.gate->params) + ") {");
          block_body(item.gate->body);
          line("}");
          break;
        case Item::Kind::Defcal: {
          const DefcalDecl& d = *item.defcal;
          std::string head = "defcal " + d.name;
          if (!d.params.empty()) head += "(" + params(d.params) + ")";
          head += " [" + props_inline(d.props) + "]";
          if (d.body) {
            line(head + " {");
            block_body(*d.body);
            line("}");
          } else {
            line(head + ";");
          }
          break;
        }
        case Item::Kind::Stmt: stmt(*item.stmt); break;
        case Item::Kind::Import: line("import " + quote(item.import->path) + ";"); break;
        case Item::Kind::Const: {
          const ConstDecl& c = *item.constant;
          line("const " + c.name + (c.type.empty() ? std::string() : ": " + c.type.str()) + " = " + expr(*c.init) + ";");
          break;
        }
        case Item::Kind::Struct:
          line("struct " + item.record->name + type_params(item.record->type_params) + " {");
          ++indent_;
          for (const Param& field : item.record->fields) line(field.name + ": " + field.type.str() + ",");
          --indent_;
          line("}");
          break;
        case Item::Kind::Enum:
          line("enum " + item.choice->name + type_params(item.choice->type_params) + " {");
          ++indent_;
          for (const VariantDecl& variant : item.choice->variants) {
            std::string text = variant.name;
            for (std::size_t i = 0; i < variant.fields.size(); ++i) {
              text += (i == 0 ? "(" : ", ") + variant.fields[i].str();
            }
            line(text + (variant.fields.empty() ? "," : "),"));
          }
          --indent_;
          line("}");
          break;
      }
    }
    if (!prog.trailing_comments.empty() && !first) out_ += "\n";
    comments(prog.trailing_comments);
    return out_;
  }

  static std::string expr(const Expr& e) {
    switch (e.kind) {
      case Expr::Kind::Int:
      case Expr::Kind::Float:
      case Expr::Kind::Duration:
      case Expr::Kind::Angle: return e.text;
      case Expr::Kind::String: return quote(e.text);
      case Expr::Kind::Bool: return e.boolean ? "true" : "false";
      case Expr::Kind::Ident: return e.text;
      case Expr::Kind::List: return "[" + list(e.args, 0) + "]";
      case Expr::Kind::Unary: return e.text + child(*e.args[0], kUnaryLevel, false);
      case Expr::Kind::Measure: return "measure " + child(*e.args[0], kUnaryLevel, false);
      case Expr::Kind::Await: return "await " + child(*e.args[0], kUnaryLevel, false);
      case Expr::Kind::Try: return "try " + child(*e.args[0], kUnaryLevel, false);
      case Expr::Kind::InOut: return "inout " + child(*e.args[0], kUnaryLevel, false);
      case Expr::Kind::Binary: {
        const int p = precedence(e);
        // Comparison and `~` do not chain: both sides need parentheses at equal precedence.
        const bool chain = p != 3 && p != 4;
        return child(*e.args[0], p, !chain) + " " + e.text + " " + child(*e.args[1], p, true);
      }
      case Expr::Kind::Lambda: {
        const FuncDecl& fn = *e.lambda;
        std::string head = "fn(" + params(fn.params) + ")";
        if (!fn.ret.empty()) head += " -> " + fn.ret.str();
        if (fn.arrow && fn.body.stmts.size() == 1 && fn.body.stmts[0]->value) return head + " => " + expr(*fn.body.stmts[0]->value);
        // A body: its statements on lines of their own, one step in; see line().
        Formatter inner;
        inner.block_body(fn.body);
        return head + " {\n" + inner.out_ + "}";
      }
      case Expr::Kind::Call: {
        if (e.written) return expr(*e.written);
        // The name as written: the checker adds the types a generic function is used with (`first<Int>`).
        const std::string callee = e.text.substr(0, e.text.find('<'));
        if (e.method != 0 && !e.args.empty()) {  // as written: x.name(args)
          const Expr& first = e.args[0]->kind == Expr::Kind::InOut ? *e.args[0]->args[0] : *e.args[0];
          const std::size_t dot = callee.rfind('.');
          return child(first, kPostfixLevel, false) + "." + (dot == std::string::npos ? callee : callee.substr(dot + 1)) + "(" +
                 list(e.args, 1) + ")";
        }
        if (e.names.empty()) return callee + "(" + list(e.args, 0) + ")";
        std::string out = callee + "(";
        for (std::size_t i = 0; i < e.args.size(); ++i) {
          out += i > 0 ? ", " : "";
          if (i < e.names.size() && !e.names[i].empty()) out += e.names[i] + ": ";
          out += expr(*e.args[i]);
        }
        return out + ")";
      }
      case Expr::Kind::Index: return child(*e.args[0], kPostfixLevel, false) + "[" + expr(*e.args[1]) + "]";
      case Expr::Kind::Field: return child(*e.args[0], kPostfixLevel, false) + "." + e.text;
      case Expr::Kind::Ask:
        return child(*e.args[0], kPostfixLevel, false) + " ? " + e.text + "(" + list(e.args, 1) + ")";
      case Expr::Kind::DurationOf: return "durationof({ " + flat(*e.block) + " })";
    }
    return "";
  }

  /// The statements of a block on one line: a block inside an expression.
  static std::string flat(const Block& block) {
    Formatter inner;
    inner.indent_ = 1;
    inner.block_body(block);
    std::string squeezed;
    bool space = false;
    for (const char c : inner.out_) {
      if (c == ' ' || c == '\n') {
        space = !squeezed.empty();
        continue;
      }
      if (space) squeezed += ' ';
      space = false;
      squeezed += c;
    }
    return squeezed;
  }

 private:
  static std::string child(const Expr& e, int parent, bool strict) {
    const int p = precedence(e);
    const bool parens = strict ? p <= parent : p < parent;
    return parens ? "(" + expr(e) + ")" : expr(e);
  }

  static std::string list(const std::vector<ExprPtr>& items, std::size_t from) {
    std::string out;
    for (std::size_t i = from; i < items.size(); ++i) out += (i > from ? ", " : "") + expr(*items[i]);
    return out;
  }

  static std::string params(const std::vector<Param>& ps) {
    std::string out;
    for (std::size_t i = 0; i < ps.size(); ++i) {
      out += (i > 0 ? ", " : "") + std::string(ps[i].inout ? "inout " : "") + ps[i].name;
      if (!ps[i].type.empty()) out += ": " + ps[i].type.str();
    }
    return out;
  }

  static std::string props_inline(const std::vector<KeyValue>& props) {
    std::string out;
    for (std::size_t i = 0; i < props.size(); ++i) {
      out += (i > 0 ? ", " : "") + props[i].key + ": " + expr(*props[i].value);
    }
    return out;
  }

  /// One line; a text of several lines (a statement that holds a `fn` with a body) has
  /// every line moved in by where the statement stands.
  void line(const std::string& text) {
    const std::string pad(static_cast<std::size_t>(indent_) * 2, ' ');
    std::size_t from = 0;
    for (;;) {
      const std::size_t end = text.find('\n', from);
      out_ += pad + text.substr(from, end == std::string::npos ? end : end - from) + "\n";
      if (end == std::string::npos) break;
      from = end + 1;
    }
  }
  void comments(const std::vector<std::string>& lines) {
    for (const std::string& c : lines) line(c);
  }

  void props_block(const std::vector<KeyValue>& props) {
    ++indent_;
    for (const KeyValue& kv : props) line(kv.key + ": " + expr(*kv.value) + ",");
    --indent_;
  }

  /// `<A, B>` after a name, or nothing.
  static std::string type_params(const std::vector<std::string>& names) {
    std::string out;
    for (std::size_t i = 0; i < names.size(); ++i) out += (i == 0 ? "<" : ", ") + names[i];
    return names.empty() ? out : out + ">";
  }

  void block_body(const Block& block) {
    ++indent_;
    for (const auto& s : block.stmts) stmt(*s);
    comments(block.trailing_comments);
    --indent_;
  }

  void func(const std::string& keyword, const FuncDecl& fn) {
    comments(fn.comments);
    std::string head = keyword + " " + fn.name;
    head += type_params(fn.type_params);
    const bool hook = keyword == "on" && (fn.name == "activate" || fn.name == "passivate") && fn.params.empty();
    if (keyword == "on" && fn.name == "failure") {
      head += "(" + fn.params.at(0).name + ", " + fn.params.at(1).name + ")";
    } else if (!hook) {
      head += "(" + params(fn.params) + ")";
      if (!fn.ret.empty()) head += " -> " + fn.ret.str();
      if (fn.has_effects) head += " with " + effect_names(fn.effects);
    }
    line(head + " {");
    block_body(fn.body);
    line("}");
  }

  void actor(const ActorDecl& decl) {
    std::string head = "actor " + decl.name;
    if (!decl.options.empty()) head += " [" + props_inline(decl.options) + "]";
    line(head + " {");
    ++indent_;
    for (const StateDecl& s : decl.state) {
      comments(s.comments);
      line("state " + s.name + ": " + s.type.str() + " = " + expr(*s.init) + ";");
    }
    bool first = decl.state.empty();
    for (const FuncDecl& h : decl.handlers) {
      if (!first) out_ += "\n";
      first = false;
      func("on", h);
    }
    comments(decl.trailing_comments);
    --indent_;
    line("}");
  }

  static std::string operands(const std::vector<ExprPtr>& ops) { return list(ops, 0); }

  void stmt(const Stmt& s) {
    comments(s.comments);
    switch (s.kind) {
      case Stmt::Kind::Let:
      case Stmt::Kind::Var: {
        std::string text = std::string(s.kind == Stmt::Kind::Let ? "let " : "var ") + s.name;
        if (!s.type.empty()) text += ": " + s.type.str();
        if (s.value) text += " = " + expr(*s.value);
        line(text + ";");
        break;
      }
      case Stmt::Kind::Assign:
        line((s.target ? expr(*s.target) : s.name) + " " + s.op + "= " + expr(*s.value) + ";");
        break;
      case Stmt::Kind::Break: line("break;"); break;
      case Stmt::Kind::Continue: line("continue;"); break;
      case Stmt::Kind::Match:
        line("match (" + expr(*s.value) + ") {");
        ++indent_;
        for (const MatchArm& arm : s.arms) {
          comments(arm.comments);
          std::string head = arm.variant;
          if (arm.has_binds) {
            head += "(";
            for (std::size_t i = 0; i < arm.binds.size(); ++i) head += (i > 0 ? ", " : "") + arm.binds[i];
            head += ")";
          }
          line(head + " => {");
          block_body(*arm.body);
          line("}");
        }
        --indent_;
        line("}");
        break;
      case Stmt::Kind::If: if_chain(s, "if"); break;
      case Stmt::Kind::While:
        line("while (" + expr(*s.value) + ") {");
        block_body(*s.body);
        line("}");
        break;
      case Stmt::Kind::ForRange:
        line("for " + s.name + " in " + expr(*s.value) + " .. " + expr(*s.value2) + " {");
        block_body(*s.body);
        line("}");
        break;
      case Stmt::Kind::ForIn:
        line("for " + s.name + " in " + expr(*s.value) + " {");
        block_body(*s.body);
        line("}");
        break;
      case Stmt::Kind::Return: line(s.value ? "return " + expr(*s.value) + ";" : "return;"); break;
      case Stmt::Kind::ExprStmt: line(expr(*s.value) + ";"); break;
      case Stmt::Kind::Tell:
        line(child(*s.value, kPostfixLevel, false) + " ! " + s.name + "(" + list(s.args, 0) + ");");
        break;
      case Stmt::Kind::Gate: {
        std::string text;
        for (const Modifier& m : s.mods) {
          text += m.kind == Modifier::Kind::Ctrl ? "ctrl"
                  : m.kind == Modifier::Kind::NegCtrl ? "negctrl"
                  : m.kind == Modifier::Kind::Inv ? "inv"
                                                  : "pow";
          if (m.arg) text += "(" + expr(*m.arg) + ")";
          text += " @ ";
        }
        text += s.name;
        if (!s.args.empty()) text += "(" + list(s.args, 0) + ")";
        line(text + " " + operands(s.operands) + ";");
        break;
      }
      case Stmt::Kind::Reset: line("reset " + operands(s.operands) + ";"); break;
      case Stmt::Kind::Delay: line("delay[" + expr(*s.value) + "] " + operands(s.operands) + ";"); break;
      case Stmt::Kind::Barrier: line("barrier " + operands(s.operands) + ";"); break;
      case Stmt::Kind::Box:
        line("box [duration: " + expr(*s.value) + "] {");
        block_body(*s.body);
        line("}");
        break;
      case Stmt::Kind::Channel:
        line("channel " + s.name + "(" + expr(*s.value) + ") " + operands(s.operands) + ";");
        break;
    }
  }

  void if_chain(const Stmt& s, const std::string& head) {
    line(head + " (" + expr(*s.value) + ") {");
    block_body(*s.body);
    if (!s.orelse) {
      line("}");
      return;
    }
    const Block& other = *s.orelse;
    if (other.stmts.size() == 1 && other.stmts[0]->kind == Stmt::Kind::If && other.stmts[0]->comments.empty() &&
        other.trailing_comments.empty()) {
      if_chain(*other.stmts[0], "} else if");
      return;
    }
    line("} else {");
    block_body(other);
    line("}");
  }

  std::string out_;
  int indent_ = 0;
};

}  // namespace

std::unique_ptr<ast::Program> parse(std::string_view source, std::vector<Diagnostic>& diagnostics, int file) {
  Parser parser(lex(source, diagnostics, file), diagnostics);
  return parser.program();
}

namespace {

/// The directory part of a path, with its last `/`; empty for a bare file name.
std::string directory_of(const std::string& path) {
  const std::size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
}

/// `a/b/../c/./d` -> `a/c/d`: one spelling per file, so a file imported twice is read once.
std::string tidy_path(const std::string& path) {
  std::vector<std::string> parts;
  const bool rooted = !path.empty() && path[0] == '/';
  std::size_t at = 0;
  while (at <= path.size()) {
    const std::size_t slash = std::min(path.find('/', at), path.size());
    const std::string part = path.substr(at, slash - at);
    at = slash + 1;
    if (part.empty() || part == ".") continue;
    if (part == ".." && !parts.empty() && parts.back() != "..") {
      parts.pop_back();
    } else if (part != ".." || !rooted) {
      parts.push_back(part);
    }
  }
  std::string out = rooted ? "/" : "";
  for (std::size_t i = 0; i < parts.size(); ++i) out += (i == 0 ? "" : "/") + parts[i];
  return out;
}

/// Moves the declarations of an imported file into the program; anything else is an error.
void join(ast::Program& into, ast::Program&& file, bool imported, std::vector<Diagnostic>& diagnostics) {
  for (Item& item : file.items) {
    if (item.kind == Item::Kind::Import) continue;
    if (imported && (item.kind == Item::Kind::Stmt || item.kind == Item::Kind::Config)) {
      Diagnostic d;
      d.code = "E0212";
      d.message = "an imported file holds declarations only";
      d.span = item.kind == Item::Kind::Stmt ? item.stmt->span : item.config->span;
      d.hint = "statements and the `system` and `quantum` settings belong to the file the program starts in";
      diagnostics.push_back(std::move(d));
      continue;
    }
    into.items.push_back(std::move(item));
  }
  if (!imported) into.trailing_comments = std::move(file.trailing_comments);
}

bool names_library(std::string_view path) { return path.rfind("std:", 0) == 0; }

int library_index(std::string_view name) {
  const std::vector<LibraryModule>& modules = library_modules();
  for (std::size_t k = 0; k < modules.size(); ++k) {
    if (modules[k].name == name) return static_cast<int>(k);
  }
  return -1;
}

/// The library modules these programs import, and those the modules import in turn: each
/// once, in the order first met, parsed. A module the library does not have is reported.
std::vector<std::unique_ptr<ast::Program>> library_for(std::vector<const ast::Program*> todo, const std::vector<std::string>& taken,
                                                       std::vector<std::string>* joined, std::vector<Diagnostic>& diagnostics) {
  std::vector<std::unique_ptr<ast::Program>> out;
  std::vector<int> met;
  for (std::size_t next = 0; next < todo.size(); ++next) {
    for (const Item& item : todo[next]->items) {
      if (item.kind != Item::Kind::Import || !names_library(item.import->path)) continue;
      const std::string& name = item.import->path;
      const int k = library_index(name);
      if (k < 0) {
        Diagnostic d;
        d.code = "E0213";
        d.message = "the library has no module `" + name + "`";
        d.span = item.import->span;
        d.hint = "it has:";
        for (const LibraryModule& m : library_modules()) d.hint += " " + std::string(m.name);
        diagnostics.push_back(std::move(d));
        continue;
      }
      if (std::find(met.begin(), met.end(), k) != met.end() || std::find(taken.begin(), taken.end(), name) != taken.end()) continue;
      met.push_back(k);
      out.push_back(parse(library_modules()[static_cast<std::size_t>(k)].text, diagnostics, kLibraryFile + k));
      todo.push_back(out.back().get());
      if (joined != nullptr) joined->push_back(name);
    }
  }
  return out;
}

}  // namespace

void join_library(ast::Program& program, std::vector<Diagnostic>& diagnostics, const std::vector<std::string>& taken,
                  std::vector<std::string>* joined) {
  std::vector<std::unique_ptr<ast::Program>> library = library_for({&program}, taken, joined, diagnostics);
  std::vector<Item> items;
  for (auto& module : library) {
    for (Item& item : module->items) {
      if (item.kind != Item::Kind::Import) items.push_back(std::move(item));
    }
  }
  for (Item& item : program.items) {
    if (item.kind == Item::Kind::Import && names_library(item.import->path)) continue;  // joined, here or before, or reported
    items.push_back(std::move(item));
  }
  program.items = std::move(items);
}

std::unique_ptr<ast::Program> load_program(const std::string& path, const FileReader& read, SourceSet& sources,
                                           std::vector<Diagnostic>& diagnostics, const std::string& name) {
  struct Pending {
    std::string path;  ///< where the file is read from
    Span from;         ///< the import that asked for it
  };
  std::vector<Pending> pending;
  std::vector<std::string> paths;  ///< by file index
  std::vector<std::unique_ptr<ast::Program>> parsed;
  const auto failed = [&diagnostics](Span at, std::string message, std::string hint = {}) {
    Diagnostic d;
    d.code = "E0213";
    d.message = std::move(message);
    d.span = at;
    d.hint = std::move(hint);
    diagnostics.push_back(std::move(d));
  };
  pending.push_back({path, Span{}});
  for (std::size_t next = 0; next < pending.size(); ++next) {
    const Pending now = pending[next];
    SourceFile file;
    file.name = next == 0 && !name.empty() ? name : now.path;
    const bool ok = read(now.path, file.text);
    const int index = static_cast<int>(sources.files.size());
    sources.files.push_back(std::move(file));
    paths.push_back(now.path);
    if (!ok) {
      failed(now.from, "the file `" + now.path + "` cannot be read",
             next == 0 ? "" : "an import's path is taken from the directory of the file that holds it");
      parsed.push_back(std::make_unique<ast::Program>());
      continue;
    }
    parsed.push_back(parse(sources.files.back().text, diagnostics, index));
    for (const Item& item : parsed.back()->items) {
      if (item.kind != Item::Kind::Import) continue;
      const std::string& wanted = item.import->path;
      if (wanted.empty()) {
        failed(item.import->span, "an import names a file");
        continue;
      }
      if (names_library(wanted)) continue;  // a module of the library: see library_for
      const std::string target = tidy_path(wanted[0] == '/' ? wanted : directory_of(now.path) + wanted);
      bool known = false;
      for (const Pending& p : pending) known = known || tidy_path(p.path) == target;
      if (!known) pending.push_back({target, item.import->span});
    }
  }
  // The library's modules and the imported files first, the starting file last: its
  // statements run after everything is declared.
  std::vector<const ast::Program*> files;
  for (const auto& file : parsed) files.push_back(file.get());
  std::vector<std::unique_ptr<ast::Program>> library = library_for(files, {}, nullptr, diagnostics);
  auto program = std::make_unique<ast::Program>();
  for (auto& module : library) join(*program, std::move(*module), true, diagnostics);
  for (std::size_t i = 1; i < parsed.size(); ++i) join(*program, std::move(*parsed[i]), true, diagnostics);
  join(*program, std::move(*parsed[0]), false, diagnostics);
  return program;
}

std::unique_ptr<ast::Program> parse_sources(const SourceSet& sources, std::vector<Diagnostic>& diagnostics) {
  auto program = std::make_unique<ast::Program>();
  std::vector<std::unique_ptr<ast::Program>> parsed;
  for (std::size_t i = 0; i < sources.files.size(); ++i) {
    parsed.push_back(parse(sources.files[i].text, diagnostics, static_cast<int>(i)));
  }
  std::vector<const ast::Program*> files;
  for (const auto& file : parsed) files.push_back(file.get());
  std::vector<std::unique_ptr<ast::Program>> library = library_for(files, {}, nullptr, diagnostics);
  for (auto& module : library) join(*program, std::move(*module), true, diagnostics);
  for (std::size_t i = 1; i < parsed.size(); ++i) join(*program, std::move(*parsed[i]), true, diagnostics);
  if (!parsed.empty()) join(*program, std::move(*parsed[0]), false, diagnostics);
  return program;
}

std::string format(const ast::Program& program) { return Formatter().program(program); }

std::string format(const ast::Expr& expr) { return Formatter::expr(expr); }

namespace {

std::unique_ptr<Block> copy_block(const Block& from);

ExprPtr copy_expr(const Expr& from) {
  auto to = std::make_unique<Expr>();
  to->kind = from.kind;
  to->span = from.span;
  to->integer = from.integer;
  to->number = from.number;
  to->boolean = from.boolean;
  to->text = from.text;
  for (const ExprPtr& a : from.args) to->args.push_back(a ? copy_expr(*a) : nullptr);
  to->names = from.names;
  to->method = from.method;
  if (from.block) to->block = copy_block(*from.block);
  if (from.lambda) to->lambda = copy(*from.lambda);
  if (from.written) to->written = copy_expr(*from.written);
  return to;
}

std::unique_ptr<Stmt> copy_stmt(const Stmt& from) {
  auto to = std::make_unique<Stmt>();
  to->kind = from.kind;
  to->span = from.span;
  to->name = from.name;
  to->type = from.type;
  if (from.value) to->value = copy_expr(*from.value);
  if (from.value2) to->value2 = copy_expr(*from.value2);
  if (from.target) to->target = copy_expr(*from.target);
  to->op = from.op;
  for (const MatchArm& arm : from.arms) {
    MatchArm a;
    a.variant = arm.variant;
    a.binds = arm.binds;
    a.has_binds = arm.has_binds;
    if (arm.body) a.body = copy_block(*arm.body);
    a.span = arm.span;
    a.comments = arm.comments;
    to->arms.push_back(std::move(a));
  }
  for (const ExprPtr& a : from.args) to->args.push_back(a ? copy_expr(*a) : nullptr);
  for (const ExprPtr& a : from.operands) to->operands.push_back(a ? copy_expr(*a) : nullptr);
  for (const Modifier& mod : from.mods) {
    Modifier m;
    m.kind = mod.kind;
    if (mod.arg) m.arg = copy_expr(*mod.arg);
    m.span = mod.span;
    to->mods.push_back(std::move(m));
  }
  if (from.body) to->body = copy_block(*from.body);
  if (from.orelse) to->orelse = copy_block(*from.orelse);
  to->comments = from.comments;
  return to;
}

std::unique_ptr<Block> copy_block(const Block& from) {
  auto to = std::make_unique<Block>();
  for (const auto& s : from.stmts) to->stmts.push_back(copy_stmt(*s));
  to->trailing_comments = from.trailing_comments;
  to->span = from.span;
  return to;
}

}  // namespace

ast::ExprPtr copy(const ast::Expr& expr) { return copy_expr(expr); }

std::unique_ptr<ast::FuncDecl> copy(const ast::FuncDecl& from) {
  auto to = std::make_unique<FuncDecl>();
  to->name = from.name;
  to->type_params = from.type_params;
  to->instance = from.instance;
  to->arrow = from.arrow;
  to->params = from.params;
  to->ret = from.ret;
  to->effects = from.effects;
  to->has_effects = from.has_effects;
  to->body = std::move(*copy_block(from.body));
  to->span = from.span;
  to->comments = from.comments;
  return to;
}

}  // namespace conforma
