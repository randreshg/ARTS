/******************************************************************************
** Copyright 2019 Battelle Memorial Institute
** Licensed under the Apache License, Version 2.0
******************************************************************************/
/// @file guid_names_no_rank.c
/// @brief An operation on an EDT or an event whose word names a home that is
///        no rank of the run ends the run at that operation.
///
/// Its message has nowhere to go, and whatever waited for its effect would
/// wait for good.  Each case takes a live object's word, moves its home past
/// the run's last rank and uses it: a satisfy of an event, a satisfy of an
/// EDT's slot.

#include "arts.h"

#include <stdint.h>
#include <string.h>

#define PAST_THE_RUN ((arts_guid_t)UINT64_C(50) << ARTS_WORD_RANK_SHIFT)

static void never(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
                  arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)paramv;
  (void)depc;
  (void)depv;
}

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  int argc = (int)paramv[0];
  char **argv = (char **)paramv[1];
  const char *name = argc > 1 ? argv[1] : "";

  if (strcmp(name, "event") == 0) {
    arts_guid_t e = arts_event_create(&ARTS_EVENT_HINT_COUNTED(1));
    arts_event_satisfy(e + PAST_THE_RUN, NULL_GUID);
  } else if (strcmp(name, "edt") == 0) {
    arts_guid_t t = arts_edt_create(never, 0, NULL, 1, NULL, NULL);
    arts_edt_satisfy_slot(t + PAST_THE_RUN, 0, NULL_GUID, DB_MODE_SCALAR);
  }
  arts_printf("FAIL: guid_names_no_rank: '%s' was let through\n", name);
  arts_shutdown();
}

int main(int argc, char **argv) { return arts_rt(argc, argv); }
