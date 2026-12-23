Events
======

Events are ARTS's synchronization primitive.  They serve two roles at
once: **control flow** (an EDT runs only after the events it depends on
have fired) and **data plumbing** (a fired event delivers a data GUID —
typically a DataBlock — into each dependent's slot).

.. contents:: On this page
   :local:
   :depth: 2

Creating Events
---------------

All events are created through a single hint-driven entry point:

.. code-block:: c

   arts_guid_t arts_event_create(const arts_event_hint_t *hint);

Passing ``NULL`` is equivalent to ``ARTS_EVENT_HINT_DEFAULTS`` (a latch
event with an initial count of 1 — single satisfy fires).  The hint
selects between the two event kinds and their parameters:

.. list-table::
   :header-rows: 1
   :widths: 30 70

   * - Hint field
     - Meaning
   * - ``rank``
     - Home rank of the event (``ARTS_HINT_CURRENT_RANK`` = current
       node, the default).
   * - ``latch``
     - Initial latch counter (default 1).  Latch events only.
   * - ``channel``
     - ``true`` selects a CHANNEL event (multi-fire FIFO, see below).
   * - ``discard_data``
     - ``true`` makes a latch publish ``NULL_GUID`` when it fires;
       otherwise it preserves the firing satisfy's payload (the default).
       Ignored for CHANNEL events.  The OCR shim sets this for OCR latch
       events, whose output carries no data.
   * - ``auto_destroy``
     - ``true`` reclaims a latch at its fire instead of letting it linger,
       so every dependence and every other satisfy must arrive before the
       fire; it cannot be combined with ``nb_deps`` (COUNTED, below).
       Whether and how an event is reclaimed is the program's choice.
   * - ``guid``
     - Pre-reserved GUID from :c:func:`arts_guid_reserve`
       (``NULL_GUID`` = auto-allocate).  The GUID's home rank then
       overrides ``rank``.  A create of a GUID whose event is live
       waits, parked at the home, until that event is destroyed, and
       then installs as the GUID's next event (see :doc:`guids`).

Convenience macros build the common hints:
``ARTS_EVENT_HINT_LATCH(counter_init)``, ``ARTS_EVENT_HINT_DEFAULTS``,
and ``ARTS_EVENT_HINT_CHANNEL``.

Latch Events (Fire-and-Linger)
------------------------------

A latch event maintains an integer counter.  Satisfies on the
``ARTS_EVENT_LATCH_DECR_SLOT`` decrement it; satisfies on the
``ARTS_EVENT_LATCH_INCR_SLOT`` increment it.  When a decrement brings the
counter to exactly zero the event **fires**, delivering its data GUID to every
registered dependent; it never fires at creation or on an increment, so a latch
created at zero or below fires only once increments have lifted it above zero
and a decrement brings it back.

A fire's deliveries to EDTs are made by the thread that fires and by idle
workers of its rank, side by side: the deliveries of one fire have no order
among themselves, and the satisfy that fires may return before its
dependents' slots are satisfied.  A delivery to an EDT on another rank is a
message, as any satisfy of such an EDT is.

Firing is a state transition — *fire is not destroy*.  A fired event
**lingers**: any :c:func:`arts_add_dependence` registered after the fire is
satisfied immediately from the stored fire data, until the event is reclaimed:
by :c:func:`arts_event_destroy`, at the fire for an ``auto_destroy`` event, or
once a declared consumer count has registered (COUNTED, below).  A satisfy
arriving past the fire is silently absorbed while the event lingers.

The lingering single-fire OCR event flavors (ONCE, IDEMPOTENT, STICKY) are
all subsumed by this unified fire-and-linger + silent-over-satisfy model:
each is ``ARTS_EVENT_HINT_DEFAULTS`` (``ARTS_EVENT_HINT_LATCH(1)``).
COUNTED is not: ``ARTS_EVENT_HINT_COUNTED(nb_deps)`` fires once like
``LATCH(1)``, but its declared consumer count is real — the event destroys
itself once all ``nb_deps`` dependences have registered.

Signaling (Satisfy)
-------------------

.. code-block:: c

   /* Common case: decrement, optionally carrying a data GUID. */
   void arts_event_satisfy(arts_guid_t event_guid, arts_guid_t data_guid);

   /* Explicit slot: ARTS_EVENT_LATCH_DECR_SLOT or
    * ARTS_EVENT_LATCH_INCR_SLOT. */
   void arts_event_satisfy_slot(arts_guid_t event_guid,
                                arts_guid_t data_guid, uint32_t slot);

:c:func:`arts_event_satisfy` is the OCR-aligned convenience wrapper for
the DECR slot; call :c:func:`arts_event_satisfy_slot` directly only
when you need INCR.  Cross-rank calls are forwarded to the event's home
rank.  There is no public API to inspect fire state — observe a fire by
chaining a dependent EDT off the event.

Wiring Dependencies
-------------------

.. code-block:: c

   /* The dependent is an EDT: the event's data lands in its slot. */
   void arts_event_add_dependence_to_edt(arts_guid_t event, arts_guid_t edt,
                                         uint32_t slot,
                                         arts_db_access_mode_t mode);

   /* The dependent is an event: the fire satisfies its slot. */
   void arts_event_add_dependence_to_event(arts_guid_t event,
                                           arts_guid_t dest_event,
                                           uint32_t slot);

   /* A channel's non-queueing take: the oldest unmatched satisfy, or
    * NULL_GUID in DB_MODE_SCALAR at once. */
   void arts_event_try_dependence_to_edt(arts_guid_t channel, arts_guid_t edt,
                                         uint32_t slot,
                                         arts_db_access_mode_t mode);

   /* OCR's polymorphic entry over the two that register a dependent. */
   void arts_add_dependence(arts_guid_t source, arts_guid_t destination,
                            uint32_t slot, arts_db_access_mode_t mode);

A dependent is registered on an event by one of two typed entries, and the
call states what the dependent is.
:c:func:`arts_event_add_dependence_to_edt` registers an EDT: when the event
fires, its data lands in the EDT's ``slot`` with the given access mode
(``DB_MODE_RO``, ``DB_MODE_RW``, or ``DB_MODE_SCALAR`` for values and pure
notifications), as by :c:func:`arts_edt_satisfy_slot`.
:c:func:`arts_event_add_dependence_to_event` registers another event: the
fire satisfies that event's ``slot`` (``ARTS_EVENT_LATCH_DECR_SLOT`` or
``ARTS_EVENT_LATCH_INCR_SLOT``) with the data, as by
:c:func:`arts_event_satisfy_slot`, which takes no access mode.
:c:func:`arts_event_try_dependence_to_edt` registers no dependent; it is for
CHANNEL events only (see below): it does not wait for a satisfy, it takes one
if the channel holds one.
The calling rank checks both names first: an ``event`` that is not an event,
or a destination that is not what the entry names (an EDT for the try), is a
program error that ends the run with a fatal error naming both GUIDs (a
reserved GUID of the right kind passes before its object exists).  It checks
the mode of a dependence that ends in an EDT's slot too: it is the one the
event's data is delivered in, ``DB_MODE_RO``, ``DB_MODE_RW`` or
``DB_MODE_SCALAR``, and any other, ``DB_MODE_NULL`` included, ends the run with
a fatal error.

