#include "GatewayService.hpp"

#include "GatewayProtocol.hpp"
#include "ConnectionProcessManager.hpp"
#include "Http.hpp"

#include "app_common/SentryWrapper.hpp"

#include <app_common/bury_point.hpp>
#include <boost/asio/bind_executor.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/core/role.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/stream_base.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <boost/log/trivial.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace asio      = boost::asio;
namespace beast     = boost::beast;
namespace websocket = beast::websocket;

namespace Slic3r { namespace Gateway {
namespace {

std::int64_t wall_now_ms()
{ return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

constexpr std::chrono::milliseconds websocket_close_timeout{1000};
constexpr std::uint32_t             starting_owner_grace_attempts{2};
constexpr std::uint32_t             invalid_card_max_attempts{3};

GatewayError transport_error(const std::string& message) { return {GatewayErrorCode::TransportError, message}; }

std::atomic<bool> gateway_takeover_reported{false};

std::string takeover_result_name(PortOwnerTakeoverResult result)
{
    switch (result) {
    case PortOwnerTakeoverResult::TakenOver: return "taken_over";
    case PortOwnerTakeoverResult::NotTakenOver: return "not_taken_over";
    case PortOwnerTakeoverResult::Unsupported: return "unsupported";
    }
    return "unknown";
}

std::string make_url(const std::string& host, std::uint16_t port, const std::string& path)
{ return "http://" + host + ":" + std::to_string(port) + path; }

std::string join_url(const std::string& base_url, const std::string& path)
{
    if (base_url.empty() || path.empty())
        return {};
    if (base_url.back() == '/' && path.front() == '/')
        return base_url.substr(0, base_url.size() - 1) + path;
    if (base_url.back() != '/' && path.front() != '/')
        return base_url + "/" + path;
    return base_url + path;
}

bool health_urls_match_gateway(const HealthInfo& health, const std::string& host)
{
    const std::string expected_prefix = "http://" + host + ":";
    if (health.base_url.rfind(expected_prefix, 0) != 0)
        return false;
    const std::string remainder = health.base_url.substr(expected_prefix.size());
    const std::size_t slash     = remainder.find('/');
    const std::string port_text = slash == std::string::npos ? remainder : remainder.substr(0, slash);
    if (port_text.empty() || !std::all_of(port_text.begin(), port_text.end(), [](unsigned char ch) { return std::isdigit(ch) != 0; }))
        return false;

    for (const auto& [name, path] : health.pages) {
        (void) name;
        if (!path.empty() && path.front() != '/')
            return false;
    }
    return true;
}

} // namespace

LibcurlHttpTransport::LibcurlHttpTransport(long connect_timeout_seconds, long total_timeout_seconds)
    : connect_timeout_seconds_(connect_timeout_seconds), total_timeout_seconds_(total_timeout_seconds)
{}

HttpResponse LibcurlHttpTransport::get(const std::string& url)
{
    HttpResponse response;
    bool         fulfilled = false;
    Http         request   = Http::get(url);
    request.remove_header("Origin").timeout_connect(connect_timeout_seconds_).timeout_max(total_timeout_seconds_);
    request.on_complete([&](std::string body, unsigned status) {
        if (!fulfilled) {
            fulfilled       = true;
            response.status = status;
            response.body   = std::move(body);
        }
    });
    request.on_error([&](std::string body, std::string error, unsigned status) {
        if (!fulfilled) {
            fulfilled       = true;
            response.status = status;
            response.body   = std::move(body);
            response.error  = std::move(error);
        }
    });
    request.perform_sync();
    return response;
}

HttpResponse LibcurlHttpTransport::post_json(const std::string& url, const std::string& body)
{
    HttpResponse response;
    bool         fulfilled = false;
    Http         request   = Http::post(url);
    request.remove_header("Origin")
        .header("Content-Type", "application/json")
        .timeout_connect(connect_timeout_seconds_)
        .timeout_max(total_timeout_seconds_)
        .set_post_body(body);
    request.on_complete([&](std::string response_body, unsigned status) {
        if (!fulfilled) {
            fulfilled       = true;
            response.status = status;
            response.body   = std::move(response_body);
        }
    });
    request.on_error([&](std::string response_body, std::string error, unsigned status) {
        if (!fulfilled) {
            fulfilled       = true;
            response.status = status;
            response.body   = std::move(response_body);
            response.error  = std::move(error);
        }
    });
    request.perform_sync();
    return response;
}

HttpResponse LibcurlHttpTransport::put_json(const std::string& url, const std::string& body)
{
    HttpResponse response;
    bool         fulfilled = false;
    // put2() issues CURLOPT_CUSTOMREQUEST "PUT"; the body still rides the
    // regular POST fields, which is the canonical curl way to PUT a payload.
    Http request = Http::put2(url);
    request.remove_header("Origin")
        .header("Content-Type", "application/json")
        .timeout_connect(connect_timeout_seconds_)
        .timeout_max(total_timeout_seconds_)
        .set_post_body(body);
    request.on_complete([&](std::string response_body, unsigned status) {
        if (!fulfilled) {
            fulfilled       = true;
            response.status = status;
            response.body   = std::move(response_body);
        }
    });
    request.on_error([&](std::string response_body, std::string error, unsigned status) {
        if (!fulfilled) {
            fulfilled       = true;
            response.status = status;
            response.body   = std::move(response_body);
            response.error  = std::move(error);
        }
    });
    request.perform_sync();
    return response;
}

struct GatewayWebSocketTransport::Session : public std::enable_shared_from_this<Session>
{
    Session(std::shared_ptr<asio::io_context> io_context_ptr, std::string host, std::string port, std::string path, Listener listener)
        : io_context(*io_context_ptr)
        , executor(io_context.get_executor())
        , resolver(executor)
        , close_timer(executor)
        , stream(executor)
        , host(std::move(host))
        , port(std::move(port))
        , path(std::move(path))
        , listener(std::move(listener))
    {}

