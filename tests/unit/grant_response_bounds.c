/* SPDX-License-Identifier: Apache-2.0
 *
 * A GRANT_RESPONSE is bounded by the bytes that arrived with it.  One shorter
 * than its header, or one whose header declares a trailer other than the
 * bytes that follow the header (nothing follows the trailer: a payload
 * travels one-sided), is a protocol violation only the receiving rank can
 * see, and it is fatal there (ARTS_ERROR, exit status 1) instead of being
 * read past or read as data.  The trailer is a version map (an eight-byte
 * count field, then the entries the header counts) on every cell but
 * INV under the OWNER read source, where it is the rank words the header
 * counts, one per word of a rank list of the run.  argv[1] names the case:
 *   short -- a packet one byte shorter than the header;
 *   map   -- a header for a live block declaring four trailer elements,
 *            followed by the eight bytes of an empty trailer alone (the
 *            map's count field; one rank word);
 *   trail -- a header for a live block declaring the trailer a run of one
 *            rank ships (no map entry; one rank word), followed by that
 *            trailer's eight bytes and one more byte;
 *   words -- (rank words only) a header naming the block's live descriptor
 *            on this rank and declaring two rank words, followed by exactly
 *            two: the bytes agree with the header, and the list of a run of
 *            one rank has one word.
 * Each packet is a heap allocation of exactly the size handed to the handler,
 * so a read past it is a sanitizer report as well.
 */
#include "arts.h"
#include "arts/coherence/coherence.h"
#include "arts/coherence/handlers.h"
#include "arts/gas/route_table.h"
#include "arts/transport/protocol.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

void main_edt(uint32_t paramc, const uint64_t *paramv, uint32_t depc,
              arts_edt_dep_t depv[]) {
  (void)paramc;
  (void)depc;
  (void)depv;
  int argc = (int)paramv[0];
  char **argv = (char **)paramv[1];
  const char *which = argc > 1 ? argv[1] : "";
  struct arts_msg_grant_response_packet_s hdr;
  memset(&hdr, 0, sizeof(hdr));
  if (strcmp(which, "short") == 0) {
    size_t size = sizeof(hdr) - 1;
    void *pkt = malloc(size);
    memcpy(pkt, &hdr, size);
    arts_handler_db_grant_response(pkt, size);
    free(pkt);
  } else if (strcmp(which, "map") == 0 || strcmp(which, "trail") == 0) {
    bool trail = strcmp(which, "trail") == 0;
    void *p = NULL;
    hdr.db_guid =
        arts_db_create(&p, 64, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
    arts_db_release(hdr.db_guid);
    hdr.header.rank = arts_get_current_rank();
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
    hdr.trailer_count = trail ? 1u : 4u;
    size_t size =
        sizeof(hdr) + sizeof(struct arts_msg_rank_word_s) + (trail ? 1u : 0u);
#else
    hdr.trailer_count = trail ? 0u : 4u;
    size_t size = sizeof(hdr) + sizeof(uint32_t) * 2 + (trail ? 1u : 0u);
#endif
    hdr.data_size = 64;
    unsigned char *pkt = (unsigned char *)calloc(1, size);
    memcpy(pkt, &hdr, sizeof(hdr));
    arts_handler_db_grant_response(pkt, size);
    free(pkt);
#if defined(ARTS_VALIDITY_INV) && defined(ARTS_READ_SOURCE_OWNER)
  } else if (strcmp(which, "words") == 0) {
    void *p = NULL;
    hdr.db_guid = arts_db_create(&p, 64, ARTS_DB, ARTS_DB_PROP_NONE, NULL);
    arts_db_release(hdr.db_guid);
    /* The answer's token names the descriptor its request was for: this
     * rank's own, which the block's name resolves to. */
    arts_shared_ptr_t h = arts_route_table_lookup_db(hdr.db_guid);
    if (h == NULL) {
      arts_printf("FAIL grant_response_bounds: the block it created is not "
                  "installed\n");
      arts_shutdown();
      return;
    }
    hdr.token = arts_db_token((struct arts_db_s *)arts_shared_get(h));
    hdr.header.rank = arts_get_current_rank();
    hdr.trailer_count = 2u;
    hdr.data_size = 64;
    size_t size = sizeof(hdr) + 2u * sizeof(struct arts_msg_rank_word_s);
    unsigned char *pkt = (unsigned char *)calloc(1, size);
    memcpy(pkt, &hdr, sizeof(hdr));
    arts_handler_db_grant_response(pkt, size);
    free(pkt);
    arts_shared_release(&h);
#endif
  } else {
    arts_printf("FAIL grant_response_bounds: unknown case '%s'\n", which);
    arts_shutdown();
    return;
  }
  arts_printf("FAIL grant_response_bounds: the '%s' packet was accepted\n",
              which);
  arts_shutdown();
}

int main(int argc, char **argv) { return arts_rt(argc, argv) != 0 ? 1 : 0; }
