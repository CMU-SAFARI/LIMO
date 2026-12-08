/*
 * Prefetch-Aware DRAM Controller (Lee, Mutlu, Narasiman, Patt, MICRO'08 /
 * IEEE TC'11) for the built-in DRAM model.
 *
 * Per-core prefetch accuracy (prefetches that entered the controller's request
 * buffer vs. prefetches a demand used) drives two policies:
 *  - APS: rank read requests ready > critical > row-hit > urgent > oldest, where
 *    critical = demand, or prefetch from a core whose accuracy reaches the
 *    promotion threshold; urgent = demand from a core below it.
 *  - APD: drop unscheduled prefetches older than a per-core threshold that
 *    grows with the core's accuracy.
 *
 * The caches report the two usefulness events through the hooks below. Both
 * are no-ops unless the memory controller runs a PADC scheduler.
 */

#ifndef PADC_H
#define PADC_H

#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "address.h"
#include "chrono.h"

namespace champsim::padc
{
// Core id meaning "not a prefetch that DRAM served as a prefetch", in
// responses, MSHRs, and cache blocks.
inline constexpr uint32_t no_core = std::numeric_limits<uint32_t>::max();

enum class scheduler_kind {
  baseline, // ChampSim's scheduler, unchanged: bank-ready first, then oldest
  frfcfs,   // bank-ready > row-hit > oldest (Rixner et al.)
  padc_aps, // PADC scheduling only (no dropping)
  padc      // PADC scheduling and dropping
};

scheduler_kind parse_scheduler_kind(const std::string& name);
std::string scheduler_kind_name(scheduler_kind kind);

// The knobs an online tuner may change while the simulation runs.
struct knobs {
  double promotion_threshold = 0.85;
  double drop_scale = 1.0; // multiplies every drop threshold
};

struct settings {
  scheduler_kind kind = scheduler_kind::baseline;
  knobs initial{};
  long long interval_cycles = 100000; // accuracy interval, in core cycles
  // Drop threshold per accuracy bucket [0,10), [10,30), [30,70), [70,100] %, in core cycles.
  std::array<long long, 4> drop_cycles{100, 1500, 50000, 100000};
  champsim::chrono::picoseconds core_period{250};
};

struct core_state {
  // Current interval
  uint64_t sent = 0; // PSC: prefetches that entered the request buffer
  uint64_t used = 0; // PUC: prefetches a demand used
  double accuracy = 1.0; // PAR: accuracy over the last closed interval

  // Phase totals, for the end-of-run report
  uint64_t total_sent = 0;
  uint64_t total_used = 0;
  uint64_t dropped = 0;
  uint64_t promoted = 0; // became demands while still waiting for DRAM
  double accuracy_sum = 0.0;
  uint64_t intervals = 0;
};

// Shared by the memory controller and its channels.
struct controller_state {
  settings cfg{};
  knobs live{};
  std::vector<core_state> cores{};
  champsim::chrono::clock::time_point next_interval{};

  [[nodiscard]] bool tracks_accuracy() const { return cfg.kind == scheduler_kind::padc || cfg.kind == scheduler_kind::padc_aps; }
  [[nodiscard]] bool drops() const { return cfg.kind == scheduler_kind::padc; }

  core_state& core(uint32_t cpu);
  [[nodiscard]] double accuracy(uint32_t cpu) const;
  [[nodiscard]] bool accurate(uint32_t cpu) const { return accuracy(cpu) >= live.promotion_threshold; }
  [[nodiscard]] champsim::chrono::clock::duration drop_threshold(uint32_t cpu) const;

  void count_sent(uint32_t cpu);
  void count_used(uint32_t cpu);
  void count_promoted(uint32_t cpu);

  // Close every accuracy interval that has elapsed by `now`.
  void roll_intervals(champsim::chrono::clock::time_point now);
  void reset_phase_totals();
};

// A demand joined an in-flight prefetch of this block (the paper's P-bit
// reset): if the prefetch still waits for DRAM, it becomes a demand.
void demand_merged(champsim::address addr);

// A demand used a line that DRAM delivered as a prefetch of core `cpu`.
void prefetch_used(uint32_t cpu);
} // namespace champsim::padc

#endif
