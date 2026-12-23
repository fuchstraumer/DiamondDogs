"""Tests for the mailbox store, the command line and the MCP server. Run: python docs/mailbox/test_mailbox.py"""

import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

import mailstore

HERE = pathlib.Path(__file__).resolve().parent
PYTHON = sys.executable


def legacy_line(message_id, sender, to, kind, re=None, text="text"):
    return json.dumps({
        "id": message_id,
        "time": "2026-12-12T21:40:00-08:00",
        "from": sender,
        "to": to,
        "re": re,
        "kind": kind,
        "text": text,
    })


class MailboxTestCase(unittest.TestCase):
    """Each test gets its own mailbox folder with the real roster and a small legacy log."""

    def setUp(self):
        self.folder = pathlib.Path(tempfile.mkdtemp(prefix="mailbox-test-"))
        shutil.copy(HERE / "roster.json", self.folder / "roster.json")
        lines = [
            legacy_line(1, "opus", "neon", "finding"),
            legacy_line(2, "neon", "opus", "answer", re=1),
            legacy_line(3, "opus", "author", "close", re=2),
            legacy_line(4, "neon", "opus", "finding"),
        ]
        (self.folder / "planetgen.jsonl").write_text("\n".join(lines) + "\n", encoding="utf-8")
        self.box = mailstore.Mailbox(self.folder)

    def tearDown(self):
        shutil.rmtree(self.folder, ignore_errors=True)

    def post(self, sender, to, kind, text="a finding with numbers: 946 m", re=None):
        return self.box.post(sender, to, kind, text, re=re, auto_context=False)

    def assertRefused(self, fragment, *args, **kwargs):
        with self.assertRaises(mailstore.MailboxError) as caught:
            self.post(*args, **kwargs)

        self.assertIn(fragment, str(caught.exception))


class UlidTests(unittest.TestCase):
    def test_form_and_order(self):
        ids = [mailstore.new_ulid() for _ in range(500)]
        self.assertTrue(all(mailstore.ULID_PATTERN.match(item) for item in ids))
        self.assertEqual(ids, sorted(ids))
        self.assertEqual(len(set(ids)), len(ids))

    def test_same_millisecond_counts_up(self):
        first = mailstore.new_ulid(now_ms=2_000_000_000_000)
        second = mailstore.new_ulid(now_ms=2_000_000_000_000)
        self.assertLess(first, second)
        self.assertEqual(first[:10], second[:10])

    def test_parse_id(self):
        self.assertEqual(mailstore.parse_id("103"), 103)
        self.assertEqual(mailstore.parse_id("#103"), 103)
        self.assertEqual(mailstore.parse_id(103), 103)
        self.assertIsNone(mailstore.parse_id(""))
        self.assertIsNone(mailstore.parse_id(None))
        ulid = mailstore.new_ulid()
        self.assertEqual(mailstore.parse_id(ulid.lower()), ulid)

        with self.assertRaises(mailstore.MailboxError):
            mailstore.parse_id("hello")


class SchemaTests(unittest.TestCase):
    def test_real_mailbox_is_valid(self):
        messages = mailstore.Mailbox(HERE).load()
        self.assertGreater(len(messages), 0)

    def test_schema_refuses_bad_messages(self):
        schema = mailstore.load_schema()
        good = json.loads(legacy_line(1, "opus", "neon", "finding"))
        self.assertEqual(mailstore.schema_errors(good, schema), [])

        for change in ({"kind": "chat"}, {"text": ""}, {"re": "abc"}, {"time": "yesterday"}, {"extra": 1}):
            bad = good | change
            self.assertNotEqual(mailstore.schema_errors(bad, schema), [], change)

        missing = dict(good)
        del missing["kind"]
        self.assertNotEqual(mailstore.schema_errors(missing, schema), [])


