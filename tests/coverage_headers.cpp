// Built into test_conforma only by the coverage build (CMake build type Coverage), with
// -fkeep-inline-functions: every inline function of every header of include/ and src/ is
// emitted here whether or not anything calls it, so that a function nothing calls is counted
// as not covered (gcovr adds up each line over every file that compiled it), where it would
// otherwise not be seen at all. It defines nothing of its own.
#include "conforma/math.h"
#include "conforma/actor.hpp"
#include "conforma/ast.hpp"
#include "conforma/bench.hpp"
#include "conforma/common.hpp"
#include "conforma/ecga.hpp"
#include "conforma/ecga_ops.hpp"
#include "conforma/engine.hpp"
#include "conforma/geometry.hpp"
#include "conforma/interop.hpp"
#include "conforma/kernel.hpp"
#include "conforma/map.hpp"
#include "conforma/math.hpp"
#include "conforma/native.hpp"
#include "conforma/par.hpp"
#include "conforma/quantum.hpp"
#include "conforma/space_file.hpp"
#include "conforma/value.hpp"
#include "codegen.hpp"
#include "fuse.hpp"
#include "ir.hpp"
#include "math_levels.hpp"
#include "pack.hpp"
#include "wasm.hpp"
