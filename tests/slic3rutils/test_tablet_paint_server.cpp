#include <catch2/catch_test_macros.hpp>
#include "slic3r/Utils/TabletPaintServer.hpp"
#include "slic3r/Utils/TabletPaintQr.hpp"
#include <string>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <thread>

using namespace Slic3r;
TEST_CASE("Tablet sessions serve only paired same-origin requests", "[TabletPaintSession]")
{
    TabletPaintSession session("secret", "192.168.1.2:1234", "scene", {{"index.html", "editor"}, {"theme.css", "theme"}, {"paintmesh-tools.js", "tools"}});
    const std::string host = "192.168.1.2:1234", origin = "http://" + host;
    REQUIRE(session.request("GET", "/secret/", host, "", "", "").body == "editor");
    REQUIRE(session.request("GET", "/secret/theme.css", host, "", "", "").type == "text/css");
    REQUIRE(session.request("GET", "/secret/paintmesh-tools.js", host, "", "", "").type == "text/javascript");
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

TEST_CASE("Tablet sessions serve bundled fonts and dynamic PaintMesh chunks", "[TabletPaintSession]")
{
    const std::string font("\0font\xff", 6);
    TabletPaintSession session("secret", "192.168.1.2:1234", "scene", {
        {"compiled/editor.css", "css"}, {"compiled/bake-hash.js", "module"},
        {"compiled/porca.woff2", font}, {"compiled/pig.svg", "svg"}});
    auto get = [&](const std::string& name) { return session.request("GET", "/secret/" + name, "192.168.1.2:1234", "", "", ""); };
    REQUIRE(get("compiled/editor.css").type == "text/css");
    REQUIRE(get("compiled/bake-hash.js").type == "text/javascript");
    REQUIRE(get("compiled/porca.woff2").type == "font/woff2");
    REQUIRE(get("compiled/porca.woff2").body == font);
    REQUIRE(get("compiled/pig.svg").type == "image/svg+xml");
    REQUIRE(get("compiled/not-bundled.js").status == 404);
}

TEST_CASE("Tablet editor manifest loads only its bundled files", "[TabletPaintSession]")
{
    namespace fs = std::filesystem;
    const auto source = fs::path(__FILE__).parent_path().parent_path().parent_path() / "resources" / "web" / "tablet-paint";
    const auto assets = load_tablet_paint_assets(source.u8string());
    REQUIRE(assets.count("index.html") == 1);
    REQUIRE(assets.count("compiled/editor.js") == 1);
    REQUIRE(assets.count("compiled/editor.css") == 1);
    REQUIRE(assets.count("porca-session.js") == 0);
    REQUIRE(assets.count("vendor/paintmesh/App.vue") == 0);

    struct Fixture {
        fs::path root = fs::temp_directory_path() / ("porca-tablet-assets-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Fixture() { fs::create_directories(root / "compiled"); }
        ~Fixture() { std::error_code ignored; fs::remove_all(root, ignored); }
    } fixture;
    auto manifest = [&](const char* text) { std::ofstream(fixture.root / "assets.json") << text; };
    manifest("[\"../private\"]");
    REQUIRE_THROWS(load_tablet_paint_assets(fixture.root.u8string()));
    manifest("[\"compiled/../private.js\"]");
    REQUIRE_THROWS(load_tablet_paint_assets(fixture.root.u8string()));
    manifest("{}");
    REQUIRE_THROWS(load_tablet_paint_assets(fixture.root.u8string()));
    manifest("[\"compiled/editor.js\"]");
    REQUIRE_THROWS(load_tablet_paint_assets(fixture.root.u8string()));
}

TEST_CASE("Concurrent identical Apply retries enqueue one native transaction", "[TabletPaintSession]")
{
    TabletPaintSession session("secret", "192.168.1.2:1234", "scene", {});
    auto send = [&] { session.request("POST", "/secret/apply", "192.168.1.2:1234", "http://192.168.1.2:1234", "application/json", "painting"); };
    std::thread first(send), second(send);
    first.join(); second.join();
    REQUIRE(session.take_pending() == "painting");
    REQUIRE(session.take_pending().empty());
    session.finish(true, "Applied");
    REQUIRE(session.request("GET", "/secret/status", "192.168.1.2:1234", "", "", "").body.find("applied") != std::string::npos);
}
