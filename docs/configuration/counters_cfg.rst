Performance Counters (``counters.cfg``)
=======================================

ARTS includes a configurable performance counter system for profiling
EDT execution, DataBlock usage, memory footprint, and network traffic.

.. contents:: On this page
   :local:
   :depth: 2

File Format
-----------

A counter configuration lives in the source tree and is processed at CMake
configure time; the ``ARTS_COUNTER_CONFIG`` CMake cache variable names it.
The default, ``configs/counters_off.cfg``, turns every counter off;
``configs/counters.cfg`` is the profiling example a campaign opts into, and
``configs/counters_validation.cfg`` is the validation trees' set, which
captures only the counters a test reads back.  The reference validation tree
and its sanitizer twins use ``configs/counters_validation_capture.cfg``, which
differs from that set by its PERIODIC counters (``NUM_STEAL_SUCCESS``,
``BYTES_DB_HELD_HOME`` and ``BYTES_DB_HELD_COPY``): they start the capture
thread.
After editing, re-run ``cmake`` to regenerate counter code.

Each line follows the format:

.. code-block:: text

   COUNTER_NAME=MODE[,LEVEL[,REDUCE]]

A line whose first non-blank character is ``#`` is a comment.  Any other
non-blank line that is not of this form is a configure error naming it.

Parameters
~~~~~~~~~~

**Mode** (required):

- ``OFF`` — counter disabled.
- ``ONCE`` — captured once at shutdown.
- ``PERIODIC`` — captured at regular intervals (see
  ``counter_capture_interval`` in ``arts.cfg``).

**Level** (optional, default ``NODE``):

- ``THREAD`` — per-thread output, no reduction.
- ``NODE`` — per-node output, reduced across threads.

**Reduce** (optional, default ``SUM``):

- ``SUM`` — sum values.
- ``MAX`` — maximum value.
- ``MIN`` — minimum value.
- ``MASTER`` — master thread/node value only.

Naming Convention
~~~~~~~~~~~~~~~~~

All counter names use a type prefix:

- ``TIME_*`` — timer counters (nanoseconds, measured with START/STOP, or
  added with INCREMENT_BY where a span ends on another thread than it began).
- ``NUM_*`` — count counters (event occurrences, measured with INCREMENT_BY).
  One, ``NUM_EDT_MAX_DEPTH``, is a largest value (measured with RAISE_TO) and
  is reduced with ``MAX``.
- ``BYTES_*`` — byte counters (accumulated bytes, measured with INCREMENT/DECREMENT_BY).

Examples
~~~~~~~~

.. code-block:: ini

   # Disabled
   TIME_EDT_EXEC=OFF

   # Capture once at end, summed over a rank's threads
   TIME_EDT_EXEC=ONCE,NODE

   # Periodic per-thread capture (no reduction)
   TIME_EDT_EXEC=PERIODIC,THREAD

   # Periodic maximum over a rank's threads
   TIME_EDT_EXEC=PERIODIC,NODE,MAX

Available Counters
------------------

The list below follows the ``ARTS_COUNTER_LIST`` X-macro in
``libs/include/internal/arts/counter/counter.h`` — the single source of
truth the enum, the string table, and ``artsexp``'s catalog are all
derived from.  Grouping follows the header's own comments.

Every counter is kept per thread: the thread that does the event adds to its
own row, which no other thread writes, and a node value is the reduction of
the rows, made when the value is read.  The threads of the statistics are a
rank's worker and progress threads.  Any other thread that runs the runtime's
code (the one that captures ``PERIODIC`` counters, the one that receives a
termination signal, a GPU stream's callback thread) has no row, and nothing it
does is in any counter.  The shutdown messages of a run that a signal ended
are in neither ``NUM_REMOTE_SEND`` nor ``BYTES_REMOTE_SENT``; the memory the
capture thread takes for its history is not in ``BYTES_MEMORY_FOOTPRINT``;
what a GPU task's end does on the callback thread (its releases, its
completion's satisfies) is not counted, and memory that a worker allocated and
that thread frees stays in ``BYTES_MEMORY_FOOTPRINT`` for the rest of the run.

EDT Lifecycle — Time
~~~~~~~~~~~~~~~~~~~~

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``TIME_EDT_EXEC``
     - Wall time inside EDT bodies, summed over a rank's threads.  It
       includes every runtime call the body makes, not the DB acquires
       before the body or the releases after it.  A body still running when
       the value is read is counted up to then.
   * - ``TIME_EDT_CREATE``
     - Wall time of ``arts_edt_create()`` on the creating thread:
       placement, allocation, GUID, task-group join, the slots its ``depv``
       gives, and either the ship to a remote home or the local install,
       which readies the EDT and starts its DB acquires when the creation
       leaves no slot open.
   * - ``TIME_EDT_SIGNAL``
     - Wall time of the satisfactions ``NUM_EDT_SIGNAL`` counts, on the
       satisfying thread, including readying the EDT and starting its DB
       acquires when the satisfy is its last; a satisfy of a remote EDT is only the send.  A
       satisfy that runs inside another on its thread (a satisfy queued
       behind its EDT's release can run the EDT's earlier queued operations,
       which satisfy in turn) is in the outer one's time and not counted
       again.
   * - ``TIME_EDT_READY``
     - A thread's time making EDTs runnable: from an EDT's last satisfy, or
       the create of an EDT that leaves no slot open (it has none, or its
       ``depv`` satisfies each), until the EDT is queued or its walk stops
       at something it has to wait for.  It is thread time, not a latency:
       the wait is not in it (``TIME_DB_ACQUIRE_LOCAL`` and
       ``TIME_DB_ACQUIRE_REMOTE`` time the acquisitions), and the rest of
       the walk, resumed by whichever thread completes the awaited
       acquisition, is in it only where that thread is in a walk of its own.
       A walk begun beneath another on the same thread is in the outer one,
       once.  When the last satisfy or the create is made on this rank and
       takes effect in its call, the time is also inside ``TIME_EDT_SIGNAL``
       or ``TIME_EDT_CREATE``; one that waited behind its EDT's open release
       takes effect at its turn, possibly on another thread and after its
       call returned, and is not in that call's time; a last satisfy or a
       create that arrives in a message is in this counter alone.
   * - ``TIME_EDT_SORT``
     - The part of ``TIME_EDT_READY`` that finds the slots of an EDT that
       name one block and orders the acquisitions the protocol takes in the
       global order, once for each EDT that has slots, and once more on the
       rank such an EDT moves to, there outside ``TIME_EDT_READY``.  The
       allocation that holds the answer is not in it, nor the pass that
       sizes it for an EDT of many slots.  For an EDT of a few slots the two
       clock reads cost about what they measure, which is why it is a counter
       of its own.

EDT Lifecycle — Count
~~~~~~~~~~~~~~~~~~~~~

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_EDT_CREATE``
     - EDT creates issued on this rank, whatever the EDT's home.  Includes
       the runtime's main EDT and, under the OCR shim, the trampoline EDT
       that runs ``mainEdt``.
   * - ``NUM_EDT_ACQUIRE``
     - EDTs whose dependences and DB acquires all completed and that were
       queued to run, counted on the EDT's rank; one that moves to another
       rank after that is counted once, on the rank it left.
   * - ``NUM_EDT_FINISH``
     - EDTs whose body returned, counted on the executing rank.  Includes
       the main EDT and the shim's trampoline, not an EDT destroyed before
       it ran or abandoned at shutdown.  The EDT that ends the run, and any
       later caller of ``arts_shutdown``, never returns, so it is not counted.
   * - ``NUM_EDT_SIGNAL``
     - EDT dependence-slot satisfactions (``arts_edt_satisfy_slot()``
       calls, an event's delivery to an EDT and ``arts_add_dependence()`` of
       a value included), counted on the rank that issues them.  A slot the
       EDT's own creation satisfies (an entry of ``arts_edt_create()``'s
       ``depv``) is no such call and is not counted here, nor in
       ``NUM_EDT_SIGNAL_NULL_GUID`` or ``TIME_EDT_SIGNAL``: it is part of the
       creation, timed by ``TIME_EDT_CREATE``.  ``NUM_EDT_SLOT`` counts every
       slot, however it is satisfied.
   * - ``NUM_EDT_SIGNAL_NULL_GUID``
     - The satisfactions ``NUM_EDT_SIGNAL`` counts whose data is
       ``NULL_GUID``.

