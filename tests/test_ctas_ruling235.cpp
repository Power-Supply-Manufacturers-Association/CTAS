// Alf ruling 235 (2026-12-26): slopeCompensation.ramp kind pinCurrentPerCycle, a ramp CURRENT of fixed size per clock period
// out of a pin of its own (LM5045 SNVS699I p9: I_SLOPE "Peak of RAMP current" 100 uA typ; p13 block diagram: the slope-comp
// ramp generator is fed by CLK only; p17 6.3.10: "a current source ramping from 0 to 100 uA, at the frequency set by the RT
// resistor"; p23 Eq 5: R_SLOPE = V_OUT R_CS / (L F_OSC I_SLOPE N_TR), so the ramp voltage rises at I_SLOPE F_OSC R_SLOPE).
//
// Input: tests/fixtures/lm5045.json, an exact copy of TAS 2446232 data/controllers.ndjson line 882 (LM5045). TEST INPUTS,
// added here and not part data (the row states none of them yet): the ramp as the sheet prints it {pinCurrentPerCycle, SLOPE,
// 100 uA}, source external (ruling 235 Q2); controlLaw peakCurrentMode with currentSense {pin RAMP, internalGain 1} (RAMP is
// the PWM comparator input, p16 6.3.9); electrical.controlInput {COMP, offset 0, gain 1}; a fixed 400 kHz oscillator (the
// sheets' running example; the real part sets it with RT). The lowering reads no circuit value for this ramp.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <nlohmann/json.hpp>
#include "CtasConverter.hpp"
#include "CiasCircuitConverter.hpp"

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
using Paths = std::vector<std::string>;

