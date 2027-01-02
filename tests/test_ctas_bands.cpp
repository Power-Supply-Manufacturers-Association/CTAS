// Number-or-band slots (controller.json $defs numberOrBand / nonNegativeNumberOrBand): the
// eleven slots the converter used to read as bare numbers only now take a bare number OR a PEAS dimensionWithTolerance
// holding the printed Min / Typ / Max. The band is collapsed by PEAS::resolve_dimensional_values alone
// (nominal -> (minimum + maximum) / 2 -> maximum -> minimum); an empty band is refused InvalidDatasheetValue naming the slot.
//
// Per slot and per reader of it, four cases:
//   1. a bare number: what the converter emitted before (a pinned model value or netlist text);
//   2. a band with minimum / nominal / maximum: the same output as the bare nominal (the nominal wins over the midpoint);
//   3. a band with minimum and maximum only: the same output as the bare midpoint, and not that of the bare number;
//   4. an empty band {}: CtasConversionError, reason InvalidDatasheetValue, missing() = the slot's document path.
// Records are the fixtures and examples the other test files use; every value they do not state is a TEST INPUT, marked.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <nlohmann/json.hpp>
#include "CtasConverter.hpp"
#include "CiasCircuitConverter.hpp"

#include <cstdio>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;
using CTAS::CtasConversionError;
using CTAS::CtasConversionReason;
using Paths = std::vector<std::string>;

