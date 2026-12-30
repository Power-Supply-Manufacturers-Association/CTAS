// A controller with a high-side and a low-side gate output: the scheme drives the main switch, the other output is its
// synchronous rectifier (ABT #2730).
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "CtasConverter.hpp"
#include "CiasCircuitConverter.hpp"
#include "lm5122_synchronous.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

using json = nlohmann::json;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinRel;
using CTAS::CtasConversionError;
using CTAS::CtasConversionReason;
using MainSwitch = CTAS::SynchronousGateDrive::MainSwitch;

namespace {
const std::string kEl = "manufacturerInfo.datasheetInfo.electrical.";
const std::string kTopologies = "manufacturerInfo.datasheetInfo.function.intendedTopologies";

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
void check_refusal(const CtasConversionError& e, CtasConversionReason reason, const std::vector<std::string>& fields) {
    CHECK(e.reason() == reason);
    CHECK(e.missing() == fields);
}
json lower(const json& d, const CTAS::CtasContext& c) {
    return CTAS::ctas_to_cias(d, PEAS::Fidelity(PEAS::Fidelity::Origin::DATASHEET), "U1", c);
}
std::string emit(const json& leaf) {
    const auto circuit = CIAS::CiasCircuit::from_json(leaf);
    for (const auto& p : CIAS::validate_cias_structure(circuit)) FAIL("CIAS structural problem: " + p);
    return CIAS::CiasCircuitConverter(CIAS::CircuitSimulator::Ngspice).to_subckt(circuit);
}
}  // namespace

TEST_CASE("synchronous outputs: the intended topologies place the main switch; gate and gateSync take their own pins",
          "[ctas][abt2730][synchronous]") {
    using Ports = std::vector<std::pair<std::string, std::string>>;
    const Ports lowMain{{"VCC", "drvHigh"}, {"PGND", "drvLow"}, {"LO", "gate"}};
    const Ports highMain{{"BST", "drvHigh"}, {"SW", "drvLow"}, {"HO", "gate"}};
    const Ports lowSync{{"VCC", "gateSyncDrvHigh"}, {"PGND", "gateSyncDrvLow"}, {"LO", "gateSync"}};
    const Ports highSync{{"BST", "gateSyncDrvHigh"}, {"SW", "gateSyncDrvLow"}, {"HO", "gateSync"}};
    json d = lm5122_synchronous();
    for (const char* t : {"boostConverter", "flybackConverter", "sepicConverter", "buckConverter"}) {
        INFO(t);
        lm5122_datasheet(d)["function"]["intendedTopologies"] = {t};
        const bool high = std::string(t) == "buckConverter";
        const auto s = CTAS::synchronous_gate_drive(d);
        REQUIRE(s);
        CHECK(s->mainSwitch == (high ? MainSwitch::HighSide : MainSwitch::LowSide));
        CHECK(s->synchronous.pinPorts == (high ? lowSync : highSync));
        CHECK(CTAS::gate_drive_levels(d)->pinPorts == (high ? highMain : lowMain));
        // The order of the two entries carries no meaning.
        json r = d;
        auto& ol = lm5122_electrical(r)["gateDrive"]["outputLevels"];
        std::reverse(ol.begin(), ol.end());
        CHECK(CTAS::synchronous_gate_drive(r)->synchronous.pinPorts == s->synchronous.pinPorts);
        CHECK(CTAS::gate_drive_levels(r)->pinPorts == CTAS::gate_drive_levels(d)->pinPorts);
    }
}

TEST_CASE("synchronous outputs: a part printing one gate output, or none, has no synchronous output",
          "[ctas][abt2730][synchronous]") {
    json d = lm5122_synchronous();
    for (auto& p : lm5122_datasheet(d)["pins"])
        if (p.at("name") == "LO") p["function"] = "gate";   // test input: a single-gate part
    lm5122_electrical(d)["gateDrive"]["outputLevels"].erase(0);
    CHECK_FALSE(CTAS::synchronous_gate_drive(d));
    CHECK(CTAS::gate_drive_levels(d)->output.pin == "LO");
    CHECK(emit(lower(d, lm5122_circuit())).find("gateSync") == std::string::npos);
    lm5122_electrical(d)["gateDrive"].erase("outputLevels");
    CHECK_FALSE(CTAS::synchronous_gate_drive(d));
}

TEST_CASE("synchronous outputs: topologies that do not place the main switch, and other pairs, refuse typed",
          "[ctas][abt2730][synchronous]") {
    const std::string ol = kEl + "gateDrive.outputLevels";
    json d = lm5122_synchronous();
    auto& topologies = lm5122_datasheet(d)["function"]["intendedTopologies"];
    topologies = {"buckConverter", "boostConverter"};
    check_refusal(typed_error([&] { CTAS::synchronous_gate_drive(d); }), CtasConversionReason::Unsupported, {kTopologies});
    check_refusal(typed_error([&] { CTAS::gate_drive_levels(d); }), CtasConversionReason::Unsupported, {kTopologies});
    topologies = {"halfBridgeConverter"};
    check_refusal(typed_error([&] { CTAS::gate_drive_levels(d); }), CtasConversionReason::Unsupported, {kTopologies});
    topologies = json::array();
    check_refusal(typed_error([&] { CTAS::gate_drive_levels(d); }), CtasConversionReason::MissingDatasheetField, {kTopologies});
    lm5122_datasheet(d)["function"].erase("intendedTopologies");
    check_refusal(typed_error([&] { CTAS::gate_drive_levels(d); }), CtasConversionReason::MissingDatasheetField, {kTopologies});
    // Two high-side gates, or three outputs.
    d = lm5122_synchronous();
    for (auto& p : lm5122_datasheet(d)["pins"])
        if (p.at("name") == "LO") p["function"] = "gateHighSide";
    check_refusal(typed_error([&] { CTAS::gate_drive_levels(d); }), CtasConversionReason::Unsupported, {ol});
    d = lm5122_synchronous();
    const json third = lm5122_electrical(d)["gateDrive"]["outputLevels"][0];
    lm5122_electrical(d)["gateDrive"]["outputLevels"].push_back(third);
    check_refusal(typed_error([&] { CTAS::gate_drive_levels(d); }), CtasConversionReason::Unsupported, {ol});
    d = lm5122_synchronous();
    lm5122_datasheet(d).erase("pins");
    check_refusal(typed_error([&] { CTAS::gate_drive_levels(d); }), CtasConversionReason::MissingDatasheetField,
                  {"manufacturerInfo.datasheetInfo.pins"});
}

