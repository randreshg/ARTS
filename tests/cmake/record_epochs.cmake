# Checks the capture epochs of a PERIODIC counter in a run's rank files:
#   cmake -DRECORD_DIR=<folder> -P record_epochs.cmake -- <NAME> <slack_ms>
#         <late_first>
# Every rank file reads the one capture_epoch0_ns, the instant the run's epochs
# count from.  In each of them the history of counter NAME has an entry, its
# epochs rise and start above 0, and its last epoch names an instant,
# capture_epoch0_ns plus that many capture intervals, from one interval and
# slack_ms before the rank's t0_synced_ns to slack_ms after it: the rank's last
# capture was due within an interval of its shutdown point, and the slack is
# for a capture thread that ran late.  In the file of a rank other than 0 the
# first epoch is late_first or more: with late_first above 0 the run held those
# ranks before their threads ran, and a rank that numbered its epochs from its
# own start would begin near 1 and end that hold short of its shutdown point.
# Every check is made, and every failure named, before it fails.
if(NOT DEFINED RECORD_DIR)
    message(FATAL_ERROR "record_epochs: -DRECORD_DIR= is required")
endif()
get_filename_component(RECORD_DIR "${RECORD_DIR}" ABSOLUTE)
set(_args "")
set(_seen FALSE)
math(EXPR _last "${CMAKE_ARGC} - 1")
foreach(_i RANGE 0 ${_last})
    if(_seen)
        list(APPEND _args "${CMAKE_ARGV${_i}}")
    elseif(CMAKE_ARGV${_i} STREQUAL "--")
        set(_seen TRUE)
    endif()
endforeach()
list(LENGTH _args _argc)
if(NOT _argc EQUAL 3)
    message(FATAL_ERROR
            "record_epochs: expected <NAME> <slack_ms> <late_first> after --")
endif()
list(GET _args 0 _name)
list(GET _args 1 _slack_ms)
list(GET _args 2 _late_first)
if(NOT _slack_ms MATCHES "^[0-9]+$" OR NOT _late_first MATCHES "^[0-9]+$")
    message(FATAL_ERROR
            "record_epochs: slack_ms '${_slack_ms}', late_first '${_late_first}'")
endif()
math(EXPR _slack "${_slack_ms} * 1000000")

file(GLOB _all RELATIVE "${RECORD_DIR}" "${RECORD_DIR}/n*.json")
set(_ranks "")
foreach(_f IN LISTS _all)
    if(_f MATCHES "^n([0-9]+)\\.json$")
        list(APPEND _ranks ${CMAKE_MATCH_1})
    endif()
endforeach()
list(LENGTH _ranks _n)
if(_n EQUAL 0)
    message(FATAL_ERROR "record_epochs: no rank file in ${RECORD_DIR}")
endif()
list(SORT _ranks COMPARE NATURAL)

set(_bad "")
set(_base "")
foreach(_r IN LISTS _ranks)
    file(READ "${RECORD_DIR}/n${_r}.json" _json)
    set(_meta_ok TRUE)
    foreach(_k capture_epoch0_ns t0_synced_ns captureInterval)
        string(JSON _v_${_k} ERROR_VARIABLE _err GET "${_json}" metadata ${_k})
        if(_err)
            list(APPEND _bad "n${_r}.json's metadata has no ${_k}")
            set(_meta_ok FALSE)
        endif()
    endforeach()
    if(NOT _meta_ok)
        continue()
    endif()
    if(_base STREQUAL "")
        set(_base ${_v_capture_epoch0_ns})
        set(_base_rank ${_r})
    elseif(NOT _v_capture_epoch0_ns STREQUAL _base)
        string(CONCAT _m "rank ${_r} counts its epochs from "
               "${_v_capture_epoch0_ns}, rank ${_base_rank} from ${_base}")
        list(APPEND _bad "${_m}")
        continue()
    endif()

    string(JSON _len ERROR_VARIABLE _err
           LENGTH "${_json}" counters ${_name} captureHistory)
    if(_err OR _len EQUAL 0)
        list(APPEND _bad "n${_r}.json has no capture of ${_name}")
        continue()
    endif()
    set(_prev 0)
    set(_rising TRUE)
    math(EXPR _last_i "${_len} - 1")
    foreach(_i RANGE 0 ${_last_i})
        string(JSON _e GET "${_json}" counters ${_name} captureHistory ${_i} 0)
        if(NOT _e GREATER _prev)
            set(_rising FALSE)
        endif()
        if(_i EQUAL 0)
            set(_first ${_e})
        endif()
        set(_prev ${_e})
    endforeach()
    if(NOT _rising)
        list(APPEND _bad
             "rank ${_r}'s epochs of ${_name} do not rise from above 0")
        continue()
    endif()
    if(NOT _r EQUAL 0 AND _first LESS _late_first)
        string(CONCAT _m "rank ${_r}'s first epoch of ${_name} is ${_first}, "
               "below ${_late_first}")
        list(APPEND _bad "${_m}")
        continue()
    endif()
    math(EXPR _interval "${_v_captureInterval} * 1000000")
    math(EXPR _due "${_v_capture_epoch0_ns} + ${_prev} * ${_interval}")
    math(EXPR _lo "${_v_t0_synced_ns} - ${_interval} - ${_slack}")
    math(EXPR _hi "${_v_t0_synced_ns} + ${_slack}")
    math(EXPR _off_us "(${_due} - ${_v_t0_synced_ns}) / 1000")
    if(_due LESS _lo OR _due GREATER _hi)
        string(CONCAT _m "rank ${_r}'s last epoch ${_prev} of ${_name} names "
               "an instant ${_off_us} us from its shutdown point")
        list(APPEND _bad "${_m}")
    else()
        message(STATUS "record_epochs: rank ${_r}: ${_len} capture(s), "
                "epochs ${_first} to ${_prev}, the last due ${_off_us} us from "
                "its shutdown point")
    endif()
endforeach()
if(_bad)
    list(JOIN _bad "; " _bad)
    message(FATAL_ERROR "record_epochs: ${_bad}")
endif()
message(STATUS "record_epochs: ${_n} rank(s) count their epochs from ${_base}")
