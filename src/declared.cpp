// Conforma - the declarations of a checked program that a compiled one applies when it starts, as bytes.
//
// `conforma build` checks a program once and writes its functions and actors as C++. What the runtime itself sets up -
// the settings, the spaces, the gates, the calibrations and the options of actors - it writes as these bytes, which
// the program reads back when it starts: no source is parsed again, so no compiled program carries the parser.
//
// A count, a kind or a place is a number of 7 bits a byte, low bits first, with the top bit on all but the last; an
// integer has its sign in the lowest bit; a number is its 8 bytes; a text is its length and its bytes.
#include <cstdint>
#include <cstring>
#include <stdexcept>

#include "conforma/ast.hpp"

namespace conforma {

namespace {

using ast::Expr;
using ast::ExprPtr;
using ast::Item;

class Writer {
 public:
  explicit Writer(std::vector<Span>* places) : places_(places) {}

  std::string bytes;

  void count(std::uint64_t n) {
    for (; n >= 0x80; n >>= 7) bytes.push_back(static_cast<char>(0x80 | (n & 0x7F)));
    bytes.push_back(static_cast<char>(n));
  }
  void text(const std::string& s) {
    count(s.size());
    bytes += s;
  }
  void span(const Span& s) {
    for (const int part : {s.line, s.col, s.len, s.file}) count(static_cast<std::uint64_t>(part));
    if (places_ != nullptr) places_->push_back(s);
  }
  void expr(const ExprPtr& e) {
    count(e ? static_cast<std::uint64_t>(e->kind) + 1 : 0);
    if (!e) return;
    span(e->span);
    count(static_cast<std::uint64_t>(e->integer) << 1 ^ (e->integer < 0 ? ~std::uint64_t{0} : 0));
    std::uint64_t number = 0;
    std::memcpy(&number, &e->number, sizeof number);
    for (int shift = 0; shift < 64; shift += 8) bytes.push_back(static_cast<char>(number >> shift));
    count(e->boolean ? 1 : 0);
    text(e->text);
    exprs(e->args);
  }
  void exprs(const std::vector<ExprPtr>& list) {
    count(list.size());
    for (const ExprPtr& e : list) expr(e);
  }
  void settings(const std::vector<ast::KeyValue>& props) {
    count(props.size());
    for (const ast::KeyValue& kv : props) {
      text(kv.key);
      span(kv.span);
      expr(kv.value);
    }
  }
  void params(const std::vector<ast::Param>& list) {
    count(list.size());
    for (const ast::Param& p : list) {
      text(p.name);
      text(p.type.name);
    }
  }
  /// The body of a gate or of a calibration: only gates stand in one.
  void body(const ast::Block& block) {
    count(block.stmts.size());
    for (const auto& s : block.stmts) {
      text(s->name);
      span(s->span);
      exprs(s->args);
      count(s->mods.size());
      for (const ast::Modifier& m : s->mods) {
        count(static_cast<std::uint64_t>(m.kind));
        expr(m.arg);
      }
      exprs(s->operands);
    }
  }

 private:
  std::vector<Span>* places_;
};

class Reader {
 public:
  explicit Reader(std::string_view bytes) : left_(bytes) {}

  bool done() const noexcept { return left_.empty(); }

  std::uint64_t count() {
    std::uint64_t n = 0;
    for (int shift = 0; shift < 64; shift += 7) {
      const auto byte = static_cast<unsigned char>(take(1)[0]);
      n |= std::uint64_t{byte & 0x7Fu} << shift;
      if (byte < 0x80) break;
    }
    return n;
  }
  std::string text() { return std::string(take(count())); }
  Span span() {
    Span s;
    for (int* part : {&s.line, &s.col, &s.len, &s.file}) *part = static_cast<int>(count());
    return s;
  }
  ExprPtr expr() {
    const std::uint64_t kind = count();
    if (kind == 0) return nullptr;
    auto e = std::make_unique<Expr>();
    e->kind = static_cast<Expr::Kind>(kind - 1);
    e->span = span();
    const std::uint64_t integer = count();
    e->integer = static_cast<std::int64_t>(integer >> 1 ^ (~(integer & 1) + 1));
    std::uint64_t number = 0;
    const std::string_view eight = take(8);
    for (int i = 0; i < 8; ++i) number |= std::uint64_t{static_cast<unsigned char>(eight[static_cast<std::size_t>(i)])} << (8 * i);
    std::memcpy(&e->number, &number, sizeof number);
    e->boolean = count() != 0;
    e->text = text();
    e->args = exprs();
    return e;
  }
  std::vector<ExprPtr> exprs() {
    std::vector<ExprPtr> out;
    for (std::uint64_t n = count(); n > 0; --n) out.push_back(expr());
    return out;
  }
  std::vector<ast::KeyValue> settings() {
    std::vector<ast::KeyValue> out;
    for (std::uint64_t n = count(); n > 0; --n) {
      ast::KeyValue& kv = out.emplace_back();
      kv.key = text();
      kv.span = span();
      kv.value = expr();
    }
    return out;
  }
  std::vector<ast::Param> params() {
    std::vector<ast::Param> out;
    for (std::uint64_t n = count(); n > 0; --n) {
      ast::Param& p = out.emplace_back();
      p.name = text();
      p.type.name = text();
    }
    return out;
  }
  ast::Block body() {
    ast::Block block;
    for (std::uint64_t n = count(); n > 0; --n) {
      auto s = std::make_unique<ast::Stmt>();
      s->kind = ast::Stmt::Kind::Gate;
      s->name = text();
      s->span = span();
      s->args = exprs();
      for (std::uint64_t m = count(); m > 0; --m) {
        ast::Modifier& mod = s->mods.emplace_back();
        mod.kind = static_cast<ast::Modifier::Kind>(count());
        mod.arg = expr();
      }
      s->operands = exprs();
      block.stmts.push_back(std::move(s));
    }
    return block;
  }

