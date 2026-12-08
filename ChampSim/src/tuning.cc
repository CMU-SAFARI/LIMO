#include "tuning.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string_view>
#include <fmt/core.h>
#include <fmt/ranges.h>
#include <nlohmann/json.hpp>

#include "ooo_cpu.h"
#include "operable.h"

namespace champsim::tuning
{
namespace
{
// Keys starting with '_' are comments
void check_keys(const nlohmann::json& obj, std::initializer_list<std::string_view> allowed, const std::string& where)
{
  if (!obj.is_object()) {
    throw std::invalid_argument(where + " must be an object");
  }
  for (const auto& item : obj.items()) {
    const std::string& key = item.key();
    if (!key.empty() && key.front() == '_') {
      continue;
    }
    if (std::find(std::begin(allowed), std::end(allowed), key) == std::end(allowed)) {
      throw std::invalid_argument(fmt::format("{}: unknown key '{}' (expected one of: {})", where, key, fmt::join(allowed, ", ")));
    }
  }
}

config parse_config(const nlohmann::json& j)
{
  check_keys(j, {"algorithm", "epoch_cycles", "seed", "spsa", "mab", "hillclimb", "params"}, "config");
  config cfg;

  cfg.algorithm = j.at("algorithm").get<std::string>();
  if (cfg.algorithm != "spsa" && cfg.algorithm != "mab" && cfg.algorithm != "hillclimb") {
    throw std::invalid_argument("algorithm must be spsa, mab or hillclimb, not '" + cfg.algorithm + "'");
  }
  cfg.epoch_cycles = j.value("epoch_cycles", cfg.epoch_cycles);
  if (cfg.epoch_cycles <= 0) {
    throw std::invalid_argument("epoch_cycles must be positive");
  }
  cfg.seed = j.value("seed", cfg.seed);

  if (j.contains("spsa")) {
    const auto& s = j["spsa"];
    check_keys(s, {"a", "c", "s"}, "spsa");
    cfg.spsa_a = s.value("a", cfg.spsa_a);
    cfg.spsa_c = s.value("c", cfg.spsa_c);
    cfg.spsa_s = s.value("s", cfg.spsa_s);
  }
  if (cfg.algorithm == "spsa" && !(cfg.spsa_a > 0.0 && cfg.spsa_c > 0.0 && cfg.spsa_s > 0.0)) {
    throw std::invalid_argument("spsa needs positive \"spsa\": {\"a\": ..., \"c\": ...} and, if given, a positive \"s\"");
  }
  if (j.contains("mab")) {
    const auto& m = j["mab"];
    check_keys(m, {"gamma", "c"}, "mab");
    cfg.mab_gamma = m.value("gamma", cfg.mab_gamma);
    cfg.mab_c = m.value("c", cfg.mab_c);
  }
  if (!(cfg.mab_gamma > 0.0 && cfg.mab_gamma <= 1.0) || cfg.mab_c < 0.0) {
    throw std::invalid_argument("mab needs 0 < gamma <= 1 and c >= 0");
  }
  if (j.contains("hillclimb")) {
    const auto& h = j["hillclimb"];
    check_keys(h, {"step", "accept_margin"}, "hillclimb");
    cfg.hillclimb_step = h.value("step", cfg.hillclimb_step);
    cfg.hillclimb_accept_margin = h.value("accept_margin", cfg.hillclimb_accept_margin);
  }
  if (cfg.hillclimb_step < 1 || cfg.hillclimb_accept_margin < 0.0 || cfg.hillclimb_accept_margin >= 1.0) {
    throw std::invalid_argument("hillclimb needs step >= 1 and 0 <= accept_margin < 1");
  }

  const auto& params = j.at("params");
  if (!params.is_array() || params.empty()) {
    throw std::invalid_argument("params must be a non-empty array");
  }
  for (const auto& p : params) {
    check_keys(p, {"module", "name", "values"}, "params entry");
    param_config pc;
    pc.module = p.at("module").get<std::string>();
    pc.name = p.at("name").get<std::string>();
    const std::string where = pc.module + "." + pc.name;
    pc.values = p.at("values").get<std::vector<double>>();
    if (pc.values.empty()) {
      throw std::invalid_argument(where + ": values must not be empty");
    }
    for (auto it = std::begin(pc.values); it != std::end(pc.values); ++it) {
      if (!std::isfinite(*it) || std::find(std::next(it), std::end(pc.values), *it) != std::end(pc.values)) {
        throw std::invalid_argument(fmt::format("{}: values must be distinct finite numbers, not [{}]", where, fmt::join(pc.values, ", ")));
      }
    }
    if (std::any_of(std::begin(cfg.params), std::end(cfg.params), [&pc](const auto& q) { return q.module == pc.module && q.name == pc.name; })) {
      throw std::invalid_argument(where + " is listed twice");
    }
    cfg.params.push_back(std::move(pc));
  }
  return cfg;
}

std::string join_names(const std::vector<dimension>& dims, std::string_view prefix)
{
  std::string out;
  for (const auto& d : dims) {
    out += fmt::format(",{}{}", prefix, d.name);
  }
  return out;
}
} // namespace

config load_config(const std::string& path)
{
  std::ifstream file{path};
  if (!file) {
    throw std::invalid_argument("tuner config: cannot open " + path);
  }
  try {
    return parse_config(nlohmann::json::parse(file, nullptr, true, true));
  } catch (const nlohmann::json::exception& e) {
    throw std::invalid_argument("tuner config " + path + ": " + e.what());
  } catch (const std::invalid_argument& e) {
    throw std::invalid_argument("tuner config " + path + ": " + e.what());
  }
}

// ---- method ----------------------------------------------------------------

std::string method::values_of(const point& p) const
{
  std::string out;
  for (std::size_t d = 0; d < dims_.size(); ++d) {
    out += fmt::format("{}{}", d == 0 ? "" : ",", dims_[d].values[p[d]]);
  }
  return out;
}

std::string method::describe(const point& p) const
{
  std::string out;
  for (std::size_t d = 0; d < dims_.size(); ++d) {
    out += fmt::format("{}{}={}", d == 0 ? "" : " ", dims_[d].name, dims_[d].values[p[d]]);
  }
  return out;
}

// ---- spsa ------------------------------------------------------------------

spsa::spsa(std::vector<dimension> dims, double a, double c, double s, uint64_t seed)
    : method(std::move(dims)), a_(a), c_(c), s_(s), rng_(seed)
{
  for (std::size_t d = 0; d < dims_.size(); ++d) {
    theta_.push_back(theta_of(d, dims_[d].initial));
  }
  delta_.assign(dims_.size(), 1);
}

std::size_t spsa::index_of(std::size_t dim, double theta) const
{
  const std::size_t last = dims_[dim].values.size() - 1;
  const double pos = (std::clamp(theta, theta_min, theta_max) - theta_min) / (theta_max - theta_min) * static_cast<double>(last);
  return std::min(static_cast<std::size_t>(std::lround(pos)), last);
}

double spsa::theta_of(std::size_t dim, std::size_t index) const
{
  const std::size_t last = dims_[dim].values.size() - 1;
  return last == 0 ? 0.0 : theta_min + (theta_max - theta_min) * static_cast<double>(index) / static_cast<double>(last);
}

point spsa::quantize_(int sign) const
{
  point p(dims_.size());
  for (std::size_t d = 0; d < dims_.size(); ++d) {
    p[d] = index_of(d, theta_[d] + sign * c_ * delta_[d]);
  }
  return p;
}

void spsa::perturb_()
{
  for (auto& d : delta_) {
    d = (rng_() >> 63) != 0 ? 1 : -1;
  }
  plus_ = quantize_(+1);
  minus_ = quantize_(-1);
  measuring_minus_ = false;
}

point spsa::first()
{
  perturb_();
  return plus_;
}

point spsa::next(double cpi, std::string& row)
{
  if (!measuring_minus_) {
    l_plus_ = cpi;
    measuring_minus_ = true;
    return minus_;
  }

  // Both probes applying the same values measured the same configuration twice
  const double l_minus = cpi;
  const bool skip = plus_ == minus_;
  std::vector<double> grad(dims_.size(), 0.0);
  if (skip) {
    ++skipped_;
  } else {
    for (std::size_t d = 0; d < dims_.size(); ++d) {
      grad[d] = s_ * (l_plus_ - l_minus) / (2.0 * c_ * delta_[d]); // s_ * x is x exactly for s_ = 1
      theta_[d] = std::clamp(theta_[d] - a_ * grad[d], theta_min, theta_max);
    }
  }

  point now(dims_.size());
  for (std::size_t d = 0; d < dims_.size(); ++d) {
    now[d] = index_of(d, theta_[d]);
  }
  row = fmt::format("{},{},{},{},{},{},{},{},{},{}", iter_, l_plus_, l_minus, skip ? 1 : 0, fmt::join(delta_, ","), values_of(plus_), values_of(minus_),
                    fmt::join(grad, ","), fmt::join(theta_, ","), values_of(now));
  ++iter_;

  perturb_();
  return plus_;
}

std::string spsa::header() const
{
  return "iter,L_plus,L_minus,skipped" + join_names(dims_, "d_") + join_names(dims_, "v_plus_") + join_names(dims_, "v_minus_") + join_names(dims_, "g_")
         + join_names(dims_, "theta_") + join_names(dims_, "value_");
}

void spsa::print_summary(std::ostream& os) const
{
  point now(dims_.size());
  for (std::size_t d = 0; d < dims_.size(); ++d) {
    now[d] = index_of(d, theta_[d]);
  }
  os << fmt::format("Tuner spsa: {} iterations, {} without an update (both probes applied the same values)\n", iter_, skipped_);
  os << fmt::format("Tuner spsa final: {} (theta {})\n", describe(now), fmt::join(theta_, " "));
}

// ---- mab -------------------------------------------------------------------

mab::mab(std::vector<dimension> dims, double gamma, double c) : method(std::move(dims)), gamma_(gamma), c_(c)
{
  constexpr std::size_t max_arms = 1000000;

  // Arms are all combinations of values, the first dimension outermost
  std::size_t arms = 1;
  stride_.assign(dims_.size(), 1);
  for (std::size_t d = dims_.size(); d-- > 0;) {
    stride_[d] = arms;
    const std::size_t n = dims_[d].values.size();
    if (arms > max_arms / n) {
      throw std::invalid_argument(fmt::format("mab: more than {} arms; shorten the lists of values", max_arms));
    }
    arms *= n;
  }
  r_.assign(arms, 0.0);
  n_.assign(arms, 0.0);

  std::vector<std::size_t> dist(arms, 0);
  for (std::size_t arm = 0; arm < arms; ++arm) {
    const point p = arm_point(arm);
    for (std::size_t d = 0; d < dims_.size(); ++d) {
      dist[arm] += p[d] > dims_[d].initial ? p[d] - dims_[d].initial : dims_[d].initial - p[d];
    }
  }
  rr_order_.resize(arms);
  std::iota(std::begin(rr_order_), std::end(rr_order_), 0);
  std::stable_sort(std::begin(rr_order_), std::end(rr_order_), [&dist](std::size_t x, std::size_t y) { return dist[x] < dist[y]; });
}

point mab::arm_point(std::size_t arm) const
{
  point p(dims_.size());
  for (std::size_t d = 0; d < dims_.size(); ++d) {
    p[d] = (arm / stride_[d]) % dims_[d].values.size();
  }
  return p;
}

double mab::potential_(std::size_t arm) const { return r_[arm] + c_ * std::sqrt(std::log(n_total_) / n_[arm]); }

std::size_t mab::best_() const { return static_cast<std::size_t>(std::distance(std::begin(r_), std::max_element(std::begin(r_), std::end(r_)))); }

std::size_t mab::select_()
{
  if (static_cast<std::size_t>(iter_) < arms()) {
    cur_ = rr_order_[static_cast<std::size_t>(iter_)];
    n_[cur_] += 1.0;
    n_total_ += 1.0;
    return cur_;
  }

  // Highest potential, ties to the lowest index; then discount every count
  cur_ = 0;
  for (std::size_t arm = 1; arm < arms(); ++arm) {
    if (potential_(arm) > potential_(cur_)) {
      cur_ = arm;
    }
  }
  for (auto& n : n_) {
    n *= gamma_;
  }
  n_total_ = gamma_ * n_total_ + 1.0;
  n_[cur_] += 1.0;
  return cur_;
}

point mab::first() { return arm_point(select_()); }

point mab::next(double cpi, std::string& row)
{
  const double ipc = cpi > 0.0 ? 1.0 / cpi : 0.0;
  double r_step = 0.0;
  if (static_cast<std::size_t>(iter_) < arms()) {
    // First pass: rewards are normalized by its mean IPC once it ends
    r_[cur_] = ipc;
    if (static_cast<std::size_t>(iter_) == arms() - 1) {
      r_avg_ = std::accumulate(std::begin(r_), std::end(r_), 0.0) / static_cast<double>(arms());
      if (!(r_avg_ > 0.0)) {
        r_avg_ = 1.0;
      }
      for (auto& r : r_) {
        r /= r_avg_;
      }
    }
    r_step = ipc / r_avg_;
  } else {
    r_step = ipc / r_avg_;
    r_[cur_] = (r_[cur_] * (n_[cur_] - 1.0) + r_step) / n_[cur_];
  }

  row = fmt::format("{},{},{},{},{},{},{},{},{}", iter_, cur_, values_of(arm_point(cur_)), cpi, ipc, r_step, r_[cur_], n_[cur_], best_());
  ++iter_;
  return arm_point(select_());
}

std::string mab::header() const { return "iter,arm" + join_names(dims_, "v_") + ",cpi,ipc,r_step,r_arm,n_arm,best_arm"; }

void mab::print_summary(std::ostream& os) const
{
  const auto most = static_cast<std::size_t>(std::distance(std::begin(n_), std::max_element(std::begin(n_), std::end(n_))));
  const auto best = best_();
  os << fmt::format("Tuner mab: {} epochs over {} arms, first-pass mean IPC {}\n", iter_, arms(), r_avg_);
  os << fmt::format("Tuner mab most selected: arm {} {} (n {})\n", most, describe(arm_point(most)), n_[most]);
  os << fmt::format("Tuner mab best reward: arm {} {} (r {})\n", best, describe(arm_point(best)), r_[best]);
}

// ---- hillclimb -------------------------------------------------------------

hillclimb::hillclimb(std::vector<dimension> dims, long step, double accept_margin) : method(std::move(dims)), step_(step), accept_margin_(accept_margin)
{
  for (const auto& d : dims_) {
    cur_.push_back(d.initial);
  }
  dir_.assign(dims_.size(), +1);
}

// Moves dimension p_ by step_ positions in its direction, or the other way if
// that leaves the list; dimensions with one value are passed over.
bool hillclimb::find_trial_()
{
  for (std::size_t tries = 0; tries < dims_.size(); ++tries) {
    const auto last = static_cast<long>(dims_[p_].values.size()) - 1;
    for (int flip = 0; flip < 2; ++flip) {
      const long t = std::clamp(static_cast<long>(cur_[p_]) + dir_[p_] * step_, 0L, last);
      if (t != static_cast<long>(cur_[p_])) {
        trial_ = cur_;
        trial_[p_] = static_cast<std::size_t>(t);
        return true;
      }
      dir_[p_] = -dir_[p_];
    }
    p_ = (p_ + 1) % dims_.size();
  }
  return false;
}

point hillclimb::first() { return cur_; }

point hillclimb::next(double cpi, std::string& row)
{
  if (!measuring_trial_) {
    l_base_ = cpi;
    if (!find_trial_()) {
      return cur_;
    }
    measuring_trial_ = true;
    return trial_;
  }

  // Keep an accepted move's direction, reverse a rejected one
  const bool accepted = cpi < l_base_ * (1.0 - accept_margin_);
  const int tried = dir_[p_];
  if (accepted) {
    cur_ = trial_;
    ++accepts_;
  } else {
    dir_[p_] = -dir_[p_];
  }
  row = fmt::format("{},{},{},{},{},{},{}", iter_, dims_[p_].name, tried, l_base_, cpi, accepted ? 1 : 0, values_of(cur_));
  ++iter_;
  p_ = (p_ + 1) % dims_.size();
  measuring_trial_ = false;
  return cur_;
}

std::string hillclimb::header() const { return "iter,param,dir,L_base,L_trial,accepted" + join_names(dims_, "v_"); }

void hillclimb::print_summary(std::ostream& os) const
{
  os << fmt::format("Tuner hillclimb: {} trials, {} accepted\n", iter_, accepts_);
  os << fmt::format("Tuner hillclimb final: {}\n", describe(cur_));
}

std::unique_ptr<method> make_method(const config& cfg, std::vector<dimension> dims)
{
  if (cfg.algorithm == "spsa") {
    return std::make_unique<spsa>(std::move(dims), cfg.spsa_a, cfg.spsa_c, cfg.spsa_s, cfg.seed);
  }
  if (cfg.algorithm == "mab") {
    return std::make_unique<mab>(std::move(dims), cfg.mab_gamma, cfg.mab_c);
  }
  if (cfg.algorithm == "hillclimb") {
    return std::make_unique<hillclimb>(std::move(dims), cfg.hillclimb_step, cfg.hillclimb_accept_margin);
  }
  throw std::invalid_argument("unknown tuning algorithm '" + cfg.algorithm + "'");
}

// ---- Simulator side --------------------------------------------------------

namespace
{
struct knob {
  std::string module;
  std::string instance;
  std::string name;
  unsigned core = 0;
  std::function<double()> get;
  std::function<void(double)> set;
};

struct tuner_state {
  config cfg;
  std::string log_path;
  std::vector<const O3_CPU*> cpus;
  const champsim::operable* clock = nullptr;
  std::vector<knob> knobs;

