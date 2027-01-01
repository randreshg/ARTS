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

# Create the main ARTS library interface target
add_library(arts_interface INTERFACE)
target_include_directories(arts_interface INTERFACE
    $<BUILD_INTERFACE:${ARTS_PUBLIC_INCLUDE_DIR}>
    $<BUILD_INTERFACE:${ARTS_INTERNAL_INCLUDE_DIR}>
    $<BUILD_INTERFACE:${ARTS_BUILD_INTERNAL_INCLUDE_DIR}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

# A Release build assumes no definition of the library is replaced from outside
# it (a weak one stays replaceable).  Per unit, that lets an exported function be
# inlined into, or called directly by, its callers in the same unit.  With the
# bytecode ARTS_RUNTIME_LTO adds, a static library's partial link does the same
# across units.  A shared library gets the per-unit effect only: its calls
# between units still bind through the PLT.  The flags are the C and C++ units':
# a unit of the CUDA library that is compiled as CUDA takes neither.
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-fno-semantic-interposition>)
endif()
if(ARTS_RUNTIME_LTO)
    add_compile_options($<$<COMPILE_LANGUAGE:C>:-flto>
                        $<$<COMPILE_LANGUAGE:C>:-ffat-lto-objects>)
    # GCC lets inlining grow a unit it calls large by a fixed share.  A runtime
    # source file is far below that size, but the partial link makes the whole
    # library one unit above it: every call competes for one allowance, and
    # whether a hot call is inlined turns on the size of unrelated code.  The
    # allowance is that share above this bound, and it has to hold the library
    # with everything its calls inline, so each call is judged by its own cost,
    # as within a file.  The partial link fails once it refuses a call for the
    # allowance (cmake/MergeStaticArchives.cmake): raise the bound then.
    add_compile_options($<$<COMPILE_LANGUAGE:C>:--param=large-unit-insns=100000>)
    # The bytecode's section names carry a seed, random unless one is given:
    # the object's own path keeps an object a function of its inputs, as it is
    # without bytecode.
    string(APPEND CMAKE_C_COMPILE_OBJECT " -frandom-seed=<OBJECT>")

    # The partial link's driver reaches the merge script as a file, one bracket
    # argument a word; a ';' inside a word is escaped, so the script's expansion
    # of the list keeps the word whole.
    set(_arts_lto_words "")
    foreach(_word IN LISTS ARTS_LTO_DRIVER)
        string(REPLACE "${ARTS_LTO_SEMICOLON}" "\\;" _word "${_word}")
        string(APPEND _arts_lto_words " [==[${_word}]==]")
    endforeach()
    set(ARTS_LTO_COMMAND_FILE "${CMAKE_CURRENT_BINARY_DIR}/lto_partial_link.cmake")
    arts_write_if_changed("${ARTS_LTO_COMMAND_FILE}"
        "set(MERGE_LTO_COMMAND${_arts_lto_words})\n")
    # An optimising partial link holds the whole library in memory and runs
    # parallel jobs of its own, so only this many of them run at a time.  CMake
    # reads CMAKE_JOB_POOLS only while the property is unset, so a user's pools
    # are copied into it before this one is added.
    get_property(_arts_pools_set GLOBAL PROPERTY JOB_POOLS SET)
    if(NOT _arts_pools_set AND CMAKE_JOB_POOLS)
        set_property(GLOBAL PROPERTY JOB_POOLS ${CMAKE_JOB_POOLS})
    endif()
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS arts_runtime_lto=2)
endif()

# --- Coherence-protocol helpers (shared by main lib + benchmark variants) -----
# Every helper takes the axes in the order validity, retention, read source and
# refuses a value outside an axis's set, so a call that swaps two of them
# cannot configure.
function(arts_require_axis_value fn arg value axis)
    set(_values ${ARGN})
    if(NOT "${value}" IN_LIST _values)
        message(FATAL_ERROR "${fn}: ${arg} '${value}' is not a ${axis}")
    endif()
endfunction()

function(arts_require_cell fn validity retention read_source)
    arts_require_axis_value(${fn} validity "${validity}" validity
                            INV VAL EXCL FLUSH)
    arts_require_axis_value(${fn} retention "${retention}" retention
                            PURGE RETAIN)
    arts_require_axis_value(${fn} read_source "${read_source}" "read source"
                            HOME OWNER)
endfunction()

# The grant plane's retention half: WHO starts a grant's return.  PURGE is
# built only with the HOME read source, whose holder can hand the ownership
# back without the payload; under RETAIN the home revokes it on demand.
function(arts_grant_retention_tu out retention)
    arts_require_axis_value(arts_grant_retention_tu retention "${retention}"
                            retention PURGE RETAIN)
    if(retention STREQUAL "PURGE")
        set(${out} coherence/grant_purge.c coherence/grant_move.c PARENT_SCOPE)
    else()
        set(${out} coherence/grant_retain.c coherence/grant_move.c PARENT_SCOPE)
    endif()
endfunction()

