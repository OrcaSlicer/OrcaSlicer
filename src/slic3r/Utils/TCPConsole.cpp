#include <boost/algorithm/string/trim.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/socket_base.hpp>
#include <boost/asio/write.hpp>
#include <boost/bind/bind.hpp>
#include <boost/bind/placeholders.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <boost/algorithm/string.hpp>

#include <cstddef>
#include <chrono>
#include <exception>
#include <iostream>
#include <string>
#include <thread>

#include "TCPConsole.hpp"
#include "SerialMessage.hpp"
#include "SerialMessageType.hpp"

namespace Slic3r {
namespace Utils {

void TCPConsole::transmit_next_command()
{
    if (m_cmd_queue.empty()) {
        m_io_context.stop();
        return;
    }

    std::this_thread::sleep_for(m_tcp_queue_delay);

    SerialMessage cmd = m_cmd_queue.front();
    m_cmd_queue.pop_front();

    BOOST_LOG_TRIVIAL(debug) << boost::format("TCPConsole: transmitting '%3%' to %1%:%2%")
        % m_host_name
        % m_port_name
        % cmd.message;

    m_send_buffer = cmd.message;

    if (cmd.messageType == Command) {
        m_send_buffer += m_newline;
    }

    set_deadline_in(m_write_timeout);
    boost::asio::async_write(
        m_socket,
        boost::asio::buffer(m_send_buffer),
        boost::bind(&TCPConsole::handle_write, this, boost::placeholders::_1, boost::placeholders::_2, cmd.messageType)
    );
}

void TCPConsole::wait_next_line()
{
    set_deadline_in(m_read_timeout);
    boost::asio::async_read_until(
        m_socket,
        m_recv_buffer,
        m_newline,
        boost::bind(&TCPConsole::handle_read, this, boost::placeholders::_1, boost::placeholders::_2)
    );
}

// TODO: Use std::optional here
std::string TCPConsole::extract_next_line()
{
    char linebuf[1024];
    std::istream is(&m_recv_buffer);
    is.getline(linebuf, sizeof(linebuf));
    return is.good() ? linebuf : std::string{};
}

void TCPConsole::handle_read(
    const boost::system::error_code& ec,
    std::size_t bytes_transferred)
{
    m_error_code = ec;

    if (ec) {
        BOOST_LOG_TRIVIAL(error) << boost::format("TCPConsole: Can't read from %1%:%2%: %3%")
            % m_host_name
            % m_port_name
            % ec.message();

        m_io_context.stop();
    }
    else {
        std::string line = extract_next_line();
        boost::trim(line);

        BOOST_LOG_TRIVIAL(debug) << boost::format("TCPConsole: received '%3%' from %1%:%2%")
            % m_host_name
            % m_port_name
            % line;

        if (!line.empty()) {
            if (!m_last_response.empty())
                m_last_response.push_back('\n');
            m_last_response += line;
        }

        std::string line_lc = line;
        boost::to_lower(line_lc);

        if (line_lc == m_done_string)
            transmit_next_command();
        else
            wait_next_line();
    }
}

void TCPConsole::handle_write(
    const boost::system::error_code& ec,
    std::size_t, SerialMessageType messageType)
{
    m_error_code = ec;
    if (ec) {
        BOOST_LOG_TRIVIAL(error) << boost::format("TCPConsole: Can't write to %1%:%2%: %3%")
            % m_host_name
            % m_port_name
            % ec.message();

        m_io_context.stop();
    }
    else {
        if(messageType == Command) {
            wait_next_line();
        }
        else {
            if (m_data_progress_callback)
                m_data_progress_callback(m_send_buffer.size());
            transmit_next_command();
        }
    }
}

void TCPConsole::drain_idle_input(std::chrono::milliseconds quiet_for)
{
    if (!m_socket.is_open())
        return;

    // Drop anything already decoded into the streambuf.
    if (m_recv_buffer.size() > 0)
        m_recv_buffer.consume(m_recv_buffer.size());

    boost::system::error_code ec;
    m_socket.non_blocking(true, ec);

    auto quiet_deadline = std::chrono::steady_clock::now() + quiet_for;
    std::size_t total = 0;
    while (std::chrono::steady_clock::now() < quiet_deadline) {
        char        buf[8192];
        const auto  n = m_socket.read_some(boost::asio::buffer(buf), ec);
        if (!ec && n > 0) {
            total += n;
            quiet_deadline = std::chrono::steady_clock::now() + quiet_for;
            continue;
        }
        if (ec && ec != boost::asio::error::would_block && ec != boost::asio::error::try_again)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    m_socket.non_blocking(false, ec);
    if (total > 0) {
        BOOST_LOG_TRIVIAL(warning) << boost::format("TCPConsole: drained %1% leftover bytes from %2%:%3%")
            % total % m_host_name % m_port_name;
    }
}

void TCPConsole::handle_connect(const boost::system::error_code& ec)
{
    m_error_code = ec;

    if (ec) {
        BOOST_LOG_TRIVIAL(error) << boost::format("TCPConsole: Can't connect to %1%:%2%: %3%")
            % m_host_name
            % m_port_name
            % ec.message();

        m_io_context.stop();
    }
    else {
        m_is_connected = true;
        BOOST_LOG_TRIVIAL(info) << boost::format("TCPConsole: connected to %1%:%2%")
            % m_host_name
            % m_port_name;

        transmit_next_command();
    }
}

void TCPConsole::set_deadline_in(std::chrono::steady_clock::duration d)
{
    m_deadline = std::chrono::steady_clock::now() + d;
}
bool TCPConsole::is_deadline_over() const
{
    return m_deadline < std::chrono::steady_clock::now();
}

void TCPConsole::disconnect()
{
    boost::system::error_code ignored;
    if (m_socket.is_open())
        m_socket.close(ignored);
    m_is_connected = false;
}

bool TCPConsole::run_queue(bool disconnect_when_done)
{
    try {
        // TODO: Add more resets and initializations after previous run (reset() method?..)
        m_error_code.clear();
        m_last_response.clear();
        set_deadline_in(m_connect_timeout);
        m_io_context.restart();

        if (!m_socket.is_open()) {
            m_is_connected = false;
            auto endpoints = m_resolver.resolve(m_host_name, m_port_name);

            m_socket.async_connect(endpoints->endpoint(),
                boost::bind(&TCPConsole::handle_connect, this, boost::placeholders::_1)
            );
        } else {
            m_is_connected = true;
            transmit_next_command();
        }

        // Loop until we get any reasonable result. Negative result is also result.
        // TODO: Rewrite to more graceful way using deadlime_timer
        bool timeout = false;
        while (!(timeout = is_deadline_over()) && !m_io_context.stopped()) {
            if (m_error_code) {
                m_io_context.stop();
            }
            m_io_context.run_for(boost::asio::chrono::milliseconds(100));
        }

        // Override error message if timeout is set
        if (timeout)
            m_error_code = make_error_code(boost::asio::error::timed_out);

        if (m_error_code || disconnect_when_done)
            disconnect();

        if (m_error_code) {
            // We expect that message is logged in handler
            return false;
        }

        // It's expected to have empty queue after successful exchange
        if (!m_cmd_queue.empty()) {
            BOOST_LOG_TRIVIAL(error) << "TCPConsole: command queue is not empty after end of exchange";
            disconnect();
            return false;
        }
    }
    catch (std::exception& e)
    {
        BOOST_LOG_TRIVIAL(error) << boost::format("TCPConsole: Exception while talking with %1%:%2%: %3%")
            % m_host_name
            % m_port_name
            % e.what();

        disconnect();
        return false;
    }

    return true;
}

} // namespace Utils
} // namespace Slic3r
