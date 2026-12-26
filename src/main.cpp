// conforma - command-line driver.
//
//   conforma run <file> [--seed N] [--threads N|all] [--store DIR] [--verbose] [--] [the program's arguments]
//   conforma check <file> [--json]
//   conforma fmt <file> [--write | --check]
//   conforma explain <file> [--ir] [--json] [--seed N] [--threads N|all] [--store DIR]
//   conforma export-qasm <file> [-o out.qasm] [--seed N] [--store DIR]
//   conforma build <file> [-o program] [--target wasm] [--runtime DIR] [--cxx COMPILER] [--keep-cpp] [--link ARG]... [--lib]
//   conforma emit-cpp <file> [-o out.cpp] [--lib]
//   conforma repl [--seed N]
//   conforma bench [--n N] [--dim D] [--queries Q] [--k K] [--seed N]
//
// `-` as the file reads the program from standard input. Exit status: 0 on
// success, 1 when the program has errors, 2 for a wrong command line.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

#include "conforma/bench.hpp"
#include "conforma/common.hpp"
#include "conforma/engine.hpp"

#include "codegen.hpp"
#include "wasm.hpp"

namespace {

using conforma::Diagnostic;

const char* const kUsage =
    "usage: conforma <command> [arguments]\n"
    "\n"
    "  run <file> [--seed N] [--threads N|all] [--store DIR] [--verbose] [--] [arguments]\n"
    "                                            run a program (threads 0, the default, replays by seed); what\n"
    "                                            follows the file, or `--`, are the program's own arguments;\n"
    "                                            DIR keeps the state of its actors (as `system { store }`); a\n"
    "                                            program that calls C++ (`extern`) is built first and run compiled;\n"
    "                                            --verbose: then, on stderr, the level its math backend ran at\n"
    "  check <file> [--json]                     syntax, types, spaces, effects and qubit use; nothing runs\n"
    "  fmt <file> [--write | --check]            print the canonical form, rewrite the file, or compare\n"
    "  explain <file> [--ir] [--json]            run and print the trace: routes hop by hop, conformal\n"
    "                                            factors, quantum instructions, actor lifecycle, messages\n"
    "  export-qasm <file> [-o out.qasm]          run and write the executed quantum instructions as OpenQASM 3\n"
    "  build <file> [-o program]                 compile ahead of time to a native executable (through C++:\n"
    "        [--runtime DIR] [--cxx COMPILER]      DIR holds include/ and libconforma.a, default beside this\n"
    "        [--keep-cpp]                          binary or $CONFORMA_HOME; COMPILER defaults to $CXX or c++)\n"
    "        [--target wasm]                       to WebAssembly instead: program.wasm and program.js, run by\n"
    "                                              `node program.js` (through Emscripten: COMPILER defaults to\n"
    "                                              $EMXX or em++; DIR holds lib/wasm/libconforma.a)\n"
    "        [--link ARG]...                       hand ARG to the linker: a library (-lz, -L dir) or an object file\n"
    "        [--lib]                               the functions it exports (`export def`), for C and JavaScript: native,\n"
    "                                              program.a and program.h; WebAssembly, program.wasm and program.js\n"
    "  emit-cpp <file> [-o out.cpp] [--lib]      the C++ translation unit `build` compiles\n"
    "  repl [--seed N]                           read and run one statement or declaration at a time\n"
    "  lib [module]                              the modules of the library (`import \"std:list\";`), or the\n"
    "                                            source of one\n"
    "  bench [--n N] [--dim D] [--queries Q] [--k K] [--seed N]\n"
    "                                            EC-HNSW recall@k, hops and latency against the exact scan\n"
    "  version\n"
    "\n"
    "  <file> may be - for standard input. A program may `import` other files: paths are taken from\n"
    "  the directory of the file that holds the import; `std:name` is a module of the library. The exit\n"
    "  status of `run` and of a built program is what its `main` returns, or 1 after an error.\n";

struct Args {
  std::string command;
  std::string file;
  std::string output;
  std::string runtime;
  std::string cxx;
  std::string target;  ///< build: empty or `native`, or `wasm`
  std::string self;  ///< argv[0]
  std::vector<std::string> program_args;  ///< run: what the program itself is given
  bool keep_cpp = false;
  bool lib = false;  ///< build --lib: the exported functions, for C and JavaScript to call
  std::vector<std::string> links;  ///< build, run: what the linker is also handed (`--link`)
  std::optional<std::uint64_t> seed;
  std::optional<unsigned> threads;
  std::string store;  ///< run, explain, export-qasm: the directory of the actors' state
  bool json = false;
  bool write = false;
  bool check = false;
  bool ir = false;
  bool verbose = false;  ///< run: say on stderr what level the math backend ran at
  std::size_t n = 20000;
  std::size_t dim = 32;
  std::size_t queries = 500;
  std::size_t k = 10;
  std::string error;
};

bool parse_count(const std::string& text, std::uint64_t& out) {
  if (text.empty() || text.size() > 19) return false;
  std::uint64_t value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') return false;
    value = value * 10 + static_cast<std::uint64_t>(c - '0');
  }
  out = value;
  return true;
}

