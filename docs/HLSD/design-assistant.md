# Design Assistant — High Level Design

## Purpose and scope

The Assistant is a chat pane in the Design tab. A person asks in words ("make the pad 15 mm", "add a 6 mm hole through the
top face") and an AI agent changes the open design. It is a client of the app's own MCP server, like any agent that is set
up from outside (see [mcp-server.md](mcp-server.md)): it has no commands of its own, no socket of its own, and nothing it
does is out of the journal, the replay export or the Agent Activity pane.

Out of scope: no agent is installed or signed in by the app; the pane does not
choose which commands the catalog has.

## Connection

The pane reaches the server in two ways, by the agent chosen in its Settings.

- **API agents** (Anthropic, an OpenAI-compatible server, Ollama): the app runs the tool loop itself, on a worker thread.
  `LlmMcpClient` (`CAD/LlmMcp.cpp`) POSTs JSON-RPC to `http://127.0.0.1:<port>/mcp` with the Assistant's bearer token, which
  it reads from the running `McpEndpoint`: `initialize` (the client is named "Orca-CAD Assistant" in the activity log),
  `tools/list`, `tools/call`. The server's own instructions follow the Assistant's system text. Each provider is a class
  behind one interface (`CAD/LlmApi.cpp`).
- **Agent CLIs** (Claude Code, opencode, agy, Codex): each is one class and one line of the list in `CAD/LlmCli.cpp` (the
  private configuration of a run and what it may do, how a line of its output reads). The app starts the CLI with that
  configuration, whose MCP server is this program run as `--mcp-stdio --datadir <the data folder>`, given the Assistant's
  token as `ORCA_MCP_TOKEN` in it (written owner-only, removed when the turn ends).

One conversation (`LlmConversation`) holds the agent, the session that continues it and a private folder in the temp folder,
and drops them together: on New chat, when the pane closes, and with the first message to another agent. The folder has the
copies of the attachments and the pasted images (`files/`), an empty start folder (`ws/`) and what a CLI keeps of the
session (agy's home and Codex's `CODEX_HOME`, each with a link to the user's sign-in, never a copy; on Windows the link
needs Developer Mode or administrator rights, and the turn says so).

What each CLI may do, on every turn:

| Agent | Tools | Files it may read |
|---|---|---|
| Claude Code | `--tools Read`, the app's three tools pre-approved, `--permission-mode dontAsk` | `files/` (`--add-dir`) and the start folder |
| opencode | `"*": "deny"`, then `read`, `glob`, `grep`, `execute` (its sandboxed way to MCP tools) and `orcaslicer_*` | `files/`, the start folder, its own parked tool results |
| agy | `mcp(orcaslicer/*)` only | `files/` |
| Codex | no shell, no file edits, no web, read-only sandbox | none: images go with `--image`, text in the message |

Settings that differ from one agent to the next (executable, model, API URL, extra arguments) are kept for each agent
(`llm_model.opencode`, ...). Values written before that are moved once to the agent that was selected.

The endpoint must be on (Preferences, MCP). When it is not, the pane says so and does not start it.

## What the agent is given

The model is given three tools, `tool_list`, `tool_describe` and `tool_call`, with the schemas `tools/list` gives, and is
told to find a Design command with `tool_list {group: "Design"}`, read its manual with `tool_describe`, and run it with
`tool_call`. Nothing is named in the app that the catalog does not name: the system prompt (`CAD/LlmPrompt.hpp`) uses
command names only, and a unit test reads them out of the text and looks each up in the catalog.

The check on a call belongs to the endpoint. The endpoint has two bearer tokens: the install's, which other MCP clients
use and which may call every command, and the Assistant's, made at random each time the endpoint listens and kept in
memory. A connection that presents the Assistant's token is bound to the Assistant scope: `McpProtocol` runs the scope's
guard, `llm_call_refusal`, on every `tools/call` before anything else, whichever agent is on the other end, and a refusal
is an error result the model reads (and the activity log shows). A `tool_call` may run a Design command, or a command the
catalog marks read-only (`window_screenshot`, `app_state`); any other command is refused, and so is `app_log` by name, since
the log can hold a print host's address with its password. A call that sets `overwrite`
(or `on_conflict: "overwrite"`) is refused too: the Assistant never replaces a file. The rule is read from the catalog
entry (group, read-only), not from a list of names. The API loop also checks before it sends, for an early, readable
refusal. What the Assistant reads has secrets hidden: the values of password, key and token settings, the credentials in a
print host's address, and the secret fields of a window in `widget_list`. Claude Code is also denied `Bash`, `Edit`, `Write`, `NotebookEdit`, `WebFetch` and `WebSearch` on its command
line, which wins over any allow rule in the user's own settings.

What the model writes is untrusted: the pane renders it as markdown with raw HTML escaped and puts a content security
policy on the page (`default-src 'none'; style-src 'unsafe-inline'; img-src data:`), so a reply can run no script and
load nothing (`CAD/LlmRender.cpp`, which a unit test reads without a window). Only `http`, `https` and `mailto` links
keep their address.

## Edit, do not recreate

An agent asked to change one feature used to delete the part and draw it again. The guidance, in three places, says: to
change something, read it (`design_describe`, `feature_describe`) and edit that feature in place (`design_set_variable`
for a field a variable drives, `feature_edit`, `feature_set_expression`, `sketch_edit` for sketch geometry that has no
dimension), and do not use `design_new` or `feature_delete` and draw again unless the user asks for a different part.

- The Design commands' index in `tool_list`'s description (`design_command_index()`, "Changing a Design part"): every client
  reads it with the tool list, and it has no 4096-character limit like the server's instructions.
- The Assistant's system prompt (`kLlmSystemPrompt`) points to it in one sentence.
- Each turn is counted (`LlmTurnStats`): reads, edits, deletes, creates, and creates after a delete in the same turn. The
  count is in the log ("Assistant turn: ...") and, when a turn drew a part again, in the pane's end-of-turn line.

The count is telemetry, not a refusal.

## Undo

A turn's changes are one undo step: the pane brackets the turn with `CadDocument::begin_group` and `end_group`, which keep
the snapshot taken before the turn's first edit and drop the rest. The group counts its own checkpoints, so it also holds
when the undo history is full (`undo_depth()` stops growing there), and a replay or a script can group the same way.
"Undo this turn" takes that step back, and shows when the turn made any.

## What the pane offers

"Look at the viewport" is offered for the CLI agents only: `window_screenshot` answers with an image, which an API agent's
tool result does not carry, so the box is hidden for them. Attachments reach an agent as data (`LlmTurnInput`): a CLI is
told the paths of the copies in the conversation's folder, an API agent is given the images and the text, and the CAD files
by their own path for `design_import_step`.

## The chat in the project

The chat is not saved unless the user turns on "Save the chat in this project" in the pane's Settings; a new project starts
with it off. With it on, the chat is saved in the project (`Metadata/orca_cad_chat.json`, `Model::cad_chat`), comes back when
the project is opened, and anyone who gets the file can read it. The choice belongs to the project: the entry is there only
when saving is on.

```json
{"version":1,"lines":[{"kind":"user","text":"..."},{"kind":"reply","text":"..."},{"kind":"tool","text":"...","dim":true}]}
```

- Stored: the user's messages, the replies, and the one-line names of the actions (and "[2 attached]", without names).
  Not stored: error lines and raw tool calls (they can hold local paths), attachments, settings, keys, session ids.
- A project with saving off has no such entry. A sliced file (`.gcode.3mf`) and a published one (File > Publish 3MF) never
  carry it. An older build ignores it.
- A chat of a later format version is not shown: the pane says so and leaves the entry as it is until the user clicks New
  chat or changes the box.
- The entry may come from anyone. Reading it (`CAD/LlmChat.cpp`) never fails and is bounded: 2 MiB of JSON, then the
  newest 2000 lines, 200 KiB and 4000 newlines of text; unknown entries are skipped. It is drawn like any reply (no raw
  HTML, the page policy), and only `http`, `https` and `mailto` links keep their address.
- It is only shown. No part of it is sent to an agent, and no agent session is stored or resumed: after a project is
  opened the next message starts a new conversation, and the pane says so under the restored lines.
- Opening or closing a project stops a turn in flight. The chat is not part of the design history: undo leaves it.

## Keys and privacy

An API key is kept in the system keyring, or read from `ORCA_LLM_API_KEY`, `ANTHROPIC_API_KEY` or `OPENAI_API_KEY`; never in
the configuration file, the project or the log. The app sends the agent only the prompt, the attached files' paths or
contents, and what the commands reply.
