#!/usr/bin/env python3
"""
LessMSI Automated Issue Tracker & Upstream Sync Tool.

Fetches open issues from upstream (activescott/lessmsi) and this fork (testednation/lessmsi),
cross-references them against docs/issues-status.json, generates ISSUES.md, and optionally
opens deduplicated tracking issues on testednation/lessmsi for newly discovered upstream issues.
"""

import argparse
import datetime
import json
import os
import subprocess
import sys
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
STATUS_FILE = ROOT / "docs" / "issues-status.json"
REPORT_FILE = ROOT / "ISSUES.md"


def gh_api_get(endpoint: str, token: str | None) -> list | dict:
    """Fetch paginated GitHub REST API JSON using urllib (or gh CLI fallback)."""
    if not token:
        # Try gh CLI if available locally
        try:
            res = subprocess.run(
                ["gh", "api", "--paginate", endpoint],
                capture_output=True, text=True, check=True
            )
            return json.loads(res.stdout)
        except Exception:
            pass

    results = []
    page = 1
    while True:
        sep = "&" if "?" in endpoint else "?"
        url = f"https://api.github.com/{endpoint.lstrip('/')}{sep}per_page=100&page={page}"
        headers = {
            "Accept": "application/vnd.github+json",
            "User-Agent": "lessmsi-issue-tracker/3.0.0",
        }
        if token:
            headers["Authorization"] = f"Bearer {token}"
        req = urllib.request.Request(url, headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=30) as resp:
                data = json.loads(resp.read().decode("utf-8"))
        except urllib.error.HTTPError as e:
            if e.code == 410:  # Issues disabled
                return []
            raise
        if isinstance(data, list):
            if not data:
                break
            results.extend(data)
            if len(data) < 100:
                break
            page += 1
        else:
            return data
    return results


def gh_api_post(endpoint: str, payload: dict, token: str | None) -> dict:
    url = f"https://api.github.com/{endpoint.lstrip('/')}"
    body = json.dumps(payload).encode("utf-8")
    headers = {
        "Accept": "application/vnd.github+json",
        "Content-Type": "application/json",
        "User-Agent": "lessmsi-issue-tracker/3.0.0",
    }
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(url, data=body, headers=headers, method="POST")
    with urllib.request.urlopen(req, timeout=30) as resp:
        return json.loads(resp.read().decode("utf-8"))


def ensure_label(repo: str, name: str, color: str, desc: str, token: str | None) -> None:
    try:
        gh_api_post(f"repos/{repo}/labels", {"name": name, "color": color, "description": desc}, token)
    except urllib.error.HTTPError as e:
        if e.code != 422:  # 422 = already exists
            print(f"Warning: could not ensure label '{name}': HTTP {e.code}", file=sys.stderr)


