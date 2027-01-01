// Alf ruling 216 (2026-12-22, ABT #3049): the CTAS converter follows the schema additions of CTAS 20179c7.
//   1. integratedSwitch.role 'clamp' (refused, typed, until a clamp leaf exists) and switches[].inputPin;
//   2. switches[].semiconductorRef beside onResistancePoints (lowered from the rows, the ref not read);
//   3. controlLaw.rippleSource 'selectedByModePin' (the level the circuit ties electrical.modePin to, openLevel for an
//      open pin);
//   4. onTimeLaw outputOverInputAtSwitchingFrequency, outputVoltageFrom 'regulationSetpoint', printedPoints not simulated;
//   5. oscillator validRange.notPrinted (computed, labelled), inverseRPlusConstant, fixed-only pinSelection.
// Every refusal is asserted on its reason enum and the document / context paths it names.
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
using Paths = std::vector<std::string>;
using Level = CTAS::CtasContext::ModePinLevel;

namespace {
const std::string kDs = "manufacturerInfo.datasheetInfo.";
const std::string kEl = kDs + "electrical.";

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
json& electrical(json& d) { return d["controller"]["manufacturerInfo"]["datasheetInfo"]["electrical"]; }
json& control_law(json& d) { return d["controller"]["manufacturerInfo"]["datasheetInfo"]["controlLaw"]; }
std::set<std::string> ports(const json& leaf) {
    std::set<std::string> out;
    for (const auto& p : leaf.at("ports")) out.insert(p.at("name").get<std::string>());
    return out;
}

// Circuit values for the integrated-switch examples. TEST INPUTS: Tj 25 degC, 1 Mohm off-state resistance for every
// switch (no sheet prints it), the solver tolerance; R_ON 200 kohm for LM5017's inverseInput law.
CTAS::CtasContext switches_circuit(size_t count) {
    CTAS::CtasContext c;
    c.solverVoltageTolerance = 1e-6;
    c.junctionTemperature = 25.0;
    c.lawProgrammingResistance = 200e3;
    for (size_t i = 0; i < count; ++i)
        c.vendorModelValues["electrical.integratedPowerStage.switches[" + std::to_string(i) + "]#offStateResistance"] = 1e6;
    return c;
}
const std::string kSw = kEl + "integratedPowerStage.switches";
}  // namespace

// ── 1. clamp role, inputPin ──────────────────────────────────────────────────────────────────────────────────────

TEST_CASE("ruling 216: a clamp switch (LMG2610 high side) is refused Unsupported on its role, never lowered as synchronous",
          "[ctas][ruling216][clamp]") {
    const json d = example("lmg2610-acf-half-bridge.json");
    const auto e = typed_error([&] { CTAS::integrated_switches(d, switches_circuit(2)); });
    INFO(e.what());
    CHECK(e.reason() == CtasConversionReason::Unsupported);
    CHECK(e.missing() == Paths{kSw + "[1].role"});
}

TEST_CASE("ruling 251: a resonant half-bridge switch is refused Unsupported on its role, never lowered as main or synchronous",
          "[ctas][ruling251][halfbridge]") {
    // TEST INPUT: LM5017's two switches with the half-bridge roles in place of main / synchronous, in both orders.
    for (const bool highFirst : {true, false}) {
        json d = example("lm5017-cot-integrated-switches.json");
        json& sws = electrical(d)["integratedPowerStage"]["switches"];
        REQUIRE(sws.size() == 2);
        sws[0]["role"] = highFirst ? "halfBridgeHigh" : "halfBridgeLow";
        sws[1]["role"] = highFirst ? "halfBridgeLow" : "halfBridgeHigh";
        const auto e = typed_error([&] { CTAS::integrated_switches(d, switches_circuit(2)); });
        INFO(e.what());
        CHECK(e.reason() == CtasConversionReason::Unsupported);
        CHECK(e.missing() == Paths{kSw + "[0].role"});
    }
}

