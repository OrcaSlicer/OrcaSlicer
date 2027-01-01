#pragma once

#include <chrono>

#ifndef BAMBU_DYNAMIC
#define BAMBU_DYNAMIC
#endif
#include "BambuTunnel.h"

// Coordinates the BambuSource module's exported functions with plugin reloads.
// Callers borrow a Lease for each native session; a lease keeps the function table
// (and therefore the source module) alive across native calls without holding the
// state mutex. initialize() resolves the current source module; release_until()
// drains leases for an abortable hot reload, and close_and_wait() drains them for
// terminal shutdown before BBLNetworkPlugin::unload() frees that module.
class StaticBambuLib {
public:
    class Lease;

    // Resolve the current source module into a fresh table. Must be called on the
    // GUI thread after the network plugin has (re)loaded its source module.
    // Returns false when the plugin is unavailable; a fake table is still published
    // so callers see the same -2 failure as before. Ignored once terminal shutdown
    // has begun.
    static bool initialize();

    // True when the last initialize() resolved a table with every required export.
    static bool is_ready();

    // Returns an empty lease before initialize() or while releasing. Never loads a module.
    static Lease get();

    // Abortable hot-reload drain: stop accepting leases and wait until active leases
    // drain. On timeout the accepting state is restored (unless terminal shutdown is
    // in progress) and the table is left intact, returning false.
    static bool release_until(std::chrono::steady_clock::time_point deadline);

    // Terminal shutdown drain: permanently stop accepting leases and wait until active
    // leases drain. On timeout admission stays closed and the table is kept intact (no
    // Deinit), returning false so a later call can keep waiting. On success the table is
    // cleared and Bambu_Deinit is called once before returning true. Idempotent.
    static bool close_and_wait(std::chrono::steady_clock::time_point deadline);

    static int Fake_Bambu_Create(Bambu_Tunnel*, char const*) { return -2; }

private:
    struct State;
    static State& state();
};

class StaticBambuLib::Lease {
public:
    Lease() = default;
    Lease(Lease&& other) noexcept;
    Lease& operator=(Lease&& other) noexcept;
    Lease(const Lease&) = delete;
    Lease& operator=(const Lease&) = delete;
    ~Lease();

    explicit operator bool() const noexcept { return state_ != nullptr; }
    const BambuLib* operator->() const noexcept { return &table_; }
    const BambuLib& operator*() const noexcept { return table_; }
    void reset() noexcept;

private:
    friend class StaticBambuLib;
    Lease(State* state, const BambuLib& table) noexcept;

    State* state_ = nullptr;
    BambuLib table_{};
};
