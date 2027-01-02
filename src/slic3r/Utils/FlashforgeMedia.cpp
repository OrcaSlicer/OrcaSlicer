#include "FlashforgeMedia.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <exception>
#include <ios>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/write.hpp>
#include <boost/filesystem.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/convert.hpp>
#include <boost/nowide/fstream.hpp>

#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/Mcp/MkvWriter.hpp"
#include "slic3r/GUI/Mcp/VideoEncode.hpp"

namespace fs = boost::filesystem;
using json   = nlohmann::json;
using tcp    = boost::asio::ip::tcp;
using clk    = std::chrono::steady_clock;

namespace Slic3r {
namespace FlashforgeMedia {

namespace {

constexpr int    kViewerLingerMs   = 6000;  // keep the stream this long after the last viewer request
constexpr size_t kMaxStreamBuffer  = 8u << 20;

fs::path utf8_path(const std::string &s)
{
#ifdef _WIN32
    return fs::path(boost::nowide::widen(s));
#else
    return fs::path(s);
#endif
}

std::string path_utf8(const fs::path &p)
{
#ifdef _WIN32
    return boost::nowide::narrow(p.wstring());
#else
    return p.string();
#endif
}

fs::path settings_file() { return utf8_path(data_dir()) / "flashforge_device.json"; }

std::string sanitize_stem(std::string s)
{
    for (char &c : s) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 32 || std::strchr("<>:\"/\\|?*", c) != nullptr)
            c = '_';
    }
    while (!s.empty() && (s.back() == '.' || s.back() == ' '))
        s.pop_back();
    if (s.size() > 80)
        s.resize(80);
    return s.empty() ? std::string("camera") : s;
}

std::string timestamp()
{
    std::time_t t = std::time(nullptr);
    std::tm     tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", &tm);
    return buf;
}

} // namespace

std::string job_stem(std::string file)
{
    const auto slash = file.find_last_of("/\\");
    if (slash != std::string::npos)
        file = file.substr(slash + 1);
    for (const char *ext : {".3mf", ".gcode", ".gx", ".g"}) {
        if (boost::algorithm::iends_with(file, ext))
            file.resize(file.size() - std::strlen(ext));
    }
    return file;
}

double free_gb(const std::string &dir_utf8)
{
    if (dir_utf8.empty())
        return -1.0;
    boost::system::error_code ec;
    fs::path p = utf8_path(dir_utf8);
    // Walk up to an existing folder (the save folder may not exist yet).
    while (!p.empty() && !fs::exists(p, ec))
        p = p.parent_path();
    if (p.empty())
        return -1.0;
    const auto info = fs::space(p, ec);
    return ec ? -1.0 : double(info.available) / (1024.0 * 1024.0 * 1024.0);
}

std::string expand_name(const Settings &settings, const std::string &type, const std::string &job_file,
                        const std::string &printer_name)
{
    std::string out  = settings.name_template.empty() ? std::string("{type}_{job}_{date}") : settings.name_template;
    std::string job  = job_stem(job_file);
    auto        put  = [&out](const std::string &token, const std::string &value) {
        for (std::size_t pos; (pos = out.find(token)) != std::string::npos;)
            out.replace(pos, token.size(), value);
    };
    put("{type}", type);
    put("{job}", job.empty() ? std::string("camera") : job);
    put("{printer}", printer_name.empty() ? std::string("Flashforge") : printer_name);
    put("{date}", timestamp());
    // Collapse separators left by empty tokens.
    for (std::size_t pos; (pos = out.find("__")) != std::string::npos;)
        out.erase(pos, 1);
    while (!out.empty() && (out.front() == '_' || out.front() == '-'))
        out.erase(out.begin());
    while (!out.empty() && (out.back() == '_' || out.back() == '-'))
        out.pop_back();
    return out;
}

// ---------------------------------------------------------------- settings / paths

json settings_to_json(const Settings &s)
{
    return json{{"save_dir", s.save_dir},
                {"timelapse_dir", s.timelapse_dir},
                {"name_template", s.name_template},
                {"record_fps", s.record_fps},
                {"auto_record", s.auto_record},
                {"timelapse", s.timelapse},
                {"timelapse_mode", s.timelapse_mode},
                {"timelapse_interval_s", s.timelapse_interval_s},
                {"timelapse_fps", s.timelapse_fps},
                {"timelapse_hold_s", s.timelapse_hold_s},
                {"min_free_gb", s.min_free_gb},
                {"convert_mp4", s.convert_mp4},
                {"mp4_codec", s.mp4_codec},
                {"mp4_crf", s.mp4_crf},
                {"keep_mkv", s.keep_mkv},
                {"ffmpeg_path", s.ffmpeg_path},
                {"level_before_print", s.level_before_print},
                {"alert_popup", s.alert_popup},
                {"alert_stall_min", s.alert_stall_min}};
}

