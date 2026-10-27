#include <catch2/catch_test_macros.hpp>
#include "slic3r/Utils/TabletPaintServer.hpp"
#include "slic3r/Utils/TabletPaintQr.hpp"
#include <string>

using namespace Slic3r;
TEST_CASE("Tablet sessions serve only paired same-origin requests", "[TabletPaintSession]")
{
    TabletPaintSession session("secret", "192.168.1.2:1234", "scene", {{"index.html", "editor"}});
    const std::string host = "192.168.1.2:1234", origin = "http://" + host;
    REQUIRE(session.request("GET", "/secret/", host, "", "", "").body == "editor");
    REQUIRE(session.request("GET", "/wrong/scene", host, "", "", "").status == 404);
    REQUIRE(session.request("GET", "/secret/scene", "attacker.example", "", "", "").status == 404);
    REQUIRE(session.request("GET", "/secret/scene", host, "http://attacker.example", "", "").status == 403);
    REQUIRE(session.request("GET", "/secret/../../private", host, "", "", "").status == 404);
    REQUIRE(session.request("POST", "/secret/apply", host, "", "application/json", "draft").status == 403);
    REQUIRE(session.request("POST", "/secret/apply", host, origin, "text/plain", "draft").status == 403);
    REQUIRE(session.take_pending().empty());
    REQUIRE_FALSE(session.connected());
    REQUIRE(session.request("GET", "/secret/scene", host, "", "", "").body == "scene");
    REQUIRE(session.connected());
}
TEST_CASE("Retried tablet saves cannot replace or reapply a transaction", "[TabletPaintSession]")
{
    TabletPaintSession session("secret", "192.168.1.2:1234", "scene", {});
    auto apply = [&](const std::string& body) { return session.request("POST", "/secret/apply", "192.168.1.2:1234", "http://192.168.1.2:1234", "application/json", body); };
    REQUIRE(apply("first").status == 202);
    REQUIRE(apply("second").status == 409);
    REQUIRE(session.take_pending() == "first");
    REQUIRE(session.take_pending().empty());
    session.finish(true, "Applied");
    REQUIRE(apply("first").body.find("applied") != std::string::npos);
    REQUIRE(session.take_pending().empty());
    session.finish(false, "Too late");
    REQUIRE(apply("first").body.find("applied") != std::string::npos);
}
TEST_CASE("Rejected tablet saves stay rejected and keep the desktop unchanged", "[TabletPaintSession]")
{
    TabletPaintSession session("secret", "host", "scene", {});
    session.request("POST", "/secret/apply", "host", "http://host", "application/json", "draft");
    REQUIRE(session.take_pending() == "draft");
    session.finish(false, "Model changed");
    REQUIRE(session.request("POST", "/secret/apply", "host", "http://host", "application/json", "draft").body.find("rejected") != std::string::npos);
    REQUIRE(session.take_pending().empty());
}
TEST_CASE("Pairing QR codes reserve their finder and timing patterns", "[TabletPaintSession]")
{
    auto qr = tablet_paint_qr("http://192.168.1.2:1234/0123456789abcdef0123456789abcdef/");
    REQUIRE(qr[3][3]); REQUIRE_FALSE(qr[3][1]); REQUIRE_FALSE(qr[7][7]);
    REQUIRE(qr[30][30]); REQUIRE_FALSE(qr[30][29]); REQUIRE(qr[6][8]);
    REQUIRE_THROWS(tablet_paint_qr(std::string(107, 'x')));
}
