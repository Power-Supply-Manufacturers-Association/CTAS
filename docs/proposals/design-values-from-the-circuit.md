# Proposal: controller part records hold datasheet values only; the emitter reads design values from the circuit

Status: APPROVED by Alf 2026-12-01 (as drafted); implemented in schemas/controller.json.
Context: ABT #2711 filled the simulation fields of LM3478, LM5023, UCC27531, UCC28610, LMV431 and TL431
from their TI datasheets (TAS 5737b2a). The `behavioral` branches that a real PWM controller needs
could not be filled. Alf chose (widget, 2026-12-01) "the emitter reads them from the design".

## The problem

Three `behavioral` branches require values that belong to the DESIGN, not to the part:

| branch | design-valued required field | where it comes from in a real design |
|---|---|---|
| peakCurrentMode | `switchingFrequency` | the R_T (or C_T) the design connects to the oscillator pin, through the part's f-vs-R_T relation |
| peakCurrentMode, quasiResonant, pfcAverageCurrentMode | `currentSenseGain` R_i [V/A] | the design's sense resistor R_s, times the part's own internal CS gain |

A part record cannot hold them: one LM3478 record serves every design, and each design picks its own
R_s and R_FA. So today a catalogue controller gets no behavioral block, and Kirchhoff skips it and
reports it (`bomOnlyControllers`).

The `behavioral` branches stay as they are for virtual or behavioural controllers (TAS `virtualControl`,
hand-built bricks), where the block IS the design.

## Change (CTAS only)

1. **A part-side form of the three branches.** When `manufacturerInfo` is present (a catalogue part),
   `switchingFrequency` and `currentSenseGain` are FORBIDDEN in `behavioral`, and the part states
   instead how the circuit sets them:
   - `currentSense`: `{ "pin": <package pin designator>, "internalGain": <V/V, as printed> }`.
     `internalGain` is the datasheet's CS-pin-to-comparator gain (1 for a part that compares the CS pin
     voltage directly with its threshold, e.g. LM3478, LM5023; 3 for a UC3842-type divider). It is
     required, so a part whose sheet does not print the CS architecture gets no block rather than an
     assumed 1.
   - The frequency is not repeated: `electrical.oscillator` (CTAS 6032852) already holds the
     programming kind, the programming pin and the f-vs-R_T curve. With `programming: fixed`,
     `oscillator.fixedFrequency` is the frequency.
   Without `manufacturerInfo` (behavioural block, no part), the branches keep requiring
   `switchingFrequency` / `currentSenseGain` exactly as today, so existing documents stay valid.
2. **Pins.** `currentSense.pin` and `oscillator.programmingPin` must name a pin in the part's PEAS
   `pinout` (function `currentSense` / `oscillator`). Schema cannot check the cross-reference;
   CTAS `scripts/validate.py` gains a check for it.

No PEAS change; no other family affected.

## Emitter behaviour (Kirchhoff, after the schema lands)

- `switchingFrequency`: find the resistor (or capacitor) between `programmingPin`'s net and the
  controller's ground; interpolate `frequencyCurve` at that value (log-log, as the oscillator leaf already
  does). A value outside the curve's range throws `OutOfCurveRange`; no extrapolation.
- `currentSenseGain`: follow the CS pin's net through series resistors of an RC filter to the shunt
  resistor in the power path (the resistor whose other end is the controller ground and that carries
  the switch current). R_i = `internalGain` × R_s. An ambiguous or missing shunt throws a typed error
  naming the pin; never a default.
- Both values are reported in the deck's build notes, so a reader can check them against the design
  report (e.g. "f_SW 400 kHz at R_FA 40 kΩ").
- New typed reasons on `CtasConversionError` (e.g. `ProgrammingComponentNotFound`,
  `CurrentSenseShuntAmbiguous`), not message text.

## Same edit, if approved

`CTAS/schemas/controller.json` (the conditional on manufacturerInfo + `currentSense`),
`docs/schema.md`, the validate.py fragment cases (part form accepted, part form with
`currentSenseGain` refused, behavioural form unchanged, `currentSense` without `internalGain`
refused), and the pin cross-check. Then: data (LM3478 peakCurrentMode, LM5023/UCC28610 quasiResonant
where the sheet prints the CS architecture) and the Kirchhoff work, as a new ABT ticket.

## Open point inside the proposal

quasiResonant also requires `maximumFrequency` and `valleyDetectThreshold`. These ARE part values
(LM5023: FMAX 130 kHz, VDEM 0.35 V). UCC28610 prints its frequency clamp only as a minimum period;
storing 1/T would be computing a value, so UCC28610 stays without the block unless Alf allows
`minimumPeriod` as an alternative to `maximumFrequency`.
