#pragma once

// CtasConverter — "generate a CIAS element (leaf) from a CTAS controller".
//
// ctas_to_cias(peas, fidelity) lowers a CTAS `controller` to a CIAS brick built from AAS/TDAS/PEAS
// behavioral atoms — the "controller as one part" route (the topology places a single controller
// component; this expands it). Driven by the controller's control law, a complete oneOf keyed by controlScheme
// (PEAS-RFC 0001 §5.3; recipes per §6), which has two homes and never both:
//   - an ideal model (no manufacturerInfo): `controller.behavioral`;
//   - a catalogue part: `manufacturerInfo.datasheetInfo.controlLaw`, the law as its sheet prints it ("part form" below).
//     `behavioral` on a part is refused: DesignValueOnPart.
//
// Converter ICs with integrated switches (ABT #3541, CTAS 83ccfde; electrical.integratedPowerStage.switches): the leaf
// has no gate port. The scheme's latch state q (0 / 1 logic) drives each switch as a PEAS controlled current between its
// ports sw<i>D / sw<i>S, I = V(d,s) (x / R_on + (1 - x) / R_off), x = q for the main switch and
// qs = (1 - q)(1 - z) for the synchronous one (z: the diode-emulation / negative-limit latch, absent when the part
// prints neither limit). R_on is the printed row at CtasContext::junctionTemperature; R_off is the printed
// offStateLeakage (V / I) or a staged vendor-model value, else VendorModelValueNotStored. The printed current
// comparators act on I = V(d,s) x / R_on: peak (main) ends the on-time, valley (synchronous) holds the next one off.
// Lowered schemes: peakCurrentMode with the internal sense {switch: main, transresistance}
// (electrical.slopeCompensation.ramp printed),
// the constantOnTime part form (onTimeLaw, an on-time state integrated cycle by cycle, see lower_cot_integrated) and
// constantOffTime (offTimeLaw). hystereticCurrentMode and valleyCurrentConstantOnTime refuse
// (VendorModelValueNotStored: their error-to-current law is not printed); a wired bootstrap pin refuses
// (VendorModelValueNotStored, the recharge diode is not printed), a wired VCC pin refuses (Unsupported: CTAS has no
// regulator slot).
//
// Supported controlScheme values and brick interfaces:
//   - synchronousRectifier : AAS comparators commutate the SR gates. Two sensing modes:
//       "current"     — two comparators on the tank-current sign; ports senseP/senseM/gA/gB.
//                       Two-level form (turnOnThreshold/turnOffThreshold, optional minimumOnTime/
//                       minimumOffTime): per diagonal a turn-on and a turn-off comparator, a TDAS
//                       set/reset latch, a minimum-on one-shot masking reset, a re-arm flag and a
//                       minimum-off one-shot masking set (see lower_sync_rect_two_level).
//       "drainSource" — four comparators, per-switch body-diode emulation; ports
//                       nodeC/nodeD/vSense/gSense + gE/gF/gG/gH. One-level form only.
//   - voltageModePWM       : TDAS sawtooth ramp + AAS comparator; ports errP/errM/gate.
//                            maximumDutyCycle -> controlled min() clamp on the error.
//                            Part form with ramp inputFeedForward: + ports rampInP/rampInM (input pin,
//                            controller ground); a controlled source scales a unit sawtooth by
//                            fractionOfInput * V(rampInP, rampInM).
//   - peakCurrentMode      : TDAS square clock -> EDGE-SET, reset-dominant TDAS latch (set once per
//                            clock rising edge through a set-dominant arm latch re-armed while the
//                            clock is low and consumed by turn-on or reset); comparator of
//                            Ri*isense (+ slope-comp sawtooth) vs error resets it; ports
//                            errP/errM/isenseP/isenseM/gate (isense carries 1 V/A); a part whose ramp a
//                            pin's voltage sets adds rampInP/rampInM (that pin, controller ground).
//                            maximumDutyCycle -> second comparator OR'd into reset.
//   - constantOnTime       : feedback comparator -> TDAS monostable (onTime, non-retriggerable);
//                            ports errP/errM/gate. minimumOffTime -> blanking one-shot gating
//                            the trigger.
//   - frequencyControl     : TDAS triangle VCO (centerFrequency, vcoGain) + two comparators at
//                            0.5±delta for complementary gates with dead time; ports
//                            errP/errM/gateA/gateB. minimum/maximumFrequency -> controlled
//                            min()/max() clamp on the control voltage.
//   - pfcAverageCurrentMode: AAS multiplier (line shape × error) -> current reference; controlled
//                            current-error block -> AAS integrator -> PWM comparator on a unit
//                            sawtooth at switchingFrequency; ports line/err/isenseP/isenseM/gate
//                            (line/err are ground-referenced single-ended).
//
// Drive rails: driveHigh/driveLow have no documented schema default — every scheme REQUIRES them
// and throws when absent (no fabricated rails), consistent with the synchronousRectifier lowering —
// unless the part states electrical.gateDrive.outputLevels (see below), which replaces them. An ideal behavioral block
// states its own; a catalogue part's law never does, so the caller gives them in CtasContext::driveHigh / driveLow.
//
// Input `peas` is a PEAS/CTAS controller document — {"controller": {...}} (optionally under no wrapper).
// Output is a CIAS leaf as JSON, consumed by the CIAS converter; never persisted.

//
// Real parts without a control law (ABT #2705) are lowered from their datasheet record when
// a datasheet realization exists, and refuse with a typed CtasConversionError otherwise:
//   - shuntRegulator (TL431 class): leaf ports cathode / anode / ref. One controlled current sink
//     across cathode->anode, I_k = max(0, (V(ref,anode) - V_ref) / Z_ka), V_ref = the resolved
//     electrical.referenceVoltage, Z_ka = the resolved electrical.shuntReference.dynamicImpedance.
//   - gateDriver (singleLow / singleHigh): leaf ports in / out / vdd / gnd. A TDAS latch is set
//     above V_IH and reset below V_IL (thresholds scaled by V(vdd,gnd)/inputThresholdSupplyVoltage
//     for inputLogic 'vddReferenced'), delayed by propagationDelay, and the output FOLLOWS the
//     vdd port: V(out,gnd) = V(vdd,gnd) * state. gateDrive.driveVoltage is a supply RANGE and is
//     never used to pick a rail.
//   - every other category: MissingBehavioralModel (missing = the absent law's path).
//   - quasiResonant behavioral scheme: valley comparator + blanking / minimum-period one-shots +
//     peak-current reset into a reset-dominant latch; ports errP/errM/isenseP/isenseM/auxP/auxM/gate.
//
// Oscillator (electrical.oscillator): the part's f_SW comes from the datasheet's own curve read
// at the circuit's R_T / C_T (CtasContext), log-log interpolated, OutOfCurveRange outside it. A
// catalogue part's controlLaw may not state the design values the circuit sets (switchingFrequency /
// currentSenseGain / rampAmplitude): DesignValueOnPart (CTAS controller.json).
//
// Internal error amplifier (ABT #2730, Alf 2026-12-02): when the circuit closes the loop through the part's own
// FB / COMP pins (CtasContext::internalErrorAmplifier), the leaf's errP / errM ports are replaced by
//   fb     the amplifier's inverting input (the FB pin),
//   comp   its output (the COMP pin), which is also the error the modulator compares with its ramp,
//   ampRef the controller's ground, the amplifier's and the reference's return,
// and the amplifier is modelled from electrical.errorAmplifier with no constant the record does not state:
//   'voltage'          a single pole from the printed open-loop gain and gain-bandwidth, built as a state node
//                      (tau dv/dt = A0 (V_ref - V_fb) - v, tau = 1 / (2 pi f_p)) and an ideal voltage output;
//   'transconductance' an ideal current source gm (V_ref - V_fb) clamped to the printed source / sink currents,
//                      driving the design's own COMP network.
// The non-inverting input is electrical.referenceVoltage (resolved). The printed COMP levels
// (errorAmplifier.outputLevels {high?, low?}, CTAS 3abdfaa), each v(referencePin) + level read on the leaf ports
// eaHighRef / eaLowRef, limit the output: the voltage type limits its pole STATE (the current into it goes to zero at
// a level, so the state stops there and leaves at 2 pi GBW e once the error reverses; ABT #3560), the
// transconductance type stops driving COMP outward at a level (it still drives back toward the window). A side the record does not print is not limited; a caller that closes a
// switching loop through an amplifier missing a side must refuse (Kirchhoff does). See error_amplifier().
//
// Gate drive output levels (CTAS 404684e, electrical.gateDrive.outputLevels): a catalogue part that states them
// may not be given drive rails as well (DesignValueOnPart). The scheme then runs on internal 0 / 1 logic
// and each gate output becomes a behavioural source on the part's pin voltages, read on extra leaf ports:
//   railToRail  {highPin, lowPin}     gate = v(drvLow) + (v(drvHigh) - v(drvLow)) * q
//   belowSupply {supplyPin, swing}    gate = v(drvSupply) - swing * (1 - q)       (swing resolved, nominal first)
//   regulated   {referencePin, level} gate = v(drvRef) + level * q                (level resolved)
// where x = q for onLevel "high" and x = 1 - q for onLevel "low" (CTAS 3abdfaa), q = 1 for the scheme's "on" state
// (the latch / comparator high). TPS40200 (belowSupply, onLevel low): gate = v(VDD) - swing * q. See gate_drive_levels().