class RuleTests(MailboxTestCase):
    def test_post_writes_one_file_named_by_id(self):
        message = self.post("opus", "neon", "finding")
        path = self.folder / "messages" / f"{message['id']}.json"
        self.assertTrue(path.exists())
        self.assertEqual(json.loads(path.read_text(encoding="utf-8")), message)
        self.assertEqual(len(self.box.load()), 5)

    def test_re_must_exist(self):
        self.assertRefused("does not exist", "opus", "neon", "answer", re=99)

    def test_roles_come_from_the_roster(self):
        self.assertRefused("not in the roster", "gpt", "neon", "finding")
        self.assertRefused("not in the roster", "opus", "gpt", "finding")
        self.assertRefused("same role", "opus", "opus", "finding")
        self.post("opus", mailstore.BROADCAST, "finding")

    def test_closed_thread_refuses_a_reply(self):
        self.assertRefused("is closed", "neon", "opus", "answer", re=2)

    def test_answer_to_a_close_starts_a_new_thread(self):
        message = self.post("neon", "opus", "question", re=3)
        root, members, closed = self.box.thread_of(message["id"])
        self.assertEqual(root, message["id"])
        self.assertFalse(closed)

    def test_cap_then_close(self):
        root = self.post("opus", "neon", "finding")
        last = root

        for _ in range(mailstore.THREAD_CAP - 1):
            last = self.post("opus", "neon", "finding", re=last["id"])

        self.assertRefused("cap 6", "opus", "neon", "finding", re=last["id"])

        # the other role still has room, and the capped role may still close
        self.post("neon", "opus", "answer", re=last["id"])
        closer = self.post("opus", "author", "close", text="Result: fixed. Nothing to decide.", re=last["id"])
        self.assertTrue(self.box.thread_of(closer["id"])[2])
        self.assertRefused("is closed", "neon", "opus", "answer", re=last["id"])

    def test_ack_only_is_refused(self):
        for text in ("Thanks!", "Will do.", "ok, got it", "Sounds good, thank you"):
            self.assertRefused("acknowledgement", "neon", "opus", "answer", text=text, re=4)

        self.post("neon", "opus", "answer", text="Done: T10 passes, rivers at 946 m.", re=4)

    def test_decision_request_goes_to_the_author(self):
        self.assertRefused("goes to the author", "opus", "neon", "decision-request")
        self.post("opus", "author", "decision-request")
        self.assertEqual(len(self.box.pending()), 1)

    def test_pending_clears_on_an_author_answer(self):
        request = self.post("opus", "author", "decision-request")
        self.post("author", "opus", "answer", text="Use scheme 1 first.", re=request["id"])
        self.assertEqual(self.box.pending(), [])

    def test_close_needs_re(self):
        self.assertRefused("must answer", "opus", "author", "close")

    def test_context_fields(self):
        message = self.box.post("opus", "neon", "finding", "run o7 is done",
                                context={"run": "runs/o7", "command": "PlanetGen --order=7"}, auto_context=False)
        self.assertEqual(message["context"], {"run": "runs/o7", "command": "PlanetGen --order=7"})

        with self.assertRaises(mailstore.MailboxError):
            self.box.post("opus", "neon", "finding", "x y z", context={"secret": "1"}, auto_context=False)

    def test_auto_context_adds_the_machine(self):
        message = self.box.post("opus", "neon", "finding", "run o7 is done")
        self.assertIn("machine", message["context"])

    def test_threads_summary(self):
        summaries = self.box.thread_summaries("all")
        self.assertEqual([summary["root"] for summary in summaries], [1, 4])
        self.assertTrue(summaries[0]["closed"])
        self.assertEqual(len(self.box.thread_summaries("open")), 1)


class ReadStateTests(MailboxTestCase):
    def test_legacy_counts_as_read_then_new_mail_shows_once(self):
        self.assertEqual(self.box.unread("opus"), [])
        message = self.post("neon", "opus", "finding")
        self.assertEqual([item["id"] for item in self.box.unread("opus")], [message["id"]])
        self.assertEqual(self.box.unread("opus"), [])

    def test_peek_does_not_mark(self):
        self.post("neon", "opus", "finding")
        self.assertEqual(len(self.box.unread("opus", mark=False)), 1)
        self.assertEqual(len(self.box.unread("opus")), 1)

    def test_own_and_other_mail_is_skipped(self):
        self.post("opus", "neon", "finding")
        self.post("neon", "author", "decision-request")
        self.assertEqual(self.box.unread("opus"), [])

    def test_broadcast_reaches_every_role(self):
        self.post("author", mailstore.BROADCAST, "finding")
        self.assertEqual(len(self.box.unread("opus")), 1)
        self.assertEqual(len(self.box.unread("neon")), 1)

    def test_older_id_from_another_machine_still_shows(self):
        self.post("neon", "opus", "finding")
        self.box.unread("opus")

        # git brings in a message that another machine posted earlier
        older = mailstore.new_ulid(now_ms=1_700_000_000_000)
        message = json.loads(legacy_line(1, "neon", "opus", "finding", text="from BARKBOX"))
        message["id"] = older
        (self.folder / "messages" / f"{older}.json").write_text(json.dumps(message), encoding="utf-8")

        self.assertEqual([item["id"] for item in self.box.unread("opus")], [older])