With the configuration key ``edt_steal`` set, an EDT may move to another rank
after it became ready (:ref:`edt_moving`).  It acquires nothing again:
``NUM_EDT_ACQUIRE``, ``NUM_DB_ACQUIRE_READ``, ``NUM_DB_ACQUIRE_WRITE``,
``NUM_DB_ACQUIRE_LOCAL_HIT`` and ``NUM_DB_ACQUIRE_REMOTE`` count it once, on
the rank it left.  ``TIME_EDT_SORT`` is taken again on the rank it moves to.  A
member of a group that moves joins through a proxy latch on the rank it moves
to, one more ``NUM_EVENT_CREATE``.  The asks, their answers and the other
messages of a move are two-sided messages of the network counters, and the
bytes of the blocks that move are datablock payloads.

EDT Creation — Slots, Placement and Depth
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Every counter here is counted with ``NUM_EDT_CREATE``, on the creating rank.
A creation with no placement preference is an ``arts_edt_create`` call with a
``NULL`` hint or ``ARTS_HINT_ANY_RANK`` and no reserved GUID (see
``nohint_edt_spread_depth`` in :doc:`arts_cfg`); ``NUM_EDT_CREATE`` less
``NUM_EDT_CREATE_SPREAD`` and ``NUM_EDT_CREATE_LOCAL`` is the creations that
named their rank: a rank, ``ARTS_HINT_CURRENT_RANK`` or a reserved GUID, the
runtime's main EDT and a GPU EDT included.  The seven ``NUM_EDT_DEPTH_*``
counters sum to ``NUM_EDT_CREATE``.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_EDT_SLOT``
     - Dependence slots of the EDTs ``NUM_EDT_CREATE`` counts: the sum of
       their ``depc``.
   * - ``NUM_EDT_CREATE_SPREAD``
     - Creations with no placement preference placed by the node's
       rotation: the creator's depth was below ``nohint_edt_spread_depth``.
   * - ``NUM_EDT_CREATE_LOCAL``
     - Creations with no placement preference placed on the creating rank:
       the creator's depth was at or above ``nohint_edt_spread_depth``.
   * - ``NUM_EDT_CREATE_REMOTE``
     - Creations whose EDT's home is another rank, however the rank was
       chosen.
   * - ``NUM_EDT_CREATE_SAME_DEPTH``
     - Creations whose hint set ``same_depth``.
   * - ``NUM_EDT_DEPTH_0``, ``NUM_EDT_DEPTH_1``, ``NUM_EDT_DEPTH_2``,
       ``NUM_EDT_DEPTH_3``
     - Creations whose EDT's depth is 0, 1, 2 or 3.
   * - ``NUM_EDT_DEPTH_4_7``, ``NUM_EDT_DEPTH_8_15``,
       ``NUM_EDT_DEPTH_16_UP``
     - Creations whose EDT's depth is 4 to 7, 8 to 15, or 16 or more.
   * - ``NUM_EDT_MAX_DEPTH``
     - The largest depth of an EDT created on this rank.  A largest value,
       not a count: configure it with the ``MAX`` reduction
       (``NUM_EDT_MAX_DEPTH=ONCE,NODE,MAX``), which artsexp's ``c.json``
       carries across ranks; a ``SUM`` of it means nothing.

Event Fire — Shared Deliveries
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_EDT_FANOUT_HELPED``
     - Deliveries of another thread's event fire that this thread performed:
       when a fire has several EDT dependents, an idle worker takes one of
       them and makes that dependent's satisfy, and its acquisitions when the
       satisfy is its last; counted on the helping thread.

DataBlock Lifecycle — Time
~~~~~~~~~~~~~~~~~~~~~~~~~~

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``TIME_DB_CREATE``
     - Wall time of ``arts_db_create()`` on the creating thread:
       placement, then, for a block homed on the creating rank, name issue,
       descriptor and payload allocation and the install; for a block homed
       on another rank, taking the name from the rank's supply of that home's
       names (a create that finds the supply empty also waits for the home's
       batch of names), the creator's descriptor and payload allocation and
       install, and the send of the message that names the block (the home
       installs the block when the message arrives).  No payload is copied: a
       created block's payload is uninitialized.
   * - ``TIME_DB_ACQUIRE_LOCAL``
     - Nanoseconds from an EDT's acquisition of a block reaching the block's
       protocol, where ``NUM_DB_ACQUIRE_READ`` or ``NUM_DB_ACQUIRE_WRITE``
       counts it, to its resolution, summed over the acquisitions
       ``NUM_DB_ACQUIRE_LOCAL_HIT`` counts for a slot (a create's hold has no
       slot and adds nothing).  Added by the thread that resolves the slot.
   * - ``TIME_DB_ACQUIRE_REMOTE``
     - The same span, summed over the acquisitions ``NUM_DB_ACQUIRE_REMOTE``
       counts: over that counter it is the mean wait of a remote acquisition.
       Either timer adds two clock reads to every acquisition.

DataBlock Lifecycle — Count
~~~~~~~~~~~~~~~~~~~~~~~~~~~

A create is counted on the creating rank, whatever the block's home.  An
acquisition is one (EDT, block) pair: an EDT whose slots name one block
several times acquires it once, in the strongest mode they name, and
that acquisition is counted on the EDT's rank when its slot reaches the
block's coherence arm (a slot deferred until the block exists is counted
when its replay gets there).  A create that takes the creator's hold is
a write acquisition of its own.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_DB_CREATE``
     - ``arts_db_create()`` calls that returned a block, with or without a
       hold.
   * - ``NUM_DB_CREATE_NO_ACQUIRE``
     - The creates ``NUM_DB_CREATE`` counts that passed
       ``ARTS_DB_PROP_NO_ACQUIRE`` (no creator hold).
   * - ``NUM_DB_NAME_REFILL``
     - Requests for names this rank sent another rank's home, one per
       request: each refill of its supply of that home's names of a size
       class, sent ahead once the supply runs low and when a create finds it
       empty and no request is out.
   * - ``NUM_DB_DESTROY``
     - ``arts_db_destroy()`` calls on a DataBlock GUID, counted on the
       calling rank.
   * - ``NUM_DB_ACQUIRE_READ``
     - EDT acquisitions whose strongest mode is RO.
   * - ``NUM_DB_ACQUIRE_WRITE``
     - EDT acquisitions whose strongest mode is RW, plus every create that
       takes the creator's hold.

