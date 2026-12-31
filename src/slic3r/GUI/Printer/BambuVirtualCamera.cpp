#include "VirtualCameraTools.hpp"

#include "CameraPlaybackPolicy.hpp"
#include "CameraSource.hpp"
#include "slic3r/GUI/DownloadProgressDialog.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/Jobs/UpgradeNetworkJob.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/Utils/CameraStream.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/BoostProcessCompat.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <boost/algorithm/string/classification.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/convert.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/nowide/utf8_codecvt.hpp>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <wx/defs.h>
#include <wx/event.h>
#include <wx/string.h>
#include <wx/uri.h>
#include <wx/window.h>

#ifndef __WIN32__
#include <sys/ipc.h>
#include <sys/shm.h>
#endif

#ifdef __WIN32__
#include <wx/msw/wrapwin.h>
#endif

namespace Slic3r { namespace GUI {

namespace {

void write_virtual_camera_url(const std::string& url)
{
    std::string             file_url = data_dir() + "/cameratools/url.txt";
    boost::nowide::ofstream file(file_url);
    auto                    url2 = encode_path(url.c_str());
    file.write(url2.c_str(), url2.size());
    file.close();
}

bool start_stream_service(bool *need_install)
{
#ifdef __WIN32__
    auto tools_dir = boost::nowide::widen(data_dir()) + L"\\cameratools\\";
    auto file_source = tools_dir + L"bambu_source.exe";
    auto file_ffmpeg = tools_dir + L"ffmpeg.exe";
    auto file_ff_cfg = tools_dir + L"ffmpeg.cfg";
#else
    auto tools_dir   = data_dir() + "/cameratools/";
    auto file_source = tools_dir + "bambu_source";
    auto file_ffmpeg = tools_dir + "ffmpeg";
    auto file_ff_cfg = tools_dir + "ffmpeg.cfg";
#endif
    if (!boost::filesystem::exists(file_source) || !boost::filesystem::exists(file_ffmpeg) || !boost::filesystem::exists(file_ff_cfg)) {
        if (need_install) *need_install = true;
        return false;
    }
    std::string file_url  = data_dir() + "/cameratools/url.txt";
    if (!boost::filesystem::exists(file_url)) {
        boost::nowide::ofstream file(file_url);
        file.close();
    }
    wxString file_url2 = L"bambu:///camera/" + from_u8(file_url);
    file_url2.Replace("\\", "/");
    file_url2 = wxURI(file_url2).BuildURI();
    try {
        std::string configs;
        load_string_file(file_ff_cfg, configs);
        std::vector<std::string> configss;
        boost::algorithm::split(configss, configs, boost::algorithm::is_any_of("\r\n"));
        configss.erase(std::remove(configss.begin(), configss.end(), std::string()), configss.end());
        boost::process::pipe intermediate;
        boost::filesystem::path start_dir(boost::filesystem::path(data_dir()) / "plugins");
#ifdef __WXMSW__
        auto plugins_dir = boost::nowide::widen(data_dir()) + L"\\plugins\\";
        for (auto dll : {L"BambuSource.dll", L"live555.dll"}) {
            auto file_dll  = tools_dir + dll;
            auto file_dll2 = plugins_dir + dll;
            if (!boost::filesystem::exists(file_dll) || boost::filesystem::last_write_time(file_dll) != boost::filesystem::last_write_time(file_dll2))
                boost::filesystem::copy_file(file_dll2, file_dll, boost::filesystem::copy_options::overwrite_existing);
        }
        boost::process::child process_source(file_source, file_url2.ToStdWstring(), boost::process::start_dir(tools_dir),
                                             boost::process::windows::create_no_window,
                                             boost::process::std_out > intermediate, boost::process::limit_handles);
        boost::process::child process_ffmpeg(file_ffmpeg, configss, boost::process::windows::create_no_window,
                                             boost::process::std_in < intermediate, boost::process::limit_handles);
#else
        boost::filesystem::permissions(file_source, boost::filesystem::owner_exe | boost::filesystem::add_perms);
        boost::filesystem::permissions(file_ffmpeg, boost::filesystem::owner_exe | boost::filesystem::add_perms);
        boost::process::child process_source(file_source, file_url2.data().AsInternal(), boost::process::start_dir(start_dir),
                                             boost::process::std_out > intermediate, boost::process::limit_handles);
        boost::process::child process_ffmpeg(file_ffmpeg, configss, boost::process::std_in < intermediate, boost::process::limit_handles);
#endif
        process_source.detach();
        process_ffmpeg.detach();
    } catch (std::exception &e) {
        BOOST_LOG_TRIVIAL(info) << "MediaPlayCtrl failed to start camera stream: " << decode_path(e.what());
        return false;
    }
    return true;
}

} // namespace

bool read_virtual_camera_url(std::string *url)
{
#ifdef __WIN32__
    HANDLE shm = ::OpenFileMapping(FILE_MAP_READ, FALSE, L"bambu_stream_url");
    if (shm == NULL) return false;
    if (url) {
        char *addr = (char *) MapViewOfFile(shm, FILE_MAP_READ, 0, 0, 0);
        if (addr) {
            *url = addr;
            UnmapViewOfFile(addr);
            url = nullptr;
        }
    }
    CloseHandle(shm);
#else
    std::string file_url = data_dir() + "/cameratools/url.txt";
    key_t key = ::ftok(file_url.c_str(), 1000);
    int shm = ::shmget(key, 1024, 0);
    if (shm == -1) return false;
    struct shmid_ds ds;
    ::shmctl(shm, IPC_STAT, &ds);
    if (ds.shm_nattch == 0) {
        return false;
    }
    if (url) {
        char *addr = (char *) ::shmat(shm, nullptr, 0);
        if (addr != (void*) -1) {
            *url = addr;
            ::shmdt(addr);
            url = nullptr;
        }
    }
#endif
    return url == nullptr;
}

void toggle_virtual_camera(wxWindow* parent, wxEvtHandler* event_handler, NetworkAgent* agent,
                           const CameraDeviceSnapshot& snapshot, const CameraOpenOptions& options,
                           bool streaming, const VirtualCameraCallbacks& callbacks)
{
    if (callbacks.lifetime.expired())
        return;
    // Keep a stable copy: the dialogs below run nested event loops during which the
    // controller's published snapshot can be replaced by a status refresh.
    const CameraDeviceSnapshot stable_snapshot = snapshot;
    std::string file_url = data_dir() + "/cameratools/url.txt";
    if (streaming) {
        boost::nowide::ofstream file(file_url);
        file.close();
        callbacks.set_streaming(false);
        return;
    } else if (!boost::filesystem::exists(file_url)) {
        boost::nowide::ofstream file(file_url);
        file.close();
    }
    std::string url;
    if (!read_virtual_camera_url(&url)) {
        // create stream pipeline
        bool need_install = false;
        if (!start_stream_service(&need_install)) {
            if (!need_install) return;
            auto res = MessageDialog(parent, _L("Virtual Camera Tools is required for this task!\nDo you want to install them?"), _L("Info"),
                                    wxOK | wxCANCEL).ShowModal();
            if (res == wxID_OK) {
                if (callbacks.lifetime.expired())
                    return;
                // download tools
                struct DownloadProgressDialog2 : DownloadProgressDialog
                {
                    wxEvtHandler *        event_handler;
                    std::weak_ptr<int>    lifetime;
                    std::function<void()> retry;
                    DownloadProgressDialog2(wxEvtHandler *handler, std::weak_ptr<int> lifetime_token, std::function<void()> retry_fn)
                        : DownloadProgressDialog(_L("Downloading Virtual Camera Tools")), event_handler(handler),
                          lifetime(std::move(lifetime_token)), retry(std::move(retry_fn)) {}
                    struct UpgradeNetworkJob2 : UpgradeNetworkJob
                    {
                        UpgradeNetworkJob2() {
                            name         = "cameratools";
                            package_name = "camera_tools.zip";
                        }
                    };
                    std::unique_ptr<UpgradeNetworkJob> make_job() override
                    { return std::make_unique<UpgradeNetworkJob2>(); }
                    void                               on_finish() override
                    {
                        if (event_handler && !lifetime.expired()) {
                            event_handler->CallAfter([lifetime = this->lifetime, retry = this->retry] {
                                if (lifetime.expired() || !retry)
                                    return;
                                retry();
                            });
                        }
                        EndModal(wxID_CLOSE);
                    }
                };
                DownloadProgressDialog2 dlg(event_handler, callbacks.lifetime, callbacks.retry);
                dlg.ShowModal();
            }
            return;
        }
    }
    if (callbacks.lifetime.expired())
        return;
    if (!url.empty() && wxGetApp().app_config->get("not_show_vcamera_stop_prev") != "1") {
        MessageDialog dlg(parent, _L("Another virtual camera is running.\nOrca Slicer supports only a single virtual camera.\nDo you want to stop this virtual camera?"), _L("Warning"),
                                 wxYES | wxCANCEL | wxICON_INFORMATION);
        dlg.show_dsa_button();
        auto          res = dlg.ShowModal();
        if (dlg.get_checkbox_state())
            wxGetApp().app_config->set("not_show_vcamera_stop_prev", "1");
        if (res == wxID_CANCEL) return;
    }
    if (callbacks.lifetime.expired())
        return;
    if (!agent) return;

    const std::weak_ptr<int> lifetime = callbacks.lifetime;
    auto show_failure = [parent, lifetime](const CameraFailure& failure) {
        if (lifetime.expired())
            return;
        const std::string& detail = failure.detail;
        MessageDialog(parent,
                      wxString::Format(_L("Virtual camera initialize failed (%s)!"),
                                       detail.empty() ? _L("Network unreachable") : from_u8(detail)),
                      _L("Information"), wxICON_INFORMATION)
            .ShowModal();
    };
    auto apply_result = [callbacks, lifetime, show_failure](CameraResult result) {
        if (lifetime.expired())
            return;
        if (const auto *target = std::get_if<CameraTarget>(&result)) {
            write_virtual_camera_url(target->url);
            callbacks.set_streaming(true);
        } else if (const auto *failure = std::get_if<CameraFailure>(&result)) {
            show_failure(*failure);
        }
    };

    CameraPlan plan = agent->plan_camera_stream(stable_snapshot, options);
    if (auto *target = std::get_if<CameraTarget>(&plan)) {
        if (callbacks.lifetime.expired())
            return;
        log_camera_toggle_stream_lan_url(stable_snapshot, target->url);
        apply_result(CameraResult{*target});
        return;
    }
    if (auto *failure = std::get_if<CameraFailure>(&plan)) {
        show_failure(*failure);
        return;
    }
    if (auto *lookup = std::get_if<CameraCloudLookup>(&plan)) {
        const std::string machine = stable_snapshot.dev_id;
        request_camera_lookup(agent, std::move(*lookup), callbacks.lifetime,
            log_camera_toggle_stream_remote_url,
            [machine, callbacks, apply_result](CameraResult result) {
                if (callbacks.lifetime.expired())
                    return;
                if (!callbacks.is_current_machine(machine))
                    return;
                apply_result(std::move(result));
            });
    }
}

}} // namespace Slic3r::GUI
