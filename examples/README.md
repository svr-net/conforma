# Examples

Each program has its output next to it (`name.expected`). `docker build --target test`
runs every one of them twice - inside the test suite and through the `conforma` binary -
and compares.

| Program | Shows |
|---|---|
| `tour.conforma` | the program of the README: a space, an actor and a quantum kernel |
| `semantic_search.conforma` | an elliptic space of titled documents: antipodal equivalence, `nearest` against the staged `hop` / `refine` / `take` and against `exact`, an anchor and zoom changing conformal distance while the geodesic stays, radius and arc queries, an entity as a virtual actor |
| `actors.conforma` | lazy activation, tell and ask, a transfer between two accounts, idle passivation and reactivation from a snapshot, a supervisor that restarts a failing clerk twice and then stops it |
| `quantum.conforma` | declared gates, calibrated durations, a Bell pair, `ctrl @` / `negctrl @` / `inv @` / `pow(k) @`, teleportation with mid-circuit measurement and classical branching, `durationof`, a box with a stretch |
| `hybrid_kernel.conforma` | search hits re-ranked by a swap-test kernel sampled with 4,000 shots, next to the exact value |
| `noise.conforma` | the density-matrix backend: gate depolarizing, idle decay, damping channels, readout errors |
| `effects.conforma` | one function per effect, and a handler that narrows its effects |

`errors/` holds programs the checker rejects, each with the diagnostics it must report:

| Program | Rejected for |
|---|---|
| `errors/space_mix.conforma` | points of two spaces used together; a position with the wrong number of coordinates |
| `errors/effect_leak.conforma` | a pure function that routes, a routing function that measures, a handler that sends without `actor_io` |
| `errors/qubit_reuse.conforma` | a gate on a measured qubit, a moved qubit, the same qubit twice in one gate, a qubit measured on one branch only |

Try them:

    conforma run examples/tour.conforma
    conforma explain examples/semantic_search.conforma
    conforma check examples/errors/qubit_reuse.conforma
    conforma export-qasm examples/quantum.conforma