Args parse_args(int argc, char** argv) {
  Args args;
  if (argc > 0) args.self = argv[0];
  if (argc < 2) return args;
  args.command = argv[1];
  const bool runs = args.command == "run" || args.command == "explain" || args.command == "export-qasm";
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (runs && arg == "--") {  // everything after it is the program's
      for (++i; i < argc; ++i) args.program_args.emplace_back(argv[i]);
      break;
    }
    const auto number = [&](std::uint64_t& out) {
      if (i + 1 >= argc || !parse_count(argv[i + 1], out)) {
        args.error = arg + " needs a number";
        return false;
      }
      ++i;
      return true;
    };
    std::uint64_t value = 0;
    if (arg == "--json") {
      args.json = true;
    } else if (arg == "--write") {
      args.write = true;
    } else if (arg == "--check") {
      args.check = true;
    } else if (arg == "--ir") {
      args.ir = true;
    } else if (arg == "--verbose") {
      args.verbose = true;
    } else if (arg == "--seed") {
      if (number(value)) args.seed = value;
    } else if (arg == "--threads") {
      if (i + 1 < argc && std::string_view(argv[i + 1]) == "all") {
        args.threads = conforma::processors();
        ++i;
      } else if (number(value)) {
        args.threads = static_cast<unsigned>(value > 256 ? 256 : value);
      }
    } else if (arg == "--n") {
      if (number(value)) args.n = static_cast<std::size_t>(value);
    } else if (arg == "--dim") {
      if (number(value)) args.dim = static_cast<std::size_t>(value);
    } else if (arg == "--queries") {
      if (number(value)) args.queries = static_cast<std::size_t>(value);
    } else if (arg == "--k") {
      if (number(value)) args.k = static_cast<std::size_t>(value);
    } else if (arg == "-o") {
      if (i + 1 >= argc) {
        args.error = "-o needs a file name";
      } else {
        args.output = argv[++i];
      }
    } else if (arg == "--keep-cpp") {
      args.keep_cpp = true;
    } else if (arg == "--lib") {
      args.lib = true;
    } else if (arg == "--link") {
      if (i + 1 >= argc) {
        args.error = "--link needs what to hand the linker";
      } else {
        args.links.emplace_back(argv[++i]);
      }
    } else if (arg == "--store") {
      if (i + 1 >= argc) {
        args.error = "--store needs a directory";
      } else {
        args.store = argv[++i];
      }
    } else if (arg == "--runtime" || arg == "--cxx" || arg == "--target") {
      if (i + 1 >= argc) {
        args.error = arg + " needs a value";
      } else {
        (arg == "--runtime" ? args.runtime : arg == "--cxx" ? args.cxx : args.target) = argv[++i];
        if (arg == "--target" && args.target != "native" && args.target != "wasm") {
          args.error = "--target is native or wasm, not " + args.target;
        }
      }
    } else if (arg.size() > 1 && arg[0] == '-') {
      args.error = "unknown option " + arg;
    } else if (args.file.empty()) {
      args.file = arg;
    } else if (runs) {
      args.program_args.push_back(arg);
    } else {
      args.error = "more than one file was given";
    }
    if (!args.error.empty()) break;
  }
  return args;
}

/// True when the file opens for reading and is not a directory, which opens too and reads as
/// an empty program.
bool readable(const std::string& file) {
  std::error_code ec;
  if (std::filesystem::is_directory(file, ec)) return false;
  const std::ifstream in(file, std::ios::binary);
  return static_cast<bool>(in);
}

bool read_source(const std::string& file, std::string& source) {
  if (file == "-") {
    source.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
    return true;
  }
  if (!readable(file)) return false;
  std::ifstream in(file, std::ios::binary);
  source.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return true;
}

