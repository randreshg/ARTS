/******************************************************************************
** This material was prepared as an account of work sponsored by an agency   **
** of the United States Government.  Neither the United States Government    **
** nor the United States Department of Energy, nor Battelle, nor any of      **
** their employees, nor any jurisdiction or organization that has cooperated **
** in the development of these materials, makes any warranty, express or     **
** implied, or assumes any legal liability or responsibility for the accuracy,*
** completeness, or usefulness or any information, apparatus, product,       **
** software, or process disclosed, or represents that its use would not      **
** infringe privately owned rights.                                          **
**                                                                           **
** Reference herein to any specific commercial product, process, or service  **
** by trade name, trademark, manufacturer, or otherwise does not necessarily **
** constitute or imply its endorsement, recommendation, or favoring by the   **
** United States Government or any agency thereof, or Battelle Memorial      **
** Institute. The views and opinions of authors expressed herein do not      **
** necessarily state or reflect those of the United States Government or     **
** any agency thereof.                                                       **
**                                                                           **
**                      PACIFIC NORTHWEST NATIONAL LABORATORY                **
**                                  operated by                              **
**                                    BATTELLE                               **
**                                     for the                               **
**                      UNITED STATES DEPARTMENT OF ENERGY                   **
**                         under Contract DE-AC05-76RL01830                  **
**                                                                           **
** Copyright 2019 Battelle Memorial Institute                                **
** Licensed under the Apache License, Version 2.0 (the "License");           **
** you may not use this file except in compliance with the License.          **
** You may obtain a copy of the License at                                   **
**                                                                           **
**    https://www.apache.org/licenses/LICENSE-2.0                            **
**                                                                           **
** Unless required by applicable law or agreed to in writing, software       **
** distributed under the License is distributed on an "AS IS" BASIS, WITHOUT **
** WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the  **
** License for the specific language governing permissions and limitations   **
******************************************************************************/
#include "arts/system/config.h"

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/wait.h>
#include <unistd.h>

#include "arts.h"
#include "arts/gas/route_table.h" /* COLLISION_RESOLVES */
#include "arts/runtime.h"         /* arts_scheduler_loop_count */
#include "arts/system/print.h"
#include "arts/utils/malloc.h"

static char *extract_nodelist_lsf(const char *envr, int stride,
                                  unsigned int *cnt) {
  char *lsf_nodes;
  char *res_string;
  char *last;
  int ele = 0;
  lsf_nodes = getenv(envr);
  if (lsf_nodes == NULL) {
    *cnt = 0; /* define the out-param on every path so callers never read
                 garbage */
    return NULL;
  }
  if (stride <= 0) {
    stride = 1;
  }
  unsigned int nodes_str_len = strlen(lsf_nodes) + 1;
  char *node_list = (char *)arts_malloc(sizeof(char) * nodes_str_len);
  /* getenv's string must not be modified; strtok writes into its input. */
  char *tokens = (char *)arts_malloc(nodes_str_len);
  memcpy(tokens, lsf_nodes, nodes_str_len);
  unsigned int count = 0;
  unsigned int list_str_length = 0;
  last = res_string = strtok(tokens, " ");
  while (res_string) {
    res_string = strtok(NULL, " ");
    ele++;
    if (res_string && strcmp(res_string, last) != 0 && !(ele % stride)) {
      unsigned int res_len = strlen(res_string);
      memcpy(&node_list[list_str_length], res_string, res_len + 1);
      list_str_length += strlen(res_string);
      node_list[list_str_length++] = ',';
      last = res_string;
      count++;
    }
  }
  /* The loop appends "<host>," for each distinct non-first token, so
   * list_str_length is 0 when nothing was appended (e.g. a single host, the
   * common 1-node case).  Strip the trailing ',' only when one exists;
   * otherwise terminate at index 0 (an unsigned (0-1) index would be a wild
   * OOB write). */
  if (list_str_length > 0) {
    node_list[list_str_length - 1] = '\0';
  } else {
    node_list[0] = '\0';
  }
  arts_free(tokens);
  *cnt = count;
  return node_list;
}

struct arts_config_variable_s *
arts_config_find_variable(struct arts_config_variable_s **head,
                          const char *string) {
  struct arts_config_variable_s *found = NULL;
  struct arts_config_variable_s *last = NULL;
  struct arts_config_variable_s *next = *head;

  while (next != NULL) {
    if (strcmp(string, next->variable) == 0) {
      found = next;
      break;
    }
    last = next;
    next = next->next;
  }

  char *overide = getenv(string);
  if (overide) {
    unsigned int size = strlen(overide);
    /* value[] is a flexible array and the copy below writes size+1 bytes
     * (including the terminating NUL), so the allocation must reserve size+1
     * (not size) trailing bytes. */
    struct arts_config_variable_s *new_var =
        (struct arts_config_variable_s *)arts_malloc(
            sizeof(struct arts_config_variable_s) + size + 1);

    new_var->size = size;
    /* Default the link to NULL so the not-found / append case below leaves a
     * well-formed tail; the found case overwrites it with next->next. */
    new_var->next = NULL;
    /* variable[] is a fixed char[255]; bound the name copy so an over-long key
     * cannot overflow it. */
    size_t name_len = strlen(string);
    if (name_len >= sizeof(new_var->variable)) {
      name_len = sizeof(new_var->variable) - 1;
    }
    memcpy(new_var->variable, string, name_len);
    new_var->variable[name_len] = '\0';
    memcpy(new_var->value, overide, size + 1);

    if (next) {
      /* Found: splice the replacement in place of `next`. */
      new_var->next = next->next;
      if (last) {
        last->next = new_var;
      } else {
        *head = new_var;
      }
      arts_free(next);
    } else if (last) {
      /* Not found, non-empty list: append as the new tail (next stays NULL). */
      last->next = new_var;
    } else {
      /* Not found, empty list: prepend. */
      *head = new_var;
    }
    return new_var;
  }
  return found;
}

/* Drops every blank (space or tab) from a key or value. */
static void remove_white_spaces(char *str) {
  char *write = str;
  char *read = str;
  do {
    if (*read != ' ' && *read != '\t') {
      *write++ = *read;
    }
  } while (*read++);
}

/* getline(3) whose line buffer comes from the runtime allocator, so it is
 * released with arts_free like every other runtime allocation. */
static ssize_t config_getline(char **line, size_t *cap, FILE *stream) {
  size_t len = 0;
  int c;
  while ((c = getc(stream)) != EOF) {
    if (len + 2 > *cap) {
      size_t grown = *cap ? 2 * *cap : 128;
      *line = (char *)arts_realloc(*line, grown);
      *cap = grown;
    }
    (*line)[len++] = (char)c;
    if (c == '\n') {
      break;
    }
  }
  if (len == 0) {
    return -1;
  }
  (*line)[len] = '\0';
  return (ssize_t)len;
}

struct arts_config_variable_s *arts_config_get_variables(FILE *config) {
  char *line = NULL;
  size_t len = 0;
  ssize_t read;
  char *var;
  char *val;
  int size;
  struct arts_config_variable_s *c_var;
  struct arts_config_variable_s *head = NULL;
  struct arts_config_variable_s *next = NULL;

