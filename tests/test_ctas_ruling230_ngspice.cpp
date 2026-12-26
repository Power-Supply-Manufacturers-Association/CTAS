// Alf ruling 230: the currentRampByResistor ramp simulated IN-PROCESS through Kirchhoff's libngspice
// (Kirchhoff::run_ngspice_in_process; never the system `ngspice` binary).
//
// UCC2897A (examples/ucc2897a-active-clamp-forward.json; TEST INPUT controlInput {FB, 0, 1}) with PMP9720's resistors
// (R_SLOPE 100k, R_ON 57.6k, R_OFF 75k, R_DEL 10k) and its CS filter: R_F 1.00 kohm from the CS pin to the shunt, C_F
// 100 pF from the CS pin to ground (TIDU539 netlist R10 / C22). The shunt carries no current (TEST INPUT) and the error
// voltage is far above the sense (5 V), so the only voltage at CS is the ramp current through R_F || C_F and the on-time
// is the oscillator's t_ON. SLUS829G p32 Eq 27: dV/dt = 5 x 2 V x R_F / (t_ON x R_SLOPE) = 51.19 mV/us; p14 8.3.1.7: no
// current while OUT is off.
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
constexpr double kTon = 36.1e-12 * 57.6e3 - (11.1e-12 * 10e3 + 15e-9);              // 1.95336 us
constexpr double kPeriod = kTon + (15e-12 * 75e3 + 170e-9 + 11.1e-12 * 10e3 + 15e-9);   // 3.37436 us
double at(const std::vector<double>& t, const std::vector<double>& v, double x) {
    const auto it = std::lower_bound(t.begin(), t.end(), x);
    REQUIRE(it != t.begin());
    REQUIRE(it != t.end());
    const size_t i = size_t(it - t.begin());
    return v[i - 1] + (v[i] - v[i - 1]) * (x - t[i - 1]) / (t[i] - t[i - 1]);
}
}  // namespace

TEST_CASE("ruling 230 in-process: PMP9720's CS pin ramps at 51.2 mV/us while OUT is on and carries nothing while it is off",
          "[ctas][ruling230][slope][ngspice]") {
    REQUIRE(Kirchhoff::ngspice_in_process_available());
    std::ifstream f(std::string(CTAS_TEST_FIXTURES) + "/../../examples/ucc2897a-active-clamp-forward.json");
    REQUIRE(f.good());
    json d = json::parse(f);
    d["controller"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["controlInput"] =
        {{"pin", "FB"}, {"offset", {{"nominal", 0.0}}}, {"gain", {{"nominal", 1.0}}}};
    CTAS::CtasContext c;
    c.solverVoltageTolerance = 1e-6;
    c.currentSenseResistance = 0.05;
    c.onTimeResistance = 57.6e3;
    c.offTimeResistance = 75e3;
    c.clampDelayProgramming = CTAS::CtasContext::ProgrammedTiming{0, 10e3};
    c.slopeResistance = 100e3;
    const json leaf = CTAS::ctas_to_cias(d, PEAS::Fidelity(PEAS::Fidelity::Origin::DATASHEET), "U1", c);
    std::string nodes;
    for (const auto& p : leaf.at("ports")) {
        const std::string n = p.at("name").get<std::string>();
        nodes += n == "errM" || n == "isenseM" || n == "drvLow" || n == "gateClampDrvLow" ? "0 "
               : n == "isenseP" ? "cs " : n == "drvHigh" || n == "gateClampDrvHigh" ? "vdd " : n + " ";
    }
    const auto circuit = CIAS::CiasCircuit::from_json(leaf);
    for (const auto& p : CIAS::validate_cias_structure(circuit)) FAIL("CIAS structural problem: " + p);
    const std::string deck = "* CTAS currentRampByResistor, PMP9720 CS filter\n" +
                             CIAS::CiasCircuitConverter(CIAS::CircuitSimulator::Ngspice).to_subckt(circuit) +
                             "Verr errP 0 DC 5\nVdd vdd 0 DC 12\nRf cs 0 1k\nCf cs 0 100p\nRg gate 0 10k\nRgc gateClamp 0 10k\n"
                             "XU1 " + nodes + "U1\n"
                             ".options vntol=1e-06\n.tran 2e-09 2e-05 0 2e-09\n.end\n";
    const auto r = Kirchhoff::run_ngspice_in_process(deck, 120.0);
    if (!r.success) FAIL("in-process ngspice failed: " + r.error + "\n" + deck);
    const std::vector<double>* cs = nullptr;
    const std::vector<double>* gate = nullptr;
    for (const auto& [name, v] : r.vectors) {
        std::string n = name;
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char ch) { return std::tolower(ch); });
        if (n == "cs" || n == "v(cs)") cs = &v;
        if (n == "gate" || n == "v(gate)") gate = &v;
    }
    REQUIRE(cs != nullptr);
    REQUIRE(gate != nullptr);
    for (int k = 2; k <= 4; ++k) {
        const double t0 = k * kPeriod;
        INFO("period " << k);
        // OUT is on in the middle of the on-time and off in the middle of the off-time.
        CHECK(at(r.time, *gate, t0 + 0.5 * kTon) > 6.0);
        CHECK(at(r.time, *gate, t0 + kTon + 0.5 * (kPeriod - kTon)) < 6.0);
        // Slope between 0.6 us and 1.6 us after the clock edge (R_F C_F = 100 ns has settled into a constant lag).
        const double slope = (at(r.time, *cs, t0 + 1.6e-6) - at(r.time, *cs, t0 + 0.6e-6)) / 1e-6;
        CHECK_THAT(slope, WithinRel(10.0 * 1e3 / (kTon * 100e3), 0.02));   // 51.19e3 V/s = 51.19 mV/us
        CHECK_THAT(slope, WithinRel(51.2e3, 0.02));
        // Off: the filter has emptied (6 tau after the end of t_ON) and no current flows: below 1 % of the 100 mV peak.
        for (double x = t0 + kTon + 0.6e-6; x < t0 + kPeriod - 0.05e-6; x += 0.1e-6)
            CHECK(std::fabs(at(r.time, *cs, x)) < 1e-3);
    }
}
