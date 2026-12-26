// CadDocument::begin_group / end_group: the edits of a group (an Assistant turn, a replayed script) are one undo step, also when the
// undo history is full and undo_depth() no longer grows.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>

#include "libslic3r/CAD/CadDocument.hpp"

using namespace Slic3r;

namespace {

// One edit as a caller makes it: a checkpoint, then the change.
void set_w(CadDocument& doc, const std::string& value)
{
    doc.checkpoint();
    doc.variables["w"] = value;
}

CadDocument doc_with_history(size_t steps)
{
    CadDocument doc;
    doc.variables["w"] = "base";
    for (size_t i = 0; i < steps; ++i) set_w(doc, "h" + std::to_string(i));
    doc.variables["w"] = "base";   // what the document holds when the group starts
    return doc;
}

} // namespace

TEST_CASE("a group of edits is one undo step", "[CadDocument][undo]")
{
    CadDocument doc = doc_with_history(3);
    const size_t before = doc.undo_depth();
    doc.begin_group();
    for (const char* v : {"a", "b", "c", "d", "e"}) set_w(doc, v);
    CHECK(doc.end_group() == 5);
    CHECK(doc.undo_depth() == before + 1);
    REQUIRE(doc.undo());
    CHECK(doc.variables.at("w") == "base");   // the state before the group's first edit, not before its last
    CHECK(doc.undo_depth() == before);
}

TEST_CASE("a group collapses with the history at the cap and just below it", "[CadDocument][undo]")
{
    // k_undo_cap is 200: 250 steps fill the history, 199 and 197 leave room for part of the group only.
    for (const size_t steps : {size_t(250), size_t(199), size_t(197)}) {
        INFO("history of " << steps << " steps before the group");
        CadDocument    doc     = doc_with_history(steps);
        const size_t   before  = doc.undo_depth();
        const uint64_t counted = doc.checkpoint_count;
        doc.begin_group();
        for (const char* v : {"a", "b", "c", "d", "e"}) set_w(doc, v);
        CHECK(doc.checkpoint_count == counted + 5);
        CHECK(doc.end_group() == 5);
        // One step for the group, where the cap had already dropped the oldest ones to make room for it.
        CHECK(doc.undo_depth() == std::min<size_t>(before + 5, 200) - 4);
        REQUIRE(doc.undo());
        CHECK(doc.variables.at("w") == "base");
    }
}

TEST_CASE("an undo or redo while the group is open does not take steps from before it", "[CadDocument][undo]")
{
    CadDocument  doc    = doc_with_history(3);
    const size_t before = doc.undo_depth();
    doc.begin_group();
    set_w(doc, "a");
    set_w(doc, "b");
    REQUIRE(doc.undo());   // the user takes back the second edit while the turn runs
    CHECK(doc.end_group() == 1);
    CHECK(doc.undo_depth() == before + 1);

    doc.begin_group();
    set_w(doc, "c");
    set_w(doc, "d");
    REQUIRE(doc.undo());
    REQUIRE(doc.redo());
    CHECK(doc.end_group() == 2);
    CHECK(doc.undo_depth() == before + 2);
}

TEST_CASE("an edit rolled back inside a group is not one of its steps", "[CadDocument][undo]")
{
    CadDocument doc = doc_with_history(2);
    set_w(doc, "user");   // an edit of the user's own, before the turn
    const size_t before = doc.undo_depth();

    doc.begin_group();
    set_w(doc, "refused");
    REQUIRE(doc.rollback());   // a tool whose rebuild failed
    set_w(doc, "turn");
    CHECK(doc.end_group() == 1);
    CHECK(doc.undo_depth() == before + 1);
    REQUIRE(doc.undo());
    CHECK(doc.variables.at("w") == "user");   // "Undo this turn" leaves the user's edit
    REQUIRE(doc.undo());
    CHECK(doc.variables.at("w") == "base");
}

TEST_CASE("an empty group leaves no step, an abandoned checkpoint is not counted, a nested group is one", "[CadDocument][undo]")
{
    CadDocument  doc    = doc_with_history(2);
    const size_t before = doc.undo_depth();
    doc.begin_group();
    CHECK(doc.end_group() == 0);
    CHECK(doc.undo_depth() == before);

    doc.begin_group();
    doc.checkpoint();
    doc.abandon_checkpoint();   // a refused edit
    CHECK(doc.end_group() == 0);
    CHECK(doc.undo_depth() == before);

    doc.begin_group();
    set_w(doc, "a");
    doc.begin_group();   // a script run inside a turn
    set_w(doc, "b");
    CHECK(doc.end_group() == 0);   // the inner end closes nothing
    CHECK(doc.in_group());
    CHECK(doc.end_group() == 2);
    CHECK_FALSE(doc.in_group());
    CHECK(doc.undo_depth() == before + 1);
    CHECK(doc.end_group() == 0);   // an end without a begin does nothing
}