#include <nlohmann/json.hpp>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include "Fidelity.hpp"

namespace CTAS {

// Why a controller could not be lowered. Callers branch on this, never on the message text.
enum class CtasConversionReason {
    MissingBehavioralModel,  // no control law and no datasheet realization for the category
    MissingDatasheetField,   // the category has a datasheet realization; these record fields are absent
    InvalidDatasheetValue,   // a stated record value cannot be realized (e.g. V_IH < V_IL, Z_ka = 0)
    MissingCircuitValue,     // the record needs a value from the circuit (R_T / C_T) not supplied
    OutOfCurveRange,         // the circuit's value lies outside the datasheet curve
    Unsupported,             // a stated configuration this lowering does not realize
    InvalidCircuitValue,     // a value read from the circuit cannot be realized (e.g. a shunt of 0 ohm)
    DesignValueOnPart,       // a part-form block also states a design
                             // value (switchingFrequency / currentSenseGain / rampAmplitude) the circuit must set
                             // (CTAS c633e52, c9bf2fb), or a catalogue part carries an ideal behavioral block
    MissingBehavioralField,  // the control law lacks a field its scheme's lowering needs and the schema
                             // documents no default for (e.g. driveHigh / driveLow); missing() names it
    MissingSimulationSetting,  // the lowering needs a setting of the simulation that will run the leaf (the
                               // solver's voltage tolerance, CtasContext::solverVoltageTolerance) and none is given
    InvalidSimulationSetting,  // a simulation setting in the context cannot be realized (e.g. a tolerance <= 0)
    InvalidBehavioralValue,    // a stated behavioral value cannot be realized (e.g. an SR minimumOnTime <= 0);
                               // missing() names the fields
    UnmodelledOperatingRegion, // the operating point lies where the part runs a mode its sheet does not print (the
                               // four-switch buck-boost's transition region near V_IN = V_OUT); missing() names the
                               // values that put it there
    VendorModelValueNotStored, // the lowering needs a quantity the datasheet does not print (switch off-state
                               // resistance, bootstrap recharge, VCC regulator, internal compensation / ripple, ...).
                               // Alf 2026-12-10: such values come from the vendor's own simulation model, and none is
                               // stored for this part (the PEAS provenance kind manufacturerSimulationModel has not
                               // landed, or the vendor model is encrypted and awaits black-box characterisation). The
                               // caller may stage readable model values in CtasContext::vendorModelValues. missing()
                               // names each quantity as '<record path>#<quantity>'.
    NoFrequencySolution,       // a printed oscillator equation that must be solved for f (polynomialRC) has no f > 0 at
                               // the circuit's R_T / C_T. (Solutions all further outside it: OutOfCurveRange.)
    AmbiguousFrequencySolution,// several f inside validRange solve that equation: the sheet does not say which one
                               // the part runs at
    UnprintedBehaviour,        // the part's behaviour at the operating point is only drawn, not printed, and no ruling
                               // says how to read the drawing (UCC28610 t_S and V_CL between the printed corners,
                               // Alf ruling 206); missing() names the fields
    StrapNotListed,            // the circuit's strap on a configuration pin (electrical.configurationPins, Alf ruling 218)
                               // matches no printed row: an open pin the table does not list (TPS62903 must not float), a
                               // resistor between two decode windows; missing() names the context strap and the settings
    AmbiguousStrap             // the circuit's strap matches more than one printed row (overlapping decode windows);
                               // missing() names the strap of every matching row
};

class CtasConversionError : public std::runtime_error {
public:
    CtasConversionError(CtasConversionReason reason, std::vector<std::string> missing,
                        const std::string& message)
        : std::runtime_error(message), reason_(reason), missing_(std::move(missing)) {}
    CtasConversionReason reason() const noexcept { return reason_; }
    // Document paths of the absent / offending fields (relative to the controller object).
    const std::vector<std::string>& missing() const noexcept { return missing_; }

private:
    CtasConversionReason reason_;
    std::vector<std::string> missing_;
};

// What the circuit connects a configuration pin (electrical.configurationPins[].pin, Alf ruling 218) to, as the caller
// reads it from the circuit: the analog ground (TiedLow), a rail at or above the printed high threshold (TiedHigh),
// exactly one resistor to the analog ground (ResistorToGround, its NOMINAL value in ohm), nothing (Open).
struct ConfigurationStrap {
    enum class Kind { TiedLow, TiedHigh, ResistorToGround, Open };
    Kind kind = Kind::TiedLow;
    std::optional<double> resistance;   // ohm, ResistorToGround only
};

// Values the controller's record cannot carry because they belong to the circuit around it.
struct CtasContext {
    std::optional<double> timingResistance;   // R_T at electrical.oscillator.programmingPin, ohm
    std::optional<double> timingCapacitance;  // C_T at electrical.oscillator.programmingPin, farad
    // V: the levels the gate output of a catalogue part swings between, for a part whose record states no
    // electrical.gateDrive.outputLevels (without them its lowering is MissingBehavioralField). Refused where they have
    // no use: DesignValueOnPart next to gateDrive.outputLevels; Unsupported on an ideal behavioral block (it states its
    // own), on a controller without a law and on a part with integrated switches.
    std::optional<double> driveHigh, driveLow;
    // Hz, > 0: the clock the circuit drives the part's oscillator programming pin with (another controller's sync
    // output, ABT #3049). When set, a resistor- / capacitor-programmed oscillator runs at it and R_T / C_T are not read.
    std::optional<double> synchronizedFrequency;
    // Degrees, [0, 360): how much later than t = 0 the lowered leaf's clock starts its first cycle, i.e. its delay
    // behind a leaf at the same frequency with no delay (a synchronised controller behind its master). Unset: the leaf
    // is exactly the undelayed one. Unsupported for a leaf without a fixed-frequency clock (or with an active dither).
    std::optional<double> clockPhaseDelay;
    // R_shunt, ohm: the shunt that controlLaw.currentSense.pin senses (part form, CTAS c633e52) — the resistor
    // carrying the switch current to the controller's ground, found in the circuit by the caller.
    std::optional<double> currentSenseResistance;
    // True when the circuit wires the part's feedback pin: the leaf models the part's internal error amplifier
    // (ports fb / comp / ampRef in place of errP / errM). Found by the caller from the record's pins[].
    bool internalErrorAmplifier = false;
    // True when the circuit wires the pins of the part's internal supply (internal_supply): the leaf models the regulator
    // and the lockout that holds the gates off (ports vin / vcc / pgnd, bias with an auxiliary input). The four-switch
    // leaf always models its own and does not read it.
    bool internalSupply = false;
    // True when the circuit wires the part's soft-start pin (soft_start): port ss. Needs internalErrorAmplifier, or
    // errorAmplifierDisabled. The four-switch leaf always models its own and does not read it.
    bool softStart = false;
    // True when the circuit switches the part's error amplifier off (error_amplifier_disable: a multiphase slave) and drives
    // errP / errM from outside. Read with softStart only: such a part does not charge its soft-start pin (LM25122-Q1
    // SNVSAF0B, LM5122 SNVS954H 7.4.4: in slave mode the "10-uA soft-start charging current" is disabled), so the pin only
    // forces diode emulation (SoftStartModel::diodeEmulationBelow). A record without that level gives no port ss.
    // MissingDatasheetField when the record states no errorAmplifier.disable.
    bool errorAmplifierDisabled = false;
    // True when the circuit wires the part's enable pin (enable_input): ports en / enRef. The gates pass only while the
    // pin is above its threshold, and an internal supply runs only above standbyThreshold.
    bool enableInput = false;
    // True when the circuit wires the gate output of the part's disconnect switch (disconnect_switch_gate): ports dg /
    // dgSupply. With internalSupply or enableInput the gate is raised only while they allow the part to run.
    bool disconnectSwitchGate = false;
    // True when the circuit wires the bootstrap pin of a part whose record states electrical.bootstrapChargePump
    // (bootstrap_charge_pump): ports bcpBoot / bcpSw. The pump runs only while the part's own thresholds it names allow it,
    // so those must be modelled too (internalSupply for inputUvlo, enableInput for enable).
    bool bootstrapChargePump = false;
    // V: the absolute voltage tolerance of the solver that runs the leaf (ngspice .options vntol), from the caller
    // that writes the deck. It is the width of the transitions that would otherwise be discontinuous: the current-
    // sense reset comparator (peakCurrentMode / quasiResonant) goes from 0 to 1 over this width of its input,
    // centred on the trip point, and a transconductance amplifier's outward current falls to zero over this width
    // of V(COMP) below (above) a printed output level; a voltage amplifier's pole state is held at a printed level with
    // the slope 1 A per V over this width. A narrower transition is below what the solver resolves; the
    // step it replaced left ngspice no step size to land on (ABT #2730). Required by those lowerings:
    // MissingSimulationSetting when absent, InvalidSimulationSetting when <= 0.
    std::optional<double> solverVoltageTolerance;
    // s: the lag with which the sample-and-hold of an emulated current sense (currentSense.rampPin) follows the amplified
    // valley current while the main switch is off. A setting of the simulation, not a property of the part: the held value is
    // late by this time x the current's fall, so it belongs well below the off-time. Required by that lowering:
    // MissingSimulationSetting when absent, InvalidSimulationSetting when <= 0.
    std::optional<double> sampleTimeConstant;
    // ohm: the resistor the circuit puts on the programmingPin of a programmedByResistor or currentRampByResistor slope ramp
    // (slope_ramp().pin).
    std::optional<double> slopeResistance;
    // Four-switch buck-boost (controlScheme fourSwitchBuckBoost, ABT #3543), all found in the circuit:
    std::optional<double> slopeCapacitance;     // C_SLOPE on electrical.slopeCompensation.ramp.pin, farad
    std::optional<double> modeStrapResistance;  // R_MODE from electrical.modePin.pin to the analog ground, ohm
    enum class StrapTie { AnalogGround, BiasSupply };
    std::optional<StrapTie> modeStrapTie;       // the mode pin tied to the analog ground or to the bias regulator output
    std::optional<double> ditherCapacitance;    // C_DITH on electrical.frequencyDither.pin, farad
    bool ditherDisabled = false;                // the dither pin is tied to the analog ground (the sheet's "dither off")
    // ── converter ICs with integrated switches (ABT #3541, CTAS 83ccfde) ──
    // degC: the junction temperature the integrated switches' R_DS(on) rows are read at (Alf 2026-12-10 ruling 2: the
    // operating point's ambient; self-heating not modelled). Required when a switch prints more than one row, or one row
    // with a stated junctionTemperature.
    std::optional<double> junctionTemperature;
    // ohm: the resistor on the programmingPin of the part's timing law (controlLaw.onTimeLaw inverseInput, or
    // controlLaw.offTimeLaw boostFrequencyResistor), found in the circuit by the caller.
    std::optional<double> lawProgrammingResistance;
    // The part's datasheet pins (pins[].name) the circuit wires. A converter IC whose bootstrap / VCC pins are wired
    // needs their recharge and regulator modelled (Alf 2026-12-10 ruling 13); the lowering reads this set to know.
    std::vector<std::string> wiredPins;
    // The light-load mode the circuit selects through a logic electrical.modePin (the pin's level), when the part has one.
    // With modePinLevel also set, the two must name the same level's lightLoad (InvalidCircuitValue otherwise); with
    // modePinLevel alone, the selected level's lightLoad is used.
    enum class LightLoadMode { ForcedPwm, AutoLightLoad };
    std::optional<LightLoadMode> lightLoadMode;
    // The level the circuit puts on a logic electrical.modePin (ruling 216): tied low, tied high, or left open. An open pin
    // reads as the record's modePin.openLevel (MissingDatasheetField naming it when the sheet does not print one). Read
    // where a level selects more than the light-load mode: controlLaw.rippleSource 'selectedByModePin' needs it
    // (MissingCircuitValue 'context.modePinLevel' when absent).
    enum class ModePinLevel { Low, High, Open };
    std::optional<ModePinLevel> modePinLevel;
    // V, > 0: the output voltage the circuit regulates (V_ref x the FB divider), for an on-time law whose V_OUT is
    // outputVoltageFrom 'regulationSetpoint' (ruling 216; TPS62821 has no output-sense pin). MissingCircuitValue
    // 'context.regulatedOutputVoltage' when such a law needs it and it is absent; InvalidCircuitValue when <= 0.
    std::optional<double> regulatedOutputVoltage;
    // The strap on each configuration pin, keyed by electrical.configurationPins[].pin (Alf ruling 218). Read by the
    // constant-on-time lowering (and steady_state_switching_frequency) for every configuration pin of the record:
    // MissingCircuitValue 'context.configurationStraps[<pin>]' for a pin without one; InvalidCircuitValue for a key that
    // names no configuration pin, a ResistorToGround without a resistance > 0 or a resistance on another kind.
    std::map<std::string, ConfigurationStrap> configurationStraps;
    // Values read from the vendor's own PLAIN-TEXT simulation model for quantities the datasheet does not print, keyed
    // '<record path>#<quantity>' exactly as VendorModelValueNotStored names them (e.g.
    // 'electrical.integratedPowerStage.switches[0]#offStateResistance', ohm). Staged out of the record until PEAS
    // provenance.source 'manufacturerSimulationModel' lands (Alf 2026-12-10 rulings 15, 18: a printed value always wins;
    // the model only fills what is not printed). Never a default: a key the caller does not supply is refused.
    std::map<std::string, double> vendorModelValues;
    // ── two gate outputs that are not a synchronous-rectifier pair (electrical.gateDrive.outputArrangement, CTAS 428f8d0) ──
    // The resistor the circuit puts on a programmedByResistor time (TimingProgramming::pin): which of the record's
    // configurations its far end selects (index into TimingProgramming::configurations) and its resistance, ohm.
    struct ProgrammedTiming { size_t configuration = 0; double resistance = 0.0; };
    std::optional<ProgrammedTiming> clampDelayProgramming;   // activeClamp: the delay resistor (UCC2897A RDEL, LM5026 RSET)
    std::optional<ProgrammedTiming> forcedOffProgramming;    // alternating: the forced off-time resistor (LM25037 RT2)
    // ── controller gaps 1–8 (CTAS 428f8d0) ──
    // oscillator.programming resistorPair (frequencyEquation onOffTimeR): the resistors on onTime.pin / offTime.pin to the
    // analog ground, ohm (UCC2897A RON / ROFF, LM25037 RT1 / RT2).
    std::optional<double> onTimeResistance, offTimeResistance;
    // oscillator.pinSelection: the selection pin tied to the analog ground (logic low) or the bias supply (logic high).
    // Read for every pinSelection, including the fixed-only one (LM5140-Q1 OSC: each setting a printed fixedFrequency).
    std::optional<StrapTie> oscillatorSelectTie;
    // oscillator.pinSelection with a programmingWindow: the programming pin is open or grounded (the setting's
    // fixedFrequency). Exclusive with timingResistance.
    bool timingPinUnprogrammed = false;
    // dutyCycleClamp (pinRatio): V(pin) / V(referencePin) as the circuit sets it (1 when the pins are tied, the divider
    // ratio R_low / (R_high + R_low) of a divider from referencePin to the analog ground).
    std::optional<double> dutyClampPinRatio;
    // lineDutyLimiter: the lowest and highest voltage the circuit puts on the limiter pin over its operating range, V.
    struct VoltageRange { double minimum = 0.0, maximum = 0.0; };
    std::optional<VoltageRange> lineLimiterPinVoltage;
    // True when the circuit wires the line-UVLO pin (electrical.lineUvlo, line_uvlo_input): ports lineUvlo / lineUvloRef,
    // a second run gate beside the enable pin.
    bool lineUvloInput = false;
    // True when the circuit wires the active-high disable pin (electrical.disable, disable_input): ports dis / disRef; the
    // gates pass only while the pin is below its threshold.
    bool disableInput = false;
};

// One integrated switch as the lowering realises it (electrical.integratedPowerStage.switches[i]). Currents are signed,
// positive in the switch's normal conduction direction: drain -> source for 'main', source -> drain for 'synchronous'
// (the direction it carries the inductor current in CCM power delivery, CTAS switchCurrentLimit).
struct IntegratedSwitchModel {
    // Clamp (ruling 216: the active-clamp switch of an ACF half bridge, LMG2610 high side) is parsed but not lowered yet:
    // integrated_switches refuses it with Unsupported naming the switch's .role until a clamp leaf exists.
    // halfBridgeHigh / halfBridgeLow (ruling 251: a resonant half-bridge) have no value here: refused the same way.
    enum class Role { Main, Synchronous, Clamp } role = Role::Main;
    std::string drainPin, sourcePin;
    // The logic input pin that commands this switch on a powerStage part driven by an external controller
    // (switches[].inputPin, e.g. LMG2610 INL / INH); empty when the record states none (the part's own law drives it).
    std::string inputPin;
    double onResistance = 0.0;    // ohm, the row at CtasContext::junctionTemperature, resolved nominal first
    double offResistance = 0.0;   // ohm, V / I of the printed offStateLeakage, else the staged vendor-model value
    std::string offResistanceSource;   // "offStateLeakage" | "vendorModel"
    std::optional<double> peak, valley, negative, zeroCross;   // A, resolved nominal first
    // Leaf ports of the switch: sw<i>D / sw<i>S, i = its index in switches[].
    std::string drainPort, sourcePort;
};

// True when the record lists electrical.integratedPowerStage.switches.
bool has_integrated_switches(const nlohmann::json& peas);

// The switches as the lowering realises them, lowered from each switch's printed onResistancePoints; a semiconductorRef
// beside them is not read (ruling 216). Throws CtasConversionError: MissingDatasheetField (no switches[], a switch
// without onResistancePoints - a semiconductorRef switch without them is Unsupported), Unsupported (role 'clamp', named
// by '<switch>.role', until a clamp leaf exists), MissingCircuitValue
// (context.junctionTemperature when the rows need it), OutOfCurveRange (Tj outside the printed rows), InvalidDatasheetValue
// (non-positive R_DS(on) / leakage), VendorModelValueNotStored (no offStateLeakage and no staged off-state resistance:
// every such switch is named in one refusal).
std::vector<IntegratedSwitchModel> integrated_switches(const nlohmann::json& peas, const CtasContext& context);

// The (datasheet pin, leaf port) pairs a converter IC with integrated switches exposes, for the caller to wire:
// every switch's drainPin -> sw<i>D and sourcePin -> sw<i>S; the constant-on-time part form's onTimeLaw.inputPin ->
// tonIn and (outputOverInput / outputOverInputAtSwitchingFrequency with an outputPin) outputPin -> tonOut (a law whose
// V_OUT is outputVoltageFrom 'regulationSetpoint' has no tonOut: context.regulatedOutputVoltage); constantOffTime's offTimeLaw.inputPin -> offIn and outputPin ->
// offOut. One pin may carry several ports (SW = sw0S and sw1D). Empty for a part without switches[]. Throws
// CtasConversionError MissingDatasheetField / MissingBehavioralField for an absent pin field.
std::vector<std::pair<std::string, std::string>> integrated_pin_ports(const nlohmann::json& peas);

// The pins of electrical.configurationPins in record order: the straps the caller reads from the circuit into
// CtasContext::configurationStraps. Empty when the record states none.
std::vector<std::string> configuration_pins(const nlohmann::json& peas);

// The printed row of a configuration pin the circuit's strap selects (Alf ruling 218): configurationPins[pin].settings
// [setting]. A strap matches a row of the same kind; a resistor matches a resistorToGround row when its nominal lies in
// the row's printed [minimum, maximum], else in nominal x (1 + resistanceTolerance.minimum .. maximum), else only at
// the exact nominal. Exactly one row must match: StrapNotListed when none does, AmbiguousStrap when several do;
// MissingCircuitValue 'context.configurationStraps[<pin>]' without a strap; MissingDatasheetField when the record lists
// no such pin. The row's attributes are not checked here (the lowering reads them).
struct ConfigurationSelection { size_t pin = 0, setting = 0; };
ConfigurationSelection selected_configuration_setting(const nlohmann::json& peas, const CtasContext& context,
                                                      const std::string& pin);

// The resistor the part's timing law reads from the circuit (CtasContext::lawProgrammingResistance): the pin it sits
// on, and the pin its far end must reach (onTimeLaw inverseInput: the law's inputPin, as t_ON = k R / V_IN assumes R
// is fed from V_IN; empty when the law does not tie it). nullopt when the law reads no resistor.
struct LawProgramming { std::string pin; std::string farEndPin; };
std::optional<LawProgramming> law_programming(const nlohmann::json& peas);

// How a wired feedback pin enters the leaf (ABT #3541).
//   ErrorAmplifier: the part's own amplifier, ports fb / comp / ampRef (CtasContext::internalErrorAmplifier).
//   Comparator:     the constant-on-time part form with feedbackReference 'internal' (LM5017) compares the pin with the
//                   reference directly: ports fb / ampRef, no amplifier, no COMP pin. The reference is
//                   electrical.fixedOutput.voltage when stated (fb is then fixedOutput.sensePin), else referenceVoltage.
// Throws CtasConversionError: VendorModelValueNotStored 'electrical.errorAmplifier#internalCompensation' when the scheme
// needs the amplifier and the record lists no compensation pin (the compensation is internal and unprinted);
// Unsupported for a constant-on-time part comparing FB with its amplifier's output (feedbackReference
// errorAmplifierOutput: the SS-referenced amplifier of LM5160 is not modelled).
enum class FeedbackInput { ErrorAmplifier, Comparator };
FeedbackInput feedback_input(const nlohmann::json& peas);

// The datasheet pin the wired feedback path reads: electrical.fixedOutput.sensePin when the record states a fixed
// output, else the pin of function 'feedback' the caller found. nullopt when the record states no fixedOutput.
std::optional<std::string> fixed_output_sense_pin(const nlohmann::json& peas);

// The CCM steady-state switching frequency of a variable-frequency part-form law, Hz, at the circuit's input / output
// voltages (the caller's operating point and output requirement), for sizing the simulation window and the frequency
// the deck's capacitors are lowered at (Alf 2026-12-10 ruling 20). It is the printed law solved for its own period:
//   onTimeLaw inverseInput    t_ON = k R / V_in, D = V_out / V_in            -> f = V_out / (k R)
//   onTimeLaw outputOverInput t_ON = k V_out / V_in                          -> f = 1 / k  (V_out from outputPin or
//                             outputVoltageFrom 'regulationSetpoint': the same f)
//   onTimeLaw outputOverInputAtSwitchingFrequency t_ON = V_out / (V_in f_SW) -> f = f_SW, the part's fixed oscillator
//                             (oscillator.fixedFrequency, or the pinSelection setting context.oscillatorSelectTie selects)
//                             or the switchingFrequency of the selected configuration row (configurationPins)
//   onTimeLaw inputOverHeadroom t_ON = k V_in / (V_in - V_out)               -> f = V_out (V_in - V_out) / (k V_in^2)
//   onTimeLaw fixed           t_ON printed                                   -> f = V_out / (V_in t_ON)
// With electrical.configurationPins the row each strap selects applies (Alf ruling 218): its onTimeLaw replaces the
// part's, its switchingFrequency is the f_SW above; a VSET row (feedbackSource internalDivider) is Unsupported.
//   offTimeLaw boostFrequencyResistor t_OFF = (C R / k) V_in / V_out + delay, 1 - D = V_in / V_out -> f = (V_in / V_out) / t_OFF
// It never sets the leaf's timing (the leaf runs the law cycle by cycle). nullopt for a law with a clock or none.
// Throws as the law's lowering (MissingCircuitValue for the programming resistor, InvalidCircuitValue for a
// non-positive voltage).
std::optional<double> steady_state_switching_frequency(const nlohmann::json& peas, const CtasContext& context,
                                                       double inputVoltage, double outputVoltage);

// The part's internal error amplifier as the lowering models it, from electrical.errorAmplifier.
// openLoopGain, gainBandwidth, transconductance and the two output currents are number-or-band slots: a bare number, or
// the printed Min / Typ / Max resolved by PEAS::resolve_dimensional_values (nominal -> (min+max)/2 -> max -> min). An
// empty band is InvalidDatasheetValue naming the slot. The same holds for electrical.minOnTime / minOffTime, gateDrive
// inputThresholdHigh / inputThresholdLow / propagationDelay and currentMode.maxThresholdVoltage.
struct ErrorAmplifierModel {
    enum class Type { Voltage, Transconductance } type = Type::Voltage;
    double openLoopGain = 0.0;      // Voltage: V/V (the record's dB converted: 10^(dB/20))
    double gainBandwidth = 0.0;     // Voltage: Hz
    double dominantPole = 0.0;      // Voltage: Hz, gainBandwidth / openLoopGain (single pole)
    double transconductance = 0.0;  // Transconductance: S
    // A, outputSourceCurrent / outputSinkCurrent: the output current clamp. Always set for Transconductance; for Voltage
    // (whose lowering does not use them) only when the record states them.
    std::optional<double> sourceCurrent, sinkCurrent;
    double referenceVoltage = 0.0;  // V, electrical.referenceVoltage resolved (nominal -> (min+max)/2 -> ...)
    // Printed COMP output levels (errorAmplifier.outputLevels): V(comp) limited to v(referencePin) + level, level
    // resolved nominal first. An absent side is not printed (never 0 V, never a rail).
    // A high level printed only as a MINIMUM is what every part reaches, not a limit (Alf 2026-12-14: TI's LM5122 board
    // PMP9431 needs 3.9 V on COMP, the sheet guarantees 3.4 V). The amplifier is then limited by what supplies it:
    //   - a minimum at or below its reference pin (UCC28C45: VREF - 0.2 V): that pin itself, level 0;
    //   - a minimum above a ground pin: the part's own regulated supply, electrical.biasRegulator.regulationVoltage
    //     (nominal first), above the same pin.
    // guaranteed keeps the printed minimum, for callers that report a COMP above it.
    enum class LevelBasis { Printed, OwnSupply };
    struct OutputLevel {
        std::string referencePin;
        double level = 0.0;
        LevelBasis basis = LevelBasis::Printed;
        std::optional<double> guaranteed;   // V above referencePin, OwnSupply only
    };
    std::optional<OutputLevel> outputHigh, outputLow;
    // (datasheet pin, leaf port) the caller wires: high.referencePin -> eaHighRef, low.referencePin -> eaLowRef.
    std::vector<std::pair<std::string, std::string>> pinPorts;
};

// Reads the model from the record. Throws CtasConversionError: MissingDatasheetField naming the absent field
// (electrical.errorAmplifier, .type, .openLoopGain + .gainBandwidth (voltage) / .transconductance (transconductance),
// electrical.biasRegulator.regulationVoltage when a high output level is printed only as a minimum above ground,
// .outputSourceCurrent, .outputSinkCurrent (transconductance), electrical.referenceVoltage; datasheetInfo.pins or a side's level when
// outputLevels is stated), Unsupported for an unknown type, InvalidDatasheetValue for a value that cannot be realised
// (gain <= 0 dB, a non-positive bandwidth, gm or current; an outputLevels referencePin not in pins[]; high <= low
// against the same pin).
ErrorAmplifierModel error_amplifier(const nlohmann::json& peas);

// How the circuit switches the error amplifier off (electrical.errorAmplifier.disable): with pin above the threshold the
// amplifier is off and its output high impedance. offAbove is the printed maximum, the only voltage above which every
// part is off; absent when the sheet prints no maximum (never replaced by the nominal).
struct ErrorAmplifierDisable {
    std::string pin;
    std::optional<double> offAbove;  // V
};

// nullopt when the record states no disable. Throws CtasConversionError: MissingDatasheetField (datasheetInfo.pins or a
// required field absent), InvalidDatasheetValue (pin not in pins[]). A missing maximum does not throw: the amplifier of
// a part that is not switched off does not need it.
std::optional<ErrorAmplifierDisable> error_amplifier_disable(const nlohmann::json& peas);

// The printed internal bias (VCC) regulator (electrical.biasRegulator), as bounds for a caller that has to know the
// voltage on its output pin. The bounds and the optional values are absent when not printed.
struct BiasRegulatorLevels {
    std::string outputPin, inputPin;
    std::optional<double> minimum, maximum;  // V, regulationVoltage's printed bounds
    std::optional<double> currentLimit, dropoutResistance;
    std::optional<std::string> auxiliaryPin;  // auxiliaryInput.pin
};

// nullopt when the record states no biasRegulator. Throws as error_amplifier_disable.
std::optional<BiasRegulatorLevels> bias_regulator_levels(const nlohmann::json& peas);

// The bias regulator as a leaf models it: a current into outputPin, min(currentLimit, the dropout from its source over
// dropoutResistance), that stops at regulationVoltage; the source is inputPin, or the auxiliary pin above its
// switchover voltage. All values printed, resolved.
struct BiasRegulatorModel {
    std::string outputPin, inputPin;
    double regulationVoltage = 0.0, currentLimit = 0.0, dropoutResistance = 0.0;
    struct Auxiliary { std::string pin; double switchoverVoltage = 0.0; };
    std::optional<Auxiliary> auxiliary;
    std::vector<std::string> returnPins;   // pins[] with function pgnd
};
// The regulator and the printed lockout on its output (electrical.uvlo, side input) that holds the gates off.
struct InternalSupply {
    BiasRegulatorModel regulator;
    double uvloStart = 0.0, uvloStop = 0.0;   // V, V(outputPin, pgnd) rising / falling
    std::vector<std::pair<std::string, std::string>> pinPorts;   // (datasheet pin, leaf port)
};
// nullopt when the record states no biasRegulator. Throws MissingDatasheetField for a value it does not print
// (currentLimit, dropoutResistance, the uvlo thresholds, a pgnd pin), InvalidDatasheetValue for a pin not in pins[].
std::optional<InternalSupply> internal_supply(const nlohmann::json& peas);

// The printed soft start (electrical.softStart): chargeCurrent into the pin's capacitor up to clampVoltage (where printed);
// the error amplifier regulates to the lower of the reference and V(pin) + referenceOffset (where printed). While V(pin) is below diodeEmulationBelow
// the part runs its synchronous rectifier in diode emulation whatever its mode pin says (LM5122 SNVS954H p.23); a leaf with
// CtasContext::softStart then has the ports of zero_cross_detection in either light-load mode, and needs that block. A
// leaf without softStart has no soft-start phase: there the mode pin alone decides, and the field is not read.
struct SoftStartModel {
    std::string pin;
    // One charge form (CTAS 428f8d0): a current source (chargeCurrent > 0, optionally initialCurrent below
    // initialUntil, TPS40170) or an internal resistor chargeResistance from chargeSourcePin, whose voltage it sees
    // clamped at chargeSourceClamp where printed (TPS40200 105 kohm from VDD clamped to 8 V; TPS40210 430 kohm from BP):
    // leaf port ssSrc. clampVoltage: the pin's own clamp, absent = not printed: the pin then rises without a clamp, and
    // the amplifier's reference passes from V(pin) to the internal one once V(pin) exceeds it (Alf ruling 225, LM5117
    // SNVS698 7.3.6, LM25117: "regulates the FB pin to the SS pin voltage or the internal 0.8-V reference, whichever is
    // lower"). referenceOffset: V(FB) - V(pin) while the soft start is in control, absent = not printed: the amplifier
    // regulates to min(V_ref, V(pin)), as those sheets state it.
    double chargeCurrent = 0.0;
    std::optional<double> referenceOffset;
    std::optional<double> clampVoltage;
    std::optional<double> initialCurrent, initialUntil;               // V
    std::optional<double> chargeResistance, chargeSourceClamp;        // ohm, V
    std::string chargeSourcePin;
    std::optional<double> diodeEmulationBelow;   // V; absent: the record prints no forced diode emulation
};
// nullopt when the record states no softStart. Throws MissingDatasheetField for a value it does not print (and for
// clampVoltage when diodeEmulationBelow is stated), InvalidDatasheetValue for a diodeEmulationBelow that is not between 0
// and clampVoltage.
std::optional<SoftStartModel> soft_start(const nlohmann::json& peas);

// The printed enable / line-UVLO pin (electrical.enable). The gates are held off until V(pin) exceeds startThreshold and
// again below stopThreshold: the printed level, startThreshold - hysteresisVoltage, or startThreshold itself on a sheet
// whose whole hysteresis is hysteresisCurrent, which the part sources out of the pin while it is on (LM5122 SNVS954H 7.3.1).
struct EnableInput {
    std::string pin;
    double startThreshold = 0.0, stopThreshold = 0.0;   // V
    std::optional<double> hysteresisCurrent;            // A
    std::optional<double> standbyThreshold;             // V, the internal supply runs above it
};
// nullopt when the record states no enable. Throws MissingDatasheetField when it prints no hysteresis of either kind,
// InvalidDatasheetValue for a pin not in pins[] or thresholds out of order.
std::optional<EnableInput> enable_input(const nlohmann::json& peas);
// electrical.lineUvlo (the part runs only while it is above threshold, beside its enable pin) and electrical.disable (an
// active-high disable: the part runs only while it is BELOW startThreshold, and again below stopThreshold once tripped).
// Same shape and refusals as enable_input.
std::optional<EnableInput> line_uvlo_input(const nlohmann::json& peas);
std::optional<EnableInput> disable_input(const nlohmann::json& peas);

// ── Oscillator forms of CTAS 428f8d0 ──
// programming resistorPair, frequencyEquation onOffTimeR: t_on = onTime.slope R_on + onTime.offset, t_off likewise, each
// +/- the activeClamp delay t_DEL where outputDelay says added / subtracted; f = 1 / (t_on + t_off), the clock's maximum
// duty t_on / (t_on + t_off).
struct OnOffTimeOscillator {
    struct Term { std::string pin; double slope = 0.0, offset = 0.0; int delaySign = 0; };   // +1 added, -1 subtracted
    Term on, off;
    std::optional<double> minimumFrequency, maximumFrequency;   // validRange, an absent bound not printed
    bool rangeNotPrinted = false;   // validRange.notPrinted (ruling 216): the clock is labelled FrequencyRangeNotPrinted
};
// nullopt when the oscillator is not resistorPair. Throws MissingDatasheetField / InvalidDatasheetValue.
std::optional<OnOffTimeOscillator> on_off_time_oscillator(const nlohmann::json& peas);
struct OnOffTimes { double onTime = 0.0, offTime = 0.0; };
// The two times at the circuit's resistors (CtasContext::onTimeResistance / offTimeResistance); MissingCircuitValue,
// InvalidCircuitValue (R <= 0, a time <= 0), InvalidDatasheetValue (outputDelay with a fixed delay whose two edges differ).
OnOffTimes on_off_times(const nlohmann::json& peas, const OnOffTimeOscillator& o, const CtasContext& ctx);
// oscillator.pinSelection: the pin whose tie selects the setting; nullopt without one.
std::optional<std::string> oscillator_selection_pin(const nlohmann::json& peas);

// ── Duty-cycle limits on peakCurrentMode / voltageModePWM (CTAS 428f8d0) ──
struct DutyCycleClamp { std::string pin, referencePin; double fraction = 0.0; };   // D_max = fraction V(pin) / V(referencePin)
std::optional<DutyCycleClamp> duty_cycle_clamp(const nlohmann::json& peas);
// The printed rows (voltage ascending, maximumDutyCycle); linear between them, refused outside them (Alf ruling 206).
struct LineDutyLimiter { std::string pin; std::vector<std::pair<double, double>> points; };
std::optional<LineDutyLimiter> line_duty_limiter(const nlohmann::json& peas);
// The limiter's duty at a pin voltage: linear between the printed rows; OutOfCurveRange outside [first, last].
double line_duty_limit(const LineDutyLimiter& l, double pinVoltage, const std::string& contextField);

// The printed diode-emulation comparator (electrical.zeroCrossDetection): the synchronous switch turns off, for the rest of
// the cycle, when V(positivePin) - V(negativePin) falls to threshold. Read in LightLoadMode::AutoLightLoad, and in either
// mode when the soft start forces diode emulation (SoftStartModel::diodeEmulationBelow with CtasContext::softStart).
struct ZeroCrossDetection {
    std::string positivePin, negativePin;
    double threshold = 0.0;   // V, signed
    std::vector<std::pair<std::string, std::string>> pinPorts;   // (datasheet pin, leaf port zcP / zcN)
};
// nullopt when the record states none. Throws as enable_input.
std::optional<ZeroCrossDetection> zero_cross_detection(const nlohmann::json& peas);

// Functions of a part's pins which no lowering simulates: the caller may wire the pins and reports the label.
enum class UnsimulatedFunction {
    OverloadRestart,   // the hiccup counter's timing pin (LM5122 RES): an overload does not shut the converter down
    SyncOutput,        // selects the sync output's frequency and phase (LM5122 OPT): no SYNCOUT is simulated
    InrushCurrentLimit,         // the disconnect switch's gate is pulled down to limit the input current at start
    DisconnectCircuitBreaker,   // the disconnect switch is turned off at once by an over-current
    DisconnectSwitchOnDetection,   // the soft start waits for the disconnect switch's gate-source voltage
};
// Whole pins whose function matters only outside normal running (Alf 2026-12-13). The records give them pins[].function
// 'other', so they are named here per part.
std::vector<std::pair<std::string, UnsimulatedFunction>> unsimulated_pins(const nlohmann::json& peas);

// The printed gate output of a disconnect switch (electrical.disconnectSwitchGate), an N-channel MOSFET between the power
// input and the converter: chargeCurrent into gatePin up to V(supplyPin) + levelAboveSupply while the part runs, held at
// ground while it does not (no pull-down is printed: the hold is the slope of the charging law).
struct DisconnectSwitchGate {
    std::string gatePin, sourcePin, supplyPin;
    double chargeCurrent = 0.0;      // A
    double levelAboveSupply = 0.0;   // V
    // electrical.disconnectSwitchGate.gateSourceDetection (ruling 180 draft): set while V(gatePin) - V(sourcePin) rises above
    // threshold, cleared below threshold - hysteresis. nullopt when the record states none; hysteresis nullopt when not printed.
    struct GateSourceDetection {
        double threshold = 0.0;              // V, resolved
        std::optional<double> hysteresis;    // V, resolved
    };
    std::optional<GateSourceDetection> gateSourceDetection;
    std::vector<std::pair<std::string, std::string>> pinPorts;   // (datasheet pin, leaf port dg / dgSupply)
    // What these pins do besides and no lowering simulates, for the caller's report. sourcePin is read by the last one only.
    std::vector<std::pair<std::string, UnsimulatedFunction>> unsimulated;
};
// nullopt when the record states none. Throws MissingDatasheetField for an absent field, InvalidDatasheetValue for a pin not
// in pins[], one pin in two roles or a value that is not > 0 (a hysteresis: < 0, or not below the threshold).
std::optional<DisconnectSwitchGate> disconnect_switch_gate(const nlohmann::json& peas);

// The printed bootstrap charge pump of a high-side driver (electrical.bootstrapChargePump, ruling 175 draft): while every
// condition of enabledBy holds, chargeCurrent into bootPin until V(bootPin) - V(switchNodePin) reaches the level printed at
// the present V(switchNodePin) (linear between printed points, the end points' level outside them). It never sinks.
struct BootstrapChargePump {
    // electrical.enable; electrical.uvlo[] side input; electrical.disconnectSwitchGate.gateSourceDetection (ruling 180 draft)
    enum class Condition { Enable, InputUvlo, GateSourceDetection };
    std::string bootPin, switchNodePin;
    double chargeCurrent = 0.0;                                  // A, resolved
    std::vector<std::pair<double, double>> regulation;           // (V(switchNodePin) to ground, level resolved), V, ascending
    std::vector<Condition> enabledBy;
    // GateSourceDetection only: the disconnect switch's pins and the detection it names (the pump reads them on its own ports
    // bcpDg / bcpDs, beside the disconnect switch's dg port on the same pin).
    std::string disconnectGatePin, disconnectSourcePin;
    std::optional<DisconnectSwitchGate::GateSourceDetection> gateSourceDetection;
    std::vector<std::pair<std::string, std::string>> pinPorts;   // (datasheet pin, leaf port bcpBoot / bcpSw [/ bcpDg / bcpDs])
};
// nullopt when the record states none. Throws MissingDatasheetField for an absent field or a block enabledBy names that the
// record lacks (gateSourceDetection: electrical.disconnectSwitchGate.gateSourceDetection), InvalidDatasheetValue for a pin not in
// pins[], one pin in two roles, a current or level that is not > 0, regulation points not strictly ascending, an unknown or
// repeated enabledBy entry.
std::optional<BootstrapChargePump> bootstrap_charge_pump(const nlohmann::json& peas);

// The printed relation of the gate output's levels to the part's pins (electrical.gateDrive.outputLevels).
struct GateDriveLevels {
    enum class Kind { RailToRail, BelowSupply, Regulated, RegulatedCappedBySupply } kind;
    std::string highPin, lowPin;     // RailToRail
    std::string supplyPin;           // BelowSupply, RegulatedCappedBySupply
    double swing = 0.0;              // BelowSupply, V (resolved)
    std::string referencePin;        // Regulated, RegulatedCappedBySupply
    double level = 0.0;              // Regulated, RegulatedCappedBySupply, V (resolved)
    bool onHigh = true;              // onLevel: the output level while the scheme commands its switch on
    // The pin(s) carrying the levels (outputLevels[i].output, CTAS fd30421). single: one pin, an ideal level source
    // when no resistance is printed, else a pull-up / pull-down through the printed resistances. split: sourcePin
    // pulls up through pullUpResistance, sinkPin pulls down through pullDownResistance, each open while the other
    // is active. Resistances in ohm, resolved.
    struct Output {
        enum class Kind { Single, Split } kind = Kind::Single;
        std::string pin;                         // Single
        std::string sourcePin, sinkPin;          // Split
        std::optional<double> pullUp, pullDown;  // Single (both or neither), Split (both)
    } output;
    // (datasheet pin, leaf port) the caller wires: highPin -> drvHigh, lowPin -> drvLow, supplyPin -> drvSupply,
    // referencePin -> drvRef, the output pin (single) / sourcePin (split) -> gate, sinkPin (split) -> gateSink. Two
    // roles naming one pin give two entries.
    std::vector<std::pair<std::string, std::string>> pinPorts;
};

// nullopt when the record states no gateDrive.outputLevels. The array form (CTAS fd30421): one entry, or a
// high-side / low-side pair (any other list: Unsupported naming ...outputLevels). Throws
// CtasConversionError: MissingDatasheetField (datasheetInfo.pins absent, or a field of the entry absent),
// InvalidDatasheetValue (a named pin is not in pins[], a non-positive swing / level / resistance, onLevel not high /
// low, an inputPin on a part that is not a gateDriver), Unsupported (unknown kind, more than one entry, a single
// output printing only one of its two resistances), DesignValueOnPart (the controlLaw also states driveHigh /
// driveLow). Fields are addressed as ...gateDrive.outputLevels[i].<key>.
// Two entries, one on a gateHighSide and one on a gateLowSide pin: the MAIN switch's entry (synchronous_gate_drive).
std::optional<GateDriveLevels> gate_drive_levels(const nlohmann::json& peas);

// ── Two gate outputs that are not a high-side / low-side synchronous pair (CTAS 428f8d0, gap 8) ──
// electrical.gateDrive.outputArrangement, a closed oneOf on kind:
//   {kind: "activeClamp", mainOutput, clampOutput, delay}       active-clamp forward (UCC2897A OUT/AUX, LM5026 OUT_A/OUT_B)
//   {kind: "alternating", outputs: [A, B], forcedOffTime}       push-pull / half-bridge (LM25037 OUTA/OUTB)
// Each named output is the pin of one gateDrive.outputLevels entry (output.pin, or output.sourcePin of a split output);
// the array then has exactly those two entries. A time is {kind: "fixed", ...} or {kind: "programmedByResistor", pin,
// configurations[]}: one resistor from `pin` to a far end; each configuration states the far end (farEndPin, absent =
// the analog ground) and the printed law t = slope * R + offset (slope s/ohm, offset s), so a part whose far end
// selects the behaviour (LM5026 TIME: to AGND = overlap, to REF = dead time) lists both.
struct TimingProgramming {
    struct Configuration {
        std::string farEndPin;   // "" = the controller's analog ground
        double slope = 0.0;      // s / ohm
        double offset = 0.0;     // s
        enum class Relation { DeadTime, Overlap };
        std::optional<Relation> relation;   // activeClamp delay only
    };
    std::string pin;
    std::vector<Configuration> configurations;
};
// The clamp switch is complementary to the main switch, each turning on a delay after the other's command ended.
// relation: deadTime = the clamp OUTPUT is high while the clamp switch is commanded on (both outputs low
// during the delays; an N-channel clamp); overlap = the clamp output is in phase with the main output and overlaps it by
// the delay on both edges (both outputs high during the delays; it drives a P-channel clamp, which is on while the
// output is low). The clamp entry's own onLevel is not read: the relation states the output's phase.
struct ActiveClampGateDrive {
    GateDriveLevels clamp;            // pinPorts: output -> gateClamp (split: gateClampSink), rails gateClampDrvHigh ...
    // delay.kind "fixed": both edges and the relation, resolved
    std::optional<double> mainOffToClampOn, clampOffToMainOn;
    std::optional<TimingProgramming::Configuration::Relation> fixedRelation;
    std::optional<TimingProgramming> delayProgramming;   // delay.kind "programmedByResistor"
};
// Two outputs that take the scheme's pulses in turn, one per clock cycle (each output at half the clock frequency). The
// forced off time (the dead time between the two outputs' pulses) ends every clock cycle: the modulator's duty limit per
// cycle is 1 - t_off f_clock (with the law's own maximumDutyCycle, the smaller), so each output stays below 50 %.
struct AlternatingGateDrive {
    GateDriveLevels a, b;             // pinPorts: outputs[0] -> gateA (rails gateADrvHigh ...), outputs[1] -> gateB
    std::optional<double> forcedOffTime;                  // forcedOffTime.kind "fixed", s, resolved
    std::optional<TimingProgramming> forcedOffProgramming; // forcedOffTime.kind "programmedByResistor"
    bool oscillatorOffTime = false;   // forcedOffTime.kind "oscillatorOffTime": the onOffTimeR law's offTime
};
// nullopt when the record states no outputArrangement (or another kind). Throws CtasConversionError:
// MissingDatasheetField (an absent field), InvalidDatasheetValue (an output that is no outputLevels entry, the two
// outputs the same pin, outputLevels not exactly the two named entries, a non-positive time / slope, a negative offset, an
// unknown relation, two configurations with one far end), Unsupported (an unknown arrangement / time kind).
std::optional<ActiveClampGateDrive> active_clamp_gate_drive(const nlohmann::json& peas);
std::optional<AlternatingGateDrive> alternating_gate_drive(const nlohmann::json& peas);
// The time a programmedByResistor block gives at the circuit's resistor: configuration p.configuration, slope * R + offset.
// Throws MissingCircuitValue when the circuit gave no resistor (contextField names the CtasContext field),
// InvalidCircuitValue for a configuration index out of range or R <= 0.
double programmed_time(const TimingProgramming& t, const std::optional<CtasContext::ProgrammedTiming>& p,
                       const std::string& contextField);

// A part with a high-side and a low-side gate output: the scheme drives the main switch (function.intendedTopologies:
// buckConverter = high side; boostConverter / flybackConverter / sepicConverter = low side), the other output is the
// synchronous rectifier, complementary to it with the printed dead times (gateDrive.deadTimes). The circuit
// must settle its light-load mode: CtasContext::lightLoadMode (electrical.modePin) ForcedPwm, or AutoLightLoad with
// electrical.zeroCrossDetection in the record; or electrical.lightLoadMode 'none'. A printed soft start may force diode
// emulation on top of it (SoftStartModel::diodeEmulationBelow).
struct SynchronousGateDrive {
    enum class MainSwitch { HighSide, LowSide } mainSwitch;
    GateDriveLevels synchronous;      // pinPorts: the output pin -> gateSync (split: gateSync / gateSyncSink), its rails ->
                                      // gateSyncDrvHigh / gateSyncDrvLow / gateSyncDrvSupply / gateSyncDrvRef
    double highOffToLowOn = 0.0, lowOffToHighOn = 0.0;   // s, resolved
};
// nullopt for a part with no outputLevels or one entry. Throws as gate_drive_levels, and MissingDatasheetField for an
// absent dead time or topology list, Unsupported for topologies that do not agree on the main switch's side.
std::optional<SynchronousGateDrive> synchronous_gate_drive(const nlohmann::json& peas);

// How the lowered leaf's PWM ramp is set (voltageModePWM): the behavioural block's rampAmplitude, or the part
// form's printed ramp (CTAS c9bf2fb): a fixed amplitude, or a fraction of the voltage on an input pin, which the
// leaf reads on its rampInP / rampInM ports (the input pin and the controller's ground) so line feed-forward is
// simulated.
struct RampSetting {
    enum class Kind { Fixed, InputFeedForward, RampPin } kind;
    double amplitude = 0.0;          // Fixed: V peak-to-peak
    double fractionOfInput = 0.0;    // InputFeedForward: ramp = fractionOfInput * V(inputPin, ground)
    std::string inputPin;            // InputFeedForward: datasheet pin name
    // RampPin (LM25037 RAMP): the design's own signal on `pin` is compared with V(COMP) - comparatorOffset and discharged
    // through resetResistance while the clock is in its off time. Nominal values, resolved.
    std::string pin;
    double comparatorOffset = 0.0;   // V
    double resetResistance = 0.0;    // ohm
};

// The slope ramp a peakCurrentMode catalogue part adds (electrical.slopeCompensation.ramp, as printed). Every ramp starts
// at the clock edge and acts at the PWM comparator, after the sense gain, except CurrentRampByResistor (Alf ruling 230), which
// adds no voltage: it is a current out of the current-sense pin that the board's resistance turns into volts, and
// PinCurrentPerCycle (Alf ruling 235), which adds no voltage either: a current out of a pin of its own (SLOPE), 0 at the clock
// edge and pinCurrentAmplitude at the end of the clock period, ungated, that the board's network turns into volts.
struct SlopeRamp {
    enum class Kind { None, PerCycle, PerCycleFromPin, Slope, ProgrammedByResistor, CurrentRampByResistor,
                      PinCurrentPerCycle } kind = Kind::None;
    double amplitude = 0.0;                      // PerCycle: V reached per clock period
    std::optional<double> pinCurrentAmplitude;   // PerCycle: A reached per clock period, out of the current-sense pin
                                                 // PinCurrentPerCycle: A reached per clock period, out of `pin`
    double gain = 0.0;                           // PerCycleFromPin: V per clock period per V on `pin`
    double rate = 0.0;                           // Slope: V/s
    double k = 0.0;                              // ProgrammedByResistor: V ohm / s, the rate is k / context.slopeResistance
                                                 // CurrentRampByResistor: V, the current reaches k / context.slopeResistance
                                                 // at reachedAt
    std::string pin;                             // PerCycleFromPin / ProgrammedByResistor / CurrentRampByResistor /
                                                 // PinCurrentPerCycle: datasheet pin name (CurrentRampByResistor:
                                                 // programmingPin, the slope resistor's pin; PinCurrentPerCycle: the pin
                                                 // the current flows out of)
    // CurrentRampByResistor: when the current reaches k / R. The one value the schema has: the end of the on-time of the part's
    // onOffTimeR oscillator at the circuit's resistors (UCC2897A SLUS829G p13 Eq 2, the t_ON of p32 Eq 27).
    enum class ReachedAt { OscillatorOnTime } reachedAt = ReachedAt::OscillatorOnTime;
};

// peas: a PEAS/CTAS controller document. Returns a CIAS leaf brick as JSON.
nlohmann::json ctas_to_cias(const nlohmann::json& peas,
                            const PEAS::Fidelity& fidelity,
                            const std::string& name = "controller",
                            const CtasContext& context = {});

// The part's oscillator frequency in Hz from electrical.oscillator: fixedFrequency (resolved), or
// frequencyCurve read at the context's R_T / C_T (log-log interpolation between the two
// bracketing points). nullopt when the record has no oscillator or programming is 'variable'.
// context.synchronizedFrequency, when set, is the frequency of a programmed oscillator (InvalidCircuitValue unless
// > 0); a 'fixed' or 'variable' oscillator has no programming pin to be synchronised through: Unsupported.
// Throws CtasConversionError (MissingDatasheetField / InvalidDatasheetValue / MissingCircuitValue /
// OutOfCurveRange).
std::optional<double> oscillator_frequency(const nlohmann::json& peas, const CtasContext& context);

// Where a frequency computed from the circuit's R_T / C_T lies in the sheet's frequency curve or the equation's validRange.
// OutsideRecommendedRange (Alf 2026-12-12, ABT #3049 ruling 50): outside validRange by less than the part's own printed
// frequency tolerance (electrical.oscillator.frequencyAccuracy) times the violated limit, (typ - min) / typ below the
// range and (max - typ) / typ above it. Anything further out, or with that tolerance not printed, is OutOfCurveRange.
// A value off a frequencyCurve has no computed frequency (never extrapolated), so it is never OutsideRecommendedRange.
// FrequencyRangeNotPrinted (ruling 216): the printed equation's validRange is notPrinted (TPS23730), so the computed
// frequency is used and labelled, never checked against an invented bound.
enum class FrequencyRangeStatus { Within, OutsideRecommendedRange, FrequencyRangeNotPrinted };
struct ClockFrequency {
    double frequency = 0.0;                           // Hz
    std::optional<FrequencyRangeStatus> rangeStatus;  // unset: not computed from R_T / C_T (fixed, synchronised, stated)
};

// oscillator_frequency with its range status. Same values, same exceptions.
std::optional<ClockFrequency> oscillator_clock(const nlohmann::json& peas, const CtasContext& context);

// Oscillator frequency forms: frequencyCurve (log-log, OutOfCurveRange outside the curve) and frequencyEquation
// (CTAS c9bf2fb: inverseRC f = 1/(k R C), inverseR f = k/R, inverseC f = k/C, powerR f = k R^-n, ruling 216
// inverseRPlusConstant f = k/R + f0 (NoFrequencySolution when f <= 0), evaluated at the
// context's R_T / C_T; OutOfCurveRange when the result leaves validRange by the printed frequency tolerance or more, see
// FrequencyRangeStatus). polynomialRC prints R_T as a function of f
// and C_T, 1/R = kFC f C + kF2 f^2 + kF f + k0 + kC C + kC2 C^2, and is solved for f > 0: NoFrequencySolution when no f
// solves it, AmbiguousFrequencySolution when several solutions lie in validRange; when none does, the same rule over the
// solutions within the printed tolerance of it (one: taken, several: ambiguous, none: OutOfCurveRange),
// InvalidDatasheetValue when the stated coefficients leave no term in f. A record stating both reads the curve
// when the circuit's value lies inside the curve, and the equation otherwise (the schema's stated preference).

// Part form of the current-mode schemes (CTAS c633e52; peakCurrentMode / pfcAverageCurrentMode /
// quasiResonant on a catalogue part): controlLaw.currentSense {pin, internalGain} replaces the design
// values switchingFrequency / currentSenseGain.
//   * The clock (peakCurrentMode, pfcAverageCurrentMode) is the part's oscillator at the circuit's
//     R_T / C_T (oscillator_frequency); quasiResonant has none.
//   * The leaf's isenseP / isenseM ports are the CS pin and the controller's ground, so they carry the
//     voltage the design's shunt develops at the pin (R_shunt * I, through its RC filter). The comparator
//     sees internalGain * V(isenseP, isenseM), i.e. R_i * I with R_i = internalGain * R_shunt.
//   * The lowering needs context.currentSenseResistance (the caller found the shunt); without it,
//     MissingCircuitValue. R_i is what current_sense_gain returns.
//   * The slope ramp of a peakCurrentMode part (external shunt or internal sense) is electrical.slopeCompensation.ramp,
//     see SlopeRamp. perCycle: its amplitude, and pinCurrentAmplitude as a ramp current out of the CS pin (isenseM ->
//     isenseP), which the board's resistors turn into volts. perCycleFromPin: + ports rampInP / rampInM (slope_ramp().pin,
//     controller ground). slope: the rate. programmedByResistor: k / context.slopeResistance (MissingCircuitValue without
//     it). currentRampByResistor (Alf ruling 230, UCC2897A SLUS829G p32 Eq 27): nothing at the comparator; the PinRamp
//     current out of the CS pin (isenseM -> isenseP) is (k / R) x (T / t_on) x the unit sawtooth x the PWM latch (present
//     only while the main output is on), so it reaches k / R at t_on, the onOffTimeR on-time at context.onTimeResistance
//     (on_off_times, output delay as the record states). R is context.slopeResistance. MissingCircuitValue without either;
//     Unsupported when the oscillator is not resistorPair (no on-time); InvalidDatasheetValue beside an emulated or an
//     internal current sense (no current-sense pin carrying the board's filter). pinCurrentPerCycle (Alf ruling 235, LM5045
//     SNVS699I p9 / p17 6.3.10 / p23 Eq 5): nothing at the comparator; + ports slopeCurrentP / slopeCurrentM (slope_ramp().pin,
//     the SLOPE pin, and the controller's analog ground), and the PinRamp current out of slopeCurrentP (slopeCurrentM ->
//     slopeCurrentP) is pinCurrentAmplitude x the unit sawtooth on the clock, ungated (the sheet prints no gate), so it
//     reaches pinCurrentAmplitude at the end of each clock period; the board's network on the SLOPE pin (R_SLOPE to CS, or
//     the CS filter) turns it into volts. No circuit value is read. InvalidDatasheetValue beside an emulated or an internal
//     current sense. none: no ramp. A record that states no slopeCompensation, states it without a ramp, or says notPrinted is
//     MissingDatasheetField: an unknown ramp is never run as no ramp.
//   * Emulated current {pin, internalGain, rampPin} (LM5117 SNVS698F p.15 to p.17), peakCurrentMode only. + ports rampP /
//     rampM: rampPin (emulated_current_ramp_pin()) and its ground, where the design's R and C build the ramp. isenseP /
//     isenseM are the sense pin and the shunt's ground (LM5117 CS / CSG, across the LOW-side shunt). internalGain x
//     V(isenseM, isenseP) is followed while the PWM latch is off and held while it is on. held + V(rampP, rampM) (+ the
//     part's slope ramp) ends the cycle at electrical.controlInput (V(errP, errM) - offset) x gain, and at internalGain x
//     electrical.currentMode.maxThresholdVoltage. A resistance across rampP / rampM empties the capacitor while the latch
//     is off: CtasContext::vendorModelValues 'controlLaw.currentSense#rampDischargeResistance' (ohm), since LM5117 and
//     LM25117 do not print it; VendorModelValueNotStored without it. Needs context.sampleTimeConstant.
//     Not modelled: the forced off-time (electrical.minOffTime), the hiccup counter, diode emulation.
// Behavioural form (no currentSense): isense carries 1 V/A and currentSenseGain is R_i, as before.
// voltageModePWM part form (CTAS c9bf2fb): controlLaw.ramp replaces switchingFrequency / rampAmplitude; the clock
// is the part's oscillator. uses_part_form is true for every part form (currentSense or ramp);
// uses_current_sense only for the current-mode one (the caller must find the shunt).
bool uses_part_form(const nlohmann::json& peas);
bool uses_current_sense(const nlohmann::json& peas);

// The PWM ramp of a voltageModePWM block: behavioural rampAmplitude (Fixed) or the part form's ramp. nullopt for any
// other scheme. Throws CtasConversionError (DesignValueOnPart / Unsupported / InvalidDatasheetValue /
// MissingBehavioralField).
std::optional<RampSetting> ramp_setting(const nlohmann::json& peas);

// The pin the caller wires to the leaf's rampP (rampM to that pin's ground): controlLaw.currentSense.rampPin of an emulated
// current sense. nullopt for every other law. Throws CtasConversionError as the lowering does for a form that is not valid.
std::optional<std::string> emulated_current_ramp_pin(const nlohmann::json& peas);

// The slope ramp of a peakCurrentMode catalogue part; nullopt for an ideal block, another scheme or no law. Throws
// CtasConversionError as the lowering does for a ramp that is not stated or not valid.
std::optional<SlopeRamp> slope_ramp(const nlohmann::json& peas);

// R_i in V/A for a part-form controller: internalGain x context.currentSenseResistance. nullopt when the
// block is not part form. Throws CtasConversionError (MissingCircuitValue / InvalidCircuitValue /
// InvalidDatasheetValue / DesignValueOnPart / Unsupported).
std::optional<double> current_sense_gain(const nlohmann::json& peas, const CtasContext& context);

// The clock the lowered leaf runs at, Hz: behavioral.switchingFrequency (behavioural form), or the part's
// oscillator at the circuit's timing component (part form). nullopt for a scheme without a clock or a
// controller without a control law. Throws as oscillator_frequency, plus MissingDatasheetField /
// Unsupported when a part-form clocked scheme has no usable oscillator.
std::optional<double> lowered_switching_frequency(const nlohmann::json& peas, const CtasContext& context);
// lowered_switching_frequency with its range status. Same values, same exceptions.
std::optional<ClockFrequency> lowered_clock(const nlohmann::json& peas, const CtasContext& context);

// ── Four-switch buck-boost (controlScheme fourSwitchBuckBoost; CTAS 0a77b81 + a29af09, ABT #3543) ──────
// A catalogue part only. The leaf runs on internal 0 / 1 logic and drives the four gate outputs through
// electrical.gateDrive.outputLevels (one entry per controlLaw.gateOutputs pin). Leaf ports (see
// four_switch_buck_boost_pins): vinSense / voutSense, csP / csM, slope, ss, isnsP / isnsM (averageCurrentLimit), vin /
// bias / vcc (biasRegulator), pgnd, boot1 / sw1 / boot2 / sw2 (the high-side entries' rails; the uvlo[] entry of side floating), dith
// (with a C_DITH), gBuckH / gBuckL / gBoostH / gBoostL and their rail ports (gBuckHDrvHigh, ...), and the internal error
// amplifier's fb / comp / ampRef (+ eaHighRef / eaLowRef). The control law is documented at lower_four_switch_buck_boost
// in CtasConverter.cpp.
bool is_four_switch_buck_boost(const nlohmann::json& peas);

struct FourSwitchBuckBoostPins {
    // (datasheet pin, leaf port); one pin may carry several ports (VCC -> vcc and the low-side drivers' high rails).
    std::vector<std::pair<std::string, std::string>> pinPorts;
    std::string timingPin;                 // electrical.oscillator.programmingPin (R_T, consumed)
    std::string slopePin;                  // electrical.slopeCompensation.ramp.pin (C_SLOPE, aliased to slope)
    std::string modePin;                   // electrical.modePin.pin (R_MODE or a tie, consumed)
    std::optional<std::string> ditherPin;  // electrical.frequencyDither.pin (C_DITH -> dith, or tied to AGND)
};
// Throws CtasConversionError (MissingDatasheetField / InvalidDatasheetValue / Unsupported) as the lowering does.
FourSwitchBuckBoostPins four_switch_buck_boost_pins(const nlohmann::json& peas);

struct ModeStrapSelection {
    enum class LightLoad { Ccm, DiodeEmulation } lightLoad;
    // Ambiguous: the strap voltage lies inside a printed threshold's tolerance band between two levels that agree on
    // lightLoad and differ on overload (overload behaviour is not simulated, so the run proceeds).
    enum class Overload { Hiccup, CycleByCycle, Ambiguous } overload;
    double voltage;   // V: R_MODE x sourceCurrent (nominal), 0 for an AGND tie, regulationVoltage for a VCC tie
};
// The level the circuit's strap selects. InvalidCircuitValue when the voltage lies in a band between levels that
// differ on lightLoad, or below the first printed level; MissingCircuitValue when the context gives no strap.
ModeStrapSelection mode_strap_selection(const nlohmann::json& peas, const CtasContext& context);

// Refuses (UnmodelledOperatingRegion) an operating point in the unprinted transition region: buck (vin > vout) with
// D = vout / vin > 1 - (tDT1 + tDT2) f_SW, boost (vin < vout) with D = 1 - vin / vout < (tDT1 + tDT2) f_SW, or
// vin == vout. tDT = gateDrive.deadTimes highSideOffToLowSideOn / lowSideOffToHighSideOn, f_SW from the oscillator.
void check_four_switch_operating_point(const nlohmann::json& peas, const CtasContext& context, double vin, double vout);

} // namespace CTAS
