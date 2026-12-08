/* Copyright 2020 HPS/SAFARI Research Groups
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

/***************************************************************************************
 * File         : ramulator.cc
 * Author       : SAFARI research group
 * Date         : 6/12/2018
 * Description  : Defines an interface to Ramulator
 ***************************************************************************************/

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <deque>
#include <list>
#include <map>
#include <utility>
#include <vector>

extern "C" {
#include "globals/assert.h"
#include "globals/utils.h"

#include "core.param.h"
#include "general.param.h"
#include "memory/memory.param.h"
#include "ramulator.param.h"

#include "memory/memory.h"

#include "freq.h"
#include "ramulator.h"
#include "statistics.h"
}

#include "dram_backend.h"
#include "padc.h"

/**************************************************************************************/
/* Macros */

#define DEBUG(proc_id, args...) _DEBUG(proc_id, DEBUG_MEMORY, ##args)

/**************************************************************************************/

DramBackend* backend = NULL;
Ramulator_Config ramulator_config;

void enqueue_response(long addr);

std::deque<std::pair<long, Mem_Req*>> resp_queue;  // completed reads and acknowledged writes that need to
                                                   // be sent back to Scarab

std::map<long, std::list<Mem_Req*>> inflight_read_reqs;

/* Request accounting, printed at finish: every read the backend accepted completes, is
   dropped by PADC or is still in flight, and every acknowledged write reaches Scarab or is
   still queued. */
Counter glue_reads_sent = 0, glue_reads_completed = 0, glue_reads_dropped = 0;
Counter glue_writes_sent = 0, glue_writes_acked = 0;

/* PADC (padc.h): per-core prefetch accuracy and the slots of the prefetches in DRAM, kept
   here and read by the Ramulator 2 scheduler. An interval with no prefetch keeps the old
   accuracy; accuracy starts at 1 (every prefetch critical). */
PadcState padc;
static bool padc_on = false;
static Counter padc_interval_fs = 0;
static Counter padc_next_fs = 0;
static std::vector<Counter> padc_sent; /* PSC, current interval */
static std::vector<Counter> padc_used; /* PUC, current interval */
static std::vector<Mem_Req*> padc_slot_req; /* the request each slot belongs to */
static std::vector<int> padc_free_slots;
static std::vector<Mem_Req*> padc_dropped; /* taken back during this tick, released after it */
static double padc_drop_scale = 1.0;       /* PADC_DROP_SCALE, or the online tuner's value */
/* the paper's drop thresholds (core cycles) per accuracy bucket
   [0,10), [10,30), [30,70), [70,100] percent */
static const double PADC_DROP_CYCLES[4] = {100, 1500, 50000, 100000};

static void padc_init();
static int padc_alloc_slot(Mem_Req* req);
static void padc_free_slot(Mem_Req* req);
static void padc_roll_intervals(Counter now);
static bool padc_try_drop(int slot);
static void padc_release_dropped();

void ramulator_init() {
  ASSERTM(0, ICACHE_LINE_SIZE == DCACHE_LINE_SIZE,
          "Ramulator"
          "integration currently support only equal instruction and"
          "data cache line sizes! Currently, ICACHE_LINE_SIZE=%d, "
          "DCACHE_LINE_SIZE=%d \n",
          ICACHE_LINE_SIZE, DCACHE_LINE_SIZE);
  /* Every read in DRAM holds an l1_mshr entry, so the file bounds each channel's read
     queue and a read is never refused. */
  ASSERTM(0, L1_MSHRS <= RAMULATOR_READQ_ENTRIES, "L1_MSHRS=%u exceeds RAMULATOR_READQ_ENTRIES=%u\n", L1_MSHRS,
          RAMULATOR_READQ_ENTRIES);

  if (!strcmp(DRAM_BACKEND, "ramulator1")) {
    FATAL_ERROR(0,
                "dram_backend ramulator1: Ramulator 1 was removed by the commit \"ramulator: delete Ramulator 1\"; "
                "build the scarab commit before it to use Ramulator 1\n");
  }
  if (strcmp(DRAM_BACKEND, "ramulator2")) {
    FATAL_ERROR(0, "Unknown dram_backend %s (the only one is ramulator2)\n", DRAM_BACKEND);
  }
  backend = ramulator2_backend_create(&enqueue_response);
  backend->get_config(&ramulator_config);
  padc_init();

  DPRINTF("Initialized Ramulator. \n");
}

