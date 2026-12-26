#ifndef slic3r_Utils_TCPConsole_hpp_
#define slic3r_Utils_TCPConsole_hpp_

#include <chrono>
#include <cstddef>
#include <deque>
#include <functional>
#include <string>
#include <utility>

#include <boost/asio/io_context.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/system_error.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/streambuf.hpp>
#include "SerialMessage.hpp"
#include "SerialMessageType.hpp"

namespace Slic3r {
namespace Utils {

// Generic command / response TCP telnet like console class.
// Used by the MKS host to send G-code commands to test connection ("M105") and to start printing ("M23 filename", "M24").
class TCPConsole
{
    using tcp = boost::asio::ip::tcp;

public:
    TCPConsole() : m_resolver(m_io_context), m_socket(m_io_context) { set_defaults(); }
    TCPConsole(const std::string& host_name, const std::string& port_name) : m_resolver(m_io_context), m_socket(m_io_context)
        { set_defaults(); set_remote(host_name, port_name); }
    ~TCPConsole() = default;

    void set_defaults()
    {
        m_newline = "\n";
        m_done_string = "ok";
        m_connect_timeout = std::chrono::milliseconds(5000);
        m_write_timeout = std::chrono::milliseconds(10000);
        m_read_timeout = std::chrono::milliseconds(10000);
        m_tcp_queue_delay = std::chrono::milliseconds(0);
    }

    void set_write_timeout(std::chrono::steady_clock::duration timeout) {
        m_write_timeout = timeout;
    }

    void set_read_timeout(std::chrono::steady_clock::duration timeout) {
        m_read_timeout = timeout;
    }

    void set_tcp_queue_delay(std::chrono::steady_clock::duration delay) { 
        m_tcp_queue_delay = delay;
    }

    // Invoked after each successful Data write with the number of bytes just sent.
    void set_data_progress_callback(std::function<void(std::size_t)> callback) {
        m_data_progress_callback = std::move(callback);
    }

    // Discard unread bytes so the next command's done-string is not matched from stale input.
    void drain_idle_input(std::chrono::milliseconds quiet_for = std::chrono::milliseconds(200));

    void set_line_delimiter(const std::string& newline) {
        m_newline = newline;
    }
    void set_command_done_string(const std::string& done_string) {
        m_done_string = done_string;
    }

    void set_remote(const std::string& host_name, const std::string& port_name)
    {
        m_host_name = host_name;
        m_port_name = port_name;
    }

    bool enqueue_cmd(const SerialMessage& cmd) {
        // TODO: Add multithread protection to queue
        m_cmd_queue.push_back(cmd);
        return true;
    }

    // When disconnect_when_done is false, leave the socket open for a later run_queue().
    bool run_queue(bool disconnect_when_done = true);
    void disconnect();
    bool is_connected() const { return m_is_connected && m_socket.is_open(); }
    std::string error_message() const { return m_error_code.message(); }
    // Text received while waiting for the done-string during the last run_queue().
    std::string last_response() const { return m_last_response; }

private:
    void handle_connect(const boost::system::error_code& ec);
    void handle_read(const boost::system::error_code& ec, std::size_t bytes_transferred);
    void handle_write(const boost::system::error_code& ec, std::size_t bytes_transferred, SerialMessageType messageType);

    void transmit_next_command();
    void wait_next_line();
    std::string extract_next_line();

    void set_deadline_in(std::chrono::steady_clock::duration);
    bool is_deadline_over() const;

    std::string                             m_host_name;
    std::string                             m_port_name;
    std::string                             m_newline;
    std::string                             m_done_string;
    std::chrono::steady_clock::duration     m_connect_timeout;
    std::chrono::steady_clock::duration     m_write_timeout;
    std::chrono::steady_clock::duration     m_read_timeout;
    std::chrono::steady_clock::duration     m_tcp_queue_delay;

    std::deque<SerialMessage>                 m_cmd_queue;

    boost::asio::io_context                 m_io_context;
    tcp::resolver                           m_resolver;
    tcp::socket                             m_socket;
    boost::asio::streambuf                  m_recv_buffer;
    std::string                             m_send_buffer;

    bool                                    m_is_connected;
    boost::system::error_code               m_error_code;
    std::chrono::steady_clock::time_point   m_deadline;
    std::string                             m_last_response;
    std::function<void(std::size_t)>        m_data_progress_callback;
};

} // Utils
} // Slic3r

#endif
