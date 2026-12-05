#include "SavedPrinterMonitor.hpp"

#include "PrinterConnectionStatus.hpp"
#include "PrinterSessionRegistry.hpp"
#include "libslic3r/DiscoveredPrinter.hpp"
#include "libslic3r/DiscoveryPolicy.hpp"
#include "libslic3r/PrinterFamily.hpp"
#include "libslic3r/SavedPrinters.hpp"

#include <boost/log/sources/severity_feature.hpp>
#include <boost/log/trivial.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r {
namespace {
using State = SavedPrinterState;
using Reason = SavedPrinterReason;

constexpr unsigned max_counted_failures = 7;
constexpr std::chrono::seconds refusal_wait{300};
constexpr std::size_t max_running_checks = 2;

std::chrono::seconds retry_delay(unsigned failures, bool answered)
{
    return std::chrono::seconds(discovery_retry_seconds(failures, answered));
}

std::string log_printer(const DiscoveredPrinter& printer, std::uint64_t record)
{
    const auto* family = find_printer_family(printer.vendor);
    // Names, serials and device IDs can contain addresses or URLs. Keep the
    // run-local record number and the built-in family ID as the only identifiers.
    return "[PrinterLink] printer=" + std::to_string(record) + " family=" + (family ? family->id : "unknown");
}

const char* check_status(PrinterLinkStatus status)
{
    switch (status) {
    case PrinterLinkStatus::connected: return "available";
    case PrinterLinkStatus::unreachable: return "unreachable";
    case PrinterLinkStatus::refused: return "refused";
    case PrinterLinkStatus::not_ready: return "not_ready";
    }
    return "unknown";
}

const char* check_failure(PrinterLinkFailure failure)
{
    switch (failure) {
    case PrinterLinkFailure::none: return "none";
    case PrinterLinkFailure::cancelled: return "cancelled";
    case PrinterLinkFailure::missing_credentials: return "missing_credentials";
    case PrinterLinkFailure::invalid_address: return "invalid_address";
    case PrinterLinkFailure::identity_mismatch: return "identity_mismatch";
    case PrinterLinkFailure::timeout: return "timeout";
    case PrinterLinkFailure::connection_refused: return "connection_refused";
    case PrinterLinkFailure::unreachable: return "unreachable";
    case PrinterLinkFailure::handshake: return "handshake";
    case PrinterLinkFailure::send: return "send";
    case PrinterLinkFailure::receive: return "receive";
    case PrinterLinkFailure::invalid_response: return "invalid_response";
    case PrinterLinkFailure::credentials_rejected: return "credentials_rejected";
    case PrinterLinkFailure::service_rejected: return "service_rejected";
    case PrinterLinkFailure::printer_not_ready: return "printer_not_ready";
    case PrinterLinkFailure::printer_busy: return "printer_busy";
    case PrinterLinkFailure::print_finished: return "print_finished";
    case PrinterLinkFailure::http_error: return "http_error";
    case PrinterLinkFailure::request_failed: return "request_failed";
    case PrinterLinkFailure::certificate_changed: return "certificate_changed";
    }
    return "unknown";
}

std::string_view control_failure(std::string_view reason)
{
    // Only fixed tokens may cross into the log. Native adapters and SDK
    // callbacks can also supply arbitrary text here.
    constexpr std::string_view reasons[] = {
             "connection_failed", "status_unavailable", "max_retries", "bambu_worker_start_failed", "bambu_worker_missing",
             "bambu_create_null", "bambu_create_duplicate", "bambu_library_load_failed", "bambu_missing_symbols",
             "bambu_unsupported_version", "bambu_config_failed", "bambu_country_failed", "bambu_cert_failed",
             "bambu_worker_exited", "bambu_worker_protocol_failed", "bambu_start_failed", "bambu_connection_failed"};
    for (const auto known : reasons)
        if (reason == known) return known;
    return "unspecified";
}
} // namespace

bool operator==(const SavedPrinterCheck& a, const SavedPrinterCheck& b)
{
    return a.record == b.record && a.code == b.code && a.certificate == b.certificate &&
        a.printer.serialize() == b.printer.serialize();
}

