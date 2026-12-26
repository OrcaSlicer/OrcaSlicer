# Printer communication capture

The printer communication capture records the traffic between OrcaSlicer and printers and printer
clouds as a file of JSON lines, one record per message or event. It covers every channel the app can
observe, for every printer agent: MQTT messages, discovery, connection lifecycle, print jobs, camera
signaling, file tunnels and HTTP. It exists for protocol analysis: to see what the app actually sent a
printer, what came back, and how the app classified it, without a packet capture and in a form a printer
maker can read. Payloads are redacted by key name as they are written, so a capture can be shared.

`scripts/printer_comm_report.py` summarises a capture or renders it as a Markdown transcript, and the
record format below is the contract between the two. How to use a capture to debug a printer is a
how-to for printer makers and lives in the OrcaSlicer wiki's developer reference.

## Build switch

The capture is a compile-time feature behind the CMake option `ORCA_PRINTER_COMM_LOG`, which is on by
default. Without the option the logger's source is not compiled and every capture call site compiles to
nothing, so such a build runs exactly the code it would without the feature. Call sites put their
capture code in two macros, or in an `#ifdef ORCA_PRINTER_COMM_LOG` block where the code is longer:

- `PRINTER_COMM_LOG(statements)` keeps the statements only in a capture build;
- `PRINTER_COMM_RESULT(expr, statements)` evaluates to `expr`; a capture build first runs the
  statements, which see the value as `rc`. This records a call's result without restructuring the call
  site.

A capture build records from start-up; there is no runtime switch. The app initialises the logger while
it sets up its configuration, and nothing is recorded before that.

## Files

Each process writes `<data_dir>/log/printer_comm/printer_comm_<YYYYMMDD>_<HHMMSS>_<pid>.jsonl`, opened
when the first record is written. The subdirectory keeps captures out of the app's log retention sweep,
which keeps the newest regular files directly under `<data_dir>/log` within a fixed count: captures there
would be deleted and would push `debug_*.log` files out. Captures are therefore never cleaned up by the
app and accumulate until deleted.

When a file reaches 200 MiB the next record opens a new file with a new time stamp, and throttling
starts afresh in it; record numbers continue across files. The file is buffered and flushed when a
record is written at least 1 s after the previous flush, and on exit, so the newest records can sit in
the buffer until the next record or until the app quits.

A capture must never break what it observes. Any fault while recording, such as a directory or file that
cannot be created or a failed write, disables the capture for the rest of the session and is reported
once in the app log; it never reaches the caller. A payload byte that is not valid UTF-8 is replaced
instead of failing the record. One process-wide logger serves all threads under a single lock, so
records appear in the order the calls were made.

## Where traffic is captured

Each channel is recorded at the point where the app can see it, so the capture shows what the app
handed over and received rather than the bytes on the socket.

| Channel | Captured at | Records |
| --- | --- | --- |
| Messages from printers and clouds, any agent | The agent's message callbacks in `GUI_App`, before the device layer parses them | `mqtt` `recv`, as the agent handed them over, after its adaptation; `consumed` marks a network-layer signal handled before parsing |
| Replies the Orca agent keeps (`files.*`) | The Orca agent, which consumes them itself | `mqtt` `recv` with `consumed` `true` |
| Requests to Orca printers, LAN session and Orca Cloud relay | The Orca MQTT client, when it publishes | `mqtt` `send` for every request, the agent's own included, with `qos` and `rc` `0`; a request the agent refuses before publishing leaves no record |
| Requests to Bambu printers | The Bambu agent, as handed to the network plug-in | `mqtt` `send` with the plug-in's return code; a payload that is not JSON as an `mqtt` `send_unparsed` event |
| Bambu network plug-in calls | The Bambu agent | `agent`, `bind` and `printjob` events with arguments, return codes and progress callbacks |
| Connection lifecycle, any agent | The app's agent callbacks | `lifecycle` events `server_connected`, `printer_connected`, `subscribe_failure`, `local_connect` |
| Orca MQTT connection lifecycle | The Orca MQTT client | `lifecycle` events `mqtt_connack`, `mqtt_suback`, `mqtt_closed`, `mqtt_error`, each with its `transport` |
| Discovery, any agent | The app's discovery callback | `discovery` `ssdp` with the discovery record the agent reported |
| HTTP | The app's HTTP client (`Slic3r::Http`), for every request | `http` events named after the method: URL, request headers, request size and first 2 KiB, curl code, status, response size and first 8 KiB |
| Cloud | The app, for HTTP errors any cloud agent reports; the Bambu cloud agent, for its REST calls through the plug-in | `cloud` `http_error`; `cloud` events named after the call, with the status and first 64 KiB of the body |
| Camera | Camera playback, the Bambu cloud agent and the Orca Cloud signaling channel | `video` events: playback inputs and redacted stream URLs, Bambu camera URL requests, WebRTC signaling messages |
| Bambu file tunnels | The Bambu file browser and file-transfer module | `tunnel` and `filetransfer` events |