 private:
  std::string_view take(std::uint64_t n) {
    if (n > left_.size()) throw std::runtime_error("the declarations of the program are cut short");
    const std::string_view taken = left_.substr(0, static_cast<std::size_t>(n));
    left_.remove_prefix(static_cast<std::size_t>(n));
    return taken;
  }

  std::string_view left_;
};

}  // namespace

std::string pack_declarations(const ast::Program& program, std::vector<Span>* places) {
  Writer out(places);
  for (const Item& item : program.items) {
    const auto head = [&](const std::string& name, const Span& span) {
      out.count(static_cast<std::uint64_t>(item.kind));
      out.text(name);
      out.span(span);
    };
    if (item.kind == Item::Kind::Config) {
      head(item.config->section, item.config->span);
      out.settings(item.config->props);
    } else if (item.kind == Item::Kind::Space) {
      head(item.space->name, item.space->span);
      out.settings(item.space->props);
    } else if (item.kind == Item::Kind::Actor) {
      head(item.actor->name, item.actor->span);
      out.settings(item.actor->options);
    } else if (item.kind == Item::Kind::Gate) {
      head(item.gate->name, item.gate->span);
      out.params(item.gate->params);
      out.body(item.gate->body);
    } else if (item.kind == Item::Kind::Defcal) {
      head(item.defcal->name, item.defcal->span);
      out.settings(item.defcal->props);
      out.params(item.defcal->params);
      out.count(item.defcal->body ? 1 : 0);
      if (item.defcal->body) out.body(*item.defcal->body);
    }
  }
  return std::move(out.bytes);
}

std::unique_ptr<ast::Program> unpack_declarations(std::string_view bytes) {
  auto program = std::make_unique<ast::Program>();
  for (Reader in(bytes); !in.done();) {
    Item& item = program->items.emplace_back();
    item.kind = static_cast<Item::Kind>(in.count());
    std::string name = in.text();
    const Span span = in.span();
    if (item.kind == Item::Kind::Config) {
      item.config = std::make_unique<ast::ConfigDecl>(ast::ConfigDecl{std::move(name), in.settings(), span});
    } else if (item.kind == Item::Kind::Space) {
      item.space = std::make_unique<ast::SpaceDecl>(ast::SpaceDecl{std::move(name), in.settings(), span});
    } else if (item.kind == Item::Kind::Actor) {
      item.actor = std::make_unique<ast::ActorDecl>();
      item.actor->name = std::move(name);
      item.actor->span = span;
      item.actor->options = in.settings();
    } else if (item.kind == Item::Kind::Gate) {
      item.gate = std::make_unique<ast::GateDecl>();
      item.gate->name = std::move(name);
      item.gate->span = span;
      item.gate->params = in.params();
      item.gate->body = in.body();
    } else if (item.kind == Item::Kind::Defcal) {
      item.defcal = std::make_unique<ast::DefcalDecl>();
      item.defcal->name = std::move(name);
      item.defcal->span = span;
      item.defcal->props = in.settings();
      item.defcal->params = in.params();
      if (in.count() != 0) item.defcal->body = std::make_unique<ast::Block>(in.body());
    } else {
      throw std::runtime_error("the declarations of the program hold a kind that is none");
    }
  }
  return program;
}

}  // namespace conforma
