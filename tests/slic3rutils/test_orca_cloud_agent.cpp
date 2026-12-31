#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include <catch2/catch_all.hpp>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/completion_condition.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>
#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>
#include <boost/system/error_code.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <ios>
#include <istream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "slic3r/Utils/CloudDeleteQueue.hpp"
#include "slic3r/Utils/ICloudServiceAgent.hpp"
#include "slic3r/Utils/OrcaCloudPrintError.hpp"
#include "slic3r/Utils/OrcaCloudServiceAgent.hpp"
#include "slic3r/Utils/bambu_networking.hpp"
#include "orca_cloud_test_utils.hpp"
#include "test_utils.hpp"
#include <nlohmann/json.hpp>

using namespace Slic3r;
namespace fs = boost::filesystem;

namespace {

fs::path secret_file(const fs::path& dir) { return dir / secret_constants::USER_SECRET_FILENAME; }

nlohmann::json flat_session_json(const nlohmann::json& fields)
{
    nlohmann::json session = {
        {"access_token", "test-token"},
        {"user_id", "test-user-id"}
    };
    session.update(fields);
    return session;
}

nlohmann::json nested_session_json(const nlohmann::json& metadata)
{
    return {
        {"access_token", "test-token"},
        {"user", {
            {"id", "test-user-id"},
            {"user_metadata", metadata}
        }}
    };
}

// set_user_session() persists the session, so it goes to a throwaway token file rather than the
// system keychain of whoever runs the tests.
std::string resolved_display_name(const nlohmann::json& session)
{
    ScopedTemporaryDir dir("orca-secret");
    auto               agent = make_file_backed_agent(dir.path());
    REQUIRE(agent->set_user_session(session, false));
    return agent->get_user_nickname();
}

using namespace std::chrono_literals;
using boost::asio::ip::tcp;

// A loopback HTTP server for the health check to talk to. It answers every request according to
// the current mode and records what it was sent.
class LoopbackServer
{
public:
    // Session answers every request with the body given to set_session_body(), as the token endpoint
    // does, after 200 ms so the client is still waiting when the test makes its next call. Reply answers
    // at once with the status, body and ETag given to set_reply().
    enum class Mode { Ok, Unavailable, Silent, Session, Reply };

    struct Request
    {
        std::string request_line;
        bool        has_authorization{false};
        std::string if_none_match;
        std::string content_type;
        std::string storage_meta; // the x-amz-meta-* header a pre-signed PUT must carry
        size_t      content_length{0};
        std::string body;
    };

    // One scripted answer. Requests are answered in the order the script lists them; the last
    // answer repeats, so a test can set up a sequence and then let a poll run.
    struct Reply
    {
        std::string status;
        std::string body;
    };

    LoopbackServer() : m_acceptor(m_io, tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 0))
    {
        accept_next();
        m_thread = std::thread([this] { m_io.run(); });
    }

    ~LoopbackServer()
    {
        m_io.stop();
        m_thread.join();
    }

    std::string url() const { return "http://127.0.0.1:" + std::to_string(m_acceptor.local_endpoint().port()); }
    void        set_mode(Mode mode) { m_mode = mode; }
    void        set_session_body(std::string body)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_session_body = std::move(body);
    }

    // Switches to Reply mode. `status` is the status line after the HTTP version, e.g. "404 Not Found".
    // An empty `etag` sends no ETag header.
    void set_reply(std::string status, std::string body, std::string etag = {})
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_replies.clear();
            m_reply_index  = 0;
            m_reply_status = std::move(status);
            m_reply_body   = std::move(body);
            m_reply_etag   = std::move(etag);
        }
        m_mode = Mode::Reply;
    }

    // Answers the next requests with the listed replies, in order.
    void set_replies(std::vector<Reply> replies)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_replies     = std::move(replies);
        m_reply_index = 0;
        m_mode        = Mode::Reply;
    }

    bool wait_for_accepts(size_t count, std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_cv.wait_for(lock, timeout, [&] { return m_connections.size() >= count; });
    }

    std::vector<Request> requests() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_requests;
    }

private:
    struct Connection
    {
        explicit Connection(tcp::socket socket) : socket(std::move(socket)) {}
        tcp::socket            socket;
        boost::asio::streambuf buffer;
    };

    void accept_next()
    {
        m_acceptor.async_accept([this](boost::system::error_code ec, tcp::socket socket) {
            if (ec)
                return;
            auto connection = std::make_shared<Connection>(std::move(socket));
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                // Held here so a Silent connection stays open until the client gives up.
                m_connections.push_back(connection);
            }
            m_cv.notify_all();
            read_request(connection);
            accept_next();
        });
    }

    void read_request(const std::shared_ptr<Connection>& connection)
    {
        boost::asio::async_read_until(connection->socket, connection->buffer, "\r\n\r\n",
                                      [this, connection](boost::system::error_code ec, size_t) {
            if (ec)
                return;
            Request request;
            {
                std::istream in(&connection->buffer);
                std::string  line;
                std::getline(in, line);
                request.request_line = line.substr(0, line.find('\r'));
                while (std::getline(in, line) && line != "\r") {
                    request.has_authorization |= boost::istarts_with(line, "authorization:");
                    if (boost::istarts_with(line, "if-none-match:"))
                        request.if_none_match = boost::trim_copy(line.substr(14));
                    if (boost::istarts_with(line, "content-type:"))
                        request.content_type = boost::trim_copy(line.substr(13));
                    if (boost::istarts_with(line, "x-amz-meta-job:"))
                        request.storage_meta = boost::trim_copy(line.substr(15));
                    if (boost::istarts_with(line, "content-length:"))
                        request.content_length = static_cast<size_t>(std::stoul(boost::trim_copy(line.substr(15))));
                }
            }
            // async_read_until stops at the end of the headers; read the rest of the body before
            // answering, so a caller's POST body is recorded and the connection stays readable.
            const size_t buffered = connection->buffer.size();
            if (request.content_length > buffered) {
                boost::asio::async_read(connection->socket, connection->buffer,
                                        boost::asio::transfer_exactly(request.content_length - buffered),
                                        [this, connection, request = std::move(request)](boost::system::error_code ec, size_t) mutable {
                    if (ec)
                        return;
                    finish_request(connection, std::move(request));
                });
                return;
            }
            finish_request(connection, std::move(request));
        });
    }

    void finish_request(const std::shared_ptr<Connection>& connection, Request request)
    {
        if (request.content_length > 0) {
            std::istream in(&connection->buffer);
            request.body.resize(request.content_length);
            in.read(&request.body[0], static_cast<std::streamsize>(request.content_length));
            request.body.resize(static_cast<size_t>(in.gcount()));
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_requests.push_back(std::move(request));
        }

        const Mode mode = m_mode;
        if (mode == Mode::Silent)
            return;

        auto        response = std::make_shared<std::string>();
        std::string scripted_status;
        std::string scripted_body;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_replies.empty()) {
                const Reply& reply = m_replies[std::min(m_reply_index, m_replies.size() - 1)];
                ++m_reply_index;
                scripted_status = reply.status;
                scripted_body   = reply.body;
            }
        }

        if (!scripted_status.empty()) {
            *response = "HTTP/1.1 " + scripted_status + "\r\nContent-Type: application/json\r\nContent-Length: " +
                        std::to_string(scripted_body.size()) + "\r\nConnection: close\r\n\r\n" + scripted_body;
        } else if (mode == Mode::Session) {
            std::lock_guard<std::mutex> lock(m_mutex);
            *response = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                        std::to_string(m_session_body.size()) + "\r\nConnection: close\r\n\r\n" + m_session_body;
        } else if (mode == Mode::Reply) {
            std::lock_guard<std::mutex> lock(m_mutex);
            const std::string etag = m_reply_etag.empty() ? std::string() : "ETag: " + m_reply_etag + "\r\n";
            *response = "HTTP/1.1 " + m_reply_status + "\r\nContent-Type: application/json\r\n" + etag + "Content-Length: " +
                        std::to_string(m_reply_body.size()) + "\r\nConnection: close\r\n\r\n" + m_reply_body;
        } else {
            *response = mode == Mode::Ok ?
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 11\r\nConnection: close\r\n\r\n{\"ok\":true}" :
                "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        }
        auto write = [connection, response] {
            boost::asio::async_write(connection->socket, boost::asio::buffer(*response),
                                     [connection, response](boost::system::error_code, size_t) {
                boost::system::error_code ignored;
                connection->socket.shutdown(tcp::socket::shutdown_both, ignored);
            });
        };
        if (mode != Mode::Session || !scripted_status.empty()) {
            write();
            return;
        }
        auto timer = std::make_shared<boost::asio::steady_timer>(m_io, 200ms);
        timer->async_wait([timer, write](boost::system::error_code ec) {
            if (!ec)
                write();
        });
    }

    // Declared first so it outlives the sockets that use it.
    boost::asio::io_context                  m_io;
    tcp::acceptor                            m_acceptor;
    std::thread                              m_thread;
    std::atomic<Mode>                        m_mode{Mode::Ok};
    mutable std::mutex                       m_mutex;
    std::condition_variable                  m_cv;
    std::vector<Request>                     m_requests;
    std::vector<Reply>                       m_replies;
    size_t                                   m_reply_index{0};
    std::vector<std::shared_ptr<Connection>> m_connections;
    std::string                              m_session_body;
    std::string                              m_reply_status;
    std::string                              m_reply_body;
    std::string                              m_reply_etag;
};