class ConcurrencyTests(MailboxTestCase):
    def test_two_processes_post_at_once(self):
        script = (
            "import sys, mailstore\n"
            "box = mailstore.Mailbox(sys.argv[1])\n"
            "for index in range(25):\n"
            "    box.post(sys.argv[2], sys.argv[3], 'finding', f'finding {index} from ' + sys.argv[2],"
            " auto_context=False)\n"
        )
        environment = os.environ | {"PYTHONPATH": str(HERE)}
        workers = [
            subprocess.Popen([PYTHON, "-c", script, str(self.folder), sender, to], env=environment)
            for sender, to in (("opus", "neon"), ("neon", "opus"))
        ]

        for worker in workers:
            self.assertEqual(worker.wait(timeout=60), 0)

        files = list((self.folder / "messages").glob("*.json"))
        self.assertEqual(len(files), 50)
        self.assertEqual(len(self.box.load()), 54)
        self.assertEqual(list((self.folder / "messages").glob(".*.tmp")), [])


class CommandLineTests(MailboxTestCase):
    def run_cli(self, *args):
        result = subprocess.run([PYTHON, str(HERE / "mail.py"), "--mailbox", str(self.folder), *args],
                                capture_output=True, text=True, encoding="utf-8", timeout=60)
        return result.returncode, result.stdout, result.stderr

    def test_old_commands_still_work(self):
        code, out, _ = self.run_cli("post", "--from", "opus", "--to", "neon", "--kind", "finding",
                                    "--text", "run o7 is done", "--run", "runs/o7", "--command", "PlanetGen --o=7")
        self.assertEqual(code, 0)
        self.assertIn("posted", out)
        code, out, _ = self.run_cli("read", "--for", "neon", "--since", "4")
        self.assertEqual(code, 0)
        self.assertIn("run o7 is done", out)
        self.assertIn("command=PlanetGen --o=7", out)
        code, out, _ = self.run_cli("tail", "--count", "2")
        self.assertIn("run o7 is done", out)

    def test_refusal_exits_non_zero(self):
        code, _, err = self.run_cli("post", "--from", "neon", "--to", "opus", "--kind", "answer",
                                    "--re", "2", "--text", "late answer with facts")
        self.assertNotEqual(code, 0)
        self.assertIn("is closed", err)

    def test_unread_threads_pending_check(self):
        self.run_cli("post", "--from", "neon", "--to", "author", "--kind", "decision-request", "--text", "pick")
        self.assertIn("pick", self.run_cli("pending")[1])
        self.assertIn("[open]", self.run_cli("threads")[1])
        self.assertIn("5 messages, all valid", self.run_cli("check")[1])
        self.assertEqual(self.run_cli("unread", "--for", "author")[1].count("pick"), 1)
        self.assertEqual(self.run_cli("unread", "--for", "author")[1], "")


