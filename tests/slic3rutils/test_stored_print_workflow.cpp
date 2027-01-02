// wxWidgets on Windows needs the common dialog/USER declarations before OCCT hides them.
#include <slic3r/GUI/Printer/PrinterFileSystem.h>
#include <slic3r/GUI/Printer/PrinterStorageTypes.hpp>
#include <slic3r/GUI/Printer/StoredPrintWorkflow.hpp>
#include <slic3r/GUI/PrePrintChecker.hpp>
#include <slic3r/Utils/IPrinterFileOperations.hpp>
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
    #include <CommCtrl.h>
#endif

#include <catch2/catch_all.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <boost/filesystem/path.hpp>
#include <boost/make_shared.hpp>
#include <boost/smart_ptr/shared_ptr.hpp>

#include <wx/app.h>
#include <wx/image.h>
#include <wx/init.h>

#include "test_utils.hpp"
#include <libslic3r/Utils.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

struct WxScope
{
    std::unique_ptr<wxInitializer> init;
    bool                           ok = false;

    WxScope()
    {
#if defined(__linux__)
        if (!std::getenv("DISPLAY") && !std::getenv("WAYLAND_DISPLAY"))
            SKIP("This test needs a display (for example, xvfb-run).");
#endif
        if (wxTheApp == nullptr)
            wxApp::SetInstance(new wxApp);
        init = std::make_unique<wxInitializer>();
        ok   = init->IsOk();
        if (ok)
            wxInitAllImageHandlers();
    }
};

struct ResourceImages
{
    std::string previous = var_dir();

    ResourceImages()
    {
        set_var_dir((boost::filesystem::path(PROFILES_DIR).parent_path() / "images").string());
    }
    ~ResourceImages() { set_var_dir(previous); }

    ResourceImages(const ResourceImages&)            = delete;
    ResourceImages& operator=(const ResourceImages&) = delete;
};

PrinterFileEntry entry(std::string path, std::uint64_t size, std::int64_t modified)
{
    PrinterFileEntry file;
    const auto       slash = path.rfind('/');
    file.path     = path;
    file.name     = slash == std::string::npos ? path : path.substr(slash + 1);
    file.size     = size;
    file.modified = modified;
    return file;
}

class FakeOperations final : public IPrinterFileOperations
{
public:
    PrinterFileCapabilities capabilities;
    PrinterStorageActions   actions;
    std::vector<PrinterFileEntry> entries;

    int list_printer_files(const std::string&, PrinterFileRoot root, const std::string&, const std::string& path,
                           std::size_t, PrinterFileListFn callback) override
    {
        if (callback)
            callback(0, root == PrinterFileRoot::GCodes && path.empty() ? entries : std::vector<PrinterFileEntry>{}, false);
        return 0;
    }

    int get_printer_file_thumbnail(const std::string&, PrinterFileRoot, const std::string&, PrinterFileThumbnailFn callback) override
    {
        if (callback)
            callback(0, {});
        return 0;
    }

    int get_printer_file_thumbnail(const std::string&, PrinterFileRoot, const PrinterFileIdentifier&, const std::string&,
                                   PrinterFileThumbnailFn callback) override
    {
        if (callback)
            callback(0, {});
        return 0;
    }

    int get_printer_file_metadata(const std::string& dev_id, const std::string& path, PrinterFileMetadataFn callback) override
    {
        metadata_calls.emplace_back(dev_id, path);
        if (before_metadata_dispatch)
            before_metadata_dispatch();
        if (metadata_defer) {
            pending_metadata = std::move(callback);
            return metadata_return;
        }
        if (metadata_invoke && callback)
            callback(metadata_result, metadata);
        return metadata_return;
    }

    int fetch_printer_model_archive(PrinterModelArchiveRequest request, PrinterFileCancelledFn,
                                    PrinterFileModelArchiveFn callback) override
    {
        archive_requests.push_back(std::move(request));
        if (archive_defer) {
            pending_archive = std::move(callback);
            return archive_return;
        }
        if (callback)
            callback(archive_result, archive_bytes);
        return archive_return;
    }

    int start_stored_print(const PrinterStoredPrintRequest& request) override
    {
        start_requests.push_back(request);
        return start_result;
    }