// What the agent reported through its callbacks, recorded on whichever thread delivers it so the
// assertions can run on the test thread.
struct CallbackLog
{
    void add_connected(int return_code, int reason_code)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            connected.emplace_back(return_code, reason_code);
        }
        cv.notify_all();
    }

    void add_http_error(unsigned http_code)
    {
        std::lock_guard<std::mutex> lock(mutex);
        http_errors.push_back(http_code);
    }

    void add_queued(std::function<void()> task)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            queued.push_back(std::move(task));
        }
        cv.notify_all();
    }

    bool wait_for_connected(size_t count, std::chrono::milliseconds timeout = 10s)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, timeout, [&] { return connected.size() >= count; });
    }

    bool wait_for_queued(size_t count, std::chrono::milliseconds timeout = 10s)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, timeout, [&] { return queued.size() >= count; });
    }

    std::mutex                         mutex;
    std::condition_variable            cv;
    std::vector<std::pair<int, int>>   connected;
    std::vector<unsigned>              http_errors;
    std::vector<std::function<void()>> queued;
};

// An agent whose API and auth endpoints both point at a loopback server, with its callbacks
// recorded. Members are declared so the agent, and the health check thread it owns, is destroyed
// before the server, the log and the storage it uses.
struct HealthCheckFixture
{
    HealthCheckFixture() : agent(make_file_backed_agent(dir.path()))
    {
        agent->set_api_base_url(server.url());
        agent->set_auth_base_url(server.url());
        agent->set_on_server_connected_fn([this](CloudEvent, int return_code, int reason_code) {
            log.add_connected(return_code, reason_code);
        });
        agent->set_on_http_error_fn([this](CloudEvent, unsigned http_code, std::string) { log.add_http_error(http_code); });
    }

    // Defers callbacks the way the GUI's CallAfter does, instead of running them on the worker.
    void queue_callbacks() { agent->set_queue_on_main_fn([this](std::function<void()> task) { log.add_queued(std::move(task)); }); }

    // Signs `user_id` in with an access token that doesn't expire, so no refresh is attempted.
    void sign_in(const std::string& user_id)
    {
        REQUIRE(agent->set_user_session(nlohmann::json{{"access_token", FAR_FUTURE_JWT}, {"user_id", user_id}}, false));
    }

    // Starts the next health check, retrying while a call is still folded into the previous one:
    // its callback fires before the worker thread finishes.
    bool start_check(size_t expected_accepts)
    {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        do {
            agent->refresh_connection();
            if (server.wait_for_accepts(expected_accepts, 10ms))
                return true;
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    }

    // Loopback traffic must not go through a proxy configured in the environment. curl reads no_proxy
    // before NO_PROXY.
    ScopedEnvVar                           no_proxy{"no_proxy", "127.0.0.1"};
    LoopbackServer                         server;
    CallbackLog                            log;
    ScopedTemporaryDir                     dir{"orca-health"};
    std::unique_ptr<OrcaCloudServiceAgent> agent;
};

} // namespace

TEST_CASE("Logging out removes the secret this instance saved", "[OrcaCloudServiceAgent]")
{
    ScopedTemporaryDir dir("orca-secret");
    auto agent = make_file_backed_agent(dir.path());

    agent->persist_user_secret("refresh-token");
    REQUIRE(fs::exists(secret_file(dir.path())));

    agent->user_logout(false);
    CHECK_FALSE(fs::exists(secret_file(dir.path())));
}

TEST_CASE("Logging out removes a secret this instance loaded from the store", "[OrcaCloudServiceAgent]")
{
    ScopedTemporaryDir dir("orca-secret");
    make_file_backed_agent(dir.path())->persist_user_secret("refresh-token");

    auto        agent = make_file_backed_agent(dir.path());
    std::string secret;
    REQUIRE(agent->load_user_secret(secret));
    CHECK(secret == "refresh-token");

    agent->user_logout(false);
    CHECK_FALSE(fs::exists(secret_file(dir.path())));
}

TEST_CASE("Logging out leaves a secret this instance never loaded or saved alone", "[OrcaCloudServiceAgent]")
{
    ScopedTemporaryDir dir("orca-secret");
    make_file_backed_agent(dir.path())->persist_user_secret("refresh-token");

    // A logged-out instance is asked to log out on every login-status poll.
    auto other = make_file_backed_agent(dir.path());
    other->user_logout(false);
    other->user_logout(false);
    CHECK(fs::exists(secret_file(dir.path())));

    std::string secret;
    REQUIRE(make_file_backed_agent(dir.path())->load_user_secret(secret));
    CHECK(secret == "refresh-token");
}

TEST_CASE("Logging out leaves a secret this instance could not read alone", "[OrcaCloudServiceAgent]")
{
    ScopedTemporaryDir dir("orca-secret");
    // Written under another encryption key, e.g. by another OS user sharing the data directory.
    fs::ofstream(secret_file(dir.path())) << "v2:0000:not-a-payload-this-user-can-decrypt";

    auto        agent = make_file_backed_agent(dir.path());
    std::string secret;
    REQUIRE_FALSE(agent->load_user_secret(secret));

    agent->user_logout(false);
    CHECK(fs::exists(secret_file(dir.path())));
}

TEST_CASE("Orca cloud flat session resolves display name consistently", "[OrcaCloudServiceAgent]")
{
    CHECK(resolved_display_name(flat_session_json({
        {"username", "orca_username"},
        {"display_name", "Display Name"},
        {"nickname", "Nickname"}
    })) == "Display Name");

    CHECK(resolved_display_name(flat_session_json({
        {"username", "orca_username"},
        {"nickname", "Nickname"}
    })) == "Nickname");

    CHECK(resolved_display_name(flat_session_json({
        {"username", "orca_username"},
        {"full_name", "Full Name"}
    })) == "Full Name");

    CHECK(resolved_display_name(flat_session_json({
        {"username", "orca_username"},
        {"name", "Provider Name"}
    })) == "Provider Name");

    CHECK(resolved_display_name(flat_session_json({
        {"username", "orca_username"}
    })) == "orca_username");
}

TEST_CASE("Orca cloud nested session resolves display name consistently", "[OrcaCloudServiceAgent]")
{
    CHECK(resolved_display_name(nested_session_json({
        {"username", "orca_username"},
        {"display_name", "Display Name"},
        {"nickname", "Nickname"}
    })) == "Display Name");

    CHECK(resolved_display_name(nested_session_json({
        {"username", "orca_username"},
        {"nickname", "Nickname"}
    })) == "Nickname");

    CHECK(resolved_display_name(nested_session_json({
        {"username", "orca_username"},
        {"full_name", "Full Name"}
    })) == "Full Name");

    CHECK(resolved_display_name(nested_session_json({
        {"username", "orca_username"},
        {"name", "Provider Name"}
    })) == "Provider Name");

    CHECK(resolved_display_name(nested_session_json({
        {"username", "orca_username"}
    })) == "orca_username");
}

