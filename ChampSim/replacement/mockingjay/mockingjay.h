#ifndef REPLACEMENT_MOCKINGJAY_H
#define REPLACEMENT_MOCKINGJAY_H

#include <unordered_map>
#include <vector>

#include "cache.h"
#include "modules.h"

struct mockingjay : public champsim::modules::replacement {
private:
  static constexpr int HISTORY = 8;
  static constexpr int GRANULARITY = 8;
  static constexpr int SAMPLED_CACHE_WAYS = 5;
  static constexpr int LOG2_SAMPLED_CACHE_SETS = 4;
  static constexpr int TIMESTAMP_BITS = 8;
  static constexpr double TEMP_DIFFERENCE = 1.0 / 16.0;

  struct SampledCacheLine {
    bool valid = false;
    uint64_t tag = 0;
    uint64_t signature = 0;
    int timestamp = 0;
  };

  long NUM_SET, NUM_WAY;

  // Runtime-computed constants (depend on NUM_SET, NUM_WAY, LOG2_BLOCK_SIZE, NUM_CPUS)
  int log2_num_set;
  int log2_num_way;
  int log2_llc_size;
  int log2_sampled_sets;
  int inf_rd;
  int inf_etr;
  int max_rd;
  int sampled_cache_tag_bits;
  int pc_signature_bits;
  double flexmin_penalty;

  // Per-set/way state (flat vectors, indexed set*NUM_WAY+way or just set)
  std::vector<int> etr;
  std::vector<int> etr_clock;
  std::vector<int> current_timestamp;

  std::unordered_map<uint64_t, int> rdp;
  std::unordered_map<uint32_t, std::vector<SampledCacheLine>> sampled_cache;

  // Helper accessors
  int& get_etr(long set, long way) { return etr[static_cast<std::size_t>(set * NUM_WAY + way)]; }

  // Helper functions
  bool is_sampled_set(long set) const;
  static uint64_t CRC_HASH(uint64_t blockAddress);
  uint64_t get_pc_signature(uint64_t pc, bool hit, bool prefetch, uint32_t core) const;
  uint32_t get_sampled_cache_index(uint64_t full_addr) const;
  uint64_t get_sampled_cache_tag(uint64_t x) const;
  int search_sampled_cache(uint64_t tag, uint32_t set) const;
  void detrain(uint32_t set, int way);
  int temporal_difference(int init, int sample) const;
  static int increment_timestamp(int input);
  static int time_elapsed(int global, int local);

public:
  explicit mockingjay(CACHE* cache);

  void initialize_replacement();

  long find_victim(uint32_t triggering_cpu, uint64_t instr_id, long set,
                   const champsim::cache_block* current_set, champsim::address ip,
                   champsim::address full_addr, access_type type);

  void update_replacement_state(uint32_t triggering_cpu, long set, long way,
                                champsim::address full_addr, champsim::address ip,
                                champsim::address victim_addr, access_type type, uint8_t hit);

  void replacement_final_stats();
};

#endif
