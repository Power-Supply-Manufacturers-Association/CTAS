// The gate / gateSync pair of a controller with a synchronous rectifier (ABT #2730), simulated IN-PROCESS through
// Kirchhoff's libngspice runner (never the system `ngspice` binary).
//
// LM5122 record at 250 kHz, MODE high (forced PWM): the low side is the main switch. TEST INPUTS: the two dead times are
// told apart (80 ns before the low side turns on, 60 ns before the high side does), the sense ramp trips at half the
// period, and the high side's BST / SW rails sit at 27.6 V / 20 V above the low side's 7.6 V / 0 V.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <nlohmann/json.hpp>
#include "CtasConverter.hpp"
#include "CiasCircuitConverter.hpp"
#include "NgspiceRunner.hpp"
#include "lm5122_synchronous.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <string>
#include <vector>

using json = nlohmann::json;
using Catch::Matchers::WithinAbs;

namespace {
constexpr double kPeriod = 4e-6, kPhase = 1e-6, kEnd = 41e-6;   // ten periods after the clock's first edge
constexpr double kLowOn = 80e-9, kHighOn = 60e-9;               // printed dead times (test inputs)

struct Wave {
    std::vector<double> t, low, high;   // each gate as a fraction of its own rails
    std::vector<double> rises(const std::vector<double>& v) const { return crossings(v, true); }
    std::vector<double> falls(const std::vector<double>& v) const { return crossings(v, false); }
    std::vector<double> crossings(const std::vector<double>& v, bool up) const {
        std::vector<double> out;
        for (size_t i = 1; i < v.size(); ++i)
            if (up ? (v[i - 1] < 0.5 && v[i] >= 0.5) : (v[i - 1] >= 0.5 && v[i] < 0.5))
                out.push_back(t[i - 1] + (0.5 - v[i - 1]) / (v[i] - v[i - 1]) * (t[i] - t[i - 1]));
        return out;
    }
};

Wave simulate(bool uic, const std::string& steps) {
    REQUIRE(Kirchhoff::ngspice_in_process_available());
    json d = lm5122_synchronous();
    lm5122_electrical(d)["gateDrive"]["deadTimes"] = {
        {{"edge", "highSideOffToLowSideOn"}, {"value", {{"nominal", kLowOn}}}},
        {{"edge", "lowSideOffToHighSideOn"}, {"value", {{"nominal", kHighOn}}}}};
    CTAS::CtasContext c = lm5122_circuit();
    c.clockPhaseDelay = 360.0 * kPhase / kPeriod;   // degrees: the first clock edge comes after t = 0: the rectifier is commanded on at the start
    const json leaf = CTAS::ctas_to_cias(d, PEAS::Fidelity(PEAS::Fidelity::Origin::DATASHEET), "U1", c);
    const auto circuit = CIAS::CiasCircuit::from_json(leaf);
    for (const auto& p : CIAS::validate_cias_structure(circuit)) FAIL("CIAS structural problem: " + p);
    std::string instance = "XU1";
    for (const auto& p : leaf.at("ports")) {
        const std::string n = p.at("name").get<std::string>();
        instance += " " + (n == "errM" || n == "isenseM" || n == "drvLow" ? std::string("0") : n);
    }
    // The part's gain is 10: 10 x the ramp crosses V(COMP) - 1.1 V (electrical.controlInput) = 0.5 V at half the period.
    const std::string deck = "* CTAS synchronous outputs\n" +
                             CIAS::CiasCircuitConverter(CIAS::CircuitSimulator::Ngspice).to_subckt(circuit) +
                             "Verr errP 0 DC 1.6\n"
                             "Vsen isenseP 0 PULSE(0 0.1 1e-6 3.96e-6 0.02e-6 0.02e-6 4e-6)\n"
                             "Vvcc drvHigh 0 DC 7.6\nVsw gateSyncDrvLow 0 DC 20\nVbst gateSyncDrvHigh gateSyncDrvLow DC 7.6\n"
                             "Rlo gate 0 1e6\nRho gateSync gateSyncDrvLow 1e6\n" +
                             instance + " U1\n.options vntol=1e-06\n.tran " + steps + (uic ? " uic" : "") + "\n.end\n";
    INFO(deck);
    const auto r = Kirchhoff::run_ngspice_in_process(deck, 120.0);
    if (!r.success) FAIL("in-process ngspice failed: " + r.error);
    Wave w;
    w.t = r.time;
    auto take = [&](const std::string& node, double base) {
        for (const auto& [name, v] : r.vectors) {
            std::string n = name;
            std::transform(n.begin(), n.end(), n.begin(), [](unsigned char ch) { return std::tolower(ch); });
            if (n != node && n != "v(" + node + ")") continue;
            std::vector<double> f;
            for (double x : v) f.push_back((x - base) / 7.6);
            return f;
        }
        FAIL("no vector for " + node);
        return std::vector<double>{};
    };
    w.low = take("gate", 0.0);
    w.high = take("gatesync", 20.0);
    REQUIRE(w.low.size() == w.t.size());
    REQUIRE(w.high.size() == w.t.size());
    REQUIRE(w.t.back() >= 0.999 * kEnd);
    return w;
}
}  // namespace

TEST_CASE("synchronous outputs in-process: both gates switch every period, apart by the printed dead times, never both on",
          "[ctas][abt2730][synchronous][ngspice]") {
    const bool uic = GENERATE(false, true);
    // The latches switch at an accepted time point, so the dead time is exact to about a step: ngspice's own steps
    // (10 ns print step; measured 1.6 ns), and at most 0.5 ns (measured 0.016 ns).
    const bool fine = GENERATE(false, true);
    const double tolerance = fine ? 1e-9 : 4e-9;
    CAPTURE(uic, fine);
    const Wave w = simulate(uic, fine ? "1e-08 41e-6 0 5e-10" : "1e-08 41e-6");
    const auto lowUp = w.rises(w.low), lowDown = w.falls(w.low), highDown = w.falls(w.high);
    auto highUp = w.rises(w.high);
    // Start: the rectifier is commanded on at t = 0. From the DC solution it is on at once; from a discharged state it
    // turns on after its own delay. The main switch is off until the first clock edge.
    CHECK_THAT(w.low.front(), WithinAbs(0.0, 1e-3));
    if (uic) {
        CHECK_THAT(w.high.front(), WithinAbs(0.0, 1e-3));
        REQUIRE_FALSE(highUp.empty());
        CHECK_THAT(highUp.front(), WithinAbs(kHighOn, tolerance));
        highUp.erase(highUp.begin());
    } else {
        CHECK_THAT(w.high.front(), WithinAbs(1.0, 1e-3));
    }
    REQUIRE(lowUp.size() == 10);
    REQUIRE(highDown.size() == 10);
    REQUIRE(lowDown.size() == 10);
    REQUIRE(highUp.size() == 10);
    for (size_t k = 0; k < 10; ++k) {
        INFO("period " << k);
        CHECK_THAT(highDown[k], WithinAbs(kPhase + double(k) * kPeriod, 20e-9));   // the clock turns the rectifier off
        CHECK_THAT(lowUp[k] - highDown[k], WithinAbs(kLowOn, tolerance));
        CHECK_THAT(highUp[k] - lowDown[k], WithinAbs(kHighOn, tolerance));
    }
    double both = 0.0;
    for (size_t i = 0; i < w.t.size(); ++i) both = std::max(both, std::min(w.low[i], w.high[i]));
    CHECK(both < 1e-3);
}