TEST_CASE_METHOD(HealthCheckFixture, "Refreshing the server connection returns before the health check finishes", "[OrcaCloudServiceAgent]")
{
    server.set_mode(LoopbackServer::Mode::Silent);

    const auto start = std::chrono::steady_clock::now();
    CHECK(agent->refresh_connection() == BAMBU_NETWORK_SUCCESS);
    // A synchronous check would wait for the request's 30 s timeout.
    CHECK(std::chrono::steady_clock::now() - start < 2s);

    std::lock_guard<std::mutex> lock(log.mutex);
    CHECK(log.connected.empty());
}

TEST_CASE_METHOD(HealthCheckFixture, "Successive health checks follow the server's state", "[OrcaCloudServiceAgent]")
{
    server.set_mode(LoopbackServer::Mode::Ok);
    REQUIRE(start_check(1));
    REQUIRE(log.wait_for_connected(1));
    CHECK(agent->is_server_connected());

    server.set_mode(LoopbackServer::Mode::Unavailable);
    REQUIRE(start_check(2));
    REQUIRE(log.wait_for_connected(2));
    CHECK_FALSE(agent->is_server_connected());

    server.set_mode(LoopbackServer::Mode::Ok);
    REQUIRE(start_check(3));
    REQUIRE(log.wait_for_connected(3));
    CHECK(agent->is_server_connected());

    std::lock_guard<std::mutex> lock(log.mutex);
    CHECK(log.connected == std::vector<std::pair<int, int>>{{0, 200}, {-1, 503}, {0, 200}});
    CHECK(log.http_errors == std::vector<unsigned>{503});
}

TEST_CASE_METHOD(HealthCheckFixture, "A refresh while a health check is in flight starts no second check", "[OrcaCloudServiceAgent]")
{
    server.set_mode(LoopbackServer::Mode::Silent);

    agent->refresh_connection();
    REQUIRE(server.wait_for_accepts(1, 5s));

    agent->refresh_connection();
    agent->refresh_connection();
    CHECK_FALSE(server.wait_for_accepts(2, 200ms));
}

TEST_CASE_METHOD(HealthCheckFixture, "Stopping the health check cancels the request in flight", "[OrcaCloudServiceAgent]")
{
    server.set_mode(LoopbackServer::Mode::Silent);
    queue_callbacks();

    agent->refresh_connection();
    REQUIRE(server.wait_for_accepts(1, 5s));

    const auto start = std::chrono::steady_clock::now();
    agent->stop_health_check();
    // Well under the request's 30 s timeout.
    CHECK(std::chrono::steady_clock::now() - start < 5s);
    CHECK(agent->refresh_connection() == BAMBU_NETWORK_ERR_CANCELED);

    std::lock_guard<std::mutex> lock(log.mutex);
    CHECK(log.connected.empty());
    CHECK(log.http_errors.empty());
    CHECK(log.queued.empty());
}

TEST_CASE_METHOD(HealthCheckFixture, "Connecting to the server reports the result synchronously", "[OrcaCloudServiceAgent]")
{
    sign_in("test-user");
    server.set_mode(LoopbackServer::Mode::Ok);
    CHECK(agent->connect_server() == BAMBU_NETWORK_SUCCESS);
    CHECK(agent->is_server_connected());

    server.set_mode(LoopbackServer::Mode::Unavailable);
    CHECK(agent->connect_server() == BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);
    CHECK_FALSE(agent->is_server_connected());
}

TEST_CASE_METHOD(HealthCheckFixture, "A health check result queued before stopping is still delivered and nothing is queued after", "[OrcaCloudServiceAgent]")
{
    server.set_mode(LoopbackServer::Mode::Ok);
    queue_callbacks();

    agent->refresh_connection();
    REQUIRE(log.wait_for_queued(1));
    agent->stop_health_check();

    std::function<void()> task;
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        REQUIRE(log.queued.size() == 1);
        task = log.queued.front();
    }
    // The GUI may run a task it queued after the agent is gone; the task must not need the agent.
    agent.reset();
    task();

    std::lock_guard<std::mutex> lock(log.mutex);
    CHECK(log.connected == std::vector<std::pair<int, int>>{{0, 200}});
}

TEST_CASE_METHOD(HealthCheckFixture, "The health check does no token work", "[OrcaCloudServiceAgent]")
{
    // A non-JWT access token has no expiry, so the session reads as due for a refresh.
    REQUIRE(agent->set_user_session(flat_session_json({{"refresh_token", "test-refresh-token"}}), false));
    server.set_mode(LoopbackServer::Mode::Ok);

    REQUIRE(start_check(1));
    REQUIRE(log.wait_for_connected(1));
    CHECK(agent->connect_server() == BAMBU_NETWORK_SUCCESS);

    const auto requests = server.requests();
    REQUIRE(requests.size() == 2);
    for (const auto& request : requests) {
        CHECK(boost::starts_with(request.request_line, "GET /api/v1/health "));
        CHECK_FALSE(request.has_authorization);
    }
    CHECK(agent->is_user_login());
    CHECK(agent->get_access_token() == "test-token");
}

TEST_CASE_METHOD(HealthCheckFixture, "A token request made while start() refreshes waits for it instead of refreshing again", "[OrcaCloudServiceAgent]")
{
    // A session saved by a previous run: start() refreshes it on its own thread.
    agent->persist_user_secret(nlohmann::json{{"refresh_token", "stored-refresh-token"}, {"user_id", "test-user-id"}}.dump());
    const std::string access_token = FAR_FUTURE_JWT;
    server.set_session_body(nlohmann::json{{"access_token", access_token},
                                           {"refresh_token", "rotated-refresh-token"},
                                           {"user_id", "test-user-id"}}.dump());
    server.set_mode(LoopbackServer::Mode::Session);

    REQUIRE(agent->start() == BAMBU_NETWORK_SUCCESS);
    CHECK(agent->ensure_token_fresh("test"));
    CHECK(agent->get_access_token() == access_token);

    size_t token_posts = 0;
    for (const auto& request : server.requests())
        if (boost::starts_with(request.request_line, "POST /auth/v1/token"))
            ++token_posts;
    CHECK(token_posts == 1);
}

namespace {

// An Orca cloud profile id; the cloud names profiles by UUID.
constexpr const char* PROFILE_ID = "3f9c1d2e-8b7a-4c55-9e10-6a2b4c8d1f07";

// A loopback URL nothing listens on, so a request to it fails before any HTTP exchange.
std::string closed_port_url()
{
    boost::asio::io_context io;
    tcp::acceptor           acceptor(io, tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 0));
    const unsigned short    port = acceptor.local_endpoint().port();
    acceptor.close();
    return "http://127.0.0.1:" + std::to_string(port);
}

} // namespace

TEST_CASE_METHOD(HealthCheckFixture, "Deleting a profile succeeds once the cloud has no such profile", "[OrcaCloudServiceAgent]")
{
    // Deleted now, nothing to delete, or the gateway's own answer that this account owns no such profile.
    const auto [status, body] = GENERATE(table<std::string, std::string>({
        {"200 OK", R"({"status":"ok","deleted":["3f9c1d2e-8b7a-4c55-9e10-6a2b4c8d1f07"]})"},
        {"204 No Content", ""},
        {"404 Not Found", R"({"status":"failed","failed":["3f9c1d2e-8b7a-4c55-9e10-6a2b4c8d1f07"]})"},
    }));
    server.set_reply(status, body);

    CHECK(agent->delete_setting(PROFILE_ID) == BAMBU_NETWORK_SUCCESS);
    const auto requests = server.requests();
    REQUIRE(requests.size() == 1);
    CHECK(boost::starts_with(requests[0].request_line, std::string("DELETE /api/v1/sync/delete?resource=profiles&id=") + PROFILE_ID));
}

TEST_CASE_METHOD(HealthCheckFixture, "Deleting a profile fails on any other answer, so it is tried again", "[OrcaCloudServiceAgent]")
{
    // A 404 the gateway didn't write, for example from a proxy, says nothing about the profile.
    const auto [status, body] = GENERATE(table<std::string, std::string>({
        {"404 Not Found", "<html>Not Found</html>"},
        {"400 Bad Request", R"({"error":"invalid_request"})"},
        {"500 Internal Server Error", ""},
        {"207 Multi-Status", R"({"status":"partial_failure"})"},
        // Malformed bodies and a status of the wrong type are retried, not fatal.
        {"404 Not Found", R"({"status":null})"},
        {"404 Not Found", R"({"status":404})"},
        {"404 Not Found", R"({"status":)"},
    }));
    server.set_reply(status, body);

    CHECK(agent->delete_setting(PROFILE_ID) != BAMBU_NETWORK_SUCCESS);
}

