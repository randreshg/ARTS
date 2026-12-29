/* SPDX-License-Identifier: Apache-2.0
 *
 * A try of an event that is not a channel.  The calling rank can tell that
 * the name is an event and that the destination is an EDT, but only the
 * event's home can tell that the event is no channel, and the caller, possibly
 * on another rank, has no path back, so the home ends the process with a fatal
 * error naming both GUIDs and the slot (ARTS_ERROR: exit status 1).
 *
 * Rank 0 creates an event of the default kind on the last rank and an EDT with
 * four slots that never runs, and tries the event for slot 3.  On one rank the
 * try runs where it is called, so a try that is let through reaches the
 * arts_shutdown after it and the run ends with status 0.  On two ranks it
 * crosses the fabric and ends rank 1, whose status the spawner reports; there
 * the EDT's slots are never satisfied, so a try that is let through leaves the
 * run waiting until the test's timeout.
 */
#include "arts.h"

static void never_runs(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                       arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  arts_printf("FAIL: event_try_refused_at_home ran an EDT whose slots were "
              "never satisfied\n");
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
  unsigned int ranks = arts_get_total_ranks();
  arts_event_hint_t eh = ARTS_EVENT_HINT_DEFAULTS;
  eh.rank = ranks - 1u;
  arts_guid_t event = arts_event_create(&eh);
  arts_guid_t edt = arts_edt_create(
      never_runs, 0, NULL, 4, NULL,
      &(arts_edt_hint_t){.rank = ranks - 1u, .worker = ARTS_HINT_ANY_WORKER});
  arts_event_try_dependence_to_edt(event, edt, 3, DB_MODE_SCALAR);
  if (ranks == 1) {
    arts_shutdown();
  }
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