// The same part on its own supply: V_VIN = 12 V, 0.1 uF on VCC and 1 nF on SS (test inputs), everything discharged at t = 0.
// The low-side gate swings between PGND and VCC, so it can be no higher than the supply the part makes for itself.
TEST_CASE("internal supply in-process: VCC rises at the printed current limit, no gate moves below the lockout, the soft "
          "start leads the reference", "[ctas][abt2730][supply][ngspice]") {
    REQUIRE(Kirchhoff::ngspice_in_process_available());
    // Alf 2026-12-14: the record states what the real LM5122 does in soft start (zeroCrossDetection, diodeEmulationBelow), and
    // its zero-cross pins (CSP / CSN) are wired: at 0 V here, below the threshold, so the rectifier stays off.
    json d = lm5122_forced_emulation(lm5122_supplied());
    lm5122_electrical(d)["errorAmplifier"]["outputLevels"]["high"] = {{"referencePin", "AGND"}, {"level", {{"minimum", 3.4}}}};
    CTAS::CtasContext c = lm5122_circuit();
    c.internalSupply = c.internalErrorAmplifier = c.softStart = true;
    const json leaf = CTAS::ctas_to_cias(d, PEAS::Fidelity(PEAS::Fidelity::Origin::DATASHEET), "U1", c);
    const auto circuit = CIAS::CiasCircuit::from_json(leaf);
    for (const auto& p : CIAS::validate_cias_structure(circuit)) FAIL("CIAS structural problem: " + p);
    // FB on COMP: the amplifier follows its own reference. The sense pair at 0 V: the main switch is on whenever allowed.
    std::string instance = "XU1";
    for (const auto& p : leaf.at("ports")) {
        const std::string n = p.at("name").get<std::string>();
        if (n == "ampRef" || n == "isenseP" || n == "isenseM" || n == "drvLow" || n == "pgnd" || n == "eaHighRef"
            || n == "eaLowRef" || n == "gateSyncDrvLow" || n == "zcP" || n == "zcN") instance += " 0";
        else if (n == "fb") instance += " comp";
        else if (n == "drvHigh" || n == "gateSyncDrvHigh") instance += " vcc";
        else instance += " " + n;
    }
    const std::string deck = "* CTAS internal supply\n" +
                             CIAS::CiasCircuitConverter(CIAS::CircuitSimulator::Ngspice).to_subckt(circuit) +
                             "Vin vin 0 DC 12\nCvcc vcc 0 1e-7\nCss ss 0 1e-9\nRlo gate 0 1e6\nRho gateSync 0 1e6\n"
                             "Rcomp comp 0 1e6\n" + instance +
                             " U1\n.options vntol=1e-06 method=gear\n.tran 1e-08 300e-6 0 5e-8 uic\n.end\n";
    INFO(deck);
    const auto r = Kirchhoff::run_ngspice_in_process(deck, 120.0);
    if (!r.success) FAIL("in-process ngspice failed: " + r.error);
    auto take = [&](const std::string& node) {
        for (const auto& [name, v] : r.vectors) {
            std::string n = name;
            std::transform(n.begin(), n.end(), n.begin(), [](unsigned char ch) { return std::tolower(ch); });
            if (n == node || n == "v(" + node + ")") return v;
        }
        FAIL("no vector for " + node);
        return std::vector<double>{};
    };
    const auto vcc = take("vcc"), gate = take("gate"), sync = take("gatesync"), ss = take("ss"), comp = take("comp");
    REQUIRE(r.time.back() >= 0.999 * 300e-6);
    // 0.1 uF at 62 mA reaches the 4.0 V lockout after 6.45 us.
    size_t up = 0;
    while (up < vcc.size() && vcc[up] < 4.0) ++up;
    REQUIRE(up < vcc.size());
    CHECK_THAT(r.time[up], WithinAbs(1e-7 * 4.0 / 0.062, 1e-7));
    // Where the first gate moves (Alf 2026-12-14; until then: at the lockout's 4.0 V, which was the rectifier wrongly on in soft
    // start): no gate below the lockout; the main switch first, once SS passes the 1.1 V COMP to PWM drop (SNVS954H p.8), within
    // one clock period.
    size_t moved = 0;
    while (moved < gate.size() && std::abs(gate[moved]) < 1e-3 && std::abs(sync[moved]) < 1e-3) ++moved;
    REQUIRE(moved < gate.size());
    CHECK(moved > up);
    size_t over = up;
    while (over < ss.size() && ss[over] < 1.1) ++over;
    REQUIRE(over < ss.size());
    CHECK(r.time[moved] >= r.time[over]);
    CHECK(r.time[moved] - r.time[over] <= kPeriod + 5e-8);   // RT 36 kOhm: 4 us
    double after = 0.0, syncAfter = 0.0;
    for (size_t i = moved; i < vcc.size(); ++i) { after = std::max(after, gate[i]); syncAfter = std::max(syncAfter, sync[i]); }
    // The regulator cannot sink, and nothing loads VCC here: it keeps what the last charging step (31 mV) overshot.
    CHECK_THAT(vcc.back(), WithinAbs(7.6, 0.035));
    // The gate's settled on-level is VCC's; a short peak above it is the solver's overshoot on the edge (7.69 / 7.68 / 7.66 V at
    // 50 / 5 / 1 ns steps), allowed up to 0.1 V (Alf 2026-12-14).
    double settledOn = 0.0;
    for (size_t i = moved; i + 1 < gate.size(); ++i)
        if (gate[i] > 6.0 && std::abs(gate[i + 1] - gate[i]) < 1e-4) settledOn = gate[i];
    CHECK_THAT(settledOn, WithinAbs(7.6, 0.035));
    CHECK(after <= settledOn + 0.1);
    CHECK(syncAfter < 1e-3);   // nothing trips the main switch off, so its rectifier is never commanded on
    // 10 uA into 1 nF: 10 V/ms from the lockout's release; the amplifier's output (on FB) is the lower of SS and 1.2 V.
    bool seen = false;
    for (size_t i = up; i < ss.size() && !seen; ++i)
        if (ss[i] >= 0.8) {
            seen = true;
            CHECK_THAT(r.time[i] - r.time[up], WithinAbs(80e-6, 1e-6));
            CHECK_THAT(comp[i], WithinAbs(ss[i], 5e-3));
        }
    CHECK(seen);
    CHECK(ss.back() > 2.0);
    CHECK_THAT(comp.back(), WithinAbs(1.2, 5e-3));
}

