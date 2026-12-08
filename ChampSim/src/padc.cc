#include "padc.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <stdexcept>

namespace champsim::padc
{
scheduler_kind parse_scheduler_kind(const std::string& name)
{
  if (name == "default") {
    return scheduler_kind::baseline;
  }
  if (name == "frfcfs") {
    return scheduler_kind::frfcfs;
  }
  if (name == "padc-aps") {
    return scheduler_kind::padc_aps;
  }
  if (name == "padc") {
    return scheduler_kind::padc;
  }
  throw std::invalid_argument("unknown DRAM scheduler '" + name + "' (expected default | frfcfs | padc-aps | padc)");
}

std::string scheduler_kind_name(scheduler_kind kind)
{
  switch (kind) {
  case scheduler_kind::baseline:
    return "default";
  case scheduler_kind::frfcfs:
    return "frfcfs";
  case scheduler_kind::padc_aps:
    return "padc-aps";
  case scheduler_kind::padc:
    return "padc";
  }
  return "?";
}

core_state& controller_state::core(uint32_t cpu)
{
  assert(cpu != no_core);
  if (cpu >= std::size(cores)) {
    cores.resize(cpu + 1);
  }
  return cores[cpu];
}

double controller_state::accuracy(uint32_t cpu) const { return cpu < std::size(cores) ? cores[cpu].accuracy : 1.0; }

champsim::chrono::clock::duration controller_state::drop_threshold(uint32_t cpu) const
{
  const double acc = accuracy(cpu);
  const std::size_t bucket = acc < 0.10 ? 0 : acc < 0.30 ? 1 : acc < 0.70 ? 2 : 3;
  const double picos = static_cast<double>(cfg.drop_cycles[bucket]) * live.drop_scale * static_cast<double>(cfg.core_period.count());
  // A huge scale (e.g. 2^60 from a tuner bound) means "never drop"
  if (!(picos < static_cast<double>(champsim::chrono::clock::duration::max().count()) / 2)) {
    return champsim::chrono::clock::duration::max();
  }
  return champsim::chrono::clock::duration{std::llround(std::max(picos, 0.0))};
}

void controller_state::count_sent(uint32_t cpu)
{
  if (cpu == no_core) {
    return;
  }
  auto& c = core(cpu);
  ++c.sent;
  ++c.total_sent;
}

void controller_state::count_used(uint32_t cpu)
{
  if (cpu == no_core) {
    return;
  }
  auto& c = core(cpu);
  ++c.used;
  ++c.total_used;
}

void controller_state::count_promoted(uint32_t cpu)
{
  if (cpu == no_core) {
    return;
  }
  count_used(cpu);
  ++core(cpu).promoted;
}

void controller_state::roll_intervals(champsim::chrono::clock::time_point now)
{
  const auto interval = cfg.core_period * cfg.interval_cycles;
  while (now >= next_interval) {
    for (auto& c : cores) {
      // An interval without prefetches says nothing new: keep the old accuracy
      if (c.sent > 0) {
        c.accuracy = std::clamp(static_cast<double>(c.used) / static_cast<double>(c.sent), 0.0, 1.0);
      }
      c.accuracy_sum += c.accuracy;
      ++c.intervals;
      c.sent = 0;
      c.used = 0;
    }
    next_interval += interval;
  }
}

void controller_state::reset_phase_totals()
{
  for (auto& c : cores) {
    c.total_sent = 0;
    c.total_used = 0;
    c.dropped = 0;
    c.promoted = 0;
    c.accuracy_sum = 0.0;
    c.intervals = 0;
  }
}
} // namespace champsim::padc
