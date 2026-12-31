#include "StaticBambuLib.hpp"

#include "../../Utils/NetworkAgent.hpp"

#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <slic3r/GUI/Printer/BambuTunnel.h>

#if defined(_MSC_VER) || defined(_WIN32)
#include <Windows.h>
#else
#include <dlfcn.h>
#endif

namespace {

#if defined(_MSC_VER) || defined(_WIN32)
using ModuleHandle = HMODULE;
#else
using ModuleHandle = void*;
#endif

void* get_function(ModuleHandle module, const char* name)
{
    if (!module)
        return nullptr;

    void* function = nullptr;

#if defined(_MSC_VER) || defined(_WIN32)
    function = reinterpret_cast<void*>(GetProcAddress(module, name));
#else
    function = dlsym(module, name);
#endif

    if (!function) {
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", can not find function %1%") % name;
    }
    return function;
}

void resolve_symbols(ModuleHandle module, BambuLib& table)
{
#define GET_FUNC(x) table.x = reinterpret_cast<decltype(table.x)>(get_function(module, #x))
    GET_FUNC(Bambu_Create);
    GET_FUNC(Bambu_Open);
    GET_FUNC(Bambu_StartStream);
    GET_FUNC(Bambu_StartStreamEx);
    GET_FUNC(Bambu_GetStreamCount);
    GET_FUNC(Bambu_GetStreamInfo);
    GET_FUNC(Bambu_SendMessage);
    GET_FUNC(Bambu_ReadSample);
    GET_FUNC(Bambu_Close);
    GET_FUNC(Bambu_Destroy);
    GET_FUNC(Bambu_SetLogger);
    GET_FUNC(Bambu_FreeLogMsg);
    GET_FUNC(Bambu_Deinit);
#undef GET_FUNC
}

bool has_required_symbols(const BambuLib& table)
{
    // Bambu_StartStreamEx and Bambu_Deinit stay optional: file operations fall back
    // to Bambu_StartStream, and release skips Deinit when the plugin does not export it.
    return table.Bambu_Create && table.Bambu_Open && table.Bambu_StartStream &&
           table.Bambu_GetStreamInfo && table.Bambu_SendMessage && table.Bambu_ReadSample &&
           table.Bambu_Close && table.Bambu_Destroy && table.Bambu_SetLogger &&
           table.Bambu_FreeLogMsg;
}

} // namespace

struct StaticBambuLib::State {
    std::mutex              mutex;
    std::condition_variable cv;
    BambuLib                table{};
    bool                    has_table       = false;
    bool                    ready           = false;
    bool                    accepting       = true;
    bool                    shutting_down   = false;
    std::size_t             active_leases   = 0;
    std::size_t             release_callers = 0;
};

StaticBambuLib::State& StaticBambuLib::state()
{
    // Intentionally leaked: leases may be destroyed during static teardown after a
    // function-local State would already have been destroyed.
    static State* const instance = new State();
    return *instance;
}

bool StaticBambuLib::initialize()
{
    // Resolve from the plugin's current source handle outside the state lock; the
    // plugin owns that handle, so nothing here caches a module across reloads.
    ModuleHandle module    = Slic3r::NetworkAgent::get_bambu_source_entry();
    BambuLib     table{};
    bool         available = false;

    if (!module) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ", can not Load Library";
    } else {
        resolve_symbols(module, table);
        available = has_required_symbols(table);
        if (!available)
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ", missing required BambuSource symbols";
    }

    if (!available) {
        table               = BambuLib{};
        table.Bambu_Create  = Fake_Bambu_Create;
    }

    State& st = state();
    {
        std::lock_guard<std::mutex> lock(st.mutex);
        if (st.shutting_down) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ", terminal shutdown in progress, not publishing table";
            return false;
        }
        st.table      = table;
        st.has_table  = true;
        st.ready      = available;
        st.accepting  = true;
    }
    return available;
}

bool StaticBambuLib::is_ready()
{
    State& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.has_table && st.ready;
}

StaticBambuLib::Lease StaticBambuLib::get()
{
    State& st = state();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.accepting || !st.has_table || !st.table.Bambu_Create)
        return Lease();
    ++st.active_leases;
    return Lease(&st, st.table);
}

bool StaticBambuLib::release_until(std::chrono::steady_clock::time_point deadline)
{
    State&     st           = state();
    BambuLib   saved{};
    bool       call_deinit  = false;

    {
        std::unique_lock<std::mutex> lock(st.mutex);
        st.accepting = false;
        ++st.release_callers;

        if (st.has_table) {
            if (!st.cv.wait_until(lock, deadline, [&st] { return st.active_leases == 0; })) {
                --st.release_callers;
                if (st.release_callers == 0 && !st.shutting_down)
                    st.accepting = true;
                lock.unlock();
                st.cv.notify_all();
                return false;
            }

            saved       = st.table;
            call_deinit = saved.Bambu_Deinit != nullptr;
            st.table    = BambuLib{};
            st.has_table = false;
            st.ready     = false;
        }

        --st.release_callers;
    }

    // Deinit can call back into plugin code, so never hold the state mutex here.
    if (call_deinit)
        saved.Bambu_Deinit();
    return true;
}

bool StaticBambuLib::close_and_wait(std::chrono::steady_clock::time_point deadline)
{
    State&   st          = state();
    BambuLib saved{};
    bool     call_deinit = false;

    {
        std::unique_lock<std::mutex> lock(st.mutex);
        st.shutting_down = true;
        st.accepting     = false;

        if (!st.cv.wait_until(lock, deadline, [&st] { return st.active_leases == 0; })) {
            // Keep admission closed and the table intact: the module must stay loaded
            // while a session can still call through it.
            lock.unlock();
            st.cv.notify_all();
            return false;
        }

        if (st.has_table) {
            saved       = st.table;
            call_deinit = saved.Bambu_Deinit != nullptr;
            st.table    = BambuLib{};
            st.has_table = false;
            st.ready     = false;
        }
    }

    // Deinit can call back into plugin code, so never hold the state mutex here.
    if (call_deinit)
        saved.Bambu_Deinit();
    return true;
}

StaticBambuLib::Lease::Lease(State* state, const BambuLib& table) noexcept
    : state_(state), table_(table)
{
}

StaticBambuLib::Lease::Lease(Lease&& other) noexcept
    : state_(other.state_), table_(other.table_)
{
    other.state_ = nullptr;
    other.table_ = BambuLib{};
}

StaticBambuLib::Lease& StaticBambuLib::Lease::operator=(Lease&& other) noexcept
{
    if (this != &other) {
        reset();
        state_       = other.state_;
        table_       = other.table_;
        other.state_ = nullptr;
        other.table_ = BambuLib{};
    }
    return *this;
}

StaticBambuLib::Lease::~Lease()
{
    reset();
}

void StaticBambuLib::Lease::reset() noexcept
{
    if (!state_)
        return;

    State* st = state_;
    state_    = nullptr;
    table_    = BambuLib{};

    {
        std::lock_guard<std::mutex> lock(st->mutex);
        if (st->active_leases > 0)
            --st->active_leases;
    }
    st->cv.notify_all();
}
