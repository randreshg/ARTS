Installation
============

This page covers building ARTS from source.

.. contents:: On this page
   :local:
   :depth: 2

Prerequisites
-------------

- **C17 compiler**: GCC >= 7 or Clang >= 5 (other compilers are not supported)
- **CMake** >= 3.22
- **Ninja** build system (Make is not supported)
- **POSIX threads** (pthreads)

- **hwloc** (bundled as a git submodule; built from source automatically)

Optional:

- **CUDA toolkit** for GPU support

Obtaining the Source
--------------------

.. code-block:: bash

   git clone <repository-url> arts
   cd arts

Building
--------

ARTS *requires* the Ninja generator. Make is not supported.

.. code-block:: bash

   mkdir build && cd build
   cmake -GNinja .. -DCMAKE_BUILD_TYPE=Release
   ninja
   ninja install   # installs to CMAKE_INSTALL_PREFIX (default: project/install)

A Release build compiles the runtime for the build host (``-march=native``)
and assumes that no definition of the library is replaced from outside it
(``-fno-semantic-interposition``), so within one source file a call to an
exported function may be direct or inlined.  Under GCC 10 or newer each static
runtime library is also optimised across its C source files when its one object
is made (a GCC built without link-time optimisation is detected at configure and
gets the per-file effect only).  The shared library is optimised file by file only: its calls between
source files still go through the procedure linkage table, so preloading another
definition of a runtime function changes some of the library's own calls and not
others, and is not a way to replace one.  The weak defaults a program may
define, such as ``arts_app_exit_status``, stay replaceable.

Link-time optimisation requested for the whole tree
(``CMAKE_INTERPROCEDURAL_OPTIMIZATION``, or ``-flto`` in the compiler or linker
flags) is refused at configure: an optimising link over the runtime's source
files can discard a program's own definition of a weak default.

Debug build, here with AddressSanitizer (every debug facility is an
``ARTS_DEBUG_*`` option, OFF by default; a Release build carries none):

.. code-block:: bash

   cmake -GNinja .. -DCMAKE_BUILD_TYPE=Debug -DARTS_DEBUG_SANITIZER=ADDRESS

CMake Options
~~~~~~~~~~~~~

All options are set with ``-D<NAME>=<VALUE>`` on the cmake line.

