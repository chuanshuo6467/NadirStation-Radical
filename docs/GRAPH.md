# The chain is a graph, and this is its clock

Normative for the graph runner and for the editor. Read with [`REQUIREMENTS.md`](REQUIREMENTS.md)
(the why) and [`PLUGINS.md`](PLUGINS.md) (what a stage declares).

**The first slice is built**: `tools/chain_graph.cpp` opens a pipeline document and draws it -- boxes
with the kinds each stage declares, wires between them, a dashed red wire where the kinds do not meet,
a grey box where a plugin is missing -- and writes the positions to a `<document>.layout.json` sidecar
so dragging a box cannot change what the runner reads. It runs headless too (`--png`), which is how the
drawing is tested. What it does not do yet is edit the chain or run it; both wait for the runner below.

![A fan-out: one carrier loop feeding two slicers](images/chain-fork.png)

![The LRIT front end, drawn](images/chain-lrit-frontend.png)

![Two wires that do not meet, and a stage that is not installed](images/chain-broken.png)

A linear chain is a graph with one path, so nothing here replaces the JSON documents that already
work -- it generalises them, and an old document loads under the conversion rule in "Documents".

## Why a graph, stated as a limitation it removes

Three things on the real links cannot be drawn as one line:

- **FY-3E's DPT has two demodulators** over one capture.
- **One 300 MHz capture** can hold several signals; a channeliser fans out to several chains.
- **A/B on the same recording** -- same input, two parameter sets, two outputs -- is a graph with two
  branches, not a program that runs twice.

The objection to graphs was never the topology. It was **uncontrolled scheduling**: nodes in their own
threads at their own rates, where the answer depends on which one got there first, and "why will it not
lock" becomes unanswerable. That failure is avoidable with one rule.

## The rule: block lockstep

> For block index *k*, every node is called exactly once, in topological order. A node called for
> *k* has already been called for 0..*k-1* and never for *k+1*. The number of threads does not change
> this.

Consequences, all of them the point:

- Every node's state is a function of *k*. Same input, same document -> same bytes, at any thread count.
- Memory is bounded: an edge holds at most one block (or a declared depth), not a queue that grows
  when the consumer is slow.
- **Parallelism falls out of the topology**: two branches that share no node are run on two threads for
  the same *k*, and no scheduler, no work-stealing and no lock is needed to decide that.
- A node that produces nothing for *k* (a decimator, a stage still waiting for its sync word, a
  feedback loop with no input yet) is **still called**, with an empty input, so its state advances in
  step with time rather than in step with data. This is the subtle one; it is why an eye diagram lines
  up after a gap.

`k` is the ingest block index. It is not a sample counter -- a node that decimates 8:1 emits a block
every eighth *k*, or a short one, and says so in its rate declaration.

## Rules the editor enforces while you draw

| Rule | What it looks like | Why it is not negotiable |
|---|---|---|
| **No cycles** | a wire that would close a loop is refused, with the reason on the wire | a cycle between stages is a feedback loop across two different sample rates; feedback belongs inside a stage, where its state and its delay are known |
| **Pins are typed** | dragging from an output lights only inputs that accept that kind | the JSON validator already refuses `Bits -> Iq`; showing it while wiring replaces a failed run with a greyed port |
| **Joins only through `blocks.sync`** | two wires may not meet; they must go into a sync node | two branches that decimate differently arrive with different lengths; silent misalignment is the worst class of bug here |
| **Rate changes are declared** | the wire shows `1/8`, `4/1` | the runner sizes the edges and the budget before a sample flows, and the editor can flag a mismatch instead of discovering it at block 4000 |
| **A stage's declared kinds are its pins** | no manual port setup | one source of truth: `StageInfo::accepts/produces` |

`blocks.sync` is the one node that will keep growing. Its first job is reblocking: N inputs, one
output, `mode: concatenate | interleave | zip`, and a requirement that every input declares the same
rate ratio -- the runner validates that before starting. Anything cleverer (a real resampler across
branches) is a stage, not a sync.

## Documents

One document, two views. The graph is the document; the linear list is what it degenerates to.