# Sets ${out} (caller scope) to the coherence model TU paths for one
# (validity, retention, read source), RELATIVE to libs/src/core/; the main
# library (libs/src/core/CMakeLists.txt) and every benchmark variant select
# through it.  The home request FIFO is linked by every arm that keeps one (all
# but FLUSH).  The dense per-rank version map is the ownership plane's ledger,
# so it is linked by the arms that HAVE one; an arm with no versions carries no
# ledger and must not compile the TU that keeps it.  The rank bit-set is linked
# by every arm whose rank sets are arts_rank_bitset_s (all but FLUSH, which
# keeps its own sharers words).
function(arts_coherence_model_tus out validity retention read_source)
    arts_require_cell(arts_coherence_model_tus "${validity}" "${retention}"
                      "${read_source}")
    if(validity STREQUAL "FLUSH")
        set(tus coherence/flush/flush.c)
    elseif(validity STREQUAL "INV")
        if(read_source STREQUAL "OWNER")
            set(tus coherence/inv/directory.c coherence/grantreq_queue.c coherence/inv/engine.c coherence/inv/owner.c coherence/grant.c coherence/grant_queue.c coherence/reader_pool.c coherence/grant_owner.c coherence/rank_u64_map.c coherence/rank_bitset.c)
        else()
            set(tus coherence/inv/directory.c coherence/grantreq_queue.c coherence/inv/engine.c coherence/inv/home.c coherence/grant.c coherence/grant_queue.c coherence/reader_pool.c coherence/grant_home.c coherence/rank_u64_map.c coherence/rank_bitset.c)
        endif()
        arts_grant_retention_tu(rel "${retention}")
        list(APPEND tus ${rel})
    elseif(validity STREQUAL "EXCL")
        if(retention STREQUAL "RETAIN")
            set(tus coherence/excl/directory.c coherence/grantreq_queue.c coherence/excl/retain.c coherence/rank_bitset.c)
        else()
            set(tus coherence/excl/directory.c coherence/grantreq_queue.c coherence/excl/purge.c coherence/rank_bitset.c)
        endif()
    elseif(validity STREQUAL "VAL")
        if(read_source STREQUAL "HOME")
            set(tus coherence/val/home.c coherence/grant.c coherence/grant_queue.c coherence/reader_pool.c coherence/grant_home.c coherence/grantreq_queue.c coherence/rank_u64_map.c coherence/rank_bitset.c)
        else()
            set(tus coherence/val/owner.c coherence/grant.c coherence/grant_queue.c coherence/reader_pool.c coherence/grant_owner.c coherence/grantreq_queue.c coherence/rank_u64_map.c coherence/rank_bitset.c)
        endif()
        arts_grant_retention_tu(rel "${retention}")
        list(APPEND tus ${rel})
    endif()
    set(${out} ${tus} PARENT_SCOPE)
endfunction()

# Applies the configuration's compile definitions to <target> (PRIVATE), and
# the CXL store definitions that travel with them.  ARTS_VALIDITY_<validity>
# is always emitted; VAL, INV and EXCL also get ARTS_RETENTION_<retention> and
# ARTS_READ_SOURCE_<read source> (each arm's sources test only the axes that
# change them: EXCL its retention, INV, VAL and the grant plane both).  FLUSH
# has neither axis, so it gets ARTS_VALIDITY_FLUSH alone.
function(arts_apply_protocol target validity retention read_source)
    arts_require_cell(arts_apply_protocol "${validity}" "${retention}"
                      "${read_source}")
    # A call with no declaration in scope is an error, not a warning.  Each arm
    # compiles a different subset of the sources, so a declaration guarded to
    # the wrong set of arms is invisible in the arm that was tested and leaves
    # the others calling through an implicit int -- which silently narrows a
    # pointer or a bool return.  Compilers that still default this to a warning
    # let it accumulate unseen; the ones that do not simply refuse to build.
    target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:C>:-Werror=implicit-function-declaration>)
    target_compile_definitions(${target} PRIVATE ARTS_VALIDITY_${validity}=1)
    # The CXL definitions travel with the protocol ones, by the same route:
    # the runtime is assembled from object libraries that each receive their
    # own definitions, and two TUs of one binary that disagree about
    # ARTS_USE_CXL disagree about a packet layout.  An optional 5th argument
    # names this target's residency; OFF means no CXL store for this target,
    # and no argument means "whatever this tree's own library uses".  A
    # variant always names one, so it can never inherit the tree's.  Targets
    # that name it are self-describing: nothing outside their own definition
    # decides what they compile, which is what lets several configurations
    # coexist in one build.
    if(ARGC GREATER 4)
        set(cxl_residency "${ARGV4}")
    else()
        set(cxl_residency "${ARTS_CXL_TREE_RESIDENCY}")
    endif()
    if(NOT cxl_residency STREQUAL "" AND NOT cxl_residency STREQUAL "OFF")
        if(NOT ARTS_CXL_INCLUDE_DIR)
            message(FATAL_ERROR "${target} names residency ${cxl_residency} but this tree resolved no CXL library")
        endif()
        target_compile_definitions(${target} PRIVATE
            ARTS_USE_CXL=1
            ARTS_CXL_${cxl_residency}=1
            ARTS_CXL_DB_ARENA_SIZE_BYTES=${ARTS_CXL_DB_ARENA_SIZE_BYTES}ULL)
        # Which library the store links: the device's, or the vendored fake
        # whose exit work the runtime replays.
        if(ARTS_CXL_REAL)
            target_compile_definitions(${target} PRIVATE ARTS_CXL_REAL=1)
        endif()
        target_include_directories(${target} SYSTEM PRIVATE ${ARTS_CXL_INCLUDE_DIR})
    endif()
    # The GPU library is assembled from the same CPU object libraries as the
    # CPU one, beside the objects compiled with ARTS_USE_GPU, so the
    # descriptor fields the GPU path adds are part of every target of a tree
    # that builds it: one layout per tree, whichever objects a binary links.
    if(BUILD_CUDA_LIBRARY)
        target_compile_definitions(${target} PRIVATE ARTS_GPU_LAYOUT=1)
    endif()
    if(validity STREQUAL "FLUSH")
        # FLUSH has neither a retention nor a read source: every remote
        # acquire fetches and every remote RW release writes back, so no
        # selection chain branches on either here.
        return()
    endif()
    target_compile_definitions(${target} PRIVATE
        ARTS_READ_SOURCE_${read_source}=1
        ARTS_RETENTION_${retention}=1)
