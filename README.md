# ARTS Runtime Overview

ARTS (Asynchronous Runtime System) is a distributed, event-driven runtime loosely based on the ideas pioneered in the **Open Community Runtime (OCR)**: work is expressed as Event-Driven Tasks (EDTs), data lives in datablocks identified by GUIDs, and dependencies are tracked through events instead of global synchronization. The runtime implements the OCR v1.2.0 §1.6 memory model: each DataBlock has a canonical owner, remote updates flow via ownership transfer, and the runtime wires dependency graphs dynamically.

## What ARTS Provides

- **Event-Driven Tasks (EDTs)** – Lightweight units of work scheduled when their input dependencies are satisfied.
- **Datablocks (DBs)** – Explicit data objects with globally unique identifiers (GUIDs). They carry ownership/rendezvous information so ARTS can ship or replicate data across nodes and enforce the OCR consistency contract.
- **Events & Dependencies** – OCR-style events connect producers/consumers. The runtime builds a dynamic DAG and triggers EDTs once all prereqs fire.
- **GUID system** – Every EDT, datablock, and event has a GUID so DAGs can be wired across nodes without global pointers.
- **Datablock lifecycle** – Applications allocate datablocks via `arts_db_create`, pass GUIDs to EDTs, and the runtime handles acquire/release semantics (read/write modes, owner hand-offs). Reference counts and versioning live in `libs/src/core/db.c` and `libs/src/core/coherence/`.
- **Distributed Scheduling** – A decentralized scheduler assigns EDTs to worker threads, maintains per-thread deques, supports work stealing, and cooperates with the transport layer (`libs/src/core/transport/`) to migrate work or data.
- **Networked DB protocol** – Cross-rank DB acquire/release/publish and control messages ride a libfabric (OFI) RDM-endpoint transport (`libs/src/core/transport/net.c`); the provider is chosen via the config file's `provider` key (or the `FI_PROVIDER` env var), defaulting to `tcp`. DataBlock payloads are staged in a per-NUMA registered memory pool ("regpool") and delivered by one-sided RDMA into the receiver's pre-registered buffer; small control messages ride ordinary two-sided sends. Dedicated worker threads run EDTs while separate progress thread(s) drive completion. libfabric is vendored as a submodule and built in-tree, so no external networking library is required. A TCP socket mesh, one connection per pair of ranks, still exists, but only for the one-shot startup address exchange and post-bootstrap liveness detection — no DB payload or protocol traffic crosses it.

## Relationship to OCR

ARTS borrows heavily from OCR concepts:
- EDTs ↔ OCR tasks
- Datablocks ↔ OCR datablocks
- Events ↔ OCR events/slots
- GUIDs ↔ OCR GUIDs

However ARTS is purpose-built for this repository and trimmed to match its compiler/tooling integration: lean APIs in `libs/include/public/` and a GUID allocator tailored to cartesian DAGs.

## Dependencies

See `INSTALL.md` for detailed package lists. At a high level you need:
- A C/C++ compiler (GCC or Clang)
- CMake + Ninja — the build enforces the Ninja generator; Make is not supported
- pthreads (system, via glibc); `libhwloc` and `libnuma` are vendored dist tarballs built in-tree, not system packages
- The libfabric (OFI) transport is a vendored submodule, built in-tree — no external networking library to install
- Optional: MPI, only for the xsocr/ocr-vx/HPX reference benchmark backends (not needed for ARTS itself)

## Building

Follow `INSTALL.md` for prerequisites. Typical steps:

```bash
cmake -GNinja -Bbuild -DCMAKE_BUILD_TYPE=Release
ninja -C build
```

### Build Options

All options are set on the cmake line with `-D<NAME>=<VALUE>`, e.g.
`cmake -GNinja -Bbuild -DCMAKE_BUILD_TYPE=Release -DARTS_USE_GPU=ON`.

