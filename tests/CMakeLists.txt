###############################################################################
## This material was prepared as an account of work sponsored by an agency 
## of the United States Government.  Neither the United States Government 
## nor the United States Department of Energy, nor Battelle, nor any of 
## their employees, nor any jurisdiction or organization that has cooperated 
## in the development of these materials, makes any warranty, express or 
## implied, or assumes any legal liability or responsibility for the accuracy, 
## completeness, or usefulness or any information, apparatus, product, 
## software, or process disclosed, or represents that its use would not 
## infringe privately owned rights.
##
## Reference herein to any specific commercial product, process, or service 
## by trade name, trademark, manufacturer, or otherwise does not necessarily 
## constitute or imply its endorsement, recommendation, or favoring by the 
## United States Government or any agency thereof, or Battelle Memorial 
## Institute. The views and opinions of authors expressed herein do not 
## necessarily state or reflect those of the United States Government or 
## any agency thereof.
##
##                      PACIFIC NORTHWEST NATIONAL LABORATORY
##                                  operated by
##                                    BATTELLE
##                                    for the
##                      UNITED STATES DEPARTMENT OF ENERGY
##                         under Contract DE-AC05-76RL01830
##
## Copyright 2019 Battelle Memorial Institute
## Licensed under the Apache License, Version 2.0 (the "License");
## you may not use this file except in compliance with the License.
## You may obtain a copy of the License at
##
##    https://www.apache.org/licenses/LICENSE-2.0 
##
## Unless required by applicable law or agreed to in writing, software
## distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
## WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
## License for the specific language governing permissions and limitations
###############################################################################

# Programs here check their verdicts with assert(): a build type that
# defines NDEBUG must not compile those checks out and let a test pass with
# nothing checked.
add_compile_options(-UNDEBUG)

add_compile_options(${ARTS_WERROR_IMPLICIT_SEQ_CST})

# The reference tree: the protocol cell of the build defaults, with payloads in
# rank memory.  A test whose outcome no validity, retention, read source or
# payload store can change is built and registered there only;
# every other tree runs only what its cell can change.  The cell alone decides
# it, so a sanitizer, injection or quarantine tree of this cell is a reference
# tree too.  CACHE INTERNAL, like the helpers' settings below: the examples
# register their smoke tests by the same rule from their own directory.
set(_reference_tree OFF)
if(ARTS_VALIDITY STREQUAL _ARTS_DEFAULT_VALIDITY AND
   ARTS_RETENTION STREQUAL _ARTS_DEFAULT_RETENTION AND
   ARTS_READ_SOURCE STREQUAL _ARTS_DEFAULT_READ_SOURCE AND
   NOT ARTS_USE_CXL)
    set(_reference_tree ON)
endif()
set(ARTS_TEST_REFERENCE_TREE ${_reference_tree}
    CACHE INTERNAL "whether this tree registers the tests no cell can change" FORCE)
unset(_reference_tree)

# Test programs whose outcome depends on the tree's protocol cell.
set(TEST_PROGRAMS
    # --- Coherence ---
    route_table_remote_guid
    grant_purge_no_acquire_creator
    grant_purge_churn
    grant_purge_handback_regrant
    coherence_rwro_phase
    coherence_stress_single_node
    coherence_payload_large
    coherence_satisfy_before_release
    coherence_multi_writer_multi_db
    coherence_multi_writer_dist
    coherence_ro_acquire_stress
    coherence_owner_ownership_reorder
    coherence_owner_confirm_gate
    coherence_writer_ro_overlap
    coherence_grant_chain_visibility
    event_channel_fifo
    # --- EDT and DB API ---
    edt_create_basic
    edt_create_depv
    slot_modes
    edt_dep_slot_handoff
    edt_fanout_share
    edt_named_worker
    worker_idle_cause
    db_null_control
    db_no_acquire_lazy
    db_no_acquire_remote_first_writer
    db_first_touch_matrix
    db_held_bytes
    db_first_users_at_once
    db_get_size
    db_get_size_moved
)

# Test programs registered in the reference tree only.
set(ARTS_REFERENCE_TREE_PROGRAMS
    stress_edt
    edt_spread_depth
    edt_rotation_one_rank
    rank_threads
    status_asks_workers
    edt_create_counters
    edt_create_depv_counters
    counter_open_timer
    counter_mark
    edt_phase_timers
    event_scalar_return
    event_payload_policy
    event_chain
    event_chain_long
    event_typed_dependence
    add_dependence_refused
    add_dependence_value_source
    null_guid_names_nothing
    edt_null_guid_db_mode
    event_channel_lifetime
    event_channel_try
    event_channel_lock
    event_channel_semaphore
    event_try_refused_at_home
    multinode_edt
    multinode_event_types
    launcher_children_inherit_stdout
    launcher_rank0_stdin
    shutdown_spin_peer_killed
    edt_create_oversize_guard
    group_stress
    term_shutdown
    term_abort
    edt_satisfy_out_of_range
    edt_satisfy_over_count
    term_sigfpe
    term_sigsegv
    config_ports_contract
    config_flux_setup
    port_block_relocation
    regpool_basic
    regpool_node_room
    regpool_fallback_order
    regpool_topology_order
    rdzv_payload_flood
    cut_record_units
    edt_queue_seq
    edt_queue_mt
    db_sync_marks
    gated_mpsc_mt
)

# Pins an assertion of the runtime (edt.c's remote group guard), which
# a Debug build checks and a Release build compiles out: built and registered
# only in a Debug tree.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND ARTS_REFERENCE_TREE_PROGRAMS
         edt_create_remote_group_rejected)
endif()

# Read the pool's shape from its report (arts_regpool_report), which only a
# Debug build's pool has.
set(ARTS_REGPOOL_REPORT_TESTS regpool_lazy_carve regpool_ladder
    regpool_package_order regpool_absent_nodes regpool_spill_cycle
    regpool_spill_target regpool_direct_oversize regpool_grow_helpers
    regpool_decline_record)
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND ARTS_REFERENCE_TREE_PROGRAMS ${ARTS_REGPOOL_REPORT_TESTS})
endif()

# Driven by the pool's injected exhaustion (ARTS_REGPOOL_FORCE_FULL_NODES and
# arts_regpool_set_forced_full), which only ARTS_DEBUG_INJECTION compiles.
# regpool_direct_oversize compiles its full-node legs only there and runs the
# rest in every Debug mimalloc reference tree.
set(ARTS_REGPOOL_INJECTION_TESTS regpool_evict_retired regpool_evict_wait
    regpool_lookup_vs_rewrite)
if(ARTS_DEBUG_INJECTION)
    list(APPEND ARTS_REFERENCE_TREE_PROGRAMS ${ARTS_REGPOOL_INJECTION_TESTS})
endif()

if(ARTS_TEST_REFERENCE_TREE)
    list(APPEND TEST_PROGRAMS ${ARTS_REFERENCE_TREE_PROGRAMS})
endif()

# The ranks the spawner's tests drive: the spawner itself is the same in every
# cell, but a CXL tree's spawner also owns the fake store's region.
if(ARTS_TEST_REFERENCE_TREE OR ARTS_CXL_TREE_RESIDENCY)
    list(APPEND TEST_PROGRAMS spawner_rank_probe)
endif()

# Judged by the teardown quiescence walk, which prints only where
# ARTS_LOG_LEVEL compiles DEBUG messages: built and registered only there.  A
# tree without the teardown runs it on the program's own checks.
if(ARTS_LOG_LEVEL GREATER_EQUAL 3)
    list(APPEND TEST_PROGRAMS quiescent_shutdown_no_residue)
endif()

# FLUSH is correct only for CDAG programs, so a program with a block whose
# write acquisitions no happens-before orders is neither built nor registered
# in the FLUSH tree: those of TEST_PROGRAMS by this list, the rest by the
# guard around their own add_arts_test.
set(ARTS_FLUSH_EXCLUDED
    coherence_stress_single_node
    coherence_satisfy_before_release
    coherence_multi_writer_multi_db
    coherence_multi_writer_dist
    coherence_owner_ownership_reorder
    coherence_writer_ro_overlap
    edt_create_basic
    event_channel_fifo
    grant_purge_churn
    grant_purge_handback_regrant
    quiescent_shutdown_no_residue)
if(ARTS_VALIDITY STREQUAL "FLUSH")
    list(REMOVE_ITEM TEST_PROGRAMS ${ARTS_FLUSH_EXCLUDED})
endif()

# A hand-off with no release or publication before it is undefined, and VAL
# and INV under the HOME read source serve a read at once from the home's
# copy, published or not, so a program that reads the released bytes through
# such a hand-off is neither built nor registered in those trees (its
# registration below states what the other cells give).
if((ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV")
   AND ARTS_READ_SOURCE STREQUAL "HOME")
    list(REMOVE_ITEM TEST_PROGRAMS coherence_satisfy_before_release)
endif()

# Whitebox tests of the INLINE payload layout.  Where a block's bytes live in
# the CXL store and an EDT works in its slot, a buffer descriptor refers to
# storage it does not own: the payload is not inline after the header, no
# payload is ever published into it, and one descriptor serves the block for
# its whole life.  These programs assert that representation itself, so in
# such a tree they describe something that is not built -- a structural
# exclusion, like an application that cannot run multinode, never a masked
# failure.  buffer_external_payload is the descriptor's own test there.
#
# The two CXL trees are one compile-time switch (ARTS_CXL_TREE_RESIDENCY)
# apart: the slot rule, the wire, the arbiter actions, the funnel positions,
# the zero-size exemption, the two edge flushes and the two tallies are
# identical on both; the only differences are residency itself -- the two
# body definitions and the buffer representation -- and the test surface that
# describes that representation:
#
#   Test                                 | STAGED tree | DIRECT tree              | Why
#   ------------------------------------ | ----------- | ------------------------ | ---
#   the names in ARTS_CXL_DIRECT_EXCLUDED | registered | excluded at registration | they assert the inline representation
#   buffer_external_payload              | no          | runs                     | the external descriptor's own contract
#   cxl_direct_payload_identity          | no          | 1n_20w/2n_9w_1p/4n_4w_1p | false by construction under STAGED
#   buffer_outlives_cache                | runs        | no                       | the late drop it asserts is a buffer's, and the slot is not one
#   buffer_made_once                     | runs        | no                       | the payload it counts the draws of is a buffer's
#   everything else                      | registered  | registered               | one behaviour, two representations
set(ARTS_TESTS_INLINE_PAYLOAD_WHITEBOX
    buffer_payload_roundtrip
    buffer_zero_size
    buffer_version_guard
    buffer_stub_db_size_learn
    buffer_destroy_vs_acquire)
set(ARTS_CXL_DIRECT_EXCLUDED "")
if(ARTS_CXL_TREE_RESIDENCY STREQUAL "DIRECT")
    set(ARTS_CXL_DIRECT_EXCLUDED ${ARTS_TESTS_INLINE_PAYLOAD_WHITEBOX})
    list(REMOVE_ITEM TEST_PROGRAMS ${ARTS_CXL_DIRECT_EXCLUDED})
    message(STATUS "ARTS: excluding ${ARTS_CXL_DIRECT_EXCLUDED} — whitebox tests of the inline payload layout")
    list(APPEND TEST_PROGRAMS cxl_direct_payload_identity)
endif()

# Portable OCR programs that assert coherence alone: arts.h and nothing else,
# so every arm builds and runs them and they are the same oracle everywhere.
list(APPEND TEST_PROGRAMS cxl_ro_cohort)
list(APPEND TEST_PROGRAMS cxl_ro_turn_overlap)

# The CXL store: registered only where this tree's own library keeps payloads
# in it, so an unguarded entry never has to compile against a tree with no
# store symbols at all.
if(ARTS_CXL_TREE_RESIDENCY)
    list(APPEND TEST_PROGRAMS cxl_store_alloc)
    list(APPEND TEST_PROGRAMS cxl_slot_rule)
    list(APPEND TEST_PROGRAMS cxl_creator_roster)
    if(ARTS_LOG_LEVEL GREATER_EQUAL 3)
        list(APPEND TEST_PROGRAMS cxl_quiescence_marker)
    endif()
    list(APPEND TEST_PROGRAMS cxl_no_acquire_first_use)
    list(APPEND TEST_PROGRAMS cxl_home_turn_costs)
endif()

# Function to create a test executable.  SOURCE names the source file's stem
# when it differs from the target's.  RUNTIME names the runtime library it
# links, arts_static unless a test needs a twin of it.
function(add_arts_test test_name)
    cmake_parse_arguments(ARG "" "RUNTIME;SOURCE" "" ${ARGN})
    if(NOT ARG_RUNTIME)
        set(ARG_RUNTIME arts_static)
    endif()
    if(NOT ARG_SOURCE)
        set(ARG_SOURCE ${test_name})
    endif()
    # Sources live under one of the ocr/ unit/ subdirectories.
    #   ocr/  — portable OCR programs (arts_rt main, no protocol #if; valid
    #           under any coherence protocol)
    #   unit/ — whitebox tests (internal headers, global state, or protocol-#if
    #           guards; exercise ARTS-internal mechanisms)
    set(_src "")
    foreach(_sub ocr unit)
        foreach(_ext c cpp)
            if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${_sub}/${ARG_SOURCE}.${_ext})
                set(_src ${_sub}/${ARG_SOURCE}.${_ext})
            endif()
        endforeach()
    endforeach()
    add_executable(${test_name} ${_src})

    # Set include directories
    target_include_directories(${test_name} PRIVATE ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR} ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})

    # Whitebox tests include protocol-sensitive internal headers (ooo.h,
    # coherence/types.h, protocol.h) that require exactly one compile-time
    # coherence-protocol selection.  The selection is applied per-target (not
    # globally) so it cannot collide with the per-variant benchmark libraries;
    # apply this build's option-selected protocol to the test the same way the
    # ARTS library targets receive it.
    # A benchmark variant's library has its own cell, which its programs take.
    set(_variant_cell "")
    if(ARG_RUNTIME MATCHES "^arts_static_(.+)$")
        get_property(_variant_cell GLOBAL PROPERTY
                     ARTS_VARIANT_CELL_${CMAKE_MATCH_1})
    endif()
    if(_variant_cell)
        arts_apply_protocol(${test_name} ${_variant_cell})
    else()
        arts_apply_protocol(${test_name} ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
    endif()

    # Non-PIE, like every program that runs on ARTS
    # (ARTS_NON_PIE_COMPILE_OPTIONS).
    set_property(TARGET ${test_name} PROPERTY POSITION_INDEPENDENT_CODE OFF)
    target_compile_options(${test_name} PRIVATE ${ARTS_NON_PIE_COMPILE_OPTIONS})
    target_link_options(${test_name} PRIVATE ${ARTS_NON_PIE_LINK_OPTIONS})

    # Link with runtime libraries
    target_link_libraries(${test_name} PRIVATE Threads::Threads ${RT_LIBRARY} ${M_LIBRARY})

    # Tests link the static archive, like the benchmarks: the runtime under
    # test is the build tree's by construction, with no dynamic resolution
    # point an environment (LD_LIBRARY_PATH) could redirect to another copy
    # at run time.
    target_link_libraries(${test_name} PRIVATE ${ARG_RUNTIME})
endfunction()

# Create test executables
foreach(test_program ${TEST_PROGRAMS})
    add_arts_test(${test_program})
endforeach()

# CUDA test programs (only built if CUDA is available)
if(BUILD_CUDA_LIBRARY)
    set(CUDA_TEST_PROGRAMS
        gpu_stream
        gpu_for_all
        lc_sync
        gpu_lc_red
        gpu_lib
        gpu_ring
        gpu_edt_basic
        gpu_edt_dep
        gpu_edt_with_guid
        gpu_edt_passthrough
        gpu_memory
        gpu_memset
        gpu_db
        gpu_lc_sync_basic
        gpu_multi_kernel
    )

    # Function to create a CUDA test executable
    function(add_cuda_test test_name)
        add_executable(${test_name} ${test_name}.cu)

        # Set include directories
        target_include_directories(${test_name} PRIVATE ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR} ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})

        # Protocol-sensitive internal headers need the compile-time coherence
        # selection applied per-target (see add_arts_test).
        arts_apply_protocol(${test_name} ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})

        set_property(TARGET ${test_name} PROPERTY POSITION_INDEPENDENT_CODE OFF)
        target_compile_options(${test_name} PRIVATE ${ARTS_NON_PIE_COMPILE_OPTIONS})
        target_link_options(${test_name} PRIVATE ${ARTS_NON_PIE_LINK_OPTIONS})

        # Link with CUDA libraries
        target_link_libraries(${test_name} PRIVATE
            Threads::Threads
            ${RT_LIBRARY}
            ${M_LIBRARY}
            CUDA::cudart
            CUDA::cuda_driver
            CUDA::cublas
        )

        # Same static-only rule as the C tests.
        if(TARGET arts_cuda_static)
            target_link_libraries(${test_name} PRIVATE arts_cuda_static)
        else()
            message(FATAL_ERROR "No CUDA ARTS library target found")
        endif()
    endfunction()

    # Create CUDA test executables
    foreach(cuda_test ${CUDA_TEST_PROGRAMS})
        add_cuda_test(${cuda_test})
    endforeach()

    message(STATUS "CUDA test programs will be built")
else()
    message(STATUS "CUDA test programs will not be built (CUDA not available)")
endif()

###############################################################################
# CTest registration
#
# ARTS runtime occupies the entire process (binds ports, spawns worker threads).
# RESOURCE_LOCK ensures only one test runs at a time, even with ctest -j.
###############################################################################

# --- Helper functions ---

# A local multinode run claims its own port block: before spawning the peers
# the runtime binds a pid-seeded block, moves past whatever holds a port of it,
# and hands each peer its bound socket.  The suites hand out no port base: a
# straggler, an orphan or an unrelated process holding a port is absorbed by
# the runtime's claim instead of failing the next test.  A fixed base here would be state
# shared between tests, so one test's leftovers would fail the next.

# Where a test's ARTS_CONFIG comes from.  ONE variable, used by every
# helper and by every hand-registered test -- a second spelling is how five
# tests end up on the wrong root.  CACHE INTERNAL, not a plain set(): the
# helpers below are called from outside this directory too (benchmarks/ocr_shim
# registers its tests through the same functions), and a plain directory-scoped
# variable is invisible there -- every call would silently resolve against an
# empty prefix instead of refusing to configure.
set(ARTS_TEST_CFG_DIR "${CMAKE_SOURCE_DIR}/configs/local/test"
    CACHE INTERNAL "cfg root every register_*_test call resolves ARTS_CONFIG against" FORCE)

# Resolves one variant name to the cfg a test should run.  Every site that
# names a cfg calls this; none spells a directory.
function(arts_test_cfg out variant)
    set(${out} "${ARTS_TEST_CFG_DIR}/${variant}.cfg" PARENT_SCOPE)
endfunction()

# Every program test runs under run_test.cmake, which judges it by how it
# ends: its exit status must be STATUS (0 unless given), and its output must
# match the pass regex the test sets, if any.  CTest itself ignores the exit
# status of a test it gives a pass regex, so arts_test_finalize hands that
# regex to the runner.  The helpers below register through this one;
# CACHE INTERNAL because they are called from other directories too.  A
# COMMAND element is one argument: a ';' inside one splits it in two.
set(ARTS_TEST_RUNNER "${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_test.cmake"
    CACHE INTERNAL "the script every program test runs under" FORCE)

# A test that signals a rank or the spawner, or times a rank's end, runs its
# program under spawner_driver.py, which streams the program's output to the
# runner and judges the spawner's status itself.  Without an interpreter at
# configure time it is named by PATH, so a host without one fails those tests
# instead of losing them.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    set(_python ${Python3_EXECUTABLE})
else()
    set(_python python3)
endif()
set(ARTS_SPAWNER_DRIVER ${_python} -I
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/spawner_driver.py"
    CACHE INTERNAL "the command a driven multi-rank test runs" FORCE)
unset(_python)

# A test registers only where it can pass by design: the registered pool backs
# every one-sided payload, so a tree on the system allocator is single-node
# and registers no multinode test.  CACHE INTERNAL because the example and
# shim directories read it too.
if(ARTS_MALLOC STREQUAL "mimalloc")
    set(ARTS_TEST_MULTINODE ON
        CACHE INTERNAL "whether this tree registers multinode tests" FORCE)
else()
    set(ARTS_TEST_MULTINODE OFF
        CACHE INTERNAL "whether this tree registers multinode tests" FORCE)
endif()

# The programs whose tests name edt_steal=0, whatever the run's environment
# holds: stealing, when on, gives a ready EDT that names no worker to another
# rank, which changes what each of these judges.  A test of a program that only
# needs some body to stay names a worker in that body's hint and is not here.
# A name is a test program's source under tests/, a shim program's with its
# ocr_shim_ prefix; each is matched whole, and covers every program built from
# that source.
function(arts_test_steal_off)
    foreach(_p IN LISTS ARGN)
        string(REGEX REPLACE "^ocr_shim_" "shim/" _source "${_p}")
        if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/unit/${_p}.c" AND
           NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ocr/${_p}.c" AND
           NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_source}.c")
            message(FATAL_ERROR "arts_test_steal_off: no test program ${_p}")
        endif()
        set_property(GLOBAL APPEND PROPERTY ARTS_TEST_STEAL_OFF ${_p})
    endforeach()
endfunction()

# A forced protocol scenario: the case holds, parks or delays a step at one
# rank and requires the others to meet it there.
arts_test_steal_off(
    create_credit_races create_waits_for_name db_destroy_ack_hold
    db_destroy_during_install db_downgrade_word db_early_message_parks
    db_message_after_round_parks db_name_class_exhausted
    db_read_covered_then_destroyed db_read_in_destroy_window
    db_read_while_write_waits db_rule_name_returned db_rule_name_second_life
    edt_create_depv_order edt_queue_entries_parked grant_closed_word
    grant_late_writer_forced grant_order_returns home_acquire_before_create
    home_destroy_before_create inv_owner_crossing_read
    shutdown_blocked_create_ends worker_idle_cause worker_idle_cause_install
    # The creator waits in its body for an EDT that sets its process's flag,
    # and no OCR hint can name a worker.
    ocr_shim_finish_release)
# An exact count, by rank, of messages, contacts, descriptors, names, bytes,
# EDTs or time: an ask and its answer are messages and a contact, and a given
# EDT is counted, holds and takes its time where it runs.
arts_test_steal_off(
    counter_exact counter_helper_thread db_first_touch_settles db_held_bytes
    db_copies_go db_name_reuse_ring edt_create_counters edt_create_depv_counters
    edt_phase_timers grant_one_request_per_grant rdzv_cut_teardown
    shutdown_first_contact)
# A first placement: the case judges the rank a creation names, or the runtime
# picks, for an EDT that names no worker.
arts_test_steal_off(
    edt_named_worker edt_named_worker_paths rank_threads
    route_fresh_path_taken ocr_shim_affinity_query)

# arts_add_test(<name> [STATUS <n>] [RECORDS <n>]
#               [RECORD_CHECK <script> [<arg>...]] COMMAND <program> [<arg>...])
# RECORDS <n> requires one counter file per rank, n0.json ... n<n-1>.json, all
# naming one run; RECORD_CHECK runs <script> (a path, or a name in
# tests/cmake) over the test's counter folder once the program has ended as
# required.  Both read the files a counter-enabled tree writes, so a test
# carries them only where its tree's counter config captures what it reads.
function(arts_add_test test_name)
    cmake_parse_arguments(ARG "" "STATUS;RECORDS" "COMMAND;RECORD_CHECK"
                          ${ARGN})
    if(NOT DEFINED ARG_STATUS)
        set(ARG_STATUS 0)
    endif()
    list(POP_FRONT ARG_COMMAND _program)
    set(_names "${_program}")
    if(TARGET ${_program})
        get_target_property(_sources ${_program} SOURCES)
        foreach(_s IN LISTS _sources)
            get_filename_component(_stem "${_s}" NAME_WE)
            list(APPEND _names "${_stem}")
        endforeach()
        set(_program $<TARGET_FILE:${_program}>)
    endif()
    set(_records "")
    if(DEFINED ARG_RECORDS)
        if(NOT ARG_RECORDS MATCHES "^[1-9][0-9]*$")
            message(FATAL_ERROR "${test_name}: RECORDS is a rank count, not "
                    "'${ARG_RECORDS}'")
        endif()
        list(APPEND _records -DRECORDS=${ARG_RECORDS})
    endif()
    if(DEFINED ARG_RECORD_CHECK)
        list(POP_FRONT ARG_RECORD_CHECK _script)
        if(NOT IS_ABSOLUTE "${_script}")
            get_filename_component(_dir "${ARTS_TEST_RUNNER}" DIRECTORY)
            set(_script "${_dir}/${_script}")
        endif()
        if(NOT EXISTS "${_script}")
            message(FATAL_ERROR "${test_name}: no record check ${_script}")
        endif()
        list(LENGTH ARG_RECORD_CHECK _argc)
        list(APPEND _records -DRECORD_CHECK=${_script} -DRECORD_ARGC=${_argc})
        set(_i 0)
        foreach(_a IN LISTS ARG_RECORD_CHECK)
            list(APPEND _records "-DRECORD_ARG${_i}=${_a}")
            math(EXPR _i "${_i} + 1")
        endforeach()
    endif()
    add_test(
        NAME ${test_name}
        COMMAND ${CMAKE_COMMAND} -DSTATUS=${ARG_STATUS} ${_records}
                -P ${ARTS_TEST_RUNNER} -- ${_program} ${ARG_COMMAND}
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    )
    set_tests_properties(${test_name} PROPERTIES ARTS_TEST_RUN TRUE
                         ARTS_TEST_STATUS ${ARG_STATUS})
    get_property(_steal_off GLOBAL PROPERTY ARTS_TEST_STEAL_OFF)
    foreach(_n IN LISTS _names)
        if(_n IN_LIST _steal_off)
            set_tests_properties(${test_name} PROPERTIES
                ARTS_TEST_STEAL_OFF TRUE)
        endif()
    endforeach()
    # The first registration in a directory schedules its finalize for the
    # directory's end, so every test it registers, by any route, is covered.
    get_property(_scheduled DIRECTORY PROPERTY ARTS_TEST_FINALIZE_SCHEDULED)
    if(NOT _scheduled)
        set_property(DIRECTORY PROPERTY ARTS_TEST_FINALIZE_SCHEDULED TRUE)
        cmake_language(DEFER CALL arts_test_finalize)
    endif()
endfunction()

# A multinode test is recorded in every tree and registered only where
# ARTS_TEST_MULTINODE is ON.
function(arts_add_multinode_test test_name)
    set_property(GLOBAL APPEND PROPERTY ARTS_MULTINODE_TEST_NAMES ${test_name})
    if(ARTS_TEST_MULTINODE)
        arts_add_test(${test_name} ${ARGN})
    endif()
endfunction()

# arts_test_properties(<test>... [APPEND] PROPERTIES <name> <value> ...) sets
# the properties of each named test.  A multinode test that this tree does not
# register is skipped; any other name without a test is an error.
function(arts_test_properties)
    get_property(_multinode GLOBAL PROPERTY ARTS_MULTINODE_TEST_NAMES)
    set(_kept "")
    set(_append FALSE)
    set(_i 0)
    while(_i LESS ARGC)
        set(_a "${ARGV${_i}}")
        if(_a STREQUAL "APPEND")
            set(_append TRUE)
        elseif(_a STREQUAL "PROPERTIES")
            break()
        elseif(TEST ${_a})
            list(APPEND _kept ${_a})
        elseif(NOT ARTS_TEST_MULTINODE AND _a IN_LIST _multinode)
        else()
            message(FATAL_ERROR "arts_test_properties: no test named '${_a}'")
        endif()
        math(EXPR _i "${_i} + 1")
    endwhile()
    if(_i EQUAL ARGC)
        message(FATAL_ERROR "arts_test_properties: PROPERTIES missing")
    endif()
    math(EXPR _i "${_i} + 1")
    while(_i LESS ARGC)
        math(EXPR _j "${_i} + 1")
        if(_j EQUAL ARGC)
            message(FATAL_ERROR
                    "arts_test_properties: '${ARGV${_i}}' has no value")
        endif()
        if(_kept)
            if(_append)
                set_property(TEST ${_kept} APPEND
                             PROPERTY "${ARGV${_i}}" "${ARGV${_j}}")
            else()
                set_property(TEST ${_kept}
                             PROPERTY "${ARGV${_i}}" "${ARGV${_j}}")
            endif()
        endif()
        math(EXPR _i "${_i} + 2")
    endwhile()
endfunction()

# The counter tests read their values back from the counter files, which carry
# a counter only where the tree's counter config captures it; everywhere else
# there is nothing for a program to read, so it is built (and kept compiling)
# but not registered.  These queries read the config with the parser the
# counter header is generated by.
#
# arts_counters_captured(out NAME...) is TRUE when the config captures every
# NAME.
function(arts_counters_captured out)
    arts_parse_counter_config("${COUNTER_CONFIG_FILE}")
    set(_all TRUE)
    foreach(_c IN LISTS ARGN)
        if(NOT ENABLE_${_c})
            set(_all FALSE)
        endif()
    endforeach()
    set(${out} ${_all} PARENT_SCOPE)
endfunction()

# arts_counter_periodic_node(out NAME) is TRUE when the config captures NAME
# PERIODIC at NODE level, so every rank's node file holds its history.
function(arts_counter_periodic_node out name)
    arts_parse_counter_config("${COUNTER_CONFIG_FILE}")
    if(COUNTER_MODE_${name} EQUAL 2 AND COUNTER_LEVEL_${name} EQUAL 1)
        set(${out} TRUE PARENT_SCOPE)
    else()
        set(${out} FALSE PARENT_SCOPE)
    endif()
endfunction()

# arts_counters_periodic(out) is TRUE when the config captures some counter
# PERIODIC, so every run starts the capture thread.
function(arts_counters_periodic out)
    arts_parse_counter_config("${COUNTER_CONFIG_FILE}")
    set(_any FALSE)
    foreach(_c IN LISTS COUNTER_CONFIG_NAMES)
        if(COUNTER_MODE_${_c} EQUAL 2)
            set(_any TRUE)
        endif()
    endforeach()
    set(${out} ${_any} PARENT_SCOPE)
endfunction()

# arts_counters_recorded(out) is TRUE when the config captures some counter,
# at either level, so every rank writes its n<rank>.json.
function(arts_counters_recorded out)
    arts_parse_counter_config("${COUNTER_CONFIG_FILE}")
    set(_any FALSE)
    foreach(_c IN LISTS COUNTER_CONFIG_NAMES)
        if(ENABLE_${_c})
            set(_any TRUE)
        endif()
    endforeach()
    set(${out} ${_any} PARENT_SCOPE)
endfunction()

# RECORDS and RECORD_CHECK are arts_add_test's, passed on as given.
macro(_arts_test_record_args out)
    set(${out} "")
    if(DEFINED ARG_RECORDS)
        list(APPEND ${out} RECORDS ${ARG_RECORDS})
    endif()
    if(DEFINED ARG_RECORD_CHECK)
        list(APPEND ${out} RECORD_CHECK ${ARG_RECORD_CHECK})
    endif()
endmacro()

function(register_single_node_test test_name)
    cmake_parse_arguments(ARG "" "TIMEOUT;STATUS;RECORDS" "ARGS;RECORD_CHECK"
                          ${ARGN})
    if(NOT ARG_TIMEOUT)
        set(ARG_TIMEOUT 10)
    endif()
    if(NOT DEFINED ARG_STATUS)
        set(ARG_STATUS 0)
    endif()
    _arts_test_record_args(_rec)
    arts_test_cfg(_cfg 1n_20w)
    arts_add_test(${test_name} STATUS ${ARG_STATUS} ${_rec}
                  COMMAND ${test_name} ${ARG_ARGS})
    set_tests_properties(${test_name} PROPERTIES
        LABELS "single_node"
        TIMEOUT ${ARG_TIMEOUT}
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg}"
    )
endfunction()

# The three local multinode flavours.  A variant name is the cfg's file name in
# configs/local/test/ (<nodes>n_<workers>w[_<progress>p]); each test's
# ARTS_CONFIG env points straight at the source cfg (no copy), so ctest runs
# standalone.
#   2n_9w_1p — 2 nodes, 9 workers + 1 progress thread per node
#   4n_4w_1p — 4 nodes, 4 workers + 1 progress thread per node
#   2n_8w_2p — 2 nodes, 8 workers + 2 progress threads per node
#              (multiple progress threads break per-peer message FIFO,
#              exercising concurrent cross-rank handler dispatch)
set(ARTS_TEST_MULTINODE_VARIANTS 2n_9w_1p 4n_4w_1p 2n_8w_2p
    CACHE INTERNAL "the multinode variants a test registers unless it names its own" FORCE)

function(register_multinode_test test_name)
    cmake_parse_arguments(ARG "" "TIMEOUT;STATUS;RECORDS"
                          "ARGS;VARIANTS;RECORD_CHECK" ${ARGN})
    if(NOT ARG_TIMEOUT)
        set(ARG_TIMEOUT 60)
    endif()
    if(NOT ARG_VARIANTS)
        set(ARG_VARIANTS ${ARTS_TEST_MULTINODE_VARIANTS})
    endif()
    if(NOT DEFINED ARG_STATUS)
        set(ARG_STATUS 0)
    endif()
    _arts_test_record_args(_rec)
    foreach(variant IN LISTS ARG_VARIANTS)
        arts_test_cfg(_cfg ${variant})
        arts_add_multinode_test(${test_name}_${variant} STATUS ${ARG_STATUS}
                                ${_rec} COMMAND ${test_name} ${ARG_ARGS})
        arts_test_properties(${test_name}_${variant} PROPERTIES
            LABELS "multinode"
            TIMEOUT ${ARG_TIMEOUT}
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
        )
    endforeach()
endfunction()

# Every test of a CXL tree links the library, and the library reads its
# environment when it loads, before the runtime parses a cfg:
#   - ARTS_FLUSH_LOG: the vendored fake library dumps a flush trace at exit into
#     the working directory unless this names another path, and a test's
#     working directory is the build tree, so the trace goes nowhere unless
#     the test names a path of its own.
#   - ARTS_FAKE_CXL_REGION_SIZE (fake library only): the size of the one region
#     it maps, which must hold the build-time arena plus the library's own
#     structures.  One value for the tree (ARTS_CXL_TEST_REGION_BYTES, derived
#     from ARTS_CXL_DB_ARENA_SIZE_BYTES below); the region is sparse, so a
#     test pays only for the pages it touches.
# The region has one name and one address per host, so two runs on one host
# must not overlap: RESOURCE_LOCK serializes one ctest's tests, and the
# one-runner rule covers everything else.  A test's properties can be set
# only from the directory that added it, so arts_test_finalize applies this
# at the end of each directory that registers tests.
# One data-block arena (the fake library reports one device), and headroom for
# the arena table, its lock and the library's own structures.
math(EXPR ARTS_CXL_TEST_REGION_BYTES "${ARTS_CXL_DB_ARENA_SIZE_BYTES} + 134217728")
set(ARTS_CXL_TEST_REGION_BYTES "${ARTS_CXL_TEST_REGION_BYTES}" CACHE INTERNAL
    "ARTS_FAKE_CXL_REGION_SIZE every test of a fake-library CXL tree runs under" FORCE)
function(arts_cxl_test_env)
    if(NOT ARTS_CXL_TREE_RESIDENCY)
        return()
    endif()
    get_property(_tests DIRECTORY PROPERTY TESTS)
    if(NOT _tests)
        return()
    endif()
    foreach(_t IN LISTS _tests)
        get_test_property(${_t} ENVIRONMENT _env)
        if(NOT _env MATCHES "(^|;)ARTS_FLUSH_LOG=")
            set_property(TEST ${_t} APPEND PROPERTY ENVIRONMENT
                         "ARTS_FLUSH_LOG=/dev/null")
        endif()
    endforeach()
    if(NOT ARTS_CXL_REAL)
        set_property(TEST ${_tests} APPEND PROPERTY ENVIRONMENT
                     "ARTS_FAKE_CXL_REGION_SIZE=${ARTS_CXL_TEST_REGION_BYTES}")
    endif()
    # Every test of a CXL tree loads the fake library, whose constructor maps
    # and may own the host's one shm region: no two may run at once, pure-unit
    # ones included.
    set_property(TEST ${_tests} APPEND PROPERTY RESOURCE_LOCK "arts_runtime")
endfunction()

# An ADDRESS sanitizer tree runs every test, and every rank a test spawns,
# under the one leak suppression of lsan_suppressions.txt: memory a vendored
# library leaks in a frame of its own that nothing outside it can reach.
function(arts_lsan_test_env)
    if(NOT ARTS_DEBUG_SANITIZER STREQUAL "ADDRESS")
        return()
    endif()
    get_property(_tests DIRECTORY PROPERTY TESTS)
    if(NOT _tests)
        return()
    endif()
    set_property(TEST ${_tests} APPEND PROPERTY ENVIRONMENT
                 "LSAN_OPTIONS=suppressions=${CMAKE_SOURCE_DIR}/tests/lsan_suppressions.txt")
endfunction()

# A ThreadSanitizer tree runs the multinode variants of each audited test of
# tests/tsan/residue_tests.cmake, in the cells whose residue kind reaches that
# test's residue shapes, with the suppressions of those shapes:
# residue_send.supp when every shape is a send-side copy of the provider (R1,
# R2, R4, R6), and residue_send_land.supp, which adds its receive-side copies,
# when a shape is a landing (R3, R5).  An exclusion arm has no residue.  Every
# other test keeps the provider's frames visible.  The suppressions are
# appended to the caller's TSAN_OPTIONS, and the launcher's ranks inherit the
# test's environment.
#
# The residue kind of a cell, and the shapes it can reach: the OWNER read
# source serves a read from the owner (R1); the HOME read source also
# publishes from a writer's rank (R2) and lands in the home's buffer (R3);
# FLUSH fetches the home's line (R4) and writes it back in place (R5).  Where
# a publish returns before its payload has been sent, the publishing EDT's
# later writes can overlap that send (R6): FLUSH's write-back, and the
# write-through publish of every cell of the HOME read source, which does not
# wait for its acknowledgement.
function(arts_tsan_residue_kind out_kind out_shapes cell)
    if(cell MATCHES "^(VAL|INV)/RETAIN/OWNER$")
        set(${out_kind} OWNER PARENT_SCOPE)
        set(${out_shapes} R1 PARENT_SCOPE)
    elseif(cell MATCHES "^(VAL|INV)/(RETAIN|PURGE)/HOME$")
        set(${out_kind} HOME PARENT_SCOPE)
        set(${out_shapes} R1 R2 R3 R6 PARENT_SCOPE)
    elseif(cell STREQUAL "FLUSH")
        set(${out_kind} FLUSH PARENT_SCOPE)
        set(${out_shapes} R4 R5 R6 PARENT_SCOPE)
    else()
        set(${out_kind} "" PARENT_SCOPE)
        set(${out_shapes} "" PARENT_SCOPE)
    endif()
endfunction()

function(arts_tsan_residue test_name)
    cmake_parse_arguments(ARG "" "" "CELLS;SHAPES;VARIANTS" ${ARGN})
    if(ARG_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "arts_tsan_residue(${test_name}): unexpected arguments "
                "'${ARG_UNPARSED_ARGUMENTS}'")
    endif()
    if(NOT ARG_CELLS OR NOT ARG_SHAPES)
        message(FATAL_ERROR "arts_tsan_residue(${test_name}): give its CELLS and SHAPES")
    endif()
    foreach(_c IN LISTS ARG_CELLS)
        arts_tsan_residue_kind(_kind _reachable "${_c}")
        if(NOT _kind)
            message(FATAL_ERROR "arts_tsan_residue(${test_name}): '${_c}' is not a cell "
                    "that has a residue kind")
        endif()
        foreach(_s IN LISTS ARG_SHAPES)
            if(NOT _s IN_LIST _reachable)
                message(FATAL_ERROR "arts_tsan_residue(${test_name}): shape '${_s}' cannot "
                        "occur in ${_c} (its residue kind reaches ${_reachable})")
            endif()
        endforeach()
    endforeach()
    if(NOT ARG_VARIANTS)
        set(ARG_VARIANTS ${ARTS_TEST_MULTINODE_VARIANTS})
    endif()
    foreach(_v IN LISTS ARG_VARIANTS)
        if(NOT _v IN_LIST ARTS_TEST_MULTINODE_VARIANTS)
            message(FATAL_ERROR "arts_tsan_residue(${test_name}): '${_v}' is not a multinode "
                    "variant (${ARTS_TEST_MULTINODE_VARIANTS})")
        endif()
    endforeach()
    list(JOIN ARG_CELLS "," _cells)
    list(JOIN ARG_SHAPES "," _shapes)
    list(JOIN ARG_VARIANTS "|" _variants)
    set_property(GLOBAL APPEND PROPERTY ARTS_TSAN_RESIDUE_ENTRIES
                 "${test_name}:${_cells}:${_shapes}:${_variants}")
endfunction()
include(${CMAKE_CURRENT_SOURCE_DIR}/tsan/residue_tests.cmake)

function(arts_tsan_residue_test_env)
    if(NOT ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        return()
    endif()
    if(ARTS_VALIDITY STREQUAL "FLUSH")
        set(_cell FLUSH)
    else()
        set(_cell "${ARTS_VALIDITY}/${ARTS_RETENTION}/${ARTS_READ_SOURCE}")
    endif()
    get_property(_tests DIRECTORY PROPERTY TESTS)
    get_property(_entries GLOBAL PROPERTY ARTS_TSAN_RESIDUE_ENTRIES)
    foreach(_e IN LISTS _entries)
        string(REPLACE ":" ";" _f "${_e}")
        list(GET _f 0 _name)
        list(GET _f 1 _cells)
        list(GET _f 2 _shapes)
        list(GET _f 3 _variants)
        string(REPLACE "," ";" _cells "${_cells}")
        string(REPLACE "," ";" _shapes "${_shapes}")
        if(NOT _cell IN_LIST _cells)
            continue()
        endif()
        if("R3" IN_LIST _shapes OR "R5" IN_LIST _shapes)
            set(_supp "${CMAKE_SOURCE_DIR}/tests/tsan/residue_send_land.supp")
        else()
            set(_supp "${CMAKE_SOURCE_DIR}/tests/tsan/residue_send.supp")
        endif()
        foreach(_t IN LISTS _tests)
            if(_t MATCHES "^${_name}_(${_variants})(_fuzz)?$")
                set_property(TEST ${_t} APPEND PROPERTY ENVIRONMENT_MODIFICATION
                             "TSAN_OPTIONS=string_append::suppressions=${_supp}")
            endif()
        endforeach()
    endforeach()
endfunction()

# Run at the end of each directory that registers tests (arts_add_test
# schedules it).  A test the runner judges has its pass regex moved into the
# runner, since CTest would otherwise ignore its exit status; one without a
# regex is given an empty one, so a value in the caller's environment never
# applies.  Every test then has three kinds of output matched as well, being
# failures its own exit status may not carry: a sanitizer's report (UBSan's
# leaves the status unchanged, and a forked child's reaches only its parent);
# the allocator error report, which a forked child or a rank whose status is
# not the run's can print; and the spawner's lines for a rank that ended with
# a status the test does not allow and for a rank its end grace killed.
# WILL_FAIL is refused: CTest would invert the verdict, a late failure's
# included; an expected exit status is the test's STATUS.  A CXL tree's tests
# get the store's environment too, an ADDRESS sanitizer tree's the leak
# suppression, and a THREAD tree's audited tests their residue kind's
# suppressions.
function(arts_test_finalize)
    arts_cxl_test_env()
    arts_lsan_test_env()
    arts_tsan_residue_test_env()
    get_property(_tests DIRECTORY PROPERTY TESTS)
    foreach(_t IN LISTS _tests)
        # Each test writes its counter files into a folder of its own, which
        # its runner makes and clears of the rank files an earlier run left; a
        # test that names its own folder keeps it.  Appended here because the
        # register_* helpers set ENVIRONMENT after arts_add_test, which would
        # replace a value set there.
        get_test_property(${_t} ENVIRONMENT _env)
        if(NOT _env MATCHES "(^|;)counter_folder=")
            set_property(TEST ${_t} APPEND PROPERTY ENVIRONMENT
                "counter_folder=${CMAKE_CURRENT_BINARY_DIR}/counters/${_t}")
        endif()
        # After the test's own entries, so that it stands over them; a test
        # that already removes the key from its environment has stated it.
        get_test_property(${_t} ARTS_TEST_STEAL_OFF _steal_off)
        get_test_property(${_t} ENVIRONMENT_MODIFICATION _modification)
        if(_steal_off STREQUAL "TRUE" AND
           NOT _modification MATCHES "(^|;)edt_steal=unset:")
            set_property(TEST ${_t} APPEND PROPERTY ENVIRONMENT "edt_steal=0")
        endif()
        get_test_property(${_t} WILL_FAIL _will_fail)
        if(_will_fail)
            message(FATAL_ERROR "${_t}: WILL_FAIL inverts every verdict, a "
                    "late failure's included; give the expected exit status "
                    "as the test's STATUS instead")
        endif()
        get_test_property(${_t} ARTS_TEST_RUN _run)
        get_test_property(${_t} PASS_REGULAR_EXPRESSION _pass)
        if(_run)
            if(_pass STREQUAL "NOTFOUND")
                set(_pass "")
            endif()
            list(REMOVE_ITEM _pass "")
            if(_pass)
                list(JOIN _pass "|" _pass)
            endif()
            set_property(TEST ${_t} APPEND PROPERTY ENVIRONMENT
                         "ARTS_TEST_PASS_REGEX=${_pass}")
            set_property(TEST ${_t} PROPERTY PASS_REGULAR_EXPRESSION)
        endif()
        get_test_property(${_t} FAIL_REGULAR_EXPRESSION _fail)
        if(_fail STREQUAL "NOTFOUND")
            set(_fail "")
        endif()
        # A test whose shutdown is quiescent fails on any marker of the
        # teardown's walk, so a teardown that skipped the walk fails it too.
        if("QUIESCENCE-DEBUG:" IN_LIST _fail AND
           NOT "teardown skipped:" IN_LIST _fail)
            list(APPEND _fail "teardown skipped:")
        endif()
        list(APPEND _fail "ERROR: (Address|Leak)Sanitizer"
             "WARNING: ThreadSanitizer" ": runtime error: "
             "\\[ARTS\\] allocator error:")
        # The spawner of a multi-rank run prints one line per rank that ended
        # with a non-zero status, and its own status is only their maximum,
        # so a lower failure on another rank shows only there.  A rank may
        # end with the test's STATUS or a status ARTS_RANK_STATUSES names
        # (1-255); a line naming any other fails the test.  So does the line
        # for a rank the end grace killed, whose 137 a test may allow for a
        # kill of its own, unless ARTS_END_GRACE_EXPIRES says the grace's
        # expiry is the test's subject.
        get_test_property(${_t} ARTS_TEST_STATUS _allowed)
        if(_allowed STREQUAL "NOTFOUND")
            set(_allowed 0)
        endif()
        get_test_property(${_t} ARTS_RANK_STATUSES _rank_statuses)
        if(NOT _rank_statuses STREQUAL "NOTFOUND")
            foreach(_s IN LISTS _rank_statuses)
                if(NOT _s MATCHES "^([1-9]|[1-9][0-9]|1[0-9][0-9]|2[0-4][0-9]|25[0-5])$")
                    message(FATAL_ERROR "${_t}: ARTS_RANK_STATUSES names the "
                            "statuses a rank may end with (1-255), not '${_s}'")
                endif()
                list(APPEND _allowed ${_s})
            endforeach()
        endif()
        list(REMOVE_DUPLICATES _allowed)
        list(SORT _allowed COMPARE NATURAL)
        list(JOIN _allowed "_" _key)
        get_property(_refused DIRECTORY PROPERTY ARTS_REFUSED_STATUSES_${_key})
        if(NOT _refused)
            foreach(_s RANGE 1 255)
                if(NOT _s IN_LIST _allowed)
                    list(APPEND _refused ${_s})
                endif()
            endforeach()
            list(JOIN _refused "|" _refused)
            set_property(DIRECTORY PROPERTY ARTS_REFUSED_STATUSES_${_key}
                         "${_refused}")
        endif()
        list(APPEND _fail
             "\\[ARTS\\] spawner: rank [0-9]+ \\(pid [0-9]+\\) ended with status (${_refused})([^0-9]|$)")
        get_test_property(${_t} ARTS_END_GRACE_EXPIRES _grace_expires)
        if(NOT _grace_expires)
            list(APPEND _fail "end-of-step grace of [0-9]+ s expired")
        endif()
        set_tests_properties(${_t} PROPERTIES FAIL_REGULAR_EXPRESSION "${_fail}")
    endforeach()
endfunction()

# The store-backed arm's own entries.  They DELEGATE to
# register_single_node_test / register_multinode_test rather than resolving a
# cfg of their own: ARTS_TEST_CFG_DIR is the one root and arts_test_cfg is the
# one resolver, so these tests run in the mode the rest of the suite runs in
# instead of being the set a second spelling leaves behind.  What they add is
# a second verdict channel -- the FAIL token their failure branches print,
# which fails the run even where a rank's status is not the run's --
# and a longer default timeout for one-rank runs.
function(register_cxl_single_node_test test_name)
    cmake_parse_arguments(ARG "" "TIMEOUT;FAIL_REGEX" "" ${ARGN})
    if(NOT ARG_TIMEOUT)
        set(ARG_TIMEOUT 30)
    endif()
    if(NOT ARG_FAIL_REGEX)
        set(ARG_FAIL_REGEX "FAIL")
    endif()
    register_single_node_test(${test_name} TIMEOUT ${ARG_TIMEOUT})
    set_tests_properties(${test_name} PROPERTIES
        FAIL_REGULAR_EXPRESSION "${ARG_FAIL_REGEX}")
endfunction()

function(register_cxl_multinode_test test_name)
    cmake_parse_arguments(ARG "" "TIMEOUT;FAIL_REGEX" "VARIANTS" ${ARGN})
    if(NOT ARG_TIMEOUT)
        set(ARG_TIMEOUT 60)
    endif()
    if(NOT ARG_FAIL_REGEX)
        set(ARG_FAIL_REGEX "FAIL")
    endif()
    if(NOT ARG_VARIANTS)
        set(ARG_VARIANTS 2n_9w_1p 4n_4w_1p 2n_8w_2p)
    endif()
    register_multinode_test(${test_name} TIMEOUT ${ARG_TIMEOUT}
                            VARIANTS ${ARG_VARIANTS})
    foreach(variant IN LISTS ARG_VARIANTS)
        arts_test_properties(${test_name}_${variant} PROPERTIES
            FAIL_REGULAR_EXPRESSION "${ARG_FAIL_REGEX}")
    endforeach()
endfunction()

function(register_gpu_test test_name)
    if(ARTS_CXL_TREE_RESIDENCY)
        # A GPU CXL tree is not a configuration this suite validates.
        # Excluded at registration, not skipped at run time.
        message(STATUS "Skipping GPU test ${test_name}: a CXL tree has no GPU cfg")
        return()
    endif()
    cmake_parse_arguments(ARG "" "TIMEOUT" "ARGS" ${ARGN})
    if(NOT ARG_TIMEOUT)
        set(ARG_TIMEOUT 10)
    endif()
    arts_test_cfg(_cfg 1n_20w)
    arts_add_test(${test_name} COMMAND ${test_name} ${ARG_ARGS})
    set_tests_properties(${test_name} PROPERTIES
        LABELS "gpu"
        TIMEOUT ${ARG_TIMEOUT}
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};gpu=1;ASAN_OPTIONS=protect_shadow_gap=0:detect_leaks=0:alloc_dealloc_mismatch=0"
    )
endfunction()

# Pure unit tests: no ARTS runtime started, use separate resource lock.
function(register_pure_unit_test test_name)
    cmake_parse_arguments(ARG "" "TIMEOUT" "" ${ARGN})
    if(NOT ARG_TIMEOUT)
        set(ARG_TIMEOUT 30)
    endif()
    arts_add_test(${test_name} COMMAND ${test_name})
    set_tests_properties(${test_name} PROPERTIES
        LABELS "single_node"
        TIMEOUT ${ARG_TIMEOUT}
        RESOURCE_LOCK "pure_unit_test"
    )
endfunction()

# Raise or lower one target's log level off the build-wide default; the
# top-level ARTS_LOG_LEVEL definition reads this property back per target.
function(set_test_log_level test_name level)
    set_target_properties(${test_name} PROPERTIES ARTS_LOG_LEVEL ${level})
endfunction()

# --- Single-node tests ---

# Its subtests record into one block with no order among them, which CDAG
# does not admit.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
register_single_node_test(edt_create_basic)
endif()

register_single_node_test(db_no_acquire_lazy TIMEOUT 30)
register_single_node_test(db_no_acquire_remote_first_writer TIMEOUT 30)
set_tests_properties(db_no_acquire_remote_first_writer PROPERTIES
    FAIL_REGULAR_EXPRESSION "FAIL")
register_single_node_test(db_null_control TIMEOUT 15)

# Its consumers record into one block with no order among them, which CDAG
# does not admit.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
register_single_node_test(event_channel_fifo TIMEOUT 60)
endif()

register_single_node_test(coherence_rwro_phase)
# edt_dep_slot_handoff: the slots an EDT's acquire phase resolves reach its
# body with their payload, and a slot it does not acquire keeps its satisfy's
# value; on two ranks the read resolves on a wake, and two progress threads
# let that wake run beside the walk.
register_single_node_test(edt_dep_slot_handoff TIMEOUT 30)
register_multinode_test(edt_dep_slot_handoff TIMEOUT 60
                        VARIANTS 2n_9w_1p 2n_8w_2p)
foreach(_t edt_dep_slot_handoff edt_dep_slot_handoff_2n_9w_1p
        edt_dep_slot_handoff_2n_8w_2p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: edt_dep_slot_handoff"
        FAIL_REGULAR_EXPRESSION "FAIL:")
endforeach()

# edt_create_depv: the slots given to an EDT's creation reach its body as the
# same ones satisfied after it do, a block's word at any offset and a value of
# any bits included.  An EDT given every slot acquires its blocks on the thread
# that installs it, a message's handler included, and every cell acquires them
# its own way.  `twice` ends on the EDT's rank, `mode` on the creating one;
# `again` satisfies a given slot once more and runs with what it then holds.
register_single_node_test(edt_create_depv TIMEOUT 60)
register_multinode_test(edt_create_depv TIMEOUT 90)
foreach(_t edt_create_depv edt_create_depv_2n_9w_1p edt_create_depv_4n_4w_1p
        edt_create_depv_2n_8w_2p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: edt_create_depv"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()
if(ARTS_TEST_REFERENCE_TREE)
    set(_twice "slot [01] exceeds its 2 dependence")
    set(_again "PASS: edt_create_depv again")
    foreach(_n 4 64)
        set(_mode_${_n} "\\[0:[0-9]+\\] \\[ERROR\\] arts_edt_create: EDT\\[Guid:[0-9]+\\] slot 1, word 42: ${_n} is no mode of the interface")
    endforeach()
    foreach(_m twice again mode_4 mode_64)
        string(REPLACE "_" ";" _args "${_m}")
        set(_status 1)
        if(_m STREQUAL "again")
            set(_status 0)
        endif()
        arts_test_cfg(_cfg 1n_20w)
        arts_add_test(edt_create_depv_${_m} STATUS ${_status}
                      COMMAND edt_create_depv ${_args})
        arts_test_cfg(_cfg2 2n_9w_1p)
        arts_add_multinode_test(edt_create_depv_${_m}_2n_9w_1p
                                STATUS ${_status}
                                COMMAND edt_create_depv ${_args})
        arts_test_properties(edt_create_depv_${_m} PROPERTIES
            LABELS "single_node" ENVIRONMENT "ARTS_CONFIG=${_cfg}")
        arts_test_properties(edt_create_depv_${_m}_2n_9w_1p PROPERTIES
            LABELS "multinode" ENVIRONMENT "ARTS_CONFIG=${_cfg2}")
        foreach(_t edt_create_depv_${_m} edt_create_depv_${_m}_2n_9w_1p)
            arts_test_properties(${_t} PROPERTIES
                TIMEOUT 30
                RESOURCE_LOCK "arts_runtime"
                PASS_REGULAR_EXPRESSION "${_${_m}}"
                FAIL_REGULAR_EXPRESSION "FAIL:")
        endforeach()
        unset(_${_m})
    endforeach()
    unset(_status)
endif()

# slot_modes: what a body reads in its slots (tests/ocr/slot_modes.c): a value
# and a notification are DB_MODE_SCALAR, an event delivers in the mode of the
# registration, and a release, a downgrade and a publish leave the modes the
# header states.  Every cell releases its own way.  DB_MODE_NULL (0), a number
# past the modes (4) and the runtime's own range (64) are no mode of a
# satisfaction: each of the four entries that end in an EDT's slot ends the run
# with an error of the CALLING rank (rank 0's prefix), wherever the EDT is.
register_single_node_test(slot_modes TIMEOUT 30)
register_multinode_test(slot_modes TIMEOUT 60)
foreach(_t slot_modes slot_modes_2n_9w_1p slot_modes_4n_4w_1p
        slot_modes_2n_8w_2p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: slot_modes"
        FAIL_REGULAR_EXPRESSION "FAIL:")
endforeach()
if(ARTS_TEST_REFERENCE_TREE)
    set(_null "DB_MODE_NULL \\(0\\) is no mode of a satisfaction")
    set(_number "is no mode of the interface")
    set(_word "a value or a notification is DB_MODE_SCALAR \\(3\\)")
    set(_words "a satisfaction is in DB_MODE_RO \\(1\\), DB_MODE_RW \\(2\\) or DB_MODE_SCALAR \\(3\\)")
    set(_event "the mode is the one the event's data is delivered in, DB_MODE_RO \\(1\\) or DB_MODE_RW \\(2\\) for a data block, DB_MODE_SCALAR \\(3\\) for a value or a notification")
    set(_edt "EDT\\[Guid:[0-9]+\\] slot 1")
    set(_from "Event\\[Guid:[0-9]+\\] to ${_edt}")
    set(_refused
        "satisfy|arts_edt_satisfy_slot: ${_edt}, word 42|word"
        "add_value|arts_add_dependence: ${_edt}, word 42|word"
        "add_event|arts_add_dependence: ${_from}|event"
        "register|arts_event_add_dependence_to_edt: ${_from}|event"
        "try|arts_event_try_dependence_to_edt: ${_from}|event")
    foreach(_row IN LISTS _refused)
        string(REPLACE "|" ";" _parts "${_row}")
        list(GET _parts 0 _case)
        list(GET _parts 1 _what)
        list(GET _parts 2 _source)
        foreach(_mode 0 4 64)
            # One regex character for the text's semicolon, a list separator.
            if(_mode EQUAL 0)
                set(_text "${_null}. ")
            else()
                set(_text "${_mode} ${_number}. ")
            endif()
            if(_source STREQUAL "event")
                string(APPEND _text "${_event}")
            elseif(_mode EQUAL 0)
                string(APPEND _text "${_word}")
            else()
                string(APPEND _text "${_words}")
            endif()
            foreach(_v 1n_20w 2n_9w_1p)
                set(_t slot_modes_refused_${_case}_${_mode}_${_v})
                arts_test_cfg(_cfg ${_v})
                if(_v STREQUAL "1n_20w")
                    arts_add_test(${_t} STATUS 1
                                  COMMAND slot_modes ${_case} ${_mode})
                    set(_label single_node)
                else()
                    arts_add_multinode_test(${_t} STATUS 1
                                            COMMAND slot_modes ${_case} ${_mode})
                    set(_label multinode)
                endif()
                arts_test_properties(${_t} PROPERTIES
                    LABELS "${_label}"
                    TIMEOUT 30
                    RESOURCE_LOCK "arts_runtime"
                    ENVIRONMENT "ARTS_CONFIG=${_cfg}"
                    PASS_REGULAR_EXPRESSION
                    "\\[0:[0-9]+\\] \\[ERROR\\] ${_what}: ${_text}"
                    FAIL_REGULAR_EXPRESSION "FAIL:;\\[1:[0-9]+\\] \\[ERROR\\]")
            endforeach()
        endforeach()
    endforeach()
    foreach(_u _null _number _word _words _event _edt _from _refused _text)
        unset(${_u})
    endforeach()
endif()

# db_get_size: arts_db_get_size says the length a block was created with to an
# EDT that holds it (tests/ocr/db_get_size.c): the creator, RO and RW holders on
# up to three ranks, and the first holder of a block created with no acquire;
# every arm brings a rank the size its own way.  A call for a block the caller
# does not hold ends the run on the calling rank, and in a Debug build so does a
# word past the block's length; both checks are the same in every cell.
register_single_node_test(db_get_size TIMEOUT 60)
register_multinode_test(db_get_size TIMEOUT 90)
foreach(_t db_get_size db_get_size_2n_9w_1p db_get_size_4n_4w_1p
        db_get_size_2n_8w_2p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: db_get_size"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()
if(ARTS_TEST_REFERENCE_TREE)
    set(_text "\\[ERROR\\] arts_db_get_size: the calling EDT holds no data block named by [0-9]+")
    foreach(_case no_edt null event not_held other other_slot released
            destroyed slot_released scalar)
        set(_t db_get_size_refused_${_case})
        arts_test_cfg(_cfg 1n_20w)
        arts_add_test(${_t} STATUS 1 COMMAND db_get_size ${_case})
        set_tests_properties(${_t} PROPERTIES
            LABELS "single_node"
            TIMEOUT 30
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION "\\[0:[0-9]+\\] ${_text}"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(_word "\\[ERROR\\] data block [0-9]+: word [0-9]+ names byte [0-9]+, past the block's [0-9]+ bytes \\(arts_db_get_size\\)")
        foreach(_case past_end beyond zero_past)
            set(_t db_get_size_refused_${_case})
            arts_test_cfg(_cfg 1n_20w)
            arts_add_test(${_t} STATUS 1 COMMAND db_get_size ${_case})
            set_tests_properties(${_t} PROPERTIES
                LABELS "single_node"
                TIMEOUT 30
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "ARTS_CONFIG=${_cfg}"
                PASS_REGULAR_EXPRESSION "\\[0:[0-9]+\\] ${_word}"
                FAIL_REGULAR_EXPRESSION "FAIL:")
        endforeach()
        unset(_word)
    endif()
    arts_test_cfg(_cfg 2n_9w_1p)
    arts_add_multinode_test(db_get_size_refused_remote_2n_9w_1p STATUS 1
                            COMMAND db_get_size remote)
    arts_test_properties(db_get_size_refused_remote_2n_9w_1p PROPERTIES
        LABELS "multinode"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg}"
        PASS_REGULAR_EXPRESSION "\\[1:[0-9]+\\] ${_text}"
        FAIL_REGULAR_EXPRESSION "FAIL:")
    unset(_text)
endif()

# db_get_size_moved: the same for an EDT that was given to another rank with
# what it holds (tests/ocr/db_get_size_moved.c).  Each cell carries a block over
# its own way; under EXCL an EDT that holds one stays.  Rank 0 has one worker,
# which a body holds while the EDTs wait.  A Debug build refuses a word past a
# block's length on the rank that the EDT was given to.
if(NOT ARTS_VALIDITY STREQUAL "EXCL")
    set(_cases sizes)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        list(APPEND _cases read write zero release)
        set(_past_read "1000, past the block's 1000 bytes \\(arts_db_get_size")
        set(_past_write "3001, past the block's 3001 bytes \\(arts_db_get_size")
        set(_past_zero "1, past the block's 0 bytes \\(arts_db_get_size")
        set(_past_release "1000, past the block's 1000 bytes \\(arts_db_release")
    endif()
    foreach(_v 2n_9w_1p 2n_8w_2p)
        arts_test_cfg(_cfg ${_v})
        foreach(_case IN LISTS _cases)
            set(_t db_get_size_moved_${_case}_${_v})
            set(_status 0)
            set(_pass "PASS: db_get_size_moved")
            set(_fail "FAIL:;QUIESCENCE-DEBUG:")
            if(NOT _case STREQUAL "sizes")
                set(_status 1)
                set(_fail "FAIL:")
                set(_pass "\\[1:[0-9]+\\] \\[ERROR\\] data block [0-9]+: word [0-9]+ names byte ${_past_${_case}}\\)")
            endif()
            arts_add_multinode_test(${_t} STATUS ${_status}
                                    COMMAND db_get_size_moved ${_case})
            arts_test_properties(${_t} PROPERTIES
                LABELS "multinode"
                TIMEOUT 60
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "ARTS_CONFIG=${_cfg};edt_steal=1;edt_steal_wait_factor=1;edt_steal_patience=0;worker_threads=1"
                PASS_REGULAR_EXPRESSION "${_pass}"
                FAIL_REGULAR_EXPRESSION "${_fail}")
        endforeach()
    endforeach()
    unset(_cases)
endif()

# edt_fanout_share: one fire readies 64 EDTs that hold blocks, through three
# linked latches, fired by a worker and, on several ranks, by the thread that
# handles the satisfy's message; every EDT runs once with its blocks.  Every
# cell acquires the blocks its own way from the threads that deliver.  Where
# the tree captures the count, each rank's idle workers must have made some of
# the deliveries of the fires of that rank, and no more than those fires
# offered (64 a round, 20 rounds dealt round-robin over the ranks).
arts_counters_captured(_c NUM_EDT_FANOUT_HELPED)
set(_helped_1 "")
set(_helped_2 "")
set(_helped_4 "")
if(_c)
    set(_helped_1 RECORDS 1 RECORD_CHECK record_values.cmake
        0:NUM_EDT_FANOUT_HELPED=1..1280)
    set(_helped_2 RECORDS 2 RECORD_CHECK record_values.cmake
        0:NUM_EDT_FANOUT_HELPED=1..640 1:NUM_EDT_FANOUT_HELPED=1..640)
    set(_helped_4 RECORDS 4 RECORD_CHECK record_values.cmake
        0:NUM_EDT_FANOUT_HELPED=1..320 1:NUM_EDT_FANOUT_HELPED=1..320
        2:NUM_EDT_FANOUT_HELPED=1..320 3:NUM_EDT_FANOUT_HELPED=1..320)
endif()
register_single_node_test(edt_fanout_share TIMEOUT 60 ${_helped_1})
register_multinode_test(edt_fanout_share TIMEOUT 90 VARIANTS 2n_9w_1p 2n_8w_2p
                        ${_helped_2})
register_multinode_test(edt_fanout_share TIMEOUT 90 VARIANTS 4n_4w_1p
                        ${_helped_4})
foreach(_t edt_fanout_share edt_fanout_share_2n_9w_1p
        edt_fanout_share_2n_8w_2p edt_fanout_share_4n_4w_1p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: edt_fanout_share"
        FAIL_REGULAR_EXPRESSION "FAIL:")
endforeach()
unset(_c)
unset(_helped_1)
unset(_helped_2)
unset(_helped_4)

# edt_named_worker: an EDT whose hint names a worker runs on that worker (the
# modes: tests/ocr/edt_named_worker.c).  Every cell resolves the EDTs'
# acquisitions its own way, on the thread that handles the reply where the
# block is another rank's, so every tree runs `ways`.  No cell compiles the
# queues, the scheduler loops or the create path differently: the reference
# tree alone runs the rest, and some of it under the other loops.  Writers of
# one rank share its write turn in every cell; but under EXCL with PURGE the
# home opens a write turn only once every read grant is back, so a writer there
# waits for a reader of its own rank, and `contended` runs there.
set(_runs ways:1n_20w ways:2n_9w_1p ways:4n_4w_1p ways:2n_8w_2p)
if(ARTS_TEST_REFERENCE_TREE)
    list(APPEND _runs ways:2n_8w_2p:1 ways:2n_8w_2p:2
         held:1n_20w held:2n_9w_1p held:4n_4w_1p held:2n_8w_2p
         held:1n_20w:1 held:2n_8w_2p:1 stress:1n_20w:1 stress:2n_8w_2p:1
         order:1n_20w:0 order:1n_20w:1 order:1n_20w:2
         stress:1n_20w stress:2n_9w_1p stress:4n_4w_1p stress:2n_8w_2p
         uneven:2n_9w_1p range_here:1n_20w range_here:2n_9w_1p
         range_rank:2n_9w_1p range_guid:2n_9w_1p range_uneven:2n_9w_1p
         range_max:2n_9w_1p range_parked:2n_9w_1p)
endif()
if(ARTS_VALIDITY STREQUAL "EXCL" AND ARTS_RETENTION STREQUAL "PURGE")
    list(APPEND _runs contended:1n_20w contended:2n_9w_1p contended:2n_8w_2p)
endif()
foreach(_r IN LISTS _runs)
    string(REPLACE ":" ";" _r "${_r}")
    list(GET _r 0 _mode)
    list(GET _r 1 _v)
    list(LENGTH _r _n)
    arts_test_cfg(_cfg ${_v})
    set(_name edt_named_worker_${_mode}_${_v})
    set(_env "ARTS_CONFIG=${_cfg}")
    if(_n GREATER 2)
        list(GET _r 2 _loop)
        string(APPEND _name "_loop${_loop}")
        list(APPEND _env "scheduler=${_loop}")
    endif()
    if(_mode STREQUAL "order")
        list(APPEND _env "worker_threads=1")
    endif()
    # The EDT's rank ends the run: the creating one, the last, for an EDT of
    # its own, before the creation makes it; rank 0 when one arrives there.  A
    # number no EDT can hold ends it on the creating one.
    set(_status 0)
    set(_pass "PASS: edt_named_worker ${_mode}")
    set(_fail "FAIL:")
    if(_mode MATCHES "^range_")
        set(_status 1)
        set(_last 1)
        set(_workers 9)
        if(_v STREQUAL "1n_20w")
            set(_last 0)
            set(_workers 20)
        endif()
        if(_mode STREQUAL "range_max")
            # A number no EDT can hold is refused where it is named.
            string(CONCAT _pass "\\[${_last}:[0-9]+\\] \\[ERROR\\] "
                   "arts_edt_create: the hint names worker 65535, but no "
                   "rank has a worker numbered 65535 or above")
            list(APPEND _fail "\\[0:[0-9]+\\] \\[ERROR\\]")
        elseif(_mode STREQUAL "range_here")
            string(CONCAT _pass "\\[${_last}:[0-9]+\\] \\[ERROR\\] "
                   "arts_edt_create: the hint names worker ${_workers}, "
                   "but rank ${_last} has ${_workers} worker")
        else()
            set(_named ${_workers})
            if(_mode STREQUAL "range_uneven")
                set(_named 8)
                set(_workers 7)
            endif()
            string(CONCAT _pass "\\[0:[0-9]+\\] \\[ERROR\\] "
                   "EDT\\[Guid:[0-9]+\\], created by rank ${_last}, names "
                   "worker ${_named}, but its rank 0 has ${_workers} worker")
            list(APPEND _fail "\\[${_last}:[0-9]+\\] \\[ERROR\\]")
        endif()
    endif()
    if(_v STREQUAL "1n_20w")
        arts_add_test(${_name} STATUS ${_status}
                      COMMAND edt_named_worker ${_mode})
        set(_label single_node)
    else()
        arts_add_multinode_test(${_name} STATUS ${_status}
                                COMMAND edt_named_worker ${_mode})
        set(_label multinode)
    endif()
    arts_test_properties(${_name} PROPERTIES
        LABELS "${_label}"
        TIMEOUT 60
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "${_env}"
        PASS_REGULAR_EXPRESSION "${_pass}"
        FAIL_REGULAR_EXPRESSION "${_fail}")
endforeach()
unset(_runs)

# edt_named_worker_paths: the same rule where only the runtime's own words show
# it (the modes: tests/unit/edt_named_worker_paths.c).  `dispatch` holds the
# create body of a message by the installed hook.
if(ARTS_TEST_REFERENCE_TREE)
    add_arts_test(edt_named_worker_paths)
    set(_runs first:1n_20w combined:1n_20w helper:1n_20w taken:1n_20w)
    if(ARTS_DEBUG_INJECTION)
        list(APPEND _runs dispatch:2n_9w_1p dispatch:2n_8w_2p)
    endif()
    foreach(_r IN LISTS _runs)
        string(REPLACE ":" ";" _r "${_r}")
        list(GET _r 0 _mode)
        list(GET _r 1 _v)
        arts_test_cfg(_cfg ${_v})
        set(_name edt_named_worker_paths_${_mode}_${_v})
        set(_env "ARTS_CONFIG=${_cfg}")
        set(_status 0)
        if(_mode STREQUAL "first")
            set(_status 1)
            list(APPEND _env "nohint_edt_spread_depth=0")
        elseif(_mode STREQUAL "taken")
            list(APPEND _env "worker_threads=2")
        endif()
        if(_v STREQUAL "1n_20w")
            arts_add_test(${_name} STATUS ${_status}
                          COMMAND edt_named_worker_paths ${_mode})
            set(_label single_node)
        else()
            arts_add_multinode_test(${_name} STATUS ${_status}
                                    COMMAND edt_named_worker_paths ${_mode})
            set(_label multinode)
        endif()
        arts_test_properties(${_name} PROPERTIES
            LABELS "${_label}"
            TIMEOUT 60
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "${_env}"
            PASS_REGULAR_EXPRESSION "PASS: edt_named_worker_paths ${_mode}"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
    unset(_runs)
endif()

# edt_steal_records(<out> <ranks> [ALL] <rank>:<what>=<value>...) is the check of
# the counters of EDT stealing in a run's rank files, or nothing where the tree
# does not capture each of them.  <what>: a counter's name less NUM_EDT_STEAL_,
# or TIME_EDT_STEAL_ for a time; BYTES is BYTES_EDT_STEAL_GIVEN.  <value>: as
# record_values.cmake has it.  ALL: each counter not named for a rank is 0
# there; in a run that names what was GIVEN, but for those that any gift may
# add to: a HARM, a late EDT and the times.
set(ARTS_EDT_STEAL_COUNTS ASK GIFT GIVEN BYTES NONE_UNMEASURED NONE_EMPTY
    NONE_HELD NONE_SHORT HARM LATE WAIT_WORKER EXPECT_STAY EXPECT_MOVE)
function(edt_steal_records out ranks)
    cmake_parse_arguments(PARSE_ARGV 2 ER "ALL" "" "")
    set(_names "")
    foreach(_w IN LISTS ARTS_EDT_STEAL_COUNTS)
        if(_w STREQUAL "BYTES")
            set(_name_${_w} BYTES_EDT_STEAL_GIVEN)
        elseif(_w MATCHES "^(WAIT|EXPECT)_")
            set(_name_${_w} TIME_EDT_STEAL_${_w})
        else()
            set(_name_${_w} NUM_EDT_STEAL_${_w})
        endif()
        list(APPEND _names ${_name_${_w}})
    endforeach()
    set(${out} "" PARENT_SCOPE)
    arts_counters_captured(_captured ${_names})
    if(NOT _captured)
        return()
    endif()
    set(_want "")
    set(_named "")
    foreach(_e IN LISTS ER_UNPARSED_ARGUMENTS)
        string(REGEX MATCH "^([0-9]):([A-Z_]+)=(.+)$" _x "${_e}")
        list(APPEND _named ${CMAKE_MATCH_1}:${CMAKE_MATCH_2})
        list(APPEND _want
             "${CMAKE_MATCH_1}:${_name_${CMAKE_MATCH_2}}=${CMAKE_MATCH_3}")
    endforeach()
    if(ER_ALL)
        math(EXPR _last "${ranks} - 1")
        foreach(_k RANGE ${_last})
            foreach(_w IN LISTS ARTS_EDT_STEAL_COUNTS)
                if(NOT "${_k}:${_w}" IN_LIST _named AND
                   NOT ("${_named}" MATCHES ":GIVEN" AND
                        _w MATCHES "^(HARM|LATE|WAIT_|EXPECT_)"))
                    list(APPEND _want ${_k}:${_name_${_w}}=0)
                endif()
            endforeach()
        endforeach()
    endif()
    set(${out} RECORDS ${ranks} RECORD_CHECK record_values.cmake ${_want}
        PARENT_SCOPE)
endfunction()

# edt_move_flags: the byte an EDT's create sets (tests/unit/edt_move_flags.c),
# with the key edt_steal set and unset on two ranks, and set on one, and the
# refusal of a worker with no rank.  The hintless child must stay on its
# creator's rank.
if(ARTS_TEST_REFERENCE_TREE)
    add_arts_test(edt_move_flags)
    foreach(_m on off)
        set(_name edt_move_flags_${_m}_2n_9w_1p)
        arts_test_cfg(_cfg 2n_9w_1p)
        set(_records "")
        if(_m STREQUAL "off")
            edt_steal_records(_records 2 ALL)
        endif()
        arts_add_multinode_test(${_name} ${_records}
                                COMMAND edt_move_flags ${_m} 2)
        arts_test_properties(${_name} PROPERTIES
            LABELS "multinode"
            TIMEOUT 60
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};nohint_edt_spread_depth=0"
            PASS_REGULAR_EXPRESSION "PASS: edt_move_flags ${_m} 2"
            FAIL_REGULAR_EXPRESSION "FAIL:")
        if(_m STREQUAL "on")
            arts_test_properties(${_name} APPEND PROPERTIES
                ENVIRONMENT "edt_steal=1")
        else()
            arts_test_properties(${_name} PROPERTIES
                ENVIRONMENT_MODIFICATION "edt_steal=unset:")
        endif()
    endforeach()
    arts_test_cfg(_cfg 1n_20w)
    arts_add_test(edt_move_flags_on_1n_20w COMMAND edt_move_flags on 1)
    arts_test_properties(edt_move_flags_on_1n_20w PROPERTIES
        LABELS "single_node"
        TIMEOUT 60
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};nohint_edt_spread_depth=0;edt_steal=1"
        PASS_REGULAR_EXPRESSION "PASS: edt_move_flags on 1"
        FAIL_REGULAR_EXPRESSION "FAIL:")
    arts_add_test(edt_move_flags_refuse_1n_20w STATUS 1
                  COMMAND edt_move_flags refuse 1)
    arts_test_properties(edt_move_flags_refuse_1n_20w PROPERTIES
        LABELS "single_node"
        TIMEOUT 60
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg}"
        PASS_REGULAR_EXPRESSION "arts_edt_create: the hint names worker 0 but no rank"
        FAIL_REGULAR_EXPRESSION "FAIL:")
endif()

# edt_steal_rows: what each thread writes about itself with the key edt_steal
# set, the HARMs seen where an EDT is queued, and that no thread has a row with
# the key unset (tests/unit/edt_steal_rows.c).  Rank 1 has the two workers the
# cases need, which the row's hook holds.  Every pair of a row has one side that
# only reads, so ThreadSanitizer needs the deeper history.
if(ARTS_TEST_REFERENCE_TREE AND ARTS_DEBUG_INJECTION)
    add_arts_test(edt_steal_rows)
    foreach(_t edt_steal_rows_2n_9w_1p edt_steal_rows_2n_8w_2p
               edt_steal_rows_off_2n_9w_1p)
        string(REGEX MATCH "2n_[0-9]w_[0-9]p" _v ${_t})
        arts_test_cfg(_cfg ${_v})
        if(_t MATCHES "_off_")
            set(_m off)
            set(_env "ARTS_CONFIG=${_cfg}")
        else()
            set(_m on)
            set(_env "ARTS_CONFIG=${_cfg};edt_steal=1;edt_steal_wait_factor=1;edt_steal_patience=1;worker_threads=1,2")
        endif()
        arts_add_multinode_test(${_t} COMMAND edt_steal_rows ${_m})
        arts_test_properties(${_t} PROPERTIES
            LABELS "multinode"
            TIMEOUT 60
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "${_env}"
            PASS_REGULAR_EXPRESSION "PASS: edt_steal_rows ${_m}"
            FAIL_REGULAR_EXPRESSION "FAIL:")
        if(_m STREQUAL "off")
            arts_test_properties(${_t} PROPERTIES
                ENVIRONMENT_MODIFICATION "edt_steal=unset:")
        endif()
        if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
            arts_test_properties(${_t} APPEND PROPERTIES ENVIRONMENT_MODIFICATION
                "TSAN_OPTIONS=path_list_append:history_size=64")
        endif()
    endforeach()
endif()

# edt_steal_kinds: what the threads write about each kind of EDT, by the hint's
# id, and what a reader makes of it (tests/unit/edt_steal_kinds.c).  No cell
# compiles this.  off: with the key unset there is no table, and an id changes
# nothing.
if(ARTS_TEST_REFERENCE_TREE AND ARTS_DEBUG_INJECTION)
    add_arts_test(edt_steal_kinds)
    set(_runs off:2n_9w_1p)
    foreach(_m sums queue beyond looks pool none)
        list(APPEND _runs ${_m}:2n_9w_1p ${_m}:2n_8w_2p)
    endforeach()
    foreach(_r IN LISTS _runs)
        string(REPLACE ":" ";" _r "${_r}")
        list(GET _r 0 _m)
        list(GET _r 1 _v)
        set(_t edt_steal_kinds_${_m}_${_v})
        arts_test_cfg(_cfg ${_v})
        set(_env "ARTS_CONFIG=${_cfg}")
        if(NOT _m STREQUAL "off")
            list(APPEND _env "edt_steal=1" "edt_steal_wait_factor=1"
                 "edt_steal_patience=1" "worker_threads=1,2")
        endif()
        set(_limit 60)
        if(_m STREQUAL "pool")
            # Its own budget of 40 s, spent only on a host that stalls it.
            set(_limit 90)
        endif()
        arts_add_multinode_test(${_t} COMMAND edt_steal_kinds ${_m})
        arts_test_properties(${_t} PROPERTIES
            LABELS "multinode"
            TIMEOUT ${_limit}
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "${_env}"
            PASS_REGULAR_EXPRESSION "PASS: edt_steal_kinds ${_m}"
            FAIL_REGULAR_EXPRESSION "FAIL:")
        if(_m STREQUAL "off")
            arts_test_properties(${_t} PROPERTIES
                ENVIRONMENT_MODIFICATION "edt_steal=unset:")
        endif()
        if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
            arts_test_properties(${_t} APPEND PROPERTIES ENVIRONMENT_MODIFICATION
                "TSAN_OPTIONS=path_list_append:history_size=64")
        endif()
    endforeach()
    unset(_runs)
endif()

# edt_steal: the messages of EDT stealing (tests/unit/edt_steal.c), which no
# cell compiles differently.  ask: the named thread alone takes the asks, one a
# pass.  kept: the end counts the EDTs of a gift that was not installed.
# differs: a rank with the key unset refuses the messages of one with it set.
# The others have rank 0 asked, each rank with one worker or as many as the mode
# needs, which the test's bodies hold, so that nothing but the answer takes an
# EDT; offer_out holds a gift that was offered, ask_crosses an ask.
if(ARTS_TEST_REFERENCE_TREE AND ARTS_DEBUG_INJECTION)
    add_arts_test(edt_steal)
    set(_runs differs:2n_9w_1p)
    if(ARTS_DEBUG_TEARDOWN AND ARTS_LOG_LEVEL GREATER_EQUAL 3)
        list(APPEND _runs kept:2n_9w_1p)
    endif()
    list(APPEND _runs ask:2n_9w_1p ask:2n_8w_2p ask:4n_4w_1p)
    set(_givers give reason_move mean_unknown full full_bytes reason_empty reason_short
        refuse_named refuse_reserved refuse_slots refuse_given refuse_masked
        idle_broken never_idle stay_seen probe_clears probe_joins probe_out
        probe_early probe_none probe_other kinds_back
        factor_goes factor_stays default_goes default_stays once_goes
        half ends_untaken grows grows_block
        own own_after_serial
        zero_pause to_zero nones harm harm_zero harm_own harm_named harm_short
        harm_early harm_late halved late_looks offer_out
        received_waits ask_crosses late late_none)
    # An EDT of one parameter and no slot is 136 bytes.
    set(_counts_give ALL 0:GIFT=2 0:GIVEN=3 0:BYTES=408 1:ASK=2)
    set(_counts_reason_move ALL 0:NONE_UNMEASURED=1 1:ASK=1)
    set(_counts_mean_unknown ALL 0:GIFT=1 0:GIVEN=1 0:BYTES=136 1:ASK=1)
    foreach(_m reason_empty refuse_named)
        set(_counts_${_m} ALL 0:NONE_EMPTY=1 1:ASK=1)
    endforeach()
    foreach(_m reason_short factor_stays default_stays)
        set(_counts_${_m} ALL 0:NONE_SHORT=1 1:ASK=1)
    endforeach()
    foreach(_m refuse_reserved refuse_slots refuse_masked)
        set(_counts_${_m} ALL 0:NONE_HELD=1 1:ASK=1)
    endforeach()
    set(_counts_refuse_given ALL 0:GIFT=1 0:GIVEN=1 0:BYTES=136 1:ASK=1
        0:ASK=1 1:NONE_HELD=1)
    # The gift of a probe counts as any.
    set(_counts_probe_clears ALL 0:GIFT=2 0:GIVEN=3 0:BYTES=408
        0:NONE_UNMEASURED=1 0:NONE_SHORT=1 1:ASK=4)
    set(_counts_probe_joins ALL 0:GIFT=1 0:GIVEN=1 0:BYTES=136
        0:NONE_UNMEASURED=1 0:NONE_SHORT=2 1:ASK=4)
    foreach(_m harm harm_zero harm_named harm_short harm_early harm_late
            halved harm_walk)
        set(_counts_${_m} 1:HARM=1)
    endforeach()
    set(_counts_harm_own 1:HARM=0)
    set(_counts_late ALL 0:GIFT=1 0:GIVEN=2 0:BYTES=272 1:ASK=1 1:LATE=1..2
        1:WAIT_WORKER=20000000..60000000000)
    set(_counts_late_none ALL 0:GIFT=1 0:GIVEN=2 0:BYTES=272 1:ASK=1 1:LATE=0
        1:WAIT_WORKER=20000000..60000000000)
    # The bytes are held for 200 ms, which is no part of it.
    set(_counts_received_waits 1:HARM=0 1:WAIT_WORKER=0..199999999)
    foreach(_m IN LISTS _givers)
        list(APPEND _runs ${_m}:2n_9w_1p ${_m}:2n_8w_2p)
    endforeach()
    list(APPEND _givers own_wide idle_even harm_walk)
    list(APPEND _runs own_wide:2n_9w_1p idle_even:4n_4w_1p
         harm_walk:4n_4w_1p)
    foreach(_r IN LISTS _runs)
        string(REGEX MATCH "^([a-z_0]*):(([24])n_.*)$" _x "${_r}")
        set(_m ${CMAKE_MATCH_1})
        set(_v ${CMAKE_MATCH_2})
        set(_n ${CMAKE_MATCH_3})
        set(_t edt_steal_${_m}_${_v})
        arts_test_cfg(_cfg ${_v})
        set(_env "ARTS_CONFIG=${_cfg}" "edt_steal=1")
        # Every mode names its keys, whatever the caller's environment has; the
        # default_ modes have the wait factor taken out of it.
        set(_factor 1)
        set(_patience 1)
        set(_status 0)
        set(_pass "PASS: edt_steal ${_m}")
        set(_fail "FAIL:")
        set(_records "")
        if(_m STREQUAL "ask" AND _n EQUAL 2)
            edt_steal_records(_records 2 ALL 0:NONE_EMPTY=1 1:ASK=1)
        elseif(_m STREQUAL "ask")
            edt_steal_records(_records 4 ALL 0:NONE_EMPTY=2 1:ASK=1 2:ASK=1)
        elseif(DEFINED _counts_${_m})
            edt_steal_records(_records ${_n} ${_counts_${_m}})
        endif()
        # A given EDT acquires nothing again: it is counted on the rank it left.
        # Rank 0 has 12 EDTs, main_edt, the four that wait and what they report
        # among them, and creates 13; rank 1 has 4 and creates 3.
        arts_counters_captured(_acquires NUM_EDT_ACQUIRE NUM_EDT_CREATE)
        if(_m STREQUAL "give" AND _acquires AND _records)
            list(APPEND _records 0:NUM_EDT_ACQUIRE=12 1:NUM_EDT_ACQUIRE=4
                 0:NUM_EDT_CREATE=13 1:NUM_EDT_CREATE=3)
        endif()
        if(_m IN_LIST _givers)
            set(_w 1)
            if(_m MATCHES "^(own_wide|harm_named)$")
                set(_w 1,3)
            elseif(_m STREQUAL "harm_walk")
                set(_w 1,2,1,1)
            elseif(_m MATCHES
                   "^(harm_early|halved|late_looks|to_zero|nones|offer_out|received_waits)$")
                set(_w 1,2)
            endif()
            if(_m STREQUAL "offer_out")
                list(APPEND _env "ARTS_EDT_STEAL_GIFT_HOLD=1")
            elseif(_m STREQUAL "ask_crosses")
                list(APPEND _env "ARTS_EDT_STEAL_ASK_HOLD=1")
            elseif(_m MATCHES "^factor_")
                set(_factor 2)
            elseif(_m MATCHES "^(zero_pause|harm_zero)$")
                set(_patience 0)
            elseif(_m MATCHES "^(own_after_serial|late_looks)$")
                # Three long bodies tell a long one from what it must not be.
                set(_patience 3)
            endif()
            list(APPEND _env "worker_threads=${_w}")
        endif()
        list(APPEND _env "edt_steal_patience=${_patience}")
        if(NOT _m MATCHES "^default_")
            list(APPEND _env "edt_steal_wait_factor=${_factor}")
        endif()
        if(_m STREQUAL "kept")
            set(_pass
                "QUIESCENCE-DEBUG: 0 violation\\(s\\) \\(shutdown left undone: queued_edts=3 ooo=0 ")
            list(APPEND _fail "QUIESCENCE-DEBUG: ([1-9]|[^0-9 ])")
        elseif(_m STREQUAL "differs")
            set(_status 1)
            set(_pass "edt_steal differs between ranks: rank 0 moves EDTs")
        endif()
        arts_add_multinode_test(${_t} STATUS ${_status} ${_records}
                                COMMAND edt_steal ${_m})
        arts_test_properties(${_t} PROPERTIES
            LABELS "multinode"
            TIMEOUT 60
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "${_env}"
            PASS_REGULAR_EXPRESSION "${_pass}"
            FAIL_REGULAR_EXPRESSION "${_fail}")
        if(_m MATCHES "^default_")
            arts_test_properties(${_t} PROPERTIES
                ENVIRONMENT_MODIFICATION "edt_steal_wait_factor=unset:")
        endif()
    endforeach()
    unset(_runs)
    unset(_records)
endif()

# Whether an EDT that writes a block goes in this cell: for the tests of the
# giver and of the move.
if(ARTS_VALIDITY MATCHES "^(FLUSH|VAL|INV)$")
    set(_steal_writes_go ON)
else()
    set(_steal_writes_go OFF)
endif()

# edt_steal_blocks: a ready EDT is asked for with the blocks it holds
# (tests/unit/edt_steal_blocks.c).  Whether it may go is each arm's own answer:
# every tree runs what goes in its cell, and an EDT
# without blocks in all of them.  A rank has one worker, which the test's body
# holds.  The block's home is the rank asked, the asker, or of four ranks a
# third.  Two unordered writers of one block are no program of the CDAG.
if(ARTS_DEBUG_INJECTION)
    add_arts_test(edt_steal_blocks)
    set(_modes none values)
    if(NOT ARTS_VALIDITY STREQUAL "EXCL")
        list(APPEND _modes reads reads_two reads_one mixed refused dear)
    endif()
    if(_steal_writes_go)
        target_compile_definitions(edt_steal_blocks PRIVATE EDT_STEAL_WRITES_GO)
        list(APPEND _modes alone two_slots writes_two)
        if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
            list(APPEND _modes held)
        endif()
    else()
        # By the runtime's own answer.
        list(APPEND _modes alone)
    endif()
    set(_runs "")
    foreach(_m IN LISTS _modes)
        list(APPEND _runs ${_m}:0:2n_9w_1p ${_m}:0:2n_8w_2p)
        if(NOT _m MATCHES "^(none|values)$")
            list(APPEND _runs ${_m}:1:2n_9w_1p ${_m}:2:4n_4w_1p)
        endif()
    endforeach()
    foreach(_r IN LISTS _runs)
        string(REPLACE ":" ";" _r "${_r}")
        list(GET _r 0 _m)
        list(GET _r 1 _h)
        list(GET _r 2 _v)
        set(_t edt_steal_blocks_${_m}_h${_h}_${_v})
        arts_test_cfg(_cfg ${_v})
        arts_add_multinode_test(${_t} COMMAND edt_steal_blocks ${_m} ${_h})
        arts_test_properties(${_t} PROPERTIES
            LABELS "multinode"
            TIMEOUT 60
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};edt_steal=1;edt_steal_wait_factor=1;edt_steal_patience=1;worker_threads=1"
            PASS_REGULAR_EXPRESSION "PASS: edt_steal_blocks ${_m} ${_h}"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
    unset(_runs)
    unset(_modes)
endif()

# edt_steal_ends: a run ends while an EDT is on its way to another rank, or after
# many went (tests/unit/edt_steal_ends.c).  blocks runs in every cell, which
# answers for itself what its EDTs may hold; the modes that end within the move
# of a written block where one goes; the others are no cell's.  The walk's line
# of each rank says what was left: an EDT offered is on its giver, one in a gift
# on neither rank until the asker's list has it, one installed on the asker.
if(ARTS_DEBUG_INJECTION AND ARTS_DEBUG_TEARDOWN AND
   ARTS_LOG_LEVEL GREATER_EQUAL 3)
    add_arts_test(edt_steal_ends)
    set(_modes blocks)
    if(ARTS_TEST_REFERENCE_TREE)
        list(APPEND _modes ask group group_auto)
    endif()
    if(NOT ARTS_VALIDITY STREQUAL "EXCL")
        list(APPEND _modes inside)
    endif()
    if(_steal_writes_go)
        list(APPEND _modes offer take mixed refused gift listed moved)
    endif()
    foreach(_m IN LISTS _modes)
        foreach(_v 2n_9w_1p 2n_8w_2p)
            arts_test_cfg(_cfg ${_v})
            set(_env "ARTS_CONFIG=${_cfg}" "edt_steal=1"
                "edt_steal_wait_factor=1" "edt_steal_patience=1"
                "worker_threads=1")
            set(_pass "PASS: edt_steal_ends ${_m}")
            # A landing drawn on the asker is freed by the end, and a message
            # that the end cuts is no warning.
            set(_fail "FAIL" "landings out (-|[1-9])"
                "\\[WARN\\] arts_net: cq error")
            # What was left on the rank that has it; the other one has nothing.
            set(_left "")
            if(_m MATCHES "^(offer|take|refused)$")
                set(_left "0:queued_edts=1 ooo=0 admitted_edts=1 queued_ops=0")
            elseif(_m STREQUAL "mixed")
                set(_left "0:queued_edts=3 ooo=0 admitted_edts=3 queued_ops=0")
            elseif(_m STREQUAL "listed")
                set(_left "1:queued_edts=1 ooo=0 admitted_edts=0 queued_ops=0")
            elseif(_m STREQUAL "moved")
                # The EDT waits for the home's answer, or its release does.
                set(_left "1:queued_edts=0 ooo=0 admitted_edts=1 queued_ops=[0-9]+")
            endif()
            if(_left)
                string(REGEX MATCH "^([01]):(.*)$" _x "${_left}")
                math(EXPR _o "1 - ${CMAKE_MATCH_1}")
                set(_pass "\\[${CMAKE_MATCH_1}:[0-9]+\\] \\[DEBUG\\] QUIESCENCE-DEBUG: 0 violation\\(s\\) \\(shutdown left undone: ${CMAKE_MATCH_2}\\)")
                list(APPEND _fail "\\[${_o}:[0-9]+\\] \\[DEBUG\\] QUIESCENCE-DEBUG:"
                     "QUIESCENCE-DEBUG: ([1-9]|[^0-9 ])"
                     "teardown skipped: (origin|the node|[0-9]+ thread\\(s\\) (stopped mid-transition|still running))")
            else()
                list(APPEND _fail "QUIESCENCE-DEBUG:")
            endif()
            if(_m STREQUAL "ask")
                list(APPEND _env "ARTS_EDT_STEAL_ASK_HOLD=1")
            elseif(_m STREQUAL "gift")
                list(APPEND _env "ARTS_EDT_STEAL_GIFT_HOLD=1")
            endif()
            set(_t edt_steal_end_${_m}_${_v})
            arts_add_multinode_test(${_t} COMMAND edt_steal_ends ${_m})
            arts_test_properties(${_t} PROPERTIES
                LABELS "multinode"
                TIMEOUT 60
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "${_env}"
                PASS_REGULAR_EXPRESSION "${_pass}"
                FAIL_REGULAR_EXPRESSION "${_fail}")
        endforeach()
    endforeach()
    unset(_modes)
endif()

# edt_move: an acquired EDT moves to another rank with what it holds
# (tests/unit/edt_move.c).  Every cell answers for its blocks: what holds nothing
# goes in all of them, a read block where a reader is counted nowhere, a written
# one in all but EXCL.  What a run that ends within a move leaves, and the depth
# of the stack, a gift's bounds and the hold of GIVE are no cell's, but for the
# messages only a written block has.  A rank has one worker, so that a deque
# holds what the test put there; right_here needs a second on rank 1.  With four
# ranks a third is the home.
if(ARTS_DEBUG_INJECTION)
    add_arts_test(edt_move)
    set(_two 2n_1w_1p 2n_1w_2p)
    set(_all ${_two} 4n_1w_2p)
    set(_runs "")
    foreach(_v IN LISTS _two)
        list(APPEND _runs none:${_v} held:${_v})
    endforeach()
    set(_modes "")
    if(NOT ARTS_VALIDITY STREQUAL "EXCL")
        list(APPEND _modes reads mixed no_bytes refused no_memory slots destroys
             old_copy right_here late_bytes)
        list(APPEND _runs both_ways:2n_1w_1p both_ways:2n_1w_2p
             two_takers:4n_1w_2p)
    endif()
    set(_gated OFF)
    if(_steal_writes_go)
        if(NOT ARTS_VALIDITY STREQUAL "FLUSH" AND
           ARTS_READ_SOURCE STREQUAL "OWNER")
            set(_gated ON)
        endif()
    endif()
    if(_steal_writes_go)
        list(APPEND _modes many write create_late)
        if(NOT _gated)
            list(APPEND _modes queue credit destroy_after)
        endif()
    endif()
    if(ARTS_TEST_REFERENCE_TREE)
        list(APPEND _runs bounds:2n_1w_1p bounds:2n_1w_2p
             gift_held:2n_1w_1p gift_held:2n_1w_2p)
    endif()
    foreach(_m IN LISTS _modes)
        foreach(_v IN LISTS _all)
            list(APPEND _runs ${_m}:${_v})
        endforeach()
    endforeach()
    if(ARTS_DEBUG_TEARDOWN AND ARTS_LOG_LEVEL GREATER_EQUAL 3)
        if(ARTS_TEST_REFERENCE_TREE)
            list(APPEND _runs end_offered:2n_1w_1p end_taken:2n_1w_1p
                 end_given:2n_1w_1p end_landing:2n_1w_1p)
        endif()
        if(_steal_writes_go)
            list(APPEND _runs end_moved:2n_1w_1p end_pin:2n_1w_1p)
        endif()
    endif()
    foreach(_r IN LISTS _runs)
        string(REGEX MATCH "^([a-z_]*):(([24])n_1w_([12])p)$" _x "${_r}")
        set(_m ${CMAKE_MATCH_1})
        set(_v ${CMAKE_MATCH_2})
        set(_n ${CMAKE_MATCH_3})
        set(_p ${CMAKE_MATCH_4})
        set(_t edt_move_${_m}_${_v})
        set(_w 1)
        if(_n EQUAL 4)
            arts_test_cfg(_cfg 4n_4w_1p)
        else()
            arts_test_cfg(_cfg 2n_9w_1p)
        endif()
        if(_m STREQUAL "right_here")
            set(_w "1,2")
            if(_n EQUAL 4)
                set(_w "1,2,1,1")
            endif()
        endif()
        set(_env "ARTS_CONFIG=${_cfg}" "edt_steal=1" "worker_threads=${_w}"
            "progress_threads=${_p}")
        if(_m STREQUAL "create_late")
            list(APPEND _env "ARTS_DB_CREATE_HOLD=1")
        elseif(_m STREQUAL "gift_held")
            list(APPEND _env "ARTS_EDT_STEAL_GIFT_HOLD=1")
        endif()
        set(_pass "PASS: edt_move ${_m}, ")
        set(_fail "FAIL:" "QUIESCENCE-DEBUG:")
        if(NOT (_gated AND _m STREQUAL "create_late"))
            # There the offer's landing waits for a gift the test never sends.
            list(APPEND _fail "LANDING-INFO:")
        endif()
        set(_left "QUIESCENCE-DEBUG: 0 violation\\(s\\) \\(shutdown left undone: ")
        if(_m MATCHES "^end_")
            set(_fail "FAIL:" "QUIESCENCE-DEBUG: ([1-9]|[^0-9 ])"
                "landings out (-|[1-9])")
            if(_m MATCHES "^end_(landing|pin)$")
                set(_fail "FAIL:" "QUIESCENCE-DEBUG: ([2-9]|[1-9][0-9]) vio"
                    "landings out (-|[1-9])")
                set(_pass "QUIESCENCE-DEBUG: 1 block\\(s\\) offered to this rank belong to no offer and no EDT")
            elseif(_m STREQUAL "end_given")
                set(_pass "${_left}queued_edts=1 ooo=0 admitted_edts=0 queued_ops=0")
            elseif(_m STREQUAL "end_moved" AND _gated)
                set(_pass
                    "${_left}queued_edts=0 ooo=0 admitted_edts=1 queued_ops=0")
            elseif(_m STREQUAL "end_moved")
                set(_pass
                    "${_left}queued_edts=0 ooo=0 admitted_edts=1 queued_ops=[1-9]")
            else()
                set(_pass "${_left}queued_edts=1 ooo=0 admitted_edts=1 queued_ops=0")
            endif()
        endif()
        arts_add_multinode_test(${_t} COMMAND edt_move ${_m} ${_n})
        arts_test_properties(${_t} PROPERTIES
            LABELS "multinode"
            TIMEOUT 90
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "${_env}"
            PASS_REGULAR_EXPRESSION "${_pass}"
            FAIL_REGULAR_EXPRESSION "${_fail}")
    endforeach()
    unset(_runs)
    unset(_modes)
    unset(_gated)
endif()

# edt_move_forced: an EDT moves with the block it writes, in VAL and INV, and each
# message or thread that can cross the move is held until it does
# (tests/unit/edt_move_forced.c).  Rank 0 gives, rank 1 drives; C and D
# are the ranks of four.  `:<homes>` after a mode: the ranks that home the block,
# all of the run's where it is absent.  A test is named after its configuration
# file, whose thread counts its environment replaces: rank 0 has one worker, rank
# 1 four, and every rank two progress threads.
if(ARTS_DEBUG_INJECTION AND ARTS_VALIDITY MATCHES "^(VAL|INV)$")
    add_arts_test(edt_move_forced)
    if(ARTS_RETENTION STREQUAL "PURGE")
        # No order goes to a holder and no home names one.
        set(_two writes joins held request_waits:0 asked_as_it_came parked_at_A
            parked_at_B:0 two_blocks_undone:0 tail_refused:0 destroy_told
            reply_late bad_trailer:0 bad_right:0 bad_word:0 publishes:0
            late_credit:1 credit_kept:0 refused_parks:0 downgrades:0
            releases:0 announces:0)
        set(_four writes request_waits:2 parked_at_A parked_at_B:2 tail_closes:0
            tail_meets_return:0 tail_after_open:1 publishes:2 releases:2 announces:2 downgrades:2 destroy_told:2
            reply_late:2 late_credit:2 credit_kept:2)
    else()
        set(_two writes joins held asked_before yours_travels yours_noted:0
            opens_under_note:0 asked_as_it_came parked_at_A
            parked_at_B:0 two_blocks_undone destroy_told reply_late
            bad_trailer:0 bad_word:0)
        set(_four writes next_before next_between order_back:02 order_late
            there_and_back chain noted_across yours_noted:2 opens_under_note:2
            parked_at_A parked_at_B:2 two_blocks_undone downgrades:2
            destroy_told:2 reply_late:2)
        if(ARTS_READ_SOURCE STREQUAL "OWNER")
            list(APPEND _two publishes create_held:1 refused_parks downgrades)
            list(APPEND _four redirect_closed redirect_counted redirect_after
                 publishes:2 create_held:2)
            if(ARTS_VALIDITY STREQUAL "INV")
                list(APPEND _four own_read_in_air:2 held_then_drained
                     stale_then_named:12 redirect_marked)
            else()
                list(APPEND _four map_travels)
            endif()
        else()
            # The home needs no landing, and its readers read the buffer that a
            # write-back lands in.
            list(APPEND _two publishes:0 confirm_overtaken late_credit:1
                 credit_kept:0 refused_parks:0 downgrades:0 releases:0 announces:0)
            list(APPEND _four publishes:2 releases:2 announces:2 confirm_overtaken:2 late_credit:2
                 credit_kept:2)
        endif()
    endif()
    if(ARTS_DEBUG_TEARDOWN AND ARTS_LOG_LEVEL GREATER_EQUAL 3)
        list(APPEND _two end_given:0 end_moved:0)
    endif()
    set(_ms 20000)
    set(_timeout 60)
    if(NOT ARTS_DEBUG_SANITIZER STREQUAL "OFF")
        set(_ms 60000)
        set(_timeout 300)
    endif()
    foreach(_n 2 4)
        if(_n EQUAL 2)
            set(_modes ${_two})
            set(_homes 01)
            set(_w "1,4")
            set(_v 2n_8w_2p)
            arts_test_cfg(_cfg ${_v})
        else()
            set(_modes ${_four})
            set(_homes 012)
            set(_w "1,4,2,2")
            set(_v 4n_4w_1p)
            arts_test_cfg(_cfg ${_v})
        endif()
        foreach(_r IN LISTS _modes)
            string(REGEX MATCH "^([a-zA-Z_]*):?([0-9]*)$" _x "${_r}")
            set(_m ${CMAKE_MATCH_1})
            set(_at "${CMAKE_MATCH_2}")
            if(_at STREQUAL "")
                set(_at ${_homes})
            endif()
            string(REGEX MATCHALL "[0-9]" _at "${_at}")
            foreach(_h IN LISTS _at)
                set(_t edt_move_forced_${_m}_h${_h}_${_v})
                set(_env "ARTS_CONFIG=${_cfg}" "edt_steal=1"
                    "worker_threads=${_w}" "progress_threads=2"
                    "EDT_MOVE_WAIT_MS=${_ms}")
                set(_fail "FAIL:" "QUIESCENCE-DEBUG:" "LANDING-INFO:")
                if(_m STREQUAL "create_held")
                    list(APPEND _env "ARTS_DB_CREATE_HOLD=1")
                elseif(_m STREQUAL "late_credit")
                    list(APPEND _env "ARTS_DB_CREATE_RETURN_HOLD=1")
                elseif(_m MATCHES "^end_")
                    set(_fail "FAIL:" "QUIESCENCE-DEBUG: ([1-9]|[^0-9 ])"
                        "landings out (-|[1-9])")
                endif()
                set(_pass "PASS: edt_move_forced ${_m}")
                set(_status "")
                if(_m STREQUAL "bad_trailer")
                    set(_pass "gives 1 blocks in [0-9]+ bytes, and right 0 or its trailer does not fit")
                    set(_status STATUS 1)
                    set(_fail "FAIL:")
                elseif(_m STREQUAL "bad_right")
                    set(_pass "came from rank 0 with a write right that this cell does not have")
                    set(_status STATUS 1)
                    set(_fail "FAIL:")
                elseif(_m STREQUAL "bad_word")
                    set(_pass "came from rank 0 with a write right to a rank whose grant word was")
                    set(_status STATUS 1)
                    set(_fail "FAIL:")
                endif()
                arts_add_multinode_test(${_t} ${_status}
                                        COMMAND edt_move_forced ${_m} ${_h})
                arts_test_properties(${_t} PROPERTIES
                    LABELS "multinode"
                    TIMEOUT ${_timeout}
                    RESOURCE_LOCK "arts_runtime"
                    ENVIRONMENT "${_env}"
                    PASS_REGULAR_EXPRESSION "${_pass}"
                    FAIL_REGULAR_EXPRESSION "${_fail}")
            endforeach()
        endforeach()
    endforeach()
    if(ARTS_READ_SOURCE STREQUAL "OWNER")
        arts_add_test(edt_move_forced_map_max COMMAND edt_move_forced map_max 0)
        arts_test_properties(edt_move_forced_map_max PROPERTIES
            LABELS "single_node"
            TIMEOUT 30
            ENVIRONMENT "EDT_MOVE_WAIT_MS=1"
            PASS_REGULAR_EXPRESSION "PASS: edt_move_forced map_max"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endif()
    unset(_two)
    unset(_four)
    unset(_modes)
endif()

# edt_move_image: an EDT that holds no block leaves its rank as an image and runs
# on another, or on one rank comes back (tests/unit/edt_move_image.c), which no
# cell compiles differently.
if(ARTS_TEST_REFERENCE_TREE AND ARTS_DEBUG_INJECTION)
    add_arts_test(edt_move_image)
    foreach(_t edt_move_image_1n_20w edt_move_image_2n_9w_1p)
        if(_t MATCHES "_1n_20w$")
            arts_test_cfg(_cfg 1n_20w)
            set(_rounds 1)
            set(_label single_node)
            set(_w 1)
            arts_add_test(${_t} COMMAND edt_move_image)
        else()
            arts_test_cfg(_cfg 2n_9w_1p)
            set(_rounds 2)
            set(_label multinode)
            set(_w "1,9")
            arts_add_multinode_test(${_t} COMMAND edt_move_image)
        endif()
        arts_test_properties(${_t} PROPERTIES
            LABELS "${_label}"
            TIMEOUT 60
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};edt_steal=1;worker_threads=${_w}"
            PASS_REGULAR_EXPRESSION "PASS: edt_move_image, ${_rounds} round"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
endif()

# db_held_bytes: what a rank holds of 1 MiB blocks as the held-bytes counters
# report it (tests/ocr/db_held_bytes.c), read as each rank's SUM at the run's
# end.  A buffer is drawn where its cell's protocol needs one, so the values
# are each cell's own.  One rank holds exactly the blocks created on it in
# every cell that keeps payloads in the rank's memory: eight that one EDT
# creates, or sixteen that sixteen EDTs create at once on whichever workers
# run them.  In `cross` one EDT's thread draws eight buffers and a concurrent
# EDT's returns them, so the two rows are each other's negation and the sum is
# back at 0.  On two ranks the reading rank's copies are drawn by a worker and
# returned by its progress thread.  A tree whose store holds the payloads (the
# DIRECT residency) draws no payload buffer: both counters read 0 there, on
# every rank and in every mode; a tree that stages them in the rank's memory
# counts the staged buffers as the exclusion arm's.
arts_counters_captured(_c BYTES_DB_HELD_HOME BYTES_DB_HELD_COPY)
if(_c AND ARTS_CXL_TREE_RESIDENCY STREQUAL "DIRECT")
    foreach(_r 0 1)
        set(_none_${_r} ${_r}:BYTES_DB_HELD_HOME=0 ${_r}:BYTES_DB_HELD_COPY=0)
    endforeach()
    arts_test_cfg(_cfg 1n_20w)
    foreach(_m keep destroy wide cross)
        arts_add_test(db_held_bytes_${_m}_1n_20w RECORDS 1
            RECORD_CHECK record_values.cmake ${_none_0}
            COMMAND db_held_bytes ${_m})
        arts_test_properties(db_held_bytes_${_m}_1n_20w PROPERTIES
            LABELS "single_node" TIMEOUT 30 RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION "PASS: db_held_bytes"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
    foreach(_v 2n_9w_1p 2n_8w_2p)
        arts_test_cfg(_cfg ${_v})
        foreach(_m keep destroy mixed)
            arts_add_multinode_test(db_held_bytes_${_m}_${_v} RECORDS 2
                RECORD_CHECK record_values.cmake ${_none_0} ${_none_1}
                COMMAND db_held_bytes ${_m})
            arts_test_properties(db_held_bytes_${_m}_${_v} PROPERTIES
                LABELS "multinode" TIMEOUT 60 RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "ARTS_CONFIG=${_cfg}"
                PASS_REGULAR_EXPRESSION "PASS: db_held_bytes"
                FAIL_REGULAR_EXPRESSION "FAIL:")
        endforeach()
    endforeach()
    unset(_none_0)
    unset(_none_1)
elseif(_c)
    set(_4m 4194304)
    set(_6m 6291456)
    set(_8m 8388608)
    set(_16m 16777216)
    arts_test_cfg(_cfg 1n_20w)
    foreach(_m keep destroy wide cross)
        if(_m STREQUAL "keep")
            set(_home ${_8m})
        elseif(_m STREQUAL "wide")
            set(_home ${_16m})
        else()
            set(_home 0)
        endif()
        arts_add_test(db_held_bytes_${_m}_1n_20w RECORDS 1
            RECORD_CHECK record_values.cmake
                0:BYTES_DB_HELD_HOME=${_home} 0:BYTES_DB_HELD_COPY=0
            COMMAND db_held_bytes ${_m})
        arts_test_properties(db_held_bytes_${_m}_1n_20w PROPERTIES
            LABELS "single_node" TIMEOUT 30 RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION "PASS: db_held_bytes"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
    # Where the held bytes are captured periodically: a capture every 20 ms
    # while one EDT spins for 300 ms with the eight blocks held and nothing
    # moving, so some entry of the history is the eight.  A capture taken
    # while buffers move is no one cut and nothing is asked of it.  It assumes
    # the host lets the capture thread run during the spin.
    arts_counter_periodic_node(_p BYTES_DB_HELD_HOME)
    if(_p)
        arts_add_test(db_held_bytes_linger_1n_20w RECORDS 1
            RECORD_CHECK record_history.cmake
                0:BYTES_DB_HELD_HOME:entries=5..100000
                0:BYTES_DB_HELD_HOME:some=${_8m}
            COMMAND db_held_bytes linger)
        arts_test_properties(db_held_bytes_linger_1n_20w PROPERTIES
            LABELS "single_node" TIMEOUT 30 RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};counter_capture_interval=20"
            PASS_REGULAR_EXPRESSION "PASS: db_held_bytes"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endif()
    unset(_p)
    unset(_home)
    # Two ranks: rank 0 holds its eight blocks throughout, and what the last
    # rank holds at the end is its arm's own.  On the validation, invalidation
    # and exclusion arms it keeps a copy of each block; under FLUSH an
    # acquisition's private copy is returned at its EDT's end.  After the
    # destroys, a rank with one progress thread dispatches one sender's
    # messages in the order they were sent (the transport stamps no per-sender
    # sequence), so each rank handled them before the end reached it and holds
    # nothing; with two progress threads the end can overtake a destroy's
    # round, whose bytes are then still held.
    #
    # `mixed`: rank 0 holds four blocks of its own and six copies when its
    # reader ends the run, after having returned four of eight of its own (or
    # fewer of them, where the end's order leaves a destroy unhandled).
    if(ARTS_VALIDITY STREQUAL "FLUSH")
        set(_far_kept 0)
    else()
        set(_far_kept ${_8m})
    endif()
    set(_two 0:BYTES_DB_HELD_COPY=0 1:BYTES_DB_HELD_HOME=0)
    set(_mixed 0:BYTES_DB_HELD_COPY=${_6m} 1:BYTES_DB_HELD_HOME=${_6m}
               1:BYTES_DB_HELD_COPY=0)
    foreach(_v 2n_9w_1p 2n_8w_2p)
        arts_test_cfg(_cfg ${_v})
        if(_v STREQUAL "2n_9w_1p")
            set(_end 0:BYTES_DB_HELD_HOME=0 1:BYTES_DB_HELD_COPY=0)
            set(_mixed_end 0:BYTES_DB_HELD_HOME=${_4m})
        else()
            set(_end 0:BYTES_DB_HELD_HOME=0..${_8m}
                     1:BYTES_DB_HELD_COPY=0..${_far_kept})
            set(_mixed_end 0:BYTES_DB_HELD_HOME=${_4m}..${_8m})
        endif()
        arts_add_multinode_test(db_held_bytes_keep_${_v} RECORDS 2
            RECORD_CHECK record_values.cmake ${_two}
                0:BYTES_DB_HELD_HOME=${_8m} 1:BYTES_DB_HELD_COPY=${_far_kept}
            COMMAND db_held_bytes keep)
        arts_add_multinode_test(db_held_bytes_destroy_${_v} RECORDS 2
            RECORD_CHECK record_values.cmake ${_two} ${_end}
            COMMAND db_held_bytes destroy)
        arts_add_multinode_test(db_held_bytes_mixed_${_v} RECORDS 2
            RECORD_CHECK record_values.cmake ${_mixed} ${_mixed_end}
            COMMAND db_held_bytes mixed)
        arts_test_properties(db_held_bytes_keep_${_v}
            db_held_bytes_destroy_${_v} db_held_bytes_mixed_${_v} PROPERTIES
            LABELS "multinode" TIMEOUT 60 RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION "PASS: db_held_bytes"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
    foreach(_u _two _mixed _end _mixed_end _far_kept _4m _6m _8m _16m)
        unset(${_u})
    endforeach()
endif()
unset(_c)

# db_first_users_at_once: all workers of rank 0 are the first users of one
# 128 MiB block, which is homed there or on another rank
# (tests/ocr/db_first_users_at_once.c).  What a rank's pool has mapped at the
# run's end stays below two blocks: a mapping made for a block stays mapped when
# its buffer is given back.  Under FLUSH an EDT off the home writes a copy of its
# own, so there only the home's first users share one.
arts_counters_captured(_c BYTES_POOL_MAPPED)
if(_c)
    arts_test_cfg(_cfg 1n_20w)
    arts_add_test(db_first_users_at_once_1n_20w RECORDS 1
        RECORD_CHECK record_values.cmake 0:BYTES_POOL_MAPPED=0..268435455
        COMMAND db_first_users_at_once 0)
    arts_test_properties(db_first_users_at_once_1n_20w PROPERTIES
        LABELS "single_node" TIMEOUT 60 RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg}"
        PASS_REGULAR_EXPRESSION "PASS: db_first_users_at_once"
        FAIL_REGULAR_EXPRESSION "FAIL:")
    foreach(_h 0 1)
        if(_h EQUAL 1 AND ARTS_VALIDITY STREQUAL "FLUSH")
            continue()
        endif()
        foreach(_v 2n_9w_1p 2n_8w_2p)
            set(_t db_first_users_at_once_h${_h}_${_v})
            arts_test_cfg(_cfg ${_v})
            arts_add_multinode_test(${_t} RECORDS 2
                RECORD_CHECK record_values.cmake
                    0:BYTES_POOL_MAPPED=0..268435455
                    1:BYTES_POOL_MAPPED=0..268435455
                COMMAND db_first_users_at_once ${_h})
            arts_test_properties(${_t} PROPERTIES
                LABELS "multinode" TIMEOUT 60 RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "ARTS_CONFIG=${_cfg}"
                PASS_REGULAR_EXPRESSION "PASS: db_first_users_at_once"
                FAIL_REGULAR_EXPRESSION "FAIL:")
        endforeach()
    endforeach()
    unset(_t)
endif()
unset(_c)

# db_copies_go: a copy another rank's write made stale gives its bytes back
# (tests/ocr/db_copies_go.c).  Under INV a round tells each rank its copy is
# dead, so at the end no rank holds a byte of a block homed elsewhere.  The bytes
# go behind the ack that lets the run end: where a rank has two progress threads,
# one can write the record while the other has the last block still to give back.
if(ARTS_VALIDITY STREQUAL "INV")
    add_arts_test(db_copies_go)
    arts_counters_captured(_c BYTES_DB_HELD_COPY)
    foreach(_v ${ARTS_TEST_MULTINODE_VARIANTS})
        string(REGEX MATCH "^[0-9]+" _n ${_v})
        set(_record "")
        if(_c)
            set(_record RECORDS ${_n} RECORD_CHECK record_values.cmake)
            math(EXPR _last "${_n} - 1")
            set(_most 0)
            if(_v MATCHES "_2p$")
                set(_most 0..262144)
            endif()
            foreach(_r RANGE ${_last})
                list(APPEND _record ${_r}:BYTES_DB_HELD_COPY=${_most})
            endforeach()
            unset(_most)
        endif()
        arts_test_cfg(_cfg ${_v})
        arts_add_multinode_test(db_copies_go_${_v} ${_record}
            COMMAND db_copies_go)
        arts_test_properties(db_copies_go_${_v} PROPERTIES
            LABELS "multinode;coherence_stress" TIMEOUT 60
            RESOURCE_LOCK "arts_runtime" ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION "PASS: db_copies_go"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
    unset(_c)
    unset(_record)
endif()

# A dependence satisfied with NULL_GUID keeps its read or write mode: the
# acquire phase skips the slot, and so does the EDT's release, which tests
# for NULL_GUID.  No cell sees such a slot, so the reference tree runs it; on
# several ranks the NULL_GUID satisfies arrive from another rank.
if(ARTS_TEST_REFERENCE_TREE)
register_single_node_test(edt_null_guid_db_mode TIMEOUT 30)
register_multinode_test(edt_null_guid_db_mode TIMEOUT 60)
foreach(_t edt_null_guid_db_mode edt_null_guid_db_mode_2n_9w_1p
        edt_null_guid_db_mode_4n_4w_1p edt_null_guid_db_mode_2n_8w_2p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: edt_null_guid_db_mode"
        FAIL_REGULAR_EXPRESSION "FAIL:")
endforeach()
endif()

# The typed registrations on an event, where the entry called states what the
# dependent is and that statement travels to the event's home: every pairing
# of a home for the event (the calling rank or another), a dependent (an EDT
# in each access mode, an event) and a time of registration.  No cell compiles
# an event or an EDT's dependence slots differently, so the reference tree
# runs it; two progress threads take a registration and its event's satisfy in
# either order.  Its shutdown is quiescent, and a second delivery to a
# checker that has completed stays parked, so a marker of the teardown's walk
# fails it.
if(ARTS_TEST_REFERENCE_TREE)
register_single_node_test(event_typed_dependence TIMEOUT 30)
register_multinode_test(event_typed_dependence TIMEOUT 60)
foreach(_t event_typed_dependence event_typed_dependence_2n_9w_1p
        event_typed_dependence_4n_4w_1p event_typed_dependence_2n_8w_2p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: event_typed_dependence"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# The dependence entries end the run on a pair they cannot serve, each with
# its own line: the polymorphic entry on a destination that is neither an EDT
# nor an event, under each kind of source, and on an odd source that is no
# event (an EDT's GUID, an odd value); a typed entry on a source that is no
# event and on a destination that is not what the entry names.  The check
# runs in the caller, before anything is satisfied or sent, so one rank states
# it.
# arts_add_dependence_refusals(<entry> <error clause> <source>-<destination>...)
function(arts_add_dependence_refusals entry clause)
    arts_test_cfg(_cfg 1n_20w)
    if(entry STREQUAL "polymorphic")
        set(_prefix add_dependence_refused)
    else()
        set(_prefix add_dependence_${entry}_refused)
    endif()
    foreach(_pair IN LISTS ARGN)
        string(REPLACE "-" "_to_" _name ${_prefix}_${_pair})
        arts_add_test(${_name} STATUS 1
                      COMMAND add_dependence_refused ${entry} ${_pair})
        set_tests_properties(${_name} PROPERTIES
            LABELS "single_node"
            TIMEOUT 30
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION
            "dependence from [0-9]+ to [0-9]+ \\(slot 3\\): ${clause}"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
endfunction()
arts_add_dependence_refusals(polymorphic
    "the destination is neither an EDT nor an event"
    null-null null-db db-null db-db event-null event-db)
arts_add_dependence_refusals(polymorphic
    "the source is an odd word that names no event"
    oddvalue-edt edt-edt edt-event)
arts_add_dependence_refusals(to_edt "the source is not an event"
    null-edt db-edt edt-edt)
arts_add_dependence_refusals(to_edt "the destination is not an EDT"
    event-null event-db event-event)
arts_add_dependence_refusals(try "the source is not an event"
    null-edt db-edt edt-edt)
arts_add_dependence_refusals(try "the destination is not an EDT"
    event-null event-db event-event)
arts_add_dependence_refusals(to_event "the source is not an event"
    null-event db-event edt-event)
arts_add_dependence_refusals(to_event "the destination is not an event"
    event-null event-db event-edt)

# A source with its lowest bit clear is a value for arts_add_dependence, to an
# EDT's slot and to an event whose dependent reads it, whatever its other bits.
register_single_node_test(add_dependence_value_source TIMEOUT 30)
register_multinode_test(add_dependence_value_source TIMEOUT 60
                        VARIANTS 2n_9w_1p)
foreach(_t add_dependence_value_source add_dependence_value_source_2n_9w_1p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: add_dependence_value_source"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# NULL_GUID names no EDT and no event: every entry that takes one returns
# without routing, sending or parking anything, on every rank, and the run
# ends quiescent.  A call that reached the transport is refused there.
register_single_node_test(null_guid_names_nothing TIMEOUT 30)
register_multinode_test(null_guid_names_nothing TIMEOUT 60 VARIANTS 2n_9w_1p)
foreach(_t null_guid_names_nothing null_guid_names_nothing_2n_9w_1p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: null_guid_names_nothing"
        FAIL_REGULAR_EXPRESSION
        "FAIL:;QUIESCENCE-DEBUG:;Cannot send to rank")
endforeach()

# The try of a channel: its answer is the oldest unmatched satisfy in the try's
# mode, or NULL_GUID in DB_MODE_SCALAR with nothing left on the channel, decided
# in the one arrival order of the channel's home.  The lock and the semaphore
# drive the same decision from setters, testers and holders on every rank, the
# fuzz variants with two progress threads.  Their shutdowns are quiescent, so a
# marker of the teardown's walk fails them.
register_single_node_test(event_channel_try TIMEOUT 30)
register_multinode_test(event_channel_try TIMEOUT 60)
register_single_node_test(event_channel_lock TIMEOUT 60)
register_multinode_test(event_channel_lock TIMEOUT 120)
register_single_node_test(event_channel_semaphore TIMEOUT 60)
register_multinode_test(event_channel_semaphore TIMEOUT 120)
if(ARTS_DEBUG_INJECTION)
    arts_test_cfg(_cfg 2n_8w_2p)
    foreach(_p event_channel_lock event_channel_semaphore)
        arts_add_multinode_test(${_p}_2n_8w_2p_fuzz COMMAND ${_p})
        arts_test_properties(${_p}_2n_8w_2p_fuzz PROPERTIES
            LABELS "multinode"
            TIMEOUT 240
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_SCHED_FUZZ=25")
    endforeach()
endif()
foreach(_p event_channel_try event_channel_lock event_channel_semaphore)
    set(_variants ${_p} ${_p}_2n_9w_1p ${_p}_4n_4w_1p ${_p}_2n_8w_2p)
    if(ARTS_DEBUG_INJECTION AND NOT _p STREQUAL "event_channel_try")
        list(APPEND _variants ${_p}_2n_8w_2p_fuzz)
    endif()
    arts_test_properties(${_variants} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: ${_p}"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# event_chain_long <mode>: a chain of 50,000 linked events -- latches,
# channels, the two in turn, a chain whose second link is registered on its
# fired head, rows of latches, nested task groups -- is delivered with a
# bounded stack, on one rank by the triggering EDT's worker and on two by the
# progress thread of the chain's home (the groups' chain is built by EDTs of
# one rank); order: words satisfied in turn on a chain of channels leave it in
# that order (one rank: the transport keeps no order between messages).
set(_timeout 60)
if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
    set(_timeout 300)
endif()
foreach(_m simple channel mixed late wide group order)
    arts_test_cfg(_cfg 1n_20w)
    arts_add_test(event_chain_long_${_m} COMMAND event_chain_long ${_m})
    set_tests_properties(event_chain_long_${_m} PROPERTIES
        LABELS "single_node"
        TIMEOUT ${_timeout}
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg}")
    set(_tests event_chain_long_${_m})
    if(NOT _m MATCHES "^(group|order)$")
        arts_test_cfg(_cfg 2n_9w_1p)
        arts_add_multinode_test(event_chain_long_${_m}_2n_9w_1p
                                COMMAND event_chain_long ${_m})
        arts_test_properties(event_chain_long_${_m}_2n_9w_1p PROPERTIES
            LABELS "multinode"
            TIMEOUT ${_timeout}
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}")
        list(APPEND _tests event_chain_long_${_m}_2n_9w_1p)
    endif()
    arts_test_properties(${_tests} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: event_chain_long ${_m}"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# A try of an event that is no channel is fatal at the event's home: in the
# caller's own process on one rank, and on two in the last rank, whose exit the
# spawner reports.
register_single_node_test(event_try_refused_at_home TIMEOUT 30 STATUS 1)
set_tests_properties(event_try_refused_at_home PROPERTIES
    PASS_REGULAR_EXPRESSION
    "dependence from [0-9]+ to [0-9]+ \\(slot 3\\): the event is not a channel")
register_multinode_test(event_try_refused_at_home TIMEOUT 30 STATUS 1
                        VARIANTS 2n_9w_1p)
arts_test_properties(event_try_refused_at_home_2n_9w_1p PROPERTIES
    PASS_REGULAR_EXPRESSION
    "dependence from [0-9]+ to [0-9]+ \\(slot 3\\): the event is not a channel")
endif()

# db_word_names_no_block: a word that names no data block, in a slot that takes
# a block's name and as the argument of a destroy.  A word whose home is no
# rank of the run ends the run at the acquire or the destroy with a line naming
# the word; a word homed on a rank of the run finds no block there, which is an
# early message of a block that may yet be created: the acquire or the destroy
# parks on the route slot of the word's start and the call returns, the run
# goes on and nothing runs (the shapes that read the park register where the
# injection hooks are compiled, and end with status 0 once they saw it).  A
# slot's word is given by a satisfy and by the EDT's creation, which end the
# same way; a
# destroy of NULL_GUID warns and the run goes on; a release, downgrade or
# publish of the word 1 by an EDT whose RW slot holds NULL_GUID acts on no hold
# and leaves the slot as it was.  The shared acquire and destroy code is the
# same in every cell, so the reference tree runs it.
if(ARTS_TEST_REFERENCE_TREE)
    add_arts_test(db_word_names_no_block)
    arts_test_cfg(_cfg 1n_20w)
    set(_no_home "names no data block \\(its home is no rank of this run\\)")
    set(_shapes
        "destroy_value|1|destroy_value|arts_db_destroy: 42 ${_no_home}"
        "destroy_null|0|destroy_null|arts_db_destroy called with NULL_GUID.*PASS: db_word_names_no_block destroy_null"
        "hold_null_slot_release|0|hold_null_slot_release|PASS: db_word_names_no_block hold_null_slot_release"
        "hold_null_slot_downgrade|0|hold_null_slot_downgrade|PASS: db_word_names_no_block hold_null_slot_downgrade"
        "hold_null_slot_publish|0|hold_null_slot_publish|PASS: db_word_names_no_block hold_null_slot_publish")
    # A word with no home, given by a satisfy and by the EDT's creation: the
    # same line ends the run.
    foreach(_route satisfied given)
        foreach(_mode "ro|1" "rw|2")
            string(REPLACE "|" ";" _mode "${_mode}")
            list(GET _mode 0 _name)
            list(GET _mode 1 _number)
            foreach(_word 1 2 42 63)
                list(APPEND _shapes "slot_${_word}_${_name}_${_route}|1|slot ${_word} ${_name} ${_route}|EDT [0-9]+ slot 0: ${_word} in mode ${_number} ${_no_home}")
            endforeach()
            list(APPEND _shapes "slot_past_run_${_name}_${_route}|1|slot past_run ${_name} ${_route}|EDT [0-9]+ slot 0: [0-9]+ in mode ${_number} ${_no_home}")
        endforeach()
    endforeach()
    foreach(_row IN LISTS _shapes)
        string(REPLACE "|" ";" _parts "${_row}")
        list(GET _parts 0 _case)
        list(GET _parts 1 _status)
        list(GET _parts 2 _args)
        list(GET _parts 3 _pass)
        separate_arguments(_args)
        set(_fail "FAIL:")
        if(_case STREQUAL "destroy_null" OR _case MATCHES "^hold_null_slot_")
            set(_fail "FAIL:;QUIESCENCE-DEBUG:;Cannot send to rank")
        endif()
        arts_add_test(db_word_names_no_block_${_case} STATUS ${_status}
                      COMMAND db_word_names_no_block ${_args})
        set_tests_properties(db_word_names_no_block_${_case} PROPERTIES
            LABELS "single_node"
            TIMEOUT 30
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION "${_pass}"
            FAIL_REGULAR_EXPRESSION "${_fail}")
    endforeach()
    unset(_shapes)
    unset(_no_home)
    # The shapes that park: the program reads the parked message with
    # arts_ooo_debug_parked (the injection hooks), so no Release tree runs
    # them.  The parked message, and in the acquire's shape the admitted EDT,
    # are work the end leaves undone, so the end is not quiescent: where the
    # teardown's walk runs (the teardown at log level 3) its count line, with
    # no violation, is read beside the program's verdict in either order; a
    # violation and every skip form fail the run.
    if(ARTS_DEBUG_INJECTION)
        set(_cases destroy_event_home)
        foreach(_route satisfied given)
            foreach(_name ro rw)
                list(APPEND _cases slot_event_${_name}_${_route}
                    slot_edt_${_name}_${_route})
            endforeach()
        endforeach()
        foreach(_case IN LISTS _cases)
            set(_args ${_case})
            if(_case MATCHES "^slot_")
                string(REPLACE "_" ";" _args "${_case}")
            endif()
            set(_pass "PASS: db_word_names_no_block ${_case}")
            if(ARTS_DEBUG_TEARDOWN AND ARTS_LOG_LEVEL GREATER_EQUAL 3)
                if(_case MATCHES "^slot_")
                    set(_admitted 1)
                else()
                    set(_admitted 0)
                endif()
                set(_walk
                    "QUIESCENCE-DEBUG: 0 violation\\(s\\) \\(shutdown left undone: queued_edts=0 ooo=1 admitted_edts=${_admitted} queued_ops=0\\)")
                set(_pass "(${_pass}.*${_walk}|${_walk}.*${_pass})")
                unset(_walk)
                unset(_admitted)
            endif()
            arts_add_test(db_word_names_no_block_${_case} STATUS 0
                          COMMAND db_word_names_no_block ${_args})
            set_tests_properties(db_word_names_no_block_${_case} PROPERTIES
                LABELS "single_node"
                TIMEOUT 60
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "ARTS_CONFIG=${_cfg}"
                PASS_REGULAR_EXPRESSION "${_pass}"
                FAIL_REGULAR_EXPRESSION
                "FAIL:;QUIESCENCE-DEBUG: ([1-9]|[^0-9 ]);teardown skipped: (origin|the node|[0-9]+ thread\\(s\\) (stopped mid-transition|still running))")
        endforeach()
        unset(_pass)
    endif()
endif()

# db_name_class_full: the largest size class holds one name per rank, so the
# second create of that length on one rank, whose first block is still alive,
# ends the run with the class's own error, which names the class, its byte
# range and stride, the rank and EDT of the create and the class's census (one
# name, in use, none handed out).  Neither block takes a buffer
# (ARTS_DB_PROP_NO_ACQUIRE).  The allocator is the same in every cell.
if(ARTS_TEST_REFERENCE_TREE)
    add_arts_test(db_name_class_full)
    register_single_node_test(db_name_class_full STATUS 1 TIMEOUT 60)
    set_tests_properties(db_name_class_full PROPERTIES
        PASS_REGULAR_EXPRESSION
        "arts_db_create: no name of size class 1022 \\(blocks of 4191888080897\\.\\.4260607557632 bytes, stride 4260607557632\\) is free on rank 0.*for a create on rank 0 in EDT [0-9]+: the class has 1 names on rank 0..*0 free on rank 0, 1 in use.*, or leased to other ranks.*share per rank k_c = 0 \\(F = [0-9]+, R = 1\\)"
        FAIL_REGULAR_EXPRESSION "FAIL:")
endif()

# db_name_quarantine_catches: a block's name, once its destroy ended and the
# creating thread made another block of the class, is not that block's: a task
# that names the destroyed block reaches the block's home, which holds no block
# under the name, and its acquire parks on the name's route slot instead of
# being served by the next block of the class.  The name is kept out of use by
# the name quarantine's ring, so a tree with it runs the test (the reference
# tree and its sanitizer twins); the program reads the parked acquire with
# arts_ooo_debug_parked, so the tree has the injection hooks too, and ends the
# run with status 0 once it saw the park.  The parked acquire and the task it
# belongs to are work the end leaves undone, so the end is not quiescent:
# where the teardown's walk runs (the teardown at log level 3) its count line,
# with no violation, is read beside the program's verdict in either order; a
# violation and every skip form fail the run.
if(ARTS_TEST_REFERENCE_TREE AND ARTS_DEBUG_DB_NAME_QUARANTINE AND
   ARTS_DEBUG_INJECTION)
    add_arts_test(db_name_quarantine_catches)
    register_single_node_test(db_name_quarantine_catches TIMEOUT 60)
    set(_quarantine_pass "PASS: db_name_quarantine_catches")
    if(ARTS_DEBUG_TEARDOWN AND ARTS_LOG_LEVEL GREATER_EQUAL 3)
        set(_quarantine_walk
            "QUIESCENCE-DEBUG: 0 violation\\(s\\) \\(shutdown left undone: queued_edts=0 ooo=1 admitted_edts=1 queued_ops=0\\)")
        set(_quarantine_pass
            "(${_quarantine_pass}.*${_quarantine_walk}|${_quarantine_walk}.*${_quarantine_pass})")
        unset(_quarantine_walk)
    endif()
    set_tests_properties(db_name_quarantine_catches PROPERTIES
        PASS_REGULAR_EXPRESSION "${_quarantine_pass}"
        FAIL_REGULAR_EXPRESSION
        "FAIL:;QUIESCENCE-DEBUG: ([1-9]|[^0-9 ]);teardown skipped: (origin|the node|[0-9]+ thread\\(s\\) (stopped mid-transition|still running))")
    unset(_quarantine_pass)
endif()

# db_word_past_length: a word that names a byte past its block's length ends
# the run, at every entry that takes a block's word.  The check is a Debug
# assertion in the code every cell shares, so the reference Debug tree runs
# it; slot_last is the control that a word on the last byte is accepted.
if(ARTS_TEST_REFERENCE_TREE AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(_past "data block [0-9]+: word [0-9]+ names byte")
    set(_shapes
        "slot|1|${_past} 100, past the block's 100 bytes \\(an acquire\\)"
        "release|1|${_past} 100, past the block's 100 bytes \\(arts_db_release\\)"
        "downgrade|1|${_past} 100, past the block's 100 bytes \\(arts_db_downgrade_release\\)"
        "publish|1|${_past} 100, past the block's 100 bytes \\(arts_db_publish\\)"
        "destroy|1|${_past} 100, past the block's 100 bytes \\(arts_db_destroy\\)"
        "zero_slot|1|${_past} 1, past the block's 0 bytes \\(an acquire\\)"
        "zero_release|1|${_past} 1, past the block's 0 bytes \\(arts_db_release\\)"
        "gpu_alias|1|${_past} 100, past the block's 100 bytes \\(an acquire\\)"
        "slot_last|0|PASS: db_word_past_length slot_last")
    set(_dep_what release arts_db_release downgrade arts_db_downgrade_release
                  publish arts_db_publish destroy arts_db_destroy)
    foreach(_m ro rw)
        foreach(_c release downgrade publish destroy)
            list(FIND _dep_what ${_c} _i)
            math(EXPR _i "${_i} + 1")
            list(GET _dep_what ${_i} _w)
            list(INSERT _shapes 0 "dep_${_m}_${_c}|1|${_past} 100, past the block's 100 bytes \\(${_w}\\)")
        endforeach()
    endforeach()
    foreach(_row IN LISTS _shapes)
        string(REPLACE "|" ";" _parts "${_row}")
        list(GET _parts 0 _case)
        list(GET _parts 1 _status)
        list(GET _parts 2 _pass)
        add_arts_test(db_word_past_length_${_case} SOURCE db_word_past_length)
        register_single_node_test(db_word_past_length_${_case}
                                  STATUS ${_status} TIMEOUT 30 ARGS ${_case})
        set_tests_properties(db_word_past_length_${_case} PROPERTIES
            PASS_REGULAR_EXPRESSION "${_pass}"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
    unset(_shapes)
    unset(_past)
endif()

# The no-hint EDT placement by creation depth: judged creations of N EDTs at
# every kind of level (a spread one, a CURRENT_RANK chain, an explicit rank, a
# reserved GUID, a chain and a creation that set same_depth)
# under each bound, judged by the set of ranks they ran on.  No
# cell compiles the create path or the descriptor differently.  A variant sets
# the key through its environment and passes the same value as the program's
# argument; the unset variant removes it, so a value exported in the shell
# cannot reach it.  Stealing is off: it may run an EDT on another rank than the
# one it was placed on.
if(ARTS_TEST_REFERENCE_TREE)
arts_test_cfg(_cfg 1n_20w)
arts_add_test(edt_spread_depth_1n_20w COMMAND edt_spread_depth unbounded)
arts_test_properties(edt_spread_depth_1n_20w PROPERTIES
    LABELS "single_node"
    TIMEOUT 30
    RESOURCE_LOCK "arts_runtime"
    ENVIRONMENT "ARTS_CONFIG=${_cfg}"
    ENVIRONMENT_MODIFICATION
        "nohint_edt_spread_depth=unset:;edt_steal=unset:"
    PASS_REGULAR_EXPRESSION "PASS: edt_spread_depth"
    FAIL_REGULAR_EXPRESSION "FAIL")
foreach(_v 2n_9w_1p 4n_4w_1p)
    arts_test_cfg(_cfg ${_v})
    foreach(_d unset 0 1 2 3)
        set(_name edt_spread_depth_${_d}_${_v})
        if(_d STREQUAL "unset")
            set(_arg unbounded)
        else()
            set(_arg ${_d})
        endif()
        arts_add_multinode_test(${_name} COMMAND edt_spread_depth ${_arg})
        arts_test_properties(${_name} PROPERTIES
            LABELS "multinode"
            TIMEOUT 60
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION "PASS: edt_spread_depth"
            FAIL_REGULAR_EXPRESSION "FAIL")
        if(_d STREQUAL "unset")
            arts_test_properties(${_name} PROPERTIES
                ENVIRONMENT_MODIFICATION
                    "nohint_edt_spread_depth=unset:;edt_steal=unset:")
        else()
            arts_test_properties(${_name} APPEND PROPERTIES
                ENVIRONMENT "nohint_edt_spread_depth=${_d}"
                ENVIRONMENT_MODIFICATION "edt_steal=unset:")
        endif()
    endforeach()
endforeach()
endif()

# edt_rotation_one_rank: on one rank, a creation that names no rank leaves the
# node's rotation over the ranks untouched (tests/unit/edt_rotation_one_rank.c).
# No cell compiles the placement differently.  The key stays unset, so every
# creation is below the spread bound.
if(ARTS_TEST_REFERENCE_TREE)
arts_test_cfg(_cfg 1n_20w)
arts_add_test(edt_rotation_one_rank COMMAND edt_rotation_one_rank)
arts_test_properties(edt_rotation_one_rank PROPERTIES
    LABELS "single_node"
    TIMEOUT 30
    RESOURCE_LOCK "arts_runtime"
    ENVIRONMENT "ARTS_CONFIG=${_cfg}"
    ENVIRONMENT_MODIFICATION "nohint_edt_spread_depth=unset:"
    PASS_REGULAR_EXPRESSION "PASS: edt_rotation_one_rank"
    FAIL_REGULAR_EXPRESSION "FAIL")
endif()

# rank_threads: ranks that run different numbers of threads, by the lists of
# worker_threads and progress_threads (tests/unit/rank_threads.c).  CPUs counted
# from a rank's own threads times the ranks below it would be another's too in
# `falling`, and past the last in `last_large`.  No cell compiles any of it
# differently.
if(ARTS_TEST_REFERENCE_TREE)
foreach(_case "even|4n_4w_1p|4|4+1,4+1,4+1,4+1|4(x4)|1"
              "falling|4n_4w_1p|3|9+1,3+1,1+1|9,3,1|1(x3)"
              "last_large|1n_20w|3|1+1,1+1,15+1|1(x2),15|1"
              "progress|4n_4w_1p|3|7+2,4+1,1+2|7,4,1|2,0,2(x1)"
              "scaled|2n_9w_1p|2|4+1,8+1|4,8|1,1")
    string(REPLACE "|" ";" _case "${_case}")
    list(GET _case 0 _name)
    list(GET _case 1 _cfg)
    list(GET _case 2 _ranks)
    list(GET _case 3 _counts)
    list(GET _case 4 _workers)
    list(GET _case 5 _progress)
    arts_test_cfg(_cfg ${_cfg})
    arts_add_multinode_test(rank_threads_${_name}_${_ranks}n
                            COMMAND rank_threads ${_counts})
    arts_test_properties(rank_threads_${_name}_${_ranks}n PROPERTIES
        LABELS "multinode"
        TIMEOUT 60
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};node_count=${_ranks};worker_threads=${_workers};progress_threads=${_progress}"
        ENVIRONMENT_MODIFICATION "nohint_edt_spread_depth=unset:"
        PASS_REGULAR_EXPRESSION "PASS: rank_threads: ${_ranks} ranks"
        FAIL_REGULAR_EXPRESSION "FAIL:")
endforeach()
# One rank turns its progress threads into workers; its lists name one rank.
arts_test_cfg(_cfg 1n_20w)
arts_add_test(rank_threads_1n COMMAND rank_threads 20+0)
arts_test_properties(rank_threads_1n PROPERTIES
    LABELS "single_node"
    TIMEOUT 30
    RESOURCE_LOCK "arts_runtime"
    ENVIRONMENT "ARTS_CONFIG=${_cfg};worker_threads=18(x1);progress_threads=2(x1)"
    ENVIRONMENT_MODIFICATION "nohint_edt_spread_depth=unset:"
    PASS_REGULAR_EXPRESSION "PASS: rank_threads: 1 ranks, 20 workers"
    FAIL_REGULAR_EXPRESSION "FAIL:")
# The same under Slurm's environment, where the rank's thread count is the
# variable's and the worker list has no effect.
arts_add_test(rank_threads_slurm_1n COMMAND rank_threads 20+0)
arts_test_properties(rank_threads_slurm_1n PROPERTIES
    LABELS "single_node"
    TIMEOUT 30
    RESOURCE_LOCK "arts_runtime"
    ENVIRONMENT "ARTS_CONFIG=${_cfg};SLURM_NNODES=1;SLURM_PROCID=0;SLURM_STEP_NODELIST=localhost;SLURM_CPUS_PER_TASK=20;worker_threads=3(x1);progress_threads=1(x1)"
    ENVIRONMENT_MODIFICATION "nohint_edt_spread_depth=unset:"
    PASS_REGULAR_EXPRESSION "PASS: rank_threads: 1 ranks, 20 workers"
    FAIL_REGULAR_EXPRESSION "FAIL:")
# A rank above the number of ranks ends the run.
foreach(_v 1n_20w 2n_9w_1p)
    set(_ranks 2)
    set(_name rank_threads_above_2n)
    arts_test_cfg(_cfg ${_v})
    if(_v STREQUAL "1n_20w")
        set(_ranks 1)
        set(_name rank_threads_above_1n)
        arts_add_test(${_name} STATUS 1 COMMAND rank_threads above)
        set(_label single_node)
    else()
        arts_add_multinode_test(${_name} STATUS 1 COMMAND rank_threads above)
        set(_label multinode)
    endif()
    math(EXPR _above "${_ranks} + 1")
    arts_test_properties(${_name} PROPERTIES
        LABELS "${_label}"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg}"
        PASS_REGULAR_EXPRESSION "arts_get_first_worker: rank ${_above} is above the run's ${_ranks} rank"
        FAIL_REGULAR_EXPRESSION "FAIL:")
endforeach()
unset(_above)
unset(_ranks)
# A run the process that starts the ranks refuses, before any rank starts:
# threads that do not fit the CPUs it may run on (`alike`: half of them and one
# more each; `sum`: one rank alone would fit beside anything; `own`: one rank
# alone does not), and lists of another length than the run.
arts_test_cfg(_cfg 2n_9w_1p)
set(_sum "\\[ERROR\\] launcher=local: .* the run's 2 ranks, [0-9]+ together, exceed the [0-9]+ CPUs .*: lower worker_threads, progress_threads or node_count")
foreach(_case "alike|\$((c / 2))|${_sum}"
              "sum|1,\$((c - 2))|${_sum}"
              "own|1,\$c|${_sum}"
              "length|4(x3)|\\[ERROR\\] worker_threads='4\\(x3\\)' lists 3 rank\\(s\\), but the run has 2")
    string(REPLACE "|" ";" _case "${_case}")
    list(GET _case 0 _how)
    list(GET _case 1 _workers)
    list(GET _case 2 _line)
    arts_add_multinode_test(rank_threads_refused_${_how}_2n
        COMMAND ${ARTS_SPAWNER_DRIVER} --want 1 --bound-ms 16000
                --bound-from launch
                --lines "${_line}" 1 1
                --lines "spawner: rank" 0 0
                --lines "ARTS_MESH_FAILED" 0 0
                -- bash -c "c=$(nproc) && worker_threads=\"${_workers}\" exec $<TARGET_FILE:rank_threads> refused")
    arts_test_properties(rank_threads_refused_${_how}_2n PROPERTIES
        LABELS "multinode"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_STARTUP_TIMEOUT_S=20"
        FAIL_REGULAR_EXPRESSION "FAIL:")
endforeach()
unset(_how)
unset(_sum)
# A rank whose own threads are too many ends with 1 and its error.
arts_test_cfg(_cfg 1n_20w)
arts_add_test(rank_threads_refused_1n STATUS 1 COMMAND rank_threads above)
arts_test_properties(rank_threads_refused_1n PROPERTIES
    LABELS "single_node"
    TIMEOUT 30
    RESOURCE_LOCK "arts_runtime"
    ENVIRONMENT "ARTS_CONFIG=${_cfg};worker_threads=4000"
    PASS_REGULAR_EXPRESSION "Rank 0: PU range .0\\.\\.4000\\) exceeds available PUs \\([0-9]+\\): lower worker_threads or progress_threads"
    FAIL_REGULAR_EXPRESSION "FAIL:;arts_get_first_worker")

# status_asks_workers: the program's exit status asks for the run's workers
# (tests/ocr/status_asks_workers.c), when a rank's end begins and again as the
# process ends, after the teardown where a tree has one; and where rank 1 ends
# before the ranks have told each other their counts, so that the others end
# with 75 and their lines, as without it.
register_single_node_test(status_asks_workers TIMEOUT 30)
set_tests_properties(status_asks_workers PROPERTIES
    PASS_REGULAR_EXPRESSION "STATUS_ASKS: 20 workers.*STATUS_ASKS: 20 workers"
    FAIL_REGULAR_EXPRESSION "FAIL STATUS_ASKS;STATUS_ASKS: 0")
register_multinode_test(status_asks_workers TIMEOUT 60 VARIANTS 2n_9w_1p)
arts_test_properties(status_asks_workers_2n_9w_1p PROPERTIES
    PASS_REGULAR_EXPRESSION "STATUS_ASKS: 18 workers.*STATUS_ASKS: 18 workers"
    FAIL_REGULAR_EXPRESSION "FAIL STATUS_ASKS;STATUS_ASKS: 0")
if(ARTS_DEBUG_INJECTION)
    arts_test_cfg(_cfg 4n_4w_1p)
    foreach(_step connect fabric)
        arts_add_multinode_test(status_asks_workers_exit_${_step}_3n
            COMMAND ${ARTS_SPAWNER_DRIVER} --want 75
                    --lines "ARTS_MESH_FAILED rank=[02] .* phase=(connect|hangup) missing=[0-9,]+ " 2 2
                    --lines "STATUS_ASKS: 0 workers" 3 99
                    --lines "STATUS_ASKS: [1-9]" 0 0
                    -- $<TARGET_FILE:status_asks_workers>)
        arts_test_properties(status_asks_workers_exit_${_step}_3n PROPERTIES
            LABELS "multinode"
            TIMEOUT 90
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};node_count=3;ARTS_STARTUP_TIMEOUT_S=10;ARTS_MESH_FAULT=1:exit:${_step}"
            ARTS_RANK_STATUSES "1;75"
            FAIL_REGULAR_EXPRESSION "FAIL STATUS_ASKS")
    endforeach()
    unset(_step)
endif()
endif()

# The counters of an EDT's creation on a fixed creation tree of 22 EDTs, all
# created on rank 0: slots, placement, depth, and the satisfies that carry
# NULL_GUID.  The tree's one unhinted creation below depth 1 takes the rotation
# with no bound and the creating rank at bound 1; on two ranks, where the bound
# is 1, two creations are made for rank 1 and rank 1 creates nothing.  No cell
# compiles the create path differently.
if(ARTS_TEST_REFERENCE_TREE)
arts_counters_captured(_c
    NUM_EDT_CREATE NUM_EDT_SIGNAL NUM_EDT_SIGNAL_NULL_GUID NUM_EDT_SLOT
    NUM_EDT_CREATE_SPREAD NUM_EDT_CREATE_LOCAL NUM_EDT_CREATE_REMOTE
    NUM_EDT_CREATE_SAME_DEPTH NUM_EDT_DEPTH_0 NUM_EDT_DEPTH_1 NUM_EDT_DEPTH_2
    NUM_EDT_DEPTH_3 NUM_EDT_DEPTH_4_7 NUM_EDT_DEPTH_8_15 NUM_EDT_DEPTH_16_UP
    NUM_EDT_MAX_DEPTH)
if(_c)
    set(_tree 0:NUM_EDT_CREATE=22 0:NUM_EDT_SLOT=3
              0:NUM_EDT_SIGNAL=3 0:NUM_EDT_SIGNAL_NULL_GUID=2
              0:NUM_EDT_CREATE_SAME_DEPTH=1
              0:NUM_EDT_DEPTH_0=2 0:NUM_EDT_DEPTH_1=3 0:NUM_EDT_DEPTH_2=2
              0:NUM_EDT_DEPTH_3=1 0:NUM_EDT_DEPTH_4_7=4 0:NUM_EDT_DEPTH_8_15=8
              0:NUM_EDT_DEPTH_16_UP=2 0:NUM_EDT_MAX_DEPTH=17)
    arts_test_cfg(_cfg 1n_20w)
    arts_add_test(edt_create_counters_unset_1n_20w RECORDS 1
        RECORD_CHECK record_values.cmake ${_tree}
            0:NUM_EDT_CREATE_SPREAD=3 0:NUM_EDT_CREATE_LOCAL=0
            0:NUM_EDT_CREATE_REMOTE=0
        COMMAND edt_create_counters)
    arts_test_properties(edt_create_counters_unset_1n_20w PROPERTIES
        LABELS "single_node" TIMEOUT 30 RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg}"
        ENVIRONMENT_MODIFICATION "nohint_edt_spread_depth=unset:")
    arts_add_test(edt_create_counters_1_1n_20w RECORDS 1
        RECORD_CHECK record_values.cmake ${_tree}
            0:NUM_EDT_CREATE_SPREAD=2 0:NUM_EDT_CREATE_LOCAL=1
            0:NUM_EDT_CREATE_REMOTE=0
        COMMAND edt_create_counters)
    arts_test_properties(edt_create_counters_1_1n_20w PROPERTIES
        LABELS "single_node" TIMEOUT 30 RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};nohint_edt_spread_depth=1")
    arts_test_cfg(_cfg 2n_9w_1p)
    arts_add_multinode_test(edt_create_counters_1_2n_9w_1p RECORDS 2
        RECORD_CHECK record_values.cmake ${_tree}
            0:NUM_EDT_CREATE_SPREAD=2 0:NUM_EDT_CREATE_LOCAL=1
            0:NUM_EDT_CREATE_REMOTE=2
            1:NUM_EDT_CREATE=0 1:NUM_EDT_SLOT=0 1:NUM_EDT_SIGNAL=0
            1:NUM_EDT_CREATE_SPREAD=0 1:NUM_EDT_CREATE_LOCAL=0
            1:NUM_EDT_CREATE_REMOTE=0 1:NUM_EDT_DEPTH_0=0
            1:NUM_EDT_MAX_DEPTH=0
        COMMAND edt_create_counters)
    arts_test_properties(edt_create_counters_1_2n_9w_1p PROPERTIES
        LABELS "multinode" TIMEOUT 60 RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};nohint_edt_spread_depth=1")
    unset(_tree)
endif()
endif()

# edt_create_depv_counters: the counters of slots their EDT's creation
# satisfies, against the same slots satisfied after it and slots an event
# satisfies (tests/ocr/edt_create_depv_counters.c), read between marks one body
# makes around each phase.  The creation's satisfactions are in NUM_EDT_SLOT
# and in no satisfy's counter or time, and the walk that readies the EDT is in
# TIME_EDT_READY and inside TIME_EDT_CREATE; on two ranks, where the EDTs are
# the other rank's, a creation is one message whatever it gives, and the walk
# is the other rank's (rank 0's one answer to that rank's clock request may
# fall in either phase).  No cell compiles the create path differently.
if(ARTS_TEST_REFERENCE_TREE)
arts_counters_captured(_c NUM_EDT_CREATE NUM_EDT_SLOT NUM_EDT_SIGNAL
    NUM_EDT_SIGNAL_NULL_GUID TIME_EDT_CREATE TIME_EDT_SIGNAL TIME_EDT_READY
    NUM_DB_ACQUIRE_READ NUM_REMOTE_SEND)
if(_c)
    set(_common 0:marks=4
        0:1-0:NUM_EDT_CREATE=16 0:1-0:NUM_EDT_SLOT=128
        0:1-0:NUM_EDT_SIGNAL=0 0:1-0:NUM_EDT_SIGNAL_NULL_GUID=0
        0:1-0:TIME_EDT_SIGNAL=0 0:1-0:TIME_EDT_CREATE>=0xdt+1
        0:2-1:NUM_EDT_CREATE=16 0:2-1:NUM_EDT_SLOT=128
        0:2-1:NUM_EDT_SIGNAL=128 0:2-1:NUM_EDT_SIGNAL_NULL_GUID=64
        0:2-1:TIME_EDT_SIGNAL>=0xdt+1
        0:3-2:NUM_EDT_CREATE=16 0:3-2:NUM_EDT_SLOT=16
        0:3-2:NUM_EDT_SIGNAL=16 0:3-2:NUM_EDT_SIGNAL_NULL_GUID=16)
    arts_test_cfg(_cfg 1n_20w)
    arts_add_test(edt_create_depv_counters_1n_20w RECORDS 1
        RECORD_CHECK record_marks.cmake ${_common}
            0:1-0:NUM_DB_ACQUIRE_READ=16
            0:1-0:TIME_EDT_READY>=0xdt+1
            0:1-0:TIME_EDT_READY-TIME_EDT_CREATE<=0xdt+0
            0:2-1:TIME_EDT_READY>=0xdt+1
            0:2-1:TIME_EDT_READY-TIME_EDT_SIGNAL<=0xdt+0
        COMMAND edt_create_depv_counters)
    arts_test_properties(edt_create_depv_counters_1n_20w PROPERTIES
        LABELS "single_node" TIMEOUT 30)
    arts_test_cfg(_cfg2 2n_9w_1p)
    arts_add_multinode_test(edt_create_depv_counters_2n_9w_1p RECORDS 2
        RECORD_CHECK record_marks.cmake ${_common}
            0:1-0:NUM_REMOTE_SEND=16..17 0:2-1:NUM_REMOTE_SEND=144..145
            0:1-0:TIME_EDT_READY=0 0:2-1:TIME_EDT_READY=0
            1:TIME_EDT_READY=1..60000000000 1:NUM_EDT_SIGNAL=0
        COMMAND edt_create_depv_counters)
    arts_test_properties(edt_create_depv_counters_2n_9w_1p PROPERTIES
        LABELS "multinode" TIMEOUT 60)
    arts_test_properties(edt_create_depv_counters_1n_20w PROPERTIES
        ENVIRONMENT "ARTS_CONFIG=${_cfg}")
    arts_test_properties(edt_create_depv_counters_2n_9w_1p PROPERTIES
        ENVIRONMENT "ARTS_CONFIG=${_cfg2}")
    foreach(_t edt_create_depv_counters_1n_20w
            edt_create_depv_counters_2n_9w_1p)
        arts_test_properties(${_t} PROPERTIES
            RESOURCE_LOCK "arts_runtime"
            PASS_REGULAR_EXPRESSION "PASS: edt_create_depv_counters"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
    unset(_common)
endif()
unset(_c)
endif()

# A timer still running when a rank writes its record counts up to that
# moment.  The body that ends the run spins and never returns, so the record of
# its rank holds its spin only from its running timer.  With a runner, the body
# that created the ender spins on the last rank from before the ender existed
# until after its rank writes, or returns first: either way its rank's record
# holds at least the ender's spin from it, by the order of the program alone.
# No cell compiles the counters differently.
if(ARTS_TEST_REFERENCE_TREE)
arts_counters_captured(_c TIME_EDT_EXEC)
if(_c)
    arts_test_cfg(_cfg 1n_20w)
    arts_add_test(counter_open_timer_end_1n_20w RECORDS 1
        RECORD_CHECK record_values.cmake
            0:TIME_EDT_EXEC=150000000..60000000000
        COMMAND counter_open_timer 0)
    arts_add_test(counter_open_timer_runner_1n_20w RECORDS 1
        RECORD_CHECK record_values.cmake
            0:TIME_EDT_EXEC=300000000..60000000000
        COMMAND counter_open_timer 1)
    arts_test_properties(counter_open_timer_end_1n_20w
        counter_open_timer_runner_1n_20w PROPERTIES
        LABELS "single_node" TIMEOUT 30 RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg}")
    arts_test_cfg(_cfg 2n_9w_1p)
    arts_add_multinode_test(counter_open_timer_runner_2n_9w_1p RECORDS 2
        RECORD_CHECK record_values.cmake
            0:TIME_EDT_EXEC=150000000..60000000000
            1:TIME_EDT_EXEC=150000000..60000000000
        COMMAND counter_open_timer 1)
    arts_test_properties(counter_open_timer_runner_2n_9w_1p PROPERTIES
        LABELS "multinode" TIMEOUT 60 RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg}")
endif()
endif()

# counter_mark: arts_counter_mark at the ends of two phases, each of which
# creates and acquires a fixed number of things, and from two EDTs that run at
# once on two workers (tests/ocr/counter_mark.c).  Both of their entries are
# in the record, and the entries of every thread stand in the order of their
# first instants.  An entry holds every count
# made before its call and none made after: the values at phase 1's marks,
# what phase 2 added by its own, and the pair's creations in both of its
# entries.  On one rank both marks of a phase are rank 0's entries, in the
# order they were made.  The mark that spins before its call is that spin
# later than the entry before it and holds that much more of TIME_EDT_EXEC,
# which only the timer of its own running body can have added; every entry
# precedes its rank's end, and its second instant its first; the largest
# depth is the depth created so far; the bytes held are those of the blocks
# created or read so far, which a mark sums over the threads' rows as the
# record does, exactly where nothing is being drawn or returned.  No cell
# compiles the mark differently; the verdicts it reads here are the same in
# every cell.  A tree that does not capture all of these counters runs the
# program for its calls alone.
if(ARTS_TEST_REFERENCE_TREE)
arts_counters_captured(_c NUM_EDT_CREATE NUM_DB_CREATE NUM_DB_ACQUIRE_READ
                       NUM_DB_ACQUIRE_WRITE NUM_DB_ACQUIRE_REMOTE
                       TIME_EDT_EXEC NUM_EDT_MAX_DEPTH BYTES_DB_HELD_HOME
                       BYTES_DB_HELD_COPY)
if(_c)
    set(_minute 60000000000)
    set(_spin 50000000..${_minute})
    arts_test_cfg(_cfg 1n_20w)
    arts_add_test(counter_mark_1n_20w RECORDS 1
        RECORD_CHECK record_marks.cmake 0:marks=6
            0:0:mark=1 0:1:mark=1 0:2:mark=2 0:3:mark=2 0:4:mark=3 0:5:mark=3
            0:0:NUM_EDT_CREATE=6 0:1-0:NUM_EDT_CREATE=0
            0:2-1:NUM_EDT_CREATE=5 0:3-2:NUM_EDT_CREATE=0
            0:4-3:NUM_EDT_CREATE=4 0:5-3:NUM_EDT_CREATE=4
            0:0:NUM_DB_CREATE=1 0:1:NUM_DB_CREATE=1
            0:2:NUM_DB_CREATE=4 0:5:NUM_DB_CREATE=4
            0:0:NUM_DB_ACQUIRE_WRITE=1 0:3:NUM_DB_ACQUIRE_WRITE=4
            0:0:NUM_DB_ACQUIRE_READ=2 0:1:NUM_DB_ACQUIRE_READ=2
            0:2:NUM_DB_ACQUIRE_READ=8 0:3:NUM_DB_ACQUIRE_READ=8
            0:5:NUM_DB_ACQUIRE_REMOTE=0
            0:0:NUM_EDT_MAX_DEPTH=1 0:3:NUM_EDT_MAX_DEPTH=2
            0:4:NUM_EDT_MAX_DEPTH=3 0:5:NUM_EDT_MAX_DEPTH=3
            0:1-0:t_mono_ns=0..${_minute} 0:2-1:t_mono_ns=${_spin}
            0:3-2:t_mono_ns=0..${_minute} 0:4-3:t_mono_ns=0..${_minute}
            0:5-4:t_mono_ns=0..${_minute}
            0:0:before_end=0..${_minute} 0:5:before_end=0..${_minute}
            0:0:length=0..${_minute} 0:5:length=0..${_minute}
            0:2-1:TIME_EDT_EXEC=${_spin}
            0:0:BYTES_DB_HELD_HOME=256
            0:0:BYTES_DB_HELD_COPY=0
            0:2:BYTES_DB_HELD_HOME=1024
            0:5:BYTES_DB_HELD_COPY=0
        COMMAND counter_mark)
    arts_test_properties(counter_mark_1n_20w PROPERTIES
        LABELS "single_node" TIMEOUT 30 RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg}"
        PASS_REGULAR_EXPRESSION "PASS: counter_mark"
        FAIL_REGULAR_EXPRESSION "FAIL:")
    foreach(_v 2n_9w_1p 2n_8w_2p)
        arts_test_cfg(_cfg ${_v})
        arts_add_multinode_test(counter_mark_${_v} RECORDS 2
            RECORD_CHECK record_marks.cmake 0:marks=4 1:marks=2
                0:0:mark=1 0:1:mark=2 0:2:mark=3 0:3:mark=3
                1:0:mark=1 1:1:mark=2
                0:0:NUM_EDT_CREATE=6 0:1-0:NUM_EDT_CREATE=5
                0:2-1:NUM_EDT_CREATE=4 0:3-1:NUM_EDT_CREATE=4
                0:0:NUM_DB_CREATE=1 0:1:NUM_DB_CREATE=4
                0:0:NUM_DB_ACQUIRE_WRITE=1 0:1:NUM_DB_ACQUIRE_WRITE=4
                0:0:NUM_DB_ACQUIRE_READ=1 0:1:NUM_DB_ACQUIRE_READ=4
                0:3:NUM_DB_ACQUIRE_REMOTE=0
                0:0:NUM_EDT_MAX_DEPTH=1 0:1:NUM_EDT_MAX_DEPTH=2
                0:3:NUM_EDT_MAX_DEPTH=3
                0:1-0:t_mono_ns=${_spin} 0:2-1:t_mono_ns=0..${_minute}
                0:3-2:t_mono_ns=0..${_minute}
                0:0:before_end=0..${_minute} 0:3:before_end=0..${_minute}
                0:0:length=0..${_minute} 0:3:length=0..${_minute}
                0:1-0:TIME_EDT_EXEC=${_spin}
                0:0:BYTES_DB_HELD_HOME=256
                0:1:BYTES_DB_HELD_HOME=1024
                0:3:BYTES_DB_HELD_COPY=0
                1:0:BYTES_DB_HELD_COPY=256
                1:0:BYTES_DB_HELD_HOME=0
                1:1:BYTES_DB_HELD_COPY=1024
                1:0:NUM_EDT_CREATE=0 1:1:NUM_EDT_CREATE=0
                1:0:NUM_DB_CREATE=0 1:1:NUM_DB_CREATE=0
                1:0:NUM_DB_ACQUIRE_READ=1 1:1:NUM_DB_ACQUIRE_READ=4
                1:0:NUM_DB_ACQUIRE_REMOTE=1 1:1-0:NUM_DB_ACQUIRE_REMOTE=3
                1:0:NUM_EDT_MAX_DEPTH=0 1:1:NUM_EDT_MAX_DEPTH=0
                1:1-0:t_mono_ns=0..${_minute} 1:1:before_end=0..${_minute}
            COMMAND counter_mark)
        arts_test_properties(counter_mark_${_v} PROPERTIES
            LABELS "multinode" TIMEOUT 60 RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION "PASS: counter_mark"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
    unset(_minute)
    unset(_spin)
else()
    register_single_node_test(counter_mark TIMEOUT 30)
    register_multinode_test(counter_mark TIMEOUT 60 VARIANTS 2n_9w_1p)
    foreach(_t counter_mark counter_mark_2n_9w_1p)
        arts_test_properties(${_t} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: counter_mark"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
endif()
unset(_c)
endif()

# edt_phase_timers: the timers of a worker with nothing to run and of the
# walk that makes an EDT runnable, held to the workers' time between marks
# (tests/ocr/edt_phase_timers.c).  An entry's values were read between its
# two instants and a worker is in a body, or idle, or neither, never two at
# once, so the upper bounds rest on no schedule (a store's delay at a start is
# far below their margins): a sum from one entry to a
# later one is no more than the workers times the span from the first instant
# of the one to the second of the other.  The lower bounds do: they assume the
# host gives at least half a rank's workers a CPU within the span, and that
# some idle worker takes a delivery of the fire before the firing worker has
# made the last dependent runnable.  From mark 1 to
# mark 2 one worker spins in a body and the others have nothing to run: body
# time and idle time together stay within that bound, which a body counted as
# idle too would exceed by the spin, and idle time is at least half the
# workers' share of the span from mark 1's second instant to mark 2's first
# (every worker but two is idle throughout; the bound leaves room for workers
# the host keeps off a CPU outside their idle time).
# From mark 2 to mark 3 a fire's 32 dependents of 513 slots are made runnable
# outside any body.  On one rank workers alone make them so, the one that fired
# and idle ones that take its deliveries, and body time, idle time and walk
# time together stay within the bound, which a delivery counted as idle too
# would exceed by its walk; on two ranks the progress thread may walk too, so
# the walk term is left out there.  The sort is inside the walks.  A second
# rank's own two marks span rank 0's spin
# and a spin of one of its workers: its idle time there is at least half its
# workers' share of the span, and its body and idle time within the bound,
# which a body counted as idle too would exceed there as on rank 0.
# No cell compiles the timers differently, and a time is no test's to fix.
if(ARTS_TEST_REFERENCE_TREE)
arts_counters_captured(_c TIME_EDT_EXEC TIME_EDT_READY TIME_EDT_SORT
                       TIME_WORKER_IDLE NUM_EDT_FANOUT_HELPED)
if(_c)
    set(_run TIME_EDT_EXEC+TIME_WORKER_IDLE)
    foreach(_v 1n_20w 2n_9w_1p)
        if(_v STREQUAL "1n_20w")
            set(_w 20)
            set(_idle 10)
            set(_walks ${_run}+TIME_EDT_READY)
            set(_far "")
            set(_records 1)
        else()
            set(_w 9)
            set(_idle 4)
            set(_walks ${_run})
            set(_far 1:marks=2 1:0:mark=1 1:1:mark=2
                     1:1-0:t_mono_ns=400000000..60000000000
                     1:1-0:TIME_EDT_EXEC>=0xdt+200000000
                     1:1-0:${_run}<=9xdt+0
                     1:1-0:TIME_WORKER_IDLE>=4xdt-0)
            set(_records 2)
        endif()
        set(_check RECORDS ${_records} RECORD_CHECK record_marks.cmake
            0:marks=3 0:0:mark=1 0:1:mark=2 0:2:mark=3
            0:1-0:t_mono_ns=200000000..60000000000
            0:1-0:TIME_EDT_EXEC>=0xdt+200000000
            0:1-0:${_run}<=${_w}xdt+0
            0:1-0:TIME_WORKER_IDLE>=${_idle}xdt-0
            0:2-1:${_walks}<=${_w}xdt+0
            0:2-1:TIME_EDT_SORT>=0xdt+1
            0:2-1:TIME_EDT_SORT-TIME_EDT_READY<=0xdt+0
            0:2-1:NUM_EDT_FANOUT_HELPED>=0xdt+1
            ${_far}
            COMMAND edt_phase_timers)
        arts_test_cfg(_cfg ${_v})
        if(_v STREQUAL "1n_20w")
            arts_add_test(edt_phase_timers_${_v} ${_check})
            arts_test_properties(edt_phase_timers_${_v} PROPERTIES
                LABELS "single_node" TIMEOUT 30)
        else()
            arts_add_multinode_test(edt_phase_timers_${_v} ${_check})
            arts_test_properties(edt_phase_timers_${_v} PROPERTIES
                LABELS "multinode" TIMEOUT 60)
        endif()
        arts_test_properties(edt_phase_timers_${_v} PROPERTIES
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION "PASS: edt_phase_timers"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
    foreach(_u _run _walks _w _idle _far _records _check)
        unset(${_u})
    endforeach()
endif()
unset(_c)
endif()

# worker_idle_cause: the four parts of TIME_WORKER_IDLE, by what the EDT that
# ended a worker's idle span waited for last (tests/unit/worker_idle_cause.c).
# Each case makes two marks on the measured rank, the last one, around a hold
# of 200 ms after which the case's one cause ends as many idle spans as the
# row says, and nothing else ends one: the case's class holds that many holds
# less half of one (a worker may lose its CPU as its span begins) and the three
# others next to nothing.  Each EDT also checks the cause it was given.  In
# every entry the four are at most the whole.
# The acquisitions are resolved and classified by each cell's own code, so
# every tree runs it.  Where the write right is the home's and exclusion covers
# readers (EXCL·PURGE) a writer on the home waits for a reader there, the one
# wait on an acquisition a run of one rank can have; elsewhere a rank's writer
# joins what its rank holds.
# worker_idle_cause_install: a read and a write parked at their blocks' home
# until the blocks' creates arrive, held at the other rank, are waits on the
# home.  Two more probes have two blocks each: one waits for the create after
# its other block came from the other rank, the other (not under FLUSH, where
# no acquisition waits for a writer) for the other rank's writer after the
# create.  The last acquisition decides; under EXCL, which acquires in the
# names' order, it is the other rank's block in both.  Both ACQUIRE parts hold
# the spans of their probes, less half a hold each, the SIGNAL parts next to
# nothing, and in both entries the four are at most the whole.
arts_counters_captured(_c TIME_WORKER_IDLE
                       TIME_WORKER_IDLE_ACQUIRE_REMOTE
                       TIME_WORKER_IDLE_ACQUIRE_LOCAL
                       TIME_WORKER_IDLE_SIGNAL_REMOTE
                       TIME_WORKER_IDLE_SIGNAL_LOCAL)
if(_c)
    # What holds in entry <i> of <rank>: the parts are at most the whole.
    function(_idle_sum out rank i)
        set(${out} "${rank}:${i}:TIME_WORKER_IDLE_ACQUIRE_REMOTE+TIME_WORKER_IDLE_ACQUIRE_LOCAL+TIME_WORKER_IDLE_SIGNAL_REMOTE+TIME_WORKER_IDLE_SIGNAL_LOCAL-TIME_WORKER_IDLE<=0"
            PARENT_SCOPE)
    endfunction()
    # Appends to <out> what holds between entries <i> and <i>+1 of <rank>
    # where <spans> idle spans ended by <cause>.
    function(_idle_case out rank i cause spans)
        math(EXPR _j "${i} + 1")
        set(_l ${${out}})
        foreach(_k ACQUIRE_REMOTE ACQUIRE_LOCAL SIGNAL_REMOTE SIGNAL_LOCAL)
            if(_k STREQUAL cause)
                math(EXPR _least "${spans} * 200000000 - 100000000")
                list(APPEND _l ${rank}:${_j}-${i}:TIME_WORKER_IDLE_${_k}=${_least}..600000000000)
            else()
                list(APPEND _l ${rank}:${_j}-${i}:TIME_WORKER_IDLE_${_k}=0..10000000)
            endif()
        endforeach()
        foreach(_e ${i} ${_j})
            _idle_sum(_s ${rank} ${_e})
            list(APPEND _l "${_s}")
        endforeach()
        set(${out} "${_l}" PARENT_SCOPE)
    endfunction()
    # main_edt's own mark: it waited for nothing.
    set(_main "")
    foreach(_k ACQUIRE_REMOTE ACQUIRE_LOCAL SIGNAL_REMOTE SIGNAL_LOCAL)
        list(APPEND _main 0:0:TIME_WORKER_IDLE_${_k}=0)
    endforeach()
    set(_turn "")
    set(_arg "")
    set(_marks 7)
    set(_far_marks 20)
    if(ARTS_VALIDITY STREQUAL "EXCL" AND ARTS_RETENTION STREQUAL "PURGE")
        set(_turn TRUE)
        set(_arg turn)
        set(_marks 9)
        set(_far_marks 22)
    endif()

    set(_one 0:marks=${_marks} ${_main})
    _idle_case(_one 0 1 SIGNAL_LOCAL 1)
    _idle_case(_one 0 3 SIGNAL_LOCAL 1)
    _idle_case(_one 0 5 SIGNAL_LOCAL 19)
    set(_two 0:marks=1 1:marks=${_far_marks} ${_main})
    _idle_case(_two 1 0 SIGNAL_LOCAL 1)
    _idle_case(_two 1 2 SIGNAL_LOCAL 1)
    _idle_case(_two 1 4 SIGNAL_LOCAL 8)
    _idle_case(_two 1 6 SIGNAL_REMOTE 1)
    _idle_case(_two 1 8 SIGNAL_REMOTE 1)
    _idle_case(_two 1 10 SIGNAL_REMOTE 9)
    _idle_case(_two 1 12 ACQUIRE_REMOTE 1)
    _idle_case(_two 1 14 ACQUIRE_REMOTE 1)
    _idle_case(_two 1 16 SIGNAL_REMOTE 1)
    _idle_case(_two 1 18 SIGNAL_LOCAL 1)
    if(_turn)
        _idle_case(_one 0 7 ACQUIRE_LOCAL 1)
        _idle_case(_two 1 20 ACQUIRE_LOCAL 1)
    endif()
    register_single_node_test(worker_idle_cause TIMEOUT 60 ARGS ${_arg}
        RECORDS 1 RECORD_CHECK record_marks.cmake ${_one})
    register_multinode_test(worker_idle_cause TIMEOUT 60 ARGS ${_arg}
        VARIANTS 2n_9w_1p
        RECORDS 2 RECORD_CHECK record_marks.cmake ${_two})
    foreach(_t worker_idle_cause worker_idle_cause_2n_9w_1p)
        arts_test_properties(${_t} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: worker_idle_cause"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()

    if(ARTS_DEBUG_INJECTION)
        set(_local 3)
        set(_remote 1)
        if(ARTS_VALIDITY STREQUAL "EXCL")
            set(_local 2)
            set(_remote 2)
        elseif(ARTS_VALIDITY STREQUAL "FLUSH")
            set(_remote 0)
        endif()
        math(EXPR _local "${_local} * 200000000 - 100000000")
        if(_remote)
            math(EXPR _remote "${_remote} * 200000000 - 100000000")
            set(_remote ${_remote}..600000000000)
        else()
            set(_remote 0..10000000)
        endif()
        _idle_sum(_sum_0 0 0)
        _idle_sum(_sum_1 0 1)
        set(_install 0:marks=2
            0:1-0:TIME_WORKER_IDLE_ACQUIRE_LOCAL=${_local}..600000000000
            0:1-0:TIME_WORKER_IDLE_ACQUIRE_REMOTE=${_remote}
            0:1-0:TIME_WORKER_IDLE_SIGNAL_LOCAL=0..10000000
            0:1-0:TIME_WORKER_IDLE_SIGNAL_REMOTE=0..10000000
            "${_sum_0}" "${_sum_1}")
        add_arts_test(worker_idle_cause_install)
        foreach(_v 2n_9w_1p 2n_8w_2p)
            arts_test_cfg(_cfg ${_v})
            set(_t worker_idle_cause_install_${_v})
            arts_add_multinode_test(${_t} RECORDS 2
                RECORD_CHECK record_marks.cmake ${_install}
                COMMAND worker_idle_cause_install)
            arts_test_properties(${_t} PROPERTIES
                LABELS "multinode" TIMEOUT 60 RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_DB_CREATE_HOLD=1"
                PASS_REGULAR_EXPRESSION "PASS: worker_idle_cause_install"
                FAIL_REGULAR_EXPRESSION "FAIL:")
        endforeach()
    endif()
    foreach(_u _main _turn _arg _marks _far_marks _one _two _install
            _local _remote _sum_0 _sum_1)
        unset(${_u})
    endforeach()
endif()
unset(_c)

if(ARTS_TEST_REFERENCE_TREE)
register_single_node_test(stress_edt TIMEOUT 30)
register_single_node_test(event_scalar_return TIMEOUT 30)
register_single_node_test(event_payload_policy TIMEOUT 15)
register_single_node_test(event_chain)
register_single_node_test(event_channel_lifetime)

# term_shutdown's own run is the runtime's ordinary shutdown, which every
# other test ends with; the program hosts the hook refusals below.
#
# A Debug tree without the injection hooks refuses a run that sets any
# hook's variable, rather than running as if it had exercised the hook.
if(CMAKE_BUILD_TYPE STREQUAL "Debug" AND NOT ARTS_DEBUG_INJECTION)
    arts_test_cfg(_cfg 1n_20w)
    foreach(_hook
            ARTS_SCHED_FUZZ
            ARTS_WRITE_COMPLETION_DELAY_MS
            ARTS_NET_MAX_MSG
            ARTS_REGPOOL_FORCE_FULL_NODES
            ARTS_REQUEST_DELAY_MS
            ARTS_NET_RDZV_CUT
            ARTS_NET_REFUSE_EP_CLOSE
            ARTS_CACHE_DESTROY_ACK_HOLD
            ARTS_DB_CREATE_HOLD
            ARTS_DB_CREATE_RETURN_HOLD
            ARTS_DB_NAME_BATCH_HOLD
            ARTS_EDT_STEAL_ASK_HOLD
            ARTS_EDT_STEAL_GIFT_HOLD
            ARTS_CAPTURE_START_HOLD_MS)
        arts_add_test(injection_hook_refused_${_hook} STATUS 1
                      COMMAND term_shutdown)
        set_tests_properties(injection_hook_refused_${_hook} PROPERTIES
            LABELS "single_node"
            TIMEOUT 30
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};${_hook}=1"
            PASS_REGULAR_EXPRESSION
            "${_hook} is set, but this build compiles no injection hooks")
    endforeach()
endif()
# Where the hooks are compiled, a value a hook cannot use stops the run
# rather than leaving the hook off.  The provider ceiling and the two delays
# are read when the fabric comes up, so those three run on several ranks.
if(ARTS_DEBUG_INJECTION)
    arts_test_cfg(_cfg 1n_20w)
    arts_test_cfg(_mn_cfg 2n_9w_1p)
    arts_add_test(injection_value_refused_sched_fuzz STATUS 1
                  COMMAND term_shutdown)
    set_tests_properties(injection_value_refused_sched_fuzz PROPERTIES
        LABELS "single_node"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_SCHED_FUZZ=fast"
        PASS_REGULAR_EXPRESSION "is not a percentage")
    arts_add_test(injection_value_refused_sched_fuzz_sign STATUS 1
                  COMMAND term_shutdown)
    set_tests_properties(injection_value_refused_sched_fuzz_sign PROPERTIES
        LABELS "single_node"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_SCHED_FUZZ=+25"
        PASS_REGULAR_EXPRESSION
        "ARTS_SCHED_FUZZ=\"[+]25\" is not a percentage")
    arts_add_test(injection_refused_capture_hold_one_rank STATUS 1
                  COMMAND term_shutdown)
    set_tests_properties(injection_refused_capture_hold_one_rank PROPERTIES
        LABELS "single_node"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_CAPTURE_START_HOLD_MS=10"
        PASS_REGULAR_EXPRESSION
        "ARTS_CAPTURE_START_HOLD_MS is set, but this run has one rank")
    arts_add_multinode_test(injection_value_refused_net_max_msg STATUS 1
                            COMMAND multinode_edt)
    arts_test_properties(injection_value_refused_net_max_msg PROPERTIES
        LABELS "multinode"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_mn_cfg};ARTS_NET_MAX_MSG=0"
        PASS_REGULAR_EXPRESSION "is not a positive byte count")
    arts_add_multinode_test(injection_value_refused_write_delay STATUS 1
                            COMMAND multinode_edt)
    arts_test_properties(injection_value_refused_write_delay PROPERTIES
        LABELS "multinode"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_mn_cfg};ARTS_WRITE_COMPLETION_DELAY_MS=soon"
        PASS_REGULAR_EXPRESSION "is not a delay")
    arts_add_multinode_test(injection_value_refused_write_delay_sign STATUS 1
                            COMMAND multinode_edt)
    arts_test_properties(injection_value_refused_write_delay_sign PROPERTIES
        LABELS "multinode"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_mn_cfg};ARTS_WRITE_COMPLETION_DELAY_MS=+5"
        PASS_REGULAR_EXPRESSION
        "ARTS_WRITE_COMPLETION_DELAY_MS=\"[+]5\" is not a delay")
    arts_add_multinode_test(injection_value_refused_request_delay STATUS 1
                            COMMAND multinode_edt)
    arts_test_properties(injection_value_refused_request_delay PROPERTIES
        LABELS "multinode"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_mn_cfg};ARTS_REQUEST_DELAY_MS=5:rw"
        PASS_REGULAR_EXPRESSION
        "ARTS_REQUEST_DELAY_MS=\"5:rw\" is not <n>:drain with a delay of 0-60000 ms")
    arts_add_multinode_test(injection_value_refused_request_delay_plain
                            STATUS 1 COMMAND multinode_edt)
    arts_test_properties(injection_value_refused_request_delay_plain PROPERTIES
        LABELS "multinode"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_mn_cfg};ARTS_REQUEST_DELAY_MS=5"
        PASS_REGULAR_EXPRESSION
        "ARTS_REQUEST_DELAY_MS=\"5\" is not <n>:drain with a delay of 0-60000 ms")
    arts_add_multinode_test(injection_value_refused_request_delay_sign
                            STATUS 1 COMMAND multinode_edt)
    arts_test_properties(injection_value_refused_request_delay_sign PROPERTIES
        LABELS "multinode"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_mn_cfg};ARTS_REQUEST_DELAY_MS=+5:drain"
        PASS_REGULAR_EXPRESSION
        "ARTS_REQUEST_DELAY_MS=\"[+]5:drain\" is not <n>:drain with a delay of 0-60000 ms")
    arts_add_multinode_test(injection_value_refused_rdzv_cut STATUS 1
                            COMMAND multinode_edt)
    arts_test_properties(injection_value_refused_rdzv_cut PROPERTIES
        LABELS "multinode"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_mn_cfg};ARTS_NET_RDZV_CUT=0"
        PASS_REGULAR_EXPRESSION "ARTS_NET_RDZV_CUT=\"0\" is not a positive count")
    arts_add_multinode_test(injection_value_refused_refuse_ep_close STATUS 1
                            COMMAND multinode_edt)
    arts_test_properties(injection_value_refused_refuse_ep_close PROPERTIES
        LABELS "multinode"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_mn_cfg};ARTS_NET_REFUSE_EP_CLOSE=2"
        PASS_REGULAR_EXPRESSION
        "ARTS_NET_REFUSE_EP_CLOSE=\"2\" is not a rank of this run \\(0-1\\)")
    # Each sender-side hold has one spelling, 1: a zero, a sign, a blank, a
    # suffix and a number that only wraps to 1 are all refused.
    foreach(_hold "ack_hold:ARTS_CACHE_DESTROY_ACK_HOLD"
            "create_hold:ARTS_DB_CREATE_HOLD"
            "create_return_hold:ARTS_DB_CREATE_RETURN_HOLD"
            "name_batch_hold:ARTS_DB_NAME_BATCH_HOLD"
            "edt_steal_ask_hold:ARTS_EDT_STEAL_ASK_HOLD"
            "edt_steal_gift_hold:ARTS_EDT_STEAL_GIFT_HOLD")
        string(REGEX MATCH "^([^:]*):(.*)$" _m "${_hold}")
        set(_hname "${CMAKE_MATCH_1}")
        set(_hvar "${CMAKE_MATCH_2}")
        foreach(_case "zero:0:0" "sign:+1:[+]1" "blank: 1: 1" "suffix:1x:1x"
                "wrap:18446744073709551617:18446744073709551617")
            string(REGEX MATCH "^([^:]*):([^:]*):(.*)$" _m "${_case}")
            set(_t injection_value_refused_${_hname}_${CMAKE_MATCH_1})
            set(_value "${CMAKE_MATCH_2}")
            set(_shown "${CMAKE_MATCH_3}")
            arts_add_multinode_test(${_t} STATUS 1 COMMAND multinode_edt)
            arts_test_properties(${_t} PROPERTIES
                LABELS "multinode"
                TIMEOUT 30
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "ARTS_CONFIG=${_mn_cfg};${_hvar}=${_value}"
                PASS_REGULAR_EXPRESSION
                "${_hvar}=\"${_shown}\" is not 1, the one value that turns the hold on")
        endforeach()
    endforeach()
    unset(_hname)
    unset(_hvar)
    # Only the teardown's endpoint close acts on this hook, so a tree without
    # the teardown refuses a value that names a rank of the run.
    if(NOT ARTS_DEBUG_TEARDOWN)
        arts_add_multinode_test(injection_refuse_ep_close_no_teardown STATUS 1
                                COMMAND multinode_edt)
        arts_test_properties(injection_refuse_ep_close_no_teardown PROPERTIES
            LABELS "multinode"
            TIMEOUT 30
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_mn_cfg};ARTS_NET_REFUSE_EP_CLOSE=1"
            PASS_REGULAR_EXPRESSION
            "ARTS_NET_REFUSE_EP_CLOSE is set, but this build runs no teardown")
    endif()
    # A one-rank run brings no fabric up, so it refuses a fabric hook.
    foreach(_hook
            ARTS_NET_MAX_MSG
            ARTS_WRITE_COMPLETION_DELAY_MS
            ARTS_REQUEST_DELAY_MS
            ARTS_NET_RDZV_CUT
            ARTS_NET_REFUSE_EP_CLOSE
            ARTS_CACHE_DESTROY_ACK_HOLD
            ARTS_DB_CREATE_HOLD
            ARTS_DB_CREATE_RETURN_HOLD
            ARTS_DB_NAME_BATCH_HOLD
            ARTS_EDT_STEAL_ASK_HOLD
            ARTS_EDT_STEAL_GIFT_HOLD)
        arts_add_test(injection_fabric_hook_refused_${_hook} STATUS 1
                      COMMAND term_shutdown)
        set_tests_properties(injection_fabric_hook_refused_${_hook} PROPERTIES
            LABELS "single_node"
            TIMEOUT 30
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};${_hook}=1"
            PASS_REGULAR_EXPRESSION
            "${_hook} is set, but a one-rank run has no fabric")
    endforeach()
    # Only the arena allocator's pool parses the force-full list; the system
    # allocator's refuses any.
    if(ARTS_MALLOC STREQUAL "mimalloc")
        arts_add_test(injection_value_refused_force_full STATUS 1
                      COMMAND term_shutdown)
        set_tests_properties(injection_value_refused_force_full PROPERTIES
            LABELS "single_node"
            TIMEOUT 30
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_REGPOOL_FORCE_FULL_NODES=x"
            PASS_REGULAR_EXPRESSION "is not a node number")
        arts_add_test(injection_value_refused_force_full_node STATUS 1
                      COMMAND term_shutdown)
        set_tests_properties(injection_value_refused_force_full_node PROPERTIES
            LABELS "single_node"
            TIMEOUT 30
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_REGPOOL_FORCE_FULL_NODES=64"
            PASS_REGULAR_EXPRESSION "names node 64, which is not a node")
    endif()
endif()

# arts_abort's code is the rank's status and the run's: on one rank, and on
# rank 1 of two, whose peer learns of the end and ends with 0.  Where records
# exist, each rank's record names its own status.
arts_counters_recorded(_records)
if(_records)
    register_single_node_test(term_abort ARGS 0 42 STATUS 42 RECORDS 1
        RECORD_CHECK record_meta.cmake rc@0=42)
    register_multinode_test(term_abort ARGS 1 42 STATUS 42 VARIANTS 2n_9w_1p
        RECORDS 2 RECORD_CHECK record_meta.cmake rc@1=42 rc@0=0)
else()
    register_single_node_test(term_abort ARGS 0 42 STATUS 42)
    register_multinode_test(term_abort ARGS 1 42 STATUS 42 VARIANTS 2n_9w_1p)
endif()
unset(_records)
set_tests_properties(term_abort PROPERTIES
    PASS_REGULAR_EXPRESSION "TERM_ABORT rc=42")
arts_test_properties(term_abort_2n_9w_1p PROPERTIES
    PASS_REGULAR_EXPRESSION "TERM_ABORT rc=42")

# A satisfy naming a slot past an EDT's depc is fatal on the rank holding the
# EDT: in the caller's own process on one rank, and on two in rank 1, whose
# exit the spawner reports.
register_single_node_test(edt_satisfy_out_of_range TIMEOUT 30 STATUS 1)
set_tests_properties(edt_satisfy_out_of_range PROPERTIES
    PASS_REGULAR_EXPRESSION "names slot 5, but the EDT has 2 dependence slot")
register_multinode_test(edt_satisfy_out_of_range TIMEOUT 30 STATUS 1
                        VARIANTS 2n_9w_1p)
arts_test_properties(edt_satisfy_out_of_range_2n_9w_1p PROPERTIES
    PASS_REGULAR_EXPRESSION "names slot 5, but the EDT has 2 dependence slot")
# A satisfy of an in-range slot once every dependence is satisfied: fatal on
# the rank that holds the EDT, the same way.
register_single_node_test(edt_satisfy_over_count TIMEOUT 30 STATUS 1)
set_tests_properties(edt_satisfy_over_count PROPERTIES
    PASS_REGULAR_EXPRESSION "slot 1 exceeds its 2 dependence")
register_multinode_test(edt_satisfy_over_count TIMEOUT 30 STATUS 1
                        VARIANTS 2n_9w_1p)
arts_test_properties(edt_satisfy_over_count_2n_9w_1p PROPERTIES
    PASS_REGULAR_EXPRESSION "slot 1 exceeds its 2 dependence")

# Debug-only (see the program list's guard above): rank 1's fatal error ends
# that rank with status 1, the spawner's status, and the error text names the
# guard that ended it.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    register_multinode_test(edt_create_remote_group_rejected
        VARIANTS 2n_9w_1p STATUS 1)
    arts_test_properties(edt_create_remote_group_rejected_2n_9w_1p PROPERTIES
        PASS_REGULAR_EXPRESSION "must be homed on the creating rank")
endif()

# term_sigfpe / term_sigsegv crash via signal: the rank's end raises the
# signal again under its default action, so the status is 128 + the signal's
# number, after the crash handler's line.  expect_fault.sh turns that status
# into 0 and any other end into a failure.  Outside a sanitizer tree the run
# also dumps a core (core_dump=1) into the test's own working directory, where
# the check finds it under a core pattern that names a file there and removes
# it; a sanitizer reserves shadow memory a core would hold, and its runtime
# turns core dumps off.  The cfg's small pool keeps the core small.  The end
# of a fault runs in the fault's own handler, its counter record's stdio
# included (the end's watchdog bounds a step that cannot finish there), so a
# ThreadSanitizer tree turns off the check that reports any allocation made
# inside a signal handler, for these two runs alone.
# Hand-registered, so ARTS_CONFIG has to be set here too: without it the
# runtime falls back to ./arts.cfg in the working directory, which the build
# tree does not contain.
arts_test_cfg(_cfg 1n_20w)
if(ARTS_DEBUG_SANITIZER STREQUAL "OFF")
    set(_core yes)
    set(_core_env ";core_dump=1")
else()
    set(_core no)
    set(_core_env "")
endif()
foreach(_case "term_sigfpe;136;SIGFPE;handle_sigfpe=0:handle_segv=0"
              "term_sigsegv;139;SIGSEGV;handle_segv=0")
    list(GET _case 0 _t)
    list(GET _case 1 _status)
    list(GET _case 2 _sig)
    list(GET _case 3 _asan)
    set(_dir "${CMAKE_CURRENT_BINARY_DIR}/work/${_t}")
    file(MAKE_DIRECTORY "${_dir}")
    arts_add_test(${_t} COMMAND bash
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/expect_fault.sh" ${_status} ${_core}
        env ASAN_OPTIONS=${_asan} $<TARGET_FILE:${_t}>)
    set_tests_properties(${_t} PROPERTIES
        LABELS "single_node"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        WORKING_DIRECTORY "${_dir}"
        ENVIRONMENT "ARTS_CONFIG=${_cfg}${_core_env}"
        PASS_REGULAR_EXPRESSION "\\[ARTS\\] Crashed: ${_sig}")
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set_tests_properties(${_t} PROPERTIES ENVIRONMENT_MODIFICATION
            "TSAN_OPTIONS=path_list_append:report_signal_unsafe=0")
    endif()
endforeach()
unset(_core)
unset(_core_env)
unset(_dir)
endif()

# --- Pure unit tests (no ARTS runtime) ---
# The grant plane's home logic driven through the real code: each test TU
# #includes the coherence sources it exercises and stubs their other callees,
# so it links no runtime.  Each registers in the cells whose compiled logic
# it exercises: with the wire stubbed, a retention's half compiles the
# same logic in every VAL or INV tree of that retention.
function(arts_grant_home_unit name timeout)
    add_executable(${name} unit/${name}.c)
    target_include_directories(${name} PRIVATE
        ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR}
        ${CMAKE_SOURCE_DIR}/libs/src/core)
    arts_apply_protocol(${name} ${ARTS_VALIDITY}
                        ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
    target_link_libraries(${name} PRIVATE Threads::Threads)
    register_pure_unit_test(${name} TIMEOUT ${timeout})
    set_tests_properties(${name} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS ${name}")
endfunction()
# The PURGE home's serving tail through the schedules a run meets rarely (a
# hand-back or a request inside the serve's send, a request behind a self
# front, an idle edge with nothing queued, a hand-back whose own consume
# fails or takes a later hand-back of its rank), and the hub under
# concurrent requests, hand-backs and home writers.
if(ARTS_VALIDITY STREQUAL "VAL" AND ARTS_READ_SOURCE STREQUAL "HOME" AND
   ARTS_RETENTION STREQUAL "PURGE")
    arts_grant_home_unit(grant_purge_latch_handoff 30)
    arts_grant_home_unit(grant_purge_hub_stress 120)
endif()
# The RETAIN home's baton as a claim counter against concurrent requests and
# a stalled producer, in both read sources' CONFIRM shapes; and, under
# OWNER, the owner's absorption of an INVALIDATE that overtakes its
# CONFIRM_ACK.  The reference tree is a RETAIN·OWNER cell.
if(ARTS_TEST_REFERENCE_TREE)
    arts_grant_home_unit(grant_retain_baton 120)
    arts_grant_home_unit(grant_owner_invalidate_overtakes_ack 30)
endif()
# Each open request axis of a cache owns one count on the requester's
# descriptor, taken where the axis opens and dropped once by whatever closes
# it: the answer (acting on the token it echoes) or the teardown sweep.  Every
# VAL and INV tree compiles that accounting differently: the two arms keep the
# read axis in different words, the read sources close the write axis at
# different sites (the grant, or the CONFIRM_ACK), PURGE adds the home's
# self-served front, and only the publishing cells have a flight; under
# INV·RETAIN·OWNER a write half is instead a record in its EDT's queue that
# its own rank's invalidation round closes, on the call when that rank served
# no copy and at the round's last ack otherwise, the release's hold and a
# revocation's ship behind it.  The home's
# teardown, which begins the destroy round, retires the block and only then
# tells the roster, its round ending with the last of its frame's finish and
# the roster's answers, runs here too, with the per-home step of the
# retired-home sweep beside a RETAIN·HOME tenure.  So does the destroy's answer
# at a rank whose read request is out, which the request's closer sends
# (deferred, the arms' closers differing, and under OWNER the home rank's own
# request's unit), with GONE and the two counters they bump, and under OWNER a
# read request the home rank sends itself on a retired home, answered GONE
# inline as on the wire.  On every one of these cells a
# write permission's install covers the readers parked on the rank's read
# request before it wakes the first writer, each cell's install in its own
# order: the request stays out with nobody on it, a reader parked after that
# wake is left to its own request's answer (VAL: its own window; INV: the
# covered fetch's reply), a later permission covers the readers parked since
# where the right can come back first, and the covers that served readers are
# counted; on VAL·RETAIN·OWNER the home rank's own permission covers the
# reader of the next window a window's answer opened before that window's
# request is sent, so a legal destroy can retire the home first.  Under
# INV·RETAIN·OWNER the grant carries its shipper's list of the ranks it
# served, and the install's order (install, cover, merge of that list, clear
# of the rank's own bit, CONFIRM) is read at the covered reader's wake and at
# the CONFIRM's send; a reader that arrives while the install awaits its
# confirmation is a local hit, and no writer wakes before the CONFIRM_ACK.
# On INV a
# reader that arrives while a fetch's reply installs is served from the bytes
# installed, never from the copy before them.  Where the teardown's walk is
# compiled, the walk reports a request out with its reader still parked,
# accepts one with nobody parked on it on a live descriptor, and reports a
# destroy answer still deferred to a request out as information.  A scenario
# named on the command line runs alone.
if(ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV")
    arts_grant_home_unit(token_axis_pairing_valinv 30)
endif()
# A read request, or a hop of one, that the dispatcher finds no block for is
# answered GONE to its requester, echoing the request's token and the cookie
# of the landing it advertised, and runs no body; one that finds its block runs
# its body on the request as it came; GONE reaches its handler as it came.
# On INV an INVALIDATE runs its handler once, on the block it names, with the
# packet's sender, the rank its acks go to, and the round's token; under
# INV·RETAIN·OWNER a read request reaches its body as a first request or as a
# holder's bounce, the bounce with its sender and the holder number its flags
# echo, and a redirect with the number its packet names.
# The read requests and hops the dispatcher resolves differ per cell (the
# redirects and the holder's bounce under OWNER), so every VAL and INV tree.
if(ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV")
    arts_grant_home_unit(dispatcher_read_gone 30)
endif()
# Under the OWNER read source of VAL and INV no release publishes, so a
# PUBLISH, a PUBLISH_ACK or a PUBLISH_CTS that reaches the dispatcher is
# refused: the run ends there as a fatal error, with the dispatcher's report
# of the message and its sender, and no handler runs.  The refusal is one
# case of the dispatcher that both cells compile, so both register it.
if((ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV") AND
   ARTS_READ_SOURCE STREQUAL "OWNER")
    arts_grant_home_unit(dispatcher_publish_refused 30)
endif()
# A rank that holds the write grant sends no write request: the write axis's
# winner re-tests the word and serves the stack under its own hold, and a
# grant's drain merges the writers its re-arm finds, forced order by order on
# one thread.  Every drain shape is a cell's (RETAIN·HOME's install,
# RETAIN·OWNER's CONFIRM_ACK, PURGE's commit), and the unconfirmed install and
# the PURGE home's self front are cells' of their own, so every VAL and INV
# tree registers it.
if(ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV")
    arts_grant_home_unit(grant_late_writer 30)
endif()
# The store-to-load pairs of a closed grant word, raced by two threads
# through the compiled grant plane, with nothing between their steps: a writer
# that met the closed word gives the write axis back and reads the word again
# while another thread opens it, or empties it as the EDT that leaves with the
# right does (RETAIN), and looks at the parked writers, and (the PURGE home) a
# request is queued and the possession read while the right arrives and its last
# hold's edge looks at the queue, or while it comes with an EDT and whoever opens
# the word looks.  No writer and no request is left.  The control, the same
# program without the fences, must lose some.  A sanitizer, which orders the
# threads by itself, gets fewer rounds, and no control.
if(ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV")
    set(_gcl_targets grant_closed_word_loop)
    if(ARTS_DEBUG_SANITIZER STREQUAL "OFF")
        list(APPEND _gcl_targets grant_closed_word_loop_nofence)
    endif()
    set(_gcl_modes loop)
    set(_gcl_rounds 1000000)
    if(NOT ARTS_DEBUG_SANITIZER STREQUAL "OFF")
        set(_gcl_rounds 200000)
    endif()
    if(ARTS_RETENTION STREQUAL "PURGE")
        list(APPEND _gcl_modes idle_edge opened)
    else()
        list(APPEND _gcl_modes give)
    endif()
    foreach(_t IN LISTS _gcl_targets)
        add_executable(${_t} unit/grant_closed_word_loop.c)
        target_include_directories(${_t} PRIVATE
            ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
            ${ARTS_BUILD_INTERNAL_INCLUDE_DIR}
            ${CMAKE_SOURCE_DIR}/libs/src/core)
        arts_apply_protocol(${_t} ${ARTS_VALIDITY}
                            ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
        target_link_libraries(${_t} PRIVATE Threads::Threads)
        if(_t MATCHES "_nofence$")
            target_compile_definitions(${_t} PRIVATE GRANT_LOOP_CONTROL)
        endif()
        foreach(_m IN LISTS _gcl_modes)
            arts_add_test(${_t}_${_m} COMMAND ${_t} ${_m} ${_gcl_rounds})
            set_tests_properties(${_t}_${_m} PROPERTIES
                LABELS "single_node"
                TIMEOUT 300
                RESOURCE_LOCK "pure_unit_test"
                PASS_REGULAR_EXPRESSION "PASS ${_t} ${_m}")
        endforeach()
    endforeach()
    unset(_gcl_targets)
    unset(_gcl_modes)
    unset(_gcl_rounds)
endif()
# The home's name of the holder and its slot of a returned order, each raced
# by two threads through the compiled retention half: an order stored while the
# name moves is sent on by exactly one side, also where the name's own write
# orders nothing (plain_name), and of two names written at once the newer one
# stands.  On one thread, with the hooks: an order noted on a closed word that
# changes before the order's step (note), and orders and turn overs that lead to
# the next on the home itself, whose number the stack must not follow (chains).
# Where the home gives orders (RETAIN).
if((ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV") AND
   ARTS_RETENTION STREQUAL "RETAIN")
    add_executable(grant_order_races unit/grant_order_races.c)
    add_executable(grant_order_races_plain_name unit/grant_order_races.c)
    target_compile_definitions(grant_order_races_plain_name PRIVATE
                               GRANT_ORDER_PLAIN_NAME)
    foreach(_t grant_order_races grant_order_races_plain_name)
        target_include_directories(${_t} PRIVATE
            ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
            ${ARTS_BUILD_INTERNAL_INCLUDE_DIR}
            ${CMAKE_SOURCE_DIR}/libs/src/core)
        arts_apply_protocol(${_t} ${ARTS_VALIDITY}
                            ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
        target_link_libraries(${_t} PRIVATE Threads::Threads)
        set(_gor_modes slot name confirm)
        if(ARTS_DEBUG_INJECTION)
            list(APPEND _gor_modes note refused chains)
        endif()
        if(_t STREQUAL "grant_order_races_plain_name")
            set(_gor_modes slot)
        endif()
        foreach(_m IN LISTS _gor_modes)
            set(_gor_n 1000000)
            if(_m STREQUAL "chains")
                set(_gor_n 100000)
            endif()
            arts_add_test(${_t}_${_m} COMMAND ${_t} ${_m} ${_gor_n})
            set_tests_properties(${_t}_${_m} PROPERTIES
                LABELS "single_node"
                TIMEOUT 120
                RESOURCE_LOCK "pure_unit_test"
                PASS_REGULAR_EXPRESSION "PASS ${_t} ${_m}")
        endforeach()
    endforeach()
    unset(_gor_modes)
    unset(_gor_n)
endif()
# The same accounting on EXCL, whose two axes share the cache word: the
# retentions close them at different sites (PURGE's grant, RETAIN's
# DELIVER and the resident owner's grant to itself), and the CXL store
# changes the grant's commit (no one-sided answer; the fetch before the CAS).
# Under RETAIN a read grant's return goes to the home by the home's token,
# which the grant keeps, and a CONFIRM acts under a count it takes and drops.
# The two residencies differ only in the fetch and purge bodies, which the
# test enters in its store scenarios alone, on a working copy of its own:
# STAGED's bodies copy into and out of it, while DIRECT's flush a working
# copy the ensure adopts from the store, which the test's stub does not
# model; so one CXL tree, the STAGED one, carries it: the EXCL trees but the
# DIRECT one.
# The home's destroy runs here too, in each retention's shape.  PURGE's
# teardown, at its destroy or last counted release, whichever reaches the
# marked word with nothing counted: the round's begin first, then the
# retire, then the roster's notices, once, the round ending with the last
# answer; the notice defers its answer to a covered read request, whose GONE
# sends it, and a read request at the torn-down word is answered GONE.
# RETAIN's mark: the round begins first, with a unit for the home's retire,
# then the mark keeps the word's counts, the notices leave and the reads held
# there are answered GONE, each with its counting step; the step that takes
# the marked word to zero counts (a return, a CONFIRM, a cancelled answer, a
# held read's GONE, or the mark itself) retires the home and the round ends
# after it; the notice retires a cache before it cancels a read grant or
# defers its answer to the read request out, whose closer sends it, and
# answers the reads on ro_serve GONE; a read request at the mark is answered
# GONE and a write request there ends the run, and a second destroy ends it
# at its begin, before the mark.  Under
# RETAIN every send is checked against what keeps a read's payload from
# meeting a migration: a read leaves the home only from its read phase, and
# no read DELIVER returns to its own rank.
if(ARTS_VALIDITY STREQUAL "EXCL" AND
   NOT ARTS_CXL_TREE_RESIDENCY STREQUAL "DIRECT")
    arts_grant_home_unit(token_pairing_excl 30)
endif()
# db_read_held_at_mark: EXCL·RETAIN's reads at the home that its destroy's
# mark meets, through the home's handlers in token_pairing_excl's harness,
# each forced at an injection hold point: a read counted in the write phase
# before the mark and pushed after the marking frame's drain is answered GONE
# by its re-check's drain; a read that a serve-all drained, pushed back after
# the marking frame's drain, by the push-back's re-load; a CONFIRM between
# the round's begin and the mark takes the live row; a CONFIRM whose
# serve-all runs after the marking frame's GONE path ended the round runs
# under its own count.
if(ARTS_VALIDITY STREQUAL "EXCL" AND ARTS_RETENTION STREQUAL "RETAIN" AND
   ARTS_DEBUG_INJECTION)
    arts_add_test(db_read_held_at_mark COMMAND token_pairing_excl held_at_mark)
    set_tests_properties(db_read_held_at_mark PROPERTIES
        LABELS "single_node"
        TIMEOUT 30
        RESOURCE_LOCK "pure_unit_test"
        PASS_REGULAR_EXPRESSION "PASS db_read_held_at_mark")
endif()
# A round a rank starts for answers it waits on owns one count on that
# rank's descriptor, taken where the round starts and dropped once where it
# ends (the last ack, the put-down, or the teardown sweep); its answers reach
# the rank through the token the round's messages carry (the invalidation
# round's token, the tenure's home token), and an answer on a retired
# descriptor takes only the round's counting step.  Every ack of an INVALIDATE
# goes to the rank that sent it, at once or, owed to a kill-marked fetch, from
# that fetch's reply.  The invalidation round is INV's, in every INV tree: the
# home's under the HOME read source, and under INV·RETAIN·OWNER the round of
# the rank that holds the write grant, on a cache that is no home, started by
# a writer's release whose record in its EDT's queue the round's last ack
# closes, the home's copy a target over the wire like any other.  The
# baton's tenure exists where the home revokes the write right, the RETAIN
# trees of VAL and INV: a tenure is carried to its next transfer by the next
# INVALIDATE or, under OWNER, by the CONFIRM_ACK's piggyback, and both read
# sources end it at the put-down; each CONFIRM's flip of the holder word
# names the new owner and, under INV·RETAIN·OWNER, advances the word's number,
# which the home sends on a read's redirect.
if(ARTS_VALIDITY STREQUAL "INV" OR
   (ARTS_VALIDITY STREQUAL "VAL" AND ARTS_RETENTION STREQUAL "RETAIN"))
    arts_grant_home_unit(token_home_rounds_valinv 30)
endif()
# inv_owner_list: INV under the OWNER read source keeps the list of readers
# and the invalidation round at the rank that holds the write grant.  Every
# rank of a scenario is played in one process, each with its own descriptor,
# through the arm's, the round's, the grant plane's, the buffer plane's, the
# queue's and the record's sources and the transport's dispatcher, the wire
# stubbed and each message delivered in the order the scenario states: a
# read that crosses a migration is recorded by the holder before it loads its
# writer count, served on a non-zero count and returned to the home on zero,
# echoing its redirect's number, in either order of the ship and the reader's
# bit; the home redirects a returned read of an earlier tenure at once and
# holds one of the current tenure until the CONFIRM, whose flip advances the
# number (15 bits, across its wrap) and whose drain redirects the held reads
# before the CONFIRM_ACK and the baton's step, that frame's last use of the
# home, and a frame whose push follows that drain drains the list itself;
# what the home would send its own rank runs inline; the ship's trailer is
# the holder's list with the holder, one rank word per 64 ranks, merged at
# the new owner, which keeps what it held and clears its own bit; a write half
# that finds every word of the list empty, then no round held, with no record
# of its EDT open makes no record, no entry and no round, and with any of the
# three otherwise it joins the round; a release
# that meets an armed round waits for it, the finisher takes every entry's
# unit, and an owed ack goes to the round's rank; an INVALIDATE handled
# between a reply's packet and its payload's arrival marks the fetch, whose
# ack leaves only once the payload served its reader and the copy is dropped,
# and one handled after both drops the copy and is answered at once; a
# returned read or a redirect that finds no block is answered GONE (in forked
# children), and a
# destroy's answer waits for a read request that is out as a returned read;
# a block with no bytes, a block whose create took no hold and a run of one
# rank; where the teardown's walk is compiled, its rows for the round on a
# cache that is no home and for a read the home still holds.  Only this cell
# compiles the list at the holder.
if(ARTS_VALIDITY STREQUAL "INV" AND ARTS_READ_SOURCE STREQUAL "OWNER")
    arts_grant_home_unit(inv_owner_list 30)
endif()
# FLUSH's home teardown through the arm's own source, the route table's retire
# and the notices' sender stubbed: the destroy begins its round first, and
# only the destroy whose begin won returns the slot and tells the sharers,
# each once, while a second destroy finds the round begun and tells no rank
# again; the round keeps the descriptor and its home line until the last
# answer.  Only this arm
# compiles that teardown, so the test is built and registered in the FLUSH
# tree alone.  flush_write_back_chain: the arm's write-back, through the
# arm's source, the queue's and the cut record's, with the wire stubbed: every
# order of the CTS and the ACK against the frame's and the CTS phase's drops,
# the record's count at each send, each phase's continuation run once by the
# unit that takes the last count, the credit, the record's held counts, and
# the operations parked behind the record run after the ACK's continuation;
# only this arm compiles it too.
if(ARTS_VALIDITY STREQUAL "FLUSH")
    arts_grant_home_unit(flush_home_teardown 30)
    arts_grant_home_unit(flush_write_back_chain 30)
endif()
# publish_flight_chain: a publishing write half whose record lies in the
# releasing EDT's queue, through the flight's, the arm's, the grant plane's,
# the queue's and the record's sources and the transport's dispatcher, with
# the wire stubbed: every order of the CTS and the acknowledgement against
# the frame's drops, the CTS counter's zero-taker sending the PUT and the
# commit once, the covered records' units taken after the handler's landing
# or relaunch, a joiner at a later version relaunched for, the release's edge
# once (never for a publish) with its ship at the zero count, a parked write
# half run at its turn, each PUT's own count on its buffer, records the end
# cut swept; where the injection hooks are compiled, also the steps' own
# check of the units' place, a joiner covered by the flight it joined with two
# EDTs' records closed by one acknowledgement, a join between the handler's
# drain and its landing, and a waiter covered before its frame looked.  Of the
# cells whose write halves publish through queued records it runs on the one
# whose releases hand no grant back; purge_handback_chain is its sibling for
# the other.
if(ARTS_VALIDITY STREQUAL "VAL" AND ARTS_RETENTION STREQUAL "RETAIN" AND
   ARTS_READ_SOURCE STREQUAL "HOME")
    arts_grant_home_unit(publish_flight_chain 30)
endif()
# purge_handback_chain: the hand-back of the write right where a release's
# record and a hand-back sent on its own lie in the releasing EDT's queue,
# through the same sources with the PURGE retention, the wire stubbed: the
# rider on the claimer's own commit leg against every order of the CTS and
# the acknowledgement; a relaunch for a won claim's waiter that carries
# nothing, and that claim's standalone return after its waiter's unit, its
# record charged again for the answer; the count edge that finds the rank's
# last hold and chains the return; a block with no bytes returning from a
# record of its own; a publish and a release that owe nothing; the EDT's
# parked operations run only after the record's last phase; records the end
# cut in each phase swept.  Where the injection hooks are compiled, also
# another EDT's whole release inside a frame's window, and two EDTs' records
# closed by one acknowledgement.  Only the cell whose PURGE hand-backs are
# queued records compiles that frame.
if(ARTS_VALIDITY STREQUAL "VAL" AND ARTS_RETENTION STREQUAL "PURGE" AND
   ARTS_READ_SOURCE STREQUAL "HOME")
    arts_grant_home_unit(purge_handback_chain 30)
endif()
# inv_home_round_chain: a write half on its block's home rank under INV with
# the HOME read source, its record in the releasing EDT's queue and its
# invalidation round run inside the releasing call, through the flight's, the
# arm's, the round's, the grant plane's (with the cell's retention), the
# queue's and the record's sources, with the wire stubbed: the release that
# takes the last write hold while another rank's write request waits at the
# home serves it at its count-dropping edge, exactly once, after the round's
# stamp and after the record's last unit, on the thread that takes that unit
# (the releasing call when the round finds no copy to retire, its hold
# already ended, that call possibly inside another block's held round; the
# round's last INVALIDATE_ACK's call when it is armed, inside its hold); a
# release that a closed record's continuation runs for its EDT while the
# round is held pushes its entry and is taken by the round's loop; the
# round's hold is released.  The flight's step hook names the
# records it watches, so it registers where the injection hooks are compiled.
if(ARTS_DEBUG_INJECTION AND ARTS_VALIDITY STREQUAL "INV" AND
   ARTS_READ_SOURCE STREQUAL "HOME")
    arts_grant_home_unit(inv_home_round_chain 30)
endif()
# The destroy round's last decrement under real threads, through the round's
# own source: two answers let go together on a round's last two units, and
# frames racing their own answers for the last one.  A decrement that leaves
# units owed is its frame's last use of the descriptor, which only a
# ThreadSanitizer tree sees broken whatever the order the threads ran in.
# destroy_round_units: the round's word, [begun | units], through the same
# source with the begin's hold point: one begin wins, a begin that finds the
# round begun (open or ended) takes nothing, two begins held between their
# load and their CAS leave one winner, a begin held there across a whole
# round fails; the retire as its own step and its result; the units charged
# and consumed, the end at begun with one unit, which leaves begun set, a
# finish that finds no unit owed; the retired-home sweep's reading of an open
# and of an ended round.  Every cell compiles the round's own steps the same
# (the answer's arm step acts only under EXCL·RETAIN, which token_pairing_excl
# drives, and the units a frame begins with are each arm's), so the reference
# tree and its Release and sanitizer twins run them.
if(ARTS_TEST_REFERENCE_TREE)
    arts_grant_home_unit(destroy_round_mt 120)
    arts_grant_home_unit(destroy_round_units 60)
endif()

# --- OoO defer/replay engine (ooo.c) ---
# Standalone like the SYNC_*/deque tests: each test TU #includes the runtime's
# ooo.c so the file-static g_ooo_table + engine bodies are compiled in, links
# shared.c for the cb shared-ptr slot, and supplies counting handler stubs +
# a single-slot arts_route_table_reserve_or_lookup + libc malloc shims (no ARTS
# runtime).  ooo.c pulls the generated counter Preamble.h, hence
# ARTS_BUILD_INTERNAL_INCLUDE_DIR.  The engine's kinds are the EDT and event
# kinds, the same in every cell, so its table, drain and rescue paths are
# judged in the reference tree and its twins.
set(OOO_UNIT_TESTS "")
if(ARTS_TEST_REFERENCE_TREE)
    list(APPEND OOO_UNIT_TESTS ooo_table_completeness ooo_toctou_rescue
         ooo_drain_repush)
endif()
foreach(t ${OOO_UNIT_TESTS})
    add_executable(${t} unit/${t}.c
        ${CMAKE_SOURCE_DIR}/libs/src/core/utils/shared.c)
    target_include_directories(${t} PRIVATE
        ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
    # ooo.c (included directly by each test TU) pulls arts/ooo.h which requires
    # exactly one compile-time protocol selection — same reason add_arts_test
    # calls arts_apply_protocol.
    arts_apply_protocol(${t} ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
    target_link_libraries(${t} PRIVATE Threads::Threads)
endforeach()
if(ARTS_TEST_REFERENCE_TREE)
    register_pure_unit_test(ooo_table_completeness)
    register_pure_unit_test(ooo_toctou_rescue TIMEOUT 60)
    register_pure_unit_test(ooo_drain_repush TIMEOUT 60)
endif()

# Everything below up to the end of this section is protocol-independent
# (no data block, or code that carries no protocol branch) and runs in the
# reference tree only.
if(ARTS_TEST_REFERENCE_TREE)
# Forks to probe the ARTS_ERROR death paths of the port contract; loads cfgs
# only, so it binds nothing and needs no runtime.
register_pure_unit_test(config_ports_contract TIMEOUT 30)
set_tests_properties(config_ports_contract PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS config_ports_contract")
# Forks to probe the flux launcher arm's ARTS_ERROR death paths against a
# stub flux CLI the test writes itself; loads cfgs only, binds nothing.
register_pure_unit_test(config_flux_setup TIMEOUT 30)
set_tests_properties(config_flux_setup PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS config_flux_setup")
# A cut record's CTS counter under two threads: one zero, the frame's drop at
# zero meaning the CTS already came, a second zero an assertion (forked
# children, where the library is compiled without NDEBUG: this directory unsets
# it for every test, so the program learns the runtime's flags from here).  It
# links the runtime library and starts no runtime.
string(TOUPPER "${CMAKE_BUILD_TYPE}" _cut_units_bt)
if(NOT "${CMAKE_C_FLAGS} ${CMAKE_C_FLAGS_${_cut_units_bt}}" MATCHES "-DNDEBUG")
    target_compile_definitions(cut_record_units PRIVATE
        ARTS_TEST_RUNTIME_NDEBUG_UNSET=1)
endif()
unset(_cut_units_bt)
register_pure_unit_test(cut_record_units TIMEOUT 60)
set_tests_properties(cut_record_units PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS cut_record_units")
# Whitebox units of the per-EDT queue; each compiles a copy of the queue source
# itself (assertions on) and links the runtime library.  edt_queue_mt defines
# the step hook of the queue's decision points to force its schedules; where a
# unit does not, a step is the schedule-fuzz point, as in the library.
register_pure_unit_test(edt_queue_seq TIMEOUT 120)
set_tests_properties(edt_queue_seq PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS edt_queue_seq")
register_pure_unit_test(edt_queue_mt TIMEOUT 300)
set_tests_properties(edt_queue_mt PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS edt_queue_mt")
# The two calls around a synchronizing atomic: the queue's source and the calls'
# compiled into the unit, every deciding order of the rank's marks forced through
# the calls' step hook, then random programs.
register_pure_unit_test(db_sync_marks TIMEOUT 300)
set_tests_properties(db_sync_marks PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS db_sync_marks")
# The gated queue as a thread's offer of deliveries: pushed by its thread,
# also from inside a delivery, and taken by that thread and by every other;
# every node is delivered once.
register_pure_unit_test(gated_mpsc_mt TIMEOUT 120)
set_tests_properties(gated_mpsc_mt PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS gated_mpsc_mt")
# Occupies one port of a block, declared through its own bind and by a real
# listener, and checks the claim moves off the block and holds the block it
# takes.  It wraps bind at link time.
register_pure_unit_test(port_block_relocation TIMEOUT 30)
target_link_options(port_block_relocation PRIVATE -Wl,--wrap=bind)
set_tests_properties(port_block_relocation PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS port_block_relocation")

# Programs including unit/regpool_numa_sim.h wrap sched_getcpu, syscall and
# fopen at link time; regpool_evict_wait also wraps munmap.
set(_regpool_sim_wrap -Wl,--wrap=sched_getcpu,--wrap=syscall,--wrap=fopen)
set(_regpool_sim_tests regpool_basic regpool_fallback_order
    regpool_topology_order)
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND _regpool_sim_tests ${ARTS_REGPOOL_REPORT_TESTS})
endif()
if(ARTS_DEBUG_INJECTION)
    list(APPEND _regpool_sim_tests ${ARTS_REGPOOL_INJECTION_TESTS})
endif()
foreach(_regpool_sim_test IN LISTS _regpool_sim_tests)
    target_link_options(${_regpool_sim_test} PRIVATE ${_regpool_sim_wrap})
endforeach()
if(ARTS_DEBUG_INJECTION)
    target_link_options(regpool_evict_wait PRIVATE -Wl,--wrap=munmap)
endif()
# regpool_grow_helpers holds a grow's reservation and population calls,
# fails one, and counts the pool's sleeps and the ranges it gives up.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    target_link_options(regpool_grow_helpers PRIVATE
        -Wl,--wrap=madvise,--wrap=mprotect,--wrap=munmap,--wrap=pthread_cond_wait)
endif()

# The pool tests below assert the arena/slab machinery and the confinement
# invariant (every returned pointer resolves through arts_regpool_lookup to a
# registered slab), which only the arena-allocator implementation provides.
# The ARTS_MALLOC=system fallback has no arena/slab concept — it is a plain
# pass-through allocator, so arts_regpool_lookup always misses there by
# design (see regpool.c's non-mimalloc branch).  Those in TEST_PROGRAMS are
# still built under every ARTS_MALLOC config for compile coverage; they run
# only where the invariant they check holds.  Each one runs on a machine it
# describes to the pool (tests/unit/regpool_numa_sim.h) — node count, the
# calling thread's node, each node's free memory, what the machine can still
# give — so it takes the same path and asserts the same thing on every host,
# and none has a SKIP.
if(ARTS_MALLOC STREQUAL "mimalloc")
    register_pure_unit_test(regpool_basic TIMEOUT 60)
    # The candidate order itself, against a supplied distance table.
    register_pure_unit_test(regpool_fallback_order TIMEOUT 60)
    set_tests_properties(regpool_fallback_order PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS regpool_fallback_order")
    # A full node's demand on a declared machine, from the topology read to
    # the pool: the two name a node by one numbering, holes included.
    register_pure_unit_test(regpool_topology_order TIMEOUT 60)
    set_tests_properties(regpool_topology_order PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS regpool_topology_order")
    # The tests that read the pool's shape from its report.
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        # Lazy carving: exactly one node carved at init, another carved by the
        # first allocation of a thread on it.
        register_pure_unit_test(regpool_lazy_carve TIMEOUT 60)
        set_tests_properties(regpool_lazy_carve PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS regpool_lazy_carve")
        # The slab ladder's exact rungs (a node's next slab is half again the
        # largest one mapped for it, on the allocator's granule).
        register_pure_unit_test(regpool_ladder TIMEOUT 60)
        set_tests_properties(regpool_ladder PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS regpool_ladder")
        # A machine whose latency table ties every pair of nodes: a full node's
        # demand goes to its own package's nodes before another package's.
        register_pure_unit_test(regpool_package_order TIMEOUT 60)
        set_tests_properties(regpool_package_order PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS regpool_package_order")
        # A number below the bound that names no node is no node to the pool: it
        # is not listed, grown or placed on.
        register_pure_unit_test(regpool_absent_nodes TIMEOUT 60)
        set_tests_properties(regpool_absent_nodes PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS regpool_absent_nodes")
        # Every node full to its own grow and roomy to every other reader, so the
        # node asked in a full node's stead finds itself full too: init and the
        # exhaustion cascade must still grow.
        register_pure_unit_test(regpool_spill_cycle TIMEOUT 60)
        set_tests_properties(regpool_spill_cycle PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS regpool_spill_cycle")
        # What serves a full node's demand, in order: other nodes' arenas, then
        # slabs placed on other nodes (the caller's set first), then a slab the
        # kernel places.
        register_pure_unit_test(regpool_spill_target TIMEOUT 60)
        set_tests_properties(regpool_spill_target PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS regpool_spill_target")
        # Oversize requests take mappings of their own, retired at free and
        # handed to a later request they fit; where the injected exhaustion is
        # compiled, a full node moves their placement.
        register_pure_unit_test(regpool_direct_oversize TIMEOUT 60)
        set_tests_properties(regpool_direct_oversize PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS regpool_direct_oversize")
        # Threads that find a grow in flight populate its slab's chunks, none
        # sleeps while a chunk is unclaimed, a failed chunk steps the grow down,
        # and a thread of another node does not populate a kernel-placed slab.
        register_pure_unit_test(regpool_grow_helpers TIMEOUT 60)
        set_tests_properties(regpool_grow_helpers PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS regpool_grow_helpers")
        # A full node is read once per cascade: an ask waiting on the declining
        # grow takes its reading, and memory given back clears it.
        register_pure_unit_test(regpool_decline_record TIMEOUT 60)
        set_tests_properties(regpool_decline_record PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS regpool_decline_record")
    endif()
    # The tests that count the pool's cascades, spills or refused binds compile
    # its source with the counting sites recorded (unit/regpool_counted.h), so
    # they link the allocator and the fabric library directly, never the
    # runtime.
    function(add_regpool_counted_test name)
        add_executable(${name} unit/${name}.c)
        target_include_directories(${name} PRIVATE
            ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
            ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
        arts_apply_protocol(${name} ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
        target_link_libraries(${name} PRIVATE
            Threads::Threads mimalloc-static arts::libfabric ${RT_LIBRARY})
        target_link_options(${name} PRIVATE ${_regpool_sim_wrap})
        register_pure_unit_test(${name} TIMEOUT 60)
        set_tests_properties(${name} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS ${name}")
    endfunction()
    # A thread with no part of its heap in a full arena is served from
    # another slab: an allocation never aborts on the room an arena lacks.
    add_regpool_counted_test(regpool_theap_no_room)
    # Room in an arena is per thread and per request class: a refused class
    # moves alone, and its node's other threads and classes stay where they
    # have room.
    add_regpool_counted_test(regpool_room_per_thread)
    # The bytes the pool has mapped, those outside the rank's node set, and the
    # times a node was full, which are the pool's "no room" warnings: compiled
    # in at every level a tree may have.
    add_regpool_counted_test(regpool_mapped_bytes)
    set_test_log_level(regpool_mapped_bytes 1)
    # The pages of a mapping placed on one node that landed on another are
    # moved to it before the mapping is registered, and a node is declined
    # only when neither its free pages nor its file cache could hold it.  It
    # logs the pool's population calls and the ranges it gives up, holds
    # population calls until several threads are in one, and hands the pool a
    # fabric domain of its own that records each registration.  It reads the
    # pool's INFO and WARN lines.
    add_regpool_counted_test(regpool_settle)
    set_test_log_level(regpool_settle 2)
    target_link_options(regpool_settle PRIVATE
        -Wl,--wrap=madvise,--wrap=munmap)
    # Huge pages are asked for under a mapping before it is populated, only of
    # a kernel that gives them on request alone, and only while the mapping's
    # nodes have free ones beyond the margin.
    add_regpool_counted_test(regpool_huge_ask)
    # What this host's kernel records of the pool's mappings: every page
    # resident, and huge pages asked for where the pool asks this kernel.  It
    # prints how much of them lies in huge pages, which is the host's to decide.
    add_regpool_counted_test(regpool_huge_pages)
    # The allocator serves or refuses two requests of one class alike.  It
    # links the allocator directly, with neither the pool nor the runtime.
    add_executable(regpool_request_classes unit/regpool_request_classes.c)
    target_include_directories(regpool_request_classes PRIVATE
        ${ARTS_INTERNAL_INCLUDE_DIR})
    target_link_libraries(regpool_request_classes PRIVATE mimalloc-static
        Threads::Threads)
    register_pure_unit_test(regpool_request_classes TIMEOUT 60)
    set_tests_properties(regpool_request_classes PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS regpool_request_classes")
    # Each request makes and tears down a heap of its own, which
    # ThreadSanitizer instruments throughout, so a THREAD tree budgets for
    # that cost.
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set_tests_properties(regpool_request_classes PROPERTIES TIMEOUT 300)
    endif()
    # Every corruption or misuse the allocator detects ends in the allocator
    # error report, and every pool misuse the pool sees in its fatal error, one
    # forked child per mode.  It links the pool's object and the allocator
    # directly, so the pool, the test's own allocator calls and the report
    # share one allocator.  A Debug tree has a debug build of the allocator
    # (ARTS_TEST_DEBUG_ALLOCATOR): it runs the modes only that build checks,
    # and modes 1 and 2 provoke and expect what that build reports.
    add_executable(allocator_error_abort unit/allocator_error_abort.c
        $<TARGET_OBJECTS:arts_regpool>)
    target_include_directories(allocator_error_abort PRIVATE
        ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
    arts_apply_protocol(allocator_error_abort ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
    target_link_libraries(allocator_error_abort PRIVATE
        Threads::Threads mimalloc-static arts::libfabric ${RT_LIBRARY})
    target_link_options(allocator_error_abort PRIVATE ${_regpool_sim_wrap})
    set(_allocator_error_tests allocator_error_abort)
    arts_add_test(allocator_error_abort
                  COMMAND allocator_error_abort 1 2 3 3b 4 5)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        target_compile_definitions(allocator_error_abort PRIVATE
            ARTS_TEST_DEBUG_ALLOCATOR=1)
        arts_add_test(allocator_error_abort_debug
                      COMMAND allocator_error_abort 6 7 8 9 10 11 12 13)
        list(APPEND _allocator_error_tests allocator_error_abort_debug)
    endif()
    set_tests_properties(${_allocator_error_tests} PROPERTIES
        LABELS "single_node"
        TIMEOUT 120
        RESOURCE_LOCK "pure_unit_test"
        PASS_REGULAR_EXPRESSION "PASS allocator_error_abort: all [0-9]+ modes")
    # The arena path's uniform binding and slab-range guard, read against
    # the pool's own state.
    add_regpool_counted_test(regpool_fast_path)
    # Which retired oversize mapping a request takes and which the pool gives
    # back, from several threads too.
    add_regpool_counted_test(regpool_oversize_reuse)
    set(_regpool_numa_tests regpool_basic regpool_fallback_order
        regpool_topology_order regpool_theap_no_room regpool_room_per_thread
        regpool_mapped_bytes regpool_settle regpool_huge_ask
        regpool_huge_pages
        regpool_fast_path regpool_oversize_reuse ${_allocator_error_tests})
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        list(APPEND _regpool_numa_tests ${ARTS_REGPOOL_REPORT_TESTS})
    endif()
    if(ARTS_DEBUG_INJECTION)
        # Eviction of retired mappings and the unplaced fallback behind it,
        # driven by the force-full override on one node and on two.
        register_pure_unit_test(regpool_evict_retired TIMEOUT 60)
        set_tests_properties(regpool_evict_retired PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS regpool_evict_retired")
        # Retired oversize mappings are torn down outside the pool's lock,
        # and a request that reaches their hand-back waits for a teardown in
        # flight.
        register_pure_unit_test(regpool_evict_wait TIMEOUT 60)
        set_tests_properties(regpool_evict_wait PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS regpool_evict_wait")
        # Lock-free lookups and arena sweeps while oversize requests rewrite
        # a freed table entry under them: a live block always resolves to its
        # own record, and under ThreadSanitizer neither reader races the
        # rewrite.
        register_pure_unit_test(regpool_lookup_vs_rewrite TIMEOUT 60)
        set_tests_properties(regpool_lookup_vs_rewrite PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS regpool_lookup_vs_rewrite")
        # A full node's demand served from the other node, and the pool's end
        # at the allocator's arena table: it fills the table itself, so the
        # pool and it share one allocator.
        add_regpool_counted_test(regpool_spill_and_latch)
        list(APPEND _regpool_numa_tests ${ARTS_REGPOOL_INJECTION_TESTS}
            regpool_spill_and_latch)
    endif()
    # The allocator asks the kernel for the calling thread's node on a
    # machine of several; held to one node, every node query these programs
    # answer is the pool's own.
    set_property(TEST ${_regpool_numa_tests}
        APPEND PROPERTY ENVIRONMENT "MIMALLOC_USE_NUMA_NODES=1")
endif()
# The node meminfo parser is allocator-independent (pure over a stream).
register_pure_unit_test(regpool_node_room TIMEOUT 30)
# The table entry word a lock-free lookup reads: pack and unpack at its
# limits, and the fatal refusal of a range it cannot name, one forked child
# per refusal.  Header-only: no pool, no runtime.
add_executable(regpool_entry_word unit/regpool_entry_word.c)
target_include_directories(regpool_entry_word PRIVATE
    ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
    ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
arts_apply_protocol(regpool_entry_word ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
target_link_libraries(regpool_entry_word PRIVATE Threads::Threads)
register_pure_unit_test(regpool_entry_word TIMEOUT 30)
set_tests_properties(regpool_entry_word PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS regpool_entry_word")

# net_selfsend — whitebox self-send exercise for the libfabric transport core
# (transport/net.c).  It #includes net.c directly (statics under test) with a
# stubbed dispatch symbol, so it must NOT link the ARTS library (that would
# duplicate net.o / the dispatcher).  It links the real registered-pool object
# (bounce-buffer path needs registered memory) + mimalloc + libfabric, and
# builds only when the arena allocator is selected (registered slabs require
# it).  No ARTS runtime, no ports -> a pure unit test.
if(ARTS_MALLOC STREQUAL "mimalloc")
    add_executable(net_selfsend unit/net_selfsend.c $<TARGET_OBJECTS:arts_regpool>)
    target_include_directories(net_selfsend PRIVATE
        ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
    arts_apply_protocol(net_selfsend ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
    set_test_log_level(net_selfsend 2)
    target_link_libraries(net_selfsend PRIVATE
        Threads::Threads mimalloc-static arts::libfabric ${RT_LIBRARY})
    register_pure_unit_test(net_selfsend TIMEOUT 60)
    set_tests_properties(net_selfsend PROPERTIES ENVIRONMENT "FI_PROVIDER=tcp")

    # net_rendezvous — whitebox one-sided data plane (fi_writedata PUT into a
    # pre-registered landing buffer + txid immediate pairing).  Same standalone
    # harness shape as net_selfsend (includes net.c; must not link libarts).
    add_executable(net_rendezvous unit/net_rendezvous.c $<TARGET_OBJECTS:arts_regpool>)
    target_include_directories(net_rendezvous PRIVATE
        ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
    arts_apply_protocol(net_rendezvous ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
    set_test_log_level(net_rendezvous 2)
    target_link_libraries(net_rendezvous PRIVATE
        Threads::Threads mimalloc-static arts::libfabric ${RT_LIBRARY})
    register_pure_unit_test(net_rendezvous TIMEOUT 60)
    set_tests_properties(net_rendezvous PROPERTIES ENVIRONMENT "FI_PROVIDER=tcp")

    # net_rdzv_slots — whitebox for the rendezvous pairing table: one slot at
    # level 0 and two below, so every txid collides and chains grow; three
    # threads raise both events of about a million txids in random orders.
    # Same standalone harness shape as net_rendezvous; no fabric comes up.
    add_executable(net_rdzv_slots unit/net_rdzv_slots.c $<TARGET_OBJECTS:arts_regpool>)
    target_include_directories(net_rdzv_slots PRIVATE
        ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
    arts_apply_protocol(net_rdzv_slots ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
    set_test_log_level(net_rdzv_slots 2)
    target_link_libraries(net_rdzv_slots PRIVATE
        Threads::Threads mimalloc-static arts::libfabric ${RT_LIBRARY})
    register_pure_unit_test(net_rdzv_slots TIMEOUT 120)
    set_tests_properties(net_rdzv_slots PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS net_rdzv_slots")

    # net_rdzv_discard — whitebox for the teardown's end of the pairing table:
    # after quiesce closes the endpoint, reclaim runs the discard of each
    # unpaired expectation once, releasing the landing and the counted handle
    # its context owns before the pool's cleanup, and no callback for anything
    # else; after a failed endpoint close it releases nothing.  Same standalone
    # harness shape as net_rendezvous (shared.c included for the counted
    # handles).
    add_executable(net_rdzv_discard unit/net_rdzv_discard.c $<TARGET_OBJECTS:arts_regpool>)
    target_include_directories(net_rdzv_discard PRIVATE
        ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
    arts_apply_protocol(net_rdzv_discard ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
    set_test_log_level(net_rdzv_discard 2)
    target_link_libraries(net_rdzv_discard PRIVATE
        Threads::Threads mimalloc-static arts::libfabric ${RT_LIBRARY})
    register_pure_unit_test(net_rdzv_discard TIMEOUT 60)
    set_tests_properties(net_rdzv_discard PROPERTIES
        ENVIRONMENT "FI_PROVIDER=tcp"
        PASS_REGULAR_EXPRESSION "PASS net_rdzv_discard")

    # regpool_mr_close_kept — whitebox for a registration whose close fails at
    # teardown: unregister keeps its handle and key and reports it, quiesce
    # then reports inbound writes not shut out, reclaim keeps the recv
    # buffers, and neither a second unregister nor the cleanup retries the
    # close or unmaps the range.  Same standalone harness shape as
    # net_rendezvous.
    add_executable(regpool_mr_close_kept unit/regpool_mr_close_kept.c $<TARGET_OBJECTS:arts_regpool>)
    target_include_directories(regpool_mr_close_kept PRIVATE
        ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
    arts_apply_protocol(regpool_mr_close_kept ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
    set_test_log_level(regpool_mr_close_kept 2)
    target_link_libraries(regpool_mr_close_kept PRIVATE
        Threads::Threads mimalloc-static arts::libfabric ${RT_LIBRARY})
    register_pure_unit_test(regpool_mr_close_kept TIMEOUT 60)
    set_tests_properties(regpool_mr_close_kept PROPERTIES
        ENVIRONMENT "FI_PROVIDER=tcp"
        PASS_REGULAR_EXPRESSION "PASS regpool_mr_close_kept")

    # net_tx_accounting — whitebox for the outstanding-transmit count: the
    # posting threads' per-ring counts against the CQ token holder's
    # completions, read by several senders while one thread reaps, and the
    # quiesce that reaps by it before it frees the rings.  Same standalone
    # harness shape as net_selfsend.
    add_executable(net_tx_accounting unit/net_tx_accounting.c $<TARGET_OBJECTS:arts_regpool>)
    target_include_directories(net_tx_accounting PRIVATE
        ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
    arts_apply_protocol(net_tx_accounting ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
    set_test_log_level(net_tx_accounting 2)
    target_link_libraries(net_tx_accounting PRIVATE
        Threads::Threads mimalloc-static arts::libfabric ${RT_LIBRARY})
    register_pure_unit_test(net_tx_accounting TIMEOUT 120)
    set_tests_properties(net_tx_accounting PROPERTIES
        ENVIRONMENT "FI_PROVIDER=tcp"
        PASS_REGULAR_EXPRESSION "PASS net_tx_accounting")

    # net_src_bind — whitebox for arts_net_init's steering hints: net_interface
    # source-bind (loopback), fabric_domain pin, the fatal missing-interface
    # contract and a one-host run's loopback bind.  Same standalone harness
    # shape as net_selfsend.
    add_executable(net_src_bind unit/net_src_bind.c $<TARGET_OBJECTS:arts_regpool>)
    target_include_directories(net_src_bind PRIVATE
        ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
    arts_apply_protocol(net_src_bind ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
    set_test_log_level(net_src_bind 2)
    target_link_libraries(net_src_bind PRIVATE
        Threads::Threads mimalloc-static arts::libfabric ${RT_LIBRARY})
    register_pure_unit_test(net_src_bind TIMEOUT 60)

    # net_gate_drop_fabric — whitebox for a SHUTDOWN frame at the reap, over a
    # self-only fabric: a progress call enters the shutdown before it
    # dispatches the rest of its burst and never dispatches the frame, and a
    # send held in the ring-full spin stands down once its own reap took the
    # frame in.  It also sends a destroy answer through the send core: one
    # sent after the gate closed is neither counted, queued nor delivered,
    # and, where the injection hooks are compiled, neither is it held; the
    # answers the hold took leave once each in the order they were held when
    # it opens, are dropped by a gate that closed before the open, and are
    # freed unsent by quiesce; an answer another thread held is sent by the
    # opener, a sender stopped before its push across the open sends its
    # answer itself, and one stopped across another sender's push is held
    # after it.
    # Same standalone harness shape as net_selfsend.
    add_executable(net_gate_drop_fabric unit/net_gate_drop_fabric.c $<TARGET_OBJECTS:arts_regpool>)
    target_include_directories(net_gate_drop_fabric PRIVATE
        ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
    arts_apply_protocol(net_gate_drop_fabric ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
    set_test_log_level(net_gate_drop_fabric 2)
    target_link_libraries(net_gate_drop_fabric PRIVATE
        Threads::Threads mimalloc-static arts::libfabric ${RT_LIBRARY})
    register_pure_unit_test(net_gate_drop_fabric TIMEOUT 60)
    set_tests_properties(net_gate_drop_fabric PROPERTIES
        ENVIRONMENT "FI_PROVIDER=tcp"
        PASS_REGULAR_EXPRESSION "PASS net_gate_drop_fabric")
endif()

# net_gate_drop — whitebox for the send gate (transport/net.c): a send after
# the gate closed is dropped with its free run, a one-sided PUT stops at its
# first dropped piece, the ring-full spin stands down at its next pass, and
# the SHUTDOWN post asks about and injects to contacted peers only.  It holds
# every token a send could progress with, so no fabric comes up and nothing
# is drawn from the registered pool: it builds under either allocator.
add_executable(net_gate_drop unit/net_gate_drop.c $<TARGET_OBJECTS:arts_regpool>)
target_include_directories(net_gate_drop PRIVATE
    ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
    ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
arts_apply_protocol(net_gate_drop ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
set_test_log_level(net_gate_drop 2)
target_link_libraries(net_gate_drop PRIVATE
    Threads::Threads arts::libfabric ${RT_LIBRARY})
if(ARTS_MALLOC STREQUAL "mimalloc")
    target_link_libraries(net_gate_drop PRIVATE mimalloc-static)
endif()
register_pure_unit_test(net_gate_drop TIMEOUT 60)
set_tests_properties(net_gate_drop PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS net_gate_drop")

# net_addr_frame_bound — whitebox for the bootstrap address-frame length bound
# (arts_net_addr_frame_ok in net.h).  Header-only: it exercises the pure
# predicate, so it needs the internal include dir but no libfabric/runtime link.
add_executable(net_addr_frame_bound unit/net_addr_frame_bound.c)
target_include_directories(net_addr_frame_bound PRIVATE
    ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
    ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
arts_apply_protocol(net_addr_frame_bound ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
target_link_libraries(net_addr_frame_bound PRIVATE Threads::Threads)
register_pure_unit_test(net_addr_frame_bound)

# --- Foundation concurrency primitives (standalone — no ARTS runtime) ---
# Exercise arts_shared_ptr_t (shared.c) in isolation.  These deliberately do
# NOT link the ARTS library: they provide their own libc-backed
# arts_calloc_aligned/arts_free shims, so the foundation is validated regardless of
# the runtime's build state.  libatomic + -mcx16 come from the global
# top-level setup.
set(SYNC_SHARED_TESTS shared_basic shared_aba)
foreach(t ${SYNC_SHARED_TESTS})
    add_executable(${t} unit/${t}.c
        ${CMAKE_SOURCE_DIR}/libs/src/core/utils/shared.c)
    target_include_directories(${t} PRIVATE
        ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
    target_link_libraries(${t} PRIVATE Threads::Threads)
    register_pure_unit_test(${t})
endforeach()

# --- Event state decider (event_arbiter.c) ---
# Pure function of the packed event word, so the table is driven directly with
# no runtime and no link.  Same standalone shape as the SYNC_* tests.  No cell
# changes event_arbiter.c, so only the reference tree registers it.
if(ARTS_TEST_REFERENCE_TREE)
add_executable(event_compute_next unit/event_compute_next.c)
target_include_directories(event_compute_next PRIVATE
    ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
    ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
arts_apply_protocol(event_compute_next ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
register_pure_unit_test(event_compute_next)
endif()

# --- Route-table slot reclamation (route_table.c) ---
# Standalone like the SYNC_* tests: the test TU includes route_table.c, guid.c
# and shared.c and supplies libc-backed allocator stubs, so no ARTS library
# link is needed.  route_table.c carries no protocol conditionals, so no cell
# changes it and only the reference tree registers it.  Drives concurrent
# duplicate destroy against install to assert the slot-return is single-flight:
# a caller that did not win must not free, drain or unbind a slot that another
# GUID now owns.
# Also drives late re-reservations of destroyed GUIDs against racing lookups —
# the state in which a freed slot's key word can repeat a key it no longer
# answers for — pinning that a lookup verifies the object it pinned, not the
# word.
if(ARTS_TEST_REFERENCE_TREE)
add_executable(route_table_reclaim_dupdestroy
    unit/route_table_reclaim_dupdestroy.c)
target_include_directories(route_table_reclaim_dupdestroy PRIVATE
    ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
    ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
arts_apply_protocol(route_table_reclaim_dupdestroy ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
target_link_libraries(route_table_reclaim_dupdestroy PRIVATE Threads::Threads)
register_pure_unit_test(route_table_reclaim_dupdestroy TIMEOUT 120)

# route_table_dup_reserve: two reservers of one key across the return of the
# key's first probe slot must end with one published slot, the one holding the
# object, which never moves; a create of the next generation during the later
# claim loses to the live one; a retiring slot is waited out (deterministic,
# via the reservation's after-miss and after-claim injection points).  Like
# route_table_reclaim_dupdestroy, only the reference tree registers it.
add_executable(route_table_dup_reserve unit/route_table_dup_reserve.c)
target_include_directories(route_table_dup_reserve PRIVATE
    ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
    ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
arts_apply_protocol(route_table_dup_reserve ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
target_link_libraries(route_table_dup_reserve PRIVATE Threads::Threads)
register_pure_unit_test(route_table_dup_reserve TIMEOUT 30)
set_tests_properties(route_table_dup_reserve PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS route_table_dup_reserve")
endif()

# --- Work-stealing deque (deque.c) + array_list (array_list.c) ---
# Standalone like the SYNC_* tests above: each compiles the target source TU
# directly and provides its own libc-backed arts_calloc_aligned/arts_free
# (deque) or arts_malloc/arts_free (array_list), so no ARTS library link is
# needed.  deque_single_thread pins the owner-side contract (LIFO at the
# owner's end, FIFO at the steal end, growth and index wrap); the race tests
# check that the owner and its stealers take every pushed item exactly once:
# deque_chaselev_race under concurrent steals and growth,
# deque_last_element_tiebreak on the single remaining element, and
# deque_grow_during_steal that a stealer never reads a slot the grow has not
# copied.  Each hand-off from the owner to a stealer is a happens-before edge
# ThreadSanitizer sees, so a report there is a defect.
set(DEQUE_UNIT_TESTS
    deque_single_thread deque_chaselev_race deque_last_element_tiebreak
    deque_grow_during_steal)
foreach(t ${DEQUE_UNIT_TESTS})
    add_executable(${t} unit/${t}.c
        ${CMAKE_SOURCE_DIR}/libs/src/core/utils/deque.c)
    target_include_directories(${t} PRIVATE
        ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
    target_link_libraries(${t} PRIVATE Threads::Threads)
endforeach()
register_pure_unit_test(deque_single_thread)
register_pure_unit_test(deque_chaselev_race TIMEOUT 60)
register_pure_unit_test(deque_last_element_tiebreak TIMEOUT 60)
register_pure_unit_test(deque_grow_during_steal TIMEOUT 60)

add_executable(array_list_basic unit/array_list_basic.c
    ${CMAKE_SOURCE_DIR}/libs/src/core/utils/array_list.c)
target_include_directories(array_list_basic PRIVATE
    ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
    ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
target_link_libraries(array_list_basic PRIVATE Threads::Threads)
register_pure_unit_test(array_list_basic)

# --- malloc.c allocator + footprint, diag.c timestamp/printf ---
# Each test #includes the target runtime .c TU directly (with the heavy header
# include guards pre-defined + minimal ARTS_ERROR/ARTS_ALIGNED/footprint stubs
# inside the test), so no extra source and no ARTS library link is needed.
# malloc_alignment is the ASan target (heap safety + a-aligned user pointers);
# malloc_footprint_balance asserts that matched alloc/realloc/free sequences
# leave BYTES_MEMORY_FOOTPRINT at net zero, single-threaded and concurrently,
# and that each free takes out what its allocation added, over sizes and
# alignments, on the allocator build the tree's build type selects.
# diag_timestamp pins per-thread monotonicity, the CLOCK_MONOTONIC source and
# that arts_printf's prefix and body reach stdout as one line.
set(MISC_UTIL_UNIT_TESTS
    malloc_footprint_balance malloc_alignment diag_timestamp)
foreach(t ${MISC_UTIL_UNIT_TESTS})
    add_executable(${t} unit/${t}.c)
    target_include_directories(${t} PRIVATE
        ${ARTS_PUBLIC_INCLUDE_DIR} ${ARTS_INTERNAL_INCLUDE_DIR}
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
    target_link_libraries(${t} PRIVATE Threads::Threads)
endforeach()
# These tests #include malloc.c directly; when mimalloc is selected the TU
# needs <mimalloc.h> on its include path, inherited from mimalloc-static.
if(ARTS_MALLOC STREQUAL "mimalloc")
    foreach(t malloc_footprint_balance malloc_alignment)
        target_link_libraries(${t} PRIVATE mimalloc-static)
    endforeach()
endif()
register_pure_unit_test(malloc_footprint_balance TIMEOUT 60)
register_pure_unit_test(malloc_alignment)
register_pure_unit_test(diag_timestamp TIMEOUT 60)

endif()


# The calls that act on a hold mid-body, arts_db_downgrade_release and
# arts_db_publish.  Every program ends with a quiescent shutdown, so the
# teardown walk's markers fail it.  SINGLE adds the one-rank run, VARIANTS
# replaces the default multinode set, and FUZZ adds a 2n_8w_2p run under the
# scheduler fuzz where the hooks are compiled.
function(arts_hold_test test program)
    cmake_parse_arguments(ARG "SINGLE;FUZZ" "" "ARGS;VARIANTS" ${ARGN})
    if(ARG_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "arts_hold_test(${test}): unexpected "
                "arguments '${ARG_UNPARSED_ARGUMENTS}'")
    endif()
    set(_names "")
    if(ARG_SINGLE)
        arts_test_cfg(_cfg 1n_20w)
        arts_add_test(${test} COMMAND ${program} ${ARG_ARGS})
        set_tests_properties(${test} PROPERTIES
            LABELS "single_node"
            TIMEOUT 120
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}")
        list(APPEND _names ${test})
    endif()
    if(NOT ARG_VARIANTS)
        set(ARG_VARIANTS ${ARTS_TEST_MULTINODE_VARIANTS})
    endif()
    set(_runs "")
    foreach(_v IN LISTS ARG_VARIANTS)
        list(APPEND _runs ${_v})
    endforeach()
    if(ARG_FUZZ AND ARTS_DEBUG_INJECTION)
        list(APPEND _runs 2n_8w_2p_fuzz)
    endif()
    foreach(_r IN LISTS _runs)
        string(REGEX REPLACE "_fuzz$" "" _v ${_r})
        arts_test_cfg(_cfg ${_v})
        set(_env "ARTS_CONFIG=${_cfg}")
        if(NOT _r STREQUAL _v)
            list(APPEND _env "ARTS_SCHED_FUZZ=25")
        endif()
        arts_add_multinode_test(${test}_${_r} COMMAND ${program} ${ARG_ARGS})
        arts_test_properties(${test}_${_r} PROPERTIES
            LABELS "multinode;coherence_stress"
            TIMEOUT 180
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "${_env}")
        list(APPEND _names ${test}_${_r})
    endforeach()
    arts_test_properties(${_names} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: ${program}"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endfunction()

set(_hold_excl OFF)
if(ARTS_VALIDITY STREQUAL "EXCL")
    set(_hold_excl ON)
endif()
set(_hold_home OFF)
if((ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV")
   AND ARTS_READ_SOURCE STREQUAL "HOME")
    set(_hold_home ON)
endif()

# arts_db_downgrade_release: a write hold becomes a read hold.  Both kinds of
# write hold handed on, homes chosen by rank count; the alias trio; the
# destroys ordered after the read hold; the calls that change nothing.
add_arts_test(db_downgrade_handoff)
arts_hold_test(db_downgrade_handoff db_downgrade_handoff SINGLE FUZZ)
add_arts_test(db_downgrade_alias)
if(_hold_excl)
    arts_hold_test(db_downgrade_alias db_downgrade_alias SINGLE FUZZ)
else()
    arts_hold_test(db_downgrade_alias db_downgrade_alias SINGLE)
endif()
add_arts_test(db_downgrade_destroy)
if(_hold_excl)
    arts_hold_test(db_downgrade_destroy db_downgrade_destroy SINGLE FUZZ)
else()
    arts_hold_test(db_downgrade_destroy db_downgrade_destroy SINGLE)
endif()
add_arts_test(db_downgrade_noop)
arts_hold_test(db_downgrade_noop db_downgrade_noop SINGLE
               VARIANTS 2n_9w_1p 2n_8w_2p)

# Locations no concurrent writer writes keep the downgrader's view.  A writer
# on D's rank reaches D's storage on every arm.  A remote writer's bytes land
# in D's storage (D on the home) only under {VAL,INV}·HOME and FLUSH; under
# {VAL,INV}·OWNER they stay with the writer, and under EXCL the writer is
# admitted only after D's read hold, so there D reads for a bounded time.  The
# serve-demote form is EXCL·RETAIN.
add_arts_test(db_downgrade_disjoint)
arts_hold_test(db_downgrade_disjoint_local db_downgrade_disjoint
               ARGS local wait VARIANTS 2n_9w_1p 2n_8w_2p FUZZ)
if(_hold_home OR ARTS_VALIDITY STREQUAL "FLUSH")
    arts_hold_test(db_downgrade_disjoint_remote db_downgrade_disjoint
                   ARGS remote wait VARIANTS 2n_9w_1p 2n_8w_2p FUZZ)
else()
    arts_hold_test(db_downgrade_disjoint_remote db_downgrade_disjoint
                   ARGS remote nowait VARIANTS 2n_9w_1p 2n_8w_2p FUZZ)
endif()
if(_hold_excl AND ARTS_RETENTION STREQUAL "RETAIN")
    arts_hold_test(db_downgrade_disjoint_demote db_downgrade_disjoint
                   ARGS demote wait VARIANTS 2n_9w_1p 2n_8w_2p FUZZ)
endif()

# Two writers of one rank share the turn and one of them downgrades: two
# overlapping write acquisitions, outside CDAG.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
    add_arts_test(db_downgrade_cowriter)
    if(_hold_excl)
        arts_hold_test(db_downgrade_cowriter db_downgrade_cowriter SINGLE
                       VARIANTS 2n_9w_1p 2n_8w_2p FUZZ)
    else()
        arts_hold_test(db_downgrade_cowriter db_downgrade_cowriter SINGLE
                       VARIANTS 2n_9w_1p 2n_8w_2p)
    endif()
endif()

# The state a downgrade leaves, read where it lives.  The creator's buffer
# reference count is read through a function the runtime defines only where
# it is compiled without NDEBUG; this directory compiles every test with
# NDEBUG unset, so the program learns the runtime's flags from here.
add_arts_test(db_downgrade_word)
string(TOUPPER "${CMAKE_BUILD_TYPE}" _downgrade_bt)
if(NOT "${CMAKE_C_FLAGS} ${CMAKE_C_FLAGS_${_downgrade_bt}}" MATCHES "-DNDEBUG")
    target_compile_definitions(db_downgrade_word PRIVATE
        ARTS_TEST_RUNTIME_NDEBUG_UNSET=1)
endif()
unset(_downgrade_bt)
if(_hold_excl)
    arts_hold_test(db_downgrade_word db_downgrade_word SINGLE
                   VARIANTS 2n_9w_1p 2n_8w_2p FUZZ)
else()
    arts_hold_test(db_downgrade_word db_downgrade_word SINGLE
                   VARIANTS 2n_9w_1p 2n_8w_2p)
endif()

# arts_db_publish: a write hold's writes published and the hold kept.  Where
# the block's home is changes what a publish sends (the payload goes to the
# home only from another rank, under {VAL,INV}·HOME and FLUSH; INV's round runs
# at the home under HOME and at the writer's rank under OWNER; under OWNER a
# reader off the writer's rank is sent to it), so each far shape runs with the
# home on the publisher's rank, on the readers' rank and on a third rank.  A
# create's hold reaches the arm through its own entry and, off the home under
# HOME and FLUSH, is the block's first publication.  Under VAL, INV and FLUSH a
# reader on another rank is answered while the publisher holds the block; under
# EXCL it is admitted only at the hold's end, so there only the near shapes,
# whose readers share the publisher's rank, can end, and no far shape
# registers.  Near on FLUSH is a reader off the home, which shares no bytes
# with a writer of its own rank.  On one rank every reader shares the
# publisher's bytes, so a SINGLE run shows only that the call works where
# nothing is sent.
set(_pub_copy OFF)
if(ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV"
   OR ARTS_VALIDITY STREQUAL "FLUSH")
    set(_pub_copy ON)
endif()
add_arts_test(db_publish_handoff)
if(_pub_copy)
    arts_hold_test(db_publish_handoff_dep_self db_publish_handoff
                   ARGS dep self far SINGLE VARIANTS 2n_9w_1p 2n_8w_2p FUZZ)
    arts_hold_test(db_publish_handoff_dep_peer db_publish_handoff
                   ARGS dep peer far VARIANTS 2n_9w_1p 2n_8w_2p FUZZ)
    arts_hold_test(db_publish_handoff_dep_third db_publish_handoff
                   ARGS dep third far VARIANTS 4n_4w_1p)
    arts_hold_test(db_publish_handoff_created_self db_publish_handoff
                   ARGS created self far VARIANTS 2n_9w_1p 2n_8w_2p)
    arts_hold_test(db_publish_handoff_created_peer db_publish_handoff
                   ARGS created peer far VARIANTS 2n_9w_1p 2n_8w_2p FUZZ)
    arts_hold_test(db_publish_handoff_created_third db_publish_handoff
                   ARGS created third far VARIANTS 4n_4w_1p)
endif()
if(_hold_excl)
    arts_hold_test(db_publish_handoff_near_self db_publish_handoff
                   ARGS dep self near SINGLE VARIANTS 2n_9w_1p 2n_8w_2p)
endif()
if(_hold_excl OR ARTS_VALIDITY STREQUAL "FLUSH")
    arts_hold_test(db_publish_handoff_near_peer db_publish_handoff
                   ARGS dep peer near VARIANTS 2n_9w_1p 2n_8w_2p)
    arts_hold_test(db_publish_handoff_near_created db_publish_handoff
                   ARGS created peer near VARIANTS 2n_9w_1p 2n_8w_2p)
endif()

# The calls of arts_db_publish that change nothing, and its sequences with
# the other calls on a hold; every write acquisition of a block is ordered
# after the previous one's release.
add_arts_test(db_publish_noop)
arts_hold_test(db_publish_noop db_publish_noop SINGLE
               VARIANTS 2n_9w_1p 2n_8w_2p)

# An EDT's many holds given up one by one, in slot order, in reverse and
# shuffled, each handed on at once: with aliases, created blocks, a publish, a
# downgrade or a store-side call before, twice, and half left to the end.
# Which releases open a record of the EDT's queue is the cell's answer.
add_arts_test(db_release_orders)
arts_hold_test(db_release_orders db_release_orders SINGLE FUZZ)

# The state a publish leaves, read where it lives: VAL's and INV's grant
# word and version, EXCL's cache word, FLUSH's PUT credit and slot.
add_arts_test(db_publish_word)
if(_hold_excl)
    arts_hold_test(db_publish_word db_publish_word SINGLE
                   VARIANTS 2n_9w_1p 2n_8w_2p FUZZ)
else()
    arts_hold_test(db_publish_word db_publish_word SINGLE
                   VARIANTS 2n_9w_1p 2n_8w_2p)
endif()
unset(_pub_copy)
unset(_hold_excl)
unset(_hold_home)

# Writers sharing their rank's write turn on one block release it, downgrade
# and hand their bytes to readers, round after round, all on one rank.  On a
# run of one rank no other rank can hold a copy, so an INV release runs no
# invalidation round; where the tree captures the counters, the record holds
# no round over the 1 + 32 x 8 write acquisitions.  No round also means no
# publish flight: a one-rank flight's publish runs the home's round inline.
# The writers' acquisitions overlap, which CDAG forbids; the round is INV's,
# so the INV trees register it.
if(ARTS_VALIDITY STREQUAL "INV")
    add_arts_test(db_shared_turn_release)
    set(_turn_rec "")
    arts_counters_captured(_turn_c NUM_INVALIDATE_ROUND NUM_DB_ACQUIRE_WRITE)
    if(_turn_c)
        set(_turn_rec RECORDS 1 RECORD_CHECK record_values.cmake
                      0:NUM_INVALIDATE_ROUND=0 0:NUM_DB_ACQUIRE_WRITE=257)
    endif()
    register_single_node_test(db_shared_turn_release TIMEOUT 120 ${_turn_rec})
    set_tests_properties(db_shared_turn_release PROPERTIES
        PASS_REGULAR_EXPRESSION
            "PASS: db_shared_turn_release 32 rounds x 8 writers"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    unset(_turn_rec)
    unset(_turn_c)
endif()

# One rank's write turn on a block ended in each shape a turn's last write
# release can take, with the home's own writer queued behind the turn: a
# value oracle on every cell for the release that takes its rank's last hold
# while another flight of the rank is in the air.  Its writers share the turn
# unordered, which CDAG forbids.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
    add_arts_test(db_write_turn_shapes)
    register_multinode_test(db_write_turn_shapes TIMEOUT 120)
    foreach(_v IN LISTS ARTS_TEST_MULTINODE_VARIANTS)
        arts_test_properties(db_write_turn_shapes_${_v} APPEND PROPERTIES
            LABELS "coherence_stress")
        arts_test_properties(db_write_turn_shapes_${_v} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: db_write_turn_shapes 60 rounds"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
endif()

# The same rounds with their publish-flight steps held on the writing rank
# (arts_db_publish_step_hook) so that every round takes one schedule in which
# the release that takes the rank's last hold, and owes the hand-back, meets
# another flight of its rank or claims its own: in its own tenure
# (same_tenure), from the previous tenure, whose ACK is taken beside the next
# grant on two progress threads (next_tenure), and by joining a flight
# (joined).  A write half's wait is a record in its EDT's queue on both PURGE
# cells, and the acknowledgement takes the covered records' units only after
# its own transition, so a release wins the last hold's claim only once every
# other writer's edge ran after that flight, and only a later tenure's claim
# meets a flight in the air: same_tenure forces the claimer's own flight to
# carry the hand-back, and joined meets the previous tenure's flight.  A
# payload leg sent after the hand-back lands while the right is at the home,
# which a Debug home refuses.  Each hold is bounded by PURGE_HANDBACK_HOLD_MS,
# which a ThreadSanitizer tree scales with its TIMEOUT, so a round that does
# not form fails the run.
if(ARTS_DEBUG_INJECTION AND
   (ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV") AND
   ARTS_RETENTION STREQUAL "PURGE")
    add_arts_test(purge_handback)
    set(_hb_hold_ms 10000)
    set(_hb_timeout 120)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_hb_hold_ms 60000)
        set(_hb_timeout 600)
    endif()
    set(_hb_list same_tenure:2n_9w_1p:pubrel,relrel3
                 next_tenure:2n_8w_2p:chain joined:2n_8w_2p:chain)
    foreach(_hb IN LISTS _hb_list)
        string(REPLACE ":" ";" _hb "${_hb}")
        list(GET _hb 0 _mode)
        list(GET _hb 1 _variant)
        list(GET _hb 2 _shapes)
        arts_test_cfg(_cfg ${_variant})
        arts_add_multinode_test(purge_handback_${_mode}_${_variant}
                                COMMAND purge_handback ${_shapes} 20)
        arts_test_properties(purge_handback_${_mode}_${_variant} PROPERTIES
            LABELS "multinode"
            TIMEOUT ${_hb_timeout}
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};PURGE_HANDBACK_MODE=${_mode};PURGE_HANDBACK_HOLD_MS=${_hb_hold_ms}"
            PASS_REGULAR_EXPRESSION
                "PASS: purge_handback ${_mode}: 20 of 20 rounds formed"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
    unset(_hb)
    unset(_hb_list)
    unset(_hb_hold_ms)
    unset(_hb_timeout)
    unset(_mode)
    unset(_variant)
    unset(_shapes)
    unset(_cfg)
endif()

# A publish flight's acknowledgement takes the units of the records it
# covered only after its landing or its relaunch, on the cells whose write
# halves are records in their EDT's queue (VAL and INV under the HOME read
# source, either retention; under INV the home's round finds no copy to
# retire and finishes on the thread that ran it, and under PURGE the landed
# round's release, the rank's last hold, carries the hand-back on its own
# flight): rank 1's publish-flight steps
# (arts_db_publish_step_hook) are read there, each acknowledgement held at
# its entry until the frames it races dropped their own units, and at the
# handler's LOOKED, LANDED and RELAUNCHED steps every record it covers must
# still owe its units; each round's checker, after the records' parked
# satisfies, finds them closed.  Alternate rounds land and relaunch.  Each
# hold is bounded by the program's second argument, which a ThreadSanitizer
# tree scales with its TIMEOUT, so a round that does not form fails the run.
# The last checker ends the run once the releasers' parked satisfies ran, not
# after those EDTs' ends, which wait behind the same records: the end can
# overtake them, so the walk's count line is legal here.  A violation fails
# the test, and so do a skipped walk and a count line that shows a runnable
# EDT or a parked message left.
if(ARTS_DEBUG_INJECTION AND ARTS_VALIDITY MATCHES "^(VAL|INV)$" AND
   ARTS_READ_SOURCE STREQUAL "HOME")
    add_arts_test(pub_ack_units_after_transition)
    set(_pa_hold_ms 10000)
    set(_pa_timeout 120)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_pa_hold_ms 60000)
        set(_pa_timeout 600)
    endif()
    register_multinode_test(pub_ack_units_after_transition
        TIMEOUT ${_pa_timeout} ARGS 20 ${_pa_hold_ms}
        VARIANTS 2n_9w_1p 2n_8w_2p)
    set(_pa_fail "FAIL:" "QUIESCENCE-DEBUG: ([1-9]|[^0-9 ])"
        "QUIESCENCE-DEBUG: [^\n]*(queued_edts|ooo)=[1-9]"
        "teardown skipped: (origin|the node|[0-9]+ thread\\(s\\) (stopped mid-transition|still running))")
    foreach(_v 2n_9w_1p 2n_8w_2p)
        arts_test_properties(pub_ack_units_after_transition_${_v} PROPERTIES
            PASS_REGULAR_EXPRESSION
                "PASS: pub_ack_units_after_transition: 20 rounds"
            FAIL_REGULAR_EXPRESSION "${_pa_fail}")
    endforeach()
    unset(_pa_fail)
    unset(_pa_hold_ms)
    unset(_pa_timeout)
endif()

# Two writers of one block on its home rank under INV with the HOME read
# source, where the invalidation round runs inside the releasing call: no
# other rank holds a copy, so every round finishes on the worker that ran it,
# and its acknowledgement there closes the other writer's record and runs
# that writer's parked satisfy and parked publish, whose entry the held round
# takes from its loop.  The block's publish-flight steps
# (arts_db_publish_step_hook) are held on the home so that the rounds take, in
# turn, the three legal schedules in which the other writer joins the
# claimer's flight and is covered, joins after its stamp and is covered by the
# relaunch, or claims a later flight whose entry the held round takes.  Each
# hold is bounded by the program's second argument, which a ThreadSanitizer
# tree scales with its TIMEOUT; a round that does not form fails the run, and
# a record that no thread closes leaves it to its TIMEOUT.  A one-rank run
# publishes nothing, so only the two-rank variants run it.  Each round's
# checker follows every EDT's completion, so the end is quiescent.
if(ARTS_DEBUG_INJECTION AND ARTS_VALIDITY STREQUAL "INV" AND
   ARTS_READ_SOURCE STREQUAL "HOME")
    add_arts_test(inv_round_meets_on_home)
    set(_rm_hold_ms 10000)
    set(_rm_timeout 120)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_rm_hold_ms 60000)
        set(_rm_timeout 600)
    endif()
    register_multinode_test(inv_round_meets_on_home
        TIMEOUT ${_rm_timeout} ARGS 21 ${_rm_hold_ms}
        VARIANTS 2n_9w_1p 2n_8w_2p)
    foreach(_v 2n_9w_1p 2n_8w_2p)
        arts_test_properties(inv_round_meets_on_home_${_v} PROPERTIES
            PASS_REGULAR_EXPRESSION
                "PASS: inv_round_meets_on_home: 21 rounds"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
    unset(_rm_hold_ms)
    unset(_rm_timeout)
endif()

# Under INV with the OWNER read source the reader list and the invalidation
# round are the write grant holder's.  A read that crosses a migration: the
# holder's redirect steps (arts_db_inv_list_step_hook) are held on rank 1 so
# that its reader's bit lands before the ship's exchange (crossing) or after it
# (after_ship), or so that the bounce reaches the home only once the grant came
# back to its sender (stale) or once the block was destroyed (destroyed: the
# bounce finds no block and is answered GONE, which closes the fetch the
# destroy's round waits for; it reads the landing count); the bounce must be
# held and drained, or redirected at once, as the home's holder word says, and
# rank 0's install must serve the reader parked on its fetch.  Two progress
# threads per rank: a held handler holds the rest of its dispatch batch, so
# each shape makes the message its hold waits for leave its sender only after
# the hook's step fired, and a round's creator sends rank 1 the dependence that
# starts the round after every other message it sends rank 1 (one thread's
# messages to a peer arrive in send order).  A hold that ends by its bound
# fails the run.  Each shape once more under the schedule fuzz.
if(ARTS_DEBUG_INJECTION AND ARTS_VALIDITY STREQUAL "INV" AND
   ARTS_READ_SOURCE STREQUAL "OWNER")
    add_arts_test(inv_owner_crossing_read)
    add_arts_test(inv_round_meets_on_owner)
    add_arts_test(db_local_successor_after_release)
    set(_ol_hold_ms 2000)
    set(_ol_timeout 90)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_ol_hold_ms 20000)
        set(_ol_timeout 600)
    endif()
    arts_test_cfg(_ol_cfg 2n_8w_2p)
    set(_ol_shapes crossing after_ship stale)
    if(ARTS_DEBUG_LANDING_BALANCE)
        list(APPEND _ol_shapes destroyed)
    endif()
    foreach(_shape IN LISTS _ol_shapes)
        foreach(_fz "" "_fuzz")
            set(_name inv_owner_crossing_read_${_shape}${_fz}_2n_8w_2p)
            set(_env "ARTS_CONFIG=${_ol_cfg}")
            if(_fz STREQUAL "_fuzz")
                list(APPEND _env "ARTS_SCHED_FUZZ=25")
            endif()
            arts_add_multinode_test(${_name}
                COMMAND inv_owner_crossing_read ${_shape} 8 ${_ol_hold_ms})
            arts_test_properties(${_name} PROPERTIES
                LABELS "multinode"
                TIMEOUT ${_ol_timeout}
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "${_env}"
                PASS_REGULAR_EXPRESSION
                    "PASS: inv_owner_crossing_read ${_shape}: 8 rounds"
                FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
        endforeach()
    endforeach()
    # Two writers of one block on the rank that holds its grant: one release,
    # behind an open record of its EDT, claims the rank's round and is held there (ROUND_CLAIMED) until the
    # other's release pushed its entry on the held round and its EDT ended;
    # the round has no target, so its finish runs on the claimer's worker and
    # takes the pushed entry's unit there, running that EDT's parked satisfy
    # inside the claimer's release.  A unit no thread takes leaves the run to
    # its time limit.
    register_multinode_test(inv_round_meets_on_owner
        TIMEOUT ${_ol_timeout} ARGS 21 ${_ol_hold_ms}
        VARIANTS 2n_9w_1p 2n_8w_2p)
    foreach(_v 2n_9w_1p 2n_8w_2p)
        arts_test_properties(inv_round_meets_on_owner_${_v} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: inv_round_meets_on_owner: 21 rounds"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
    # A satisfy an EDT issues after a write release waits for the release's
    # round, also toward an EDT of its own rank: the INVALIDATE that retires
    # another rank's copy is held there (arts_db_inv_invalidate_hook) until a
    # successor the satisfy readies sets a flag, or for its bound.  The one
    # forced test that passes by its hold's bound: the correct code readies no
    # such successor while the round is open.
    register_multinode_test(db_local_successor_after_release
        TIMEOUT ${_ol_timeout} ARGS ${_ol_hold_ms}
        VARIANTS 2n_8w_2p)
    arts_test_properties(db_local_successor_after_release_2n_8w_2p PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: db_local_successor_after_release:"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    # A write half whose rank's list is empty is complete at its call only when
    # no round of the block is under way and no record of its EDT is open.
    # armed_*: the list is empty because another writer's round took the
    # reader's bit, its INVALIDATE held at the reader's rank
    # (arts_db_inv_invalidate_hook); a release, a publish or a downgrade meets
    # it.  record: a publish of a second block behind a publish whose
    # INVALIDATE is held, then that block's release, which another rank's writer
    # waits for.  Each hold ends on what the writer's rank reports, and a hold
    # that ends by its bound fails.
    add_arts_test(inv_empty_list_write_half)
    foreach(_shape armed_release armed_publish armed_downgrade record)
        foreach(_fz "" "_fuzz")
            set(_name inv_empty_list_write_half_${_shape}${_fz}_2n_8w_2p)
            set(_env "ARTS_CONFIG=${_ol_cfg}")
            if(_fz STREQUAL "_fuzz")
                list(APPEND _env "ARTS_SCHED_FUZZ=25")
            endif()
            arts_add_multinode_test(${_name}
                COMMAND inv_empty_list_write_half ${_shape} ${_ol_hold_ms})
            arts_test_properties(${_name} PROPERTIES
                LABELS "multinode"
                TIMEOUT ${_ol_timeout}
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "${_env}"
                PASS_REGULAR_EXPRESSION
                    "PASS: inv_empty_list_write_half ${_shape}"
                FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
        endforeach()
    endforeach()
    unset(_ol_hold_ms)
    unset(_ol_timeout)
    unset(_ol_cfg)
    unset(_ol_shapes)
endif()
# The two calls around a synchronizing atomic, in the shape that is wrong
# without them: a storer publishes a datum and stores a flag, and an observer of
# the flag, on the storer's rank (same) or on another that takes the flag's block
# (other), starts an EDT on a rank that can still read the old datum, the
# publication held back by a hook until that EDT ran or for its bound.  With the
# calls the EDT reads the new datum; the control, without them, must read an old
# one.  The cells where a publication opens a record.  The soak runs in every
# cell whose contract takes the program.
if(ARTS_DEBUG_INJECTION AND
   (ARTS_VALIDITY STREQUAL "INV" OR
    (ARTS_VALIDITY STREQUAL "VAL" AND ARTS_READ_SOURCE STREQUAL "HOME")))
    add_arts_test(db_sync_flag)
    set(_ds_hold_ms 300)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_ds_hold_ms 3000)
    endif()
    arts_test_cfg(_ds_cfg 2n_8w_2p)
    foreach(_shape same other)
        foreach(_mode calls control)
            set(_name db_sync_flag_${_shape}_${_mode}_2n_8w_2p)
            arts_add_multinode_test(${_name}
                COMMAND db_sync_flag ${_shape} ${_mode} ${_ds_hold_ms})
            arts_test_properties(${_name} PROPERTIES
                LABELS "multinode"
                TIMEOUT 120
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "ARTS_CONFIG=${_ds_cfg}"
                PASS_REGULAR_EXPRESSION
                    "PASS: db_sync_flag ${_shape} ${_mode}"
                FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
        endforeach()
    endforeach()
    # The observer destroys the datum the storer gave up instead: a destroy that
    # overtakes the storer's operations leaves the run to its time limit.
    set(_name db_sync_flag_destroy_calls_2n_8w_2p)
    arts_add_multinode_test(${_name}
        COMMAND db_sync_flag destroy calls ${_ds_hold_ms})
    arts_test_properties(${_name} PROPERTIES
        LABELS "multinode"
        TIMEOUT 60
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_ds_cfg}"
        PASS_REGULAR_EXPRESSION "PASS: db_sync_flag destroy calls"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    unset(_name)
    unset(_ds_hold_ms)
    unset(_ds_cfg)
endif()
# The same two calls in every cell, in a program the CDAG model takes too: the
# published datum reaches every reader and a cell without the mechanism links
# and runs them.  A Debug build ends the run at a store call whose EDT does not
# hold the block for writing.
add_arts_test(db_sync_calls)
register_single_node_test(db_sync_calls TIMEOUT 60 ARGS calls)
register_multinode_test(db_sync_calls TIMEOUT 60 ARGS calls)
set(_ds_names db_sync_calls)
foreach(_v IN LISTS ARTS_TEST_MULTINODE_VARIANTS)
    list(APPEND _ds_names db_sync_calls_${_v})
endforeach()
foreach(_name IN LISTS _ds_names)
    arts_test_properties(${_name} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: db_sync_calls"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    arts_test_cfg(_ds_cfg 1n_20w)
    arts_add_test(db_sync_calls_refused STATUS 1
        COMMAND db_sync_calls refused)
    set_tests_properties(db_sync_calls_refused PROPERTIES
        LABELS "single_node"
        TIMEOUT 30
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_ds_cfg}"
        PASS_REGULAR_EXPRESSION
            "arts_db_sync_before_store: the calling EDT does not hold"
        FAIL_REGULAR_EXPRESSION "FAIL:")
    unset(_ds_cfg)
endif()
unset(_ds_names)
# The same two names from a C++ unit, for which the header declares them alone.
add_arts_test(db_sync_calls_cxx)
register_single_node_test(db_sync_calls_cxx TIMEOUT 30)
set_tests_properties(db_sync_calls_cxx PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS: db_sync_calls_cxx"
    FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
# An entry linked sets nothing of the calls' in a cell without announcements; the
# reference tree, which registers the unit too, is one with them.
if(ARTS_VALIDITY STREQUAL "VAL" AND ARTS_RETENTION STREQUAL "RETAIN" AND
   ARTS_READ_SOURCE STREQUAL "OWNER" AND NOT ARTS_TEST_REFERENCE_TREE)
    add_arts_test(edt_queue_seq)
    register_pure_unit_test(edt_queue_seq TIMEOUT 120)
    set_tests_properties(edt_queue_seq PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS edt_queue_seq")
endif()
# Linked against either library; optimised in every build type, so that the
# header's text is inlined.
add_arts_test(db_sync_inline)
register_single_node_test(db_sync_inline TIMEOUT 30 ARGS quiet)
set_tests_properties(db_sync_inline PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS: db_sync_inline quiet"
    FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
set(_ds_programs db_sync_inline)
if(ARTS_TEST_REFERENCE_TREE)
    if(ARTS_BUILD_SHARED)
        add_arts_test(db_sync_inline_shared RUNTIME arts_shared
                      SOURCE db_sync_inline)
        list(APPEND _ds_programs db_sync_inline_shared)
    endif()
    foreach(_p IN LISTS _ds_programs)
        register_multinode_test(${_p} TIMEOUT 60 VARIANTS 2n_9w_1p
                                ARGS announced)
        arts_test_properties(${_p}_2n_9w_1p PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: db_sync_inline announced"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
endif()
string(TOUPPER "${CMAKE_BUILD_TYPE}" _ds_bt)
foreach(_p IN LISTS _ds_programs)
    target_compile_options(${_p} PRIVATE -O2)
    target_link_options(${_p} PRIVATE
        -Wl,--wrap=arts_db_sync_before_store_call,--wrap=arts_db_sync_after_load_call)
    if(NOT "${CMAKE_C_FLAGS} ${CMAKE_C_FLAGS_${_ds_bt}}" MATCHES "-DNDEBUG")
        target_compile_definitions(${_p} PRIVATE
            ARTS_TEST_RUNTIME_NDEBUG_UNSET=1)
    endif()
endforeach()
unset(_ds_bt)
unset(_ds_programs)
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
    add_arts_test(db_sync_soak)
    register_multinode_test(db_sync_soak TIMEOUT 180 ARGS 40)
    # A countdown whose last member destroys every member's block.
    add_arts_test(db_sync_countdown)
    register_multinode_test(db_sync_countdown TIMEOUT 60 ARGS 40)
    foreach(_v IN LISTS ARTS_TEST_MULTINODE_VARIANTS)
        arts_test_properties(db_sync_countdown_${_v} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: db_sync_countdown"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
        arts_test_properties(db_sync_soak_${_v} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: db_sync_soak"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
endif()
# A rank reads a block it does not home and then writes it, across migrations
# of the write right, with a second reader beside the write that may run in
# the write right's unconfirmed window on that rank: no reader ordered after a
# write reads older bytes.  A soak: which window a reader meets is the
# schedule's (the forced order is token_axis_pairing_valinv's
# read_in_unconfirmed_window).  The reader list at the write grant's holder is
# INV·RETAIN·OWNER's.
if(ARTS_VALIDITY STREQUAL "INV" AND ARTS_READ_SOURCE STREQUAL "OWNER")
    add_arts_test(db_read_then_write_owner)
    register_multinode_test(db_read_then_write_owner TIMEOUT 120 ARGS 48)
    foreach(_v IN LISTS ARTS_TEST_MULTINODE_VARIANTS)
        arts_test_properties(db_read_then_write_owner_${_v} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: db_read_then_write_owner 48 rounds"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
    # Two chains of writers on the rank that holds a block's grant release,
    # publish and downgrade it, most of them with no copy elsewhere, while
    # readers on the other ranks, each ordered after one step, are served: a
    # read may reach the holder at any point of a write half's look at its list.
    # A reader finds no byte older than its step.
    add_arts_test(db_unshared_release_soak)
    register_multinode_test(db_unshared_release_soak TIMEOUT 120 ARGS 12)
    foreach(_v IN LISTS ARTS_TEST_MULTINODE_VARIANTS)
        arts_test_properties(db_unshared_release_soak_${_v} PROPERTIES
            LABELS "multinode;coherence_stress"
            PASS_REGULAR_EXPRESSION "PASS: db_unshared_release_soak 12 rounds"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
endif()
# The INVALIDATE that kill-marks a fetch stores its sender's rank and its
# round's token before the CAS that commits the mark, and the fetch's reply
# reads both once its own CAS saw the mark: two threads, as two progress
# threads dispatch an INVALIDATE and a DELIVER that arrived together.  Only
# ThreadSanitizer sees a store placed after the CAS, so the INV cells'
# ThreadSanitizer trees alone register it.
if(ARTS_VALIDITY STREQUAL "INV" AND ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
    arts_grant_home_unit(inv_owed_ack_rank_race 60)
endif()

# A release on the block's home rank under INV with the HOME read source that
# takes the block's last write hold while another rank's write request waits
# at the home: its count-dropping edge serves the request (where the home
# revokes the right, the ship to the requester; where the right comes back to
# the home, the idle edge's serve) on the thread that takes the release's
# record's last unit.  Rounds alternate the two such threads: the releasing
# worker inside its own release call, the round having no copy to retire, and
# a progress thread of the home inside the round's hold, the round armed by a
# reader's copy on the requester's rank and its last acknowledgement handled
# after the release returned (arts_db_publish_step_hook holds that thread at
# the flight's landing until then).  The requester must read the releaser's
# bytes; a request never served leaves the run to its TIMEOUT.  Each round's
# checker follows every EDT's completion, so the end is quiescent.
if(ARTS_DEBUG_INJECTION AND ARTS_VALIDITY STREQUAL "INV" AND
   ARTS_READ_SOURCE STREQUAL "HOME")
    add_arts_test(inv_home_edge_on_closer)
    set(_ec_hold_ms 10000)
    set(_ec_timeout 120)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_ec_hold_ms 60000)
        set(_ec_timeout 600)
    endif()
    register_multinode_test(inv_home_edge_on_closer
        TIMEOUT ${_ec_timeout} ARGS 12 ${_ec_hold_ms}
        VARIANTS 2n_9w_1p 2n_8w_2p)
    foreach(_v 2n_9w_1p 2n_8w_2p)
        arts_test_properties(inv_home_edge_on_closer_${_v} PROPERTIES
            PASS_REGULAR_EXPRESSION
                "PASS: inv_home_edge_on_closer: 12 rounds"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
    unset(_ec_hold_ms)
    unset(_ec_timeout)
endif()

if(ARTS_TEST_REFERENCE_TREE)
# A group over a tree of EDTs crossing ranks, in a loop.  Two ranks and four
# separate a group's members by one and by several hops.
register_multinode_test(group_stress TIMEOUT 60
                        VARIANTS 2n_9w_1p 4n_4w_1p)
foreach(_v 2n_9w_1p 4n_4w_1p)
    arts_test_properties(group_stress_${_v} PROPERTIES
        FAIL_REGULAR_EXPRESSION "FAIL")
endforeach()

register_multinode_test(multinode_edt VARIANTS 2n_9w_1p)
arts_test_properties(multinode_edt_2n_9w_1p PROPERTIES
    PASS_REGULAR_EXPRESSION
    "PASS: multinode_edt every check reported before the group fired")
register_multinode_test(event_scalar_return TIMEOUT 30 VARIANTS 2n_9w_1p)
# Four ranks put the creator, the home and the sink on three different ranks.
register_multinode_test(event_payload_policy TIMEOUT 15
                        VARIANTS 2n_9w_1p 4n_4w_1p)
# The guard aborts the run by design: the run exits 1 and the message names
# the guard; one node shape states it as well as four.
register_multinode_test(edt_create_oversize_guard VARIANTS 2n_9w_1p TIMEOUT 60
                        STATUS 1)
arts_test_properties(edt_create_oversize_guard_2n_9w_1p PROPERTIES
    PASS_REGULAR_EXPRESSION "over the [0-9]+-byte control-message bound")
register_multinode_test(multinode_event_types VARIANTS 2n_9w_1p)
# Every rank writes to the stdout it inherits from the spawner: its fd 1 is
# the spawner's open file.
register_multinode_test(launcher_children_inherit_stdout VARIANTS 2n_9w_1p)
arts_test_properties(launcher_children_inherit_stdout_2n_9w_1p PROPERTIES
    PASS_REGULAR_EXPRESSION "\\[1\\] INHERITED_STDOUT_SENTINEL 42"
    FAIL_REGULAR_EXPRESSION "FAIL")
# Rank 0 keeps the spawner's input and every other rank reads /dev/null; the
# runner gives the spawner a file for input, so the check never compares
# /dev/null with itself.
register_multinode_test(launcher_rank0_stdin VARIANTS 2n_9w_1p 4n_4w_1p)
foreach(_v 2n_9w_1p 4n_4w_1p)
    arts_test_properties(launcher_rank0_stdin_${_v} PROPERTIES
        PASS_REGULAR_EXPRESSION "LAUNCHER_RANK0_STDIN_CHECKED [0-9]+"
        FAIL_REGULAR_EXPRESSION "FAIL")
    arts_test_properties(launcher_rank0_stdin_${_v} APPEND PROPERTIES
        ENVIRONMENT "ARTS_TEST_STDIN_FILE=${CMAKE_CURRENT_LIST_FILE}")
endforeach()
# The startup check of the receive side's multi-recv threshold holds only if
# the endpoint answers for the queue its messages land in; ofi_rxm in
# passthru mode does not, so a run on it ends at startup with exit 1.
arts_test_cfg(_mn_cfg 2n_9w_1p)
arts_add_multinode_test(net_rxm_passthru_refused STATUS 1 COMMAND multinode_edt)
arts_test_properties(net_rxm_passthru_refused PROPERTIES
    LABELS "multinode"
    TIMEOUT 30
    RESOURCE_LOCK "arts_runtime"
    ENVIRONMENT
    "ARTS_CONFIG=${_mn_cfg};provider=tcp\\;ofi_rxm;FI_OFI_RXM_ENABLE_PASSTHRU=1"
    PASS_REGULAR_EXPRESSION "runs ofi_rxm in passthru mode")
endif()

# --- Multi-node tests ---

register_multinode_test(db_null_control TIMEOUT 15 VARIANTS 2n_9w_1p 2n_8w_2p)
# A block created without an acquire has its payload allocated by its first
# user, so the same program has to hold on one rank (the first user is local)
# and on several (the home materializes the block to serve the request); four
# ranks put the requester, the home and the first user apart.
register_multinode_test(db_no_acquire_lazy TIMEOUT 60 VARIANTS 2n_9w_1p 4n_4w_1p)
# A block whose payload never exists at its home: the first user is a remote
# WRITER, so the home answers the ownership request with no bytes and the
# holder mints the block's first image itself.  The two readers catch the two
# ways that goes wrong — a NULL pointer for a sized block, and a first image
# minted at the stamp the writer's own release uses (which makes the real
# bytes retreat as stale).  The racing reads need a rank that is neither the
# home nor the writer, which two ranks do not have.
register_multinode_test(db_no_acquire_remote_first_writer TIMEOUT 60
                        VARIANTS 2n_9w_1p 4n_4w_1p)
foreach(_v 2n_9w_1p 4n_4w_1p)
    arts_test_properties(db_no_acquire_remote_first_writer_${_v} PROPERTIES
        FAIL_REGULAR_EXPRESSION "FAIL")
endforeach()
# The unordered reader's whole point is a race, so where the injection hooks
# are compiled one shape also runs with the scheduler fuzz, which widens the
# lock-free decision-commit windows.  At least three ranks are needed,
# because the racing read has to reach the home from a rank that is neither
# the home nor the writer — with two there is no such rank and the window
# cannot be reached at all.
if(ARTS_DEBUG_INJECTION)
    arts_test_cfg(_cfg 4n_4w_1p)
    arts_add_multinode_test(db_no_acquire_remote_first_writer_4n_4w_1p_fuzz
                            COMMAND db_no_acquire_remote_first_writer)
    arts_test_properties(db_no_acquire_remote_first_writer_4n_4w_1p_fuzz PROPERTIES
        LABELS "multinode"
        TIMEOUT 120
        RESOURCE_LOCK "arts_runtime"
        FAIL_REGULAR_EXPRESSION "FAIL"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_SCHED_FUZZ=25")
endif()
# Every case of the matrix that two ranks can form is also formed on four.
register_multinode_test(db_first_touch_matrix TIMEOUT 120 VARIANTS 4n_4w_1p)
# One EDT naming one block in several slots acquires it once.  On the home
# every way of asking for the block answers with the rank's own copy, so a
# second acquisition shows only in the hold's accounting; off the home a
# second acquisition is a second copy at a second address whose release can
# erase the EDT's write.  Every arm owes the same answer, so it runs in all
# of them.
add_arts_test(db_alias_dedup_remote)
register_single_node_test(db_alias_dedup_remote TIMEOUT 30)
register_multinode_test(db_alias_dedup_remote TIMEOUT 60
                        VARIANTS 2n_9w_1p 2n_8w_2p)
foreach(_t db_alias_dedup_remote db_alias_dedup_remote_2n_9w_1p
        db_alias_dedup_remote_2n_8w_2p)
    arts_test_properties(${_t} PROPERTIES
        FAIL_REGULAR_EXPRESSION "FAIL:"
        PASS_REGULAR_EXPRESSION "PASS: db_alias_dedup_remote")
endforeach()
# Every rank's work is the same at any rank count, and four ranks feed one EDT
# from three homes.
register_multinode_test(route_table_remote_guid VARIANTS 4n_4w_1p)
# A NO_ACQUIRE create whose creator, home and writer are three different ranks:
# the home-side create handler must end naming ITSELF as the holder on every
# arm, or the writer's request reaches a rank that holds nothing and the run
# times out.  One rank cannot separate the three roles, and two cannot either.
register_multinode_test(grant_purge_no_acquire_creator TIMEOUT 60
                        VARIANTS 4n_4w_1p)
# Write-right churn with home-local turns overlapping remote ones.  It asserts
# an exact sum, which every retention must compute, so it runs at every
# retention.  On the arms that share the grant plane (VAL, INV), whose
# decision points carry the scheduler fuzz, the shape with two progress
# threads also runs under it where the injection hooks are compiled.
# These assert what the runtime's exclusive-RW serialization guarantees; under
# CDAG that ordering is the program's, and these programs deliberately omit
# it.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
register_single_node_test(grant_purge_churn TIMEOUT 60)
register_multinode_test(grant_purge_churn TIMEOUT 90)
if(ARTS_DEBUG_INJECTION AND
   ARTS_VALIDITY MATCHES "^(VAL|INV)$")
    arts_test_cfg(_cfg 2n_8w_2p)
    arts_add_multinode_test(grant_purge_churn_2n_8w_2p_fuzz
                            COMMAND grant_purge_churn)
    arts_test_properties(grant_purge_churn_2n_8w_2p_fuzz PROPERTIES
        LABELS "multinode"
        TIMEOUT 120
        RESOURCE_LOCK "arts_runtime"
        FAIL_REGULAR_EXPRESSION "FAIL"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_SCHED_FUZZ=25")
endif()
endif()
# Independent writer chains can re-request a handed-back grant while the
# previous release is settling. Atomic increments cover concurrent same-rank
# RW holders.
# These assert what the runtime's exclusive-RW serialization guarantees; under
# CDAG that ordering is the program's, and these programs deliberately omit
# it.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
register_single_node_test(grant_purge_handback_regrant TIMEOUT 60)
register_multinode_test(grant_purge_handback_regrant TIMEOUT 120)
endif()
# Where the right is handed back unasked, a hand-back can reach the home while
# another thread still holds its serving baton; its claim makes that thread's
# put-down fail, and that thread's re-examination of the return latch accepts
# it.  The schedule fuzz can delay a serve between its grant and its put-down,
# so the two-progress-thread shape meets that window in most runs.
if(ARTS_DEBUG_INJECTION AND
   ARTS_VALIDITY MATCHES "^(VAL|INV)$" AND
   ARTS_RETENTION STREQUAL "PURGE")
    arts_test_cfg(_cfg 2n_8w_2p)
    arts_add_multinode_test(grant_purge_handback_regrant_2n_8w_2p_fuzz
                            COMMAND grant_purge_handback_regrant)
    arts_test_properties(grant_purge_handback_regrant_2n_8w_2p_fuzz PROPERTIES
        LABELS "multinode"
        TIMEOUT 120
        RESOURCE_LOCK "arts_runtime"
        FAIL_REGULAR_EXPRESSION "FAIL"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_SCHED_FUZZ=25")
endif()
register_multinode_test(coherence_rwro_phase TIMEOUT 30)
foreach(_t coherence_rwro_phase coherence_rwro_phase_2n_9w_1p
        coherence_rwro_phase_4n_4w_1p coherence_rwro_phase_2n_8w_2p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "coherence_rwro_phase: .* — PASS")
endforeach()
# The silent-wrong-answer gate for retention: an owner writes AFTER lending a
# read copy, and the lender reads again strictly after that write.  A rank that
# keeps a stale copy answers the old value — no crash, no hang.  Portable, so
# it guards every configuration, not just EXCL·RETAIN.  It uses ranks 0 and 1
# only; the two progress threads reorder the hand-over's messages.
add_arts_test(coherence_owner_write_after_lend)
register_multinode_test(coherence_owner_write_after_lend TIMEOUT 30
                        VARIANTS 2n_9w_1p 2n_8w_2p)

# The read-side twin of grant_sticky: a read grant must outlive its readers
# under RETAIN.  No value oracle can see this — an implementation that purges
# computes identical answers and merely re-fetches — so it needs an assertion
# of its own, and only EXCL·RETAIN keeps read grants.
if(ARTS_VALIDITY STREQUAL "EXCL" AND ARTS_RETENTION STREQUAL "RETAIN")
    add_arts_test(ro_grant_retained)
    register_multinode_test(ro_grant_retained TIMEOUT 30 VARIANTS 2n_9w_1p)
endif()

# grant_release_keeps_sharer: a rank that holds a durable copy, takes the
# write right and releases stays a sharer — the next owner's first release
# retires it.  The next requester asks while the holder still holds, so the
# hand-over is decided before the holder's own release round; a registration
# that round could erase is what this catches.  2n_9w_1p puts the home as the next
# owner; 4n_4w_1p puts another non-home rank there.  Portable OCR shape, no
# timing knob (the holder's 3 ms hold only has to outlast one request hop).
# Its two writers are ordered only by the runtime's exclusive RW turn, never
# by happens-before, so the program is outside CDAG and the FLUSH tree
# does not register it.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
    add_arts_test(grant_release_keeps_sharer)
    register_multinode_test(grant_release_keeps_sharer TIMEOUT 60
                            VARIANTS 2n_9w_1p 4n_4w_1p)
endif()

register_multinode_test(coherence_ro_acquire_stress TIMEOUT 90)

# Coherence stress test suite.  Each adds the "coherence_stress" label on top
# of its node-count label so the suite can be filtered with
# `ctest -L coherence_stress`.
# Read and write turns of every block contend at once; its write acquisitions
# are unordered, which CDAG does not admit.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
register_single_node_test(coherence_stress_single_node TIMEOUT 120)
set_property(TEST coherence_stress_single_node APPEND PROPERTY
    LABELS "coherence_stress")
set_tests_properties(coherence_stress_single_node PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS: [0-9]+ EDTs completed across")
endif()
# Writers holding several blocks at once: CDAG does not admit them, so every
# other arm runs them.  With peers the turns come from every rank.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
    register_single_node_test(coherence_multi_writer_multi_db TIMEOUT 60)
    register_multinode_test(coherence_multi_writer_multi_db TIMEOUT 120)
    foreach(_v "" _2n_9w_1p _4n_4w_1p _2n_8w_2p)
        arts_test_properties(coherence_multi_writer_multi_db${_v}
            APPEND PROPERTIES
            LABELS "coherence_stress")
        arts_test_properties(coherence_multi_writer_multi_db${_v} PROPERTIES
            FAIL_REGULAR_EXPRESSION "FAIL")
    endforeach()
endif()
register_single_node_test(coherence_ro_acquire_stress TIMEOUT 60)
set_property(TEST coherence_ro_acquire_stress APPEND PROPERTY
    LABELS "coherence_stress")

# Runtime memory comes from the arts_malloc family, never the process C
# allocator: an interposed or exhausted one must not be reachable from it.
# A scan of the runtime source, which every tree shares.
if(ARTS_TEST_REFERENCE_TREE)
    add_test(NAME runtime_no_libc_alloc
             COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_no_libc_alloc.sh
                     ${CMAKE_SOURCE_DIR})
    set_tests_properties(runtime_no_libc_alloc PROPERTIES
        LABELS "single_node"
        TIMEOUT 60
        PASS_REGULAR_EXPRESSION "PASS runtime_no_libc_alloc")
endif()

# What the runtime tells a person goes through its message macros, whose level
# decides the builds a message exists in; what cannot is listed in the script
# with its reason.  A scan of the runtime source, which every tree shares.
if(ARTS_TEST_REFERENCE_TREE)
    add_test(NAME runtime_no_raw_print
             COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_no_raw_print.sh
                     ${CMAKE_SOURCE_DIR})
    set_tests_properties(runtime_no_raw_print PROPERTIES
        LABELS "single_node"
        TIMEOUT 60
        PASS_REGULAR_EXPRESSION "PASS runtime_no_raw_print")
endif()

# A counter configuration line the parser cannot read is a configure error
# naming the line, never a counter read from the line's readable prefix; a
# well-formed line parses; a comment holding '[', ']', ';' or '\' neither
# joins the lines after it nor splits.  The parser, which every tree shares,
# is driven by cmake -P alone, with no project configure.
if(ARTS_TEST_REFERENCE_TREE)
    set(_name counter_cfg_unreadable_line)
    add_test(NAME ${_name}
             COMMAND ${CMAKE_COMMAND}
                     -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
                     -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/${_name}
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/${_name}.cmake)
    set_tests_properties(counter_cfg_unreadable_line PROPERTIES
        LABELS "single_node"
        TIMEOUT 60
        PASS_REGULAR_EXPRESSION "PASS counter_cfg_unreadable_line"
        FAIL_REGULAR_EXPRESSION "FAIL counter_cfg_unreadable_line")
    unset(_name)
endif()

# ARTS_USE_CXL=ON on a target other than AMD64 is a configure error raised
# before anything vendored is configured.  A nested configure of this source,
# which every tree shares.
if(ARTS_TEST_REFERENCE_TREE)
    add_test(NAME cxl_arm64_refusal
             COMMAND ${CMAKE_COMMAND}
                     -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
                     -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/cxl_arm64_refusal
                     -DC_COMPILER=${CMAKE_C_COMPILER}
                     -DCXX_COMPILER=${CMAKE_CXX_COMPILER}
                     -DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}
                     -P
                     ${CMAKE_CURRENT_SOURCE_DIR}/cmake/cxl_arm64_refusal.cmake)
    set_tests_properties(cxl_arm64_refusal PROPERTIES
        LABELS "single_node"
        TIMEOUT 300
        PASS_REGULAR_EXPRESSION "PASS cxl_arm64_refusal"
        FAIL_REGULAR_EXPRESSION "FAIL cxl_arm64_refusal")
endif()

# A program must define main_edt in an object file the link includes.  The
# script checks that a program without one links and arts_rt refuses it before
# any runtime state exists, that one defining it links and runs, compiled with
# default or with hidden visibility (the public declaration exports it), and
# that the runtime libraries refer to main_edt only by a weak undefined symbol
# and define arts_rt.  The programs are built against this tree's libraries,
# as an installed consumer links them, with the tree's flags and link options
# (a sanitizer tree's included), and run on the one-node cfg with two workers.
# No cell changes the entry: the reference tree runs it.
if(ARTS_TEST_REFERENCE_TREE)
    set(_system_libs -lpthread)
    foreach(_l IN LISTS CMAKE_DL_LIBS)
        list(APPEND _system_libs -l${_l})
    endforeach()
    if(NOT APPLE)
        list(APPEND _system_libs -lrt -lm)
    endif()
    if(IS_ABSOLUTE "${ARTS_ATOMIC_LINK}")
        list(APPEND _system_libs "${ARTS_ATOMIC_LINK}")
    elseif(ARTS_ATOMIC_LINK)
        list(APPEND _system_libs -l${ARTS_ATOMIC_LINK})
    endif()
    string(TOUPPER "${CMAKE_BUILD_TYPE}" _config)
    separate_arguments(_c_flags NATIVE_COMMAND
        "${CMAKE_C_FLAGS} ${CMAKE_C_FLAGS_${_config}}")
    separate_arguments(_exe_flags NATIVE_COMMAND
        "${CMAKE_EXE_LINKER_FLAGS} ${CMAKE_EXE_LINKER_FLAGS_${_config}}")
    if(CMAKE_LINKER_TYPE)
        list(APPEND _exe_flags ${CMAKE_C_USING_LINKER_${CMAKE_LINKER_TYPE}})
    endif()
    get_directory_property(_link_options LINK_OPTIONS)
    set(_shared_lib "")
    if(TARGET arts_shared)
        set(_shared_lib "$<TARGET_FILE:arts_shared>")
    endif()
    set(_work ${CMAKE_CURRENT_BINARY_DIR}/main_edt_required)
    file(GENERATE OUTPUT ${_work}.inputs.cmake CONTENT
        "set(C_COMPILER [[${CMAKE_C_COMPILER}]])
set(NM [[${CMAKE_NM}]])
set(STATIC_LIB [[$<TARGET_FILE:arts_static>]])
set(SHARED_LIB [[${_shared_lib}]])
set(INCLUDE_DIR [[${ARTS_PUBLIC_INCLUDE_DIR}]])
set(C_FLAGS [[${_c_flags}]])
set(LINK_OPTIONS [[${_link_options}]])
set(EXE_LINKER_FLAGS [[${_exe_flags}]])
set(NON_PIE_COMPILE_OPTIONS [[${ARTS_NON_PIE_COMPILE_OPTIONS}]])
set(NON_PIE_LINK_OPTIONS [[${ARTS_NON_PIE_LINK_OPTIONS}]])
set(SYSTEM_LIBS [[${_system_libs}]])
set(WORK_DIR [[${_work}]])
")
    arts_test_cfg(_cfg 1n_20w)
    arts_add_test(main_edt_required
        COMMAND ${CMAKE_COMMAND} -DINPUTS=${_work}.inputs.cmake
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/main_edt_required.cmake)
    set_tests_properties(main_edt_required PROPERTIES
        LABELS "single_node"
        TIMEOUT 120
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg}"
        PASS_REGULAR_EXPRESSION "PASS main_edt_required"
        FAIL_REGULAR_EXPRESSION "FAIL main_edt_required")
endif()

# Every access to an _Atomic object names its memory order.  clang-tidy judges
# every C unit of this tree's runtime, shim, tests and examples with the tree's
# own compile commands, so each cell's conditional code is judged in the tree
# that compiles it.  Registered where clang-tidy is found.
find_program(ARTS_CLANG_TIDY clang-tidy)
if(ARTS_CLANG_TIDY)
    set(_script
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/atomics_implicit_seq_cst.cmake)
    add_test(NAME atomics_implicit_seq_cst
             COMMAND ${CMAKE_COMMAND}
                     -DCLANG_TIDY=${ARTS_CLANG_TIDY}
                     -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
                     -DBUILD_DIR=${CMAKE_BINARY_DIR}
                     -P ${_script})
    set_tests_properties(atomics_implicit_seq_cst PROPERTIES
        LABELS "single_node"
        TIMEOUT 120
        PASS_REGULAR_EXPRESSION "PASS atomics_implicit_seq_cst"
        FAIL_REGULAR_EXPRESSION "FAIL atomics_implicit_seq_cst")
else()
    message(STATUS "atomics_implicit_seq_cst not registered: no clang-tidy")
endif()

# The memory order of each publication site of a landed install: the
# transport's pairing, the slot's publish and claim, each arm's state word and
# in-place stamp, and the reader-side acquires they pair with.  It is read in
# AArch64 code, where an acquire or a release has an instruction of its own
# (AMD64 compiles both to plain moves).  tools/publication_sites.txt names the
# sites by function, access and object, and marks every other access of the
# objects it names; the check finds them in the code this tree's cell
# compiles, with the tree's compile commands, checks the order the source
# states, and compiles the units that hold them with each AArch64 compiler at
# four lowerings (tools/publication_order.py says exactly what it checks).
# Each tree checks the sites its cell compiles.  A FLUSH tree has no such site
# of its own (its fetch lands in a private copy and its write-back publishes
# nothing at the home), and a CXL tree moves no payload over the fabric, so
# neither registers it.  The reference tree checks the sites no cell compiles
# differently and registers the test whatever its cell, so those rows run
# wherever the defaults move.  Registered where Python 3 and an
# aarch64-linux-gnu-gcc that accepts all four lowerings are found; a Clang
# that accepts them is checked too.
find_program(ARTS_AARCH64_GCC aarch64-linux-gnu-gcc)
find_program(ARTS_AARCH64_CLANG clang)
find_package(Python3 COMPONENTS Interpreter QUIET)
set(_script ${CMAKE_CURRENT_SOURCE_DIR}/tools/publication_order.py)
if(ARTS_TEST_REFERENCE_TREE OR
   (NOT ARTS_USE_CXL AND ARTS_VALIDITY MATCHES "^(INV|VAL|EXCL)$"))
    set(_gcc_ok 1)
    if(ARTS_AARCH64_GCC AND Python3_Interpreter_FOUND)
        execute_process(COMMAND ${Python3_EXECUTABLE} -I ${_script} --probe
                                ${ARTS_AARCH64_GCC}
                        RESULT_VARIABLE _gcc_ok OUTPUT_QUIET ERROR_QUIET)
    endif()
    if(_gcc_ok EQUAL 0)
        set(_clang "")
        if(ARTS_AARCH64_CLANG)
            execute_process(COMMAND ${Python3_EXECUTABLE} -I ${_script} --probe
                                    ${ARTS_AARCH64_CLANG} --target=aarch64-linux-gnu
                            RESULT_VARIABLE _clang_ok OUTPUT_QUIET ERROR_QUIET)
            if(_clang_ok EQUAL 0)
                set(_clang --clang ${ARTS_AARCH64_CLANG})
            endif()
        endif()
        set(_ref "")
        if(ARTS_TEST_REFERENCE_TREE)
            set(_ref --reference)
        endif()
        add_test(NAME publication_order_codegen
                 COMMAND ${Python3_EXECUTABLE} -I ${_script}
                         --source-dir ${CMAKE_SOURCE_DIR}
                         --build-dir ${CMAKE_BINARY_DIR}
                         --work-dir ${CMAKE_CURRENT_BINARY_DIR}/publication_order_codegen
                         --register ${CMAKE_CURRENT_SOURCE_DIR}/tools/publication_sites.txt
                         --cell ${ARTS_VALIDITY}.${ARTS_RETENTION}.${ARTS_READ_SOURCE}
                         ${_ref} --gcc ${ARTS_AARCH64_GCC} ${_clang} --jobs 4)
        set_tests_properties(publication_order_codegen PROPERTIES
            LABELS "single_node"
            TIMEOUT 300
            PROCESSORS 4
            PASS_REGULAR_EXPRESSION "PASS publication_order_codegen"
            FAIL_REGULAR_EXPRESSION "FAIL publication_order_codegen")
        unset(_clang)
        unset(_clang_ok)
        unset(_ref)
    else()
        message(STATUS "publication_order_codegen not registered: no Python 3, "
                       "or no aarch64-linux-gnu-gcc that accepts the four "
                       "AArch64 lowerings")
    endif()
    unset(_gcc_ok)
endif()
unset(_script)

# Blocks destroyed while the one-sided writes that moved their payloads may
# still be awaiting their local completions.  It runs with those completions
# held back (ARTS_WRITE_COMPLETION_DELAY_MS), so where payloads travel through
# the fabric a completion that drops a buffer's last reference after its
# block's descriptor is gone is the common case, and the descriptor
# quarantine reports a write that lands in a freed descriptor; without the
# quarantine such a write lands silently, so the test registers only where
# both the injection hooks and the quarantine are compiled.  Where payloads
# reach the next holder through the CXL store, the fabric moves none, so there
# is no write completion to hold back and the test is not registered.
# Its writes are ordered, so every arm that moves payloads registers it, and its
# shutdown is quiescent.  The end-of-run line guards against a shutdown that
# came before the work; the descriptor check's abort at teardown reaches the
# exit status, and a teardown skipped because a thread did not stop is
# matched in its output (a rank that had to be stopped is matched as in every
# test).  The verdict is the teardown's drain, so it registers only where the
# teardown runs.
if(ARTS_DEBUG_TEARDOWN AND ARTS_DEBUG_INJECTION AND
   ARTS_DEBUG_DB_QUARANTINE AND NOT ARTS_CXL_TREE_RESIDENCY)
    add_arts_test(coherence_late_write_completion)
    register_multinode_test(coherence_late_write_completion TIMEOUT 120)
    foreach(_v 2n_9w_1p 4n_4w_1p 2n_8w_2p)
        arts_test_properties(coherence_late_write_completion_${_v}
            APPEND PROPERTIES
            LABELS "coherence_stress")
        arts_test_properties(coherence_late_write_completion_${_v}
            APPEND PROPERTIES
            ENVIRONMENT "ARTS_WRITE_COMPLETION_DELAY_MS=20")
        arts_test_properties(coherence_late_write_completion_${_v} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: coherence_late_write_completion"
            FAIL_REGULAR_EXPRESSION
            "FAIL:;QUIESCENCE-DEBUG:;teardown skipped:;left unfreed")
    endforeach()
endif()

# The freed-descriptor quarantine itself (ARTS_DEBUG_DB_QUARANTINE): a write
# through a stale reference is reported when the descriptor leaves it and at
# the teardown drain, a second free is refused, and clean frees report
# nothing.  The descriptor free carries no protocol branch.
if(ARTS_DEBUG_DB_QUARANTINE AND ARTS_TEST_REFERENCE_TREE)
    add_arts_test(db_descriptor_quarantine)
    register_pure_unit_test(db_descriptor_quarantine TIMEOUT 60)
    set_tests_properties(db_descriptor_quarantine PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS db_descriptor_quarantine"
        FAIL_REGULAR_EXPRESSION "FAIL")
endif()

# The waiter GUID (ARTS_DEBUG_WAKE_GUID): a wake through an entry naming an
# address that no longer holds its EDT stops the run before the resolver reads
# the slot, at a real wake site too; one after the EDT's acquire phase ended
# stops it at the phase check, and a second resolution at the duplicate check.
# Single-thread forked cases, so every arm is chosen; the checks run before
# any cell-dependent code.
if(ARTS_DEBUG_WAKE_GUID AND ARTS_TEST_REFERENCE_TREE)
    add_arts_test(dep_slot_resolved_late)
    register_pure_unit_test(dep_slot_resolved_late TIMEOUT 60)
    set_tests_properties(dep_slot_resolved_late PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS dep_slot_resolved_late"
        FAIL_REGULAR_EXPRESSION "FAIL")
endif()

# Large-payload cross-rank coherence transfer: a ladder of DBs from 256 KiB to
# 8 MiB, each stamped by a home-rank writer and then read by RO readers on other
# ranks, so every hop moves the whole payload across ranks.  Each reader checks
# every element, which catches bytes landed at the wrong offset or only partly
# landed (FAIL); the sizeof(int) DBs elsewhere never reach these sizes.
# Standard MN variants (2n_9w_1p/4n_4w_1p/2n_8w_2p).
register_multinode_test(coherence_payload_large TIMEOUT 120)
foreach(_v 2n_9w_1p 4n_4w_1p 2n_8w_2p)
    arts_test_properties(coherence_payload_large_${_v} APPEND PROPERTIES
        LABELS "coherence_stress")
    # Require the end-of-run PASS line, so a run that ends before every reader
    # has verified fails, and fail on any reader's corruption abort.
    arts_test_properties(coherence_payload_large_${_v} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: 4 DBs"
        FAIL_REGULAR_EXPRESSION "FAIL:")
endforeach()

# The same ladder over shared memory, where a payload arrives in the pieces the
# transport cuts for that provider: copied by the kernel from rank to rank, and,
# with those copies turned off (FI_SHM_DISABLE_CMA), through the ranks' shared
# files.  On a host whose kernel refuses one rank the other's memory (yama's
# ptrace_scope above 0) the first form takes the path of the second, so there
# the direct copy goes unchecked.
if(ARTS_TEST_REFERENCE_TREE)
    foreach(_v 2n_9w_1p 2n_8w_2p)
        arts_test_cfg(_cfg ${_v})
        foreach(_how "direct;FI_SHM_DISABLE_CMA=0"
                     "segments;FI_SHM_DISABLE_CMA=1")
            list(GET _how 0 _name)
            list(GET _how 1 _more)
            set(_t coherence_payload_shm_${_name}_${_v})
            arts_add_multinode_test(${_t} COMMAND coherence_payload_large)
            arts_test_properties(${_t} PROPERTIES
                LABELS "multinode;coherence_stress"
                TIMEOUT 120
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "ARTS_CONFIG=${_cfg};provider=shm;${_more}"
                PASS_REGULAR_EXPRESSION "PASS: 4 DBs"
                FAIL_REGULAR_EXPRESSION "FAIL:")
        endforeach()
    endforeach()
endif()

# The same ladder with the provider's one-sided ceiling lowered to 3 MiB by
# the injected override (ARTS_NET_MAX_MSG), so the 8 MiB rung can only arrive
# as several transfers (3 + 3 + 2 MiB) paired on the last one's immediate.
# Whole-payload verification is what catches a piece landing at the wrong
# offset, or a pairing that fires before the last piece has landed.  Where
# payloads reach the next holder through the CXL store, the fabric moves none
# and there is nothing to split.
if(ARTS_DEBUG_INJECTION AND
   NOT ARTS_CXL_TREE_RESIDENCY)
    foreach(_v 2n_9w_1p 4n_4w_1p 2n_8w_2p)
        arts_test_cfg(_cfg ${_v})
        arts_add_multinode_test(coherence_payload_split_${_v}
                                COMMAND coherence_payload_large)
        arts_test_properties(coherence_payload_split_${_v} PROPERTIES
            LABELS "multinode;coherence_stress"
            TIMEOUT 120
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_NET_MAX_MSG=3145728"
            PASS_REGULAR_EXPRESSION "PASS: 4 DBs"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
endif()

# A teardown that finds rendezvous expectations unpaired runs each one's
# discard.  ARTS_NET_RDZV_CUT=<n> withholds every pairing and has the rank
# that took in n arrivals and registered n expectations start the shutdown;
# the teardown's TEARDOWN-INFO line, a DEBUG-level message, reports the
# discards, the descriptors they ended and the landings still out.
# The requester shape cuts the answers of a read and a write acquisition on
# rank 1, the home shape a release's payload on its home, rank 0, in the arms
# whose release moves one there.  Only a sanitizer build sweeps the route
# tables before reclaim, so only there does a home discard end its
# descriptor; a requester's stays pinned by its stalled EDT.  The program
# needs the fabric's registered pool.
if(ARTS_DEBUG_TEARDOWN AND ARTS_DEBUG_INJECTION AND
   ARTS_DEBUG_DB_QUARANTINE AND ARTS_DEBUG_LANDING_BALANCE AND
   NOT ARTS_CXL_TREE_RESIDENCY AND
   ARTS_MALLOC STREQUAL "mimalloc" AND ARTS_LOG_LEVEL GREATER_EQUAL 3)
    add_arts_test(rdzv_cut_teardown)
    if(NOT ARTS_DEBUG_SANITIZER STREQUAL "OFF")
        set(_home_f 1)
    else()
        set(_home_f 0)
    endif()
    set(_info "[^\n]*TEARDOWN-INFO: reclaim discarded")
    set(_cut_fail "FAIL:" "QUIESCENCE-DEBUG: ([1-9]|[^0-9 ])"
        "teardown skipped: (origin|the node|[0-9]+ thread\\(s\\) stopped mid-transition)"
        "left unfreed")
    foreach(_v 2n_9w_1p 2n_8w_2p)
        arts_test_cfg(_cfg ${_v})
        arts_add_multinode_test(rdzv_cut_requester_${_v}
                                COMMAND rdzv_cut_teardown requester)
        arts_test_properties(rdzv_cut_requester_${_v} PROPERTIES
            LABELS "multinode"
            TIMEOUT 120
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_NET_RDZV_CUT=2"
            PASS_REGULAR_EXPRESSION
            "\\[1:[0-9]+\\] ${_info} 2 unpaired rendezvous expectation\\(s\\) \\(descriptors ended 0, landings out 0\\)"
            FAIL_REGULAR_EXPRESSION "${_cut_fail};\\[0:[0-9]+\\] ${_info}")
        if((ARTS_VALIDITY MATCHES "^(VAL|INV)$" AND
            ARTS_READ_SOURCE STREQUAL "HOME") OR
           (ARTS_VALIDITY STREQUAL "EXCL" AND
            ARTS_RETENTION STREQUAL "PURGE") OR
           ARTS_VALIDITY STREQUAL "FLUSH")
            arts_add_multinode_test(rdzv_cut_home_${_v}
                                    COMMAND rdzv_cut_teardown home)
            arts_test_properties(rdzv_cut_home_${_v} PROPERTIES
                LABELS "multinode"
                TIMEOUT 120
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_NET_RDZV_CUT=1"
                PASS_REGULAR_EXPRESSION
                "\\[0:[0-9]+\\] ${_info} 1 unpaired rendezvous expectation\\(s\\) \\(descriptors ended ${_home_f}, landings out 0\\)"
                FAIL_REGULAR_EXPRESSION
                "${_cut_fail};\\[1:[0-9]+\\] ${_info} [1-9]")
        endif()
    endforeach()
endif()

# A rank whose endpoint does not close keeps the registered pool, the domain
# and the fabric (ARTS_NET_REFUSE_EP_CLOSE refuses the named rank's close):
# cleaned under the open endpoint, the domain's close would be refused, which
# the fail list catches.  The run itself succeeds; the verdict is in WARN and
# INFO lines.  rdzv_cut_kept adds two unpaired expectations on that rank:
# reclaim keeps them and their landings, which its DEBUG-level TEARDOWN-INFO
# reports.
if(ARTS_TEST_REFERENCE_TREE AND ARTS_DEBUG_TEARDOWN AND ARTS_DEBUG_INJECTION AND
   ARTS_MALLOC STREQUAL "mimalloc" AND ARTS_LOG_LEVEL GREATER_EQUAL 2)
    arts_test_cfg(_cfg 2n_9w_1p)
    set(_kept "registered pool, domain and fabric left unfreed: ")
    string(APPEND _kept "the fabric may still write")
    set(_verdict "PASS: multinode_edt every check reported")
    foreach(_r 0 1)
        math(EXPR _o "1 - ${_r}")
        set(_chain "\\[${_r}:[0-9]+\\] [^\n]*fi_close\\(ep\\) failed.*\\[${_r}:[0-9]+\\] [^\n]*${_kept}")
        arts_add_multinode_test(teardown_endpoint_kept_r${_r}
                                COMMAND multinode_edt)
        arts_test_properties(teardown_endpoint_kept_r${_r} PROPERTIES
            LABELS "multinode"
            TIMEOUT 60
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_NET_REFUSE_EP_CLOSE=${_r}"
            PASS_REGULAR_EXPRESSION
            "${_verdict}.*${_chain}|${_chain}.*${_verdict}"
            FAIL_REGULAR_EXPRESSION
            "FAIL:;fi_close\\((domain|fabric)\\) failed;\\[${_o}:[0-9]+\\] [^\n]*left unfreed")
    endforeach()
    # Under provider=shm a sender writes into a rank's memory itself, which no
    # close stops: every rank keeps the three at every end, a clean one too.
    set(_k0 "\\[0:[0-9]+\\] [^\n]*${_kept}")
    set(_k1 "\\[1:[0-9]+\\] [^\n]*${_kept}")
    arts_add_multinode_test(teardown_shm_kept COMMAND multinode_edt)
    arts_test_properties(teardown_shm_kept PROPERTIES
        LABELS "multinode"
        TIMEOUT 60
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};provider=shm"
        PASS_REGULAR_EXPRESSION "${_k0}.*${_k1}|${_k1}.*${_k0}"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:;fi_close\\(")
    if(ARTS_DEBUG_DB_QUARANTINE AND ARTS_DEBUG_LANDING_BALANCE AND
       ARTS_LOG_LEVEL GREATER_EQUAL 3)
        arts_add_multinode_test(rdzv_cut_kept
                                COMMAND rdzv_cut_teardown requester)
        arts_test_properties(rdzv_cut_kept PROPERTIES
            LABELS "multinode"
            TIMEOUT 60
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT
            "ARTS_CONFIG=${_cfg};ARTS_NET_RDZV_CUT=2;ARTS_NET_REFUSE_EP_CLOSE=1"
            PASS_REGULAR_EXPRESSION
            "\\[1:[0-9]+\\] [^\n]*fi_close\\(ep\\) failed.*\\[1:[0-9]+\\] [^\n]*TEARDOWN-INFO: reclaim discarded 0 unpaired rendezvous expectation\\(s\\) \\(descriptors ended 0, landings out 2\\).*\\[1:[0-9]+\\] [^\n]*${_kept}"
            FAIL_REGULAR_EXPRESSION
            "FAIL:;QUIESCENCE-DEBUG: ([1-9]|[^0-9 ]);fi_close\\((domain|fabric)\\) failed;\\[0:[0-9]+\\] [^\n]*left unfreed")
    endif()
endif()

# One-sided payloads in flight both ways at once: every block's chain of
# writers alternates between the ranks, all chains together, so the senders
# run into backpressure while the receivers pair each PUT with its metadata.
# The transport is the same on every cell, so the reference tree runs it, at
# the cfg with two progress threads (two pairings dispatched at once), and an
# injection tree lowers the one-sided ceiling so each payload leaves as six
# pieces paired on the last.
if(ARTS_TEST_REFERENCE_TREE)
    register_multinode_test(rdzv_payload_flood TIMEOUT 120 VARIANTS 2n_8w_2p)
    arts_test_properties(rdzv_payload_flood_2n_8w_2p PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: rdzv_payload_flood"
        FAIL_REGULAR_EXPRESSION "FAIL:")
    if(ARTS_DEBUG_INJECTION)
        arts_test_properties(rdzv_payload_flood_2n_8w_2p APPEND PROPERTIES
            ENVIRONMENT "ARTS_NET_MAX_MSG=8192")
    endif()
endif()

# Add-dependence-then-release hand-off: consumers whose slots are satisfied
# BEFORE the producer's release, on a DB whose home is neither the creator nor
# pre-seeded.  A hand-off with no release or publication before it is
# undefined, so this asserts only what a cell gives by construction: under
# OWNER a read is served from the creator's live buffer, which holds the bytes
# written before every satisfy, and under EXCL the creator's write turn keeps
# every reader out until the release.  VAL and INV under HOME serve the read
# at once from the home's copy, published or not, and under CDAG the ordering
# is the program's, which this one omits: neither registers it.  A wrong value
# shows as a consumer's NULL or mismatched read (FAIL: and an abort); a parked
# acquire that is never woken leaves the PASS line unprinted.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH" AND
   NOT ((ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV")
        AND ARTS_READ_SOURCE STREQUAL "HOME"))
register_multinode_test(coherence_satisfy_before_release TIMEOUT 60)
foreach(_v 2n_9w_1p 4n_4w_1p 2n_8w_2p)
    arts_test_properties(coherence_satisfy_before_release_${_v}
        APPEND PROPERTIES
        LABELS "coherence_stress")
    arts_test_properties(coherence_satisfy_before_release_${_v} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: 4 DBs observed"
        FAIL_REGULAR_EXPRESSION "FAIL:")
endforeach()
endif()

# read_before_first_publication: under VAL and INV a read is an immediate
# acquisition, so a reader's acquire of a block whose creating EDT holds it and
# has published nothing is answered while that creator still runs.  The
# creator spins, bounded, until the reader has run; a second reader and a
# writer then check that the creator's first publication wins over what the
# early read left on the reader's rank.  READER_RANK 0 is the home's own read,
# 2 a read request from a third rank.  Under EXCL the creator's write turn
# keeps every reader out until its release, and under CDAG a read unordered
# with the creator's write returns unspecified bytes whose acquisition the
# program does not constrain: neither registers it.
if(ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV")
    add_arts_test(read_before_first_publication)
    arts_hold_test(read_before_first_publication_home
                   read_before_first_publication
                   ARGS 0 16 30000 VARIANTS 2n_9w_1p 2n_8w_2p 4n_4w_1p)
    arts_hold_test(read_before_first_publication_third
                   read_before_first_publication
                   ARGS 2 16 30000 VARIANTS 4n_4w_1p)
endif()

# coherence_owner_ownership_reorder: unordered write turns from every rank on
# one block homed on rank 0, in deep batches and in short steps with a home-rank
# contender; the exact end-sum is the gate, and a stranded requester times out.
# 2n_8w_2p is the variant whose two progress threads may dispatch one peer's
# hand-over messages out of order.  Its writers are unordered, which CDAG
# does not admit.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
register_multinode_test(coherence_owner_ownership_reorder TIMEOUT 120)
foreach(_v 2n_9w_1p 4n_4w_1p 2n_8w_2p)
    arts_test_properties(coherence_owner_ownership_reorder_${_v}
        APPEND PROPERTIES
        LABELS "coherence_stress")
    arts_test_properties(coherence_owner_ownership_reorder_${_v} PROPERTIES
        FAIL_REGULAR_EXPRESSION "FAIL")
endforeach()
endif()

# coherence_owner_confirm_gate: a read ordered after a remote writer must see
# the writer's value, not a copy left at the previous holder.  Under
# OWNER the home names a new holder only when its MSG_DB_GRANT_CONFIRM
# arrives, and the writer runs only after the home's CONFIRM_ACK, which closes
# that window.  Ranks 0 and 1 hold every turn; the two progress threads let the
# transfer's messages overtake each other.  One rank never transfers anything.
register_multinode_test(coherence_owner_confirm_gate TIMEOUT 120
                        VARIANTS 2n_9w_1p 2n_8w_2p)

# coherence_grant_chain_visibility: a grant chain — remote write then remote
# read, one holding reader per rank, and a writer whose RW request is issued
# while that cohort still holds (it waits on a latch the readers count down
# once they hold, not on their completion).  Under exclusion the request waits
# at the home behind the cohort and is granted by the cohort's last read
# release; the verdict is on values only (readers see the pre-write value, the
# increment lands exactly once).  A portable OCR program — no storage kind, no
# read source — registered under every arm and rank count; valid under CDAG
# too, since its writers are ordered.
register_single_node_test(coherence_grant_chain_visibility TIMEOUT 60)
register_multinode_test(coherence_grant_chain_visibility TIMEOUT 120 VARIANTS 2n_9w_1p 4n_4w_1p)
set_tests_properties(coherence_grant_chain_visibility PROPERTIES
    FAIL_REGULAR_EXPRESSION "FAIL")
foreach(_v 2n_9w_1p 4n_4w_1p)
    arts_test_properties(coherence_grant_chain_visibility_${_v} PROPERTIES
        FAIL_REGULAR_EXPRESSION "FAIL")
endforeach()

if(ARTS_TEST_REFERENCE_TREE)
# A create of a live label parks on the slot's OoO list and installs when the
# occupant retires: an event's at its destroy, one per destroy, and an EDT's at
# its completion, whose signal is ordered after that install (whitebox, one
# rank).  Its shutdown leaves nothing parked.
add_arts_test(create_parks_until_retire)
register_single_node_test(create_parks_until_retire TIMEOUT 30)
set_tests_properties(create_parks_until_retire PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS: create_parks_until_retire"
    FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")

# label_reuse_ring_event: one event label reused across 64 lifetimes, each next
# generation's create issued while the current one is live, so it parks at the
# home until the destroy.  Every generation's value must reach its consumer in
# order, and the shutdown must leave no create parked.  It uses ranks 0 and the
# last; 2n_8w_2p is the variant whose two progress threads dispatch one peer's
# messages out of order.
add_arts_test(label_reuse_ring_event)
register_single_node_test(label_reuse_ring_event TIMEOUT 60)
register_multinode_test(label_reuse_ring_event TIMEOUT 120
                        VARIANTS 2n_9w_1p 2n_8w_2p)
foreach(_t label_reuse_ring_event label_reuse_ring_event_2n_9w_1p
        label_reuse_ring_event_2n_8w_2p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: label_reuse_ring_event 64 generations in order"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# edt_destroy_before_create: a destroy that reaches an EDT's home before its
# create parks, and the create's install replays it, retiring the EDT inside
# the install; on the home the GUID's next generation then installs and runs.
# The destroyed EDT's messages from another rank are fire-and-forget, so the
# shutdown is not covered by a group and markers are counted from -V.
# Two progress threads would let the destroy reach the home after the create,
# which edt_destroy_pending_group drives.
add_arts_test(edt_destroy_before_create)
register_single_node_test(edt_destroy_before_create TIMEOUT 30)
register_multinode_test(edt_destroy_before_create TIMEOUT 60 VARIANTS 2n_9w_1p)
foreach(_t edt_destroy_before_create edt_destroy_before_create_2n_9w_1p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: edt_destroy_before_create"
        FAIL_REGULAR_EXPRESSION "FAIL:")
endforeach()

# edt_destroy_pending_group: destroying an EDT that never ran sends the
# group DECR its completion would have, directly or through the remote
# group's proxy, so the group fires and the shutdown is quiescent.  Two
# progress threads are what let the destroy reach the home before the create.
add_arts_test(edt_destroy_pending_group)
register_single_node_test(edt_destroy_pending_group TIMEOUT 30)
register_multinode_test(edt_destroy_pending_group TIMEOUT 60
                        VARIANTS 2n_9w_1p 2n_8w_2p)
foreach(_t edt_destroy_pending_group edt_destroy_pending_group_2n_9w_1p
        edt_destroy_pending_group_2n_8w_2p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: edt_destroy_pending_group"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# edt_create_destroy_proxy: a destroy on another thread of an EDT's home,
# while the create body that installed the EDT is held right after the
# install by the runtime's injection hook, finds the remote group's
# proxy already in place and the proxy fires.  The hook exists only where the
# injection hooks are compiled; one variant also runs under the scheduler
# fuzz.
if(ARTS_DEBUG_INJECTION AND ARTS_TEST_REFERENCE_TREE)
    add_arts_test(edt_create_destroy_proxy)
    register_multinode_test(edt_create_destroy_proxy TIMEOUT 90
                            VARIANTS 2n_9w_1p 2n_8w_2p)
    arts_test_cfg(_cfg 2n_8w_2p)
    arts_add_multinode_test(edt_create_destroy_proxy_2n_8w_2p_fuzz
                            COMMAND edt_create_destroy_proxy)
    arts_test_properties(edt_create_destroy_proxy_2n_8w_2p_fuzz PROPERTIES
        LABELS "multinode"
        TIMEOUT 90
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_SCHED_FUZZ=25")
    foreach(_t edt_create_destroy_proxy_2n_9w_1p
            edt_create_destroy_proxy_2n_8w_2p
            edt_create_destroy_proxy_2n_8w_2p_fuzz)
        arts_test_properties(${_t} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: edt_create_destroy_proxy"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
endif()

# edt_create_depv_order: a creation that gives some of its EDT's slots,
# met by another thread or another generation where the order decides
# (tests/unit/edt_create_depv_order.c lists the modes).  The create body is
# held by the hook, so each order is made, not met by chance.  `verdict` reads
# the acquire census, `queued` needs a cell whose release waits for another
# rank's answer and a rank with one progress thread, and no cell compiles the
# create path differently: the reference tree runs them all.
if(ARTS_DEBUG_INJECTION AND ARTS_TEST_REFERENCE_TREE)
    add_arts_test(edt_create_depv_order)
    set(_modes overwrite parked thief fired label size
               parked:2n_9w_1p parked:2n_8w_2p thief:2n_9w_1p queued:2n_9w_1p
               label:2n_9w_1p third:4n_4w_1p message:2n_9w_1p)
    arts_counters_captured(_c NUM_DB_ACQUIRE_LOCAL_HIT)
    if(_c)
        list(APPEND _modes verdict verdict:2n_9w_1p)
    endif()
    foreach(_m IN LISTS _modes)
        string(REPLACE ":" ";" _m "${_m}")
        list(GET _m 0 _mode)
        list(LENGTH _m _n)
        set(_status 0)
        set(_pass "PASS: edt_create_depv_order ${_mode}")
        if(_mode STREQUAL "size")
            set(_status 1)
            set(_pass "over the [0-9]+-byte bound of an EDT")
        elseif(_mode STREQUAL "message")
            set(_status 1)
            set(_pass "over the [0-9]+-byte control-message bound")
        endif()
        if(_n EQUAL 1)
            set(_v 1n_20w)
            arts_add_test(edt_create_depv_order_${_mode}_${_v} STATUS ${_status}
                          COMMAND edt_create_depv_order ${_mode})
            set(_label single_node)
        else()
            list(GET _m 1 _v)
            arts_add_multinode_test(edt_create_depv_order_${_mode}_${_v}
                                    STATUS ${_status}
                                    COMMAND edt_create_depv_order ${_mode})
            set(_label multinode)
        endif()
        arts_test_cfg(_cfg ${_v})
        arts_test_properties(edt_create_depv_order_${_mode}_${_v} PROPERTIES
            LABELS "${_label}"
            TIMEOUT 60
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION "${_pass}"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
    unset(_modes)
    unset(_c)
endif()

# group_explicit_empty: a group with no member fires at its opener's DECR,
# while the opener still runs; the opener waits for the successor up to a
# bound shorter than the timeout.
add_arts_test(group_explicit_empty)
register_single_node_test(group_explicit_empty TIMEOUT 60)
register_multinode_test(group_explicit_empty TIMEOUT 90 VARIANTS 2n_9w_1p)
foreach(_t group_explicit_empty group_explicit_empty_2n_9w_1p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: group_explicit_empty"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# group_fires_while_opener_runs: a group fires when its members, a member on
# the last rank and that member's child on rank 0, finish and its opener has
# DECRed it, while the opener still runs.
add_arts_test(group_fires_while_opener_runs)
register_single_node_test(group_fires_while_opener_runs TIMEOUT 60)
register_multinode_test(group_fires_while_opener_runs TIMEOUT 90
                        VARIANTS 2n_9w_1p)
foreach(_t group_fires_while_opener_runs
        group_fires_while_opener_runs_2n_9w_1p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: group_fires_while_opener_runs"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# group_nested_chain: groups opened by the members of an outer group, on every
# rank, and chained into it keep it open until their own members are done.
# Where the injection hooks are compiled, one variant also runs under the
# scheduler fuzz.
add_arts_test(group_nested_chain)
register_multinode_test(group_nested_chain TIMEOUT 60)
set(_group_nested_chain_tests group_nested_chain_2n_9w_1p
    group_nested_chain_4n_4w_1p group_nested_chain_2n_8w_2p)
if(ARTS_DEBUG_INJECTION)
    arts_test_cfg(_cfg 2n_8w_2p)
    arts_add_multinode_test(group_nested_chain_2n_8w_2p_fuzz
                            COMMAND group_nested_chain)
    arts_test_properties(group_nested_chain_2n_8w_2p_fuzz PROPERTIES
        LABELS "multinode"
        TIMEOUT 60
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_SCHED_FUZZ=25")
    list(APPEND _group_nested_chain_tests group_nested_chain_2n_8w_2p_fuzz)
endif()
foreach(_t IN LISTS _group_nested_chain_tests)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: group_nested_chain"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# completion_event_latch_n: a completion event created with latch N, named by
# N EDTs, fires after the N-th completion.
add_arts_test(completion_event_latch_n)
register_single_node_test(completion_event_latch_n TIMEOUT 30)
register_multinode_test(completion_event_latch_n TIMEOUT 60 VARIANTS 2n_9w_1p)
foreach(_t completion_event_latch_n completion_event_latch_n_2n_9w_1p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: completion_event_latch_n"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# completion_event_before_group: an EDT that names both a group and a
# completion event satisfies the completion event at its own completion, while
# the group is still open (a member of it waits on the completion event's
# successor).
add_arts_test(completion_event_before_group)
register_single_node_test(completion_event_before_group TIMEOUT 30)
register_multinode_test(completion_event_before_group TIMEOUT 60
                        VARIANTS 2n_9w_1p)
foreach(_t completion_event_before_group
        completion_event_before_group_2n_9w_1p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: completion_event_before_group"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# edt_queue_entries_parked: on a running single-node runtime an EDT opens a cut
# on each of six blocks and then issues one operation of every entry; while
# the cuts are open nothing that must wait takes effect and the queue holds
# the waiting operations in program order, and when another thread closes
# them the queue runs them, each judged by what it changes.  The queue and the
# entries' admission are the same in every cell, so the reference tree and its
# twins run it.  The second target runs the shape in which the run ends while
# a cut is open and an operation is parked: those two entries are the rank's
# only live ones when its end begins, so where the teardown's walk runs (the
# teardown at log level 3) its verdict is the walk's count line with exactly
# them as the work the end left undone, and nothing else undone.  The third
# runs on two ranks, where a publish bumps the buffer's version (on one it
# leaves no trace): publishes parked behind a cut have run once it closed.
# The unit reads the debug reference counts only where the runtime library has
# them.
add_arts_test(edt_queue_entries_parked)
add_arts_test(edt_queue_entries_parked_shutdown SOURCE edt_queue_entries_parked)
add_arts_test(edt_queue_entries_parked_publish SOURCE edt_queue_entries_parked)
string(TOUPPER "${CMAKE_BUILD_TYPE}" _parked_bt)
if(NOT "${CMAKE_C_FLAGS} ${CMAKE_C_FLAGS_${_parked_bt}}" MATCHES "-DNDEBUG")
    foreach(_t edt_queue_entries_parked edt_queue_entries_parked_shutdown
               edt_queue_entries_parked_publish)
        target_compile_definitions(${_t} PRIVATE
            ARTS_TEST_RUNTIME_NDEBUG_UNSET=1)
    endforeach()
endif()
unset(_parked_bt)
register_single_node_test(edt_queue_entries_parked TIMEOUT 60)
register_single_node_test(edt_queue_entries_parked_shutdown TIMEOUT 30
                          ARGS shutdown)
register_multinode_test(edt_queue_entries_parked_publish TIMEOUT 60
                        ARGS publish VARIANTS 2n_9w_1p)
arts_test_properties(edt_queue_entries_parked_publish_2n_9w_1p PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS: edt_queue_entries_parked publish"
    FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
arts_test_properties(edt_queue_entries_parked PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS: edt_queue_entries_parked"
    FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
# The shutdown shape leaves a cut and a parked operation live, so its end is
# not quiescent: the walk's count line is legal, a violation and every skip
# form are not.  The unit prints its verdict before it ends the run and the
# walk its line after the stop, on another stream, so the pass item admits
# either order.
set(_parked_pass "PASS: edt_queue_entries_parked shutdown")
if(ARTS_DEBUG_TEARDOWN AND ARTS_LOG_LEVEL GREATER_EQUAL 3)
    set(_parked_walk
        "QUIESCENCE-DEBUG: 0 violation\\(s\\) \\(shutdown left undone: queued_edts=0 ooo=0 admitted_edts=0 queued_ops=2\\)")
    set(_parked_pass "(${_parked_pass}.*${_parked_walk}|${_parked_walk}.*${_parked_pass})")
    unset(_parked_walk)
endif()
arts_test_properties(edt_queue_entries_parked_shutdown PROPERTIES
    PASS_REGULAR_EXPRESSION "${_parked_pass}"
    FAIL_REGULAR_EXPRESSION
    "FAIL:;QUIESCENCE-DEBUG: ([1-9]|[^0-9 ]);teardown skipped: (origin|the node|[0-9]+ thread\\(s\\) (stopped mid-transition|still running))")
unset(_parked_pass)

endif()

# edt_queue_end_order: an EDT's end releases what it still holds before it
# satisfies its completion event.  A successor the EDT satisfied after an
# explicit release and the completion event's consumer read the released bytes
# of blocks the EDT acquired and of one it created, and the group fires after
# both members' bodies.  Every access of a block is ordered by a release and a
# satisfy, so every cell, CDAG included, runs it.
add_arts_test(edt_queue_end_order)
register_single_node_test(edt_queue_end_order TIMEOUT 30)
register_multinode_test(edt_queue_end_order TIMEOUT 60)
foreach(_t edt_queue_end_order edt_queue_end_order_2n_9w_1p
        edt_queue_end_order_4n_4w_1p edt_queue_end_order_2n_8w_2p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: edt_queue_end_order"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# group_nested_chain_writes: a group a remote member opens and chains into its
# current group, its rank's proxy of the outer group, keeps the outer group
# open until the inner members' writes to a block are done (each member writes
# after a delay, so an outer group that did not wait for them fires first).
# The members record into one block with no order among them, which CDAG
# does not admit.  It uses ranks 0 and 1 only, and its group's proxy is fed by
# messages local to each rank.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
add_arts_test(group_nested_chain_writes)
register_multinode_test(group_nested_chain_writes TIMEOUT 60 VARIANTS 2n_9w_1p)
arts_test_properties(group_nested_chain_writes_2n_9w_1p PROPERTIES
    PASS_REGULAR_EXPRESSION "PASS: group_nested_chain_writes"
    FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endif()

# group_explicit_members: an explicit group fires after its members on every
# rank and their descendants, and a reader on the last rank reads the block its
# opener wrote and released before its DECR while the opener is still running.
# The block has one writer, then a reader, so every cell runs it, CDAG
# included.  Without the opener's release before its DECR, the INV cells fail
# by the walk, which names the opener's end release's open record and the
# retire behind it (the round has the reader's copy to retire, its
# acknowledgement cut by the run's end), and the EXCL cells by the time limit
# (the reader waits for the opener's write turn); VAL and FLUSH pass, their
# release at the home awaiting nothing.
add_arts_test(group_explicit_members)
register_multinode_test(group_explicit_members TIMEOUT 60)
foreach(_v 2n_9w_1p 4n_4w_1p 2n_8w_2p)
    arts_test_properties(group_explicit_members_${_v} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: group_explicit_members"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# label_reuse_ring_edt: one reserved EDT GUID reused across 64 lifetimes, each
# generation retired by its completion, in two lanes: the next generation
# created after that completion is observed, or created early (it parks at the
# home behind the live generation).  Either way its satisfy and dependence
# follow the completion.  Every generation's value must be recorded in order,
# and the shutdown must leave no create parked.  It uses ranks 0 and the last;
# 2n_8w_2p is the variant whose two progress threads may dispatch one peer's
# messages out of order.
add_arts_test(label_reuse_ring_edt)
register_single_node_test(label_reuse_ring_edt TIMEOUT 60)
register_multinode_test(label_reuse_ring_edt TIMEOUT 120
                        VARIANTS 2n_9w_1p 2n_8w_2p)
foreach(_t label_reuse_ring_edt label_reuse_ring_edt_2n_9w_1p
        label_reuse_ring_edt_2n_8w_2p)
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: label_reuse_ring_edt 64 generations in order, late and early creates"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# db_destroy_reaches_cachers: every rank that held a block's descriptor, the
# write right, a read copy or nothing, has it retired by the block's destroy;
# each rank polls its own route table for the blocks it held, so a missed
# destroy shows whatever the descriptor kept, with no label reused, and under
# the quarantine waits until it ended exactly one descriptor per block it
# held, so a count left on a home or a cache shows too.  A block is counted by
# its round and index, since a destroyed block's name can be handed out again;
# with the name quarantine and the landing count each rank's count of names
# issued returns to what it was.
add_arts_test(db_destroy_reaches_cachers)
register_multinode_test(db_destroy_reaches_cachers TIMEOUT 90)
foreach(_v IN LISTS ARTS_TEST_MULTINODE_VARIANTS)
    arts_test_properties(db_destroy_reaches_cachers_${_v} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: db_destroy_reaches_cachers 8 rounds x 24 blocks"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# db_destroy_reaches_cachers, miss mode: each rank but the block's home, the
# rank its name says, retires its own descriptor of the block after every
# reader released, so the home's roster still names it and the notice meets an
# empty slot, which must be answered all the same.  The balance-enabled
# settle is the verdict: an empty slot alone would pass without the answer.
# Registered after arts_destroy_inflight_test.
#
# db_destroy_ack_sweep: a destroy round the end cuts (one synthetic peer, never
# answered) keeps its home registered and its buffer reachable.  It runs the
# real runtime and the leak check, so it needs the reference cell on the system
# allocator under AddressSanitizer with the descriptor quarantine and the
# landing count.  The verdict follows the teardown: with it the oracle's
# retired-home sweep closes the round and ends the descriptor, which its
# RETIRED-HOME-INFO line reports beside a clean leak check; that line is the
# verdict and a DEBUG-level message, so a tree with the teardown builds and
# registers the test only where ARTS_LOG_LEVEL compiles DEBUG messages.
# Without the teardown nothing runs after the end and the registry roots the
# descriptor and its buffer, so the pre-end checks and a clean leak check are
# the verdict, at every log level.
if(ARTS_TEST_REFERENCE_TREE AND ARTS_DEBUG_SANITIZER STREQUAL "ADDRESS" AND
   ARTS_MALLOC STREQUAL "system" AND ARTS_DEBUG_DB_QUARANTINE AND
   ARTS_DEBUG_LANDING_BALANCE AND
   (NOT ARTS_DEBUG_TEARDOWN OR ARTS_LOG_LEVEL GREATER_EQUAL 3))
    add_arts_test(db_destroy_ack_sweep)
    register_single_node_test(db_destroy_ack_sweep TIMEOUT 60)
    set(_sweep_pass "PASS: db_destroy_ack_sweep the round is open and its home listed before the end")
    if(ARTS_DEBUG_TEARDOWN)
        set(_sweep_info "[^\n]*RETIRED-HOME-INFO: walk: 1 listed live, rounds swept 1, cut units 1, tenure pins 0, retained 0, descriptors ended 1")
        set_tests_properties(db_destroy_ack_sweep PROPERTIES
            PASS_REGULAR_EXPRESSION
            "${_sweep_pass}.*${_sweep_info}|${_sweep_info}.*${_sweep_pass}"
            FAIL_REGULAR_EXPRESSION
            "FAIL:;QUIESCENCE-DEBUG: ([1-9]|[^0-9 ]);RETIRED-HOME-INFO: walk after a failed quiesce")
    else()
        set_tests_properties(db_destroy_ack_sweep PROPERTIES
            PASS_REGULAR_EXPRESSION "${_sweep_pass}"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endif()
endif()

# db_destroy_ack_hold: a destroy round whose one answer the roster peer holds
# (ARTS_CACHE_DESTROY_ACK_HOLD=1), on two ranks.  The peer's poll witnesses
# the held answer after its descriptor's retire, the destroyer's successor that
# the destroy returned meanwhile, and the home that its round is open.  Every
# cell's destroy and descriptor differ, so every tree with the hooks runs it.
#   release  the peer then opens its hold and the home's round ends; two
#            rounds, each rank once the home and once the peer.  Under the
#            quarantine the peer's poll waits for its descriptor of the block
#            to end, and the home's, after the round, for its own: each rank
#            must end exactly that one, so a count left on either fails.
#            Under EXCL·RETAIN the home's end also waits for the answer's
#            report of the read grant the notice cancelled.
#   cut      the home ends the run instead.  With the teardown the home's
#            oracle closes the cut round, which its RETIRED-HOME-INFO line
#            reports, and the peer's quiesce frees the held copy unsent.
#            Elsewhere the round's one cut unit is the held answer, and the
#            walk ends the retired home's descriptor, which the home's own
#            check saw in its route slot under its window tag.  Under
#            EXCL·RETAIN the destroy marked the home's word, whose last count,
#            the peer's cancelled read grant, only the cut answer would have
#            reported: the round's two cut units are the held answer and the
#            retire's, and the marked home, never retired, stays live in its
#            slot; the walk takes it from its slot and ends it, in every tree.
#            The walk's line is a DEBUG-level
#            message and the peer's an INFO-level one; the walk's count of
#            descriptors ended needs the quarantine, and the landing count is
#            what the home's check that its round is open before the end
#            reads.  Without the teardown (the reference cell under
#            AddressSanitizer) nothing runs after the end: the verdict is the
#            held witness, the status and the sanitizer, and no oracle line.
# In the reference tree, whose transport and teardown every cell shares: the
# release with the read requests also held (ARTS_REQUEST_DELAY_MS), wherever
# the hooks are compiled, since its verdict is the program's own; and, with
# the teardown, the cut with the home's endpoint close refused (the walk drops
# nothing, the home is retained, reclaim keeps the landings and the pool
# stays) and the cut made by the rendezvous hook on the holding rank
# (ARTS_NET_RDZV_CUT).
if(ARTS_DEBUG_INJECTION)
    add_arts_test(db_destroy_ack_hold)
    # arts_ack_hold_test(<name> <mode> PASS <regex> FAIL <regex>...
    #                    [ENV <VAR=value>...])
    function(arts_ack_hold_test name mode)
        cmake_parse_arguments(ARG "" "PASS" "FAIL;ENV" ${ARGN})
        foreach(_v 2n_9w_1p 2n_8w_2p)
            arts_test_cfg(_cfg ${_v})
            set(_env "ARTS_CONFIG=${_cfg}" "ARTS_CACHE_DESTROY_ACK_HOLD=1"
                ${ARG_ENV})
            arts_add_multinode_test(${name}_${_v}
                                    COMMAND db_destroy_ack_hold ${mode})
            arts_test_properties(${name}_${_v} PROPERTIES
                LABELS "multinode"
                TIMEOUT 90
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "${_env}"
                PASS_REGULAR_EXPRESSION "${ARG_PASS}"
                FAIL_REGULAR_EXPRESSION "${ARG_FAIL}")
        endforeach()
    endfunction()
    # Every order of the lines of `chain`, kept in their order, and `line`.
    function(arts_ack_hold_orders out line)
        set(_chain ${ARGN})
        list(LENGTH _chain _n)
        set(_alts "")
        foreach(_at RANGE 0 ${_n})
            set(_seq ${_chain})
            list(INSERT _seq ${_at} "${line}")
            list(JOIN _seq ".*" _alt)
            list(APPEND _alts "${_alt}")
        endforeach()
        list(JOIN _alts "|" _alts)
        set(${out} "(${_alts})" PARENT_SCOPE)
    endfunction()

    set(_release_pass "PASS: db_destroy_ack_hold release 2 rounds, each answer held and then sent once")
    # The teardown's walk must report no violation and no parked payload,
    # whatever the last tasks' ends still owe when the end arrives.
    set(_release_fail "FAIL:" "QUIESCENCE-DEBUG: ([1-9]|[^0-9 ])"
        "QUIESCENCE-DEBUG: [^\n]*ooo=[1-9]")
    arts_ack_hold_test(db_destroy_ack_hold_release release
        PASS "${_release_pass}"
        FAIL ${_release_fail})
    if(ARTS_TEST_REFERENCE_TREE)
        arts_ack_hold_test(db_destroy_ack_hold_req_delay release
            ENV "ARTS_REQUEST_DELAY_MS=5:drain"
            PASS "${_release_pass}"
            FAIL ${_release_fail})
    endif()

    set(_held "PASS: db_destroy_ack_hold cut: the answer is held and its round open before the end")
    # Under EXCL·RETAIN the peer's read grant, which the notice cancels and
    # only the cut answer would report, keeps the marked home installed and
    # its round owing the retire's unit beside the answer's.
    if(ARTS_VALIDITY STREQUAL "EXCL" AND ARTS_RETENTION STREQUAL "RETAIN")
        set(_walk "cut units 2, tenure pins 0, retained 0, descriptors ended 1")
    else()
        set(_walk "cut units 1, tenure pins 0, retained 0, descriptors ended 1")
    endif()
    set(_swept "\\[0:[0-9]+\\] [^\n]*RETIRED-HOME-INFO: walk: 1 listed live, rounds swept 1, ${_walk}")
    set(_freed "\\[1:[0-9]+\\] [^\n]*ARTS_CACHE_DESTROY_ACK_HOLD freed 1 held answer\\(s\\) unsent")
    set(_hold_fail "FAIL:" "QUIESCENCE-DEBUG: ([1-9]|[^0-9 ])"
        "shutdown watchdog" "after this thread's shutdown post")
    # A cut leaves work undone, so a thread still running is legal: the
    # fail lists name the skip forms that are defects.
    set(_skip_fail
        "teardown skipped: (origin|the node|[0-9]+ thread\\(s\\) stopped mid-transition)")
    if(ARTS_DEBUG_TEARDOWN AND ARTS_DEBUG_LANDING_BALANCE AND
       ARTS_DEBUG_DB_QUARANTINE AND ARTS_LOG_LEVEL GREATER_EQUAL 3)
        arts_ack_hold_orders(_ends "${_freed}" "${_swept}")
        # The descriptor the walk ended is the walk's figure alone: the home's
        # reclaim, which discards nothing here, reports none ended.
        arts_ack_hold_test(db_destroy_ack_hold_cut cut
            PASS "${_held}.*${_ends}"
            FAIL ${_hold_fail} "${_skip_fail}" "left unfreed"
                 "RETIRED-HOME-INFO: walk after a failed quiesce"
                 "\\[0:[0-9]+\\] [^\n]*TEARDOWN-INFO: [^\n]*descriptors ended [1-9]")
    endif()
    if(ARTS_TEST_REFERENCE_TREE AND NOT ARTS_DEBUG_TEARDOWN AND
       ARTS_DEBUG_SANITIZER STREQUAL "ADDRESS")
        arts_ack_hold_test(db_destroy_ack_hold_cut_kept cut
            PASS "${_held}"
            FAIL ${_hold_fail} "RETIRED-HOME-INFO: walk"
                 "ARTS_CACHE_DESTROY_ACK_HOLD freed")
    endif()
    if(ARTS_TEST_REFERENCE_TREE AND ARTS_DEBUG_TEARDOWN AND
       ARTS_DEBUG_LANDING_BALANCE AND ARTS_DEBUG_DB_QUARANTINE AND
       ARTS_LOG_LEVEL GREATER_EQUAL 3)
        arts_ack_hold_orders(_ends "${_freed}"
            "\\[0:[0-9]+\\] [^\n]*fi_close\\(ep\\) failed"
            "\\[0:[0-9]+\\] [^\n]*RETIRED-HOME-INFO: walk after a failed quiesce: 1 listed live, rounds swept 0, cut units 0, tenure pins 0, retained 1, descriptors ended 0"
            "\\[0:[0-9]+\\] [^\n]*its landings and recv buffers are kept"
            "\\[0:[0-9]+\\] [^\n]*registered pool, domain and fabric left unfreed: the fabric may still write")
        arts_ack_hold_test(db_destroy_ack_hold_cut_refused cut
            ENV "ARTS_NET_REFUSE_EP_CLOSE=0"
            PASS "${_held}.*${_ends}"
            FAIL ${_hold_fail} "${_skip_fail}"
                 "RETIRED-HOME-INFO: walk: "
                 "fi_close\\((domain|fabric)\\) failed"
                 "\\[1:[0-9]+\\] [^\n]*left unfreed")
        arts_ack_hold_orders(_ends "${_swept}" "${_freed}"
            "\\[1:[0-9]+\\] [^\n]*TEARDOWN-INFO: reclaim discarded 1 unpaired rendezvous expectation\\(s\\) \\(descriptors ended 0, landings out 0\\)")
        arts_ack_hold_test(db_destroy_ack_hold_rdzv_cut rdzv
            ENV "ARTS_NET_RDZV_CUT=1"
            PASS "PASS: db_destroy_ack_hold rdzv: the answer is held and its round open before the end.*${_ends}"
            FAIL ${_hold_fail} "${_skip_fail}" "left unfreed"
                 "RETIRED-HOME-INFO: walk after a failed quiesce"
                 "\\[0:[0-9]+\\] [^\n]*TEARDOWN-INFO: reclaim discarded")
    endif()
endif()

# db_read_return_trails_teardown: under EXCL·RETAIN a rank answers its own
# read request as the block's new owner, and the runtime's injection hook
# (arts_excl_own_read_return_hook) holds that answer's return to the home
# while the block's destroy marks the home's word with that read counted: the
# round must stay open, the home installed, until the return, which acts on
# the marked home through the home's token, takes its word to zero counts,
# retires it and lets the round end.  The marked word and the token path exist
# only in that cell, and the verdict reads the round's units, its counts and
# the descriptors ended, so the test registers where the hooks, the landing
# count and the quarantine all compile: the cell's validation tree and its
# ThreadSanitizer twin.  The hook holds one of the owner's progress threads
# and the other must dispatch the notice, so only the variant with two
# progress threads runs it.
if(ARTS_VALIDITY STREQUAL "EXCL" AND ARTS_RETENTION STREQUAL "RETAIN" AND
   ARTS_DEBUG_INJECTION AND ARTS_DEBUG_LANDING_BALANCE AND
   ARTS_DEBUG_DB_QUARANTINE)
    add_arts_test(db_read_return_trails_teardown)
    register_multinode_test(db_read_return_trails_teardown TIMEOUT 90
                            VARIANTS 2n_8w_2p)
    arts_test_properties(db_read_return_trails_teardown_2n_8w_2p PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: db_read_return_trails_teardown"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endif()

# db_destroy_untouched_rank: a block homed on the first rank is destroyed by a
# task on the last rank that never acquired it; the home polls its route table
# until the block is no longer installed, so a destroy that never left the
# last rank, or that no arm's home teardown acted on, fails the run.  Under
# the quarantine the home also waits until it ended exactly one descriptor,
# the block's, so a count left on a home whose roster is empty fails it.  Both
# two-rank variants, since the poll makes the verdict independent of the order
# the home dispatches the messages in.
add_arts_test(db_destroy_untouched_rank)
register_multinode_test(db_destroy_untouched_rank TIMEOUT 60
                        VARIANTS 2n_9w_1p 2n_8w_2p)
foreach(_v 2n_9w_1p 2n_8w_2p)
    arts_test_properties(db_destroy_untouched_rank_${_v} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: db_destroy_untouched_rank"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# db_create_issue: every create path (the home on the creator's rank, on the
# next rank and, from three ranks up, on the one after; the creator's hold or
# ARTS_DB_PROP_NO_ACQUIRE; sizes 0, 64 and 65536 and, but in the CXL trees,
# whose creator mints a slot of the block's size, two creates of the 16 GiB
# class per creator and home, both taking no hold: the class gives each other
# rank a share of one name on two ranks and none on four, so a create homed
# elsewhere takes a name of a batch of the home's, or waits for one) from EDTs
# on every rank.  A create homed on another rank waits for nothing from the
# home: an acquiring creator's own descriptor is installed when it returns,
# and a create that takes no hold installs nothing on its rank.  The name
# carries the home and covers the size, every name is distinct (no block is
# destroyed before every block was created, so no name is handed out again
# inside the program), the home's roster names an acquiring creator and no
# NO_ACQUIRE one, every rank reads the bytes the writes before it left (no
# 16 GiB block is acquired), and after the destroys no rank holds a block.
# Where the quarantine and the landing count compile, the ranks' descriptors
# ended and destroy rounds are judged too, and with the name quarantine each
# rank's count of names issued returns to what it was.  Writes are ordered by
# happens-before, so every cell, FLUSH included, runs it.
add_arts_test(db_create_issue)
register_multinode_test(db_create_issue TIMEOUT 120
                        VARIANTS 2n_9w_1p 2n_8w_2p 4n_4w_1p)
foreach(_v 2n_9w_1p 2n_8w_2p 4n_4w_1p)
    arts_test_properties(db_create_issue_${_v} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: db_create_issue"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# db_name_reuse_ring: a ring of blocks homed on rank 0, created alternately by
# rank 0 and by rank 1, read on every rank, written, read again and destroyed,
# in lanes.  The long form (every iteration of the suite's run) judges the
# home's allocator after the last destroy: the class's frontier stays within
# the names the threads can hold, so names returned; the short form (the
# loops' run) judges the values alone.  Every access is ordered by
# happens-before, so every cell, FLUSH included, runs it and no
# ThreadSanitizer residue is reachable.
add_arts_test(db_name_reuse_ring)
register_multinode_test(db_name_reuse_ring TIMEOUT 240)
add_arts_test(db_name_reuse_ring_short SOURCE db_name_reuse_ring)
register_multinode_test(db_name_reuse_ring_short TIMEOUT 120 ARGS short)
foreach(_v IN LISTS ARTS_TEST_MULTINODE_VARIANTS)
    arts_test_properties(db_name_reuse_ring_${_v} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: db_name_reuse_ring 4096 iterations on [0-9]+ ranks, names returned"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    arts_test_properties(db_name_reuse_ring_short_${_v} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: db_name_reuse_ring 256 iterations on [0-9]+ ranks, values read"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()

# db_any_word: any word of a block names it at every entry (a dependence slot,
# release, downgrade, publish, destroy, the satisfy carrying a word), on the
# home's rank and on another, on every arm; `words` the slots, `hold` the calls
# that end a hold, and the calls that keep one: `downgrade` registers where a
# reader on another rank is admitted once the caller's write hold has become a
# read hold (VAL, INV, FLUSH, and EXCL under RETAIN, whose owner serves it
# from the resident copy), `publish` where one is admitted while the caller
# still writes (VAL, INV, FLUSH), and `near`, the same two calls with the
# reader on the caller's rank, on the exclusion trees: under EXCL no reader
# on another rank is admitted while a writer of the rank holds the block, and
# under PURGE none before the rank holds nothing.  Every access of the
# program is ordered by happens-before, so every cell, FLUSH included, runs
# it and no ThreadSanitizer residue is reachable.
set(_any_shapes words hold)
if(ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV"
   OR ARTS_VALIDITY STREQUAL "FLUSH")
    list(APPEND _any_shapes downgrade publish)
else()
    list(APPEND _any_shapes near)
    if(ARTS_RETENTION STREQUAL "RETAIN")
        list(APPEND _any_shapes downgrade)
    endif()
endif()
foreach(_s IN LISTS _any_shapes)
    add_arts_test(db_any_word_${_s} SOURCE db_any_word)
    register_single_node_test(db_any_word_${_s} TIMEOUT 120 ARGS ${_s})
    register_multinode_test(db_any_word_${_s} TIMEOUT 180 ARGS ${_s})
    foreach(_t db_any_word_${_s} db_any_word_${_s}_2n_9w_1p
               db_any_word_${_s}_4n_4w_1p db_any_word_${_s}_2n_8w_2p)
        arts_test_properties(${_t} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: db_any_word ${_s} [0-9]+ cases"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
endforeach()
unset(_any_shapes)

# shutdown_blocked_create_ends: a create homed on another rank whose worker
# sleeps for a name when the run ends: the home holds its refill answer
# (ARTS_DB_NAME_BATCH_HOLD=1); an EDT on the creator's rank waits until its
# lease counts the one waiting create, and an EDT on the home then waits until
# the home holds the one answer and ends the run, so the creating worker is
# asleep in its create at the end.  Rank 0 prints the verdict before it posts
# the end; its teardown then frees the held answer unsent and counts its one
# name as handed out and not created, while rank 1's oracle prints its skip
# after its stop poll, at any point after the verdict: the creator's rank
# finds a thread that never stopped.  The shutdown leaves work undone by
# design, so the fail list names the defect forms of the skip alone.  The
# hold, the lease's count and the DEBUG lines it judges exist only with the
# injection hooks, the name quarantine and the teardown at log level 3: the
# reference tree and its ThreadSanitizer twin.
if(ARTS_TEST_REFERENCE_TREE AND ARTS_DEBUG_INJECTION AND ARTS_DEBUG_TEARDOWN AND
   ARTS_DEBUG_DB_NAME_QUARANTINE AND ARTS_LOG_LEVEL GREATER_EQUAL 3 AND
   NOT ARTS_DEBUG_SANITIZER STREQUAL "ADDRESS")
    add_arts_test(shutdown_blocked_create_ends)
    set(_sbc_bound 20000)
    set(_sbc_timeout 60)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_sbc_bound 50000)
        set(_sbc_timeout 300)
    endif()
    set(_sbc_skip "\\[1:[0-9]+\\] [^\n]*teardown skipped: [0-9]+ thread\\(s\\) still running")
    set(_sbc_freed "\\[0:[0-9]+\\] [^\n]*ARTS_DB_NAME_BATCH_HOLD freed 1 held batch\\(es\\) unsent")
    set(_sbc_names "\\[0:[0-9]+\\] [^\n]*NAMES-INFO: 0 names issued and not handed back, 1 handed out and not created")
    set(_sbc_ends
        "(${_sbc_skip}.*${_sbc_freed}.*${_sbc_names}|${_sbc_freed}.*${_sbc_skip}.*${_sbc_names}|${_sbc_freed}.*${_sbc_names}.*${_sbc_skip})")
    arts_test_cfg(_cfg 2n_8w_2p)
    arts_add_multinode_test(shutdown_blocked_create_ends_2n_8w_2p
                            COMMAND shutdown_blocked_create_ends ${_sbc_bound})
    arts_test_properties(shutdown_blocked_create_ends_2n_8w_2p PROPERTIES
        LABELS "multinode"
        TIMEOUT ${_sbc_timeout}
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_DB_NAME_BATCH_HOLD=1"
        PASS_REGULAR_EXPRESSION
        "PASS: shutdown_blocked_create_ends reached shutdown.*${_sbc_ends}"
        FAIL_REGULAR_EXPRESSION
        "FAIL:;teardown skipped: (origin|the node|[0-9]+ thread\\(s\\) stopped mid-transition)")
    unset(_sbc_bound)
    unset(_sbc_timeout)
    unset(_sbc_skip)
    unset(_sbc_freed)
    unset(_sbc_names)
    unset(_sbc_ends)
endif()

# The creator's side of a data block's create homed on another rank, on two
# ranks, rank 0 the home.  A creating rank names its blocks from its supply of
# the home's names of the block's size class: its share, then the names the
# home's batches hand it.  Blocks of a large class take no hold
# (ARTS_DB_PROP_NO_ACQUIRE), so nothing is allocated for them.  Every wait is
# an EDT that re-creates itself and fails the run at its bound (the program's
# last argument), and every end but db_name_class_exhausted's, which is the
# class's error, follows every EDT's completion.
#   create_waits_for_name <mode> (2n_8w_2p; the reference tree and its
#     ThreadSanitizer twin; the injection hooks and the landing count): a
#     create whose supply holds no name sleeps until a batch of the home
#     hands it one.  one: eight serial creates of the 32 GiB class, of which
#     a rank holds no share on two ranks, each answered by a batch of exactly
#     one name (the batch hook), the names distinct, none left handed out
#     (no NAMES-INFO line).  burst (ARTS_DB_NAME_BATCH_HOLD=1): the 4 GiB
#     class, share 7; the fourth of rank 1's seven share creates asks ahead
#     of need and the home holds the answer; W - 2 creates then sleep, the
#     lease counts exactly them, none returned, and the home holds that one
#     answer (a create that finds a request out sends none); once opened,
#     every waiting create returns once with a distinct name, the home sent
#     exactly two batches (k - 3 names, then the rest of the waiting creates'
#     on top of a full share) and, with the name quarantine, its teardown
#     counts the k names rank 1's lease holds as handed out and not created.
#     refill (ARTS_DB_CREATE_HOLD=1): W - 2 EDTs each create three blocks of
#     the 32 GiB class with their messages held at rank 1; after each batch
#     left, the batch hook finds the home's count of names handed to rank 1
#     and not created covering every name it handed; once rank 1 opens its
#     hold the count returns to 0 (no NAMES-INFO line).
#   db_rule_name_returned (both 2-rank variants; the reference tree and its
#     Release twin; no debug facility): rank 1 creates and destroys three
#     blocks of its share of the 4 GiB class, which the home never takes; the
#     rounds give the names back into the home's allocator over share
#     positions, which the creates' arrivals covered (its count rises by
#     three), and the home's next batch hands out those three before one
#     fresh name (its frontier issued one).  With the name quarantine the
#     teardown counts the batch's four names as handed out and not created.
#   db_rule_name_second_life (both 2-rank variants, ARTS_DB_CREATE_HOLD=1;
#     the reference tree and its ThreadSanitizer twin; the injection hooks
#     and the landing count): the home creates and destroys a block of the
#     32 GiB class; rank 1's create of the class, its message held, is handed
#     that name again by the home's batch, and its destroy, parked at the
#     home on the name before the create arrived (exactly that node), runs
#     on the second block once rank 1 opens its hold: one round more begins
#     and ends, and the name is handed back (no NAMES-INFO line).
#   db_name_class_exhausted <mode> (2n_9w_1p; the reference tree and its
#     Release twin; no debug facility; STATUS 1): the run ends at the create
#     that finds no name and at no earlier point, the home printing the
#     class's error with the class, its byte range and stride, the rank and
#     EDT of the create, and its census.  tib: the 1 TiB class (3 names, no
#     share): rank 1's fourth create, once the home installed the first
#     three.  spec: the 4 GiB class (1,023 names, share 7): rank 1 creates all
#     1,023, its requests ahead of need refused without an end, then once
#     more.  home: the 4 GiB class on rank 0 itself: its 1,016 names, none of
#     rank 1's share, then once more, the census counting rank 1's 7 as never
#     begun.
#   create_credit_races <mode> (both 2-rank variants,
#     ARTS_DB_CREATE_RETURN_HOLD=1; the cells whose home answers a create with
#     a credit, VAL and INV under the HOME read source, CDAG·FLUSH and
#     EXCL·PURGE in rank memory, and their ThreadSanitizer twins; the
#     injection hooks, the landing count and the descriptor quarantine): rank
#     1 creates a 64-byte block taking the hold, its descriptor installed and
#     owing the held answer with no credit, writes and releases (a write-back
#     with no credit).  first: once the creator completed the home opens its
#     hold, and the answer lands in the creator's credit word only if it was
#     empty; a writer then reads the creator's bytes and writes, and a reader
#     after it reads them.  refill: a writer holding the block with a credit
#     in the word (an acknowledgement's refill, or EXCL·PURGE's grant) has
#     the home open its hold and finds the word unchanged once the answer was
#     handled; a reader after it reads its bytes.  destroy: the creator
#     destroys the block after its release; with the round ended and the
#     answer held rank 1's descriptor is retired and not ended, and it ends
#     once the answer arrives.  land (VAL and INV under HOME, `_2n_8w_2p`: the
#     second progress thread hands the answer over while the first is held):
#     the publish flight's step hook holds the acknowledgement of the
#     creator's write-back before its refill until the answer landed in the
#     empty word, and the refill then replaces it; FLUSH's write-back has no
#     such step, and EXCL·PURGE meets the order in first, where the writer's
#     grant replaces the answer's credit.  No NAMES-INFO line: every name is
#     handed back.
if(ARTS_TEST_REFERENCE_TREE AND ARTS_DEBUG_INJECTION AND
   ARTS_DEBUG_LANDING_BALANCE AND NOT ARTS_DEBUG_SANITIZER STREQUAL "ADDRESS")
    set(_cw_bound 20000)
    set(_cw_timeout 90)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_cw_bound 50000)
        set(_cw_timeout 300)
    endif()
    set(_cw_fail "FAIL:" "QUIESCENCE-DEBUG:" "teardown skipped"
        "ARTS_DB_NAME_BATCH_HOLD freed" "ARTS_DB_CREATE_HOLD freed")
    add_arts_test(create_waits_for_name)
    arts_test_cfg(_cfg 2n_8w_2p)
    foreach(_row "one|-" "burst|ARTS_DB_NAME_BATCH_HOLD=1"
                 "refill|ARTS_DB_CREATE_HOLD=1")
        string(REPLACE "|" ";" _parts "${_row}")
        list(GET _parts 0 _m)
        list(GET _parts 1 _hold)
        set(_env "ARTS_CONFIG=${_cfg}")
        if(NOT _hold STREQUAL "-")
            list(APPEND _env "${_hold}")
        endif()
        set(_pass "PASS: create_waits_for_name ${_m}:")
        set(_fail ${_cw_fail})
        if(_m STREQUAL "burst")
            if(ARTS_DEBUG_DB_NAME_QUARANTINE AND ARTS_DEBUG_TEARDOWN AND
               ARTS_LOG_LEVEL GREATER_EQUAL 3)
                set(_pass "${_pass}.*\\[0:[0-9]+\\] [^\n]*NAMES-INFO: 0 names issued and not handed back, 7 handed out and not created")
            endif()
        else()
            list(APPEND _fail "NAMES-INFO")
        endif()
        arts_add_multinode_test(create_waits_for_name_${_m}_2n_8w_2p
            COMMAND create_waits_for_name ${_m} ${_cw_bound})
        arts_test_properties(create_waits_for_name_${_m}_2n_8w_2p PROPERTIES
            LABELS "multinode" TIMEOUT ${_cw_timeout}
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "${_env}"
            PASS_REGULAR_EXPRESSION "${_pass}"
            FAIL_REGULAR_EXPRESSION "${_fail}")
    endforeach()
    add_arts_test(db_rule_name_second_life)
    foreach(_v 2n_9w_1p 2n_8w_2p)
        arts_test_cfg(_cfg ${_v})
        arts_add_multinode_test(db_rule_name_second_life_${_v}
            COMMAND db_rule_name_second_life ${_cw_bound})
        arts_test_properties(db_rule_name_second_life_${_v} PROPERTIES
            LABELS "multinode" TIMEOUT ${_cw_timeout}
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_DB_CREATE_HOLD=1"
            PASS_REGULAR_EXPRESSION "PASS: db_rule_name_second_life:"
            FAIL_REGULAR_EXPRESSION "${_cw_fail};NAMES-INFO")
    endforeach()
    unset(_cw_bound)
    unset(_cw_timeout)
    unset(_cw_fail)
    unset(_row)
    unset(_parts)
    unset(_m)
    unset(_hold)
    unset(_env)
    unset(_pass)
    unset(_fail)
endif()
if(ARTS_TEST_REFERENCE_TREE AND ARTS_DEBUG_SANITIZER STREQUAL "OFF")
    add_arts_test(db_rule_name_returned)
    set(_rr_pass "PASS: db_rule_name_returned:")
    if(ARTS_DEBUG_DB_NAME_QUARANTINE AND ARTS_DEBUG_TEARDOWN AND
       ARTS_LOG_LEVEL GREATER_EQUAL 3)
        set(_rr_pass "${_rr_pass}.*\\[0:[0-9]+\\] [^\n]*NAMES-INFO: 0 names issued and not handed back, 4 handed out and not created")
    endif()
    foreach(_v 2n_9w_1p 2n_8w_2p)
        arts_test_cfg(_cfg ${_v})
        arts_add_multinode_test(db_rule_name_returned_${_v}
            COMMAND db_rule_name_returned 20000)
        arts_test_properties(db_rule_name_returned_${_v} PROPERTIES
            LABELS "multinode" TIMEOUT 90
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION "${_rr_pass}"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:;teardown skipped")
    endforeach()
    unset(_rr_pass)
    add_arts_test(db_name_class_exhausted)
    # A semicolon would split a pass regex into alternatives, so the error's
    # semicolons are matched by ".".
    set(_ce_err "\\[0:[0-9]+\\] [^\n]*arts_db_create: no name of size class")
    set(_ce_4g "704 \\(blocks of 4227858433\\.\\.4294967296 bytes, stride 4294967296\\) is free on rank 0")
    set(_ce_1t "960 \\(blocks of 1082331758593\\.\\.1099511627776 bytes, stride 1099511627776\\) is free on rank 0")
    set(_ce_tail ", or leased to other ranks \\([^\n]*\n[^\n]*\n[^\n]*.\n  share per rank k_c =")
    set(_ce_pass_tib
        "\\[1\\] db_name_class_exhausted tib: 3 creates returned, every block installed at its home.*${_ce_err} ${_ce_1t}\n  for a create on rank 1 in EDT [0-9]+: the class has 3 names on rank 0.\n  0 free on rank 0, 3 in use( \\(issued: 3\\))?${_ce_tail} 0 \\(F = 64, R = 2\\), batch B = 1024")
    set(_ce_pass_spec
        "\\[1\\] db_name_class_exhausted spec: 1023 creates returned, every block installed at its home.*${_ce_err} ${_ce_4g}\n  for a create on rank 1 in EDT [0-9]+: the class has 1023 names on rank 0.\n  0 free on rank 0, 1023 in use( \\(issued: 1023\\))?${_ce_tail} 7 \\(F = 64, R = 2\\), batch B = 1024")
    set(_ce_pass_home
        "\\[0\\] db_name_class_exhausted home: 1016 creates returned, every block installed at its home.*${_ce_err} ${_ce_4g}\n  for a create on rank 0 in EDT [0-9]+: the class has 1023 names on rank 0.\n  0 free on rank 0, 1023 in use( \\(issued: 1016\\))?${_ce_tail} 7 \\(F = 64, R = 2\\), batch B = 1024")
    arts_test_cfg(_cfg 2n_9w_1p)
    foreach(_m tib spec home)
        arts_add_multinode_test(db_name_class_exhausted_${_m}_2n_9w_1p STATUS 1
            COMMAND db_name_class_exhausted ${_m} 20000)
        arts_test_properties(db_name_class_exhausted_${_m}_2n_9w_1p PROPERTIES
            LABELS "multinode" TIMEOUT 90
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION "${_ce_pass_${_m}}"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
    unset(_ce_err)
    unset(_ce_4g)
    unset(_ce_1t)
    unset(_ce_tail)
    unset(_ce_pass_tib)
    unset(_ce_pass_spec)
    unset(_ce_pass_home)
endif()
if((((ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV") AND
     ARTS_READ_SOURCE STREQUAL "HOME") OR ARTS_VALIDITY STREQUAL "FLUSH" OR
    (ARTS_VALIDITY STREQUAL "EXCL" AND ARTS_RETENTION STREQUAL "PURGE" AND
     NOT ARTS_USE_CXL)) AND
   ARTS_DEBUG_INJECTION AND ARTS_DEBUG_LANDING_BALANCE AND
   ARTS_DEBUG_DB_QUARANTINE AND NOT ARTS_DEBUG_SANITIZER STREQUAL "ADDRESS")
    add_arts_test(create_credit_races)
    set(_cr_bound 20000)
    set(_cr_timeout 90)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_cr_bound 50000)
        set(_cr_timeout 300)
    endif()
    set(_cr_runs "first|2n_9w_1p" "first|2n_8w_2p" "refill|2n_9w_1p"
        "refill|2n_8w_2p" "destroy|2n_9w_1p" "destroy|2n_8w_2p")
    if((ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV") AND
       ARTS_READ_SOURCE STREQUAL "HOME")
        list(APPEND _cr_runs "land|2n_8w_2p")
    endif()
    foreach(_row IN LISTS _cr_runs)
        string(REPLACE "|" ";" _parts "${_row}")
        list(GET _parts 0 _m)
        list(GET _parts 1 _v)
        arts_test_cfg(_cfg ${_v})
        arts_add_multinode_test(create_credit_races_${_m}_${_v}
            COMMAND create_credit_races ${_m} ${_cr_bound})
        arts_test_properties(create_credit_races_${_m}_${_v} PROPERTIES
            LABELS "multinode" TIMEOUT ${_cr_timeout}
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_DB_CREATE_RETURN_HOLD=1"
            PASS_REGULAR_EXPRESSION "PASS: create_credit_races ${_m}:"
            FAIL_REGULAR_EXPRESSION
                "FAIL:;QUIESCENCE-DEBUG:;NAMES-INFO;teardown skipped;ARTS_DB_CREATE_RETURN_HOLD freed")
    endforeach()
    unset(_cr_bound)
    unset(_cr_timeout)
    unset(_cr_runs)
    unset(_row)
    unset(_parts)
    unset(_m)
    unset(_v)
endif()

# db_create_refuses_non_rank: a data-block create whose hint names no rank of
# the run (a rank past the last, ARTS_HINT_ANY_RANK, ARTS_HINT_ROUND_ROBIN),
# with the creator's hold or with ARTS_DB_PROP_NO_ACQUIRE, ends the run with
# status 1 and the error naming the hint, before anything is sent, in every
# build.  The check is shared code, so the reference tree and its Release twin
# run it.
if(ARTS_TEST_REFERENCE_TREE)
    add_arts_test(db_create_refuses_non_rank)
    arts_test_cfg(_cfg 1n_20w)
    foreach(_shape past_n any_rank round_robin)
        foreach(_mode hold no_acquire)
            set(_name db_create_refuses_non_rank_${_shape}_${_mode})
            if(_mode STREQUAL "no_acquire")
                set(_mode_arg no_acquire)
            else()
                set(_mode_arg "")
            endif()
            arts_add_test(${_name} STATUS 1
                          COMMAND db_create_refuses_non_rank ${_shape}
                                  ${_mode_arg})
            set_tests_properties(${_name} PROPERTIES
                LABELS "single_node"
                TIMEOUT 30
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "ARTS_CONFIG=${_cfg}"
                PASS_REGULAR_EXPRESSION
                "arts_db_create: hint rank [0-9]+ names no rank of this run")
        endforeach()
    endforeach()
endif()

# The home's parking of the messages and the acquires that name a data block
# before its create arrived.  Rank 1's create of a block homed on rank 0, the
# run's only create homed on another rank, is held at rank 1
# (ARTS_DB_CREATE_HOLD=1); an EDT on rank 0 reads the nodes parked on the
# block's name (arts_ooo_debug_parked) of every engine kind until they are
# exactly the test's, failing the run on a node beyond them or, with "window
# not reached", at its bound, and then has rank 1 open the hold, so the
# create's arrival installs the block and runs what was parked on it.  The
# forced order needs the injection hooks; the destroys read the landing count.
#   db_early_message_parks <mode>: messages from other ranks.  read (a third
#     rank's read request, FLUSH's fetch request; the reader runs once) and
#     write (a third rank's write request; the writer's pattern is read back
#     after its completion), on four ranks, and destroy (a DESTROY: the round
#     begins and ends once and the name is handed back, so no NAMES-INFO line
#     at the end), on every cell; read_after_release (the creator writes,
#     releases and readies a third rank's reader, which reads the pattern)
#     only where a release holds nothing of its EDT (the OWNER read source,
#     and EXCL·PURGE, whose landing-less or data-less EXCL_RELEASE parks
#     beside the read); release_leg (the creator's release sends the home its
#     one message, which parks; a reader after the open reads the pattern)
#     only where a release sends the home a message (not the OWNER read
#     source); destroy_refill (the destroy on a name of a refill, the 32 GiB
#     class) not in the CXL trees, whose creator mints a slot of the block's
#     size.  The ThreadSanitizer twins run the two-rank modes.
#   home_acquire_before_create: two EDTs on rank 0 acquire the block, RO and
#     RW (the walk's serialized slot on every cell that has one); each runs
#     once on the installed block.  Where a release holds a record in its
#     EDT's queue (VAL and INV under HOME, FLUSH) the create takes no hold;
#     elsewhere the creator writes, releases and then readies them, its
#     release's message to the home (EXCL·PURGE's EXCL_RELEASE) parked
#     beside them, and they read the creator's pattern.  Every cell, and the
#     ThreadSanitizer twins.
#   home_destroy_before_create: an EDT on rank 0 that holds nothing of the
#     block destroys it; the round begins and ends once on the installed
#     block, and the name is handed back (no NAMES-INFO line).  Every cell.
# Every end follows every EDT's completion.
if(ARTS_DEBUG_INJECTION AND ARTS_DEBUG_LANDING_BALANCE AND
   NOT ARTS_DEBUG_SANITIZER STREQUAL "ADDRESS")
    set(_hp_bound 20000)
    set(_hp_timeout 90)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_hp_bound 50000)
        set(_hp_timeout 300)
    endif()
    if((ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV" OR
        ARTS_VALIDITY STREQUAL "EXCL") AND ARTS_READ_SOURCE STREQUAL "OWNER")
        set(_hp_owner TRUE)
    else()
        set(_hp_owner FALSE)
    endif()
    set(_hp_skip "teardown skipped")
    set(_hp_held "ARTS_DB_CREATE_HOLD freed")

    add_arts_test(db_early_message_parks)
    set(_hp_modes "destroy|2n_8w_2p")
    if(NOT ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        list(APPEND _hp_modes "read|4n_4w_1p" "write|4n_4w_1p")
        if(_hp_owner OR (ARTS_VALIDITY STREQUAL "EXCL" AND
                         ARTS_RETENTION STREQUAL "PURGE"))
            list(APPEND _hp_modes "read_after_release|4n_4w_1p")
        endif()
    endif()
    if(NOT _hp_owner)
        list(APPEND _hp_modes "release_leg|2n_8w_2p")
    endif()
    if(NOT ARTS_USE_CXL)
        list(APPEND _hp_modes "destroy_refill|2n_8w_2p")
    endif()
    foreach(_row IN LISTS _hp_modes)
        string(REPLACE "|" ";" _parts "${_row}")
        list(GET _parts 0 _m)
        list(GET _parts 1 _v)
        arts_test_cfg(_cfg ${_v})
        set(_fail "FAIL:" "QUIESCENCE-DEBUG:" "${_hp_skip}" "${_hp_held}")
        if(_m MATCHES "^destroy")
            list(APPEND _fail "NAMES-INFO")
        endif()
        arts_add_multinode_test(db_early_message_parks_${_m}_${_v}
            COMMAND db_early_message_parks ${_m} ${_hp_bound})
        arts_test_properties(db_early_message_parks_${_m}_${_v} PROPERTIES
            LABELS "multinode" TIMEOUT ${_hp_timeout}
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_DB_CREATE_HOLD=1"
            PASS_REGULAR_EXPRESSION "PASS: db_early_message_parks ${_m}:"
            FAIL_REGULAR_EXPRESSION "${_fail}")
    endforeach()

    add_arts_test(home_acquire_before_create)
    arts_test_cfg(_cfg 2n_8w_2p)
    arts_add_multinode_test(home_acquire_before_create_2n_8w_2p
        COMMAND home_acquire_before_create ${_hp_bound})
    arts_test_properties(home_acquire_before_create_2n_8w_2p PROPERTIES
        LABELS "multinode" TIMEOUT ${_hp_timeout}
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_DB_CREATE_HOLD=1"
        PASS_REGULAR_EXPRESSION "PASS: home_acquire_before_create:"
        FAIL_REGULAR_EXPRESSION
            "FAIL:;QUIESCENCE-DEBUG:;${_hp_skip};${_hp_held}")
    # The same with the block given to the acquirers' creations.
    if(ARTS_TEST_REFERENCE_TREE)
        arts_add_multinode_test(home_acquire_before_create_given_2n_8w_2p
            COMMAND home_acquire_before_create ${_hp_bound} given)
        arts_test_properties(home_acquire_before_create_given_2n_8w_2p
            PROPERTIES
            LABELS "multinode" TIMEOUT ${_hp_timeout}
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_DB_CREATE_HOLD=1"
            PASS_REGULAR_EXPRESSION "PASS: home_acquire_before_create:"
            FAIL_REGULAR_EXPRESSION
                "FAIL:;QUIESCENCE-DEBUG:;${_hp_skip};${_hp_held}")
    endif()

    if(NOT ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        add_arts_test(home_destroy_before_create)
        foreach(_v 2n_9w_1p 2n_8w_2p)
            arts_test_cfg(_cfg ${_v})
            arts_add_multinode_test(home_destroy_before_create_${_v}
                COMMAND home_destroy_before_create ${_hp_bound})
            arts_test_properties(home_destroy_before_create_${_v} PROPERTIES
                LABELS "multinode" TIMEOUT ${_hp_timeout}
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_DB_CREATE_HOLD=1"
                PASS_REGULAR_EXPRESSION "PASS: home_destroy_before_create:"
                FAIL_REGULAR_EXPRESSION
                    "FAIL:;QUIESCENCE-DEBUG:;NAMES-INFO;${_hp_skip};${_hp_held}")
        endforeach()
    endif()
    unset(_hp_bound)
    unset(_hp_timeout)
    unset(_hp_owner)
    unset(_hp_skip)
    unset(_hp_held)
    unset(_hp_modes)
endif()

# db_destroy_during_install: on two ranks rank 1 creates blocks homed on rank
# 0, each destroyed at once after its create, whichever of the create's
# arrival and the destroy the home's two progress threads dispatch first:
# three of the 4 GiB class taking no hold (a name handed back reaches the
# home's allocator at the round's end itself) and four small ones it writes,
# releases and destroys.  Where the home answers an acquiring create with the
# creator's first credit (VAL and INV under HOME, FLUSH, EXCL·PURGE in rank
# memory) those answers are held at the home (ARTS_DB_CREATE_RETURN_HOLD=1)
# until an EDT there counted one held per small create and every destroy's
# round begun and ended (the landing count), and the hold is then opened onto
# creator descriptors the notices retired; elsewhere the EDT counts the
# arrivals that finished their install (arts_db_create_arrival_hook).  Rank
# 1 then ends its one descriptor of each small block (the descriptor
# quarantine).  No run ends, and the name quarantine's teardown prints no
# NAMES-INFO line: every name was handed back.  The _fuzz variant runs the
# same under the scheduler's fuzz points (ARTS_SCHED_FUZZ=25), two of which
# sit between the install's CAS and its home store and before the arrival's
# install: a soak of the block installed and not yet live.  Every cell but
# the CXL trees, whose creator mints a slot of the block's size, and the
# ThreadSanitizer twins.
if(ARTS_DEBUG_INJECTION AND ARTS_DEBUG_LANDING_BALANCE AND
   ARTS_DEBUG_DB_QUARANTINE AND NOT ARTS_USE_CXL AND
   NOT ARTS_DEBUG_SANITIZER STREQUAL "ADDRESS")
    add_arts_test(db_destroy_during_install)
    set(_ddi_bound 20000)
    set(_ddi_timeout 90)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_ddi_bound 50000)
        set(_ddi_timeout 300)
    endif()
    arts_test_cfg(_cfg 2n_8w_2p)
    set(_ddi_env "ARTS_CONFIG=${_cfg}")
    if((NOT ARTS_VALIDITY STREQUAL "EXCL" AND NOT ARTS_VALIDITY STREQUAL "FLUSH" AND
        ARTS_READ_SOURCE STREQUAL "HOME") OR ARTS_VALIDITY STREQUAL "FLUSH" OR
       (ARTS_VALIDITY STREQUAL "EXCL" AND ARTS_RETENTION STREQUAL "PURGE"))
        list(APPEND _ddi_env "ARTS_DB_CREATE_RETURN_HOLD=1")
    endif()
    arts_add_multinode_test(db_destroy_during_install_2n_8w_2p
        COMMAND db_destroy_during_install ${_ddi_bound})
    arts_test_properties(db_destroy_during_install_2n_8w_2p PROPERTIES
        LABELS "multinode" TIMEOUT ${_ddi_timeout}
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "${_ddi_env}"
        PASS_REGULAR_EXPRESSION "PASS: db_destroy_during_install:"
        FAIL_REGULAR_EXPRESSION
            "FAIL:;QUIESCENCE-DEBUG:;NAMES-INFO;teardown skipped;ARTS_DB_CREATE_RETURN_HOLD freed")
    math(EXPR _ddi_fuzz_timeout "${_ddi_timeout} * 2")
    arts_add_multinode_test(db_destroy_during_install_2n_8w_2p_fuzz
        COMMAND db_destroy_during_install ${_ddi_bound})
    arts_test_properties(db_destroy_during_install_2n_8w_2p_fuzz PROPERTIES
        LABELS "multinode" TIMEOUT ${_ddi_fuzz_timeout}
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "${_ddi_env};ARTS_SCHED_FUZZ=25"
        PASS_REGULAR_EXPRESSION "PASS: db_destroy_during_install:"
        FAIL_REGULAR_EXPRESSION
            "FAIL:;QUIESCENCE-DEBUG:;NAMES-INFO;teardown skipped;ARTS_DB_CREATE_RETURN_HOLD freed")
    unset(_ddi_fuzz_timeout)
    unset(_ddi_bound)
    unset(_ddi_timeout)
    unset(_ddi_env)
endif()

# db_read_in_destroy_window: a covered read request (its reader served by its
# rank's write permission while the request is held by ARTS_REQUEST_DELAY_MS,
# the request left out with nobody on it) is still out when the program,
# legally, destroys its block; the destroy's notice defers the rank's answer
# to it, and the request leaves only once an EDT on the home saw the home in
# the state the mode names.  window: the home retired, kept in its route slot
# under its window tag until its round ends (EXCL: at the step that finds its
# home word with no count); the request finds it and is answered GONE, which
# closes it and sends the deferred answer, and the round ends and the slot
# empties; every VAL, INV and EXCL cell, the CXL trees included, and the
# ThreadSanitizer twins.  mark (EXCL·RETAIN, four ranks): a third rank's
# retained read grant, cancelled by its notice and its answer held
# (ARTS_CACHE_DESTROY_ACK_HOLD=1), keeps the marked home live in its slot, and
# the request, reaching it at the mark, is answered GONE there; the answer
# holds are then opened and the round ends.  The request hold needs the
# injection hooks, so no Release tree; the end follows every EDT's
# completion.
if((ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV" OR
    ARTS_VALIDITY STREQUAL "EXCL") AND ARTS_DEBUG_INJECTION AND
   ARTS_DEBUG_LANDING_BALANCE AND NOT ARTS_DEBUG_SANITIZER STREQUAL "ADDRESS")
    add_arts_test(db_read_in_destroy_window)
    set(_rw_bound 20000)
    set(_rw_timeout 90)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_rw_bound 50000)
        set(_rw_timeout 300)
    endif()
    set(_rw_fail "FAIL:" "QUIESCENCE-DEBUG:" "found no block"
        "TEARDOWN-INFO: [0-9]+ destroy answer" "teardown skipped")
    set(_rw_runs "window|2n_9w_1p" "window|2n_8w_2p")
    if(ARTS_VALIDITY STREQUAL "EXCL" AND ARTS_RETENTION STREQUAL "RETAIN" AND
       NOT ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        list(APPEND _rw_runs "mark|4n_4w_1p")
    endif()
    foreach(_row IN LISTS _rw_runs)
        string(REPLACE "|" ";" _parts "${_row}")
        list(GET _parts 0 _m)
        list(GET _parts 1 _v)
        arts_test_cfg(_cfg ${_v})
        set(_env "ARTS_CONFIG=${_cfg}" "ARTS_REQUEST_DELAY_MS=60000:drain")
        if(_m STREQUAL "mark")
            list(APPEND _env "ARTS_CACHE_DESTROY_ACK_HOLD=1")
        endif()
        arts_add_multinode_test(db_read_in_destroy_window_${_m}_${_v}
            COMMAND db_read_in_destroy_window ${_m} ${_rw_bound})
        arts_test_properties(db_read_in_destroy_window_${_m}_${_v} PROPERTIES
            LABELS "multinode" TIMEOUT ${_rw_timeout}
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "${_env}"
            PASS_REGULAR_EXPRESSION "PASS: db_read_in_destroy_window ${_m}:"
            FAIL_REGULAR_EXPRESSION "${_rw_fail}")
    endforeach()
    unset(_rw_bound)
    unset(_rw_timeout)
    unset(_rw_fail)
    unset(_rw_runs)
endif()

# db_message_after_round_parks: a message for a data block whose destroy
# round has ended, which only a program outside the destroy contract sends,
# waits at the block's home parked on its name, as a message that precedes its
# block's create does: the run does not end.  Rank 0 creates and destroys a
# block homed there and waits for the round's end (the landing count); then
# rank 1, which never touched it, sends what the mode names, and an EDT on rank
# 0 reads the nodes parked on the name (arts_ooo_debug_parked), failing the run
# on a node beyond the mode's or at its bound.  parks: a write request and a
# second destroy, one each; nothing creates in the class afterwards, so
# nothing drains them, the run then ends, and rank 0's teardown counts them
# among the work the end left undone (its QUIESCENCE-DEBUG line, ooo=2), which
# is the pass line beside the program's own (the end overtakes rank 1's
# writer, so the walk's count line is legal and only a violation fails).
# home: the same on the block's home rank, an acquire and a second destroy by
# an EDT that holds nothing of the block (ooo=2, the acquiring EDT admitted).
# d2:
# the block of the 4 GiB class, whose names no thread keeps in a magazine or a
# ring, and rank 1's second destroy parked; the home's next create of the
# class is issued that name, and the Debug fresh path's check ends the run
# naming the program's error (STATUS 1); a create that returns fails it.  The
# shared resolve and engine entry is the same on every cell: the reference
# tree.
if(ARTS_TEST_REFERENCE_TREE AND ARTS_DEBUG_INJECTION AND
   ARTS_DEBUG_LANDING_BALANCE AND ARTS_DEBUG_TEARDOWN AND
   ARTS_LOG_LEVEL GREATER_EQUAL 3 AND CMAKE_BUILD_TYPE STREQUAL "Debug" AND
   ARTS_DEBUG_SANITIZER STREQUAL "OFF")
    add_arts_test(db_message_after_round_parks)
    foreach(_m parks home)
        if(_m STREQUAL "home")
            set(_ar_admitted 1)
        else()
            set(_ar_admitted 0)
        endif()
        set(_ar_parked "\\[0:[0-9]+\\] [^\n]*QUIESCENCE-DEBUG: 0 violation\\(s\\) \\(shutdown left undone: queued_edts=0 ooo=2 admitted_edts=${_ar_admitted} queued_ops=0\\)")
        set(_ar_pass "PASS: db_message_after_round_parks ${_m}:")
        foreach(_v 2n_9w_1p 2n_8w_2p)
            arts_test_cfg(_cfg ${_v})
            arts_add_multinode_test(db_message_after_round_parks_${_m}_${_v}
                COMMAND db_message_after_round_parks ${_m} 20000)
            arts_test_properties(db_message_after_round_parks_${_m}_${_v}
                PROPERTIES
                LABELS "multinode" TIMEOUT 60
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "ARTS_CONFIG=${_cfg}"
                PASS_REGULAR_EXPRESSION
                    "(${_ar_pass}.*${_ar_parked}|${_ar_parked}.*${_ar_pass})"
                FAIL_REGULAR_EXPRESSION
                    "FAIL:;QUIESCENCE-DEBUG: ([1-9]|[^0-9 ]);teardown skipped")
        endforeach()
    endforeach()
    arts_test_cfg(_cfg 2n_9w_1p)
    arts_add_multinode_test(db_message_after_round_parks_d2_2n_9w_1p STATUS 1
        COMMAND db_message_after_round_parks d2 20000)
    arts_test_properties(db_message_after_round_parks_d2_2n_9w_1p PROPERTIES
        LABELS "multinode" TIMEOUT 60
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg}"
        PASS_REGULAR_EXPRESSION
            "data block [0-9]+: created on its home while a message for an earlier block of its name waits there"
        FAIL_REGULAR_EXPRESSION "FAIL:")
    unset(_ar_admitted)
    unset(_ar_parked)
    unset(_ar_pass)
endif()

# db_message_at_mark: under EXCL·RETAIN a block's destroy marks its home's
# word and the home stays installed while a count is left on it: here rank
# 1's read grant, which its notice cancels and whose answer every rank holds
# (ARTS_CACHE_DESTROY_ACK_HOLD=1).  A second destroy that reaches the marked
# home ends the run at its round's begin, and a write request that reaches it,
# an acquire issued after the destroy, ends the run at the home, each with
# status 1 and its line naming the block; a miss of either at a retired home
# would mean the mark was not held, which fails it.  The end is the error's,
# not a shutdown, so the fail list holds no teardown skip.  Two ranks, both
# variants; the hold needs the injection hooks.
if(ARTS_VALIDITY STREQUAL "EXCL" AND ARTS_RETENTION STREQUAL "RETAIN" AND
   ARTS_DEBUG_INJECTION)
    add_arts_test(db_message_at_mark)
    foreach(_s destroy_twice write_at_mark)
        if(_s STREQUAL "destroy_twice")
            set(_pass "data block [0-9]+: a second destroy of the block, on rank 0")
        else()
            set(_pass "lock: data block [0-9]+: a write request from rank 0 reached its home after the block's destroy")
        endif()
        foreach(_v 2n_9w_1p 2n_8w_2p)
            arts_test_cfg(_cfg ${_v})
            arts_add_multinode_test(db_message_at_mark_${_s}_${_v} STATUS 1
                                    COMMAND db_message_at_mark ${_s})
            arts_test_properties(db_message_at_mark_${_s}_${_v} PROPERTIES
                LABELS "multinode"
                TIMEOUT 60
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_CACHE_DESTROY_ACK_HOLD=1"
                PASS_REGULAR_EXPRESSION "${_pass}"
                FAIL_REGULAR_EXPRESSION "FAIL:;found no block")
        endforeach()
    endforeach()
    unset(_pass)
endif()

# db_destroy_gpu_kind_remote: a GPU-kind block is destroyed by a task on a rank
# other than its home, and the home polls until the block is no longer
# installed.  A GPU kind's destroy retires its descriptor whatever the cell, so
# the reference tree runs it; both two-rank variants, since the poll makes the
# verdict independent of the order the home dispatches the messages in.  With
# the name quarantine the home also checks that no GPU kind's name is handed
# back.
if(ARTS_TEST_REFERENCE_TREE)
    add_arts_test(db_destroy_gpu_kind_remote)
    register_multinode_test(db_destroy_gpu_kind_remote TIMEOUT 60
                            VARIANTS 2n_9w_1p 2n_8w_2p)
    foreach(_v 2n_9w_1p 2n_8w_2p)
        arts_test_properties(db_destroy_gpu_kind_remote_${_v} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: db_destroy_gpu_kind_remote"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
endif()

# Destroys with a message still in flight: each program destroys blocks while
# something about them can still reach or run at the home after the destroy
# was legally issued.  A variant that sets an injection hook
# (ARTS_SCHED_FUZZ widens the decision windows) registers only where the hooks
# are compiled.
# Each name_<variant> runs PROGRAM with ARGS on that variant's cfg, the HOOK
# variable added to its environment.
function(arts_destroy_inflight_test name program)
    cmake_parse_arguments(ARG "" "TIMEOUT;PASS;HOOK" "ARGS;VARIANTS" ${ARGN})
    if(ARG_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "arts_destroy_inflight_test(${name}): unexpected "
                "arguments '${ARG_UNPARSED_ARGUMENTS}'")
    endif()
    if(NOT ARG_VARIANTS)
        set(ARG_VARIANTS ${ARTS_TEST_MULTINODE_VARIANTS})
    endif()
    if(NOT ARG_TIMEOUT)
        set(ARG_TIMEOUT 120)
    endif()
    foreach(_v IN LISTS ARG_VARIANTS)
        arts_test_cfg(_cfg ${_v})
        set(_env "ARTS_CONFIG=${_cfg}")
        if(ARG_HOOK)
            list(APPEND _env "${ARG_HOOK}")
        endif()
        arts_add_multinode_test(${name}_${_v} COMMAND ${program} ${ARG_ARGS})
        arts_test_properties(${name}_${_v} PROPERTIES
            LABELS "multinode;coherence_stress"
            TIMEOUT ${ARG_TIMEOUT}
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "${_env}"
            PASS_REGULAR_EXPRESSION "${ARG_PASS}"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
endfunction()

# The miss mode stays out of the EXCL·RETAIN tree: there a rank's own retire
# of its descriptor cancels no read grant it retains, so its notice, finding
# the slot empty, reports none, the home's r keeps that grant's unit and the
# home never settles.
if(ARTS_TEST_REFERENCE_TREE AND ARTS_DEBUG_LANDING_BALANCE)
    arts_destroy_inflight_test(db_destroy_reaches_cachers_miss
                               db_destroy_reaches_cachers ARGS miss
                               VARIANTS 2n_9w_1p 2n_8w_2p TIMEOUT 90
                               PASS "PASS: db_destroy_reaches_cachers miss 8 rounds x 24 blocks")
endif()

# db_first_touch_settles: its writers of the first touching rank share that
# rank's turn unordered, which CDAG excludes, so the FLUSH tree does not
# register it.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
    # A request nobody answers stops the dataflow before any destroy, and the
    # run ends at the test's TIMEOUT.  After its last destroy it waits for
    # every block it homed or cached to be uninstalled, where the build
    # counts rendezvous landings for every landing to end, and under the
    # quarantine for each rank to have ended exactly one descriptor per block
    # it homed or cached: a home or a cache still installed or not ended, or
    # a landing still out, fails the run.
    add_arts_test(db_first_touch_settles)
    arts_destroy_inflight_test(db_first_touch_settles_writers db_first_touch_settles
                               ARGS 0 6 VARIANTS 2n_9w_1p 2n_8w_2p
                               PASS "PASS: db_first_touch_settles 32 blocks")
    arts_destroy_inflight_test(db_first_touch_settles_mixed db_first_touch_settles
                               ARGS 3 3 VARIANTS 2n_9w_1p 2n_8w_2p
                               PASS "PASS: db_first_touch_settles 32 blocks")
    if(ARTS_DEBUG_INJECTION)
        arts_destroy_inflight_test(db_first_touch_settles_writers_fuzz
                                   db_first_touch_settles ARGS 0 6
                                   VARIANTS 2n_9w_1p 2n_8w_2p HOOK "ARTS_SCHED_FUZZ=40"
                                   PASS "PASS: db_first_touch_settles 32 blocks")
        arts_destroy_inflight_test(db_first_touch_settles_mixed_fuzz
                                   db_first_touch_settles ARGS 3 3
                                   VARIANTS 2n_9w_1p 2n_8w_2p HOOK "ARTS_SCHED_FUZZ=40"
                                   PASS "PASS: db_first_touch_settles 32 blocks")
    endif()
endif()

# grant_home_reclaim_destroy: the home takes a block's write right back from
# the rank that wrote it last, and the writer it serves destroys the block in
# its own body.  Every cell brings the right home its own way, with the home
# still running on the block after it woke that writer: a revoking home
# (RETAIN) installs the holder's ship and runs its own CONFIRM inline, and
# under OWNER the CONFIRM_ACK that wakes the writer as well; a PURGE home
# serves its own request from its queue and walks on; the exclusion arm's
# grant comes back to its home; FLUSH fetches and writes back.  The program's
# write acquisitions of a block are ordered by happens-before, so it is
# CDAG-valid and FLUSH runs it too.  With the hook, the decision windows
# widen.
add_arts_test(grant_home_reclaim_destroy)
arts_destroy_inflight_test(grant_home_reclaim_destroy grant_home_reclaim_destroy
                           VARIANTS 2n_9w_1p 2n_8w_2p
                           PASS "PASS: grant_home_reclaim_destroy 8 rounds x 32 blocks")
if(ARTS_DEBUG_INJECTION)
    arts_destroy_inflight_test(grant_home_reclaim_destroy_fuzz grant_home_reclaim_destroy
                               VARIANTS 2n_9w_1p 2n_8w_2p HOOK "ARTS_SCHED_FUZZ=25"
                               PASS "PASS: grant_home_reclaim_destroy 8 rounds x 32 blocks")
endif()

# guid_reserve_refused: a GUID is reserved, and a range is read, for EDTs and
# events only. Every entry refuses every value it cannot take (a data-block
# kind, ARTS_GUID_RESERVED and a value that is no kind at the reserve entries;
# a data block's name and NULL_GUID as the range at the index entries), the run
# ends with the refusal's message and status 1, and a call let through prints a
# FAIL line and ends 0.
if(ARTS_TEST_REFERENCE_TREE)
    add_arts_test(guid_reserve_refused)
    arts_test_cfg(_cfg 1n_20w)
    set(_refused
        "db_one|arts_guid_reserve: kind 1 cannot be reserved: only EDT and event GUIDs are, and a data block's GUID is issued by its create"
        "reserved_one|arts_guid_reserve: kind 0 cannot be reserved: only EDT and event GUIDs are, and a data block's GUID is issued by its create"
        "nokind_one|arts_guid_reserve: kind 4 cannot be reserved: only EDT and event GUIDs are, and a data block's GUID is issued by its create"
        "db_range|arts_guid_reserve_range: kind 1 cannot be reserved: only EDT and event GUIDs are, and a data block's GUID is issued by its create"
        "reserved_range|arts_guid_reserve_range: kind 0 cannot be reserved: only EDT and event GUIDs are, and a data block's GUID is issued by its create"
        "nokind_range|arts_guid_reserve_range: kind 4 cannot be reserved: only EDT and event GUIDs are, and a data block's GUID is issued by its create"
        "db_index|arts_guid_from_index: GUID [0-9]+ is no range of EDTs or events"
        "null_index|arts_guid_from_index: GUID 0 is no range of EDTs or events"
        "db_index_from|arts_guid_index_from: GUID [0-9]+ is no range of EDTs or events"
        "null_index_from|arts_guid_index_from: GUID 0 is no range of EDTs or events")
    foreach(_row IN LISTS _refused)
        string(REPLACE "|" ";" _parts "${_row}")
        list(GET _parts 0 _case)
        list(GET _parts 1 _pass)
        arts_add_test(guid_reserve_refused_${_case} STATUS 1
                      COMMAND guid_reserve_refused ${_case})
        set_tests_properties(guid_reserve_refused_${_case} PROPERTIES
            LABELS "single_node"
            TIMEOUT 30
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION "${_pass}"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
    unset(_refused)
endif()

# guid_names_no_rank: a satisfy of an event or of an EDT's slot whose word names
# a home that is no rank of the run ends the run there, naming the rank, instead
# of dropping the message something waits for.
if(ARTS_TEST_REFERENCE_TREE)
    add_arts_test(guid_names_no_rank)
    arts_test_cfg(_cfg 1n_20w)
    foreach(_case event edt)
        arts_add_test(guid_names_no_rank_${_case} STATUS 1
                      COMMAND guid_names_no_rank ${_case})
        set_tests_properties(guid_names_no_rank_${_case} PROPERTIES
            LABELS "single_node"
            TIMEOUT 30
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION
            "ERROR\\] Cannot send to rank 50 \\(self=0, total=1\\)"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
endif()

# create_guid_kind_refused: an event or an EDT is created under a caller-given
# GUID of its own kind only.  An event created under an EDT GUID and an EDT
# created under an event GUID each end the run with the refusal's message and
# status 1, and a create let through prints a FAIL line and ends 0.
if(ARTS_TEST_REFERENCE_TREE)
    add_arts_test(create_guid_kind_refused)
    arts_test_cfg(_cfg 1n_20w)
    set(_refused
        "event_under_edt|arts_event_create: GUID [0-9]+ cannot name an event: its kind is 3, and an event is created under an event GUID or NULL_GUID"
        "edt_under_event|arts_edt_create: GUID [0-9]+ cannot name an EDT: its kind is 2, and an EDT is created under an EDT GUID or NULL_GUID")
    foreach(_row IN LISTS _refused)
        string(REPLACE "|" ";" _parts "${_row}")
        list(GET _parts 0 _case)
        list(GET _parts 1 _pass)
        arts_add_test(create_guid_kind_refused_${_case} STATUS 1
                      COMMAND create_guid_kind_refused ${_case})
        set_tests_properties(create_guid_kind_refused_${_case} PROPERTIES
            LABELS "single_node"
            TIMEOUT 30
            RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg}"
            PASS_REGULAR_EXPRESSION "${_pass}"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
    unset(_refused)
endif()

# quiescent_shutdown_no_residue: a shutdown that leaves no work undone -- every
# EDT touching a block inside a group the shutting-down EDT is gated on or
# completed before the first round starts, and that EDT holding nothing --
# must leave the teardown walk silent, so any QUIESCENCE-DEBUG marker fails
# it.  The shapes are the ones whose interrupted forms leave residue: on one
# rank, home-local write turns and write holders sharing a turn; with peers,
# every rank writes both counters, so each is written off its home (a release
# off the home waits for it where the arm publishes, requesters park, the home
# runs hand-overs), plus a remote write first touch.  Its writers are
# unordered, which CDAG does not admit, so every other arm runs it, wherever
# the walk can print.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH" AND ARTS_LOG_LEVEL GREATER_EQUAL 3)
register_single_node_test(quiescent_shutdown_no_residue TIMEOUT 60)
register_multinode_test(quiescent_shutdown_no_residue TIMEOUT 120)
foreach(_t quiescent_shutdown_no_residue quiescent_shutdown_no_residue_2n_9w_1p
        quiescent_shutdown_no_residue_4n_4w_1p
        quiescent_shutdown_no_residue_2n_8w_2p)
    # The quiescence walk only prints, so its markers are matched; a check's
    # FAIL: line is matched as a second channel beside the exit status.
    arts_test_properties(${_t} PROPERTIES
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()
endif()

# quiescence_walk_excludes_caller: an EDT that calls arts_shutdown never
# returns, so it never finishes and never releases what it holds; the walk
# exempts it and its blocks, names them in one CALLER-INFO line, and finds
# the shutdown quiescent.  main_edt holding the block it created; two EDTs
# each holding a block through a write dependence (the second enters after
# the first took the end and parks); and an EDT that released one of its two
# blocks in its body, whose released block is not exempt.  Each arm judges
# its own rows of the exempt blocks, so every tree that compiles the walk
# runs it.
if(ARTS_DEBUG_TEARDOWN AND ARTS_LOG_LEVEL GREATER_EQUAL 3)
    add_arts_test(quiescence_walk_excludes_caller)
    register_single_node_test(quiescence_walk_excludes_caller TIMEOUT 30)
    arts_test_cfg(_cfg 1n_20w)
    arts_add_test(quiescence_walk_excludes_caller_two
                  COMMAND quiescence_walk_excludes_caller two)
    set_tests_properties(quiescence_walk_excludes_caller_two PROPERTIES
        LABELS "single_node" TIMEOUT 30 RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg}")
    arts_add_test(quiescence_walk_excludes_caller_released
                  COMMAND quiescence_walk_excludes_caller released)
    set_tests_properties(quiescence_walk_excludes_caller_released PROPERTIES
        LABELS "single_node" TIMEOUT 30 RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg}")
    foreach(_case "quiescence_walk_excludes_caller;1"
                  "quiescence_walk_excludes_caller_two;2"
                  "quiescence_walk_excludes_caller_released;1")
        list(GET _case 0 _t)
        list(GET _case 1 _n)
        set_tests_properties(${_t} PROPERTIES
            PASS_REGULAR_EXPRESSION
            "CALLER-INFO: ${_n} block\\(s\\) held by the shutdown's caller"
            FAIL_REGULAR_EXPRESSION "FAIL;QUIESCENCE-DEBUG:")
    endforeach()
endif()

# quiescence_walk_counts_abandoned: the one worker's deque still holds the EDTs
# its main_edt made when that EDT ends the run, so the walk finds the shutdown
# non-quiescent and names how many it left there; so do that worker's deque and
# its queue of EDTs that named it, together.  What either holds at the stop
# reaches the walk the same way in every cell.
if(ARTS_TEST_REFERENCE_TREE AND ARTS_DEBUG_TEARDOWN AND
   ARTS_LOG_LEVEL GREATER_EQUAL 3)
    add_arts_test(quiescence_walk_counts_abandoned)
    arts_test_cfg(_cfg 1n_20w)
    arts_add_test(quiescence_walk_counts_abandoned
                  COMMAND quiescence_walk_counts_abandoned)
    arts_add_test(quiescence_walk_counts_abandoned_named
                  COMMAND quiescence_walk_counts_abandoned named)
    set_tests_properties(quiescence_walk_counts_abandoned
                         quiescence_walk_counts_abandoned_named PROPERTIES
        LABELS "single_node" TIMEOUT 30 RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};worker_threads=1"
        PASS_REGULAR_EXPRESSION
        "QUIESCENCE-DEBUG: 0 violation\\(s\\) \\(shutdown left undone: queued_edts=64 ooo=0 "
        FAIL_REGULAR_EXPRESSION "FAIL;QUIESCENCE-DEBUG: ([1-9]|[^0-9 ])")
endif()

# A quiescent test fails on any marker of the walk, so a teardown that skipped
# the walk must fail it too; a test whose shutdown leaves work undone names the
# defect's skip forms alone, since a thread still running is legal there.  Every
# tree where the teardown runs reads its own registrations.
if(ARTS_DEBUG_TEARDOWN)
    arts_add_test(quiescence_tests_fail_on_skip
        COMMAND ${CMAKE_COMMAND}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_skip_in_fail_lists.cmake
                ${CMAKE_CURRENT_BINARY_DIR}/CTestTestfile.cmake)
    set_tests_properties(quiescence_tests_fail_on_skip PROPERTIES
        LABELS "single_node"
        TIMEOUT 60
        PASS_REGULAR_EXPRESSION "PASS quiescence_tests_fail_on_skip"
        FAIL_REGULAR_EXPRESSION "FAIL quiescence_tests_fail_on_skip")
endif()

# grant_one_request_per_grant: rounds of concurrent write acquisitions of one
# block off its home, the first round starting with no write right there, and
# every round where the rank hands the right back at its idle edge (PURGE).
# Every waiter is served (the count), and where a grant is handed back at
# release (PURGE·HOME) a Debug build asserts that no grant arrives to an
# empty waiting set.  Its writers are unordered, which CDAG does not admit,
# so every other arm runs it.  On the arms that share the grant plane (VAL,
# INV), whose decision points carry the scheduler fuzz, the shape with two
# progress threads also runs under it where the injection hooks are compiled,
# which widens the window between a waiter's park and the grant that takes the
# waiting set.  Where the rank keeps the right it was granted (the VAL and INV
# RETAIN trees) and the tree captures each rank's write requests, every
# variant's record is checked: rank 0 asks never and rank 1 once, a writer
# that parks after a grant took the waiting set being served on its rank by
# the grant it missed.  A PURGE rank hands the right back whenever its count
# reaches zero, mid-round included, so its later writers legally ask again
# and no count is checked there.  The EXCL trees have no such request count.
# The write right leaves rank 0 for rank 1 only, so a third rank adds nothing.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
add_arts_test(grant_one_request_per_grant)
set(_rec "")
arts_counters_captured(_c NUM_GRANT_MIGRATE)
if(_c AND ARTS_VALIDITY MATCHES "^(VAL|INV)$" AND
   ARTS_RETENTION STREQUAL "RETAIN")
    set(_rec RECORDS 2 RECORD_CHECK record_values.cmake
             0:NUM_GRANT_MIGRATE=0 1:NUM_GRANT_MIGRATE=1)
endif()
register_multinode_test(grant_one_request_per_grant TIMEOUT 120
                        VARIANTS 2n_9w_1p 2n_8w_2p ${_rec})
foreach(_v 2n_9w_1p 2n_8w_2p)
    arts_test_properties(grant_one_request_per_grant_${_v} PROPERTIES
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()
if(ARTS_DEBUG_INJECTION AND
   ARTS_VALIDITY MATCHES "^(VAL|INV)$")
    arts_test_cfg(_cfg 2n_8w_2p)
    arts_add_multinode_test(grant_one_request_per_grant_2n_8w_2p_fuzz
                            ${_rec} COMMAND grant_one_request_per_grant)
    arts_test_properties(grant_one_request_per_grant_2n_8w_2p_fuzz PROPERTIES
        LABELS "multinode"
        TIMEOUT 120
        RESOURCE_LOCK "arts_runtime"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_SCHED_FUZZ=25")
endif()
endif()

# grant_late_writer_forced: a writer whose fast path refused before its
# rank's grant arrived is held (arts_db_grant_step_hook) until that grant's
# drain took the stack; it then wins the write axis, finds the grant its rank
# holds and wakes its own waiter in its own frame through the acquire
# engine's same-thread branch, and its walk goes on to its next block.  The
# hook's order of steps is checked on the writing rank, and where the tree
# captures each rank's write requests the record is too: rank 1 asks once,
# rank 0 never, since the holds keep both of rank 1's writers in one tenure.
# The drain is a cell's (RETAIN·HOME's install, RETAIN·OWNER's CONFIRM_ACK,
# PURGE's commit), so every VAL and INV tree with the hook registers it, two
# ranks (one rank homes every block and holds its right from the create, and
# reaches no drain); where the teardown walk prints, its markers fail the run
# too.  Each hold and wait is bounded by GRANT_LATE_WRITER_HOLD_MS, which a
# ThreadSanitizer tree scales with its TIMEOUT.  Its writers take turns on the
# block through flags of their rank, both writes before either writer ends,
# so no write follows a release and no residue entry is needed.
#
# grant_home_accept_forced: the PURGE home's writer, refused while rank 1
# holds the right, is held after its re-test refused (UNSERVED) until rank 1's
# hand-back is accepted (ACCEPTED) and the accepting tail put the home's
# serving baton down; its request, committed on the word the
# acceptance set, runs inline at the home and the tail's front wakes the
# writer's own waiter in its own frame through the same-thread branch, its
# walk going on to its next block.  Both ranks' order of steps is checked, and
# where the tree captures them each rank's write requests: one each.  Only the
# PURGE cells hand the right back, so only their trees with the hook register
# it, two ranks.
if(ARTS_DEBUG_INJECTION AND ARTS_VALIDITY MATCHES "^(VAL|INV)$")
    set(_hk_hold_ms 20000)
    set(_hk_timeout 60)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_hk_hold_ms 60000)
        set(_hk_timeout 300)
    endif()
    set(_hk_fail "FAIL:")
    if(ARTS_DEBUG_TEARDOWN AND ARTS_LOG_LEVEL GREATER_EQUAL 3)
        set(_hk_fail "FAIL:;QUIESCENCE-DEBUG:")
    endif()
    set(_hk_tests grant_late_writer_forced:GRANT_LATE_WRITER_HOLD_MS:2:0:1)
    if(ARTS_RETENTION STREQUAL "PURGE")
        list(APPEND _hk_tests grant_home_accept_forced:GRANT_HOME_ACCEPT_HOLD_MS:1:1:1)
    endif()
    foreach(_hk IN LISTS _hk_tests)
        string(REPLACE ":" ";" _hk "${_hk}")
        list(GET _hk 0 _t)
        list(GET _hk 1 _var)
        list(GET _hk 2 _count)
        list(GET _hk 3 _asks0)
        list(GET _hk 4 _asks1)
        add_arts_test(${_t})
        set(_rec "")
        arts_counters_captured(_c NUM_GRANT_MIGRATE)
        if(_c)
            set(_rec RECORDS 2 RECORD_CHECK record_values.cmake
                     0:NUM_GRANT_MIGRATE=${_asks0} 1:NUM_GRANT_MIGRATE=${_asks1})
        endif()
        register_multinode_test(${_t} TIMEOUT ${_hk_timeout}
                                VARIANTS 2n_9w_1p 2n_8w_2p ${_rec})
        foreach(_v 2n_9w_1p 2n_8w_2p)
            arts_test_cfg(_cfg ${_v})
            arts_test_properties(${_t}_${_v} PROPERTIES
                ENVIRONMENT "ARTS_CONFIG=${_cfg};${_var}=${_hk_hold_ms}"
                PASS_REGULAR_EXPRESSION "PASS: ${_t} count=${_count}"
                FAIL_REGULAR_EXPRESSION "${_hk_fail}")
        endforeach()
    endforeach()
    unset(_hk)
    unset(_hk_tests)
    unset(_hk_hold_ms)
    unset(_hk_timeout)
    unset(_hk_fail)
endif()

# grant_closed_word: a block's grant word closed by hand by the EDT that
# holds it, as an EDT's hold in transit to another rank closes it: the word's
# values (rows), writers that park and ask nobody until it opens
# (closed_parks), one held between its refusal and its give-back while it
# opens (opens_between), the word emptied with two writers parked, whose one
# request the home serves (emptied, two ranks), and the PURGE home's tail held
# before its hold for the home's own request while the word is closed
# (tail_holds, two ranks).  The word, the loop and the drains are the same
# code in every VAL and INV cell but for the retention's edges and the read
# source's install, so every VAL and INV tree with the hooks registers it.
# Each wait is for a step, bounded by GRANT_CLOSED_WORD_HOLD_MS, which a
# ThreadSanitizer tree scales with its TIMEOUT.
if(ARTS_DEBUG_INJECTION AND ARTS_VALIDITY MATCHES "^(VAL|INV)$")
    add_arts_test(grant_closed_word)
    set(_gc_hold_ms 20000)
    set(_gc_timeout 60)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_gc_hold_ms 60000)
        set(_gc_timeout 300)
    endif()
    set(_gc_fail "FAIL:")
    if(ARTS_DEBUG_TEARDOWN AND ARTS_LOG_LEVEL GREATER_EQUAL 3)
        set(_gc_fail "FAIL:;QUIESCENCE-DEBUG:")
    endif()
    set(_gc_modes rows closed_parks opens_between emptied)
    if(ARTS_RETENTION STREQUAL "PURGE")
        list(APPEND _gc_modes tail_holds)
    endif()
    foreach(_m IN LISTS _gc_modes)
        set(_gc_variants 2n_9w_1p 2n_8w_2p)
        if(NOT _m MATCHES "^(emptied|tail_holds)$")
            list(PREPEND _gc_variants 1n_20w)
        endif()
        foreach(_v IN LISTS _gc_variants)
            set(_t grant_closed_word_${_m}_${_v})
            set(_label multinode)
            if(_v STREQUAL "1n_20w")
                set(_label single_node)
                arts_add_test(${_t} COMMAND grant_closed_word ${_m})
            else()
                arts_add_multinode_test(${_t} COMMAND grant_closed_word ${_m})
            endif()
            arts_test_cfg(_cfg ${_v})
            arts_test_properties(${_t} PROPERTIES
                LABELS "${_label}"
                TIMEOUT ${_gc_timeout}
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT
                    "ARTS_CONFIG=${_cfg};GRANT_CLOSED_WORD_HOLD_MS=${_gc_hold_ms}"
                PASS_REGULAR_EXPRESSION "PASS: grant_closed_word ${_m}"
                FAIL_REGULAR_EXPRESSION "${_gc_fail}")
        endforeach()
    endforeach()
    unset(_gc_hold_ms)
    unset(_gc_timeout)
    unset(_gc_fail)
    unset(_gc_modes)
    unset(_gc_variants)
endif()

# grant_order_returns: how the home's order "hand the right on to X" ends
# where the write right left its holder unasked, the move played by hand and
# each order forced by holding a message (arts_dispatch_aside_hook) or a thread
# at a grant step: an order that finds no right goes back and is kept or sent
# on by the tenure's number, one that names its own holder ends as a turn over
# (the modes: the head of the source).  RETAIN's cells of VAL and INV, whose
# homes give orders, with the hooks; the modes whose giver, taker and waiting
# writer can be three ranks run on four too.
if(ARTS_DEBUG_INJECTION AND ARTS_VALIDITY MATCHES "^(VAL|INV)$" AND
   ARTS_RETENTION STREQUAL "RETAIN")
    add_arts_test(grant_order_returns)
    set(_go_hold_ms 20000)
    set(_go_timeout 60)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_go_hold_ms 60000)
        set(_go_timeout 300)
    endif()
    set(_go_fail "FAIL:")
    if(ARTS_DEBUG_TEARDOWN AND ARTS_LOG_LEVEL GREATER_EQUAL 3)
        set(_go_fail "FAIL:;QUIESCENCE-DEBUG:")
    endif()
    foreach(_m refused later_order_at_once split_store there_and_back
               yours_open yours_closed turn_over_trails asked_as_it_came)
        set(_go_variants 2n_8w_2p)
        if(_m MATCHES "^(refused|there_and_back|yours_open)$")
            list(APPEND _go_variants 4n_4w_1p)
        endif()
        foreach(_v IN LISTS _go_variants)
            set(_t grant_order_returns_${_m}_${_v})
            arts_add_multinode_test(${_t} COMMAND grant_order_returns ${_m})
            arts_test_cfg(_cfg ${_v})
            arts_test_properties(${_t} PROPERTIES
                LABELS "multinode"
                TIMEOUT ${_go_timeout}
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT
                    "ARTS_CONFIG=${_cfg};GRANT_ORDER_HOLD_MS=${_go_hold_ms}"
                PASS_REGULAR_EXPRESSION "PASS: grant_order_returns ${_m}"
                FAIL_REGULAR_EXPRESSION "${_go_fail}")
        endforeach()
    endforeach()
    unset(_go_hold_ms)
    unset(_go_timeout)
    unset(_go_fail)
    unset(_go_variants)
endif()

# coherence_multi_writer_dist: write turns on many blocks from every rank at
# once, half the blocks homed off rank 0 and half on every rank, and an exact
# count per block read on rank 0.  At >=3 ranks a block homed on a non-zero
# rank has two distinct remote writer ranks; the two progress threads reorder
# one peer's hand-over messages.  Its writers are unordered, which CDAG does
# not admit.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
register_multinode_test(coherence_multi_writer_dist TIMEOUT 120)
foreach(_v 2n_9w_1p 4n_4w_1p 2n_8w_2p)
    arts_test_properties(coherence_multi_writer_dist_${_v} APPEND PROPERTIES
        LABELS "coherence_stress")
    arts_test_properties(coherence_multi_writer_dist_${_v} PROPERTIES
        FAIL_REGULAR_EXPRESSION "FAIL"
        PASS_REGULAR_EXPRESSION "PASS: coherence_multi_writer_dist")
endforeach()
endif()

# coherence_writer_ro_overlap: cross-rank write windows OVERLAPPED by
# concurrent RO readers on other ranks — the one regime the rest of the suite
# leaves uncovered (coherence_multi_writer_dist is RW-only across ranks; the
# large-payload and rwro_phase tests phase-separate writers from readers).  Runs
# of same-rank RW EDTs hold a write window open across several releases while readers
# stream in; the run boundaries migrate the write window so redirects race live
# hand-offs.  An ordinary OCR program: the header has a single event-ordered
# writer that every acquire must observe verbatim, and a round's writers all
# stamp the churn region with the same byte, so the only legal observations are
# this round's and the previous round's stamps.  A round's writers are
# unordered, which CDAG does not admit, so every other arm runs it.
# Single-node registration covers the all-local paths; the
# multinode variants carry the cross-rank ones.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
register_single_node_test(coherence_writer_ro_overlap TIMEOUT 120)
register_multinode_test(coherence_writer_ro_overlap TIMEOUT 180)
# Under ThreadSanitizer a multinode run's time goes to the reports its racing
# words raise against the provider's copies, each built and then suppressed,
# not to the protocol, so a THREAD tree budgets for that cost; the other trees
# keep the budget that detects a hang.
if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
    foreach(_v IN LISTS ARTS_TEST_MULTINODE_VARIANTS)
        arts_test_properties(coherence_writer_ro_overlap_${_v} PROPERTIES
            TIMEOUT 480)
    endforeach()
endif()
set(_writer_ro_cases
    coherence_writer_ro_overlap
    coherence_writer_ro_overlap_2n_9w_1p
    coherence_writer_ro_overlap_4n_4w_1p
    coherence_writer_ro_overlap_2n_8w_2p)
# Over shared memory, with two progress threads a rank.  A THREAD tree's
# suppressions for this program name tcp's copy routines, so none runs it.
if(ARTS_TEST_REFERENCE_TREE AND NOT ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
    arts_test_cfg(_cfg 2n_8w_2p)
    arts_add_multinode_test(coherence_writer_ro_overlap_shm_2n_8w_2p
                            COMMAND coherence_writer_ro_overlap)
    arts_test_properties(coherence_writer_ro_overlap_shm_2n_8w_2p PROPERTIES
        LABELS "multinode" TIMEOUT 180 RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};provider=shm")
    list(APPEND _writer_ro_cases coherence_writer_ro_overlap_shm_2n_8w_2p)
endif()
foreach(_t IN LISTS _writer_ro_cases)
    arts_test_properties(${_t} APPEND PROPERTIES LABELS "coherence_stress")
    # A protocol that ends the run early (spurious shutdown) would exit 0 with
    # nothing verified — require the end-of-run scalar.  Fail on any
    # acquirer's violation report, and on a wait-structure that survives to
    # teardown: a lost wake this run's own pass criteria may have masked.
    # One property, both patterns: a later set of FAIL_REGULAR_EXPRESSION
    # replaces an earlier one.
    arts_test_properties(${_t} PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS: rw-write window/ro-overlap rounds=16 dbs=8 reads=1024 writes=1152"
        FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
endforeach()
endif()

# db_read_while_write_waits: a reader on a rank whose write request for a
# block waits behind another rank's writer, where that writer's walk waits
# for a second block the reader's EDT holds.  A VAL or INV read waits for no
# release, so the run ends.  Under EXCL every acquisition is in the
# name-ordered walk: the reader's EDT waits at the lower block holding
# nothing and a run ends without showing the rule.  The program's unordered
# writers are outside CDAG.
if(ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV")
    add_arts_test(db_read_while_write_waits)
    register_multinode_test(db_read_while_write_waits TIMEOUT 60)
    foreach(_v IN LISTS ARTS_TEST_MULTINODE_VARIANTS)
        arts_test_properties(db_read_while_write_waits_${_v} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: db_read_while_write_waits"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
endif()

# db_read_covered_then_destroyed: rank 1's read request, held
# (ARTS_REQUEST_DELAY_MS, the count of bodies kept running), is covered by the
# write permission rank 1 receives: its reader runs while the request is
# still held, which only the cover can serve, and the request stays out with
# nobody on it.  The block is then destroyed and the notice defers its answer
# to the request.  By default the request then leaves, finds no block and is
# answered GONE, which sends the deferred answer: the request closes, its
# landing ends and the home's round ends.  `answer` destroys nothing: the
# request leaves and the home's answer, finding it covered, serves nobody and
# closes it.  `rejoin` destroys nothing: once the write right left rank 1
# (under PURGE its writer's release hands it back, on EXCL·PURGE with the
# covered reader's, under RETAIN a writer on rank 0 takes it) a second reader
# on rank 1 joins the covered request and is served by the request's answer;
# `recover` then has the right come back to rank 1 while the request is still
# held, and the install covers that reader: it registers where the right
# comes back with no round that kill-marks the covered request, every VAL
# cell, INV under PURGE and EXCL (under INV·RETAIN the rank-0 writer's round
# kill-marks it, and that writer's ship waits for the request's answer).
# `remote` is the default on a block another rank created, homed on rank 0
# and filled by a writer there, so the home installed it at the create's
# arrival.  `park` (`_2n_8w_2p`, ARTS_DB_CREATE_HOLD=1 instead of the request
# hold) has rank 1's read request reach the home before rank 1's create, the
# run's only create homed on another rank, which rank 1 holds: an EDT on rank 0
# waits until that request is the one node parked on the block's name, rank 1
# then opens its hold and lets its writer and the destroy go, and the read is
# served once, by its request's answer or by the writer's permission, the
# request closes and the round ends.
# Those six ends follow every EDT's completion.  `end` ends the run with the
# request still held, so
# its teardown reports the answer still deferred, information that is its
# pass line; `live` destroys nothing and ends the run with the covered request
# out on a live descriptor, which the teardown's walk accepts.  Those two ends
# follow neither the end callers' completion nor every release's, so the
# walk's count line is legal there and a violation or a skipped walk is not.
# The cells whose write permission covers: every VAL, INV and EXCL cell,
# EXCL·PURGE in rank memory and on both CXL residencies (its write grant
# serves the readers parked on the read request as holders of the turn, and
# the request's later read grant, finding nobody, goes back at once) and
# EXCL·RETAIN (the migration that makes the rank the owner serves them as
# holders under the owner bit; the request's answer is the owner's own, a
# read grant, or GONE at the marked word or a miss); the program reads the
# word that holds the cell's read axis, the hold needs the injection hooks,
# and the two information modes need the teardown's lines.
if((ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "INV" OR
    ARTS_VALIDITY STREQUAL "EXCL") AND ARTS_DEBUG_INJECTION)
    add_arts_test(db_read_covered_then_destroyed)
    set(_cd_bound 20000)
    set(_cd_timeout 60)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set(_cd_bound 50000)
        set(_cd_timeout 300)
    endif()
    set(_cd_modes gone answer rejoin remote)
    if(ARTS_VALIDITY STREQUAL "VAL" OR ARTS_VALIDITY STREQUAL "EXCL" OR
       ARTS_RETENTION STREQUAL "PURGE")
        list(APPEND _cd_modes recover)
    endif()
    if(ARTS_DEBUG_TEARDOWN AND ARTS_LOG_LEVEL GREATER_EQUAL 3)
        list(APPEND _cd_modes end live)
    endif()
    set(_cd_skip "teardown skipped: (origin|the node|[0-9]+ thread\\(s\\) (stopped mid-transition|still running))")
    set(_cd_info "\\[1:[0-9]+\\] [^\n]*TEARDOWN-INFO: 1 destroy answer\\(s\\) still deferred to a read request out")
    set(_cd_fail_gone "FAIL:" "QUIESCENCE-DEBUG:" "found no block"
        "TEARDOWN-INFO: [0-9]+ destroy answer" "${_cd_skip}")
    set(_cd_fail_answer ${_cd_fail_gone})
    set(_cd_fail_rejoin ${_cd_fail_gone})
    set(_cd_fail_recover ${_cd_fail_gone})
    set(_cd_fail_remote ${_cd_fail_gone})
    set(_cd_fail_park ${_cd_fail_gone})
    set(_cd_fail_end "FAIL:" "QUIESCENCE-DEBUG: ([1-9]|[^0-9 ])"
        "QUIESCENCE-DEBUG: [^\n]*(queued_edts|ooo)=[1-9]" "found no block"
        "${_cd_skip}")
    set(_cd_fail_live ${_cd_fail_end} "TEARDOWN-INFO: [0-9]+ destroy answer")
    set(_cd_pass_gone "PASS: db_read_covered_then_destroyed gone:")
    set(_cd_pass_answer "PASS: db_read_covered_then_destroyed answer:")
    set(_cd_pass_rejoin "PASS: db_read_covered_then_destroyed rejoin:")
    set(_cd_pass_recover "PASS: db_read_covered_then_destroyed recover:")
    set(_cd_pass_end
        "(PASS: db_read_covered_then_destroyed end:.*${_cd_info}|${_cd_info}.*PASS: db_read_covered_then_destroyed end:)")
    set(_cd_pass_live "PASS: db_read_covered_then_destroyed live:")
    set(_cd_pass_remote "PASS: db_read_covered_then_destroyed remote:")
    set(_cd_pass_park "PASS: db_read_covered_then_destroyed park:")
    foreach(_v 2n_9w_1p 2n_8w_2p)
        arts_test_cfg(_cfg ${_v})
        foreach(_m IN LISTS _cd_modes)
            if(_m STREQUAL "gone")
                set(_name db_read_covered_then_destroyed_${_v})
            else()
                set(_name db_read_covered_then_destroyed_${_m}_${_v})
            endif()
            arts_add_multinode_test(${_name}
                COMMAND db_read_covered_then_destroyed ${_m} ${_cd_bound})
            arts_test_properties(${_name} PROPERTIES
                LABELS "multinode" TIMEOUT ${_cd_timeout}
                RESOURCE_LOCK "arts_runtime"
                ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_REQUEST_DELAY_MS=60000:drain"
                PASS_REGULAR_EXPRESSION "${_cd_pass_${_m}}"
                FAIL_REGULAR_EXPRESSION "${_cd_fail_${_m}}")
        endforeach()
    endforeach()
    arts_test_cfg(_cfg 2n_8w_2p)
    arts_add_multinode_test(db_read_covered_then_destroyed_park_2n_8w_2p
        COMMAND db_read_covered_then_destroyed park ${_cd_bound})
    arts_test_properties(db_read_covered_then_destroyed_park_2n_8w_2p PROPERTIES
        LABELS "multinode" TIMEOUT ${_cd_timeout}
        RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_DB_CREATE_HOLD=1"
        PASS_REGULAR_EXPRESSION "${_cd_pass_park}"
        FAIL_REGULAR_EXPRESSION "${_cd_fail_park}")
    unset(_cd_bound)
    unset(_cd_timeout)
    unset(_cd_modes)
    unset(_cd_skip)
    unset(_cd_info)
    unset(_cd_fail_gone)
    unset(_cd_fail_answer)
    unset(_cd_fail_rejoin)
    unset(_cd_fail_recover)
    unset(_cd_fail_end)
    unset(_cd_fail_live)
    unset(_cd_pass_gone)
    unset(_cd_pass_answer)
    unset(_cd_pass_rejoin)
    unset(_cd_pass_recover)
    unset(_cd_pass_end)
    unset(_cd_pass_live)
    unset(_cd_fail_remote)
    unset(_cd_fail_park)
    unset(_cd_pass_remote)
    unset(_cd_pass_park)
endif()

# db_read_parked_under_write_turn: a rank's read request out when its own
# write permission arrives.  Under PURGE the reader's rank is not the home: the
# home holds that rank's read request behind its own write turn, with the
# rank's write request queued behind it, and grants the rank the next write
# turn; that grant serves the parked reader with the rank's writer, both
# holders of the turn (the writer waits in its body until the reader ran),
# the turn ends only with the reader, a writer of the home queued behind the
# turn waits for it, and the request's read grant, after that writer's turn,
# finds nobody and goes back at once.  Under RETAIN the reader's rank is the
# home: its write turn comes to it by migration, whose DELIVER serves the
# parked reader with the rank's writer, both holders under the owner bit, and
# the rank then answers its own forwarded request in place as the new owner,
# resuming nobody.  Where the tree captures the acquisition census, each
# rank's record is checked: under PURGE the reader's rank serves its writer
# and its covered reader by what came from the home (remote) and the home
# rank's acquisitions are local hits; under RETAIN the home rank's writer and
# covered reader are served by the migration, which came from the other rank
# (remote), and its other acquisitions are local hits.  Where the count of
# write permissions that served parked readers is captured, the reader's rank
# counts one.  Registered on both cells of the exclusion arm, the CXL stores
# included; two ranks.
if(ARTS_VALIDITY STREQUAL "EXCL")
    add_arts_test(db_read_parked_under_write_turn)
    string(TOLOWER "${ARTS_RETENTION}" _ret)
    set(_rec "")
    arts_counters_captured(_c NUM_DB_ACQUIRE_READ NUM_DB_ACQUIRE_WRITE
                           NUM_DB_ACQUIRE_LOCAL_HIT NUM_DB_ACQUIRE_REMOTE)
    if(_c)
        if(ARTS_RETENTION STREQUAL "RETAIN")
            set(_vals 1:NUM_DB_ACQUIRE_READ=0 1:NUM_DB_ACQUIRE_LOCAL_HIT=1
                      0:NUM_DB_ACQUIRE_WRITE=2
                      1:NUM_DB_ACQUIRE_WRITE=2
                      1:NUM_DB_ACQUIRE_REMOTE=1
                      0:NUM_DB_ACQUIRE_READ=2
                      0:NUM_DB_ACQUIRE_LOCAL_HIT=2
                      0:NUM_DB_ACQUIRE_REMOTE=2)
        else()
            set(_vals 1:NUM_DB_ACQUIRE_READ=1 1:NUM_DB_ACQUIRE_WRITE=1
                      1:NUM_DB_ACQUIRE_REMOTE=2 1:NUM_DB_ACQUIRE_LOCAL_HIT=0
                      0:NUM_DB_ACQUIRE_READ=1 0:NUM_DB_ACQUIRE_WRITE=3
                      0:NUM_DB_ACQUIRE_LOCAL_HIT=4 0:NUM_DB_ACQUIRE_REMOTE=0)
        endif()
        arts_counters_captured(_c NUM_PURGE_RETURN)
        if(_c AND ARTS_RETENTION STREQUAL "PURGE")
            list(APPEND _vals 0:NUM_PURGE_RETURN=0 1:NUM_PURGE_RETURN=2)
        endif()
        arts_counters_captured(_c NUM_DB_READ_COVERED)
        if(_c AND ARTS_RETENTION STREQUAL "PURGE")
            list(APPEND _vals 0:NUM_DB_READ_COVERED=0 1:NUM_DB_READ_COVERED=1)
        elseif(_c)
            list(APPEND _vals 0:NUM_DB_READ_COVERED=1 1:NUM_DB_READ_COVERED=0)
        endif()
        set(_rec RECORDS 2 RECORD_CHECK record_values.cmake ${_vals})
    endif()
    register_multinode_test(db_read_parked_under_write_turn TIMEOUT 60
                            VARIANTS 2n_9w_1p 2n_8w_2p ${_rec})
    foreach(_v 2n_9w_1p 2n_8w_2p)
        arts_test_properties(db_read_parked_under_write_turn_${_v} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: db_read_parked_under_write_turn ${_ret}"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
endif()

# excl_announce_at_mark: round after round, EDTs on the other ranks create
# blocks homed on rank 0, write them under the create's hold and release
# them, then start a destroyer, a reader or a writer and its reader, on rank 0
# or on their own rank.  A hold a create seeded off the home has no landing in
# the home's copy, so its release announces and the PUT and the commit follow
# the creator's EDT, which has gone on: a destroy can mark the home before the
# announce arrives, and the commit then tears the home down; every reader and
# writer requires the bytes the release before it left, which the home serves
# only after it committed that turn; the end can overtake a commit.  A soak:
# which of these orders a run meets is the schedule's (the forced order is
# token_pairing_excl's announce_at_mark).  The teardown's skip lines and its
# walk's markers fail it, the end leaving no worker in a runtime call.
# Registered in the one cell whose create-seeded hold releases by announcing
# itself to the home, its bytes following the home's answer: EXCL·PURGE·HOME
# without the CXL store.  Where the injection hooks are compiled the
# two-progress-thread variant also runs under the schedule fuzz, one of whose
# points lies between that release's commit and the end of its continuation.
if(ARTS_VALIDITY STREQUAL "EXCL" AND ARTS_RETENTION STREQUAL "PURGE" AND
   NOT ARTS_USE_CXL)
    add_arts_test(excl_announce_at_mark)
    register_multinode_test(excl_announce_at_mark TIMEOUT 60)
    foreach(_v 2n_9w_1p 4n_4w_1p 2n_8w_2p)
        arts_test_properties(excl_announce_at_mark_${_v} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: excl_announce_at_mark"
            FAIL_REGULAR_EXPRESSION
            "FAIL:;QUIESCENCE-DEBUG:;teardown skipped:")
    endforeach()
    if(ARTS_DEBUG_INJECTION)
        arts_test_cfg(_cfg 2n_8w_2p)
        arts_add_multinode_test(excl_announce_at_mark_2n_8w_2p_fuzz
                                COMMAND excl_announce_at_mark)
        arts_test_properties(excl_announce_at_mark_2n_8w_2p_fuzz PROPERTIES
            LABELS "multinode"
            TIMEOUT 120
            RESOURCE_LOCK "arts_runtime"
            PASS_REGULAR_EXPRESSION "PASS: excl_announce_at_mark"
            FAIL_REGULAR_EXPRESSION
            "FAIL:;QUIESCENCE-DEBUG:;teardown skipped:"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_SCHED_FUZZ=25")
    endif()
endif()

# db_two_block_readers: round after round, each of two ranks writes one of
# two blocks while reading the other, with more writers of each block on
# both ranks.  Its writers of a block are unordered, which CDAG does not
# admit.
if(NOT ARTS_VALIDITY STREQUAL "FLUSH")
    add_arts_test(db_two_block_readers)
    register_multinode_test(db_two_block_readers TIMEOUT 120)
    foreach(_v IN LISTS ARTS_TEST_MULTINODE_VARIANTS)
        arts_test_properties(db_two_block_readers_${_v} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: db_two_block_readers"
            FAIL_REGULAR_EXPRESSION "FAIL:;QUIESCENCE-DEBUG:")
    endforeach()
endif()

# --- CDAG / FLUSH arm tests ------------------------------------------------
# What every remote acquire fetching and every remote RW release writing
# through owe: the home sees each ordered write, on one block and on many
# blocks homed on every rank at once, a creator away from the home fetches
# rather than reuses its create's bytes, a zero-size block resolves in both
# modes, a read inside a live write on the same rank leaves the writer's bytes
# alone, a write-back with no credit asks for one, reads racing write-backs
# are all served without disturbing them, and a block whose length is below its
# landing's capacity moves exactly its bytes in both directions.  Whitebox (the
# spent credit is reached through the route table), and only this arm has those
# paths, so it is built and registered in the FLUSH tree alone.  Four ranks put
# the racing readers on a rank that is neither the home nor the writer; two
# progress threads reorder the credit-less write-back's announce, landing, put
# and commit.
if(ARTS_VALIDITY STREQUAL "FLUSH")
    add_arts_test(cdag_flush)
    register_single_node_test(cdag_flush TIMEOUT 60)
    register_multinode_test(cdag_flush TIMEOUT 120)
    foreach(_t cdag_flush cdag_flush_2n_9w_1p cdag_flush_4n_4w_1p
            cdag_flush_2n_8w_2p)
        arts_test_properties(${_t} PROPERTIES
            PASS_REGULAR_EXPRESSION "PASS: cdag_flush"
            FAIL_REGULAR_EXPRESSION "FAIL:")
    endforeach()
endif()

# The portable programs, as an OCR program sees the two funnels: a reader
# cohort with two readers on one rank, after a value written on one rank, and
# read turns of one block ending and beginning back to back on its home rank.
# UNGUARDED, because each asserts coherence alone: every arm answers the same
# oracle, and an arm that answers it differently is the thing worth catching.
# The cohort needs a rank that is not the block's home; the home-rank turns
# are all local, so peers add nothing to them.
register_cxl_multinode_test(cxl_ro_cohort TIMEOUT 60)
register_cxl_single_node_test(cxl_ro_turn_overlap TIMEOUT 60)

# The CXL store.  Registered only where this tree's own library keeps payloads
# in it: everywhere else arts_static holds no store symbols at all, and an
# unguarded entry would fail the BUILD of every other validation tree.
if(ARTS_CXL_TREE_RESIDENCY)
    # The seam over the shared arena: alignment, disjointness, containment,
    # and a fatal, named exhaustion.  One rank: the arena is one object.
    register_cxl_single_node_test(cxl_store_alloc TIMEOUT 60 FAIL_REGEX "FAIL")
    # The static strategy with a device other than 0: the one arena is index
    # 0 whatever device the cfg named.  The two cfg keys come through the
    # environment, which overrides the file.
    arts_test_cfg(_dev3_cfg 1n_20w)
    arts_add_test(cxl_store_alloc_static_dev3 COMMAND cxl_store_alloc)
    set_tests_properties(cxl_store_alloc_static_dev3 PROPERTIES
        LABELS "single_node" TIMEOUT 60 RESOURCE_LOCK "arts_runtime"
        ENVIRONMENT "ARTS_CONFIG=${_dev3_cfg};cxl_db_allocation_strategy=static;cxl_db_allocation_device=3"
        PASS_REGULAR_EXPRESSION "PASS cxl_store_alloc" FAIL_REGULAR_EXPRESSION "FAIL")
    # The slot rule holds on one rank and on every multinode flavour.  A
    # check's failure reaches the exit status and a FAIL line from any rank
    # fails it too, and the home exits non-zero when the deciding check never
    # ran, so a run that shut down before its checks cannot pass.
    register_cxl_single_node_test(cxl_slot_rule TIMEOUT 30)
    register_cxl_multinode_test(cxl_slot_rule TIMEOUT 60)
    if(ARTS_CXL_TREE_RESIDENCY STREQUAL "DIRECT")
        # A holder's working bytes ARE the block's slot: one address from the
        # create through every turn, and the bytes a turn writes are the bytes
        # the next turn reads.  Where each turn works in its own copy the
        # addresses differ by construction, so this asserts a residency rather
        # than a protocol.
        register_cxl_single_node_test(cxl_direct_payload_identity TIMEOUT 60)
        # The no-copy half of the same oracle: that address is the SAME on
        # every rank that holds it.  Needs more than one rank to say anything.
        register_cxl_multinode_test(cxl_direct_payload_identity TIMEOUT 120 VARIANTS 2n_9w_1p 4n_4w_1p)
    endif()
    # A cache made by an acquiring create is on the block's destroy roster, so
    # it stops naming the slot with the block instead of outliving it.  Needs
    # a rank that is not the block's home; ranks 0 and 1 are the whole case.
    register_cxl_multinode_test(cxl_creator_roster TIMEOUT 60
                                VARIANTS 2n_9w_1p 2n_8w_2p)
    # A block nobody has written is acquirable by a first user on every rank,
    # and one write turn then defines what all of them see.
    register_cxl_multinode_test(cxl_no_acquire_first_use TIMEOUT 60)
    # One fetch and one purge per turn, on either residency, as the flush
    # counters report them.  One rank, because that is where every turn is
    # home-local.
    arts_counters_captured(_c NUM_CXL_FLUSH_CONSUMER NUM_CXL_FLUSH_PRODUCER)
    if(_c)
        register_cxl_single_node_test(cxl_home_turn_costs TIMEOUT 30)
    endif()
    # The arm's teardown walk: six blocks, every one released and every
    # dependence satisfied, must leave the walk silent -- a QUIESCENCE-DEBUG
    # marker on this shape is the oracle catching a real defect, not a test
    # artifact.  Registered wherever the walk can print.
    if(ARTS_LOG_LEVEL GREATER_EQUAL 3)
        register_cxl_multinode_test(cxl_quiescence_marker TIMEOUT 60 FAIL_REGEX "QUIESCENCE-DEBUG|FAIL|teardown skipped:")
    endif()
    # The store's two flushes, each at its one edge of a turn: a consumer
    # flush when a rank's first acquire is admitted, a producer flush when its
    # last write holder releases, nothing between and no producer flush after
    # a read turn.  Linked with the runtime whose adapter records its flushes.
    add_arts_test(cxl_edge_flush_order RUNTIME arts_static_cxl_flush_recorder)
    target_compile_definitions(cxl_edge_flush_order PRIVATE ARTS_CXL_FLUSH_RECORDER=1)
    register_cxl_single_node_test(cxl_edge_flush_order TIMEOUT 30)
    register_cxl_multinode_test(cxl_edge_flush_order TIMEOUT 60
                                VARIANTS 2n_9w_1p 2n_8w_2p)
    # On the fake library the spawner is the process that created the
    # region, and the region's name is gone once the run has ended.
    if(NOT ARTS_CXL_REAL)
        arts_test_cfg(_cfg 4n_4w_1p)
        arts_add_multinode_test(cxl_region_released_3n
            COMMAND ${ARTS_SPAWNER_DRIVER} --want 0
                    --absent /dev/shm/arts_fake_cxl
                    -- $<TARGET_FILE:spawner_rank_probe>)
        arts_test_properties(cxl_region_released_3n PROPERTIES
            LABELS "multinode" TIMEOUT 60 RESOURCE_LOCK "arts_runtime"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};node_count=3")
        # A one-rank run ends with exit_group, which runs no finalizer: its
        # end replays the library's own, which write the flush trace to
        # ARTS_FLUSH_LOG and release the region the run created.  The trace
        # is removed before the run, so an earlier run's cannot stand in.
        add_arts_test(cxl_flush_trace_at_exit)
        set(_dir "${CMAKE_CURRENT_BINARY_DIR}/work/cxl_flush_trace_at_exit")
        file(MAKE_DIRECTORY "${_dir}")
        arts_test_cfg(_cfg 1n_20w)
        arts_add_test(cxl_flush_trace_at_exit
            RECORD_CHECK flush_trace_check.cmake ${_dir}/trace arts_fake_cxl
            COMMAND bash -c
            "rm -f ${_dir}/trace && exec $<TARGET_FILE:cxl_flush_trace_at_exit>")
        set_tests_properties(cxl_flush_trace_at_exit PROPERTIES
            LABELS "single_node" TIMEOUT 30 RESOURCE_LOCK "arts_runtime"
            WORKING_DIRECTORY "${_dir}"
            ENVIRONMENT "ARTS_CONFIG=${_cfg};ARTS_FLUSH_LOG=${_dir}/trace"
            PASS_REGULAR_EXPRESSION "CXL_FLUSH_TRACE: the reader read the block"
            FAIL_REGULAR_EXPRESSION "FAIL")
        unset(_dir)
    endif()
endif()

# --- GPU tests ---

if(BUILD_CUDA_LIBRARY)
    register_gpu_test(gpu_edt_basic)
    register_gpu_test(gpu_edt_dep)
    register_gpu_test(gpu_edt_with_guid)
    register_gpu_test(gpu_edt_passthrough)
    register_gpu_test(gpu_memory)
    register_gpu_test(gpu_memset)
    register_gpu_test(gpu_db)
    register_gpu_test(gpu_lc_sync_basic)
    register_gpu_test(lc_sync)
    register_gpu_test(gpu_multi_kernel)
    register_gpu_test(gpu_for_all)
    register_gpu_test(gpu_lib)
endif()

include(${CMAKE_CURRENT_SOURCE_DIR}/generated_tests.cmake)

# names_lease_units: the names a rank gives the blocks it creates on another
# home (its lease of that home's class: a share by rule, then the home's
# batches) and the home's side of them (the share's arithmetic, the batch
# take, a create's arrival), whitebox, with takers and installers on threads.
# No cell compiles this code differently.  ThreadSanitizer judges the waiter
# queue's consumer handed from installer to installer; the orders of a cell's
# value and of rule_next publish no plain data, so only the register guards
# them.  A pair one of whose sides only reads needs the deeper history.
if(ARTS_TEST_REFERENCE_TREE)
    add_pure_unit_src(names_lease_units PASS_REGEX "PASS names_lease_units" TIMEOUT 300)
    if(ARTS_DEBUG_SANITIZER STREQUAL "THREAD")
        set_property(TEST names_lease_units APPEND PROPERTY ENVIRONMENT_MODIFICATION
                     "TSAN_OPTIONS=path_list_append:history_size=64")
    endif()
endif()

# edt_steal_rules: the arithmetic of EDT stealing: the busy word, the mean and
# the long body, the wait and the cost, for the rank and by kind.
if(ARTS_TEST_REFERENCE_TREE)
    add_pure_unit_src(edt_steal_rules
        SOURCES ${CMAKE_SOURCE_DIR}/libs/src/core/edt_steal_rules.c
        LIBS $<$<NOT:$<PLATFORM_ID:Darwin>>:m>
        PASS_REGEX "PASS edt_steal_rules" TIMEOUT 60)
endif()

# inv_round_snapshot: the pure per-word decision of an invalidation round's
# roster snapshot (who is retired, who stays).  INV only.
if(ARTS_VALIDITY STREQUAL "INV")
add_pure_unit_src(inv_round_snapshot DEFINES ARTS_UNIT_STANDALONE_SHIMS PASS_REGEX "PASS inv_round_snapshot:" TIMEOUT 60)
endif()

# config_cxl_alloc_strategy: the cxl_db_allocation_strategy handler, registered
# only in a CXL tree: the handler and the fields it sets exist only there, and
# the two residencies share it, so it runs in the STAGED tree.
if(ARTS_CXL_TREE_RESIDENCY STREQUAL "STAGED")
    add_arts_test(config_cxl_alloc_strategy)
    register_pure_unit_test(config_cxl_alloc_strategy TIMEOUT 60)
    # It links arts_static and so the store library, which maps its one
    # region when it loads.
    set_tests_properties(config_cxl_alloc_strategy PROPERTIES
        RESOURCE_LOCK "arts_runtime"
        PASS_REGULAR_EXPRESSION "PASS config_cxl_alloc_strategy: round_robin / static\\+dev3 / NULL->static,0")
endif()

# Layout probes.  A C++ translation unit (the CUDA sources, and the C sources
# a GPU build compiles as CUDA) shares the runtime's structs with the C
# runtime, and sees each _Atomic(T) member as std::atomic<T>.  A probe source
# prints one fingerprint line of sizes and member offsets; it is built once as
# C (registered with the tests above) and once as C++ through
# unit/<probe>_cpp.cpp, and <probe>_compare requires the two lines to match.
function(arts_layout_probe_cpp probe tag)
    add_executable(${probe}_cpp unit/${probe}_cpp.cpp)
    target_include_directories(${probe}_cpp PRIVATE
        ${ARTS_PUBLIC_INCLUDE_DIR}
        ${ARTS_INTERNAL_INCLUDE_DIR}
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR})
    arts_apply_protocol(${probe}_cpp
        ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
    set_property(TARGET ${probe}_cpp PROPERTY POSITION_INDEPENDENT_CODE OFF)
    target_compile_options(${probe}_cpp PRIVATE ${ARTS_NON_PIE_COMPILE_OPTIONS})
    target_link_options(${probe}_cpp PRIVATE ${ARTS_NON_PIE_LINK_OPTIONS})
    target_link_libraries(${probe}_cpp PRIVATE Threads::Threads)
    register_pure_unit_test(${probe}_cpp TIMEOUT 60)
    set_tests_properties(${probe}_cpp PROPERTIES
        PASS_REGULAR_EXPRESSION "PASS ${probe} \\[cpp\\]")
    add_test(
        NAME ${probe}_compare
        COMMAND ${CMAKE_COMMAND}
            "-DC_EXECUTABLE=$<TARGET_FILE:${probe}>"
            "-DCPP_EXECUTABLE=$<TARGET_FILE:${probe}_cpp>"
            "-DTAG=${tag}" "-DNAME=${probe}_compare"
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/compare_layout_probes.cmake)
    set_tests_properties(${probe}_compare PROPERTIES
        LABELS "single_node"
        TIMEOUT 60
        RESOURCE_LOCK "pure_unit_test"
        PASS_REGULAR_EXPRESSION
            "PASS ${probe}_compare: C/C\\+\\+ fingerprints match")
endfunction()

# The cell's DB descriptors: every tree.
arts_layout_probe_cpp(db_cache_layout DB_LAYOUT)

# The protocol-independent runtime structs, so the reference tree alone.  The
# ARTS_USE_CXL member of the runtime state is therefore not fingerprinted.
if(ARTS_TEST_REFERENCE_TREE)
    arts_layout_probe_cpp(runtime_edt_event_layout EDT_EVENT_LAYOUT)
endif()

# The CXL slot field of the EXCL cache.  Registered only where this tree's
# own library keeps payloads in the store -- the fingerprint is meaningless
# with no cxl_addr member to compare.
if(ARTS_CXL_TREE_RESIDENCY)
    add_pure_unit_src(cxl_cache_fields PASS_REGEX "PASS cxl_cache_fields \\[c\\]"
                      TIMEOUT 30)
    arts_layout_probe_cpp(cxl_cache_fields CXL_LAYOUT)

    # Grades this tree's OWN objects, so it is registered only where the
    # library is store-backed: it asserts that the payload plane is compiled
    # out, which is true of no other tree.  CMake, not the script, says which
    # arms this tree builds -- the store-backed variants to grade beside the
    # tree's library, and whether the non-CXL build of the same source that
    # gives the check its control exists here at all.
    set(_cxl_graded "")
    foreach(_v ocr_excl_purge_home_cxl_staged ocr_excl_purge_home_cxl_direct)
        if(TARGET arts_static_${_v})
            list(APPEND _cxl_graded "arts_static_${_v}")
        endif()
    endforeach()
    set(_cxl_require_control OFF)
    if(TARGET arts_static_ocr_excl_purge_home)
        set(_cxl_require_control ON)
    endif()
    add_test(
        NAME cxl_no_payload_plane
        COMMAND ${CMAKE_COMMAND} -DBUILD_DIR=${CMAKE_BINARY_DIR}
                "-DGRADED_TARGETS=${_cxl_graded}"
                "-DREQUIRE_CONTROL=${_cxl_require_control}"
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/cxl_no_payload_plane.cmake)
    set_tests_properties(cxl_no_payload_plane PROPERTIES
        LABELS "single_node"
        TIMEOUT 60
        RESOURCE_LOCK "pure_unit_test"
        PASS_REGULAR_EXPRESSION "PASS cxl_no_payload_plane")

    # No release of the store-backed arm carries a payload, so no rank sends
    # PUBLISH_CTS: success is the dispatcher's refusal of one, exit status 1
    # with its report.
    add_arts_test(dispatcher_publish_cts_refused)
    register_single_node_test(dispatcher_publish_cts_refused STATUS 1
                              TIMEOUT 60)
    set_tests_properties(dispatcher_publish_cts_refused PROPERTIES
        PASS_REGULAR_EXPRESSION "received PUBLISH_CTS from rank [0-9]+"
        FAIL_REGULAR_EXPRESSION "FAIL")
endif()

# ============================================================================
# Cross-rank failure channel.
#
# ctest sees the spawner's exit status, the highest status a rank ended with
# (a rank that died on a signal counts 128 + the signal).  A rank's own verdict
# therefore reaches ctest when that rank's main() returns arts_rt()'s result,
# which is arts_test_status() through arts_app_exit_status (see
# tests/test_failure_status.h).
#
# This gate is the second net, on every rank and single-node alike: a check
# whose failure branch only prints -- on any rank, since every rank writes to
# the stdout it inherited from the spawner -- still fails the test by the token
# it prints.
#
# Conservative form (as in the PASS-gate sweep of generated_tests.cmake): the
# token matched is one these tests print ONLY on a failure branch — a clean run
# never emits it, and the runtime's own [ERROR] log aborts, so it cannot appear
# either.  Every variant a tree registers gets it; an explicit
# FAIL_REGULAR_EXPRESSION set above is left as it is.
# ============================================================================
set(_arts_fail_token_tests
    cat_c_ref_balance coherence_rwro_phase
    csr_graph ctx_created_db_release_order db_acquire_all_bias
    db_create_with_data_bytes
    dbcreate_matrix dep_slot_resolved_once edt_create_basic
    edt_create_single_fire event_chain
    event_channel_fifo event_channel_lifetime event_channel_transient_null
    event_destroy_before_create excl_multiconsumer_queue excl_purge_grant_d6_d7
    excl_request_coalesce excl_samerank_rw_grant_race group_stress
    grant_purge_churn grant_purge_handback_regrant
    grant_purge_no_acquire_creator group_nested_chain_writes
    guid_keygen_table_coupling launcher_orphan_prevention multinode_edt
    multinode_event_types random_thread_safe round_robin_home_distribution
    runtime_barrier_counts scheduler_acquire_bias self_send_vs_dispatcher_parity
    stress_edt threads_pin_affinity)
foreach(_n IN LISTS _arts_fail_token_tests)
    foreach(_v "" _2n_9w_1p _4n_4w_1p _2n_8w_2p)
        if(TEST ${_n}${_v})
            get_test_property(${_n}${_v} FAIL_REGULAR_EXPRESSION _f)
            if(NOT _f)
                set_tests_properties(${_n}${_v} PROPERTIES
                    FAIL_REGULAR_EXPRESSION "FAIL")
            endif()
        endif()
    endforeach()
endforeach()

# The external descriptor's own test, in the one tree whose payload store is
# external: the representation it describes exists only there.
if(ARTS_CXL_TREE_RESIDENCY STREQUAL "DIRECT")
add_pure_unit_src(buffer_external_payload
    SOURCES ${CMAKE_SOURCE_DIR}/libs/src/core/coherence/buffer.c
            ${CMAKE_SOURCE_DIR}/libs/src/core/utils/shared.c
    PASS_REGEX "PASS buffer_external_payload"
    TIMEOUT 60)
else()
# A buffer's last drop after its block's descriptor is destroyed, in every tree
# whose payload is a buffer's.
add_pure_unit_src(buffer_outlives_cache
    SOURCES ${CMAKE_SOURCE_DIR}/libs/src/core/coherence/buffer.c
            ${CMAKE_SOURCE_DIR}/libs/src/core/utils/shared.c
    PASS_REGEX "PASS buffer_outlives_cache"
    TIMEOUT 60)
# A block's first buffer is made by one of the threads that come for it at once,
# while the others sleep.
add_pure_unit_src(buffer_made_once
    SOURCES ${CMAKE_SOURCE_DIR}/libs/src/core/coherence/buffer.c
            ${CMAKE_SOURCE_DIR}/libs/src/core/utils/shared.c
    PASS_REGEX "PASS buffer_made_once"
    TIMEOUT 60)
endif()

# Every test target that links the compiled ARTS library compiles against
# the tree's protocol too: a helper that registers such a target without
# applying the definitions would build its own translation units against a
# library it disagrees with, which is a silent ABI mismatch (a protocol-
# conditional struct laid out one way in the library and another way in the
# test) rather than a failed test.  Scoped to library-linking targets: a
# translation unit that includes a coherence layout without a complete cell
# does not compile, so the standalone tests that compile runtime sources or
# objects of their own are held to the same rule by the headers.
get_property(_arts_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_t IN LISTS _arts_test_targets)
    get_target_property(_kind ${_t} TYPE)
    if(NOT _kind STREQUAL "EXECUTABLE")
        continue()
    endif()
    get_target_property(_libs ${_t} LINK_LIBRARIES)
    if(NOT _libs MATCHES "arts_static|arts_cuda_static|arts_shared")
        continue()
    endif()
    get_target_property(_defs ${_t} COMPILE_DEFINITIONS)
    if(NOT _defs MATCHES "ARTS_VALIDITY_")
        message(FATAL_ERROR
                "test target ${_t} was registered without "
                "arts_apply_protocol(): it would compile against a "
                "protocol the library does not implement")
    endif()
endforeach()
