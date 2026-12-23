#!/usr/bin/env bash
# Fails when runtime source under <root>/libs prints around the runtime's
# message macros (ARTS_ERROR, ARTS_WARN, ARTS_INFO, ARTS_DEBUG).
#
# The macros give a message its level, which decides the builds it exists in,
# its rank and thread, and one write of the whole line.  A call is one of the
# names below followed by "(" and not preceded by an identifier character, "."
# or "->": the C library's and the system's ways to a stream or a descriptor,
# and the helpers the macros are made of.  Comment lines are skipped.  Every
# allowed site must still be present, so a stale entry fails too.
set -u
root=${1:?usage: check_no_raw_print.sh <source root>}
cd "$root" || exit 2

names='v?f?printf|v?dprintf|f?puts|f?putc|putchar|fwrite|perror|psignal|psiginfo|writev?|backtrace_symbols_fd|arts_print_line|arts_write_all|arts_write_once|arts_write_bounded'
call="(^|[^A-Za-z0-9_.>])(${names})[[:space:]]*\\("

allow_files=(
  # The macros and the helpers themselves.
  libs/include/internal/arts/system/print.h
  # The writer of the counter record's files.
  libs/src/core/counter/json.c
)

# "<path>|<line without surrounding blanks and a continuing backslash>".
allow_lines=(
  # The counter record's file.
  "libs/src/core/counter/counter.c|(void)fputc('\\n', f->fp);"
  # arts_printf: the program's own output, on stdout.
  'libs/src/core/utils/diag.c|printf(" [%u] ", arts_global_rank_id);'
  'libs/src/core/utils/diag.c|int written = vprintf(format, arglist);'
  # The [E2E] and [SHUTDOWN] marker: one form for every runtime a harness
  # reads, and a fault's end writes it inside the fault's handler.
  'libs/src/core/system/shutdown.c|arts_write_all(STDERR_FILENO, buf, n);'
  # The watchdog's line and the startup bound's: signal handlers, and a stderr
  # nobody drains must not hold the end.
  'libs/src/core/system/shutdown.c|arts_write_bounded(line, n);'
  # ARTS_MESH_FAILED: the same bound.
  'libs/src/core/transport/socket.c|arts_write_bounded(line, arts_mesh_format_line('
  'libs/src/core/transport/socket.c|arts_write_bounded(line, arts_mesh_format_line(line, sizeof(line), -1,'
  # The crash and kill lines and their backtrace: signal handlers.
  'libs/src/core/system/signals.c|arts_write_once(buf, n);'
  'libs/src/core/system/signals.c|backtrace_symbols_fd(frames, depth, STDERR_FILENO);'
  # The allocator's error: inside the allocator, its locks possibly held.
  'libs/src/core/memory/regpool.c|arts_write_once(b, n);'
  'libs/src/core/memory/regpool.c|backtrace_symbols_fd(frames, backtrace(frames, 32), STDERR_FILENO);'
  # The spawner's own macros: it is no rank and no runtime thread.
  'libs/src/core/transport/spawner.c|arts_print_line("[ARTS] spawner: " format "\n", ##__VA_ARGS__)'
  'libs/src/core/transport/spawner.c|arts_print_line(ARTS_CLR_DIM'
  # A signal's name, to a remote rank's pipe.
  'libs/src/core/transport/spawner.c|(void)!write(lifelines[i], line, (size_t)line_length);'
  # The pool's report, in Debug builds alone: a table into the stream its
  # caller names, and at the end from one buffer.
  'libs/src/core/memory/regpool.c|fprintf(out,'
  'libs/src/core/memory/regpool.c|fprintf(out, "[REGPOOL] direct placement:");'
  'libs/src/core/memory/regpool.c|fprintf(out, " interleaved=%u/%zu", direct_ileave_count,'
  'libs/src/core/memory/regpool.c|fprintf(out, " unplaced=%u/%zu", direct_node_count[b],'
  'libs/src/core/memory/regpool.c|fprintf(out, " node%u=%u/%zu", b, direct_node_count[b],'
  'libs/src/core/memory/regpool.c|fprintf(out, "\n");'
  'libs/src/core/memory/regpool.c|fprintf(out, "[REGPOOL] no arena allocator: pass-through allocation\n");'
  'libs/src/core/memory/regpool.c|arts_write_all(STDERR_FILENO, skipped, sizeof(skipped) - 1);'
  'libs/src/core/memory/regpool.c|arts_write_all(STDERR_FILENO, buf, len);'
)

declare -A allowed=()
for e in "${allow_lines[@]}"; do allowed["$e"]=0; done
declare -A file_ok=()
for f in "${allow_files[@]}"; do file_ok["$f"]=1; done

bad=0
while IFS= read -r hit; do
  f=${hit%%:*}
  rest=${hit#*:}
  n=${rest%%:*}
  line=${rest#*:}
  [[ -n ${file_ok[$f]+x} ]] && continue
  [[ $line =~ ^[[:space:]]*(\*|//|/\*) ]] && continue
  t=${line%\\}
  t=${t#"${t%%[![:space:]]*}"}
  t=${t%"${t##*[![:space:]]}"}
  if [[ -n ${allowed["$f|$t"]+x} ]]; then
    allowed["$f|$t"]=1
    continue
  fi
  echo "  $f:$n: $t"
  bad=1
done < <(grep -rnE --include='*.c' --include='*.h' --include='*.cu' \
           --include='*.cuh' --include='*.cpp' --include='*.hpp' "$call" libs | sort)

if [[ $bad -ne 0 ]]; then
  echo "FAIL runtime_no_raw_print: runtime source prints around its macros" \
       "(use ARTS_ERROR/ARTS_WARN/ARTS_INFO/ARTS_DEBUG)"
  exit 1
fi
for e in "${allow_lines[@]}"; do
  if [[ ${allowed["$e"]} -eq 0 ]]; then
    echo "  $e"
    bad=1
  fi
done
if [[ $bad -ne 0 ]]; then
  echo "FAIL runtime_no_raw_print: the allowed lines above changed or moved"
  exit 1
fi
echo "PASS runtime_no_raw_print: ${#allow_lines[@]} allowed lines"
