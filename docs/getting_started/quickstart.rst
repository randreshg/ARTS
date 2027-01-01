Quickstart
==========

This tutorial walks through a minimal ARTS program step by step.

.. contents:: On this page
   :local:
   :depth: 2

Program Structure
-----------------

Every ARTS program consists of three parts:

1. **EDT functions** — the async work units.
2. ``main_edt()`` — the program's one entry, which every program defines.
   The runtime creates it on rank 0 once rank 0's threads are up, with
   ``paramv[0] = argc`` and ``paramv[1] = argv`` (rank 0's process
   arguments, a pointer valid on rank 0 only).  Everything else, on every
   rank, starts from EDTs it creates.
3. ``main()`` — calls :c:func:`arts_rt` to start the runtime.  A program
   that calls ``arts_rt`` without defining ``main_edt`` links, and
   ``arts_rt`` refuses to start it.  Define ``main_edt`` in an object file
   the link includes: one only in an archive member nothing else pulls is
   not seen by the runtime and is refused the same way.  The header's
   declaration gives ``main_edt`` default visibility, so a program compiled
   with hidden visibility by default still exports it to the shared
   library.

.. code-block:: c

   #include "arts.h"

   /* 1.  EDT function ---------------------------------------------------- */
   void my_task(uint32_t paramc, const uint64_t *paramv,
                uint32_t depc, arts_edt_dep_t depv[]) {
       arts_printf("Hello from node %u, worker %u!\n",
                   arts_get_current_rank(), arts_get_current_worker());
       arts_shutdown();
   }

   /* 2.  Entry-point EDT ------------------------------------------------- */
   void main_edt(uint32_t paramc, const uint64_t *paramv,
                      uint32_t depc, arts_edt_dep_t depv[]) {
       (void)depc;
       (void)depv;
       /* paramv[0] = argc, paramv[1] = argv */
       arts_edt_create(my_task, 0, NULL, 0, NULL, NULL);
   }

   /* 3.  Entry point ----------------------------------------------------- */
   int main(int argc, char **argv) {
       return arts_rt(argc, argv);   /* does not return once running */
   }

Three idioms follow from the one entry.

**Arguments reach EDTs as parameters.**  ``main_edt`` parses scalars and
passes them as single parameter words.  Strings travel as a packed argument
block: :c:func:`arts_argv_paramc`, :c:func:`arts_argv_to_params` and, in the
receiving EDT, :c:func:`arts_argv_from_params`.  Parameters are copied with
the EDT, so the block reads the same on every rank.

.. code-block:: c

   /* in main_edt */
   int argc = (int)paramv[0];
   const char *const *argv = (const char *const *)paramv[1];
   uint32_t n = arts_argv_paramc(argc, argv);
   if (n == 0) { /* the block would not fit in a uint32_t */
       arts_shutdown();
       return;
   }
   uint64_t *words = malloc(n * sizeof(uint64_t));
   arts_argv_to_params(argc, argv, words);
   arts_edt_create(worker, n, words, 0, NULL,
                   &(arts_edt_hint_t){.rank = arts_get_total_ranks() - 1,
                                      .worker = ARTS_HINT_ANY_WORKER});
   free(words);

   /* in worker */
   const char *args[16];
   int count = arts_argv_from_params(paramv, paramc, args, 16);
   if (count < 0) { /* malformed, or more than 15 arguments */
       return;
   }

**Work on every rank is one EDT per rank.**  ``main_edt`` creates one EDT
per rank as members of a task group, and wires the group's latch to a
continuation created for rank 0 (see :doc:`/programming_model/task_groups`).
A body that reads or writes its process's memory, or takes the current rank as
its identity, names a worker beside its rank, so that it runs on that rank
also with the configuration key ``edt_steal`` set (:ref:`edt_moving`).  One
whose state is all in its parameters, blocks and events needs nothing, except
where it names in ``group`` a latch whose GUID came to it as a parameter, in a
slot or from memory (:doc:`/programming_model/task_groups`).  A per-rank EDT
that names a worker may leave state in its rank's memory for later EDTs on
that rank, which name one too.  Each such word has one writer, that rank's
EDT, and the group and message delivery order every later reader after it.
What other ranks need travels as parameters or data blocks.

.. code-block:: c

   arts_guid_t done = arts_event_create(&ARTS_EVENT_HINT_LATCH(1));
   for (unsigned int r = 0; r < arts_get_total_ranks(); r++) {
       arts_edt_create(init_rank, n, words, 0, NULL,
                       &(arts_edt_hint_t){.rank = r,
                                          .worker = 0,
                                          .group = done});
   }
   arts_guid_t cont = arts_edt_create(
       after_init, 0, NULL, 1, NULL,
       &(arts_edt_hint_t){.rank = 0, .worker = ARTS_HINT_ANY_WORKER});
   arts_add_dependence(done, cont, 0, DB_MODE_SCALAR);
   /* the opener's own count of the latch, released last */
   arts_event_satisfy_slot(done, NULL_GUID, ARTS_EVENT_LATCH_DECR_SLOT);