TEST_CASE("synchronous outputs: dead times come from their named edges, resolved; a missing, repeated or zero one refuses",
          "[ctas][abt2730][synchronous]") {
    const std::string p = kEl + "gateDrive.deadTimes";
    json d = lm5122_synchronous();
    auto& dt = lm5122_electrical(d)["gateDrive"]["deadTimes"];
    dt = {{{"edge", "lowSideOffToHighSideOn"}, {"value", {{"nominal", 60e-9}}}},   // test inputs: distinct values,
          {{"edge", "legAB"}, {"value", {{"nominal", 1e-9}}}},                     // another edge, and bounds only
          {{"edge", "highSideOffToLowSideOn"}, {"value", {{"minimum", 70e-9}, {"maximum", 90e-9}}}}};
    const auto s = CTAS::synchronous_gate_drive(d);
    CHECK_THAT(s->highOffToLowOn, WithinRel(80e-9, 1e-12));
    CHECK_THAT(s->lowOffToHighOn, WithinRel(60e-9, 1e-12));
    // Main switch on the low side: LO waits highOffToLowOn (80 ns), HO lowOffToHighOn (60 ns).
    const std::string net = emit(lower(d, lm5122_circuit()));
    INFO(net);
    // Time constants 80 ns / ln 2 and 60 ns / ln 2: the state crosses 1 (half of 2) after the delay.
    CHECK_THAT(net, ContainsSubstring("*(2-V(gateDelay,0))/(1.154156033e-07)"));
    CHECK_THAT(net, ContainsSubstring("*(2-V(gateSyncDelay,0))/(8.656170245e-08)"));
    json x = d;
    auto& xt = lm5122_electrical(x)["gateDrive"]["deadTimes"];
    xt.erase(0);
    check_refusal(typed_error([&] { CTAS::synchronous_gate_drive(x); }), CtasConversionReason::MissingDatasheetField,
                  {p + "[lowSideOffToHighSideOn]"});
    xt = dt; xt.erase(2);
    check_refusal(typed_error([&] { CTAS::synchronous_gate_drive(x); }), CtasConversionReason::MissingDatasheetField,
                  {p + "[highSideOffToLowSideOn]"});
    xt = dt; xt.push_back(dt[0]);
    check_refusal(typed_error([&] { CTAS::synchronous_gate_drive(x); }), CtasConversionReason::InvalidDatasheetValue, {p});
    xt = dt; xt[0]["value"] = {{"nominal", 0.0}};
    check_refusal(typed_error([&] { CTAS::synchronous_gate_drive(x); }), CtasConversionReason::InvalidDatasheetValue, {p});
    lm5122_electrical(x)["gateDrive"].erase("deadTimes");
    check_refusal(typed_error([&] { CTAS::synchronous_gate_drive(x); }), CtasConversionReason::MissingDatasheetField, {p});
}

TEST_CASE("synchronous outputs: only forced PWM is lowered; the circuit's mode level or lightLoadMode 'none' says so",
          "[ctas][abt2730][synchronous]") {
    const json d = lm5122_synchronous();
    auto c = lm5122_circuit();
    c.lightLoadMode.reset();
    check_refusal(typed_error([&] { lower(d, c); }), CtasConversionReason::MissingCircuitValue, {"context.lightLoadMode"});
    c.lightLoadMode = CTAS::CtasContext::LightLoadMode::AutoLightLoad;
    check_refusal(typed_error([&] { lower(d, c); }), CtasConversionReason::MissingDatasheetField,
                  {kEl + "zeroCrossDetection"});
    json x = d;
    lm5122_electrical(x).erase("modePin");
    c.lightLoadMode.reset();
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField,
                  {kEl + "modePin", kEl + "lightLoadMode"});
    lm5122_electrical(x)["lightLoadMode"] = "skipCycle";
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::Unsupported, {kEl + "lightLoadMode"});
    lm5122_electrical(x)["lightLoadMode"] = "none";
    CHECK(emit(lower(x, c)) == emit(lower(d, lm5122_circuit())));
}

TEST_CASE("synchronous outputs: the leaf has gateSync and its own rails, driven from the complement of the same command",
          "[ctas][abt2730][synchronous]") {
    const json leaf = lower(lm5122_synchronous(), lm5122_circuit());
    std::vector<std::string> ports;
    for (const auto& p : leaf.at("ports")) ports.push_back(p.at("name").get<std::string>());
    for (const char* p : {"gate", "drvHigh", "drvLow", "gateSync", "gateSyncDrvHigh", "gateSyncDrvLow"}) {
        INFO(p);
        CHECK(std::count(ports.begin(), ports.end(), p) == 1);
    }
    const std::string net = emit(leaf);
    INFO(net);
    CHECK_THAT(net, ContainsSubstring("BDrvgate gate 0 V="));
    CHECK_THAT(net, ContainsSubstring("BDrvgateSync gateSync 0 V="));
    CHECK_THAT(net, ContainsSubstring("V(gateSyncDrvHigh,0)"));
    // Split synchronous output: a second port for its sink pin.
    json d = lm5122_synchronous();
    lm5122_datasheet(d)["pins"].push_back({{"pin", "21"}, {"name", "HOL"}, {"function", "gateHighSide"}});   // test input
    for (auto& o : lm5122_electrical(d)["gateDrive"]["outputLevels"])
        if (o.at("output").at("pin") == "HO") {
            o["output"] = {{"kind", "split"}, {"sourcePin", "HO"}, {"sinkPin", "HOL"},
                           {"pullUpResistance", {{"nominal", 2.0}}}, {"pullDownResistance", {{"nominal", 1.0}}}};
            break;
        }
    const json split = lower(d, lm5122_circuit());
    CHECK(std::count_if(split.at("ports").begin(), split.at("ports").end(),
                        [](const json& p) { return p.at("name") == "gateSyncSink"; }) == 1);
    emit(split);
}

