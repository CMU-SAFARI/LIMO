#include "tuning/tuning.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <memory>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>
#include <yaml-cpp/yaml.h>

extern "C" {
#include "globals/assert.h"
#include "globals/global_defs.h"
#include "globals/global_types.h"
#include "globals/global_vars.h"
#include "globals/utils.h"

#include "core.param.h"
#include "dvfs/dvfs.param.h"
#include "general.param.h"
#include "power/power.param.h"
#include "prefetcher/pref.param.h"
#include "tuning/tuning.param.h"

#include "power/power_intf.h"
#include "prefetcher/pref_stream.h"

#include "freq.h"
#include "ramulator.h"
#include "statistics.h"
}

namespace {
// ---- Config ------------------------------------------------------------------

struct param_config {
  std::string module;  // "stream" | "dvfs" | "padc"
  std::string name;    // the module's knob
  std::vector<double> values;
};

struct config {
  std::string algorithm;            // "spsa" | "mab" | "hillclimb"
  long long epoch_cycles = 100000;  // LLC cycles at its starting frequency
  uint64_t seed = 1;                // spsa's perturbation signs
  double spsa_a = 0.0;
  double spsa_c = 0.0;
  double spsa_s = 1.0;  // scales L+ - L- in the gradient
  double mab_gamma = 0.999;
  double mab_c = 0.04;
  long hillclimb_step = 1;  // list positions
  double hillclimb_accept_margin = 0.0;
  std::vector<param_config> params;
};

std::string num(double v) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.10g", v);
  return buf;
}

std::string join(const std::vector<double>& v) {
  std::string out;
  for (std::size_t i = 0; i < v.size(); ++i) {
    out += (i == 0 ? "" : ",") + num(v[i]);
  }
  return out;
}

std::string join(const std::vector<int>& v) {
  std::string out;
  for (std::size_t i = 0; i < v.size(); ++i) {
    out += (i == 0 ? "" : ",") + std::to_string(v[i]);
  }
  return out;
}

// Keys starting with '_' are comments
void check_keys(const YAML::Node& obj, std::initializer_list<const char*> allowed, const std::string& where) {
  if (!obj.IsMap()) {
    throw std::invalid_argument(where + " must be an object");
  }
  for (const auto& item : obj) {
    const std::string key = item.first.as<std::string>();
    if (!key.empty() && key.front() == '_') {
      continue;
    }
    if (std::none_of(std::begin(allowed), std::end(allowed), [&key](const char* a) { return key == a; })) {
      std::string list;
      for (const char* a : allowed) {
        list += (list.empty() ? "" : ", ") + std::string(a);
      }
      throw std::invalid_argument(where + ": unknown key '" + key + "' (expected one of: " + list + ")");
    }
  }
}

template <typename T>
T value_or(const YAML::Node& obj, const char* key, T fallback) {
  return obj[key] ? obj[key].as<T>() : fallback;
}

YAML::Node required(const YAML::Node& obj, const char* key, const std::string& where) {
  if (!obj[key]) {
    throw std::invalid_argument(where + ": missing '" + key + "'");
  }
  return obj[key];
}

