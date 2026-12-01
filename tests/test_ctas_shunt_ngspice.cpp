// ABT #2705: the TL431-class shunt leaf simulated IN-PROCESS through Kirchhoff's libngspice runner
// (Kirchhoff::run_ngspice_in_process, compiled into this binary from the Kirchhoff checkout named
// by CTAS_NGSPICE_RUNNER_DIR). Never the system `ngspice` binary.
//
// The leaf comes from the real TL431 catalogue record (tests/fixtures/tl431.json: V_ref 2.495 V,
// Z_ka 0.2 ohm, adjustableRange maximum 36 V only, so the compliance floor is 0 V).
//
// Order matters inside the one TEST_CASE below: libngspice keeps `.options` across in-process runs
// (a separate Kirchhoff fix), so the cshunt deck runs LAST and cannot leak into the others.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <nlohmann/json.hpp>
#include "CtasConverter.hpp"
#include "CiasCircuitConverter.hpp"
#include "NgspiceRunner.hpp"

#include <fstream>
#include <optional>
#include <string>

using json = nlohmann::json;
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;

namespace {
json fixture(const std::string& file) {
    std::ifstream f(std::string(CTAS_TEST_FIXTURES) + "/" + file);
    REQUIRE(f.good());
    return json::parse(f);
}

std::string tl431_subckt() {
    const json leaf = CTAS::ctas_to_cias(fixture("tl431.json"),
                                         PEAS::Fidelity(PEAS::Fidelity::Origin::DATASHEET), "U4");
    const auto circuit = CIAS::CiasCircuit::from_json(leaf);
    for (const auto& p : CIAS::validate_cias_structure(circuit)) FAIL("CIAS structural problem: " + p);
    return CIAS::CiasCircuitConverter(CIAS::CircuitSimulator::Ngspice).to_subckt(circuit);
}

// DC circuits run as a short transient; the value is the average over the last 10 us of 100 us.
double settled(const std::string& body, const std::string& node, const std::string& options = "") {
    const std::string deck = "* CTAS shunt leaf check\n" + tl431_subckt() + body + options +
                             ".tran 1e-07 0.0001\n.end\n";
    const auto r = Kirchhoff::run_ngspice_in_process(deck, 120.0);
    if (!r.success) FAIL("in-process ngspice failed: " + r.error + "\n" + deck);
    const std::optional<double> v = r.average("v(" + node + ")", 9e-05, 1e-04);
    if (!v) FAIL("no samples for v(" + node + ")\n" + deck);
    return *v;
}
}  // namespace

TEST_CASE("TL431 leaf in-process: regulates in its valid region; a 1 kohm cathode stays at or above "
          "the compliance floor, independent of cshunt",
          "[ctas][abt2705][shunt][ngspice]") {
    REQUIRE(Kirchhoff::ngspice_in_process_available());

    // Valid region 1: cathode tied to ref, 12 V through 1 kohm.
    // V_k = (2.495 + 0.2*12/1000) / (1 + 0.2/1000) = 2.49690 V.
    const double vTied = settled("V1 vin 0 DC 12\nR1 vin k 1000\nXU4 k 0 k U4\n", "k");
    CHECK_THAT(vTied, WithinAbs(2.4969, 1e-4));

    // Valid region 2: 10 k / 10 k divider from the cathode to ref, 12 V through 1 kohm.
    const double vDiv = settled("V1 vin 0 DC 12\nR1 vin k 1000\nRt k ref 10000\nRb ref 0 10000\n"
                                "XU4 k 0 ref U4\n", "k");
    CHECK_THAT(vDiv, WithinAbs(4.9927, 1e-4));

    // Compliance: the divider senses node vs (fed from 12 V through 1 kohm, 25 kohm load) while the
    // cathode hangs off vs through its own 1 kohm resistor. Regulating vs at 4.99 V would need the
    // cathode at about -1.5 V (what the law without compliance produced). With the floor at 0 V the
    // shunt sinks only I_k = V_k / Z_ka: V_k = vs / 5001 and 12 - vs = vs - V_k + vs*(1000/20000 +
    // 1000/25000), so vs = 12 / (2.09 - 1/5001) = 5.74219 V, V_k = 1.14821 mV (regulation lost,
    // V(ref) = vs/2 above V_ref: the loop is saturated against the cathode floor).
    const std::string body = "V1 vin 0 DC 12\nR2 vin vs 1000\nRload vs 0 25000\nRk vs k 1000\n"
                             "Rt vs ref 10000\nRb ref 0 10000\nXU4 k 0 ref U4\n";
    const double vsExpected = 12.0 / (2.09 - 1.0 / 5001.0);
    const double vkPlain = settled(body, "k");
    const double vsPlain = settled(body, "vs");
    CHECK(vkPlain >= 0.0);
    CHECK_THAT(vkPlain, WithinRel(vsExpected / 5001.0, 1e-3));
    CHECK_THAT(vsPlain, WithinRel(vsExpected, 1e-4));

    // cshunt runs last (see the file header).
    const std::string cshunt = ".options cshunt=1e-12\n";
    const double vkC = settled(body, "k", cshunt);
    const double vsC = settled(body, "vs", cshunt);
    CHECK(vkC >= 0.0);
    CHECK_THAT(vkC, WithinRel(vkPlain, 1e-4));
    CHECK_THAT(vsC, WithinRel(vsPlain, 1e-6));
}