Coherence — Acquire Resolution
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Every acquisition ``NUM_DB_ACQUIRE_READ`` and ``NUM_DB_ACQUIRE_WRITE``
count is classified once, on its rank, by the same rule on every coherence
cell: by where the permission and the copy it needs are, never by the
messages it caused or by what it waited behind.  A write is a local hit when
its rank holds the block's write right, already or still after a change of
phase on that rank (read turns recalled, a read-only phase ended), and remote
when the write right had to move to its rank from another rank.  A read is
a local hit when its rank holds a copy it may read without asking (a read
turn or read-only phase with a valid copy, a durable copy, the write right,
or, under ``VAL`` and under ``INV`` with the ``HOME`` read source, the block's
home answering itself), and remote when the
copy or the read permission had to come from another rank; under ``VAL`` a
read off the block's home rank that its rank's write right does not cover is
remote, since its version check goes to the home.  Under the ``PURGE``
retention the write right belongs to the block's home, so every acquisition
on the home rank is a local hit.  The state at an
acquisition's decision classifies it: one whose rank holds what it needs there
is a local hit even if it then waits behind a gate (a write right installed on
its rank that the home has not yet confirmed).  One that parks without it is
classified by where what it waits for comes from, whichever serve takes it:
remote when that serve installs a permission or a copy another rank sent (a
grant, a migration, a read reply), local when it serves from what the rank
already holds (a phase change on the rank).  Under ``VAL`` and under ``INV``, a
read parked on its rank's read request that
the arrival of the rank's write right serves is remote: the grant is what
serves it, and the request it parked on serves it nothing.  Under ``EXCL`` a
read so served is remote the same way (under ``PURGE`` only off the block's
home rank, since on the home rank every acquisition is a local hit).  On a
one-rank run every acquisition is a local hit.
``NUM_DB_ACQUIRE_LOCAL_HIT + NUM_DB_ACQUIRE_REMOTE = NUM_DB_ACQUIRE_READ +
NUM_DB_ACQUIRE_WRITE`` holds on every cell for a run whose shutdown is
quiescent, as the teardown walk of an ``ARTS_DEBUG_TEARDOWN`` tree judges it:
an acquisition a non-quiescent shutdown leaves parked and unserved
is counted in ``NUM_DB_ACQUIRE_READ`` or ``NUM_DB_ACQUIRE_WRITE`` and in
neither of the two.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_DB_ACQUIRE_LOCAL_HIT``
     - Acquisitions whose rank held what they need at their decision (a write
       right installed but not yet confirmed included): the write right for a
       write; for a read, a valid copy it may read, a read turn, the write
       right or (``VAL``, and ``INV`` under ``HOME``) the block's home answering
       itself.  A create's hold,
       a zero-size block, and a serve from what the rank holds (a phase change
       on the rank) included; under ``PURGE`` every acquisition on the block's
       home rank.
   * - ``NUM_DB_ACQUIRE_REMOTE``
     - Acquisitions whose permission or copy had to come from another rank:
       a grant or migration of the write right, a read turn or read reply
       another rank sent, and a ``VAL`` read off the block's home rank that
       its rank's write right does not cover.

Per-Slot Verdict
~~~~~~~~~~~~~~~~

``arts_edt_dep_acquire(slot)``, called in an EDT's body, answers for one of
its slots with the verdict the census counted that slot's acquisition with
(``ARTS_ACQUIRE_LOCAL`` or ``ARTS_ACQUIRE_REMOTE``) and with the nanoseconds
the two timers above measure for it.  The runtime's counters are totals of a
rank; a program that knows what each of its slots holds (which of its kinds of
block) tallies these answers by kind in the body.

The verdict is kept only in a runtime built with ``NUM_DB_ACQUIRE_LOCAL_HIT``,
``NUM_DB_ACQUIRE_REMOTE``, ``TIME_DB_ACQUIRE_LOCAL``,
``TIME_DB_ACQUIRE_REMOTE`` or one of the four ``TIME_WORKER_IDLE_*`` parts, and
the nanoseconds only with one of the two ``TIME_DB_ACQUIRE_*`` timers; a
runtime built with none of these stores nothing for a slot and
answers ``ARTS_ACQUIRE_UNKNOWN`` and 0.  A slot whose acquisition the census
does not count, one that acquired no block (``DB_MODE_SCALAR``, ``NULL_GUID``)
among them, has no verdict either.  Slots of one EDT
that name one block share one acquisition, and each reports it.  The hold of
``arts_db_create`` has no slot.  No slot of an EDT that moved to another rank
(``edt_steal``) has a verdict there.

Marks
~~~~~

The counters are totals of a run.  ``arts_counter_mark(mark)`` stores, in the
calling rank's record, a value every counter the runtime was built with has
on that rank during the call, under the number the program gives: the counts
of a part of the run are the difference between the entries at its two ends.
An entry holds values since the start of the run and nothing is reset; a
largest-value counter (``MAX``) holds the largest so far, so a difference of
two such entries means nothing.  An entry carries two instants, one taken
before the call read any counter and one after it read the last.  A value in
an entry is the reduction of the rank's per-thread rows, each read once; each
row's value is one the row had at some instant between the two, a timer that
is running counted up to the instant it was read (the exceptions are below).
A reading that overlaps the start of a timer may miss an interval no longer
than the delay of one store, never the time its thread was off its CPU; one
that overlaps a stop may count up to its own instant, past the stop's, and no
later reading returns less.
A reduction of rows read while threads run is not one cut.

The call acts on the calling rank alone, since only the program's own graph
says when one of its phases is over on a rank.  To mark a phase on every rank,
create one EDT on each rank that makes the call once the phase's work is
complete, and make the next phase depend on those EDTs (with ``edt_steal`` set
each names a worker, so that it runs on the rank it is created for).  An entry
then holds:

- every count made by work that happens before the call, and none of the next
  phase: creations (``NUM_EDT_CREATE``, ``NUM_DB_CREATE``), acquisitions and
  their verdict (``NUM_DB_ACQUIRE_*``), which are counted before the body
  they belong to runs, and ``NUM_EDT_FINISH``, which is counted before an
  EDT's completion is signalled;
- not exactly: what the runtime counts after a completion was signalled or on
  a message's way, which may fall into the next entry.  Among these are the
  network counters (``BYTES_REMOTE_*``, ``NUM_REMOTE_*``), the invalidation
  rounds and their acknowledgements, a payload's transfer counters, the
  held-bytes counters where a round or a hand-back still returns a buffer,
  ``NUM_EVENT_DESTROY``, counted after the event's fire was delivered, and
  ``TIME_EDT_SIGNAL`` and ``TIME_EDT_READY`` of the walk that made the
  calling EDT ready.

A call made while other work of the rank is running reads the rows one after
another, so its entry is not one cut through all of them.  What a value is
then depends on the counter:

- a counter that only grows (a count, a timer, a largest value) lies between
  its values at the entry's two instants, except a timer whose thread sat
  inside a start or a stop of it for longer than the call waits for (one
  second): its open interval is left out, and the call may wait that long
  for each such timer;
- a counter whose rows rise on one thread and fall on another
  (``BYTES_MEMORY_FOOTPRINT``, ``BYTES_DB_HELD_HOME`` and
  ``BYTES_DB_HELD_COPY``) is read as the node's ``SUM``, here as in the record
  and in a ``PERIODIC`` capture: what moved between two threads' reads is
  counted on one side only, so the sum is not a value of one instant.

The time the rank's threads spent in states that exclude one another, from
one entry to a later one, is no more than the threads times the span from the
first instant of the one to the second instant of the other, to within that
delay of a store, unless the earlier entry left a timer's open interval out,
which the later one then counts from its start.

The call costs one read of each counter of each thread of the rank and one
allocation of under a kilobyte, which is kept until the rank writes its record
at the end of the run, so it belongs at the ends of a program's phases, not in
a loop.  An entry's values are read before its own memory is
allocated; that memory is in ``BYTES_MEMORY_FOOTPRINT`` at the entries after
it.  In a runtime built with no counter the call does nothing and the record
has no entry.