void ramulator_finish() {
  backend->finish();

  Counter writes_queued = 0;
  for (auto& resp : resp_queue)
    writes_queued += resp.second->type == MRT_WB;
  if (padc_on) {
    DPRINTF("DRAM glue: reads sent %llu completed %llu dropped %llu inflight %zu; writes sent %llu acked %llu "
            "inflight %llu\n",
            glue_reads_sent, glue_reads_completed, glue_reads_dropped, inflight_read_reqs.size(), glue_writes_sent,
            glue_writes_acked, writes_queued);
  } else {
    DPRINTF("DRAM glue: reads sent %llu completed %llu inflight %zu; writes sent %llu acked %llu inflight %llu\n",
            glue_reads_sent, glue_reads_completed, inflight_read_reqs.size(), glue_writes_sent, glue_writes_acked,
            writes_queued);
  }

  delete backend;
}

int ramulator_send(Mem_Req* scarab_req) {
  ASSERTM(scarab_req->proc_id, scarab_req->state == MRS_MEM_NEW,
          "A"
          " request in state %d cannot be issued to Ramulator\n",
          scarab_req->state);

  // only MRT_WB should result in a DRAM write. A plain store miss should still
  // result in a DRAM read
  bool is_write = false;
  if (scarab_req->type == MRT_WB)
    is_write = true;
  else if (scarab_req->type == MRT_DFETCH || scarab_req->type == MRT_DSTORE || scarab_req->type == MRT_IFETCH ||
           scarab_req->type == MRT_IPRF || scarab_req->type == MRT_DPRF || scarab_req->type == MRT_UOCPRF ||
           scarab_req->type == MRT_FDIPPRFON || scarab_req->type == MRT_FDIPPRFOFF ||
           scarab_req->type == MRT_FDIPPRFALT)
    is_write = false;
  else
    ASSERTM(scarab_req->proc_id, false, "Ramulator: Currently unsupported Scarab request type: %d\n", scarab_req->type);

  long addr = scarab_req->phys_addr;

  // printf("Ramulator: Received a (%s) request to address %llu\n",
  // Mem_Req_Type_str(scarab_req->type), scarab_req->addr);

  // does inflight_read_reqs have the proc_id in the req?
  auto it_scarab_req = inflight_read_reqs.find(addr);
  if (it_scarab_req != inflight_read_reqs.end() && !is_write) {
    DEBUG(scarab_req->proc_id, "Ramulator: Duplicate (%s) request to address %llx\n",
          Mem_Req_Type_str(scarab_req->type), scarab_req->addr);
    // Can have duplicate Ifetch and Dfetch requests, but only one of each
    ASSERT(0, it_scarab_req->second.size() <= 1);

    /* save it as an inflight request so later it will be moved to the resp_queue
     * at the same time with the older request */
    inflight_read_reqs[addr].push_back(scarab_req);

    /* PADC: anything but a data prefetch joining the read makes it critical and
       undroppable; a demand also makes the prefetch useful */
    Mem_Req* fetcher = it_scarab_req->second.front();
    if (padc_on && scarab_req->type != MRT_DPRF && fetcher->padc_slot >= 0) {
      if (mem_req_type_is_demand(scarab_req->type))
        ramulator_padc_demand_joined(fetcher);
      padc.slots[fetcher->padc_slot].prefetch = false;
      padc.slots[fetcher->padc_slot].droppable = false;
    }

    scarab_req->mem_queue_cycle = cycle_count;
    return true;  // a request to the same address is already issued
  }

  int padc_slot = padc_on && !is_write ? padc_alloc_slot(scarab_req) : -1;
  bool is_sent = backend->send(addr, is_write, scarab_req->proc_id, padc_slot);
  ASSERTM(scarab_req->proc_id, is_sent || is_write,
          "Ramulator refused a read the l1_mshr bound should have made room for\n");

  if (is_sent) {
    STAT_EVENT(scarab_req->proc_id, POWER_MEMORY_CTRL_ACCESS);

    if (!is_write) {
      ASSERTM(0, inflight_read_reqs.find(addr) == inflight_read_reqs.end(),
              "ERROR: A read request to the same address shouldn't be sent "
              "multiple times to Ramulator\n");
      inflight_read_reqs[addr].push_back(scarab_req);
      STAT_EVENT(scarab_req->proc_id, POWER_MEMORY_CTRL_READ);
      glue_reads_sent++;
    } else {
      STAT_EVENT(scarab_req->proc_id, POWER_MEMORY_CTRL_WRITE);
      /* Writes are posted: acknowledged once the controller accepts them, returning the way read data does. */
      resp_queue.push_back(std::make_pair(addr, scarab_req));
      glue_writes_sent++;
    }

    scarab_req->mem_queue_cycle = cycle_count;
  }

  if (is_sent) {
    DEBUG(scarab_req->proc_id, "Ramulator: The request has been enqueued.\n");
  } else {
    DEBUG(scarab_req->proc_id, "Ramulator: The request has been rejected. Queue full?\n");
  }

  return (int)is_sent;
}