endfunction()

# --- Vendored dependencies inside the installed libraries --------------------
# An application links the runtime and nothing else: `-larts` alone must
# resolve, from either the archive or the shared object.  The vendored
# dependencies are therefore part of the artifact rather than part of a
# consumer's link line, which also makes the artifact's behaviour independent
# of whatever the consumer's host happens to offer under the same names.
#
# Ordering: the archives are produced by an ExternalProject and a subdirectory
# target.  A link edge already implies both, but the archive merge below runs
# as a POST_BUILD step whose inputs the build system cannot see, so each is
# named explicitly.
function(arts_depend_on_vendored target)
    if(TARGET libfabric_ep)
        add_dependencies(${target} libfabric_ep)
    endif()
    if(TARGET mimalloc-static)
        add_dependencies(${target} mimalloc-static)
    endif()
endfunction()

# Makes <target>'s own archive hold one relocatable object: its units, with the
# vendored archives named after it folded in and their symbols localized.  With
# ARTS_RUNTIME_LTO the partial link that makes the object also optimises the
# units as one and writes machine code only.  The static-library rule recreates
# the archive from its objects before POST_BUILD runs, so the merge starts from
# the same inputs on every build instead of compounding -- and the archive holds
# exactly this target's own objects at that moment, which is what the script
# reads its keep-global allowlist from.
function(arts_merge_archive target)
    set(_lto "")
    if(ARTS_RUNTIME_LTO)
        set(_lto "-DMERGE_LTO_COMMAND_FILE=${ARTS_LTO_COMMAND_FILE}")
        set_property(TARGET ${target} PROPERTY JOB_POOL_LINK arts_runtime_lto)
    endif()
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            -DMERGE_AR=${CMAKE_AR}
            -DMERGE_RANLIB=${CMAKE_RANLIB}
            -DMERGE_NM=${CMAKE_NM}
            -DMERGE_LD=${CMAKE_LINKER}
            -DMERGE_OBJCOPY=${CMAKE_OBJCOPY}
            -DMERGE_OBJDUMP=${CMAKE_OBJDUMP}
            -DMERGE_ARCHIVE=$<TARGET_FILE:${target}>
            ${_lto}
            -P ${PROJECT_SOURCE_DIR}/cmake/MergeStaticArchives.cmake
            -- ${ARGN}
        COMMENT "Merging $<TARGET_FILE_NAME:${target}> into one object"
        VERBATIM)
endfunction()

# Folds the vendored archives into <target>'s own archive, so a consumer that
# links its own copy of one of them keeps it.
function(arts_bundle_vendored_archives target)
    if(NOT ARTS_VENDORED_ARCHIVES)
        return()
    endif()
    arts_depend_on_vendored(${target})
    arts_merge_archive(${target} ${ARTS_VENDORED_ARCHIVES})
endfunction()

# An executable linking an installed runtime library is built non-PIE (see
# ARTS_NON_PIE_COMPILE_OPTIONS).  The options reach executables only: a shared
# library or module that links the runtime keeps its own -fPIC, since only the
# executable must load at one address on every rank.  The tree's own programs
# set the options themselves, so only the install side carries them.
function(arts_export_non_pie target)
    set(_exe "$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>")
    target_compile_options(${target} INTERFACE
        "$<INSTALL_INTERFACE:$<${_exe}:${ARTS_NON_PIE_COMPILE_OPTIONS}>>")
    target_link_options(${target} INTERFACE
        "$<INSTALL_INTERFACE:$<${_exe}:${ARTS_NON_PIE_LINK_OPTIONS}>>")
endfunction()

