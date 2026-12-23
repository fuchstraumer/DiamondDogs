"""The mailbox store: messages, threads, rules, read state and the roster (README.md has the rules).

Standard library only, so that every agent host can run it without a pip install. mail.py (the command line) and
mail_mcp.py (the MCP server) both use this module, so that the rules hold the same way on every path.

The name is not "mailbox.py" on purpose: that is a standard library module, and a file of that name next to the
scripts would hide it.
"""

import datetime
import json
import os
import pathlib
import re as regex
import secrets
import socket
import subprocess
import time

CODE_DIR = pathlib.Path(__file__).resolve().parent
SCHEMA_PATH = CODE_DIR / "message.schema.json"
README_PATH = CODE_DIR / "README.md"
MAILBOX_ENV = "DD_MAILBOX_DIR"

MESSAGES_DIR_NAME = "messages"
STATE_DIR_NAME = ".state"
ROSTER_NAME = "roster.json"
LEGACY_GLOB = "*.jsonl"

BROADCAST = "all"
THREAD_CAP = 6
CONTEXT_FIELDS = ("commit", "branch", "dirty", "machine", "host", "model", "run", "command")

# an ack-only post is one of these phrases and nothing more than a few words
ACK_PHRASES = (
    "ack", "acknowledged", "ok", "okay", "thanks", "thank you", "will do", "got it", "noted", "sounds good",
    "understood", "agreed", "great", "perfect", "done", "roger", "confirmed", "+1", "lgtm", "nice",
)
ACK_MAX_WORDS = 6


class MailboxError(Exception):
    """A post or a lookup that the rules or the data refuse. The text says what to do instead."""


CROCKFORD = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"
ULID_PATTERN = regex.compile(r"^[0-9A-HJKMNP-TV-Z]{26}$")

_ULID_LAST = [0, 0]


def new_ulid(now_ms=None):
    """Returns a ULID: 48 bits of Unix milliseconds, then 80 random bits, in Crockford base32.

    ULIDs sort by time as strings, and two machines that post in the same millisecond still get different ids.
    Inside one process, ids in the same millisecond count up, so that they also keep their order.
    """
    stamp = int(time.time() * 1000) if now_ms is None else now_ms

    # the CLI and the MCP server are single-threaded, so this needs no lock
    if stamp <= _ULID_LAST[0]:
        stamp = _ULID_LAST[0]
        random_part = (_ULID_LAST[1] + 1) & ((1 << 80) - 1)
    else:
        random_part = secrets.randbits(80)

    _ULID_LAST[0] = stamp
    _ULID_LAST[1] = random_part

    value = (stamp << 80) | random_part
    chars = []

    for _ in range(26):
        chars.append(CROCKFORD[value & 31])
        value >>= 5

    return "".join(reversed(chars))


def parse_id(value):
    """Returns a message id from a tool or command-line value: an int for "103" or "#103", a ULID string as is."""
    if value is None:
        return None

    if isinstance(value, bool):
        raise MailboxError(f"{value!r} is not a message id")

    if isinstance(value, int):
        return value

    text = str(value).strip()

    if text.lower() in ("", "null", "none"):
        return None

    if text.startswith("#"):
        text = text[1:]

    if text.isdigit():
        return int(text)

    if ULID_PATTERN.match(text.upper()):
        return text.upper()

    raise MailboxError(f"{value!r} is not a message id: use a legacy number such as 103, or a 26-character ULID")


def format_id(message_id):
    return f"#{message_id}" if isinstance(message_id, int) else message_id


def load_schema():
    return json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))


