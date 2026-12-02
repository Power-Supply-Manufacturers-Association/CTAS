# Proposal: a gate-drive level that follows the supply up to a printed cap (`regulatedCappedBySupply`)

Status: APPROVED by Alf 2026-12-03 (as drafted, recommended options); implemented in schemas/controller.json.
Context: ABT #2730, follow-up to the approved gate-drive-relative-to-a-pin.md (CTAS 404684e) and
gate-drive-output-polarity.md (CTAS 3abdfaa). That proposal's data note wrote LM3478 as "DR pin, N-channel,
swings VIN to PGND per its sheet". The sheet does not say that above 7.2 V.

## What the sheet prints (TI SNVS085Y, local copy `TAS/staging/cleanup/abt_2711/raw/lm3478.pdf`)

- p.5, 5.5 Electrical Characteristics ("Unless otherwise specified, VIN = 12V, RFA = 40kΩ, TJ = 25°C"):
  `VDR (max)  Maximum Drive Voltage Swing(1)  VIN < 7.2V: VIN;  VIN ≥ 7.2V: 7.2  V`. Typical column only,
  no min / max.
- p.6, note (1): "The voltage on the drive pin, VDR is equal to the input voltage when input voltage is less than
  7.2V. VDR is equal to 7.2V when the input voltage is greater than or equal to 7.2V."
- p.5, same table: `RDS1 (ON) Driver Switch On Resistance (top), IDR = 0.2A, VIN = 5V: 16 Ω`;
  `RDS2 (ON) Driver Switch On Resistance (bottom), IDR = 0.2A: 4.5 Ω`.
- p.7, Figure 5-6 "Drive Voltage vs Input Voltage": DR is 0 below about 3 V (UVLO), follows VIN up to about
  7.5 V, then flat at about 7.3 V (with a small step at the switch-over).
- p.11, 6.1: "the oscillator sets the RS latch using the switch logic block. This forces a high signal on the DR
  pin (gate of the external MOSFET) and the external MOSFET turns on." So the on level is HIGH. (The brief cited
  p.13; in SNVS085Y this sentence is on p.11.)
- p.12, 6.3.1: "At Vin voltages lower than 7.2V the internal IC bias is the Vin voltage and at voltages above 7.2V
  the internal LDO of the LM3478 provides the bias."
- p.4, 5.1 Absolute Maximum Ratings: `DR Pin Voltage –0.4 ≤ VDR ≤ 8 V`.

### Which pin the 7.2 V is measured from

No sentence in the sheet names it. The Electrical Characteristics, note (1) and the Absolute Maximum Ratings give
VDR without a reference. Unlike many TI sheets, this one has no "all voltages with respect to GND" note.
The only places PGND appears:
- p.3, Table 4-1: "PGND 5 G Power ground pin." and "AGND 4 G Analog ground pin."
- p.12, 6.2 Functional Block Diagram: the DRIVER block's output goes to DR, and its lower terminal is drawn as a
  line straight to the PGND pin. The driver's upper supply is not drawn. The LDO's output is labelled
  "internal Vcc", and the 7.2 V label sits on the comparator next to the LDO.
- p.29, layout: "The PGND and AGND pins have to be connected to the same ground very close to the IC."

So **PGND as the reference is a reading of the block diagram, not printed text**. The record must say so.

## Why no current kind fits

| kind | high level | LM3478 at VIN = 12 V |
|---|---|---|
| railToRail {VIN, PGND} | v(VIN) | 12 V: wrong (sheet: 7.2 V; abs max 8 V) |
| regulated {PGND, 7.2} | v(PGND) + 7.2 | right above 7.2 V, wrong below (VIN = 5 V gives 7.2 V, sheet: 5 V) |
| belowSupply | v(VIN) − swing | wrong shape |

The printed law is `high = v(ref) + min(v(supply) − v(ref), level)`, `low = v(ref)`.

## Options

1. **New kind `regulatedCappedBySupply`** (recommended).
   `{ "kind": "regulatedCappedBySupply", "supplyPin": "VIN", "referencePin": "PGND", "level": {"nominal": 7.2},
   "onLevel": "high" }`. Every field is required, and the branch is closed with `additionalProperties: false`
   and a pinned `kind` const, like the other three. Existing kinds and the TPS40200 row are untouched. The
   emitter gets one new explicit branch.
2. **An optional `supplyPin` cap on `regulated`.** This is a smaller diff, but one kind would then have two laws,
   chosen by whether an optional key is present. A record that loses `supplyPin` by mistake would still
   validate and would emit 7.2 V at VIN = 5 V without any error. Not recommended.
3. **An optional `maximumSwing` cap on `railToRail`** {highPin VIN, lowPin PGND, maximumSwing 7.2}. This
   matches the sheet's wording ("Maximum Drive Voltage Swing"), but it has the same absent-key problem as
   option 2, on the most common kind. Not recommended.

## Change (CTAS only, option 1)

`$defs/gateDrive/properties/outputLevels/oneOf` gains a fourth branch:

