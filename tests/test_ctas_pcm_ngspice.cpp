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
#include <cstdio>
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
constexpr double kError = 0.5;            // V at the comparator (TEST INPUT)
// LM3478's COMP law, from TI's own unencrypted model SNVMAW9 (LM3478_TRANS.lib line 111: comparator = 1.08 V(COMP) - 1.48 -
// ramp, sense x 1), not from the sheet, which prints neither value.
constexpr double kCompGain = 1.08, kCompOffset = 1.48 / 1.08;

// On-time / period of the LM3478 record with a 100 kHz fixed clock (TEST INPUT) and this ramp: the sense source rises
// 1 V per period and reaches the pin through 5 kohm, V(COMP) puts 0.5 V on the comparator, the ramp's pin (if any) is at 5 V. Mean over
// periods 3 to 9.
double duty(const json& ramp) {
    std::ifstream f(std::string(CTAS_TEST_FIXTURES) + "/lm3478.json");
    REQUIRE(f.good());
    json d = json::parse(f);
    json& ds = d["controller"]["manufacturerInfo"]["datasheetInfo"];
    ds["electrical"]["oscillator"] = {{"programming", "fixed"}, {"fixedFrequency", {{"nominal", 1.0 / kPeriod}}}};
    ds["electrical"]["slopeCompensation"] = {{"ramp", ramp}};
    ds["electrical"]["controlInput"] = {{"pin", "COMP"}, {"offset", {{"nominal", kCompOffset}}}, {"gain", {{"nominal", kCompGain}}}};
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
    char error[64];
    std::snprintf(error, sizeof error, "Verr errP 0 DC %.12g\n", kCompOffset + kError / kCompGain);
    const std::string deck = "* CTAS slope ramp duty\n" +
                             CIAS::CiasCircuitConverter(CIAS::CircuitSimulator::Ngspice).to_subckt(circuit) +
                             error + "Vs sraw 0 PULSE(0 1 0 9.99e-06 1e-08 0 1e-05)\nRs sraw isenseP 5k\n"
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

// ── emulated peak current mode: LM5117's sample-and-hold and RAMP pin (SNVS698F p.15 to p.17, 2026-12-13) ─────────
//
// Open loop at 200.4 kHz (R_T 25 kohm). V_IN 48 V; R_RAMP 165 kohm and C_RAMP 820 pF are the sheet's own example (p.27). The
// switch node follows the gate. TEST INPUTS: the valley drop s at turn-on, V(COMP), 20 ohm for the emptying switch (the sheet
// prints none), the 1 ns sampling lag. While the gate is low the shunt shows a drop that falls by 20 mV per period and
// passes s at the clock edge; while it is high the shunt shows 0, so a sample taken after turn-on would read 0.
namespace {
constexpr double kVin = 48.0, kRramp = 165e3, kCramp = 820e-12;
constexpr double kT = (25e3 + 948.0) / 5.2e9;   // Eq.3 p.15: 4.99 us
struct EmulatedRun {
    std::vector<double> time, gate, ramp, sum;
    std::vector<double> on, off;   // gate crossings of its middle, s
    double at(const std::vector<double>& v, double t) const {
        for (size_t i = 1; i < time.size(); ++i)
            if (time[i] >= t) return v[i - 1] + (v[i] - v[i - 1]) * (t - time[i - 1]) / (time[i] - time[i - 1]);
        FAIL("no sample at the asked time");
        return 0.0;
    }
};
EmulatedRun emulated(double valleyDrop, double comp) {
    std::ifstream f(std::string(CTAS_TEST_FIXTURES) + "/../../examples/lm5117-emulated-current-mode-buck.json");
    REQUIRE(f.good());
    json d = json::parse(f);
    d["controller"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["gateDrive"].erase("outputLevels");   // one main gate
    CTAS::CtasContext context;
    context.solverVoltageTolerance = 1e-6;
    context.currentSenseResistance = 0.01;
    context.timingResistance = 25e3;
    context.driveHigh = 1.0;
    context.driveLow = 0.0;
    context.sampleTimeConstant = 1e-9;
    context.vendorModelValues["controlLaw.currentSense#rampDischargeResistance"] = 20.0;
    const json leaf = CTAS::ctas_to_cias(d, PEAS::Fidelity(PEAS::Fidelity::Origin::DATASHEET), "U1", context);
    std::string nodes;
    for (const auto& p : leaf.at("ports")) {
        const std::string n = p.at("name").get<std::string>();
        nodes += n == "errM" || n == "isenseM" || n == "rampM" ? "0 " : n + " ";
    }
    const auto circuit = CIAS::CiasCircuit::from_json(leaf);
    for (const auto& p : CIAS::validate_cias_structure(circuit)) FAIL("CIAS structural problem: " + p);
    // The drop's sawtooth restarts 0.2 us after the clock edge, so that it is smooth where the sample is taken.
    const double restart = 0.2e-6, edge = 1e-9, fall = 0.020;
    const double high = valleyDrop + fall * (kT - restart) / (kT - edge);
    char sources[512];
    std::snprintf(sources, sizeof sources,
                  "Verr errP 0 DC %.10g\nVsaw saw 0 PULSE(%.12g %.12g %.12g %.12g %.12g 0 %.12g)\n"
                  "Bcs isenseP 0 V=(V(gate)>0.5)?(0):(V(saw))\nBsw sw 0 V=%g*V(gate)\nRramp sw rampP %g\nCramp rampP 0 %g\n",
                  comp, -high, -high + fall, restart, kT - edge, edge, kT, kVin, kRramp, kCramp);
    const std::string deck = "* CTAS emulated peak current mode\n" +
                             CIAS::CiasCircuitConverter(CIAS::CircuitSimulator::Ngspice).to_subckt(circuit) + sources +
                             "Rg gate 0 10k\nXU1 " + nodes + "U1\n.options vntol=1e-06\n.tran 5e-09 2.6e-05 0 5e-09\n.end\n";
    const auto r = Kirchhoff::run_ngspice_in_process(deck, 120.0);
    if (!r.success) FAIL("in-process ngspice failed: " + r.error + "\n" + deck);
    EmulatedRun out;
    out.time = r.time;
    std::string names;
    for (const auto& [name, v] : r.vectors) {
        std::string n = name;
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return std::tolower(c); });
        names += n + " ";
        if (n == "gate" || n == "v(gate)") out.gate = v;
        if (n == "rampp" || n == "v(rampp)") out.ramp = v;
        if (n == "xu1.sum" || n == "v(xu1.sum)") out.sum = v;
    }
    INFO(names);
    REQUIRE(out.gate.size() == out.time.size());
    REQUIRE(out.ramp.size() == out.time.size());
    REQUIRE(out.sum.size() == out.time.size());
    for (size_t i = 1; i < out.time.size(); ++i) {
        const double a = out.gate[i - 1] - 0.5, b = out.gate[i] - 0.5;
        if ((a < 0.0) == (b < 0.0)) continue;
        (a < 0.0 ? out.on : out.off).push_back(out.time[i - 1] + (out.time[i] - out.time[i - 1]) * a / (a - b));
    }
    return out;
}
// The time the exact RC charge from 0 needs to reach `volts` (the sheet's V_IN t / (R C) is its first term).
double charge_time(double volts) { return -kRramp * kCramp * std::log(1.0 - volts / kVin); }
}  // namespace