# Embeds the same archives in a shared <target> and keeps their symbols out of
# its dynamic exports: a vendored symbol that stays exported can be interposed
# by a copy in the executable, which would split a library's state between two
# instances of itself.
function(arts_embed_vendored_archives target)
    arts_depend_on_vendored(${target})
    # PRIVATE, not INTERFACE: the archive belongs inside the shared object, not
    # on the line of everything that links it.
    target_link_libraries(${target} PRIVATE arts::libfabric)
    # Both options below are GNU ld / lld spellings, and ELF symbol versioning
    # is the problem only one of them solves.
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        return()
    endif()
    foreach(name IN LISTS ARTS_VENDORED_EXCLUDE_LIBS)
        target_link_options(${target} PRIVATE "LINKER:--exclude-libs,${name}")
    endforeach()
    # libfabric's symbols are version-tagged (fi_getinfo@@FABRIC_1.x) and a
    # version-tagged definition needs its version node declared at this link,
    # which the derived script supplies without hiding anything of ours the way
    # libfabric's own script would.
    target_link_options(${target} PRIVATE
        "LINKER:--version-script=${OFI_VERSION_NODES_MAP}")
endfunction()

# No-hint DB home policy, visible to every libarts compile in this directory
# and its subdirectories (db.c gates its no-hint branch on it; see
# ARTS_NOHINT_DB_HOME at top level).
add_compile_definitions(ARTS_NOHINT_DB_ROUNDROBIN=${_ARTS_NOHINT_DB_RR})

# Module subdirectories — each defines OBJECT library targets
add_subdirectory(core)
add_subdirectory(graph)

# Main source file (main.c lives in core/; scheduler.c is an OBJECT library)
set(ARTS_MAIN_SOURCES "core/main.c")

#
# Standard ARTS Library (always built, no CUDA)
#

# The static library is the substrate every other artifact derives from.
add_library(arts_static STATIC ${ARTS_MAIN_SOURCES})

target_include_directories(arts_static BEFORE PRIVATE
    ${ARTS_BUILD_INTERNAL_INCLUDE_DIR}
    ${ARTS_PUBLIC_INCLUDE_DIR}
    ${ARTS_INTERNAL_INCLUDE_DIR}
)

# Add hwloc include directories if available
if(HWLOC_INCLUDE_DIRS)
    target_include_directories(arts_static PRIVATE ${HWLOC_INCLUDE_DIRS})
endif()

# Add object library contents directly to avoid export issues
target_sources(arts_static PRIVATE
    $<TARGET_OBJECTS:arts_gas>
    $<TARGET_OBJECTS:arts_transport>
    $<TARGET_OBJECTS:arts_counter>
    $<TARGET_OBJECTS:arts_scheduler>
    $<TARGET_OBJECTS:arts_compute>
    $<TARGET_OBJECTS:arts_memory>
    $<TARGET_OBJECTS:arts_sync>
    $<TARGET_OBJECTS:arts_ooo>
    $<TARGET_OBJECTS:arts_regpool>
    $<TARGET_OBJECTS:arts_system>
    $<TARGET_OBJECTS:arts_utils>
    $<TARGET_OBJECTS:arts_graph>
)
if(ARTS_CXL_TREE_RESIDENCY)
    target_sources(arts_static PRIVATE $<TARGET_OBJECTS:arts_cxl>)
    target_link_libraries(arts_static PUBLIC ${ARTS_CXL_LIB_PATH} ${ARTS_CXL_RAPID_LIBS})
endif()

target_link_libraries(arts_static PUBLIC arts_interface)

# The vendored archives are folded into a runtime archive's one object (see
# arts_bundle_vendored_archives), so an installed consumer links only the
# toolchain libraries that object still references, by name: pthread, dl, rt
# and m (libatomic comes from the directory-wide link_libraries).  The build
# tree keeps the vendored targets, which also carry the include directories
# the sources compile against.
set(ARTS_INSTALLED_TOOLCHAIN_LINK ${CMAKE_DL_LIBS})
if(NOT APPLE)
    list(APPEND ARTS_INSTALLED_TOOLCHAIN_LINK rt m)
endif()
list(TRANSFORM ARTS_INSTALLED_TOOLCHAIN_LINK PREPEND "$<INSTALL_INTERFACE:")
list(TRANSFORM ARTS_INSTALLED_TOOLCHAIN_LINK APPEND ">")

target_link_libraries(arts_static PRIVATE
    Threads::Threads
    $<BUILD_INTERFACE:${RT_LIBRARY}>
    $<BUILD_INTERFACE:${M_LIBRARY}>
    $<BUILD_INTERFACE:${HWLOC_LIBRARIES}>
    ${ARTS_INSTALLED_TOOLCHAIN_LINK}
)

# Add macOS framework dependencies for hwloc
if(APPLE AND HWLOC_FOUND)
    target_link_libraries(arts_static PRIVATE "-framework CoreFoundation" "-framework IOKit" "-framework OpenCL")
endif()

target_link_libraries(arts_static PRIVATE $<BUILD_INTERFACE:arts::libfabric>)

arts_apply_protocol(arts_static ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})

arts_bundle_vendored_archives(arts_static)

