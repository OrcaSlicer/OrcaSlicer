#include "StaticBambuLib.hpp"

#include "../../Utils/NetworkAgent.hpp"

#include <algorithm>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <mutex>
#include <slic3r/GUI/Printer/BambuTunnel.h>
#include <stdlib.h>

#if defined(_MSC_VER) || defined(_WIN32)
#include <Windows.h>
#else
#include <dlfcn.h>
#endif

namespace {

std::mutex &library_mutex()
{
    static std::mutex mutex;
    return mutex;
}

StaticBambuLib &library_instance()
{
    static StaticBambuLib lib;
    return lib;
}

#if defined(_MSC_VER) || defined(_WIN32)
HMODULE module = NULL;
#else
void* module = NULL;
#endif

void* get_function(const char* name)
{
    void* function = nullptr;

    if (!module)
        return function;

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

} // namespace

#define GET_FUNC(x) lib.x = reinterpret_cast<decltype(lib.x)>(get_function(#x))

StaticBambuLib &StaticBambuLib::get(BambuLib *copy)
{
    StaticBambuLib &lib = library_instance();
    // first load the library

    if (lib.Bambu_Create)
        return lib;

    if (!module) {
        module = Slic3r::NetworkAgent::get_bambu_source_entry();
    }

    if (!module) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ", can not Load Library";
    }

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

    if (!lib.Bambu_Create) {
        lib.Bambu_Create = Fake_Bambu_Create;
        if (copy) {
            std::lock_guard<std::mutex> lock(library_mutex());
            lib.copies_.push_back(copy);
        }
    }
    return lib;
}

void StaticBambuLib::reset()
{
    get().Bambu_Create = nullptr;
    auto &lib = get();
    std::lock_guard<std::mutex> lock(library_mutex());
    for (auto c : lib.copies_)
        *c = lib;
}

void StaticBambuLib::release()
{
    if (auto f = get().Bambu_Deinit)
        f();
}

void StaticBambuLib::forget(BambuLib *copy)
{
    if (!copy)
        return;
    std::lock_guard<std::mutex> lock(library_mutex());
    StaticBambuLib &lib = library_instance();
    lib.copies_.erase(std::remove(lib.copies_.begin(), lib.copies_.end(), copy), lib.copies_.end());
}

extern "C" BambuLib *bambulib_get() {
    return &StaticBambuLib::get(); }