  while ((read = config_getline(&line, &len, config)) != -1) {
    var = strtok(line, "=");
    val = strtok(NULL, "=");

    if (val != NULL) {
      size = (int)strlen(val);
      /* The line's end, "\n" or "\r\n", is no part of the value. */
      while (size > 0 && (val[size - 1] == '\n' || val[size - 1] == '\r')) {
        val[--size] = '\0';
      }

      /* value[] holds size bytes plus the terminating NUL. */
      c_var = (struct arts_config_variable_s *)arts_malloc(
          sizeof(struct arts_config_variable_s) + size + 1);
      c_var->size = size;

      /* A name longer than the field is cut, never left unterminated. */
      strncpy(c_var->variable, var, sizeof(c_var->variable) - 1);
      c_var->variable[sizeof(c_var->variable) - 1] = '\0';
      memcpy(c_var->value, val, (unsigned int)size + 1);

      remove_white_spaces(c_var->variable);
      remove_white_spaces(c_var->value);

      c_var->next = NULL;

      if (next != NULL) {
        next->next = c_var;
      } else {
        head = c_var;
      }
      next = c_var;
    }
  }
  arts_free(line);
  return head;
}

char *arts_config_make_new_var(const char *var) {
  char *new_var;
  unsigned int size;
  size = strlen(var);
  new_var = (char *)arts_malloc(size + 1);
  strncpy(new_var, var, size);
  new_var[size] = '\0';
  return new_var;
}

char *arts_config_get_slurm_hostname(char *name, char *digit_sample,
                                     unsigned int value) {
  unsigned int length = strlen(name);
  unsigned int digit_length = strlen(digit_sample);
  /* The sample fixes the minimum width (zero-padded lists keep their
     padding), but an unpadded range that crosses a digit-width boundary
     (e.g. 8..12) must widen per element — truncating to the sample's width
     would drop high-order digits. */
  unsigned int value_digits = 1;
  for (unsigned int v = value; v >= 10; v /= 10) {
    value_digits++;
  }
  if (value_digits > digit_length) {
    digit_length = value_digits;
  }
  unsigned int name_length = length + digit_length + 1;
  char *out_name = (char *)arts_malloc(name_length);

  strncpy(out_name, name, length);

  for (unsigned int i = digit_length; i > 0; i--) {
    out_name[length + i - 1] = (char)('0' + (value % 10));
    value /= 10;
  }

  out_name[name_length - 1] = '\0';
  return out_name;
}

// Helper: Check if string contains only digits
static bool arts_config_is_all_digits(const char *str) {
  if (!str || !*str) {
    return false;
  }
  while (*str) {
    if (!isdigit(*str)) {
      return false;
    }
    str++;
  }
  return true;
}

/* Decimal digits only (no sign, space or trailing text) whose value is at
 * most `max`. */
static bool config_parse_decimal(const char *text, uint64_t max,
                                 uint64_t *out) {
  if (text[0] < '0' || text[0] > '9') {
    return false;
  }
  errno = 0;
  char *end = NULL;
  unsigned long long value = strtoull(text, &end, 10);
  if (errno != 0 || *end != '\0' || value > max) {
    return false;
  }
  *out = value;
  return true;
}

/* The decimal digits at `*text`, at least one, whose value is within an
 * unsigned int; `*text` is left after them. */
static bool config_take_uint(const char **text, unsigned int *out) {
  const char *p = *text;
  uint64_t value = 0;
  while (*p >= '0' && *p <= '9') {
    value = (value * 10u) + (uint64_t)(*p - '0');
    if (value > UINT_MAX) {
      return false;
    }
    p++;
  }
  if (p == *text) {
    return false;
  }
  *out = (unsigned int)value;
  *text = p;
  return true;
}

/* One `<count>`, or items `<count>` and `<count>(x<repeat>)` separated by
 * commas.  `out` is unchanged when the value is refused. */
static bool config_parse_counts(const char *text,
                                struct arts_config_counts_s *out) {
  size_t items = 1;
  for (const char *p = text; *p != '\0'; p++) {
    items += *p == ',' ? 1u : 0u;
  }
  struct arts_config_count_run_s *runs =
      (struct arts_config_count_run_s *)arts_malloc(items * sizeof(*runs));
  unsigned int n = 0;
  bool list = items > 1;
  const char *p = text;
  for (;;) {
    bool ok = config_take_uint(&p, &runs[n].count);
    runs[n].repeat = 1;
    if (ok && p[0] == '(') {
      list = true;
      ok = p[1] == 'x';
      p += ok ? 2 : 0;
      ok = ok && config_take_uint(&p, &runs[n].repeat) && runs[n].repeat > 0 &&
           *p++ == ')';
    }
    n++;
    if (!ok || (*p != ',' && *p != '\0')) {
      arts_free(runs);
      return false;
    }
    if (*p == '\0') {
      break;
    }
    p++;
  }
  out->text = arts_config_make_new_var(text);
  out->runs = runs;
  out->n_runs = n;
  out->list = list;
  return true;
}

/* The ranks a list names. */
static uint64_t config_counts_length(const struct arts_config_counts_s *c) {
  uint64_t length = 0;
  for (unsigned int i = 0; i < c->n_runs; i++) {
    length += c->runs[i].repeat;
  }
  return length;
}

static unsigned int config_counts_item(const struct arts_config_counts_s *c,
                                       unsigned int rank) {
  if (!c->list) {
    return c->n_runs > 0 ? c->runs[0].count : 0;
  }
  unsigned int i = 0;
  while (i < c->n_runs && rank >= c->runs[i].repeat) {
    rank -= c->runs[i].repeat;
    i++;
  }
  assert(i < c->n_runs && "a list is as long as the run's ranks");
  return c->runs[i].count;
}

/* A bound of a host range: decimal digits within an unsigned int. */
static unsigned int config_range_bound(const char *text) {
  uint64_t value = 0;
  if (!config_parse_decimal(text, UINT_MAX, &value)) {
    ARTS_ERROR("nodes: the host range bound '%s' is not an unsigned decimal "
               "integer — digits only, within an unsigned int",
               text);
  }
  return (unsigned int)value;
}

/* The node_count key: a decimal unsigned int; the count's own checks stay with
 * each launcher. */
static unsigned int config_node_count_value(const char *text) {
  uint64_t value = 0;
  if (!config_parse_decimal(text, UINT_MAX, &value)) {
    ARTS_ERROR("node_count='%s' is not an unsigned decimal integer — digits "
               "only, within an unsigned int",
               text);
  }
  return (unsigned int)value;
}

/* Number of nodes a `nodes` value names.  The value is a comma-separated list
 * of entries, each a host name or a name followed by one bracketed number or
 * range ("n[01-10]", ascending or descending) whose bounds are unsigned ints.
 * Any other shape, or a total that does not fit an unsigned int, is refused,
 * since the routing-table parser would read it differently from this count. */
unsigned int arts_config_count_nodes(const char *node_list) {
  unsigned int nodes = 0;
  const char *p = node_list;
  for (;;) {
    const char *entry = p;
    size_t name_len = strcspn(p, ",[]: \t\n");
    p += name_len;
    unsigned int width = 1;
    bool ok = name_len > 0;
    if (ok && *p == '[') {
      /* The parser copies the bracket into a 64-byte buffer. */
      char range_spec[64];
      const char *close = strchr(p, ']');
      size_t range_len = close ? (size_t)(close - p - 1) : 0;
      ok = close != NULL && range_len > 0 && range_len < sizeof(range_spec) &&
           strspn(p + 1, "0123456789-") == range_len;
      if (ok) {
        memcpy(range_spec, p + 1, range_len);
        range_spec[range_len] = '\0';
        char *dash = strchr(range_spec, '-');
        ok = dash == NULL || (dash != range_spec && dash[1] != '\0' &&
                              strchr(dash + 1, '-') == NULL);
        if (ok) {
          uint64_t start = 0;
          uint64_t end = 0;
          uint64_t span = 0;
          if (dash) {
            *dash = '\0';
          }
          ok = config_parse_decimal(range_spec, UINT_MAX, &start);
          if (ok) {
            end = start;
            if (dash) {
              ok = config_parse_decimal(dash + 1, UINT_MAX, &end);
            }
          }
          if (ok) {
            span = (start <= end ? end - start : start - end);
            ok = span < UINT_MAX;
          }
          width = (unsigned int)(span + 1);
          p = close + 1;
        }
      }
    }
    if (!ok || (*p != ',' && *p != '\0')) {
      ARTS_ERROR("nodes='%s': the entry at '%s' is neither a host name nor a "
                 "name[a-b] range of unsigned ints",
                 node_list, entry);
    }
    if (width > UINT_MAX - nodes) {
      ARTS_ERROR("nodes='%s' names more nodes than an unsigned int counts",
                 node_list);
    }
    nodes += width;
    if (*p == '\0') {
      return nodes;
    }
    p++;
  }
}

