# Proposal: which gate-drive level is "on" (the polarity of `gateDrive.outputLevels`)

Status: APPROVED by Alf 2026-12-02 (as drafted); implemented in schemas/controller.json.
Decision: option 2, `onLevel` required on every kind, not pinned per kind.
Context: ABT #2730, follow-up to the approved gate-drive-relative-to-a-pin.md (CTAS 404684e).
`electrical.gateDrive.outputLevels` (railToRail / belowSupply / regulated) states the two levels of the
drive output against the part's pins. It does not state which of the two turns the switch on. The
approved emitter rule maps the scheme's "on" state (latch / comparator high, q = 1) to the HIGH level.
The #2730 lowering implements that (`CTAS/src/CtasConverter.hpp:79-84` in the #2730 worktree):

```
belowSupply {supplyPin, swing}    gate = v(drvSupply) - swing * (1 - q)
```

TPS40200 is belowSupply and drives a P-channel FET. SLUS659G p.11, 7.3.1: "The output driver sinking
current is approximately 200 mA and is designed to drive P-channel power FETs. When the driver pulls the
gate charge of the FET it is controlling to 8 V, the drive current folds back". Its "on" is the LOW level,
VDD - 8 V. With the rule above, the gate sits at VDD (FET off) whenever the scheme commands on, so
TPS40200's drive is inverted. The #2730 test fixes that inverted equation as expected
(`test_ctas_datasheet.cpp` :677, `V=V(drvSupply,0)-(8)*(1-V(gateLogic,0))`).

## Options

1. **Fixed per kind** (belowSupply = low is on, railToRail / regulated = high is on). The draft does NOT
   recommend this. The kind describes where the levels are. It does not say what the driven switch is. A
   rail-to-rail output can drive a P-FET: a controller whose output swings VIN-to-GND driving a high-side
   P-FET is on when low. Fixing it per kind would hide that, and a wrong guess shows up only as a
   simulation that will not switch.
2. **A required `onLevel` enum on every kind** (recommended). The record states what the sheet says, and
   there is no default.

## Change (CTAS only)

Each `outputLevels` branch gets a required `onLevel`:

```json
{ "kind": "belowSupply", "supplyPin": "VDD", "swing": { "minimum": 6, "nominal": 8, "maximum": 10 },
  "onLevel": "low" }
{ "kind": "railToRail", "highPin": "VDD", "lowPin": "GND", "onLevel": "high" }
{ "kind": "regulated",  "referencePin": "GND", "level": { "nominal": 12 }, "onLevel": "high" }
```

- `onLevel`: `enum ["high", "low"]`, in `required` on all three branches. It is the output level while
  the controller commands its switch ON (the PWM on-time, i.e. the duty fraction). The branches stay
  closed (`additionalProperties: false`) and keep the pinned `kind` const.
- Description text: "Which of the two output levels turns the driven switch on, as the sheet states it
  (e.g. 'designed to drive P-channel FETs' -> low). For a driver IC this is the controller's on-command;
  an inverting INPUT stage is a separate property and is not expressed here."
- This is not `gateDrive.channelConfiguration` (singleLow / singleHigh / ...). That field says low-side
  or high-side placement. It does not say polarity, and nothing is inferred from it.
- The approved part-form rule is unchanged: a part with outputLevels carries no driveHigh / driveLow.

## validate.py cross-check

- Fragment cases: each kind with `onLevel` high and low is valid; each kind without `onLevel` is refused;
  `onLevel: "active"` is refused. The existing five outputLevels fragment cases (validate.py :197-201)
  and the two `gd_part` root cases (:204-208) gain `onLevel`. Each new case is revert-checked.
- Pin cross-check (validate.py :233-236, today over `examples/` only): unchanged for pins. Added: a part
  that states `outputLevels` must have exactly one pin with `function: "gate"` in pins[], because the
  emitter drives that pin. TPS40200 has it (`GDRV`, function gate).
- validate.py does not judge whether `onLevel` matches the sheet. That is datasheet evidence, recorded in
  provenance with the sentence it rests on in `verificationMethod`.

## Emitter (CTAS lowering, inside ABT #2730)

With q = 1 for the scheme's on-state:
- `onLevel: high`: gate = L + (H - L) * q, where H and L are the kind's high and low levels.
- `onLevel: low`: gate = H - (H - L) * q.

For TPS40200: gate = v(VDD) - 8 * q. The gate is pulled to VDD - 8 V during the on-time and released to
VDD for the rest of the period. Typed errors: `MissingDatasheetField` naming
`...gateDrive.outputLevels.onLevel` (a record that bypassed the schema), and `Unsupported` for a value
outside the enum. The #2730 test at :677 changes its expected string to `V(drvSupply,0)-(8)*V(gateLogic,0)`
and gets an onLevel-high case per kind.

## Migration of existing data

- `TAS/data/controllers.ndjson`: `grep -c outputLevels` = **0**. No catalogue row carries outputLevels
  yet. The TPS40200 row (line 1879) has no `gateDrive` at all: the approved 404684e data pass has not
  landed. Nothing to migrate. TPS40200 is written once, with `onLevel: "low"`.
- `CTAS/examples/`: no example carries outputLevels. Only the validate.py fragment cases above.
- #2730 worktree (`PSMA/.wt-abt2730/new/CTAS`, uncommitted): its `CtasConverter.{hpp,cpp}`, its test
  fixtures (`tps40200_levels()`, the railToRail / regulated inputs) and its copy of `controller.json` are
  updated in the same pass. LM3478 (DR, N-channel, VIN to PGND per SNVS085Y) and UCC27531 are written
  with `onLevel: "high"` when their outputLevels land.

## Open choice for Alf

Recommended: option 2, `onLevel` required on every kind. The alternative is option 2 plus a schema pin
`belowSupply -> onLevel const "low"`. No belowSupply/high part is known today, so this would catch a slip
in the TPS40200-type case. It would also have to be relaxed (a schema change) the first time a sheet shows
otherwise.