config parse_config(const YAML::Node& j) {
  check_keys(j, {"algorithm", "epoch_cycles", "seed", "spsa", "mab", "hillclimb", "params"}, "config");
  config cfg;

  cfg.algorithm = required(j, "algorithm", "config").as<std::string>();
  if (cfg.algorithm != "spsa" && cfg.algorithm != "mab" && cfg.algorithm != "hillclimb") {
    throw std::invalid_argument("algorithm must be spsa, mab or hillclimb, not '" + cfg.algorithm + "'");
  }
  cfg.epoch_cycles = value_or(j, "epoch_cycles", cfg.epoch_cycles);
  if (cfg.epoch_cycles <= 0) {
    throw std::invalid_argument("epoch_cycles must be positive");
  }
  cfg.seed = value_or(j, "seed", cfg.seed);

  if (j["spsa"]) {
    const YAML::Node s = j["spsa"];
    check_keys(s, {"a", "c", "s"}, "spsa");
    cfg.spsa_a = value_or(s, "a", cfg.spsa_a);
    cfg.spsa_c = value_or(s, "c", cfg.spsa_c);
    cfg.spsa_s = value_or(s, "s", cfg.spsa_s);
  }
  if (cfg.algorithm == "spsa" && !(cfg.spsa_a > 0.0 && cfg.spsa_c > 0.0 && cfg.spsa_s > 0.0)) {
    throw std::invalid_argument("spsa needs positive \"spsa\": {\"a\": ..., \"c\": ...} and, if given, a positive \"s\"");
  }
  if (j["mab"]) {
    const YAML::Node m = j["mab"];
    check_keys(m, {"gamma", "c"}, "mab");
    cfg.mab_gamma = value_or(m, "gamma", cfg.mab_gamma);
    cfg.mab_c = value_or(m, "c", cfg.mab_c);
  }
  if (!(cfg.mab_gamma > 0.0 && cfg.mab_gamma <= 1.0) || cfg.mab_c < 0.0) {
    throw std::invalid_argument("mab needs 0 < gamma <= 1 and c >= 0");
  }
  if (j["hillclimb"]) {
    const YAML::Node h = j["hillclimb"];
    check_keys(h, {"step", "accept_margin"}, "hillclimb");
    cfg.hillclimb_step = value_or(h, "step", cfg.hillclimb_step);
    cfg.hillclimb_accept_margin = value_or(h, "accept_margin", cfg.hillclimb_accept_margin);
  }
  if (cfg.hillclimb_step < 1 || cfg.hillclimb_accept_margin < 0.0 || cfg.hillclimb_accept_margin >= 1.0) {
    throw std::invalid_argument("hillclimb needs step >= 1 and 0 <= accept_margin < 1");
  }

  const YAML::Node params = required(j, "params", "config");
  if (!params.IsSequence() || params.size() == 0) {
    throw std::invalid_argument("params must be a non-empty array");
  }
  for (const auto& p : params) {
    check_keys(p, {"module", "name", "values"}, "params entry");
    param_config pc;
    pc.module = required(p, "module", "params entry").as<std::string>();
    pc.name = required(p, "name", "params entry").as<std::string>();
    const std::string where = pc.module + "." + pc.name;
    const YAML::Node values = required(p, "values", where);
    if (!values.IsSequence() || values.size() == 0) {
      throw std::invalid_argument(where + ": values must be a non-empty array");
    }
    for (const auto& v : values) {
      pc.values.push_back(v.as<double>());
    }
    for (auto it = std::begin(pc.values); it != std::end(pc.values); ++it) {
      if (!std::isfinite(*it) || std::find(std::next(it), std::end(pc.values), *it) != std::end(pc.values)) {
        throw std::invalid_argument(where + ": values must be distinct finite numbers, not [" + join(pc.values) + "]");
      }
    }
    if (std::any_of(std::begin(cfg.params), std::end(cfg.params),
                    [&pc](const auto& q) { return q.module == pc.module && q.name == pc.name; })) {
      throw std::invalid_argument(where + " is listed twice");
    }
    cfg.params.push_back(std::move(pc));
  }
  return cfg;
}

config load_config(const std::string& path) {
  try {
    return parse_config(YAML::LoadFile(path));
  } catch (const YAML::Exception& e) {
    throw std::invalid_argument("tuner config " + path + ": " + e.what());
  } catch (const std::invalid_argument& e) {
    throw std::invalid_argument("tuner config " + path + ": " + e.what());
  }
}

// One tuned parameter of one module instance.
struct dimension {
  std::string name;  // e.g. "dvfs.freq_ghz"
  std::vector<double> values;
  std::size_t initial = 0;  // index of the module's own starting value
};

// One index into each dimension's values.
using point = std::vector<std::size_t>;

std::string join_names(const std::vector<dimension>& dims, const std::string& prefix) {
  std::string out;
  for (const auto& d : dims) {
    out += "," + prefix + d.name;
  }
  return out;
}

// Picks the point to apply for the next epoch from the loss of the last one.
class method {
 public:
  explicit method(std::vector<dimension> dims) : dims_(std::move(dims)) {}
  virtual ~method() = default;

