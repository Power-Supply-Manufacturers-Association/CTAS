// ABT #2705: real controller parts lowered from their datasheet record (shunt regulator, gate
// driver), typed refusals for parts without a realization, the quasiResonant scheme, and the
// oscillator curve. Records under tests/fixtures/ are exact copies of TAS/data/controllers.ndjson
// rows (TL431, LMV431, LM3478, TC4420, TPS40200). Where a test needs a field the catalogue does not state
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
#include <set>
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
// The solver voltage tolerance the lowerings take as their transition width (Kirchhoff's TAS decks state vntol = 1e-6 V;
// TEST INPUT here).
constexpr double kSolverVoltageTolerance = 1e-6;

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
// The law a catalogue part states.
json& control_law(json& doc) { return doc["controller"]["manufacturerInfo"]["datasheetInfo"]["controlLaw"]; }
const std::string kLawPath = "manufacturerInfo.datasheetInfo.controlLaw";
// The gate levels of a part whose record states none: circuit values, given in the context.
CTAS::CtasContext with_rails(CTAS::CtasContext c, double high, double low) {
    c.driveHigh = high;
    c.driveLow = low;
    return c;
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

TEST_CASE("a shunt record stating only a maximum Zka lowers with that bound (resolve_dimensional_values)",
          "[ctas][shunt]") {
    json d = fixture("tl431.json");
    electrical(d)["shuntReference"]["dynamicImpedance"] = json{{"maximum", 0.75}};   // test input (LM431A form)
    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U4");
    CHECK_THAT(emit(leaf), ContainsSubstring("BIka cathode anode I=min(max(0,(V(ref,anode)-(2.495))/(0.75)),"
                                             "max(0,(V(cathode,anode)-(0))/(0.75)))"));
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
    electrical(d)["shuntReference"]["dynamicImpedance"] = json{{"nominal", 0.0}};   // test input
    const auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U4"); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
}

// ── controllers without a model ───────────────────────────────────────────────────────────────

TEST_CASE("LM3478 (pwmController, no control law) refuses with MissingBehavioralModel",
          "[ctas][abt2705]") {
    const json lm = fixture("lm3478.json");
    const auto e = typed_error([&] { CTAS::ctas_to_cias(lm, ds_fid(), "U1"); });
    CHECK(e.reason() == CtasConversionReason::MissingBehavioralModel);
    CHECK(e.missing() == std::vector<std::string>{"manufacturerInfo.datasheetInfo.controlLaw"});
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
CTAS::CtasContext solver() { CTAS::CtasContext c; c.solverVoltageTolerance = kSolverVoltageTolerance; return c; }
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
    const json leaf = CTAS::ctas_to_cias(qr_doc(), ds_fid(), "U5", solver());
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
    // The reset comparator is continuous (ABT #2730): 0 -> 1 across the solver's voltage tolerance, centred on the trip.
    CHECK_THAT(net, ContainsSubstring("BCmpR reset 0 V=min(1,max(0,V(sense,errP)/(1e-06)+0.5))"));
    CHECK_THAT(net, ContainsSubstring("BLatch gate 0 V=(0)+((12)-(0))*V(Latch__q)"));
}

TEST_CASE("quasiResonant: duty clamp without a clock refuses; missing fields throw",
          "[ctas][abt2705][qr]") {
    CHECK(typed_error([&] {
              CTAS::ctas_to_cias(qr_doc({{"maximumDutyCycle", 0.6}}), ds_fid(), "U5", solver());
          }).reason() == CtasConversionReason::Unsupported);
    for (const char* key : {"currentSenseGain", "maximumFrequency", "valleyDetectThreshold",
                            "driveHigh", "driveLow"}) {
        json d = qr_doc();
        d["controller"]["behavioral"].erase(key);
        CHECK_THROWS_WITH(CTAS::ctas_to_cias(d, ds_fid(), "U5", solver()), ContainsSubstring(key));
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

// ── part form: design values from the circuit (CTAS c633e52, ABT #2730) ──────────────────────────
//
// A catalogue part's current-mode law carries controlLaw.currentSense {pin, internalGain} instead of
// switchingFrequency / currentSenseGain. The clock is the oscillator read at the circuit's R_T; the sense
// gain on the CS pin voltage is internalGain, and R_i = internalGain x R_shunt needs the circuit's shunt.

namespace {
// LM3478's own ramp, SNVS085Y: 92 mV typ per period (p.5), and K = 40 uA typ out of ISEN (p.14, Eq 5).
const json kLm3478Slope = {{"source", "internal"},
                           {"ramp", {{"kind", "perCycle"}, {"amplitude", 0.092}, {"pinCurrentAmplitude", 40e-6}}}};
// LM3478's COMP law. NOT from the sheet, which prints neither value: from TI's own unencrypted model SNVMAW9,
// LM3478_TRANS.lib line 111, comparator = 1.08 V(COMP) - 1.48 - ramp against the sense x 1, i.e. gain 1.08 and zero current at
// V(COMP) = 1.48 / 1.08 V.
const json kLm3478ControlInput = {{"pin", "COMP"}, {"offset", {{"nominal", 1.48 / 1.08}}}, {"gain", {{"nominal", 1.08}}}};
// LM3478 record + the R_T test curve above + a part-form block. TEST INPUTS: internalGain 1 (LM3478
// compares ISEN directly with its threshold); the drive rails 5 / 0 V come from circuit().
json lm3478_part_form(const std::string& scheme = "peakCurrentMode") {
    json d = lm3478_with_test_oscillator();
    control_law(d) = {{"controlScheme", scheme}, {"currentSense", {{"pin", "ISEN"}, {"internalGain", 1.0}}}};
    electrical(d)["slopeCompensation"] = kLm3478Slope;
    electrical(d)["controlInput"] = kLm3478ControlInput;
    if (scheme == "quasiResonant") {
        control_law(d)["maximumFrequency"] = 130e3;
        control_law(d)["valleyDetectThreshold"] = 0.1;
    }
    return d;
}
CTAS::CtasContext circuit(double rt, std::optional<double> rs) {
    CTAS::CtasContext c;
    c.solverVoltageTolerance = kSolverVoltageTolerance;
    c.timingResistance = rt;
    c.currentSenseResistance = rs;
    return with_rails(c, 5.0, 0.0);
}
}  // namespace

TEST_CASE("part-form peakCurrentMode: clock from the oscillator at R_T, internalGain on the CS pin voltage",
          "[ctas][abt2730][partform]") {
    json d = lm3478_part_form();
    control_law(d)["currentSense"]["internalGain"] = 3.0;   // a UC3842-style divider (test input)
    const auto ctx = circuit(40e3, 0.05);
    CHECK_THAT(*CTAS::lowered_switching_frequency(d, ctx), WithinRel(300e3, 1e-12));
    CHECK_THAT(*CTAS::current_sense_gain(d, ctx), WithinRel(0.15, 1e-12));   // 3 x 50 mohm
    const std::string net = emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx));
    CHECK_THAT(net, ContainsSubstring("VClk clk 0 PULSE(0 1 0 3.3333333333333346e-09 3.3333333333333346e-09 1.6666666666666673e-07 3.3333333333333346e-06)"));  // full-precision PULSE times since CIAS f9b4346
    // Gain 3, then the printed ramp, referred to COMP: offset 1.48 / 1.08 = 1.37037037 V (10 digits) plus the sum / 1.08.
    CHECK_THAT(net, ContainsSubstring("BSense sense errM V=(1.37037037)+((3)*V(isenseP,isenseM)+V(slopeP,0))/(1.08)\n"));
}

TEST_CASE("part form: no shunt from the circuit is MissingCircuitValue; a 0 ohm shunt is InvalidCircuitValue",
          "[ctas][abt2730][partform]") {
    const json d = lm3478_part_form();
    auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", circuit(40e3, std::nullopt)); });
    CHECK(e.reason() == CtasConversionReason::MissingCircuitValue);
    CHECK(e.missing() == std::vector<std::string>{"context.currentSenseResistance"});
    e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", circuit(40e3, 0.0)); });
    CHECK(e.reason() == CtasConversionReason::InvalidCircuitValue);
}

TEST_CASE("part form: a design value next to currentSense is DesignValueOnPart",
          "[ctas][abt2730][partform]") {
    for (const char* key : {"switchingFrequency", "currentSenseGain"}) {
        json d = lm3478_part_form();
        control_law(d)[key] = 300e3;
        const auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", circuit(40e3, 0.05)); });
        CHECK(e.reason() == CtasConversionReason::DesignValueOnPart);
        CHECK(e.missing() == std::vector<std::string>{kLawPath + "." + key});
    }
}

TEST_CASE("part form: the clock needs the part's oscillator (absent / variable / out of curve refuse, fixed reads)",
          "[ctas][abt2730][partform]") {
    json d = lm3478_part_form();
    electrical(d).erase("oscillator");
    auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", circuit(40e3, 0.05)); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == std::vector<std::string>{"manufacturerInfo.datasheetInfo.electrical.oscillator"});
    electrical(d)["oscillator"] = {{"programming", "variable"}};
    CHECK(typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", circuit(40e3, 0.05)); }).reason() ==
          CtasConversionReason::Unsupported);
    electrical(d)["oscillator"] = {{"programming", "fixed"}, {"fixedFrequency", {{"nominal", 250e3}}}};  // test input
    CHECK_THAT(*CTAS::lowered_switching_frequency(d, circuit(40e3, 0.05)), WithinRel(250e3, 1e-12));
    // R_T beyond the curve: OutOfCurveRange, never extrapolated.
    CHECK(typed_error([&] { CTAS::ctas_to_cias(lm3478_part_form(), ds_fid(), "U1", circuit(150e3, 0.05)); })
              .reason() == CtasConversionReason::OutOfCurveRange);
}

TEST_CASE("part-form quasiResonant needs no clock; pfcAverageCurrentMode takes both from the circuit",
          "[ctas][abt2730][partform]") {
    json qr = lm3478_part_form("quasiResonant");
    electrical(qr).erase("oscillator");
    CTAS::CtasContext shuntOnly;
    shuntOnly.solverVoltageTolerance = kSolverVoltageTolerance;
    shuntOnly.currentSenseResistance = 0.2;
    shuntOnly = with_rails(shuntOnly, 5.0, 0.0);
    CHECK_FALSE(CTAS::lowered_switching_frequency(qr, shuntOnly).has_value());
    CHECK_THAT(emit(CTAS::ctas_to_cias(qr, ds_fid(), "U1", shuntOnly)),
               ContainsSubstring("ESense sense errM isenseP isenseM 1"));

    const json pfc = lm3478_part_form("pfcAverageCurrentMode");
    const std::string net = emit(CTAS::ctas_to_cias(pfc, ds_fid(), "U1", circuit(40e3, 0.05)));
    CHECK_THAT(net, ContainsSubstring("BErr ierr 0 V=V(iref,0)-(1)*V(isenseP,isenseM)"));
    CHECK_THAT(net, ContainsSubstring("VRamp ramp 0 PULSE(0 1 0 3.330000000000001e-06 3.3333333333333346e-09 0 3.3333333333333346e-06)"));  // full-precision PULSE times since CIAS f9b4346
}

TEST_CASE("part form on a controller that is not a part, or on another scheme, is Unsupported",
          "[ctas][abt2730][partform]") {
    // Without manufacturerInfo the law's home is `behavioral`, which states its own drive rails.
    json d = lm3478_part_form();
    d["controller"]["behavioral"] = control_law(d);
    d["controller"]["behavioral"]["driveHigh"] = 5.0;
    d["controller"]["behavioral"]["driveLow"] = 0.0;
    d["controller"].erase("manufacturerInfo");
    auto noRails = circuit(40e3, 0.05);
    noRails.driveHigh.reset();
    noRails.driveLow.reset();
    CHECK(typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", noRails); }).reason() ==
          CtasConversionReason::Unsupported);
    json v = lm3478_part_form("voltageModePWM");
    CHECK(typed_error([&] { CTAS::current_sense_gain(v, circuit(40e3, 0.05)); }).reason() ==
          CtasConversionReason::Unsupported);
}

// ── printed oscillator equation and the voltageModePWM part form (CTAS c9bf2fb, ABT #2730) ───────────────────
//
// TPS40200 (fixtures/tps40200.json, TAS 8c78d71) states f_SW = 1 / (0.105 R C), valid 35..500 kHz, and a
// voltage-mode ramp of VDD/10 (inputFeedForward). PMP7207 programs it with R = 68.1 kohm and C = 470 pF.

namespace {
CTAS::CtasContext rc(std::optional<double> r, std::optional<double> c) {
    CTAS::CtasContext x;
    x.solverVoltageTolerance = kSolverVoltageTolerance;
    x.timingResistance = r;
    x.timingCapacitance = c;
    return x;
}
json& oscillator(json& d) { return electrical(d)["oscillator"]; }
// rc() + TPS40200's drive rails, which its record does not state. TEST INPUTS: 0 / 10 V (not catalogue data).
CTAS::CtasContext rc_rails(std::optional<double> r, std::optional<double> c) { return with_rails(rc(r, c), 10.0, 0.0); }
}  // namespace

TEST_CASE("frequencyEquation inverseRC: TPS40200 at PMP7207's R and C; outside validRange is OutOfCurveRange",
          "[ctas][abt2730][equation]") {
    const json d = fixture("tps40200.json");
    CHECK_THAT(*CTAS::oscillator_frequency(d, rc(68.1e3, 470e-12)),
               WithinRel(1.0 / (0.105 * 68.1e3 * 470e-12), 1e-12));   // 297.6 kHz
    // 10 kohm x 470 pF -> 2.03 MHz, above the printed 500 kHz: never extrapolated.
    auto e = typed_error([&] { CTAS::oscillator_frequency(d, rc(10e3, 470e-12)); });
    CHECK(e.reason() == CtasConversionReason::OutOfCurveRange);
    CHECK(e.missing() == std::vector<std::string>{
                             "manufacturerInfo.datasheetInfo.electrical.oscillator.frequencyEquation.validRange"});
    // 1 Mohm x 470 pF -> 20 kHz, below 35 kHz.
    CHECK(typed_error([&] { CTAS::oscillator_frequency(d, rc(1e6, 470e-12)); }).reason() ==
          CtasConversionReason::OutOfCurveRange);
    // inverseRC needs both circuit values.
    e = typed_error([&] { CTAS::oscillator_frequency(d, rc(68.1e3, std::nullopt)); });
    CHECK(e.reason() == CtasConversionReason::MissingCircuitValue);
    CHECK(e.missing() == std::vector<std::string>{"context.timingCapacitance"});
    e = typed_error([&] { CTAS::oscillator_frequency(d, rc(std::nullopt, 470e-12)); });
    CHECK(e.reason() == CtasConversionReason::MissingCircuitValue);
    CHECK(e.missing() == std::vector<std::string>{"context.timingResistance"});
}

TEST_CASE("frequencyEquation inverseR / inverseC / powerR, and a form that does not match the programming",
          "[ctas][abt2730][equation]") {
    // TEST INPUTS on the LM3478 record: printed-law shapes with round constants.
    json d = lm3478_with_test_oscillator();
    oscillator(d).erase("frequencyCurve");
    oscillator(d)["frequencyEquation"] = {{"form", "inverseR"}, {"k", 1.2e10}, {"validRange", {{"minimum", 1e5}, {"maximum", 1e6}}}};
    CHECK_THAT(*CTAS::oscillator_frequency(d, rc(40e3, std::nullopt)), WithinRel(300e3, 1e-12));
    oscillator(d)["frequencyEquation"] = {{"form", "powerR"}, {"k", 1.2e10}, {"n", 1.0}, {"validRange", {{"minimum", 1e5}, {"maximum", 1e6}}}};
    CHECK_THAT(*CTAS::oscillator_frequency(d, rc(40e3, std::nullopt)), WithinRel(300e3, 1e-12));
    oscillator(d)["frequencyEquation"]["n"] = 1.1;
    CHECK_THAT(*CTAS::oscillator_frequency(d, rc(40e3, std::nullopt)), WithinRel(1.2e10 * std::pow(40e3, -1.1), 1e-12));
    oscillator(d)["frequencyEquation"]["n"] = 1.0;
    oscillator(d)["programming"] = "capacitor";
    oscillator(d)["frequencyEquation"] = {{"form", "inverseC"}, {"k", 3e-5}, {"validRange", {{"minimum", 1e5}, {"maximum", 1e6}}}};
    CHECK_THAT(*CTAS::oscillator_frequency(d, rc(std::nullopt, 100e-12)), WithinRel(300e3, 1e-12));
    // inverseC on a resistor-programmed part: the record contradicts itself.
    oscillator(d)["programming"] = "resistor";
    const auto e = typed_error([&] { CTAS::oscillator_frequency(d, rc(40e3, 100e-12)); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
}

// TPS40210 (examples/tps40210-current-mode-boost.json, SLUS772G). Eq.14 p.16 in its PRINTED units, as the independent
// reference: R_T [kohm] for f [kHz] and C_T [pF].
namespace {
json tps40210() {
    std::ifstream f(std::string(CTAS_TEST_FIXTURES) + "/../../examples/tps40210-current-mode-boost.json");
    REQUIRE(f.good());
    return json::parse(f);
}
double slus772g_eq14_kohm(double f, double c) {
    return 1.0 / (5.8e-8 * f * c + 8e-10 * f * f + 1.4e-7 * f - 1.5e-4 + 1.7e-6 * c - 4e-9 * c * c);
}
const std::string kEqPath = "manufacturerInfo.datasheetInfo.electrical.oscillator.frequencyEquation";
}  // namespace

TEST_CASE("frequencyEquation polynomialRC: TPS40210 eq.14 solved for f at the circuit's R and C",
          "[ctas][abt3049][equation][polynomialRC]") {
    const json d = tps40210();
    // Round trip through the printed equation over the sheet's C_T and f_SW.
    for (double c : {47.0, 68.0, 100.0, 220.0, 330.0, 470.0})
        for (double f : {40.0, 130.0, 300.0, 600.0, 990.0}) {
            INFO("C_T " << c << " pF, f " << f << " kHz");
            CHECK_THAT(*CTAS::oscillator_frequency(d, rc(slus772g_eq14_kohm(f, c) * 1e3, c * 1e-12)), WithinRel(f * 1e3, 1e-9));
        }
    // 8.2.1.2.12 p.31: 600 kHz, 100 pF, 261 kohm selected.
    CHECK_THAT(*CTAS::oscillator_frequency(d, rc(261e3, 100e-12)), WithinRel(600e3, 1e-3));
    // Electrical Characteristics p.5: 182 kohm and 330 pF, 260 / 300 / 340 kHz.
    const double ec = *CTAS::oscillator_frequency(d, rc(182e3, 330e-12));
    CHECK(ec > 260e3);
    CHECK(ec < 340e3);
    CHECK_THAT(*CTAS::lowered_switching_frequency(d, rc(261e3, 100e-12)), WithinRel(600e3, 1e-3));

    auto e = typed_error([&] { CTAS::oscillator_frequency(d, rc(261e3, std::nullopt)); });
    CHECK(e.reason() == CtasConversionReason::MissingCircuitValue);
    CHECK(e.missing() == std::vector<std::string>{"context.timingCapacitance"});
    // 10 kohm x 100 pF: 8.5 MHz, above the printed 1 MHz. 10 Mohm x 470 pF: 12 kHz, below 35 kHz.
    for (const auto& x : {rc(10e3, 100e-12), rc(10e6, 470e-12)}) {
        e = typed_error([&] { CTAS::oscillator_frequency(d, x); });
        CHECK(e.reason() == CtasConversionReason::OutOfCurveRange);
        CHECK(e.missing() == std::vector<std::string>{kEqPath + ".validRange"});
    }
    // 1 Gohm x 200 pF: the C_T terms alone (3e-8 S) exceed 1/R_T, so no f > 0 solves the equation.
    e = typed_error([&] { CTAS::oscillator_frequency(d, rc(1e9, 200e-12)); });
    CHECK(e.reason() == CtasConversionReason::NoFrequencySolution);
    CHECK(e.missing() == std::vector<std::string>{kEqPath, "context.timingResistance", "context.timingCapacitance"});
}

TEST_CASE("frequencyEquation polynomialRC: none, one or several solutions in the valid range",
          "[ctas][abt3049][equation][polynomialRC]") {
    // TEST INPUT (not catalogue data): at R_T = 100 kohm, 1e-18 (f - 200 kHz)(f - 500 kHz) = 0.
    json d = tps40210();
    json& eq = oscillator(d)["frequencyEquation"];
    eq = {{"form", "polynomialRC"}, {"kFC", 0.0}, {"kF2", 1e-18}, {"kF", -7e-13}, {"k0", 1e-5 + 1e-7}, {"kC", 0.0}, {"kC2", 0.0},
          {"validRange", {{"minimum", 1e5}, {"maximum", 1e6}}}};
    const auto x = rc(100e3, 100e-12);
    auto e = typed_error([&] { CTAS::oscillator_frequency(d, x); });
    CHECK(e.reason() == CtasConversionReason::AmbiguousFrequencySolution);
    CHECK(e.missing() == std::vector<std::string>{kEqPath});
    eq["validRange"] = {{"maximum", 3e5}};
    CHECK_THAT(*CTAS::oscillator_frequency(d, x), WithinRel(200e3, 1e-6));
    eq["validRange"] = {{"minimum", 3e5}};
    CHECK_THAT(*CTAS::oscillator_frequency(d, x), WithinRel(500e3, 1e-6));
    eq["validRange"] = {{"minimum", 2.5e5}, {"maximum", 4e5}};
    CHECK(typed_error([&] { CTAS::oscillator_frequency(d, x); }).reason() == CtasConversionReason::OutOfCurveRange);
    eq["k0"] = 1e-5 + 2e-7;   // discriminant < 0
    CHECK(typed_error([&] { CTAS::oscillator_frequency(d, x); }).reason() == CtasConversionReason::NoFrequencySolution);
    // No f^2 term: 1/R = kF f.
    eq["kF2"] = 0.0;
    eq["kF"] = 1e-11;
    eq["k0"] = 0.0;
    eq["validRange"] = {{"maximum", 2e6}};
    CHECK_THAT(*CTAS::oscillator_frequency(d, x), WithinRel(1e6, 1e-12));
    // No term in f at all: the record states no frequency law.
    eq["kF"] = 0.0;
    CHECK(typed_error([&] { CTAS::oscillator_frequency(d, x); }).reason() == CtasConversionReason::InvalidDatasheetValue);
    eq.erase("kC2");
    e = typed_error([&] { CTAS::oscillator_frequency(d, x); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == std::vector<std::string>{kEqPath + ".kC2"});
    // The form needs both R_T and C_T: a resistor-programmed record contradicts itself.
    oscillator(d)["programming"] = "resistor";
    CHECK(typed_error([&] { CTAS::oscillator_frequency(d, x); }).reason() == CtasConversionReason::InvalidDatasheetValue);
}

// electrical.oscillator.frequencyAccuracy (CTAS controller.json, ABT #3049 ruling 50): a frequency outside validRange is
// taken only when its gap to the violated limit is smaller than the printed relative tolerance times that limit.
namespace {
using CTAS::FrequencyRangeStatus;
const std::string kAccPath = "manufacturerInfo.datasheetInfo.electrical.oscillator.frequencyAccuracy";
// LM3481 SNVS346I: Eq.16 f = 2.2e10 / (RFA + 5740), range 100 kHz to 1 MHz, EC table p.5 406 / 475 / 550 kHz at
// RFA = 40 kohm. Held on the LM3478 part form, which has the same scheme, with LM3481's own ramp: 90 mV typ (p.6),
// K = 40 uA typ out of ISEN (p.13, Eq 14).
json lm3481_oscillator() {
    json d = lm3478_part_form();
    electrical(d)["slopeCompensation"]["ramp"]["amplitude"] = 0.090;
    oscillator(d) = {{"programming", "resistor"}, {"programmingPin", "FA/SD"},
                     {"frequencyEquation", {{"form", "inverseROffset"}, {"k", 2.2e10}, {"r0", 5740.0},
                                            {"validRange", {{"minimum", 100e3}, {"maximum", 1e6}}}}},
                     {"frequencyAccuracy", {{"frequency", {{"minimum", 406e3}, {"nominal", 475e3}, {"maximum", 550e3}}},
                                            {"conditions", {{"timingResistance", 40e3}}}}}};
    return d;
}
// R_FA that Eq.16 turns into f.
double rfa(double f) { return 2.2e10 / f - 5740.0; }
}  // namespace

TEST_CASE("frequencyAccuracy: PMP20183's LM3481 at 215 kohm, 99.7 kHz, is taken and labelled outside the recommended range",
          "[ctas][abt3049][frequencyAccuracy]") {
    const json d = lm3481_oscillator();
    const auto x = rc(215e3, std::nullopt);
    const auto c = CTAS::oscillator_clock(d, x);
    REQUIRE(c);
    CHECK_THAT(c->frequency, WithinRel(2.2e10 / 220740.0, 1e-12));   // 99.66 kHz: the computed value, not the limit
    REQUIRE(c->rangeStatus);
    CHECK(*c->rangeStatus == FrequencyRangeStatus::OutsideRecommendedRange);
    CHECK(*CTAS::oscillator_frequency(d, x) == c->frequency);
    auto part = circuit(215e3, 0.05);
    const auto l = CTAS::lowered_clock(d, part);
    REQUIRE(l);
    CHECK(l->frequency == c->frequency);
    CHECK(*l->rangeStatus == FrequencyRangeStatus::OutsideRecommendedRange);
    CHECK(*CTAS::lowered_switching_frequency(d, part) == c->frequency);
    CHECK_THAT(emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", part)), ContainsSubstring(" 1.0033636363636364e-05)"));   // the leaf's period; full-precision PULSE times since CIAS f9b4346
}

TEST_CASE("frequencyAccuracy: each side uses its own printed bound; the gap must be smaller than tolerance x limit",
          "[ctas][abt3049][frequencyAccuracy]") {
    const json d = lm3481_oscillator();
    auto status = [&](double f) { return *CTAS::oscillator_clock(d, rc(rfa(f), std::nullopt))->rangeStatus; };
    auto refused = [&](double f) {
        const auto e = typed_error([&] { CTAS::oscillator_clock(d, rc(rfa(f), std::nullopt)); });
        CHECK(e.missing() == std::vector<std::string>{kEqPath + ".validRange"});
        return e.reason() == CtasConversionReason::OutOfCurveRange;
    };
    // Within: both ends and the middle.
    CHECK(status(100.001e3) == FrequencyRangeStatus::Within);
    CHECK(status(475e3) == FrequencyRangeStatus::Within);
    CHECK(status(999.99e3) == FrequencyRangeStatus::Within);
    // Below: (475 - 406) / 475 = 14.526 % of 100 kHz -> down to 85.474 kHz.
    CHECK(status(85.48e3) == FrequencyRangeStatus::OutsideRecommendedRange);
    CHECK(refused(85.47e3));
    // Above: (550 - 475) / 475 = 15.789 % of 1 MHz -> up to 1157.89 kHz (the lower side's 14.5 % would stop at 1145).
    CHECK(status(1157.8e3) == FrequencyRangeStatus::OutsideRecommendedRange);
    CHECK(refused(1158e3));
}

TEST_CASE("frequencyAccuracy: not stated, or the needed bound not printed, refuses as before", "[ctas][abt3049][frequencyAccuracy]") {
    json d = lm3481_oscillator();
    const auto below = rc(215e3, std::nullopt), above = rc(rfa(1.05e6), std::nullopt);
    auto reason = [&](const CTAS::CtasContext& x) { return typed_error([&] { CTAS::oscillator_clock(d, x); }).reason(); };
    auto& acc = oscillator(d)["frequencyAccuracy"];
    acc["frequency"] = {{"nominal", 475e3}, {"maximum", 550e3}};                     // no printed minimum
    CHECK(reason(below) == CtasConversionReason::OutOfCurveRange);
    CHECK(*CTAS::oscillator_clock(d, above)->rangeStatus == FrequencyRangeStatus::OutsideRecommendedRange);
    acc["frequency"] = {{"nominal", 475e3}, {"minimum", 406e3}};                     // no printed maximum
    CHECK(reason(above) == CtasConversionReason::OutOfCurveRange);
    CHECK(*CTAS::oscillator_clock(d, below)->rangeStatus == FrequencyRangeStatus::OutsideRecommendedRange);
    acc["frequency"] = {{"minimum", 406e3}, {"maximum", 550e3}};                     // no printed typical: never the midpoint
    CHECK(reason(below) == CtasConversionReason::OutOfCurveRange);
    CHECK(reason(above) == CtasConversionReason::OutOfCurveRange);
    acc["frequency"] = {{"minimum", 480e3}, {"nominal", 475e3}, {"maximum", 470e3}};   // a row that contradicts itself
    auto e = typed_error([&] { CTAS::oscillator_clock(d, below); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == std::vector<std::string>{kAccPath + ".frequency"});
    CHECK(reason(above) == CtasConversionReason::InvalidDatasheetValue);
    acc = {{"conditions", {{"timingResistance", 40e3}}}};
    CHECK(reason(below) == CtasConversionReason::MissingDatasheetField);
    acc = {{"frequency", {{"minimum", 406e3}, {"nominal", 475e3}}}, {"conditions", json::object()}};
    CHECK(reason(below) == CtasConversionReason::MissingDatasheetField);
    oscillator(d).erase("frequencyAccuracy");
    CHECK(reason(below) == CtasConversionReason::OutOfCurveRange);
    CHECK(reason(above) == CtasConversionReason::OutOfCurveRange);
    CHECK(*CTAS::oscillator_clock(d, rc(40e3, std::nullopt))->rangeStatus == FrequencyRangeStatus::Within);
}

TEST_CASE("frequencyAccuracy with several solutions: one in the range comes first, a near one is taken, two are ambiguous",
          "[ctas][abt3049][frequencyAccuracy][polynomialRC]") {
    // TEST INPUT (not catalogue data): at R_T = 100 kohm, 1e-18 (f - 200 kHz)(f - 500 kHz) = 0; +-10 %.
    json d = tps40210();
    json& eq = oscillator(d)["frequencyEquation"];
    eq = {{"form", "polynomialRC"}, {"kFC", 0.0}, {"kF2", 1e-18}, {"kF", -7e-13}, {"k0", 1e-5 + 1e-7}, {"kC", 0.0}, {"kC2", 0.0},
          {"validRange", {{"minimum", 1e5}, {"maximum", 1e6}}}};
    oscillator(d)["frequencyAccuracy"] = {{"frequency", {{"minimum", 270e3}, {"nominal", 300e3}, {"maximum", 330e3}}},
                                          {"conditions", {{"timingResistance", 182e3}, {"timingCapacitance", 330e-12}}}};
    const auto x = rc(100e3, 100e-12);
    auto is = [&](double f, FrequencyRangeStatus s) {
        const auto c = CTAS::oscillator_clock(d, x);
        REQUIRE(c);
        CHECK_THAT(c->frequency, WithinRel(f, 1e-6));
        CHECK(*c->rangeStatus == s);
    };
    auto reason = [&] { return typed_error([&] { CTAS::oscillator_clock(d, x); }).reason(); };
    CHECK(reason() == CtasConversionReason::AmbiguousFrequencySolution);        // both inside
    eq["validRange"] = {{"minimum", 210e3}, {"maximum", 600e3}};                // 200 kHz is near, 500 kHz is inside
    is(500e3, FrequencyRangeStatus::Within);
    eq["validRange"] = {{"minimum", 100e3}, {"maximum", 480e3}};                // 500 kHz is near, 200 kHz is inside
    is(200e3, FrequencyRangeStatus::Within);
    eq["validRange"] = {{"minimum", 210e3}, {"maximum", 400e3}};                // only 200 kHz is near
    is(200e3, FrequencyRangeStatus::OutsideRecommendedRange);
    eq["validRange"] = {{"minimum", 250e3}, {"maximum", 480e3}};                // only 500 kHz is near
    is(500e3, FrequencyRangeStatus::OutsideRecommendedRange);
    eq["validRange"] = {{"minimum", 210e3}, {"maximum", 480e3}};                // both are near
    CHECK(reason() == CtasConversionReason::AmbiguousFrequencySolution);
    eq["validRange"] = {{"minimum", 250e3}, {"maximum", 400e3}};                // neither
    CHECK(reason() == CtasConversionReason::OutOfCurveRange);
}

TEST_CASE("range status: Within for a curve, unset for a clock not computed from R_T / C_T; a curve is never extrapolated",
          "[ctas][abt3049][frequencyAccuracy]") {
    json d = lm3478_part_form();   // test curve 10k..100k ohm
    CHECK(*CTAS::oscillator_clock(d, rc(40e3, std::nullopt))->rangeStatus == FrequencyRangeStatus::Within);
    oscillator(d)["frequencyAccuracy"] = {{"frequency", {{"minimum", 200e3}, {"nominal", 300e3}, {"maximum", 400e3}}},
                                          {"conditions", {{"timingResistance", 40e3}}}};   // test input
    CHECK(typed_error([&] { CTAS::oscillator_clock(d, rc(101e3, std::nullopt)); }).reason() ==
          CtasConversionReason::OutOfCurveRange);
    auto sync = rc(40e3, std::nullopt);
    sync.synchronizedFrequency = 230e3;
    CHECK(CTAS::oscillator_clock(d, sync)->frequency == 230e3);
    CHECK_FALSE(CTAS::oscillator_clock(d, sync)->rangeStatus);
    oscillator(d) = {{"programming", "fixed"}, {"fixedFrequency", {{"nominal", 100e3}}}};
    CHECK_FALSE(CTAS::oscillator_clock(d, rc(40e3, std::nullopt))->rangeStatus);
}

TEST_CASE("a record with a curve and an equation reads the curve inside its range and the equation outside it",
          "[ctas][abt2730][equation]") {
    json d = lm3478_with_test_oscillator();   // test curve 10k..100k ohm
    oscillator(d)["frequencyEquation"] = {{"form", "inverseR"}, {"k", 1e10}, {"validRange", {{"minimum", 5e4}, {"maximum", 2e6}}}};
    CHECK_THAT(*CTAS::oscillator_frequency(d, rc(40e3, std::nullopt)), WithinRel(300e3, 1e-12));   // the curve
    CHECK_THAT(*CTAS::oscillator_frequency(d, rc(150e3, std::nullopt)), WithinRel(1e10 / 150e3, 1e-12));   // equation
    // Outside both: OutOfCurveRange from the equation's validRange.
    CHECK(typed_error([&] { CTAS::oscillator_frequency(d, rc(1e6, std::nullopt)); }).reason() ==
          CtasConversionReason::OutOfCurveRange);
}

TEST_CASE("voltageModePWM part form, inputFeedForward: clock from the equation, ramp = 0.1 x V(rampInP, rampInM)",
          "[ctas][abt2730][vmpart]") {
    const json d = fixture("tps40200.json");
    CHECK(CTAS::uses_part_form(d));
    CHECK_FALSE(CTAS::uses_current_sense(d));
    const auto ramp = CTAS::ramp_setting(d);
    REQUIRE(ramp);
    CHECK(ramp->kind == CTAS::RampSetting::Kind::InputFeedForward);
    CHECK(ramp->inputPin == "VDD");
    CHECK_THAT(*CTAS::lowered_switching_frequency(d, rc_rails(68.1e3, 470e-12)), WithinRel(1.0 / (0.105 * 68.1e3 * 470e-12), 1e-12));
    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U1", rc_rails(68.1e3, 470e-12));
    std::vector<std::string> ports;
    for (const auto& p : leaf.at("ports")) ports.push_back(p.at("name").get<std::string>());
    CHECK(ports == std::vector<std::string>{"errP", "errM", "gate", "rampInP", "rampInM"});
    const std::string net = emit(leaf);
    CHECK_THAT(net, ContainsSubstring("BRamp ramp errM V=(0.1)*V(rampInP,rampInM)*V(saw,0)"));
    CHECK_THAT(net, ContainsSubstring("VSaw saw 0 PULSE(0 1 0 3.3573742650000004e-06 3.360735e-09 0 3.360735e-06)"));  // full-precision PULSE times since CIAS f9b4346
    // The printed duty clamp tracks the input like the ramp.
    json c = d;
    control_law(c)["maximumDutyCycle"] = 0.9;   // test input
    CHECK_THAT(emit(CTAS::ctas_to_cias(c, ds_fid(), "U1", rc_rails(68.1e3, 470e-12))),
               ContainsSubstring("min(V(errP,errM),(0.09)*V(rampInP,rampInM))"));
}

TEST_CASE("voltageModePWM part form: the catalogue record without drive rails is MissingBehavioralField; a fixed ramp; "
          "design values on a part; a part-less ramp",
          "[ctas][abt2730][vmpart]") {
    // The record as catalogued and no rails from the circuit: a typed refusal naming the value.
    auto e = typed_error([&] { CTAS::ctas_to_cias(fixture("tps40200.json"), ds_fid(), "U1", rc(68.1e3, 470e-12)); });
    CHECK(e.reason() == CtasConversionReason::MissingBehavioralField);
    CHECK(e.missing() == std::vector<std::string>{"context.driveHigh"});
    // fixed ramp: the printed amplitude on a sawtooth, no input ports.
    json f = fixture("tps40200.json");
    control_law(f)["ramp"] = {{"kind", "fixed"}, {"amplitude", 1.8}};   // test input
    const json leaf = CTAS::ctas_to_cias(f, ds_fid(), "U1", rc_rails(68.1e3, 470e-12));
    CHECK(leaf.at("ports").size() == 3);
    CHECK_THAT(emit(leaf), ContainsSubstring("VRamp ramp errM PULSE(0 1.8 0 3.3573742650000004e-06 3.360735e-09 0 3.360735e-06)"));  // full-precision PULSE times since CIAS f9b4346
    for (const char* key : {"switchingFrequency", "rampAmplitude"}) {
        json d = fixture("tps40200.json");
        control_law(d)[key] = 1.0;
        e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", rc_rails(68.1e3, 470e-12)); });
        CHECK(e.reason() == CtasConversionReason::DesignValueOnPart);
        CHECK(e.missing() == std::vector<std::string>{kLawPath + "." + key});
    }
    json seed = fixture("tps40200.json");   // without manufacturerInfo the law's home is `behavioral`, rails included
    seed["controller"]["behavioral"] = control_law(seed);
    seed["controller"]["behavioral"]["driveHigh"] = 10.0;
    seed["controller"]["behavioral"]["driveLow"] = 0.0;
    seed["controller"].erase("manufacturerInfo");
    CHECK(typed_error([&] { CTAS::ctas_to_cias(seed, ds_fid(), "U1", rc(68.1e3, 470e-12)); }).reason() ==
          CtasConversionReason::Unsupported);
}

TEST_CASE("a behavioural block missing a field its lowering needs is MissingBehavioralField naming it",
          "[ctas][abt2730][vmpart]") {
    const json d = {{"controller", {{"behavioral", {{"controlScheme", "voltageModePWM"}, {"switchingFrequency", 1e5},
                                                     {"driveHigh", 10.0}, {"driveLow", 0.0}}}}}};
    const auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1"); });
    CHECK(e.reason() == CtasConversionReason::MissingBehavioralField);
    CHECK(e.missing() == std::vector<std::string>{"behavioral.rampAmplitude"});
}

// ── internal error amplifier (ABT #2730, Alf 2026-12-02) ─────────────────────────────────────────────
//
// TPS40200 record (tests/fixtures/tps40200.json = TAS row): errorAmplifier type voltage, 80 dB, 3 MHz, 250 uA
// source / 2.5 mA sink, referenceVoltage nominal 0.696 V. Drive rails are test inputs (rc_rails).

namespace {
CTAS::CtasContext with_amp(CTAS::CtasContext c) { c.internalErrorAmplifier = true; return c; }
}  // namespace

TEST_CASE("error amplifier: TPS40200's record gives a 10,000 V/V single pole at 300 Hz, 0.696 V, 250 uA / 2.5 mA",
          "[ctas][abt2730][erroramp]") {
    const json d = fixture("tps40200.json");
    const CTAS::ErrorAmplifierModel m = CTAS::error_amplifier(d);
    CHECK_THAT(m.openLoopGain, WithinRel(1e4, 1e-12));      // 80 dB = 10^(80/20)
    CHECK_THAT(m.gainBandwidth, WithinRel(3e6, 1e-12));
    CHECK_THAT(m.dominantPole, WithinRel(300.0, 1e-12));    // 3 MHz / 10,000
    CHECK_THAT(m.sourceCurrent.value(), WithinRel(250e-6, 1e-12));
    CHECK_THAT(m.sinkCurrent.value(), WithinRel(2.5e-3, 1e-12));
    CHECK_THAT(m.referenceVoltage, WithinRel(0.696, 1e-12));
    // Without the context flag the leaf keeps errP / errM (the design supplies the error).
    std::vector<std::string> ports;
    const json plain = CTAS::ctas_to_cias(d, ds_fid(), "U1", rc_rails(68.1e3, 470e-12));
    for (const auto& p : plain.at("ports")) ports.push_back(p.at("name").get<std::string>());
    CHECK(ports == std::vector<std::string>{"errP", "errM", "gate", "rampInP", "rampInM"});
    // With it: fb / comp / ampRef, and the amplifier in the netlist.
    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U1", with_amp(rc_rails(68.1e3, 470e-12)));
    ports.clear();
    for (const auto& p : leaf.at("ports")) ports.push_back(p.at("name").get<std::string>());
    CHECK(ports == std::vector<std::string>{"comp", "ampRef", "gate", "rampInP", "rampInM", "fb"});
    const std::string net = emit(leaf);
    INFO(net);
    // State node eaA: tau dV/dt = A0 (V_ref - V_fb) - V, tau = 1 / (2 pi 300 Hz), held by C = tau; no resistor or output
    // conductance the record does not state.
    CHECK_THAT(net, ContainsSubstring("I=(10000)*((0.696)-V(fb,ampRef))-V(eaA,ampRef)"));
    CHECK_THAT(net, ContainsSubstring("CEaPole eaA ampRef 0.000530516477"));   // the pole is a capacitor C = tau
    CHECK_THAT(net, ContainsSubstring("BEaOut comp ampRef V=V(eaA,ampRef)"));
    CHECK(net.find("REa") == std::string::npos);
    CHECK(net.find("ddt(") == std::string::npos);
    CHECK_FALSE(m.outputHigh);   // SLUS659G prints no COMP output levels: the state is not limited
    CHECK_FALSE(m.outputLow);
    // The modulator compares COMP (not a design error input) with the ramp.
    CHECK_THAT(net, ContainsSubstring("comp"));
    CHECK(net.find("errP") == std::string::npos);
}

TEST_CASE("error amplifier: each missing record field is MissingDatasheetField naming it; an unknown type is "
          "Unsupported; a part-less block cannot have one",
          "[ctas][abt2730][erroramp]") {
    const std::string ep = "manufacturerInfo.datasheetInfo.electrical.errorAmplifier";
    for (const char* k : {"type", "openLoopGain", "gainBandwidth"}) {
        json d = fixture("tps40200.json");
        electrical(d)["errorAmplifier"].erase(k);
        const auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", with_amp(rc_rails(68.1e3, 470e-12))); });
        CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
        CHECK(e.missing() == std::vector<std::string>{ep + "." + k});
    }
    // The output currents clamp the transconductance type only (Alf 2026-12-12): a voltage type is lowered without them.
    for (const char* k : {"outputSourceCurrent", "outputSinkCurrent"}) {
        json v = fixture("tps40200.json");
        const std::string before = emit(CTAS::ctas_to_cias(v, ds_fid(), "U1", with_amp(rc_rails(68.1e3, 470e-12))));
        electrical(v)["errorAmplifier"].erase(k);
        CHECK(emit(CTAS::ctas_to_cias(v, ds_fid(), "U1", with_amp(rc_rails(68.1e3, 470e-12)))) == before);
    }
    json d = fixture("tps40200.json");
    electrical(d).erase("errorAmplifier");
    auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", with_amp(rc_rails(68.1e3, 470e-12))); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == std::vector<std::string>{ep});
    d = fixture("tps40200.json");
    electrical(d).erase("referenceVoltage");
    e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", with_amp(rc_rails(68.1e3, 470e-12))); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == std::vector<std::string>{"manufacturerInfo.datasheetInfo.electrical.referenceVoltage"});
    // An unknown type is Unsupported.
    d = fixture("tps40200.json");
    electrical(d)["errorAmplifier"]["type"] = "currentFeedback";   // test input
    e = typed_error([&] { CTAS::error_amplifier(d); });
    CHECK(e.reason() == CtasConversionReason::Unsupported);
    CHECK(e.missing() == std::vector<std::string>{ep + ".type"});
    // A gain of 0 dB cannot be realised.
    d = fixture("tps40200.json");
    electrical(d)["errorAmplifier"]["openLoopGain"] = 0.0;
    CHECK(typed_error([&] { CTAS::error_amplifier(d); }).reason() == CtasConversionReason::InvalidDatasheetValue);
    // A part-less behavioural block has no internal amplifier.
    const json seed = {{"controller", {{"behavioral", {{"controlScheme", "voltageModePWM"}, {"switchingFrequency", 1e5},
                                                        {"rampAmplitude", 1.0}, {"driveHigh", 10.0}, {"driveLow", 0.0}}}}}};
    e = typed_error([&] { CTAS::ctas_to_cias(seed, ds_fid(), "U1", with_amp({})); });
    CHECK(e.reason() == CtasConversionReason::Unsupported);
    CHECK(e.missing() == std::vector<std::string>{"context.internalErrorAmplifier"});
}

namespace {
// LM3478 as its TAS row (475838b) states the amplifier and pins (the fixture copy predates them, so they are set here
// as the row states them) + the part-form peakCurrentMode law (TEST INPUT); the drive rails come from with_shunt().
json lm3478_row_amp() {
    json d = lm3478_with_test_oscillator();
    electrical(d)["errorAmplifier"] = {{"type", "transconductance"}, {"transconductance", 0.0008},
                                       {"outputSourceCurrent", 0.00011}, {"outputSinkCurrent", 0.00014}};
    electrical(d)["referenceVoltage"] = {{"minimum", 1.2416}, {"nominal", 1.26}, {"maximum", 1.2843}};
    control_law(d) = {{"controlScheme", "peakCurrentMode"}, {"currentSense", {{"pin", "ISEN"}, {"internalGain", 1.0}}}};
    electrical(d)["slopeCompensation"] = kLm3478Slope;
    electrical(d)["controlInput"] = kLm3478ControlInput;
    return d;
}
// + the row's pins[] and errorAmplifier.outputLevels (TAS 1afa4ea, SNVS085Y p.6: upper 1.8 / 2.2 / 2.4 V, lower
// 0.2 / 0.56 / 1.0 V, from AGND).
json lm3478_row_amp_levels() {
    json d = lm3478_row_amp();
    d["controller"]["manufacturerInfo"]["datasheetInfo"]["pins"] = json::array({
        {{"pin", "1"}, {"name", "ISEN"}, {"function", "currentSense"}}, {{"pin", "2"}, {"name", "COMP"}, {"function", "compensation"}},
        {{"pin", "3"}, {"name", "FB"}, {"function", "feedback"}}, {{"pin", "4"}, {"name", "AGND"}, {"function", "agnd"}},
        {{"pin", "5"}, {"name", "PGND"}, {"function", "pgnd"}}, {{"pin", "6"}, {"name", "DR"}, {"function", "gate"}},
        {{"pin", "7"}, {"name", "FA/SD"}, {"function", "frequencySet"}}, {{"pin", "8"}, {"name", "VIN"}, {"function", "vin"}}});
    electrical(d)["errorAmplifier"]["outputLevels"] = {
        {"high", {{"referencePin", "AGND"}, {"level", {{"minimum", 1.8}, {"nominal", 2.2}, {"maximum", 2.4}}}}},
        {"low", {{"referencePin", "AGND"}, {"level", {{"minimum", 0.2}, {"nominal", 0.56}, {"maximum", 1.0}}}}}};
    return d;
}
CTAS::CtasContext with_shunt(CTAS::CtasContext c) { c.currentSenseResistance = 0.1; return with_rails(c, 5.0, 0.0); }
}  // namespace

TEST_CASE("error amplifier: LM3478's transconductance amplifier is an ideal gm current source into COMP, clamped to the "
          "printed 110 uA source / 140 uA sink",
          "[ctas][abt2730][erroramp][gm]") {
    const json d = lm3478_row_amp();
    const CTAS::ErrorAmplifierModel m = CTAS::error_amplifier(d);
    CHECK(m.type == CTAS::ErrorAmplifierModel::Type::Transconductance);
    CHECK_THAT(m.transconductance, WithinRel(0.8e-3, 1e-12));
    CHECK_THAT(m.referenceVoltage, WithinRel(1.26, 1e-12));
    const std::string net = emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", with_amp(with_shunt(rc(40e3, std::nullopt)))));
    INFO(net);
    CHECK_THAT(net, ContainsSubstring("BEaGm ampRef comp I=min(0.00011,max(-0.00014,(0.0008)*((1.26)-V(fb,ampRef))))"));
    CHECK(net.find("eaA") == std::string::npos);
    for (const char* k : {"transconductance", "outputSourceCurrent", "outputSinkCurrent"}) {
        json x = lm3478_row_amp();
        electrical(x)["errorAmplifier"].erase(k);
        const auto e = typed_error([&] { CTAS::error_amplifier(x); });
        CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
        CHECK(e.missing() == std::vector<std::string>{std::string("manufacturerInfo.datasheetInfo.electrical.errorAmplifier.") + k});
    }
}

namespace { json tps40200_levels(); }   // below, with the gate-drive tests

TEST_CASE("error amplifier outputLevels: LM3478's gm source stops driving COMP outward at 2.2 V / 0.56 V above AGND; "
          "a voltage amplifier's state is limited to the window; bad levels are typed",
          "[ctas][abt2730][erroramp][gm][eaclamp]") {
    const std::string ol = "manufacturerInfo.datasheetInfo.electrical.errorAmplifier.outputLevels.";
    const json d = lm3478_row_amp_levels();
    const CTAS::ErrorAmplifierModel m = CTAS::error_amplifier(d);
    REQUIRE(m.outputHigh);
    REQUIRE(m.outputLow);
    CHECK(m.outputHigh->referencePin == "AGND");
    CHECK_THAT(m.outputHigh->level, WithinRel(2.2, 1e-12));   // nominal, through the resolver
    CHECK_THAT(m.outputLow->level, WithinRel(0.56, 1e-12));
    CHECK(m.pinPorts == std::vector<std::pair<std::string, std::string>>{{"AGND", "eaHighRef"}, {"AGND", "eaLowRef"}});
    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U1", with_amp(with_shunt(rc(40e3, std::nullopt))));
    std::vector<std::string> ports;
    for (const auto& p : leaf.at("ports")) ports.push_back(p.at("name").get<std::string>());
    CHECK(std::count(ports.begin(), ports.end(), "eaHighRef") == 1);
    CHECK(std::count(ports.begin(), ports.end(), "eaLowRef") == 1);
    std::string net = emit(leaf);
    INFO(net);
    // ABT #2730: continuous in V(COMP). The outward (source) current falls linearly to 0 over the last solver voltage
    // tolerance (1e-6 V, TEST INPUT) below 2.2 V, the outward (sink) current over the same width above 0.56 V; past a
    // level the output pulls back at I_limit / w (110 uA / 1 uV = 110 S above 2.2 V, 140 S below 0.56 V); the gm law's
    // inward current is never limited by a level.
    const std::string i0 = "min(0.00011,max(-0.00014,(0.0008)*((1.26)-V(fb,ampRef))))";
    CHECK_THAT(net, ContainsSubstring("I=(max(0," + i0 + ")*min(1,max(0,((V(eaHighRef,ampRef)+(2.2))-V(comp,ampRef))/"
                                      "(1e-06)))+min(0," + i0 + ")*min(1,max(0,(V(comp,ampRef)-(V(eaLowRef,ampRef)+"
                                      "(0.56)))/(1e-06)))-(110)*max(0,V(comp,ampRef)-(V(eaHighRef,ampRef)+(2.2)))+(140)*max(0,(V(eaLowRef,"
                                      "ampRef)+(0.56))-V(comp,ampRef)))"));
    // The width is the context's solver tolerance, required with printed levels.
    {
        CTAS::CtasContext c = with_amp(with_shunt(rc(40e3, std::nullopt)));
        c.solverVoltageTolerance.reset();
        // peakCurrentMode asks for it first (the comparator); a voltage-mode part with a gm amplifier would ask here.
        const auto e0 = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", c); });
        CHECK(e0.reason() == CtasConversionReason::MissingSimulationSetting);
        CHECK(e0.missing() == std::vector<std::string>{"context.solverVoltageTolerance"});
    }
    // A voltage amplifier (TPS40200 + TEST INPUT levels 0.5 / 3 V from GND): the pole state itself is limited, the outward
    // current to (level - V) / w with w the 1 uV solver tolerance (ABT #3560).
    json t = tps40200_levels();
    electrical(t)["errorAmplifier"]["outputLevels"] = {{"high", {{"referencePin", "GND"}, {"level", {{"nominal", 3.0}}}}},
                                                      {"low", {{"referencePin", "GND"}, {"level", {{"nominal", 0.5}}}}}};
    net = emit(CTAS::ctas_to_cias(t, ds_fid(), "U1", with_amp(rc(68.1e3, 470e-12))));
    INFO(net);
    CHECK_THAT(net, ContainsSubstring("I=max(((V(eaLowRef,ampRef)+(0.5))-V(eaA,ampRef))/(1e-06),min(((V(eaHighRef,ampRef)+(3))-"
                                      "V(eaA,ampRef))/(1e-06),(10000)*((0.696)-V(fb,ampRef))-V(eaA,ampRef)))"));
    // Typed refusals.
    json x = lm3478_row_amp_levels();
    electrical(x)["errorAmplifier"]["outputLevels"]["high"]["referencePin"] = "VREF";
    auto e = typed_error([&] { CTAS::error_amplifier(x); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == std::vector<std::string>{ol + "high.referencePin"});
    x = lm3478_row_amp_levels();
    electrical(x)["errorAmplifier"]["outputLevels"]["low"]["level"] = {{"nominal", 2.2}};
    e = typed_error([&] { CTAS::error_amplifier(x); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == std::vector<std::string>{ol + "high.level", ol + "low.level"});
    x = lm3478_row_amp_levels();
    electrical(x)["errorAmplifier"]["outputLevels"]["low"].erase("level");
    e = typed_error([&] { CTAS::error_amplifier(x); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == std::vector<std::string>{ol + "low.level"});
    x = lm3478_row_amp_levels();
    x["controller"]["manufacturerInfo"]["datasheetInfo"].erase("pins");
    e = typed_error([&] { CTAS::error_amplifier(x); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == std::vector<std::string>{"manufacturerInfo.datasheetInfo.pins"});
}

// ── error amplifier disable + bias regulator levels (ABT #3049) ────────────────────────────────
TEST_CASE("error amplifier disable: the printed pin and maximum; an unprinted maximum stays absent; a bad pin is typed",
          "[ctas][abt3049][erroramp][disable]") {
    const std::string dp = "manufacturerInfo.datasheetInfo.electrical.errorAmplifier.disable.";
    json d = lm3478_row_amp_levels();
    CHECK_FALSE(CTAS::error_amplifier_disable(d));   // not stated
    // TEST INPUT on the LM3478 row (it has no slave mode): LM25122-Q1's printed FB threshold, SNVSAF0B p.6.
    electrical(d)["errorAmplifier"]["disable"] = {{"pin", "FB"}, {"aboveVoltage", {{"nominal", 2.7}, {"maximum", 3.4}}}};
    const auto dis = CTAS::error_amplifier_disable(d);
    REQUIRE(dis);
    CHECK(dis->pin == "FB");
    REQUIRE(dis->offAbove);
    CHECK(*dis->offAbove == 3.4);
    // The block changes nothing of the amplifier's own model.
    CHECK(CTAS::error_amplifier(d).transconductance == CTAS::error_amplifier(lm3478_row_amp_levels()).transconductance);

    // No printed maximum: absent, neither the nominal nor a throw.
    json x = d;
    electrical(x)["errorAmplifier"]["disable"]["aboveVoltage"].erase("maximum");
    const auto noMax = CTAS::error_amplifier_disable(x);
    REQUIRE(noMax);
    CHECK_FALSE(noMax->offAbove);

    x = d;
    electrical(x)["errorAmplifier"]["disable"]["pin"] = "NOPE";
    auto e = typed_error([&] { CTAS::error_amplifier_disable(x); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == std::vector<std::string>{dp + "pin"});
    x = d;
    electrical(x)["errorAmplifier"]["disable"].erase("aboveVoltage");
    e = typed_error([&] { CTAS::error_amplifier_disable(x); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == std::vector<std::string>{dp + "aboveVoltage"});
    x = d;
    x["controller"]["manufacturerInfo"]["datasheetInfo"].erase("pins");
    e = typed_error([&] { CTAS::error_amplifier_disable(x); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == std::vector<std::string>{"manufacturerInfo.datasheetInfo.pins"});
}

TEST_CASE("bias regulator levels: only printed bounds are returned; a pin pins[] lacks is typed",
          "[ctas][abt3049][biasregulator]") {
    const std::string bp = "manufacturerInfo.datasheetInfo.electrical.biasRegulator.";
    json d = fixture("tps40200.json");
    CHECK_FALSE(CTAS::bias_regulator_levels(d));
    // TEST INPUT (round numbers): VCC regulated from VIN, no maximum stated.
    d["controller"]["manufacturerInfo"]["datasheetInfo"]["pins"] =
        json::array({{{"pin", "1"}, {"name", "VIN"}, {"function", "vin"}}, {{"pin", "2"}, {"name", "VCC"}, {"function", "vcc"}}});
    electrical(d)["biasRegulator"] = {{"outputPin", "VCC"}, {"inputPin", "VIN"}, {"dropoutResistance", 5.0},
                                      {"regulationVoltage", {{"minimum", 7.0}, {"nominal", 7.5}}}};
    const auto b = CTAS::bias_regulator_levels(d);
    REQUIRE(b);
    CHECK(b->outputPin == "VCC");
    CHECK(b->inputPin == "VIN");
    REQUIRE(b->minimum);
    CHECK(*b->minimum == 7.0);
    CHECK_FALSE(b->maximum);
    CHECK_FALSE(b->currentLimit);
    REQUIRE(b->dropoutResistance);
    CHECK(*b->dropoutResistance == 5.0);
    CHECK_FALSE(b->auxiliaryPin);
    json x = d;
    electrical(x)["biasRegulator"]["auxiliaryInput"] = {{"pin", "BIAS"}, {"switchoverVoltage", {{"nominal", 8.0}}}};
    auto e = typed_error([&] { CTAS::bias_regulator_levels(x); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == std::vector<std::string>{bp + "auxiliaryInput.pin"});
    x = d;
    electrical(x)["biasRegulator"].erase("inputPin");
    e = typed_error([&] { CTAS::bias_regulator_levels(x); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == std::vector<std::string>{bp + "inputPin"});
}

TEST_CASE("error amplifier outputLevels: a high level printed only as a minimum is not a limit; the part's own supply is",
          "[ctas][erroramp][eaclamp][ownsupply]") {
    // Alf 2026-12-14 (TI's LM5122 board PMP9431 needs 3.9 V on COMP; the sheet prints V_OH >= 3.4 V and no maximum).
    // TEST INPUTS on the LM3478 row: the high level as a minimum only, then the bias regulator that supplies the part.
    using LB = CTAS::ErrorAmplifierModel::LevelBasis;
    const std::string el = "manufacturerInfo.datasheetInfo.electrical.";
    json d = lm3478_row_amp_levels();
    electrical(d)["errorAmplifier"]["outputLevels"]["high"]["level"] = {{"minimum", 1.8}};
    auto e = typed_error([&] { CTAS::error_amplifier(d); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == std::vector<std::string>{el + "biasRegulator.regulationVoltage"});
    electrical(d)["biasRegulator"] = {{"regulationVoltage", {{"minimum", 6.9}, {"nominal", 7.6}, {"maximum", 8.3}}}};
    CTAS::ErrorAmplifierModel m = CTAS::error_amplifier(d);
    REQUIRE(m.outputHigh);
    CHECK(m.outputHigh->basis == LB::OwnSupply);
    CHECK(m.outputHigh->level == 7.6);
    CHECK(m.outputHigh->guaranteed == std::optional<double>(1.8));
    CHECK(m.outputHigh->referencePin == "AGND");
    CHECK(m.outputLow->basis == LB::Printed);                       // the low side is untouched
    // a supply below the guaranteed level cannot be
    electrical(d)["biasRegulator"]["regulationVoltage"] = {{"nominal", 1.5}};
    e = typed_error([&] { CTAS::error_amplifier(d); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    // at or below its reference pin (UCC28C45: VREF - 0.2 V min): the pin itself
    json below = d;                                                  // (no low level on the same pin, as on UCC28C45)
    electrical(below)["errorAmplifier"]["outputLevels"].erase("low");
    electrical(below)["errorAmplifier"]["outputLevels"]["high"]["level"] = {{"minimum", -0.2}};
    m = CTAS::error_amplifier(below);
    CHECK(m.outputHigh->basis == LB::OwnSupply);
    CHECK(m.outputHigh->level == 0.0);
    CHECK(m.outputHigh->guaranteed == std::optional<double>(-0.2));
    // a nominal or a maximum is a printed limit, as before
    for (const json& lv : {json{{"minimum", 1.8}, {"maximum", 2.4}}, json{{"nominal", 2.2}}}) {
        electrical(d)["errorAmplifier"]["outputLevels"]["high"]["level"] = lv;
        m = CTAS::error_amplifier(d);
        CHECK(m.outputHigh->basis == LB::Printed);
        CHECK_FALSE(m.outputHigh->guaranteed);
    }
}

TEST_CASE("error amplifier outputLevels: a voltage amplifier's levels take their width from the solver's tolerance; without "
          "one it is MissingSimulationSetting",
          "[ctas][erroramp][eaclamp][abt3560]") {
    json t = tps40200_levels();   // + a TEST INPUT level; voltageModePWM has no comparator asking for the tolerance first
    electrical(t)["errorAmplifier"]["outputLevels"] = {{"high", {{"referencePin", "GND"}, {"level", {{"nominal", 3.0}}}}}};
    CTAS::CtasContext c = with_amp(rc(68.1e3, 470e-12));
    c.solverVoltageTolerance.reset();
    const auto e = typed_error([&] { CTAS::ctas_to_cias(t, ds_fid(), "U1", c); });
    CHECK(e.reason() == CtasConversionReason::MissingSimulationSetting);
    CHECK(e.missing() == std::vector<std::string>{"context.solverVoltageTolerance"});
    // Without printed levels the voltage amplifier needs none.
    electrical(t)["errorAmplifier"].erase("outputLevels");
    CHECK_NOTHROW(CTAS::ctas_to_cias(t, ds_fid(), "U1", c));
}

// ── gate drive output levels (CTAS 404684e; array form CTAS fd30421) ───────────────────────────────────────────
namespace {
// TPS40200 as catalogued + its pins[] (TAS row 475838b) + gateDrive.outputLevels as the TAS row ca7dff9 states it: one
// entry, belowSupply VDD 6/8/10 V, onLevel low, output single GDRV (SLUS659G). No drive rails.
json tps40200_levels() {
    json d = fixture("tps40200.json");
    d["controller"]["manufacturerInfo"]["datasheetInfo"]["pins"] = json::array({
        {{"pin", "1"}, {"name", "RC"}, {"function", "rtct"}}, {{"pin", "2"}, {"name", "SS"}, {"function", "softStart"}},
        {{"pin", "3"}, {"name", "COMP"}, {"function", "compensation"}}, {{"pin", "4"}, {"name", "FB"}, {"function", "feedback"}},
        {{"pin", "5"}, {"name", "GND"}, {"function", "ground"}}, {{"pin", "6"}, {"name", "GDRV"}, {"function", "gate"}},
        {{"pin", "7"}, {"name", "ISNS"}, {"function", "currentSense"}}, {{"pin", "8"}, {"name", "VDD"}, {"function", "vin"}}});
    electrical(d)["gateDrive"]["outputLevels"] = json::array({{{"kind", "belowSupply"}, {"supplyPin", "VDD"},
                                                  {"swing", {{"minimum", 6.0}, {"nominal", 8.0}, {"maximum", 10.0}}},
                                                  {"onLevel", "low"}, {"output", {{"kind", "single"}, {"pin", "GDRV"}}}}});
    return d;
}
json& level0(json& d) { return electrical(d)["gateDrive"]["outputLevels"][0]; }
}  // namespace

TEST_CASE("gate drive outputLevels: belowSupply onLevel low drives the gate at V(VDD) - 8 V q on 0/1 logic; railToRail "
          "and regulated follow their pins; onLevel picks the level the on state takes",
          "[ctas][abt2730][drivelevels]") {
    json d = tps40200_levels();
    const auto g = CTAS::gate_drive_levels(d);
    REQUIRE(g);
    CHECK(g->kind == CTAS::GateDriveLevels::Kind::BelowSupply);
    CHECK(g->supplyPin == "VDD");
    CHECK_FALSE(g->onHigh);
    CHECK_THAT(g->swing, WithinRel(8.0, 1e-12));   // nominal, through the resolver
    CHECK(g->output.kind == CTAS::GateDriveLevels::Output::Kind::Single);
    CHECK(g->output.pin == "GDRV");
    CHECK_FALSE(g->output.pullUp);
    CHECK(g->pinPorts == std::vector<std::pair<std::string, std::string>>{{"VDD", "drvSupply"}, {"GDRV", "gate"}});
    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U1", rc(68.1e3, 470e-12));
    std::vector<std::string> ports;
    for (const auto& p : leaf.at("ports")) ports.push_back(p.at("name").get<std::string>());
    CHECK(ports == std::vector<std::string>{"errP", "errM", "gate", "rampInP", "rampInM", "drvSupply"});
    std::string net = emit(leaf);
    INFO(net);
    // hi = V(VDD), lo = V(VDD) - 8 V; onLevel low: the on state (q = 1) takes lo.
    CHECK_THAT(net, ContainsSubstring("V=(V(drvSupply,0)-(8))+(V(drvSupply,0)-(V(drvSupply,0)-(8)))*(1-V(gateLogic,0))"));
    CHECK_THAT(net, ContainsSubstring("gateLogic"));   // the comparator now drives 0/1 logic
    // railToRail VDD / GND and regulated GND + 12 V (TEST INPUTS of the other kinds).
    level0(d)["onLevel"] = "high";   // TEST INPUT: the same rails, N-channel polarity
    net = emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", rc(68.1e3, 470e-12)));
    CHECK_THAT(net, ContainsSubstring("V=(V(drvSupply,0)-(8))+(V(drvSupply,0)-(V(drvSupply,0)-(8)))*V(gateLogic,0)"));
    const json single = {{"kind", "single"}, {"pin", "GDRV"}};
    level0(d) = {{"kind", "railToRail"}, {"highPin", "VDD"}, {"lowPin", "GND"}, {"onLevel", "high"}, {"output", single}};
    net = emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", rc(68.1e3, 470e-12)));
    CHECK_THAT(net, ContainsSubstring("V=V(drvLow,0)+(V(drvHigh,0)-V(drvLow,0))*V(gateLogic,0)"));
    level0(d)["onLevel"] = "low";
    net = emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", rc(68.1e3, 470e-12)));
    CHECK_THAT(net, ContainsSubstring("V=V(drvLow,0)+(V(drvHigh,0)-V(drvLow,0))*(1-V(gateLogic,0))"));
    level0(d) = {{"kind", "regulated"}, {"referencePin", "GND"}, {"level", {{"nominal", 12.0}}}, {"onLevel", "high"},
                 {"output", single}};
    net = emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", rc(68.1e3, 470e-12)));
    CHECK_THAT(net, ContainsSubstring("V=V(drvRef,0)+((V(drvRef,0)+(12))-V(drvRef,0))*V(gateLogic,0)"));
}

TEST_CASE("gate drive outputLevels: regulatedCappedBySupply drives min(V(supply) - V(ref), level) above the reference; "
          "printed pull-up / pull-down resistances make the output exact current sources (single and split)",
          "[ctas][abt2730][drivelevels][capped]") {
    // TEST INPUTS on the TPS40200 test part: LM3478's form (TAS ca7dff9: VIN / PGND, 7.2 V, onLevel high, single DR,
    // 16 / 4.5 ohm) re-pinned to this part's VDD / GND / GDRV.
    json d = tps40200_levels();
    level0(d) = {{"kind", "regulatedCappedBySupply"}, {"supplyPin", "VDD"}, {"referencePin", "GND"},
                 {"level", {{"nominal", 7.2}}}, {"onLevel", "high"}, {"output", {{"kind", "single"}, {"pin", "GDRV"}}}};
    auto g = CTAS::gate_drive_levels(d);
    REQUIRE(g);
    CHECK(g->kind == CTAS::GateDriveLevels::Kind::RegulatedCappedBySupply);
    CHECK_THAT(g->level, WithinRel(7.2, 1e-12));
    CHECK(g->pinPorts == std::vector<std::pair<std::string, std::string>>{{"VDD", "drvSupply"}, {"GND", "drvRef"},
                                                                          {"GDRV", "gate"}});
    std::string net = emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", rc(68.1e3, 470e-12)));
    INFO(net);
    const std::string hi = "(V(drvRef,0)+min(V(drvSupply,drvRef),7.2))";
    CHECK_THAT(net, ContainsSubstring("BDrvgate gate 0 V=V(drvRef,0)+(" + hi + "-V(drvRef,0))*V(gateLogic,0)"));
    // Both resistances printed: I(gate) = s (hi - V(gate)) / 16 + (1 - s)(lo - V(gate)) / 4.5, no off-resistance, with
    // s = q through the current-sense comparator's smooth step (width = the context's solver voltage tolerance, centred
    // on the 0 / 1 logic midpoint), so one side is fully on (Alf 2026-12-03).
    level0(d)["output"]["pullUpResistance"] = {{"nominal", 16.0}};
    level0(d)["output"]["pullDownResistance"] = {{"nominal", 4.5}};
    net = emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", rc(68.1e3, 470e-12)));
    const std::string s = "min(1,max(0,(V(gateLogic,0)-0.5)/(1e-06)+0.5))";
    CHECK_THAT(net, ContainsSubstring("BDrvgate 0 gate I=" + s + "*(" + hi + "-V(gate,0))/(16)+(1-" + s + ")*"
                                      "(V(drvRef,0)-V(gate,0))/(4.5)"));
    // The ideal level form (no resistance printed) keeps q itself: no step is added there.
    CHECK_THAT(emit(CTAS::ctas_to_cias(tps40200_levels(), ds_fid(), "U1", rc(68.1e3, 470e-12))),
               !ContainsSubstring("max(0,(V(gateLogic,0)-0.5)"));
    // Split: the source pin pulls up (port gate), the sink pin pulls down (port gateSink).
    d["controller"]["manufacturerInfo"]["datasheetInfo"]["pins"].push_back({{"pin", "9"}, {"name", "OUTL"}, {"function", "gate"}});
    level0(d)["output"] = {{"kind", "split"}, {"sourcePin", "GDRV"}, {"sinkPin", "OUTL"},
                           {"pullUpResistance", {{"nominal", 16.0}}}, {"pullDownResistance", {{"nominal", 4.5}}}};
    g = CTAS::gate_drive_levels(d);
    CHECK(g->pinPorts == std::vector<std::pair<std::string, std::string>>{{"VDD", "drvSupply"}, {"GND", "drvRef"},
                                                                          {"GDRV", "gate"}, {"OUTL", "gateSink"}});
    net = emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", rc(68.1e3, 470e-12)));
    CHECK_THAT(net, ContainsSubstring("BDrvgate 0 gate I=" + s + "*(" + hi + "-V(gate,0))/(16)\n"));
    CHECK_THAT(net, ContainsSubstring("BDrvgateSink 0 gateSink I=(1-" + s + ")*(V(drvRef,0)-V(gateSink,0))/(4.5)\n"));
    // Typed refusals: one resistance only (single), more than one entry, a non-positive resistance, an inputPin.
    const std::string op = "manufacturerInfo.datasheetInfo.electrical.gateDrive.outputLevels";
    json x = tps40200_levels();
    level0(x)["output"]["pullUpResistance"] = {{"nominal", 16.0}};
    auto e = typed_error([&] { CTAS::gate_drive_levels(x); });
    CHECK(e.reason() == CtasConversionReason::Unsupported);
    CHECK(e.missing() == std::vector<std::string>{op + "[0].output.pullDownResistance"});
    x = tps40200_levels();
    const json second = level0(x);
    electrical(x)["gateDrive"]["outputLevels"].push_back(second);
    e = typed_error([&] { CTAS::gate_drive_levels(x); });
    CHECK(e.reason() == CtasConversionReason::Unsupported);
    CHECK(e.missing() == std::vector<std::string>{op});
    x = d;
    level0(x)["output"]["pullDownResistance"] = {{"nominal", 0.0}};
    e = typed_error([&] { CTAS::gate_drive_levels(x); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == std::vector<std::string>{op + "[0].output.pullDownResistance"});
    x = tps40200_levels();
    level0(x)["inputPin"] = "SS";
    e = typed_error([&] { CTAS::gate_drive_levels(x); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == std::vector<std::string>{op + "[0].inputPin"});
    x = tps40200_levels();
    level0(x)["output"]["pin"] = "OUT";
    e = typed_error([&] { CTAS::gate_drive_levels(x); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == std::vector<std::string>{op + "[0].output.pin"});
    x = tps40200_levels();
    level0(x)["output"]["pin"] = "SS";   // listed, but not a gate pin
    e = typed_error([&] { CTAS::gate_drive_levels(x); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == std::vector<std::string>{op + "[0].output.pin"});
    x = tps40200_levels();
    electrical(x)["gateDrive"]["outputLevels"] = level0(x);   // the retired object form
    e = typed_error([&] { CTAS::gate_drive_levels(x); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == std::vector<std::string>{op});
}

TEST_CASE("gate drive outputLevels: drive rails next to it are DesignValueOnPart; a pin pins[] lacks, no pins[], no swing",
          "[ctas][abt2730][drivelevels]") {
    const std::string op = "manufacturerInfo.datasheetInfo.electrical.gateDrive.outputLevels[0].";
    for (const char* k : {"driveHigh", "driveLow"}) {
        json d = tps40200_levels();
        auto ctx = rc(68.1e3, 470e-12);
        (std::string(k) == "driveHigh" ? ctx.driveHigh : ctx.driveLow) = 10.0;
        const auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx); });
        CHECK(e.reason() == CtasConversionReason::DesignValueOnPart);
        CHECK(e.missing() == std::vector<std::string>{std::string("context.") + k});
    }
    json d = tps40200_levels();
    level0(d)["supplyPin"] = "VCC";
    auto e = typed_error([&] { CTAS::gate_drive_levels(d); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == std::vector<std::string>{op + "supplyPin"});
    d = tps40200_levels();
    d["controller"]["manufacturerInfo"]["datasheetInfo"].erase("pins");
    e = typed_error([&] { CTAS::gate_drive_levels(d); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == std::vector<std::string>{"manufacturerInfo.datasheetInfo.pins"});
    d = tps40200_levels();
    level0(d).erase("swing");
    e = typed_error([&] { CTAS::gate_drive_levels(d); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == std::vector<std::string>{op + "swing"});
    d = tps40200_levels();
    level0(d).erase("onLevel");
    e = typed_error([&] { CTAS::gate_drive_levels(d); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == std::vector<std::string>{op + "onLevel"});
    d = tps40200_levels();
    level0(d)["onLevel"] = "inverted";
    e = typed_error([&] { CTAS::gate_drive_levels(d); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == std::vector<std::string>{op + "onLevel"});
    d = tps40200_levels();
    level0(d).erase("output");
    e = typed_error([&] { CTAS::gate_drive_levels(d); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == std::vector<std::string>{op + "output"});
    // No outputLevels: the circuit's rails are still required (the record as catalogued).
    CHECK_FALSE(CTAS::gate_drive_levels(fixture("tps40200.json")));
}

// ── synchronised clock (ABT #3049): CtasContext::synchronizedFrequency / clockPhaseDelay ──────────────────────────

TEST_CASE("sync input: synchronizedFrequency is the programmed oscillator's clock in place of R_T",
          "[ctas][abt3049][sync]") {
    const json d = lm3478_part_form();
    auto ctx = circuit(40e3, 0.05);                  // R_T alone: 300 kHz
    ctx.synchronizedFrequency = 230e3;
    CHECK(*CTAS::oscillator_frequency(d, ctx) == 230e3);
    CHECK(*CTAS::lowered_switching_frequency(d, ctx) == 230e3);
    ctx.timingResistance.reset();                    // the pin carries the sync signal, no R_T
    CHECK(*CTAS::oscillator_frequency(d, ctx) == 230e3);
    CHECK_THAT(emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx)), ContainsSubstring(" 4.347826086956521e-06)"));  // full-precision PULSE times since CIAS f9b4346
    for (const double bad : {0.0, -1.0}) {
        ctx.synchronizedFrequency = bad;
        const auto e = typed_error([&] { CTAS::oscillator_frequency(d, ctx); });
        CHECK(e.reason() == CtasConversionReason::InvalidCircuitValue);
        CHECK(e.missing() == std::vector<std::string>{"context.synchronizedFrequency"});
    }
    json fixed = d;
    fixed["controller"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["oscillator"] =
        {{"programming", "fixed"}, {"fixedFrequency", {{"nominal", 100e3}}}};
    ctx.synchronizedFrequency = 230e3;
    CHECK(typed_error([&] { CTAS::oscillator_frequency(fixed, ctx); }).reason() == CtasConversionReason::Unsupported);
}

TEST_CASE("clockPhaseDelay starts every clock source of the leaf that much later; unset and 0 change nothing",
          "[ctas][abt3049][sync]") {
    json d = lm3478_part_form();
    electrical(d)["slopeCompensation"]["ramp"] = {{"kind", "slope"}, {"rate", 1e5}};
    control_law(d)["maximumDutyCycle"] = 0.9;
    auto ctx = circuit(40e3, 0.05);                  // 300 kHz, period 3.333 us
    const json plain = CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx);
    ctx.clockPhaseDelay = 0.0;
    CHECK(CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx).dump() == plain.dump());
    CHECK(plain.dump().find("phase") == std::string::npos);
    ctx.clockPhaseDelay = 90.0;                      // a quarter period: 833.3 ns
    const std::string net = emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx));
    CHECK_THAT(net, ContainsSubstring("VClk clk 0 PULSE(0 1 8.333333333333336e-07 "));  // full-precision PULSE times since CIAS f9b4346
    size_t pulses = 0, delayed = 0;
    for (size_t p = net.find("PULSE("); p != std::string::npos; p = net.find("PULSE(", p + 1)) {
        ++pulses;
        if (net.find(" 8.333333333333336e-07 ", p) < net.find(')', p)) ++delayed;  // full-precision PULSE times since CIAS f9b4346
    }
    CHECK(pulses == 3);                              // clock, slope ramp, duty ramp
    CHECK(delayed == 3);
    for (const double bad : {-1.0, 360.0}) {
        ctx.clockPhaseDelay = bad;
        const auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx); });
        CHECK(e.reason() == CtasConversionReason::InvalidCircuitValue);
        CHECK(e.missing() == std::vector<std::string>{"context.clockPhaseDelay"});
    }
    auto qr = circuit(40e3, 0.05);                   // valley-switched: no clock to delay
    qr.clockPhaseDelay = 90.0;
    CHECK(typed_error([&] { CTAS::ctas_to_cias(lm3478_part_form("quasiResonant"), ds_fid(), "U1", qr); }).reason() ==
          CtasConversionReason::Unsupported);
}

// ── one home per fact: values stated in the wrong place are refused ───────────────────────────────────────────────
namespace {
json example(const std::string& file) {
    std::ifstream f(std::string(CTAS_TEST_FIXTURES) + "/../../examples/" + file);
    REQUIRE(f.good());
    return json::parse(f);
}
json lm5175() { return example("lm5175-four-switch-buck-boost.json"); }
json lm5017() { return example("lm5017-cot-integrated-switches.json"); }
const std::string kElPath = "manufacturerInfo.datasheetInfo.electrical.";
using Paths = std::vector<std::string>;

// LM5175's circuit values. TEST INPUTS: C_SLOPE 100 pF, R_MODE 93.1 kohm (1.86 V at 20 uA: CCM, hiccup), dither pin tied off.
CTAS::CtasContext lm5175_circuit() {
    CTAS::CtasContext c = solver();
    c.timingResistance = 84.5e3;
    c.slopeCapacitance = 100e-12;
    c.modeStrapResistance = 93.1e3;
    c.ditherDisabled = true;
    c.internalErrorAmplifier = true;
    return c;
}
// LM5017's circuit values. TEST INPUTS: R_ON 200 kohm, an off-state resistance of 1 Mohm for both switches (not printed).
CTAS::CtasContext lm5017_circuit() {
    CTAS::CtasContext c = solver();
    c.junctionTemperature = 25.0;
    c.lawProgrammingResistance = 200e3;
    for (const char* i : {"0", "1"})
        c.vendorModelValues[std::string("electrical.integratedPowerStage.switches[") + i + "]#offStateResistance"] = 1e6;
    return c;
}

const json& component(const json& leaf, const std::string& name) {
    for (const auto& c : leaf.at("components"))
        if (c.at("name") == name) return c;
    FAIL("the leaf has no component " + name);
    throw std::logic_error("unreachable");
}
std::set<std::string> ports(const json& leaf) {
    std::set<std::string> out;
    for (const auto& p : leaf.at("ports")) out.insert(p.at("name").get<std::string>());
    return out;
}
// The components that differ between two leaves of the same structure.
std::set<std::string> changed(const json& a, const json& b) {
    REQUIRE(a.at("components").size() == b.at("components").size());
    CHECK(a.at("connections") == b.at("connections"));
    std::set<std::string> out;
    for (const auto& c : a.at("components"))
        if (component(b, c.at("name")) != c) out.insert(c.at("name").get<std::string>());
    return out;
}
}  // namespace

TEST_CASE("an ideal behavioral block on a catalogue part is DesignValueOnPart, next to a printed law or alone",
          "[ctas][lawhome]") {
    const json ideal = {{"controlScheme", "peakCurrentMode"}, {"switchingFrequency", 300e3}, {"currentSenseGain", 0.1},
                        {"driveHigh", 5.0}, {"driveLow", 0.0}};
    const auto ctx = circuit(40e3, 0.05);
    json d = lm3478_part_form();
    CHECK_NOTHROW(CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx));
    for (const bool lawToo : {true, false}) {
        if (!lawToo) d["controller"]["manufacturerInfo"]["datasheetInfo"].erase("controlLaw");
        d["controller"]["behavioral"] = ideal;
        for (const auto& e : {typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx); }),
                              typed_error([&] { CTAS::lowered_clock(d, ctx); }),
                              typed_error([&] { CTAS::uses_part_form(d); })}) {
            CHECK(e.reason() == CtasConversionReason::DesignValueOnPart);
            CHECK(e.missing() == Paths{"behavioral"});
        }
    }
}

TEST_CASE("drive rails inside a part's controlLaw are DesignValueOnPart", "[ctas][lawhome]") {
    for (const char* k : {"driveHigh", "driveLow"}) {
        // a part that prints no gate levels (the rails come from the context), one that prints them, the four-switch part
        json plain = lm3478_part_form(), levels = tps40200_levels(), four = lm5175();
        for (json* d : {&plain, &levels, &four}) control_law(*d)[k] = 5.0;
        for (const auto& e : {typed_error([&] { CTAS::ctas_to_cias(plain, ds_fid(), "U1", circuit(40e3, 0.05)); }),
                              typed_error([&] { CTAS::ctas_to_cias(levels, ds_fid(), "U1", rc(68.1e3, 470e-12)); }),
                              typed_error([&] { CTAS::ctas_to_cias(four, ds_fid(), "U1", lm5175_circuit()); })}) {
            CHECK(e.reason() == CtasConversionReason::DesignValueOnPart);
            CHECK(e.missing() == Paths{kLawPath + "." + k});
        }
    }
}

TEST_CASE("context drive rails are refused where they have no use", "[ctas][lawhome]") {
    auto refusal = [](const json& d, CTAS::CtasContext c, std::optional<double> high, std::optional<double> low) {
        c.driveHigh = high;
        c.driveLow = low;
        return typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", c); });
    };
    const Paths both{"context.driveHigh", "context.driveLow"};
    // Next to the printed gate levels: the single-gate part and the four-switch part.
    auto e = refusal(tps40200_levels(), rc(68.1e3, 470e-12), 10.0, 0.0);
    CHECK(e.reason() == CtasConversionReason::DesignValueOnPart);
    CHECK(e.missing() == both);
    e = refusal(lm5175(), lm5175_circuit(), 10.0, 0.0);
    CHECK(e.reason() == CtasConversionReason::DesignValueOnPart);
    CHECK(e.missing() == both);
    // On an ideal block, which states its own.
    const json ideal = example("ideal-voltage-mode-pwm-behavioral.json");
    CHECK_NOTHROW(CTAS::ctas_to_cias(ideal, ds_fid(), "U1", {}));
    e = refusal(ideal, {}, 10.0, 0.0);
    CHECK(e.reason() == CtasConversionReason::Unsupported);
    CHECK(e.missing() == both);
    // Without a law: the shunt regulator is lowered from its record, with no gate to drive.
    CHECK_NOTHROW(CTAS::ctas_to_cias(fixture("tl431.json"), ds_fid(), "U1", {}));
    e = refusal(fixture("tl431.json"), {}, std::nullopt, 0.0);
    CHECK(e.reason() == CtasConversionReason::Unsupported);
    CHECK(e.missing() == Paths{"context.driveLow"});
    // With integrated switches: no gate output.
    for (const bool high : {true, false}) {
        e = refusal(lm5017(), lm5017_circuit(), high ? std::optional<double>(5.0) : std::nullopt,
                    high ? std::nullopt : std::optional<double>(0.0));
        CHECK(e.reason() == CtasConversionReason::Unsupported);
        CHECK(e.missing() == Paths{high ? "context.driveHigh" : "context.driveLow"});
    }
}

TEST_CASE("a logic mode pin where the part straps it is MissingDatasheetField", "[ctas][lawhome]") {
    json d = lm5175();
    electrical(d)["modePin"] = {{"pin", "MODE"},
                                {"levels", {{{"logicLevel", "low"}, {"lightLoad", "forcedPwm"}},
                                            {{"logicLevel", "high"}, {"lightLoad", "autoLightLoad"}}}}};
    const auto ctx = lm5175_circuit();
    auto tied = ctx;   // a tie needs no source current to give the strap voltage: the pin's kind alone refuses it
    tied.modeStrapResistance.reset();
    tied.modeStrapTie = CTAS::CtasContext::StrapTie::AnalogGround;
    for (const auto& e : {typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx); }),
                          typed_error([&] { CTAS::four_switch_buck_boost_pins(d); }),
                          typed_error([&] { CTAS::mode_strap_selection(d, ctx); }),
                          typed_error([&] { CTAS::mode_strap_selection(d, tied); })}) {
        CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
        CHECK(e.missing() == Paths{kElPath + "modePin.sourceCurrent"});
    }
}

TEST_CASE("the four-switch part needs exactly one floating uvlo entry, with its values", "[ctas][lawhome]") {
    auto refusal = [](const json& uvlo) {
        json d = lm5175();
        electrical(d)["uvlo"] = uvlo;
        return typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", lm5175_circuit()); });
    };
    json d = lm5175();
    json input, floating;
    for (const auto& u : electrical(d)["uvlo"]) (u.at("side") == "floating" ? floating : input) = u;
    auto e = refusal(json::array({input}));
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == Paths{kElPath + "uvlo[side=floating]"});
    e = refusal(json::array({input, floating, floating}));
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == Paths{kElPath + "uvlo"});
    for (const char* k : {"stopThreshold", "hysteresisVoltage"}) {
        json f = floating;
        f.erase(k);
        e = refusal(json::array({input, f}));
        CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
        CHECK(e.missing() == Paths{kElPath + "uvlo[side=floating]." + k});
    }
}

// ── the two converter paths, by property ──────────────────────────────────────────────────────────────────────────

TEST_CASE("four-switch part (LM5175): the bootstrap lockout, the slope ramp and the strap reach the circuit from their homes",
          "[ctas][lawhome][fourswitch]") {
    const json d = lm5175();
    const auto ctx = lm5175_circuit();
    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx);
    CHECK_FALSE(emit(leaf).empty());   // CIAS structure + netlist
    const std::set<std::string> have = ports(leaf);
    for (const auto& [pin, port] : CTAS::four_switch_buck_boost_pins(d).pinPorts) {
        INFO(pin << " -> " << port);
        CHECK(have.count(port) == 1);
    }
    for (const char* p : {"gBuckH", "gBuckL", "gBoostH", "gBoostL", "boot1", "sw1", "boot2", "sw2"}) CHECK(have.count(p) == 1);

    // Both BOOT-SW lockouts: off below 2.73 V, on again 0.28 V higher (the reset senses V(sw, boot)).
    for (const char* n : {"Bt1", "Bt2"}) {
        const json& b = component(leaf, n).at("data").at("timeBase").at("latch").at("behavioral");
        CHECK_THAT(b.at("resetThreshold").get<double>(), WithinRel(-2.73, 1e-9));
        CHECK_THAT(b.at("setThreshold").get<double>(), WithinRel(2.73 + 0.28, 1e-9));
    }
    json x = d;
    for (auto& u : electrical(x)["uvlo"])
        if (u.at("side") == "floating") u["stopThreshold"] = 3.0;
    CHECK(changed(leaf, CTAS::ctas_to_cias(x, ds_fid(), "U1", ctx)) == std::set<std::string>{"Bt1", "Bt2"});
    x = d;
    electrical(x)["slopeCompensation"]["ramp"]["transconductance"] = 3e-6;
    CHECK(changed(leaf, CTAS::ctas_to_cias(x, ds_fid(), "U1", ctx)) == std::set<std::string>{"SlopeV"});
    // The strap selects the light-load mode: MODE to ground is diode emulation, another circuit than CCM.
    auto tied = ctx;
    tied.modeStrapResistance.reset();
    tied.modeStrapTie = CTAS::CtasContext::StrapTie::AnalogGround;
    CHECK(CTAS::mode_strap_selection(d, ctx).lightLoad == CTAS::ModeStrapSelection::LightLoad::Ccm);
    CHECK(CTAS::mode_strap_selection(d, tied).lightLoad == CTAS::ModeStrapSelection::LightLoad::DiodeEmulation);
    CHECK(CTAS::ctas_to_cias(d, ds_fid(), "U1", tied) != leaf);
}

TEST_CASE("integrated-switch part (LM5017): the law in controlLaw times the main switch, and no gate is brought out",
          "[ctas][lawhome][integrated]") {
    const json d = lm5017();
    const auto ctx = lm5017_circuit();
    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx);
    CHECK_FALSE(emit(leaf).empty());
    const std::set<std::string> have = ports(leaf);
    CHECK(have.count("gate") == 0);
    for (const auto& [pin, port] : CTAS::integrated_pin_ports(d)) {
        INFO(pin << " -> " << port);
        CHECK(have.count(port) == 1);
    }
    CHECK(CTAS::integrated_switches(d, ctx).size() == 2);
    // t_ON = k R_ON / V_IN, so f = V_OUT / (k R_ON) = 10 V / (1e-10 x 200 kohm) = 500 kHz, whatever the input voltage.
    for (const double vin : {24.0, 48.0})
        CHECK_THAT(*CTAS::steady_state_switching_frequency(d, ctx, vin, 10.0), WithinRel(500e3, 1e-9));
    // The printed minimum off-time, 144 ns, is the blanking one-shot's width.
    CHECK_THAT(component(leaf, "Blank").at("data").at("timeBase").at("timer").at("behavioral").at("onTime").get<double>(),
               WithinRel(1.44e-7, 1e-9));
    // The law's constant sets the on-time integrator and nothing else.
    json x = d;
    control_law(x)["onTimeLaw"]["k"] = 2e-10;
    CHECK(changed(leaf, CTAS::ctas_to_cias(x, ds_fid(), "U1", ctx)) == std::set<std::string>{"Ton"});
}

// ── the slope ramp at the PWM comparator, per printed kind (2026-12-13) ──────────────────────────────────────────

namespace {
// lm3478_part_form at 300 kHz, internalGain 3 (TEST INPUT: the ramp must act after the gain), with this slopeCompensation.
json with_slope(const json& slopeCompensation) {
    json d = lm3478_part_form();
    control_law(d)["currentSense"]["internalGain"] = 3.0;
    electrical(d).erase("slopeCompensation");
    if (!slopeCompensation.is_null()) electrical(d)["slopeCompensation"] = slopeCompensation;
    return d;
}
// LM5017's switches under a peak-current law that senses its own main switch at 1 ohm, 100 kHz fixed (TEST INPUTS).
json internal_sense(const json& ramp) {
    json d = lm5017();
    control_law(d) = {{"controlScheme", "peakCurrentMode"}, {"currentSense", {{"switch", "main"}, {"transresistance", 1.0}}}};
    electrical(d)["oscillator"] = {{"programming", "fixed"}, {"fixedFrequency", {{"nominal", 100e3}}}};
    // TEST INPUT: COMP law offset 0, gain 1 (the comparator reads the error input as it is); FB, the part's only control pin.
    electrical(d)["controlInput"] = {{"pin", "FB"}, {"offset", {{"nominal", 0.0}}}, {"gain", {{"nominal", 1.0}}}};
    if (!ramp.is_null()) electrical(d)["slopeCompensation"] = {{"ramp", ramp}};
    return d;
}
double sawtooth_amplitude(const json& leaf, const std::string& name) {
    const json& o = component(leaf, name).at("data").at("timeBase").at("oscillator").at("behavioral");
    CHECK(o.at("shape") == "sawtooth");
    CHECK(o.at("offset") == 0.0);
    return o.at("amplitude").get<double>();
}
const json kPerCycle = {{"kind", "perCycle"}, {"amplitude", 0.092}};
const json kFromPin = {{"kind", "perCycleFromPin"}, {"pin", "VIN"}, {"gain", 0.05}};
const json kRate = {{"kind", "slope"}, {"rate", 1e5}};
const json kProgrammed = {{"kind", "programmedByResistor"}, {"k", 6e9}, {"programmingPin", "SLOPE"}};
}  // namespace

TEST_CASE("slope ramp: each printed kind reaches its hand-calculated voltage at the comparator, after the sense gain",
          "[ctas][slope]") {
    auto ctx = circuit(40e3, 0.05);      // 300 kHz
    ctx.slopeResistance = 57.6e3;        // PMP9403's R17
    struct Case { json ramp; double volts; };
    for (const Case& c : {Case{kPerCycle, 0.092},                        // LM3478: 92 mV per period, as printed
                          Case{kRate, 1.0 / 3.0},                        // 1e5 V/s x 3.333 us
                          Case{kProgrammed, 6e9 / 57.6e3 / 300e3}}) {    // 104.2 kV/s x 3.333 us = 0.347 V
        INFO(c.ramp.dump());
        const json leaf = CTAS::ctas_to_cias(with_slope({{"ramp", c.ramp}}), ds_fid(), "U1", ctx);
        CHECK_THAT(sawtooth_amplitude(leaf, "Slope"), WithinRel(c.volts, 1e-12));
        // Referred to COMP: offset 1.48 / 1.08 = 1.37037037 V (10 digits) plus (3 x sense + ramp) / 1.08.
        CHECK_THAT(emit(leaf), ContainsSubstring("BSense sense errM V=(1.37037037)+((3)*V(isenseP,isenseM)+V(slopeP,0))/(1.08)\n"));
        CHECK(ports(leaf) == std::set<std::string>{"errP", "errM", "isenseP", "isenseM", "gate"});
    }
    // TPS4021x: V(pin) / 20 per period. The pin is a port, so the ramp follows the supply.
    const json d = with_slope({{"ramp", kFromPin}});
    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx);
    CHECK_THAT(sawtooth_amplitude(leaf, "Slope"), WithinRel(0.05, 1e-12));
    CHECK_THAT(emit(leaf), ContainsSubstring("BSense sense errM V=(1.37037037)+((3)*V(isenseP,isenseM)+"
                                             "V(rampInP,rampInM)*V(slopeP,0))/(1.08)\n"));
    CHECK(ports(leaf) == std::set<std::string>{"errP", "errM", "isenseP", "isenseM", "gate", "rampInP", "rampInM"});
    REQUIRE(CTAS::slope_ramp(d).has_value());
    CHECK(CTAS::slope_ramp(d)->kind == CTAS::SlopeRamp::Kind::PerCycleFromPin);
    CHECK(CTAS::slope_ramp(d)->pin == "VIN");
    // none: the plain sense, no sawtooth.
    const std::string none = emit(CTAS::ctas_to_cias(with_slope({{"ramp", {{"kind", "none"}}}}), ds_fid(), "U1", ctx));
    CHECK_THAT(none, !ContainsSubstring("slopeP"));
}

TEST_CASE("slope ramp: pinCurrentAmplitude is a current from the controller's ground into the sense pin, on the clock",
          "[ctas][slope]") {
    json ramp = kPerCycle;
    ramp["pinCurrentAmplitude"] = 40e-6;
    auto ctx = circuit(40e3, 0.05);
    const json leaf = CTAS::ctas_to_cias(with_slope({{"ramp", ramp}}), ds_fid(), "U1", ctx);
    CHECK_THAT(sawtooth_amplitude(leaf, "Slope"), WithinRel(0.092, 1e-12));   // the printed ramp is not changed by it
    // 40 uA when the 92 mV sawtooth is at its end: 40e-6 / 0.092 = 4.347826087e-04 A/V.
    CHECK_THAT(emit(leaf), ContainsSubstring("GPinRamp isenseM isenseP slopeP 0 0.0004347826087\n"));
    // It starts with the clock of a delayed leaf too: 90 degrees of 3.333 us.
    ctx.clockPhaseDelay = 90.0;
    CHECK_THAT(emit(CTAS::ctas_to_cias(with_slope({{"ramp", ramp}}), ds_fid(), "U1", ctx)),
               ContainsSubstring("VSlope slopeP 0 PULSE(0 0.092 8.333333333333336e-07 "));  // full-precision PULSE times since CIAS f9b4346
}

TEST_CASE("slope ramp: a part that senses its own switch takes the same kinds, and has no pin for a ramp current",
          "[ctas][slope][integrated]") {
    auto ctx = lm5017_circuit();
    ctx.slopeResistance = 20e3;
    struct Case { json ramp; double volts; };
    for (const Case& c : {Case{kPerCycle, 0.092}, Case{kRate, 1.0}, Case{kProgrammed, 3.0}, Case{kFromPin, 0.05}}) {
        INFO(c.ramp.dump());
        const json leaf = CTAS::ctas_to_cias(internal_sense(c.ramp), ds_fid(), "U1", ctx);
        CHECK_THAT(sawtooth_amplitude(leaf, "Slope"), WithinRel(c.volts, 1e-12));
        const bool fromPin = c.ramp == kFromPin;
        // The ramp is the last term of the sum, which is divided by the gain 1.
        CHECK_THAT(emit(leaf), ContainsSubstring(fromPin ? "+V(rampInP,rampInM)*V(slopeP,0))/(1)\n" : "+V(slopeP,0))/(1)\n"));
        CHECK(ports(leaf).count("rampInP") == (fromPin ? 1 : 0));
        CHECK(ports(leaf).count("rampInM") == (fromPin ? 1 : 0));
    }
    json ramp = kPerCycle;
    ramp["pinCurrentAmplitude"] = 40e-6;
    auto e = typed_error([&] { CTAS::ctas_to_cias(internal_sense(ramp), ds_fid(), "U1", ctx); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == Paths{kElPath + "slopeCompensation.ramp.pinCurrentAmplitude"});
    e = typed_error([&] { CTAS::ctas_to_cias(internal_sense(nullptr), ds_fid(), "U1", ctx); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == Paths{kElPath + "slopeCompensation"});
}

TEST_CASE("slope ramp: an unknown ramp is refused and named, never run as none", "[ctas][slope]") {
    const std::string sc = kElPath + "slopeCompensation", ramp = sc + ".ramp";
    const auto ctx = circuit(40e3, 0.05);
    struct Case { json slopeCompensation; CtasConversionReason reason; std::string path; };
    json noGain = kFromPin, noPin = kFromPin;
    noGain.erase("gain");
    noPin.erase("pin");
    for (const Case& c : {Case{nullptr, CtasConversionReason::MissingDatasheetField, sc},
                          Case{{{"source", "internal"}}, CtasConversionReason::MissingDatasheetField, ramp},
                          Case{{{"source", "external"}}, CtasConversionReason::MissingDatasheetField, ramp},
                          Case{{{"ramp", {{"kind", "notPrinted"}}}}, CtasConversionReason::MissingDatasheetField, ramp},
                          Case{{{"ramp", {{"rate", 1e5}}}}, CtasConversionReason::MissingBehavioralField, ramp + ".kind"},
                          Case{{{"ramp", noGain}}, CtasConversionReason::MissingBehavioralField, ramp + ".gain"},
                          Case{{{"ramp", noPin}}, CtasConversionReason::MissingBehavioralField, ramp + ".pin"},
                          Case{{{"ramp", kProgrammed}}, CtasConversionReason::MissingCircuitValue, "context.slopeResistance"}}) {
        INFO(c.slopeCompensation.dump());
        const auto e = typed_error([&] { CTAS::ctas_to_cias(with_slope(c.slopeCompensation), ds_fid(), "U1", ctx); });
        CHECK(e.reason() == c.reason);
        CHECK(e.missing() == Paths{c.path});
    }
    // The refusal of a resistor-programmed ramp names the pin the resistor sits on; a 0 ohm resistor is not realized.
    const json d = with_slope({{"ramp", kProgrammed}});
    CHECK_THAT(typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx); }).what(), ContainsSubstring("SLOPE"));
    auto zero = ctx;
    zero.slopeResistance = 0.0;
    CHECK(typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", zero); }).reason() ==
          CtasConversionReason::InvalidCircuitValue);
    // An ideal block is no part: no ramp stated is no ramp.
    CHECK_FALSE(CTAS::slope_ramp(example("ideal-voltage-mode-pwm-behavioral.json")).has_value());
}

TEST_CASE("COMP law: a part that senses its own switch is referred to its control pin, or refused without the printed law",
          "[ctas][abt3624][controlinput][integrated]") {
    const auto ctx = lm5017_circuit();
    json d = internal_sense({{"kind", "none"}});
    electrical(d)["controlInput"] = {{"pin", "FB"}, {"offset", {{"nominal", 0.7}}}, {"gain", {{"nominal", 0.5}}}};   // TEST INPUTS
    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx);
    const std::string net = emit(leaf);
    INFO(net);
    CHECK_THAT(net, ContainsSubstring("BSense sense errM V=(0.7)+("));
    CHECK_THAT(net, ContainsSubstring(")/(0.5)\n"));
    electrical(d)["controlInput"].erase("gain");
    auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == Paths{kElPath + "controlInput.gain"});
    electrical(d).erase("controlInput");
    e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == Paths{kElPath + "controlInput"});
}

TEST_CASE("four-switch part: diode emulation forced by the soft start is refused, not ignored", "[ctas][abt2730][forcedemulation]") {
    json d = lm5175();   // TEST INPUT: the LM5175 sheet prints no such level
    d["controller"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["softStart"]["diodeEmulationBelow"] = 0.5;
    const CTAS::CtasConversionError e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", lm5175_circuit()); });
    CHECK(e.reason() == CTAS::CtasConversionReason::Unsupported);
    CHECK(e.missing() == std::vector<std::string>{"manufacturerInfo.datasheetInfo.electrical.softStart.diodeEmulationBelow"});
}

TEST_CASE("four-switch part: a wired enable pin is refused, not ignored", "[ctas][abt2730][enable]") {
    // Since ABT #3049 (LM5175 EN/UVLO) a wired enable pin is modelled from the record's enable block; this
    // example record states none, so the wired pin is still refused, now naming the missing datasheet block
    // (assertion rewritten with Alf's approval, 2026-12-30).
    auto ctx = lm5175_circuit();
    ctx.enableInput = true;
    const auto e = typed_error([&] { CTAS::ctas_to_cias(lm5175(), ds_fid(), "U1", ctx); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == Paths{"manufacturerInfo.datasheetInfo.electrical.enable"});
}

// ── emulated peak current mode (LM5117 SNVS698F p.15 to p.17, 2026-12-13) ────────────────────────────────────────

namespace {
const std::string kDischarge = "controlLaw.currentSense#rampDischargeResistance";
// The example's LM5117 without its gate levels: one main gate on the context's rails (the HO / LO pair is another lowering).
json lm5117() {
    json d = example("lm5117-emulated-current-mode-buck.json");
    gate_drive(d).erase("outputLevels");
    return d;
}
// 200.4 kHz (R_T 25 kohm), 10 mohm shunt. TEST INPUTS: 20 ohm for the emptying switch (not printed), 1 ns sampling lag.
CTAS::CtasContext lm5117_circuit() {
    auto c = circuit(25e3, 0.01);
    c.vendorModelValues[kDischarge] = 20.0;
    c.sampleTimeConstant = 1e-9;
    return c;
}
}  // namespace

TEST_CASE("emulated current: the held valley plus V(RAMP) meets V(COMP) - 1.2 V and the 1.2 V limit, all from the record",
          "[ctas][emulated]") {
    const json d = lm5117();
    CHECK(*CTAS::emulated_current_ramp_pin(d) == "RAMP");
    CHECK_FALSE(CTAS::emulated_current_ramp_pin(lm3478_part_form()).has_value());
    CHECK_THAT(*CTAS::current_sense_gain(d, lm5117_circuit()), WithinRel(0.1, 1e-12));   // 10 x 10 mohm
    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U1", lm5117_circuit());
    CHECK(ports(leaf) == std::set<std::string>{"errP", "errM", "isenseP", "isenseM", "gate", "rampP", "rampM"});
    const std::string net = emit(leaf);
    INFO(net);
    // CSG above CS while the low-side shunt carries the falling current (Figure 21, p.16).
    CHECK_THAT(net, ContainsSubstring("*((10)*V(isenseM,isenseP)-V(held,0))"));
    CHECK_THAT(net, ContainsSubstring("BSum sum 0 V=V(held,0)+V(rampP,rampM)\n"));
    CHECK_THAT(net, ContainsSubstring("BSense sense errM V=(1.2)+V(sum,0)/(1)\n"));
    CHECK_THAT(net, ContainsSubstring("(V(sum,0)-(1.2))/(1e-06)"));                      // 10 x 0.12 V
    CHECK_THAT(net, ContainsSubstring("*V(rampP,rampM)/(20)"));
    CHECK_THAT(net, !ContainsSubstring("slopeP"));                                       // ramp none: nothing else is added
    // controlInput.gain divides, the part's own ramp would add to the same sum, and a duty clamp joins the reset.
    json x = lm5117();
    electrical(x)["controlInput"]["gain"]["nominal"] = 0.5;   // TEST INPUT
    electrical(x)["slopeCompensation"]["ramp"] = kPerCycle;   // TEST INPUT
    control_law(x)["maximumDutyCycle"] = 0.9;                 // TEST INPUT
    const std::string all = emit(CTAS::ctas_to_cias(x, ds_fid(), "U1", lm5117_circuit()));
    INFO(all);
    CHECK_THAT(all, ContainsSubstring("BSense sense errM V=(1.2)+V(sum,0)/(0.5)\n"));
    CHECK_THAT(all, ContainsSubstring("BSum sum 0 V=V(held,0)+V(rampP,rampM)+V(slopeP,0)\n"));
    CHECK_THAT(all, ContainsSubstring("BOrR reset 0 V=max(max(V(rstPwm,0),V(rstLimit,0)),V(rstDuty,0))\n"));
}

TEST_CASE("emulated current: a value the sheet, the circuit or the simulation does not give is refused and named",
          "[ctas][emulated]") {
    const json d = lm5117();
    auto refused = [&](const json& doc, const CTAS::CtasContext& c, CtasConversionReason reason, const std::string& path) {
        const auto e = typed_error([&] { CTAS::ctas_to_cias(doc, ds_fid(), "U1", c); });
        INFO(e.what());
        CHECK(e.reason() == reason);
        CHECK(e.missing() == Paths{path});
    };
    // The resistance of the switch that empties the ramp capacitor: not printed for LM5117 / LM25117.
    auto c = lm5117_circuit();
    c.vendorModelValues.clear();
    refused(d, c, CtasConversionReason::VendorModelValueNotStored, kDischarge);
    c.vendorModelValues[kDischarge] = 0.0;
    refused(d, c, CtasConversionReason::InvalidDatasheetValue, kDischarge);
    c = lm5117_circuit();
    c.sampleTimeConstant.reset();
    refused(d, c, CtasConversionReason::MissingSimulationSetting, "context.sampleTimeConstant");
    c.sampleTimeConstant = 0.0;
    refused(d, c, CtasConversionReason::InvalidSimulationSetting, "context.sampleTimeConstant");
    c = lm5117_circuit();
    c.currentSenseResistance.reset();
    refused(d, c, CtasConversionReason::MissingCircuitValue, "context.currentSenseResistance");
    json x = d;
    electrical(x).erase("controlInput");
    refused(x, lm5117_circuit(), CtasConversionReason::MissingDatasheetField, kElPath + "controlInput");
    x = d;
    electrical(x).erase("currentMode");
    refused(x, lm5117_circuit(), CtasConversionReason::MissingDatasheetField, kElPath + "currentMode.maxThresholdVoltage");
    x = d;
    electrical(x).erase("slopeCompensation");
    refused(x, lm5117_circuit(), CtasConversionReason::MissingDatasheetField, kElPath + "slopeCompensation");
    x = d;
    control_law(x)["currentSense"]["rampPin"] = "";
    refused(x, lm5117_circuit(), CtasConversionReason::MissingBehavioralField, kLawPath + ".currentSense.rampPin");
    x = d;
    control_law(x)["currentSense"].erase("internalGain");
    refused(x, lm5117_circuit(), CtasConversionReason::MissingDatasheetField, kLawPath + ".currentSense.internalGain");
    x = d;
    control_law(x)["controlScheme"] = "pfcAverageCurrentMode";
    refused(x, lm5117_circuit(), CtasConversionReason::Unsupported, kLawPath + ".currentSense.rampPin");
}
