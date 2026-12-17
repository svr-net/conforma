# The Conforma language

This is the reference for the prototype in this repository. Every program on this page is
run by `tests/test_engine.cpp` (`docs.the_programs_in_the_reference_run`), so what is
written here is what the implementation does.

- [A program](#a-program)
- [Values and types](#values-and-types)
- [Statements](#statements)
- [Functions and effects](#functions-and-effects)
- [Spaces](#spaces)
- [Actors](#actors)
- [Quantum operations](#quantum-operations)
- [Diagnostics](#diagnostics)
- [Command line](#command-line)

## A program

A program is a list of declarations (`space`, `quantum`, `system`, `actor`, `def`, `gate`,
`defcal`) and statements. Statements at the top level run in order. Comments start with
`//` and run to the end of the line.

```conforma
space Words { dim: 3, model: elliptic }

insert(Words, "north", [0.0, 1.0, 0.0]);
insert(Words, "east", [1.0, 0.0, 0.0]);

let q = point(Words, [0.2, 0.9, 0.1]);
for hit in nearest(Words, q, 2) {
  print(hit.name, round(hit.dist, 3));
}
```

prints

```
north 0.244
east 1.353
```

A run has four stages: the lexer and the parser build the syntax tree; the checker
verifies types, spaces, effects, qubit use and messages; the program is lowered to an
intermediate form in which every search is a route plan and every run of quantum
statements is one scheduled block; the engine executes it on the actor runtime. A program
with a static error does not start.

## Values and types

| Type | Values |
|---|---|
| `Int`, `Float`, `Bool`, `String`, `Unit` | `42`, `0.5`, `true`, `"text"`, the value of a function that returns nothing |
| `Angle` | `90deg`, `1.5rad`; `pi` is a Float, `deg(x)` and `rad(x)` make an angle from a number |
| `Duration` | `50ns`, `20us`, `3ms`, `2s`, and `4dt` (steps of the device clock, see `quantum { dt }`) |
| `Stretch` | a duration the scheduler chooses, see [timing](#timing) |
| `Vec` | `[0.5, 0.5, 0.0]`: a list of numbers |
| `List<T>` | `["a", "b"]`, a list of hits, ... |
| `Point<S>` | a point of the space `S` (a unit vector) |
| `Hit<S>` | one search result: `.name`, `.dist`, `.label`, `.entity` |
| `Route<S>` | the state of a search between stages: `.layer`, `.size`, `.refined` |
| `Qubit`, `QReg<N>` | one qubit, a register of `N` qubits |
| `CBit`, `CReg<N>` | the result of measuring a qubit, a register |
| `Actor<A>` | a reference to an actor of the declared type `A` |
| `Future<T>` | the pending reply of an ask |

A list literal whose items are all numbers is a `Vec`, and its items are `Float`.
`let` infers the type; a type may be written (`let n: Int = 3;`).

```conforma
let quarter = 90deg;
let wait = 1us + 500ns;
print(quarter / 1deg, wait, 10ns / 5ns, int(2us));
print([1, 2, 3], len("abc"), "a" + "b", 7 / 2, 7.0 / 2, 7 % 3);
```

prints

```
90 1.5us 2 2000
[1, 2, 3] 3 ab 3 3.5 1
```

Dividing two angles or two durations gives a number; `int(d)` is a duration in
nanoseconds. `print` writes its arguments separated by one space, numbers with six
significant digits.

Operators, loosest first: `||`, `&&`, `==` `!=`, `<` `<=` `>` `>=`, `~` (conformal
proximity of two points), `..` (a range, in `for`), `+` `-`, `*` `/` `%`, unary `-` `!`,
then calls, `[index]`, `.field`, and the ask `actor ? Message(...)`. `&&` and `||` do
not evaluate their right side when the left side decides.

Built-in functions on plain values: `sqrt sin cos tan asin acos atan exp log abs floor
ceil`, `round(x)` (an Int) and `round(x, decimals)` (a Float), `min max pow`, `int float
str len`, `deg rad`, `dot norm normalize` on vectors, `push(list, item)`,
`assert(condition, message)` and `fail(message)`.

## Statements

```conforma
let fixed = 3;         // cannot be assigned again
var total = 0;         // can
for i in 0 .. 5 {      // 0, 1, 2, 3, 4
  total = total + i;
}
while (total < 20) {
  total = total * 2;
}
if (total == 20) {
  print("twenty");
} else {
  print(total, fixed);
}
for word in ["a", "b"] {
  print(word);
}
```

`if` and `while` take their condition in parentheses. A block opens a scope; a name
declared in it ends with it.

## Functions and effects

```conforma
space Map { dim: 3 }

def halfway(a: Point<Map>, b: Point<Map>) -> Float {
  return dist(a, b) / 2;
}

def closest(q: Point<Map>) -> String with approx_route {
  return nearest(Map, q, 1)[0].name;
}

def coin() -> Int with quantum_stochastic {
  let q = qubit();
  h q;
  return int(measure q);
}

def place(name: String, v: Vec) -> Int with actor_io {
  return insert(Map, name, v);
}

place("x", [1.0, 0.0, 0.0]);
place("y", [0.0, 1.0, 0.0]);
let p = point(Map, [0.9, 0.2, 0.0]);
print(round(halfway(p, lookup(Map, "x")), 3), closest(p), coin() < 2);
```

A function's effects are part of its signature. There are four:

| Effect | What needs it |
|---|---|
| (none: the function is pure) | arithmetic, exact geometry (`dist`, `angle`, `point`), gates, `qubit()`, `print` |
| `approx_route` | anything that reads the conformal field or routes through the index: `~`, `cdist`, `pathdist`, `omega`, `hop`, `refine`, `take`, `nearest`, `within`, `arc` |
| `quantum_stochastic` | a random draw: `measure`, `reset`, `expect`, `prob`, `channel`, `q_angle_sim`, `q_swap_kernel` |
| `actor_io` | messages (`!`, `?`, `await`) and everything owned by an actor: `insert`, `update`, `remove`, `lookup`, `exact`, `embed`, `anchor`, `zoom`, `adapt`, `size`, ... |

A `def` without `with` is pure. A function may only do what its effects allow, including
through the functions it calls; the checker reports the first thing that goes beyond
them (E0401) and says what to add. A handler of an actor has `actor_io` unless it
declares its own list. The top level may do everything.

A function sees its parameters, its own variables, the declared spaces, functions and
actors - not the variables of the top level.

## Spaces

```conforma
space Docs {
  dim: 16,              // coordinates of a point (required)
  model: elliptic,      // elliptic: u and -u are one point; spherical: they differ
  kappa: 1.0,           // curvature; the radius is 1/sqrt(kappa)
  omega0: 1.0,          // the conformal scale where no anchor acts
  M: 8,                 // links per node on the upper layers
  ef_construction: 64,  // beam width while inserting
  ef_search: 32,        // beam width while searching
  seed: 7,              // seed of the index (layer assignment)
  embedding: hash,      // how embed(Docs, text) places a text
}

for title in ["curved space", "actor mailbox", "qubit register"] {
  insert(Docs, title, embed(Docs, title));
}
print(nearest(Docs, embed(Docs, "Qubit Registers"), 1)[0].name, size(Docs), layers(Docs) >= 1);
```

All settings: `dim`, `kappa`, `model`, `omega0`, `M`, `M_max` (links on layer 0),
`ef_construction`, `ef_search`, `alpha` (how strongly a large conformal scale lifts a
point to upper layers), `gamma` and `min_angle_deg` and `prune_mode` (`point` or `edge`)
and `backfill` (neighbour selection), `max_level`, `seed`, `metric` (`midpoint`, `path`,
or a registered plugin), `path_steps`, `embedding` (`hash` or a registered plugin).

### Points and distances

A position is a `Vec` of `dim` coordinates; it is normalised to a unit vector. Where a
function takes a position, a `Vec` or a `Point<S>` may be given. Points of two spaces
never mix (E0301), and a literal of the wrong length is an error (E0308).

```conforma
space S { dim: 3, model: elliptic }

let u = point(S, [1.0, 2.0, 2.0]);
let v = point(S, [-1.0, -2.0, -2.0]);
print(u == v, dist(u, v));                 // antipodes are one point

let a = point(S, [1.0, 0.0, 0.0]);
let b = point(S, [1.0, 1.0, 0.0]);
print(round(dist(a, b), 4), angle(a, b) / 1deg);

let id = anchor(S, a, 2.0, 0.5);           // the field: weight 2, width 0.5, centred on a
print(omega(a), round(omega(b), 4));
print(round(a ~ b, 4), round(dist(a, b), 4));
zoom(S, 2.0);
print(round(a ~ b, 4));
```

prints

```
true 0
0.7854 45
3 1.5824
1.7995 0.7854
3.599
```

- `dist(a, b)` is the geodesic distance, `acos(|<a, b>|) / sqrt(kappa)` in an elliptic
  space (without the absolute value in a spherical one). It is exact and pure.
- `omega(p)` is the conformal scale at `p`: `omega0` plus one Gaussian bump per anchor,
  times the zoom.
- `a ~ b`, also written `cdist(a, b)`, is the conformal distance
  `(omega(a) + omega(b)) / 2 * dist(a, b)`. `pathdist(a, b, steps)` integrates the scale
  along the arc instead. Neither is a metric; see [trade-offs](tradeoffs.md).
- `anchor(S, position, weight, width)` adds a bump and returns its index;
  `set_anchor(S, index, weight, width)` changes it; `zoom(S, factor)` scales the whole
  field; `adapt(S, position, target, rate)` moves the field at a position towards a
  target value and returns the new value.

### Searching

```conforma
space S { dim: 4, M: 6, ef_search: 32, seed: 3 }

for i in 0 .. 200 {
  let t = float(i);
  insert(S, "p" + str(i), [sin(t), cos(t * 1.3), sin(t * 0.7), cos(t * 2.1)]);
}
let q = point(S, [0.3, 0.5, -0.2, 0.7]);

let found = nearest(S, q, 5);                   // approximate
let truth = exact(S, q, 5);                     // the full scan
print(recall(found, truth));

let coarse = hop(S, q, 1);                      // descend to layer 1
let fine = refine(coarse, 32);                  // beam search on layer 0
let staged = take(fine, 5);                     // the best five
print(coarse.layer, fine.refined, staged[0].name == found[0].name);

print(len(within(S, q, 0.3)) <= 200, len(arc(S, q, lookup(S, "p7"), 4, 1)) >= 1);
```

| Call | Result |
|---|---|
| `nearest(S, q, k)` | the `k` nearest by conformal distance, found through the index: approximate |
| `exact(S, q, k)` | the same by scanning every point: exact, and costs a pass over the space |
| `hop(S, q, layer)` | a `Route`: greedy descent from the top layer down to `layer` |
| `refine(route, ef)` | the route continued down to layer 0 with a beam of `ef` |
| `take(route, k)` | the best `k` hits of a route |
| `within(S, q, radius)` | every point found within a conformal radius |
| `arc(S, a, b, steps, k)` | the `k` nearest to each of `steps + 1` points along the arc from `a` to `b`, without repeats |
| `recall(found, truth)` | the share of `truth` that is in `found` |

`nearest(S, q, k)` is `take(refine(hop(S, q, 1), ef_search), k)`. Entities are managed
with `insert(S, name, position)`, `update(S, name, position)`, `remove(S, name)`,
`lookup(S, name)`, `size(S)`, `layers(S)`, `layer(S, name)`; `repair(S)` relinks around
removed entries and `compact(S)` drops them.

### Entities

Every inserted name is also a virtual actor, reached through a hit's `.entity`:

```conforma
space S { dim: 3 }

insert(S, "a", [1.0, 0.0, 0.0]);
let e = nearest(S, [1.0, 0.1, 0.0], 1)[0].entity;
print(is_active(e));                         // nothing has been created yet
e ! Set("colour", "red");
print(await e ? Get("colour"), await e ? Name(), await e ? Touch(), is_active(e));
```

prints

```
false
red a 1 true
```

An entity answers `Vector()`, `Name()`, `Space()`, `Touch()` (how often it was touched),
`Set(key, value)` and `Get(key)`. It is created by its first message, passivated when
idle (`system { entity_idle: 30s }`) and restored with its data by the next message.

## Actors

```conforma
actor Account [idle: 5s] {
  state balance: Int = 0;

  on activate {
    print("  activated", self.key);
  }

  on Deposit(amount: Int) -> Int {
    balance = balance + amount;
    return balance;
  }

  on Withdraw(amount: Int) -> Int {
    assert(amount <= balance, "not enough money");
    balance = balance - amount;
    return balance;
  }
}

actor Teller {
  on Move(source: Actor<Account>, target: Actor<Account>, amount: Int) -> Int {
    let left = await source ? Withdraw(amount);
    target ! Deposit(amount);
    return left;
  }
}

let alice = Account("alice");                // a reference; no actor exists yet
alice ! Deposit(100);                        // tell: send and go on
let left = await Teller("desk") ? Move(alice, Account("bob"), 30);   // ask: wait for the reply
settle();                                    // let every sent message be handled
print(left, await Account("bob") ? Deposit(0));
```

prints

```
  activated alice
  activated bob
70 30
```

- `Name("key")` is a reference to the actor of type `Name` with that key. An actor always
  exists; its object is created by the first message it handles (`on activate` runs
  then) and removed again when it is passivated (`on passivate` runs then). Its `state`
  survives passivation as a snapshot.
- `actor ! Message(args)` sends without waiting. `actor ? Message(args)` gives a
  `Future`; `await` waits for it. An actor handles one message at a time, in the order
  they arrive, and nothing but its own handlers can read or write its state.
- Messages are checked against the handlers of the actor type: an unknown message is
  E0701, wrong arguments are E0702. Qubits cannot be sent (E0703).
- `self` is the running actor (`self.key`, `self.type`).

Options, in brackets after the name: `idle` (passivate after this long without a
message), `on_failure` (`restart`, `stop` or `escalate`), `max_restarts`, `mailbox` (the
most messages that may wait), `pinned` (never passivated), `restore` (whether a restart
starts from the last snapshot), `supervisor`.

### Failure and supervision

A handler fails when it reaches a run-time error (`assert`, `fail`, a wrong index, ...).
The asker, if there is one, gets the error; the actor then follows its policy.

```conforma
actor Office {
  state seen: Int = 0;

  on failure(child, error) {
    seen = seen + 1;
    if (seen > 2) {
      return "stop";
    }
    return "restart";
  }

  on Seen() -> Int {
    return seen;
  }
}

actor Clerk [supervisor: Office("main"), max_restarts: 10] {
  state done: Int = 0;

  on Work(n: Int) -> Int {
    assert(n >= 0, "negative work");
    done = done + n;
    checkpoint();                 // the state a restart returns to
    return done;
  }
}

let clerk = Clerk("c");
print(await clerk ? Work(5));
clerk ! Work(-1);
settle();
print(restarts(clerk), await clerk ? Work(1));
clerk ! Work(-1);
clerk ! Work(-1);
settle();
print(state_of(clerk), await Office("main") ? Seen());
```

prints

```
5
1 6
stopped 3
```

- `restart` (the default): the actor starts again from its last snapshot - the last
  `checkpoint()` or passivation - or from its initial state when there is none. After
  `max_restarts` restarts it is stopped.
- `stop`: the actor is stopped; messages to it are refused.
- `escalate`: the supervisor's `on failure(child, error)` handler decides by returning
  `"restart"`, `"stop"` or `"escalate"`. Naming a `supervisor` implies this policy.

Built-ins about actors: `is_active(a)`, `state_of(a)` (`idle`, `active`, `passive`,
`stopped`), `activations(a)`, `passivations(a)`, `restarts(a)`, `passivate(a)`,
`checkpoint()` (inside a handler), `settle()` (top level: run until no message is left),
`sweep()` (passivate what has been idle long enough; returns how many), `advance(d)`
(move the clock of a deterministic run).

### The system

```conforma
system {
  seed: 42,          // seed of the schedule, the index seeds and the measurements
  threads: 0,        // 0: one thread, replayed exactly by seed; N: a pool of N threads
  ask_timeout: 5s,   // how long an await waits
  entity_idle: 30s,  // idle time after which an entity is passivated
}

print("configured");
```

With `threads: 0` the same seed gives the same run: the same order of messages, the
same index, the same measurement results. See [concurrency](concurrency.md).

## Quantum operations

```conforma
quantum { seed: 5 }

gate bell(a, b) {
  h a;
  cx a, b;
}

let pair = qreg(2);
bell pair[0], pair[1];
print(round(expect("ZZ", pair), 6), round(expect("XX", pair), 6), prob(pair[0]));

let bits = measure pair;         // collapses the pair
print(bits[0] == bits[1]);
reset pair;                      // usable again

let c = qubit();
let t = qubit();
x c;
ctrl @ x c, t;                   // controlled: fires because c is 1
negctrl @ x c, t;                // fires when the control is 0: not here
inv @ s t;                       // the inverse gate
pow(0.5) @ x t;                  // a power of a gate: twice makes one x
pow(0.5) @ x t;
ctrl(2) @ z c, t, pair[0];       // two controls
print(round(prob(t), 6));
```

prints

```
1 1 0.5
true
0
```

- `qubit()` and `qreg(n)` allocate qubits in state 0. They are released at the end of
  their scope, and also when a function, a handler or a top-level chunk ends in an
  error.
- Gates are statements: `h x y z s sdg t tdg id`, `rx(a) ry(a) rz(a) p(a)`, `u(a, b, c)`,
  `cx` (also `cnot`), `cz`, `swap`, `iswap`, `ccx` (also `toffoli`), `gphase(a)`, and the
  gates a program declares with `gate name(parameters, qubits) { ... }`. A gate takes
  single qubits (`r[0]`); `measure`, `reset`, `delay`, `barrier` and `expect` also take a
  whole register.
- Modifiers stand before a gate and combine: `ctrl @`, `ctrl(n) @`, `negctrl @`, `inv @`,
  `pow(k) @`. The controls are the first operands.
- `measure q` gives a `CBit` (compare it with `0` or `1`, or use `int(...)`), `measure r`
  a `CReg`. The result can steer what happens next (`if (bit == 1) { x t; }`).
- `prob(q)` is the probability of reading 1; `expect("ZZ", r)` is the expectation value
  of a Pauli string. Both are read from the simulated state, so they are exact numbers
  (of a noisy state, when noise is configured).

### Qubits are affine

A qubit is a resource with one owner; the checker follows each one:

- after `measure` a qubit must be `reset` before a gate touches it again (E0501);
- `let b = a;` moves the qubit: `a` no longer names it (E0502);
- one qubit cannot be two operands of the same gate (E0503);
- a function that takes a qubit borrows it and must leave it usable: it cannot return
  with the parameter measured (E0504);
- a qubit measured on one branch of an `if`, or in an earlier pass of a loop, counts as
  "maybe measured" afterwards (E0505);
- a qubit cannot be put in a list or printed (E0506), nor sent in a message (E0703).

Indices the checker cannot follow (`r[i]` with a computed `i`) are checked when the
program runs, with the same rules.

### Timing

```conforma
defcal h [duration: 30ns];

let q = qubit();
let p = qubit();
print(durationof({ h q; }), durationof({ h q; cx q, p; }));

let pad: Stretch;
box [duration: 400ns] {
  delay[pad] q;
  h q;
  delay[pad] q;
}
delay[100ns] q;
barrier q, p;
print("scheduled");
```

prints

```
30ns 330ns
scheduled
```

Each run of quantum statements is scheduled as soon as possible per qubit. Durations
come from the timing model (50 ns for a one-qubit gate, 300 ns for two qubits, 600 ns
for three, 1 us for measure and reset) unless a `defcal` gives a gate its own.
`delay[d] q;` idles a qubit, `barrier` aligns its operands, `box [duration: d] { }`
fixes the length of a block - a `Stretch` delay in it takes up the slack, and a box
that is too short for its content is an error. `durationof({ ... })` gives the length
of a block without running it.

### Noise

```conforma
quantum {
  backend: density,       // noise needs the density-matrix backend
  seed: 9,
  depolarizing: 0.01,     // after every gate, per qubit
  readout_p01: 0.02,      // a 0 read as 1
  readout_p10: 0.03,      // a 1 read as 0
  t1: 50us,               // relaxation while a qubit idles
  t2: 70us,               // dephasing while a qubit idles
}

let r = qreg(2);
h r[0];
cx r[0], r[1];
print(expect("ZZ", r) < 1.0);
delay[20us] r;
channel amplitude_damping(0.1) r[0];
print(expect("ZZ", r) < 0.9);
```

`channel name(p) q;` applies one of the channels `depolarizing`, `amplitude_damping` and
`phase_damping` with strength `p`. The statevector backend (the default) holds pure
states only, so it refuses them instead of ignoring them: a `channel` statement is
E0604 at check time, and noise settings stop the program when it starts.
A `defcal` can also give one gate its own noise:
`defcal cx(a, b) [duration: 220ns, depolarizing: 0.02];`.

### Quantum kernels

```conforma
space S { dim: 4 }
quantum { seed: 3, shots: 2000 }

let u = point(S, [0.5, 0.1, 0.8, 0.2]);
let v = point(S, [0.6, 0.0, 0.7, 0.3]);
let estimate = q_swap_kernel(u, v, S);
print(abs(estimate - cos(dist(u, v)) * cos(dist(u, v))) < 0.1);
```

`q_swap_kernel(u, v, S)` encodes two points as quantum states and estimates their
overlap `|<u|v>|^2` with a swap test; in an elliptic space that is `cos^2` of their
geodesic distance, so `u` and `-u` have kernel 1. `q_angle_sim(a, b)` does the same for
two registers of equal size. With `shots: 0` (the default) the value is the exact
probability; with `shots: N` it is an estimate from `N` runs.

## Diagnostics

Every problem is reported with a code, the place, and usually a hint:

```
space_mix.conforma:14:26: error[E0301]: the position is a point of the space `Images`, but the operation works in `Words`
 14 | insert(Words, "picture", i);
    |                          ^
    = hint: values of two spaces never mix; convert explicitly with point(Words, ...) from coordinates
```

`conforma check --json` prints one JSON object per diagnostic (`severity`, `code`,
`message`, `file`, `line`, `col`, `len`, `hint`).

| Codes | Meaning |
|---|---|
| E0101 - E0104 | characters, numbers and strings the lexer cannot read |
| E0201 - E0210 | syntax: a missing token, a reserved word, an unclosed block, a missing type or expression |
| E0300, E0302 - E0305, E0307, E0309 | names, types, arity, fields, redeclaration, assignment to `let`, `return` |
| E0301, E0308 | a value of another space; the wrong number of coordinates |
| E0306 | a setting that does not exist or has a wrong value |
| E0401 | an effect that the signature does not declare |
| E0501 - E0506 | qubit use: measured and not reset, moved, used twice, not handed back, maybe measured, put in a list |
| E0601 - E0606 | gates, their operands, boxes and stretches, channels and backends, register indices, observables |
| E0701 - E0705 | messages: unknown actor type or message, wrong arguments, a qubit in a message, state types, misplaced `await`/`settle`/`checkpoint` |
| E0900 | an error while the program runs, with the line it happened on |

## Command line

```
conforma run <file> [--seed N] [--threads N]    run a program
conforma check <file> [--json]                  report problems; nothing runs
conforma fmt <file> [--write | --check]         the canonical form
conforma explain <file> [--ir] [--json]         run and print the trace
conforma export-qasm <file> [-o out.qasm]       run and write the executed circuit as OpenQASM 3
conforma repl [--seed N]                        one statement or declaration at a time
conforma bench [--n N] [--dim D] [--queries Q] [--k K] [--seed N]
```

`explain` prints, in order, every route (the plan, each layer with its hops and distance
evaluations, the result and whether it is approximate), every quantum block as it was
scheduled, every actor's activation, passivation and failure, every message and every
printed line. `explain --ir` prints the lowered program first. The exit status is 0 on
success, 1 when the program has errors, 2 for a wrong command line.

In the `repl`, each statement or declaration is checked and run on its own, and sees
everything before it. One that has a static error changes nothing. One that fails while
running declares no variables and gives back its qubits; what it had already done to
spaces and actors, and assignments to earlier variables, stay.
