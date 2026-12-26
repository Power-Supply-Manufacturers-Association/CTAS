// Alf ruling 235: the pinCurrentPerCycle ramp simulated IN-PROCESS through Kirchhoff's libngspice
// (Kirchhoff::run_ngspice_in_process; never the system `ngspice` binary).
//
// LM5045 (tests/fixtures/lm5045.json + the TEST INPUTS of test_ctas_ruling235.cpp: ramp {pinCurrentPerCycle, SLOPE, 100 uA},
// peakCurrentMode on RAMP with internalGain 1, controlInput {COMP, 0, 1}, a fixed 400 kHz clock) in the sheet's
// configuration (a) (SNVS699I p17 Fig 6-2): SLOPE tied to RAMP, R_SLOPE 1.67 kohm from RAMP to CS (the p24 example value),
// and at CS a filter R_FILTER 100 ohm / C_FILTER 1 nF (TEST INPUTS) to a shunt that carries no current (TEST INPUT). The whole
// SLOPE current then flows through R_SLOPE, so V(RAMP) - V(CS) = I_SLOPE x R_SLOPE.
// Hand number: Eq 5 (p23) with the p24 inputs, V_OUT 3.3 V, R_CS 150 mohm, L 800 nH, N_TR 9, F_OSC 400 kHz, I_SLOPE 100 uA,
// gives R_SLOPE = 3.3 x 0.15 / (800e-9 x 400e3 x 1e-4 x 9) = 1718.75 ohm (deadbeat 68.75 mV/us); with the printed 1.67 kohm
// the ramp rises at 100 uA x 400 kHz x 1.67 kohm = 66.8 mV/us and reaches 167 mV at the end of each 2.5 us period.
// The error voltage (80 mV, TEST INPUT) ends each pulse inside the period: the sheet prints no gate, so the current keeps
// rising after the output turns off and returns to zero only at the next clock edge.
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
using Catch::Matchers::WithinRel;

namespace {
constexpr double kPeriod = 1.0 / 400e3;   // 2.5 us
double at(const std::vector<double>& t, const std::vector<double>& v, double x) {
    const auto it = std::lower_bound(t.begin(), t.end(), x);
    REQUIRE(it != t.begin());
    REQUIRE(it != t.end());
    const size_t i = size_t(it - t.begin());
    return v[i - 1] + (v[i] - v[i - 1]) * (x - t[i - 1]) / (t[i] - t[i - 1]);
}
}  // namespace