# Set library properties
set_target_properties(arts_static PROPERTIES
    OUTPUT_NAME arts
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
    EXPORT_NAME static
)
arts_export_non_pie(arts_static)

# Create shared library if requested
if(ARTS_BUILD_SHARED)
    add_library(arts_shared SHARED ${ARTS_MAIN_SOURCES})

    target_include_directories(arts_shared BEFORE PRIVATE
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR}
        ${ARTS_PUBLIC_INCLUDE_DIR}
        ${ARTS_INTERNAL_INCLUDE_DIR}
    )

    # Add hwloc include directories if available
    if(HWLOC_INCLUDE_DIRS)
        target_include_directories(arts_shared PRIVATE ${HWLOC_INCLUDE_DIRS})
    endif()

    # Add object library contents directly to avoid export issues
    target_sources(arts_shared PRIVATE
        $<TARGET_OBJECTS:arts_gas>
        $<TARGET_OBJECTS:arts_transport>
        $<TARGET_OBJECTS:arts_counter>
        $<TARGET_OBJECTS:arts_scheduler>
        $<TARGET_OBJECTS:arts_compute>
        $<TARGET_OBJECTS:arts_memory>
        $<TARGET_OBJECTS:arts_sync>
        $<TARGET_OBJECTS:arts_ooo>
        $<TARGET_OBJECTS:arts_regpool>
        $<TARGET_OBJECTS:arts_system>
        $<TARGET_OBJECTS:arts_utils>
        $<TARGET_OBJECTS:arts_graph>
    )
    if(ARTS_CXL_TREE_RESIDENCY)
        target_sources(arts_shared PRIVATE $<TARGET_OBJECTS:arts_cxl>)
        target_link_libraries(arts_shared PUBLIC ${ARTS_CXL_LIB_PATH} ${ARTS_CXL_RAPID_LIBS})
    endif()

    target_link_libraries(arts_shared PUBLIC arts_interface)

    # Link external dependencies statically into the shared library
    target_link_libraries(arts_shared PRIVATE
        Threads::Threads
        ${RT_LIBRARY}
        ${M_LIBRARY}
        $<BUILD_INTERFACE:${HWLOC_LIBRARIES}>
    )

    arts_embed_vendored_archives(arts_shared)

    # Add macOS framework dependencies for hwloc
    if(APPLE AND HWLOC_FOUND)
        target_link_libraries(arts_shared PRIVATE "-framework CoreFoundation" "-framework IOKit" "-framework OpenCL")
    endif()

    arts_apply_protocol(arts_shared ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})

    # Set library properties
    set_target_properties(arts_shared PROPERTIES
        OUTPUT_NAME arts
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR}
        EXPORT_NAME shared
    )
    arts_export_non_pie(arts_shared)
endif()

#
# CUDA-enabled ARTS Library (built when CUDA available)
#