| Option | Default | Purpose |
|--------|---------|---------|
| `ARTS_BUILD_SHARED` | `ON` | Build the shared library `libarts.so` alongside `libarts.a`. The static library is unconditional — it is the substrate the benchmark variants, the OCR shim and the installed archive derive from. |
| `ARTS_BUILD_TESTS` | `OFF` | Build the test programs and register them with ctest. Off by default: tests statically link the runtime (hermetic), so a full test tree costs real disk/link time — turn it on for validation builds. |
| `ARTS_BUILD_BENCHMARKS` | `ON` | Build the benchmark tree: a runtime variant `arts_static_<suffix>` per coherence cell and, for each section below that is on, its programs on every variant and on the reference runtimes it runs on. ON with every section OFF is a configure error. The benchmark tree is x86-64 only: on another target the configure skips it, with `ARTS_BUILD_HPX`, and says so. |
| `ARTS_BUILD_OCR_APPS` | `ON` | Section: the ocr-apps corpus and the in-tree OCR programs (`<app>_arts_<suffix>`, `_xsocr`, `_ocrvx`, `_hinted`). Takes effect only in a benchmark tree. |
| `ARTS_BUILD_HPX_APPS` | `ON` | Section: the HPX originals (`<row>_hpx` on HPX) and their OCR mirrors (`<row>_arts_<suffix>`, `_xsocr`, `_ocrvx`); builds FFTW. Takes effect only in a benchmark tree. |
| `ARTS_BUILD_EXAMPLES` | `ON` | Section: the native ARTS examples under `examples/`. Every tree builds them for its own cell (`<stem>_example`, in `build/examples`) and smoke-tests them with `ARTS_BUILD_TESTS`; a benchmark tree also builds `<stem>_example_arts_<suffix>`. |
| `ARTS_BUILD_SHIM` | `ON` | Build the OCR-to-ARTS compatibility shim against this tree's runtime; with `ARTS_BUILD_TESTS` its tests run in every configuration. A benchmark tree with `ARTS_BUILD_OCR_APPS` or `ARTS_BUILD_HPX_APPS` on requires it. |
| `ARTS_BUILD_XSOCR` | `ON` | Build the XSOCR reference runtime and the `*_xsocr` variants of the OCR-API programs (needs a host MPI). |
| `ARTS_BUILD_OCRVX` | `ON` | Build the ocr-vx reference runtime and the `*_ocrvx` variants of the OCR-API programs (needs a host MPI). |
| `ARTS_BUILD_HPX` | `ON` | Source-build HPX v1.11.0 with its MPI parcelport for the HPX originals of `ARTS_BUILD_HPX_APPS` (needs a host MPI; x86-64 only, like the rest of the benchmark tree). |
| `ARTS_BUILD_DOCS` | `OFF` | Build the Doxygen + Sphinx documentation. |
| `ARTS_USE_GPU` | `OFF` | Enable CUDA GPU support (builds `libarts_cuda`). |
| `ARTS_USE_LOCAL_CUDA_ARCHITECTURES` | `ON` | When GPU is on, auto-detect the local GPU's CUDA architecture via `nvidia-smi`. Only meaningful with `ARTS_USE_GPU=ON`; pair with the stock `CMAKE_CUDA_ARCHITECTURES` (e.g. `-DCMAKE_CUDA_ARCHITECTURES="80;86"`) to set SM targets by hand. |
| `ARTS_VALIDITY` | `INV` | How a copy stays valid after a write, which also fixes the memory model the program must satisfy: `INV` (default; release-time invalidation rounds), `VAL` (acquire-time version validation, readers never blocked/tracked/invalidated), or `EXCL` (per-DB distributed reader-writer lock), all under the OCR model (races legal, the runtime orders every conflict it must); or `FLUSH` (a copy is valid only inside the acquiring EDT: fetch the whole payload at every remote acquire, write it back at every remote RW release or publish, which returns without waiting: the EDT's later synchronizing operations and its later operations on the block wait in its queue for the home's ACK) under the CDAG model (the program orders every pair of a DataBlock's write acquisitions by happens-before, through any release; evaluation only), with neither a retention nor a read source. Built: EXCL·PURGE·HOME, EXCL·RETAIN·OWNER, {INV,VAL}·PURGE·HOME, {INV,VAL}·RETAIN·{HOME,OWNER}, FLUSH. Compile-time; all ranks must share one build. |
| `ARTS_RETENTION` | `RETAIN` | Who starts the ownership's return — `PURGE` (the holder, when its last local user finishes: it hands the grant back to the home, with the payload when it is an EXCL write grant) or `RETAIN` (default; the home, on demand: the holder keeps the grant until another node asks). FLUSH has none. |
| `ARTS_READ_SOURCE` | `OWNER` | Where a reader's copy comes from — `HOME` (every release ships the payload to the block's home, which serves reads) or `OWNER` (default; the payload stays with the last writer, and the home forwards a read on demand). `OWNER` requires `RETAIN`; under EXCL the retention fixes it (`HOME` with `PURGE`, `OWNER` with `RETAIN`); FLUSH has none. Any other combination is a configure error naming its reason and the value to pass. |
| `ARTS_USE_CXL` | `OFF` | This tree's own library keeps every data block's payload in CXL memory. Requires EXCL·PURGE·HOME (`-DARTS_VALIDITY=EXCL -DARTS_RETENTION=PURGE -DARTS_READ_SOURCE=HOME`), `ARTS_CXL_RESIDENCY` and an x86-64 target (the store orders the device with x86 flush and fence instructions); anything else is a configure error. |
| `ARTS_CXL_RESIDENCY` | (empty) | `STAGED` (a rank-local copy staged from the block's slot at the two ownership edges) or `DIRECT` (the slot itself, with the edges reduced to a flush each). Required with `ARTS_USE_CXL=ON`, refused otherwise. |
| `ARTS_CXL_REAL` | `OFF` | OFF: the vendored fake library (`third_party/fake_arts_cxl_lib`, built at configure time — see below). ON: the device library named by the four paths below (all required and must exist). A path given with `ARTS_CXL_REAL=OFF` is a configure error. |
| `ARTS_CXL_RAPID_INCLUDE_DIR` | (empty) | `ARTS_CXL_REAL=ON`: the directory holding the device SDK's `MemOps.h` and `SharedAlloc.h`. |
| `ARTS_CXL_RAPID_LIB_DIR` | (empty) | `ARTS_CXL_REAL=ON`: the directory holding the device SDK's libraries (`librapid.so`), linked with `-lrapid` and an rpath. |
| `ARTS_CXL_LIB_INCLUDE_DIR` | (empty) | `ARTS_CXL_REAL=ON`: the directory holding the glue library's installed headers. |
| `ARTS_CXL_LIB` | (empty) | `ARTS_CXL_REAL=ON`: the device glue library file (`libarts_cxl_lib.so`), linked by path — no CMake package lookup. |
| `ARTS_CXL_DB_ARENA_SIZE_BYTES` | `5000000000` | Bytes per CXL arena: one data-block arena per device count. Arena creation ignores the device ids it is handed, so allocation selects an arena index, not a device. Validation trees pass `268435456`. |
| `ARTS_LOG_LEVEL` | `3` (Debug) / `1` (Release) | Log verbosity: `0`=ERROR, `1`=+WARN, `2`=+INFO, `3`=+DEBUG; empty = the build type's. A Release build accepts `0` or `1`. |
| `ARTS_DEBUG_SANITIZER` | `OFF` | Debug builds only: `ADDRESS` (ASan + UBSan + LSan) or `THREAD` (TSan + UBSan), C/C++ only, never CUDA. One choice, because the compiler cannot combine the two. |
| `ARTS_DEBUG_INJECTION` | `OFF` | Debug builds only: compile the run-time injection hooks, each inert until its environment variable is set — `ARTS_SCHED_FUZZ=<pct>` (short random delays at the lock-free decision points), `ARTS_WRITE_COMPLETION_DELAY_MS=<n>` (hold each one-sided write's local completion for a random 0..n ms), `ARTS_NET_MAX_MSG=<bytes>` (lower the provider's one-sided ceiling), `ARTS_REGPOOL_FORCE_FULL_NODES=<n,...>` (treat NUMA nodes as full), `ARTS_REQUEST_DELAY_MS=<n>:drain` (hold each coherence read request a rank sends another rank until as many EDT bodies have returned on its rank as EDTs had been made runnable there when it was held, or n ms; any other non-empty value is refused), `ARTS_NET_RDZV_CUT=<n>` (raise no one-sided payload's arrival on any rank, so no pairing completes; the rank that has taken in n arrivals and registered n expectations ends its run, and the teardown of a tree built with `ARTS_DEBUG_TEARDOWN` discards them), `ARTS_NET_REFUSE_EP_CLOSE=<rank>` (that rank's teardown takes its endpoint's close as refused and keeps the endpoint, the registered pool, the domain and the fabric; it acts only in a tree built with `ARTS_DEBUG_TEARDOWN`, and an injection tree without it refuses the variable), `ARTS_CACHE_DESTROY_ACK_HOLD=1`, `ARTS_DB_CREATE_HOLD=1`, `ARTS_DB_CREATE_RETURN_HOLD=1`, `ARTS_DB_NAME_BATCH_HOLD=1`, `ARTS_EDT_STEAL_ASK_HOLD=1` and `ARTS_EDT_STEAL_GIFT_HOLD=1` (each rank copies and holds every message of one kind it would send until a test opens that rank's hold of the kind, which sends the held messages in the order they were held and lets every later one leave at once; the kinds are the answers to a data block's destroy notice, the messages of the creates homed on another rank, the credit answers a home sends such a create, the batches of names a home sends in answer to a rank's request, and, with `edt_steal=1`, a rank's asks for ready EDTs and the gifts that answer them; a rank's teardown, in a tree built with `ARTS_DEBUG_TEARDOWN`, frees, unsent, the messages its holds still have, and without it they stay to the process exit; any other non-empty value is refused). The tests that need a hook register only where this is on. |
| `ARTS_DEBUG_DB_QUARANTINE` | `OFF` | Debug builds only: fill every freed coherent data-block descriptor and hold it back for the next 1024 frees made by the same thread, reporting a write through a reference that outlived it when the descriptor leaves the quarantine and, with `ARTS_DEBUG_TEARDOWN`, at teardown, and refusing a second free; under `ARTS_DEBUG_SANITIZER=ADDRESS` the held memory is poisoned as well. It also counts the descriptors ended (their destructor ran): with `ARTS_DEBUG_TEARDOWN` the teardown's `TEARDOWN-INFO` line reports how many its rendezvous discards ended, beside the discards it ran and, with `ARTS_DEBUG_LANDING_BALANCE`, the landings still out. |
| `ARTS_DEBUG_LANDING_BALANCE` | `OFF` | Debug builds only: count each rank's rendezvous landings drawn and not yet ended (returned, adopted or installed); the tests that destroy blocks and wait for every home to go also wait for the count to reach zero. |
| `ARTS_DEBUG_WAKE_GUID` | `OFF` | Debug builds only: keep the parked EDT's GUID beside each waiting entry's pointer to it (and in the FLUSH fetch round) and check it at every wake through the entry, so a wake through an entry that outlived its EDT stops the run however late it lands; each entry and each FLUSH fetch packet grows by 8 bytes. The validation trees and their sanitizer twins turn it on. |
| `ARTS_DEBUG_TEARDOWN` | `OFF` | Debug builds only: after the counter record, stop the rank's own runtime threads and run the orderly teardown (the endpoint closed first), so the quiescence walk, the descriptor quarantine and the rendezvous discards judge the run; raises the end's time bound from 10 s to 60 s. The tests that judge the teardown register only where this is on; the validation trees and their sanitizer twins turn it on. |
| `ARTS_DEBUG_DB_NAME_QUARANTINE` | `OFF` | Debug builds only: the check of a data block's name reuse. A block's name returns to its size class at the end of its destroy round and may name a later block; each runtime thread holds the names it returns, per size class, in a ring of up to 64 before they can be issued again, so a use of a destroyed block's word that reaches the block's home meets no block for longer, and waits there (the teardown counts a use still waiting at the end of the run among the work left undone), instead of meeting a later block under the name (a release, a downgrade, a publish and a satisfy of a destroyed block, a use that reaches a rank before its retire and a use after the name left its ring are not held back). It also ends the run on a name issued twice or handed back while not issued, counts the names issued and not handed back (a GPU kind's block's name is never returned), and makes the route table's fresh-path check exact; with `ARTS_DEBUG_TEARDOWN` the teardown checks the names' conservation and prints `NAMES-INFO: <n> names issued and not handed back, <m> handed out and not created` at log level DEBUG when either count is not zero (`<m>` counts the names the rank handed out in batches and never saw created). It costs one bit per slot below each class's high-water mark, two shared atomic updates on the bitmap and two on the count per create and per return, a ring push per return and a sequentially consistent fence in the route table's fresh path. The validation trees and their sanitizer twins turn it on. |
| `ARTS_COUNTER_CONFIG` | `configs/counters_off.cfg` | Counter configuration file parsed at configure time into introspection macros. The default is the all-OFF file; `configs/counters.cfg` is the profiling example, not the default, and the validation trees pass `configs/counters_validation.cfg`, which captures only the counters a test reads back; the reference tree (INV·RETAIN·OWNER) and its sanitizer twins pass `configs/counters_validation_capture.cfg` instead, which differs by its PERIODIC counters (`NUM_STEAL_SUCCESS`, off in the validation set, and `BYTES_DB_HELD_HOME` and `BYTES_DB_HELD_COPY`, captured once there); they start the capture thread and, on a run of several ranks, the counters' time sync. |

A Release build carries no debug facility. A Debug build emits diagnostics by
`ARTS_LOG_LEVEL` and checks its assertions; every `ARTS_DEBUG_*` facility is
OFF by default, accepted only with `CMAKE_BUILD_TYPE=Debug`, and combines with
the others.

Standard CMake variables also apply: `CMAKE_BUILD_TYPE` (`Debug` default, or `Release`),
`CMAKE_INSTALL_PREFIX` (`./install` default), `CMAKE_CUDA_ARCHITECTURES` (see `ARTS_USE_LOCAL_CUDA_ARCHITECTURES`),
and `CMAKE_LINKER_TYPE` (cmake ≥ 3.29; e.g. `-DCMAKE_LINKER_TYPE=MOLD` to pick a faster linker like mold/lld/gold).

## Running

An ARTS program reads its runtime configuration from `arts.cfg` in the
working directory; the `ARTS_CONFIG` environment variable overrides the path:

```bash
ARTS_CONFIG=configs/local/test/1n_20w.cfg ./my_program
```

Ready-to-run localhost shapes (single-node and 2- and 4-rank multinode) live in
`configs/local/test/`, and `configs/example.cfg` is the annotated reference
listing every recognized key. A `launcher=local` configuration spawns all
ranks on this machine and claims its own ports; the remote launchers (`ssh`,
and `slurm`/`lsf`, which are auto-detected from the scheduler's environment)
must name `ports` in the configuration. The full walk-through — writing and
linking a program, multi-node configurations, the complete key reference —
is in the Sphinx guides: `docs/getting_started/quickstart.rst` and
`docs/configuration/arts_cfg.rst`.

### The fake library: CXL memory on one machine

`third_party/fake_arts_cxl_lib` is the vendored fake library: it implements
the device library's API over one POSIX shared-memory region mapped at a
fixed address, so the CXL arms can be built and tested on one machine.
`ARTS_CXL_REAL=OFF` (the default) is that library; CMake fetches the
submodule, builds it into the build tree, and links it:

```bash
cmake -GNinja -Bbuild -DARTS_BUILD_TESTS=ON \
  -DARTS_BUILD_BENCHMARKS=OFF -DARTS_BUILD_EXAMPLES=ON \
  -DARTS_VALIDITY=EXCL -DARTS_RETENTION=PURGE -DARTS_READ_SOURCE=HOME \
  -DARTS_USE_CXL=ON -DARTS_CXL_RESIDENCY=STAGED
ninja -C build
ctest --test-dir build -L multinode
```

A tree on another cell builds the two CXL benchmark variants against the
same library (its own library is not CXL-enabled, so it names no
residency). Every rank started by the local launcher attaches to the same
region (`/dev/shm/arts_fake_cxl`).

- `ARTS_FAKE_CXL_REGION_SIZE` (bytes, default 32 GiB) sizes the region when
  the library loads, before the runtime reads its cfg. The runtime takes its
  arenas from it (`ARTS_CXL_DB_ARENA_SIZE_BYTES`, one data-block arena per
  device count), so the region must exceed their total;
  it is allocated sparsely and only touched pages count against `/dev/shm`.
  The ctest registration of a fake-library tree and `artsexp` both set it to
  the tree's `ARTS_CXL_DB_ARENA_SIZE_BYTES` plus 128 MiB (the data-block
  arena, since the fake reports one device, and headroom for the arena
  table, its lock and the library's own header) — for every test and every
  CXL cell, respectively; a manual run sets it itself.
- `ARTS_FLUSH_LOG` names where each process writes its binary flush trace at
  exit (default `./arts_flush_trace.bin`, in the working directory). The
  ctest registration of a CXL tree sets it to `/dev/null` for every test;
  a manual run sets it itself.
- The region has one name and one address per host, so a host runs one CXL
  run at a time. The library does not refuse a second concurrent run — it
  attaches to the live region — so keeping runs apart is the runner's job
  (ctest's `RESOURCE_LOCK` within one invocation, one runner per host
  beyond it).
- It covers one host only: a run of more than one rank is refused at load
  unless `launcher=local`. See `third_party/fake_arts_cxl_lib/README.md`.

Benchmarks and experiment campaigns are driven by `artsexp` rather than run
by hand — see `tools/artsexp/README.md`.

## Repository Layout (selected paths)

- `libs/include/` – Public and internal API headers
- `libs/src/` – Runtime sources: task scheduler, GUID tables, datablock manager, network transports, logging
- `cmake/` – Build helpers
- `configs/` – The ctest configurations (`local/test/`), the counter sets (`counters*.cfg`), the templates artsexp renders a node profile's configurations from (`templates/`), and the crete cluster's configurations (`crete/`)
- `examples/` – Native ARTS programs on the public API alone, built under `ARTS_BUILD_EXAMPLES` and smoke-tested in the test trees (`basics/`, `dense/`, `graph/`, `stream/`, `random_access/`, `proxy/`); `gpu/` holds GPU programs not yet ported, not part of the build
- `benchmarks/` – The OCR benchmark applications (ARTS, XSOCR and ocr-vx backends), the OCR shim, and the HPX-origin section's HPX programs
- `docs/` – Sphinx/Doxygen documentation sources (see Documentation below)

## Documentation

API reference and guides are built with Doxygen + Sphinx.

### Prerequisites

```bash
# Doxygen (if not already installed)
sudo apt install doxygen

# Python dependencies
pip install -r docs/requirements.txt
```

### Build

```bash
cmake -GNinja -Bbuild -DARTS_BUILD_DOCS=ON
ninja -C build docs
```

HTML output goes to `build/docs/sphinx/`.

### View locally

```bash
cd build/docs/sphinx/
python3 -m http.server 8000
```

Then open <http://localhost:8000> in a browser.

## Learn More

- `INSTALL.md` – Build instructions and optional components
- `FULL_LICENSE.md` / `LICENSE.md` – Licensing information
- Example programs under `examples/` (`basics/`, `dense/`, `graph/`, `stream/`, `random_access/` and `proxy/` are built and smoke-tested; `gpu/` holds GPU programs not yet ported, not part of the build; `tests/ocr/` and `benchmarks/` are working usage references)