void settings_from_json(const json &j, Settings &s)
{
    if (!j.is_object())
        return;
    auto str = [&j](const char *k, std::string &v) {
        if (j.contains(k) && j[k].is_string())
            v = j[k].get<std::string>();
    };
    auto boolean = [&j](const char *k, bool &v) {
        if (j.contains(k) && j[k].is_boolean())
            v = j[k].get<bool>();
    };
    auto integer = [&j](const char *k, int &v, int lo, int hi) {
        if (j.contains(k) && j[k].is_number())
            v = std::clamp(int(std::lround(j[k].get<double>())), lo, hi);
    };
    auto real = [&j](const char *k, double &v, double lo, double hi) {
        if (j.contains(k) && j[k].is_number())
            v = std::clamp(j[k].get<double>(), lo, hi);
    };
    str("save_dir", s.save_dir);
    str("timelapse_dir", s.timelapse_dir);
    str("name_template", s.name_template);
    if (s.name_template.empty())
        s.name_template = "{type}_{job}_{date}";
    integer("record_fps", s.record_fps, 0, 30);
    boolean("auto_record", s.auto_record);
    boolean("timelapse", s.timelapse);
    str("timelapse_mode", s.timelapse_mode);
    if (s.timelapse_mode != "interval")
        s.timelapse_mode = "layer";
    integer("timelapse_interval_s", s.timelapse_interval_s, 2, 3600);
    integer("timelapse_fps", s.timelapse_fps, 1, 60);
    real("timelapse_hold_s", s.timelapse_hold_s, 0.0, 10.0);
    real("min_free_gb", s.min_free_gb, 0.0, 1000.0);
    boolean("convert_mp4", s.convert_mp4);
    str("mp4_codec", s.mp4_codec);
    if (s.mp4_codec != "h265")
        s.mp4_codec = "h264";
    integer("mp4_crf", s.mp4_crf, 10, 40);
    boolean("keep_mkv", s.keep_mkv);
    str("ffmpeg_path", s.ffmpeg_path);
    boolean("level_before_print", s.level_before_print);
    boolean("alert_popup", s.alert_popup);
    integer("alert_stall_min", s.alert_stall_min, 0, 24 * 60);
}

Settings load_settings()
{
    Settings s;
    try {
        boost::nowide::ifstream in(path_utf8(settings_file()).c_str());
        if (!in)
            return s;
        settings_from_json(json::parse(in, nullptr, false), s);
    } catch (...) {
    }
    return s;
}

bool save_settings(const Settings &settings, std::string &err)
{
    try {
        json j = settings_to_json(settings);
        boost::nowide::ofstream out(path_utf8(settings_file()).c_str(), std::ios::binary | std::ios::trunc);
        if (!out) {
            err = "cannot write " + path_utf8(settings_file());
            return false;
        }
        out << j.dump(2);
        return true;
    } catch (const std::exception &ex) {
        err = ex.what();
        return false;
    }
}

std::string make_output_path(const std::string &dir_utf8, const std::string &name, const std::string &ext, double min_free_gb,
                             std::string &err)
{
    if (dir_utf8.empty()) {
        err = "No save folder set";
        return {};
    }
    try {
        const fs::path dir = utf8_path(dir_utf8);
        boost::system::error_code ec;
        fs::create_directories(dir, ec);
        if (!fs::is_directory(dir)) {
            err = "Save folder is not available: " + dir_utf8;
            return {};
        }
        if (const double gb = free_gb(dir_utf8); gb >= 0.0 && gb < min_free_gb) {
            char buf[160];
            std::snprintf(buf, sizeof(buf), "Only %.1f GB free on the save drive (minimum %.1f GB in settings)", gb, min_free_gb);
            err = buf;
            return {};
        }
        const std::string base = sanitize_stem(name);
        fs::path          out  = dir / utf8_path(base + ext);
        for (int i = 2; fs::exists(out) && i < 100; ++i)
            out = dir / utf8_path(base + "_" + std::to_string(i) + ext);
        return path_utf8(out);
    } catch (const std::exception &ex) {
        err = ex.what();
        return {};
    }
}

bool jpeg_size(const std::string &jpeg, int &width, int &height)
{
    const auto *d = reinterpret_cast<const unsigned char *>(jpeg.data());
    const size_t n = jpeg.size();
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8)
        return false;
    size_t i = 2;
    while (i + 9 < n) {
        if (d[i] != 0xFF) {
            ++i;
            continue;
        }
        const unsigned char m = d[i + 1];
        if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) {
            i += 2;
            continue;
        }
        const size_t len = (size_t(d[i + 2]) << 8) | d[i + 3];
        // SOF0..SOF15 except DHT (C4), JPG (C8), DAC (CC)
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            height = (int(d[i + 5]) << 8) | d[i + 6];
            width  = (int(d[i + 7]) << 8) | d[i + 8];
            return width > 0 && height > 0;
        }
        if (m == 0xDA) // start of scan without a SOF: give up
            return false;
        i += 2 + len;
    }
    return false;
}

// ---------------------------------------------------------------- camera hub

