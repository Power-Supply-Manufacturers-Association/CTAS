#!/usr/bin/env python3
"""Validate CTAS schemas + examples against the PSMA cross-repo registry.

Four gates:
  1. every CTAS schema meta-validates AND every $ref it contains resolves
     (this catches dangling refs such as the historical PEAS
     controller.json -> datasheetInfoBusiness, which had no definition);
  2. each examples/*.json validates against CTAS.json;
  3. each example is also a valid PEAS document (the `controller` branch);
  4. fragment cases: the oscillator / gate-driver input / quasiResonant / part-vs-behavioural rules accept and
     refuse what they should;
  5. pin cross-check: currentSense.pin, oscillator.programmingPin, ramp.inputPin, the gateDrive.outputLevels pins and
     the errorAmplifier.outputLevels referencePins name a pin of the part, and a part stating gateDrive.outputLevels
     has exactly one pin with function "gate" (the pin the emitter drives). Run over the examples and over synthetic
     cases that must pass / fail.
"""
import glob
import json
import os
import sys

from jsonschema import Draft202012Validator
from referencing import Registry, Resource
from referencing.exceptions import Unresolvable

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PSMA = os.path.dirname(HERE)


def load_all():
    resources = []
    for repo in ("PEAS", "MAS", "CAS", "SAS", "RAS", "CONAS", "CTAS", "AAS", "TDAS", "EMAS", "TMAS", "FAS", "RFAS", "TAS", "CIAS", "COAS"):
        pat = os.path.join(PSMA, repo, "schemas", "**", "*.json")
        for f in glob.glob(pat, recursive=True):
            try:
                doc = json.load(open(f))
            except (json.JSONDecodeError, OSError):
                continue
            if "$id" in doc:
                resources.append((doc["$id"], Resource.from_contents(doc)))
    return Registry().with_resources(resources)


def iter_refs(node):
    """Yield every $ref string anywhere in a schema document."""
    if isinstance(node, dict):
        for k, v in node.items():
            if k == "$ref" and isinstance(v, str):
                yield v
            else:
                yield from iter_refs(v)
    elif isinstance(node, list):
        for item in node:
            yield from iter_refs(item)


def pin_problems(c):
    """Pin rules the schema cannot express, for one controller payload. Returns a list of problem strings."""
    dsi = c.get("manufacturerInfo", {}).get("datasheetInfo", {})
    pins = dsi.get("pins", [])
    names = {p.get("name") for p in pins}
    el = dsi.get("electrical", {})
    wanted = []
    cs = c.get("behavioral", {}).get("currentSense")
    if cs:
        wanted.append(("behavioral.currentSense.pin", cs["pin"]))
    osc = el.get("oscillator", {})
    if "programmingPin" in osc:
        wanted.append(("electrical.oscillator.programmingPin", osc["programmingPin"]))
    lv = el.get("gateDrive", {}).get("outputLevels", {})
    for k in ("highPin", "lowPin", "supplyPin", "referencePin"):
        if k in lv:
            wanted.append((f"electrical.gateDrive.outputLevels.{k}", lv[k]))
    for side, v in el.get("errorAmplifier", {}).get("outputLevels", {}).items():
        if "referencePin" in v:
            wanted.append((f"electrical.errorAmplifier.outputLevels.{side}.referencePin", v["referencePin"]))
    rp = c.get("behavioral", {}).get("ramp", {})
    if "inputPin" in rp:
        wanted.append(("behavioral.ramp.inputPin", rp["inputPin"]))
    problems = [f"{where} = {pin!r} is not in datasheetInfo.pins[].name" for where, pin in wanted if pin not in names]
    if lv:
        gates = [p.get("name") for p in pins if p.get("function") == "gate"]
        if len(gates) != 1:
            problems.append(f"electrical.gateDrive.outputLevels needs exactly one pin with function 'gate', found {gates}")
    return problems