// ── COMP law, current limit, enable pin and zero-cross detection, each on its own source (TEST INPUTS throughout) ────────
namespace {
struct Sim {
    std::vector<double> t;
    std::map<std::string, std::vector<double>> v;
    // Times at which v(a) - v(b) ("0": ground) passes `level` going up (or down).
    std::vector<double> crossings(const std::string& a, const std::string& b, double level, bool up) const {
        std::vector<double> out;
        auto at = [&](size_t i) { return v.at(a)[i] - (b == "0" ? 0.0 : v.at(b)[i]) - level; };
        for (size_t i = 1; i < t.size(); ++i)
            if (up ? (at(i - 1) < 0.0 && at(i) >= 0.0) : (at(i - 1) >= 0.0 && at(i) < 0.0))
                out.push_back(t[i - 1] + (t[i] - t[i - 1]) * at(i - 1) / (at(i - 1) - at(i)));
        return out;
    }
    std::vector<double> low(bool up) const { return crossings("gate", "0", 3.8, up); }
    std::vector<double> high(bool up) const { return crossings("gatesync", "gatesyncdrvlow", 3.8, up); }
    // Largest |v(a) - v(b)| between two times.
    double largest(const std::string& a, const std::string& b, double from, double to) const {
        double m = 0.0;
        for (size_t i = 0; i < t.size(); ++i)
            if (t[i] >= from && t[i] <= to) m = std::max(m, std::abs(v.at(a)[i] - (b == "0" ? 0.0 : v.at(b)[i])));
        return m;
    }
};
// The leaf of `d` with every port on the node of its own name, except `nodes`; the dead times as in simulate().
Sim run_leaf(json d, const CTAS::CtasContext& c, const std::map<std::string, std::string>& nodes, const std::string& sources,
             const std::string& tran) {
    REQUIRE(Kirchhoff::ngspice_in_process_available());
    lm5122_electrical(d)["gateDrive"]["deadTimes"] = {
        {{"edge", "highSideOffToLowSideOn"}, {"value", {{"nominal", kLowOn}}}},
        {{"edge", "lowSideOffToHighSideOn"}, {"value", {{"nominal", kHighOn}}}}};
    const json leaf = CTAS::ctas_to_cias(d, PEAS::Fidelity(PEAS::Fidelity::Origin::DATASHEET), "U1", c);
    const auto circuit = CIAS::CiasCircuit::from_json(leaf);
    for (const auto& p : CIAS::validate_cias_structure(circuit)) FAIL("CIAS structural problem: " + p);
    std::string instance = "XU1";
    for (const auto& p : leaf.at("ports")) {
        const std::string n = p.at("name").get<std::string>();
        const auto it = nodes.find(n);
        instance += " " + (it == nodes.end() ? n : it->second);
    }
    const std::string deck = "* CTAS LM5122\n" + CIAS::CiasCircuitConverter(CIAS::CircuitSimulator::Ngspice).to_subckt(circuit) +
                             sources + "Rlo gate 0 1e6\nRho gateSync gateSyncDrvLow 1e6\n" + instance +
                             " U1\n.options vntol=1e-06 method=gear\n.tran " + tran + "\n.end\n";
    INFO(deck);
    const auto r = Kirchhoff::run_ngspice_in_process(deck, 120.0);
    if (!r.success) FAIL("in-process ngspice failed: " + r.error);
    Sim out;
    out.t = r.time;
    for (const auto& [name, v] : r.vectors) {
        std::string n = name;
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char ch) { return std::tolower(ch); });
        if (n.rfind("v(", 0) == 0) n = n.substr(2, n.size() - 3);
        if (v.size() == r.time.size()) out.v[n] = v;
    }
    return out;
}
const std::string kRails = "Vvcc drvHigh 0 DC 7.6\nVsw gateSyncDrvLow 0 DC 20\nVbst gateSyncDrvHigh gateSyncDrvLow DC 7.6\n";
// 0 to 100 mV at the current-sense pins in 3.96 us of each period, from the clock edge.
const std::string kRamp = "Vsen isenseP 0 PULSE(0 0.1 1e-6 3.96e-6 0.02e-6 0.02e-6 4e-6)\n";
const std::map<std::string, std::string> kGrounded{{"errM", "0"}, {"isenseM", "0"}, {"drvLow", "0"}};
CTAS::CtasContext delayed_clock() {
    CTAS::CtasContext c = lm5122_circuit();
    c.clockPhaseDelay = 360.0 * kPhase / kPeriod;
    return c;
}
}  // namespace

TEST_CASE("COMP law in-process: the main switch turns off where 10 V(CS) meets gain (V(COMP) - offset), or at the 75 mV limit",
          "[ctas][abt3624][controlinput][ngspice]") {
    struct Case { double offset, gain, comp, trip; };   // trip: V at the current-sense pins
    for (const Case& k : {Case{1.1, 1.0, 1.6, 0.050},     // 0.5 V / 10
                          Case{1.1, 0.5, 1.6, 0.025},     // 0.5 x 0.5 V / 10
                          Case{1.3, 1.0, 1.6, 0.030},     // 0.3 V / 10
                          Case{1.1, 1.0, 2.6, 0.075}}) {  // 1.5 V / 10 = 150 mV is above the printed 75 mV limit
        CAPTURE(k.offset, k.gain, k.comp);
        json d = lm5122_synchronous();
        lm5122_electrical(d)["controlInput"]["offset"] = {{"nominal", k.offset}};
        lm5122_electrical(d)["controlInput"]["gain"] = {{"nominal", k.gain}};
        const Sim s = run_leaf(d, delayed_clock(), kGrounded,
                               "Verr errP 0 DC " + std::to_string(k.comp) + "\n" + kRamp + kRails, "1e-08 41e-6 0 5e-9");
        const auto off = s.low(false);
        REQUIRE(off.size() == 10);
        for (size_t i = 0; i < off.size(); ++i)
            CHECK_THAT(off[i] - kPhase - double(i) * kPeriod, WithinAbs(k.trip / 0.1 * 3.96e-6, 15e-9));
    }
    // V(COMP) below the offset asks for no current: the main switch never turns on.
    const Sim s = run_leaf(lm5122_synchronous(), delayed_clock(), kGrounded, "Verr errP 0 DC 1.0\n" + kRamp + kRails, "1e-08 41e-6 0 5e-9");
    CHECK(s.largest("gate", "0", 0.0, 41e-6) < 1e-3);
}

