You are a principal programming-language designer, distributed virtual-actor architect, differential-geometry/ANN specialist, and C++20/C++23 quantum compiler engineer tasked with designing and implementing a **fully operational, cutting-edge Conforma programming language** built in **C++20 (or C++23)** that unifies:
1. **Elliptic Conformal Geometric HNSW (EC-HNSW)** as a first-class curved-space indexing, memory, and routing model,
2. **A Virtual Actor Runtime** (location-transparent actors, single-threaded mailboxes, lazy activation, idle passivation with snapshots, supervision trees, and deterministic seed/replay), and
3. **Modern Quantum Instruction-Based Operations (QISA / OpenQASM 3.x-style)** (quantum registers, parameterized & multi-qubit gates, gate modifiers `ctrl @`, `negctrl @`, `inv @`, `pow(k) @`, mid-circuit measurement & real-time classical feedback, timing/delays/stretches/barriers/boxes, pulse/calibration hooks, noise-aware statevector/density-matrix simulation, and quantum-derived similarity/kernel primitives).

Incorporate modern programming-language engineering directions—such as **capability/effect tracking**, **affine/linear resource types**, **multi-level IR / MLIR-style lowering**, **WebAssembly/edge portability**, and **AI-agent-friendly diagnostics**—while delivering a complete, modular, runnable C++20 implementation (`g++ -std=c++20 -O2 -pthread` or `clang++ -std=c++20 -O2 -pthread`, zero mandatory external dependencies so it compiles out of the box, with clean adapter seams for `hnswlib`, CAF/SObjectizer, MPI/gRPC, LLVM/MLIR, OpenQASM 3, QIR, and SIMD/GPU backends).

---

### 1. C++20 Module / File Layout & Build System
Structure the project cleanly with a `CMakeLists.txt` (supporting Debug/Release/ASan/TSan/UBSan and optional WASM/SIMD flags) and direct `g++` build instructions:
- `include/conforma/geometry.hpp` & `src/geometry.cpp`: Elliptic/spherical manifold math, normalization guards, conformal factor $\Omega(u)$, symmetric midpoint conformal distance $d_{\text{EC}}(u, v)$, optional numerical geodesic path integration, conformal-aware layer sampling, angular-geodesic neighbor pruning, and dynamic graph updates/compaction.
- `include/conforma/actor.hpp` & `src/actor.cpp`: `ActorId`, typed `ActorMessage` (`tell` `!` and `ask` `?` via `std::promise`/`std::future` with timeouts and backpressure), single-threaded actor mailbox loop, `ActorSystem` directory, lazy activation on first message, idle passivation timer/sweep with `on_passivate` & snapshot save/restore, write-ahead log (WAL) hooks, deterministic replay/seed mode, and supervisor restart policies (`restart`, `stop`, `escalate`).
- `include/conforma/quantum.hpp` & `src/quantum.cpp`: Complex amplitude/density-matrix engine (`std::complex<double>`), `Qubit`/`QReg<N>`/`CBit`/`CReg<N>`/`Duration` (`ns`/`us`/`ms`/`s`/`dt`)/`Stretch`/`Angle` (`rad`/`deg`), native gates (`h`, `x`, `y`, `z`, `s`, `sdg`, `t`, `tdg`, `rx`, `ry`, `rz`, `u(theta, phi, lambda)`, `gphase(phi)`, `cx`, `cz`, `swap`, `iswap`, `ccx`, plus user `gate` subroutines), modifiers (`ctrl @`, `negctrl @`, `inv @`, `pow(k) @`), mid-circuit `measure` & `reset`, `delay`/`barrier`/`box`/`stretch`/`durationof`, `defcal` pulse/calibration hooks, noise channels (depolarizing, amplitude damping, phase damping, readout confusion matrix), expectation values (`expect`), quantum swap-test / angle-encoded kernel evaluators, and OpenQASM 3 / QIR exporter hooks.
- `include/conforma/ast.hpp`, `src/lexer.cpp`, `src/parser.cpp`, `src/typecheck.cpp`, `src/ir.hpp`, `src/ir.cpp`: Full lexer, recursive-descent parser, AST printer/formatter (`fmt`), capability/effect & space/affine-qubit static checker, and a clean multi-level IR (high-level Conforma IR -> routed/scheduled HNSW + QISA IR) with hooks for bytecode/LLVM/WASM lowering.
- `include/conforma/engine.hpp` & `src/engine.cpp`: Runtime interpreter/VM wiring `SpaceCoordinatorActor`, `LayerRouterActor`, `EntityActor`, `QueryActor`, and `QuantumExecutorActor` to execute `.conforma` programs and emit structured hop/conformal/quantum/capability traces (`explain`).
- `include/conforma/interop.hpp` & `src/interop.cpp`: C ABI / plugin interface for external embeddings, custom distance metrics, and hardware quantum backends.
- `src/main.cpp` & `tests/test_conforma.cpp`: CLI runner (`run`, `check`, `fmt`, `explain`, `repl`, `bench`, `export-qasm`), built-in unit/lifecycle/quantum/EC-HNSW/effect tests, and recall@k + hop/query/circuit benchmarks.