```json
{
  "version": 2,
  "id": "fy3e-dpt-dual",
  "name": "FY-3E DPT, two demodulators",
  "nodes": [
    { "id": "src",   "stage": "input.file",        "params": { "path": "dpt.cs8" }, "x": 40,  "y": 120 },
    { "id": "chan",  "stage": "dsp.channelizer",   "params": { "count": 2 },         "x": 200, "y": 120 },
    { "id": "dem1",  "stage": "demod.psk",         "params": { "symbolRate": 225e6 }, "x": 380, "y": 60  },
    { "id": "dem2",  "stage": "demod.psk",         "params": { "symbolRate": 225e6 }, "x": 380, "y": 180 },
    { "id": "out1",  "stage": "output.bits.file",  "params": { "path": "a.bits" },   "x": 560, "y": 60  },
    { "id": "out2",  "stage": "output.bits.file",  "params": { "path": "b.bits" },   "x": 560, "y": 180 }
  ],
  "wires": [
    { "from": "src",  "fromPort": 0, "to": "chan", "toPort": 0 },
    { "from": "chan", "fromPort": 0, "to": "dem1", "toPort": 0 },
    { "from": "chan", "fromPort": 1, "to": "dem2", "toPort": 0 },
    { "from": "dem1", "fromPort": 0, "to": "out1", "toPort": 0 },
    { "from": "dem2", "fromPort": 0, "to": "out2", "toPort": 0 }
  ]
}
```

- `version` is bumped when the meaning of a field changes; a document that states a higher number
  than this build knows is refused with both numbers rather than half-read. A document without the
  field is read as version 1, which is what every `stages: []` file is.
- `wires` and `edges` are the same key. The runner reads either and writes `wires`; the earlier
  spelling is kept because documents exist in the wild by the time a format settles.
- `x`/`y` are the editor's business and are ignored by the runner; a document written by hand needs
  no coordinates.
- `fromPort`/`toPort` default to 0, so today's single-in single-out stages look like they always did.
  Multi-output stages (channeliser) and multi-input ones (sync) are why the ports exist now rather
  than later.
- **A v1 document** (`stages: [ {id, params}, ... ]`) converts to a path of nodes and loads as such;
  saving writes v2. Nothing is lost, and the conversion is a function, not a rewrite.

## Scheduling and buffers

Two modes, one document, identical output:

- **One worker** (`"threads": 1`, the default and what the tests compare against): topological
  order, one block in the graph at a time, each node called once per *k* on the calling thread.
  Bounded memory by construction, and lower latency: a block is finished when `process()` returns.
- **Several workers** (`"threads": N`, or `--threads N`; `"edgeDepth": D`): a node runs when every
  input wire holds its block and every output wire has room, so an independent branch runs beside
  it and a fast node moves ahead to *k+1*. Same result, by the lockstep rule above -- a node still
  sees its blocks in order, which is what makes the two paths comparable and is a test rather than
  an assertion (`tests/graph.cpp`: four workers against one, node for node, same hashes).

`edgeDepth` is the memory ceiling as well as the pipeline depth: at most *D* blocks sit on one wire,
so the buffering is `wires x depth x block bytes` whatever the machine. Backpressure moves upstream
instead of being handled inside a copy -- a worker never blocks holding the scheduler's mutex, and a
stage that rejects a block drops it and stops the run with the node and the block index named,
rather than deadlocking on a queue that will never fill.

Measured on a Ryzen 7 8700G, two equal branches (`agc -> fir.rrc -> slicer`, twice), 24 blocks of
262144 samples, depth 2 -- `NadirStation_ChainBench`:

| workers | ms/block | MS/s | speed-up |
|---|---|---|---|
| 1 | 13.01 | 20.2 | -- |
| 2 | 7.93 | 33.1 | 1.64x |
| 4 | 5.16 | 50.8 | 2.52x |

More than two branches' worth, because the overlap is both directions: the two filters run beside
each other, and the AGC of block *k+1* runs while the slicers finish *k*. A linear chain gains less
(only the second effect); a chain of one expensive node gains nothing, which is why this is a
document field and not a default.

Not printed yet: the `wires x depth x block bytes` budget before a run. The number is computed in
the doc; the refusal is not built.

## Per-node numbers are the bench