DataBlock Lifecycle — Bytes
~~~~~~~~~~~~~~~~~~~~~~~~~~~

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``BYTES_DB_CREATE``
     - Declared bytes of the blocks ``NUM_DB_CREATE`` counts.
   * - ``BYTES_DB_HELD_HOME``
     - Payload bytes this rank holds of data blocks homed on it.  Every
       payload buffer counts from its allocation to its return: the
       installed copy, a replaced one a reader still holds, a landing a
       payload is on its way to, a private copy.  The bytes are the
       buffer's payload capacity.  A buffer drawn before the rank knows
       the block's size (a first fetch's landing) has the bound of the
       name's size class for its capacity, and counts at that bound for as
       long as it stays installed.  A thread's own value wraps when another
       thread drops what it drew, so read it as a node ``SUM``, or as the
       ``SUM`` over ranks that artsexp's ``c.json`` holds.
   * - ``BYTES_DB_HELD_COPY``
     - The same of data blocks homed on other ranks, read the same way.

A draw or a return made by a thread that has no counter row is in neither;
none is made before the record.

The payload a rank holds is the sum of these two, which a reader adds.  The
record's values are exact once no buffer is being drawn or returned.  A value
read while threads run (a ``PERIODIC`` capture, a mark) is a sum of rows read one
after another, not one cut: a buffer drawn on one thread and returned on
another between two of the reads is counted on one side only, so such a value
can be off by the buffers that moved, and one that would be below zero reads
as a value near 2\ :sup:`64`.  The largest value a run reached is read from
the ``PERIODIC`` history of the two, which holds what the captures met: a peak
between two captures is not in it.

What the held bytes say.  They say which blocks the bytes belong to, not how
much memory the registered pool has mapped (``BYTES_POOL_MAPPED``, below, in
every build): the pool keeps what it mapped.
How long a rank holds another rank's block is its arm's own:

- On the validation and exclusion arms a rank holds a block's bytes from the
  first time it needs them until the block's destroy reaches it.  A copy that
  another rank's write made stale stays allocated, so ``BYTES_DB_HELD_COPY`` at
  the end of a run that destroyed nothing is every block of another rank that
  this rank ever read or wrote.
- On the invalidation arm a rank gives a copy's bytes back once an invalidation
  round has retired the copy and the last EDT or transfer that uses it is done.
  A copy no later write made stale stays until the destroy, as does, under the
  ``HOME`` read source, the home's own buffer.  Two kinds of retired copy stay
  until the rank's next install of the block, a later round that names the
  rank, or the destroy: one that has the newest bytes, served between a
  release's write and the start of the round that covers it, which can be as
  long as the round before it takes; and, under ``HOME`` with ``edt_steal``, the
  copy of a rank from which a writer was taken before it ran, which no round
  names.
- On the validation and invalidation arms a fetch draws a fresh landing
  before its request leaves.  Where the stale copy is still installed, which on
  the invalidation arm it normally is not, the block has two buffers on the
  rank for that time.  On the exclusion arm
  every payload lands in the block's one buffer.
- Under ``FLUSH`` an acquisition of another rank's block has a private copy,
  held from the acquisition to the end of its EDT: a rank holds copies only
  for EDTs that acquired them and have not ended.  A creator on another
  rank also holds the copy its create made until it releases the block.

After a destroy a rank holds the block's bytes until the destroy's round has
reached it, so a record written while a round is still under way counts them.
A data block of a GPU kind keeps its payload in its descriptor and is not
counted.  A CXL store's ``DIRECT`` residency keeps payloads in the store, so
the two read 0 there, and ``STAGED`` counts the rank's staged buffers.  With
either compiled in, each draw and each return of a payload buffer adds to the
calling thread's own row.

Coherence — Payload
~~~~~~~~~~~~~~~~~~~

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``BYTES_DB_PAYLOAD_SENT``
     - Datablock bytes this rank put on the fabric one-sided.  A CXL
       store's transfers are the CXL counters.
   * - ``NUM_DB_PAYLOAD_SENT``
     - Datablock payloads this rank put on the fabric one-sided, one per
       payload however many pieces the provider's message ceiling cut it
       into.
   * - ``TIME_DB_PAYLOAD_PUT``
     - Time from a payload PUT's post to its last piece's local completion
       (the provider done reading the source, not the bytes visible at the
       peer), time on the sender's retry ring included.  Added by the
       thread that reaps that completion, so it includes time queued
       behind a busy provider.  Concurrent PUTs each add their own time:
       ``BYTES_DB_PAYLOAD_SENT`` over this is the per-transfer throughput,
       not the link's aggregate bandwidth.

Memory — Bytes
~~~~~~~~~~~~~~

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``BYTES_MEMORY_FOOTPRINT``
     - Bytes of the allocator's blocks held through the runtime's
       ``arts_malloc`` family: control structures, not DB payloads or the
       registered pool.  A block counts whole, the rounding of its size and
       the slack an alignment leaves included, from its allocation to its
       free.  (In an ``ARTS_MALLOC=system`` build it is the usable bytes of
       the C library's blocks, which leave out the library's own header.)  A
       thread's own value wraps when another thread frees what it
       allocated, so read it as a node ``SUM``, or as the ``SUM`` over
       ranks that artsexp's ``c.json`` holds.  A capture or a mark taken while
       memory is allocated and freed can show a node sum that wrapped below
       zero (a value near 2\ :sup:`64`): the rows are not read at one instant.
       The value once nothing allocates or frees is exact.

Memory — Registered Pool
~~~~~~~~~~~~~~~~~~~~~~~~

The pool that holds the data-block payloads and the transport's buffers: how
often it served a request outside its fast path, and what it has mapped.  Each
is counted on the thread that does it, on no path a request the thread's arena
serves takes, and is 0 in an ``ARTS_MALLOC=system`` build.  They name no NUMA
node: ``/proc/<pid>/numa_maps`` shows from outside the process on which node its
pages are, and a Debug build prints at the rank's end what the pool asked for
on each node (``ARTS_REGPOOL_REPORT``, below).

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_POOL_CASCADE``
     - Allocations that left the fast path because the arena the thread
       draws from refused them: each searched the node's other arenas, grew
       the node, or went to another node's memory.
   * - ``NUM_POOL_SPILL``
     - The allocations ``NUM_POOL_CASCADE`` counts that another NUMA node's
       arena served because the thread's own node could not grow.  The
       thread's later requests of that size draw from the same arena on the
       fast path and are not counted, so this counts moves, not remote
       allocations.
   * - ``NUM_POOL_NODE_FULL``
     - Times the pool, growing, found a NUMA node with no room for a slab:
       one for each reading of a node that says so, whichever node's
       threads asked.  A request that waited for such a reading and took its
       answer adds nothing.  The pool's "no room" warning is latched: one
       line a rank when a node's own threads first find it full, and no more
       until a slab has landed there again.  This counter is not, so it is at
       least the number of those lines, and 0 when there is none to print
       and no other node was found full either.
   * - ``BYTES_POOL_MAPPED``
     - Bytes the pool has mapped: its slabs and the mapping of its own that
       an oversize request takes.  A freed oversize mapping stays mapped for
       a later request it covers with at most a quarter to spare, and is
       taken out when the pool unmaps it: to make room, or so that such
       mappings never pass the most that live ones and requests waiting for
       room have held together plus an eighth of it; a slab is never unmapped.  A range whose registration
       would not close stays mapped and counted, outside that bound.  The
       thread that maps adds and the one that unmaps takes out, so read it as
       a node ``SUM``.
   * - ``BYTES_POOL_MAPPED_OUTSIDE``
     - Those of them the pool asked for on a NUMA node outside the rank's own
       set (the nodes of the CPUs its threads are bound to), or left to the
       kernel to place.  It counts what the pool asked for, not where the
       pages are: a placement is a preference, so pages of a mapping asked for
       on one node can land on another.  The pool has those moved to the node
       before it uses the mapping (``BYTES_POOL_MOVED``), and what it could not
       bring there is in ``BYTES_POOL_STRAY``, not here.  The pages of a
       mapping spread over several nodes, or placed by the kernel, are not
       looked at: where they lie is read from ``/proc/<pid>/numa_maps``.
   * - ``BYTES_POOL_MOVED``
     - Bytes of the pages the pool found on another NUMA node than the one it
       had placed their mapping on, and moved to that one.  The threads that
       populate a slab, or an oversize mapping placed on one node, check the
       pages each of them populated before the mapping is used, and each
       counts its own.  A mapping that was checked and then given up, because
       the rest of it could not be populated or registered, stays counted.  0
       on a machine of one node, and where every page landed on its node.
   * - ``BYTES_POOL_STRAY``
     - Bytes of the pages of those mappings that were not on their node when
       the check ended.  Such a page is on another node, because this one did
       not give the memory or the kernel could not or would not move it; or it
       is on none: a move that finds no free huge page can split a huge page
       and leave its zero-filled parts with no memory; the pool populates them
       again once, and one that has none even then may still land on the node
       when it is written.  Only what the kernel reported is in either count:
       pages populated after it refused the question or the move are in
       neither, nor are pages whose place it refused to say when it was asked
       again.  A mapping given up stays counted here
       too.  Both counts say where the pages were when the check ended: a
       fabric registration that pins them for long can make a kernel move them
       again, off memory it keeps movable.