TEST_CASE("internal supply: read from the record with its lockout; a value the sheet does not print refuses",
          "[ctas][abt2730][supply]") {
    const json d = lm5122_supplied();
    const auto s = CTAS::internal_supply(d);
    REQUIRE(s);
    CHECK(s->regulator.outputPin == "VCC");
    CHECK(s->regulator.inputPin == "VIN");
    CHECK_THAT(s->regulator.regulationVoltage, WithinRel(7.6, 1e-12));
    CHECK_THAT(s->regulator.currentLimit, WithinRel(0.062, 1e-12));
    CHECK_THAT(s->regulator.dropoutResistance, WithinRel(11.2, 1e-12));
    CHECK_FALSE(s->regulator.auxiliary);
    CHECK_THAT(s->uvloStart, WithinRel(4.0, 1e-12));
    CHECK_THAT(s->uvloStop, WithinRel(3.7, 1e-12));
    using Pin = std::pair<std::string, std::string>;
    CHECK(s->pinPorts == std::vector<Pin>{{"VIN", "vin"}, {"VCC", "vcc"}, {"PGND", "pgnd"}});

    CTAS::CtasContext c = lm5122_circuit();
    c.internalSupply = true;
    for (const char* k : {"dropoutResistance", "currentLimit"}) {
        json x = d;
        lm5122_electrical(x)["biasRegulator"].erase(k);
        check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField,
                      {kEl + "biasRegulator." + k});
    }
    json x = d;
    lm5122_electrical(x).erase("uvlo");
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField, {kEl + "uvlo"});
    x = d;
    lm5122_electrical(x).erase("biasRegulator");
    CHECK_FALSE(CTAS::internal_supply(x));
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField, {kEl + "biasRegulator"});
}

TEST_CASE("internal supply and soft start: ports appear only when the circuit wires them; an auxiliary input adds bias",
          "[ctas][abt2730][supply]") {
    auto ports = [](const json& leaf) {
        std::vector<std::string> out;
        for (const auto& p : leaf.at("ports")) out.push_back(p.at("name").get<std::string>());
        return out;
    };
    auto has = [&](const json& leaf, const char* p) {
        const auto v = ports(leaf);
        return std::count(v.begin(), v.end(), p) == 1;
    };
    json d = lm5122_supplied();
    CTAS::CtasContext c = lm5122_circuit();
    const json bare = lower(d, c);
    for (const char* p : {"vin", "vcc", "pgnd", "bias", "ss"}) { INFO(p); CHECK_FALSE(has(bare, p)); }
    c.internalSupply = true;
    const json supplied = lower(d, c);
    for (const char* p : {"vin", "vcc", "pgnd", "gate", "gateSync"}) { INFO(p); CHECK(has(supplied, p)); }
    for (const char* p : {"bias", "ss"}) { INFO(p); CHECK_FALSE(has(supplied, p)); }
    emit(supplied);

    json aux = d;
    lm5122_electrical(aux)["biasRegulator"]["auxiliaryInput"] = {{"pin", "OPT"}, {"switchoverVoltage", {{"nominal", 8.0}}}};   // test input
    const json withAux = lower(aux, c);
    CHECK(has(withAux, "bias"));
    CHECK_THAT(emit(withAux), ContainsSubstring("BBiasReg"));

    // The soft start limits the internal amplifier's reference: without that amplifier it has nothing to act on.
    c.softStart = true;
    check_refusal(typed_error([&] { lower(d, c); }), CtasConversionReason::Unsupported, {"context.softStart"});
    c.internalErrorAmplifier = true;
    const json soft = lower(d, c);
    CHECK(has(soft, "ss"));
    CHECK_THAT(emit(soft), ContainsSubstring("BIss"));
    c.internalSupply = false;
    emit(lower(d, c));   // a soft start without the modelled supply is not held back by its lockout
    for (const char* k : {"clampVoltage", "referenceOffset"}) {   // not printed: lowered without them (Alf ruling 225)
        json x = d;
        lm5122_electrical(x)["softStart"].erase(k);
        INFO(k);
        CHECK(has(lower(x, c), "ss"));
    }
    json x = d;
    lm5122_electrical(x).erase("softStart");
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField, {kEl + "softStart"});
}

namespace {
bool has_port(const json& leaf, const std::string& name) {
    return std::count_if(leaf.at("ports").begin(), leaf.at("ports").end(), [&](const json& p) { return p.at("name") == name; }) == 1;
}
}  // namespace