namespace {
const std::string kEl = "manufacturerInfo.datasheetInfo.electrical.";

json read(const std::string& path) {
    std::ifstream f(path);
    REQUIRE(f.good());
    return json::parse(f);
}
json fixture(const std::string& file) { return read(std::string(CTAS_TEST_FIXTURES) + "/" + file); }
json example(const std::string& file) { return read(std::string(CTAS_TEST_FIXTURES) + "/../../examples/" + file); }
PEAS::Fidelity ds_fid() { return PEAS::Fidelity(PEAS::Fidelity::Origin::DATASHEET); }
std::string emit(const json& leaf) {
    const auto circuit = CIAS::CiasCircuit::from_json(leaf);
    for (const auto& p : CIAS::validate_cias_structure(circuit)) FAIL("CIAS structural problem: " + p);
    return CIAS::CiasCircuitConverter(CIAS::CircuitSimulator::Ngspice).to_subckt(circuit);
}
json& electrical(json& d) { return d["controller"]["manufacturerInfo"]["datasheetInfo"]["electrical"]; }
json& control_law(json& d) { return d["controller"]["manufacturerInfo"]["datasheetInfo"]["controlLaw"]; }
// A model value as text with every digit, so that two outputs compare exactly.
std::string digits(double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.17g", v);
    return buf;
}

// One reader of one slot. `emitted(value)` puts `value` in the slot of the reader's record and returns what the
// converter gives for it: a model value (digits) or the leaf's ngspice netlist.
struct Reader {
    std::string what;       // slot and reader, for the report
    std::string path;       // the document path a refusal names
    double printed;         // the bare number of case 1
    std::string pinned;     // text the output holds for `printed` (the converter's output before the band)
    std::function<std::string(const json&)> emitted;
};

// Each reader runs in a section of its own, so that one reader's failure does not hide the others.
void check_number_or_band(const Reader& r) {
    DYNAMIC_SECTION(r.what) {
        const double lo = 0.8 * r.printed, hi = 1.4 * r.printed, mid = 0.5 * (lo + hi);   // midpoint 1.1 x printed
        // 1. A bare number: the output before the band.
        const std::string number = r.emitted(r.printed);
        CHECK_THAT(number, ContainsSubstring(r.pinned));
        // 2. The nominal of a full band, not its midpoint.
        CHECK(r.emitted({{"minimum", lo}, {"nominal", r.printed}, {"maximum", hi}}) == number);
        // 3. Minimum and maximum only: the midpoint, which is another output than the bare number's.
        CHECK(r.emitted({{"minimum", lo}, {"maximum", hi}}) == r.emitted(mid));
        CHECK(r.emitted({{"minimum", lo}, {"maximum", hi}}) != number);
        // 4. An empty band: typed, naming the slot.
        try {
            r.emitted(json::object());
            FAIL_CHECK("an empty band was accepted");
        } catch (const CtasConversionError& e) {
            CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
            CHECK(e.missing() == Paths{r.path});
        }
    }
}

// ── records and circuits (the same test inputs as test_ctas_datasheet.cpp / test_ctas_ruling216.cpp) ─────────────────

CTAS::CtasContext solver() { CTAS::CtasContext c; c.solverVoltageTolerance = 1e-6; return c; }
// R_T, shunt, drive rails 5 / 0 V. TEST INPUTS.
CTAS::CtasContext circuit(double rt, double rs) {
    CTAS::CtasContext c = solver();
    c.timingResistance = rt;
    c.currentSenseResistance = rs;
    c.driveHigh = 5.0;
    c.driveLow = 0.0;
    return c;
}
// LM3478 record + an R_T oscillator curve, a part-form peakCurrentMode law, its ramp and COMP law. TEST INPUTS, as in
// test_ctas_datasheet.cpp (lm3478_part_form).
json lm3478_part_form() {
    json d = fixture("lm3478.json");
    electrical(d)["oscillator"] = {
        {"programming", "resistor"},
        {"programmingPin", "FA/SD"},
        {"frequencyCurve", {{"xData", {10e3, 40e3, 100e3}}, {"yData", {1e6, 300e3, 120e3}}}}};
    control_law(d) = {{"controlScheme", "peakCurrentMode"}, {"currentSense", {{"pin", "ISEN"}, {"internalGain", 1.0}}}};
    electrical(d)["slopeCompensation"] = {{"source", "internal"},
                                          {"ramp", {{"kind", "perCycle"}, {"amplitude", 0.092}, {"pinCurrentAmplitude", 40e-6}}}};
    electrical(d)["controlInput"] = {{"pin", "COMP"}, {"offset", {{"nominal", 1.48 / 1.08}}}, {"gain", {{"nominal", 1.08}}}};
    return d;
}
// LM3478's amplifier as its TAS row states it (the fixture copy predates it): gm 800 uS, 110 uA source, 140 uA sink,
// reference 1.26 V.
json lm3478_gm_amp() {
    json d = fixture("lm3478.json");
    electrical(d)["errorAmplifier"] = {{"type", "transconductance"}, {"transconductance", 0.0008},
                                       {"outputSourceCurrent", 0.00011}, {"outputSinkCurrent", 0.00014}};
    electrical(d)["referenceVoltage"] = {{"minimum", 1.2416}, {"nominal", 1.26}, {"maximum", 1.2843}};
    return d;
}
// TC4420 record + the four gate-driver fields its row does not state. TEST INPUTS: V_IH 2.4 V, V_IL 0.8 V, TTL, 55 ns.
json tc4420_with_test_thresholds() {
    json d = fixture("tc4420.json");
    json& g = electrical(d)["gateDrive"];
    g["inputThresholdHigh"] = 2.4;
    g["inputThresholdLow"] = 0.8;
    g["inputLogic"] = "ttl";
    g["propagationDelay"] = 55e-9;
    return d;
}
// LM5017 (examples/lm5017-cot-integrated-switches.json). TEST INPUTS: Tj 25 degC, R_ON 200 kohm, 1 Mohm off-state
// resistance for both switches (not printed).
CTAS::CtasContext lm5017_circuit() {
    CTAS::CtasContext c = solver();
    c.junctionTemperature = 25.0;
    c.lawProgrammingResistance = 200e3;
    for (const char* i : {"0", "1"})
        c.vendorModelValues[std::string("electrical.integratedPowerStage.switches[") + i + "]#offStateResistance"] = 1e6;
    return c;
}
// LM5117 (examples/lm5117-emulated-current-mode-buck.json) without its gate levels, 200.4 kHz (R_T 25 kohm), 10 mohm shunt.
// TEST INPUTS: 20 ohm for the emptying switch (not printed), 1 ns sampling lag.
json lm5117() {
    json d = example("lm5117-emulated-current-mode-buck.json");
    electrical(d)["gateDrive"].erase("outputLevels");
    return d;
}
CTAS::CtasContext lm5117_circuit() {
    auto c = circuit(25e3, 0.01);
    c.vendorModelValues["controlLaw.currentSense#rampDischargeResistance"] = 20.0;
    c.sampleTimeConstant = 1e-9;
    return c;
}
// LM5175 (examples/lm5175-four-switch-buck-boost.json). TEST INPUTS: C_SLOPE 100 pF, R_MODE 93.1 kohm, dither tied off.
CTAS::CtasContext lm5175_circuit() {
    CTAS::CtasContext c = solver();
    c.timingResistance = 84.5e3;
    c.slopeCapacitance = 100e-12;
    c.modeStrapResistance = 93.1e3;
    c.ditherDisabled = true;
    c.internalErrorAmplifier = true;
    return c;
}

// A reader that sets electrical.<block>.<key> (or electrical.<key> when block is empty) of `base` and lowers the part.
Reader netlist_reader(const std::string& what, const json& base, const std::string& block, const std::string& key,
                      double printed, const std::string& pinned, const CTAS::CtasContext& ctx) {
    return Reader{what, kEl + (block.empty() ? "" : block + ".") + key, printed, pinned, [=](const json& value) {
                      json d = base;
                      (block.empty() ? electrical(d) : electrical(d)[block])[key] = value;
                      return emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx));
                  }};
}
// A reader that sets electrical.errorAmplifier.<key> of `base` and returns one value of the amplifier model.
Reader amplifier_reader(const json& base, const std::string& key, double printed, const std::string& pinned,
                        const std::function<double(const CTAS::ErrorAmplifierModel&)>& field) {
    return Reader{"errorAmplifier." + key, kEl + "errorAmplifier." + key, printed, pinned, [=](const json& value) {
                      json d = base;
                      electrical(d)["errorAmplifier"][key] = value;
                      return digits(field(CTAS::error_amplifier(d)));
                  }};
}
}  // namespace

