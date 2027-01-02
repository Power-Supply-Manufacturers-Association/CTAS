# CTAS — Controller Agnostic Structure

Vendor-neutral JSON Schema (draft 2020-12) data model for power-electronics **control ICs**, part of the OpenConverters / PEAS family. Every valid CTAS document is also a valid PEAS document (`inputs` + `controller` + `outputs`).

`$id` namespace: `https://psma.com/ctas/...`. Cross-repo `$ref`s resolve by absolute `$id` URI against the sibling repos checked out alongside this one (PEAS in particular). CTAS reuses the PEAS shared primitives (`dimensionWithTolerance`, `manufacturerInfo`, `distributorInfo`, `substituteInfo`, `datasheetInfoPartBase`, `datasheetInfoMechanical`, `datasheetInfoThermal`, `complianceTarget`, `designRequirementsBase`, `topology`, `connectionType`, `outputBase`) and **owns** the controller-family vocabularies — it is **not** self-contained the way MAS is.

## Design principle: one schema, category-gated capability sub-objects

Control ICs span PWM/LLC/PFC switchers, charge pumps, gate drivers and power stages, digital/PMBus controllers, PMICs, references, sense amps, hot-swap/eFuse/load-switch/high-side-switch/power-mux/ideal-diode front-ends, LED and motor drivers, wireless-power ICs and supervisors/sequencers. Rather than a `oneOf` explosion (one giant union per category) or a flat field bag (where a TL431 would carry `slopeCompensation`), CTAS keeps:

- a **shared core** — `function` (the category discriminator + topology/modulation/channels) and the **common `electrical` scalars** (supply, frequency, duty, reference, soft-start) that almost every part publishes; plus
- **optional CLOSED capability sub-objects** under `electrical`, each populated **only** for the categories that use it.

This satisfies *fewest fields / no redundancy / cover all cases* simultaneously: a part never sees a field it cannot use, and the schema never duplicates a quantity.

## At a glance

```
CTAS  (https://psma.com/ctas/CTAS.json)   { inputs, controller, outputs }
│
├─ inputs
│   ├─ designRequirements         → designRequirementsBase + {category*, topology†, switchingFrequency†,
│   │                                modulation, conductionMode, channelCount, phaseCount, syncRectification,
│   │                                isolation, isolationRatingRmsMin, cmtiMin, supplyVoltageAvailable,
│   │                                minimumGateDriveCurrent, maximumQuiescentCurrent, maximumStandbyPower,
│   │                                requiredProtections[], digitalInterfaceRequired, requiredTelemetry[],
│   │                                aecQGrade, controlConfigSeed}      († required for switching categories)
│   └─ operatingPoints[]          → {ambientTemperature, supplyVoltage, switchingFrequency, loadFraction}
│
├─ controller
│   ├─ behavioral              ideal, part-less control law (design values); never beside manufacturerInfo
│   ├─ manufacturerInfo            (PEAS shared identity fields)
│   │   ├─ orderableCodes[]    → PEAS orderableCode {code*, packing, quantity, package, status}
│   │   └─ datasheetInfo           ◄── the parametric catalog block
│   │       ├─ part        → datasheetInfoPartBase (incl. aecQualification) + {deviceType, technology}
│   │       ├─ function*   { category*, intendedTopologies[], modulation, conductionMode, channelCount,
│   │       │                maxPhaseCount, phaseShedding, currentSharing, syncRectification, isolation,
│   │       │                frequencyJitterSupported, regulationSensing }
│   │       ├─ electrical  { supplyVoltage, supplyVoltageAbsoluteMax, quiescentCurrent, shutdownCurrent, startupCurrent,
│   │       │                output{}, switchingFrequencyMin/Max, oscillator{}, maxDutyCycle, maxDutyCycleClampType, minOnTime,
│   │       │                minOffTime, referenceVoltage, referenceTolerance, softStartTime,
│   │       │                leadingEdgeBlanking, slopeCompensation{}, deadTime, lightLoadMode,
│   │       │                highVoltageStartup, capacitiveModeProtection, dynamicResponseEnhancer,
│   │       │                ── capability sub-objects ──
│   │       │                currentMode, errorAmplifier, gateDrive, uvlo[], isolation, senseAmplifier,
│   │       │                shuntReference, voltageReference, linearRegulator, hotSwap, syncRectifier,
│   │       │                burstMode, pfc, loadLine, synchronization, integratedPowerStage,
│   │       │                ledDriver, chargePump, idealDiode, rails[], motorDriver, wirelessPower,
│   │       │                poePd, poePse, usbChargePort, softStart, averageCurrentLimit, biasRegulator, enable, zeroCrossDetection,
│   │       │                disconnectSwitchGate, bootstrapChargePump,
│   │       │                modePin, configurationPins[], frequencyDither, batteryCharger, supervisor }
│   │       ├─ controlLaw  { controlScheme*, … }               (the printed control law, one closed form per scheme)
│   │       ├─ protections[] { kind*, threshold, hysteresis, mode, restartDelay, responseTime, rail, senseVoltage, settingResistance }
│   │       ├─ pins[]       { pin*, name*, function* }         (slim map for stencil wiring; the shared PEAS pin base — designator is the string `pin`, vocabulary is PEAS `pinFunction`, hoisted from CTAS controllerPinFunction 2026-08)
│   │       ├─ pinsByPackage[]  { package* (packageType), orderableCodes[] (codes of manufacturerInfo.orderableCodes), pins[]* (as `pins`) }   (parts whose packages number their pins differently; `pins` stays the canonical map)
│   │       ├─ digitalInterface { kind, maxClock, revision, address{}, configurableViaNvm,
│   │       │                     nonvolatileConfig{}, telemetry[], vidDac{}, digitalControl{} }
│   │       ├─ thermal     → datasheetInfoThermal + {maximumJunctionTemperature, thermalResistanceJunctionAmbient,
│   │       │                thermalResistanceJunctionCase}   (the two R_th are PEAS dimensionWithTolerance via
│   │       │                $ref to PEAS datasheetInfoThermalSemiconductor since ruling 231: {"nominal": 40}, never 40)
│   │       ├─ mechanical  → datasheetInfoMechanical (no shapeType, no pinout) + {packageType}
│   │       └─ compliance  { aecQGrade, moistureSensitivityLevel, rohsCompliant, reachCompliant,
│   │                        complianceTargets[] }
│   ├─ distributorsInfo[]          (PEAS shared)
│   └─ substitutesInfo[]           (PEAS shared)
│
└─ outputs[]   { biasLoss{}, thermal{}, selection{} }   (each carries the PEAS outputBase provenance shell)
```

`*` = required. An empty `controller: {}` is a valid pre-librarian seed (carry the spec in `inputs.designRequirements`); a resolved part carries `manufacturerInfo` (which requires `name` + `datasheetInfo`, and `datasheetInfo` requires `function`, and `function` requires `category`).

## The control law: ideal model or printed law

A controller document is one of two things, never both (2026-12-13; the schema refuses `manufacturerInfo` beside `behavioral`):

- an **ideal control block** for circuit simulation, with no part behind it: `controller.behavioral`, whose values are DESIGN values;
- a **catalogue part**: `manufacturerInfo.datasheetInfo.controlLaw`, the law as its datasheet prints it, beside the sheet's other
  values and their provenance. What the circuit sets (the timing resistor, the sense shunt, a divider, the drive rails) is
  never in it: the simulator reads that from the netlist.

Both are a complete `oneOf` keyed by `controlScheme` (each branch pins its discriminator with `const`).

### Ideal model (`controller.behavioral`)

Each branch carries exactly the parameters its `ctas_to_cias` lowering consumes, built from AAS comparator/multiplier + TDAS oscillator/timer/latch atoms (PEAS-RFC 0001):