    void run()
    {
        post([self = shared_from_this()] { self->resolve(); });
    }

    void send_from_any_thread(std::string message)
    {
        post([self = shared_from_this(), message = std::move(message)]() mutable { self->queue_send(std::move(message)); });
    }

    void close_from_any_thread()
    {
        if (closed.load(std::memory_order_acquire))
            return;
        post([self = shared_from_this()] { self->close(); });
    }

private:
    template<typename Handler> void post(Handler&& handler)
    {
        asio::post(executor, [self = shared_from_this(), handler = std::forward<Handler>(handler)]() mutable { handler(); });
    }

    void resolve()
    {
        resolver.async_resolve(host, port,
                               [self = shared_from_this()](const boost::system::error_code&      error,
                                                           asio::ip::tcp::resolver::results_type results) {
                                   if (error)
                                       self->fail(error.message());
                                   else
                                       self->connect_socket(results);
                               });
    }

    void connect_socket(const asio::ip::tcp::resolver::results_type& results)
    {
        asio::async_connect(stream.next_layer(), results.begin(), results.end(),
                            [self = shared_from_this()](const boost::system::error_code& error, const asio::ip::tcp::resolver::iterator&) {
                                if (error)
                                    self->fail(error.message());
                                else
                                    self->handshake();
                            });
    }

    void handshake()
    {
        websocket::stream_base::timeout timeout = websocket::stream_base::timeout::suggested(beast::role_type::client);
        timeout.handshake_timeout               = std::chrono::seconds{
            5}; // 5 secondes timeout for the handshake, otherwise the gateway may be busy and not respond
        timeout.idle_timeout = std::chrono::seconds{
            25}; // 25 seconds keep-alive timeout, otherwise the gateway may close the connection if no message is sent for a long time
        timeout.keep_alive_pings = true;
        stream.set_option(timeout);
        stream.set_option(websocket::stream_base::decorator([](websocket::request_type& request) {
            request.erase(beast::http::field::origin);
            request.set(beast::http::field::user_agent, "Snapmaker_Orca");
        }));
        stream.async_handshake(host, path, [self = shared_from_this()](const boost::system::error_code& error) {
            if (error)
                self->fail(error.message());
            else
                self->on_handshake();
        });
    }

    void on_handshake()
    {
        connected.store(true, std::memory_order_release);
        if (listener.opened)
            listener.opened();
        if (!outbox.empty()) {
            do_write();
        }
        do_read();
    }

    void do_read()
    {
        stream.async_read(buffer, [self = shared_from_this()](const boost::system::error_code& error, std::size_t) {
            if (error) {
                self->fail(error.message());
                return;
            }
            if (self->listener.message)
                self->listener.message(beast::buffers_to_string(self->buffer.data()));
            self->buffer.clear();
            if (!self->closing)
                self->do_read();
        });
    }

    void queue_send(std::string message)
    {
        if (closing)
            return;
        outbox.push_back(std::move(message));
        if (connected.load(std::memory_order_acquire) && outbox.size() == 1)
            do_write();
    }

    void do_write()
    {
        if (outbox.empty() || writing)
            return;
        writing = true;
        stream.async_write(asio::buffer(outbox.front()), [self = shared_from_this()](const boost::system::error_code& error, std::size_t) {
            self->writing = false;
            if (error) {
                if (self->closing)
                    self->finish_close(error.message());
                else
                    self->fail(error.message());
                return;
            }
            if (!self->outbox.empty())
                self->outbox.pop_front();
            if (self->closing) {
                self->begin_websocket_close();
                return;
            }
            if (!self->outbox.empty())
                self->do_write();
        });
    }

    void close()
    {
        if (closed.exchange(true))
            return;
        closing = true;
        close_timer.expires_after(websocket_close_timeout);
        close_timer.async_wait([self = shared_from_this()](const boost::system::error_code& error) {
            if (error == asio::error::operation_aborted)
                return;
            boost::system::error_code socket_error;
            self->stream.next_layer().close(socket_error);
            self->finish_close("websocket close timed out");
        });
        begin_websocket_close();
    }

    void begin_websocket_close()
    {
        if (!connected.load(std::memory_order_acquire)) {
            finish_close("websocket closed before handshake completed");
            return;
        }
        if (writing)
            return;
        stream.async_close(websocket::close_code::normal, [self = shared_from_this()](const boost::system::error_code& error) {
            self->finish_close(error ? error.message() : std::string{});
        });
    }

    void finish_close(const std::string& reason)
    {
        if (close_finished)
            return;
        closing        = true;
        close_finished = true;
        boost::system::error_code error;
        close_timer.cancel(error);
        resolver.cancel();
        stream.next_layer().cancel(error);
        stream.next_layer().close(error);
        if (listener.closed)
            listener.closed(reason);
        io_context.stop();
    }

