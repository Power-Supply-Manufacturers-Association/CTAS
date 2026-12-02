# Proposal: the printed output levels (swing / clamp) of a controller's error amplifier

Status: APPROVED by Alf 2026-12-02 (as drafted); implemented in schemas/controller.json.
Decisions: A(i) one printed side in a switching loop is refused (emitter rule, not schema); B resolve at nominal; C(i) TPS40200 stays without outputLevels.
Context: ABT #2730. Kirchhoff now lowers a catalogue controller's internal error amplifier (voltage type:
one pole; transconductance type: gm clamped to the printed source/sink currents). Neither model limits the
COMP voltage. In a switching loop, an amplifier with no output limit winds up during start-up and
overload, and the simulated transient then has nothing to do with the part. Kirchhoff therefore refuses
any switching loop closed through an internal amplifier whose record prints no COMP levels:
`AssemblerErrorReason::ErrorAmplifierOutputUnclamped` (#2730 worktree, `src/TasAssembler.cpp` around :1235).
It does not invent a clamp. `CTAS::ErrorAmplifierModel::outputSwing` exists for these values and is never
set (`CTAS/src/CtasConverter.hpp:148-150` in the #2730 worktree), because the schema has nowhere to put
them.

## The problem

`$defs/errorAmplifier` in `schemas/controller.json` holds `type`, `transconductance`, `openLoopGain`,
`gainBandwidth`, `outputSourceCurrent`, `outputSinkCurrent` and `secondInstance`. Many sheets print the
amplifier's output swing (VOH / VOL, "upper / lower limit", a COMP clamp), and it has no field. Datasheets
print it in three ways:
- both sides, as levels above ground (LM3478, below);
- one side only, e.g. a COMP high clamp with no low level;
- relative to a supply or reference pin rather than ground (e.g. "VREF - 1.2 V").

## Worked examples (local sheets)

**LM3478**, TI SNVS085Y (rev. Jan 2026), `TAS/staging/cleanup/abt_2711/raw/lm3478.pdf`, p.6,
5.5 Electrical Characteristics (VIN = 12 V, TJ = 25 °C unless noted):

```
VEAO  Error Amplifier Output   Upper Limit, VFB = 0V, COMP Pin = Floating                         2.2          V
      Voltage Swing            Upper Limit, VFB = 0V, COMP Pin = Floating, −40°C ≤ TJ ≤ 125°C  1.8         2.4
                               Lower Limit, VFB = 1.4V                                              0.56         V
                               Lower Limit, VFB = 1.4V, −40°C ≤ TJ ≤ 125°C                      0.2         1.0
```

The pin table (p.3) has AGND (pin 4, "Analog ground pin"). The record's pins[] already lists
`ISEN, COMP, FB, AGND, PGND, DR, FA/SD, VIN` (TAS 475838b). Proposed data:
`high {minimum 1.8, nominal 2.2, maximum 2.4}`, `low {minimum 0.2, nominal 0.56, maximum 1.0}`, both from
AGND. The conditions (VFB = 0 V with COMP floating, VFB = 1.4 V) go in the provenance
`verificationMethod`, which is where PEAS keeps printed test conditions.

**TPS40200**, TI SLUS659G (rev. Nov 2014), `TAS/staging/cleanup/abt_2730_tps40200/raw/tps40200.pdf`.
The sheet prints NO COMP output levels. The ERROR AMPLIFIER block of the Electrical Characteristics
(p.6) has only:

```
AOL         Open loop gain                                          60    80          dB
GBWP        Unity gain bandwidth                                    1.5   3           MHz
ICOMP(src)  Output source current   VFB = 0.6 V, COMP = 1 V         100   250         μA
ICOMP(snk)  Output sink current     VFB = 1.2 V, COMP = 1 V         1.0   2.5         mA
```

The only other COMP voltage on the sheet is the Absolute Maximum Ratings line (p.4) "COMP –0.3 9.0 V".
That is a stress rating ("do not imply functional operation", note 1). It is not an output swing and must
not be used as one. The block diagram (p.11) and the compensation section (p.18, p.26) give gain,
bandwidth and the VDD/10 ramp, and no level.

Consequence: the new field does NOT unblock PMP7207's closed loop. TPS40200 stays without
`outputLevels`, and Kirchhoff keeps refusing with ErrorAmplifierOutputUnclamped. That is correct under
the no-invented-constants rule. See open choice C.

## Change (CTAS only)

`electrical.errorAmplifier.outputLevels`, a closed object:

```json
"outputLevels": {
  "high": { "referencePin": "AGND", "level": { "minimum": 1.8, "nominal": 2.2, "maximum": 2.4 } },
  "low":  { "referencePin": "AGND", "level": { "minimum": 0.2, "nominal": 0.56, "maximum": 1.0 } }
}
```

- `high`: the highest voltage the COMP / EA output reaches, as printed (VOH, upper limit, or an internal
  COMP clamp). `low`: the lowest (VOL, lower limit, low clamp).
- Each side is `{ referencePin, level }`. `level` is a PEAS `dimensionWithTolerance` in volts, measured
  from `referencePin`. It may be negative for a level printed below a supply (e.g. referencePin "VREF",
  level -1.2). `referencePin` names `datasheetInfo.pins[].name`, as in the approved
  `gateDrive.outputLevels`. One reference per side, because sheets do mix: a high level printed against
  VREF with a low level printed against GND.
- `additionalProperties: false`. At least one side is required (`anyOf: [{required:[high]},
  {required:[low]}]`), so a sheet that prints one side can say so. An absent side means "not printed". It
  never means 0 V, and it never means a rail.
- Where a sheet prints both an amplifier swing and a separate internal COMP clamp on the same side, the
  value stored is the one the sheet gives for the COMP pin's limit, which is the clamp. The other value is
  not stored. No new field.
- Only printed values. Abs-max ratings, values read off application curves of COMP versus load, and ramp
  peaks are not output levels.

## Emitter (CTAS lowering + Kirchhoff, inside ABT #2730)

- `CTAS::error_amplifier()` fills `outputSwing` from the record. Each side is resolved with
  `PEAS::resolve_dimensional_values` (nominal first) and read as v(referencePin) + level through an extra
  leaf port, as the gate-drive levels are. The pin's real voltage is used, not a frozen number.
- Voltage type: the single-pole state is limited to [low, high], so the amplifier saturates like the
  part and recovers without windup. Clamping only the output after an unlimited state would still wind
  up.
- Transconductance type: the gm current source stops pushing COMP outward once COMP reaches a printed
  level. It still sinks or sources back toward the window. The design's COMP network is unchanged.
- Typed errors (CtasConversionReason): `InvalidDatasheetValue` for a referencePin that is not in pins[]
  (field `...errorAmplifier.outputLevels.high.referencePin`), and for high <= low when both resolve
  against the same pin. `MissingDatasheetField` for a record with no pins[].
- Kirchhoff: ErrorAmplifierOutputUnclamped stays, with `fields()` naming the missing side:
  `...errorAmplifier.outputLevels`, or `.high` / `.low` (see open choice A).

## Open choices for Alf

A. **One printed side, switching loop.** (i) Recommended: refuse with ErrorAmplifierOutputUnclamped
   naming the missing side. Windup on the unprinted side is the same defect the refusal exists for.
   (ii) Clamp only the printed side and run. Closer to "use what is printed", but an unclamped low side
   can still wind below the ramp valley after an overshoot.
B. **Which bound to resolve.** Nominal (the resolver default, recommended), or the min/max end that makes
   the clamp tightest. That would be a choice per side that the simulator would have to own.
C. **TPS40200.** (i) Recommended: leave it unclamped and refused, and run PMP7207 open-loop only (see the
   TAS proposal pwm-stimulus-relative-to-a-pin.md). (ii) Allow another source with its own provenance, e.g.
   a COMP level that TI prints in another TI document for this part (none found locally), stored with
   that citation. Abs-max is excluded either way.

## Same edit, if approved

`controller.json` (`errorAmplifier.outputLevels`), `docs/schema.md`, the validate.py fragment cases
(both sides; high only; low only; empty object refused; extra key refused; level without referencePin
refused) and the pin cross-check (`errorAmplifier.outputLevels.{high,low}.referencePin` in pins[]). Each
case is revert-checked. Then the LM3478 data (SNVS085Y p.6, as above) with a provenance entry for the
fields. TPS40200 gets nothing.
