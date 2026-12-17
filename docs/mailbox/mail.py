"""Post to and read the PlanetGen mailbox (README.md has the rules)."""

import argparse
import datetime
import json
import pathlib
import sys

MAILBOX = pathlib.Path(__file__).resolve().parent / "planetgen.jsonl"
AGENTS = ("opus", "neon", "author")
KINDS = ("finding", "question", "answer", "decision-request", "close")


def load():
    if not MAILBOX.exists():
        return []

    messages = []

    for number, line in enumerate(MAILBOX.read_text(encoding="utf-8").splitlines(), start=1):
        if not line.strip():
            continue

        try:
            messages.append(json.loads(line))
        except json.JSONDecodeError as error:
            sys.exit(f"planetgen.jsonl line {number} is not valid JSON: {error}")

    return messages


def show(message):
    re = message.get("re")
    thread = f" re #{re}" if re is not None else ""
    print(f"#{message['id']} {message['time']} {message['from']} -> {message['to']} [{message['kind']}]{thread}")
    print(message["text"])
    print()


def post(args):
    messages = load()
    next_id = (messages[-1]["id"] + 1) if messages else 1
    text = args.text

    if args.text_file:
        text = pathlib.Path(args.text_file).read_text(encoding="utf-8").strip()

    if not text:
        sys.exit("give --text or --text-file")

    message = {
        "id": next_id,
        "time": datetime.datetime.now().astimezone().isoformat(timespec="seconds"),
        "from": args.sender,
        "to": args.to,
        "re": args.re,
        "kind": args.kind,
        "text": text,
    }

    with MAILBOX.open("a", encoding="utf-8", newline="\n") as file:
        file.write(json.dumps(message, ensure_ascii=False) + "\n")

    print(f"posted #{next_id}")


def read(args):
    for message in load():
        if message["id"] <= args.since:
            continue

        if args.reader and message["to"] != args.reader:
            continue

        show(message)


def tail(args):
    for message in load()[-args.count:]:
        show(message)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)

    post_parser = commands.add_parser("post")
    post_parser.add_argument("--from", dest="sender", choices=AGENTS, required=True)
    post_parser.add_argument("--to", choices=AGENTS, required=True)
    post_parser.add_argument("--kind", choices=KINDS, required=True)
    post_parser.add_argument("--re", type=int, default=None)
    post_parser.add_argument("--text", default="")
    post_parser.add_argument("--text-file", default="")
    post_parser.set_defaults(handler=post)

    read_parser = commands.add_parser("read")
    read_parser.add_argument("--for", dest="reader", choices=AGENTS, default=None)
    read_parser.add_argument("--since", type=int, default=0)
    read_parser.set_defaults(handler=read)

    tail_parser = commands.add_parser("tail")
    tail_parser.add_argument("--count", type=int, default=10)
    tail_parser.set_defaults(handler=tail)

    args = parser.parse_args()
    args.handler(args)


if __name__ == "__main__":
    main()
