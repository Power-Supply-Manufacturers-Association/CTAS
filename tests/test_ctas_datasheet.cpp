// ABT #2705: real controller parts lowered from their datasheet record (shunt regulator, gate
// driver), typed refusals for parts without a realization, the quasiResonant scheme, and the
// oscillator curve. Records under tests/fixtures/ are exact copies of TAS/data/controllers.ndjson
// rows (TL431, LMV431, LM3478, TC4420). Where a test needs a field the catalogue does not state
// yet (gate-driver input thresholds, an oscillator curve), it is added IN THE TEST and marked as
// a test input: those numbers are not catalogue data.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <nlohmann/json.hpp>
#include "CtasConverter.hpp"
#include "CiasCircuitConverter.hpp"

#include <cmath>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinRel;
using CTAS::CtasConversionError;
using CTAS::CtasConversionReason;

namespace {
json fixture(const std::string& file) {
    std::ifstream f(std::string(CTAS_TEST_FIXTURES) + "/" + file);
    REQUIRE(f.good());
    return json::parse(f);
}
PEAS::Fidelity ds_fid() { return PEAS::Fidelity(PEAS::Fidelity::Origin::DATASHEET); }

std::string emit(const json& leaf) {
    const auto circuit = CIAS::CiasCircuit::from_json(leaf);
    for (const auto& p : CIAS::validate_cias_structure(circuit)) FAIL("CIAS structural problem: " + p);
    return CIAS::CiasCircuitConverter(CIAS::CircuitSimulator::Ngspice).to_subckt(circuit);
}

template <class F>
CtasConversionError typed_error(F&& f) {
    try {
        f();
    } catch (const CtasConversionError& e) {
        return e;
    }
    FAIL("expected a CtasConversionError");
    throw std::logic_error("unreachable");
}

json& gate_drive(json& doc) {
    return doc["controller"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["gateDrive"];
}
json& electrical(json& doc) {
    return doc["controller"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
}

// TC4420 record + the four gate-driver fields the catalogue row does not state.
// TEST INPUTS (not catalogue data): V_IH 2.4 V, V_IL 0.8 V, TTL-style fixed thresholds, 55 ns.
json tc4420_with_test_thresholds() {
    json d = fixture("tc4420.json");
    json& g = gate_drive(d);
    g["inputThresholdHigh"] = 2.4;   // test input
    g["inputThresholdLow"] = 0.8;    // test input
    g["inputLogic"] = "ttl";         // test input
    g["propagationDelay"] = 55e-9;   // test input
    return d;
}

// LM3478 record + an R_T-programmed oscillator curve.
// TEST INPUT (not catalogue data): f_SW = 1 MHz / 300 kHz / 120 kHz at R_T = 10k / 40k / 100k.
json lm3478_with_test_oscillator() {
    json d = fixture("lm3478.json");
    electrical(d)["oscillator"] = {
        {"programming", "resistor"},
        {"programmingPin", "FA/SD"},
        {"frequencyCurve", {{"xData", {10e3, 40e3, 100e3}}, {"yData", {1e6, 300e3, 120e3}}}}};
    return d;
}
}  // namespace

// ── shunt regulator ───────────────────────────────────────────────────────────────────────────

TEST_CASE("TL431 record lowers to a shunt leaf: I_k = min(max(0,(V(ref,anode)-Vref)/Zka), cathode compliance)",
          "[ctas][abt2705][shunt]") {
    const json leaf = CTAS::ctas_to_cias(fixture("tl431.json"), ds_fid(), "U4");
    REQUIRE(leaf.at("ports").size() == 3);
    CHECK(leaf.at("ports")[0].at("name") == "cathode");
    CHECK(leaf.at("ports")[1].at("name") == "anode");
    CHECK(leaf.at("ports")[2].at("name") == "ref");
    // V_ref = referenceVoltage.nominal 2.495 V, Z_ka = shuntReference.dynamicImpedance 0.2 ohm.
    // The record's adjustableRange states only a 36 V maximum, so the compliance floor is 0 V.
    CHECK_THAT(emit(leaf), ContainsSubstring("BIka cathode anode I=min(max(0,(V(ref,anode)-(2.495))/(0.2)),"
                                             "max(0,(V(cathode,anode)-(0))/(0.2)))"));
}

TEST_CASE("a stated adjustableRange.minimum is the shunt's cathode compliance floor",
          "[ctas][abt2705][shunt]") {
    json d = fixture("tl431.json");
    electrical(d)["shuntReference"]["adjustableRange"]["minimum"] = 2.495;   // test input
    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U4");
    CHECK_THAT(emit(leaf), ContainsSubstring("max(0,(V(cathode,anode)-(2.495))/(0.2))"));
}

TEST_CASE("a shunt record whose programmable range starts at or below 0 V refuses, typed",
          "[ctas][abt2705][shunt]") {
    json d = fixture("tl431.json");
    electrical(d)["shuntReference"]["adjustableRange"]["minimum"] = 0.0;   // test input
    const auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U4"); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
}

TEST_CASE("LMV431 record (no dynamicImpedance) refuses with MissingDatasheetField",
          "[ctas][abt2705][shunt]") {
    const json lmv = fixture("lmv431.json");
    const auto e = typed_error([&] { CTAS::ctas_to_cias(lmv, ds_fid(), "U3"); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == std::vector<std::string>{
                             "manufacturerInfo.datasheetInfo.electrical.shuntReference.dynamicImpedance"});
}

TEST_CASE("a shunt record stating Zka = 0 refuses with InvalidDatasheetValue", "[ctas][abt2705][shunt]") {
    json d = fixture("tl431.json");
    electrical(d)["shuntReference"]["dynamicImpedance"] = 0.0;   // test input
    const auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U4"); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
}

// ── controllers without a model ───────────────────────────────────────────────────────────────

TEST_CASE("LM3478 (pwmController, no behavioral block) refuses with MissingBehavioralModel",
          "[ctas][abt2705]") {
    const json lm = fixture("lm3478.json");
    const auto e = typed_error([&] { CTAS::ctas_to_cias(lm, ds_fid(), "U1"); });
    CHECK(e.reason() == CtasConversionReason::MissingBehavioralModel);
    CHECK(e.missing() == std::vector<std::string>{"controller.behavioral"});
}

// ── gate driver ───────────────────────────────────────────────────────────────────────────────

TEST_CASE("TC4420 record (no input thresholds / delay) refuses with MissingDatasheetField",
          "[ctas][abt2705][gatedriver]") {
    const json tc = fixture("tc4420.json");
    const auto e = typed_error([&] { CTAS::ctas_to_cias(tc, ds_fid(), "U2"); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    const std::string p = "manufacturerInfo.datasheetInfo.electrical.gateDrive.";
    CHECK(e.missing() == std::vector<std::string>{p + "inputThresholdHigh", p + "inputThresholdLow",
                                                  p + "inputLogic", p + "propagationDelay"});
}

TEST_CASE("gate driver leaf: V_IH/V_IL hysteresis, propagation delay, output follows the vdd port",
          "[ctas][abt2705][gatedriver]") {
    const json leaf = CTAS::ctas_to_cias(tc4420_with_test_thresholds(), ds_fid(), "U2");
    REQUIRE(leaf.at("ports").size() == 4);   // in / out / vdd / gnd
    const std::string net = emit(leaf);
    // Set above V_IH = 2.4 V, reset below V_IL = 0.8 V, both against the driver's gnd port.
    CHECK_THAT(net, ContainsSubstring("V(gnd,in)>(-0.8)"));
    CHECK_THAT(net, ContainsSubstring("V(in,gnd)>(2.4)"));
    // 55 ns pure delay: matched lossless line, Z0 = 1 kohm -> L = 55 uH/m, C = 55 pF/m.
    CHECK_THAT(net, ContainsSubstring("LTRA(len=1 R=0 L=5.5e-05 C=5.5e-11)"));
    CHECK_THAT(net, ContainsSubstring("RTerm qd gnd 1000"));
    // The output is the circuit's supply times the 0/1 state: no rail picked from driveVoltage.
    CHECK_THAT(net, ContainsSubstring("BOut out gnd V=V(vdd,gnd)*V(qd,gnd)"));
}

TEST_CASE("vddReferenced gate driver scales its thresholds with V(vdd,gnd)",
          "[ctas][abt2705][gatedriver]") {
    json d = tc4420_with_test_thresholds();
    json& g = gate_drive(d);
    g["inputLogic"] = "vddReferenced";          // test input
    g["inputThresholdSupplyVoltage"] = 12.0;    // test input
    g["inputThresholdHigh"] = 8.0;              // test input
    g["inputThresholdLow"] = 4.0;               // test input
    const std::string net = emit(CTAS::ctas_to_cias(d, ds_fid(), "U2"));
    CHECK_THAT(net, ContainsSubstring("EThH thH gnd vdd gnd 0.6666666667"));
    CHECK_THAT(net, ContainsSubstring("EThL thL gnd vdd gnd 0.3333333333"));
    CHECK_THAT(net, ContainsSubstring("V(in,thH)>(0)"));
    CHECK_THAT(net, ContainsSubstring("V(thL,in)>(0)"));
}

TEST_CASE("gate driver: inverted thresholds and multi-channel drivers refuse, typed",
          "[ctas][abt2705][gatedriver]") {
    json d = tc4420_with_test_thresholds();
    gate_drive(d)["inputThresholdHigh"] = 0.5;  // test input, below V_IL 0.8
    CHECK(typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U2"); }).reason() ==
          CtasConversionReason::InvalidDatasheetValue);
    d = tc4420_with_test_thresholds();
    gate_drive(d)["channelConfiguration"] = "halfBridge";   // test input
    CHECK(typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U2"); }).reason() ==
          CtasConversionReason::Unsupported);
}

// ── quasiResonant ─────────────────────────────────────────────────────────────────────────────

namespace {
json qr_doc(json extra = json::object()) {
    json b = {{"controlScheme", "quasiResonant"}, {"currentSenseGain", 1.0},
              {"maximumFrequency", 130000.0}, {"valleyDetectThreshold", 0.1},
              {"blankingTime", 5e-7}, {"driveHigh", 12.0}, {"driveLow", 0.0}};
    b.update(extra);
    return {{"controller", {{"behavioral", b}}}, {"inputs", {{"designRequirements", json::object()}}}};
}
}  // namespace

TEST_CASE("quasiResonant lowers to valley comparator + blanking + min period + peak-current reset",
          "[ctas][abt2705][qr]") {
    const json leaf = CTAS::ctas_to_cias(qr_doc(), ds_fid(), "U5");
    CHECK(leaf.at("ports").size() == 7);   // errP errM isenseP isenseM auxP auxM gate
    const std::string net = emit(leaf);
    // Valley: out = 1 while V(aux) < valleyDetectThreshold 0.1 V.
    CHECK_THAT(net, ContainsSubstring("SCmpV valley CmpV__vh auxM auxP CMP_CmpV"));
    CHECK_THAT(net, ContainsSubstring(".model CMP_CmpV SW(Vt=-0.1 Vh=0"));
    // Minimum period 1/maximumFrequency from each turn-on; blanking from each turn-off.
    CHECK_THAT(net, ContainsSubstring("V(Tmin__tr)>=(7.692307692e-06)"));
    CHECK_THAT(net, ContainsSubstring("BTmin_lvl Tmin__lvl 0 V=(V(gate,0)>(6))"));
    CHECK_THAT(net, ContainsSubstring("V(Blank__tr)>=(5e-07)"));
    CHECK_THAT(net, ContainsSubstring("BBlank_lvl Blank__lvl 0 V=(V(gate,0)<(6))"));
    CHECK_THAT(net, ContainsSubstring("BArm set 0 V=V(valley,0)*(1-V(blank,0))*(1-V(tmin,0))"));
    // Turn-off: Ri * isense reaches the error (sense rides on errM).
    CHECK_THAT(net, ContainsSubstring("ESense sense errM isenseP isenseM 1"));
    CHECK_THAT(net, ContainsSubstring("SCmpR reset CmpR__vh sense errP CMP_CmpR"));
    CHECK_THAT(net, ContainsSubstring("BLatch gate 0 V=(0)+((12)-(0))*V(Latch__q)"));
}

TEST_CASE("quasiResonant: duty clamp without a clock refuses; missing fields throw",
          "[ctas][abt2705][qr]") {
    CHECK(typed_error([&] {
              CTAS::ctas_to_cias(qr_doc({{"maximumDutyCycle", 0.6}}), ds_fid(), "U5");
          }).reason() == CtasConversionReason::Unsupported);
    for (const char* key : {"currentSenseGain", "maximumFrequency", "valleyDetectThreshold",
                            "driveHigh", "driveLow"}) {
        json d = qr_doc();
        d["controller"]["behavioral"].erase(key);
        CHECK_THROWS_WITH(CTAS::ctas_to_cias(d, ds_fid(), "U5"), ContainsSubstring(key));
    }
}

// ── oscillator ────────────────────────────────────────────────────────────────────────────────

TEST_CASE("oscillator: f_SW read off the datasheet curve at the circuit's R_T (log-log)",
          "[ctas][abt2705][oscillator]") {
    const json d = lm3478_with_test_oscillator();
    CTAS::CtasContext ctx;
    ctx.timingResistance = 20e3;
    // Between (10k, 1 MHz) and (40k, 300 kHz), 20k is the log midpoint: f = sqrt(1e6 * 3e5).
    CHECK_THAT(*CTAS::oscillator_frequency(d, ctx), WithinRel(std::sqrt(1e6 * 3e5), 1e-12));
    ctx.timingResistance = 40e3;   // on a curve point
    CHECK_THAT(*CTAS::oscillator_frequency(d, ctx), WithinRel(300e3, 1e-12));

    ctx.timingResistance = 150e3;  // beyond the curve
    const auto e = typed_error([&] { CTAS::oscillator_frequency(d, ctx); });
    CHECK(e.reason() == CtasConversionReason::OutOfCurveRange);
    ctx.timingResistance = 5e3;    // below the curve
    CHECK(typed_error([&] { CTAS::oscillator_frequency(d, ctx); }).reason() ==
          CtasConversionReason::OutOfCurveRange);
    CHECK(typed_error([&] { CTAS::oscillator_frequency(d, CTAS::CtasContext{}); }).reason() ==
          CtasConversionReason::MissingCircuitValue);
}

TEST_CASE("oscillator: fixed frequency resolves; an R_T-C_T curve reads only at its stated C_T",
          "[ctas][abt2705][oscillator]") {
    json d = fixture("lm3478.json");
    electrical(d)["oscillator"] = {{"programming", "fixed"},
                                   {"fixedFrequency", {{"minimum", 90e3}, {"maximum", 110e3}}}};  // test input
    CHECK_THAT(*CTAS::oscillator_frequency(d, {}), WithinRel(100e3, 1e-12));

    electrical(d)["oscillator"] = {
        {"programming", "resistorCapacitor"},
        {"frequencyCurve", {{"xData", {10e3, 100e3}}, {"yData", {500e3, 50e3}},
                            {"conditions", {{"timingCapacitance", 1e-9}}}}}};   // test input
    CTAS::CtasContext ctx;
    ctx.timingResistance = 31622.7766016838;   // log midpoint
    ctx.timingCapacitance = 1e-9;
    CHECK_THAT(*CTAS::oscillator_frequency(d, ctx), WithinRel(std::sqrt(500e3 * 50e3), 1e-9));
    ctx.timingCapacitance = 2.2e-9;
    CHECK(typed_error([&] { CTAS::oscillator_frequency(d, ctx); }).reason() ==
          CtasConversionReason::OutOfCurveRange);
}

TEST_CASE("a behavioral switchingFrequency that disagrees with the part's oscillator throws",
          "[ctas][abt2705][oscillator]") {
    json d = lm3478_with_test_oscillator();
    d["controller"]["behavioral"] = {{"controlScheme", "peakCurrentMode"},
                                     {"switchingFrequency", 500e3}, {"currentSenseGain", 0.1},
                                     {"driveHigh", 5.0}, {"driveLow", 0.0}};
    CTAS::CtasContext ctx;
    ctx.timingResistance = 20e3;   // curve gives 547.7 kHz
    const auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    // The same law at the curve's value lowers.
    d["controller"]["behavioral"]["switchingFrequency"] = std::sqrt(1e6 * 3e5);
    CHECK_NOTHROW(emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx)));
}
