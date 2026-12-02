# Proposal: gate-drive output levels name their output pin(s): split outputs, multi-channel drivers

Status: APPROVED by Alf 2026-12-03 (as drafted, recommended options); implemented in schemas/controller.json.
Context: ABT #2730, follow-up to gate-drive-relative-to-a-pin.md (404684e) and gate-drive-output-polarity.md
(3abdfaa). The approved validate.py rule says "a part stating gateDrive.outputLevels has exactly one pin with
function gate (the pin the emitter drives)". That rule finds the driven pin from the pin-function vocabulary,
and it cannot describe two kinds of real parts:

- **Split outputs.** UCC27531 (TI SLUSBA7G, local `TAS/staging/cleanup/abt_2711/raw/ucc27531.pdf`), p.5 Pin
  Functions, UCC27531DBV: "5 OUTL O 5-A sink current output of driver", "6 OUTH O 2.5-A Source Current Output of
  driver". Both are gate-drive outputs of ONE channel: OUTH only pulls up and OUTL only pulls down.
- **Multi-channel drivers and controllers.** `CTAS/examples/ucc21520-isolated-gate-driver.json` labels OUTA
  `gateHighSide` and OUTB `gateLowSide`. In the catalogue, 0 rows have two `gate` pins, but 68 rows have two
  `pwmOutput` pins (UCC21520, Si8271, 2EDF7275K, ...), 24 have one `gateHighSide` plus one `gateLowSide`, and
  more have 2-9 of each.

The vocabulary itself is not a reliable key either. Of 456 controller rows with pins[], only TPS40200 and LM3478
use `gate`. 143 single-output controllers use `pwmOutput` (UCC28730 `DRV`). Several rows label non-output pins
as gates: UCC25630 `HB`/`HS` and LM5148-Q1 `SW` are `gateHighSide`. 1EDR3140HQE, UCC21710 and TPS7H5031-SP
store split `OUTH`/`OUTL` as `gateHighSide`/`gateLowSide`, which mean high-side and low-side switch, not source
and sink. 1EDR3140HQE also lists "P D,OUT" and "R thJA,OUT" as pins. These are data findings for a separate
clean-up ticket; this proposal does not touch them.

## What UCC27531 prints about its outputs (SLUSBA7G)