Network — Bytes
~~~~~~~~~~~~~~~

Two-sided messages and one-sided datablock payloads together.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``BYTES_REMOTE_SENT``
     - Bytes this rank put on the fabric: each two-sided message's header
       and tail plus each one-sided datablock payload, with no provider
       framing and no retries.
   * - ``BYTES_REMOTE_RECEIVED``
     - Bytes this rank took in from the fabric: each dispatched two-sided
       message's header and tail plus each landed datablock payload's
       whole length, counted when the payload pairs with its metadata.

Network — Count
~~~~~~~~~~~~~~~

Two-sided messages only; the one-sided payloads are
``NUM_DB_PAYLOAD_SENT``.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_REMOTE_SEND``
     - Two-sided messages this rank sent.
   * - ``NUM_REMOTE_RECEIVE``
     - Two-sided messages this rank dispatched.

CXL Flush
~~~~~~~~~

Data-block flushes in a CXL build, counted inside ``arts_cxl_store_flush``
where every one runs: the cache-line sweep and its fence, not the staged
build's copy beside it.  The producer flush is the purge that publishes a
turn's writes to the store; the consumer flush is the fetch that drops this
rank's stale private lines before a grant is read.  Flushes of the arena
table's own metadata, and of the tournament lock that serializes an arena
bump across ranks, are not counted.  All six stay zero in a build without
a CXL store.  Each timed flush adds two clock reads, which is comparable to
flushing a single cache line, so per-flush means for small blocks run high.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_CXL_FLUSH_PRODUCER``
     - Producer flushes (purges).
   * - ``NUM_CXL_FLUSH_CONSUMER``
     - Consumer flushes (fetches).
   * - ``BYTES_CXL_FLUSH_PRODUCER``
     - Declared bytes of the blocks producer flushes swept.
   * - ``BYTES_CXL_FLUSH_CONSUMER``
     - Declared bytes of the blocks consumer flushes swept.
   * - ``TIME_CXL_FLUSH_PRODUCER``
     - Time in producer flushes (sweep + ``sfence``).
   * - ``TIME_CXL_FLUSH_CONSUMER``
     - Time in consumer flushes (sweep + ``mfence``).

