#ifndef __PADC_H__
#define __PADC_H__

#include <vector>

struct PadcSlot {
  bool prefetch = false;             // P bit: a prefetch no demand has joined yet
  bool droppable = false;            // APD may drop it
  bool issued = false;               // a DRAM command of it has issued
  unsigned core = 0;                 // the core whose prefetch it is
  unsigned long long arrive_fs = 0;  // global time it entered DRAM
};

struct PadcState {
  bool aps = false;  // rank reads with the PADC rules
  bool apd = false;  // drop stale prefetches
  double promotion_threshold = 0.85;
  std::vector<double> accuracy;             // PAR per core, from the last closed interval
  std::vector<unsigned long long> drop_fs;  // per-core drop threshold
  unsigned long long now_fs = 0;            // global time, refreshed before every DRAM tick
  std::vector<PadcSlot> slots;              // indexed by a read's ingress_id
  /* APD asks this for a stale prefetch; when it returns true the glue has taken the
     read back, and the controller removes the slot's transactions from its buffer. */
  bool (*try_drop)(int slot) = nullptr;

  bool accurate(unsigned core) const { return accuracy[core] >= promotion_threshold; }
};

extern PadcState padc;

#endif  // __PADC_H__