    void fail(const std::string& reason)
    {
        if (closed.exchange(true))
            return;
        finish_close(reason);
    }

    asio::io_context&                        io_context; // ownership stays with GatewayWebSocketTransport and send callers
    asio::any_io_executor                    executor;
    asio::ip::tcp::resolver                  resolver;
    asio::steady_timer                       close_timer;
    websocket::stream<asio::ip::tcp::socket> stream;
    std::string                              host;
    std::string                              port;
    std::string                              path;
    Listener                                 listener;
    beast::flat_buffer                       buffer;
    std::deque<std::string>                  outbox;
    std::atomic<bool>                        connected{false};
    bool                                     writing{false};
    bool                                     close_finished{false};
    bool                                     closing{false};
    std::atomic<bool>                        closed{false};
};

GatewayWebSocketTransport::GatewayWebSocketTransport(std::string host) : host_(std::move(host)) {}

GatewayWebSocketTransport::~GatewayWebSocketTransport()
{
    close();
    if (io_thread_.joinable())
        io_thread_.join();
}

void GatewayWebSocketTransport::set_listener(Listener listener)
{
    std::lock_guard<std::mutex> lock(mutex_);
    listener_ = std::move(listener);
}

void GatewayWebSocketTransport::connect(std::uint16_t port, const std::string& path)
{
    std::lock_guard<std::mutex> lock(mutex_);
    close_locked();
    if (io_thread_.joinable())
        io_thread_.join();

    auto     io_context = std::make_shared<asio::io_context>();
    Listener listener   = listener_;
    auto     session    = std::make_shared<Session>(io_context, host_, std::to_string(port), path, std::move(listener));
    session_            = session;
    io_context_         = io_context;
    session->run();
    io_thread_ = std::thread([io_context] { io_context->run(); });
}

bool GatewayWebSocketTransport::send(const std::string& message)
{
    std::shared_ptr<Session> session;
    std::shared_ptr<asio::io_context> io_context;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        session = session_.lock();
        io_context = io_context_;
    }
    if (!session || !io_context)
        return false;
    session->send_from_any_thread(message);
    // Keep io_context alive through post, but release Session before io_context can be destroyed.
    session.reset();
    return true;
}

void GatewayWebSocketTransport::close()
{
    std::lock_guard<std::mutex> lock(mutex_);
    close_locked();
}

void GatewayWebSocketTransport::close_locked()
{
    std::shared_ptr<Session> session = session_.lock();
    if (session)
        session->close_from_any_thread();
    if (io_thread_.joinable())
        io_thread_.join();
    session_.reset();
    // Beast websocket streams must unregister from Asio services before io_context is destroyed.
    session.reset();
    io_context_.reset();
}

GatewayService::GatewayService(Config config, Dependencies dependencies)
    : config_(std::move(config)), dependencies_(std::move(dependencies)), reconnect_policy_(config_.reconnect)
{
    if (!dependencies_.process_manager || !dependencies_.http || !dependencies_.websocket)
        throw std::invalid_argument("GatewayService dependencies must not be null");
    if (!dependencies_.dispatcher)
        dependencies_.dispatcher = [](std::function<void()> task) { task(); };
    if (!dependencies_.now_ms)
        dependencies_.now_ms = wall_now_ms;
    dependencies_.websocket->set_listener({[this] { set_websocket_open(true); },
                                           [this](const std::string& message) { handle_websocket_message(message); },
                                           [this](const std::string& reason) { handle_websocket_closed(reason); }});
}

GatewayService::~GatewayService()
{
    stop();
    dependencies_.websocket->set_listener({});
}

bool GatewayService::start(const std::string& locale)
{
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    if (worker_.joinable() &&
        (!stop_requested_.load(std::memory_order_relaxed) || worker_.get_id() == std::this_thread::get_id()))
        return false;
    if (worker_.joinable())
        worker_.join();

    if (dependencies_.process_manager)
        dependencies_.process_manager->reset_stop();

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        stop_requested_.store(false, std::memory_order_relaxed);
        state_          = ConnectionState::Connecting;
        port_           = 0;
        health_         = HealthInfo{};
        websocket_open_ = false;
        websocket_error_.clear();
        websocket_failure_port_  = 0;
        websocket_failures_      = 0;
        stale_owner_port_        = 0;
        stale_owner_failures_    = 0;
        starting_owner_timeouts_ = 0;
        starting_owner_pid_.reset();
    }
    worker_ = std::thread([this, locale] { run(locale); });
    return true;
}

void GatewayService::stop()
{
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    if (!worker_.joinable() && stop_requested_.load(std::memory_order_relaxed))
        return;

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        stop_requested_.store(true, std::memory_order_relaxed);
        state_          = ConnectionState::Disconnected;
        port_           = 0;
        health_         = HealthInfo{};
        websocket_open_ = false;
    }
    if (dependencies_.process_manager)
        dependencies_.process_manager->request_stop();
    state_condition_.notify_all();
    if (dependencies_.websocket)
        dependencies_.websocket->close();
    if (worker_.joinable())
        worker_.join();
    fail_pending({GatewayErrorCode::Cancelled, "GatewayService was stopped"});
    dispatch_state(ConnectionState::Disconnected, {GatewayErrorCode::Cancelled, "GatewayService was stopped"});
}