  // The point to apply for the first epoch.
  virtual point first() = 0;
  // Takes the loss of the epoch that just ended and returns the point for the next one.
  // Sets row to the CSV fields of a completed iteration (matching header()), or leaves
  // it empty.
  virtual point next(double loss, std::string& row) = 0;
  virtual std::string header() const = 0;
  virtual std::string summary() const = 0;

  const std::vector<dimension>& dims() const { return dims_; }

 protected:
  std::vector<dimension> dims_;

  std::string values_of(const point& p) const  // "v0,v1,..." for a CSV row
  {
    std::string out;
    for (std::size_t d = 0; d < dims_.size(); ++d) {
      out += (d == 0 ? "" : ",") + num(dims_[d].values[p[d]]);
    }
    return out;
  }

  std::string describe(const point& p) const  // "name=value ..." for the summary
  {
    std::string out;
    for (std::size_t d = 0; d < dims_.size(); ++d) {
      out += (d == 0 ? "" : " ") + dims_[d].name + "=" + num(dims_[d].values[p[d]]);
    }
    return out;
  }
};

class spsa : public method {
 public:
  static constexpr double theta_min = -5.0;
  static constexpr double theta_max = 5.0;

  spsa(std::vector<dimension> dims, double a, double c, double s, uint64_t seed)
      : method(std::move(dims)), a_(a), c_(c), s_(s), rng_(seed) {
    for (std::size_t d = 0; d < dims_.size(); ++d) {
      theta_.push_back(theta_of(d, dims_[d].initial));
    }
    delta_.assign(dims_.size(), 1);
  }

  // theta -> list position, and a list position's theta
  std::size_t index_of(std::size_t dim, double theta) const {
    const std::size_t last = dims_[dim].values.size() - 1;
    const double pos =
        (std::clamp(theta, theta_min, theta_max) - theta_min) / (theta_max - theta_min) * static_cast<double>(last);
    return std::min(static_cast<std::size_t>(std::lround(pos)), last);
  }

  double theta_of(std::size_t dim, std::size_t index) const {
    const std::size_t last = dims_[dim].values.size() - 1;
    return last == 0 ? 0.0
                     : theta_min + (theta_max - theta_min) * static_cast<double>(index) / static_cast<double>(last);
  }

  point first() override {
    perturb_();
    return plus_;
  }

  point next(double loss, std::string& row) override {
    if (!measuring_minus_) {
      l_plus_ = loss;
      measuring_minus_ = true;
      return minus_;
    }

    // Both probes applying the same values measured the same configuration twice
    const double l_minus = loss;
    const bool skip = plus_ == minus_;
    std::vector<double> grad(dims_.size(), 0.0);
    if (skip) {
      ++skipped_;
    } else {
      for (std::size_t d = 0; d < dims_.size(); ++d) {
        grad[d] = s_ * (l_plus_ - l_minus) / (2.0 * c_ * delta_[d]);  // s_ * x is x exactly for s_ = 1
        theta_[d] = std::clamp(theta_[d] - a_ * grad[d], theta_min, theta_max);
      }
    }

    row = std::to_string(iter_) + "," + num(l_plus_) + "," + num(l_minus) + "," + (skip ? "1" : "0") + "," +
          join(delta_) + "," + values_of(plus_) + "," + values_of(minus_) + "," + join(grad) + "," + join(theta_) +
          "," + values_of(now_());
    ++iter_;

    perturb_();
    return plus_;
  }

  std::string header() const override {
    return "iter,L_plus,L_minus,skipped" + join_names(dims_, "d_") + join_names(dims_, "v_plus_") +
           join_names(dims_, "v_minus_") + join_names(dims_, "g_") + join_names(dims_, "theta_") +
           join_names(dims_, "value_");
  }

  std::string summary() const override {
    std::string theta;
    for (double t : theta_) {
      theta += (theta.empty() ? "" : " ") + num(t);
    }
    return "Tuner spsa: " + std::to_string(iter_) + " iterations, " + std::to_string(skipped_) +
           " without an update (both probes applied the same values)\nTuner spsa final: " + describe(now_()) +
           " (theta " + theta + ")\n";
  }