An EDT is registered once it has its GUID.  The slots given to its creation
(``depv`` of :c:func:`arts_edt_create`) are words, never events: an event's
slot is left ``DB_MODE_NULL`` there, and the registration follows the creation,
or precedes it under a reserved GUID.

:c:func:`arts_add_dependence` is OCR's polymorphic entry over the two typed
entries that register a dependent.  It reads what ``destination`` is from its
GUID and what ``source`` is from the lowest bit of its word: a source whose
lowest bit is set must be an event, and is registered as by the typed entry
that matches the destination;
a source whose lowest bit is clear (``NULL_GUID``, a DataBlock's start or any
other even word) satisfies the destination at once with that value, through
:c:func:`arts_edt_satisfy_slot` or :c:func:`arts_event_satisfy_slot`, whether
or not it names a block.  A destination that is neither an EDT nor an event,
or a source whose lowest bit is set and that is not an event, is a program
error that ends the run with a fatal error naming both GUIDs.

An event may depend on an event that depends on another, and so on: a chain
of linked events may be of any length, and a fire that runs through it uses no
more of the thread's stack than a short one.

Channel Events
--------------

A CHANNEL event (``ARTS_EVENT_HINT_CHANNEL``) is persistent and
multi-fire: its satisfies, dependences and tries are served in the order
they arrive at the channel's home, and each satisfy goes to exactly one
taker, a registered dependent or a try that takes it: the oldest unmatched
satisfy to the oldest waiting dependent.  Without tries, the *g*-th satisfy
delivers its data GUID to the *g*-th registered dependent — one consumer per
generation; a try takes one satisfy out of that sequence.
Producer and consumer sides may run ahead of each other in either direction;
the runtime queues the unmatched side, which is bounded by memory.

.. code-block:: c

   arts_event_hint_t h = ARTS_EVENT_HINT_CHANNEL;
   arts_guid_t ch = arts_event_create(&h);

   arts_event_satisfy(ch, data_db);          /* generation g produced  */
   arts_add_dependence(ch, edt, 0, DB_MODE_RW); /* generation g consumed */

Channel events suit iterative algorithms where data is produced in
rounds and each round has a dedicated consumer.

