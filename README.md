# CTAS — Controller Agnostic Structure

Vendor-neutral JSON Schema (draft 2020-12) data model for power-electronics **control ICs**, part of the OpenConverters / PEAS family. A CTAS document is `{ inputs, controller, outputs }` and is also a valid PEAS document.

CTAS covers the whole control-IC space with **one** agnostic schema, discriminated internally on `controller.manufacturerInfo.datasheetInfo.function.category`:

| Category | Examples |
| --- | --- |
| `pwmController` | UC384x, TPS40210, NCP1250, ICE5 |
| `multiphaseController` | TPS53679, ISL68137 |
| `llcController` | UCC256301, NCP1399, L6599A |
| `pfcController` | UCC28180, NCP1612, L6562A |
| `dualPwmController` / `phaseShiftController` | UCC28950, LM5045 |
| `syncRectifierController` | UCC24612, NCP4305 |
| `gateDriver` | UCC27517, UCC21520, UCC5320, ADuM4135 |
| `digitalController` | ADP1055, UCD3138, XDPP1100 |
| `secondaryFeedbackController` / `optocouplerFeedback` | UCC24650, opto loops |
| `shuntRegulator` | TL431, TLV431 |
| `voltageReference` | LM4040, REF5025 |
| `linearRegulator` | LT3045, TPS7A47, TLV757P, NCP1117 |
| `batteryCharger` | MAX17415, BQ24610 |
| `currentSenseAmplifier` | INA240, INA181 (non-isolated shunt amps) |
| `isolatedAmplifier` | **deprecated** (0 rows; removal at the next major) — isolated amps / modulators (AMC1301, AMC1306) are AAS `differenceAmplifier` / `adc` with `electrical.isolation` |
| `hotSwapController` / `eFuse` / `loadSwitch` | LM5066, TPS25940, TPS22918 |
| `supervisor` | TPS3700, UCD9090, ADM1266 (sequencer / voltage-monitor / watchdog) |
| `ledDriver` | TPS92515 (buck LED driver: regulated LED current, analog / PWM / shunt-FET dimming) |
| `chargePump` | TPS60403-Q1, LM2662, REG710 (switched-capacitor DC/DC: conversion ratio instead of an inductor) |
| `idealDiodeController` | LM74700-Q1, LM5050 (ideal-diode / ORing pass-FET controllers) |
| `highSideSwitch` | BTS7008, TPS1H100 (protected high-side power switch: integrated FET, current limit, sense output) |
| `powerMux` | TPS2121, TPS2116 (selects one of several input rails) |
| `powerStage` | CSD95490, LMG3422, ZSPM9060 (DrMOS / Si or GaN driver + FETs, PWM-input) |
| `pmic` | TPS65218, TPS6594-Q1 (multi-rail power-management IC; rails in `electrical.rails[]`) |
| `motorDriver` | DRV8871, DRV8889-Q1, DRV8323 (brushed-DC / stepper / BLDC / solenoid drivers and pre-drivers) |
| `wirelessPowerController` | P9415-R, P9242-R (inductive wireless-power receiver / transmitter) |
| `poePdController` | TPS23753A, TPS2373, TPS2378 (Power over Ethernet powered-device interface, with or without an on-die DC/DC controller) |
| `poePseController` | TPS23861 (Power over Ethernet power-sourcing equipment: detects, classifies and powers PD ports) |
| `usbChargePortController` | TPS2513, TPS2514 (USB dedicated-charging-port data-line signatures) |

The trick that keeps the field count low without losing coverage: the parametric core (`function` + the common `electrical` scalars) is shared across every category, and the category-specific data lives in **optional, closed capability sub-objects** under `electrical` (`currentMode`, `gateDrive`, `uvlo[]`, `isolation`, `senseAmplifier`, `shuntReference`, `voltageReference`, `linearRegulator`, `hotSwap`, `syncRectifier`, `burstMode`, `pfc`, `loadLine`, `synchronization`, `integratedPowerStage`, `ledDriver`, `chargePump`, `idealDiode`, `rails[]`, `motorDriver`, `wirelessPower`, `poePd`, `poePse`, `usbChargePort`, `batteryCharger`, `supervisor`). A TL431 carries `shuntReference` only; a UCC21520 carries `gateDrive` + `isolation` + `uvlo[]`; neither ever sees a field it cannot use.

A part's printed control law is `manufacturerInfo.datasheetInfo.controlLaw`, beside its other datasheet values. `controller.behavioral` is the ideal, part-less model of a law for circuit simulation; a document never carries both.

See [`docs/schema.md`](docs/schema.md) for the at-a-glance structure diagram and the full field-by-field reference.