TEST_CASE_METHOD(HealthCheckFixture, "Deleting an id that can't name a cloud profile succeeds without a request", "[OrcaCloudServiceAgent]")
{
    // A system preset's 16-character id, an older short one, and an empty id.
    const std::string id = GENERATE(as<std::string>{}, "RcBNzytWgwRrwXXz", "OGFSA04", "");

    CHECK(agent->delete_setting(id) == BAMBU_NETWORK_SUCCESS);
    CHECK(server.requests().empty());
}

TEST_CASE_METHOD(HealthCheckFixture, "A delete that can't reach the server fails and reports status 0, not 404", "[OrcaCloudServiceAgent]")
{
    agent->set_api_base_url(closed_port_url());

    CHECK(agent->delete_setting(PROFILE_ID) != BAMBU_NETWORK_SUCCESS);
    CHECK(log.http_errors == std::vector<unsigned>{0});
}

TEST_CASE_METHOD(HealthCheckFixture, "A delete goes out only while the session belongs to its account", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    server.set_reply("204 No Content", "");

    CHECK(agent->delete_setting_as("B", PROFILE_ID) != BAMBU_NETWORK_SUCCESS);
    CHECK(server.requests().empty());

    CHECK(agent->delete_setting_as("A", PROFILE_ID) == BAMBU_NETWORK_SUCCESS);
    CHECK(server.requests().size() == 1);
}

TEST_CASE_METHOD(HealthCheckFixture, "A delete is not retried after a 401 when the refreshed session is another account's", "[OrcaCloudServiceAgent]")
{
    // A's session, whose stored refresh now yields B's session, as after another instance signed in as B.
    REQUIRE(agent->set_user_session(nlohmann::json{{"access_token", FAR_FUTURE_JWT}, {"refresh_token", "refresh-a"}, {"user_id", "A"}}, false));
    LoopbackServer auth_server;
    auth_server.set_session_body(nlohmann::json{{"access_token", FAR_FUTURE_JWT}, {"refresh_token", "refresh-b"}, {"user_id", "B"}}.dump());
    auth_server.set_mode(LoopbackServer::Mode::Session);
    agent->set_auth_base_url(auth_server.url());
    server.set_reply("401 Unauthorized", R"({"error":"unauthorized"})");

    CHECK(agent->delete_setting_as("A", PROFILE_ID) != BAMBU_NETWORK_SUCCESS);
    CHECK(server.requests().size() == 1);
    CHECK(agent->get_user_id() == "B");
}

TEST_CASE_METHOD(HealthCheckFixture, "Unsubscribing a bundle succeeds only on a 2xx answer", "[OrcaCloudServiceAgent]")
{
    const auto [status, expected] = GENERATE(table<std::string, bool>({
        {"200 OK", true},
        {"204 No Content", true},
        {"404 Not Found", false},
        {"500 Internal Server Error", false},
    }));
    server.set_reply(status, "");

    CHECK(agent->unsubscribe_bundle("bundle-1") == expected);
}

TEST_CASE_METHOD(HealthCheckFixture, "Unsubscribing a bundle fails when the server can't be reached", "[OrcaCloudServiceAgent]")
{
    agent->set_api_base_url(closed_port_url());

    CHECK_FALSE(agent->unsubscribe_bundle("bundle-1"));
}

namespace {

constexpr const char* SUBSCRIPTIONS_V1 = R"({"data":[{"id":"bundle-1","version":"1.0"}],"not_found":["gone"],"unauthorised":["private"]})";
constexpr const char* SUBSCRIPTIONS_V2 = R"({"data":[{"id":"bundle-1","version":"2.0"}],"not_found":[],"unauthorised":[]})";

struct SubscriptionPoll
{
    int                                              result{-1};
    std::vector<std::pair<std::string, std::string>> bundles;
    std::vector<std::string>                         not_found;
    std::vector<std::string>                         unauthorized;
};

SubscriptionPoll poll_subscriptions(OrcaCloudServiceAgent& agent)
{
    SubscriptionPoll poll;
    poll.result = agent.get_subscribed_bundles(&poll.bundles, poll.not_found, poll.unauthorized);
    return poll;
}

} // namespace

TEST_CASE_METHOD(HealthCheckFixture, "A subscription poll answered 304 returns the list received last", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    server.set_reply("200 OK", SUBSCRIPTIONS_V1, R"(W/"v1")");
    const SubscriptionPoll first = poll_subscriptions(*agent);
    REQUIRE(first.result == 0);
    CHECK(first.bundles == std::vector<std::pair<std::string, std::string>>{{"bundle-1", "1.0"}});

    server.set_reply("304 Not Modified", "", R"(W/"v1")");
    const SubscriptionPoll second = poll_subscriptions(*agent);
    CHECK(second.result == 0);
    CHECK(second.bundles == first.bundles);
    CHECK(second.not_found == std::vector<std::string>{"gone"});
    CHECK(second.unauthorized == std::vector<std::string>{"private"});
    CHECK(log.http_errors.empty());

    const auto requests = server.requests();
    REQUIRE(requests.size() == 2);
    CHECK(requests[0].if_none_match.empty());
    CHECK(requests[1].if_none_match == R"(W/"v1")");
}

TEST_CASE_METHOD(HealthCheckFixture, "A changed subscription list replaces the one received before", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    server.set_reply("200 OK", SUBSCRIPTIONS_V1, R"(W/"v1")");
    REQUIRE(poll_subscriptions(*agent).result == 0);

    server.set_reply("200 OK", SUBSCRIPTIONS_V2, R"(W/"v2")");
    const SubscriptionPoll changed = poll_subscriptions(*agent);
    CHECK(changed.result == 0);
    CHECK(changed.bundles == std::vector<std::pair<std::string, std::string>>{{"bundle-1", "2.0"}});

    server.set_reply("304 Not Modified", "", R"(W/"v2")");
    CHECK(poll_subscriptions(*agent).bundles == changed.bundles);
    const auto requests = server.requests();
    REQUIRE(requests.size() == 3);
    CHECK(requests[2].if_none_match == R"(W/"v2")");
}

TEST_CASE_METHOD(HealthCheckFixture, "A subscription list is revalidated only for the account that received it", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    server.set_reply("200 OK", SUBSCRIPTIONS_V1, R"(W/"v1")");
    REQUIRE(poll_subscriptions(*agent).result == 0);

    SECTION("another account signs in")
    {
        sign_in("B");
    }
    SECTION("the account signs out and back in")
    {
        agent->user_logout(false);
        sign_in("A");
    }

    server.set_reply("200 OK", SUBSCRIPTIONS_V2, R"(W/"v2")");
    CHECK(poll_subscriptions(*agent).result == 0);
    const auto requests = server.requests();
    REQUIRE(requests.size() == 2);
    CHECK(requests[1].if_none_match.empty());
}

TEST_CASE_METHOD(HealthCheckFixture, "A 304 for a subscription list never received fails", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    server.set_reply("304 Not Modified", "", R"(W/"v1")");

    const SubscriptionPoll poll = poll_subscriptions(*agent);
    CHECK(poll.result != 0);
    CHECK(poll.bundles.empty());
}

namespace {

// A signed-in account's preset folder holding one deleted preset's .info file, and the queue it scans into.
struct DeletedPresetFixture : HealthCheckFixture
{
    explicit DeletedPresetFixture(const std::string& setting_id)
    {
        fs::create_directories(info_path.parent_path());
        fs::ofstream(info_path) << "sync_info = delete\nuser_id = A\nsetting_id = " << setting_id << "\n";
        sign_in("A");
        queue.start_session("A");
    }

    // One sync start: the orphaned-.info scan, then a pass through the agent.
    void sync()
    {
        REQUIRE(queue_orphaned_info_files(queue, queue.generation(), user_dir.string()));
        send_cloud_deletes(queue, *agent);
    }

    ScopedTemporaryDir presets{"orca-deleted-preset"};
    fs::path           user_dir  = presets.path() / "user" / "A";
    fs::path           info_path = user_dir / "filament" / "PETG Fast.info";
    CloudDeleteQueue   queue;
};

} // namespace

