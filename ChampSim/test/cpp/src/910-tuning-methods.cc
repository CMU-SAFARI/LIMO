#include <catch.hpp>
#include <cmath>
#include <numeric>
#include <stdexcept>

#include "tuning.h"

using champsim::tuning::dimension;
using champsim::tuning::point;

namespace
{
std::vector<double> positions(std::size_t n)
{
  std::vector<double> values(n);
  std::iota(std::begin(values), std::end(values), 0.0);
  return values;
}

// CPI of a point: a bowl around the optimum, in list positions
double bowl(const point& p, const point& optimum)
{
  double cpi = 1.0;
  for (std::size_t d = 0; d < p.size(); ++d) {
    const double off = static_cast<double>(p[d]) - static_cast<double>(optimum[d]);
    cpi += 0.05 * off * off;
  }
  return cpi;
}
} // namespace

TEST_CASE("SPSA maps theta in [-5, 5] linearly onto the list positions")
{
  for (std::size_t n : {1u, 2u, 3u, 9u}) {
    champsim::tuning::spsa uut{{dimension{"x", positions(n), 0}}, 1.0, 1.0, 1};
    REQUIRE(uut.index_of(0, -5.0) == 0);
    REQUIRE(uut.index_of(0, 5.0) == n - 1);
    REQUIRE(uut.index_of(0, -100.0) == 0);
    REQUIRE(uut.index_of(0, 100.0) == n - 1);
    for (std::size_t i = 0; i < n; ++i) {
      REQUIRE(uut.index_of(0, uut.theta_of(0, i)) == i);
    }
  }

  // Nine values: one position every 1.25
  champsim::tuning::spsa nine{{dimension{"x", positions(9), 0}}, 1.0, 1.0, 1};
  REQUIRE(nine.theta_of(0, 4) == Catch::Approx(0.0));
  REQUIRE(nine.theta_of(0, 5) == Catch::Approx(1.25));
  REQUIRE(nine.index_of(0, 0.6) == 4);
  REQUIRE(nine.index_of(0, 0.7) == 5);
}

TEST_CASE("SPSA starts at the initial values and probes theta plus and minus c")
{
  champsim::tuning::spsa uut{{dimension{"x", positions(9), 4}, dimension{"y", positions(9), 0}}, 1.0, 1.25, 7};
  REQUIRE(uut.theta().at(0) == Catch::Approx(0.0));
  REQUIRE(uut.theta().at(1) == Catch::Approx(-5.0));

  const point plus = uut.first();
  std::string row;
  const point minus = uut.next(1.0, row);
  REQUIRE(row.empty());

  // x moves one position each way; y sits at the bottom, so one probe stays there
  REQUIRE(plus.at(0) != 4);
  REQUIRE(plus.at(0) + minus.at(0) == 8);
  REQUIRE(plus.at(1) + minus.at(1) == 1);

  // A lower CPI on the plus side moves theta toward it by a * (L- - L+) / (2c) = 0.4
  const int dx = plus.at(0) > 4 ? 1 : -1;
  const int dy = plus.at(1) == 1 ? 1 : -1;
  (void)uut.next(2.0, row);
  REQUIRE(row.rfind("0,1,2,0,", 0) == 0);
  REQUIRE(uut.theta().at(0) == Catch::Approx(0.4 * dx));
  REQUIRE(uut.theta().at(1) == Catch::Approx(std::max(-5.0, -5.0 + 0.4 * dy)));
}

TEST_CASE("SPSA skips the update when both probes apply the same values")
{
  champsim::tuning::spsa uut{{dimension{"x", positions(9), 4}, dimension{"y", positions(9), 4}}, 10.0, 0.1, 3};
  const point plus = uut.first();
  std::string row;
  const point minus = uut.next(1.0, row);
  REQUIRE(plus == minus);
  (void)uut.next(2.0, row);
  REQUIRE(row.rfind("0,1,2,1,", 0) == 0);
  REQUIRE(uut.theta().at(0) == Catch::Approx(0.0));
  REQUIRE(uut.theta().at(1) == Catch::Approx(0.0));
}