    PrinterFileCapabilities file_capabilities(const std::string&) const override { return capabilities; }
    PrinterStorageActions   storage_actions(const std::string&) const override { return actions; }

    PrinterFileMetadata metadata;
    int                 metadata_result = 0;
    int                 metadata_return = 0;
    bool                metadata_invoke = true;
    bool                metadata_defer  = false;
    PrinterFileMetadataFn pending_metadata;
    std::function<void()> before_metadata_dispatch;
    std::vector<std::pair<std::string, std::string>> metadata_calls;

    bool archive_defer  = false;
    int  archive_result = 0;
    int  archive_return = 0;
    std::string archive_bytes;
    PrinterFileModelArchiveFn pending_archive;
    std::vector<PrinterModelArchiveRequest> archive_requests;

    int start_result = 0;
    std::vector<PrinterStoredPrintRequest> start_requests;
};

struct StoredPrintRig
{
    ResourceImages images;
    WxScope        gui;

    std::shared_ptr<FakeOperations>      ops = std::make_shared<FakeOperations>();
    boost::shared_ptr<PrinterFileSystem> fs;
    std::shared_ptr<IPrinterFileOperations> target_operations;

    bool           target_valid = true;
    std::uint64_t  generation   = 1;
    std::string    dev_id       = "printer-1";

    std::optional<PrintDialogStatus> refusal;
    bool checks_timelapse = false;
    bool check_done       = false;
    bool lacks_room       = false;
    bool delete_done      = false;
    int  start_check_calls = 0;
    int  start_delete_calls = 0;
    std::string connection_type = "lan";

    bool confirm_answer = true;
    int  confirm_calls  = 0;
    std::function<void()> on_confirm;

    std::optional<int> plate_choice = std::nullopt;
    int choose_calls = 0;
    std::function<void()> on_choose;

    StoredPrintDeleteChoice delete_answer = StoredPrintDeleteChoice::Cancel;
    int ask_delete_calls = 0;
    std::function<void()> on_ask_delete;

    bool archive_keep       = true;
    bool archive_progress_open = false;
    int  begin_archive_calls = 0;
    int  end_archive_calls   = 0;
    std::function<void()> on_archive_progress;
    std::function<void()> archive_cancel;

    int deliver_calls = 0;
    std::string delivered_data;
    std::string delivered_name;
    std::string delivered_path;
    std::vector<bool> revalidate_results;
    std::function<void(const std::function<bool()>&)> on_deliver;

    std::vector<std::pair<StoredPrintError, std::string>> errors;
    std::vector<PrintDialogStatus> refusals;

    bool timer_running = false;
    int  start_timer_calls = 0;
    int  stop_timer_calls  = 0;

    std::unique_ptr<StoredPrintWorkflowCore> core;

    StoredPrintRig()
    {
        if (!gui.ok)
            SKIP("wxWidgets could not initialize");
        ops->capabilities.list         = true;
        ops->capabilities.thumbnail    = true;
        ops->capabilities.read         = true;
        ops->capabilities.remove       = true;
        ops->capabilities.metadata     = true;
        ops->capabilities.directories  = true;
        ops->actions.stored_print      = StoredPrintMode::StoredPath;
        ops->actions.allow_model_download = true;
        ops->entries = {entry("Cube.gcode", 1000, 1700000200), entry("Vase.gcode.3mf", 2000, 1700000100)};

        fs = boost::make_shared<PrinterFileSystem>();
        fs->Attach(dev_id, ops, [this] {
            PrinterFileSystem::DeviceContext context;
            context.ready = true;
            context.offers_command = [](const std::string&) { return true; };
            return context;
        });
        connect_and_list();
        core = std::make_unique<StoredPrintWorkflowCore>(makeHost());
    }