/// Reads the program: the file given and every file it imports. False (after saying so)
/// when the file itself cannot be read; other problems are in `diagnostics`.
std::unique_ptr<conforma::ast::Program> load(const Args& args, conforma::SourceSet& sources,
                                             std::vector<Diagnostic>& diagnostics) {
  if (args.file != "-" && !readable(args.file)) {
    std::fprintf(stderr, "conforma: cannot read %s\n", args.file.c_str());
    return nullptr;
  }
  return conforma::load_program(args.file, read_source, sources, diagnostics);
}

void report(const std::vector<Diagnostic>& diagnostics, const conforma::SourceSet& sources, bool json) {
  for (const Diagnostic& d : diagnostics) {
    if (json) {
      std::printf("%s\n", conforma::to_json(d, sources).c_str());
    } else {
      std::fprintf(stderr, "%s", conforma::render(d, sources).c_str());
    }
  }
}

void report_failures(conforma::Engine& engine) {
  for (const conforma::RootFailure& failure : engine.root_failures()) {
    std::fprintf(stderr, "actor %s failed: %s\n", failure.actor.str().c_str(), failure.error.c_str());
  }
}

conforma::EngineOptions options_of(const Args& args) {
  conforma::EngineOptions options;
  options.seed = args.seed;
  options.threads = args.threads;
  options.store = args.store;
  options.args = args.program_args;
  return options;
}

/// The exit status of a finished run: 1 after an error, else what `main` returned.
int status_of(conforma::Engine& engine, bool ok) {
  if (!ok) return 1;
  if (const auto error = engine.exit_error()) std::fprintf(stderr, "error: %s\n", error->c_str());
  return engine.exit_status();
}

int run_compiled(const Args& args);

int cmd_run(const Args& args) {
  conforma::SourceSet sources;
  std::vector<Diagnostic> diagnostics;
  auto program = load(args, sources, diagnostics);
  if (!program) return 2;
  if (!conforma::has_errors(diagnostics) && conforma::codegen::calls_cpp(*program)) return run_compiled(args);
  conforma::Engine engine(options_of(args));
  bool ok = !conforma::has_errors(diagnostics) && engine.run(std::move(program), diagnostics);
  ok = engine.close(diagnostics) && ok;  // the actors' state is written before the run is reported
  std::fflush(stdout);
  report(diagnostics, sources, args.json);
  report_failures(engine);
  if (args.verbose) std::fprintf(stderr, "%s\n", engine.math_report().c_str());
  return status_of(engine, ok);
}

int cmd_check(const Args& args) {
  conforma::SourceSet sources;
  std::vector<Diagnostic> diagnostics;
  const auto program = load(args, sources, diagnostics);
  if (!program) return 2;
  const bool ok = !conforma::has_errors(diagnostics) && conforma::Engine::check(*program, diagnostics);
  report(diagnostics, sources, args.json);
  if (ok && !args.json) std::printf("%s: no errors\n", args.file.c_str());
  return ok ? 0 : 1;
}

/// Writes the file; false, after saying so unless `quiet`, when it cannot be written. The
/// stream is flushed before it is asked: a write that fails (no room, a file too large) is
/// often seen only then.
bool write_file(const std::string& path, const std::string& text, bool quiet = false) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
  out.flush();
  if (!out && !quiet) std::fprintf(stderr, "conforma: cannot write %s\n", path.c_str());
  return static_cast<bool>(out);
}

/// Gives the file new text without ever leaving it half written: the text goes into a new file
/// beside it, which takes the file's permissions and then its place. A file that cannot be
/// written is left as it was, and nothing is left beside it. Through a symbolic link, the file
/// it names is the one replaced.
bool replace_file(const std::string& path, const std::string& text) {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::path target = fs::canonical(path, ec);
  if (ec) target = path;
  std::string fresh = target.string() + ".fmt-XXXXXX";
  const int fd = mkstemp(fresh.data());
  bool ok = fd != -1;
  if (ok) {
    close(fd);
    ok = write_file(fresh, text, true);
    if (ok) {
      const fs::file_status status = fs::status(target, ec);
      if (!ec) fs::permissions(fresh, status.permissions(), ec);
      fs::rename(fresh, target, ec);
      ok = !ec;
    }
    if (!ok) fs::remove(fresh, ec);
  }
  if (!ok) std::fprintf(stderr, "conforma: cannot write %s\n", path.c_str());
  return ok;
}