// The divider is a source behind 10 kohm: 10 uA out of the pin adds 100 mV while the part is on. The source rises 0.05 V/us
// to 2 V at 40 us and falls at the same rate from 50 us: on at 1.2 V (24 us), off when source + 0.1 V is 1.2 V (68 us).
TEST_CASE("enable pin in-process: both gates stay off below its threshold, and its current sets the hysteresis on the divider",
          "[ctas][abt2730][enable][ngspice]") {
    auto c = delayed_clock();
    c.enableInput = true;
    auto nodes = kGrounded;
    nodes["enRef"] = "0";
    const Sim s = run_leaf(lm5122_enabled(lm5122_synchronous()), c, nodes,
                           "Verr errP 0 DC 1.6\n" + kRamp + kRails +
                           "Vdiv div 0 PWL(0 0 40e-6 2 50e-6 2 90e-6 0)\nRdiv div en 10k\n", "1e-08 90e-6 0 2e-8");
    CHECK(s.largest("gate", "0", 0.0, 23.9e-6) < 1e-3);
    CHECK(s.largest("gatesync", "gatesyncdrvlow", 0.0, 23.9e-6) < 1e-3);
    CHECK(s.largest("en", "div", 0.0, 23.9e-6) < 1e-6);
    CHECK(s.largest("en", "div", 25e-6, 67e-6) == Catch::Approx(0.1).epsilon(1e-3));
    const auto lowOn = s.low(true), highOn = s.high(true);
    CHECK(lowOn.size() >= 10);    // 44 us of 4 us periods
    CHECK(highOn.size() >= 10);
    REQUIRE_FALSE(s.low(false).empty());
    CHECK(s.low(false).back() > 60e-6);
    CHECK(s.largest("gate", "0", 68.1e-6, 90e-6) < 1e-3);
    CHECK(s.largest("gatesync", "gatesyncdrvlow", 68.1e-6, 90e-6) < 1e-3);
    CHECK(s.largest("en", "div", 68.1e-6, 90e-6) < 1e-6);
}

// 12 V on VIN, 0.1 uF on VCC. The pin is at 0 V until 20 us, at 0.8 V (standby) until 60 us, then at 2 V.
TEST_CASE("enable pin in-process: the internal supply is off below standby and runs, with the gates off, above it",
          "[ctas][abt2730][enable][supply][ngspice]") {
    auto c = delayed_clock();
    c.enableInput = c.internalSupply = true;
    auto nodes = kGrounded;
    for (const char* p : {"enRef", "pgnd", "gateSyncDrvLow"}) nodes[p] = "0";
    for (const char* p : {"drvHigh", "gateSyncDrvHigh"}) nodes[p] = "vcc";
    const Sim s = run_leaf(lm5122_enabled(lm5122_supplied()), c, nodes,
                           "Verr errP 0 DC 1.6\n" + kRamp + "Vin vin 0 DC 12\nCvcc vcc 0 1e-7\nVgl gateSyncDrvLow 0 DC 0\n"
                           "Vdiv div 0 PWL(0 0 20e-6 0 20.01e-6 0.8 60e-6 0.8 60.01e-6 2)\nRdiv div en 10\n",
                           "1e-08 90e-6 0 2e-8 uic");
    CHECK(s.largest("vcc", "0", 0.0, 19.9e-6) < 1e-3);
    const auto up = s.crossings("vcc", "0", 4.0, true);
    REQUIRE(up.size() == 1);
    CHECK_THAT(up[0], WithinAbs(20e-6 + 1e-7 * 4.0 / 0.062, 1e-7));
    CHECK(s.largest("gate", "0", 0.0, 60e-6) < 1e-3);        // VCC is up: only the enable pin holds the gates
    CHECK(s.largest("gatesync", "0", 0.0, 60e-6) < 1e-3);
    REQUIRE_FALSE(s.low(true).empty());
    CHECK(s.low(true).front() < 65e-6);
    CHECK(s.low(true).size() >= 6);
}

// 0.1 nF from DG to ground: 25 uA is 0.25 V/us, 90 us to 12 V + 10.5 V. The enable pin is high from 10 us to 130 us; VIN drops
// to 11 V at 115 us, and the gate's level with it.
TEST_CASE("disconnect switch gate in-process: charged at the printed current to the printed level above the supply, held at "
          "ground while the part is off", "[ctas][abt2730][disconnectswitch][ngspice]") {
    auto c = delayed_clock();
    c.enableInput = c.disconnectSwitchGate = true;
    auto nodes = kGrounded;
    nodes["enRef"] = "0";
    const Sim s = run_leaf(lm5122_disconnect_switch(lm5122_enabled(lm5122_synchronous())), c, nodes,
                           "Verr errP 0 DC 1.6\n" + kRamp + kRails + "Vin dgSupply 0 PWL(0 12 115e-6 12 116e-6 11)\nCg dg 0 1e-10 IC=0\n"
                           "Ven en 0 PWL(0 0 10e-6 0 10.1e-6 2 130e-6 2 130.1e-6 0)\n", "1e-08 150e-6 0 5e-8 uic");
    CHECK(s.largest("dg", "0", 0.0, 10e-6) < 1e-6);
    const auto at5 = s.crossings("dg", "0", 5.0, true), at20 = s.crossings("dg", "0", 20.0, true);
    REQUIRE(at5.size() == 1);
    REQUIRE(at20.size() == 1);
    CHECK_THAT(at5[0], WithinAbs(10.06e-6 + 20e-6, 0.2e-6));
    CHECK_THAT(at20[0] - at5[0], WithinAbs(60e-6, 0.1e-6));
    const auto between = [&](double from, double to) {
        double lo = 1e9, hi = -1e9;
        for (size_t i = 0; i < s.t.size(); ++i)
            if (s.t[i] >= from && s.t[i] <= to) { lo = std::min(lo, s.v.at("dg")[i]); hi = std::max(hi, s.v.at("dg")[i]); }
        return std::pair{lo, hi};
    };
    const auto [lo, hi] = between(105e-6, 114.9e-6);
    CHECK_THAT(lo, WithinAbs(22.5, 1e-2));
    CHECK_THAT(hi, WithinAbs(22.5, 1e-2));
    const auto [lo11, hi11] = between(120e-6, 129.9e-6);
    CHECK_THAT(lo11, WithinAbs(21.5, 1e-2));
    CHECK_THAT(hi11, WithinAbs(21.5, 1e-2));
    CHECK(s.largest("dg", "0", 132e-6, 150e-6) < 1e-3);
    CHECK_FALSE(s.low(true).empty());
}

