// ABT #3560: a voltage-type error amplifier with printed output levels (errorAmplifier.outputLevels) limits its STATE, not
// the target the state relaxes to. Simulated IN-PROCESS through Kirchhoff's libngspice runner (never the system
// `ngspice` binary).
//
// TPS40200 record: 80 dB, 3 MHz (pole 300 Hz, tau = 530.5 us), reference 0.696 V. TEST INPUTS: the output levels 3 V /
// 0.5 V from GND (the sheet prints none), the 0 / 10 V drive rails and the pins[] entry of GND. UCC28C45, the one
// voltage-type record in TAS with printed levels, does not lower yet: its gate-drive output names pin OUT, which its
// pins[] lists as pwmOutput, not as a gate (InvalidDatasheetValue).

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <nlohmann/json.hpp>
#include "CtasConverter.hpp"
#include "CiasCircuitConverter.hpp"
#include "NgspiceRunner.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <string>
#include <vector>

using json = nlohmann::json;
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;

namespace {
constexpr double kHigh = 3.0, kLow = 0.5;                                   // TEST INPUT levels, V
constexpr double kGain = 1e4, kGbw = 3e6, kReference = 0.696;               // TPS40200 record
constexpr double kReltol = 1e-3, kVntol = 1e-6;                             // of the deck's .options
const double kTau = kGain / (2.0 * std::acos(-1.0) * kGbw);                 // 530.5 us

std::string amplifier_subckt() {
    std::ifstream f(std::string(CTAS_TEST_FIXTURES) + "/tps40200.json");
    REQUIRE(f.good());
    json d = json::parse(f);
    json& ds = d["controller"]["manufacturerInfo"]["datasheetInfo"];
    d["controller"]["behavioral"]["driveHigh"] = 10.0;
    d["controller"]["behavioral"]["driveLow"] = 0.0;
    ds["pins"] = json::array({{{"pin", "5"}, {"name", "GND"}, {"function", "ground"}}});
    ds["electrical"]["errorAmplifier"]["outputLevels"] = {
        {"high", {{"referencePin", "GND"}, {"level", {{"nominal", kHigh}}}}},
        {"low", {{"referencePin", "GND"}, {"level", {{"nominal", kLow}}}}}};
    CTAS::CtasContext context;
    context.timingResistance = 68.1e3;                                      // PMP7207's R_T / C_T
    context.timingCapacitance = 470e-12;
    context.internalErrorAmplifier = true;
    context.solverVoltageTolerance = 1e-6;
    const json leaf = CTAS::ctas_to_cias(d, PEAS::Fidelity(PEAS::Fidelity::Origin::DATASHEET), "U1", context);
    const auto circuit = CIAS::CiasCircuit::from_json(leaf);
    for (const auto& p : CIAS::validate_cias_structure(circuit)) FAIL("CIAS structural problem: " + p);
    return CIAS::CiasCircuitConverter(CIAS::CircuitSimulator::Ngspice).to_subckt(circuit);
}

struct Wave {
    std::vector<double> t, comp;
    double at(double when) const {
        const size_t i = std::lower_bound(t.begin(), t.end(), when) - t.begin();
        REQUIRE(i > 0);
        REQUIRE(i < t.size());
        return comp[i - 1] + (comp[i] - comp[i - 1]) * (when - t[i - 1]) / (t[i] - t[i - 1]);
    }
    // First time after `from` at which comp falls through `level`.
    double falls_through(double level, double from) const {
        for (size_t i = 1; i < t.size(); ++i)
            if (t[i - 1] >= from && comp[i - 1] >= level && comp[i] < level)
                return t[i - 1] + (t[i] - t[i - 1]) * (comp[i - 1] - level) / (comp[i - 1] - comp[i]);
        FAIL("comp never falls through " << level << " V");
        return 0.0;
    }
};

// XU1's ports: comp ampRef gate rampInP rampInM fb eaHighRef eaLowRef; everything but comp / gate / fb at ground
// (the ramp input at 12 V). Solver options as Kirchhoff's decks state them.
Wave run(const std::string& body, const std::string& tran) {
    const std::string deck = "* CTAS voltage-type error amplifier with output levels\n" + amplifier_subckt() +
                             "Vramp rampp 0 DC 12\nRg gate 0 10k\nXU1 comp 0 gate rampp 0 fb 0 0 U1\n" + body +
                             ".options reltol=1e-3 abstol=1e-9 vntol=1e-06 method=gear\n" + tran + "\n.end\n";
    const auto r = Kirchhoff::run_ngspice_in_process(deck, 120.0);
    INFO(deck);
    if (!r.success) FAIL("in-process ngspice failed: " + r.error);
    for (const auto& [name, v] : r.vectors) {
        std::string n = name;
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return std::tolower(c); });
        if (n == "comp" || n == "v(comp)") return {r.time, v};
    }
    FAIL("no samples for comp");
    return {};
}
}  // namespace