 private:
  point now_() const {
    point p(dims_.size());
    for (std::size_t d = 0; d < dims_.size(); ++d) {
      p[d] = index_of(d, theta_[d]);
    }
    return p;
  }

  point quantize_(int sign) const {
    point p(dims_.size());
    for (std::size_t d = 0; d < dims_.size(); ++d) {
      p[d] = index_of(d, theta_[d] + sign * c_ * delta_[d]);
    }
    return p;
  }

  void perturb_() {
    for (auto& d : delta_) {
      d = (rng_() >> 63) != 0 ? 1 : -1;
    }
    plus_ = quantize_(+1);
    minus_ = quantize_(-1);
    measuring_minus_ = false;
  }

  double a_;
  double c_;
  double s_;
  std::mt19937_64 rng_;
  std::vector<double> theta_;
  std::vector<int> delta_;
  point plus_;
  point minus_;
  bool measuring_minus_ = false;
  double l_plus_ = 0.0;
  long long iter_ = 0;
  long long skipped_ = 0;
};

class mab : public method {
 public:
  mab(std::vector<dimension> dims, double gamma, double c) : method(std::move(dims)), gamma_(gamma), c_(c) {
    constexpr std::size_t max_arms = 1000000;

    // Arms are all combinations of values, the first dimension outermost
    std::size_t arms = 1;
    stride_.assign(dims_.size(), 1);
    for (std::size_t d = dims_.size(); d-- > 0;) {
      stride_[d] = arms;
      const std::size_t n = dims_[d].values.size();
      if (arms > max_arms / n) {
        throw std::invalid_argument("mab: more than " + std::to_string(max_arms) +
                                    " arms; shorten the lists of values");
      }
      arms *= n;
    }
    r_.assign(arms, 0.0);
    n_.assign(arms, 0.0);

    // The first pass visits every arm once, nearest the initial point first
    std::vector<std::size_t> dist(arms, 0);
    for (std::size_t arm = 0; arm < arms; ++arm) {
      const point p = arm_point(arm);
      for (std::size_t d = 0; d < dims_.size(); ++d) {
        dist[arm] += p[d] > dims_[d].initial ? p[d] - dims_[d].initial : dims_[d].initial - p[d];
      }
    }
    rr_order_.resize(arms);
    std::iota(std::begin(rr_order_), std::end(rr_order_), 0);
    std::stable_sort(std::begin(rr_order_), std::end(rr_order_),
                     [&dist](std::size_t x, std::size_t y) { return dist[x] < dist[y]; });
  }

  point arm_point(std::size_t arm) const {
    point p(dims_.size());
    for (std::size_t d = 0; d < dims_.size(); ++d) {
      p[d] = (arm / stride_[d]) % dims_[d].values.size();
    }
    return p;
  }

  std::size_t arms() const { return r_.size(); }

  point first() override { return arm_point(select_()); }

  point next(double loss, std::string& row) override {
    const double inv = loss > 0.0 ? 1.0 / loss : 0.0;
    double r_step = 0.0;
    if (static_cast<std::size_t>(iter_) < arms()) {
      r_[cur_] = inv;
      if (static_cast<std::size_t>(iter_) == arms() - 1) {
        r_avg_ = std::accumulate(std::begin(r_), std::end(r_), 0.0) / static_cast<double>(arms());
        if (!(r_avg_ > 0.0)) {
          r_avg_ = 1.0;
        }
        for (auto& r : r_) {
          r /= r_avg_;
        }
      }
      r_step = inv / r_avg_;
    } else {
      r_step = inv / r_avg_;
      r_[cur_] = (r_[cur_] * (n_[cur_] - 1.0) + r_step) / n_[cur_];
    }

    row = std::to_string(iter_) + "," + std::to_string(cur_) + "," + values_of(arm_point(cur_)) + "," + num(loss) +
          "," + num(inv) + "," + num(r_step) + "," + num(r_[cur_]) + "," + num(n_[cur_]) + "," +
          std::to_string(best_());
    ++iter_;
    return arm_point(select_());
  }

