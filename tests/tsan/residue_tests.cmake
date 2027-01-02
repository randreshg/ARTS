# The ThreadSanitizer residue of the data-block payload boundary.
#
# The runtime orders every copy of a block's payload it makes itself.  The
# fabric provider's own copies are what an EDT the program leaves unordered
# can overlap: the program's race, whose read the memory model leaves
# unspecified, not the runtime's.  A test reaches that residue through the
# shape of its acquisitions on an arm:
#   R1  a read is served from a buffer that a writer on the serving rank, not
#       ordered with the reader, is writing (the owner under OWNER, the
#       home holding the write grant under HOME);
#   R2  a release publishes its write-through payload while another writer of
#       the same rank, not ordered with it, writes the block (a write turn
#       belongs to a rank, not to one EDT);
#   R3  a remote write-through release lands in the home's buffer in place
#       while a reader on the home, not ordered with it, reads it;
#   R4  a remote acquisition fetches the home's line while a writer on the
#       home, not ordered with it, writes it (FLUSH);
#   R5  a remote write-back lands in the home's line in place while a reader
#       on the home, not ordered with it, reads it (FLUSH);
#   R6  a publish that keeps its hold returns before its payload has been
#       sent, and its EDT then writes the block: writes that publication does
#       not carry, which no reader of it is ordered with (the write-through
#       publish of a HOME cell, which does not wait for its acknowledgement,
#       FLUSH's write-back).
# Under FLUSH and the HOME read source a release-class call returns before its
# payload has been sent: the releasing EDT's later synchronizing operations,
# its later operations on the block and its completion take effect after the
# home's acknowledgement, and so after the send, but an order another EDT takes
# from process memory (a flag, a counter) or from the call's return is no
# order with the publication.
# An exclusion arm (EXCL, the CXL store) orders every copy by its admission
# and has no residue; a single-rank run brings no fabric up.
#
# One entry per (test, cells): the cells whose residue kind reaches a shape in
# that test's program, the shapes, and the multinode variants that reach them
# (every multinode variant the test registers when VARIANTS is absent).  A
# ThreadSanitizer tree of one of those cells runs exactly those variants with
# the suppressions of the entry's shapes: the provider's send-side copies for
# R1, R2, R4 and R6, its receive-side copies as well only for an entry that
# lists R3 or R5.  Every other test keeps the provider's frames visible, so a
# provider-frame report there fails it.  A shape stays listed when a run
# happens not to reach it: whether it does depends on timing.  A shape must be
# one the cell's residue kind can reach (R1 on every kind but FLUSH, R2 and R3
# under the HOME read source only, R4 and R5 under FLUSH only, R6 under FLUSH
# and under the HOME read source).
#
# Cells: VAL/RETAIN/OWNER, INV/RETAIN/OWNER, VAL/RETAIN/HOME, VAL/PURGE/HOME,
# INV/RETAIN/HOME, INV/PURGE/HOME, FLUSH.

# RO readers on a rotating window of ranks, unordered with the round's
# writers on every rank, several writers per rank, homes round-robin.
arts_tsan_residue(coherence_writer_ro_overlap
    CELLS VAL/RETAIN/OWNER INV/RETAIN/OWNER SHAPES R1)
arts_tsan_residue(coherence_writer_ro_overlap
    CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME
    SHAPES R1 R2 R3)

# Readers on the other ranks, each served by the rank whose two chains of
# writers go on writing the block, the later steps not ordered with it.
arts_tsan_residue(db_unshared_release_soak
    CELLS INV/RETAIN/OWNER SHAPES R1)

# Two blocks homed on rank 0, each written by several unordered writers on
# both ranks and read on each rank by readers unordered with those writers.
arts_tsan_residue(db_two_block_readers
    CELLS VAL/RETAIN/OWNER INV/RETAIN/OWNER SHAPES R1)
arts_tsan_residue(db_two_block_readers
    CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME
    SHAPES R1 R2 R3)

# One writer and one reader per rank in each generation, unordered; the
# readers read nothing, so only the serve of a written buffer races.
arts_tsan_residue(cat_c_ref_balance
    CELLS VAL/RETAIN/OWNER INV/RETAIN/OWNER VAL/RETAIN/HOME VAL/PURGE/HOME
          INV/RETAIN/HOME INV/PURGE/HOME
    SHAPES R1)

