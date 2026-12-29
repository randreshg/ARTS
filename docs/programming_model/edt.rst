Event-Driven Tasks (EDT)
========================

An EDT is the fundamental unit of computation in ARTS.  EDTs are
lightweight, non-preemptive tasks that execute once all their
dependencies have been satisfied.

.. contents:: On this page
   :local:
   :depth: 2

Overview
--------

An EDT consists of:

- A **function pointer** — the C function to execute.
- **Static parameters** (``paramv``) — up to ``paramc`` 64-bit values
  baked into the EDT at creation time.
- **Dependencies** (``depv``) — up to ``depc`` slots that receive
  DataBlocks or values at runtime.

When every dependency slot has been signaled, the runtime schedules the
EDT for execution on the target node.

EDT Function Signature
----------------------

.. code-block:: c

   void my_edt(uint32_t paramc, const uint64_t *paramv,
               uint32_t depc, arts_edt_dep_t depv[]);

- ``paramc`` / ``paramv`` — static parameters passed at creation time.
- ``depc`` / ``depv`` — satisfied dependencies.  Each slot contains:

  - ``depv[i].mode`` — what the slot's word is: a DataBlock's word
    (``DB_MODE_RO``, ``DB_MODE_RW``) or a 64-bit value (``DB_MODE_SCALAR``);
    ``DB_MODE_NULL`` once the body has released the slot's DataBlock.
  - ``depv[i].guid`` — the word.
  - ``depv[i].ptr``  — pointer to the DataBlock payload (for DB deps).

Creating an EDT
---------------

.. code-block:: c

   arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
   h.rank = target_node;                 /* placement */
   arts_guid_t guid = arts_edt_create(
       my_edt,                /* function pointer      */
       paramc, paramv,        /* static params         */
       depc,                  /* dependency count      */
       NULL,                  /* dependences known now (none) */
       &h                     /* hint (NULL = no preference) */
   );

The returned GUID identifies the EDT.  The ``hint`` parameter carries
all optional creation features in :c:type:`arts_edt_hint_t`.  Pass
``NULL`` for no preference: the EDT is placed by its creating node's
rotation over the ranks while its creator's depth is below
``nohint_edt_spread_depth`` (see :doc:`../configuration/arts_cfg`), and on
the creating rank otherwise; the GUID is auto-allocated, and the EDT
inherits the creator's current group.  An EDT's depth is its level in the
creation tree: the main EDT's is 0, and every other EDT's is its creator's
plus one, or its creator's own when its hint sets ``.same_depth``; the
hint's rank never changes it.  With the key set, a program whose EDTs form
a tree spreads the few large subtrees at the top over the ranks and keeps
the many small ones below with their creators.  A creation without
``.same_depth`` is a level, so a chain of such EDTs is as deep as it is
long: from the bound on, everything it creates with no preference stays on
its rank.  A chain whose links are one task's successive parts sets
``.same_depth`` at each link and stays at the task's level:

.. code-block:: c

   arts_edt_hint_t next = {.rank = ARTS_HINT_ANY_RANK,
                           .worker = ARTS_HINT_ANY_WORKER,
                           .same_depth = true};
   arts_edt_create(rest_of_task, paramc, paramv, depc, NULL, &next);

It changes the depth alone: the EDT is placed as without it, by its
rank or, with no preference, by its creator's depth.  Set ``.rank`` to place
the EDT on a given node.  The EDT does not run until all its slots are
satisfied.  A hint can also name the worker of that node that runs the EDT
(:ref:`below <edt_named_worker>`): a hint controls an EDT's rank, its worker
and its depth, and nothing else of its scheduling.

The rotation deals the EDTs a node creates without a preference to the ranks in
proportion to their workers, which may differ from rank to rank.  In one round
of it every rank has as many turns as its worker count, after the counts are
divided by their greatest common divisor, spread so that of the round's first m
turns, for any m, each rank has its share, rounded down or up.  Ranks of 4, 1 and
1 workers have the round ``0 0 1 0 0 2``; where all have as many, a round is
``0 1 .. N-1``.  Every node walks the same round, one turn for each such EDT, but
begins at a turn of its own: of its own first m EDTs a rank may get one more or
one fewer than that.  The rotation counts EDTs, whatever each of them costs.