TEST_CASE("enable pin: its thresholds and hysteresis are read as printed; without any hysteresis it refuses",
          "[ctas][abt2730][enable]") {
    const std::string en = kEl + "enable.";
    const json d = lm5122_enabled(lm5122_synchronous());
    CHECK_FALSE(CTAS::enable_input(lm5122_synchronous()));
    auto e = CTAS::enable_input(d);
    REQUIRE(e);
    CHECK(e->pin == "UVLO");
    CHECK_THAT(e->startThreshold, WithinRel(1.2, 1e-12));
    CHECK_THAT(e->stopThreshold, WithinRel(1.2, 1e-12));   // its whole hysteresis is the pin current
    REQUIRE(e->hysteresisCurrent);
    CHECK_THAT(*e->hysteresisCurrent, WithinRel(10e-6, 1e-12));
    REQUIRE(e->standbyThreshold);
    CHECK_THAT(*e->standbyThreshold, WithinRel(0.4, 1e-12));
    // The two other ways a sheet prints it (TEST INPUTS).
    json x = d;
    json& xe = lm5122_electrical(x)["enable"];
    xe.erase("hysteresisCurrent");
    xe["stopThreshold"] = {{"nominal", 1.05}};
    e = CTAS::enable_input(x);
    CHECK_THAT(e->stopThreshold, WithinRel(1.05, 1e-12));
    CHECK_FALSE(e->hysteresisCurrent);
    xe.erase("stopThreshold");
    xe["hysteresisVoltage"] = {{"nominal", 0.1}};
    CHECK_THAT(CTAS::enable_input(x)->stopThreshold, WithinRel(1.1, 1e-12));

    xe.erase("hysteresisVoltage");
    check_refusal(typed_error([&] { CTAS::enable_input(x); }), CtasConversionReason::MissingDatasheetField,
                  {en + "stopThreshold", en + "hysteresisVoltage", en + "hysteresisCurrent"});
    auto bad = [&](const char* key, const json& value, const std::vector<std::string>& fields) {
        INFO(key << " " << value.dump());
        json b = d;
        lm5122_electrical(b)["enable"][key] = value;
        check_refusal(typed_error([&] { CTAS::enable_input(b); }), CtasConversionReason::InvalidDatasheetValue, fields);
    };
    bad("stopThreshold", {{"nominal", 1.3}}, {en + "stopThreshold"});
    bad("hysteresisVoltage", {{"nominal", -0.1}}, {en + "hysteresisVoltage"});
    bad("hysteresisCurrent", {{"nominal", 0.0}}, {en + "hysteresisCurrent"});
    bad("standbyThreshold", {{"nominal", 1.2}}, {en + "standbyThreshold"});
    bad("pin", "EN", {en + "pin"});
}

TEST_CASE("enable pin: en and enRef appear only when the circuit wires it; with the internal supply it needs the shutdown level",
          "[ctas][abt2730][enable]") {
    const json d = lm5122_enabled(lm5122_supplied());
    auto c = lm5122_circuit();
    const json bare = lower(d, c);
    c.enableInput = true;
    const json wired = lower(d, c);
    for (const char* p : {"en", "enRef"}) { INFO(p); CHECK_FALSE(has_port(bare, p)); CHECK(has_port(wired, p)); }
    emit(wired);
    check_refusal(typed_error([&] { lower(lm5122_supplied(), c); }), CtasConversionReason::MissingDatasheetField, {kEl + "enable"});
    json x = d;
    lm5122_electrical(x)["enable"].erase("standbyThreshold");
    emit(lower(x, c));   // the gates need only the operating threshold
    c.internalSupply = true;
    emit(lower(d, c));
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField,
                  {kEl + "enable.standbyThreshold"});
}

TEST_CASE("zero-cross detection: read as printed, and its pins are ports only in diode emulation", "[ctas][abt2730][zerocross]") {
    const std::string zp = kEl + "zeroCrossDetection.";
    const json d = lm5122_zero_cross(lm5122_synchronous());
    CHECK_FALSE(CTAS::zero_cross_detection(lm5122_synchronous()));
    const auto z = CTAS::zero_cross_detection(d);
    REQUIRE(z);
    CHECK(z->positivePin == "CSP");
    CHECK(z->negativePin == "CSN");
    CHECK_THAT(z->threshold, WithinRel(6e-3, 1e-12));
    using Pin = std::pair<std::string, std::string>;
    CHECK(z->pinPorts == std::vector<Pin>{{"CSP", "zcP"}, {"CSN", "zcN"}});
    auto c = lm5122_circuit();
    const json forced = lower(d, c);
    CHECK(forced == lower(lm5122_synchronous(), c));   // forced PWM does not read it
    c.lightLoadMode = CTAS::CtasContext::LightLoadMode::AutoLightLoad;
    const json emulation = lower(d, c);
    for (const char* p : {"zcP", "zcN"}) { INFO(p); CHECK_FALSE(has_port(forced, p)); CHECK(has_port(emulation, p)); }
    emit(emulation);
    json x = d;
    lm5122_electrical(x)["zeroCrossDetection"].erase("threshold");
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField, {zp + "threshold"});
    x = d;
    lm5122_electrical(x)["zeroCrossDetection"]["negativePin"] = "CSP";
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::InvalidDatasheetValue, {zp + "positivePin", zp + "negativePin"});
    lm5122_electrical(x)["zeroCrossDetection"]["negativePin"] = "SENSE";
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::InvalidDatasheetValue, {zp + "negativePin"});
}

TEST_CASE("forced diode emulation: read as printed, in the leaf only with the soft-start pin, refused without its comparator",
          "[ctas][abt2730][forcedemulation]") {
    const std::string field = kEl + "softStart.diodeEmulationBelow";
    const json plain = lm5122_zero_cross(lm5122_supplied()), d = lm5122_forced_emulation(lm5122_supplied());
    CHECK_FALSE(CTAS::soft_start(plain)->diodeEmulationBelow);
    REQUIRE(CTAS::soft_start(d)->diodeEmulationBelow);
    CHECK_THAT(*CTAS::soft_start(d)->diodeEmulationBelow, WithinRel(1.2, 1e-12));

    using Mode = CTAS::CtasContext::LightLoadMode;
    for (const Mode mode : {Mode::ForcedPwm, Mode::AutoLightLoad}) {
        CAPTURE(mode == Mode::ForcedPwm);
        auto c = lm5122_circuit();
        c.lightLoadMode = mode;
        CHECK(lower(d, c) == lower(plain, c));   // the circuit does not wire the soft-start pin: the mode pin alone decides
        c.softStart = c.internalErrorAmplifier = true;
        const json leaf = lower(d, c);
        for (const char* p : {"ss", "zcP", "zcN"}) { INFO(p); CHECK(has_port(leaf, p)); }
        emit(leaf);
        CHECK(has_port(lower(plain, c), "zcP") == (mode == Mode::AutoLightLoad));
        c.internalSupply = true;
        emit(lower(d, c));
    }

    auto c = lm5122_circuit();
    c.softStart = c.internalErrorAmplifier = true;
    json x = d;
    lm5122_electrical(x).erase("zeroCrossDetection");
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField, {kEl + "zeroCrossDetection"});
    for (const double v : {0.0, -1.2, 5.0}) {   // 5 V: SS never rises past its clamp
        CAPTURE(v);
        x = d;
        lm5122_electrical(x)["softStart"]["diodeEmulationBelow"] = v;
        check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::InvalidDatasheetValue,
                      {field, kEl + "softStart.clampVoltage"});
    }
    x = d;   // a single-gate part (test input) has no rectifier to force
    for (auto& p : lm5122_datasheet(x)["pins"])
        if (p.at("name") == "LO") p["function"] = "gate";
    lm5122_electrical(x)["gateDrive"]["outputLevels"].erase(0);
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::Unsupported, {field});
}

