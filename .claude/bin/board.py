"""Set or list items on the decision board (org project #1, see .claude/agents/coordinator.md).

  board.py N [--status S] [--lean TEXT]   add issue/PR #N if it's missing, then set its fields
  board.py --list [--status S]            list the board's items, optionally one status only

Status names come from the project itself, so a new option works without
editing this script; matching ignores case, and `-`/`_` count as spaces
(`needs-attention` is "Needs attention"). `--lean ""` clears the Lean field.

Setting Status also keeps the mirrored labels in step: `needs-decision` and
`needs-attention` are added for those two statuses and removed for any other.

Field and option ids are looked up once per run. merge.py imports Board to
move merged PRs and their closed issues to Done.
"""

import argparse
import sys

sys.dont_write_bytecode = True  # no __pycache__ in .claude/bin
from lyra_github import GhError, ORG, PROJECT_NUMBER, REPO, REPO_NAME, gh, graphql, refresh_token, setup_stdout

# Statuses mirrored by a label, so the repo's issue lists show them too.
STATUS_LABELS = {"Needs decision": "needs-decision", "Needs attention": "needs-attention"}

PROJECT_QUERY = """
query($org: String!, $num: Int!) {
  organization(login: $org) { projectV2(number: $num) {
    id
    fields(first: 50) { nodes {
      ... on ProjectV2Field { id name }
      ... on ProjectV2SingleSelectField { id name options { id name } }
    } }
  } }
}"""

CONTENT_QUERY = """
query($owner: String!, $repo: String!, $n: Int!) {
  repository(owner: $owner, name: $repo) { issueOrPullRequest(number: $n) {
    __typename
    ... on Issue { id url title labels(first: 50) { nodes { name } }
                   projectItems(first: 20) { nodes { id project { id } } } }
    ... on PullRequest { id url title labels(first: 50) { nodes { name } }
                         projectItems(first: 20) { nodes { id project { id } } } }
  } }
}"""

ITEMS_QUERY = """
query($id: ID!, $after: String) {
  node(id: $id) { ... on ProjectV2 { items(first: 100, after: $after) {
    pageInfo { hasNextPage endCursor }
    nodes {
      status: fieldValueByName(name: "Status") { ... on ProjectV2ItemFieldSingleSelectValue { name } }
      lean: fieldValueByName(name: "Lean") { ... on ProjectV2ItemFieldTextValue { text } }
      content {
        __typename
        ... on Issue { number title state repository { nameWithOwner } }
        ... on PullRequest { number title state repository { nameWithOwner } }
        ... on DraftIssue { title }
      }
    }
  } } }
}"""


def norm(name):
    return " ".join(name.replace("-", " ").replace("_", " ").lower().split())