SavedPrinterMonitor::SavedPrinterMonitor(SavedPrinters& store, SavedPrinterSessions& sessions,
                                         SavedPrinterMachines& machines, std::function<Clock::time_point()> now)
    : m_store(store), m_sessions(sessions), m_machines(machines), m_now(std::move(now))
{}

SavedPrinterMonitor::Record& SavedPrinterMonitor::record(const std::string& key)
{
    auto [it, added] = m_records.try_emplace(key);
    if (added) it->second.id = ++m_last_record;
    return it->second;
}

SavedPrinterCheck SavedPrinterMonitor::check_for(const DiscoveredPrinter& printer, const Record& record) const
{
    return {printer, m_store.code(printer), m_store.certificate(printer), record.id};
}

bool SavedPrinterMonitor::open_session(const DiscoveredPrinter& printer, Record& record, Clock::time_point now)
{
    switch (m_sessions.open(printer)) {
    case SavedPrinterSessionStart::not_opened: return false;
    case SavedPrinterSessionStart::missing_credentials:
        record.result = {PrinterLinkStatus::refused, PrinterLinkFailure::missing_credentials};
        record.checking = false;
        record.next_check = now + refusal_wait;
        BOOST_LOG_TRIVIAL(warning) << log_printer(printer, record.id)
            << " control=missing_credentials retry_in_s=" << refusal_wait.count();
        return true;
    case SavedPrinterSessionStart::no_transport: record.problem = Reason::no_transport; break;
    case SavedPrinterSessionStart::failed: record.problem = Reason::connect_failed; break;
    case SavedPrinterSessionStart::started: record.problem = Reason::none; break;
    }
    // Every attempt counts toward the backoff until fresh status resets it.
    record.failures = std::min(record.failures + 1, max_counted_failures);
    const auto delay = retry_delay(record.failures, false);
    record.next_check = now + delay;
    record.logged_session.reset();
    if (record.problem == Reason::none) record.logged_session = PrinterControlState::connecting;
    record.logged_receiving = false;
    const auto level = record.problem == Reason::none ? boost::log::trivial::info : boost::log::trivial::warning;
    BOOST_LOG_SEV(boost::log::trivial::logger::get(), level)
        << log_printer(printer, record.id) << " control="
        << (record.problem == Reason::no_transport ? "no_transport" :
            record.problem == Reason::connect_failed ? "start_failed" : "attempt_started")
        << " backoff_step=" << record.failures << " retry_eligible_in_s=" << delay.count();
    return true;
}

void SavedPrinterMonitor::log_session(const DiscoveredPrinter& printer, Record& record,
                                      const SavedPrinterSession& session, bool receiving)
{
    using Control = PrinterControlState;
    if (record.logged_session == session.state &&
        (session.state != Control::connected || record.logged_receiving == receiving)) return;
    const bool was_connected = record.logged_session == Control::connected;
    const bool was_receiving = record.logged_receiving;
    record.logged_session = session.state;
    record.logged_receiving = session.state == Control::connected && receiving;
    switch (session.state) {
    case Control::connecting:
        BOOST_LOG_TRIVIAL(info) << log_printer(printer, record.id) << " control=connecting";
        break;
    case Control::connected:
        BOOST_LOG_TRIVIAL(info) << log_printer(printer, record.id) << " control="
            << (receiving ? "status_received" : was_receiving ? "status_stale" : "waiting_for_status");
        break;
    case Control::offline:
        BOOST_LOG_TRIVIAL(warning) << log_printer(printer, record.id)
            << " control=" << (was_connected ? "connection_lost" : "connection_failed")
            << " reason=" << control_failure(session.error);
        break;
    case Control::rejected:
        BOOST_LOG_TRIVIAL(warning) << log_printer(printer, record.id) << " control=credentials_rejected";
        break;
    }
}

