# Proposal: CTAS fields so real controller parts can be simulated

Status: APPROVED by Alf 2026-12-01; landed in CTAS 6032852.
Context: ABT #2705. Turning TI reference designs into Ngspice decks (PMP10035: LM5023 QR flyback
controller, UCC27531 gate driver, LMV431 shunt reference; PMP10077: LM3478 boost controller) found
that the emitter cannot model the controller ICs from their catalogue records.

## What CTAS already has (no change needed)

Most of what a behavioural model needs already has a home in `controller.json` `electrical`:
`referenceVoltage`, `maxDutyCycle`, `minOnTime`, `leadingEdgeBlanking`, `slopeCompensation`,
`currentMode.maxThresholdVoltage`, `errorAmplifier.{type, transconductance, openLoopGain,
gainBandwidth}`, `shuntReference.dynamicImpedance`, `gateDrive.{sourceCurrentPeak, sinkCurrentPeak,
driveVoltage, propagationDelay, riseTime, fallTime}`, `uvlo`. The `behavioral` oneOf already covers
voltageModePWM, peakCurrentMode, constantOnTime, frequencyControl, pfcAverageCurrentMode and
synchronousRectifier.

So the main gap is **data**, not schema: the LM3478 record holds only supplyVoltage, maxDutyCycle and
category. Filling the existing fields from datasheets is a catalogue task (ticket to file).

## The schema gaps (proposed additions)

1. **Gate-driver input thresholds**: `gateDrive` has no input side, so a driver cannot be modelled
   as "output switches when input crosses V_IH / V_IL". Add to `$defs/gateDrive`:
   - `inputThresholdHigh` (V, number ≥ 0): V_IH, the rising input threshold
   - `inputThresholdLow` (V, number ≥ 0): V_IL, the falling input threshold
   - `inputLogic` (enum `cmos`, `ttl`, `vddReferenced`): whether the thresholds are fixed or a fraction
     of the supply; with `vddReferenced` the two thresholds above are fractions (0–1) of VDD
2. **Oscillator programming**: the switching frequency of most controllers is set by an external
   resistor or capacitor, so it belongs to the DESIGN, while the relation belongs to the PART. Add
   `electrical.oscillator`:
   - `programming` (enum `fixed`, `resistor`, `capacitor`, `resistorCapacitor`, `variable`)
   - `fixedFrequency` (Hz, with `fixed`)
   - `frequencyCurve` (PEAS `curve`: f_SW vs R_T or C_T, as the datasheet plots or tabulates it). A
     curve, not a fitted constant, so nothing gets invented. The emitter interpolates it at the
     circuit's actual R_T
   - `programmingPin` (string: the pin the R/C is connected to)
3. **Quasi-resonant / valley-switching control law**: the `behavioral` oneOf has no QR scheme, and
   LM5023 (and most offline flyback controllers: UCC28C, NCP1342, …) are QR. Add a branch
   `controlScheme: "quasiResonant"` with `currentSenseGain`, `maximumFrequency` (clamp),
   `valleyDetectThreshold` (V, on the auxiliary-winding sense), `blankingTime`, `driveHigh`,
   `driveLow`, sealed like the others.
4. **Pin functions**: a behavioural model must know which package pin is FB, CS, GATE, VCC, GND.
   Proposed `datasheetInfo.pins[]`: `{number, name, function}` with `function` a closed enum
   (`supply`, `ground`, `gateOutput`, `currentSense`, `feedback`, `compensation`, `oscillator`,
   `softStart`, `enable`, `auxSense`, `reference`, `other`). Check first whether a PEAS-level pinout
   (as in SAS `mechanical.pinout`) should be reused instead; if so, this goes into PEAS, not CTAS.

## Emitter behaviour after the change

- A controller whose record lacks a field its model needs throws a typed error naming the field.
- A design that wants to run the power stage without a controller model uses an explicit PWM
  stimulus, as today. Never a silent substitute.

## Same edit, if approved

`CTAS/schemas/controller.json` (+ `utils.json` enums), `docs/schema.md`, one example per new block
from a real datasheet (LM5023 for quasiResonant + oscillator, UCC27531 for the gate-driver
thresholds), negative tests, and the CTAS `ctas_to_cias` lowering for `quasiResonant`.
