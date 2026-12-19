// Conforma - the levels of the chains `gpu` and `qpu` (conforma/math.h): what math.cpp
// resolves a program's backend to, and what each level runs a kernel with.
#pragma once

#include <cstddef>
#include <string>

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