    StoredPrintWorkflowCoreHost makeHost()
    {
        StoredPrintWorkflowCoreHost host;
        host.target = [this]() -> std::optional<StoredPrintTarget> {
            if (!target_valid)
                return std::nullopt;
            StoredPrintTarget target;
            target.files                 = fs;
            target.operations            = target_operations ? target_operations : std::static_pointer_cast<IPrinterFileOperations>(ops);
            target.dev_id                = dev_id;
            target.connection_generation = generation;
            return target;
        };
        host.marshal = [](std::function<void()> fn) { fn(); };
        host.print_refusal = [this]() { return refusal; };
        host.checks_timelapse_storage = [this]() { return checks_timelapse; };
        host.start_timelapse_storage_check = [this]() { ++start_check_calls; };
        host.timelapse_storage_check_done = [this]() { return check_done; };
        host.timelapse_storage_lacks_room = [this]() { return lacks_room; };
        host.start_delete_oldest_timelapse = [this]() { ++start_delete_calls; };
        host.timelapse_delete_done = [this]() { return delete_done; };
        host.connection_type = [this]() { return connection_type; };
        host.begin_archive_progress = [this](const std::function<void()>& cancel_fetch) {
            archive_cancel = cancel_fetch;
            ++begin_archive_calls;
            archive_progress_open = true;
            if (on_archive_progress)
                on_archive_progress();
            return archive_keep;
        };
        host.end_archive_progress = [this]() {
            ++end_archive_calls;
            archive_progress_open = false;
        };
        host.deliver_model_archive = [this](std::string data, std::string name, std::string path,
                                            std::function<bool()> revalidate) {
            ++deliver_calls;
            delivered_data = std::move(data);
            delivered_name = std::move(name);
            delivered_path = std::move(path);
            if (on_deliver)
                on_deliver(revalidate);
            else if (revalidate)
                revalidate_results.push_back(revalidate());
        };
        host.choose_plate = [this](const std::string&, const std::vector<int>&) -> std::optional<int> {
            ++choose_calls;
            if (on_choose)
                on_choose();
            return plate_choice;
        };
        host.confirm_print = [this](const std::string&) {
            ++confirm_calls;
            if (on_confirm)
                on_confirm();
            return confirm_answer;
        };
        host.ask_delete_oldest = [this]() {
            ++ask_delete_calls;
            if (on_ask_delete)
                on_ask_delete();
            return delete_answer;
        };
        host.start_print_check_timer = [this]() {
            timer_running = true;
            ++start_timer_calls;
        };
        host.stop_print_check_timer = [this]() {
            timer_running = false;
            ++stop_timer_calls;
        };
        host.notify_error = [this](StoredPrintError kind, const std::string& detail) {
            errors.emplace_back(kind, detail);
        };
        host.notify_refusal = [this](PrintDialogStatus status) {
            refusals.push_back(status);
        };
        return host;
    }

    static void pump_events()
    {
        for (int i = 0; i < 100 && wxTheApp != nullptr && wxTheApp->HasPendingEvents(); ++i)
            wxTheApp->ProcessPendingEvents();
    }

    void connect_and_list()
    {
        fs->Start();
        pump_events();
        fs->SetFileType(PrinterFileSystem::F_MODEL);
        fs->ListAllFiles();
        pump_events();
    }

    void relist()
    {
        fs->ListAllFiles();
        pump_events();
    }

    size_t index_of(const std::string& name) const
    {
        for (size_t i = 0; i < fs->GetCount(); ++i)
            if (fs->GetFile(i).name == name)
                return i;
        return size_t(-1);
    }

    void deliver_metadata(int result = 0)
    {
        REQUIRE(static_cast<bool>(ops->pending_metadata));
        PrinterFileMetadataFn callback = std::move(ops->pending_metadata);
        callback(result, ops->metadata);
    }

    void deliver_archive(int result = 0, std::string data = {})
    {
        REQUIRE(static_cast<bool>(ops->pending_archive));
        PrinterFileModelArchiveFn callback = std::move(ops->pending_archive);
        callback(result, std::move(data));
        pump_events();
    }

    void ticks(int count)
    {
        for (int i = 0; i < count; ++i)
            core->OnPrintCheckTimer();
    }
};

} // namespace

