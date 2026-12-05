#pragma once

#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace Slic3r {
struct TabletPaintResponse { unsigned status; std::string type; std::string body; };

// Load only the bundled editor files named in its generated manifest.
std::map<std::string, std::string> load_tablet_paint_assets(const std::string& directory);

// Transport-free routing makes session authentication and Apply ownership testable without sockets.
class TabletPaintSession {
public:
    TabletPaintSession(std::string token, std::string host, std::string scene,
                       std::map<std::string, std::string> assets);
    TabletPaintResponse request(const std::string& method, const std::string& path,
                               const std::string& host, const std::string& origin,
                               const std::string& content_type, const std::string& body);
    std::string take_pending();
    void finish(bool success, const std::string& message);
    bool connected() const { std::lock_guard<std::mutex> lock(m_mutex); return m_connected; }
    bool expired() const;
private:
    mutable std::mutex m_mutex;
    std::string m_prefix, m_host, m_scene, m_pending, m_submission;
    std::map<std::string, std::string> m_assets;
    std::string m_status = "ready", m_message;
    bool m_connected = false;
    std::chrono::steady_clock::time_point m_deadline;
};

class TabletPaintServer {
public:
    TabletPaintServer();
    ~TabletPaintServer();
    TabletPaintServer(const TabletPaintServer&) = delete;
    TabletPaintServer& operator=(const TabletPaintServer&) = delete;
    std::string start(unsigned address, unsigned netmask, std::string scene,
                      std::map<std::string, std::string> assets);
    // UI-thread health/expiry check. Owned network work never touches wx or the model.
    void poll();
    TabletPaintSession* session();
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace Slic3r
