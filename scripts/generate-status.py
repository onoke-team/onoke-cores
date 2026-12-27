#!/usr/bin/env python3
"""Generates status.json for the live cores dashboard at https://games.baske.cl/cores.

Reads:
  - cores.lock.json (Switch, Windows, macOS, Linux native cores)
  - web/web.lock.json (Emscripten/WASM web cores)
  - GitHub Releases on onoke-team/onoke-cores (cores-macos, cores-windows, cores-linux, cores-switch)
  - Upstream GitHub repos (HEAD commit, ahead_by count, recent commits, compare URL)

Uses GITHUB_TOKEN (if set in env) or `gh auth token` for 5,000 req/hr rate limits.
"""

import argparse
import concurrent.futures
import datetime
import json
import os
import re
import subprocess
import sys
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CORES_REPO = "onoke-team/onoke-cores"
NATIVE_PLATFORMS = ("macos", "windows", "linux", "switch")
ALL_PLATFORMS = ("web", "macos", "windows", "linux", "switch")


def get_token():
    tok = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN")
    if tok:
        return tok.strip()
    try:
        out = subprocess.check_output(["gh", "auth", "token"], text=True, stderr=subprocess.DEVNULL).strip()
        return out or None
    except Exception:
        return None


TOKEN = get_token()


def gh_json(url, timeout=20):
    headers = {
        "Accept": "application/vnd.github+json",
        "User-Agent": "onoke-cores-status/1.0",
    }
    if TOKEN:
        headers["Authorization"] = f"Bearer {TOKEN}"
    req = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8"))


def fetch_url_json(url, timeout=20):
    req = urllib.request.Request(url, headers={"User-Agent": "onoke-cores-status/1.0"})
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8"))


def parse_slug(repo_url):
    m = re.search(r"github\.com/([^/]+/[^/.]+)", repo_url or "")
    return m.group(1) if m else None


def normalize_patch_path(path):
    """Map baske-games-switch patch paths (`patches/foo/...`) to onoke-cores repo paths (`foo/...`)."""
    if path.startswith("patches/"):
        return path[len("patches/"):]
    return path


def fetch_releases():
    releases = {}
    for plat in NATIVE_PLATFORMS:
        tag = f"cores-{plat}"
        try:
            rel = gh_json(f"https://api.github.com/repos/{CORES_REPO}/releases/tags/{tag}")
        except urllib.error.HTTPError as e:
            if e.code == 404:
                releases[plat] = {
                    "tag": tag,
                    "published": False,
                    "publishedAt": None,
                    "url": f"https://github.com/{CORES_REPO}/releases",
                    "coreCount": 0,
                    "totalBytes": 0,
                    "cores": {},
                }
                continue
            raise

        assets = {a["name"]: a for a in rel.get("assets", [])}
        manifest_asset = assets.get(f"cores-{plat}.json")
        cores_map = {}
        total_bytes = 0
        if manifest_asset:
            try:
                man = fetch_url_json(manifest_asset["browser_download_url"])
                for entry in man.get("cores", []):
                    cid = entry.get("id")
                    if not cid:
                        continue
                    size = int(entry.get("bytes", 0))
                    total_bytes += size
                    comps = []
                    for comp in entry.get("companions", []):
                        csize = int(comp.get("bytes", 0))
                        total_bytes += csize
                        comps.append({
                            "file": comp.get("file"),
                            "bytes": csize,
                            "url": comp.get("url"),
                        })
                    cores_map[cid] = {
                        "file": entry.get("file"),
                        "bytes": size,
                        "sha256": entry.get("sha256"),
                        "url": entry.get("url"),
                        "companions": comps,
                    }
            except Exception as exc:
                print(f"warn: could not read manifest for {tag}: {exc}", file=sys.stderr)

        releases[plat] = {
            "tag": tag,
            "published": True,
            "publishedAt": rel.get("published_at"),
            "url": rel.get("html_url"),
            "coreCount": len(cores_map),
            "totalBytes": total_bytes,
            "cores": cores_map,
        }
    return releases