char *arts_get_next_partition(char **remainder) {
  char *input = (*remainder);
  (*remainder) = NULL;
  if (input) {
    unsigned int length = strlen(input);
    if (length) {
      bool flag = false;
      bool found = false;
      for (unsigned int i = 0; i <= length; i++) {
        if (input[i] == '[') {
          flag = true;
        } else if (input[i] == ']') {
          flag = false;
        } else if (!flag && input[i] == ',') {
          input[i] = '\0';
          (*remainder) = &input[i + 1];
          found = true;
          break;
        }
      }
      return input;
    }
  }
  return NULL;
}

void arts_config_create_routing_table(struct arts_config_s **config,
                                      char *node_list) {
  unsigned int node_count;
  struct arts_config_table_s *table;
  unsigned int current_node = 0;
  unsigned int str_length;
  char *temp;
  char *next;
  unsigned int start;
  unsigned int stop;
  int direction;
  unsigned int list_length;

  if (node_list == NULL) {
    return;
  }
  list_length = strlen(node_list);

  unsigned int total_length = 0;

  node_count = (*config)->nodes;
  (*config)->table_length = node_count;
  table = (struct arts_config_table_s *)arts_calloc(
      node_count, sizeof(struct arts_config_table_s));
  /* The config owns the table from its allocation. */
  (*config)->table = table;

  if ((*config)->launcher == NULL || strcmp((*config)->launcher, "ssh") != 0) {
    char *part;
    while ((part = arts_get_next_partition(&node_list))) {
      /* The table is calloc'd with exactly node_count entries; never index past
       * it even if the node_list string parses to more hosts than config->nodes
       * (a user misconfiguration).  current_node is the running write index. */
      if (current_node >= node_count) {
        break;
      }
      char *node_begin = strtok(part, "[");
      char *next = strtok(NULL, "[");
      if (next) {
        bool done = false;
        char *name = node_begin;
        node_begin = node_begin + strlen(node_begin) + 1;
        do {
          node_begin = strtok(node_begin, ",");
          next = node_begin + strlen(node_begin) + 1;
          if (current_node >= node_count) {
            break; /* table full — never write past node_count entries */
          }
          if (node_begin) {
            node_begin = strtok(node_begin, "-");
            char *node_end = strtok(NULL, "-");

            if (node_end) {
              if (node_end[strlen(node_end) - 1] == ']') {
                node_end[strlen(node_end) - 1] = '\0';
                done = true;
              }

              start = config_range_bound(node_begin);
              stop = config_range_bound(node_end);

              if (start < stop) {
                direction = 1;
              } else {
                direction = -1;
              }

              /* One-past-the-end in the walk direction; unsigned wraparound
                 makes stop + (-1) the correct sentinel for descending. */
              while (start != stop + direction) {
                if (current_node >= node_count) {
                  break;
                }
                table[current_node].rank = current_node;
                table[current_node].ip_address =
                    arts_config_get_slurm_hostname(name, node_begin, start);
                start += direction;
                current_node++;
              }
            } else {
              if (node_begin[strlen(node_begin) - 1] == ']') {
                node_begin[strlen(node_begin) - 1] = '\0';
                done = true;
              }

              unsigned int name_length = strlen(name);
              unsigned int node_len = strlen(node_begin);
              total_length = name_length + node_len + 1;
              temp = (char *)arts_malloc(total_length);
              memcpy(temp, name, name_length);
              memcpy(temp + name_length, node_begin, node_len);
              temp[total_length - 1] = '\0';

              table[current_node].rank = current_node;
              table[current_node].ip_address = temp;
              current_node++;
            }
          }
          node_begin = next;
        } while (!done);
      } else {
        // Single node
        str_length = strlen(node_begin);
        temp = (char *)arts_malloc(str_length + 1);
        memcpy(temp, node_begin, str_length);
        temp[str_length] = '\0';

        table[current_node].rank = current_node;
        table[current_node].ip_address = temp;
        current_node++;
      }
    }
  } else {
    // SSH path: parse node[01-10] range expansion, or a plain hostname
    char *node_begin = node_list;
    char *next;

    do {
      // Get next comma-separated entry
      node_begin = strtok(node_begin, ",");
      if (node_begin == NULL) {
        break;
      }
      if (current_node >= node_count) {
        break; /* table is full (node_count entries); never write past it */
      }
      next = node_begin + strlen(node_begin) + 1;

      // Strip trailing newline if present
      str_length = strlen(node_begin);
      if (str_length > 0 && node_begin[str_length - 1] == '\n') {
        node_begin[str_length - 1] = '\0';
      }

      // Check for bracket range: node[01-10]
      char *bracket_open = strchr(node_begin, '[');
      char *bracket_close = bracket_open ? strchr(bracket_open, ']') : NULL;

      if (bracket_open && bracket_close && bracket_close > bracket_open) {
        // Bracket range syntax: base[start-end]
        char base_name[256];
        unsigned int base_len = bracket_open - node_begin;
        if (base_len >= sizeof(base_name)) {
          base_len = sizeof(base_name) - 1;
        }
        strncpy(base_name, node_begin, base_len);
        base_name[base_len] = '\0';

        // Extract range spec from brackets
        char range_spec[64];
        unsigned int range_len = bracket_close - bracket_open - 1;
        if (range_len >= sizeof(range_spec)) {
          range_len = sizeof(range_spec) - 1;
        }
        strncpy(range_spec, bracket_open + 1, range_len);
        range_spec[range_len] = '\0';

        // Parse range: "01-10" or "1-5"
        char *dash = strchr(range_spec, '-');
        if (dash) {
          *dash = '\0';
          start = config_range_bound(range_spec);
          stop = config_range_bound(dash + 1);
          unsigned int pad_width = strlen(range_spec);

          if (start <= stop) {
            direction = 1;
          } else {
            direction = -1;
          }

          while (start != stop + direction) {
            if (current_node >= node_count) {
              break;
            }
            char hostname[512];
            (void)snprintf(hostname, sizeof(hostname), "%s%0*u", base_name,
                           pad_width, start);
            table[current_node].rank = current_node;
            table[current_node].ip_address = arts_config_make_new_var(hostname);
            start += direction;
            current_node++;
          }
        } else {
          // Single number in brackets (unusual)
          char hostname[512];
          (void)snprintf(hostname, sizeof(hostname), "%s%s", base_name,
                         range_spec);
          table[current_node].rank = current_node;
          table[current_node].ip_address = arts_config_make_new_var(hostname);
          current_node++;
        }
      } else {
        // Plain hostname; its row's port is set once the table is complete
        table[current_node].rank = current_node;
        table[current_node].ip_address = arts_config_make_new_var(node_begin);
        current_node++;
      }

      node_begin = next;
    } while (node_begin < node_list + list_length);
  }
}

