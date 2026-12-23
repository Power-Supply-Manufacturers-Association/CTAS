// Alf ruling 218 (2026-12-23, ABT #3049): resistor-strapped configuration pins (electrical.configurationPins) and the
// inputOverHeadroom on-time law (TPS62903 SLVSES3A Table 7-1 p10, the AEE law t_ON = k V_IN / (V_IN - V_OUT), k = 100 ns).
//   1. selection: the circuit's strap on MODE/S-CONF picks exactly one printed row (StrapNotListed / AmbiguousStrap
//      otherwise), the row's switchingFrequency or onTimeLaw sets f_SW; a VSET row is Unsupported;
//   2. lowering: the selected row's law and light-load mode reach the leaf.
// Every refusal is asserted on its reason enum and the document / context paths it names.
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
using Strap = CTAS::ConfigurationStrap;

namespace {
const std::string kDs = "manufacturerInfo.datasheetInfo.";
const std::string kEl = kDs + "electrical.";
const std::string kCfg = kEl + "configurationPins";
const std::string kPin = "MODE/S-CONF";
const std::string kStrapKey = "context.configurationStraps[MODE/S-CONF]";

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

Strap tied_low() { return Strap{Strap::Kind::TiedLow, std::nullopt}; }
Strap open_pin() { return Strap{Strap::Kind::Open, std::nullopt}; }
Strap resistor(double ohm) { return Strap{Strap::Kind::ResistorToGround, ohm}; }

CTAS::CtasContext strapped(const Strap& s) {
    CTAS::CtasContext c;
    c.configurationStraps[kPin] = s;
    return c;
}

// The TPS62903 example (examples/tps62903-smartconfig.json, SLVSES3A Table 7-1 p10).
json tps62903() { return example("tps62903-smartconfig.json"); }

// For the leaf: LM5017 (a lowered COT part with integrated switches, examples/lm5017-cot-integrated-switches.json) with
// TPS62903's part on-time law (outputOverInputAtSwitchingFrequency, VIN / VOS) and its MODE/S-CONF table. TEST INPUT:
// the combination, LM5017's oscillator-less record (the row's f_SW is the only f_SW), and a 0 A zero-cross limit on the
// synchronous switch so an autoLightLoad (AEE) row can lower; TPS62903's own record stops earlier (no feedbackReference).
json strapped_part() {
    json d = example("lm5017-cot-integrated-switches.json");
    json t = tps62903();
    control_law(d)["onTimeLaw"] = control_law(t).at("onTimeLaw");
    electrical(d)["configurationPins"] = electrical(t).at("configurationPins");
    json& sws = electrical(d)["integratedPowerStage"]["switches"];
    for (auto& sw : sws)
        if (sw.at("role") == "synchronous")
            sw["currentLimits"] = json::array({{{"kind", "zeroCross"}, {"current", {{"nominal", 0.0}}}}});
    return d;
}
CTAS::CtasContext switches_circuit(const Strap& s) {
    CTAS::CtasContext c = strapped(s);
    c.solverVoltageTolerance = 1e-6;
    c.junctionTemperature = 25.0;
    for (size_t i = 0; i < 2; ++i)
        c.vendorModelValues["electrical.integratedPowerStage.switches[" + std::to_string(i) + "]#offStateResistance"] = 1e6;
    return c;
}
}  // namespace

// ── 1. selection ─────────────────────────────────────────────────────────────────────────────────────────────────

TEST_CASE("ruling 218: a GND tie selects row 1, whose AEE law sets f = Vout (Vin - Vout) / (100 ns Vin^2)",
          "[ctas][ruling218][select]") {
    const json d = tps62903();
    REQUIRE(CTAS::configuration_pins(d) == std::vector<std::string>{kPin});
    const auto c = strapped(tied_low());
    const auto sel = CTAS::selected_configuration_setting(d, c, kPin);
    CHECK(sel.pin == 0);
    CHECK(sel.setting == 0);
    for (const auto& [vin, vout] : {std::pair{12.0, 3.3}, std::pair{5.0, 1.8}, std::pair{17.0, 1.0}})
        CHECK_THAT(*CTAS::steady_state_switching_frequency(d, c, vin, vout),
                   WithinRel(vout * (vin - vout) / (100e-9 * vin * vin), 1e-12));
}

TEST_CASE("ruling 218: a resistor selects the row whose decode window holds it (13.7k and 14.1k: 1 MHz; 21.0k: row 8)",
          "[ctas][ruling218][select]") {
    const json d = tps62903();
    for (double r : {13.7e3, 14.1e3}) {
        const auto c = strapped(resistor(r));
        INFO(r);
        CHECK(CTAS::selected_configuration_setting(d, c, kPin).setting == 5);
        CHECK_THAT(*CTAS::steady_state_switching_frequency(d, c, 12.0, 3.3), WithinRel(1e6, 1e-12));
    }
    const auto c = strapped(resistor(21.0e3));
    CHECK(CTAS::selected_configuration_setting(d, c, kPin).setting == 7);   // printed row 8: 1 MHz, FPWM
    CHECK_THAT(*CTAS::steady_state_switching_frequency(d, c, 12.0, 3.3), WithinRel(1e6, 1e-12));
}

