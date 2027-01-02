DataBlocks
==========

DataBlocks (DBs) are ARTS's primary data abstraction — explicit data
objects identified by GUIDs and shared between EDTs.

.. contents:: On this page
   :local:
   :depth: 2

Overview
--------

A DataBlock is a contiguous, typed memory region with a globally unique
identifier, which names no other block while the block lives.  DataBlocks decouple *data identity* from *data location*:
any node can reference a DB by GUID, and the runtime handles data
movement transparently.

DB Types
--------

All DataBlocks use a single GUID kind (``ARTS_GUID_DB``): a block's name, its
start, has its six lowest bits clear, any word of the block names it, and no
bit of any GUID is a kind field (see :doc:`guids`).  The storage **subtype**
is set at creation time via :c:enum:`arts_db_types_t` and determines the
allocation strategy and whether the runtime manages coherence for the DB:

.. list-table::
   :header-rows: 1
   :widths: 25 75

   * - Subtype
     - Semantics
   * - ``ARTS_DB``
     - Regular DRAM, runtime-coherent.  The default type for most use
       cases.  Its consistency contract is the build-time memory model;
       the coherence protocol implementing it is also selected at build
       time (see :ref:`coherence_protocols`).  In a CXL build
       (``ARTS_USE_CXL``) an ``ARTS_DB``'s bytes rest in the CXL store;
       the kind does not change.
   * - ``ARTS_DB_GPU``
     - GPU staging.  Concurrent per-device replicas merged by reduction
       at release (app-ordered).  Requires a runtime built with
       ``ARTS_USE_GPU``; :c:func:`arts_db_create` with this subtype
       aborts the run otherwise.
   * - ``ARTS_DB_GPU_PIN``
     - GPU staging (host pinned + per-device replica), no DB-level
       coherence.

Access Modes
------------

A dependence slot's mode says what the slot's word is and, for a data block's
word, how the EDT accesses the block.  The mode alone decides.  A word's bits
decide in one place only, the source of :c:func:`arts_add_dependence`, whose
lowest bit tells an event from a word to deliver; a value, which may have any
bits, is given by :c:func:`arts_edt_satisfy_slot` or in ``DB_MODE_SCALAR`` in
the ``depv`` of :c:func:`arts_edt_create`.  The mode is set per dependence, by
the call that satisfies the slot or registers it on an event, not at the
block's creation.  **Access modes are replication directives, not
synchronization**: they tell the runtime whether it may replicate the DB for a
dependency, and nothing more.  Ordering between conflicting accesses is
exclusively the job of events (see :doc:`events`).

.. list-table::
   :header-rows: 1
   :widths: 25 75

   * - Mode
     - Semantics
   * - ``DB_MODE_RO``
     - Read-Only.  The runtime may replicate the DB to the reader; the
       replica is never written back.  **No isolation is promised**: if
       a writer runs concurrently (i.e. not ordered against the reader
       by events), its writes may become visible to the reader.
   * - ``DB_MODE_RW``
     - Read-Write.  Ownership-managed: per-node exclusive access with
       writeback (OCR RW semantics).  Two RW accesses not ordered by
       events may still interleave per the memory model — RW grants
       exclusivity of the replica, not a happens-before edge.
   * - ``DB_MODE_SCALAR``
     - The word is a 64-bit value.  Its bits are preserved, the pointer is
       NULL, and no DB is acquired or released, so a number or an
       uninterpreted GUID can be carried this way.  ``NULL_GUID`` in this mode
       is a pure notification: it satisfies the slot and carries no value.
   * - ``DB_MODE_NULL``
     - No mode: the slot holds nothing.  A body reads it on a slot whose block
       it has released.  In the ``depv`` of :c:func:`arts_edt_create`: not
       given by the creation.  No satisfaction carries it, nor any value but the
       three above: a call that would satisfy or register an EDT's slot with
       one ends the run with a fatal error on the calling rank.