CameraHub &CameraHub::instance()
{
    // Never destroyed: the recorder and timelapse may still call in during static destruction.
    static CameraHub *hub = new CameraHub();
    return *hub;
}

CameraHub::~CameraHub() { shutdown(); }

void CameraHub::set_host(const std::string &host)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (host != m_host) {
        m_host  = host;
        m_frame.reset();
        m_error.clear();
    }
}

void CameraHub::touch()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_last_demand = clk::now();
    ensure_running_locked();
}

void CameraHub::hold()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ++m_holds;
    m_last_demand = clk::now();
    ensure_running_locked();
}

void CameraHub::unhold()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_holds > 0)
        --m_holds;
    m_last_demand = clk::now();
}

void CameraHub::ensure_running_locked()
{
    if (m_running || m_stop)
        return;
    // A previous reader has already left its loop (it clears m_running under this mutex last).
    if (m_thread.joinable())
        m_thread.join();
    m_running = true;
    m_thread  = std::thread([this] { run(); });
}

bool CameraHub::wait_frame(uint64_t &seq, Frame &out, int timeout_ms)
{
    touch();
    std::unique_lock<std::mutex> lock(m_mutex);
    const bool got = m_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                   [&] { return m_stop || (m_frame && m_seq != seq); });
    if (!got || m_stop || !m_frame)
        return false;
    seq = m_seq;
    out = m_frame;
    m_last_demand = clk::now();
    return true;
}

Frame CameraHub::latest(int max_age_ms, int wait_ms)
{
    touch();
    std::unique_lock<std::mutex> lock(m_mutex);
    auto fresh = [&] {
        return m_frame && clk::now() - m_frame_time <= std::chrono::milliseconds(max_age_ms);
    };
    if (!fresh())
        m_cv.wait_for(lock, std::chrono::milliseconds(wait_ms), [&] { return m_stop || fresh(); });
    return fresh() ? m_frame : Frame();
}

json CameraHub::status()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return json{{"running", m_running}, {"connected", m_connected}, {"fps", std::round(m_fps * 10.0) / 10.0},
                {"error", m_error}, {"holds", m_holds}};
}

void CameraHub::shutdown()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stop = true;
    }
    m_cv.notify_all();
    // Do not join: a reader stuck in connect() to an unreachable printer would hold up app exit.
    // The hub is never destroyed, so a detached reader cannot touch freed memory.
    if (m_thread.joinable())
        m_thread.detach();
}

void CameraHub::run()
{
    auto wanted = [this](std::string &host) {
        std::lock_guard<std::mutex> lock(m_mutex);
        const bool demand = m_holds > 0 || clk::now() - m_last_demand < std::chrono::milliseconds(kViewerLingerMs);
        if (m_stop || !demand) {
            m_running   = false;
            m_connected = false;
            return false;
        }
        host = m_host;
        return true;
    };

    std::string host;
    while (wanted(host)) {
        if (host.empty()) {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait_for(lock, std::chrono::milliseconds(500), [&] { return m_stop; });
            continue;
        }
        try {
            boost::asio::io_context io;
            tcp::socket             sock(io);
            tcp::resolver           resolver(io);
            boost::system::error_code ec;
            const auto endpoints = resolver.resolve(host, "8080", ec);
            if (ec)
                throw std::runtime_error("camera resolve: " + ec.message());
            boost::asio::connect(sock, endpoints, ec);
            if (ec)
                throw std::runtime_error("camera connect: " + ec.message());
            const std::string req = "GET /?action=stream HTTP/1.1\r\nHost: " + host +
                                    ":8080\r\nUser-Agent: OrcaSlicer-Flashforge\r\nConnection: close\r\n\r\n";
            boost::asio::write(sock, boost::asio::buffer(req), ec);
            if (ec)
                throw std::runtime_error("camera request: " + ec.message());
            sock.non_blocking(true);

            std::string             buf;
            std::array<char, 65536> chunk{};
            bool                    headers_done = false;
            auto                    last_data    = clk::now();
            auto                    fps_window   = clk::now();
            int                     fps_frames   = 0;

            while (wanted(host)) {
                const std::size_t n = sock.read_some(boost::asio::buffer(chunk), ec);
                if (ec == boost::asio::error::would_block) {
                    if (clk::now() - last_data > std::chrono::seconds(6))
                        throw std::runtime_error("camera stream stalled");
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    continue;
                }
                if (ec || n == 0)
                    throw std::runtime_error(ec ? "camera read: " + ec.message() : std::string("camera closed the stream"));
                last_data = clk::now();
                buf.append(chunk.data(), n);
                if (buf.size() > kMaxStreamBuffer)
                    buf.clear();

                if (!headers_done) {
                    const auto end = buf.find("\r\n\r\n");
                    if (end == std::string::npos)
                        continue;
                    const std::string status_line = buf.substr(0, buf.find("\r\n"));
                    if (status_line.find(" 200") == std::string::npos)
                        throw std::runtime_error("camera answered: " + status_line);
                    buf.erase(0, end + 4);
                    headers_done = true;
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_connected = true;
                    m_error.clear();
                }

                // Pull every complete JPEG out of the multipart body (SOI .. EOI).
                for (;;) {
                    const auto soi = buf.find("\xFF\xD8");
                    if (soi == std::string::npos) {
                        if (buf.size() > 1)
                            buf.erase(0, buf.size() - 1);
                        break;
                    }
                    // Prefer the part's Content-Length when the headers just before the image give one.
                    std::size_t eoi_end = std::string::npos;
                    const auto  hdr     = buf.rfind("Content-Length:", soi);
                    if (hdr != std::string::npos && soi - hdr < 256) {
                        try {
                            const std::size_t len = std::stoul(buf.substr(hdr + 15, 16));
                            if (len > 4 && soi + len <= buf.size())
                                eoi_end = soi + len;
                            else if (len > 4)
                                break; // wait for the rest
                        } catch (...) {
                        }
                    }
                    if (eoi_end == std::string::npos) {
                        const auto eoi = buf.find("\xFF\xD9", soi + 2);
                        if (eoi == std::string::npos)
                            break;
                        eoi_end = eoi + 2;
                    }
                    auto frame = std::make_shared<const std::string>(buf.substr(soi, eoi_end - soi));
                    buf.erase(0, eoi_end);

                    ++fps_frames;
                    const auto now = clk::now();
                    const double window = std::chrono::duration<double>(now - fps_window).count();
                    {
                        std::lock_guard<std::mutex> lock(m_mutex);
                        m_frame      = std::move(frame);
                        m_frame_time = now;
                        ++m_seq;
                        if (window >= 2.0) {
                            m_fps      = fps_frames / window;
                            fps_frames = 0;
                            fps_window = now;
                        }
                    }
                    m_cv.notify_all();
                }
            }
            boost::system::error_code ignored;
            sock.close(ignored);
        } catch (const std::exception &ex) {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_connected = false;
                m_error     = ex.what();
            }
            BOOST_LOG_TRIVIAL(info) << "[Flashforge camera] " << ex.what();
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait_for(lock, std::chrono::seconds(2), [&] { return m_stop; });
        }
    }
}

