// Conforma - the levels of the chains `gpu` and `qpu` (conforma/math.h): what math.cpp
// resolves a program's backend to, and what each level runs a kernel with.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "conforma/math.hpp"

namespace conforma::math {

/// Runs a kernel at one level of `gpu`; false when it hands the kernel back.
using GpuRun = bool (*)(const conforma_math_kernel& kernel, double* out);

// --- the engine's Vulkan GPU (src/math_vulkan.cpp, a build with CONFORMA_GPU) --------------
/// Opens Vulkan and the device, once (math.cpp makes sure only one thread calls it). False,
/// with the reason, when there is none (or a build without CONFORMA_GPU).
bool vulkan_start(std::string* why);
/// The device, once vulkan_start has succeeded.
std::string vulkan_device();
/// The kernel as the compute shader runs it; false when it does not fit the device.
bool vulkan_run(const conforma_math_kernel& kernel, double* out);

// --- the WebGPU of a browser (src/math_webgpu.cpp, a program in WebAssembly) ---------------
/// The compute shader, in WGSL, that the WebAssembly loader gives the browser's WebGPU
/// (codegen.cpp, exports_js): the shader of the Vulkan level with each double operation done
/// exactly, in pairs of 32-bit integers.
std::string_view webgpu_shader();
/// Whether the loader gave the program a WebGPU device, asked once; never outside WebAssembly.
bool webgpu_ready();
/// The adapter, once webgpu_ready() is true.
std::string webgpu_device();
/// The kernel as the WGSL shader runs it; false when it is handed back (as the Vulkan level
/// hands one back) or the browser's device refuses it.
bool webgpu_run(const conforma_math_kernel& kernel, double* out);

// --- what a GPU level's shader is given (src/math_gpu.cpp) -----------------------------------
/// A kernel laid out for a GPU's shader (src/math_gpu.comp, webgpu_shader()): the code as
/// 32-bit words; for input j, meta[2j] its axis and meta[2j + 1] where its items start in
/// the data (a vector) or where its table of rows starts in meta (a matrix: the tables follow
/// the 2 * inputs words); how many doubles the data takes; the results, blocks and work items.
struct GpuLayout {
  std::vector<std::uint32_t> code;
  std::vector<std::uint32_t> meta;
  std::uint64_t items = 0;
  std::uint64_t results = 0;
  std::uint64_t blocks = 0;
  std::uint64_t work = 0;
  bool map = false;
};
/// Lays the kernel out, or false when a GPU level hands it back: an accurate sum (no level
/// promises a correctly rounded double fma), SQRT, EXP, ACOS or ASIN (no GPU's doubles promise
/// the CPU's digits for them), or indices past 32 bits. A kernel of no results is laid out
/// with results 0, and nothing to run.
bool gpu_layout(const conforma_math_kernel& kernel, GpuLayout& layout);
/// The kernel's items where the layout puts them: data holds layout.items doubles.
void gpu_fill(const conforma_math_kernel& kernel, const GpuLayout& layout, double* data);
/// What the shader wrote (layout.work doubles) made the kernel's results: a map's items, or
/// a sum's lanes joined (join_lanes) and their square roots if it asks for them.
void gpu_finish(const conforma_math_kernel& kernel, const GpuLayout& layout, const double* got, double* out);

// --- the GPU simulated on the CPU (src/math_gpu.cpp) ----------------------------------------
/// What the compute shader does, invocation by invocation, on threads of the CPU; then the
/// lanes joined as the Vulkan level joins them. The same digits as the GPU level.
bool simulated_gpu_run(const conforma_math_kernel& kernel, double* out);
/// The work items of a kernel for the shader: n for a map; for a sum, eight lanes of each
/// block of each result.
std::size_t gpu_work(const conforma_math_kernel& kernel);
/// One invocation of the shader, w < gpu_work(kernel): writes result[w].
void gpu_invocation(const conforma_math_kernel& kernel, std::size_t w, double* result);
/// The lanes the invocations of a sum wrote (lanes[(rc * blocks + b) * 8 + lane]) joined in
/// the order of math.h, then the square root if `root`.
void join_lanes(const double* lanes, std::size_t results, std::size_t blocks, bool root, double* out);

// --- the QPU's circuit, simulated on a level of `gpu` (src/math_qpu.cpp) --------------------
/// A sum of products (dot, norm, matvec, dots, distances), from inner products that a
/// Hadamard test of amplitude-encoded vectors gives; every gate and the probability of the
/// ancilla are kernels run by `on_gpu`. False when it hands the kernel back (a map, another
/// sum, too many items or results).
bool qpu_simulated_run(const conforma_math_kernel& kernel, double* out, GpuRun on_gpu);

}  // namespace conforma::math