**A block's name exists after its create, and reaches other tasks as a
value.**  The EDT that produces a block creates it where it runs and hands
the name on: as a parameter, as a slot it satisfies, or, when the consumers
are created independently and know only an index, through an event of a
range that one EDT reserves.  Any EDT depends on the event of index ``r``
and finds the block's name in its slot (see :ref:`names-shared-across-ranks`).

.. code-block:: c

   /* in main_edt: one event per rank, member i homed on rank i % N */
   arts_guid_t range = arts_guid_reserve_range(ARTS_GUID_EVENT,
                                               arts_get_total_ranks(),
                                               ARTS_HINT_ROUND_ROBIN);
   uint64_t p[1] = {range};
   /* ... pass p to the per-rank EDTs ... */

   /* in the EDT on rank r, which names a worker: create its event and its
      block, fill and release the block, then satisfy the event with the
      block's name */
   unsigned int r = arts_get_current_rank();
   arts_event_hint_t eh = ARTS_EVENT_HINT_DEFAULTS;
   eh.guid = arts_guid_from_index((arts_guid_t)paramv[0], r);
   arts_guid_t evt = arts_event_create(&eh);
   void *ptr;
   arts_guid_t block =
       arts_db_create(&ptr, size, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
   /* ... fill ptr ... */
   arts_db_release(block);
   arts_event_satisfy(evt, block);

   /* any EDT: register a consumer on the event of some rank q; the
      consumer's slot 0 then holds the name of that rank's block */
   arts_event_add_dependence_to_edt(arts_guid_from_index(range, q), consumer,
                                    0, DB_MODE_SCALAR);

Configuration File
------------------

ARTS looks for ``arts.cfg`` in the current directory (or the path in
the ``ARTS_CONFIG`` environment variable).  A minimal configuration:

.. code-block:: ini

   [ARTS]
   worker_threads=4
   launcher=local

The annotated reference listing every recognized key is
``configs/example.cfg`` (documentation only — copy the entries you need
into your ``arts.cfg``). Ready-to-run localhost shapes live in
``configs/local/test/``:

.. code-block:: bash

   cp <arts-root>/configs/local/test/1n_20w.cfg ./arts.cfg

Building and Running
--------------------

Link your program against ``libarts.so`` (or ``libarts.a``).  Every ARTS
program is non-PIE, because task function pointers cross ranks as addresses:

.. code-block:: bash

   gcc -std=c17 -fno-pie -fno-PIE -no-pie -I<arts-root>/libs/include/public \
       -o hello hello.c -L<build-dir>/libs/src -Wl,-rpath,<build-dir>/libs/src \
       -larts -lpthread

With ``libarts.a`` in place of ``-larts``, add ``-lrt -lm -ldl -latomic``.  A
CMake project gets the same through ``find_package(ARTS)`` and
``ARTS::shared`` or ``ARTS::static``.

Run with the config file in the same directory:

.. code-block:: bash

   ./hello

Multi-Node Execution
~~~~~~~~~~~~~~~~~~~~

For SSH-based multi-node runs, list nodes in ``arts.cfg``:

.. code-block:: ini

   launcher=ssh
   node_count=4
   nodes=node1,node2,node3,node4
   ports=25000

Then launch normally — ARTS SSHs into each node automatically. ``ports`` is
required here and names one port: every rank listens on it and finds its
peers' port in its own copy of the config, so nothing but the config can
supply it. Pick a port below the kernel ephemeral port range (32768–60999); a
port inside it can randomly collide with outgoing connections' source ports.

A ``launcher=local`` run — several ranks on one machine, as the tests and the
benchmark harness use — names no ports at all: the ranks share a machine and so
cannot share a port, and the process you start finds a free block for all of
them before it starts them.
Setting ``ports`` there is a configure error.

On a SLURM cluster the launcher is detected from the scheduler's
environment — ``SLURM_PROCID``/``SLURM_NNODES`` override whatever
``launcher`` the config names — and the geometry follows the allocation:
node count from ``SLURM_NNODES``, the node list from the step, and the
per-rank thread count from ``SLURM_CPUS_PER_TASK``.  Only ``ports`` must
still come from the config, for the same reason as with ssh:

.. code-block:: ini

   ports=25000

.. code-block:: bash

   srun --ntasks-per-node=1 -N 4 -c 16 ./hello

One rank per node: the runtime refuses a step that starts more tasks than
the allocation has nodes.

Next Steps
----------

- :doc:`/programming_model/edt` — learn about EDT creation and signaling.
- :doc:`/programming_model/datablocks` — understand the DataBlock memory model.
- :doc:`/examples/index` — the example programs; the Fibonacci walkthrough
  (``examples/basics/fib.c``, built as ``build/examples/fib_example`` under
  ``ARTS_BUILD_EXAMPLES``) is :doc:`/examples/fib`.
