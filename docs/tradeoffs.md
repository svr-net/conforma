# Trade-offs: what is exact, what is approximate, what is random

Conforma puts three kinds of answer side by side. The language marks which kind a
function can return (its effects); this page says what each kind does and does not
promise. The numbers were measured by `docker build --target bench` and
`--target test` on this repository; they are not guarantees.

| Kind | Examples | Effect | What you get |
|---|---|---|---|
| exact | `dist`, `angle`, `point`, `exact`, arithmetic | none (`exact` needs `actor_io` because it reads a space) | the same value every time |
| approximate | `nearest`, `hop`, `refine`, `take`, `within`, `arc`, `~`, `omega` | `approx_route` | depends on the conformal field and on the index; a search can miss true neighbours |
| random | `measure`, `reset`, `channel`, kernels with `shots` | `quantum_stochastic` | a draw; repeatable only through the seed |

## The conformal distance is not a metric

The geodesic distance `dist(u, v)` of a space is a metric. The conformal distance

    u ~ v  =  (omega(u) + omega(v)) / 2 * dist(u, v)

is not. It is symmetric, and zero for equal points, but the triangle inequality fails
whenever the scale is larger at the two ends than on the way between them.
`tests/test_geometry.cpp` builds such a case and prints it:

    d_EC(u,v)=3.000000  d_EC(u,m)+d_EC(m,v)=2.000007  Omega(u)=3.000000 Omega(m)=1.000015 Omega(v)=3.000000

Going through `m` is a third shorter than going straight. What follows from that:

- The index does not need a metric to work - it follows links towards smaller values -
  but nothing that is proved for metric spaces carries over. Recall is measured, never
  assumed.
- "Nearest" means nearest by this value. With a strong anchor, a point inside the
  anchor's region can rank behind one outside it that is further away along the surface.
  That is the purpose of the field (it stretches the regions it marks), and it is why
  `~` carries the `approx_route` effect while `dist` is pure.
- `pathdist(u, v, steps)` integrates the scale along the arc from `u` to `v` instead of
  averaging its two ends. It is the length of one particular path, so it is an upper
  bound on the true conformal geodesic distance and not a metric either. A space uses it
  for routing with `metric: path`.

Changing the field (`anchor`, `set_anchor`, `zoom`, `adapt`) changes every conformal
distance at once. It does not move anything in the index: the links and layer levels of
points inserted earlier were chosen under the old field. Searches stay correct in the
sense above - they rank by the current field - but recall after a large change has not
been measured.

## Elliptic spaces identify opposite points

With `model: elliptic` a point and its antipode are the same point: `u == -u`,
`dist(u, -u)` is 0, no two points are further apart than a quarter of a great circle
(`pi / 2` divided by `sqrt(kappa)`), and a search for `u` and for `-u` gives the same
hits. With `model: spherical` they are opposite points at distance `pi / sqrt(kappa)`.
Use elliptic when a direction and its negation mean the same thing (axes, unsigned
features, quantum states up to sign) and spherical when they do not.

Small angles are computed from the chord rather than from `acos`, which loses half of
its digits next to 1; a point is therefore at distance exactly 0 from itself.

## The index is approximate

`nearest`, `within` and `arc` go through EC-HNSW, a layered graph. A search visits a
small part of the space and can miss a true neighbour. `exact` scans every point and is
the reference; `recall(found, truth)` compares the two.

Measured by the bench target (g++ Release, scalar kernel, one thread; 20,000 points in 32
dimensions around 32 clusters, 4 anchors, `M: 16`, `ef_construction: 200`,
`ef_search: 64`, 500 queries, k = 10):

| Space | recall@10 | node expansions per query | distance evaluations per query | time per query | exact scan per query | build |
|---|---|---|---|---|---|---|
| elliptic | 0.9324 | 71.84 | 1,824.3 | 329.4 us (95th percentile 425.7 us) | 2,289 us | 24.03 s |
| spherical | 0.9624 | 71.28 | 1,705.8 | 354.5 us (95th percentile 459.1 us) | 2,510 us | 21.8 s |