TEST_CASE("emulated current in-process: turn-off where 10 x the valley before turn-on plus the RAMP voltage meets COMP - 1.2 V",
          "[ctas][pcm][emulated][ngspice]") {
    REQUIRE(Kirchhoff::ngspice_in_process_available());
    struct Case { const char* what; double valley, comp, trip; };
    for (const Case& c : {Case{"40 mV valley, COMP 2.0 V: ramp 0.8 - 0.4 V", 0.040, 2.0, 0.8},        // 1.13 us
                          Case{"20 mV valley, COMP 2.0 V: ramp 0.8 - 0.2 V", 0.020, 2.0, 0.8},        // 1.70 us
                          Case{"the current limit, 10 x 0.12 V, before COMP 2.8 V", 0.040, 2.8, 1.2}}) {   // 2.27 us
        INFO(c.what);
        const double held = 10.0 * c.valley, expected = charge_time(c.trip - held);
        const EmulatedRun r = emulated(c.valley, c.comp);
        REQUIRE(r.on.size() >= 4);
        REQUIRE(r.off.size() >= 4);
        for (size_t k = 1; k < 4; ++k) {   // the first cycle has no off-time before it
            INFO("cycle " << k);
            CHECK(std::abs(r.on[k] - k * kT) < 10e-9);
            CHECK(std::abs((r.off[k] - r.on[k]) - expected) < 10e-9);   // the latch transitions and one 5 ns step
            // The sum during the on-time: the held sample plus V_IN t / (R C), exact but for t / (2 R C) of the ramp.
            for (const double x : {0.25, 0.5, 0.9}) {
                const double t = x * expected, linear = kVin * t / (kRramp * kCramp);
                const double v = r.at(r.sum, r.on[k] + t);
                CHECK(std::abs(v - (held + linear)) < linear * t / (2.0 * kRramp * kCramp) + 2e-3);
                CHECK(std::abs(v - r.at(r.ramp, r.on[k] + t) - held) < 1e-3);   // the sample does not move while it is held
            }
            CHECK(std::abs(r.at(r.ramp, r.on[k] - 20e-9)) < 1e-3);   // empty at the next turn-on
        }
    }
}

TEST_CASE("emulated current in-process: a valley above the current limit skips the pulse", "[ctas][pcm][emulated][ngspice]") {
    REQUIRE(Kirchhoff::ngspice_in_process_available());
    CHECK(emulated(0.125, 2.8).on.empty());         // 1.25 V > 1.2 V at every clock edge
    CHECK(emulated(0.110, 2.8).on.size() >= 5);     // 1.10 V: every cycle starts
}
