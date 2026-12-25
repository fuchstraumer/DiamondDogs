"""An MCP server over stdio for the agent mailbox. Standard library only (README.md has the setup and the rules).

Each host starts its own copy with the role that the agent fills, for example `--role opus`. The server posts as that
role only, so one agent cannot post as another. The README's rules go to the client as the server instructions.

The transport is JSON-RPC 2.0, one message per line on stdin and stdout, as the MCP stdio transport says. Logs go to
stderr, because anything else on stdout breaks the stream.
"""

import argparse
import json
import sys
import traceback

import mailstore

SERVER_NAME = "diamonddogs-mailbox"
SERVER_VERSION = "2.0.0"

# newest first; we answer with the client's version when we know it, and with the newest one otherwise
PROTOCOL_VERSIONS = ("2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05")
STRUCTURED_SINCE = "2025-06-18"

PARSE_ERROR = -32700
INVALID_REQUEST = -32600
METHOD_NOT_FOUND = -32601
INVALID_PARAMS = -32602
INTERNAL_ERROR = -32603

# Ids are strings in every schema, even legacy numbers: some hosts (Gemini among them) refuse union types in tool
# schemas. parse_id turns "103" or "#103" back into the legacy integer.
ID_PROPERTY = {
    "type": "string",
    "description": "A message id: a legacy number such as \"103\", or a 26-character ULID.",
}

CONTEXT_PROPERTY = {
    "type": "object",
    "description": "Optional facts that let the reader repeat the work. The server adds machine, commit, branch and "
                   "dirty by itself; give them only to override.",
    "properties": {
        "commit":  {"type": "string"},
        "branch":  {"type": "string"},
        "code_state": {"type": "string", "enum": ["unstaged", "committed", "pushed", "merged"],
                       "description": "Where the work is."},
        "run":     {"type": "string", "description": "The run folder or run name."},
        "command": {"type": "string", "description": "The full command line that made the result."},
        "machine": {"type": "string"},
    },
    "additionalProperties": False,
}

READ_ONLY = {"readOnlyHint": True, "openWorldHint": False}
WRITES = {"readOnlyHint": False, "destructiveHint": False, "idempotentHint": False, "openWorldHint": False}


def tool_definitions(kinds):
    return [
        {
            "name": "post",
            "title": "Post a message",
            "description": "Post one message as your role. Use kind status for news that needs no reply: it does "
                           "not count against the cap. Use refs, not re, to point at earlier messages that this only "
                           "builds on. The server refuses a post that breaks a rule and says why: a missing re, a "
                           "closed thread, the cap of 6 per role per thread, an ack-only text, or a decision-request "
                           "that does not go to the author. Use close to end a thread.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "to": {"type": "string", "description": "A role id from the roster tool, or \"all\"."},
                    "kind": {"type": "string", "enum": [kind for kind in kinds if kind != "close"]},
                    "text": {"type": "string", "description": "Self-contained text in ASD-STE100: paths, runs, "
                                                              "numbers and the claim."},
                    "re": ID_PROPERTY | {"description": "The message that this answers. Leave it out to start a "
                                                        "new thread."},
                    "refs": {"type": "array", "items": ID_PROPERTY,
                             "description": "Earlier messages that this builds on, without joining their thread."},
                    "workstream": {"type": "string", "description": "The line of work, lowercase, for example "
                                                                    "climate, markers or erosion."},
                    "context": CONTEXT_PROPERTY,
                },
                "required": ["to", "kind", "text"],
                "additionalProperties": False,
            },
            "annotations": WRITES,
        },
        {
            "name": "close",
            "title": "Close a thread",
            "description": "Close the thread that contains re, with the result in two or three lines and what the "
                           "author must decide. A close is allowed at the cap.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "re": ID_PROPERTY | {"description": "Any message in the thread to close."},
                    "text": {"type": "string"},
                    "to": {"type": "string", "description": "Default: the author."},
                },
                "required": ["re", "text"],
                "additionalProperties": False,
            },
            "annotations": WRITES,
        },
        {
            "name": "read",
            "title": "Read unread messages",
            "description": "Return the messages to your role (or to all) that you have not read, and mark them "
                           "read. Call it at the start of a turn, before a review, and when the author says to. "
                           "Do not poll.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "peek": {"type": "boolean", "description": "true: do not mark them read."},
                    "workstream": {"type": "string", "description": "Only this line of work."},
                },
                "additionalProperties": False,
            },
            "annotations": WRITES | {"idempotentHint": True},
        },
        {
            "name": "thread",
            "title": "Show one thread",
            "description": "Return every message in the thread that contains id, with its state and the counts "
                           "per role.",
            "inputSchema": {
                "type": "object",
                "properties": {"id": ID_PROPERTY},
                "required": ["id"],
                "additionalProperties": False,
            },
            "annotations": READ_ONLY,
        },
        {
            "name": "threads",
            "title": "List threads",
            "description": "Return one summary per thread: root, title, counts per role, roles at the cap, state, "
                           "and the last message.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "state": {"type": "string", "enum": ["open", "closed", "all"]},
                    "workstream": {"type": "string"},
                },
                "additionalProperties": False,
            },
            "annotations": READ_ONLY,
        },
        {
            "name": "pending",
            "title": "Decision-requests that wait",
            "description": "Return the decision-requests to the author that have no answer from her and no close.",
            "inputSchema": {"type": "object", "properties": {}, "additionalProperties": False},
            "annotations": READ_ONLY,
        },
        {
            "name": "roster",
            "title": "Roles",
            "description": "Return the roles: what each owns, and the model and host that fill it now. Your role "
                           "is in the result.",
            "inputSchema": {"type": "object", "properties": {}, "additionalProperties": False},
            "annotations": READ_ONLY,
        },
        {
            "name": "rules",
            "title": "Mailbox rules",
            "description": "Return the mailbox rules. Read them once per session if the host did not show the "
                           "server instructions.",
            "inputSchema": {"type": "object", "properties": {}, "additionalProperties": False},
            "annotations": READ_ONLY,
        },
    ]


