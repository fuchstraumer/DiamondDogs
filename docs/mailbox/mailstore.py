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
ROSTER_TEMPLATE = CODE_DIR / "roster.json"
MAILBOX_ENV = "DD_MAILBOX_DIR"
MACHINE_ENV = "DD_MAILBOX_MACHINE"

ROSTER_NAME = "roster.json"
CONFIG_NAME = "mailbox.json"
LEGACY_DIR_NAME = "legacy"
LOG_DIR_NAME = "log"
STATE_DIR_NAME = ".state"

BROADCAST = "all"
THREAD_CAP = 6
CONTEXT_FIELDS = ("commit", "branch", "dirty", "code_state", "machine", "host", "model", "run", "command")
GIT_TIMEOUT_S = 60
PUSH_ATTEMPTS = 3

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

    The subset is type, enum, pattern, minimum, minLength, maxLength, required, properties, additionalProperties,
    items, maxItems and anyOf. Hosts with a full JSON Schema validator can use the same file.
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

    if isinstance(value, list):
        if "maxItems" in schema and len(value) > schema["maxItems"]:
            errors.append(f"{path} has more than {schema['maxItems']} items")

        for index, item in enumerate(value):
            errors.extend(schema_errors(item, schema.get("items", {}), f"{path}[{index}]"))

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

    if expected == "array":
        return isinstance(value, list)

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
    joins the thread of the message that it answers. Status posts join threads too, but do not count against the cap.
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

    def is_conversation(self, root):
        """Returns True when the thread holds more than status posts. A lone status post is a bulletin."""
        return any(message["kind"] != "status" for message in self.members[root])

    def is_closed(self, root):
        return any(message["kind"] == "close" for message in self.members[root])

    def count_from(self, root, sender):
        return sum(1 for message in self.members[root] if message["from"] == sender and message["kind"] != "status")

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


def log_file_name(role, machine, when):
    """Returns the log file of one role on one machine for one month, relative to the mailbox folder.

    Each file has exactly one writer, so two machines never append to the same file, and a git rebase of their
    commits never conflicts.
    """
    machine_slug = regex.sub(r"[^a-z0-9-]+", "-", machine.lower()).strip("-") or "machine"
    return pathlib.Path(LOG_DIR_NAME) / role / f"{machine_slug}-{when:%Y-%m}.jsonl"