class McpServerTests(MailboxTestCase):
    """Starts mail_mcp.py as a real subprocess and speaks newline-delimited JSON-RPC to it over stdio."""

    def start(self, role):
        process = subprocess.Popen([PYTHON, str(HERE / "mail_mcp.py"), "--role", role, "--mailbox", str(self.folder)],
                                   stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.addCleanup(self.stop, process)
        return process

    def stop(self, process):
        if process.poll() is None:
            process.stdin.close()
            process.wait(timeout=10)

        process.stdout.close()
        process.stderr.close()

    def send(self, process, payload, expect_reply=True):
        process.stdin.write((json.dumps(payload) + "\n").encode("utf-8"))
        process.stdin.flush()

        if not expect_reply:
            return None

        line = process.stdout.readline()
        self.assertTrue(line.endswith(b"\n") and not line.endswith(b"\r\n"), line)
        return json.loads(line.decode("utf-8"))

    def handshake(self, process, version="2025-06-18"):
        reply = self.send(process, {"jsonrpc": "2.0", "id": 0, "method": "initialize", "params": {
            "protocolVersion": version, "capabilities": {}, "clientInfo": {"name": "test", "version": "1"}}})
        self.send(process, {"jsonrpc": "2.0", "method": "notifications/initialized"}, expect_reply=False)
        return reply["result"]

    def call(self, process, name, arguments=None, request_id=1):
        reply = self.send(process, {"jsonrpc": "2.0", "id": request_id, "method": "tools/call",
                                    "params": {"name": name, "arguments": arguments or {}}})
        self.assertEqual(reply["id"], request_id)
        return reply["result"]

    def test_handshake_and_tools(self):
        server = self.start("opus")
        result = self.handshake(server)
        self.assertEqual(result["protocolVersion"], "2025-06-18")
        self.assertIn("The author is the authority", result["instructions"])
        self.assertIn("\"opus\" role", result["instructions"])

        tools = self.send(server, {"jsonrpc": "2.0", "id": 1, "method": "tools/list"})["result"]["tools"]
        names = {tool["name"] for tool in tools}
        self.assertEqual(names, {"post", "close", "read", "thread", "threads", "pending", "roster", "rules"})

        for tool in tools:
            self.assertEqual(tool["inputSchema"]["type"], "object")
            # no union types: some hosts refuse them
            self.assertNotIn("anyOf", json.dumps(tool["inputSchema"]))
            self.assertNotIn("\"type\": [", json.dumps(tool["inputSchema"]))

        self.assertEqual(self.send(server, {"jsonrpc": "2.0", "id": 2, "method": "ping"})["result"], {})
        unknown = self.send(server, {"jsonrpc": "2.0", "id": 3, "method": "resources/list"})
        self.assertEqual(unknown["error"]["code"], -32601)

    def test_unknown_version_gets_the_newest(self):
        server = self.start("opus")
        self.assertEqual(self.handshake(server, "1999-01-01")["protocolVersion"], "2025-11-25")

    def test_old_version_gets_no_structured_content(self):
        server = self.start("opus")
        self.handshake(server, "2024-11-05")
        self.assertNotIn("structuredContent", self.call(server, "threads"))

    def test_two_agents_talk_through_the_store(self):
        opus = self.start("opus")
        neon = self.start("neon")
        self.handshake(opus)
        self.handshake(neon)

        posted = self.call(opus, "post", {"to": "neon", "kind": "finding", "text": "L0 bands come from the fold "
                                          "field.", "context": {"run": "runs/o7"}})
        self.assertFalse(posted["isError"], posted)
        message = posted["structuredContent"]["message"]
        self.assertEqual(message["from"], "opus")
        self.assertEqual(message["context"]["run"], "runs/o7")

        read = self.call(neon, "read")
        self.assertIn("fold field", read["content"][0]["text"])
        self.assertEqual(self.call(neon, "read")["content"][0]["text"], "no unread messages")

        answer = self.call(neon, "post", {"to": "opus", "kind": "answer", "re": message["id"],
                                          "text": "Fixed in the fold field; stripe metric is 0.02 now."})
        self.assertFalse(answer["isError"])
        thread = self.call(opus, "thread", {"id": message["id"]})
        self.assertEqual(len(thread["structuredContent"]["messages"]), 2)

        closed = self.call(opus, "close", {"re": message["id"], "text": "Bands fixed. Nothing to decide."})
        self.assertEqual(closed["structuredContent"]["message"]["to"], "author")
        late = self.call(neon, "post", {"to": "opus", "kind": "answer", "re": message["id"], "text": "One more fact."})
        self.assertTrue(late["isError"])
        self.assertIn("is closed", late["content"][0]["text"])

    def test_role_cannot_be_spoofed(self):
        server = self.start("neon")
        self.handshake(server)
        result = self.call(server, "post", {"to": "opus", "kind": "finding", "text": "x y z", "from": "opus"})
        self.assertTrue(result["isError"])
        self.assertIn("unknown arguments: from", result["content"][0]["text"])
        posted = self.call(server, "post", {"to": "opus", "kind": "finding", "text": "the solver converges"})
        self.assertEqual(posted["structuredContent"]["message"]["from"], "neon")

    def test_legacy_ids_as_strings(self):
        server = self.start("opus")
        self.handshake(server)
        result = self.call(server, "post", {"to": "neon", "kind": "answer", "re": "#4", "text": "Yes, use D=3."})
        self.assertFalse(result["isError"], result)
        self.assertEqual(result["structuredContent"]["message"]["re"], 4)

    def test_bad_json_and_batches(self):
        server = self.start("opus")
        server.stdin.write(b"{not json\n")
        server.stdin.flush()
        self.assertEqual(json.loads(server.stdout.readline())["error"]["code"], -32700)
        server.stdin.write((json.dumps([{"jsonrpc": "2.0", "id": 7, "method": "ping"},
                                        {"jsonrpc": "2.0", "method": "notifications/initialized"}]) + "\n").encode())
        server.stdin.flush()
        batch = json.loads(server.stdout.readline())
        self.assertEqual([item["id"] for item in batch], [7])

    def test_unknown_role_exits(self):
        result = subprocess.run([PYTHON, str(HERE / "mail_mcp.py"), "--role", "gpt", "--mailbox", str(self.folder)],
                                capture_output=True, text=True, timeout=30, stdin=subprocess.DEVNULL)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not in the roster", result.stderr)


if __name__ == "__main__":
    unittest.main()