def schema_errors(value, schema, path="message"):
    """Returns a list of errors for value against the subset of JSON Schema that message.schema.json uses.

    The subset is type, enum, pattern, minimum, minLength, maxLength, required, properties, additionalProperties and
    anyOf. Hosts with a full JSON Schema validator can use the same file.
    """
    errors = []

    if "anyOf" in schema:
        for option in schema["anyOf"]:
            if not schema_errors(value, option, path):
                return []

        return [f"{path} does not match any allowed form"]

    expected = schema.get("type")

    if expected is not None and not _type_matches(value, expected):
        return [f"{path} must be {expected}, not {type(value).__name__}"]

    if "enum" in schema and value not in schema["enum"]:
        errors.append(f"{path} must be one of {', '.join(schema['enum'])}")

    if isinstance(value, str):
        if "pattern" in schema and not regex.search(schema["pattern"], value):
            errors.append(f"{path} has the wrong form")

        if len(value) < schema.get("minLength", 0):
            errors.append(f"{path} is empty")

        if "maxLength" in schema and len(value) > schema["maxLength"]:
            errors.append(f"{path} is longer than {schema['maxLength']} characters")

    if isinstance(value, int) and not isinstance(value, bool) and value < schema.get("minimum", value):
        errors.append(f"{path} must be {schema['minimum']} or more")

    if isinstance(value, dict):
        for name in schema.get("required", ()):
            if name not in value:
                errors.append(f"{path}.{name} is missing")

        properties = schema.get("properties", {})

        for name, item in value.items():
            if name in properties:
                errors.extend(schema_errors(item, properties[name], f"{path}.{name}"))
            elif schema.get("additionalProperties", True) is False:
                errors.append(f"{path}.{name} is not a known field")

    return errors


def _type_matches(value, expected):
    if expected == "null":
        return value is None

    if expected == "boolean":
        return isinstance(value, bool)

    if expected == "integer":
        return isinstance(value, int) and not isinstance(value, bool)

    if expected == "string":
        return isinstance(value, str)

    if expected == "object":
        return isinstance(value, dict)

    return True


class Roster:
    """The roles in roster.json. A role owns files and areas. The model and host that fill a role can change."""

    def __init__(self, roles):
        self.roles = roles

    @classmethod
    def load(cls, path):
        if not path.exists():
            raise MailboxError(f"{path} is missing: the mailbox needs a roster of roles")

        data = json.loads(path.read_text(encoding="utf-8"))
        roles = data.get("roles")

        if not isinstance(roles, dict) or not roles:
            raise MailboxError(f"{path} must have a non-empty \"roles\" object")

        for name in roles:
            if not regex.match(r"^[a-z][a-z0-9-]{0,31}$", name) or name == BROADCAST:
                raise MailboxError(f"{path}: \"{name}\" is not a valid role id")

        return cls(roles)

    def names(self):
        return list(self.roles)

    def is_human(self, role):
        return bool(self.roles.get(role, {}).get("human", False))

    def humans(self):
        return [name for name in self.roles if self.is_human(name)]

    def check(self, role, field):
        if role not in self.roles:
            raise MailboxError(f"{field} \"{role}\" is not in the roster: use one of {', '.join(self.roles)}")


class Threads:
    """Groups messages into threads.

    A thread starts with a message whose re is null, or with a message that answers a close. Every other message
    joins the thread of the message that it answers.
    """

    def __init__(self, messages):
        self.by_id = {message["id"]: message for message in messages}
        self.root_of = {}
        self.members = {}

        for message in messages:
            root = self._find_root(message)
            self.members.setdefault(root, []).append(message)

    def _find_root(self, message):
        chain = []
        current = message

        while True:
            known = self.root_of.get(current["id"])

            if known is not None:
                root = known
                break

            chain.append(current["id"])
            target = self.by_id.get(current["re"]) if current["re"] is not None else None

            # a dangling re (only possible in hand-edited data) starts its own thread
            if target is None or target["kind"] == "close" or target["id"] in chain:
                root = current["id"]
                break

            current = target

        for message_id in chain:
            self.root_of[message_id] = root

        return root

    def root(self, message_id):
        return self.root_of[message_id]

    def thread(self, root):
        return self.members[root]

    def is_closed(self, root):
        return any(message["kind"] == "close" for message in self.members[root])

    def count_from(self, root, sender):
        return sum(1 for message in self.members[root] if message["from"] == sender)

    def roots(self):
        return list(self.members)

    def thread_for_reply(self, re_id):
        """Returns the root of the thread that a reply to re_id joins, or None when the reply starts a thread."""
        if re_id is None:
            return None

        target = self.by_id[re_id]

        if target["kind"] == "close":
            return None

        return self.root_of[re_id]


