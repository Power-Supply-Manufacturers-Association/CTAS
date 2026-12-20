// TI LM5122: the catalogue row (TAS/data/controllers.ndjson, fixtures/lm5122.json), with the HO / LO dead times (SNVS954H
// p.10: 60 / 80 / 105 ns HO falling to LO rising, 50 / 80 / 115 ns LO falling to HO rising) and the MODE pin (low = diode
// emulation, above 1.2 V = forced PWM).
#pragma once

#include <nlohmann/json.hpp>

#include "CtasConverter.hpp"

#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>

inline nlohmann::json& lm5122_datasheet(nlohmann::json& d) { return d["controller"]["manufacturerInfo"]["datasheetInfo"]; }
inline nlohmann::json& lm5122_electrical(nlohmann::json& d) { return lm5122_datasheet(d)["electrical"]; }

inline nlohmann::json lm5122_synchronous() {
    std::ifstream f(std::string(CTAS_TEST_FIXTURES) + "/lm5122.json");
    if (!f) throw std::runtime_error("fixtures/lm5122.json is missing");
    nlohmann::json d = nlohmann::json::parse(f);
    // TEST INPUT: no slope ramp. The row says the ramp is set outside the part (slopeCompensation.source external), which
    // the converter refuses without its size (the part's SLOPE pin law, SNVS954H p.17, is tested in test_ctas_datasheet).
    lm5122_electrical(d)["slopeCompensation"]["ramp"] = {{"kind", "none"}};
    return d;
}

// TEST INPUTS: R_T = 36 kohm (the sheet's 9e9 / f equation: 250 kHz), a 5 mohm shunt, MODE high.
inline CTAS::CtasContext lm5122_circuit() {
    CTAS::CtasContext c;
    c.solverVoltageTolerance = 1e-6;
    c.timingResistance = 36e3;
    c.currentSenseResistance = 5e-3;
    c.lightLoadMode = CTAS::CtasContext::LightLoadMode::ForcedPwm;
    return c;
}

// The record plus what its sheet prints about its own supply and soft start: VCC dropout 0.28 V typ at V_VIN = 4.5 V,
// 25 mA (p.7: 11.2 ohm), 10 uA into SS (p.8), the feedback regulated to the lower of V(SS) and 1.2 V (p.19). The 5 V at
// which SS stops rising is not printed: it is the clamp of TI's own transient model (SNVM416B, U5 V1).
inline nlohmann::json lm5122_supplied() {
    nlohmann::json d = lm5122_synchronous();
    lm5122_electrical(d)["biasRegulator"]["dropoutResistance"] = 11.2;
    lm5122_electrical(d)["softStart"] = {{"pin", "SS"}, {"chargeCurrent", {{"minimum", 7.5e-6}, {"nominal", 10e-6}, {"maximum", 12e-6}}},
                                         {"clampVoltage", 5.0}, {"referenceOffset", 0.0},
                                         {"reference", "lowerOfSoftStartAndReference"}};
    return d;
}