  std::string header() const override {
    return "iter,arm" + join_names(dims_, "v_") + ",loss,inv_loss,r_step,r_arm,n_arm,best_arm";
  }

  std::string summary() const override {
    const auto most =
        static_cast<std::size_t>(std::distance(std::begin(n_), std::max_element(std::begin(n_), std::end(n_))));
    const auto best = best_();
    return "Tuner mab: " + std::to_string(iter_) + " epochs over " + std::to_string(arms()) +
           " arms, first-pass mean 1/loss " + num(r_avg_) + "\nTuner mab most selected: arm " + std::to_string(most) +
           " " + describe(arm_point(most)) + " (n " + num(n_[most]) + ")\nTuner mab best reward: arm " +
           std::to_string(best) + " " + describe(arm_point(best)) + " (r " + num(r_[best]) + ")\n";
  }

 private:
  double potential_(std::size_t arm) const { return r_[arm] + c_ * std::sqrt(std::log(n_total_) / n_[arm]); }

  std::size_t best_() const {
    return static_cast<std::size_t>(std::distance(std::begin(r_), std::max_element(std::begin(r_), std::end(r_))));
  }

  std::size_t select_() {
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

  double gamma_;
  double c_;
  std::vector<std::size_t> stride_;    // arm index = sum of index * stride
  std::vector<std::size_t> rr_order_;  // first pass: nearest to the initial point first
  std::vector<double> r_;              // per-arm mean reward
  std::vector<double> n_;              // per-arm discounted selection count
  double n_total_ = 0.0;
  double r_avg_ = 1.0;  // first-pass mean 1/loss, 1 until the first pass ends
  long long iter_ = 0;
  std::size_t cur_ = 0;
};

class hillclimb : public method {
 public:
  hillclimb(std::vector<dimension> dims, long step, double accept_margin)
      : method(std::move(dims)), step_(step), accept_margin_(accept_margin) {
    for (const auto& d : dims_) {
      cur_.push_back(d.initial);
    }
    dir_.assign(dims_.size(), +1);
  }

  point first() override { return cur_; }

  point next(double loss, std::string& row) override {
    if (!measuring_trial_) {
      l_base_ = loss;
      if (!find_trial_()) {
        return cur_;
      }
      measuring_trial_ = true;
      return trial_;
    }

    // Keep an accepted move's direction, reverse a rejected one
    const bool accepted = loss < l_base_ * (1.0 - accept_margin_);
    const int tried = dir_[p_];
    if (accepted) {
      cur_ = trial_;
      ++accepts_;
    } else {
      dir_[p_] = -dir_[p_];
    }
    row = std::to_string(iter_) + "," + dims_[p_].name + "," + std::to_string(tried) + "," + num(l_base_) + "," +
          num(loss) + "," + (accepted ? "1" : "0") + "," + values_of(cur_);
    ++iter_;
    p_ = (p_ + 1) % dims_.size();
    measuring_trial_ = false;
    return cur_;
  }

  std::string header() const override { return "iter,param,dir,L_base,L_trial,accepted" + join_names(dims_, "v_"); }

  std::string summary() const override {
    return "Tuner hillclimb: " + std::to_string(iter_) + " trials, " + std::to_string(accepts_) +
           " accepted\nTuner hillclimb final: " + describe(cur_) + "\n";
  }