// ---------------------------------------------------------------- manual recording

Recorder &Recorder::instance()
{
    static Recorder *rec = new Recorder();
    return *rec;
}

Recorder::~Recorder() { shutdown(); }

bool Recorder::start(const Settings &settings, const std::string &name, bool automatic, std::string &out_path, std::string &err)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_active) {
        out_path = m_path;
        return true;
    }
    const std::string path = make_output_path(settings.save_dir, name, ".mkv", settings.min_free_gb, err);
    if (path.empty())
        return false;
    if (m_thread.joinable())
        m_thread.join();
    m_settings  = settings;
    m_automatic = automatic;
    m_path    = path;
    m_error.clear();
    m_frames  = 0;
    m_started = clk::now();
    m_paused_ms = 0;
    m_held      = false; // the alert monitor re-applies a hold on its next tick
    m_hold_reason.clear();
    m_stop    = false;
    m_active  = true;
    m_thread  = std::thread([this] { run(); });
    out_path  = path;
    return true;
}

bool Recorder::stop(std::string &out_path, std::string &err)
{
    std::thread t;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_active && !m_thread.joinable()) {
            err = "Not recording";
            return false;
        }
        m_stop = true;
        t      = std::move(m_thread);
    }
    if (t.joinable())
        t.join();
    std::lock_guard<std::mutex> lock(m_mutex);
    out_path = m_path;
    if (!m_error.empty())
        err = m_error;
    return m_error.empty();
}

void Recorder::set_hold(bool held, const std::string &reason)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (held == m_held.load()) {
        if (held)
            m_hold_reason = reason;
        return;
    }
    if (held) {
        m_hold_began  = clk::now();
        m_hold_reason = reason;
    } else {
        // Add the held time before releasing, so the writer's next timestamp already excludes it.
        m_paused_ms += std::chrono::duration_cast<std::chrono::milliseconds>(clk::now() - m_hold_began).count();
        m_hold_reason.clear();
    }
    m_held = held;
    if (m_active)
        BOOST_LOG_TRIVIAL(info) << "[Flashforge camera] recording " << (held ? "paused: " + reason : std::string("resumed"));
}

json Recorder::status()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    int64_t ms = 0;
    if (m_active) {
        ms = std::chrono::duration_cast<std::chrono::milliseconds>(clk::now() - m_started).count() - m_paused_ms.load();
        if (m_held)
            ms -= std::chrono::duration_cast<std::chrono::milliseconds>(clk::now() - m_hold_began).count();
    }
    return json{{"active", m_active.load()}, {"file", m_path}, {"frames", m_frames.load()},
                {"seconds", int(std::max<int64_t>(0, ms) / 1000)}, {"error", m_error},
                {"held", m_active && m_held.load()}, {"hold_reason", m_hold_reason}};
}

