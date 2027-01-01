/* SPDX-License-Identifier: Apache-2.0
 *
 * The arithmetic of EDT stealing: what a rank makes of the words its workers
 * write.  Pure functions of their arguments; no runtime state.
 *
 * Times are in ns, and a time of 0 means unknown where an entry says so.  The
 * words behind the arguments are written while they are read, so a reading may
 * be below an earlier one: a difference is 0 where it would be negative, and a
 * largest reading once seen is never replaced by a smaller one.
 */
#ifndef ARTS_EDT_STEAL_RULES_H
#define ARTS_EDT_STEAL_RULES_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The busy word: a sum of 63 bits above a mark.  Marked, the sum lacks the
 * reader's clock, so a stretch still under way reads true and needs no store
 * before its end.  A clock older than the mark reads low by the difference,
 * never below 0.  A worker taken off its CPU between its clock read and the
 * store that ends a stretch leaves the word reading high by that time: a look
 * that takes such a sum drops the later, lower ones until the worker's busy
 * time has caught up, and counts the bodies ended meanwhile as one, so the long
 * body comes out too long, never too short. */
static inline bool arts_steal_busy_marked(uint64_t word) {
  return (word & 1u) != 0u;
}

/* The sum at `now`. */
static inline uint64_t arts_steal_busy_at(uint64_t word, uint64_t now) {
  if (!arts_steal_busy_marked(word)) {
    return word >> 1;
  }
  /* Modulo 2^63; a negative sum has the highest of its bits set. */
  const uint64_t sum = ((word >> 1) + now) << 1;
  return (sum >> 63) != 0u ? 0u : sum >> 1;
}

/* Of an unmarked word: a busy stretch begins. */
static inline uint64_t arts_steal_busy_begin(uint64_t word, uint64_t now) {
  return (((word >> 1) - now) << 1) | 1u;
}

/* Of a marked word: the stretch ends. */
static inline uint64_t arts_steal_busy_end(uint64_t word, uint64_t now) {
  return arts_steal_busy_at(word, now) << 1;
}

/* The mean body over the latest bodies of a rank: the totals as last seen
 * (`ended_seen`, all that ever ended, alone decides whether the mean is known)
 * and the two sums it is taken from.  All zero at the start. */
struct arts_steal_mean_s {
  uint64_t busy_seen;
  uint64_t ended_seen;
  uint64_t busy;
  uint64_t ended;
};

void arts_steal_mean_look(struct arts_steal_mean_s *m, uint64_t busy_total,
                          uint64_t ended_total, unsigned int workers);

/* 0: unknown.  `running`: the workers in a body now, whose part so far is in
 * the busy time. */
uint64_t arts_steal_mean_ns(const struct arts_steal_mean_s *m,
                            unsigned int running, unsigned int workers);

/* The long body: the length of the body in which a moment of the rank's busy
 * time falls, sampled.  s1 sums the growths of the workers' busy times, s2 each
 * growth times the body length it stands for. */
struct arts_steal_long_s {
  double s1;
  double s2;
};

/* One a worker, all zero at the start. */
struct arts_steal_long_at_s {
  uint64_t bodies; /* at the look at which `bodies` last moved, */
  uint64_t busy;   /* and the busy time then */
  uint64_t seen;   /* the busy time at the look before this one */
  uint64_t carry;  /* its growth in the interval that ended at the look `busy`
                      is of: where the body under way then may have begun */
};

/* At every look for every worker, whether its bodies moved or not.  The bodies
 * that ended since the look before count as one, unless this look came late:
 * then they share the time that passed evenly.  All of it is in s1 either way.
 * Returns whether it halved both sums. */
bool arts_steal_long_look(struct arts_steal_long_s *l,
                          struct arts_steal_long_at_s *at, uint64_t bodies,
                          uint64_t busy, unsigned int workers);

/* Never unknown: without a sample, or while the mean is not known, a guess on
 * the long side. */