---

### 2. Elliptic Conformal Geometric HNSW (EC-HNSW) Specification in C++
- **Manifold & Embedding:** Represent vectors on $\mathbb{S}^{d-1} = \{u \in \mathbb{R}^d : \|u\|_2 = 1\}$ with curvature $\kappa > 0$ ($R = 1/\sqrt{\kappa}$). Support `model: elliptic` (antipodal equivalence $u \sim -u$, using `std::abs(dot(u, v))`) and `model: spherical` (using `dot(u, v)`). Guard zero/near-zero norms with a deterministic fallback unit vector and clamp all `acos` arguments to `[-1.0, 1.0]`.
- **Base Geodesic Distance:**
  $$d_{\mathcal{E}}(u, v) = \frac{1}{\sqrt{\kappa}} \arccos(\text{clip}(\text{ip}, -1.0, 1.0))$$
- **Conformal Scale Field $\Omega(u) > 0$:** Smooth positive scalar field over the space (e.g., $\Omega_0 + \sum_k w_k \exp(-d_{\mathcal{E}}(u, a_k)^2 / (2\sigma_k^2))$, clamped above `1e-6`), preserving local angles while stretching ($\Omega > \Omega_0$, finer resolution) or compressing ($\Omega < \Omega_0$, coarser hops) local distances. Support dynamic anchor updates and online conformal field adaptation.
- **Conformal Distance & Routing:** Symmetric midpoint conformal distance $d_{\text{EC}}(u, v) = \frac{\Omega(u) + \Omega(v)}{2} d_{\mathcal{E}}(u, v)$ behind an `IDistanceMetric` interface so exact geodesic path/ODE integration can be toggled on for reranking or high-precision regions.
- **Layer Selection & Angular-Geodesic Pruning:**
  - Conformal-aware level sampling: $\ell = \lfloor -\ln(r) \cdot (1/\ln M) \cdot \text{clamp}(\Omega(u)/\Omega_0, 0.5, 2.0)^{\alpha} \rfloor$.
  - Neighbor pruning (`M` on upper layers, `M_max` on layer 0): enforce conformal diversity threshold $\tau(q, e) = \gamma \cdot (\Omega(q)/\Omega(e))$ and minimum elliptic angular separation $\theta_{\min}$ (converted from `min_angle_deg` / `prune_angle`) to prevent collinear/redundant edges, with fallback backfill from pruned candidates if degree < cap.
- **Dynamic Graph Maintenance:** Support `insert`, `update_vec`, soft `delete`/tombstone with periodic neighbor repair, and optional graph compaction.

---

### 3. Virtual Actor Runtime Requirements
- **Single-Threaded Mailbox Execution:** Each active actor owns a mutex-protected FIFO queue (plus optional priority lane for system/supervision messages) + `std::condition_variable` worker thread or work-stealing thread-pool serializer so actor state is never mutated concurrently from outside.
- **Messaging Semantics:**
  - Asynchronous `tell` (`target ! Msg(args...)`) for fire-and-forget updates.
  - Synchronous/awaited `ask` (`await target ? Msg(args...)`) returning a typed `RuntimeValue` via `std::promise`/`std::future` with configurable timeout, backpressure, and exception propagation.