void Recorder::shutdown()
{
    std::string p, e;
    if (m_active)
        stop(p, e);
}

void Recorder::run()
{
    CameraHub &hub = CameraHub::instance();
    hub.hold();
    GUI::Mcp::MkvWriter writer;
    std::string         err;
    uint64_t            seq = 0;
    const auto          t0  = clk::now();
    int64_t             last_ms = 0;
    const int     fps_cap  = m_settings.record_fps;
    const int64_t min_gap  = fps_cap > 0 ? 1000 / fps_cap : 0;
    auto          next_disk_check = clk::now();
    while (!m_stop) {
        Frame f;
        if (!hub.wait_frame(seq, f, 1000) || !f)
            continue;
        if (m_held)
            continue; // printer stopped on an alert: nothing to film until it moves again
        // Held time is cut out, so the video continues straight on after a runout.
        int64_t ms = std::chrono::duration_cast<std::chrono::milliseconds>(clk::now() - t0).count() - m_paused_ms.load();
        if (writer.is_open() && ms <= last_ms)
            ms = last_ms + 1;
        if (writer.is_open() && min_gap > 0 && ms - last_ms < min_gap)
            continue;
        if (clk::now() >= next_disk_check) {
            next_disk_check = clk::now() + std::chrono::seconds(5);
            const double gb = free_gb(m_settings.save_dir);
            if (gb >= 0.0 && gb < m_settings.min_free_gb) {
                char buf[160];
                std::snprintf(buf, sizeof(buf), "Stopped: only %.1f GB left on the save drive", gb);
                err = buf;
                break;
            }
        }
        if (!writer.is_open()) {
            int w = 0, h = 0;
            if (!jpeg_size(*f, w, h))
                continue;
            if (!writer.open(m_path, w, h, 15.0, err))
                break;
        }
        if (!writer.add_frame(ms, reinterpret_cast<const unsigned char *>(f->data()), f->size(), err))
            break;
        last_ms = ms;
        ++m_frames;
    }
    if (writer.is_open()) {
        std::string cerr;
        writer.close(last_ms + 66, cerr);
        if (err.empty())
            err = cerr;
    } else if (err.empty() && m_frames == 0) {
        err = "No camera frames received";
    }
    hub.unhold();
    const bool have_file = m_frames > 0;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_error  = err;
    m_active = false;
    if (!err.empty())
        BOOST_LOG_TRIVIAL(warning) << "[Flashforge camera] recording: " << err;
    if (have_file)
        convert_async(m_path, m_settings);
}

// ---------------------------------------------------------------- timelapse

Timelapse &Timelapse::instance()
{
    static Timelapse *tl = new Timelapse();
    return *tl;
}

Timelapse::~Timelapse() { shutdown(); }

bool Timelapse::open_locked(const Settings &settings, const std::string &job, const std::string &printer_name, std::string &err)
{
    const std::string path = make_output_path(settings.dir_for_timelapse(), expand_name(settings, "timelapse", job, printer_name),
                                              ".mkv", settings.min_free_gb, err);
    if (path.empty())
        return false;
    m_settings   = settings;
    m_last_capture = {};
    m_path       = path;
    m_job        = job;
    m_frames     = 0;
    m_last_layer = -1;
    m_error.clear();
    if (!m_holding) {
        CameraHub::instance().hold();
        m_holding = true;
    }
    return true;
}

void Timelapse::add_frame_locked(bool hold_frame)
{
    Frame f = CameraHub::instance().latest(2000, 2500);
    if (!f) {
        m_error = "No camera frame for this layer";
        return;
    }
    std::string err;
    if (!m_writer) {
        int w = 0, h = 0;
        if (!jpeg_size(*f, w, h)) {
            m_error = "Camera frame is not a JPEG";
            return;
        }
        m_writer = std::make_unique<GUI::Mcp::MkvWriter>();
        if (!m_writer->open(m_path, w, h, double(m_settings.timelapse_fps), err)) {
            m_error = err;
            m_writer.reset();
            return;
        }
    }
    const int fps  = std::max(1, m_settings.timelapse_fps);
    const int reps = hold_frame ? std::max(0, int(std::lround(m_settings.timelapse_hold_s * fps))) : 1;
    for (int i = 0; i < reps; ++i) {
        const int64_t ms = int64_t(m_frames) * 1000 / fps;
        if (!m_writer->add_frame(ms, reinterpret_cast<const unsigned char *>(f->data()), f->size(), err)) {
            m_error = err;
            return;
        }
        ++m_frames;
    }
}

void Timelapse::close_locked()
{
    if (m_writer) {
        std::string err;
        m_writer->close(int64_t(m_frames) * 1000 / std::max(1, m_settings.timelapse_fps), err);
        if (!err.empty())
            m_error = err;
        BOOST_LOG_TRIVIAL(info) << "[Flashforge timelapse] saved " << m_frames << " frames to " << m_path;
        m_writer.reset();
        if (m_frames > 0)
            convert_async(m_path, m_settings);
    }
    if (m_holding) {
        CameraHub::instance().unhold();
        m_holding = false;
    }
    m_job.clear();
    m_last_layer = -1;
}