class RpcError(Exception):
    def __init__(self, code, message):
        super().__init__(message)
        self.code = code


class MailServer:
    """Answers MCP requests for one role on one mailbox."""

    def __init__(self, role, mailbox_dir=None):
        self.box = mailstore.Mailbox(mailbox_dir)
        self.box.roster.check(role, "--role")
        self.role = role
        self.kinds = self.box.schema["properties"]["kind"]["enum"]
        self.protocol = PROTOCOL_VERSIONS[0]
        self.tools = {
            "post": self.tool_post,
            "close": self.tool_close,
            "read": self.tool_read,
            "thread": self.tool_thread,
            "threads": self.tool_threads,
            "pending": self.tool_pending,
            "roster": self.tool_roster,
            "rules": self.tool_rules,
        }

    def handle(self, request):
        """Returns the response object for one JSON-RPC message, or None for a notification."""
        # we send no requests, so a response from the client has nothing to match
        if isinstance(request, dict) and "method" not in request and ("result" in request or "error" in request):
            return None

        if not isinstance(request, dict) or request.get("jsonrpc") != "2.0" or "method" not in request:
            return error_response(request.get("id") if isinstance(request, dict) else None,
                                  INVALID_REQUEST,
                                  "not a JSON-RPC 2.0 request")

        method = request["method"]
        params = request.get("params") or {}
        is_notification = "id" not in request

        try:
            result = self.dispatch(method, params)
        except RpcError as error:
            return None if is_notification else error_response(request["id"], error.code, str(error))
        except Exception as error:
            traceback.print_exc(file=sys.stderr)
            return None if is_notification else error_response(request["id"], INTERNAL_ERROR, str(error))

        if is_notification:
            return None

        return {"jsonrpc": "2.0", "id": request["id"], "result": result}

    def dispatch(self, method, params):
        if method == "initialize":
            return self.initialize(params)

        if method == "ping":
            return {}

        if method == "tools/list":
            return {"tools": tool_definitions(self.kinds)}

        if method == "tools/call":
            return self.call_tool(params)

        if method.startswith("notifications/"):
            return None

        raise RpcError(METHOD_NOT_FOUND, f"method {method} is not supported")

    def initialize(self, params):
        asked = params.get("protocolVersion")
        self.protocol = asked if asked in PROTOCOL_VERSIONS else PROTOCOL_VERSIONS[0]
        return {
            "protocolVersion": self.protocol,
            "capabilities": {"tools": {"listChanged": False}},
            "serverInfo": {"name": SERVER_NAME, "title": "DiamondDogs agent mailbox", "version": SERVER_VERSION},
            "instructions": self.instructions(),
        }

    def instructions(self):
        return (
            f"You are the \"{self.role}\" role in the DiamondDogs agent mailbox. The server posts as {self.role} only.\n"
            f"Tools: read (unread for you), post, close, thread, threads, pending, roster, rules.\n\n"
            f"Rules:\n{mailstore.rules_text()}"
        )

    def call_tool(self, params):
        name = params.get("name")
        arguments = params.get("arguments") or {}

        if name not in self.tools:
            raise RpcError(INVALID_PARAMS, f"unknown tool {name}")

        if not isinstance(arguments, dict):
            raise RpcError(INVALID_PARAMS, "arguments must be an object")

        schema = next(tool["inputSchema"] for tool in tool_definitions(self.kinds) if tool["name"] == name)
        unknown = sorted(set(arguments) - set(schema["properties"]))
        missing = [field for field in schema.get("required", ()) if field not in arguments]

        try:
            # an unknown "from" must fail loudly, not post quietly as this role
            if unknown:
                raise mailstore.MailboxError(f"unknown arguments: {', '.join(unknown)}")

            if missing:
                raise mailstore.MailboxError(f"missing arguments: {', '.join(missing)}")

            text, data = self.tools[name](arguments)
        except mailstore.MailboxError as error:
            # a refused post is a tool result, not a protocol error, so that the model reads the reason
            return {"content": [{"type": "text", "text": f"refused: {error}"}], "isError": True}

        result = {"content": [{"type": "text", "text": text}], "isError": False}

        if self.protocol >= STRUCTURED_SINCE:
            result["structuredContent"] = data

        return result

    def tool_post(self, arguments):
        if arguments.get("kind") == "close":
            raise mailstore.MailboxError("use the close tool to close a thread")

        message, warning = self.box.post(
            sender=self.role,
            to=arguments.get("to", ""),
            kind=arguments.get("kind", ""),
            text=arguments.get("text", ""),
            re=arguments.get("re"),
            context=arguments.get("context"),
            workstream=arguments.get("workstream") or None,
            refs=arguments.get("refs"),
        )
        return with_warning(f"posted {mailstore.format_id(message['id'])}", warning), \
            {"message": message, "warning": warning}

    def tool_close(self, arguments):
        humans = self.box.roster.humans()
        to = arguments.get("to") or (humans[0] if humans else "")
        message, warning = self.box.post(sender=self.role, to=to, kind="close", text=arguments.get("text", ""),
                                         re=arguments.get("re"))
        return with_warning(f"posted close {mailstore.format_id(message['id'])}", warning), \
            {"message": message, "warning": warning}

    def tool_read(self, arguments):
        messages, warning = self.box.unread(self.role,
                                            mark=not arguments.get("peek", False),
                                            workstream=arguments.get("workstream") or None)
        text = "\n\n".join(mailstore.format_message(message) for message in messages) or "no unread messages"
        return with_warning(text, warning), {"messages": messages, "warning": warning}

    def tool_thread(self, arguments):
        root, members, closed = self.box.thread_of(arguments.get("id"))
        counts = {}

        for message in members:
            counts[message["from"]] = counts.get(message["from"], 0) + 1

        state = "closed" if closed else "open"
        header = f"thread {mailstore.format_id(root)}, {state}, {len(members)} messages, " + \
                 ", ".join(f"{role} {count}/{mailstore.THREAD_CAP}" for role, count in counts.items())
        text = header + "\n\n" + "\n\n".join(mailstore.format_message(message) for message in members)
        return text, {"root": root, "closed": closed, "by_role": counts, "messages": members}

    def tool_threads(self, arguments):
        summaries = self.box.thread_summaries(arguments.get("state", "open"), arguments.get("workstream") or None)
        lines = []

        for summary in summaries:
            counts = ", ".join(f"{role} {count}" for role, count in summary["by_role"].items())
            cap = f", at cap: {', '.join(summary['at_cap'])}" if summary["at_cap"] else ""
            state = "closed" if summary["closed"] else "open"
            lines.append(f"{mailstore.format_id(summary['root'])} [{state}] {summary['messages']} messages "
                         f"({counts}{cap}), last {mailstore.format_id(summary['last_id'])}: {summary['title']}")

        return "\n".join(lines) or "no threads", {"threads": summaries}

    def tool_pending(self, arguments):
        messages = self.box.pending()

        if not messages:
            return "no decision-requests wait on the author", {"messages": []}

        return "\n\n".join(mailstore.format_message(message) for message in messages), {"messages": messages}

    def tool_roster(self, arguments):
        data = {"you": self.role, "roles": self.box.roster.roles}
        return json.dumps(data, indent=2, ensure_ascii=False), data

    def tool_rules(self, arguments):
        text = mailstore.rules_text()
        return text, {"rules": text}


