// Conforma - the WebAssembly target of `conforma build`. See wasm.hpp.
#include "wasm.hpp"

namespace conforma::wasm {

namespace {

/// The value of a setting written as a number (the checker has accepted it): the
/// arithmetic the engine itself does when it reads `system { }`.
double setting(const ast::Expr& e) {
  using Kind = ast::Expr::Kind;
  switch (e.kind) {
    case Kind::Int: return static_cast<double>(e.integer);
    case Kind::Float: return e.number;
    case Kind::Unary:
      if (e.text == "-" && e.args.size() == 1) return -setting(*e.args[0]);
      break;
    case Kind::Binary: {
      if (e.args.size() != 2) break;
      const double a = setting(*e.args[0]);
      const double b = setting(*e.args[1]);
      if (e.text == "+") return a + b;
      if (e.text == "-") return a - b;
      if (e.text == "*") return a * b;
      if (e.text == "/") return a / b;
      break;
    }
    default: break;
  }
  return 0.0;
}

}  // namespace

std::vector<Diagnostic> refusals(const ast::Program& program) {
  std::vector<Diagnostic> out;
  for (const ast::Item& item : program.items) {
    if (item.kind != ast::Item::Kind::Config || item.config->section != "system") continue;
    for (const ast::KeyValue& kv : item.config->props) {
      if (kv.key != "threads" || !kv.value) continue;
      const bool all = kv.value->kind == ast::Expr::Kind::Ident && kv.value->text == "all";
      const double threads = setting(*kv.value);
      if (!all && !(threads >= 1.0)) continue;
      Diagnostic d;
      d.code = "E0801";
      d.message = "`threads: " + (all ? "all" : std::to_string(static_cast<unsigned>(threads))) +
                  "`: a WebAssembly program has no pool of threads";
      d.span = kv.span;
      d.hint = "with `threads: 0` the actors run on one thread, in the order the seed gives; "
               "a native build (without `--target wasm`) has the pool";
      out.push_back(std::move(d));
    }
  }
  return out;
}

std::string_view compile_options() {
  // -fwasm-exceptions: a run-time error and a `try` inside an expression leave through C++
  //   exceptions; WebAssembly's own are the ones that cost nothing until one is thrown.
  // The two -Wno: clang's remarks on the form of generated code.
  return "-fwasm-exceptions -Wno-unused-value -Wno-parentheses-equality";
}

std::string_view link_options() {
  // -O1: no pass of Emscripten's optimiser over the linked module. Measured on the programs
  //   of bench/: the build takes less than half the time, the module is an eighth larger.
  // NODERAWFS: paths, files and the three standard streams are the machine's, byte for byte.
  // WASM_ASYNC_COMPILATION=0: the module is read and started in one step, from its file.
  // MODULARIZE: the module starts when the loader (the end of program.js) says so.
  // TOTAL_STACK: the stack of a native program's main thread, 8 MiB (native::enter measures it).
  // EXPORTED_RUNTIME_METHODS=ENV: the loader gives the module the process's environment.
  return "-O1 -fwasm-exceptions "
         "-sENVIRONMENT=node -sNODERAWFS=1 -sWASM_ASYNC_COMPILATION=0 "
         "-sMODULARIZE=1 -sEXPORT_NAME=conformaProgram -sEXPORTED_RUNTIME_METHODS=ENV "
         "-sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sTOTAL_STACK=8388608";
}

std::string library_link_options(const std::vector<std::string>& exports) {
  // ENVIRONMENT: a page, a worker or Node.js; no NODERAWFS, which only Node.js has: the
  //   library's files are Emscripten's, in memory.
  // --no-entry: nothing starts the module; the first call of an exported function starts
  //   the program (native::ExportCall).
  // WASM_BIGINT: an Int crosses as a BigInt, all 64 bits of it.
  // EXPORTED_RUNTIME_METHODS=HEAPU8: the loader reads and writes the module's memory.
  // -O2: Emscripten's optimiser over the linked module and its JavaScript. A library is downloaded each time a page
  //   opens it: the module is about a seventh smaller and the JavaScript half, for a longer link.
  std::string names = "_malloc,_free,_conforma_error,_conforma_result,_conforma_close,_conforma_math_choose";
  for (const std::string& name : exports) names += ",_" + name;
  return "-O2 -fwasm-exceptions -sENVIRONMENT=web,worker,node -sMODULARIZE=1 -sEXPORT_NAME=conformaProgram "
         "-sEXPORTED_FUNCTIONS=" + names + " -sEXPORTED_RUNTIME_METHODS=HEAPU8 -sWASM_BIGINT=1 --no-entry "
         "-sALLOW_MEMORY_GROWTH=1 -sTOTAL_STACK=8388608";
}

std::string_view loader() {
  return R"js(
// The loader of a Conforma program compiled to WebAssembly: `node program.js [arguments]`.
(function () {
  var threads = require('worker_threads');
  var fs = require('fs');
  if (threads.isMainThread) {
    // The program runs on a thread of its own, because only there the stack of the
    // JavaScript engine can be asked for: large enough that calls nested as deep as the
    // module's own 8 MiB stack allows are stopped by the module (an error with its line),
    // not by the engine. The module reads and writes the process's standard streams itself.
    var worker = new threads.Worker(__filename, {
      argv: process.argv.slice(2),
      stdout: true,
      stderr: true,
      resourceLimits: { stackSizeMb: 128 }
    });
    worker.on('error', function (error) {
      fs.writeSync(2, 'error: ' + error + '\n');
      process.exitCode = 1;
    });
    worker.on('exit', function (status) {
      if (!process.exitCode) process.exitCode = status;
    });
    return;
  }
  var program = {
    // The environment the process was started with, as a native program has it, in place of
    // Emscripten's own (USER, LOGNAME, PATH, PWD, HOME, LANG and _ hold made-up values there).
    preRun: function () {
      ['USER', 'LOGNAME', 'PATH', 'PWD', 'HOME', 'LANG', '_'].forEach(function (name) { program.ENV[name] = undefined; });
      Object.keys(process.env).forEach(function (name) { program.ENV[name] = process.env[name]; });
    },
    print: function (text) { fs.writeSync(1, text + '\n'); },
    printErr: function (text) { fs.writeSync(2, text + '\n'); },
    // The end of the program: its exit status, or what stopped it.
    quit: function (status, reason) {
      if (reason instanceof RangeError && /call stack/.test(reason.message)) {
        // The engine's stack ended before the module's: the same error, without the line.
        program._conforma_stack_used_up();
        status = 1;
      } else if (reason && reason.name !== 'ExitStatus') {
        fs.writeSync(2, 'error: ' + reason + '\n');
        status = status || 1;
      }
      process.exit(status);
    }
  };
  conformaProgram(program);
})();
)js";
}

}  // namespace conforma::wasm
