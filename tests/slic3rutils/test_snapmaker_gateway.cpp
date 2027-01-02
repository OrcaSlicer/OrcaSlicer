#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Utils/SnapmakerGateway.hpp"

#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>

#include <cstddef>
#include <cstdio>
#include <iterator>
#include <optional>
#include <string>

using namespace Slic3r;

namespace {

namespace fs = boost::filesystem;

// "program" with the text "hello" in it, as a tar archive.
std::string make_archive()
{
    std::string header(512, '\0');
    const auto  put = [&header](std::size_t at, const std::string& text) { header.replace(at, text.size(), text); };
    put(0, "program");
    put(100, "0000755");
    put(108, "0000000");
    put(116, "0000000");
    put(124, "00000000005");
    put(136, "00000000000");
    put(148, "        ");
    put(156, "0");
    put(257, "ustar");
    put(263, "00");
    unsigned sum = 0;
    for (const char c : header)
        sum += static_cast<unsigned char>(c);
    char text[8];
    std::snprintf(text, sizeof(text), "%06o", sum);
    header.replace(148, 7, std::string(text, 7));
    std::string archive = header + "hello";
    archive.resize(512 * 4, '\0');
    return archive;
}

struct TemporaryDirectory
{
    fs::path path{fs::temp_directory_path() / fs::unique_path()};
    TemporaryDirectory() { fs::create_directories(path); }
    ~TemporaryDirectory()
    {
        boost::system::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

} // namespace

TEST_CASE("Snapmaker gateway reads the port the program prints", "[SnapmakerGateway]")
{
    CHECK(SnapmakerGateway::parse_port("PORT:30996\r\n\r\n") == 30996);
    CHECK(SnapmakerGateway::parse_port("starting\r\nPORT:80\r\n\r\n") == 80);
    CHECK(SnapmakerGateway::parse_port("") == std::nullopt);
    CHECK(SnapmakerGateway::parse_port("REPORT:30996\r\n\r\n") == std::nullopt);
    CHECK(SnapmakerGateway::parse_port("PORT:0\r\n\r\n") == std::nullopt);
    CHECK(SnapmakerGateway::parse_port("PORT:70000\r\n\r\n") == std::nullopt);
    CHECK(SnapmakerGateway::parse_port("PORT:\r\n\r\n") == std::nullopt);
}

TEST_CASE("Snapmaker gateway takes the device page from the health answer", "[SnapmakerGateway]")
{
    CHECK(SnapmakerGateway::parse_device_page(
              R"({"status":"ok","server_url":{"device_control":"/web/flutter_web/device_control?locale=en-US"}})", 30996) ==
          "http://127.0.0.1:30996/web/flutter_web/device_control?locale=en-US");
    CHECK(SnapmakerGateway::parse_device_page(R"({"status":"starting","server_url":{"device_control":"/page"}})", 1).empty());
    CHECK(SnapmakerGateway::parse_device_page(R"({"status":"ok","server_url":{"device_control":"http://example.com/"}})", 1).empty());
    CHECK(SnapmakerGateway::parse_device_page(R"({"status":"ok","server_url":{}})", 1).empty());
    CHECK(SnapmakerGateway::parse_device_page(R"({"status":"ok"})", 1).empty());
    CHECK(SnapmakerGateway::parse_device_page("[]", 1).empty());
    CHECK(SnapmakerGateway::parse_device_page("", 1).empty());
}

TEST_CASE("Snapmaker gateway names the language of the pages", "[SnapmakerGateway]")
{
    CHECK(SnapmakerGateway::locale("en_US", "US") == "en-US");
    CHECK(SnapmakerGateway::locale("de_DE", "ENU") == "de-US");
    CHECK(SnapmakerGateway::locale("zh_CN", "CN") == "zh-CN");
    CHECK(SnapmakerGateway::locale("zh_TW", "US") == "zh-Hant-US");
    CHECK(SnapmakerGateway::locale("eu_ES", "US") == "en-US");
    CHECK(SnapmakerGateway::locale("", "US") == "en-US");
}

TEST_CASE("Snapmaker gateway serves only the printers whose profile names it", "[SnapmakerGateway]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("printer_agent", new ConfigOptionString(""));
    CHECK_FALSE(SnapmakerGateway::serves(config));
    config.set_key_value("printer_agent", new ConfigOptionString("bbl"));
    CHECK_FALSE(SnapmakerGateway::serves(config));
    config.set_key_value("printer_agent", new ConfigOptionString("snapmaker"));
    CHECK(SnapmakerGateway::serves(config) == (SnapmakerGateway::release() != nullptr));
}

TEST_CASE("Snapmaker gateway unpacks only an archive with the right checksum", "[SnapmakerGateway]")
{
    const TemporaryDirectory  directory;
    const fs::path            target  = directory.path / "data" / "1.0";
    const std::string         archive = make_archive();
    SnapmakerGateway::Release release{"", "1a65bd9ab5ec161c88f2a7289ad5d0180dd908a8e8da61e5ead16a94b4c1e489", "program"};

    SECTION("the right one")
    {
        CHECK(SnapmakerGateway::unpack(archive, release, target) == "");
        CHECK(fs::file_size(target / "program") == 5);
        CHECK(std::distance(fs::directory_iterator(target), fs::directory_iterator()) == 1);
    }
    SECTION("a changed one")
    {
        CHECK_FALSE(SnapmakerGateway::unpack(archive + "x", release, target).empty());
        CHECK_FALSE(fs::exists(target));
    }
    SECTION("one without the program")
    {
        release.program = "another";
        CHECK_FALSE(SnapmakerGateway::unpack(archive, release, target).empty());
        CHECK_FALSE(fs::exists(target));
        CHECK(fs::is_empty(target.parent_path()));
    }
}