TEST_CASE_METHOD(StoredPrintRig, "A reorder during a stored project's metadata still starts the file",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    ops->metadata.plates    = {2};
    ops->metadata_defer     = true;
    const size_t index      = index_of("Vase.gcode.3mf");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    REQUIRE(ops->metadata_calls.size() == 1);
    CHECK(ops->metadata_calls[0].second == "Vase.gcode.3mf");
    CHECK(confirm_calls == 0);
    CHECK(ops->start_requests.empty());

    // A newer file pushes the project to another index while metadata is in flight.
    ops->entries.push_back(entry("Newer.gcode", 500, 1700000300));
    relist();
    REQUIRE(index_of("Vase.gcode.3mf") != index);

    deliver_metadata();
    CHECK(confirm_calls == 1);
    REQUIRE(ops->start_requests.size() == 1);
    CHECK(ops->start_requests[0].path == "Vase.gcode.3mf");
    CHECK(ops->start_requests[0].plate_index == 2);
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "A replaced stored file during metadata aborts the print",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    ops->metadata.plates = {2};
    ops->metadata_defer  = true;
    const size_t index   = index_of("Vase.gcode.3mf");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    REQUIRE(ops->metadata_calls.size() == 1);

    for (PrinterFileEntry& file : ops->entries)
        if (file.name == "Vase.gcode.3mf")
            file.size = 4096;
    relist();
    deliver_metadata();

    CHECK(confirm_calls == 0);
    CHECK(ops->start_requests.empty());
    CHECK(errors.empty());
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "A removed stored file during metadata aborts the print",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    ops->metadata.plates = {2};
    ops->metadata_defer  = true;
    const size_t index   = index_of("Vase.gcode.3mf");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    REQUIRE(ops->metadata_calls.size() == 1);

    for (auto it = ops->entries.begin(); it != ops->entries.end(); ++it)
        if (it->name == "Vase.gcode.3mf") {
            ops->entries.erase(it);
            break;
        }
    relist();
    deliver_metadata();

    CHECK(confirm_calls == 0);
    CHECK(ops->start_requests.empty());
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "A same-ID owner swap or reconnect during metadata aborts the print",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    const std::string change = GENERATE(as<std::string>{}, "owner", "reconnect");
    ops->metadata.plates     = {2};
    ops->metadata_defer      = true;
    const size_t index       = index_of("Vase.gcode.3mf");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    REQUIRE(ops->metadata_calls.size() == 1);
    if (change == "owner")
        target_operations = std::make_shared<FakeOperations>();
    else
        ++generation;
    deliver_metadata();

    CHECK(confirm_calls == 0);
    CHECK(ops->start_requests.empty());
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "A storage change, directory change or detach during metadata aborts the print",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    const std::string change = GENERATE(as<std::string>{}, "storage", "directory", "detach");
    ops->metadata.plates     = {2};
    ops->metadata_defer      = true;
    const size_t index       = index_of("Vase.gcode.3mf");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    REQUIRE(ops->metadata_calls.size() == 1);
    if (change == "storage")
        fs->SetFileType(PrinterFileSystem::F_MODEL, "opaque-storage-token");
    else if (change == "directory")
        fs->EnterDirectory("sub");
    else
        fs->Detach();
    deliver_metadata();

    CHECK(confirm_calls == 0);
    CHECK(ops->start_requests.empty());
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "Cancelling during metadata ignores the late answer and keeps a newer request pending",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    ops->metadata.plates = {2};
    ops->metadata_defer  = true;
    const size_t index   = index_of("Vase.gcode.3mf");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    REQUIRE(ops->metadata_calls.size() == 1);
    PrinterFileMetadataFn stale = std::move(ops->pending_metadata);
    core->Cancel();
    CHECK_FALSE(core->IsActive());

    core->Start(index);
    REQUIRE(ops->metadata_calls.size() == 2);
    stale(0, ops->metadata);
    CHECK(core->IsActive());
    CHECK(confirm_calls == 0);
    CHECK(ops->start_requests.empty());

    deliver_metadata();
    CHECK(confirm_calls == 1);
    CHECK(ops->start_requests.size() == 1);
}