 private:
  // Moves dimension p_ by step_ positions in its direction, or the other way if that
  // leaves the list; dimensions with one value are passed over.
  bool find_trial_() {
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

  long step_;
  double accept_margin_;
  point cur_;
  point trial_;
  std::vector<int> dir_;  // +1 / -1 per dimension
  std::size_t p_ = 0;     // dimension being tried
  bool measuring_trial_ = false;
  double l_base_ = 0.0;
  long long iter_ = 0;
  long long accepts_ = 0;
};

std::unique_ptr<method> make_method(const config& cfg, std::vector<dimension> dims) {
  if (cfg.algorithm == "spsa") {
    return std::make_unique<spsa>(std::move(dims), cfg.spsa_a, cfg.spsa_c, cfg.spsa_s, cfg.seed);
  }
  if (cfg.algorithm == "mab") {
    return std::make_unique<mab>(std::move(dims), cfg.mab_gamma, cfg.mab_c);
  }
  return std::make_unique<hillclimb>(std::move(dims), cfg.hillclimb_step, cfg.hillclimb_accept_margin);
}

// ---- Simulator side --------------------------------------------------------------

struct knob {
  std::string module;
  std::string instance;  // "core<N>" or "dram"
  std::string name;
  unsigned core = 0;
  std::function<double()> get;
  std::function<void(double)> set;
  std::function<std::string(double)> check;  // why a value is not allowed, or ""
};

struct tuner_state {
  config cfg;
  std::vector<knob> knobs;

  std::unique_ptr<method> m;
  std::vector<std::function<void(double)>> setters;  // one per dimension
  FILE* log = nullptr;