bool GatewayService::is_connected() const
{
    std::lock_guard<std::mutex> lock(state_mutex_);
    return state_ == ConnectionState::Connected;
}

bool GatewayService::wait_for_connected(std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(state_mutex_);
    return state_condition_.wait_for(lock, timeout, [this] { return stop_requested_ || state_ == ConnectionState::Connected; }) &&
           state_ == ConnectionState::Connected;
}

ConnectionState GatewayService::state() const
{
    std::lock_guard<std::mutex> lock(state_mutex_);
    return state_;
}

std::uint16_t GatewayService::port() const
{
    std::lock_guard<std::mutex> lock(state_mutex_);
    return port_;
}

HealthInfo GatewayService::health() const
{
    std::lock_guard<std::mutex> lock(state_mutex_);
    return health_;
}

std::string GatewayService::base_url() const
{
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ != ConnectionState::Connected)
        return {};
    return health_.base_url;
}

std::string GatewayService::web_url(const std::string& page_key) const
{
    HealthInfo copied_health;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        // Health already validates the web server and carries the page URLs. The UI can
        // therefore show gateway pages while the websocket control channel is still connecting.
        if (stop_requested_ || state_ == ConnectionState::Disconnected)
            return {};
        copied_health = health_;
    }

    const auto page = copied_health.pages.find(page_key);
    if (page == copied_health.pages.end() || copied_health.base_url.empty())
        return {};
    if (page->second.empty())
        return {};

    return join_url(copied_health.base_url, page->second);
}

std::string GatewayService::localfile_url(const std::string& file_path) const
{
    if (file_path.empty())
        return {};
    return join_url(base_url(), "/localfile/" + Http::url_encode(file_path));
}

void GatewayService::set_state_callback(StateCallback callback)
{
    std::lock_guard<std::mutex> lock(callback_mutex_);
    state_callback_ = std::move(callback);
}

void GatewayService::set_notification_handler(const std::string& method, NotificationCallback callback)
{
    std::lock_guard<std::mutex> lock(callback_mutex_);
    notification_handlers_[method] = std::move(callback);
}

void GatewayService::clear_notification_handler(const std::string& method)
{
    std::lock_guard<std::mutex> lock(callback_mutex_);
    notification_handlers_.erase(method);
}

std::int64_t GatewayService::request(const std::string& method, const nlohmann::json& params, RpcCallback callback)
{
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (stop_requested_ || state_ != ConnectionState::Connected || !websocket_open_) {
            const GatewayError error{GatewayErrorCode::NotConnected, "gateway websocket is not connected"};
            if (callback)
                dependencies_.dispatcher([callback = std::move(callback), error]() mutable { callback(error, nlohmann::json::object()); });
            return 0;
        }
    }

    return send_request(method, params, std::move(callback));
}

std::int64_t GatewayService::send_request(const std::string& method, const nlohmann::json& params, RpcCallback callback)
{
    const std::int64_t id = next_request_id();
    {
        std::lock_guard<std::mutex> lock(pending_mutex_);
        pending_requests_.emplace(id, PendingRequest{std::move(callback)});
    }
    if (!dependencies_.websocket->send(build_jsonrpc_request(id, method, params).dump())) {
        complete_pending(id, {GatewayErrorCode::TransportError, "failed to queue websocket request"}, nlohmann::json::object());
        return id;
    }
    return id;
}

GatewayService::ApiResult GatewayService::request_sync(const std::string&        method,
                                                       const nlohmann::json&     params,
                                                       std::chrono::milliseconds timeout)
{
    ApiResult result;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (stop_requested_ || state_ != ConnectionState::Connected || !websocket_open_) {
            result.error = {GatewayErrorCode::NotConnected, "gateway websocket is not connected"};
            return result;
        }
    }

    auto                   response = std::make_shared<std::promise<ApiResult>>();
    std::future<ApiResult> future   = response->get_future();
    const std::int64_t     id       = next_request_id();
    {
        std::lock_guard<std::mutex> lock(pending_mutex_);
        pending_requests_.emplace(id, PendingRequest{[response](GatewayError error, const nlohmann::json& value) {
                                                         response->set_value(ApiResult{error, value});
                                                     },
                                                     true});
    }
    if (!dependencies_.websocket->send(build_jsonrpc_request(id, method, params).dump())) {
        std::lock_guard<std::mutex> lock(pending_mutex_);
        pending_requests_.erase(id);
        result.error = {GatewayErrorCode::TransportError, "failed to queue websocket request"};
        return result;
    }
    if (future.wait_for(timeout) != std::future_status::ready) {
        std::lock_guard<std::mutex> lock(pending_mutex_);
        pending_requests_.erase(id);
        result.error = {GatewayErrorCode::TransportError, "request timed out"};
        return result;
    }
    return future.get();
}

std::int64_t GatewayService::watch_device(const nlohmann::json& params, RpcCallback callback)
{
    const nlohmann::json request_params = params.is_null() ? nlohmann::json::object() : params;
    BOOST_LOG_TRIVIAL(info) << "[gateway][device-status] requesting action.device.watch, params=" << request_params.dump();
    return request("action.device.watch", request_params, std::move(callback));
}

GatewayService::ApiResult GatewayService::get_device(const std::optional<std::string>& serial_number)
{
    if (!serial_number.has_value())
        return get_json(config_.device_path);
    return get_json(config_.device_path + "/" + Http::url_encode(*serial_number));
}