namespace {
const std::string kDs = "manufacturerInfo.datasheetInfo.";
const std::string kRamp = kDs + "electrical.slopeCompensation.ramp";

json read(const std::string& path) {
    std::ifstream f(path);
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
json& datasheet(json& d) { return d["controller"]["manufacturerInfo"]["datasheetInfo"]; }
json& electrical(json& d) { return datasheet(d)["electrical"]; }
std::set<std::string> ports(const json& leaf) {
    std::set<std::string> s;
    for (const auto& p : leaf.at("ports")) s.insert(p.at("name").get<std::string>());
    return s;
}
bool on_net(const json& leaf, const std::string& net, const std::string& comp, const std::string& pin) {
    for (const auto& c : leaf.at("connections"))
        if (c.at("name") == net)
            for (const auto& e : c.at("endpoints"))
                if (e.value("component", "") == comp && e.value("pin", "") == pin) return true;
    return false;
}

const json kPcc = {{"kind", "pinCurrentPerCycle"}, {"pin", "SLOPE"}, {"pinCurrentAmplitude", 1e-4}};
// The LM5045 row + the TEST INPUTS of the header.
json lm5045(const json& ramp = kPcc) {
    json d = read(std::string(CTAS_TEST_FIXTURES) + "/lm5045.json");
    REQUIRE(d.at("controller").at("manufacturerInfo").at("reference") == "LM5045");
    datasheet(d)["controlLaw"] = {{"controlScheme", "peakCurrentMode"}, {"currentSense", {{"pin", "RAMP"}, {"internalGain", 1.0}}}};
    electrical(d)["controlInput"] = {{"pin", "COMP"}, {"offset", {{"nominal", 0.0}}}, {"gain", {{"nominal", 1.0}}}};
    electrical(d)["oscillator"] = {{"programming", "fixed"}, {"fixedFrequency", {{"nominal", 400e3}}}};
    electrical(d)["slopeCompensation"] = {{"source", "external"}, {"ramp", ramp}};
    return d;
}
// Gate rails and the shunt are circuit values (TEST INPUTS: 10 V / 0 V, 150 mohm, the sheet's Eq 5 example R_CS).
CTAS::CtasContext circuit() {
    CTAS::CtasContext c;
    c.solverVoltageTolerance = 1e-6;
    c.currentSenseResistance = 0.15;
    c.driveHigh = 10.0;
    c.driveLow = 0.0;
    return c;
}
}  // namespace

TEST_CASE("ruling 235: LM5045's SLOPE pin sources 0 to 100 uA over each 400 kHz clock period on its own port pair, "
          "ungated, with nothing at the comparator",
          "[ctas][ruling235][slope]") {
    const json d = lm5045();
    REQUIRE(CTAS::slope_ramp(d).has_value());
    const CTAS::SlopeRamp r = *CTAS::slope_ramp(d);
    CHECK(r.kind == CTAS::SlopeRamp::Kind::PinCurrentPerCycle);
    CHECK(r.pin == "SLOPE");
    REQUIRE(r.pinCurrentAmplitude.has_value());
    CHECK(*r.pinCurrentAmplitude == 1e-4);

    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U1", circuit());
    const std::string net = emit(leaf);
    // Its own port pair: SLOPE and the controller's analog ground, next to the current-sense pair.
    CHECK(ports(leaf) == std::set<std::string>{"errP", "errM", "isenseP", "isenseM", "gate", "slopeCurrentP", "slopeCurrentM"});
    // The unit sawtooth on the clock: 0 at the clock edge, 1 at the end of the 2.5 us period.
    CHECK_THAT(net, ContainsSubstring("VSlope slopeP 0 PULSE(0 1 0 "));
    CHECK_THAT(net, ContainsSubstring(" 2.5e-06)"));
    // 100 uA per V of it, out of slopeCurrentP (slopeCurrentM -> slopeCurrentP), and no PWM-latch factor: ungated.
    CHECK_THAT(net, ContainsSubstring("GPinRamp slopeCurrentM slopeCurrentP slopeP 0 0.0001\n"));
    CHECK(on_net(leaf, "slopeCurrentP", "PinRamp", "cs"));
    CHECK(on_net(leaf, "slopeCurrentM", "PinRamp", "ref"));
    CHECK_FALSE(on_net(leaf, "isenseP", "PinRamp", "cs"));
    CHECK_FALSE(on_net(leaf, "isenseM", "PinRamp", "ref"));
    CHECK_FALSE(on_net(leaf, "pwm", "PinRamp", "q"));
    // The part adds no voltage at the comparator: the sense term is the RAMP pin alone.
    CHECK_THAT(net, ContainsSubstring("BSense sense errM V=(0)+((1)*V(isenseP,isenseM))/(1)\n"));
    CHECK_THAT(net, !ContainsSubstring("V(slopeP,0))/(1)"));
    // The rise rate is the clock's: 100 uA x 400 kHz = 40 A/s, 66.8 mV/us across the sheet's R_SLOPE 1.67 kohm. The leaf
    // follows the clock and reads no resistor: 200 kHz doubles the period and keeps the 100 uA end value.
    CHECK_THAT(1e-4 * 400e3 * 1.67e3, WithinRel(66.8e3, 1e-12));
    json slow = lm5045();
    electrical(slow)["oscillator"]["fixedFrequency"]["nominal"] = 200e3;
    const std::string slowNet = emit(CTAS::ctas_to_cias(slow, ds_fid(), "U1", circuit()));
    CHECK_THAT(slowNet, ContainsSubstring(" 5e-06)"));
    CHECK_THAT(slowNet, ContainsSubstring("GPinRamp slopeCurrentM slopeCurrentP slopeP 0 0.0001\n"));
    // The amplitude is the record's: 50 uA (TEST INPUT) halves the gain.
    json half = kPcc;
    half["pinCurrentAmplitude"] = 5e-5;
    CHECK_THAT(emit(CTAS::ctas_to_cias(lm5045(half), ds_fid(), "U1", circuit())),
               ContainsSubstring("GPinRamp slopeCurrentM slopeCurrentP slopeP 0 5e-05\n"));
}

TEST_CASE("ruling 235: a pinCurrentPerCycle ramp is refused, typed and named, when a field is missing or contradicts the law",
          "[ctas][ruling235][slope][refusal]") {
    struct Case { std::string what; json ramp; CtasConversionReason reason; Paths paths; };
    auto without = [](const char* k) { json r = kPcc; r.erase(k); return r; };
    auto with = [](const char* k, json v) { json r = kPcc; r[k] = v; return r; };
    for (const Case& c : {
             Case{"no pin", without("pin"), CtasConversionReason::MissingBehavioralField, {kRamp + ".pin"}},
             Case{"empty pin", with("pin", ""), CtasConversionReason::MissingBehavioralField, {kRamp + ".pin"}},
             Case{"no amplitude", without("pinCurrentAmplitude"), CtasConversionReason::MissingBehavioralField, {kRamp + ".pinCurrentAmplitude"}},
             Case{"amplitude 0", with("pinCurrentAmplitude", 0.0), CtasConversionReason::InvalidBehavioralValue, {kRamp + ".pinCurrentAmplitude"}},
             Case{"amplitude -100 uA", with("pinCurrentAmplitude", -1e-4), CtasConversionReason::InvalidBehavioralValue, {kRamp + ".pinCurrentAmplitude"}},
             Case{"amplitude {nominal}", with("pinCurrentAmplitude", {{"nominal", 1e-4}}), CtasConversionReason::MissingBehavioralField, {kRamp + ".pinCurrentAmplitude"}},
             Case{"pin is the current-sense pin", with("pin", "RAMP"), CtasConversionReason::InvalidDatasheetValue,
                  {kRamp + ".pin", kDs + "controlLaw.currentSense.pin"}}}) {
        INFO(c.what);
        const auto e = typed_error([&] { CTAS::ctas_to_cias(lm5045(c.ramp), ds_fid(), "U1", circuit()); });
        CHECK(e.reason() == c.reason);
        CHECK(e.missing() == c.paths);
    }
}

TEST_CASE("ruling 235: the ramp current needs an external shunt's current sense, not an emulated or an internal sense",
          "[ctas][ruling235][slope][refusal]") {
    // Emulated current (TEST INPUT: rampPin CS on the LM5045 law and the 0.75 V current limit the emulated sense needs, with
    // the emulated sense's context values).
    json emu = lm5045();
    datasheet(emu)["controlLaw"]["currentSense"]["rampPin"] = "CS";
    electrical(emu)["currentMode"] = {{"maxThresholdVoltage", 0.75}};
    auto ctx = circuit();
    ctx.sampleTimeConstant = 1e-8;
    ctx.vendorModelValues["controlLaw.currentSense#rampDischargeResistance"] = 1e3;
    auto e = typed_error([&] { CTAS::ctas_to_cias(emu, ds_fid(), "U1", ctx); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == Paths{kRamp + ".kind", kDs + "controlLaw.currentSense.rampPin"});
    CHECK_THAT(e.what(), ContainsSubstring("pinCurrentPerCycle"));

    // Internal sense: LM5017's switches under a peak-current law sensing its main switch at 1 ohm, a fixed 400 kHz clock and
    // the ramp on its SS pin. All TEST INPUTS: the refusal is about the sense.
    json in = read(std::string(CTAS_TEST_FIXTURES) + "/../../examples/lm5017-cot-integrated-switches.json");
    datasheet(in)["controlLaw"] = {{"controlScheme", "peakCurrentMode"}, {"currentSense", {{"switch", "main"}, {"transresistance", 1.0}}}};
    electrical(in)["oscillator"] = {{"programming", "fixed"}, {"fixedFrequency", {{"nominal", 400e3}}}};
    electrical(in)["controlInput"] = {{"pin", "FB"}, {"offset", {{"nominal", 0.0}}}, {"gain", {{"nominal", 1.0}}}};
    electrical(in)["slopeCompensation"] = {{"source", "external"}, {"ramp", kPcc}};
    electrical(in)["slopeCompensation"]["ramp"]["pin"] = "SS";
    CTAS::CtasContext ic;
    ic.solverVoltageTolerance = 1e-6;
    ic.junctionTemperature = 25.0;
    ic.lawProgrammingResistance = 200e3;
    for (const char* i : {"0", "1"})
        ic.vendorModelValues[std::string("electrical.integratedPowerStage.switches[") + i + "]#offStateResistance"] = 1e6;
    e = typed_error([&] { CTAS::ctas_to_cias(in, ds_fid(), "U1", ic); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == Paths{kRamp + ".kind"});
}
