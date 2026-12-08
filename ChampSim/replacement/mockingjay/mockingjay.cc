#include "mockingjay.h"

#include <algorithm>
#include <cmath>

#include "champsim.h"
#include "msl/bits.h"
#include "tuning.h"

#if __has_include("mockingjay_config.h")
#include "mockingjay_config.h"
#endif
#ifndef MOCKINGJAY_FLEXMIN_PENALTY
#define MOCKINGJAY_FLEXMIN_PENALTY (2.0 - std::log2(static_cast<double>(NUM_CPUS)) / 4.0)
#endif

mockingjay::mockingjay(CACHE* cache)
    : replacement(cache),
      NUM_SET(cache->NUM_SET),
      NUM_WAY(cache->NUM_WAY),
      log2_num_set(static_cast<int>(champsim::msl::lg2(NUM_SET))),
      log2_num_way(static_cast<int>(champsim::msl::lg2(NUM_WAY))),
      log2_llc_size(log2_num_set + log2_num_way + static_cast<int>(LOG2_BLOCK_SIZE)),
      log2_sampled_sets(log2_llc_size - 16),
      inf_rd(static_cast<int>(NUM_WAY) * HISTORY - 1),
      inf_etr((static_cast<int>(NUM_WAY) * HISTORY / GRANULARITY) - 1),
      max_rd(inf_rd - 22),
      sampled_cache_tag_bits(31 - log2_llc_size),
      pc_signature_bits(log2_llc_size - 10),
      flexmin_penalty(MOCKINGJAY_FLEXMIN_PENALTY),
      etr(static_cast<std::size_t>(NUM_SET * NUM_WAY), 0),
      etr_clock(static_cast<std::size_t>(NUM_SET), GRANULARITY),
      current_timestamp(static_cast<std::size_t>(NUM_SET), 0)
{
  for (long set = 0; set < NUM_SET; set++) {
    if (is_sampled_set(set)) {
      int modifier = 1 << log2_num_set;
      int limit = 1 << log2_sampled_sets;
      for (int i = 0; i < limit; i++) {
        uint32_t idx = static_cast<uint32_t>(set + modifier * i);
        sampled_cache.emplace(idx, std::vector<SampledCacheLine>(SAMPLED_CACHE_WAYS));
      }
    }
  }
}

void mockingjay::initialize_replacement()
{
  if (champsim::tuning::enabled()) {
    champsim::tuning::register_knob(
        "mockingjay", intern_->NAME, "flexmin_penalty", [this] { return flexmin_penalty; }, [this](double v) { flexmin_penalty = v; });
  }
}

bool mockingjay::is_sampled_set(long set) const
{
  int mask_length = log2_num_set - log2_sampled_sets;
  int mask = (1 << mask_length) - 1;
  return (set & mask) == ((set >> (log2_num_set - mask_length)) & mask);
}

uint64_t mockingjay::CRC_HASH(uint64_t _blockAddress)
{
  static const unsigned long long crcPolynomial = 3988292384ULL;
  unsigned long long _returnVal = _blockAddress;
  for (unsigned int i = 0; i < 3; i++)
    _returnVal = ((_returnVal & 1) == 1) ? ((_returnVal >> 1) ^ crcPolynomial) : (_returnVal >> 1);
  return _returnVal;
}

uint64_t mockingjay::get_pc_signature(uint64_t pc, bool hit, bool prefetch, uint32_t core) const
{
  if (NUM_CPUS == 1) {
    pc = pc << 1;
    if (hit)
      pc = pc | 1;
    pc = pc << 1;
    if (prefetch)
      pc = pc | 1;
    pc = CRC_HASH(pc);
    pc = (pc << (64 - pc_signature_bits)) >> (64 - pc_signature_bits);
  } else {
    pc = pc << 1;
    if (prefetch)
      pc = pc | 1;
    pc = pc << 2;
    pc = pc | core;
    pc = CRC_HASH(pc);
    pc = (pc << (64 - pc_signature_bits)) >> (64 - pc_signature_bits);
  }
  return pc;
}

uint32_t mockingjay::get_sampled_cache_index(uint64_t full_addr) const
{
  int shift_bits = log2_sampled_sets + log2_num_set;
  full_addr = full_addr >> LOG2_BLOCK_SIZE;
  full_addr = (full_addr << (64 - shift_bits)) >> (64 - shift_bits);
  return static_cast<uint32_t>(full_addr);
}

uint64_t mockingjay::get_sampled_cache_tag(uint64_t x) const
{
  x >>= log2_num_set + LOG2_BLOCK_SIZE + log2_sampled_sets;
  x = (x << (64 - sampled_cache_tag_bits)) >> (64 - sampled_cache_tag_bits);
  return x;
}

int mockingjay::search_sampled_cache(uint64_t blockAddress, uint32_t set) const
{
  auto it = sampled_cache.find(set);
  if (it == sampled_cache.end())
    return -1;
  const auto& sampled_set = it->second;
  for (int way = 0; way < SAMPLED_CACHE_WAYS; way++) {
    if (sampled_set[way].valid && sampled_set[way].tag == blockAddress)
      return way;
  }
  return -1;
}

void mockingjay::detrain(uint32_t set, int way)
{
  auto it = sampled_cache.find(set);
  if (it == sampled_cache.end())
    return;
  SampledCacheLine& temp = it->second[way];
  if (!temp.valid)
    return;

  auto sig_it = rdp.find(temp.signature);
  if (sig_it != rdp.end()) {
    sig_it->second = std::min(sig_it->second + 1, inf_rd);
  } else {
    rdp[temp.signature] = inf_rd;
  }
  temp.valid = false;
}