int cmd_fmt(const Args& args) {
  std::string source;
  if (!read_source(args.file, source)) {
    std::fprintf(stderr, "conforma: cannot read %s\n", args.file.c_str());
    return 2;
  }
  std::vector<Diagnostic> diagnostics;
  const auto program = conforma::parse(source, diagnostics);
  if (conforma::has_errors(diagnostics)) {
    report(diagnostics, conforma::SourceSet{{conforma::SourceFile{args.file, source}}}, args.json);
    return 1;
  }
  const std::string formatted = conforma::format(*program);
  if (args.check) {
    if (formatted == source) return 0;
    std::fprintf(stderr, "%s is not in canonical form (run `conforma fmt --write`)\n", args.file.c_str());
    return 1;
  }
  if (args.write && args.file != "-") return formatted == source || replace_file(args.file, formatted) ? 0 : 2;
  std::fwrite(formatted.data(), 1, formatted.size(), stdout);
  return 0;
}

int cmd_explain(const Args& args) {
  conforma::SourceSet sources;
  std::vector<Diagnostic> diagnostics;
  auto program = load(args, sources, diagnostics);
  if (!program) return 2;
  conforma::EngineOptions options = options_of(args);
  options.trace = true;
  options.out = [](std::string_view) {};  // printed lines appear in the trace, in order
  conforma::Engine engine(std::move(options));
  bool ok = !conforma::has_errors(diagnostics) && engine.run(std::move(program), diagnostics);
  if (args.ir && !args.json) std::printf("== ir ==\n%s\n== trace ==\n", engine.ir().c_str());
  for (const conforma::TraceEvent& event : engine.take_trace()) {
    if (args.json) {
      std::printf("%s\n", conforma::to_json(event).c_str());
    } else {
      std::printf("%5llu  %-8s %-28s %s\n", static_cast<unsigned long long>(event.seq), event.kind.c_str(),
                  event.actor.c_str(), event.text.c_str());
    }
  }
  ok = engine.close(diagnostics) && ok;  // after the trace is read: an actor of the runtime keeps it
  std::fflush(stdout);
  report(diagnostics, sources, args.json);
  report_failures(engine);
  return ok ? 0 : 1;
}

int cmd_export_qasm(const Args& args) {
  conforma::SourceSet sources;
  std::vector<Diagnostic> diagnostics;
  auto program = load(args, sources, diagnostics);
  if (!program) return 2;
  conforma::EngineOptions options = options_of(args);
  options.record_quantum = true;
  if (args.output.empty()) options.out = [](std::string_view) {};  // keep standard output pure OpenQASM
  conforma::Engine engine(std::move(options));
  bool ok = !conforma::has_errors(diagnostics) && engine.run(std::move(program), diagnostics);
  const std::string qasm = ok ? engine.export_qasm() : std::string();  // before close: an actor keeps it
  ok = engine.close(diagnostics) && ok;
  report(diagnostics, sources, false);
  if (!ok) return 1;
  if (args.output.empty()) {
    std::fwrite(qasm.data(), 1, qasm.size(), stdout);
    return 0;
  }
  return write_file(args.output, qasm) ? 0 : 2;
}

/// Checks the program and gives its C++ translation unit; false after reporting its errors.
/// For WebAssembly (`wasm`), what the target does not have is an error of the program too.
/// The program checked and translated to C++; `sources` gets the C++ files its `extern` blocks
/// name.
/// What a library gives besides its C++ (`build --lib`): the names it exports, its C header
/// and the JavaScript that loads it.
struct LibraryParts {
  std::string wasm_file;  ///< in: the name of the module beside the loader (name.wasm)
  std::vector<std::string> exports;
  std::string header;
  std::string js;
};