/*=============================================================================
 * Table-Driven Configuration Infrastructure
 *
 * Each config keyword is registered in a declarative table. Simple keywords
 * (uint, uint64, bool, string) are auto-parsed via offsetof(). Complex
 * keywords use custom handler functions.
 *===========================================================================*/

enum arts_config_type {
  CONFIG_UINT,   /* unsigned int — decimal digits within its range */
  CONFIG_UINT64, /* uint64_t — decimal digits within its range */
  CONFIG_BOOL,   /* bool — exactly 0 or 1 */
  CONFIG_STRING, /* char* — arts_config_make_new_var(value) */
  CONFIG_COUNTS, /* struct arts_config_counts_s — config_parse_counts */
  CONFIG_CUSTOM  /* custom handler function */
};

typedef void (*config_handler_t)(struct arts_config_s *config,
                                 const char *value,
                                 struct arts_config_variable_s **vars);

struct arts_config_entry_s {
  const char *key;
  enum arts_config_type type;
  size_t offset;
  const char *default_value;
  config_handler_t handler;
};

/* Look up a config variable's value string, with env var override. */
static const char *config_lookup(struct arts_config_variable_s **vars,
                                 const char *key) {
#ifndef NDEBUG
  /* A key the environment can set is one a process that starts ranks
   * elsewhere hands on to them. */
  size_t key_count = 0;
  const char *const *keys = arts_config_key_names(&key_count);
  size_t listed = 0;
  while (listed < key_count && strcmp(keys[listed], key) != 0) {
    listed++;
  }
  assert(listed < key_count);
#endif
  struct arts_config_variable_s *found = arts_config_find_variable(vars, key);
  return found ? found->value : NULL;
}

/* Auto-parse a config value into the struct field at entry->offset. */
static void config_auto_parse(struct arts_config_s *config,
                              const struct arts_config_entry_s *entry,
                              const char *value) {
  char *base = (char *)config;
  uint64_t number = 0;
  switch (entry->type) {
  case CONFIG_COUNTS: {
    struct arts_config_counts_s *counts =
        (struct arts_config_counts_s *)(base + entry->offset);
    if (!config_parse_counts(value, counts)) {
      ARTS_ERROR("%s='%s' is neither a count nor a list of them — items "
                 "<count> or <count>(x<repeat>) separated by commas, digits "
                 "only, each within an unsigned int, a repeat of at least 1",
                 entry->key, value);
    }
    break;
  }
  case CONFIG_UINT:
    if (!config_parse_decimal(value, UINT_MAX, &number)) {
      ARTS_ERROR("%s='%s' is not an unsigned decimal integer — digits only, "
                 "within an unsigned int",
                 entry->key, value);
    }
    *(unsigned int *)(base + entry->offset) = (unsigned int)number;
    break;
  case CONFIG_UINT64:
    if (!config_parse_decimal(value, UINT64_MAX, &number)) {
      ARTS_ERROR("%s='%s' is not an unsigned decimal integer — digits only, "
                 "within 64 bits",
                 entry->key, value);
    }
    *(uint64_t *)(base + entry->offset) = number;
    break;
  case CONFIG_BOOL:
    if (!config_parse_decimal(value, 1, &number)) {
      ARTS_ERROR("%s='%s' is not a boolean — use 0 or 1", entry->key, value);
    }
    *(bool *)(base + entry->offset) = number != 0;
    break;
  case CONFIG_STRING: {
    char **field = (char **)(base + entry->offset);
    if (*field) {
      arts_free(*field);
    }
    *field = arts_config_make_new_var(value);
    break;
  }
  case CONFIG_CUSTOM:
    break;
  }
}

/*--- Custom Handlers -------------------------------------------------------*/

static void handle_launcher(struct arts_config_s *config, const char *value,
                            struct arts_config_variable_s **vars) {
  (void)vars;
  /* flux is opt-in by explicit value, honored ahead of the scheduler
   * sniffs: a flux instance may itself run inside another scheduler's
   * allocation, whose leaked variables must not steal a declared flux
   * run.  The value is only usable from inside a task of a flux job (the
   * runtime reads its rank and roster from the task environment), so a
   * declaration without that environment is a hard error; it never falls
   * through to ssh. */
  if (value && strcmp(value, "flux") == 0) {
    if (getenv("FLUX_TASK_RANK") == NULL) {
      ARTS_ERROR("launcher=flux requires a Flux task environment — launch "
                 "one task per node: flux run -N<node_count> -n<node_count> "
                 "-c<width> <binary>");
    }
    config->launcher = arts_config_make_new_var("flux");
    return;
  }
  /* Environment always wins: SLURM/LSF env vars override config value */
  if (getenv("SLURM_PROCID") || getenv("SLURM_NNODES")) {
    config->launcher = arts_config_make_new_var("slurm");
    return;
  }
  if (getenv("LSB_HOSTS") || getenv("LSB_MCPU_HOSTS")) {
    config->launcher = arts_config_make_new_var("lsf");
    return;
  }
  /* No scheduler environment: the value names the launcher, and a config
   * with no launcher line runs ssh.  A scheduler's name is usable only inside
   * that scheduler's task environment, which the checks above did not find. */
  if (value == NULL || strcmp(value, "ssh") == 0) {
    config->launcher = arts_config_make_new_var("ssh");
  } else if (strcmp(value, "local") == 0) {
    config->launcher = arts_config_make_new_var("local");
  } else if (strcmp(value, "slurm") == 0 || strcmp(value, "lsf") == 0) {
    ARTS_ERROR("launcher=%s requires that scheduler's task environment (%s), "
               "and none is set",
               value,
               strcmp(value, "slurm") == 0 ? "SLURM_PROCID or SLURM_NNODES"
                                           : "LSB_HOSTS or LSB_MCPU_HOSTS");
  } else {
    ARTS_ERROR("launcher=%s names no launcher: use local, ssh, slurm, lsf or "
               "flux",
               value);
  }
}

static void handle_net_interface(struct arts_config_s *config,
                                 const char *value,
                                 struct arts_config_variable_s **vars) {
  (void)vars;
  /* Empty is unset on every plane: as a name prefix it would match any
   * interface. */
  if (value && value[0] != '\0') {
    config->net_interface = arts_config_make_new_var(value);
  }
}

/* One decimal port in 1-65535, leading zeros allowed. */
static bool parse_one_port(const char *text, unsigned int *out) {
  uint64_t value = 0;
  if (!config_parse_decimal(text, UINT16_MAX, &value) || value == 0) {
    return false;
  }
  *out = (unsigned int)value;
  return true;
}

static void handle_ports(struct arts_config_s *config, const char *value,
                         struct arts_config_variable_s **vars) {
  (void)vars;
  if (!value) {
    /* Absent: resolved (or refused) in config_compute_derived, which knows
       whether this run may choose its own. */
    return;
  }
  if (!parse_one_port(value, &config->port)) {
    ARTS_ERROR("ports names the one port every rank listens on, a number in "
               "1-65535, not '%s'",
               value);
  }
}