/* Called by the backend when the read to addr completes: every Scarab request merged onto it
   is answered together. */
void enqueue_response(long addr) {
  ASSERTM(0, inflight_read_reqs.find(addr) != inflight_read_reqs.end(),
          "ERROR: A corresponding Scarab request was not found for the "
          "Ramulator request that read address: %lu\n",
          addr);

  auto it_scarab_req = inflight_read_reqs.find(addr);
  for (auto req : it_scarab_req->second) {
    if (req->padc_slot >= 0)
      padc_free_slot(req);
    resp_queue.push_back(std::make_pair(it_scarab_req->first, req));
  }
  inflight_read_reqs.erase(it_scarab_req);
  glue_reads_completed++;
}

void ramulator_tick() {
  if (padc_on) {
    Counter now = freq_time();
    if (now >= padc_next_fs)
      padc_roll_intervals(now);
    padc.now_fs = now;
  }

  backend->tick();
  STAT_EVENT(0, DRAM_CYCLES);

  if (!padc_dropped.empty())
    padc_release_dropped();

  /* A returning line already holds its LLC MSHR, which is what bounded how many could be
     in DRAM at once, so nothing can refuse it here. */
  if (resp_queue.size() > 0) {
    Mem_Req* req = resp_queue.front().second;
    DEBUG(req->proc_id, "Ramulator: Completing a (%s) request to address %llx\n", Mem_Req_Type_str(req->type),
          req->addr);
    glue_writes_acked += req->type == MRT_WB;
    mem_complete_bus_in_access(req, 0);
    resp_queue.pop_front();
  }
}

const Ramulator_Config* ramulator_get_config() {
  ASSERTM(0, backend, "The DRAM configuration is not known before ramulator_init\n");
  return &ramulator_config;
}

int ramulator_get_chip_width() {
  return backend->get_chip_width();
}

int ramulator_get_chip_size() {
  return backend->get_chip_size();
}

int ramulator_get_num_chips() {
  return backend->get_num_chips();
}

int ramulator_get_chip_row_buffer_size() {
  return backend->get_chip_row_buffer_size();
}

