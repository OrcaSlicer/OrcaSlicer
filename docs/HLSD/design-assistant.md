# Design Assistant — High Level Design

## Purpose and scope

The Assistant is a chat pane in the Design tab. A person asks in words ("make the pad 15 mm", "add a 6 mm hole through the
top face") and an AI agent changes the open design. It is a client of the app's own MCP server, like any agent that is set
up from outside (see [mcp-server.md](mcp-server.md)): it has no commands of its own, no socket of its own, and nothing it
does is out of the journal, the replay export or the Agent Activity pane.

Out of scope: the project does not store the chat; no agent is installed or signed in by the app; the pane does not
choose which commands the catalog has.

## Connection

The pane reaches the server in two ways, by the agent chosen in its Settings.

- **API agents** (Anthropic, an OpenAI-compatible server, Ollama): the app runs the tool loop itself, on a worker thread.
  `LlmMcpClient` (`CAD/LlmMcp.cpp`) POSTs JSON-RPC to `http://127.0.0.1:<port>/mcp` with the install's bearer token, which
  it reads from the running `McpEndpoint`: `initialize` (the client is named "Orca-CAD Assistant" in the activity log),
  `tools/list`, `tools/call`. The server's own instructions follow the Assistant's system text.
- **Agent CLIs** (Claude Code, opencode, agy, Codex): the app starts the CLI with a private configuration whose MCP server is
  this program run as `--mcp-stdio --datadir <the data folder>`. The bridge finds the endpoint and the token in the
  discovery file; no token is written to the configuration.

The endpoint must be on (Preferences, MCP). When it is not, the pane says so and does not start it.

## What the agent is given

The model is given three tools, `tool_list`, `tool_describe` and `tool_call`, with the schemas `tools/list` gives, and is
told to find a Design command with `tool_list {group: "Design"}`, read its manual with `tool_describe`, and run it with
`tool_call`. Nothing is named in the app that the catalog does not name: the system prompt (`CAD/LlmPrompt.hpp`) uses
command names only, and a unit test reads them out of the text and looks each up in the catalog.

One check stands between the model and the endpoint, in the API loop (`llm_call_refusal`): a `tool_call` may run a Design
command, or a command the catalog marks read-only (`window_screenshot`, `app_state`); any other command is refused with a
reason the model reads, and is never sent. The rule is read from the catalog entry (group, read-only), not from a list of
names. The CLI agents are held to the three tools by their allowlist and to Design and reads by the prompt only; the
endpoint serves them every command a stdio client may call.

## Edit, do not recreate

An agent asked to change one feature used to delete the part and draw it again. The guidance, in three places, says: to
change something, read it (`design_describe`, `feature_describe`) and edit that feature in place (`design_set_variable`
for a field a variable drives, `feature_edit`, `feature_set_expression`), and do not use `design_new` or `feature_delete`
and draw again unless the user asks for a different part.

- The Assistant's system prompt (`kLlmSystemPrompt`).
- The MCP server's instructions (`McpServerInfo.cpp`, "Changing a Design part"), so every client gets it.
- Each turn is counted (`LlmTurnStats`): reads, edits, deletes, creates, and creates after a delete in the same turn. The
  count is in the log ("Assistant turn: ...") and, when a turn drew a part again, in the pane's end-of-turn line.

The count is telemetry, not a refusal.

## Undo

A turn's changes are one undo step: the pane notes the document's undo depth before the turn and, when the turn ends, drops
the steps in between except the first (`CadDocument::drop_undo_to`). "Undo this turn" takes that step back. A call is still
one undo step in the history while the turn runs.

## Keys and privacy

An API key is kept in the system keyring, or read from `ORCA_LLM_API_KEY`, `ANTHROPIC_API_KEY` or `OPENAI_API_KEY`; never in
the configuration file, the project or the log. The app sends the agent only the prompt, the attached files' paths or
contents, and what the commands reply.