``NULL_GUID`` in ``DB_MODE_RO`` or ``DB_MODE_RW`` means that the slot has no
block: nothing is acquired, the pointer is NULL, and the slot keeps its mode.

These four are the complete public set.  (Values at or above
``DB_MODE_INTERNAL_BASE`` are runtime-internal and never appear in
user-facing :c:func:`arts_add_dependence` calls.)

Consistency
-----------

For regular ``ARTS_DB`` DataBlocks, which values a read may return is
governed by the build-time protocol selection:

* ``ARTS_VALIDITY`` selects how a copy stays valid after a write, which
  determines the memory model the program must satisfy: ``INV`` (default),
  ``VAL``, or ``EXCL`` under the OCR model (implements the OCR v1.2.0 §1.6
  contract), or ``FLUSH`` under the CDAG model (the program orders every pair
  of a DataBlock's write acquisitions by happens-before; evaluation only).
* ``ARTS_RETENTION`` selects who starts a write grant's return — ``RETAIN``
  (default; the home, on demand) or ``PURGE`` (the holder, when its last local
  user finishes); FLUSH has no retention.
* ``ARTS_READ_SOURCE`` selects where the canonical payload rests between write
  turns, and so where a reader's copy comes from — ``OWNER`` (default; the
  last writer) or ``HOME`` (every release ships it home); ``OWNER`` requires
  ``RETAIN``, under EXCL the retention fixes it (``HOME`` with ``PURGE``,
  ``OWNER`` with ``RETAIN``), and FLUSH has no read source.

See :ref:`coherence_protocols` for the normative definition of all axes.  The
GPU subtypes (``ARTS_DB_GPU``, ``ARTS_DB_GPU_PIN``) carry no DB-level runtime
coherence; the application orders conflicting accesses with events (full DRF
for the non-coherent storage kinds).