Signaling Dependencies
----------------------

The slots whose words are known when the EDT is created are given to its
creation, in an array of ``depc`` entries (``depv``; ``NULL`` gives none):

.. code-block:: c

   arts_edt_dep_t deps[4] = {
       {.guid = block, .mode = DB_MODE_RO},             /* a DataBlock     */
       {.guid = (arts_guid_t)42, .mode = DB_MODE_SCALAR}, /* a value       */
       {.guid = NULL_GUID, .mode = DB_MODE_SCALAR},     /* a notification  */
       {.mode = DB_MODE_NULL}};                         /* not given       */
   arts_guid_t edt = arts_edt_create(my_edt, 0, NULL, 4, deps, NULL);
   arts_event_add_dependence_to_edt(event, edt, 3, DB_MODE_RO);

An entry is read by its ``mode`` alone:

- ``DB_MODE_RO``, ``DB_MODE_RW`` or ``DB_MODE_SCALAR``: the creation satisfies
  the slot with ``guid`` in this mode, as :c:func:`arts_edt_satisfy_slot` by
  the creator would.  ``guid`` is the slot's word, whatever its bits: in
  ``DB_MODE_RO`` and ``DB_MODE_RW`` always a DataBlock's word, at an odd offset
  too, and in ``DB_MODE_SCALAR`` a value;
- ``DB_MODE_NULL``: the slot is not given, and ``guid`` is ignored.  A later
  satisfy, or the fire of an event, brings the slot's word and mode.  An array
  of zeros gives nothing;
- any other value ends the run with a fatal error on the creating rank.

An event is not given to a creation.  Its slot is not given, and the EDT is
registered on the event once it exists, as above, or before its creation under
a reserved GUID.

The given words are part of the EDT as created, so an EDT homed on another rank
is sent one message, whatever number of its slots is given.  ``ptr`` is
ignored, and the array is read during the call, before the EDT can run, so it
may lie in a block the EDT writes.  A given slot has its one satisfaction.  An
EDT with no slot left to satisfy is ready at its creation and may run before
the call returns.

Wire a DataBlock or value into a slot not given:

.. code-block:: c

   /* Wire a DataBlock into slot 0 (read-write) */
   arts_add_dependence(db_guid, edt_guid, 0, DB_MODE_RW);

   /* Wire a raw 64-bit value into slot 1 */
   arts_edt_satisfy_slot(edt_guid, 1, 42, DB_MODE_SCALAR);

   /* Satisfy a slot without data (a pure notification) */
   arts_add_dependence(NULL_GUID, edt_guid, 2, DB_MODE_SCALAR);

Every satisfaction states what its word is: ``DB_MODE_RO``, ``DB_MODE_RW`` or
``DB_MODE_SCALAR``.  ``DB_MODE_NULL``, the value 0, says that a slot holds
nothing.  A call that satisfies an EDT's slot or registers it on an event in
``DB_MODE_NULL`` or in any other value is a program error and ends the run with
a fatal error on the calling rank, wherever the EDT's home is.

If ``depc == 0``, the EDT is ready at its creation.

A slot is one of ``0 .. depc-1``.  A satisfy or dependence naming a slot at or
above ``depc`` is a program error that only the EDT's rank can detect, and the
caller (possibly on another rank) cannot be told, so that rank ends the
process with a fatal error naming the EDT, the slot and ``depc``.

An EDT takes exactly ``depc`` satisfies, control dependences and the slots
given to its creation included.  A satisfy that reaches the EDT, while it is
still installed, after all of them is the same kind of program error: that rank
ends the process with a fatal error naming the EDT and its dependence count.  A
second satisfy of one slot overwrites the slot and counts as any does; only the
count tells of it.

