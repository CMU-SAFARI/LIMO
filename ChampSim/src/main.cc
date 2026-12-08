/*
 *    Copyright 2023 The ChampSim Contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <algorithm>
#include <fstream>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>
#include <CLI/CLI.hpp>
#include <fmt/core.h>

#include "cache.h" // for CACHE
#include "champsim.h"
#ifndef CHAMPSIM_TEST_BUILD
#include "core_inst.inc"
#endif
#include "defaults.hpp"
#include "dpc_api.h"
#include "environment.h"
#include "ooo_cpu.h" // for O3_CPU
#include "phase_info.h"
#include "stats_printer.h"
#include "tracereader.h"
#include "tuning.h"
#include "vmem.h"

namespace champsim
{
std::vector<phase_stats> main(environment& env, std::vector<phase_info>& phases, std::vector<tracereader>& traces);
}

#ifndef CHAMPSIM_TEST_BUILD
using configured_environment = champsim::configured::generated_environment<CHAMPSIM_BUILD>;

const std::size_t NUM_CPUS = configured_environment::num_cpus;

const unsigned BLOCK_SIZE = configured_environment::block_size;
const unsigned PAGE_SIZE = configured_environment::page_size;
#endif
const unsigned LOG2_BLOCK_SIZE = champsim::lg2(BLOCK_SIZE);
const unsigned LOG2_PAGE_SIZE = champsim::lg2(PAGE_SIZE);

// Singleton environment pointer
static configured_environment* g_env;

//------------------------------------//
// DPC4 API
//------------------------------------//
uint8_t get_dram_bw()
{
  MEMORY_CONTROLLER& mc = g_env->dram_view();
  return mc.get_bw();
}

long long get_retired_insts(uint8_t cpu_id)
{
  assert(cpu_id < NUM_CPUS);
  O3_CPU& cpu = g_env->cpu_view().at(cpu_id);
  return cpu.num_retired;
}

#ifndef CHAMPSIM_TEST_BUILD
int main(int argc, char** argv) // NOLINT(bugprone-exception-escape)
{
  configured_environment gen_environment{};

  CLI::App app{"A microarchitecture simulator for research and education"};

  bool knob_cloudsuite{false};
  long long warmup_instructions = 0;
  long long simulation_instructions = std::numeric_limits<long long>::max();
  std::string json_file_name;
  std::vector<std::string> trace_names;
  bool hide_heartbeat{false};
  long long heartbeat_interval = 500000;

  std::vector<unsigned> cloudsuite_cores;
  auto* cloudsuite_option = app.add_flag("-c,--cloudsuite", knob_cloudsuite, "Read all traces using the cloudsuite format");
  app.add_option("--cloudsuite-cores", cloudsuite_cores,
                 "Read only these cores' traces in the cloudsuite format, as a comma-separated list of core indices (e.g. 0,2)")
      ->delimiter(',')
      ->allow_extra_args(false) // so the list never swallows the trace paths
      ->excludes(cloudsuite_option);
  app.add_flag("--hide-heartbeat", hide_heartbeat, "Hide the heartbeat output");
  app.add_option("--heartbeat-interval", heartbeat_interval, "The frequency of printing heartbeat");
  auto* warmup_instr_option = app.add_option("-w,--warmup-instructions", warmup_instructions, "The number of instructions in the warmup phase");
  auto* deprec_warmup_instr_option =
      app.add_option("--warmup_instructions", warmup_instructions, "[deprecated] use --warmup-instructions instead")->excludes(warmup_instr_option);
  auto* sim_instr_option = app.add_option("-i,--simulation-instructions", simulation_instructions,
                                          "The number of instructions in the detailed phase. If not specified, run to the end of the trace.");
  auto* deprec_sim_instr_option =
      app.add_option("--simulation_instructions", simulation_instructions, "[deprecated] use --simulation-instructions instead")->excludes(sim_instr_option);

  auto* json_option =
      app.add_option("--json", json_file_name, "The name of the file to receive JSON output. If no name is specified, stdout will be used")->expected(0, 1);

  std::string dram_scheduler{"default"};
  auto& padc = MEMORY_CONTROLLER::padc_settings;
  app.add_option("--dram-scheduler", dram_scheduler,
                 "Read scheduling in the built-in DRAM model: default (bank-ready, then oldest), frfcfs (bank-ready, row hit, oldest), "
                 "padc-aps (Prefetch-Aware DRAM Controller scheduling), padc (scheduling and dropping)")
      ->check(CLI::IsMember({"default", "frfcfs", "padc-aps", "padc"}))
      ->capture_default_str();
  app.add_option("--padc-promotion-threshold", padc.initial.promotion_threshold,
                 "PADC: prefetches from a core whose accuracy reaches this are scheduled like demands")
      ->check(CLI::Range(0.0, 1.0))
      ->capture_default_str();
  app.add_option("--padc-drop-scale", padc.initial.drop_scale, "PADC: multiplier on every prefetch drop threshold")
      ->check(CLI::NonNegativeNumber)
      ->capture_default_str();
  app.add_option("--padc-interval", padc.interval_cycles, "PADC: prefetch accuracy interval, in core cycles")
      ->check(CLI::PositiveNumber)
      ->capture_default_str();

  std::string tuner_config;
  std::string tuner_log;
  auto* tuner_option = app.add_option("--tuner-config", tuner_config,
                                      "Online tuner (SPSA, MAB or hill climbing) and the knobs it tunes, as JSON; without it no knob changes")
                           ->check(CLI::ExistingFile);
  app.add_option("--tuner-log", tuner_log, "CSV file to receive the tuner's log, one row per iteration")->needs(tuner_option);
  std::vector<std::string> knob_settings;
  app.add_option("--knob", knob_settings,
                 "Fix a module knob for the whole run, as module.name=value (e.g. pythia.dyn_degree_grouped=2, mockingjay.flexmin_penalty=1.5); "
                 "repeatable")
      ->allow_extra_args(false); // one setting per --knob, so a setting never swallows the trace paths

  app.add_option("traces", trace_names, "The paths to the traces")->required()->expected(NUM_CPUS)->check(CLI::ExistingFile);

  CLI11_PARSE(app, argc, argv);

  g_env = &gen_environment;
  padc.kind = champsim::padc::parse_scheduler_kind(dram_scheduler);
  {
    O3_CPU& cpu0 = gen_environment.cpu_view().at(0);
    padc.core_period = cpu0.clock_period;
  }

  if (!tuner_config.empty()) {
    // The LLC's clock times the epochs
    auto caches = gen_environment.cache_view();
    auto llc = std::find_if(std::begin(caches), std::end(caches), [](const CACHE& cache) { return cache.NAME == "LLC"; });
    if (llc == std::end(caches)) {
      fmt::print(stderr, "--tuner-config: no cache named LLC\n");
      return 1;
    }
    std::vector<const O3_CPU*> cpus;
    for (O3_CPU& cpu : gen_environment.cpu_view()) {
      cpus.push_back(&cpu);
    }
    champsim::tuning::setup(champsim::tuning::load_config(tuner_config), tuner_log, cpus, llc->get());
  }
  try {
    champsim::tuning::set_fixed(knob_settings);
  } catch (const std::invalid_argument& e) {
    fmt::print(stderr, "{}\n", e.what());
    return 1;
  }

  for (O3_CPU& cpu : gen_environment.cpu_view()) {
    cpu.show_heartbeat = hide_heartbeat ? false : true;
    cpu.heartbeat_interval = heartbeat_interval;
  }

  const bool warmup_given = (warmup_instr_option->count() > 0) || (deprec_warmup_instr_option->count() > 0);
  const bool simulation_given = (sim_instr_option->count() > 0) || (deprec_sim_instr_option->count() > 0);

  if (deprec_warmup_instr_option->count() > 0) {
    fmt::print("WARNING: option --warmup_instructions is deprecated. Use --warmup-instructions instead.\n");
  }

  if (deprec_sim_instr_option->count() > 0) {
    fmt::print("WARNING: option --simulation_instructions is deprecated. Use --simulation-instructions instead.\n");
  }

  if (simulation_given && !warmup_given) {
    // Warmup is 20% by default
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
    warmup_instructions = simulation_instructions / 5;
  }

  std::vector<bool> is_cloudsuite(std::size(trace_names), knob_cloudsuite);
  for (unsigned core : cloudsuite_cores) {
    if (core >= std::size(trace_names)) {
      fmt::print(stderr, "--cloudsuite-cores: core {} does not exist ({} cores)\n", core, std::size(trace_names));
      return 1;
    }
    is_cloudsuite[core] = true;
  }

  std::vector<champsim::tracereader> traces;
  std::transform(std::begin(trace_names), std::end(trace_names), std::back_inserter(traces),
                 [&is_cloudsuite, repeat = simulation_given, i = uint8_t(0)](auto name) mutable {
                   const bool cloudsuite = is_cloudsuite[i];
                   return get_tracereader(name, i++, cloudsuite, repeat);
                 });

  std::vector<champsim::phase_info> phases{
      {champsim::phase_info{"Warmup", true, warmup_instructions, std::vector<std::size_t>(std::size(trace_names), 0), trace_names},
       champsim::phase_info{"Simulation", false, simulation_instructions, std::vector<std::size_t>(std::size(trace_names), 0), trace_names}}};

  for (auto& p : phases) {
    std::iota(std::begin(p.trace_index), std::end(p.trace_index), 0);
  }

  fmt::print("\n*** ChampSim Multicore Out-of-Order Simulator ***\nWarmup Instructions: {}\nSimulation Instructions: {}\nNumber of CPUs: {}\nPage size: {}\n",
             phases.at(0).length, phases.at(1).length, std::size(gen_environment.cpu_view()), PAGE_SIZE);

  for (size_t index = 0; index < NUM_CPUS; ++index) {
    fmt::print("Core {}: {}{}\n", index, trace_names[index], is_cloudsuite[index] ? " (cloudsuite format)" : "");
  }

  auto phase_stats = champsim::main(gen_environment, phases, traces);

  fmt::print("\nChampSim completed all CPUs\n\n");

  champsim::plain_printer{std::cout}.print(phase_stats);
  gen_environment.dram_view().print_padc_stats(std::cout);
  champsim::tuning::print_summary(std::cout);

  for (CACHE& cache : gen_environment.cache_view()) {
    cache.impl_prefetcher_final_stats();
  }

  for (CACHE& cache : gen_environment.cache_view()) {
    cache.impl_replacement_final_stats();
  }

  if (json_option->count() > 0) {
    if (json_file_name.empty()) {
      champsim::json_printer{std::cout}.print(phase_stats);
    } else {
      std::ofstream json_file{json_file_name};
      champsim::json_printer{json_file}.print(phase_stats);
    }
  }

  return 0;
}
#endif
