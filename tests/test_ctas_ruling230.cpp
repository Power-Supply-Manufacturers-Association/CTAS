// Alf ruling 230 (2026-12-26): slopeCompensation.ramp kind currentRampByResistor, a ramp CURRENT out of the current-sense pin
// that reaches k / R(programmingPin) at the end of the onOffTimeR oscillator's on-time (UCC2897A SLUS829G p14 8.3.1.7-8.3.1.8,
// p32 Eq 27: dI_S/dt = 5 x 2 V / (t_ON x R_SLOPE), so k = 10 V; t_ON from p13 Eq 2).
//
// Input: examples/ucc2897a-active-clamp-forward.json (the UCC2897A record with the ruling-230 ramp). TEST INPUT, added here and
// not part data: electrical.controlInput {FB, offset 0, gain 1}; the record does not state the COMP law yet, and the lowering
// refuses a direct-sense part without it.
// Circuit: PMP9720 (TIDU539 netlist): R_SLOPE R15 100 kohm, R_ON R19 57.6 kohm, R_OFF R22 75.0 kohm, R_DEL R14 10.0 kohm,
// R_F R10 1.00 kohm. Hand values: t_DEL = 11.1e-12 x 10e3 + 15 ns = 126 ns; t_ON = 36.1e-12 x 57.6e3 - t_DEL = 1.95336 us;
// t_OFF = 15e-12 x 75e3 + 170 ns + t_DEL = 1.421 us; T = 3.37436 us; I_peak = 10 V / 100 kohm = 100 uA at t_ON;
// dI/dt = 100 uA / 1.95336 us = 51.19 A/s, i.e. 51.19 mV/us across R_F.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <nlohmann/json.hpp>
#include "CtasConverter.hpp"
#include "CiasCircuitConverter.hpp"

#include <fstream>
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

json example(const std::string& file) {
    std::ifstream f(std::string(CTAS_TEST_FIXTURES) + "/../../examples/" + file);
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
const json& component(const json& leaf, const std::string& name) {
    for (const auto& c : leaf.at("components"))
        if (c.at("name") == name) return c;
    FAIL("the leaf has no component " + name);
    throw std::logic_error("unreachable");
}
bool on_net(const json& leaf, const std::string& net, const std::string& comp, const std::string& pin) {
    for (const auto& c : leaf.at("connections"))
        if (c.at("name") == net)
            for (const auto& e : c.at("endpoints"))
                if (e.value("component", "") == comp && e.value("pin", "") == pin) return true;
    return false;
}

// The UCC2897A record + the TEST INPUT COMP law.
json ucc2897a() {
    json d = example("ucc2897a-active-clamp-forward.json");
    electrical(d)["controlInput"] = {{"pin", "FB"}, {"offset", {{"nominal", 0.0}}}, {"gain", {{"nominal", 1.0}}}};
    return d;
}
// PMP9720's resistors (the shunt value does not reach the ramp; 50 mohm, TEST INPUT).
CTAS::CtasContext pmp9720() {
    CTAS::CtasContext c;
    c.solverVoltageTolerance = 1e-6;
    c.currentSenseResistance = 0.05;
    c.onTimeResistance = 57.6e3;
    c.offTimeResistance = 75e3;
    c.clampDelayProgramming = CTAS::CtasContext::ProgrammedTiming{0, 10e3};
    c.slopeResistance = 100e3;
    return c;
}
constexpr double kTon = 36.1e-12 * 57.6e3 - (11.1e-12 * 10e3 + 15e-9);              // 1.95336 us
constexpr double kPeriod = kTon + (15e-12 * 75e3 + 170e-9 + 11.1e-12 * 10e3 + 15e-9);   // 3.37436 us
// The PinRamp's A per V of the unit sawtooth, read from its expression "(<gain>)*v(s,g)*...".
double pin_ramp_gain(const json& leaf) {
    const std::string e = component(leaf, "PinRamp").at("data").at("behavioral").at("output").at("expression");
    REQUIRE(e.rfind("(", 0) == 0);
    return std::stod(e.substr(1));
}
}  // namespace

