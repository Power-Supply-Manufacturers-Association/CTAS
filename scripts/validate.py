#!/usr/bin/env python3
"""Validate CTAS schemas + examples against the PSMA cross-repo registry.

Four gates:
  1. every CTAS schema meta-validates AND every $ref it contains resolves
     (this catches dangling refs such as the historical PEAS
     controller.json -> datasheetInfoBusiness, which had no definition);
  2. each examples/*.json validates against CTAS.json;
  3. each example is also a valid PEAS document (the `controller` branch);
  4. fragment cases: the oscillator / gate-driver input / quasiResonant / part-vs-ideal-model rules accept and
     refuse what they should;
  5. pin cross-check: currentSense.pin, currentSense.rampPin, oscillator.programmingPin, ramp.inputPin, the gateDrive.outputLevels pins and
     the errorAmplifier.outputLevels referencePins name a pin of the part; every gateDrive.outputLevels output pin has
     a gate-drive role (GATE_DRIVE_ROLES), sourcePin != sinkPin, no pin is the output of two entries, a capped
     supplyPin != referencePin, and a gateDriver's entries do not share an inputPin (2026-12-03). Run over the
     examples and over synthetic cases that must pass / fail;
  6. integrated switches (ABT #3541): integratedPowerStage.switchCount == len(switches); exactly one main and at most
     one synchronous switch per regulation channel; converterChannel present on every switch when
     function.channelCount > 1 and within 1..channelCount; drainPin / sourcePin / onTimeLaw / offTimeLaw / fixedOutput
     pins name a pin of the part (part of pin_problems).
  7. four-switch buck-boost (ABT #3543): every pin the fourSwitchBuckBoost law, the slopeCompensation ramp and the
     softStart / averageCurrentLimit / biasRegulator / modePin / enable / frequencyDither / bootstrapChargePump blocks name
     is a pin of the part; bootstrapChargePump.regulation[] ascends by switchNodeVoltage and each enabledBy names a block the
     record carries (enable, uvlo[] side input, disconnectSwitchGate.gateSourceDetection); each
     gateOutputs pin is the output.pin of exactly one gateDrive.outputLevels entry and the four are distinct;
     modePin.levels[] ascend by fromVoltage; frequencyDither upperThreshold > lowerThreshold; a programmedByResistor,
     currentRampByResistor or pinCurrentPerCycle ramp never has slopeCompensation.source internal (Alf rulings 230, 235); a
     pinCurrentPerCycle ramp's pin is never controlLaw.currentSense.pin (Alf ruling 235) (fbb_problems).
  8. COMP / CTL to the PWM comparator (2026-12-10 ruling): electrical.controlInput {pin, offset?, gain?} accepted and
     refused as it should (closed, gain > 0, dimensionWithTolerance values), a fourSwitchBuckBoost part must state it with
     offset and gain (it replaced behavioral.comparatorOffset), controlInput.pin names a pin of the part; oscillator forms
     inverseROffset / polynomialRC; frequencyRange needs at least one bound.
  9. oscillator.frequencyAccuracy (2026-12-12 ruling): closed, frequency and conditions (R_T and / or C_T) both required,
     only for a part programmed by R and / or C.
 10. primarySideRegulated (2026-12-12 ruling): every object of the branch closed, its required fields required, the
     unions pinned by kind, parts only; gateDriveOutput.single.pullUpCurrent in both forms; the pins it names are
     pins of the part, modulationLaw.points strictly ascending, startup.specialMode exit level above entry (psr_problems).
 11. one home per fact (2026-12-13 clean-up): a part's printed law is datasheetInfo.controlLaw and behavioral is the
     ideal, part-less model; the retired places (slopeRamp, modeSelect, modeStrap, gateDrive.bootstrap, brownOut,
     thetaJA / thetaJC, inverseAffineR, primarySideRegulated.leadingEdgeBlanking) are refused; new blocks output,
     shutdownCurrent, batteryCharger, supervisor.
 12. Alf ruling 216 (2026-12-22): integratedSwitch semiconductorRef may stand beside onResistancePoints and
     semiconductorDie needs semiconductorRef; role clamp (at most one per channel, peak limits only) and inputPin (a pin
     of the part, powerStage parts only); constant-on-time rippleSource selectedByModePin (logic modePin whose every
     level states its rippleSource, openLevel), onTimeLaw.printedPoints, outputOverInput with outputVoltageFrom, form
     outputOverInputAtSwitchingFrequency; fixed-only oscillator pinSelection; frequencyRange.notPrinted; frequency form
     inverseRPlusConstant.
 13. Alf ruling 218 (2026-12-23): electrical.configurationPins[] (resistor-strapped configuration tables, one row per
     printed strap: tiedLow / tiedHigh / resistorToGround / open, each row only what it prints), onTimeLaw form
     inputOverHeadroom, a row's onTimeLaw needs a part-level controlLaw.onTimeLaw. Referential checks (config_problems):
     the pin is a pin of the part and not also modePin.pin / oscillator.pinSelection.pin; at most one tiedLow, one
     tiedHigh and one open row; resistor decode windows (printed range, else nominal x (1 + resistanceTolerance), else
     the exact nominal) do not overlap and a printed range has minimum < maximum; a row's onTimeLaw pins are pins of the part.
 14. Bands and typed slots: 33 one-number slots take a number or a minimum / typical / maximum band; typed rows for line /
     load regulation and voltage limits with typed test conditions; powerInputVoltage beside supplyVoltage; maxOnTime;
     referenceOutput (a VREF pin) apart from referenceVoltage; two-output linear regulators (outputs[]); gate-driver
     turn-on / turn-off delays and high-side offset ratings; load-switch on-resistance rows, continuous current and
     current-limit range; integrated-FET ratings; thermal.byPackage[]; supervisor kind / resetTimer; a protection
     threshold as a fraction of a voltage; modulation controlledOnTime. Every slot is accepted and refused.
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
        # CTAS is THIS checkout (a worktree is not named CTAS); only the siblings come from the parent directory
        pat = os.path.join(HERE if repo == "CTAS" else os.path.join(PSMA, repo), "schemas", "**", "*.json")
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


# pin functions (PEAS pinFunction) a gate-drive output pin may carry (Alf 2026-12-03); an enum set, never name matching
GATE_DRIVE_ROLES = {"gate", "pwmOutput", "gateHighSide", "gateLowSide", "syncRectifierGate"}


def pin_problems(c):
    """Pin rules the schema cannot express, for one controller payload. Returns a list of problem strings."""
    dsi = c.get("manufacturerInfo", {}).get("datasheetInfo", {})
    pins = dsi.get("pins", [])
    names = {p.get("name") for p in pins}
    el = dsi.get("electrical", {})
    wanted = []
    law = dsi.get("controlLaw", {})
    cs = law.get("currentSense")
    if cs and "pin" in cs:
        wanted.append(("controlLaw.currentSense.pin", cs["pin"]))
    if cs and "rampPin" in cs:
        wanted.append(("controlLaw.currentSense.rampPin", cs["rampPin"]))
    if "pin" in el.get("controlInput", {}):
        wanted.append(("electrical.controlInput.pin", el["controlInput"]["pin"]))
    osc = el.get("oscillator", {})
    if "programmingPin" in osc:
        wanted.append(("electrical.oscillator.programmingPin", osc["programmingPin"]))
    entries = el.get("gateDrive", {}).get("outputLevels", [])
    out_pins = []   # (where, pin) for every output pin of every entry
    for i, lv in enumerate(entries):
        at = f"electrical.gateDrive.outputLevels[{i}]"
        for k in ("highPin", "lowPin", "supplyPin", "referencePin", "inputPin"):
            if k in lv:
                wanted.append((f"{at}.{k}", lv[k]))
        out = lv.get("output", {})
        for k in ("pin", "sourcePin", "sinkPin"):
            if k in out:
                wanted.append((f"{at}.output.{k}", out[k]))
                out_pins.append((f"{at}.output.{k}", out[k]))
    for side, v in el.get("errorAmplifier", {}).get("outputLevels", {}).items():
        if "referencePin" in v:
            wanted.append((f"electrical.errorAmplifier.outputLevels.{side}.referencePin", v["referencePin"]))
    ad = el.get("errorAmplifier", {}).get("disable", {})
    if "pin" in ad:
        wanted.append(("electrical.errorAmplifier.disable.pin", ad["pin"]))
    rp = law.get("ramp", {})
    if "inputPin" in rp:
        wanted.append(("controlLaw.ramp.inputPin", rp["inputPin"]))
    problems = [f"{where} = {pin!r} is not in datasheetInfo.pins[].name" for where, pin in wanted if pin not in names]
    function_of = {p.get("name"): p.get("function") for p in pins}
    for where, pin in out_pins:
        if pin in names and function_of[pin] not in GATE_DRIVE_ROLES:
            problems.append(f"{where} = {pin!r} has function {function_of[pin]!r}, not a gate-drive role {sorted(GATE_DRIVE_ROLES)}")
    for i, lv in enumerate(entries):
        out = lv.get("output", {})
        if "sourcePin" in out and out["sourcePin"] == out.get("sinkPin"):
            problems.append(f"electrical.gateDrive.outputLevels[{i}].output: sourcePin == sinkPin ({out['sourcePin']!r})")
        if lv.get("kind") == "regulatedCappedBySupply" and lv.get("supplyPin") == lv.get("referencePin"):
            problems.append(f"electrical.gateDrive.outputLevels[{i}]: supplyPin == referencePin ({lv['supplyPin']!r})")
    seen = {}
    for i, lv in enumerate(entries):
        for pin in {lv.get("output", {}).get(k) for k in ("pin", "sourcePin", "sinkPin")} - {None}:
            if pin in seen:
                problems.append(f"pin {pin!r} is the output of gateDrive.outputLevels[{seen[pin]}] and [{i}]")
            seen.setdefault(pin, i)
    if dsi.get("function", {}).get("category") == "gateDriver":
        inputs = [lv["inputPin"] for lv in entries if "inputPin" in lv]
        if len(inputs) != len(set(inputs)):
            problems.append(f"gateDriver outputLevels entries share an inputPin: {inputs}")
    cells = el.get("batteryCharger", {}).get("cells")
    if cells and cells["minimum"] > cells["maximum"]:
        problems.append(f"electrical.batteryCharger.cells: minimum {cells['minimum']} > maximum {cells['maximum']}")
    problems += switch_problems(c)
    problems += fbb_problems(c)
    problems += psr_problems(c)
    problems += gaps1221_problems(c)
    problems += config_problems(c)
    problems += stage_problems(c)
    problems += gaps0101_problems(c)
    problems += power_up_problems(c)
    return problems


def power_up_problems(c):
    """vidDac.powerUpVoltages rules the schema cannot express (ruling 265, 2027-01-02). Returns a list of problem strings."""
    dsi = c.get("manufacturerInfo", {}).get("datasheetInfo", {})
    dac = dsi.get("digitalInterface", {}).get("vidDac", {})
    at = dac.get("powerUpVoltages", [])
    problems = []
    if len(at) > 1:
        if any("selectPin" not in e for e in at) or len({e["selectPin"] for e in at}) != 1 or len({e["selectLevel"] for e in at}) != len(at):
            problems.append("vidDac.powerUpVoltages: two entries are the two levels of one select pin")
    names = {p.get("name") for p in dsi.get("pins", [])}
    for e in at:
        if "selectPin" in e and names and e["selectPin"] not in names:
            problems.append(f"vidDac.powerUpVoltages selectPin {e['selectPin']!r} is not in pins[]")
        if not dac.get("rangeMin", e["voltage"]) <= e["voltage"] <= dac.get("rangeMax", e["voltage"]):
            problems.append(f"vidDac.powerUpVoltages {e['voltage']} V is outside rangeMin..rangeMax")
    return problems


def gaps0101_problems(c):
    """Rules of the four additions of 2027-01-01 (rulings 256-259) the schema cannot express. Returns a list of problem strings."""
    dsi = c.get("manufacturerInfo", {}).get("datasheetInfo", {})
    el = dsi.get("electrical", {})
    problems = []
    def typical(v):
        if not isinstance(v, dict):
            return v
        return v["nominal"] if "nominal" in v else (v["minimum"] + v["maximum"]) / 2 if {"minimum", "maximum"} <= set(v) else None
    for u in el.get("uvlo", []):
        level, off = (typical(u.get(k)) for k in ("switchingStopThreshold", "stopThreshold"))
        if level is not None and off is not None and not level > off:
            problems.append(f"uvlo.switchingStopThreshold {level} V is not above stopThreshold {off} V")
    for what, pts in (("gateDrive.sinkCurrentPoints", el.get("gateDrive", {}).get("sinkCurrentPoints", [])),):
        at = [p["outputVoltage"] for p in pts]
        if len(at) != len(set(at)):
            problems.append(f"{what} state one outputVoltage twice: {at}")
    rates = [p["slewRate"] for p in el.get("currentMode", {}).get("maxThresholdPoints", [])]
    if len(rates) != len(set(rates)):
        problems.append(f"currentMode.maxThresholdPoints state one slewRate twice: {rates}")
    if any("currentLimit" in o for o in el.get("linearRegulator", {}).get("outputs", [])) and \
            any(p.get("kind") == "ocp" and "threshold" in p for p in dsi.get("protections", [])):
        problems.append("the current limit is stated per output and in the ocp entry of protections[]")
    return problems


def stage_problems(c):
    """datasheetInfo.stages rules the schema cannot express (ruling 255, 2027-01-01). Returns a list of problem strings.

    Each stage is also read as a part of its own (its blocks on the shared pins), so every pin rule applies inside it."""
    dsi = c.get("manufacturerInfo", {}).get("datasheetInfo", {})
    stages = dsi.get("stages")
    if not stages:
        return []
    problems = []
    top = dsi.get("electrical", {})
    for st in stages:
        at = f"datasheetInfo.stages[{st['stage']}]"
        # one home per fact; a stage may have its own enable level beside the chip's (ruling 260, UCC28500: PWM stage on at 6.75 V)
        for k in sorted((set(top) & set(st.get("electrical", {}))) - {"enable"}):
            problems.append(f"{at}.electrical.{k} is also stated at part level")
        own = {k: st[k] for k in ("function", "electrical", "protections") if k in st}
        if "pins" in dsi:
            own["pins"] = dsi["pins"]
        problems += [f"{at}: {p}" for p in pin_problems({"manufacturerInfo": {"datasheetInfo": own}})]
    category = dsi["function"]["category"]
    of_stages = [st["function"]["category"] for st in stages]
    if category not in of_stages:
        problems.append(f"function.category {category!r} is the category of neither stage {of_stages}")
    topologies = {t for st in stages for t in st["function"].get("intendedTopologies", [])}
    absent = sorted(topologies - set(dsi["function"].get("intendedTopologies", [])))
    if absent:
        problems.append(f"function.intendedTopologies lacks {absent} of the stages")
    outs = [lv.get("output", {}).get(k) for st in stages
            for lv in st.get("electrical", {}).get("gateDrive", {}).get("outputLevels", [])
            for k in ("pin", "sourcePin", "sinkPin") if lv.get("output", {}).get(k)]
    shared = sorted({p for p in outs if outs.count(p) > 1})
    if shared:
        problems.append(f"datasheetInfo.stages name one gate output in two stages: {shared}")
    return problems


def strap_window(pin_block, strap):
    """The [low, high] resistance a resistorToGround setting decodes (Alf ruling 218): the printed range when the row
    prints one, else nominal x (1 + resistanceTolerance.minimum .. maximum), else the exact nominal."""
    r = strap["resistance"]
    if "minimum" in r and "maximum" in r:
        return r["minimum"], r["maximum"]
    nom = r.get("nominal")
    if nom is None:
        return None
    tol = pin_block.get("resistanceTolerance", {})
    if "minimum" in tol and "maximum" in tol:
        return nom * (1 + tol["minimum"]), nom * (1 + tol["maximum"])
    return nom, nom


def config_problems(c):
    """Alf ruling 218 (2026-12-23): referential rules of electrical.configurationPins. Returns a list of problem strings."""
    dsi = c.get("manufacturerInfo", {}).get("datasheetInfo", {})
    names = {p.get("name") for p in dsi.get("pins", [])}
    el = dsi.get("electrical", {})
    problems = []
    other = {}
    if "pin" in el.get("modePin", {}):
        other[el["modePin"]["pin"]] = "electrical.modePin.pin"
    if "pin" in el.get("oscillator", {}).get("pinSelection", {}):
        other[el["oscillator"]["pinSelection"]["pin"]] = "electrical.oscillator.pinSelection.pin"
    seen_pins = set()
    for i, cp in enumerate(el.get("configurationPins", [])):
        at = f"electrical.configurationPins[{i}]"
        pin = cp.get("pin")
        if pin not in names:
            problems.append(f"{at}.pin = {pin!r} is not in datasheetInfo.pins[].name")
        if pin in other:
            problems.append(f"{at}.pin = {pin!r} is also {other[pin]}")
        if pin in seen_pins:
            problems.append(f"{at}.pin = {pin!r} is listed twice in configurationPins")
        seen_pins.add(pin)
        kinds = [s_.get("strap", {}).get("kind") for s_ in cp.get("settings", [])]
        for k in ("tiedLow", "tiedHigh", "open"):
            if kinds.count(k) > 1:
                problems.append(f"{at}: {kinds.count(k)} {k} settings (at most one)")
        windows = []
        for j, s_ in enumerate(cp.get("settings", [])):
            st = s_.get("strap", {})
            if st.get("kind") == "resistorToGround" and "resistance" in st:
                r = st["resistance"]
                if "minimum" in r and "maximum" in r and not r["minimum"] < r["maximum"]:
                    problems.append(f"{at}.settings[{j}].strap.resistance: minimum {r['minimum']} >= maximum {r['maximum']}")
                w = strap_window(cp, st)
                if w:
                    windows.append((w[0], w[1], j))
            law = s_.get("onTimeLaw", {})
            for k in ("programmingPin", "inputPin", "outputPin"):
                if k in law and law[k] not in names:
                    problems.append(f"{at}.settings[{j}].onTimeLaw.{k} = {law[k]!r} is not in datasheetInfo.pins[].name")
        windows.sort()
        for (lo1, hi1, j1), (lo2, hi2, j2) in zip(windows, windows[1:]):
            if lo2 <= hi1:
                problems.append(f"{at}: settings[{j1}] and settings[{j2}] decode overlapping resistance windows "
                                f"[{lo1:g}, {hi1:g}] and [{lo2:g}, {hi2:g}]")
    return problems


def gaps1221_problems(c):
    """DRAFT 2026-12-21 (ruling 205 (2)/(4)): pin rules of the CTAS gaps 1-8 the schema cannot express. Returns a list of problem strings."""
    dsi = c.get("manufacturerInfo", {}).get("datasheetInfo", {})
    names = {p.get("name") for p in dsi.get("pins", [])}
    el = dsi.get("electrical", {})
    law = dsi.get("controlLaw", {})
    problems, wanted = [], []
    def soft_start_pins(ss, at):
        for k in ("pin", "chargeSourcePin"):
            if k in ss:
                wanted.append((f"{at}.{k}", ss[k]))
        if ss.get("chargeSourcePin") is not None and ss.get("chargeSourcePin") == ss.get("pin"):
            problems.append(f"{at}: chargeSourcePin is the soft-start pin itself")
    for blk in ("lineUvlo", "disable"):
        if "pin" in el.get(blk, {}):
            wanted.append((f"electrical.{blk}.pin", el[blk]["pin"]))
    soft_start_pins(el.get("softStart", {}), "electrical.softStart")
    ps = el.get("oscillator", {}).get("pinSelection", {})
    if "pin" in ps:
        wanted.append(("electrical.oscillator.pinSelection.pin", ps["pin"]))
    for st in ps.get("settings", []):
        pw = st.get("programmingWindow", {}) if isinstance(st, dict) else {}
        if "minimum" in pw and "maximum" in pw and not pw["minimum"] < pw["maximum"]:
            problems.append(f"electrical.oscillator.pinSelection setting {st.get('logicLevel')!r}: programmingWindow minimum "
                            f"{pw['minimum']} is not below maximum {pw['maximum']}")
    for i, pr in enumerate(dsi.get("protections", [])):
        sv = pr.get("senseVoltage") if isinstance(pr, dict) else None
        if sv:
            for k in ("positivePin", "negativePin"):
                wanted.append((f"protections[{i}].senseVoltage.{k}", sv[k]))
            if sv["positivePin"] == sv["negativePin"]:
                problems.append(f"protections[{i}].senseVoltage: positivePin == negativePin ({sv['positivePin']!r})")
    # one pin, one on/off role: enable, lineUvlo, disable and the channels' enables are distinct pins
    onoff = [(f"electrical.{b}", el[b]["pin"]) for b in ("enable", "lineUvlo", "disable") if "pin" in el.get(b, {})]
    entries = el.get("gateDrive", {}).get("outputLevels", [])
    level_outputs = [lv.get("output", {}).get(k) for lv in entries for k in ("pin", "sourcePin") if lv.get("output", {}).get(k)]
    chans = dsi.get("channels", [])
    if chans:
        n = dsi.get("function", {}).get("channelCount", len(chans))
        nums = sorted(ch.get("channel") for ch in chans)
        if nums != list(range(1, n + 1)):
            problems.append(f"datasheetInfo.channels numbers {nums} are not 1..{n} each once")
        for ch in chans:
            at = f"datasheetInfo.channels[channel {ch.get('channel')}]"
            for pin in ch.get("gateOutputs", []):
                wanted.append((f"{at}.gateOutputs", pin))
                if level_outputs.count(pin) != 1:
                    problems.append(f"{at}.gateOutputs {pin!r} is the output of {level_outputs.count(pin)} gateDrive.outputLevels entries (exactly one)")
            soft_start_pins(ch.get("softStart", {}), f"{at}.softStart")
            if "pin" in ch.get("controlInput", {}):
                wanted.append((f"{at}.controlInput.pin", ch["controlInput"]["pin"]))
            if "pin" in ch.get("enable", {}):
                wanted.append((f"{at}.enable.pin", ch["enable"]["pin"]))
                onoff.append((f"{at}.enable", ch["enable"]["pin"]))
        outs = [p_ for ch in chans for p_ in ch.get("gateOutputs", [])]
        if len(outs) != len(set(outs)):
            problems.append(f"datasheetInfo.channels name one gate output in two channels: {outs}")
    seen = {}
    for where, pin in onoff:
        if pin in seen:
            problems.append(f"{where}.pin {pin!r} is also {seen[pin]}.pin (one on/off role per pin)")
        seen.setdefault(pin, where)
    # gap 8: two-output arrangement, timing programming, oscillator, ramp pin, duty clamps, cascode flyback
    def timing(t, at):
        if t.get("kind") != "programmedByResistor":
            return
        wanted.append((f"{at}.pin", t["pin"]))
        ends = []
        for j, cf in enumerate(t.get("configurations", [])):
            fe = cf.get("farEndPin")
            if fe is not None:
                wanted.append((f"{at}.configurations[{j}].farEndPin", fe))
                if fe == t["pin"]:
                    problems.append(f"{at}.configurations[{j}].farEndPin is the programming pin itself")
            ends.append(fe)
        if len(ends) != len(set(ends)):
            problems.append(f"{at}.configurations list one far end twice: {ends}")
    oa = el.get("gateDrive", {}).get("outputArrangement")
    if oa:
        at = "electrical.gateDrive.outputArrangement"
        pair = [oa.get("mainOutput"), oa.get("clampOutput")] if oa.get("kind") == "activeClamp" else list(oa.get("outputs", []))
        for pin in pair:
            wanted.append((at, pin))
            if level_outputs.count(pin) != 1:
                problems.append(f"{at} output {pin!r} is the output of {level_outputs.count(pin)} gateDrive.outputLevels entries (exactly one)")
        if pair[0] == pair[1]:
            problems.append(f"{at} names one pin {pair[0]!r} as both outputs")
        if len(entries) != 2:
            problems.append(f"{at}: gateDrive.outputLevels holds {len(entries)} entries, not exactly the two outputs")
        timing(oa.get("delay", {}), f"{at}.delay")
        timing(oa.get("forcedOffTime", {}), f"{at}.forcedOffTime")
    fe_ = el.get("oscillator", {}).get("frequencyEquation", {})
    if fe_.get("form") == "onOffTimeR":
        a, b = fe_["onTime"]["pin"], fe_["offTime"]["pin"]
        wanted += [("electrical.oscillator.frequencyEquation.onTime.pin", a), ("electrical.oscillator.frequencyEquation.offTime.pin", b)]
        if a == b:
            problems.append(f"electrical.oscillator.frequencyEquation: onTime.pin == offTime.pin ({a!r})")
    rp = law.get("ramp", {})
    if rp.get("kind") == "rampPin":
        wanted.append(("controlLaw.ramp.pin", rp["pin"]))
    dc = law.get("dutyCycleClamp", {})
    if dc.get("kind") == "pinRatio":
        wanted += [("controlLaw.dutyCycleClamp.pin", dc["pin"]), ("controlLaw.dutyCycleClamp.referencePin", dc["referencePin"])]
        if dc["pin"] == dc["referencePin"]:
            problems.append("controlLaw.dutyCycleClamp: pin == referencePin")
    ld = law.get("lineDutyLimiter", {})
    if ld:
        wanted.append(("controlLaw.lineDutyLimiter.pin", ld["pin"]))
        vs = [pt["voltage"] for pt in ld["points"]]
        if vs != sorted(vs) or len(set(vs)) != len(vs):
            problems.append(f"controlLaw.lineDutyLimiter.points voltage not strictly ascending: {vs}")
    if law.get("controlScheme") == "cascodeFlyback":
        for blk, k in (("cascodeDrive", "sourceDrivePin"), ("cascodeDrive", "gateBiasPin"), ("peakCurrent", "programmingPin"),
                       ("feedback", "pin"), ("valley", "pin")):
            wanted.append((f"controlLaw.{blk}.{k}", law[blk][k]))
    problems += [f"{where} = {pin!r} is not in datasheetInfo.pins[].name" for where, pin in wanted if pin not in names]
    return problems


def psr_problems(c):
    """primarySideRegulated rules the schema cannot express (2026-12-12). Returns a list of problem strings."""
    dsi = c.get("manufacturerInfo", {}).get("datasheetInfo", {})
    law = dsi.get("controlLaw", {})
    if law.get("controlScheme") != "primarySideRegulated":
        return []
    names = {p.get("name") for p in dsi.get("pins", [])}
    problems = []
    for blk in ("voltageFeedback", "cableCompensation"):   # currentSense.pin is checked for every scheme
        if "pin" in law.get(blk, {}) and law[blk]["pin"] not in names:
            problems.append(f"controlLaw.{blk}.pin = {law[blk]['pin']!r} is not in datasheetInfo.pins[].name")
    vs = [p["controlVoltage"] for p in law.get("modulationLaw", {}).get("points", [])]
    if any(b <= a for a, b in zip(vs, vs[1:])):
        problems.append(f"controlLaw.modulationLaw.points controlVoltage not strictly ascending: {vs}")
    sm = law.get("startup", {}).get("specialMode")
    if sm and not sm["exitVsLevel"] > sm["entryVsLevel"]:
        problems.append(f"controlLaw.startup.specialMode: exitVsLevel {sm['exitVsLevel']} <= entryVsLevel {sm['entryVsLevel']}")
    return problems


def _nominal(d):
    """Scalar of a dimensionWithTolerance for ordering checks: nominal, else mid of min/max, else the one bound."""
    if "nominal" in d:
        return d["nominal"]
    if "minimum" in d and "maximum" in d:
        return (d["minimum"] + d["maximum"]) / 2
    return d.get("maximum", d.get("minimum"))


def fbb_problems(c):
    """Four-switch buck-boost rules the schema cannot express (ABT #3543). Returns a list of problem strings."""
    dsi = c.get("manufacturerInfo", {}).get("datasheetInfo", {})
    names = {p.get("name") for p in dsi.get("pins", [])}
    el = dsi.get("electrical", {})
    law = dsi.get("controlLaw", {})
    problems, wanted = [], []
    if law.get("controlScheme") == "fourSwitchBuckBoost":
        for blk, keys in (("modeSelection", ("inputSensePin", "outputSensePin")), ("currentSense", ("returnPin",))):
            for k in keys:
                if k in law.get(blk, {}):
                    wanted.append((f"controlLaw.{blk}.{k}", law[blk][k]))
        go = law.get("gateOutputs", {})
        level_outputs = [lv.get("output", {}).get("pin") for lv in el.get("gateDrive", {}).get("outputLevels", [])]
        for role, pin in go.items():
            wanted.append((f"controlLaw.gateOutputs.{role}", pin))
            if level_outputs.count(pin) != 1:
                problems.append(f"controlLaw.gateOutputs.{role} = {pin!r} is the output.pin of {level_outputs.count(pin)} "
                                f"gateDrive.outputLevels entries (exactly one)")
        if len(set(go.values())) != len(go):
            problems.append(f"controlLaw.gateOutputs names a pin twice: {go}")
    for blk, keys in (("softStart", ("pin",)), ("averageCurrentLimit", ("positivePin", "negativePin")),
                      ("biasRegulator", ("outputPin", "inputPin")), ("modePin", ("pin",)), ("enable", ("pin",)), ("disconnectSwitchGate", ("gatePin", "sourcePin", "supplyPin")),
                      ("bootstrapChargePump", ("bootPin", "switchNodePin")), ("frequencyDither", ("pin",))):
        for k in keys:
            if k in el.get(blk, {}):
                wanted.append((f"electrical.{blk}.{k}", el[blk][k]))
    for k in ("pin", "programmingPin"):
        if k in el.get("slopeCompensation", {}).get("ramp", {}):
            wanted.append((f"electrical.slopeCompensation.ramp.{k}", el["slopeCompensation"]["ramp"][k]))
    # Alf ruling 230 (Q6): a ramp set by the design's resistor is not the part's own ramp, so its source is never internal.
    sc_ = el.get("slopeCompensation", {})
    # Alf ruling 235: so is a ramp current out of a pin of its own, which only the design's network turns into volts.
    if sc_.get("source") == "internal" and sc_.get("ramp", {}).get("kind") in ("programmedByResistor", "currentRampByResistor", "pinCurrentPerCycle"):
        problems.append(f"electrical.slopeCompensation.source is internal beside a {sc_['ramp']['kind']} ramp (the design's network sets it: external)")
    # Alf ruling 235: a pinCurrentPerCycle current flows out of a pin of its own; one out of the current-sense pin is
    # perCycle.pinCurrentAmplitude.
    if sc_.get("ramp", {}).get("kind") == "pinCurrentPerCycle" and "pin" in sc_["ramp"] \
            and sc_["ramp"]["pin"] == law.get("currentSense", {}).get("pin"):
        problems.append(f"electrical.slopeCompensation.ramp.pin {sc_['ramp']['pin']!r} is controlLaw.currentSense.pin "
                        f"(a ramp current out of the current-sense pin is perCycle.pinCurrentAmplitude)")
    aux =el.get("biasRegulator", {}).get("auxiliaryInput", {})
    if "pin" in aux:
        wanted.append(("electrical.biasRegulator.auxiliaryInput.pin", aux["pin"]))
    froms = [_nominal(lv["fromVoltage"]) for lv in el.get("modePin", {}).get("levels", []) if lv.get("fromVoltage")]
    if froms != sorted(froms) or len(set(froms)) != len(froms):
        problems.append(f"electrical.modePin.levels[] fromVoltage not strictly ascending: {froms}")
    # ruling 175 draft: the pump's regulation points ascend by switch-node voltage; each enabledBy names a block of the record
    bcp = el.get("bootstrapChargePump", {})
    vsw = [pt.get("switchNodeVoltage") for pt in bcp.get("regulation", [])]
    if vsw != sorted(vsw) or len(set(vsw)) != len(vsw):
        problems.append(f"electrical.bootstrapChargePump.regulation[] switchNodeVoltage not strictly ascending: {vsw}")
    if bcp.get("bootPin") is not None and bcp.get("bootPin") == bcp.get("switchNodePin"):
        problems.append("electrical.bootstrapChargePump names one pin as bootPin and switchNodePin")
    for ref in bcp.get("enabledBy", []):
        if ref == "enable" and "enable" not in el:
            problems.append("electrical.bootstrapChargePump.enabledBy names enable, and the record has no electrical.enable")
        if ref == "inputUvlo" and not any(u.get("side") == "input" for u in el.get("uvlo", [])):
            problems.append("electrical.bootstrapChargePump.enabledBy names inputUvlo, and the record has no electrical.uvlo[] entry with side input")
        if ref == "gateSourceDetection" and "gateSourceDetection" not in el.get("disconnectSwitchGate", {}):
            problems.append("electrical.bootstrapChargePump.enabledBy names gateSourceDetection, and the record has no "
                            "electrical.disconnectSwitchGate.gateSourceDetection")
    fd = el.get("frequencyDither", {})
    if "upperThreshold" in fd and not fd["upperThreshold"] > fd.get("lowerThreshold", float("inf")):
        problems.append(f"electrical.frequencyDither: upperThreshold {fd['upperThreshold']} <= lowerThreshold {fd.get('lowerThreshold')}")
    problems += [f"{where} = {pin!r} is not in datasheetInfo.pins[].name" for where, pin in wanted if pin not in names]
    return problems


def switch_problems(c):
    """Integrated-switch rules the schema cannot express (ABT #3541). Returns a list of problem strings."""
    dsi = c.get("manufacturerInfo", {}).get("datasheetInfo", {})
    names = {p.get("name") for p in dsi.get("pins", [])}
    el = dsi.get("electrical", {})
    ips = el.get("integratedPowerStage", {})
    sw = ips.get("switches")
    problems, wanted = [], []
    law = dsi.get("controlLaw", {})
    for law_key in ("onTimeLaw", "offTimeLaw"):
        for k in ("programmingPin", "inputPin", "outputPin"):
            if k in law.get(law_key, {}):
                wanted.append((f"controlLaw.{law_key}.{k}", law[law_key][k]))
    if "sensePin" in el.get("fixedOutput", {}):
        wanted.append(("electrical.fixedOutput.sensePin", el["fixedOutput"]["sensePin"]))
    if sw is not None:
        if "switchCount" in ips and ips["switchCount"] != len(sw):
            problems.append(f"integratedPowerStage.switchCount = {ips['switchCount']} but switches[] has {len(sw)} items")
        channels = dsi.get("function", {}).get("channelCount", 1)
        per = {}
        category = dsi.get("function", {}).get("category")
        for i, s_ in enumerate(sw):
            for k in ("drainPin", "sourcePin", "inputPin"):
                if k in s_:
                    wanted.append((f"electrical.integratedPowerStage.switches[{i}].{k}", s_[k]))
            if "inputPin" in s_ and category != "powerStage":
                problems.append(f"switches[{i}].inputPin on a {category!r} part (powerStage parts only)")
            ch = s_.get("converterChannel")
            if channels > 1 and ch is None:
                problems.append(f"switches[{i}] has no converterChannel on a part with channelCount {channels}")
            if ch is not None and not (1 <= ch <= channels):
                problems.append(f"switches[{i}].converterChannel = {ch} outside 1..{channels}")
            per.setdefault(ch, []).append(s_.get("role"))
        for ch, roles in per.items():
            if "halfBridgeHigh" in roles or "halfBridgeLow" in roles:
                if sorted(map(str, roles)) != ["halfBridgeHigh", "halfBridgeLow"]:
                    problems.append(f"channel {ch}: roles {roles} (halfBridgeHigh and halfBridgeLow come as one pair, with no other switch)")
                continue
            if roles.count("main") != 1:
                problems.append(f"channel {ch}: {roles.count('main')} main switches (exactly one)")
            if roles.count("synchronous") > 1:
                problems.append(f"channel {ch}: {roles.count('synchronous')} synchronous switches (at most one)")
            if roles.count("clamp") > 1:
                problems.append(f"channel {ch}: {roles.count('clamp')} clamp switches (at most one)")
    problems += [f"{where} = {pin!r} is not in datasheetInfo.pins[].name" for where, pin in wanted if pin not in names]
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
    emu = {"pin": "CS", "internalGain": 10, "rampPin": "RAMP"}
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
        # Alf 2026-12-01: design values come from the circuit. Ideal model (behavioral) vs printed law (controlLaw).
        ("behavioral", True,  {"controlScheme": "peakCurrentMode", "switchingFrequency": 1e5, "currentSenseGain": 0.5}),
        ("controlLaw", True,  {"controlScheme": "peakCurrentMode", "currentSense": {"pin": "ISEN", "internalGain": 1}}),
        *((blk, False, {"controlScheme": "peakCurrentMode", "currentSense": {"pin": "ISEN", "internalGain": 1}, k: v})
          for blk in ("controlLaw", "behavioral") for k, v in (("currentSenseGain", 0.5), ("switchingFrequency", 1e5))),
        ("behavioral", False, {"controlScheme": "peakCurrentMode", "switchingFrequency": 1e5}),
        ("controlLaw", False, {"controlScheme": "peakCurrentMode"}),
        ("controlLaw", False, {"controlScheme": "peakCurrentMode", "switchingFrequency": 1e5}),
        ("controlLaw", False, {"controlScheme": "peakCurrentMode", "currentSense": {"pin": "ISEN"}}),
        # 2026-12-13: the emulated current {pin, internalGain, rampPin} (LM5117 SNVS698F p15-p16), peakCurrentMode only
        ("controlLaw", True,  {"controlScheme": "peakCurrentMode", "currentSense": emu}),
        *(("controlLaw", False, {"controlScheme": "peakCurrentMode", "currentSense": cs_}) for cs_ in (
            {"internalGain": 10, "rampPin": "RAMP"}, {"pin": "CS", "rampPin": "RAMP"}, {**emu, "rampPin": ""}, {**emu, "pin": ""},
            {**emu, "internalGain": 0}, {**emu, "returnPin": "CSG"}, {"switch": "main", "transresistance": 0.1, "rampPin": "RAMP"})),
        ("controlLaw", False, {"controlScheme": "pfcAverageCurrentMode", "currentSense": emu}),
        ("controlLaw", False, {"controlScheme": "quasiResonant", "currentSense": emu, "maximumFrequency": 1.3e5,
                               "valleyDetectThreshold": 0.1}),
        ("controlLaw", True,  {"controlScheme": "quasiResonant", "currentSense": {"pin": "CS", "internalGain": 1},
                               "maximumFrequency": 130e3, "valleyDetectThreshold": 0.35}),
        ("controlLaw", True,  {"controlScheme": "pfcAverageCurrentMode", "currentSense": {"pin": "ISNS", "internalGain": 2.5}}),
        ("behavioral", False, {"controlScheme": "voltageModePWM", "switchingFrequency": 1e5, "rampAmplitude": 1,
                               "currentSense": {"pin": "CS", "internalGain": 1}}),
    ]
    # whole-controller cases: the printed law belongs to a catalogue part, the ideal model to a part-less block
    part = json.load(open(os.path.join(HERE, "examples", "ucc256301-llc-resonant.json")))
    part = {"manufacturerInfo": part.get("controller", part)["manufacturerInfo"]}
    def on_part(law, base=part, **el):
        """base with this datasheetInfo.controlLaw (None = none), and these blocks set in its electrical."""
        d = json.loads(json.dumps(base))
        dsi = d["manufacturerInfo"]["datasheetInfo"]
        dsi.pop("controlLaw", None)
        if law is not None:
            dsi["controlLaw"] = law
        dsi["electrical"].update(json.loads(json.dumps(el)))
        return d
    pcm_b = {"controlScheme": "peakCurrentMode", "switchingFrequency": 1e5, "currentSenseGain": 0.5}
    pcm_p = {"controlScheme": "peakCurrentMode", "currentSense": {"pin": "ISEN", "internalGain": 1}}
    cases += [
        ("@root", True,  {"behavioral": pcm_b}),
        ("@root", False, {"behavioral": pcm_p}),
        ("@root", True,  on_part(pcm_p)),
        ("@root", False, on_part(pcm_b)),
        ("@root", False, {**part, "behavioral": pcm_p}),                              # a part never carries behavioral
        ("@root", False, {**part, "behavioral": pcm_b}),
        # 2026-12-02 (Alf): voltageModePWM part form + oscillator.frequencyEquation
        ("@root", False, {**part, "behavioral": {"controlScheme": "voltageModePWM", "switchingFrequency": 1e5, "rampAmplitude": 1}}),
        ("@root", False, on_part({"controlScheme": "voltageModePWM", "switchingFrequency": 1e5, "rampAmplitude": 1})),
        ("@root", True,  on_part({"controlScheme": "voltageModePWM",
                                  "ramp": {"kind": "inputFeedForward", "fractionOfInput": 0.1, "inputPin": "VDD"}})),
        ("@root", True,  {"behavioral": {"controlScheme": "voltageModePWM", "switchingFrequency": 1e5, "rampAmplitude": 1}}),
        ("@root", False, {"behavioral": {"controlScheme": "voltageModePWM", "ramp": {"kind": "fixed", "amplitude": 1.8}}}),
    ]
    cases += [
        ("controlLaw", True,  {"controlScheme": "voltageModePWM", "ramp": {"kind": "fixed", "amplitude": 1.8}}),
        ("controlLaw", False, {"controlScheme": "voltageModePWM", "ramp": {"kind": "fixed", "amplitude": 1.8},
                               "switchingFrequency": 1e5}),
        ("behavioral", False, {"controlScheme": "voltageModePWM", "ramp": {"kind": "fixed", "amplitude": 1.8},
                               "switchingFrequency": 1e5}),
        ("controlLaw", False, {"controlScheme": "voltageModePWM", "ramp": {"kind": "inputFeedForward", "fractionOfInput": 0.1}}),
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
    # 2026-12-03 (Alf): outputLevels is an array, one entry per output, each naming its output pin(s)
    o1 = {"output": {"kind": "single", "pin": "GDRV"}}
    bs = {"kind": "belowSupply", "supplyPin": "VDD", "swing": {"minimum": 6, "nominal": 8, "maximum": 10}, **o1}
    rr = {"kind": "railToRail", "highPin": "VDD", "lowPin": "GND", **o1}
    rg = {"kind": "regulated", "referencePin": "GND", "level": {"nominal": 12}, **o1}
    rc = {"kind": "regulatedCappedBySupply", "supplyPin": "VIN", "referencePin": "PGND", "level": {"nominal": 7.2}, **o1}
    cases += [
        ("gateDrive", True,  {"outputLevels": [{**bs, "onLevel": "low"}]}),
        ("gateDrive", True,  {"outputLevels": [{**rr, "onLevel": "high"}]}),
        ("gateDrive", True,  {"outputLevels": [{**rg, "onLevel": "high"}]}),
        ("gateDrive", True,  {"outputLevels": [{**rc, "onLevel": "high"}]}),
        ("gateDrive", False, {"outputLevels": [{"kind": "belowSupply", "supplyPin": "VDD", "onLevel": "low", **o1}]}),
        ("gateDrive", False, {"outputLevels": [{**rr, "swing": {"nominal": 8}, "onLevel": "high"}]}),
        # 2026-12-03 (Alf): regulatedCappedBySupply, every field required, closed
        ("gateDrive", False, {"outputLevels": [{k: v for k, v in {**rc, "onLevel": "high"}.items() if k != "supplyPin"}]}),
        ("gateDrive", False, {"outputLevels": [{k: v for k, v in {**rc, "onLevel": "high"}.items() if k != "referencePin"}]}),
        ("gateDrive", False, {"outputLevels": [{k: v for k, v in {**rc, "onLevel": "high"}.items() if k != "level"}]}),
        ("gateDrive", False, {"outputLevels": [{**rc, "onLevel": "high", "swing": {"nominal": 8}}]}),
    ]
    for lv in (bs, rr, rg, rc):
        cases += [
            ("gateDrive", True,  {"outputLevels": [{**lv, "onLevel": "high"}]}),
            ("gateDrive", True,  {"outputLevels": [{**lv, "onLevel": "low"}]}),
            ("gateDrive", False, {"outputLevels": [dict(lv)]}),                       # onLevel missing
            ("gateDrive", False, {"outputLevels": [{**lv, "onLevel": "active"}]}),    # onLevel outside the enum
            ("gateDrive", False, {"outputLevels": [{**lv, "onLevel": True}]}),
            ("gateDrive", False, {"outputLevels": [{k: v for k, v in {**lv, "onLevel": "high"}.items() if k != "output"}]}),  # output missing
            ("gateDrive", False, {"outputLevels": {**lv, "onLevel": "high"}}),       # the pre-2026-12-03 object form
        ]
    R = {"pullUpResistance": {"nominal": 16}, "pullDownResistance": {"nominal": 4.5}}
    sp = {"kind": "split", "sourcePin": "OUTH", "sinkPin": "OUTL",
          "pullUpResistance": {"minimum": 11, "nominal": 12, "maximum": 12.5}, "pullDownResistance": {"nominal": 0.65}}
    rrh = {"kind": "railToRail", "highPin": "VDD", "lowPin": "GND", "onLevel": "high"}
    cases += [
        ("gateDrive", True,  {"outputLevels": [{**rrh, "output": {"kind": "single", "pin": "DR", **R}}]}),
        ("gateDrive", True,  {"outputLevels": [{**rrh, "output": {"kind": "single", "pin": "DR", "pullUpResistance": {"nominal": 16}}}]}),
        ("gateDrive", True,  {"outputLevels": [{**rrh, "output": sp}]}),
        ("gateDrive", True,  {"outputLevels": [{**rrh, "output": sp, "inputPin": "IN"}]}),
        ("gateDrive", True,  {"outputLevels": [{**rrh, "output": {"kind": "single", "pin": "OUTA"}, "inputPin": "INA"},
                                               {**rrh, "output": {"kind": "single", "pin": "OUTB"}, "inputPin": "INB"}]}),
        ("gateDrive", False, {"outputLevels": [{**rrh, "output": {k: v for k, v in sp.items() if k != "pullUpResistance"}}]}),
        ("gateDrive", False, {"outputLevels": [{**rrh, "output": {k: v for k, v in sp.items() if k != "pullDownResistance"}}]}),
        ("gateDrive", False, {"outputLevels": [{**rrh, "output": {**sp, "pin": "OUT"}}]}),             # split with pin
        ("gateDrive", False, {"outputLevels": [{**rrh, "output": {"kind": "single", "sourcePin": "OUTH"}}]}),
        ("gateDrive", False, {"outputLevels": [{**rrh, "output": {"kind": "single", "pin": "DR", "unit": "ohm"}}]}),
        ("gateDrive", False, {"outputLevels": []}),                                                    # empty array
        ("gateDrive", False, {"outputLevels": [{**rrh, "output": {"kind": "single", "pin": ""}}]}),
        ("gateDrive", False, {"outputLevels": [{**rrh, "output": {"kind": "single", "pin": "DR"}, "inputPin": ""}]}),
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
    # 2026-12-12 (Alf): the pin level that switches the amplifier off (LM25122-Q1 slave mode, p.6)
    off = {"pin": "FB", "aboveVoltage": {"nominal": 2.7, "maximum": 3.4}}
    cases += [
        ("errorAmplifier", True,  {"type": "transconductance", "disable": off}),
        ("errorAmplifier", True,  {"outputLevels": {"low": lo}, "disable": {"pin": "FB", "aboveVoltage": {"nominal": 2.7}}}),
        ("errorAmplifier", False, {"disable": {}}),
        ("errorAmplifier", False, {"disable": {"aboveVoltage": {"nominal": 2.7}}}),           # no pin
        ("errorAmplifier", False, {"disable": {"pin": "FB"}}),                                # no aboveVoltage
        ("errorAmplifier", False, {"disable": {**off, "belowVoltage": {"nominal": 2.7}}}),    # unknown key
        ("errorAmplifier", False, {"disable": {**off, "pin": ""}}),
        ("errorAmplifier", False, {"disable": {"pin": "FB", "aboveVoltage": 2.7}}),           # bare number
    ]
    gd_part = json.loads(json.dumps(part))
    gd_part["manufacturerInfo"]["datasheetInfo"]["electrical"]["gateDrive"]["outputLevels"] = [
        {"kind": "railToRail", "highPin": "HB", "lowPin": "HV", "onLevel": "high", "output": {"kind": "single", "pin": "HB"}}]
    cases += [
        ("@root", True,  on_part({"controlScheme": "voltageModePWM", "ramp": {"kind": "fixed", "amplitude": 1.8}}, gd_part)),
        # the drive rails are design values: no part states them, with or without outputLevels (2026-12-13)
        *(("@root", False, on_part({"controlScheme": "voltageModePWM", "ramp": {"kind": "fixed", "amplitude": 1.8}, **rails}, base))
          for base in (gd_part, part) for rails in ({"driveHigh": 12, "driveLow": 0}, {"driveHigh": 12}, {"driveLow": 0})),
    ]
    # 2026-12-03 (Alf): inputPin required on a gateDriver part, forbidden on any other
    gd_lv = gd_part["manufacturerInfo"]["datasheetInfo"]["electrical"]["gateDrive"]["outputLevels"][0]
    gd_in = json.loads(json.dumps(gd_part))
    gd_in["manufacturerInfo"]["datasheetInfo"]["electrical"]["gateDrive"]["outputLevels"] = [{**gd_lv, "inputPin": "FB"}]
    drv, drv_in = (json.loads(json.dumps(x)) for x in (gd_part, gd_in))
    for d in (drv, drv_in):
        d["manufacturerInfo"]["datasheetInfo"]["function"]["category"] = "gateDriver"
    cases += [
        ("@root", False, gd_in),    # llcController with inputPin
        ("@root", True,  drv_in),   # gateDriver with inputPin
        ("@root", False, drv),      # gateDriver without inputPin
    ]
    # 2026-12-05 (Alf): ledDriver category + block, integrated-FET R_DS(on) without a SAS record
    led_blk = {"regulatedQuantity": "outputCurrent", "dimmingMethods": ["analog", "pwm", "shuntFet"],
               "currentSenseThreshold": {"minimum": 0.224, "nominal": 0.24, "maximum": 0.251},
               "analogDimmingGain": 0.1, "analogDimmingRange": {"minimum": 0.1, "maximum": 2.2}}
    led_ok, led_wrong = (json.loads(json.dumps(part)) for _ in range(2))
    led_ok["manufacturerInfo"]["datasheetInfo"]["function"]["category"] = "ledDriver"
    for d in (led_ok, led_wrong):
        d["manufacturerInfo"]["datasheetInfo"]["electrical"]["ledDriver"] = led_blk
    led_cat = json.loads(json.dumps(part))
    led_cat["manufacturerInfo"]["datasheetInfo"]["function"]["category"] = "ledDriver"
    rds = {"onResistance": {"nominal": 0.29, "maximum": 0.5}, "junctionTemperature": 25,
           "gateDriveVoltage": 5, "drainCurrent": 0.2}
    cases += [
        ("@root", True,  led_ok),      # ledDriver part with its block
        ("@root", True,  led_cat),     # ledDriver part without the (optional) block
        ("@root", False, led_wrong),   # llcController carrying a ledDriver block
        ("ledDriver", False, {**led_blk, "dimmingMethods": ["pwm", "pwm"]}),
        ("ledDriver", False, {**led_blk, "dimmingMethods": ["dali"]}),
        ("ledDriver", False, {**led_blk, "regulatedQuantity": "outputVoltage"}),
        ("ledDriver", False, {**led_blk, "currentSenseThreshold": 0.24}),
        ("ledDriver", False, {**led_blk, "unit": "V"}),
        ("integratedPowerStage", True,  {"switchCount": 1, "onResistancePoints": [rds]}),
        ("integratedPowerStage", True,  {"switchCount": 1, "semiconductorRef": "EPC2045"}),
        ("integratedPowerStage", False, {"semiconductorRef": "EPC2045", "onResistancePoints": [rds]}),
        ("integratedPowerStage", False, {"onResistancePoints": []}),
        ("integratedPowerStage", False, {"onResistancePoints": [{"junctionTemperature": 25}]}),
        ("integratedPowerStage", False, {"onResistancePoints": [{**rds, "drainSourceVoltage": 40}]}),
        ("integratedPowerStage", False, {"onResistancePoints": [{**rds, "onResistance": 0.29}]}),
        # shuntReference.dynamicImpedance is a dimensionWithTolerance (typ in nominal, bound in maximum)
        ("shuntReference", True,  {"dynamicImpedance": {"nominal": 0.2}}),
        ("shuntReference", True,  {"dynamicImpedance": {"maximum": 0.75}}),
        ("shuntReference", False, {"dynamicImpedance": 0.2}),
        ("shuntReference", False, {"dynamicImpedance": {"typical": 0.2}}),
    ]
    # 2026-12-10 (Alf, ABT #3541): integrated switches, internal current sense, on-time law, Part 5 boost laws
    pk = {"kind": "peak", "current": {"minimum": 0.7, "nominal": 1.02, "maximum": 1.3}}
    va = {"kind": "valley", "current": {"nominal": 2.5}}
    sws = [{"role": "main", "drainPin": "VIN", "sourcePin": "SW", "onResistancePoints": [rds], "currentLimits": [pk]},
           {"role": "synchronous", "drainPin": "SW", "sourcePin": "PGND", "onResistancePoints": [rds], "currentLimits": [va]}]
    hbh = {"role": "halfBridgeHigh", "drainPin": "VDL", "sourcePin": "VCTR", "onResistancePoints": [rds]}
    hbl = {"role": "halfBridgeLow", "drainPin": "VCTR", "sourcePin": "PG", "onResistancePoints": [rds]}
    law = {"form": "inverseInput", "k": 1e-10, "programmingPin": "RON", "inputPin": "VIN"}
    cot_p = {"controlScheme": "constantOnTime", "onTimeLaw": law, "feedbackReference": "internal", "rippleSource": "external"}
    isns = {"switch": "main", "transresistance": 1.05}
    pcm_i = {"controlScheme": "peakCurrentMode", "currentSense": isns}
    cases += [
        ("integratedPowerStage", True,  {"switchCount": 2, "switches": sws}),
        ("integratedPowerStage", False, {"switches": sws, "onResistancePoints": [rds]}),
        ("integratedPowerStage", False, {"switches": [sws[0], sws[0]]}),                       # two mains
        ("integratedPowerStage", False, {"switches": [sws[1]]}),                               # no main
        ("integratedPowerStage", False, {"switches": [sws[0], sws[1], sws[1]]}),               # two synchronous
        ("integratedPowerStage", True,  {"switches": [{**sws[0], "converterChannel": 1}, {**sws[0], "converterChannel": 2}]}),
        ("integratedPowerStage", False, {"switches": [{**sws[0], "currentLimits": [va]}]}),    # valley on main
        # 2027-01-01 (Alf ruling 251): the two switches of a resonant half-bridge
        ("integratedPowerStage", True,  {"switchCount": 2, "switches": [hbh, hbl]}),
        ("integratedPowerStage", True,  {"switches": [hbl, hbh]}),
        ("integratedPowerStage", False, {"switches": [hbh]}),                                  # half a pair
        ("integratedPowerStage", False, {"switches": [hbh, hbh]}),
        ("integratedPowerStage", False, {"switches": [hbh, sws[1]]}),                          # beside a rectifier
        ("integratedPowerStage", False, {"switches": [sws[0], hbl]}),                          # beside a main
        ("integratedPowerStage", False, {"switches": [hbh, hbl, sws[0]]}),
        ("integratedPowerStage", False, {"switches": [{**hbh, "currentLimits": [va]}, hbl]}),  # peak comparators only
        ("integratedPowerStage", False, {"switches": [sws[0], {**sws[1], "currentLimits": [pk]}]}),  # peak on synchronous
        ("integratedPowerStage", True,  {"switches": [{**sws[0], "semiconductorRef": "X"}]}),  # ref + rows: allowed since Alf ruling 216
        ("integratedPowerStage", False, {"switches": [{**sws[0], "role": "highSide"}]}),
        ("integratedPowerStage", True,  {"switches": [{**sws[0], "offStateLeakage": {"current": {"maximum": 1e-6}, "voltage": 42},
                                                       "bodyDiode": {"forwardVoltage": {"nominal": 0.7}, "current": 1}}]}),
        ("integratedPowerStage", False, {"switches": [{**sws[0], "currentLimits": [{**pk, "current": 1.02}]}]}),
        ("@root", True,  on_part(pcm_i, slopeCompensation={"ramp": {"kind": "perCycle", "amplitude": 0.45}})),
        ("@root", False, on_part(pcm_i)),                                             # internal sense: the ramp is required
        ("@root", False, on_part(pcm_i, slopeCompensation={"source": "internal"})),   # ... the source alone is not enough
        ("@root", True,  on_part({"controlScheme": "peakCurrentMode", "currentSense": {"switch": "main", "transresistance": 1/12}},
                                 slopeCompensation={"source": "internal", "ramp": {"kind": "notPrinted"}})),
        ("controlLaw", False, {"controlScheme": "peakCurrentMode", "currentSense": {**isns, "pin": "CS"}}),
        ("slopeCompensation", False, {"ramp": {"kind": "perCycle"}}),
        *((blk, False, {**law_, "slopeRamp": {"kind": "none"}})                       # the retired place, in either block
          for blk, law_ in (("controlLaw", pcm_i), ("behavioral", pcm_b))),
        ("controlLaw", True,  cot_p),
        ("behavioral", True,  {"controlScheme": "constantOnTime", "onTime": 1e-6, "minimumOffTime": 1e-7}),
        ("controlLaw", False, {**cot_p, "onTime": 1e-6}),
        ("behavioral", False, {**cot_p, "onTime": 1e-6}),
        ("controlLaw", False, {**cot_p, "minimumOffTime": 1e-7}),
        ("behavioral", False, {**cot_p, "minimumOffTime": 1e-7}),
        ("behavioral", False, {"controlScheme": "constantOnTime"}),
        ("controlLaw", False, {"controlScheme": "constantOnTime"}),
        ("controlLaw", True,  {**cot_p, "onTimeLaw": {"form": "outputOverInput", "k": 420e-9, "inputPin": "VIN", "outputPin": "VOS"}}),
        ("controlLaw", False, {**cot_p, "onTimeLaw": {"form": "outputOverInput", "k": 420e-9, "inputPin": "VIN"}}),
        ("controlLaw", False, {**cot_p, "feedbackReference": "external"}),
        ("controlLaw", True,  {"controlScheme": "constantOffTime", "currentSense": {"switch": "main", "transresistance": 0.08},
                               "offTimeLaw": {"form": "boostFrequencyResistor", "k": 4, "capacitance": 24e-12, "delay": 86e-9,
                                              "programmingPin": "FSW", "inputPin": "VIN", "outputPin": "VOUT"}}),
        ("controlLaw", False, {"controlScheme": "constantOffTime", "currentSense": {"pin": "CS", "internalGain": 1},
                               "offTimeLaw": {"form": "boostFrequencyResistor", "k": 4, "capacitance": 24e-12, "delay": 86e-9,
                                              "programmingPin": "FSW", "inputPin": "VIN", "outputPin": "VOUT"}}),
        ("controlLaw", True,  {"controlScheme": "hystereticCurrentMode", "currentRipple": {"nominal": 0.3}}),
        ("controlLaw", False, {"controlScheme": "hystereticCurrentMode"}),
        ("controlLaw", True,  {"controlScheme": "valleyCurrentConstantOnTime"}),
        ("electrical", True,  {"fixedOutput": {"voltage": {"nominal": 5}, "sensePin": "VOS"},
                               "modePin": {"pin": "FPWM", "levels": [{"logicLevel": "low", "lightLoad": "autoLightLoad"},
                                                                     {"logicLevel": "high", "lightLoad": "forcedPwm"}]}}),
        ("electrical", False, {"modePin": {"pin": "FPWM", "levels": [{"logicLevel": "low", "lightLoad": "pfm"},
                                                                     {"logicLevel": "high", "lightLoad": "forcedPwm"}]}}),
        ("electrical", False, {"modeSelect": {"pin": "FPWM", "low": "autoLightLoad", "high": "forcedPwm"}}),       # retired
        ("electrical", False, {"fixedOutput": {"voltage": 5, "sensePin": "VOS"}}),
        ("@root", True,  on_part(cot_p)),
        ("@root", False, {**part, "behavioral": cot_p}),
        ("@root", False, {"behavioral": cot_p}),                                                                  # part-only fields
        ("@root", False, on_part({"controlScheme": "constantOnTime", "onTime": 1e-6})),                           # one on-time on a part
        ("@root", False, {**part, "behavioral": {"controlScheme": "constantOnTime", "onTime": 1e-6}}),
        ("@root", False, on_part({**pcm_i, "slopeCompensation": 1e5}, slopeCompensation={"ramp": {"kind": "none"}})),
        ("@root", False, on_part(pcm_i, slopeCompensation=1e5)),                                                  # a bare V/s number
        ("@root", True,  on_part(pcm_i, slopeCompensation={"ramp": {"kind": "none"}})),
    ]
    # 2026-12-05 (Alf): SR two-level law + timers. Part side: dimensionWithTolerance fields;
    # behavioural side: one-level (threshold/hysteresis) XOR two-level (turnOn/turnOffThreshold).
    srp = {"turnOnThreshold": {"minimum": -0.3, "nominal": -0.24, "maximum": -0.175},
           "turnOffThreshold": {"minimum": -0.02, "nominal": -0.009, "maximum": -0.002},
           "rearmThreshold": {"minimum": 0.4, "nominal": 0.5, "maximum": 0.6},
           "minimumOnTime": {"minimum": 245e-9, "nominal": 375e-9, "maximum": 475e-9},
           "minimumOffTime": {"minimum": 200e-9, "nominal": 400e-9, "maximum": 595e-9},
           "maximumOffBlankingTime": {"minimum": 2.65e-6, "nominal": 3.68e-6, "maximum": 4.65e-6},
           "turnOnDelay": {"minimum": 40e-9, "nominal": 80e-9, "maximum": 120e-9},
           "turnOffDelay": {"nominal": 16e-9, "maximum": 35e-9}}
    sr1 = {"controlScheme": "synchronousRectifier", "sensing": "drainSource", "threshold": 0.0, "hysteresis": 0.005}
    sr2 = {"controlScheme": "synchronousRectifier", "sensing": "drainSource",
           "turnOnThreshold": -0.24, "turnOffThreshold": -0.009, "minimumOnTime": 375e-9, "minimumOffTime": 400e-9}
    B = "behavioral"
    sr_part = json.loads(json.dumps(part))
    sr_part["manufacturerInfo"]["datasheetInfo"]["electrical"]["syncRectifier"] = srp
    sr_ton = json.loads(json.dumps(part))
    sr_ton["manufacturerInfo"]["datasheetInfo"]["electrical"]["syncRectifier"] = {"minimumOnTime": srp["minimumOnTime"]}
    sr2_no_timers = {k: v for k, v in sr2.items() if k not in ("minimumOnTime", "minimumOffTime")}
    cases += [
        ("syncRectifier", True,  srp),
        ("syncRectifier", False, {**srp, "turnOffThreshold": -0.009}),     # bare number: type changed
        ("syncRectifier", False, {**srp, "minimumOnTime": 375e-9}),
        (B, True,  sr1),
        (B, True,  sr2),
        (B, True,  {**sr1, "minimumOnTime": 375e-9}),                       # timers allowed with the one-level form
        (B, False, {**sr2, "threshold": 0.0}),                              # both forms at once
        (B, False, {**sr2, "hysteresis": 0.005}),
        (B, False, {k: v for k, v in sr2.items() if k != "turnOffThreshold"}),   # turnOn without turnOff
        (B, False, {k: v for k, v in sr2.items() if k != "turnOnThreshold"}),    # turnOff without turnOn
        (B, False, {**sr2, "minimumOnTime": 0}),
        ("@root", True,  sr_part),                                          # the printed law is electrical.syncRectifier
        ("@root", True,  sr_ton),
        ("@root", False, {**sr_part, B: {"controlScheme": "synchronousRectifier", "sensing": "drainSource"}}),   # no behavioral on a part
        ("@root", False, {**sr_part, B: sr2}),                              # part states them; behavioral repeats
        ("@root", False, {**sr_ton, B: {**sr2_no_timers, "minimumOffTime": 400e-9}}),  # only minimumOnTime stated
        ("controlLaw", False, {"controlScheme": "synchronousRectifier", "sensing": "drainSource"}),
        ("@root", False, {**sr_ton, B: {**sr2_no_timers, "minimumOnTime": 375e-9}}),
    ]
    # 2026-12-12 (Alf): pinsByPackage beside pins; synchronization.phaseShift
    def with_pkg(entries):
        d = json.loads(json.dumps(part))
        d["manufacturerInfo"]["datasheetInfo"]["pinsByPackage"] = entries
        return d
    pk = {"package": "QFN-28", "orderableCodes": ["LM5175RHFR"], "pins": [{"pin": "3", "name": "RT/SYNC", "function": "rt"}]}
    cases += [
        ("@root", True,  with_pkg([{**pk, "package": "HTSSOP-28", "orderableCodes": ["LM5175PWPR"]}, pk])),
        ("@root", True,  with_pkg([{k: v for k, v in pk.items() if k != "orderableCodes"}])),
        ("@root", False, with_pkg([{k: v for k, v in pk.items() if k != "package"}])),
        ("@root", False, with_pkg([{k: v for k, v in pk.items() if k != "pins"}])),
        ("@root", False, with_pkg([{**pk, "pins": []}])),
        ("@root", False, with_pkg([{**pk, "pins": [{"pin": "3", "function": "rt"}]}])),       # name is required, as in pins
        ("@root", False, with_pkg([{**pk, "orderableCodes": [{"code": "LM5175RHFR"}]}])),      # codes, not orderableCode objects
        ("@root", False, with_pkg([{**pk, "packing": "reel"}])),                              # closed
        ("@root", False, with_pkg([])),
        ("synchronization", True,  {"role": "masterSlave", "phaseShift": 180}),
        ("synchronization", False, {"role": "masterSlave", "phaseShift": "180deg"}),
        ("synchronization", False, {"role": "masterSlave", "phaseDelay": 180}),
    ]
    # DRAFT 2026-12-07: chargePump / idealDiodeController / pmic / motorDriver / wirelessPowerController blocks,
    # each allowed only on its own category; hotSwap.currentSenseRatio for protected high-side switches
    def with_cat(cat, blk=None, val=None):
        d = json.loads(json.dumps(part))
        if cat:
            d["manufacturerInfo"]["datasheetInfo"]["function"]["category"] = cat
        if blk:
            d["manufacturerInfo"]["datasheetInfo"]["electrical"][blk] = val
        return d
    cp = {"conversionRatios": [-1], "regulation": "unregulated", "maxOutputCurrent": 0.06,
          "outputResistance": {"nominal": 12.0}, "flyingCapacitorCount": 1}
    idd = {"forwardRegulationVoltage": {"nominal": 0.02}, "reverseTurnOffThreshold": {"nominal": -0.011},
           "reverseTurnOffDelay": {"nominal": 0.45e-6}}
    rails = [{"regulator": "switching", "topology": "buckConverter", "outputVoltage": {"minimum": 0.6, "maximum": 3.3},
              "maxOutputCurrent": 2.0}, {"regulator": "linear", "outputVoltage": {"nominal": 1.8}, "maxOutputCurrent": 0.3}]
    mot = {"motorTypes": ["brushedDc"], "outputStage": "hBridge", "outputStageCount": 1, "maxOutputCurrent": 3.6}
    wpc = {"role": "receiver", "standards": ["qi"], "maxPower": 15.0}
    cases += [
        ("@root", True,  with_cat("chargePump", "chargePump", cp)),
        ("@root", True,  with_cat("chargePump")),
        ("@root", False, with_cat(None, "chargePump", cp)),                  # llcController carrying a chargePump block
        ("chargePump", False, {**cp, "conversionRatios": [0]}),
        ("chargePump", False, {**cp, "conversionRatios": []}),
        ("chargePump", False, {**cp, "conversionRatios": [2, 2]}),
        ("chargePump", False, {**cp, "regulation": "ldo"}),
        ("chargePump", False, {**cp, "outputResistance": 12.0}),
        ("chargePump", False, {**cp, "inductance": 1e-6}),
        ("@root", True,  with_cat("idealDiodeController", "idealDiode", idd)),
        ("@root", False, with_cat("eFuse", "idealDiode", idd)),
        ("idealDiode", False, {**idd, "forwardRegulationVoltage": 0.02}),
        ("@root", True,  with_cat("pmic", "rails", rails)),
        ("@root", False, with_cat("pwmController", "rails", rails)),
        ("@root", False, with_cat("pmic", "rails", [])),
        ("pmicRail", False, {"regulator": "linear", "topology": "buckConverter"}),   # topology only on switching rails
        ("pmicRail", False, {"topology": "buckConverter"}),                            # regulator required
        ("pmicRail", False, {"regulator": "switching", "topology": "chargePump"}),     # not a PEAS topology
        ("@root", True,  with_cat("motorDriver", "motorDriver", mot)),
        ("@root", False, with_cat("gateDriver", "motorDriver", mot)),
        ("motorDriver", False, {**mot, "motorTypes": ["stepper", "stepper"]}),
        ("motorDriver", False, {**mot, "outputStage": "fullBridge"}),
        ("@root", True,  with_cat("wirelessPowerController", "wirelessPower", wpc)),
        ("@root", False, with_cat("pwmController", "wirelessPower", wpc)),
        ("wirelessPower", False, {**wpc, "role": "both"}),
        ("@root", True,  with_cat("highSideSwitch", "hotSwap", {"currentLimit": 7.0, "currentSenseRatio": {"nominal": 1250}})),
        ("@root", True,  with_cat("powerMux", "hotSwap", {"currentLimit": 4.5, "reverseBlocking": True})),
        ("@root", True,  with_cat("powerStage")),
        ("hotSwap", False, {"currentSenseRatio": 1250}),
    ]
    # PoE PD / PSE and USB charging-port controllers: each block allowed only on its own category
    pd = {"poeTypes": ["type1"], "maxPowerClass": 3, "maxPower": 12.95, "dcDcController": True, "detectionSignature": "externalResistor",
          "classProgramming": "externalResistor", "currentLimit": {"minimum": 0.405, "nominal": 0.45, "maximum": 0.505},
          "inrushCurrentLimit": {"minimum": 0.1, "nominal": 0.14, "maximum": 0.18}}
    pse = {"poeTypes": ["type1", "type2"], "pairSets": ["twoPairAlternativeA"], "disconnectMethod": "dcDisconnect",
           "passFet": "external"}
    ucp = {"chargingSchemes": ["dividerDp2V0Dm2V7", "dividerDp2V7Dm2V0", "bc12Dcp", "ydt1591Shorted",
                               "dividerDp1V2Dm1V2"], "autoDetect": True}
    cases += [
        ("@root", True,  with_cat("poePdController", "poePd", pd)),
        ("@root", True,  with_cat("poePdController")),
        ("@root", False, with_cat("hotSwapController", "poePd", pd)),
        ("@root", False, with_cat("poePseController", "poePd", pd)),         # a PSE carrying the PD block
        ("poePd", False, {**pd, "poeTypes": []}),
        ("poePd", False, {**pd, "poeTypes": ["type1", "type1"]}),
        ("poePd", False, {**pd, "poeTypes": ["802.3af"]}),
        ("poePd", False, {**pd, "maxPowerClass": 9}),
        ("poePd", False, {**pd, "dcDcController": "yes"}),
        ("poePd", False, {**pd, "currentLimit": 0.45}),                    # bare number: dimensionWithTolerance
        ("poePd", False, {**pd, "pairSets": ["fourPair"]}),                 # a PSE field on the PD block
        ("@root", True,  with_cat("poePseController", "poePse", pse)),
        ("@root", False, with_cat("poePdController", "poePse", pse)),
        ("poePse", False, {**pse, "passFet": "none"}),
        ("poePse", False, {**pse, "detectionSignature": "internal"}),       # a PD field on the PSE block
        ("@root", True,  with_cat("usbChargePortController", "usbChargePort", ucp)),
        ("@root", False, with_cat("loadSwitch", "usbChargePort", ucp)),
        ("usbChargePort", False, {**ucp, "chargingSchemes": []}),
        ("usbChargePort", False, {**ucp, "chargingSchemes": ["qc3"]}),
        ("usbChargePort", False, {**ucp, "currentLimit": 2.4}),             # the VBUS switch is electrical.hotSwap
    ]
    # 2026-12-10 (Alf, ABT #3543): four-switch buck-boost part form + its datasheet blocks
    fbb = {"controlScheme": "fourSwitchBuckBoost", "buckModulation": "valleyCurrentMode", "boostModulation": "peakCurrentMode",
           "modeSelection": {"kind": "inputVersusOutput", "inputSensePin": "VISNS", "outputSensePin": "VOSNS"},
           "currentSense": {"pin": "CS", "returnPin": "CSG", "internalGain": 5},
           "gateOutputs": {"buckHighSide": "HDRV1", "buckLowSide": "LDRV1", "boostHighSide": "HDRV2", "boostLowSide": "LDRV2"}}
    fsc = {"ramp": {"kind": "adaptiveCapacitor", "pin": "SLOPE", "transconductance": 2e-6,
                    "buckOffsetCurrent": 6e-6, "boostOffsetCurrent": 5e-6}}
    dwt = {"minimum": 0.6, "nominal": 0.7, "maximum": 0.76}
    ms = {"pin": "MODE", "sourceCurrent": {"nominal": 20e-6}, "levels": [
        {"fromVoltage": None, "lightLoad": "diodeEmulation", "overload": "cycleByCycle"},
        {"fromVoltage": dwt, "lightLoad": "diodeEmulation", "overload": "hiccup"}]}
    # 2026-12-10 COMP-to-PWM ruling: the comparator constant moved from behavioral.comparatorOffset to
    # electrical.controlInput, which a fourSwitchBuckBoost part must state with offset and gain
    ci_fbb = {"pin": "COMP", "offset": {"nominal": 1.6}, "gain": {"nominal": 1}}
    def fbb_part(law=fbb, ci=ci_fbb, sc=fsc):
        return on_part(law, **({"controlInput": ci} if ci else {}), **({"slopeCompensation": sc} if sc else {}))
    ramp_without = lambda k: {"ramp": {a: v for a, v in fsc["ramp"].items() if a != k}}
    L = "controlLaw"
    cases += [
        (L, True,  fbb),
        ("@root", True,  fbb_part()),
        ("@root", True,  fbb_part(sc={"source": "external", **fsc})),
        ("@root", False, fbb_part(ci=None)),                                          # no controlInput
        ("@root", False, fbb_part(ci={"pin": "COMP", "gain": {"nominal": 1}})),       # offset missing
        ("@root", False, fbb_part(ci={"pin": "COMP", "offset": {"nominal": 1.6}})),   # gain missing
        ("@root", False, fbb_part(sc=None)),                                          # no ramp
        ("@root", False, fbb_part(sc={"source": "external"})),
        ("@root", False, fbb_part(sc={"ramp": {"kind": "perCycle", "amplitude": 0.45}})),   # not the four-switch ramp
        ("@root", False, on_part(pcm_p, slopeCompensation=fsc)),                      # the four-switch ramp on another law
        ("@root", False, on_part(None, slopeCompensation=fsc)),                       # ... or without a law
        (L, False, {**fbb, "comparatorOffset": 1.6}),                                 # the retired fields
        (L, False, {**fbb, "slopeCompensation": fsc["ramp"]}),
        ("@root", False, {"behavioral": fbb}),                                        # a part's law only
        ("behavioral", False, fbb),
        (L, False, {**fbb, "switchingFrequency": 3e5}),                               # a design value in the block
        ("slopeCompensation", False, {"ramp": {**fsc["ramp"], "capacitance": 100e-12}}),  # C_SLOPE
        *(("slopeCompensation", False, ramp_without(k)) for k in fsc["ramp"]),
        (L, False, {**fbb, "currentSense": {"pin": "CS", "internalGain": 5}}),        # returnPin missing
        (L, False, {**fbb, "buckModulation": "constantOnTime"}),
        (L, False, {**fbb, "modeSelection": {**fbb["modeSelection"], "kind": "modePin"}}),
        (L, False, {k: v for k, v in fbb.items() if k != "gateOutputs"}),
        ("oscillator", True,  {"programming": "resistor", "programmingPin": "RT/SYNC",
                               "frequencyEquation": {"form": "reciprocalLinearR", "a": 37e-12, "b": 200e-9,
                                                     "validRange": {"minimum": 1e5, "maximum": 6e5}}}),
        ("oscillator", False, {"programming": "capacitor",
                               "frequencyEquation": {"form": "reciprocalLinearR", "a": 37e-12, "b": 200e-9,
                                                     "validRange": {"minimum": 1e5, "maximum": 6e5}}}),
        ("oscillator", False, {"programming": "resistor", "frequencyEquation": {"form": "reciprocalLinearR", "a": 37e-12,
                                                                                "validRange": {"minimum": 1e5, "maximum": 6e5}}}),
        ("oscillator", False, {"programming": "resistor", "frequencyEquation": {"form": "reciprocalQuadraticR", "a": 1, "b": 1,
                                                                                "validRange": {"minimum": 1e5, "maximum": 6e5}}}),
        ("gateDrive", True,  {"deadTimes": [{"edge": "highSideOffToLowSideOn", "value": {"nominal": 55e-9}},
                                            {"edge": "lowSideOffToHighSideOn", "value": {"nominal": 55e-9}}]}),
        ("gateDrive", False, {"bootstrap": {"uvloThreshold": 3.4, "uvloHysteresis": 0.15}}),          # retired: uvlo[], side floating
        ("electrical", True,  {"uvlo": [{"side": "floating", "stopThreshold": 2.73, "hysteresisVoltage": 0.28, "refreshThreshold": 4.45}]}),
        ("electrical", True,  {"uvlo": [{"side": "floating", "stopThreshold": 3.4, "hysteresisVoltage": 0.15}]}),
        ("electrical", False, {"uvlo": [{"side": "input", "stopThreshold": 2.73, "refreshThreshold": 4.45}]}),   # floating only
        ("electrical", False, {"uvlo": [{"stopThreshold": 2.73, "refreshThreshold": 4.45}]}),
        ("electrical", False, {"uvlo": [{"side": "floating", "startThreshold": 3, "stopThreshold": 2.73, "hysteresisVoltage": 0.28}]}),   # one fact twice
        ("electrical", False, {"uvlo": [{"side": "floating", "stopThreshold": 2.73, "hysteresisVoltage": -0.28}]}),
        ("electrical", False, {"uvlo": [{"side": "floating", "stopThreshold": 2.73, "refreshThreshold": 0}]}),
        ("gateDrive", False, {"deadTimes": [{"edge": "highToLow", "value": {"nominal": 55e-9}}]}),
        ("currentMode", True,  {"maxThresholdVoltage": 0.17, "valleyLimitVoltage": -0.076}),
        ("softStart", True,  {"pin": "SS", "chargeCurrent": {"minimum": 4.3e-6, "nominal": 5.65e-6, "maximum": 7.25e-6},
                              "clampVoltage": 1.27, "referenceOffset": -0.015, "reference": "lowerOfSoftStartAndReference"}),
        ("softStart", False, {"pin": "SS", "chargeCurrent": 5.65e-6, "reference": "lowerOfSoftStartAndReference"}),
        ("softStart", False, {"pin": "SS", "chargeCurrent": {"nominal": 5.65e-6}, "reference": "sumOfSoftStartAndReference"}),
        ("averageCurrentLimit", True,  {"positivePin": "ISNS(+)", "negativePin": "ISNS(-)", "threshold": {"nominal": 0.05},
                                        "transconductance": 1e-3, "action": "dischargeSoftStart"}),
        ("averageCurrentLimit", False, {"positivePin": "ISNS(+)", "negativePin": "ISNS(-)", "threshold": {"nominal": 0.05},
                                        "transconductance": 1e-3, "action": "limitPeak"}),
        ("biasRegulator", True,  {"outputPin": "VCC", "inputPin": "VIN", "regulationVoltage": {"nominal": 7.35},
                                  "currentLimit": 0.065, "dropoutResistance": 9.3,
                                  "auxiliaryInput": {"pin": "BIAS", "switchoverVoltage": {"nominal": 8}}}),
        ("biasRegulator", False, {"outputPin": "VCC", "inputPin": "VIN", "regulationVoltage": 7.35}),
        ("modePin", True,  ms),
        ("modePin", True,  {**ms, "levels": ms["levels"][1:]}),                     # null not required on level 1
        ("modePin", False, {**ms, "levels": [ms["levels"][1], ms["levels"][0]]}),   # null only on the first level
        ("modePin", False, {**ms, "levels": []}),
        ("modePin", False, {**ms, "levels": [{**ms["levels"][1], "lightLoad": "pfm"}]}),
        ("frequencyDither", True,  {"pin": "DITH", "current": 10.5e-6, "upperThreshold": 1.27, "lowerThreshold": 1.16, "deviation": 0.05}),
        ("frequencyDither", False, {"pin": "DITH", "current": 10.5e-6, "upperThreshold": 1.27, "lowerThreshold": 1.16, "deviation": 5}),
    ]
    # 2026-12-10 (Alf, COMP-to-PWM ruling): electrical.controlInput, two oscillator laws, an open frequency bound
    ci = {"pin": "COMP", "offset": {"nominal": 1.4}, "gain": {"nominal": 0.33}}
    vr = {"minimum": 5e4, "maximum": 7.5e5}
    acc = {"frequency": {"minimum": 406e3, "nominal": 475e3, "maximum": 550e3}, "conditions": {"timingResistance": 40e3}}
    prc = {"form": "polynomialRC", "kFC": 0.058, "kF2": 8e-19, "kF": 1.4e-13, "k0": -1.5e-7, "kC": 1700, "kC2": -4e12,
           "validRange": {"minimum": 35e3, "maximum": 1e6}}
    cases += [
        ("controlInput", True,  ci),
        ("controlInput", True,  {"pin": "COMP"}),                                     # offset and gain not printed
        ("controlInput", True,  {"pin": "CTL", "offset": {"minimum": 1.3, "nominal": 1.5, "maximum": 1.7}}),
        ("controlInput", True,  {"pin": "COMP", "offset": {"nominal": 1.15},
                                 "gain": {"minimum": 0.31746, "nominal": 0.33333, "maximum": 0.35088}}),
        ("controlInput", True,  {"pin": "COMP", "offset": {"nominal": -0.2}, "gain": {"nominal": 1}}),   # signed offset
        ("controlInput", False, {"offset": {"nominal": 1.4}, "gain": {"nominal": 0.33}}),               # pin missing
        ("controlInput", False, {**ci, "pin": ""}),
        ("controlInput", False, {**ci, "gain": {"nominal": 0}}),
        ("controlInput", False, {**ci, "gain": {"minimum": -0.1, "nominal": 0.33}}),
        ("controlInput", False, {**ci, "gain": 0.33}),                                # bare number
        ("controlInput", False, {**ci, "offset": 1.4}),                               # bare number
        ("controlInput", False, {**ci, "offset": {"nominal": 1.4, "typical": 1.4}}),  # dimensionWithTolerance is sealed
        ("controlInput", False, {**ci, "valley": {"nominal": 1}}),                    # closed object
        ("electrical", True,  {"controlInput": ci}),
        ("electrical", False, {"controlInput": "COMP"}),
        ("currentMode", False, {"controlInput": ci}),                                 # not the PoE draft's place
        ("oscillator", True,  {"programming": "resistor", "programmingPin": "RT",
                               "frequencyEquation": {"form": "inverseROffset", "k": 5.2e9, "r0": 948, "validRange": vr}}),
        ("oscillator", True,  {"programming": "resistor",
                               "frequencyEquation": {"form": "inverseROffset", "k": 5.2e9, "r0": -100, "validRange": vr}}),
        ("oscillator", False, {"programming": "resistor",
                               "frequencyEquation": {"form": "inverseROffset", "k": 5.2e9, "validRange": vr}}),          # r0 missing
        ("oscillator", False, {"programming": "resistor",
                               "frequencyEquation": {"form": "inverseROffset", "k": 0, "r0": 948, "validRange": vr}}),
        ("oscillator", False, {"programming": "capacitor",
                               "frequencyEquation": {"form": "inverseROffset", "k": 5.2e9, "r0": 948, "validRange": vr}}),
        ("oscillator", False, {"programming": "resistor",
                               "frequencyEquation": {"form": "inverseROffset", "k": 5.2e9, "r0": 948}}),                 # no range
        # retired: the same law as reciprocalLinearR with a and b swapped (2026-12-13)
        ("oscillator", False, {"programming": "resistor", "programmingPin": "RT",
                               "frequencyEquation": {"form": "inverseAffineR", "a": 2.16e-8, "b": 8.6e-12, "validRange": vr}}),
        ("oscillator", True,  {"programming": "resistor", "programmingPin": "RT",
                               "frequencyEquation": {"form": "reciprocalLinearR", "a": 8.6e-12, "b": 2.16e-8, "validRange": vr}}),
        ("oscillator", False, {"programming": "resistor",
                               "frequencyEquation": {"form": "reciprocalLinearR", "a": 0, "b": 2.16e-8, "validRange": vr}}),
        ("oscillator", False, {"programming": "resistor",
                               "frequencyEquation": {"form": "reciprocalLinearR", "a": 8.6e-12, "validRange": vr}}),      # b missing
        ("oscillator", False, {"programming": "resistorCapacitor",
                               "frequencyEquation": {"form": "reciprocalLinearR", "a": 8.6e-12, "b": 2.16e-8, "validRange": vr}}),
        ("oscillator", False, {"programming": "resistor",
                               "frequencyEquation": {"form": "reciprocalLinearR", "a": 8.6e-12, "b": 2.16e-8, "r0": 1, "validRange": vr}}),
        ("oscillator", True,  {"programming": "resistor", "programmingPin": "SYNCIN/RT",
                               "frequencyEquation": {"form": "inverseR", "k": 9e9, "validRange": {"maximum": 1e6}}}),
        # 2026-12-12 (Alf): polynomialRC, TPS40210 SLUS772G Eq.14 in SI
        ("oscillator", True,  {"programming": "resistorCapacitor", "programmingPin": "RC", "frequencyEquation": prc}),
        ("oscillator", True,  {"programming": "resistorCapacitor", "frequencyEquation": {**prc, "kF2": 0, "k0": 1.5e-7}}),
        *[("oscillator", False, {"programming": "resistorCapacitor",
                                 "frequencyEquation": {k: v for k, v in prc.items() if k != gone}})               # one missing
          for gone in prc],
        ("oscillator", False, {"programming": "resistorCapacitor", "frequencyEquation": {**prc, "kF3": 0}}),      # closed object
        ("oscillator", False, {"programming": "resistorCapacitor", "frequencyEquation": {**prc, "kFC": "5.8e-2"}}),
        ("oscillator", False, {"programming": "resistor", "frequencyEquation": prc}),                             # needs R and C
        ("oscillator", False, {"programming": "capacitor", "frequencyEquation": prc}),
        # 2026-12-12 (Alf): frequencyAccuracy, LM3481 SNVS346I p.5 (RFA) and TPS40210 SLUS772G p.5 (RRC, CRC)
        ("oscillator", True,  {"programming": "resistor", "frequencyAccuracy": acc}),
        ("oscillator", True,  {"programming": "resistorCapacitor", "frequencyEquation": prc, "frequencyAccuracy": {
            "frequency": {"minimum": 260e3, "nominal": 300e3, "maximum": 340e3},
            "conditions": {"timingResistance": 182e3, "timingCapacitance": 330e-12}}}),
        ("oscillator", True,  {"programming": "capacitor", "frequencyAccuracy": {**acc, "conditions": {"timingCapacitance": 1e-10}}}),
        ("oscillator", True,  {"programming": "resistor",
                               "frequencyAccuracy": {**acc, "frequency": {"nominal": 475e3, "maximum": 550e3}}}),   # no printed min
        ("oscillator", False, {"programming": "fixed", "fixedFrequency": {"nominal": 1e5}, "frequencyAccuracy": acc}),
        ("oscillator", False, {"programming": "variable", "frequencyAccuracy": acc}),
        ("oscillator", False, {"programming": "resistor", "frequencyAccuracy": {"frequency": acc["frequency"]}}),
        ("oscillator", False, {"programming": "resistor", "frequencyAccuracy": {"conditions": acc["conditions"]}}),
        ("oscillator", False, {"programming": "resistor", "frequencyAccuracy": {**acc, "conditions": {}}}),      # R_T or C_T
        ("oscillator", False, {"programming": "resistor", "frequencyAccuracy": {**acc, "conditions": {"timingResistance": 0}}}),
        ("oscillator", False, {"programming": "resistor", "frequencyAccuracy": {
            **acc, "conditions": {"timingResistance": 40e3, "temperature": 25}}}),                                # closed
        ("oscillator", False, {"programming": "resistor", "frequencyAccuracy": {**acc, "tolerance": 0.15}}),      # closed
        ("oscillator", False, {"programming": "resistor", "frequencyAccuracy": {**acc, "frequency": 475e3}}),     # bare number
        ("oscillator", False, {"programming": "resistor", "frequencyAccuracy": {
            **acc, "frequency": {"typical": 475e3}}}),                                                            # sealed
        ("frequencyRange", True,  {"maximum": 1e6}),
        ("frequencyRange", True,  {"minimum": 1e5}),
        ("frequencyRange", True,  {"minimum": 1e5, "maximum": 1e6}),
        ("frequencyRange", False, {}),                                                # at least one bound
        ("frequencyRange", False, {"maximum": 0}),
        ("frequencyRange", False, {"maximum": 1e6, "minimumNotPrinted": True}),
    ]
    # 2026-12-12 (Alf): primarySideRegulated + gateDriveOutput.single.pullUpCurrent. Test inputs, not part data.
    def edit(doc, path, **kw):
        """Deep copy of doc with the object at path (list of keys) updated by kw; a value of None drops the key."""
        doc = json.loads(json.dumps(doc))
        at = doc
        for k in path:
            at = at[k]
        for k, val in kw.items():
            at.pop(k, None) if val is None else at.__setitem__(k, val)
        return doc
    knee = {"kind": "kneeSample", "pin": "VS", "regulationLevel": {"nominal": 4}}
    fbi = {"kind": "feedbackCurrent", "pin": "FB", "controlLawGain": 2e5, "controlLawOffset": 5,
           "inputResistance": {"nominal": 1e4}, "inputOffset": {"nominal": 0.5}}
    sfet = {"kind": "senseFetResistor", "pin": "IPK", "equivalentThreshold": {"nominal": 500}, "shortedPeakCurrent": {"nominal": 0.5},
            "shortedResistanceMax": 200, "resistanceMin": 900}
    psr = {"controlScheme": "primarySideRegulated", "voltageFeedback": knee,
           "modulationLaw": {"frequencyInterpolation": "linear", "belowFirstPoint": "hold", "points": [
               {"controlVoltage": 1, "frequency": 1e3, "peakThreshold": 0.2}, {"controlVoltage": 5, "frequency": 1e5, "peakThreshold": 0.8}]},
           "constantCurrent": {"demagDutyLimit": {"nominal": 0.4}},
           "currentSense": {"kind": "shunt", "pin": "CS", "internalGain": 1},
           "lineCompensation": {"currentRatio": {"nominal": 25}},
           "cableCompensation": {"kind": "programmable", "pin": "CBC", "maxPinVoltage": {"nominal": 3}, "maxVsShift": {"nominal": 0.3},
                                 "internalResistance": 28e3, "mirrorResistance": 3e3},
           "valley": {"zeroCrossingTimeout": {"nominal": 2e-6}, "negativeClampLevel": {"nominal": -0.25}},
           "startup": {"limitedCycles": 3, "specialMode": {"entryVsLevel": 1.3, "exitVsLevel": 1.4, "peakFraction": 0.6, "demagDutyLimit": 0.7}}}
    psr_fb = edit(psr, [], voltageFeedback=fbi, cableCompensation={"kind": "fixed", "vsShiftAtFullLoad": {"nominal": 0.2}})
    psr_fet = edit(psr, [], currentSense=sfet, modulationLaw=None)
    psr_min = edit(psr, [], modulationLaw=None, lineCompensation=None, cableCompensation=None, startup=None)
    cases += [("controlLaw", True, d) for d in (psr, psr_fb, psr_fet, psr_min, edit(psr_fb, ["voltageFeedback"], inputResistance=None, inputOffset=None),
                                                edit(psr, ["startup"], specialMode=None), edit(psr, ["modulationLaw"], frequencyInterpolation="logarithmic", belowFirstPoint="unmodelled"))]
    leb = {"nominal": 2e-7}
    cases += [("@root", True, on_part(psr, leadingEdgeBlanking=leb)), ("@root", False, {**part, "behavioral": psr}), ("@root", False, {"behavioral": psr}),   # a part's law only
              ("@root", False, on_part(psr)), ("@root", False, on_part(psr, leadingEdgeBlanking=0)),                    # the part states its blanking
              ("controlLaw", False, edit(psr, [], leadingEdgeBlanking=leb)), ("controlLaw", False, edit(psr, [], controlLaw=psr["modulationLaw"]))]   # retired places
    every = {(): ("controlScheme", "voltageFeedback", "constantCurrent", "currentSense", "valley"),
             ("modulationLaw",): ("points", "frequencyInterpolation", "belowFirstPoint"),
             ("modulationLaw", "points", 0): ("controlVoltage", "frequency", "peakThreshold"),
             ("constantCurrent",): ("demagDutyLimit",), ("lineCompensation",): ("currentRatio",),
             ("valley",): ("zeroCrossingTimeout", "negativeClampLevel"), ("startup",): ("limitedCycles",),
             ("startup", "specialMode"): ("entryVsLevel", "exitVsLevel", "peakFraction", "demagDutyLimit")}
    unions = [(psr, "voltageFeedback", ("kind", "pin", "regulationLevel")),
              (psr_fb, "voltageFeedback", ("kind", "pin", "controlLawGain", "controlLawOffset")),
              (psr, "currentSense", ("kind", "pin", "internalGain")),
              (psr_fet, "currentSense", ("kind", "pin", "equivalentThreshold", "shortedPeakCurrent", "shortedResistanceMax", "resistanceMin")),
              (psr, "cableCompensation", ("kind", "pin", "maxPinVoltage", "maxVsShift", "internalResistance", "mirrorResistance")),
              (psr_fb, "cableCompensation", ("kind", "vsShiftAtFullLoad"))]
    for path, required in every.items():                                                                # missing field, extra key
        cases += [("controlLaw", False, edit(psr, path, **{k: None})) for k in required] + [("controlLaw", False, edit(psr, path, extra=1))]
    for doc, key, required in unions:                                                                   # ... and wrong kind, empty pin
        cases += [("controlLaw", False, edit(doc, [key], **{k: None})) for k in required]
        cases += [("controlLaw", False, edit(doc, [key], extra=1)), ("controlLaw", False, edit(doc, [key], kind="other"))]
        if "pin" in required:
            cases.append(("controlLaw", False, edit(doc, [key], pin="")))
    bad = {"negative": {"nominal": -1}, "zero": {"maximum": 0}, "low": {"minimum": 0, "nominal": 1e-9}}
    cases += [("@root", False, on_part(psr, leadingEdgeBlanking=b)) for b in bad.values()]
    for doc, path, key in ((psr, ["voltageFeedback"], "regulationLevel"), (psr_fb, ["voltageFeedback"], "inputResistance"),
                           (psr_fb, ["voltageFeedback"], "inputOffset"), (psr, ["constantCurrent"], "demagDutyLimit"),
                           (psr_fet, ["currentSense"], "equivalentThreshold"), (psr_fet, ["currentSense"], "shortedPeakCurrent"),
                           (psr, ["lineCompensation"], "currentRatio"), (psr, ["cableCompensation"], "maxPinVoltage"),
                           (psr, ["cableCompensation"], "maxVsShift"), (psr, ["valley"], "zeroCrossingTimeout")):
        cases += [("controlLaw", False, edit(doc, path, **{key: b})) for b in bad.values()] + [("controlLaw", False, edit(doc, path, **{key: 1}))]
    for doc, path, key in ((psr_fb, ["voltageFeedback"], "controlLawGain"), (psr_fb, ["voltageFeedback"], "controlLawOffset"),
                           (psr, ["modulationLaw", "points", 0], "frequency"), (psr, ["modulationLaw", "points", 0], "peakThreshold"),
                           (psr, ["currentSense"], "internalGain"), (psr_fet, ["currentSense"], "shortedResistanceMax"),
                           (psr_fet, ["currentSense"], "resistanceMin"), (psr, ["cableCompensation"], "internalResistance"),
                           (psr, ["cableCompensation"], "mirrorResistance"), (psr, ["startup"], "limitedCycles"),
                           (psr, ["startup", "specialMode"], "entryVsLevel"), (psr, ["startup", "specialMode"], "exitVsLevel"),
                           (psr, ["startup", "specialMode"], "peakFraction"), (psr, ["startup", "specialMode"], "demagDutyLimit")):
        cases += [("controlLaw", False, edit(doc, path, **{key: 0})), ("controlLaw", False, edit(doc, path, **{key: "1"}))]
    cases += [("controlLaw", False, d) for d in (
        edit(psr, ["modulationLaw"], points=[]), edit(psr, ["modulationLaw"], points=psr["modulationLaw"]["points"][:1]),
        edit(psr, ["modulationLaw"], points={}), edit(psr, ["modulationLaw"], frequencyInterpolation="cubic"), edit(psr, ["modulationLaw"], belowFirstPoint="zero"),
        edit(psr, ["modulationLaw", "points", 0], controlVoltage=-1), edit(psr, ["modulationLaw", "points", 0], controlVoltage="1"),
        edit(psr, ["constantCurrent"], demagDutyLimit={"nominal": 1}), edit(psr, ["constantCurrent"], demagDutyLimit={"minimum": 0.4, "maximum": 1}),
        edit(psr, ["constantCurrent"], demagDutyLimit={"minimum": 1}),
        edit(psr, ["valley"], negativeClampLevel={"nominal": 0.25}), edit(psr, ["valley"], negativeClampLevel={"minimum": 0}),
        edit(psr, ["valley"], negativeClampLevel={"minimum": -0.3, "maximum": 0}), edit(psr, ["valley"], negativeClampLevel=-0.25),
        edit(psr_fb, ["cableCompensation"], vsShiftAtFullLoad=0.2),
        edit(psr, ["startup"], limitedCycles=2.5), edit(psr, ["startup", "specialMode"], peakFraction=1.1), edit(psr, ["startup", "specialMode"], demagDutyLimit=1),
        edit(psr, [], switchingFrequency=1e5), edit(psr, [], currentSenseGain=1), edit(psr, [], driveHigh=12), edit(psr, [], controlScheme="quasiResonant"),
        *(edit(psr, [], **{k: 1}) for k in ("voltageFeedback", "modulationLaw", "constantCurrent", "currentSense", "lineCompensation", "cableCompensation", "valley", "startup")),
        edit(psr, ["startup"], specialMode=1), edit(psr, ["modulationLaw"], points=[1, 2]))]
    for doc, path in ((psr, "voltageFeedback"), (psr_fb, "voltageFeedback"), (psr, "currentSense"), (psr_fet, "currentSense"), (psr, "cableCompensation")):
        cases.append(("controlLaw", False, edit(doc, [path], pin=1)))
    sc = {"atMinimumThreshold": {"nominal": 0.02}, "atMaximumThreshold": {"nominal": 0.04}}
    one = {"kind": "single", "pin": "DRV"}
    cases += [("gateDriveOutput", ok, {**one, "pullUpCurrent": v}) for ok, v in (
        (True, {"minimum": 0.02, "nominal": 0.025}), (True, {"thresholdScaled": sc}), (False, 0.025), (False, {}), (False, {"nominal": -0.02}),
        (False, {"minimum": 0}), (False, {"maximum": 0}), (False, {"thresholdScaled": sc, "nominal": 0.02}), (False, {"thresholdScaled": 1}),
        (False, {"thresholdScaled": {**sc, "extra": 1}}), (False, {"thresholdScaled": {**sc, "atMinimumThreshold": {"nominal": 0}}}),
        (False, {"thresholdScaled": {**sc, "atMinimumThreshold": {"minimum": 0}}}), (False, {"thresholdScaled": {**sc, "atMinimumThreshold": {"maximum": 0}}}),
        (False, {"thresholdScaled": {**sc, "atMaximumThreshold": {"nominal": 0}}}), (False, {"thresholdScaled": {**sc, "atMaximumThreshold": {"minimum": 0}}}),
        (False, {"thresholdScaled": {**sc, "atMaximumThreshold": {"maximum": 0}}}), (False, {"thresholdScaled": {**sc, "atMinimumThreshold": 0.02}}), (False, {"thresholdScaled": {**sc, "atMaximumThreshold": 0.02}}),
        (False, {"thresholdScaled": {"atMinimumThreshold": {"nominal": 0.02}}}),
        (False, {"thresholdScaled": {"atMaximumThreshold": {"nominal": 0.02}}}))]
    cases += [("gateDriveOutput", False, {"kind": "split", "sourcePin": "OUTH", "sinkPin": "OUTL", "pullUpResistance": {"nominal": 1},   # single only
                                          "pullDownResistance": {"nominal": 1}, "pullUpCurrent": {"nominal": 0.02}})]
    # Alf 2026-12-12 / 13: enable pin, zero-cross comparator, resistor-programmed slope ramp.
    en = {"pin": "UVLO", "startThreshold": {"nominal": 1.2}}
    zc = {"positivePin": "CSP", "negativePin": "CSN", "threshold": {"nominal": 0.006}}
    # Alf 2026-12-14: diode emulation forced below a soft-start voltage (LM5122 1.2 V), a plain positive number.
    sst = {"pin": "SS", "chargeCurrent": {"nominal": 1e-5}, "reference": "lowerOfSoftStartAndReference"}
    cases += [("softStart", ok, i) for ok, i in (
        (True, sst), (True, {**sst, "diodeEmulationBelow": 1.2}), (False, {**sst, "diodeEmulationBelow": 0}),
        (False, {**sst, "diodeEmulationBelow": -1.2}), (False, {**sst, "diodeEmulationBelow": {"nominal": 1.2}}),
        (False, {**sst, "diodeEmulationBelow": None}))]
    pr = {"kind": "programmedByResistor", "k": 6e9, "programmingPin": "SLOPE"}
    without = lambda o, k: {a: b for a, b in o.items() if a != k}
    cases += [("pinThreshold", ok, i) for ok, i in (
        (True, en), (True, {**en, "standbyThreshold": {"nominal": 0.4}, "hysteresisCurrent": {"nominal": 1e-5}}),
        (True, {**en, "stopThreshold": {"nominal": 1.1}}), (True, {**en, "hysteresisVoltage": {"nominal": 0.1}}),
        (False, {**en, "stopThreshold": {"nominal": 1.1}, "hysteresisVoltage": {"nominal": 0.1}}),                        # one fact twice
        (False, {**en, "hysteresisVoltage": 0.1}), (False, {**en, "pin": ""}),
        (False, without(en, "pin")), (False, without(en, "startThreshold")), (False, {**en, "startThreshold": 1.2}), (False, {**en, "extra": 1}))]
    cases += [("zeroCrossDetection", ok, i) for ok, i in (
        (True, zc), (True, {**zc, "threshold": {"nominal": -0.005}}), (False, {**zc, "extra": 1}), (False, {**zc, "threshold": 0.006}),
        *((False, without(zc, k)) for k in zc))]
    # Alf 2026-12-14: the gate of a disconnect switch (LM5121 DG): all five facts or no block.
    dsg = {"gatePin": "DG", "sourcePin": "DS", "supplyPin": "VIN", "chargeCurrent": {"nominal": 25e-6},
           "levelAboveSupply": {"minimum": 9.5, "nominal": 10.5, "maximum": 11.5}}
    cases += [("disconnectSwitchGate", ok, i) for ok, i in (
        (True, dsg), (False, {**dsg, "extra": 1}), (False, {**dsg, "gatePin": ""}), (False, {**dsg, "chargeCurrent": 25e-6}),
        (False, {**dsg, "levelAboveSupply": 10.5}), *((False, without(dsg, k)) for k in dsg))]
    cases += [("electrical", True, {"disconnectSwitchGate": dsg}), ("electrical", False, {"disconnectSwitchGate": {}})]
    # ruling 180 draft: the disconnect switch's gate-source detection (LM5121 VGS-DET, SNVS963C p7). Test inputs, not part data.
    gsd = {"threshold": {"minimum": 4.0, "nominal": 5.4, "maximum": 6.5}, "hysteresis": {"nominal": 0.2}, "supplyVoltage": 12.0}
    cases += [("disconnectSwitchGate", ok, i) for ok, i in (
        (True, {**dsg, "gateSourceDetection": gsd}), (True, {**dsg, "gateSourceDetection": {"threshold": {"nominal": 5.4}}}),
        (False, {**dsg, "gateSourceDetection": {}}), (False, {**dsg, "gateSourceDetection": {**gsd, "extra": 1}}),
        (False, {**dsg, "gateSourceDetection": {**gsd, "threshold": 5.4}}), (False, {**dsg, "gateSourceDetection": {**gsd, "hysteresis": 0.2}}),
        (False, {**dsg, "gateSourceDetection": without(gsd, "threshold")}), (False, {**dsg, "gateSourceDetection": {**gsd, "supplyVoltage": "12 V"}}))]
    # ruling 175 draft: a gate driver's bootstrap charge pump (LM25122-Q1 BST, SNVSAF0B p8 / p18). Test inputs, not part data.
    bcp = {"bootPin": "BST", "switchNodePin": "SW",
           "chargeCurrent": {"current": {"minimum": 100e-6, "nominal": 200e-6}, "switchNodeVoltage": 9.0, "levelAboveSwitchNode": 5.0},
           "regulation": [{"switchNodeVoltage": 9.0, "level": {"minimum": 5.3, "nominal": 6.2, "maximum": 6.75}, "loadCurrent": 70e-6},
                          {"switchNodeVoltage": 12.0, "level": {"minimum": 7.0, "nominal": 8.5, "maximum": 9.0}, "loadCurrent": 70e-6}],
           "enabledBy": ["enable", "inputUvlo"]}
    bcl = bcp["regulation"][1]
    cases += [("bootstrapChargePump", ok, i) for ok, i in (
        (True, bcp), (True, {**bcp, "chargeCurrent": {"current": {"nominal": 200e-6}}}), (True, {**bcp, "regulation": [without(bcl, "loadCurrent")]}),
        (True, {**bcp, "enabledBy": ["inputUvlo"]}), (True, {**bcp, "enabledBy": ["enable", "inputUvlo", "gateSourceDetection"]}),
        (False, {**bcp, "enabledBy": ["gateSourceDetection", "gateSourceDetection"]}), (False, {**bcp, "enabledBy": ["VGS > VGS-DET"]}),
        (False, {**bcp, "extra": 1}), (False, {**bcp, "bootPin": ""}), (False, {**bcp, "chargeCurrent": {"nominal": 200e-6}}),
        (False, {**bcp, "chargeCurrent": {"current": 200e-6}}), (False, {**bcp, "chargeCurrent": {**bcp["chargeCurrent"], "extra": 1}}),
        (False, {**bcp, "chargeCurrent": {**bcp["chargeCurrent"], "levelAboveSwitchNode": 0}}),
        (False, {**bcp, "regulation": []}), (False, {**bcp, "regulation": [without(bcl, "level")]}),
        (False, {**bcp, "regulation": [without(bcl, "switchNodeVoltage")]}), (False, {**bcp, "regulation": [{**bcl, "level": 8.5}]}),
        (False, {**bcp, "regulation": [{**bcl, "loadCurrent": -70e-6}]}), (False, {**bcp, "regulation": [{**bcl, "extra": 1}]}),
        (False, {**bcp, "enabledBy": []}), (False, {**bcp, "enabledBy": ["enable", "enable"]}),
        (False, {**bcp, "enabledBy": ["UVLO > 1.2 V"]}), (False, {**bcp, "enabledBy": "enable"}),
        *((False, without(bcp, k)) for k in bcp))]
    cases += [("electrical", True, {"bootstrapChargePump": bcp}), ("electrical", False, {"bootstrapChargePump": {}})]
    cases += [("slopeCompensation", ok, {"ramp": i}) for ok, i in (
        (True, pr), (False, without(pr, "k")), (False, without(pr, "programmingPin")), (False, {**pr, "k": 0}), (False, {**pr, "rate": 1}),
        (True, {"kind": "slope", "rate": 1e5}), (False, {"kind": "slope"}), (False, {"kind": "slope", "rate": 0}),
        (True, {"kind": "none"}), (True, {"kind": "notPrinted"}), (False, {"kind": "none", "amplitude": 1}), (False, {"kind": "linear"}), (False, 1e5))]
    # Alf 2026-12-13: the ramp current out of the current-sense pin, and the ramp a pin's voltage sets.
    pci = {"kind": "perCycle", "amplitude": 0.092, "pinCurrentAmplitude": 4e-5}
    pfp = {"kind": "perCycleFromPin", "pin": "VDD", "gain": 0.05}
    cases += [("slopeCompensation", ok, {"ramp": i}) for ok, i in (
        (True, pci), (True, without(pci, "pinCurrentAmplitude")), (False, without(pci, "amplitude")),
        (False, {**pci, "pinCurrentAmplitude": 0}), (False, {**pci, "pinCurrentAmplitude": -4e-5}), (False, {**pci, "pinCurrentAmplitude": "40u"}),
        *((False, {**r, "pinCurrentAmplitude": 4e-5}) for r in (pfp, pr, {"kind": "slope", "rate": 1e5}, {"kind": "none"}, {"kind": "notPrinted"})),
        (False, {**pfp, "amplitude": 0.62}), (False, {**pfp, "gain": 0}))]
    cases += [("@root", True,  on_part(pcm_p, slopeCompensation={"source": "internal", "ramp": r})) for r in (pci, pfp)]
    cases += [("@root", False, on_part(cot_p, slopeCompensation={"ramp": r})) for r in (pci, pfp)]          # a ramp on a law without one
    # Alf ruling 230: a ramp CURRENT out of the current-sense pin, reaching k / R(programmingPin) at the oscillator's on-time
    # (UCC2897A SLUS829G p32 Eq 27, k = 10 V). Test inputs for the schema rules; the example carries the read record.
    crr = {"kind": "currentRampByResistor", "k": 10.0, "programmingPin": "RSLOPE", "reachedAt": "oscillatorOnTime"}
    cases += [("slopeCompensation", ok, {"source": "external", "ramp": i}) for ok, i in (
        (True, crr), *((False, without(crr, k)) for k in crr), (False, {**crr, "k": 0}), (False, {**crr, "k": -10}),
        (False, {**crr, "k": {"nominal": 10}}), (False, {**crr, "reachedAt": "clockPeriod"}), (False, {**crr, "programmingPin": ""}),
        (False, {**crr, "pin": "CS"}), (False, {**crr, "pinCurrentAmplitude": 1e-4}), (False, {**crr, "rate": 1}))]
    ucc = {"manufacturerInfo": json.load(open(os.path.join(HERE, "examples", "ucc2897a-active-clamp-forward.json")))["controller"]["manufacturerInfo"]}
    oot = ucc["manufacturerInfo"]["datasheetInfo"]["electrical"]["oscillator"]                     # onOffTimeR, SLUS829G p13 Eq 2-3
    rcurve = {"programming": "resistor", "programmingPin": "RT", "frequencyCurve": {"xLabel": "RT [ohm]", "xData": [1e4, 1e5],
              "yLabel": "fSW [Hz]", "yData": [5e5, 5e4]}}
    crr_sc = {"source": "external", "ramp": crr}
    cases += [
        ("@root", True,  on_part(None, slopeCompensation=crr_sc)),                                   # stored before law and oscillator
        ("@root", True,  on_part(pcm_p, slopeCompensation=crr_sc)),
        ("@root", True,  ucc),                                                                         # the example
        ("@root", True,  on_part(pcm_p, ucc, slopeCompensation=crr_sc, oscillator=oot)),
        ("@root", False, on_part(pcm_p, ucc, slopeCompensation=crr_sc, oscillator=rcurve)),              # no onOffTimeR on-time
        ("@root", True,  on_part(pcm_p, ucc, slopeCompensation={"source": "external", "ramp": pr}, oscillator=rcurve)),  # control
        ("@root", False, on_part({"controlScheme": "peakCurrentMode", "currentSense": emu}, slopeCompensation=crr_sc)),  # emulated
        ("@root", False, on_part({"controlScheme": "peakCurrentMode", "currentSense": {"switch": "main", "transresistance": 0.1}},
                                 slopeCompensation=crr_sc)),                                         # integrated-switch sense
        ("@root", False, on_part(cot_p, slopeCompensation=crr_sc)),                                  # not peakCurrentMode
    ]
    # Alf ruling 235: a ramp CURRENT of fixed size per clock period out of a pin of its own (LM5045 SNVS699I p9 / p17 6.3.10 /
    # p23 Eq 5: SLOPE, 0 to 100 uA over each oscillator period, ungated). Test inputs for the schema rules (no example: the
    # LM5045 / LM5046 records state no control law, oscillator or output arrangement yet).
    pcc = {"kind": "pinCurrentPerCycle", "pin": "SLOPE", "pinCurrentAmplitude": 1e-4}
    pcc_sc = {"source": "external", "ramp": pcc}
    cases += [("slopeCompensation", ok, {"source": "external", "ramp": i}) for ok, i in (
        (True, pcc), *((False, without(pcc, k)) for k in pcc), (False, {**pcc, "pinCurrentAmplitude": 0}),
        (False, {**pcc, "pinCurrentAmplitude": -1e-4}), (False, {**pcc, "pinCurrentAmplitude": "100u"}),
        (False, {**pcc, "pinCurrentAmplitude": {"nominal": 1e-4}}), (False, {**pcc, "pin": ""}), (False, {**pcc, "amplitude": 0.1}),
        (False, {**pcc, "reachedAt": "clockPeriod"}), (False, {**pcc, "k": 10.0}), (False, {**pcc, "programmingPin": "SLOPE"}))]
    pcm_ramp = {"controlScheme": "peakCurrentMode", "currentSense": {"pin": "RAMP", "internalGain": 1.0}}
    cases += [
        ("slopeCompensation", False, {"source": "notApplicable", "ramp": pcc}),
        ("@root", True,  on_part(None, slopeCompensation=pcc_sc)),                                   # stored before the law
        ("@root", True,  on_part(pcm_ramp, slopeCompensation=pcc_sc)),
        ("@root", True,  on_part(pcm_p, slopeCompensation=pcc_sc)),
        ("@root", False, on_part({"controlScheme": "peakCurrentMode", "currentSense": emu}, slopeCompensation=pcc_sc)),  # emulated
        ("@root", False, on_part({"controlScheme": "peakCurrentMode", "currentSense": {"switch": "main", "transresistance": 0.1}},
                                 slopeCompensation=pcc_sc)),                                         # integrated-switch sense
        ("@root", False, on_part(cot_p, slopeCompensation=pcc_sc)),                                  # not peakCurrentMode
        ("@root", True,  on_part(pcm_ramp, slopeCompensation={"source": "internal", "ramp": pcc})),   # schema: yes; validate.py: no
    ]
    cases += [("electrical", True, {"enable": en, "zeroCrossDetection": zc}), ("electrical", False, {"enable": {}}), ("electrical", False, {"zeroCrossDetection": {}})]
    # 2026-12-13 (Alf): one home per fact, and the four new blocks.
    cases += [("slopeCompensation", ok, i) for ok, i in (
        (True, {"source": "internal"}), (True, {"source": "external"}), (True, {"source": "notApplicable"}), (True, {"source": "external", "ramp": pr}),
        (False, {}), (False, ["internal"]), (False, "internal"), (False, {"source": "fixed"}), (False, {"source": "internal", "slope": 1}),
        (False, {"source": "notApplicable", "ramp": {"kind": "none"}}))]
    cases += [("@root", False, on_part(cot_p, slopeCompensation={"ramp": {"kind": "perCycle", "amplitude": 0.45}})),      # a ramp on a law without one
              ("@root", True,  on_part(cot_p, slopeCompensation={"source": "notApplicable"})),
              ("@root", True,  on_part(None, slopeCompensation={"source": "internal", "ramp": {"kind": "slope", "rate": 1e5}}))]
    cases += [("electrical", ok, {"leadingEdgeBlanking": v}) for ok, v in (
        (True, 2e-7), (True, 0), (True, {"minimum": 1.8e-7, "nominal": 2.35e-7, "maximum": 2.8e-7}),
        (False, -1e-9), (False, "200ns"), (False, {}), (False, {"typical": 2e-7}), (False, {"nominal": 0}), (False, {"minimum": -1e-9, "nominal": 2e-7}))]
    lo_, hi_ = {"logicLevel": "low", "lightLoad": "autoLightLoad"}, {"logicLevel": "high", "lightLoad": "forcedPwm"}
    cases += [("modePin", ok, {"pin": "MODE", "levels": lv}) for ok, lv in (
        (True, [lo_, hi_]), (True, [lo_, {**hi_, "fromVoltage": {"nominal": 1.24}}]),
        (False, [hi_, lo_]), (False, [lo_]), (False, [lo_, hi_, hi_]), (False, []),
        (False, [{**lo_, "fromVoltage": {"nominal": 1.24}}, hi_]),                                       # the low level has no threshold
        (False, [lo_, {**hi_, "fromVoltage": 1.24}]), (False, [lo_, {**hi_, "extra": 1}]), (False, [lo_, without(hi_, "lightLoad")]),
        (False, [lo_, {**hi_, "overload": "hiccup"}]), (False, ms["levels"]))]                           # strapped levels need sourceCurrent
    for ramp in ({"kind": "perCycle", "amplitude": 0.45}, {"kind": "slope", "rate": 1e5}, pr, fsc["ramp"], pfp, {"kind": "none"}, {"kind": "notPrinted"}):
        cases += [("slopeCompensation", True, {"ramp": ramp}), ("slopeCompensation", False, {"ramp": {**ramp, "extra": 1}}),
                  *(("slopeCompensation", False, {"ramp": without(ramp, k)}) for k in ramp),
                  *(("slopeCompensation", False, {"ramp": {**ramp, k: v}}) for k in ramp if k != "kind" for v in (("", 1) if k.lower().endswith("pin") else (-1, "1")))]
    top = ms["levels"][1]
    cases += [("modePin", False, {**ms, **kw}) for kw in (
        {"pin": ""}, {"pin": 1}, {"sourceCurrent": 2e-5}, {"extra": 1}, {"levels": {}},
        *({"levels": [ms["levels"][0], bad_]} for bad_ in (
            {**top, "extra": 1}, {**top, "overload": "latch"}, {**top, "fromVoltage": 0.7}, {**top, "fromVoltage": None}, {**top, "lightLoad": "pfm"},
            *(without(top, k) for k in top))))]
    cases += [("pinThreshold", False, {**en, k: v}) for k, v in (
        ("pin", 1), ("stopThreshold", 1.1), ("hysteresisCurrent", 1e-5), ("standbyThreshold", 0.4))]
    cases += [("batteryCharger", False, {"cells": c_}) for c_ in (
        {"minimum": 1, "maximum": 2, "nominal": 1}, {"minimum": 1, "maximum": 2.5}, {"minimum": 1, "maximum": 0})]
    cases += [("modePin", False, {"pin": "MODE", "sourceCurrent": ms["sourceCurrent"], "levels": [lo_, hi_]}),
              ("modePin", False, {"levels": [lo_, hi_]}), ("modePin", False, {"pin": "MODE"}),
              ("electrical", False, {"modeStrap": ms}), ("electrical", False, {"brownOut": {"threshold": 80, "hysteresis": 10}})]
    cat = lambda category, **el: on_cat(on_part(None, **el), category)
    def on_cat(d, category):
        d["manufacturerInfo"]["datasheetInfo"]["function"]["category"] = category
        return d
    fets = {"integratedPowerStage": {"switches": sws}}
    cases += [("output", ok, i) for ok, i in (
        (True, {"voltage": {"minimum": 0.6, "maximum": 5}}), (True, {"maximumCurrent": 3}), (True, {"voltage": {"maximum": 5}, "maximumCurrent": 3}),
        (False, {}), (False, {"voltage": 5}), (False, {"maximumCurrent": 0}), (False, {"maximumCurrent": {"nominal": 3}}), (False, {"current": 3}))]
    out = {"voltage": {"minimum": 0.6, "maximum": 5}}
    cases += [("@root", True,  cat("pwmController", output=out)),
              ("@root", True,  cat("pwmController", output={**out, "maximumCurrent": 3}, **fets)),
              ("@root", False, cat("pwmController", output={**out, "maximumCurrent": 3})),               # external switches: a design value
              ("@root", False, cat("pwmController", output=out, fixedOutput={"voltage": {"nominal": 5}, "sensePin": "VOS"})),
              ("@root", True,  cat("pwmController", shutdownCurrent={"nominal": 9e-6, "maximum": 17e-6})),
              ("@root", False, cat("pwmController", shutdownCurrent=9e-6)),
              ("@root", True,  cat("linearRegulator")), ("@root", True,  cat("pwmController", output={"maximumCurrent": 3},
                                                                            fixedOutput={"voltage": {"nominal": 5}, "sensePin": "VOS"}, **fets)),
              ("@root", False, cat("linearRegulator", shutdownCurrent={"nominal": 9e-6}))]               # linearRegulator.shutdownCurrent
    cases += [("@root", False, cat(k, output=out)) for k in
              ("linearRegulator", "chargePump", "pmic", "motorDriver", "voltageReference", "shuntRegulator", "batteryCharger")]
    # Negative linear regulators: signed voltages, one side of ground, dropout a magnitude.
    def lin(lr, **el):                                                                                   # without the base record's own supply
        d = cat("linearRegulator")
        e = d["manufacturerInfo"]["datasheetInfo"]["electrical"]
        for k in ("supplyVoltage", "supplyVoltageAbsoluteMax"):
            e.pop(k)
        e.update(linearRegulator=lr, **el)
        return d
    rng = lambda lo, hi: {"minimum": lo, "maximum": hi}
    cases += [("linearRegulator", ok, i) for ok, i in (
        (True,  {"outputVoltage": -8}), (True, {"outputVoltage": 3.3}), (True, {"adjustableRange": rng(-27, -1.22)}),
        (False, {"outputVoltage": "-8"}), (False, {"outputVoltage": {"nominal": -8}}), (False, {"outputVoltage": -8, "outputPolarity": "negative"}),
        (True,  {"dropoutVoltage": {"nominal": 0.185, "maximum": 0.36}}),
        *((False, {"dropoutVoltage": {k: -0.185}}) for k in ("minimum", "nominal", "maximum")))]
    cases += [("@root", ok, i) for ok, i in (
        (True,  lin({"outputVoltage": -8}, supplyVoltageAbsoluteMax=-35)),
        (True,  lin({"adjustableRange": rng(-27, -1.22)}, supplyVoltage=rng(-28, -2.7), supplyVoltageAbsoluteMax=-30, referenceVoltage={"nominal": -1.22})),
        (True,  lin({"adjustableRange": rng(-19.5, 0)}, supplyVoltage=rng(-20, -1.8))),
        (True,  lin({"adjustableRange": rng(0, 15)}, supplyVoltage=rng(1.8, 20), supplyVoltageAbsoluteMax=22)),
        (True,  lin({"outputType": "adjustable"}, supplyVoltage=rng(-20, -1.8))),
        (False, lin({"outputVoltage": -8}, supplyVoltage=rng(10.5, 25))), (False, lin({"outputVoltage": 8}, supplyVoltage=rng(-25, -10.5))),
        (False, lin({"outputVoltage": -8}, supplyVoltage={"nominal": 10})), (False, lin({"outputVoltage": 8}, supplyVoltage={"nominal": -10})),
        (False, lin({"outputVoltage": -8}, supplyVoltageAbsoluteMax=35)), (False, lin({"outputVoltage": 8}, supplyVoltageAbsoluteMax=-35)),
        (False, lin({"adjustableRange": rng(-27, -1.22)}, supplyVoltage=rng(2.7, 28))),
        (False, lin({"adjustableRange": rng(1.22, 27)}, supplyVoltage=rng(-28, -2.7))),
        (False, lin({"adjustableRange": {"nominal": -5}}, supplyVoltage=rng(2.7, 28))),
        (False, lin({"adjustableRange": {"nominal": 5}}, supplyVoltage=rng(-28, -2.7))),
        (False, lin({"adjustableRange": rng(-33, 33)})), (False, lin({}, supplyVoltage=rng(-28, 2.7))),
        *((False, lin({"outputVoltage": v}, supplyVoltage={k: -v})) for v in (-8, 8) for k in ("minimum", "maximum")),   # one printed bound
        *((False, lin({"adjustableRange": {k: v}}, supplyVoltage={"nominal": -v})) for v in (-5, 5) for k in ("minimum", "maximum")),
        (True,  cat("batteryCharger", supplyVoltage=rng(-30, 28))))]                                      # the rule is the regulator's only
    bc = {"cells": {"minimum": 2, "maximum": 4}, "chemistry": ["lithiumIon", "lithiumIronPhosphate"],
          "chargeVoltage": {"minimum": 8.4, "maximum": 16.8}, "maximumChargeCurrent": 5}
    sv = {"threshold": {"minimum": 3.267, "nominal": 3.3, "maximum": 3.333}, "resetDelay": {"minimum": 0.14, "nominal": 0.2, "maximum": 0.28},
          "monitoredSupplies": 1, "outputType": ["activeLowOpenDrain", "activeHighPushPull"]}
    cases += [("batteryCharger", ok, i) for ok, i in (
        (True, bc), *((True, {k: v}) for k, v in bc.items()), (False, {}), (False, {**bc, "extra": 1}), (False, {**bc, "cells": 2}),
        (False, {**bc, "cells": {"minimum": 2}}), (False, {**bc, "cells": {"minimum": 0, "maximum": 2}}), (False, {**bc, "cells": {"minimum": 1.5, "maximum": 2}}),
        (False, {**bc, "chemistry": []}), (False, {**bc, "chemistry": "lithiumIon"}), (False, {**bc, "chemistry": ["Li-Ion"]}),
        (False, {**bc, "chemistry": ["leadAcid", "leadAcid"]}), (False, {**bc, "chargeVoltage": 4.2}),
        (False, {**bc, "maximumChargeCurrent": 0}), (False, {**bc, "maximumChargeCurrent": {"nominal": 5}}))]
    cases += [("supervisor", ok, i) for ok, i in (
        (True, sv), *((True, {k: v}) for k, v in sv.items()), (False, {}), (False, {**sv, "extra": 1}), (False, {**sv, "threshold": 3.3}),
        (False, {**sv, "resetDelay": 0.2}), (False, {**sv, "monitoredSupplies": 0}), (False, {**sv, "monitoredSupplies": 1.5}),
        (False, {**sv, "outputType": []}), (False, {**sv, "outputType": "activeLowOpenDrain"}), (False, {**sv, "outputType": ["openDrain"]}),
        (False, {**sv, "outputType": ["activeLowPushPull", "activeLowPushPull"]}))]
    cases += [("@root", True,  cat("batteryCharger", batteryCharger=bc)), ("@root", False, cat("pwmController", batteryCharger=bc)),
              ("@root", True,  cat("supervisor", supervisor=sv)), ("@root", False, cat("pwmController", supervisor=sv))]
    th = lambda **k: (lambda d: (d["manufacturerInfo"]["datasheetInfo"].__setitem__("thermal", k), d)[1])(on_part(None))
    # R_th JC / JA are PEAS dimensionWithTolerance since ruling 231 (2026-12-26): a bare number is refused.
    cases += [("@root", True, th(thermalResistanceJunctionAmbient={"nominal": 40}, thermalResistanceJunctionCase={"nominal": 10})),
              ("@root", True, th(thermalResistanceJunctionAmbient={"nominal": 40, "maximum": 50})),
              ("@root", False, th(thermalResistanceJunctionAmbient=40)), ("@root", False, th(thermalResistanceJunctionCase=10)),
              ("@root", False, th(thermalResistanceJunctionAmbient={})),
              ("@root", False, th(thetaJA=40)), ("@root", False, th(thetaJC=10))]
    # DRAFT 2026-12-21 (ruling 205 (2)/(4)): CTAS gaps 1-8, every new def accepted AND refused
    D = lambda n, mn=None, mx=None: {k: v for k, v in (("minimum", mn), ("nominal", n), ("maximum", mx)) if v is not None}
    luv = {"pin": "UVLO", "startThreshold": D(0.9, 0.878, 0.919), "hysteresisCurrent": D(5e-6, 4.06e-6, 6.2e-6)}
    dis = {"pin": "DIS/EN", "startThreshold": D(1.2), "hysteresisVoltage": D(0.13, 0.025, 0.22)}
    cases += [("electrical", ok, i) for ok, i in (
        (True, {"lineUvlo": luv}), (True, {"disable": dis}), (True, {"enable": {**luv, "pin": "ENABLE"}, "lineUvlo": luv}),
        (False, {"lineUvlo": {"pin": "UVLO"}}), (False, {"lineUvlo": 0.9}), (False, {"disable": {"startThreshold": D(1.2)}}))]
    ss_r = {"pin": "SS", "chargeResistance": D(430e3, 320e3, 600e3), "chargeSourcePin": "BP", "reference": "lowerOfSoftStartAndReference"}
    ss_2 = {"pin": "SS", "chargeCurrent": D(11.6e-6), "initialStage": {"chargeCurrent": D(52e-6, 42e-6, 62e-6), "untilVoltage": 0.5},
            "reference": "lowerOfSoftStartAndReference"}
    ss_c = {"pin": "SS", "chargeCurrent": D(50e-6), "reference": "clampsControlInput", "controlInputOffset": -0.55}
    cases += [("softStart", ok, i) for ok, i in (
        (True, ss_r), (True, {**ss_r, "chargeSourceClamp": 8}), (True, ss_2), (True, ss_c),
        (False, {**ss_r, "chargeCurrent": D(5e-6)}),                        # both charge forms
        (False, {k: v for k, v in ss_r.items() if k != "chargeSourcePin"}),  # resistor without its source pin
        (False, {**ss_r, "initialStage": ss_2["initialStage"]}),             # two-stage only with a current source
        (False, {"pin": "SS", "reference": "lowerOfSoftStartAndReference"}),  # no charge form
        (False, {**ss_2, "chargeSourceClamp": 8}),                          # clamp belongs to the resistive form
        (False, {**ss_2, "initialStage": {"chargeCurrent": D(52e-6)}}),
        (True, {k: v for k, v in ss_c.items() if k != "controlInputOffset"}),          # not printed (ruling 261, 2027-01-02)
        (False, {**ss_c, "referenceOffset": -0.015}), (False, {**ss_2, "controlInputOffset": -0.55}),
        (False, {**ss_c, "reference": "sumOfSoftStartAndReference"}))]
    rl = lambda a, b: {"form": "reciprocalLinearR", "a": a, "b": b, "validRange": {"minimum": 2.2e5, "maximum": 2.5e6}}
    lo_s = {"logicLevel": "low", "threshold": D(None, mx=0.8), "frequencyEquation": rl(8.6e-12, 2.16e-8)}
    hi_s = {"logicLevel": "high", "threshold": D(None, mn=2.0), "frequencyEquation": rl(8.6e-12, 2.16e-8)}
    psel = {"programming": "resistor", "programmingPin": "RT", "pinSelection": {"pin": "OSC", "settings": [lo_s, hi_s]}}
    cases += [("oscillatorSetting", ok, i) for ok, i in (
        (True, lo_s), (True, {"logicLevel": "high", "fixedFrequency": D(2.2e6)}), (False, {"logicLevel": "low"}),
        (False, {**lo_s, "logicLevel": "middle"}), (False, {**lo_s, "extra": 1}))]
    # DRAFT (Alf accepted 2026-12-21): R_T programming window (LM5141 SNVSAU0 p13-p14: 27 kOhm .. 95 kOhm, typical)
    pw_s = {**lo_s, "fixedFrequency": D(4.4e5), "programmingWindow": {"minimum": 27e3, "maximum": 95e3}}
    cases += [("oscillatorSetting", ok, i) for ok, i in (
        (True, pw_s), (True, {**pw_s, "programmingWindow": {"maximum": 95e3}}),
        (False, {**pw_s, "programmingWindow": {}}),                                              # no bound
        (False, {**pw_s, "programmingWindow": {"minimum": 27e3, "maximum": 95e3, "typical": 5e4}}),  # extra key
        (False, {**pw_s, "programmingWindow": {"minimum": "27k", "maximum": 95e3}}),              # wrong type
        (False, {**pw_s, "programmingWindow": {"minimum": 0, "maximum": 95e3}}),                  # not positive
        (False, {**pw_s, "programmingWindow": [27e3, 95e3]}),                                     # wrong type
        (False, {k: v for k, v in pw_s.items() if k != "fixedFrequency"}),                       # nothing to fall back to
        (False, {"logicLevel": "low", "fixedFrequency": D(4.4e5), "programmingWindow": {"minimum": 27e3}}))]  # no law to trim
    cases += [("oscillator", ok, i) for ok, i in (
        (True, psel), (False, {**psel, "pinSelection": {"pin": "OSC", "settings": [hi_s, lo_s]}}),   # order is [low, high]
        (False, {**psel, "pinSelection": {"pin": "OSC", "settings": [lo_s]}}),
        (False, {**psel, "frequencyEquation": rl(8.6e-12, 2.16e-8)}),                                  # law at top AND in settings
        (False, {**psel, "programming": "fixed"}),
        (False, {**psel, "pinSelection": {"pin": "OSC", "settings": [{**lo_s, "frequencyEquation": {"form": "inverseC", "k": 1, "validRange": {"maximum": 1e6}}}, hi_s]}}))]
    svp = {"kind": "ocp", "senseVoltage": {"positivePin": "ISNS", "negativePin": "GND", "threshold": D(0.15, 0.12, 0.18)}}
    cases += [("protection", ok, i) for ok, i in (
        (True, svp), (False, {**svp, "kind": "ovp"}), (False, {**svp, "threshold": 2.0}),
        (False, {**svp, "senseVoltage": {"positivePin": "ISNS", "threshold": D(0.15)}}), (False, {**svp, "senseVoltage": {**svp["senseVoltage"], "threshold": 0.15}}))]
    ch1 = {"channel": 1, "controlLaw": {"controlScheme": "peakCurrentMode", "currentSense": {"pin": "CS1", "internalGain": 1}},
           "gateOutputs": ["HO1", "LO1"], "softStart": {"pin": "SS1", "chargeCurrent": D(10e-6), "reference": "lowerOfSoftStartAndReference"},
           "enable": {"pin": "EN1", "startThreshold": D(1.2)}}
    cases += [("controllerChannel", ok, i) for ok, i in (
        (True, ch1), (True, {**ch1, "channel": 2, "phase": 180}), (False, {**ch1, "channel": 0}), (False, {**ch1, "phase": 360}),
        (False, {**ch1, "gateOutputs": []}), (False, {**ch1, "gateOutputs": ["HO1", "HO1"]}),
        (False, {**ch1, "controlLaw": {"controlScheme": "constantOnTime", "onTimeLaw": {}}}),
        (False, {**ch1, "softStart": ss_c}),                                                   # clamp without the channel's COMP pin
        (True,  {**ch1, "softStart": ss_c, "controlInput": {"pin": "COMP1"}}))]
    qr = {"controlScheme": "quasiResonant", "currentSense": {"pin": "CS", "internalGain": 1}, "maximumFrequency": 130e3}
    cases += [("controlLaw", True, qr), ("controlLaw", True, {**qr, "valleyDetectThreshold": 0.35}),
              ("controlLaw", False, {k: v for k, v in qr.items() if k != "maximumFrequency"})]
    # gap 8
    tp_ac = {"kind": "programmedByResistor", "pin": "TIME", "configurations": [
        {"slope": 2.8e-12, "offset": 2e-9, "relation": "overlap"}, {"farEndPin": "REF", "slope": 2.9e-12, "offset": 14e-9, "relation": "deadTime"}]}
    cases += [("timingProgramming", ok, i) for ok, i in (
        (True, tp_ac), (True, {**tp_ac, "configurations": [{"slope": 11.1e-12, "offset": 15e-9}]}),
        (False, {**tp_ac, "configurations": []}), (False, {**tp_ac, "kind": "fixed"}), (False, {k: v for k, v in tp_ac.items() if k != "pin"}),
        (False, {**tp_ac, "configurations": [{"slope": 0, "offset": 2e-9}]}), (False, {**tp_ac, "configurations": [{"slope": 2.8e-12, "offset": -1e-9}]}),
        (False, {**tp_ac, "configurations": [{"slope": 2.8e-12}]}), (False, {**tp_ac, "configurations": [{"slope": 2.8e-12, "offset": 0, "relation": "inPhase"}]}))]
    ac = {"kind": "activeClamp", "mainOutput": "OUT_A", "clampOutput": "OUT_B", "delay": tp_ac}
    acf = {**ac, "delay": {"kind": "fixed", "mainOffToClampOn": D(1e-7), "clampOffToMainOn": D(1e-7), "relation": "deadTime"}}
    alt = {"kind": "alternating", "outputs": ["OUTA", "OUTB"], "forcedOffTime": {"kind": "oscillatorOffTime"}}
    gdo = lambda arr: {"outputArrangement": arr}
    cases += [("gateDrive", ok, gdo(i)) for ok, i in (
        (True, ac), (True, acf), (True, alt), (True, {**alt, "forcedOffTime": {"kind": "fixed", "value": D(1e-7)}}),
        (True, {**alt, "forcedOffTime": {"kind": "programmedByResistor", "pin": "RT2", "configurations": [{"slope": 5e-12, "offset": 0}]}}),
        (False, {**ac, "delay": {**tp_ac, "configurations": [{"slope": 2.8e-12, "offset": 2e-9}]}}),     # activeClamp configuration without relation
        (False, {**alt, "forcedOffTime": {"kind": "programmedByResistor", "pin": "RT2", "configurations": [{"slope": 5e-12, "offset": 0, "relation": "deadTime"}]}}),
        (False, {**acf, "delay": {**acf["delay"], "relation": None}}), (False, {**acf, "delay": {k: v for k, v in acf["delay"].items() if k != "clampOffToMainOn"}}),
        (False, {k: v for k, v in ac.items() if k != "clampOutput"}), (False, {**ac, "outputs": ["OUT_A", "OUT_B"]}),
        (False, {**alt, "outputs": ["OUTA"]}), (False, {**alt, "outputs": ["OUTA", "OUTA"]}), (False, {k: v for k, v in alt.items() if k != "forcedOffTime"}),
        (False, {**alt, "forcedOffTime": {"kind": "oscillatorOffTime", "value": D(1e-7)}}), (False, {**alt, "kind": "interleaved"}))]
    dcl = {"kind": "pinRatio", "pin": "DCL", "referencePin": "RT", "fraction": 0.8}
    ldl = {"pin": "UVLO", "points": [{"voltage": 1.3, "maximumDutyCycle": 0.8}, {"voltage": 2.92, "maximumDutyCycle": 0.4}]}
    cases += [("dutyCycleClamp", ok, i) for ok, i in (
        (True, dcl), (False, {**dcl, "fraction": 0}), (False, {**dcl, "fraction": 80}), (False, {k: v for k, v in dcl.items() if k != "referencePin"}),
        (False, {**dcl, "kind": "resistorDivider"}))]
    cases += [("lineDutyLimiter", ok, i) for ok, i in (
        (True, ldl), (False, {**ldl, "points": ldl["points"][:1]}), (False, {**ldl, "points": [{"voltage": 1.3, "maximumDutyCycle": 1}, ldl["points"][1]]}),
        (False, {k: v for k, v in ldl.items() if k != "pin"}), (False, {**ldl, "points": [{"voltage": 1.3}, ldl["points"][1]]}))]
    pcm26 = {"controlScheme": "peakCurrentMode", "currentSense": {"pin": "CS", "internalGain": 1}, "maximumDutyCycle": 0.8,
             "dutyCycleClamp": dcl, "lineDutyLimiter": ldl}
    rpin = {"kind": "rampPin", "pin": "RAMP", "comparatorOffset": D(1), "resetResistance": D(5, mx=20)}
    vm37 = {"controlScheme": "voltageModePWM", "ramp": rpin}
    cases += [("controlLaw", ok, i) for ok, i in (
        (True, pcm26), (True, vm37), (True, {**vm37, "dutyCycleClamp": dcl}),
        (False, {**vm37, "ramp": {k: v for k, v in rpin.items() if k != "resetResistance"}}), (False, {**vm37, "ramp": {**rpin, "comparatorOffset": 1}}),
        (False, {**vm37, "ramp": {**rpin, "amplitude": 1}}), (False, {**pcm26, "dutyCycleClamp": 0.5}),
        (False, {"controlScheme": "constantOnTime", "onTimeLaw": {}, "dutyCycleClamp": dcl}))]
    ton = {"pin": "RON", "slope": 36.1e-12, "offset": 0, "outputDelay": "subtracted"}
    toff = {"pin": "ROFF", "slope": 15e-12, "offset": 170e-9, "outputDelay": "added"}
    oot = {"programming": "resistorPair", "frequencyEquation": {"form": "onOffTimeR", "onTime": ton, "offTime": toff, "validRange": {"maximum": 1e6}}}
    cases += [("resistorTimeTerm", ok, i) for ok, i in (
        (True, ton), (True, {k: v for k, v in toff.items() if k != "outputDelay"}), (False, {**ton, "outputDelay": "doubled"}),
        (False, {**ton, "slope": 0}), (False, {**toff, "offset": -1e-9}), (False, {k: v for k, v in ton.items() if k != "pin"}))]
    cases += [("oscillator", ok, i) for ok, i in (
        (True, oot), (False, {**oot, "programmingPin": "RON"}), (False, {**oot, "programming": "resistor"}),
        (False, {"programming": "resistorPair"}), (False, {**oot, "fixedFrequency": D(2.5e5)}),
        (False, {"programming": "resistor", "frequencyEquation": oot["frequencyEquation"]}),
        (False, {**oot, "frequencyEquation": {**oot["frequencyEquation"], "validRange": None}}),
        (False, {**oot, "frequencyEquation": {k: v for k, v in oot["frequencyEquation"].items() if k != "offTime"}}))]
    cf = {"controlScheme": "cascodeFlyback",
          "cascodeDrive": {"sourceDrivePin": "DRV", "gateBiasPin": "VGG", "driverOnResistance": D(0.09, mx=0.19), "gateBiasVoltage": D(14, 13, 15)},
          "peakCurrent": {"programmingPin": "CL", "constant": 1e5, "clVoltage": {"atMaximumPeak": D(3, 2.94, 3.06), "atMinimumPeak": D(1, 0.95, 1.1)},
                          "absoluteMinimum": D(0.45, 0.3, 0.6)},
          "feedback": {"pin": "FB", "pinVoltage": D(0.7, 0.34, 0.84), "frequencyModulationEnd": D(165e-6, 145e-6, 195e-6),
                       "minimumPeriod": D(7.5e-6, 7.125e-6, 7.875e-6), "maximumPeriod": D(34e-6, 31e-6, 38e-6),
                       "amplitudeModulationSpan": D(45e-6, 35e-6, 65e-6), "greenModeSpan": D(70e-6, 45e-6, 90e-6), "greenModeHysteresis": D(25e-6, 10e-6, 40e-6)},
          "valley": {"pin": "ZCD", "threshold": D(0.02, 0.005, 0.05), "waitTime": D(2.4e-6, 2e-6, 2.8e-6), "turnOnDelay": D(150e-9)}}
    cases += [("controlLaw", True, cf)]
    cases += [("controlLaw", False, {k: v for k, v in cf.items() if k != blk}) for blk in ("cascodeDrive", "peakCurrent", "feedback", "valley")]
    cases += [("controlLaw", False, {**cf, blk: {k: v for k, v in cf[blk].items() if k != req}}) for blk, req in (
        ("cascodeDrive", "driverOnResistance"), ("peakCurrent", "constant"), ("feedback", "maximumPeriod"), ("valley", "waitTime"))]
    cases += [("controlLaw", False, {**cf, "peakCurrent": {**cf["peakCurrent"], "constant": 0}}),
              ("controlLaw", False, {**cf, "currentSense": {"pin": "CS", "internalGain": 1}})]
    # whole-part rules on the TPS40210 example
    t210 = json.load(open(os.path.join(HERE, "examples", "tps40210-current-mode-boost.json")))
    t210 = {"manufacturerInfo": t210["controller"]["manufacturerInfo"]}
    def on_t210(law="keep", drop=(), **el):
        d = json.loads(json.dumps(t210))
        dsi = d["manufacturerInfo"]["datasheetInfo"]
        if law != "keep":
            dsi.pop("controlLaw", None)
            if law is not None:
                dsi["controlLaw"] = law
        for k in drop:
            dsi["electrical"].pop(k, None)
        dsi["electrical"].update(json.loads(json.dumps(el)))
        return d
    gd210 = t210["manufacturerInfo"]["datasheetInfo"]["electrical"]["gateDrive"]
    osc210 = t210["manufacturerInfo"]["datasheetInfo"]["electrical"]["oscillator"]
    oot_plain = {"programming": "resistorPair", "frequencyEquation": {"form": "onOffTimeR", "validRange": {"maximum": 2e6},
                 "onTime": {"pin": "RT1", "slope": 0.162e-9, "offset": 0}, "offTime": {"pin": "RT2", "slope": 5e-12, "offset": 0}}}
    cases += [("@root", ok, i) for ok, i in (
        (True,  on_t210(gateDrive={**gd210, "outputArrangement": ac})),
        (False, on_t210(law={"controlScheme": "quasiResonant", "currentSense": {"pin": "ISNS", "internalGain": 1}, "maximumFrequency": 1e5},
                        drop=("slopeCompensation",), gateDrive={**gd210, "outputArrangement": ac})),       # arrangement on a QR law
        (True,  on_t210(law={"controlScheme": "quasiResonant", "currentSense": {"pin": "ISNS", "internalGain": 1}, "maximumFrequency": 1e5},
                        drop=("slopeCompensation",))),                                                      # the same part without it
        (True,  on_t210(gateDrive={**gd210, "outputArrangement": alt}, oscillator=oot_plain)),
        (False, on_t210(gateDrive={**gd210, "outputArrangement": alt})),                                       # oscillatorOffTime without onOffTimeR
        (True,  on_t210(gateDrive={**gd210, "outputArrangement": acf}, oscillator=oot)),
        (False, on_t210(gateDrive={**gd210, "outputArrangement": alt}, oscillator=oot)),                       # outputDelay without activeClamp
        (False, on_t210(oscillator=oot)),
        (True,  on_t210(softStart=ss_r, disable=dis)),
        (False, on_t210(drop=("controlInput",), softStart=ss_c)),                                              # clamp needs controlInput.pin
        (True,  on_t210(drop=("controlInput",), softStart=ss_c, controlInput={"pin": "COMP"})),
        (True,  on_t210(law=cf, drop=("slopeCompensation",))),                                                 # DCM: no ramp
        (False, on_t210(law=cf)))]                                                                              # a ramp next to a cascodeFlyback law
    ch_part = on_t210(law=None, drop=("controlInput", "softStart"))
    ch_part["manufacturerInfo"]["datasheetInfo"]["channels"] = [ch1, {**ch1, "channel": 2, "gateOutputs": ["HO2", "LO2"]}]
    ch_bad = json.loads(json.dumps(ch_part)); ch_bad["manufacturerInfo"]["datasheetInfo"]["controlLaw"] = pcm_p
    ch_bad2 = json.loads(json.dumps(ch_part)); ch_bad2["manufacturerInfo"]["datasheetInfo"]["electrical"]["softStart"] = ss_r
    cases += [("@root", True, ch_part), ("@root", False, ch_bad), ("@root", False, ch_bad2)]
    # Alf ruling 216 (2026-12-22, ABT #3049). Numbers are test inputs, not part data.
    sref = "TAS/data/mosfets.ndjson?partNumber=LMG2610"
    pk_ls = {"kind": "peak", "current": {"minimum": 5.4, "nominal": 5.9, "maximum": 6.4}}
    va_s = {"kind": "valley", "current": {"nominal": 2.5}}
    ls_m = {"role": "main", "drainPin": "SW", "sourcePin": "SL", "inputPin": "INL", "onResistancePoints": [rds], "currentLimits": [pk_ls]}
    hs_c = {"role": "clamp", "drainPin": "DH", "sourcePin": "SW", "inputPin": "INH", "onResistancePoints": [rds],
            "currentLimits": [{"kind": "peak", "current": {"minimum": 3, "nominal": 3.5, "maximum": 4}}]}
    cases += [
        # proposal 1: SAS link
        ("integratedPowerStage", True,  {"switches": [{**ls_m, "semiconductorRef": sref, "semiconductorDie": "Low-side"}]}),
        ("integratedPowerStage", True,  {"switches": [{"role": "main", "drainPin": "D", "sourcePin": "S", "semiconductorRef": sref}]}),
        ("integratedPowerStage", False, {"switches": [{**ls_m, "semiconductorDie": "Low-side"}]}),            # die without ref
        ("integratedPowerStage", False, {"switches": [{**ls_m, "semiconductorRef": ""}]}),
        ("integratedPowerStage", False, {"switches": [{**ls_m, "semiconductorRef": sref, "semiconductorDie": ""}]}),
        ("integratedPowerStage", False, {"semiconductorRef": sref, "onResistancePoints": [rds]}),              # single-FET form stays exclusive
        # proposal 2: clamp role, peak on a clamp, inputPin
        ("integratedPowerStage", True,  {"switchCount": 2, "switches": [ls_m, hs_c]}),
        ("integratedPowerStage", True,  {"switches": [ls_m, {**hs_c, "currentLimits": [{**pk_ls}]}, sws[1]]}),   # main + clamp + synchronous
        ("integratedPowerStage", False, {"switches": [ls_m, {**hs_c, "currentLimits": [va_s]}]}),                 # valley on a clamp
        *(("integratedPowerStage", False, {"switches": [ls_m, {**hs_c, "currentLimits": [{"kind": k, "current": {"nominal": -1}}]}]})
          for k in ("negative", "zeroCross")),
        ("integratedPowerStage", False, {"switches": [ls_m, hs_c, hs_c]}),                                       # two clamps
        ("integratedPowerStage", False, {"switches": [hs_c]}),                                                   # clamp without main
        ("integratedPowerStage", True,  {"switches": [{**ls_m, "converterChannel": 1}, {**hs_c, "converterChannel": 1}]}),
        ("integratedPowerStage", False, {"switches": [{**ls_m, "inputPin": ""}]}),
        ("integratedPowerStage", False, {"switches": [{**ls_m, "role": "activeClamp"}]}),
    ]
    fp_lo = {"logicLevel": "low", "lightLoad": "autoLightLoad", "rippleSource": "internalEmulated"}
    fp_hi = {"logicLevel": "high", "fromVoltage": {"minimum": 3}, "lightLoad": "forcedPwm", "rippleSource": "external"}
    fpwm = {"pin": "FPWM", "openLevel": "low", "levels": [fp_lo, fp_hi]}
    cot_m = {**cot_p, "rippleSource": "selectedByModePin"}
    pts = [{"onTime": {"minimum": 420e-9, "nominal": 540e-9, "maximum": 665e-9}, "inputVoltage": 24, "programmingResistance": 100e3},
           {"onTime": {"nominal": 270e-9}, "inputVoltage": 48, "programmingResistance": 100e3}]
    ooi = {"form": "outputOverInput", "k": 450e-9, "inputPin": "VIN"}
    ofs = {"form": "outputOverInputAtSwitchingFrequency", "inputPin": "VIN"}
    cases += [
        # 3a: ripple source selected by the mode-pin level
        ("@root", True,  on_part(cot_m, modePin=fpwm)),
        ("@root", False, on_part(cot_m)),                                                                        # no modePin
        ("@root", False, on_part(cot_m, modePin={**fpwm, "levels": [{k: v for k, v in fp_lo.items() if k != "rippleSource"}, fp_hi]})),
        ("@root", False, on_part(cot_m, modePin={"pin": "MODE", "sourceCurrent": {"nominal": 1e-5},
                                                 "levels": [{"fromVoltage": None, "lightLoad": "ccm"}]})),      # strapped pin
        ("@root", True,  on_part(cot_p, modePin=fpwm)),                                                          # levels may state it anyway
        ("controlLaw", False, {**cot_p, "rippleSource": "selectedByPin"}),
        ("modePin", True,  fpwm),
        ("modePin", False, {**fpwm, "openLevel": "floating"}),
        ("modePin", False, {**fpwm, "levels": [{**fp_lo, "rippleSource": "selectedByModePin"}, fp_hi]}),        # a level never defers again
        ("modePin", False, {"pin": "MODE", "openLevel": "low", "sourceCurrent": {"nominal": 1e-5},
                            "levels": [{"fromVoltage": None, "lightLoad": "ccm"}]}),                             # openLevel: logic form only
        # 3b: printed points beside the law
        ("onTimeLaw", True,  {**law, "printedPoints": pts}),
        ("onTimeLaw", False, {**law, "printedPoints": []}),
        ("onTimeLaw", False, {**law, "printedPoints": [{"onTime": {"nominal": 270e-9}, "inputVoltage": 48}]}),   # no R_ON
        ("onTimeLaw", False, {**law, "printedPoints": [{**pts[0], "outputVoltage": 3.3}]}),
        ("onTimeLaw", False, {**law, "printedPoints": [{**pts[0], "onTime": 540e-9}]}),                         # bare number
        ("onTimeLaw", True,  {**ooi, "outputPin": "VOS", "printedPoints": [{"onTime": {"nominal": 150e-9}, "inputVoltage": 12, "outputVoltage": 4}]}),
        ("onTimeLaw", False, {**ooi, "outputPin": "VOS", "printedPoints": [{"onTime": {"nominal": 150e-9}, "inputVoltage": 12}]}),
        ("onTimeLaw", False, {"form": "fixed", "onTime": {"nominal": 1e-7}, "printedPoints": pts}),
        # 3c-4: V_OUT from the regulation setpoint
        ("onTimeLaw", True,  {**ooi, "outputVoltageFrom": "regulationSetpoint"}),
        ("onTimeLaw", False, ooi),                                                                               # neither
        ("onTimeLaw", False, {**ooi, "outputPin": "VOS", "outputVoltageFrom": "regulationSetpoint"}),          # both
        ("onTimeLaw", False, {**ooi, "outputVoltageFrom": "feedbackPin"}),
        # 3c-5: on-time at the switching frequency
        ("onTimeLaw", True,  {**ofs, "outputVoltageFrom": "regulationSetpoint"}),
        ("onTimeLaw", True,  {**ofs, "outputPin": "VOS"}),
        ("onTimeLaw", False, ofs),
        ("onTimeLaw", False, {**ofs, "outputPin": "VOS", "k": 1}),
        # 3c-1: fixed-only pin selection
        ("oscillator", True,  {"programming": "fixed", "pinSelection": {"pin": "OSC", "settings": [
            {"logicLevel": "low", "fixedFrequency": {"minimum": 410e3, "nominal": 440e3, "maximum": 470e3}, "threshold": {"maximum": 0.4}},
            {"logicLevel": "high", "fixedFrequency": {"minimum": 2.06e6, "nominal": 2.2e6, "maximum": 2.34e6}, "threshold": {"minimum": 2.4}}]}}),
        ("oscillator", False, {"programming": "fixed", "programmingPin": "OSC", "pinSelection": {"pin": "OSC", "settings": [
            {"logicLevel": "low", "fixedFrequency": {"nominal": 440e3}}, {"logicLevel": "high", "fixedFrequency": {"nominal": 2.2e6}}]}}),
        ("oscillator", False, {"programming": "fixed", "pinSelection": {"pin": "OSC", "settings": [
            {"logicLevel": "low", "fixedFrequency": {"nominal": 440e3}},
            {"logicLevel": "high", "frequencyEquation": {"form": "inverseR", "k": 1e10, "validRange": {"maximum": 2.2e6}}}]}}),
        ("oscillator", False, {"programming": "fixed", "fixedFrequency": {"nominal": 440e3}, "pinSelection": {"pin": "OSC", "settings": [
            {"logicLevel": "low", "fixedFrequency": {"nominal": 440e3}}, {"logicLevel": "high", "fixedFrequency": {"nominal": 2.2e6}}]}}),
        ("oscillator", False, {"programming": "variable", "pinSelection": {"pin": "OSC", "settings": [
            {"logicLevel": "low", "fixedFrequency": {"nominal": 440e3}}, {"logicLevel": "high", "fixedFrequency": {"nominal": 2.2e6}}]}}),
        # 3c-2: no printed range
        ("frequencyRange", True,  {"notPrinted": True}),
        ("frequencyRange", False, {"notPrinted": False}),
        ("frequencyRange", False, {"notPrinted": True, "maximum": 1e6}),
        ("frequencyRange", False, {"notPrinted": True, "minimum": 1e5}),
        ("oscillator", True,  {"programming": "resistor", "programmingPin": "FRS",
                               "frequencyEquation": {"form": "inverseR", "k": 1.5e10, "validRange": {"notPrinted": True}},
                               "frequencyAccuracy": {"frequency": {"minimum": 223e3, "nominal": 248e3, "maximum": 273e3},
                                                     "conditions": {"timingResistance": 60.4e3}}}),
        # 3c-3: f = k / R + f0
        ("oscillator", True,  {"programming": "resistor", "programmingPin": "RT",
                               "frequencyEquation": {"form": "inverseRPlusConstant", "k": 3.738e10, "f0": 26.17e3, "validRange": {"maximum": 2.2e6}}}),
        ("oscillator", False, {"programming": "resistor", "programmingPin": "RT",
                               "frequencyEquation": {"form": "inverseRPlusConstant", "k": 3.738e10, "validRange": {"maximum": 2.2e6}}}),  # f0 missing
        ("oscillator", False, {"programming": "capacitor", "programmingPin": "CT",
                               "frequencyEquation": {"form": "inverseRPlusConstant", "k": 3.738e10, "f0": 26.17e3, "validRange": {"maximum": 2.2e6}}}),
        ("oscillator", True,  {"programming": "resistor", "programmingPin": "RT", "pinSelection": {"pin": "OSC", "settings": [
            {"logicLevel": "low", "fixedFrequency": {"nominal": 440e3}, "programmingWindow": {"maximum": 9e4},
             "frequencyEquation": {"form": "inverseRPlusConstant", "k": 3.738e10, "f0": 26.17e3, "validRange": {"maximum": 2.2e6}}},
            {"logicLevel": "high", "fixedFrequency": {"nominal": 2.2e6}}]}}),
    ]
    # Alf ruling 218 (2026-12-23, ABT #3049): resistor-strapped configuration pins and the inputOverHeadroom on-time law.
    sc = json.load(open(os.path.join(HERE, "examples", "tps62903-smartconfig.json")))["controller"]
    sc_d = sc["manufacturerInfo"]["datasheetInfo"]
    sc_pin = sc_d["electrical"]["configurationPins"][0]
    aee = {"form": "inputOverHeadroom", "k": 1e-7, "inputPin": "VIN", "outputPin": "VOS"}
    r_st = {"kind": "resistorToGround", "resistance": {"nominal": 13.7e3}}
    row = {"strap": r_st, "switchingFrequency": {"nominal": 1e6}, "lightLoad": "forcedPwm", "outputDischarge": True,
           "feedbackSource": "externalDivider", "modeChangeWhileRunning": False}
    def sc_with(fn):
        d = json.loads(json.dumps(sc)); fn(d["manufacturerInfo"]["datasheetInfo"]); return d
    cases += [
        ("configurationStrap", True,  {"kind": "tiedLow"}),
        ("configurationStrap", True,  {"kind": "tiedLow", "threshold": {"maximum": 0.15}}),
        ("configurationStrap", True,  {"kind": "tiedHigh", "threshold": {"minimum": 1.0}}),
        ("configurationStrap", True,  r_st),
        ("configurationStrap", True,  {"kind": "resistorToGround", "resistance": {"minimum": 3.6e3, "nominal": 4.02e3, "maximum": 4.4e3}}),
        ("configurationStrap", True,  {"kind": "open"}),
        ("configurationStrap", False, {"kind": "resistorToGround"}),                                    # no resistance
        ("configurationStrap", False, {**r_st, "extra": 1}),                                            # closed
        ("configurationStrap", False, {"kind": "open", "threshold": {"minimum": 1.0}}),
        ("configurationStrap", False, {"kind": "tiedHigh", "resistance": {"nominal": 1e4}}),
        ("configurationStrap", False, {"kind": "floating"}),
        ("configurationStrap", False, {"kind": "resistorToGround", "resistance": 13.7e3}),              # bare number
        ("configurationSetting", True,  row),
        ("configurationSetting", True,  {"strap": {"kind": "tiedLow"}, "switchingFrequency": {"maximum": 2.5e6}, "onTimeLaw": aee}),
        ("configurationSetting", False, {"strap": {"kind": "open"}}),                                   # strap only
        ("configurationSetting", False, {"switchingFrequency": {"nominal": 1e6}, "lightLoad": "forcedPwm"}),  # no strap
        ("configurationSetting", False, {**row, "lightLoad": "pfm"}),
        ("configurationSetting", False, {**row, "feedbackSource": "vset"}),
        ("configurationSetting", False, {**row, "switchingFrequency": 1e6}),
        ("configurationSetting", False, {**row, "outputDischarge": "yes"}),
        ("configurationSetting", False, {**row, "outputVoltage": 3.3}),                                 # not an attribute yet
        ("configurationSetting", False, {**row, "onTimeLaw": {"form": "inputOverHeadroom", "k": 1e-7, "inputPin": "VIN"}}),
        ("configurationPin", True,  sc_pin),
        ("configurationPin", True,  {"pin": "MODE", "settings": [{"strap": {"kind": "tiedLow"}, "lightLoad": "autoLightLoad"}, row]}),
        ("configurationPin", False, {**sc_pin, "settings": sc_pin["settings"][:1]}),                     # one setting
        ("configurationPin", False, {"settings": sc_pin["settings"]}),                                   # no pin
        ("configurationPin", False, {**sc_pin, "pin": ""}),
        ("configurationPin", False, {**sc_pin, "recommendedResistorTolerance": 1}),
        ("configurationPin", False, {**sc_pin, "recommendedResistorTolerance": 0}),
        ("configurationPin", False, {**sc_pin, "resistanceTolerance": 0.04}),
        ("configurationPin", False, {**sc_pin, "openLevel": "low"}),
        ("electrical", False, {"configurationPins": []}),
        ("onTimeLaw", True,  aee),
        ("onTimeLaw", True,  {**{k: v for k, v in aee.items() if k != "outputPin"}, "outputVoltageFrom": "regulationSetpoint"}),
        ("onTimeLaw", False, {k: v for k, v in aee.items() if k != "outputPin"}),                        # neither
        ("onTimeLaw", False, {**aee, "outputVoltageFrom": "regulationSetpoint"}),                       # both
        ("onTimeLaw", False, {k: v for k, v in aee.items() if k != "k"}),                                # no k
        ("onTimeLaw", False, {**aee, "k": 0}),
        ("onTimeLaw", False, {**aee, "programmingPin": "RON"}),
        ("@root", True,  sc),
        ("@root", False, sc_with(lambda d: d.pop("controlLaw"))),                                       # AEE row, no part law
        ("@root", True,  sc_with(lambda d: [s_.pop("onTimeLaw", None) for s_ in d["electrical"]["configurationPins"][0]["settings"]]
                                  and d.pop("controlLaw"))),                                            # no row law: no part law needed
        ("@root", True,  sc_with(lambda d: d["controlLaw"].update({"onTimeLaw": aee}))),                # part-level inputOverHeadroom
    ]

    # 14. Bands and typed slots: every slot that takes a number or a band, and every slot added with them,
    #     is accepted AND refused (wrong type, unknown key or enum value, both forms at once).
    bd_b3 = {"minimum": 1, "nominal": 2, "maximum": 3}
    bd_f3 = {"minimum": 0.1, "nominal": 0.2, "maximum": 0.3}
    for bd_dname, bd_base, bd_props, bd_floor in (
            ("electrical", {}, ("quiescentCurrent", "startupCurrent", "minOnTime", "minOffTime"), 0),
            ("uvlo", {}, ("startThreshold", "stopThreshold"), None), ("uvlo", {}, ("hysteresisVoltage",), 0),
            ("protection", {"kind": "ovp"}, ("threshold", "hysteresis"), None),
            ("protection", {"kind": "ovp"}, ("restartDelay", "responseTime"), 0),
            ("errorAmplifier", {}, ("transconductance", "gainBandwidth", "outputSourceCurrent", "outputSinkCurrent"), 0),
            ("errorAmplifier", {}, ("openLoopGain",), None),
            ("currentMode", {}, ("maxThresholdVoltage",), None), ("burstMode", {}, ("entryThreshold", "exitThreshold"), None),
            ("gateDrive", {}, ("sourceCurrentPeak", "sinkCurrentPeak", "riseTime", "fallTime", "propagationDelay",
                               "propagationDelayMatching", "minPulseWidth", "inputThresholdHigh", "inputThresholdLow"), 0),
            ("linearRegulator", {}, ("shutdownCurrent", "outputNoise"), 0), ("linearRegulator", {}, ("psrr",), None),
            ("hotSwap", {}, ("currentLimit",), 0)):
        for bd_p in bd_props:
            cases += [(bd_dname, True, {**bd_base, bd_p: 2}), (bd_dname, True, {**bd_base, bd_p: bd_b3}), (bd_dname, True, {**bd_base, bd_p: {"maximum": 3}}),
                      (bd_dname, False, {**bd_base, bd_p: "2"}), (bd_dname, False, {**bd_base, bd_p: {}}), (bd_dname, False, {**bd_base, bd_p: {"typical": 2}}),
                      (bd_dname, False, {**bd_base, bd_p: {"nominal": 2, "condition": "at 25 degC"}}),
                      (bd_dname, bd_floor is None, {**bd_base, bd_p: -2}), (bd_dname, bd_floor is None, {**bd_base, bd_p: {"nominal": -2}})]
    cases += [("electrical", True, {"maxDutyCycle": 0.96}), ("electrical", True, {"maxDutyCycle": {"minimum": 0.93, "nominal": 0.96}}),
              ("electrical", False, {"maxDutyCycle": {"nominal": 96}}), ("electrical", False, {"maxDutyCycle": {"typical": 0.96}})]
    bd_cond = {"inputVoltage": {"minimum": 8, "maximum": 20}, "junctionTemperature": {"nominal": 25}}
    bd_line = {"outputVoltageChange": {"nominal": 0.008, "maximum": 0.15}, "conditions": bd_cond}
    bd_load = {"outputVoltageChange": {"nominal": 0.005, "maximum": 0.03}, "conditions": {"outputCurrent": {"minimum": 0.001, "maximum": 0.04}}}
    bd_lim = {"voltage": {"minimum": 4.8, "nominal": 5.0, "maximum": 5.2}, "conditions": {"junctionTemperature": {"nominal": 25}}}
    bd_out1 = {"output": 1, "outputType": "fixed", "outputVoltage": 1.8, "maxOutputCurrent": 0.15}
    bd_out2 = {"output": 2, "outputType": "fixed", "outputVoltage": 2.8, "maxOutputCurrent": 0.15}
    bd_pkg = {"package": "SOT-89", "junctionToAmbient": {"nominal": 225}}
    cases += [
        ("regulatorTestConditions", True, bd_cond), ("regulatorTestConditions", False, {}),
        ("regulatorTestConditions", False, {"inputVoltage": 12}), ("regulatorTestConditions", False, {**bd_cond, "note": "pulsed"}),
        ("regulatorTestConditions", False, {"outputCurrent": {"nominal": -0.1}}),
        ("lineRegulationPoint", True, bd_line), ("lineRegulationPoint", True, {"relativeOutputVoltageChangePerVolt": {"nominal": 0.0002, "maximum": 0.001}}),
        ("lineRegulationPoint", True, {"outputVoltageChangePerVolt": {"maximum": 0.001}}),
        ("lineRegulationPoint", False, {"conditions": bd_cond}), ("lineRegulationPoint", False, {**bd_line, "relativeOutputVoltageChange": {"maximum": 0.01}}),
        ("lineRegulationPoint", False, {"outputVoltageChange": 0.008}), ("lineRegulationPoint", False, {"outputVoltageChangePerAmpere": {"maximum": 0.1}}),
        ("lineRegulationPoint", False, {**bd_line, "conditions": "8 V to 20 V"}),
        ("loadRegulationPoint", True, bd_load), ("loadRegulationPoint", True, {"relativeOutputVoltageChangePerAmpere": {"maximum": 0.01}}),
        ("loadRegulationPoint", False, {"outputVoltageChangePerVolt": {"maximum": 0.001}}), ("loadRegulationPoint", False, {**bd_load, "unit": "mV"}),
        ("voltageLimitPoint", True, bd_lim), ("voltageLimitPoint", True, {"deviation": {"minimum": -0.04, "maximum": 0.04}}),
        ("voltageLimitPoint", True, {"relativeDeviation": {"minimum": -0.028, "maximum": 0.028}}),
        ("voltageLimitPoint", False, {"conditions": bd_cond}), ("voltageLimitPoint", False, {**bd_lim, "deviation": {"maximum": 0.2}}),
        ("voltageLimitPoint", False, {"voltage": 5.0}), ("voltageLimitPoint", False, {**bd_lim, "accuracy": "5 %"}),
        ("electrical", True, {"supplyVoltage": {"minimum": 4.5, "nominal": 5, "maximum": 5.5}, "powerInputVoltage": {"minimum": 3, "maximum": 24},
                              "powerInputVoltageAbsoluteMax": 28}),
        ("electrical", False, {"powerInputVoltage": 24}), ("electrical", False, {"powerInputVoltage": {"range": "3 to 24 V"}}),
        ("electrical", False, {"powerInputVoltageAbsoluteMax": 28}),                                        # no powerInputVoltage
        ("electrical", False, {"powerInputVoltage": {"maximum": 24}, "powerInputVoltageAbsoluteMax": "28 V"}),
        ("electrical", True, {"maxOnTime": {"minimum": 0.0105, "nominal": 0.012, "maximum": 0.0135}}),
        ("electrical", True, {"maxOnTime": {"nominal": 25e-6}, "maxOnTimeProgrammingResistance": 24e3}),
        ("electrical", False, {"maxOnTime": 0.012}), ("electrical", False, {"maxOnTime": {"nominal": -1}}),
        ("electrical", False, {"maxOnTimeProgrammingResistance": 24e3}), ("electrical", False, {"maxOnTime": {"nominal": 25e-6}, "maxOnTimeProgrammingResistance": 0}),
        ("electrical", True, {"referenceVoltageLimits": [bd_lim]}), ("electrical", False, {"referenceVoltageLimits": []}),
        ("electrical", False, {"referenceVoltageLimits": [{"voltage": {"nominal": 1.25}, "temperature": "25 degC"}]}),
        ("referenceOutput", True, {"voltage": {"minimum": 4.9, "nominal": 5.0, "maximum": 5.1}, "lineRegulation": [bd_line], "loadRegulation": [bd_load],
                                   "shortCircuitCurrent": {"nominal": 0.1, "maximum": 0.18}, "maximumCurrent": {"maximum": 0.02}, "voltageLimits": [bd_lim]}),
        ("referenceOutput", False, {"lineRegulation": [bd_line]}), ("referenceOutput", False, {"voltage": 5.0}),
        ("referenceOutput", False, {"voltage": {"nominal": 5.0}, "pin": "VREF"}), ("referenceOutput", False, {"voltage": {"nominal": 5.0}, "shortCircuitCurrent": {"nominal": -0.1}}),
        ("referenceOutput", False, {"voltage": {"nominal": 5.0}, "lineRegulation": [bd_load["conditions"]]}),
        ("electrical", True, {"referenceVoltage": {"nominal": 2.5}, "referenceOutput": {"voltage": {"nominal": 5.0}}}),
        ("linearRegulator", True, {"outputVoltage": 5, "lineRegulation": [bd_line], "loadRegulation": [bd_load], "outputVoltageLimits": [bd_lim],
                                   "relativeOutputNoise": {"nominal": 4e-5}, "minimumLoadCurrent": {"nominal": 0.0035, "maximum": 0.01},
                                   "adjustPinCurrent": {"nominal": 46e-6, "maximum": 1e-4}, "inputOutputDifferentialAbsoluteMax": 40}),
        ("linearRegulator", False, {"lineRegulation": [{"outputVoltageChangePerAmpere": {"maximum": 0.1}}]}), ("linearRegulator", False, {"loadRegulation": []}),
        ("linearRegulator", False, {"outputVoltageLimits": [{"voltage": "4.75 to 5.25"}]}), ("linearRegulator", False, {"relativeOutputNoise": 4e-5}),
        ("linearRegulator", False, {"minimumLoadCurrent": {"nominal": -0.01}}), ("linearRegulator", False, {"adjustPinCurrent": "46 uA"}),
        ("linearRegulator", False, {"inputOutputDifferentialAbsoluteMax": -40}), ("linearRegulator", False, {"inputOutputDifferentialAbsoluteMax": {"maximum": 40}}),
        ("linearRegulator", True, {"outputs": [bd_out1, bd_out2]}), ("linearRegulator", True, {"outputs": [bd_out1, {**bd_out2, "loadRegulation": [bd_load]}], "shutdownCurrent": {"maximum": 1e-6}}),
        ("linearRegulator", False, {"outputs": [bd_out1]}),                                                   # one output is the plain block
        ("linearRegulator", False, {"outputs": [bd_out1, bd_out2], "outputVoltage": 1.8}),                        # both forms at once
        ("linearRegulator", False, {"outputs": [bd_out1, {k: v for k, v in bd_out2.items() if k != "output"}]}),
        ("linearRegulator", False, {"outputs": [bd_out1, {**bd_out2, "output": "OUT2"}]}), ("linearRegulator", False, {"outputs": [bd_out1, {**bd_out2, "name": "second"}]}),
        ("linearRegulator", False, {"outputs": [bd_out1, {**bd_out2, "outputType": "trimmed"}]}),
        ("gateDrive", True, {"propagationDelayTurnOn": {"nominal": 30e-9, "maximum": 45e-9}, "propagationDelayTurnOff": {"nominal": 28e-9, "maximum": 43e-9},
                             "highSideOffsetVoltage": {"minimum": -1, "maximum": 80}, "highSideOffsetVoltageAbsoluteMax": 100,
                             "highSideSupplyVoltageAbsoluteMax": 100, "switchNodeSlewRateMax": 5e10}),
        ("gateDrive", False, {"propagationDelay": 30e-9, "propagationDelayTurnOn": {"nominal": 30e-9}}),    # one delay or the two edges
        ("gateDrive", False, {"propagationDelayTurnOff": 28e-9}), ("gateDrive", False, {"propagationDelayTurnOn": {"nominal": -1e-9}}),
        ("gateDrive", False, {"highSideOffsetVoltage": 80}), ("gateDrive", False, {"highSideOffsetVoltage": {"rating": 80}}),
        ("gateDrive", False, {"highSideOffsetVoltageAbsoluteMax": "100 V"}), ("gateDrive", False, {"highSideSupplyVoltageAbsoluteMax": {"maximum": 100}}),
        ("gateDrive", False, {"switchNodeSlewRateMax": 0}), ("gateDrive", False, {"switchNodeSlewRateMax": "50 V/ns"}),
        ("gateDrive", True, {"channelConfiguration": "isolatedSingle"}),                                    # one isolated channel (NCD57001F)
        ("gateDrive", False, {"channelConfiguration": "isolatedsingle"}),                                   # misspelt: the enum is closed
        ("onResistancePoint", True, {"onResistance": {"nominal": 0.02, "maximum": 0.024}, "inputVoltage": 5.5, "drainCurrent": 1, "ambientTemperature": 25}),
        ("onResistancePoint", False, {"onResistance": {"nominal": 0.02}, "inputVoltage": "5.5 V"}),
        ("onResistancePoint", False, {"onResistance": {"nominal": 0.02}, "ambientTemperature": {"nominal": 25}}),
        ("onResistancePoint", False, {"onResistance": {"nominal": 0.02}, "condition": "VIN = 5.5 V"}),
        ("hotSwap", True, {"onResistancePoints": [{"onResistance": {"nominal": 0.02, "maximum": 0.024}, "inputVoltage": 5.5, "drainCurrent": 1}],
                           "continuousCurrent": 3.5, "currentLimitRange": {"minimum": 0.15, "maximum": 1.5}, "currentLimit": {"minimum": 0.6, "nominal": 0.8, "maximum": 1.0}}),
        ("hotSwap", False, {"onResistancePoints": []}), ("hotSwap", False, {"onResistancePoints": [{"inputVoltage": 5.5}]}),
        ("hotSwap", False, {"onResistance": 0.02, "onResistancePoints": [{"onResistance": {"nominal": 0.02}}]}),   # one number or the rows
        ("hotSwap", False, {"continuousCurrent": 0}), ("hotSwap", False, {"continuousCurrent": {"maximum": 3.5}}),
        ("hotSwap", False, {"currentLimitRange": 1.5}), ("hotSwap", False, {"currentLimitRange": {"minimum": -0.15, "maximum": 1.5}}),
        ("integratedFetRatings", True, {"drainSourceBreakdownVoltage": {"minimum": 650}, "drainCurrents": [{"kind": "pulsed", "current": 12}]}),
        ("integratedFetRatings", True, {"drainCurrents": [{"kind": "continuous", "current": 3, "caseTemperature": 25}]}),
        ("integratedFetRatings", False, {}), ("integratedFetRatings", False, {"drainSourceBreakdownVoltage": 650}),
        ("integratedFetRatings", False, {"drainSourceBreakdownVoltage": {"minimum": 0}}), ("integratedFetRatings", False, {"drainCurrents": [{"kind": "peak", "current": 12}]}),
        ("integratedFetRatings", False, {"drainCurrents": [{"kind": "pulsed"}]}), ("integratedFetRatings", False, {"outputCapacitance": {"nominal": 47e-12}}),
        ("integratedPowerStage", True, {"switchCount": 1, "ratings": {"drainSourceBreakdownVoltage": {"minimum": 650}}}),
        ("integratedPowerStage", False, {"switchCount": 1, "ratings": {"breakdownVoltage": 650}}),
        ("integratedSwitch", True, {"role": "main", "drainPin": "D", "sourcePin": "GND", "ratings": {"drainSourceBreakdownVoltage": {"minimum": 650}}}),
        ("integratedSwitch", False, {"role": "main", "drainPin": "D", "sourcePin": "GND", "ratings": {}}),
        ("thermal", True, {"byPackage": [bd_pkg, {"package": "8-SOIC", "junctionToAmbient": {"nominal": 160}}]}),
        ("thermal", True, {"byPackage": [{"package": "WLCSP-6", "boardLayers": "1s2p", "thermalVias": True, "junctionToAmbient": {"nominal": 85},
                                           "junctionToTopCharacterization": {"nominal": 2}, "copperArea": 6.45e-4}]}),
        ("thermal", False, {"byPackage": []}), ("thermal", False, {"byPackage": [{"package": "SOT-89"}]}),                 # no figure
        ("thermal", False, {"byPackage": [{"junctionToAmbient": {"nominal": 225}}]}),                                    # no package
        ("thermal", False, {"byPackage": [{**bd_pkg, "junctionToAmbient": 225}]}), ("thermal", False, {"byPackage": [{**bd_pkg, "boardLayers": "4 layer"}]}),
        ("thermal", False, {"byPackage": [{**bd_pkg, "thermalVias": "one"}]}), ("thermal", False, {"byPackage": [{**bd_pkg, "board": "JEDEC high-K"}]}),
        ("thermal", False, {"byPackage": [{**bd_pkg, "copperArea": 0}]}),
        ("thermal", True, {"byPackage": [{**bd_pkg, "boardLayers": "2s2p", "testMethod": "coldPlate"}]}),
        ("thermal", False, {"byPackage": [{**bd_pkg, "testMethod": "cold plate method"}]}),
        ("supervisor", True, {"kind": "resetTimer", "resetTimer": {"inputHoldTime": {"minimum": 6, "nominal": 7.5, "maximum": 9},
                                                                    "resetPulseWidth": {"minimum": 0.32, "nominal": 0.4, "maximum": 0.48}}}),
        ("supervisor", True, {"kind": "voltageMonitor", "threshold": {"nominal": 3.3}, "thresholdHysteresis": {"minimum": 0.03, "nominal": 0.05, "maximum": 0.1}}),
        ("supervisor", False, {"kind": "pushButton"}), ("supervisor", False, {"resetTimer": {"inputHoldTime": {"nominal": 7.5}}}),   # needs kind resetTimer
        ("supervisor", False, {"kind": "voltageMonitor", "resetTimer": {"inputHoldTime": {"nominal": 7.5}}}),
        ("supervisor", False, {"kind": "resetTimer", "resetTimer": {}}), ("supervisor", False, {"kind": "resetTimer", "resetTimer": {"inputHoldTime": 7.5}}),
        ("supervisor", False, {"kind": "resetTimer", "resetTimer": {"holdTime": {"nominal": 7.5}}}), ("supervisor", False, {"thresholdHysteresis": 0.05}),
        ("supervisor", False, {"thresholdHysteresis": {"nominal": -0.05}}),
        ("protection", True, {"kind": "ovp", "relativeThreshold": {"fraction": {"minimum": 1.10, "nominal": 1.15, "maximum": 1.20}, "of": "outputVoltage"}}),
        ("protection", True, {"kind": "uvp", "relativeThreshold": {"fraction": bd_f3, "of": "referenceVoltage"}, "hysteresis": 0.02}),
        ("protection", False, {"kind": "ovp", "relativeThreshold": {"fraction": {"nominal": 1.15}}}),                     # of what
        ("protection", False, {"kind": "ovp", "relativeThreshold": {"fraction": 1.15, "of": "outputVoltage"}}),
        ("protection", False, {"kind": "ovp", "relativeThreshold": {"fraction": {"nominal": 1.15}, "of": "VOUT"}}),
        ("protection", False, {"kind": "ovp", "relativeThreshold": {"fraction": {"nominal": 1.15}, "of": "outputVoltage", "cycles": 2}}),
        ("protection", False, {"kind": "ovp", "threshold": 1.15, "relativeThreshold": {"fraction": {"nominal": 1.15}, "of": "outputVoltage"}}),
        ("protection", False, {"kind": "ovp", "relativeThreshold": {"fraction": {"nominal": 0}, "of": "outputVoltage"}}),
        ("function", True, {"category": "pfcController", "modulation": "controlledOnTime"}),
        ("function", False, {"category": "pfcController", "modulation": "controlled on-time"}),
        # 2027-01-01 (Alf ruling 252)
        ("function", True, {"category": "pwmController", "regulationSensing": "primarySide"}),
        ("function", True, {"category": "pwmController", "regulationSensing": "secondarySide"}),
        ("function", False, {"category": "pwmController", "regulationSensing": "primary side"}),
        ("function", False, {"category": "pwmController", "regulationSensing": True}),
    ]
    # ruling 255 (2027-01-01): datasheetInfo.stages of a combination controller
    combo = json.load(open(os.path.join(HERE, "examples", "fan6920mr-pfc-and-quasi-resonant-flyback.json")))
    combo_ds = combo["controller"]["manufacturerInfo"]["datasheetInfo"]
    def on_combo(change):
        d = json.loads(json.dumps(combo_ds))
        change(d)
        return d
    def stage_of(d, name):
        return next(s for s in d["stages"] if s["stage"] == name)
    cases += [
        ("datasheetInfo", True,  combo_ds),
        ("datasheetInfo", False, on_combo(lambda d: d["stages"].pop())),                                   # one stage only
        ("datasheetInfo", False, on_combo(lambda d: d["stages"].append(d["stages"][0]))),                  # three
        ("datasheetInfo", False, on_combo(lambda d: d.update(stages=[stage_of(d, "pfc")] * 2))),           # pfc twice
        ("datasheetInfo", False, on_combo(lambda d: stage_of(d, "dcDc").update(stage="standby"))),         # no such stage
        ("datasheetInfo", False, on_combo(lambda d: stage_of(d, "pfc").pop("function"))),
        ("datasheetInfo", False, on_combo(lambda d: stage_of(d, "pfc")["function"].update(category="pwmController"))),
        ("datasheetInfo", False, on_combo(lambda d: stage_of(d, "dcDc")["function"].update(category="pfcController"))),
        ("datasheetInfo", False, on_combo(lambda d: stage_of(d, "dcDc").update(remark="x"))),              # no free keys
        ("datasheetInfo", False, on_combo(lambda d: d.update(controlLaw=pcm_p))),                          # no part-wide law
        *(("datasheetInfo", False, on_combo(lambda d, k=k, v=v: stage_of(d, "dcDc")["electrical"].update({k: v})))
          for k, v in (("supplyVoltage", {"maximum": 25}), ("supplyVoltageAbsoluteMax", 30), ("quiescentCurrent", 1e-3),
                       ("startupCurrent", 1e-5), ("shutdownCurrent", 1e-6), ("highVoltageStartup", "integrated"))),
    ]
    # rulings 256-259 (2027-01-01): inverse control pin, switching-stop level, sense limit per slope, current limit per output
    slow_0101, fast_0101 = ({"voltage": {"minimum": lo, "nominal": ty, "maximum": hi}, "slewRate": sr}
                  for lo, ty, hi, sr in ((0.61, 0.65, 0.69, 5e4), (0.64, 0.68, 0.72, 2e5)))                 # TEST INPUTS
    off_0101 = {"stopThreshold": 5.0, "switchingStopThreshold": {"minimum": 6.0, "nominal": 7.0, "maximum": 8.0}}
    clock_0102 = {"minimum": 1.3e6, "nominal": 1.5e6, "maximum": 1.7e6}                                              # FAN53602
    start_0102 = [{"voltage": 1.05, "selectPin": "VSEL", "selectLevel": "low"}, {"voltage": 1.20, "selectPin": "VSEL", "selectLevel": "high"}]
    half_0102 = {"programming": "resistorCapacitor", "programmingPin": "RT/CT", "outputFrequencyDivider": 2,
                 "frequencyAccuracy": {"frequency": {"minimum": 47e3, "nominal": 52e3, "maximum": 57e3},
                                       "conditions": {"timingResistance": 10e3, "timingCapacitance": 3.3e-9}}}   # UC3844
    sink_0101 = [{"current": {"nominal": 0.7}, "outputVoltage": 2}, {"current": {"nominal": 1.2}, "outputVoltage": 10}]   # TEST INPUTS
    two_0101 = lambda **kw: {"outputs": [{"output": 1, "currentLimit": {"minimum": 0.55, "nominal": 0.85}, **kw}, {"output": 2}]}
    cases += [
        *(("controlInput", True, {"pin": "PFCCOMP", "offset": {"nominal": 3.5}, **x}) for x in ({}, {"polarity": "inverse"}, {"polarity": "direct"})),
        *(("controlInput", False, {"pin": "PFCCOMP", "polarity": x}) for x in ("negative", True, "")),
        ("uvlo", True, {"startThreshold": 12.0, **off_0101}), ("uvlo", True, {**off_0101, "switchingStopThreshold": 7}),
        ("uvlo", True, {"startThreshold": 12.0, "hysteresisVoltage": 7.0, "switchingStopThreshold": 7}),
        ("uvlo", False, {"startThreshold": 12.0, "switchingStopThreshold": 7}),                             # no turn-off level
        ("uvlo", False, {**off_0101, "switchingStopThreshold": "7 V"}),
        ("currentMode", True, {"maxThresholdPoints": [slow_0101, fast_0101]}),
        ("currentMode", False, {"maxThresholdPoints": [slow_0101]}),                                             # one row: maxThresholdVoltage
        ("currentMode", False, {"maxThresholdPoints": [slow_0101, fast_0101], "maxThresholdVoltage": 0.65}),          # two homes
        ("currentMode", False, {"maxThresholdPoints": [slow_0101, {"voltage": {"nominal": 0.68}}]}),             # no slope
        ("currentMode", False, {"maxThresholdPoints": [slow_0101, {**fast_0101, "slewRate": 0}]}),
        ("currentMode", False, {"maxThresholdPoints": [slow_0101, {**fast_0101, "remark": "x"}]}),
        ("protection", True, {"kind": "ocp", "threshold": bd_f3, "settingResistance": 182e3}),                       # FAN2110
        ("protection", True, {"kind": "ocp", "threshold": bd_f3, "settingResistance": "open"}),                      # FAN2103
        ("protection", False, {"kind": "ocp", "threshold": bd_f3, "settingResistance": "RILIM open"}),
        ("protection", False, {"kind": "ocp", "threshold": bd_f3, "settingResistance": 0}),
        ("protection", False, {"kind": "ocp", "settingResistance": 182e3}),                                          # of which level
        ("synchronization", True, {"role": "externalClockIn", "clockFrequency": clock_0102}), ("synchronization", True, {"clockFrequency": clock_0102}),
        ("synchronization", False, {"role": "masterOnly", "clockFrequency": clock_0102}),
        ("synchronization", False, {"role": "externalClockIn", "clockFrequency": 1.5e6}),
        ("synchronization", False, {"role": "externalClockIn", "clockFrequency": {"nominal": 0}}),
        ("digitalInterface", True, {"kind": "i2c", "vidDac": {"powerUpVoltages": start_0102}}),                      # FAN5365UC00X
        ("digitalInterface", True, {"kind": "i2c", "vidDac": {"powerUpVoltages": [{"voltage": 1.15}]}}),
        ("digitalInterface", False, {"kind": "i2c", "vidDac": {"powerUpVoltages": []}}),
        ("digitalInterface", False, {"kind": "i2c", "vidDac": {"powerUpVoltages": [{"voltage": 1.05, "selectPin": "VSEL"}]}}),   # at which level
        ("digitalInterface", False, {"kind": "i2c", "vidDac": {"powerUpVoltages": [{"voltage": 1.05, "selectPin": "VSEL", "selectLevel": "VSEL0"}]}}),
        ("digitalInterface", False, {"kind": "i2c", "vidDac": {"powerUpVoltages": [{"voltage": 1.05, "remark": "x"}]}}),
        ("oscillator", True, half_0102), ("oscillator", True, {**half_0102, "outputFrequencyDivider": 1}),
        ("oscillator", False, {**half_0102, "outputFrequencyDivider": 4}), ("oscillator", False, {**half_0102, "outputFrequencyDivider": 0.5}),
        ("oscillator", False, {"programming": "variable", "outputFrequencyDivider": 2}),                    # no oscillator to divide
        ("gateDrive", True, {"sinkCurrentPoints": sink_0101}), ("gateDrive", False, {"sinkCurrentPoints": sink_0101[:1]}),
        ("gateDrive", False, {"sinkCurrentPoints": sink_0101, "sinkCurrentPeak": 1.2}),                     # two homes
        ("gateDrive", False, {"sinkCurrentPoints": [sink_0101[0], {"current": {"nominal": 1.2}}]}),         # no voltage
        ("gateDrive", False, {"sinkCurrentPoints": [sink_0101[0], {"current": {"nominal": -1.2}, "outputVoltage": 10}]}),
        ("linearRegulator", True, two_0101()), ("linearRegulator", False, two_0101(currentLimit=0.85)),
        ("linearRegulator", False, two_0101(currentLimit={"nominal": 0})), ("linearRegulator", False, {"currentLimit": {"nominal": 0.85}}),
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
    gd = {"gateDrive": {"outputLevels": [{**bs, "onLevel": "low"}]}}
    ea = {"errorAmplifier": {"outputLevels": {"high": hi, "low": lo}}}
    pin_cases = [
        (True,  mk(pins, {**gd, **ea})),
        (False, mk(pins, {"errorAmplifier": {"outputLevels": {"high": hi, "low": {**lo, "referencePin": "GND"}}}})),
        (False, mk(pins, {"errorAmplifier": {"outputLevels": {"high": {**hi, "referencePin": "VREF"}}}})),
        (True,  mk(pins + [{"pin": "4", "name": "FB", "function": "feedback"}], {"errorAmplifier": {"disable": off}})),
        (False, mk(pins, {"errorAmplifier": {"disable": off}})),                                  # FB not listed
        (False, mk(pins, {"gateDrive": {"outputLevels": [{**bs, "supplyPin": "VCC", "onLevel": "low"}]}})),
        (False, mk([p for p in pins if p["function"] != "gate"], gd)),                             # output pin not listed
        (True,  mk(pins + [{"pin": "4", "name": "GDRV2", "function": "gate"}], gd)),               # a second gate pin is fine now
    ]
    # 2026-12-03 (Alf): the four output-pin checks replace "exactly one gate pin"
    lpins = [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "PGND", "function": "pgnd"},
             {"pin": "3", "name": "AGND", "function": "agnd"}, {"pin": "4", "name": "DR", "function": "gate"}]
    rcd = {**rc, "onLevel": "high", "output": {"kind": "single", "pin": "DR"}}
    dpins = [{"pin": "1", "name": "IN", "function": "logicInput"}, {"pin": "2", "name": "VDD", "function": "vdd"},
             {"pin": "3", "name": "GND", "function": "ground"}, {"pin": "4", "name": "OUTH", "function": "gate"},
             {"pin": "5", "name": "OUTL", "function": "gate"}, {"pin": "6", "name": "INB", "function": "logicInput"},
             {"pin": "7", "name": "OUTB", "function": "pwmOutput"}]
    spl = {**rrh, "output": sp, "inputPin": "IN"}
    def mkd(entries, p=dpins):
        c = mk(p, {"gateDrive": {"outputLevels": entries}})
        c["manufacturerInfo"]["datasheetInfo"]["function"] = {"category": "gateDriver"}
        return c
    pin_cases += [
        (True,  mk(lpins, {"gateDrive": {"outputLevels": [rcd]}})),
        (False, mk(lpins, {"gateDrive": {"outputLevels": [{**rcd, "referencePin": "GND"}]}})),        # referencePin not listed
        (False, mk(lpins, {"gateDrive": {"outputLevels": [{**rcd, "referencePin": "VIN"}]}})),        # capped against itself
        (True,  mkd([spl])),
        (True,  mkd([spl, {**rrh, "output": {"kind": "single", "pin": "OUTB"}, "inputPin": "INB"}])),
        (False, mkd([{**spl, "output": {**sp, "sinkPin": "OUTX"}}])),                                 # sinkPin not listed
        (False, mkd([{**spl, "inputPin": "INX"}])),                                                   # inputPin not listed
        (False, mkd([{**spl, "output": {**sp, "sinkPin": "OUTH"}}])),                                 # sourcePin == sinkPin
        (False, mkd([spl, {**rrh, "output": {"kind": "single", "pin": "OUTH"}, "inputPin": "INB"}])), # two entries on one pin
        (False, mkd([spl, {**rrh, "output": {"kind": "single", "pin": "OUTB"}, "inputPin": "IN"}])),  # shared inputPin
        (False, mkd([{**spl, "output": {"kind": "single", "pin": "VDD"}}])),                         # output pin is vdd
    ]
    # 2026-12-10 (Alf, ABT #3541): integrated switches
    bpins = [{"pin": "1", "name": "VIN", "function": "vin"}, {"pin": "2", "name": "SW", "function": "switchNode"},
             {"pin": "3", "name": "GND", "function": "ground"}, {"pin": "4", "name": "SW2", "function": "switchNode"}]
    hs = {"role": "main", "drainPin": "VIN", "sourcePin": "SW"}
    ls = {"role": "synchronous", "drainPin": "SW", "sourcePin": "GND"}
    def mks(switches, count=None, channels=None):
        c = mk(bpins, {"integratedPowerStage": {"switches": switches, **({"switchCount": count} if count else {})}})
        if channels:
            c["manufacturerInfo"]["datasheetInfo"]["function"] = {"category": "pwmController", "channelCount": channels}
        return c
    pin_cases += [
        (True,  mks([hs, ls], 2)),
        (False, mks([hs, ls], 1)),                                                    # switchCount != len
        (False, mks([hs, {**ls, "sourcePin": "PGND"}])),                              # pin not listed
        (True,  mks([{**hs, "converterChannel": 1}, {**ls, "converterChannel": 1},
                     {**hs, "sourcePin": "SW2", "converterChannel": 2}], 3, 2)),
        (False, mks([{**hs, "converterChannel": 1}, {**hs, "sourcePin": "SW2", "converterChannel": 1}], 2, 2)),  # two mains in ch 1
        (False, mks([{**hs, "converterChannel": 1}, {**ls}], 2, 2)),                  # converterChannel missing
        (False, mks([{**hs, "converterChannel": 3}], 1, 2)),                          # channel out of range
    ]
    # 2026-12-10 (Alf, ABT #3543): four-switch buck-boost pins and gateOutputs
    fpins = [{"pin": str(i + 1), "name": n, "function": f} for i, (n, f) in enumerate([
        ("VISNS", "vSense"), ("VOSNS", "vSense"), ("CS", "currentSensePositive"), ("CSG", "currentSenseNegative"),
        ("SLOPE", "slopeCompensation"), ("HDRV1", "gateHighSide"), ("LDRV1", "gateLowSide"), ("HDRV2", "gateHighSide"),
        ("LDRV2", "gateLowSide"), ("BOOT1", "bootstrap"), ("SW1", "switchNode"), ("BOOT2", "bootstrap"),
        ("SW2", "switchNode"), ("VCC", "vcc"), ("PGND", "pgnd"), ("SS", "softStart"), ("MODE", "modeSelect")])]
    def lvl(pin, hi, lo):
        return {"kind": "railToRail", "highPin": hi, "lowPin": lo, "onLevel": "high", "output": {"kind": "single", "pin": pin}}
    flv = [lvl("HDRV1", "BOOT1", "SW1"), lvl("LDRV1", "VCC", "PGND"), lvl("HDRV2", "BOOT2", "SW2"), lvl("LDRV2", "VCC", "PGND")]
    def mkf(law=fbb, levels=flv, p=fpins, extra=None):
        c = mk(p, {"gateDrive": {"outputLevels": levels}, "slopeCompensation": fsc, **(extra or {})})
        c["manufacturerInfo"]["datasheetInfo"]["controlLaw"] = law
        return c
    pin_cases += [
        (True,  mkf()),
        (True,  mkf(extra={"softStart": {"pin": "SS"}, "modePin": ms})),
        (False, mkf(levels=flv[:3])),                                                         # LDRV2 has no entry
        (False, mkf(law={**fbb, "gateOutputs": {**fbb["gateOutputs"], "boostLowSide": "LDRV1"}})),  # pin used twice
        (False, mkf(law={**fbb, "currentSense": {**fbb["currentSense"], "returnPin": "CSN"}})),     # returnPin not listed
        (False, mkf(extra={"slopeCompensation": {"ramp": {**fsc["ramp"], "pin": "RAMP"}}})),
        (False, mkf(p=[p for p in fpins if p["name"] != "VOSNS"])),
        (False, mkf(extra={"softStart": {"pin": "SS2"}})),
        (False, mkf(extra={"modePin": {**ms, "levels": [ms["levels"][0], ms["levels"][1], {**ms["levels"][1], "fromVoltage": {"nominal": 0.5}}]}})),
        (False, mkf(extra={"frequencyDither": {"pin": "MODE", "current": 1e-5, "upperThreshold": 1.1, "lowerThreshold": 1.2, "deviation": 0.05}})),
    ]
    # 2026-12-10 COMP-to-PWM ruling: controlInput.pin names a pin of the part
    cpins = pins + [{"pin": "5", "name": "COMP", "function": "compensation"}]
    pin_cases += [
        (True,  mk(cpins, {"controlInput": {"pin": "COMP", "offset": {"nominal": 1.4}, "gain": {"nominal": 0.33}}})),
        (True,  mk(cpins, {"controlInput": {"pin": "COMP"}})),
        (False, mk(pins, {"controlInput": {"pin": "COMP"}})),                                       # COMP not listed
        (False, mk(cpins, {"controlInput": {"pin": "CTL"}})),
    ]
    # 2026-12-12 primarySideRegulated: pins, ascending control law, start-up window
    ppins = [{"pin": str(i + 1), "name": n, "function": f} for i, (n, f) in enumerate([("VS", "vSense"), ("CS", "currentSense"), ("CBC", "other")])]
    def mkp(law, p=ppins):
        c = mk(p, {"leadingEdgeBlanking": leb})
        c["manufacturerInfo"]["datasheetInfo"]["controlLaw"] = law
        return c
    def mkl(law, el):
        c = mk(ppins, el)
        c["manufacturerInfo"]["datasheetInfo"]["controlLaw"] = law
        return c
    pin_cases += [
        (True,  mkp(psr)),
        (False, mkp(psr, ppins[1:])), (False, mkp(psr, [ppins[0], ppins[2]])), (False, mkp(psr, ppins[:2])),      # VS / CS / CBC not listed
        (False, mkp(edit(psr, ["modulationLaw"], points=psr["modulationLaw"]["points"][::-1]))),                        # descending
        (False, mkp(edit(psr, ["modulationLaw", "points", 1], controlVoltage=1))),                                   # repeated
        (False, mkp(edit(psr, ["startup", "specialMode"], exitVsLevel=1.3))),
        # 2026-12-13: the pins the shared blocks and the other laws name
        *((ok, mkl(law_, el)) for ok, law_, el in (
            (True,  {}, {"enable": {**en, "pin": "VS"}}), (False, {}, {"enable": en}),
            (True,  {}, {"disconnectSwitchGate": {**dsg, "gatePin": "VS", "sourcePin": "CS", "supplyPin": "CBC"}}),
            *((False, {}, {"disconnectSwitchGate": {**dsg, "gatePin": "VS", "sourcePin": "CS", "supplyPin": "CBC", k: "VDD"}})
              for k in ("gatePin", "sourcePin", "supplyPin")),
            # ruling 175 draft: the pump's pins, its ascending regulation points, and the blocks its enabledBy names
            (True,  {}, {"bootstrapChargePump": {**bcp, "bootPin": "VS", "switchNodePin": "CS"}, "enable": {**en, "pin": "CBC"},
                         "uvlo": [{"startThreshold": 4.0, "stopThreshold": 3.7, "side": "input"}]}),
            *((False, {}, {"bootstrapChargePump": {**bcp, "bootPin": "VS", "switchNodePin": "CS", k: "BST"}, "enable": {**en, "pin": "CBC"},
                           "uvlo": [{"startThreshold": 4.0, "stopThreshold": 3.7, "side": "input"}]}) for k in ("bootPin", "switchNodePin")),
            (False, {}, {"bootstrapChargePump": {**bcp, "bootPin": "VS", "switchNodePin": "VS"}, "enable": {**en, "pin": "CBC"},
                         "uvlo": [{"startThreshold": 4.0, "stopThreshold": 3.7, "side": "input"}]}),
            (False, {}, {"bootstrapChargePump": {**bcp, "bootPin": "VS", "switchNodePin": "CS", "regulation": bcp["regulation"][::-1]},
                         "enable": {**en, "pin": "CBC"}, "uvlo": [{"startThreshold": 4.0, "stopThreshold": 3.7, "side": "input"}]}),
            (False, {}, {"bootstrapChargePump": {**bcp, "bootPin": "VS", "switchNodePin": "CS"},
                         "uvlo": [{"startThreshold": 4.0, "stopThreshold": 3.7, "side": "input"}]}),                       # no enable block
            (False, {}, {"bootstrapChargePump": {**bcp, "bootPin": "VS", "switchNodePin": "CS"}, "enable": {**en, "pin": "CBC"},
                         "uvlo": [{"startThreshold": 2.0, "stopThreshold": 1.7, "side": "floating"}]}),                    # no input uvlo
            # ruling 180 draft: gateSourceDetection needs electrical.disconnectSwitchGate.gateSourceDetection in the record
            (True,  {}, {"bootstrapChargePump": {**bcp, "bootPin": "VS", "switchNodePin": "CS", "enabledBy": ["gateSourceDetection"]},
                         "disconnectSwitchGate": {**dsg, "gatePin": "VS", "sourcePin": "CS", "supplyPin": "CBC", "gateSourceDetection": gsd}}),
            (False, {}, {"bootstrapChargePump": {**bcp, "bootPin": "VS", "switchNodePin": "CS", "enabledBy": ["gateSourceDetection"]},
                         "disconnectSwitchGate": {**dsg, "gatePin": "VS", "sourcePin": "CS", "supplyPin": "CBC"}}),             # no detection
            (False, {}, {"bootstrapChargePump": {**bcp, "bootPin": "VS", "switchNodePin": "CS", "enabledBy": ["gateSourceDetection"]}}),  # no dsg
            (True,  {}, {"slopeCompensation": {"ramp": {**pr, "programmingPin": "VS"}}}), (False, {}, {"slopeCompensation": {"ramp": pr}}),
            (True,  {}, {"slopeCompensation": {"ramp": {**pfp, "pin": "VS"}}}), (False, {}, {"slopeCompensation": {"ramp": pfp}}),
            (True,  {}, {"batteryCharger": bc}), (False, {}, {"batteryCharger": {"cells": {"minimum": 4, "maximum": 2}}}),
            (True,  {}, {"modePin": {"pin": "VS", "levels": [lo_, hi_]}}), (False, {}, {"modePin": {"pin": "MODE", "levels": [lo_, hi_]}}),
            (True,  {**pcm_p, "currentSense": {"pin": "CS", "internalGain": 1}}, {}), (False, pcm_p, {}),
            (True,  {**pcm_p, "currentSense": {**emu, "rampPin": "CBC"}}, {}), (False, {**pcm_p, "currentSense": emu}, {}),
            (True,  {"controlScheme": "voltageModePWM", "ramp": {"kind": "inputFeedForward", "fractionOfInput": 0.1, "inputPin": "VS"}}, {}),
            (False, {"controlScheme": "voltageModePWM", "ramp": {"kind": "inputFeedForward", "fractionOfInput": 0.1, "inputPin": "VDD"}}, {}),
            (False, cot_p, {}), (True, {**cot_p, "onTimeLaw": {**law, "programmingPin": "CS", "inputPin": "VS"}}, {}))),
    ]
    # DRAFT 2026-12-21 (ruling 205 (2)/(4)): gaps 1-8 pin rules
    gpins = [{"pin": str(i + 1), "name": n, "function": f} for i, (n, f) in enumerate([
        ("VIN", "vin"), ("UVLO", "uvlo"), ("ENABLE", "enable"), ("DIS", "enable"), ("SS", "softStart"), ("BP", "other"),
        ("OSC", "other"), ("ISNS", "currentSense"), ("GND", "ground"), ("OUT_A", "gate"), ("OUT_B", "gate"), ("TIME", "other"),
        ("REF", "other"), ("RON", "other"), ("ROFF", "other"), ("RAMP", "other"), ("DCL", "other"), ("RT", "other"), ("COMP", "compensation"),
        ("HO1", "gateHighSide"), ("LO1", "gateLowSide"), ("HO2", "gateHighSide"), ("LO2", "gateLowSide"), ("EN1", "enable"), ("EN2", "enable"),
        ("SS1", "softStart"), ("SS2", "softStart"), ("DRV", "other"), ("VGG", "other"), ("CL", "other"), ("FB", "feedback"), ("ZCD", "other")])]
    def lv1(pin):
        return {"kind": "railToRail", "highPin": "BP", "lowPin": "GND", "onLevel": "high", "output": {"kind": "single", "pin": pin}}
    two = [lv1("OUT_A"), lv1("OUT_B")]
    def mkg(el=None, law=None, extra=None, p=gpins):
        c = mk(p, el or {})
        if law:
            c["manufacturerInfo"]["datasheetInfo"]["controlLaw"] = law
        c["manufacturerInfo"]["datasheetInfo"].update(extra or {})
        return c
    th = {"startThreshold": {"nominal": 1.2}}
    ac8 = {"kind": "activeClamp", "mainOutput": "OUT_A", "clampOutput": "OUT_B", "delay": {"kind": "programmedByResistor", "pin": "TIME",
           "configurations": [{"slope": 2.8e-12, "offset": 2e-9, "relation": "overlap"}, {"farEndPin": "REF", "slope": 2.9e-12, "offset": 14e-9, "relation": "deadTime"}]}}
    alt8 = {"kind": "alternating", "outputs": ["OUT_A", "OUT_B"], "forcedOffTime": {"kind": "oscillatorOffTime"}}
    oot8 = {"programming": "resistorPair", "frequencyEquation": {"form": "onOffTimeR", "validRange": {"maximum": 1e6},
            "onTime": {"pin": "RON", "slope": 36.1e-12, "offset": 0}, "offTime": {"pin": "ROFF", "slope": 15e-12, "offset": 170e-9}}}
    chs = [{"channel": 1, "controlLaw": pcm_p, "gateOutputs": ["HO1", "LO1"], "enable": {"pin": "EN1", **th},
            "softStart": {"pin": "SS1", "chargeCurrent": {"nominal": 1e-5}, "reference": "lowerOfSoftStartAndReference"}},
           {"channel": 2, "controlLaw": pcm_p, "gateOutputs": ["HO2", "LO2"], "enable": {"pin": "EN2", **th}}]
    four = [lv1("HO1"), lv1("LO1"), lv1("HO2"), lv1("LO2")]
    sv8 = {"kind": "ocp", "senseVoltage": {"positivePin": "ISNS", "negativePin": "GND", "threshold": {"nominal": 0.15}}}
    ssr8 = {"pin": "SS", "chargeResistance": {"nominal": 4.3e5}, "chargeSourcePin": "BP", "reference": "lowerOfSoftStartAndReference"}
    cfl = {"controlScheme": "cascodeFlyback", "cascodeDrive": {"sourceDrivePin": "DRV", "gateBiasPin": "VGG"}, "peakCurrent": {"programmingPin": "CL"},
           "feedback": {"pin": "FB"}, "valley": {"pin": "ZCD"}}
    pin_cases += [
        (True,  mkg({"enable": {"pin": "ENABLE", **th}, "lineUvlo": {"pin": "UVLO", **th}})),
        (False, mkg({"lineUvlo": {"pin": "UVLOX", **th}})),                                               # lineUvlo pin not listed
        (False, mkg({"disable": {"pin": "DISX", **th}})),                                                 # disable pin not listed
        (False, mkg({"enable": {"pin": "UVLO", **th}, "lineUvlo": {"pin": "UVLO", **th}})),               # enable and lineUvlo on one pin
        (False, mkg({"enable": {"pin": "DIS", **th}, "disable": {"pin": "DIS", **th}})),                  # enable and disable on one pin
        (True,  mkg({"softStart": ssr8})),
        (False, mkg({"softStart": {**ssr8, "chargeSourcePin": "VDDX"}})),                                 # charge source not listed
        (False, mkg({"softStart": {**ssr8, "chargeSourcePin": "SS"}})),                                   # charges from itself
        (True,  mkg({"oscillator": {"programming": "resistor", "pinSelection": {"pin": "OSC"}}})),
        (False, mkg({"oscillator": {"programming": "resistor", "pinSelection": {"pin": "OSCX"}}})),
        (True,  mkg({"oscillator": {"programming": "resistor", "pinSelection": {"pin": "OSC", "settings": [
            {"logicLevel": "low", "programmingWindow": {"minimum": 27e3, "maximum": 95e3}}]}}})),
        (False, mkg({"oscillator": {"programming": "resistor", "pinSelection": {"pin": "OSC", "settings": [
            {"logicLevel": "low", "programmingWindow": {"minimum": 95e3, "maximum": 27e3}}]}}})),           # window minimum > maximum
        (False, mkg({"oscillator": {"programming": "resistor", "pinSelection": {"pin": "OSC", "settings": [
            {"logicLevel": "low", "programmingWindow": {"minimum": 27e3, "maximum": 27e3}}]}}})),           # empty window
        (True,  mkg(extra={"protections": [sv8]})),
        (False, mkg(extra={"protections": [{**sv8, "senseVoltage": {**sv8["senseVoltage"], "negativePin": "AGND"}}]})),
        (False, mkg(extra={"protections": [{**sv8, "senseVoltage": {**sv8["senseVoltage"], "negativePin": "ISNS"}}]})),
        (True,  mkg({"gateDrive": {"outputLevels": four}}, extra={"channels": chs, "function": {"category": "pwmController", "channelCount": 2}})),
        (False, mkg({"gateDrive": {"outputLevels": four}}, extra={"channels": [chs[0], {**chs[1], "channel": 1}]})),       # channel 1 twice
        (False, mkg({"gateDrive": {"outputLevels": four}}, extra={"channels": [chs[0], {**chs[1], "channel": 3}]})),       # numbers not 1..n
        (False, mkg({"gateDrive": {"outputLevels": four}}, extra={"channels": chs, "function": {"category": "pwmController", "channelCount": 3}})),
        (False, mkg({"gateDrive": {"outputLevels": four}}, extra={"channels": [chs[0], {**chs[1], "gateOutputs": ["HO3"]}]})),  # not an output
        (False, mkg({"gateDrive": {"outputLevels": four}}, extra={"channels": [chs[0], {**chs[1], "gateOutputs": ["HO1"]}]})),  # shared output
        (False, mkg({"gateDrive": {"outputLevels": four}}, extra={"channels": [chs[0], {**chs[1], "enable": {"pin": "EN1", **th}}]})),
        (False, mkg({"gateDrive": {"outputLevels": four}}, extra={"channels": [chs[0], {**chs[1], "enable": {"pin": "ENX", **th}}]})),
        (False, mkg({"gateDrive": {"outputLevels": four}}, extra={"channels": [{**chs[0], "softStart": {**chs[0]["softStart"], "pin": "SSX"}}, chs[1]]})),
        (False, mkg({"gateDrive": {"outputLevels": four}}, extra={"channels": [{**chs[0], "controlInput": {"pin": "COMPX"}}, chs[1]]})),
        (True,  mkg({"gateDrive": {"outputLevels": two, "outputArrangement": ac8}})),
        (True,  mkg({"gateDrive": {"outputLevels": two, "outputArrangement": alt8}, "oscillator": oot8})),
        (False, mkg({"gateDrive": {"outputLevels": two[:1], "outputArrangement": ac8}})),                 # clamp output has no entry
        (False, mkg({"gateDrive": {"outputLevels": two + [lv1("HO1")], "outputArrangement": ac8}})),      # a third entry
        (False, mkg({"gateDrive": {"outputLevels": two, "outputArrangement": {**ac8, "clampOutput": "OUT_A"}}})),
        (False, mkg({"gateDrive": {"outputLevels": two, "outputArrangement": {**ac8, "delay": {**ac8["delay"], "pin": "TIMEX"}}}})),
        (False, mkg({"gateDrive": {"outputLevels": two, "outputArrangement": {**ac8, "delay": {**ac8["delay"], "configurations": [
            ac8["delay"]["configurations"][0], {**ac8["delay"]["configurations"][1], "farEndPin": "REFX"}]}}}})),
        (False, mkg({"gateDrive": {"outputLevels": two, "outputArrangement": {**ac8, "delay": {**ac8["delay"], "configurations": [
            ac8["delay"]["configurations"][0], {**ac8["delay"]["configurations"][1], "farEndPin": "TIME"}]}}}})),
        (False, mkg({"gateDrive": {"outputLevels": two, "outputArrangement": {**ac8, "delay": {**ac8["delay"], "configurations": [
            ac8["delay"]["configurations"][0], {**ac8["delay"]["configurations"][1], "farEndPin": None}]}}}})),   # ground twice
        (False, mkg({"oscillator": {**oot8, "frequencyEquation": {**oot8["frequencyEquation"], "offTime": {"pin": "RON", "slope": 1e-12, "offset": 0}}}})),
        (False, mkg({"oscillator": {**oot8, "frequencyEquation": {**oot8["frequencyEquation"], "onTime": {"pin": "RONX", "slope": 1e-12, "offset": 0}}}})),
        (True,  mkg(law={"controlScheme": "voltageModePWM", "ramp": {"kind": "rampPin", "pin": "RAMP"},
                          "dutyCycleClamp": {"kind": "pinRatio", "pin": "DCL", "referencePin": "RT"},
                          "lineDutyLimiter": {"pin": "UVLO", "points": [{"voltage": 1.3}, {"voltage": 2.92}]}})),
        (False, mkg(law={"controlScheme": "voltageModePWM", "ramp": {"kind": "rampPin", "pin": "RAMPX"}})),
        (False, mkg(law={"controlScheme": "voltageModePWM", "dutyCycleClamp": {"kind": "pinRatio", "pin": "DCL", "referencePin": "DCL"}})),
        (False, mkg(law={"controlScheme": "voltageModePWM", "dutyCycleClamp": {"kind": "pinRatio", "pin": "DCLX", "referencePin": "RT"}})),
        (False, mkg(law={"controlScheme": "voltageModePWM", "lineDutyLimiter": {"pin": "UVLO", "points": [{"voltage": 2.92}, {"voltage": 1.3}]}})),
        (False, mkg(law={"controlScheme": "voltageModePWM", "lineDutyLimiter": {"pin": "UVLOX", "points": [{"voltage": 1.3}, {"voltage": 2.92}]}})),
        (True,  mkg(law=cfl)),
    ]
    # Alf ruling 216: clamp count per channel and switches[].inputPin (a pin of the part, powerStage parts only)
    hpins = [{"pin": str(i + 1), "name": n, "function": f} for i, (n, f) in enumerate([
        ("SW", "switchNode"), ("SL", "ground"), ("DH", "vin"), ("INL", "logicInput"), ("INH", "logicInput")])]
    def mkh(switches, category="powerStage", channels=None):
        c = mk(hpins, {"integratedPowerStage": {"switches": switches}})
        c["manufacturerInfo"]["datasheetInfo"]["function"] = {"category": category, **({"channelCount": channels} if channels else {})}
        return c
    hm = {"role": "main", "drainPin": "SW", "sourcePin": "SL", "inputPin": "INL"}
    hc = {"role": "clamp", "drainPin": "DH", "sourcePin": "SW", "inputPin": "INH"}
    pin_cases += [
        (True,  mkh([hm, hc])),
        (False, mkh([hm, {**hc, "inputPin": "INX"}])),                                        # inputPin not listed
        (False, mkh([hm, hc], category="pwmController")),                                     # inputPin on a converter IC
        (True,  mkh([{k: v for k, v in s_.items() if k != "inputPin"} for s_ in (hm, hc)], category="pwmController")),
        (True,  mkh([{**hm, "converterChannel": 1}, {**hc, "converterChannel": 1},
                     {**hm, "converterChannel": 2}, {**hc, "converterChannel": 2}], channels=2)),
        (False, mkh([{**hm, "converterChannel": 1}, {**hc, "converterChannel": 1}, {**hc, "converterChannel": 1},
                     {**hm, "converterChannel": 2}], channels=2)),                             # two clamps on channel 1
    ]
    pin_cases += [(False, mkg(law={**cfl, blk: {**cfl[blk], k: "NOPE"}})) for blk, k in (
        ("cascodeDrive", "sourceDrivePin"), ("cascodeDrive", "gateBiasPin"), ("peakCurrent", "programmingPin"), ("feedback", "pin"), ("valley", "pin"))]
    # Alf ruling 218: configuration pins (config_problems)
    def vid_part(start):
        return {"manufacturerInfo": {"datasheetInfo": {
            "pins": [{"pin": "D1", "name": "VSEL"}, {"pin": "D2", "name": "EN"}],
            "digitalInterface": {"kind": "i2c", "vidDac": {"rangeMin": 0.6, "rangeMax": 1.39375, "powerUpVoltages": start}}}}}

    def sc_pin_case(fn):
        d = json.loads(json.dumps(sc)); fn(d["manufacturerInfo"]["datasheetInfo"]); return d
    def sset(j, **kw):
        return lambda d: d["electrical"]["configurationPins"][0]["settings"][j].update(kw)
    pin_cases += [
        (True,  sc),
        (False, sc_pin_case(lambda d: d["electrical"]["configurationPins"][0].update({"pin": "MODE"}))),       # not a pin
        (False, sc_pin_case(lambda d: d["electrical"].update({"modePin": {"pin": "MODE/S-CONF", "levels": [
            {"logicLevel": "low", "lightLoad": "autoLightLoad"}, {"logicLevel": "high", "lightLoad": "forcedPwm"}]}}))),  # also modePin
        (False, sc_pin_case(lambda d: d["electrical"].update({"configurationPins": d["electrical"]["configurationPins"] * 2}))),
        (False, sc_pin_case(sset(1, strap={"kind": "tiedLow"}))),                                             # two tiedLow
        (False, sc_pin_case(sset(3, strap={"kind": "resistorToGround", "resistance": {"nominal": 7.4e3}}))),  # 7.15k+4 % overlaps 7.4k-4 %
        (True,  sc_pin_case(sset(3, strap={"kind": "resistorToGround", "resistance": {"nominal": 7.8e3}}))),   # 7.436k < 7.488k: apart
        (False, sc_pin_case(sset(3, strap={"kind": "resistorToGround", "resistance": {"minimum": 9e3, "nominal": 8.87e3, "maximum": 8e3}}))),
        (False, sc_pin_case(lambda d: [d["electrical"]["configurationPins"][0].pop("resistanceTolerance"),
                                       sset(3, strap={"kind": "resistorToGround", "resistance": {"nominal": 7.15e3}})(d)])),  # exact duplicate
        (False, sc_pin_case(sset(0, onTimeLaw={**aee, "outputPin": "VOUT"}))),                                # law pin not a pin
    ]
    # Alf ruling 230 (Q6): the ramp's programming pin is a pin of the part, and a resistor-set ramp is never source internal.
    spins = pins + [{"pin": "5", "name": "RSLOPE", "function": "slopeCompensation"}, {"pin": "6", "name": "SLOPE", "function": "slopeCompensation"}]
    pin_cases += [
        (True,  mk(spins, {"slopeCompensation": {"source": "external", "ramp": crr}})),
        (True,  mk(spins, {"slopeCompensation": {"ramp": crr}})),
        (False, mk(spins, {"slopeCompensation": {"source": "internal", "ramp": crr}})),
        (False, mk(spins, {"slopeCompensation": {"source": "internal", "ramp": pr}})),
        (True,  mk(spins, {"slopeCompensation": {"source": "external", "ramp": pr}})),
        (True,  mk(spins, {"slopeCompensation": {"source": "internal", "ramp": {"kind": "perCycle", "amplitude": 0.45}}})),
        (False, mk(pins, {"slopeCompensation": {"source": "external", "ramp": crr}})),                 # RSLOPE not a pin
    ]
    # Alf ruling 235: the ramp's pin is a pin of the part and not the current-sense pin; the ramp is never source internal.
    def with_law(c, law_):
        c["manufacturerInfo"]["datasheetInfo"]["controlLaw"] = law_
        return c
    cs_pin = {"controlScheme": "peakCurrentMode", "currentSense": {"pin": "RAMP", "internalGain": 1.0}}
    rpins = spins + [{"pin": "7", "name": "RAMP", "function": "currentSense"}]
    pin_cases += [
        (True,  mk(spins, {"slopeCompensation": {"source": "external", "ramp": pcc}})),
        (True,  mk(spins, {"slopeCompensation": {"ramp": pcc}})),
        (False, mk(spins, {"slopeCompensation": {"source": "internal", "ramp": pcc}})),
        (False, mk(pins, {"slopeCompensation": {"source": "external", "ramp": pcc}})),                 # SLOPE not a pin
        (True,  with_law(mk(rpins, {"slopeCompensation": {"source": "external", "ramp": pcc}}), cs_pin)),
        (False, with_law(mk(rpins, {"slopeCompensation": {"source": "external", "ramp": {**pcc, "pin": "RAMP"}}}), cs_pin)),  # the CS pin
        (True,  with_law(mk(rpins, {"slopeCompensation": {"source": "internal", "ramp": {"kind": "perCycle", "amplitude": 0.45,
                                                                                         "pinCurrentAmplitude": 1e-4}}}), cs_pin)),  # control
    ]
    def combo_part(change=lambda d: None):
        return {"manufacturerInfo": {"datasheetInfo": on_combo(change)}}
    pin_cases += [
        (True,  combo_part()),
        (False, combo_part(lambda d: d["electrical"].update(softStartTime={"nominal": 5e-3}))),            # two homes for one fact
        (False, combo_part(lambda d: stage_of(d, "dcDc")["electrical"].update(uvlo=d["electrical"]["uvlo"]))),
        (False, combo_part(lambda d: d["function"].update(category="llcController"))),                     # neither stage's category
        (False, combo_part(lambda d: d["function"].update(intendedTopologies=["flybackConverter"]))),      # the PFC boost is missing
        (False, combo_part(lambda d: stage_of(d, "pfc")["electrical"]["gateDrive"]["outputLevels"][0]["output"].update(pin="OPWM"))),
        (False, combo_part(lambda d: stage_of(d, "pfc")["electrical"]["gateDrive"]["outputLevels"][0]["output"].update(pin="GDX"))),
    ]
    def el_part(el, protections=()):
        return {"manufacturerInfo": {"datasheetInfo": {"electrical": el, "protections": list(protections)}}}
    pin_cases += [
        (True,  el_part({"uvlo": [off_0101]})), (False, el_part({"uvlo": [{**off_0101, "switchingStopThreshold": {"nominal": 4.0}}]})),
        (True,  vid_part(start_0102)), (True, vid_part([{"voltage": 1.15}])),
        (False, vid_part([start_0102[0], {**start_0102[1], "selectLevel": "low"}])),                 # one level twice
        (False, vid_part([start_0102[0], {"voltage": 1.2}])),
        (False, vid_part([start_0102[0], {**start_0102[1], "selectPin": "EN"}])),                    # two pins
        (False, vid_part([{**start_0102[0], "selectPin": "VSET"}])),                                 # no such pin
        (False, vid_part([{"voltage": 1.6}])),                                                       # outside the DAC range
        (True,  el_part({"currentMode": {"maxThresholdPoints": [slow_0101, fast_0101]}})),
        (False, el_part({"currentMode": {"maxThresholdPoints": [slow_0101, slow_0101]}})),
        (True,  el_part({"gateDrive": {"sinkCurrentPoints": sink_0101}})),
        (False, el_part({"gateDrive": {"sinkCurrentPoints": [sink_0101[0], sink_0101[0]]}})),
        (True,  combo_part(lambda d: (d["electrical"].update(enable={"pin": "RT", "startThreshold": {"nominal": 1.9}}),
                                      stage_of(d, "dcDc")["electrical"].update(enable={"pin": "INV", "startThreshold": {"nominal": 6.75}})))),
        (True,  el_part({"linearRegulator": two_0101()}, [{"kind": "ocp"}])),
        (False, el_part({"linearRegulator": two_0101()}, [{"kind": "ocp", "threshold": 0.85}])),
    ]
    for ok, c in pin_cases:
        got = not pin_problems(c)
        if got != ok:
            errors += 1
            print(f"\nPIN CASE FAIL: expected {'pass' if ok else 'refusal'}: {json.dumps(c)}")
    print(f"  pin cases: {len(pin_cases)} run")

    # identification blocks extend the PEAS bases: what a base has is accepted, each extension stays sealed,
    # each fact keeps one home
    aec = {"standard": "Q100", "grade": 1}
    id_cases = [
        (True, "part", {"aecQualification": aec}),
        (False, "part", {"aecQualification": {"grade": 1}}),
        (False, "part", {"unknownKey": 1}),
        (True, "thermal", {"storageTemperature": {"minimum": -65, "maximum": 150}, "maximumJunctionTemperature": 150}),
        (False, "thermal", {"junctionTemperatureMax": 150}),
        (False, "thermal", {"unknownKey": 1}),
        (True, "mechanical", {"length": {"nominal": 0.005}, "packageType": "SOIC-8", "assemblyType": "smt"}),
        (False, "mechanical", {"shapeType": "SOIC-8"}),
        (False, "mechanical", {"pinout": [{"pin": "1", "function": "output"}]}),
        (False, "mechanical", {"unknownKey": 1}),
        (True, None, {"family": "UCC21520"}),
        (False, None, {"provenance": [{"source": "manufacturerDatasheet"}]}),
        (False, None, {"spiceModel": {}}),
        (False, None, {"unknownKey": 1}),
    ]
    for ok, block, patch in id_cases:
        doc = json.load(open(os.path.join(HERE, "examples", "ucc21520-isolated-gate-driver.json")))
        node = doc["controller"]["manufacturerInfo"]
        if block:
            node = node["datasheetInfo"].setdefault(block, {})
        node.update(patch)
        if (not any(True for _ in validator.iter_errors(doc))) != ok:
            errors += 1
            print(f"\nIDENTIFICATION CASE FAIL: expected {'pass' if ok else 'refusal'}: {block} {patch}")
    print(f"  identification cases: {len(id_cases)} run")

    print("\n" + ("PASS" if errors == 0 else f"FAIL ({errors} errors)"))
    sys.exit(1 if errors else 0)


if __name__ == "__main__":
    main()
