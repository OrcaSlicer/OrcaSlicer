#include <catch2/catch_test_macros.hpp>

#include "slic3r/GUI/Jobs/BoostThreadWorker.hpp"
#include "slic3r/GUI/Jobs/Job.hpp"
#include "slic3r/GUI/Jobs/ProgressIndicator.hpp"

#include <wx/string.h>

#include <exception>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

// Stands for the status bar of a send dialog. It keeps each call with the thread that made it.
class RecordingIndicator : public ProgressIndicator
{
public:
    struct Call
    {
        std::string     what;
        std::thread::id thread;
    };
    std::vector<Call> calls;

    void clear_percent() override { record("clear_percent"); }
    void show_error_info(wxString msg, int code, wxString description, wxString extra) override
    {
        record("error " + std::string(msg.utf8_str()) + " " + std::to_string(code) + " " + std::string(description.utf8_str()) + " " +
               std::string(extra.utf8_str()));
    }
    void set_range(int) override {}
    void set_cancel_callback(CancelFn) override {}
    void set_progress(int percent) override { record("progress " + std::to_string(percent)); }
    void set_status_text(const char* text) override { record(std::string("status ") + text); }
    int  get_range() const override { return 100; }

private:
    void record(std::string what) { calls.push_back({std::move(what), std::this_thread::get_id()}); }
};

// What a send job reports when it is refused at the end of the upload.
class RefusedJob : public Job
{
public:
    void process(Ctl& ctl) override
    {
        ctl.update_status(99, "sending");
        ctl.clear_percent();
        ctl.show_error_info("refusé", 7, "reason", "detail");
        ctl.update_status(0, "closed");
    }
    void finalize(bool, std::exception_ptr&) override {}
};

} // namespace

TEST_CASE("A job's error reaches the progress indicator on the main thread, in order with its status", "[JobWorker]")
{
    auto              indicator = std::make_shared<RecordingIndicator>();
    BoostThreadWorker worker{indicator, "test_worker"};

    REQUIRE(worker.push(std::make_shared<RefusedJob>()));
    REQUIRE(worker.wait_for_current_job(10000));

    std::vector<std::string> order;
    for (const RecordingIndicator::Call& call : indicator->calls) {
        order.push_back(call.what);
        CHECK(call.thread == std::this_thread::get_id());
    }
    CHECK(order == std::vector<std::string>{"progress 99", "status sending", "clear_percent", "error refusé 7 reason detail",
                                            "progress 0", "status closed"});
}
