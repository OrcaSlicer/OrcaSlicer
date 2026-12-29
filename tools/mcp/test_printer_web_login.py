#!/usr/bin/env python3
"""Check Device web sign-in and print-host authentication on two loopback origins.
See test_printer_web_login in test-entries/windows_web.md. Run after orca_mcp.py launch.
"""

import contextlib
import http.server
import sys
import threading

import orca_mcp
from checks import GENERIC_PLA, KLIPPER, KLIPPER_STD, Checks, reached, run, start, until, values, wait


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
        self.server.preflights.append(self.path)
        self.send_error(403)

    def do_GET(self):
        self.server.requests.append((self.path, self.headers.get("X-API-Key")))
        if self.path == "/api/version":
            self.reply('{"api":"0.1","text":"OctoPrint 1.10.0"}', "application/json")
        elif self.path.endswith("/login"):
            self.reply("signed in")
        elif self.path == "/prusalink/":
            self.reply("<script>fetch('check')</script>", "text/html")
        elif self.path in ("/prusaconnect/", "/simplyprint/"):
            # Report back only after the browser has read the cross-origin response.
            self.reply(f"""<script>
                fetch('check')
                    .then(() => fetch('{self.server.login}{self.path}login'))
                    .then(response => response.text())
                    .then(text => fetch(text === 'signed in' ? 'success' : 'failure'))
                    .catch(() => fetch('failure'))
            </script>""", "text/html")
        else:
            self.reply("ok")


@contextlib.contextmanager
def serve():
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        server.url = f"http://127.0.0.1:{server.server_port}"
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
                t.equal("Connect API uses the upload key", [k for p, k in printer.requests if p == "/api/version"], [key])

            run(client, "view_set", tab="device")
            t.equal(f"Device for {host}", client.call("app_state")["tab"], "monitor")
            if host == "prusalink":
                # The initial load can fetch before Orca installs its script and reloads the page.
                t.check("PrusaLink web page uses its key",
                        reached(lambda: (path + "check", key) in printer.requests, "PrusaLink fetch with its API key"))
                continue

            def outcomes():
                return {p for p, _ in printer.requests if p in (path + "success", path + "failure")}

            until(outcomes, f"{host} sign-in result")
            wait(client, "idle")
            t.equal(f"{host} web page fetches without a key",
                    {k for p, k in printer.requests if p == path + "check"}, {None})
            t.equal(f"{host} sign-in needs no preflight", [p for p in login.preflights if p == path + "login"], [])
            t.equal(f"{host} sign-in receives no key", {k for p, k in login.requests if p == path + "login"}, {None})
            t.equal(f"{host} page reads the sign-in response", outcomes(), {path + "success"})
    return t.exit_code()


if __name__ == "__main__":
    sys.exit(main())