The MQTT CONNECT and SUBSCRIBE packets themselves are not recorded, only their outcomes as lifecycle
events. Requests that the Moonraker-family agents (Moonraker, Qidi, Snapmaker) or a Python agent send
over their own transports are not recorded; their received messages are, at the callbacks, and so is any
request they make through the app's HTTP client. `transport` names the callback or path a message used, not the physical transport: an OPCP LAN
session over WebSocket is `lan-mqtt`.

## Record format

Each line is one compact JSON object. Keys in every object, payloads included, are sorted by byte value
(upper case before lower case), so wire key order is not preserved.

Every record carries:

| Field | Type | Meaning |
| --- | --- | --- |
| `kind` | string | `mqtt` or `event` |
| `seq` | integer | Record number from 1, unique within the process |
| `ts` | string | Local wall-clock time, `YYYY-MM-DDTHH:MM:SS.mmm±HHMM` |
| `t_ms` | integer | Milliseconds on a monotonic clock since the logger was initialised |

An `mqtt` record adds:

| Field | Type | Present | Meaning |
| --- | --- | --- | --- |
| `dir` | string | always | `send` or `recv` |
| `transport` | string | always | `lan-mqtt`, `cloud-mqtt`, or for received account-level messages `user-mqtt` |
| `dev` | string or null | always | `#` and 8 hex digits, a pseudonym of the device id (of the user id for `user-mqtt`) |
| `cmd` | string | always | Message name, below; `unparsed` for a received payload that is not JSON |
| `msg_kind` | string | when `print.msg` is a number | `full` for `0`, `diff` otherwise |
| `qos` | integer | sends | QoS passed with the send |
| `rc` | integer | sends | Result of the send at the point it was captured |
| `bytes` | integer | receives | Size of the received payload |
| `consumed` | boolean | receives | The message was handled before the device layer parsed it |
| `rate_limited` | integer | after throttling | Records of the same key dropped since the previous one |
| `payload` | object | parsed messages | The message after redaction |
| `raw`, `truncated` | string, boolean | `unparsed` | The first 4096 bytes as masked text (a size note when they are not text), and whether the payload was longer |

`cmd` is `<namespace>.<command>` for the first of `print`, `pushing`, `system`, `info`, `upgrade`,
`camera`, `xcam`, `event` and `files` present at the top level of the payload, the bare namespace when
its object has no string `command`, and `unknown` for any other payload. A request the Orca MQTT client
publishes that is not JSON, or is larger than 1 MiB, is kept as masked text in `payload`.

An `event` record adds `cat` (the category), `name`, and `fields` with the event's data after
redaction.

## Throttling

`mqtt` records are throttled per device, transport, `cmd` and `msg_kind`, so a chatty message never
starves another device or another message shape. The first 20 records of each key are written, then at
most one every 30 s, and that record's `rate_limited` counts the ones dropped in between. Status reports,
which arrive about once a second per printer, are the main reason.