GatewayService::ApiResult GatewayService::get_account() { return get_json(config_.account_path); }

GatewayService::ApiResult GatewayService::set_region(const std::string& region)
{
    if (region.empty())
        return {{GatewayErrorCode::InvalidRequest, "region is empty"}, {}};

    ApiResult result = post_json(config_.region_path, {{"region", region}});
    if (result.error)
        return result;

    const auto code = result.value.find("code");
    if (code == result.value.end() || !code->is_number_integer() || code->get<int>() != 200) {
        result.error = {GatewayErrorCode::InvalidResponse, "region endpoint did not report code 200"};
    }
    return result;
}

GatewayService::ApiResult GatewayService::set_app_config(const std::string& key, const nlohmann::json& value)
{
    if (key.empty())
        return {{GatewayErrorCode::InvalidRequest, "app config key is empty"}, {}};

    ApiResult result = put_json(config_.app_config_path, {{key, value}});
    if (result.error)
        return result;

    const auto ok            = result.value.find("ok");
    const auto legacy_code   = result.value.find("code");
    const bool documented_ok = ok != result.value.end() && ok->is_boolean() && ok->get<bool>();
    const bool legacy_ok     = legacy_code != result.value.end() && legacy_code->is_number_integer() && legacy_code->get<int>() == 200;
    if (!documented_ok && !legacy_ok) {
        result.error = {GatewayErrorCode::InvalidResponse, "app config endpoint did not report ok"};
        result.value = nlohmann::json::object();
    }
    return result;
}

PreprintStoreResult GatewayService::store_preprint_context(const std::string& id, const nlohmann::json& payload)
{
    PreprintStoreResult result;
    if (id.empty() || !payload.is_object()) {
        result.error = {GatewayErrorCode::InvalidRequest, "preprint store id or payload is invalid"};
        return result;
    }

    const nlohmann::json request{{"id", id}, {"payload", payload}};
    const ApiResult      api_result = post_json(config_.store_path, request);
    if (api_result.error) {
        result.error = api_result.error;
        return result;
    }

    const auto ok            = api_result.value.find("ok");
    const auto legacy_code   = api_result.value.find("code");
    const bool documented_ok = ok != api_result.value.end() && ok->is_boolean() && ok->get<bool>();
    const bool legacy_ok     = legacy_code != api_result.value.end() && legacy_code->is_number_integer() && legacy_code->get<int>() == 200;
    if (!documented_ok && !legacy_ok) {
        result.error = {GatewayErrorCode::InvalidResponse, "store endpoint did not report ok=true"};
        return result;
    }

    result.ok = true;
    for (const char* key : {"data", "meta"}) {
        const auto container = api_result.value.find(key);
        if (container == api_result.value.end() || !container->is_object())
            continue;

        const auto file_exists = container->find("file_exists");
        if (file_exists != container->end() && file_exists->is_boolean()) {
            result.file_exists = file_exists->get<bool>();
            break;
        }
    }
    return result;
}

void GatewayService::run(const std::string locale)
{
    const auto wait_for_stop = [this](std::chrono::milliseconds delay) {
        std::unique_lock<std::mutex> lock(state_mutex_);
        return state_condition_.wait_for(lock, delay,
                                         [this] { return stop_requested_.load(std::memory_order_relaxed); });
    };
    std::optional<std::uint64_t> invalid_card_owner;
    std::uint32_t                invalid_card_attempts = 0;
    while (true) {
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (stop_requested_)
                break;
            state_ = ConnectionState::Connecting;
        }
        dispatch_state(ConnectionState::Connecting, {});

        const auto discovery = dependencies_.process_manager->discover_port(locale);
        if (invalid_card_owner != discovery.invalid_card_owner_pid) {
            invalid_card_owner    = discovery.invalid_card_owner_pid;
            invalid_card_attempts = 0;
        }
        if (invalid_card_owner)
            ++invalid_card_attempts;
        const bool   probe_only = invalid_card_attempts >= invalid_card_max_attempts;
        GatewayError error     = connect_once(discovery);
        if (probe_only) {
            error.message = "connection lock card remained invalid for " + std::to_string(invalid_card_attempts) +
                            " discovery attempts, polling lock for pid=" + std::to_string(*invalid_card_owner);
            BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW][gateway] " << error.message;
        }
        if (!error) {
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                if (stop_requested_)
                    break;
                state_ = ConnectionState::Connected;
            }
            // The socket-open notification can precede this state change. Wake wait_for_connected() now.
            state_condition_.notify_all();
            reconnect_policy_.record_connected(dependencies_.now_ms());
            dispatch_state(ConnectionState::Connected, {});

            std::unique_lock<std::mutex> lock(state_mutex_);
            state_condition_.wait(lock, [this] { return stop_requested_ || !websocket_open_; });
            if (stop_requested_)
                break;
            error = transport_error("websocket connection was closed");
        }

        reconnect_policy_.record_failure(dependencies_.now_ms());
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            state_          = ConnectionState::Disconnected;
            port_           = 0;
            health_         = HealthInfo{};
            websocket_open_ = false;
        }
        fail_pending({GatewayErrorCode::NotConnected, "gateway connection was lost"});
        dependencies_.websocket->close();
        dispatch_state(ConnectionState::Disconnected, error);

        if (stop_requested_ || !reconnect_policy_.should_retry())
            break;

        if (probe_only) {
            // Stay disconnected without launching or terminating a helper. Each probe reads
            // the current lock once, outside the state mutex, and stop() interrupts the wait.
            do {
                if (wait_for_stop(config_.invalid_card_probe_interval))
                    return;
            } while (!dependencies_.process_manager->should_resume_discovery(*invalid_card_owner));
            invalid_card_owner.reset();
            invalid_card_attempts = 0;
            // A different helper can reuse the same port. Do not carry its predecessor's failures forward.
            stale_owner_failures_ = 0;
            websocket_failures_   = 0;
            if (config_.reconnect.max_attempts == 0)
                reconnect_policy_.reset();
            continue;
        }

        // discover_port() may leave a CLI child from the failed attempt. On platforms where
        // terminate() targets that child, force-kill it so the retry starts from a clean
        // single-instance state. On macOS the app-bundle CLI is shared, terminate() is a
        // no-op, and the next health check takes over a stale owner if needed.
        if (invalid_card_owner) {
            BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW][gateway]invalid lock card, retrying discovery: pid="
                                       << *invalid_card_owner << ", attempt=" << invalid_card_attempts << "/"
                                       << invalid_card_max_attempts;
        } else {
            BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW][gateway]connection gateway reconnect attempt failed: "
                                       << error.message << "; requesting a connection CLI restart check";
            dependencies_.process_manager->terminate();
        }

        static thread_local std::mt19937       random_generator{std::random_device{}()};
        std::uniform_real_distribution<double> distribution{0.0, 1.0};
        const auto                             delay = reconnect_policy_.next_delay(distribution(random_generator));
        if (wait_for_stop(delay))
            break;
    }
}