For a value computed after the consumer is created, connect an event to its
slot with ``DB_MODE_SCALAR`` and later satisfy that event with the value.
``arts_add_dependence`` reads its source by the lowest bit of the word: a
source whose lowest bit is clear (``NULL_GUID``, a DataBlock's start or any
other even word) is delivered at once as a value, and one whose lowest bit is
set must be an event, or the run ends with a fatal error.  Direct value
delivery uses the creation's ``depv``, ``arts_edt_satisfy_slot`` or
``arts_event_satisfy``.

Creation Hint Fields
--------------------

:c:func:`arts_edt_create` is the single entry point; optional features ride
in :c:type:`arts_edt_hint_t`:

- ``rank`` — the node the EDT is placed on (see :ref:`edt_rank_and_worker`):
  a node of the run, ``ARTS_HINT_CURRENT_RANK`` = current node, or
  ``ARTS_HINT_ANY_RANK`` = no preference, placed as a ``NULL`` hint is.
- ``guid`` — create at a pre-reserved GUID (``NULL_GUID`` =
  auto-allocate; when set, the GUID's rank overrides ``rank``).  A
  create of a GUID whose EDT is live waits, parked at the home, until
  that EDT completes or is destroyed (see :doc:`guids`).
- ``group`` — the group (a latch event) this EDT is a member of, for
  termination detection; ``NULL_GUID`` inherits the creator's current group
  (see :doc:`task_groups`).
- ``completion_event`` — an event satisfied once when this EDT completes,
  after its DBs are released, carrying the result set via
  :c:func:`arts_edt_set_result` (see :doc:`task_groups`).
- ``worker`` — the worker that runs the EDT (see :ref:`edt_named_worker`),
  or ``ARTS_HINT_ANY_WORKER`` for no preference.
- ``id`` — the EDT's kind, 0 for none.  EDTs given one id are expected to
  take about the same time, which the runtime may use to predict how long
  one runs.
- ``same_depth`` — the EDT's depth is its creator's instead of one more.

A field an initializer leaves out is zero, and a zero hint names rank 0 and
worker 0: give ``.rank`` and ``.worker``, or start from
``ARTS_EDT_HINT_DEFAULTS``.

See :doc:`/api/public_api` for the full list.

.. _edt_rank_and_worker:

Rank and Worker
---------------

.. list-table::
   :header-rows: 1

   * - Hint
     - What it says of the EDT's place
   * - no rank (``NULL`` hint or ``ARTS_HINT_ANY_RANK``), no worker
     - the runtime places it, for any worker
   * - a rank (``ARTS_HINT_CURRENT_RANK`` or a rank of the run), no worker
     - it is created and first queued on that rank, for any worker
   * - a rank and a worker
     - that worker of that rank alone runs it; it is never stolen
   * - a worker and no rank
     - an error at the creation, which ends the run

``ARTS_EDT_HINT_DEFAULTS`` names the current rank and no worker.  A reserved
``.guid`` names a rank too, its own, whatever ``.rank`` holds.  ``.worker``
is the one field that fixes where the body runs.

.. _edt_named_worker:

Naming the Worker
-----------------

An EDT whose hint names no worker is run by any worker of its rank.  One whose
hint names a worker in ``.worker`` is run by that worker and by no other:

.. code-block:: c

   arts_edt_hint_t h = ARTS_EDT_HINT_DEFAULTS;
   h.worker = arts_get_current_worker();
   arts_edt_create(next_part, paramc, paramv, depc, NULL, &h);

``.worker`` is a worker of the EDT's rank, numbered from 0 as
:c:func:`arts_get_current_worker` numbers them there.  The rank is named by
``.rank`` or by a reserved GUID: a creation that names a worker with
``ARTS_HINT_ANY_RANK`` and no GUID ends the run with an error.  The number is
judged against that rank's own count of workers;
nothing makes every rank have the same.  :c:func:`arts_get_workers_per_rank`
gives the calling rank's, and :c:func:`arts_get_first_worker` every rank's: rank
``r`` has ``arts_get_first_worker(r + 1) - arts_get_first_worker(r)``, and its
worker ``w`` is number ``arts_get_first_worker(r) + w`` of the run's
:c:func:`arts_get_total_workers`.  A number at or above the count is a program
error and ends the run with a fatal error: on the calling rank, before the
creation makes anything, when the EDT is homed there; otherwise on the EDT's
rank, when the creation arrives, naming the EDT, the worker, the count and the
creating rank.  A number of 65535 or above is refused on the calling rank.

Naming a worker places the body and changes nothing else.  The EDT's DataBlocks are
acquired by whichever thread makes it ready, as for any EDT, and its slots,
group, completion and depth are as with no worker named.

A worker takes first the EDTs that named it, in the order they became runnable;
then it takes work as it does without them: by default from its own deque,
newest first, then what it can steal from other threads (the ``scheduler`` key
of :doc:`../configuration/arts_cfg` gives each loop's order).  The EDTs that
named it come first because only it can run them, while its deque is open to
every idle worker.  First is of those it finds: a push still in progress on
another thread can hide its own EDT, those behind it and the one just ahead
from a look made at that moment.  Where no other worker is free to steal (a
rank of one worker, or one whose workers all have a steady stream of EDTs that
named them), the deques' EDTs wait for that stream to end, so an EDT that polls
by creating itself again on its worker must not wait for one of them.  EDTs
still queued for their worker when the run ends are abandoned, as those in a
deque are.

An EDT that named a worker is never stolen, so nothing bounds how long it waits
while its worker is inside another body, however many workers are idle.  And
it is queued for its worker only after its DataBlocks are acquired, so it holds
them while it waits: EDTs of this or another rank that need those blocks wait
with it.  Hence name a worker only when that worker is free by the time the
work becomes runnable, for work that returns to data it touched before: the
parts of an SPMD region, where thread *i* of each phase works on the same part
of an array and there are at most as many threads on a rank as workers.  Do not
name one for tasks, whose number and length vary: the runtime's own placement
keeps an EDT near the thread that made it ready and lets idle workers take what
is left, and naming workers gives that balance up.

``.worker`` is not read for a GPU EDT, which its device's queue serves.

Execution Guarantees
--------------------

- An EDT runs **exactly once** (or not at all if destroyed before firing).
- The runtime does **not** preempt a running EDT.
- An EDT whose hint names a worker runs on that worker
  (:ref:`edt_named_worker`).
- A CPU EDT's body **runs to completion on the worker thread that starts it**:
  the runtime never switches its stack or moves it to another thread. The one
  call the body makes that waits on that thread is a data-block create, and
  only in two cases: when its home is another rank and its rank's supply of
  that home's names of the block's size class is empty, when it waits for the
  home's batch of names, on every protocol (a shutdown ends the process around
  the wait); and, in a build that keeps payloads in a CXL store, when it makes
  an ``ARTS_DB`` block with bytes, whatever its home, when it waits for the
  lock the ranks share while another rank holds it as it takes the block's
  slot; a data-block release, downgrade or publish returns without waiting for
  another rank, and the EDT's later synchronizing operations and its later
  operations on the block take effect once the release has completed
  (:ref:`the OCR contract <ocr_contract>`). No call runs another body or
  leaves the thread. A GPU EDT's releases of its dependences, after its
  kernel, run on the CUDA callback thread.
- No runtime call runs another EDT's body inline: a call that makes an EDT
  ready (a create, a satisfy, an added dependence, a release that serves a
  waiting acquire) only queues it, and bodies run only from a worker's
  scheduler loop. Any other EDT, even one the body creates or makes ready,
  may run on a different worker unless its hint names this one, so a body must
  not expect thread-local state it sets to carry over to another EDT.
- ``.rank`` says where an EDT is created and first queued; ``.worker`` alone
  fixes where its body runs (:ref:`edt_rank_and_worker`).
- Static parameters are copied at creation; the runtime owns the copy.