#ifdef ARTS_USE_CXL
static void
handle_cxl_db_allocation_strategy(struct arts_config_s *config,
                                  const char *value,
                                  struct arts_config_variable_s **vars) {
  /* Default strategy is "static". */
  config->cxl_db_allocation_strategy = ARTS_CXL_DB_ALLOC_STATIC;
  config->cxl_db_allocation_device = 0;

  if (value && strncmp(value, "round_robin", 11) == 0) {
    config->cxl_db_allocation_strategy = ARTS_CXL_DB_ALLOC_ROUND_ROBIN;
  } else {
    /* Static strategy: also read cxl_db_allocation_device. */
    const char *dev_value = config_lookup(vars, "cxl_db_allocation_device");
    if (dev_value) {
      config->cxl_db_allocation_device =
          (unsigned int)strtol(dev_value, NULL, 10);
    }
  }
}
#endif /* ARTS_USE_CXL */

/*--- Config Entry Table ----------------------------------------------------*/

#define OFF(f) offsetof(struct arts_config_s, f)

static const struct arts_config_entry_s config_entries[] = {
    /* --- Threading --- */
    {"worker_threads", CONFIG_COUNTS, OFF(worker_counts), "4", NULL},
    {"stack_size", CONFIG_UINT64, OFF(stack_size), "0", NULL},
    /* --- Pinning --- */
    {"pin", CONFIG_BOOL, OFF(pin_threads), "1", NULL},
    /* --- Scheduling --- */
    {"scheduler", CONFIG_UINT, OFF(scheduler), "0", NULL},
    {"worker_init_deque_size", CONFIG_UINT, OFF(deque_size), "4096", NULL},
    {"route_table_size", CONFIG_UINT, OFF(route_table_size), "16", NULL},
    {"nohint_edt_spread_depth", CONFIG_UINT, OFF(nohint_edt_spread_depth),
     "4294967295", NULL},
    {"edt_steal", CONFIG_BOOL, OFF(edt_steal), "0", NULL},
    {"edt_steal_wait_factor", CONFIG_UINT, OFF(edt_steal_wait_factor), "2",
     NULL},
    {"edt_steal_patience", CONFIG_UINT, OFF(edt_steal_patience), "3", NULL},
    /* --- GPU --- */
    {"gpu", CONFIG_UINT, OFF(gpu), "0", NULL},
    {"gpu_locality", CONFIG_UINT, OFF(gpu_locality), "0", NULL},
    {"gpu_fit", CONFIG_UINT, OFF(gpu_fit), "0", NULL},
    {"gpu_lc_sync", CONFIG_UINT, OFF(gpu_lc_sync), "0", NULL},
    {"gpu_max_edts", CONFIG_UINT, OFF(gpu_max_edts), NULL, NULL},
    {"gpu_max_memory", CONFIG_UINT64, OFF(gpu_max_memory), NULL, NULL},
    {"gpu_p2p", CONFIG_BOOL, OFF(gpu_p2p), "0", NULL},
    {"gpu_route_table_size", CONFIG_UINT, OFF(gpu_route_table_size), "12",
     NULL},
    {"free_db_after_gpu_run", CONFIG_BOOL, OFF(free_db_after_gpu_run), "0",
     NULL},
    {"run_gpu_gc_idle", CONFIG_BOOL, OFF(run_gpu_gc_idle), "1", NULL},
    {"run_gpu_gc_pre_edt", CONFIG_BOOL, OFF(run_gpu_gc_pre_edt), "0", NULL},
    {"delete_zeros_gpu_gc", CONFIG_BOOL, OFF(delete_zeros_gpu_gc), "1", NULL},
    {"gpu_buff_on", CONFIG_BOOL, OFF(gpu_buff_on), "0", NULL},
    /* --- Networking (conditional defaults applied in config_compute_derived)
       --- */
    {"progress_threads", CONFIG_COUNTS, OFF(progress_counts), NULL, NULL},
    {"master_node", CONFIG_STRING, OFF(master_node), NULL, NULL},
    {"provider", CONFIG_STRING, OFF(provider), NULL, NULL},
    {"fabric_domain", CONFIG_STRING, OFF(fabric_domain), NULL, NULL},
    {"regpool_slab_mb", CONFIG_UINT, OFF(regpool_slab_mb), "256", NULL},
    /* --- Debug --- */
    {"core_dump", CONFIG_BOOL, OFF(core_dump), "0", NULL},
    /* --- Counters --- */
    {"counter_folder", CONFIG_STRING, OFF(counter_folder), "./counters", NULL},
    {"counter_capture_interval", CONFIG_UINT, OFF(counter_capture_interval),
     "100", NULL},
    /* --- Custom handlers --- */
    {"launcher", CONFIG_CUSTOM, 0, NULL, handle_launcher},
    {"net_interface", CONFIG_CUSTOM, 0, NULL, handle_net_interface},
    {"ports", CONFIG_CUSTOM, 0, NULL, handle_ports},
#ifdef ARTS_USE_CXL
    /* --- CXL DB allocation --- */
    {"cxl_db_allocation_strategy", CONFIG_CUSTOM, 0, NULL,
     handle_cxl_db_allocation_strategy},
#endif /* ARTS_USE_CXL */
    /* sentinel */
    {NULL, 0, 0, NULL, NULL}};

#undef OFF

/* The keys read outside the table: with the table's, every key config_lookup
 * reads, since an environment variable named after any of them overrides it. */
static const char *const config_untabled_keys[] = {
    "node_count",
    "nodes",
#ifdef ARTS_USE_CXL
    "cxl_db_allocation_device",
#endif /* ARTS_USE_CXL */
};

#define CONFIG_TABLED_COUNT                                                    \
  ((sizeof(config_entries) / sizeof(config_entries[0])) - 1)
#define CONFIG_UNTABLED_COUNT                                                  \
  (sizeof(config_untabled_keys) / sizeof(config_untabled_keys[0]))

static const char
    *config_key_names[CONFIG_TABLED_COUNT + CONFIG_UNTABLED_COUNT];
static pthread_once_t config_key_names_once = PTHREAD_ONCE_INIT;

static void config_fill_key_names(void) {
  size_t n = 0;
  for (size_t i = 0; i < CONFIG_TABLED_COUNT; i++) {
    config_key_names[n++] = config_entries[i].key;
  }
  for (size_t i = 0; i < CONFIG_UNTABLED_COUNT; i++) {
    config_key_names[n++] = config_untabled_keys[i];
  }
}

const char *const *arts_config_key_names(size_t *count) {
  (void)pthread_once(&config_key_names_once, config_fill_key_names);
  *count = CONFIG_TABLED_COUNT + CONFIG_UNTABLED_COUNT;
  return config_key_names;
}

/*--- Table-Driven Parse Loop -----------------------------------------------*/

static void config_parse_table(struct arts_config_s *config,
                               struct arts_config_variable_s **vars) {
  for (int i = 0; config_entries[i].key != NULL; i++) {
    const struct arts_config_entry_s *entry = &config_entries[i];
    const char *value = config_lookup(vars, entry->key);
    if (entry->type == CONFIG_CUSTOM) {
      if (entry->handler) {
        entry->handler(config, value, vars);
      }
      continue;
    }
    if (value == NULL) {
      value = entry->default_value;
    }
    if (value != NULL) {
      config_auto_parse(config, entry, value);
    }
  }
}

/*--- Launcher Setup --------------------------------------------------------*/

/* Set master node from routing table[0] and find master rank. */
static void config_set_master_from_table(struct arts_config_s *config) {
  if (config->master_node) {
    arts_free(config->master_node);
  }
  config->master_node = arts_config_make_new_var(config->table[0].ip_address);
  for (unsigned int i = 0; i < config->table_length; i++) {
    config->table[i].rank = i;
    if (strcmp(config->master_node, config->table[i].ip_address) == 0) {
      config->master_rank = i;
      break;
    }
  }
}

