// Conforma - recursive-descent parser and the formatter (`fmt`).
//
// Grammar (informal; the formatter prints exactly this shape):
//
//   program  := item*
//   item     := import | ["private"] (const | def | struct | enum | trait) | "export" def | extern | space | actor | gate | defcal | config | stmt
//   trait    := "trait" NAME "{" ("def" NAME "(" params ")" ["->" type] ["with" effects] ";")* "}"
//   names    := "<" NAME [":" NAME {"+" NAME}] {"," ...} ">"     after the name of a def, a struct or an enum
//   import   := "import" STRING ["as" NAME] ";"
//   const    := "const" NAME [":" type] "=" expr ";"
//   struct   := "struct" NAME "{" (NAME ":" type [","])* "}"
//   enum     := "enum" NAME "{" (NAME ["(" type {"," type} ")"] [","])* "}"
//   space    := "space" NAME "{" (KEY ":" expr [","|";"])* "}"
//   config   := ("quantum" | "system" | "math") "{" (KEY ":" expr [","|";"])* "}"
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
//             | "match" "(" expr ")" "{" (case "=>" block [","])* "}"
//             | "while" "(" expr ")" block  |  "for" NAME "in" expr [".." expr] block
//             | "return" [expr] ";"  |  "reset" operands ";"  |  "delay" postfix operands ";"
//             | "barrier" operands ";"  |  "box" "[" "duration" ":" expr "]" block
//             | "channel" NAME "(" expr ")" operands ";"
//             | {modifier "@"} NAME ["(" args ")"] operands ";"          (gate application)
//             | expr "!" NAME "(" args ")" ";"                           (tell)
//             | expr ";"
//   place    := NAME {"[" expr "]" | "." NAME}
//   assign   := "=" | "+=" | "-=" | "*=" | "/=" | "%=" | "&=" | "|=" | "^=" | "<<=" | ">>="
//   case     := NAME "(" NAME {"," NAME} ")" | pattern {"|" pattern}
//   pattern  := NAME | "_" | value [".." value];  value := ["-"] INT | STRING | "true" | "false"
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
//             | "[" ":" "]" | "[" expr ":" expr {"," expr ":" expr} [","] "]"     (a map)
//             | "match" "(" expr ")" "{" (case "=>" expr ",")* "}"
//
// A statement is a gate application when it starts with a modifier, with
// NAME NAME, or with NAME "(" ... ")" NAME: none of these can start an
// expression, so gate names need not be reserved words.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <system_error>

#include "conforma/ast.hpp"
#include "conforma/common.hpp"