// Ruling 175 draft: the BST charge pump. The switch idles: SW is a fixed source (V_SW), the boot capacitor is 1 nF from BST to SW,
// nothing else loads BST. 200 uA into 1 nF is 0.2 V/us. VCC (0.1 uF) rises at the 62 mA limit once the enable pin passes the
// 0.4 V standby level: 4 V (the VCC UV threshold) 6.45 us later.
namespace {
struct PumpRun {
    Sim s;
    double vccUp = 0.0;   // s, VCC crosses its 4 V lockout
};
PumpRun run_pump(const std::string& enable, double vsw, double bootIc, double end) {
    auto c = delayed_clock();
    c.enableInput = c.internalSupply = c.bootstrapChargePump = true;
    auto nodes = kGrounded;
    for (const char* p : {"enRef", "pgnd"}) nodes[p] = "0";
    nodes["drvHigh"] = "vcc";
    for (const char* p : {"gateSyncDrvHigh", "bcpBoot"}) nodes[p] = "bst";
    for (const char* p : {"gateSyncDrvLow", "bcpSw"}) nodes[p] = "sw";
    PumpRun r;
    r.s = run_leaf(lm5122_bootstrap_pump(lm5122_enabled(lm5122_supplied())), c, nodes,
                   "Verr errP 0 DC 1.6\n" + kRamp + "Vin vin 0 DC 12\nCvcc vcc 0 1e-7\nVsw sw 0 DC " + std::to_string(vsw) +
                   "\nCbst bst sw 1e-9 IC=" + std::to_string(bootIc) + "\nVdiv div 0 " + enable + "\nRdiv div en 10\n",
                   "1e-08 " + std::to_string(end) + " 0 2e-8 uic");
    const auto up = r.s.crossings("vcc", "0", 4.0, true);
    REQUIRE(up.size() == 1);
    r.vccUp = up[0];
    return r;
}
std::vector<double> boot_voltage(const Sim& s) {
    std::vector<double> v(s.t.size());
    for (size_t i = 0; i < s.t.size(); ++i) v[i] = s.v.at("bst")[i] - s.v.at("sw")[i];
    return v;
}
}  // namespace

TEST_CASE("bootstrap charge pump in-process: off while the enable pin is below its threshold, then the printed current into "
          "the boot capacitor up to the printed level", "[ctas][bst175][bootstrappump][ngspice]") {
    // The enable pin at 0.8 V from 5 us (above standby, VCC rises; below the 1.2 V start: the part does not run), 2 V from 40 us.
    const PumpRun r = run_pump("PWL(0 0 5e-6 0 5.01e-6 0.8 40e-6 0.8 40.01e-6 2)", 12.0, 0.0, 120e-6);
    const Sim& s = r.s;
    REQUIRE(s.t.back() >= 0.999 * 120e-6);
    CHECK(r.vccUp < 40e-6);
    const auto vb = boot_voltage(s);
    for (size_t i = 0; i < s.t.size(); ++i)
        if (s.t[i] <= 40e-6) { CHECK(std::abs(vb[i]) < 1e-3); if (std::abs(vb[i]) >= 1e-3) break; }
    // 0.2 V/us from the enable edge: 4 V 20 us later, 8 V 20 us after that.
    std::vector<double> at4, at8;
    for (size_t i = 1; i < s.t.size(); ++i) {
        if (vb[i - 1] < 4.0 && vb[i] >= 4.0) at4.push_back(s.t[i]);
        if (vb[i - 1] < 8.0 && vb[i] >= 8.0) at8.push_back(s.t[i]);
    }
    REQUIRE(at4.size() == 1);
    REQUIRE(at8.size() == 1);
    CHECK_THAT(at4[0], WithinAbs(40.01e-6 + 20e-6, 0.2e-6));
    CHECK_THAT(at8[0] - at4[0], WithinAbs(20e-6, 0.1e-6));
    // Settled at the level printed at V_SW = 12 V, and held there.
    for (size_t i = 0; i < s.t.size(); ++i)
        if (s.t[i] >= 90e-6) { CHECK_THAT(vb[i], WithinAbs(8.5, 2e-3)); if (std::abs(vb[i] - 8.5) > 2e-3) break; }
}

TEST_CASE("bootstrap charge pump in-process: with the enable pin high it waits for VCC above its lockout",
          "[ctas][bst175][bootstrappump][ngspice]") {
    const PumpRun r = run_pump("PWL(0 0 5e-6 0 5.01e-6 2)", 12.0, 0.0, 60e-6);
    const Sim& s = r.s;
    CHECK_THAT(r.vccUp, WithinAbs(5.01e-6 + 1e-7 * 4.0 / 0.062, 0.3e-6));
    const auto vb = boot_voltage(s);
    for (size_t i = 0; i < s.t.size(); ++i)
        if (s.t[i] <= r.vccUp - 0.05e-6) { CHECK(std::abs(vb[i]) < 1e-3); if (std::abs(vb[i]) >= 1e-3) break; }
    std::vector<double> at4;
    for (size_t i = 1; i < s.t.size(); ++i)
        if (vb[i - 1] < 4.0 && vb[i] >= 4.0) at4.push_back(s.t[i]);
    REQUIRE(at4.size() == 1);
    CHECK_THAT(at4[0] - r.vccUp, WithinAbs(20e-6, 0.2e-6));
}

TEST_CASE("bootstrap charge pump in-process: the level follows the switch-node voltage between the printed points, the end "
          "points' outside them, and the pump never pulls a higher boot voltage down", "[ctas][bst175][bootstrappump][ngspice]") {
    // V_SW, initial boot voltage, expected level: the two printed points, half-way between them, beyond each end, and a boot
    // capacitor already above the level (held, not discharged).
    const auto [vsw, ic, level] = GENERATE(table<double, double, double>({
        {12.0, 0.0, 8.5}, {9.0, 0.0, 6.2}, {10.5, 0.0, 7.35}, {15.0, 0.0, 8.5}, {6.0, 0.0, 6.2}, {9.0, 7.6, 7.6}}));
    CAPTURE(vsw, ic, level);
    const PumpRun r = run_pump("PWL(0 0 5e-6 0 5.01e-6 2)", vsw, ic, 70e-6);
    const Sim& s = r.s;
    REQUIRE(s.t.back() >= 0.999 * 70e-6);
    const auto vb = boot_voltage(s);
    for (size_t i = 0; i < s.t.size(); ++i)
        if (s.t[i] >= 60e-6) { CHECK_THAT(vb[i], WithinAbs(level, 2e-3)); if (std::abs(vb[i] - level) > 2e-3) break; }
}