/* A scheduler's count variable: decimal digits only (no sign, space or
 * trailing text), at least 1 and within an unsigned int. */
static bool config_parse_count(const char *text, unsigned int *out) {
  uint64_t value = 0;
  if (!config_parse_decimal(text, UINT_MAX, &value) || value == 0) {
    return false;
  }
  *out = (unsigned int)value;
  return true;
}

static void config_setup_slurm(struct arts_config_s *config) {
  const char *threads_env = getenv("SLURM_CPUS_PER_TASK");
  if (threads_env != NULL &&
      !config_parse_count(threads_env, &config->thread_count)) {
    ARTS_ERROR("launcher=slurm: SLURM_CPUS_PER_TASK='%s' is not a positive "
               "integer — it sets this rank's thread count",
               threads_env);
  }

  const char *nodes_env = getenv("SLURM_NNODES");
  if (nodes_env == NULL) {
    config->nodes = 1;
  } else if (!config_parse_count(nodes_env, &config->nodes)) {
    ARTS_ERROR("launcher=slurm: SLURM_NNODES='%s' is not a positive integer "
               "— it sets the node count",
               nodes_env);
  }

  /* srun sets the step-scoped list; a bare sbatch shell (no srun) only has
     the job-scoped one.  Same compressed hostlist format either way. */
  const char *env_list = getenv("SLURM_STEP_NODELIST");
  if (env_list == NULL) {
    env_list = getenv("SLURM_JOB_NODELIST");
  }
  if (env_list == NULL) {
    ARTS_ERROR("launcher=slurm: neither SLURM_STEP_NODELIST nor "
               "SLURM_JOB_NODELIST is set — SLURM_PROCID or SLURM_NNODES in "
               "the environment selected slurm, which needs the job's node "
               "list");
  }
  /* The routing-table parser writes into its input, and getenv's string must
   * not be modified. */
  char *node_list = arts_config_make_new_var(env_list);
  arts_config_create_routing_table(&config, node_list);
  arts_free(node_list);
  /* The table builder sizes the table at config->nodes and stops early on a
   * short list. */
  for (unsigned int i = 0; i < config->table_length; i++) {
    if (config->table[i].ip_address == NULL) {
      ARTS_ERROR("launcher=slurm: routing table row %u is empty — the node "
                 "list '%s' names fewer hosts than SLURM_NNODES=%u",
                 i, env_list, config->nodes);
    }
  }
  config_set_master_from_table(config);
}

/* Turn one line of whitespace-separated hostnames into a comma-separated
 * list in place, and reject anything that is not a plain expanded list.
 * Returns the number of hosts, 0 for an empty line. */
static unsigned int config_flux_normalize_hostlist(char *list) {
  char *out = list;
  unsigned int hosts = 0;
  bool in_host = false;
  for (char *in = list; *in; in++) {
    if (*in == ' ' || *in == '\t' || *in == ',') {
      in_host = false;
      continue;
    }
    if (*in == '[' || *in == ']' || *in == ':') {
      ARTS_ERROR("launcher=flux: hostlist is not in expanded form ('%c' in "
                 "'%s') — 'flux hostlist -e local' must emit plain "
                 "hostnames",
                 *in, list);
    }
    if (!in_host) {
      if (hosts > 0) {
        *out++ = ',';
      }
      hosts++;
      in_host = true;
    }
    *out++ = *in;
  }
  *out = '\0';
  return hosts;
}

static void config_setup_flux(struct arts_config_s *config) {
  /* One task per node, already placed by flux run; the runtime only
   * discovers identity and roster.  Flux publishes no hostlist variable,
   * so the roster comes from the flux CLI itself. */
  const char *nnodes_env = getenv("FLUX_JOB_NNODES");
  if (nnodes_env == NULL) {
    ARTS_ERROR("launcher=flux: FLUX_JOB_NNODES is not set — this process "
               "is not a task of a flux job");
  }
  if (!config_parse_count(nnodes_env, &config->nodes)) {
    ARTS_ERROR("launcher=flux: FLUX_JOB_NNODES='%s' is not a positive integer "
               "— it sets the node count",
               nnodes_env);
  }

  const char *size_env = getenv("FLUX_JOB_SIZE");
  if (size_env != NULL) {
    unsigned int size = 0;
    if (!config_parse_count(size_env, &size)) {
      ARTS_ERROR("launcher=flux: FLUX_JOB_SIZE='%s' is not a positive integer "
                 "— it is the job's task count",
                 size_env);
    }
    if (size != config->nodes) {
      ARTS_ERROR("launcher=flux: %u tasks on %u nodes — the launch "
                 "contract is one task per node (flux run -N<n> -n<n>)",
                 size, config->nodes);
    }
  }

  /* popen is safe here: no other thread exists yet, the runtime installs no
   * SIGCHLD handler that could reap the child, and the one handler installed
   * by now (SIGRTMIN+1's) reaps nothing. */
  errno = 0;
  FILE *pipe = popen("flux hostlist -e local", "r");
  if (pipe == NULL) {
    ARTS_ERROR("launcher=flux: cannot run 'flux hostlist -e local': %s",
               strerror(errno));
  }
  char *line = NULL;
  size_t line_cap = 0;
  ssize_t line_len = config_getline(&line, &line_cap, pipe);
  int status = pclose(pipe);
  if (status < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    ARTS_ERROR("launcher=flux: 'flux hostlist -e local' failed (%s %d) — "
               "flux must be on PATH inside the task environment",
               WIFEXITED(status) ? "exit" : "status",
               WIFEXITED(status) ? WEXITSTATUS(status) : status);
  }
  if (line_len <= 0) {
    ARTS_ERROR("launcher=flux: 'flux hostlist -e local' printed nothing");
  }
  while (line_len > 0 &&
         (line[line_len - 1] == '\n' || line[line_len - 1] == '\r')) {
    line[--line_len] = '\0';
  }

  unsigned int hosts = config_flux_normalize_hostlist(line);
  if (hosts != config->nodes) {
    ARTS_ERROR("launcher=flux: hostlist names %u host(s) but "
               "FLUX_JOB_NNODES=%u ('%s')",
               hosts, config->nodes, line);
  }

  arts_config_create_routing_table(&config, line);
  /* The table builder sizes the table at config->nodes and stops early on
   * a short list; a NULL row would otherwise surface much later as an
   * unresolvable-hostname error with no hint of the cause. */
  for (unsigned int i = 0; i < config->table_length; i++) {
    if (config->table[i].ip_address == NULL) {
      ARTS_ERROR("launcher=flux: routing table row %u is empty — hostlist "
                 "parsed short of FLUX_JOB_NNODES=%u",
                 i, config->nodes);
    }
  }
  arts_free(line);
  config_set_master_from_table(config);
}

static void config_setup_lsf(struct arts_config_s *config) {
  unsigned int count = 0;
  char *node_list = extract_nodelist_lsf("LSB_HOSTS", 1, &count);
  if (!node_list) {
    node_list = extract_nodelist_lsf("LSB_MCPU_HOSTS", 2, &count);
  }
  /* The walk skips each list's first entry, so a list naming one host leaves
   * no node: the table would have no row 0 to take the master from. */
  if (count == 0) {
    arts_free(node_list);
    ARTS_ERROR("launcher=lsf: LSB_HOSTS / LSB_MCPU_HOSTS name no host after "
               "their first entry, so the run has no node");
  }
  config->nodes = count;

  arts_config_create_routing_table(&config, node_list);
  arts_free(node_list);
  config_set_master_from_table(config);
}

