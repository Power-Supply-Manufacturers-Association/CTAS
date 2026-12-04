# Proposal: a synchronous-rectifier law states its turn-on threshold and minimum on-time

Status: DRAFT for Alf (2026-12-04). No schema has been edited.
Context: ABT #2730 follow-up. Kirchhoff's CLLC/CLLLC builders model their SR controller on TI UCC24612
(SLUSCM5A Rev. A, Feb 2018). Kirchhoff commit 1844a38 (branch `stimulus`, local) maps only the part's
turn-off threshold; Alf accepted that partial law on 2026-12-04 and asked for this proposal for the rest.

## The gap

A real VDS-sensing SR controller has two different comparator levels and two timers. UCC24612 prints
them as follows (all voltages are VD with respect to VS):

| Datasheet item (SLUSCM5A)                          | Symbol      | Min    | Typ    | Max    | Page |
|----------------------------------------------------|-------------|--------|--------|--------|------|
| VG turn-on threshold, VD falling, TJ 25 C          | VTHVGON     | -300   | -240   | -175 mV| 6    |
| VG turn-off threshold, VD rising, TJ 25 C          | VTHVGOFF    | -20    | -9     | -2 mV  | 6    |
| VG turn-off threshold, VD rising, -40..125 C       | VTHVGOFF    | -30    | -9     | -2 mV  | 6    |
| VG re-arming threshold, VD rising                  | VTHARM      | 0.4    | 0.5    | 0.6 V  | 6    |
| Minimum SR conduction time, UCC24612-1             | tON(min)    | 245    | 375    | 475 ns | 7    |
| Minimum SR conduction time, UCC24612-2             | tON(min)    | 350    | 540    | 670 ns | 7    |
| Absolute minimum SR off-time, -1 / -2              | tOFF_ABSMIN | 200/160| 400/360| 595/545 ns | 7 |
| Maximum SR off-blanking time                       | tOFF_MAX    | 2.65   | 3.68   | 4.65 us| 7    |
| Gate turn-on propagation delay, -1 / -2            | tdVGON      | 40/120 | 80/170 | 120/225 ns | 7 |
| Gate turn-off propagation delay                    | tdVGOFF     |        | 16     | 35 ns  | 7    |

The law this describes: the SR turns ON when its body diode pulls VD below VTHVGON (-240 mV), stays on
for at least tON(min) whatever VD does (so turn-on ringing cannot turn it off), turns OFF when VD rises
through VTHVGOFF (-9 mV, i.e. before the current reverses), and may not turn on again until VD has
risen above VTHARM (re-arm) and tOFF_ABSMIN has passed.

CTAS today can carry only part of it:

1. `behavioral` `controlScheme: synchronousRectifier` has ONE `threshold` and a symmetric `hysteresis`
   (half-width). The two printed levels are not a threshold plus a symmetric band: -240 mV and -9 mV are
   not symmetric about any level a designer would state, and there is no timer at all. Kirchhoff
   1844a38 therefore sets `threshold` to the turn-off level and `hysteresis` 0, and does not model the
   turn-on level or tON(min).
2. `electrical.syncRectifier` (the part side) has `turnOnThreshold` (dimensionWithTolerance) and
   `turnOffThreshold` (a bare number), but no minimum on-time, minimum off-time, re-arm level or
   propagation delays, so a catalogue SR controller cannot state the timing that defines its law.

## Change (CTAS only, if approved)

A. `electrical.syncRectifier` (part form), new optional fields, all SI:
   - `minimumOnTime`: dimensionWithTolerance, s. tON(min). UCC24612-1: 245 / 375 / 475 ns.
   - `minimumOffTime`: dimensionWithTolerance, s. tOFF_ABSMIN. UCC24612-1: 200 / 400 / 595 ns.
   - `maximumOffBlankingTime`: dimensionWithTolerance, s. tOFF_MAX. 2.65 / 3.68 / 4.65 us.
   - `rearmThreshold`: dimensionWithTolerance, V. VTHARM 0.4 / 0.5 / 0.6 V.
   - `turnOnDelay` / `turnOffDelay`: dimensionWithTolerance, s. tdVGON / tdVGOFF.
   - `turnOffThreshold` becomes a dimensionWithTolerance like `turnOnThreshold` (today a bare number,
     so the printed -20 / -9 / -2 mV cannot be stored). A type change of an existing field; no stored
     record uses it (see Data).