.. list-table::
   :header-rows: 1
   :widths: 34 14 52

   * - Option
     - Default
     - Description
   * - ``ARTS_BUILD_SHARED``
     - ON
     - Build the shared library ``libarts.so`` alongside ``libarts.a``.  The
       static library is unconditional — it is the substrate the benchmark
       variants, the OCR shim and the installed archive derive from.
   * - ``ARTS_BUILD_TESTS``
     - OFF
     - Build the test programs (registers them with ctest).  Off by
       default: tests statically link the runtime (hermetic), so a full
       test tree costs real disk and link time — turn it on for
       validation builds.
   * - ``ARTS_BUILD_BENCHMARKS``
     - ON
     - Build the benchmark tree: a runtime variant ``arts_static_<suffix>``
       per coherence cell and, for each section below that is on, its
       programs on every variant and on the reference runtimes it runs on.
       On with every section off is a configure error.  The benchmark tree
       is x86-64 only: on another target the configure skips it, with
       ``ARTS_BUILD_HPX``, and says so.
   * - ``ARTS_BUILD_OCR_APPS``
     - ON
     - Section: the ocr-apps corpus and the in-tree OCR programs
       (``<app>_arts_<suffix>``, ``_xsocr``, ``_ocrvx``, ``_hinted``).  Takes
       effect only in a benchmark tree.
   * - ``ARTS_BUILD_HPX_APPS``
     - ON
     - Section: the HPX originals (``<row>_hpx`` on HPX) and their OCR
       mirrors (``<row>_arts_<suffix>``, ``_xsocr``, ``_ocrvx``); builds
       FFTW.  Takes effect only in a benchmark tree.
   * - ``ARTS_BUILD_EXAMPLES``
     - ON
     - Section: the native ARTS examples under ``examples/``.  Every tree
       builds them for its own cell (``<stem>_example``, in
       ``build/examples``) and smoke-tests them with ``ARTS_BUILD_TESTS``; a
       benchmark tree also builds ``<stem>_example_arts_<suffix>``.
   * - ``ARTS_BUILD_SHIM``
     - ON
     - Build the OCR-to-ARTS compatibility shim against this tree's runtime
       and the vendored OCR headers.  With ``ARTS_BUILD_TESTS`` its tests
       are registered with ctest in every configuration.  Turning it off in
       a benchmark tree with ``ARTS_BUILD_OCR_APPS`` or
       ``ARTS_BUILD_HPX_APPS`` on is a configure error, since every ARTS
       variant of an OCR-API program links the shim.
   * - ``ARTS_BUILD_XSOCR``
     - ON
     - Build the XSOCR reference runtime and the ``*_xsocr`` variants of the
       OCR-API programs (needs a host MPI).
   * - ``ARTS_BUILD_OCRVX``
     - ON
     - Build the ocr-vx reference runtime and the ``*_ocrvx`` variants of
       the OCR-API programs (needs a host MPI).
   * - ``ARTS_BUILD_HPX``
     - ON
     - Source-build HPX v1.11.0 with its MPI parcelport for the HPX
       originals of ``ARTS_BUILD_HPX_APPS`` (needs a host MPI; x86-64 only,
       like the rest of the benchmark tree).
   * - ``ARTS_BUILD_DOCS``
     - OFF
     - Build the Doxygen + Sphinx documentation.
   * - ``ARTS_USE_GPU``
     - OFF
     - Enable CUDA GPU support (requires the CUDA toolkit).
   * - ``ARTS_USE_LOCAL_CUDA_ARCHITECTURES``
     - ON
     - Auto-detect the local GPU's CUDA architecture via ``nvidia-smi`` (only
       when ``ARTS_USE_GPU=ON``; otherwise set ``CMAKE_CUDA_ARCHITECTURES``).
   * - ``ARTS_VALIDITY``
     - INV
     - How a copy stays valid after a write, which also fixes the memory
       model the program must satisfy — ``INV`` (default; invalidation:
       directory write-invalidate with acknowledged per-release
       invalidation rounds on a run of several ranks),
       ``VAL`` (validation: versioned snapshots, readers never
       blocked/invalidated), or ``EXCL`` (exclusion: per-DB distributed
       reader-writer lock), all under the OCR model (races legal, the
       runtime orders every conflict it must); or ``FLUSH`` (a copy is
       valid only inside the acquiring EDT: fetch the whole payload at
       every remote acquire, write it back at every remote RW release)
       under the CDAG model (the program orders every pair of a
       DataBlock's write acquisitions by happens-before, through any
       release; evaluation only), with neither a retention nor a read
       source.  Built: EXCL·PURGE·HOME, EXCL·RETAIN·OWNER,
       {INV,VAL}·PURGE·HOME, {INV,VAL}·RETAIN·{HOME,OWNER}, FLUSH.
       Compile-time; all ranks must share one build.
   * - ``ARTS_RETENTION``
     - RETAIN
     - Who starts the ownership's return — ``PURGE`` (the holder: copy
       and permission return to the home when the last local user
       finishes) or ``RETAIN`` (the home: the holder keeps both until
       another node asks, and the home recalls on demand).  FLUSH has
       none.
   * - ``ARTS_READ_SOURCE``
     - OWNER
     - Where a reader's copy comes from — ``HOME`` (every release ships
       the payload to the home, which holds a current copy and serves
       reads) or ``OWNER`` (the payload stays with the last writer and
       moves on demand).  ``OWNER`` requires ``RETAIN``; under EXCL the
       retention fixes it (``HOME`` with ``PURGE``, ``OWNER`` with
       ``RETAIN``); FLUSH has none.  Any other combination is a
       configure error naming its reason and the value to pass.
   * - ``ARTS_MALLOC``
     - mimalloc
     - General allocator — ``mimalloc`` (default; vendored static, the
       only multinode-capable choice) or ``system`` (libc malloc;
       single-node / sanitizer builds only).  Under ``mimalloc`` a detected
       allocator error aborts; see :ref:`allocator_errors`.
   * - ``ARTS_USE_CXL``
     - OFF
     - This tree's own library keeps every data block's payload in CXL
       memory.  Requires EXCL·PURGE·HOME (``ARTS_VALIDITY=EXCL``,
       ``ARTS_RETENTION=PURGE``, ``ARTS_READ_SOURCE=HOME``),
       ``ARTS_CXL_RESIDENCY`` and an x86-64 target (the store orders the
       device with x86 flush and fence instructions); anything else is a
       configure error.
   * - ``ARTS_CXL_RESIDENCY``
     - (empty)
     - ``STAGED`` (a rank-local copy staged from the block's slot at the
       two ownership edges) or ``DIRECT`` (the slot itself, with the
       edges reduced to a flush each).  Required with
       ``ARTS_USE_CXL=ON``, refused otherwise.
   * - ``ARTS_CXL_REAL``
     - OFF
     - OFF: the vendored fake library (``third_party/fake_arts_cxl_lib``,
       built at configure time).  ON: the device library named by the four
       paths below (all required and must exist).  A path given with
       ``ARTS_CXL_REAL=OFF`` is a configure error.
   * - ``ARTS_CXL_RAPID_INCLUDE_DIR``
     - (empty)
     - ``ARTS_CXL_REAL=ON``: the directory holding the device SDK's
       ``MemOps.h`` and ``SharedAlloc.h``.
   * - ``ARTS_CXL_RAPID_LIB_DIR``
     - (empty)
     - ``ARTS_CXL_REAL=ON``: the directory holding the device SDK's
       libraries (``librapid.so``), linked with ``-lrapid`` and an rpath.
   * - ``ARTS_CXL_LIB_INCLUDE_DIR``
     - (empty)
     - ``ARTS_CXL_REAL=ON``: the directory holding the glue library's
       installed headers.
   * - ``ARTS_CXL_LIB``
     - (empty)
     - ``ARTS_CXL_REAL=ON``: the device glue library file
       (``libarts_cxl_lib.so``), linked by path — no CMake package
       lookup.
   * - ``ARTS_CXL_DB_ARENA_SIZE_BYTES``
     - 5000000000
     - Bytes per arena the runtime creates from the CXL library (one
       data-block arena per device).  Validation trees pass 268435456.
   * - ``ARTS_NOHINT_DB_HOME``
     - CREATOR
     - Where a DB created with no placement preference (NULL hint) is
       homed — ``CREATOR`` (default; first-touch, home stays on the
       creating rank) or ``ROUNDROBIN``.  An explicit hint rank
       always wins.  The OCR shim's ``ocrDbCreate`` with no affinity hint
       follows it.  The placement of an EDT
       with no preference is the configuration key
       ``nohint_edt_spread_depth``.
   * - ``ARTS_LOG_LEVEL``
     - 3 / 1
     - Log verbosity (3 in Debug, 1 in Release; empty = the build type's):
       0=ERROR … 3=DEBUG.  A Release build accepts 0 or 1.
   * - ``ARTS_DEBUG_SANITIZER``
     - OFF
     - Debug builds only: ``ADDRESS`` (ASan + UBSan + LSan) or ``THREAD``
       (TSan + UBSan), C/C++ only, never CUDA.  One choice, because the
       compiler cannot combine the two.  Under ``ADDRESS`` the test suite
       runs with one LeakSanitizer suppression,
       ``tests/lsan_suppressions.txt`` (a leak inside the vendored
       libfabric's tcp provider); the leak check at a rank's end reports only
       what is unreachable, so an object still installed in a route table
       stays reachable and a reference nobody drops goes unreported.  A
       home whose destroy round a run's end cut stays reachable to the
       process exit too: every tree built with ``ARTS_DEBUG_TEARDOWN`` or
       ``ADDRESS`` lists such homes in a registry the top-level build
       definition ``ARTS_RETIRED_HOME_REGISTRY`` compiles in (derived from
       those two, never an option of its own), and without the teardown
       nothing frees them.  Under ``THREAD`` the audited tests listed in
       ``tests/tsan/residue_tests.cmake`` run, in the cells and variants
       each entry names, with one of two suppression files
       (``tests/tsan/residue_send.supp``, ``residue_send_land.supp``),
       chosen by the race shapes the test's program leaves unordered in
       that cell; they name only the fabric provider's payload copy
       routines, and every other test keeps those frames visible.
   * - ``ARTS_DEBUG_INJECTION``
     - OFF
     - Debug builds only: compile the run-time injection hooks, each inert
       until its environment variable is set — ``ARTS_SCHED_FUZZ=<pct>``
       (short random delays at the lock-free decision points),
       ``ARTS_WRITE_COMPLETION_DELAY_MS=<n>`` (hold each one-sided write's
       local completion for a random 0..n ms),
       ``ARTS_NET_MAX_MSG=<bytes>`` (lower the provider's one-sided ceiling),
       ``ARTS_REGPOOL_FORCE_FULL_NODES=<n,...>`` (treat NUMA nodes as full),
       ``ARTS_REQUEST_DELAY_MS=<n>:drain`` (hold each coherence read request a
       rank sends another rank until as many EDT bodies have returned on its
       rank as EDTs had been made runnable there when it was held, or n ms; any
       other non-empty value is refused),
       ``ARTS_NET_RDZV_CUT=<n>`` (raise no one-sided payload's arrival on any
       rank, so no pairing completes; the rank that has taken in n arrivals
       and registered n expectations ends its run, and the teardown of a tree
       built with ``ARTS_DEBUG_TEARDOWN`` discards them),
       ``ARTS_NET_REFUSE_EP_CLOSE=<rank>`` (that rank's teardown takes its
       endpoint's close as refused and keeps the endpoint, the registered
       pool, the domain and the fabric; it acts only in a tree built with
       ``ARTS_DEBUG_TEARDOWN``, and an injection tree without it refuses the
       variable),
       ``ARTS_CACHE_DESTROY_ACK_HOLD=1``, ``ARTS_DB_CREATE_HOLD=1``,
       ``ARTS_DB_CREATE_RETURN_HOLD=1``, ``ARTS_DB_NAME_BATCH_HOLD=1``,
       ``ARTS_EDT_STEAL_ASK_HOLD=1`` and ``ARTS_EDT_STEAL_GIFT_HOLD=1``
       (each rank copies and holds every message of one kind it would send
       until a test opens that rank's hold of the kind, which sends the held
       messages in the order they were held and lets every later one leave at
       once; the kinds are the answers to a data block's destroy notice, the
       messages of the creates homed on another rank, the credit answers a
       home sends such a create, the batches of names a home sends in answer
       to a rank's request, and, with ``edt_steal=1``, a rank's asks for ready
       EDTs and the gifts that answer them; a rank's teardown, in a tree built with
       ``ARTS_DEBUG_TEARDOWN``, frees, unsent, the messages its holds still
       have, and without it they stay to the process exit; any other
       non-empty value is refused),
       ``ARTS_CAPTURE_START_HOLD_MS=<n>`` (hold every rank but rank 0 for n ms
       before it asks rank 0 for the capture clock and lets its threads run, so
       that the ranks begin their ``PERIODIC`` captures that far apart; a run of one rank, or one that captures no
       counter periodically, refuses it),
       ``ARTS_MESH_FAULT=<rank>:stall:<step>``, ``<rank>:exit:<step>`` or
       ``<rank>:delay:<step>:<ms>`` (that rank, at the named step of forming
       the mesh, stops for good, ends with an error or waits ms, 1 to 600000;
       a step is ``config``, ``resolve``, ``listen``, ``connect``, ``fabric``
       or ``exchange``; a run of one rank and ``launcher=lsf`` refuse it, as
       does a rank the run does not have).
       A Debug build without this option refuses a run that sets one of these
       variables, and a run of one rank, which brings no fabric up, refuses
       every hook that acts on the fabric (all but ``ARTS_SCHED_FUZZ`` and
       ``ARTS_REGPOOL_FORCE_FULL_NODES``).
       The tests that need a hook register only where this is on.
   * - ``ARTS_DEBUG_DB_QUARANTINE``
     - OFF
     - Debug builds only: fill every freed coherent data-block descriptor and
       hold it back for the next 1024 frees made by the same thread,
       reporting a write through a reference that outlived it when the
       descriptor leaves the quarantine and, with ``ARTS_DEBUG_TEARDOWN``, at
       teardown, and refusing a second free; under
       ``ARTS_DEBUG_SANITIZER=ADDRESS`` the held memory is poisoned as well.
       It also counts the descriptors ended (their destructor ran): with
       ``ARTS_DEBUG_TEARDOWN`` the teardown's ``TEARDOWN-INFO`` line reports
       how many its rendezvous discards ended, beside the discards it ran and,
       with ``ARTS_DEBUG_LANDING_BALANCE``, the landings still out.
   * - ``ARTS_DEBUG_LANDING_BALANCE``
     - OFF
     - Debug builds only: count each rank's rendezvous landings drawn and not
       yet ended (returned, adopted or installed), one atomic update each.
       A reply the shutdown cuts legally leaves its landing out, so the
       count is no shutdown verdict: the tests that destroy blocks and then
       wait for every home to be torn down also wait for every rank's count
       to reach zero, and the teardown walk of a tree built with
       ``ARTS_DEBUG_TEARDOWN`` prints a non-zero count as information.  The
       option also counts, apart from the landings, the destroy rounds a rank
       started (monotone) and those not yet ended; the same tests wait until
       the started count reaches the number of blocks the rank is home of and
       the outstanding count is zero, and the teardown prints a non-zero
       outstanding count as ``RETIRED-HOME-INFO``, information too.
   * - ``ARTS_DEBUG_WAKE_GUID``
     - OFF
     - Debug builds only: keep the parked EDT's GUID beside each waiting
       entry's pointer to it (every parked read and write acquisition, and
       FLUSH's fetch round) and compare it with the GUID the pointer holds at
       every wake through the entry, before anything else of the EDT is
       read, so a wake through an entry that outlived its EDT stops the run
       however late it lands.  Each entry and each FLUSH fetch packet grows
       by 8 bytes; every unit of a tree sees the option, and every rank of a
       run is one build.  The validation trees and their sanitizer twins turn
       it on.
   * - ``ARTS_DEBUG_TEARDOWN``
     - OFF
     - Debug builds only: the oracle.  A rank ends the same way in every
       build: it sends its shutdown message when its end began on this rank,
       writes its counter files and ends the process.  With this option,
       after the counter files the rank also stops its own runtime threads
       (waiting at most 2 s for them), runs the quiescence walk (compiled at
       log level DEBUG), closes the transport, frees the runtime's state in
       the order a program that returned from ``main`` would, and drains the
       descriptor quarantine, so the walk, the quarantine and the rendezvous
       discards judge the run.  It prints ``teardown skipped: <reason>`` at
       log level DEBUG and ends the process instead when the end began from a
       fault, a runtime error or a backpressure end, when the rank's node
       state was not ready, or when a thread did not stop in time or stopped
       in the middle of a transition (a worker asleep in a data-block create,
       waiting for a batch of names from another rank's home, is the first).
       The tests that judge the teardown register only where this is on; the
       validation trees and their sanitizer twins turn it on.  It also raises
       the time bound of a rank's end from 10 s to 60 s.  After the quiescence
       walk the oracle runs the retired-home walk over the homes whose destroy
       round the run's end cut: once the transport's close shut the fabric's
       writes out, it takes each home out of its route slot (a destroyed block
       stays there until its round ends), closes each open round and drops the
       counts of the home's other open rounds, so the descriptor ends, and its
       buffer once that buffer's last holder drops it, and prints one
       ``RETIRED-HOME-INFO: walk`` line (rounds swept, units cut, tenure
       counts dropped, homes retained, and with
       ``ARTS_DEBUG_DB_QUARANTINE`` the descriptors ended) at log level
       DEBUG; after a failed close it drops nothing and reports the homes it
       kept.  Without the option no rank frees such a home: it
       stays to the process exit, listed in the registry under
       ``ARTS_DEBUG_SANITIZER=ADDRESS``.
   * - ``ARTS_DEBUG_DB_NAME_QUARANTINE``
     - OFF
     - Debug builds only: the check of a data block's name reuse.  The
       runtime returns a block's name to its size class at the end of the
       block's destroy round, and the name may then name a later block
       (:doc:`/programming_model/guids`, "Reuse and generations").  With this
       option each runtime thread holds the names it returns, per size class,
       in a ring of up to 64 before they can be issued again (a class too
       large for the ring, and a thread that is not a runtime thread, hold
       none), so a use of a destroyed block's word that reaches the block's
       home meets no block for longer, and waits there (the teardown counts a
       use still waiting at the end of the run among the work left undone),
       instead of meeting a later block under the name (where that block is
       created on the home's own rank, a Debug build ends the run, with an
       error that names the waiting use as the program's fault).  It holds back
       an acquisition of a destroyed block's word and a second destroy
       of it, while the name sits in a ring; it does not hold back a release,
       a downgrade or a publish of a destroyed block (no-ops when nothing is
       held), a satisfy (its data is carried as given until an acquisition
       resolves it), a use that reaches a rank before that rank retired the
       block (the rank's copy serves it), or a use made after the name left
       its ring.  The option also keeps one bit per issued name and ends the
       run when a name is issued twice (``data block name <w> was issued
       twice``) or handed back while not issued (``data block name <w> was
       handed back while not issued``), ``<w>`` the name in decimal; counts
       the names issued and not handed back; and makes the fresh-path check
       of the route table exact, so two route slots never publish one name
       unreported.  A name whose round the end cut, and the name of a GPU
       kind's block (never returned), stay counted.  With
       ``ARTS_DEBUG_TEARDOWN`` the teardown checks that the names issued,
       held in the rings, held by the allocator, not yet issued and handed
       out to other ranks and not yet created (their shares by rule and the
       batches of names they asked for) add up to the classes' slots
       (``data block names: size class <c>: <why>``) and prints
       ``NAMES-INFO: <n> names issued and not handed back, <m> handed out and
       not created`` at log level DEBUG when either count is not zero,
       information and never a verdict: ``<m>`` counts the names this rank
       handed out in batches and never saw created, and the shares ranks hold
       by rule and never begun are not on it (a build with ``ARTS_USE_GPU``
       runs neither).
       Cost: one bit per slot below each class's high-water mark, two shared
       relaxed atomic updates on the bitmap and two on the count per
       create and per return, a ring push per return (the oldest name goes
       to the allocator when the ring is full), and a sequentially
       consistent fence in the route table's fresh path; every unit of a tree
       sees the option.  The validation trees and their sanitizer twins turn
       it on.
   * - ``ARTS_COUNTER_CONFIG``
     - configs/counters_off.cfg
     - Counter configuration file parsed into introspection macros. The default
       is the all-OFF file; ``configs/counters.cfg`` is the profiling example,
       not the default, and the validation trees pass
       ``configs/counters_validation.cfg``, which captures only the counters a
       test reads back; the reference tree (INV·RETAIN·OWNER) and its sanitizer
       twins pass ``configs/counters_validation_capture.cfg`` instead, which
       differs from that set by its PERIODIC counters; they start the capture
       thread and, on a run of several ranks, the counters' time sync.

To pick a faster linker, use CMake's own ``-DCMAKE_LINKER_TYPE=MOLD`` (cmake ≥ 3.29).

See :ref:`coherence_protocols` for the normative definition of the protocols and their contracts.

.. _allocator_errors:

Allocator errors
~~~~~~~~~~~~~~~~

A ``mimalloc`` build reports every error mimalloc detects other than a
refused request (out of memory, a request too large, or an arena with no room
for a thread): it prints one line and a backtrace to stderr, then aborts with
``SIGABRT``.  The line is

.. code-block:: text

   [ARTS] allocator error: <class> (code N, rank R, thread T (worker|progress P))

where ``<class>`` is ``double free``, ``invalid pointer or argument``,
``heap metadata corrupted or unobtainable`` or ``unexpected error``, the
usual meaning of the code, which is always printed.  ``T`` is the thread's
index within its rank and ``P`` its position among the threads of its role;
a thread the runtime did not create reads ``thread 0 (worker 0)``.  Legal
exhaustion never aborts: an arena that has no room for a thread is an
ordinary refusal, served from another arena or a fresh slab.

What the report can see is what mimalloc detects:

- a Release build detects a cross-thread double free only when both frees
  come from threads other than the block's owner, the owner did not collect
  that page between them and the page is not full, and reports it as heap
  metadata corruption when the owner collects the page; plus a double or
  invalid free of a whole arena block;
- a Debug build marks a freed block in its padding and reports a second
  free of it as a double free at that free, whichever threads make the two
  frees, while the block's page is in use.  Once the page has been released
  (at the first free always for a block above 512 KiB, which has a page of
  its own, and at or after it for any block whose page that free emptied)
  the second is reported as an invalid pointer, or, when the page's memory
  already serves another page, as whatever that page's state makes of it, if
  anything, unrelated to the double free.
  It adds an invalid or unaligned free and a write into a block's padding;
  a padding write that leaves the padding's check word intact may be
  reported as a double free;
- neither sees a double free of a block allocated again between the two
  frees.

Not covered by the report:

- a mimalloc Debug assertion prints ``mimalloc: assertion failed`` and
  aborts with no marker and no backtrace (an interior-pointer free is one);
- an oversize block is the registered pool's own mapping, which only the
  pool's own checks see: freeing one twice, by an interior pointer, or a
  pointer the pool does not hold, is the pool's fatal error;
- a CXL slot is outside every allocator.

The backtrace is the detecting thread's, which is not always the thread
that freed twice: in a Release build a cross-thread double free is often
found by the owner's later allocation, sweep or exit.  To decode it:

- every ARTS program is non-PIE, so ``addr2line -f -e <program>`` decodes
  each address; a frame inside ``libarts.so`` is decoded with
  ``addr2line -f -e libarts.so <+offset>``;
- mimalloc's own text comes from a rerun with ``MIMALLOC_VERBOSE=1``.  It
  carries a block address and size for some classes only, and it changes the
  timing that produced the error.

In a Debug build the pool's report shows what the pool had mapped, per NUMA
node (see :doc:`../configuration/counters_cfg`).  Every rank prints it once as
its run ends when ``ARTS_REGPOOL_REPORT`` is set, before the counter files are
written; a rank whose pool lock another thread holds then prints one
``[REGPOOL] report skipped`` line instead.  An allocation the pool cannot
satisfy prints it before its fatal error, whatever the variable says.  A
Release build has no report, and the variable does nothing there.

GPU Build
~~~~~~~~~

.. code-block:: bash

   cmake -GNinja .. -DCMAKE_BUILD_TYPE=Release -DARTS_USE_GPU=ON

Verifying the Build
-------------------

Configure a test tree and run the single-node test suite as a smoke check.
``-DARTS_BUILD_BENCHMARKS=OFF`` keeps the tree from also building the
benchmark tree, and ``-DARTS_BUILD_EXAMPLES=ON``, given explicitly, also
turns the examples on in a tree whose cache still holds an earlier OFF:

.. code-block:: bash

   cmake -GNinja .. -DARTS_BUILD_TESTS=ON -DARTS_BUILD_BENCHMARKS=OFF -DARTS_BUILD_EXAMPLES=ON && ninja
   ctest --test-dir . -L single_node --output-on-failure
   ctest --test-dir . -L examples --output-on-failure

Every test should report ``Passed``.