GatewayError GatewayService::connect_once(const ConnectionProcessManager::DiscoveryResult& discovery)
{
    if (discovery.error != ProcessDiscoveryError::None) {
        if (discovery.error == ProcessDiscoveryError::Timeout && !discovery.invalid_card_owner_pid &&
            !stop_requested_.load(std::memory_order_relaxed) && dependencies_.process_manager &&
            !dependencies_.process_manager->config().app_bundle.empty()) {
            const auto starting_pid = dependencies_.process_manager->starting_owner_pid();
            if (starting_pid.has_value()) {
                if (starting_owner_pid_ != starting_pid) {
                    starting_owner_pid_      = starting_pid;
                    starting_owner_timeouts_ = 0;
                }
                ++starting_owner_timeouts_;
                if (starting_owner_timeouts_ >= starting_owner_grace_attempts) {
                    const std::uint64_t expected_pid = *starting_pid;
                    starting_owner_timeouts_         = 0;
                    starting_owner_pid_.reset();
                    if (!stop_requested_.load(std::memory_order_relaxed) &&
                        dependencies_.process_manager->terminate_starting_owner(expected_pid)) {
                        BOOST_LOG_TRIVIAL(warning)
                            << "[FLUTTER_FLOW][gateway]connection terminated a helper stuck in starting state: pid="
                            << expected_pid;
                    }
                }
            } else {
                starting_owner_timeouts_ = 0;
                starting_owner_pid_.reset();
            }
        } else {
            starting_owner_timeouts_ = 0;
            starting_owner_pid_.reset();
        }
        return {GatewayErrorCode::ReconnectFailed, discovery.message};
    }
    starting_owner_timeouts_ = 0;
    starting_owner_pid_.reset();

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        port_ = discovery.port;
    }

    HealthInfo health;
    if (const GatewayError health_error = wait_for_health(discovery.port, health)) {
        if (health_error.code == GatewayErrorCode::HealthNotReady) {
            if (discovery.port != stale_owner_port_) {
                stale_owner_port_     = discovery.port;
                stale_owner_failures_ = 0;
            }
            ++stale_owner_failures_;
            if (dependencies_.process_manager && stale_owner_failures_ >= config_.stale_owner_grace_attempts) {
                // Every takeover result preserves the reconnect policy; the next attempt rechecks health.
                const PortOwnerTakeoverResult takeover_result = dependencies_.process_manager->terminate_port_owner(discovery.port);
                stale_owner_port_                             = 0;
                stale_owner_failures_                         = 0;
                bool report_expected                          = false;
                if (gateway_takeover_reported.compare_exchange_strong(report_expected, true)) {
                    sentryReportLog(SENTRY_LOG_WARNING,
                                    "orca gateway health timeout triggered stale owner takeover: port=" + std::to_string(discovery.port) +
                                        ", result=" + takeover_result_name(takeover_result),
                                    BP_GATEWAY_TAKEOVER);
                }
            }
        }
        return health_error;
    }
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        health_ = std::move(health);
        stale_owner_port_ = 0;
        stale_owner_failures_ = 0;
    }

    if (const GatewayError websocket_error = connect_websocket(discovery.port)) {
        if (websocket_error.code == GatewayErrorCode::Cancelled)
            return websocket_error;
        if (dependencies_.process_manager && !dependencies_.process_manager->config().app_bundle.empty()) {
            if (discovery.port != websocket_failure_port_) {
                websocket_failure_port_ = discovery.port;
                websocket_failures_     = 0;
            }
            ++websocket_failures_;
            if (websocket_failures_ >= config_.stale_owner_grace_attempts) {
                websocket_failures_     = 0;
                websocket_failure_port_ = 0;
                HealthInfo         current_health;
                const GatewayError current_health_error = wait_for_health(discovery.port, current_health);
                if (current_health_error.code == GatewayErrorCode::Cancelled)
                    return websocket_error;
                if (current_health_error.code == GatewayErrorCode::HealthNotReady) {
                    if (stop_requested_.load(std::memory_order_relaxed))
                        return websocket_error;
                    const PortOwnerTakeoverResult takeover = dependencies_.process_manager->terminate_port_owner(
                        discovery.port);
                    BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW][gateway]connection websocket and health failed; "
                                                  "requested stale owner takeover: port="
                                               << discovery.port << ", result=" << takeover_result_name(takeover);
                } else if (current_health_error.code == GatewayErrorCode::None) {
                    BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW][gateway]connection websocket failed but health is "
                                                  "still ok; skip takeover: port="
                                               << discovery.port;
                } else {
                    BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW][gateway]connection websocket failed and health "
                                                  "re-check did not confirm a takeover: port="
                                               << discovery.port << ", error=" << current_health_error.message;
                }
            }
        }
        return websocket_error;
    }
    websocket_failures_      = 0;
    websocket_failure_port_ = 0;
    return {};
}