TEST_CASE("SPSA with constant gains settles on the optimum of a bowl")
{
  const point optimum{6, 2};
  champsim::tuning::spsa uut{{dimension{"x", positions(9), 0}, dimension{"y", positions(9), 8}}, 5.0, 1.25, 11};
  point p = uut.first();
  std::string row;
  for (int epoch = 0; epoch < 600; ++epoch) {
    p = uut.next(bowl(p, optimum), row);
  }
  REQUIRE(uut.index_of(0, uut.theta().at(0)) == optimum.at(0));
  REQUIRE(uut.index_of(1, uut.theta().at(1)) == optimum.at(1));
}

TEST_CASE("Hill climbing alternates baseline and trial epochs and moves by the step")
{
  champsim::tuning::hillclimb uut{{dimension{"x", positions(9), 2}}, 1, 0.0};
  point p = uut.first();
  REQUIRE(p == point{2});

  std::string row;
  p = uut.next(bowl(p, {6}), row); // baseline -> trial one position up
  REQUIRE(row.empty());
  REQUIRE(p == point{3});
  p = uut.next(bowl(p, {6}), row); // better: accepted, back to a baseline there
  REQUIRE(row.rfind("0,x,1,", 0) == 0);
  REQUIRE(p == point{3});

  // Ends on the optimum (the last field of a row), rejecting both neighbors
  std::string last_row;
  for (int epoch = 0; epoch < 40; ++epoch) {
    row.clear();
    p = uut.next(bowl(p, {6}), row);
    if (!row.empty()) {
      last_row = row;
    }
  }
  REQUIRE(last_row.substr(last_row.size() - 2) == ",6");
  REQUIRE(last_row.find(",0,6") != std::string::npos); // rejected
}

TEST_CASE("Hill climbing turns around at the end of a list and passes over single values")
{
  champsim::tuning::hillclimb uut{{dimension{"x", {1.0}, 0}, dimension{"y", positions(5), 4}}, 2, 0.0};
  std::string row;
  REQUIRE(uut.first() == point{0, 4});
  REQUIRE(uut.next(1.0, row) == point{0, 2});
}

TEST_CASE("The bandit's first pass starts at the initial point and widens around it")
{
  // Arms: x outermost (3 values, initial 1) times y (2 values, initial 0)
  champsim::tuning::mab uut{{dimension{"x", positions(3), 1}, dimension{"y", positions(2), 0}}, 0.999, 0.04};
  REQUIRE(uut.arms() == 6);

  std::vector<point> visited{uut.first()};
  std::string row;
  for (int epoch = 0; epoch < 5; ++epoch) {
    visited.push_back(uut.next(1.0, row));
  }
  const std::vector<point> expected{{1, 0}, {0, 0}, {1, 1}, {2, 0}, {0, 1}, {2, 1}};
  REQUIRE(visited == expected);
}

TEST_CASE("The bandit mostly applies the arm with the lowest CPI after its first pass")
{
  champsim::tuning::mab uut{{dimension{"x", positions(3), 1}, dimension{"y", positions(2), 0}}, 0.999, 0.04};
  const point best{2, 1};
  point p = uut.first();
  std::string row;
  int chosen = 0;
  for (int epoch = 0; epoch < 206; ++epoch) {
    p = uut.next(p == best ? 1.0 : 2.0, row);
    if (epoch >= 106 && p == best) {
      ++chosen;
    }
  }
  REQUIRE(chosen >= 90);
}

TEST_CASE("The bandit refuses more than a million arms")
{
  std::vector<dimension> dims;
  for (int d = 0; d < 7; ++d) {
    dims.push_back(dimension{"x" + std::to_string(d), positions(9), 0});
  }
  REQUIRE_THROWS_AS((champsim::tuning::mab{dims, 0.999, 0.04}), std::invalid_argument);
}
