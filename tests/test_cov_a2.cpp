// Tests of the small shared parts of the front end: how a diagnostic is shown, the names of
// effects, the patterns of a `match`, and the number and text helpers.
#include <limits>
#include <string>
#include <utility>

#include "conforma/ast.hpp"
#include "conforma/common.hpp"
#include "test_framework.hpp"

using namespace conforma;
using ast::Pattern;

namespace {

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

Diagnostic made(Diagnostic::Severity severity, int line, std::string hint) {
  Diagnostic d;
  d.severity = severity;
  d.code = "E0000";
  d.message = "a message";
  d.span.line = line;
  d.span.col = 1;
  d.hint = std::move(hint);
  return d;
}

}  // namespace

TEST(cov_a_diagnostics, a_note_is_shown_as_a_note) {
  const std::string text = render(made(Diagnostic::Severity::Note, 1, ""), "let x = 1;", "a.conforma");
  CHECK_MSG(has(text, "a.conforma:1:1: note[E0000]: a message"), text);
  CHECK(has(render(made(Diagnostic::Severity::Warning, 1, ""), "let x = 1;", "a.conforma"), "warning[E0000]"));
}

TEST(cov_a_diagnostics, a_hint_without_a_line_stands_alone) {
  const std::string text = render(made(Diagnostic::Severity::Error, 0, "do this"), "let x = 1;", "a.conforma");
  CHECK_MSG(has(text, "\n   = hint: do this\n"), text);
  CHECK(!has(text, "|"));
}

TEST(cov_a_diagnostics, json_escapes_every_control_character) {
  Diagnostic d = made(Diagnostic::Severity::Error, 1, "");
  d.message = std::string("a\rb\tc") + '\x01' + "d\"e\\f\ng";
  const std::string text = to_json(d, "a.conforma");
  CHECK_MSG(has(text, "a\\rb\\tc\\u0001d\\\"e\\\\f\\ng"), text);
  CHECK_EQ(json_escape(std::string(1, '\x1f')), std::string("\\u001f"));
}

TEST(cov_a_effects, every_effect_has_its_name) {
  CHECK_EQ(effect_names(kAllEffects), std::string("actor_io, approx_route, quantum_stochastic, io"));
  CHECK_EQ(effect_names(kIo), std::string("io"));
  unsigned effect = kPure;
  CHECK(parse_effect("io", effect));
  CHECK_EQ(effect, static_cast<unsigned>(kIo));
  CHECK(parse_effect("pure", effect));
  CHECK_EQ(effect, static_cast<unsigned>(kPure));
}

TEST(cov_a_numbers, a_double_becomes_an_i128_when_it_fits) {
  int128 out = 0;
  CHECK(i128_of_double(-12.75, out));
  CHECK(out == -12);
  CHECK(i128_of_double(-170141183460469231731687303715884105728.0, out));  // -2^127 fits
  CHECK(!i128_of_double(170141183460469231731687303715884105728.0, out));  // 2^127 does not
  CHECK(!i128_of_double(-340282366920938463463374607431768211456.0, out));
  CHECK(!i128_of_double(std::numeric_limits<double>::infinity(), out));
  CHECK(!i128_of_double(std::numeric_limits<double>::quiet_NaN(), out));
}

TEST(cov_a_patterns, a_pattern_binds_a_name_inside_it) {
  Pattern plain;
  plain.variant = "_";
  CHECK(!plain.binds());

  Pattern named;
  named.name = "x";
  Pattern holder;
  holder.variant = "Some";
  holder.held.push_back(std::move(named));
  CHECK(holder.binds());

  Pattern none;
  none.variant = "None";
  Pattern inner;
  inner.name = "y";
  Pattern wrapped;
  wrapped.variant = "Some";
  wrapped.held.push_back(std::move(inner));
  Pattern choice;
  choice.either.push_back(std::move(none));
  choice.either.push_back(std::move(wrapped));
  CHECK(choice.binds());

  Pattern empty_holder;
  empty_holder.variant = "Some";
  Pattern blank;
  blank.variant = "_";
  empty_holder.held.push_back(std::move(blank));
  CHECK(!empty_holder.binds());
}