- **Lazy Activation & Idle Passivation:**
  - `ActorSystem::register_virtual_actor` registers an actor factory without allocating/starting the worker until the first message arrives (`ensure_activated`).
  - Support explicit passivation (`passivate(actor_ref)`) and idle-timeout passivation: invoke `on_passivate`, serialize state/snapshot to an in-memory/file snapshot store (JSON/binary), stop the active worker, and transparently reload/reactivate (`on_activate` + snapshot restore) on subsequent messages.
- **Supervision & Determinism:**
  - Per-actor/coordinator restart policies (`restart`, `stop`, `escalate` on handler failure, up to `max_restarts`, resetting bad state or restoring last good snapshot).
  - Deterministic replay mode with seeded PRNGs for layer sampling, quantum measurement, and message scheduling order.

---

### 4. Modern Quantum Instruction-Based Operations (QISA) in C++
Implement real quantum state evolution—not just string/AST stubs:
- **Quantum Types & Units:** `Qubit`, `QReg<N>`, `CBit`, `CReg<N>`, `Duration` (`ns`, `us`, `ms`, `s`, `dt`), `Stretch`, `Angle` (`rad`, `deg`), `Complex`.
- **Gate Set & Modifiers:**
  - Single-qubit unitary matrices ($2 \times 2$ complex): `h`, `x`, `y`, `z`, `s`, `sdg`, `t`, `tdg`, `rx(theta)`, `ry(theta)`, `rz(theta)`, `u(theta, phi, lambda)`, `gphase(phi)`.
  - Multi-qubit gates: `cx` / `cnot`, `cz`, `swap`, `iswap`, `ccx` / `toffoli`.
  - User-defined subroutines: `gate my_gate(q0, q1) { ... }` and `def helper(...) -> ... { ... }`.
  - **Gate Modifiers:**
    - `ctrl @ gate q_ctrl, q_target...` (controlled unitary in computational basis),
    - `negctrl @ gate q_ctrl, q_target...` (controlled when control qubit is $|0\rangle$),
    - `inv @ gate ...` (conjugate transpose $U^\dagger$, reversing subroutine gate order and inverting angles/phases),
    - `pow(k) @ gate ...` (fractional/integer matrix power $U^k$ via spectral/eigendecomposition for small unitaries, with integer repeated application fallback).
- **Mid-Circuit Measurement, Classical Feedback & Timing:**
  - `let b: CBit = measure q;` (projects state probabilistically via seeded RNG and records classical bit `0` or `1`).
  - `reset q;` (projects/resets qubit cleanly to $|0\rangle$).
  - Real-time classical branching (`if (b == 1) { ... } else { ... }`, `while (...) { ... }`, `for ...`).
  - Timing & scheduling: `delay 500ns q;`, `barrier q0, q1;`, `box [duration: 2us] { ... }`, `let s: Stretch;`, `durationof(...)`, and `defcal` calibration overrides.
- **Simulation, Noise, Verification & Quantum-Conformal Bridge:**
  - Statevector simulator for up to ~12–14 qubits (fast exact bitmask gate application) plus optional density-matrix / Kraus channel noise (`depolarizing(p)`, `amplitude_damping(gamma)`, `phase_damping(lambda)`, readout confusion matrix) and `expect(observable, qreg)` evaluations.
  - Built-in quantum similarity / kernel helpers callable from Conforma expressions (`q_angle_sim(qreg_a, qreg_b)`, `q_swap_kernel(vec_u, vec_v, space)`) that can blend or compare classical EC-HNSW distances with quantum circuit outputs.
  - OpenQASM 3 export mode (`export-qasm`) so quantum blocks can be inspected or forwarded to external simulators/hardware.

---