bool translate(const Args& args, std::string& cpp, bool wasm = false, std::vector<std::string>* cpp_files = nullptr,
               LibraryParts* parts = nullptr) {
  conforma::SourceSet sources;
  std::vector<Diagnostic> diagnostics;
  const auto program = load(args, sources, diagnostics);
  if (!program) return false;
  conforma::Checker checker;
  if (!conforma::has_errors(diagnostics)) (void)checker.check(*program, diagnostics);
  if (wasm && !conforma::has_errors(diagnostics)) {
    for (Diagnostic& refused : conforma::wasm::refusals(*program)) diagnostics.push_back(std::move(refused));
  }
  report(diagnostics, sources, args.json);
  if (conforma::has_errors(diagnostics)) return false;
  if (args.file == "-") sources.files[0].name = "<stdin>";
  if (parts != nullptr) {
    parts->exports = conforma::codegen::export_names(*program);
    if (parts->exports.empty()) {
      std::fprintf(stderr, "conforma: %s exports no function: a library is what C and JavaScript call, its `export def`s\n",
                   sources.files[0].name.c_str());
      return false;
    }
    parts->header = conforma::codegen::exports_header(*program, checker.info(), sources.files[0].name);
    parts->js = conforma::codegen::exports_js(*program, checker.info(), parts->wasm_file);
  }
  cpp = conforma::codegen::emit_cpp(*program, checker.info(), sources, parts != nullptr);
  if (cpp_files != nullptr) *cpp_files = conforma::codegen::cpp_sources(*program, sources);
  return true;
}

int cmd_emit_cpp(const Args& args) {
  std::string cpp;
  LibraryParts parts;
  if (!translate(args, cpp, false, nullptr, args.lib ? &parts : nullptr)) return 1;
  if (args.output.empty()) {
    std::fwrite(cpp.data(), 1, cpp.size(), stdout);
    return 0;
  }
  return write_file(args.output, cpp) ? 0 : 2;
}

/// Where the headers and the library of compiled programs are: the directory given, or
/// $CONFORMA_HOME, or the installation (or build tree) this binary runs from. The library
/// compiled for WebAssembly is beside the native one, in wasm/.
bool find_runtime(const Args& args, bool wasm, std::string& include_dir, std::string& library) {
  namespace fs = std::filesystem;
  const fs::path archive = wasm ? fs::path("wasm") / "libconforma.a" : fs::path("libconforma.a");
  std::vector<fs::path> roots;
  if (!args.runtime.empty()) {
    roots.emplace_back(args.runtime);
  } else {
    if (const char* home = std::getenv("CONFORMA_HOME"); home != nullptr && *home != '\0') roots.emplace_back(home);
    std::error_code ec;
    fs::path self = fs::read_symlink("/proc/self/exe", ec);
    if (ec) self = fs::absolute(args.self, ec);
    if (!self.empty()) {
      roots.push_back(self.parent_path().parent_path());  // <prefix>/bin/conforma
      roots.push_back(self.parent_path());                // a build tree: the library is beside the binary
    }
  }
  for (const fs::path& root : roots) {
    std::error_code ec;
    for (const fs::path& lib : {root / "lib" / archive, root / archive}) {
      if (!fs::exists(lib, ec)) continue;
      for (const fs::path& inc : {root / "include", root.parent_path() / "include"}) {
        if (!fs::exists(inc / "conforma" / "native.hpp", ec)) continue;
        include_dir = inc.string();
        library = lib.string();
        return true;
      }
    }
  }
  return false;
}

std::string shell_quote(const std::string& text) {
  std::string out = "'";
  for (const char c : text) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return out + "'";
}

/// The linker's options to leave out every section that nothing reaches, and the names of what is left.
#if defined(__APPLE__)
constexpr char kDropUnused[] = "-Wl,-dead_strip";
constexpr char kDropNames[] = " -Wl,-x";
#else
constexpr char kDropUnused[] = "-Wl,--gc-sections";
constexpr char kDropNames[] = " -s";
#endif