TEST_CASE_METHOD(StoredPrintRig, "A target change during the confirmation or plate modal aborts before printing",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    const std::string modal = GENERATE(as<std::string>{}, "confirm", "plate");
    if (modal == "confirm") {
        on_confirm = [this]() { ++generation; };
    } else {
        ops->metadata.plates = {1, 2};
        plate_choice         = 2;
        on_choose            = [this]() { ++generation; };
    }

    const size_t index = modal == "confirm" ? index_of("Cube.gcode") : index_of("Vase.gcode.3mf");
    REQUIRE(index != size_t(-1));
    core->Start(index);
    if (modal == "confirm")
        CHECK(confirm_calls == 1);
    else
        CHECK(choose_calls == 1);

    CHECK(ops->start_requests.empty());
    CHECK(start_check_calls == 0);
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "An unanswered timelapse storage check times out and prints",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    checks_timelapse = true;
    check_done       = false;
    lacks_room       = false;
    ops->metadata_defer = false;
    const size_t index  = index_of("Cube.gcode");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    CHECK(start_check_calls == 1);
    CHECK(timer_running);
    ticks(StoredPrintWorkflowCore::kPrintCheckTimeoutMs / StoredPrintWorkflowCore::kPrintCheckIntervalMs - 1);
    CHECK(ops->start_requests.empty());
    CHECK(timer_running);
    ticks(1);
    CHECK(ops->start_requests.size() == 1);
    CHECK_FALSE(timer_running);
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "An answered timelapse check that refuses cleanup proceeds to print",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    checks_timelapse = true;
    check_done       = true;
    lacks_room       = false;
    const size_t index = index_of("Cube.gcode");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    CHECK(start_check_calls == 1);
    ticks(1);
    CHECK(ops->start_requests.size() == 1);
    CHECK(ask_delete_calls == 0);
    CHECK_FALSE(timer_running);
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "A timelapse check without room asks about deleting the oldest videos",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    const StoredPrintDeleteChoice answer =
        static_cast<StoredPrintDeleteChoice>(GENERATE(as<int>{}, 0, 1, 2));
    checks_timelapse = true;
    check_done       = true;
    lacks_room       = true;
    delete_answer    = answer;
    const size_t index = index_of("Cube.gcode");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    ticks(1);
    CHECK(ask_delete_calls == 1);
    if (answer == StoredPrintDeleteChoice::DeleteAndPrint) {
        CHECK(start_delete_calls == 1);
        CHECK(ops->start_requests.empty());
        CHECK(timer_running);
        CHECK(core->IsActive());
        delete_done = true;
        ticks(1);
        CHECK(ops->start_requests.size() == 1);
        CHECK_FALSE(timer_running);
        CHECK_FALSE(core->IsActive());
    } else if (answer == StoredPrintDeleteChoice::PrintWithoutDeleting) {
        CHECK(start_delete_calls == 0);
        CHECK(ops->start_requests.size() == 1);
        CHECK_FALSE(timer_running);
        CHECK_FALSE(core->IsActive());
    } else {
        CHECK(start_delete_calls == 0);
        CHECK(ops->start_requests.empty());
        CHECK_FALSE(timer_running);
        CHECK_FALSE(core->IsActive());
    }
}