// LM25122-Q1 SNVSAF0B / LM5122 SNVS954H 7.4.4: in slave mode "10-uA soft-start charging current [is] disabled".
TEST_CASE("soft-start pin of a part whose amplifier is switched off: no charging current, only the forced diode emulation",
          "[ctas][abt2730][slavesoftstart]") {
    const json d = lm5122_forced_emulation(lm5122_enabled(lm5122_supplied())), plain = lm5122_zero_cross(lm5122_supplied());
    auto has_component = [](const json& leaf, const std::string& name) {
        for (const auto& k : leaf.at("components")) if (k.at("name") == name) return true;
        return false;
    };
    auto c = lm5122_circuit();
    const json unwired = lower(plain, c);
    c.errorAmplifierDisabled = true;
    CHECK(lower(plain, c) == unwired);   // read with the soft-start pin only
    c.softStart = true;
    for (const bool supplied : {false, true}) {
        CAPTURE(supplied);
        c.internalSupply = c.enableInput = supplied;
        const json leaf = lower(d, c);
        for (const char* p : {"ss", "errP", "errM", "zcP", "zcN"}) { INFO(p); CHECK(has_port(leaf, p)); }
        CHECK(has_component(leaf, "SsEmulation"));
        CHECK_FALSE(has_component(leaf, "Iss"));
        emit(leaf);
    }
    c.internalSupply = c.enableInput = false;
    CHECK(lower(plain, c) == unwired);   // the record prints no forced diode emulation: nothing in the leaf reads the pin

    json x = d;
    lm5122_electrical(x).at("errorAmplifier").erase("disable");
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField, {kEl + "errorAmplifier.disable"});
    x = d;
    lm5122_electrical(x).erase("softStart");
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField, {kEl + "softStart"});
    c.internalErrorAmplifier = true;
    check_refusal(typed_error([&] { lower(d, c); }), CtasConversionReason::InvalidCircuitValue,
                  {"context.internalErrorAmplifier", "context.errorAmplifierDisabled"});
}

TEST_CASE("disconnect switch gate: read as printed; dg and dgSupply appear only when the circuit wires the pin",
          "[ctas][abt2730][disconnectswitch]") {
    using F = CTAS::UnsimulatedFunction;
    using Pin = std::pair<std::string, std::string>;
    const std::string gp = kEl + "disconnectSwitchGate.";
    CHECK_FALSE(CTAS::disconnect_switch_gate(lm5122_supplied()));
    const json d = lm5122_disconnect_switch(lm5122_enabled(lm5122_supplied()));
    const auto g = CTAS::disconnect_switch_gate(d);
    REQUIRE(g);
    CHECK(g->gatePin == "DG");
    CHECK(g->sourcePin == "DS");
    CHECK(g->supplyPin == "VIN");
    CHECK_THAT(g->chargeCurrent, WithinRel(25e-6, 1e-12));
    CHECK_THAT(g->levelAboveSupply, WithinRel(10.5, 1e-12));
    CHECK(g->pinPorts == std::vector<Pin>{{"DG", "dg"}, {"VIN", "dgSupply"}});
    CHECK(g->unsimulated == std::vector<std::pair<std::string, F>>{
        {"DG", F::InrushCurrentLimit}, {"DG", F::DisconnectCircuitBreaker}, {"DS", F::DisconnectSwitchOnDetection}});

    for (const bool amplifier : {false, true})
        for (const bool supplied : {false, true}) {
            CAPTURE(amplifier, supplied);
            auto c = lm5122_circuit();
            c.internalErrorAmplifier = amplifier;
            c.internalSupply = c.enableInput = supplied;
            const json bare = lower(d, c);
            CHECK(bare == lower(lm5122_enabled(lm5122_supplied()), c));   // the circuit does not wire it: the block is not read
            c.disconnectSwitchGate = true;
            const json leaf = lower(d, c);
            for (const char* p : {"dg", "dgSupply"}) { INFO(p); CHECK_FALSE(has_port(bare, p)); CHECK(has_port(leaf, p)); }
            CHECK_THAT(emit(leaf), ContainsSubstring("BDgCharge"));
        }

    auto c = lm5122_circuit();
    c.disconnectSwitchGate = true;
    check_refusal(typed_error([&] { lower(lm5122_supplied(), c); }), CtasConversionReason::MissingDatasheetField, {kEl + "disconnectSwitchGate"});
    for (const char* k : {"gatePin", "sourcePin", "supplyPin", "chargeCurrent", "levelAboveSupply"}) {
        INFO(k);
        json x = d;
        lm5122_electrical(x)["disconnectSwitchGate"].erase(k);
        check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField, {gp + k});
    }
    for (const char* k : {"chargeCurrent", "levelAboveSupply"}) {
        INFO(k);
        json x = d;
        lm5122_electrical(x)["disconnectSwitchGate"][k] = {{"nominal", 0.0}};
        check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::InvalidDatasheetValue, {gp + k});
    }
    json x = d;
    lm5122_electrical(x)["disconnectSwitchGate"]["sourcePin"] = "DRAIN";   // not a pin of the part
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::InvalidDatasheetValue, {gp + "sourcePin"});
    lm5122_electrical(x)["disconnectSwitchGate"]["sourcePin"] = "DG";
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::InvalidDatasheetValue,
                  {gp + "gatePin", gp + "sourcePin", gp + "supplyPin"});
}