// Ruling 180 draft: the LM5121's third condition (lm5121_gate_source_pump). As run_pump, with the enable pin high from 5 us, V_SW =
// 12 V, and V(DG, DS) a source: DS at ground, DG as `dg`. The disconnect switch's own gate output is not lowered here
// (context.disconnectSwitchGate false): the source stands for it.
namespace {
PumpRun run_pump_gate_source(const std::string& dg, double end) {
    auto c = delayed_clock();
    c.enableInput = c.internalSupply = c.bootstrapChargePump = true;
    auto nodes = kGrounded;
    for (const char* p : {"enRef", "pgnd", "bcpDs"}) nodes[p] = "0";
    nodes["drvHigh"] = "vcc";
    nodes["bcpDg"] = "dg";
    for (const char* p : {"gateSyncDrvHigh", "bcpBoot"}) nodes[p] = "bst";
    for (const char* p : {"gateSyncDrvLow", "bcpSw"}) nodes[p] = "sw";
    PumpRun r;
    r.s = run_leaf(lm5121_gate_source_pump(lm5122_bootstrap_pump(lm5122_disconnect_switch(lm5122_enabled(lm5122_supplied())))), c,
                   nodes,
                   "Verr errP 0 DC 1.6\n" + kRamp + "Vin vin 0 DC 12\nCvcc vcc 0 1e-7\nVsw sw 0 DC 12\nCbst bst sw 1e-9 IC=0\n"
                   "Vdiv div 0 PWL(0 0 5e-6 0 5.01e-6 2)\nRdiv div en 10\nVdg dg 0 " + dg + "\n",
                   "1e-08 " + std::to_string(end) + " 0 2e-8 uic");
    const auto up = r.s.crossings("vcc", "0", 4.0, true);
    REQUIRE(up.size() == 1);
    r.vccUp = up[0];
    return r;
}
}  // namespace

TEST_CASE("bootstrap charge pump in-process, LM5121's third condition: it waits for V(DG, DS) above the printed 5.4 V, keeps "
          "running down to 5.2 V and stops below it, holding the boot voltage", "[ctas][bst175][bst180][bootstrappump][ngspice]") {
    // V(DG, DS): 0 until 30 us, 6 V at 31 us (5.4 V at 30.9 us); 5.3 V from 45 us (above 5.4 - 0.2: still on); 5.0 V from 55 us
    // (below: off); 6 V again from 70 us.
    const PumpRun r = run_pump_gate_source("PWL(0 0 30e-6 0 31e-6 6 45e-6 6 45.01e-6 5.3 55e-6 5.3 55.01e-6 5.0 70e-6 5.0 70.01e-6 6)",
                                           110e-6);
    const Sim& s = r.s;
    REQUIRE(s.t.back() >= 0.999 * 110e-6);
    CHECK(r.vccUp < 30e-6);   // VCC and the enable pin allow it long before the gate-source detection does
    const auto vb = boot_voltage(s);
    for (size_t i = 0; i < s.t.size(); ++i)
        if (s.t[i] <= 30.85e-6) { CHECK(std::abs(vb[i]) < 1e-3); if (std::abs(vb[i]) >= 1e-3) break; }
    std::vector<double> at1;
    for (size_t i = 1; i < s.t.size(); ++i)
        if (vb[i - 1] < 1.0 && vb[i] >= 1.0) at1.push_back(s.t[i]);
    REQUIRE(at1.size() == 1);
    CHECK_THAT(at1[0], WithinAbs(30.9e-6 + 5e-6, 0.2e-6));   // 0.2 V/us from the detection
    // Still charging at 5.3 V; stopped from 55 us at 0.2 V/us x (55 - 30.9) us = 4.82 V, and held there until 70 us.
    double stopped = 0.0;
    for (size_t i = 0; i < s.t.size(); ++i)
        if (s.t[i] <= 55.05e-6) stopped = vb[i];
    CHECK_THAT(stopped, WithinAbs(0.2 * (55.0 - 30.9), 0.05));
    for (size_t i = 0; i < s.t.size(); ++i)
        if (s.t[i] >= 55.1e-6 && s.t[i] <= 69.9e-6) { CHECK_THAT(vb[i], WithinAbs(stopped, 2e-3)); if (std::abs(vb[i] - stopped) > 2e-3) break; }
    // Back on from 70 us, up to the level printed at V_SW = 12 V.
    for (size_t i = 0; i < s.t.size(); ++i)
        if (s.t[i] >= 100e-6) { CHECK_THAT(vb[i], WithinAbs(8.5, 2e-3)); if (std::abs(vb[i] - 8.5) > 2e-3) break; }
}

TEST_CASE("zero-cross detection in-process: the rectifier turns off at the printed threshold for the rest of the cycle, and "
          "nothing read in the dead time counts", "[ctas][abt2730][zerocross][ngspice]") {
    auto c = delayed_clock();
    c.lightLoadMode = CTAS::CtasContext::LightLoadMode::AutoLightLoad;
    auto nodes = kGrounded;
    nodes["zcN"] = "0";
    const json d = lm5122_zero_cross(lm5122_synchronous());
    // Main switch on 80 ns to 1.98 us after the clock edge, rectifier from 2.04 us. The pins fall from 100 mV to 0 in the
    // first 3 us, so through 6 mV at 2.82 us, and are back at 100 mV from 3.03 us.
    Sim s = run_leaf(d, c, nodes, "Verr errP 0 DC 1.6\n" + kRamp + kRails +
                     "Vzc zcP 0 PULSE(0.1 0 1e-6 3e-6 0.02e-6 0.01e-6 4e-6)\n", "1e-08 41e-6 0 5e-9");
    auto rise = s.high(true), fall = s.high(false);
    REQUIRE(rise.size() == 10);
    REQUIRE(fall.size() == 11);    // the first: the clock ends the state the run starts in
    for (size_t i = 0; i < 10; ++i) {
        INFO("period " << i);
        CHECK_THAT(rise[i] - kPhase - double(i) * kPeriod, WithinAbs(2.04e-6, 15e-9));
        CHECK_THAT(fall[i + 1] - kPhase - double(i) * kPeriod, WithinAbs(2.82e-6, 15e-9));
    }
    CHECK(s.low(true).size() == 10);
    // Below the threshold from the clock edge to 2.02 us, i.e. until 20 ns before the rectifier turns on: it stays on until
    // the next clock edge.
    s = run_leaf(d, c, nodes, "Verr errP 0 DC 1.6\n" + kRamp + kRails +
                 "Vzc zcP 0 PULSE(0.1 -0.1 1e-6 0.01e-6 0.01e-6 2e-6 4e-6)\n", "1e-08 41e-6 0 5e-9");
    rise = s.high(true);
    fall = s.high(false);
    REQUIRE(rise.size() == 10);
    REQUIRE(fall.size() == 10);
    for (size_t i = 0; i < 10; ++i) {
        INFO("period " << i);
        CHECK_THAT(rise[i] - kPhase - double(i) * kPeriod, WithinAbs(2.04e-6, 15e-9));
        CHECK_THAT(fall[i] - kPhase - double(i) * kPeriod, WithinAbs(0.0, 20e-9));
    }
}