void Timelapse::update(const std::string &machine_status, const std::string &current_file, int layer, int /*layer_total*/,
                       const Settings &settings, const std::string &printer_name, bool held, const std::string &hold_reason)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (held != m_held && m_holding)
        BOOST_LOG_TRIVIAL(info) << "[Flashforge timelapse] " << (held ? "paused: " + hold_reason : std::string("resumed"));
    m_held        = held;
    m_hold_reason = held ? hold_reason : std::string();
    const bool completed = boost::algorithm::icontains(machine_status, "COMPLETE");
    const bool printing  = !completed && boost::algorithm::icontains(machine_status, "BUILDING");
    const bool paused    = boost::algorithm::icontains(machine_status, "PAUSE");
    const bool in_job    = printing || paused;

    if (!settings.timelapse) {
        if (m_holding || m_writer)
            close_locked();
        return;
    }
    if (in_job) {
        if (!m_holding || (!current_file.empty() && !m_job.empty() && current_file != m_job)) {
            if (m_holding)
                close_locked();
            std::string err;
            if (!open_locked(settings, current_file.empty() ? std::string("print") : current_file, printer_name, err)) {
                m_error = err;
                return;
            }
        }
        if (printing && !held) { // held: same file, no frames until the print moves again
            bool capture = false;
            if (m_settings.timelapse_mode == "interval")
                capture = m_last_capture == clk::time_point{} ||
                          clk::now() - m_last_capture >= std::chrono::seconds(m_settings.timelapse_interval_s);
            else
                capture = layer > 0 && layer != m_last_layer;
            if (capture) {
                const double gb = free_gb(m_settings.dir_for_timelapse());
                if (gb >= 0.0 && gb < m_settings.min_free_gb) {
                    m_error = "Timelapse paused: save drive is nearly full";
                } else {
                    add_frame_locked(false);
                    m_last_capture = clk::now();
                }
                m_last_layer = layer;
            }
        }
    } else if (m_holding) {
        if (m_writer)
            add_frame_locked(true);
        close_locked();
    }
}

json Timelapse::status()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return json{{"active", m_holding}, {"file", m_path}, {"frames", m_frames}, {"layer", m_last_layer}, {"error", m_error},
                {"held", m_holding && m_held}, {"hold_reason", m_hold_reason}};
}

void Timelapse::shutdown()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    close_locked();
}


// ---------------------------------------------------------------- MP4 conversion

namespace {
struct ConversionState
{
    std::mutex  mutex;
    int         running = 0;
    std::string last_file;
    std::string last_error;
};
ConversionState &conversion_state()
{
    static ConversionState *st = new ConversionState();
    return *st;
}

std::optional<fs::path> resolve_ffmpeg(const Settings &settings, std::string &err)
{
    if (!settings.ffmpeg_path.empty()) {
        boost::system::error_code ec;
        const fs::path p = utf8_path(settings.ffmpeg_path);
        if (fs::is_regular_file(p, ec))
            return p;
        err = "ffmpeg path in settings is not a file: " + settings.ffmpeg_path;
        return std::nullopt;
    }
    return GUI::Mcp::find_ffmpeg(err);
}
} // namespace

json ffmpeg_info(const Settings &settings)
{
    std::string err;
    const auto  exe = resolve_ffmpeg(settings, err);
    return json{{"found", exe.has_value()}, {"path", exe ? path_utf8(*exe) : std::string()}, {"error", err}};
}

json conversion_status()
{
    auto &st = conversion_state();
    std::lock_guard<std::mutex> lock(st.mutex);
    return json{{"running", st.running}, {"last_file", st.last_file}, {"last_error", st.last_error}};
}

