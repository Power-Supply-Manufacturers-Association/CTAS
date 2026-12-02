# Proposal: an oscillator equation as printed, and a part form for voltage-mode PWM

Status: APPROVED by Alf 2026-12-02 (as drafted); implemented in schemas/controller.json.
Context: ABT #2730. PMP7207 (TPS40200 inverting buck-boost) is the first TI reference design whose parts
all resolve. Kirchhoff cannot clock it, for two reasons:
- TPS40200's datasheet (SLUS659G, Eq. 1, p.13) gives its frequency only as the equation
  f_SW = 1 / (0.105 · R_RC · C_RC). There is no curve, and `oscillator.frequencyCurve` is a one-axis
  table, so the constant has nowhere to go.
- TPS40200 is voltage-mode with input feed-forward (ramp = V_IN / 10, sheet 8.2.1.2.8, VRMP = VDD/10).
  The part form approved in c633e52 covers only the three current-mode branches, so a catalogue
  voltage-mode part cannot carry a behavioral block.

## Change 1: `oscillator.frequencyEquation`

A closed, structured form of the printed law. It is NOT a fitted constant and NOT free text: one entry
per law shape that datasheets use. Each shape's constants are stored exactly as printed.

```json
"frequencyEquation": {
  "oneOf": [
    { "form": "inverseRC",  "k": 0.105 },            // f = 1 / (k · R · C)      TPS40200, UC3843 class (k = 1/1.72)
    { "form": "inverseR",   "k": 2.5e10 },           // f = k / R                most R_T-programmed parts
    { "form": "inverseC",   "k": 1.0e-5 },           // f = k / C                C_T-programmed parts
    { "form": "powerR",     "k": 2.5e10, "n": 1.04 } // f = k · R^(-n)           where the sheet prints an exponent
  ],
  "validRange": { "minimum": 35e3, "maximum": 500e3 } // the sheet's stated f range (or R/C range), outside which it throws
}
```

- Units are fixed per form (R in Ω, C in F, f in Hz), and each constant is converted to SI as printed.
  A sheet's formula in kΩ/pF/kHz is converted once, and the conversion is stated in provenance.
- Use it only where the sheet prints an equation. Where the sheet prints a curve or table,
  `frequencyCurve` is used. If a sheet prints both, both may be stored, and a consumer prefers the curve
  inside its range.
- `programming: resistorCapacitor` requires a curve with its partner value in conditions, OR a
  `frequencyEquation` of form inverseRC.
- A shape a sheet uses that is not in the list is a schema gap to raise, never forced into a near form.

## Change 2: part form for `voltageModePWM`

As with the current-mode schemes, a catalogue part (manufacturerInfo present) may not carry the design
values `switchingFrequency` and `rampAmplitude` (here the ramp depends on V_IN). It states:

- `ramp`, one of:
  - `{ "kind": "fixed", "amplitude": <V> }`: printed ramp amplitude (e.g. 1.8 V p-p);
  - `{ "kind": "inputFeedForward", "fractionOfInput": 0.1, "inputPin": "VDD" }`: ramp =
    fraction × the voltage on that pin, as printed (TPS40200: VDD/10).
- The frequency comes from `electrical.oscillator` (curve, equation or fixed).

A part-less behavioural block keeps today's `switchingFrequency` + `rampAmplitude`, unchanged.

## Emitter (Kirchhoff, inside ABT #2730)

- f_SW: equation forms are evaluated at the circuit's R/C found on the programming pin. Outside
  `validRange` the emitter throws `OutOfCurveRange` (the same reason as for curves).
- Feed-forward ramp: the PWM ramp amplitude is driven by fraction × v(inputPin) through a behavioural
  source, so line feed-forward is simulated, not frozen at one operating point.

## Same edit, if approved

`controller.json` (frequencyEquation + the resistorCapacitor condition, the voltageModePWM part form and
the root conditional), `docs/schema.md`, and validate.py fragment cases (each form valid; an unknown
form refused; a part with switchingFrequency on voltageModePWM refused; the part-less form unchanged).
Each case is revert-checked. Then TPS40200's data (k = 0.105, range 35–500 kHz, ramp VDD/10 from
SLUS659G) and PMP7207 through #2730.