namespace conforma {

namespace ast {

std::string TypeRef::str() const {
  if (name.empty()) return "";
  if (is_fn) {
    std::string out = "Fn(";
    for (std::size_t i = 0; i < fn_params.size(); ++i) out += (i == 0 ? "" : ", ") + fn_params[i].str();
    out += ")";
    if (elem) {
      // `with` belongs to the function type it follows most closely: the result stands in
      // parentheses when the `with` is this type's and not the result's.
      const bool own_with = elem->is_fn && fn_has_effects && !elem->fn_has_effects;
      out += " -> " + (own_with ? "(" + elem->str() + ")" : elem->str());
    }
    if (fn_has_effects) out += " with " + effect_names(fn_effects);
    return out;
  }
  if (!args.empty()) {
    std::string out = name + "<";
    for (std::size_t i = 0; i < args.size(); ++i) out += (i == 0 ? "" : ", ") + args[i].str();
    return out + ">";
  }
  if (name == "Array") return "Array<" + (elem ? elem->str() : std::string("Any")) + ", " + (arg.empty() ? std::to_string(n) : arg) + ">";
  if (!arg.empty()) return name + "<" + arg + ">";
  if (n >= 0) return name + "<" + std::to_string(n) + ">";
  if (elem && elem2) return name + "<" + elem->str() + ", " + elem2->str() + ">";
  if (elem) return name + "<" + elem->str() + ">";
  return name;
}

}  // namespace ast

namespace {

using namespace ast;

Pattern copy_pattern(const Pattern& p);

/// The most ways one case may take a value: each `|` inside parentheses multiplies them.
constexpr std::size_t kMostWays = 256;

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
        if (is_word("extern") && peek(1).kind == Token::Kind::String) {
          parse_extern(prog->items);
        } else {
          parse_item(item);
          prog->items.push_back(std::move(item));
        }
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
    // `private` in front of a declaration: it is known in its own file only. `export` in
    // front of a `def`: C and JavaScript call it.
    bool is_private = false;
    bool is_export = false;
    if (is_word("export") && is_word("def", 1)) {
      (void)take();
      is_export = true;
    } else if (is_word("private") &&
        (is_word("def", 1) || is_word("const", 1) || is_word("struct", 1) || is_word("enum", 1) || (is_word("trait", 1) && is_name(2)))) {
      (void)take();
      is_private = true;
    } else if (is_word("private") && is_word("import", 1) && peek(2).kind == Token::Kind::String) {
      (void)take();  // `private import "x" as y;`: `y` is not reached through this file
      is_private = true;
    } else if (is_word("private") && (is_word("actor", 1) || is_word("space", 1) || is_word("gate", 1) || is_word("defcal", 1))) {
      fail(peek(), "E0214", "`private` stands in front of a `def`, a `const`, a `struct` or an `enum`",
           "an actor, a space and a gate are the program's: they have one name in every file");
    }
    if (is_word("space") && is_name(1)) {
      item.kind = Item::Kind::Space;
      item.space = parse_space();
    } else if (is_word("actor")) {
      item.kind = Item::Kind::Actor;
      item.actor = parse_actor();
    } else if (is_word("import") && peek(1).kind == Token::Kind::String) {
      item.kind = Item::Kind::Import;
      item.import = std::make_unique<ImportDecl>();
      const Token import_word = take();
      item.import->span = import_word.span;
      item.import->path = take().text;
      item.import->is_private = is_private;
      if (accept_word("as")) {
        item.import->alias = expect_name("the name the imported file is reached by").text;
      } else if (is_private) {
        fail(import_word, "E0214", "a `private import` names the file it imports: `private import \"x\" as x;`",
             "a plain import joins the file's declarations to every file; `private` keeps a name to this one");
      }
      expect(";", "after the import");
    } else if (is_word("const") && is_name(1) && (is_punct(":", 2) || is_punct("=", 2))) {
      item.kind = Item::Kind::Const;
      item.constant = std::make_unique<ConstDecl>();
      (void)take();
      const Token name = expect_name("a constant's name");
      item.constant->name = name.text;
      item.constant->span = name.span;
      item.constant->is_private = is_private;
      if (accept(":")) item.constant->type = parse_type();
      expect("=", "a constant needs its value: `const " + name.text + " = ...;`");
      item.constant->init = parse_expr();
      expect(";", "after the constant");
    } else if (is_word("def")) {
      item.func = std::make_unique<FuncDecl>(parse_func(true));
      item.func->is_private = is_private;
      if (is_private || is_export) item.func->comments = item.comments;  // they stand in front of `private` or `export`
      if (is_export) item.func->export_name = item.func->name;
      const bool takes_fn = std::any_of(item.func->params.begin(), item.func->params.end(), [](const Param& p) { return p.type.is_fn; });
      item.kind = item.func->type_params.empty() && !takes_fn ? Item::Kind::Func : Item::Kind::Generic;
      item.comments.clear();  // the function carries them
    } else if (is_word("struct")) {
      item.kind = Item::Kind::Struct;
      item.record = parse_struct();
      item.record->is_private = is_private;
    } else if (is_word("enum")) {
      item.kind = Item::Kind::Enum;
      item.choice = parse_enum();
      item.choice->is_private = is_private;
    } else if (is_word("trait") && is_name(1) && is_punct("{", 2)) {
      item.kind = Item::Kind::Trait;
      item.trait = parse_trait();
      item.trait->is_private = is_private;
    } else if (is_word("gate")) {
      item.kind = Item::Kind::Gate;
      item.gate = parse_gate();
    } else if (is_word("defcal")) {
      item.kind = Item::Kind::Defcal;
      item.defcal = parse_defcal();
    } else if ((is_word("quantum") || is_word("system") || is_word("math")) && is_punct("{", 1)) {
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
    if (accept("(")) {  // (Fn(Int) -> Int): a type in parentheses, so that a `with` after it is not its own
      TypeRef inner = parse_type();
      expect(")", "to close the type");
      return inner;
    }
    TypeRef type;
    const Token name = expect_name("a type");
    type.name = name.text;
    type.span = name.span;
    // `shapes.Circle`, `geo.shapes.Circle`: a type of a file imported by name.
    while (is_punct(".") && is_name(1)) {
      (void)take();
      const Token inner = take();
      type.name += "." + inner.text;
      type.span.len = inner.span.col + inner.span.len - type.span.col;
    }
    if (type.name == "Fn" && accept("(")) {  // Fn(Int, String) -> Bool
      type.is_fn = true;
      while (!is_punct(")")) {
        type.fn_params.push_back(parse_type());
        if (!accept(",")) break;
      }
      expect(")", "to close the types the function takes");
      if (accept("->")) type.elem = std::make_shared<TypeRef>(parse_type());
      if (accept_word("with")) {  // Fn(String) -> Unit with io
        type.fn_has_effects = true;
        do {
          const Token effect_name = expect_name("an effect name");
          unsigned effect = kPure;
          if (!parse_effect(effect_name.text, effect)) {
            fail(effect_name, "E0205", "`" + effect_name.text + "` is not an effect",
                 "the effects are pure, actor_io, approx_route, quantum_stochastic and io");
          }
          type.fn_effects |= effect;
          // The list goes on after a comma only with another effect: in a list of fields, parameters or
          // types, the comma after `with io` belongs to that list (`on_open: Fn(Event) with io, size: Int`).
          unsigned next = kPure;
          if (!(is_punct(",") && is_name(1) && parse_effect(peek(1).text, next) && !is_punct(":", 2))) break;
          (void)take();
        } while (true);
      }
      return type;
    }
    if (accept("<")) {
      if (peek().kind == Token::Kind::Int) {
        type.n = static_cast<int>(take().integer);
      } else if (type.name == "Array") {  // Array<Float, 4>, Array<Float, BLADES>
        type.elem = std::make_shared<TypeRef>(parse_type());
        expect(",", "between the type of the items of `Array` and how many it holds");
        if (peek().kind == Token::Kind::Int) {
          const Token count = take();
          type.n = count.integer > (std::int64_t{1} << 30) ? (1 << 30) : static_cast<int>(count.integer);
        } else {
          type.arg = expect_name("how many items the array holds: a whole number or a constant").text;
          while (is_punct(".") && is_name(1)) {  // geo.BLADES: a constant of a file imported by name
            (void)take();
            type.arg += "." + take().text;
          }
        }
      } else if (type.name == "List" || type.name == "Future" || type.name == "Option" || type.name == "Atomic") {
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
  /// A name may ask traits of its type: `<T: Ordered, S: Shape + Named>`; `bounds` takes one
  /// list per name.
  std::vector<std::string> parse_type_params(std::vector<std::vector<std::string>>& bounds) {
    std::vector<std::string> names;
    do {
      const Token param = expect_name("a name that stands for a type");
      if (std::find(names.begin(), names.end(), param.text) != names.end()) {
        fail(param, "E0305", "`" + param.text + "` stands for a type twice");
      }
      names.push_back(param.text);
      std::vector<std::string> asked;
      if (accept(":")) {
        do {
          Token trait = expect_name("the name of a trait");
          while (is_punct(".") && is_name(1)) {  // shapes.Shape, geo.shapes.Shape: a trait of a file imported by name
            (void)take();
            trait.text += "." + take().text;
          }
          if (std::find(asked.begin(), asked.end(), trait.text) != asked.end()) {
            fail(trait, "E0305", "`" + param.text + "` asks for `" + trait.text + "` twice");
          }
          asked.push_back(trait.text);
        } while (accept("+"));
      }
      bounds.push_back(std::move(asked));
    } while (accept(","));
    expect(">", "to close the names that stand for types");
    return names;
  }

  /// `trait Shape { def area(s: Self) -> Float; def grow(inout s: Self, by: Float); }`
  std::unique_ptr<TraitDecl> parse_trait() {
    auto decl = std::make_unique<TraitDecl>();
    take();  // trait
    const Token name = expect_name("a trait name");
    decl->name = name.text;
    decl->span = name.span;
    expect("{", "to open the trait");
    while (!is_punct("}")) {
      if (at_end()) fail(peek(), "E0203", "the trait `" + decl->name + "` is not closed with `}`");
      if (!is_word("def")) {
        fail(peek(), "E0201", "expected `def` to start a function of the trait, found `" + peek().text + "`",
             "a trait lists what a type's functions take and give: `def area(s: Self) -> Float;`");
      }
      FuncDecl fn;
      fn.comments = peek().comments;
      (void)take();  // def
      const Token fname = expect_name("a function name");
      fn.name = fname.text;
      fn.span = fname.span;
      if (is_punct("<")) fail(peek(), "E0201", "a function of a trait takes no type parameters of its own");
      fn.params = parse_params(true);
      if (accept("->")) fn.ret = parse_type();
      parse_effects(fn);
      if (is_punct("{")) {
        fail(peek(), "E0201", "a function of a trait has no body: end it with `;`",
             "the type's own function has the body: `def Circle." + fn.name + "(...) { ... }`");
      }
      expect(";", "after a function of the trait");
      decl->functions.push_back(std::move(fn));
    }
    expect("}", "to close the trait");
    return decl;
  }

  std::unique_ptr<StructDecl> parse_struct() {
    auto decl = std::make_unique<StructDecl>();
    take();  // struct
    const Token name = expect_name("a struct name");
    decl->name = name.text;
    decl->span = name.span;
    if (accept("<")) decl->type_params = parse_type_params(decl->type_bounds);
    expect("{", "to open the struct");
    while (!is_punct("}")) {
      if (at_end()) fail(peek(), "E0203", "the struct `" + decl->name + "` is not closed with `}`");
      Param field;
      if (is_word("private") && is_name(1)) {
        (void)take();
        field.is_private = true;
      }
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
    if (accept("<")) decl->type_params = parse_type_params(decl->type_bounds);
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

  /// A name C++ can call: `cbrt`, `std::cbrt`, `::geo::dist`.
  static bool cpp_name_ok(std::string_view name) {
    std::size_t i = name.rfind("::", 0) == 0 ? 2 : 0;
    while (true) {
      const std::size_t start = i;
      while (i < name.size() && (std::isalnum(static_cast<unsigned char>(name[i])) != 0 || name[i] == '_')) ++i;
      if (i == start || std::isdigit(static_cast<unsigned char>(name[start])) != 0) return false;
      if (i == name.size()) return true;
      if (name.substr(i, 2) != "::") return false;
      i += 2;
    }
  }

  /// `extern "header" {, "source.cpp"} { def NAME(params) [-> type] [with effects] [= "c++ name"]; ... }`:
  /// one function item for each `def`, all of them holding the block.
  void parse_extern(std::vector<Item>& items) {
    auto decl = std::make_shared<ExternDecl>();
    std::vector<std::string> leading = peek().comments;  // printed in front of the block
    decl->span = take().span;  // extern
    const Token header = take();
    decl->header = header.text;
    const bool system = decl->header.size() > 2 && decl->header.front() == '<' && decl->header.back() == '>';
    const bool bad_system = system && decl->header.find_first_of("<>\"\n", 1) != decl->header.size() - 1;
    if (decl->header.empty() || bad_system || (!system && decl->header.find_first_of("<>\"\n\\") != std::string::npos)) {
      fail(header, "E0216", "`" + decl->header + "` does not name a C++ header",
           "a header of the system in angle brackets (`\"<cmath>\"`), or a path from this file's directory (`\"geo.hpp\"`)");
    }
    while (accept(",")) {
      if (peek().kind != Token::Kind::String) fail(peek(), "E0201", "expected a C++ file to compile with the program, found " + describe(peek()));
      const Token source = take();
      if (source.text.empty() || source.text.find('\n') != std::string::npos) fail(source, "E0216", "a C++ file is named by its path");
      decl->sources.push_back(source.text);
    }
    expect("{", "to open the functions written in C++");
    const std::size_t before = items.size();
    while (!is_punct("}")) {
      if (at_end()) fail(peek(), "E0203", "the block `extern \"" + decl->header + "\"` is not closed with `}`");
      Item item;
      item.kind = Item::Kind::Func;
      item.comments = std::move(leading);
      leading.clear();
      item.func = std::make_unique<FuncDecl>();
      FuncDecl& fn = *item.func;
      fn.comments = peek().comments;
      expect_word("def", "in front of a function written in C++");
      const Token name = expect_name("a function name");
      fn.name = name.text;
      fn.span = name.span;
      fn.cpp_name = name.text;
      fn.external = decl;
      if (is_punct(".") || is_punct("<")) {
        fail(peek(), "E0216", "a function written in C++ is a plain function: not a function of a type, and with no type parameters");
      }
      fn.params = parse_params(true);
      if (accept("->")) fn.ret = parse_type();
      parse_effects(fn);
      if (accept("=")) {
        if (peek().kind != Token::Kind::String) fail(peek(), "E0201", "expected the name C++ calls the function by, found " + describe(peek()));
        const Token cpp = take();
        if (!cpp_name_ok(cpp.text)) {
          fail(cpp, "E0216", "`" + cpp.text + "` is not a name C++ calls a function by", "a name, or names joined by `::` (`std::cbrt`)");
        }
        fn.cpp_name = cpp.text;
      }
      if (is_punct("{")) fail(peek(), "E0216", "a function written in C++ has its body in C++", "end the declaration with `;`");
      expect(";", "after a function written in C++");
      items.push_back(std::move(item));
    }
    if (items.size() == before) fail(peek(), "E0216", "an `extern` block declares the functions written in C++ that the program calls");
    expect("}", "to close the functions written in C++");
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
    if (is_def && accept("<")) fn.type_params = parse_type_params(fn.type_bounds);  // def first<T>(xs: List<T>)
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
      stmt->arms = parse_arms(false);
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
  /// A value a case is written with: a whole number (with `-` in front or not), a string,
  /// `true` or `false`.
  ExprPtr parse_case_value() {
    const Token& t = peek();
    if (t.kind == Token::Kind::Punct && t.text == "-" && peek(1).kind == Token::Kind::Int) {
      auto negative = make(Expr::Kind::Unary, t.span);
      negative->text = "-";
      take();
      negative->args.push_back(parse_primary());
      return negative;
    }
    const bool truth = t.kind == Token::Kind::Ident && (t.text == "true" || t.text == "false");
    if (t.kind == Token::Kind::Int || t.kind == Token::Kind::String || truth) return parse_primary();
    fail(t, "E0201", "expected a variant name, a value or `_` to start a case, found " + describe(t),
         t.kind == Token::Kind::Float ? "a Float has no cases: compare it with `<` and `>=`" : "");
  }

  /// What a case takes: `Circle`, `_`, `3`, `"red"`, `true`, `0 .. 10`.
  Pattern parse_pattern() {
    Pattern p;
    const Token& t = peek();
    p.span = t.span;
    if (t.kind == Token::Kind::Ident && t.text != "true" && t.text != "false") {
      if (is_keyword(t.text)) fail(t, "E0201", "expected a variant name, a value or `_` to start a case, found " + describe(t));
      p.variant = take().text;
      return p;
    }
    p.value = parse_case_value();
    if (accept("..")) p.upto = parse_case_value();
    return p;
  }

  /// What stands at one place inside the parentheses of a case: a name for the value
  /// there, `_`, a value or a range, or a variant with what it holds (`Circle(r)`); or
  /// several of these with `|` between them (`1 | 2`, `Dot | Circle(_)`).
  Pattern parse_inner_pattern() {
    Pattern first = parse_inner_one();
    if (!is_punct("|")) return first;
    Pattern p;
    p.span = first.span;
    p.either.push_back(std::move(first));
    while (accept("|")) p.either.push_back(parse_inner_one());
    return p;
  }

  /// One pattern at a place inside the parentheses of a case.
  Pattern parse_inner_one() {
    const Token& t = peek();
    if (t.kind == Token::Kind::Ident && t.text != "true" && t.text != "false" && t.text != "_" && !is_punct("(", 1)) {
      Pattern p;
      p.span = t.span;
      p.name = expect_name("a name for the value the variant holds, or a pattern").text;
      return p;
    }
    Pattern p = parse_pattern();
    parse_held(p);
    return p;
  }

  /// How many whole patterns `p` stands for: one for each choice at each place with `|`
  /// (saturating, well past kMostWays; 64 bits also where a size is 32).
  static std::uint64_t ways(const Pattern& p) {
    constexpr std::uint64_t kCap = std::uint64_t{1} << 40;
    std::uint64_t n = 0;
    if (!p.either.empty()) {
      for (const Pattern& q : p.either) n = std::min(kCap, n + ways(q));
      return n;
    }
    n = 1;
    for (const Pattern& q : p.held) n = std::min(kCap, n * ways(q));
    return n;
  }

  /// The whole patterns `p` stands for, added to `out` in the order they are written: the
  /// choices at the first place with `|` vary slowest.
  static void expand(const Pattern& p, std::vector<Pattern>& out) {
    if (!p.either.empty()) {
      for (const Pattern& q : p.either) expand(q, out);
      return;
    }
    std::vector<Pattern> made;
    made.push_back(copy_pattern(p));
    for (Pattern& m : made) m.held.clear();
    for (const Pattern& inner : p.held) {
      std::vector<Pattern> choices;
      expand(inner, choices);
      std::vector<Pattern> next;
      for (const Pattern& m : made) {
        for (const Pattern& c : choices) {
          Pattern grown = copy_pattern(m);
          grown.held.push_back(copy_pattern(c));
          next.push_back(std::move(grown));
        }
      }
      made = std::move(next);
    }
    for (Pattern& m : made) out.push_back(std::move(m));
  }

  /// After a variant, the patterns of the values it holds, when parentheses follow.
  void parse_held(Pattern& p) {
    if (p.variant.empty() || !accept("(")) return;
    p.has_held = true;
    while (!is_punct(")")) {
      p.held.push_back(parse_inner_pattern());
      if (!accept(",")) break;
    }
    expect(")", "to close what the case takes from the variant");
  }

  /// The cases of a `match`, after its `{`. In a statement each case has a block; where the
  /// `match` gives a value (`gives`) each has an expression, and a `,` after it.
  std::vector<MatchArm> parse_arms(bool gives) {
    std::vector<MatchArm> arms;
    while (!is_punct("}")) {
      if (at_end()) fail(peek(), "E0203", "this `match` is not closed with `}`");
      MatchArm arm;
      arm.comments = peek().comments;
      arm.span = peek().span;
      const Token start = peek();
      for (;;) {
        Pattern p = parse_pattern();
        parse_held(p);
        arm.alts.push_back(std::move(p));
        if (!accept("|")) break;
      }
      // `|` inside parentheses: the case takes a value in one way for each choice there.
      std::uint64_t count = 0;
      for (const Pattern& p : arm.alts) count += ways(p);
      if (count > kMostWays) {
        fail(start, "E0311",
             "this case takes a value in " + std::string(count > 1000000 ? "more than a million" : std::to_string(count)) +
                 " ways, one for each choice at each `|`; a case takes at most " + std::to_string(kMostWays),
             "write it as several cases, or take the value with a name and test it after `if`");
      }
      if (count > arm.alts.size()) {
        arm.written = std::move(arm.alts);
        arm.alts.clear();
        for (const Pattern& p : arm.written) expand(p, arm.alts);
      }
      if (accept_word("if")) arm.guard = parse_expr();
      expect("=>", "after the case");
      if (gives) {
        if (is_punct("{")) {
          fail(peek(), "E0210", "a case of a `match` that gives a value holds an expression, not a block",
               "write the value after `=>`, or write the `match` as a statement and assign in each case");
        }
        arm.value = parse_expr();
        if (!accept(",") && !is_punct("}")) {
          fail(peek(), "E0201", "expected `,` after the value of a case, found " + describe(peek()));
        }
      } else {
        if (!is_punct("{")) {
          fail(peek(), "E0201", "a case of a `match` statement holds a block: `=> { ... }`, found " + describe(peek()),
               "a `match` whose cases are values stands where a value is used: `let x = match (v) { ... };`");
        }
        arm.body = std::make_unique<Block>(parse_block());
        accept(",");
      }
      arms.push_back(std::move(arm));
    }
    take();  // }
    return arms;
  }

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
      } else if (is_punct("(") && (e->kind == Expr::Kind::Index || e->kind == Expr::Kind::Call || e->kind == Expr::Kind::Apply)) {
        // steps[i](x), adder(1)(2): the value in front is a function, and it is called
        take();
        auto apply = make(Expr::Kind::Apply, e->span);
        apply->args.push_back(std::move(e));
        for (ExprPtr& arg : parse_args(")")) apply->args.push_back(std::move(arg));
        e = std::move(apply);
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
        e->high = t.high;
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
        if (t.text == "match") {  // match (n) { 0 => "none", _ => "some" }: the value of the case that takes n
          auto e = make(Expr::Kind::Match, t.span);
          take();
          expect("(", "after `match`");
          e->args.push_back(parse_expr());
          expect(")", "to close the value of `match`");
          expect("{", "to open the cases of `match`");
          e->arms = parse_arms(true);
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
          // `[:]`, or `[k: v, ...]`: a map, its entries in the order they are written.
          if (is_punct(":") && is_punct("]", 1)) {
            take();
            take();
            e->kind = Expr::Kind::Map;
            return e;
          }
          if (accept("]")) return e;
          ExprPtr first = parse_expr();
          if (accept(";")) {  // `[0.0; 4]`: an array of four copies of one value
            e->kind = Expr::Kind::Repeat;
            e->args.push_back(std::move(first));
            e->args.push_back(parse_expr());
            expect("]", "to close the array");
            return e;
          }
          if (!is_punct(":")) {
            e->args.push_back(std::move(first));
            if (accept(",")) {
              for (ExprPtr& rest : parse_args("]")) e->args.push_back(std::move(rest));
            } else {
              expect("]", "to close the list");
            }
            return e;
          }
          e->kind = Expr::Kind::Map;
          e->args.push_back(std::move(first));
          take();
          e->args.push_back(parse_expr());
          while (accept(",")) {
            if (is_punct("]")) break;
            e->args.push_back(parse_expr());
            expect(":", "between a key of the map and its value");
            e->args.push_back(parse_expr());
          }
          expect("]", "to close the map");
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

/// Whether bytes are UTF-8 text (RFC 3629: no longer form than a character needs, no
/// surrogate, nothing past U+10FFFF): what a string literal may hold as it is.
bool is_utf8(std::string_view text) {
  std::size_t i = 0;
  while (i < text.size()) {
    const auto c = static_cast<unsigned char>(text[i]);
    if (c < 0x80) {
      ++i;
      continue;
    }
    std::size_t more = 0;
    unsigned char low = 0x80;  // the range of the second byte
    unsigned char high = 0xBF;
    if (c >= 0xC2 && c <= 0xDF) {
      more = 1;
    } else if (c == 0xE0) {
      more = 2;
      low = 0xA0;
    } else if (c == 0xED) {
      more = 2;
      high = 0x9F;
    } else if (c >= 0xE1 && c <= 0xEF) {
      more = 2;
    } else if (c == 0xF0) {
      more = 3;
      low = 0x90;
    } else if (c == 0xF4) {
      more = 3;
      high = 0x8F;
    } else if (c >= 0xF1 && c <= 0xF3) {
      more = 3;
    } else {
      return false;
    }
    if (i + more >= text.size()) return false;
    const auto second = static_cast<unsigned char>(text[i + 1]);
    if (second < low || second > high) return false;
    for (std::size_t k = 2; k <= more; ++k) {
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
    const ExternDecl* open = nullptr;  // the `extern` block whose functions are being printed
    const auto close_extern = [this, &open]() {
      if (open == nullptr) return;
      --indent_;
      line("}");
      open = nullptr;
    };
    for (const Item& item : prog.items) {
      if (item.kind == Item::Kind::Func && item.func->instance) continue;  // made by the checker, not written
      const ExternDecl* external = item.kind == Item::Kind::Func && item.func->external ? item.func->external.get() : nullptr;
      if (external != open) close_extern();
      if (external != nullptr && external == open) {  // the next function of the block: no blank line
        extern_func(*item.func);
        continue;
      }
      // A blank line around every declaration; statements stay together.
      const bool together = item.kind == last && (item.kind == Item::Kind::Stmt || item.kind == Item::Kind::Import ||
                                                  item.kind == Item::Kind::Const);
      if (!first && !together) out_ += "\n";
      first = false;
      last = item.kind;
      comments(item.comments);
      if (external != nullptr) {
        std::string head = "extern " + quote(external->header);
        for (const std::string& source : external->sources) head += ", " + quote(source);
        line(head + " {");
        ++indent_;
        open = external;
        extern_func(*item.func);
        continue;
      }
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
        case Item::Kind::Import:
          line(std::string(item.import->is_private ? "private " : "") + "import " + quote(item.import->path) +
               (item.import->alias.empty() ? "" : " as " + item.import->alias) + ";");
          break;
        case Item::Kind::Const: {
          const ConstDecl& c = *item.constant;
          const std::string head = std::string(c.is_private ? "private " : "") + "const " + plain_name(c.name) +
                                   (c.type.empty() ? std::string() : ": " + plain_name(c.type.str())) + " = ";
          const std::string whole = head + expr(*c.init) + ";";
          // A list or a map too long for one line: its items, or its entries, as many to a line
          // as fit in 100 columns.
          const bool is_map = c.init->kind == Expr::Kind::Map;
          if (whole.size() <= 100 || (c.init->kind != Expr::Kind::List && !is_map) || c.init->args.empty()) {
            line(whole);
            break;
          }
          line(head + "[");
          ++indent_;
          const std::size_t room = 100 - static_cast<std::size_t>(indent_) * 2;
          const std::size_t step = is_map ? 2 : 1;
          std::string row;
          for (std::size_t i = 0; i + step <= c.init->args.size(); i += step) {
            const std::string item = is_map ? expr(*c.init->args[i]) + ": " + expr(*c.init->args[i + 1]) : expr(*c.init->args[i]);
            const std::string piece = item + (i + step < c.init->args.size() ? "," : "");
            if (!row.empty() && row.size() + 1 + piece.size() > room) {
              line(row);
              row.clear();
            }
            row += (row.empty() ? "" : " ") + piece;
          }
          line(row);
          --indent_;
          line("];");
          break;
        }
        case Item::Kind::Struct:
          line(std::string(item.record->is_private ? "private " : "") + "struct " + plain_name(item.record->name) +
               type_params(item.record->type_params, item.record->type_bounds) + " {");
          ++indent_;
          for (const Param& field : item.record->fields) {
            line(std::string(field.is_private ? "private " : "") + field.name + ": " + plain_name(field.type.str()) + ",");
          }
          --indent_;
          line("}");
          break;
        case Item::Kind::Trait:
          line(std::string(item.trait->is_private ? "private " : "") + "trait " + plain_name(item.trait->name) + " {");
          ++indent_;
          for (const FuncDecl& fn : item.trait->functions) {
            comments(fn.comments);
            std::string head = "def " + fn.name + "(" + params(fn.params) + ")";
            head += result(fn);
            line(head + ";");
          }
          --indent_;
          line("}");
          break;
        case Item::Kind::Enum:
          line(std::string(item.choice->is_private ? "private " : "") + "enum " + plain_name(item.choice->name) +
               type_params(item.choice->type_params, item.choice->type_bounds) + " {");
          ++indent_;
          for (const VariantDecl& variant : item.choice->variants) {
            std::string text = plain_name(variant.name);
            for (std::size_t i = 0; i < variant.fields.size(); ++i) {
              text += (i == 0 ? "(" : ", ") + plain_name(variant.fields[i].str());
            }
            line(text + (variant.fields.empty() ? "," : "),"));
          }
          --indent_;
          line("}");
          break;
      }
    }
    close_extern();
    if (!prog.trailing_comments.empty() && !first) out_ += "\n";
    comments(prog.trailing_comments);
    return out_;
  }

  /// A function of an `extern` block: its head, and the name C++ calls it by when that is
  /// another.
  void extern_func(const FuncDecl& fn) {
    comments(fn.comments);
    std::string head = "def " + plain_name(fn.name) + "(" + params(fn.params) + ")" + result(fn);
    if (fn.cpp_name != fn.name) head += " = " + quote(fn.cpp_name);
    line(head + ";");
  }

  static std::string expr(const Expr& e) {
    switch (e.kind) {
      case Expr::Kind::Int:
      case Expr::Kind::Float:
      case Expr::Kind::Duration:
      case Expr::Kind::Angle: return e.text;
      case Expr::Kind::String: return quote(e.text);
      case Expr::Kind::Bool: return e.boolean ? "true" : "false";
      case Expr::Kind::Ident: return plain_name(e.text);
      case Expr::Kind::List: return "[" + list(e.args, 0) + "]";
      case Expr::Kind::Map: {
        if (e.args.empty()) return "[:]";
        std::string out = "[";
        for (std::size_t i = 0; i + 1 < e.args.size(); i += 2) {
          out += (i == 0 ? "" : ", ") + expr(*e.args[i]) + ": " + expr(*e.args[i + 1]);
        }
        return out + "]";
      }
      case Expr::Kind::Repeat: return "[" + expr(*e.args[0]) + "; " + expr(*e.args[1]) + "]";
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
        if (!fn.ret.empty()) head += " -> " + plain_name(fn.ret.str());
        if (fn.arrow && fn.body.stmts.size() == 1 && fn.body.stmts[0]->value) return head + " => " + expr(*fn.body.stmts[0]->value);
        // A body: its statements on lines of their own, one step in; see line().
        Formatter inner;
        inner.block_body(fn.body);
        return head + " {\n" + inner.out_ + "}";
      }
      case Expr::Kind::Apply: {
        std::string out = expr(*e.args[0]) + "(";
        for (std::size_t i = 1; i < e.args.size(); ++i) out += (i > 1 ? ", " : "") + expr(*e.args[i]);
        return out + ")";
      }
      case Expr::Kind::Call: {
        if (e.written) return expr(*e.written);
        // The name as written: the checker adds the types a generic function is used with (`first<Int>`).
        const std::string callee = plain_name(e.text.substr(0, e.text.find('<')));
        if (e.method != 0 && !e.args.empty()) {  // as written: x.name(args)
          const Expr& first = e.args[0]->kind == Expr::Kind::InOut ? *e.args[0]->args[0] : *e.args[0];
          const std::size_t dot = callee.rfind('.');
          std::string out = child(first, kPostfixLevel, false) + "." + (dot == std::string::npos ? callee : callee.substr(dot + 1)) + "(";
          if (e.names.empty()) return out + list(e.args, 1) + ")";
          for (std::size_t i = 1; i < e.args.size(); ++i) {  // shapes.Circle(r: 1.5): a struct of a file reached by name
            out += i > 1 ? ", " : "";
            if (i < e.names.size() && !e.names[i].empty()) out += e.names[i] + ": ";
            out += expr(*e.args[i]);
          }
          return out + ")";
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
      case Expr::Kind::Match: break;
    }
    // Every other kind has returned: a match, its cases on lines of their own, one step in; see line().
    std::string out = "match (" + expr(*e.args[0]) + ") {\n";
    for (const MatchArm& arm : e.arms) {
      for (const std::string& c : arm.comments) out += "  " + c + "\n";
      out += "  " + stepped_in(case_head(arm) + " => " + expr(*arm.value)) + ",\n";
    }
    return out + "}";
  }

  /// One pattern as it is written: `Circle(r)`, `_`, `0 .. 10`, `Some(Circle(_))`, `r`,
  /// `Some(1 | 2)`.
  static std::string pattern_text(const Pattern& p) {
    std::string out;
    if (!p.either.empty()) {
      for (const Pattern& q : p.either) out += (out.empty() ? "" : " | ") + pattern_text(q);
      return out;
    }
    if (!p.variant.empty()) {
      out = plain_name(p.variant);
    } else if (!p.name.empty()) {
      out = plain_name(p.name);
    } else {
      out = expr(*p.value) + (p.upto ? " .. " + expr(*p.upto) : "");
    }
    if (p.has_held) {
      out += "(";
      for (std::size_t i = 0; i < p.held.size(); ++i) out += (i > 0 ? ", " : "") + pattern_text(p.held[i]);
      out += ")";
    }
    return out;
  }

  /// A case as it is written, up to its `=>`: `Circle(r)`, `Red | Green`, `0 .. 10 | 99`, `_`.
  static std::string case_head(const MatchArm& arm) {
    std::string head;
    for (const Pattern& p : arm.written.empty() ? arm.alts : arm.written) head += (head.empty() ? "" : " | ") + pattern_text(p);
    if (arm.guard) head += " if " + expr(*arm.guard);
    return head;
  }

  /// Text of several lines, its later lines one step further in.
  static std::string stepped_in(const std::string& text) {
    std::string out;
    for (const char c : text) {
      out += c;
      if (c == '\n') out += "  ";
    }
    return out;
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

  /// ` -> Result with effects` of a function's head. A result that is a function type
  /// without effects of its own stands in parentheses when the function has effects: the
  /// `with` would be read as the result's otherwise.
  static std::string result(const FuncDecl& fn) {
    std::string out;
    if (!fn.ret.empty()) {
      const std::string type = plain_name(fn.ret.str());
      out += " -> " + (fn.ret.is_fn && fn.has_effects && !fn.ret.fn_has_effects ? "(" + type + ")" : type);
    }
    if (fn.has_effects) out += " with " + effect_names(fn.effects);
    return out;
  }

  static std::string params(const std::vector<Param>& ps) {
    std::string out;
    for (std::size_t i = 0; i < ps.size(); ++i) {
      out += (i > 0 ? ", " : "") + std::string(ps[i].inout ? "inout " : "") + ps[i].name;
      if (!ps[i].type.empty()) out += ": " + plain_name(ps[i].type.str());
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
  static std::string type_params(const std::vector<std::string>& names, const std::vector<std::vector<std::string>>& bounds) {
    std::string out;
    for (std::size_t i = 0; i < names.size(); ++i) {
      out += (i == 0 ? "<" : ", ") + names[i];
      if (i >= bounds.size()) continue;
      for (std::size_t k = 0; k < bounds[i].size(); ++k) out += (k == 0 ? ": " : " + ") + plain_name(bounds[i][k]);
    }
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
    std::string head = std::string(fn.is_private ? "private " : "") + (fn.export_name.empty() ? "" : "export ") + keyword + " " +
                       plain_name(fn.name);
    head += type_params(fn.type_params, fn.type_bounds);
    const bool hook = keyword == "on" && (fn.name == "activate" || fn.name == "passivate") && fn.params.empty();
    if (keyword == "on" && fn.name == "failure") {
      head += "(" + fn.params.at(0).name + ", " + fn.params.at(1).name + ")";
    } else if (!hook) {
      head += "(" + params(fn.params) + ")";
      head += result(fn);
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
      line("state " + s.name + ": " + plain_name(s.type.str()) + " = " + expr(*s.init) + ";");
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
        if (!s.type.empty()) text += ": " + plain_name(s.type.str());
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
          line(case_head(arm) + " => {");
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

namespace {
/// The kernels of std:list: the functions whose calls of the functions they are handed a
/// compiled program shares out among its threads.
bool is_kernel_name(const std::string& name) {
  return name == "par_collect" || name == "par_collect_range" || name == "par_fold" || name == "par_fold_range" ||
         name == "par_for" || name == "par_for_range";
}
}  // namespace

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
                                                       std::vector<std::string>* joined, std::vector<Diagnostic>& diagnostics,
                                                       std::vector<int>& files) {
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
      if (name == "std:list") {
        for (Item& declared : out.back()->items) {
          if (declared.func && is_kernel_name(declared.func->name)) declared.func->kernel = true;
        }
      }
      files.push_back(kLibraryFile + k);
      todo.push_back(out.back().get());
      if (joined != nullptr) joined->push_back(name);
    }
  }
  return out;
}


/// One `import`, with the file it names.
struct ImportUse {
  int from = 0;       ///< the file that holds the import
  int target = -1;    ///< the file imported (a module of the library: kLibraryFile + k); -1: none
  std::string alias;  ///< the name after `as`; empty: the declarations join the program's names
  bool is_private = false;  ///< `private import`: the name is not reached through the file
  Span span;
};

/// The imports of one file. `find` gives the place of an imported file among the program's files;
/// none for a module of the library, which imports only modules of the library.
void imports_of(const ast::Program& file, int from, const std::function<int(const std::string&)>& find, std::vector<ImportUse>& out) {
  for (const Item& item : file.items) {
    if (item.kind != Item::Kind::Import) continue;
    ImportUse use;
    use.from = from;
    use.alias = item.import->alias;
    use.is_private = item.import->is_private;
    use.span = item.import->span;
    if (names_library(item.import->path)) {
      const int k = library_index(item.import->path);
      use.target = k < 0 ? -1 : kLibraryFile + k;
    } else {
      use.target = item.import->path.empty() || !find ? -1 : find(item.import->path);
    }
    out.push_back(std::move(use));
  }
}

/// Gives each declaration that is not known in every file its name in the program
/// (`area$2`: see plain_name), and writes that name wherever its own file, or a file that
/// imports it by name (`shapes.area`), uses it. After this the program holds one name per
/// declaration, and nothing after it needs to know which file a name was written in -
/// except for what only a value's type can tell: `x.name(...)` and the cases of a `match`,
/// which the checker settles with `ModuleNames`.
///
/// Not known in every file: a `private` declaration, and every `def`, `const`, `struct`
/// and `enum` of a file that is only imported by name. Actors, spaces and gates are the
/// program's: they keep their one name.
class Namer {
 public:
  Namer(ModuleNames& names, std::vector<Diagnostic>& diagnostics) : names_(names), diags_(diagnostics) {}

  /// `fresh`: the imported files that join the program now (not the one it starts in).
  void run(ast::Program& program, const std::vector<ImportUse>& uses, const std::vector<int>& fresh) {
    std::set<int> plain;
    std::set<int> named;
    for (const ImportUse& use : uses) {
      if (use.target >= 0) (use.alias.empty() ? plain : named).insert(use.target);
    }
    for (const int file : fresh) {
      if (named.count(file) != 0 && plain.count(file) == 0) names_.by_name.insert(file);
    }
    for (Item& item : program.items) declare(item, false);
    for (Item& item : program.items) declare(item, true);
    for (const ImportUse& use : uses) {
      if (use.target < 0) continue;
      if (!use.alias.empty()) {
        std::map<std::string, int>& known = names_.aliases[use.from];
        const auto found = known.find(use.alias);
        if (found != known.end() && found->second != use.target) {
          error(use.span, "`" + use.alias + "` already names another imported file here", "give this one another name");
        } else if (declared_[use.from].count(use.alias) != 0) {
          error(use.span, "`" + use.alias + "` is already declared in this file", "give the imported file another name");
        } else {
          known[use.alias] = use.target;
          if (use.is_private) names_.hidden[use.from].insert(use.alias);
        }
      } else if (names_.by_name.count(use.target) != 0) {
        // A file a session reached by name before, imported plainly now: this file knows its names.
        const auto offered = names_.offers.find(use.target);
        if (offered == names_.offers.end()) continue;
        for (const auto& [written, name] : offered->second) {
          if (names_.offers[use.from].count(written) != 0) continue;  // the file's own declaration of that name stands
          names_.own[use.from].emplace(written, name);
        }
      }
    }
    for (Item& item : program.items) settle(item);
  }

 private:
  void error(Span span, std::string message, std::string hint = {}, std::string code = "E0305") {
    Diagnostic d;
    d.code = std::move(code);
    d.message = std::move(message);
    d.span = span;
    d.hint = std::move(hint);
    diags_.push_back(std::move(d));
  }

  /// The name a declaration of `file` has in the program, noted for the file and for those that import it.
  void name(std::string& written, int file, bool is_private) {
    if (written.find('$') != std::string::npos) return;  // named already
    declared_[file].insert(written);
    const bool local = is_private || names_.by_name.count(file) != 0;
    const std::string plain = written;
    if (local) {
      written += "$" + std::to_string(file);
      names_.own[file][plain] = written;
    }
    if (!is_private) names_.offers[file][plain] = written;
  }

  /// First the types, the constants and the plain functions; then (`methods`) the functions
  /// of a type, which take the name of their type.
  void declare(Item& item, bool methods) {
    switch (item.kind) {
      case Item::Kind::Func:
      case Item::Kind::Generic: {
        FuncDecl& fn = *item.func;
        const int file = fn.span.file;
        const std::size_t dot = fn.name.find('.');
        if (methods != (dot != std::string::npos) || fn.name.find('$') != std::string::npos) break;
        if (!methods) {
          if (fn.name == "main" && fn.is_private) {
            error(fn.span, "`main` is where the program starts: it is not private", "", "E0214");
            fn.is_private = false;
          }
          if (fn.name == "main" && names_.by_name.count(file) == 0) break;
          name(fn.name, file, fn.is_private);
          break;
        }
        const std::string* owner = own(file, fn.name.substr(0, dot));
        fn.name = (owner != nullptr ? *owner : fn.name.substr(0, dot)) + fn.name.substr(dot) +
                  (fn.is_private ? "$" + std::to_string(file) : std::string());
        break;
      }
      case Item::Kind::Const:
        if (!methods) name(item.constant->name, item.constant->span.file, item.constant->is_private);
        break;
      case Item::Kind::Struct:
        if (!methods) name(item.record->name, item.record->span.file, item.record->is_private);
        break;
      case Item::Kind::Trait:
        if (!methods) name(item.trait->name, item.trait->span.file, item.trait->is_private);
        break;
      case Item::Kind::Enum:
        if (methods) break;
        name(item.choice->name, item.choice->span.file, item.choice->is_private);
        for (VariantDecl& variant : item.choice->variants) {
          name(variant.name, item.choice->span.file, item.choice->is_private);
          if (variant.name.find('$') != std::string::npos) names_.variants.insert(variant.name);
        }
        break;
      case Item::Kind::Actor:
        if (!methods) {
          declared_[item.actor->span.file].insert(item.actor->name);
          names_.offers[item.actor->span.file][item.actor->name] = item.actor->name;
        }
        break;
      case Item::Kind::Space:
        if (!methods) {
          declared_[item.space->span.file].insert(item.space->name);
          names_.offers[item.space->span.file][item.space->name] = item.space->name;
        }
        break;
      default: break;
    }
  }

  const std::string* own(int file, const std::string& written) const {
    const auto mine = names_.own.find(file);
    if (mine == names_.own.end()) return nullptr;
    const auto found = mine->second.find(written);
    return found == mine->second.end() ? nullptr : &found->second;
  }
  const std::string* own(const std::string& written) const { return own(file_, written); }

  /// The file `alias` names in the file being settled; -1 when it names none.
  int module(const std::string& alias) const {
    const auto mine = names_.aliases.find(file_);
    if (mine == names_.aliases.end()) return -1;
    const auto found = mine->second.find(alias);
    return found == mine->second.end() ? -1 : found->second;
  }
  /// The file that `file` imports as `alias`, where it offers it (not a `private import`): what
  /// `geo.shapes` names when `geo` names `file`. -1 when it offers none by that name.
  int nested(int file, const std::string& alias) const {
    const auto theirs = names_.aliases.find(file);
    if (theirs == names_.aliases.end()) return -1;
    const auto found = theirs->second.find(alias);
    if (found == theirs->second.end()) return -1;
    const auto hidden = names_.hidden.find(file);
    if (hidden != names_.hidden.end() && hidden->second.count(alias) != 0) return -1;
    return found->second;
  }
  /// `geo.shapes`, as written in front of a type's or a trait's name: the file it names, or -1.
  int module_path(const std::string& dotted) const {
    std::size_t at = dotted.find('.');
    int file = module(dotted.substr(0, at));
    while (file >= 0 && at != std::string::npos) {
      const std::size_t next = dotted.find('.', at + 1);
      file = nested(file, dotted.substr(at + 1, next == std::string::npos ? std::string::npos : next - at - 1));
      at = next;
    }
    return file;
  }
  /// `alias.written`: its name in the program. What the file does not offer stays as it is
  /// written, and the checker says that there is no such name.
  std::string offered(int target, const std::string& alias, const std::string& written) const {
    const auto file = names_.offers.find(target);
    if (file != names_.offers.end()) {
      const auto found = file->second.find(written);
      if (found != file->second.end()) return found->second;
    }
    return alias + "." + written;
  }

  bool local(const std::string& name) const {
    for (const auto& scope : scopes_) {
      if (scope.count(name) != 0) return true;
    }
    return false;
  }
  bool takes_function(const std::string& name) const {
    for (std::size_t i = scopes_.size(); i-- > 0;) {
      if (scopes_[i].count(name) != 0) return fn_scopes_[i].count(name) != 0;
    }
    return false;
  }
  void push() {
    scopes_.emplace_back();
    fn_scopes_.emplace_back();
  }
  void pop() {
    scopes_.pop_back();
    fn_scopes_.pop_back();
  }
  void variable(const std::string& name, bool is_fn = false) {
    scopes_.back().insert(name);
    if (is_fn) fn_scopes_.back().insert(name);
  }
  /// A module's name in front of a `.`: a plain name that is no variable here, or a module
  /// reached through one (`geo.shapes`).
  int module_in_front(const Expr& e) const {
    if (e.kind == Expr::Kind::Ident) return local(e.text) ? -1 : module(e.text);
    if (e.kind == Expr::Kind::Field && e.args.size() == 1 && e.args[0]) {
      const int outer = module_in_front(*e.args[0]);
      return outer < 0 ? -1 : nested(outer, e.text);
    }
    return -1;
  }
  /// The modules in front of a `.` as they are written: `geo.shapes`.
  static std::string written_path(const Expr& e) {
    if (e.kind == Expr::Kind::Field && e.args.size() == 1 && e.args[0]) return written_path(*e.args[0]) + "." + e.text;
    return e.text;
  }

  void type(TypeRef& ref) {
    if (ref.empty()) return;
    for (TypeRef& p : ref.fn_params) type(p);
    for (TypeRef& p : ref.args) type(p);
    if (ref.elem) type(*ref.elem);
    if (ref.elem2) type(*ref.elem2);
    if (ref.is_fn) return;
    if (ref.name == "Array" && !ref.arg.empty()) {  // Array<Float, BLADES>: the constant, as an expression names it
      if (const std::size_t dot = ref.arg.rfind('.'); dot != std::string::npos) {
        const std::string path = ref.arg.substr(0, dot);
        const int target = module_path(path);
        if (target >= 0) ref.arg = offered(target, path, ref.arg.substr(dot + 1));
      } else if (!local(ref.arg)) {
        if (const std::string* mine = own(ref.arg)) ref.arg = *mine;
      }
      return;
    }
    if (const std::size_t dot = ref.name.rfind('.'); dot != std::string::npos) {
      const std::string path = ref.name.substr(0, dot);
      const int target = module_path(path);
      if (target >= 0) ref.name = offered(target, path, ref.name.substr(dot + 1));
      return;
    }
    if (type_params_ != nullptr && std::find(type_params_->begin(), type_params_->end(), ref.name) != type_params_->end()) return;
    // A variant is no type: `Int(Int)` of an enum leaves the type `Int` as it is.
    if (const std::string* mine = own(ref.name); mine != nullptr && names_.variants.count(*mine) == 0) ref.name = *mine;
  }

  /// The traits a name asks of its type, by the names they have in the program.
  void bounds(std::vector<std::vector<std::string>>& asked) {
    for (std::vector<std::string>& traits : asked) {
      for (std::string& trait : traits) {
        if (const std::size_t dot = trait.rfind('.'); dot != std::string::npos) {
          const std::string path = trait.substr(0, dot);
          const int target = module_path(path);
          if (target >= 0) trait = offered(target, path, trait.substr(dot + 1));
        } else if (const std::string* mine = own(trait)) {
          trait = *mine;
        }
      }
    }
  }

  /// The names a case gives its values are variables of the case. A name that is one of this
  /// file's variants with a name of its own (`Red` of a private enum) takes that name: the
  /// checker makes it the variant where the value has it, and the case's body reads it by
  /// that name either way.
  void case_names(Pattern& p) {
    if (!p.name.empty()) {
      const std::string* mine = own(p.name);
      if (mine != nullptr && names_.variants.count(*mine) != 0) {
        p.name = *mine;
      } else {
        variable(p.name);
      }
    }
    for (Pattern& inner : p.held) case_names(inner);
  }

  void expr(Expr& e) {
    switch (e.kind) {
      case Expr::Kind::Ident:
        if (!local(e.text)) {
          if (const std::string* mine = own(e.text)) e.text = *mine;
        }
        return;
      case Expr::Kind::Field:
        if (const int target = module_in_front(*e.args[0]); target >= 0) {  // shapes.LIMIT, geo.shapes.Empty
          e.text = offered(target, written_path(*e.args[0]), e.text);
          e.kind = Expr::Kind::Ident;
          e.args.clear();
          return;
        }
        break;
      case Expr::Kind::Call:
        if (e.method == 1 && !e.args.empty()) {
          if (const int target = module_in_front(*e.args[0]); target >= 0) {  // shapes.area(c), geo.shapes.Circle(2.0)
            e.text = offered(target, written_path(*e.args[0]), e.text);
            e.args.erase(e.args.begin());
            if (!e.names.empty()) e.names.erase(e.names.begin());
            e.method = 0;
          }
        } else if (e.method == 0 && !takes_function(e.text)) {
          if (const std::string* mine = own(e.text)) e.text = *mine;
        }
        break;
      case Expr::Kind::Lambda:
        if (e.lambda) {
          push();
          for (Param& p : e.lambda->params) {
            type(p.type);
            variable(p.name, p.type.is_fn);
          }
          type(e.lambda->ret);
          block(e.lambda->body);
          pop();
        }
        return;
      case Expr::Kind::Match:  // which variant a case names is the checker's to say: the value's type tells
        expr(*e.args[0]);
        for (MatchArm& arm : e.arms) {
          push();
          for (Pattern& p : arm.alts) case_names(p);
          if (arm.guard) expr(*arm.guard);
          if (arm.value) expr(*arm.value);
          pop();
        }
        return;
      default: break;
    }
    for (ExprPtr& a : e.args) {
      if (a) expr(*a);
    }
    if (e.block) block(*e.block);
  }

  void block(Block& b) {
    push();
    for (auto& s : b.stmts) stmt(*s);
    pop();
  }

  void stmt(Stmt& s) {
    type(s.type);
    if (s.value) expr(*s.value);
    if (s.value2) expr(*s.value2);
    if (s.target) expr(*s.target);
    for (ExprPtr& a : s.args) expr(*a);
    for (ExprPtr& a : s.operands) expr(*a);
    for (Modifier& m : s.mods) {
      if (m.arg) expr(*m.arg);
    }
    switch (s.kind) {
      case Stmt::Kind::Let:
      case Stmt::Kind::Var: variable(s.name); break;
      case Stmt::Kind::Assign:
        if (!s.name.empty() && !local(s.name)) {
          if (const std::string* mine = own(s.name)) s.name = *mine;
        }
        break;
      case Stmt::Kind::ForRange:
      case Stmt::Kind::ForIn:
        push();
        variable(s.name);
        if (s.body) block(*s.body);
        pop();
        return;
      case Stmt::Kind::Match:
        for (MatchArm& arm : s.arms) {
          push();
          for (Pattern& p : arm.alts) case_names(p);
          if (arm.guard) expr(*arm.guard);
          if (arm.body) block(*arm.body);
          pop();
        }
        return;
      default: break;
    }
    if (s.body) block(*s.body);
    if (s.orelse) block(*s.orelse);
  }

  void function(FuncDecl& fn, const std::vector<StateDecl>* state) {
    scopes_.clear();
    fn_scopes_.clear();
    push();
    if (state != nullptr) {
      for (const StateDecl& held : *state) variable(held.name);
    }
    for (Param& p : fn.params) {
      type(p.type);
      variable(p.name, p.type.is_fn);
    }
    type(fn.ret);
    block(fn.body);
    pop();
  }

  void props(std::vector<KeyValue>& all) {
    for (KeyValue& kv : all) {
      if (kv.value) expr(*kv.value);
    }
  }

  void settle(Item& item) {
    scopes_.clear();
    fn_scopes_.clear();
    type_params_ = nullptr;
    switch (item.kind) {
      case Item::Kind::Func:
      case Item::Kind::Generic:
        file_ = item.func->span.file;
        type_params_ = &item.func->type_params;
        bounds(item.func->type_bounds);
        function(*item.func, nullptr);
        break;
      case Item::Kind::Trait: {
        // `Self` is the type that has the trait: it is no name of the file.
        static const std::vector<std::string> self = {"Self"};
        file_ = item.trait->span.file;
        type_params_ = &self;
        for (FuncDecl& fn : item.trait->functions) {
          for (Param& p : fn.params) type(p.type);
          type(fn.ret);
        }
        break;
      }
      case Item::Kind::Const:
        file_ = item.constant->span.file;
        type(item.constant->type);
        if (item.constant->init) expr(*item.constant->init);
        break;
      case Item::Kind::Struct:
        file_ = item.record->span.file;
        type_params_ = &item.record->type_params;
        bounds(item.record->type_bounds);
        for (Param& field : item.record->fields) type(field.type);
        break;
      case Item::Kind::Enum:
        file_ = item.choice->span.file;
        type_params_ = &item.choice->type_params;
        bounds(item.choice->type_bounds);
        for (VariantDecl& variant : item.choice->variants) {
          for (TypeRef& held : variant.fields) type(held);
        }
        break;
      case Item::Kind::Actor:
        file_ = item.actor->span.file;
        props(item.actor->options);
        for (StateDecl& held : item.actor->state) {
          type(held.type);
          if (held.init) expr(*held.init);
        }
        for (FuncDecl& handler : item.actor->handlers) function(handler, &item.actor->state);
        break;
      case Item::Kind::Gate:
        file_ = item.gate->span.file;
        push();
        for (Param& p : item.gate->params) {
          type(p.type);
          variable(p.name);
        }
        block(item.gate->body);
        break;
      case Item::Kind::Defcal:
        file_ = item.defcal->span.file;
        props(item.defcal->props);
        push();
        for (Param& p : item.defcal->params) {
          type(p.type);
          variable(p.name);
        }
        if (item.defcal->body) block(*item.defcal->body);
        break;
      case Item::Kind::Space:
        file_ = item.space->span.file;
        props(item.space->props);
        break;
      case Item::Kind::Config:
        file_ = item.config->span.file;
        props(item.config->props);
        break;
      case Item::Kind::Stmt:
        // The statements of a file share its variables, one statement after another.
        file_ = item.stmt->span.file;
        scopes_.push_back(top_[file_]);
        fn_scopes_.emplace_back();
        stmt(*item.stmt);
        top_[file_] = scopes_.front();
        break;
      case Item::Kind::Import: break;
    }
  }

  ModuleNames& names_;
  std::vector<Diagnostic>& diags_;
  std::map<int, std::set<std::string>> declared_;  ///< file -> the names it declares, as written
  std::map<int, std::set<std::string>> top_;       ///< file -> the variables of its statements so far
  int file_ = 0;
  std::vector<std::set<std::string>> scopes_;
  std::vector<std::set<std::string>> fn_scopes_;  ///< of each scope: the names that take a function
  const std::vector<std::string>* type_params_ = nullptr;
};

/// Names a joined program (see Namer) and leaves the names with it for the checker.
void name_program(ast::Program& program, const std::vector<ImportUse>& uses, const std::vector<int>& fresh,
                  const std::shared_ptr<const ModuleNames>& before, std::vector<Diagnostic>& diagnostics) {
  auto names = std::make_shared<ModuleNames>(before ? *before : ModuleNames());
  Namer(*names, diagnostics).run(program, uses, fresh);
  program.names = std::move(names);
}

}  // namespace

void join_library(ast::Program& program, std::vector<Diagnostic>& diagnostics, const std::vector<std::string>& taken,
                  std::vector<std::string>* joined, std::shared_ptr<const ModuleNames> before) {
  std::vector<int> fresh;
  std::vector<std::unique_ptr<ast::Program>> library = library_for({&program}, taken, joined, diagnostics, fresh);
  std::vector<ImportUse> uses;
  const auto no_file = [](const std::string&) { return -1; };
  imports_of(program, 0, no_file, uses);
  for (std::size_t k = 0; k < library.size(); ++k) imports_of(*library[k], fresh[k], no_file, uses);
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
  name_program(program, uses, fresh, before, diagnostics);
}

namespace {

// --- packages ------------------------------------------------------------------
// A package is a directory with a file `conforma.package`: its name, its version, and
// the packages it needs, each with the versions it takes. The package of a program is
// the nearest such directory from the file it starts in upwards; the packages it needs
// are the directories `packages/<name>` beside its manifest. `import "geometry:shapes";`
// names the file shapes.conforma of the package `geometry`. Nothing is read until an
// import names a package, so a manifest above a program that uses none changes nothing.

constexpr const char* kManifest = "conforma.package";

/// `dir` and a path in it, as one path ("" is the current directory).
std::string within(const std::string& dir, const std::string& path) {
  return dir.empty() ? tidy_path(path) : tidy_path(dir + "/" + path);
}

/// A directory as a message shows it.
std::string shown_dir(const std::string& dir) { return dir.empty() ? std::string(".") : dir; }

bool is_package_name(std::string_view s) {
  if (s.empty() || !(std::isalpha(static_cast<unsigned char>(s[0])) != 0 || s[0] == '_')) return false;
  return std::all_of(s.begin(), s.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; });
}

/// `geometry:shapes`: a file of a package. False for the library (`std:`) and for paths.
bool names_package(std::string_view path, std::string& package, std::string& inside) {
  const std::size_t colon = path.find(':');
  if (colon == std::string_view::npos) return false;
  const std::string_view name = path.substr(0, colon);
  if (name == "std" || !is_package_name(name)) return false;
  package = std::string(name);
  inside = std::string(path.substr(colon + 1));
  return true;
}

/// "1", "1.2" or "1.2.3": one to three whole numbers. False for anything else.
bool version_numbers(std::string_view text, std::vector<std::uint64_t>& out) {
  out.clear();
  std::size_t at = 0;
  while (true) {
    const std::size_t dot = std::min(text.find('.', at), text.size());
    const std::string_view part = text.substr(at, dot - at);
    if (part.empty() || part.size() > 9) return false;
    std::uint64_t n = 0;
    for (const char c : part) {
      if (c < '0' || c > '9') return false;
      n = n * 10 + static_cast<std::uint64_t>(c - '0');
    }
    out.push_back(n);
    if (dot == text.size()) break;
    at = dot + 1;
  }
  return out.size() <= 3;
}

bool is_version(std::string_view text) {
  std::vector<std::uint64_t> parts;
  return version_numbers(text, parts) && parts.size() == 3;
}

bool is_requirement(std::string_view text) {
  std::vector<std::uint64_t> parts;
  if (!text.empty() && text[0] == '=') return version_numbers(text.substr(1), parts) && parts.size() == 3;
  return version_numbers(text, parts);
}

/// Whether `version` (1.4.0) is one that `wanted` takes. `=1.4.0` takes that version only;
/// otherwise the version given, or a later one that keeps what it offers: `1.2` takes 1.2.0
/// up to before 2.0.0, `0.3` takes 0.3.0 up to before 0.4.0, `0.0.3` takes 0.0.3 only.
bool takes(std::string_view wanted, std::string_view version) {
  std::vector<std::uint64_t> have;
  std::vector<std::uint64_t> want;
  if (!version_numbers(version, have) || have.size() != 3) return false;
  if (!wanted.empty() && wanted[0] == '=') return version_numbers(wanted.substr(1), want) && want == have;
  if (!version_numbers(wanted, want)) return false;
  const std::size_t given = want.size();
  want.resize(3, 0);
  std::vector<std::uint64_t> below = {want[0] + 1, 0, 0};
  if (want[0] == 0) {
    if (given >= 2 && want[1] > 0) {
      below = {0, want[1] + 1, 0};
    } else if (given == 3) {
      below = {0, 0, want[2] + 1};
    } else if (given == 2) {
      below = {0, 1, 0};
    }
  }
  return have >= want && have < below;
}

struct Package {
  std::string name;
  std::string version;
  std::string dir;       ///< its directory, as the program's files are named
  std::string manifest;  ///< the path of its conforma.package
  struct Need {
    std::string name;
    std::string wanted;
    int line = 0;
  };
  std::vector<Need> needs;
  bool ok = false;  ///< read, and its manifest says what a package must say
};

/// The lines of a manifest, read into `package`; each problem as "path:line: what".
void read_manifest(const std::string& text, Package& package, std::vector<std::string>& problems) {
  bool named = false;
  bool versioned = false;
  int number = 0;
  std::size_t at = 0;
  const std::size_t before = problems.size();
  while (at <= text.size()) {
    const std::size_t end = std::min(text.find('\n', at), text.size());
    std::string_view line(text.data() + at, end - at);
    at = end + 1;
    ++number;
    if (const std::size_t hash = line.find('#'); hash != std::string_view::npos) line = line.substr(0, hash);
    std::vector<std::string> words;
    std::size_t i = 0;
    while (i < line.size()) {
      while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i])) != 0) ++i;
      std::size_t j = i;
      while (j < line.size() && std::isspace(static_cast<unsigned char>(line[j])) == 0) ++j;
      if (j > i) words.emplace_back(line.substr(i, j - i));
      i = j;
    }
    if (words.empty()) continue;
    const std::string where = package.manifest + ":" + std::to_string(number) + ": ";
    if (words[0] == "name") {
      if (named) {
        problems.push_back(where + "the package is named twice");
      } else if (words.size() != 2 || !is_package_name(words[1]) || words[1] == "std") {
        problems.push_back(where + "`name` takes one name of letters, digits and `_` (not `std`): `name geometry`");
      } else {
        package.name = words[1];
      }
      named = true;
    } else if (words[0] == "version") {
      if (versioned) {
        problems.push_back(where + "the version is given twice");
      } else if (words.size() != 2 || !is_version(words[1])) {
        problems.push_back(where + "`version` takes three whole numbers: `version 1.4.0`");
      } else {
        package.version = words[1];
      }
      versioned = true;
    } else if (words[0] == "needs") {
      if (words.size() != 3 || !is_package_name(words[1]) || words[1] == "std" || !is_requirement(words[2])) {
        problems.push_back(where + "`needs` takes a package's name and the versions it takes: `needs text 0.3`, `needs text =0.3.1`");
      } else if (std::any_of(package.needs.begin(), package.needs.end(), [&](const Package::Need& n) { return n.name == words[1]; })) {
        problems.push_back(where + "`" + words[1] + "` is needed twice");
      } else {
        package.needs.push_back({words[1], words[2], number});
      }
    } else {
      problems.push_back(where + "`" + words[0] + "` is not a line of a package: the lines are `name`, `version` and `needs`");
    }
  }
  if (!named) problems.push_back(package.manifest + ": the package has no name: a line `name geometry`");
  if (!versioned) problems.push_back(package.manifest + ": the package has no version: a line `version 0.1.0`");
  package.ok = problems.size() == before;
}

/// The packages of one program, read when an import first names one.
class Packages {
 public:
  Packages(const FileReader& read, std::vector<Diagnostic>& diagnostics, std::string start)
      : read_(read), diags_(diagnostics), start_(std::move(start)) {}

  /// The file `wanted` names (`geometry:shapes` from a file of package `from`, -1 for the
  /// program's own files), with the package it belongs to. False, reported, when there is none.
  bool find(const std::string& package_name, const std::string& inside, const std::string& wanted, int from, Span at,
            std::string& target, int& package) {
    if (!searched_) search(at);
    if (list_.empty()) {
      error(at, "`" + package_name + ":` names a package, and there is no " + kManifest + " in the directory of `" + start_ +
                    "` or above it",
            "a package is a directory with a file conforma.package: the lines `name app`, `version 0.1.0`, and `needs " +
                package_name + " 1.0` for each package it uses, which is found in packages/" + package_name);
      return false;
    }
    const int owner = from < 0 ? 0 : from;
    if (!list_[static_cast<std::size_t>(owner)].ok) return false;  // its manifest is reported
    const Package& me = list_[static_cast<std::size_t>(owner)];
    int found = -1;
    if (package_name == me.name) {
      found = owner;
    } else {
      for (const Package::Need& need : me.needs) {
        if (need.name == package_name) found = index(package_name);
      }
      if (found < 0) {
        error(at, "`" + package_name + "` is not among the packages `" + me.name + "` needs",
              "add the line `needs " + package_name + " <version>` to " + me.manifest);
        return false;
      }
    }
    if (found < 0 || !list_[static_cast<std::size_t>(found)].ok) return false;  // reported where it was read
    std::string path = inside;
    const std::string tidy = tidy_path(path);
    if (path.empty() || path[0] == '/' || tidy == ".." || tidy.rfind("../", 0) == 0) {
      error(at, "`" + wanted + "` names no file inside the package",
            "after `" + package_name + ":` comes a path inside the package's directory: `" + package_name + ":shapes` is its shapes.conforma");
      return false;
    }
    if (path.size() < 9 || path.compare(path.size() - 9, 9, ".conforma") != 0) path += ".conforma";
    target = within(list_[static_cast<std::size_t>(found)].dir, path);
    package = found;
    return true;
  }

  /// The directory of package `k`, as a message shows it.
  std::string dir(int k) const { return shown_dir(list_[static_cast<std::size_t>(k < 0 ? 0 : k)].dir); }
  std::string name(int k) const { return list_[static_cast<std::size_t>(k < 0 ? 0 : k)].name; }

 private:
  void error(Span at, std::string message, std::string hint = {}) {
    Diagnostic d;
    d.code = "E0215";
    d.message = std::move(message);
    d.span = at;
    d.hint = std::move(hint);
    diags_.push_back(std::move(d));
  }

  int index(const std::string& name) const {
    for (std::size_t k = 0; k < list_.size(); ++k) {
      if (list_[k].name == name) return static_cast<int>(k);
    }
    return -1;
  }

  /// The program's own package: the nearest directory with a manifest, from the file it
  /// starts in upwards; then every package it needs, and those they need.
  void search(Span at) {
    searched_ = true;
    std::string dir = tidy_path(directory_of(start_));
    std::error_code ec;
    const std::filesystem::path absolute =
        std::filesystem::absolute(dir.empty() ? std::filesystem::path(".") : std::filesystem::path(dir), ec).lexically_normal();
    std::size_t depth = 0;
    for (const auto& part : absolute.relative_path()) depth += part.empty() ? 0 : 1;
    for (std::size_t up = 0; up <= depth; ++up) {
      Package root;
      root.dir = dir;
      root.manifest = within(dir, kManifest);
      std::string text;
      if (read_(root.manifest, text)) {
        load(std::move(root), text, at);
        return;
      }
      const std::string above = tidy_path(dir.empty() ? std::string("..") : dir + "/..");
      if (above == dir) break;
      dir = above;
    }
  }

  void load(Package package, const std::string& text, Span at) {
    std::vector<std::string> problems;
    read_manifest(text, package, problems);
    for (const std::string& problem : problems) {
      error(at, problem, "a package's manifest has the lines `name`, `version` and `needs`, one on each line; `#` starts a note");
    }
    list_.push_back(std::move(package));
    const std::size_t me = list_.size() - 1;
    if (!list_[me].ok) return;
    const std::vector<Package::Need> needs = list_[me].needs;
    for (const Package::Need& need : needs) {
      int k = index(need.name);
      if (k < 0) {
        Package dep;
        dep.dir = within(list_[0].dir, "packages/" + need.name);
        dep.manifest = within(dep.dir, kManifest);
        std::string dep_text;
        if (!read_(dep.manifest, dep_text)) {
          error(at, "`" + list_[me].name + "` needs the package `" + need.name + "`, and there is no " + dep.manifest,
                "the packages a program needs are the directories packages/<name> beside its own conforma.package (" +
                    list_[0].manifest + ")");
          dep.name = need.name;  // reported once
          list_.push_back(std::move(dep));
          continue;
        }
        const std::size_t before = list_.size();
        load(std::move(dep), dep_text, at);
        Package& loaded = list_[before];
        if (loaded.ok && loaded.name != need.name) {
          error(at, loaded.manifest + " names the package `" + loaded.name + "`, and it stands where `" + need.name + "` is looked for",
                "packages/<name> holds the package of that name");
          loaded.ok = false;
        }
        if (loaded.name.empty() || loaded.name != need.name) loaded.name = need.name;
        k = static_cast<int>(before);
      }
      const Package& dep = list_[static_cast<std::size_t>(k)];
      if (dep.ok && !takes(need.wanted, dep.version)) {
        error(at, "`" + list_[me].name + "` needs `" + need.name + "` " + need.wanted + " (" + list_[me].manifest + ":" +
                      std::to_string(need.line) + "), and " + shown_dir(dep.dir) + " holds " + need.name + " " + dep.version,
              "`" + need.wanted + "` takes " + (need.wanted[0] == '=' ? "that version only" : "that version and the later ones before the next that may change what it offers") +
                  ": put a version that fits in " + shown_dir(dep.dir) + ", or change the line in " + list_[me].manifest);
      }
    }
  }

  const FileReader& read_;
  std::vector<Diagnostic>& diags_;
  std::string start_;
  bool searched_ = false;
  std::vector<Package> list_;  ///< [0]: the program's own package
};

}  // namespace

std::unique_ptr<ast::Program> load_program(const std::string& path, const FileReader& read, SourceSet& sources,
                                           std::vector<Diagnostic>& diagnostics, const std::string& name) {
  struct Pending {
    std::string path;  ///< where the file is read from
    Span from;         ///< the import that asked for it
    int package = -1;  ///< the package it belongs to; -1: the program's own
    std::string named; ///< the import's text, when it named a package
  };
  std::vector<Pending> pending;
  Packages packages(read, diagnostics, path);
  std::vector<std::map<std::string, std::string>> by_package;  ///< by file: an import of a package -> the file it names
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
  pending.push_back({path, Span{}, -1, std::string()});
  for (std::size_t next = 0; next < pending.size(); ++next) {
    const Pending now = pending[next];
    SourceFile file;
    file.name = next == 0 && !name.empty() ? name : now.path;
    const bool ok = read(now.path, file.text);
    const int index = static_cast<int>(sources.files.size());
    sources.files.push_back(std::move(file));
    paths.push_back(now.path);
    by_package.emplace_back();
    if (!ok) {
      failed(now.from, "the file `" + now.path + "` cannot be read",
             next == 0              ? ""
             : now.named.empty()    ? "an import's path is taken from the directory of the file that holds it"
                                    : "`" + now.named + "` is taken from the directory of the package `" + packages.name(now.package) +
                                       "`: " + packages.dir(now.package));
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
      std::string target;
      int package = now.package;
      std::string package_name;
      std::string inside;
      const bool of_package = names_package(wanted, package_name, inside);
      if (of_package) {
        if (!packages.find(package_name, inside, wanted, now.package, item.import->span, target, package)) continue;
        by_package.back()[wanted] = target;
      } else {
        target = tidy_path(wanted[0] == '/' ? wanted : directory_of(now.path) + wanted);
      }
      bool known = false;
      for (const Pending& p : pending) known = known || tidy_path(p.path) == target;
      if (!known) pending.push_back({target, item.import->span, package, of_package ? wanted : std::string()});
    }
  }
  // The library's modules and the imported files first, the starting file last: its
  // statements run after everything is declared.
  std::vector<const ast::Program*> files;
  for (const auto& file : parsed) files.push_back(file.get());
  std::vector<int> fresh;
  std::vector<std::unique_ptr<ast::Program>> library = library_for(files, {}, nullptr, diagnostics, fresh);
  std::vector<ImportUse> uses;
  for (std::size_t i = 0; i < parsed.size(); ++i) {
    const auto place = [&pending, &by_package, i](const std::string& wanted) {
      const auto named = by_package[i].find(wanted);
      std::string target;
      if (named != by_package[i].end()) {
        target = named->second;
      } else {
        std::string package_name;
        std::string inside;
        if (names_package(wanted, package_name, inside)) return -1;  // reported
        target = tidy_path(wanted[0] == '/' ? wanted : directory_of(pending[i].path) + wanted);
      }
      // Every file an import names is pending (see the loop above).
      const auto found = std::find_if(pending.begin(), pending.end(), [&target](const Pending& p) { return tidy_path(p.path) == target; });
      return found == pending.end() ? -1 : static_cast<int>(found - pending.begin());
    };
    imports_of(*parsed[i], static_cast<int>(i), place, uses);
    // A compiled program parses its files again, with no manifest to read: each import of a
    // package keeps the file it names.
    for (const auto& [wanted, target] : by_package[i]) {
      for (std::size_t k = 0; k < pending.size(); ++k) {
        if (tidy_path(pending[k].path) == target) sources.files[i].packages.emplace_back(wanted, static_cast<int>(k));
      }
    }
  }
  for (std::size_t k = 0; k < library.size(); ++k) {
    imports_of(*library[k], fresh[k], nullptr, uses);  // a module of the library imports only modules of the library
  }
  for (std::size_t i = 1; i < parsed.size(); ++i) fresh.push_back(static_cast<int>(i));
  auto program = std::make_unique<ast::Program>();
  for (auto& module : library) join(*program, std::move(*module), true, diagnostics);
  for (std::size_t i = 1; i < parsed.size(); ++i) join(*program, std::move(*parsed[i]), true, diagnostics);
  join(*program, std::move(*parsed[0]), false, diagnostics);
  name_program(*program, uses, fresh, nullptr, diagnostics);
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
  std::vector<int> fresh;
  std::vector<std::unique_ptr<ast::Program>> library = library_for(files, {}, nullptr, diagnostics, fresh);
  // The files are named by the paths they were read from (load_program), so an import
  // names the same file here as it did there.
  std::vector<ImportUse> uses;
  for (std::size_t i = 0; i < parsed.size(); ++i) {
    const auto place = [&sources, i](const std::string& wanted) {
      for (const auto& [named, file] : sources.files[i].packages) {
        if (named == wanted) return file;
      }
      std::string package_name;
      std::string inside;
      if (names_package(wanted, package_name, inside)) return -1;
      const std::string target = tidy_path(wanted[0] == '/' ? wanted : directory_of(sources.files[i].name) + wanted);
      for (std::size_t k = 0; k < sources.files.size(); ++k) {
        if (tidy_path(sources.files[k].name) == target) return static_cast<int>(k);
      }
      return -1;
    };
    imports_of(*parsed[i], static_cast<int>(i), place, uses);
  }
  for (std::size_t k = 0; k < library.size(); ++k) {
    imports_of(*library[k], fresh[k], nullptr, uses);  // a module of the library imports only modules of the library
  }
  for (std::size_t i = 1; i < parsed.size(); ++i) fresh.push_back(static_cast<int>(i));
  for (auto& module : library) join(*program, std::move(*module), true, diagnostics);
  for (std::size_t i = 1; i < parsed.size(); ++i) join(*program, std::move(*parsed[i]), true, diagnostics);
  if (!parsed.empty()) join(*program, std::move(*parsed[0]), false, diagnostics);
  name_program(*program, uses, fresh, nullptr, diagnostics);
  return program;
}

std::string format(const ast::Program& program) { return Formatter().program(program); }

std::string format(const ast::Expr& expr) { return Formatter::expr(expr); }

namespace {

std::unique_ptr<Block> copy_block(const Block& from);
MatchArm copy_arm(const MatchArm& from);

ExprPtr copy_expr(const Expr& from) {
  auto to = std::make_unique<Expr>();
  to->kind = from.kind;
  to->span = from.span;
  to->integer = from.integer;
  to->high = from.high;
  to->number = from.number;
  to->boolean = from.boolean;
  to->text = from.text;
  for (const ExprPtr& a : from.args) to->args.push_back(a ? copy_expr(*a) : nullptr);
  to->names = from.names;
  to->method = from.method;
  if (from.block) to->block = copy_block(*from.block);
  if (from.lambda) to->lambda = copy(*from.lambda);
  if (from.written) to->written = copy_expr(*from.written);
  for (const MatchArm& arm : from.arms) to->arms.push_back(copy_arm(arm));
  return to;
}

Pattern copy_pattern(const Pattern& p) {
  Pattern q;
  q.variant = p.variant;
  if (p.value) q.value = copy_expr(*p.value);
  if (p.upto) q.upto = copy_expr(*p.upto);
  q.name = p.name;
  for (const Pattern& inner : p.held) q.held.push_back(copy_pattern(inner));
  for (const Pattern& inner : p.either) q.either.push_back(copy_pattern(inner));
  q.has_held = p.has_held;
  q.span = p.span;
  return q;
}

MatchArm copy_arm(const MatchArm& from) {
  MatchArm to;
  for (const Pattern& p : from.alts) to.alts.push_back(copy_pattern(p));
  for (const Pattern& p : from.written) to.written.push_back(copy_pattern(p));
  if (from.guard) to.guard = copy_expr(*from.guard);
  if (from.body) to.body = copy_block(*from.body);
  if (from.value) to.value = copy_expr(*from.value);
  to.span = from.span;
  to.comments = from.comments;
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
  for (const MatchArm& arm : from.arms) to->arms.push_back(copy_arm(arm));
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
  to->type_bounds = from.type_bounds;
  to->instance = from.instance;
  to->arrow = from.arrow;
  to->is_private = from.is_private;
  to->kernel = from.kernel;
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