Mem_Req* ramulator_search_queue(long phys_addr, Mem_Req_Type type) {
  ASSERTM(0,
          (type == MRT_IFETCH) || (type == MRT_DFETCH) || (type == MRT_IPRF) || (type == MRT_DPRF) ||
              (type == MRT_DSTORE) || (type == MRT_MIN_PRIORITY) || (type == MRT_FDIPPRFON) ||
              (type == MRT_FDIPPRFOFF) || (type == MRT_FDIPPRFALT) || (type == MRT_UOCPRF),
          "Ramulator: Cannot search write requests in Ramulator request queue\n");
  auto it_req = inflight_read_reqs.find(phys_addr);

  // Search request queue
  if (it_req != inflight_read_reqs.end()) {
    for (auto req : it_req->second) {
      if ((req->type == MRT_IFETCH || req->type == MRT_IPRF || req->type == MRT_FDIPPRFON ||
           req->type == MRT_FDIPPRFOFF || req->type == MRT_FDIPPRFALT || req->type == MRT_UOCPRF) &&
          (type == MRT_IFETCH || type == MRT_IPRF || type == MRT_FDIPPRFON || type == MRT_FDIPPRFOFF ||
           type == MRT_FDIPPRFALT || type == MRT_UOCPRF))
        return req;
      else if ((req->type == MRT_DFETCH || req->type == MRT_DPRF || req->type == MRT_DSTORE) &&
               (type == MRT_DFETCH || type == MRT_DPRF || type == MRT_DSTORE))
        return req;
    }
  }

  // Search response queue
  for (auto resp : resp_queue) {
    if (resp.first == phys_addr) {
      if ((resp.second->type == MRT_IFETCH || resp.second->type == MRT_IPRF || resp.second->type == MRT_FDIPPRFON ||
           resp.second->type == MRT_FDIPPRFOFF || resp.second->type == MRT_FDIPPRFALT ||
           resp.second->type == MRT_UOCPRF) &&
          (type == MRT_IFETCH || type == MRT_IPRF || type == MRT_FDIPPRFON || type == MRT_FDIPPRFOFF ||
           type == MRT_FDIPPRFALT || type == MRT_UOCPRF))
        return resp.second;
      else if ((resp.second->type == MRT_DFETCH || resp.second->type == MRT_DPRF || resp.second->type == MRT_DSTORE) &&
               (type == MRT_DFETCH || type == MRT_DPRF || type == MRT_DSTORE))
        return resp.second;
    }
  }

  return NULL;
}

/**************************************************************************************/
/* PADC (padc.h) */

static void padc_update_drop_thresholds() {
  for (uns p = 0; p < NUM_CORES; p++) {
    double acc = padc.accuracy[p];
    uns bucket = acc < 0.10 ? 0 : acc < 0.30 ? 1 : acc < 0.70 ? 2 : 3;
    double fs = PADC_DROP_CYCLES[bucket] * (double)CHIP_CYCLE_TIME * padc_drop_scale;
    /* a huge scale means "never drop" */
    padc.drop_fs[p] = fs < 1e18 ? (unsigned long long)llround(MAX2(fs, 0.0)) : ULLONG_MAX;
  }
}

static void padc_init() {
  padc_on = !strcmp(RAMULATOR_SCHEDULING_POLICY, "PADC") || !strcmp(RAMULATOR_SCHEDULING_POLICY, "PADC_APS");
  padc.aps = padc_on;
  padc.apd = !strcmp(RAMULATOR_SCHEDULING_POLICY, "PADC");
  padc.promotion_threshold = PADC_PROMOTION_THRESHOLD;
  padc_drop_scale = PADC_DROP_SCALE;
  padc.accuracy.assign(NUM_CORES, 1.0);
  padc.drop_fs.assign(NUM_CORES, ULLONG_MAX);
  padc.try_drop = &padc_try_drop;
  padc_sent.assign(NUM_CORES, 0);
  padc_used.assign(NUM_CORES, 0);
  if (!padc_on)
    return;
  /* a dropped prefetch is released outright; perf_pred would also need its record ended */
  ASSERTM(0, !padc.apd || !PERF_PRED_ENABLE, "PADC prefetch dropping does not support PERF_PRED_ENABLE\n");
  ASSERTM(0, PADC_INTERVAL > 0, "PADC_INTERVAL must be positive\n");
  padc_interval_fs = (Counter)PADC_INTERVAL * CHIP_CYCLE_TIME;
  padc_next_fs = freq_time() + padc_interval_fs;
  padc_update_drop_thresholds();
}

/* A PADC prefetch is a data prefetch no demand has joined; instruction and FDIP prefetches
   are scheduled like demands. APD may drop it only if no done_func expects its data. Returns
   its slot, or -1 for any other read. */
