// The Assistant's chat as a project keeps it, and as it is read back from a file someone else may have written.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include "slic3r/GUI/CAD/LlmChat.hpp"
#include "slic3r/GUI/CAD/LlmRender.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>

using namespace Slic3r::GUI;
using nlohmann::json;
using Kind = LlmLineKind;

namespace {

std::string wrap(const std::string& entries) { return "{\"version\":1,\"lines\":[" + entries + "]}"; }

} // namespace

TEST_CASE("Assistant chat: what is saved comes back", "[Assistant][CadChat]")
{
    LlmChat chat;
    chat.save  = true;
    chat.lines = {{"make a cube", Kind::User}, {"Done.\n", Kind::Reply}, {"  Add box\n", Kind::Tool}, {"  Describe\n", Kind::Tool, true}};
    const LlmChat back = llm_chat_from_json(llm_chat_to_json(chat));
    CHECK(back.save);
    REQUIRE(back.lines.size() == chat.lines.size());
    for (size_t i = 0; i < chat.lines.size(); ++i) {
        CHECK(back.lines[i].text == chat.lines[i].text);
        CHECK(back.lines[i].kind == chat.lines[i].kind);
        CHECK(back.lines[i].dim == chat.lines[i].dim);
        CHECK_FALSE(back.lines[i].transient);
    }
}

// What a new project has: saving off, nothing stored.
TEST_CASE("Assistant chat: saving is off until it is turned on, and the choice is kept", "[Assistant][CadChat]")
{
    CHECK_FALSE(LlmChat{}.save);
    CHECK_FALSE(llm_chat_from_json("").save);
    LlmChat chat;
    chat.lines = {{"private words", Kind::User}};
    CHECK(llm_chat_to_json(chat).empty());

    chat.save = true;
    chat.lines.clear();   // turned on before a word was said
    const LlmChat back = llm_chat_from_json(llm_chat_to_json(chat));
    CHECK(back.save);
    CHECK(back.lines.empty());
}

TEST_CASE("Assistant chat: errors, raw calls and notes are not saved", "[Assistant][CadChat]")
{
    LlmChat chat;
    chat.save  = true;
    chat.lines = {{"/home/someone/bin/agent: not found", Kind::Error}, {"feature_add {...}", Kind::Tool, true, true}};
    CHECK(json::parse(llm_chat_to_json(chat))["lines"].empty());
    chat.lines.push_back({"hi", Kind::User});
    CHECK(json::parse(llm_chat_to_json(chat))["lines"].size() == 1);
}

TEST_CASE("Assistant chat: a malformed chat reads as none", "[Assistant][CadChat]")
{
    for (const std::string bad : {"nonsense", "[1,2]", "42", "null", "{}", "{\"version\":0,\"lines\":[{\"kind\":\"user\",\"text\":\"a\"}]}",
                                  "{\"version\":\"1\",\"lines\":[{\"kind\":\"user\",\"text\":\"a\"}]}", "{\"version\":1,\"lines\":{}}",
                                  "{\"version\":1,\"lines\":[", "{\"version\":1,\"lines\":[{\"kind\":\"user\",\"text\":\"\xff\xfe\"}]}"}) {
        INFO(bad);
        const LlmChat chat = llm_chat_from_json(bad);
        CHECK_FALSE(chat.save);
        CHECK(chat.lines.empty());
    }
    CHECK(llm_chat_from_json(std::string(2000000, '[')).lines.empty());
    CHECK(llm_chat_from_json(wrap(std::string(1000000, '[') + std::string(1000000, ']'))).lines.empty());
}

// The pane leaves such an entry in the project instead of writing an empty chat over it.
TEST_CASE("Assistant chat: a chat of a newer version is told apart from no chat", "[Assistant][CadChat]")
{
    const LlmChat later = llm_chat_from_json(R"({"version":2,"lines":[{"kind":"user","text":"a"}]})");
    CHECK(later.newer);
    CHECK(later.lines.empty());
    CHECK_FALSE(later.save);
    CHECK_FALSE(llm_chat_from_json("").newer);
    CHECK_FALSE(llm_chat_from_json(wrap("")).newer);
    CHECK_FALSE(llm_chat_from_json("nonsense").newer);
}