TEST_CASE("unsimulated pins: RES and OPT of the LM5122 family carry their label, other parts none", "[ctas][abt2730][unsimulated]") {
    using F = CTAS::UnsimulatedFunction;
    using Pins = std::vector<std::pair<std::string, F>>;
    const Pins both{{"RES", F::OverloadRestart}, {"OPT", F::SyncOutput}}, restart{{"RES", F::OverloadRestart}};
    json d = lm5122_synchronous();
    CHECK(CTAS::unsimulated_pins(d) == both);   // as catalogued
    const std::vector<std::pair<std::string, Pins>> table{
        {"LM5122", both}, {"LM5122-Q1", both}, {"LM5122ZA", both}, {"LM25122-Q1", both},
        {"LM5121", restart}, {"LM5121-Q1", restart}, {"LM5117", {}}, {"LM5175", {}}};
    for (const auto& [part, pins] : table) {
        INFO(part);
        lm5122_datasheet(d)["part"]["partNumber"] = part;
        CHECK(CTAS::unsimulated_pins(d) == pins);
    }
}

TEST_CASE("COMP law: a peak-current part without the printed offset and gain is refused, naming what is missing",
          "[ctas][abt3624][controlinput]") {
    const std::string ci = kEl + "controlInput";
    const auto c = lm5122_circuit();
    json d = lm5122_synchronous();
    json& in = lm5122_electrical(d)["controlInput"];
    const json printed = in;
    CHECK_NOTHROW(lower(d, c));
    in.erase("gain");
    check_refusal(typed_error([&] { lower(d, c); }), CtasConversionReason::MissingDatasheetField, {ci + ".gain"});
    in = printed;
    in.erase("offset");
    check_refusal(typed_error([&] { lower(d, c); }), CtasConversionReason::MissingDatasheetField, {ci + ".offset"});
    in = {{"pin", "COMP"}};   // as the catalogue states LM3478 and LM3481
    check_refusal(typed_error([&] { lower(d, c); }), CtasConversionReason::MissingDatasheetField, {ci + ".offset", ci + ".gain"});
    in = printed;
    in["gain"] = {{"nominal", 0.0}};
    check_refusal(typed_error([&] { lower(d, c); }), CtasConversionReason::InvalidDatasheetValue, {ci + ".gain"});
    lm5122_electrical(d).erase("controlInput");   // TPS54360, LM5001-Q1
    check_refusal(typed_error([&] { lower(d, c); }), CtasConversionReason::MissingDatasheetField, {ci});
}

TEST_CASE("bootstrap charge pump: read as printed; bcpBoot and bcpSw appear only when the circuit asks for it; refused, typed, "
          "where a field is missing or wrong or a condition it names is not modelled", "[ctas][bst175][bootstrappump]") {
    using Pin = std::pair<std::string, std::string>;
    using Cond = CTAS::BootstrapChargePump::Condition;
    const std::string bp = kEl + "bootstrapChargePump.";
    CHECK_FALSE(CTAS::bootstrap_charge_pump(lm5122_supplied()));
    const json d = lm5122_bootstrap_pump(lm5122_enabled(lm5122_supplied()));
    const auto p = CTAS::bootstrap_charge_pump(d);
    REQUIRE(p);
    CHECK(p->bootPin == "BST");
    CHECK(p->switchNodePin == "SW");
    CHECK_THAT(p->chargeCurrent, WithinRel(200e-6, 1e-12));
    REQUIRE(p->regulation.size() == 2);
    CHECK(p->regulation[0] == std::pair{9.0, 6.2});
    CHECK(p->regulation[1] == std::pair{12.0, 8.5});
    CHECK(p->enabledBy == std::vector<Cond>{Cond::Enable, Cond::InputUvlo});
    CHECK(p->pinPorts == std::vector<Pin>{{"BST", "bcpBoot"}, {"SW", "bcpSw"}});

    auto c = lm5122_circuit();
    c.internalSupply = c.enableInput = true;
    const json bare = lower(d, c);
    CHECK(bare == lower(lm5122_enabled(lm5122_supplied()), c));   // not asked for: the block is not read
    c.bootstrapChargePump = true;
    const json leaf = lower(d, c);
    for (const char* q : {"bcpBoot", "bcpSw"}) { INFO(q); CHECK_FALSE(has_port(bare, q)); CHECK(has_port(leaf, q)); }
    CHECK_THAT(emit(leaf), ContainsSubstring("BBcpCharge"));

    // A condition the leaf does not model is refused, never dropped.
    for (const bool supplied : {false, true}) {
        CAPTURE(supplied);
        auto c1 = lm5122_circuit();
        c1.bootstrapChargePump = true;
        c1.internalSupply = supplied;
        c1.enableInput = !supplied;
        check_refusal(typed_error([&] { lower(d, c1); }), CtasConversionReason::Unsupported,
                      {supplied ? "context.enableInput" : "context.internalSupply", bp + "enabledBy"});
    }
    check_refusal(typed_error([&] { lower(lm5122_enabled(lm5122_supplied()), c); }), CtasConversionReason::MissingDatasheetField,
                  {kEl + "bootstrapChargePump"});
    for (const char* k : {"bootPin", "switchNodePin", "chargeCurrent", "regulation", "enabledBy"}) {
        INFO(k);
        json x = d;
        lm5122_electrical(x)["bootstrapChargePump"].erase(k);
        check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField, {bp + k});
    }
    json x = d;
    lm5122_electrical(x)["bootstrapChargePump"]["chargeCurrent"]["current"] = {{"nominal", 0.0}};
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::InvalidDatasheetValue, {bp + "chargeCurrent.current"});
    x = d;
    lm5122_electrical(x)["bootstrapChargePump"]["switchNodePin"] = "BST";
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::InvalidDatasheetValue, {bp + "bootPin", bp + "switchNodePin"});
    x = d;
    lm5122_electrical(x)["bootstrapChargePump"]["bootPin"] = "BOOT";   // not a pin of the part
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::InvalidDatasheetValue, {bp + "bootPin"});
    x = d;
    auto& reg = lm5122_electrical(x)["bootstrapChargePump"]["regulation"];
    std::swap(reg[0], reg[1]);
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::InvalidDatasheetValue, {bp + "regulation[1].switchNodeVoltage"});
    for (const json& e : {json{"enable", "enable"}, json{"VCC above UV"}}) {
        INFO(e.dump());
        x = d;
        lm5122_electrical(x)["bootstrapChargePump"]["enabledBy"] = e;
        check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::InvalidDatasheetValue, {bp + "enabledBy"});
    }
    x = lm5122_bootstrap_pump(lm5122_supplied());   // enabledBy names electrical.enable, which this record lacks
    auto c2 = lm5122_circuit();
    c2.internalSupply = c2.bootstrapChargePump = true;
    check_refusal(typed_error([&] { lower(x, c2); }), CtasConversionReason::MissingDatasheetField, {kEl + "enable"});
}

