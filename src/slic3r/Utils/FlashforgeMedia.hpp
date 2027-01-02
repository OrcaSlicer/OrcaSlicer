#ifndef slic3r_FlashforgeMedia_hpp_
#define slic3r_FlashforgeMedia_hpp_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

namespace Slic3r {
namespace GUI { namespace Mcp { class MkvWriter; } }

namespace FlashforgeMedia {

using Frame = std::shared_ptr<const std::string>; // one JPEG image

// Dashboard settings kept in <data_dir>/flashforge_device.json.
struct Settings
{
    std::string save_dir;                     // UTF-8, empty until the user picks one
    std::string timelapse_dir;                // empty: same as save_dir
    std::string name_template = "{type}_{job}_{date}"; // tokens: {type} {job} {printer} {date}

    // Manual / automatic camera recording
    int  record_fps   = 0;     // 0: every camera frame; else at most this many per second
    bool auto_record  = false; // record each whole print automatically

    // Timelapse
    bool        timelapse        = false;
    std::string timelapse_mode   = "layer"; // "layer" or "interval"
    int         timelapse_interval_s = 10;
    int         timelapse_fps    = 30;
    double      timelapse_hold_s = 1.0;     // repeat the last frame at the end

    // Safety
    double min_free_gb = 2.0; // refuse / stop recording below this much free space

    // MP4 conversion with ffmpeg after a recording or timelapse closes
    bool        convert_mp4 = false;
    std::string mp4_codec   = "h264"; // h264 | h265
    int         mp4_crf     = 23;
    bool        keep_mkv    = true;
    std::string ffmpeg_path;          // empty: ORCA_FFMPEG / PATH

    // Printing
    bool level_before_print = false; // needs the 8898 local API (serial + check code)

    // Printer alerts (filament runout and other printer errors, a print that stops making progress)
    bool alert_popup     = true; // Orca popup when an alert starts
    int  alert_stall_min = 15;   // warn after this many minutes without layer/progress change; 0: off

    std::string dir_for_timelapse() const { return timelapse_dir.empty() ? save_dir : timelapse_dir; }
};
Settings       load_settings();
bool           save_settings(const Settings &settings, std::string &err);
nlohmann::json settings_to_json(const Settings &settings);
// Apply the known keys of `j` onto `settings` (validated, clamped).
void           settings_from_json(const nlohmann::json &j, Settings &settings);

// File name (without extension) from the settings' template.
std::string expand_name(const Settings &settings, const std::string &type, const std::string &job_file,
                        const std::string &printer_name);
// Strip storage prefix and print-file extensions: "/data/Part_PLA_1h2m.gcode.3mf" -> "Part_PLA_1h2m".
std::string job_stem(std::string file);
// Free space on the drive holding dir, in GB (negative if unknown).
double free_gb(const std::string &dir_utf8);

// ffmpeg used for MP4 conversion: {found, path, error}.
nlohmann::json ffmpeg_info(const Settings &settings);
// Convert a closed MKV to MP4 in the background (no-op unless settings.convert_mp4).
void           convert_async(const std::string &mkv_utf8, const Settings &settings);
nlohmann::json conversion_status();

// Width/height from a JPEG's SOF marker; false if not found.
bool jpeg_size(const std::string &jpeg, int &width, int &height);

// "<dir>/<name><ext>" with characters Windows refuses replaced, "_2", "_3"... if taken; creates dir.
// Fails when the drive has less than min_free_gb free.
std::string make_output_path(const std::string &dir_utf8, const std::string &name, const std::string &ext, double min_free_gb,
                             std::string &err);

// One upstream connection to the printer's MJPEG stream (http://host:8080/?action=stream), shared by
// every viewer, the recorder and the timelapse. Adventurer cameras serve very few clients, so the
// dashboard must never open its own second connection. The reader runs while anyone wants frames and
// stops a few seconds after the last viewer goes away.
class CameraHub
{
public:
    static CameraHub &instance();

    void set_host(const std::string &host);

    // Viewers: wait for a frame newer than `seq` (updates seq). False on timeout.
    bool wait_frame(uint64_t &seq, Frame &out, int timeout_ms);
    // Latest frame no older than max_age_ms, waiting up to wait_ms for one.
    Frame latest(int max_age_ms, int wait_ms);

    // Long-lived users (recorder, timelapse) keep the stream open between frames.
    void hold();
    void unhold();