def with_warning(text, warning):
    return f"{text}\nwarning: {warning}" if warning else text


def error_response(request_id, code, message):
    return {"jsonrpc": "2.0", "id": request_id, "error": {"code": code, "message": message}}


def serve(server, stdin, stdout):
    """Reads one JSON-RPC message per line until stdin closes, and writes one response per request."""
    for raw in stdin:
        line = raw.decode("utf-8").strip()

        if not line:
            continue

        try:
            incoming = json.loads(line)
        except json.JSONDecodeError as error:
            write(stdout, error_response(None, PARSE_ERROR, f"invalid JSON: {error}"))
            continue

        # 2025-03-26 allows batches; later versions removed them, and answering one costs nothing
        if isinstance(incoming, list):
            responses = [response for response in map(server.handle, incoming) if response is not None]

            if responses:
                write(stdout, responses)

            continue

        response = server.handle(incoming)

        if response is not None:
            write(stdout, response)


def write(stdout, payload):
    stdout.write((json.dumps(payload, ensure_ascii=False) + "\n").encode("utf-8"))
    stdout.flush()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--role", required=True, help="the roster role that this agent fills, for example opus")
    parser.add_argument("--mailbox", default=None, help=f"mailbox folder (default: ${mailstore.MAILBOX_ENV} or here)")
    args = parser.parse_args()

    try:
        server = MailServer(args.role, args.mailbox)
    except mailstore.MailboxError as error:
        sys.exit(f"mail_mcp: {error}")

    print(f"mail_mcp: role {args.role}, mailbox {server.box.root}", file=sys.stderr)

    # binary streams, so that Windows neither re-encodes as cp1252 nor writes \r\n into the JSON stream
    serve(server, sys.stdin.buffer, sys.stdout.buffer)


if __name__ == "__main__":
    main()