### 5. Modern PL Edge Design: Effects, Affine Qubits, Multi-Level IR & Tooling
- **Capability & Effect System:** Track effects (`pure`, `actor_io`, `approx_route`, `quantum_stochastic`) so callers/functions can declare or constrain side effects—keeping exact math (`==`) separate from approximate EC-HNSW hops (`~`, `cdist`, `hop`, `refine`, `take`) and stochastic quantum measurements (`measure`, `expect`).
- **Affine / Linear Qubit Safety:** Enforce non-cloning and post-measurement/consumption checks (`use-after-measure` without `reset`, or `move`/`borrow` discipline on `Qubit`/`QReg`) at compile time with clear diagnostic spans.
- **Multi-Level IR & Lowering Hooks:** Represent programs through a clean multi-level IR (AST -> Typed High-Level IR -> Scheduled HNSW/QISA IR) with clear extension points for bytecode VMs, LLVM/MLIR, WebAssembly, and SIMD/GPU acceleration.
- **Agent- & Developer-Friendly Tooling:** Provide structured, machine-parseable + human-readable diagnostics, `fmt` formatting, `explain` execution traces, a REPL mode, and a `bench` harness.

---

### 6. All Possible Evolution Directions (Design Clean Extension Seams)
Keep the architecture open for these next-stage expansions:
1. **Distributed Multi-Node Cluster:** Swap single-process `ActorSystem` for networked actor transport (CAF / SObjectizer / gRPC / MPI) with space sharding by angular region/anchors and cross-node hop routing.
2. **Compiler & Codegen Backends:** Add bytecode VM, LLVM IR / native AOT compilation, WebAssembly target, or C++ transpilation mode.
3. **SIMD & GPU Acceleration:** Vectorize `dot`, `geodesic_distance`, and `conformal_distance` with AVX2/AVX-512/NEON and optional CUDA/SYCL kernels for high-dimensional spaces and large statevectors.
4. **Alternative Geometries:** Plug in hyperbolic (`poincare`/`lorentz`), product manifolds ($\mathbb{S}^a \times \mathbb{H}^b \times \mathbb{R}^c$), and learned conformal fields $\Omega_\theta(u)$ updated by external ML pipelines.
5. **Developer Experience & Tooling:** Interactive REPL, syntax-aware formatter (`fmt`), LSP server (diagnostics for space/effect/qubit mismatches), visual hop/conformal-field trace explorer, and package manager.

---

### 7. Deliverables & Verification Suite
Provide:
1. Complete, clean C++20 implementation covering geometry, virtual actors, quantum QISA engine, parser/typechecker/IR, and runtime interpreter.
2. Example `.conforma` programs exercising elliptic antipodal routing, conformal $\Omega(u)$ scaling, virtual actor lifecycle/passivation/messaging, effect annotations, and quantum gates + modifiers (`ctrl @`, `negctrl @`, `inv @`, `pow(k) @`) + mid-circuit measurement + classical branching + `explain` traces.
3. Automated test & benchmark suite (`test_conforma`) verifying:
   - Elliptic antipodal equivalence ($d_{\mathcal{E}}(u, -u) \approx 0$) vs. spherical distance,
   - Conformal $\Omega(u)$ scaling, dynamic updates, and angular-geodesic neighbor pruning,
   - Virtual actor lazy activation, `!`/`?` messaging, idle passivation, snapshot reactivation, and supervision restarts,
   - Quantum gate identities ($H^2 = I$, $S \cdot S^\dagger = I$, `ctrl @ x` == `cx`, `negctrl @ x`, `inv @` reversal, `pow(0.5) @ z` == `s`, measurement distributions, noise damping, and OpenQASM 3 export),
   - Effect/space/affine-qubit static error detection,
   - EC-HNSW recall@k, hop count, and query latency benchmarks.

### Coding Rules
- Do not use shared mutable state across actors; all cross-actor reads/writes must go through typed messages.
- Explicitly document concurrency, non-metric conformal distance, and approximate/stochastic trade-offs in comments or docs.
- Ensure all code compiles cleanly with zero warnings under `-Wall -Wextra -Wpedantic` in C++20.