Event — Count
~~~~~~~~~~~~~

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_EVENT_CREATE``
     - Event creates issued on this rank, including the task-group proxies
       the runtime makes on an EDT's home when the EDT's group is homed
       elsewhere, and on the rank a member of a group moves to.
   * - ``NUM_EVENT_DESTROY``
     - Events retired on their home: an explicit destroy, an auto-destroy
       after firing, or a counted event's last bind.  Summed over the
       ranks (artsexp's ``c.json``), creates minus this is what the run
       still holds.

Scheduling
~~~~~~~~~~

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``TIME_WORKER_IDLE``
     - A worker's time with nothing to run, summed over a rank's workers:
       from a pass of its scheduler that found no EDT until it starts its
       next EDT or makes a delivery of another thread's event fire.
       Finding that EDT, a steal that succeeds included, is in it.  A
       worker idle when the rank's record is written counts up to that
       moment.  Progress threads run no EDT and are not in it.  It says
       that a worker had no EDT, not why: the four parts below say what
       ended each idle span.  An EDT whose hint names a busy worker waits
       for that worker, however many others are idle.  A scheduler pass
       that ran only a GPU EDT counts as one that found nothing.
   * - ``TIME_WORKER_IDLE_ACQUIRE_REMOTE``
     - The part of ``TIME_WORKER_IDLE`` whose spans ended with an EDT that
       waited last for an acquisition ``NUM_DB_ACQUIRE_REMOTE`` counts: the
       right or the copy had to come from another rank.
   * - ``TIME_WORKER_IDLE_ACQUIRE_LOCAL``
     - The part whose spans ended with an EDT that waited last for an
       acquisition ``NUM_DB_ACQUIRE_LOCAL_HIT`` counts and that did not
       resolve at once: it waited on this rank, for another holder of the
       block or for the block's create to arrive.
   * - ``TIME_WORKER_IDLE_SIGNAL_REMOTE``
     - The part whose spans ended with an EDT that waited last for a
       satisfaction, or for its creation when that left no slot open, made
       while the thread dispatched a message from another rank.
   * - ``TIME_WORKER_IDLE_SIGNAL_LOCAL``
     - The part whose spans ended with an EDT that waited last for such a
       satisfaction or creation made by a thread of this rank acting for
       itself.
   * - ``NUM_STEAL_SUCCESS``
     - EDTs a worker took from another thread's deque, a worker's or a
       progress thread's, and ran; counted on the thief.

The four parts split the idle spans that ended with an EDT by the last thing
that EDT waited for before it became runnable.  An EDT whose acquisitions
were all in when the thread that began them had gone through its slots waited
for its last satisfaction; any other waited for the acquisition whose
resolution made it runnable.  A span that ended with a delivery of another
thread's event fire is ``SIGNAL_REMOTE`` where the firing thread was
dispatching a message from another rank and ``SIGNAL_LOCAL`` otherwise, and so
is an EDT the delivery made ready, unless that EDT then waits for an
acquisition.  An operation that was parked and is replayed later has the cause
of the thread that replays it.

.. code-block:: text

   ACQUIRE_REMOTE + ACQUIRE_LOCAL + SIGNAL_REMOTE + SIGNAL_LOCAL  <=  TIME_WORKER_IDLE

holds for the values of a run and of an entry of a mark, where the five are
captured at one level, all per thread or all per node (a record writes the
threads' files before the node's, and a worker may end a span in between).
The remainder is the spans still open when the values are read and those that
ended with the main EDT, which waited for nothing.  The sum rule does not hold for differences between two
marks: a span is added to its part whole, when it ends, while
``TIME_WORKER_IDLE`` counts an open span as it runs, so a span open at the
first mark is wholly in the difference of its part.

What they say is what ended the idleness, not what made it long: a span idle
for one cause and ended by another is wholly the other's.  They look one step
back: an EDT whose last satisfaction came from a body that itself ran late
because it waited for another rank is ``SIGNAL_LOCAL``.

So ``SIGNAL_LOCAL`` says only that the EDT that ended the span had last waited
for a thread of this rank acting for itself.  It does not say why the worker
took nothing until then, which may be any of these:

- a serial stretch of the program;
- a wait further up the graph, of any class.  If one EDT waits for a block from
  another rank, and its body then creates W - 1 EDTs that acquire nothing that
  waits and runs on, one worker's span is ``ACQUIRE_REMOTE`` and the spans of
  the other W - 1 workers, as long and for the same wait, are ``SIGNAL_LOCAL``;
- work that lay in another worker's deque and that this worker's steals had not
  found: a span's length includes the worker's search.

The timers of a rank do not partition its time, but two of them bound it.
Over a span in which every worker of the rank exists,

.. code-block:: text

   workers x span = TIME_EDT_EXEC + TIME_WORKER_IDLE + the rest

where the rest is what the workers do outside bodies and outside idling:
the releases, the retire and the completion signal after a body, what those
make runnable, and the deliveries of another thread's event fire.  It needs no timer of its own.  ``TIME_EDT_SIGNAL``,
``TIME_EDT_CREATE``, ``TIME_EDT_READY`` and the ``TIME_DB_*`` timers count
inside bodies and outside them, so none of them is a term of this sum.

Between two marks (see Marks) each term is the difference of its values in
the two entries, and the span is known to within the entries' own length: a
worker is in a body, or idle, or neither, never two at once, and each row's
value is one the row had between its entry's two instants, so from an entry A
to a later entry B

.. code-block:: text

   TIME_EDT_EXEC + TIME_WORKER_IDLE  <=  workers x (B.t_end_mono_ns - A.t_mono_ns)

holds to within the delay of a store, and a worker that was idle from ``A.t_end_mono_ns`` to
``B.t_mono_ns`` adds at least that much to ``TIME_WORKER_IDLE``.  Both rest
on no entry having left a timer's open interval out (see Marks).

EDT stealing between ranks
~~~~~~~~~~~~~~~~~~~~~~~~~~

With ``edt_steal=1`` a rank with an idle worker asks others for ready EDTs.
Without it every counter of this table is 0.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_EDT_STEAL_ASK``
     - Asks this rank sent to another one for ready EDTs.
   * - ``NUM_EDT_STEAL_GIFT``
     - Gifts this rank sent, each the answer to one ask.
   * - ``NUM_EDT_STEAL_GIVEN``
     - EDTs in those gifts.
   * - ``BYTES_EDT_STEAL_GIVEN``
     - What went with those EDTs to the other rank: their images and the data
       of the blocks they hold, each buffer once a gift. Two EDTs of a gift
       that read one block hold one buffer or, where each acquisition has a
       copy of its own, two. A block whose data the other rank has already
       adds nothing.
   * - ``NUM_EDT_STEAL_NONE_UNMEASURED``
     - Asks answered with nothing though an EDT was queued, because the
       asking rank did not know yet what a move takes: a rank's first ask of
       another one.
   * - ``NUM_EDT_STEAL_NONE_EMPTY``
     - Asks answered with nothing because no EDT was queued.
   * - ``NUM_EDT_STEAL_NONE_HELD``
     - Asks answered with nothing because none of the EDTs looked at may
       leave this rank as it is, or because the asking rank had no memory for
       what the EDTs offered to it hold. Of each deque only the oldest EDT is
       looked at, not those behind one that may not leave.
   * - ``NUM_EDT_STEAL_NONE_SHORT``
     - Asks answered with nothing because a move was not worth it, for
       either of two causes: the EDT looked at was expected to wait here for
       too short a time, or its move takes too long, counted
       ``edt_steal_wait_factor`` times.
   * - ``NUM_EDT_STEAL_HARM``
     - Looks at the workers that found that an EDT which another rank created
       had become ready with no free worker while a given EDT ran, at most
       one a look for each given EDT: neither the number of EDTs that waited
       so nor the times the rank's patience grew. Those that leave the
       patience as it is, since ``edt_steal_patience`` is 0 or it has grown
       to its most, are counted too.
   * - ``NUM_EDT_STEAL_LATE``
     - EDTs given to this rank that waited for a worker, with all they need,
       for longer than one long body of this rank, as it was when the gift
       arrived.
   * - ``TIME_EDT_STEAL_WAIT_WORKER``
     - The time EDTs given to this rank waited for a worker, with all they
       need: from when each was queued until a worker took it.
   * - ``TIME_EDT_STEAL_EXPECT_STAY``
     - The time the given EDTs were expected to wait for a worker had they
       stayed on this rank, as each was judged: how long EDTs at the old
       ends of this rank's deques lately waited until a worker took them, or
       half of the time that this one's deque has had no such take where
       that is longer.
   * - ``TIME_EDT_STEAL_EXPECT_MOVE``
     - The time the moves of the given EDTs were expected to take, as each
       was judged: what the asking rank measured of its last ones, or its
       estimate where it goes by no measured time. Each EDT of a gift adds
       the whole time of a move.

An ask is counted on the rank that sends it.  The rank that answers counts the
gifts, as each leaves, what went with them, the four reasons for nothing and
the two expected times; ``NUM_EDT_STEAL_HARM``, ``NUM_EDT_STEAL_LATE`` and
``TIME_EDT_STEAL_WAIT_WORKER`` are of the rank that gifts come to.  Each ask
that a rank answers is in exactly one of five counters:

.. code-block:: text

   GIFT + NONE_UNMEASURED + NONE_EMPTY + NONE_HELD + NONE_SHORT  =  asks answered

Summed over the ranks this falls short of ``NUM_EDT_STEAL_ASK`` by the asks
that the end of the run left without an answer.  The two expected times are
those of the test that let an EDT go; ``TIME_EDT_STEAL_EXPECT_STAY`` well above
``TIME_EDT_STEAL_EXPECT_MOVE`` says that the gifts were expected to pay.

Out-of-Order
~~~~~~~~~~~~

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_OO_ENQUEUE``
     - Number of pushes onto a route slot's OoO list, one per park or re-
       park of a payload: a non-create operation whose target is not
       installed (at a data block's home, a message, an acquisition or a
       destroy that finds no live block: before the create's message
       installed it, from its retire to its destroy round's end for anything
       but a read request, and after the round), or a create whose GUID is
       still occupied.
   * - ``NUM_ROUTE_PROBE``
     - Route-table probes: one per key search (every pass of a retry loop
       counts) and one per fresh-GUID reservation (a reservation's claim and
       scan are not counted).
   * - ``NUM_ROUTE_PIN``
     - Pins of a route slot's object, counted at a checked lookup that
       hits, a non-create out-of-order dispatch that runs on an installed
       object, a create that finds its slot occupied, a first-touch install
       that finds an occupant (the occupant it returns), and an acquire that
       resolves its block's slot to the installed object.

Validation Arm (VAL) — Read Requests
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

A reply with no payload is one the version ledger saved.  A window is a read
request.  Inert unless the build's validity is VAL.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_SNAPSHOT_REQUEST``
     - VAL read requests this rank sent, one per message: the home's
       request to itself included.
   * - ``NUM_SNAPSHOT_HEADER_ONLY``
     - Read replies with no payload because the requester's ledger already
       held that version, a reply to a read that reaches the home before the
       block's first publication included (nothing is published yet), counted
       at the replying rank.
   * - ``NUM_RO_COMBINE_WINDOW``
     - Read windows opened: a first reader's request, and the next window
       an answer opens.
   * - ``NUM_RO_COMBINE_JOINED``
     - Readers that sent no request of their own: parked for the next
       window.

Invalidation Arm (INV)
~~~~~~~~~~~~~~~~~~~~~~

A round batches every release and publish queued at the rank that runs it when
it starts (the home under ``HOME``, the rank that holds the write grant under
``OWNER``), and retires them with one multicast; each completes once its
round's acks are in, and no call waits for that: the EDT's later synchronizing
operations and its later operations on the block take effect only after it.
Under ``OWNER`` a release or publish that finds no copy on another rank to
retire, no round of the block under way and none of its EDT's earlier
operations still waiting completes at its call and belongs to no round; one
that had to wait behind such an operation joins a round all the same.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_INVALIDATE_ROUND``
     - Invalidation rounds this rank ran — the home under ``HOME``, the
       rank holding the write grant under ``OWNER`` — each covering at least
       one release or publish.
   * - ``NUM_INVALIDATE_ACK``
     - Sharer copies this rank's rounds targeted, one ack each (a target
       that held no valid copy included).

