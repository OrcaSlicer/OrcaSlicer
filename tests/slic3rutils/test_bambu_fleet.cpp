#include "slic3r/Utils/BambuFleet.hpp"
#include <catch2/catch_test_macros.hpp>
#include <string>

using namespace Slic3r;

namespace {
struct Account {
    std::string user = "owner", next_user = "owner";
    std::string body = R"({"devices":[{"dev_id":"SERIAL1","dev_name":"Studio","dev_online":false,"dev_access_code":"private"},{"dev_id":"SERIAL1","dev_name":"Studio"},{"dev_id":"bad/id"},null]})";
    unsigned int http = 200;
    int fetches = 0;
    bool is_user_login() const { return !user.empty(); }
    std::string get_user_id() const { return user; }
    int get_user_print_info(unsigned int* status, std::string* result) {
        ++fetches;
        *status = http;
        *result = body;
        user = next_user;
        return 0;
    }
};
}

TEST_CASE("Load Bambu account printers and pair by PIN", "[BambuFleet]")
{
    Account cloud;
    int binds = 0, bind_result = 0;
    std::string bound;
    auto bind = [&](const std::string& pin) { ++binds; bound = pin; return bind_result; };
    SECTION("a list does not pair or copy LAN credentials") {
        const auto result = load_bambu_fleet(cloud, "owner", "", bind);
        REQUIRE(result.printers);
        REQUIRE(result.printers->size() == 1);
        const auto& row = result.printers->at("SERIAL1");
        CHECK(row.printer.name == "Studio");
        CHECK(row.printer.address.empty());
        CHECK_FALSE(row.printer.local_control);
        CHECK_FALSE(result.paired);
        CHECK(binds == 0);
    }
    SECTION("pair once then refresh the account list") {
        const auto result = load_bambu_fleet(cloud, "owner", "a12B34", bind);
        CHECK(result.paired);
        REQUIRE(result.printers);
        CHECK(bound == "a12B34");
        CHECK(binds == 1);
        CHECK(cloud.fetches == 1);
    }
    SECTION("a rejected PIN never fetches or saves a printer") {
        bind_result = -1;
        CHECK_FALSE(load_bambu_fleet(cloud, "owner", "a12B34", bind).paired);
        CHECK(cloud.fetches == 0);
    }
    SECTION("a different account or a LAN access code cannot start pairing") {
        CHECK_FALSE(load_bambu_fleet(cloud, "other", "123456", bind).paired);
        CHECK_FALSE(load_bambu_fleet(cloud, "owner", "12345678", bind).paired);
        CHECK_FALSE(load_bambu_fleet(cloud, "owner", "12 456", bind).paired);
        CHECK(binds == 0);
        CHECK(cloud.fetches == 0);
    }
    SECTION("pairing success survives a list failure without another binding request") {
        cloud.http = 503;
        const auto result = load_bambu_fleet(cloud, "owner", "123456", bind);
        CHECK(result.paired);
        CHECK_FALSE(result.printers);
        CHECK(binds == 1);
    }
    SECTION("ignore the result when the user signs out during fetch") {
        cloud.next_user.clear();
        CHECK_FALSE(load_bambu_fleet(cloud, "owner", "", bind).printers);
    }
    SECTION("an empty account and a bad response are distinguishable") {
        CHECK_FALSE(bambu_account_printers("{}"));
        CHECK_FALSE(bambu_account_printers("invalid"));
        REQUIRE(bambu_account_printers(R"({"devices":[]})"));
        CHECK(bambu_account_printers(R"({"devices":[]})")->empty());
    }
}