So about 7 of every 100 true neighbours were missed in the elliptic space at these
settings, for a search 6.9 times faster than the scan. The test suite's smaller cases
(2,000 points in 16 dimensions) measured recall@10 of 1.0000 (elliptic) and 0.9990
(spherical). Through the language and the actors, 200 queries on 3,000 points in 16
dimensions measured recall@10 of 1.

Recall, node expansions and distance evaluations are the same in every run with the same
seed. The times are not: an earlier run of the same benchmark on the same machine
measured 286.2 us per query (elliptic) and 276.5 us (spherical), so differences of a few
tens of microseconds between the two rows are not a property of the spaces.

The knobs: a larger `ef_search` or `M` raises recall and cost; `ef_construction` raises
build time and the quality of the links. Latency through the language is higher than
the numbers above, because every search is several messages between actors; that
overhead has not been measured separately.

Level assignment draws random numbers, so two indexes over the same points with
different `seed`s differ, and so can their answers. With the same seed and the same
order of insertions the index is identical.

## Quantum results are draws

`measure` collapses the state and returns one outcome. Everything that depends on it is
random, and marked `quantum_stochastic`. Repeatability comes from seeds only: the same
`system { seed }` (or `quantum { seed }`) and the same program give the same outcomes in
replay mode.

- `prob` and `expect` read the simulated state, so they return exact numbers without
  disturbing it. A real device could only estimate them.
- `q_swap_kernel` and `q_angle_sim` return the exact overlap with `shots: 0`. With
  `shots: N` they estimate it from `N` simulated runs of the swap test. The ancilla
  probability `p` then has the standard error `sqrt(p (1 - p) / N)`, and the kernel,
  being `2p - 1`, twice that: about 0.016 at 4,000 shots near `p = 0.5`. In
  `examples/hybrid_kernel.conforma` the four sampled kernels differ from the exact
  values by 0.01 or less as printed (two decimals).
- A measured qubit must be reset before it is used again; the checker enforces it where
  it can see it and the machine where it cannot.

### The simulators

The statevector backend stores `2^n` complex numbers and the density-matrix backend
`4^n`, so `max_qubits` is capped at 24 and noise - which needs the density matrix -
is practical only for small registers. A swap-test kernel between two vectors of
dimension `d` uses `2 * ceil(log2 d) + 1` qubits.

Measured gate rates (layers of `h`, `ry` and a chain of `cx`): the statevector backend
ran 60,982 gates per second on 12 qubits, 3,838 on 16 and 211 on 20; the
density-matrix backend 41,831 on 6 qubits, 2,517 on 8 and 100 on 10. One exact
swap-test kernel took 31.0 us for vectors of dimension 8, 622.9 us for 32 and
20,846.5 us for 128.

### The noise model is simple

`depolarizing` after each gate, relaxation (`t1`) and dephasing (`t2`) while a qubit
idles, and readout confusion (`readout_p01`, `readout_p10`), plus explicit `channel`
statements and per-gate calibrations. It shows how noise lowers correlations (in
`examples/noise.conforma` a Bell pair's ZZ correlation drops from 1 to 0.9474 with 2%
depolarizing per gate, and to 0.5033 after 20 us of idling) but it is not a model of
any device: there is no crosstalk, no leakage and no time-correlated noise.

### Timing is nominal

Durations come from a fixed table (50 ns, 300 ns and 600 ns for gates on one, two and
three qubits, 1 us for measure and reset) or from `defcal`. They determine the schedule,
`durationof`, boxes, and how long idle noise acts. No pulse is simulated.

## The hash embedding is not a language model

`embedding: hash` places a text by hashing its letter trigrams into the coordinates. It
is deterministic and needs no data. Texts that share spelling land near each other
("qubit register" and "Qubit Registers"); texts that share only meaning do not. For
anything else, register an embedding plugin (`include/conforma/interop.hpp`).

## Determinism

With `threads: 0` a run is a function of the program and the seed: the schedule of
actors, the index and every measurement are derived from it. With a thread pool the
order in which independent senders are served can differ from run to run; see
[concurrency](concurrency.md).
