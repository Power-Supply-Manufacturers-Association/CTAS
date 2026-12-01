#pragma once

// CtasConverter — "generate a CIAS element (leaf) from a CTAS controller".
//
// ctas_to_cias(peas, fidelity) lowers a CTAS `controller` to a CIAS brick built from AAS/TDAS/PEAS
// behavioral atoms — the "controller as one part" route (the topology places a single controller
// component; this expands it). Driven by the agnostic ideal control law in `controller.behavioral`
// (a complete oneOf keyed by controlScheme, PEAS-RFC 0001 §5.3; recipes per §6).
//
// Supported controlScheme values and brick interfaces:
//   - synchronousRectifier : AAS comparators commutate the SR gates. Two sensing modes:
//       "current"     — two comparators on the tank-current sign; ports senseP/senseM/gA/gB.
//       "drainSource" — four comparators, per-switch body-diode emulation; ports
//                       nodeC/nodeD/vSense/gSense + gE/gF/gG/gH.
//   - voltageModePWM       : TDAS sawtooth ramp + AAS comparator; ports errP/errM/gate.
//                            maximumDutyCycle -> controlled min() clamp on the error.
//   - peakCurrentMode      : TDAS square clock -> reset-dominant TDAS latch; comparator of
//                            Ri*isense (+ slope-comp sawtooth) vs error resets it; ports
//                            errP/errM/isenseP/isenseM/gate (isense carries 1 V/A).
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
// and throws when absent (no fabricated rails), consistent with the synchronousRectifier lowering.
//
// Input `peas` is a PEAS/CTAS controller document — {"controller": {...}} (optionally under no wrapper).
// Output is a CIAS leaf as JSON, consumed by the CIAS converter; never persisted.

//
// Real parts without a behavioral block (ABT #2705) are lowered from their datasheet record when
// a datasheet realization exists, and refuse with a typed CtasConversionError otherwise:
//   - shuntRegulator (TL431 class): leaf ports cathode / anode / ref. One controlled current sink
//     across cathode->anode, I_k = max(0, (V(ref,anode) - V_ref) / Z_ka), V_ref = the resolved
//     electrical.referenceVoltage, Z_ka = electrical.shuntReference.dynamicImpedance.
//   - gateDriver (singleLow / singleHigh): leaf ports in / out / vdd / gnd. A TDAS latch is set
//     above V_IH and reset below V_IL (thresholds scaled by V(vdd,gnd)/inputThresholdSupplyVoltage
//     for inputLogic 'vddReferenced'), delayed by propagationDelay, and the output FOLLOWS the
//     vdd port: V(out,gnd) = V(vdd,gnd) * state. gateDrive.driveVoltage is a supply RANGE and is
//     never used to pick a rail.
//   - every other category: MissingBehavioralModel (missing = {"controller.behavioral"}).
//   - quasiResonant behavioral scheme: valley comparator + blanking / minimum-period one-shots +
//     peak-current reset into a reset-dominant latch; ports errP/errM/isenseP/isenseM/auxP/auxM/gate.
//
// Oscillator (electrical.oscillator): the part's f_SW comes from the datasheet's own curve read
// at the circuit's R_T / C_T (CtasContext), log-log interpolated, OutOfCurveRange outside it. A
// behavioral switchingFrequency that disagrees with it throws (no silent override).

#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include "Fidelity.hpp"

namespace CTAS {

// Why a controller could not be lowered. Callers branch on this, never on the message text.
enum class CtasConversionReason {
    MissingBehavioralModel,  // no behavioral block and no datasheet realization for the category
    MissingDatasheetField,   // the category has a datasheet realization; these record fields are absent
    InvalidDatasheetValue,   // a stated record value cannot be realized (e.g. V_IH < V_IL, Z_ka = 0)
    MissingCircuitValue,     // the record needs a value from the circuit (R_T / C_T) not supplied
    OutOfCurveRange,         // the circuit's value lies outside the datasheet curve
    Unsupported              // a stated configuration this lowering does not realize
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

// Values the controller's record cannot carry because they belong to the circuit around it.
struct CtasContext {
    std::optional<double> timingResistance;   // R_T at electrical.oscillator.programmingPin, ohm
    std::optional<double> timingCapacitance;  // C_T at electrical.oscillator.programmingPin, farad
};

// peas: a PEAS/CTAS controller document. Returns a CIAS leaf brick as JSON.
nlohmann::json ctas_to_cias(const nlohmann::json& peas,
                            const PEAS::Fidelity& fidelity,
                            const std::string& name = "controller",
                            const CtasContext& context = {});

// The part's oscillator frequency in Hz from electrical.oscillator: fixedFrequency (resolved), or
// frequencyCurve read at the context's R_T / C_T (log-log interpolation between the two
// bracketing points). nullopt when the record has no oscillator or programming is 'variable'.
// Throws CtasConversionError (MissingDatasheetField / InvalidDatasheetValue / MissingCircuitValue /
// OutOfCurveRange).
std::optional<double> oscillator_frequency(const nlohmann::json& peas, const CtasContext& context);

} // namespace CTAS