## Repository layout

```
schemas/
  CTAS.json                top-level container: { inputs, controller, outputs }
  controller.json          the controller component (manufacturerInfo.datasheetInfo + capability sub-objects)
  utils.json               CTAS-owned enums: controllerCategory / Modulation / ConductionMode /
                           SyncRectification / Isolation / PinFunction / ProtectionKind,
                           protectionMode, telemetryChannel, packageType
  inputs.json              operatingPoints[] + designRequirements
  inputs/
    designRequirements.json the pre-librarian seed (built on PEAS designRequirementsBase)
  outputs.json             per-operating-point results (bias loss, junction temperature, selection margins)
examples/
  ucc256301-llc-resonant.json       hybrid-hysteretic LLC controller, both tiers
  ucc28710-primary-side-regulated-flyback.json primary-side-regulated valley-switching flyback controller (controlLaw.primarySideRegulated)
  ucc21520-isolated-gate-driver.json reinforced dual gate driver (isolation + dual UVLO)
  tlv75733p-ldo.json                 1 A fixed-output LDO (the linearRegulator capability sub-object)
  l7908cv-negative-fixed-regulator.json -8 V fixed negative regulator (signed output voltage)
  adp7182-negative-adjustable-ldo.json -1.22 V to -27 V adjustable negative LDO (signed ranges in numeric order)
  fan2106-buck-two-input-rails.json  buck regulator with a power input beside VCC, printed bands, trip levels as a fraction of VOUT
  ncv8152-dual-output-ldo.json       dual-output LDO (linearRegulator.outputs[], line / load regulation rows, thermal.byPackage)
  fpf1038-load-switch.json           load switch (hotSwap.onResistancePoints[] with conditions, continuousCurrent)
  tps60403-q1-charge-pump-inverter.json 60 mA unregulated inverting charge pump (the chargePump capability sub-object)
  tps23753a-poe-pd-flyback.json      IEEE 802.3at Type 1 PoE PD with an on-die flyback controller (the poePd capability sub-object)
  tps2513-usb-charge-port.json       two-port USB dedicated-charging-port controller (the usbChargePort capability sub-object)
  lmg3624-gan-power-stage.json       700 V GaN FET + driver power stage (integratedPowerStage switch with inputPin and semiconductorRef)
  lmg2610-acf-half-bridge.json       650 V GaN half bridge for active-clamp flyback (main + clamp switches, per-switch SAS die link)
  lm5161-q1-cot-fpwm-ripple.json     constant-on-time buck whose FPWM pin selects the ripple source; printed on-time points
  lm5140-q1-fixed-pin-selected.json  dual buck controller, OSC pin selects one of two fixed frequencies
  tps62903-smartconfig.json          COT buck whose MODE/S-CONF strap selects one of 16 printed rows (configurationPins, AEE law)
docs/
  schema.md                structure diagram + field reference
scripts/
  validate.py              meta-validates schemas, resolves EVERY cross-ref, validates examples + PEAS citizenship
```

## Relationship to PEAS and the other Agnostic Structures

CTAS reuses the PEAS shared primitives (`dimensionWithTolerance`, `manufacturerInfo`, `distributorInfo`, `substituteInfo`, `datasheetInfoPartBase`, `datasheetInfoMechanical`, `datasheetInfoThermal`, `complianceTarget`, `designRequirementsBase`, `topology`, `connectionType`, `market`, `outputBase`) by absolute `$id` URI — it is **not** self-contained the way MAS is. It **owns** the controller-family vocabularies in its own `utils.json`, because no other component family uses them (the CONAS pattern). Cross-repo `$ref`s resolve by absolute `$id` against the sibling repos checked out alongside this one (PEAS in particular).

The `controller` branch used to live inline in PEAS (`PEAS/schemas/controller.json`); it was extracted into this repo. PEAS now references `https://psma.com/ctas/controller.json` for the `controller` discriminator and `https://psma.com/ctas/inputs/designRequirements.json` for its design-requirements seed. The controller-family enums and `packageType`/`protectionMode`/`telemetryChannel` moved from `PEAS/schemas/utils.json` into `CTAS/schemas/utils.json` (no other family referenced them).

## Validate

```bash
pip install jsonschema referencing
python3 scripts/validate.py
```

Runs three gates: every schema meta-validates and **every** `$ref` resolves (this is stricter than a plain instance check — it catches dangling refs); each `examples/*.json` validates against `CTAS.json`; and each example is confirmed to be a valid **PEAS** document (the `controller` branch).

## License

MIT, see [LICENSE](LICENSE) (`$comment: SPDX-License-Identifier: MIT` on every schema).