int mockingjay::temporal_difference(int init, int sample) const
{
  if (sample > init) {
    int diff = sample - init;
    diff = static_cast<int>(diff * TEMP_DIFFERENCE);
    diff = std::min(1, diff);
    return std::min(init + diff, inf_rd);
  } else if (sample < init) {
    int diff = init - sample;
    diff = static_cast<int>(diff * TEMP_DIFFERENCE);
    diff = std::min(1, diff);
    return std::max(init - diff, 0);
  } else {
    return init;
  }
}

int mockingjay::increment_timestamp(int input)
{
  input++;
  input = input % (1 << TIMESTAMP_BITS);
  return input;
}

int mockingjay::time_elapsed(int global, int local)
{
  if (global >= local)
    return global - local;
  global = global + (1 << TIMESTAMP_BITS);
  return global - local;
}

long mockingjay::find_victim(uint32_t triggering_cpu, uint64_t instr_id, long set,
                              const champsim::cache_block* current_set, champsim::address ip,
                              champsim::address full_addr, access_type type)
{
  // Prefer an invalid block if one exists
  for (long way = 0; way < NUM_WAY; way++) {
    if (!current_set[way].valid)
      return way;
  }

  // Find the way with the highest absolute ETR value (furthest reuse distance)
  int max_etr = 0;
  long victim_way = 0;
  for (long way = 0; way < NUM_WAY; way++) {
    int abs_etr = std::abs(get_etr(set, way));
    if (abs_etr > max_etr || (abs_etr == max_etr && get_etr(set, way) < 0)) {
      max_etr = abs_etr;
      victim_way = way;
    }
  }

  // Bypass: if this access is predicted to have a reuse distance > max in cache, skip fill
  uint64_t pc_val = ip.to<uint64_t>();
  uint64_t pc_signature = get_pc_signature(pc_val, false, type == access_type::PREFETCH, triggering_cpu);
  if (type != access_type::WRITE) {
    auto it = rdp.find(pc_signature);
    if (it != rdp.end() && (it->second > max_rd || it->second / GRANULARITY > max_etr))
      return NUM_WAY;
  }

  return victim_way;
}

void mockingjay::update_replacement_state(uint32_t triggering_cpu, long set, long way,
                                           champsim::address full_addr, champsim::address ip,
                                           champsim::address victim_addr, access_type type, uint8_t hit)
{
  if (type == access_type::WRITE) {
    if (!hit)
      get_etr(set, way) = -inf_etr;
    return;
  }

  uint64_t pc = get_pc_signature(ip.to<uint64_t>(), hit, type == access_type::PREFETCH, triggering_cpu);
  uint64_t addr = full_addr.to<uint64_t>();

  if (is_sampled_set(set)) {
    uint32_t sampled_cache_index = get_sampled_cache_index(addr);
    uint64_t sampled_cache_tag = get_sampled_cache_tag(addr);
    int sampled_cache_way = search_sampled_cache(sampled_cache_tag, sampled_cache_index);

    if (sampled_cache_way > -1) {
      auto& sc_line = sampled_cache[sampled_cache_index][sampled_cache_way];
      uint64_t last_signature = sc_line.signature;
      int last_timestamp = sc_line.timestamp;
      int sample = time_elapsed(current_timestamp[set], last_timestamp);

      if (sample <= inf_rd) {
        if (type == access_type::PREFETCH)
          sample = static_cast<int>(sample * flexmin_penalty);
        auto sig_it = rdp.find(last_signature);
        if (sig_it != rdp.end()) {
          sig_it->second = temporal_difference(sig_it->second, sample);
        } else {
          rdp[last_signature] = sample;
        }
        sc_line.valid = false;
      }
    }

    // Find LRU slot in sampled cache to replace
    int lru_way = -1;
    int lru_rd = -1;
    auto& sc_set = sampled_cache[sampled_cache_index];
    for (int w = 0; w < SAMPLED_CACHE_WAYS; w++) {
      if (!sc_set[w].valid) {
        lru_way = w;
        lru_rd = inf_rd + 1;
        continue;
      }
      int sample = time_elapsed(current_timestamp[set], sc_set[w].timestamp);
      if (sample > inf_rd) {
        lru_way = w;
        lru_rd = inf_rd + 1;
        detrain(sampled_cache_index, w);
      } else if (sample > lru_rd) {
        lru_way = w;
        lru_rd = sample;
      }
    }
    detrain(sampled_cache_index, lru_way);

    for (int w = 0; w < SAMPLED_CACHE_WAYS; w++) {
      if (!sc_set[w].valid) {
        sc_set[w].valid = true;
        sc_set[w].signature = pc;
        sc_set[w].tag = sampled_cache_tag;
        sc_set[w].timestamp = current_timestamp[set];
        break;
      }
    }

    current_timestamp[set] = increment_timestamp(current_timestamp[set]);
  }

  // Update ETR counters: decrement all other ways periodically
  if (etr_clock[set] == GRANULARITY) {
    for (long w = 0; w < NUM_WAY; w++) {
      if (w != way && std::abs(get_etr(set, w)) < inf_etr)
        get_etr(set, w)--;
    }
    etr_clock[set] = 0;
  }
  etr_clock[set]++;

  // Set ETR for the accessed/filled way
  if (way < NUM_WAY) {
    auto it = rdp.find(pc);
    if (it == rdp.end()) {
      get_etr(set, way) = (NUM_CPUS == 1) ? 0 : inf_etr;
    } else if (it->second > max_rd) {
      get_etr(set, way) = inf_etr;
    } else {
      get_etr(set, way) = it->second / GRANULARITY;
    }
  }
}

void mockingjay::replacement_final_stats() {}