The runtime moves and replicates a DataBlock's payload with plain copies, and
it may take such a copy while an EDT that is not ordered with the copy's reader
is writing the block — a read served from a node where an unordered writer is
still running, a release's or a publish's payload landing in the copy that an
unordered reader on the block's home is reading, or a publish's payload leaving
its node while the publishing EDT, which keeps its hold and whose later writes
no reader of that publication is ordered with, goes on writing the block.  A
plain copy is atomic at no granularity, so a word written while it is copied
may be observed partly old and partly new, as a value no EDT wrote.  A read of
a word is stable when every write to the word is ordered with the read by
happens-before; another EDT's write is ordered with it only through
acquisitions and publications, by happening before a publication (a release, a
downgrade's write half or a publish) that happens before the acquisition that
reads, or after that acquisition's release.  Any other read is a data race,
whose value the memory model leaves unspecified.  A correct program makes only
stable reads, or does not depend on the values its other reads return.  Ordered
accesses are unaffected: an acquisition ordered after a write never receives a
copy that raced that write.

An EDT that moved to another rank (``edt_steal``, :ref:`edt_moving`) sees a
data block it only reads as it held it before the move.  A later write by
another EDT does not reach it, even if a word of a third block announces it;
the same is so without a move for a reader that holds a copy.

.. _announcing-through-a-word:

Announcing through a word of a block
------------------------------------

Whoever you start sees everything you have published.  Whoever takes a block
after you gave it up sees that block.  Whoever reads a value that was
announced, and says so, passes on everything the announcer had published.

The third is for EDTs of one node that hold a block for writing at the same
time and synchronize through an atomic word of it.  Release and acquire orders
on that word order their accesses to the blocks they both hold for writing, as
C11 says.  A block one of them holds for reading may be an older copy, which
another EDT's later writes do not reach.  The orders on the word do not order an
acquisition on another node: an EDT the reader of the word starts elsewhere is
ordered with the storer's publications only by a pair of calls.
The storer calls :c:func:`arts_db_sync_before_store` with the word's block
before its atomic store, and the reader calls
:c:func:`arts_db_sync_after_load` after its atomic load:

.. code-block:: c

   /* X holds data and flags for writing */
   fill(depv[0].ptr);
   arts_db_publish(depv[0].guid);              /* data: what is announced */
   arts_db_sync_before_store(depv[1].guid);    /* flags */
   atomic_store_explicit(flag, 1, memory_order_release);

   /* Y holds flags for writing, on the same node */
   if (atomic_load_explicit(flag, memory_order_acquire) == 1) {
       arts_db_sync_after_load();
       arts_add_dependence(data, reader, 0, DB_MODE_RO);  /* on any node */
   }

Whatever X did before its call, and whatever happens before that call, then
happens before whatever Y does after its call.  So the reader above sees what X
published, and an EDT that acquires the flag's block after Y gave it up sees
it too.  The order passes on: when Y stores into the block in its turn, after a
store-side call of its own, the reader of that value has X's publications as
well as Y's.

The rules of use:

* The value announces what was **published** before the call.  A write not yet
  published is no part of it.
* The store has release order and the load acquire order.  With a relaxed
  atomic and an explicit flush, the flush stands between the call and the
  access on both sides: call, flush, store; load, flush, call.
* An atomic that reads and writes takes the store-side call before it if it has
  release order, and the load-side call after it if it has acquire order.  A
  compare-and-swap takes the calls of both orders it names, whether or not it
  succeeds.
* Both EDTs hold the block for writing when they access the word.  A Debug
  build ends the run at a store-side call without such a hold.
* One load-side call covers every value read before it.

Neither call waits.  Where a publication they order has not completed, the
later synchronizing operations and destroys of the EDT, and after a store-side
call its later operations on that block, take effect only once it has, as they
do after a release (:ref:`the OCR contract <ocr_contract>`).  So the EDT that
finds itself the last of a count may destroy what the others used, once each
of them released it before its store-side call.  A program that makes
neither call is unaffected, and one that needs no such order (an event, a
dependence or a completion already leads from the storer to the reader, or
the reader hands nothing on) has no use for them.

The calls give this order under every coherence protocol but CDAG, whose
contract excludes two unordered write acquisitions of the word's block in the
first place; there they do nothing.

Creating a DataBlock
--------------------

.. code-block:: c

   /* Create a 1024-byte ARTS_DB.  A NULL hint leaves its home to
      ARTS_NOHINT_DB_HOME (this node by default).  The creator auto-acquires
      RW access; *addr points at the writable payload. */
   void *addr;
   arts_guid_t db_guid =
       arts_db_create(&addr, 1024, ARTS_DB, ARTS_DB_PROP_NONE, NULL);

   /* db_guid is the block's start and addr its first byte, 64-byte aligned
      on every rank.  The start, or the word db_guid + k for k below the
      block's length (it names byte k), names the block in every entry that
      takes one, until the block's destroy round ends: the name may then name
      a later block. */

   /* Create on a specific node */
   arts_db_hint_t h = ARTS_DB_HINT_DEFAULTS;
   h.rank = target_node;
   arts_guid_t db_guid =
       arts_db_create(&addr, 1024, ARTS_DB, ARTS_DB_PROP_NONE, &h);

   /* Create a DB with initial data: write through the returned pointer */
   int data[] = {1, 2, 3};
   void *ptr;
   arts_guid_t g =
       arts_db_create(&ptr, sizeof(data), ARTS_DB, ARTS_DB_PROP_NONE, NULL);
   memcpy(ptr, data, sizeof(data));

Pass ``ARTS_DB_PROP_NO_ACQUIRE`` in ``flags`` to skip the creator's
automatic RW acquire (``*addr`` is then set to ``NULL`` and the first
consumer EDT performs a normal acquire).

A hint naming a rank other than the creator's makes that rank the block's home
(an ``ARTS_DB`` block's: a GPU kind lives on its creating rank, and one hinted
at another rank gets ``NULL_GUID`` with a warning).  The block's name is one
of its home's, and the creating rank takes it from its own supply of that
home's names of the block's size class, so the create returns at once, with or
without the flag: it sends the home one message that names the block, which
the home installs when the message arrives, and installs the creator's own
descriptor on its rank (under ``ARTS_DB_PROP_NO_ACQUIRE`` it installs nothing
there).  A rank's supply of a home's names of a size class holds first its
share, fixed by the run's rank count, and then the batches the home hands it
on request; only a create that finds the supply empty waits for a name, its
worker sleeping until the home's batch arrives.  A create waits for a name in
every case in a size class too large for the run to give every rank a share
(fewer than 64 names per rank of the run).  A create whose home is the
creator's own rank waits for nothing, but in a build that keeps payloads in a
CXL store (``ARTS_USE_CXL``) every create of an ``ARTS_DB`` block with bytes,
whatever its home and with or without the flag, takes the block's slot in the
store under a lock the ranks share, and waits while another rank holds it.  A
size class with no name left at its home ends the run when a create needs one,
with an error that states the class's counts.  A hint whose ``rank`` names no
rank of the run ends the run with an error that names the rank and the run's
rank count.

With or without the flag, a new DB's payload is uninitialized: its contents
are unspecified until a holder writes them, so a program must not rely on
what an acquire of a never-written DB reads.

A DB is at most ``ARTS_DB_SIZE_MAX`` bytes (62 * 2^36, about 4.26e12); a
longer ``len`` ends the run with an error at the create, naming the size and
the bound. A size at or below it that the host cannot back is populated like
any registered allocation and ends through the kernel's out-of-memory
handling, as a touched over-sized ``malloc`` would.

An EDT reads the length of a block it holds, the ``len`` of its create, with
:c:func:`arts_db_get_size`: a block a dependence slot of the EDT acquired in
``DB_MODE_RO`` or ``DB_MODE_RW``, or one the EDT created without
``ARTS_DB_PROP_NO_ACQUIRE``, that the EDT has not released or destroyed.  Any
word of the block names it, and the result is the whole block's length.  The
call sends no message.  A call for a block the EDT does not hold, or outside
any EDT, ends the run with an error.

Accessing Data
--------------

DB data is read and written through EDT dependencies: the runtime
acquires each DB dependency before the EDT runs and releases it when the
EDT returns.

.. code-block:: c

   void process(uint32_t paramc, const uint64_t *paramv,
                uint32_t depc, arts_edt_dep_t depv[]) {
       int *data = (int *)depv[0].ptr;   /* the byte depv[0].guid names */
       /* ... use data ... */
   }

   /* Wire a read dependency: satisfies the EDT's slot 0 with the DB */
   arts_add_dependence(db_guid, edt_guid, 0, DB_MODE_RO);

A slot satisfied with another word of the block (see :ref:`words-of-a-block`)
keeps that word in ``depv[i].guid`` and receives the address of the byte it
names in ``depv[i].ptr``: the block's base plus the word's offset.

For write access, wire the dependency with ``DB_MODE_RW``; the EDT's
writes are published when the runtime releases the DB at EDT
completion.

Release and Lifetime
--------------------

A creating EDT holds RW access until it returns, and its writes are published
when that hold is released.  A body that hands the block to work that may
acquire it before then publishes first: by an explicit release, or by a
downgrade or a publish (below).  A body that starts work reaching the block's
destroyer other than through its own completion releases first:

.. code-block:: c

   arts_db_release(db_guid);

The call returns without waiting for another rank, whichever coherence
protocol the build runs.  Where a release awaits an answer, the EDT's later
synchronizing operations and its later operations on the block take effect only
once the release has completed (:ref:`the OCR contract <ocr_contract>`).

An EDT that holds a block for writing (an ``RW`` dependence or its create's
hold) and only reads it from some point on can publish its writes there and
keep reading: :c:func:`arts_db_downgrade_release` runs the hold's write release
exactly as :c:func:`arts_db_release` would, and leaves the EDT a read hold.
Each ``depv`` slot that acquired the block keeps its guid and ptr and reads
``DB_MODE_RO``, and the pointer a create returned stays valid; the EDT does
not write the block afterwards.  An EDT ordered after the call sees the
writes when it acquires the block.  While the read hold lasts, a read of a
location that no EDT concurrent with the caller writes returns the last
write to that location that happens-before the read: the caller's own,
another EDT's write ordered before the read, or the value the location held
when the caller acquired the block; a read of a location such an EDT writes
races, and its value is unspecified.  The read hold ends as any hold does,
by :c:func:`arts_db_release`, by the EDT's own :c:func:`arts_db_destroy`, or
at the EDT's end.  The call acts on the holds of the EDT running on the
calling thread (from functions its body calls on that thread too), and,
being a release, returns without waiting for another rank, as a release does
(what its later operations wait for: :ref:`the OCR contract <ocr_contract>`):

.. code-block:: c

   int *p = (int *)depv[0].ptr;             /* acquired DB_MODE_RW */
   fill(p);
   arts_db_downgrade_release(depv[0].guid); /* publish; slot now DB_MODE_RO */
   arts_event_satisfy(ready, depv[0].guid); /* wake a reader */
   use(p);                                  /* keep reading until the end */

An EDT that holds a block for writing, hands it onward and goes on writing
other locations of it publishes its writes and keeps the hold:
:c:func:`arts_db_publish` runs the write half of the hold's release exactly as
:c:func:`arts_db_release` would, and gives nothing up.  Each ``depv`` slot
that acquired the block keeps its guid, ptr and mode, and the pointer a create
returned stays valid.  An EDT ordered after the call sees the writes made
before it when it acquires the block; a write the EDT makes afterwards is
published by its next publish, its downgrade or its release.  For an EDT
ordered after the call, a read of a location returns the last write to it that
happens-before the read, provided no write unordered with the read writes that
location; otherwise the read races, and its value is unspecified.  A write the
publishing EDT makes after the call is unordered with such a read until a
later publication of the hold is ordered before the read's acquisition, so a
program that depends on what such a reader reads has the EDT write, after the
call, only locations that reader does not read.  The three entries differ in
what the EDT keeps: a release keeps nothing, a downgrade keeps the read half,
a publish keeps both.  The call acts on the holds of the EDT running on the
calling thread (from functions its body calls on that thread too) and returns
without waiting for another rank, as a release does:

.. code-block:: c

   uint64_t *p = (uint64_t *)depv[0].ptr; /* acquired DB_MODE_RW */
   fill(p, 0, n);                         /* the part to hand on */
   arts_db_publish(depv[0].guid);         /* publish; slot stays DB_MODE_RW */
   arts_add_dependence(depv[0].guid, reader, 0, DB_MODE_RO);
   fill(p, n, 2 * n);                     /* published at the release */

EDTs of one node that hold a block for writing at the same time can
synchronize through an atomic word of it, a flag or a counter; see
:ref:`announcing-through-a-word` for what such a word carries to the EDTs they
start.

A downgraded hold, and a hold whose writes were published, is a hold like any
other for the destroy rule below: a destroyer reached through the hand-off is
ordered after that hold's release, through the EDT's completion or an explicit
release made before the satisfy that leads to it.

:c:func:`arts_db_destroy` destroys all copies of a DB system-wide, from any
rank, whether or not it holds a copy.  The program orders the destroy after
the release of every hold that any other EDT has on the block: every ``RO``
and ``RW`` dependence hold and every creator hold, under every coherence
protocol.  The destroying EDT's own hold is the one exception:
:c:func:`arts_db_destroy` releases it first.  An EDT releases what it still
holds before its completion event fires and before it leaves its group, so a
destroy ordered after an EDT's completion is ordered after its releases.  An
EDT that, in its body, starts work that reaches the block's destroyer other
than through the EDT's own completion (by satisfying an event, creating an EDT
or adding a dependence) calls :c:func:`arts_db_release` right after its last
access to the block and before that work starts.  An EDT that keeps a hold
past a hand-off, the read hold of a downgrade or the write hold of a publish,
hands the block only to work whose destroyer is ordered after that hold's
release, for instance through the EDT's completion event.  A hold released
after the destroy is a program error, and so is an acquisition still pending
when the destroy is issued: the runtime need not serve it, and it may never
complete, and one issued after the destroy finds no block at the block's home,
where it waits, or, once the name names a later block, finds that block.  A
block is destroyed once: a second destroy of it is a program error too.  One
issued on the block's home rank by an EDT that still holds the block ends the
run with an error naming the block once the block is retired.  Any other
reaches the home: there, while the block is not yet retired, it does nothing
more or, under EXCL with ``RETAIN``, ends the run with that error; once the
block is retired it waits at the home and destroys the next block created
under the name, as one issued once the name names a later block does.  The
retire follows the first destroy at once under VAL, INV and FLUSH; under EXCL
it comes when the marked word has no count left, at the destroy itself when
none is counted.  After a block's destroy every word of it names nothing
defined, as does a word that names no block at all (see :doc:`guids`, "Reuse
and generations"): where its home is a rank of the run, its acquisition and
its destroy park there and nothing runs.

The destroy is fire-and-forget for its caller: the call returns without
waiting for the block's teardown, and nothing the caller does afterwards
depends on it.  The home tears the block down and runs a round of its own: it
begins the round (a second destroy of the block opens none), retires the
block, and notifies every rank on the block's roster, and a rank's copy is
retired when its notice lands.  The retire makes the block invisible to every
lookup, but the block stays in its route slot until the round ends: a read
request that reaches the home meanwhile is answered GONE, and any other
message that names the block waits there.  Under VAL, INV and FLUSH the
destroy runs the three steps in that order.  Under EXCL the home marks its
lock word at the destroy.  Under PURGE the step that finds the marked word
with nothing counted on it, the destroy or the last release of the turns the
home granted, runs the three in that order.  Under RETAIN the destroy begins
the round before the mark and notifies the roster while the word is marked,
and the descriptor is retired once nothing the word counts is still owed (the
confirmations of its migrations and the returns of its read grants).  Each
notified rank answers its notice once, whether or not it still holds a
descriptor of the block, so a notice that finds the slot empty (a copy retired
some other way) is answered all the same.  The round ends when the home has
consumed every answer (under RETAIN also after the retire).  The block then
leaves its route slot, what waits on the slot is sent on by the block's name,
and the name returns to its size class, which may issue it for a later block
(a GPU kind's name is never returned, and its block leaves its slot at its
retire); every arm runs this one round.  A message for the destroyed block
that reaches the home after the round waits there, to the end of the run or
until a later block is installed under the name, which it then meets.  The
home's descriptor is freed at its last reference: the round holds one until it
ends, and a dispatch frame or a protocol exchange that outlived the destroy (a
grant's confirmation, an invalidation round) can hold one after that.  The
descriptor then drops its own reference to the block's buffer, and the buffer
is freed when its last holder drops it, which can be later still: a one-sided
transfer of the payload holds the buffer until its local completion.  The
retire, the round's end (which empties the slot and returns the name), the
descriptor's last reference and the buffer's are distinct events, and a run
that ends while a round is open keeps its home, and its name, to the process
exit.  A release message sent before the destroy may still reach the home
after it, since nothing orders the delivery of the two messages; the runtime
absorbs it.  No write request can follow a legal destroy, under any coherence
protocol, and no read request but one of VAL's, of INV's and of EXCL's: a
write request's writers wait for its grant and a read request's readers for
its own answer, so either is out only while an acquisition is pending.  Under
VAL, under INV and under EXCL, the arrival of a node's write permission serves
the readers parked on the node's read request, which then stays out with
nobody waiting on it until its own answer closes it, so a legal destroy can
meet it.  The runtime closes such a request with no error (a home that has
retired the block, which it keeps in its route slot until the round ends,
answers it GONE; one that has not yet retired it serves it as any read
request), and the node's answer to the destroy follows its close.
