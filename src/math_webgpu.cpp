// Conforma - the WebGPU level of the chain `gpu` (conforma/math.h): a program compiled to
// WebAssembly, in a browser that has WebGPU and JavaScript Promise Integration (JSPI).
//
// The loader of a WebAssembly library (codegen.cpp, exports_js) asks the browser for a WebGPU
// adapter and device when the program's backend is `gpu` or `qpu`, compiles the shader below
// (webgpu_shader()) and gives the module two imports in place of the ones defined here:
// conforma_webgpu_device, which names the adapter, and conforma_webgpu_run, which runs a kernel
// on the device and returns once its results are read back. That one is async in JavaScript:
// JSPI suspends the module while it waits (WebAssembly.Suspending) and the exported functions
// give Promises (WebAssembly.promising). Without WebGPU or JSPI, or outside a browser, the
// imports defined here say there is no device, and `gpu` falls to the GPU simulated on the CPU.
//
// The shader is the Vulkan level's (src/math_gpu.comp), invocation by invocation, in the same
// order: a map's invocation works out one item, a sum's adds one lane of one block of one
// result from +0.0, and gpu_finish joins the lanes as math.h says. WGSL has no 64-bit float,
// so each double is its two 32-bit halves and each +, -, * and / is IEEE 754 binary64 rounded
// to nearest even, worked out exactly on integers: the CPU's digits. NEG and ABS change the
// sign bit. Like the Vulkan level, it hands back an accurate sum and SQRT, EXP, ACOS and ASIN.
#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "conforma/common.hpp"
#include "math_levels.hpp"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>

// The adapter's name into `name` (at most `capacity` bytes): its length, or -1 when the
// loader gave the module no device.
EM_JS(int, conforma_webgpu_device, (char* name, int capacity), { return -1; });
// The kernel laid out as math_levels.hpp's GpuLayout says, run by webgpu_shader(): 1 when the
// `work` doubles the shader wrote are in `out`, 0 when the device refuses it.
EM_JS(int, conforma_webgpu_run,
      (const void* code, int code_words, const void* data, int data_count, const void* meta, int meta_words,
       const void* scalars, int scalar_count, int shape, int n, int cols, int blocks, int work, void* out),
      { return 0; });
#endif