TEST_CASE("A delete for an id that can't name a cloud profile is dropped with its .info", "[OrcaCloudServiceAgent]")
{
    // A system preset's id, queued by a printer delete in an earlier version.
    DeletedPresetFixture fixture("RcBNzytWgwRrwXXz");

    fixture.sync();

    CHECK(fixture.server.requests().empty());
    CHECK_FALSE(fs::exists(fixture.info_path));
    CHECK(fixture.queue.size() == 0);
}

TEST_CASE("A delete the gateway answers with a verified 404 is not sent again", "[OrcaCloudServiceAgent]")
{
    DeletedPresetFixture fixture(PROFILE_ID);
    fixture.server.set_reply("404 Not Found", R"({"status":"failed","failed":["3f9c1d2e-8b7a-4c55-9e10-6a2b4c8d1f07"]})");

    fixture.sync();
    fixture.sync();

    CHECK(fixture.server.requests().size() == 1);
    CHECK_FALSE(fs::exists(fixture.info_path));
    CHECK(fixture.queue.size() == 0);
}

TEST_CASE("A delete that fails to reach the gateway keeps its .info for a later attempt", "[OrcaCloudServiceAgent]")
{
    DeletedPresetFixture fixture(PROFILE_ID);
    fixture.agent->set_api_base_url(closed_port_url());

    fixture.sync();

    CHECK(fs::exists(fixture.info_path));
    CHECK(fixture.queue.size() == 1);
}

TEST_CASE_METHOD(HealthCheckFixture, "A session with no saved sync state pulls without a cursor", "[OrcaCloudServiceAgent]")
{
    // Nothing has been pulled yet, so there is no cursor to resume from.
    CHECK(agent->get_sync_state().last_sync_timestamp == 0);

    sign_in("user-a");
    server.set_reply("200 OK", R"({"upserts":[],"deletes":[],"next_cursor":0})");
    REQUIRE(agent->get_setting_list2("", nullptr, nullptr, nullptr) == BAMBU_NETWORK_SUCCESS);

    const auto requests = server.requests();
    REQUIRE(requests.size() == 1);
    CHECK(requests.front().request_line == "GET /api/v1/sync/pull HTTP/1.1");
}

TEST_CASE_METHOD(HealthCheckFixture, "A pull answered 304 keeps the sync state it had", "[OrcaCloudServiceAgent]")
{
    sign_in("user-a");
    server.set_reply("304 Not Modified", "");
    REQUIRE(agent->get_setting_list2("", nullptr, nullptr, nullptr) == BAMBU_NETWORK_SUCCESS);

    // Nothing changed, so there is still no cursor and none is written for the next session.
    CHECK(agent->get_sync_state().last_sync_timestamp == 0);
    CHECK_FALSE(fs::exists(dir.path() / "user" / "user-a" / "sync_state"));
}

namespace {

const std::chrono::steady_clock::time_point SYNC_T0 = std::chrono::steady_clock::time_point{} + 1000h;

using SubscriptionFetchSchedule = OrcaCloudServiceAgent::SubscriptionFetchSchedule;

} // namespace

TEST_CASE("The preset sync's first pass fetches the subscribed bundles", "[OrcaCloudServiceAgent][Subscriptions]")
{
    // Startup, sign-in and Sync Presets all start a new sync thread, which has not fetched yet.
    SubscriptionFetchSchedule schedule;
    CHECK(schedule.due(SYNC_T0));
}

TEST_CASE("A signed-in user's subscriptions are polled every 30 minutes even with no bundles", "[OrcaCloudServiceAgent][Subscriptions]")
{
    // A subscription made in the cloud pane or on another device is picked up by this poll, whatever the current
    // bundle list holds.
    SubscriptionFetchSchedule schedule;
    schedule.note_attempt(SYNC_T0);
    CHECK_FALSE(schedule.due(SYNC_T0 + 29min));
    CHECK(schedule.due(SYNC_T0 + 30min));
}

TEST_CASE("A request within a minute of the last poll waits for the minute to pass", "[OrcaCloudServiceAgent][Subscriptions]")
{
    SubscriptionFetchSchedule schedule;
    schedule.note_attempt(SYNC_T0);
    schedule.request();

    // Asking whether a fetch is due does not consume the request, so repeated ticks keep it until the minute is up.
    CHECK_FALSE(schedule.due(SYNC_T0 + 59s));
    CHECK_FALSE(schedule.due(SYNC_T0 + 59s));
    CHECK(schedule.due(SYNC_T0 + 1min));
}

TEST_CASE("A request made while a fetch is running is served by the next pass and then cleared", "[OrcaCloudServiceAgent][Subscriptions]")
{
    SubscriptionFetchSchedule schedule;
    schedule.note_attempt(SYNC_T0); // a fetch starts
    schedule.request();             // the window gains focus while it runs

    // Not dropped, but still throttled to once a minute.
    CHECK_FALSE(schedule.due(SYNC_T0 + 59s));
    CHECK(schedule.due(SYNC_T0 + 1min));

    // The pass the request asked for runs; any further request would have to be made again.
    schedule.note_attempt(SYNC_T0 + 1min);
    CHECK_FALSE(schedule.due(SYNC_T0 + 1min + 1s));
    CHECK(schedule.due(SYNC_T0 + 31min));
}

TEST_CASE("A pass that cannot fetch records no attempt", "[OrcaCloudServiceAgent][Subscriptions]")
{
    // Signed out or without a preset bundle, the loop evaluates the schedule but skips the fetch, so it never records
    // an attempt: the request keeps its place and is served by the first pass that can fetch.
    SubscriptionFetchSchedule schedule;
    schedule.note_attempt(SYNC_T0);
    schedule.request();

    CHECK_FALSE(schedule.due(SYNC_T0 + 30s));
    REQUIRE(schedule.last_attempt == SYNC_T0);

    // The request survives the skipped pass and is due once the minute since the real attempt is up.
    CHECK(schedule.due(SYNC_T0 + 1min));
}

TEST_CASE("A failed fetch waits for the next slot instead of retrying on every tick", "[OrcaCloudServiceAgent][Subscriptions]")
{
    // The attempt is recorded as it starts, so a failing server is polled again only after the fallback, not on each
    // half-second tick.
    SubscriptionFetchSchedule schedule;
    schedule.note_attempt(SYNC_T0);
    CHECK_FALSE(schedule.due(SYNC_T0 + 1s));
    CHECK_FALSE(schedule.due(SYNC_T0 + 59s));
    CHECK(schedule.due(SYNC_T0 + 30min));
}

namespace {

constexpr const char* GCODE_BODY = "; generated by a slicer\nG28\n";

fs::path write_gcode_file(const ScopedTemporaryDir& dir, const std::string& name, const std::string& content)
{
    const fs::path path = dir.path() / name;
    fs::ofstream     out(path, std::ios::binary);
    out << content;
    return path;
}

// The path and query from a recorded request line, e.g. "/api/v1/printers?x=1".
std::string request_target(const std::string& request_line)
{
    const auto method_end = request_line.find(' ');
    if (method_end == std::string::npos)
        return {};
    const auto target_end = request_line.find(' ', method_end + 1);
    return request_line.substr(method_end + 1, target_end == std::string::npos ? std::string::npos : target_end - method_end - 1);
}

} // namespace

TEST_CASE_METHOD(HealthCheckFixture, "A cloud print upload names the file and puts it with the pre-signed URL and headers, and no bearer", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    const fs::path gcode = write_gcode_file(dir, "Cube.gcode", GCODE_BODY);

    nlohmann::json upload = {
        {"job_id", "job-1"},
        {"upload_url", server.url() + "/upload?sig=x"},
        {"upload_headers", {{"x-amz-meta-job", "job-1"}}},
        {"expires_at", 1763014145},
        {"max_bytes", 209715200}
    };
    server.set_replies({{"200 OK", upload.dump()}, {"200 OK", ""}});

    std::string       job_id;
    CloudRequestError error;
    CHECK(agent->upload_gcode_via_cloud("dev-1", gcode.string(), "My cube.gcode", &job_id, nullptr, nullptr, &error) == BAMBU_NETWORK_SUCCESS);
    CHECK(job_id == "job-1");
    CHECK(error.code == 0);

    const auto requests = server.requests();
    REQUIRE(requests.size() == 2);
    CHECK(request_target(requests[0].request_line) == "/api/v1/printers/dev-1/print-jobs/uploads");
    CHECK(requests[0].has_authorization);
    CHECK(nlohmann::json::parse(requests[0].body) == nlohmann::json{{"filename", "My cube.gcode"}});
    CHECK(request_target(requests[1].request_line) == "/upload?sig=x");
    CHECK_FALSE(requests[1].has_authorization);
    CHECK(requests[1].storage_meta == "job-1");
    CHECK(requests[1].content_type == "text/x.gcode");
    CHECK(requests[1].body == GCODE_BODY);
}