TEST_CASE("ruling 218: a resistor between two windows and an open pin are StrapNotListed; no strap is MissingCircuitValue",
          "[ctas][ruling218][select]") {
    const json d = tps62903();
    for (const Strap& s : {resistor(30e3), open_pin()}) {
        const auto e = typed_error([&] { CTAS::steady_state_switching_frequency(d, strapped(s), 12.0, 3.3); });
        INFO(e.what());
        CHECK(e.reason() == CtasConversionReason::StrapNotListed);
        CHECK(e.missing() == Paths{kStrapKey, kCfg + "[0].settings"});
    }
    const auto e = typed_error([&] { CTAS::steady_state_switching_frequency(d, CTAS::CtasContext{}, 12.0, 3.3); });
    CHECK(e.reason() == CtasConversionReason::MissingCircuitValue);
    CHECK(e.missing() == Paths{kStrapKey});
}

TEST_CASE("ruling 218: a VSET row (26.1k: feedback from the internal divider) is Unsupported and named",
          "[ctas][ruling218][select]") {
    const json d = tps62903();
    const auto c = strapped(resistor(26.1e3));
    CHECK(CTAS::selected_configuration_setting(d, c, kPin).setting == 8);   // selection itself is fine
    const auto e = typed_error([&] { CTAS::steady_state_switching_frequency(d, c, 12.0, 3.3); });
    CHECK(e.reason() == CtasConversionReason::Unsupported);
    CHECK(e.missing() == Paths{kCfg + "[0].settings[8].feedbackSource"});
}

TEST_CASE("ruling 218: overlapping decode windows are AmbiguousStrap, every matching row named", "[ctas][ruling218][select]") {
    json d = tps62903();
    // TEST INPUT: row 7 (16.9k) edited to 14.0k, whose +-4 % window overlaps 13.7k's.
    electrical(d)["configurationPins"][0]["settings"][6]["strap"]["resistance"]["nominal"] = 14.0e3;
    const auto e = typed_error([&] { CTAS::selected_configuration_setting(d, strapped(resistor(13.9e3)), kPin); });
    CHECK(e.reason() == CtasConversionReason::AmbiguousStrap);
    CHECK(e.missing() == Paths{kCfg + "[0].settings[5].strap", kCfg + "[0].settings[6].strap"});
}

// ── 2. lowering ──────────────────────────────────────────────────────────────────────────────────────────────────

TEST_CASE("ruling 218: the leaf runs the selected row: 13.7k emits the 1 MHz rate, a GND tie the AEE law",
          "[ctas][ruling218][leaf]") {
    const json d = strapped_part();
    const std::string fpwm = emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", switches_circuit(resistor(13.7e3))));
    INFO(fpwm);
    CHECK_THAT(fpwm, ContainsSubstring("*(1000000)"));   // rate V(tonIn) x f_SW of the 13.7k row
    CHECK(fpwm.find("max(V(tonIn,ampRef)-V(tonOut,ampRef),0)") == std::string::npos);
    const std::string aee = emit(CTAS::ctas_to_cias(d, ds_fid(), "U1", switches_circuit(tied_low())));
    INFO(aee);
    CHECK_THAT(aee, ContainsSubstring("max(V(tonIn,ampRef)-V(tonOut,ampRef),0)"));   // rate max(V_IN - V_OUT, 0)
    CHECK_THAT(aee, ContainsSubstring("(1e-07)*V(tonIn,ampRef)"));                   // end level k V_IN
    CHECK(aee.find("*(1000000)") == std::string::npos);
    CHECK(aee.find("*(2500000)") == std::string::npos);  // the row's 2.5 MHz is not the law
}

TEST_CASE("ruling 218: a context light-load mode that disagrees with the selected row is InvalidCircuitValue",
          "[ctas][ruling218][leaf]") {
    const json d = strapped_part();
    auto c = switches_circuit(resistor(13.7e3));   // forcedPwm row
    c.lightLoadMode = CTAS::CtasContext::LightLoadMode::ForcedPwm;
    CHECK(CTAS::ctas_to_cias(d, ds_fid(), "U1", c) ==
          CTAS::ctas_to_cias(d, ds_fid(), "U1", switches_circuit(resistor(13.7e3))));
    c.lightLoadMode = CTAS::CtasContext::LightLoadMode::AutoLightLoad;
    const auto e = typed_error([&] { CTAS::ctas_to_cias(d, ds_fid(), "U1", c); });
    CHECK(e.reason() == CtasConversionReason::InvalidCircuitValue);
    CHECK(e.missing() == Paths{"context.lightLoadMode", kStrapKey});
}