void SavedPrinterMonitor::tick(SavedPrinterChecks& checks)
{
    const auto running = checks.running();
    if (running >= max_running_checks) return;
    // Control sessions start only while no check is running.
    const bool ready = running == 0 && m_sessions.ready();
    const auto printers = m_store.list(); // A copy: opening a session can rewrite repaired entries.
    const auto now = m_now();
    for (std::size_t offset = 0; offset < printers.size(); ++offset) {
        const auto index = (m_cursor + offset) % printers.size();
        const auto& printer = printers[index];
        const auto key = printer.key();
        auto& record = this->record(key);
        if (m_in_flight.count(key)) continue;
        const auto id = saved_printer_device_id(printer);
        const auto local = m_machines.local(id);
        const bool receiving = local && local->connected;
        const auto session = m_sessions.find(id, receiving, now);
        if (session) {
            log_session(printer, record, *session, receiving);
            if (session->deferred) continue;
            if (record.retry_rejected && session->state == PrinterControlState::rejected) {
                if (!m_sessions.expire(id)) continue;
                record.retry_rejected = false;
                m_machines.mark_offline(id);
                m_cursor = (index + 1) % printers.size();
                return;
            }
            record.retry_rejected = false;
            if (session->stale) {
                if (!m_sessions.expire(id)) continue;
                record.problem = session->state == PrinterControlState::connected ? Reason::status_stopped
                                                                                  : Reason::attempt_timed_out;
                const auto delay = retry_delay(record.failures, false);
                record.next_check = now + delay;
                record.logged_session = PrinterControlState::offline;
                record.logged_receiving = false;
                BOOST_LOG_TRIVIAL(warning) << log_printer(printer, record.id) << " control="
                    << (record.problem == Reason::status_stopped ? "status_stopped" : "attempt_timed_out")
                    << " retry_in_s=" << delay.count();
                m_machines.mark_offline(id);
                m_cursor = (index + 1) % printers.size();
                return; // Retire at most one stale session per tick.
            }
            if (session->state == PrinterControlState::connected) {
                if (receiving) {
                    record.failures = 0;
                    record.problem = Reason::none;
                    record.checking = false;
                }
                continue;
            }
            // A pending attempt settles itself; rejected credentials wait for an edit or Reconnect.
            if (session->state != PrinterControlState::offline) continue;
        } else {
            record.retry_rejected = false;
            record.logged_session.reset();
            record.logged_receiving = false;
        }
        if (ready && now >= record.next_check && open_session(printer, record, now)) {
            m_cursor = (index + 1) % printers.size();
            return; // At most one new or retried control connection per tick.
        }
        if (session) continue; // A retired attempt waits for its own retry, not a check.
        if (const auto selected = m_machines.selected(id); selected && selected->connected) {
            // Reuse live telemetry instead of opening another authenticated connection.
            record.result = {PrinterLinkStatus::connected, PrinterLinkFailure::none};
            record.problem = Reason::none;
            record.checking = false;
            record.failures = 0;
            continue;
        }
        const auto check = check_for(printer, record);
        if (record.subject != check) {
            // Another address, code or entry starts over.
            record.subject = check;
            record.logged_check = false;
            record.checking = true;
            record.failures = 0;
            record.result = {PrinterLinkStatus::unreachable, PrinterLinkFailure::none};
            record.next_check = {};
        }
        if (now < record.next_check) continue;
        m_in_flight.insert(key);
        checks.start(check);
        m_cursor = (index + 1) % printers.size();
        return; // At most one new check per tick, including startup.
    }
}