uint64_t arts_steal_long_ns(const struct arts_steal_long_s *l, bool mean_known);

/* A part of both sums leaves them, or comes back.  More than there is leaves
 * no sample. */
void arts_steal_long_less(struct arts_steal_long_s *l, double time,
                          double squares);
void arts_steal_long_more(struct arts_steal_long_s *l, double time,
                          double squares);

/* The pool: the kinds of which some bodies ended here, but too few to know the
 * kind by.  Whether it may leave the long body's sums: `ever` is its whole
 * time, `time` and `squares` its part of the sums, `quiet_ns` the rank's busy
 * time since it last grew by a part that weighs. */
bool arts_steal_pool_departs(const struct arts_steal_long_s *l, double ever,
                             double time, double squares, double quiet_ns);

/* The bodies of one kind, all that were ever timed, as last seen; their number
 * alone decides whether the kind is known.  All zero at the start. */
struct arts_steal_kind_s {
  uint64_t timed_seen;
  uint64_t time_seen;
  double squares_seen;
};

void arts_steal_kind_look(struct arts_steal_kind_s *k, uint64_t timed,
                          uint64_t time, double squares);

/* Whether so few bodies of the kind were timed that it is not known. */
bool arts_steal_kind_few(const struct arts_steal_kind_s *k);

/* Whether a worker times its next body of a kind of which it has begun `begun`
 * and timed `timed`, in `time` ns: every one of the first, then a part of them
 * where they are so short that the clock would weigh. */
bool arts_steal_kind_times(uint32_t begun, uint64_t timed, uint64_t time);

/* The most EDTs of a gift out of `queued`, `cap` at most. */
unsigned int arts_steal_most(uint64_t queued, unsigned int cap);

/* The last times of one thing that happens again and again, in a ring. */
#define ARTS_STEAL_LAST 16u
struct arts_steal_last_s {
  uint64_t ns[ARTS_STEAL_LAST];
  uint64_t seen; /* ever */
};
void arts_steal_last_add(struct arts_steal_last_s *l, uint64_t ns);
/* Their median; 0: none came yet. */
uint64_t arts_steal_last_ns(const struct arts_steal_last_s *l);
/* The median of `n` values, which it puts in order; 0 of none. */
uint64_t arts_steal_median(uint64_t *v, unsigned int n);

/* The old end of one deque, watched from look to look: the EDT there waits
 * until a worker of this rank takes it, and how long that took is the stay of
 * one that lay there.  Zero at the start. */
struct arts_steal_end_s {
  bool open;         /* an EDT lies there */
  uint64_t left;     /* how many left the deque at that end before it */
  uint64_t since_ns; /* since when no worker took there */
};
/* `left` is the deque's count now, `empty` whether it holds nothing.  The EDTs
 * that left since the watch began share the time that passed, and the stay of
 * each, its share, is added to `last` once: so a stay shorter than the time
 * between two looks reads true where more than one ended in it. */
void arts_steal_end_look(struct arts_steal_end_s *end,
                         struct arts_steal_last_s *last, uint64_t left,
                         bool empty, uint64_t now);
/* This thread took the EDT there: no worker did, and the one behind it lies
 * there as long as no worker came. */
void arts_steal_end_given(struct arts_steal_end_s *end);
/* How long an EDT at that end still stays: the median of the last stays of the
 * rank's ends, and, where the EDT at place `at` is the one that is watched, no
 * less than half of the time that has been there, since ends that stay long are
 * the ones of which none was seen to leave. */
uint64_t arts_steal_end_stay_ns(const struct arts_steal_end_s *end,
                                const struct arts_steal_last_s *last,
                                uint64_t at, uint64_t now);

