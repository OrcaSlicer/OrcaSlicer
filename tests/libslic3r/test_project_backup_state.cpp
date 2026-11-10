#include <catch2/catch_test_macros.hpp>
#include "libslic3r/ProjectBackupState.hpp"

TEST_CASE("Saving or discarding one project retains another project's recovery edits", "[ProjectBackupState]")
{
    Slic3r::ProjectBackupState state;
    state.changed(11);
    state.changed(22);
    state.clear(11, false);
    REQUIRE_FALSE(state.dirty(11, false));
    REQUIRE(state.dirty(11, true));
    REQUIRE(state.dirty(22, false));
    REQUIRE(state.dirty(22, true));
    state.forget(11);
    REQUIRE_FALSE(state.dirty(11, true));
    REQUIRE(state.dirty(22, true));
}

TEST_CASE("A recovery checkpoint preserves unsaved changes and a new edit needs another checkpoint", "[ProjectBackupState]")
{
    Slic3r::ProjectBackupState state;
    state.changed(11);
    state.clear(11, true);
    REQUIRE(state.dirty(11, false));
    REQUIRE_FALSE(state.dirty(11, true));
    state.changed(11);
    REQUIRE(state.dirty(11, true));
    REQUIRE_FALSE(state.dirty(99, true));
}

TEST_CASE("An older recovery write cannot acknowledge edits made while it runs", "[ProjectBackupState]")
{
    Slic3r::ProjectBackupState state;
    const auto initial = state.revision(11);
    state.changed(11);
    const auto captured = state.revision(11);
    REQUIRE(captured != initial);
    state.changed(22);
    REQUIRE(state.revision(11) == captured);
    state.changed(11);
    REQUIRE(state.revision(11) != captured);
    state.clear(11, false);
    state.clear(11, true);
    // Clearing both baselines must not reuse a pre-edit revision.
    REQUIRE(state.revision(11) != initial);
    REQUIRE(state.revision(11) != captured);
    state.forget(11);
    state.changed(11);
    REQUIRE(state.revision(11) != captured);
}