bool SavedPrinterMonitor::deliver(const SavedPrinterCheckResult& update)
{
    m_in_flight.erase(update.check.printer.key());
    if (update.result.failure == PrinterLinkFailure::cancelled) return false;
    const auto current = m_store.find(saved_printer_prefix + update.check.printer.key());
    // An edited or removed printer's record was already dropped; never recreate it.
    if (!current) return false;
    auto& record = this->record(current->key());
    if (check_for(*current, record) != update.check) {
        record.next_check = {};
        return false;
    }
    const auto status = update.result.status;
    const bool learned = current->vendor == "bambu" &&
        should_store_certificate_pin(update.check.certificate, m_store.certificate(*current), update.certificate,
                                     status == PrinterLinkStatus::connected);
    m_store.record_check(*current, learned ? update.certificate : std::string(), update.serial);
    // The pin is part of the identity this record describes from now on.
    if (learned) record.subject = check_for(*current, record);
    const auto& result = update.result;
    const bool changed = !record.logged_check || record.result.status != result.status ||
        record.result.failure != result.failure || record.result.http_status != result.http_status ||
        record.result.curl_code != result.curl_code;
    record.result = result;
    record.logged_check = true;
    // A printer that answers while busy or not ready is reachable, not failing: keep the regular cadence.
    const bool answered = status == PrinterLinkStatus::connected || status == PrinterLinkStatus::not_ready;
    const auto previous_failures = record.failures;
    record.failures = answered ? 0 : std::min(record.failures + 1, max_counted_failures);
    record.checking = record.failures > 0 && record.failures < 3 && status != PrinterLinkStatus::refused;
    const auto delay = status == PrinterLinkStatus::refused ? refusal_wait : retry_delay(record.failures, answered);
    record.next_check = m_now() + delay;
    if (changed || (!answered && status != PrinterLinkStatus::refused && record.failures != previous_failures)) {
        const auto level = answered ? boost::log::trivial::info : boost::log::trivial::warning;
        BOOST_LOG_SEV(boost::log::trivial::logger::get(), level)
            << log_printer(*current, record.id) << " availability=" << check_status(status)
            << " reason=" << check_failure(result.failure) << " http_status=" << result.http_status
            << " curl_code=" << result.curl_code << " next_check_in_s=" << delay.count();
    }
    return learned;
}

void SavedPrinterMonitor::forget(const std::string& key) { m_records.erase(key); }

void SavedPrinterMonitor::check_now(const std::string& key)
{
    auto& record = this->record(key);
    BOOST_LOG_TRIVIAL(info) << "[PrinterLink] printer=" << record.id << " manual_retry";
    record.retry_rejected = true;
    record.logged_session.reset();
    record.logged_receiving = false;
    record.problem = Reason::none;
    record.checking = true;
    record.next_check = {};
}

SavedPrinterSnapshot SavedPrinterMonitor::snapshot(const DiscoveredPrinter& printer)
{
    SavedPrinterSnapshot result;
    const auto found = m_records.find(printer.key());
    const Record* record = found == m_records.end() ? nullptr : &found->second;
    if (record) result.check = record->result;
    const auto set = [&result](State state, Reason reason = Reason::none) {
        result.state = state;
        result.reason = reason;
        return result;
    };
    const auto from_machine = [&](const SavedPrinterMachine& machine) {
        if (machine.connecting) return set(State::connecting, Reason::machine_connecting);
        result.reported_job = machine.reported_job;
        if (!machine.printing && !machine.paused) return set(State::connected);
        result.progress = machine.progress;
        return set(State::printing, machine.paused ? Reason::paused : Reason::none);
    };
    const auto id = saved_printer_device_id(printer);
    const auto local = m_machines.local(id);
    const bool receiving = local && local->connected;
    if (const auto session = m_sessions.find(id, receiving, m_now())) {
        switch (session->state) {
        case PrinterControlState::connecting: return set(State::connecting, Reason::opening_controls);
        case PrinterControlState::rejected: return set(State::rejected, Reason::controls_rejected);
        case PrinterControlState::offline:
            result.control_error = session->error;
            return set(State::offline, record && record->problem != Reason::none ? record->problem : Reason::connection_lost);
        case PrinterControlState::connected: return receiving ? from_machine(*local) : set(State::stale);
        }
    }
    // Without a session, a machine selected for monitoring outranks an older check.
    if (const auto selected = m_machines.selected(id)) {
        if (selected->connected) return from_machine(*selected);
        if (!record || (record->problem == Reason::none && record->result.failure == PrinterLinkFailure::none))
            return set(State::connecting, Reason::waiting_for_status);
    } else if (receiving) {
        return from_machine(*local);
    }
    if (!record) return set(State::saved);
    if (record->problem != Reason::none) return set(State::offline, record->problem);
    if (record->checking) return set(State::checking);
    switch (record->result.status) {
    case PrinterLinkStatus::connected: return set(State::available);
    case PrinterLinkStatus::not_ready: return set(State::not_ready);
    case PrinterLinkStatus::refused: return set(State::rejected);
    case PrinterLinkStatus::unreachable: break;
    }
    return set(State::offline);
}

} // namespace Slic3r