TEST_CASE_METHOD(HealthCheckFixture, "A pre-signed upload failure reports the Cloud's code and message", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    const fs::path gcode = write_gcode_file(dir, "Cube.gcode", GCODE_BODY);

    // Only 503 PRINT_JOB_UPLOAD_NOT_CONFIGURED selects the single-request route.
    const auto [status, body, expected_name, expected_code, expected_message, expected_http] = GENERATE(table<std::string, std::string, std::string, uint32_t, std::string, unsigned>({
        {"403 Forbidden", R"({"error":{"code":"FORBIDDEN","message":"operator access is required"}})", "FORBIDDEN", 0u, "operator access is required", 403},
        {"503 Service Unavailable", R"({"error":{"code":"CONNECTOR_OFFLINE"}})", "CONNECTOR_OFFLINE", 0u, "", 503},
        {"503 Service Unavailable", R"({"error":{"code":2264940545}})", "", 2264940545u, "", 503},
    }));
    server.set_reply(status, body);

    std::string       job_id;
    CloudRequestError error;
    CHECK(agent->upload_gcode_via_cloud("dev-1", gcode.string(), "My cube.gcode", &job_id, nullptr, nullptr, &error) == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(error.name == expected_name);
    CHECK(error.code == expected_code);
    CHECK(error.message == expected_message);
    CHECK(error.http_code == expected_http);
    CHECK(server.requests().size() == 1);
}

TEST_CASE_METHOD(HealthCheckFixture, "A cloud print request that never reaches the server is a connection failure", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    const fs::path gcode = write_gcode_file(dir, "Cube.gcode", GCODE_BODY);
    agent->set_api_base_url(closed_port_url());

    std::string       job_id;
    CloudRequestError error;
    CHECK(agent->upload_gcode_via_cloud("dev-1", gcode.string(), "My cube.gcode", &job_id, nullptr, nullptr, &error) == BAMBU_NETWORK_ERR_CONNECT_FAILED);
    CHECK(error.code == 0);
    CHECK(error.http_code == 0);
    CHECK(server.requests().empty());
}

TEST_CASE_METHOD(HealthCheckFixture, "An unavailable pre-signed upload falls back to one single-request POST", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    const fs::path gcode = write_gcode_file(dir, "Cube.gcode", GCODE_BODY);

    const std::string unconfigured = GENERATE(as<std::string>{},
        R"({"error":{"code":"PRINT_JOB_UPLOAD_NOT_CONFIGURED","message":"no storage"}})",
        R"({"error":{"code":2264940568}})");
    server.set_replies({
        {"503 Service Unavailable", unconfigured},
        {"200 OK", R"({"job_id":"job-fallback","filename":"My cube.gcode","size":28})"},
    });

    std::string       job_id;
    CloudRequestError error;
    CHECK(agent->upload_gcode_via_cloud("dev-1", gcode.string(), "My cube.gcode", &job_id, nullptr, nullptr, &error) == BAMBU_NETWORK_SUCCESS);
    CHECK(job_id == "job-fallback");
    CHECK(error.code == 0);

    const auto requests = server.requests();
    REQUIRE(requests.size() == 2);
    CHECK(request_target(requests[0].request_line) == "/api/v1/printers/dev-1/print-jobs/uploads");
    CHECK(request_target(requests[1].request_line) ==
          "/api/v1/printers/dev-1/print-jobs?filename=My%20cube.gcode&start=false&stage=false");
    CHECK(requests[1].has_authorization);
    CHECK(requests[1].content_type == "text/x.gcode");
    CHECK(requests[1].body == GCODE_BODY);
}

TEST_CASE_METHOD(HealthCheckFixture, "A cloud sliced project uploads as a .gcode.3mf", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    const std::string project_body = "PK\003\004sliced project";
    const fs::path    project      = write_gcode_file(dir, "Cube.3mf", project_body);

    nlohmann::json upload = {
        {"job_id", "job-1"},
        {"upload_url", server.url() + "/upload?sig=x"},
        {"expires_at", 1763014145},
        {"max_bytes", 209715200}
    };
    server.set_replies({{"200 OK", upload.dump()}, {"200 OK", ""}});

    std::string       job_id;
    CloudRequestError error;
    CHECK(agent->upload_gcode_via_cloud("dev-1", project.string(), "Cube.gcode.3mf", &job_id, nullptr, nullptr, &error) == BAMBU_NETWORK_SUCCESS);
    CHECK(job_id == "job-1");
    {
        const auto requests = server.requests();
        REQUIRE(requests.size() == 2);
        CHECK(request_target(requests[1].request_line) == "/upload?sig=x");
        CHECK(requests[1].content_type == "model/3mf");
        CHECK(requests[1].body == project_body);
    }

    // The single-request fallback sends the same name and type.
    server.set_replies({
        {"503 Service Unavailable", R"({"error":{"code":2264940568}})"},
        {"200 OK", R"({"job_id":"job-project","filename":"Cube.gcode.3mf","size":17})"},
    });
    job_id.clear();
    CHECK(agent->upload_gcode_via_cloud("dev-1", project.string(), "Cube.gcode.3mf", &job_id, nullptr, nullptr, &error) == BAMBU_NETWORK_SUCCESS);
    CHECK(job_id == "job-project");

    const auto requests = server.requests();
    REQUIRE(requests.size() == 4);
    CHECK(request_target(requests[3].request_line) ==
          "/api/v1/printers/dev-1/print-jobs?filename=Cube.gcode.3mf&start=false&stage=false");
    CHECK(requests[3].content_type == "model/3mf");
    CHECK(requests[3].body == project_body);
}

TEST_CASE_METHOD(HealthCheckFixture, "A print file over the Cloud's size limit is refused before any request", "[OrcaCloudServiceAgent]")
{
    sign_in("A");

    // A sparse file reports the size without allocating the blocks.
    const fs::path oversized = dir.path() / "Oversized.gcode";
    { fs::ofstream out(oversized); }
    fs::resize_file(oversized, 209715201); // one byte over the 200 MiB limit

    std::string       job_id;
    CloudRequestError error;
    CHECK(agent->upload_gcode_via_cloud("dev-1", oversized.string(), "Oversized.gcode", &job_id, nullptr, nullptr, &error) ==
          BAMBU_NETWORK_ERR_FILE_OVER_SIZE);
    CHECK(job_id.empty());
    CHECK(error.code == 0);
    CHECK(error.http_code == 0);
    CHECK(server.requests().empty());
}

TEST_CASE_METHOD(HealthCheckFixture, "A failed single-request upload reports the Cloud's code and message", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    const fs::path gcode = write_gcode_file(dir, "Cube.gcode", GCODE_BODY);

    server.set_replies({
        {"503 Service Unavailable", R"({"error":{"code":"PRINT_JOB_UPLOAD_NOT_CONFIGURED"}})"},
        {"413 Payload Too Large", R"({"error":{"code":"PAYLOAD_TOO_LARGE","message":"the uploaded G-code is over 200 MiB"}})"},
    });

    std::string       job_id = "unchanged";
    CloudRequestError error;
    CHECK(agent->upload_gcode_via_cloud("dev-1", gcode.string(), "My cube.gcode", &job_id, nullptr, nullptr, &error) == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(job_id == "unchanged");
    CHECK(error.name == "PAYLOAD_TOO_LARGE");
    CHECK(error.code == 0);
    CHECK(error.message == "the uploaded G-code is over 200 MiB");
    CHECK(error.http_code == 413);
}

TEST_CASE_METHOD(HealthCheckFixture, "Storing a cloud print job starts nothing and returns the command's sequence_id", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    server.set_reply("200 OK", R"({"accepted":true,"job_id":"job-1","sequence_id":"2004211337","filename":"Cube.gcode.3mf","size":28})");

    CloudRequestError error;
    std::string       sequence_id;
    CHECK(agent->store_cloud_print_job("dev-1", "job-1", "Cube.gcode.3mf", &sequence_id, &error) == BAMBU_NETWORK_SUCCESS);
    CHECK(error.code == 0);
    CHECK(error.name.empty());
    CHECK(sequence_id == "2004211337");

    const auto requests = server.requests();
    REQUIRE(requests.size() == 1);
    CHECK(request_target(requests[0].request_line) == "/api/v1/printers/dev-1/print-jobs/job-1/start");
    CHECK(requests[0].has_authorization);
    // The plate, the filament mapping and the job options belong to the start command that follows.
    CHECK(nlohmann::json::parse(requests[0].body) == nlohmann::json{{"filename", "Cube.gcode.3mf"}, {"start", false}});
}

TEST_CASE_METHOD(HealthCheckFixture, "The Cloud must accept a store and name its command", "[OrcaCloudServiceAgent]")
{
    sign_in("A");

    const std::string body = GENERATE(as<std::string>{},
        R"({"accepted":false,"sequence_id":"1"})",
        R"({"accepted":"true","sequence_id":"1"})",
        R"({"accepted":null,"sequence_id":"1"})",
        R"({"accepted":true})",
        R"({})",
        R"(not json)");
    server.set_reply("200 OK", body);

    CloudRequestError error;
    std::string       sequence_id = "stale";
    CHECK(agent->store_cloud_print_job("dev-1", "job-1", "Cube.gcode", &sequence_id, &error) == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(sequence_id.empty());
    // A malformed success is not an HTTP refusal; the caller gets the generic send text.
    CHECK(error.code == 0);
    CHECK(error.http_code == 0);
}

TEST_CASE_METHOD(HealthCheckFixture, "Storing a cloud print job reports a 409 as a print-job outcome, not a preset conflict", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    const std::string name = GENERATE(as<std::string>{}, "PRINT_JOB_REPLACED", "PROJECT_FILE_UNSUPPORTED", "CONNECTOR_OFFLINE");
    server.set_reply("409 Conflict", nlohmann::json{{"error", {{"code", name}, {"message", "refused"}}}}.dump());

    CloudRequestError error;
    std::string       sequence_id;
    CHECK(agent->store_cloud_print_job("dev-1", "job-1", "Cube.gcode", &sequence_id, &error) == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(error.name == name);
    CHECK(error.message == "refused");
    CHECK(error.http_code == 409);
    // The generic HTTP-error callback would show this as a preset sync conflict.
    CHECK(log.http_errors.empty());
}

TEST_CASE_METHOD(HealthCheckFixture, "A cloud command answered 409 reports its OPCP code without a preset conflict", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    server.set_reply("409 Conflict", R"({"error":{"code":2264940555,"message":"the printer has no cloud session"}})");

    CloudRequestError error;
    CHECK(agent->send_printer_command("dev-1", R"({"print":{"command":"pause"}})", &error) == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(error.code == 2264940555u);
    CHECK(error.message == "the printer has no cloud session");
    CHECK(error.http_code == 409);
    CHECK(log.http_errors.empty());
}

TEST_CASE_METHOD(HealthCheckFixture, "A cloud print-job failure reports only a code the Cloud gives", "[OrcaCloudServiceAgent]")
{
    sign_in("A");

    const auto [reply, expected_name, expected_code, expected_message] = GENERATE(table<std::string, std::string, uint32_t, std::string>({
        {R"({"error":{"code":"PRINTER_BUSY","message":"printing"}})", "PRINTER_BUSY", 0u, "printing"},
        {R"({"error":{"code":2147500046,"message":"too large"}})", "", 2147500046u, "too large"},
        // A code word is upper case, digits and underscores.
        {R"({"error":{"code":"printer busy","message":"ignored"}})", "", 0u, ""},
        {R"({"error":{"code":""}})", "", 0u, ""},
        // The gateway's other error shapes carry no code.
        {R"({"error":"forbidden"})", "", 0u, ""},
        {R"({"code":2264940555})", "", 0u, ""},
        // A number must fit the unsigned 32-bit wire range ...
        {R"({"error":{"code":4294967296}})", "", 0u, ""},
        {R"({"error":{"code":-1}})", "", 0u, ""},
        // ... and zero means no error, so it carries no catalogue entry.
        {R"({"error":{"code":0,"message":"ignored"}})", "", 0u, ""},
        // Malformed bodies are not errors the caller can act on by code.
        {"<html>Not Found</html>", "", 0u, ""},
    }));

    server.set_reply("400 Bad Request", reply);

    CloudRequestError error;
    std::string       sequence_id;
    CHECK(agent->store_cloud_print_job("dev-1", "job-1", "Cube.gcode", &sequence_id, &error) == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(error.name == expected_name);
    CHECK(error.code == expected_code);
    CHECK(error.message == expected_message);
    CHECK(error.http_code == 400);
}

TEST_CASE_METHOD(HealthCheckFixture, "A cloud printer list takes presence from the relay, not the status checkpoint", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    // Taken from an OPCP printer list entry: the checkpoint is a stored status, the relay is presence.
    server.set_reply("200 OK", R"({
        "data": [
            {"id": "printer-relay-online", "name": "Relay online", "model": "C11", "access_role": "owner",
             "relay": {"connector_online": true},
             "status_snapshot": {"status": {"connection": {"state": "printing"}, "job": {"state": "printing"}}}},
            {"id": "printer-relay-unknown", "name": "Relay unknown", "model": "C11", "access_role": "operator",
             "relay": null,
             "status_snapshot": {"status": {"connection": {"state": "online"}, "job": {"state": "idle"}}}},
            {"id": "printer-no-role", "name": "No role", "access_role": "",
             "relay": {"connector_online": true}}
        ]
    })");

    unsigned int http_code = 0;
    std::string  body;
    REQUIRE(agent->get_user_print_info(&http_code, &body) == BAMBU_NETWORK_SUCCESS);
    CHECK(http_code == 200);

    std::map<std::string, nlohmann::json> by_id;
    const nlohmann::json                  devices = nlohmann::json::parse(body)["devices"];
    for (const auto& device : devices)
        by_id[device["dev_id"].get<std::string>()] = device;
    REQUIRE(by_id.size() == 2);

    REQUIRE(by_id.count("printer-relay-online") == 1);
    CHECK(by_id.at("printer-relay-online")["dev_online"] == true);
    // The checkpoint's job state is still what task_status reports.
    CHECK(by_id.at("printer-relay-online")["task_status"] == "printing");

    REQUIRE(by_id.count("printer-relay-unknown") == 1);
    CHECK(by_id.at("printer-relay-unknown")["dev_online"] == true);

    CHECK(by_id.count("printer-no-role") == 0);
}

TEST_CASE_METHOD(HealthCheckFixture, "A cloud printer's camera orientation comes from its status checkpoint", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    server.set_reply("200 OK", R"({
        "data": [
            {"id": "printer-turned", "name": "Turned", "access_role": "owner",
             "relay": {"connector_online": true},
             "status_snapshot": {"status": {"connection": {"state": "online"}, "camera": {"flip_h": true, "flip_v": false, "rotation": 270}}}},
            {"id": "printer-defaults", "name": "Defaults", "access_role": "owner",
             "relay": {"connector_online": true},
             "status_snapshot": {"status": {"camera": {"rotation": 45}}}}
        ]
    })");

    unsigned int http_code = 0;
    std::string  body;
    REQUIRE(agent->get_user_print_info(&http_code, &body) == BAMBU_NETWORK_SUCCESS);
    CHECK(http_code == 200);

    bool flip_horizontal = false;
    bool flip_vertical   = true;
    int  rotation        = 0;
    REQUIRE(agent->printer_camera_orientation("printer-turned", flip_horizontal, flip_vertical, rotation));
    CHECK(flip_horizontal);
    CHECK_FALSE(flip_vertical);
    CHECK(rotation == 270);

    // A missing field is its default, and a rotation other than a quarter turn is read as 0.
    REQUIRE(agent->printer_camera_orientation("printer-defaults", flip_horizontal, flip_vertical, rotation));
    CHECK_FALSE(flip_horizontal);
    CHECK_FALSE(flip_vertical);
    CHECK(rotation == 0);

    // An unknown printer has no orientation to report.
    CHECK_FALSE(agent->printer_camera_orientation("printer-unknown", flip_horizontal, flip_vertical, rotation));
}

TEST_CASE_METHOD(HealthCheckFixture, "A cloud printer's camera orientation clears when its checkpoint or session loses it", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    server.set_reply("200 OK", R"({
        "data": [
            {"id": "printer-1", "name": "P", "access_role": "owner",
             "relay": {"connector_online": true},
             "status_snapshot": {"status": {"camera": {"flip_h": true, "flip_v": true, "rotation": 90}}}}
        ]
    })");

    unsigned int http_code = 0;
    std::string  body;
    REQUIRE(agent->get_user_print_info(&http_code, &body) == BAMBU_NETWORK_SUCCESS);
    bool flip_horizontal = false;
    bool flip_vertical   = false;
    int  rotation        = 0;
    REQUIRE(agent->printer_camera_orientation("printer-1", flip_horizontal, flip_vertical, rotation));
    CHECK(flip_horizontal);
    CHECK(flip_vertical);
    CHECK(rotation == 90);

    // A later checkpoint with no camera object clears the stored orientation.
    server.set_reply("200 OK", R"({
        "data": [
            {"id": "printer-1", "name": "P", "access_role": "owner",
             "relay": {"connector_online": true},
             "status_snapshot": {"status": {"connection": {"state": "online"}}}}
        ]
    })");
    REQUIRE(agent->get_user_print_info(&http_code, &body) == BAMBU_NETWORK_SUCCESS);
    CHECK_FALSE(agent->printer_camera_orientation("printer-1", flip_horizontal, flip_vertical, rotation));

    // The printer's own status endpoint also fills the orientation.
    server.set_reply("200 OK", R"({
        "id": "printer-2", "access_role": "owner",
        "connectors": [{"revoked_time": null, "capabilities": {"webrtc_files": true}}],
        "status_snapshot": {"status": {"camera": {"flip_h": false, "flip_v": true, "rotation": 180}}}
    })");
    REQUIRE(agent->printer_serves_files("printer-2") == true);
    REQUIRE(agent->printer_camera_orientation("printer-2", flip_horizontal, flip_vertical, rotation));
    CHECK_FALSE(flip_horizontal);
    CHECK(flip_vertical);
    CHECK(rotation == 180);

    // Signing out forgets the orientation with the account's printer state.
    agent->clear_session();
    CHECK_FALSE(agent->printer_camera_orientation("printer-2", flip_horizontal, flip_vertical, rotation));
}

TEST_CASE_METHOD(HealthCheckFixture, "A cloud printer is recognized by its model id and never by its model's name", "[OrcaCloudServiceAgent]")
{
    sign_in("A");
    server.set_reply("200 OK", R"({
        "data": [
            {"id": "id-and-name", "name": "A", "access_role": "owner",
             "model": "Workshop printer", "model_id": "custom-generic-klipper-printer"},
            {"id": "id-only", "name": "B", "access_role": "owner", "model": null, "model_id": "my_klipper_01"},
            {"id": "name-only", "name": "C", "access_role": "owner", "model": "Generic Klipper Printer", "model_id": null},
            {"id": "neither", "name": "D", "access_role": "owner", "model": null}
        ]
    })");

    unsigned int http_code = 0;
    std::string  body;
    REQUIRE(agent->get_user_print_info(&http_code, &body) == BAMBU_NETWORK_SUCCESS);

    std::map<std::string, std::string> model_of;
    const nlohmann::json               devices = nlohmann::json::parse(body)["devices"];
    for (const auto& device : devices)
        model_of[device["dev_id"].get<std::string>()] = device.value("dev_model_name", "(none)");

    CHECK(model_of == std::map<std::string, std::string>{
                          {"id-and-name", "custom-generic-klipper-printer"},
                          {"id-only", "my_klipper_01"},
                          {"name-only", "(none)"},
                          {"neither", "(none)"},
                      });
}