TEST_CASE("ruling 235 in-process: LM5045 configuration (a), R_SLOPE 1.67 kohm, the ramp rises at 66.8 mV/us over the whole "
          "400 kHz period, also after the output turns off",
          "[ctas][ruling235][slope][ngspice]") {
    REQUIRE(Kirchhoff::ngspice_in_process_available());
    // Hand number from Eq 5 first.
    CHECK_THAT(3.3 * 0.15 / (800e-9 * 400e3 * 1e-4 * 9), WithinRel(1718.75, 1e-12));
    const double rise = 1e-4 * 400e3 * 1.67e3;
    CHECK_THAT(rise, WithinRel(66.8e3, 1e-12));

    std::ifstream f(std::string(CTAS_TEST_FIXTURES) + "/lm5045.json");
    REQUIRE(f.good());
    json d = json::parse(f);
    json& ds = d["controller"]["manufacturerInfo"]["datasheetInfo"];
    ds["controlLaw"] = {{"controlScheme", "peakCurrentMode"}, {"currentSense", {{"pin", "RAMP"}, {"internalGain", 1.0}}}};
    ds["electrical"]["controlInput"] = {{"pin", "COMP"}, {"offset", {{"nominal", 0.0}}}, {"gain", {{"nominal", 1.0}}}};
    ds["electrical"]["oscillator"] = {{"programming", "fixed"}, {"fixedFrequency", {{"nominal", 400e3}}}};
    ds["electrical"]["slopeCompensation"] = {{"source", "external"},
        {"ramp", {{"kind", "pinCurrentPerCycle"}, {"pin", "SLOPE"}, {"pinCurrentAmplitude", 1e-4}}}};
    CTAS::CtasContext c;
    c.solverVoltageTolerance = 1e-6;
    c.currentSenseResistance = 0.15;
    c.driveHigh = 10.0;
    c.driveLow = 0.0;
    const json leaf = CTAS::ctas_to_cias(d, PEAS::Fidelity(PEAS::Fidelity::Origin::DATASHEET), "U1", c);
    // isenseP = RAMP, slopeCurrentP = SLOPE, tied to RAMP; the controller's ground is node 0.
    std::string nodes;
    for (const auto& p : leaf.at("ports")) {
        const std::string n = p.at("name").get<std::string>();
        if (n == "errM" || n == "isenseM" || n == "slopeCurrentM") nodes += "0 ";
        else if (n == "isenseP" || n == "slopeCurrentP") nodes += "ramp ";
        else if (n == "errP" || n == "gate") nodes += n + " ";
        else FAIL("unexpected leaf port " + n);
    }
    const auto circuit = CIAS::CiasCircuit::from_json(leaf);
    for (const auto& p : CIAS::validate_cias_structure(circuit)) FAIL("CIAS structural problem: " + p);
    const std::string deck = "* CTAS pinCurrentPerCycle, LM5045 configuration (a)\n" +
                             CIAS::CiasCircuitConverter(CIAS::CircuitSimulator::Ngspice).to_subckt(circuit) +
                             "Verr errP 0 DC 0.08\nRslope ramp cs 1.67k\nRfilter cs 0 100\nCfilter cs 0 1n\nRg gate 0 10k\n"
                             "XU1 " + nodes + "U1\n"
                             ".options vntol=1e-06\n.tran 2e-09 1.5e-05 0 2e-09\n.end\n";
    const auto r = Kirchhoff::run_ngspice_in_process(deck, 120.0);
    if (!r.success) FAIL("in-process ngspice failed: " + r.error + "\n" + deck);
    const std::vector<double>* ramp = nullptr;
    const std::vector<double>* cs = nullptr;
    const std::vector<double>* gate = nullptr;
    for (const auto& [name, v] : r.vectors) {
        std::string n = name;
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char ch) { return std::tolower(ch); });
        if (n == "ramp" || n == "v(ramp)") ramp = &v;
        if (n == "cs" || n == "v(cs)") cs = &v;
        if (n == "gate" || n == "v(gate)") gate = &v;
    }
    REQUIRE(ramp != nullptr);
    REQUIRE(cs != nullptr);
    REQUIRE(gate != nullptr);
    auto across = [&](double x) { return at(r.time, *ramp, x) - at(r.time, *cs, x); };   // I_SLOPE x R_SLOPE
    for (int k = 2; k <= 4; ++k) {
        const double t0 = k * kPeriod;
        INFO("period " << k);
        // The output is on early in the period and off late in it (the 80 mV error ends the pulse).
        CHECK(at(r.time, *gate, t0 + 0.1 * kPeriod) > 5.0);
        CHECK(at(r.time, *gate, t0 + 0.75 * kPeriod) < 5.0);
        // 66.8 mV/us while the output is on ...
        CHECK_THAT((across(t0 + 0.3 * kPeriod) - across(t0 + 0.05 * kPeriod)) / (0.25 * kPeriod), WithinRel(rise, 0.02));
        // ... and after it turned off: no gate.
        CHECK_THAT((across(t0 + 0.95 * kPeriod) - across(t0 + 0.6 * kPeriod)) / (0.35 * kPeriod), WithinRel(rise, 0.02));
        // 167 mV at the end of the period (0.98 T: 163.7 mV), back to ~0 just after the next clock edge.
        CHECK_THAT(across(t0 + 0.98 * kPeriod), WithinRel(0.98 * 0.167, 0.02));
        CHECK(std::fabs(across(t0 + kPeriod + 0.02 * kPeriod)) < 0.01);
    }
}