TEST_CASE("ruling 230: PMP9720's RSLOPE 100 kohm gives 100 uA out of CS at t_ON 1.953 us, 51.2 mV/us across R_F 1 kohm",
          "[ctas][ruling230][slope]") {
    const json d = ucc2897a();
    const auto ctx = pmp9720();
    REQUIRE(CTAS::slope_ramp(d).has_value());
    const CTAS::SlopeRamp r = *CTAS::slope_ramp(d);
    CHECK(r.kind == CTAS::SlopeRamp::Kind::CurrentRampByResistor);
    CHECK(r.pin == "RSLOPE");
    CHECK(r.k == 10.0);
    CHECK(r.reachedAt == CTAS::SlopeRamp::ReachedAt::OscillatorOnTime);
    const auto o = CTAS::on_off_time_oscillator(d);
    REQUIRE(o.has_value());
    CHECK_THAT(CTAS::on_off_times(d, *o, ctx).onTime, WithinRel(1.95336e-6, 1e-12));

    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U1", ctx);
    const std::string net = emit(leaf);
    // The unit sawtooth, in phase with the clock, over the 3.37436 us period.
    CHECK_THAT(net, ContainsSubstring("VSlope slopeP 0 PULSE(0 1 0 "));
    // (k / R) (T / t_on) = 1e-4 x 3.37436 / 1.95336 = 1.727464471e-4 A per V, x the PWM latch: present only while OUT is on.
    CHECK_THAT(net, ContainsSubstring("BPinRamp isenseM isenseP I=(0.0001727464471)*V(slopeP,0)*"
                                      "min(1,max(0,(V(pwm,0)-0.5)/(1e-06)+0.5))\n"));
    CHECK(on_net(leaf, "pwm", "PinRamp", "q"));
    const double g = pin_ramp_gain(leaf);
    CHECK_THAT(g, WithinRel(10.0 / 100e3 * kPeriod / kTon, 1e-9));
    CHECK_THAT(g * kTon / kPeriod, WithinRel(100e-6, 1e-9));                 // 100 uA at the end of t_ON
    CHECK_THAT(g / kPeriod * 1e3, WithinRel(10.0 / (100e3 * 1.95336e-6) * 1e3, 1e-9));   // 51.19e3 V/s across R_F
    CHECK_THAT(g / kPeriod * 1e3, WithinRel(51.2e3, 2e-3));
    // The part adds no voltage at the comparator: the sense term is the CS pin alone.
    CHECK_THAT(net, ContainsSubstring("BSense sense errM V=(0)+((1)*V(isenseP,isenseM))/(1)\n"));
    // The onOffTimeR clock limits the duty to t_on / T, so the current stops at its k / R.
    CHECK_THAT(net, ContainsSubstring("Vt=0.5788831067 "));
    // The ramp follows R_SLOPE (and nothing else in the leaf moves): 200 kohm halves the gain.
    auto half = ctx;
    half.slopeResistance = 200e3;
    CHECK_THAT(pin_ramp_gain(CTAS::ctas_to_cias(d, ds_fid(), "U1", half)), WithinRel(g / 2.0, 1e-9));
    // ... and t_on: R_ON 40 kohm (t_on 1.318 us) changes the gain by T'/t_on' over T/t_on.
    auto shorter = ctx;
    shorter.onTimeResistance = 40e3;
    const double tOn2 = 36.1e-12 * 40e3 - 126e-9, period2 = tOn2 + (kPeriod - kTon);
    CHECK_THAT(pin_ramp_gain(CTAS::ctas_to_cias(d, ds_fid(), "U1", shorter)), WithinRel(1e-4 * period2 / tOn2, 1e-9));
}