void convert_async(const std::string &mkv_utf8, const Settings &settings)
{
    if (!settings.convert_mp4 || mkv_utf8.empty())
        return;
    {
        auto &st = conversion_state();
        std::lock_guard<std::mutex> lock(st.mutex);
        ++st.running;
    }
    std::thread([mkv_utf8, settings]() {
        std::string err;
        std::string out_utf8;
        try {
            const auto exe = resolve_ffmpeg(settings, err);
            if (exe) {
                const fs::path in  = utf8_path(mkv_utf8);
                fs::path       out = in;
                out.replace_extension(".mp4");
                out_utf8 = path_utf8(out);
                const fs::path log = in.parent_path() / (in.stem().wstring() + L".ffmpeg-log.txt");
                bool ok = false;
                for (const auto &timing : GUI::Mcp::timing_candidates(GUI::Mcp::FfmpegVersion{})) {
                    GUI::Mcp::EncodeSpec spec;
                    spec.input  = mkv_utf8;
                    spec.output = out_utf8;
                    spec.codec  = settings.mp4_codec;
                    spec.crf    = settings.mp4_crf;
                    spec.speed  = "veryfast";
                    spec.timing = timing;
                    const auto res = GUI::Mcp::run_process(*exe, GUI::Mcp::encode_args(spec), fs::path(), log,
                                                           [] { return false; }, std::chrono::hours(6));
                    if (res.started && res.exit_code == 0) {
                        ok = true;
                        break;
                    }
                    const std::string tail = GUI::Mcp::file_tail(log, 6);
                    err = res.started ? ("ffmpeg failed: " + tail) : std::string("ffmpeg could not be started");
                    if (!GUI::Mcp::refused_timing_option(tail))
                        break;
                }
                boost::system::error_code ec;
                fs::remove(log, ec);
                if (ok) {
                    err.clear();
                    if (!settings.keep_mkv)
                        fs::remove(in, ec);
                    BOOST_LOG_TRIVIAL(info) << "[Flashforge camera] converted to " << out_utf8;
                } else {
                    fs::remove(out, ec);
                }
            }
        } catch (const std::exception &ex) {
            err = ex.what();
        }
        auto &st = conversion_state();
        std::lock_guard<std::mutex> lock(st.mutex);
        --st.running;
        st.last_file  = err.empty() ? out_utf8 : mkv_utf8;
        st.last_error = err;
        if (!err.empty())
            BOOST_LOG_TRIVIAL(warning) << "[Flashforge camera] MP4 conversion: " << err;
    }).detach();
}

// ---------------------------------------------------------------- print log

namespace {
fs::path print_log_file() { return utf8_path(data_dir()) / "flashforge_print_log.json"; }
int64_t  now_epoch() { return int64_t(std::time(nullptr)); }
std::string base_name(const std::string &path)
{
    const auto slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}
} // namespace

PrintLog &PrintLog::instance()
{
    static PrintLog *log = new PrintLog();
    return *log;
}

PrintLog::PrintLog() : m_active(nullptr) {}

void PrintLog::load_locked()
{
    if (m_loaded)
        return;
    m_loaded = true;
    try {
        boost::nowide::ifstream in(path_utf8(print_log_file()).c_str());
        if (!in)
            return;
        json j = json::parse(in, nullptr, false);
        if (j.is_object()) {
            if (j.contains("jobs") && j["jobs"].is_array())
                m_jobs = j["jobs"];
            if (j.contains("active") && j["active"].is_object())
                m_active = j["active"];
        }
    } catch (...) {
    }
}

void PrintLog::save_locked()
{
    try {
        while (m_jobs.size() > 2000)
            m_jobs.erase(m_jobs.begin());
        const fs::path file = print_log_file();
        fs::path       tmp  = file;
        tmp += ".tmp";
        {
            boost::nowide::ofstream out(path_utf8(tmp).c_str(), std::ios::binary | std::ios::trunc);
            out << json{{"version", 1}, {"active", m_active}, {"jobs", m_jobs}}.dump(1);
        }
        boost::system::error_code ec;
        fs::rename(tmp, file, ec);
    } catch (const std::exception &ex) {
        BOOST_LOG_TRIVIAL(warning) << "[Flashforge print log] " << ex.what();
    }
}

