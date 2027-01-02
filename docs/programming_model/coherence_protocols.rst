.. _coherence_protocols:

Coherence Protocols
===================

.. contents:: On this page
   :local:
   :depth: 2

This page is **normative**. It defines the memory-model contracts an ARTS
build can provide, the coherence protocols that implement them, and the
surrounding design space — both implemented and roadmap.

Memory model, validity, retention and read source
--------------------------------------------------

A *memory (consistency) model* is a contract: it defines which values a read
may legally return, and therefore which programs are valid. A *coherence
protocol* is an implementation mechanism — replica management, admission
control, ownership transfer, write-back — that satisfies some contract as a
consequence of its design. A build selects its protocol along three axes, in
this order: the **validity**, the **retention** and the **read source**. The
validity also fixes the **memory model** the program must satisfy: ``OCR``
(races legal, the runtime orders every conflict it must — implemented by
``VAL``, ``INV`` and ``EXCL``) or ``CDAG`` (the program orders every pair of
a DataBlock's write acquisitions by happens-before, through any release —
implemented by ``FLUSH``; see :ref:`cdag_contract`). The retention says when
a node's ownership goes back, the read source where a reader's copy comes
from:

* ``ARTS_VALIDITY`` selects how a copy stays valid after a write. Under the
  ``OCR`` model, who keeps reader copies valid: ``INV`` (default;
  *invalidation* — reader copies stay valid until a writer's release or
  publish retires every standing copy in an acknowledged invalidation round),
  ``VAL`` (*validation* — each read acquire checks its cached copy's version
  at the serving side and refetches only when stale; readers are never
  blocked, tracked, or invalidated), or ``EXCL`` (*exclusion* — queue-fair
  distributed reader–writer lock per DB; nodes take turns, so no stale copy
  ever exists). Under the ``CDAG`` model the one validity is ``FLUSH``: a
  fetched copy is valid only inside the EDT that acquired it (fetch the whole
  payload at every remote acquire, write it back at every remote RW release;
  see :ref:`flush_protocol`).