TEST_CASE_METHOD(StoredPrintRig, "The timelapse deletion wait has its own five second budget",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    checks_timelapse = true;
    check_done       = false;
    lacks_room       = true;
    delete_answer    = StoredPrintDeleteChoice::DeleteAndPrint;
    delete_done      = false;
    const size_t index = index_of("Cube.gcode");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    // Spend most of the check budget first.
    ticks(30);
    CHECK(core->IsActive());
    check_done = true;
    ticks(1);
    CHECK(ask_delete_calls == 1);
    CHECK(start_delete_calls == 1);
    CHECK(ops->start_requests.empty());

    ticks(StoredPrintWorkflowCore::kPrintCheckTimeoutMs / StoredPrintWorkflowCore::kPrintCheckIntervalMs - 1);
    CHECK(ops->start_requests.empty());
    ticks(1);
    CHECK(ops->start_requests.size() == 1);
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "A timelapse timeout does not bypass an invalid target",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    checks_timelapse = true;
    check_done       = false;
    lacks_room       = false;
    const size_t index = index_of("Cube.gcode");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    CHECK(timer_running);
    ++generation;
    ticks(StoredPrintWorkflowCore::kPrintCheckTimeoutMs / StoredPrintWorkflowCore::kPrintCheckIntervalMs);
    CHECK(ops->start_requests.empty());
    CHECK_FALSE(timer_running);
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "A target change during the oldest-video question aborts before deleting or printing",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    checks_timelapse = true;
    check_done       = true;
    lacks_room       = true;
    delete_answer    = StoredPrintDeleteChoice::DeleteAndPrint;
    on_ask_delete    = [this]() { ++generation; };
    const size_t index = index_of("Cube.gcode");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    ticks(1);
    CHECK(ask_delete_calls == 1);
    CHECK(start_delete_calls == 0);
    CHECK(ops->start_requests.empty());
    CHECK_FALSE(timer_running);
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "A plain stored G-code prints after confirmation without metadata",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    const size_t index = index_of("Cube.gcode");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    CHECK(ops->metadata_calls.empty());
    CHECK(confirm_calls == 1);
    REQUIRE(ops->start_requests.size() == 1);
    CHECK(ops->start_requests[0].dev_id == "printer-1");
    CHECK(ops->start_requests[0].path == "Cube.gcode");
    CHECK(ops->start_requests[0].plate_index == 0);
    CHECK(ops->start_requests[0].connection_type == "lan");
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "A stored project asks which plate to print and starts the selected one",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    ops->metadata.plates = {1, 3};
    plate_choice         = 3;
    const size_t index   = index_of("Vase.gcode.3mf");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    CHECK(ops->metadata_calls.size() == 1);
    CHECK(choose_calls == 1);
    CHECK(confirm_calls == 0);
    REQUIRE(ops->start_requests.size() == 1);
    CHECK(ops->start_requests[0].path == "Vase.gcode.3mf");
    CHECK(ops->start_requests[0].plate_index == 3);
}

