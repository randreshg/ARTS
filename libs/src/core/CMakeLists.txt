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

# Core runtime modules — each defines its own OBJECT library target
add_subdirectory(transport)
add_subdirectory(gas)
add_subdirectory(system)
add_subdirectory(utils)
add_subdirectory(counter)
add_subdirectory(cxl)

# --- Flattened object libraries (former compute/ memory/ sync/ subdirs) -------
# Object sources now live directly under core/ with object-name prefixes. The
# CPU/GPU build decomposition is preserved exactly: edt.c and db.c carry the
# CUDA paths and are recompiled via NVCC for the GPU library, the coherence TUs
# compile as .c with ARTS_USE_GPU, and the event, EDT-context, per-EDT
# queue and EDT-stealing sources stay CPU-only (reused as-is in GPU builds).

# EDT compute (edt.c carries CUDA EDT launch paths -> GPU wrapper).
add_library(arts_compute OBJECT edt.c)
target_link_libraries(arts_compute PRIVATE arts_interface)
if(HWLOC_INCLUDE_DIRS)
    target_include_directories(arts_compute PRIVATE ${HWLOC_INCLUDE_DIRS})
endif()
arts_apply_protocol(arts_compute ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})

# DB coherence TU selection: each arm compiles the TU of the axis that changes
# it (home.c/owner.c, the read source; purge.c/retain.c, EXCL's retention) plus
# its shared directory infrastructure (directory.c) and home request FIFO
# (grantreq_queue.c).  Arms whose ownership is a migrating grant (VAL,
# INV) also link the protocol-independent grant plane (coherence/grant.c).
# FLUSH compiles flush.c alone (no grant plane, no directory, no version
# ledger).  Each TU defines its arts_handler_db_* / arts_db_* bodies directly;
# the linker resolves the single compiled variant.
arts_coherence_model_tus(DB_COHERENCE_MODEL_TU ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})

# DB + coherence (db.c carries CUDA staging paths -> GPU wrapper).
set(ARTS_MEMORY_SOURCES
    db.c
    coherence/coherence.c coherence/buffer.c coherence/cut.c
    coherence/destroy.c coherence/handlers.c coherence/move.c
    coherence/senders.c
    ${DB_COHERENCE_MODEL_TU})
add_library(arts_memory OBJECT ${ARTS_MEMORY_SOURCES})
target_link_libraries(arts_memory PRIVATE arts_interface)
if(HWLOC_INCLUDE_DIRS)
    target_include_directories(arts_memory PRIVATE ${HWLOC_INCLUDE_DIRS})
endif()
arts_apply_protocol(arts_memory ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})

# Event, EDT execution context, the list of an EDT's created blocks, the per-EDT
# queue, the calls around a synchronizing atomic and EDT stealing (CPU-only;
# reused as-is in GPU builds).
add_library(arts_sync OBJECT event.c edt_context.c edt_created.c edt_queue.c
    db_sync.c edt_steal.c edt_steal_rules.c)
target_link_libraries(arts_sync PRIVATE arts_interface)
if(HWLOC_INCLUDE_DIRS)
    target_include_directories(arts_sync PRIVATE ${HWLOC_INCLUDE_DIRS})
endif()
arts_apply_protocol(arts_sync ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})

# Out-of-order deferred-op engine (replays operations that arrived before
# their target object was installed in the route table).  CPU-only; reused
# as-is in GPU builds (plain C, no CUDA paths).
add_library(arts_ooo OBJECT ooo.c)
target_link_libraries(arts_ooo PRIVATE arts_interface)
if(HWLOC_INCLUDE_DIRS)
    target_include_directories(arts_ooo PRIVATE ${HWLOC_INCLUDE_DIRS})
endif()
arts_apply_protocol(arts_ooo ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})

# Registered slab pool: per-NUMA mimalloc arenas over fabric-registered
# memory.  Plain C, no CUDA paths; reused as-is in GPU builds.
# Pulls the arm's coherence types transitively (print.h -> runtime_state.h ->
# route_table.h -> coherence/types.h), so it compiles them the same way every
# other object library does.  Linking the mimalloc and libfabric imported
# targets to this OBJECT library propagates their include dirs (and the
# fabric build-order dependency) to the compile without adding a link edge.
add_library(arts_regpool OBJECT memory/regpool.c)
target_link_libraries(arts_regpool PRIVATE arts_interface)
if(ARTS_MALLOC STREQUAL "mimalloc")
    target_link_libraries(arts_regpool PRIVATE mimalloc-static)
