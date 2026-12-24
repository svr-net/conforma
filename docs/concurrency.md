# Concurrency

How the runtime and the engine run things at the same time, what each part owns, and
what a program can and cannot rely on.

## The rule

No mutable state is shared between actors. Every piece of state has exactly one owner,
is read and written only inside that owner's handlers, and is reached from anywhere else
by a message (`tell` or `ask`). An actor handles one message at a time.

| State | Owner |
|---|---|
| a space's conformal field, its name directory, its embedding | `SpaceCoordinator/<space>` |
| a space's EC-HNSW index (vectors, links, levels) | `LayerRouter/<space>` |
| an entity's data and touch count | `Entity/<space>/<name>` |
| the quantum machine: state vector or density matrix, clock, calibrations, recorded instructions | `QuantumExecutor/main` |
| a declared actor's `state` variables | that actor (`<Type>/<key>`) |
| printed lines, the trace | `Console/main`, `Trace/main` |
| the top level's variables | the thread that calls `Engine::run` |

The lowered program (functions, handlers, route plans, gate definitions) is written while
a chunk is loaded and only read afterwards. Messages carry values, or immutable payloads
behind `shared_ptr<const T>`; a qubit cannot be put in a message (E0703), because the
machine that holds it belongs to the executor.

The classes underneath (`EcHnsw`, `ConformalField`, `QuantumMachine`, the simulators) are
not thread-safe and do not need to be: each instance lives inside one actor.

## Two ways to run

**Replay (`threads: 0`, the default).** There are no threads. Messages are handled by
whoever waits - `await`, `settle()`, the end of the program - one message per step, and
the actor that runs next is chosen by a generator seeded from `system { seed }`. The same
seed gives the same interleaving, the same index and the same measurement results, so a
run can be repeated exactly. Time does not pass by itself: `advance(d)` moves the clock
that idle passivation reads.

**Pool (`threads: N`, or `threads: all` for a thread for each processor of the machine).**
`N` worker threads run actors. An actor with waiting messages is
scheduled at most once (an atomic flag), so it runs on one thread at a time; that is the
whole of its mutual exclusion. Which of two independent senders is served first is not
reproducible. What one client does in sequence still is: `tests/cli.sh` runs an example
with `--threads 2` and compares its output with the replay run.

## No locks, no blocking

The library holds no mutex, no condition variable and no `std::promise` / `std::future`,
and no thread blocks: none sleeps in the kernel (no futex, no timed sleep) and none joins
another. Threads coordinate through atomics alone: a thing is claimed by compare-exchange,
and a thread that waits spins on a 32-bit word until another thread changes it.

| Shared thing | How it is shared |
|---|---|
| an actor's mailbox | many producers push by compare-exchange; the one consumer takes the whole list |
| the pool's run queue | a bounded ring for many producers and many consumers, a sequence number per slot |
| the actor directory | a hash trie that only grows (64 ways per level): a lookup reads atomics, a new actor is one compare-exchange on an empty slot, two hashes that meet in a slot move one level down by one more |
| the registered actor types, the plugin registry | lists that only grow at their head by compare-exchange; of two registrations of one name at the same moment the first entry in the list has the name and the other is refused |
| the reply of an `ask` (`Reply`) | one state word: empty, being written, value, error, taken. The first answer wins by compare-exchange; `get` takes by exchange |
| the in-memory write-ahead log, the list of root failures | lists that only grow at their head by compare-exchange |
| the file write-ahead log | a file opened once with `O_APPEND`; a record is one `write`, which the operating system places whole at the end |
| the in-memory snapshot store | the same kind of trie, one slot per actor; the slot's pointer to the bytes is swapped under a spin word |
| idle workers, `run_until_idle`, a thread waiting for a reply, the idle sweep | spin on a word (`Signal`, or the reply's own state word), or on the clock |
| a parallel loop (`par_collect`, `par_fold`, `par_for`) | one of 64 places, taken by compare-exchange; its items are claimed a few at a time by fetch-add |
| the threads of the pool at shutdown | each counts itself out as its last step; shutdown spins until the count is 0 and then lets the threads end on their own (no join) |

Two places spin for another thread, and both are a few instructions long: the slot of
one actor's snapshot while one pointer is copied or swapped (the bytes are copied and
freed outside it), and the output buffer of a C-ABI engine handle while a printed line is
appended. Nothing that can wait - no allocation of unknown size, no system call, no
handler - runs while such a word is held.

