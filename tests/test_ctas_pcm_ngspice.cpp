// ABT #2730 (Alf 2026-12-03): the peakCurrentMode latch is EDGE-SET and RESET-DOMINANT. Simulated IN-PROCESS
// through Kirchhoff's libngspice runner (never the system `ngspice` binary).
//
// The leaf (100 kHz, clock pulse 5 % = 500 ns high) drives a sense path that trips the reset as soon as the gate
// is on: isense = 2 V(gate) through a 1 kohm / 1 pF lag (1 ns), error 1 V, Ri 1, so the sense crosses the error
// halfway up the gate swing. A real PWM latch turns on once at the clock edge, is reset, and stays off until the
// next cycle's edge: exactly one gate pulse per period. The clock-LEVEL set it replaces set the latch again every
// time the reset released while the 500 ns clock pulse was still high (many pulses per period, or no time
// progress at all).

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include "CtasConverter.hpp"
#include "CiasCircuitConverter.hpp"
#include "NgspiceRunner.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <string>

using json = nlohmann::json;

TEST_CASE("peakCurrentMode in-process: one gate pulse per clock edge when the sense trips at once",
          "[ctas][pcm][abt2730][edge][ngspice]") {
    REQUIRE(Kirchhoff::ngspice_in_process_available());
    const json doc = {{"controller", {{"behavioral", {{"controlScheme", "peakCurrentMode"},
                                                      {"switchingFrequency", 100000.0}, {"currentSenseGain", 1.0},
                                                      {"driveHigh", 1.0}, {"driveLow", 0.0}}}}},
                      {"inputs", {{"designRequirements", json::object()}}}};
    CTAS::CtasContext context; context.solverVoltageTolerance = 1e-6;
    const json leaf = CTAS::ctas_to_cias(doc, PEAS::Fidelity(PEAS::Fidelity::Origin::REQUIREMENTS), "PCM", context);
    const auto circuit = CIAS::CiasCircuit::from_json(leaf);
    for (const auto& p : CIAS::validate_cias_structure(circuit)) FAIL("CIAS structural problem: " + p);
    const std::string deck = "* CTAS peakCurrentMode edge-set latch\n" +
                             CIAS::CiasCircuitConverter(CIAS::CircuitSimulator::Ngspice).to_subckt(circuit) +
                             "Verr errP 0 DC 1\n"
                             "Bsen sraw 0 V=2*V(gate)\nRsen sraw isP 1000\nCsen isP 0 1p\n"
                             "XPCM errP 0 isP 0 gate PCM\n"
                             ".options vntol=1e-06\n.tran 1e-08 0.0001\n.end\n";
    // A stalled run (the level-set chatter) ends at the timeout and fails here.
    const auto r = Kirchhoff::run_ngspice_in_process(deck, 60.0);
    if (!r.success) FAIL("in-process ngspice failed: " + r.error);
    const std::vector<double>* gate = nullptr;
    for (const auto& [name, v] : r.vectors) {
        std::string n = name;
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return std::tolower(c); });
        if (n == "gate" || n == "v(gate)") gate = &v;
    }
    REQUIRE(gate != nullptr);
    REQUIRE(gate->size() == r.time.size());
    // Rising crossings of the drive midpoint 0.5 in [0, 100 us): one per period, 10 periods.
    int rises = 0;
    for (size_t i = 1; i < gate->size(); ++i)
        if ((*gate)[i - 1] < 0.5 && (*gate)[i] >= 0.5) ++rises;
    CHECK(rises == 10);
}