TEST_CASE("bands: the five errorAmplifier slots take a number or a band (TPS40200 voltage type, LM3478 gm type)",
          "[ctas][bands][erroramp]") {
    const json tps = fixture("tps40200.json");   // 80 dB, 3 MHz
    const json lm = lm3478_gm_amp();
    using M = CTAS::ErrorAmplifierModel;
    // 80 dB is 10^(80/20) = 10,000 V/V.
    check_number_or_band(amplifier_reader(tps, "openLoopGain", 80.0, digits(1e4), [](const M& m) { return m.openLoopGain; }));
    check_number_or_band(amplifier_reader(tps, "gainBandwidth", 3e6, digits(3e6), [](const M& m) { return m.gainBandwidth; }));
    check_number_or_band(amplifier_reader(lm, "transconductance", 0.0008, digits(0.0008), [](const M& m) { return m.transconductance; }));
    check_number_or_band(amplifier_reader(lm, "outputSourceCurrent", 0.00011, digits(0.00011),
                                          [](const M& m) { return m.sourceCurrent.value(); }));
    check_number_or_band(amplifier_reader(lm, "outputSinkCurrent", 0.00014, digits(0.00014),
                                          [](const M& m) { return m.sinkCurrent.value(); }));
}

TEST_CASE("bands: minOffTime and minOnTime take a number or a band (LM5017 constant on-time, integrated switches)",
          "[ctas][bands][ontime]") {
    // The record prints minOffTime 144 ns and no minOnTime. Each is the width of a one-shot: Blank (the minimum off-time)
    // and Mon (the minimum on-time). The second reader of minOnTime, the constantOffTime lowering, calls the same
    // function (printed_time); no record in this repo reaches that lowering, so it has no case of its own here.
    const json lm5017 = example("lm5017-cot-integrated-switches.json");
    check_number_or_band(netlist_reader("minOffTime", lm5017, "", "minOffTime", 1.44e-7, "(V(Blank__tr)>=(1.44e-07))", lm5017_circuit()));
    // TEST INPUT: a 100 ns minimum on-time (the record prints none).
    check_number_or_band(netlist_reader("minOnTime", lm5017, "", "minOnTime", 1e-7, "(V(Mon__tr)>=(1e-07))", lm5017_circuit()));
}

