#include "CtasConverter.hpp"
#include "DimensionJson.hpp"
#include <algorithm>
#include <cmath>
#include <optional>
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

// Field access on the behavioral block. No magic defaults: a missing field the lowering needs
// is an error (the schema documents no default for any of them — driveHigh/driveLow included).
std::string req_str(const json& b, const char* k) {
    if (!b.contains(k))
        throw std::runtime_error("ctas_to_cias: behavioral block is missing required '" +
                                 std::string(k) + "'");
    return b.at(k).get<std::string>();
}
double req_num(const json& b, const char* k) {
    if (!b.contains(k))
        throw std::runtime_error("ctas_to_cias: behavioral block is missing '" +
                                 std::string(k) + "' (no documented default exists)");
    return b.at(k).get<double>();
}
std::optional<double> opt_num(const json& b, const char* k) {
    if (!b.contains(k)) return std::nullopt;
    return b.at(k).get<double>();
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

json lower_synchronous_rectifier(const json& b, const std::string& name) {
    const std::string sensing = req_str(b, "sensing");
    const double vHigh = req_num(b, "driveHigh");
    const double vLow  = req_num(b, "driveLow");
    // threshold: commutation point on the sensed signal; absent = 0 (sign crossing), matching
    // the ideal-commutation semantics. hysteresis: schema documents "0 (or absent) is ideal".
    const double thr   = b.value("threshold", 0.0);
    const double hyst  = b.value("hysteresis", 0.0);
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
json lower_voltage_mode_pwm(const json& b, const std::string& name) {
    const double fsw  = req_num(b, "switchingFrequency");
    const double ramp = req_num(b, "rampAmplitude");
    const double vH   = req_num(b, "driveHigh");
    const double vL   = req_num(b, "driveLow");
    const std::optional<double> dmax = opt_num(b, "maximumDutyCycle");
    if (dmax && (*dmax <= 0.0 || *dmax >= 1.0))
        throw std::runtime_error("ctas_to_cias: maximumDutyCycle must lie in (0, 1)");

    json leaf; leaf["name"] = name;
    leaf["ports"] = json::array({port("errP"), port("errM"), port("gate")});
    json comps = json::array({comp("Ramp", oscillator_atom("sawtooth", fsw, ramp, 0.0)),
                              comp("Cmp",  comparator_atom(vH, vL))});
    json conns = json::array({cn("ramp", {C("Ramp","outPlus"), C("Cmp","inMinus")}),
                              cn("gate", {C("Cmp","out"), P("gate")})});
    if (dmax) {
        comps.push_back(comp("Clamp", controlled_v_atom(
            "min(v(in,ref),(" + num(*dmax * ramp) + "))")));
        conns.push_back(cn("errP", {P("errP"), C("Clamp","in")}));
        conns.push_back(cn("errM", {P("errM"), C("Ramp","outMinus"), C("Clamp","ref")}));
        conns.push_back(cn("ctl",  {C("Clamp","out"), C("Cmp","inPlus")}));
    } else {
        conns.push_back(cn("errP", {P("errP"), C("Cmp","inPlus")}));
        conns.push_back(cn("errM", {P("errM"), C("Ramp","outMinus")}));
    }
    leaf["components"] = comps;
    leaf["connections"] = conns;
    return leaf;
}

// ── peakCurrentMode (RFC 0001 §6.2) ───────────────────────────────────────────────────────────
//
// TDAS square clock (duty 0.05 — the narrow set pulse of the clock template; amplitude 1/offset 0
// are its internal logic levels, matched by the latch setThreshold 0.5) sets a reset-dominant
// TDAS latch whose output rails are driveHigh/driveLow. A `controlled` block forms the comparator
// signal Ri*v(isenseP,isenseM) (+ the slope-compensation sawtooth when slopeCompensation [V/s] is
// present, emitted as a same-frequency sawtooth of amplitude slopeCompensation*T volts); the
// reset comparator (internal 0/1 logic) trips when that signal reaches the differential error
// (errP/errM) — the peak-current comparison. The sensed current enters as a voltage on
// isenseP/isenseM carrying 1 V/A (the TAS stage wires a current sense there); currentSenseGain
// Ri [V/A] is applied inside. maximumDutyCycle present -> a second comparator on a sawtooth at
// the clock frequency (high past dmax of each period) is OR'd (max()) into the latch reset.
json lower_peak_current_mode(const json& b, const std::string& name) {
    const double fsw = req_num(b, "switchingFrequency");
    const double ri  = req_num(b, "currentSenseGain");
    const double vH  = req_num(b, "driveHigh");
    const double vL  = req_num(b, "driveLow");
    const std::optional<double> slope = opt_num(b, "slopeCompensation");
    const std::optional<double> dmax  = opt_num(b, "maximumDutyCycle");
    if (dmax && (*dmax <= 0.0 || *dmax >= 1.0))
        throw std::runtime_error("ctas_to_cias: maximumDutyCycle must lie in (0, 1)");

    json leaf; leaf["name"] = name;
    leaf["ports"] = json::array({port("errP"), port("errM"),
                                 port("isenseP"), port("isenseM"), port("gate")});
    std::string senseExpr = "(" + num(ri) + ")*v(isP,isM)";
    if (slope) senseExpr += "+v(rampP,rampM)";
    json comps = json::array({
        comp("Clk",   oscillator_atom("square", fsw, 1.0, 0.0, 0.05)),
        comp("Sense", controlled_v_atom(senseExpr)),
        comp("CmpR",  comparator_atom(1.0, 0.0)),
        comp("Latch", latch_atom(0.5, 0.5, vH, vL, "reset"))});
    json conns = json::array({
        cn("clk",     {C("Clk","outPlus"),  C("Latch","setPlus")}),
        cn("isenseP", {P("isenseP"), C("Sense","isP")}),
        cn("isenseM", {P("isenseM"), C("Sense","isM")}),
        // The sense block rides on errM so the reset comparator sees sense - (errP-errM).
        cn("errM",    {P("errM"), C("Sense","ref")}),
        cn("errP",    {P("errP"), C("CmpR","inMinus")}),
        cn("sense",   {C("Sense","out"), C("CmpR","inPlus")}),
        cn("gate",    {C("Latch","outPlus"), P("gate")})});
    // Internal logic reference (see the net-"0" note above): clock return, latch returns, and
    // the OR block's reference all share SPICE ground.
    json gnd = json::array({C("Clk","outMinus"), C("Latch","setMinus"),
                            C("Latch","resetMinus"), C("Latch","outMinus")});
    if (slope) {
        // slopeCompensation [V/s] over one period T = slope/fsw volts of sawtooth amplitude.
        // The sawtooth return and the sense block's rampM pin sit on ground (the sawtooth needs
        // a DC reference — a floating source pair sensed only by a B-source is singular).
        comps.push_back(comp("Slope", oscillator_atom("sawtooth", fsw, *slope / fsw, 0.0)));
        conns.push_back(cn("slopeP", {C("Slope","outPlus"), C("Sense","rampP")}));
        gnd.push_back(C("Slope","outMinus"));
        gnd.push_back(C("Sense","rampM"));
    }
    if (dmax) {
        comps.push_back(comp("RampD", oscillator_atom("sawtooth", fsw, 1.0, 0.0)));
        comps.push_back(comp("CmpD",  comparator_atom(1.0, 0.0, *dmax)));
        comps.push_back(comp("OrR",   controlled_v_atom("max(v(a,ref),v(b,ref))")));
        conns.push_back(cn("rampD",   {C("RampD","outPlus"), C("CmpD","inPlus")}));
        conns.push_back(cn("rstPwm",  {C("CmpR","out"), C("OrR","a")}));
        conns.push_back(cn("rstDuty", {C("CmpD","out"), C("OrR","b")}));
        conns.push_back(cn("reset",   {C("OrR","out"), C("Latch","resetPlus")}));
        gnd.push_back(C("RampD","outMinus"));
        gnd.push_back(C("CmpD","inMinus"));
        gnd.push_back(C("OrR","ref"));
    } else {
        conns.push_back(cn("reset", {C("CmpR","out"), C("Latch","resetPlus")}));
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
json lower_constant_on_time(const json& b, const std::string& name) {
    const double onTime = req_num(b, "onTime");
    const double vH = req_num(b, "driveHigh");
    const double vL = req_num(b, "driveLow");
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
json lower_frequency_control(const json& b, const std::string& name) {
    const double f0 = req_num(b, "centerFrequency");
    const double k  = req_num(b, "vcoGain");
    const double vH = req_num(b, "driveHigh");
    const double vL = req_num(b, "driveLow");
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
json lower_pfc_average_current_mode(const json& b, const std::string& name) {
    const double fsw = req_num(b, "switchingFrequency");
    const double ri  = req_num(b, "currentSenseGain");
    const double vH  = req_num(b, "driveHigh");
    const double vL  = req_num(b, "driveLow");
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
const json* datasheet_of(const json& ctrl) {
    if (!ctrl.contains("manufacturerInfo")) return nullptr;
    const json& m = ctrl.at("manufacturerInfo");
    if (!m.is_object() || !m.contains("datasheetInfo") || !m.at("datasheetInfo").is_object())
        return nullptr;
    return &m.at("datasheetInfo");
}

std::optional<std::string> category_of(const json& ctrl) {
    const json* ds = datasheet_of(ctrl);
    if (!ds || !ds->contains("function") || !ds->at("function").contains("category"))
        return std::nullopt;
    return ds->at("function").at("category").get<std::string>();
}

const char* kDs = "manufacturerInfo.datasheetInfo.";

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
        missing.push_back(std::string(kDs) + "electrical.referenceVoltage");
    if (!el || !el->contains("shuntReference") ||
        !el->at("shuntReference").contains("dynamicImpedance"))
        missing.push_back(std::string(kDs) + "electrical.shuntReference.dynamicImpedance");
    if (!missing.empty())
        fail(CtasConversionReason::MissingDatasheetField, missing,
             "shunt regulator '" + name + "' cannot be lowered: the record lacks " + joined(missing));
    const double vref = PEAS::resolve_dimensional_values(el->at("referenceVoltage"));
    const double zka = el->at("shuntReference").at("dynamicImpedance").get<double>();
    if (!(zka > 0.0))
        fail(CtasConversionReason::InvalidDatasheetValue,
             {std::string(kDs) + "electrical.shuntReference.dynamicImpedance"},
             "shunt regulator '" + name + "' states dynamicImpedance " + num(zka) +
                 " ohm: a zero dynamic impedance has no finite realization");

    // Compliance floor: the stated minimum of the programmable cathode range, else 0 V.
    double vfloor = 0.0;
    const json& sr = el->at("shuntReference");
    if (sr.contains("adjustableRange") && sr.at("adjustableRange").contains("minimum")) {
        vfloor = sr.at("adjustableRange").at("minimum").get<double>();
        if (!(vfloor > 0.0))
            fail(CtasConversionReason::InvalidDatasheetValue,
                 {std::string(kDs) + "electrical.shuntReference.adjustableRange.minimum"},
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
    const std::string gdPath = std::string(kDs) + "electrical.gateDrive.";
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
    const double vih = gd->at("inputThresholdHigh").get<double>();
    const double vil = gd->at("inputThresholdLow").get<double>();
    const double tpd = gd->at("propagationDelay").get<double>();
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
json lower_quasi_resonant(const json& b, const std::string& name) {
    const double ri   = req_num(b, "currentSenseGain");
    const double fmax = req_num(b, "maximumFrequency");
    const double vval = req_num(b, "valleyDetectThreshold");
    const double vH   = req_num(b, "driveHigh");
    const double vL   = req_num(b, "driveLow");
    const std::optional<double> blank = opt_num(b, "blankingTime");
    if (b.contains("maximumDutyCycle"))
        fail(CtasConversionReason::Unsupported, {"behavioral.maximumDutyCycle"},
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
        comp("CmpR",  comparator_atom(1.0, 0.0)),
        comp("Latch", latch_atom(0.5, 0.5, vH, vL, "reset"))});
    std::vector<json> gate = {C("Latch", "outPlus"), P("gate"), C("Tmin", "trgPlus")};
    std::vector<json> gnd = {C("Tmin", "trgMinus"), C("Tmin", "outMinus"), C("Arm", "ref"),
                             C("Latch", "setMinus"), C("Latch", "resetMinus"),
                             C("Latch", "outMinus")};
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

// A behavioral switchingFrequency and the part's own oscillator must agree: the curve value is
// the part's physics at the circuit's R_T / C_T, so a disagreeing law is a contradiction, not an
// override. Relative tolerance 1e-6 absorbs floating-point round-trip only.
void check_switching_frequency(const json& peas, const json& b, const CtasContext& ctx) {
    if (!b.contains("switchingFrequency")) return;
    const std::optional<double> fOsc = oscillator_frequency(peas, ctx);
    if (!fOsc) return;
    const double fLaw = b.at("switchingFrequency").get<double>();
    if (std::abs(fLaw - *fOsc) > 1e-6 * std::abs(*fOsc))
        fail(CtasConversionReason::InvalidDatasheetValue,
             {"behavioral.switchingFrequency", std::string(kDs) + "electrical.oscillator"},
             "behavioral switchingFrequency " + num(fLaw) + " Hz disagrees with the part's "
             "oscillator, " + num(*fOsc) + " Hz at the circuit's timing component");
}

} // namespace

std::optional<double> oscillator_frequency(const json& peas, const CtasContext& ctx) {
    const json& ctrl = controller_of(peas);
    const json* ds = datasheet_of(ctrl);
    if (!ds || !ds->contains("electrical") || !ds->at("electrical").contains("oscillator"))
        return std::nullopt;
    const json& osc = ds->at("electrical").at("oscillator");
    const std::string path = std::string(kDs) + "electrical.oscillator";
    if (!osc.contains("programming"))
        fail(CtasConversionReason::MissingDatasheetField, {path + ".programming"},
             "electrical.oscillator has no programming");
    const std::string prog = osc.at("programming").get<std::string>();
    if (prog == "variable") return std::nullopt;
    if (prog == "fixed") {
        if (!osc.contains("fixedFrequency"))
            fail(CtasConversionReason::MissingDatasheetField, {path + ".fixedFrequency"},
                 "a 'fixed' oscillator states no fixedFrequency");
        return PEAS::resolve_dimensional_values(osc.at("fixedFrequency"));
    }
    if (prog != "resistor" && prog != "capacitor" && prog != "resistorCapacitor")
        fail(CtasConversionReason::Unsupported, {path + ".programming"},
             "unknown oscillator programming '" + prog + "'");
    if (!osc.contains("frequencyCurve"))
        fail(CtasConversionReason::MissingDatasheetField, {path + ".frequencyCurve"},
             "a '" + prog + "'-programmed oscillator states no frequencyCurve");
    const json& curve = osc.at("frequencyCurve");
    const std::string cpath = path + ".frequencyCurve";
    if (prog == "capacitor") {
        if (!ctx.timingCapacitance)
            fail(CtasConversionReason::MissingCircuitValue, {"context.timingCapacitance"},
                 "the part's frequency is set by C_T and the circuit's C_T was not supplied");
        return curve_log_log(curve, *ctx.timingCapacitance, cpath, "C_T");
    }
    if (!ctx.timingResistance)
        fail(CtasConversionReason::MissingCircuitValue, {"context.timingResistance"},
             "the part's frequency is set by R_T and the circuit's R_T was not supplied");
    if (prog == "resistorCapacitor") {
        // The curve is f(R_T) at ONE stated C_T: it can be read only at that C_T.
        if (!curve.contains("conditions") || !curve.at("conditions").contains("timingCapacitance"))
            fail(CtasConversionReason::MissingDatasheetField, {cpath + ".conditions.timingCapacitance"},
                 "a resistorCapacitor frequencyCurve must state its C_T in conditions.timingCapacitance");
        if (!ctx.timingCapacitance)
            fail(CtasConversionReason::MissingCircuitValue, {"context.timingCapacitance"},
                 "the part's frequency is set by R_T and C_T and the circuit's C_T was not supplied");
        const double ctCurve = curve.at("conditions").at("timingCapacitance").get<double>();
        if (std::abs(*ctx.timingCapacitance - ctCurve) > 1e-6 * std::abs(ctCurve))
            fail(CtasConversionReason::OutOfCurveRange, {cpath + ".conditions.timingCapacitance"},
                 "the datasheet curve is stated at C_T = " + num(ctCurve) + " F and the circuit's "
                 "C_T is " + num(*ctx.timingCapacitance) + " F");
    }
    return curve_log_log(curve, *ctx.timingResistance, cpath, "R_T");
}

json ctas_to_cias(const json& peas, const PEAS::Fidelity& /*fidelity*/, const std::string& name,
                  const CtasContext& context) {
    const json& ctrl = controller_of(peas);
    if (!ctrl.contains("behavioral")) {
        // A real part without an ideal law: lowered from its record where a datasheet
        // realization exists, otherwise a typed refusal naming the missing block.
        const std::optional<std::string> category = category_of(ctrl);
        if (category && *category == "shuntRegulator") return lower_shunt_regulator(ctrl, name);
        if (category && *category == "gateDriver")     return lower_gate_driver(ctrl, name);
        fail(CtasConversionReason::MissingBehavioralModel, {"controller.behavioral"},
             "controller '" + name + "'" + (category ? " (category " + *category + ")" : "") +
                 " has no 'behavioral' block and no datasheet realization exists for its "
                 "category (only shuntRegulator and gateDriver are lowered from the record)");
    }
    const json& b = ctrl.at("behavioral");
    // controlScheme is the schema's oneOf discriminator; each scheme's lowering pulls exactly the
    // fields its branch carries. No magic defaults anywhere: a field the lowering needs (the
    // drive rails included — the schema documents no default for them) must be present or we
    // throw; optionals whose ABSENCE has a documented meaning (no clamp, no slope compensation,
    // no blanking, zero dead time) simply omit the corresponding sub-network.
    const std::string scheme = req_str(b, "controlScheme");
    check_switching_frequency(peas, b, context);
    if (scheme == "synchronousRectifier")   return lower_synchronous_rectifier(b, name);
    if (scheme == "voltageModePWM")         return lower_voltage_mode_pwm(b, name);
    if (scheme == "peakCurrentMode")        return lower_peak_current_mode(b, name);
    if (scheme == "constantOnTime")         return lower_constant_on_time(b, name);
    if (scheme == "frequencyControl")       return lower_frequency_control(b, name);
    if (scheme == "pfcAverageCurrentMode")  return lower_pfc_average_current_mode(b, name);
    if (scheme == "quasiResonant")          return lower_quasi_resonant(b, name);
    fail(CtasConversionReason::Unsupported, {"behavioral.controlScheme"},
         "controlScheme '" + scheme + "' not supported "
         "(synchronousRectifier|voltageModePWM|peakCurrentMode|constantOnTime|frequencyControl|"
         "pfcAverageCurrentMode|quasiResonant)");
}

} // namespace CTAS