A try (:c:func:`arts_event_try_dependence_to_edt`) is decided at the
channel's home in the same arrival order and never queues.  If an unmatched
satisfy is there, the oldest one is delivered to the EDT's ``slot`` with the
try's ``mode``, as a dependence registered at that moment would receive it;
otherwise the slot is satisfied at once with ``NULL_GUID`` in
``DB_MODE_SCALAR`` and the try leaves nothing on the channel.  In
``DB_MODE_SCALAR`` a taken satisfy whose data is ``NULL_GUID`` reads like a try
that took nothing; a program that must tell them apart tries in
``DB_MODE_RO`` or ``DB_MODE_RW``, or satisfies the channel with non-null
words.  The calling rank checks that ``channel`` is an event and ``edt`` an
EDT; that the event is a channel is checked at its home, which ends the run
there with a fatal error naming both GUIDs and the slot, since the caller,
possibly on another rank, cannot be told.  There is no try that names an
event as its destination.

A channel as a lock
^^^^^^^^^^^^^^^^^^^

A channel holding one satisfy is a lock whose token is that satisfy: the
creator satisfies it once, *set* is a dependence (the EDT runs when it holds
the token), *unset* is a satisfy that returns the token, and *test* is a try,
which gets the token if it is free and ``NULL_GUID`` in ``DB_MODE_SCALAR``
otherwise.

.. code-block:: c

   arts_event_satisfy(lock, token);                    /* initially free */
   arts_add_dependence(lock, owner_edt, 0, DB_MODE_SCALAR);   /* set    */
   arts_event_satisfy(lock, token);                           /* unset  */
   arts_event_try_dependence_to_edt(lock, probe_edt, 0,
                                    DB_MODE_SCALAR);          /* test   */

A channel as a counting semaphore
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

A channel created with *k* initial satisfies is a semaphore with *k*
permits: *acquire* is a dependence, *release* is a satisfy, and *try-acquire*
is a try.  A try takes a permit exactly when one is free in arrival order,
that is, when the satisfies that reached the home before it outnumber the
dependences and the tries that took a permit before it; a try that found none
leaves nothing behind.

A test sent to a remote home right after the same task's release can be
decided first: the transport keeps no order between messages of one sender,
so a release is seen by a later test only if the release arrived first.  A
program that needs its own release seen homes the channel on its own rank and
releases only once the channel is installed there, as a task that releases a
satisfy it took from the channel always does: a release that reaches the home
before the channel's create waits for it, and a test issued while the create
is installing can be decided before that release.

Latches as Task Groups
----------------------

A latch whose counter tracks the live EDTs of a *task group* gives
hierarchical termination detection: it fires when the group has fully
drained.  It is an ordinary latch event, with no hint of its own; EDTs join it
through ``arts_edt_hint_t.group``, and an EDT's ``completion_event`` names an
event the same way.  See :doc:`task_groups`.

Destroying Events
-----------------

Because fired events linger, an event is eventually released with
:c:func:`arts_event_destroy`, unless it reclaims itself (``auto_destroy``, a
declared consumer count):

.. code-block:: c

   void arts_event_destroy(arts_guid_t guid);

Destroy removes the event's route-table entry.  A labeled GUID may be
created again, before or after the destroy lands: a create that finds the
event still live waits for the destroy and then installs as the GUID's
next generation.  A satisfy, dependence registration or try that reaches the
home while no event is installed waits for the next install of the GUID and
is decided against it, so a try with no later create is never answered; one
that arrives while an event is installed runs against it.  A GUID carries no
generation, so a message meant for the next generation can meet this one; a
program written to ARTS's model gives every lifetime a fresh GUID, and an
OCR program that reuses a label is fixed in the program (see
:ref:`labeled-guid-reuse`).
Destroying a channel frees its unmatched satisfies and dependences
undelivered; a destroyed lock that still holds its token drops it.  On several
ranks a destroy is ordered after the token's arrival only by taking the token
first, with a dependence whose continuation destroys the channel, since the
transport keeps no per-sender order.
An ``auto_destroy`` event is reclaimed when it fires and must not be
destroyed manually.

Minimal Example
---------------

A two-producer fan-in (cf. ``tests/ocr/event_chain.c``): the dependent
EDT runs only after both satisfies arrive.

.. code-block:: c

   void dependent_edt(uint32_t paramc, const uint64_t *paramv,
                      uint32_t depc, arts_edt_dep_t depv[]) {
       /* runs once the latch drained to zero */
   }

   void main_edt(uint32_t paramc, const uint64_t *paramv,
                 uint32_t depc, arts_edt_dep_t depv[]) {
       arts_event_hint_t h = ARTS_EVENT_HINT_LATCH(2);
       arts_guid_t ev = arts_event_create(&h);

       arts_guid_t dep = arts_edt_create(dependent_edt, 0, NULL, 1, NULL, NULL);
       arts_add_dependence(ev, dep, 0, DB_MODE_SCALAR);

       /* Two producers each decrement the latch; the second fires it. */
       arts_event_satisfy_slot(ev, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
       arts_event_satisfy_slot(ev, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);
   }