class Mailbox:
    """One mailbox folder, normally its own git repository.

    It holds the roster, the frozen version 1 log in legacy/, one append-only log per role, machine and month in log/,
    and per-role read state in .state/ (not tracked). With "git_sync" set in mailbox.json, every read pulls first and
    every post commits its line as the posting role and pushes.
    """

    def __init__(self, root=None):
        self.root = pathlib.Path(root).resolve() if root else default_mailbox_dir()
        self.state_dir = self.root / STATE_DIR_NAME
        self.schema = load_schema()
        self.roster = Roster.load(self.root / ROSTER_NAME)
        config_path = self.root / CONFIG_NAME
        self.config = json.loads(config_path.read_text(encoding="utf-8")) if config_path.exists() else {}
        self.git_sync = bool(self.config.get("git_sync", False))

    def is_bundled(self):
        """Returns True for the read-only copy in the DiamondDogs checkout, which has no mail repository behind it."""
        return self.root == CODE_DIR

    def load(self):
        """Returns every message: the legacy logs in id order, then every log line in ULID (time) order.

        Raises MailboxError when a message does not match the schema, so that bad data stops the reader early.
        """
        legacy = []
        current = []
        legacy_files = sorted(self.root.glob("*.jsonl")) + sorted((self.root / LEGACY_DIR_NAME).glob("*.jsonl"))
        log_files = sorted((self.root / LOG_DIR_NAME).glob("*/*.jsonl"))

        for path, is_legacy in [(path, True) for path in legacy_files] + [(path, False) for path in log_files]:
            lines = path.read_text(encoding="utf-8").splitlines()
            where_file = path.relative_to(self.root).as_posix()

            for number, line in enumerate(lines, start=1):
                if not line.strip():
                    continue

                where = f"{where_file} line {number}"

                try:
                    message = json.loads(line)
                except json.JSONDecodeError as error:
                    raise MailboxError(f"{where} is not valid JSON: {error}") from None

                self._check_stored(message, where, legacy=is_legacy)

                if not is_legacy and message["from"] != path.parent.name:
                    raise MailboxError(f"{where}: a message from {message['from']} is in the log of {path.parent.name}")

                (legacy if is_legacy else current).append(message)

        legacy.sort(key=lambda message: message["id"])
        current.sort(key=lambda message: message["id"])
        messages = legacy + current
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

    def pull(self):
        """Pulls the mail repository when git_sync is on. Returns a warning string, or None when all went well.

        A failed pull (no network, host asleep) is not fatal: the caller goes on with the local copy and shows the
        warning. A rebase cannot conflict, because each log file has one writer.
        """
        if not self.git_sync:
            return None

        result = run_git(self.root, "pull", "--rebase", "--quiet")

        if result.returncode != 0:
            return f"could not pull the mail repository, so this is the local copy: {result.stderr.strip()}"

        # commits that an earlier push could not send go out now
        ahead = run_git(self.root, "rev-list", "--count", "@{upstream}..HEAD")

        if ahead.returncode == 0 and ahead.stdout.strip() not in ("", "0"):
            push = run_git(self.root, "push", "--quiet")

            if push.returncode != 0:
                return f"could not push earlier posts: {push.stderr.strip()}"

        return None

    def post(self, sender, to, kind, text, re=None, context=None, auto_context=True, workstream=None, refs=None):
        """Checks a new message against the rules, appends it to the sender's log, and returns (message, warning).

        With git_sync on, the post pulls first, then commits only its own log file as the sender and pushes. A failed
        push leaves the commit in place, and the next read or post sends it.
        """
        if self.is_bundled():
            raise MailboxError(
                f"this is the frozen copy in DiamondDogs. Set {MAILBOX_ENV} (or --mailbox) to your mail repository. "
                f"README.md, \"Set up the mail repository\", has the steps"
            )

        warnings = [self.pull()]
        text = (text or "").strip()
        re = parse_id(re)
        messages = self.load()
        threads = Threads(messages)

        full_context = dict(context or {})

        if auto_context:
            for name, value in detect_context().items():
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

        if workstream:
            message["workstream"] = workstream

        if refs:
            message["refs"] = [parse_id(item) for item in refs]

        if full_context:
            unknown = sorted(set(full_context) - set(CONTEXT_FIELDS))

            if unknown:
                raise MailboxError(f"unknown context fields: {', '.join(unknown)}. Use {', '.join(CONTEXT_FIELDS)}")

            message["context"] = {name: full_context[name] for name in CONTEXT_FIELDS if name in full_context}

        self.check_rules(message, threads)

        relative = log_file_name(sender, machine_name(), datetime.datetime.now())
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)

        # one write of one line: this file has one writer, so nothing else interleaves with it
        with path.open("a", encoding="utf-8", newline="\n") as file:
            file.write(json.dumps(message, ensure_ascii=False) + "\n")

        if self.git_sync:
            warnings.append(self._commit_and_push(relative, message))

        warning = "; ".join(item for item in warnings if item) or None
        return message, warning

    def _commit_and_push(self, relative, message):
        role = message["from"]
        summary = f"{role}: {message['kind']} {format_id(message['id'])}"
        commit = run_git(
            self.root,
            "-c", f"user.name={role}",
            "-c", f"user.email={role}@mailbox.local",
            "commit", "--quiet", "--only", "-m", summary, "--", relative.as_posix(),
        )

        if commit.returncode != 0:
            # the first line of a new file is untracked, and --only needs the path known to git
            run_git(self.root, "add", "--", relative.as_posix())
            commit = run_git(
                self.root,
                "-c", f"user.name={role}",
                "-c", f"user.email={role}@mailbox.local",
                "commit", "--quiet", "-m", summary, "--", relative.as_posix(),
            )

        if commit.returncode != 0:
            return f"posted locally, but the commit failed: {commit.stderr.strip() or commit.stdout.strip()}"

        last_error = ""

        for _ in range(PUSH_ATTEMPTS):
            push = run_git(self.root, "push", "--quiet")

            if push.returncode == 0:
                return None

            last_error = push.stderr.strip()

            # another machine pushed first; our files are disjoint from its files, so the rebase is clean
            if run_git(self.root, "pull", "--rebase", "--quiet").returncode != 0:
                break

        return f"posted and committed, but the push failed (the next read or post retries): {last_error}"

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

        for ref in message.get("refs", ()):
            if ref not in threads.by_id:
                raise MailboxError(f"refs {format_id(ref)} does not exist")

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

        if count >= THREAD_CAP and kind not in ("close", "status"):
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

    def unread(self, role, mark=True, workstream=None):
        """Returns (messages, warning): the messages to role (or to all) from other roles that role has not read.

        Read state is a set of ids, not a high-water mark. A message that git brings in from another machine can
        have an older ULID than one already read, and a set still shows it.
        """
        self.roster.check(role, "role")
        warning = self.pull()
        state = self.load_state(role)
        seen = set(state.get("seen", []))
        legacy_read = state.get("legacy_read", True)
        result = []

        for message in self.load():
            if message["from"] == role or message["to"] not in (role, BROADCAST):
                continue

            if workstream and message.get("workstream") != workstream:
                continue

            if message["id"] in seen or (isinstance(message["id"], int) and legacy_read):
                continue

            result.append(message)

        if mark and result:
            seen.update(message["id"] for message in result)
            state["seen"] = sorted(seen, key=lambda item: (isinstance(item, str), item))
            self.save_state(role, state)

        return result, warning

    def thread_of(self, message_id):
        message_id = parse_id(message_id)
        messages = self.load()
        threads = Threads(messages)

        if message_id not in threads.by_id:
            raise MailboxError(f"message {format_id(message_id)} does not exist")

        root = threads.root(message_id)
        return root, threads.thread(root), threads.is_closed(root)

    def thread_summaries(self, state="open", workstream=None):
        """Returns one summary per conversation thread, newest activity last. state is open, closed or all.

        A thread that holds only status posts is a bulletin, not a conversation, so it is not listed.
        """
        if state not in ("open", "closed", "all"):
            raise MailboxError("state must be open, closed or all")

        threads = Threads(self.load())
        summaries = []

        for root in threads.roots():
            members = threads.thread(root)
            closed = threads.is_closed(root)

            if not threads.is_conversation(root):
                continue

            if (state == "open" and closed) or (state == "closed" and not closed):
                continue

            streams = sorted({message["workstream"] for message in members if message.get("workstream")})

            if workstream and workstream not in streams:
                continue

            counts = {}

            for message in members:
                if message["kind"] != "status":
                    counts[message["from"]] = counts.get(message["from"], 0) + 1

            closer = next((message for message in members if message["kind"] == "close"), None)
            summaries.append({
                "root": root,
                "title": first_line(threads.by_id[root]["text"]),
                "workstreams": streams,
                "messages": len(members),
                "by_role": counts,
                "at_cap": sorted(role for role, count in counts.items() if count >= THREAD_CAP),
                "closed": closed,
                "close": closer["text"] if closer else None,
                "last_id": members[-1]["id"],
                "last_time": members[-1]["time"],
            })

        summaries.sort(key=lambda summary: summary["last_time"])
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