int cmd_build(const Args& args) {
  namespace fs = std::filesystem;
  const bool wasm = args.target == "wasm";
  std::string cpp;
  // For WebAssembly the program comes first: one that asks for what the target does not
  // have is refused whether or not Emscripten and the runtime are on this machine.
  std::vector<std::string> cpp_files;  // the C++ files of the program's `extern` blocks
  LibraryParts parts;                  // --lib
  LibraryParts* const lib = args.lib ? &parts : nullptr;
  if (args.lib && !args.links.empty()) {
    std::fprintf(stderr, "conforma: --link goes to the program that links the library, not to the library\n");
    return 2;
  }
  std::string output = args.output;
  if (wasm || args.lib) {  // `-o program`, `-o program.js` and `-o program.wasm` all name program.wasm and program.js
    for (const std::string_view ending : {".js", ".wasm", ".a"}) {
      if (output.size() > ending.size() && output.ends_with(ending)) output.erase(output.size() - ending.size());
    }
  }
  if (output.empty()) {
    output = args.file == "-" ? "program" : fs::path(args.file).stem().string();
    if (output.empty()) output = "program";
  }
  parts.wasm_file = fs::path(output).filename().string() + ".wasm";
  if (wasm && !translate(args, cpp, true, &cpp_files, lib)) return 1;
  std::string include_dir;
  std::string library;
  if (!find_runtime(args, wasm, include_dir, library)) {
    std::fprintf(stderr, wasm ? "conforma: the runtime of WebAssembly programs was not found (include/conforma/native.hpp and "
                                "lib/wasm/libconforma.a, the library compiled by Emscripten); pass --runtime DIR or set CONFORMA_HOME\n"
                              : "conforma: the runtime of compiled programs was not found (include/conforma/native.hpp and "
                                "libconforma.a); pass --runtime DIR or set CONFORMA_HOME\n");
    return 2;
  }
  if (!wasm && !translate(args, cpp, false, &cpp_files, lib)) return 1;
  const std::string cpp_path = output + ".cpp";
  // A build that stops before the compiler runs leaves nothing it wrote: not the C++ (unless
  // --keep-cpp), not the files written so far. Only regular files are removed, so that a
  // directory standing where a file was to be written is left where it is.
  const auto give_up = [&](std::initializer_list<std::string> written) {
    std::error_code ec;
    for (const std::string& file : written) {
      if ((file != cpp_path || !args.keep_cpp) && fs::is_regular_file(file, ec)) fs::remove(file, ec);
    }
    return 2;
  };
  if (!write_file(cpp_path, cpp)) return give_up({cpp_path});
  std::string cxx = args.cxx;
  if (cxx.empty()) {
    const char* env = std::getenv(wasm ? "EMXX" : "CXX");
    cxx = env != nullptr && *env != '\0' ? env : wasm ? "em++" : "c++";
  }
  // -ffp-contract=off: each `*`, `+` and `-` rounds as the interpreter's does. Fused into one
  // multiply-add, `a * b - c` rounds once: clang does so by default (Emscripten's too, when it
  // works a constant out), g++ where the machine has the instruction.
  // A section for each function and each table, here and in the runtime library, so that the linker can leave out
  // those nothing reaches: the program carries what it uses.
  const std::string flags = " -std=c++20 -O2 -ffp-contract=off -ffunction-sections -fdata-sections -I" + shell_quote(include_dir) + " ";
  std::string links;  // after the runtime, as a linker reads libraries
  for (const std::string& link : args.links) links += " " + shell_quote(link);
  std::string command;
  std::error_code ec_copy;
  const std::string object_path = output + ".wasm.o";     // WebAssembly: the program, compiled
  const std::string loader_path = output + ".loader.js";  // WebAssembly: becomes the end of program.js
  std::vector<std::string> objects;                       // the C++ files of `extern` blocks (and a library's program), compiled
  if (wasm) {
    // Two steps: the program (and each C++ file it names) is compiled with all optimisations,
    // then linked with the runtime.
    if (!write_file(loader_path, args.lib ? parts.js : std::string(conforma::wasm::loader()))) return give_up({cpp_path, loader_path});
    const std::string compile = std::string(conforma::wasm::compile_options());
    command = shell_quote(cxx) + flags + shell_quote(cpp_path) + " " + compile + " -c -o " + shell_quote(object_path);
    for (std::size_t k = 0; k < cpp_files.size(); ++k) {
      objects.push_back(output + ".extern" + std::to_string(k) + ".wasm.o");
      command += " && " + shell_quote(cxx) + flags + shell_quote(cpp_files[k]) + " " + compile + " -c -o " + shell_quote(objects.back());
    }
    command += " && " + shell_quote(cxx) + " " + shell_quote(object_path);
    for (const std::string& object : objects) command += " " + shell_quote(object);
    command += " " + shell_quote(library) + links + " " +
               (args.lib ? conforma::wasm::library_link_options(parts.exports) : std::string(conforma::wasm::link_options())) +
               " --extern-post-js " + shell_quote(loader_path) + " -o " + shell_quote(output + ".js");
  } else if (args.lib) {
    // A library: the program and the C++ files it names, compiled, join a copy of the runtime
    // library, so that a program in C or C++ links one archive (and -pthread).
    if (!write_file(output + ".h", parts.header)) return give_up({cpp_path, output + ".h"});
    fs::copy_file(library, output + ".a", fs::copy_options::overwrite_existing, ec_copy);
    if (ec_copy) {
      std::fprintf(stderr, "conforma: cannot write %s.a: %s\n", output.c_str(), ec_copy.message().c_str());
      return give_up({cpp_path, output + ".h"});
    }
    objects.push_back(output + ".program.o");
    command = shell_quote(cxx) + flags + shell_quote(cpp_path) + " -c -o " + shell_quote(objects.back());
    for (std::size_t k = 0; k < cpp_files.size(); ++k) {
      objects.push_back(output + ".extern" + std::to_string(k) + ".o");
      command += " && " + shell_quote(cxx) + flags + shell_quote(cpp_files[k]) + " -c -o " + shell_quote(objects.back());
    }
    const char* ar = std::getenv("AR");
    command += " && " + shell_quote(ar != nullptr && *ar != '\0' ? ar : "ar") + " rs " + shell_quote(output + ".a");
    for (const std::string& object : objects) command += " " + shell_quote(object);
  } else {
    command = shell_quote(cxx) + flags + shell_quote(cpp_path);
    for (const std::string& file : cpp_files) command += " " + shell_quote(file);
    command += " " + shell_quote(library) + links + " -pthread " + kDropUnused + (args.keep_cpp ? "" : kDropNames) + " -o " + shell_quote(output);
  }
  const int status = std::system(command.c_str());
  std::error_code ec;
  if (!args.keep_cpp) fs::remove(cpp_path, ec);
  if (wasm) {
    fs::remove(object_path, ec);
    fs::remove(loader_path, ec);
  }
  for (const std::string& object : objects) fs::remove(object, ec);
  if (status != 0) {
    std::fprintf(stderr, "conforma: the C++ compiler failed: %s\n", command.c_str());
    if (args.lib && !wasm) {  // nothing half made is left
      fs::remove(output + ".a", ec);
      fs::remove(output + ".h", ec);
    }
    return 1;
  }
  return 0;
}