Migrating Write Permission
~~~~~~~~~~~~~~~~~~~~~~~~~~

A write request a rank committed versus a write turn a later local
writer took on a grant it still held (the sticky grant).  Live in the
arms whose ownership migrates (VAL, INV).

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_GRANT_MIGRATE``
     - Write requests this rank committed, one per grant round asked for,
       the home's request to itself included.
   * - ``NUM_GRANT_LOCAL_REUSE``
     - Write turns taken on a grant this rank already held.

Exclusion Arm (EXCL)
~~~~~~~~~~~~~~~~~~~~

Requests the home could not grant at its decision: the reader/writer
serialization its philosophy pays for.  Under ``RETAIN`` the home also
asks retained read grants back before a write phase.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_EXCL_QUEUE_WAIT``
     - Requests, read or write, the home could not grant at its decision
       and queued.
   * - ``NUM_EXCL_RECALL_SENT``
     - Read grants the home asked back so a writer could proceed, one per
       retaining rank, itself included.
   * - ``NUM_EXCL_RECALL_EARLY``
     - Recalls that overtook their grant and had to be remembered rather
       than acted on, once per recall.

Write-Through Publish Flight Machine
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

These count the RARE transitions a green suite cannot prove exercised —
a campaign where one stays zero ran no coverage of that path, not a
healthy path.  A release under the ``OWNER`` read source publishes nothing, so
these stay zero there.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_PUB_FLIGHT``
     - Payload/control flights launched.
   * - ``NUM_PUB_FLIGHT_JOIN``
     - Releases and publishes coalesced into an open flight (the
       write-combining win).
   * - ``NUM_PUB_FLIGHT_TRAILING``
     - Relaunches for waiters the ACK left uncovered.
   * - ``NUM_PUB_CTS_FALLBACK``
     - Credit-less announce legs (steady nonzero = the credit teachers are
       not covering a workload).

Grant Plane Rare Paths
~~~~~~~~~~~~~~~~~~~~~~

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_GRANT_BATON_RECLAIM``
     - A home's baton holder tried to put the baton down and met a claim
       made since it last looked (a request, or under ``PURGE`` a parked
       hand-back or the home writers' idle edge), so it kept
       the baton and looked again; or a holder that gave up for live home
       writers re-claimed the baton at their idle edge.
   * - ``NUM_GRANT_HOME_DATALESS``
     - Write requests the home sent its own directory under ``HOME``,
       asking for the permission alone (it already holds the newest
       bytes).

The PURGE Retention
~~~~~~~~~~~~~~~~~~~

``NUM_PURGE_RETURN`` counts the PURGE retention's hand-backs on every arm.  On
the grant plane ``RETURN`` and ``FLAG`` are the two vehicles of a
hand-back and do not overlap: their sum is every hand-back, and
``RETURN`` alone is what the fallback still costs.  ``RETURN`` plus
``FLAG`` minus ``ACCEPT`` across the cluster is what is still in flight.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_PURGE_RETURN``
     - Hand-backs of a permission, with its bytes if any, that a rank sent
       the block's home, counted on the returning rank; the home's own idle
       edge sends nothing.  On the grant plane ``NUM_GRANT_PURGE_RETURN +
       NUM_GRANT_PURGE_FLAG``; under exclusion every read and write turn a
       rank other than the home gave back.
   * - ``NUM_GRANT_PURGE_RETURN``
     - Write rights handed back at a holder's own idle edge, in a message
       of their own.
   * - ``NUM_GRANT_PURGE_FLAG``
     - Hand-backs that rode a release's own publish.
   * - ``NUM_GRANT_PURGE_ACCEPT``
     - Hand-backs the home took.
   * - ``NUM_GRANT_PURGE_LATCHED``
     - Hand-backs parked because another thread was inside the home's
       serving tail: the contended hand-off the single-slot latch exists
       for.
   * - ``NUM_GRANT_REGRANT_DEDUP``
     - Grants served with the permission alone because the requester's own
       copy was already the current one.

Destroy Meeting a Read Request
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

On the validation, invalidation and exclusion arms a read request, or a hop
of one, that finds no block is answered ``GONE`` and judged at the requester
(on the exclusion arm so is one that finds the block's lock word at its home
torn down, under ``PURGE``, or marked, under ``RETAIN``; at the block's home
a destroyed block is found retired from its retire to its destroy round's
end, and a read request that reaches the home after the round waits there
instead), and a rank told of a block's destroy while its read request for
that block is out answers only once that request has closed.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_DB_GONE``
     - ``GONE`` answers this rank sent, one per read request or hop of one
       that found no block here (a destroyed block's home counts as one from
       its retire to its destroy round's end) or, on the exclusion arm, the
       block's lock word torn down or marked (one to this rank's own request
       included).
   * - ``NUM_DB_NOTICE_DEFERRED``
     - Destroy answers this rank deferred to the close of its read request
       out at the time; under the ``OWNER`` read source the home rank's own
       request is included (no notice reaches the home rank: its destroy
       frame defers the unit it charged for that request).

Write Permission Serving Reads
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

On the validation and invalidation arms,
the write permission that reaches a rank serves the readers parked on that
rank's read request, from the copy it brought (the rank's own copy when it
brought none because that was already current); the request stays out until
its own answer, which then serves no one it took.  Under ``EXCL`` the write
permission serves them too, as holders of the rank's write turn (under
``RETAIN`` the migration that makes the rank the owner serves them, as holders
under the owner bit), and the request stays out in the same way.

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Counter
     - Description
   * - ``NUM_DB_READ_COVERED``
     - Arrivals of this rank's write permission that served readers parked on
       its read request (on the validation arm the request's readers and those
       waiting for its next window, on the invalidation arm the fetch's, on the
       exclusion arm the request's, holders then under the write turn or,
       under ``RETAIN``, the owner bit), one per arrival that found any.