  std::unique_ptr<method> m;
  std::vector<std::function<void(double)>> setters; // one per dimension
  std::ofstream log;

  // Current epoch
  long long epoch_end = 0; // LLC cycle
  std::vector<long long> start_instr;
  std::vector<long long> active_cycles; // cycles in which the core was not halted
  std::vector<long long> last_cycle;    // core cycle at the previous tick
};

std::unique_ptr<tuner_state> g_tuner;

struct fixed_knob {
  std::string module;
  std::string name;
  double value = 0.0;
  std::vector<std::string> instances; // that registered it
};

std::vector<fixed_knob> g_fixed;

template <typename T>
long long cycles_of(const T& op)
{
  return static_cast<long long>(op.current_time.time_since_epoch() / op.clock_period);
}

// "cpu<N>_..." is core N; shared instances ("LLC", "DRAM") count as core 0
unsigned core_of(const std::string& instance)
{
  if (instance.rfind("cpu", 0) != 0) {
    return 0;
  }
  unsigned core = 0;
  for (std::size_t i = 3; i < instance.size() && instance[i] >= '0' && instance[i] <= '9'; ++i) {
    core = core * 10 + static_cast<unsigned>(instance[i] - '0');
  }
  return core;
}

std::string missing_knob_message(const tuner_state& st, const param_config& p)
{
  std::vector<std::string> modules;
  std::vector<std::string> names;
  for (const auto& k : st.knobs) {
    if (std::find(std::begin(modules), std::end(modules), k.module) == std::end(modules)) {
      modules.push_back(k.module);
    }
    if (k.module == p.module && std::find(std::begin(names), std::end(names), k.name) == std::end(names)) {
      names.push_back(k.name);
    }
  }
  if (!names.empty()) {
    return fmt::format("tuner: module {} has no knob '{}' in this run (it has: {})", p.module, p.name, fmt::join(names, ", "));
  }
  return fmt::format("tuner: no module '{}' with knobs in this run (modules with knobs: {}){}", p.module, modules.empty() ? "none" : fmt::format("{}", fmt::join(modules, ", ")),
                     p.module == "padc" ? "; PADC's knobs need --dram-scheduler padc or padc-aps" : "");
}

void build(tuner_state& st)
{
  std::vector<dimension> dims;
  for (const auto& p : st.cfg.params) {
    std::vector<const knob*> matches;
    for (const auto& k : st.knobs) {
      if (k.module == p.module && k.name == p.name) {
        matches.push_back(&k);
      }
    }
    if (matches.empty()) {
      throw std::invalid_argument(missing_knob_message(st, p));
    }
    std::stable_sort(std::begin(matches), std::end(matches),
                     [](const knob* x, const knob* y) { return x->core != y->core ? x->core < y->core : x->instance < y->instance; });

    for (const knob* k : matches) {
      dimension dim;
      dim.name = (matches.size() == 1 ? p.module : p.module + "_" + k->instance) + "." + p.name;
      dim.values = p.values;
      const double start = k->get();
      auto found = std::find_if(std::begin(p.values), std::end(p.values),
                                [start](double v) { return std::abs(v - start) <= 1e-9 * std::max(1.0, std::abs(start)); });
      if (found == std::end(p.values)) {
        throw std::invalid_argument(fmt::format("tuner: {} starts at {}, which is not in its values [{}]", dim.name, start, fmt::join(p.values, ", ")));
      }
      dim.initial = static_cast<std::size_t>(std::distance(std::begin(p.values), found));
      dims.push_back(std::move(dim));
      st.setters.push_back(k->set);
    }
  }
  st.m = make_method(st.cfg, std::move(dims));

  fmt::print("Tuner: {} over {} parameters, epochs of {} LLC cycles\n", st.cfg.algorithm, st.m->dims().size(), st.cfg.epoch_cycles);
  for (const auto& d : st.m->dims()) {
    fmt::print("Tuner parameter {}: [{}], starting at {}\n", d.name, fmt::join(d.values, ", "), d.values[d.initial]);
  }

  if (!st.log_path.empty()) {
    st.log.open(st.log_path);
    if (!st.log) {
      throw std::invalid_argument("tuner: cannot write " + st.log_path);
    }
    st.log << "cycle";
    for (std::size_t i = 0; i < st.cpus.size(); ++i) {
      st.log << ",instr_cpu" << i;
    }
    st.log << "," << st.m->header() << "\n";
  }

  st.last_cycle.clear();
  for (const O3_CPU* cpu : st.cpus) {
    st.last_cycle.push_back(cycles_of(*cpu));
  }
}

void apply_point(tuner_state& st, const point& p)
{
  const auto& dims = st.m->dims();
  for (std::size_t d = 0; d < dims.size(); ++d) {
    st.setters[d](dims[d].values[p[d]]);
  }
}

void begin_epoch(tuner_state& st)
{
  st.epoch_end = cycles_of(*st.clock) + st.cfg.epoch_cycles;
  st.start_instr.clear();
  for (const O3_CPU* cpu : st.cpus) {
    st.start_instr.push_back(static_cast<long long>(cpu->num_retired));
  }
  st.active_cycles.assign(st.cpus.size(), 0);
}

// Geometric mean of the per-core CPIs over the epoch; NaN if no core ran
double epoch_cpi(const tuner_state& st)
{
  double sum_log = 0.0;
  double only = 0.0;
  std::size_t ran = 0;
  for (std::size_t i = 0; i < st.cpus.size(); ++i) {
    if (st.active_cycles[i] == 0) {
      continue;
    }
    const long long instr = std::max(1LL, static_cast<long long>(st.cpus[i]->num_retired) - st.start_instr[i]);
    only = static_cast<double>(st.active_cycles[i]) / static_cast<double>(instr);
    sum_log += std::log(only);
    ++ran;
  }
  if (ran == 0) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  return ran == 1 ? only : std::exp(sum_log / static_cast<double>(ran));
}
} // namespace

void setup(config cfg, const std::string& log_path, std::vector<const O3_CPU*> cpus, const champsim::operable& clock)
{
  g_tuner = std::make_unique<tuner_state>();
  g_tuner->cfg = std::move(cfg);
  g_tuner->log_path = log_path;
  g_tuner->cpus = std::move(cpus);
  g_tuner->clock = &clock;
}

void set_fixed(const std::vector<std::string>& settings)
{
  for (const std::string& s : settings) {
    const auto dot = s.find('.');
    const auto eq = s.find('=');
    if (dot == std::string::npos || eq == std::string::npos || dot == 0 || eq < dot + 2 || eq + 1 == s.size()) {
      throw std::invalid_argument("--knob " + s + ": expected module.name=value, e.g. pythia.dyn_degree_grouped=2");
    }
    std::size_t used = 0;
    double value = 0.0;
    try {
      value = std::stod(s.substr(eq + 1), &used);
    } catch (const std::exception&) {
      used = 0;
    }
    if (used != s.size() - eq - 1 || !std::isfinite(value)) {
      throw std::invalid_argument("--knob " + s + ": the value is not a number");
    }
    fixed_knob k{s.substr(0, dot), s.substr(dot + 1, eq - dot - 1), value, {}};
    for (const fixed_knob& other : g_fixed) {
      if (other.module == k.module && other.name == k.name) {
        throw std::invalid_argument("--knob " + s + ": " + k.module + "." + k.name + " is set twice");
      }
    }
    g_fixed.push_back(std::move(k));
  }
}

void check_fixed()
{
  for (const fixed_knob& k : g_fixed) {
    if (k.instances.empty()) {
      fmt::print(stderr, "--knob {}.{}={}: no module '{}' registered a knob '{}' in this run{}\n", k.module, k.name, k.value, k.module, k.name,
                 k.module == "padc" ? " (PADC's knobs need --dram-scheduler padc or padc-aps)" : "");
      std::exit(1);
    }
  }
}

bool enabled() { return g_tuner != nullptr || !g_fixed.empty(); }

void register_knob(const std::string& module, const std::string& instance, const std::string& name, std::function<double()> get,
                   std::function<void(double)> set)
{
  for (fixed_knob& k : g_fixed) {
    if (k.module == module && k.name == name) {
      set(k.value);
      k.instances.push_back(instance);
      fmt::print("Knob {}.{} ({}) fixed at {}\n", module, name, instance, get());
    }
  }
  if (g_tuner != nullptr) {
    g_tuner->knobs.push_back(knob{module, instance, name, core_of(instance), std::move(get), std::move(set)});
  }
}

void tick()
{
  if (g_tuner == nullptr) {
    return;
  }
  tuner_state& st = *g_tuner;
  if (st.m == nullptr) {
    build(st);
    apply_point(st, st.m->first());
    begin_epoch(st);
    return;
  }

  for (std::size_t i = 0; i < st.cpus.size(); ++i) {
    const long long now = cycles_of(*st.cpus[i]);
    if (!st.cpus[i]->halt) {
      st.active_cycles[i] += now - st.last_cycle[i];
    }
    st.last_cycle[i] = now;
  }
  if (cycles_of(*st.clock) < st.epoch_end) {
    return;
  }

  const double cpi = epoch_cpi(st);
  if (!std::isnan(cpi)) {
    std::string row;
    apply_point(st, st.m->next(cpi, row));
    if (!row.empty() && st.log.is_open()) {
      st.log << cycles_of(*st.clock);
      for (const O3_CPU* cpu : st.cpus) {
        st.log << "," << cpu->num_retired;
      }
      st.log << "," << row << "\n";
      st.log.flush();
    }
  }
  begin_epoch(st);
}

void print_summary(std::ostream& os)
{
  if (g_tuner != nullptr && g_tuner->m != nullptr) {
    g_tuner->m->print_summary(os);
  }
}
} // namespace champsim::tuning