    nlohmann::json status();
    void           shutdown();

private:
    CameraHub() = default;
    ~CameraHub();
    void touch();
    void ensure_running_locked();
    void run();

    std::mutex              m_mutex;
    std::condition_variable m_cv;
    std::thread             m_thread;
    bool                    m_running   = false;
    bool                    m_stop      = false;
    int                     m_holds     = 0;
    std::string             m_host;
    Frame                   m_frame;
    uint64_t                m_seq       = 0;
    std::chrono::steady_clock::time_point m_frame_time{};
    std::chrono::steady_clock::time_point m_last_demand{};
    std::string             m_error;
    bool                    m_connected = false;
    double                  m_fps       = 0.0;
};

// Manual camera recording to MKV (MJPEG, real timestamps).
class Recorder
{
public:
    static Recorder &instance();
    bool           start(const Settings &settings, const std::string &name, bool automatic, std::string &out_path, std::string &err);
    bool           stop(std::string &out_path, std::string &err);
    bool           active() const { return m_active.load(); }
    bool           automatic() const { return m_automatic.load(); }
    // Printer stopped on an alert (filament runout, error, pause, no progress): stop writing frames,
    // keep the file open, and continue it without the gap when the print moves again.
    void           set_hold(bool held, const std::string &reason);
    nlohmann::json status();
    void           shutdown();

private:
    Recorder() = default;
    ~Recorder();
    void run();

    std::atomic<bool>                          m_held{false};
    std::atomic<int64_t>                       m_paused_ms{0}; // total held time, cut from the timestamps
    std::chrono::steady_clock::time_point      m_hold_began{};
    std::string                                m_hold_reason;

    std::mutex                                 m_mutex;
    std::thread                                m_thread;
    std::atomic<bool>                          m_active{false};
    std::atomic<bool>                          m_stop{false};
    std::atomic<bool>                          m_automatic{false};
    Settings                                   m_settings;
    std::string                                m_path;
    std::string                                m_error;
    std::atomic<uint64_t>                      m_frames{0};
    std::chrono::steady_clock::time_point      m_started{};
};

// One frame per layer while a print runs; closes the file when the job ends.
class Timelapse
{
public:
    static Timelapse &instance();
    // Feed the latest printer state. machine_status = M119 MachineStatus, layer from M27 (0 if unknown).
    // held: the printer is stopped on an alert; no frames until it moves again (same file).
    void           update(const std::string &machine_status, const std::string &current_file, int layer, int layer_total,
                          const Settings &settings, const std::string &printer_name, bool held = false,
                          const std::string &hold_reason = {});
    nlohmann::json status();
    void           shutdown();

private:
    Timelapse() = default;
    ~Timelapse();
    bool open_locked(const Settings &settings, const std::string &job, const std::string &printer_name, std::string &err);
    void add_frame_locked(bool hold_frame);
    void close_locked();

    std::mutex                                 m_mutex;
    std::unique_ptr<GUI::Mcp::MkvWriter>       m_writer;
    std::string                                m_path;
    std::string                                m_job;
    std::string                                m_error;
    int                                        m_last_layer = -1;
    uint64_t                                   m_frames     = 0;
    bool                                       m_holding    = false;
    bool                                       m_held       = false; // printer stopped on an alert
    std::string                                m_hold_reason;
    Settings                                   m_settings; // as when this timelapse started
    std::chrono::steady_clock::time_point      m_last_capture{};
};

// Times each print OrcaSlicer sees and keeps a log in <data_dir>/flashforge_print_log.json.
// The legacy console reports progress and layers but no elapsed time, so the clock starts when
// a job is first seen. start_known is true only if that was at its very beginning; only such
// completed jobs count as a "known real print time" for the file.
class PrintLog
{
public:
    static PrintLog &instance();
    // held_since: epoch seconds since the printer has been stopped on an alert (0: no alert);
    // that time is counted as paused, and the reason is kept in the job's "holds".
    void           observe(const nlohmann::json &status, const nlohmann::json &progress, int64_t held_since = 0,
                           const std::string &hold_reason = {});
    nlohmann::json job_json();               // the running job, or null
    nlohmann::json log_json(int limit = 200); // {jobs: newest first, known: {file: {...}}}

private:
    PrintLog();
    void load_locked();
    void save_locked();

    std::mutex     m_mutex;
    nlohmann::json m_jobs = nlohmann::json::array();
    nlohmann::json m_active; // null when idle
    bool           m_loaded = false;
};

} // namespace FlashforgeMedia
} // namespace Slic3r

#endif