TEST_CASE("ruling 255: a controller with a PFC and a DC/DC stage in one chip is refused Unsupported by every reader",
          "[ctas][ruling255][stages]") {
    const json d = example("fan6920mr-pfc-and-quasi-resonant-flyback.json");
    const Paths stages{kDs + "stages"};
    const auto lowered = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "u1"); });
    CHECK(lowered.reason() == CtasConversionReason::Unsupported);
    CHECK(lowered.missing() == stages);
    const auto switches = typed_error([&] { CTAS::integrated_switches(d, switches_circuit(1)); });
    CHECK(switches.reason() == CtasConversionReason::Unsupported);
    CHECK(switches.missing() == stages);
    const auto law = typed_error([&] { CTAS::law_programming(d); });
    CHECK(law.reason() == CtasConversionReason::Unsupported);
    CHECK(law.missing() == stages);
}

TEST_CASE("ruling 216: switches[].inputPin is read into the model; absent, it stays empty", "[ctas][ruling216][clamp]") {
    const json d = example("lmg3624-gan-power-stage.json");
    const auto sws = CTAS::integrated_switches(d, switches_circuit(1));
    REQUIRE(sws.size() == 1);
    CHECK(sws[0].role == CTAS::IntegratedSwitchModel::Role::Main);
    CHECK(sws[0].inputPin == "IN");
    for (const auto& s : CTAS::integrated_switches(example("lm5017-cot-integrated-switches.json"), switches_circuit(2)))
        CHECK(s.inputPin.empty());
}

// ── 2. semiconductorRef beside the printed rows ──────────────────────────────────────────────────────────────────

TEST_CASE("ruling 216: a switch with a semiconductorRef is lowered from its own R_DS(on) rows; a ref alone is Unsupported",
          "[ctas][ruling216][semiconductorref]") {
    const json d = example("lmg3624-gan-power-stage.json");   // ref + rows 155 mohm at 25 degC, 276 mohm at 125 degC
    auto c = switches_circuit(1);
    CHECK_THAT(CTAS::integrated_switches(d, c).at(0).onResistance, WithinRel(0.155, 1e-12));
    c.junctionTemperature = 75.0;   // halfway: (0.155 + 0.276) / 2
    CHECK_THAT(CTAS::integrated_switches(d, c).at(0).onResistance, WithinRel(0.2155, 1e-12));
    json noRows = d;
    electrical(noRows)["integratedPowerStage"]["switches"][0].erase("onResistancePoints");
    const auto e = typed_error([&] { CTAS::integrated_switches(noRows, switches_circuit(1)); });
    CHECK(e.reason() == CtasConversionReason::Unsupported);
    CHECK(e.missing() == Paths{kSw + "[0].semiconductorRef"});
}

// ── 3. ripple source selected by the mode pin ────────────────────────────────────────────────────────────────────

namespace {
// LM5017 (a lowered COT part with integrated switches) with LM5161-Q1's FPWM mode pin and rippleSource
// 'selectedByModePin', both copied from examples/lm5161-q1-cot-fpwm-ripple.json (SNVSAF9A p16 Table 2). TEST INPUT: the
// combination; LM5161-Q1 itself stops one step earlier (its record states no feedbackReference).
json fpwm_part(bool openLevel = true) {
    json d = example("lm5017-cot-integrated-switches.json");
    json lm5161 = example("lm5161-q1-cot-fpwm-ripple.json");
    electrical(d)["modePin"] = electrical(lm5161).at("modePin");
    electrical(d)["modePin"]["pin"] = "UVLO";   // a pin LM5017's record lists (TEST INPUT)
    if (!openLevel) electrical(d)["modePin"].erase("openLevel");
    control_law(d)["rippleSource"] = control_law(lm5161).at("rippleSource");
    REQUIRE(control_law(d)["rippleSource"] == "selectedByModePin");
    return d;
}
CTAS::CtasContext at_level(std::optional<Level> l) {
    auto c = switches_circuit(2);
    c.modePinLevel = l;
    return c;
}
}  // namespace

