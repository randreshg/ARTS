/* Hermetic tests for what the registered pool reads from one node's meminfo
 * (arts_regpool_parse_node_room): the parser is pure over a stdio stream, so
 * every claim is checked here against synthetic meminfo text.  The claims:
 * `free` is the node's FREE pages and nothing else — a mapping placed on a
 * node by preference takes them and spills past them rather than reclaiming
 * that node's file cache; `reclaimable` is half of the pages on the node's
 * two file lists, active and inactive, less the dirty ones and the ones
 * under writeback — what the node gives beyond its free pages when pages
 * are moved to it — and counts no anonymous and no shared memory; a line the
 * stream lacks counts as zero; and an unreadable MemFree must not veto
 * placement. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "arts/memory/regpool.h"

static arts_regpool_node_room_t parse(const char *text) {
  FILE *f = fmemopen((void *)text, strlen(text), "r");
  assert(f != NULL);
  arts_regpool_node_room_t r = arts_regpool_parse_node_room(f);
  fclose(f);
  return r;
}

static void expect(const char *text, size_t free_kb, size_t reclaimable_kb) {
  arts_regpool_node_room_t r = parse(text);
  assert(r.free == free_kb * 1024);
  assert(r.reclaimable == reclaimable_kb * 1024);
}

static void expect_unknown(const char *text) {
  arts_regpool_node_room_t r = parse(text);
  assert(r.free == SIZE_MAX);
  assert(r.reclaimable == 0);
}

static size_t huge(const char *text, int node, size_t page, size_t block) {
  FILE *f = fmemopen((void *)text, strlen(text) + 1, "r");
  assert(f != NULL);
  size_t room = arts_regpool_parse_huge_room(f, node, page, block);
  fclose(f);
  return room;
}

int main(void) {
  /* Cache-heavy node: its free pages are all a preferred mapping lands on;
   * of the tens of GiB on the two file lists, half of what is neither dirty
   * nor under writeback counts as what the node can be made to give. */
  {
    const char *t = "Node 6 MemTotal:       130829040 kB\n"
                    "Node 6 MemFree:        150000 kB\n"
                    "Node 6 MemUsed:        130679040 kB\n"
                    "Node 6 Active(anon):   1000000 kB\n"
                    "Node 6 Inactive(anon): 2000000 kB\n"
                    "Node 6 Active(file):   24661016 kB\n"
                    "Node 6 Inactive(file): 47900732 kB\n"
                    "Node 6 Unevictable:    32 kB\n"
                    "Node 6 Dirty:          84 kB\n"
                    "Node 6 Writeback:      0 kB\n"
                    "Node 6 NFS_Unstable:   0 kB\n"
                    "Node 6 WritebackTmp:   0 kB\n"
                    "Node 6 HugePages_Total: 0\n";
    expect(t, 150000, (24661016 + 47900732 - 84) / 2);
  }

  /* The same cache counts the same however the kernel divides it between
   * the two lists: all of it active, all of it inactive, and a stream that
   * carries only one of the two lines. */
  expect("Node 3 MemFree:        1521000 kB\n"
         "Node 3 Active(file):   76973000 kB\n"
         "Node 3 Inactive(file): 0 kB\n"
         "Node 3 Dirty:          0 kB\n"
         "Node 3 Writeback:      0 kB\n",
         1521000, 76973000 / 2);
  expect("Node 3 MemFree:        1521000 kB\n"
         "Node 3 Active(file):   0 kB\n"
         "Node 3 Inactive(file): 76973000 kB\n",
         1521000, 76973000 / 2);
  expect("Node 3 MemFree:        1521000 kB\n"
         "Node 3 Active(file):   76973000 kB\n",
         1521000, 76973000 / 2);

  /* A node whose cache is all dirty or under writeback: reclaim would wait
   * on storage for every page of it, so none is counted — and more held
   * pages than file pages count none, never a negative amount. */
  expect("Node 1 MemFree:        4000 kB\n"
         "Node 1 Inactive(file): 1000000 kB\n"
         "Node 1 Dirty:          600000 kB\n"
         "Node 1 Writeback:      400000 kB\n",
         4000, 0);
  expect("Node 1 MemFree:        4000 kB\n"
         "Node 1 Inactive(file): 1000000 kB\n"
         "Node 1 Dirty:          900000 kB\n"
         "Node 1 Writeback:      900000 kB\n",
         4000, 0);
  expect("Node 1 MemFree:        4000 kB\n"
         "Node 1 Inactive(file): 1000000 kB\n"
         "Node 1 Dirty:          300000 kB\n"
         "Node 1 Writeback:      100000 kB\n",
         4000, 300000);

  /* Anon-full node: free pages and nothing reclaimable. */
  expect("Node 2 MemFree:        150000 kB\n"
         "Node 2 Active(anon):   90000000 kB\n"
         "Node 2 Inactive(anon): 30000000 kB\n"
         "Node 2 Shmem:          5000000 kB\n"
         "Node 2 Active(file):   0 kB\n"
         "Node 2 Inactive(file): 0 kB\n"
         "Node 2 Dirty:          0 kB\n",
         150000, 0);

  /* A field set carrying no file lines at all: nothing reclaimable. */
  expect("Node 0 MemTotal:       1000000 kB\n"
         "Node 0 MemFree:        123456 kB\n"
         "Node 0 MemUsed:        876544 kB\n",
         123456, 0);

  /* The file lines before MemFree: the order of the lines is no part of the
   * contract. */
  expect("Node 0 Inactive(file): 2000 kB\n"
         "Node 0 MemFree:        7 kB\n"
         "Node 0 Active(file):   1000 kB\n",
         7, 1500);

  /* No MemFree at all / empty stream / no meminfo text: unknown must not
   * veto placement, and nothing is counted reclaimable beside it. */
  expect_unknown("Node 0 MemTotal: 1 kB\n");
  expect_unknown("Node 0 Inactive(file): 5000000 kB\n");
  expect_unknown("");
  expect_unknown("not a meminfo stream\n\n\x01\x02 Node MemFree: kB\n");

  /* Field-name discrimination: no other field may be mistaken for one of
   * the five read, and suffix-less lines must not derail the scan. */
  expect("Node 1 Active:         777777 kB\n"
         "Node 1 Inactive:       666666 kB\n"
         "Node 1 Active(anon):   888888 kB\n"
         "Node 1 Inactive(anon): 555555 kB\n"
         "Node 1 HugePages_Total: 0\n"
         "Node 1 MemFree:        1000 kB\n"
         "Node 1 Active(file):   2000 kB\n"
         "Node 1 Inactive(file): 4000 kB\n"
         "Node 1 WritebackTmp:   3000 kB\n"
         "Node 1 FilePages:      9000 kB\n",
         1000, 3000);

  /* A complete per-node meminfo: the scan must hold against the full field
   * set — MemTotal, MemUsed, FilePages, SReclaimable, Shmem, plain
   * Active/Inactive and the (anon) variants must all be ignored. */
  {
    const char *t = "Node 0 MemTotal:       131792596 kB\n"
                    "Node 0 MemFree:        108191140 kB\n"
                    "Node 0 MemUsed:        23601456 kB\n"
                    "Node 0 SwapCached:            0 kB\n"
                    "Node 0 Active:          1510648 kB\n"
                    "Node 0 Inactive:       18994656 kB\n"
                    "Node 0 Active(anon):      63292 kB\n"
                    "Node 0 Inactive(anon):  4427004 kB\n"
                    "Node 0 Active(file):    1447356 kB\n"
                    "Node 0 Inactive(file): 14567652 kB\n"
                    "Node 0 Unevictable:        3072 kB\n"
                    "Node 0 Mlocked:               0 kB\n"
                    "Node 0 Dirty:               120 kB\n"
                    "Node 0 Writeback:            32 kB\n"
                    "Node 0 FilePages:      16317620 kB\n"
                    "Node 0 Mapped:           190428 kB\n"
                    "Node 0 AnonPages:       4188748 kB\n"
                    "Node 0 Shmem:            302652 kB\n"
                    "Node 0 KernelStack:       22612 kB\n"
                    "Node 0 PageTables:        24916 kB\n"
                    "Node 0 SecPageTables:         0 kB\n"
                    "Node 0 NFS_Unstable:          0 kB\n"
                    "Node 0 Bounce:                0 kB\n"
                    "Node 0 WritebackTmp:          0 kB\n"
                    "Node 0 KReclaimable:    1479140 kB\n"
                    "Node 0 Slab:            1955976 kB\n"
                    "Node 0 SReclaimable:    1479140 kB\n"
                    "Node 0 SUnreclaim:       476836 kB\n"
                    "Node 0 AnonHugePages:   3686400 kB\n"
                    "Node 0 ShmemHugePages:        0 kB\n"
                    "Node 0 ShmemPmdMapped:        0 kB\n"
                    "Node 0 FileHugePages:        0 kB\n"
                    "Node 0 FilePmdMapped:        0 kB\n"
                    "Node 0 HugePages_Total:     0\n"
                    "Node 0 HugePages_Free:      0\n"
                    "Node 0 HugePages_Surp:      0\n";
    expect(t, 108191140, (1447356 + 14567652 - 120 - 32) / 2);
  }

  /* Free huge pages: the blocks of 2 MiB and more of the node's own zones;
   * neither smaller blocks, however many, nor a device's zone, nor another
   * node's whose number begins alike. */
  {
    const char *t =
        "Node 0, zone      DMA      1      1      1      0      2      1"
        "      1      0      1      1      3 \n"
        "Node 0, zone    DMA32    147    130    120    205    178    151"
        "    118     70     41     18    479 \n"
        "Node 0, zone   Normal     87 1045205 2482560 1164209 241531  43198"
        "   5825   1727    790   3307    554 \n"
        "Node 1, zone   Normal 354854 2091965 524780 147661  44812  15605"
        "   5429   2711   1311    929    131 \n"
        "Node 1, zone  Movable      0      0      0      0      0      0"
        "      0      0      0      5      1 \n"
        "Node 12, zone   Normal      9      9      9      9      9      9"
        "      9      9      9      0      0 \n";
    const size_t mib = 1024 * 1024;
    assert(huge(t, 0, 4096, 2 * mib) == (3307 * 2 + 554 * 4) * mib);
    assert(huge(t, 1, 4096, 2 * mib) ==
           (929 * 2 + 131 * 4 + 5 * 2 + 1 * 4) * mib);
    assert(huge(t, 12, 4096, 2 * mib) == 0);
    assert(huge(t, 2, 4096, 2 * mib) == 0);
    assert(huge("", 0, 4096, 2 * mib) == 0);
    assert(huge("Node 0, zone   Normal \n", 0, 4096, 2 * mib) == 0);
  }

  printf("regpool_node_room: all cases passed\n");
  return 0;
}
