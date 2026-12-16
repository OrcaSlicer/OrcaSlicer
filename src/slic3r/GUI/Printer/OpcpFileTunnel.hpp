#pragma once

#include "PrinterFileSystem.h"

#include <memory>
#include <slic3r/GUI/Printer/BambuTunnel.h>
#include <string>

namespace Slic3r {
class IPrinterAgent;

namespace GUI {

// What a tunnel shares with the agent calls it has running.
struct OpcpFileTunnelState;

// The file transport of an OPCP printer, in place of Bambu's tunnel library: it answers
// PrinterFileSystem's file protocol (list, pictures and metadata, download, delete, cancel)
// with the printer agent's file calls, which speak OPCP's `files` commands and file API
// (OPCP 07, Files and print jobs). PrinterFileSystem picks it for a URL made by url().
//
// The `model` listing is one directory of the `gcodes` root, the request's `path` ("" for the root):
// its `.gcode` and `.3mf` files and its directories, marked `is_dir`. The `timelapse` listing is the
// `timelapse` root, its videos without the pictures stored beside them.
// The agent's callbacks may arrive on any thread, so replies wait in a queue that
// PrinterFileSystem's receive thread reads with read_sample().
class OpcpFileTunnel
{
public:
    static std::string url(const std::string& dev_id);
    static bool        is_url(const std::string& url);
    // The tunnel calls PrinterFileSystem makes for a session opened with url().
    static const BambuLib& library();

    OpcpFileTunnel(std::string dev_id, std::shared_ptr<IPrinterAgent> agent);
    ~OpcpFileTunnel();

    OpcpFileTunnel(const OpcpFileTunnel&)            = delete;
    OpcpFileTunnel& operator=(const OpcpFileTunnel&) = delete;

    // One request of the file protocol: `{"cmdtype":…,"sequence":…,"req":{…}}`.
    void send_message(const std::string& message);
    // The next reply, valid until the next call: Bambu_success, or Bambu_would_block when
    // none is waiting.
    int read_sample(Bambu_Sample& sample);
    // Drops what is still running: its replies are discarded.
    void close();

private:
    std::shared_ptr<OpcpFileTunnelState> m_state;
    std::string                          m_sample;
};

}} // namespace Slic3r::GUI