/* What the move of an EDT takes, from the take to its being ready on this rank,
 * which asks: `ready_ns` is the median of the last ones' times from the ask on,
 * of `ready`, and `answer_ns` that of the last answers to asks, whose way back
 * alone is the move's; `trip_ns` is the shortest answer.  Until a few moved, or
 * one that was `probed`, the start's estimate: a multiple of that one on the
 * long side.  0: no answer came yet. */
uint64_t arts_steal_move_ns(uint64_t ready_ns, unsigned int ready, bool probed,
                            uint64_t answer_ns, uint64_t trip_ns);

/* A reading of the move that refuses every EDT also refuses what would renew
 * it.  So where a reading that did refuse one is above the start's estimate,
 * and the rank was idle without a gift for a multiple of it, one EDT may go by
 * that estimate, as a probe: this is the estimate, or 0 where none may. */
uint64_t arts_steal_probe_ns(uint64_t move_ns, uint64_t trip_ns,
                             uint64_t idle_ns);
/* Whether a probe that was ready `ready_ns` after its ask shows the older times
 * to be out of date: its move took less than the reading that refused, and is
 * the reading from then on.  Else its time is one more beside them. */
bool arts_steal_probe_clears(uint64_t ready_ns, uint64_t answer_ns,
                             uint64_t trip_ns, uint64_t refused_ns);

/* What an ask is judged by. */
struct arts_steal_terms_s {
  uint64_t move_ns[2]; /* of an EDT without blocks, and with some */
  uint64_t body_ns;    /* of an EDT, on either rank; UINT64_MAX: unknown */
  unsigned int want;
  unsigned int factor; /* of the move's time */
};

/* A gift as it grows; zero at the start. */
struct arts_steal_gift_s {
  unsigned int edts;
  uint64_t bodies_ns; /* the sum of their bodies */
  bool blocks;        /* one of them names a block */
};

/* Whether any EDT may still join: beyond those asked for only while the gift's
 * bodies are known and short beside the move and none of them names a block:
 * the next one most often names one too then. */
bool arts_steal_gift_open(const struct arts_steal_gift_s *g,
                          const struct arts_steal_terms_s *t);

/* Whether an EDT, with blocks or without, begins sooner there than here, where
 * it would after `stay_ns`, even if its move took `factor` times what it does.
 * Beyond the EDTs asked for only one without blocks goes, while the gift is
 * open, and in its turn behind those that the asking workers begin before it.
 */
bool arts_steal_gift_takes(const struct arts_steal_gift_s *g, bool blocks,
                           const struct arts_steal_terms_s *t,
                           uint64_t stay_ns);

/* The EDT is in the gift. */
void arts_steal_gift_add(struct arts_steal_gift_s *g, bool blocks,
                         const struct arts_steal_terms_s *t);

/* a + b and a x b, or the largest value. */
uint64_t arts_steal_sum(uint64_t a, uint64_t b);
uint64_t arts_steal_times(uint64_t a, uint64_t b);

/* One worker as one look read it. */
struct arts_steal_seen_s {
  uint64_t begun;      /* the gifts it began */
  uint64_t idle_since; /* 0: not idle */
  uint64_t busy;       /* the busy time at the look's clock */
  uint64_t bodies;     /* the bodies it ended */
  uint32_t last_gift;  /* the body run last, or running, was given */
  uint64_t number;     /* read last: of the gift that the marks are of, or of a
                          later one */
};

/* Whether the worker runs a given EDT, as its marks say it: the body it ran
 * last was a gift, and it is not idle.  That is also so in the gift's epilogue,
 * while the worker makes a delivery after the gift, and between the clearing of
 * its idle mark and that of its gift mark as its next body begins.  A gift that
 * runs is never missed where `begun`, read before the marks, counts it; one
 * that has just begun may be. */
static inline bool arts_steal_gift_runs(const struct arts_steal_seen_s *w) {
  return w->last_gift != 0u && w->idle_since == 0u;
}

/* How long some worker has been idle while no gift came; `gift_ns` is when the
 * last one did. */