if(BUILD_CUDA_LIBRARY)
    add_library(arts_cuda_static STATIC ${ARTS_MAIN_SOURCES})

    target_include_directories(arts_cuda_static BEFORE PRIVATE
        ${ARTS_BUILD_INTERNAL_INCLUDE_DIR}
        ${ARTS_PUBLIC_INCLUDE_DIR}
        ${ARTS_INTERNAL_INCLUDE_DIR}
    )

    # Add hwloc include directories if available
    if(HWLOC_INCLUDE_DIRS)
        target_include_directories(arts_cuda_static PRIVATE ${HWLOC_INCLUDE_DIRS})
    endif()

    # Add object library contents directly to avoid export issues
    target_sources(arts_cuda_static PRIVATE
        $<TARGET_OBJECTS:arts_gas>
        $<TARGET_OBJECTS:arts_transport>
        $<TARGET_OBJECTS:arts_counter>
        $<TARGET_OBJECTS:arts_scheduler_gpu>
        $<TARGET_OBJECTS:arts_compute_gpu>
        $<TARGET_OBJECTS:arts_memory_gpu>
        $<TARGET_OBJECTS:arts_sync>
        $<TARGET_OBJECTS:arts_ooo>
        $<TARGET_OBJECTS:arts_regpool>
        $<TARGET_OBJECTS:arts_system>
        $<TARGET_OBJECTS:arts_utils>
        $<TARGET_OBJECTS:arts_gpu>
        $<TARGET_OBJECTS:arts_graph>
    )
    if(ARTS_CXL_TREE_RESIDENCY)
        target_sources(arts_cuda_static PRIVATE $<TARGET_OBJECTS:arts_cxl>)
        target_link_libraries(arts_cuda_static PUBLIC ${ARTS_CXL_LIB_PATH} ${ARTS_CXL_RAPID_LIBS})
    endif()

    target_link_libraries(arts_cuda_static PUBLIC arts_interface)

    # Add CUDA compile definition for this target
    target_compile_definitions(arts_cuda_static PRIVATE ARTS_USE_GPU)

    # Link external dependencies and CUDA libraries
    target_link_libraries(arts_cuda_static PRIVATE
        Threads::Threads
        $<BUILD_INTERFACE:${RT_LIBRARY}>
        $<BUILD_INTERFACE:${M_LIBRARY}>
        $<BUILD_INTERFACE:${HWLOC_LIBRARIES}>
        ${ARTS_INSTALLED_TOOLCHAIN_LINK}
        CUDA::cudart
        CUDA::cuda_driver
        CUDA::cublas
    )

    # Add macOS framework dependencies for hwloc
    if(APPLE AND HWLOC_FOUND)
        target_link_libraries(arts_cuda_static PRIVATE "-framework CoreFoundation" "-framework IOKit" "-framework OpenCL")
    endif()

    arts_bundle_vendored_archives(arts_cuda_static)

    arts_apply_protocol(arts_cuda_static ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})

    # Set library properties
    set_target_properties(arts_cuda_static PROPERTIES
        OUTPUT_NAME arts_cuda
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR}
        EXPORT_NAME cuda_static
    )
    arts_export_non_pie(arts_cuda_static)

    # Create shared CUDA library if requested
    if(ARTS_BUILD_SHARED)
        add_library(arts_cuda_shared SHARED ${ARTS_MAIN_SOURCES})

        target_include_directories(arts_cuda_shared BEFORE PRIVATE
            ${ARTS_BUILD_INTERNAL_INCLUDE_DIR}
            ${ARTS_PUBLIC_INCLUDE_DIR}
            ${ARTS_INTERNAL_INCLUDE_DIR}
        )

        # Add hwloc include directories if available
        if(HWLOC_INCLUDE_DIRS)
            target_include_directories(arts_cuda_shared PRIVATE ${HWLOC_INCLUDE_DIRS})
        endif()

        # Add object library contents directly to avoid export issues
        target_sources(arts_cuda_shared PRIVATE
            $<TARGET_OBJECTS:arts_gas>
            $<TARGET_OBJECTS:arts_transport>
            $<TARGET_OBJECTS:arts_counter>
            $<TARGET_OBJECTS:arts_scheduler_gpu>
            $<TARGET_OBJECTS:arts_compute_gpu>
            $<TARGET_OBJECTS:arts_memory_gpu>
            $<TARGET_OBJECTS:arts_sync>
            $<TARGET_OBJECTS:arts_ooo>
            $<TARGET_OBJECTS:arts_regpool>
            $<TARGET_OBJECTS:arts_system>
            $<TARGET_OBJECTS:arts_utils>
            $<TARGET_OBJECTS:arts_gpu>
            $<TARGET_OBJECTS:arts_graph>
        )
        if(ARTS_CXL_TREE_RESIDENCY)
            target_sources(arts_cuda_shared PRIVATE $<TARGET_OBJECTS:arts_cxl>)
            target_link_libraries(arts_cuda_shared PUBLIC ${ARTS_CXL_LIB_PATH} ${ARTS_CXL_RAPID_LIBS})
        endif()

        target_link_libraries(arts_cuda_shared PUBLIC arts_interface)

        # Add CUDA compile definition for this target
        target_compile_definitions(arts_cuda_shared PRIVATE ARTS_USE_GPU)

        # Link external dependencies and CUDA libraries
        target_link_libraries(arts_cuda_shared PRIVATE
            Threads::Threads
            ${RT_LIBRARY}
            ${M_LIBRARY}
            $<BUILD_INTERFACE:${HWLOC_LIBRARIES}>
            CUDA::cudart
            CUDA::cuda_driver
            CUDA::cublas
        )

        arts_embed_vendored_archives(arts_cuda_shared)

        # Add macOS framework dependencies for hwloc
        if(APPLE AND HWLOC_FOUND)
            target_link_libraries(arts_cuda_shared PRIVATE "-framework CoreFoundation" "-framework IOKit" "-framework OpenCL")
        endif()

        arts_apply_protocol(arts_cuda_shared ${ARTS_VALIDITY} ${ARTS_RETENTION} ${ARTS_READ_SOURCE})

        # Set library properties
        set_target_properties(arts_cuda_shared PROPERTIES
            OUTPUT_NAME arts_cuda
            VERSION ${PROJECT_VERSION}
            SOVERSION ${PROJECT_VERSION_MAJOR}
            EXPORT_NAME cuda_shared
        )
        arts_export_non_pie(arts_cuda_shared)
    endif()
endif()