B. `behavioral` `synchronousRectifier` (part-less ideal law), new optional fields:
   - `turnOnThreshold`, `turnOffThreshold` (V, on the sensed signal): the two comparator levels. When
     both are present, `threshold` and `hysteresis` must be absent (a `not`/`oneOf` on the branch), so a
     document states one form or the other, never both.
   - `minimumOnTime` (s): once on, the gate stays on for at least this long.
   - `minimumOffTime` (s): once off, the gate stays off for at least this long.
   Existing documents (`threshold` + `hysteresis`) stay valid and mean what they mean today.

C. Part form: when a catalogue part's `electrical.syncRectifier` states these values, its `behavioral`
   block may not repeat them (same rule as `gate-drive-relative-to-a-pin.md`); the lowering reads them
   from `electrical`.

No PEAS change; no other family affected.

## Lowering (ctas_to_cias / Kirchhoff), for information

The two levels lower to two comparators (AAS) feeding a set/reset latch (TDAS), the minimum on-time to a
one-shot (TDAS timer) that masks the reset input for `minimumOnTime` after each set, and the minimum
off-time to a one-shot masking the set input. For `sensing: current` (the CLLC/CLLLC in-line sense
resistor) each level on VDS maps onto the sense signal through the device state it is measured in
(corrected 2026-12-05, Alf's decision after Session 13; the first draft mapped both through R_DS(on)):

- the turn-off level is crossed while the SR is ON, so it maps through the SR switch's own R_DS(on):
  i_off = -V_DS,off / R_DS(on), level_sense = -i_off * Rsense (UCC24612-2: -9 mV / 10 mOhm = 0.9 A),
  as 1844a38 does;
- the turn-on level is crossed while the SR is OFF and its body diode conducts, so it maps through the
  body-diode model the deck simulates (SAS's ideal diode, V_f(i) = Vf_ref + Vt ln(i / I_ref)):
  i_on = I_ref exp((-V_DS,on - Vf_ref) / Vt), level_sense = -i_on * Rsense (UCC24612-2: -240 mV gives
  about 1e-10 A). Mapped through R_DS(on) instead, -240 mV would read as 24 A and the SR would never
  turn on at light load.
- re-arm: the lowering re-arms when the turn-on comparator releases (the current falls back below i_on),
  standing for VDS rising above `rearmThreshold`; through the body-diode model the two differ by about
  1e-10 A, far below what the solver resolves (Alf accepted this proxy, 2026-12-05).

On a current-sense signal the turn-on level therefore lies ABOVE the turn-off level, so the lowering
checks no ordering between them. A required value that is absent throws a typed error; nothing is
defaulted.

What it would change in the decks: the turn-on threshold delays each turn-on until the body diode
conducts (the body diode carries the first few tens of ns), and tON(min) blocks a turn-off in the first
375 ns, which is what stops a comparator re-triggering on ringing. Both change every CLLC/CLLLC result,
so the resonant grid bounds would be re-measured after the emitter change.

## Data, if approved

`TAS/data/controllers.ndjson` (checked 2026-12-04): no record carries an `electrical.syncRectifier` block
(0 records with `turnOffThreshold`; the 39 lines matching "syncRectifier" are the
`syncRectifierController` category). So the `turnOffThreshold` type change migrates nothing. The
catalogue has UCC24612, UCC24612-2 and UCC24610 without that block; UCC24612 and UCC24612-2 would be
filled from SLUSCM5A pp. 6-7 in one data commit after the schema lands.

## Questions for Alf

1. Make `turnOffThreshold` a dimensionWithTolerance (type change; no stored record uses it today), or
   add a new field and leave the old one?
2. Re-arm (VTHARM) and the propagation delays: include now, or only `minimumOnTime`, `minimumOffTime`
   and the two thresholds (the parts the CLLC/CLLLC decks need)?

## Alf's answers (2026-12-05)
1. `turnOffThreshold` changes type to dimensionWithTolerance (no stored record uses it).
2. Include everything UCC24612 prints: minimumOnTime, minimumOffTime, maximumOffBlankingTime, rearmThreshold,
   turnOnDelay and turnOffDelay, plus the two behavioural thresholds.

## Decision (Alf, 2026-12-05)
Approved with every recommended option.