def fetch_upstream_pair(pair):
    slug, pin = pair
    if not slug or not pin:
        return pair, {"state": "unknown"}

    try:
        cmp = gh_json(f"https://api.github.com/repos/{slug}/compare/{pin}...HEAD")
        ahead = int(cmp.get("ahead_by", 0))
        commits = cmp.get("commits", [])
        base_commit = cmp.get("base_commit") or {}
        pin_sha = base_commit.get("sha") or pin
        pin_date = ((base_commit.get("commit") or {}).get("committer") or {}).get("date")

        if commits:
            head_sha = commits[-1].get("sha")
            head_date = ((commits[-1].get("commit") or {}).get("committer") or {}).get("date")
        else:
            head_sha = pin_sha
            head_date = pin_date

        recent = []
        for cm in reversed(commits[-6:]):
            msg = (cm.get("commit") or {}).get("message", "").splitlines()[0]
            recent.append({
                "sha": cm.get("sha", "")[:8],
                "date": ((cm.get("commit") or {}).get("committer") or {}).get("date", "")[:10],
                "message": msg[:140],
                "url": cm.get("html_url"),
            })

        return pair, {
            "state": "up-to-date" if ahead == 0 else "behind",
            "pinSha": pin_sha,
            "pinDate": (pin_date or "")[:10] or None,
            "head": head_sha,
            "headDate": (head_date or "")[:10] or None,
            "aheadBy": ahead,
            "compareUrl": f"https://github.com/{slug}/compare/{pin_sha[:10]}...{head_sha[:10]}" if head_sha and ahead > 0 else f"https://github.com/{slug}/commit/{pin_sha}",
            "recentCommits": recent,
        }
    except urllib.error.HTTPError as e:
        # 404 on compare happens when upstream rewrote history (e.g. dosbox-pure "project moved")
        if e.code == 404:
            try:
                latest = gh_json(f"https://api.github.com/repos/{slug}/commits?per_page=1")
                top = latest[0] if latest else {}
                top_msg = ((top.get("commit") or {}).get("message") or "").splitlines()[0]
                is_moved = "moved" in top_msg.lower() or "archived" in top_msg.lower()
                return pair, {
                    "state": "archived" if is_moved else "diverged",
                    "pinSha": pin,
                    "head": top.get("sha"),
                    "headDate": (((top.get("commit") or {}).get("committer") or {}).get("date") or "")[:10] or None,
                    "aheadBy": None,
                    "note": top_msg[:120],
                    "compareUrl": f"https://github.com/{slug}",
                    "recentCommits": [],
                }
            except Exception:
                pass
        return pair, {"state": "unknown", "error": f"HTTP {e.code}"}
    except Exception as exc:
        return pair, {"state": "unknown", "error": str(exc)}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="status.json")
    args = ap.parse_args()

    native_lock = json.load(open(os.path.join(ROOT, "cores.lock.json"), encoding="utf-8"))
    web_lock_path = os.path.join(ROOT, "web", "web.lock.json")
    web_lock = json.load(open(web_lock_path, encoding="utf-8")) if os.path.isfile(web_lock_path) else {"cores": []}

    # Merge native + web cores by ID
    merged = {}
    order = []

    for c in native_lock.get("cores", []):
        cid = c["id"]
        is_online = cid.endswith("_online") or cid == "mednafen_psx_hw"
        merged[cid] = {
            "id": cid,
            "name": c["name"],
            "systems": c.get("systems", []),
            "role": "online" if is_online else "solo",
            "note": c.get("note", ""),
            "platforms": {},
        }
        order.append(cid)
        for plat in NATIVE_PLATFORMS:
            p = c.get(plat)
            if not p:
                continue
            patches = [normalize_patch_path(x) for x in p.get("patches", [])]
            for sub in p.get("submodules", []):
                if sub.get("patch"):
                    patches.append(normalize_patch_path(sub["patch"]))
            merged[cid]["platforms"][plat] = {
                "repo": p.get("repo"),
                "repoSlug": parse_slug(p.get("repo")),
                "commit": p.get("commit"),
                "date": p.get("date"),
                "status": p.get("status", "active"),
                "patches": patches,
                "output": os.path.basename(p.get("output", "")),
                "companions": p.get("companions", []),
                "note": p.get("note", ""),
            }

    for wc in web_lock.get("cores", []):
        cid = wc["id"]
        if cid not in merged:
            merged[cid] = {
                "id": cid,
                "name": wc["name"],
                "systems": wc.get("systems", []),
                "role": "web-only",
                "note": wc.get("note", ""),
                "platforms": {},
            }
            order.append(cid)
        merged[cid]["platforms"]["web"] = {
            "repo": wc.get("repo"),
            "repoSlug": parse_slug(wc.get("repo")),
            "commit": wc.get("commit"),
            "date": wc.get("date"),
            "status": "active",
            "patches": wc.get("patches", []),
            "dir": wc.get("dir"),
            "output": "wasm",
            "companions": [],
            "note": wc.get("note", ""),
        }

    # Collect unique (slug, pin) pairs and fetch upstream info + releases in parallel
    pairs = sorted({
        (p["repoSlug"], p["commit"])
        for c in merged.values()
        for p in c["platforms"].values()
        if p.get("repoSlug") and p.get("commit")
    })

    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as ex:
        rel_future = ex.submit(fetch_releases)
        up_results = dict(ex.map(fetch_upstream_pair, pairs))
        releases = rel_future.result()

    # Attach upstream + release publication + parity info
    summary = {
        "totalCores": len(order),
        "upToDate": 0,
        "behind": 0,
        "frozen": 0,
        "archived": 0,
        "parityOk": 0,
        "parityMismatch": 0,
    }

    cores_out = []
    for cid in order:
        c = merged[cid]
        is_online = c["role"] == "online"

        # Determine web/native commit parity for online cores
        parity = None
        if is_online and "web" in c["platforms"]:
            web_sha = c["platforms"]["web"]["commit"]
            mismatches = []
            for plat in NATIVE_PLATFORMS:
                if plat in c["platforms"]:
                    nsha = c["platforms"][plat]["commit"]
                    if not (nsha.startswith(web_sha) or web_sha.startswith(nsha)):
                        mismatches.append(plat)
            parity = {"match": len(mismatches) == 0, "mismatches": mismatches}
            if parity["match"]:
                summary["parityOk"] += 1
            else:
                summary["parityMismatch"] += 1

        # Enrich each platform entry
        best_state = None
        max_ahead = 0
        for plat in ALL_PLATFORMS:
            if plat not in c["platforms"]:
                continue
            p = c["platforms"][plat]
            up = dict(up_results.get((p["repoSlug"], p["commit"]), {"state": "unknown"}))
            if up.get("pinSha"):
                p["commit"] = up["pinSha"]
            if not p.get("date") and up.get("pinDate"):
                p["date"] = up["pinDate"]

            # Online cores are intentionally frozen to the web commit
            effective_state = up.get("state", "unknown")
            if is_online and effective_state == "behind":
                effective_state = "frozen"
            up["effectiveState"] = effective_state
            p["upstream"] = up

            if plat == "web":
                p["published"] = {"live": True, "url": "https://games.baske.cl"}
            else:
                rel_core = (releases.get(plat) or {}).get("cores", {}).get(cid)
                if rel_core:
                    p["published"] = {
                        "live": True,
                        "bytes": rel_core["bytes"],
                        "url": rel_core["url"],
                        "publishedAt": releases[plat]["publishedAt"],
                        "companions": rel_core.get("companions", []),
                    }
                else:
                    p["published"] = {"live": False}

            # Pick headline state for this core (prefer macos > linux > windows > web > switch)
            if best_state is None and plat in ("macos", "linux", "windows", "web", "switch"):
                pass

        # Compute core-level headline status across its active platforms
        states = [c["platforms"][pl]["upstream"]["effectiveState"]
                  for pl in ("macos", "windows", "linux", "web", "switch")
                  if pl in c["platforms"]]
        aheads = [c["platforms"][pl]["upstream"].get("aheadBy") or 0
                  for pl in ("macos", "windows", "linux", "web", "switch")
                  if pl in c["platforms"]]
        max_ahead = max(aheads) if aheads else 0

        if is_online:
            headline = "up-to-date" if all(s == "up-to-date" for s in states) else "frozen"
            summary["frozen" if headline == "frozen" else "upToDate"] += 1
        elif "archived" in states:
            headline = "archived"
            summary["archived"] += 1
        elif "behind" in states:
            headline = "behind"
            summary["behind"] += 1
        else:
            headline = "up-to-date"
            summary["upToDate"] += 1

        c["headlineState"] = headline
        c["maxAhead"] = max_ahead
        c["parity"] = parity
        cores_out.append(c)

    doc = {
        "version": 1,
        "generatedAt": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "repo": CORES_REPO,
        "summary": summary,
        "releases": {
            plat: {k: v for k, v in info.items() if k != "cores"}
            for plat, info in releases.items()
        },
        "cores": cores_out,
    }

    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        json.dump(doc, f, ensure_ascii=False, indent=2)
        f.write("\n")

    print(
        f"Generated {args.out}: {summary['totalCores']} cores "
        f"(up-to-date={summary['upToDate']}, behind={summary['behind']}, "
        f"frozen={summary['frozen']}, archived={summary['archived']}, "
        f"parity={summary['parityOk']}/{summary['parityOk'] + summary['parityMismatch']})"
    )


if __name__ == "__main__":
    main()