The graph is why per-stage timing (see `REQUIREMENTS.md`) is worth insisting on: with nodes, "it is
slow" becomes "this node is 78% of the block", and with two branches it becomes a side-by-side. Every
node carries `ns/block`, blocks/s, samples/s, and whatever `metrics()` it reports (lock, EVM, carrier
offset, iterations). Those are the badges the editor shows, and the same numbers a headless run
writes into the manifest.

## What runs today

Not the design -- the code, as of this writing:

| Piece | Where | State |
|---|---|---|
| Reading either form, one document model | `core/src/Graph.cpp` | done; `stages: []` converts to the path it implies, `edges` is accepted for `wires`, a future `version` is refused |
| The executor: topological order, one block index, every node once | `core/src/JsonPipeline.cpp` | done; the order is deterministic, ties broken by document position |
| A fan-out | wires | done; one output buffer, several readers, no copy |
| A fan-in | `blocks.sync` | done; the runner concatenates in `toPort` order and the node hands it on |
| Type checking along the wires | the executor | done at configure, in execution order, so a pass-through node propagates its input kind |
| A cycle | the executor | refused, naming the nodes in it |
| Per-node `ns`, `calls`, output size and an FNV hash | `describe()` | done -- the hash is what makes "two branches equal two runs" a test rather than a hope, and it is computed when the report is read, on the last block, not once per node per block |
| More than one worker, edges of depth 2-8 | `core/src/JsonPipeline.cpp` (`Runner`) | done; `threads`/`edgeDepth` in the document or `--threads N`; 2.52x on two branches, same hashes |
| The canvas: draw, drag, wire, delete, add, save | `tools/chain_graph.cpp` | done |

Not built yet, and for a stated reason each: the memory budget printed before a run, a `--threads`
value in the settings page (it is a command line and a document field today), grouping a selection,
undo, and wire inspection. Those are listed in `REQUIREMENTS.md` as gaps rather than implied to work.

## The editor

Blueprint-shaped where it helps, and plain where it would not:

- Palette grouped by kind, searchable, with incompatible pins greyed and the reason on hover.
- **Search finds a node by what it does**, not only by its id: "the one that inverts bits" is what a
  person thinks, and an id catalogue answers a different question.
- **Group a selection into one node.** Six nodes that finally work become a named node with its own
  parameter list, saved to the user's node library and offered in the palette beside the shipped
  stages. This is the halfway house between a document and a plugin -- how someone who does not write
  C++ turns a chain they got right into something to reuse next pass -- and it is still data.
- **A missing stage is a node, not a deleted one**: a document opened without its plugin shows the
  stage greyed with its id and the reason, and refuses to run rather than quietly rewiring around it.
- Live badges per node (ns, throughput, lock) and colours by health: red produced nothing, amber is
  slow, grey is not running.
- **Inspect a wire**: the buffer on any edge viewed as constellation, spectrum or hex, frozen or live.
  This is the feature that makes tuning a threshold possible instead of theoretical.
- **Breakpoint on a wire**: pause the run when a condition holds (no lock for 500 blocks, BER above a
  value), keep the recording position, change one parameter, resume from the same block.
- Drop a recording on the canvas: a `input.file` node plus a suggested chain for its format.
- The same document opens as a linear list for the simple case, because most chains are one path and
  a canvas is the wrong tool for a straight line.
- Validation panel listing every problem with the node and edge it belongs to, not a stack of modal
  dialogs.
- Undo/redo, autosave, and version history: these are user documents, not settings.

## Acceptance

The first two and the fifth are covered by `tests/graph.cpp` today; the rest are the target.

1. A v1 linear document converts, runs, and saves as v2 without changing output.
2. A v2 document with two branches runs and produces the same bytes as two separate linear runs of the
   same branches, bit for bit.
3. `lockstep` and `pipelined` produce identical output on the same document, and `pipelined` is
   measurably faster on a chain of ten nodes.
4. Thread count changes the wall clock and nothing else: 1, 2, 4, 8 threads, same bytes.
5. A wire that would create a cycle, or two wires meeting without a sync node, are refused by the
   runner with the node named -- not only by the editor.
6. The budget printed before the run is within 10% of the peak measured during it.
7. A grouped node produces byte-identical output to its flattened form, and deleting the group
   restores the six nodes exactly -- grouping is a view of the document, not a rewrite of it.