def default_mailbox_dir():
    configured = os.environ.get(MAILBOX_ENV)
    return pathlib.Path(configured).resolve() if configured else CODE_DIR


class Mailbox:
    """One mailbox folder: frozen legacy logs, one file per new message, the roster, and per-role read state."""

    def __init__(self, root=None):
        self.root = pathlib.Path(root).resolve() if root else default_mailbox_dir()
        self.messages_dir = self.root / MESSAGES_DIR_NAME
        self.state_dir = self.root / STATE_DIR_NAME
        self.schema = load_schema()
        self.roster = Roster.load(self.root / ROSTER_NAME)

    def load(self):
        """Returns every message: the legacy logs in id order, then the message files in ULID (time) order.

        Raises MailboxError when a message does not match the schema, so that bad data stops the reader early.
        """
        messages = []

        for path in sorted(self.root.glob(LEGACY_GLOB)):
            lines = path.read_text(encoding="utf-8").splitlines()

            for number, line in enumerate(lines, start=1):
                if not line.strip():
                    continue

                where = f"{path.name} line {number}"

                try:
                    message = json.loads(line)
                except json.JSONDecodeError as error:
                    raise MailboxError(f"{where} is not valid JSON: {error}") from None

                self._check_stored(message, where, legacy=True)
                messages.append(message)

        if self.messages_dir.is_dir():
            for path in sorted(self.messages_dir.glob("*.json")):
                where = f"{MESSAGES_DIR_NAME}/{path.name}"

                try:
                    message = json.loads(path.read_text(encoding="utf-8"))
                except json.JSONDecodeError as error:
                    raise MailboxError(f"{where} is not valid JSON: {error}") from None

                self._check_stored(message, where, legacy=False)

                if message["id"] != path.stem:
                    raise MailboxError(f"{where} has id {message['id']}: the file name must equal the id")

                messages.append(message)

        seen = set()

        for message in messages:
            if message["id"] in seen:
                raise MailboxError(f"message id {format_id(message['id'])} appears twice")

            seen.add(message["id"])

        return messages

    def _check_stored(self, message, where, legacy):
        errors = schema_errors(message, self.schema)

        if errors:
            raise MailboxError(f"{where}: " + "; ".join(errors))

        if legacy != isinstance(message["id"], int):
            kind = "an integer" if legacy else "a ULID"
            raise MailboxError(f"{where}: the id must be {kind}")

    def post(self, sender, to, kind, text, re=None, context=None, auto_context=True):
        """Checks a new message against the rules, writes it as one file, and returns it.

        The write goes to a temporary file first and then to its final name, so that a reader on another process
        never sees half a message.
        """
        text = (text or "").strip()
        re = parse_id(re)
        messages = self.load()
        threads = Threads(messages)

        full_context = dict(context or {})

        if auto_context:
            for name, value in detect_context(self.root).items():
                full_context.setdefault(name, value)

        message = {
            "id": new_ulid(),
            "time": datetime.datetime.now().astimezone().isoformat(timespec="seconds"),
            "from": sender,
            "to": to,
            "re": re,
            "kind": kind,
            "text": text,
        }

        if full_context:
            message["context"] = {name: full_context[name] for name in CONTEXT_FIELDS if name in full_context}
            unknown = sorted(set(full_context) - set(CONTEXT_FIELDS))

            if unknown:
                raise MailboxError(f"unknown context fields: {', '.join(unknown)}. Use {', '.join(CONTEXT_FIELDS)}")

        self.check_rules(message, threads)

        self.messages_dir.mkdir(parents=True, exist_ok=True)
        final = self.messages_dir / f"{message['id']}.json"
        temporary = self.messages_dir / f".{message['id']}.tmp"
        payload = json.dumps(message, ensure_ascii=False, indent=2) + "\n"

        with temporary.open("x", encoding="utf-8", newline="\n") as file:
            file.write(payload)

        os.replace(temporary, final)
        return message

    def check_rules(self, message, threads):
        """Raises MailboxError when a new message breaks a mailbox rule that code can check."""
        errors = schema_errors(message, self.schema)

        if errors:
            raise MailboxError("; ".join(errors))

        sender = message["from"]
        to = message["to"]
        kind = message["kind"]

        self.roster.check(sender, "from")

        if to != BROADCAST:
            self.roster.check(to, "to")

        if sender == to:
            raise MailboxError("from and to are the same role")

        if kind == "decision-request" and not self.roster.is_human(to):
            humans = ", ".join(self.roster.humans()) or "a human role"
            raise MailboxError(f"a decision-request goes to the author ({humans}), not to another agent (rule 1)")

        if kind == "close" and message["re"] is None:
            raise MailboxError("a close must answer a message in the thread that it closes (set re)")

        if kind != "close" and is_ack_only(message["text"]):
            raise MailboxError("this message is only an acknowledgement. Do not post it (rule 2)")

        re = message["re"]

        if re is None:
            return

        if re not in threads.by_id:
            raise MailboxError(f"re {format_id(re)} does not exist")

        root = threads.thread_for_reply(re)

        if root is None:
            return

        if threads.is_closed(root):
            closer = next(item for item in threads.thread(root) if item["kind"] == "close")
            raise MailboxError(
                f"thread {format_id(root)} is closed by {format_id(closer['id'])}. "
                f"Answer the close to start a new thread, or start a new thread with no re (rule 3)"
            )

        count = threads.count_from(root, sender)

        if count >= THREAD_CAP and kind != "close":
            raise MailboxError(
                f"{sender} has {count} messages in thread {format_id(root)} (cap {THREAD_CAP}). "
                f"Post the close now and report to the author (rule 3)"
            )

    def _state_path(self, role):
        return self.state_dir / f"{role}.json"

    def load_state(self, role):
        """Returns the read state of a role. With no state yet, every legacy message counts as read."""
        path = self._state_path(role)

        if not path.exists():
            return {"legacy_read": True, "seen": []}

        return json.loads(path.read_text(encoding="utf-8"))

    def save_state(self, role, state):
        self.state_dir.mkdir(parents=True, exist_ok=True)
        path = self._state_path(role)
        temporary = path.with_suffix(f".{os.getpid()}.tmp")
        temporary.write_text(json.dumps(state, indent=2) + "\n", encoding="utf-8", newline="\n")
        os.replace(temporary, path)

    def unread(self, role, mark=True):
        """Returns the messages to role (or to all) from other roles that role has not read yet.

        Read state is a set of ids, not a high-water mark. A message that git brings in from another machine can
        have an older ULID than one already read, and a set still shows it.
        """
        self.roster.check(role, "role")
        state = self.load_state(role)
        seen = set(state.get("seen", []))
        legacy_read = state.get("legacy_read", True)
        result = []

        for message in self.load():
            if message["from"] == role or message["to"] not in (role, BROADCAST):
                continue

            if isinstance(message["id"], int):
                if legacy_read or message["id"] in seen:
                    continue
            elif message["id"] in seen:
                continue

            result.append(message)

        if mark and result:
            seen.update(message["id"] for message in result)
            state["seen"] = sorted(seen, key=lambda item: (isinstance(item, str), item))
            self.save_state(role, state)

        return result

    def thread_of(self, message_id):
        message_id = parse_id(message_id)
        messages = self.load()
        threads = Threads(messages)

        if message_id not in threads.by_id:
            raise MailboxError(f"message {format_id(message_id)} does not exist")

        root = threads.root(message_id)
        return root, threads.thread(root), threads.is_closed(root)

    def thread_summaries(self, state="open"):
        """Returns one summary per thread, newest activity last. state is open, closed or all."""
        if state not in ("open", "closed", "all"):
            raise MailboxError("state must be open, closed or all")

        threads = Threads(self.load())
        summaries = []

        for root in threads.roots():
            members = threads.thread(root)
            closed = threads.is_closed(root)

            if (state == "open" and closed) or (state == "closed" and not closed):
                continue

            counts = {}

            for message in members:
                counts[message["from"]] = counts.get(message["from"], 0) + 1

            closer = next((message for message in members if message["kind"] == "close"), None)
            summaries.append({
                "root": root,
                "title": first_line(threads.by_id[root]["text"]),
                "messages": len(members),
                "by_role": counts,
                "at_cap": sorted(role for role, count in counts.items() if count >= THREAD_CAP),
                "closed": closed,
                "close": closer["text"] if closer else None,
                "last_id": members[-1]["id"],
                "last_time": members[-1]["time"],
            })

        return summaries

    def pending(self):
        """Returns decision-requests to a human that no human answered and no close ended."""
        threads = Threads(self.load())
        humans = set(self.roster.humans())
        answered = {
            message["re"]
            for message in threads.by_id.values()
            if message["from"] in humans and message["re"] is not None
        }
        result = []

        for message in threads.by_id.values():
            if message["kind"] != "decision-request" or message["to"] not in humans:
                continue

            if message["id"] in answered:
                continue

            if threads.is_closed(threads.root(message["id"])):
                continue

            result.append(message)

        return result


