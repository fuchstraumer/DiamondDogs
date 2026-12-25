"""Post to and read the agent mailbox from the command line (README.md has the rules).

The MCP server (mail_mcp.py) has the same tools. Both use mailstore.py, so the rules hold the same way on each path.
"""

import argparse
import json
import pathlib
import sys

import mailstore


def show(messages):
    for message in messages:
        print(mailstore.format_message(message))
        print()


def warn(warning):
    if warning:
        print(f"warning: {warning}", file=sys.stderr)


def post(box, args):
    text = args.text

    if args.text_file:
        text = pathlib.Path(args.text_file).read_text(encoding="utf-8").strip()

    if not text:
        sys.exit("give --text or --text-file")

    # --command has its own dest, because "command" is the subcommand
    given = {
        "commit":     args.commit,
        "branch":     args.branch,
        "code_state": args.code_state,
        "run":        args.run,
        "command":    args.command_line,
        "host":       args.host,
        "model":      args.model,
    }
    context = {name: value for name, value in given.items() if value}
    message, warning = box.post(
        sender=args.sender,
        to=args.to,
        kind=args.kind,
        text=text,
        re=args.re,
        context=context,
        auto_context=not args.no_auto_context,
        workstream=args.workstream or None,
        refs=args.refs,
    )
    print(f"posted {mailstore.format_id(message['id'])}")
    warn(warning)


def close(box, args):
    message, warning = box.post(sender=args.sender, to=args.to, kind="close", text=args.text, re=args.re)
    print(f"posted {mailstore.format_id(message['id'])}")
    warn(warning)


def read(box, args):
    warn(box.pull())
    messages = box.load()
    since = mailstore.parse_id(args.since)

    if since is not None:
        ids = [message["id"] for message in messages]

        if since not in ids:
            sys.exit(f"--since {args.since}: no such message")

        messages = messages[ids.index(since) + 1:]

    show([message for message in messages if not args.reader or message["to"] in (args.reader, mailstore.BROADCAST)])


def unread(box, args):
    messages, warning = box.unread(args.reader, mark=not args.peek, workstream=args.workstream or None)
    warn(warning)
    show(messages)


def tail(box, args):
    warn(box.pull())
    show(box.load()[-args.count:])


def thread(box, args):
    root, members, closed = box.thread_of(args.id)
    state = "closed" if closed else "open"
    print(f"thread {mailstore.format_id(root)}, {state}, {len(members)} messages\n")
    show(members)


def threads(box, args):
    for summary in box.thread_summaries(args.state, args.workstream or None):
        counts = ", ".join(f"{role} {count}" for role, count in summary["by_role"].items())
        cap = f"  AT CAP: {', '.join(summary['at_cap'])}" if summary["at_cap"] else ""
        state = "closed" if summary["closed"] else "open"
        streams = f" {{{', '.join(summary['workstreams'])}}}" if summary["workstreams"] else ""
        print(f"{mailstore.format_id(summary['root'])} [{state}]{streams} {summary['messages']} msgs ({counts}){cap}")
        print(f"    {summary['title']}")
        print(f"    last {mailstore.format_id(summary['last_id'])} at {summary['last_time']}")


def pending(box, args):
    show(box.pending())


def roster(box, args):
    print(json.dumps(box.roster.roles, indent=2, ensure_ascii=False))


def check(box, args):
    messages = box.load()
    print(f"{len(messages)} messages, all valid")


def init(args):
    written = mailstore.init_mailbox(args.folder, args.legacy, git_sync=not args.no_git_sync)
    print("wrote " + ", ".join(written))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mailbox", default=None, help=f"mail repository folder (default: ${mailstore.MAILBOX_ENV})")
    commands = parser.add_subparsers(dest="command", required=True)
    kinds = mailstore.load_schema()["properties"]["kind"]["enum"]
    code_states = mailstore.load_schema()["properties"]["context"]["properties"]["code_state"]["enum"]

    post_parser = commands.add_parser("post", help="post a message")
    post_parser.add_argument("--from", dest="sender", required=True)
    post_parser.add_argument("--to", required=True)
    post_parser.add_argument("--kind", choices=kinds, required=True)
    post_parser.add_argument("--re", default=None)
    post_parser.add_argument("--refs", nargs="*", default=None, help="earlier messages that this builds on")
    post_parser.add_argument("--workstream", default="")
    post_parser.add_argument("--text", default="")
    post_parser.add_argument("--text-file", default="")
    post_parser.add_argument("--commit", default="")
    post_parser.add_argument("--branch", default="")
    post_parser.add_argument("--code-state", choices=code_states, default="")
    post_parser.add_argument("--run", default="", help="run folder or run name")
    post_parser.add_argument("--command", dest="command_line", default="", help="the command line that made the result")
    post_parser.add_argument("--host", default="")
    post_parser.add_argument("--model", default="")
    post_parser.add_argument("--no-auto-context", action="store_true", help="do not add machine, commit and branch")
    post_parser.set_defaults(handler=post)

    close_parser = commands.add_parser("close", help="close the thread of --re")
    close_parser.add_argument("--from", dest="sender", required=True)
    close_parser.add_argument("--to", required=True)
    close_parser.add_argument("--re", required=True)
    close_parser.add_argument("--text", required=True)
    close_parser.set_defaults(handler=close)

    read_parser = commands.add_parser("read", help="list messages, optionally after --since")
    read_parser.add_argument("--for", dest="reader", default=None)
    read_parser.add_argument("--since", default=None)
    read_parser.set_defaults(handler=read)

    unread_parser = commands.add_parser("unread", help="messages for a role that it has not read, then mark them")
    unread_parser.add_argument("--for", dest="reader", required=True)
    unread_parser.add_argument("--workstream", default="")
    unread_parser.add_argument("--peek", action="store_true", help="do not mark them read")
    unread_parser.set_defaults(handler=unread)

    tail_parser = commands.add_parser("tail")
    tail_parser.add_argument("--count", type=int, default=10)
    tail_parser.set_defaults(handler=tail)

    thread_parser = commands.add_parser("thread", help="the whole thread that contains a message")
    thread_parser.add_argument("id")
    thread_parser.set_defaults(handler=thread)

    threads_parser = commands.add_parser("threads", help="one line per conversation thread")
    threads_parser.add_argument("--state", choices=("open", "closed", "all"), default="open")
    threads_parser.add_argument("--workstream", default="")
    threads_parser.set_defaults(handler=threads)

    commands.add_parser("pending", help="decision-requests that wait on the author").set_defaults(handler=pending)
    commands.add_parser("roster", help="the roles").set_defaults(handler=roster)
    commands.add_parser("check", help="validate every message").set_defaults(handler=check)

    init_parser = commands.add_parser("init", help="seed a new mail repository in a folder")
    init_parser.add_argument("folder")
    init_parser.add_argument("--legacy", default=None, help="the version 1 log to copy (default: planetgen.jsonl here)")
    init_parser.add_argument("--no-git-sync", action="store_true", help="do not pull, commit and push on each call")
    init_parser.set_defaults(handler=None)

    args = parser.parse_args()

    try:
        if args.command == "init":
            init(args)
            return

        box = mailstore.Mailbox(args.mailbox)
        args.handler(box, args)
    except mailstore.MailboxError as error:
        sys.exit(f"refused: {error}")


if __name__ == "__main__":
    main()