TEST_CASE("voltage-type amplifier with output levels in-process: inside the window the loop has the printed GBW "
          "(gain -5 stage, 35 kHz: 0.499 V)",
          "[ctas][erroramp][eaclamp][abt3560][ngspice]") {
    REQUIRE(Kirchhoff::ngspice_in_process_available());
    // Inverting stage, gain 5 (10 k / 50 k), input 0.1 V at 35 kHz, biased so that COMP sits mid-window (1.75 V).
    const double f = 35e3, ratio = 5.0, bias = ((1.0 + ratio) * kReference - 0.5 * (kHigh + kLow)) / ratio;
    const Wave w = run("Vin vin 0 SIN(" + std::to_string(bias) + " 0.1 35000)\nRin vin fb 10k\nRf comp fb 50k\n",
                       ".tran 5e-08 2e-04 0 5e-08");
    // Single pole at GBW / (1 + ratio) = 500 kHz (0.1 % finite-gain correction inside the tolerance).
    const double expected = 0.1 * ratio / std::hypot(1.0, f * (1.0 + ratio) / kGbw);   // 0.4988 V
    double lo = kHigh, hi = kLow;
    for (size_t i = 0; i < w.t.size(); ++i)
        if (w.t[i] >= 2e-04 - 2.0 / f) { lo = std::min(lo, w.comp[i]); hi = std::max(hi, w.comp[i]); }
    CHECK_THAT(0.5 * (hi - lo), WithinRel(expected, 2e-3));
    CHECK_THAT(0.5 * (hi + lo), WithinAbs(1.75, 5e-3));
}

TEST_CASE("voltage-type amplifier with output levels in-process: holds a level under a large error and leaves it at "
          "2 pi GBW e (3 V to 1 V at -5 mV: 20.4 us)",
          "[ctas][erroramp][eaclamp][abt3560][ngspice]") {
    REQUIRE(Kirchhoff::ngspice_in_process_available());
    // FB driven: 0 V (error +0.696 V, 100 us) -> V_ref + 5 mV (100 us) -> 0 V.
    const double tDown = 1e-4, tUp = 2e-4;
    const Wave w = run("Vfb fb 0 PWL(0 0 1e-04 0 1.00001e-04 0.701 2e-04 0.701 2.00001e-04 0)\n",
                       ".tran 1e-07 3e-04 0 1e-07");
    CHECK_THAT(w.at(0.9 * tDown), WithinAbs(kHigh, 1e-5));    // held at the high level, no wind-up
    // tau dV/dt = A0 e - V from 3 V with A0 e = -50 V: V = 1 V after tau ln(53 / 51).
    const double drive = kGain * 5e-3;
    const double recovery = kTau * std::log((drive + kHigh) / (drive + 1.0));   // 20.4 us
    CHECK_THAT(w.falls_through(1.0, tDown) - tDown, WithinRel(recovery, 1e-2));
    CHECK_THAT(w.at(0.99 * tUp), WithinAbs(kLow, 1e-5));      // held at the low level
    CHECK_THAT(w.at(2.9e-4), WithinAbs(kHigh, 1e-5));         // and released from it
    // Never past a level by more than the solver resolves (reltol |V| + vntol) while the state arrives at it.
    for (const double v : w.comp) {
        REQUIRE(v <= kHigh + kReltol * kHigh + kVntol);
        REQUIRE(v >= kLow - (kReltol * kLow + kVntol));
    }
}