/// A program that calls C++ (`extern`) runs compiled: built, as `conforma build` builds it, into
/// a directory of its own, run there with the engine's settings and the program's arguments,
/// and the directory removed. Its exit status is the program's.
int run_compiled(const Args& args) {
  namespace fs = std::filesystem;
  if (args.file == "-") {
    std::fprintf(stderr, "conforma: a program that calls C++ is built before it runs: give it as a file, not on standard input\n");
    return 2;
  }
  std::error_code ec;
  std::string pattern = (fs::temp_directory_path(ec) / "conforma-run-XXXXXX").string();
  if (ec || mkdtemp(pattern.data()) == nullptr) {
    std::fprintf(stderr, "conforma: cannot make a directory to build the program in\n");
    return 2;
  }
  const std::string dir = pattern;
  Args build = args;
  build.target = "native";
  build.output = dir + "/program";
  build.keep_cpp = false;
  build.lib = false;
  const int built = cmd_build(build);
  if (built != 0) {
    fs::remove_all(dir, ec);
    return built;
  }
  std::string command = shell_quote(build.output);
  if (args.seed) command += " --seed " + std::to_string(*args.seed);
  if (args.threads) command += " --threads " + std::to_string(*args.threads);
  if (!args.store.empty()) command += " --store " + shell_quote(args.store);
  command += " --";
  for (const std::string& arg : args.program_args) command += " " + shell_quote(arg);
  std::fflush(stdout);
  std::fflush(stderr);
  const int status = std::system(command.c_str());
  fs::remove_all(dir, ec);
  if (status == -1) return 2;
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 2;  // a signal, as a shell reports it
}

/// True when the text has an open bracket or string (the chunk continues on the next line).
bool incomplete(const std::string& text) {
  int depth = 0;
  bool in_string = false;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (in_string) {
      if (c == '\\') {
        ++i;
      } else if (c == '"') {
        in_string = false;
      }
    } else if (c == '"') {
      in_string = true;
    } else if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
      while (i < text.size() && text[i] != '\n') ++i;
    } else if (c == '{' || c == '(' || c == '[') {
      ++depth;
    } else if (c == '}' || c == ')' || c == ']') {
      --depth;
    }
  }
  return depth > 0 || in_string;
}