class Board:
    def __init__(self):
        p = graphql(PROJECT_QUERY, org=ORG, num=PROJECT_NUMBER)["organization"]["projectV2"]
        self.project_id = p["id"]
        fields = {f["name"]: f for f in p["fields"]["nodes"] if f}
        self.status_field = fields["Status"]
        self.lean_field = fields["Lean"]
        self.statuses = [o["name"] for o in self.status_field["options"]]

    def status_name(self, text):
        """The project's spelling of status `text`; exits with the valid ones if none matches."""
        for name in self.statuses:
            if norm(name) == norm(text):
                return name
        sys.exit(f"board: no status {text!r} on the board. Valid: {', '.join(self.statuses)}")

    def content(self, number):
        try:
            c = graphql(CONTENT_QUERY, owner=ORG, repo=REPO_NAME, n=number)["repository"]["issueOrPullRequest"]
        except GhError as e:
            if "Could not resolve" not in str(e):
                raise
            c = None
        if c is None:
            sys.exit(f"board: #{number} is not an issue or PR in {REPO}")
        return c

    def find_item(self, c):
        """The board item id for content `c`, or None if it isn't on the board."""
        for item in c["projectItems"]["nodes"]:
            if item["project"]["id"] == self.project_id:
                return item["id"]
        return None

    def add(self, c):
        """Add content `c` to the board (idempotent); return its item id."""
        data = graphql("""mutation($p: ID!, $c: ID!) {
            addProjectV2ItemById(input: {projectId: $p, contentId: $c}) { item { id } } }""",
                       p=self.project_id, c=c["id"])
        return data["addProjectV2ItemById"]["item"]["id"]

    def set(self, number, status=None, lean=None, only_if_present=False):
        """Set #number's Status and/or Lean, adding it to the board first.

        With only_if_present, an item not on the board is left off it, and
        None is returned; otherwise returns a one-line description of the change.
        """
        c = self.content(number)
        item = self.find_item(c)
        if item is None:
            if only_if_present:
                return None
            item = self.add(c)
        done = []
        if status is not None:
            name = self.status_name(status)
            option = next(o["id"] for o in self.status_field["options"] if o["name"] == name)
            self._update(item, self.status_field["id"], {"singleSelectOptionId": option})
            self._sync_labels(number, c, name)
            done.append(f"Status={name}")
        if lean is not None:
            if lean:
                self._update(item, self.lean_field["id"], {"text": lean})
            else:
                graphql("""mutation($p: ID!, $i: ID!, $f: ID!) {
                    clearProjectV2ItemFieldValue(input: {projectId: $p, itemId: $i, fieldId: $f}) { clientMutationId } }""",
                        p=self.project_id, i=item, f=self.lean_field["id"])
            done.append(f"Lean={lean!r}" if lean else "Lean cleared")
        kind = "PR" if c["__typename"] == "PullRequest" else "issue"
        return f"#{number} ({kind}) {', '.join(done) or 'on the board'}: {c['title']}"

    def _update(self, item, field, value):
        graphql("""mutation($p: ID!, $i: ID!, $f: ID!, $v: ProjectV2FieldValue!) {
            updateProjectV2ItemFieldValue(input: {projectId: $p, itemId: $i, fieldId: $f, value: $v}) { clientMutationId } }""",
                p=self.project_id, i=item, f=field, v=value)

    def _sync_labels(self, number, c, status):
        have = {lab["name"] for lab in c["labels"]["nodes"]}
        want = STATUS_LABELS.get(status)
        if want and want not in have:
            gh("api", "-X", "POST", f"repos/{REPO}/issues/{number}/labels", "-f", f"labels[]={want}")
        for label in STATUS_LABELS.values():
            if label != want and label in have:
                gh("api", "-X", "DELETE", f"repos/{REPO}/issues/{number}/labels/{label}")

    def items(self):
        after = None
        while True:
            page = graphql(ITEMS_QUERY, id=self.project_id, after=after)["node"]["items"]
            yield from page["nodes"]
            if not page["pageInfo"]["hasNextPage"]:
                return
            after = page["pageInfo"]["endCursor"]


def list_items(board, status):
    order = {name: i for i, name in enumerate(board.statuses)}
    rows = []
    for it in board.items():
        c = it["content"] or {}
        st = (it["status"] or {}).get("name") or "(none)"
        if status and st != status:
            continue
        if c.get("__typename") in ("Issue", "PullRequest"):
            kind = "PR" if c["__typename"] == "PullRequest" else "issue"
            other = c["repository"]["nameWithOwner"]
            ref = f"#{c['number']}" if other == REPO else f"{other}#{c['number']}"
            closed = "" if c["state"] == "OPEN" else f" [{c['state'].lower()}]"
        else:
            kind, ref, closed = "draft", "-", ""
        lean = (it["lean"] or {}).get("text")
        rows.append((order.get(st, len(order)), c.get("number", 0), st, ref, kind,
                     f"{c.get('title', '?')}{closed}" + (f"  -- lean: {lean}" if lean else "")))
    rows.sort()
    for _, _, st, ref, kind, text in rows:
        print(f"{st:<15} {ref:>6} {kind:<5} {text}")
    print(f"({len(rows)} item{'s' if len(rows) != 1 else ''})", file=sys.stderr)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("number", nargs="?", type=int, help="issue or PR number")
    ap.add_argument("--list", action="store_true", help="list items instead of editing one")
    ap.add_argument("--status", help="Status to set (or, with --list, to filter by)")
    ap.add_argument("--lean", help="one-line Lean text; empty clears it")
    args = ap.parse_args()
    setup_stdout()
    if args.list == (args.number is not None):
        ap.error("give either an issue/PR number or --list")
    if args.list and args.lean is not None:
        ap.error("--lean needs an issue/PR number")

    refresh_token()
    board = Board()
    status = board.status_name(args.status) if args.status else None
    if args.list:
        list_items(board, status)
    else:
        print(board.set(args.number, status=status, lean=args.lean))


if __name__ == "__main__":
    try:
        main()
    except GhError as e:
        sys.exit(f"board: {e}")