TEST_CASE("bootstrap charge pump, LM5121's third condition: the disconnect switch's gate-source detection is read from "
          "disconnectSwitchGate, gets its own latch on ports bcpDg / bcpDs, and is refused, typed, where the record lacks it",
          "[ctas][bst175][bst180][bootstrappump]") {
    using Pin = std::pair<std::string, std::string>;
    using Cond = CTAS::BootstrapChargePump::Condition;
    const std::string gs = kEl + "disconnectSwitchGate.gateSourceDetection";
    const json base = lm5122_bootstrap_pump(lm5122_disconnect_switch(lm5122_enabled(lm5122_supplied())));
    const json d = lm5121_gate_source_pump(base);
    const auto g = CTAS::disconnect_switch_gate(d);
    REQUIRE(g);
    REQUIRE(g->gateSourceDetection);
    CHECK(g->gateSourceDetection->threshold == 5.4);
    CHECK(g->gateSourceDetection->hysteresis == std::optional<double>{0.2});
    CHECK_FALSE(CTAS::disconnect_switch_gate(base)->gateSourceDetection);
    const auto p = CTAS::bootstrap_charge_pump(d);
    REQUIRE(p);
    CHECK(p->enabledBy == std::vector<Cond>{Cond::Enable, Cond::InputUvlo, Cond::GateSourceDetection});
    CHECK(p->pinPorts == std::vector<Pin>{{"BST", "bcpBoot"}, {"SW", "bcpSw"}, {"DG", "bcpDg"}, {"DS", "bcpDs"}});
    CHECK(CTAS::bootstrap_charge_pump(base)->pinPorts == std::vector<Pin>{{"BST", "bcpBoot"}, {"SW", "bcpSw"}});

    auto c = lm5122_circuit();
    c.internalSupply = c.enableInput = c.bootstrapChargePump = true;
    const json two = lower(base, c), three = lower(d, c);
    for (const char* q : {"bcpDg", "bcpDs"}) { INFO(q); CHECK_FALSE(has_port(two, q)); CHECK(has_port(three, q)); }
    CHECK_THAT(emit(three), ContainsSubstring("BcpVgs"));
    CHECK_THAT(emit(two), !ContainsSubstring("BcpVgs"));

    // The block it names must be there; the latch needs the printed hysteresis.
    json x = d;
    lm5122_electrical(x)["disconnectSwitchGate"].erase("gateSourceDetection");
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField, {gs});
    x = d;
    lm5122_electrical(x).erase("disconnectSwitchGate");
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField, {kEl + "disconnectSwitchGate"});
    x = d;
    lm5122_electrical(x)["disconnectSwitchGate"]["gateSourceDetection"].erase("hysteresis");
    CHECK(CTAS::bootstrap_charge_pump(x));   // read: the hysteresis is optional in the record
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField, {gs + ".hysteresis"});
    x = d;
    lm5122_electrical(x)["disconnectSwitchGate"]["gateSourceDetection"]["hysteresis"] = {{"nominal", 6.0}};
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::InvalidDatasheetValue, {gs + ".hysteresis"});
    x = d;
    lm5122_electrical(x)["disconnectSwitchGate"]["gateSourceDetection"].erase("threshold");
    check_refusal(typed_error([&] { lower(x, c); }), CtasConversionReason::MissingDatasheetField, {gs + ".threshold"});
}