static int padc_alloc_slot(Mem_Req* req) {
  if (req->type != MRT_DPRF || req->demand_match_prefetch || req->op_count || mem_req_is_type(req, MRT_DFETCH) ||
      mem_req_is_type(req, MRT_DSTORE) || mem_req_is_type(req, MRT_IFETCH))
    return -1;
  int slot;
  if (padc_free_slots.empty()) {
    slot = (int)padc.slots.size();
    padc.slots.emplace_back();
    padc_slot_req.push_back(NULL);
  } else {
    slot = padc_free_slots.back();
    padc_free_slots.pop_back();
  }
  PadcSlot& s = padc.slots[slot];
  s.prefetch = true;
  s.droppable = padc.apd && !req->done_func;
  s.issued = false;
  s.core = req->proc_id;
  s.arrive_fs = freq_time();
  padc_slot_req[slot] = req;
  req->padc_pf = TRUE;
  req->padc_slot = slot;
  padc_sent[req->proc_id]++;
  STAT_EVENT(req->proc_id, PADC_PREF_SENT);
  return slot;
}

static void padc_free_slot(Mem_Req* req) {
  padc_slot_req[req->padc_slot] = NULL;
  padc_free_slots.push_back(req->padc_slot);
  req->padc_slot = -1;
}

/* Close every accuracy interval that has elapsed by now (PAR <- PUC/PSC) */
static void padc_roll_intervals(Counter now) {
  while (now >= padc_next_fs) {
    for (uns p = 0; p < NUM_CORES; p++) {
      if (padc_sent[p] > 0)
        padc.accuracy[p] = MIN2(1.0, (double)padc_used[p] / (double)padc_sent[p]);
      STAT_EVENT(p, PADC_INTERVALS);
      INC_STAT_EVENT(p, PADC_PAR_PERMILLE_SUM, (Counter)llround(1000.0 * padc.accuracy[p]));
      padc_sent[p] = 0;
      padc_used[p] = 0;
    }
    padc_next_fs += padc_interval_fs;
  }
  padc_update_drop_thresholds();
}

/* APD asks for a stale prefetch back, from inside the DRAM tick. It is given up only if it
   is the sole request on its line here and at every cache level it waits on, so nobody
   else loses the data. Either way its slot stops asking: a prefetch that cannot be
   dropped now never can be, since requests only join a line until its data arrives. */
static bool padc_try_drop(int slot) {
  Mem_Req* req = padc_slot_req[slot];
  auto it = inflight_read_reqs.find(req->phys_addr);
  padc.slots[slot].droppable = false;
  if (it == inflight_read_reqs.end() || it->second.size() != 1 || !mem_padc_can_drop(req))
    return false;
  padc_dropped.push_back(req);
  return true;
}

/* Release the prefetches APD dropped during this tick, as if they had never been sent: the
   line is not filled, and a later demand misses and goes to DRAM itself. */
static void padc_release_dropped() {
  for (Mem_Req* req : padc_dropped) {
    inflight_read_reqs.erase(req->phys_addr);
    padc_free_slot(req);
    glue_reads_dropped++;
    mem_padc_drop_req(req);
  }
  padc_dropped.clear();
}

void ramulator_padc_demand_joined(Mem_Req* req) {
  if (!padc_on || !req->padc_pf || req->padc_used)
    return;
  req->padc_used = TRUE;
  padc_used[req->proc_id]++;
  STAT_EVENT(req->proc_id, PADC_PREF_USED);
  /* the paper's P-bit reset: a prefetch still waiting for DRAM becomes a demand */
  if (req->padc_slot >= 0 && padc.slots[req->padc_slot].prefetch) {
    padc.slots[req->padc_slot].prefetch = false;
    padc.slots[req->padc_slot].droppable = false;
    STAT_EVENT(req->proc_id, PADC_PREF_PROMOTED);
  }
}

void ramulator_padc_line_used(uns proc_id) {
  if (!padc_on)
    return;
  padc_used[proc_id]++;
  STAT_EVENT(proc_id, PADC_PREF_USED);
}

/**************************************************************************************/
/* PADC knobs for the online tuner (tuning/tuning.cc) */

int ramulator_padc_on() { return padc_on; }
int ramulator_padc_drops() { return padc_on && padc.apd; }
double ramulator_padc_get_promotion_threshold() { return padc.promotion_threshold; }
void ramulator_padc_set_promotion_threshold(double value) { padc.promotion_threshold = std::clamp(value, 0.0, 1.0); }
double ramulator_padc_get_drop_scale() { return padc_drop_scale; }
void ramulator_padc_set_drop_scale(double value) {
  padc_drop_scale = MAX2(value, 0.0);
  padc_update_drop_thresholds();
}