# --- Per-protocol variant libraries (benchmark tree only) ---------------------
# Build a full arts static lib for one (validity, retention, read source).  The
# protocol-independent sources are gathered from the CPU object-lib targets
# (their compiled objects cannot be reused — each variant needs its own protocol
# defines), the coherence MODEL TUs are swapped for this variant's, and the
# defines are applied per-target.
if(ARTS_BUILD_BENCHMARKS)
    set(_ARTS_VARIANT_OBJLIBS
        arts_compute arts_memory arts_sync arts_ooo arts_regpool arts_scheduler
        arts_transport arts_gas arts_system arts_utils arts_counter arts_graph)
    if(TARGET arts_cxl)
        list(APPEND _ARTS_VARIANT_OBJLIBS arts_cxl)
    endif()
    # Every TU some cell's model selection names is variant-specific: a
    # variant drops all of them from the object libraries' sources and adds
    # back exactly its own cell's.
    set(_ARTS_MODEL_TUS_ALL "")
    foreach(_cell "FLUSH;RETAIN;OWNER" "INV;RETAIN;OWNER" "INV;RETAIN;HOME"
                  "INV;PURGE;HOME" "EXCL;RETAIN;OWNER" "EXCL;PURGE;HOME"
                  "VAL;RETAIN;HOME" "VAL;PURGE;HOME" "VAL;RETAIN;OWNER")
        arts_coherence_model_tus(_tus ${_cell})
        list(APPEND _ARTS_MODEL_TUS_ALL ${_tus})
    endforeach()
    list(REMOVE_DUPLICATES _ARTS_MODEL_TUS_ALL)

    # Applies variant <suffix>'s cell to <target>: every translation unit
    # linked into a variant's executable is compiled for that variant's cell,
    # never for the tree's.
    function(arts_apply_variant_protocol target suffix)
        get_property(cell GLOBAL PROPERTY ARTS_VARIANT_CELL_${suffix})
        if(NOT cell)
            message(FATAL_ERROR "no ARTS variant named ${suffix}")
        endif()
        arts_apply_protocol(${target} ${cell})
    endfunction()

    function(arts_variant suffix validity retention read_source)
        arts_require_cell(arts_variant "${validity}" "${retention}"
                          "${read_source}")
        # Optional 5th argument: the residency this variant's store uses.  A
        # variant that names one compiles the cxl module; every other variant
        # passes OFF and never sees it -- including in a CXL tree, where the
        # tree's own residency must not leak into the FLUSH variant or any
        # other arm.  (ARGC counts the declared parameters too.)
        set(cxl_residency "OFF")
        if(ARGC GREATER 4)
            set(cxl_residency "${ARGV4}")
        endif()
        # Gather all protocol-independent sources (absolute paths) from the
        # object libs, dropping every TU some cell's model selection names
        # (_ARTS_MODEL_TUS_ALL), which is variant-specific.
        set(srcs "${CMAKE_CURRENT_SOURCE_DIR}/core/main.c")
        foreach(lib ${_ARTS_VARIANT_OBJLIBS})
            get_target_property(lsrcs ${lib} SOURCES)
            get_target_property(ldir  ${lib} SOURCE_DIR)
            foreach(s ${lsrcs})
                if(IS_ABSOLUTE "${s}")
                    set(abs "${s}")
                else()
                    set(abs "${ldir}/${s}")
                endif()
                file(RELATIVE_PATH rel "${CMAKE_CURRENT_SOURCE_DIR}/core" "${abs}")
                if(abs MATCHES "/core/cxl/")
                    # The store is a per-variant choice like the protocol, so a
                    # variant that does not name it must not compile it.
                    list(APPEND cxl_srcs "${abs}")
                elseif(NOT rel IN_LIST _ARTS_MODEL_TUS_ALL)
                    list(APPEND srcs "${abs}")
                endif()
            endforeach()
        endforeach()
        # add this variant's coherence model TUs
        arts_coherence_model_tus(model "${validity}" "${retention}"
                                 "${read_source}")
        foreach(tu ${model})
            list(APPEND srcs "${CMAKE_CURRENT_SOURCE_DIR}/core/${tu}")
        endforeach()

        if(NOT cxl_residency STREQUAL "OFF")
            if(NOT cxl_srcs)
                message(FATAL_ERROR
                        "arts_variant(${suffix} ... ${cxl_residency}) names a "
                        "residency, but no cxl translation unit was gathered")
            endif()
            list(APPEND srcs ${cxl_srcs})
        endif()

        add_library(arts_static_${suffix} STATIC ${srcs})
        target_include_directories(arts_static_${suffix} BEFORE PRIVATE
            ${ARTS_BUILD_INTERNAL_INCLUDE_DIR}
            ${ARTS_PUBLIC_INCLUDE_DIR}
            ${ARTS_INTERNAL_INCLUDE_DIR})
        if(HWLOC_INCLUDE_DIRS)
            target_include_directories(arts_static_${suffix} PRIVATE ${HWLOC_INCLUDE_DIRS})
        endif()
        target_link_libraries(arts_static_${suffix} PUBLIC arts_interface)
        target_link_libraries(arts_static_${suffix} PRIVATE
            Threads::Threads ${RT_LIBRARY} ${M_LIBRARY}
            $<BUILD_INTERFACE:${HWLOC_LIBRARIES}>)
        if(ARTS_MALLOC STREQUAL "mimalloc")
            target_link_libraries(arts_static_${suffix} PRIVATE mimalloc-static)
        endif()
        # regpool.c (gathered from arts_regpool) includes fabric headers and
        # the static lib resolves fi_* symbols from libfabric.
        target_link_libraries(arts_static_${suffix} PRIVATE arts::libfabric)
        set_property(GLOBAL APPEND PROPERTY ARTS_VARIANTS ${suffix})
        set_property(GLOBAL PROPERTY ARTS_VARIANT_CELL_${suffix}
                     "${validity}" "${retention}" "${read_source}"
                     "${cxl_residency}")
        arts_apply_variant_protocol(arts_static_${suffix} ${suffix})
        if(NOT cxl_residency STREQUAL "OFF")
            target_link_libraries(arts_static_${suffix} PRIVATE ${ARTS_CXL_LIB_PATH} ${ARTS_CXL_RAPID_LIBS})
        endif()
        # A variant's executable links the vendored libraries itself; its own
        # units are merged only where they carry bytecode, which must not
        # reach that link.
        if(ARTS_RUNTIME_LTO)
            arts_merge_archive(arts_static_${suffix})
        endif()
    endfunction()

    # A variant is named <memory model>_<validity>_<retention>_<read source>,
    # with _cxl_<residency> for a CXL store; the FLUSH variant, which has
    # neither a retention nor a read source, is named cdag_flush and passes
    # the defaults.  Under EXCL the retention fixes the read source: HOME with
    # PURGE, OWNER with RETAIN.
    arts_variant(ocr_val_retain_home    VAL   RETAIN HOME)
    arts_variant(ocr_val_retain_owner   VAL   RETAIN OWNER)
    arts_variant(ocr_val_purge_home     VAL   PURGE  HOME)
    arts_variant(ocr_excl_purge_home    EXCL  PURGE  HOME)
    arts_variant(ocr_excl_retain_owner  EXCL  RETAIN OWNER)
    arts_variant(ocr_inv_retain_home    INV   RETAIN HOME)
    arts_variant(ocr_inv_retain_owner   INV   RETAIN OWNER)
    arts_variant(ocr_inv_purge_home     INV   PURGE  HOME)
    arts_variant(cdag_flush             FLUSH RETAIN OWNER)

    # The two CXL entries of the EXCL·PURGE·HOME cell: one variable changes
    # against that cell's own variant -- where a block's bytes rest -- so the
    # three axes are shared with it.  Always built: the library they link is
    # the vendored fake unless ARTS_CXL_REAL names the device's.
    arts_variant(ocr_excl_purge_home_cxl_staged EXCL PURGE HOME STAGED)
    arts_variant(ocr_excl_purge_home_cxl_direct EXCL PURGE HOME DIRECT)
