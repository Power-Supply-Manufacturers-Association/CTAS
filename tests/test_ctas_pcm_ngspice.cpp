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