TEST_CASE("ruling 216: FPWM high selects external ripple and the part lowers; its forcedPwm level sets the light-load mode",
          "[ctas][ruling216][ripple]") {
    const json d = fpwm_part();
    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U1", at_level(Level::High));
    CHECK_FALSE(emit(leaf).empty());
    // The same leaf as the plain external-ripple part forced to PWM through the context.
    json plain = d;
    control_law(plain)["rippleSource"] = "external";
    auto forced = switches_circuit(2);
    forced.lightLoadMode = CTAS::CtasContext::LightLoadMode::ForcedPwm;
    CHECK(leaf == CTAS::ctas_to_cias(plain, ds_fid(), "U1", forced));
    // Context light-load mode and level agree: fine; disagree: refused, both named.
    auto both = at_level(Level::High);
    both.lightLoadMode = CTAS::CtasContext::LightLoadMode::ForcedPwm;
    CHECK(CTAS::ctas_to_cias(d, ds_fid(), "U1", both) == leaf);
    both.lightLoadMode = CTAS::CtasContext::LightLoadMode::AutoLightLoad;
    const auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", both); });
    CHECK(e.reason() == CtasConversionReason::InvalidCircuitValue);
    CHECK(e.missing() == Paths{"context.lightLoadMode", "context.modePinLevel"});
}

TEST_CASE("ruling 216: FPWM low or open selects the internal ripple (not printed); no level or no openLevel is refused",
          "[ctas][ruling216][ripple]") {
    struct Case { json doc; std::optional<Level> level; CtasConversionReason reason; Paths missing; };
    const Paths internal{"controlLaw#internalRipple"};   // the vendor-model key form (CtasContext::vendorModelValues)
    for (const Case& c : {Case{fpwm_part(), Level::Low, CtasConversionReason::VendorModelValueNotStored, internal},
                          Case{fpwm_part(), Level::Open, CtasConversionReason::VendorModelValueNotStored, internal},
                          Case{fpwm_part(), std::nullopt, CtasConversionReason::MissingCircuitValue, {"context.modePinLevel"}},
                          Case{fpwm_part(false), Level::Open, CtasConversionReason::MissingDatasheetField,
                               {kEl + "modePin.openLevel"}}}) {
        const auto e = typed_error([&] { CTAS::ctas_to_cias(c.doc, ds_fid(), "U1", at_level(c.level)); });
        INFO(e.what());
        CHECK(e.reason() == c.reason);
        CHECK(e.missing() == c.missing);
    }
    // A level that does not state its ripple source cannot select one.
    json d = fpwm_part();
    electrical(d)["modePin"]["levels"][1].erase("rippleSource");
    const auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", at_level(Level::High)); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == Paths{kEl + "modePin.levels[1].rippleSource"});
}

// ── 4. on-time laws ──────────────────────────────────────────────────────────────────────────────────────────────

namespace {
// LM5017 with another on-time law and LM5140-Q1's fixed-only OSC selection (examples/lm5140-q1-fixed-pin-selected.json:
// low 440 kHz, high 2.2 MHz). TEST INPUT: the combination (TPS62903's MODE/S-CONF selection is of the same kind).
json with_law(const json& law, bool oscillator = true) {
    json d = example("lm5017-cot-integrated-switches.json");
    control_law(d)["onTimeLaw"] = law;
    if (oscillator) {
        json lm5140 = example("lm5140-q1-fixed-pin-selected.json");
        electrical(d)["oscillator"] = electrical(lm5140).at("oscillator");
    }
    return d;
}
const json kAtFsw = {{"form", "outputOverInputAtSwitchingFrequency"}, {"inputPin", "VIN"},
                     {"outputVoltageFrom", "regulationSetpoint"}};
const json kDcs = {{"form", "outputOverInput"}, {"k", 450e-9}, {"inputPin", "VIN"},
                   {"outputVoltageFrom", "regulationSetpoint"}};   // TPS62821 p9 Eq. 1, FB only
}  // namespace