* ``ARTS_RETENTION`` selects who starts the ownership's return — what a node
  does with its grant when the last local user finishes: ``PURGE`` (hand copy
  and permission back to the home, unasked, at the node's own idle edge) or
  ``RETAIN`` (default; keep both until another node asks, and let the home
  recall them). FLUSH has no retention — there is no grant to retain, only a
  round trip per release or publish.
* ``ARTS_READ_SOURCE`` selects where a reader's copy comes from: ``HOME``
  (every release and every publish ships the payload to the DB's home, which
  then serves reads)
  or ``OWNER`` (default; the payload stays with the last writer and moves
  only on demand, through directory forwarding). Under EXCL the retention
  fixes it: ``HOME`` with ``PURGE``, ``OWNER`` with ``RETAIN``. FLUSH has no
  read source: it fetches and writes back the whole payload every time,
  unconditionally.

The OCR-model axes span 3 × 2 × 2 = 12 combinations, of which **eight** are
built (the others excluded by the reasons below). CDAG has exactly one
validity — ``FLUSH`` has neither a retention nor a read source — for **nine
build configurations** in total, one build directory each:
EXCL·PURGE·HOME, EXCL·RETAIN·OWNER, {INV,VAL}·PURGE·HOME and
{INV,VAL}·RETAIN·{HOME,OWNER} under OCR, and CDAG·FLUSH.
Everything else is a configure-time ``FATAL_ERROR`` naming the reason:
EXCL·PURGE·OWNER and EXCL·RETAIN·HOME (under exclusion no copy outlives a
write turn, so the payload rides the permission and the retention decides
where it rests: at the home under PURGE, with the last writer under RETAIN),
and {INV,VAL}·PURGE·OWNER (a voluntary return hands back only the permission
while the bytes stay at the ex-owner, so the home still cannot serve a
reader on its own — and shipping the bytes home too is, by definition, the
``HOME`` read source; under ``HOME`` the same return costs no data motion,
which is why PURGE is built there instead — see :ref:`orthogonal_dimensions`).
CDAG pairs with no validity but FLUSH: VAL, INV and EXCL each already order
writers across nodes at run time — a migrating grant for VAL/INV, admission
for EXCL — so under them the program-side write-ordering obligation would be
redundant.

Every rank in a multinode run must use the same build.

.. _ocr_contract:

The OCR contract (reference)
-----------------------------

The contract delivered by the default build (OCR·INV·RETAIN·OWNER) is the
memory model of the *Open Community Runtime Interface*, version 1.2.0, §1.6,
with the ``synchronized-with`` relation completed as in Dokulil, "Consistency
model for runtime objects in the Open Community Runtime", J. Supercomputing
75:2725–2760, 2019 (doi:10.1007/s11227-018-2681-2), which this document
incorporates by reference. The version pin matters: the OCR specification
itself reserves the right to relax its race rules in future versions.

Its skeleton:

* *sequenced-before* orders operations within one EDT (host C semantics).
* *synchronized-with* is established **only through events** (including each
  EDT's completion event). Three release rules apply: (1) all loads/stores by an
  EDT to a DB complete before that DB's release completes; (2) an EDT releases
  **all** of its DBs before its post-slot is satisfied; (3) before an EDT
  explicitly satisfies an event, any DB potentially exposed by that
  satisfaction must be written back and released first.
* *happens-before* is the transitive closure of the two, and defines when a
  write must be visible to a read of the same DB.

A release whose protocol awaits another node's answer (FLUSH's write-back,
the ``HOME`` publish of VAL and INV, INV's invalidation round, a ``PURGE``
hand-back of the grant) completes when the last of its answers has been
handled.  On no cell does the call wait for them, so it may return before the
release has completed: the releasing EDT's later synchronizing operations and
its later operations on the block (those listed in :ref:`the FLUSH section
<flush_protocol>`) take effect only after it has, and an event the EDT
satisfies therefore never exposes bytes whose release has not completed
(rule (3)); under ``INV`` a release completes only once its round has retired
every copy the release made stale, which under ``HOME`` the home acknowledges
and under ``OWNER`` the rank that holds the write grant sees for itself, the
home being told nothing, with no round where that rank finds no such copy.
An EDT that took part in what another announced
through a word of a block holds back every later destroy too, whatever it
destroys, until what was announced has completed
(:ref:`announcing-through-a-word`).
Under ``EXCL`` with ``PURGE`` the call returns at once and nothing acknowledges
the release: the home counts the releasing node's turn until the release's
commit has arrived and its payload has landed, and admits no other access to
the block before then, so every access ordered after the release finds the
bytes the turn wrote (see EXCL below).

``arts_db_downgrade_release`` is OCR 1.2.0's downgrade release
(``ocrDbDowngradeRelease``, Section 2.6.4 of the specification): it turns
an EDT's write hold on a DB into a read hold.  Its write half is a release,
to which rules (1) and (3) apply: every store the EDT made to the DB before
the call completes before the release does, and whatever acquires the DB
ordered after the call sees those stores.  The EDT keeps reading the DB
until the read hold is released; a location no EDT concurrent with it
writes keeps the EDT's view meanwhile.

ARTS adds an entry OCR 1.2.0 does not have, ``arts_db_publish``: the write
half of a release with the hold kept.  Rule (1) applies to it as to a
downgrade's write half, and the write-back of rule (3) is the call's: every
store the EDT made to the DB before the call completes before the publication
does, and a DB so published may be exposed by a later satisfaction while the
EDT still holds it for writing.  A read by an EDT ordered after the call
returns, at every location that no write unordered with the read writes, the
last write that happens-before it.  The EDT may store to the DB again; such a
store is unordered with that read until a later publication of the hold (the
EDT's next publish, its downgrade or its release) is ordered before the
read's acquisition, and until then the read of that location is a racing read
(below).

Data races are **legal** under this contract. Racing writes have defined
semantics; a racing read does not:

* *Non-overlapping rule:* if two unordered EDTs write disjoint 8-byte-aligned
  ranges of one DB, both writes must appear in memory (no write may be masked
  by buffering or whole-block write-back).
* *Overlapping rule:* unordered overlapping writes resolve to one legal
  interleaving at the platform's N-byte store-atomicity granularity (N = 8 on
  AMD64).
* *Racing read:* a read of a word that a write unordered with it may change
  returns an unspecified value, not necessarily one any EDT wrote, because the
  runtime copies payloads plainly.

Access modes are replication directives
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

ARTS deliberately provides only the minimal mode algebra:

* ``DB_MODE_RO`` — "this EDT will not write". The runtime may replicate
  freely. **No isolation is promised**: as in OCR's read-only mode, writes by
  concurrent unordered writers may become visible to the reader. (A remote RO
  acquire happens to receive a copy — a snapshot — but that is a distribution
  artifact, not a contract.)
* ``DB_MODE_RW`` — "this EDT may write". The runtime manages ownership.
* ``DB_MODE_SCALAR`` — the word is a 64-bit value, with no DB access: a number,
  an uninterpreted DB GUID, or ``NULL_GUID`` for a pure control dependence.
  Value delivery extends OCR's control-dependence contract, whose mode is
  OCR's own ``DB_MODE_NULL``. ARTS's ``DB_MODE_NULL`` is no mode of a
  dependence: it marks a slot that holds nothing.

A mode describes a *sharing pattern* the runtime needs for replica management;
it never carries synchronization semantics. An atomic access to a payload word
keeps the program's own accesses to that word free of data races, and nothing
more: a read that races a write still falls under the racing-read rule above,
and the access orders no acquisition, and no access to any other data, after
a release. Between EDTs of one node, for the blocks they both hold for
writing, see :ref:`announcing-through-a-word`. Synchronization is the
exclusive business of events. For this reason ARTS **permanently omits** OCR's two service modes:

* OCR ``Exclusive write`` (a critical-section service embedded in a mode) —
  mutual exclusion is the program's job, exactly as on hardware shared memory.
  EW is a runtime scheduling service, not part of the memory model proper: the
  normative rules of OCR §1.6 never mention it.
* OCR ``Constant`` (an isolation promise embedded in a mode).

The OCR-compatibility shim translates ``CONST→RO``, a translation **exact for
data-race-free programs** and lossy only for racy programs that rely on CONST
isolation; such programs are outside the supported subset (this is a property
of the translation, not a non-conformance of ARTS). It refuses an EW
dependence (``[ARTS] unsupported OCR access mode DB_MODE_EW``, then abort)
rather than translate it: ``RW`` lets the writers on the write-granted node
share the turn, so it would silently drop the interval exclusion an EW program
relies on. A program whose dependences already order its EW writers states
them as RW.

Implementations may be stronger; programs must not rely on it
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Every conforming implementation (all three OCR-model validities of ARTS, and
likewise XSOCR and OCR-Vx) is incidentally *stronger* than the contract in
places — e.g. VAL serializes unordered inter-node RW sessions via
single-owner grants, and remote RO acquires observe an installed-version
copy. These
strengthenings are **never** part of the contract. A program that depends on
them is *non-portable* (it may break on another conforming implementation or
protocol), not invalid. Keeping the contract maximally relaxed preserves
implementation freedom — including future multi-writer merge protocols.

.. _cdag_contract:

The CDAG contract
-----------------

ARTS's second memory model is CDAG, *CDAG with explicit release*. It keeps
the name of Cache DAG Consistency (Landwehr et al., 2017) and its premise
that the application partitions its data to keep concurrent writers apart,
and differs from it in two ways. The original admits only implicit release,
along the edges of the task DAG; ARTS's CDAG admits every release — an
explicit release, a downgrade, or an EDT's completion. And the original gives
a reader the version its last ancestor wrote, its refinement of the read rule
of DAG consistency (Blumofe et al., 1996); under ARTS's CDAG a read unordered
with a write returns unspecified bytes. ``FLUSH`` requires it:

  A write acquisition of a DataBlock is any acquisition in a write mode: an
  EDT dependence in RW mode, or the hold a creating EDT takes when it
  creates the block without ``ARTS_DB_PROP_NO_ACQUIRE``. A program is
  CDAG-valid iff, for every DataBlock, every pair of its write
  acquisitions is ordered by happens-before — one is released (explicitly,
  by a downgrade, or by its EDT's completion) before the other begins.
  Read acquisitions (RO, CONST) are unconstrained: they may overlap writes
  and each other, and a read unordered with a write returns unspecified
  bytes. A publish (``arts_db_publish``) ends no write acquisition and orders
  no other write acquisition after it; it publishes what that acquisition
  wrote so far. A read acquisition ordered after a publication of a write
  acquisition — its publish, its downgrade or its release — reads, at every
  location that no write unordered with it writes, the last write that
  happens-before it; a write that acquisition makes after the last of its
  publications ordered before the read is unordered with the read.
  Granularity is the whole DataBlock; writers to disjoint byte ranges of one
  block are still two write acquisitions. The property is
  placement-independent: where the EDTs run, and where the block is homed,
  do not enter the definition.

Two EDTs that announce through a word of a block they both hold for writing
(:ref:`announcing-through-a-word`) are such a pair, so CDAG excludes the
program, and ``arts_db_sync_before_store`` and ``arts_db_sync_after_load`` give
no order under it.

The word "race" is not used for this model: write-race-freedom at byte
granularity already holds for every OCR-legal program, so it would name
nothing new. A write acquisition that violates the contract is a
*write-write conflict*; two overlapping write acquisitions on a FLUSH build
race their whole-DB write-backs and the last one wins, so the outcome is
undefined, not merely stale.

The lattice of program classes is ``CDAG ⊂ OCR-legal``: every CDAG-valid
program is OCR-legal, but OCR-legal programs that rely on the runtime to
order overlapping writers — whole-DB fan-out writers and disjoint-region
sibling writers — are **outside CDAG** and can silently produce wrong
answers under a build that requires it. A hand-off without a preceding
release is not among them: OCR itself leaves it undefined, since a block's
writes are guaranteed visible through an event only when the block was
released before the event was satisfied (OCR v1.2.0, §1.6, and the
``ocrEventSatisfySlot`` entry of its event API). A creator hold is a write
acquisition: passing a freshly created block to a child in RW without
releasing it first is a CDAG violation regardless of whether the creator
happens to be the block's home, and OCR already demands that release
before the satisfy (§1.6.2(c)).

The model follows from the validity: ``VAL``/``INV``/``EXCL`` implement
``OCR`` (the runtime orders every conflict), and ``FLUSH`` (see
:ref:`flush_protocol`) is CDAG's only validity. ``EXCL`` and ``INV`` under
CDAG would be redundant — both already order writers across nodes at run
time, which is exactly what CDAG asks of the program instead — which is why
CDAG has exactly one validity, ``FLUSH``, and a build gets the model by
selecting that validity.

.. warning::

   CDAG exists to measure the cost of coherence obligations in benchmarks.
   Never use CDAG as a correctness baseline. The experiment driver's
   catalog marks applications whose wiring relies on guarantees outside
   this contract with ``unordered_writes`` (a reason plus file:line — a
   contract-ineligibility declaration, not a bug mask); such a row is
   ``N/A`` on the FLUSH entry only and runs unaffected on every OCR-model
   entry.

A CXL store is reached a different way: on ``EXCL·PURGE·HOME`` the
store a payload rests in between write turns is selectable — the
home's DRAM (default) or CXL memory (``ARTS_USE_CXL``) — with the same
state machine, the same PURGE rule and the same re-fetch every turn;
the two residencies (``ARTS_CXL_RESIDENCY``) differ only in whether an
ownership edge stages a rank-local copy (``STAGED``) or flushes in
place against the store (``DIRECT``). The store is one set of arenas
the first rank creates from the device library; every other rank
attaches to them through the same library's startup handshake.
``ARTS_CXL_REAL`` selects which library answers that API — the
vendored fake library (one host's shared memory, so one run per host)
or the real device library, named by path — and nothing else.

.. _cxl_edge_flushes:

CXL store: the two flushes
---------------------------

A CXL store is not coherent across hosts: a write reaches the store only
when its writer flushes it, and a reader sees it only after reloading its
own copy. The store changes only how a turn's bytes move, at the two
ownership edges: when the right arrives at a node with someone to admit (a
read grant that finds no reader parked is returned at once and flushes
nothing), a *consumer* flush of the block's slot, then the copy into the
working copy (or, where a turn works in the slot itself, the first access);
when the node hands the right back after a write turn, the copy back, then a
*producer* flush of the slot. Each transfer is a plain flush and copy, done
synchronously where
the transfer happens — by whichever thread applies the grant (a progress
thread for a grant from another rank; for a home-local grant, the worker or
progress thread whose request, release or install produced it), before the
grant admits anyone, and by the releasing worker at the zero edge, before
the right leaves. Nothing is deferred to another thread and nothing is
acknowledged beyond the protocol's own release: the acquiring task runs only
after its grant was applied, and the release the home waits on follows that
task. Nothing between the edges flushes, and a read turn's edge flushes
nothing. A recording test (``cxl_edge_flush_order``) pins exactly these two
sites on both residencies; the values are checked by the experiment
driver's cross-entry consensus and on the device itself.

.. _protocols:

The protocols
-------------

Requests per node
~~~~~~~~~~~~~~~~~

The three arms that aggregate a node's acquires (VAL, INV, EXCL) follow one
rule: **a node's read request and its write request do not wait for each
other, and each is closed only by its own answer.**  What the answer of one
serves of the other's waiters differs per arm (the grant's bullet below).

- A node has at most one read request and one write request out per DB.  An
  acquire that finds its axis's request out sends no other: it joins that
  request (a VAL reader joins the node's next one, see below).
- A request is opened by the first acquire of its axis that nothing on the
  node serves, whatever the other axis holds.  A read request is closed by
  its answer, which may bring no payload; a write request is closed by its
  grant.
- A reader that arrives while its node can serve it, by its arm's test
  below, is served there and sends nothing.
- Write permission that reaches the node, a grant, serves the writers parked
  there.  On VAL and on INV it also serves
  the readers parked on the node's read request at the moment it arrives (on
  VAL the request's own and those waiting for the one after it, on INV the
  fetch's), from the copy the grant brought (the node's own copy when it
  brought none because that was already current), before the writers parked
  on the write request run (under ``OWNER`` the grant installs before the
  home confirms it, and its writers run once the home has answered the
  confirmation).  On EXCL it serves the readers parked on the node's read
  request at the moment it arrives too (under ``RETAIN`` the grant is the
  migration that makes the node the DB's owner), as holders of the node's
  write turn with its writers: they read the node's live buffer, as a reader
  that arrives while the node holds the turn does.  Under ``PURGE`` the turn
  ends only with the last of its writers and of these readers; under
  ``RETAIN`` the migration that takes the DB away from the node waits for
  them as for the writers.  On VAL, on INV and on EXCL the grant closes no
  request: the read request stays out, with nobody parked on it, until its
  own answer closes it, and that answer serves none of the readers the grant
  served.  The retentions of EXCL differ in who gives that answer and in what
  a read grant does when it finds no reader parked since the grant: under
  ``PURGE`` the home's read grant closes the request in its own step and is
  returned at once; under ``RETAIN`` the answer is the owner's own, when the
  home's forward of the request finds this node the owner, or a read grant
  from the owner the forward names, which is kept, except that one the home
  marked for return, or that a recall of it overtook, closes the request in
  its own step and is returned at once.
- A node opens a write request only on finding that it holds no write grant
  (on EXCL, no write turn).  A writer that reaches a node holding the grant
  takes its turn there, and so does a writer that parked as the grant arrived,
  after the grant took the writers parked until then: the grant's own service,
  which looks for such writers again before it ends, or the writer itself,
  finding the grant held, serves it on the node, and no second request leaves.
- On VAL and INV the home answers a read request as a read request and waits
  for no EDT of any node to do it, whether an acquire, a start or a release,
  nor for the answer to the requesting node's write request, with one
  exception: under INV with the ``OWNER`` read source it holds a read that an
  owner returned after it shipped the write right until the confirmation of
  that shipment, a message the new owner sends once it has installed the right.
  That shipment can be the one that answers the requesting node's own write
  request, and it is no cycle: the node sends the confirmation as part of
  installing the right, after serving the readers parked on its read request at
  that moment and with no wait for an EDT, and the confirmation releases the
  held read.  On EXCL the home grants a read request only in a read phase
  (below).

The arms differ in what serves a reader at its node and in what answers its
read request:

- **VAL**: the node holds the write right or, under ``HOME``, is the DB's
  home; a reader already parked on the node's read request when the write
  right arrives is served by that arrival (see VAL below).  The answer is a
  snapshot from the home or, under ``OWNER``, from the node the home redirects
  the request to; it brings no payload when the node's copy is already
  current.
- **INV**: the node holds a valid copy or the write right (under ``OWNER``
  from its install, whether or not the home has confirmed it) or, under
  ``HOME``, is the DB's home.  The
  answer is a copy from the home or, under ``OWNER``, from the holder the
  home redirects the request to, which sends the request back to the home
  when it has shipped the write right since, and the home redirects it again
  (as soon as its holder word has moved on, else when the shipment's
  confirmation flips it).  A reader already parked on
  the node's read request when the write right arrives is served by that
  arrival (see INV below).
- **EXCL**: the node holds a write turn, a read grant or, under ``RETAIN``,
  the DB's bytes as their owner; a reader already parked on the node's read
  request when the write turn arrives (under ``RETAIN``, when the migration
  that makes the node the owner arrives) is served by that arrival (see EXCL
  below).  The answer is a read grant, which the home
  gives only in a read phase (see EXCL below); under ``RETAIN`` the owner
  delivers it with the bytes, and when the requesting node is itself the
  owner the home's forward of the request is its answer, which moves nothing
  and serves no reader.

On VAL and INV a parked reader therefore waits only for messages in flight
and for the answer of the home, or of the node the home redirects the request
to (under INV with ``OWNER``, when that node has shipped the write right
meanwhile, for the home to redirect the request again, which is a message and
its handler too), none of which waits for an EDT that can itself be waiting
for an acquire.  Under ``HOME`` the home answers a read from its copy at once,
whether or not the creating EDT has published, and a reader on the home node
reads that copy with no request.  What such an early read returns is
unspecified: a hand-off with no release or publication before it is outside
the contract (release rule (3)), and the creating EDT's first publication
supersedes it on every node.  That is why on those arms an EDT's read
dependences are acquired in parallel, while its write dependences are acquired
one after another in one global GUID order.

On EXCL a read request is granted only in a read phase, which the home opens
once it counts no write turn, so there every dependence, read or write, is
acquired in the GUID order.  The home counts a write turn under ``PURGE``
until the release that ends it, and under ``RETAIN`` until the new owner
confirms the migration that brought it the DB.  A program can observe what
this rule means for each retention of EXCL:

- Under ``PURGE`` (both CXL stores included) a reader whose read request is
  out when its node's write turn arrives is served by that arrival, and so is
  a reader that arrives while the node holds the turn: each runs under the
  turn with the node's writers, and the turn ends with the last writer or
  reader to release.  An EDT that holds a DB's write turn while its acquire
  walk waits for another DB (walks are ordered by GUID and every acquire of a
  walk names a block that exists, so the wait is bounded) therefore keeps no
  reader of its own node waiting, but the readers of other nodes: the home
  grants a read request only in a read phase, and at the end of a turn it
  grants the next queued write turn first, so such a request is granted in the
  read phase that follows the turn and every write turn queued behind it,
  those of write requests that arrive meanwhile included.
- Under ``RETAIN`` the home sends a read request to the owner its lock word
  names: at once when no migration is under way, and otherwise at the
  confirmation that leaves no write request queued (a confirmation that finds
  one starts that request's migration first, so a read request waits for the
  turn of every write request that reached the home before the confirmation
  that leaves none).  A reader whose read
  request is out when its own node's write turn arrives does not wait for
  that confirmation or for the request's answer: the migration's arrival makes
  the node the owner and serves the reader, as a holder under the owner bit
  with the node's writers, as it serves a reader that arrives while the node
  is the owner, and a migration that takes the DB away from the node waits for
  these readers as for the writers.  An EDT that holds a DB's write turn while
  its acquire walk waits for another DB therefore keeps no reader of its own
  node waiting here either, but the readers of other nodes: an owner serves
  them only while none of its writers holds the turn.  The request stays out
  until its own answer closes it: the owner's own answer, when the home's
  forward finds this node the owner, or, when the node has given the DB up
  since, a read grant from the owner the forward names, which serves the
  readers parked on the request since.
  A reader on the owner's node is counted at the owner alone
  and opens no read phase at the home, so a read request that arrives while a
  write turn moving the DB to another node waits for that reader's release is
  held behind that turn.

No write request can trail a legal destroy: its writers are still parked until
its grant, and a destroy issued while an acquire is pending is a program
error.  Nor can a fetch on FLUSH, whose one acquirer is.  On VAL, on INV and
on EXCL a read request can: a read request whose readers the arrival of the
node's write permission served is still out, with nobody parked on it, and
stays out until its own answer closes it; the node's answer to the destroy
waits for that close.  Under INV with ``OWNER`` a read request can also be one
the home holds, when a holder returned it after it shipped the write right: it
waits at the home for the confirmation of the shipment under way.  The node's
answer to the destroy waits for it as for any such request, so the destroy's
round ends only after the read was answered, and none is held when the round
ends.  Under EXCL with ``RETAIN`` a read request can also be one the home
holds through a write phase, or one an owner holds until its writers release:
the destroy answers the first and, at a notified owner, the second (below),
and the node's answer to the destroy waits for it as for any such request.  On
VAL, INV and EXCL a read request that reaches the home after the retire (the
home node's own request included), or a hop of one the home took in (under
``OWNER`` a redirect, on INV a holder's bounce, on EXCL·RETAIN the home's
forward to the owner) that finds the DB retired is answered with a message
that names the block, and the requester judges it.  The retire marks the block
with a tag that names no key, so no lookup finds it, but the block stays in
its route slot until the round ends, and a read request that reaches the home
in that window finds it there, retired; one from another rank that reaches the
home after the round has ended finds no block and waits there like any other
message (see below); a legal program sends none, since the node's answer to
the destroy, on which the round waits, follows the close of its read request.
Under EXCL·PURGE the block is also torn down, before the retire, once the
destroy has marked the home's lock word and nothing is counted on it: a read
request that reaches the word then is answered the same way.  Under
EXCL·RETAIN the destroy marks the word before anything is retired, and the
home stays installed until the word's counts have been answered (below): a
read request that reaches the marked word is answered the same way, whatever
the word counts.  A request that readers are parked on, which only a program
outside the destroy contract produces, ends the run there, with an error
naming the block.  A request that nobody is parked on, which a legal destroy
leaves on VAL, on INV and on EXCL as above, is closed with no error, and the
node's answer to the destroy follows.  Every other request or hop of the three
arms that finds no block at a rank other than the block's home ends the run at
the rank that meets it, with an error naming the block, as a write request
does and, under EXCL·RETAIN, a forward of a migration to the owner.  At the
block's home a request or hop that finds no block waits instead: for the
install of the block when it reached the home before the block's create did,
or, once the block is retired, for the round's end, which sends it on by the
name, and then for the next block installed under the name or the end of the
run.  A write request that reaches the home's lock word once the destroy has
marked it is refused and answered nothing under EXCL·PURGE, once nothing is
counted on the word, and ends the run under EXCL·RETAIN, whatever the word
counts; one that arrives after the retire finds no block and waits at the
home.

Every arm answers a destroy the same way.  The home owes one answer round,
which one destroy of the block begins: the begin is one atomic step on the
word that holds the round's owed units, and it fails once a round has begun,
open or ended, so a second destroy never opens a round again and charges no
unit.  The frame that wins the begin takes one count of its descriptor for the
round, owes one unit for its own frame (under EXCL·RETAIN one more, for the
retire) and charges one unit for each remote rank it notifies before it sends
that rank its notice.  The home's retire is a step of its own: it marks the
block with a tag that names no key, so no lookup finds the block and no handle
of it is live, and the block stays the value of its route slot until the round
ends; where the step falls depends on the arm.  Under VAL, INV and FLUSH the
destroy's frame begins the round, retires the home and then notifies, in that
order.  Under EXCL·PURGE the frame that reaches the marked word's zero edge,
the destroy or the last release, does the same three in the same order.  Under
EXCL·RETAIN the destroy's frame begins the round first, before the mark and
before any notice, and the retire is the step that empties the marked word,
which can fall while that frame is still sending its notices.  The notice
carries the home's token, which only the home interprets; each notified rank
echoes it in one answer, whether its lookup of the block hit or missed, and
the answer, or the frame's own last step, consumes one unit.  The unit that
takes the owed units to zero ends the round: it takes the block out of its
route slot, sends on what waits on the slot by the block's name, drops its
descriptor count and gives the block's name back, in that order, and no step
that leaves them above zero touches the descriptor again; the begin stays
spent once the round has ended.  The round's count is independent of the arm's
other counted items (an invalidation round's acknowledgments, a baton, or on
VAL and INV a write grant's confirmation), which keep their own counts and can
end before or after it.  Under EXCL·RETAIN the retire's unit is consumed by
the step that retires the home, which waits for what the lock word still
counts: the round ends after every migration's confirmation and every read
grant's return.

Under EXCL·RETAIN the home's lock word counts what the home still owes: ``w``,
each write request whose migration the new owner has not yet confirmed, and
``r``, each read request the home took in until the read grant that answered
it (or the owner's own answer to a request of its own node) is returned, a
return that names the home by the token the serve carried.  The destroy
begins the round and then marks the lock word, which keeps both counts, and
the home stays installed, still found by name, until every count has been
answered: the step that takes the marked word to zero counts (a confirmation,
a return, the cancel of a read grant that a notified node's answer or the
home's own step reports, the answer GONE of a read request the home held, or
the destroy's own frame when the mark found none counted) retires the home and
consumes the round's retire unit, so a confirmation or a return that trails the
destroy still finds the home.  The marked word counts no
request that reaches it.  A read request that reaches it is answered GONE, and
so is each read request the home counted before the mark and holds through a
write phase, with its count taken from ``r`` in the step before the answer.
A write request that reaches the marked word ends the run, and so does a
second destroy of the block that finds the home live, at its own begin of the
round, before it reaches the word.

The destroy closes each read grant counted in ``r`` once, by that return or by
its notice's cancel: the node that holds the grant with its return still owed
ends it without returning it and reports it in its answer (the home does the
same, in its own frame, for a grant its own node holds), and the home takes
one from ``r`` for it.  A notified node first retires its cache.  It then, in
one step, cancels the read grant it holds or, with its read request out,
defers its answer to that request's close: the owner's own answer, a read
grant (which admits no reader, and goes back at once) or GONE closes it and
sends the answer.  It then answers GONE each read the home forwarded to it
that it has not served, and returns the home's count of each.  A read forward
that reaches a node after its retire is answered the same way.

FLUSH aggregates no fetches: a fetch belongs to one EDT and is answered before
that EDT runs, so none can trail a legal destroy.  Its destroy, which has no
request axes, still uses the home token and the round's count for the notice's
answer, so the home line stays in its buffer until the last answer.

VAL — versioned snapshots, externally ordered updates
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

*Status:* implemented (``libs/src/core/coherence/val/`` — ``arbiters.c`` +
``home.c`` + ``owner.c``, plus the shared grant plane ``coherence/grant.c``);
selected by ``-DARTS_VALIDITY=VAL``, read source by
``ARTS_READ_SOURCE={HOME,OWNER}`` (default ``OWNER``).

The name is used in McKenney's sense: **readers are never blocked and never
invalidated**. A reader acquires a versioned snapshot and proceeds on it;
updates install new versions without disturbing readers in flight. The update
side's ordering comes from *outside* the read path: write access is granted to
at most one node at a time via a single-owner grant. Within the owning node,
multiple RW acquirers share a local buffer, so intra-node writes are
multi-writer (hardware cache coherence keeps them consistent). A remote RW
acquire asks the DB's home for the grant. Under ``RETAIN`` the home queues the
request and names the requester to the current owner, which, once its last
local writer has released, ships the grant to the requester directly, with
the payload unless the requester's copy is current. Under ``PURGE`` no owner
is asked: a holder hands the grant back to the home when its last local
writer finishes, and the home serves the queued request from the payload that
hand-back left there (the permission alone when the requester's copy is
current). This serializes inter-node writes — the OCR non-overlapping rule
holds because intra-node concurrent writes are hardware-coherent and
inter-node ones never overlap in time. On a run of several ranks a
release bumps the version of the buffer its node's writers wrote and, under
``HOME``, sends the payload to the home from any other node.
``arts_db_publish`` does exactly that and keeps the hold, so a reader's next
validation finds the newer version; nothing is sent under ``OWNER``. Under
``HOME`` the home acknowledges the payload. The call does not wait for that
and returns at once, with ``RETAIN`` and with ``PURGE``. Its payload leaves in
one of the node's publishes of the block: at once; after the home has answered
an announce, when the node holds no credit for a landing in the home's copy;
or, when the node already has a publish of the block under way, in that one or
in the one that follows it. So the payload may still be on its way out of the
node after the call. The releasing EDT's later synchronizing operations and
its later operations on the block take effect only after the acknowledgement
has been handled (the operations listed in :ref:`the FLUSH section
<flush_protocol>`); with ``RETAIN`` the hand-on of the grant that a release
owes a revocation follows the acknowledgement too, so the grant never moves
ahead of the bytes. With ``PURGE`` the hand-back of the write right that the
release taking the rank's last hold owes follows the same rule: it travels on
the release's own publish when that release sends the publish itself, and
otherwise leaves as a message of its own once the publish that carried the
release's bytes, if it had any, has been acknowledged, so it never moves ahead
of the bytes either. The call does not wait for the hand-back's answer, and
the operations above take effect only after the release's last answer has been
handled: the acknowledgement or, for a hand-back that left as a message of its
own, the home's answer to it.

The correspondence to canonical RCU is the read-side regime: updaters
serialized outside the read path, readers proceeding on possibly-stale
versions, old versions reclaimed only after their readers drain (refcounted
snapshot buffers standing in for grace periods). Two mechanics deliberately
diverge: updates are applied **in place** rather than copy-on-update —
versions materialize at *serve* time, as reader-bound copies (copy-on-read) —
and reads are consequently **not version-atomic**: a snapshot copied
concurrently with an in-place write may carry mixed content, down to a word
read partly before and partly after the write; only a reader unordered with
that write receives such a snapshot, and the value of its racing read is
unspecified.

Reader-side invalidation — in any form — is a **non-goal** of this validity:
read-mostly cases where a lock or invalidation protocol wins are a philosophy
difference, not a defect. RO snapshot serving is deduplicated by a per-rank
``cached_version`` ledger (a monotonic floor of what each rank's cache holds,
credited by serves, by the home's publishes under ``HOME``, and by the
releaser/shipper itself under ``OWNER``): a request from a rank whose ledger
already matches the master version receives a header-only, no-data reply.

Request combining layers on top of this dedup: at most one snapshot request
per DB and rank is in flight. A read acquire that finds one outstanding
parks, and the readers parked when it completes share the next request and
its response; a reader is never served by a request sent before it parked,
whose response may predate the releases it is ordered after. The node's
write request changes none of this: a reader opens or joins a read request
whether or not the write request is out, and the answer to a read request
opens the next one for the readers parked meanwhile. The write permission
that answers the write request does serve the readers parked at the time it
arrives, the read request's own and those waiting for the next one, in one
step and from the copy it brought (the node's own copy when it brought none
because that was already current): before the writers parked on the write
request are woken, and under ``OWNER`` before the node confirms the
permission to the home, whose answer starts those writers. No release that a
parked reader is ordered after is newer than that copy, so a reader the
permission serves misses no release it is ordered after. It reads the node's
live buffer, as a reader that arrives while the node holds the permission
does. The read request stays out and is closed by its own answer, which serves
none of those readers and opens the next request only for the readers that
parked after the permission served. A reader that arrives while the node holds
the permission is served from the node's copy and sends nothing; one that
arrives as the permission does, having found the node without it, parks as
any reader does: the permission serves it if it is still parked when the
permission serves, and otherwise the answer to a read request sent after it
parked does, or a later permission; one that arrives after the permission has
left the node, while the earlier read request is still out, joins the next
request as before, and is served by the answer to the request that the
earlier one's answer opens or by the next permission to reach the node,
whichever comes first. Every remote read-only
acquire combines. It is orthogonal to the retention and the read source, and
it is how the validation pull path suppresses duplicate concurrent requests,
as every other message class does structurally (parked acquires under
EXCL/INV, batched invalidation rounds, publish flights).

INV — write-invalidate, durable reader copies (default)
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

*Status:* implemented (``libs/src/core/coherence/inv/`` — ``arbiters.c`` +
``directory.c`` + ``engine.c`` + ``home.c`` + ``owner.c``, plus the shared
grant plane ``coherence/grant.c``); selected by ``-DARTS_VALIDITY=INV`` (the
default), read source by ``ARTS_READ_SOURCE={HOME,OWNER}`` (default
``OWNER``).

The mirror of VAL: there a reader checks its copy's validity, here the
*writer* keeps reader copies valid. A reader's copy is durable — holding the
copy is the permission to read it, so a repeated read on that node is a pure
local load with no message, no atomic update, and no version comparison; a
copy dies exactly one way, when an invalidation arrives, and its storage then
goes back to the pool once nothing uses it. In exchange, every RW
release, and every ``arts_db_publish``, completes only after an *invalidation
round* covering it has closed: the rank that runs the rounds snapshots its
list of the nodes that may hold a copy (one bit per node, set before a copy is
served, so it safely over-approximates who might hold one), multicasts an
invalidation, and collects an acknowledgment from every target; concurrent
releases may be covered by one round. Two cases need no round. On a run
of one rank no other node can hold a copy. On a run of several ranks under
``OWNER``, one that finds no copy on any other node and no round of the block
under way has nothing to retire, and is complete when its call returns, unless
it had to wait for an earlier operation of its EDT (below). Write
ownership is the same migrating grant VAL uses, and the sharer plane is
deliberately **version-free** — a versioned sharer plane would already be
halfway to VAL. Under ``HOME`` the home keeps that list, its sharer roster, and
runs the rounds; each release or publish additionally sends the payload to the
home from any other node, which then serves reads, and the call does not wait
for the round: the home acknowledges the release once the round has
retired every copy the release made stale, and the releasing EDT's later
synchronizing operations and its later operations on the block take effect
only after that acknowledgement has been handled and, under ``PURGE``, when
the release hands the write right back, the answer to the hand-back too (the
operations listed in :ref:`the FLUSH section <flush_protocol>`).  A release or
publish issued on the block's home rank runs the round inside its call when it
starts a publish of its own (the rank has none of the block under way) and no
thread is running a round of the block, and when that round finds no copy to
retire it has completed when its call returns; any other, one covered by a
publish of the rank already under way or by the one that follows it, or one
that meets a round in progress, is completed by the thread that finishes the
round covering it.  The thread that finishes a round on that rank, a
releasing call or a progress thread, handles the acknowledgements of the
releases and publishes of that rank the round covers, and so runs the
operations held behind each of them, those of other EDTs on the rank
included.  A release or publish of a block with no bytes sends nothing under
``HOME`` and no round covers it: it has completed when its call returns or,
under ``PURGE`` when the release hands the write right back, when the answer
to the hand-back has been handled.

Under ``OWNER`` the list and the rounds belong to the rank that holds the
write grant, the owner.  The home is a pure directory: it names the owner,
with a number that each migration of the grant advances, redirects reads to
it and holds the ones an owner returns, and it keeps no list of copies (it
notes the nodes that ask for the block only so that a destroy reaches every
cache).  The owner records every node it serves a copy to before it serves it,
so its list over-approximates who may hold one.  On a run of several ranks a
release or a publish bumps the version of the owner's buffer and joins the
round of the owner's own rank, which snapshots that list, sends an
invalidation to each node on it and collects their acknowledgments, and the
home is told nothing: the call returns, and the releasing EDT's later
synchronizing operations and its later operations on the block (those listed
in :ref:`the FLUSH section <flush_protocol>`) take effect only after the round
covering the release has retired every copy the list named.  A release or a
publish that finds the list empty, no round of the block under way and none of
its EDT's earlier operations still waiting has nothing to retire: it is
complete when the call returns, with no round.  One that had to wait behind
such an operation joins a round all the same.  The hand-on of the write right
that a revocation asks of a release follows the round too, so the right never
leaves ahead of it.  A target acknowledges to the owner when it has retired
its copy (or holds none) or, when its own read of the block is still on its
way, after that read's answer has served the readers parked on it.
A round that finds no copy on the list is finished by the thread that ran
it; any other is finished by the progress thread that handles its last
acknowledgment, and the thread that finishes a round runs the operations held
behind each release the round covers, those of other EDTs on the rank
included.

A migration of the write right takes it from the owner to the node that asked,
owner to owner without passing through the home, with the payload unless the
new owner's copy is the current one or the block has no bytes to send, and
with the owner's list as a trailer on the grant's answer: one word for each 64
ranks of the run, the old owner's own rank added, since its copy is a sharer's
from then on.  The new owner installs the grant, serves the readers parked on
its fetch, merges the trailer into its own list (a node it already lists stays
listed), takes its own rank out of the list and confirms the migration to the
home.  The grant and the confirmation carry the number of the new owner's
tenure, one more than the old owner's.  The home writes the new owner and that
number into its holder word, unless the word already names a newer tenure,
redirects the reads it holds to the new owner and answers the confirmation, and
the new owner's writers run once that answer has arrived; the new owner's first
round retires every copy on the merged list.

A read that the node cannot serve takes three messages, the node's request to
the home, the home's redirect to the owner its holder word names (with the
word's number) and the owner's answer, fewer when two of the three ranks are
one; the owner records the node on its list and answers from its bytes as they
are, while it holds the write right, whether or not the home has confirmed
it.  An owner that has shipped the right since the redirect was sent returns
the read to the home, with the number the redirect carried, which is up to two
messages more.  The home redirects a returned read again, to the owner its
holder word then names, when that word differs from the owner and number the
read came back with; otherwise the shipment the owner began is still to be
confirmed, and the home holds the read until the confirmation flips the holder
word, then redirects it to the new owner (in the confirmation's handler, or in
the handler that held the read when the flip came in between).  What the home
waits for is that confirmation, a message and its handler, and the shipment it
confirms may be the one that brings the grant to the reading node itself.  The
number is 15 bits wide: the design assumes that a returned read does not stay
in flight across 32,768 migrations of its block, nor a confirmation across
16,384.

A reader on this cell is served by its node's own copy (a valid copy, or the
write right held), by the arrival of the node's write permission while the
reader is parked, or by the answer to the node's fetch, which the owner the
home last redirected the request to sends, whether the home redirected it on
the request, again when a return found the word moved on, or when a
confirmation released the read it held.  A read the program has not ordered
after a release of the block takes whatever copy it meets, the node's or the
owner's live buffer, which the owner's writers may be writing, and its value
is unspecified.  A release sends two messages for each node on the owner's
list, an invalidation and its acknowledgment, and none when the list is empty.

Request combining on INV is one fetch per DB and rank.  A read acquire that
the node cannot serve (by the test above) parks on the fetch that is out, or
opens one, whether or not the node's write request is out; the answer to the
fetch serves the readers parked on it and closes it, leaving the copy valid
until an invalidation retires it (a fetch that an invalidation round met while
it was out serves its readers once and leaves no copy).  The
write permission that answers the write request also serves the readers parked
on the fetch at the moment it arrives, in one step and from the copy it
brought (the node's own copy when it brought none because that was already
current): before the writers parked on the write request are woken (under
``OWNER`` the permission installs before the home confirms it, and the
writers wake at the answer to the confirmation).  No
release that a parked reader is ordered after is newer than that copy, so a
reader the permission serves misses no release it is ordered after.  It reads
the node's live buffer, as a reader that arrives while the node holds the
permission does.  The fetch stays out and is closed by its own answer, which
serves none of the readers the permission served: it serves those that parked
after the permission served, installs its bytes only where they are newer than
the node's own copy, and closes the fetch.

A reader that arrives while the node holds the write right (under ``OWNER``
from its install, whether or not the home has confirmed it) or a valid copy
(or, under ``HOME``, is the block's home) is served from the node's copy and
sends nothing.  Any other reader parks on the fetch, or opens it, and is
served by whichever comes first, the answer to the fetch or a write permission
that reaches the node while it is still parked: a reader the permission found
parked is served by the permission, one that the fetch's answer took before is
served by that answer, and one that parks after the permission served, because
its test for the right ran before the permission was installed or because it
arrives once the permission has left the node, is served by the answer to the
fetch it joined or by the next permission to reach the node.  INV has no next
fetch, so such a reader joins the fetch if it is still out, is served from the
copy the fetch made valid if the fetch has closed, and opens a fetch of its
own if the fetch has closed and the copy has since been dropped.  A reader that
joins the fetch after the permission left misses no release it is ordered
after either: while a fetch is out the node keeps its own buffer, at its last
release's version or newer, over which an answer stamped no later installs nothing (a block with
no bytes has no buffer, and no bytes to miss), and another
node's release completes only after the answer to a fetch its invalidation
round found out has served that fetch's readers.  A program can observe what
the permission leaving the node means for each retention of INV (the ``OWNER``
read source has ``RETAIN`` alone):

- Under ``PURGE`` the right goes back to the home when the node's last write
  hold is released, so a reader that arrives once it has gone back, while the
  fetch is still out, joins that fetch; until then a reader reads the node's
  copy.
- Under ``RETAIN`` the node keeps the right after its last writer's release
  until another node's write request revokes it, so a reader that arrives
  meanwhile reads the node's copy and sends nothing, and one that arrives
  after the right has shipped joins the fetch if it is still out.

EXCL — queue-fair distributed reader–writer lock
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

*Status:* implemented (``libs/src/core/coherence/excl/`` — ``arbiters.c`` +
``directory.c`` + ``purge.c`` + ``retain.c``); selected by
``-DARTS_VALIDITY=EXCL``, retention by
``ARTS_RETENTION={PURGE,RETAIN}`` (default ``RETAIN``).

Each DB carries a distributed reader–writer lock whose authoritative state is
a single 64-bit ``lock_state`` word on the home rank: shared read grants
overlap and a write grant excludes every other node, in the tradition of
queue-based reader–writer synchronization (Mellor-Crummey & Scott).  The lock
is granted to nodes, not to EDTs: on the node that holds the write grant, its
writers share the turn, as on the node-exclusive arms, and a reader that
arrives while the node holds the turn joins it (a write grant covers reads);
a reader whose read request was already out when the turn arrived joins it,
the grant's arrival serving it (under ``RETAIN`` the arrival of the migration
that makes the node the owner; see `Requests per node`_).
With ``edt_steal`` an EDT that holds a block stays on its node in this
protocol for now: moving it with its holds, as the other protocols do, is not
implemented here yet.
Priority between read and write grants is decided at the phase boundary, not
on arrival, and the arm has two biases, the same under both retentions.  At
the end of a write turn (the release that ends it under ``PURGE``, the
confirmation of the migration that brought it under ``RETAIN``) the next
queued writer is granted before the readers held behind it, so a chain of
queued writers is served before any held reader.  A reader arriving during a
live read phase is granted immediately rather than queued behind a waiting
writer, which takes the lock at the transition that ends the read phase. The
read phase therefore ends only
when its readers do, so a workload whose readers re-read without pause can hold
writers off for as long as it keeps a read outstanding — the deliberate
throughput bias of this arm, and the fairness exposure the adversarial suite
measures. Data ships with the grant, in the style of entry consistency — the
consistency actions are scoped to the DB whose lock is being acquired.
EXCL satisfies the OCR contract, and across nodes it is strictly stronger: a
reader on a node that holds no write grant is isolated from writers by
admission, not by promise.  It serves as the lock-philosophy point of the
design-space comparison.

Because no copy outlives a write turn, permission and payload are one token
here, and the retention decides when that token goes back — and so where a
reader's copy comes from: the home under PURGE (EXCL·PURGE·HOME), the last
writer under RETAIN (EXCL·RETAIN·OWNER). Under
``PURGE`` the release that ends a node's turn sends the payload to the home
and returns the grant, making the home canonical; the next turn re-requests
and re-fetches. The call does not wait for the home. A hold whose grant named
a landing in the home's copy PUTs the payload there and sends the commit that
returns the grant; a hold that never received a grant (the turn a create on
another node than the home seeds) has a landing in the home's copy only when
the home's answer to the create has brought one (it carries the home's buffer
as the creator's first credit, and nothing waits for it), so a call that finds
none announces the release, and the payload and the commit follow the home's
answer, which names one. The home counts the releasing node's turn until the
commit has arrived and its payload has landed, and admits no other access to
the block, its own node's included, before then. Where the payload rests in a
CXL store the release flushes the turn's bytes to the store before the right
leaves (:ref:`cxl_edge_flushes`) and sends no payload. Under ``RETAIN`` a
release with nothing pending sends nothing: the home stays a pure directory
naming the holder (callback-locking style — it recalls the grant when another
node asks), and a second local write turn costs no traffic.

A downgraded hold is a reader of its node's write turn: the downgrade
counts the EDT as a reader of the turn before its write release, and
changes no phase at the home.  Under ``PURGE`` the turn therefore ends at
the first instant after the downgrade at which the node holds nothing, a
same-rank acquisition that arrives while any hold is live joins it, and
another node's acquirers wait for that end.  Under ``RETAIN`` a same-rank
acquisition joins the turn in the same way, and another node's readers are
served from the resident copy as soon as no writer of the node is live
(unless a writer was queued ahead of them); such a serve gives up the node's
write permission, after which a writer of the node takes the turn back
through the home while the read hold lasts, and the bytes stay resident,
holding any migration, until the node holds nothing.

``arts_db_publish`` does nothing on this validity: a reader on another node is
admitted only once no node holds the write turn, so it reads the hold's
stores whenever they were made, and a reader on the holder's node reads the
buffer the writer writes.

.. _flush_protocol:

FLUSH — fetch at acquire, flush at release (requires CDAG)
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

*Status:* implemented (``libs/src/core/coherence/flush/flush.c``); selected
by ``-DARTS_VALIDITY=FLUSH``, whose programs must satisfy the
CDAG model (see :ref:`cdag_contract`). No retention and no read source:
every remote acquire fetches and every remote RW release or publish writes
back, unconditionally.

.. list-table::
   :header-rows: 1
   :widths: 20 40 40

   * - Event
     - Home rank
     - Other rank
   * - Acquire (RO or RW)
     - Pointer to the home line, in place (materialised at first use if the
       create took no hold)
     - Allocate a private copy of ``db_size`` bytes, ask the home; the home
       PUTs the line into it and the EDT resumes on the copy
   * - Release RO
     - Nothing
     - Drop the copy
   * - Release RW
     - Nothing (writes were already in place)
     - PUT the copy into the home line, send the commit and return; the
       home's ACK, once handled, drops the copy (a rank that holds no credit
       announces first: see below)
   * - Publish
     - Nothing (writes are already in place)
     - Write the copy back as a Release RW does, and keep it as the EDT's
       write copy
   * - Downgrade
     - Nothing; the EDT goes on reading the line
     - Write the copy back as a Release RW does, then keep it as the EDT's
       read copy until the read hold is released

No versions, no per-rank ledger, no header-only replies, no request
combining, no write combining, no grant, and no counters that gate anything:
every remote acquire moves the payload and every remote RW release or publish
moves it back, one round trip each.

A write-back writes through a credential for the home's line that its rank
holds, which the home's ACK of the previous write-back refills.  A write-back
that finds no credit first sends the home an announce and does not wait for the
home's CTS, which always carries one: the PUT and the commit follow it.  The
announce's sender holds the block, so its home has installed it or, when the
create that made the block has not yet arrived there, holds the announce until
it does, and a home that cannot name its line ends the run rather than answer
without a credit.  A write-back whose CTS arrives with no credit is a runtime
defect and ends the run.  An ACK whose refill is 0 (a home not live, or a line
it cannot name) leaves no credit, so the rank's next write-back sends the
announce.

No worker waits for the home during a write-back: the call sends the PUT and
the commit, or the announce when the rank holds no credit, and returns without
waiting for an answer.  The ACK refills the credit and, for a release, drops
the copy.  Until the ACK has been handled, the releasing EDT's later
synchronizing operations (a satisfy, a dependence registration, an EDT create,
another EDT's destroy, its own completion) and its later operations on the
block (a later release, downgrade or publish of it, its destroy) do not take
effect: the runtime holds them, in program order, and runs them once the ACK
has been handled.  An operation that only obtains something (a data-block or
event create, a GUID reservation) is not held, and neither is a release of
another block or a destroy of another block or of an event, unless an earlier
operation of the EDT still held names the same block or event.  A run's end
does not wait for the ACK: when the end overtakes it, the operations held
behind the write-back never run.

A private copy per EDT, rather than one shared line per rank, closes a
lost-update window: with a single shared line, an RO fetch issued before a
same-rank RW acquire could land after that RW EDT has started writing and
overwrite its in-progress writes, and nothing short of tracking in-flight
fetches would prevent it. A per-EDT copy has no such window and needs no
extra state. It is also the software analogue of a consumer flush
(invalidate, then reload from the pool): a hardware cache gives a same-node
reader no free hit either — same-rank readers and writers of one block do
not share bytes on a non-home rank, while on the home rank they all use the
line in place, exactly as they would use a pool.

The home keeps a sharer bitset — ranks that ever fetched the line, were told
its credential or were given an EDT that writes the block — used only by
destroy fan-out; it is lifecycle bookkeeping, not coherence state; the
destroy's round holds the home's descriptor, and so its line, until every
sharer notified has answered. FLUSH
also serves as the no-optimization baseline against the OCR-model protocols;
it is a different mechanism from the CXL store described above, which lives
entirely inside ``EXCL·PURGE·HOME`` and keeps that configuration's own state
machine.

Rejected arms
~~~~~~~~~~~~~

* **MRSW** (multi-reader, single *global* writer; version-isolated reads) —
  the design point the original Cache DAG Consistency maps to, a globally
  single-writer admission whose readers see their last ancestor's version
  (see :ref:`cdag_contract`). Its extra strength over VAL (forbidding even
  node-interleaved writer overlap, and reducing the parallelism of programs
  that exploit OCR's non-overlapping rule) buys no benchmark insight for its
  maintenance cost. A mirror of the VAL engine with that admission is kept in
  ``archive/coherence-mrsw/``.
* **SRSW** (fully serialized single-reader/single-writer) — never built;
  useful only as a debug lower bound, and EXCL already serializes nodes.

.. _orthogonal_dimensions:

Orthogonal protocol dimensions
-------------------------------

The implemented axes fix nine points in a larger design space. The following
dimensions are orthogonal to each other; entries marked *roadmap* are
documented options, not commitments.

Read source
~~~~~~~~~~~

Where does a reader's copy come from — where does the canonical payload rest
between write turns? Live under INV/VAL (``ARTS_READ_SOURCE``):

* **HOME** (write-through at release) — the payload returns to the DB's home
  at every RW release and every publish, and the home acknowledges it; the
  home always holds a current copy and serves reads. Under VAL and under INV
  the call returns without waiting for the acknowledgement, the payload
  possibly still on its way out of the node, and the releasing EDT's later
  synchronizing operations and its later operations on the block take effect
  only after the acknowledgement has been handled, and, under ``PURGE``, when
  the release hands the write right back, the answer to the hand-back too (the
  operations listed in :ref:`the FLUSH section <flush_protocol>`); under INV
  the home sends the acknowledgement once the invalidation round covering the
  release has retired every copy the release made stale. Trades release-side
  flush bandwidth for one-hop reads.
* **OWNER** (default) — no payload moves at a release or a publish: the
  canonical payload stays with the last writer, and the home directory
  forwards requesters to the owner. Trades a forwarding hop on first access
  for zero flush traffic while ownership is reused.

Under EXCL the retention fixes this axis: no reader copy outlives a write
turn, so a per-release flush would have nobody to serve, and the payload
instead rides the permission — it rests at the home under PURGE (``HOME``)
and with the last writer under RETAIN (``OWNER``).

Retention
~~~~~~~~~

When does the write grant go back? Live under EXCL (``ARTS_RETENTION``),
and — since it governs the same migrating grant — under ``HOME`` in VAL/INV
as well:

* **PURGE** — the holder returns copy and permission unasked, at its own
  idle edge (the moment its last local writer finishes); the home never
  sends a holder anything to make this happen.
* **RETAIN** (default) — both stay until another node asks; the home recalls
  them on demand (callback-locking style), so a repeated local turn is free.

Under EXCL no reader copy outlives a write turn, so payload and permission
are one token and this axis alone decides when it returns — see the EXCL
description above for the mechanics.

Under VAL/INV the ``HOME`` read source already moves the *payload* at every
release, so PURGE there is a decision about the *grant* alone, layered on
top of that:

* Every grant transfer, in either direction, passes through the home — a
  holder never sends another holder a revocation, and, unlike RETAIN, never
  receives one from the home either. An idle holder hands the grant back on
  its own; a node that wants the grant, the one that handed it back included,
  queues at the home like any other requester, and a node that holds it asks
  for nothing.
* Because the payload already reached the home on the release that made the
  holder idle, the permission's return costs no data motion — only a
  metadata handoff. This is exactly why PURGE is built with ``HOME``, where
  that holds, and refused with ``OWNER``, where it does not (see the
  combination list above).
* The return travels on the write-through publish of the release that takes
  the rank's last hold when that release sends the publish itself, at no
  extra message cost; otherwise the rank's last release sends a standalone
  return once the publish that carried its bytes, if it had any, is
  acknowledged. Either path lands the grant back at the home, which serves
  the next request from there — a new holder never talks to the one before
  it. The release's call waits for neither path, and the release completes
  when the return's answer has been handled (the acknowledgement of the
  publish it rode, or the home's answer to the standalone return).
* A grant request carries the requester's already-installed buffer version.
  When it already matches the DB's canonical version — the common case for
  a rank re-acquiring a DB it already holds a current copy of — the home
  grants permission only, with no payload in the reply.

Under ``OWNER`` the retention is RETAIN in every validity: a voluntary return
there would hand back only the permission while the canonical bytes stay at
the ex-owner, so the home still could not serve a reader on its own — and
shipping the bytes home too is, by definition, the ``HOME`` read source.

Propagation strategy
~~~~~~~~~~~~~~~~~~~~

How does fresh data reach readers?

* **Pull-on-acquire** (current VAL) — the acquirer pulls a versioned snapshot
  from the serving side; stale replicas are never invalidated, they simply
  age out when re-acquired. One round trip per (non-deduplicated) acquire.
* **Invalidate-then-reread** (current INV) — stale copies are retired by
  the writer's release-time round; a surviving copy is read with no message
  at all, and a retired one is re-fetched on the next acquire.
* **Ship-with-grant** (current EXCL) — data travels with the lock grant;
  admission control makes staleness impossible by construction.
* **Update-and-push** (roadmap) — the releasing node proactively pushes the
  new value to current readers. Eliminates the pull round trip when the same
  DB is re-acquired RO by many readers in succession; costly if the push is
  discarded. Aggregation-style RO improvements are the accepted evolution
  path for VAL (never reader invalidation).

Directory / ownership
~~~~~~~~~~~~~~~~~~~~~

Where does coherence bookkeeping live?

* **Fixed home** (all current arms) — each DB has a designated home rank
  (set at creation; encoded in the GUID rank field). The home holds the
  authoritative directory entry (VAL: grant directory; INV: grant
  directory, plus the sharer roster under ``HOME`` and, under ``OWNER``, the
  holder word — the owner's rank and a number that each migration advances,
  sent on a redirect and compared with the number a returned read echoes,
  never deciding whether a copy is valid — and the reads held for a
  confirmation; EXCL: ``lock_state``; FLUSH: the canonical
  payload itself — the home line). Simple and
  predictable; the home can become a hot-spot for highly shared DBs.
* **Migratory owner** (the current ``OWNER`` read source:
  {VAL,INV}·RETAIN·OWNER and EXCL·RETAIN·OWNER) — the
  payload (and, under VAL, the per-rank serving ledger; under INV, the list of
  the ranks the owner served, which its rounds retire) migrates with the
  write grant; the home keeps only directory state and forwards requesters.
  Full pointer-forwarding migration (home consulted only on miss) remains
  roadmap.
* **Hierarchical NUMA/cluster** (roadmap) — directory partitioned into
  levels (intra-socket, inter-socket, inter-node), exploiting locality to
  reduce long-distance traffic.

Read consistency
~~~~~~~~~~~~~~~~

What version of the DB's contents does a reader observe?

* **Position-dependent** (current VAL) — a reader co-located with the owner
  binds to the live shared buffer, a reader parked on its node's read request
  when the node becomes the owner included; a remote reader receives an
  installed-version snapshot copy. Both are legal under both contracts.
* **Durable-copy** (current INV) — a reader's copy stays legal until an
  invalidation retires it, so every re-read between two writes is
  message-free and observes the last completed publication (a release, a
  downgrade's write half or a publish).
* **Lock-isolated** (current EXCL) — a reader on another node is admitted
  only when no node holds the write grant, so it observes a quiescent DB; a
  reader on the node that holds it joins that node's write turn and reads
  the live buffer its writers write, as a co-located VAL reader does.

.. note::

   The VAL position dependence gives racy programs *location-variable*
   semantics: a co-located racy reader sits on live hardware-coherent memory
   (effectively the machine's TSO floor), while a remote racy reader sees a
   frozen snapshot that guarantees nothing for a word written while it was
   copied, not even that the word holds a value some EDT wrote — reading in
   inverse write order no longer proves a publication prefix. Both behaviors
   are within the contract (a racing read's value is unspecified), but a racy
   flag-then-payload idiom can appear to work single-node and break
   distributed. This is a property of any snapshot-serving conforming
   implementation, and one more reason racy idioms are non-portable.

Multi-writer resolution
~~~~~~~~~~~~~~~~~~~~~~~

When two writers' accesses to one DB are unordered, how are their writes
reconciled?

* **Node-exclusive serialization** (VAL, INV) — intra-node:
  concurrent hardware-coherent writes to a shared buffer; inter-node: the
  single-owner grant serializes writers one node at a time. Preserves the
  OCR non-overlapping rule. When an EDT that holds a write grant moves
  (``edt_steal``), the grant moves with it: at every moment one node, or the
  message that carries the EDT, has it, and until the home has been told no
  EDT of either node takes the block for writing.
* **Admission exclusion** (EXCL) — the lock never grants the write turn
  to two nodes at once; within the node that holds it, writers share the
  turn and their concurrent writes are hardware-coherent, as under
  node-exclusive serialization.
* **Lossy whole-DB write-back** (FLUSH) — each RW release PUTs the whole DB
  back into the home line. A CDAG-valid program never has two such
  releases overlapping, so nothing is ever actually lost; a program that
  violates the CDAG contract gets undefined results here precisely because
  the last write-back wins with no merge.
* **Non-lossy merge** (roadmap) — diff- or twin-based merging in the
  TreadMarks / Midway tradition would reconcile concurrent writers' disjoint
  changes, achieving the full OCR non-overlapping rule while admitting true
  inter-node multi-writer access. This is the only path to a genuinely
  OCR-conformant multi-writer protocol.

Per-DB-kind contracts
---------------------

The global axes govern regular DRAM DBs (``ARTS_DB``). The GPU storage
kinds carry their own fixed, documented semantics regardless of the global
axes: ``ARTS_DB_GPU_PIN`` performs no DB-level coherence; ``ARTS_DB_GPU``
allows concurrent per-device replicas merged by reduction at release. Both
are **app-ordered (full DRF) contracts**: the application must event-order
*every* conflicting access pair — read-write included — because there is no
snapshot or admission machinery underneath.

References
----------

* OCR working group, *The Open Community Runtime Interface*, v1.2.0, 2016 — §1.6.
* J. Dokulil, *Consistency model for runtime objects in the Open Community Runtime*, J. Supercomputing, 2019.
* P. McKenney, J. Slingwine, *Read-Copy Update: Using Execution History to Solve Concurrency Problems*, PDCS 1998.
* J. Mellor-Crummey, M. Scott, *Scalable Reader-Writer Synchronization for Shared-Memory Multiprocessors*, PPoPP 1991.
* S. Adve, M. Hill, *Weak Ordering — A New Definition*, ISCA 1990 (DRF).
* D. Hower et al., *Heterogeneous-race-free Memory Models*, ASPLOS 2014 (HRF).
* J. Landwehr et al., *Designing Scalable Distributed Memory Models: A Case Study*, Computing Frontiers 2017 (Cache DAG Consistency).
* G. R. Gao, V. Sarkar, *Location Consistency — A New Memory Model and Cache Consistency Protocol*, IEEE TC 49(8), 2000.
* L. Censier, P. Feautrier, *A New Solution to Coherence Problems in Multicache Systems*, IEEE ToC, 1978 (directory protocols).
* J. Archibald, J.-L. Baer, *Cache Coherence Protocols: Evaluation Using a Multiprocessor Simulation Model*, ACM TOCS, 1986 (write-invalidate vs write-update).
* K. Gharachorloo et al., *Memory Consistency and Event Ordering in Scalable Shared-Memory Multiprocessors*, ISCA 1990.
* P. Keleher et al., *Lazy Release Consistency for Software Distributed Shared Memory*, ISCA 1992.
* B. Bershad, M. Zekauskas, W. Sawdon, *The Midway Distributed Shared Memory System*, COMPCON 1993.
* L. Iftode, J. P. Singh, K. Li, *Scope Consistency: A Bridge between Release Consistency and Entry Consistency*, SPAA 1996.
* R. Blumofe et al., *DAG-Consistent Distributed Shared Memory*, IPPS 1996.
