// Conforma - lexer, diagnostics rendering and effect names.
#include <cctype>
#include <cerrno>
#include <cstdlib>

#include "conforma/ast.hpp"
#include "conforma/common.hpp"

namespace conforma {

bool has_errors(const std::vector<Diagnostic>& diagnostics) noexcept {
  for (const Diagnostic& d : diagnostics) {
    if (d.severity == Diagnostic::Severity::Error) return true;
  }
  return false;
}

namespace {

const char* severity_name(Diagnostic::Severity severity) noexcept {
  switch (severity) {
    case Diagnostic::Severity::Error: return "error";
    case Diagnostic::Severity::Warning: return "warning";
    case Diagnostic::Severity::Note: break;  // below: the other two return above
  }
  return "note";
}

std::string_view line_of(std::string_view source, int line) {
  std::size_t start = 0;
  for (int current = 1; current < line; ++current) {
    const std::size_t nl = source.find('\n', start);
    if (nl == std::string_view::npos) return {};
    start = nl + 1;
  }
  const std::size_t end = source.find('\n', start);
  return source.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
}

}  // namespace

std::string render(const Diagnostic& diagnostic, std::string_view source, std::string_view filename) {
  std::string out(filename);
  out += ":" + std::to_string(diagnostic.span.line) + ":" + std::to_string(diagnostic.span.col) + ": ";
  out += severity_name(diagnostic.severity);
  out += "[" + diagnostic.code + "]: " + diagnostic.message + "\n";
  if (diagnostic.span.line > 0) {
    const std::string_view text = line_of(source, diagnostic.span.line);
    const std::string number = std::to_string(diagnostic.span.line);
    const std::string pad(number.size(), ' ');
    out += " " + number + " | " + std::string(text) + "\n";
    out += " " + pad + " | ";
    for (int i = 1; i < diagnostic.span.col; ++i) {
      // Keep tabs so the caret lines up with the source line above it.
      out += static_cast<std::size_t>(i - 1) < text.size() && text[static_cast<std::size_t>(i - 1)] == '\t' ? '\t' : ' ';
    }
    out += std::string(static_cast<std::size_t>(diagnostic.span.len > 0 ? diagnostic.span.len : 1), '^');
    out += "\n";
    if (!diagnostic.hint.empty()) out += " " + pad + " = hint: " + diagnostic.hint + "\n";
  } else if (!diagnostic.hint.empty()) {
    out += "   = hint: " + diagnostic.hint + "\n";
  }
  return out;
}

namespace {

/// The library module a span lies in, if it lies in one.
const LibraryModule* library_file(const Span& span) {
  if (span.file < kLibraryFile) return nullptr;
  const auto k = static_cast<std::size_t>(span.file - kLibraryFile);
  return k < library_modules().size() ? &library_modules()[k] : nullptr;
}

}  // namespace

std::string render(const Diagnostic& diagnostic, const SourceSet& sources) {
  if (const LibraryModule* module = library_file(diagnostic.span)) return render(diagnostic, module->text, module->name);
  const std::size_t file = static_cast<std::size_t>(diagnostic.span.file < 0 ? 0 : diagnostic.span.file);
  if (file >= sources.files.size()) return render(diagnostic, {}, "<program>");
  return render(diagnostic, sources.files[file].text, sources.files[file].name);
}

std::string to_json(const Diagnostic& diagnostic, const SourceSet& sources) {
  if (const LibraryModule* module = library_file(diagnostic.span)) return to_json(diagnostic, module->name);
  const std::size_t file = static_cast<std::size_t>(diagnostic.span.file < 0 ? 0 : diagnostic.span.file);
  return to_json(diagnostic, file < sources.files.size() ? std::string_view(sources.files[file].name) : std::string_view("<program>"));
}

std::string to_json(const Diagnostic& diagnostic, std::string_view filename) {
  std::string out = "{\"severity\":\"";
  out += severity_name(diagnostic.severity);
  out += "\",\"code\":\"" + json_escape(diagnostic.code) + "\",\"message\":\"" + json_escape(diagnostic.message) +
         "\",\"file\":\"" + json_escape(filename) + "\",\"line\":" + std::to_string(diagnostic.span.line) +
         ",\"col\":" + std::to_string(diagnostic.span.col) + ",\"len\":" + std::to_string(diagnostic.span.len) +
         ",\"hint\":\"" + json_escape(diagnostic.hint) + "\"}";
  return out;
}

std::string effect_names(unsigned effects) {
  if (effects == kPure) return "pure";
  std::string out;
  const auto add = [&out](const char* name) {
    if (!out.empty()) out += ", ";
    out += name;
  };
  if ((effects & kActorIo) != 0) add("actor_io");
  if ((effects & kApproxRoute) != 0) add("approx_route");
  if ((effects & kQuantumStochastic) != 0) add("quantum_stochastic");
  if ((effects & kIo) != 0) add("io");
  return out;
}

bool parse_effect(std::string_view name, unsigned& effect) noexcept {
  if (name == "pure") {
    effect = kPure;
  } else if (name == "actor_io") {
    effect = kActorIo;
  } else if (name == "approx_route") {
    effect = kApproxRoute;
  } else if (name == "quantum_stochastic") {
    effect = kQuantumStochastic;
  } else if (name == "io") {
    effect = kIo;
  } else {
    return false;
  }
  return true;
}

std::vector<Token> lex(std::string_view source, std::vector<Diagnostic>& diagnostics, int file) {
  std::vector<Token> tokens;
  std::vector<std::string> comments;
  std::size_t i = 0;
  int line = 1;
  int col = 1;
  const auto error = [&diagnostics, file](int at_line, int at_col, int len, std::string code, std::string message,
                                          std::string hint = {}) {
    Diagnostic d;
    d.code = std::move(code);
    d.message = std::move(message);
    d.span = Span{at_line, at_col, len, file};
    d.hint = std::move(hint);
    diagnostics.push_back(std::move(d));
  };
  const auto push = [&](Token token) {
    token.comments = std::move(comments);
    comments.clear();
    tokens.push_back(std::move(token));
  };
  // Longest first: `<<=` before `<<` before `<`.
  static const char* const kMany[] = {"<<=", ">>=", "->", "=>", "==", "!=", "<=", ">=", "&&", "||", "..", "<<", ">>",
                                      "+=",  "-=",  "*=", "/=", "%=", "&=", "|=", "^="};

  while (i < source.size()) {
    const char c = source[i];
    if (c == '\n') {
      ++i;
      ++line;
      col = 1;
      continue;
    }
    if (c == ' ' || c == '\t' || c == '\r') {
      ++i;
      ++col;
      continue;
    }
    if (c == '/' && i + 1 < source.size() && source[i + 1] == '/') {
      const std::size_t end = source.find('\n', i);
      std::string text(source.substr(i, end == std::string_view::npos ? std::string_view::npos : end - i));
      while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) text.pop_back();
      comments.push_back(std::move(text));
      col += static_cast<int>((end == std::string_view::npos ? source.size() : end) - i);
      i = end == std::string_view::npos ? source.size() : end;
      continue;
    }
    Token token;
    token.span = Span{line, col, 1, file};
    if (std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_') {
      std::size_t end = i;
      while (end < source.size() && (std::isalnum(static_cast<unsigned char>(source[end])) != 0 || source[end] == '_')) {
        ++end;
      }
      token.kind = Token::Kind::Ident;
      token.text = std::string(source.substr(i, end - i));
    } else if (c == '0' && i + 2 < source.size() && (source[i + 1] == 'x' || source[i + 1] == 'X') &&
               std::isxdigit(static_cast<unsigned char>(source[i + 2])) != 0) {
      // A hexadecimal integer: 0xFF, 0xcbf29ce484222325. Up to 128 bits; more than 64 only an
      // I128 or a U128 takes (the checker says so).
      std::size_t end = i + 2;
      uint128 value = 0;
      bool overflow = false;
      while (end < source.size() && std::isxdigit(static_cast<unsigned char>(source[end])) != 0) {
        const char d = source[end];
        const unsigned digit = d <= '9' ? static_cast<unsigned>(d - '0') : static_cast<unsigned>((d | 0x20) - 'a') + 10u;
        if ((value >> 124) != 0) overflow = true;
        value = (value << 4) | digit;
        ++end;
      }
      token.kind = Token::Kind::Int;
      token.text = std::string(source.substr(i, end - i));
      token.integer = static_cast<std::int64_t>(static_cast<std::uint64_t>(value));
      token.high = static_cast<std::uint64_t>(value >> 64);
      token.number = static_cast<double>(value);
      if (overflow) {
        error(line, col, static_cast<int>(end - i), "E0102", "the integer " + token.text + " is too large",
              "integers have at most 128 bits (an I128 or a U128)");
      }
      token.span.len = static_cast<int>(end - i);
      col += static_cast<int>(end - i);
      i = end;
      push(std::move(token));
      continue;
    } else if (std::isdigit(static_cast<unsigned char>(c)) != 0) {
      std::size_t end = i;
      bool is_float = false;
      while (end < source.size() && std::isdigit(static_cast<unsigned char>(source[end])) != 0) ++end;
      if (end + 1 < source.size() && source[end] == '.' && std::isdigit(static_cast<unsigned char>(source[end + 1])) != 0) {
        is_float = true;
        ++end;
        while (end < source.size() && std::isdigit(static_cast<unsigned char>(source[end])) != 0) ++end;
      }
      if (end < source.size() && (source[end] == 'e' || source[end] == 'E')) {
        std::size_t exp = end + 1;
        if (exp < source.size() && (source[exp] == '+' || source[exp] == '-')) ++exp;
        if (exp < source.size() && std::isdigit(static_cast<unsigned char>(source[exp])) != 0) {
          is_float = true;
          end = exp;
          while (end < source.size() && std::isdigit(static_cast<unsigned char>(source[end])) != 0) ++end;
        }
      }
      const std::string digits(source.substr(i, end - i));
      const double value = std::strtod(digits.c_str(), nullptr);
      std::size_t unit_end = end;
      while (unit_end < source.size() && std::isalpha(static_cast<unsigned char>(source[unit_end])) != 0) ++unit_end;
      const std::string_view unit = source.substr(end, unit_end - end);
      token.text = std::string(source.substr(i, unit_end - i));
      token.number = value;
      if (unit.empty()) {
        token.kind = is_float ? Token::Kind::Float : Token::Kind::Int;
        if (!is_float) {
          // Up to 2^128 - 1 here: above 9223372036854775807 only a U64, an I128 or a U128
          // takes it, and above 18446744073709551615 only the last two (the checker says so).
          uint128 parsed = 0;
          bool overflow = false;
          for (const char d : digits) {
            const auto digit = static_cast<unsigned>(d - '0');
            if (parsed > (~uint128{0} - digit) / 10) overflow = true;
            parsed = parsed * 10 + digit;
          }
          token.integer = static_cast<std::int64_t>(static_cast<std::uint64_t>(parsed));
          token.high = static_cast<std::uint64_t>(parsed >> 64);
          if (overflow) {
            error(line, col, static_cast<int>(digits.size()), "E0102", "the integer " + digits + " is too large",
                  "integers have at most 128 bits (an I128 or a U128); write a Float (1e40) for larger magnitudes");
          }
        }
      } else if (unit == "ns" || unit == "us" || unit == "ms" || unit == "s" || unit == "dt") {
        token.kind = Token::Kind::Duration;
        // `dt` stays a count of backend steps; the engine multiplies by the step.
        const double scale = unit == "ns" ? 1e-9 : unit == "us" ? 1e-6 : unit == "ms" ? 1e-3 : 1.0;
        token.number = value * scale;
      } else if (unit == "rad" || unit == "deg") {
        token.kind = Token::Kind::Angle;
        token.number = unit == "deg" ? value * 0.017453292519943295769 : value;
      } else {
        token.kind = is_float ? Token::Kind::Float : Token::Kind::Int;
        token.integer = static_cast<std::int64_t>(value);
        error(line, col, static_cast<int>(unit_end - i), "E0103",
              "unknown unit `" + std::string(unit) + "` after the number " + digits,
              "durations end in ns, us, ms, s or dt; angles in rad or deg");
      }
      end = unit_end;
      token.span.len = static_cast<int>(end - i);
      col += static_cast<int>(end - i);
      i = end;
      push(std::move(token));
      continue;
    } else if (c == '"') {
      std::size_t end = i + 1;
      std::string text;
      bool closed = false;
      while (end < source.size() && source[end] != '\n') {
        if (source[end] == '"') {
          closed = true;
          ++end;
          break;
        }
        if (source[end] == '\\' && end + 1 < source.size()) {
          const char esc = source[end + 1];
          const auto hex = [&source](std::size_t at) {
            if (at >= source.size()) return -1;
            const char h = source[at];
            return h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
          };
          std::size_t used = 2;
          bool known = true;
          switch (esc) {
            case 'n': text += '\n'; break;
            case 't': text += '\t'; break;
            case 'r': text += '\r'; break;
            case '0': text += '\0'; break;
            case '\\':
            case '"': text += esc; break;
            case 'x': {  // \xHH: one byte, as it is
              const int hi = hex(end + 2);
              const int lo = hex(end + 3);
              known = hi >= 0 && lo >= 0;
              if (known) {
                text += static_cast<char>(hi * 16 + lo);
                used = 4;
              }
              break;
            }
            case 'u': {  // \u{H...}: a character by its number, written as UTF-8
              std::size_t at = end + 2;
              unsigned long code = 0;
              int digits = 0;
              known = false;
              if (at < source.size() && source[at] == '{') {
                ++at;
                while (digits < 7 && hex(at) >= 0) {
                  code = code * 16 + static_cast<unsigned long>(hex(at));
                  ++at;
                  ++digits;
                }
                known = digits >= 1 && digits <= 6 && at < source.size() && source[at] == '}' && code <= 0x10FFFF &&
                        !(code >= 0xD800 && code <= 0xDFFF);
              }
              if (known) {
                if (code < 0x80) {
                  text += static_cast<char>(code);
                } else if (code < 0x800) {
                  text += static_cast<char>(0xC0 | (code >> 6));
                  text += static_cast<char>(0x80 | (code & 0x3F));
                } else if (code < 0x10000) {
                  text += static_cast<char>(0xE0 | (code >> 12));
                  text += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                  text += static_cast<char>(0x80 | (code & 0x3F));
                } else {
                  text += static_cast<char>(0xF0 | (code >> 18));
                  text += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
                  text += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                  text += static_cast<char>(0x80 | (code & 0x3F));
                }
                used = at + 1 - end;
              }
              break;
            }
            default: known = false;
          }
          if (!known) {
            error(line, col + static_cast<int>(end - i), 2, "E0105", std::string("`\\") + esc + "` is not an escape a string knows",
                  "a string knows \\n \\t \\r \\0 \\\\ \\\", \\xHH for one byte and \\u{1F600} for a character by its number");
            text += esc;
          }
          end += used;
          continue;
        }
        text += source[end];
        ++end;
      }
      if (!closed) {
        error(line, col, static_cast<int>(end - i), "E0104", "this string is not closed", "add a closing \"");
      }
      token.kind = Token::Kind::String;
      token.text = std::move(text);
      token.span.len = static_cast<int>(end - i);
      col += static_cast<int>(end - i);
      i = end;
      push(std::move(token));
      continue;
    } else {
      token.kind = Token::Kind::Punct;
      bool matched = false;
      for (const char* p : kMany) {
        const std::string_view text(p);
        if (source.substr(i, text.size()) == text) {
          token.text = p;
          matched = true;
          break;
        }
      }
      if (!matched) {
        if (std::string_view("(){}[],;:.!?@~=<>+-*/%&|^").find(c) == std::string_view::npos) {
          error(line, col, 1, "E0101", std::string("unexpected character `") + c + "`");
          ++i;
          ++col;
          continue;
        }
        token.text = std::string(1, c);
      }
    }
    token.span.len = static_cast<int>(token.text.size());
    col += token.span.len;
    i += token.text.size();
    push(std::move(token));
  }
  Token end;
  end.kind = Token::Kind::End;
  end.span = Span{line, col, 1, file};
  push(std::move(end));
  return tokens;
}

}  // namespace conforma
