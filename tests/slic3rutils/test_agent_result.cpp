#include <catch2/catch_all.hpp>

#include <string>
#include <utility>
#include <vector>

#include "slic3r/GUI/Jobs/JobErrorText.hpp"
#include "slic3r/Utils/AgentResult.hpp"
#include "slic3r/Utils/NetworkTypes.hpp"
#include "slic3r/Utils/bambu_networking.hpp"

using namespace Slic3r;
using Slic3r::GUI::job_error_text;
using Slic3r::GUI::JobTextKind;
using Slic3r::GUI::reported_error_text;

static std::string print_text(int code, bool through_orca_cloud = false)
{
    return job_error_text(agent_result_from_code(code), JobTextKind::Print, through_orca_cloud);
}

static bool says(const std::string& text, const char* words) { return text.find(words) != std::string::npos; }

TEST_CASE("Every code of a print job has a meaning", "[AgentResult]")
{
    const auto [error, codes] = GENERATE(table<AgentError, std::vector<int>>({
        {AgentError::Cancelled, {-18}},
        {AgentError::FileNotFound, {-14, -2100, -3070}},
        {AgentError::FileTooLarge, {-15, -2040, -3090, -4010, -7050}},
        {AgentError::FileCheckFailed, {-16, -2020, -3020}},
        {AgentError::UploadFailed, {-20, -2030, -2110, -2130, -3030, -3100}},
        {AgentError::FtpUploadFailed, {-4020, -5010}},
        {AgentError::UploadTimeout, {-2060, -3050}},
        {AgentError::Timeout, {-17}},
        {AgentError::StartFailed, {-4030}},
        {AgentError::CloudRequestFailed, {-2010, -2050, -2070, -2080, -2090, -2120, -2140, -3010, -3040, -3060, -3080, -3110, -3120}},
        {AgentError::PrinterNotReady, {-3140}},
        {AgentError::NoPrinterReply, {-3130}},
        {AgentError::PrinterUnreachable, {-2, -6010}},
        {AgentError::ServerUnreachable, {-6020}},
        {AgentError::NotSupported, {-7010}},
        {AgentError::CapabilityMissing, {-7020}},
        {AgentError::AccessDenied, {-7030}},
        {AgentError::PrinterBusy, {-7040}},
        {AgentError::StorageFull, {-7060}},
        {AgentError::RateLimited, {-7070}},
        {AgentError::TemporarilyUnavailable, {-7080}},
        {AgentError::UploadConflict, {-7090}},
        {AgentError::UploadRejected, {-7100}},
        {AgentError::RequestRejected, {-7110}},
        {AgentError::CloudFetchFailed, {-7120}},
        {AgentError::CloudFetchTimeout, {-7130}},
        {AgentError::PrinterUpdateRequired, {-7140}},
    }));
    for (const int code : codes) {
        CAPTURE(code);
        const AgentResult result = agent_result_from_code(code);
        CHECK(result.error == error);
        CHECK(result.native_code == code);
    }
}

TEST_CASE("A code without a meaning is an unknown error that keeps its number", "[AgentResult]")
{
    CHECK(agent_result_from_code(0).ok());
    CHECK(agent_result_from_code(1).ok());
    const AgentResult result = agent_result_from_code(-7033);
    CHECK(result.error == AgentError::Unknown);
    CHECK(result.native_code == -7033);
}

TEST_CASE("An error the agent reports through its callback stays with the result", "[AgentResult]")
{
    std::vector<JobProgress> progress;
    const JobProgressFn      on_progress = [&progress](const JobProgress& update) { progress.push_back(update); };

    SECTION("beside the code it returns") {
        const AgentResult result = run_reporting_job(on_progress, [](OnUpdateStatusFn update) {
            update(PrintingStageUpload, 40, "4 MB");
            update(PrintingStageERROR, -2110, "the bucket is gone");
            return -20;
        });
        CHECK(result.native_code == -20);
        REQUIRE(result.reported.has_value());
        CHECK(result.reported->code == -2110);
        CHECK(result.reported->message == "the bucket is gone");
        REQUIRE(progress.size() == 1);
        CHECK(progress[0].stage == JobStage::Upload);
        CHECK(progress[0].percent == 40);
        CHECK(progress[0].message == "4 MB");
    }
    SECTION("on a job that succeeds") {
        const AgentResult result = run_reporting_job(on_progress, [](OnUpdateStatusFn update) {
            update(PrintingStageRecord, -2120, "no record");
            return 0;
        });
        CHECK(result.ok());
        REQUIRE(result.reported.has_value());
        CHECK(result.reported->code == -2120);
        CHECK(progress.empty());
    }
    SECTION("while the limit of printers is still told") {
        const AgentResult result = run_reporting_job(on_progress, [](OnUpdateStatusFn update) {
            update(PrintingStageLimit, -1, "");
            return -1;
        });
        CHECK_FALSE(result.ok());
        REQUIRE(progress.size() == 1);
        CHECK(progress[0].stage == JobStage::Limit);
    }
    SECTION("and nobody is asked for progress without a listener") {
        const AgentResult result = run_reporting_job({}, [](OnUpdateStatusFn update) { return update ? -1 : 0; });
        CHECK(result.ok());
        CHECK_FALSE(result.reported.has_value());
    }
}

TEST_CASE("The text of a failed job names its cause", "[AgentResult]")
{
    CHECK(says(print_text(BAMBU_NETWORK_ERR_PRINT_LP_FILE_OVER_SIZE), "exceeds the maximum allowable size"));
    CHECK(says(print_text(ORCA_NETWORK_ERR_UPLOAD_TOO_LARGE), "too large"));
    CHECK(says(print_text(ORCA_NETWORK_ERR_UPLOAD_ACCESS_CODE), "access code"));
    for (const int code : {-20, -2030, -2110, -2130, -3030, -3100}) {
        CAPTURE(code);
        CHECK(says(print_text(code), "upload failed"));
        CHECK(says(reported_error_text({code, ""}), "upload failed"));
    }

    // Only an upload that is known to go over FTP mentions it.
    CHECK(says(print_text(BAMBU_NETWORK_ERR_PRINT_LP_UPLOAD_FTP_FAILED), "ftp"));
    const std::string http_upload = job_error_text({AgentError::UploadFailed, BAMBU_NETWORK_ERR_PRINT_LP_UPLOAD_FTP_FAILED}, JobTextKind::Print, false);
    CHECK_FALSE(says(http_upload, "ftp"));
    CHECK(says(http_upload, "upload failed"));

    // Codes that any request can return say no more than that the job failed.
    for (const int code : {-1, -14, -15, -16, -17, -7033}) {
        CAPTURE(code);
        CHECK(says(print_text(code), "Failed to send the print job"));
    }
    CHECK(says(print_text(BAMBU_NETWORK_ERR_FILE_OVER_SIZE, true), "200 MiB"));
}

TEST_CASE("The text of a failed start depends on what the job did before it", "[AgentResult]")
{
    const AgentResult start = agent_result_from_code(BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED);
    CHECK(says(job_error_text(start, JobTextKind::Print, false), "The file was uploaded"));
    CHECK(job_error_text(start, JobTextKind::PrintStored, false) == "The print could not be started.");
    CHECK(says(job_error_text(start, JobTextKind::Send, false), "Failed to send the print job"));
}