```json
{ "additionalProperties": false, "required": [ "kind", "supplyPin", "referencePin", "level", "onLevel" ],
  "properties": {
    "kind": { "const": "regulatedCappedBySupply" },
    "supplyPin":    { "description": "Name of the part pin whose voltage the high level follows below the cap, as in datasheetInfo.pins[].name.", "type": "string", "minLength": 1 },
    "referencePin": { "description": "Name of the part pin the level and the low output are measured from, as in datasheetInfo.pins[].name.", "type": "string", "minLength": 1 },
    "level": { "$ref": "https://psma.com/peas/utils.json#/$defs/dimensionWithTolerance" },
    "onLevel": { "$ref": "#/$defs/gateDriveOnLevel" } } }
```

The `outputLevels` description gains: "regulatedCappedBySupply: output high = referencePin + min(supplyPin −
referencePin, level), low = referencePin (LM3478 VDR = VIN below 7.2 V, else 7.2 V)."

`referencePin` is **required**, and no default pin is ever inferred. When the sheet names no reference (as
here), the provenance entry's `verificationMethod` says what the pin rests on. For LM3478: "reference pin not
named in the sheet; PGND read from the 6.2 block diagram, where the driver's return is drawn to PGND".

No PEAS change. `docs/schema.md` gets the line next to the other three kinds, and README gets no snippet
(it shows none for outputLevels).

## validate.py

- `pin_problems` already checks `supplyPin` and `referencePin` against `pins[]` (the key loop at :71), so the
  loop needs no change. The current "exactly one gate pin" rule applies here unchanged: LM3478 has `DR`
  function `gate`. That rule is revised in split-output-gate-drivers.md.
- Fragment cases (each one revert-checked): the new kind with onLevel high and low is valid. The new kind without
  `supplyPin`, without `referencePin`, without `level`, or with a stray `swing` is refused. The existing
  `for lv in (bs, rr, rg)` loop gains `rc` for the onLevel cases.
- Pin cases: `referencePin` "GND" on the LM3478-style pin list is refused. `supplyPin` equal to `referencePin`
  is refused (a new check in pin_problems: the cap would be measured against itself).

## Emitter (CTAS lowering in #2730, Kirchhoff)

`GateDriveLevels::Kind::RegulatedCappedBySupply`, with leaf ports drvSupply and drvRef (the existing roles; each
named pin gives one `pinPorts` entry):

```
H = v(drvRef) + min(v(drvSupply) - v(drvRef), level)     (level resolved, nominal first)
L = v(drvRef)
gate = L + (H - L) * x,   x = q for onLevel high, 1 - q for onLevel low
```

For LM3478: `gate = v(PGND) + min(v(VIN) - v(PGND), 7.2) * q`. ngspice B-sources have `min()`. The corner sits
on the supply, which changes slowly, and not inside a loop, so the chattering seen on the EA clamp (#2730
progress, t2730b) is not expected here. If it shows up anyway, it is reported, and no smoothing constant is
invented.

Typed errors (`CtasConversionReason`, never message text):
- `MissingDatasheetField` naming `...gateDrive.outputLevels.{supplyPin|referencePin|level|onLevel}` (a record
  that bypassed the schema), or `datasheetInfo.pins` when it is absent;
- `InvalidDatasheetValue` for a named pin not in pins[], `supplyPin == referencePin`, or `level` ≤ 0;
- `Unsupported` for an unknown kind (unchanged).

Below UVLO the sheet's DR is 0 (Fig. 5-6). That is `electrical.uvlo`'s job, not this kind's.

## Data, if approved (manifest, not applied)

LM3478 (controllers.ndjson line 1292), `controller.manufacturerInfo.datasheetInfo.electrical.gateDrive`, old
`null`:

```json
{ "outputLevels": { "kind": "regulatedCappedBySupply", "supplyPin": "VIN", "referencePin": "PGND",
                    "level": { "nominal": 7.2 }, "onLevel": "high" } }
```

The provenance is SNVS085Y p.5 and p.6 note (1) for the level, p.11 for the polarity and p.12 for the reference
pin, with the reading stated as above. Only `nominal` is set, because only a typical value is printed.
LM3478Q-Q1 (line 1293) has its own sheet and is checked separately. The driver resistances RDS1 16 Ω and
RDS2 4.5 Ω have no field today (see split-output-gate-drivers.md).

**Lost premise to report, not repair:** the #2730 Kirchhoff test fixture `lm3478_part()` (test_abt2730.cpp,
ABT2730_PROGRESS.md :163, :217) uses `railToRail {VIN, PGND}` as a TEST INPUT. Against this sheet that is wrong
above VIN = 7.2 V. Changing the fixture needs Alf's yes.

## Open choices for Alf

1. Option 1 (new kind, recommended), option 2 (optional cap on `regulated`) or option 3 (optional cap on
   `railToRail`).
2. LM3478's `referencePin`: **PGND** (recommended; the block diagram draws the driver return to PGND, recorded
   as a reading), **AGND** (the pin the EA levels use; the sheet ties AGND and PGND at the IC, so it simulates
   the same when they are tied), or **leave LM3478 without outputLevels** until a sheet or TI says so
   (Kirchhoff keeps refusing LM3478 designs with MissingBehavioralField / no drive levels).
3. Whether to add a schema enum recording that a pin was read rather than printed (for example
   `referencePinEvidence: printed | readFromBlockDiagram`). Not recommended: provenance already carries it, and
   no consumer would branch on it.