def main():
    registry = load_all()
    errors = 0

    # 1. meta-validate + resolve every $ref
    for f in sorted(glob.glob(os.path.join(HERE, "schemas", "**", "*.json"), recursive=True)):
        doc = json.load(open(f))
        rel = os.path.relpath(f, HERE)
        try:
            Draft202012Validator.check_schema(doc)
        except Exception as exc:
            errors += 1
            print(f"\nMETA-SCHEMA FAIL {rel}: {exc}")
            continue
        base = doc.get("$id")
        resolver = registry.resolver(base_uri=base or "")
        bad = []
        for ref in set(iter_refs(doc)):
            try:
                resolver.lookup(ref)
            except Unresolvable as exc:
                bad.append((ref, str(exc)))
        if bad:
            errors += len(bad)
            print(f"\nUNRESOLVED $ref in {rel}:")
            for ref, msg in bad:
                print(f"    {ref}")
        else:
            print(f"  schema OK: {rel}")

    # 2. examples validate against CTAS.json
    ctas = registry.get_or_retrieve("https://psma.com/ctas/CTAS.json").value.contents
    validator = Draft202012Validator(ctas, registry=registry)
    for f in sorted(glob.glob(os.path.join(HERE, "examples", "*.json"))):
        inst = json.load(open(f))
        errs = sorted(validator.iter_errors(inst), key=lambda e: list(e.path))
        if errs:
            errors += len(errs)
            print(f"\nFAIL {os.path.basename(f)}:")
            for e in errs[:20]:
                print("   ", list(e.path), "->", e.message)
        else:
            print(f"  example OK: {os.path.basename(f)}")

    # 3. citizenship — every example is also a valid PEAS document
    try:
        peas = registry.get_or_retrieve("https://psma.com/peas/peas.json").value.contents
        peas_validator = Draft202012Validator(peas, registry=registry)
        for f in sorted(glob.glob(os.path.join(HERE, "examples", "*.json"))):
            inst = json.load(open(f))
            errs = sorted(peas_validator.iter_errors(inst), key=lambda e: list(e.path))
            if errs:
                errors += len(errs)
                print(f"\nCITIZENSHIP FAIL {os.path.basename(f)}:")
                for e in errs[:20]:
                    print("   ", list(e.path), "->", e.message)
            else:
                print(f"  citizenship OK (valid PEAS): {os.path.basename(f)}")
    except Exception as exc:
        errors += 1
        print(f"\nFAIL: citizenship gate cannot run (PEAS not resolvable): {exc}")

    # 4. fragment cases for the simulation fields (Alf 2026-12-01): each must be accepted / refused.
    #    Numbers are test inputs, not part data.
    C = "https://psma.com/ctas/controller.json#/$defs/"
    cases = [
        ("oscillator", True,  {"programming": "fixed", "fixedFrequency": {"nominal": 100e3}}),
        ("oscillator", False, {"programming": "fixed"}),
        ("oscillator", False, {"programming": "fixed", "fixedFrequency": {"nominal": 1e5},
                               "frequencyCurve": {"xData": [1e4, 1e5], "yData": [5e5, 5e4]}}),
        ("oscillator", True,  {"programming": "resistor", "programmingPin": "RT",
                               "frequencyCurve": {"xLabel": "RT [ohm]", "xData": [1e4, 1e5],
                                                  "yLabel": "fSW [Hz]", "yData": [5e5, 5e4]}}),
        ("oscillator", False, {"programming": "resistor", "fixedFrequency": {"nominal": 1e5}}),
        ("oscillator", True,  {"programming": "variable"}),
        ("oscillator", False, {"programming": "variable", "programmingPin": "RT"}),
        ("oscillator", False, {"fixedFrequency": {"nominal": 1e5}}),
        ("oscillator", False, {"programming": "pll"}),
        ("gateDrive", True,  {"inputThresholdHigh": 2.2, "inputThresholdLow": 1.2, "inputLogic": "ttl"}),
        ("gateDrive", True,  {"inputThresholdHigh": 8.4, "inputThresholdLow": 3.6, "inputLogic": "vddReferenced",
                              "inputThresholdSupplyVoltage": 12}),
        ("gateDrive", False, {"inputThresholdHigh": 8.4, "inputLogic": "vddReferenced"}),
        ("gateDrive", False, {"inputThresholdHigh": -1}),
        ("gateDrive", False, {"inputLogic": "lvds"}),
        ("behavioral", True,  {"controlScheme": "quasiResonant", "currentSenseGain": 1.0,
                               "maximumFrequency": 130e3, "valleyDetectThreshold": 0.1, "blankingTime": 4e-7}),
        ("behavioral", False, {"controlScheme": "quasiResonant", "currentSenseGain": 1.0,
                               "valleyDetectThreshold": 0.1}),
        ("behavioral", False, {"controlScheme": "quasiResonant", "currentSenseGain": 1.0, "maximumFrequency": 1e5,
                               "valleyDetectThreshold": 0.1, "switchingFrequency": 1e5}),
        # Alf 2026-12-01: design values come from the circuit. Behavioural form vs part form.
        ("behavioral", True,  {"controlScheme": "peakCurrentMode", "switchingFrequency": 1e5, "currentSenseGain": 0.5}),
        ("behavioral", True,  {"controlScheme": "peakCurrentMode", "currentSense": {"pin": "ISEN", "internalGain": 1}}),
        ("behavioral", False, {"controlScheme": "peakCurrentMode", "currentSense": {"pin": "ISEN", "internalGain": 1},
                               "currentSenseGain": 0.5}),
        ("behavioral", False, {"controlScheme": "peakCurrentMode", "currentSense": {"pin": "ISEN", "internalGain": 1},
                               "switchingFrequency": 1e5}),
        ("behavioral", False, {"controlScheme": "peakCurrentMode", "switchingFrequency": 1e5}),
        ("behavioral", False, {"controlScheme": "peakCurrentMode", "currentSense": {"pin": "ISEN"}}),
        ("behavioral", True,  {"controlScheme": "quasiResonant", "currentSense": {"pin": "CS", "internalGain": 1},
                               "maximumFrequency": 130e3, "valleyDetectThreshold": 0.35}),
        ("behavioral", True,  {"controlScheme": "pfcAverageCurrentMode", "currentSense": {"pin": "ISNS", "internalGain": 2.5}}),
        ("behavioral", False, {"controlScheme": "voltageModePWM", "switchingFrequency": 1e5, "rampAmplitude": 1,
                               "currentSense": {"pin": "CS", "internalGain": 1}}),
    ]
    # whole-controller cases: the part form belongs to a catalogue part, the behavioural form to a part-less block
    part = json.load(open(os.path.join(HERE, "examples", "ucc256301-llc-resonant.json")))
    part = {"manufacturerInfo": part.get("controller", part)["manufacturerInfo"]}
    pcm_b = {"controlScheme": "peakCurrentMode", "switchingFrequency": 1e5, "currentSenseGain": 0.5}
    pcm_p = {"controlScheme": "peakCurrentMode", "currentSense": {"pin": "ISEN", "internalGain": 1}}
    cases += [
        ("@root", True,  {"behavioral": pcm_b}),
        ("@root", False, {"behavioral": pcm_p}),
        ("@root", True,  {**part, "behavioral": pcm_p}),
        ("@root", False, {**part, "behavioral": pcm_b}),
        # 2026-12-02 (Alf): voltageModePWM part form + oscillator.frequencyEquation
        ("@root", False, {**part, "behavioral": {"controlScheme": "voltageModePWM", "switchingFrequency": 1e5, "rampAmplitude": 1}}),
        ("@root", True,  {**part, "behavioral": {"controlScheme": "voltageModePWM",
                                                 "ramp": {"kind": "inputFeedForward", "fractionOfInput": 0.1, "inputPin": "VDD"}}}),
        ("@root", True,  {"behavioral": {"controlScheme": "voltageModePWM", "switchingFrequency": 1e5, "rampAmplitude": 1}}),
        ("@root", False, {"behavioral": {"controlScheme": "voltageModePWM", "ramp": {"kind": "fixed", "amplitude": 1.8}}}),
    ]
    cases += [
        ("behavioral", True,  {"controlScheme": "voltageModePWM", "ramp": {"kind": "fixed", "amplitude": 1.8}}),
        ("behavioral", False, {"controlScheme": "voltageModePWM", "ramp": {"kind": "fixed", "amplitude": 1.8},
                               "switchingFrequency": 1e5}),
        ("behavioral", False, {"controlScheme": "voltageModePWM", "ramp": {"kind": "inputFeedForward", "fractionOfInput": 0.1}}),
        ("behavioral", False, {"controlScheme": "voltageModePWM", "switchingFrequency": 1e5}),
        ("oscillator", True,  {"programming": "resistorCapacitor", "programmingPin": "RC",
                               "frequencyEquation": {"form": "inverseRC", "k": 0.105,
                                                     "validRange": {"minimum": 35e3, "maximum": 500e3}}}),
        ("oscillator", True,  {"programming": "resistor", "frequencyEquation": {"form": "powerR", "k": 2.5e10, "n": 1.04,
                                                                                "validRange": {"minimum": 1e5, "maximum": 1e6}}}),
        ("oscillator", False, {"programming": "resistor", "frequencyEquation": {"form": "inverseRC", "k": 0.105,
                                                                                "validRange": {"minimum": 1e5, "maximum": 1e6}}}),
        ("oscillator", False, {"programming": "resistorCapacitor", "frequencyEquation": {"form": "inverseRC", "k": 0.105}}),
        ("oscillator", False, {"programming": "resistorCapacitor", "frequencyEquation": {"form": "polynomial", "k": 1,
                                                                                         "validRange": {"minimum": 1, "maximum": 2}}}),
        ("oscillator", False, {"programming": "fixed", "fixedFrequency": {"nominal": 1e5},
                               "frequencyEquation": {"form": "inverseR", "k": 1e10, "validRange": {"minimum": 1, "maximum": 2}}}),
    ]
    # 2026-12-02 (Alf): gate-drive output levels relative to the part's pins, with the on-level (polarity)
    bs = {"kind": "belowSupply", "supplyPin": "VDD", "swing": {"minimum": 6, "nominal": 8, "maximum": 10}}
    rr = {"kind": "railToRail", "highPin": "VDD", "lowPin": "GND"}
    rg = {"kind": "regulated", "referencePin": "GND", "level": {"nominal": 12}}
    cases += [
        ("gateDrive", True,  {"outputLevels": {**bs, "onLevel": "low"}}),
        ("gateDrive", True,  {"outputLevels": {**rr, "onLevel": "high"}}),
        ("gateDrive", True,  {"outputLevels": {**rg, "onLevel": "high"}}),
        ("gateDrive", False, {"outputLevels": {"kind": "belowSupply", "supplyPin": "VDD", "onLevel": "low"}}),
        ("gateDrive", False, {"outputLevels": {**rr, "swing": {"nominal": 8}, "onLevel": "high"}}),
    ]
    for lv in (bs, rr, rg):
        cases += [
            ("gateDrive", True,  {"outputLevels": {**lv, "onLevel": "high"}}),
            ("gateDrive", True,  {"outputLevels": {**lv, "onLevel": "low"}}),
            ("gateDrive", False, {"outputLevels": dict(lv)}),                       # onLevel missing
            ("gateDrive", False, {"outputLevels": {**lv, "onLevel": "active"}}),    # onLevel outside the enum
            ("gateDrive", False, {"outputLevels": {**lv, "onLevel": True}}),
        ]
    # 2026-12-02 (Alf): error-amplifier output levels (at least one side; each {referencePin, level})
    hi = {"referencePin": "AGND", "level": {"minimum": 1.8, "nominal": 2.2, "maximum": 2.4}}
    lo = {"referencePin": "AGND", "level": {"minimum": 0.2, "nominal": 0.56, "maximum": 1.0}}
    cases += [
        ("errorAmplifier", True,  {"type": "transconductance", "outputLevels": {"high": hi, "low": lo}}),
        ("errorAmplifier", True,  {"outputLevels": {"high": hi}}),
        ("errorAmplifier", True,  {"outputLevels": {"low": lo}}),
        ("errorAmplifier", True,  {"outputLevels": {"high": {"referencePin": "VREF", "level": {"nominal": -1.2}}, "low": lo}}),
        ("errorAmplifier", False, {"outputLevels": {}}),                                      # neither side
        ("errorAmplifier", False, {"outputLevels": {"high": hi, "clamp": hi}}),               # unknown key
        ("errorAmplifier", False, {"outputLevels": {"high": {**hi, "unit": "V"}}}),           # unknown key in a side
        ("errorAmplifier", False, {"outputLevels": {"high": {"level": {"nominal": 2.2}}}}),   # no referencePin
        ("errorAmplifier", False, {"outputLevels": {"low": {"referencePin": "AGND"}}}),       # no level
        ("errorAmplifier", False, {"outputLevels": {"high": {"referencePin": "", "level": {"nominal": 2.2}}}}),
        ("errorAmplifier", False, {"outputLevels": {"high": {"referencePin": "AGND", "level": 2.2}}}),
    ]
    gd_part = json.loads(json.dumps(part))
    gd_part["manufacturerInfo"]["datasheetInfo"]["electrical"]["gateDrive"]["outputLevels"] = {"kind": "railToRail", "highPin": "HB", "lowPin": "HV", "onLevel": "high"}
    cases += [
        ("@root", False, {**gd_part, "behavioral": {"controlScheme": "voltageModePWM", "ramp": {"kind": "fixed", "amplitude": 1.8}, "driveHigh": 12, "driveLow": 0}}),
        ("@root", True,  {**gd_part, "behavioral": {"controlScheme": "voltageModePWM", "ramp": {"kind": "fixed", "amplitude": 1.8}}}),
        ("@root", True,  {**part, "behavioral": {"controlScheme": "voltageModePWM", "ramp": {"kind": "fixed", "amplitude": 1.8}, "driveHigh": 12, "driveLow": 0}}),
    ]
    for name, ok, inst in cases:
        ref = "https://psma.com/ctas/controller.json" if name == "@root" else C + name
        v = Draft202012Validator({"$ref": ref}, registry=registry)
        got = v.is_valid(inst)
        if got != ok:
            errors += 1
            print(f"\nFRAGMENT FAIL {name}: expected {'valid' if ok else 'invalid'}: {json.dumps(inst)}")
    print(f"  fragment cases: {len(cases)} run")

    # 5. pin cross-check (schema cannot express it)
    for f in sorted(glob.glob(os.path.join(HERE, "examples", "*.json"))):
        doc = json.load(open(f))
        for problem in pin_problems(doc.get("controller", doc)):
            errors += 1
            print(f"\nPIN FAIL {os.path.basename(f)}: {problem}")
    # synthetic pin cases: (expected to pass?, controller)
    def mk(pins, electrical):
        return {"manufacturerInfo": {"datasheetInfo": {"pins": pins, "electrical": electrical}}}
    pins = [{"pin": "1", "name": "VDD", "function": "vin"}, {"pin": "2", "name": "GDRV", "function": "gate"},
            {"pin": "3", "name": "AGND", "function": "agnd"}]
    gd = {"gateDrive": {"outputLevels": {**bs, "onLevel": "low"}}}
    ea = {"errorAmplifier": {"outputLevels": {"high": hi, "low": lo}}}
    pin_cases = [
        (True,  mk(pins, {**gd, **ea})),
        (False, mk(pins, {"errorAmplifier": {"outputLevels": {"high": hi, "low": {**lo, "referencePin": "GND"}}}})),
        (False, mk(pins, {"errorAmplifier": {"outputLevels": {"high": {**hi, "referencePin": "VREF"}}}})),
        (False, mk(pins, {"gateDrive": {"outputLevels": {**bs, "supplyPin": "VCC", "onLevel": "low"}}})),
        (False, mk([p for p in pins if p["function"] != "gate"], gd)),                             # no gate pin
        (False, mk(pins + [{"pin": "4", "name": "GDRV2", "function": "gate"}], gd)),               # two gate pins
        (True,  mk(pins + [{"pin": "4", "name": "GDRV2", "function": "gate"}], ea)),               # no outputLevels: no gate rule
    ]
    for ok, c in pin_cases:
        got = not pin_problems(c)
        if got != ok:
            errors += 1
            print(f"\nPIN CASE FAIL: expected {'pass' if ok else 'refusal'}: {json.dumps(c)}")
    print(f"  pin cases: {len(pin_cases)} run")

    print("\n" + ("PASS" if errors == 0 else f"FAIL ({errors} errors)"))
    sys.exit(1 if errors else 0)


if __name__ == "__main__":
    main()