// + the enable pin and the diode-emulation comparator as the sheet prints them (p.7, p.9): UVLO 1.17 / 1.2 / 1.23 V with
// 7 / 10 / 13 uA of hysteresis current and 0.3 / 0.4 / 0.5 V for shutdown; CSP to CSN falling 0.5 / 6 / 12 mV.
inline nlohmann::json lm5122_enabled(nlohmann::json d) {
    lm5122_electrical(d)["enable"] = {{"pin", "UVLO"}, {"startThreshold", {{"minimum", 1.17}, {"nominal", 1.2}, {"maximum", 1.23}}},
                                      {"hysteresisCurrent", {{"minimum", 7e-6}, {"nominal", 10e-6}, {"maximum", 13e-6}}},
                                      {"standbyThreshold", {{"minimum", 0.3}, {"nominal", 0.4}, {"maximum", 0.5}}}};
    return d;
}
inline nlohmann::json lm5122_zero_cross(nlohmann::json d) {
    lm5122_electrical(d)["zeroCrossDetection"] = {{"positivePin", "CSP"}, {"negativePin", "CSN"},
                                                  {"threshold", {{"minimum", 0.5e-3}, {"nominal", 6e-3}, {"maximum", 12e-3}}}};
    return d;
}
// + the soft-start voltage below which the part forces diode emulation, 1.2 V (p.23), next to that comparator. On a record
// with softStart (lm5122_supplied).
inline nlohmann::json lm5122_forced_emulation(nlohmann::json d) {
    lm5122_electrical(d).at("softStart")["diodeEmulationBelow"] = 1.2;
    return lm5122_zero_cross(std::move(d));
}
// TEST INPUT: the gate output of the LM5121, the LM5122's twin with a disconnect switch, as its sheet prints it (SNVS963C p.3,
// p.6, p.7: DG, 25 uA; 9.5 / 10.5 / 11.5 V above VIN), on pins the LM5122 does not have.
inline nlohmann::json lm5122_disconnect_switch(nlohmann::json d) {
    for (const char* name : {"DG", "DS"})
        lm5122_datasheet(d)["pins"].push_back({{"pin", name}, {"name", name}, {"function", name == std::string("DG") ? "gate" : "source"}});
    lm5122_electrical(d)["disconnectSwitchGate"] = {{"gatePin", "DG"}, {"sourcePin", "DS"}, {"supplyPin", "VIN"},
                                                    {"chargeCurrent", {{"nominal", 25e-6}}},
                                                    {"levelAboveSupply", {{"minimum", 9.5}, {"nominal", 10.5}, {"maximum", 11.5}}}};
    return d;
}
// TEST INPUT (ruling 175 draft): the BST charge pump as SNVS954H prints it (p.9: 100 / 200 uA at V_VIN = V_SW = 9 V and
// V_BST - V_SW = 5 V; 5.3 / 6.2 / 6.75 V at V_SW = 9 V and 7 / 8.5 / 9 V at V_SW = 12 V with 70 uA drawn; p.21, section 7.3.9:
// enabled when the UVLO pin is above 1.2 V and VCC above its UV threshold).
inline nlohmann::json lm5122_bootstrap_pump(nlohmann::json d) {
    lm5122_electrical(d)["bootstrapChargePump"] = {
        {"bootPin", "BST"}, {"switchNodePin", "SW"},
        {"chargeCurrent", {{"current", {{"minimum", 100e-6}, {"nominal", 200e-6}}}, {"switchNodeVoltage", 9.0}, {"levelAboveSwitchNode", 5.0}}},
        {"regulation", {{{"switchNodeVoltage", 9.0}, {"level", {{"minimum", 5.3}, {"nominal", 6.2}, {"maximum", 6.75}}}, {"loadCurrent", 70e-6}},
                        {{"switchNodeVoltage", 12.0}, {"level", {{"minimum", 7.0}, {"nominal", 8.5}, {"maximum", 9.0}}}, {"loadCurrent", 70e-6}}}},
        {"enabledBy", {"enable", "inputUvlo"}}};
    return d;
}
// TEST INPUT (ruling 180 draft): the LM5121's third condition on the same pump (SNVS963C p.19 section 7.3.10: "and DG to DS
// voltage is greater than the VGS detection threshold"; p.7 VGS-DET 4.0 / 5.4 / 6.5 V rising, 0.2 V hysteresis, V_VIN = 12 V).
// On a record with the disconnect switch (lm5122_disconnect_switch) and the pump (lm5122_bootstrap_pump).
inline nlohmann::json lm5121_gate_source_pump(nlohmann::json d) {
    lm5122_electrical(d).at("disconnectSwitchGate")["gateSourceDetection"] = {
        {"threshold", {{"minimum", 4.0}, {"nominal", 5.4}, {"maximum", 6.5}}}, {"hysteresis", {{"nominal", 0.2}}}, {"supplyVoltage", 12.0}};
    lm5122_electrical(d).at("bootstrapChargePump")["enabledBy"].push_back("gateSourceDetection");
    return d;
}