namespace conforma::math {

std::string_view webgpu_shader() {
  return R"wgsl(
// IEEE 754 binary64 in pairs of u32 (x: the low 32 bits, y: the high 32), rounded to nearest, ties to even, as a CPU's
// double is: WGSL has no 64-bit float. The algorithms are those of Berkeley SoftFloat 3 (addMags, subMags, mul, and a
// bit-by-bit division), on 64-bit integers kept as two u32.

fn add64(a: vec2<u32>, b: vec2<u32>) -> vec2<u32> {
  let lo = a.x + b.x;
  return vec2<u32>(lo, a.y + b.y + select(0u, 1u, lo < a.x));
}
fn sub64(a: vec2<u32>, b: vec2<u32>) -> vec2<u32> {
  return vec2<u32>(a.x - b.x, a.y - b.y - select(0u, 1u, a.x < b.x));
}
fn lt64(a: vec2<u32>, b: vec2<u32>) -> bool { return a.y < b.y || (a.y == b.y && a.x < b.x); }
fn zero64(a: vec2<u32>) -> bool { return a.x == 0u && a.y == 0u; }
fn shl64(a: vec2<u32>, n: u32) -> vec2<u32> {
  if (n == 0u) { return a; }
  if (n >= 64u) { return vec2<u32>(0u, 0u); }
  if (n >= 32u) { return vec2<u32>(0u, a.x << (n - 32u)); }
  return vec2<u32>(a.x << n, (a.y << n) | (a.x >> (32u - n)));
}
fn shr64(a: vec2<u32>, n: u32) -> vec2<u32> {
  if (n == 0u) { return a; }
  if (n >= 64u) { return vec2<u32>(0u, 0u); }
  if (n >= 32u) { return vec2<u32>(a.y >> (n - 32u), 0u); }
  return vec2<u32>((a.x >> n) | (a.y << (32u - n)), a.y >> n);
}
// Shifted right by n, with any 1 shifted out kept in the lowest bit ("jam").
fn shrjam64(a: vec2<u32>, n: u32) -> vec2<u32> {
  if (n == 0u) { return a; }
  if (n >= 64u) { return vec2<u32>(select(0u, 1u, !zero64(a)), 0u); }
  let r = shr64(a, n);
  let lost = !zero64(shl64(a, 64u - n));
  return vec2<u32>(r.x | select(0u, 1u, lost), r.y);
}
fn clz64(a: vec2<u32>) -> u32 {
  if (a.y != 0u) { return countLeadingZeros(a.y); }
  return 32u + countLeadingZeros(a.x);
}
// 32 x 32 -> 64 bits.
fn mul32(a: u32, b: u32) -> vec2<u32> {
  let al = a & 0xFFFFu; let ah = a >> 16u; let bl = b & 0xFFFFu; let bh = b >> 16u;
  let ll = al * bl; let lh = al * bh; let hl = ah * bl; let hh = ah * bh;
  let mid = lh + hl;
  let mid_carry = select(0u, 0x10000u, mid < lh);
  let lo = ll + (mid << 16u);
  let carry = select(0u, 1u, lo < ll);
  return vec2<u32>(lo, hh + (mid >> 16u) + mid_carry + carry);
}

fn sign_of(a: vec2<u32>) -> u32 { return a.y >> 31u; }
fn exp_of(a: vec2<u32>) -> i32 { return i32((a.y >> 20u) & 0x7FFu); }
fn frac_of(a: vec2<u32>) -> vec2<u32> { return vec2<u32>(a.x, a.y & 0xFFFFFu); }
// sign, exp and sig added, as SoftFloat's packToF64UI: a significand that carries into the exponent rounds it up.
fn pack(sign: u32, e: i32, sig: vec2<u32>) -> vec2<u32> {
  return add64(vec2<u32>(0u, (sign << 31u) + (u32(e) << 20u)), sig);
}
fn is_nan(a: vec2<u32>) -> bool { return exp_of(a) == 0x7FF && !zero64(frac_of(a)); }
fn quiet(a: vec2<u32>) -> vec2<u32> { return vec2<u32>(a.x, a.y | 0x80000u); }
fn nan_of(a: vec2<u32>, b: vec2<u32>) -> vec2<u32> { return select(quiet(b), quiet(a), is_nan(a)); }
const DEFAULT_NAN: vec2<u32> = vec2<u32>(0u, 0xFFF80000u);

// sig: the leading 1 at bit 62, ten bits to round at the bottom; e one less than the biased exponent.
fn round_pack(sign: u32, e_in: i32, sig_in: vec2<u32>) -> vec2<u32> {
  var e = e_in;
  var sig = sig_in;
  var round_bits = sig.x & 0x3FFu;
  if (e < 0 || e >= 0x7FD) {
    if (e < 0) {
      sig = shrjam64(sig, u32(min(-e, 64)));
      e = 0;
      round_bits = sig.x & 0x3FFu;
    } else if (e > 0x7FD || !lt64(add64(sig, vec2<u32>(0x200u, 0u)), vec2<u32>(0u, 0x80000000u))) {
      return vec2<u32>(0u, (sign << 31u) | 0x7FF00000u);
    }
  }
  sig = shr64(add64(sig, vec2<u32>(0x200u, 0u)), 10u);
  if (round_bits == 0x200u) { sig.x = sig.x & 0xFFFFFFFEu; }
  if (zero64(sig)) { e = 0; }
  return pack(sign, e, sig);
}

fn norm_round_pack(sign: u32, e_in: i32, sig: vec2<u32>) -> vec2<u32> {
  let shift = i32(clz64(sig)) - 1;
  let e = e_in - shift;
  if (shift >= 10 && e >= 0 && e < 0x7FD) {
    return pack(sign, select(0, e, !zero64(sig)), shl64(sig, u32(shift - 10)));
  }
  return round_pack(sign, e, shl64(sig, u32(shift)));
}

fn add_mags(a: vec2<u32>, b: vec2<u32>, sign: u32) -> vec2<u32> {
  let ea = exp_of(a); var sa = frac_of(a);
  let eb = exp_of(b); var sb = frac_of(b);
  let diff = ea - eb;
  var ez: i32;
  var sz: vec2<u32>;
  if (diff == 0) {
    if (ea == 0) { return add64(a, sb); }
    if (ea == 0x7FF) {
      if (!zero64(sa) || !zero64(sb)) { return nan_of(a, b); }
      return a;
    }
    ez = ea;
    sz = shl64(add64(add64(vec2<u32>(0u, 0x200000u), sa), sb), 9u);
  } else {
    sa = shl64(sa, 9u);
    sb = shl64(sb, 9u);
    if (diff < 0) {
      if (eb == 0x7FF) {
        if (!zero64(sb)) { return nan_of(a, b); }
        return vec2<u32>(0u, (sign << 31u) | 0x7FF00000u);
      }
      ez = eb;
      if (ea != 0) { sa = add64(sa, vec2<u32>(0u, 0x20000000u)); } else { sa = shl64(sa, 1u); }
      sa = shrjam64(sa, u32(-diff));
    } else {
      if (ea == 0x7FF) {
        if (!zero64(sa)) { return nan_of(a, b); }
        return a;
      }
      ez = ea;
      if (eb != 0) { sb = add64(sb, vec2<u32>(0u, 0x20000000u)); } else { sb = shl64(sb, 1u); }
      sb = shrjam64(sb, u32(diff));
    }
    sz = add64(add64(vec2<u32>(0u, 0x20000000u), sa), sb);
    if (lt64(sz, vec2<u32>(0u, 0x40000000u))) {
      ez = ez - 1;
      sz = shl64(sz, 1u);
    }
  }
  return round_pack(sign, ez, sz);
}

fn sub_mags(a: vec2<u32>, b: vec2<u32>, sign_in: u32) -> vec2<u32> {
  var sign = sign_in;
  var ea = exp_of(a); var sa = frac_of(a);
  let eb = exp_of(b); var sb = frac_of(b);
  let diff = ea - eb;
  if (diff == 0) {
    if (ea == 0x7FF) {
      if (!zero64(sa) || !zero64(sb)) { return nan_of(a, b); }
      return DEFAULT_NAN;
    }
    if (sa.x == sb.x && sa.y == sb.y) { return vec2<u32>(0u, 0u); }
    if (ea != 0) { ea = ea - 1; }
    var d: vec2<u32>;
    if (lt64(sa, sb)) { sign = sign ^ 1u; d = sub64(sb, sa); } else { d = sub64(sa, sb); }
    var shift = i32(clz64(d)) - 11;
    var ez = ea - shift;
    if (ez < 0) { shift = ea; ez = 0; }
    return pack(sign, ez, shl64(d, u32(shift)));
  }
  sa = shl64(sa, 10u);
  sb = shl64(sb, 10u);
  var ez: i32;
  var sz: vec2<u32>;
  if (diff < 0) {
    sign = sign ^ 1u;
    if (eb == 0x7FF) {
      if (!zero64(sb)) { return nan_of(a, b); }
      return vec2<u32>(0u, (sign << 31u) | 0x7FF00000u);
    }
    if (ea != 0) { sa = add64(sa, vec2<u32>(0u, 0x40000000u)); } else { sa = add64(sa, sa); }
    sa = shrjam64(sa, u32(-diff));
    sb = vec2<u32>(sb.x, sb.y | 0x40000000u);
    ez = eb;
    sz = sub64(sb, sa);
  } else {
    if (ea == 0x7FF) {
      if (!zero64(sa)) { return nan_of(a, b); }
      return a;
    }
    if (eb != 0) { sb = add64(sb, vec2<u32>(0u, 0x40000000u)); } else { sb = add64(sb, sb); }
    sb = shrjam64(sb, u32(diff));
    sa = vec2<u32>(sa.x, sa.y | 0x40000000u);
    ez = ea;
    sz = sub64(sa, sb);
  }
  return norm_round_pack(sign, ez - 1, sz);
}

fn f64_add(a: vec2<u32>, b: vec2<u32>) -> vec2<u32> {
  if (sign_of(a) == sign_of(b)) { return add_mags(a, b, sign_of(a)); }
  return sub_mags(a, b, sign_of(a));
}
fn f64_sub(a: vec2<u32>, b: vec2<u32>) -> vec2<u32> {
  if (sign_of(a) == sign_of(b)) { return sub_mags(a, b, sign_of(a)); }
  return add_mags(a, b, sign_of(a));
}

// A subnormal's significand with its leading 1 at bit 52, and its exponent.
struct Norm { e: i32, sig: vec2<u32> }
fn normalize(sig: vec2<u32>) -> Norm {
  let shift = i32(clz64(sig)) - 11;
  return Norm(1 - shift, shl64(sig, u32(shift)));
}

fn f64_mul(a: vec2<u32>, b: vec2<u32>) -> vec2<u32> {
  let sign = sign_of(a) ^ sign_of(b);
  var ea = exp_of(a); var sa = frac_of(a);
  var eb = exp_of(b); var sb = frac_of(b);
  if (ea == 0x7FF) {
    if (!zero64(sa) || (eb == 0x7FF && !zero64(sb))) { return nan_of(a, b); }
    if (eb == 0 && zero64(sb)) { return DEFAULT_NAN; }
    return vec2<u32>(0u, (sign << 31u) | 0x7FF00000u);
  }
  if (eb == 0x7FF) {
    if (!zero64(sb)) { return nan_of(a, b); }
    if (ea == 0 && zero64(sa)) { return DEFAULT_NAN; }
    return vec2<u32>(0u, (sign << 31u) | 0x7FF00000u);
  }
  if (ea == 0) {
    if (zero64(sa)) { return vec2<u32>(0u, sign << 31u); }
    let n = normalize(sa); ea = n.e; sa = n.sig;
  }
  if (eb == 0) {
    if (zero64(sb)) { return vec2<u32>(0u, sign << 31u); }
    let n = normalize(sb); eb = n.e; sb = n.sig;
  }
  var ez = ea + eb - 0x3FF;
  sa = shl64(vec2<u32>(sa.x, sa.y | 0x100000u), 10u);
  sb = shl64(vec2<u32>(sb.x, sb.y | 0x100000u), 11u);
  // the 128-bit product: w3 w2 w1 w0
  let p0 = mul32(sa.x, sb.x);
  let p1 = mul32(sa.x, sb.y);
  let p2 = mul32(sa.y, sb.x);
  let p3 = mul32(sa.y, sb.y);
  let w0 = p0.x;
  let m = add64(vec2<u32>(p0.y, 0u), vec2<u32>(p1.x, 0u));
  let m2 = add64(m, vec2<u32>(p2.x, 0u));
  let w1 = m2.x;
  let hi = add64(add64(add64(p3, vec2<u32>(p1.y, 0u)), vec2<u32>(p2.y, 0u)), vec2<u32>(m2.y, 0u));
  var sz = vec2<u32>(hi.x | select(0u, 1u, w0 != 0u || w1 != 0u), hi.y);
  if (lt64(sz, vec2<u32>(0u, 0x40000000u))) {
    ez = ez - 1;
    sz = shl64(sz, 1u);
  }
  return round_pack(sign, ez, sz);
}

fn f64_div(a: vec2<u32>, b: vec2<u32>) -> vec2<u32> {
  let sign = sign_of(a) ^ sign_of(b);
  var ea = exp_of(a); var sa = frac_of(a);
  var eb = exp_of(b); var sb = frac_of(b);
  if (ea == 0x7FF) {
    if (!zero64(sa)) { return nan_of(a, b); }
    if (eb == 0x7FF) {
      if (!zero64(sb)) { return nan_of(a, b); }
      return DEFAULT_NAN;
    }
    return vec2<u32>(0u, (sign << 31u) | 0x7FF00000u);
  }
  if (eb == 0x7FF) {
    if (!zero64(sb)) { return nan_of(a, b); }
    return vec2<u32>(0u, sign << 31u);
  }
  if (eb == 0) {
    if (zero64(sb)) {
      if (ea == 0 && zero64(sa)) { return DEFAULT_NAN; }
      return vec2<u32>(0u, (sign << 31u) | 0x7FF00000u);
    }
    let n = normalize(sb); eb = n.e; sb = n.sig;
  }
  if (ea == 0) {
    if (zero64(sa)) { return vec2<u32>(0u, sign << 31u); }
    let n = normalize(sa); ea = n.e; sa = n.sig;
  }
  var ez = ea - eb + 0x3FE;
  sa = vec2<u32>(sa.x, sa.y | 0x100000u);
  sb = vec2<u32>(sb.x, sb.y | 0x100000u);
  if (lt64(sa, sb)) {
    ez = ez - 1;
    sa = shl64(sa, 1u);
  }
  // 63 bits of the quotient, the first worth 2^62, then whether anything is left.
  var rem = sa;
  var q = vec2<u32>(0u, 0u);
  for (var i = 0u; i < 63u; i = i + 1u) {
    q = shl64(q, 1u);
    if (!lt64(rem, sb)) {
      rem = sub64(rem, sb);
      q.x = q.x | 1u;
    }
    rem = shl64(rem, 1u);
  }
  if (!zero64(rem)) { q.x = q.x | 1u; }
  return round_pack(sign, ez, q);
}

fn f64_neg(a: vec2<u32>) -> vec2<u32> { return vec2<u32>(a.x, a.y ^ 0x80000000u); }
fn f64_abs(a: vec2<u32>) -> vec2<u32> { return vec2<u32>(a.x, a.y & 0x7FFFFFFFu); }

// One shader runs every kernel: it reads the kernel's description (conforma/math.h) and runs
// it item by item, as the Vulkan level's shader does (src/math_gpu.comp). WGSL has no 64-bit
// floats, so each double is its two 32-bit halves (x low, y high) and each operation is the
// binary64 operation of the f64_* functions above, rounded to nearest even: the CPU's digits.
//  - A map: invocation i writes item i.
//  - A sum: invocation w adds one lane of one block of one result, in order from +0.0:
//    result rc = w / (8 * blocks), block b = (w / 8) % blocks, lane w % 8, items
//    b * 4096 + lane, + 8, ... below the end of the block. The CPU joins the lanes.

struct Params {
  shape: u32,      // 0: a map; else a sum
  code_size: u32,
  n: u32,          // items along i
  cols: u32,
  blocks: u32,     // blocks of 4096 items
  first: u32,      // the first work item of this dispatch
  count: u32,      // work items in all
  pad: u32,
}

@group(0) @binding(0) var<storage, read> code: array<u32>;
@group(0) @binding(1) var<storage, read> data: array<vec2<u32>>;
// For input k: tables[2k] is its axis (0 vector, 1 by row, 2 by column) and tables[2k + 1]
// where its items start in data (a vector) or where its table of rows starts in tables.
@group(0) @binding(2) var<storage, read> tables: array<u32>;
@group(0) @binding(3) var<storage, read> scalars: array<vec2<u32>>;
@group(0) @binding(4) var<storage, read_write> results: array<vec2<u32>>;
@group(0) @binding(5) var<uniform> pc: Params;

fn item(r: u32, c: u32, i: u32) -> vec2<u32> {
  var stack: array<vec2<u32>, 64>;
  var sp = 0u;
  var p = 0u;
  loop {
    if (p >= pc.code_size) { break; }
    let op = code[p];
    if (op == 1u) {
      p = p + 1u;
      let k = code[p];
      let axis = tables[2u * k];
      let at = tables[2u * k + 1u];
      var base = at;
      if (axis == 1u) { base = tables[at + r]; } else if (axis == 2u) { base = tables[at + c]; }
      stack[sp] = data[base + i];
      sp = sp + 1u;
    } else if (op == 2u) {
      p = p + 1u;
      stack[sp] = scalars[code[p]];
      sp = sp + 1u;
    } else if (op == 7u) {
      stack[sp - 1u] = f64_neg(stack[sp - 1u]);
    } else if (op == 8u) {
      stack[sp - 1u] = f64_abs(stack[sp - 1u]);
    } else {
      sp = sp - 1u;
      let a = stack[sp - 1u];
      let b = stack[sp];
      var x: vec2<u32>;
      if (op == 3u) {
        x = f64_add(a, b);
      } else if (op == 4u) {
        x = f64_sub(a, b);
      } else if (op == 5u) {
        x = f64_mul(a, b);
      } else {
        x = f64_div(a, b);
      }
      stack[sp - 1u] = x;
    }
    p = p + 1u;
  }
  return stack[0];
}

@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) id: vec3<u32>) {
  let w = pc.first + id.x;
  if (w >= pc.count) { return; }
  if (pc.shape == 0u) {
    results[w] = item(0u, 0u, w);
    return;
  }
  let lane = w % 8u;
  let rest = w / 8u;
  let b = rest % pc.blocks;
  let rc = rest / pc.blocks;
  let r = rc / pc.cols;
  let c = rc % pc.cols;
  let end = min(pc.n, (b + 1u) * 4096u);
  var sum = vec2<u32>(0u, 0u);
  var i = b * 4096u + lane;
  loop {
    if (i >= end) { break; }
    sum = f64_add(sum, item(r, c, i));
    i = i + 8u;
  }
  results[w] = sum;
}
)wgsl";
}