Waiting (`spin_while` and `Backoff` in `common.hpp`) is a spin: 64 processor pauses
(`pause` on x86, `isb` on ARM), then the thread gives the rest of its time slice away
(`std::this_thread::yield`) and looks at the word again, for as long as it waits. A
waiter reads the word before it looks for work; a waker changes the word after the work
is there. A waiter that read the word before the work came sees it change, so a wake-up
cannot be lost, and there is nobody to wake: no system call is made
(`common.a_signal_never_loses_a_wake_up`, `actor.a_thread_spinning_on_a_reply_sees_the_answer`).
The price of never blocking: a thread with nothing to do keeps asking for its processor.
A pool of N threads with no messages uses up to N processors, handing each back at once
when another thread of the machine wants it.

Nothing in the directory, the type list or the plugin registry is ever removed, which is
what lets a lookup run without a guard: what it found stays where it is until the system
is destroyed. The cost is that an actor id, once used, keeps its (empty) cell for the
life of the system; its actor object and state are still freed on passivation.

Orders that tests and traces rely on are kept by sorting, not by the container:
`known_actors()`, the idle sweep and shutdown visit actors in the order of their ids.

## Parallel loops

A compiled program's `par_collect`, `par_fold` and `par_for` have no threads of their own.
A worker looks for an actor to run first; when none is runnable it takes one part of an open
loop, and then looks for an actor again (`KernelPool` in `kernel.hpp`). The thread that
started the loop takes parts as well, and when none is left it spins until the workers have
left its loop.

Loops may be open at once: several actors may each run one, and a part may start one of its
own. Then a worker that finds no part left of the outer loop takes parts of the inner one, so
a single long item does not leave the other threads without work
(`kernel.a_loop_inside_a_part_is_shared_out_too`). The waits cannot be circular: a part has no
effects, so it waits for no actor, only for the loops it starts itself, and a worker takes a
part only when it has nothing else on its stack. With all 64 places taken, a loop runs on the
thread that started it.

## Waiting inside a handler

A handler that awaits a reply must not block its thread - in replay mode there is no
other thread, and in a small pool there may be no free one. So the waiting thread runs
other work itself. Which work it may run is the delicate part:

> While a handler waits, its thread runs only the actor it waits for, one message at a
> time until the reply exists - and, in the pool, actors whose type promises never to
> wait.

Running an arbitrary actor on top of a waiting handler can deadlock a run that has a
valid schedule: if the actor picked asks the one suspended underneath, it waits for a
handler that cannot continue until it returns. Stepping only the awaited actor cannot
create that situation.

Consequences:

- The engine's own leaf actors - coordinator, router, executor, console, trace - are
  registered as `never_waits`: they answer from their own state and at most `tell`.
  Operations that involve several of them are driven by the client, step by step. An
  insert, for example, is `Reserve` at the coordinator (which refuses a duplicate name),
  then `Insert` at the router, and `Unreserve` if that fails. `insert_all` is `ReserveAll`
  (every name or none), `InsertAll`, and `UnreserveAll` if that fails. `save` is
  `SaveIndex` at the router, then `SaveNames` at the coordinator, both writing to the same
  file in turn, then the commit record; `load` is `LoadIndex`, then `LoadNames`, which
  checks the names against the labels the router loaded, and `Unload` at the router if
  the names do not fit, so that the space stays empty.
- Inside one handler of the router, `insert_all` and `nearest_all` share their work out
  among the program's threads: helper threads claim runs of the batch with a fetch-add,
  each searches with visit marks and buffers of its own (thread-local), only the router's
  thread changes the graph, and the router's thread spins until the helpers have left.
  Searches of the index only read it, and nothing changes it while they run.
