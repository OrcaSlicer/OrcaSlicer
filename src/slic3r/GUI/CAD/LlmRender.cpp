#include "slic3r/GUI/CAD/LlmRender.hpp"

#include <md4c/src/md4c.h>
#include "md4c/src/md4c-html.h"

#include <boost/algorithm/string/predicate.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace Slic3r { namespace GUI {

const char* const kLlmPagePolicy = "default-src 'none'; style-src 'unsafe-inline'; img-src data:";

namespace {

std::string html_escape(const std::string& s)
{
    std::string o;
    o.reserve(s.size());
    for (char c : s) switch (c) {
        case '\x26': o += "\x26" "amp;"; break;
        case '<': o += "\x26" "lt;"; break;
        case '>': o += "\x26" "gt;"; break;
        case '"': o += "\x26" "quot;"; break;
        case '\n': o += "<br>"; break;
        default: o += c;
    }
    return o;
}

// A link can come from a model or from a project someone else saved: only web and mail addresses are kept, the rest go nowhere
// (a file: or data: one would replace the chat with a page that has no policy). md4c writes links as <a href="...">, and text
// never holds a raw '<'.
void keep_web_links(std::string& html)
{
    static const std::string open = "<a href=\"";
    for (size_t at = html.find(open); at != std::string::npos; at = html.find(open, at)) {
        at += open.size();
        const size_t      end = html.find('"', at);
        if (end == std::string::npos) return;
        const std::string url = html.substr(at, end - at);
        bool              ok  = false;
        for (const char* scheme : {"http://", "https://", "mailto:"})
            ok = ok || boost::algorithm::istarts_with(url, scheme);
        if (!ok) html.replace(at, end - at, "#");
    }
}

std::string chomp(const std::string& t) { return !t.empty() && t.back() == '\n' ? t.substr(0, t.size() - 1) : t; }

} // namespace

std::string llm_markdown_html(const std::string& md)
{
    std::string out;
    md_html(md.data(), static_cast<MD_SIZE>(md.size()), [](const MD_CHAR* t, MD_SIZE n, void* u) { static_cast<std::string*>(u)->append(t, n); }, &out,
            MD_DIALECT_GITHUB | MD_FLAG_STRIKETHROUGH | MD_FLAG_NOHTML, 0);
    keep_web_links(out);
    return out;
}

// Replies go through md4c (tables, lists, code), the rest is escaped text. The page has no script: the pane scrolls it from outside.
std::string llm_chat_page(const std::vector<LlmLine>& lines, const std::string& fg, const std::string& bg, const std::string& user_label)
{
    std::string h = std::string("<html><head><meta charset=\"utf-8\"><meta http-equiv=\"Content-Security-Policy\" content=\"") + kLlmPagePolicy + "\">" +
                    "<style>body{color:" + fg + ";background-color:" + bg + ";font-family:sans-serif;font-size:13px;margin:6px}"
                    "a{color:#009688} p{margin:4px 0} ul,ol{padding-inline-start:20px;margin:4px 0}"
                    "table{border-collapse:collapse;margin:4px 0} th,td{border:1px solid #888;padding:2px 6px} th{background:rgba(128,128,128,.2)}"
                    "pre{background:rgba(128,128,128,.15);padding:4px;overflow-x:auto} code{font-family:monospace}"
                    ".u{color:#007a74;font-weight:bold} .t{white-space:pre-wrap} .d{opacity:.55} .e{color:#be2828}</style></head><body>";
    std::string reply;   // consecutive reply lines form one markdown block, so a table or a list is not cut at a line break
    const auto flush = [&]() {
        if (!reply.empty()) { h += llm_markdown_html(reply); reply.clear(); }
    };
    for (const LlmLine& l : lines) {
        if (l.kind == LlmLineKind::Reply) { reply += l.text; continue; }
        flush();
        switch (l.kind) {
        case LlmLineKind::User:  h += "<div><span class=\"u\">" + html_escape(user_label) + ": </span>" + html_escape(chomp(l.text)) + "</div>"; break;
        case LlmLineKind::Tool:  h += std::string("<div class=\"t") + (l.dim ? " d" : "") + "\">" + html_escape(chomp(l.text)) + "</div>"; break;
        case LlmLineKind::Error: h += "<div class=\"t e\">" + html_escape(chomp(l.text)) + "</div>"; break;
        case LlmLineKind::Reply: break;
        }
    }
    flush();
    return h + "</body></html>";
}

}} // namespace Slic3r::GUI