  Counter epoch_fs = 0;  // epoch length
  Counter epoch_start_fs = 0;
  Counter epoch_end_fs = 0;
  std::vector<Counter> start_inst;
  long long epochs = 0;
  long long idle_epochs = 0;  // no instruction retired: no loss
};

std::unique_ptr<tuner_state> g_tuner;

// The stream prefetcher's aggressiveness ladder of the old Scarab tuner: level k sends
// 2^(k-1) prefetches per trigger, up to 16 * 2^(k-1) lines ahead.
constexpr int stream_levels = 5;
constexpr unsigned stream_n(int level) {
  return 1u << (level - 1);
}
constexpr unsigned stream_distance(int level) {
  return 16u << (level - 1);
}

void register_knobs(tuner_state& st) {
  for (unsigned p = 0; p < NUM_CORES; ++p) {
    const std::string core = "core" + std::to_string(p);
    unsigned n = 0;
    unsigned d = 0;
    if (pref_stream_get_aggr(p, &n, &d)) {
      st.knobs.push_back(knob{
          "stream", core, "level", p,
          [p] {
            unsigned n = 0;
            unsigned d = 0;
            pref_stream_get_aggr(p, &n, &d);
            for (int k = 1; k <= stream_levels; ++k) {
              if (n == stream_n(k) && d == stream_distance(k)) {
                return static_cast<double>(k);
              }
            }
            throw std::invalid_argument(
                "tuner: core " + std::to_string(p) + "'s stream prefetcher (" + std::to_string(n) +
                " prefetches per trigger, distance " + std::to_string(d) +
                ") is not a level of the ladder 1-5 = (1, 16), (2, 32), (4, 64), (8, 128), (16, 256); "
                "level 3 is --stream_prefetch_n 4 --stream_length 64");
          },
          [p](double v) {
            const int k = static_cast<int>(std::lround(v));
            pref_stream_set_aggr(p, stream_n(k), stream_distance(k));
          },
          [](double v) {
            return v == std::round(v) && v >= 1 && v <= stream_levels ? std::string{}
                                                                      : std::string{"levels are the integers 1 to 5"};
          }});
    }
  }

  // With one core, the LLC follows the core's frequency if they share a clock
  // (--chip_cycle_time); with more, each core has its own and the LLC keeps its.
  const bool llc_follows =
      NUM_CORES == 1 && freq_get_cycle_time(FREQ_DOMAIN_L1) == freq_get_cycle_time(FREQ_DOMAIN_CORES[0]);
  for (unsigned p = 0; p < NUM_CORES; ++p) {
    st.knobs.push_back(knob{"dvfs", "core" + std::to_string(p), "freq_ghz", p,
                            [p] { return 1.0e6 / static_cast<double>(freq_get_cycle_time(FREQ_DOMAIN_CORES[p])); },
                            [p, llc_follows](double v) {
                              const auto cycle_time = static_cast<uns>(std::llround(1.0e6 / v));
                              freq_set_cycle_time(FREQ_DOMAIN_CORES[p], cycle_time);
                              if (llc_follows) {
                                freq_set_cycle_time(FREQ_DOMAIN_L1, cycle_time);
                              }
                            },
                            [](double v) {
                              return v >= 0.01 && v <= 1000.0 ? std::string{}
                                                              : std::string{"frequencies are in GHz, 0.01 to 1000"};
                            }});
  }

  if (ramulator_padc_on()) {
    st.knobs.push_back(
        knob{"padc", "dram", "promotion_threshold", 0, [] { return ramulator_padc_get_promotion_threshold(); },
             [](double v) { ramulator_padc_set_promotion_threshold(v); },
             [](double v) { return v >= 0.0 && v <= 1.0 ? std::string{} : std::string{"thresholds are in [0, 1]"}; }});
  }
  if (ramulator_padc_drops()) {
    st.knobs.push_back(knob{"padc", "dram", "drop_scale", 0, [] { return ramulator_padc_get_drop_scale(); },
                            [](double v) { ramulator_padc_set_drop_scale(v); },
                            [](double v) { return v >= 0.0 ? std::string{} : std::string{"scales are >= 0"}; }});
  }
}

std::string missing_knob_message(const tuner_state& st, const param_config& p) {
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
  auto list = [](const std::vector<std::string>& v) {
    std::string out;
    for (const auto& s : v) {
      out += (out.empty() ? "" : ", ") + s;
    }
    return out.empty() ? std::string{"none"} : out;
  };
  if (!names.empty()) {
    return "tuner: module " + p.module + " has no knob '" + p.name + "' (it has: " + list(names) + ")";
  }
  std::string hint;
  if (p.module == "padc") {
    hint = "; PADC's knobs need --ramulator_scheduling_policy PADC or PADC_APS (drop_scale: PADC)";
  } else if (p.module == "stream") {
    hint = "; the stream knob needs the stream prefetcher of the prefetcher framework (TYPE_STREAM)";
  }
  return "tuner: no module '" + p.module + "' with knobs in this run (modules with knobs: " + list(modules) + ")" +
         hint;
}

void build(tuner_state& st) {
  register_knobs(st);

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
    if (p.module == "stream" && (PREF_THROTTLE_ON || PREF_THROTTLEFB_ON)) {
      throw std::invalid_argument(
          "tuner: stream.level needs prefetch throttling off (--pref_throttle_on 0 --pref_throttlefb_on 0)");
    }
    if (p.module == "dvfs" && DVFS_ON) {
      throw std::invalid_argument(
          "tuner: dvfs.freq_ghz cannot be tuned together with Scarab's DVFS controller (--dvfs_on)");
    }
    for (double v : p.values) {
      const std::string why = matches.front()->check(v);
      if (!why.empty()) {
        throw std::invalid_argument("tuner: " + p.module + "." + p.name + " cannot take " + num(v) + ": " + why);
      }
    }

    for (const knob* k : matches) {
      dimension dim;
      dim.name = (matches.size() == 1 ? p.module : p.module + "_" + k->instance) + "." + p.name;
      dim.values = p.values;
      // Scarab's parameters are floats: match the starting value to float precision
      const double start = k->get();
      auto found = std::find_if(std::begin(p.values), std::end(p.values), [start](double v) {
        return std::abs(v - start) <= 1e-6 * std::max(1.0, std::abs(start));
      });
      if (found == std::end(p.values)) {
        throw std::invalid_argument("tuner: " + dim.name + " starts at " + num(start) +
                                    ", which is not in its values [" + join(p.values) + "]");
      }
      dim.initial = static_cast<std::size_t>(std::distance(std::begin(p.values), found));
      dims.push_back(std::move(dim));
      st.setters.push_back(k->set);
    }
  }
  st.m = make_method(st.cfg, std::move(dims));