- A real cycle - A waits for B while B waits for A - has no schedule. It ends in
  `AskTimeout` after `ask_timeout` (at once in replay mode, where the runtime can see that
  nothing can run), not in a hang. The actor whose handler timed out fails and follows
  its supervision policy.
- A handler's `await` on a future whose sender is unknown to the runtime falls back to
  running `never_waits` actors only (pool) and may time out; `ask_sync` and the
  language's `await actor ? Message()` always name the target.

Tests: `actor.a_waiting_handler_runs_only_the_actor_it_waits_for` (25 seeds),
`actor.a_tree_of_asks_completes_in_small_pools` (1, 2 and 4 threads),
`actor.an_unnamed_wait_runs_only_actors_that_never_wait`,
`actor.a_cycle_of_asks_is_reported_in_deterministic_mode`,
`actor.a_cycle_of_asks_times_out_in_the_pool`.

## Ordering

- Messages from one sender to one receiver are handled in the order they were sent.
- Nothing is promised about messages from different senders.
- A change to a space's field (`anchor`, `set_anchor`, `zoom`, `adapt`) is applied by the
  coordinator, which sends the new field to the router before it replies. The client that
  made the change therefore sees it in its next search. Another actor searching at the
  same moment sees the field from before or after the change, never a mixture: the router
  replaces its copy inside one handler.
- A `tell` returns as soon as the message is queued. `settle()` at the top level runs
  until no message is left.

## Lifecycle

An actor id always exists; the actor object exists only between activation and
passivation.

- **Activation** happens when the first message is handled: the object is built by the
  registered factory, restored from its snapshot if one exists, and `on activate` runs.
- **Passivation** stores a snapshot and destroys the object. It is requested by
  `passivate(a)`, by `sweep()` for actors idle longer than their `idle` time, or by the
  background sweeper of a pool (`system { sweep: 1s }`). The request is a message like
  any other: an actor that has received something newer in the meantime stays active.
- **Failure** of a handler runs the policy of the actor type: restart (from the last
  snapshot, at most `max_restarts` times), stop, or escalate to the supervisor's
  `on failure` handler. A failure that nobody handles is recorded as a root failure and
  printed by the command line.

Errors a program can cause inside an engine actor - a duplicate name, a qubit used after
measurement, a box that is too short - are sent back as replies. The engine actor keeps
its state and does not restart; the caller gets an E0900 with the line.

## Backpressure

`actor Name [mailbox: N]` bounds the messages that may wait. A sender to a full mailbox
waits for room - in the pool up to the send timeout, in replay mode by running other
actors - and then gets `MailboxFull`, which the language reports as a run-time error at
the `!` or `?`.

## What is verified

`docker build --target tsan` runs the whole suite under ThreadSanitizer and
`--target sanitize` under AddressSanitizer and UndefinedBehaviorSanitizer. The suite
includes pools of 1, 2 and 4 threads, a check that an actor's handler never runs on two
threads at once (`actor.a_mailbox_runs_on_one_thread_at_a_time`), the bounded mailbox in
both modes, replay of the same interleaving by seed, and the engine run on four threads
(`engine.the_thread_pool_runs_the_same_program`).

For the lock-free parts: eight threads creating the same 3,001 actors at the same moment
(`actor.the_directory_takes_new_actors_from_many_threads_at_once`), six threads
registering one type name (`actor.one_type_name_is_registered_once_even_by_threads_at_the_same_moment`),
answer and wait racing on one reply, the snapshot store and both logs written by six
threads (`actor.the_snapshot_store_serves_many_threads`,
`actor.the_logs_keep_every_record_of_many_threads`), and the primitives themselves
(`common.a_spinning_thread_waits_until_the_word_changes`,
`common.a_spin_word_admits_one_thread_at_a_time`).

Not covered: fairness between actors under load, and behaviour with more runnable actors
than the run queue holds (65,536 by default) have not been measured.
