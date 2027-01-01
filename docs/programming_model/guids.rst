GUIDs
=====

Every runtime object in ARTS — EDTs, DataBlocks, events — is
identified by a 64-bit **Globally Unique Identifier** (GUID), which names
no other object while its object lives.

.. contents:: On this page
   :local:
   :depth: 2

Bitfield Layout
---------------

An EDT's or an event's GUID:

.. code-block:: text

   ┌───────────────┬──────────────────────────────────────────┬─────────┐
   │ rank + 1 (12) │                 key (50)                 │ tag (2) │
   └───────────────┴──────────────────────────────────────────┴─────────┘
    Bits 63–52              Bits 51–2                          Bits 1–0

A data block's name:

.. code-block:: text

   ┌───────────────┬─────────────┬──────────────────────────────────┐
   │ rank + 1 (12) │ class (10)  │           position (42)          │
   └───────────────┴─────────────┴──────────────────────────────────┘
    Bits 63–52       Bits 51–42            Bits 41–0

- **rank + 1** (12 bits): the home node of the object plus one, so a run has
  at most 4 094 nodes (``ARTS_RANK_LIMIT``).  A word whose rank field is
  zero names nothing: ``NULL_GUID`` and every small value have it.  The field 4 095 appears only
  in the start word of a round-robin range.
- **key** (50 bits) of an EDT or an event: node-local unique key.  GUID-range
  arithmetic steps in units of the key, so a range's *i*-th member on one
  rank is its start word plus ``i << 2``, which never reaches the tag.
- **tag** (2 bits) of an EDT or an event: the lowest bit is set, and bit 1
  tells an EDT (``11``) from an event (``01``).
- **class** of a data block: the size hint of its length, a floating-point
  ``[exp:5 | man:5]`` count of 64-byte granules rounded up, so no block of a
  class is longer than the class's **bound**.  Classes 0 to 1 022 exist;
  class 0 holds the blocks of size zero, and the largest encodable length,
  ``ARTS_DB_SIZE_MAX``, is the last class.  A class's **stride** is its bound in
  bytes, and 64 for class 0.
- **position** of a data block: a byte position in the class's space on the
  block's home.  A block's name, the **start** that :c:func:`arts_db_create`
  returns, has a position that is a multiple of the class's stride, so its six
  lowest bits are clear.  The other words of the block follow it: the word
  *start* + *k*, for *k* below the block's length, names the block and its
  byte *k* (every *k* below the stride reduces to the same start).

No bit of a GUID is a kind.  :c:func:`arts_guid_get_kind` decodes the kind of
an object's own name: the reserved kind for a word whose rank field is zero,
a data block when the lowest bit is clear, otherwise an event (tag ``01``) or
an EDT (tag ``11``).  It cannot tell a value from a name, and it answers for a
data block's start only: a word inside a block may have its lowest bit set,
and then reads as an event's.

.. _words-of-a-block:

Words of a data block
~~~~~~~~~~~~~~~~~~~~~

Any word of a data block names the block.  Every entry that takes a data block
accepts one: a dependence slot (``depv[i].guid`` keeps the word the slot was
satisfied with, and ``depv[i].ptr`` is the address of the byte it names, the
block's base plus the word's offset), :c:func:`arts_db_release`,
:c:func:`arts_db_downgrade_release`, :c:func:`arts_db_publish` and
:c:func:`arts_db_destroy`.  A value that only travels (a satisfy's data, an
event's value, a task's result) is carried as given.
:c:func:`arts_add_dependence`, alone, reads its source by the lowest bit of the
word, so it takes a block by its start.  Where a mode comes with the word (a
satisfy, a slot given to :c:func:`arts_edt_create`), a word in ``DB_MODE_RO``
or ``DB_MODE_RW`` is always a data block's word, at any offset.  Two slots of
one task that name one block by different words hold the block once.

Five inline queries in ``arts.h`` decode a word, pure functions of it that say
nothing of whether the block exists:

- ``arts_db_start(word)`` is the block's start and ``arts_db_offset(word)`` the
  byte the word names, its position less the start's;
- ``arts_db_stride(word)`` and ``arts_db_size_bound(word)`` are the stride and
  the bound of the word's class (the bound is 0 for class 0);
- ``arts_db_home(word)`` is the home rank.

None of them says how long a block is: ``arts_db_size_bound`` is the bound of
the word's class, which the word alone gives for any block.  The block's own
length, the ``len`` of its create, is what :c:func:`arts_db_get_size` says of a
block the calling EDT holds (:doc:`datablocks`).

They are meaningful on a word of a block's form: a rank field from 1 to
``ARTS_RANK_LIMIT`` and a class below ``ARTS_DB_CLASS_COUNT`` (the class
field's all-ones value, 1 023, is no class).  ``ARTS_WORD_RANK_SHIFT``,
``ARTS_WORD_CLASS_SHIFT``, ``ARTS_WORD_POSITION_MASK``,
``ARTS_DB_BOUND_OF_HINT`` and ``ARTS_DB_STRIDE_OF_HINT`` are the field
positions and the class arithmetic the queries are made of.

A word names a byte of its block, so its offset is below the block's length.
A word past the block's length, and a word of a block that was destroyed, name
nothing defined: once the block's destroy round has ended, its name may name a
later block (see `Reuse and generations`_), and a use of such a word may meet
that block.  A normal build detects neither, and a Debug build stops the run
on a word past the length wherever the block's exact length is known;
:c:func:`arts_db_get_size`, which has the length in hand, ends the run on such
a word in every build.  A use
of a destroyed block's word that reaches the block's home while no block holds
the name waits there for the block the name names next, which it then meets;
the teardown of a tree built with ``ARTS_DEBUG_TEARDOWN`` counts a use still
waiting at the end of the run among the work left undone.
``ARTS_DEBUG_DB_NAME_QUARANTINE`` keeps a returned name out of use for longer,
so such a use is more likely to find no block than a later one
(:doc:`/getting_started/installation`, build options).
An entry that takes a DataBlock reduces whatever word it is given, so handing
it a word that is no block's (an EDT's or an event's GUID, or any other value)
is a program error with an undefined outcome: such a word can reduce to the
start of a live block.  One that reduces to the start of no block, and whose
home is a rank of the run, parks silently at that home like the use of a
destroyed block's word above: an EDT whose slot names it never runs, a destroy
of it returns having done nothing, and only the count of work left undone that
the teardown of a tree built with ``ARTS_DEBUG_TEARDOWN`` prints shows it.  A
word whose home is no rank of the run ends the run at the acquisition or the
destroy, with an error naming the word.  An operation on an EDT or an event
whose GUID names such a home ends the run too, with an error naming the rank.

Inspecting GUIDs
----------------

.. code-block:: c

   arts_guid_t guid = ...;

   unsigned int rank = arts_guid_get_rank(guid);
   arts_guid_kind_t kind = arts_guid_get_kind(guid);
   bool local = arts_guid_is_local(guid);

``arts_guid_get_rank(NULL_GUID)`` is 4 095, which is no rank of any run, and
``arts_guid_is_local(NULL_GUID)`` is false.

For a data block, :c:func:`arts_guid_get_rank` and :c:func:`arts_guid_is_local`
answer the block's home for any word of the block.

GUID Ranges
-----------

For bulk allocation, use GUID ranges to reserve a contiguous block of
keys:

.. code-block:: c

   arts_guid_t start =
       arts_guid_reserve_range(ARTS_GUID_EVENT, 100, target_node);

   for (unsigned int i = 0; i < 100; i++) {
       arts_guid_t g = arts_guid_from_index(start, i);
       /* use g ... */
   }

Round-Robin Allocation
~~~~~~~~~~~~~~~~~~~~~~

To distribute the homes of a range evenly across nodes, pass the
``ARTS_HINT_ROUND_ROBIN`` sentinel rank (member ``idx`` is homed on rank
``idx % nrank`` and takes the key ``base + idx / nrank``); every
rank that derives members needs the range GUID, which one EDT passes on
(see `Names shared across ranks`_):

.. code-block:: c

   arts_guid_t start =
       arts_guid_reserve_range(ARTS_GUID_EVENT, total_count,
                               ARTS_HINT_ROUND_ROBIN);

.. _names-shared-across-ranks:

Names shared across ranks
~~~~~~~~~~~~~~~~~~~~~~~~~

A program names a data block only after its create: the name is what
:c:func:`arts_db_create` returns.  The task that produces a block creates
it, on the rank where it runs, fills it and releases it, and then hands its
name on along an edge the program already has:

- as a **parameter** of a task it creates;
- as a **slot** of a task that already exists, which it satisfies with
  :c:func:`arts_edt_satisfy_slot`;
- as the value of an **event** it satisfies, when the consumers are created
  independently of the producer and know the block only by an index.

The last form uses a range of events.  A reserved GUID or range is private
to the EDT that reserved it; ranks share a name only by passing it on:

- **Reserve once.** One EDT calls
  ``arts_guid_reserve_range(ARTS_GUID_EVENT, n, ARTS_HINT_ROUND_ROBIN)``
  (member ``i`` is homed on rank ``i % N``) or the same call with one
  explicit home rank.
- **Pass the range GUID** in parameters or a data block.
- **Derive anywhere.** Any EDT on any rank derives
  ``arts_guid_from_index(range, i)`` and gets the same GUID.
- **Create the event before its satisfy.** The producer of block ``i``
  creates event ``i`` with ``hint.guid`` set to that member; every other EDT
  names the event through the same derivation.
- **Satisfy after the release.** The producer satisfies event ``i`` with the
  block's name after its last write and its release.  Consumers depend on
  event ``i`` and find the block's name in their slot.
- **Do not reserve twice.** Separate reserves give separate ranges, so two
  EDTs that each reserve "the same" range name different objects.

A task that only destroys a block gets its name the same two ways without
acquiring it: a ``DB_MODE_SCALAR`` dependence on event ``i``, or a direct
:c:func:`arts_edt_satisfy_slot` from a producer that knows the name.  It
destroys the block after the block's last reader, and the event after the
last dependence on it was served.

The OCR shim's ``ocrGuidRangeCreate`` / ``ocrGuidFromIndex`` follow the same
model for a range of events or of EDTs.

``NULL_GUID``
-------------

The sentinel ``NULL_GUID`` (``0x0``) represents an absent or invalid
GUID.  Always check against it before dereferencing:

.. code-block:: c

   if (guid != NULL_GUID) {
       /* safe to use */
   }

``NULL_GUID`` names no EDT and no event: :c:func:`arts_edt_destroy`,
:c:func:`arts_edt_satisfy_slot`, :c:func:`arts_event_destroy`,
:c:func:`arts_event_satisfy` and :c:func:`arts_event_satisfy_slot` called
with it as their object do nothing and send nothing.
:c:func:`arts_db_destroy` of it prints a warning and returns.

.. _labeled-guid-reuse:

Labeled GUIDs: one rule for EDT and event creates
-------------------------------------------------

An EDT's or an event's GUID can be named before its object exists: an index
into a reserved range (:c:func:`arts_guid_reserve_range` +
:c:func:`arts_guid_from_index`, or ``ocrGuidFromIndex`` through the OCR shim)
passed as ``hint.guid`` to :c:func:`arts_edt_create` or
:c:func:`arts_event_create`.  A data block takes no such name: its GUID is
issued by :c:func:`arts_db_create` itself.  Every create of a labeled GUID —
EDT or event, whatever property it carries — follows one rule at the rank
whose route slot the object occupies:

- **The slot is empty:** the create installs its object, then replays the
  messages that reached the GUID before it (a satisfy, a dependence, a
  channel's try, a destroy).
- **The slot holds a live object:** the create waits, parked on the slot.
  Nothing is replaced, dropped or reported.  When the occupant's life ends —
  its destroy, or, for an EDT, its completion — the parked create installs
  as the GUID's **next generation**.

Every other message keeps its own rule: it runs against the object the slot
holds, and while the slot is empty it waits for the next install.  A create
parked behind an occupant that never ends stays parked until the run ends,
where the teardown walk of a tree built with ``ARTS_DEBUG_TEARDOWN`` counts it
among the work left undone (the ``ooo`` contributor), so the shutdown is
reported non-quiescent.

What a create returns does not depend on whether it waited:
:c:func:`arts_event_create` and :c:func:`arts_edt_create` return the GUID.

The OCR standard's two checked properties have no native counterpart, and
the OCR shim accepts and ignores both:

``GUID_PROP_CHECK``
    the standard reports ``OCR_EGUIDEXISTS`` to a creator whose label is
    taken.  "Already exists" is not a fact the runtime can state when a
    creator asks: a create on another rank is fire-and-forget, and a create
    that lands before the destroy of the previous generation would be told
    about a generation the program has already retired.  No creator is told
    anything about a label.

``GUID_PROP_BLOCK``
    the standard waits until the label can be created again.  That is what
    every create does.

Reusing a label
~~~~~~~~~~~~~~~

An event's label can be destroyed and created again:

.. code-block:: c

   arts_event_destroy(g);               /* generation k   */
   hint.guid = g;
   arts_event_create(&hint);            /* generation k+1 */

The destroy and the create need no ordering between them: a create that
reaches the slot before the destroy waits for it.  An EDT's completion ends
its life the same way — the runtime retires the EDT's GUID before its
completion event or its group is signalled, so a task gated on either can
create the GUID's next generation.  The create is the only message the
runtime holds back for a destroy (see `Reuse and generations`_).

Concurrent creates are undefined
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Two creates of one GUID with no end of life between them are **undefined**:
exactly one installs, and every other one parks for a destroy the program
may never issue.  The runtime does not arbitrate them, report them, or carry
logic to survive them.  A parked EDT create holds open the group its
creator joined it to; a parked event create keeps its payload
until a destroy of the occupant admits it, or to the end of the run if none
comes.  A defined program has at most one create of a GUID pending at any
time.

Data blocks: the block and a rank's cache
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

A create makes the **block**: the object at its home, which every operation
on the block is ordered against.  Its GUID is issued by that create, carries
an upper bound on the block's size, and names the block until the block's
destroy round ends.  A
rank's **cache** of a block is a different thing — the landing and coherence
state that rank keeps for it, made the first time the rank touches the block
and never by a create.

The name is one of the block's home's.  A create whose home is the creator's
own rank issues the name, installs the block and returns, and sends nothing.
A create whose home is another rank takes the name from its own rank's supply
of that home's names of the block's size class (first a share fixed by the
run's rank count, then the batches the home hands out when asked), installs
its own descriptor on its rank (a create under ``ARTS_DB_PROP_NO_ACQUIRE``
makes none), sends the home one message that names the block, and returns: the
home installs the block when the message arrives.  Only a create that finds
the supply empty waits for a name, its worker sleeping until the home's batch
of names arrives.  The creator names the block when its create returns, so a
message that names it can reach the home before the home has installed it:
such a message waits on the home's out-of-order queue, as an EDT's or an
event's does before its object, and runs when the block is installed.  On the
arms where a creator's first publish goes back to the home ({VAL,INV}·HOME,
FLUSH, and EXCL·PURGE with its payload in rank memory), the home answers an
acquiring create of a block with bytes with the credit for that publish; the
creator does not wait for the answer, and a publish that finds no credit
announces instead.  A hint that names no rank of the run ends the run at the
create.

Reuse and generations
~~~~~~~~~~~~~~~~~~~~~

ARTS's own model gives every EDT and every event a fresh GUID and never reuses
one; a data block's name is the one the runtime issues again.  The home
returns a block's name to its size class when the block's destroy round ends,
and a later create of the class on that rank may issue it for another block.
The name of a block of a GPU kind (``ARTS_DB_GPU``, ``ARTS_DB_GPU_PIN``) is
never returned.  Destroy, dependence, try, satisfy and acquire are
fire-and-forget, as is the create of an event or an EDT, and so are a release
(an explicit one, the one a destroy runs on its caller's own hold, or the
EDT's end), a downgrade and a publish: each returns without waiting for
another rank, and what the release awaits holds the EDT's later synchronizing
operations and its later operations on the block in the EDT's own queue; a
data-block create whose home is another rank returns without waiting too, but
for one that finds its rank's supply of that home's names empty, which waits
for the home's batch of names, and, in a build that keeps payloads in a CXL
store, for a create of an ``ARTS_DB`` block with bytes, whatever its home,
which waits for the lock the ranks share while another rank holds it as it
takes the block's slot: the only points where a worker waits for another rank,
so no task's time includes a round trip it does not need; a message for
an EDT or an event that arrives before the object exists waits on the home's
out-of-order queue until the object is installed, and so does a message that
names a data block and reaches the block's home before the home has installed
it (a create is fire-and-forget, so the message that installs the block can
arrive after one that names it), an acquisition or a destroy made at the home
before then included.  A destroyed block stays in its route slot at its home
until its destroy round ends: a read request that reaches the home meanwhile
is answered GONE, and any other message that names the block waits.  When the
round ends the block leaves the slot, what waits on the slot is sent on by the
name, and the name returns to its size class; a message for the destroyed
block that reaches the home afterwards waits there too, to the end of the run
or until a later block is installed under the name, which it then meets (a
Debug build ends the run instead where that block is created on the home's own
rank, with an error that names the waiting message as the program's fault).  A
message that names a data block reaches any other rank only when that rank
already holds the block (a caching rank installs its descriptor before the
request that makes the home name it), and one that finds no block there ends
the run with an error naming the block (under VAL, under INV and under EXCL, a
read request, or a hop of one, that finds no block is answered GONE instead,
and a read request whose readers its node's write permission already served is
the one a legal destroy can overtake: its requester closes it with no error).
Labeled GUIDs, and destroying and creating one GUID again, are there to run
OCR programs that use them; they exist for events and EDTs only, since a data
block's name comes from its create and names one block at a time.

A GUID carries no generation.  Telling one generation of a label from the
next would need every message that names the GUID — satisfies, dependences,
tries, EDT parameters, coherence messages — to carry the generation as well,
the piggybacked state the coherence protocols are designed without, or a create
or destroy that waits for a reply.  Neither is provided, so in a program
that reuses a label a message meant for one generation can be applied to
another: a satisfy, a dependence registration or a try that reaches the slot
while the previous generation is still installed (before the event's destroy
or the EDT's completion) is applied to it.  A program written to ARTS's model,
with a fresh GUID for every object, never meets this.  Where an OCR program
reuses a label, or creates one label from two tasks (undefined, above), the
fix belongs in the program: one creator per label, and a fresh label for
each lifetime.

A data block's name is reused without a label, and carries no generation
either.  A message that names a block is resolved by the name at the rank
that receives it, so the program keeps one premise: after a block's destroy,
every word of it names nothing defined, and a later use of such a word may
meet another block.  The destroy follows the release of every hold on the block
(:doc:`datablocks`, "Release and Lifetime"), which leaves no acquisition,
release or request for the block outstanding when the name returns.  A use of
a destroyed block's word that reaches the block's home waits there and meets
the block next installed under the name, which runs it as a use of that block:
the runtime cannot tell the two apart, and reports a use only when the run
ends with it still waiting (the teardown of a tree built with
``ARTS_DEBUG_TEARDOWN`` counts it among the work left undone).  At any other
rank a message that finds no block ends the run with an error naming the
block, but one that meets a later block there cannot be told from a use of
that block.  A program that destroys a block and goes on using one of its words
is fixed in the program: the words of a destroyed block are not kept.