static void config_setup_ssh(struct arts_config_s *config,
                             struct arts_config_variable_s **vars) {
  /* A node_count must agree with the list the table is built from (no list
   * is the one host "localhost"): a longer list would lose hosts, a shorter
   * one would leave rows without a host. */
  const char *node_count_value = config_lookup(vars, "node_count");
  if (node_count_value) {
    const char *listed_value = config_lookup(vars, "nodes");
    if (listed_value == NULL) {
      listed_value = "localhost";
    }
    unsigned int listed_count = arts_config_count_nodes(listed_value);
    if (config_node_count_value(node_count_value) != listed_count) {
      ARTS_ERROR("launcher=ssh: node_count=%s, but the nodes list '%s' names "
                 "%u node(s) (a config without one lists the single host "
                 "localhost)",
                 node_count_value, listed_value, listed_count);
    }
  }

  char *node_list = NULL;
  const char *nodes_value = config_lookup(vars, "nodes");
  if (nodes_value) {
    /* The routing-table parser writes into its input, so it gets a copy. */
    node_list = arts_config_make_new_var(nodes_value);

    if (node_count_value) {
      config->nodes = config_node_count_value(node_count_value);
    } else {
      config->nodes = arts_config_count_nodes(node_list);
    }
  } else {
    node_list = arts_config_make_new_var("localhost");
    config->nodes = 1;
  }

  /* The table keeps copies of the names; the list was only parsed. */
  arts_config_create_routing_table(&config, node_list);
  arts_free(node_list);

  if (config->master_node == NULL) {
    config->master_node = arts_config_make_new_var(config->table[0].ip_address);
  }
  for (unsigned int i = 0; i < config->table_length; i++) {
    config->table[i].rank = i;
    if (strcmp(config->master_node, config->table[i].ip_address) == 0) {
      config->master_rank = i;
      break;
    }
  }
}

static void config_setup_local(struct arts_config_s *config,
                               struct arts_config_variable_s **vars) {
  if (config->master_node) {
    arts_free(config->master_node);
    config->master_node = NULL;
  }

  /* Determine node count from config file. */
  unsigned int node_count = 1;
  const char *node_count_value = config_lookup(vars, "node_count");
  const char *nodes_value = config_lookup(vars, "nodes");

  if (node_count_value) {
    node_count = config_node_count_value(node_count_value);
  } else if (nodes_value) {
    node_count = arts_config_count_nodes(nodes_value);
  }

  if (node_count > 1) {
    /* Multi-node local: simulate cluster on a single machine. */
    config->shared_pu_pool = true;
    config->nodes = node_count;

    /* Every rank runs on this machine, so the table is node_count rows of the
       loopback address whatever names the nodes key lists. */
    config->table_length = node_count;
    config->table = (struct arts_config_table_s *)arts_calloc(
        node_count, sizeof(struct arts_config_table_s));
    for (unsigned int i = 0; i < node_count; i++) {
      config->table[i].ip_address = arts_config_make_new_var("127.0.0.1");
      config->table[i].rank = i;
    }

    config->master_rank = 0;
    config->master_node = arts_config_make_new_var("127.0.0.1");

    ARTS_INFO("Local multi-node: %u nodes on 127.0.0.1", node_count);
  } else {
    /* Single-node local (original behavior). */
    config->nodes = 1;
    config->table_length = 1;
    config->master_rank = 0;
  }
}

static void config_setup_launcher(struct arts_config_s *config,
                                  struct arts_config_variable_s **vars) {
  /* A malformed nodes value is refused whatever the launcher; only ssh places
   * ranks by it. */
  const char *nodes_value = config_lookup(vars, "nodes");
  if (nodes_value != NULL) {
    (void)arts_config_count_nodes(nodes_value);
  }
  if (strcmp(config->launcher, "slurm") == 0) {
    config_setup_slurm(config);
  } else if (strcmp(config->launcher, "flux") == 0) {
    config_setup_flux(config);
  } else if (strcmp(config->launcher, "lsf") == 0) {
    config_setup_lsf(config);
  } else if (strcmp(config->launcher, "ssh") == 0) {
    config_setup_ssh(config, vars);
  } else if (strcmp(config->launcher, "local") == 0) {
    config_setup_local(config, vars);
  } else {
    ARTS_ERROR("Invalid launcher: %s", config->launcher);
  }
}

/*--- Computed Fields & Warnings --------------------------------------------*/

static void config_set_pre_defaults(struct arts_config_s *config) {
  config->gpu_max_edts = (unsigned int)-1;
  config->gpu_max_memory = (uint64_t)-1;
}

static void config_check_list_length(const char *key,
                                     const struct arts_config_counts_s *c,
                                     unsigned int ranks) {
  if (c->list && config_counts_length(c) != ranks) {
    ARTS_ERROR("%s='%s' lists %llu rank(s), but the run has %u: a list names "
               "every rank",
               key, c->text, (unsigned long long)config_counts_length(c),
               ranks);
  }
}

void arts_config_rank_counts(const struct arts_config_s *config,
                             unsigned int rank, unsigned int *workers,
                             unsigned int *progress) {
  uint64_t w = config_counts_item(&config->worker_counts, rank);
  unsigned int p = config_counts_item(&config->progress_counts, rank);
  if (config->table_length <= 1) {
    /* Single-node: the progress thread is a worker (no peer to poll the
     * fabric for). */
    if (p) {
      ARTS_INFO("Single-node: reclaiming progress_threads=%u as workers", p);
      w += p;
      p = 0;
    }
  } else if (!p) {
    p = 1;
    ARTS_INFO("Multi-node: rank %u defaults progress_threads to 1", rank);
  }

  const unsigned int given = config->thread_count;
  if (given > 0) {
    if (p > given) {
      ARTS_ERROR("progress_threads=%u exceeds the %u thread(s) rank %u was "
                 "given - the worker count would wrap",
                 p, given, rank);
    }
    w = given - p;
    if (w == 0) {
      ARTS_ERROR("progress_threads=%u takes every one of the %u thread(s) "
                 "rank %u was given (SLURM_CPUS_PER_TASK): a rank needs a "
                 "worker thread to run EDTs",
                 p, given, rank);
    }
  }
  if (w == 0) {
    ARTS_ERROR("worker_threads=0 leaves rank %u no worker thread to run EDTs",
               rank);
  }
  if (w + p > UINT_MAX) {
    ARTS_ERROR("rank %u: worker_threads and progress_threads together are more "
               "than an unsigned int counts",
               rank);
  }
  *workers = (unsigned int)w;
  *progress = p;
}