# The first writer, off the home, against unordered readers: served by the
# writer's rank under OWNER on every variant; on the home itself only
# with two ranks, where the write-through publish and the FLUSH write-back
# land in the buffer they read.
arts_tsan_residue(db_no_acquire_remote_first_writer
    CELLS VAL/RETAIN/OWNER INV/RETAIN/OWNER SHAPES R1)
arts_tsan_residue(db_no_acquire_remote_first_writer
    CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME
    SHAPES R3 VARIANTS 2n_9w_1p)
arts_tsan_residue(db_no_acquire_remote_first_writer
    CELLS FLUSH SHAPES R5 VARIANTS 2n_9w_1p)

# Writers (atomic increments, several per rank) and readers that read
# nothing, unordered, on every rank.
arts_tsan_residue(excl_multiconsumer_queue
    CELLS VAL/RETAIN/OWNER INV/RETAIN/OWNER SHAPES R1)
arts_tsan_residue(excl_multiconsumer_queue
    CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME
    SHAPES R1 R2)

# Several unordered writers of one block on a rank that is not its home; a
# reader only after all of them.
foreach(_t IN ITEMS
        coherence_multi_writer_dist
        coherence_multi_writer_multi_db
        coherence_owner_ownership_reorder
        grant_purge_churn
        grant_purge_handback_regrant
        grant_one_request_per_grant
        quiescent_shutdown_no_residue
        shutdown_blocked_release_ends_contended)
    arts_tsan_residue(${_t}
        CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME
        SHAPES R2)
endforeach()

# One rank's write turn on a block homed elsewhere, shared by writers that
# are not ordered with each other and ended by each shape of its last
# release; the forced runs hold the same turns' publish steps.
arts_tsan_residue(db_write_turn_shapes
    CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME
    SHAPES R2 R6)
arts_tsan_residue(purge_handback_same_tenure
    CELLS VAL/PURGE/HOME INV/PURGE/HOME SHAPES R2 R6 VARIANTS 2n_9w_1p)
arts_tsan_residue(purge_handback_next_tenure
    CELLS VAL/PURGE/HOME INV/PURGE/HOME SHAPES R2 VARIANTS 2n_8w_2p)
# The joined schedule is the chain's second tenure meeting the first tenure's
# flight.
arts_tsan_residue(purge_handback_joined
    CELLS VAL/PURGE/HOME INV/PURGE/HOME SHAPES R2 VARIANTS 2n_8w_2p)

# The frontier's one writer per step, on its home, against the RO instances on
# other ranks, which never read it.
arts_tsan_residue(random_access_example_smoke
    CELLS VAL/RETAIN/OWNER INV/RETAIN/OWNER VAL/RETAIN/HOME VAL/PURGE/HOME
          INV/RETAIN/HOME INV/PURGE/HOME
    SHAPES R1)
arts_tsan_residue(random_access_example_smoke
    CELLS FLUSH SHAPES R4)

# The tile's home writes the force caches and the gradient blocks' quantities
# while the vertex-corner reduction and the face neighbours read other words
# of those blocks, unordered with the write.
arts_tsan_residue(lulesh_example
    CELLS VAL/RETAIN/OWNER INV/RETAIN/OWNER VAL/RETAIN/HOME VAL/PURGE/HOME
          INV/RETAIN/HOME INV/PURGE/HOME
    SHAPES R1)
arts_tsan_residue(lulesh_example
    CELLS FLUSH SHAPES R4)

# The writers a rank's first touch makes ready share the rank's turn,
# unordered, so under HOME a release publishes while another writer of that
# rank writes.  Their readers run on the same rank, and the reader on the
# block's home runs after every writer, so no read is served from a written
# buffer.
arts_tsan_residue(db_first_touch_settles_writers
    CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME
    SHAPES R2)
arts_tsan_residue(db_first_touch_settles_writers_fuzz
    CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME
    SHAPES R2)
arts_tsan_residue(db_first_touch_settles_mixed
    CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME
    SHAPES R2)
arts_tsan_residue(db_first_touch_settles_mixed_fuzz
    CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME
    SHAPES R2)