int cmd_repl(const Args& args) {
  conforma::EngineOptions options = options_of(args);
  options.record_quantum = true;
  conforma::Engine engine(std::move(options));
  std::printf("conforma %s - :help for commands, :quit to leave\n", conforma::kVersion);
  std::string chunk;
  std::string line;
  for (;;) {
    std::printf("%s", chunk.empty() ? "> " : ". ");
    std::fflush(stdout);
    if (!std::getline(std::cin, line)) break;
    if (chunk.empty()) {
      if (line == ":quit" || line == ":q") break;
      if (line == ":help") {
        std::printf("  a statement or a declaration runs when its brackets are closed\n"
                    "  :ir     the lowered code of everything run so far\n"
                    "  :qasm   the quantum instructions executed so far, as OpenQASM 3\n"
                    "  :quit\n");
        continue;
      }
      if (line == ":ir") {
        std::printf("%s", engine.ir().c_str());
        continue;
      }
      if (line == ":qasm") {
        std::printf("%s", engine.export_qasm().c_str());
        continue;
      }
      if (line.empty()) continue;
    }
    chunk += line;
    chunk += '\n';
    if (incomplete(chunk)) continue;
    std::vector<Diagnostic> diagnostics;
    (void)engine.run(chunk, diagnostics);
    std::fflush(stdout);
    report(diagnostics, conforma::SourceSet{{conforma::SourceFile{"<repl>", chunk}}}, false);
    report_failures(engine);
    chunk.clear();
  }
  std::printf("\n");
  return 0;
}

int cmd_bench(const Args& args) {
  conforma::bench::HnswConfig config;
  config.n = args.n;
  config.dim = args.dim;
  config.queries = args.queries;
  config.k = args.k;
  if (args.seed) config.seed = *args.seed;
  if (config.n < 2 || config.dim < 2 || config.queries < 1 || config.k < 1) {
    std::fprintf(stderr, "conforma: bench needs --n and --dim of at least 2, and at least 1 query and 1 hit\n");
    return 2;
  }
  std::printf("%s\n", conforma::bench::describe(config).c_str());
  const conforma::bench::HnswResult result = conforma::bench::run_hnsw(config);
  std::printf("%s\n", conforma::bench::describe(result, config.k).c_str());
  return 0;
}

/// `lib`: what the library holds; `lib std:list` (or `lib list`): the source of a module.
int cmd_lib(const Args& args) {
  const std::vector<conforma::LibraryModule>& modules = conforma::library_modules();
  if (args.file.empty()) {
    for (const conforma::LibraryModule& m : modules) {
      // A module's first line says what it is: `// std:list - working on lists.`
      std::string_view first = m.text.substr(0, m.text.find('\n'));
      if (first.rfind("// ", 0) == 0) first.remove_prefix(3);
      std::printf("%.*s\n", static_cast<int>(first.size()), first.data());
    }
    return 0;
  }
  for (const conforma::LibraryModule& m : modules) {
    if (m.name == args.file || m.name == "std:" + args.file) {
      std::fwrite(m.text.data(), 1, m.text.size(), stdout);
      return 0;
    }
  }
  std::fprintf(stderr, "conforma: the library has no module %s\n", args.file.c_str());
  return 1;
}

}  // namespace

int main(int argc, char** argv) {
  const Args args = parse_args(argc, argv);
  const std::string& command = args.command;
  if (command.empty() || command == "help" || command == "--help" || command == "-h") {
    std::printf("conforma %s\n%s", conforma::kVersion, kUsage);
    return command.empty() ? 2 : 0;
  }
  if (command == "version" || command == "--version") {
    std::printf("conforma %s\n", conforma::kVersion);
    return 0;
  }
  if (!args.error.empty()) {
    std::fprintf(stderr, "conforma: %s\n%s", args.error.c_str(), kUsage);
    return 2;
  }
  const bool needs_file = command == "run" || command == "check" || command == "fmt" || command == "explain" ||
                          command == "export-qasm" || command == "build" || command == "emit-cpp";
  if (needs_file && args.file.empty()) {
    std::fprintf(stderr, "conforma: %s needs a file\n%s", command.c_str(), kUsage);
    return 2;
  }
  try {
    if (command == "run") return cmd_run(args);
    if (command == "check") return cmd_check(args);
    if (command == "fmt") return cmd_fmt(args);
    if (command == "explain") return cmd_explain(args);
    if (command == "export-qasm") return cmd_export_qasm(args);
    if (command == "build") return cmd_build(args);
    if (command == "emit-cpp") return cmd_emit_cpp(args);
    if (command == "repl") return cmd_repl(args);
    if (command == "lib") return cmd_lib(args);
    if (command == "bench") return cmd_bench(args);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "conforma: %s\n", e.what());
    return 1;
  }
  std::fprintf(stderr, "conforma: unknown command %s\n%s", command.c_str(), kUsage);
  return 2;
}
