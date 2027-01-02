#include "CtasConverter.hpp"
#include "DimensionJson.hpp"
#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace CTAS {
using nlohmann::json;

namespace {
const json& controller_of(const json& peas) {
    if (peas.contains("controller")) return peas.at("controller");
    throw std::runtime_error("ctas_to_cias: document has no 'controller'");
}

// Number -> expression/parameter text (same precision idiom as the CIAS emitter).
std::string num(double v) {
    std::ostringstream os;
    os.precision(10);
    os << v;
    return os.str();
}

const std::string kDs = "manufacturerInfo.datasheetInfo.";
const std::string kArr = kDs + "electrical.gateDrive.outputArrangement";

[[noreturn]] void fail(CtasConversionReason reason, std::vector<std::string> missing, const std::string& message);

// A slot the schema types as "number or band" (controller.json $defs numberOrBand / nonNegativeNumberOrBand /
// fractionNumberOrBand): a bare number (a record written before the band) or a PEAS dimensionWithTolerance holding the
// printed Min / Typ / Max. The PEAS resolver alone collapses it: nominal -> (minimum + maximum) / 2 -> maximum -> minimum,
// and a bare number passes through unchanged. The resolver throws a plain std::runtime_error when the value holds none of
// the three figures (an empty band); here that becomes the typed refusal InvalidDatasheetValue naming `path`.
double number_or_band(const json& value, const std::string& path) {
    try {
        return PEAS::resolve_dimensional_values(value);
    } catch (const std::runtime_error&) {
        fail(CtasConversionReason::InvalidDatasheetValue, {path},
             path + " states neither a number nor a band with a minimum, a nominal or a maximum");
    }
}

// The control law a controller states, and the document path of its block: datasheetInfo.controlLaw for a catalogue part
// (manufacturerInfo present), the ideal `behavioral` block otherwise.
struct Law {
    const json* block = nullptr;
    std::string path;      // "behavioral" | "manufacturerInfo.datasheetInfo.controlLaw"
    bool part = false;     // the law of a catalogue part
    // V: the drive rails a part's scheme runs on, which its law never states: the 0 / 1 logic levels when the record
    // states gateDrive.outputLevels, else CtasContext::driveHigh / driveLow. An ideal block states its own.
    std::optional<double> driveHigh, driveLow;
    // The duty limit per clock cycle that the part's clock, gate outputs and pins impose on top of the law's own
    // maximumDutyCycle (the smallest wins): an alternating pair's forced off time 1 - t_off f_clock, an onOffTimeR
    // clock's t_on / (t_on + t_off), a pinRatio dutyCycleClamp. Set by lower_scheme, never read from the record.
    std::optional<double> forcedDutyLimit;
    // lineDutyLimiter (peakCurrentMode): the printed rows, applied in the leaf on the limiter pin's voltage (ports
    // lineP / lineM). Set by lower_scheme.
    std::vector<std::pair<double, double>> lineLimiterPoints;
    bool contains(const char* k) const { return block->contains(k); }
    const json& at(const char* k) const { return block->at(k); }
    std::string field(const std::string& k) const { return path + "." + k; }
};

// A combination controller (datasheetInfo.stages, ruling 255: a PFC stage and a DC/DC stage in one chip) states its blocks
// per stage and no lowering reads them yet. Both readers of a part (law_of, datasheet_of) refuse it, so no function answers
// from the part-level block alone.
void refuse_stages(const json& datasheetInfo) {
    if (datasheetInfo.contains("stages"))
        fail(CtasConversionReason::Unsupported, {kDs + "stages"},
             "a controller with a PFC and a DC/DC stage in one chip (datasheetInfo.stages) is not lowered yet");
}

// The one reader of a controller's law; nullopt when it states none. A catalogue part carries printed values only, so an
// ideal `behavioral` block on one is refused.
std::optional<Law> law_of(const json& ctrl) {
    if (!ctrl.contains("manufacturerInfo")) {
        if (!ctrl.contains("behavioral")) return std::nullopt;
        return Law{&ctrl.at("behavioral"), "behavioral", false, {}, {}};
    }
    if (ctrl.contains("behavioral"))
        fail(CtasConversionReason::DesignValueOnPart, {"behavioral"},
             "a catalogue part (manufacturerInfo present) states an ideal behavioral block; its printed law belongs in " +
                 kDs + "controlLaw");
    const json& m = ctrl.at("manufacturerInfo");
    if (!m.is_object() || !m.contains("datasheetInfo")) return std::nullopt;
    refuse_stages(m.at("datasheetInfo"));
    if (!m.at("datasheetInfo").contains("controlLaw")) return std::nullopt;
    return Law{&m.at("datasheetInfo").at("controlLaw"), kDs + "controlLaw", true, {}, {}};
}

// Field access on the law. No magic defaults: a missing field the lowering needs is an error (the schema documents no
// default for any of them).
std::string req_str(const Law& b, const char* k) {
    if (!b.contains(k))
        fail(CtasConversionReason::MissingBehavioralField, {b.field(k)}, b.path + " is missing required '" + k + "'");
    return b.at(k).get<std::string>();
}
double req_num(const Law& b, const char* k) {
    if (!b.contains(k))
        fail(CtasConversionReason::MissingBehavioralField, {b.field(k)},
             b.path + " is missing '" + k + "' (no documented default exists)");
    return b.at(k).get<double>();
}
std::optional<double> opt_num(const Law& b, const char* k) {
    if (!b.contains(k)) return std::nullopt;
    return b.at(k).get<double>();
}
// The modulator's duty limit: the law's maximumDutyCycle and the gate outputs' forced limit, the smaller; nullopt = none.
std::optional<double> duty_limit(const Law& b) {
    const std::optional<double> own = opt_num(b, "maximumDutyCycle");
    if (own && (*own <= 0.0 || *own >= 1.0))
        throw std::runtime_error("ctas_to_cias: maximumDutyCycle must lie in (0, 1)");
    if (!b.forcedDutyLimit) return own;
    return own ? std::min(*own, *b.forcedDutyLimit) : b.forcedDutyLimit;
}
double drive_rail(const Law& b, const char* k, const std::optional<double>& ofPart) {
    if (!b.part) return req_num(b, k);
    if (!ofPart)
        fail(CtasConversionReason::MissingBehavioralField, {std::string("context.") + k},
             "the part states no electrical.gateDrive.outputLevels, and the circuit gives no " + std::string(k));
    return *ofPart;
}
double drive_high(const Law& b) { return drive_rail(b, "driveHigh", b.driveHigh); }
double drive_low(const Law& b) { return drive_rail(b, "driveLow", b.driveLow); }

// A part's drive rails are never part of its printed law.
void check_no_rails_in_part_law(const Law& b) {
    if (!b.part) return;
    for (const char* k : {"driveHigh", "driveLow"})
        if (b.contains(k))
            fail(CtasConversionReason::DesignValueOnPart, {b.field(k)},
                 "a catalogue part's law states the design value " + std::string(k) + ", which the circuit sets");
}

// Every component atom is a complete PEAS document — the required `inputs` seed included —
// so the emitted brick is CIAS-schema-valid end to end (component.data must validate against
// peas.json; an atom without `inputs` would be a schema-illegal intermediate). The AAS/TDAS
// designRequirements seeds require their family `deviceType` discriminator; the PEAS-native
// behavioral seed carries no required fields.
json seed_inputs(const char* deviceType) {
    return json{{"designRequirements", json{{"deviceType", deviceType}}}};
}
json seed_inputs_behavioral() { return json{{"designRequirements", json::object()}}; }

// ── PEAS/AAS/TDAS component atoms (inline PEAS docs, RFC 0001 §6/§7) ──────────────────────────

// AAS comparator. threshold/hysteresis are OMITTED when not given: the AAS schema documents
// "absent = 0 (ideal)" for both, so absence is the faithful encoding, not a fabricated value.
json comparator_atom(double vHigh, double vLow,
                     std::optional<double> thr = std::nullopt,
                     std::optional<double> hyst = std::nullopt) {
    json atom;
    json& e = atom["analog"]["comparator"]["behavioral"];
    e["outputHigh"] = vHigh;
    e["outputLow"] = vLow;
    if (thr) e["threshold"] = *thr;
    if (hyst) e["hysteresis"] = *hyst;
    atom["inputs"] = seed_inputs("comparator");
    return atom;
}

// TDAS oscillator (fixed or VCO when vcoGain is given).
json oscillator_atom(const char* shape, double f, double amp, double off,
                     std::optional<double> duty = std::nullopt,
                     std::optional<double> vcoGain = std::nullopt) {
    json atom;
    json& b = atom["timeBase"]["oscillator"]["behavioral"];
    b["shape"] = shape;
    b["frequency"] = f;
    b["amplitude"] = amp;
    b["offset"] = off;
    if (duty) b["dutyCycle"] = *duty;
    if (vcoGain) b["frequencyControl"] = json{{"gain", *vcoGain}};
    atom["inputs"] = seed_inputs("oscillator");
    return atom;
}

// TDAS SR latch.
json latch_atom(double setThr, double rstThr, double hi, double lo, const char* dominance) {
    json atom;
    json& b = atom["timeBase"]["latch"]["behavioral"];
    b["setThreshold"] = setThr;
    b["resetThreshold"] = rstThr;
    b["outputHigh"] = hi;
    b["outputLow"] = lo;
    b["dominance"] = dominance;
    atom["inputs"] = seed_inputs("latch");
    return atom;
}

// TDAS monostable timer (one-shot).
json monostable_atom(double hi, double lo, double thr, const char* polarity, double onTime) {
    json atom;
    json& b = atom["timeBase"]["timer"]["behavioral"];
    b["mode"] = "monostable";
    b["outputHigh"] = hi;
    b["outputLow"] = lo;
    b["threshold"] = thr;
    b["polarity"] = polarity;
    b["onTime"] = onTime;
    b["retriggerable"] = false;
    atom["inputs"] = seed_inputs("timer");
    return atom;
}

// PEAS `controlled` nature (behavioral voltage source across own pins out/ref).
json controlled_v_atom(const std::string& expression) {
    json atom;
    json& b = atom["behavioral"];
    b["nature"] = "controlled";
    b["output"] = json{{"quantity", "voltage"},
                       {"across", json::array({"out", "ref"})},
                       {"expression", expression}};
    atom["inputs"] = seed_inputs_behavioral();
    return atom;
}

// PEAS `controlled` nature, current output: injects I = expression from own pin `from` to own pin `to`.
json controlled_i_atom(const std::string& from, const std::string& to, const std::string& expression) {
    json atom;
    json& b = atom["behavioral"];
    b["nature"] = "controlled";
    b["output"] = json{{"quantity", "current"},
                       {"across", json::array({from, to})},
                       {"expression", expression}};
    atom["inputs"] = seed_inputs_behavioral();
    return atom;
}

// The current-sense reset comparator as a continuous transition (ABT #2730): out = 0 below the trip point minus w/2,
// 1 above it plus w/2, linear across, centred on V(inPlus, inMinus) = 0 (the latch reset threshold 0.5 is crossed
// exactly at the trip point, as with the step). w = CtasContext::solverVoltageTolerance. A step (an AAS comparator,
// lowered to a SPICE switch) is discontinuous: when Q1's turn-on moves the sense voltage across the trip point in one
// time step, ngspice's switch step control cuts every retry short of the crossing and the run ends in "timestep too
// small". Pins inPlus / inMinus / out / ref, ref on the leaf's logic ground.
// The transition itself, on a difference x (an atomic SPICE term) and width w; shared with the gate-drive selector.
std::string smooth_step(const std::string& x, double w) {
    return "min(1,max(0," + x + "/(" + num(w) + ")+0.5))";
}
json smooth_comparator_atom(double w) {
    return controlled_v_atom(smooth_step("v(inPlus,inMinus)", w));
}

// Ideal R / C seeds (pins 1 / 2), valued by their design requirement (the CIAS emitter's last-resort source).
json resistor_atom(double r) {
    json atom;
    atom["resistor"] = json::object();
    atom["inputs"] = json{{"designRequirements", json{{"deviceType", "resistor"}, {"resistance", json{{"nominal", r}}}}}};
    return atom;
}
json capacitor_atom(double c) {
    json atom;
    atom["capacitor"] = json::object();
    atom["inputs"] = json{{"designRequirements", json{{"capacitance", json{{"nominal", c}}}}}};
    return atom;
}

// AAS multiplier / integrator (single-ended ideal blocks).
json multiplier_atom(double gain) {
    json atom;
    atom["analog"]["multiplier"]["behavioral"] = json{{"gain", gain}};
    atom["inputs"] = seed_inputs("multiplier");
    return atom;
}
json integrator_atom(double gain, double outLow, double outHigh) {
    json atom;
    atom["analog"]["integrator"]["behavioral"] =
        json{{"gain", gain}, {"outputLow", outLow}, {"outputHigh", outHigh}};
    atom["inputs"] = seed_inputs("integrator");
    return atom;
}

json C(const char* nm, const char* pin) { return json{{"component", nm}, {"pin", pin}}; }
json P(const char* nm) { return json{{"port", nm}}; }
json cn(const char* nm, std::vector<json> eps) { return json{{"name", nm}, {"endpoints", eps}}; }
json port(const char* nm) { return json{{"name", nm}}; }
json comp(const char* nm, json data) { return json{{"name", nm}, {"data", std::move(data)}}; }

// A net named "0" is the SPICE global-ground idiom of the CIAS emitter (a net not exposed at a
// port takes its own name as the node name; node 0 is ground). It is used ONLY where an internal
// TDAS atom needs a DC reference (oscillator/latch/timer returns) — every such net still has the
// schema-required >= 2 endpoints.

// ── synchronousRectifier (pre-existing) ───────────────────────────────────────────────────────

// Current-sensed SR: two comparators read the tank-current sign (senseP/senseM) and gate the two
// rectifying diagonals (gA/gB). The robust choice for resonant converters — no per-switch
// self-feedback.
json sync_rect_current(const std::string& name, double vH, double vL, double thr, double hyst) {
    json leaf; leaf["name"] = name;
    leaf["ports"] = json::array({port("senseP"), port("senseM"), port("gA"), port("gB")});
    leaf["components"] = json::array({
        comp("CmpA", comparator_atom(vH, vL, thr, hyst)),
        comp("CmpB", comparator_atom(vH, vL, thr, hyst))});
    leaf["connections"] = json::array({
        cn("senseP", {C("CmpA","inPlus"),  C("CmpB","inMinus"), P("senseP")}),
        cn("senseM", {C("CmpA","inMinus"), C("CmpB","inPlus"),  P("senseM")}),
        cn("gA", {C("CmpA","out"), P("gA")}), cn("gB", {C("CmpB","out"), P("gB")})});
    return leaf;
}

// Vds-emulating SR: one comparator per SR switch senses that switch's drain-source (nodeC/nodeD vs
// vSense/gSense) and gates it like its body diode. Provided for completeness; current sensing is
// preferred for resonant SR (Vds emulation is a tight self-feedback loop prone to mis-commutation).
json sync_rect_vds(const std::string& name, double vH, double vL, double thr, double hyst) {
    json leaf; leaf["name"] = name;
    leaf["ports"] = json::array({port("nodeC"), port("nodeD"), port("vSense"), port("gSense"),
                                 port("gE"), port("gF"), port("gG"), port("gH")});
    leaf["components"] = json::array({
        comp("CmpE", comparator_atom(vH, vL, thr, hyst)),
        comp("CmpF", comparator_atom(vH, vL, thr, hyst)),
        comp("CmpG", comparator_atom(vH, vL, thr, hyst)),
        comp("CmpH", comparator_atom(vH, vL, thr, hyst))});
    leaf["connections"] = json::array({
        cn("nodeC",  {C("CmpE","inPlus"),  C("CmpF","inMinus"), P("nodeC")}),
        cn("nodeD",  {C("CmpG","inPlus"),  C("CmpH","inMinus"), P("nodeD")}),
        cn("vSense", {C("CmpE","inMinus"), C("CmpG","inMinus"), P("vSense")}),
        cn("gSense", {C("CmpF","inPlus"),  C("CmpH","inPlus"),  P("gSense")}),
        cn("gE", {C("CmpE","out"), P("gE")}), cn("gF", {C("CmpF","out"), P("gF")}),
        cn("gG", {C("CmpG","out"), P("gG")}), cn("gH", {C("CmpH","out"), P("gH")})});
    return leaf;
}

[[noreturn]] void fail(CtasConversionReason reason, std::vector<std::string> missing,
                       const std::string& message);
std::string joined(const std::vector<std::string>& v);

// Two-level SR law, current sensing (CTAS a6c6deb behavioral form; UCC24612 SLUSCM5A pp. 6-7 and 7.3.3 is the
// worked example). Each diagonal X has its own law on a drain-source-like signal: for sensing "current" the
// sensed signal of diagonal A is v(senseM, senseP) and of diagonal B v(senseP, senseM), so it is NEGATIVE while
// that diagonal carries forward current, as a conducting SR's VDS is. The levels read on that signal:
//   turn-on   : the gate turns on when the signal falls below turnOnThreshold          (comparator OnX)
//   turn-off  : the gate turns off when the signal rises through turnOffThreshold      (comparator OffX)
//   tON(min)  : a one-shot (TonX, minimumOnTime) fired by the gate's rising edge masks the reset: the gate stays on
//               for at least minimumOnTime whatever the signal does (turn-on ringing cannot turn it off).
//   re-arm    : after a turn-off the gate may turn on again only once the controller is re-armed. UCC24612 7.3.3.3:
//               "armed ... only after TOFFBLANK expires; the TOFFBLANK timer only starts after VD rises 500 mV above
//               VS", i.e. after the switch has STOPPED conducting. The behavioral form states no re-arm level, so the
//               lowering takes "stopped conducting" from the law's own turn-on comparator: the off-blanking one-shot
//               (ToffX, minimumOffTime) fires when the gate is off AND OnX has released (the signal is back above
//               turnOnThreshold) AND the controller is not armed yet; the arm flag FX (a reset-dominant latch) is set
//               by that one-shot and cleared by the gate turning on; set is masked while ToffX runs. No minimumOffTime
//               -> the arm flag is set directly by that condition (no blanking).
//   set       : OnX AND FX AND NOT ToffX, into a SET-dominant latch GX (a turn-on below the turn-off level must win
//               for tON(min) to mean anything: the minimum-on one-shot fires only once the gate is up).
//   reset     : OffX AND NOT TonX.
// All internal logic is 0/1; the gate ports are driveLow + (driveHigh - driveLow) * GX.
// Only sensing "current" is realized: the drainSource leaf has four per-switch comparators, and a two-level law for
// it is refused (Unsupported) until it is built. The levels are stated on the sensed signal; mapping a part's VDS
// levels onto a current-sense signal needs the circuit (sense resistance, R_DS(on), body diode), which the caller
// does (it is not done here).
json lower_sync_rect_two_level(const Law& b, const std::string& name) {
    const double vHigh = drive_high(b);
    const double vLow  = drive_low(b);
    const double on    = req_num(b, "turnOnThreshold");
    const double off   = req_num(b, "turnOffThreshold");
    const std::optional<double> minOn  = opt_num(b, "minimumOnTime");
    const std::optional<double> minOff = opt_num(b, "minimumOffTime");
    // No order is imposed on the two levels: on a VDS the turn-on level lies below the turn-off level (UCC24612
    // -240 mV / -9 mV), but on a current-sense signal it maps ABOVE it (the turn-on level is a body-diode voltage, a
    // near-zero current; the turn-off level is i * R_DS(on), a finite current). The latch and re-arm logic below hold
    // for either order.
    if (minOn && !(*minOn > 0.0))
        fail(CtasConversionReason::InvalidBehavioralValue, {b.field("minimumOnTime")},
             "synchronous rectifier '" + name + "': minimumOnTime must be > 0");
    if (minOff && !(*minOff > 0.0))
        fail(CtasConversionReason::InvalidBehavioralValue, {b.field("minimumOffTime")},
             "synchronous rectifier '" + name + "': minimumOffTime must be > 0");

    json leaf; leaf["name"] = name;
    leaf["ports"] = json::array({port("senseP"), port("senseM"), port("gA"), port("gB")});
    json comps = json::array();
    json conns = json::array();
    json senseP = json::array({P("senseP")});
    json senseM = json::array({P("senseM")});
    json gnd = json::array();
    for (const char x : {'A', 'B'}) {
        const std::string X(1, x);
        auto nm = [&](const char* base) { return std::string(base) + X; };
        // Signal of this diagonal: A reads v(senseM, senseP), B reads v(senseP, senseM).
        json& sigHi = (x == 'A') ? senseM : senseP;   // the node the drain-source-like signal is measured AT
        json& sigLo = (x == 'A') ? senseP : senseM;   // ... and FROM
        // OnX: high while signal < on  <=>  v(sigLo, sigHi) > -on.
        comps.push_back(comp(nm("On").c_str(),  comparator_atom(1.0, 0.0, -on)));
        sigLo.push_back(json{{"component", nm("On")}, {"pin", "inPlus"}});
        sigHi.push_back(json{{"component", nm("On")}, {"pin", "inMinus"}});
        // OffX: high while signal > off.
        comps.push_back(comp(nm("Off").c_str(), comparator_atom(1.0, 0.0, off)));
        sigHi.push_back(json{{"component", nm("Off")}, {"pin", "inPlus"}});
        sigLo.push_back(json{{"component", nm("Off")}, {"pin", "inMinus"}});
        comps.push_back(comp(nm("G").c_str(),   latch_atom(0.5, 0.5, 1.0, 0.0, "set")));
        comps.push_back(comp(nm("F").c_str(),   latch_atom(0.5, 0.5, 1.0, 0.0, "reset")));
        comps.push_back(comp(nm("Drv").c_str(), controlled_v_atom(
            "(" + num(vLow) + ")+(" + num(vHigh - vLow) + ")*v(q,ref)")));
        comps.push_back(comp(nm("SetL").c_str(), controlled_v_atom(
            minOff ? "v(on,ref)*v(f,ref)*(1-v(blk,ref))" : "v(on,ref)*v(f,ref)")));
        comps.push_back(comp(nm("RstL").c_str(), controlled_v_atom(
            minOn ? "v(off,ref)*(1-v(mon,ref))" : "v(off,ref)")));
        comps.push_back(comp(nm("ArmL").c_str(), controlled_v_atom("(1-v(q,ref))*(1-v(on,ref))*(1-v(f,ref))")));
        auto c = [&](const char* base, const char* pin) { return json{{"component", nm(base)}, {"pin", pin}}; };
        auto net = [&](const char* base, std::vector<json> eps) { return json{{"name", nm(base)}, {"endpoints", eps}}; };
        json qEps = {c("G", "outPlus"), c("Drv", "q"), c("ArmL", "q"), c("F", "resetPlus")};
        if (minOn) {
            comps.push_back(comp(nm("Ton").c_str(), monostable_atom(1.0, 0.0, 0.5, "risingEdge", *minOn)));
            qEps.push_back(c("Ton", "trgPlus"));
            conns.push_back(net("mon", {c("Ton", "outPlus"), c("RstL", "mon")}));
            gnd.push_back(c("Ton", "trgMinus")); gnd.push_back(c("Ton", "outMinus"));
        }
        conns.push_back(net("q", qEps));
        conns.push_back(net("on",  {c("On", "out"), c("SetL", "on"), c("ArmL", "on")}));
        conns.push_back(net("off", {c("Off", "out"), c("RstL", "off")}));
        conns.push_back(net("set", {c("SetL", "out"), c("G", "setPlus")}));
        conns.push_back(net("rst", {c("RstL", "out"), c("G", "resetPlus")}));
        conns.push_back(net("f",   {c("F", "outPlus"), c("SetL", "f"), c("ArmL", "f")}));
        if (minOff) {
            comps.push_back(comp(nm("Toff").c_str(), monostable_atom(1.0, 0.0, 0.5, "risingEdge", *minOff)));
            conns.push_back(net("arm", {c("ArmL", "out"), c("Toff", "trgPlus")}));
            conns.push_back(net("blk", {c("Toff", "outPlus"), c("F", "setPlus"), c("SetL", "blk")}));
            gnd.push_back(c("Toff", "trgMinus")); gnd.push_back(c("Toff", "outMinus"));
        } else {
            conns.push_back(net("arm", {c("ArmL", "out"), c("F", "setPlus")}));
        }
        conns.push_back(json{{"name", std::string("g") + X},
                             {"endpoints", {c("Drv", "out"), P(x == 'A' ? "gA" : "gB")}}});
        for (const char* l : {"G", "F"}) {
            gnd.push_back(c(l, "setMinus")); gnd.push_back(c(l, "resetMinus")); gnd.push_back(c(l, "outMinus"));
        }
        for (const char* l : {"Drv", "SetL", "RstL", "ArmL"}) gnd.push_back(c(l, "ref"));
    }
    conns.push_back(cn("senseP", senseP));
    conns.push_back(cn("senseM", senseM));
    conns.push_back(json{{"name", "0"}, {"endpoints", gnd}});
    leaf["components"] = comps;
    leaf["connections"] = conns;
    return leaf;
}

// The SR law: the ONE-LEVEL form (a comparator at `threshold` with a symmetric `hysteresis`, either sensing) or the
// TWO-LEVEL form (turnOnThreshold / turnOffThreshold with optional minimumOnTime / minimumOffTime, sensing
// "current" only; lower_sync_rect_two_level). Still refused, typed (Unsupported, paths in missing()), never lowered
// as another law: the gate timers on the one-level form, the two-level form with sensing "drainSource", and a
// catalogue part stating the law in electrical.syncRectifier (its levels are VDS levels; mapping them onto the sensed
// signal needs the circuit, which this lowering does not have).
json lower_synchronous_rectifier(const json& ctrl, const Law& b, const std::string& name) {
    static const char* const kTwoLevel[] = {"turnOnThreshold", "turnOffThreshold",
                                            "minimumOnTime", "minimumOffTime"};
    std::vector<std::string> unsupported;
    const json* ds = (ctrl.contains("manufacturerInfo") &&
                      ctrl.at("manufacturerInfo").contains("datasheetInfo"))
                         ? &ctrl.at("manufacturerInfo").at("datasheetInfo") : nullptr;
    if (ds && ds->contains("electrical") && ds->at("electrical").contains("syncRectifier")) {
        const json& sr = ds->at("electrical").at("syncRectifier");
        for (const char* k : kTwoLevel)
            if (sr.contains(k))
                unsupported.push_back(std::string("manufacturerInfo.datasheetInfo.electrical.syncRectifier.") + k);
    }
    const bool twoLevel = b.contains("turnOnThreshold") || b.contains("turnOffThreshold");
    const std::string sensing = req_str(b, "sensing");
    if (twoLevel && sensing != "current")
        for (const char* k : kTwoLevel)
            if (b.contains(k)) unsupported.push_back(b.field(k));
    if (!twoLevel)
        for (const char* k : {"minimumOnTime", "minimumOffTime"})
            if (b.contains(k)) unsupported.push_back(b.field(k));
    if (!unsupported.empty())
        fail(CtasConversionReason::Unsupported, unsupported,
             "synchronous rectifier '" + name + "' states a law this lowering does not realize (" +
                 joined(unsupported) + "); realized: the one-level threshold + hysteresis law, and the two-level "
                 "law with its timers for sensing 'current'");
    if (twoLevel) return lower_sync_rect_two_level(b, name);
    const double vHigh = drive_high(b);
    const double vLow  = drive_low(b);
    // threshold: commutation point on the sensed signal. The schema documents no default for it,
    // so an absent threshold throws. hysteresis: the schema documents "0 (or absent) is ideal".
    const double thr   = req_num(b, "threshold");
    const double hyst  = b.block->value("hysteresis", 0.0);
    if (hyst < 0.0)
        throw std::runtime_error("ctas_to_cias: negative hysteresis");
    // behavioral.topology (fullBridge/halfBridge/centerTapped) does not change the leaf: both
    // realizations expose two commutation groups (gA/gB or gE..gH) and the TAS stage wiring maps
    // them onto the actual rectifier switches. It is wiring metadata, not a realization input.
    if (sensing == "current")     return sync_rect_current(name, vHigh, vLow, thr, hyst);
    if (sensing == "drainSource") return sync_rect_vds(name, vHigh, vLow, thr, hyst);
    throw std::runtime_error("ctas_to_cias: sensing '" + sensing + "' not supported (current|drainSource)");
}

// ── voltageModePWM (RFC 0001 §6.1) ────────────────────────────────────────────────────────────
//
// Error input pair (errP/errM) vs a TDAS sawtooth ramp at switchingFrequency, amplitude
// rampAmplitude, offset 0 -> AAS comparator -> gate at driveHigh/driveLow. The ramp RIDES on
// errM (its outMinus is wired to the errM net), so the comparator sees the truly differential
// (errP-errM) - ramp(t): gate is high while the error exceeds the ramp, duty = err/rampAmplitude.
// maximumDutyCycle present -> a `controlled` min() block clamps the error seen by the comparator
// at maximumDutyCycle*rampAmplitude (the ramp crossing that corresponds to the duty limit).
json lower_voltage_mode_pwm(const Law& b, const std::string& name, double fsw, const RampSetting& ramp) {
    const double vH   = drive_high(b);
    const double vL   = drive_low(b);
    const std::optional<double> dmax = duty_limit(b);

    json leaf; leaf["name"] = name;
    leaf["ports"] = json::array({port("errP"), port("errM"), port("gate")});
    if (ramp.kind == RampSetting::Kind::RampPin) {
        // The design's ramp on the RAMP pin (ports rampP / rampM, the pin against the analog ground). Clk: the clock,
        // logic 1 for the first dmax of each period (the part's maximum on time) and 0 for the rest (its off / dead time).
        // Cmp: logic 1 while V(errP, errM) - comparatorOffset > V(rampP, rampM). gate = Clk AND Cmp (the drive levels).
        // Reset: while the clock is off, the pin is discharged through resetResistance. Without a duty limit nothing ends
        // the cycle to reset the ramp: refused.
        if (!dmax)
            fail(CtasConversionReason::MissingDatasheetField, {b.field("maximumDutyCycle"), kDs + "electrical.oscillator"},
                 "a 'rampPin' ramp is reset in the clock's off time, and neither the law nor the oscillator states one");
        const std::string off = num(ramp.comparatorOffset);
        json comps = json::array({
            comp("Clk",   oscillator_atom("square", fsw, 1.0, 0.0, *dmax)),
            comp("Ctl",   controlled_v_atom("v(eP,eM)-(" + off + ")-v(rP,rM)")),
            comp("Cmp",   comparator_atom(1.0, 0.0)),
            comp("Out",   controlled_v_atom("(" + num(vL) + ")+(" + num(vH - vL) + ")*v(c,ref)*v(k,ref)")),
            comp("Reset", controlled_i_atom("rP", "rM", "(1-v(k,g))*v(rP,rM)/(" + num(ramp.resetResistance) + ")"))});
        leaf["ports"].push_back(port("rampP"));
        leaf["ports"].push_back(port("rampM"));
        json conns = json::array({
            cn("errP",  {P("errP"), C("Ctl","eP")}),
            cn("errM",  {P("errM"), C("Ctl","eM")}),
            cn("rampP", {P("rampP"), C("Ctl","rP"), C("Reset","rP")}),
            cn("rampM", {P("rampM"), C("Ctl","rM"), C("Reset","rM")}),
            cn("ctl",   {C("Ctl","out"), C("Cmp","inPlus")}),
            cn("cmp",   {C("Cmp","out"), C("Out","c")}),
            cn("clk",   {C("Clk","outPlus"), C("Out","k"), C("Reset","k")}),
            cn("gate",  {C("Out","out"), P("gate")}),
            json{{"name", "0"}, {"endpoints", json::array({C("Clk","outMinus"), C("Ctl","ref"), C("Cmp","inMinus"),
                                                           C("Out","ref"), C("Reset","g")})}}});
        leaf["components"] = comps;
        leaf["connections"] = conns;
        return leaf;
    }
    const bool ff = ramp.kind == RampSetting::Kind::InputFeedForward;
    // Same component and net order as the behavioural leaf had before the part form, so its decks are unchanged.
    json comps = json::array();
    if (!ff) {
        comps.push_back(comp("Ramp", oscillator_atom("sawtooth", fsw, ramp.amplitude, 0.0)));
    } else {
        // Line feed-forward (part form): a unit sawtooth (on SPICE ground, its DC reference) scaled by
        // fractionOfInput * V(rampInP, rampInM) in a controlled source that rides on errM, so the comparator sees
        // (errP-errM) - fraction*V_in*saw(t) and the duty is err / (fraction*V_in) at every instant.
        leaf["ports"].push_back(port("rampInP"));
        leaf["ports"].push_back(port("rampInM"));
        comps.push_back(comp("Saw",  oscillator_atom("sawtooth", fsw, 1.0, 0.0)));
        comps.push_back(comp("Ramp", controlled_v_atom("(" + num(ramp.fractionOfInput) + ")*v(inP,inM)*v(s,sRef)")));
    }
    comps.push_back(comp("Cmp", comparator_atom(vH, vL)));
    json conns = json::array({cn("ramp", {C("Ramp", ff ? "out" : "outPlus"), C("Cmp","inMinus")}),
                              cn("gate", {C("Cmp","out"), P("gate")})});
    // The ramp's reference rides on errM (fixed: the sawtooth's return; feed-forward: the controlled source's ref).
    json errM = json::array({P("errM"), ff ? C("Ramp","ref") : C("Ramp","outMinus")});
    json rinP = json::array({P("rampInP"), C("Ramp","inP")});
    json rinM = json::array({P("rampInM"), C("Ramp","inM")});
    if (dmax) {
        // The duty clamp sits at maximumDutyCycle of the ramp's peak: fixed -> a constant, feed-forward -> it tracks
        // the input like the ramp does.
        const std::string limit = ff ? "(" + num(*dmax * ramp.fractionOfInput) + ")*v(fP,fM)"
                                     : "(" + num(*dmax * ramp.amplitude) + ")";
        comps.push_back(comp("Clamp", controlled_v_atom("min(v(in,ref)," + limit + ")")));
        conns.push_back(cn("errP", {P("errP"), C("Clamp","in")}));
        errM.push_back(C("Clamp","ref"));
        conns.push_back(cn("errM", errM));
        conns.push_back(cn("ctl",  {C("Clamp","out"), C("Cmp","inPlus")}));
        if (ff) { rinP.push_back(C("Clamp","fP")); rinM.push_back(C("Clamp","fM")); }
    } else {
        conns.push_back(cn("errP", {P("errP"), C("Cmp","inPlus")}));
        conns.push_back(cn("errM", errM));
    }
    if (ff) {
        conns.push_back(cn("saw", {C("Saw","outPlus"), C("Ramp","s")}));
        conns.push_back(cn("rampInP", rinP));
        conns.push_back(cn("rampInM", rinM));
        conns.push_back(json{{"name", "0"}, {"endpoints", json::array({C("Saw","outMinus"), C("Ramp","sRef")})}});
    }
    leaf["components"] = comps;
    leaf["connections"] = conns;
    return leaf;
}

const std::string kSlopeRamp = kDs + "electrical.slopeCompensation.ramp";
const json* datasheet_of(const json& ctrl);
double law_positive(const json& o, const char* k, const std::string& path);

// The printed ramp of a peakCurrentMode part (electrical.slopeCompensation.ramp). A part whose record states no ramp, or
// one the sheet does not size, is refused: its ramp is unknown, which is not a ramp of zero.
SlopeRamp part_slope_ramp(const json& ctrl, const Law& b) {
    if (b.contains("slopeCompensation"))
        fail(CtasConversionReason::DesignValueOnPart, {b.field("slopeCompensation")},
             "a catalogue part states its ramp in electrical.slopeCompensation.ramp, not the design value slopeCompensation");
    const json* ds = datasheet_of(ctrl);
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("slopeCompensation"))
        fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.slopeCompensation"},
             "the record does not say whether this peak-current-mode part adds a slope ramp");
    const json& sc = ds->at("electrical").at("slopeCompensation");
    if (!sc.contains("ramp"))
        fail(CtasConversionReason::MissingDatasheetField, {kSlopeRamp},
             "the record states the part's slope compensation and not the ramp's size");
    const json& r = sc.at("ramp");
    if (!r.contains("kind"))
        fail(CtasConversionReason::MissingBehavioralField, {kSlopeRamp + ".kind"}, "electrical.slopeCompensation.ramp states no kind");
    const std::string kind = r.at("kind").get<std::string>();
    auto pin = [&](const char* k) -> std::string {
        if (!r.contains(k) || !r.at(k).is_string() || r.at(k).get<std::string>().empty())
            fail(CtasConversionReason::MissingBehavioralField, {kSlopeRamp + "." + k}, "a '" + kind + "' ramp states no " + k);
        return r.at(k).get<std::string>();
    };
    SlopeRamp out;
    if (kind == "none") {
        out.kind = SlopeRamp::Kind::None;
    } else if (kind == "perCycle") {
        out.kind = SlopeRamp::Kind::PerCycle;
        out.amplitude = law_positive(r, "amplitude", kSlopeRamp);
        if (r.contains("pinCurrentAmplitude")) out.pinCurrentAmplitude = law_positive(r, "pinCurrentAmplitude", kSlopeRamp);
    } else if (kind == "perCycleFromPin") {
        out.kind = SlopeRamp::Kind::PerCycleFromPin;
        out.pin = pin("pin");
        out.gain = law_positive(r, "gain", kSlopeRamp);
    } else if (kind == "slope") {
        out.kind = SlopeRamp::Kind::Slope;
        out.rate = law_positive(r, "rate", kSlopeRamp);
    } else if (kind == "programmedByResistor") {
        out.kind = SlopeRamp::Kind::ProgrammedByResistor;
        out.pin = pin("programmingPin");
        out.k = law_positive(r, "k", kSlopeRamp);
    } else if (kind == "currentRampByResistor") {
        // Alf ruling 230 (UCC2897A SLUS829G p14 8.3.1.7-8.3.1.8, p32 Eq 27): a current out of the current-sense pin.
        out.kind = SlopeRamp::Kind::CurrentRampByResistor;
        out.pin = pin("programmingPin");
        out.k = law_positive(r, "k", kSlopeRamp);
        if (!r.contains("reachedAt"))
            fail(CtasConversionReason::MissingBehavioralField, {kSlopeRamp + ".reachedAt"},
                 "a 'currentRampByResistor' ramp states no reachedAt");
        if (r.at("reachedAt") != "oscillatorOnTime")
            fail(CtasConversionReason::Unsupported, {kSlopeRamp + ".reachedAt"},
                 "a 'currentRampByResistor' ramp is lowered when it reaches k / R at the oscillator's on-time only");
        out.reachedAt = SlopeRamp::ReachedAt::OscillatorOnTime;
    } else if (kind == "pinCurrentPerCycle") {
        // Alf ruling 235 (LM5045 SNVS699I p9, p17 6.3.10, p23 Eq 5): a current of fixed size per clock period out of a pin
        // of its own (SLOPE), never the current-sense pin.
        out.kind = SlopeRamp::Kind::PinCurrentPerCycle;
        out.pin = pin("pin");
        out.pinCurrentAmplitude = law_positive(r, "pinCurrentAmplitude", kSlopeRamp);
        if (b.contains("currentSense") && b.at("currentSense").is_object() && b.at("currentSense").contains("pin") &&
            b.at("currentSense").at("pin") == out.pin)
            fail(CtasConversionReason::InvalidDatasheetValue, {kSlopeRamp + ".pin", b.field("currentSense.pin")},
                 "a 'pinCurrentPerCycle' ramp flows out of a pin of its own, and " + out.pin + " is the current-sense pin");
    } else if (kind == "notPrinted") {
        fail(CtasConversionReason::MissingDatasheetField, {kSlopeRamp},
             "the part has a slope ramp whose size the datasheet does not print");
    } else {
        fail(CtasConversionReason::Unsupported, {kSlopeRamp + ".kind"},
             "a slopeCompensation ramp of kind '" + kind + "' is not lowered for peakCurrentMode");
    }
    return out;
}

// The ramp as the leaf realises it: a sawtooth (component Slope, in phase with the clock: 0 at the clock edge, `sawtooth`
// volts at the end of the period) and the term the Sense block adds after the sense gain, i.e. at the PWM comparator.
struct SlopeSawtooth {
    double sawtooth = 0.0;             // V; with fromPin V per V of the pin
    bool fromPin = false;              // the term is scaled by V(rampInP, rampInM): the leaf has those ports
    std::optional<double> pinCurrent;  // A at the end of the period, out of the current-sense pin
    bool atComparator = true;          // false: the part adds no voltage at the comparator, only pinCurrent (currentRampByResistor)
    bool whileOn = false;              // pinCurrent flows only while the PWM latch is on (currentRampByResistor)
    bool ownPin = false;               // pinCurrent flows out of a pin of its own, ports slopeCurrentP / slopeCurrentM, not
                                       // out of the current-sense pin (pinCurrentPerCycle)
    std::string term() const { return fromPin ? "+v(inP,inM)*v(rampP,rampM)" : "+v(rampP,rampM)"; }
};

// nullopt: no ramp (the ideal block states none, or the part's ramp is of kind none).
std::optional<SlopeSawtooth> slope_sawtooth(const json& ctrl, const Law& b, double fsw, const CtasContext& ctx) {
    SlopeSawtooth out;
    if (!b.part) {
        const std::optional<double> rate = opt_num(b, "slopeCompensation");
        if (!rate) return std::nullopt;
        out.sawtooth = *rate / fsw;
        return out;
    }
    const SlopeRamp r = part_slope_ramp(ctrl, b);
    switch (r.kind) {
        case SlopeRamp::Kind::None: return std::nullopt;
        case SlopeRamp::Kind::PerCycle:
            out.sawtooth = r.amplitude;
            out.pinCurrent = r.pinCurrentAmplitude;
            return out;
        case SlopeRamp::Kind::PerCycleFromPin:
            out.sawtooth = r.gain;
            out.fromPin = true;
            return out;
        case SlopeRamp::Kind::Slope: out.sawtooth = r.rate / fsw; return out;
        case SlopeRamp::Kind::ProgrammedByResistor:
        case SlopeRamp::Kind::CurrentRampByResistor: {
            if (!ctx.slopeResistance)
                fail(CtasConversionReason::MissingCircuitValue, {"context.slopeResistance"},
                     "the slope ramp is set by the circuit's resistor on pin " + r.pin + ", which was not supplied");
            if (!(*ctx.slopeResistance > 0.0))
                fail(CtasConversionReason::InvalidCircuitValue, {"context.slopeResistance"},
                     "the slope resistor on pin " + r.pin + " must be > 0 ohm, is " + num(*ctx.slopeResistance));
            if (r.kind == SlopeRamp::Kind::ProgrammedByResistor) {
                out.sawtooth = r.k / *ctx.slopeResistance / fsw;
                return out;
            }
            // currentRampByResistor, reachedAt oscillatorOnTime: the current reaches k / R at t_on, the on-time of the part's
            // onOffTimeR oscillator at the circuit's resistors (Eq 2 of UCC2897A SLUS829G, output delay as the record states).
            // On the unit sawtooth u (0 -> 1 over T = 1 / fsw) that is (k / R) (T / t_on) u; the forced duty limit t_on / T
            // the onOffTimeR clock sets keeps u T / t_on <= 1 while the output is on.
            const json peas{{"controller", ctrl}};
            const std::optional<OnOffTimeOscillator> o = on_off_time_oscillator(peas);
            if (!o)
                fail(CtasConversionReason::Unsupported, {kSlopeRamp + ".reachedAt", kDs + "electrical.oscillator.programming"},
                     "the ramp current reaches k / R at the oscillator's on-time, and the part's oscillator is not an "
                     "onOffTimeR resistorPair with an on-time");
            const double tOn = on_off_times(peas, *o, ctx).onTime;
            out.sawtooth = 1.0;
            out.pinCurrent = r.k / *ctx.slopeResistance / (fsw * tOn);
            out.atComparator = false;
            out.whileOn = true;
            return out;
        }
        case SlopeRamp::Kind::PinCurrentPerCycle:
            // Alf ruling 235: 0 at the clock edge, pinCurrentAmplitude at the end of the clock period, on the unit sawtooth;
            // no gate (LM5045 SNVS699I p13: the generator is fed by CLK only).
            out.sawtooth = 1.0;
            out.pinCurrent = *r.pinCurrentAmplitude;
            out.atComparator = false;
            out.ownPin = true;
            return out;
    }
    throw std::logic_error("ctas_to_cias: unhandled SlopeRamp kind");
}

// electrical.controlInput, resolved: the comparator compares gain (V(pin) - offset). Read by control_input() only.
struct ControlInput { std::string pin; double offset = 0.0, gain = 0.0; };
ControlInput control_input(const json& ds);

// The printed law of the control pin of a part sensing its current directly (ABT #3624); nullopt for an ideal block, whose
// comparator reads the error input itself. A part without a complete electrical.controlInput is refused by control_input().
std::optional<ControlInput> printed_control_input(const json& ctrl, const Law& b) {
    if (!b.part) return std::nullopt;
    const json* ds = datasheet_of(ctrl);
    if (!ds) throw std::logic_error("ctas_to_cias: a part's law without its datasheetInfo");
    return control_input(*ds);
}
// A comparator-node voltage referred to the control pin: `signal` >= gain (V(pin) - offset) is V(pin) <= offset + signal / gain.
std::string at_control_pin(const ControlInput& c, const std::string& signal) {
    return "(" + num(c.offset) + ")+(" + signal + ")/(" + num(c.gain) + ")";
}
// A sense limit printed per slope of the sensed voltage (currentMode.maxThresholdPoints, ruling 258) has no single value and no
// lowering reads the rows yet. Called by every reader of maxThresholdVoltage before it looks for the single value.
void refuse_max_threshold_points(const json& cm) {
    if (cm.contains("maxThresholdPoints"))
        fail(CtasConversionReason::Unsupported, {kDs + "electrical.currentMode.maxThresholdPoints"},
             "a current-sense limit that depends on the slope of the sensed voltage is not lowered yet");
}
// electrical.currentMode.maxThresholdVoltage of a block that states it, V: a number or a band (number_or_band). Reasons,
// paths and messages are those of law_positive, which read this slot while it was a number only.
double max_threshold_voltage(const json& cm) {
    const std::string block = kDs + "electrical.currentMode";
    const std::string p = block + ".maxThresholdVoltage";
    const json& v = cm.at("maxThresholdVoltage");
    if (!v.is_number() && !v.is_object())
        fail(CtasConversionReason::MissingBehavioralField, {p}, block + " states no maxThresholdVoltage");
    const double x = number_or_band(v, p);
    if (!(x > 0.0)) fail(CtasConversionReason::InvalidBehavioralValue, {p}, p + " must be > 0, is " + num(x));
    return x;
}
// The printed cycle-by-cycle limit at the current-sense pin, V (electrical.currentMode.maxThresholdVoltage, referred to the pin:
// no gain, no slope ramp); nullopt when the record states none, or for an ideal block.
std::optional<double> pin_current_limit(const json& ctrl, const Law& b) {
    if (!b.part) return std::nullopt;
    const json* ds = datasheet_of(ctrl);
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("currentMode")) return std::nullopt;
    const json& cm = ds->at("electrical").at("currentMode");
    refuse_max_threshold_points(cm);
    if (!cm.contains("maxThresholdVoltage")) return std::nullopt;
    return max_threshold_voltage(cm);
}

// The emulated current sense {pin, internalGain, rampPin} (LM5117 SNVS698F p.15 to p.17), see CtasConverter.hpp.
bool uses_emulated_sense(const Law& b) {
    return b.contains("currentSense") && b.at("currentSense").is_object() && b.at("currentSense").contains("rampPin");
}
struct EmulatedSense {
    ControlInput control;
    double limit = 0.0;                // V at the sum: internalGain x currentMode.maxThresholdVoltage
    double dischargeResistance = 0.0;  // ohm, across rampP / rampM while the latch is off
    double sampleTimeConstant = 0.0;   // s
};
EmulatedSense emulated_sense(const json& ctrl, double internalGain, const CtasContext& ctx) {
    EmulatedSense out;
    const json& ds = *datasheet_of(ctrl);
    out.control = control_input(ds);
    const std::string limitPath = kDs + "electrical.currentMode.maxThresholdVoltage";
    const json& el = ds.at("electrical");
    if (el.contains("currentMode")) refuse_max_threshold_points(el.at("currentMode"));
    if (!el.contains("currentMode") || !el.at("currentMode").contains("maxThresholdVoltage"))
        fail(CtasConversionReason::MissingDatasheetField, {limitPath},
             "the emulated current also ends the cycle at the current limit, which the record does not state");
    out.limit = internalGain * max_threshold_voltage(el.at("currentMode"));
    const std::string key = "controlLaw.currentSense#rampDischargeResistance";
    const auto r = ctx.vendorModelValues.find(key);
    if (r == ctx.vendorModelValues.end())
        fail(CtasConversionReason::VendorModelValueNotStored, {key},
             "the resistance of the switch that empties the ramp capacitor while the main switch is off is not printed, and no "
             "vendor-model value is staged for it");
    if (!(r->second > 0.0))
        fail(CtasConversionReason::InvalidDatasheetValue, {key}, key + " must be > 0, is " + num(r->second));
    out.dischargeResistance = r->second;
    if (!ctx.sampleTimeConstant)
        fail(CtasConversionReason::MissingSimulationSetting, {"context.sampleTimeConstant"},
             "the sample-and-hold of the emulated current follows the valley current with a lag the simulation must set, and the "
             "context gives none");
    if (!(*ctx.sampleTimeConstant > 0.0))
        fail(CtasConversionReason::InvalidSimulationSetting, {"context.sampleTimeConstant"},
             "the sample-and-hold's lag must be > 0 s, the context gives " + num(*ctx.sampleTimeConstant));
    out.sampleTimeConstant = *ctx.sampleTimeConstant;
    return out;
}

// ── peakCurrentMode (RFC 0001 §6.2) ───────────────────────────────────────────────────────────
//
// TDAS square clock (duty 0.05 — the narrow set pulse of the clock template; amplitude 1/offset 0
// are its internal logic levels) sets the PWM latch `Latch` (0/1 logic, reset-dominant); the output
// latch `Out` copies it onto the gate with rails driveHigh/driveLow (set while Latch > 0.5, reset
// while Latch < 0.5). The PWM latch is EDGE-SET (ABT #2730, Alf 2026-12-03): it sets once per cycle,
// at the clock's rising edge, and after any reset it stays off until the next cycle's edge, as a real
// PWM latch does. How the edge is derived, with no new constant and no time constant of its own:
//   - the edge is the clock crossing its own logic midpoint, offset + amplitude/2 = 0.5 (the
//     oscillator model's levels 0 / 1; the solver tolerance is not used by the edge logic);
//   - `Arm` (0/1, SET-dominant TDAS latch) is set while the clock is below that midpoint (the low
//     phase between cycles: V(0, clk) > -0.5) and reset by `Consume` = max(Latch, reset), i.e. once
//     the PWM latch has turned on or a reset is asserted (both 0/1, read at 0.5);
//   - the PWM latch's set is clock * arm (`SetE`): only a low -> high clock transition with Arm
//     still set starts a cycle, and a reset inside the clock pulse cannot be followed by a second set.
// The output latch is what makes this hold in the simulation and not only in the logic: the PWM latch
// commits (crosses 0.5, after which its own hold keeps it) one latch transition BEFORE the gate moves,
// and Arm's consumption starts at that same commit, so by the time the gate has turned on, tripped
// the reset, turned off again and let the reset release (three latch transitions), Arm has been
// released for one transition more than the set needed to vanish. Without it (one latch driving the
// gate) the reset trips at the very 0.5 crossing that would commit the latch, and with the sense loop
// closed at zero delay (LM3478 low side, ABT #2730) the latch slid along 0.5 without time progress,
// as the clock-LEVEL set used before did for the whole clock pulse. A `controlled` block forms the comparator
// signal Ri*v(isenseP,isenseM) (+ the slope-compensation sawtooth of slope_sawtooth, at the clock frequency); the
// reset comparator (internal 0/1 logic) trips when that signal reaches the differential error
// (errP/errM) — the peak-current comparison. The sensed current enters as a voltage on
// isenseP/isenseM carrying 1 V/A (the TAS stage wires a current sense there); currentSenseGain
// Ri [V/A] is applied inside (part form: isense is the CS pin voltage and `ri` is internalGain, see
// CtasConverter.hpp). maximumDutyCycle present -> a second comparator on a sawtooth at
// the clock frequency (high past dmax of each period) is OR'd (max()) into the latch reset.
// A part's ramp current out of the current-sense pin (PinRamp) is the same sawtooth as a current from isenseM into
// isenseP: what it adds is set by the resistance and capacitance the board has there.
// Emulated current sense (currentSense.rampPin): only the comparator's current signal changes. `Sum` = V(held) + V(rcP, rcM)
// (+ the slope ramp) takes the place of Ri v(isP, isM), and Sense refers it to the control pin, offset + Sum / gain.
//   HoldI / HoldC  the sample-and-hold, a state node in normalised units (1 A per V, C = the sample time constant, as the
//                  amplifier's pole): it follows Ri v(isM, isP) while the PWM latch is off and gets no current while it is
//                  on. The latch crosses 0.5 one latch transition before the gate moves (see above), so the value held is
//                  the one just before turn-on.
//   Empty          V(rcP, rcM) / R across the ramp capacitor while the latch is off.
//   Limit          the same Sum against the current limit, OR'd into the reset. A valley still above it (or above the
//                  control voltage) at the clock edge consumes Arm: that cycle is skipped, as p.17 describes.
// Direct sense of a part (ABT #3624): Sense is referred to the control pin as above, offset + (Ri v(isP, isM) + ramp) / gain
// (electrical.controlInput, MissingDatasheetField without both), and Limit (electrical.currentMode.maxThresholdVoltage, where
// printed) ends the cycle on the current-sense pin's own voltage (LM5122 SNVS954H p.21: CSP to CSN above 75 mV).
json lower_peak_current_mode(const json& ctrl, const Law& b, const std::string& name, double fsw, double ri,
                             const CtasContext& ctx, double w) {
    const double vH  = drive_high(b);
    const double vL  = drive_low(b);
    const std::optional<SlopeSawtooth> slope = slope_sawtooth(ctrl, b, fsw, ctx);
    const std::optional<double> dmax  = duty_limit(b);
    // Clock logic levels (amplitude 1, offset 0); the edge is the crossing of their midpoint.
    const double clkAmp = 1.0, clkOff = 0.0, clkMid = clkOff + clkAmp / 2.0;

    json leaf; leaf["name"] = name;
    leaf["ports"] = json::array({port("errP"), port("errM"),
                                 port("isenseP"), port("isenseM"), port("gate")});
    std::optional<EmulatedSense> emu;
    if (uses_emulated_sense(b)) emu = emulated_sense(ctrl, ri, ctx);
    if (emu && slope && !slope->atComparator)
        fail(CtasConversionReason::InvalidDatasheetValue, {kSlopeRamp + ".kind", b.field("currentSense.rampPin")},
             slope->ownPin ? "a pinCurrentPerCycle ramp is the slope of an external shunt's current sense, and the law emulates "
                             "the current"
                           : "a currentRampByResistor ramp flows out of an external shunt's current-sense pin, and the law "
                             "emulates the current");
    // The component the current signal is formed in: Sense, or the emulated sense's Sum on the logic ground.
    const char* const signal = emu ? "Sum" : "Sense";
    std::string signalExpr = emu ? "v(h,ref)+v(rcP,rcM)" : "(" + num(ri) + ")*v(isP,isM)";
    if (slope && slope->atComparator) signalExpr += slope->term();
    const std::optional<ControlInput> control = emu ? std::nullopt : printed_control_input(ctrl, b);
    const std::optional<double> limit = emu ? std::nullopt : pin_current_limit(ctrl, b);
    const std::string senseExpr =
        emu ? "(" + num(emu->control.offset) + ")+v(sum,g)/(" + num(emu->control.gain) + ")"
            : control ? at_control_pin(*control, signalExpr) : signalExpr;
    json comps = json::array({
        comp("Clk",   oscillator_atom("square", fsw, clkAmp, clkOff, 0.05)),
        comp("Sense", controlled_v_atom(senseExpr)),
        comp("CmpR",  smooth_comparator_atom(w)),
        comp("Latch", latch_atom(0.5, 0.5, 1.0, 0.0, "reset")),
        // Output latch: set while V(m, 0) > 0.5, reset while V(0, m) > -0.5 (Latch below 0.5).
        comp("Out",   latch_atom(0.5, -0.5, vH, vL, "reset")),
        // Arm: set while V(0, clk) > -clkMid, i.e. clock below its midpoint; reset by Consume.
        comp("Arm",     latch_atom(-clkMid, 0.5, 1.0, 0.0, "set")),
        comp("Consume", controlled_v_atom("max(v(m,ref),v(r,ref))")),
        comp("SetE",    controlled_v_atom("v(c,ref)*v(a,ref)"))});
    json conns = json::array({
        cn("clk",     {C("Clk","outPlus"),  C("SetE","c"), C("Arm","setMinus")}),
        cn("arm",     {C("Arm","outPlus"),  C("SetE","a")}),
        cn("set",     {C("SetE","out"),     C("Latch","setPlus")}),
        cn("pwm",     {C("Latch","outPlus"), C("Out","setPlus"), C("Out","resetMinus"), C("Consume","m")}),
        cn("consume", {C("Consume","out"),  C("Arm","resetPlus")}),
        // The sense block rides on errM so the reset comparator sees sense - (errP-errM).
        cn("errM",    {P("errM"), C("Sense","ref")}),
        cn("errP",    {P("errP"), C("CmpR","inMinus")}),
        cn("sense",   {C("Sense","out"), C("CmpR","inPlus")}),
        cn("gate",    {C("Out","outPlus"), P("gate")})});
    // Internal logic reference (see the net-"0" note above): clock return, latch returns, and
    // the OR block's reference all share SPICE ground.
    json gnd = json::array({C("Clk","outMinus"), C("Latch","setMinus"),
                            C("Latch","resetMinus"), C("Latch","outMinus"), C("CmpR","ref"),
                            C("Out","setMinus"), C("Out","resetPlus"), C("Out","outMinus"),
                            C("Arm","setPlus"), C("Arm","resetMinus"), C("Arm","outMinus"),
                            C("Consume","ref"), C("SetE","ref")});
    json isenseP = json::array({P("isenseP"), C(emu ? "HoldI" : "Sense","isP")});
    json isenseM = json::array({P("isenseM"), C(emu ? "HoldI" : "Sense","isM")});
    // What can end the cycle besides the PWM comparator: (net, component).
    std::vector<std::pair<const char*, const char*>> moreResets;
    if (emu) {
        const std::string off = smooth_step("(0.5-v(q,ref))", w);   // 1 while the PWM latch is off
        comps.push_back(comp("HoldI", controlled_i_atom("ref", "h", off + "*((" + num(ri) + ")*v(isM,isP)-v(h,ref))")));
        comps.push_back(comp("HoldC", capacitor_atom(emu->sampleTimeConstant)));
        comps.push_back(comp("Empty", controlled_i_atom("rcP", "rcM", off + "*v(rcP,rcM)/(" + num(emu->dischargeResistance) + ")")));
        comps.push_back(comp("Sum",   controlled_v_atom(signalExpr)));
        comps.push_back(comp("Limit", controlled_v_atom(smooth_step("(v(sum,ref)-(" + num(emu->limit) + "))", w))));
        for (auto& c : conns)
            if (c.at("name") == "pwm") {
                c["endpoints"].push_back(C("HoldI","q"));
                c["endpoints"].push_back(C("Empty","q"));
            }
        conns.push_back(cn("held",  {C("HoldI","h"), C("HoldC","1"), C("Sum","h")}));
        conns.push_back(cn("sum",   {C("Sum","out"), C("Sense","sum"), C("Limit","sum")}));
        conns.push_back(cn("rampP", {P("rampP"), C("Empty","rcP"), C("Sum","rcP")}));
        conns.push_back(cn("rampM", {P("rampM"), C("Empty","rcM"), C("Sum","rcM")}));
        leaf["ports"].push_back(port("rampP"));
        leaf["ports"].push_back(port("rampM"));
        for (const json& e : {C("HoldI","ref"), C("HoldC","2"), C("Empty","ref"), C("Sum","ref"), C("Sense","g"), C("Limit","ref")})
            gnd.push_back(e);
        moreResets.push_back({"rstLimit", "Limit"});
    }
    if (limit) {
        comps.push_back(comp("Limit", controlled_v_atom(smooth_step("(v(isP,isM)-(" + num(*limit) + "))", w))));
        isenseP.push_back(C("Limit","isP"));
        isenseM.push_back(C("Limit","isM"));
        gnd.push_back(C("Limit","ref"));
        moreResets.push_back({"rstLimit", "Limit"});
    }
    if (slope) {
        // The sawtooth return and the sense block's rampM pin sit on ground (the sawtooth needs
        // a DC reference — a floating source pair sensed only by a B-source is singular).
        comps.push_back(comp("Slope", oscillator_atom("sawtooth", fsw, slope->sawtooth, 0.0)));
        json slopeP = json::array({C("Slope","outPlus")});
        gnd.push_back(C("Slope","outMinus"));
        if (slope->atComparator) {
            slopeP.push_back(C(signal,"rampP"));
            gnd.push_back(C(signal,"rampM"));
        }
        if (slope->pinCurrent) {
            // whileOn (currentRampByResistor): x the PWM latch, 1 while it is on, so the current flows only during the
            // on-time of the main output (UCC2897A SLUS829G p14 8.3.1.7).
            const std::string expr = "(" + num(*slope->pinCurrent / slope->sawtooth) + ")*v(s,g)" +
                                     (slope->whileOn ? "*" + smooth_step("(v(q,g)-0.5)", w) : std::string());
            comps.push_back(comp("PinRamp", controlled_i_atom("ref", "cs", expr)));
            slopeP.push_back(C("PinRamp","s"));
            gnd.push_back(C("PinRamp","g"));
            if (slope->ownPin) {
                // pinCurrentPerCycle (Alf ruling 235): out of the part's own pin (SLOPE) into the board, back through the
                // controller's analog ground, so the design's R_SLOPE / filter decide what it adds where.
                leaf["ports"].push_back(port("slopeCurrentP"));
                leaf["ports"].push_back(port("slopeCurrentM"));
                conns.push_back(cn("slopeCurrentP", {P("slopeCurrentP"), C("PinRamp","cs")}));
                conns.push_back(cn("slopeCurrentM", {P("slopeCurrentM"), C("PinRamp","ref")}));
            } else {
                isenseP.push_back(C("PinRamp","cs"));
                isenseM.push_back(C("PinRamp","ref"));
            }
            if (slope->whileOn)
                for (auto& c : conns)
                    if (c.at("name") == "pwm") c["endpoints"].push_back(C("PinRamp","q"));
        }
        conns.push_back(cn("slopeP", slopeP));
        if (slope->fromPin) {
            leaf["ports"].push_back(port("rampInP"));
            leaf["ports"].push_back(port("rampInM"));
            conns.push_back(cn("rampInP", {P("rampInP"), C(signal,"inP")}));
            conns.push_back(cn("rampInM", {P("rampInM"), C(signal,"inM")}));
        }
    }
    conns.push_back(cn("isenseP", isenseP));
    conns.push_back(cn("isenseM", isenseM));
    if (!b.lineLimiterPoints.empty()) {
        // lineDutyLimiter (LM5026 SNVS363E p6-p7): the duty limit follows V(lineP, lineM), linear between the printed rows
        // (the lowering refused an operating range outside them), with maximumDutyCycle and the other limits (dmax) on
        // top. CmpD trips (smoothly, width w) when the unit sawtooth passes it. Two rows: one segment; more: Unsupported.
        const auto& pts = b.lineLimiterPoints;
        if (pts.size() != 2)
            fail(CtasConversionReason::Unsupported, {b.field("lineDutyLimiter.points")},
                 "a lineDutyLimiter of more than two printed rows is not lowered");
        const double x0 = pts[0].first, y0 = pts[0].second, x1 = pts[1].first, y1 = pts[1].second;
        std::string lim = "(" + num(y0) + ")+(" + num((y1 - y0) / (x1 - x0)) + ")*(min(max(v(lP,lM)," + num(x0) + ")," +
                          num(x1) + ")-(" + num(x0) + "))";
        if (dmax) lim = "min(" + num(*dmax) + "," + lim + ")";
        comps.push_back(comp("RampD", oscillator_atom("sawtooth", fsw, 1.0, 0.0)));
        comps.push_back(comp("CmpD",  controlled_v_atom(smooth_step("(v(s,ref)-(" + lim + "))", w))));
        conns.push_back(cn("rampD",   {C("RampD","outPlus"), C("CmpD","s")}));
        leaf["ports"].push_back(port("lineP"));
        leaf["ports"].push_back(port("lineM"));
        conns.push_back(cn("lineP", {P("lineP"), C("CmpD","lP")}));
        conns.push_back(cn("lineM", {P("lineM"), C("CmpD","lM")}));
        gnd.push_back(C("RampD","outMinus"));
        gnd.push_back(C("CmpD","ref"));
        moreResets.push_back({"rstDuty", "CmpD"});
    } else if (dmax) {
        comps.push_back(comp("RampD", oscillator_atom("sawtooth", fsw, 1.0, 0.0)));
        comps.push_back(comp("CmpD",  comparator_atom(1.0, 0.0, *dmax)));
        conns.push_back(cn("rampD",   {C("RampD","outPlus"), C("CmpD","inPlus")}));
        gnd.push_back(C("RampD","outMinus"));
        gnd.push_back(C("CmpD","inMinus"));
        moreResets.push_back({"rstDuty", "CmpD"});
    }
    if (moreResets.empty()) {
        conns.push_back(cn("reset", {C("CmpR","out"), C("Latch","resetPlus"), C("Consume","r")}));
    } else {
        static const char* const kPins[] = {"b", "c"};
        std::string any = "v(a,ref)";
        conns.push_back(cn("rstPwm", {C("CmpR","out"), C("OrR","a")}));
        for (size_t i = 0; i < moreResets.size(); ++i) {
            any = "max(" + any + ",v(" + kPins[i] + ",ref))";
            conns.push_back(cn(moreResets[i].first, {C(moreResets[i].second,"out"), C("OrR",kPins[i])}));
        }
        comps.push_back(comp("OrR", controlled_v_atom(any)));
        conns.push_back(cn("reset", {C("OrR","out"), C("Latch","resetPlus"), C("Consume","r")}));
        gnd.push_back(C("OrR","ref"));
    }
    conns.push_back(json{{"name", "0"}, {"endpoints", gnd}});
    leaf["components"] = comps;
    leaf["connections"] = conns;
    return leaf;
}

// ── constantOnTime (RFC 0001 §6.3) ────────────────────────────────────────────────────────────
//
// Feedback comparator (differential errP/errM, internal 0/1 logic) triggers a TDAS monostable
// (onTime, retriggerable false, risingEdge, threshold 0.5 = half the comparator swing) whose
// output rails are driveHigh/driveLow -> gate. minimumOffTime present -> a second monostable
// ("Blank", internal 0/1 logic) fires on the gate's FALLING edge (threshold at the midpoint of
// the drive swing) for minimumOffTime, and a `controlled` AND block (product of 0/1 signals)
// gates the comparator's trigger so the one-shot cannot refire during the blanking window.
json lower_constant_on_time(const Law& b, const std::string& name) {
    const double onTime = req_num(b, "onTime");
    const double vH = drive_high(b);
    const double vL = drive_low(b);
    const std::optional<double> minOff = opt_num(b, "minimumOffTime");
    if (minOff && vH <= vL)
        throw std::runtime_error(
            "ctas_to_cias: constantOnTime with minimumOffTime needs driveHigh > driveLow — the "
            "blanking one-shot detects the gate's turn-off edge at the midpoint of the drive swing");

    json leaf; leaf["name"] = name;
    leaf["ports"] = json::array({port("errP"), port("errM"), port("gate")});
    json comps = json::array({
        comp("CmpT",  comparator_atom(1.0, 0.0)),
        comp("Pulse", monostable_atom(vH, vL, 0.5, "risingEdge", onTime))});
    json conns = json::array({
        cn("errP", {P("errP"), C("CmpT","inPlus")}),
        cn("errM", {P("errM"), C("CmpT","inMinus")})});
    if (minOff) {
        comps.push_back(comp("Blank",
            monostable_atom(1.0, 0.0, (vH + vL) / 2.0, "fallingEdge", *minOff)));
        comps.push_back(comp("Arm", controlled_v_atom("v(trg,ref)*(1-v(blk,ref))")));
        conns.push_back(cn("req",   {C("CmpT","out"), C("Arm","trg")}));
        conns.push_back(cn("blank", {C("Blank","outPlus"), C("Arm","blk")}));
        conns.push_back(cn("trg",   {C("Arm","out"), C("Pulse","trgPlus")}));
        conns.push_back(cn("gate",  {C("Pulse","outPlus"), P("gate"), C("Blank","trgPlus")}));
        conns.push_back(cn("0",     {C("Pulse","trgMinus"), C("Pulse","outMinus"),
                                     C("Blank","trgMinus"), C("Blank","outMinus"),
                                     C("Arm","ref")}));
    } else {
        conns.push_back(cn("trg",  {C("CmpT","out"), C("Pulse","trgPlus")}));
        conns.push_back(cn("gate", {C("Pulse","outPlus"), P("gate")}));
        conns.push_back(cn("0",    {C("Pulse","trgMinus"), C("Pulse","outMinus")}));
    }
    leaf["components"] = comps;
    leaf["connections"] = conns;
    return leaf;
}

// ── frequencyControl (RFC 0001 §6.4) ──────────────────────────────────────────────────────────
//
// Error input (errP/errM) steers a TDAS triangle VCO (frequency = centerFrequency, gain =
// vcoGain, amplitude 1, offset 0 — span 0..1). Two comparators on the triangle derive the
// complementary gates: gateA while tri > 0.5+delta, gateB while tri < 0.5-delta. With the CIAS
// triangle span convention (offset..offset+amplitude over T/2) the slope is 2*amplitude*f, so
// deadTime = 2*delta/slope  =>  delta = deadTime*amplitude*centerFrequency (exact at the center
// frequency; the ideal FM template's dead time scales inversely with instantaneous frequency).
// deadTime ABSENT -> delta = 0 exactly: both comparators sit at the 0.5 midpoint, the ideal
// complementary pair — the deadTime->0 limit of the same construction (the schema's stated
// minimum), not a fabricated numeric default.
// minimum/maximumFrequency present -> the control voltage is clamped through a `controlled`
// min()/max() block BEFORE the VCO ctrl pins, at v_bound = (f_bound - centerFrequency)/vcoGain.
json lower_frequency_control(const Law& b, const std::string& name) {
    const double f0 = req_num(b, "centerFrequency");
    const double k  = req_num(b, "vcoGain");
    const double vH = drive_high(b);
    const double vL = drive_low(b);
    const std::optional<double> fMin = opt_num(b, "minimumFrequency");
    const std::optional<double> fMax = opt_num(b, "maximumFrequency");
    const std::optional<double> dead = opt_num(b, "deadTime");
    if (fMin && fMax && *fMin >= *fMax)
        throw std::runtime_error("ctas_to_cias: minimumFrequency >= maximumFrequency");
    if ((fMin || fMax) && k == 0.0)
        throw std::runtime_error(
            "ctas_to_cias: frequency clamps cannot be mapped onto the VCO control pin with "
            "vcoGain 0");
    double delta = 0.0;
    if (dead) {
        if (*dead < 0.0)
            throw std::runtime_error("ctas_to_cias: negative deadTime");
        delta = *dead * f0;  // deadTime * slope/2, slope = 2*amplitude*f0, amplitude = 1
        if (delta >= 0.5)
            throw std::runtime_error(
                "ctas_to_cias: deadTime >= half the period at centerFrequency — no gate "
                "pulses remain");
    }

    json leaf; leaf["name"] = name;
    leaf["ports"] = json::array({port("errP"), port("errM"), port("gateA"), port("gateB")});
    json comps = json::array({
        comp("Vco",  oscillator_atom("triangle", f0, 1.0, 0.0, std::nullopt, k)),
        comp("CmpA", comparator_atom(vH, vL, 0.5 + delta)),
        // gateB trips while tri < 0.5-delta: V(ref)-V(tri) > delta-0.5.
        comp("CmpB", comparator_atom(vH, vL, delta - 0.5))});
    json conns = json::array({
        cn("tri",   {C("Vco","outPlus"), C("CmpA","inPlus"), C("CmpB","inMinus")}),
        // VCO return + comparator references share SPICE ground (net-"0" idiom, note above).
        cn("0",     {C("Vco","outMinus"), C("CmpA","inMinus"), C("CmpB","inPlus")}),
        cn("gateA", {C("CmpA","out"), P("gateA")}),
        cn("gateB", {C("CmpB","out"), P("gateB")})});
    if (fMin || fMax) {
        // Bound voltages on the ctrl pin; a negative vcoGain swaps which frequency bound is the
        // lower/upper control-voltage bound.
        std::optional<double> vLo, vHi;
        auto vOf = [&](double f) { return (f - f0) / k; };
        if (k > 0.0) {
            if (fMin) vLo = vOf(*fMin);
            if (fMax) vHi = vOf(*fMax);
        } else {
            if (fMin) vHi = vOf(*fMin);
            if (fMax) vLo = vOf(*fMax);
        }
        std::string expr = "v(in,ref)";
        if (vHi) expr = "min(" + expr + ",(" + num(*vHi) + "))";
        if (vLo) expr = "max(" + expr + ",(" + num(*vLo) + "))";
        comps.push_back(comp("Clamp", controlled_v_atom(expr)));
        conns.push_back(cn("errP", {P("errP"), C("Clamp","in")}));
        conns.push_back(cn("errM", {P("errM"), C("Clamp","ref"), C("Vco","ctrlMinus")}));
        conns.push_back(cn("vctl", {C("Clamp","out"), C("Vco","ctrlPlus")}));
    } else {
        conns.push_back(cn("errP", {P("errP"), C("Vco","ctrlPlus")}));
        conns.push_back(cn("errM", {P("errM"), C("Vco","ctrlMinus")}));
    }
    leaf["components"] = comps;
    leaf["connections"] = conns;
    return leaf;
}

// ── pfcAverageCurrentMode (RFC 0001 §6.5) ─────────────────────────────────────────────────────
//
// AAS multiplier (unity gain — the ideal reference former) of the rectified-line shape input
// (`line`) and the voltage-loop error (`err`) forms the current reference. A `controlled` block
// computes the current error iref - Ri*v(isenseP,isenseM) (isense carries the sensed current as
// 1 V/A, like peakCurrentMode); the AAS integrator is the current error amplifier, and its
// output is compared against a unit sawtooth at switchingFrequency — the average-current-mode
// PWM modulator — to drive the gate at driveHigh/driveLow.
// Realization constants of the ideal template (documented, not data): multiplier gain 1; ramp
// amplitude 1 (unity modulator gain); integrator gain 2*pi*fsw/10 (current-loop crossover a
// decade below the switching frequency, the classic average-CM placement) with anti-windup
// clamps 0..1 (the ramp span). `line` and `err` are ground-referenced single-ended inputs —
// the AAS multiplier atom is single-ended by definition.
json lower_pfc_average_current_mode(const Law& b, const std::string& name, double fsw, double ri) {
    const double vH  = drive_high(b);
    const double vL  = drive_low(b);
    const double kTwoPi = 2.0 * std::acos(-1.0);

    json leaf; leaf["name"] = name;
    leaf["ports"] = json::array({port("line"), port("err"),
                                 port("isenseP"), port("isenseM"), port("gate")});
    leaf["components"] = json::array({
        comp("Mult", multiplier_atom(1.0)),
        comp("Err",  controlled_v_atom("v(ir,ref)-(" + num(ri) + ")*v(isP,isM)")),
        comp("Ea",   integrator_atom(kTwoPi * fsw / 10.0, 0.0, 1.0)),
        comp("Ramp", oscillator_atom("sawtooth", fsw, 1.0, 0.0)),
        comp("Cmp",  comparator_atom(vH, vL))});
    leaf["connections"] = json::array({
        cn("line",    {P("line"), C("Mult","inA")}),
        cn("err",     {P("err"),  C("Mult","inB")}),
        cn("iref",    {C("Mult","out"), C("Err","ir")}),
        cn("isenseP", {P("isenseP"), C("Err","isP")}),
        cn("isenseM", {P("isenseM"), C("Err","isM")}),
        cn("ierr",    {C("Err","out"), C("Ea","in")}),
        cn("vca",     {C("Ea","out"), C("Cmp","inPlus")}),
        cn("ramp",    {C("Ramp","outPlus"), C("Cmp","inMinus")}),
        // Current-error reference + ramp return on SPICE ground (net-"0" idiom, note above).
        cn("0",       {C("Err","ref"), C("Ramp","outMinus")}),
        cn("gate",    {C("Cmp","out"), P("gate")})});
    return leaf;
}


// ── typed-error helpers (ABT #2705) ───────────────────────────────────────────────────────────

[[noreturn]] void fail(CtasConversionReason reason, std::vector<std::string> missing,
                       const std::string& message) {
    throw CtasConversionError(reason, std::move(missing), "ctas_to_cias: " + message);
}

std::string joined(const std::vector<std::string>& v) {
    std::string out;
    for (const auto& s : v) out += (out.empty() ? "" : ", ") + s;
    return out;
}

// manufacturerInfo.datasheetInfo of a bound part, or nullptr for a seed.
// frequencyRange.notPrinted (ruling 216): true when the sheet prints the equation but no range at all. A marker other than
// true, or one beside a bound, is InvalidDatasheetValue (the schema forbids both).
bool range_not_printed(const json& vr, const std::string& ep) {
    if (!vr.is_object() || !vr.contains("notPrinted")) return false;
    if (vr.at("notPrinted") != true)
        fail(CtasConversionReason::InvalidDatasheetValue, {ep + ".validRange.notPrinted"}, "validRange.notPrinted must be true");
    if (vr.contains("minimum") || vr.contains("maximum"))
        fail(CtasConversionReason::InvalidDatasheetValue, {ep + ".validRange"}, "validRange states notPrinted and a bound");
    return true;
}

const json* datasheet_of(const json& ctrl) {
    if (!ctrl.contains("manufacturerInfo")) return nullptr;
    const json& m = ctrl.at("manufacturerInfo");
    if (!m.is_object() || !m.contains("datasheetInfo") || !m.at("datasheetInfo").is_object())
        return nullptr;
    refuse_stages(m.at("datasheetInfo"));
    return &m.at("datasheetInfo");
}

std::optional<std::string> category_of(const json& ctrl) {
    const json* ds = datasheet_of(ctrl);
    if (!ds || !ds->contains("function") || !ds->at("function").contains("category"))
        return std::nullopt;
    return ds->at("function").at("category").get<std::string>();
}

// ── shunt regulator (TL431 class) from its datasheet record ──────────────────────────────────
//
// Inside its valid region the cathode sinks the regulating law
//     I_reg = max(0, (V(ref,anode) - V_ref) / Z_ka)
// zero below the reference, and above it a transconductance 1/Z_ka (the stated dynamic impedance)
// — the ideal regulating shunt whose cathode voltage moves Z_ka volts per ampere around the
// regulation point. The ref input draws no current. Ports cathode / anode / ref.
//
// Cathode compliance: the shunt cannot sink current with its cathode at or below a floor
//     V_floor = shuntReference.adjustableRange.minimum   when the record states it,
//     V_floor = 0                                         otherwise (no sink with V(K,A) <= 0),
// so the sunk current is
//     I_k = min(I_reg, max(0, (V(cathode,anode) - V_floor) / Z_ka)).
// When the loop asks for more current than the cathode circuit can deliver, I_k falls to zero as
// V(K,A) reaches V_floor instead of pulling the cathode below it (the old law drove a 1 kohm
// cathode to about -1.5 V, and the answer then depended on node capacitance). In the regulating
// region the compliance term is the larger one and I_k = I_reg exactly. The floor is entered with
// the stated Z_ka as its slope: the record states no output saturation resistance, so the floor
// is realised with the one impedance it does state (a continuous corner, no constant added).
// adjustableRange is a RANGE of programmable cathode voltages, not a tolerance on one value, so
// its minimum is read as that bound alone: the dimensional resolver's fallback (minimum ->
// nominal -> maximum) would turn a record stating only the 36 V maximum into a 36 V floor.
//
// Not modelled (nothing in the record states it, or the record states it only as a rating):
// the real saturation voltage of the output stage below the programmable range, the minimum
// cathode current for regulation (minCathodeCurrent: the model regulates down to zero current),
// the maximum cathode current (maxCathodeCurrent is a rating, no current limit is applied), the
// reference input bias current, the frequency response of the internal amplifier, and the
// substrate diode conduction for V(cathode,anode) < 0 (the leaf carries no reverse current).
json lower_shunt_regulator(const json& ctrl, const std::string& name) {
    const json* ds = datasheet_of(ctrl);
    std::vector<std::string> missing;
    const json* el = (ds && ds->contains("electrical")) ? &ds->at("electrical") : nullptr;
    if (!el || !el->contains("referenceVoltage"))
        missing.push_back(kDs + "electrical.referenceVoltage");
    if (!el || !el->contains("shuntReference") ||
        !el->at("shuntReference").contains("dynamicImpedance"))
        missing.push_back(kDs + "electrical.shuntReference.dynamicImpedance");
    if (!missing.empty())
        fail(CtasConversionReason::MissingDatasheetField, missing,
             "shunt regulator '" + name + "' cannot be lowered: the record lacks " + joined(missing));
    const double vref = PEAS::resolve_dimensional_values(el->at("referenceVoltage"));
    const double zka = PEAS::resolve_dimensional_values(el->at("shuntReference").at("dynamicImpedance"));
    if (!(zka > 0.0))
        fail(CtasConversionReason::InvalidDatasheetValue,
             {kDs + "electrical.shuntReference.dynamicImpedance"},
             "shunt regulator '" + name + "' states dynamicImpedance " + num(zka) +
                 " ohm: a zero dynamic impedance has no finite realization");

    // Compliance floor: the stated minimum of the programmable cathode range, else 0 V.
    double vfloor = 0.0;
    const json& sr = el->at("shuntReference");
    if (sr.contains("adjustableRange") && sr.at("adjustableRange").contains("minimum")) {
        vfloor = sr.at("adjustableRange").at("minimum").get<double>();
        if (!(vfloor > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue,
                 {kDs + "electrical.shuntReference.adjustableRange.minimum"},
                 "shunt regulator '" + name + "' states a programmable cathode range starting at " +
                     num(vfloor) + " V: a shunt cannot regulate with V(cathode,anode) <= 0");
    }

    json atom;
    atom["behavioral"]["nature"] = "controlled";
    atom["behavioral"]["output"] = json{
        {"quantity", "current"},
        {"across", json::array({"k", "a"})},
        {"expression", "min(max(0,(v(r,a)-(" + num(vref) + "))/(" + num(zka) + ")),max(0,(v(k,a)-(" +
                           num(vfloor) + "))/(" + num(zka) + ")))"}};
    atom["inputs"] = seed_inputs_behavioral();

    json leaf; leaf["name"] = name;
    leaf["ports"] = json::array({port("cathode"), port("anode"), port("ref")});
    leaf["components"] = json::array({comp("Ika", atom)});
    leaf["connections"] = json::array({
        cn("cathode", {P("cathode"), C("Ika", "k")}),
        cn("anode",   {P("anode"),   C("Ika", "a")}),
        cn("ref",     {P("ref"),     C("Ika", "r")})});
    return leaf;
}

// ── gate driver from its datasheet record ─────────────────────────────────────────────────────
//
// Ports in / out / vdd / gnd (gnd = the driver's own reference: power ground for singleLow, the
// switch node for singleHigh). A TDAS latch (internal 0/1 state on the gnd port) is SET while the
// input exceeds V_IH and RESET while it is below V_IL — the datasheet's input hysteresis. For
// inputLogic 'vddReferenced' both thresholds scale with the actual supply: two linear controlled
// sources form V_IH*V(vdd,gnd)/V_stated and V_IL*V(vdd,gnd)/V_stated and the latch compares the
// input against them. The state is delayed by propagationDelay through a matched lossless
// transmission line (exact pure delay; the 1 kohm characteristic impedance and its matched
// termination are realization constants internal to the leaf, invisible at its ports). The output
// is a controlled source V(out,gnd) = V(vdd,gnd) * state: it FOLLOWS the circuit's supply on the
// vdd port. gateDrive.driveVoltage is the allowed supply RANGE and is never used to pick a rail.
// Not modelled: rise/fall time, peak source/sink current limits (the output is ideal).
json lower_gate_driver(const json& ctrl, const std::string& name) {
    const json* ds = datasheet_of(ctrl);
    const json* gd = (ds && ds->contains("electrical") && ds->at("electrical").contains("gateDrive"))
                         ? &ds->at("electrical").at("gateDrive") : nullptr;
    const std::string gdPath = kDs + "electrical.gateDrive.";
    std::vector<std::string> missing;
    for (const char* k : {"channelConfiguration", "inputThresholdHigh", "inputThresholdLow",
                          "inputLogic", "propagationDelay"})
        if (!gd || !gd->contains(k)) missing.push_back(gdPath + k);
    if (!missing.empty())
        fail(CtasConversionReason::MissingDatasheetField, missing,
             "gate driver '" + name + "' cannot be lowered: the record lacks " + joined(missing));
    const std::string channels = gd->at("channelConfiguration").get<std::string>();
    if (channels != "singleLow" && channels != "singleHigh")
        fail(CtasConversionReason::Unsupported, {gdPath + "channelConfiguration"},
             "gate driver '" + name + "' has channelConfiguration '" + channels +
                 "': only single-channel drivers (singleLow / singleHigh) are lowered");
    const double vih = number_or_band(gd->at("inputThresholdHigh"), gdPath + "inputThresholdHigh");
    const double vil = number_or_band(gd->at("inputThresholdLow"), gdPath + "inputThresholdLow");
    const double tpd = number_or_band(gd->at("propagationDelay"), gdPath + "propagationDelay");
    const std::string logic = gd->at("inputLogic").get<std::string>();
    if (vih < vil)
        fail(CtasConversionReason::InvalidDatasheetValue,
             {gdPath + "inputThresholdHigh", gdPath + "inputThresholdLow"},
             "gate driver '" + name + "' states inputThresholdHigh " + num(vih) +
                 " V below inputThresholdLow " + num(vil) + " V");
    if (tpd < 0.0)
        fail(CtasConversionReason::InvalidDatasheetValue, {gdPath + "propagationDelay"},
             "gate driver '" + name + "' states a negative propagationDelay");

    json leaf; leaf["name"] = name;
    leaf["ports"] = json::array({port("in"), port("out"), port("vdd"), port("gnd")});
    json comps = json::array();
    json conns = json::array();
    std::vector<json> gnd = {P("gnd"), C("Latch", "outMinus"), C("Out", "ref")};
    std::vector<json> in = {P("in")};
    std::vector<json> vdd = {P("vdd"), C("Out", "vdd")};

    if (logic == "vddReferenced") {
        if (!gd->contains("inputThresholdSupplyVoltage"))
            fail(CtasConversionReason::MissingDatasheetField, {gdPath + "inputThresholdSupplyVoltage"},
                 "gate driver '" + name + "' is vddReferenced without inputThresholdSupplyVoltage");
        const double vs = gd->at("inputThresholdSupplyVoltage").get<double>();
        if (!(vs > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {gdPath + "inputThresholdSupplyVoltage"},
                 "gate driver '" + name + "' states a non-positive inputThresholdSupplyVoltage");
        comps.push_back(comp("Latch", latch_atom(0.0, 0.0, 1.0, 0.0, "reset")));
        comps.push_back(comp("ThH", controlled_v_atom("(" + num(vih / vs) + ")*v(vdd,ref)")));
        comps.push_back(comp("ThL", controlled_v_atom("(" + num(vil / vs) + ")*v(vdd,ref)")));
        // set: V(in) - V_IH(vdd) > 0 ; reset: V_IL(vdd) - V(in) > 0
        in.push_back(C("Latch", "setPlus"));
        in.push_back(C("Latch", "resetMinus"));
        conns.push_back(cn("thH", {C("ThH", "out"), C("Latch", "setMinus")}));
        conns.push_back(cn("thL", {C("ThL", "out"), C("Latch", "resetPlus")}));
        for (const char* t : {"ThH", "ThL"}) {
            vdd.push_back(C(t, "vdd"));
            gnd.push_back(C(t, "ref"));
        }
    } else if (logic == "cmos" || logic == "ttl") {
        // Fixed thresholds: set while V(in,gnd) > V_IH; reset while V(gnd,in) > -V_IL.
        comps.push_back(comp("Latch", latch_atom(vih, -vil, 1.0, 0.0, "reset")));
        in.push_back(C("Latch", "setPlus"));
        in.push_back(C("Latch", "resetMinus"));
        gnd.push_back(C("Latch", "setMinus"));
        gnd.push_back(C("Latch", "resetPlus"));
    } else {
        fail(CtasConversionReason::Unsupported, {gdPath + "inputLogic"},
             "gate driver '" + name + "' has unknown inputLogic '" + logic + "'");
    }

    comps.push_back(comp("Out", controlled_v_atom("v(vdd,ref)*v(q,ref)")));
    if (tpd > 0.0) {
        // Lossless line, length 1 m: TD = sqrt(L*C), Z0 = sqrt(L/C) -> L = Z0*TD, C = TD/Z0.
        const double z0 = 1000.0;
        json line;
        line["transmissionLine"] = json{
            {"kind", "lossless"}, {"length", 1.0},
            {"perUnitLength", json{{"resistance", 0.0}, {"inductance", z0 * tpd},
                                   {"capacitance", tpd / z0}}}};
        line["inputs"] = seed_inputs_behavioral();
        json term;
        term["resistor"] = json::object();
        term["inputs"] = json{{"designRequirements",
                               json{{"deviceType", "resistor"}, {"resistance", json{{"nominal", z0}}}}}};
        comps.push_back(comp("Dly", line));
        comps.push_back(comp("Term", term));
        conns.push_back(cn("q",  {C("Latch", "outPlus"), C("Dly", "in_p")}));
        conns.push_back(cn("qd", {C("Dly", "out_p"), C("Term", "1"), C("Out", "q")}));
        gnd.push_back(C("Dly", "in_n"));
        gnd.push_back(C("Dly", "out_n"));
        gnd.push_back(C("Term", "2"));
    } else {
        conns.push_back(cn("q", {C("Latch", "outPlus"), C("Out", "q")}));
    }
    conns.push_back(cn("out", {C("Out", "out"), P("out")}));
    conns.push_back(cn("in", in));
    conns.push_back(cn("vdd", vdd));
    conns.push_back(cn("gnd", gnd));
    leaf["components"] = comps;
    leaf["connections"] = conns;
    return leaf;
}

// ── quasiResonant (valley switching) ──────────────────────────────────────────────────────────
//
// Reset-dominant TDAS latch, rails driveHigh/driveLow -> gate.
//   SET (turn-on): the valley comparator CmpV is 1 while the auxiliary sense V(auxP,auxM) is below
//     valleyDetectThreshold; it is gated by Arm = valley * (1 - blank) * (1 - tmin), where
//     Blank is a monostable fired on the gate's FALLING edge for blankingTime (absent = no
//     blanking sub-network) and Tmin is a monostable fired on the gate's RISING edge for
//     1/maximumFrequency (the next turn-on waits at least that long after the previous one).
//   RESET (turn-off): Ri*V(isenseP,isenseM) reaches the differential error (errP/errM), the
//     peakCurrentMode comparison (the sense block rides on errM).
// Edge detection on the gate uses the midpoint of the drive swing, so driveHigh > driveLow.
// maximumDutyCycle has no clock to be a fraction of: it throws Unsupported rather than being
// reinterpreted. The valley comparator is level-sensitive, so a valleyDetectThreshold above the
// idle aux level also starts the converter (there is no restart timer in the scheme).
json lower_quasi_resonant(const Law& b, const std::string& name, double ri, double w) {
    const double fmax = req_num(b, "maximumFrequency");
    // Optional on a part's printed law since CTAS 428f8d0 (UCC28600 prints no level): absent = not printed, refused.
    if (b.part && !b.contains("valleyDetectThreshold"))
        fail(CtasConversionReason::MissingDatasheetField, {b.field("valleyDetectThreshold")},
             "the valley comparator needs its detection level, and the sheet prints none");
    const double vval = req_num(b, "valleyDetectThreshold");
    const double vH   = drive_high(b);
    const double vL   = drive_low(b);
    const std::optional<double> blank = opt_num(b, "blankingTime");
    if (b.contains("maximumDutyCycle"))
        fail(CtasConversionReason::Unsupported, {b.field("maximumDutyCycle")},
             "quasiResonant '" + name + "' states maximumDutyCycle: a duty-cycle clamp needs a "
             "period, and this variable-frequency scheme has no clock to take it from");
    if (!(fmax > 0.0))
        throw std::runtime_error("ctas_to_cias: quasiResonant maximumFrequency must be > 0");
    if (vH <= vL)
        throw std::runtime_error(
            "ctas_to_cias: quasiResonant needs driveHigh > driveLow — the blanking and "
            "minimum-period one-shots detect the gate edges at the midpoint of the drive swing");
    if (blank && *blank < 0.0)
        throw std::runtime_error("ctas_to_cias: quasiResonant blankingTime must be >= 0");
    const double mid = (vH + vL) / 2.0;
    const bool useBlank = blank && *blank > 0.0;

    json leaf; leaf["name"] = name;
    leaf["ports"] = json::array({port("errP"), port("errM"), port("isenseP"), port("isenseM"),
                                 port("auxP"), port("auxM"), port("gate")});
    json comps = json::array({
        // out = 1 while V(auxM) - V(auxP) > -valleyDetectThreshold, i.e. aux below the threshold.
        comp("CmpV",  comparator_atom(1.0, 0.0, -vval)),
        comp("Tmin",  monostable_atom(1.0, 0.0, mid, "risingEdge", 1.0 / fmax)),
        comp("Arm",   controlled_v_atom(useBlank
                                            ? "v(val,ref)*(1-v(blk,ref))*(1-v(tmn,ref))"
                                            : "v(val,ref)*(1-v(tmn,ref))")),
        comp("Sense", controlled_v_atom("(" + num(ri) + ")*v(isP,isM)")),
        comp("CmpR",  smooth_comparator_atom(w)),
        comp("Latch", latch_atom(0.5, 0.5, vH, vL, "reset"))});
    std::vector<json> gate = {C("Latch", "outPlus"), P("gate"), C("Tmin", "trgPlus")};
    std::vector<json> gnd = {C("Tmin", "trgMinus"), C("Tmin", "outMinus"), C("Arm", "ref"),
                             C("Latch", "setMinus"), C("Latch", "resetMinus"),
                             C("Latch", "outMinus"), C("CmpR", "ref")};
    json conns = json::array({
        cn("auxP",    {P("auxP"), C("CmpV", "inMinus")}),
        cn("auxM",    {P("auxM"), C("CmpV", "inPlus")}),
        cn("valley",  {C("CmpV", "out"), C("Arm", "val")}),
        cn("tmin",    {C("Tmin", "outPlus"), C("Arm", "tmn")}),
        cn("set",     {C("Arm", "out"), C("Latch", "setPlus")}),
        cn("isenseP", {P("isenseP"), C("Sense", "isP")}),
        cn("isenseM", {P("isenseM"), C("Sense", "isM")}),
        cn("errM",    {P("errM"), C("Sense", "ref")}),
        cn("errP",    {P("errP"), C("CmpR", "inMinus")}),
        cn("sense",   {C("Sense", "out"), C("CmpR", "inPlus")}),
        cn("reset",   {C("CmpR", "out"), C("Latch", "resetPlus")})});
    if (useBlank) {
        comps.push_back(comp("Blank", monostable_atom(1.0, 0.0, mid, "fallingEdge", *blank)));
        gate.push_back(C("Blank", "trgPlus"));
        conns.push_back(cn("blank", {C("Blank", "outPlus"), C("Arm", "blk")}));
        gnd.push_back(C("Blank", "trgMinus"));
        gnd.push_back(C("Blank", "outMinus"));
    }
    conns.push_back(cn("gate", gate));
    conns.push_back(json{{"name", "0"}, {"endpoints", gnd}});
    leaf["components"] = comps;
    leaf["connections"] = conns;
    return leaf;
}

// ── oscillator: f_SW from the part's own curve ────────────────────────────────────────────────

// Log-log interpolation of y(x) between the two bracketing points; OutOfCurveRange outside.
double curve_log_log(const json& curve, double x, const std::string& path, const std::string& what) {
    if (!curve.contains("xData") || !curve.contains("yData"))
        fail(CtasConversionReason::MissingDatasheetField, {path + ".xData", path + ".yData"},
             "oscillator frequencyCurve has no xData / yData");
    const auto xs = curve.at("xData").get<std::vector<double>>();
    const auto ys = curve.at("yData").get<std::vector<double>>();
    if (xs.size() != ys.size() || xs.size() < 2)
        fail(CtasConversionReason::InvalidDatasheetValue, {path},
             "oscillator frequencyCurve needs >= 2 points and equal xData / yData lengths");
    std::vector<std::pair<double, double>> pts;
    for (size_t i = 0; i < xs.size(); ++i) {
        if (!(xs[i] > 0.0) || !(ys[i] > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {path},
                 "oscillator frequencyCurve has a non-positive point (log-log needs > 0)");
        pts.emplace_back(xs[i], ys[i]);
    }
    std::sort(pts.begin(), pts.end());
    for (size_t i = 1; i < pts.size(); ++i)
        if (pts[i].first == pts[i - 1].first)
            fail(CtasConversionReason::InvalidDatasheetValue, {path},
                 "oscillator frequencyCurve repeats x = " + num(pts[i].first));
    if (x < pts.front().first || x > pts.back().first)
        fail(CtasConversionReason::OutOfCurveRange, {path},
             "the circuit's " + what + " " + num(x) + " lies outside the datasheet curve [" +
                 num(pts.front().first) + ", " + num(pts.back().first) + "]");
    size_t i = 1;
    while (pts[i].first < x) ++i;
    const double lx0 = std::log(pts[i - 1].first), lx1 = std::log(pts[i].first);
    const double ly0 = std::log(pts[i - 1].second), ly1 = std::log(pts[i].second);
    return std::exp(ly0 + (ly1 - ly0) * (std::log(x) - lx0) / (lx1 - lx0));
}

// A catalogue part (manufacturerInfo present) holds datasheet values only (CTAS controller.json): its controlLaw
// may not carry the design values switchingFrequency / currentSenseGain of the current-mode schemes, nor
// switchingFrequency / rampAmplitude of voltageModePWM; the circuit sets them (electrical.oscillator,
// behavioral.currentSense, behavioral.ramp). Such a block is DesignValueOnPart, whether or not the value happens to
// agree with the part's oscillator (a law that agrees is still a second, design-side source of the same value).
bool is_current_mode_scheme(const std::string& scheme);
void check_design_values_on_part(const Law& b) {
    if (!b.part) return;
    const std::string scheme = req_str(b, "controlScheme");
    std::vector<const char*> keys;
    if (is_current_mode_scheme(scheme)) keys = {"switchingFrequency", "currentSenseGain"};
    else if (scheme == "voltageModePWM") keys = {"switchingFrequency", "rampAmplitude"};
    for (const char* k : keys)
        if (b.contains(k))
            fail(CtasConversionReason::DesignValueOnPart, {b.field(k)},
                 std::string("a catalogue part (manufacturerInfo present) states the design value ") + b.field(k) +
                     ", which the circuit sets");
}

bool is_current_mode_scheme(const std::string& scheme) {
    return scheme == "peakCurrentMode" || scheme == "pfcAverageCurrentMode" || scheme == "quasiResonant";
}

// The printed transresistance of an internal current sense {switch: main, transresistance} (CTAS 83ccfde), V/A.
double internal_transresistance(const Law& b) {
    const json& cs = b.at("currentSense");
    if (!cs.contains("switch") || !cs.at("switch").is_string() || cs.at("switch").get<std::string>() != "main")
        fail(CtasConversionReason::Unsupported, {b.field("currentSense.switch")},
             "an internal current sense of a switch other than 'main' is not lowered");
    if (!cs.contains("transresistance") || !cs.at("transresistance").is_number())
        fail(CtasConversionReason::MissingDatasheetField, {b.field("currentSense.transresistance")},
             "the internal current sense states no transresistance");
    const double r = cs.at("transresistance").get<double>();
    if (!(r > 0.0))
        fail(CtasConversionReason::InvalidDatasheetValue, {b.field("currentSense.transresistance")},
             b.path + ".currentSense.transresistance must be > 0, is " + num(r));
    return r;
}

// The part form's own consistency (CTAS c633e52): a catalogue part, one of the three current-mode schemes,
// no design value next to currentSense, a positive stated internalGain. Returns internalGain.
double part_form_internal_gain(const Law& b) {
    const std::string scheme = req_str(b, "controlScheme");
    if (!is_current_mode_scheme(scheme))
        fail(CtasConversionReason::Unsupported, {b.field("currentSense")},
             b.path + ".currentSense is the part form of peakCurrentMode / pfcAverageCurrentMode / "
             "quasiResonant only, and the block's controlScheme is '" + scheme + "'");
    if (!b.part)
        fail(CtasConversionReason::Unsupported, {b.field("currentSense"), "manufacturerInfo"},
             "behavioral.currentSense names a part pin, and the controller is not a part (no manufacturerInfo)");
    for (const char* k : {"switchingFrequency", "currentSenseGain"})
        if (b.contains(k))
            fail(CtasConversionReason::DesignValueOnPart, {b.field(k)},
                 std::string("a part-form law (currentSense) states the design value ") + k +
                     ", which the circuit sets (the oscillator's timing component / the sense shunt)");
    const json& cs = b.at("currentSense");
    // The internal sense of an integrated main switch (ABT #3541): the comparator gain is the printed transresistance.
    if (cs.is_object() && cs.contains("switch")) {
        if (scheme != "peakCurrentMode")
            fail(CtasConversionReason::Unsupported, {b.field("currentSense.switch")},
                 "the internal current sense {switch, transresistance} is lowered for peakCurrentMode, and the block's "
                 "controlScheme is '" + scheme + "'");
        return internal_transresistance(b);
    }
    if (uses_emulated_sense(b)) {
        if (scheme != "peakCurrentMode")
            fail(CtasConversionReason::Unsupported, {b.field("currentSense.rampPin")},
                 "the emulated current sense {pin, internalGain, rampPin} is a peakCurrentMode form, and the block's "
                 "controlScheme is '" + scheme + "'");
        if (!cs.at("rampPin").is_string() || cs.at("rampPin").get<std::string>().empty())
            fail(CtasConversionReason::MissingBehavioralField, {b.field("currentSense.rampPin")},
                 b.path + ".currentSense names no rampPin");
    }
    if (!cs.is_object() || !cs.contains("internalGain") || !cs.at("internalGain").is_number())
        fail(CtasConversionReason::MissingDatasheetField, {b.field("currentSense.internalGain")},
             b.path + ".currentSense states no internalGain");
    const double g = cs.at("internalGain").get<double>();
    if (!(g > 0.0))
        fail(CtasConversionReason::InvalidDatasheetValue, {b.field("currentSense.internalGain")},
             b.path + ".currentSense.internalGain must be > 0, is " + num(g));
    return g;
}

// The voltageModePWM part form's own consistency (CTAS c9bf2fb): a catalogue part, voltageModePWM, no design value
// next to ramp, a ramp of a known kind with its printed values.
RampSetting part_form_ramp(const Law& b) {
    const std::string scheme = req_str(b, "controlScheme");
    if (scheme != "voltageModePWM")
        fail(CtasConversionReason::Unsupported, {b.field("ramp")},
             b.path + ".ramp is the part form of voltageModePWM only, and the block's controlScheme is '" + scheme + "'");
    if (!b.part)
        fail(CtasConversionReason::Unsupported, {b.field("ramp"), "manufacturerInfo"},
             "behavioral.ramp is the part form of a catalogue controller, and the controller is not a part "
             "(no manufacturerInfo)");
    for (const char* k : {"switchingFrequency", "rampAmplitude"})
        if (b.contains(k))
            fail(CtasConversionReason::DesignValueOnPart, {b.field(k)},
                 std::string("a part-form law (ramp) states the design value ") + k +
                     ", which the circuit sets (the oscillator's timing component / the printed ramp)");
    const json& r = b.at("ramp");
    if (!r.is_object() || !r.contains("kind"))
        fail(CtasConversionReason::MissingBehavioralField, {b.field("ramp.kind")}, b.path + ".ramp states no kind");
    const std::string kind = r.at("kind").get<std::string>();
    RampSetting out{RampSetting::Kind::Fixed};
    auto positive = [&](const char* k) -> double {
        if (!r.contains(k) || !r.at(k).is_number())
            fail(CtasConversionReason::MissingBehavioralField, {b.field("ramp.") + k},
                 "a '" + kind + "' ramp states no " + k);
        const double v = r.at(k).get<double>();
        if (!(v > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {b.field("ramp.") + k},
                 b.field("ramp.") + k + " must be > 0, is " + num(v));
        return v;
    };
    if (kind == "fixed") {
        out.amplitude = positive("amplitude");
    } else if (kind == "inputFeedForward") {
        out.kind = RampSetting::Kind::InputFeedForward;
        out.fractionOfInput = positive("fractionOfInput");
        if (!r.contains("inputPin") || !r.at("inputPin").is_string() || r.at("inputPin").get<std::string>().empty())
            fail(CtasConversionReason::MissingBehavioralField, {b.field("ramp.inputPin")},
                 "an 'inputFeedForward' ramp states no inputPin");
        out.inputPin = r.at("inputPin").get<std::string>();
    } else if (kind == "rampPin") {
        // LM25037 SNVS572E p13: V(RAMP) against V(COMP) - 1 V, RAMP discharged through 5 ohm (p6) during the dead time.
        out.kind = RampSetting::Kind::RampPin;
        if (!r.contains("pin") || !r.at("pin").is_string() || r.at("pin").get<std::string>().empty())
            fail(CtasConversionReason::MissingBehavioralField, {b.field("ramp.pin")}, "a 'rampPin' ramp states no pin");
        out.pin = r.at("pin").get<std::string>();
        for (const char* k : {"comparatorOffset", "resetResistance"})
            if (!r.contains(k))
                fail(CtasConversionReason::MissingDatasheetField, {b.field("ramp.") + k}, "a 'rampPin' ramp states no " + std::string(k));
        out.comparatorOffset = PEAS::resolve_dimensional_values(r.at("comparatorOffset"));
        out.resetResistance = PEAS::resolve_dimensional_values(r.at("resetResistance"));
        if (!(out.resetResistance > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {b.field("ramp.resetResistance")}, "ramp.resetResistance must be > 0");
    } else {
        fail(CtasConversionReason::Unsupported, {b.field("ramp.kind")}, "unknown ramp kind '" + kind + "'");
    }
    return out;
}

} // namespace

namespace {
bool is_four_switch(const Law& b) {
    return b.contains("controlScheme") && b.at("controlScheme") == "fourSwitchBuckBoost";
}
bool uses_internal_sense(const Law& b) {
    return b.contains("currentSense") && b.at("currentSense").is_object() && b.at("currentSense").contains("switch");
}
}  // namespace

bool is_four_switch_buck_boost(const json& peas) {
    const std::optional<Law> b = law_of(controller_of(peas));
    return b && is_four_switch(*b);
}

// True only for the EXTERNAL shunt form {pin, internalGain}: the caller must find the shunt. The internal sense of an
// integrated switch {switch, transresistance} (ABT #3541) has no shunt. The four-switch buck-boost's currentSense is
// differential (pin / returnPin, read on csP / csM): the caller finds no shunt and no R_i is formed, so it is not the
// single-pin part form this names either.
bool uses_current_sense(const json& peas) {
    const std::optional<Law> b = law_of(controller_of(peas));
    return b && b->contains("currentSense") && !is_four_switch(*b) && !uses_internal_sense(*b);
}

namespace {
// The variable-frequency part-form schemes of converter ICs (ABT #3541): no clock.
bool is_unclocked_part_scheme(const Law& b) {
    if (!b.contains("controlScheme") || !b.at("controlScheme").is_string()) return false;
    const std::string s = b.at("controlScheme").get<std::string>();
    return s == "constantOffTime" || s == "hystereticCurrentMode" || s == "valleyCurrentConstantOnTime";
}
}  // namespace

bool uses_part_form(const json& peas) {
    const std::optional<Law> b = law_of(controller_of(peas));
    return b && (b->contains("currentSense") || is_four_switch(*b) || b->contains("ramp"));
}

std::optional<std::string> emulated_current_ramp_pin(const json& peas) {
    const std::optional<Law> b = law_of(controller_of(peas));
    if (!b || !uses_emulated_sense(*b)) return std::nullopt;
    part_form_internal_gain(*b);   // validates the form
    return b->at("currentSense").at("rampPin").get<std::string>();
}

std::optional<SlopeRamp> slope_ramp(const json& peas) {
    const json& ctrl = controller_of(peas);
    const std::optional<Law> b = law_of(ctrl);
    if (!b || !b->part || req_str(*b, "controlScheme") != "peakCurrentMode") return std::nullopt;
    return part_slope_ramp(ctrl, *b);
}

std::optional<RampSetting> ramp_setting(const json& peas) {
    const std::optional<Law> law = law_of(controller_of(peas));
    if (!law) return std::nullopt;
    const Law& b = *law;
    if (b.contains("ramp")) return part_form_ramp(b);
    if (req_str(b, "controlScheme") != "voltageModePWM") return std::nullopt;
    RampSetting out{RampSetting::Kind::Fixed};
    out.amplitude = req_num(b, "rampAmplitude");
    return out;
}

std::optional<double> current_sense_gain(const json& peas, const CtasContext& ctx) {
    const std::optional<Law> b = law_of(controller_of(peas));
    if (b && uses_internal_sense(*b)) return internal_transresistance(*b);
    if (!uses_current_sense(peas)) return std::nullopt;
    const double g = part_form_internal_gain(*b);
    if (!ctx.currentSenseResistance)
        fail(CtasConversionReason::MissingCircuitValue, {"context.currentSenseResistance"},
             "the part's current-sense gain is internalGain x R_shunt and the circuit's shunt was not supplied");
    const double rs = *ctx.currentSenseResistance;
    if (!(rs > 0.0))
        fail(CtasConversionReason::InvalidCircuitValue, {"context.currentSenseResistance"},
             "the circuit's current-sense shunt must be > 0 ohm, is " + num(rs));
    return g * rs;
}

std::optional<double> lowered_switching_frequency(const json& peas, const CtasContext& ctx) {
    const std::optional<ClockFrequency> c = lowered_clock(peas, ctx);
    return c ? std::optional(c->frequency) : std::nullopt;
}

std::optional<ClockFrequency> lowered_clock(const json& peas, const CtasContext& ctx) {
    const json& ctrl = controller_of(peas);
    const std::optional<Law> law = law_of(ctrl);
    if (!law) return std::nullopt;
    const Law& b = *law;
    if (is_unclocked_part_scheme(b)) return std::nullopt;   // ABT #3541: variable frequency, no clock
    if (!uses_part_form(peas)) {
        if (b.contains("switchingFrequency")) return ClockFrequency{req_num(b, "switchingFrequency"), std::nullopt};
        return std::nullopt;
    }
    if (b.contains("ramp")) part_form_ramp(b);
    else if (!is_four_switch_buck_boost(peas)) part_form_internal_gain(b);
    if (req_str(b, "controlScheme") == "quasiResonant") return std::nullopt;   // valley-switched: no clock
    if (const std::optional<ClockFrequency> f = oscillator_clock(peas, ctx)) return f;
    const json* ds = datasheet_of(ctrl);
    const std::string path = kDs + "electrical.oscillator";
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("oscillator"))
        fail(CtasConversionReason::MissingDatasheetField, {path},
             "a part-form " + req_str(b, "controlScheme") + " block takes its clock from the part's "
             "electrical.oscillator, and the record states none");
    fail(CtasConversionReason::Unsupported, {path + ".programming"},
         "a part-form " + req_str(b, "controlScheme") + " block needs a clock, and the part's oscillator "
         "is 'variable'");
}

namespace {
// The printed bound of a dimensionWithTolerance; nullopt when that bound is not printed (the resolver would fall back to
// another one).
std::optional<double> printed_bound(const json& dim, const char* key, PEAS::DimensionalValues which) {
    if (!dim.is_object() || !dim.contains(key) || !dim.at(key).is_number()) return std::nullopt;
    return PEAS::resolve_dimensional_values(dim, which);
}

// The part-to-part frequency tolerance the sheet prints, relative to its typical value, on the side of the violated limit:
// (typ - min) / typ below the range, (max - typ) / typ above it (electrical.oscillator.frequencyAccuracy). nullopt when
// the record states none, or the sheet does not print the typical value or that side's bound.
std::optional<double> printed_frequency_tolerance(const json& osc, const std::string& path, bool below) {
    if (!osc.contains("frequencyAccuracy")) return std::nullopt;
    const json& acc = osc.at("frequencyAccuracy");
    const std::string apath = path + ".frequencyAccuracy";
    if (!acc.contains("frequency"))
        fail(CtasConversionReason::MissingDatasheetField, {apath + ".frequency"}, "frequencyAccuracy states no frequency");
    if (!acc.contains("conditions") || !(acc.at("conditions").contains("timingResistance")
                                         || acc.at("conditions").contains("timingCapacitance")))
        fail(CtasConversionReason::MissingDatasheetField,
             {apath + ".conditions.timingResistance", apath + ".conditions.timingCapacitance"},
             "frequencyAccuracy states neither the R_T nor the C_T its row is printed at");
    const json& dim = acc.at("frequency");
    const std::optional<double> typ = printed_bound(dim, "nominal", PEAS::DimensionalValues::NOMINAL);
    const std::optional<double> bound = below ? printed_bound(dim, "minimum", PEAS::DimensionalValues::MINIMUM)
                                              : printed_bound(dim, "maximum", PEAS::DimensionalValues::MAXIMUM);
    if (!typ || !bound) return std::nullopt;
    if (!(*typ > 0.0) || !(*bound > 0.0) || (below ? *bound > *typ : *bound < *typ))
        fail(CtasConversionReason::InvalidDatasheetValue, {apath + ".frequency"},
             "frequencyAccuracy states " + num(*bound) + " Hz as the " + (below ? "minimum" : "maximum") + " of a typical " +
             num(*typ) + " Hz");
    return std::abs(*bound - *typ) / *typ;
}

// The f > 0 with a f^2 + b f + c = 0, ascending (a double root once); a may be 0. The larger-magnitude root is taken
// from the sum that does not cancel and the other from the product of the roots, so a tiny a costs no digits.
std::vector<double> positive_quadratic_roots(double a, double b, double c, const std::string& epath) {
    std::vector<double> roots;
    if (a == 0.0 && b == 0.0)
        fail(CtasConversionReason::InvalidDatasheetValue, {epath + ".kF2", epath + ".kFC", epath + ".kF"},
             "the printed equation has no term in f at the circuit's C_T");
    if (a == 0.0) {
        roots.push_back(-c / b);
    } else {
        const double discriminant = b * b - 4.0 * a * c;
        if (discriminant < 0.0) return {};
        const double q = -0.5 * (b + std::copysign(std::sqrt(discriminant), b));
        roots.push_back(q / a);
        if (discriminant > 0.0) roots.push_back(c / q);
    }
    roots.erase(std::remove_if(roots.begin(), roots.end(), [](double f) { return !(f > 0.0); }), roots.end());
    std::sort(roots.begin(), roots.end());
    return roots;
}
}  // namespace

namespace { std::string listed_pin(const json& ds, const json& o, const std::string& path, const char* key); }

std::optional<OnOffTimeOscillator> on_off_time_oscillator(const json& peas) {
    const json* ds = datasheet_of(controller_of(peas));
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("oscillator")) return std::nullopt;
    const json& osc = ds->at("electrical").at("oscillator");
    if (osc.value("programming", json()) != "resistorPair") return std::nullopt;
    const std::string ep = kDs + "electrical.oscillator.frequencyEquation";
    if (!osc.contains("frequencyEquation") || osc.at("frequencyEquation").value("form", json()) != "onOffTimeR")
        fail(CtasConversionReason::MissingDatasheetField, {ep + ".form"},
             "a 'resistorPair' oscillator states no onOffTimeR frequencyEquation");
    const json& eq = osc.at("frequencyEquation");
    OnOffTimeOscillator out;
    auto term = [&](const char* k) {
        const std::string tp = ep + "." + k + ".";
        if (!eq.contains(k) || !eq.at(k).is_object())
            fail(CtasConversionReason::MissingDatasheetField, {ep + "." + k}, "the onOffTimeR law states no " + std::string(k));
        const json& t = eq.at(k);
        OnOffTimeOscillator::Term r;
        r.pin = listed_pin(*ds, t, tp, "pin");
        for (const char* c : {"slope", "offset"})
            if (!t.contains(c) || !t.at(c).is_number())
                fail(CtasConversionReason::MissingDatasheetField, {tp + c}, "the record states no " + tp + c);
        r.slope = t.at("slope").get<double>();
        r.offset = t.at("offset").get<double>();
        if (!(r.slope > 0.0)) fail(CtasConversionReason::InvalidDatasheetValue, {tp + "slope"}, tp + "slope must be > 0");
        if (t.contains("outputDelay")) {
            const json& d = t.at("outputDelay");
            if (d == "added") r.delaySign = 1;
            else if (d == "subtracted") r.delaySign = -1;
            else fail(CtasConversionReason::InvalidDatasheetValue, {tp + "outputDelay"}, tp + "outputDelay must be added or subtracted");
        }
        return r;
    };
    out.on = term("onTime");
    out.off = term("offTime");
    if (out.on.pin == out.off.pin)
        fail(CtasConversionReason::InvalidDatasheetValue, {ep + ".onTime.pin", ep + ".offTime.pin"},
             "the onOffTimeR law programs both times on one pin");
    if (!eq.contains("validRange") || !(eq.at("validRange").contains("minimum") || eq.at("validRange").contains("maximum")
                                        || range_not_printed(eq.at("validRange"), ep)))
        fail(CtasConversionReason::MissingDatasheetField, {ep + ".validRange.minimum", ep + ".validRange.maximum"},
             "frequencyEquation validRange states neither bound");
    const json& vr = eq.at("validRange");
    out.rangeNotPrinted = range_not_printed(vr, ep);
    if (vr.contains("minimum")) out.minimumFrequency = vr.at("minimum").get<double>();
    if (vr.contains("maximum")) out.maximumFrequency = vr.at("maximum").get<double>();
    return out;
}

OnOffTimes on_off_times(const json& peas, const OnOffTimeOscillator& o, const CtasContext& ctx) {
    // t_DEL, the activeClamp delay the times are corrected by (UCC2897A Eq.2-5): one value on both edges.
    std::optional<double> tDel;
    if (o.on.delaySign != 0 || o.off.delaySign != 0) {
        const std::optional<ActiveClampGateDrive> a = active_clamp_gate_drive(peas);
        if (!a)
            fail(CtasConversionReason::MissingDatasheetField, {kArr + ".delay"},
                 "the onOffTimeR law corrects its times by the output delay, and the record states no activeClamp arrangement");
        if (a->delayProgramming) tDel = programmed_time(*a->delayProgramming, ctx.clampDelayProgramming,
                                                        "context.clampDelayProgramming");
        else if (*a->mainOffToClampOn == *a->clampOffToMainOn) tDel = *a->mainOffToClampOn;
        else
            fail(CtasConversionReason::InvalidDatasheetValue, {kArr + ".delay.mainOffToClampOn", kArr + ".delay.clampOffToMainOn"},
                 "the onOffTimeR law corrects its times by one output delay, and the record prints two different delays");
    }
    auto time = [&](const OnOffTimeOscillator::Term& t, const std::optional<double>& r, const char* field) {
        const std::string cf = std::string("context.") + field;
        if (!r) fail(CtasConversionReason::MissingCircuitValue, {cf}, "the circuit gave no resistor on pin '" + t.pin + "'");
        if (!(*r > 0.0)) fail(CtasConversionReason::InvalidCircuitValue, {cf}, "the resistor on pin '" + t.pin + "' must be > 0 ohm");
        const double v = t.slope * *r + t.offset + (t.delaySign ? t.delaySign * *tDel : 0.0);
        if (!(v > 0.0))
            fail(CtasConversionReason::InvalidCircuitValue, {cf}, "the printed law gives a time of " + num(v) + " s at the circuit's resistor");
        return v;
    };
    return {time(o.on, ctx.onTimeResistance, "onTimeResistance"), time(o.off, ctx.offTimeResistance, "offTimeResistance")};
}

std::optional<std::string> oscillator_selection_pin(const json& peas) {
    const json* ds = datasheet_of(controller_of(peas));
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("oscillator")) return std::nullopt;
    const json& osc = ds->at("electrical").at("oscillator");
    if (!osc.contains("pinSelection")) return std::nullopt;
    return listed_pin(*ds, osc.at("pinSelection"), kDs + "electrical.oscillator.pinSelection.", "pin");
}

std::optional<DutyCycleClamp> duty_cycle_clamp(const json& peas) {
    const json& ctrl = controller_of(peas);
    const std::optional<Law> law = law_of(ctrl);
    const json* ds = datasheet_of(ctrl);
    if (!law || !ds || !law->contains("dutyCycleClamp")) return std::nullopt;
    const json& c = law->at("dutyCycleClamp");
    const std::string p = law->field("dutyCycleClamp") + ".";
    if (c.value("kind", json()) != "pinRatio")
        fail(CtasConversionReason::Unsupported, {p + "kind"}, "a dutyCycleClamp of kind other than pinRatio is not lowered");
    DutyCycleClamp out{listed_pin(*ds, c, p, "pin"), listed_pin(*ds, c, p, "referencePin"), 0.0};
    if (out.pin == out.referencePin)
        fail(CtasConversionReason::InvalidDatasheetValue, {p + "pin", p + "referencePin"}, "dutyCycleClamp pin is its referencePin");
    if (!c.contains("fraction") || !c.at("fraction").is_number())
        fail(CtasConversionReason::MissingDatasheetField, {p + "fraction"}, "dutyCycleClamp states no fraction");
    out.fraction = c.at("fraction").get<double>();
    if (!(out.fraction > 0.0 && out.fraction <= 1.0))
        fail(CtasConversionReason::InvalidDatasheetValue, {p + "fraction"}, "dutyCycleClamp fraction must lie in (0, 1]");
    return out;
}

std::optional<LineDutyLimiter> line_duty_limiter(const json& peas) {
    const json& ctrl = controller_of(peas);
    const std::optional<Law> law = law_of(ctrl);
    const json* ds = datasheet_of(ctrl);
    if (!law || !ds || !law->contains("lineDutyLimiter")) return std::nullopt;
    const json& l = law->at("lineDutyLimiter");
    const std::string p = law->field("lineDutyLimiter") + ".";
    LineDutyLimiter out{listed_pin(*ds, l, p, "pin"), {}};
    if (!l.contains("points") || !l.at("points").is_array() || l.at("points").size() < 2)
        fail(CtasConversionReason::MissingDatasheetField, {p + "points"}, "lineDutyLimiter states fewer than two rows");
    for (size_t i = 0; i < l.at("points").size(); ++i) {
        const json& r = l.at("points").at(i);
        const std::string rp = p + "points[" + std::to_string(i) + "].";
        for (const char* k : {"voltage", "maximumDutyCycle"})
            if (!r.contains(k) || !r.at(k).is_number())
                fail(CtasConversionReason::MissingDatasheetField, {rp + k}, "the record states no " + rp + k);
        const double v = r.at("voltage").get<double>(), d = r.at("maximumDutyCycle").get<double>();
        if (!(d > 0.0 && d < 1.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {rp + "maximumDutyCycle"}, rp + "maximumDutyCycle must lie in (0, 1)");
        if (!out.points.empty() && !(v > out.points.back().first))
            fail(CtasConversionReason::InvalidDatasheetValue, {rp + "voltage"}, "lineDutyLimiter voltages must ascend strictly");
        out.points.push_back({v, d});
    }
    return out;
}

double line_duty_limit(const LineDutyLimiter& l, double v, const std::string& contextField) {
    if (v < l.points.front().first || v > l.points.back().first)
        fail(CtasConversionReason::OutOfCurveRange, {contextField},
             "the limiter pin reaches " + num(v) + " V, outside the printed rows [" + num(l.points.front().first) + ", " +
                 num(l.points.back().first) + "] V (refused outside them, Alf ruling 206)");
    for (size_t i = 1; i < l.points.size(); ++i)
        if (v <= l.points[i].first) {
            const auto& [x0, y0] = l.points[i - 1];
            const auto& [x1, y1] = l.points[i];
            return y0 + (y1 - y0) * (v - x0) / (x1 - x0);
        }
    return l.points.back().second;
}

namespace {
// oscillator.pinSelection: the setting the circuit's tie selects (OSC to AGND = logicLevel low, to the part's bias output
// = high, the sheet's own straps: LM5141 SNVSAU0 p13), its law fields over the top-level programming. *fixedOut is set
// when the setting runs on its fixedFrequency: the programming pin open or grounded, or R_T outside the setting's
// programmingWindow (LM5141 Table 1).
json selected_oscillator(const json& osc, const CtasContext& ctx, const std::string& path, std::optional<double>* fixedOut) {
    const json& sel = osc.at("pinSelection");
    const std::string sp = path + ".pinSelection";
    if (!ctx.oscillatorSelectTie)
        fail(CtasConversionReason::MissingCircuitValue, {"context.oscillatorSelectTie"},
             "the part's oscillator law is selected by the tie of pin '" + sel.value("pin", std::string()) +
                 "', and the circuit gave none");
    const std::string level = *ctx.oscillatorSelectTie == CtasContext::StrapTie::AnalogGround ? "low" : "high";
    if (!sel.contains("settings") || !sel.at("settings").is_array())
        fail(CtasConversionReason::MissingDatasheetField, {sp + ".settings"}, "pinSelection states no settings");
    const json* setting = nullptr;
    size_t index = 0;
    for (size_t i = 0; i < sel.at("settings").size(); ++i)
        if (sel.at("settings").at(i).value("logicLevel", json()) == level) {
            if (setting) fail(CtasConversionReason::InvalidDatasheetValue, {sp + ".settings"}, "two settings of logicLevel " + level);
            setting = &sel.at("settings").at(i);
            index = i;
        }
    if (!setting)
        fail(CtasConversionReason::MissingDatasheetField, {sp + ".settings[logicLevel=" + level + "]"},
             "pinSelection states no setting of logicLevel " + level);
    const std::string setp = sp + ".settings[" + std::to_string(index) + "]";
    json merged = json::object();
    for (const char* k : {"programming", "programmingPin"}) if (osc.contains(k)) merged[k] = osc.at(k);
    for (const char* k : {"fixedFrequency", "frequencyCurve", "frequencyEquation", "frequencyAccuracy"})
        if (setting->contains(k)) merged[k] = setting->at(k);
    if (setting->contains("programmingWindow")) {
        const json& w = setting->at("programmingWindow");
        if (!setting->contains("fixedFrequency"))
            fail(CtasConversionReason::MissingDatasheetField, {setp + ".fixedFrequency"},
                 "a setting with a programmingWindow states no fixedFrequency for R_T outside it");
        const double fixed = PEAS::resolve_dimensional_values(setting->at("fixedFrequency"));
        if (ctx.timingPinUnprogrammed && ctx.timingResistance)
            fail(CtasConversionReason::InvalidCircuitValue, {"context.timingPinUnprogrammed", "context.timingResistance"},
                 "the programming pin is both open or grounded and programmed by a resistor");
        if (ctx.timingPinUnprogrammed) { *fixedOut = fixed; return merged; }
        if (ctx.timingResistance) {
            const bool below = w.contains("minimum") && *ctx.timingResistance < w.at("minimum").get<double>();
            const bool above = w.contains("maximum") && *ctx.timingResistance > w.at("maximum").get<double>();
            if (below || above) { *fixedOut = fixed; return merged; }
        }
    } else if (ctx.timingPinUnprogrammed) {
        fail(CtasConversionReason::MissingDatasheetField, {setp + ".programmingWindow"},
             "the programming pin is open or grounded, and the setting states no programmingWindow (no frequency for it)");
    }
    return merged;
}
} // namespace

std::optional<ClockFrequency> oscillator_clock(const json& peas, const CtasContext& ctx) {
    const json& ctrl = controller_of(peas);
    const json* ds = datasheet_of(ctrl);
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("oscillator"))
        return std::nullopt;
    const std::string path = kDs + "electrical.oscillator";
    json selected;   // oscillator.pinSelection: the selected setting's law
    const json* oscp = &ds->at("electrical").at("oscillator");
    if (oscp->contains("outputFrequencyDivider") && oscp->at("outputFrequencyDivider") != 1)
        fail(CtasConversionReason::Unsupported, {path + ".outputFrequencyDivider"},
             "an output that switches at a fraction of the oscillator frequency is not lowered");
    if (oscp->contains("pinSelection")) {
        if (ctx.synchronizedFrequency)
            fail(CtasConversionReason::Unsupported, {path + ".pinSelection", "context.synchronizedFrequency"},
                 "a synchronised clock on a part whose law a pin selects is not lowered");
        std::optional<double> fixed;
        selected = selected_oscillator(*oscp, ctx, path, &fixed);
        if (fixed) return ClockFrequency{*fixed, std::nullopt};
        oscp = &selected;
    }
    const json& osc = *oscp;
    if (!osc.contains("programming"))
        fail(CtasConversionReason::MissingDatasheetField, {path + ".programming"},
             "electrical.oscillator has no programming");
    const std::string prog = osc.at("programming").get<std::string>();
    if (prog == "resistorPair") {
        if (ctx.synchronizedFrequency)
            fail(CtasConversionReason::Unsupported, {path + ".programming", "context.synchronizedFrequency"},
                 "a synchronised clock on a 'resistorPair' oscillator is not lowered");
        const OnOffTimeOscillator o = *on_off_time_oscillator(peas);
        const OnOffTimes t = on_off_times(peas, o, ctx);
        const double f = 1.0 / (t.onTime + t.offTime);
        if ((o.minimumFrequency && f < *o.minimumFrequency) || (o.maximumFrequency && f > *o.maximumFrequency))
            fail(CtasConversionReason::OutOfCurveRange, {path + ".frequencyEquation.validRange"},
                 "the onOffTimeR law gives " + num(f) + " Hz at the circuit's resistors, outside its valid range");
        return ClockFrequency{f, o.rangeNotPrinted ? FrequencyRangeStatus::FrequencyRangeNotPrinted : FrequencyRangeStatus::Within};
    }
    if (ctx.synchronizedFrequency) {
        if (!(*ctx.synchronizedFrequency > 0.0) || !std::isfinite(*ctx.synchronizedFrequency))
            fail(CtasConversionReason::InvalidCircuitValue, {"context.synchronizedFrequency"},
                 "the clock that drives the part must be > 0 Hz, is " + num(*ctx.synchronizedFrequency));
        if (prog == "fixed" || prog == "variable")
            fail(CtasConversionReason::Unsupported, {path + ".programming", "context.synchronizedFrequency"},
                 "a '" + prog + "' oscillator has no programming pin to be synchronised through");
    }
    if (prog == "variable") return std::nullopt;
    if (prog == "fixed") {
        if (!osc.contains("fixedFrequency"))
            fail(CtasConversionReason::MissingDatasheetField, {path + ".fixedFrequency"},
                 "a 'fixed' oscillator states no fixedFrequency");
        return ClockFrequency{PEAS::resolve_dimensional_values(osc.at("fixedFrequency")), std::nullopt};
    }
    if (prog != "resistor" && prog != "capacitor" && prog != "resistorCapacitor")
        fail(CtasConversionReason::Unsupported, {path + ".programming"},
             "unknown oscillator programming '" + prog + "'");
    if (ctx.synchronizedFrequency) return ClockFrequency{*ctx.synchronizedFrequency, std::nullopt};
    const bool hasCurve = osc.contains("frequencyCurve"), hasEq = osc.contains("frequencyEquation");
    if (!hasCurve && !hasEq)
        fail(CtasConversionReason::MissingDatasheetField, {path + ".frequencyCurve", path + ".frequencyEquation"},
             "a '" + prog + "'-programmed oscillator states neither a frequencyCurve nor a frequencyEquation");
    // The circuit values each programming needs (never a default).
    const bool needR = prog != "capacitor", needC = prog != "resistor";
    if (needR && !ctx.timingResistance)
        fail(CtasConversionReason::MissingCircuitValue, {"context.timingResistance"},
             "the part's frequency is set by R_T and the circuit's R_T was not supplied");
    if (needC && !ctx.timingCapacitance)
        fail(CtasConversionReason::MissingCircuitValue, {"context.timingCapacitance"},
             "the part's frequency is set by C_T and the circuit's C_T was not supplied");
    if (hasCurve) {
        const json& curve = osc.at("frequencyCurve");
        const std::string cpath = path + ".frequencyCurve";
        // A record stating both reads the curve inside its range and the printed equation outside it (CTAS c9bf2fb).
        try {
            if (prog == "capacitor")
                return ClockFrequency{curve_log_log(curve, *ctx.timingCapacitance, cpath, "C_T"), FrequencyRangeStatus::Within};
            if (prog == "resistorCapacitor") {
                // The curve is f(R_T) at ONE stated C_T: it can be read only at that C_T.
                if (!curve.contains("conditions") || !curve.at("conditions").contains("timingCapacitance"))
                    fail(CtasConversionReason::MissingDatasheetField, {cpath + ".conditions.timingCapacitance"},
                         "a resistorCapacitor frequencyCurve must state its C_T in conditions.timingCapacitance");
                const double ctCurve = curve.at("conditions").at("timingCapacitance").get<double>();
                if (std::abs(*ctx.timingCapacitance - ctCurve) > 1e-6 * std::abs(ctCurve))
                    fail(CtasConversionReason::OutOfCurveRange, {cpath + ".conditions.timingCapacitance"},
                         "the datasheet curve is stated at C_T = " + num(ctCurve) + " F and the circuit's "
                         "C_T is " + num(*ctx.timingCapacitance) + " F");
            }
            return ClockFrequency{curve_log_log(curve, *ctx.timingResistance, cpath, "R_T"), FrequencyRangeStatus::Within};
        } catch (const CtasConversionError& e) {
            if (!hasEq || e.reason() != CtasConversionReason::OutOfCurveRange) throw;
        }
    }
    // The printed equation (CTAS c9bf2fb), constants in SI as stored.
    const json& eq = osc.at("frequencyEquation");
    const std::string epath = path + ".frequencyEquation";
    for (const char* k : {"form", "validRange"})
        if (!eq.contains(k))
            fail(CtasConversionReason::MissingDatasheetField, {epath + "." + k}, "frequencyEquation states no " + std::string(k));
    const std::string form = eq.at("form").get<std::string>();
    // The printed constants each form states (CTAS controller.json, SI as stored):
    //   inverseRC f = 1/(k R C), inverseR f = k/R, inverseC f = k/C, powerR f = k R^-n          k > 0
    //   reciprocalLinearR (0a77b81, LM5175 eq.5) f = 1/(a R + b)                               a > 0, b >= 0
    //   inverseROffset   (a29af09, LM5117 eq.3)  f = k/(R + r0)                                 k > 0, r0 signed
    //   inverseRPlusConstant (ruling 216, LM73605-Q1 Eq.13) f = k/R + f0                        k > 0, f0 signed, f > 0
    //   polynomialRC     (TPS40210 eq.14)        1/R = kFC f C + kF2 f^2 + kF f + k0 + kC C + kC2 C^2   all signed
    auto constant = [&](const char* c) -> double {
        if (!eq.contains(c) || !eq.at(c).is_number())
            fail(CtasConversionReason::MissingDatasheetField, {epath + "." + c},
                 "a " + form + " frequencyEquation states no " + std::string(c));
        return eq.at(c).get<double>();
    };
    auto positive = [&](const char* c) -> double {
        const double v = constant(c);
        if (!(v > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {epath + "." + c},
                 "frequencyEquation " + std::string(c) + " must be > 0, is " + num(v));
        return v;
    };
    const bool resistorForm = form == "inverseR" || form == "powerR" || form == "reciprocalLinearR"
                              || form == "inverseROffset" || form == "inverseRPlusConstant";
    // The form must match the programming (the schema's condition, re-checked: the lowering reads only the values
    // the programming supplies).
    const bool formOk = (form == "inverseRC" && prog == "resistorCapacitor")
                        || (form == "polynomialRC" && prog == "resistorCapacitor")
                        || (resistorForm && prog == "resistor")
                        || (form == "inverseC" && prog == "capacitor");
    if (!formOk && (resistorForm || form == "inverseRC" || form == "polynomialRC" || form == "inverseC"))
        fail(CtasConversionReason::InvalidDatasheetValue, {epath + ".form", path + ".programming"},
             "frequencyEquation form '" + form + "' does not match oscillator programming '" + prog + "'");
    for (const char* v : {"timingResistance", "timingCapacitance"}) {
        const std::optional<double>& x = std::string(v) == "timingResistance" ? ctx.timingResistance : ctx.timingCapacitance;
        if (x && !(*x > 0.0))
            fail(CtasConversionReason::InvalidCircuitValue, {std::string("context.") + v},
                 std::string("the circuit's ") + v + " must be > 0, is " + num(*x));
    }
    double f = 0.0;
    std::vector<double> solutions;   // every f > 0 the equation allows; one for a form that gives f directly
    if (form == "polynomialRC") {
        const double r = *ctx.timingResistance, c = *ctx.timingCapacitance;
        solutions = positive_quadratic_roots(constant("kF2"), constant("kFC") * c + constant("kF"),
                                             constant("k0") + (constant("kC") + constant("kC2") * c) * c - 1.0 / r,
                                             epath);
        if (solutions.empty())
            fail(CtasConversionReason::NoFrequencySolution, {epath, "context.timingResistance", "context.timingCapacitance"},
                 "no frequency solves the printed equation at R_T = " + num(r) + " ohm and C_T = " + num(c) + " F");
    } else if (form == "inverseRC")      f = 1.0 / (positive("k") * *ctx.timingResistance * *ctx.timingCapacitance);
    else if (form == "inverseR")  f = positive("k") / *ctx.timingResistance;
    else if (form == "inverseC")  f = positive("k") / *ctx.timingCapacitance;
    else if (form == "powerR")    f = positive("k") * std::pow(*ctx.timingResistance, -constant("n"));
    else if (form == "reciprocalLinearR") {
        const double a = positive("a"), b = constant("b");
        if (!(b >= 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {epath + ".b"}, "frequencyEquation b must be >= 0, is " + num(b));
        f = 1.0 / (a * *ctx.timingResistance + b);
    } else if (form == "inverseROffset") {
        const double k = positive("k"), r0 = constant("r0");
        const double den = *ctx.timingResistance + r0;
        if (!(den > 0.0))
            fail(CtasConversionReason::InvalidCircuitValue, {"context.timingResistance", epath + ".r0"},
                 "f = k/(R_T + r0) needs R_T + r0 > 0; R_T = " + num(*ctx.timingResistance) + ", r0 = " + num(r0));
        f = k / den;
    } else if (form == "inverseRPlusConstant") {   // ruling 216, LM73605-Q1 Eq.13
        const double k = positive("k"), f0 = constant("f0");
        f = k / *ctx.timingResistance + f0;
        if (!(f > 0.0))
            fail(CtasConversionReason::NoFrequencySolution, {epath, "context.timingResistance"},
                 "f = k/R_T + f0 gives " + num(f) + " Hz at R_T = " + num(*ctx.timingResistance) + " ohm (no f > 0)");
    } else
        fail(CtasConversionReason::Unsupported, {epath + ".form"}, "unknown frequencyEquation form '" + form + "'");
    // validRange: at least one bound (CTAS a29af09); an absent bound is not printed and not checked. notPrinted (ruling
    // 216): the sheet prints no range at all; the frequency is computed and labelled FrequencyRangeNotPrinted.
    const json& vr = eq.at("validRange");
    if (range_not_printed(vr, epath)) {
        if (solutions.size() > 1)
            fail(CtasConversionReason::AmbiguousFrequencySolution, {epath},
                 "the printed equation has two solutions at the circuit's timing components and prints no range to "
                 "choose between them: " + num(solutions[0]) + " Hz and " + num(solutions[1]) + " Hz");
        return ClockFrequency{solutions.empty() ? f : solutions.front(), FrequencyRangeStatus::FrequencyRangeNotPrinted};
    }
    if (!vr.contains("minimum") && !vr.contains("maximum"))
        fail(CtasConversionReason::MissingDatasheetField, {epath + ".validRange.minimum", epath + ".validRange.maximum"},
             "frequencyEquation validRange states neither bound");
    if (solutions.empty()) solutions.push_back(f);
    const std::optional<double> low = vr.contains("minimum") ? std::optional(vr.at("minimum").get<double>()) : std::nullopt;
    const std::optional<double> high = vr.contains("maximum") ? std::optional(vr.at("maximum").get<double>()) : std::nullopt;
    std::vector<double> inRange;
    for (double s : solutions)
        if (!(low && s < *low) && !(high && s > *high)) inRange.push_back(s);
    if (inRange.size() > 1)
        fail(CtasConversionReason::AmbiguousFrequencySolution, {epath},
             "the printed equation has two solutions in its valid range at the circuit's timing components: " +
             num(inRange[0]) + " Hz and " + num(inRange[1]) + " Hz");
    if (!inRange.empty()) return ClockFrequency{inRange.front(), FrequencyRangeStatus::Within};
    // No solution in the range (Alf 2026-12-12, ABT #3049 ruling 50): one is taken, labelled, when its gap to the limit it
    // violates is smaller than the sheet's own printed frequency tolerance times that limit. A solution inside the range
    // always comes first, so a second root just outside it is never a candidate.
    std::vector<double> nearRange;
    for (double s : solutions) {
        const bool below = low && s < *low;
        const double limit = below ? *low : *high;
        const std::optional<double> tolerance = printed_frequency_tolerance(osc, path, below);
        if (tolerance && std::abs(s - limit) < *tolerance * limit) nearRange.push_back(s);
    }
    if (nearRange.size() > 1)
        fail(CtasConversionReason::AmbiguousFrequencySolution, {epath},
             "the printed equation has two solutions within the printed frequency tolerance of its valid range at the "
             "circuit's timing components: " + num(nearRange[0]) + " Hz and " + num(nearRange[1]) + " Hz");
    if (nearRange.empty())
        fail(CtasConversionReason::OutOfCurveRange, {epath + ".validRange"},
             "the printed equation gives " + num(solutions.front()) + " Hz at the circuit's timing component(s), outside its valid "
             "range [" + (low ? num(*low) : std::string("-")) + ", " + (high ? num(*high) : std::string("-")) + "] Hz");
    return ClockFrequency{nearRange.front(), FrequencyRangeStatus::OutsideRecommendedRange};
}

std::optional<double> oscillator_frequency(const json& peas, const CtasContext& ctx) {
    const std::optional<ClockFrequency> c = oscillator_clock(peas, ctx);
    return c ? std::optional(c->frequency) : std::nullopt;
}

ErrorAmplifierModel error_amplifier(const json& peas) {
    const json& ctrl = controller_of(peas);
    const json* ds = datasheet_of(ctrl);
    const std::string el = kDs + "electrical.";
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("errorAmplifier"))
        fail(CtasConversionReason::MissingDatasheetField, {el + "errorAmplifier"},
             "the circuit wires the part's feedback pin, and the record states no electrical.errorAmplifier");
    const json& e = ds->at("electrical");
    const json& ea = e.at("errorAmplifier");
    const std::string ep = el + "errorAmplifier.";
    if (!ea.contains("type"))
        fail(CtasConversionReason::MissingDatasheetField, {ep + "type"}, "electrical.errorAmplifier states no type");
    const std::string type = ea.at("type").get<std::string>();
    ErrorAmplifierModel m;
    if (type == "voltage") m.type = ErrorAmplifierModel::Type::Voltage;
    else if (type == "transconductance") m.type = ErrorAmplifierModel::Type::Transconductance;
    else
        fail(CtasConversionReason::Unsupported, {ep + "type"},
             "an error amplifier of type '" + type + "' is not modelled (voltage / transconductance)");
    auto need = [&](const char* k) -> double {
        if (!ea.contains(k) || !(ea.at(k).is_number() || ea.at(k).is_object()))
            fail(CtasConversionReason::MissingDatasheetField, {ep + k}, std::string("electrical.errorAmplifier states no ") + k);
        return number_or_band(ea.at(k), ep + k);
    };
    auto positive = [&](const char* k, double v) {
        if (!(v > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {ep + k},
                 std::string("electrical.errorAmplifier.") + k + " must be > 0, is " + num(v));
    };
    if (m.type == ErrorAmplifierModel::Type::Voltage) {
        const double gainDb = need("openLoopGain");
        m.gainBandwidth = need("gainBandwidth");
        // openLoopGain is stored in dB (CTAS controller.json): A0 [V/V] = 10^(dB / 20); 80 dB -> 10,000 V/V.
        if (!(gainDb > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {ep + "openLoopGain"},
                 "electrical.errorAmplifier.openLoopGain must be > 0 dB, is " + num(gainDb));
        positive("gainBandwidth", m.gainBandwidth);
        m.openLoopGain = std::pow(10.0, gainDb / 20.0);
        // Single pole: the gain-bandwidth product is A0 x f_p.
        m.dominantPole = m.gainBandwidth / m.openLoopGain;
    } else {
        m.transconductance = need("transconductance");
        positive("transconductance", m.transconductance);
    }
    // The output currents clamp the transconductance type's current. The voltage type's lowering does not use them, so
    // for it they are read when printed and not asked for.
    auto output_current = [&](const char* k) -> std::optional<double> {
        if (m.type == ErrorAmplifierModel::Type::Voltage && !ea.contains(k)) return std::nullopt;
        const double v = need(k);
        positive(k, v);
        return v;
    };
    m.sourceCurrent = output_current("outputSourceCurrent");
    m.sinkCurrent = output_current("outputSinkCurrent");
    if (!e.contains("referenceVoltage"))
        fail(CtasConversionReason::MissingDatasheetField, {el + "referenceVoltage"},
             "the error amplifier's non-inverting input is the reference, and the record states no electrical.referenceVoltage");
    m.referenceVoltage = PEAS::resolve_dimensional_values(e.at("referenceVoltage"));
    // The printed COMP levels (CTAS 3abdfaa): each side v(referencePin) + level, resolved nominal first.
    if (ea.contains("outputLevels")) {
        const json& ol = ea.at("outputLevels");
        const std::string op = ep + "outputLevels.";
        if (!ds->contains("pins") || !ds->at("pins").is_array())
            fail(CtasConversionReason::MissingDatasheetField, {kDs + "pins"},
                 "errorAmplifier.outputLevels names part pins, and the record lists no pins[]");
        std::set<std::string> pinNames;
        for (const auto& p : ds->at("pins"))
            if (p.contains("name") && p.at("name").is_string()) pinNames.insert(p.at("name").get<std::string>());
        auto side = [&](const char* k, const char* leafPort) -> std::optional<ErrorAmplifierModel::OutputLevel> {
            if (!ol.contains(k)) return std::nullopt;
            const json& sd = ol.at(k);
            const std::string sp = op + k + ".";
            if (!sd.contains("referencePin") || !sd.at("referencePin").is_string())
                fail(CtasConversionReason::MissingDatasheetField, {sp + "referencePin"},
                     std::string("errorAmplifier.outputLevels.") + k + " states no referencePin");
            if (!sd.contains("level"))
                fail(CtasConversionReason::MissingDatasheetField, {sp + "level"},
                     std::string("errorAmplifier.outputLevels.") + k + " states no level");
            ErrorAmplifierModel::OutputLevel lv{sd.at("referencePin").get<std::string>(),
                                                PEAS::resolve_dimensional_values(sd.at("level"))};
            if (!pinNames.count(lv.referencePin))
                fail(CtasConversionReason::InvalidDatasheetValue, {sp + "referencePin"},
                     std::string("errorAmplifier.outputLevels.") + k + ".referencePin names pin '" + lv.referencePin +
                         "', which pins[] does not list");
            m.pinPorts.push_back({lv.referencePin, leafPort});
            return lv;
        };
        m.outputHigh = side("high", "eaHighRef");
        const auto stated = [](const json& o, const char* k) { return o.contains(k) && !o.at(k).is_null(); };
        if (m.outputHigh) {
            const json& level = ol.at("high").at("level");
            if (level.is_object() && stated(level, "minimum") && !stated(level, "nominal") && !stated(level, "maximum")) {
                ErrorAmplifierModel::OutputLevel& hi = *m.outputHigh;
                hi.guaranteed = hi.level;
                hi.basis = ErrorAmplifierModel::LevelBasis::OwnSupply;
                if (hi.level <= 0.0) {
                    hi.level = 0.0;
                } else {
                    if (!e.contains("biasRegulator") || !e.at("biasRegulator").contains("regulationVoltage"))
                        fail(CtasConversionReason::MissingDatasheetField, {el + "biasRegulator.regulationVoltage"},
                             "errorAmplifier.outputLevels.high is printed only as a minimum, which is no limit, and the "
                             "record does not state the supply that limits the amplifier");
                    hi.level = PEAS::resolve_dimensional_values(e.at("biasRegulator").at("regulationVoltage"));
                    if (hi.level < *hi.guaranteed)
                        fail(CtasConversionReason::InvalidDatasheetValue,
                             {el + "biasRegulator.regulationVoltage", op + "high.level"},
                             "the amplifier's guaranteed output level " + num(*hi.guaranteed) +
                                 " V is above the part's own supply " + num(hi.level) + " V");
                }
            }
        }
        m.outputLow = side("low", "eaLowRef");
        if (m.outputHigh && m.outputLow && m.outputHigh->referencePin == m.outputLow->referencePin
            && !(m.outputHigh->level > m.outputLow->level))
            fail(CtasConversionReason::InvalidDatasheetValue, {op + "high.level", op + "low.level"},
                 "errorAmplifier.outputLevels: high " + num(m.outputHigh->level) + " V is not above low " +
                     num(m.outputLow->level) + " V against the same pin");
    }
    return m;
}

namespace {

// The part pin named by o.<key>, which must be in pins[].
std::string listed_pin(const json& ds, const json& o, const std::string& path, const char* key) {
    if (!o.contains(key) || !o.at(key).is_string())
        fail(CtasConversionReason::MissingDatasheetField, {path + key}, "the record states no " + path + key);
    if (!ds.contains("pins") || !ds.at("pins").is_array())
        fail(CtasConversionReason::MissingDatasheetField, {kDs + "pins"},
             path + key + " names a part pin, and the record lists no pins[]");
    const std::string pin = o.at(key).get<std::string>();
    for (const auto& p : ds.at("pins"))
        if (p.contains("name") && p.at("name").is_string() && p.at("name").get<std::string>() == pin) return pin;
    fail(CtasConversionReason::InvalidDatasheetValue, {path + key},
         path + key + " names pin '" + pin + "', which pins[] does not list");
}

} // namespace

std::optional<ErrorAmplifierDisable> error_amplifier_disable(const json& peas) {
    const json* ds = datasheet_of(controller_of(peas));
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("errorAmplifier")
        || !ds->at("electrical").at("errorAmplifier").contains("disable"))
        return std::nullopt;
    const json& d = ds->at("electrical").at("errorAmplifier").at("disable");
    const std::string path = kDs + "electrical.errorAmplifier.disable.";
    ErrorAmplifierDisable out;
    out.pin = listed_pin(*ds, d, path, "pin");
    if (!d.contains("aboveVoltage"))
        fail(CtasConversionReason::MissingDatasheetField, {path + "aboveVoltage"},
             "errorAmplifier.disable states no aboveVoltage");
    out.offAbove = printed_bound(d.at("aboveVoltage"), "maximum", PEAS::DimensionalValues::MAXIMUM);
    return out;
}

std::optional<BiasRegulatorLevels> bias_regulator_levels(const json& peas) {
    const json* ds = datasheet_of(controller_of(peas));
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("biasRegulator")) return std::nullopt;
    const json& b = ds->at("electrical").at("biasRegulator");
    const std::string path = kDs + "electrical.biasRegulator.";
    BiasRegulatorLevels out;
    out.outputPin = listed_pin(*ds, b, path, "outputPin");
    out.inputPin = listed_pin(*ds, b, path, "inputPin");
    if (!b.contains("regulationVoltage"))
        fail(CtasConversionReason::MissingDatasheetField, {path + "regulationVoltage"},
             "biasRegulator states no regulationVoltage");
    out.minimum = printed_bound(b.at("regulationVoltage"), "minimum", PEAS::DimensionalValues::MINIMUM);
    out.maximum = printed_bound(b.at("regulationVoltage"), "maximum", PEAS::DimensionalValues::MAXIMUM);
    if (b.contains("currentLimit")) out.currentLimit = b.at("currentLimit").get<double>();
    if (b.contains("dropoutResistance")) out.dropoutResistance = b.at("dropoutResistance").get<double>();
    if (b.contains("auxiliaryInput"))
        out.auxiliaryPin = listed_pin(*ds, b.at("auxiliaryInput"), path + "auxiliaryInput.", "pin");
    return out;
}

namespace {
// Shared readers of the supply and soft-start blocks (the four-switch leaf and the internal-supply option of the others).
const json& electrical_block(const json& ds, const char* k) {
    const std::string p = kDs + "electrical." + k;
    if (!ds.contains("electrical") || !ds.at("electrical").contains(k) || !ds.at("electrical").at(k).is_object())
        fail(CtasConversionReason::MissingDatasheetField, {p}, "the record states no " + p);
    return ds.at("electrical").at(k);
}
double printed_number(const json& o, const std::string& path, const char* k) {
    if (!o.contains(k) || o.at(k).is_null())
        fail(CtasConversionReason::MissingDatasheetField, {path + k}, "the record states no " + path + k);
    return PEAS::resolve_dimensional_values(o.at(k));
}

// The electrical.uvlo[] entry of one side: exactly one.
const json& uvlo_entry(const json& ds, const std::string& side) {
    const std::string p = kDs + "electrical.uvlo";
    const json& el = ds.at("electrical");
    if (!el.contains("uvlo") || !el.at("uvlo").is_array())
        fail(CtasConversionReason::MissingDatasheetField, {p}, "the record states no electrical.uvlo");
    const json* uv = nullptr;
    for (const auto& u : el.at("uvlo"))
        if (u.value("side", json()) == side) {
            if (uv) fail(CtasConversionReason::InvalidDatasheetValue, {p}, "two electrical.uvlo entries of side " + side);
            uv = &u;
        }
    if (!uv) fail(CtasConversionReason::MissingDatasheetField, {p + "[side=" + side + "]"}, "no electrical.uvlo entry of side " + side);
    return *uv;
}

// The controller's own supply lockout: the entry of side input. Its falling threshold is the printed stopThreshold or,
// on a sheet that prints the rising threshold and the hysteresis (LM25117 SNVS714F p.7: VCC rising 4.0 V, hysteresis
// 0.2 V), startThreshold - hysteresisVoltage, as the enable input reads it.
struct SupplyUvlo { double start = 0.0, stop = 0.0; };
SupplyUvlo parse_supply_uvlo(const json& ds) {
    const std::string p = kDs + "electrical.uvlo[side=input].";
    const json& uv = uvlo_entry(ds, "input");
    if (uv.contains("switchingStopThreshold"))   // ruling 257: a level between the two, with the part on and not switching
        fail(CtasConversionReason::Unsupported, {p + "switchingStopThreshold"},
             "a supply level that stops the switching before the part turns off is not lowered yet");
    SupplyUvlo out;
    out.start = printed_number(uv, p, "startThreshold");
    const bool stop = uv.contains("stopThreshold"), difference = uv.contains("hysteresisVoltage");
    if (!stop && !difference)
        fail(CtasConversionReason::MissingDatasheetField, {p + "stopThreshold", p + "hysteresisVoltage"},
             "the record states the supply lockout's rising threshold and neither its falling threshold nor its hysteresis");
    out.stop = stop ? printed_number(uv, p, "stopThreshold") : out.start - printed_number(uv, p, "hysteresisVoltage");
    if (!(out.start > out.stop))
        fail(CtasConversionReason::InvalidDatasheetValue, {p + (stop ? "stopThreshold" : "hysteresisVoltage")},
             "uvlo startThreshold must exceed its falling threshold");
    return out;
}

SoftStartModel parse_soft_start(const json& ds) {
    const json& ss = electrical_block(ds, "softStart");
    const std::string p = kDs + "electrical.softStart.";
    SoftStartModel m;
    m.pin = listed_pin(ds, ss, p, "pin");
    if (!ss.contains("reference"))
        fail(CtasConversionReason::MissingDatasheetField, {p + "reference"}, "softStart states no reference");
    if (ss.at("reference") == "clampsControlInput")
        fail(CtasConversionReason::Unsupported, {p + "reference"},
             "a soft start that clamps the control input (V(COMP) <= V(SS) + controlInputOffset) is not lowered yet");
    if (ss.at("reference") != "lowerOfSoftStartAndReference")
        fail(CtasConversionReason::Unsupported, {p + "reference"}, "softStart reference is not lowered");
    const bool resistive = ss.contains("chargeResistance") || ss.contains("chargeSourcePin");
    if (resistive && ss.contains("chargeCurrent"))
        fail(CtasConversionReason::InvalidDatasheetValue, {p + "chargeCurrent", p + "chargeResistance"},
             "softStart states both a charge current and a charge resistance");
    if (resistive) {
        m.chargeResistance = printed_number(ss, p, "chargeResistance");
        m.chargeSourcePin = listed_pin(ds, ss, p, "chargeSourcePin");
        if (m.chargeSourcePin == m.pin)
            fail(CtasConversionReason::InvalidDatasheetValue, {p + "chargeSourcePin"}, "softStart chargeSourcePin is the soft-start pin");
        if (!(*m.chargeResistance > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {p + "chargeResistance"}, "softStart chargeResistance must be > 0");
        if (ss.contains("chargeSourceClamp")) m.chargeSourceClamp = printed_number(ss, p, "chargeSourceClamp");
        if (ss.contains("clampVoltage")) m.clampVoltage = printed_number(ss, p, "clampVoltage");
    } else {
        m.chargeCurrent = printed_number(ss, p, "chargeCurrent");
        // Absent: the sheet prints no clamp, and the pin rises until the internal reference takes over (Alf ruling 225).
        if (ss.contains("clampVoltage")) m.clampVoltage = printed_number(ss, p, "clampVoltage");
        if (!(m.chargeCurrent > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {p + "chargeCurrent"}, "softStart chargeCurrent must be > 0");
        if (ss.contains("initialStage")) {
            const json& st = ss.at("initialStage");
            m.initialCurrent = printed_number(st, p + "initialStage.", "chargeCurrent");
            m.initialUntil = printed_number(st, p + "initialStage.", "untilVoltage");
            if (!(*m.initialCurrent > 0.0) || !(*m.initialUntil > 0.0) || (m.clampVoltage && !(*m.initialUntil < *m.clampVoltage)))
                fail(CtasConversionReason::InvalidDatasheetValue, {p + "initialStage"},
                     "softStart initialStage needs a current > 0 and a voltage between 0 and the pin's clamp");
        }
    }
    // Absent: the amplifier regulates to min(V_ref, V(pin)) (Alf ruling 225; LM5117 / LM25117 7.3.6).
    if (ss.contains("referenceOffset")) m.referenceOffset = printed_number(ss, p, "referenceOffset");
    if (ss.contains("diodeEmulationBelow")) {
        m.diodeEmulationBelow = printed_number(ss, p, "diodeEmulationBelow");
        if (!m.clampVoltage)
            fail(CtasConversionReason::MissingDatasheetField, {p + "clampVoltage"},
                 "softStart diodeEmulationBelow is read against the pin's clamp, and the record states none");
        if (!(*m.diodeEmulationBelow > 0.0 && *m.diodeEmulationBelow < *m.clampVoltage))
            fail(CtasConversionReason::InvalidDatasheetValue, {p + "diodeEmulationBelow", p + "clampVoltage"},
                 "softStart diodeEmulationBelow must lie between 0 and the voltage the soft-start pin is clamped to");
    }
    return m;
}

// The regulator's law and its return pins (pins[] function pgnd); not the lockout, which its caller reads.
BiasRegulatorModel parse_bias_regulator(const json& ds) {
    const json& br = electrical_block(ds, "biasRegulator");
    const std::string p = kDs + "electrical.biasRegulator.";
    BiasRegulatorModel m;
    m.outputPin = listed_pin(ds, br, p, "outputPin");
    m.inputPin = listed_pin(ds, br, p, "inputPin");
    m.regulationVoltage = printed_number(br, p, "regulationVoltage");
    m.currentLimit = printed_number(br, p, "currentLimit");
    m.dropoutResistance = printed_number(br, p, "dropoutResistance");
    if (br.contains("auxiliaryInput")) {
        const json& ax = br.at("auxiliaryInput");
        m.auxiliary = BiasRegulatorModel::Auxiliary{listed_pin(ds, ax, p + "auxiliaryInput.", "pin"),
                                                    printed_number(ax, p + "auxiliaryInput.", "switchoverVoltage")};
    }
    for (const auto& pin : ds.at("pins"))
        if (pin.value("function", json()) == "pgnd" && pin.contains("name")) m.returnPins.push_back(pin.at("name").get<std::string>());
    if (m.returnPins.empty())
        fail(CtasConversionReason::MissingDatasheetField, {kDs + "pins[function=pgnd]"},
             "the record lists no pgnd pin (the bias regulator and UVLO return)");
    return m;
}

// V: the band over which a modelled current source that charges a capacitor up to a printed level falls from its full
// current to zero below that level: the VCC regulator (bias_regulator_current) and the soft-start clamp
// (soft_start_current). A property of these two models, not of the solver: it does not follow
// CtasContext::solverVoltageTolerance, at which (1 uV) both end runs in "timestep too small" on PMP21274 (LM5122):
//   - the regulator's law is flat on both sides of the band (full limit below, zero above), so Newton's iteration lands on
//     the slope only if the band is not much narrower than what one time step at full current moves the capacitor (62 mA
//     into 1 uF for 22 ns: 1.4 mV). At 62,000 S it jumps between zero and the full limit (trouble at the capacitor of the
//     VIN pin that feeds the regulator);
//   - a run that starts from a DC operating point starts with SS at its clamp, on the bend of the law, and stops at the
//     second clock edge (trouble at the soft-start source) unless the band is wider.
// 10 mV is far inside the printed tolerance of the levels (LM5122 VCC: 6.9 V to 8.3 V, +-0.7 V). On PMP21274 regulator bands
// of 1 mV and 10 mV gave the same efficiency to 0.0002.
constexpr double kChargeBand = 10e-3;

// The regulator's current from node src into node out, against node g.
std::string bias_regulator_current(const BiasRegulatorModel& m) {
    return "min(" + num(m.currentLimit) + ",max(0,min(((" + num(m.regulationVoltage) + ")-v(out,g))*(" +
           num(m.currentLimit / kChargeBand) + "),v(src,out)/(" + num(m.dropoutResistance) + "))))";
}
// A charging current from node a into node s: `current` up to the voltage `level` (a SPICE expression), back above it.
std::string charging_current(double current, const std::string& level) {
    return "(" + num(current) + ")*min(1,max(0,((" + level + ")-v(s,a))/(" + num(kChargeBand) + ")))-(" +
           num(current / kChargeBand) + ")*max(0,v(s,a)-(" + level + "))";
}
// The soft-start pin's: I_SS up to the clamp.
// The charge into the soft-start pin s from its reference a. A resistive charge reads the source pin on src (port ssSrc,
// soft_start_is_resistive), clamped where printed, and the pin's own clamp where printed; a two-stage source runs at
// initialCurrent below initialUntil (the same kChargeBand-wide transition as the clamp). A current source without a printed
// clamp charges at its full current whatever V(pin) (Alf ruling 225): the pin has no DC operating point of its own, so a run
// of such a leaf starts from initial conditions.
std::string soft_start_current(const SoftStartModel& m) {
    auto clamped = [&](double current) {
        return m.clampVoltage ? charging_current(current, num(*m.clampVoltage)) : "(" + num(current) + ")";
    };
    if (m.chargeResistance) {
        const std::string src = m.chargeSourceClamp ? "min(v(src,a)," + num(*m.chargeSourceClamp) + ")" : "v(src,a)";
        std::string i = "(" + src + "-v(s,a))/(" + num(*m.chargeResistance) + ")";
        if (m.clampVoltage) i = "min(" + i + "," + charging_current(1e3, num(*m.clampVoltage)) + ")";
        return i;
    }
    if (!m.initialCurrent) return clamped(m.chargeCurrent);
    const std::string first = "min(1,max(0,((" + num(*m.initialUntil) + ")-v(s,a))/(" + num(kChargeBand) + ")))";
    return first + "*(" + num(*m.initialCurrent) + ")+(1-" + first + ")*(" + clamped(m.chargeCurrent) + ")";
}

// One electrical.gateDrive.outputLevels entry (CTAS fd30421), index `index`, parsed against the record's pins[]. prefix
// names the leaf ports (see portName below); highLowGateFunctions also accepts pins[] functions gateHighSide /
// gateLowSide as output pins (the four-switch buck-boost's HDRVx / LDRVx).
GateDriveLevels parse_gate_drive_entry(const json& ds, const json& ol, size_t index, const std::string& prefix,
                                       bool highLowGateFunctions) {
    const std::string olPath = kDs + "electrical.gateDrive.outputLevels";
    const std::string op = olPath + "[" + std::to_string(index) + "].";
    const std::string at = "gateDrive.outputLevels[" + std::to_string(index) + "]";
    // Leaf port names: the single-output schemes keep drvHigh / drvLow / drvSupply / drvRef / gate / gateSink; a
    // multi-output scheme names each output's ports after its gate port (prefix, prefix + "DrvHigh", ...).
    auto portName = [&](const char* base, const char* prefixed) {
        return prefix.empty() ? std::string(base) : prefix + prefixed;
    };
    if (!ol.contains("kind"))
        fail(CtasConversionReason::MissingDatasheetField, {op + "kind"}, at + " states no kind");
    std::set<std::string> pinNames;
    if (!ds.contains("pins") || !ds.at("pins").is_array())
        fail(CtasConversionReason::MissingDatasheetField, {kDs + "pins"},
             "gateDrive.outputLevels names part pins, and the record lists no pins[]");
    // pins[] entries with a gate-drive function: the only pins an output may name. Every gate-drive role counts (Alf
    // ruling 206: CTAS validate.py GATE_DRIVE_ROLES, LM5026 / LM25037 / UCC28C45 list their outputs as pwmOutput).
    static const std::set<std::string> kGateDriveRoles{"gate", "pwmOutput", "gateHighSide", "gateLowSide", "syncRectifierGate"};
    (void)highLowGateFunctions;
    std::set<std::string> gatePins;
    for (const auto& p : ds.at("pins"))
        if (p.contains("name") && p.at("name").is_string()) {
            pinNames.insert(p.at("name").get<std::string>());
            if (p.value("function", json()).is_string() && kGateDriveRoles.count(p.at("function").get<std::string>()))
                gatePins.insert(p.at("name").get<std::string>());
        }
    if (ol.contains("inputPin"))
        fail(CtasConversionReason::InvalidDatasheetValue, {op + "inputPin"},
             at + ".inputPin is stated on a controller; only a gateDriver's output is commanded "
             "by a pin");
    GateDriveLevels g{GateDriveLevels::Kind::RailToRail};
    // onLevel (CTAS 3abdfaa): the level while the scheme commands its switch on.
    if (!ol.contains("onLevel") || !ol.at("onLevel").is_string())
        fail(CtasConversionReason::MissingDatasheetField, {op + "onLevel"}, at + " states no onLevel");
    const std::string on = ol.at("onLevel").get<std::string>();
    if (on != "high" && on != "low")
        fail(CtasConversionReason::InvalidDatasheetValue, {op + "onLevel"},
             at + ".onLevel must be high or low, is '" + on + "'");
    g.onHigh = on == "high";
    auto pin_in = [&](const json& o, const std::string& path, const char* k, const std::string& leafPort) -> std::string {
        if (!o.contains(k) || !o.at(k).is_string())
            fail(CtasConversionReason::MissingDatasheetField, {path + k}, "gateDrive.outputLevels states no " + path + k);
        const std::string n = o.at(k).get<std::string>();
        if (!pinNames.count(n))
            fail(CtasConversionReason::InvalidDatasheetValue, {path + k},
                 path + k + " names pin '" + n + "', which pins[] does not list");
        g.pinPorts.push_back({n, leafPort});
        return n;
    };
    auto positive = [&](const json& o, const std::string& path, const char* k) -> double {
        if (!o.contains(k))
            fail(CtasConversionReason::MissingDatasheetField, {path + k}, "gateDrive.outputLevels states no " + path + k);
        const double v = PEAS::resolve_dimensional_values(o.at(k));
        if (!(v > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {path + k}, path + k + " must be > 0, is " + num(v));
        return v;
    };
    auto pin = [&](const char* k, const std::string& leafPort) { return pin_in(ol, op, k, leafPort); };
    auto value = [&](const char* k) { return positive(ol, op, k); };
    const std::string kind = ol.at("kind").get<std::string>();
    if (kind == "railToRail") {
        g.highPin = pin("highPin", portName("drvHigh", "DrvHigh"));
        g.lowPin = pin("lowPin", portName("drvLow", "DrvLow"));
    } else if (kind == "belowSupply") {
        g.kind = GateDriveLevels::Kind::BelowSupply;
        g.supplyPin = pin("supplyPin", portName("drvSupply", "DrvSupply"));
        g.swing = value("swing");
    } else if (kind == "regulated") {
        g.kind = GateDriveLevels::Kind::Regulated;
        g.referencePin = pin("referencePin", portName("drvRef", "DrvRef"));
        g.level = value("level");
    } else if (kind == "regulatedCappedBySupply") {
        g.kind = GateDriveLevels::Kind::RegulatedCappedBySupply;
        g.supplyPin = pin("supplyPin", portName("drvSupply", "DrvSupply"));
        g.referencePin = pin("referencePin", portName("drvRef", "DrvRef"));
        g.level = value("level");
    } else {
        fail(CtasConversionReason::Unsupported, {op + "kind"}, "unknown gateDrive.outputLevels kind '" + kind + "'");
    }
    // The output pin(s) (CTAS fd30421).
    if (!ol.contains("output") || !ol.at("output").is_object())
        fail(CtasConversionReason::MissingDatasheetField, {op + "output"}, at + " states no output");
    const json& out = ol.at("output");
    const std::string oq = op + "output.";
    if (!out.contains("kind") || !out.at("kind").is_string())
        fail(CtasConversionReason::MissingDatasheetField, {oq + "kind"}, at + ".output states no kind");
    const std::string okind = out.at("kind").get<std::string>();
    auto output_pin = [&](const char* k, const std::string& leafPort) {
        const std::string n = pin_in(out, oq, k, leafPort);
        if (!gatePins.count(n))
            fail(CtasConversionReason::InvalidDatasheetValue, {oq + k},
                 oq + k + " names pin '" + n + "', which pins[] does not list with a gate function");
        return n;
    };
    if (okind == "single") {
        g.output.kind = GateDriveLevels::Output::Kind::Single;
        g.output.pin = output_pin("pin", prefix.empty() ? std::string("gate") : prefix);
        const bool up = out.contains("pullUpResistance"), down = out.contains("pullDownResistance");
        if (up != down)
            fail(CtasConversionReason::Unsupported, {oq + (up ? "pullDownResistance" : "pullUpResistance")},
                 "a single gate-drive output printing only its " + std::string(up ? "pull-up" : "pull-down") +
                     " resistance: one side would be an ideal source and the other a resistance, and the record "
                     "does not state the other side's resistance");
        if (up) {
            g.output.pullUp = positive(out, oq, "pullUpResistance");
            g.output.pullDown = positive(out, oq, "pullDownResistance");
        }
    } else if (okind == "split") {
        g.output.kind = GateDriveLevels::Output::Kind::Split;
        g.output.sourcePin = output_pin("sourcePin", prefix.empty() ? std::string("gate") : prefix);
        g.output.sinkPin = output_pin("sinkPin", (prefix.empty() ? std::string("gate") : prefix) + "Sink");
        g.output.pullUp = positive(out, oq, "pullUpResistance");
        g.output.pullDown = positive(out, oq, "pullDownResistance");
    } else {
        fail(CtasConversionReason::Unsupported, {oq + "kind"}, "unknown gateDrive output kind '" + okind + "'");
    }
    return g;
}

// electrical.gateDrive.deadTimes: the two edges of a high-side / low-side pair, resolved.
struct DeadTimes { double highOffToLowOn = 0.0, lowOffToHighOn = 0.0; };
DeadTimes parse_dead_times(const json& gd) {
    const std::string p = kDs + "electrical.gateDrive.deadTimes";
    if (!gd.contains("deadTimes") || !gd.at("deadTimes").is_array())
        fail(CtasConversionReason::MissingDatasheetField, {p}, "the record states no gateDrive.deadTimes");
    std::optional<double> tHL, tLH;
    for (const auto& d : gd.at("deadTimes")) {
        const std::string e = d.value("edge", "");
        if (e != "highSideOffToLowSideOn" && e != "lowSideOffToHighSideOn") continue;
        std::optional<double>& t = e == "highSideOffToLowSideOn" ? tHL : tLH;
        if (t)
            fail(CtasConversionReason::InvalidDatasheetValue, {p}, "gateDrive.deadTimes states '" + e + "' twice");
        t = PEAS::resolve_dimensional_values(d.at("value"));
        if (!(*t > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {p}, "dead time '" + e + "' must be > 0");
    }
    if (!tHL)
        fail(CtasConversionReason::MissingDatasheetField, {p + "[highSideOffToLowSideOn]"}, "no highSideOffToLowSideOn dead time");
    if (!tLH)
        fail(CtasConversionReason::MissingDatasheetField, {p + "[lowSideOffToHighSideOn]"}, "no lowSideOffToHighSideOn dead time");
    return DeadTimes{*tHL, *tLH};
}

// Which of two outputLevels entries is the converter's main switch: one output on a gateHighSide pin and one on a
// gateLowSide pin; function.intendedTopologies says which side the main switch is on. Any other pair is Unsupported.
struct OutputRoles { size_t main = 0, synchronous = 0; SynchronousGateDrive::MainSwitch side; };
OutputRoles output_roles(const json& ds, const json& arr) {
    const std::string olPath = kDs + "electrical.gateDrive.outputLevels";
    if (!ds.contains("pins") || !ds.at("pins").is_array())
        fail(CtasConversionReason::MissingDatasheetField, {kDs + "pins"},
             "gateDrive.outputLevels names part pins, and the record lists no pins[]");
    auto function_of = [&](size_t i) -> std::string {
        const json o = arr.at(i).value("output", json::object());
        const json pin = o.contains("pin") ? o.at("pin") : o.value("sourcePin", json());
        for (const auto& p : ds.at("pins"))
            if (pin.is_string() && p.value("name", json()) == pin && p.value("function", json()).is_string())
                return p.at("function").get<std::string>();
        return "";
    };
    const std::string f0 = function_of(0), f1 = function_of(1);
    if (!((f0 == "gateHighSide" && f1 == "gateLowSide") || (f0 == "gateLowSide" && f1 == "gateHighSide")))
        fail(CtasConversionReason::Unsupported, {olPath},
             "gateDrive.outputLevels lists 2 outputs that are not one high-side and one low-side gate; a controller's "
             "scheme drives one gate output, and which entry it drives is not stated");
    const size_t high = f0 == "gateHighSide" ? 0 : 1, low = 1 - high;
    const std::string tp = kDs + "function.intendedTopologies";
    const json topologies = ds.value("function", json::object()).value("intendedTopologies", json::array());
    if (!topologies.is_array() || topologies.empty())
        fail(CtasConversionReason::MissingDatasheetField, {tp},
             "the part drives a high side and a low side, and the record does not state its topologies: which one is the "
             "main switch cannot be told");
    std::optional<SynchronousGateDrive::MainSwitch> side;
    for (const auto& t : topologies) {
        const std::string n = t.get<std::string>();
        std::optional<SynchronousGateDrive::MainSwitch> s;
        if (n == "buckConverter") s = SynchronousGateDrive::MainSwitch::HighSide;
        else if (n == "boostConverter" || n == "flybackConverter" || n == "sepicConverter")
            s = SynchronousGateDrive::MainSwitch::LowSide;
        if (!s || (side && *side != *s))
            fail(CtasConversionReason::Unsupported, {tp},
                 "function.intendedTopologies does not place the main switch on one side ('" + n + "')");
        side = s;
    }
    return *side == SynchronousGateDrive::MainSwitch::HighSide ? OutputRoles{high, low, *side} : OutputRoles{low, high, *side};
}
} // namespace

namespace {
// ── electrical.gateDrive.outputArrangement (CTAS 428f8d0, gap 8; see CtasConverter.hpp) ──

const json* output_arrangement(const json& ds) {
    if (!ds.contains("electrical") || !ds.at("electrical").contains("gateDrive")) return nullptr;
    const json& gd = ds.at("electrical").at("gateDrive");
    return gd.contains("outputArrangement") ? &gd.at("outputArrangement") : nullptr;
}

std::string arrangement_kind(const json& a) {
    if (!a.is_object() || !a.contains("kind") || !a.at("kind").is_string())
        fail(CtasConversionReason::MissingDatasheetField, {kArr + ".kind"}, "gateDrive.outputArrangement states no kind");
    const std::string k = a.at("kind").get<std::string>();
    if (k != "activeClamp" && k != "alternating")
        fail(CtasConversionReason::Unsupported, {kArr + ".kind"}, "gateDrive.outputArrangement kind '" + k + "' is not lowered");
    return k;
}

std::string arrangement_pin(const json& a, const std::string& key, const std::string& path) {
    if (!a.contains(key) || !a.at(key).is_string() || a.at(key).get<std::string>().empty())
        fail(CtasConversionReason::MissingDatasheetField, {path}, "gateDrive.outputArrangement states no " + key);
    return a.at(key).get<std::string>();
}

// The outputLevels entry whose output pin (single) / sourcePin (split) is `pin`.
size_t output_entry_of(const json& arr, const std::string& pin, const std::string& path) {
    for (size_t i = 0; i < arr.size(); ++i) {
        const json o = arr.at(i).value("output", json::object());
        const json p = o.contains("pin") ? o.at("pin") : o.value("sourcePin", json());
        if (p.is_string() && p.get<std::string>() == pin) return i;
    }
    fail(CtasConversionReason::InvalidDatasheetValue, {path},
         "gateDrive.outputArrangement names the output '" + pin + "', which is no gateDrive.outputLevels entry's output pin");
}

// The two outputLevels entries the arrangement names, in its order; the array holds exactly those two.
std::pair<size_t, size_t> arrangement_entries(const json& ds, const std::string& first, const std::string& second,
                                              const std::string& firstPath, const std::string& secondPath) {
    const std::string olPath = kDs + "electrical.gateDrive.outputLevels";
    const json& gd = ds.at("electrical").at("gateDrive");
    if (!gd.contains("outputLevels") || !gd.at("outputLevels").is_array())
        fail(CtasConversionReason::MissingDatasheetField, {olPath},
             "gateDrive.outputArrangement names two outputs, and the record states no gateDrive.outputLevels");
    const json& arr = gd.at("outputLevels");
    if (first == second)
        fail(CtasConversionReason::InvalidDatasheetValue, {firstPath, secondPath},
             "gateDrive.outputArrangement names one pin '" + first + "' as both outputs");
    if (arr.size() != 2)
        fail(CtasConversionReason::InvalidDatasheetValue, {olPath},
             "gateDrive.outputArrangement names two outputs, and gateDrive.outputLevels lists " + std::to_string(arr.size()));
    return {output_entry_of(arr, first, firstPath), output_entry_of(arr, second, secondPath)};
}

double arrangement_time(const json& o, const std::string& key, const std::string& path) {
    if (!o.contains(key))
        fail(CtasConversionReason::MissingDatasheetField, {path + key}, "the record states no " + path + key);
    const double t = PEAS::resolve_dimensional_values(o.at(key));
    if (!(t > 0.0)) fail(CtasConversionReason::InvalidDatasheetValue, {path + key}, path + key + " must be > 0");
    return t;
}

std::optional<TimingProgramming::Configuration::Relation> parse_relation(const json& o, const std::string& path, bool required) {
    if (!o.contains("relation")) {
        if (required) fail(CtasConversionReason::MissingDatasheetField, {path + "relation"}, "the record states no " + path + "relation");
        return std::nullopt;
    }
    const json& r = o.at("relation");
    if (r == "deadTime") return TimingProgramming::Configuration::Relation::DeadTime;
    if (r == "overlap") return TimingProgramming::Configuration::Relation::Overlap;
    fail(CtasConversionReason::InvalidDatasheetValue, {path + "relation"}, path + "relation must be 'deadTime' or 'overlap'");
}

TimingProgramming parse_timing_programming(const json& ds, const json& t, const std::string& path, bool withRelation) {
    TimingProgramming out;
    out.pin = listed_pin(ds, t, path, "pin");
    if (!t.contains("configurations") || !t.at("configurations").is_array() || t.at("configurations").empty())
        fail(CtasConversionReason::MissingDatasheetField, {path + "configurations"}, "the record states no " + path + "configurations");
    std::set<std::string> farEnds;
    for (size_t i = 0; i < t.at("configurations").size(); ++i) {
        const json& c = t.at("configurations").at(i);
        const std::string cp = path + "configurations[" + std::to_string(i) + "].";
        TimingProgramming::Configuration k;
        if (c.contains("farEndPin")) k.farEndPin = listed_pin(ds, c, cp, "farEndPin");
        if (k.farEndPin == out.pin)
            fail(CtasConversionReason::InvalidDatasheetValue, {cp + "farEndPin"}, cp + "farEndPin is the programming pin itself");
        if (!farEnds.insert(k.farEndPin).second)
            fail(CtasConversionReason::InvalidDatasheetValue, {cp + "farEndPin"},
                 path + "configurations lists one far end twice");
        if (!c.contains("slope") || !c.at("slope").is_number())
            fail(CtasConversionReason::MissingDatasheetField, {cp + "slope"}, "the record states no " + cp + "slope");
        if (!c.contains("offset") || !c.at("offset").is_number())
            fail(CtasConversionReason::MissingDatasheetField, {cp + "offset"}, "the record states no " + cp + "offset");
        k.slope = c.at("slope").get<double>();
        k.offset = c.at("offset").get<double>();
        if (!(k.slope > 0.0)) fail(CtasConversionReason::InvalidDatasheetValue, {cp + "slope"}, cp + "slope must be > 0");
        if (!(k.offset >= 0.0)) fail(CtasConversionReason::InvalidDatasheetValue, {cp + "offset"}, cp + "offset must be >= 0");
        k.relation = parse_relation(c, cp, withRelation);
        if (!withRelation && k.relation)
            fail(CtasConversionReason::InvalidDatasheetValue, {cp + "relation"}, cp + "relation belongs to an activeClamp delay");
        out.configurations.push_back(k);
    }
    return out;
}

// The arrangement of a part's two gate outputs, when its record states one (nullptr otherwise).
const json* arrangement_of(const json& peas, std::string* kind) {
    const json* ds = datasheet_of(controller_of(peas));
    if (!ds) return nullptr;
    const json* a = output_arrangement(*ds);
    if (a && kind) *kind = arrangement_kind(*a);
    return a;
}
} // namespace

std::optional<ActiveClampGateDrive> active_clamp_gate_drive(const json& peas) {
    std::string kind;
    const json* a = arrangement_of(peas, &kind);
    if (!a || kind != "activeClamp") return std::nullopt;
    const json& ds = *datasheet_of(controller_of(peas));
    const std::string mainPin = arrangement_pin(*a, "mainOutput", kArr + ".mainOutput");
    const std::string clampPin = arrangement_pin(*a, "clampOutput", kArr + ".clampOutput");
    const auto [mi, ci] = arrangement_entries(ds, mainPin, clampPin, kArr + ".mainOutput", kArr + ".clampOutput");
    (void)mi;
    const json& arr = ds.at("electrical").at("gateDrive").at("outputLevels");
    ActiveClampGateDrive out{parse_gate_drive_entry(ds, arr.at(ci), ci, "gateClamp", false), {}, {}, {}, {}};
    const std::string dp = kArr + ".delay.";
    if (!a->contains("delay") || !a->at("delay").is_object())
        fail(CtasConversionReason::MissingDatasheetField, {kArr + ".delay"}, "gateDrive.outputArrangement states no delay");
    const json& d = a->at("delay");
    const std::string dk = d.value("kind", "");
    if (dk == "fixed") {
        out.mainOffToClampOn = arrangement_time(d, "mainOffToClampOn", dp);
        out.clampOffToMainOn = arrangement_time(d, "clampOffToMainOn", dp);
        out.fixedRelation = parse_relation(d, dp, true);
    } else if (dk == "programmedByResistor") {
        out.delayProgramming = parse_timing_programming(ds, d, dp, true);
    } else {
        fail(CtasConversionReason::Unsupported, {dp + "kind"}, "an activeClamp delay of kind '" + dk + "' is not lowered");
    }
    return out;
}

std::optional<AlternatingGateDrive> alternating_gate_drive(const json& peas) {
    std::string kind;
    const json* a = arrangement_of(peas, &kind);
    if (!a || kind != "alternating") return std::nullopt;
    const json& ds = *datasheet_of(controller_of(peas));
    if (!a->contains("outputs") || !a->at("outputs").is_array() || a->at("outputs").size() != 2
        || !a->at("outputs").at(0).is_string() || !a->at("outputs").at(1).is_string())
        fail(CtasConversionReason::MissingDatasheetField, {kArr + ".outputs"},
             "an alternating gateDrive.outputArrangement states no pair of output pins");
    const auto [ai, bi] = arrangement_entries(ds, a->at("outputs").at(0).get<std::string>(), a->at("outputs").at(1).get<std::string>(),
                                              kArr + ".outputs[0]", kArr + ".outputs[1]");
    const json& arr = ds.at("electrical").at("gateDrive").at("outputLevels");
    AlternatingGateDrive out{parse_gate_drive_entry(ds, arr.at(ai), ai, "gateA", false),
                             parse_gate_drive_entry(ds, arr.at(bi), bi, "gateB", false), {}, {}};
    const std::string tp = kArr + ".forcedOffTime.";
    if (!a->contains("forcedOffTime") || !a->at("forcedOffTime").is_object())
        fail(CtasConversionReason::MissingDatasheetField, {kArr + ".forcedOffTime"},
             "an alternating gateDrive.outputArrangement states no forcedOffTime: nothing keeps each output below 50 %");
    const json& t = a->at("forcedOffTime");
    const std::string tk = t.value("kind", "");
    if (tk == "fixed") out.forcedOffTime = arrangement_time(t, "value", tp);
    else if (tk == "programmedByResistor") out.forcedOffProgramming = parse_timing_programming(ds, t, tp, false);
    else if (tk == "oscillatorOffTime") {
        // The onOffTimeR law's offTime (LM25037 RT2): the dead time between the two outputs is the oscillator's off time.
        if (!on_off_time_oscillator(peas))
            fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.oscillator.frequencyEquation.offTime"},
                 "forcedOffTime is the oscillator's off time, and the oscillator states no onOffTimeR law");
        out.oscillatorOffTime = true;
    }
    else fail(CtasConversionReason::Unsupported, {tp + "kind"}, "a forcedOffTime of kind '" + tk + "' is not lowered");
    return out;
}

double programmed_time(const TimingProgramming& t, const std::optional<CtasContext::ProgrammedTiming>& p,
                       const std::string& contextField) {
    if (!p)
        fail(CtasConversionReason::MissingCircuitValue, {contextField},
             "the part's time is programmed by a resistor on pin '" + t.pin + "', and the circuit gave none");
    if (p->configuration >= t.configurations.size())
        fail(CtasConversionReason::InvalidCircuitValue, {contextField + ".configuration"},
             "the circuit selects configuration " + std::to_string(p->configuration) + " of " +
                 std::to_string(t.configurations.size()));
    if (!(p->resistance > 0.0))
        fail(CtasConversionReason::InvalidCircuitValue, {contextField + ".resistance"},
             "the programming resistor on pin '" + t.pin + "' must be > 0 ohm");
    const TimingProgramming::Configuration& c = t.configurations.at(p->configuration);
    return c.slope * p->resistance + c.offset;
}

std::optional<GateDriveLevels> gate_drive_levels(const json& peas) {
    const json& ctrl = controller_of(peas);
    const json* ds = datasheet_of(ctrl);
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("gateDrive")
        || !ds->at("electrical").at("gateDrive").contains("outputLevels"))
        return std::nullopt;
    const std::string olPath = kDs + "electrical.gateDrive.outputLevels";
    const json& arr = ds->at("electrical").at("gateDrive").at("outputLevels");
    // The drive rails are design values the circuit sets once the part states the relation (CTAS 404684e).
    if (const std::optional<Law> b = law_of(ctrl)) check_no_rails_in_part_law(*b);
    // The array form (CTAS fd30421): one entry per driven output. A controller's scheme drives one gate output.
    if (!arr.is_array())
        fail(CtasConversionReason::InvalidDatasheetValue, {olPath},
             "gateDrive.outputLevels must be an array of outputs (CTAS fd30421)");
    if (arr.empty())
        fail(CtasConversionReason::MissingDatasheetField, {olPath + "[0]"}, "gateDrive.outputLevels lists no output");
    // gateDrive.outputArrangement: the activeClamp main output (the scheme's gate), or an alternating
    // pair's first output (leaf port gateA; the caller wires the second from alternating_gate_drive).
    if (const json* a = output_arrangement(*ds)) {
        const std::string k = arrangement_kind(*a);
        if (k == "activeClamp") {
            const std::string m = arrangement_pin(*a, "mainOutput", kArr + ".mainOutput");
            const std::string c = arrangement_pin(*a, "clampOutput", kArr + ".clampOutput");
            const size_t mi = arrangement_entries(*ds, m, c, kArr + ".mainOutput", kArr + ".clampOutput").first;
            return parse_gate_drive_entry(*ds, arr.at(mi), mi, "", false);
        }
        const std::optional<AlternatingGateDrive> alt = alternating_gate_drive(peas);
        return alt->a;
    }
    if (arr.size() > 2)
        fail(CtasConversionReason::Unsupported, {olPath},
             "gateDrive.outputLevels lists " + std::to_string(arr.size()) + " outputs; a controller's scheme drives "
             "one gate output, and which entry it drives is not stated");
    if (arr.size() == 1) return parse_gate_drive_entry(*ds, arr.at(0), 0, "", false);
    const size_t main = output_roles(*ds, arr).main;
    return parse_gate_drive_entry(*ds, arr.at(main), main, "", true);
}

std::optional<InternalSupply> internal_supply(const json& peas) {
    const json* ds = datasheet_of(controller_of(peas));
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("biasRegulator")) return std::nullopt;
    InternalSupply s;
    s.regulator = parse_bias_regulator(*ds);
    const SupplyUvlo u = parse_supply_uvlo(*ds);
    s.uvloStart = u.start;
    s.uvloStop = u.stop;
    s.pinPorts.push_back({s.regulator.inputPin, "vin"});
    if (s.regulator.auxiliary) s.pinPorts.push_back({s.regulator.auxiliary->pin, "bias"});
    s.pinPorts.push_back({s.regulator.outputPin, "vcc"});
    for (const auto& p : s.regulator.returnPins) s.pinPorts.push_back({p, "pgnd"});
    return s;
}

namespace {
// One electrical pinThreshold block (enable / lineUvlo / disable).
std::optional<EnableInput> pin_threshold_input(const json& peas, const char* key) {
    const json* ds = datasheet_of(controller_of(peas));
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains(key)) return std::nullopt;
    const json& en = electrical_block(*ds, key);
    const std::string p = kDs + "electrical." + key + ".";
    EnableInput out;
    out.pin = listed_pin(*ds, en, p, "pin");
    out.startThreshold = printed_number(en, p, "startThreshold");
    const bool stop = en.contains("stopThreshold"), difference = en.contains("hysteresisVoltage");
    if (en.contains("hysteresisCurrent")) out.hysteresisCurrent = printed_number(en, p, "hysteresisCurrent");
    if (en.contains("standbyThreshold")) out.standbyThreshold = printed_number(en, p, "standbyThreshold");
    if (!stop && !difference && !out.hysteresisCurrent)
        fail(CtasConversionReason::MissingDatasheetField, {p + "stopThreshold", p + "hysteresisVoltage", p + "hysteresisCurrent"},
             "the record states the enable pin's rising threshold and nothing that sets its hysteresis");
    out.stopThreshold = stop ? printed_number(en, p, "stopThreshold")
                      : difference ? out.startThreshold - printed_number(en, p, "hysteresisVoltage") : out.startThreshold;
    if (!(out.stopThreshold <= out.startThreshold))
        fail(CtasConversionReason::InvalidDatasheetValue, {p + (stop ? "stopThreshold" : "hysteresisVoltage")},
             "the enable pin's falling threshold must not exceed its startThreshold");
    if (out.hysteresisCurrent && !(*out.hysteresisCurrent > 0.0))
        fail(CtasConversionReason::InvalidDatasheetValue, {p + "hysteresisCurrent"}, "enable hysteresisCurrent must be > 0");
    if (out.standbyThreshold && !(*out.standbyThreshold < out.stopThreshold))
        fail(CtasConversionReason::InvalidDatasheetValue, {p + "standbyThreshold"},
             "the enable pin's standbyThreshold must lie below its operating thresholds");
    return out;
}
} // namespace

std::optional<EnableInput> enable_input(const json& peas) { return pin_threshold_input(peas, "enable"); }
std::optional<EnableInput> line_uvlo_input(const json& peas) { return pin_threshold_input(peas, "lineUvlo"); }
std::optional<EnableInput> disable_input(const json& peas) { return pin_threshold_input(peas, "disable"); }

std::optional<ZeroCrossDetection> zero_cross_detection(const json& peas) {
    const json* ds = datasheet_of(controller_of(peas));
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("zeroCrossDetection")) return std::nullopt;
    const json& zc = electrical_block(*ds, "zeroCrossDetection");
    const std::string p = kDs + "electrical.zeroCrossDetection.";
    ZeroCrossDetection out;
    out.positivePin = listed_pin(*ds, zc, p, "positivePin");
    out.negativePin = listed_pin(*ds, zc, p, "negativePin");
    if (out.positivePin == out.negativePin)
        fail(CtasConversionReason::InvalidDatasheetValue, {p + "positivePin", p + "negativePin"},
             "zeroCrossDetection reads one pin against itself");
    out.threshold = printed_number(zc, p, "threshold");
    out.pinPorts = {{out.positivePin, "zcP"}, {out.negativePin, "zcN"}};
    return out;
}

std::optional<DisconnectSwitchGate> disconnect_switch_gate(const json& peas) {
    const json* ds = datasheet_of(controller_of(peas));
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("disconnectSwitchGate")) return std::nullopt;
    const json& g = electrical_block(*ds, "disconnectSwitchGate");
    const std::string p = kDs + "electrical.disconnectSwitchGate.";
    DisconnectSwitchGate out;
    out.gatePin = listed_pin(*ds, g, p, "gatePin");
    out.sourcePin = listed_pin(*ds, g, p, "sourcePin");
    out.supplyPin = listed_pin(*ds, g, p, "supplyPin");
    if (out.gatePin == out.sourcePin || out.gatePin == out.supplyPin || out.sourcePin == out.supplyPin)
        fail(CtasConversionReason::InvalidDatasheetValue, {p + "gatePin", p + "sourcePin", p + "supplyPin"},
             "disconnectSwitchGate names one pin in two roles");
    out.chargeCurrent = printed_number(g, p, "chargeCurrent");
    out.levelAboveSupply = printed_number(g, p, "levelAboveSupply");
    for (const auto& [key, value] : {std::pair{"chargeCurrent", out.chargeCurrent}, std::pair{"levelAboveSupply", out.levelAboveSupply}})
        if (!(value > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {p + key}, std::string("disconnectSwitchGate ") + key + " must be > 0");
    if (g.contains("gateSourceDetection")) {
        const json& d = g.at("gateSourceDetection");
        const std::string q = p + "gateSourceDetection.";
        if (!d.is_object()) fail(CtasConversionReason::InvalidDatasheetValue, {p + "gateSourceDetection"}, "gateSourceDetection must be an object");
        DisconnectSwitchGate::GateSourceDetection det;
        det.threshold = printed_number(d, q, "threshold");
        if (!(det.threshold > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {q + "threshold"}, "gateSourceDetection threshold must be > 0");
        if (d.contains("hysteresis")) {
            det.hysteresis = printed_number(d, q, "hysteresis");
            if (!(*det.hysteresis >= 0.0 && *det.hysteresis < det.threshold))
                fail(CtasConversionReason::InvalidDatasheetValue, {q + "hysteresis"},
                     "gateSourceDetection hysteresis must be >= 0 and below the threshold");
        }
        out.gateSourceDetection = det;
    }
    out.pinPorts = {{out.gatePin, "dg"}, {out.supplyPin, "dgSupply"}};
    out.unsimulated = {{out.gatePin, UnsimulatedFunction::InrushCurrentLimit},
                       {out.gatePin, UnsimulatedFunction::DisconnectCircuitBreaker},
                       {out.sourcePin, UnsimulatedFunction::DisconnectSwitchOnDetection}};
    return out;
}

std::optional<BootstrapChargePump> bootstrap_charge_pump(const json& peas) {
    const json* ds = datasheet_of(controller_of(peas));
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("bootstrapChargePump")) return std::nullopt;
    const json& b = electrical_block(*ds, "bootstrapChargePump");
    const std::string p = kDs + "electrical.bootstrapChargePump.";
    BootstrapChargePump out;
    out.bootPin = listed_pin(*ds, b, p, "bootPin");
    out.switchNodePin = listed_pin(*ds, b, p, "switchNodePin");
    if (out.bootPin == out.switchNodePin)
        fail(CtasConversionReason::InvalidDatasheetValue, {p + "bootPin", p + "switchNodePin"},
             "bootstrapChargePump names one pin as bootPin and switchNodePin");
    if (!b.contains("chargeCurrent") || !b.at("chargeCurrent").is_object())
        fail(CtasConversionReason::MissingDatasheetField, {p + "chargeCurrent"}, "the record states no " + p + "chargeCurrent");
    out.chargeCurrent = printed_number(b.at("chargeCurrent"), p + "chargeCurrent.", "current");
    if (!(out.chargeCurrent > 0.0))
        fail(CtasConversionReason::InvalidDatasheetValue, {p + "chargeCurrent.current"}, "bootstrapChargePump current must be > 0");
    if (!b.contains("regulation") || !b.at("regulation").is_array() || b.at("regulation").empty())
        fail(CtasConversionReason::MissingDatasheetField, {p + "regulation"}, "the record states no " + p + "regulation");
    for (size_t i = 0; i < b.at("regulation").size(); ++i) {
        const json& pt = b.at("regulation").at(i);
        const std::string pp = p + "regulation[" + std::to_string(i) + "].";
        if (!pt.contains("switchNodeVoltage") || !pt.at("switchNodeVoltage").is_number())
            fail(CtasConversionReason::MissingDatasheetField, {pp + "switchNodeVoltage"}, "the record states no " + pp + "switchNodeVoltage");
        const double x = pt.at("switchNodeVoltage").get<double>();
        const double y = printed_number(pt, pp, "level");
        if (!(y > 0.0)) fail(CtasConversionReason::InvalidDatasheetValue, {pp + "level"}, "bootstrapChargePump level must be > 0");
        if (!out.regulation.empty() && !(x > out.regulation.back().first))
            fail(CtasConversionReason::InvalidDatasheetValue, {pp + "switchNodeVoltage"},
                 "bootstrapChargePump regulation points must ascend strictly by switchNodeVoltage");
        out.regulation.push_back({x, y});
    }
    if (!b.contains("enabledBy") || !b.at("enabledBy").is_array() || b.at("enabledBy").empty())
        fail(CtasConversionReason::MissingDatasheetField, {p + "enabledBy"}, "the record states no " + p + "enabledBy");
    for (const auto& e : b.at("enabledBy")) {
        BootstrapChargePump::Condition c;
        if (e == "enable") {
            c = BootstrapChargePump::Condition::Enable;
            electrical_block(*ds, "enable");        // the block it names must be there
        } else if (e == "inputUvlo") {
            c = BootstrapChargePump::Condition::InputUvlo;
            parse_supply_uvlo(*ds);
        } else if (e == "gateSourceDetection") {
            c = BootstrapChargePump::Condition::GateSourceDetection;
            const std::optional<DisconnectSwitchGate> g = disconnect_switch_gate(peas);
            if (!g) fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.disconnectSwitchGate"},
                         "bootstrapChargePump.enabledBy names gateSourceDetection, and the record states no electrical.disconnectSwitchGate");
            if (!g->gateSourceDetection)
                fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.disconnectSwitchGate.gateSourceDetection"},
                     "bootstrapChargePump.enabledBy names gateSourceDetection, and the record states no "
                     "electrical.disconnectSwitchGate.gateSourceDetection");
            out.disconnectGatePin = g->gatePin;
            out.disconnectSourcePin = g->sourcePin;
            out.gateSourceDetection = g->gateSourceDetection;
        } else {
            fail(CtasConversionReason::InvalidDatasheetValue, {p + "enabledBy"}, "bootstrapChargePump.enabledBy has an unknown entry");
        }
        if (std::find(out.enabledBy.begin(), out.enabledBy.end(), c) != out.enabledBy.end())
            fail(CtasConversionReason::InvalidDatasheetValue, {p + "enabledBy"}, "bootstrapChargePump.enabledBy names a block twice");
        out.enabledBy.push_back(c);
    }
    out.pinPorts = {{out.bootPin, "bcpBoot"}, {out.switchNodePin, "bcpSw"}};
    if (out.gateSourceDetection) {
        out.pinPorts.push_back({out.disconnectGatePin, "bcpDg"});
        out.pinPorts.push_back({out.disconnectSourcePin, "bcpDs"});
    }
    return out;
}

std::vector<std::pair<std::string, UnsimulatedFunction>> unsimulated_pins(const json& peas) {
    // TI SNVS954H (LM5122), SNVSAF0B (LM25122-Q1) and the LM5121 sheet. LM5121 has no OPT; its disconnection switch pins
    // DG and DS are in the power path at every start and are not listed.
    static const std::set<std::string> withOpt{"LM5122", "LM5122-Q1", "LM5122ZA", "LM25122-Q1"}, withoutOpt{"LM5121", "LM5121-Q1"};
    const json* ds = datasheet_of(controller_of(peas));
    if (!ds || !ds->contains("part") || !ds->at("part").contains("partNumber") || !ds->at("part").at("partNumber").is_string()) return {};
    const std::string part = ds->at("part").at("partNumber").get<std::string>();
    if (withOpt.count(part)) return {{"RES", UnsimulatedFunction::OverloadRestart}, {"OPT", UnsimulatedFunction::SyncOutput}};
    if (withoutOpt.count(part)) return {{"RES", UnsimulatedFunction::OverloadRestart}};
    return {};
}

std::optional<SoftStartModel> soft_start(const json& peas) {
    const json* ds = datasheet_of(controller_of(peas));
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("softStart")) return std::nullopt;
    return parse_soft_start(*ds);
}

std::optional<SynchronousGateDrive> synchronous_gate_drive(const json& peas) {
    if (!gate_drive_levels(peas)) return std::nullopt;   // the array's own checks
    const json& ds = *datasheet_of(controller_of(peas));
    const json& gd = ds.at("electrical").at("gateDrive");
    const json& arr = gd.at("outputLevels");
    if (arr.size() != 2) return std::nullopt;
    if (output_arrangement(ds)) return std::nullopt;   // an activeClamp / alternating pair (gateDrive.outputArrangement)
    const OutputRoles r = output_roles(ds, arr);
    const DeadTimes dt = parse_dead_times(gd);
    return SynchronousGateDrive{r.side, parse_gate_drive_entry(ds, arr.at(r.synchronous), r.synchronous, "gateSync", true),
                                dt.highOffToLowOn, dt.lowOffToHighOn};
}

namespace {
// The connection holding SPICE ground ("0") of a leaf, created when absent.
json& ground_net(json& leaf) {
    for (auto& c : leaf.at("connections"))
        if (c.at("name") == "0") return c;
    leaf["connections"].push_back(json{{"name", "0"}, {"endpoints", json::array()}});
    return leaf["connections"].back();
}

// Replaces a lowered leaf's errP / errM ports by the part's internal error amplifier (ports fb / comp / ampRef).
// No component value the record does not state:
//   voltage:   EaIn   controlled current A0 (V_ref - V(fb, ampRef)) - V(a, ampRef) into the state node a,
//              EaPole capacitor C = tau = 1 / (2 pi f_p) (Q = tau V(a, ampRef)), from a to ampRef,
//              so tau dV(a)/dt = A0 (V_ref - V_fb) - V(a): V(a) = A0 (V_ref - V_fb) / (1 + s / (2 pi f_p)). The node
//              is a state variable (its current is in units of its voltage, 1 A per V, a normalisation, not a part);
//              EaOut  ideal voltage output V(comp, ampRef) = V(a, ampRef). The printed source / sink currents are not
//              applied: an ideal voltage output has no impedance to limit them through, and the record states none.
//   transconductance: EaGm ideal current source I(comp) = min(I_source, max(-I_sink, gm (V_ref - V(fb, ampRef)))) into
//              COMP; the design's own COMP network sets the voltage. At a printed output level the outward current
//              goes to zero over the solver's voltage tolerance (see below); the inward current is not limited.
// Printed output levels (errorAmplifier.outputLevels) bound V(comp) as described at the two branches. Not modelled
// (the record does not state them): the input offset and bias current, any second pole.
// CtasContext::solverVoltageTolerance, required where a lowering replaces a step by a continuous transition.
static double solver_voltage_tolerance(const CtasContext& context) {
    if (!context.solverVoltageTolerance)
        fail(CtasConversionReason::MissingSimulationSetting, {"context.solverVoltageTolerance"},
             "this lowering's transitions (current-sense comparator, amplifier output level) take their width from "
             "the solver's voltage tolerance, and the context gives none");
    if (!(*context.solverVoltageTolerance > 0.0))
        fail(CtasConversionReason::InvalidSimulationSetting, {"context.solverVoltageTolerance"},
             "the solver's voltage tolerance must be > 0, the context gives " + num(*context.solverVoltageTolerance));
    return *context.solverVoltageTolerance;
}

// softStart (electrical.softStart reference lowerOfSoftStartAndReference): the amplifier regulates to
// min(V_ref, V(ss, ampRef) + referenceOffset), or min(V_ref, V(ss, ampRef)) on a record that prints no offset (Alf ruling
// 225), read on the leaf's existing ss port.
void add_error_amplifier(json& leaf, const ErrorAmplifierModel& m, const CtasContext& context,
                         const SoftStartModel* softStart = nullptr) {
    const bool gm = m.type == ErrorAmplifierModel::Type::Transconductance;
    bool sawP = false, sawM = false;
    for (auto& p : leaf.at("ports")) {
        const std::string n = p.at("name").get<std::string>();
        if (n == "errP") { p["name"] = "comp"; sawP = true; }
        else if (n == "errM") { p["name"] = "ampRef"; sawM = true; }
    }
    if (!sawP || !sawM)
        fail(CtasConversionReason::Unsupported, {"context.internalErrorAmplifier"},
             "the lowered leaf has no error input (errP / errM) for the internal error amplifier to drive");
    leaf["ports"].push_back(port("fb"));
    const std::vector<json> refs = gm ? std::vector<json>{C("EaGm", "ref")}
                                      : std::vector<json>{C("EaIn", "ref"), C("EaPole", "2"), C("EaOut", "ref")};
    for (auto& c : leaf.at("connections"))
        for (auto& ep : c.at("endpoints")) {
            if (!ep.contains("port")) continue;
            if (ep.at("port") == "errP") { ep["port"] = "comp"; c["endpoints"].push_back(C(gm ? "EaGm" : "EaOut", "out")); break; }
            if (ep.at("port") == "errM") {
                ep["port"] = "ampRef";
                for (const auto& r : refs) c["endpoints"].push_back(r);
                break;
            }
        }
    const std::string err = softStart
        ? "(min((" + num(m.referenceVoltage) + "),v(ss,ref)" +
              (softStart->referenceOffset ? "+(" + num(*softStart->referenceOffset) + ")" : std::string()) + ")-v(fb,ref))"
        : "((" + num(m.referenceVoltage) + ")-v(fb,ref))";
    // The printed levels relative to ampRef: v(<side>Ref, ref) + level (pins hr / lr of the atom).
    const std::string hi = m.outputHigh ? "(v(hr,ref)+(" + num(m.outputHigh->level) + "))" : "";
    const std::string lo = m.outputLow ? "(v(lr,ref)+(" + num(m.outputLow->level) + "))" : "";
    const char* amp = gm ? "EaGm" : "EaIn";
    if (gm) {
        std::string i = "min(" + num(m.sourceCurrent.value()) + ",max(-" + num(m.sinkCurrent.value()) + ",(" + num(m.transconductance) + ")*" + err + "))";
        // At a printed level the source stops pushing COMP outward and drives it back inward (ABT #2730), continuous
        // in V(COMP), with w = solverVoltageTolerance:
        //   - the outward current falls linearly to zero over the last w before the level (a step from the clamp
        //     current to zero leaves a COMP node loaded past the level no DC solution);
        //   - past the level the output pulls back with the slope of that fall at full clamp current, I_limit / w
        //     (I_source above the high level, I_sink below the low level), so the level holds against the COMP network
        //     to within w per I_limit of external drive. Without this term V(COMP) past the level has a flat current
        //     law on both sides of a window w wide, and Newton's iteration jumps across the window without landing in
        //     it (the operating point fails, "trouble with node comp");
        //   - the gm law's own inward current is never limited by a level.
        if (m.outputHigh || m.outputLow) {
            const double wv = solver_voltage_tolerance(context);
            const std::string w = "(" + num(wv) + ")";
            const std::string up = m.outputHigh ? "max(0," + i + ")*min(1,max(0,(" + hi + "-v(out,ref))/" + w + "))"
                                                : "max(0," + i + ")";
            const std::string down = m.outputLow ? "min(0," + i + ")*min(1,max(0,(v(out,ref)-" + lo + ")/" + w + "))"
                                                 : "min(0," + i + ")";
            i = "(" + up + "+" + down;
            if (m.outputHigh) i += "-(" + num(m.sourceCurrent.value() / wv) + ")*max(0,v(out,ref)-" + hi + ")";
            if (m.outputLow) i += "+(" + num(m.sinkCurrent.value() / wv) + ")*max(0," + lo + "-v(out,ref))";
            i += ")";
        }
        leaf["components"].push_back(comp("EaGm", controlled_i_atom("ref", "out", i)));
        leaf["connections"].push_back(cn("fb", {P("fb"), C("EaGm", "fb")}));
    } else {
        const double tau = 1.0 / (2.0 * M_PI * m.dominantPole);
        // The current into the pole, A0 e - V(a): between the printed levels it drives the state in full, so V(a) moves
        // at 2 pi GBW e whatever the size of the error.
        std::string i = "(" + num(m.openLoopGain) + ")*" + err + "-v(a,ref)";
        // A printed level limits the STATE (ABT #3560), with w = solverVoltageTolerance: the current into the node never
        // exceeds (level - V(a)) / w outward (the node's 1 A per V normalisation over w). At the level the outward
        // current is zero, past it the state is driven back, and the inward current is not limited, so the state
        // leaves the level as soon as the error reverses. Limiting only the target A0 e (the same expression without
        // the 1 / w) leaves the state creeping at the open-loop pole's rate.
        // Unlike the gm branch, the slope at the level is 1 / w whatever the drive: A0 e is not bounded by a printed
        // current (7,000 A in this normalisation for TPS40200 at V_fb = 0), and a fall over w of such a drive is too
        // steep to hold at ngspice's default current tolerance (the run stalls there). tau w (0.5 ns) is then the time
        // constant at the level: hold it with a damped integration method (Gear, as Kirchhoff's decks state);
        // trapezoidal integration rings on it.
        if (m.outputHigh || m.outputLow) {
            const std::string w = "(" + num(solver_voltage_tolerance(context)) + ")";
            if (m.outputHigh) i = "min((" + hi + "-v(a,ref))/" + w + "," + i + ")";
            if (m.outputLow) i = "max((" + lo + "-v(a,ref))/" + w + "," + i + ")";
        }
        leaf["components"].push_back(comp("EaIn", controlled_i_atom("ref", "a", i)));
        // The dominant pole as a linear capacitor on the state node, the form amplifier macromodels use (there the
        // compensation capacitor driven by the input transconductance). With the node's 1 A per V normalisation its
        // value is tau (530 uF for TPS40200): a scaled number, not a part.
        leaf["components"].push_back(comp("EaPole", capacitor_atom(tau)));
        leaf["components"].push_back(comp("EaOut", controlled_v_atom("v(a,ref)")));
        leaf["connections"].push_back(cn("fb", {P("fb"), C("EaIn", "fb")}));
        leaf["connections"].push_back(cn("eaA", {C("EaIn", "a"), C("EaPole", "1"), C("EaOut", "a")}));
    }
    if (softStart) {
        bool wired = false;
        for (auto& c : leaf.at("connections"))
            for (const auto& ep : c.at("endpoints"))
                if (ep.contains("port") && ep.at("port") == "ss") { wired = true; break; }
        if (!wired)
            fail(CtasConversionReason::Unsupported, {"context.internalErrorAmplifier"},
                 "the soft-start reference reads the leaf's ss port, and the lowered leaf has none");
        for (auto& c : leaf.at("connections")) {
            bool here = false;
            for (const auto& ep : c.at("endpoints")) if (ep.contains("port") && ep.at("port") == "ss") here = true;
            if (here) { c["endpoints"].push_back(C(amp, "ss")); break; }
        }
    }
    if (m.outputHigh) {
        leaf["ports"].push_back(port("eaHighRef"));
        leaf["connections"].push_back(cn("eaHighRef", {P("eaHighRef"), C(amp, "hr")}));
    }
    if (m.outputLow) {
        leaf["ports"].push_back(port("eaLowRef"));
        leaf["connections"].push_back(cn("eaLowRef", {P("eaLowRef"), C(amp, "lr")}));
    }
}

// What holds the gates off until the part runs: its internal supply's lockout, its enable pin, or both.
//   supply (CtasContext::internalSupply), as the four-switch leaf has it: ports vin / vcc / pgnd (bias with an auxiliary
//          input), the regulator's current into vcc (bias_regulator_current), and the lockout latch on V(vcc, pgnd);
//   enable (CtasContext::enableInput): ports en / enRef, a latch on V(en, enRef) set above startThreshold and reset below
//          stopThreshold, and the printed hysteresis current out of en while it is set. Below standbyThreshold the part is
//          shut down: the regulator's current is 0. Not modelled: the deglitch filter on the pin and the hysteresis of
//          standbyThreshold (LM5122: 5 us, 0.1 V), for which the record has no fields.
// Net supplyOk is 1 while all of them allow it. Both 0 / 1 gate commands pass only then, so no gate follows a supply that is
// still rising. Runs after add_synchronous_output and before the gate outputs are rebuilt on the pins.
// A pin threshold that holds the gates (electrical.lineUvlo: run while above; electrical.disable, inverted: run while
// below). A latch like the enable pin's on ports <p> / <p>Ref (set above startThreshold, reset below stopThreshold), the
// hysteresis current sourced into the pin while it is above, and every logic gate port of the leaf multiplied by the
// latch (inverted: by 1 - latch). Called after add_run_permission, before the gates are rebuilt on the part's pins.
void add_pin_gate(json& leaf, const EnableInput& g, const std::string& p, bool inverted, const CtasContext& context) {
    (void)context;
    const std::string latch = "Latch" + p, ref = p + "Ref";
    std::vector<json> pin{P(p.c_str())}, pinRef{P(ref.c_str())}, gnd, u;
    leaf["components"].push_back(comp(latch.c_str(), latch_atom(g.startThreshold, -g.stopThreshold, 1.0, 0.0, "reset")));
    for (const char* k : {"setPlus", "resetMinus"}) pin.push_back(C(latch.c_str(), k));
    for (const char* k : {"setMinus", "resetPlus"}) pinRef.push_back(C(latch.c_str(), k));
    gnd.push_back(C(latch.c_str(), "outMinus"));
    u.push_back(C(latch.c_str(), "outPlus"));
    if (g.hysteresisCurrent) {
        const std::string ih = "Ihys" + p;
        leaf["components"].push_back(comp(ih.c_str(), controlled_i_atom("pr", "pn", "(" + num(*g.hysteresisCurrent) + ")*v(e,ref)")));
        pin.push_back(C(ih.c_str(), "pn"));
        pinRef.push_back(C(ih.c_str(), "pr"));
        u.push_back(C(ih.c_str(), "e"));
        gnd.push_back(C(ih.c_str(), "ref"));
    }
    leaf["ports"].push_back(port(p.c_str()));
    leaf["ports"].push_back(port(ref.c_str()));
    leaf["connections"].push_back(cn(p.c_str(), pin));
    leaf["connections"].push_back(cn(ref.c_str(), pinRef));
    bool gated = false;
    for (const std::string gp : {"gate", "gateSync", "gateClamp", "gateA", "gateB"}) {
        const std::string allow = "Allow" + p + gp;
        for (auto& c : leaf.at("connections")) {
            auto& eps = c.at("endpoints");
            const auto at = std::find(eps.begin(), eps.end(), P(gp.c_str()));
            if (at == eps.end()) continue;
            eps.erase(at);
            eps.push_back(C(allow.c_str(), "q"));
            c["name"] = gp + p + "Wanted";
            leaf["components"].push_back(comp(allow.c_str(), controlled_v_atom(inverted ? "v(q,ref)*(1-v(u,ref))" : "v(q,ref)*v(u,ref)")));
            leaf["connections"].push_back(cn(gp.c_str(), {C(allow.c_str(), "out"), P(gp.c_str())}));
            gnd.push_back(C(allow.c_str(), "ref"));
            u.push_back(C(allow.c_str(), "u"));
            gated = true;
            break;
        }
    }
    if (!gated)
        fail(CtasConversionReason::Unsupported, {inverted ? "context.disableInput" : "context.lineUvloInput"},
             "the lowered leaf has no gate output for the pin to hold off");
    leaf["connections"].push_back(cn((p + "Ok").c_str(), u));
    json& g0 = ground_net(leaf);
    for (const auto& e : gnd) g0["endpoints"].push_back(e);
}

void add_run_permission(json& leaf, const std::optional<InternalSupply>& supply, const std::optional<EnableInput>& enable,
                        const CtasContext& context) {
    const double w = solver_voltage_tolerance(context);
    std::vector<json> gnd, u;
    std::vector<json> en, enRef;
    json vccOk, enableOk;   // the latches' outputs
    if (supply) {
        const BiasRegulatorModel& m = supply->regulator;
        std::string law = bias_regulator_current(m);
        std::vector<std::string> regulators{"VinReg"};
        if (enable) {
            if (!enable->standbyThreshold)
                fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.enable.standbyThreshold"},
                     "the part's internal supply and its enable pin are both wired, and the record does not state the pin "
                     "voltage that shuts the supply down");
            law = smooth_step("(v(en,enr)-(" + num(*enable->standbyThreshold) + "))", w) + "*" + law;
        }
        std::vector<json> vin{P("vin"), C("VinReg", "src")}, vcc{P("vcc"), C("VinReg", "out")}, pgnd{P("pgnd"), C("VinReg", "g")};
        for (const char* p : {"vin", "vcc", "pgnd"}) leaf["ports"].push_back(port(p));
        if (m.auxiliary) {
            const std::string share = smooth_step("(v(bs,g)-(" + num(m.auxiliary->switchoverVoltage) + "))", w);
            leaf["components"].push_back(comp("VinReg", controlled_i_atom("src", "out", "(1-" + share + ")*" + law)));
            leaf["components"].push_back(comp("BiasReg", controlled_i_atom("src", "out", share + "*" + law)));
            leaf["ports"].push_back(port("bias"));
            leaf["connections"].push_back(cn("bias", {P("bias"), C("BiasReg", "src"), C("BiasReg", "bs"), C("VinReg", "bs")}));
            vcc.push_back(C("BiasReg", "out"));
            pgnd.push_back(C("BiasReg", "g"));
            regulators.push_back("BiasReg");
        } else {
            leaf["components"].push_back(comp("VinReg", controlled_i_atom("src", "out", law)));
        }
        if (enable)
            for (const std::string& reg : regulators) { en.push_back(C(reg.c_str(), "en")); enRef.push_back(C(reg.c_str(), "enr")); }
        leaf["components"].push_back(comp("Uvlo", latch_atom(supply->uvloStart, -supply->uvloStop, 1.0, 0.0, "reset")));
        for (const char* k : {"setPlus", "resetMinus"}) vcc.push_back(C("Uvlo", k));
        for (const char* k : {"setMinus", "resetPlus"}) pgnd.push_back(C("Uvlo", k));
        gnd.push_back(C("Uvlo", "outMinus"));
        vccOk = C("Uvlo", "outPlus");
        leaf["connections"].push_back(cn("vin", vin));
        leaf["connections"].push_back(cn("vcc", vcc));
        leaf["connections"].push_back(cn("pgnd", pgnd));
    }
    std::vector<json> enabled;   // what else reads the enable latch
    if (enable) {
        leaf["components"].push_back(comp("Enable", latch_atom(enable->startThreshold, -enable->stopThreshold, 1.0, 0.0, "reset")));
        for (const char* k : {"setPlus", "resetMinus"}) en.push_back(C("Enable", k));
        for (const char* k : {"setMinus", "resetPlus"}) enRef.push_back(C("Enable", k));
        gnd.push_back(C("Enable", "outMinus"));
        enableOk = C("Enable", "outPlus");
        if (enable->hysteresisCurrent) {
            leaf["components"].push_back(comp("Ihys", controlled_i_atom("enr", "en", "(" + num(*enable->hysteresisCurrent) + ")*v(e,ref)")));
            en.push_back(C("Ihys", "en"));
            enRef.push_back(C("Ihys", "enr"));
            enabled.push_back(C("Ihys", "e"));
            gnd.push_back(C("Ihys", "ref"));
        }
        en.push_back(P("en"));
        enRef.push_back(P("enRef"));
        for (const char* p : {"en", "enRef"}) leaf["ports"].push_back(port(p));
        leaf["connections"].push_back(cn("en", en));
        leaf["connections"].push_back(cn("enRef", enRef));
    }
    if (supply && enable) {
        leaf["components"].push_back(comp("RunOk", controlled_v_atom("v(a,ref)*v(b,ref)")));
        leaf["connections"].push_back(cn("vccOk", {vccOk, C("RunOk", "a")}));
        enabled.push_back(enableOk);
        enabled.push_back(C("RunOk", "b"));
        leaf["connections"].push_back(cn("enableOk", enabled));
        gnd.push_back(C("RunOk", "ref"));
        u.push_back(C("RunOk", "out"));
    } else {
        u.push_back(supply ? vccOk : enableOk);
        for (const auto& e : enabled) u.push_back(e);
    }
    bool gated = false;
    for (const std::string gp : {"gate", "gateSync", "gateClamp", "gateA", "gateB"}) {
        const std::string allow = "Allow" + gp;
        for (auto& c : leaf.at("connections")) {
            auto& eps = c.at("endpoints");
            const auto at = std::find(eps.begin(), eps.end(), P(gp.c_str()));
            if (at == eps.end()) continue;
            eps.erase(at);
            eps.push_back(C(allow.c_str(), "q"));
            c["name"] = gp + "Wanted";
            leaf["components"].push_back(comp(allow.c_str(), controlled_v_atom("v(q,ref)*v(u,ref)")));
            leaf["connections"].push_back(cn(gp.c_str(), {C(allow.c_str(), "out"), P(gp.c_str())}));
            gnd.push_back(C(allow.c_str(), "ref"));
            u.push_back(C(allow.c_str(), "u"));
            gated = true;
            break;
        }
    }
    if (!gated)
        fail(CtasConversionReason::Unsupported, {supply ? "context.internalSupply" : "context.enableInput"},
             "the lowered leaf has no single gate output for the supply's lockout or the enable pin to hold off");
    leaf["connections"].push_back(cn("supplyOk", u));
    json& g0 = ground_net(leaf);
    for (const auto& e : gnd) g0["endpoints"].push_back(e);
}

// The soft-start pin (CtasContext::softStart): port ss, charged from the controller's ground (errM) as in the four-switch
// leaf. With an internal supply or an enable pin the current flows only once they allow the part to run (LM5122 SNVS954H p.19).
// add_error_amplifier then regulates to min(V_ref, V(ss) + referenceOffset). With diodeEmulationBelow the component
// SsEmulation drives the net forcedEmulation that add_synchronous_output reads: 1 while V(ss) is below that level.
// charges false: a part whose amplifier is switched off (CtasContext::errorAmplifierDisabled) has no charging current; the pin
// draws nothing, another part sharing it charges the capacitor, and only SsEmulation reads it. m then has that level.
void add_soft_start(json& leaf, const SoftStartModel& m, bool charges, bool afterSupply, const CtasContext& context) {
    afterSupply = afterSupply && charges;
    if (charges) {
        std::string i = soft_start_current(m);
        if (afterSupply) i = "v(u,ref)*(" + i + ")";
        leaf["components"].push_back(comp("Iss", controlled_i_atom("a", "s", i)));
    }
    bool grounded = false;
    for (auto& c : leaf.at("connections")) {
        auto& eps = c.at("endpoints");
        if (std::find(eps.begin(), eps.end(), P("errM")) != eps.end()) {
            if (charges) eps.push_back(C("Iss", "a"));
            if (m.diodeEmulationBelow) eps.push_back(C("SsEmulation", "a"));
            grounded = true;
        }
        if (m.diodeEmulationBelow && c.at("name") == "forcedEmulation") eps.push_back(C("SsEmulation", "out"));
        if (afterSupply && c.at("name") == "supplyOk") eps.push_back(C("Iss", "u"));
    }
    if (!grounded)
        fail(CtasConversionReason::Unsupported, {"context.softStart"}, "the lowered leaf has no error input for the soft start to limit");
    leaf["ports"].push_back(port("ss"));
    leaf["connections"].push_back(cn("ss", charges ? std::vector<json>{P("ss"), C("Iss", "s")} : std::vector<json>{P("ss")}));
    if (charges && m.chargeResistance) {
        leaf["ports"].push_back(port("ssSrc"));
        leaf["connections"].push_back(cn("ssSrc", {P("ssSrc"), C("Iss", "src")}));
    }
    if (afterSupply) ground_net(leaf)["endpoints"].push_back(C("Iss", "ref"));
    if (m.diodeEmulationBelow) {
        leaf["components"].push_back(comp("SsEmulation", controlled_v_atom(
            smooth_step("((" + num(*m.diodeEmulationBelow) + ")-v(s,a))", solver_voltage_tolerance(context)))));
        leaf["connections"].back()["endpoints"].push_back(C("SsEmulation", "s"));
        ground_net(leaf)["endpoints"].push_back(C("SsEmulation", "ref"));
    }
}

// The gate of the disconnect switch (CtasContext::disconnectSwitchGate): ports dg / dgSupply, a current from the controller's
// ground (errM) into dg with the law of the soft-start pin (charging_current), up to V(dgSupply) + levelAboveSupply. With an
// internal supply or an enable pin that level is multiplied by supplyOk, so the pin is held at ground while the part does not
// run. The sheets print no pull-down (LM5121 SNVS963C p.13: "disconnection switch disabled"): the hold is the slope of the law
// above its level, chargeCurrent / kChargeBand. Runs before add_error_amplifier, which takes the errM port away.
void add_disconnect_switch_gate(json& leaf, const DisconnectSwitchGate& g, bool afterSupply) {
    std::string level = "v(sup,a)+(" + num(g.levelAboveSupply) + ")";
    if (afterSupply) level = "v(u,ref)*(" + level + ")";
    leaf["components"].push_back(comp("DgCharge", controlled_i_atom("a", "s", charging_current(g.chargeCurrent, level))));
    bool grounded = false;
    for (auto& c : leaf.at("connections")) {
        auto& eps = c.at("endpoints");
        if (std::find(eps.begin(), eps.end(), P("errM")) != eps.end()) { eps.push_back(C("DgCharge", "a")); grounded = true; }
        if (afterSupply && c.at("name") == "supplyOk") eps.push_back(C("DgCharge", "u"));
    }
    if (!grounded)
        fail(CtasConversionReason::Unsupported, {"context.disconnectSwitchGate"},
             "the lowered leaf has no controller ground for the disconnect switch's gate to be driven against");
    for (const char* p : {"dg", "dgSupply"}) leaf["ports"].push_back(port(p));
    leaf["connections"].push_back(cn("dg", {P("dg"), C("DgCharge", "s")}));
    leaf["connections"].push_back(cn("dgSupply", {P("dgSupply"), C("DgCharge", "sup")}));
    if (afterSupply) ground_net(leaf)["endpoints"].push_back(C("DgCharge", "ref"));
}

// The bootstrap charge pump (CtasContext::bootstrapChargePump, ruling 175 draft): ports bcpBoot / bcpSw, a current from the
// leaf's ground into bcpBoot
//   I = chargeCurrent * G * min(1, max(0, (L(V(bcpSw)) - V(bcpBoot, bcpSw)) / kChargeBand))
// L: the printed level, linear between the regulation points and flat outside them (a continuous expression of V(bcpSw));
// G: the product of the run-permission latches enabledBy names (add_run_permission's nets: vccOk / enableOk when the leaf
// models both, else supplyOk, which is then the one modelled). The current falls continuously to 0 over the last 10 mV below the
// level and is 0 above it: the pump never sinks. A condition whose latch the leaf does not model is refused, never dropped.
// gateSourceDetection (ruling 180 draft) has its own latch BcpVgs on ports bcpDg / bcpDs (the disconnect switch's gate and
// source pins): set while V(bcpDg, bcpDs) rises above the printed threshold, reset below threshold - hysteresis; net bcpVgsOk.
// A record without the printed hysteresis is refused (MissingDatasheetField): the latch needs the falling level.
// Runs after add_run_permission.
void add_bootstrap_charge_pump(json& leaf, const BootstrapChargePump& pump, bool hasSupply, bool hasEnable) {
    std::vector<std::string> gateNets;
    for (const auto c : pump.enabledBy) {
        if (c == BootstrapChargePump::Condition::GateSourceDetection) {
            const auto& det = *pump.gateSourceDetection;
            if (!det.hysteresis)
                fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.disconnectSwitchGate.gateSourceDetection.hysteresis"},
                     "the bootstrap charge pump waits for the disconnect switch's gate-source detection, and the record states "
                     "no hysteresis for the level at which that detection clears");
            const double fall = det.threshold - *det.hysteresis;
            leaf["components"].push_back(comp("BcpVgs", latch_atom(det.threshold, -fall, 1.0, 0.0, "reset")));
            for (const char* q : {"bcpDg", "bcpDs"}) leaf["ports"].push_back(port(q));
            leaf["connections"].push_back(cn("bcpDg", {P("bcpDg"), C("BcpVgs", "setPlus"), C("BcpVgs", "resetMinus")}));
            leaf["connections"].push_back(cn("bcpDs", {P("bcpDs"), C("BcpVgs", "setMinus"), C("BcpVgs", "resetPlus")}));
            leaf["connections"].push_back(cn("bcpVgsOk", {C("BcpVgs", "outPlus")}));
            ground_net(leaf)["endpoints"].push_back(C("BcpVgs", "outMinus"));
            gateNets.push_back("bcpVgsOk");
            continue;
        }
        const bool uvlo = c == BootstrapChargePump::Condition::InputUvlo;
        if (uvlo && !hasSupply)
            fail(CtasConversionReason::Unsupported, {"context.internalSupply", kDs + "electrical.bootstrapChargePump.enabledBy"},
                 "the bootstrap charge pump runs only above the supply lockout, which the leaf does not model");
        if (!uvlo && !hasEnable)
            fail(CtasConversionReason::Unsupported, {"context.enableInput", kDs + "electrical.bootstrapChargePump.enabledBy"},
                 "the bootstrap charge pump runs only while the enable pin allows it, which the leaf does not model");
        gateNets.push_back(hasSupply && hasEnable ? (uvlo ? "vccOk" : "enableOk") : "supplyOk");
    }
    const std::string x = "v(sw,ref)";
    std::string level = "(" + num(pump.regulation.front().second) + ")";
    for (size_t i = 0; i + 1 < pump.regulation.size(); ++i) {
        const auto [x0, y0] = pump.regulation[i];
        const auto [x1, y1] = pump.regulation[i + 1];
        level += "+(" + num((y1 - y0) / (x1 - x0)) + ")*(min(max(" + x + ",(" + num(x0) + ")),(" + num(x1) + "))-(" + num(x0) + "))";
    }
    std::string gate;
    for (size_t i = 0; i < gateNets.size(); ++i) gate += (i ? "*v(u" : "v(u") + std::to_string(i) + ",ref)";
    const std::string law = "(" + num(pump.chargeCurrent) + ")*" + gate + "*min(1,max(0,((" + level + ")-v(b,sw))/(" +
                            num(kChargeBand) + ")))";
    leaf["components"].push_back(comp("BcpCharge", controlled_i_atom("ref", "b", law)));
    std::vector<bool> found(gateNets.size(), false);
    for (auto& c : leaf.at("connections"))
        for (size_t i = 0; i < gateNets.size(); ++i)
            if (c.at("name") == gateNets[i]) {
                c.at("endpoints").push_back(C("BcpCharge", ("u" + std::to_string(i)).c_str()));
                found[i] = true;
            }
    for (size_t i = 0; i < gateNets.size(); ++i)
        if (!found[i])
            fail(CtasConversionReason::Unsupported, {"context.bootstrapChargePump"},
                 "the lowered leaf has no net " + gateNets[i] + " for the bootstrap charge pump to follow");
    for (const char* p : {"bcpBoot", "bcpSw"}) leaf["ports"].push_back(port(p));
    leaf["connections"].push_back(cn("bcpBoot", {P("bcpBoot"), C("BcpCharge", "b")}));
    leaf["connections"].push_back(cn("bcpSw", {P("bcpSw"), C("BcpCharge", "sw")}));
    ground_net(leaf)["endpoints"].push_back(C("BcpCharge", "ref"));
}

// The gate output of a leaf lowered on 0 / 1 logic is rebuilt on the part's pin voltages (gate_drive_levels): the
// scheme's gate net is renamed gateLogic (node q of the driver) and the gate port is driven between
//   hi / lo:  railToRail v(hi) / v(lo); belowSupply v(sup) / v(sup) - swing; regulated v(rp) + level / v(rp);
//             regulatedCappedBySupply v(rp) + min(v(sup) - v(rp), level) / v(rp)            (all against leaf ground)
// with xh = v(q) for onLevel high, 1 - v(q) for onLevel low (xh = 1 selects hi). The output form:
//   single, no resistance printed: an ideal level source, V(gate) = lo + (hi - lo) xh;
//   single with both resistances:  a current source into the gate I = xh (hi - V(gate)) / R_up + (1 - xh)(lo - V(gate))
//                                  / R_down: exactly a pull-up to hi or a pull-down to lo, open on the other side;
//                                  here xh is not v(q) itself but v(q) through the current-sense comparator's smooth
//                                  step (smooth_step, width w = CtasContext::solverVoltageTolerance) centred on the
//                                  0 / 1 logic midpoint, so one side is fully on and R_up / R_down act as the output
//                                  resistances. With xh = v(q) an analog q between the logic levels made the output a
//                                  divider of the two resistances (ABT #2730: LM3478 16 / 4.5 ohm held Q1 on its
//                                  threshold with q ~ 0.65, above the latch's own 0.5 hold threshold);
//   split: the same two terms on two pins, the source pin (port gate) pulling up and the sink pin (port gateSink)
//          pulling down; each pin carries no current while the other is active.
// No resistance is substituted where none is printed, and no off-resistance is added.
void rebuild_gate_port(json& leaf, const GateDriveLevels& g, const CtasContext& context, const std::string& gp,
                       const std::string& prefix);
void apply_drive_levels(json& leaf, const GateDriveLevels& g, const CtasContext& context) {
    static const std::vector<std::string> gatePorts{"gate", "gateA", "gateB", "gA", "gB", "gE", "gF", "gG", "gH"};
    std::vector<std::string> present;
    for (const auto& p : leaf.at("ports"))
        if (std::find(gatePorts.begin(), gatePorts.end(), p.at("name").get<std::string>()) != gatePorts.end())
            present.push_back(p.at("name").get<std::string>());
    const std::string olPath = kDs + "electrical.gateDrive.outputLevels";
    if (present.empty())
        fail(CtasConversionReason::Unsupported, {olPath},
             "the lowered leaf has no gate output for gateDrive.outputLevels to drive");
    if (present.size() != 1 || present.front() != "gate")
        fail(CtasConversionReason::Unsupported, {olPath},
             "the lowered leaf drives " + std::to_string(present.size()) + " gate outputs ('" + present.front() +
                 "', ...); gateDrive.outputLevels states one output pin, so which output it is cannot be told");
    rebuild_gate_port(leaf, g, context, "gate", "");
}

// electrical.modePin is a logic pin (levels named by logicLevel) or a resistor-strapped one (levels from a voltage).
bool is_logic_mode_pin(const json& modePin) {
    if (!modePin.contains("levels") || !modePin.at("levels").is_array()) return false;
    for (const auto& l : modePin.at("levels"))
        if (l.contains("logicLevel")) return true;
    return false;
}

// The level object of a logic electrical.modePin the circuit selects (ruling 216): context.modePinLevel, an open pin read as
// modePin.openLevel. *index is set to its position in levels[]. MissingCircuitValue 'context.modePinLevel' when the
// context gives no level; MissingDatasheetField for an open pin on a sheet that prints no openLevel, or a level the record
// does not list; Unsupported for a strapped pin.
const json& selected_mode_pin_level(const json& el, const CtasContext& ctx, size_t* index) {
    const std::string mp = kDs + "electrical.modePin";
    const json& pin = el.at("modePin");
    if (!is_logic_mode_pin(pin))
        fail(CtasConversionReason::Unsupported, {mp}, "a strapped mode pin has no logic level to select");
    if (!ctx.modePinLevel)
        fail(CtasConversionReason::MissingCircuitValue, {"context.modePinLevel"},
             "the part's mode pin '" + pin.value("pin", std::string()) + "' selects a level, and the circuit gave none");
    std::string level;
    switch (*ctx.modePinLevel) {
    case CtasContext::ModePinLevel::Low: level = "low"; break;
    case CtasContext::ModePinLevel::High: level = "high"; break;
    case CtasContext::ModePinLevel::Open:
        if (!pin.contains("openLevel") || !pin.at("openLevel").is_string())
            fail(CtasConversionReason::MissingDatasheetField, {mp + ".openLevel"},
                 "the circuit leaves the mode pin open, and the record does not print the level an open pin reads as");
        level = pin.at("openLevel").get<std::string>();
        if (level != "low" && level != "high")
            fail(CtasConversionReason::InvalidDatasheetValue, {mp + ".openLevel"}, "modePin.openLevel is not low / high");
        break;
    }
    for (size_t i = 0; i < pin.at("levels").size(); ++i)
        if (pin.at("levels").at(i).value("logicLevel", json()) == level) { *index = i; return pin.at("levels").at(i); }
    fail(CtasConversionReason::MissingDatasheetField, {mp + ".levels[logicLevel=" + level + "]"},
         "electrical.modePin lists no level '" + level + "'");
}

// The light-load mode the circuit selects on a logic mode pin: context.lightLoadMode, or the lightLoad of the level
// context.modePinLevel selects; both given must agree (InvalidCircuitValue). Neither: MissingCircuitValue
// 'context.lightLoadMode'.
CtasContext::LightLoadMode selected_light_load(const json& el, const CtasContext& ctx) {
    std::optional<CtasContext::LightLoadMode> fromLevel;
    if (ctx.modePinLevel) {
        size_t i = 0;
        const json& lv = selected_mode_pin_level(el, ctx, &i);
        const std::string lp = kDs + "electrical.modePin.levels[" + std::to_string(i) + "].lightLoad";
        const std::string ll = lv.contains("lightLoad") && lv.at("lightLoad").is_string() ? lv.at("lightLoad").get<std::string>() : "";
        if (ll == "forcedPwm") fromLevel = CtasContext::LightLoadMode::ForcedPwm;
        else if (ll == "autoLightLoad") fromLevel = CtasContext::LightLoadMode::AutoLightLoad;
        else if (ll.empty()) fail(CtasConversionReason::MissingDatasheetField, {lp}, "the selected mode-pin level states no lightLoad");
        else fail(CtasConversionReason::Unsupported, {lp}, "unknown lightLoad '" + ll + "'");
    }
    if (ctx.lightLoadMode && fromLevel && *ctx.lightLoadMode != *fromLevel)
        fail(CtasConversionReason::InvalidCircuitValue, {"context.lightLoadMode", "context.modePinLevel"},
             "the context's light-load mode and the light-load mode of its mode-pin level disagree");
    if (ctx.lightLoadMode) return *ctx.lightLoadMode;
    if (fromLevel) return *fromLevel;
    fail(CtasConversionReason::MissingCircuitValue, {"context.lightLoadMode"},
         "the part selects its light-load mode on electrical.modePin.pin, and the context gives no level");
}

// The light-load mode the part's mode pin (or its record) gives the synchronous rectifier: complementary gates (nullopt), or
// diode emulation, which turns it off at the printed threshold (electrical.zeroCrossDetection). Anything else is refused.
std::optional<ZeroCrossDetection> selected_emulation(const json& peas, const CtasContext& context) {
    const json& el = datasheet_of(controller_of(peas))->at("electrical");
    const std::string ep = kDs + "electrical.";
    if (el.contains("modePin")) {
        if (!is_logic_mode_pin(el.at("modePin")))
            fail(CtasConversionReason::Unsupported, {ep + "modePin"},
                 "a strapped mode pin is lowered for a fourSwitchBuckBoost part only");
        if (selected_light_load(el, context) == CtasContext::LightLoadMode::ForcedPwm) return std::nullopt;
        const std::optional<ZeroCrossDetection> zc = zero_cross_detection(peas);
        if (!zc)
            fail(CtasConversionReason::MissingDatasheetField, {ep + "zeroCrossDetection"},
                 "the circuit selects diode emulation, and the record states no threshold that turns the synchronous "
                 "rectifier off");
        return zc;
    }
    if (!el.contains("lightLoadMode"))
        fail(CtasConversionReason::MissingDatasheetField, {ep + "modePin", ep + "lightLoadMode"},
             "the part drives a synchronous rectifier, and the record states neither a mode pin nor lightLoadMode 'none'");
    if (el.at("lightLoadMode") != "none")
        fail(CtasConversionReason::Unsupported, {ep + "lightLoadMode"},
             "the synchronous rectifier's light-load mode is not lowered (only continuous conduction)");
    return std::nullopt;
}

// How the leaf runs the synchronous rectifier: complementary to the main switch, in diode emulation because the mode pin
// selects it, in diode emulation while the soft start forces it, or both.
struct RectifierMode {
    std::optional<ZeroCrossDetection> zeroCross;   // the turn-off comparator; absent: complementary gates throughout
    bool selected = false;                         // the mode pin selects diode emulation
    bool forcedInSoftStart = false;                // softStart.diodeEmulationBelow, in a leaf that models the soft-start pin
};
RectifierMode rectifier_mode(const json& peas, const CtasContext& context) {
    RectifierMode m;
    m.zeroCross = selected_emulation(peas, context);
    m.selected = m.zeroCross.has_value();
    if (!context.softStart) return m;   // no soft-start phase in this leaf
    const std::optional<SoftStartModel> ss = soft_start(peas);
    if (!ss || !ss->diodeEmulationBelow) return m;
    m.forcedInSoftStart = true;
    if (!m.zeroCross) m.zeroCross = zero_cross_detection(peas);
    if (!m.zeroCross)
        fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.zeroCrossDetection"},
             "the part forces diode emulation during soft start, and the record states no threshold that turns the "
             "synchronous rectifier off");
    return m;
}

// A scheme's one 0 / 1 gate command q becomes two complementary commands with dead time: port gate (the main switch) and
// port gateSync (the synchronous rectifier), each still 0 / 1 logic for rebuild_gate_port. Per output, with
// c = smooth_step(q - 0.5) for the main switch and 1 - that for the rectifier, and t its printed turn-on delay (the dead
// time of the edge that ends with it on):
//   On     current into the state node x (1 F, so dx/dt is the current): c (2 - x) ln(2) / t - (1 - c) x / tau. From 0,
//          x = 2 (1 - 2^(-time / t)) = 1 exactly t after the command, and settles at 2; linear in x on both sides, so a
//          command that is already high at t = 0 has a DC solution (a constant-current ramp has none: singular matrix);
//          tau = t_other / ln(2 / w) empties it from 2 to w (the solver's voltage tolerance) within the OTHER output's
//          turn-on delay, i.e. before that output can have turned on;
//   Latch  reset-dominant: set by x > 1, reset as soon as the command is low.
// Both outputs leave through the same latch (the same 1 ns state), so the dead time between the 50 % points of the two
// commands is t. The gate is never the product q (1 - blank): a blanking one-shot starts after its trigger edge, and the
// product is non-zero until it has.
// The delay is counted from the other output's COMMAND. The parts wait for the other gate's VOLTAGE to fall first
// (adaptive dead time), and the sheets print no threshold for that: with a slow gate the real dead time is longer.
// In diode emulation (zc) the rectifier's output also passes through the latch Zero, so it stays off for the rest of the
// cycle: set when V(zcP, zcN) <= threshold while the rectifier is on (ZeroSet: not in the dead time, when a switch-node
// sense still reads the main switch), reset while the main switch is commanded on.
// While the soft start forces diode emulation (net forcedEmulation = 1, driven by add_soft_start) the same latch also holds
// the printed turn-on condition (LM5122 SNVS954H p.22: the rectifier turns on only if the threshold was reached during the
// main switch's on-time), so a rectifier without current never turns on:
//   set    also by V(zcP, zcN) <= threshold at any time, not only while the rectifier is on;
//   reset  (ZeroReset) only while the main switch is commanded on AND V(zcP, zcN) is above the threshold.
// The pins must then read the inductor's current in the main switch's on-time too, as CSP / CSN do. The record has one
// threshold, so the 1 mV between the sheet's rising 7 mV and falling 6 mV is not modelled. Once the soft-start pin passes its
// level nothing sets the latch any more (forced PWM), and the next main-switch command resets it, so a rectifier that is
// off stays off until that pulse, the one the sheet ends the forced mode with.
// Not modelled, the record having no fields for them: the one-shot main-switch pulse at the end of a soft start without
// pulses (LM5122, 350 ns), and the skip-cycle comparator on COMP some parts pair with diode emulation (LM5122 MODE).
// The same construction serves an active clamp (gateDrive.outputArrangement activeClamp): its clamp switch
// is the second output, port gateClamp, with the record's two delays and no diode emulation (mode = nullptr).
void add_complementary_output(json& leaf, double tMain, double tSync, const std::string& secondPort,
                              const RectifierMode* modeOrNull, const CtasContext& context) {
    static const RectifierMode kNoEmulation{};
    const RectifierMode& mode = modeOrNull ? *modeOrNull : kNoEmulation;
    const std::optional<ZeroCrossDetection>& zc = mode.zeroCross;
    const double w = solver_voltage_tolerance(context);
    if (!(w < 2.0))
        fail(CtasConversionReason::InvalidSimulationSetting, {"context.solverVoltageTolerance"},
             "the dead-time state empties from 2 V to the solver's voltage tolerance, which must be < 2 V, is " + num(w));
    json* command = nullptr;
    for (auto& c : leaf.at("connections")) {
        auto& eps = c.at("endpoints");
        for (auto it = eps.begin(); it != eps.end(); ++it)
            if (it->contains("port") && it->at("port") == "gate") { eps.erase(it); command = &c; break; }
        if (command) break;
    }
    if (!command)
        fail(CtasConversionReason::Unsupported, {kDs + "electrical.gateDrive.outputLevels"},
             "the lowered leaf has no single gate output to derive a synchronous rectifier's from");
    (*command)["name"] = "gateCmd";
    const std::string q = smooth_step("(v(q,ref)-0.5)", w);
    struct Side { std::string port; double delay, other; bool main; };
    std::vector<json> gnd, taps, nets;
    for (const Side& o : {Side{"gate", tMain, tSync, true}, Side{secondPort, tSync, tMain, false}}) {
        const std::string on = "On" + o.port, state = "Delay" + o.port, latch = "Latch" + o.port;
        const std::string c = o.main ? q : "(1-" + q + ")", notC = o.main ? "(1-" + q + ")" : q;
        const double tau = o.other / std::log(2.0 / w);
        leaf["components"].push_back(comp(on.c_str(), controlled_i_atom("ref", "x",
            c + "*(2-v(x,ref))/(" + num(o.delay / std::log(2.0)) + ")-" + notC + "*v(x,ref)/(" + num(tau) + ")")));
        leaf["components"].push_back(comp(state.c_str(), capacitor_atom(1.0)));
        // Reset while the command is low: V(0, q) > -0.5 (main), V(q, 0) > 0.5 (synchronous).
        leaf["components"].push_back(comp(latch.c_str(), latch_atom(1.0, o.main ? -0.5 : 0.5, 1.0, 0.0, "reset")));
        taps.push_back(C(on.c_str(), "q"));
        taps.push_back(C(latch.c_str(), o.main ? "resetMinus" : "resetPlus"));
        for (const json& e : {C(on.c_str(), "ref"), C(state.c_str(), "2"), C(latch.c_str(), "setMinus"),
                              C(latch.c_str(), o.main ? "resetPlus" : "resetMinus"), C(latch.c_str(), "outMinus")})
            gnd.push_back(e);
        nets.push_back(cn((o.port + "Delay").c_str(), {C(on.c_str(), "x"), C(state.c_str(), "1"), C(latch.c_str(), "setPlus")}));
        if (o.main || !zc) {
            nets.push_back(cn(o.port.c_str(), {C(latch.c_str(), "outPlus"), P(o.port.c_str())}));
            continue;
        }
        // When reading the threshold sets the latch: while the rectifier is on (selected), while forced, or either.
        const std::string reads = !mode.forcedInSoftStart ? "v(on,ref)" : mode.selected ? "max(v(on,ref),v(f,ref))" : "v(f,ref)";
        leaf["components"].push_back(comp("ZeroSet", controlled_v_atom(reads + "*" +
            smooth_step("((" + num(zc->threshold) + ")-v(zp,zn))", w))));
        leaf["components"].push_back(comp("Zero", latch_atom(0.5, 0.5, 1.0, 0.0, "reset")));
        leaf["components"].push_back(comp("ZeroOff", controlled_v_atom("v(on,ref)*(1-v(z,ref))")));
        std::vector<json> onNet{C(latch.c_str(), "outPlus"), C("ZeroOff", "on")};
        if (!mode.forcedInSoftStart || mode.selected) onNet.insert(onNet.begin() + 1, C("ZeroSet", "on"));
        if (mode.forcedInSoftStart) {
            leaf["components"].push_back(comp("ZeroReset", controlled_v_atom("v(q,ref)*max(1-v(f,ref)," +
                smooth_step("(v(zp,zn)-(" + num(zc->threshold) + "))", w) + ")")));
            taps.push_back(C("ZeroReset", "q"));
            gnd.push_back(C("ZeroReset", "ref"));
            nets.push_back(cn("zeroReset", {C("ZeroReset", "out"), C("Zero", "resetPlus")}));
            nets.push_back(cn("forcedEmulation", {C("ZeroSet", "f"), C("ZeroReset", "f")}));
        } else {
            taps.push_back(C("Zero", "resetPlus"));
        }
        for (const json& e : {C("ZeroSet", "ref"), C("Zero", "setMinus"), C("Zero", "resetMinus"), C("Zero", "outMinus"), C("ZeroOff", "ref")})
            gnd.push_back(e);
        nets.push_back(cn("gateSyncOn", onNet));
        nets.push_back(cn("zeroSet", {C("ZeroSet", "out"), C("Zero", "setPlus")}));
        nets.push_back(cn("zeroCrossed", {C("Zero", "outPlus"), C("ZeroOff", "z")}));
        nets.push_back(cn(o.port.c_str(), {C("ZeroOff", "out"), P(o.port.c_str())}));
        for (const auto& [k, pin] : std::vector<std::pair<const char*, const char*>>{{"zcP", "zp"}, {"zcN", "zn"}}) {
            leaf["ports"].push_back(port(k));
            nets.push_back(cn(k, {P(k), C("ZeroSet", pin)}));
            if (mode.forcedInSoftStart) nets.back()["endpoints"].push_back(C("ZeroReset", pin));
        }
    }
    for (const auto& t : taps) (*command)["endpoints"].push_back(t);   // before connections grows: command points into it
    for (auto& n : nets) leaf["connections"].push_back(n);
    leaf["ports"].push_back(port(secondPort.c_str()));
    json& g0 = ground_net(leaf);
    for (const auto& e : gnd) g0["endpoints"].push_back(e);
}

void add_synchronous_output(json& leaf, const SynchronousGateDrive& s, const RectifierMode& mode, const CtasContext& context) {
    const bool mainHigh = s.mainSwitch == SynchronousGateDrive::MainSwitch::HighSide;
    add_complementary_output(leaf, mainHigh ? s.lowOffToHighOn : s.highOffToLowOn,
                             mainHigh ? s.highOffToLowOn : s.lowOffToHighOn, "gateSync", &mode, context);
}

// An active clamp's two delays and the relation of its output (gateDrive.outputArrangement activeClamp): the fixed values, or
// the programmed law at the circuit's resistor (CtasContext::clampDelayProgramming), the same time on both edges.
struct ClampTiming { double mainOffToClampOn, clampOffToMainOn; TimingProgramming::Configuration::Relation relation; };
ClampTiming clamp_timing(const ActiveClampGateDrive& a, const CtasContext& context) {
    if (!a.delayProgramming) return {*a.mainOffToClampOn, *a.clampOffToMainOn, *a.fixedRelation};
    const double t = programmed_time(*a.delayProgramming, context.clampDelayProgramming, "context.clampDelayProgramming");
    return {t, t, *a.delayProgramming->configurations.at(context.clampDelayProgramming->configuration).relation};
}

// An alternating pair's forced off time: fixed, the oscillator's off time, or the programmed law at the circuit's resistor.
double forced_off_time(const json& peas, const AlternatingGateDrive& a, const CtasContext& context) {
    if (a.oscillatorOffTime) return on_off_times(peas, *on_off_time_oscillator(peas), context).offTime;
    if (!a.forcedOffProgramming) return *a.forcedOffTime;
    return programmed_time(*a.forcedOffProgramming, context.forcedOffProgramming, "context.forcedOffProgramming");
}

// Alternating outputs (gateDrive.outputArrangement alternating): the scheme's one gate command q (0 / 1 logic, at most
// dutyLimit of each clock period, the forced off time closing every period) is steered to port gateA in odd and gateB in
// even clock cycles: gateA = q s, gateB = q (1 - s), s a TDAS square at f / 2, duty 0.5 (logic 0 / 1), whose edges fall
// in the middle of the forced off window, (1 + dutyLimit) / 2 of a clock period after the cycle starts, where q is 0
// (the square's edge takes 1/1000 of its period, well inside the window). The first cycle goes to gateB, the next to
// gateA, alternating from the first pulse. The steering follows the clock, not the pulses: a skipped pulse still passes
// the turn to the other output, as the part's flip-flop toggled by its clock does (LM25037 SNVS681 p.9 block diagram).
void add_alternating_outputs(json& leaf, double fClock, double dutyLimit) {
    json* command = nullptr;
    for (auto& c : leaf.at("connections")) {
        auto& eps = c.at("endpoints");
        for (auto it = eps.begin(); it != eps.end(); ++it)
            if (it->contains("port") && it->at("port") == "gate") { eps.erase(it); command = &c; break; }
        if (command) break;
    }
    if (!command)
        fail(CtasConversionReason::Unsupported, {kDs + "electrical.gateDrive.outputArrangement"},
             "the lowered leaf has no single gate output to steer to two alternating outputs");
    (*command)["name"] = "gateCmd";
    const double pi = std::acos(-1.0);
    json steer = oscillator_atom("square", fClock / 2.0, 1.0, 0.0, 0.5);
    steer["timeBase"]["oscillator"]["behavioral"]["phase"] = pi * (1.0 + dutyLimit) / 2.0;
    leaf["components"].push_back(comp("Steer", steer));
    leaf["components"].push_back(comp("SteerA", controlled_v_atom("v(q,ref)*v(s,ref)")));
    leaf["components"].push_back(comp("SteerB", controlled_v_atom("v(q,ref)*(1-v(s,ref))")));
    (*command)["endpoints"].push_back(C("SteerA", "q"));
    (*command)["endpoints"].push_back(C("SteerB", "q"));
    // Ports and nets after the last use of `command` (it points into connections).
    json& ports = leaf["ports"];
    ports.erase(std::remove_if(ports.begin(), ports.end(), [](const json& p) { return p.at("name") == "gate"; }), ports.end());
    leaf["ports"].push_back(port("gateA"));
    leaf["ports"].push_back(port("gateB"));
    leaf["connections"].push_back(cn("steer", {C("Steer", "outPlus"), C("SteerA", "s"), C("SteerB", "s")}));
    leaf["connections"].push_back(cn("gateA", {C("SteerA", "out"), P("gateA")}));
    leaf["connections"].push_back(cn("gateB", {C("SteerB", "out"), P("gateB")}));
    json& g0 = ground_net(leaf);
    for (const json& e : {C("Steer", "outMinus"), C("SteerA", "ref"), C("SteerB", "ref")}) g0["endpoints"].push_back(e);
}

// The leaf's logic gate port gp (0 / 1) rebuilt on the part's pins (see above). The driver's rail ports are named as
// parse_gate_drive_entry named them for this prefix ("" = drvHigh / drvLow / drvSupply / drvRef; else prefix +
// "DrvHigh", ...), its output ports gp and gp + "Sink".
void rebuild_gate_port(json& leaf, const GateDriveLevels& g, const CtasContext& context, const std::string& gp,
                       const std::string& prefix) {
    auto portName = [&](const char* base, const char* prefixed) {
        return prefix.empty() ? std::string(base) : prefix + prefixed;
    };
    const std::string olPath = kDs + "electrical.gateDrive.outputLevels";
    std::string hi, lo;
    std::vector<std::pair<std::string, std::string>> rails;   // (driver pin, leaf port)
    switch (g.kind) {
    case GateDriveLevels::Kind::RailToRail:
        hi = "v(hi,ref)"; lo = "v(lo,ref)";
        rails = {{"hi", portName("drvHigh", "DrvHigh")}, {"lo", portName("drvLow", "DrvLow")}};
        break;
    case GateDriveLevels::Kind::BelowSupply:
        hi = "v(sup,ref)"; lo = "(v(sup,ref)-(" + num(g.swing) + "))";
        rails = {{"sup", portName("drvSupply", "DrvSupply")}};
        break;
    case GateDriveLevels::Kind::Regulated:
        hi = "(v(rp,ref)+(" + num(g.level) + "))"; lo = "v(rp,ref)";
        rails = {{"rp", portName("drvRef", "DrvRef")}};
        break;
    case GateDriveLevels::Kind::RegulatedCappedBySupply:
        hi = "(v(rp,ref)+min(v(sup,rp)," + num(g.level) + "))"; lo = "v(rp,ref)";
        rails = {{"sup", portName("drvSupply", "DrvSupply")}, {"rp", portName("drvRef", "DrvRef")}};
        break;
    }
    // The leaf's logic is 0 / 1, so its midpoint is 0.5 (the latch's set / reset thresholds).
    const std::string qOn = g.output.pullUp
        ? smooth_step("(v(q,ref)-0.5)", solver_voltage_tolerance(context)) : std::string("v(q,ref)");
    const std::string xh = g.onHigh ? qOn : "(1-" + qOn + ")";
    const std::string xl = g.onHigh ? "(1-" + qOn + ")" : qOn;
    bool found = false;
    for (auto& c : leaf.at("connections")) {
        auto& eps = c.at("endpoints");
        for (auto it = eps.begin(); it != eps.end(); ++it)
            if (it->contains("port") && it->at("port") == gp) {
                eps.erase(it);
                c["name"] = gp + "Logic";
                found = true;
                break;
            }
        if (found) break;
    }
    if (!found)
        fail(CtasConversionReason::Unsupported, {olPath}, "the lowered leaf's gate port is not wired inside the leaf");
    // (component, expression, current?, output port)
    struct Drv { std::string name, expr; bool current; std::string port; };
    std::vector<Drv> drivers;
    const bool split = g.output.kind == GateDriveLevels::Output::Kind::Split;
    if (!g.output.pullUp) {
        drivers.push_back({"Drv" + gp, lo + "+(" + hi + "-" + lo + ")*" + xh, false, gp});
    } else {
        const std::string up = xh + "*(" + hi + "-v(out,ref))/(" + num(*g.output.pullUp) + ")";
        const std::string down = xl + "*(" + lo + "-v(out,ref))/(" + num(*g.output.pullDown) + ")";
        if (split) {
            drivers.push_back({"Drv" + gp, up, true, gp});
            drivers.push_back({"Drv" + gp + "Sink", down, true, gp + "Sink"});
        } else {
            drivers.push_back({"Drv" + gp, up + "+" + down, true, gp});
        }
    }
    std::map<std::string, std::vector<json>> railNets;
    json logicNet = json::array();
    std::vector<json> gnd;
    for (const auto& d : drivers) {
        leaf["components"].push_back(json{{"name", d.name},
                                          {"data", d.current ? controlled_i_atom("ref", "out", d.expr)
                                                             : controlled_v_atom(d.expr)}});
        if (d.port != gp) leaf["ports"].push_back(json{{"name", d.port}});
        leaf["connections"].push_back(json{{"name", d.port}, {"endpoints", json::array({
            json{{"component", d.name}, {"pin", "out"}}, json{{"port", d.port}}})}});
        gnd.push_back(json{{"component", d.name}, {"pin", "ref"}});
        logicNet.push_back(json{{"component", d.name}, {"pin", "q"}});
        for (const auto& [pinName, lp] : rails) railNets[lp].push_back(json{{"component", d.name}, {"pin", pinName}});
    }
    for (auto& c : leaf.at("connections"))
        if (c.at("name") == gp + "Logic")
            for (const auto& e : logicNet) c["endpoints"].push_back(e);
    for (auto& [lp, eps] : railNets) {
        leaf["ports"].push_back(json{{"name", lp}});
        eps.push_back(json{{"port", lp}});
        leaf["connections"].push_back(json{{"name", lp}, {"endpoints", eps}});
    }
    json& g0 = ground_net(leaf);
    for (auto& e : gnd) g0["endpoints"].push_back(e);
}
} // namespace

// ── fourSwitchBuckBoost (CTAS 0a77b81 + a29af09, ABT #3543; LM5175 SNVSA37A p12-p19) ──────────────────────────────
//
// One leaf, internal 0 / 1 logic on node "0", w = CtasContext::solverVoltageTolerance (the width of every transition
// that would otherwise be a step, as in the peak-current comparator):
//   md      = smooth_step(V(vinSense, voutSense)): 1 = buck mode (V_IN > V_OUT), 0 = boost mode. No hysteresis is
//             printed and none is added.
//   saw     the clock phase, a TDAS sawtooth 0..1 at f_SW (the oscillator's equation at the circuit's R_T). With a C_DITH
//           a TDAS triangle tri at F_MOD = I_DITH / (2 C_DITH (V_hi - V_lo)) steers a sawtooth VCO
//           f = f_SW (1 + deviation (2 tri - 1)); DithV drives the dith pin to V_lo + (V_hi - V_lo) tri.
//   clk     = smooth_step(0.05 - saw): the set pulse of the first 5 % of each period (the clock template's duty, as the
//             peakCurrentMode clock).
//   slope   SlopeV drives the slope pin (the design's C_SLOPE) to I_slope saw / (f_SW C_SLOPE), the printed adaptive
//           ramp I_slope = gm |V(vinSense, voutSense)| + md I_buckOffset + (1 - md) I_boostOffset charging C_SLOPE from
//           each clock edge (saw / f_SW = the time since the edge).
//   E       = gain (V(errP, errM) - offset), electrical.controlInput (CTAS a29af09): the comparator law of LM5175 eq.7/9.
// Boost leg (peak current, eq.9): the reset-dominant latch Qp is EDGE-SET at clk (ArmP / ConsP / SetEP, the
//   peakCurrentMode construction except that ArmP is set at mid-period, saw > 1/2, not while clk is low: an arm
//   condition that turns true at clk's falling edge lets the Newton iterates of that step fire the edge a second
//   time) and reset by max(smooth_step(G V(csP, csM) + V_slope - E),
//   smooth_step(V(csP, csM) - currentMode.maxThresholdVoltage)). G = currentSense.internalGain. OutP buffers Qp.
// Buck leg (valley current, eq.7): the reset-dominant latch Qb (buck high side on) is EDGE-RESET at clk (ArmR: set at
//   mid-period, saw > 1/2, consumed by 1 - Qb; RstK = clk ArmR) and set by smooth_step(E + G V(csP, csM) + V_slope) (the low-side
//   shunt carries -R_S i_L, so -G V(cs) - V_slope <= E) AND smooth_step(V(csP, csM) - currentMode.valleyLimitVoltage)
//   (the printed valley limit: no turn-on while the current is above it) AND Fired1 AND NOT BlkLS1. Fired1 (reset-
//   dominant, set by max(BlkLS1, 1 - u), reset by Qb) allows one set per off-time only after the low side's dead time
//   has started: without it the set fires in the instants before the dead-time one-shot rises. OutK buffers Qb.
// Dead times (gateDrive.deadTimes): TDAS one-shots BlkLS1 (falling Qb, highSideOffToLowSideOn), BlkHS1 (falling lsc1 =
//   (1 - Qb)(1 - dcm1), lowSideOffToHighSideOn), BlkLS2 (rising Qp, highSideOffToLowSideOn), BlkHS2 (falling Qp,
//   lowSideOffToHighSideOn).
// Buck DCM (modePin lightLoad diodeEmulation): latch dcm1, set by lsc1 (1 - BlkLS1) smooth_step(V(csP, csM)) (the
//   low-side current reached zero), reset by Qb; it turns the buck low side and the boost high side off for the rest of
//   the period (LM5175 p16 / p18). Boost DCM is not realised: the sheet's zero-current sense path for HDRV2 is not
//   printed.
// UVLO: u (latch on V(vcc, pgnd), electrical.uvlo side input start / stop); bt1 / bt2 (latches on V(boot, sw) of the
//   high-side entries, gateDrive.bootstrap uvloThreshold released at + uvloHysteresis).
// Gates (each rebuilt on its gateDrive.outputLevels entry, rebuild_gate_port, prefix = the port):
//   gBuckH  = u bt1 (md Qb (1 - BlkHS1) + (1 - md))          gBuckL  = u md lsc1 (1 - BlkLS1)
//   gBoostH = u bt2 (md (1 - dcm1) + (1 - md)(1 - Qp)(1 - BlkHS2))   gBoostL = u (1 - md) Qp (1 - BlkLS2)
// Soft start (electrical.softStart): a current from errM into ss, I_SS min(1, max(0, (V_clamp - V(ss)) / kChargeBand)) -
//   (I_SS / kChargeBand) max(0, V(ss) - V_clamp) - gm_avg max(0, V(isnsP, isnsM) - V_th) min(1, max(0, V(ss) / w)) (the last term with
//   averageCurrentLimit, the printed dischargeSoftStart; it vanishes at V(ss) = 0). The error amplifier regulates to
//   min(V_ref, V(ss) + referenceOffset) (add_error_amplifier).
// Bias regulator (electrical.biasRegulator): a current into vcc from vin (weight 1 - s) and from bias (weight s,
//   s = smooth_step(V(bias, pgnd) - switchoverVoltage), auxiliaryInput only), each
//   min(I_lim, max(0, min((V_reg - V(vcc)) I_lim / kChargeBand, (V(src) - V(vcc)) / R_drop))).
// Not modelled (not printed, or outside the lowering): the transition mode near V_IN = V_OUT
// (check_four_switch_operating_point refuses it), boost DCM, hiccup, OVP, thermal shutdown, SYNC, PGOOD, the bootstrap
// refresh of the held-on high side, and the CS / ISNS pin bias currents.
// Enable (electrical.enable, CtasContext::enableInput, LM5175 EN/UVLO): ports en / enRef and the enable pin's latch, as the
//   other leaves have it (add_run_permission): set above startThreshold, reset below its falling threshold, the printed
//   hysteresis current out of en while set; u = (VCC lockout) x (enable latch). Below standbyThreshold the part is shut
//   down: the bias regulator's current is 0 (the record must print it). ABT #3049.
namespace {

const std::string kEl = std::string("manufacturerInfo.datasheetInfo.electrical.");

// The ONLY reader of the comparator law's offset and COMP gain: electrical.controlInput (CTAS a29af09), resolved.
ControlInput control_input(const json& ds) {
    const std::string p = kEl + "controlInput";
    if (!ds.contains("electrical") || !ds.at("electrical").contains("controlInput"))
        fail(CtasConversionReason::MissingDatasheetField, {p}, "the part states no electrical.controlInput");
    const json& ci = ds.at("electrical").at("controlInput");
    ControlInput out;
    if (!ci.contains("pin") || !ci.at("pin").is_string())
        fail(CtasConversionReason::MissingDatasheetField, {p + ".pin"}, "electrical.controlInput states no pin");
    out.pin = ci.at("pin").get<std::string>();
    if (ci.contains("polarity") && ci.at("polarity") != "direct")   // ruling 256: gain (offset - V(pin))
        fail(CtasConversionReason::Unsupported, {p + ".polarity"},
             "a control pin whose voltage lowers the command (polarity inverse) is not lowered yet");
    std::vector<std::string> missing;
    for (const char* k : {"offset", "gain"})
        if (!ci.contains(k)) missing.push_back(p + "." + k);
    if (!missing.empty())
        fail(CtasConversionReason::MissingDatasheetField, missing,
             "electrical.controlInput does not state the control pin's offset and gain (a value the sheet does not print)");
    out.offset = PEAS::resolve_dimensional_values(ci.at("offset"));
    out.gain = PEAS::resolve_dimensional_values(ci.at("gain"));
    if (!(out.gain > 0.0))
        fail(CtasConversionReason::InvalidDatasheetValue, {p + ".gain"},
             "electrical.controlInput.gain must be > 0, is " + num(out.gain));
    return out;
}

struct FsbbModel {
    const json* ds = nullptr;
    double G = 0.0;                                   // currentSense.internalGain
    std::string csPin, csReturnPin, vinSensePin, voutSensePin;
    std::string slopePin; double slopeGm = 0.0, buckOffset = 0.0, boostOffset = 0.0;
    GateDriveLevels buckH, buckL, boostH, boostL;
    double tHL = 0.0, tLH = 0.0;                      // deadTimes highSideOffToLowSideOn / lowSideOffToHighSideOn
    double bootUvlo = 0.0, bootHyst = 0.0;
    SupplyUvlo uvlo;
    SoftStartModel ss;
    struct Avg { std::string pPin, nPin; double threshold, gm; };
    std::optional<Avg> avg;
    BiasRegulatorModel bias;
    std::string modePin;
    struct Dither { std::string pin; double current, upper, lower, deviation; };
    std::optional<Dither> dither;
    std::string timingPin;
    ControlInput ci;
    double maxThreshold = 0.0, valleyLimit = 0.0;
};

FsbbModel parse_fsbb(const json& peas) {
    const json& ctrl = controller_of(peas);
    const std::optional<Law> law = law_of(ctrl);
    if (!law)
        fail(CtasConversionReason::MissingBehavioralModel, {kDs + "controlLaw"}, "the controller states no control law");
    const json& b = *law->block;
    if (!law->part)
        fail(CtasConversionReason::Unsupported, {"manufacturerInfo"},
             "fourSwitchBuckBoost is a part form: the controller is not a catalogue part (no manufacturerInfo)");
    for (const char* k : {"switchingFrequency", "currentSenseGain", "driveHigh", "driveLow"})
        if (b.contains(k))
            fail(CtasConversionReason::DesignValueOnPart, {law->field(k)},
                 "a fourSwitchBuckBoost part states the design value " + law->field(k) + ", which the circuit sets");
    const json* dsp = datasheet_of(ctrl);
    if (!dsp || !dsp->contains("electrical"))
        fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical"},
             "a fourSwitchBuckBoost part states no electrical block");
    const json& ds = *dsp;
    const json& el = ds.at("electrical");
    FsbbModel m;
    m.ds = dsp;
    if (!ds.contains("pins") || !ds.at("pins").is_array())
        fail(CtasConversionReason::MissingDatasheetField, {kDs + "pins"}, "the record lists no pins[]");
    std::set<std::string> pinNames;
    std::map<std::string, std::string> pinFunction;
    for (const auto& p : ds.at("pins"))
        if (p.contains("name") && p.at("name").is_string()) {
            pinNames.insert(p.at("name").get<std::string>());
            if (p.value("function", json()).is_string())
                pinFunction[p.at("name").get<std::string>()] = p.at("function").get<std::string>();
        }
    auto str = [&](const json& o, const std::string& path, const char* k, CtasConversionReason r) -> std::string {
        if (!o.contains(k) || !o.at(k).is_string())
            fail(r, {path + k}, "the record states no " + path + k);
        return o.at(k).get<std::string>();
    };
    auto pin = [&](const json& o, const std::string& path, const char* k, CtasConversionReason r) -> std::string {
        const std::string n = str(o, path, k, r);
        if (!pinNames.count(n))
            fail(CtasConversionReason::InvalidDatasheetValue, {path + k}, path + k + " names pin '" + n + "', which pins[] does not list");
        return n;
    };
    auto num_at = [&](const json& o, const std::string& path, const char* k, CtasConversionReason r) -> double {
        if (!o.contains(k) || o.at(k).is_null())
            fail(r, {path + k}, "the record states no " + path + k);
        return PEAS::resolve_dimensional_values(o.at(k));
    };
    auto block = [&](const json& o, const std::string& path, const char* k) -> const json& {
        if (!o.contains(k) || !o.at(k).is_object())
            fail(CtasConversionReason::MissingDatasheetField, {path + k}, "the record states no " + path + k);
        return o.at(k);
    };
    const auto MB = CtasConversionReason::MissingBehavioralField, MD = CtasConversionReason::MissingDatasheetField;
    const std::string bp = law->path + ".";
    // The scheme's modulators and mode selection.
    if (str(b, bp, "buckModulation", MB) != "valleyCurrentMode")
        fail(CtasConversionReason::Unsupported, {bp + "buckModulation"},
             "buckModulation '" + b.at("buckModulation").get<std::string>() + "' is not lowered (valleyCurrentMode)");
    if (str(b, bp, "boostModulation", MB) != "peakCurrentMode")
        fail(CtasConversionReason::Unsupported, {bp + "boostModulation"},
             "boostModulation '" + b.at("boostModulation").get<std::string>() + "' is not lowered (peakCurrentMode)");
    const json& ms = block(b, bp, "modeSelection");
    if (str(ms, bp + "modeSelection.", "kind", MB) != "inputVersusOutput")
        fail(CtasConversionReason::Unsupported, {bp + "modeSelection.kind"}, "modeSelection kind is not lowered (inputVersusOutput)");
    m.vinSensePin = pin(ms, bp + "modeSelection.", "inputSensePin", MB);
    m.voutSensePin = pin(ms, bp + "modeSelection.", "outputSensePin", MB);
    const json& cs = block(b, bp, "currentSense");
    m.csPin = pin(cs, bp + "currentSense.", "pin", MB);
    m.csReturnPin = pin(cs, bp + "currentSense.", "returnPin", MB);
    m.G = num_at(cs, bp + "currentSense.", "internalGain", MD);
    if (!(m.G > 0.0))
        fail(CtasConversionReason::InvalidDatasheetValue, {bp + "currentSense.internalGain"}, "internalGain must be > 0, is " + num(m.G));
    const json& sc = block(block(el, kEl, "slopeCompensation"), kEl + "slopeCompensation.", "ramp");
    const std::string sp = kEl + "slopeCompensation.ramp.";
    if (str(sc, sp, "kind", MB) != "adaptiveCapacitor")
        fail(CtasConversionReason::Unsupported, {sp + "kind"}, "slopeCompensation ramp kind is not lowered (adaptiveCapacitor)");
    m.slopePin = pin(sc, sp, "pin", MB);
    m.slopeGm = num_at(sc, sp, "transconductance", MD);
    m.buckOffset = num_at(sc, sp, "buckOffsetCurrent", MD);
    m.boostOffset = num_at(sc, sp, "boostOffsetCurrent", MD);
    // Comparator law (electrical.controlInput); its pin is the COMP the internal amplifier drives.
    m.ci = control_input(ds);
    if (!pinNames.count(m.ci.pin) || pinFunction[m.ci.pin] != "compensation")
        fail(CtasConversionReason::InvalidDatasheetValue, {kEl + "controlInput.pin"},
             "electrical.controlInput.pin '" + m.ci.pin + "' is not a pins[] entry with function compensation (the "
             "internal error amplifier's output the leaf compares)");
    // Current limits (electrical.currentMode).
    const json& cm = block(el, kEl, "currentMode");
    // maxThresholdVoltage is a number-or-band slot: stated by num_at's rule (absent or null is MissingDatasheetField), then
    // collapsed by number_or_band, which refuses an empty band with the typed InvalidDatasheetValue.
    refuse_max_threshold_points(cm);
    const std::string maxPath = kEl + "currentMode.maxThresholdVoltage";
    if (!cm.contains("maxThresholdVoltage") || cm.at("maxThresholdVoltage").is_null())
        fail(MD, {maxPath}, "the record states no " + maxPath);
    m.maxThreshold = number_or_band(cm.at("maxThresholdVoltage"), maxPath);
    m.valleyLimit = num_at(cm, kEl + "currentMode.", "valleyLimitVoltage", MD);
    // Gate outputs: one gateDrive.outputLevels entry per gateOutputs pin.
    const json& go = block(b, bp, "gateOutputs");
    const json& gd = block(el, kEl, "gateDrive");
    if (!gd.contains("outputLevels") || !gd.at("outputLevels").is_array())
        fail(MD, {kEl + "gateDrive.outputLevels"}, "the record states no gateDrive.outputLevels array");
    const json& ols = gd.at("outputLevels");
    auto entry = [&](const char* role, const char* prefix) -> GateDriveLevels {
        const std::string gpin = pin(go, bp + "gateOutputs.", role, MB);
        std::optional<size_t> at;
        for (size_t i = 0; i < ols.size(); ++i) {
            const json& o = ols.at(i).value("output", json::object());
            if (o.value("pin", json()) == gpin || o.value("sourcePin", json()) == gpin) {
                if (at)
                    fail(CtasConversionReason::InvalidDatasheetValue, {kEl + "gateDrive.outputLevels", bp + "gateOutputs." + role},
                         "two gateDrive.outputLevels entries drive pin '" + gpin + "'");
                at = i;
            }
        }
        if (!at)
            fail(CtasConversionReason::InvalidDatasheetValue, {kEl + "gateDrive.outputLevels", bp + "gateOutputs." + role},
                 "no gateDrive.outputLevels entry drives the gateOutputs pin '" + gpin + "'");
        return parse_gate_drive_entry(ds, ols.at(*at), *at, prefix, true);
    };
    m.buckH = entry("buckHighSide", "gBuckH");
    m.buckL = entry("buckLowSide", "gBuckL");
    m.boostH = entry("boostHighSide", "gBoostH");
    m.boostL = entry("boostLowSide", "gBoostL");
    for (const GateDriveLevels* h : {&m.buckH, &m.boostH})
        if (h->kind != GateDriveLevels::Kind::RailToRail)
            fail(CtasConversionReason::Unsupported, {kEl + "gateDrive.outputLevels"},
                 "a four-switch high-side output must be railToRail (its rails are the BOOT / SW pins the bootstrap "
                 "supervision reads)");
    // Dead times.
    const DeadTimes dt = parse_dead_times(gd);
    m.tHL = dt.highOffToLowOn; m.tLH = dt.lowOffToHighOn;
    // The uvlo[] entries: the BOOT-SW lockout is the one of side floating, the VCC one that of side input.
    const json& bs = uvlo_entry(ds, "floating");
    m.bootUvlo = num_at(bs, kEl + "uvlo[side=floating].", "stopThreshold", MD);
    m.bootHyst = num_at(bs, kEl + "uvlo[side=floating].", "hysteresisVoltage", MD);
    m.uvlo = parse_supply_uvlo(ds);
    m.ss = parse_soft_start(ds);
    if (m.ss.diodeEmulationBelow)
        fail(CtasConversionReason::Unsupported, {kEl + "softStart.diodeEmulationBelow"},
             "the four-switch buck-boost leaf does not model diode emulation forced by the soft start");
    // Average current limit (optional block).
    if (el.contains("averageCurrentLimit")) {
        const json& a = el.at("averageCurrentLimit");
        const std::string ap = kEl + "averageCurrentLimit.";
        if (str(a, ap, "action", MD) != "dischargeSoftStart")
            fail(CtasConversionReason::Unsupported, {ap + "action"}, "averageCurrentLimit action is not lowered");
        m.avg = FsbbModel::Avg{pin(a, ap, "positivePin", MD), pin(a, ap, "negativePin", MD),
                               num_at(a, ap, "threshold", MD), num_at(a, ap, "transconductance", MD)};
    }
    m.bias = parse_bias_regulator(ds);
    // Mode strap, dither, oscillator pin.
    const json& mst = block(el, kEl, "modePin");
    if (is_logic_mode_pin(mst))
        fail(MD, {kEl + "modePin.sourceCurrent"}, "electrical.modePin is a logic pin; a fourSwitchBuckBoost part straps its mode pin");
    m.modePin = pin(mst, kEl + "modePin.", "pin", MD);
    if (el.contains("frequencyDither")) {
        const json& fd = el.at("frequencyDither");
        const std::string fp = kEl + "frequencyDither.";
        m.dither = FsbbModel::Dither{pin(fd, fp, "pin", MD), num_at(fd, fp, "current", MD), num_at(fd, fp, "upperThreshold", MD),
                                     num_at(fd, fp, "lowerThreshold", MD), num_at(fd, fp, "deviation", MD)};
        if (!(m.dither->upper > m.dither->lower))
            fail(CtasConversionReason::InvalidDatasheetValue, {fp + "upperThreshold"}, "frequencyDither upperThreshold must exceed lowerThreshold");
    }
    const json& osc = block(el, kEl, "oscillator");
    m.timingPin = pin(osc, kEl + "oscillator.", "programmingPin", MD);
    return m;
}

// The leaf as a list of atoms and nets (a net that is a port carries the port endpoint).
struct LeafNets {
    json comps = json::array();
    std::map<std::string, std::vector<json>> nets;
    std::vector<std::string> order;
    std::vector<std::string> ports;
    void net(const std::string& n, json ep) {
        if (!nets.count(n)) order.push_back(n);
        nets[n].push_back(std::move(ep));
    }
    void port(const std::string& p) { ports.push_back(p); net(p, json{{"port", p}}); }
    void atom(const std::string& name, json data, const std::vector<std::pair<std::string, std::string>>& pinNets) {
        comps.push_back(json{{"name", name}, {"data", std::move(data)}});
        for (const auto& [pin, n] : pinNets) net(n, json{{"component", name}, {"pin", pin}});
    }
    // A 0 / 1 logic signal on node "0".
    void logic(const std::string& name, const std::string& expr, const std::string& out,
               std::vector<std::pair<std::string, std::string>> pinNets) {
        pinNets.push_back({"out", out});
        pinNets.push_back({"ref", "0"});
        atom(name, controlled_v_atom(expr), pinNets);
    }
    json leaf(const std::string& name) const {
        json l; l["name"] = name;
        l["ports"] = json::array();
        for (const auto& p : ports) l["ports"].push_back(json{{"name", p}});
        l["components"] = comps;
        l["connections"] = json::array();
        for (const auto& n : order) l["connections"].push_back(json{{"name", n}, {"endpoints", nets.at(n)}});
        return l;
    }
};

json lower_four_switch_buck_boost(const json& peas, const std::string& name, const CtasContext& ctx) {
    const FsbbModel m = parse_fsbb(peas);
    const double w = solver_voltage_tolerance(ctx);
    if (!ctx.internalErrorAmplifier)
        fail(CtasConversionReason::MissingCircuitValue, {"context.internalErrorAmplifier"},
             "a fourSwitchBuckBoost part regulates through its internal error amplifier, and the circuit does not wire "
             "its feedback pin");
    const std::optional<double> fOpt = oscillator_frequency(peas, ctx);
    if (!fOpt)
        fail(CtasConversionReason::Unsupported, {kEl + "oscillator.programming"},
             "a fourSwitchBuckBoost part needs a clock, and its oscillator is 'variable'");
    const double f = *fOpt;
    if (!ctx.slopeCapacitance)
        fail(CtasConversionReason::MissingCircuitValue, {"context.slopeCapacitance"},
             "the adaptive slope ramp charges the circuit's C_SLOPE, which was not supplied");
    if (!(*ctx.slopeCapacitance > 0.0))
        fail(CtasConversionReason::InvalidCircuitValue, {"context.slopeCapacitance"}, "C_SLOPE must be > 0 F");
    const ModeStrapSelection strap = mode_strap_selection(peas, ctx);
    const bool dcm = strap.lightLoad == ModeStrapSelection::LightLoad::DiodeEmulation;
    // Dither: the record's block and the circuit's state must agree.
    if (ctx.ditherCapacitance && ctx.ditherDisabled)
        fail(CtasConversionReason::InvalidCircuitValue, {"context.ditherCapacitance", "context.ditherDisabled"},
             "the circuit both places a C_DITH and ties the dither pin off");
    if (!m.dither && ctx.ditherCapacitance)
        fail(CtasConversionReason::MissingDatasheetField, {kEl + "frequencyDither"},
             "the circuit places a dither capacitor, and the record states no electrical.frequencyDither");
    if (m.dither && !ctx.ditherCapacitance && !ctx.ditherDisabled)
        fail(CtasConversionReason::MissingCircuitValue, {"context.ditherCapacitance"},
             "the part dithers its clock through the circuit's C_DITH, and neither a C_DITH nor a dither-off tie was supplied");
    if (ctx.ditherCapacitance && !(*ctx.ditherCapacitance > 0.0))
        fail(CtasConversionReason::InvalidCircuitValue, {"context.ditherCapacitance"}, "C_DITH must be > 0 F");
    const bool dither = ctx.ditherCapacitance.has_value();

    LeafNets L;
    for (const char* p : {"errP", "errM", "vinSense", "voutSense", "csP", "csM", "slope", "ss", "vin", "vcc", "pgnd",
                          "boot1", "sw1", "boot2", "sw2", "gBuckH", "gBuckL", "gBoostH", "gBoostL"})
        L.port(p);
    if (m.avg) { L.port("isnsP"); L.port("isnsM"); }
    if (m.bias.auxiliary) L.port("bias");
    if (dither) L.port("dith");
    std::optional<EnableInput> enable;
    if (ctx.enableInput) {
        enable = enable_input(peas);
        if (!enable)
            fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.enable"},
                 "the circuit wires the controller's enable pin, and the record states no enable threshold");
        if (!enable->standbyThreshold)
            fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.enable.standbyThreshold"},
                 "the part's internal supply and its enable pin are both wired, and the record does not state the pin "
                 "voltage that shuts the supply down");
        L.port("en");
        L.port("enRef");
    }
    auto ss = [&](const std::string& x) { return smooth_step(x, w); };
    const std::string E = "(" + num(m.ci.gain) + ")*(v(ep,em)-(" + num(m.ci.offset) + "))";
    // Mode, clock, slope.
    L.logic("Md", ss("v(vi,vo)"), "md", {{"vi", "vinSense"}, {"vo", "voutSense"}});
    if (dither) {
        const double fMod = m.dither->current / (2.0 * *ctx.ditherCapacitance * (m.dither->upper - m.dither->lower));
        L.atom("Tri", oscillator_atom("triangle", fMod, 1.0, 0.0), {{"outPlus", "tri"}, {"outMinus", "0"}});
        L.logic("DitDc", "2*v(t,ref)-1", "ditDc", {{"t", "tri"}});
        L.atom("Saw", oscillator_atom("sawtooth", f, 1.0, 0.0, std::nullopt, m.dither->deviation * f),
               {{"outPlus", "saw"}, {"outMinus", "0"}, {"ctrlPlus", "ditDc"}, {"ctrlMinus", "0"}});
        L.atom("DithV", controlled_v_atom("(" + num(m.dither->lower) + ")+(" + num(m.dither->upper - m.dither->lower) + ")*v(t,g)"),
               {{"out", "dith"}, {"ref", "errM"}, {"t", "tri"}, {"g", "0"}});
    } else {
        L.atom("Saw", oscillator_atom("sawtooth", f, 1.0, 0.0), {{"outPlus", "saw"}, {"outMinus", "0"}});
    }
    L.logic("Clk", ss("(0.05-v(s,ref))"), "clk", {{"s", "saw"}});
    L.atom("SlopeV", controlled_v_atom("((" + num(m.slopeGm) + ")*abs(v(vi,vo))+v(m,g)*(" + num(m.buckOffset) + ")+(1-v(m,g))*(" +
                                       num(m.boostOffset) + "))*v(s,g)/(" + num(f * *ctx.slopeCapacitance) + ")"),
           {{"out", "slope"}, {"ref", "errM"}, {"vi", "vinSense"}, {"vo", "voutSense"}, {"m", "md"}, {"s", "saw"}, {"g", "0"}});
    const std::vector<std::pair<std::string, std::string>> sensePins{{"cp", "csP"}, {"cm", "csM"}, {"sl", "slope"},
                                                                     {"ep", "errP"}, {"em", "errM"}};
    const std::string G = "(" + num(m.G) + ")";
    // Boost leg: edge-set, peak reset.
    {
        auto pins = sensePins;
        L.logic("RstB", "max(" + ss("(" + G + "*v(cp,cm)+v(sl,em)-" + E + ")") + "," +
                            ss("(v(cp,cm)-(" + num(m.maxThreshold) + "))") + ")", "rstB", pins);
    }
    L.atom("LatchP", latch_atom(0.5, 0.5, 1.0, 0.0, "reset"),
           {{"setPlus", "setP"}, {"setMinus", "0"}, {"resetPlus", "rstB"}, {"resetMinus", "0"}, {"outPlus", "qp"}, {"outMinus", "0"}});
    L.atom("OutP", latch_atom(0.5, -0.5, 1.0, 0.0, "reset"),
           {{"setPlus", "qp"}, {"setMinus", "0"}, {"resetPlus", "0"}, {"resetMinus", "qp"}, {"outPlus", "qpo"}, {"outMinus", "0"}});
    // Arming at mid-period (saw > 1/2), not while clk is low: an arm condition that turns true AT clk's falling edge
    // meets clk = 1 in the Newton iterates of the step that crosses it, and the bistable latch loop then converges on a
    // fire nothing commanded (seen in buck as a second HDRV1 off-pulse per period, ABT #3543).
    L.atom("ArmP", latch_atom(0.5, 0.5, 1.0, 0.0, "set"),
           {{"setPlus", "saw"}, {"setMinus", "0"}, {"resetPlus", "consP"}, {"resetMinus", "0"}, {"outPlus", "armP"}, {"outMinus", "0"}});
    L.logic("ConsP", "max(v(q,ref),v(r,ref))", "consP", {{"q", "qp"}, {"r", "rstB"}});
    L.logic("SetEP", "v(c,ref)*v(a,ref)", "setP", {{"c", "clk"}, {"a", "armP"}});
    // Buck leg: valley set, edge reset.
    {
        auto pins = sensePins;
        pins.push_back({"f", "fired1"});
        pins.push_back({"bl", "blkLS1"});
        L.logic("SetK", ss("(" + E + "+" + G + "*v(cp,cm)+v(sl,em))") + "*" + ss("(v(cp,cm)-(" + num(m.valleyLimit) + "))") +
                            "*v(f,ref)*(1-v(bl,ref))", "setK", pins);
    }
    L.atom("LatchK", latch_atom(0.5, 0.5, 1.0, 0.0, "reset"),
           {{"setPlus", "setK"}, {"setMinus", "0"}, {"resetPlus", "rstK"}, {"resetMinus", "0"}, {"outPlus", "qb"}, {"outMinus", "0"}});
    L.atom("OutK", latch_atom(0.5, -0.5, 1.0, 0.0, "reset"),
           {{"setPlus", "qb"}, {"setMinus", "0"}, {"resetPlus", "0"}, {"resetMinus", "qb"}, {"outPlus", "qbo"}, {"outMinus", "0"}});
    L.atom("ArmR", latch_atom(0.5, 0.5, 1.0, 0.0, "set"),
           {{"setPlus", "saw"}, {"setMinus", "0"}, {"resetPlus", "consR"}, {"resetMinus", "0"}, {"outPlus", "armR"}, {"outMinus", "0"}});
    L.logic("ConsR", "1-v(q,ref)", "consR", {{"q", "qb"}});
    L.logic("RstEK", "v(c,ref)*v(a,ref)", "rstK", {{"c", "clk"}, {"a", "armR"}});
    L.atom("Fired1", latch_atom(0.5, 0.5, 1.0, 0.0, "reset"),
           {{"setPlus", "fSet"}, {"setMinus", "0"}, {"resetPlus", "qb"}, {"resetMinus", "0"}, {"outPlus", "fired1"}, {"outMinus", "0"}});
    L.logic("FSet", "max(v(b,ref),1-v(u,ref))", "fSet", {{"b", "blkLS1"}, {"u", "u"}});
    // Dead times.
    L.atom("BlkLS1", monostable_atom(1.0, 0.0, 0.5, "fallingEdge", m.tHL),
           {{"trgPlus", "qbo"}, {"trgMinus", "0"}, {"outPlus", "blkLS1"}, {"outMinus", "0"}});
    if (dcm) L.logic("Lsc1", "(1-v(q,ref))*(1-v(d,ref))", "lsc1", {{"q", "qbo"}, {"d", "dcm1"}});
    else     L.logic("Lsc1", "1-v(q,ref)", "lsc1", {{"q", "qbo"}});
    L.atom("BlkHS1", monostable_atom(1.0, 0.0, 0.5, "fallingEdge", m.tLH),
           {{"trgPlus", "lsc1"}, {"trgMinus", "0"}, {"outPlus", "blkHS1"}, {"outMinus", "0"}});
    L.atom("BlkLS2", monostable_atom(1.0, 0.0, 0.5, "risingEdge", m.tHL),
           {{"trgPlus", "qpo"}, {"trgMinus", "0"}, {"outPlus", "blkLS2"}, {"outMinus", "0"}});
    L.atom("BlkHS2", monostable_atom(1.0, 0.0, 0.5, "fallingEdge", m.tLH),
           {{"trgPlus", "qpo"}, {"trgMinus", "0"}, {"outPlus", "blkHS2"}, {"outMinus", "0"}});
    if (dcm) {
        L.logic("DcmSet", "v(l,ref)*(1-v(bl,ref))*" + ss("v(cp,cm)"), "dcmSet",
                {{"l", "lsc1"}, {"bl", "blkLS1"}, {"cp", "csP"}, {"cm", "csM"}});
        L.atom("Dcm1", latch_atom(0.5, 0.5, 1.0, 0.0, "reset"),
               {{"setPlus", "dcmSet"}, {"setMinus", "0"}, {"resetPlus", "qb"}, {"resetMinus", "0"}, {"outPlus", "dcm1"}, {"outMinus", "0"}});
    }
    // UVLO.
    L.atom("Uvlo", latch_atom(m.uvlo.start, -m.uvlo.stop, 1.0, 0.0, "reset"),
           {{"setPlus", "vcc"}, {"setMinus", "pgnd"}, {"resetPlus", "pgnd"}, {"resetMinus", "vcc"},
            {"outPlus", enable ? "vccOk" : "u"}, {"outMinus", "0"}});
    if (enable) {
        L.atom("Enable", latch_atom(enable->startThreshold, -enable->stopThreshold, 1.0, 0.0, "reset"),
               {{"setPlus", "en"}, {"setMinus", "enRef"}, {"resetPlus", "enRef"}, {"resetMinus", "en"}, {"outPlus", "enOk"},
                {"outMinus", "0"}});
        if (enable->hysteresisCurrent)
            L.atom("Ihys", controlled_i_atom("enr", "en", "(" + num(*enable->hysteresisCurrent) + ")*v(e,ref)"),
                   {{"enr", "enRef"}, {"en", "en"}, {"e", "enOk"}, {"ref", "0"}});
        L.logic("RunOk", "v(a,ref)*v(b,ref)", "u", {{"a", "vccOk"}, {"b", "enOk"}});
    }
    L.atom("Bt1", latch_atom(m.bootUvlo + m.bootHyst, -m.bootUvlo, 1.0, 0.0, "reset"),
           {{"setPlus", "boot1"}, {"setMinus", "sw1"}, {"resetPlus", "sw1"}, {"resetMinus", "boot1"}, {"outPlus", "bt1"}, {"outMinus", "0"}});
    L.atom("Bt2", latch_atom(m.bootUvlo + m.bootHyst, -m.bootUvlo, 1.0, 0.0, "reset"),
           {{"setPlus", "boot2"}, {"setMinus", "sw2"}, {"resetPlus", "sw2"}, {"resetMinus", "boot2"}, {"outPlus", "bt2"}, {"outMinus", "0"}});
    // Gate logic.
    L.logic("GBuckH", "v(u,ref)*v(b,ref)*(v(m,ref)*v(q,ref)*(1-v(bh,ref))+(1-v(m,ref)))", "gBuckH",
            {{"u", "u"}, {"b", "bt1"}, {"m", "md"}, {"q", "qbo"}, {"bh", "blkHS1"}});
    L.logic("GBuckL", "v(u,ref)*v(m,ref)*v(l,ref)*(1-v(bl,ref))", "gBuckL",
            {{"u", "u"}, {"m", "md"}, {"l", "lsc1"}, {"bl", "blkLS1"}});
    {
        std::vector<std::pair<std::string, std::string>> pins{{"u", "u"}, {"b", "bt2"}, {"m", "md"}, {"q", "qpo"}, {"bh", "blkHS2"}};
        std::string held = "v(m,ref)";
        if (dcm) { held = "v(m,ref)*(1-v(d,ref))"; pins.push_back({"d", "dcm1"}); }
        L.logic("GBoostH", "v(u,ref)*v(b,ref)*(" + held + "+(1-v(m,ref))*(1-v(q,ref))*(1-v(bh,ref)))", "gBoostH", pins);
    }
    L.logic("GBoostL", "v(u,ref)*(1-v(m,ref))*v(q,ref)*(1-v(bl,ref))", "gBoostL",
            {{"u", "u"}, {"m", "md"}, {"q", "qpo"}, {"bl", "blkLS2"}});
    // Soft start (+ average-current discharge).
    {
        if (m.ss.chargeResistance)
            fail(CtasConversionReason::Unsupported, {kDs + "electrical.softStart.chargeResistance"},
                 "a resistive soft-start charge is not lowered on a four-switch buck-boost");
        std::string i = soft_start_current(m.ss);
        std::vector<std::pair<std::string, std::string>> pins{{"a", "errM"}, {"s", "ss"}};
        if (m.avg) {
            i += "-(" + num(m.avg->gm) + ")*max(0,v(ip,im)-(" + num(m.avg->threshold) + "))*min(1,max(0,v(s,a)/(" + num(w) + ")))";
            pins.push_back({"ip", "isnsP"});
            pins.push_back({"im", "isnsM"});
        }
        L.atom("Iss", controlled_i_atom("a", "s", i), pins);
    }
    // Bias regulator.
    {
        std::string law = bias_regulator_current(m.bias);
        std::vector<std::pair<std::string, std::string>> standby;
        if (enable) {
            law = ss("(v(en,enr)-(" + num(*enable->standbyThreshold) + "))") + "*" + law;
            standby = {{"en", "en"}, {"enr", "enRef"}};
        }
        auto with = [&](std::vector<std::pair<std::string, std::string>> pins) {
            pins.insert(pins.end(), standby.begin(), standby.end());
            return pins;
        };
        if (m.bias.auxiliary) {
            const std::string s = ss("(v(bs,g)-(" + num(m.bias.auxiliary->switchoverVoltage) + "))");
            L.atom("VinReg", controlled_i_atom("src", "out", "(1-" + s + ")*" + law),
                   with({{"src", "vin"}, {"out", "vcc"}, {"g", "pgnd"}, {"bs", "bias"}}));
            L.atom("BiasReg", controlled_i_atom("src", "out", s + "*" + law),
                   with({{"src", "bias"}, {"out", "vcc"}, {"g", "pgnd"}, {"bs", "bias"}}));
        } else {
            L.atom("VinReg", controlled_i_atom("src", "out", law), with({{"src", "vin"}, {"out", "vcc"}, {"g", "pgnd"}}));
        }
    }
    json leaf = L.leaf(name);
    rebuild_gate_port(leaf, m.buckH, ctx, "gBuckH", "gBuckH");
    rebuild_gate_port(leaf, m.buckL, ctx, "gBuckL", "gBuckL");
    rebuild_gate_port(leaf, m.boostH, ctx, "gBoostH", "gBoostH");
    rebuild_gate_port(leaf, m.boostL, ctx, "gBoostL", "gBoostL");
    add_error_amplifier(leaf, error_amplifier(peas), ctx, &m.ss);
    return leaf;
}
} // namespace

FourSwitchBuckBoostPins four_switch_buck_boost_pins(const json& peas) {
    const FsbbModel m = parse_fsbb(peas);
    FourSwitchBuckBoostPins out;
    auto add = [&](const std::string& pin, const std::string& port) { out.pinPorts.push_back({pin, port}); };
    add(m.vinSensePin, "vinSense");
    add(m.voutSensePin, "voutSense");
    add(m.csPin, "csP");
    add(m.csReturnPin, "csM");
    add(m.slopePin, "slope");
    add(m.ss.pin, "ss");
    if (m.avg) { add(m.avg->pPin, "isnsP"); add(m.avg->nPin, "isnsM"); }
    add(m.bias.inputPin, "vin");
    if (m.bias.auxiliary) add(m.bias.auxiliary->pin, "bias");
    add(m.bias.outputPin, "vcc");
    for (const auto& p : m.bias.returnPins) add(p, "pgnd");
    add(m.buckH.highPin, "boot1");
    add(m.buckH.lowPin, "sw1");
    add(m.boostH.highPin, "boot2");
    add(m.boostH.lowPin, "sw2");
    for (const GateDriveLevels* g : {&m.buckH, &m.buckL, &m.boostH, &m.boostL})
        for (const auto& pp : g->pinPorts) add(pp.first, pp.second);
    out.timingPin = m.timingPin;
    out.slopePin = m.slopePin;
    out.modePin = m.modePin;
    if (m.dither) out.ditherPin = m.dither->pin;
    return out;
}

ModeStrapSelection mode_strap_selection(const json& peas, const CtasContext& ctx) {
    const json* ds = datasheet_of(controller_of(peas));
    const std::string p = kEl + "modePin";
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("modePin"))
        fail(CtasConversionReason::MissingDatasheetField, {p}, "the record states no electrical.modePin");
    const json& ms = ds->at("electrical").at("modePin");
    if (is_logic_mode_pin(ms))
        fail(CtasConversionReason::MissingDatasheetField, {p + ".sourceCurrent"}, "electrical.modePin is a logic pin, not a strapped one");
    if (!ms.contains("levels") || !ms.at("levels").is_array() || ms.at("levels").empty())
        fail(CtasConversionReason::MissingDatasheetField, {p + ".levels"}, "electrical.modePin states no levels");
    if (ctx.modeStrapResistance && ctx.modeStrapTie)
        fail(CtasConversionReason::InvalidCircuitValue, {"context.modeStrapResistance", "context.modeStrapTie"},
             "the circuit both straps the mode pin through a resistor and ties it to a rail");
    ModeStrapSelection out{};
    if (ctx.modeStrapResistance) {
        if (!(*ctx.modeStrapResistance > 0.0))
            fail(CtasConversionReason::InvalidCircuitValue, {"context.modeStrapResistance"}, "R_MODE must be > 0 ohm");
        if (!ms.contains("sourceCurrent"))
            fail(CtasConversionReason::MissingDatasheetField, {p + ".sourceCurrent"}, "electrical.modePin states no sourceCurrent");
        out.voltage = *ctx.modeStrapResistance * PEAS::resolve_dimensional_values(ms.at("sourceCurrent"));
    } else if (ctx.modeStrapTie) {
        if (*ctx.modeStrapTie == CtasContext::StrapTie::AnalogGround) out.voltage = 0.0;
        else {
            const json& el = ds->at("electrical");
            if (!el.contains("biasRegulator") || !el.at("biasRegulator").contains("regulationVoltage"))
                fail(CtasConversionReason::MissingDatasheetField, {kEl + "biasRegulator.regulationVoltage"},
                     "the mode pin is tied to the bias supply, and the record states no biasRegulator.regulationVoltage");
            out.voltage = PEAS::resolve_dimensional_values(el.at("biasRegulator").at("regulationVoltage"));
        }
    } else {
        fail(CtasConversionReason::MissingCircuitValue, {"context.modeStrapResistance", "context.modeStrapTie"},
             "the part's light-load and overload modes are set by the circuit's MODE strap, which was not supplied");
    }
    const json& lv = ms.at("levels");
    auto level = [&](size_t i, ModeStrapSelection::LightLoad& ll, ModeStrapSelection::Overload& ov) {
        const json& e = lv.at(i);
        const std::string lp = p + ".levels[" + std::to_string(i) + "]";
        const std::string l = e.value("lightLoad", ""), o = e.value("overload", "");
        if (l == "ccm") ll = ModeStrapSelection::LightLoad::Ccm;
        else if (l == "diodeEmulation") ll = ModeStrapSelection::LightLoad::DiodeEmulation;
        else fail(CtasConversionReason::InvalidDatasheetValue, {lp + ".lightLoad"}, "unknown modePin lightLoad '" + l + "'");
        if (o == "hiccup") ov = ModeStrapSelection::Overload::Hiccup;
        else if (o == "cycleByCycle") ov = ModeStrapSelection::Overload::CycleByCycle;
        else fail(CtasConversionReason::InvalidDatasheetValue, {lp + ".overload"}, "unknown modePin overload '" + o + "'");
    };
    // Each level i >= 1 (and a non-null first level) starts at its fromVoltage band [min, max] (a point when only one
    // value is printed).
    std::optional<size_t> below;   // the highest level whose band lies wholly below the voltage
    for (size_t i = 0; i < lv.size(); ++i) {
        const json& fv = lv.at(i).value("fromVoltage", json());
        if (fv.is_null()) {
            if (i != 0)
                fail(CtasConversionReason::InvalidDatasheetValue, {p + ".levels[" + std::to_string(i) + "].fromVoltage"},
                     "only the first modePin level may start from 0 V (fromVoltage null)");
            below = 0;
            continue;
        }
        const double lo = PEAS::resolve_dimensional_values(fv, PEAS::DimensionalValues::MINIMUM);
        const double hi = PEAS::resolve_dimensional_values(fv, PEAS::DimensionalValues::MAXIMUM);
        if (out.voltage > hi) { below = i; continue; }
        if (out.voltage >= lo) {
            // Inside the band: between level i - 1 and level i.
            if (i == 0)
                fail(CtasConversionReason::InvalidCircuitValue, {"context.modeStrapResistance", p + ".levels[0].fromVoltage"},
                     "the MODE voltage " + num(out.voltage) + " V lies inside the first printed level's band, below which no "
                     "level is printed");
            ModeStrapSelection::LightLoad l0, l1; ModeStrapSelection::Overload o0, o1;
            level(i - 1, l0, o0);
            level(i, l1, o1);
            if (l0 != l1)
                fail(CtasConversionReason::InvalidCircuitValue, {"context.modeStrapResistance", p + ".levels[" + std::to_string(i) + "].fromVoltage"},
                     "the MODE voltage " + num(out.voltage) + " V lies inside the tolerance band of a threshold between levels "
                     "that differ on light-load mode");
            out.lightLoad = l0;
            out.overload = o0 == o1 ? o0 : ModeStrapSelection::Overload::Ambiguous;
            return out;
        }
        break;   // below this level's band
    }
    if (!below)
        fail(CtasConversionReason::InvalidCircuitValue, {"context.modeStrapResistance", p + ".levels[0].fromVoltage"},
             "the MODE voltage " + num(out.voltage) + " V lies below the first printed level");
    level(*below, out.lightLoad, out.overload);
    return out;
}

void check_four_switch_operating_point(const json& peas, const CtasContext& ctx, double vin, double vout) {
    const FsbbModel m = parse_fsbb(peas);
    const std::optional<double> f = oscillator_frequency(peas, ctx);
    if (!f)
        fail(CtasConversionReason::Unsupported, {kEl + "oscillator.programming"},
             "a fourSwitchBuckBoost part needs a clock, and its oscillator is 'variable'");
    if (!(vin > 0.0) || !(vout > 0.0))
        fail(CtasConversionReason::InvalidCircuitValue, {"operatingPoint.inputVoltage", "operatingPoint.outputVoltage"},
             "the operating point's input and output voltages must be > 0");
    const double dead = (m.tHL + m.tLH) * *f;
    const std::vector<std::string> why{"operatingPoint.inputVoltage", "operatingPoint.outputVoltage",
                                       kEl + "gateDrive.deadTimes", kEl + "oscillator"};
    if (vin == vout)
        fail(CtasConversionReason::UnmodelledOperatingRegion, why,
             "V_IN = V_OUT = " + num(vin) + " V: the part runs its unprinted transition mode");
    if (vin > vout && vout / vin > 1.0 - dead)
        fail(CtasConversionReason::UnmodelledOperatingRegion, why,
             "buck duty " + num(vout / vin) + " exceeds 1 - (t_DT1 + t_DT2) f_SW = " + num(1.0 - dead) +
                 ": the part runs its unprinted transition mode");
    if (vin < vout && 1.0 - vin / vout < dead)
        fail(CtasConversionReason::UnmodelledOperatingRegion, why,
             "boost duty " + num(1.0 - vin / vout) + " is below (t_DT1 + t_DT2) f_SW = " + num(dead) +
                 ": the part runs its unprinted transition mode");
}

// ── converter ICs with integrated switches (ABT #3541, CTAS 83ccfde) ──────────────────────────────────────────────

namespace {
const std::string kSwPath = "electrical.integratedPowerStage.switches";

// datasheetInfo.electrical of a bound part, or nullptr.
const json* electrical_of(const json& ctrl) {
    const json* ds = datasheet_of(ctrl);
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").is_object()) return nullptr;
    return &ds->at("electrical");
}

// The CtasContext::vendorModelValues key of a quantity the law does not print.
std::string vendor_key(const Law& b, const char* quantity) {
    return std::string(b.part ? "controlLaw#" : "behavioral#") + quantity;
}

// A string field of a law / pin object; MissingBehavioralField naming path.k when absent.
std::string law_str(const json& o, const char* k, const std::string& path) {
    if (!o.contains(k) || !o.at(k).is_string() || o.at(k).get<std::string>().empty())
        fail(CtasConversionReason::MissingBehavioralField, {path + "." + k}, path + " states no " + k);
    return o.at(k).get<std::string>();
}
double law_positive(const json& o, const char* k, const std::string& path) {
    if (!o.contains(k) || !o.at(k).is_number())
        fail(CtasConversionReason::MissingBehavioralField, {path + "." + k}, path + " states no " + k);
    const double v = o.at(k).get<double>();
    if (!(v > 0.0))
        fail(CtasConversionReason::InvalidBehavioralValue, {path + "." + k}, path + "." + k + " must be > 0, is " + num(v));
    return v;
}

// R_DS(on) of one switch at the context's junction temperature (see integrated_switches).
double switch_on_resistance(const json& rows, const std::string& p, const CtasContext& ctx) {
    auto resolved = [&](const json& row, size_t j) {
        const std::string rp = p + ".onResistancePoints[" + std::to_string(j) + "].onResistance";
        if (!row.contains("onResistance"))
            fail(CtasConversionReason::MissingDatasheetField, {kDs + rp}, "the R_DS(on) row states no onResistance");
        const double r = PEAS::resolve_dimensional_values(row.at("onResistance"));
        if (!(r > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {kDs + rp}, "R_DS(on) must be > 0, is " + num(r));
        return r;
    };
    if (rows.size() == 1 && !rows.at(0).contains("junctionTemperature")) return resolved(rows.at(0), 0);
    if (!ctx.junctionTemperature)
        fail(CtasConversionReason::MissingCircuitValue, {"context.junctionTemperature"},
             "the R_DS(on) rows of " + p + " are printed at stated junction temperatures, and the context gives none");
    const double tj = *ctx.junctionTemperature;
    std::vector<std::pair<double, double>> pts;   // (Tj, R)
    for (size_t j = 0; j < rows.size(); ++j) {
        const json& row = rows.at(j);
        if (!row.contains("junctionTemperature") || !row.at("junctionTemperature").is_number())
            fail(CtasConversionReason::MissingDatasheetField,
                 {kDs + p + ".onResistancePoints[" + std::to_string(j) + "].junctionTemperature"},
                 "an R_DS(on) row among several states no junctionTemperature");
        pts.emplace_back(row.at("junctionTemperature").get<double>(), resolved(row, j));
    }
    std::sort(pts.begin(), pts.end());
    for (size_t j = 1; j < pts.size(); ++j)
        if (pts[j].first == pts[j - 1].first)
            fail(CtasConversionReason::Unsupported, {kDs + p + ".onResistancePoints"},
                 "two R_DS(on) rows at Tj = " + num(pts[j].first) + " degC (other conditions differ); which one "
                 "the circuit sees cannot be told");
    for (const auto& [t, r] : pts)
        if (t == tj) return r;
    for (size_t j = 1; j < pts.size(); ++j)
        if (pts[j - 1].first < tj && tj < pts[j].first) {
            const double f = (tj - pts[j - 1].first) / (pts[j].first - pts[j - 1].first);
            return pts[j - 1].second + f * (pts[j].second - pts[j - 1].second);
        }
    fail(CtasConversionReason::OutOfCurveRange, {kDs + p + ".onResistancePoints", "context.junctionTemperature"},
         "Tj = " + num(tj) + " degC lies outside the printed R_DS(on) rows of " + p + " (" + num(pts.front().first) +
             " .. " + num(pts.back().first) + " degC)");
}
}  // namespace

bool has_integrated_switches(const json& peas) {
    const json* el = electrical_of(controller_of(peas));
    return el && el->contains("integratedPowerStage") && el->at("integratedPowerStage").is_object()
           && el->at("integratedPowerStage").contains("switches")
           && el->at("integratedPowerStage").at("switches").is_array();
}

std::vector<IntegratedSwitchModel> integrated_switches(const json& peas, const CtasContext& ctx) {
    if (!has_integrated_switches(peas))
        fail(CtasConversionReason::MissingDatasheetField, {kDs + kSwPath},
             "the record lists no electrical.integratedPowerStage.switches");
    const json& sws = electrical_of(controller_of(peas))->at("integratedPowerStage").at("switches");
    std::vector<IntegratedSwitchModel> out;
    std::vector<std::string> missingOff;
    int mains = 0, syncs = 0;
    for (size_t i = 0; i < sws.size(); ++i) {
        const json& s = sws.at(i);
        const std::string p = kSwPath + "[" + std::to_string(i) + "]";
        const std::string fp = kDs + p;
        IntegratedSwitchModel m;
        const std::string role = s.contains("role") && s.at("role").is_string() ? s.at("role").get<std::string>() : "";
        if (role == "main") { m.role = IntegratedSwitchModel::Role::Main; ++mains; }
        else if (role == "synchronous") { m.role = IntegratedSwitchModel::Role::Synchronous; ++syncs; }
        else if (role == "clamp") m.role = IntegratedSwitchModel::Role::Clamp;
        // Ruling 251: a resonant half-bridge drives both switches in turn; no leaf models that stage. Refused, typed, never
        // lowered as a main switch with a rectifier.
        else if (role == "halfBridgeHigh" || role == "halfBridgeLow")
            fail(CtasConversionReason::Unsupported, {fp + ".role"},
                 "a half-bridge switch (role '" + role + "') is not lowered yet");
        else fail(CtasConversionReason::InvalidDatasheetValue, {fp + ".role"},
                  "switch role '" + role + "' is not main / synchronous / clamp / halfBridgeHigh / halfBridgeLow");
        // Ruling 216: the clamp role is in the schema; its leaf (the clamp switch on its own input pulse, ending it at its
        // own peak limit) is separate work. Refused, typed, never lowered as a synchronous rectifier.
        if (m.role == IntegratedSwitchModel::Role::Clamp)
            fail(CtasConversionReason::Unsupported, {fp + ".role"},
                 "an active-clamp switch (role 'clamp') is not lowered yet");
        if (s.contains("converterChannel") && !(s.at("converterChannel").is_number_integer() && s.at("converterChannel").get<int>() == 1))
            fail(CtasConversionReason::Unsupported, {fp + ".converterChannel"},
                 "only a single-channel power stage (converterChannel 1) is lowered");
        // Ruling 216: a semiconductorRef may stand beside the printed rows; the lowering reads the rows (CTAS never reads
        // another module's record). A ref with no rows leaves nothing here to lower from.
        if (s.contains("semiconductorRef")
            && !(s.contains("onResistancePoints") && s.at("onResistancePoints").is_array() && !s.at("onResistancePoints").empty()))
            fail(CtasConversionReason::Unsupported, {fp + ".semiconductorRef"},
                 "a switch characterised only by a semiconductorRef (no onResistancePoints) is not lowered (the SAS "
                 "record is not read here)");
        if (s.contains("inputPin")) {
            if (!s.at("inputPin").is_string() || s.at("inputPin").get<std::string>().empty())
                fail(CtasConversionReason::InvalidDatasheetValue, {fp + ".inputPin"}, p + ".inputPin is not a pin name");
            m.inputPin = s.at("inputPin").get<std::string>();
        }
        for (const char* k : {"drainPin", "sourcePin"})
            if (!s.contains(k) || !s.at(k).is_string())
                fail(CtasConversionReason::MissingDatasheetField, {fp + "." + k}, p + " states no " + k);
        m.drainPin = s.at("drainPin").get<std::string>();
        m.sourcePin = s.at("sourcePin").get<std::string>();
        m.drainPort = "sw" + std::to_string(i) + "D";
        m.sourcePort = "sw" + std::to_string(i) + "S";
        if (!s.contains("onResistancePoints") || !s.at("onResistancePoints").is_array() || s.at("onResistancePoints").empty())
            fail(CtasConversionReason::MissingDatasheetField, {fp + ".onResistancePoints"}, p + " prints no R_DS(on)");
        m.onResistance = switch_on_resistance(s.at("onResistancePoints"), p, ctx);
        if (s.contains("offStateLeakage")) {
            const json& lk = s.at("offStateLeakage");
            const double ilk = PEAS::resolve_dimensional_values(lk.at("current"));
            const double vlk = lk.at("voltage").get<double>();
            if (!(ilk > 0.0) || !(vlk > 0.0))
                fail(CtasConversionReason::InvalidDatasheetValue, {fp + ".offStateLeakage"},
                     "offStateLeakage current and voltage must be > 0 (" + num(ilk) + " A at " + num(vlk) + " V)");
            m.offResistance = vlk / ilk;
            m.offResistanceSource = "offStateLeakage";
        } else {
            const std::string key = p + "#offStateResistance";
            const auto it = ctx.vendorModelValues.find(key);
            if (it == ctx.vendorModelValues.end()) {
                missingOff.push_back(key);
            } else {
                if (!(it->second > 0.0))
                    fail(CtasConversionReason::InvalidDatasheetValue, {key},
                         "the staged vendor-model off-state resistance must be > 0, is " + num(it->second));
                m.offResistance = it->second;
                m.offResistanceSource = "vendorModel";
            }
        }
        if (s.contains("currentLimits")) {
            std::set<std::string> seen;
            for (size_t j = 0; j < s.at("currentLimits").size(); ++j) {
                const json& cl = s.at("currentLimits").at(j);
                const std::string cp = fp + ".currentLimits[" + std::to_string(j) + "]";
                const std::string kind = cl.at("kind").get<std::string>();
                if (!seen.insert(kind).second)
                    fail(CtasConversionReason::Unsupported, {cp},
                         "more than one '" + kind + "' current limit on " + p + "; which one applies cannot be told");
                // peak on main (ends the on-time) or clamp (ends that switch's own pulse); the others on synchronous.
                const bool peakRole = m.role != IntegratedSwitchModel::Role::Synchronous;
                if ((kind == "peak") != peakRole)
                    fail(CtasConversionReason::InvalidDatasheetValue, {cp + ".kind"},
                         "a '" + kind + "' limit on a " + role + " switch (peak is on main / clamp; valley / negative / "
                         "zeroCross on synchronous)");
                const double v = PEAS::resolve_dimensional_values(cl.at("current"));
                if (kind == "peak") m.peak = v;
                else if (kind == "valley") m.valley = v;
                else if (kind == "negative") m.negative = v;
                else if (kind == "zeroCross") m.zeroCross = v;
                else fail(CtasConversionReason::Unsupported, {cp + ".kind"}, "unknown current-limit kind '" + kind + "'");
            }
        }
        out.push_back(m);
    }
    if (mains != 1 || syncs > 1)
        fail(CtasConversionReason::InvalidDatasheetValue, {kDs + kSwPath},
             "a single-channel power stage has exactly one main and at most one synchronous switch (" +
                 std::to_string(mains) + " / " + std::to_string(syncs) + ")");
    if (!missingOff.empty())
        fail(CtasConversionReason::VendorModelValueNotStored, missingOff,
             "the off-state resistance of " + joined(missingOff) + " is not printed (no offStateLeakage), and no "
             "vendor-model value is staged for it");
    return out;
}

std::vector<std::pair<std::string, std::string>> integrated_pin_ports(const json& peas) {
    std::vector<std::pair<std::string, std::string>> out;
    if (!has_integrated_switches(peas)) return out;
    const json& ctrl = controller_of(peas);
    const json& sws = electrical_of(ctrl)->at("integratedPowerStage").at("switches");
    for (size_t i = 0; i < sws.size(); ++i) {
        const std::string fp = kDs + kSwPath + "[" + std::to_string(i) + "]";
        for (const auto& [k, suffix] : {std::pair<const char*, const char*>{"drainPin", "D"}, {"sourcePin", "S"}}) {
            if (!sws.at(i).contains(k) || !sws.at(i).at(k).is_string())
                fail(CtasConversionReason::MissingDatasheetField, {fp + "." + k}, fp + " states no " + k);
            out.emplace_back(sws.at(i).at(k).get<std::string>(), "sw" + std::to_string(i) + suffix);
        }
    }
    const std::optional<Law> b = law_of(ctrl);
    if (b && b->contains("onTimeLaw")) {
        const json& l = b->at("onTimeLaw");
        const std::string form = law_str(l, "form", b->field("onTimeLaw"));
        const bool vOut = form == "outputOverInput" || form == "outputOverInputAtSwitchingFrequency";
        if (form == "inverseInput" || vOut)
            out.emplace_back(law_str(l, "inputPin", b->field("onTimeLaw")), "tonIn");
        // outputVoltageFrom 'regulationSetpoint': V_OUT comes from the context, no pin is read (ruling 216).
        if (vOut && !l.contains("outputVoltageFrom"))
            out.emplace_back(law_str(l, "outputPin", b->field("onTimeLaw")), "tonOut");
    }
    if (b && b->contains("offTimeLaw")) {
        const json& l = b->at("offTimeLaw");
        out.emplace_back(law_str(l, "inputPin", b->field("offTimeLaw")), "offIn");
        out.emplace_back(law_str(l, "outputPin", b->field("offTimeLaw")), "offOut");
    }
    return out;
}

std::optional<LawProgramming> law_programming(const json& peas) {
    const std::optional<Law> b = law_of(controller_of(peas));
    if (!b) return std::nullopt;
    if (b->contains("onTimeLaw")) {
        const json& l = b->at("onTimeLaw");
        if (law_str(l, "form", b->field("onTimeLaw")) != "inverseInput") return std::nullopt;
        return LawProgramming{law_str(l, "programmingPin", b->field("onTimeLaw")),
                              law_str(l, "inputPin", b->field("onTimeLaw"))};
    }
    if (b->contains("offTimeLaw"))
        return LawProgramming{law_str(b->at("offTimeLaw"), "programmingPin", b->field("offTimeLaw")), ""};
    return std::nullopt;
}

namespace {
bool is_cot_part_form(const Law& b) {
    return b.contains("controlScheme") && b.at("controlScheme") == "constantOnTime" && b.contains("onTimeLaw");
}
}  // namespace

FeedbackInput feedback_input(const json& peas) {
    const json& ctrl = controller_of(peas);
    const std::optional<Law> b = law_of(ctrl);
    if (b && is_cot_part_form(*b)) {
        if (!b->contains("feedbackReference"))
            fail(CtasConversionReason::MissingBehavioralField, {b->field("feedbackReference")},
                 "a constant-on-time part form states no feedbackReference");
        const std::string fr = b->at("feedbackReference").get<std::string>();
        if (fr == "internal") return FeedbackInput::Comparator;
        fail(CtasConversionReason::Unsupported, {b->field("feedbackReference")},
             "a constant-on-time part comparing FB with its error amplifier's output (feedbackReference '" + fr +
                 "') is not modelled");
    }
    // A converter IC (integrated switches / internal sense) with no compensation pin has its compensation inside,
    // unprinted. Other parts keep the pre-ABT #3541 behaviour (the caller's own pin checks).
    if (has_integrated_switches(peas) || (b && uses_internal_sense(*b))) {
        const json* ds = datasheet_of(ctrl);
        bool comp = false;
        if (ds && ds->contains("pins") && ds->at("pins").is_array())
            for (const auto& p : ds->at("pins"))
                if (p.contains("function") && p.at("function") == "compensation") comp = true;
        if (!comp)
            fail(CtasConversionReason::VendorModelValueNotStored, {"electrical.errorAmplifier#internalCompensation"},
                 "the part's error amplifier is compensated internally (no compensation pin), and the datasheet does "
                 "not print that network");
    }
    return FeedbackInput::ErrorAmplifier;
}

std::optional<std::string> fixed_output_sense_pin(const json& peas) {
    const json* el = electrical_of(controller_of(peas));
    if (!el || !el->contains("fixedOutput")) return std::nullopt;
    const json& fo = el->at("fixedOutput");
    if (!fo.contains("sensePin") || !fo.at("sensePin").is_string())
        fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.fixedOutput.sensePin"},
             "electrical.fixedOutput states no sensePin");
    return fo.at("sensePin").get<std::string>();
}

// ── configuration pins (electrical.configurationPins, Alf ruling 218, 2026-12-23) ──
namespace {
const std::string kCfg = kDs + "electrical.configurationPins";

std::string strap_key(const std::string& pin) { return "context.configurationStraps[" + pin + "]"; }

const char* strap_kind_name(ConfigurationStrap::Kind k) {
    switch (k) {
    case ConfigurationStrap::Kind::TiedLow: return "tiedLow";
    case ConfigurationStrap::Kind::TiedHigh: return "tiedHigh";
    case ConfigurationStrap::Kind::ResistorToGround: return "resistorToGround";
    case ConfigurationStrap::Kind::Open: return "open";
    }
    return "";
}

const json* configuration_pins_block(const json& peas) {
    const json* el = electrical_of(controller_of(peas));
    if (!el || !el->contains("configurationPins")) return nullptr;
    if (!el->at("configurationPins").is_array())
        fail(CtasConversionReason::InvalidDatasheetValue, {kCfg}, "electrical.configurationPins is not an array");
    return &el->at("configurationPins");
}
}  // namespace

std::vector<std::string> configuration_pins(const json& peas) {
    std::vector<std::string> out;
    const json* cps = configuration_pins_block(peas);
    if (!cps) return out;
    for (size_t i = 0; i < cps->size(); ++i)
        out.push_back(law_str(cps->at(i), "pin", kCfg + "[" + std::to_string(i) + "]"));
    return out;
}

ConfigurationSelection selected_configuration_setting(const json& peas, const CtasContext& ctx, const std::string& pin) {
    const json* cps = configuration_pins_block(peas);
    if (!cps)
        fail(CtasConversionReason::MissingDatasheetField, {kCfg}, "the record states no electrical.configurationPins");
    std::optional<size_t> pi;
    for (size_t i = 0; i < cps->size(); ++i) {
        if (cps->at(i).value("pin", json()) != pin) continue;
        if (pi)
            fail(CtasConversionReason::InvalidDatasheetValue, {kCfg + "[" + std::to_string(*pi) + "].pin",
                                                               kCfg + "[" + std::to_string(i) + "].pin"},
                 "configuration pin '" + pin + "' is listed twice");
        pi = i;
    }
    if (!pi)
        fail(CtasConversionReason::MissingDatasheetField, {kCfg + "[pin=" + pin + "]"},
             "electrical.configurationPins lists no pin '" + pin + "'");
    const std::string pp = kCfg + "[" + std::to_string(*pi) + "]";
    const json& block = cps->at(*pi);
    const auto it = ctx.configurationStraps.find(pin);
    if (it == ctx.configurationStraps.end())
        fail(CtasConversionReason::MissingCircuitValue, {strap_key(pin)},
             "configuration pin '" + pin + "' selects a printed row by its strap, and the circuit gave none");
    const ConfigurationStrap& s = it->second;
    const bool resistor = s.kind == ConfigurationStrap::Kind::ResistorToGround;
    if (resistor && !s.resistance)
        fail(CtasConversionReason::MissingCircuitValue, {strap_key(pin) + ".resistance"},
             "the strap of '" + pin + "' is a resistor to ground, and the circuit gave no resistance");
    if (resistor && !(*s.resistance > 0.0 && std::isfinite(*s.resistance)))
        fail(CtasConversionReason::InvalidCircuitValue, {strap_key(pin) + ".resistance"},
             "the strap resistor of '" + pin + "' must be > 0 ohm, is " + num(*s.resistance));
    if (!resistor && s.resistance)
        fail(CtasConversionReason::InvalidCircuitValue, {strap_key(pin) + ".resistance"},
             "the strap of '" + pin + "' is not a resistor, and the circuit gave it a resistance");
    if (!block.contains("settings") || !block.at("settings").is_array())
        fail(CtasConversionReason::MissingDatasheetField, {pp + ".settings"}, pp + " states no settings");
    const json& settings = block.at("settings");
    std::vector<size_t> hits;
    for (size_t j = 0; j < settings.size(); ++j) {
        const std::string sp = pp + ".settings[" + std::to_string(j) + "].strap";
        const json& row = settings.at(j);
        if (!row.contains("strap") || !row.at("strap").is_object())
            fail(CtasConversionReason::MissingDatasheetField, {sp}, sp + " is absent");
        const json& st = row.at("strap");
        if (law_str(st, "kind", sp) != strap_kind_name(s.kind)) continue;
        if (!resistor) { hits.push_back(j); continue; }
        if (!st.contains("resistance") || !st.at("resistance").is_object())
            fail(CtasConversionReason::MissingDatasheetField, {sp + ".resistance"}, sp + " states no resistance");
        const json& r = st.at("resistance");
        double lo = 0.0, hi = 0.0;
        if (r.contains("minimum") && r.contains("maximum")) {
            lo = r.at("minimum").get<double>();
            hi = r.at("maximum").get<double>();
        } else if (r.contains("nominal")) {
            const double nom = r.at("nominal").get<double>();
            lo = hi = nom;
            if (block.contains("resistanceTolerance")) {
                const json& tol = block.at("resistanceTolerance");
                for (const char* k : {"minimum", "maximum"})
                    if (!tol.contains(k) || !tol.at(k).is_number())
                        fail(CtasConversionReason::MissingDatasheetField, {pp + ".resistanceTolerance." + k},
                             "the decode window of '" + pin + "' needs both bounds of resistanceTolerance");
                lo = nom * (1.0 + tol.at("minimum").get<double>());
                hi = nom * (1.0 + tol.at("maximum").get<double>());
            }
        } else {
            fail(CtasConversionReason::MissingDatasheetField, {sp + ".resistance.nominal"},
                 sp + ".resistance states neither a nominal nor a printed range");
        }
        if (!(lo <= hi))
            fail(CtasConversionReason::InvalidDatasheetValue, {sp + ".resistance"}, sp + " decodes an empty window");
        if (*s.resistance >= lo && *s.resistance <= hi) hits.push_back(j);
    }
    if (hits.empty())
        fail(CtasConversionReason::StrapNotListed, {strap_key(pin), pp + ".settings"},
             "the strap of '" + pin + "' (" + strap_kind_name(s.kind) + (resistor ? " " + num(*s.resistance) + " ohm" : "") +
                 ") matches no printed row");
    if (hits.size() > 1) {
        std::vector<std::string> m;
        for (size_t j : hits) m.push_back(pp + ".settings[" + std::to_string(j) + "].strap");
        fail(CtasConversionReason::AmbiguousStrap, m, "the strap of '" + pin + "' matches " +
                                                          std::to_string(hits.size()) + " printed rows");
    }
    return ConfigurationSelection{*pi, hits.front()};
}

namespace {
// What the selected rows of all configuration pins set, for the attributes the lowering reads. Each attribute is set by
// at most one pin (Unsupported when two rows of different pins state it). A VSET row (feedbackSource internalDivider)
// is Unsupported until a design needs it (ruling 218). Empty when the record states no configuration pins.
struct ConfiguredAttribute { std::string pin, rowPath; const json* value = nullptr; };
struct SelectedConfiguration {
    std::optional<ConfiguredAttribute> switchingFrequency, onTimeLaw, lightLoad;
};
SelectedConfiguration selected_configuration(const json& peas, const CtasContext& ctx) {
    SelectedConfiguration out;
    const std::vector<std::string> pins = configuration_pins(peas);
    for (const auto& [k, strap] : ctx.configurationStraps)
        if (std::find(pins.begin(), pins.end(), k) == pins.end())
            fail(CtasConversionReason::InvalidCircuitValue, {strap_key(k)},
                 "the context straps '" + k + "', which is not a configuration pin of the record");
    for (const auto& pin : pins) {
        const ConfigurationSelection sel = selected_configuration_setting(peas, ctx, pin);
        const std::string rp = kCfg + "[" + std::to_string(sel.pin) + "].settings[" + std::to_string(sel.setting) + "]";
        const json& row = configuration_pins_block(peas)->at(sel.pin).at("settings").at(sel.setting);
        if (row.contains("feedbackSource") && row.at("feedbackSource") != "externalDivider")
            fail(CtasConversionReason::Unsupported, {rp + ".feedbackSource"},
                 "the strap of '" + pin + "' selects feedback from an internal divider (VSET), which is not modelled");
        for (auto [key, slot] : {std::pair<const char*, std::optional<ConfiguredAttribute>*>{"switchingFrequency", &out.switchingFrequency},
                                 {"onTimeLaw", &out.onTimeLaw}, {"lightLoad", &out.lightLoad}}) {
            if (!row.contains(key)) continue;
            if (*slot)
                fail(CtasConversionReason::Unsupported, {(*slot)->rowPath + "." + key, rp + "." + key},
                     "two configuration pins set " + std::string(key));
            *slot = ConfiguredAttribute{pin, rp, &row.at(key)};
        }
    }
    return out;
}

// The on-time law in force: the selected row's onTimeLaw when it states one, else controlLaw.onTimeLaw. A row's law
// must read the same pins as the part's (the leaf's tonIn / tonOut ports are bound from the part law by
// integrated_pin_ports): Unsupported otherwise.
struct OnTimeLawInForce { const json* law; std::string path; };
OnTimeLawInForce on_time_law_in_force(const Law& b, const SelectedConfiguration& cfg) {
    if (!cfg.onTimeLaw) return {&b.at("onTimeLaw"), b.field("onTimeLaw")};
    const json& row = *cfg.onTimeLaw->value;
    const json& part = b.at("onTimeLaw");
    const std::string rp = cfg.onTimeLaw->rowPath + ".onTimeLaw";
    for (const char* k : {"inputPin", "outputPin", "programmingPin", "outputVoltageFrom"})
        if (row.value(k, json()) != part.value(k, json()))
            fail(CtasConversionReason::Unsupported, {rp + "." + k, b.field(std::string("onTimeLaw.") + k)},
                 "the selected configuration row's on-time law reads " + std::string(k) +
                     " differently from the part's law, whose pins the leaf's ports are bound to");
    return {&row, rp};
}

double law_resistance(const CtasContext& ctx, const std::string& law) {
    if (!ctx.lawProgrammingResistance)
        fail(CtasConversionReason::MissingCircuitValue, {"context.lawProgrammingResistance"},
             law + " reads the resistor on its programmingPin, and the context gives none");
    if (!(*ctx.lawProgrammingResistance > 0.0))
        fail(CtasConversionReason::InvalidCircuitValue, {"context.lawProgrammingResistance"},
             "the programming resistor of " + law + " must be > 0 ohm, is " + num(*ctx.lawProgrammingResistance));
    return *ctx.lawProgrammingResistance;
}

// The V_OUT of an outputOverInput / outputOverInputAtSwitchingFrequency law (ruling 216): nullopt when it is the voltage
// of the law's outputPin (the leaf reads it on tonOut); the circuit's regulated output (context.regulatedOutputVoltage)
// for outputVoltageFrom 'regulationSetpoint'.
std::optional<double> law_output_setpoint(const json& l, const std::string& lp, const CtasContext& ctx) {
    const bool pin = l.contains("outputPin"), from = l.contains("outputVoltageFrom");
    if (pin && from)
        fail(CtasConversionReason::InvalidDatasheetValue, {lp + ".outputPin", lp + ".outputVoltageFrom"},
             lp + " states both an outputPin and outputVoltageFrom");
    if (pin) { law_str(l, "outputPin", lp); return std::nullopt; }
    if (!from) fail(CtasConversionReason::MissingBehavioralField, {lp + ".outputPin"}, lp + " states no outputPin");
    const std::string src = l.at("outputVoltageFrom").is_string() ? l.at("outputVoltageFrom").get<std::string>() : "";
    if (src != "regulationSetpoint")
        fail(CtasConversionReason::Unsupported, {lp + ".outputVoltageFrom"}, "unknown outputVoltageFrom '" + src + "'");
    if (!ctx.regulatedOutputVoltage)
        fail(CtasConversionReason::MissingCircuitValue, {"context.regulatedOutputVoltage"},
             lp + " reads V_OUT from the circuit's regulation setpoint, and the context gives none");
    if (!(*ctx.regulatedOutputVoltage > 0.0) || !std::isfinite(*ctx.regulatedOutputVoltage))
        fail(CtasConversionReason::InvalidCircuitValue, {"context.regulatedOutputVoltage"},
             "the regulated output voltage must be > 0 V, is " + num(*ctx.regulatedOutputVoltage));
    return *ctx.regulatedOutputVoltage;
}

// f_SW of an outputOverInputAtSwitchingFrequency law (ruling 216): the part's fixed oscillator, i.e.
// electrical.oscillator.fixedFrequency or the fixedFrequency of the pinSelection setting context.oscillatorSelectTie
// selects; or the switchingFrequency of the selected configuration row (ruling 218). MissingDatasheetField without an
// oscillator; Unsupported for one that is not 'fixed'.
double law_clock_frequency(const json& peas, const CtasContext& ctx, const std::string& lp,
                           const SelectedConfiguration& cfg) {
    const json* ds = datasheet_of(controller_of(peas));
    const std::string op = kDs + "electrical.oscillator";
    if (cfg.switchingFrequency) {
        // The selected configuration row's printed f_SW (ruling 218). "Up to" (a maximum only) is never an operating
        // frequency: such a row needs its own onTimeLaw.
        const std::string fp = cfg.switchingFrequency->rowPath + ".switchingFrequency";
        const json& f = *cfg.switchingFrequency->value;
        if (ds && ds->contains("electrical") && ds->at("electrical").contains("oscillator") &&
            ds->at("electrical").at("oscillator").value("programming", json()) == "fixed")
            fail(CtasConversionReason::InvalidDatasheetValue, {op + ".programming", fp},
                 "both a fixed oscillator and the selected configuration row state the switching frequency");
        if (!f.is_object() || !(f.contains("nominal") || (f.contains("minimum") && f.contains("maximum"))))
            fail(CtasConversionReason::MissingDatasheetField, {cfg.switchingFrequency->rowPath + ".onTimeLaw"},
                 lp + " runs at the selected row's f_SW, which is printed only as a bound; the row states no on-time law");
        const double fsw = PEAS::resolve_dimensional_values(f);
        if (!(fsw > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue, {fp}, "the selected row's switching frequency must be > 0");
        return fsw;
    }
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("oscillator"))
        fail(CtasConversionReason::MissingDatasheetField, {op},
             lp + " runs at the part's switching frequency, and the record states no electrical.oscillator");
    const json& osc = ds->at("electrical").at("oscillator");
    if (osc.value("programming", json()) != "fixed")
        fail(CtasConversionReason::Unsupported, {op + ".programming"},
             lp + " runs at a fixed switching frequency; an oscillator programmed otherwise is not lowered with it");
    const std::optional<ClockFrequency> c = oscillator_clock(peas, ctx);
    if (!c || !(c->frequency > 0.0))
        fail(CtasConversionReason::InvalidDatasheetValue, {op + ".fixedFrequency"}, "the fixed switching frequency must be > 0");
    return c->frequency;
}
}  // namespace

std::optional<double> steady_state_switching_frequency(const json& peas, const CtasContext& ctx,
                                                       double vin, double vout) {
    const std::optional<Law> b = law_of(controller_of(peas));
    if (!b || !b->contains("controlScheme")) return std::nullopt;
    const std::string scheme = b->at("controlScheme").get<std::string>();
    const bool cot = is_cot_part_form(*b);
    const bool cofft = scheme == "constantOffTime" && b->contains("offTimeLaw");
    if (!cot && !cofft) return std::nullopt;
    if (!(vin > 0.0) || !(vout > 0.0))
        fail(CtasConversionReason::InvalidCircuitValue, {"inputVoltage", "outputVoltage"},
             "the steady-state frequency of the part's law needs positive input / output voltages (" + num(vin) +
                 " V, " + num(vout) + " V)");
    if (cot) {
        if (!(vout < vin))
            fail(CtasConversionReason::InvalidCircuitValue, {"inputVoltage", "outputVoltage"},
                 "a constant-on-time buck needs V_out < V_in (" + num(vout) + " V, " + num(vin) + " V)");
        const SelectedConfiguration cfg = selected_configuration(peas, ctx);
        const OnTimeLawInForce in = on_time_law_in_force(*b, cfg);
        const json& l = *in.law;
        const std::string& lp = in.path;
        const std::string form = law_str(l, "form", lp);
        if (form == "inverseInput")
            return vout / (law_positive(l, "k", lp) * law_resistance(ctx, lp));
        if (form == "outputOverInput") return 1.0 / law_positive(l, "k", lp);
        if (form == "outputOverInputAtSwitchingFrequency") return law_clock_frequency(peas, ctx, lp, cfg);
        if (form == "inputOverHeadroom") return vout * (vin - vout) / (law_positive(l, "k", lp) * vin * vin);
        if (form == "fixed") {
            const double ton = PEAS::resolve_dimensional_values(l.at("onTime"));
            if (!(ton > 0.0))
                fail(CtasConversionReason::InvalidBehavioralValue, {lp + ".onTime"}, lp + ".onTime must be > 0, is " + num(ton));
            return vout / (vin * ton);
        }
        fail(CtasConversionReason::Unsupported, {lp + ".form"}, "unknown onTimeLaw form '" + form + "'");
    }
    if (!(vout > vin))
        fail(CtasConversionReason::InvalidCircuitValue, {"inputVoltage", "outputVoltage"},
             "a constant-off-time boost needs V_out > V_in (" + num(vout) + " V, " + num(vin) + " V)");
    const json& l = b->at("offTimeLaw");
    const std::string lp = b->field("offTimeLaw");
    const std::string form = law_str(l, "form", lp);
    if (form != "boostFrequencyResistor")
        fail(CtasConversionReason::Unsupported, {lp + ".form"}, "unknown offTimeLaw form '" + form + "'");
    const double k = law_positive(l, "k", lp), c = law_positive(l, "capacitance", lp);
    if (!l.contains("delay") || !l.at("delay").is_number())
        fail(CtasConversionReason::MissingBehavioralField, {lp + ".delay"}, lp + " states no delay");
    const double toff = c * law_resistance(ctx, lp) / k * vin / vout + l.at("delay").get<double>();
    return (vin / vout) / toff;
}

namespace {
// Builds a leaf as named nets in first-use order (the order connections are emitted in).
struct IcLeafNets {
    json comps = json::array();
    std::vector<std::string> order;
    std::map<std::string, json> nets;
    void add(const std::string& n, json data) { comps.push_back(json{{"name", n}, {"data", std::move(data)}}); }
    void link(const std::string& net, const std::string& c, const std::string& pin) {
        endpoint(net, json{{"component", c}, {"pin", pin}});
    }
    void port(const std::string& net) {   // idempotent: a port joins its net once
        if (nets.count(net))
            for (const auto& e : nets.at(net))
                if (e.contains("port") && e.at("port") == net) return;
        endpoint(net, json{{"port", net}});
    }
    void endpoint(const std::string& net, json ep) {
        if (!nets.count(net)) { order.push_back(net); nets[net] = json::array(); }
        nets[net].push_back(std::move(ep));
    }
    json leaf(const std::string& name, const std::vector<std::string>& ports) const {
        json l; l["name"] = name;
        l["ports"] = json::array();
        for (const auto& p : ports) l["ports"].push_back(json{{"name", p}});
        l["components"] = comps;
        l["connections"] = json::array();
        for (const auto& n : order) l["connections"].push_back(json{{"name", n}, {"endpoints", nets.at(n)}});
        return l;
    }
};

// A timer's state: a 1 F capacitor (normalisation: its voltage integrates the injected current in A as V/s). A real
// capacitor, not a behavioral charge element: ngspice realises nature 'charge' as B I=ddt(...), whose ddt() is an
// explicit finite difference with a constant-0 Jacobian entry, so a timer node fed only by a current source (the
// on-time ramp while q is high) is singular (ngspice: singular matrix at the timer node).
json timer_state_atom() { return capacitor_atom(1.0); }

// The integrated power stage on the latch state q (net "q", 0 / 1 logic, SPICE ground "0"). Adds the switch ports.
// Returns whether the peak (net "pk") and valley (net "vly") comparators exist.
struct SwitchStage { bool peak = false, valley = false; std::vector<std::string> ports; };
SwitchStage add_switch_stage(IcLeafNets& L, const std::vector<IntegratedSwitchModel>& sws, const json& el,
                             const CtasContext& ctx, double w,
                             std::optional<CtasContext::LightLoadMode> configuredLightLoad = std::nullopt) {
    SwitchStage st;
    const IntegratedSwitchModel* main = nullptr;
    const IntegratedSwitchModel* sync = nullptr;
    for (const auto& s : sws) {
        switch (s.role) {
        case IntegratedSwitchModel::Role::Main: main = &s; break;
        case IntegratedSwitchModel::Role::Synchronous: sync = &s; break;
        case IntegratedSwitchModel::Role::Clamp:   // integrated_switches refuses it first; never lowered as a rectifier
            fail(CtasConversionReason::Unsupported, {kDs + kSwPath + "[clamp].role"},
                 "an active-clamp switch (role 'clamp') is not lowered yet");
        }
    }
    // Diode-emulation / negative-limit threshold of the synchronous switch, signed in its conduction direction.
    std::optional<double> thr;
    if (sync) {
        // A configuration row's lightLoad (ruling 218) selects the mode as a logic mode pin's level does.
        const bool logicPin = el.contains("modePin") && is_logic_mode_pin(el.at("modePin"));
        if (configuredLightLoad && el.contains("modePin"))
            fail(CtasConversionReason::Unsupported, {kDs + "electrical.modePin", kCfg},
                 "both electrical.modePin and a configuration pin select the light-load mode");
        if (configuredLightLoad || logicPin) {
            const CtasContext::LightLoadMode mode = configuredLightLoad ? *configuredLightLoad : selected_light_load(el, ctx);
            if (mode == CtasContext::LightLoadMode::AutoLightLoad) {
                if (!sync->zeroCross)
                    fail(CtasConversionReason::MissingDatasheetField,
                         {kDs + kSwPath + "[synchronous].currentLimits[zeroCross]"},
                         "auto light-load mode turns the synchronous switch off at its zero-cross limit, which the "
                         "record does not print");
                thr = *sync->zeroCross;
            } else if (sync->negative) {
                thr = -std::abs(*sync->negative);
            }
        } else if (sync->zeroCross) {
            thr = *sync->zeroCross;
        } else if (sync->negative) {
            thr = -std::abs(*sync->negative);
        }
    }
    for (const auto* s : {main, sync}) {
        if (!s) continue;
        const bool isMain = s == main;
        const std::string n = isMain ? "SwM" : "SwS";
        L.add(n, controlled_i_atom("d", "s", "v(d,s)*(v(g,ref)/(" + num(s->onResistance) + ")+(1-v(g,ref))/(" +
                                                 num(s->offResistance) + "))"));
        L.port(s->drainPort); L.link(s->drainPort, n, "d");
        L.port(s->sourcePort); L.link(s->sourcePort, n, "s");
        L.link(isMain ? "q" : "qs", n, "g");
        L.link("0", n, "ref");
        st.ports.push_back(s->drainPort);
        st.ports.push_back(s->sourcePort);
    }
    if (sync) {
        L.add("Qs", controlled_v_atom(thr ? "(1-v(q,ref))*(1-v(z,ref))" : "(1-v(q,ref))"));
        L.link("qs", "Qs", "out"); L.link("q", "Qs", "q"); L.link("0", "Qs", "ref");
        if (thr) {
            L.link("z", "Qs", "z");
            L.add("ZSet", controlled_v_atom(smooth_step("((" + num(*thr * sync->onResistance) + ")-v(s,d))", w)));
            L.link(sync->sourcePort, "ZSet", "s"); L.link(sync->drainPort, "ZSet", "d");
            L.link("zSet", "ZSet", "out"); L.link("0", "ZSet", "ref");
            L.add("Z", latch_atom(0.5, 0.5, 1.0, 0.0, "reset"));
            L.link("zSet", "Z", "setPlus"); L.link("0", "Z", "setMinus");
            L.link("q", "Z", "resetPlus"); L.link("0", "Z", "resetMinus");
            L.link("z", "Z", "outPlus"); L.link("0", "Z", "outMinus");
        }
        if (sync->valley) {
            L.add("Vly", controlled_v_atom(smooth_step("(v(s,d)*v(g,ref)-(" + num(*sync->valley * sync->onResistance) + "))", w)));
            L.link(sync->sourcePort, "Vly", "s"); L.link(sync->drainPort, "Vly", "d");
            L.link("qs", "Vly", "g"); L.link("vly", "Vly", "out"); L.link("0", "Vly", "ref");
            st.valley = true;
        }
    }
    if (main->peak) {
        // The peak limit reads the main switch's ON-state current, v(d,s) / R_DS(on). While q rises the complementary
        // switches overlap (no dead time, no body diodes: neither is printed), and the overlap's shoot-through current
        // (up to V_in / (R_main + R_sync)) is an artefact of the 0/1 logic's finite transition, not the inductor
        // current: read through it, the limit would end every on-time as it starts. So the comparator is enabled by
        // a state En that sets once q has risen to within w of 1 and clears only when q is back within w of 0. It
        // stays enabled while q FALLS, so a trip holds the reset (the falling overlap keeps the switch current above
        // the limit) until the minimum off-time one-shot masks the request; clearing it on the way down would release
        // the reset at once and the latch would set again (ngspice: timestep too small at the latch).
        L.add("En", latch_atom(1.0 - w, -w, 1.0, 0.0, "reset"));
        L.link("q", "En", "setPlus"); L.link("0", "En", "setMinus");
        L.link("0", "En", "resetPlus"); L.link("q", "En", "resetMinus");
        L.link("pkEn", "En", "outPlus"); L.link("0", "En", "outMinus");
        L.add("Pk", controlled_v_atom(smooth_step("(v(d,s)*v(g,ref)-(" + num(*main->peak * main->onResistance) + "))", w) +
                                      "*v(e,ref)"));
        L.link(main->drainPort, "Pk", "d"); L.link(main->sourcePort, "Pk", "s");
        L.link("q", "Pk", "g"); L.link("pkEn", "Pk", "e"); L.link("pk", "Pk", "out"); L.link("0", "Pk", "ref");
        st.peak = true;
    }
    return st;
}

// tau of a state node that must fall from its end level to w of it within t: t / ln(1 / w).
double decay_tau(double t, double w) {
    if (!(w < 1.0))
        fail(CtasConversionReason::InvalidSimulationSetting, {"context.solverVoltageTolerance"},
             "the timer reset decays to the solver's voltage tolerance, which must be < 1 V, is " + num(w));
    return t / std::log(1.0 / w);
}

double printed_time(const json& el, const char* k) {
    const std::string p = kDs + "electrical." + k;
    if (!el.contains(k) || !(el.at(k).is_number() || el.at(k).is_object()))
        fail(CtasConversionReason::MissingDatasheetField, {p}, std::string("the lowering needs electrical.") + k);
    const double v = number_or_band(el.at(k), p);
    if (!(v > 0.0)) fail(CtasConversionReason::InvalidDatasheetValue, {p}, p + " must be > 0, is " + num(v));
    return v;
}

// The latch q: reset-dominant, set / reset nets "set" / "rst".
// Power-on reset: the latch is held reset at the operating point (time = 0) and released at the first time step, as a
// part's latch starts reset when its supply comes up. Without it the unclocked leaves have no operating point: their
// set / reset loop is a relaxation oscillator with no DC fixed point, and with q high the timer state (a charge
// element driven only by a current) has no DC conductance -- ngspice stops on a singular matrix at the timer node.
void add_q_latch(IcLeafNets& L) {
    L.add("Por", controlled_v_atom("max(v(r,ref),(time>0)?(0):(1))"));
    L.link("rst", "Por", "r"); L.link("rstPor", "Por", "out"); L.link("0", "Por", "ref");
    L.add("Latch", latch_atom(0.5, 0.5, 1.0, 0.0, "reset"));
    L.link("set", "Latch", "setPlus"); L.link("0", "Latch", "setMinus");
    L.link("rstPor", "Latch", "resetPlus"); L.link("0", "Latch", "resetMinus");
    L.link("q", "Latch", "outPlus"); L.link("0", "Latch", "outMinus");
}

// constantOnTime part form with integrated switches (LM5017 SNVS783K): the feedback comparator requests an on-time
// while V(fb) < V_ref; an on-time state node ts (a 1 F capacitor, normalisation) integrates the printed law's
// rate while q is high and the on-time ends when it reaches its end level:
//   inverseInput    rate V(tonIn) / (k R), end 1         -> t_on = k R / V_in
//   outputOverInput rate V(tonIn) / k,     end V(tonOut) -> t_on = k V_out / V_in
//   outputOverInputAtSwitchingFrequency rate V(tonIn) f_SW, end V(tonOut) -> t_on = V_out / (V_in f_SW)
//   inputOverHeadroom rate max(V(tonIn) - V(tonOut), 0), end k V(tonIn) -> t_on = k V_in / (V_in - V_out)
//   (with electrical.configurationPins the selected row's onTimeLaw / switchingFrequency / lightLoad apply, ruling 218)
//   (either V_OUT form with outputVoltageFrom 'regulationSetpoint': end = context.regulatedOutputVoltage, no tonOut)
//   fixed           rate 1 / t_on,         end 1
// The minimum off-time is a falling-edge one-shot on q that masks the request; during it ts decays to w of its end
// level (it lasts electrical.minOffTime); electrical.minOnTime (when printed) masks the on-time end. The peak current
// limit ends the on-time; a valley limit holds the next one off. Ports fb / ampRef (the reference ground), tonIn,
// [tonOut], the switch ports.
json lower_cot_integrated(const json& peas, const json& ctrl, const Law& b, const std::string& name, const CtasContext& ctx,
                          const std::vector<IntegratedSwitchModel>& sws, double w) {
    const json& el = *electrical_of(ctrl);
    // The rows the configuration straps select (ruling 218): first, so a strap that matches no row is refused as such.
    const SelectedConfiguration cfg = selected_configuration(peas, ctx);
    std::optional<CtasContext::LightLoadMode> configuredLightLoad;
    if (cfg.lightLoad) {
        const std::string llp = cfg.lightLoad->rowPath + ".lightLoad";
        const std::string ll = cfg.lightLoad->value->is_string() ? cfg.lightLoad->value->get<std::string>() : "";
        if (ll == "forcedPwm") configuredLightLoad = CtasContext::LightLoadMode::ForcedPwm;
        else if (ll == "autoLightLoad") configuredLightLoad = CtasContext::LightLoadMode::AutoLightLoad;
        else fail(CtasConversionReason::Unsupported, {llp}, "unknown lightLoad '" + ll + "'");
        if (ctx.lightLoadMode && *ctx.lightLoadMode != *configuredLightLoad)
            fail(CtasConversionReason::InvalidCircuitValue, {"context.lightLoadMode", strap_key(cfg.lightLoad->pin)},
                 "the context's light-load mode and the light-load mode of the selected configuration row disagree");
    }
    if (!b.contains("feedbackReference"))
        fail(CtasConversionReason::MissingBehavioralField, {b.field("feedbackReference")},
             "a constant-on-time part form states no feedbackReference");
    if (b.at("feedbackReference") != "internal")
        fail(CtasConversionReason::Unsupported, {b.field("feedbackReference")},
             "a constant-on-time part comparing FB with its error amplifier's output is not modelled");
    if (!b.contains("rippleSource") || !b.at("rippleSource").is_string())
        fail(CtasConversionReason::MissingBehavioralField, {b.field("rippleSource")},
             "a constant-on-time part form states no rippleSource");
    std::string ripple = b.at("rippleSource").get<std::string>();
    if (ripple == "selectedByModePin") {
        // Ruling 216 (LM5161-Q1 FPWM): the level the circuit ties electrical.modePin to states the ripple source.
        if (!el.contains("modePin"))
            fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.modePin"},
                 "rippleSource 'selectedByModePin', and the record states no electrical.modePin");
        size_t i = 0;
        const json& lv = selected_mode_pin_level(el, ctx, &i);
        const std::string rp = kDs + "electrical.modePin.levels[" + std::to_string(i) + "].rippleSource";
        if (!lv.contains("rippleSource") || !lv.at("rippleSource").is_string())
            fail(CtasConversionReason::MissingDatasheetField, {rp}, "the selected mode-pin level states no rippleSource");
        ripple = lv.at("rippleSource").get<std::string>();
    }
    if (ripple == "internalEmulated")
        fail(CtasConversionReason::VendorModelValueNotStored, {vendor_key(b, "internalRipple")},
             "the part synthesises its comparator ripple internally, and the datasheet does not print that network");
    if (ripple != "external")
        fail(CtasConversionReason::Unsupported, {b.field("rippleSource")}, "unknown rippleSource '" + ripple + "'");
    double vref;
    if (el.contains("fixedOutput")) vref = PEAS::resolve_dimensional_values(el.at("fixedOutput").at("voltage"));
    else if (el.contains("referenceVoltage")) vref = PEAS::resolve_dimensional_values(el.at("referenceVoltage"));
    else fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.referenceVoltage"},
              "the feedback comparator compares FB with the internal reference, which the record does not print");
    const double minOff = printed_time(el, "minOffTime");
    const std::optional<double> minOn = el.contains("minOnTime") ? std::optional<double>(printed_time(el, "minOnTime"))
                                                                 : std::nullopt;
    const OnTimeLawInForce in = on_time_law_in_force(b, cfg);
    const json& l = *in.law;
    const std::string lp = in.path;
    const std::string form = law_str(l, "form", lp);
    std::string rate, end = "1";
    bool tonOut = false;
    bool rateReadsVout = false, endReadsVin = false;   // inputOverHeadroom: the rate reads V_OUT, the end level V_IN
    // printedPoints (ruling 216) are the sheet's rows beside the law: never read for simulation.
    if (form == "inverseInput") {
        rate = "v(vi,vr)/(" + num(law_positive(l, "k", lp) * law_resistance(ctx, lp)) + ")";
    } else if (form == "outputOverInput" || form == "outputOverInputAtSwitchingFrequency") {
        rate = form == "outputOverInput" ? "v(vi,vr)/(" + num(law_positive(l, "k", lp)) + ")"
                                         : "v(vi,vr)*(" + num(law_clock_frequency(peas, ctx, lp, cfg)) + ")";
        const std::optional<double> vout = law_output_setpoint(l, lp, ctx);
        if (vout) end = "(" + num(*vout) + ")";
        else { end = "v(vo,vr)"; tonOut = true; }
    } else if (form == "inputOverHeadroom") {
        // t_on = k V_in / (V_in - V_out): the state ramps at V_in - V_out to k V_in. The ramp stops (rate 0, never
        // negative) while V_out >= V_in, as the part's timer cannot run backwards: the on-time then ends only on the
        // peak limit (100 % duty, dropout).
        const double k = law_positive(l, "k", lp);
        const std::optional<double> vout = law_output_setpoint(l, lp, ctx);
        rate = "max(v(vi,vr)-" + (vout ? "(" + num(*vout) + ")" : std::string("v(vo,vr)")) + ",0)";
        end = "(" + num(k) + ")*v(vi,vr)";
        endReadsVin = true;
        if (!vout) { tonOut = true; rateReadsVout = true; }
    } else if (form == "fixed") {
        const double ton = PEAS::resolve_dimensional_values(l.at("onTime"));
        if (!(ton > 0.0))
            fail(CtasConversionReason::InvalidBehavioralValue, {lp + ".onTime"}, lp + ".onTime must be > 0, is " + num(ton));
        rate = "(" + num(1.0 / ton) + ")";
    } else {
        fail(CtasConversionReason::Unsupported, {lp + ".form"}, "unknown onTimeLaw form '" + form + "'");
    }
    const bool readsVin = form != "fixed";
    const double tau = decay_tau(minOff, w);
    IcLeafNets L;
    L.add("Fbc", controlled_v_atom(smooth_step("((" + num(vref) + ")-v(fb,fr))", w)));
    L.port("fb"); L.link("fb", "Fbc", "fb");
    L.port("ampRef"); L.link("ampRef", "Fbc", "fr");
    L.link("req", "Fbc", "out"); L.link("0", "Fbc", "ref");
    // The reset runs during the minimum off-time one-shot (blk), not on (1 - q): read on q, the decay starts while q is
    // still falling, pulls ts back under its end level before the one-shot masks the request, and the latch sets again
    // at once (q chatters near 1 and the on-time never ends). At the operating point (time = 0, blk low) the reset
    // term is on, so ts has a defined DC value.
    L.add("Ton", controlled_i_atom("ref", "ts", "v(q,ref)*" + rate + "-max(v(b,ref),(time>0)?(0):(1))*v(ts,ref)/(" +
                                                    num(tau) + ")"));
    L.add("Tst", timer_state_atom());
    L.add("Tend", controlled_v_atom(smooth_step("(v(ts,ref)-" + end + ")", w)));
    L.link("0", "Ton", "ref"); L.link("ts", "Ton", "ts"); L.link("q", "Ton", "q"); L.link("blk", "Ton", "b");
    if (readsVin) { L.port("tonIn"); L.link("tonIn", "Ton", "vi"); L.link("ampRef", "Ton", "vr"); }
    L.link("ts", "Tst", "1"); L.link("0", "Tst", "2");
    L.link("ts", "Tend", "ts"); L.link("te", "Tend", "out"); L.link("0", "Tend", "ref");
    if (tonOut) L.port("tonOut");
    if (rateReadsVout) L.link("tonOut", "Ton", "vo");
    if (tonOut && !rateReadsVout) L.link("tonOut", "Tend", "vo");
    if (endReadsVin) L.link("tonIn", "Tend", "vi");
    if ((tonOut && !rateReadsVout) || endReadsVin) L.link("ampRef", "Tend", "vr");
    L.add("Blank", monostable_atom(1.0, 0.0, 0.5, "fallingEdge", minOff));
    L.link("q", "Blank", "trgPlus"); L.link("0", "Blank", "trgMinus");
    L.link("blk", "Blank", "outPlus"); L.link("0", "Blank", "outMinus");
    if (minOn) {
        L.add("Mon", monostable_atom(1.0, 0.0, 0.5, "risingEdge", *minOn));
        L.link("q", "Mon", "trgPlus"); L.link("0", "Mon", "trgMinus");
        L.link("mn", "Mon", "outPlus"); L.link("0", "Mon", "outMinus");
    }
    const SwitchStage st = add_switch_stage(L, sws, el, ctx, w, configuredLightLoad);
    L.add("SetL", controlled_v_atom(std::string("v(r,ref)*(1-v(b,ref))") + (st.valley ? "*(1-v(y,ref))" : "")));
    L.link("req", "SetL", "r"); L.link("blk", "SetL", "b"); L.link("set", "SetL", "out"); L.link("0", "SetL", "ref");
    if (st.valley) L.link("vly", "SetL", "y");
    const std::string te = minOn ? "v(t,ref)*(1-v(n,ref))" : "v(t,ref)";
    L.add("RstL", controlled_v_atom(st.peak ? "max(" + te + ",v(p,ref))" : te));
    L.link("te", "RstL", "t"); L.link("rst", "RstL", "out"); L.link("0", "RstL", "ref");
    if (minOn) L.link("mn", "RstL", "n");
    if (st.peak) L.link("pk", "RstL", "p");
    add_q_latch(L);
    std::vector<std::string> ports{"fb", "ampRef"};
    if (readsVin) ports.push_back("tonIn");
    if (tonOut) ports.push_back("tonOut");
    for (const auto& p : st.ports) ports.push_back(p);
    return L.leaf(name, ports);
}

// constantOffTime (TPS61089 SLVSD38C): the main switch turns on at the end of the off-time and off when
// transresistance x I(main) reaches the error voltage V(errP, errM). The off-time state to (a 1 F capacitor)
// integrates V(offOut) k / (C R) while q is low; the off-time ends when it reaches V(offIn) + V(offOut) delay k / (C R),
// i.e. t_off = (C R / k) V_in / V_out + delay (offTimeLaw boostFrequencyResistor). While q is high to decays to w of
// that level within electrical.minOnTime, which also blanks the current comparator (leading-edge blanking). The law's
// voltages are read against errM (the amplifier's reference ground once the internal amplifier replaces errP / errM).
json lower_constant_off_time(const json& ctrl, const Law& b, const std::string& name, const CtasContext& ctx,
                             const std::vector<IntegratedSwitchModel>& sws, double w) {
    const json& el = *electrical_of(ctrl);
    const double rt = internal_transresistance(b);
    const json& l = b.at("offTimeLaw");
    const std::string lp = b.field("offTimeLaw");
    const std::string form = law_str(l, "form", lp);
    if (form != "boostFrequencyResistor")
        fail(CtasConversionReason::Unsupported, {lp + ".form"}, "unknown offTimeLaw form '" + form + "'");
    const double k = law_positive(l, "k", lp), c = law_positive(l, "capacitance", lp);
    if (!l.contains("delay") || !l.at("delay").is_number())
        fail(CtasConversionReason::MissingBehavioralField, {lp + ".delay"}, lp + " states no delay");
    const double delay = l.at("delay").get<double>();
    const double gain = k / (c * law_resistance(ctx, lp));
    const double minOn = printed_time(el, "minOnTime");
    const double tau = decay_tau(minOn, w);
    const IntegratedSwitchModel* main = nullptr;
    for (const auto& s : sws) if (s.role == IntegratedSwitchModel::Role::Main) main = &s;
    IcLeafNets L;
    L.add("Sense", controlled_v_atom("(" + num(rt / main->onResistance) + ")*v(d,s)*v(g,gr)"));
    L.port("errM"); L.link("errM", "Sense", "ref");
    L.port(main->drainPort); L.link(main->drainPort, "Sense", "d");
    L.port(main->sourcePort); L.link(main->sourcePort, "Sense", "s");
    L.link("q", "Sense", "g"); L.link("0", "Sense", "gr");
    L.link("sense", "Sense", "out");
    L.add("CmpR", smooth_comparator_atom(w));
    L.link("sense", "CmpR", "inPlus"); L.port("errP"); L.link("errP", "CmpR", "inMinus");
    L.link("cmp", "CmpR", "out"); L.link("0", "CmpR", "ref");
    L.add("Leb", monostable_atom(1.0, 0.0, 0.5, "risingEdge", minOn));
    L.link("q", "Leb", "trgPlus"); L.link("0", "Leb", "trgMinus");
    L.link("leb", "Leb", "outPlus"); L.link("0", "Leb", "outMinus");
    L.add("Toff", controlled_i_atom("ref", "to", "(1-v(q,ref))*v(vo,vr)*(" + num(gain) + ")-v(q,ref)*v(to,ref)/(" +
                                                    num(tau) + ")"));
    L.add("Tost", timer_state_atom());
    L.link("0", "Toff", "ref"); L.link("to", "Toff", "to"); L.link("q", "Toff", "q");
    L.port("offOut"); L.link("offOut", "Toff", "vo"); L.link("errM", "Toff", "vr");
    L.link("to", "Tost", "1"); L.link("0", "Tost", "2");
    const SwitchStage st = add_switch_stage(L, sws, el, ctx, w);
    std::string set = smooth_step("(v(to,ref)-(v(vi,vr)+v(vo,vr)*(" + num(delay * gain) + ")))", w);
    if (st.valley) set += "*(1-v(y,ref))";
    L.add("SetL", controlled_v_atom(set));
    L.link("to", "SetL", "to"); L.port("offIn"); L.link("offIn", "SetL", "vi");
    L.link("offOut", "SetL", "vo"); L.link("errM", "SetL", "vr");
    L.link("set", "SetL", "out"); L.link("0", "SetL", "ref");
    if (st.valley) L.link("vly", "SetL", "y");
    const std::string cm = "v(c,ref)*(1-v(l,ref))";
    L.add("RstL", controlled_v_atom(st.peak ? "max(" + cm + ",v(p,ref))" : cm));
    L.link("cmp", "RstL", "c"); L.link("leb", "RstL", "l"); L.link("rst", "RstL", "out"); L.link("0", "RstL", "ref");
    if (st.peak) L.link("pk", "RstL", "p");
    add_q_latch(L);
    std::vector<std::string> ports{"errP", "errM", "offIn", "offOut"};
    for (const auto& p : st.ports) ports.push_back(p);
    return L.leaf(name, ports);
}

// peakCurrentMode with the internal sense {switch: main, transresistance} (ABT #3541): as lower_peak_current_mode
// (clock sets, sense + ramp vs the error voltage resets, Arm / Consume one set per clock period) with
//   sense = transresistance x I(main) = (transresistance / R_on) V(d, s) q, riding on errM, referred to the control pin
//   through electrical.controlInput as there;
//   the slope ramp as there (slope_sawtooth);
//   the peak current limit a further reset input, a valley limit holding the set off;
//   q drives the integrated switches (no gate port).
json lower_pcm_internal(const json& ctrl, const Law& b, const std::string& name, const CtasContext& ctx,
                        const std::vector<IntegratedSwitchModel>& sws, double fsw, double w) {
    const json& el = *electrical_of(ctrl);
    const double rt = internal_transresistance(b);
    const std::optional<SlopeSawtooth> slope = slope_sawtooth(ctrl, b, fsw, ctx);
    if (slope && slope->pinCurrent)
        fail(CtasConversionReason::InvalidDatasheetValue, {kSlopeRamp + (slope->atComparator ? ".pinCurrentAmplitude" : ".kind")},
             "the part senses its own switch and has no current-sense pin for a ramp current");
    const std::optional<double> dmax = opt_num(b, "maximumDutyCycle");
    if (dmax && (*dmax <= 0.0 || *dmax >= 1.0))
        fail(CtasConversionReason::InvalidBehavioralValue, {b.field("maximumDutyCycle")},
             "maximumDutyCycle must lie in (0, 1), is " + num(*dmax));
    const double clkMid = 0.5;
    const IntegratedSwitchModel* main = nullptr;
    for (const auto& s : sws) if (s.role == IntegratedSwitchModel::Role::Main) main = &s;
    IcLeafNets L;
    L.add("Clk", oscillator_atom("square", fsw, 1.0, 0.0, 0.05));
    L.link("clk", "Clk", "outPlus"); L.link("0", "Clk", "outMinus");
    std::string senseExpr = "(" + num(rt / main->onResistance) + ")*v(d,s)*v(g,gr)";
    if (slope) senseExpr += slope->term();
    if (const auto control = printed_control_input(ctrl, b)) senseExpr = at_control_pin(*control, senseExpr);
    L.add("Sense", controlled_v_atom(senseExpr));
    L.port("errM"); L.link("errM", "Sense", "ref");
    L.port(main->drainPort); L.link(main->drainPort, "Sense", "d");
    L.port(main->sourcePort); L.link(main->sourcePort, "Sense", "s");
    L.link("q", "Sense", "g"); L.link("0", "Sense", "gr"); L.link("sense", "Sense", "out");
    if (slope) {
        L.add("Slope", oscillator_atom("sawtooth", fsw, slope->sawtooth, 0.0));
        L.link("slopeP", "Slope", "outPlus"); L.link("slopeP", "Sense", "rampP");
        L.link("0", "Slope", "outMinus"); L.link("0", "Sense", "rampM");
        if (slope->fromPin) {
            L.port("rampInP"); L.link("rampInP", "Sense", "inP");
            L.port("rampInM"); L.link("rampInM", "Sense", "inM");
        }
    }
    L.add("CmpR", smooth_comparator_atom(w));
    L.link("sense", "CmpR", "inPlus"); L.port("errP"); L.link("errP", "CmpR", "inMinus");
    L.link("cmp", "CmpR", "out"); L.link("0", "CmpR", "ref");
    // Arm: set while the clock is below its midpoint, reset by Consume (one set per period).
    L.add("Arm", latch_atom(-clkMid, 0.5, 1.0, 0.0, "set"));
    L.link("clk", "Arm", "setMinus"); L.link("0", "Arm", "setPlus");
    L.link("consume", "Arm", "resetPlus"); L.link("0", "Arm", "resetMinus");
    L.link("arm", "Arm", "outPlus"); L.link("0", "Arm", "outMinus");
    const SwitchStage st = add_switch_stage(L, sws, el, ctx, w);
    L.add("SetE", controlled_v_atom(std::string("v(c,ref)*v(a,ref)") + (st.valley ? "*(1-v(y,ref))" : "")));
    L.link("clk", "SetE", "c"); L.link("arm", "SetE", "a"); L.link("set", "SetE", "out"); L.link("0", "SetE", "ref");
    if (st.valley) L.link("vly", "SetE", "y");
    std::vector<std::pair<std::string, std::string>> resets{{"cmp", "a"}};
    if (dmax) {
        L.add("RampD", oscillator_atom("sawtooth", fsw, 1.0, 0.0));
        L.add("CmpD", comparator_atom(1.0, 0.0, *dmax));
        L.link("rampD", "RampD", "outPlus"); L.link("rampD", "CmpD", "inPlus");
        L.link("0", "RampD", "outMinus"); L.link("0", "CmpD", "inMinus");
        L.link("rstDuty", "CmpD", "out");
        resets.push_back({"rstDuty", "b"});
    }
    if (st.peak) resets.push_back({"pk", "p"});
    std::string orExpr = "v(" + resets[0].second + ",ref)";
    for (size_t i = 1; i < resets.size(); ++i) orExpr = "max(" + orExpr + ",v(" + resets[i].second + ",ref))";
    L.add("OrR", controlled_v_atom(orExpr));
    for (const auto& [net, pin] : resets) L.link(net, "OrR", pin);
    L.link("rst", "OrR", "out"); L.link("0", "OrR", "ref");
    L.add("Consume", controlled_v_atom("max(v(m,ref),v(r,ref))"));
    L.link("q", "Consume", "m"); L.link("rst", "Consume", "r");
    L.link("consume", "Consume", "out"); L.link("0", "Consume", "ref");
    add_q_latch(L);
    std::vector<std::string> ports{"errP", "errM"};
    if (slope && slope->fromPin) { ports.push_back("rampInP"); ports.push_back("rampInM"); }
    for (const auto& p : st.ports) ports.push_back(p);
    return L.leaf(name, ports);
}

// The early dispatch of converter ICs (integrated switches, the internal sense, the constant-on-time part form, the
// unclocked part schemes). See the header block of CtasConverter.hpp.
json lower_converter_ic(const json& peas, const json& ctrl, const Law& b, const std::string& scheme,
                        const std::string& name, const CtasContext& ctx, bool logicDrive) {
    const bool integrated = has_integrated_switches(peas);
    if (const json* ds = datasheet_of(ctrl); ds && ds->contains("pins") && ds->at("pins").is_array()) {
        for (const auto& p : ds->at("pins")) {
            if (!p.contains("name") || !p.contains("function")) continue;
            const std::string pn = p.at("name").get<std::string>();
            if (std::find(ctx.wiredPins.begin(), ctx.wiredPins.end(), pn) == ctx.wiredPins.end()) continue;
            const std::string fn = p.at("function").get<std::string>();
            if (fn == "bootstrap") {
                const std::string key = "pins[" + pn + "]#bootstrapRechargeDiode";
                if (ctx.vendorModelValues.count(key))
                    fail(CtasConversionReason::Unsupported, {key},
                         "the circuit wires the bootstrap pin " + pn + "; a staged recharge-diode value is not lowered");
                fail(CtasConversionReason::VendorModelValueNotStored, {key},
                     "the circuit wires the bootstrap pin " + pn + ", and the datasheet does not print its recharge path");
            }
            if (fn == "vcc")
                fail(CtasConversionReason::Unsupported, {kDs + "pins[" + pn + "]"},
                     "the circuit wires the VCC pin " + pn + "; CTAS has no slot for the part's internal regulator");
        }
    }
    if (integrated) {
        for (const auto& [k, rail] : {std::pair{"driveHigh", ctx.driveHigh}, std::pair{"driveLow", ctx.driveLow}})
            if (rail)
                fail(CtasConversionReason::Unsupported, {std::string("context.") + k},
                     "a part with integrated switches has no gate output for a drive rail");
        if (logicDrive)
            fail(CtasConversionReason::Unsupported, {kDs + "electrical.gateDrive.outputLevels"},
                 "a part with integrated switches has no gate output for gateDrive.outputLevels");
    }
    if (scheme == "hystereticCurrentMode")
        fail(CtasConversionReason::VendorModelValueNotStored, {vendor_key(b, "errorToCurrentLaw")},
             "the hysteretic band's offset follows the error amplifier through a law the datasheet does not print");
    if (scheme == "valleyCurrentConstantOnTime") {
        if (!b.contains("onTimeLaw"))
            fail(CtasConversionReason::MissingBehavioralField, {b.field("onTimeLaw")},
                 "a valley-current constant-on-time part states no onTimeLaw");
        fail(CtasConversionReason::VendorModelValueNotStored, {vendor_key(b, "errorToCurrentLaw")},
             "the valley threshold follows the error amplifier through a law the datasheet does not print");
    }
    if (!integrated)
        fail(CtasConversionReason::MissingDatasheetField, {kDs + kSwPath},
             "a '" + scheme + "' part form of this kind drives the part's own switches, and the record lists no "
             "electrical.integratedPowerStage.switches");
    const std::vector<IntegratedSwitchModel> sws = integrated_switches(peas, ctx);
    const double w = solver_voltage_tolerance(ctx);
    if (is_cot_part_form(b)) return lower_cot_integrated(peas, ctrl, b, name, ctx, sws, w);
    if (scheme == "constantOffTime") return lower_constant_off_time(ctrl, b, name, ctx, sws, w);
    if (scheme == "peakCurrentMode" && uses_internal_sense(b))
        return lower_pcm_internal(ctrl, b, name, ctx, sws, *lowered_switching_frequency(peas, ctx), w);
    fail(CtasConversionReason::Unsupported, {b.field("controlScheme")},
         "a part with integrated switches and controlScheme '" + scheme + "' (without the internal sense / the part "
         "form's law) is not lowered");
}
}  // namespace

static json lower_scheme(const json& peas, const std::string& name, const CtasContext& context, bool logicDrive);

static json lower_leaf(const json& peas, const std::string& name, const CtasContext& context);

// The leaf with its clock started context.clockPhaseDelay later. Every oscillator atom of a clocked leaf (clock, ramps)
// is in phase with the part's clock, so all take the same delay; a CIAS fixed-frequency oscillator's `phase` is the
// time delay phase / (2 pi f) of its first cycle. A VCO (the dithered four-switch clock, frequencyControl) is not a
// fixed clock: refused.
static void delay_clock(json& leaf, double degrees) {
    if (!(degrees >= 0.0 && degrees < 360.0))
        fail(CtasConversionReason::InvalidCircuitValue, {"context.clockPhaseDelay"},
             "the clock's phase delay must lie in [0, 360) degrees, is " + num(degrees));
    // The delay is degrees of the part's clock, the leaf's fastest oscillator; an oscillator at another frequency (an
    // alternating pair's steering square at f / 2) moves by the same TIME, so its phase moves by 2 pi f_atom tau on top
    // of the phase it has.
    bool clocked = false;
    double fClock = 0.0;
    for (auto& c : leaf.at("components")) {
        json& d = c.at("data");
        if (!d.contains("timeBase") || !d.at("timeBase").contains("oscillator")) continue;
        json& o = d.at("timeBase").at("oscillator").at("behavioral");
        if (o.contains("frequencyControl"))
            fail(CtasConversionReason::Unsupported, {"context.clockPhaseDelay"},
                 "a leaf whose clock frequency is controlled cannot be delayed by a fixed phase");
        clocked = true;
        fClock = std::max(fClock, o.at("frequency").get<double>());
    }
    if (clocked && degrees > 0.0) {
        const double pi = std::acos(-1.0), tau = degrees / 360.0 / fClock;
        for (auto& c : leaf.at("components")) {
            json& d = c.at("data");
            if (!d.contains("timeBase") || !d.at("timeBase").contains("oscillator")) continue;
            json& o = d.at("timeBase").at("oscillator").at("behavioral");
            const double f = o.at("frequency").get<double>();
            const double before = o.contains("phase") ? o.at("phase").get<double>() : 0.0;
            // An oscillator at the clock frequency keeps exactly the old value (degrees in radians).
            o["phase"] = f == fClock && before == 0.0 ? degrees * pi / 180.0
                                                       : std::fmod(before + 2.0 * pi * f * tau, 2.0 * pi);
        }
    }
    if (!clocked)
        fail(CtasConversionReason::Unsupported, {"context.clockPhaseDelay"}, "the lowered leaf has no clock to delay");
}

json ctas_to_cias(const json& peas, const PEAS::Fidelity& /*fidelity*/, const std::string& name,
                  const CtasContext& context) {
    json leaf = lower_leaf(peas, name, context);
    if (context.clockPhaseDelay) delay_clock(leaf, *context.clockPhaseDelay);
    return leaf;
}

// The context's drive rails are those of a catalogue part's law whose record states no gate output levels.
static void check_context_rails(const json& peas, const std::optional<Law>& law, const CtasContext& context) {
    std::vector<std::string> given;
    if (context.driveHigh) given.push_back("context.driveHigh");
    if (context.driveLow) given.push_back("context.driveLow");
    if (given.empty()) return;
    if (!law || !law->part)
        fail(CtasConversionReason::Unsupported, given,
             "the circuit's drive rails apply to a catalogue part's control law only (an ideal behavioral block states its own)");
    const json* ds = datasheet_of(controller_of(peas));
    if (ds && ds->contains("electrical") && ds->at("electrical").contains("gateDrive")
        && ds->at("electrical").at("gateDrive").contains("outputLevels"))
        fail(CtasConversionReason::DesignValueOnPart, given,
             "the part states electrical.gateDrive.outputLevels, and the circuit also gives its drive rails");
}

static json lower_leaf(const json& peas, const std::string& name, const CtasContext& context) {
    const std::optional<Law> law = law_of(controller_of(peas));
    check_context_rails(peas, law, context);
    // The four-switch buck-boost drives four gate outputs and models its own amplifier reference (soft start): one
    // lowering builds the whole leaf (before the single-output gate-drive path, which refuses four entries).
    if (is_four_switch_buck_boost(peas)) {
        if (context.disconnectSwitchGate)
            fail(CtasConversionReason::Unsupported, {"context.disconnectSwitchGate"},
                 "the four-switch buck-boost leaf has no output for a disconnect switch's gate");
        if (context.bootstrapChargePump)
            fail(CtasConversionReason::Unsupported, {"context.bootstrapChargePump"},
                 "the four-switch buck-boost leaf has no bootstrap charge pump");
        return lower_four_switch_buck_boost(peas, name, context);
    }
    // gateDrive.outputLevels applies to a behavioural law (the gate driver's own record lowering follows its vdd port).
    const std::optional<GateDriveLevels> levels =
        law ? gate_drive_levels(peas) : std::nullopt;
    // Two outputs (high side + low side): the scheme drives the main switch, the other is its synchronous rectifier.
    const std::optional<SynchronousGateDrive> sync = levels ? synchronous_gate_drive(peas) : std::nullopt;
    const RectifierMode rectifier = sync ? rectifier_mode(peas, context) : RectifierMode{};
    // gateDrive.outputArrangement: an active clamp's second output, or an alternating pair.
    const std::optional<ActiveClampGateDrive> clamp = levels ? active_clamp_gate_drive(peas) : std::nullopt;
    const std::optional<AlternatingGateDrive> alt = levels ? alternating_gate_drive(peas) : std::nullopt;
    json leaf = lower_scheme(peas, name, context, levels.has_value());
    if (sync) add_synchronous_output(leaf, *sync, rectifier, context);
    std::optional<ClampTiming> clampTiming;
    if (clamp) {
        clampTiming = clamp_timing(*clamp, context);
        add_complementary_output(leaf, clampTiming->clampOffToMainOn, clampTiming->mainOffToClampOn, "gateClamp", nullptr,
                                 context);
    }
    if (alt) {
        const double fsw = *lowered_switching_frequency(peas, context);
        const std::optional<Law> own = law_of(controller_of(peas));
        Law lim = *own;
        lim.forcedDutyLimit = 1.0 - forced_off_time(peas, *alt, context) * fsw;   // lower_scheme checked it is > 0
        add_alternating_outputs(leaf, fsw, *duty_limit(lim));
    }
    std::optional<InternalSupply> supply;
    std::optional<EnableInput> enable;
    if (context.internalSupply) {
        supply = internal_supply(peas);
        if (!supply)
            fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.biasRegulator"},
                 "the circuit takes the controller's supply from its internal regulator, and the record states none");
        if (!levels)
            fail(CtasConversionReason::Unsupported, {"context.internalSupply"},
                 "the internal supply is modelled for a controller whose gate levels follow its pins (gateDrive.outputLevels)");
    }
    if (context.enableInput) {
        enable = enable_input(peas);
        if (!enable)
            fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.enable"},
                 "the circuit wires the controller's enable pin, and the record states no enable threshold");
        if (!levels)
            fail(CtasConversionReason::Unsupported, {"context.enableInput"},
                 "the enable pin is modelled for a controller whose gate levels follow its pins (gateDrive.outputLevels)");
    }
    if (supply || enable) add_run_permission(leaf, supply, enable, context);
    // A second run gate (electrical.lineUvlo, TPS40170) and an active-high disable (electrical.disable, TPS40210).
    for (const bool inverted : {false, true}) {
        if (!(inverted ? context.disableInput : context.lineUvloInput)) continue;
        const char* key = inverted ? "disable" : "lineUvlo";
        const std::optional<EnableInput> g = inverted ? disable_input(peas) : line_uvlo_input(peas);
        if (!g)
            fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical." + key},
                 std::string("the circuit wires the controller's ") + key + " pin, and the record states no threshold");
        if (!levels)
            fail(CtasConversionReason::Unsupported, {inverted ? "context.disableInput" : "context.lineUvloInput"},
                 "the pin is modelled for a controller whose gate levels follow its pins (gateDrive.outputLevels)");
        add_pin_gate(leaf, *g, inverted ? "dis" : "lineUvlo", inverted, context);
    }
    if (levels && alt) {
        rebuild_gate_port(leaf, alt->a, context, "gateA", "gateA");
        rebuild_gate_port(leaf, alt->b, context, "gateB", "gateB");
    } else if (levels) {
        apply_drive_levels(leaf, *levels, context);
    }
    if (sync) rebuild_gate_port(leaf, sync->synchronous, context, "gateSync", "gateSync");
    if (clamp) {
        // The relation states the clamp output's phase: deadTime = high while the clamp switch is commanded on, overlap =
        // in phase with the main output (low while the clamp switch is on).
        GateDriveLevels g = clamp->clamp;
        g.onHigh = clampTiming->relation == TimingProgramming::Configuration::Relation::DeadTime;
        rebuild_gate_port(leaf, g, context, "gateClamp", "gateClamp");
    }
    if (context.disconnectSwitchGate) {
        const std::optional<DisconnectSwitchGate> gate = disconnect_switch_gate(peas);
        if (!gate)
            fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.disconnectSwitchGate"},
                 "the circuit wires the gate output of the controller's disconnect switch, and the record does not describe it");
        add_disconnect_switch_gate(leaf, *gate, supply || enable);
    }
    if (context.bootstrapChargePump) {
        const std::optional<BootstrapChargePump> pump = bootstrap_charge_pump(peas);
        if (!pump)
            fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.bootstrapChargePump"},
                 "the circuit asks for the controller's bootstrap charge pump, and the record does not describe it");
        add_bootstrap_charge_pump(leaf, *pump, supply.has_value(), enable.has_value());
    }
    if (context.internalErrorAmplifier && context.errorAmplifierDisabled)
        fail(CtasConversionReason::InvalidCircuitValue, {"context.internalErrorAmplifier", "context.errorAmplifierDisabled"},
             "the circuit cannot both use the part's error amplifier and switch it off");
    auto wired_soft_start = [&]() -> SoftStartModel {
        const std::optional<SoftStartModel> ss = soft_start(peas);
        if (!ss)
            fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.softStart"},
                 "the circuit wires the controller's soft-start pin, and the record states no softStart");
        if (ss->diodeEmulationBelow && !sync)
            fail(CtasConversionReason::Unsupported, {kDs + "electrical.softStart.diodeEmulationBelow"},
                 "the part forces diode emulation of its synchronous rectifier during soft start, and the lowered leaf "
                 "drives no synchronous rectifier");
        return *ss;
    };
    if (context.internalErrorAmplifier) {
        if (!law || !law->part)
            fail(CtasConversionReason::Unsupported, {"context.internalErrorAmplifier"},
                 "an internal error amplifier is modelled for a catalogue controller with a control law only");
        std::optional<SoftStartModel> ss;
        if (context.softStart) {
            ss = wired_soft_start();
            add_soft_start(leaf, *ss, true, supply || enable, context);
        }
        add_error_amplifier(leaf, error_amplifier(peas), context, ss ? &*ss : nullptr);
    } else if (context.softStart && context.errorAmplifierDisabled) {
        if (!error_amplifier_disable(peas))
            fail(CtasConversionReason::MissingDatasheetField, {kDs + "electrical.errorAmplifier.disable"},
                 "the circuit switches the controller's error amplifier off, and the record does not state how that is done");
        const SoftStartModel ss = wired_soft_start();
        if (ss.diodeEmulationBelow) add_soft_start(leaf, ss, false, false, context);
    } else if (context.softStart) {
        fail(CtasConversionReason::Unsupported, {"context.softStart"},
             "the soft start limits the internal error amplifier's reference, and the circuit does not use that amplifier");
    }
    return leaf;
}

// ── cascodeFlyback (UCC28610 SLUS888G p6-p7, p20-p27; CTAS 428f8d0 gap 8) ──
// Every printed field is read and checked. The switching period t_S and the current-limit voltage V_CL are printed at the
// corners of the control law only (feedback.minimumPeriod / maximumPeriod, peakCurrent.clVoltage atMaximumPeak /
// atMinimumPeak); between them the sheet draws them (Figure 28) and prints no value, and every operating point of a
// regulating converter lies between them. Alf ruling 206: refuse there until a ruling says how to read the drawing, so the
// lowering always ends in UnprintedBehaviour once the record is complete.
[[noreturn]] static void lower_cascode_flyback(const json& ctrl, const Law& b) {
    const json* ds = datasheet_of(ctrl);
    auto block = [&](const char* k) -> const json& {
        if (!b.contains(k) || !b.at(k).is_object())
            fail(CtasConversionReason::MissingDatasheetField, {b.field(k)}, "a cascodeFlyback law states no " + std::string(k));
        return b.at(k);
    };
    auto value = [&](const json& o, const std::string& path, const char* k) {
        if (!o.contains(k)) fail(CtasConversionReason::MissingDatasheetField, {path + k}, "the record states no " + path + k);
        return PEAS::resolve_dimensional_values(o.at(k));
    };
    const json& drive = block("cascodeDrive");
    const json& peak = block("peakCurrent");
    const json& fb = block("feedback");
    const json& valley = block("valley");
    const std::string dp = b.field("cascodeDrive") + ".", pp = b.field("peakCurrent") + ".", fp = b.field("feedback") + ".",
                      vp = b.field("valley") + ".";
    for (const char* k : {"sourceDrivePin", "gateBiasPin"}) listed_pin(*ds, drive, dp, k);
    value(drive, dp, "driverOnResistance");   // gateBiasVoltage: absent = not printed, not read
    listed_pin(*ds, peak, pp, "programmingPin");
    if (!peak.contains("constant") || !peak.at("constant").is_number())
        fail(CtasConversionReason::MissingDatasheetField, {pp + "constant"}, "the record states no " + pp + "constant");
    if (!(peak.at("constant").get<double>() > 0.0))
        fail(CtasConversionReason::InvalidDatasheetValue, {pp + "constant"}, "peakCurrent.constant must be > 0");
    if (!peak.contains("clVoltage"))
        fail(CtasConversionReason::MissingDatasheetField, {pp + "clVoltage"}, "the record states no " + pp + "clVoltage");
    for (const char* k : {"atMaximumPeak", "atMinimumPeak"}) value(peak.at("clVoltage"), pp + "clVoltage.", k);
    listed_pin(*ds, fb, fp, "pin");
    for (const char* k : {"minimumPeriod", "maximumPeriod"}) value(fb, fp, k);
    listed_pin(*ds, valley, vp, "pin");
    fail(CtasConversionReason::UnprintedBehaviour,
         {fp + "minimumPeriod", fp + "maximumPeriod", pp + "clVoltage.atMaximumPeak", pp + "clVoltage.atMinimumPeak"},
         "the UCC28610-class cascode flyback runs between its printed corners, where its switching period and current-limit "
         "voltage are only drawn (refused until ruled, Alf ruling 206)");
}

static json lower_scheme(const json& peas, const std::string& name, const CtasContext& context, bool logicDrive) {
    const json& ctrl = controller_of(peas);
    std::optional<Law> law = law_of(ctrl);
    if (!law) {
        // A real part without an ideal law: lowered from its record where a datasheet
        // realization exists, otherwise a typed refusal naming the missing block.
        const std::optional<std::string> category = category_of(ctrl);
        if (category && *category == "shuntRegulator") return lower_shunt_regulator(ctrl, name);
        if (category && *category == "gateDriver")     return lower_gate_driver(ctrl, name);
        fail(CtasConversionReason::MissingBehavioralModel, {ctrl.contains("manufacturerInfo") ? kDs + "controlLaw" : "controller.behavioral"},
             "controller '" + name + "'" + (category ? " (category " + *category + ")" : "") +
                 " states no control law (datasheetInfo.controlLaw of a part, 'behavioral' of an ideal "
                 "model) and no datasheet realization exists for its "
                 "category (only shuntRegulator and gateDriver are lowered from the record)");
    }
    // With gateDrive.outputLevels the scheme runs on internal 0 / 1 logic (the gate outputs are rebuilt on the part's
    // pin voltages afterwards): the drive rails it reads are the logic levels, never design values.
    law->driveHigh = logicDrive ? 1.0 : context.driveHigh;
    law->driveLow = logicDrive ? 0.0 : context.driveLow;
    const Law& b = *law;
    check_no_rails_in_part_law(b);
    // controlScheme is the schema's oneOf discriminator; each scheme's lowering pulls exactly the
    // fields its branch carries. No magic defaults anywhere: a field the lowering needs (the
    // drive rails included — the schema documents no default for them) must be present or we
    // throw; optionals whose ABSENCE has a documented meaning (no clamp, no slope compensation on an ideal block,
    // no blanking, zero dead time) simply omit the corresponding sub-network.
    const std::string scheme = req_str(b, "controlScheme");
    if (scheme == "cascodeFlyback") lower_cascode_flyback(ctrl, b);   // refuses (UnprintedBehaviour), see there
    if (const json* ds = datasheet_of(ctrl); ds && ds->contains("channels"))
        fail(CtasConversionReason::Unsupported, {kDs + "channels"},
             "a part with one control law per channel (datasheetInfo.channels) is not lowered yet");
    // Converter ICs (ABT #3541): integrated switches, the internal sense, the constant-on-time part form and the
    // unclocked part schemes are lowered (or refused) as a whole by lower_converter_ic.
    // Configuration pins (ruling 218) are read by the constant-on-time part lowering only; elsewhere their rows would be
    // ignored, so they are refused.
    if (!configuration_pins(peas).empty() && !is_cot_part_form(b))
        fail(CtasConversionReason::Unsupported, {kDs + "electrical.configurationPins"},
             "configuration pins are lowered for the constant-on-time part form only, and the law is '" + scheme + "'");
    if (has_integrated_switches(peas) || uses_internal_sense(b) || is_cot_part_form(b) || is_unclocked_part_scheme(b))
        return lower_converter_ic(peas, ctrl, b, scheme, name, context, logicDrive);
    // Part form (controlLaw.currentSense): the clock is the part's oscillator at the circuit's
    // timing component, and the sense gain applied to the CS pin voltage is internalGain (R_i = internalGain x
    // R_shunt, which current_sense_gain checks the caller supplied). Behavioural form: the block's own values.
    const bool partForm = uses_part_form(peas);
    const bool currentSense = b.contains("currentSense");
    if (currentSense) current_sense_gain(peas, context);   // validates the part form + needs the circuit's shunt
    else if (partForm) part_form_ramp(b);              // validates the voltage-mode part form
    else check_design_values_on_part(b);
    auto clock = [&]() -> double {
        if (!partForm) return req_num(b, "switchingFrequency");
        return *lowered_switching_frequency(peas, context);   // throws when the part has no usable clock
    };
    auto sense = [&]() -> double {
        return currentSense ? part_form_internal_gain(b) : req_num(b, "currentSenseGain");
    };
    // The duty limits the part's clock and pins add on top of maximumDutyCycle (CTAS 428f8d0); the smallest wins.
    auto tighten = [&](double d) { law->forcedDutyLimit = law->forcedDutyLimit ? std::min(*law->forcedDutyLimit, d) : d; };
    const std::optional<OnOffTimeOscillator> onOff = on_off_time_oscillator(peas);
    const std::optional<DutyCycleClamp> dcl = duty_cycle_clamp(peas);
    const std::optional<LineDutyLimiter> ldl = line_duty_limiter(peas);
    if ((onOff || dcl || ldl) && scheme != "voltageModePWM" && scheme != "peakCurrentMode")
        fail(CtasConversionReason::Unsupported, {b.field("controlScheme")},
             "an onOffTimeR clock, a dutyCycleClamp or a lineDutyLimiter is lowered for voltageModePWM and peakCurrentMode, "
             "and the law is '" + scheme + "'");
    if (onOff) {
        const OnOffTimes t = on_off_times(peas, *onOff, context);
        tighten(t.onTime / (t.onTime + t.offTime));
    }
    if (dcl) {
        if (!context.dutyClampPinRatio)
            fail(CtasConversionReason::MissingCircuitValue, {"context.dutyClampPinRatio"},
                 "the part's duty clamp is set by V(" + dcl->pin + ") / V(" + dcl->referencePin + "), and the circuit gave no ratio");
        if (!(*context.dutyClampPinRatio > 0.0 && *context.dutyClampPinRatio <= 1.0))
            fail(CtasConversionReason::InvalidCircuitValue, {"context.dutyClampPinRatio"}, "the duty clamp pin ratio must lie in (0, 1]");
        tighten(dcl->fraction * *context.dutyClampPinRatio);
    }
    if (ldl) {
        if (scheme != "peakCurrentMode")
            fail(CtasConversionReason::Unsupported, {b.field("lineDutyLimiter")}, "a lineDutyLimiter is lowered for peakCurrentMode only");
        if (!context.lineLimiterPinVoltage)
            fail(CtasConversionReason::MissingCircuitValue, {"context.lineLimiterPinVoltage"},
                 "the part limits its duty by the voltage on pin '" + ldl->pin + "', and the circuit gave none");
        // Refused outside the printed rows over the whole operating range (Alf ruling 206); inside, the leaf follows it.
        line_duty_limit(*ldl, context.lineLimiterPinVoltage->minimum, "context.lineLimiterPinVoltage.minimum");
        line_duty_limit(*ldl, context.lineLimiterPinVoltage->maximum, "context.lineLimiterPinVoltage.maximum");
        law->lineLimiterPoints = ldl->points;
    }
    // Alternating outputs (gateDrive.outputArrangement): the forced off time closes every clock cycle, a
    // duty limit 1 - t_off f on top of the law's own. Lowered for the clocked PWM schemes only.
    if (const std::optional<AlternatingGateDrive> alt = alternating_gate_drive(peas)) {
        if (scheme != "voltageModePWM" && scheme != "peakCurrentMode")
            fail(CtasConversionReason::Unsupported, {b.field("controlScheme"), kArr},
                 "alternating gate outputs are lowered for voltageModePWM and peakCurrentMode, and the law is '" + scheme + "'");
        const double fsw = clock();
        const double toff = forced_off_time(peas, *alt, context);
        const double limit = 1.0 - toff * fsw;
        if (!(limit > 0.0))
            fail(CtasConversionReason::InvalidCircuitValue,
                 {alt->oscillatorOffTime ? std::string("context.offTimeResistance")
                  : alt->forcedOffProgramming ? std::string("context.forcedOffProgramming") : kArr + ".forcedOffTime.value"},
                 "the forced off time " + num(toff) + " s is not shorter than the clock period " + num(1.0 / fsw) + " s");
        tighten(limit);
    }
    if (scheme == "synchronousRectifier")   return lower_synchronous_rectifier(ctrl, b, name);
    if (scheme == "voltageModePWM") {
        // Clock, then ramp: the order the behavioural lowering read switchingFrequency / rampAmplitude in.
        const double fsw = clock();
        return lower_voltage_mode_pwm(b, name, fsw, *ramp_setting(peas));
    }
    if (scheme == "peakCurrentMode")        return lower_peak_current_mode(ctrl, b, name, clock(), sense(),
                                                                       context, solver_voltage_tolerance(context));
    if (scheme == "constantOnTime")         return lower_constant_on_time(b, name);
    if (scheme == "frequencyControl")       return lower_frequency_control(b, name);
    if (scheme == "pfcAverageCurrentMode")  return lower_pfc_average_current_mode(b, name, clock(), sense());
    if (scheme == "quasiResonant")          return lower_quasi_resonant(b, name, sense(),
                                                                    solver_voltage_tolerance(context));
    fail(CtasConversionReason::Unsupported, {b.field("controlScheme")},
         "controlScheme '" + scheme + "' not supported "
         "(synchronousRectifier|voltageModePWM|peakCurrentMode|constantOnTime|frequencyControl|"
         "pfcAverageCurrentMode|quasiResonant)");
}

} // namespace CTAS