TEST_CASE("Assistant chat: entries that are not chat lines are skipped, and no session is read", "[Assistant][CadChat]")
{
    const LlmChat chat = llm_chat_from_json(wrap(
        "1,null,\"x\",[],{},{\"kind\":1,\"text\":\"a\"},{\"kind\":\"system\",\"text\":\"a\"},{\"kind\":\"error\",\"text\":\"a\"},"
        "{\"kind\":\"user\"},{\"kind\":\"user\",\"text\":5},{\"kind\":\"user\",\"text\":\"\"},"
        "{\"kind\":\"user\",\"text\":\"ok\",\"dim\":\"yes\",\"session_id\":\"/tmp/x\",\"transient\":true}"));
    REQUIRE(chat.lines.size() == 1);
    CHECK(chat.lines[0].text == "ok");
    CHECK_FALSE(chat.lines[0].dim);
    CHECK_FALSE(chat.lines[0].transient);
}

TEST_CASE("Assistant chat: size is bounded on both sides, and the newest lines are the ones kept", "[Assistant][CadChat]")
{
    CHECK(llm_chat_from_json(wrap("{\"kind\":\"user\",\"text\":\"a\"}") + std::string(3 * 1024 * 1024, ' ')).lines.empty());

    LlmChat     many;
    many.save = true;
    std::string entries;
    for (int i = 0; i < 2500; ++i) {
        many.lines.push_back({std::to_string(i), Kind::User});
        entries += std::string(i ? "," : "") + "{\"kind\":\"user\",\"text\":\"" + std::to_string(i) + "\"}";
    }
    for (const LlmChat& back : {llm_chat_from_json(llm_chat_to_json(many)), llm_chat_from_json(wrap(entries))}) {
        REQUIRE(back.lines.size() == kLlmChatMaxLines);
        CHECK(back.lines.front().text == "500");
        CHECK(back.lines.back().text == "2499");
    }

    LlmChat big;
    big.save = true;
    for (int i = 0; i < 5; ++i) big.lines.push_back({std::string(60 * 1024, char('a' + i)), Kind::Reply});
    LlmChat back = llm_chat_from_json(llm_chat_to_json(big));
    REQUIRE(back.lines.size() == 3);
    CHECK(back.lines.front().text[0] == 'c');

    LlmChat one;
    one.save = true;
    one.lines = {{"old", Kind::User}, {std::string(kLlmChatMaxText + 1, 'x'), Kind::User}, {"new", Kind::Reply}};
    back      = llm_chat_from_json(llm_chat_to_json(one));
    REQUIRE(back.lines.size() == 2);
    CHECK(back.lines[0].text == "old");

    LlmChat tall;
    tall.save = true;
    for (int i = 0; i < 5; ++i) tall.lines.push_back({std::string(1500, '\n'), Kind::Reply});
    CHECK(llm_chat_from_json(llm_chat_to_json(tall)).lines.size() == 2);

    LlmChat control;
    control.save = true;
    for (int i = 0; i < 2000; ++i) control.lines.push_back({std::string(102, '\x01'), Kind::User});
    CHECK(llm_chat_to_json(control).size() < 2 * 1024 * 1024);

    LlmChat invalid;
    invalid.save = true;
    invalid.lines = {{"a\xff" "b", Kind::User}};
    CHECK(llm_chat_from_json(llm_chat_to_json(invalid)).lines.size() == 1);
}

TEST_CASE("Assistant chat: saved markup is text", "[Assistant][CadChat]")
{
    const LlmChat chat = llm_chat_from_json(wrap("{\"kind\":\"user\",\"text\":\"<img src=x>\"},"
                                                 "{\"kind\":\"reply\",\"text\":\"<script>alert(1)</script>\\n\"},"
                                                 "{\"kind\":\"tool\",\"text\":\"<b>bold</b>\"}"));
    const std::string page = llm_chat_page(chat.lines, "#000", "#fff", "You");
    CHECK(page.find("<img") == std::string::npos);
    CHECK(page.find("<script") == std::string::npos);
    CHECK(page.find("<b>bold") == std::string::npos);
}