  const Counter llc_cycle_time = freq_get_cycle_time(FREQ_DOMAIN_L1);
  st.epoch_fs = static_cast<Counter>(st.cfg.epoch_cycles) * llc_cycle_time;
  fprintf(mystdout,
          "Tuner: %s over %zu parameters, epochs of %lld LLC cycles (%s us), loss = EDP per instruction^2 in nJ*ns\n",
          st.cfg.algorithm.c_str(), st.m->dims().size(), st.cfg.epoch_cycles,
          num(static_cast<double>(st.epoch_fs) * 1e-9).c_str());
  for (const auto& d : st.m->dims()) {
    fprintf(mystdout, "Tuner parameter %s: [%s], starting at %s\n", d.name.c_str(), join(d.values).c_str(),
            num(d.values[d.initial]).c_str());
  }

  if (TUNER_LOG) {
    const std::string log_path = std::string(FILE_TAG) + "tuner.csv";
    st.log = fopen(log_path.c_str(), "w");
    if (st.log == nullptr) {
      throw std::invalid_argument("tuner: cannot write " + log_path);
    }
    fprintf(st.log, "time_fs");
    for (unsigned p = 0; p < NUM_CORES; ++p) {
      fprintf(st.log, ",instr_core%u", p);
    }
    fprintf(st.log, ",energy_J,%s\n", st.m->header().c_str());
  }
}

void apply_point(tuner_state& st, const point& p) {
  const auto& dims = st.m->dims();
  for (std::size_t d = 0; d < dims.size(); ++d) {
    st.setters[d](dims[d].values[p[d]]);
  }
}

void begin_epoch(tuner_state& st) {
  st.epoch_start_fs = freq_time();
  st.epoch_end_fs = st.epoch_start_fs + st.epoch_fs;
  st.start_inst.assign(inst_count, inst_count + NUM_CORES);
}

void end_epoch(tuner_state& st) {
  // The power model's energy for the epoch, at the frequencies it ran at
  const double energy = power_intf_interval();
  Counter instr = 0;
  for (unsigned p = 0; p < NUM_CORES; ++p) {
    instr += inst_count[p] - st.start_inst[p];
  }
  const double time_fs = static_cast<double>(freq_time() - st.epoch_start_fs);
  ++st.epochs;

  if (instr > 0 && energy > 0.0) {
    const double n = static_cast<double>(instr);
    const double loss = (energy * 1e9 / n) * (time_fs * 1e-6 / n);
    std::string row;
    apply_point(st, st.m->next(loss, row));
    if (!row.empty() && st.log != nullptr) {
      fprintf(st.log, "%llu", static_cast<unsigned long long>(freq_time()));
      for (unsigned p = 0; p < NUM_CORES; ++p) {
        fprintf(st.log, ",%llu", static_cast<unsigned long long>(inst_count[p]));
      }
      fprintf(st.log, ",%s,%s\n", num(GET_TOTAL_STAT_VALUE(0, ENERGY)).c_str(), row.c_str());
      fflush(st.log);
    }
  } else {
    ++st.idle_epochs;
  }
}
}  // namespace

void tuning_init(void) {
  ASSERTM(0, POWER_INTF_ON, "The tuner's loss needs the power model (--power_intf_on 1)\n");
  g_tuner = std::make_unique<tuner_state>();
  try {
    g_tuner->cfg = load_config(TUNER_CONFIG);
  } catch (const std::exception& e) {
    FATAL_ERROR(0, "%s\n", e.what());
  }
}

void tuning_cycle(void) {
  if (g_tuner == nullptr) {
    return;
  }
  tuner_state& st = *g_tuner;
  if (st.m == nullptr) {
    try {
      build(st);
    } catch (const std::exception& e) {
      FATAL_ERROR(0, "%s\n", e.what());
    }
    power_intf_interval_begin();
    apply_point(st, st.m->first());
    begin_epoch(st);
    return;
  }
  if (freq_time() < st.epoch_end_fs) {
    return;
  }
  end_epoch(st);
  begin_epoch(st);
}

void tuning_done(void) {
  if (g_tuner == nullptr || g_tuner->m == nullptr) {
    return;
  }
  fprintf(mystdout, "Tuner: %lld epochs, %lld without instructions\n%s", g_tuner->epochs, g_tuner->idle_epochs,
          g_tuner->m->summary().c_str());
  if (g_tuner->log != nullptr) {
    fclose(g_tuner->log);
    g_tuner->log = nullptr;
  }
}