def init_mailbox(folder, legacy_source=None, git_sync=True):
    """Seeds a mail repository in folder: the roster, mailbox.json, .gitignore and the frozen legacy log.

    Returns the list of files written. Refuses a folder that already has a roster, so that a second run never
    overwrites the live roster.
    """
    folder = pathlib.Path(folder).resolve()
    folder.mkdir(parents=True, exist_ok=True)

    if (folder / ROSTER_NAME).exists():
        raise MailboxError(f"{folder} already has a {ROSTER_NAME}: it is a mailbox already")

    written = []

    def write(relative, text):
        path = folder / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8", newline="\n")
        written.append(relative)

    write(ROSTER_NAME, ROSTER_TEMPLATE.read_text(encoding="utf-8"))
    write(CONFIG_NAME, json.dumps({"git_sync": git_sync}, indent=4) + "\n")
    write(".gitignore", "# per-role read state stays on each machine\n.state/\n")

    source = pathlib.Path(legacy_source) if legacy_source else CODE_DIR / "planetgen.jsonl"

    if source.exists():
        write(f"{LEGACY_DIR_NAME}/{source.name}", source.read_text(encoding="utf-8"))

    return written


def is_ack_only(text):
    words = regex.sub(r"[^\w\s+'-]", " ", text.lower()).split()

    if not words or len(words) > ACK_MAX_WORDS:
        return False

    joined = " ".join(words)
    return any(joined == phrase or joined.startswith(phrase + " ") for phrase in ACK_PHRASES)


def first_line(text, width=100):
    line = text.strip().splitlines()[0] if text.strip() else ""
    return line if len(line) <= width else line[: width - 3] + "..."


def machine_name():
    return os.environ.get(MACHINE_ENV) or socket.gethostname()


def run_git(folder, *args):
    """Runs git in folder and returns the completed process. Never raises for a non-zero exit."""
    return subprocess.run(
        ["git", "-C", str(folder), *args],
        capture_output=True,
        text=True,
        encoding="utf-8",
        timeout=GIT_TIMEOUT_S,
        check=False,
    )


def detect_context():
    """Returns the machine name and the commit, branch and dirty state of the code checkout that the agent works in.

    The code checkout is the current folder when it is a git checkout, else the DiamondDogs checkout that holds this
    file. It is never the mail repository.
    """
    context = {"machine": machine_name()}

    for folder in (pathlib.Path.cwd(), CODE_DIR):
        try:
            commit = run_git(folder, "rev-parse", "--short=12", "HEAD")
        except (OSError, subprocess.SubprocessError):
            return context

        if commit.returncode != 0:
            continue

        context["commit"] = commit.stdout.strip()
        branch = run_git(folder, "rev-parse", "--abbrev-ref", "HEAD")

        if branch.returncode == 0:
            context["branch"] = branch.stdout.strip()

        status = run_git(folder, "status", "--porcelain", "--untracked-files=no")
        context["dirty"] = bool(status.stdout.strip())
        break

    return context


def format_message(message):
    """Returns one message as text: a header line, the context line if any, then the text."""
    re = message.get("re")
    thread = f" re {format_id(re)}" if re is not None else ""
    workstream = f" ({message['workstream']})" if message.get("workstream") else ""
    lines = [
        f"{format_id(message['id'])} {message['time']} {message['from']} -> {message['to']} "
        f"[{message['kind']}]{workstream}{thread}"
    ]

    if message.get("refs"):
        lines.append("refs: " + ", ".join(format_id(item) for item in message["refs"]))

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