TEST_CASE("bands: gateDrive inputThresholdHigh / inputThresholdLow / propagationDelay take a number or a band (TC4420)",
          "[ctas][bands][gatedriver]") {
    const json tc = tc4420_with_test_thresholds();
    const CTAS::CtasContext none;
    check_number_or_band(netlist_reader("gateDrive.inputThresholdHigh", tc, "gateDrive", "inputThresholdHigh", 2.4,
                                        "V(in,gnd)>(2.4)", none));
    check_number_or_band(netlist_reader("gateDrive.inputThresholdLow", tc, "gateDrive", "inputThresholdLow", 0.8,
                                        "V(gnd,in)>(-0.8)", none));
    // 55 ns pure delay: matched lossless line, Z0 = 1 kohm -> L = 55 uH/m, C = 55 pF/m.
    check_number_or_band(netlist_reader("gateDrive.propagationDelay", tc, "gateDrive", "propagationDelay", 55e-9,
                                        "LTRA(len=1 R=0 L=5.5e-05 C=5.5e-11)", none));
}

// Ruling 215: the schema value `isolatedSingle` (one isolated channel) has no lowering. The converter must refuse it
// with the existing typed reason and name the field, never lower it as a low-side or a high-side driver.
TEST_CASE("gate driver: channelConfiguration isolatedSingle is refused as Unsupported naming the field, not lowered",
          "[ctas][bands][gatedriver][refusal][isolatedsingle]") {
    // Control: the same record with its own value (singleLow) lowers.
    CHECK_NOTHROW(CTAS::ctas_to_cias(tc4420_with_test_thresholds(), ds_fid(), "U2"));
    json d = tc4420_with_test_thresholds();
    electrical(d)["gateDrive"]["channelConfiguration"] = "isolatedSingle";   // TEST INPUT (TC4420 is a low-side driver)
    try {
        CTAS::ctas_to_cias(d, ds_fid(), "U2");
        FAIL("isolatedSingle was lowered");
    } catch (const CtasConversionError& e) {
        CHECK(e.reason() == CtasConversionReason::Unsupported);
        CHECK(e.missing() == Paths{kEl + "gateDrive.channelConfiguration"});
    }
}

TEST_CASE("bands: currentMode.maxThresholdVoltage takes a number or a band in its three readers (pin limit, emulated "
          "sense, four-switch)",
          "[ctas][bands][currentlimit]") {
    // The pin limit of a part-form peakCurrentMode law. TEST INPUT: 156 mV on the LM3478 record (its fixture states none).
    json lm3478 = lm3478_part_form();
    electrical(lm3478)["currentMode"] = json::object();
    check_number_or_band(netlist_reader("currentMode.maxThresholdVoltage, pin limit", lm3478, "currentMode",
                                        "maxThresholdVoltage", 0.156, "(V(isenseP,isenseM)-(0.156))/(1e-06)", circuit(40e3, 0.05)));
    // The emulated sense: the limit at the sum is internalGain 10 x 0.12 V = 1.2 V (LM5117 record).
    check_number_or_band(netlist_reader("currentMode.maxThresholdVoltage, emulated sense", lm5117(), "currentMode",
                                        "maxThresholdVoltage", 0.12, "(V(sum,0)-(1.2))/(1e-06)", lm5117_circuit()));
    // The four-switch buck-boost (LM5175 record: 170 mV).
    check_number_or_band(netlist_reader("currentMode.maxThresholdVoltage, four-switch", example("lm5175-four-switch-buck-boost.json"),
                                        "currentMode", "maxThresholdVoltage", 0.17, "(V(csP,csM)-(0.17))/(1e-06)", lm5175_circuit()));
}