- p.8, 8.5 Electrical Characteristics, OUTPUTS (OUTH/OUTL), VDD = 18 V, TA = TJ = −40 to 140 °C ("OUTH and OUTL
  are tied together for UCC27531/8"):
  - `VOH OUTH, high voltage, IOUTH = −10 mA: VDD −0.2 / VDD −0.12 / VDD −0.07 V` (min / typ / max)
  - `VOL OUTL, low voltage, IOUTL = 100 mA: 0.065 typ / 0.125 max V`
  - `ROH OUTH, pull-up resistance, IOUT = −10 mA: 11 / 12 / 12.5 Ω (TA = 25 °C); 7 / 12 / 20 Ω (−40 to 140 °C)`
  - `ROL OUTL, pull-down resistance, IOUT = 100 mA: 0.45 / 0.65 / 0.85 Ω (25 °C); 0.3 / 0.65 / 1.25 Ω (−40 to 140 °C)`
  (The brief cited p.6 for these. In SLUSBA7G they are on p.8; p.6 is the continued pin table.)
- p.20, Figure 39 "UCC27531 Gate Driver Output Stage" and its text: "The ROH parameter ... is a DC measurement
  and it is representative of the on-resistance of the P-Channel device only, because the N-Channel device is
  turned on only during output change of state from low to high. Thus the effective resistance of the hybrid
  pull-up stage is much lower than what is represented by ROH parameter. ... In UCC2753x, the effective
  resistance of the hybrid pull-up structure is approximately 3 x ROL."
- p.6, 8.1 Absolute Maximum Ratings note (2): "All voltages are with respect to GND unless otherwise noted."

### VOH / VOL are resistive drops, not offsets

VDD − VOH = 0.12 V = ROH 12 Ω × 10 mA, and VOL = 0.065 V = ROL 0.65 Ω × 100 mA. Both printed levels are the
output resistance times the test current. At zero load the output is rail to rail. So **railToRail {VDD, GND}
plus the two output resistances reproduces both printed numbers at their test conditions**. An offset field
(high = VDD − 0.12) would be wrong at every other current, and it would count the drop twice once the resistances
are also emitted. Recommended: no offset fields. VOH and VOL stay in the sheet as cross-checks for the resistances
and are not stored. The LM3478 sheet prints the same pair (SNVS085Y p.5: RDS1 top 16 Ω at 0.2 A, VIN = 5 V;
RDS2 bottom 4.5 Ω at 0.2 A). **No field exists for either today**: `gateDrive` has sourceCurrentPeak /
sinkCurrentPeak only, and `onResistance` is the eFuse FET.

## Change (CTAS only)

1. `gateDrive.outputLevels` becomes an **array of output entries** (`minItems: 1`), one per driven output
   (channel). A single-output part has one entry, so there is one shape for every part. Each entry is the
   existing closed kind branch (railToRail / belowSupply / regulated / regulatedCappedBySupply if that proposal
   lands), and every branch gains a required `output`:

   ```json
   "output": { "oneOf": [
     { "additionalProperties": false, "required": [ "kind", "pin" ],
       "properties": { "kind": { "const": "single" }, "pin": { "type": "string", "minLength": 1 },
                       "pullUpResistance":   { "$ref": "https://psma.com/peas/utils.json#/$defs/dimensionWithTolerance" },
                       "pullDownResistance": { "$ref": "https://psma.com/peas/utils.json#/$defs/dimensionWithTolerance" } } },
     { "additionalProperties": false, "required": [ "kind", "sourcePin", "sinkPin", "pullUpResistance", "pullDownResistance" ],
       "properties": { "kind": { "const": "split" },
                       "sourcePin": { "type": "string", "minLength": 1 }, "sinkPin": { "type": "string", "minLength": 1 },
                       "pullUpResistance":   { "$ref": "https://psma.com/peas/utils.json#/$defs/dimensionWithTolerance" },
                       "pullDownResistance": { "$ref": "https://psma.com/peas/utils.json#/$defs/dimensionWithTolerance" } } } ] }
   ```

   - `single.pin`: the pin that carries both levels (TPS40200 `GDRV`, LM3478 `DR`).
   - `split.sourcePin` carries the HIGH level through `pullUpResistance`. `split.sinkPin` carries the LOW level
     through `pullDownResistance`. Each pin is open (high impedance) while the other is active.
   - Resistances are in ohms, as printed (DC values; their test current goes in the provenance
     `verificationMethod`). They are **required for split**, because a split output cannot be emitted without
     them: an open pin needs a switch with a finite on-resistance. They are **optional for single**. When they are
     absent, the emitter keeps the approved ideal level source, as today. That is the model of a single output
     that states no resistance, not a number substituted for one.
2. Driver ICs: each entry gets `inputPin` (the pin whose logic level commands that output). A root `allOf`
   rule, the same pattern as the driveHigh rule, makes it **required** when `datasheetInfo.function.category` is
   `gateDriver` and **forbidden** otherwise (a controller's output is commanded by its internal scheme).
   UCC21520: INA -> OUTA, INB -> OUTB.
3. Each entry's level pins are its own. UCC21520: OUTA `railToRail {VDDA, VSSA}`, OUTB `railToRail {VDDB, VSSB}`.
   A half-bridge controller's high-side output is `railToRail {HB, HS}`.

`docs/schema.md` and the outputLevels description change with it. No PEAS change. The pin-function enum is
untouched, because source and sink are output topology, not a pin role (PEAS `pinFunction`: "This is the ROLE
axis only ... output topology in family extensions").

## validate.py (`pin_problems`)

Replace "exactly one pin with function gate" with:
- every pin the entry names (`output.pin` / `sourcePin` / `sinkPin`, `inputPin`, and the kind's level pins) is in
  `pins[].name` (the existing check, extended to the new keys and iterated over the array);
- each output pin's `function` is a gate-drive role: one of `gate`, `pwmOutput`, `gateHighSide`, `gateLowSide`,
  `syncRectifierGate` (an enum set, never name matching);
- `sourcePin != sinkPin`, and no pin is the output of two entries;
- for a `gateDriver` part, no two entries share an `inputPin` unless the sheet's channel is genuinely dual-output
  from one input (none known; refused until one appears).

Fragment cases (each revert-checked): single with and without resistances; split with both resistances; split
missing either resistance is refused; split with `pin` is refused; `output` missing is refused; an empty array is
refused; the object form (today's shape) is refused after migration. Root cases: `inputPin` required on a
gateDriver part and refused on a controller. Pin cases: a split output whose `sinkPin` is not listed; two entries
on one pin; an output pin whose function is `vdd`.

## Emitter (CTAS lowering in #2730, Kirchhoff)

Per entry, with x = q (onLevel high) or 1 − q (onLevel low), and H / L the kind's levels as approved:
- **single, no resistances**: unchanged, `v(pin) = L + (H − L) * x` (ideal B-source).
- **single with resistances**: the same B-source drives the pin through a two-switch stage (see split), with the
  pin as both nodes, so the printed drop appears under load.
- **split**: two voltage-controlled switches driven by x. S_up runs H -> sourcePin with Ron = pullUpResistance
  (resolved), closed while x = 1. S_dn runs sinkPin -> L with Ron = pullDownResistance, closed while x = 0. Both
  have a finite Roff that is not a printed value. **Open choice:** ngspice needs Roff on an `S` element. A B-source
  current form `I = (H − v(sourcePin)) / Rpu * x` avoids it, with no invented constant, and is recommended.
- Driver ICs: q is the input comparator on `inputPin` (the existing inputThresholdHigh / Low / inputLogic fields),
  per entry.
- Controllers whose scheme has more than one gate output (gateA / gateB, gE..gH): mapping scheme outputs to
  entries is NOT part of this proposal. A controller with more than one entry throws `Unsupported`
  (`...gateDrive.outputLevels`) until a mapping is proposed. Single-output controllers and single- or
  multi-channel driver ICs are covered.

Typed errors (`CtasConversionReason`): `MissingDatasheetField` naming
`...outputLevels[i].output.{pin|sourcePin|sinkPin|pullUpResistance|pullDownResistance}` or `[i].inputPin` (a
record that bypassed the schema); `InvalidDatasheetValue` for an unlisted pin, `sourcePin == sinkPin`, a
resistance ≤ 0, or two entries on one pin; `Unsupported` for an unknown `output.kind` or the multi-output
controller case.

## Migration

- `TAS/data/controllers.ndjson`: one row carries `gateDrive.outputLevels` (TPS40200, line 1879). Its value is
  wrapped in an array and gains `"output": {"kind": "single", "pin": "GDRV"}`, in one manifest.
- `CTAS/scripts/validate.py`: the fragment and pin cases above. The current `gd_part` root case
  (`highPin HB / lowPin HV` on the UCC256301 example) becomes an array entry with an output pin.
- `CTAS/examples/ucc21520-isolated-gate-driver.json` lists only INA / OUTA / OUTB. Adding outputLevels there needs
  VDDA / VSSA / VDDB / VSSB / INB in its pins first (optional; the example does not state outputLevels today).
- #2730 worktree (`PSMA/.wt-abt2730/new/CTAS`): `GateDriveLevels` becomes a vector, and `gate_drive_levels()`
  and `apply_drive_levels()` iterate over it. `test_ctas_datasheet.cpp` :747-770 inputs are rewritten to the
  array shape (same levels, same expected strings for the single case).

## Data, if approved (UCC27531, not applied)

The pins manifest is `refdesigns_work/abt2730_data/ucc27531_pins.jsonl` (dry-run applied cleanly). After it,
`electrical.gateDrive.outputLevels`:

```json
[ { "kind": "railToRail", "highPin": "VDD", "lowPin": "GND", "onLevel": "high",
    "output": { "kind": "split", "sourcePin": "OUTH", "sinkPin": "OUTL",
                "pullUpResistance":   { "minimum": 7,   "nominal": 12,   "maximum": 20 },
                "pullDownResistance": { "minimum": 0.3, "nominal": 0.65, "maximum": 1.25 } },
    "inputPin": "IN" } ]
```

onLevel is high because p.5 says "Driver non-inverting input". LM3478 gets `"output": {"kind": "single", "pin":
"DR", "pullUpResistance": {"nominal": 16}, "pullDownResistance": {"nominal": 4.5}}` on whichever kind
gate-drive-capped-by-supply.md settles.

## Open choices for Alf

1. **Shape**: an array of entries with `output` (recommended), or keep the object, add `output`, and defer
   multi-channel (smaller now, a second migration later).
2. **Output resistances**: new `pullUpResistance` / `pullDownResistance` inside `output`, required for split and
   optional for single (recommended). Alternatives: required for single too (TPS40200 prints no Ron, so it would
   lose its outputLevels), or not modelled (split then cannot be emitted at all).
3. **UCC2753x pull-up**: ROH is DC and covers the P-channel only. The sheet says the transient pull-up is about
   3 × ROL (about 2 Ω, against 12 Ω). Record ROH as printed (recommended; the DC levels are right, but turn-on in
   simulation will be slower than the real part), or add a field for the printed "effective pull-up ≈ 3 × ROL".
   Also, which ROH / ROL rows to store: the −40 to 140 °C range (recommended, matches the EC header) or the 25 °C
   rows.
4. **Output-pin function check**: restrict to the gate-drive role set above (recommended), or drop the function
   check and rely on the explicit pin names alone.
5. **UCC27531 package**: the record states no package. DBV (SOT-23-6) has split OUTH/OUTL plus EN. D (SOIC-8)
   has a single OUT on pin 7 and no EN (p.6). The manifest records DBV, because the record's description says
   "split outputs". Alternatives: split the row by package (UCC27531DBV / UCC27531D), or hold the pins until the
   package is set.
6. **Split-output emission**: a B-source current form (recommended, no Roff constant) or `S` switches (needs an
   Roff that the sheet does not print).