void PrintLog::observe(const json &status, const json &progress, int64_t held_since, const std::string &hold_reason)
{
    const std::string machine = status.value("MachineStatus", std::string());
    const std::string file    = base_name(status.value("CurrentFile", std::string()));
    const bool completed = boost::algorithm::icontains(machine, "COMPLETE");
    // held_since > 0: the printer is stopped on an alert (error code, or no progress) although the
    // console may still say BUILDING. That time is not print time.
    const bool paused    = boost::algorithm::icontains(machine, "PAUSE") || (held_since > 0 && !completed);
    const bool printing  = !completed && boost::algorithm::icontains(machine, "BUILDING");
    const bool in_job    = printing || paused;
    if (machine.empty())
        return; // no status in this sample
    const int     pct   = progress.value("PercentageCompleted", 0);
    const int     layer = progress.value("Layer", 0);
    const int     total = progress.value("LayerTotal", 0);
    const int64_t now   = now_epoch();

    std::lock_guard<std::mutex> lock(m_mutex);
    load_locked();
    bool dirty = false;

    auto finish = [&](std::string result) {
        json job = m_active;
        // OrcaSlicer was not running (or not polling) when the job ended: the end time is unknown.
        const int64_t last_seen = job.value("last_seen", now);
        int64_t       end       = now;
        if (now - last_seen > 90) {
            end    = last_seen;
            result = "unobserved";
        }
        int64_t paused_s = job.value("paused_s", int64_t(0));
        if (job.value("paused_since", int64_t(0)) > 0)
            paused_s += now - job.value("paused_since", int64_t(0));
        job.erase("paused_since");
        job.erase("last_seen");
        job.erase("pct");
        if (job.contains("holds") && job["holds"].is_array() && !job["holds"].empty() && !job["holds"].back().contains("to"))
            job["holds"].back()["to"] = end;
        job["end"]      = end;
        job["paused_s"] = paused_s;
        job["seconds"]  = std::max<int64_t>(0, end - job.value("start", end) - paused_s);
        job["result"]   = result;
        m_jobs.push_back(job);
        m_active = nullptr;
        dirty    = true;
        BOOST_LOG_TRIVIAL(info) << "[Flashforge print log] " << job.value("file", std::string()) << " " << result << " after "
                                << job["seconds"].get<int64_t>() << " s";
    };

    if (in_job) {
        if (!m_active.is_null() && !file.empty() && m_active.value("file", std::string()) != file)
            finish("replaced"); // a different job started without us seeing the end of the last one
        // The same file again, after a gap in which OrcaSlicer did not watch, with less progress than
        // last seen: a new print of that file, not the old job continuing (finish() then ends the old
        // job at its last sighting as "unobserved").
        if (!m_active.is_null() && now - m_active.value("last_seen", now) > 90) {
            const bool layer_back = layer > 0 && layer + 1 < m_active.value("layer", 0);
            const bool pct_back   = pct + 2 < m_active.value("pct", 0);
            if (layer_back || pct_back)
                finish("restarted");
        }
        if (m_active.is_null()) {
            // A job counts from its start only if we see it at its very beginning.
            const bool from_start = pct <= 1 && layer <= 1;
            m_active = json{{"file", file},         {"start", now},     {"start_known", from_start},
                            {"start_pct", pct},     {"paused_s", 0},    {"paused_since", 0},
                            {"layer", layer},       {"layer_total", total}};
            dirty = true;
        }
        if (!m_active.contains("holds") || !m_active["holds"].is_array())
            m_active["holds"] = json::array();
        json &holds = m_active["holds"];
        if (paused && m_active.value("paused_since", int64_t(0)) == 0) {
            // A no-progress alert is raised late: count the hold from the last progress seen.
            int64_t from = now;
            if (held_since > 0)
                from = std::clamp<int64_t>(held_since, m_active.value("start", now), now);
            m_active["paused_since"] = from;
            holds.push_back(json{{"reason", hold_reason.empty() ? std::string("paused") : hold_reason}, {"from", from}});
            dirty = true;
        } else if (paused && !hold_reason.empty() && !holds.empty() && !holds.back().contains("to") &&
                   holds.back().value("reason", std::string()) != hold_reason) {
            holds.back()["reason"] = hold_reason; // e.g. a pause that turned out to be a printer error
            dirty = true;
        } else if (!paused && m_active.value("paused_since", int64_t(0)) > 0) {
            m_active["paused_s"]     = m_active.value("paused_s", int64_t(0)) + (now - m_active.value("paused_since", int64_t(0)));
            m_active["paused_since"] = 0;
            if (!holds.empty() && !holds.back().contains("to"))
                holds.back()["to"] = now;
            dirty = true;
        }
        if (layer > 0)
            m_active["layer"] = layer;
        if (total > 0)
            m_active["layer_total"] = total;
        m_active["pct"] = pct;
        if (now - m_active.value("last_seen", int64_t(0)) >= 60)
            dirty = true; // persist the heartbeat about once a minute
        m_active["last_seen"] = now;
    } else if (!m_active.is_null()) {
        finish(completed ? "completed" : "stopped");
    }
    if (dirty)
        save_locked();
}

json PrintLog::job_json()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    load_locked();
    if (m_active.is_null())
        return nullptr;
    json    j        = m_active;
    const int64_t now = now_epoch();
    int64_t paused_s = j.value("paused_s", int64_t(0));
    if (j.value("paused_since", int64_t(0)) > 0)
        paused_s += now - j.value("paused_since", int64_t(0));
    j["paused_s"]  = paused_s;
    j["elapsed_s"] = std::max<int64_t>(0, now - j.value("start", now) - paused_s);
    j["now"]       = now;
    return j;
}

json PrintLog::log_json(int limit)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    load_locked();
    json jobs  = json::array();
    json known = json::object();
    for (auto it = m_jobs.rbegin(); it != m_jobs.rend(); ++it) {
        if (int(jobs.size()) < limit)
            jobs.push_back(*it);
        if (it->value("result", std::string()) != "completed" || !it->value("start_known", false))
            continue;
        const std::string name = it->value("file", std::string());
        if (name.empty())
            continue;
        auto &k = known[name];
        if (k.is_null())
            k = json{{"seconds", it->value("seconds", int64_t(0))}, {"last_end", it->value("end", int64_t(0))}, {"count", 0}, {"total_s", 0}};
        k["count"]   = k["count"].get<int>() + 1;
        k["total_s"] = k["total_s"].get<int64_t>() + it->value("seconds", int64_t(0));
    }
    for (auto &[name, k] : known.items())
        k["average_s"] = k["total_s"].get<int64_t>() / std::max(1, k["count"].get<int>());
    return json{{"ok", true}, {"jobs", jobs}, {"known", known}, {"file", path_utf8(print_log_file())}};
}

} // namespace FlashforgeMedia
} // namespace Slic3r