def is_ack_only(text):
    words = regex.sub(r"[^\w\s+'-]", " ", text.lower()).split()

    if not words or len(words) > ACK_MAX_WORDS:
        return False

    joined = " ".join(words)
    return any(joined == phrase or joined.startswith(phrase + " ") for phrase in ACK_PHRASES)


def first_line(text, width=100):
    line = text.strip().splitlines()[0] if text.strip() else ""
    return line if len(line) <= width else line[: width - 3] + "..."


def detect_context(folder):
    """Returns the machine name and, inside a git checkout, the commit, the branch and whether the tree is dirty."""
    context = {"machine": socket.gethostname()}

    def git(*args):
        result = subprocess.run(
            ["git", "-C", str(folder), *args],
            capture_output=True,
            text=True,
            timeout=10,
            check=False,
        )
        return result.stdout.strip() if result.returncode == 0 else None

    try:
        commit = git("rev-parse", "--short=12", "HEAD")

        if commit:
            context["commit"] = commit
            branch = git("rev-parse", "--abbrev-ref", "HEAD")

            if branch:
                context["branch"] = branch

            # the mailbox's own new files must not count as dirty work
            status = git("status", "--porcelain", "--untracked-files=no")
            context["dirty"] = bool(status)
    except (OSError, subprocess.SubprocessError):
        pass

    return context


def format_message(message):
    """Returns one message as text: a header line, the context line if any, then the text."""
    re = message.get("re")
    thread = f" re {format_id(re)}" if re is not None else ""
    lines = [
        f"{format_id(message['id'])} {message['time']} {message['from']} -> {message['to']} "
        f"[{message['kind']}]{thread}"
    ]
    context = message.get("context")

    if context:
        lines.append("context: " + ", ".join(f"{name}={context[name]}" for name in CONTEXT_FIELDS if name in context))

    lines.append(message["text"])
    return "\n".join(lines)


def rules_text():
    """Returns the "Rules" section of README.md, so that the MCP server and the README never disagree."""
    text = README_PATH.read_text(encoding="utf-8")
    match = regex.search(r"^## Rules\s*$(.*?)(?=^## |\Z)", text, flags=regex.MULTILINE | regex.DOTALL)
    return match.group(1).strip() if match else text