TEST_CASE("ruling 216: outputOverInputAtSwitchingFrequency runs at the selected fixed f_SW, V_OUT from the setpoint",
          "[ctas][ruling216][ontime]") {
    const json d = with_law(kAtFsw);
    auto c = switches_circuit(2);
    c.oscillatorSelectTie = CTAS::CtasContext::StrapTie::AnalogGround;   // OSC low: 440 kHz
    c.regulatedOutputVoltage = 3.3;
    CHECK_THAT(*CTAS::steady_state_switching_frequency(d, c, 12.0, 3.3), WithinRel(440e3, 1e-12));
    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U1", c);
    const std::string net = emit(leaf);
    INFO(net);
    CHECK_THAT(net, ContainsSubstring("*(440000)"));   // rate V(tonIn) x f_SW
    CHECK_THAT(net, ContainsSubstring("-(3.3)"));      // end level V_OUT
    CHECK(ports(leaf).count("tonIn") == 1);
    CHECK(ports(leaf).count("tonOut") == 0);
    c.oscillatorSelectTie = CTAS::CtasContext::StrapTie::BiasSupply;     // OSC high: 2.2 MHz
    CHECK_THAT(*CTAS::steady_state_switching_frequency(d, c, 12.0, 3.3), WithinRel(2.2e6, 1e-12));
    CHECK_THAT(emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", c)), ContainsSubstring("*(2200000)"));
    // The pins the caller wires: VIN only.
    for (const auto& [pin, port] : CTAS::integrated_pin_ports(d)) CHECK(port != "tonOut");
}

TEST_CASE("ruling 216: an f_SW law without its tie, oscillator or setpoint is refused and named", "[ctas][ruling216][ontime]") {
    auto c = switches_circuit(2);
    c.regulatedOutputVoltage = 3.3;
    auto e = typed_error([&] { CTAS::ctas_to_cias(with_law(kAtFsw), ds_fid(), "U1", c); });
    CHECK(e.reason() == CtasConversionReason::MissingCircuitValue);
    CHECK(e.missing() == Paths{"context.oscillatorSelectTie"});
    c.oscillatorSelectTie = CTAS::CtasContext::StrapTie::AnalogGround;
    e = typed_error([&] { CTAS::ctas_to_cias(with_law(kAtFsw, false), ds_fid(), "U1", c); });
    CHECK(e.reason() == CtasConversionReason::MissingDatasheetField);
    CHECK(e.missing() == Paths{kEl + "oscillator"});
    c.regulatedOutputVoltage.reset();
    e = typed_error([&] { CTAS::ctas_to_cias(with_law(kAtFsw), ds_fid(), "U1", c); });
    CHECK(e.reason() == CtasConversionReason::MissingCircuitValue);
    CHECK(e.missing() == Paths{"context.regulatedOutputVoltage"});
}

TEST_CASE("ruling 216: outputOverInput with outputVoltageFrom regulationSetpoint ends the on-time at the setpoint, no tonOut",
          "[ctas][ruling216][ontime]") {
    const json d = with_law(kDcs, false);
    auto c = switches_circuit(2);
    c.regulatedOutputVoltage = 1.8;
    const json leaf = CTAS::ctas_to_cias(d, ds_fid(), "U1", c);
    const std::string net = emit(leaf);
    INFO(net);
    CHECK_THAT(net, ContainsSubstring("-(1.8)"));
    CHECK(ports(leaf).count("tonOut") == 0);
    CHECK_THAT(*CTAS::steady_state_switching_frequency(d, c, 5.0, 1.8), WithinRel(1.0 / 450e-9, 1e-12));
    for (const auto& [pin, port] : CTAS::integrated_pin_ports(d)) CHECK(port != "tonOut");
    c.regulatedOutputVoltage.reset();
    const auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", c); });
    CHECK(e.reason() == CtasConversionReason::MissingCircuitValue);
    CHECK(e.missing() == Paths{"context.regulatedOutputVoltage"});
}

TEST_CASE("ruling 216: printedPoints are never simulated (LM5017 with and without its EC rows gives one leaf)",
          "[ctas][ruling216][ontime]") {
    const json d = example("lm5017-cot-integrated-switches.json");
    REQUIRE(d.at("controller").at("manufacturerInfo").at("datasheetInfo").at("controlLaw").at("onTimeLaw").contains("printedPoints"));
    json bare = d;
    control_law(bare)["onTimeLaw"].erase("printedPoints");
    const auto c = switches_circuit(2);
    CHECK(CTAS::ctas_to_cias(d, ds_fid(), "U1", c) == CTAS::ctas_to_cias(bare, ds_fid(), "U1", c));
}

// ── 5. oscillator ────────────────────────────────────────────────────────────────────────────────────────────────

namespace {
json with_oscillator(const json& osc) {
    json d = example("lm5140-q1-fixed-pin-selected.json");
    electrical(d)["oscillator"] = osc;
    return d;
}
CTAS::CtasContext rt(double r) { CTAS::CtasContext c; c.timingResistance = r; return c; }
}  // namespace

TEST_CASE("ruling 216: an equation with validRange notPrinted is computed and labelled FrequencyRangeNotPrinted (TPS23730)",
          "[ctas][ruling216][oscillator]") {
    // TPS23730 SLVSE09 p25: R_FRS[kohm] = 15000 / f_SW[kHz] -> f = 1.5e10 / R; at 60.4 kohm 248.3 kHz (p8: 223 / 248 / 273).
    const json d = with_oscillator({{"programming", "resistor"}, {"programmingPin", "RT"},
                                    {"frequencyEquation", {{"form", "inverseR"}, {"k", 1.5e10},
                                                           {"validRange", {{"notPrinted", true}}}}}});
    const auto clock = CTAS::oscillator_clock(d, rt(60.4e3));
    REQUIRE(clock.has_value());
    CHECK_THAT(clock->frequency, WithinRel(1.5e10 / 60.4e3, 1e-12));
    REQUIRE(clock->rangeStatus.has_value());
    CHECK(*clock->rangeStatus == CTAS::FrequencyRangeStatus::FrequencyRangeNotPrinted);
}

TEST_CASE("ruling 216: inverseRPlusConstant f = k/R + f0 (LM73605-Q1 Eq.13: 351 kHz at 115 kohm); f <= 0 is refused",
          "[ctas][ruling216][oscillator]") {
    // k = 1e6 / 2.675e-5 = 3.738e10 Hz ohm, f0 = 0.0007 / 2.675e-5 kHz = +26.17 kHz. TEST INPUT: validRange 200 kHz .. 2.5 MHz.
    json eq = {{"form", "inverseRPlusConstant"}, {"k", 3.738e10}, {"f0", 26.17e3},
               {"validRange", {{"minimum", 200e3}, {"maximum", 2.5e6}}}};
    const json d = with_oscillator({{"programming", "resistor"}, {"programmingPin", "RT"}, {"frequencyEquation", eq}});
    const auto clock = CTAS::oscillator_clock(d, rt(115e3));
    REQUIRE(clock.has_value());
    CHECK_THAT(clock->frequency, WithinRel(3.738e10 / 115e3 + 26.17e3, 1e-12));
    CHECK(std::abs(clock->frequency - 351e3) < 1e3);   // the printed 350 kHz typical, to the law's precision
    CHECK(*clock->rangeStatus == CTAS::FrequencyRangeStatus::Within);
    eq["f0"] = -400e3;   // TEST INPUT: a negative offset larger than k/R
    eq["validRange"] = {{"notPrinted", true}};
    const auto e = typed_error([&] {
        CTAS::oscillator_clock(with_oscillator({{"programming", "resistor"}, {"programmingPin", "RT"}, {"frequencyEquation", eq}}),
                               rt(115e3));
    });
    CHECK(e.reason() == CtasConversionReason::NoFrequencySolution);
    CHECK(e.missing() == Paths{kEl + "oscillator.frequencyEquation", "context.timingResistance"});
}

TEST_CASE("ruling 216: a fixed-only pinSelection (LM5140-Q1 OSC) runs at the selected setting's frequency, tie required",
          "[ctas][ruling216][oscillator]") {
    const json d = example("lm5140-q1-fixed-pin-selected.json");
    CTAS::CtasContext c;
    c.oscillatorSelectTie = CTAS::CtasContext::StrapTie::AnalogGround;
    CHECK_THAT(*CTAS::oscillator_frequency(d, c), WithinRel(440e3, 1e-12));
    c.oscillatorSelectTie = CTAS::CtasContext::StrapTie::BiasSupply;
    CHECK_THAT(*CTAS::oscillator_frequency(d, c), WithinRel(2.2e6, 1e-12));
    const auto e = typed_error([&] { CTAS::oscillator_frequency(d, CTAS::CtasContext{}); });
    CHECK(e.reason() == CtasConversionReason::MissingCircuitValue);
    CHECK(e.missing() == Paths{"context.oscillatorSelectTie"});
}
