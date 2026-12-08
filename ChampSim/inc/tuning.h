#ifndef TUNING_H
#define TUNING_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <memory>
#include <random>
#include <string>
#include <vector>

class O3_CPU;
namespace champsim
{
class operable;
}

namespace champsim::tuning
{
struct param_config {
  std::string module; // "pythia" | "mockingjay" | "padc"
  std::string name;   // the module's knob
  std::vector<double> values;
};

struct config {
  std::string algorithm; // "spsa" | "mab" | "hillclimb"
  long long epoch_cycles = 500000; // LLC cycles
  uint64_t seed = 1;               // spsa's perturbation signs
  double spsa_a = 0.0;
  double spsa_c = 0.0;
  double spsa_s = 1.0; // scales L+ - L- in the gradient
  double mab_gamma = 0.999;
  double mab_c = 0.04;
  long hillclimb_step = 1; // list positions
  double hillclimb_accept_margin = 0.0;
  std::vector<param_config> params;
};

// Parse and check a tuner config file (JSON). Throws std::invalid_argument.
config load_config(const std::string& path);

// One tuned parameter of one module instance.
struct dimension {
  std::string name; // e.g. "mockingjay.flexmin_penalty"
  std::vector<double> values;
  std::size_t initial = 0; // index of the module's own starting value
};

// One index into each dimension's values.
using point = std::vector<std::size_t>;

// A tuning method, independent of the simulator: it picks the point to apply
// for the next epoch from the CPI of the last one.
class method
{
public:
  explicit method(std::vector<dimension> dims) : dims_(std::move(dims)) {}
  virtual ~method() = default;

  // The point to apply for the first epoch.
  virtual point first() = 0;
  // Takes the CPI of the epoch that just ended and returns the point for the
  // next one. Sets row to the CSV fields of a completed iteration (matching
  // header()), or leaves it empty.
  virtual point next(double cpi, std::string& row) = 0;
  virtual std::string header() const = 0;
  virtual void print_summary(std::ostream& os) const = 0;

  const std::vector<dimension>& dims() const { return dims_; }

protected:
  std::vector<dimension> dims_;

  std::string values_of(const point& p) const; // "v0,v1,..." for a CSV row
  std::string describe(const point& p) const;  // "name=value ..." for the summary
};

class spsa : public method
{
public:
  static constexpr double theta_min = -5.0;
  static constexpr double theta_max = 5.0;

  spsa(std::vector<dimension> dims, double a, double c, double s, uint64_t seed);

  point first() override;
  point next(double cpi, std::string& row) override;
  std::string header() const override;
  void print_summary(std::ostream& os) const override;

  // theta -> list position, and a list position's theta
  std::size_t index_of(std::size_t dim, double theta) const;
  double theta_of(std::size_t dim, std::size_t index) const;
  const std::vector<double>& theta() const { return theta_; }

private:
  void perturb_();
  point quantize_(int sign) const;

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

class mab : public method
{
public:
  mab(std::vector<dimension> dims, double gamma, double c);

  point first() override;
  point next(double cpi, std::string& row) override;
  std::string header() const override;
  void print_summary(std::ostream& os) const override;

  point arm_point(std::size_t arm) const;
  std::size_t arms() const { return r_.size(); }

private:
  std::size_t select_();
  double potential_(std::size_t arm) const;
  std::size_t best_() const;

  double gamma_;
  double c_;
  std::vector<std::size_t> stride_;   // arm index = sum of index * stride
  std::vector<std::size_t> rr_order_; // first pass: nearest to the initial point first
  std::vector<double> r_;             // per-arm mean reward (IPC / first-pass mean IPC)
  std::vector<double> n_;             // per-arm discounted selection count
  double n_total_ = 0.0;
  double r_avg_ = 1.0; // first-pass mean IPC, 1 until the first pass ends
  long long iter_ = 0;
  std::size_t cur_ = 0;
};

class hillclimb : public method
{
public:
  hillclimb(std::vector<dimension> dims, long step, double accept_margin);

  point first() override;
  point next(double cpi, std::string& row) override;
  std::string header() const override;
  void print_summary(std::ostream& os) const override;

private:
  bool find_trial_();

  long step_;
  double accept_margin_;
  point cur_;
  point trial_;
  std::vector<int> dir_; // +1 / -1 per dimension
  std::size_t p_ = 0;    // dimension being tried
  bool measuring_trial_ = false;
  double l_base_ = 0.0;
  long long iter_ = 0;
  long long accepts_ = 0;
};

std::unique_ptr<method> make_method(const config& cfg, std::vector<dimension> dims);

// ---- Simulator side ---------------------------------------------------------

// Configure the tuner (main.cc, before the modules initialize). cpus are the
// cores whose CPI is the loss; clock is the LLC, whose cycles time the epochs.
// log_path may be empty (no CSV).
void setup(config cfg, const std::string& log_path, std::vector<const O3_CPU*> cpus, const champsim::operable& clock);

// Fixed knob settings, "module.name=value" each (--knob), for every instance of
// the module. Throws std::invalid_argument on a malformed setting.
void set_fixed(const std::vector<std::string>& settings);

// After initialization: exits with an error if a fixed setting matched no
// registered knob.
void check_fixed();

// True once setup() ran or fixed settings were given; modules register their
// knobs only then.
bool enabled();

// Register a knob of one module instance. instance is the cache name
// ("cpu0_L2C", "LLC") or "DRAM"; the instances of a module that has one per
// core become one dimension each, ordered by core.
void register_knob(const std::string& module, const std::string& instance, const std::string& name, std::function<double()> get,
                   std::function<void(double)> set);

// Advance the tuner; called once per global clock tick.
void tick();

// End-of-run summary, if a tuner ran.
void print_summary(std::ostream& os);
} // namespace champsim::tuning

#endif
