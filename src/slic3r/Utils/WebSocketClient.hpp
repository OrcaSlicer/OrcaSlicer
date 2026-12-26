#ifndef _WEB_SOCKET_CLIENT_HPP_
#define _WEB_SOCKET_CLIENT_HPP_
#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/asio/connect.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/system_error.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <exception>
#include <boost/beast/websocket/stream_base.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <iostream>
#include <string>
#include <chrono>
#include <stdexcept>

class WebSocketClient {
public:
//服务器是ws://echo.websocket.org:80/websocket
    WebSocketClient():
    resolver_(ioc_), ws_(ioc_),is_connect(false) {

    }

    ~WebSocketClient() {
        if(!is_connect){
            return;
        }
        try {
            // Close the WebSocket connection
            ws_.close(boost::beast::websocket::close_code::normal);
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << std::endl;
        }
    }
    // timeout_ms > 0 bounds the TCP connection and the handshake, each; 0 waits as long as the system does.
    void connect(const std::string& host, const std::string& port, const std::string& path="/", int timeout_ms = 0){
        if(is_connect){
           return;
        }
        // Look up the domain name
        auto const results = resolver_.resolve(host, port);

        // Make the connection on the IP address we get from a lookup
        if (timeout_ms > 0)
            run_with_timeout(timeout_ms, [&](auto handler) { boost::asio::async_connect(ws_.next_layer(), results, handler); });
        else
            boost::asio::connect(ws_.next_layer(), results);
        std::string _host = host;
        //if _host last char is  '/', remove it
        if(_host.size()>0&&_host[host.size()-1] == '/'){
            _host[host.size()-1] = '\0';
        }

        // _host += ':' + std::to_string(ep.port());
        // Set a decorator to change the User-Agent of the handshake
        ws_.set_option(boost::beast::websocket::stream_base::decorator(
            [](boost::beast::websocket::request_type& req)
            {
                req.set(boost::beast::http::field::user_agent,"ElegooSlicer");
            }));
        // Perform the WebSocket handshake
        if (timeout_ms > 0)
            run_with_timeout(timeout_ms, [&](auto handler) { ws_.async_handshake(_host, path, handler); });
        else
            ws_.handshake(_host, path);
        is_connect = true;
    }

    void send(const std::string& message){
        // Send a message
        ws_.write(boost::asio::buffer(message));
    }

    // timeout is in milliseconds; 0 waits for as long as the connection lives. A timeout throws, and the
    // connection must not be used afterwards.
    std::string receive(int timeout = 0){
        // This buffer will hold the incoming message
        boost::beast::flat_buffer buffer;

        // Read a message into our buffer
        if (timeout > 0)
            run_with_timeout(timeout, [&](auto handler) { ws_.async_read(buffer, handler); });
        else
            ws_.read(buffer);

        // Return the message as a string
        return boost::beast::buffers_to_string(buffer.data());
    }


private:
    // Runs one asynchronous operation to completion, or closes the socket and throws once timeout_ms has passed.
    template<class Start>
    void run_with_timeout(int timeout_ms, Start start){
        boost::system::error_code ec;
        bool                      done = false;
        start([&](boost::system::error_code e, auto&&...) {
            ec   = e;
            done = true;
        });
        ioc_.restart();
        ioc_.run_for(std::chrono::milliseconds(timeout_ms));
        if (!done) {
            boost::system::error_code ignored;
            ws_.next_layer().close(ignored); // cancels the pending operation
            ioc_.restart();
            ioc_.run();                      // lets its handler run before the references it holds go away
            throw std::runtime_error("WebSocket operation timed out");
        }
        if (ec)
            throw boost::system::system_error(ec);
    }

    boost::asio::io_context ioc_;
    boost::asio::ip::tcp::resolver resolver_;
    boost::beast::websocket::stream<boost::asio::ip::tcp::socket> ws_;
    bool is_connect;
};

// int main() {
//     try {
//         WebSocketClient client("echo.websocket.org", "80");

//         client.send("Hello, world!");
//         std::string response = client.receive();

//         std::cout << "Received: " << response << std::endl;
//     } catch (const std::exception& e) {
//         std::cerr << "Error: " << e.what() << std::endl;
//         return EXIT_FAILURE;
//     }

//     return EXIT_SUCCESS;
// }
#endif // _WEB_SOCKET_CLIENT_HPP