// ── diode emulation forced below 1.2 V on the soft-start pin (LM5122 SNVS954H p.23), mode pin at forced PWM ──────────────
namespace {
CTAS::CtasContext forced_emulation_circuit() {
    auto c = delayed_clock();
    c.internalErrorAmplifier = c.softStart = true;
    return c;
}
std::map<std::string, std::string> forced_emulation_nodes() {
    auto nodes = kGrounded;
    for (const char* p : {"ampRef", "eaLowRef", "zcN"}) nodes[p] = "0";
    return nodes;
}
// The amplifier follows FB - min(1.2 V, V(SS)) + `volts`, so COMP sits at `volts` and the soft start acts on the rectifier only.
std::string comp_at(const std::string& volts) { return "Bfb fb 0 V=V(comp)-(" + volts + ")+min(1.2,V(ss))\n"; }
// The soft-start pin below the level for the first five periods, above it from the sixth one's on-time.
const std::string kSoftStart = "Vss ss 0 PWL(0 1.0 21.5e-6 1.0 21.51e-6 1.4)\n";
}  // namespace

TEST_CASE("forced diode emulation in-process: the rectifier turns off at the printed threshold below the soft-start level, and "
          "runs to the next clock edge above it", "[ctas][abt2730][forcedemulation][ngspice]") {
    const bool forcedPwm = GENERATE(true, false);
    CAPTURE(forcedPwm);
    auto c = forced_emulation_circuit();
    if (!forcedPwm) c.lightLoadMode = CTAS::CtasContext::LightLoadMode::AutoLightLoad;
    // As in the zero-cross test: main switch on to 1.98 us, rectifier from 2.04 us, the pins through 6 mV at 2.82 us.
    const Sim s = run_leaf(lm5122_forced_emulation(lm5122_supplied()), c, forced_emulation_nodes(),
                           comp_at("1.6") + kRamp + kRails + kSoftStart +
                           "Vzc zcP 0 PULSE(0.1 0 1e-6 3e-6 0.02e-6 0.01e-6 4e-6)\n", "1e-08 41e-6 0 5e-9");
    const auto rise = s.high(true), fall = s.high(false);
    REQUIRE(rise.size() == 10);
    CHECK(s.low(true).size() == 10);
    for (size_t i = 0; i < 10; ++i) {
        INFO("period " << i);
        const double edge = kPhase + double(i) * kPeriod;
        CHECK_THAT(rise[i] - edge, WithinAbs(2.04e-6, 15e-9));
        const auto off = std::find_if(fall.begin(), fall.end(), [&](double t) { return t > rise[i]; });
        if (i == 9 && forcedPwm) { CHECK(off == fall.end()); continue; }   // on when the run ends, at the next edge
        REQUIRE(off != fall.end());
        CHECK_THAT(*off - edge, WithinAbs(i < 5 || !forcedPwm ? 2.82e-6 : kPeriod, 20e-9));
    }
}

TEST_CASE("forced diode emulation in-process: below the soft-start level the rectifier does not turn on at all unless the "
          "threshold was reached in the main switch's on-time", "[ctas][abt2730][forcedemulation][ngspice]") {
    // 3 mV throughout (no current to speak of), or 100 mV that comes only after the main switch has turned off.
    const std::string sense = GENERATE("Vzc zcP 0 DC 3e-3\n", "Vzc zcP 0 PULSE(0 0.1 3.01e-6 0.01e-6 0.01e-6 1.9e-6 4e-6)\n");
    CAPTURE(sense);
    const Sim s = run_leaf(lm5122_forced_emulation(lm5122_supplied()), forced_emulation_circuit(), forced_emulation_nodes(),
                           comp_at("1.6") + kRamp + kRails + kSoftStart + sense, "1e-08 41e-6 0 5e-9");
    CHECK(s.low(true).size() == 10);
    CHECK(s.largest("gatesync", "gatesyncdrvlow", 1.1e-6, 21.5e-6) < 1e-3);
    const auto rise = s.high(true);
    REQUIRE(rise.size() == 5);
    for (size_t i = 0; i < 5; ++i) CHECK_THAT(rise[i] - kPhase - double(i + 5) * kPeriod, WithinAbs(2.04e-6, 15e-9));
}

// 10 uA from outside (the master's) into 1 nF at 0.995 V: 10 mV/us, 1.2 V at 20.5 us, between two on-times of the rectifier. A
// charging current of the leaf's own would get there at 10 us.
TEST_CASE("soft-start pin of a slave in-process: it adds no current to the shared capacitor, and forces diode emulation until "
          "the capacitor passes the level", "[ctas][abt2730][slavesoftstart][ngspice]") {
    auto c = delayed_clock();
    c.errorAmplifierDisabled = c.softStart = true;
    auto nodes = kGrounded;
    nodes["zcN"] = "0";
    const Sim s = run_leaf(lm5122_forced_emulation(lm5122_supplied()), c, nodes,
                           "Verr errP 0 DC 1.6\n" + kRamp + kRails + "Iss 0 ss DC 10e-6\nCss ss 0 1e-9 IC=0.995\n"
                           "Vzc zcP 0 PULSE(0.1 0 1e-6 3e-6 0.02e-6 0.01e-6 4e-6)\n", "1e-08 41e-6 0 5e-9 uic");
    for (size_t i = 0; i < s.t.size(); ++i)
        if (std::abs(s.v.at("ss")[i] - 0.995 - 1e4 * s.t[i]) > 1e-3) { CAPTURE(s.t[i]); CHECK_THAT(s.v.at("ss")[i], WithinAbs(0.995 + 1e4 * s.t[i], 1e-3)); break; }
    auto rise = s.high(true), fall = s.high(false);
    REQUIRE(rise.size() == 11);
    CHECK(rise.front() < kPhase);      // the rectifier is commanded on until the first clock edge, and its current is there
    rise.erase(rise.begin());
    CHECK(s.low(true).size() == 10);   // the soft start does not hold the modulator back: its error comes from outside
    for (size_t i = 0; i < 9; ++i) {
        INFO("period " << i);
        const double edge = kPhase + double(i) * kPeriod;
        const auto off = std::find_if(fall.begin(), fall.end(), [&](double t) { return t > rise[i]; });
        REQUIRE(off != fall.end());
        CHECK_THAT(*off - edge, WithinAbs(i < 5 ? 2.82e-6 : kPeriod, 20e-9));
    }
}