- **`synchronousRectifier`** — `sensing` (`current` = secondary/tank-current sign via a sense element — the robust choice for resonant converters; `drainSource` = per-switch Vds body-diode emulation), `topology` (fullBridge/halfBridge/centerTapped), `driveHigh`/`driveLow` (gate-drive rails), then ONE of two forms: the one-level `threshold` + `hysteresis` (half-width on the sensed signal), or (2026-12-05) the two-level `turnOnThreshold` + `turnOffThreshold` (V; both or neither, and never with `threshold`/`hysteresis`). Either form may add `minimumOnTime` / `minimumOffTime` (s, > 0): once on (off), the gate stays on (off) at least that long. A catalogue part states these in `electrical.syncRectifier`.
- **`voltageModePWM`** — `switchingFrequency`* (Hz), `rampAmplitude`* (V; modulator gain = 1/Vramp), `maximumDutyCycle`, `driveHigh`/`driveLow`.
- **`peakCurrentMode`** — `switchingFrequency`* (Hz), `currentSenseGain`* (V/A), `slopeCompensation` (V/s; absent = none), `maximumDutyCycle`, `driveHigh`/`driveLow`. Lowered as a real PWM latch: EDGE-SET (once per oscillator cycle, at the clock's rising crossing of its logic midpoint) and RESET-DOMINANT (after a current-sense or max-duty reset the gate stays off until the next cycle's edge); `driveHigh` must differ from `driveLow` (the edge logic reads the gate's on/off state from the swing).
- **`constantOnTime`** — `onTime`* (s), `minimumOffTime` (s; absent = no blanking), `driveHigh`/`driveLow`.
- **`frequencyControl`** (LLC/resonant FM) — `centerFrequency`* (Hz), `vcoGain`* (Hz/V), `minimumFrequency`/`maximumFrequency` (clamps), `deadTime` (s), `driveHigh`/`driveLow`.
- **`pfcAverageCurrentMode`** — `switchingFrequency`* (Hz), `currentSenseGain`* (V/A), `driveHigh`/`driveLow`.
- **`quasiResonant`** (valley-switching offline flyback) — `currentSenseGain`* (V/A), `maximumFrequency`* (Hz clamp), `valleyDetectThreshold`* (V, falling crossing on the auxiliary-winding sense triggers turn-on), `blankingTime` (s), `maximumDutyCycle`, `driveHigh`/`driveLow`. No clock, so no `switchingFrequency`.

(`*` = required in that branch.) See `examples/ideal-sync-rectifier-behavioral.json` and `examples/ideal-voltage-mode-pwm-behavioral.json`. The mirrors on the atom side are `AAS comparator.behavioral` and the TDAS behavioral blocks.

### Printed law (`manufacturerInfo.datasheetInfo.controlLaw`)

Values that the rest of the sheet also uses have their one home in `electrical` and are not repeated here: the clock is
`electrical.oscillator` (f-vs-R_T curve or equation at the design's R_T, or `fixedFrequency`), COMP to the comparator is
`controlInput`, the ramp is `slopeCompensation`, the blanking is `leadingEdgeBlanking`, the timers are `minOnTime` / `minOffTime`,
the gate levels are `gateDrive.outputLevels`.

- **`voltageModePWM`** — `ramp`*: `{kind: fixed, amplitude}` (printed V) or `{kind: inputFeedForward, fractionOfInput, inputPin}` (TPS40200: VDD/10) or `{kind: rampPin, pin, comparatorOffset, resetResistance}` (LM25037); `maximumDutyCycle`; `dutyCycleClamp`, `lineDutyLimiter` (also on `peakCurrentMode`; see "Controller gaps 1–8" below).
- **`peakCurrentMode`** — `currentSense`*: `{pin, internalGain}` (external shunt: R_i = internalGain × R_shunt, the shunt from the netlist; `internalGain` in V/V as printed or drawn), `{switch: main, transresistance}` (internal sense, see "Converter ICs with integrated switches") or `{pin, internalGain, rampPin}` (emulated current, below); `maximumDutyCycle`.
- **`pfcAverageCurrentMode`** — `currentSense`* `{pin, internalGain}`.
- **`quasiResonant`** (LM5023, NCP1342 class) — `currentSense`* `{pin, internalGain}`, `maximumFrequency`*, `valleyDetectThreshold` (optional, stated only where printed), `blankingTime`.
- **`constantOnTime`** — `onTimeLaw`*, `feedbackReference`, `rippleSource` (see below).
- **`constantOffTime`** (ABT #3541 Part 5; TPS61089 adaptive constant-off-time peak-current boost) — `currentSense`* (internal form `{switch: main, transresistance}` only), `offTimeLaw`* (`{form: boostFrequencyResistor, k, capacitance, delay, programmingPin, inputPin, outputPin}`: R = k (1/f_SW − delay·V_OUT/V_IN)/capacitance, SLVSD38C p14 Eq 3 with k = 4, C_FREQ = 24 pF, t_DELAY = 86 ns; in CCM t_off = (C·R/k)·V_IN/V_OUT + delay).
- **`hystereticCurrentMode`** (ABT #3541 Part 5; TPS61099 SLVSD88M p10) — `currentRipple`* (PEAS `dimensionWithTolerance`, A peak-to-peak; 300 mA typ). The error amplifier sets the band's offset; that law is not printed.
- **`valleyCurrentConstantOnTime`** (ABT #3541 Part 5; TPS61240-Q1 SLVSAO4C p9) — `onTimeLaw` (optional: the sheet says the on-time is predicted from V_IN/V_OUT without printing the law). The valley threshold is the synchronous switch's `currentLimits` `valley` row.
- **`fourSwitchBuckBoost`** (ABT #3543; LM5175 class) — see "Four-switch buck-boost controllers" below.
- **`cascodeFlyback`** (UCC28610) — `cascodeDrive`*, `peakCurrent`*, `feedback`*, `valley`*; see "Controller gaps 1–8" below.
- **`primarySideRegulated`** (valley-switching flyback controllers regulated from the auxiliary winding or an FB-pin current: UCC28700 / 704 / 710 / 722 / 730 / 740) — see "Primary-side-regulated flyback controllers" below.

**Slope compensation (2026-12-13, one home).** `electrical.slopeCompensation` `{source, ramp}`, at least one of the two.
`source` `internal` (the part) | `external` (the design's parts) | `notApplicable` (the law needs none; never with a `ramp`).
`ramp` is the ramp as printed:
`{kind: perCycle, amplitude, pinCurrentAmplitude}` (V per clock period with no outside resistor; LM5001 0.45 V. The optional
`pinCurrentAmplitude`, in A, is the peak of a ramp current the part sends out of its current-sense pin, where the design's
resistance R adds I·R: LM3478 and LM3481 40 µA, LM5022 45 µA, LM5020-1 and LM5021-1 50 µA), `{kind: perCycleFromPin, pin, gain}`
(amplitude = gain × V(pin); TPS4021x `VDD`, 0.05: SLUS772G p19 Eq 17), `{kind: slope, rate}` (V/s), `{kind: programmedByResistor, k,
programmingPin}` (rate = k / R; LM5122 `SLOPE` 6e9 V·Ω/s, p17 Eq 5), `{kind: currentRampByResistor, k, programmingPin,
reachedAt}` (Alf ruling 230: the part adds no voltage; a current flows out of the current-sense pin `controlLaw.currentSense.pin`,
zero at the clock edge, reaching k / R(programmingPin) at `reachedAt`, present only while the main output is on; the design's
filter resistance at that pin turns it into the ramp voltage. `reachedAt` has one value, `oscillatorOnTime`: the on-time of the
part's `onOffTimeR` oscillator at the circuit's resistors. UCC2897A `RSLOPE`, k = 10 V = 5 × 2 V, SLUS829G p32 Eq 27 with t_ON
from p13 Eq 2; `source` is `external`, since the part makes no ramp without RSLOPE and the filter resistor. When the record
states them, the `controlLaw` must be `peakCurrentMode` with an external-shunt `currentSense` (`pin`, no `rampPin`) and the
oscillator must carry an `onOffTimeR` `frequencyEquation`; `scripts/validate.py` also refuses `source: internal` beside
`programmedByResistor` or `currentRampByResistor`; `examples/ucc2897a-active-clamp-forward.json`, whose design
requirement's 296 kHz is the onOffTimeR law at PMP9720's R_ON 57.6 kΩ / R_OFF 75 kΩ / R_DEL 10 kΩ), `{kind: pinCurrentPerCycle, pin,
pinCurrentAmplitude}` (Alf ruling 235: the part adds no voltage; a current flows out of `pin`, a pin of its own that is never
`controlLaw.currentSense.pin` (a current out of the current-sense pin is `perCycle.pinCurrentAmplitude`), zero at the clock edge
and reaching `pinCurrentAmplitude` (A, > 0) at the end of every clock (oscillator) period, also when the outputs take the
cycles in turn, whether or not the output is on (no gate is printed); the design's network on that pin (a resistor to the
comparator pin, or the current-sense filter) turns it into the ramp voltage, so the rise is pinCurrentAmplitude × f_clock × R.
LM5045 / LM5046 `SLOPE`, 100 µA typical, SNVS699I p9 / p17 6.3.10 / p23 Eq 5 and SNVS703H p9 / p15 7.3.10 / p23 Eq 5; `source`
is `external`, since the part makes no ramp without the design's network (SLOPE grounded: none). When the record states the
`controlLaw`, it must be `peakCurrentMode` with an external-shunt `currentSense` (`pin`, no `rampPin`); `scripts/validate.py`
also refuses `source: internal` beside it and a `pin` equal to `controlLaw.currentSense.pin`. No example yet: the LM5045 /
LM5046 records state no control law, oscillator or output arrangement to build one from), `{kind: adaptiveCapacitor, pin, transconductance,
buckOffsetCurrent, boostOffsetCurrent}` (four-switch parts only), `{kind: none}` (the part adds none; the design may add one
with its own parts), or `{kind: notPrinted}` (a ramp exists, its size
is not printed: the simulator refuses, never uses zero). A `source` without a `ramp` says that the ramp's size has not been
recorded: the simulator refuses that too, and a `peakCurrentMode` part that states no `slopeCompensation` at all. A `ramp` is refused beside a `controlLaw` that is not `peakCurrentMode` or `fourSwitchBuckBoost`.

**Leading-edge blanking.** `electrical.leadingEdgeBlanking` (s) is a plain number, or a `dimensionWithTolerance` with every bound
> 0 when the sheet prints minimum / typical / maximum (UCC28710 180 / 235 / 280 ns). A `primarySideRegulated` part must state it.

**Gate-drive levels (2026-12-02, array form 2026-12-03).** `electrical.gateDrive.outputLevels` is an array with one entry
per driven output (channel; a single-output part has one entry). Each entry states that output's levels relative to the
part's own pins, as printed: `railToRail` {highPin, lowPin}, `belowSupply` {supplyPin, swing} (P-channel drivers: TPS40200
VDD − 6/8/10 V), `regulated` {referencePin, level}, or `regulatedCappedBySupply` {supplyPin, referencePin, level}
(2026-12-03): high = referencePin + min(supplyPin − referencePin, level), low = referencePin (LM3478 VDR = VIN below
7.2 V, else 7.2 V); every field is required and no reference pin is inferred (where the sheet names none, the provenance
`verificationMethod` says what the pin rests on). Every entry requires `output` (2026-12-03), the pin(s) carrying the
levels: `{kind: single, pin}` (TPS40200 `GDRV`, LM3478 `DR`) or `{kind: split, sourcePin, sinkPin}` (UCC27531 `OUTH` /
`OUTL`: the source pin carries the high level, the sink pin the low level, each open while the other is active).
`pullUpResistance` / `pullDownResistance` (PEAS `dimensionWithTolerance`, ohms, DC values as printed; the test current
goes in the provenance) are required for `split` and optional for `single` (absent: an ideal level source, no value
substituted). `inputPin`, the pin whose logic level commands the output, is required on every entry of a
`function.category: gateDriver` part and forbidden on any other part (a controller's output is commanded by its internal
scheme). Every kind also requires `onLevel` (`high` | `low`, 2026-12-02): which
of the two levels turns the driven switch on, as the sheet states it (TPS40200 "designed to drive P-channel power FETs" →
`low`). It is the output level during the PWM on-time; there is no default and it is not inferred from the kind or from
`channelConfiguration`. No part states drive rails (`driveHigh` / `driveLow` belong to the ideal
model): the simulator drives the gate from the real pin voltages.

**Error-amplifier output levels (2026-12-02).** `electrical.errorAmplifier.outputLevels` holds the printed COMP / EA
output limits: `high` (VOH, upper limit or COMP high clamp) and/or `low` (VOL, lower limit, low clamp), each
`{referencePin, level}` with `level` a PEAS `dimensionWithTolerance` in volts measured from `referencePin` (negative for a
level printed below a supply, e.g. `VREF` −1.2 V). At least one side is required; an absent side means "not printed",
never 0 V or a rail. Where a sheet prints both a swing and a COMP clamp on one side, the clamp is stored. Printed
values only: absolute-maximum ratings, curve read-offs and ramp peaks are not output levels. Example (LM3478, SNVS085Y
p.6): `high {referencePin AGND, level {1.8, 2.2, 2.4}}`, `low {referencePin AGND, level {0.2, 0.56, 1.0}}`.

**Error-amplifier disable (2026-12-12).** `electrical.errorAmplifier.disable` `{pin*, aboveVoltage*}` holds the printed way
the circuit switches the amplifier off: with `pin` above `aboveVoltage` (PEAS `dimensionWithTolerance`, V) the amplifier
is off and its output is high impedance, so COMP is driven from outside (slave mode of an interleaved controller). A bound
the sheet does not print is left out, never inferred; a simulator treats the amplifier as off only above the printed
`maximum`. Example (LM25122-Q1, SNVSAF0B p.6): `{pin FB, aboveVoltage {nominal 2.7, maximum 3.4}}`.

**Emulated peak current mode (2026-12-13, Alf approved).** `controlLaw.currentSense` `{pin, internalGain, rampPin}`, all three
required: the part does not measure the rising current. LM5117 (SNVS698F p15 to p17; LM25117 SNVS714F p16 to p18 is the same)
measures the falling current in the low-side shunt just before the main switch turns on, multiplies it by `internalGain` (10) and
holds it. During the on-time the design's resistor from the switch node charges the design's capacitor on `rampPin`
(R_RAMP, C_RAMP: never in the record), and the part empties it while the main switch is off. The comparator law is
internalGain × V(sensed) + V(`rampPin`) against `electrical.controlInput` (V(COMP) − 1.2 V), and the same sum ends the cycle at
internalGain × `electrical.currentMode.maxThresholdVoltage` (10 × 0.12 V = 1.2 V). V(sensed) is the drop of the falling current,
which lies BELOW the shunt's ground: V(CSG) − V(CS) on LM5117 (Figure 21 p16; p8 "CSG to CS"). `electrical.slopeCompensation` is
`{source: external, ramp: {kind: none}}`: what the built ramp has over the real current is the compensation, and the part adds
nothing else. The resistance of the switch that empties the capacitor is not printed and not recorded; a simulation must be given it.
`examples/lm5117-emulated-current-mode-buck.json`.

`scripts/validate.py` also checks that `currentSense.pin`, `currentSense.rampPin`, `oscillator.programmingPin`, `ramp.inputPin`, the
`gateDrive.outputLevels` pins (level pins, output pins, `inputPin`), the `errorAmplifier.outputLevels` reference pins
and the `errorAmplifier.disable` pin name a pin of the part; and, for `gateDrive.outputLevels` (2026-12-03, replacing "exactly one `gate` pin"): every output
pin's `function` is a gate-drive role (`gate`, `pwmOutput`, `gateHighSide`, `gateLowSide`, `syncRectifierGate`),
`sourcePin` ≠ `sinkPin`, no pin is the output of two entries, a `regulatedCappedBySupply` entry's `supplyPin` ≠
`referencePin`, and a gateDriver's entries do not share an `inputPin`.

**Converter ICs with integrated switches (ABT #3541, Alf approved 2026-12-10).**
- `electrical.integratedPowerStage.switches[]` (≥ 1): each integrated power switch, closed, `{role*, drainPin*, sourcePin*,
  inputPin, channelType, converterChannel, onResistancePoints, semiconductorRef, semiconductorDie, currentLimits[], bodyDiode,
  offStateLeakage}`.
  `role` `main` = the switch the control law turns on (buck high side, boost / flyback low side), `synchronous` = the
  complementary rectifier, `clamp` (Alf ruling 216, 2026-12-22) = the active-clamp switch of an active-clamp flyback or forward
  stage: off while the main switch is on, on (after the dead time) while it is off, returning the leakage and magnetising energy
  through the clamp capacitor, carrying current in both directions (LMG2610 SNOSDE2A p1, p7: high side `DH`→`SW`, 248 mΩ). Its
  controller-side counterpart is `gateDrive.outputArrangement` `activeClamp` `clampOutput`. `halfBridgeHigh` / `halfBridgeLow`
  (Alf ruling 251, 2027-01-01) = the two switches of a half-bridge driven in turn at about 50 % duty, neither a rectifier (LLC
  stage: FSFR2100, high side `VDL`→`VCTR`, low side `VCTR`→`PG`); always a pair with no other switch on that channel, and refused by the
  converter (`Unsupported`, `.role`) until a leaf models the stage. `drainPin` / `sourcePin` name
  `pins[]` (buck HS `VIN`/`SW`, LS `SW`/`PGND`; boost LS `SW`/`GND`, rectifier `VOUT`/`SW`). `inputPin` (ruling 216) is the
  logic input that commands the switch on a `powerStage` part driven by an external controller (LMG2610 low side `INL`, high
  side `INH`, p4; LMG3624 `IN`); it names a pin of the part and is allowed on `powerStage` parts only (`validate.py`); a
  converter IC whose own law drives the switch leaves it out. `channelType` `nChannel` | `pChannel`. `converterChannel`
  (1 .. `function.channelCount`) is required when `channelCount` > 1. `onResistancePoints` rows have the CTAS 533e1e8 shape.
  `currentLimits[]` `{kind*, current*, conditions}`: `peak` (main: ends the on-time cycle by cycle; clamp: turns that switch off
  for the rest of its own input pulse when its current, positive from `drainPin` to `sourcePin`, crosses the limit, LMG2610 p27
  8.3.9), `valley` (synchronous: holds the next on-time off until the current falls below it), `negative` (synchronous: turns it
  off at that reverse current, a negative value), `zeroCross` (synchronous: diode-emulation turn-off). A main or clamp switch
  carries only `peak`, a synchronous switch only the other three. `current` is a PEAS `dimensionWithTolerance` in A, signed,
  positive in the switch's normal conduction direction. `conditions` `{junctionTemperature, inputVoltage}` when printed.
  `bodyDiode` `{forwardVoltage*, current*}` and `offStateLeakage` `{current*, voltage*}` only when printed. Exactly one `main`,
  at most one `synchronous` and at most one `clamp` (schema, single-channel; `validate.py` per channel for multi-channel parts);
  `switchCount` == `switches.length` (`validate.py`). `switches` and the single-FET `onResistancePoints` are mutually exclusive.
  Hiccup stays in `protections[]`. Example: TPS54202 (SLVSD26C p5) main `VIN`→`SW` 148 mΩ, `peak` 2.5/3.2/3.9 A; synchronous
  `SW`→`GND` 78 mΩ, `valley` 2.0/3.0/4.3 A.
- **SAS link of a switch (ruling 216).** `semiconductorRef` is the switch's SAS mosfet record, written as a TAS data URI in the
  CIAS component-URI form (`"TAS/data/mosfets.ndjson?partNumber=LMG3624"`), only when that record exists; it must resolve to
  exactly one record whose `part.gateInterface` is `integratedDriver` (a TAS-side referential check, not the schema).
  `semiconductorDie` names the switch's die in a multi-die SAS record (`dies[].name`, LMG2610 `Low-side` / `High-side`, p7) and
  needs `semiconductorRef`. Per switch, `semiconductorRef` **may stand beside** `onResistancePoints` (the old exclusivity is
  lifted): the printed R_DS(on) rows stay in CTAS because the CTAS converter lowers from them and may not read another module,
  while the device physics (V_DS, Coss, Qoss, switching times, thermal) live in SAS. When both are present, the 25 °C row
  equals the SAS `onResistance` (referential check). The single-FET top-level form keeps `semiconductorRef` and
  `onResistancePoints` mutually exclusive. Examples: `lmg3624-gan-power-stage.json` (one main switch `D`→`S`, `inputPin` `IN`,
  155 / 220 mΩ at 25 °C, 3 A and 276 mΩ at 125 °C, `peak` 5.4 / 6 / 6.6 A, SLUSFB7C p3, p7) and `lmg2610-acf-half-bridge.json`
  (main `SW`→`SL` via `INL` 170 mΩ / 325 mΩ, `peak` 5.4 / 5.9 / 6.4 A; clamp `DH`→`SW` via `INH` 248 mΩ / 470 mΩ, `peak`
  3 / 3.5 / 4 A, SNOSDE2A p4, p7). The input-logic level of an R_DS(on) row (V_IN = 5 V) is not a gate-drive voltage and is not
  stored in `gateDriveVoltage`.
- `controlLaw.currentSense` (peakCurrentMode) is a `oneOf`: `{pin, internalGain}` (external shunt),
  `{pin, internalGain, rampPin}` (emulated current) or `{switch: "main", transresistance}` (V/A; the comparator sees transresistance × I(main switch); printed, or the exact
  reciprocal of a printed A/V figure: TPS54360 12 A/V → 1/12). With the internal form `electrical.slopeCompensation.ramp` is
  required: no outside part can add a ramp.
- `controlLaw` `constantOnTime`: `onTimeLaw` (`$defs/onTimeLaw`): `{form: inverseInput, k, programmingPin, inputPin}`
  t_ON = k·R_prog/V(inputPin) (LM5017 / LM5160 k = 1e-10 C), `{form: outputOverInput, k, inputPin, outputPin}`
  t_ON = k·V(outputPin)/V(inputPin) (TPS62160-Q1 420 ns, TPS62175 1 µs), `{form: fixed, onTime}`. `feedbackReference`
  `internal` (FB vs `referenceVoltage`) | `errorAmplifierOutput` (FB vs the part's own amplifier output, LM5160);
  `rippleSource` `external` | `internalEmulated` (DCS-Control) | `selectedByModePin` (below). `onTimeLaw` is required; the
  minimum on / off times are `electrical.minOnTime` / `minOffTime`.
- Constant-on-time additions (Alf ruling 216, 2026-12-22):
  - `rippleSource` `selectedByModePin`: the level the circuit ties `electrical.modePin` to selects the ripple source, and each
    level states its own `levels[].rippleSource` (`external` | `internalEmulated`, `$defs/rippleSourceKind`). The schema then
    requires a **logic** `modePin` (no `sourceCurrent`) whose every level carries `rippleSource`. LM5161-Q1 (SNVSAF9A p16
    Table 2): FPWM grounded or floating = internal ripple injection (DCM at light load), FPWM = VCC = external ripple needed
    (CCM).
  - `onTimeLaw.printedPoints[]` (`inverseInput` and `outputOverInput`): the sheet's electrical-characteristics on-time rows as
    printed, `$defs/onTimePoint {onTime*, inputVoltage*, programmingResistance | outputVoltage}`; `onTime` is a PEAS
    `dimensionWithTolerance` in s (an unprinted bound left out). `inverseInput` points carry `programmingResistance` and never
    `outputVoltage`; `outputOverInput` points the reverse. They are stored **beside** the law, never fitted into `k`: a consumer
    simulates with the law, and the points carry the part's spread (a referential pass can report a law that leaves a point's
    printed range). LM5161-Q1 p6: 24 V / 100 kΩ 420 / 540 / 665 ns, while Eq. 3 (p13, k = 1.008e-10) gives 420 ns.
  - `outputOverInput` takes `outputPin` **or** `outputVoltageFrom` (exactly one). `outputVoltageFrom` `regulationSetpoint`
    (a one-value enum, on purpose) = V_OUT is the output the circuit regulates (V_ref × the FB divider), for a part with no
    output-sense pin (TPS62821 p9 Eq. 1, k = 450 ns, FB only).
  - New form `{form: outputOverInputAtSwitchingFrequency, inputPin, outputPin | outputVoltageFrom}`: t_ON = V_OUT / (V(inputPin)
    × f_SW), f_SW the part's own frequency (`electrical.oscillator.fixedFrequency`, or the `fixedFrequency` of the
    `pinSelection` setting the circuit selects, or the `switchingFrequency` of the `configurationPins` setting the circuit
    selects). No `k` (TPS62903 / TPS629210-Q1, 2.5 or 1 MHz on MODE/S-CONF).
- Form `{form: inputOverHeadroom, k, inputPin, outputPin | outputVoltageFrom}` (Alf ruling 218, 2026-12-23): t_ON = k ×
  V(inputPin) / (V(inputPin) − V_OUT), k in s. TPS62903 SLVSES3A p14 Eq. 5 and TPS629210-Q1 SLVSFS6C p17 Eq. 5: k = 100 ns, the
  AEE on-time. It equals V_OUT / (V_IN f_SW) at the printed AEE frequency f_SW = 10 MHz × V_OUT (V_IN − V_OUT) / V_IN² (Eq. 4 /
  Eq. 8), so the two printed laws agree. A consumer refuses V_OUT ≥ V_IN.
- Examples: `lm5161-q1-cot-fpwm-ripple.json` (FPWM `openLevel` low; low = `autoLightLoad` + `internalEmulated`, high = `fromVoltage`
  3 V min + `forcedPwm` + `external`; k = 1.008e-10 with the four p6 rows) and `lm5017-cot-integrated-switches.json` (four
  SNVS783K p5 rows beside k = 1e-10).
- `electrical.fixedOutput` `{voltage*, sensePin*}`: internal divider, used instead of `referenceVoltage` + external divider.
- `electrical.modePin`, logic form `{pin*, levels*: [{logicLevel: low, lightLoad}, {logicLevel: high, fromVoltage, lightLoad}]}`, exactly
  these two in this order, `lightLoad` `forcedPwm` | `autoLightLoad`: what each level of a logic mode pin selects (LM5160 FPWM
  low = diode emulation, high = forced PWM). `fromVoltage` (dWT, V) is the printed voltage above which the pin reads high (LM5122
  1.24 V); absent = not recorded. The resistor-strapped form is below. Logic form only (ruling 216): `openLevel` `low` | `high` is
  the level an unconnected (floating) pin reads as, where the sheet prints it (LM5161-Q1 p16 Table 2: "GND or Floating (High Z)"
  = 0, so `low`); absent = not printed, and a consumer then refuses an open pin. A level may state `rippleSource` (see
  `selectedByModePin` above); absent = that level does not change it.
- `validate.py` additionally checks the switch counts above (including at most one `clamp` per channel), and that `drainPin` /
  `sourcePin` / `inputPin`, the on/off-time law pins, `modePin.pin` and `fixedOutput.sensePin` name a pin of the part, and that
  `inputPin` appears only on `powerStage` parts.

**Four-switch buck-boost controllers (ABT #3543, Alf approved 2026-12-10; LM5175 SNVSA37A, LM5175-Q1 SNVSAD9, LM5176 SNVSAI1D).**
- `controlLaw` `fourSwitchBuckBoost` (it has no ideal model). One PWM
  comparator runs two modulators on one inductor. All fields required, the block closed:
  - `buckModulation` / `boostModulation`: `valleyCurrentMode` | `peakCurrentMode` (LM5175: buck valley, boost peak, p14).
  - `modeSelection` `{kind: inputVersusOutput, inputSensePin, outputSensePin}`: buck while V(input) > V(output) (LM5175 `VISNS`,
    `VOSNS`, p12). A transition mode near V_IN = V_OUT that the sheet does not print is not described.
  - `currentSense` `{pin, returnPin, internalGain}`: the comparator sees internalGain × V(pin, returnPin) (LM5175 `CS`, `CSG`,
    A_CS = 5, p13). The simulator finds the shunt between the two pins' nets.
  - The constant of the comparator law (LM5175 eq.7/9 p18: buck V_COMP = 1.6 V + A_CS·R_S·i_L(valley) − V_slope, boost
    V_COMP = 1.6 V + A_CS·R_S·i_L(peak) + V_slope) is `electrical.controlInput` `{pin: COMP, offset 1.6, gain 1}`, which a
    `fourSwitchBuckBoost` part must state with both `offset` and `gain` (it replaced the block's `comparatorOffset`,
    2026-12-10 COMP-to-PWM ruling; see below).
  - The ramp is `electrical.slopeCompensation.ramp` `{kind: adaptiveCapacitor, pin, transconductance, buckOffsetCurrent, boostOffsetCurrent}`, required:
    I = gm·|V_in − V_out| + offset charges the design's C_SLOPE from each clock edge (LM5175 2 µS, 6 µA, 5 µA; p7, eq.7/9).
  - `gateOutputs` `{buckHighSide, buckLowSide, boostHighSide, boostLowSide}`: pin names; each the `output.pin` of exactly one
    `gateDrive.outputLevels` entry (`validate.py`).
  - Design values (R_T, C_SLOPE, R_SENSE, the MODE strap, C_SS, R_SNS, C_DITH, the EN divider) come from the circuit; the
    closed block cannot carry them.
- `electrical.oscillator.frequencyEquation` form `reciprocalLinearR` `{a, b, validRange}`: f = 1/(a·R + b), `a` in s/Ω, `b` in s
  (LM5175 eq.5 p16: a = 37e-12, b = 200e-9, 100–600 kHz). Allowed with `programming: resistor`.
- `electrical.gateDrive.deadTimes[].edge` gains `highSideOffToLowSideOn` and `lowSideOffToHighSideOn` (synchronous half-bridge
  legs; LM5175 tDT1 / tDT2 55 ns typ, p8). The bootstrap lockout is the `electrical.uvlo[]` entry of `side: floating`, in V
  across BOOT–SW: `stopThreshold`, `hysteresisVoltage` (on a sheet that prints one threshold and the difference; never beside both
  thresholds) and `refreshThreshold` (floating side only: below it the part forces a low-side pulse) (LM5175 2.73 V, 0.28 V,
  refresh 4.45 V; LM5176 prints no refresh threshold).
- `electrical.currentMode.valleyLimitVoltage` (V, signed, measured as V(currentSense.pin) − V(currentSense.returnPin); LM5175
  −0.076 V). `maxThresholdVoltage` keeps the peak limit in the same convention (LM5175 +0.170 V).
- `electrical.softStart` `{pin*, chargeCurrent*, clampVoltage, referenceOffset, reference*: lowerOfSoftStartAndReference,
  diodeEmulationBelow}`: the amplifier regulates to min(referenceVoltage, V(SS) + referenceOffset) (LM5175 5.65 µA, 1.27 V,
  −15 mV, p6). `diodeEmulationBelow` (number, V, > 0): while the soft-start pin is below this voltage the part forces diode
  emulation of the synchronous rectifier, whatever its mode pin selects (LM5122 1.2 V, SNVS954H p23); the turn-off threshold is
  `zeroCrossDetection`. A sheet that prints neither `clampVoltage` nor `referenceOffset` (LM5117 / LM25117 7.3.6: "regulates
  the FB pin to the SS pin voltage or the internal 0.8-V reference, whichever is lower") leaves them absent; the converter
  then charges the pin at `chargeCurrent` with no clamp and regulates to min(referenceVoltage, V(SS)) (Alf ruling 225). Such a
  pin has no DC operating point of its own, so a run starts from initial conditions. `diodeEmulationBelow` is still read
  against `clampVoltage` and needs it.
- `electrical.enable` `{pin*, startThreshold*, stopThreshold | hysteresisVoltage, standbyThreshold, hysteresisCurrent}` (dWT; V, A;
  the shared shape `$defs/pinThreshold`, a falling level or the printed difference but not both): the enable / programmable
  line-UVLO pin the design's divider drives (LM5122 `UVLO` 1.17/1.2/1.23 V, 0.3/0.4/0.5 V, 7/10/13 µA, p7). `electrical.uvlo`
  stays the supply-rail lockout.
- `electrical.zeroCrossDetection` `{positivePin*, negativePin*, threshold*}` (dWT, V, signed): diode-emulation turn-off of the
  synchronous switch by a controller with external switches (LM5122 `CSP`–`CSN` 0.5/6/12 mV falling, p9).
- `electrical.disconnectSwitchGate` `{gatePin*, sourcePin*, supplyPin*, chargeCurrent*, levelAboveSupply*, gateSourceDetection
  {threshold*, hysteresis, supplyVoltage}}` (dWT; A, V): the gate
  output for an N-channel MOSFET between the power input and the converter. While the part runs, its charge pump sources
  `chargeCurrent` into `gatePin` up to V(`supplyPin`) + `levelAboveSupply` (LM5121 `DG` / `DS` / `VIN`, 25 µA, 9.5/10.5/11.5 V at
  V_VIN = 4.5 V, SNVS963C p6–7). The converter (`CtasContext::disconnectSwitchGate`) models that and nothing else of the pin: while
  the enable pin or the supply lockout holds the part off, the level is 0 V and the pin is held at ground. The sheet says only
  "disconnection switch disabled" and prints no pull-down, so the strength of that hold is the model's, not the part's: the slope
  of the charging law, `chargeCurrent` per 10 mV. Not simulated, and reported as such: the inrush-current limit, the circuit breaker and
  the gate-source voltage the part waits for before it starts the soft start. `gateSourceDetection` (ruling 180 draft) stores that
  detection: set while V(`gatePin`) − V(`sourcePin`) rises above `threshold`, cleared below `threshold` − `hysteresis`, printed at
  V(`supplyPin`) = `supplyVoltage` (LM5121 VGS-DET, DG to DS rising, V_VIN = 12 V: 4.0 / 5.4 / 6.5 V, hysteresis 0.2 V, SNVS963C p7).
  The functions it releases name it (`bootstrapChargePump.enabledBy` `gateSourceDetection`); the soft start's wait is still not simulated.
- `electrical.bootstrapChargePump` `{bootPin*, switchNodePin*, chargeCurrent* {current*, switchNodeVoltage, levelAboveSwitchNode},
  regulation*[] {switchNodeVoltage*, level*, loadCurrent}, enabledBy*[]}` (dWT; A, V): an internal charge pump that keeps the
  high-side driver's bootstrap capacitor charged while the power stage does not switch (100 % duty cycle, bypass). While every
  condition in `enabledBy` holds, the pump sources `chargeCurrent.current` into `bootPin` until V(`bootPin`) − V(`switchNodePin`)
  reaches the `regulation` level printed at the present switch-node voltage; it never sinks. `regulation` holds one entry per
  printed switch-node voltage, strictly ascending (checked by `scripts/validate.py`). `enabledBy` names blocks of the same record,
  never a string condition: `enable` = `electrical.enable` (its pin above `startThreshold`), `inputUvlo` = the `electrical.uvlo[]`
  entry with `side: input`, `gateSourceDetection` = `electrical.disconnectSwitchGate.gateSourceDetection` (the disconnect switch's
  gate-source voltage above its threshold); the record must carry each block it names. LM25122-Q1 (SNVSAF0B): `BST` / `SW`, 100 µA min / 200 µA
  typ at V_VIN = V_SW = 9 V and V_BST − V_SW = 5 V (p8); 5.3 / 6.2 / 6.75 V at V_SW = 9 V and 7 / 8.5 / 9 V at V_SW = 12 V, 70 µA
  drawn (p8, Figure 11 p10); enabled "when the UVLO pin voltage is greater than 1.2 V and the VCC voltage exceeds the VCC UV
  threshold" (§7.3.9 p18) = `[enable, inputUvlo]`. LM5121 (SNVS963C §7.3.10 p19) adds "and DG to DS voltage is greater than the VGS
  detection threshold" = `[enable, inputUvlo, gateSourceDetection]`. Not in this block: the BST DC bias current (30 / 45 µA, p8) and the boot
  diode's leakage, which load the pin; the BST-to-SW lockout is `uvlo` with `side: floating`.
- `electrical.averageCurrentLimit` `{positivePin, negativePin, threshold, transconductance, action: dischargeSoftStart}`, all
  required (LM5175 `ISNS(+)` / `ISNS(–)`, 43/50/57 mV, 1 mS, p7).
- `electrical.biasRegulator` `{outputPin*, inputPin*, regulationVoltage*, currentLimit, dropoutResistance, auxiliaryInput
  {pin, switchoverVoltage}}` (LM5175 VCC from VIN 6.95/7.35/7.88 V, ≥ 65 mA, 9.3 Ω typ; BIAS above 7.25/8/8.75 V; p6).
- `electrical.modePin`, strapped form `{pin, sourceCurrent, levels[]}`, all required: a resistor-strapped mode pin; each level
  `{fromVoltage, lightLoad: ccm | diodeEmulation, overload: hiccup | cycleByCycle}`. Only the first level may have
  `fromVoltage: null` (from 0 V), and need not (LM5176 prints nothing below 1.18 V, so a voltage below its first level is
  unprinted). Ascending order is checked by `validate.py`. `sourceCurrent` tells the two forms apart; `ccm` is the same mode as
  the logic form's `forcedPwm` and `diodeEmulation` the same as `autoLightLoad`.
- `electrical.frequencyDither` `{pin, current, upperThreshold, lowerThreshold, deviation}`, all required: a triangle on the
  design's capacitor modulates f_SW by ± `deviation` (LM5175 10.5 µA, 1.27 / 1.16 V, 0.05; p7, p17). LM5176's "10 %" is
  ambiguous (± or peak to peak) and stays unfilled.
- `validate.py` checks that every pin these blocks name is a pin of the part, the `gateOutputs` rule above, ascending
  `modePin.levels[]` and `frequencyDither.upperThreshold` > `lowerThreshold`. Example:
  `examples/lm5175-four-switch-buck-boost.json`.

**Primary-side-regulated flyback controllers (Alf approved 2026-12-12; UCC28700 SLUSB41A, UCC28700-Q1 SLUSC61A, UCC28704
SLUSCA8A, UCC28710 SLUSB86C, UCC28722 SLUSBL7B, UCC28730 SLUSBL5A, UCC28740 SLUSBF3D).**
- `controlLaw` `primarySideRegulated` (it has no ideal model). An internal control voltage V_CL sets the
  frequency and the peak-current threshold. Turn-on at the first valley after 1/f_SW(V_CL) has elapsed, or after the
  zero-crossing timeout; turn-off when the sensed current reaches the threshold; constant current by holding the
  demagnetisation duty. Closed, `*` required; dWT = PEAS `dimensionWithTolerance`:
  - `voltageFeedback`* by `kind`: `kneeSample` `{pin*, regulationLevel* (dWT, V)}` (VS sampled at the end of
    demagnetisation), or `feedbackCurrent` `{pin*, controlLawGain* (ohm), controlLawOffset* (V), inputResistance (dWT, ohm),
    inputOffset (dWT, V)}`: V_CL = offset − gain·I(pin) (UCC28740: 5 V − 192 kohm·I_FB, 10 / 14 / 18 kohm + 0.55 V; p.5, p.9).
  - `modulationLaw` `{points*[] {controlVoltage* V, frequency* Hz, peakThreshold* V}, frequencyInterpolation* linear |
    logarithmic, belowFirstPoint* hold | unmodelled}`: at least two points, strictly ascending (`validate.py`). The points are
    numbers the sheet prints (figure tick labels, provenance naming figure and page; the electrical-characteristics typical
    where both exist), never read off a curve. Absent = not printed against a control voltage (UCC28910 / UCC28911, only
    against normalised power): a simulator refuses. `unmodelled`: UCC28730 below 0.75 V.
  - `constantCurrent`* `{demagDutyLimit* (dWT, fraction in (0, 1))}`.
  - `currentSense`* by `kind`: `shunt` `{pin*, internalGain*}`, or `senseFetResistor` `{pin*, equivalentThreshold* (dWT, A·ohm),
    shortedPeakCurrent* (dWT, A), shortedResistanceMax* (ohm), resistanceMin* (ohm)}` (integrated FET, UCC28910 p.6, p.10).
  - `lineCompensation` `{currentRatio* (dWT, A/A)}` (K_LC).
  - `cableCompensation` by `kind`: `programmable` `{pin*, maxPinVoltage* (dWT, V), maxVsShift* (dWT, V), internalResistance*
    (ohm), mirrorResistance* (ohm)}`, or `fixed` `{vsShiftAtFullLoad* (dWT, V)}`. Absent = the part has none (UCC28740).
  - `valley`* `{zeroCrossingTimeout* (dWT, s), negativeClampLevel* (dWT, V, NEGATIVE: "250 mV below ground" is −0.25)}`.
  - `startup` `{limitedCycles*, specialMode {entryVsLevel* V, exitVsLevel* V, peakFraction*, demagDutyLimit*}}`; exit above
    entry (`validate.py`).
- The blanking after turn-on is `electrical.leadingEdgeBlanking`, required on such a part.
- **Not schema fields, but run settings:** the speed (integrator time constant) of the internal voltage regulator and the
  slope fraction at which the knee sampler holds. No sheet prints them, so they are never stored on a part: the simulation
  run states them explicitly and a simulator refuses when they are missing. Steady state does not depend on the first.
- Design values (R_CS, the line-compensation resistor, R_CBC, R_IPK, the VS divider, the optocoupler) come from the circuit.
- `electrical.gateDrive.outputLevels[].output` of kind `single` may state `pullUpCurrent` (A): the printed source current of a
  driver whose high side is a current source, a dWT (UCC28710 20 mA min / 25 mA typ) or `{thresholdScaled
  {atMinimumThreshold*, atMaximumThreshold*}}` (dWT each), linear with the scheme's peak-current threshold (UCC28722 base
  drive, 15 / 19 / 23 mA to 31 / 37 / 42 mA). It is never converted to a pull-up resistance.
- Example: `examples/ucc28710-primary-side-regulated-flyback.json`.

**COMP / CTL to the PWM comparator (2026-12-10 ruling, `docs/proposals/comp-to-pwm-gain-and-oscillator-range.md`).**
- `electrical.controlInput` `{pin*, offset, gain, polarity}`, closed, one field for every scheme that compares a control pin with a
  ramp or a sensed signal (peakCurrentMode, voltageModePWM, quasiResonant, pfcAverageCurrentMode, fourSwitchBuckBoost).
  The comparator sees `gain × (V(pin) − offset)`. `pin` (a `pins[].name`): COMP of the internal amplifier, CTL of an opto /
  PoE input. `offset` (PEAS `dimensionWithTolerance`, V, signed): the pin voltage at zero command: the printed COMP offset,
  level shift, VZDC, or in voltage mode the ramp valley. `gain` (`dimensionWithTolerance`, V/V, every stated bound > 0).
- **Comparator-node convention.** The comparator node is the one the sheet draws. `controlLaw.currentSense.internalGain`
  maps the CS pin to it and `controlInput.gain` maps the control pin to it, so a part whose CS goes straight to the
  comparator has `internalGain` 1 and a printed ΔVCOMP/ΔVCS goes in `gain` as its exact reciprocal (UCC28C45 SLUS458I p8
  A_CS 2.85 / 3 / 3.15 → gain 1/3.15, 1/3, 1/2.85; offset 1.15 V typ → `{nominal: 1.15}`).
  `currentMode.maxThresholdVoltage` and `slopeCompensation.ramp` stay referred to the CS pin.
- **Inverse pins (2027-01-01).** `polarity` `inverse`: more pin voltage means less output, and the comparator sees
  `gain × (offset − V(pin))` (TEA1753T PFCCOMP: zero on-time at 3.5 V, maximum on-time at 1.25 V). `direct`, or absent: the
  law above. `ctas_to_cias` refuses an inverse pin (`Unsupported`).
- **Absent = not printed.** An absent `offset` or `gain` means the sheet does not print it (LM3478, LM3481 store
  `{pin: COMP}` only); a simulator refuses (MissingDatasheetField) instead of using 0 or 1, and refuses the same way for a
  part-form clocked scheme with no `controlInput`. A value from the maker's simulation model enters with provenance
  `manufacturerSimulationModel`. A typical-only value is `{nominal}`. **The EC table beats the prose** (LM5121 / LM25122-Q1:
  table 1.00 / 1.10 / 1.20 V stored, the prose "1.2-V" noted in `verificationMethod`).
- Examples: LM5022 `{pin: COMP, offset {nominal 1.4}, gain {nominal 0.33}}` (SNVS480J p6, p11); TPS40170, voltage mode,
  `{pin: COMP, offset {0.7, 1.0, 1.2}, gain {nominal 1}}` (SLUS970C p5 VVALLEY); LM5175 `{pin: COMP, offset {nominal 1.6},
  gain {nominal 1}}` (`examples/lm5175-four-switch-buck-boost.json`).
- `electrical.oscillator.frequencyEquation` gains `inverseROffset` `{k, r0, validRange}`: f = k/(R + r0), `k` Hz·Ω > 0, `r0` Ω
  signed (LM5117 SNVS698F Eq.3 RT = 5.2e9/fSW − 948 → k 5.2e9, r0 948), with `programming: resistor`, constants as printed (converted to SI only). A
  simulator refuses when R + r0 ≤ 0 at the circuit's R. A sheet that prints 1/f as a straight line in R uses `reciprocalLinearR`
  (LM5141 SNVSAU0 Eq.1 → a 8.6e-12 s/Ω, b 2.16e-8 s); the form `inverseAffineR` was the same law with a and b swapped and is gone.
- `electrical.oscillator.frequencyEquation` form `polynomialRC` `{kFC, kF2, kF, k0, kC, kC2, validRange}` (2026-12-12 ruling), with
  `programming: resistorCapacitor`, for a sheet that prints the timing resistor as a function of f_SW and C_T:
  1/R = kFC·f·C + kF2·f² + kF·f + k0 + kC·C + kC2·C². All six coefficients are required and signed as printed; a term the sheet
  does not print is 0. Units: `kFC` S/(Hz·F), `kF2` S/Hz², `kF` S/Hz, `k0` S, `kC` S/F, `kC2` S/F². TPS40210 SLUS772G Eq.14 p16
  (the same as SLVS861F Eq.31 p23 for the -Q1) is printed for R in kΩ, f in kHz, C in pF:

  | Field | Printed (kΩ, kHz, pF) | SI factor | Stored |
  |---|---|---|---|
  | `kFC` | 5.8e-8 | 1e-3 · 1e-3 · 1e12 | 0.058 |
  | `kF2` | 8e-10 | 1e-3 · 1e-6 | 8e-19 |
  | `kF` | 1.4e-7 | 1e-3 · 1e-3 | 1.4e-13 |
  | `k0` | −1.5e-4 | 1e-3 | −1.5e-7 |
  | `kC` | 1.7e-6 | 1e-3 · 1e12 | 1700 |
  | `kC2` | −4e-9 | 1e-3 · 1e24 | −4e12 |

  A consumer solves it for f > 0 at the circuit's R and C (`examples/tps40210-current-mode-boost.json`: 261 kΩ, 100 pF → 599.9 kHz,
  the sheet's 600 kHz design). `oscillator_frequency` refuses with `NoFrequencySolution` (no f > 0 solves it), `OutOfCurveRange`
  (no solution inside `validRange`, nor within the printed tolerance of it, see `frequencyAccuracy`) or `AmbiguousFrequencySolution` (several inside it). `validRange` bounds f only: the sheet's
  advice on component values (TPS40210: R 100 kΩ–1 MΩ, accuracy degrades below C = 47 pF) has no field and is not checked.
- `frequencyRange` (an equation's `validRange`) needs **at least one** bound; an absent bound is not printed (LM5121 "up to
  1 MHz" → `{maximum: 1e6}`), never a test condition in its place. A consumer checks the stated bounds only.
  Ruling 216 (2026-12-22): where the sheet prints the equation but **no frequency range at all**, `validRange` is
  `{notPrinted: true}` (a `const true` marker, never beside `minimum` / `maximum`; TPS23730 SLVSE09 p25 R_FRS[kΩ] = 15000 /
  f_SW[kHz] → `inverseR` k = 1.5e10, `validRange {notPrinted: true}`, with the p8 row 223 / 248 / 273 kHz at 60.4 kΩ as
  `frequencyAccuracy`). A consumer computes the frequency and labels the result with a typed "range not printed" note; it never
  invents a bound.
- `electrical.oscillator.frequencyEquation` form `inverseRPlusConstant` `{k, f0, validRange}` (ruling 216): f = k/R + f0, `k`
  Hz·Ω > 0, `f0` Hz signed, for `resistor` parts (also inside a `pinSelection` setting). LM73605-Q1 SNVSB12B p20 Eq. 13
  R_T[kΩ] = 1 / (f_SW[kHz] × 2.675e-5 − 0.0007) → k = 3.738e10, f0 = +26.17e3 (at 115 kΩ f = 351 kHz; Table 8-1 prints 350). A
  simulator refuses when f ≤ 0.
- `electrical.oscillator.outputFrequencyDivider` (1 | 2, 2027-01-02 ruling), optional: oscillator cycles per output cycle as the
  sheet states it. With 2 the frequencies of the block are the printed oscillator frequency and f_SW is half of it (UC3844:
  47 / 52 / 57 kHz printed, output at 26 kHz). Absent = not stated, the frequencies are f_SW. Not allowed on `resistorPair`
  and `variable`. The converter refuses 2 (`Unsupported`) until it is lowered. A sheet that gives an oscillator frequency and
  only hints at the half rate (a 50 % duty-cycle limit) states neither: leave the frequency out.
- `electrical.oscillator.frequencyAccuracy` `{frequency*, conditions*}` (2026-12-12 ruling), optional, only for a part programmed
  by R and / or C (the schema refuses it on `fixed` and `variable`): the electrical-characteristics row that prints f_SW at a
  stated timing component. `frequency` is the row's printed minimum / typical / maximum as a `dimensionWithTolerance` in Hz (an
  unprinted bound is left out); `conditions` is closed and states `timingResistance` (Ω) and / or `timingCapacitance` (F), at
  least one. LM3481 SNVS346I p.5: 406 / 475 / 550 kHz at RFA = 40 kΩ → `{"frequency": {"minimum": 406e3, "nominal": 475e3,
  "maximum": 550e3}, "conditions": {"timingResistance": 40e3}}`.

  A frequency computed from `frequencyEquation` outside its `validRange` is accepted only when its gap to the violated limit is
  **smaller** than the relative tolerance times that limit: (typ − min) / typ below the range, (max − typ) / typ above it. The
  result is then labelled (`CTAS::FrequencyRangeStatus::OutsideRecommendedRange`, from `oscillator_clock` / `lowered_clock`).
  LM3481 at 215 kΩ gives 99.7 kHz against 100 kHz: the gap is 0.34 kHz and the tolerance 14.5 kHz. Without the field, or when the
  sheet does not print the typical value or the bound on that side, it refuses with `OutOfCurveRange`. A component value off a
  `frequencyCurve` has no computed frequency and is never extrapolated. With several solutions (`polynomialRC`) one inside
  `validRange` always comes first; with none inside, one near solution is taken and two are `AmbiguousFrequencySolution`.
- `validate.py` checks that `controlInput.pin` names a pin of the part.

## Controller gaps 1–8 (Alf approved 2026-12-21)

Each field below exists because a real part's sheet prints it and no existing field could hold it.
Pin rules marked (v) are checked by `validate.py` (`gaps1221_problems`), not by the schema.

1. **`electrical.lineUvlo`** (`$defs/pinThreshold`) — the programmable line-UVLO pin of a part that ALSO has an enable pin
   (TPS40170 SLUS970C p5: UVLO 0.878 / 0.900 / 0.919 V, hysteresis current 4.06 / 5.00 / 6.20 µA). The part runs only while both
   are above threshold. A part with one such pin keeps using `electrical.enable`. (v) the pin is a pin of the part; `enable`,
   `lineUvlo`, `disable` and every channel `enable` are on distinct pins.
2. **`electrical.softStart`** — exactly one charge form: `chargeCurrent` (current source, optionally with
   `initialStage {chargeCurrent, untilVoltage}`, TPS40170 52 µA below 0.5 V) or `chargeResistance` + `chargeSourcePin`
   (+ `chargeSourceClamp`), an internal resistor from a pin (TPS40200 105 kΩ from VDD clamped to 8 V; TPS40210 430 kΩ from BP).
   `reference` gains `clampsControlInput`: the SS pin limits COMP to V(SS) + `controlInputOffset` (signed, absent = not printed since 2027-01-02; LM5020
   0.55 V printed as "Softstart to COMP Offset", stored −0.55: the sheet does not print the direction, COMP below SS is the adopted reading); it needs `electrical.controlInput.pin`
   and never states `referenceOffset`. (v) `chargeSourcePin` is a pin of the part and not the SS pin.
3. **`electrical.oscillator.pinSelection {pin, settings: [low, high]}`** with `$defs/oscillatorSetting {logicLevel, threshold,
   fixedFrequency | frequencyCurve | frequencyEquation, frequencyAccuracy}` — the frequency law is chosen by the level a pin is
   tied to (LM5141 SNVSAU0 p13: OSC to VDDA = 2.2 MHz law, to AGND = 440 kHz; thresholds 2.0 V min / 0.8 V max, p6). With it,
   the top-level law fields are absent. (v) the pin is a pin of the part.
   **Fixed-only selection (ruling 216):** with `programming: fixed` and `pinSelection`, every setting is a printed
   `fixedFrequency` and nothing else (no `frequencyEquation`, `frequencyCurve`, `programmingWindow` or `frequencyAccuracy`),
   there is no `programmingPin`, and the top-level `fixedFrequency` is absent (it lives in the settings). LM5140-Q1 SNVSA02A:
   OSC to AGND = 410 / 440 / 470 kHz, OSC to VDDA = 2.06 / 2.2 / 2.34 MHz (p9), thresholds 0.4 V max / 2.4 V min (p7), no
   programming component; example `lm5140-q1-fixed-pin-selected.json`. `variable` with `pinSelection` stays refused.
   A setting may carry **`programmingWindow {minimum, maximum}`** (Ω; at least one bound, an absent bound = not printed): the
   range of the programming resistor inside which it sets the frequency through the setting's `frequencyEquation` /
   `frequencyCurve`; outside it, and with the pin open or grounded, the part runs on the setting's `fixedFrequency`, which is
   therefore required with it (LM5141 SNVSAU0 p13 and Table 1 p14: R_T > 95 kΩ or < 27 kΩ, both typical = internal oscillator,
   for both laws; example `lm5141-pin-strapped-oscillator.json`). (v) `minimum` < `maximum`.
4. **`electrical.disable`** (`$defs/pinThreshold`) — an active-high disable / shutdown pin (TPS40210 SLUS772G p6, p12, p24).
   Same shape as `enable`, opposite action. (v) pin listed and distinct as in 1.
5. **`protections[].senseVoltage {positivePin, negativePin, threshold}`** — an over-current trip printed as a voltage between two
   pins (TPS40200 V_ILIM 65 / 100 / 140 mV VDD→ISNS; TPS40210 120 / 150 / 180 mV ISNS→GND). Only on `ocp` / `scp`, never with
   `threshold` (which is in A). (v) both pins listed and different.
6. **`datasheetInfo.channels[]`** (`$defs/controllerChannel {channel, controlLaw (peakCurrentMode | voltageModePWM),
   gateOutputs, phase, softStart, controlInput, enable}`) — one control loop per channel (LM5140-Q1 SNVSA02A). With `channels`,
   `controlLaw` and `electrical.softStart` / `controlInput` / `enable` are absent. (v) channel numbers are 1..`function.channelCount`
   (or 1..n) each once; each `gateOutputs` pin is the output of exactly one `gateDrive.outputLevels` entry and of one channel;
   every channel pin is a pin of the part.
7. **`quasiResonant.valleyDetectThreshold`** becomes optional on the printed law (UCC28600 SLUS646K prints no level); a consumer
   that needs it refuses (`MissingDatasheetField`).
8. **Two-output schemes** (shape agreed with the Kirchhoff lowering, `twoout_record_needs.md`):
   - **`electrical.gateDrive.outputArrangement`**, a `oneOf` next to `outputLevels`, only with a `peakCurrentMode` or
     `voltageModePWM` part-wide law:
     - `{kind: activeClamp, mainOutput, clampOutput, delay}` — `delay` is `{kind: fixed, mainOffToClampOn, clampOffToMainOn,
       relation}` or `$defs/timingProgramming` with a `relation` (`deadTime` | `overlap`) per configuration (LM5026 p13: TIME to
       AGND = overlap 2.8e-12·R + 2e-9 s; TIME to REF = dead time 2.9e-12·R + 14e-9 s; UCC2897A SLUS829G p13 Eq.1: RDEL to GND
       11.1e-12·R + 15e-9 s, overlap).
     - `{kind: alternating, outputs: [A, B], forcedOffTime}` — push-pull, the first cycle to B, each output at half the clock
       (LM25037 SNVS572E p15). `forcedOffTime` is `{kind: oscillatorOffTime}` (the onOffTimeR law's `offTime`, which then must
       exist), `{kind: fixed, value}` or `timingProgramming` without `relation`.
     - (v) both outputs are pins of the part, each the output of one `outputLevels` entry, and `outputLevels` holds exactly those
       two; every programming pin and far end is listed, a far end is never the programming pin, each far end (ground = absent) once.
   - **`$defs/timingProgramming {kind: programmedByResistor, pin, configurations[{farEndPin, slope, offset, relation}]}`**:
     t = slope·R + offset for the configuration the circuit's resistor reaches.
   - **`electrical.oscillator.programming: resistorPair`** with **`frequencyEquation {form: onOffTimeR, onTime, offTime,
     validRange}`** (`$defs/resistorTimeTerm {pin, slope, offset, outputDelay: added | subtracted}`): t_on and t_off each set by a
     resistor, f = 1/(t_on + t_off), clock maximum duty = t_on/(t_on + t_off). UCC2897A Eq.2–5: t_ON = 36.1e-12·RON − t_DEL,
     t_OFF = 15e-12·ROFF + t_DEL + 170e-9; LM25037 Eq.1–2: 0.162e-9·RT1 and 5.0e-12·RT2. `outputDelay` needs an `activeClamp`
     arrangement. No `programmingPin` (the pins live in the law). (v) the two pins are listed and different.
   - **`voltageModePWM.ramp {kind: rampPin, pin, comparatorOffset, resetResistance}`** — the design's own signal on a RAMP pin is
     compared with V(COMP) − comparatorOffset and discharged through resetResistance each cycle (LM25037 p13: 1-V level shift,
     5 Ω typ; p6 5 / 20 Ω). (v) pin listed.
   - **`dutyCycleClamp {kind: pinRatio, pin, referencePin, fraction}`** on `peakCurrentMode` / `voltageModePWM` — D_max =
     fraction·V(pin)/V(referencePin), capped by `maximumDutyCycle` (LM5026 SNVS363E p14 Eq.4: 0.8·V(DCL)/V(RT)).
     **`lineDutyLimiter {pin, points[{voltage, maximumDutyCycle}]}`** — printed rows only, linear between, refuse above the last
     (LM5026 p6–p7: UVLO 1.3 V → 80 %, 2.92 V → 40 %). (v) pins listed, `pin` ≠ `referencePin`, voltages strictly ascending.
   - **`controlLaw` `cascodeFlyback`** (UCC28610 SLUS888G p6–p7, p20–p27): `cascodeDrive {sourceDrivePin, gateBiasPin,
     driverOnResistance, gateBiasVoltage}`, `peakCurrent {programmingPin, constant (I_pk,max = k/R_CL, Eq.15 k = 1e5 V),
     clVoltage {atMaximumPeak, atMinimumPeak}, absoluteMinimum}`, `feedback {pin, pinVoltage, frequencyModulationEnd,
     minimumPeriod, maximumPeriod, amplitudeModulationSpan, greenModeSpan, greenModeHysteresis}`, `valley {pin, threshold,
     waitTime, turnOnDelay}`. The shape of t_S and V_CL between the printed corners is only drawn (Figure 28): not a field; a
     consumer refuses until ruled. No `slopeCompensation` ramp (DCM). (v) all five pins listed.

Examples: `tps40210-current-mode-boost.json` (disable, resistive soft-start, senseVoltage OCP), `lm5141-pin-strapped-oscillator.json`,
`lm5026-active-clamp-forward.json`, `lm25037-push-pull.json`.

## Configuration pins: resistor-strapped tables (Alf ruling 218, 2026-12-23)

Some parts read one pin at start-up and select a whole configuration from a printed table: tied low, tied high, or one of
several resistors to ground, each row setting several properties at once. TPS62903 SLVSES3A p10 Table 7-1 and TPS629210-Q1
SLVSFS6C p12 Table 8-1 (MODE/S-CONF, 16 rows): switching frequency, light-load mode (with or without AEE), output discharge,
feedback source (external FB divider or internal VSET) and whether the mode may change while running.

- **`electrical.configurationPins[]`** (`$defs/configurationPin`): `{pin*, resistanceTolerance, recommendedResistorTolerance,
  settings* [≥ 2]}`.
  - `resistanceTolerance` (PEAS `dimensionWithTolerance`, signed fractions of the table value): the printed decode window
    (TPS62903 p5 R_SET −4 / +4 % → `{minimum: -0.04, maximum: 0.04}`). Absent = not printed (SLVSFS6C prints none).
  - `recommendedResistorTolerance` (fraction): what the sheet asks of the strap resistor (Table 7-1 note 1, E96 1 % → 0.01).
- **`$defs/configurationSetting`**: ONE printed row: `strap*` and only what the row prints (`minProperties: 2`); an absent
  property is not set by this pin.
  - `switchingFrequency` (dWT, Hz): 2.5 → `{nominal: 2.5e6}`; TPS629210-Q1 "up to 2.5" (note 2) → `{maximum: 2.5e6}`. It is the
    f_SW of `outputOverInputAtSwitchingFrequency` while the row is selected.
  - `lightLoad` (`$defs/lightLoadOperatingMode`): Forced PWM = `forcedPwm`, Auto PFM/PWM (with or without AEE) = `autoLightLoad`.
  - `onTimeLaw` (`$defs/onTimeLaw`): replaces `controlLaw.onTimeLaw` while the row is selected (the AEE rows:
    `inputOverHeadroom` k = 100 ns). **Rule:** a part with any row stating `onTimeLaw` must state `controlLaw.onTimeLaw`.
  - `outputDischarge` (boolean), `feedbackSource` `externalDivider` | `internalDivider` (VSET: an internal divider chosen by a
    resistor on another pin), `modeChangeWhileRunning` (boolean; Table 7-1 "Dynamic mode change: active" = the level rows).
  - Further row attributes (sense voltage, dithering, input mode, boot V_OUT, …) are added per part as parts are ingested.
- **`$defs/configurationStrap`**, a closed `oneOf` on `kind`: `{kind: tiedLow, threshold}` (highest pin voltage read low, V;
  TPS629210-Q1 p6 V_IL,MODE 0.15 V max), `{kind: tiedHigh, threshold}` (lowest pin voltage read high; V_IH,MODE 1.0 V min on
  both parts — for TPS629210-Q1 the characterised p6 value, not the table's "HIGH (> 1.8 V)"), `{kind: resistorToGround,
  resistance*}` (the table value in `nominal`; `minimum` / `maximum` only when the sheet prints the row as a range, e.g. LMG1208
  RMODE 3.6 / 4.02 / 4.4 kΩ), `{kind: open}` (only for a part that lists a floating pin as a setting; TPS62903 p9 "must not be
  left floating" lists none).
- **Matching** (the consumer, from the circuit): the pin's net on the analog ground = `tiedLow`; on a supply at or above the
  `tiedHigh` threshold = `tiedHigh`; exactly one resistor to the analog ground = `resistorToGround` with that resistor's
  **nominal** value; no connection = `open`. A resistor matches a setting when it lies inside the row's printed
  `[minimum, maximum]`, else inside `nominal × (1 + resistanceTolerance.minimum) … nominal × (1 + resistanceTolerance.maximum)`,
  else only at the exact nominal. Exactly one row must match.
- **CTAS converter** (`CtasContext::configurationStraps`, keyed by pin name): `selected_configuration_setting` returns the one
  matching row, else throws `MissingCircuitValue` (no strap for the pin), `StrapNotListed` (nothing matches: an open TPS62903
  pin, 30 kΩ between the 26.1k and 32.4k windows) or `AmbiguousStrap` (several match). A selected `feedbackSource:
  internalDivider` (VSET) row is `Unsupported` until a design needs it. The row's `switchingFrequency` feeds the
  `outputOverInputAtSwitchingFrequency` law (a `{maximum}`-only frequency is never an operating frequency:
  `MissingDatasheetField`), its `onTimeLaw` replaces the part's, and its `lightLoad` must agree with `context.lightLoadMode`
  when both are given (`InvalidCircuitValue`). `outputDischarge` acts only while disabled and is not lowered.
- (v) `validate.py` (`config_problems`): the pin is a pin of the part and not also `modePin.pin` / `oscillator.pinSelection.pin`
  or listed twice; at most one `tiedLow`, one `tiedHigh` and one `open` row; resistor decode windows do not overlap (an exact
  duplicate nominal counts); a printed range has minimum < maximum; a row's `onTimeLaw` pins are pins of the part.

Example: `tps62903-smartconfig.json` (all 16 rows of Table 7-1; the design straps 13.7 kΩ = row 6, 1 MHz forced PWM).

## Bands and typed slots for printed limits (2026-12-31)

A datasheet row prints up to three figures (Min, Typ, Max). Until 2026-12-31 most controller slots held one bare number,
so the other printed figures were lost and nothing said which column the stored number came from. This change affects
that in two ways. All values are SI.

### 1. Slots that now take a band (33)

Each slot below accepts **either** the older bare number **or** a PEAS `dimensionWithTolerance`
(`$defs/numberOrBand`, `nonNegativeNumberOrBand`, `fractionNumberOrBand`). In the band the Typ column is `nominal`, the
Min and Max columns are `minimum` and `maximum`; a value printed only in the Max column is `{"maximum": x}` alone, never
a nominal. A bare number stays valid and does not say which column it came from; a record written from a sheet states
the band. The schema does not compare the three figures with each other: a row is stored as printed.

| Block | Slots | Unit | Example from a sheet |
| --- | --- | --- | --- |
| `electrical` | `quiescentCurrent`, `startupCurrent` | A | FPF1038 (fpf1038-d p5) I_Q 5.5 / 8.0 µA: `{"nominal": 5.5e-6, "maximum": 8e-6}`; KA3844B (ka3844b-d p5) start-up current 0.45 / 1 mA |
| `electrical` | `maxDutyCycle` | fraction 0..1 | KA3844B (ka3844b-d p5) D(MAX) 47 / 48 / 50 %: `{"minimum": 0.47, "nominal": 0.48, "maximum": 0.5}` |
| `electrical` | `minOnTime`, `minOffTime` | s | FAN2106 (fan2106-d p6) minimum on-time 50 / 65 ns: `{"nominal": 5e-8, "maximum": 6.5e-8}` |
| `electrical.uvlo[]` | `startThreshold`, `stopThreshold`, `hysteresisVoltage` | V | KA3844B (p4) start 14.5 / 16.0 / 17.5 V, stop 8.5 / 10.0 / 11.5 V; FAN2106 rising V_CC 4.1 / 4.3 / 4.5 V |
| `protections[]` | `threshold`, `hysteresis`, `restartDelay`, `responseTime` | V or A or °C (by `kind`), s | FAN2106 current limit 6 / 8 / 10 A |
| `electrical.errorAmplifier` | `transconductance`, `openLoopGain`, `gainBandwidth`, `outputSourceCurrent`, `outputSinkCurrent` | S, dB, Hz, A, A | FAN2106 gain-bandwidth 12 / 15 MHz (Min / Typ): `{"minimum": 12e6, "nominal": 15e6}`; sourcing 1.5 / 2.2 mA |
| `electrical.currentMode` | `maxThresholdVoltage` | V, signed | KA3844B (ka3844b-d p4) maximum input signal 0.9 / 1 / 1.1 V |
| `electrical.burstMode` | `entryThreshold`, `exitThreshold` | V | FSQ0365 (fsq0365-d p6) V_BURL 0.25 / 0.35 / 0.45 V = `entryThreshold` (switching stops), V_BURH 0.45 / 0.55 / 0.65 V = `exitThreshold` (switching resumes), whichever of the two the sheet calls "entering burst mode" |
| `function.regulationSensing` | `primarySide`, `secondarySide` | – | side of the barrier on which an isolated converter senses the output it regulates, when the maker states it; FSEZ1317 (fsez1317-d p1) "Primary-Side-Regulation PWM" = `primarySide` |
| `electrical.lightLoadMode` | `none`, `skipCycle`, `burstMode`, `frequencyFoldback`, `pulseFrequencyModulation` | – | the name the sheet gives its light-load mode; FAN53611 (fan53611-d p1) "Low Ripple Light-Load PFM Mode" = `pulseFrequencyModulation` |
| `electrical.gateDrive` | `sourceCurrentPeak`, `sinkCurrentPeak`, `riseTime`, `fallTime`, `propagationDelay`, `propagationDelayMatching`, `minPulseWidth`, `inputThresholdHigh`, `inputThresholdLow` | A, A, s, s, s, s, s, V, V | FAN8811 (fan8811-d p6) delay matching 2 / 10 ns: `{"nominal": 2e-9, "maximum": 1e-8}` |
| `electrical.linearRegulator` | `shutdownCurrent`, `psrr`, `outputNoise` | A, dB, V rms | NCV8152 (ncv8152-d p4) shutdown current 0.1 / 1 µA |
| `electrical.hotSwap` | `currentLimit` | A | the limit of a part that fixes it; the load switches read on 2026-12-31 all set it with a resistor (see `currentLimitRange`), so no sheet example yet |

`linearRegulator.outputVoltage` stays one signed number (the factory-set value); its printed limits go to
`outputVoltageLimits[]` below.

### 2. New typed slots

Conditions are typed fields, never text. `$defs/regulatorTestConditions` carries the test conditions of one regulator
row, each a `dimensionWithTolerance`: `inputVoltage` (V), `inputOutputDifferential` (V), `outputCurrent` (A),
`junctionTemperature` (°C), `ambientTemperature` (°C). A swept range is `minimum` / `maximum` (8 V ≤ V_I ≤ 20 V), one
fixed value is `nominal` (T_J = 25 °C). Only what the row prints is stated.

**Regulation and accuracy rows** (arrays, one entry per printed condition row):

- **`$defs/lineRegulationPoint`** — exactly one of `outputVoltageChange` (V), `relativeOutputVoltageChange` (fraction of
  V_OUT), `outputVoltageChangePerVolt` (V/V), `relativeOutputVoltageChangePerVolt` (1/V), plus `conditions`.
  KA78L05A (ka78l05ai-d p4): "7 V ≤ V_I ≤ 20 V, 8 / 150 mV" is
  `{"outputVoltageChange": {"nominal": 0.008, "maximum": 0.15}, "conditions": {"inputVoltage": {"minimum": 7, "maximum": 20}, "junctionTemperature": {"nominal": 25}}}`.
  LM337 (lm337-d p2): "0.01 / 0.04 %/V" is `{"relativeOutputVoltageChangePerVolt": {"nominal": 1e-4, "maximum": 4e-4}, …}`.
- **`$defs/loadRegulationPoint`** — exactly one of `outputVoltageChange` (V), `relativeOutputVoltageChange` (fraction),
  `outputVoltageChangePerAmpere` (V/A), `relativeOutputVoltageChangePerAmpere` (1/A), plus `conditions`.
  NCV8152 (p4): "I_OUT = 1 mA to 150 mA, 15 / 50 mV".
- **`$defs/voltageLimitPoint`** — exactly one of `voltage` (V, the absolute limits), `deviation` (V from the set value),
  `relativeDeviation` (fraction of the set value), plus `conditions`. A 25 °C row and a full-temperature row are two
  entries. NCV8152 (p4): "V_OUT > 2 V: −2.8 / +2.8 %" is `{"relativeDeviation": {"minimum": -0.028, "maximum": 0.028}, …}`;
  NCP151 (ncp151-d p3): "V_OUT(NOM) ≤ 2 V: −40 / +40 mV" is `{"deviation": {"minimum": -0.04, "maximum": 0.04}, …}`.

| Slot | What it stores | Unit | Example from a sheet |
| --- | --- | --- | --- |
| `electrical.powerInputVoltage` (dWT) | operating range of the POWER input (VIN / PVIN) on a part whose control circuit has its own supply pin; `supplyVoltage` stays the control supply (VCC). Absent on a part with one input pin | V | FAN2106 (fan2106-d p5): V_IN 3 to 24 V beside V_CC 4.5 / 5.0 / 5.5 V |
| `electrical.powerInputVoltageAbsoluteMax` | absolute maximum of that pin | V | FAN2106: V_IN to PGND 28 V (V_CC: 6 V, in `supplyVoltageAbsoluteMax`) |
| `electrical.maxOnTime` (dWT) | longest on-time the part allows | s | FSQ0365 (fsq0365-d p7) t_ON.MAX1 10.5 / 12.0 / 13.5 µs; FSQ321 t_ON.MAX2 6.35 / 7.06 / 7.77 µs |
| `electrical.maxOnTimeProgrammingResistance` | resistor value at which a resistor-programmed `maxOnTime` row is printed | Ω | FAN6961: R_MOT = 24 kΩ |
| `electrical.referenceOutput` | a reference the part puts OUT on a pin for the circuit to use: `voltage`* (dWT), `voltageLimits[]`, `lineRegulation[]`, `loadRegulation[]`, `maximumCurrent` (dWT), `shortCircuitCurrent` (dWT, magnitude). **Not** `referenceVoltage`, which is the internal reference the feedback is compared with | V, A | KA3844B (ka3844b-d p4): V_REF 4.90 / 5.00 / 5.10 V, line 6 / 20 mV for 12 V ≤ V_CC ≤ 25 V, load 6 / 25 mV for 1 to 20 mA, short circuit 100 / 180 mA. On the same part `referenceVoltage` is 2.5 V |
| `electrical.referenceVoltageLimits[]` (`voltageLimitPoint`) | limits of `referenceVoltage` per condition row, when the sheet prints more than one; `referenceVoltage` keeps the headline band | V | LM337 (lm337-d p2): −1.287 / −1.250 / −1.213 V at 25 °C, −1.30 / −1.25 / −1.20 V over temperature |
| `linearRegulator.lineRegulation[]`, `loadRegulation[]` | the rows described above | see above | KA78L05A, LM337, NCV8152 |
| `linearRegulator.outputVoltageLimits[]` (`voltageLimitPoint`) | printed limits of the output of a fixed part; `outputVoltage` keeps the set value | V or fraction | KA78L05A (p4): 4.8 / 5.0 / 5.2 V at T_J = 25 °C |
| `linearRegulator.relativeOutputNoise` (dWT) | noise printed per volt of output, over `outputNoiseBand` | V rms per V | 78L-type sheets: 40 µV/V_O = `4e-5` |
| `linearRegulator.minimumLoadCurrent` (dWT) | smallest load at which the part regulates | A | LM337 (p2): 1.5 / 6.0 mA for \|V_I − V_O\| ≤ 10 V |
| `linearRegulator.adjustPinCurrent` (dWT) | current of the adjustment pin, as a magnitude | A | LM337 (p2): 65 / 100 µA |
| `linearRegulator.inputOutputDifferentialAbsoluteMax` | absolute-maximum input-to-output difference, as a magnitude, on a sheet that rates the difference and not the input | V | LM337 (p2): 40 V |
| `linearRegulator.outputs[]` (`$defs/linearRegulatorOutput`, at least 2) | the outputs of a part with more than one regulator: `output`* (integer, 1-based) and the per-output fields of the one-output block (`outputType`, `outputVoltage`, `adjustableRange`, `maxOutputCurrent`, `currentLimit` (dWT, A; the `ocp` entry then states no threshold (v)), `dropoutVoltage` + test current, `psrr` + frequency, `outputNoise` + band, `lineRegulation`, `loadRegulation`, `outputVoltageLimits`). Used INSTEAD of those fields of the block (the schema refuses both); what the outputs share stays where it is | per field | NCV8152MX180150TCG (ncv8152-d p16): 1.8 V and 1.5 V, 150 mA each; NCP151 |
| `gateDrive.propagationDelayTurnOn`, `propagationDelayTurnOff` (dWT) | the two edges, on a sheet that prints them apart. Never next to `propagationDelay` (refused) | s | FAN8811 (fan8811-d p5): 30 / 45 ns on, 28 / 43 ns off; FAN3278 (fan3278-d p6): 45 / 70 ns on, 35 / 60 ns off |
| `gateDrive.highSideOffsetVoltage` (dWT) | operating range of the floating return (HS / VS / SW pin) against ground; the minimum may be negative | V | FAN8811 (p4): −1 to 80 V; NCP51530 (ncp51530-d p6): −1 to 700 V |
| `gateDrive.highSideOffsetVoltageAbsoluteMax`, `highSideSupplyVoltageAbsoluteMax` | absolute maximum of the floating return, and of the floating supply pin (HB / VB), against ground | V | FAN8811 (p4): 100 V and 100 V |
| `gateDrive.switchNodeSlewRateMax` | highest slew rate of the floating return the part is specified for | V/s | FAN8811, NCP51530 (p1): 50 V/ns = `5e10` |
| `gateDrive.channelConfiguration` value `isolatedSingle` | one driver channel behind an isolation barrier, usable on either side of a bridge. It is not a claim about where the driver sits in a circuit. The other values are unchanged: `singleLow` (one low-side channel, output referenced to power ground), `singleHigh` (one high-side channel, output referenced to a floating return that follows the switch node), `dualLow`, `dualHigh` (two such channels), `halfBridge` (one high-side and one low-side channel for one bridge leg). There is no value for two isolated channels | enum | NCD57001F (ncd57001f-d p1): "high-current single channel IGBT driver with internal galvanic isolation"; NCV57001 (ncv57001-d p1): the same sentence |
| `hotSwap.onResistancePoints[]` (`$defs/onResistancePoint`, which gains `inputVoltage` V and `ambientTemperature` °C) | printed on-resistance of the integrated switch, one row per printed condition. Never next to `hotSwap.onResistance` (the older single number; refused together) | Ω | FPF1038 (fpf1038-d p5): 20 / 24 mΩ at V_IN = 5.5 V, I_OUT = 1 A; 21 / 25 mΩ at 4.5 V, 25 °C. FPF2165 (fpf2165-d p4): 120 / 160 mΩ at 3.3 V, 200 mA, 25 °C |
| `hotSwap.continuousCurrent` | rated maximum continuous current through the switch | A | FPF1038 (p4): 3.5 A |
| `hotSwap.currentLimitRange` (dWT) | range over which the circuit can set the limit; `currentLimit` is the limit of a part that fixes it | A | FPF2165 (p1): 0.15 to 1.5 A |
| `integratedPowerStage.ratings`, `integratedPowerStage.switches[].ratings` (`$defs/integratedFetRatings`) | printed ratings of an integrated FET that has no SAS record: `drainSourceBreakdownVoltage` (dWT, V), `drainCurrents[]` `{kind*: continuous / pulsed, current*, caseTemperature}`. Ratings only: capacitances, charges and switching times stay in SAS | V, A, °C | FSQ321 (fsq0365-d p6): BV_DSS 650 V minimum; FSL336LR (fsl336lr-d p4): 650 V, I_DM 12 A |
| `thermal.byPackage[]` | thermal resistances per package and board, for a sheet printing more than one set: `package`* (CTAS `packageType`), `boardLayers` (`1s` / `2s` / `1s2p` / `2s2p`), `testMethod` (`stillAir` / `coldPlate`), `thermalVias` (boolean), `copperArea` (m²), and at least one of `junctionToAmbient`, `junctionToCase`, `junctionToBoard`, `junctionToLead`, `junctionToTopCharacterization`, `junctionToBoardCharacterization` (dWT). A figure from a column headed "Value" or "Ratings" is `nominal` | K/W | FPF1038 (p4): 85 K/W and 110 K/W (cold plate) on a 2S2P board; KA78L05A: 225 K/W in SOT-89, 160 K/W in 8-SOIC; NCV8152 (p3): XDFN6 170 K/W |
| `supervisor.kind` | `voltageMonitor` / `watchdog` / `sequencer` / `resetTimer` | enum | FT7522 (ft7522-d): `resetTimer` |
| `supervisor.resetTimer` `{inputHoldTime, resetPulseWidth}` (dWT; only with `kind: resetTimer`) | how long the input must be held before reset is asserted, and the width of the reset pulse. Not `resetDelay`, which counts from the recovery of a supply | s | FT7522 (p5): 6.0 / 7.5 / 9.0 s and 320 / 400 / 480 ms |
| `supervisor.thresholdHysteresis` (dWT) | hysteresis of `threshold` | V | KA75330: 30 / 50 / 100 mV |
| `protections[].relativeThreshold` `{fraction* (dWT), of*: outputVoltage / referenceVoltage}` | a trip level printed as a percentage of one of the part's own voltages. Used INSTEAD of `threshold` (volts) and `senseVoltage` (refused together) | fraction | FAN2106 (p6): over-voltage 110 / 115 / 120 % of V_OUT is `{"fraction": {"minimum": 1.1, "nominal": 1.15, "maximum": 1.2}, "of": "outputVoltage"}`; under-voltage 68 / 73 / 78 % |
| `function.modulation` value `controlledOnTime` | the boundary-mode law of power-factor controllers whose sheets call it controlled on-time: the error voltage sets an on-time that is constant over a line half-cycle. `constantOnTime` stays the ripple-comparator law of DC-DC regulators | enum | FAN6961 (fan6961-d p2), SG6961, FL6961 |

Examples: `fan2106-buck-two-input-rails.json` (two input rails, bands, thresholds as a fraction of V_OUT),
`ncv8152-dual-output-ldo.json` (`linearRegulator.outputs[]`, regulation rows, `thermal.byPackage`),
`fpf1038-load-switch.json` (`hotSwap.onResistancePoints[]`, `continuousCurrent`, two thermal rows on one board).

## Two stages in one chip: `datasheetInfo.stages[]` (2027-01-01)

A combination controller runs a PFC stage and the DC/DC stage behind it, and its sheet prints soft start, current limit,
on-time, gate clamp and protections separately for each. Such a part states **`stages[]`** (`$defs/converterStage
{stage*, function*, electrical, protections}`): exactly two entries, one `pfc` and one `dcDc`, each with the same blocks a
single-stage controller has. Example: `fan6920mr-pfc-and-quasi-resonant-flyback.json`.

- **Shared facts stay at part level:** supply voltage and currents, `biasRegulator`, `highVoltageStartup` (the schema refuses
  these inside a stage), pins, thermal data, and protections of the whole chip (supply over-voltage, over-temperature, line brown-out).
- **One home per fact** (v): an `electrical` block is either at part level or in a stage. The exception is `enable`: the
  part-level one runs the chip, a stage's own runs that stage (UCC28500: chip 1.9 V, second stage on at 6.75 V, both on OVP/ENBL). `uvlo` of the shared supply is at part
  level, with the second supply level that stops the switching before the turn-off threshold (FAN6920MR V_DD-PWM-OFF 7 V,
  turn-off 5 V) in its `switchingStopThreshold`.
- **Part-level `function`** describes the chip: its `category` is the category of one of the stages (v), and its
  `intendedTopologies` cover both (v). The `pfc` stage is a `pfcController`, the `dcDc` stage is not (schema).
- `controlLaw` and `channels` are absent next to `stages` (schema). `channels` are loops of one kind side by side; `stages` are two
  different converters in series.
- Each stage's gate outputs are its own pins, and every pin rule applies inside a stage (v).
- `ctas_to_cias` refuses such a part: `Unsupported` on `manufacturerInfo.datasheetInfo.stages`.

(v) = checked by `validate.py` (`stage_problems`).

## Which capability sub-object belongs to which category

| Sub-object (`electrical.*`) | Populated for | Carries (headline) |
| --- | --- | --- |
| `output` | converters, except the classes with their own output fields (linearRegulator, chargePump, pmic, motorDriver, voltageReference, shuntRegulator, batteryCharger) | `voltage` (dWT, the lowest and highest settable output; a fixed-output part states `fixedOutput`), `maximumCurrent` (A; only beside `integratedPowerStage`: with external switches it depends on the design) |
| `batteryCharger` | batteryCharger | `cells` `{minimum, maximum}` in series, `chemistry[]`, `chargeVoltage` (dWT, whole string), `maximumChargeCurrent` (A) |
| `supervisor` | supervisor | `threshold` (dWT, V falling), `resetDelay` (dWT, s), `monitoredSupplies`, `outputType[]` (activeLowOpenDrain / activeLowPushPull / activeHighPushPull); since 2026-12-31: `kind` (voltageMonitor / watchdog / sequencer / resetTimer), `resetTimer` `{inputHoldTime, resetPulseWidth}`, `thresholdHysteresis` (dWT, V) |
| `controlInput` | every clocked PWM part (PCM, VM, QR, PFC, four-switch) | `{pin*, offset, gain, polarity}`: the comparator sees gain × (V(pin) − offset), or gain × (offset − V(pin)) with `polarity` `inverse` (refused by `ctas_to_cias`); absent value = not printed (refused by a simulator) |
| `currentMode` | peak/avg current-mode PWM, PFC | `maxThresholdVoltage` (CS comparator clamp, **signed** — positive for source/series sensing, UC384x 1.0 V; negative for return-path sensing, UCC2806x / ICE3PCS01G −0.2 V); or, on a sheet that prints the limit at more than one slope of the sensed voltage, `maxThresholdPoints[]` `{voltage*, slewRate*}` (V, V/s; at least 2, distinct slopes; never beside the single value; refused by `ctas_to_cias`) |
| `errorAmplifier` | all switchers | `type`, `transconductance`/`openLoopGain`, `gainBandwidth`, `secondInstance` (PFC 2nd loop), `outputLevels` {high?, low?} (printed COMP swing / clamp, each `{referencePin, level}`), `disable` `{pin, aboveVoltage}` (the pin level that switches the amplifier off) |
| `gateDrive` | drivers + switchers with on-die output | source/sink peak (`sinkCurrentPoints[]` `{current*, outputVoltage*}` instead of `sinkCurrentPeak` on a sheet that prints the sink current at more than one output voltage), `driveVoltage`, `negativeBiasMin`, prop-delay + matching, `deadTimes[]`, Miller clamp; since 2026-12-31: `propagationDelayTurnOn` / `TurnOff`, `highSideOffsetVoltage` (dWT, V) with `highSideOffsetVoltageAbsoluteMax` and `highSideSupplyVoltageAbsoluteMax`, `switchNodeSlewRateMax` (V/s), `channelConfiguration` value `isolatedSingle` (one isolated channel; beside `singleLow` / `singleHigh` / `dualLow` / `dualHigh` / `halfBridge`) |
| `uvlo[]` | nearly universal | per-rail `startThreshold` / `stopThreshold` / `hysteresisVoltage` (at most two of the three), `side` (array: input + output + floating), `refreshThreshold` (floating only), `switchingStopThreshold` (falling level at which the part stops switching but stays on, above `stopThreshold`; refused by `ctas_to_cias`) |
| `isolation` | isolated gate drivers / opto feedback | the shared **PEAS `isolationRating`** (`https://psma.com/peas/utils.json#/$defs/isolationRating`; CTAS `#/$defs/isolationRating` is a pure `$ref` alias, hoisted 2026-10 with the same key names): `isolationType` (PEAS `isolationClass`: functional / basic / supplementary / double / reinforced — the old `none` is gone, a non-isolated part omits the block), `withstandVoltageRms` (+ `withstandVoltageDuration`), `workingVoltage` (V_IORM pk), `workingVoltageRms` (V_IOWM), `transientVoltage`, `impulseVoltage`, `surgeVoltage`, `cmti`, `barrierCapacitance`, `barrierResistance`, `creepage`, `clearance`, `distanceThroughInsulation`, `comparativeTrackingIndex`, `materialGroup`, `pollutionDegree`, `ratedInsulationVoltage[]`. AAS digital isolators, current sensors and isolated amplifiers / ADCs carry the same block at the same path |
| `senseAmplifier` | current-sense / isolated amps / iso-modulators | `gain`/`gainOptions`, `cmrr`, `commonModeRange`, `outputFormat` (analog vs bitstream) |
| `shuntReference` | TL431-class shunt regulators | cathode-current window, `dynamicImpedance` (PEAS `dimensionWithTolerance`, ohm, as printed: typical in `nominal`, a bound in `maximum`; a bare number since 2026-12-05 is refused), `adjustableRange` |
| `voltageReference` | series/shunt references | `tempco`, `outputNoise`, `longTermDrift`, line/load regulation |
| `linearRegulator` | series linear (LDO) regulators | `outputType` (fixed/adjustable/pinSelectable), `outputVoltage`/`adjustableRange` (V, **signed**: negative for a negative regulator), `maxOutputCurrent`, `dropoutVoltage` (magnitude, + test current), `shutdownCurrent`, `psrr` (+ frequency), `outputNoise` (+ band); since 2026-12-31: `lineRegulation[]`, `loadRegulation[]`, `outputVoltageLimits[]`, `relativeOutputNoise`, `minimumLoadCurrent`, `adjustPinCurrent`, `inputOutputDifferentialAbsoluteMax`, and `outputs[]` for a part with more than one regulator |
| `hotSwap` | hot-swap / eFuse / load switch | `currentLimit`, `circuitBreakerThreshold`, `powerLimit` (SOA), `faultResponse`; since 2026-12-31: `onResistancePoints[]` (rows with input voltage, temperature and load current; never next to `onResistance`), `continuousCurrent` (A), `currentLimitRange` (dWT, A) |
| `syncRectifier` | SR controllers | negative `turnOnThreshold`, `turnOffThreshold` (both PEAS `dimensionWithTolerance`, V; `turnOffThreshold` was a bare number before 2026-12-05), `rearmThreshold` (V), `minimumOnTime`, `minimumOffTime`, `maximumOffBlankingTime`, `turnOnDelay`, `turnOffDelay` (all `dimensionWithTolerance`, s; UCC24612 t_ON(min), t_OFF_ABSMIN, t_OFF_MAX, t_dVGON, t_dVGOFF), `proportionalGateDrive`, `ccmCycleLimit` |
| `burstMode` | LLC / flyback light-load | entry/exit thresholds, `standbyPower` |
| `pfc` | PFC controllers | `multiplierInput`, `lineFeedforward`, `frequencyFoldbackFloor`, `valleySwitching` |
| `loadLine` | multiphase VR | droop `slope`, `dcrSenseSupported` |
| `synchronization` | parallelable / interleaved | `role` (master/slave), `frequencyMultiplier`, `phaseShift` (degrees: delay of the chip's sync output, pin function `syncOut`, relative to its own switching cycle), `clockFrequency` (PEAS `dimensionWithTolerance`, Hz: the external clock range printed at the sync pin, FAN53602 1.3 / 1.5 / 1.7 MHz; never with role `masterOnly` / `none`) |
| `integratedPowerStage` | GaN/Si power-stage ICs, controllers with an internal FET | `semiconductorRef` → a SAS device (CTAS owns the driver/protection half; FET physics live in SAS), or, when no SAS record exists for a FET that lives only inside the controller, `onResistancePoints[]` (`{onResistance*` PEAS `dimensionWithTolerance` ohm, typical in `nominal` / bound in `maximum`, `junctionTemperature` °C, `gateDriveVoltage` V, `drainCurrent` A`}`, one row per printed condition; TPS92515: 290 mΩ typ / 500 mΩ max at V_BOOT 5 V, 25 °C, 200 mA). In this single-FET top-level form the two are mutually exclusive; `switchCount`. A converter IC or power stage lists each switch with its pins, role, current limits and (ruling 216) optional `semiconductorRef` / `semiconductorDie` beside its `onResistancePoints` in `switches[]` (ABT #3541, see the behavioural section) |
| `ledDriver` | `ledDriver` only (2026-12-05; the schema refuses it on any other category) | `regulatedQuantity` (`outputCurrent`), `dimmingMethods[]` (unique: `analog` / `pwm` / `shuntFet` / `none`), `currentSenseThreshold` (PEAS `dimensionWithTolerance`, V, at the full-scale setting), `analogDimmingGain` (V/V), `analogDimmingRange` (`dimensionWithTolerance`, V). The switching law stays in `function.modulation` / `intendedTopologies` / `electrical.oscillator` (TPS92515: `constantOffTime`, `buckConverter`) |
| `hotSwap` (addition) | `highSideSwitch` | `currentSenseRatio` (PEAS `dimensionWithTolerance`, dimensionless k_ILIS = I_LOAD / I_SENSE of a current-output sense pin; a voltage-output monitor stays `currentMonitorGain`, V/A). The block's other fields serve `highSideSwitch` and `powerMux` unchanged (`currentLimit`, `onResistance`, `reverseBlocking`, `faultResponse`) |
| `chargePump` | `chargePump` only (refused on any other category) | `conversionRatios[]` (signed V_OUT/V_IN, unique, non-zero: -1 inverter, 2 doubler, 0.5 step-down; several for multi-mode pumps), `regulation` (`unregulated` / `regulated`), `outputVoltage` (V, fixed regulated parts), `adjustableRange` (`dimensionWithTolerance`, V), `maxOutputCurrent` (A), `outputResistance` (`dimensionWithTolerance`, ohm, unregulated pumps), `flyingCapacitorCount`. Input rail = `supplyVoltage`; pump clock = `switchingFrequencyMin/Max`; `intendedTopologies` stays absent |
| `idealDiode` | `idealDiodeController` only | `forwardRegulationVoltage`, `reverseTurnOffThreshold` (negative), `reverseTurnOffDelay` (all `dimensionWithTolerance`, V / V / s). The pass FET is `gateDrive` (external) or `integratedPowerStage` (on-die) |
| `rails[]` | `pmic` only | one row per output rail: `regulator*` (`switching` / `linear` / `chargePump` / `loadSwitch`), `topology` (PEAS topology, switching rails only — the schema refuses it on any other rail), `outputVoltage` (`dimensionWithTolerance`, V), `maxOutputCurrent` (A) |
| `motorDriver` | `motorDriver` only | `motorTypes[]` (`brushedDc` / `stepper` / `bldc` / `solenoid`), `outputStage` (`halfBridge` / `hBridge` / `threePhaseBridge` / `lowSide`), `outputStageCount`, `maxOutputCurrent`, `peakOutputCurrent` (A, per stage). On-die FETs: `integratedPowerStage`; pre-driver: `gateDrive` |
| `wirelessPower` | `wirelessPowerController` only | `role` (`transmitter` / `receiver` / `transceiver`), `standards[]` (`qi` / `airFuel` / `proprietary`), `maxPower` (W). The coil is a MAS magnetic |
| `poePd` | `poePdController` only (refused on any other category) | `poeTypes[]` (CTAS `poeType`: `type1` 802.3af / at Type 1, `type2` 802.3at, `type3` / `type4` 802.3bt; unique), `maxPowerClass` (0..8), `maxPower` (W at the PD input), `dcDcController` (on-die DC/DC controller or interface only), `detectionSignature` (`externalResistor` / `internal`), `classProgramming` (`externalResistor` / `fixed`), `currentLimit` and `inrushCurrentLimit` (PEAS `dimensionWithTolerance`, A, as printed). Pass-FET R_DS(on): `integratedPowerStage.onResistancePoints`; PoE-input UVLO: `uvlo[]`; an on-die DC/DC controller uses the shared PWM fields |
| `poePse` | `poePseController` only | `poeTypes[]`, `maxPowerClass` (0..8, per port), `maxPowerPerPort` (W), `pairSets[]` (`twoPairAlternativeA` / `twoPairAlternativeB` / `fourPair`), `disconnectMethod` (`dcDisconnect` / `acDisconnect`), `passFet` (`integrated` / `external`). Ports = `function.channelCount`; I2C host = `digitalInterface` |
| `usbChargePort` | `usbChargePortController` only | `chargingSchemes[]` (`bc12Dcp`, `ydt1591Shorted`, `dividerDp2V0Dm2V7`, `dividerDp2V7Dm2V0`, `dividerDp2V7Dm2V7`, `dividerDp1V2Dm1V2`; unique), `autoDetect`. Ports = `function.channelCount`; an integrated VBUS switch is `hotSwap` (`currentLimit`, `onResistance`) |

## Modelling rules worth knowing

- **UVLO is not a protection row.** It is an operating boundary carried by `electrical.uvlo[]` (start/stop/side), never as `protections[].kind = "uvlo"` — so it is never double-modelled. `uvlo` is an array because isolated drivers and integrated-half-bridge LLC parts have more than one domain.
- **Switching frequency is a min/max pair** (`switchingFrequencyMin`/`Max`), not a scalar. Fixed-frequency parts set `min == max`; LLC sets the regulation band (max = soft-start sweep top).
- **The oscillator relation belongs to the part, the frequency to the design.** `electrical.oscillator.programming` says how f_SW is set (`fixed` / `resistor` / `capacitor` / `resistorCapacitor` / `variable`). A `fixed` part states `fixedFrequency` (a `dimensionWithTolerance`); an R/C-programmed part records the datasheet's own f_SW-vs-R_T (or C_T) table as a PEAS `curve` in `frequencyCurve` (never a fitted constant) plus the `programmingPin`, and a consumer reads f_SW at the circuit's actual R_T, throwing outside the curve; a `variable` part (quasi-resonant, constant on-time) carries neither. The schema enforces these pairings. Where the sheet prints only an EQUATION (TPS40200: f = 1/(0.105·R·C)), it goes in `frequencyEquation`, a closed set of forms with constants as printed (SI) and the sheet's `validRange` (Hz): `inverseRC` f = 1/(k·R·C) and `polynomialRC` 1/R = kFC·f·C + kF2·f² + kF·f + k0 + kC·C + kC2·C² (solved for f) for `resistorCapacitor`, `inverseR` f = k/R, `powerR` f = k·R^(−n), `reciprocalLinearR` f = 1/(a·R + b), `inverseROffset` f = k/(R + r0), `inverseRPlusConstant` f = k/R + f0 and `inverseAffineR` 1/f = a + b·R for `resistor`, `inverseC` f = k/C for `capacitor`. The `validRange` needs at least one bound, or `notPrinted: true` when the sheet prints no range at all; an absent bound is not printed. `frequencyAccuracy` records the printed f_SW minimum / typical / maximum at a stated R_T / C_T. Never a constant fitted to a curve; a form not listed is a schema gap.
- **Gate-driver input thresholds** are `gateDrive.inputThresholdHigh` / `inputThresholdLow` (V_IH / V_IL, in V) with `inputLogic` (`cmos` / `ttl` fixed thresholds, or `vddReferenced`). For `vddReferenced`, `inputThresholdSupplyVoltage` (the VDD the thresholds were stated at) is required, so a consumer can scale them.
- **`maxDutyCycle` carries the number; `maxDutyCycleClampType` carries the mechanism** (`toggleFlipFlop` structural 50 % vs `programmable` vs `none`). They are not redundant.
- **Multi-edge dead times** use `gateDrive.deadTimes[]` (named edges `legAB`/`legCD`/`primaryToSyncRectifier`…); single-edge parts use the scalar `electrical.deadTime`.
- **`digitalInterface.vidDac.powerUpVoltages[]`** (2027-01-02 ruling): output voltage after power-up, before any bus write:
  `{voltage*` V`, selectPin, selectLevel` (`low` / `high`)`}`, one entry, or the two levels of one select pin (FAN5365UC00X:
  1.05 V with VSEL low, 1.20 V with VSEL high). It is what tells the ordering options of such a family apart.
- **`protections[].settingResistance`** (2027-01-02 ruling): the external resistor at the setting pin for which `threshold` is
  printed, in ohm, or `"open"` (FAN2110: 12 / 14 / 16 A at 182 kohm; FAN2103: 3.8 / 5 / 7 A, pin open). Needs `threshold`.
  The converter reads none of these three fields.
- **Digital-ness is implied** by `digitalInterface.digitalControl`, not by a `modulation = "digital"` value — a digital controller still names its underlying law (e.g. `peakCurrentMode`).
- **PMBus `READ_*` commands map 1:1 onto `telemetry[]` flags**, so there is no free-string supported-command list.
- **An LDO's input rail IS its supply rail.** The `linearRegulator` sub-object therefore carries no input-voltage field: the operating input range is the common `electrical.supplyVoltage` (abs-max input: `supplyVoltageAbsoluteMax`), the adjustable part's feedback reference is the common `electrical.referenceVoltage`/`referenceTolerance`, and ground/quiescent current is the common `electrical.quiescentCurrent`. Enable pin → `pins[]` (`enable`); current limit / thermal shutdown → `protections[]` (`ocp`/`otp`). Condition-qualified scalars carry their condition (`dropoutVoltage` + `dropoutVoltageTestCurrent`, `psrr` + `psrrFrequency`, `outputNoise` + `outputNoiseBand`). `dropoutVoltage` is a PEAS `dimensionWithTolerance` (as is the series-reference `voltageReference.dropoutVoltage`): `nominal` = the datasheet typical, `maximum` = the guaranteed maximum, `minimum` = the guaranteed minimum when one is printed — record only what the datasheet prints (TLV75733P: typical 0.3 V, maximum 0.425 V at 1 A, −40…85 °C). Consumers resolve it with `resolve_dimensional_values`; a check that needs the guarantee asks for the `maximum` end explicitly. Field set surveyed from TI TPS7A47 / TLV757P, ADI LT3045, onsemi NCP1117. `linearRegulator` is a switching-frequency-free category: the design seed does NOT require `topology`/`switchingFrequency` for it.
- **A negative linear regulator states signed voltages.** `linearRegulator.outputVoltage`, `linearRegulator.adjustableRange`, `supplyVoltage`, `supplyVoltageAbsoluteMax` and `referenceVoltage` are measured to the part's ground and carry its sign, also when a sheet prints the magnitude. There is no polarity field: the sign is the polarity.
  - Bounds keep numeric order, so `minimum` is the most negative: "−2.7 V to −28 V" is `{minimum: -28, maximum: -2.7}`, and an LM337 reference row printed min −1.213, max −1.287 is `{minimum: -1.287, maximum: -1.213}`.
  - `dropoutVoltage`, every current and `uvlo[].hysteresisVoltage` stay magnitudes. Sheets print the dropout of a negative regulator with either sign (ADP7182 −185 mV, L7908CV 1.1 V); the schema refuses a negative one.
  - The schema refuses a regulator whose input and output are on opposite sides of ground, or whose range crosses it. `referenceVoltage` is outside that rule. A part with one positive and one negative output (TPS7A39, LT3032) has no place for its two ranges in this block.
  - A search on the output voltage compares signed numbers, so "at most 5 V" also matches −8 V. A consumer offering that filter keeps the polarities apart by the sign.
  - Examples: `l7908cv-negative-fixed-regulator.json`, `adp7182-negative-adjustable-ldo.json`.
- **GaN/Si power-stage FET physics are not duplicated** — `integratedPowerStage.semiconductorRef` points at the SAS record. Only when no SAS record exists (a FET that exists only inside the controller) does `integratedPowerStage.onResistancePoints[]` hold its printed R_DS(on), and nothing else: Qg, Coss, VDS stay in SAS, and a part that prints them gets a SAS record. The one duplication allowed (ruling 216) is per switch: `switches[].onResistancePoints` may stand beside `switches[].semiconductorRef`, because the CTAS converter lowers from the printed rows and may not read SAS; the 25 °C row must equal the SAS `onResistance`.
- **`ledDriver`** is the category of a part that regulates a current into a string of LEDs (analog and/or PWM dimming). Only that category may carry `electrical.ledDriver`.
- **A charge pump has no inductor topology.** `chargePump` parts leave `function.intendedTopologies` absent (the PEAS topology enum mirrors MAS's magnetic topologies) and state their conversion ratio(s) in `electrical.chargePump.conversionRatios` instead. Inductor-based buck-boost parts are NOT charge pumps: non-inverting (4-switch / H-bridge) buck-boost is `fourSwitchBuckBoostConverter`, inverting is `invertingBuckBoostConverter`.
- **Switch categories, by what the part does to the load:** `loadSwitch` connects a load to a rail with controlled inrush and no current limit; `eFuse` protects an input rail (current limit / circuit breaker, integrated FET); `hotSwapController` does the same with an external FET; `highSideSwitch` drives a load (lamp, solenoid, heater) through an integrated protected FET with a current-sense output; `powerMux` picks one of several input rails (`channelCount` = number of inputs); `idealDiodeController` makes a pass FET act as a diode.
- **PoE and USB charging ports.** `poePdController` is the powered-device side of Power over Ethernet (detection signature, class, inrush-limited pass FET); a PD with an on-die DC/DC controller (TPS23753A) stays `poePdController` and carries `intendedTopologies` / `modulation` and the PWM scalars beside `electrical.poePd`. `poePseController` powers PD ports (`electrical.poePse`). `usbChargePortController` presents dedicated-charging-port signatures on D+ / D- (`electrical.usbChargePort`); the VBUS power switch is a separate part (a `loadSwitch` / `eFuse`) unless integrated, when it is `hotSwap`.
- **`powerStage` is a driver plus its FETs**, commanded by an external PWM signal: the FETs are `integratedPowerStage`, the switching law belongs to the external controller. A driver without FETs stays `gateDriver`.
- **`compliance` replaces the former (dangling) `business` block** the inline PEAS schema referenced; it reuses the shared `complianceTarget` primitive.

## Validation

```bash
pip install jsonschema referencing
python3 scripts/validate.py
```

Three gates: schema meta-validation + **full `$ref` resolution** (catches dangling refs); `examples/*.json` vs `CTAS.json`; PEAS citizenship. In the TAS workspace, `TAS/data/controllers.ndjson` records (each a `{ "controller": { … } }` wrap) are validated against `controller.json` by `TAS/tests/test_data.py`.

## Provenance (data-source trail)

`datasheetInfo.provenance` is an optional array recording where the controller's data came
from (one entry per source; a record may mix sources). Each entry: `source`
(`manufacturerDatasheet`/`manufacturerParametric`/`manufacturerDatabase`/`distributor`/
`librarianEnrichment`/`scrape`/`manual`), `sourceName`, optional `sourceUrl`, `retrievedDate`,
and optional `fields[]`. Canonical definition: `PEAS/schemas/utils.json#/$defs/provenance`.