endif()

# Link mimalloc-static when selected.  The OBJECT library arts_utils needs
# the include dir at compile time (for malloc.c's #include <mimalloc.h>);
# target_link_libraries on an OBJECT target propagates INTERFACE properties
# (include dirs) to its compilation unit without introducing a link dep.
if(ARTS_MALLOC STREQUAL "mimalloc")
    target_link_libraries(arts_utils PRIVATE mimalloc-static)
    target_link_libraries(arts_static PRIVATE $<BUILD_INTERFACE:mimalloc-static>)
    if(ARTS_BUILD_SHARED)
        target_link_libraries(arts_shared PRIVATE mimalloc-static)
    endif()
    if(BUILD_CUDA_LIBRARY)
        target_link_libraries(arts_cuda_static PRIVATE $<BUILD_INTERFACE:mimalloc-static>)
        if(ARTS_BUILD_SHARED)
            target_link_libraries(arts_cuda_shared PRIVATE mimalloc-static)
        endif()
    endif()
endif()

# arts_static with the flush-recording adapter in place of its own: the same
# objects, the same link interface and the same vendored bundle, so a test that
# links it runs the runtime under test and differs only in what the adapter
# records.
if(TARGET arts_cxl_flush_recorder)
    add_library(arts_static_cxl_flush_recorder STATIC EXCLUDE_FROM_ALL
                ${ARTS_MAIN_SOURCES})
    get_target_property(_arts_rec_srcs arts_static SOURCES)
    list(REMOVE_ITEM _arts_rec_srcs ${ARTS_MAIN_SOURCES}
         "$<TARGET_OBJECTS:arts_cxl>")
    target_sources(arts_static_cxl_flush_recorder PRIVATE ${_arts_rec_srcs}
                   $<TARGET_OBJECTS:arts_cxl_flush_recorder>)
    foreach(_arts_rec_prop INCLUDE_DIRECTORIES COMPILE_DEFINITIONS
                           COMPILE_OPTIONS LINK_LIBRARIES
                           INTERFACE_LINK_LIBRARIES)
        get_target_property(_arts_rec_val arts_static ${_arts_rec_prop})
        if(_arts_rec_val)
            set_property(TARGET arts_static_cxl_flush_recorder
                         PROPERTY ${_arts_rec_prop} "${_arts_rec_val}")
        endif()
    endforeach()
    arts_bundle_vendored_archives(arts_static_cxl_flush_recorder)
endif()

# The same names the installed package exports.
add_library(ARTS::static ALIAS arts_static)
if(ARTS_BUILD_SHARED)
    add_library(ARTS::shared ALIAS arts_shared)
endif()
if(BUILD_CUDA_LIBRARY)
    add_library(ARTS::cuda_static ALIAS arts_cuda_static)
    if(ARTS_BUILD_SHARED)
        add_library(ARTS::cuda_shared ALIAS arts_cuda_shared)
    endif()
endif()