TEST_CASE("An Orca Cloud print error marker round-trips the full unsigned code", "[OrcaCloudServiceAgent]")
{
    const std::string encoded = OrcaCloudPrintError::encode(0x80004005u, 409);
    CHECK(encoded == "orca-cloud-opcp:v1:code=80004005;status=409");

    const auto marked = OrcaCloudPrintError::parse(encoded);
    REQUIRE(marked.has_value());
    CHECK(marked->code == 0x80004005u);
    CHECK(marked->http_status == 409);
}

TEST_CASE("An Orca Cloud print error marker can carry only an HTTP status", "[OrcaCloudServiceAgent]")
{
    const std::string encoded = OrcaCloudPrintError::encode(0, 503);
    CHECK(encoded == "orca-cloud-opcp:v1:code=00000000;status=503");

    const auto marked = OrcaCloudPrintError::parse(encoded);
    REQUIRE(marked.has_value());
    CHECK(marked->code == 0);
    CHECK(marked->http_status == 503);
}

TEST_CASE("An Orca Cloud print error marker carries the Cloud's code word", "[OrcaCloudServiceAgent]")
{
    const std::string encoded = OrcaCloudPrintError::encode(0, 409, "PRINT_JOB_REPLACED");
    CHECK(encoded == "orca-cloud-opcp:v1:code=00000000;status=409;name=PRINT_JOB_REPLACED");

    const auto marked = OrcaCloudPrintError::parse(encoded);
    REQUIRE(marked.has_value());
    CHECK(marked->code == 0);
    CHECK(marked->http_status == 409);
    CHECK(marked->name == "PRINT_JOB_REPLACED");

    // Anything but a code word is left out, so the marker keeps its exact form.
    CHECK(OrcaCloudPrintError::encode(0, 409, "no; such=word") == OrcaCloudPrintError::encode(0, 409));
}