.. note::

   End-to-end wall time is not a counter but the env-gated ``[E2E] <ns>``
   stderr marker: set ``ARTS_E2E_MARKER`` in the environment and rank 0 prints
   the span from application start to its shutdown point, the moment its end
   begins, in the same form the reference runtimes (xsocr, ocr-vx) use so a
   harness parses all three identically.  A run that ends with a non-zero
   status prints ``[SHUTDOWN] rc=<rc>`` there instead.  The two are the one
   marker the runtime has.  Beside it a run prints the program's own output and
   the runtime's messages of the levels the build compiles (``ARTS_LOG_LEVEL``:
   errors and warnings in a Release build unless chosen otherwise); every other
   measurement is a counter.

   ``ARTS_REGPOOL_REPORT`` is a diagnosis of Debug builds, not a marker of
   Release ones, where the variable does nothing: set it and every rank of a
   Debug ``mimalloc`` build prints the registered pool's shape to stderr
   once, as its run ends and before its counter files are written.  A rank
   whose pool lock another thread holds prints
   ``[REGPOOL] report skipped: the pool lock is held`` instead, and a rank
   that ended before its node state was ready prints nothing.  The report holds
   ``[REGPOOL] node <n>:`` per NUMA node (carve state, arena count, mapped
   MiB, grow count, the milliseconds its grows spent mapping and the number
   and milliseconds of waits — grow attempts that slept on the node's grow
   in flight, or on the process-wide turn of a kernel-placed grow: a thread
   that finds the node's grow in flight populates part of its slab, and
   sleeps only while no part is open (the grower sizing, waiting for the
   kernel-placed turn or reserving, or a failed round's finisher reserving
   the next), once every part is claimed, for the parts in flight, which
   their threads populate and settle on the slab's node, and the
   registration, or, on a kernel-placed slab, which carries no placement
   policy and so is populated only by its grower and the node's own
   threads, as any other thread — ``sleeps``, the times those attempts
   fell asleep, ``helpers``, the grow attempts that populated part of a slab
   another thread's grow reserved, ``help_chunks``, the 2 MiB parts they
   populated, ``chunks``, every part populated for the node's slabs,
   ``declines``, the grows that read the node full and mapped nothing, and
   ``decline_reuses``, the asks that took such a reading instead of reading
   the node again: one made at the same table length, during a cascade
   that such a grow ended in), ``[REGPOOL] direct:`` for the oversize
   mappings (live, retired, free table slots),
   ``[REGPOOL] direct placement:`` (how many of them, and how many MiB, are
   ``interleaved`` across the rank's node set,
   landed on a single ``node<k>``, or were left ``unplaced`` for the kernel
   to position) and ``[REGPOOL] total:`` (with ``arena_slots``, the
   allocator arena-table slots the pool's slabs hold out of the table's
   size, and ``table_refusals``, the slabs the full table refused — nonzero
   means the pool stopped growing its arenas for the rest of the run).  The
   pool's resident set is its mapped capacity.

Output
------

Counter output is written as JSON to the directory specified by
``counter_folder`` in ``arts.cfg`` (default: ``./counters``).

A rank of a runtime built with any counter writes its node file,
``n{node}.json``: the metadata below, the ``NODE``-level counters reduced
across the rank's threads, and the marks the program made.  Each thread of a
rank whose runtime has a ``THREAD``-level counter also writes
``n{node}_t{thread}.json`` with those counters.

A rank writes its files once, as its run ends and after its shutdown message,
if it sends one, on the thread that ended the rank.  Each file is written
under a ``.tmp`` name and renamed, so a reader never meets a partial file; a
write that fails prints one warning and changes no status.  The files hold the
counts at that moment.  An EDT's own ``NUM_EDT_FINISH`` is counted after its
body returns, so an EDT still running then is not counted.  A timer still
running then is counted up to that moment: ``TIME_EDT_EXEC`` holds the time so
far of every body still running, the body that ended the run among them,
whose timer runs on past the rank's shutdown point until the file is written.
A periodic capture reads a counter the same way, so a ``PERIODIC`` counter's
history and a ``ONCE`` counter's value count the same things.
The end is bounded by a watchdog (see :doc:`arts_cfg`, "Ending a Run"); a rank
still writing when it fires ends with its own status and the files are lost,
and the watchdog's line says so.  A rank that ends before it has a node state
writes its node file with the metadata and no counter value.

The runtime does not reduce across ranks: ``artsexp`` reduces a run's
``n{node}.json`` files into one ``c.json`` (``tools/artsexp/README.md``).

Each JSON file has a ``metadata`` object and a ``counters`` object whose keys
are counter names.  ``metadata`` holds ``timestamp`` (Unix epoch),
``version``, ``counter_folder``, ``node_id`` (and ``thread_id`` in a thread
file) and these fields about the run and the rank's end:

.. list-table::
   :header-rows: 1
   :widths: 25 75

   * - Field
     - Meaning
   * - ``rc``
     - The status the rank ends with.
   * - ``run``
     - The run's id, drawn by rank 0 and carried in the startup address
       exchange; empty in a file written before the rank received it.
   * - ``rank``
     - The rank that wrote the file.
   * - ``origin``
     - What began the rank's end: ``APP`` (``arts_shutdown`` or
       ``arts_abort``), ``SIGNAL``, ``FAULT``, ``RUNTIME_ERROR``, ``WIRE``
       (a peer's shutdown message), ``SENTINEL`` (a peer's closed
       connection) or ``BACKPRESSURE`` (a peer's shutdown message or closed
       connection, seen where nothing may be dispatched).
   * - ``t0_mono_ns``, ``t0_realtime_ns``
     - The rank's shutdown point on the monotonic and the wall clock.
   * - ``t0_synced_ns``
     - ``t0_mono_ns`` on rank 0's clock, as
       :c:func:`arts_get_cluster_time_stamp` gives it, with that function's
       error (:ref:`edt_clock`).  Present once the rank was ready to run EDTs;
       a rank that ended earlier may not have measured its clock.
   * - ``capture_epoch0_ns``
     - The instant of capture epoch 0 on rank 0's clock, the same value in
       every rank's file.  Present only with a ``PERIODIC`` counter, once the
       rank was ready.

A node file also holds ``captureInterval`` and ``total_threads``, and a thread
file ``counter_capture_interval``.  ``PERIODIC`` counters include a
``captureHistory`` array of ``[epoch, value]`` pairs.  The capture with epoch
*e* was due *e* capture intervals after ``capture_epoch0_ns``, an instant rank
0 fixes once for the run, early in its start: an epoch names one instant on
every rank, and a rank's history starts at the first epoch due after its
captures began, which need not be 1.

A node file whose rank called ``arts_counter_mark`` also holds a ``marks``
array, one object a call ordered by their first instants: ``mark`` (the
program's number), ``t_mono_ns`` and ``t_end_mono_ns`` (two instants on the
rank's monotonic clock, the clock of ``t0_mono_ns``: the first taken before
the call read any counter, the second after it read the last) and
``counters``, an object with one value for each counter the runtime was built
with, reduced over the rank's threads by the counter's method whatever its
level, each read at some instant between the two.  A call that began after
the rank's end took the marks is not in the file.  Where the rank has
captures, an entry's instant *t* falls in the epoch (*t* - ``t0_mono_ns`` +
``t0_synced_ns`` - ``capture_epoch0_ns``) divided by the capture interval,
rounded down.

``artsexp`` writes ``c.json`` beside a cell's rank files after the cell runs
(``artsexp counters reduce <run_dir>`` rebuilds it).  It reduces each counter
by the method its rank files record (a ``SUM`` modulo 2\ :sup:`64`, the
runtime's own arithmetic over a rank's threads, so a rank whose sum wrapped
below zero and one whose did not combine to the true total), merges
``PERIODIC`` histories by epoch
over the epochs every rank's history spans (rank 0's history alone under
``MASTER``), and states the run id, the ranks that wrote no usable file (``missing``, for
which each counter is marked ``partial``), the files written before the run id
existed (``pre_arm``, not reduced), rank 0's ``origin``, whether every rank's
file has ``t0_synced_ns`` (``synced``) and each rank's ``t0`` offset, taken from
that field when every file has it and from ``t0_realtime_ns`` otherwise.  Files
of two different runs refuse the cell.  The ranks' ``marks`` are merged into one
``marks`` array: the *k*-th entry a rank made under a mark is joined with the
*k*-th of every other rank under that mark (``occurrence`` *k*), each counter
reduced over those ranks by its method, with the ranks that have the entry
(``ranks``), each of those ranks' two instants on its own clock
(``instants``) and ``partial`` when a rank of the run has none; a counter the
rank files keep at ``THREAD`` level has no method there and is left out, as it
is of the record's ``counters``.