Requests the app sends with a `sequence_id` in its own band, 20000 to 29999, are never throttled, nor
are `unparsed` messages or events. Replies are throttled like any other received message. Because
events are never throttled, discovery events dominate long captures.

## Redaction

Redaction runs over `payload` and `fields` before a record is written. It matches key names without
regard to case, at any depth:

| Keys | Replacement |
| --- | --- |
| `access_code`, `user_access_code`, `dev_access_code`, `passwd`, `password`, `pwd`, `ticket`, `token`, `access_token`, `refresh_token`, `auth_token`, `authkey`, `auth_key`, `secret`, `sec_link`, `license`, `auth_code`, `code_verifier`, `id_token`, `provider_token`, `provider_refresh_token`, `client_secret`, `api_key`, `apikey`, `credential` | `<redacted:{fingerprint}>` |
| `dev_id`, `sn`, `uid`, `user_id`, `userid`, `machine_id`, `email`, `phone` (non-empty strings) | `#{fingerprint}`, the same pseudonym the `dev` field uses |
| `user_metadata`, `identity_data` | `<redacted>`: personal profile objects from sign-in responses are dropped whole |
| `url`, `rtsp_url` (strings) | The password of `user:password@` and the values of `passwd=`, `password=`, `authkey=`, `token=`, `license=`, `uid=`, `device=`, `cli_id=` replaced with `<redacted:{fingerprint}>` |
| `topic`, `request` (strings) | A leading device id replaced with `#{fingerprint}`, keeping a `tunnel/` prefix and anything after the first `\|` |
| `headers` (array of `Name: value` strings) | The value of `Authorization`, `apikey`, `api-key`, `Cookie`, `Set-Cookie`, `X-Auth-Token`, `X-Api-Key`, `X-Token`, `X-Orca-Sig` replaced |

A key-name pass cannot see into a string, so call sites hand text bodies (HTTP bodies, JSON strings from
the network plug-in, plug-in log lines, unparsed messages) through one helper first. JSON that fits the
size limit is kept parsed, so key redaction applies to it; longer JSON is redacted and then cut to the
limit as text. Other text is cut at a UTF-8 boundary and the value after any secret key name written as
`key=value`, `key: value` or `"key": "value"` is masked. A body that is not text becomes a note of its
size. Camera signaling messages keep their protocol fields, but an SDP body is reduced to its size and an
ICE candidate to its type, since they carry the session's ICE password and the host's addresses.

A fingerprint is the low 32 bits of the 64-bit FNV-1a hash of the value, or of its JSON text for a
value that is not a string. Equal values get equal fingerprints across records and files, so a reader
can follow a device or a credential through a capture without seeing it. URLs that a call site has
already redacted are redacted again by key, so a value inside such a URL carries the fingerprint of its
first `<redacted:…>` text: it matches the same value in other such URLs but not under a key such as
`password`.

The fingerprint keeps plaintext off disk but is not a security boundary: it is short and unsalted, so a
low-entropy value such as an access code can be recovered by brute force. Key names spelled differently
(`accessToken`) and numeric `uid` or `user_id` values are not matched. IP addresses, printer and account
names, file and model names, and hardware serials other than `sn` are kept. A capture needs a review
before it is shared.

## Main implementation locations

- [`PrinterCommLogger`](../../src/slic3r/Utils/PrinterCommLogger.hpp) — the logger, the capture macros,
  record format, throttling and redaction
- [`GUI_App`](../../src/slic3r/GUI/GUI_App.cpp) — initialisation, received messages, discovery and
  lifecycle events
- [`OrcaMqttConnection`](../../src/slic3r/Utils/OrcaMqttConnection.cpp) — requests to Orca printers and
  the Orca MQTT lifecycle
- [`BBLPrinterAgent`](../../src/slic3r/Utils/BBLPrinterAgent.cpp) — requests to Bambu printers and
  network plug-in calls
- [`Http`](../../src/slic3r/Utils/Http.cpp) — HTTP requests
- [`printer_comm_report.py`](../../scripts/printer_comm_report.py) — capture summary and transcript