GatewayError GatewayService::wait_for_health(std::uint16_t port, HealthInfo& health)
{
    const auto deadline = std::chrono::steady_clock::now() + config_.health_timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (stop_requested_)
                return {GatewayErrorCode::Cancelled, "GatewayService was stopped"};
        }

        const HttpResponse response = dependencies_.http->get(make_url(config_.host, port, config_.health_path));
        if (response.error.empty() && response.status >= 200 && response.status < 300) {
            if (const GatewayError health_error = parse_health(response.body, health))
                return health_error;
            if (!health_urls_match_gateway(health, config_.host))
                return {GatewayErrorCode::InvalidResponse, "health URLs do not match the gateway endpoint"};
            BOOST_LOG_TRIVIAL(info) << "connection gateway health response: status=" << response.status
                                    << ", device_connected=" << health.device_connected << ", has_device_state=" << health.has_device_state;
            std::string health_pages;
            for (const auto &page : health.pages) {
                if (!health_pages.empty())
                    health_pages += ",";
                health_pages += page.first + "=" + page.second;
            }
            BOOST_LOG_TRIVIAL(warning)
                << "[FLUTTER_FLOW] [gateway] [health_ready] port=" << port << " base_url=" << health.base_url << " pages=" << health_pages;
            return {};
        }
        std::this_thread::sleep_for(config_.health_poll_interval);
    }
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (stop_requested_)
            return {GatewayErrorCode::Cancelled, "GatewayService was stopped"};
    }
    return {GatewayErrorCode::HealthNotReady, "gateway health check timed out"};
}

GatewayError GatewayService::connect_websocket(std::uint16_t port)
{
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        websocket_open_ = false;
        websocket_error_.clear();
    }
    dependencies_.websocket->connect(port, config_.websocket_path);
    BOOST_LOG_TRIVIAL(warning) << "[FLUTTER_FLOW] [gateway] [websocket_connecting] port=" << port << " path=" << config_.websocket_path;

    std::unique_lock<std::mutex> lock(state_mutex_);
    if (!state_condition_.wait_for(lock, config_.health_timeout,
                                   [this] { return stop_requested_ || websocket_open_ || !websocket_error_.empty(); }))
        return transport_error("websocket connection timed out");
    if (stop_requested_)
        return {GatewayErrorCode::Cancelled, "GatewayService was stopped"};
    if (!websocket_error_.empty())
        return transport_error(websocket_error_);
    if (!websocket_open_)
        return transport_error("websocket did not connect");
    return {};
}

void GatewayService::handle_websocket_message(const std::string& message)
{
    const auto parsed = parse_json_object(message);
    if (!parsed.has_value())
        return;

    const RpcFrame frame = classify_jsonrpc_message(*parsed);
    if (frame.type == RpcFrameType::Result) {
        complete_pending(frame.id, {}, frame.result);
        return;
    }
    if (frame.type == RpcFrameType::Error) {
        std::string error_message = "JSON-RPC error";
        int         error_code    = 0;
        if (frame.error.is_object()) {
            if (const auto message = frame.error.find("message"); message != frame.error.end() && message->is_string())
                error_message = message->get<std::string>();
            if (const auto code = frame.error.find("code"); code != frame.error.end() && code->is_number_integer()) {
                if (code->is_number_unsigned()) {
                    const std::uint64_t value = code->get<std::uint64_t>();
                    error_code = value > static_cast<std::uint64_t>(std::numeric_limits<int>::max()) ? std::numeric_limits<int>::max() :
                                                                                                       static_cast<int>(value);
                } else {
                    const std::int64_t value = code->get<std::int64_t>();
                    error_code               = value < std::numeric_limits<int>::min() ? std::numeric_limits<int>::min() :
                                               value > std::numeric_limits<int>::max() ? std::numeric_limits<int>::max() :
                                                                                         static_cast<int>(value);
                }
            }
        }
        complete_pending(frame.id, {GatewayErrorCode::RpcError, error_message, error_code}, nlohmann::json::object());
        return;
    }
    if (frame.type != RpcFrameType::Notification)
        return;

    BOOST_LOG_TRIVIAL(info) << "[gateway][device-status] notification received: " << frame.method;

    NotificationCallback callback;
    {
        std::lock_guard<std::mutex> lock(callback_mutex_);
        const auto                  handler = notification_handlers_.find(frame.method);
        if (handler != notification_handlers_.end())
            callback = handler->second;
    }
    if (callback)
        dependencies_.dispatcher([callback, params = frame.params]() mutable { callback(params); });
}