TEST_CASE("Only an exact Orca Cloud print error marker is parsed", "[OrcaCloudServiceAgent]")
{
    CHECK_FALSE(OrcaCloudPrintError::parse("orca-cloud-opcp:v1:code=80004005;status=409;name=").has_value());
    CHECK_FALSE(OrcaCloudPrintError::parse("orca-cloud-opcp:v1:code=80004005;status=409;name=lower").has_value());
    CHECK_FALSE(OrcaCloudPrintError::parse("orca-cloud-opcp:v1:code=80004005;name=BUSY;status=409").has_value());
    CHECK_FALSE(OrcaCloudPrintError::parse("").has_value());
    CHECK_FALSE(OrcaCloudPrintError::parse("Print started").has_value());
    CHECK_FALSE(OrcaCloudPrintError::parse("orca-cloud-opcp:v1").has_value());
    CHECK_FALSE(OrcaCloudPrintError::parse("orca-cloud-opcp:v1:code=80004005").has_value());
    CHECK_FALSE(OrcaCloudPrintError::parse("orca-cloud-opcp:v1:code=8000400;status=409").has_value());
    CHECK_FALSE(OrcaCloudPrintError::parse("orca-cloud-opcp:v1:code=8000400G;status=409").has_value());
    CHECK_FALSE(OrcaCloudPrintError::parse("orca-cloud-opcp:v1:code=8000400a;status=409").has_value()); // encoder emits uppercase
    CHECK_FALSE(OrcaCloudPrintError::parse("orca-cloud-opcp:v1:code=80004005;status=40x").has_value());
    CHECK_FALSE(OrcaCloudPrintError::parse("orca-cloud-opcp:v1:code=80004005;status=409x").has_value());
    CHECK_FALSE(OrcaCloudPrintError::parse("orca-cloud-opcp:v1:code=80004005;status=1000").has_value());
    CHECK_FALSE(OrcaCloudPrintError::parse("orca-cloud-opcp:v1:code=80004005;status=000").has_value());
    CHECK_FALSE(OrcaCloudPrintError::parse("orca-cloud-opcp:v1:code=00000000;status=0").has_value());
    CHECK_FALSE(OrcaCloudPrintError::parse("orca-cloud-opcp:v1:code=80004005;status=409 ").has_value());
    CHECK_FALSE(OrcaCloudPrintError::parse("vendor: code=80004005;status=409").has_value());
}