endif()
target_link_libraries(arts_regpool PRIVATE arts::libfabric)
arts_apply_protocol(arts_regpool ${ARTS_VALIDITY} ${ARTS_RETENTION}
                    ${ARTS_READ_SOURCE})

# Scheduler (scheduler.c at core/ top level, needs GPU wrapper for CUDA builds)
add_library(arts_scheduler OBJECT scheduler.c)
target_link_libraries(arts_scheduler PRIVATE arts_interface)
if(HWLOC_INCLUDE_DIRS)
    target_include_directories(arts_scheduler PRIVATE ${HWLOC_INCLUDE_DIRS})
endif()
arts_apply_protocol(arts_scheduler ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})

# GPU module is only built for CUDA library
if(BUILD_CUDA_LIBRARY)
    add_subdirectory(gpu)

    # GPU variant of compute: recompile edt.c as .cu under NVCC with ARTS_USE_GPU.
    set(EDT_WRAPPER ${CMAKE_CURRENT_BINARY_DIR}/edt_gpu.cu)
    arts_write_if_changed(${EDT_WRAPPER}
        "#include \"${CMAKE_CURRENT_SOURCE_DIR}/edt.c\"\n")
    add_library(arts_compute_gpu OBJECT ${EDT_WRAPPER})
    target_link_libraries(arts_compute_gpu PRIVATE arts_interface)
    if(HWLOC_INCLUDE_DIRS)
        target_include_directories(arts_compute_gpu PRIVATE ${HWLOC_INCLUDE_DIRS})
    endif()
    target_compile_definitions(arts_compute_gpu PRIVATE ARTS_USE_GPU)
    arts_apply_protocol(arts_compute_gpu ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})

    # GPU variant of memory: recompile db.c as .cu, coherence TUs as .c, all with
    # ARTS_USE_GPU.
    set(DB_WRAPPER ${CMAKE_CURRENT_BINARY_DIR}/db_gpu.cu)
    arts_write_if_changed(${DB_WRAPPER}
        "#include \"${CMAKE_CURRENT_SOURCE_DIR}/db.c\"\n")
    set(ARTS_MEMORY_GPU_SOURCES ${ARTS_MEMORY_SOURCES})
    list(REMOVE_ITEM ARTS_MEMORY_GPU_SOURCES db.c)
    list(APPEND ARTS_MEMORY_GPU_SOURCES ${DB_WRAPPER})
    add_library(arts_memory_gpu OBJECT ${ARTS_MEMORY_GPU_SOURCES})
    target_link_libraries(arts_memory_gpu PRIVATE arts_interface)
    if(HWLOC_INCLUDE_DIRS)
        target_include_directories(arts_memory_gpu PRIVATE ${HWLOC_INCLUDE_DIRS})
    endif()
    target_compile_definitions(arts_memory_gpu PRIVATE ARTS_USE_GPU)
    arts_apply_protocol(arts_memory_gpu ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})

    # GPU variant of scheduler (wraps scheduler.c as .cu for NVCC)
    set(SCHED_PATH "${CMAKE_CURRENT_SOURCE_DIR}/scheduler.c")
    set(SCHED_WRAPPER ${CMAKE_CURRENT_BINARY_DIR}/scheduler_gpu.cu)
    arts_write_if_changed(${SCHED_WRAPPER} "#include \"${SCHED_PATH}\"\n")
    add_library(arts_scheduler_gpu OBJECT ${SCHED_WRAPPER})
    target_link_libraries(arts_scheduler_gpu PRIVATE arts_interface)
    if(HWLOC_INCLUDE_DIRS)
        target_include_directories(arts_scheduler_gpu PRIVATE ${HWLOC_INCLUDE_DIRS})
    endif()
    target_compile_definitions(arts_scheduler_gpu PRIVATE ARTS_USE_GPU)
    arts_apply_protocol(arts_scheduler_gpu ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})
endif()