def main() -> int:
    parser = argparse.ArgumentParser(description="Track upstream and fork issues for LessMSI.")
    parser.add_argument("--sync-fork-issues", action="store_true",
                        help="Create deduplicated tracking issues on fork for new untracked upstream issues.")
    parser.add_argument("--max-create", type=int, default=10,
                        help="Maximum number of new tracking issues to open per run.")
    args = parser.parse_args()

    token = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN")
    manifest = json.loads(STATUS_FILE.read_text(encoding="utf-8"))
    upstream_repo = manifest["upstream_repo"]
    fork_repo = manifest["fork_repo"]
    tracked = manifest["tracked_issues"]

    print(f"Fetching open issues from upstream {upstream_repo}...")
    raw_up = gh_api_get(f"repos/{upstream_repo}/issues?state=open", token)
    upstream_issues = [i for i in raw_up if "pull_request" not in i]

    print(f"Fetching open issues from fork {fork_repo}...")
    try:
        raw_fork = gh_api_get(f"repos/{fork_repo}/issues?state=open", token)
        fork_issues = [i for i in raw_fork if "pull_request" not in i]
    except Exception as e:
        print(f"Note: could not read fork issues ({e})", file=sys.stderr)
        fork_issues = []

    # Also fetch closed fork issues to avoid recreating already-closed upstream sync issues
    try:
        raw_fork_all = gh_api_get(f"repos/{fork_repo}/issues?state=all", token)
        existing_sync_refs = set()
        for fi in raw_fork_all:
            if "pull_request" in fi:
                continue
            title = fi.get("title", "")
            body = fi.get("body") or ""
            for up in upstream_issues:
                marker = f"{upstream_repo}#{up['number']}"
                if marker in title or marker in body or f"[Upstream #{up['number']}]" in title:
                    existing_sync_refs.add(up["number"])
    except Exception:
        existing_sync_refs = set()

    fixed_list = []
    monitored_list = []
    untracked_list = []

    for issue in sorted(upstream_issues, key=lambda x: x["number"], reverse=True):
        num_str = str(issue["number"])
        entry = tracked.get(num_str)
        if entry:
            st = entry.get("status", "monitored")
            if st in ("fixed", "superseded"):
                fixed_list.append((issue, entry))
            else:
                monitored_list.append((issue, entry))
        else:
            untracked_list.append(issue)

    created_count = 0
    if args.sync_fork_issues and token and untracked_list:
        ensure_label(fork_repo, "upstream-sync", "0e8a16", "Mirrored from activescott/lessmsi", token)
        ensure_label(fork_repo, "triage", "fbca04", "Needs investigation in LessMSI C/C++", token)
        for issue in untracked_list:
            if created_count >= args.max_create:
                break
            if issue["number"] in existing_sync_refs:
                continue
            # Skip pure meta/dependency bot issues
            labels = [lb["name"].lower() for lb in issue.get("labels", [])]
            if "dependencies" in labels:
                continue
            title = f"[Upstream #{issue['number']}] {issue['title']}"
            body_preview = (issue.get("body") or "").strip()[:1500]
            body = (
                f"Automatically tracked from upstream issue {upstream_repo}#{issue['number']} "
                f"({issue['html_url']}).\n\n"
                f"### Upstream Summary\n\n"
                f"{body_preview}\n\n"
                f"---\n"
                f"*Status in LessMSI {manifest['current_version']} (Native C/C++): needs triage. "
                f"Once resolved or classified, add `\"{issue['number']}\"` to `docs/issues-status.json`.*"
            )
            try:
                created = gh_api_post(
                    f"repos/{fork_repo}/issues",
                    {"title": title, "body": body, "labels": ["upstream-sync", "triage"]},
                    token,
                )
                print(f"Created fork tracking issue #{created.get('number')} for upstream #{issue['number']}")
                created_count += 1
            except Exception as e:
                print(f"Warning: failed creating tracking issue for #{issue['number']}: {e}", file=sys.stderr)

    now_utc = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d %H:%M UTC")
    lines = [
        f"# LessMSI {manifest['current_version']} — Issue Tracking Dashboard",
        "",
        f"> Auto-generated by [`scripts/track_issues.py`](scripts/track_issues.py) and `.github/workflows/issue-tracker.yml`.",
        f"> Last updated: **{now_utc}**",
        "",
        "## Summary",
        "",
        f"| Metric | Count |",
        f"| --- | ---: |",
        f"| Upstream (`{upstream_repo}`) open issues | **{len(upstream_issues)}** |",
        f"| Fixed / superseded in LessMSI {manifest['current_version']} (Native C/C++) | **{len(fixed_list)}** |",
        f"| Monitored / upstream meta | **{len(monitored_list)}** |",
        f"| Untracked / open backlog | **{len(untracked_list)}** |",
        f"| Fork (`{fork_repo}`) open issues | **{len(fork_issues)}** |",
        "",
        f"## Fixed in LessMSI {manifest['current_version']} (Native C/C++ Rewrite)",
        "",
        "| Upstream Issue | Title | Resolution |",
        "| --- | --- | --- |",
    ]
    for issue, entry in fixed_list:
        num = issue["number"]
        title = issue["title"].replace("|", "\\|")
        res = entry.get("resolution", "").replace("|", "\\|")
        lines.append(f"| [#{num}]({issue['html_url']}) | {title} | {res} |")

    lines += [
        "",
        "## Open Backlog / Untracked Upstream Issues",
        "",
    ]
    if untracked_list:
        lines += [
            "| Upstream Issue | Title | Labels | Updated |",
            "| --- | --- | --- | --- |",
        ]
        for issue in untracked_list:
            num = issue["number"]
            title = issue["title"].replace("|", "\\|")
            lbs = ", ".join(lb["name"] for lb in issue.get("labels", [])) or "—"
            upd = issue.get("updated_at", "")[:10]
            lines.append(f"| [#{num}]({issue['html_url']}) | {title} | {lbs} | {upd} |")
    else:
        lines.append("_All upstream open issues are classified in `docs/issues-status.json`._")

    lines += [
        "",
        f"## Fork Open Issues (`{fork_repo}`)",
        "",
    ]
    if fork_issues:
        lines += [
            "| Issue | Title | Labels | Updated |",
            "| --- | --- | --- | --- |",
        ]
        for issue in fork_issues:
            num = issue["number"]
            title = issue["title"].replace("|", "\\|")
            lbs = ", ".join(lb["name"] for lb in issue.get("labels", [])) or "—"
            upd = issue.get("updated_at", "")[:10]
            lines.append(f"| [#{num}]({issue['html_url']}) | {title} | {lbs} | {upd} |")
    else:
        lines.append("_No open issues on fork._")

    lines.append("")
    REPORT_FILE.write_text("\n".join(lines), encoding="utf-8")
    print(f"Wrote {REPORT_FILE} ({len(fixed_list)} fixed, {len(untracked_list)} backlog, {len(fork_issues)} fork open).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
