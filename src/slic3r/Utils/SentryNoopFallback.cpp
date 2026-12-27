/**
 * @file SentryNoopFallback.cpp
 * @brief No-op fallback for the Snapmaker app_common Sentry wrapper when the real
 *        SDK is not linked (SLIC3R_SENTRY undefined). Mirrors the declarations in
 *        SentryWrapper.hpp; every function here does nothing. When SLIC3R_SENTRY
 *        IS defined this file compiles to nothing and the real implementation in
 *        SentryWrapper.cpp takes over.
 */

#include "app_common/SentryWrapper.hpp"
#include <string>

#ifndef SLIC3R_SENTRY
namespace Slic3r {

void initSentry() {}
void exitSentry() {}
void flushSentry(unsigned int /*timeout_ms*/) {}

void sentryReportLog(SENTRY_LOG_LEVEL   /*logLevel*/,
                     const std::string& /*logContent*/,
                     const std::string& /*funcModule*/,
                     const std::string& /*logTagKey*/,
                     const std::string& /*logTagValue*/,
                     const std::string& /*logTraceId*/) {}

void set_sentry_tags(const std::string& /*tag_key*/, const std::string& /*tag_value*/) {}

} // namespace Slic3r
#endif