static void config_compute_derived(struct arts_config_s *config) {
  /* A table hashes with shift log2(entries), which must be at least 1, and
   * counts its entries in an unsigned int; a GPU table counts its
   * COLLISION_RESOLVES slots per entry there too. */
  if (config->route_table_size < 1U || config->route_table_size > 31U) {
    ARTS_ERROR("route_table_size=%u is out of range 1..31",
               config->route_table_size);
  }
  if (config->gpu_route_table_size < 1 || config->gpu_route_table_size > 31 ||
      ((uint64_t)COLLISION_RESOLVES << config->gpu_route_table_size) >
          UINT_MAX) {
    ARTS_ERROR("gpu_route_table_size=%u is out of range: 2^size entries of "
               "%u slots each must count in an unsigned int",
               config->gpu_route_table_size, COLLISION_RESOLVES);
  }
  config->route_table_entries = 1U << config->route_table_size;
  config->gpu_route_table_entries = 1U << config->gpu_route_table_size;

  /* What no rank's place can cure is refused here, by every process of the
     run, the one that starts the ranks included. */
  config_check_list_length("worker_threads", &config->worker_counts,
                           config->table_length);
  config_check_list_length("progress_threads", &config->progress_counts,
                           config->table_length);
  /* Where the launcher gives a rank its thread count, worker_threads has no
     effect. */
  if (config->thread_count == 0) {
    unsigned int workers = 0;
    unsigned int progress = 0;
    if (config->table_length <= 1) {
      arts_config_rank_counts(config, 0, &workers, &progress);
    } else {
      unsigned int rank = 0;
      for (unsigned int i = 0; i < config->worker_counts.n_runs; i++) {
        if (config->worker_counts.runs[i].count == 0) {
          arts_config_rank_counts(config, rank, &workers, &progress);
        }
        rank += config->worker_counts.runs[i].repeat;
      }
    }
  }

  /* Networking conditional defaults (any launcher with multiple nodes). */
  if (config->table_length > 1) {
    if (!config->progress_thread_count) {
      config->progress_thread_count = 1;
      ARTS_INFO("Multi-node: defaulting progress_threads to 1");
    }

    /* Who fixes the listen port.  A launcher that places ranks on other
       machines cannot leave it to the runtime: each of those ranks resolves
       its peers' port from its own copy of the config, and a probe on the
       launching machine says nothing about a remote host.  A local run is the
       opposite: every rank is here, so the runtime always picks, and naming
       a port by hand would only invite the collisions it exists to avoid. */
    const bool local_run =
        config->launcher != NULL && strcmp(config->launcher, "local") == 0;

    if (!local_run) {
      if (config->port == 0) {
        ARTS_ERROR("ports is required with launcher=%s: every rank resolves "
                   "its peers' port from its own copy of this config, so "
                   "nothing else can supply it",
                   config->launcher ? config->launcher : "(unset)");
      }
    } else {
      if (config->port != 0) {
        ARTS_ERROR("ports cannot be set with launcher=local: all ranks share "
                   "one machine, so the runtime claims a free block itself and "
                   "hands it to the ranks it spawns.  Remove the key");
      }
      /* A spawned rank is told what the run settled on; it must not choose
         again, or the ranks would disagree about each other's ports. */
      const char *resolved = getenv(ARTS_RESOLVED_PORT_ENV);
      if (resolved != NULL) {
        if (!parse_one_port(resolved, &config->port)) {
          ARTS_ERROR("%s from the spawner is unusable ('%s'): expected one "
                     "port",
                     ARTS_RESOLVED_PORT_ENV, resolved);
        }
      } else {
        /* Where the search for the run's block starts; the spawner's bind of
           every port of a block is what claims it.  The pid spreads runs that
           start together over the window, on a grid of the block's length, so
           two runs of one size meet on a whole block or on none. */
        const unsigned int span = config->table_length;
        unsigned int seed = ARTS_PORT_WINDOW_LO;
        if (ARTS_PORT_WINDOW_HI > ARTS_PORT_WINDOW_LO + span) {
          unsigned int blocks =
              (ARTS_PORT_WINDOW_HI - ARTS_PORT_WINDOW_LO) / span;
          seed += ((unsigned int)getpid() % blocks) * span;
        }
        config->port = seed;
      }
    }

    /* Every rank of a local run shares 127.0.0.1, so rank i takes the
       block's base + i; every rank of another launcher has a host of its
       own and listens on the one port. */
    for (unsigned int i = 0; config->table != NULL && i < config->table_length;
         i++) {
      config->table[i].port = local_run ? config->port + i : config->port;
    }
    if (local_run) {
      ARTS_INFO("Local multi-node: rank i listens on port %u + i",
                config->port);
    }
  }

  /* A deque indexes its ring modulo its size. */
  if (config->deque_size == 0) {
    ARTS_ERROR("worker_init_deque_size=0: a deque needs at least one slot");
  }

  if (config->edt_steal_wait_factor < 1 || config->edt_steal_wait_factor > 64) {
    ARTS_ERROR("edt_steal_wait_factor=%u is out of range 1..64",
               config->edt_steal_wait_factor);
  }
  if (config->edt_steal_patience < 1 || config->edt_steal_patience > 64) {
    ARTS_ERROR("edt_steal_patience=%u is out of range 1..64",
               config->edt_steal_patience);
  }

  if (config->scheduler >= arts_scheduler_loop_count) {
    ARTS_ERROR("scheduler=%u names no scheduler loop: this build has %u "
               "(0..%u)",
               config->scheduler, arts_scheduler_loop_count,
               arts_scheduler_loop_count - 1u);
  }
}

static void config_print_warnings(struct arts_config_s *config) {
  if (config->free_db_after_gpu_run) {
    ARTS_WARN("free_db_after_gpu_run is on -- intended for testing, not "
              "performance.");
  }
  if (config->run_gpu_gc_pre_edt) {
    ARTS_WARN("run_gpu_gc_pre_edt is on -- intended for testing, not "
              "performance.");
  }
}

/*--- Config File Open / Variable Cleanup -----------------------------------*/

static FILE *config_open_file(void) {
  /* ARTS_CONFIG names the file; ./arts.cfg otherwise. */
  const char *location = getenv("ARTS_CONFIG");
  FILE *f = fopen(location ? location : "arts.cfg", "r");
  if (!f) {
    ARTS_ERROR("Config file not found: %s", location ? location : "arts.cfg");
  }
  return f;
}

static void config_free_variables(struct arts_config_variable_s *vars) {
  while (vars != NULL) {
    struct arts_config_variable_s *next_var = vars->next;
    arts_free(vars);
    vars = next_var;
  }
}

/*=============================================================================
 * arts_config_load — Phased config loading
 *
 * Open file, parse key=value pairs into linked list
 * Allocate config, set non-zero pre-defaults
 * Table-driven parse
 * Launcher-specific setup (nodes, routing table, master)
 * Computed fields, warnings
 *===========================================================================*/

void arts_config_load(struct arts_config_s *config) {
  /* Open config file, parse key=value pairs. */
  FILE *fp = config_open_file();
  struct arts_config_variable_s *vars = arts_config_get_variables(fp);
  (void)fclose(fp);

  /* Zero-init and set non-zero pre-defaults. */
  memset(config, 0, sizeof(*config));
  config_set_pre_defaults(config);

  /* Table-driven parse. */
  config_parse_table(config, &vars);

  /* Launcher-specific setup (nodes, routing table, master). */
  config_setup_launcher(config, &vars);

  /* Computed fields, warnings. */
  config_compute_derived(config);
  config_print_warnings(config);

  /* Cleanup variable linked list. */
  config_free_variables(vars);
}

void arts_config_destroy(struct arts_config_s *config) {
  arts_free(config->launcher);
  if (config->table) {
    for (unsigned int i = 0; i < config->table_length; i++) {
      arts_free(config->table[i].ip_address);
    }
    arts_free(config->table);
  }
  if (config->master_node) {
    arts_free(config->master_node);
  }
  if (config->net_interface) {
    arts_free(config->net_interface);
  }
  if (config->provider) {
    arts_free(config->provider);
  }
  if (config->fabric_domain) {
    arts_free(config->fabric_domain);
  }
  if (config->counter_folder) {
    arts_free(config->counter_folder);
  }
  arts_free(config->worker_counts.text);
  arts_free(config->worker_counts.runs);
  arts_free(config->progress_counts.text);
  arts_free(config->progress_counts.runs);
}
