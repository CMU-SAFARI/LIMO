#include <array>
#include <iterator>
#include <vector>

#include "ramulator/base/base.h"
#include "ramulator/controller/controller_base.h"
#include "ramulator/controller/plugin/i_controller_plugin.h"
#include "ramulator/controller/scheduler/i_scheduler.h"

#include "padc.h"

namespace Ramulator {

/* FRFCFS (frfcfs.cpp) with the APS rules between reads: timing-ready first, then
   critical > row-hit > urgent > oldest. A pair involving a write or a maintenance request
   compares as in FRFCFS, so write scheduling is unchanged.

   APD runs here too, because the controller hands its buffers only to the scheduler. A
   prefetch that waits in the read buffer is therefore dropped on the next tick the
   controller looks there (not while a row it opened is still being served, or during a
   write drain): a few cycles late against thresholds of at least 100 core cycles. */
class PadcScheduler : public IScheduler, public Implementation {
  RAMULATOR_REGISTER_IMPLEMENTATION(IScheduler, PadcScheduler, "PADC")

  ControllerBase* m_ctrl = nullptr;
  std::vector<int> m_dropped;

  using Rank = std::array<bool, 4>;  // {timing-ready, critical, row hit, urgent}

 public:
  void init() override { m_ctrl = cast_parent<ControllerBase>(); }

  ReqBuffer::iterator get_best_request(ReqBuffer& buffer, RequestFilterRef filter) override {
    if (padc.apd)
      drop_stale_prefetches(buffer);

    auto candidate = buffer.end();
    Rank cand_rank{};
    for (auto it = buffer.begin(); it != buffer.end(); it++) {
      it->command = m_ctrl->get_preq_command(it->final_command, it->addr_vec);
      if (filter && !filter(*it))
        continue;
      Rank rank = rank_of(*it);
      if (candidate == buffer.end() || better(*it, rank, *candidate, cand_rank)) {
        candidate = it;
        cand_rank = rank;
      }
    }
    return candidate;
  }

 private:
  Rank rank_of(const Request& req) {
    bool ready = m_ctrl->check_timing(req.command, req.addr_vec);
    if (req.type_id != Request::Type::Read)
      return {ready, false, false, false};
    bool prefetch = req.ingress_id >= 0 && padc.slots[req.ingress_id].prefetch;
    bool accurate = padc.accurate(req.source_id);
    bool row_hit = m_ctrl->m_device.check_rowbuffer_hit(req.final_command, req.addr_vec, m_ctrl->m_clk);
    return {ready, !prefetch || accurate, row_hit, !prefetch && !accurate};
  }

  /* Whether a should be served before the incumbent b; a tie keeps b, as in FRFCFS. */
  static bool better(const Request& a, const Rank& ra, const Request& b, const Rank& rb) {
    if (ra[0] != rb[0])
      return ra[0];
    if (a.type_id == Request::Type::Read && b.type_id == Request::Type::Read && ra != rb)
      return ra > rb;
    return a.arrive < b.arrive;
  }

  static bool stale(const PadcSlot& slot) {
    return slot.prefetch && slot.droppable && !slot.issued && padc.now_fs - slot.arrive_fs > padc.drop_fs[slot.core];
  }

  /* A line is one or more transactions with the same slot; none has issued a command, so
     all of them are still in this buffer and go together. */
  void drop_stale_prefetches(ReqBuffer& buffer) {
    m_dropped.clear();
    for (auto it = buffer.begin(); it != buffer.end(); it++) {
      int slot = it->ingress_id;
      if (slot >= 0 && stale(padc.slots[slot]) && padc.try_drop(slot))
        m_dropped.push_back(slot);
    }
    if (m_dropped.empty())
      return;
    for (auto it = buffer.begin(); it != buffer.end();) {
      auto next = std::next(it);
      for (int slot : m_dropped) {
        if (it->ingress_id == slot) {
          buffer.remove(it);
          break;
        }
      }
      it = next;
    }
  }
};

/* Marks a prefetch's slot once a DRAM command of it issues (a PRE or ACT for it has
   already changed the bank), after which APD leaves it alone. */
class ScarabPadcPlugin : public IControllerPlugin, public Implementation {
  RAMULATOR_REGISTER_IMPLEMENTATION(IControllerPlugin, ScarabPadcPlugin, "ScarabPadc")

 public:
  void init() override {}

  void on_issue(const Request& req) override {
    if (req.ingress_id >= 0)
      padc.slots[req.ingress_id].issued = true;
  }
};

}  // namespace Ramulator