TEST_CASE("bands: a value that is neither a number nor an object keeps its refusal of before the band",
          "[ctas][bands][refusal]") {
    // errorAmplifier and the two times: a string is MissingDatasheetField naming the slot, as before.
    json d = fixture("tps40200.json");
    electrical(d)["errorAmplifier"]["gainBandwidth"] = "3 MHz";
    try {
        CTAS::error_amplifier(d);
        FAIL("a string was accepted");
    } catch (const CtasConversionError& e) {
        CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
        CHECK(e.missing() == Paths{kEl + "errorAmplifier.gainBandwidth"});
    }
    d = example("lm5017-cot-integrated-switches.json");
    electrical(d)["minOffTime"] = "144 ns";
    try {
        CTAS::ctas_to_cias(d, ds_fid(), "U1", lm5017_circuit());
        FAIL("a string was accepted");
    } catch (const CtasConversionError& e) {
        CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
        CHECK(e.missing() == Paths{kEl + "minOffTime"});
    }
}

// Rulings 256 to 258 (2027-01-01): facts no lowering reads yet are refused by the readers they would change, never ignored.
TEST_CASE("an inverse control pin, a switching-stop level and a sense limit per slope are refused, typed",
          "[ctas][ruling256][refusal]") {
    const std::string kElectrical = "manufacturerInfo.datasheetInfo.electrical.";
    auto refused = [](const json& d, const CTAS::CtasContext& ctx, const std::string& path) {
        INFO(path);
        try {
            CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx);
            FAIL_CHECK("accepted");
        } catch (const CtasConversionError& e) {
            CHECK(e.reason() == CtasConversionReason::Unsupported);
            CHECK(e.missing() == Paths{path});
        }
    };
    const json part = example("lm5175-four-switch-buck-boost.json");
    json d = part;
    electrical(d)["controlInput"]["polarity"] = "direct";
    CHECK(CTAS::ctas_to_cias(d, ds_fid(), "U1", lm5175_circuit()) == CTAS::ctas_to_cias(part, ds_fid(), "U1", lm5175_circuit()));
    electrical(d)["controlInput"]["polarity"] = "inverse";
    refused(d, lm5175_circuit(), kElectrical + "controlInput.polarity");

    d = part;
    for (auto& u : electrical(d)["uvlo"])
        if (u.at("side") == "input") u["switchingStopThreshold"] = 2.45;   // TEST INPUT
    refused(d, lm5175_circuit(), kElectrical + "uvlo[side=input].switchingStopThreshold");

    const json points = json::array({{{"voltage", {{"nominal", 0.16}}}, {"slewRate", 5e4}},
                                     {{"voltage", {{"nominal", 0.17}}}, {"slewRate", 2e5}}});   // TEST INPUTS
    auto with_points = [&](json r) {
        electrical(r)["currentMode"].erase("maxThresholdVoltage");
        electrical(r)["currentMode"]["maxThresholdPoints"] = points;
        return r;
    };
    json lm3478 = lm3478_part_form();
    electrical(lm3478)["currentMode"] = json::object();
    refused(with_points(lm3478), circuit(40e3, 0.05), kElectrical + "currentMode.maxThresholdPoints");   // pin limit
    refused(with_points(lm5117()), lm5117_circuit(), kElectrical + "currentMode.maxThresholdPoints");    // emulated sense
    refused(with_points(part), lm5175_circuit(), kElectrical + "currentMode.maxThresholdPoints");        // four-switch
}

TEST_CASE("oscillator.outputFrequencyDivider: 1 changes nothing, 2 is refused (the clock would run at twice f_SW)",
          "[ctas][ruling263][refusal]") {
    const json part = lm3478_part_form();
    const CTAS::CtasContext ctx = circuit(40e3, 0.05);
    json d = part;
    electrical(d)["oscillator"]["outputFrequencyDivider"] = 1;
    const auto clock = CTAS::oscillator_clock(part, ctx);
    REQUIRE(clock);
    REQUIRE(CTAS::oscillator_clock(d, ctx));
    CHECK(CTAS::oscillator_clock(d, ctx)->frequency == clock->frequency);
    electrical(d)["oscillator"]["outputFrequencyDivider"] = 2;
    try {
        CTAS::oscillator_clock(d, ctx);
        FAIL_CHECK("accepted");
    } catch (const CtasConversionError& e) {
        CHECK(e.reason() == CtasConversionReason::Unsupported);
        CHECK(e.missing() == Paths{"manufacturerInfo.datasheetInfo.electrical.oscillator.outputFrequencyDivider"});
    }
}