#ifdef __EMSCRIPTEN__

namespace {

/// Whether the loader gave a device, asked once: 0 not asked, 1 being asked, 2 ready, 3 none.
std::atomic<std::uint32_t> state{0};
std::string adapter;

}  // namespace

bool webgpu_ready() {
  std::uint32_t expected = 0;
  if (state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
    char name[256];
    const int size = conforma_webgpu_device(name, static_cast<int>(sizeof name));
    if (size >= 0) adapter.assign(name, static_cast<std::size_t>(size));
    state.store(size >= 0 ? 2 : 3, std::memory_order_release);
  }
  while (state.load(std::memory_order_acquire) == 1) (void)spin_while(state, 1);
  return state.load(std::memory_order_acquire) == 2;
}

std::string webgpu_device() { return webgpu_ready() ? adapter : std::string(); }

bool webgpu_run(const conforma_math_kernel& k, double* out) {
  if (!webgpu_ready()) return false;
  GpuLayout layout;
  if (!gpu_layout(k, layout)) return false;
  if (layout.results == 0) return true;
  std::vector<double> data(static_cast<std::size_t>(layout.items));
  gpu_fill(k, layout, data.data());
  // A map's items are its results: the shader's are read back into `out` itself.
  std::vector<double> lanes(layout.map ? 0 : static_cast<std::size_t>(layout.work));
  double* got = layout.map ? out : lanes.data();
  const int ran = conforma_webgpu_run(layout.code.data(), static_cast<int>(layout.code.size()), data.data(),
                                      static_cast<int>(layout.items), layout.meta.data(), static_cast<int>(layout.meta.size()),
                                      k.scalars, static_cast<int>(k.n_scalars), layout.map ? 0 : 1, static_cast<int>(k.n),
                                      static_cast<int>(layout.map ? 1 : k.cols), static_cast<int>(layout.blocks),
                                      static_cast<int>(layout.work), got);
  if (ran != 1) return false;
  if (!layout.map) gpu_finish(k, layout, got, out);
  return true;
}

#else

// Outside WebAssembly there is no browser: the loader that gives a device is JavaScript.
bool webgpu_ready() { return false; }
std::string webgpu_device() { return std::string(); }
bool webgpu_run(const conforma_math_kernel&, double*) { return false; }

#endif

}  // namespace conforma::math
