#pragma once

#include <chrono>
#include <memory>
#include <string>

namespace Slic3r {

// Blocking websocket for single requests to Moonraker, over plain TCP or TLS.
class MoonrakerWebsocket
{
public:
    enum class ReadResult
    {
        message,
        timeout,
        closed,
        error,
    };

    MoonrakerWebsocket(bool secure, std::string api_key, std::string ca_file);
    ~MoonrakerWebsocket();

    void connect(const std::string& host, const std::string& port, std::chrono::seconds timeout);
    void tls_handshake(const std::string& host);
    void handshake(const std::string& host, const std::string& target);
    void text(bool enabled);
    void write(const std::string& body);
    ReadResult read(std::string& payload, std::string& error_message);
    void close();
    void expires_after(std::chrono::seconds timeout);
    void abort();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace Slic3r