uint64_t arts_steal_idle_ns(const struct arts_steal_seen_s *w,
                            unsigned int workers, uint64_t now,
                            uint64_t gift_ns);

/* For how many EDTs to ask: the workers idle for longer than the patience, or
 * since a gift ended, less the EDTs given to this rank that none has begun. */
unsigned int arts_steal_want(const struct arts_steal_seen_s *w,
                             unsigned int workers, uint64_t now,
                             uint64_t patience_ns, uint64_t gifts_waiting);

/* Whom to ask next, and not before `until`. */
struct arts_steal_turn_s {
  unsigned int peer;
  unsigned int nones; /* counted since the last pause or gift */
  uint64_t pause_ns;  /* the next pause */
  uint64_t until;
};

/* This rank is `me` of `ranks`, at least two; `first` says where to begin. */
void arts_steal_turn_start(struct arts_steal_turn_s *t, unsigned int me,
                           unsigned int ranks, uint64_t first);
/* The peer had none: the next one's turn.  After a NONE from each, a pause,
 * twice as long each time up to a bound: so a peer that has something to give
 * is asked within one turn and one pause, however many ranks there are.  A NONE
 * that only taught the trip time is not counted. */
void arts_steal_turn_none(struct arts_steal_turn_s *t, unsigned int me,
                          unsigned int ranks, bool counted, uint64_t now);
/* The rank that gave is asked first again, and the pauses begin again at the
 * shortest: nothing else shortens them. */
void arts_steal_turn_gift(struct arts_steal_turn_s *t, unsigned int giver);

/* How many long bodies a worker is idle before its rank asks: more after a
 * HARM, less after a gift that met none and left its worker nothing to run.  A
 * HARM is taken for the gifts begun or beginning and not judged, or, if there
 * is none, for the one judged last.  One gift moves the level once, up or down,
 * but for one case on the side that asks later: HARMs of a gift that is flagged
 * and still runs, with no other open, are taken for the one judged last.  Zero
 * at the start but for the first two. */
struct arts_steal_patience_s {
  unsigned int level;
  bool adapts; /* else the level never moves */
  uint64_t harms_seen;
  /* The gift judged last: whether without a HARM, and then the level before its
   * end. */
  bool last_clean;
  unsigned int last_level;
};
enum {
  ARTS_STEAL_LOOK_HARM = 1,  /* HARMs were counted */
  ARTS_STEAL_LOOK_HALVED = 2 /* the level fell */
};

/* What the judge keeps of one worker, zero at the start.  A worker runs its
 * gifts one after another, so one number is a flag for each. */
struct arts_steal_judged_s {
  uint64_t judged; /* up to which count its gifts are flagged or judged */
};

/* A worker's gifts read once more: the count with acquire, then the number. */
struct arts_steal_again_s {
  uint64_t begun;
  uint64_t number;
};

/* One look, at every one of which it is called, whether or not a gift is here.
 * `harms` is the sum over all threads, read after `w`; `again` was read after
 * `harms`, and is not looked at where the sum has not grown.  Where the order
 * of what fell between two looks is not known, the one that asks later is
 * taken.
 *
 * `walking`: some thread read the marks and may still add the HARM it saw.  A
 * gift that ended is then judged at a later look, so that no HARM it met comes
 * after its judgement.
 *
 * Returns ARTS_STEAL_LOOK_* bits; *charged gets the HARMs counted, of which
 * each moved the level or met it at its bound. */
unsigned int arts_steal_patience_look(struct arts_steal_patience_s *p,
                                      struct arts_steal_judged_s *judged,
                                      const struct arts_steal_seen_s *w,
                                      const struct arts_steal_again_s *again,
                                      uint64_t harms, unsigned int workers,
                                      bool walking, unsigned int *charged);

#ifdef __cplusplus
}
#endif

#endif /* ARTS_EDT_STEAL_RULES_H */