# A downgrader on the home re-reads the range no writer writes while writers
# on another rank, ordered after its hand-off, write the other range: each
# write-through release and each FLUSH write-back lands its whole image in the
# home's buffer in place, rewriting the downgrader's range with equal values
# under its reads.
arts_tsan_residue(db_downgrade_disjoint_remote
    CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME
    SHAPES R3
    VARIANTS 2n_9w_1p 2n_8w_2p)
arts_tsan_residue(db_downgrade_disjoint_remote
    CELLS FLUSH SHAPES R5 VARIANTS 2n_9w_1p 2n_8w_2p)

# A downgrader off the block's home raises a flag in process memory once its
# downgrade returned, and a co-writer of its write turn on that rank writes
# after the flag: an order from the call's return, so the downgrade's
# write-through payload can leave while the co-writer writes.
arts_tsan_residue(db_downgrade_cowriter
    CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME
    SHAPES R2)

# The publisher keeps its hold through a publish and stores into the block
# again at once, off the block's home; every other acquisition of the block is
# ordered with the publisher's.
arts_tsan_residue(db_publish_noop
    CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME FLUSH
    SHAPES R6)
arts_tsan_residue(db_publish_word
    CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME FLUSH
    SHAPES R6)
# The holder publishes a block and writes it again at once, then releases it.
arts_tsan_residue(db_release_orders
    CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME FLUSH
    SHAPES R6)

# The storer keeps its hold through a publish and writes the block again at
# once, off the block's home.
foreach(_t IN ITEMS db_sync_flag_same_calls db_sync_flag_same_control
        db_sync_flag_other_calls db_sync_flag_other_control
        db_sync_flag_destroy_calls)
    arts_tsan_residue(${_t}
        CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME
        SHAPES R6 VARIANTS 2n_8w_2p)
endforeach()
# Several writers of a rank publish one block while the others write it, and
# readers on every rank are unordered with those writers.
arts_tsan_residue(db_sync_soak
    CELLS VAL/RETAIN/OWNER INV/RETAIN/OWNER SHAPES R1)
arts_tsan_residue(db_sync_soak
    CELLS VAL/RETAIN/HOME VAL/PURGE/HOME INV/RETAIN/HOME INV/PURGE/HOME
    SHAPES R1 R2 R3 R6)

# The EDT that moves and a writer that waits on the rank it moves to, or two that
# waited on the rank it left, share that rank's write turn, unordered.  Every
# reader is ordered with every writer.
foreach(_t IN ITEMS held_h1 yours_travels_h0 yours_noted_h0 opens_under_note_h0
        asked_as_it_came_h0 parked_at_A_h1 parked_at_B_h0 two_blocks_undone_h1)
    arts_tsan_residue(edt_move_forced_${_t}
        CELLS VAL/RETAIN/HOME INV/RETAIN/HOME SHAPES R2 VARIANTS 2n_8w_2p)
endforeach()
foreach(_t IN ITEMS yours_noted_h2 opens_under_note_h2 parked_at_A_h1
        parked_at_A_h2 parked_at_B_h2 two_blocks_undone_h1 two_blocks_undone_h2)
    arts_tsan_residue(edt_move_forced_${_t}
        CELLS VAL/RETAIN/HOME INV/RETAIN/HOME SHAPES R2 VARIANTS 4n_4w_1p)
endforeach()
# The same where the right goes home with each turn: fewer writers meet there,
# since one that had asked before the EDT came runs after its turn.  In
# two_blocks_undone the two are on the second block, homed on the other rank.
foreach(_t IN ITEMS held_h1 parked_at_A_h1 parked_at_B_h0 two_blocks_undone_h0)
    arts_tsan_residue(edt_move_forced_${_t}
        CELLS VAL/PURGE/HOME INV/PURGE/HOME SHAPES R2 VARIANTS 2n_8w_2p)
endforeach()
foreach(_t IN ITEMS parked_at_A_h1 parked_at_A_h2 parked_at_B_h2)
    arts_tsan_residue(edt_move_forced_${_t}
        CELLS VAL/PURGE/HOME INV/PURGE/HOME SHAPES R2 VARIANTS 4n_4w_1p)
endforeach()
