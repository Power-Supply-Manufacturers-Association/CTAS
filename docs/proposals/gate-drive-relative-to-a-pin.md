# Proposal: a catalogue controller's gate-drive levels are stated relative to its own pins

Status: APPROVED by Alf 2026-12-02 (as drafted); implemented in schemas/controller.json.
Context: ABT #2730. PMP7207's controller TPS40200 drives a P-channel FET. Its datasheet (SLUS659G) gives
the drive as a swing BELOW the supply: "VGATE = (VDD – VGDRV), for 12 < VDD < 52: 6 / 8 / 10 V"; the
block diagram says "GDRV voltage swing limited to (VIN–8V)". The CTAS lowerings need absolute
`behavioral.driveHigh` / `driveLow` (V). On a part those are design values: they depend on the design's
supply voltage. So a catalogue part cannot state them, and Kirchhoff refuses PMP7207 with
MissingBehavioralField(driveHigh).

The same applies to N-channel drivers. Their output high is the VCC/VDD pin voltage, which the design
chooses (UCC27531: 10–32 V).

## Change (CTAS only)

1. `electrical.gateDrive.outputLevels`, the printed relation of the drive output to the part's pins:
   - `{ "kind": "railToRail", "highPin": "VDD", "lowPin": "GND" }`: output swings between the voltages of
     two of the part's pins (most N-channel drivers and controllers).
   - `{ "kind": "belowSupply", "supplyPin": "VDD", "swing": <dimensionWithTolerance V> }`: high = supply
     pin, low = supply − swing, as printed (TPS40200: VDD, 6/8/10 V).
   - `{ "kind": "regulated", "referencePin": "GND", "level": <dimensionWithTolerance V> }`: the output high
     is an internally regulated level above a pin (e.g. "gate drive clamped at 12 V").
   Pin names refer to `datasheetInfo.pins[].name`; validate.py cross-checks them.
2. Part form: when a catalogue part's `electrical.gateDrive.outputLevels` is present, its `behavioral`
   block may NOT carry `driveHigh` / `driveLow`. Those are design values, and the simulator derives them
   from the circuit's pin voltages at run time. A part-less behavioural block keeps `driveHigh` /
   `driveLow` unchanged.

No PEAS change; no other family affected.

## Emitter (Kirchhoff, ABT #2730)

The gate latch's output rails become behavioural sources:
- `railToRail`: v(highPin) / v(lowPin);
- `belowSupply`: v(supplyPin) and v(supplyPin) − swing (nominal through the resolver);
- `regulated`: v(referencePin) + level.
The drive then follows the real supply, including start-up and droop, instead of a frozen number. A
missing pin or field throws a typed error.

## Data, if approved

TPS40200: `belowSupply`, VDD, 6/8/10 V. LM3478 (DR pin, N-channel, swings VIN to PGND per its sheet)
and UCC27531 are filled from their sheets in the same pass.