// ── the slope ramp moves the duty by what its size says (2026-12-13) ──────────────────────────────────────────────
namespace {
constexpr double kPeriod = 1e-5;       // 100 kHz
constexpr double kSensedPerCycle = 1.0;   // V the sensed signal rises per period (TEST INPUT)
constexpr double kError = 0.5;            // V (TEST INPUT)

// On-time / period of the LM3478 record with a 100 kHz fixed clock (TEST INPUT) and this ramp: the sense source rises
// 1 V per period and reaches the pin through 5 kohm, the error is 0.5 V, the ramp's pin (if any) is at 5 V. Mean over
// periods 3 to 9.
double duty(const json& ramp) {
    std::ifstream f(std::string(CTAS_TEST_FIXTURES) + "/lm3478.json");
    REQUIRE(f.good());
    json d = json::parse(f);
    json& ds = d["controller"]["manufacturerInfo"]["datasheetInfo"];
    ds["electrical"]["oscillator"] = {{"programming", "fixed"}, {"fixedFrequency", {{"nominal", 1.0 / kPeriod}}}};
    ds["electrical"]["slopeCompensation"] = {{"ramp", ramp}};
    ds["controlLaw"] = {{"controlScheme", "peakCurrentMode"}, {"currentSense", {{"pin", "ISEN"}, {"internalGain", 1.0}}}};
    CTAS::CtasContext context;
    context.solverVoltageTolerance = 1e-6;
    context.currentSenseResistance = 0.05;
    context.driveHigh = 1.0;
    context.driveLow = 0.0;
    const json leaf = CTAS::ctas_to_cias(d, PEAS::Fidelity(PEAS::Fidelity::Origin::DATASHEET), "U1", context);
    std::string nodes;
    for (const auto& p : leaf.at("ports")) {
        const std::string n = p.at("name").get<std::string>();
        nodes += n == "errM" || n == "isenseM" || n == "rampInM" ? "0 " : n + " ";
    }
    const auto circuit = CIAS::CiasCircuit::from_json(leaf);
    for (const auto& p : CIAS::validate_cias_structure(circuit)) FAIL("CIAS structural problem: " + p);
    const std::string deck = "* CTAS slope ramp duty\n" +
                             CIAS::CiasCircuitConverter(CIAS::CircuitSimulator::Ngspice).to_subckt(circuit) +
                             "Verr errP 0 DC 0.5\nVs sraw 0 PULSE(0 1 0 9.99e-06 1e-08 0 1e-05)\nRs sraw isenseP 5k\n"
                             "Rg gate 0 10k\nVin rampInP 0 DC 5\nRin rampInP 0 10k\nXU1 " + nodes + "U1\n"
                             ".options vntol=1e-06\n.tran 2e-08 0.0001 0 2e-08\n.end\n";
    const auto r = Kirchhoff::run_ngspice_in_process(deck, 60.0);
    if (!r.success) FAIL("in-process ngspice failed: " + r.error + "\n" + deck);
    for (const auto& [name, v] : r.vectors) {
        std::string n = name;
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return std::tolower(c); });
        if (n != "gate" && n != "v(gate)") continue;
        double on = 0.0;
        for (size_t i = 1; i < v.size(); ++i)
            if (r.time[i - 1] >= 2 * kPeriod && r.time[i] <= 9 * kPeriod)
                on += 0.5 * (v[i] + v[i - 1]) * (r.time[i] - r.time[i - 1]);
        return on / (7 * kPeriod);
    }
    FAIL("no samples for gate");
    return 0.0;
}
// The sensed rise and the ramp reach the error together: D = error / (rise + ramp), all in V per period.
double expected(double ramp) { return kError / (kSensedPerCycle + ramp); }
}  // namespace

TEST_CASE("slope ramp in-process: the duty falls by the ramp at the comparator, and by I x R for a pin current",
          "[ctas][pcm][slope][ngspice]") {
    REQUIRE(Kirchhoff::ngspice_in_process_available());
    const double tol = 5e-3;   // of a period: one time step (2e-3) and the latch transitions
    CHECK(std::abs(duty({{"kind", "none"}}) - expected(0.0)) < tol);                                        // 0.500
    CHECK(std::abs(duty({{"kind", "perCycle"}, {"amplitude", 0.105}}) - expected(0.105)) < tol);            // 0.452
    // LM5020-1's 50 uA through the 5 kohm at the pin: 0.25 V more.
    CHECK(std::abs(duty({{"kind", "perCycle"}, {"amplitude", 0.105}, {"pinCurrentAmplitude", 50e-6}})
                   - expected(0.105 + 50e-6 * 5e3)) < tol);                                                 // 0.369
    CHECK(std::abs(duty({{"kind", "perCycleFromPin"}, {"pin", "VIN"}, {"gain", 0.05}}) - expected(0.05 * 5.0)) < tol);  // 0.400
}