TEST_CASE("ruling 230: a currentRampByResistor ramp is refused, typed and named, when an input it needs is missing",
          "[ctas][ruling230][slope][refusal]") {
    const json d = ucc2897a();
    struct Case { std::string what; CTAS::CtasContext ctx; CtasConversionReason reason; Paths paths; };
    auto noR = pmp9720();
    noR.slopeResistance.reset();
    auto zeroR = pmp9720();
    zeroR.slopeResistance = 0.0;
    auto noRon = pmp9720();
    noRon.onTimeResistance.reset();
    for (const Case& c : {Case{"no R_SLOPE", noR, CtasConversionReason::MissingCircuitValue, {"context.slopeResistance"}},
                          Case{"R_SLOPE 0", zeroR, CtasConversionReason::InvalidCircuitValue, {"context.slopeResistance"}},
                          Case{"no R_ON", noRon, CtasConversionReason::MissingCircuitValue, {"context.onTimeResistance"}}}) {
        INFO(c.what);
        const auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", c.ctx); });
        CHECK(e.reason() == c.reason);
        CHECK(e.missing() == c.paths);
    }
    CHECK_THAT(typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", noR); }).what(), ContainsSubstring("RSLOPE"));

    // The record's own ramp, each field missing or not lowered.
    struct RampCase { std::string what; json ramp; CtasConversionReason reason; Paths paths; };
    const json crr = d.at("controller").at("manufacturerInfo").at("datasheetInfo").at("electrical").at("slopeCompensation").at("ramp");
    auto without = [&](const char* k) { json r = crr; r.erase(k); return r; };
    auto with = [&](const char* k, json v) { json r = crr; r[k] = v; return r; };
    for (const RampCase& c : {RampCase{"no reachedAt", without("reachedAt"), CtasConversionReason::MissingBehavioralField, {kRamp + ".reachedAt"}},
                              RampCase{"reachedAt clockPeriod", with("reachedAt", "clockPeriod"), CtasConversionReason::Unsupported, {kRamp + ".reachedAt"}},
                              RampCase{"no programmingPin", without("programmingPin"), CtasConversionReason::MissingBehavioralField, {kRamp + ".programmingPin"}}}) {
        INFO(c.what);
        json x = d;
        electrical(x)["slopeCompensation"]["ramp"] = c.ramp;
        const auto e = typed_error([&] { CTAS::ctas_to_cias(x, ds_fid(), "U1", pmp9720()); });
        CHECK(e.reason() == c.reason);
        CHECK(e.missing() == c.paths);
    }
    for (const json& r : {without("k"), with("k", 0.0)}) {
        INFO(r.dump());
        json x = d;
        electrical(x)["slopeCompensation"]["ramp"] = r;
        const auto e = typed_error([&] { CTAS::ctas_to_cias(x, ds_fid(), "U1", pmp9720()); });
        CHECK(e.missing() == Paths{kRamp + ".k"});
    }

    // reachedAt oscillatorOnTime needs an on-time: a fixed 300 kHz clock (TEST INPUT) has none.
    json fixed = d;
    electrical(fixed)["oscillator"] = {{"programming", "fixed"}, {"fixedFrequency", {{"nominal", 300e3}}}};
    const auto e = typed_error([&] { CTAS::ctas_to_cias(fixed, ds_fid(), "U1", pmp9720()); });
    CHECK(e.reason() == CtasConversionReason::Unsupported);
    CHECK(e.missing() == Paths{kRamp + ".reachedAt", kDs + "electrical.oscillator.programming"});
}

TEST_CASE("ruling 230: the ramp current needs an external shunt's current-sense pin, not an emulated or an internal sense",
          "[ctas][ruling230][slope][refusal]") {
    // Emulated current (TEST INPUT: rampPin VREF on the UCC2897A record, with the emulated sense's context values).
    json emu = ucc2897a();
    datasheet(emu)["controlLaw"]["currentSense"]["rampPin"] = "VREF";
    auto ctx = pmp9720();
    ctx.sampleTimeConstant = 1e-8;
    ctx.vendorModelValues["controlLaw.currentSense#rampDischargeResistance"] = 1e3;
    auto e = typed_error([&] { CTAS::ctas_to_cias(emu, ds_fid(), "U1", ctx); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == Paths{kRamp + ".kind", kDs + "controlLaw.currentSense.rampPin"});

    // Internal sense: LM5017's switches under a peak-current law sensing its main switch at 1 ohm, with an onOffTimeR clock
    // on RON / UVLO (no output delay) and the ramp on RON's neighbour FB. All TEST INPUTS: the refusal is about the sense.
    json in = example("lm5017-cot-integrated-switches.json");
    datasheet(in)["controlLaw"] = {{"controlScheme", "peakCurrentMode"}, {"currentSense", {{"switch", "main"}, {"transresistance", 1.0}}}};
    electrical(in)["oscillator"] = {{"programming", "resistorPair"}, {"frequencyEquation", {{"form", "onOffTimeR"},
        {"onTime", {{"pin", "RON"}, {"slope", 3.61e-11}, {"offset", 0.0}}},
        {"offTime", {{"pin", "UVLO"}, {"slope", 1.5e-11}, {"offset", 1.7e-7}}}, {"validRange", {{"maximum", 1e6}}}}}};
    electrical(in)["controlInput"] = {{"pin", "FB"}, {"offset", {{"nominal", 0.0}}}, {"gain", {{"nominal", 1.0}}}};
    electrical(in)["slopeCompensation"] = {{"source", "external"}, {"ramp", ucc2897a().at("controller").at("manufacturerInfo").at("datasheetInfo").at("electrical").at("slopeCompensation").at("ramp")}};
    electrical(in)["slopeCompensation"]["ramp"]["programmingPin"] = "FB";
    CTAS::CtasContext ic;
    ic.solverVoltageTolerance = 1e-6;
    ic.junctionTemperature = 25.0;
    ic.lawProgrammingResistance = 200e3;
    for (const char* i : {"0", "1"})
        ic.vendorModelValues[std::string("electrical.integratedPowerStage.switches[") + i + "]#offStateResistance"] = 1e6;
    ic.onTimeResistance = 57.6e3;
    ic.offTimeResistance = 75e3;
    ic.slopeResistance = 100e3;
    e = typed_error([&] { CTAS::ctas_to_cias(in, ds_fid(), "U1", ic); });
    CHECK(e.reason() == CtasConversionReason::InvalidDatasheetValue);
    CHECK(e.missing() == Paths{kRamp + ".kind"});
}