TEST_CASE_METHOD(StoredPrintRig, "A metadata failure reports once and does not start",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    const std::string failure = GENERATE(as<std::string>{}, "callback", "dispatch");
    if (failure == "callback") {
        ops->metadata_result = -1;
    } else {
        ops->metadata_invoke = false;
        ops->metadata_return = -1;
    }
    const size_t index = index_of("Vase.gcode.3mf");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    REQUIRE(errors.size() == 1);
    CHECK(errors[0].first == StoredPrintError::MetadataFailed);
    CHECK(confirm_calls == 0);
    CHECK(ops->start_requests.empty());
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "A synchronous metadata failure on an invalidated target stays silent",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    ops->metadata_result = -1;
    ops->before_metadata_dispatch = [this]() { ++generation; };
    const size_t index = index_of("Vase.gcode.3mf");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    CHECK(errors.empty());
    CHECK(confirm_calls == 0);
    CHECK(ops->start_requests.empty());
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "A printer that becomes busy before the final print command stops the print",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    on_confirm = [this]() { refusal = PrintStatusInPrinting; };
    const size_t index = index_of("Cube.gcode");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    CHECK(confirm_calls == 1);
    CHECK(ops->start_requests.empty());
    REQUIRE(refusals.size() == 1);
    CHECK(refusals[0] == PrintStatusInPrinting);
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "A failed start reports and clears the active request",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    ops->start_result = -1;
    const size_t index = index_of("Cube.gcode");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    REQUIRE(ops->start_requests.size() == 1);
    REQUIRE(errors.size() == 1);
    CHECK(errors[0].first == StoredPrintError::StartFailed);
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "An archive result invalidated before delivery does not reach the plater",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    ops->actions.stored_print = StoredPrintMode::ModelArchive;
    ops->archive_defer        = true;
    fs->UpdateDeviceState();
    relist();
    const size_t index = index_of("Vase.gcode.3mf");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    CHECK(begin_archive_calls == 1);
    REQUIRE(ops->archive_requests.size() == 1);
    ++generation;
    deliver_archive(0, "archive-bytes");

    CHECK(deliver_calls == 0);
    CHECK(end_archive_calls == 1);
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "An archive model starts through read capability without metadata or download permission",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    ops->capabilities.metadata          = false;
    ops->capabilities.read              = true;
    ops->actions.stored_print           = StoredPrintMode::ModelArchive;
    ops->actions.allow_model_download   = false;
    ops->actions.allow_all_listed_models = true;
    ops->archive_defer                  = true;
    ops->entries                        = {entry("model.3mf", 2000, 1700000100)};
    fs->UpdateDeviceState();
    relist();
    const size_t index = index_of("model.3mf");
    REQUIRE(index != size_t(-1));
    CHECK_FALSE(fs->GetStorageCapabilities().model_download);

    core->Start(index);
    CHECK(begin_archive_calls == 1);
    REQUIRE(ops->archive_requests.size() == 1);
    CHECK(ops->archive_requests[0].file.value == "model.3mf");
    deliver_archive(0, "archive-bytes");

    CHECK(ops->metadata_calls.empty());
    CHECK(deliver_calls == 1);
    CHECK(delivered_data == "archive-bytes");
    CHECK(delivered_name == "model.3mf");
    CHECK(delivered_path == "model.3mf");
    CHECK(end_archive_calls == 1);
    REQUIRE(revalidate_results.size() == 1);
    CHECK(revalidate_results[0]);
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "An archive target change before the plater revalidation stops the plater update",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    ops->actions.stored_print = StoredPrintMode::ModelArchive;
    ops->archive_defer        = true;
    fs->UpdateDeviceState();
    relist();
    on_deliver = [this](const std::function<bool()>& revalidate) {
        revalidate_results.push_back(revalidate());
        ++generation;
        revalidate_results.push_back(revalidate());
    };
    const size_t index = index_of("Vase.gcode.3mf");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    REQUIRE(ops->archive_requests.size() == 1);
    deliver_archive(0, "archive-bytes");

    CHECK(deliver_calls == 1);
    REQUIRE(revalidate_results.size() == 2);
    CHECK(revalidate_results[0]);
    CHECK_FALSE(revalidate_results[1]);
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "Cancelling the archive progress dialog aborts before fetching",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    ops->actions.stored_print = StoredPrintMode::ModelArchive;
    fs->UpdateDeviceState();
    relist();
    archive_keep = false;
    const size_t index = index_of("Vase.gcode.3mf");
    REQUIRE(index != size_t(-1));

    core->Start(index);
    CHECK(begin_archive_calls == 1);
    CHECK(ops->archive_requests.empty());
    CHECK(end_archive_calls == 1);
    CHECK(deliver_calls == 0);
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "An old archive cancel callback cannot cancel a newer fetch",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    ops->actions.stored_print = StoredPrintMode::ModelArchive;
    ops->archive_defer = true;
    fs->UpdateDeviceState();
    relist();
    const size_t index = index_of("Vase.gcode.3mf");
    REQUIRE(index != size_t(-1));
    core->Start(index);
    REQUIRE(archive_cancel);
    auto stale_cancel = archive_cancel;
    deliver_archive(0, "first");
    REQUIRE_FALSE(core->IsActive());

    core->Start(index);
    REQUIRE(core->IsActive());
    stale_cancel();
    pump_events();
    deliver_archive(0, "second");
    CHECK(deliver_calls == 2);
    CHECK(delivered_data == "second");
    CHECK_FALSE(core->IsActive());
}

TEST_CASE_METHOD(StoredPrintRig, "Reattaching storage rejects old print and delete identities",
                 "[StoredPrintWorkflow][RequiresDisplay]")
{
    ops->metadata_defer = true;
    ops->metadata.plates = {1};
    const size_t index = index_of("Vase.gcode.3mf");
    REQUIRE(index != size_t(-1));
    const auto old_files = fs->CaptureFiles(index);
    REQUIRE(old_files.size() == 1);
    core->Start(index);
    REQUIRE(ops->pending_metadata);
    auto stale = std::move(ops->pending_metadata);

    fs->Detach();
    fs->Attach(dev_id, ops);
    connect_and_list();
    REQUIRE(index_of("Vase.gcode.3mf") != size_t(-1));
    CHECK_FALSE(fs->ResolveFile(old_files.front()).has_value());
    CHECK_FALSE(fs->DeleteFiles(old_files));
    stale(0, ops->metadata);
    CHECK(ops->start_requests.empty());
    CHECK(confirm_calls == 0);
    CHECK_FALSE(core->IsActive());
}