// The circuit of "internal supply in-process", on the record with the field: FB on COMP, the sense pins at 0 V. Until SS
// reaches the 1.1 V offset of the COMP law the main switch is off, and its complement would hold the rectifier on.
TEST_CASE("forced diode emulation in-process: a part starting from its own supply keeps the rectifier off while nothing flows",
          "[ctas][abt2730][forcedemulation][supply][ngspice]") {
    auto c = lm5122_circuit();
    c.internalSupply = c.internalErrorAmplifier = c.softStart = true;
    auto nodes = kGrounded;
    for (const char* p : {"ampRef", "eaLowRef", "pgnd", "isenseP", "zcP", "zcN", "gateSyncDrvLow"}) nodes[p] = "0";
    for (const char* p : {"drvHigh", "gateSyncDrvHigh"}) nodes[p] = "vcc";
    nodes["fb"] = "comp";
    const Sim s = run_leaf(lm5122_forced_emulation(lm5122_supplied()), c, nodes,
                           "Vin vin 0 DC 12\nCvcc vcc 0 1e-7\nCss ss 0 1e-9\nVgl gateSyncDrvLow 0 DC 0\nRcomp comp 0 1e6\n",
                           "1e-08 300e-6 0 5e-8 uic");
    CHECK(s.largest("gatesync", "0", 0.0, 300e-6) < 1e-3);
    CHECK(s.largest("gate", "0", 0.0, 300e-6) > 7.0);
    CHECK(s.v.at("ss").back() > 2.0);
}

// A boost stage with its output already at 24 V from 12 V: 10 uH, 5 mohm, body diodes. COMP at 1.2 V asks for a 2 A peak, so
// the current is back at zero 0.6 us before each clock edge. Forced PWM then pulls it negative at 1.2 A/us.
TEST_CASE("forced diode emulation in-process: a pre-biased output drives no reverse current below the soft-start level",
          "[ctas][abt2730][forcedemulation][ngspice]") {
    auto nodes = forced_emulation_nodes();
    nodes["zcP"] = nodes["isenseP"] = "csp";
    nodes["zcN"] = nodes["isenseM"] = "csn";
    nodes["gateSyncDrvLow"] = "0";
    const Sim s = run_leaf(lm5122_forced_emulation(lm5122_supplied()), forced_emulation_circuit(), nodes,
                           comp_at("1.2") + "Vgl gateSyncDrvLow 0 DC 0\nVvcc drvHigh 0 DC 7.6\nVbst gateSyncDrvHigh 0 DC 7.6\n" + kSoftStart +
                           "Vin csp 0 DC 12\nRs csp csn 5m\nL1 csn sw 10u IC=0\nVout out 0 DC 24\nRsw sw 0 10k\n"
                           "Slo sw 0 gate 0 SWM\nShi out sw gateSync 0 SWM\n.model SWM SW(Vt=3 Vh=0.5 Ron=5m Roff=1e6)\n"
                           "Dlo 0 sw DB\nDhi sw out DB\n.model DB D(IS=1e-12 N=1 RS=1m)\n", "1e-08 41e-6 0 5e-9 uic");
    double before = 0.0, after = 0.0, peak = 0.0;   // A
    for (size_t i = 0; i < s.t.size(); ++i) {
        const double a = (s.v.at("csp")[i] - s.v.at("csn")[i]) / 5e-3;
        double& lowest = s.t[i] < 21.5e-6 ? before : after;
        lowest = std::min(lowest, a);
        peak = std::max(peak, a);
    }
    CHECK_THAT(peak, WithinAbs(2.0, 0.1));
    CHECK(before > -0.02);
    CHECK(after < -0.5);
    CHECK(s.high(true).size() == 10);   // it does conduct while the current is above the threshold
}

// ── the band over which a charging current falls to zero at its printed level (kChargeBand) ─────────────────────────────
// PMP21274's parts around the LM5122's VCC, its VIN pin and its bootstrap: 3.3 ohm and 0.47 uF (13 mohm) on VIN, 1 uF (45
// mohm) on VCC, a diode and 0.1 uF (40 ohm) to a switch node that the low-side gate pulls to ground from 300 us on.
// With the regulator's full current within 1 uV of its level the run stops in "timestep too small" 13 to 25 us after the
// first pulse, at the capacitor of the VIN pin.
TEST_CASE("internal supply in-process: the regulator holds its level while the bootstrap capacitor is charged from it",
          "[ctas][abt2730][supply][band][ngspice]") {
    const double vin = GENERATE(12.0, 24.0);
    const std::string on = GENERATE("200n", "1.5u");
    CAPTURE(vin, on);
    auto c = delayed_clock();
    c.internalSupply = true;
    auto nodes = kGrounded;
    for (const char* p : {"pgnd", "gateSyncDrvLow"}) nodes[p] = "0";
    for (const char* p : {"drvHigh", "gateSyncDrvHigh"}) nodes[p] = "vcc";
    const Sim s = run_leaf(lm5122_supplied(), c, nodes,
                           "Verr errP 0 DC 1.6\n" + kRamp + "Vgl gateSyncDrvLow 0 DC 0\nVsup sup 0 DC " + std::to_string(vin) +
                           "\nRvin vin sup 3.3\nCvin vin cve 4.7e-07\nResrvin cve 0 0.01293839127\n"
                           "Cvcc 0 cce 1e-06\nResrvcc cce vcc 0.04516232944\n"
                           "Dbst vcc bst DBST\n.model DBST D(IS=1e-14 N=1 RS=1e-6)\nCbst sw cbe 1e-07\nResrbst cbe bst 39.78873577\n"
                           "Cs n1 cse 4.7e-10\nResrs cse sw 0.3386275385\n"
                           "Vg g 0 PULSE(0 1 300u 4n 4n " + on + " 4.4666667u)\nBlo lo 0 V=V(vcc)*(V(g)>0.5?1:0)\n"
                           "Sls sw 0 lo 0 SWLS\n.model SWLS SW(Vt=3 Vh=0.5 Ron=0.0072 Roff=1e6)\n",
                           "2.233e-08 600e-6 0 2.233e-08 uic");
    REQUIRE(s.t.back() >= 0.999 * 600e-6);
    for (size_t i = 0; i < s.t.size(); ++i)
        if (s.t[i] >= 500e-6) { CHECK_THAT(s.v.at("vcc")[i], WithinAbs(7.6, 0.1)); if (std::abs(s.v.at("vcc")[i] - 7.6) > 0.1) break; }
}