void GatewayService::handle_websocket_closed(const std::string& reason)
{
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        websocket_open_  = false;
        websocket_error_ = reason;
    }
    state_condition_.notify_all();
}

void GatewayService::dispatch_state(ConnectionState state, GatewayError error)
{
    StateCallback callback;
    {
        std::lock_guard<std::mutex> lock(callback_mutex_);
        callback = state_callback_;
    }
    if (callback)
        dependencies_.dispatcher([callback, state, error]() mutable { callback(state, error); });
}

void GatewayService::complete_pending(std::int64_t id, GatewayError error, const nlohmann::json& result)
{
    PendingRequest request;
    {
        std::lock_guard<std::mutex> lock(pending_mutex_);
        const auto                  pending = pending_requests_.find(id);
        if (pending == pending_requests_.end())
            return;
        request = std::move(pending->second);
        pending_requests_.erase(pending);
    }
    if (request.callback) {
        if (request.direct_invoke)
            request.callback(error, result);
        else
            dependencies_.dispatcher([callback = std::move(request.callback), error, result]() mutable { callback(error, result); });
    }
}

void GatewayService::fail_pending(const GatewayError& error)
{
    std::map<std::int64_t, PendingRequest> requests;
    {
        std::lock_guard<std::mutex> lock(pending_mutex_);
        requests.swap(pending_requests_);
    }
    for (auto& item : requests) {
        if (!item.second.callback)
            continue;
        if (item.second.direct_invoke)
            item.second.callback(error, nlohmann::json::object());
        else
            dependencies_.dispatcher(
                [callback = std::move(item.second.callback), error]() mutable { callback(error, nlohmann::json::object()); });
    }
}

void GatewayService::set_websocket_open(bool opened)
{
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        websocket_open_ = opened;
        if (opened)
            websocket_error_.clear();
    }
    state_condition_.notify_all();
}

GatewayService::ApiResult GatewayService::get_json(const std::string& path)
{
    ApiResult     result;
    std::uint16_t port = 0;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (state_ != ConnectionState::Connected) {
            result.error = {GatewayErrorCode::NotConnected, "gateway is not connected"};
            return result;
        }
        port = port_;
    }
    const HttpResponse response = dependencies_.http->get(make_url(config_.host, port, path));
    if (!response.error.empty() || response.status < 200 || response.status >= 300) {
        result.error = {GatewayErrorCode::HttpError,
                        response.error.empty() ? "request failed with HTTP status " + std::to_string(response.status) : response.error};
        return result;
    }
    const auto parsed = parse_json_object(response.body);
    if (!parsed.has_value()) {
        result.error = {GatewayErrorCode::InvalidResponse, "response is not a JSON object"};
        return result;
    }
    result.value = *parsed;
    return result;
}

GatewayService::ApiResult GatewayService::post_json(const std::string& path, const nlohmann::json& body)
{
    ApiResult   result;
    std::string base_url;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (state_ != ConnectionState::Connected) {
            result.error = {GatewayErrorCode::NotConnected, "gateway is not connected"};
            return result;
        }
        base_url = health_.base_url;
    }
    if (base_url.empty())
        return {{GatewayErrorCode::HealthNotReady, "gateway web base URL is not available"}, {}};

    const HttpResponse response = dependencies_.http->post_json(join_url(base_url, path), body.dump());
    if (!response.error.empty() || response.status < 200 || response.status >= 300) {
        result.error = {GatewayErrorCode::HttpError,
                        response.error.empty() ? "request failed with HTTP status " + std::to_string(response.status) : response.error};
        return result;
    }
    const auto parsed = parse_json_object(response.body);
    if (!parsed.has_value()) {
        result.error = {GatewayErrorCode::InvalidResponse, "response is not a JSON object"};
        return result;
    }
    result.value = *parsed;
    return result;
}

GatewayService::ApiResult GatewayService::put_json(const std::string& path, const nlohmann::json& body)
{
    ApiResult   result;
    std::string base_url;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (state_ != ConnectionState::Connected) {
            result.error = {GatewayErrorCode::NotConnected, "gateway is not connected"};
            return result;
        }
        base_url = health_.base_url;
    }
    if (base_url.empty())
        return {{GatewayErrorCode::HealthNotReady, "gateway web base URL is not available"}, {}};

    const HttpResponse response = dependencies_.http->put_json(join_url(base_url, path), body.dump());
    if (!response.error.empty() || response.status < 200 || response.status >= 300) {
        result.error = {GatewayErrorCode::HttpError,
                        response.error.empty() ? "request failed with HTTP status " + std::to_string(response.status) : response.error};
        return result;
    }
    const auto parsed = parse_json_object(response.body);
    if (!parsed.has_value()) {
        result.error = {GatewayErrorCode::InvalidResponse, "response is not a JSON object"};
        return result;
    }
    result.value = *parsed;
    return result;
}

std::int64_t GatewayService::next_request_id() { return next_id_.fetch_add(1, std::memory_order_relaxed); }

}} // namespace Slic3r::Gateway