// Alf ruling 225 (2026-12-25): a soft start whose sheet prints no clamp and no reference offset. LM5117 SNVS698 and LM25117
// 7.3.6: "regulates the FB pin to the SS pin voltage or the internal 0.8-V reference, whichever is lower. The internal 10-uA
// soft-start current source gradually increases the voltage on an external soft-start capacitor connected to the SS pin."
// The pin is charged at the full printed current with no clamp, and the amplifier regulates to min(V_ref, V(SS)).
TEST_CASE("soft start without a printed clamp or offset (LM5117 / LM25117 form): unclamped ramp, the lower of SS and the "
          "reference wins", "[ctas][ruling225][softstart]") {
    auto expression = [](const json& leaf, const std::string& name) -> std::string {
        for (const auto& k : leaf.at("components"))
            if (k.at("name") == name) return k.at("data").at("behavioral").at("output").at("expression").get<std::string>();
        FAIL("the leaf has no component " + name);
        return {};
    };
    auto amplifier = [&](const json& leaf) {
        for (const auto& k : leaf.at("components"))
            if (k.at("name") == "EaGm" || k.at("name") == "EaIn") return expression(leaf, k.at("name").get<std::string>());
        FAIL("the leaf has no internal error amplifier");
        return std::string();
    };
    // The LM5122 row with the softStart block of the LM5117 / LM25117 catalogue rows (TAS/data/controllers.ndjson): 7 / 10 /
    // 12 uA into SS, reference lowerOfSoftStartAndReference, no clampVoltage, no referenceOffset.
    const json clamped = lm5122_supplied();
    json d = clamped;
    lm5122_electrical(d)["softStart"] = {{"pin", "SS"}, {"chargeCurrent", {{"minimum", 7e-6}, {"nominal", 10e-6}, {"maximum", 12e-6}}},
                                         {"reference", "lowerOfSoftStartAndReference"}};
    CTAS::CtasContext c = lm5122_circuit();
    c.softStart = c.internalErrorAmplifier = true;

    const std::optional<CTAS::SoftStartModel> m = CTAS::soft_start(d);
    REQUIRE(m);
    CHECK_FALSE(m->clampVoltage);
    CHECK_FALSE(m->referenceOffset);
    CHECK_THAT(m->chargeCurrent, WithinRel(10e-6, 1e-12));

    const json leaf = lower(d, c);
    CHECK(has_port(leaf, "ss"));
    // The charge is the printed current and nothing else: no clamp term in the law.
    const std::string iss = expression(leaf, "Iss");
    REQUIRE(iss.size() > 2);
    CHECK(iss.front() == '(');
    CHECK(iss.back() == ')');
    CHECK_THAT(std::stod(iss.substr(1, iss.size() - 2)), WithinRel(10e-6, 1e-12));
    // The amplifier's error is min(V_ref, V(ss)) - V(fb): no offset added to V(ss).
    const std::string ea = amplifier(leaf);
    CHECK_THAT(ea, ContainsSubstring(",v(ss,ref))-v(fb,ref))"));
    CHECK_THAT(ea, !ContainsSubstring("v(ss,ref)+("));
    emit(leaf);

    // With the internal supply the same unclamped charge flows only once its lockout allows the part to run.
    c.internalSupply = true;
    const std::string held = expression(lower(d, c), "Iss");
    CHECK(held == "v(u,ref)*(" + iss + ")");
    c.internalSupply = false;

    // The record with a printed clamp and offset keeps both: the clamp in the charge law, the offset in the amplifier.
    const json withClamp = lower(clamped, c);
    CHECK(expression(withClamp, "Iss") != iss);
    CHECK_THAT(amplifier(withClamp), ContainsSubstring("v(ss,ref)+("));

    // Only one of the two absent: each is read where printed.
    json onlyOffset = d;
    lm5122_electrical(onlyOffset)["softStart"]["referenceOffset"] = -0.015;
    CHECK_THAT(amplifier(lower(onlyOffset, c)), ContainsSubstring("v(ss,ref)+("));
    CHECK(expression(lower(onlyOffset, c), "Iss") == iss);

    // A two-stage charge without a printed clamp lowers; its initial stage still needs a voltage above 0.
    json twoStage = d;
    lm5122_electrical(twoStage)["softStart"]["initialStage"] = {{"chargeCurrent", 52e-6}, {"untilVoltage", 0.5}};   // test input
    emit(lower(twoStage, c));
    lm5122_electrical(twoStage)["softStart"]["initialStage"]["untilVoltage"] = 0.0;
    check_refusal(typed_error([&] { lower(twoStage, c); }), CtasConversionReason::InvalidDatasheetValue, {kEl + "softStart.initialStage"});

    // Forced diode emulation is read against the pin's clamp: without one it is still refused (unchanged by ruling 225).
    json forced = lm5122_zero_cross(d);
    lm5122_electrical(forced)["softStart"]["diodeEmulationBelow"] = 0.8;   // test input
    check_refusal(typed_error([&] { lower(forced, c); }), CtasConversionReason::MissingDatasheetField, {kEl + "softStart.clampVoltage"});
}

TEST_CASE("supply lockout: a sheet that prints the rising threshold and the hysteresis sets the falling one",
          "[ctas][abt3049][supply]") {
    // TI LM25117: the catalogue row (TAS/data/controllers.ndjson at c7e5c3d, fixtures/lm25117.json). Its uvlo[side=input]
    // states only VCC rising 4.0 V; the sheet (SNVS714F p.7) prints VCC under-voltage hysteresis 0.2 V and no falling
    // threshold.
    std::ifstream f(std::string(CTAS_TEST_FIXTURES) + "/lm25117.json");
    REQUIRE(f);
    const json row = json::parse(f);
    const auto uvlo = [](json& d) -> json& {
        for (auto& u : d["controller"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["uvlo"])
            if (u.at("side") == "input") return u;
        throw std::logic_error("the LM25117 row has no uvlo of side input");
    };
    const std::string p = kEl + "uvlo[side=input].";
    // The row as stored: neither a falling threshold nor a hysteresis, a typed refusal naming both slots.
    check_refusal(typed_error([&] { CTAS::internal_supply(row); }), CtasConversionReason::MissingDatasheetField,
                  {p + "stopThreshold", p + "hysteresisVoltage"});
    // The row plus the printed hysteresis: falling = 4.0 - 0.2 V.
    json d = row;
    uvlo(d)["hysteresisVoltage"] = 0.2;
    const auto s = CTAS::internal_supply(d);
    REQUIRE(s);
    CHECK_THAT(s->uvloStart, WithinRel(4.0, 1e-12));
    CHECK_THAT(s->uvloStop, WithinRel(3.8, 1e-12));
    // A printed falling threshold is read as printed (TEST INPUT 3.7 V).
    json st = row;
    uvlo(st)["stopThreshold"] = 3.7;
    CHECK_THAT(CTAS::internal_supply(st)->uvloStop, WithinRel(3.7, 1e-12));
    // A hysteresis that does not leave the falling threshold below the rising one refuses (TEST INPUT 0 V).
    json bad = row;
    uvlo(bad)["hysteresisVoltage"] = 0.0;
    check_refusal(typed_error([&] { CTAS::internal_supply(bad); }), CtasConversionReason::InvalidDatasheetValue,
                  {p + "hysteresisVoltage"});
}
