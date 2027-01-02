#!/usr/bin/env python3
"""Check Device web sign-in and print-host authentication on two loopback origins.
See test_printer_web_login in test-entries/windows_web.md. Run after orca_mcp.py launch.
"""

import contextlib
import http.server
import os
import sys
import threading

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import orca_mcp  # noqa: E402
from checks import GENERIC_PLA, KLIPPER, KLIPPER_STD, Checks, reached, run, start, until, values  # noqa: E402


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def reply(self, body, content_type="text/plain"):
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Cache-Control", "no-store")
        self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()
        self.wfile.write(body.encode())

    def do_OPTIONS(self):
        with self.server.lock:
            self.server.preflights.append(self.path)
        self.send_error(403)

    def do_GET(self):
        with self.server.lock:
            self.server.requests.append((self.path, self.headers.get("X-API-Key")))
        if self.path == "/api/version":
            self.reply('{"api":"0.1","text":"OctoPrint 1.10.0"}', "application/json")
        elif self.path.endswith("/login"):
            self.reply("signed in")
        elif self.path == "/prusalink/":
            self.reply("<script>fetch('check')</script>", "text/html")
        elif self.path in ("/prusaconnect/", "/prusaconnect/next/", "/simplyprint/", "/simplyprint/next/"):
            # Report back only after the browser has read the cross-origin response.
            self.reply(f"""<script>
                window.addEventListener('load', () => fetch('check')
                    .then(() => fetch('{self.server.login}{self.path}login'))
                    .then(response => response.text())
                    .then(text => fetch(text === 'signed in' ? 'success' : 'failure'))
                    .catch(() => fetch('failure')))
            </script>""", "text/html")
        else:
            self.reply("ok")


@contextlib.contextmanager
def serve():
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        server.url = f"http://127.0.0.1:{server.server_port}"
        server.lock = threading.Lock()
        server.requests = []
        server.preflights = []
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            yield server
        finally:
            server.shutdown()


def main():
    client, _ = orca_mcp.session_client()
    t = Checks()
    t.equal("default printer, process and filament", start(client),
            {"printer": KLIPPER, "process": KLIPPER_STD, "filaments": [GENERIC_PLA]})
    agents = client.call("preferences_get", keys=["use_printer_agents"])["items"]
    if not t.equal("printer agents are off", [p["value"] for p in agents], [False]):
        return t.exit_code()

    with serve() as printer, serve() as login:
        printer.login = login.url
        for host in ("prusalink", "prusaconnect", "simplyprint"):
            path = f"/{host}/"
            key = f"dummy-{host}"
            settings = {"host_type": host, "print_host": printer.url, "print_host_webui": printer.url + path,
                        "printhost_apikey": key}
            run(client, "view_set", tab="prepare")
            t.equal(f"Prepare before {host}", client.call("app_state")["tab"], "prepare")
            run(client, "settings_set", type="printer", values=settings)
            if not t.equal(f"{host} connection settings", values(client, settings, "printer"), settings):
                return t.exit_code()
            if host == "prusaconnect":
                t.equal("Connect API test succeeds", client.call("printer_test_host")["ok"], True)
                with printer.lock:
                    keys = [k for p, k in printer.requests if p == "/api/version"]
                t.equal("Connect API uses the upload key", keys, [key])

            run(client, "view_set", tab="device")
            t.equal(f"Device for {host}", client.call("app_state")["tab"], "monitor")
            if host == "prusalink":
                # The initial load can fetch before Orca installs its script and reloads the page.
                def keyed():
                    with printer.lock:
                        return (path + "check", key) in printer.requests

                t.check("PrusaLink web page uses its key", reached(keyed, "PrusaLink fetch with its API key"))
                continue

            def reported(page):
                with printer.lock:
                    return any(p in (page + "success", page + "failure") for p, _ in printer.requests)

            until(lambda: reported(path), f"{host} sign-in result")
            # A user script added on load only runs in the next document. App idle does not wait for WebView.
            run(client, "webview_run_javascript", code="location.replace('next/'); true")
            until(lambda: reported(path + "next/"), f"{host} second sign-in result")
            with printer.lock, login.lock:
                requests = printer.requests.copy()
                logins = login.requests.copy()
                preflights = login.preflights.copy()
            for page in (path, path + "next/"):
                t.equal(f"{page} fetches without a key", {k for p, k in requests if p == page + "check"}, {None})
                t.equal(f"{page} needs no preflight", [p for p in preflights if p == page + "login"], [])
                t.equal(f"{page} sign-in receives no key", {k for p, k in logins if p == page + "login"}, {None})
                outcomes = {p for p, _ in requests if p in (page + "success", page + "failure")}
                t.equal(f"{page} reads the sign-in response", outcomes, {page + "success"})
    return t.exit_code()


if __name__ == "__main__":
    sys.exit(main())
