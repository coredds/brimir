#!/usr/bin/env python3
"""Turns a job of .gitlab-ci.yml into the shell script libretro's GitLab runner would run (tools/libretro-ci/README.md).

The includes are fetched from git.libretro.com (`project:` and, inside a fetched file, `local:`), then merged as GitLab
does: the included files first, this file's keys over them, hashes merged key by key and lists replaced; `extends` is
resolved the same way (later entries win, the job's own keys win over all). Variables are expanded among themselves,
with CI_SERVER_HOST set to git.libretro.com.

usage: gitlab_job.py <.gitlab-ci.yml> <job> <out-dir>
writes <out-dir>/job.sh (before_script and script, as one shell with `set -eo pipefail`), <out-dir>/after.sh
(after_script: GitLab runs it in a new shell and ignores its failure) and <out-dir>/job.env (IMAGE, TAGS, ARTIFACTS).
"""

import copy
import re
import shlex
import sys
import urllib.request
from pathlib import Path

import yaml

SERVER = "git.libretro.com"
PREDEFINED = {"CI_SERVER_HOST": SERVER}


def fetch(project, ref, path):
    url = f"https://{SERVER}/{project}/-/raw/{ref}/{path.lstrip('/')}"
    with urllib.request.urlopen(url, timeout=60) as response:
        return yaml.safe_load(response.read().decode("utf-8")) or {}


def merge(base, over):
    """GitLab's deep merge: hashes merged key by key, anything else replaced."""
    out = copy.deepcopy(base)
    for key, value in over.items():
        if isinstance(value, dict) and isinstance(out.get(key), dict):
            out[key] = merge(out[key], value)
        else:
            out[key] = copy.deepcopy(value)
    return out


def load(doc, project=None, ref="master", seen=None):
    """The document with its includes merged under it."""
    seen = set() if seen is None else seen
    includes = doc.pop("include", []) or []
    if isinstance(includes, (str, dict)):
        includes = [includes]
    merged = {}
    for inc in includes:
        if isinstance(inc, str):
            inc = {"local": inc}
        if "project" in inc:
            inc_project, inc_ref = inc["project"], inc.get("ref", "master")
        elif "local" in inc and project:
            inc_project, inc_ref = project, ref
        else:
            raise SystemExit(f"unsupported include: {inc}")
        files = inc.get("file", inc.get("local"))
        for f in [files] if isinstance(files, str) else files:
            key = (inc_project, inc_ref, f.lstrip("/"))
            if key in seen:
                continue
            seen.add(key)
            merged = merge(merged, load(fetch(inc_project, inc_ref, f), inc_project, inc_ref, seen))
    return merge(merged, doc)


def resolve(doc, name, stack=()):
    if name in stack:
        raise SystemExit(f"extends loop: {' -> '.join(stack + (name,))}")
    if name not in doc:
        raise SystemExit(f"no job or template named {name}")
    job = copy.deepcopy(doc[name])
    parents = job.pop("extends", []) or []
    if isinstance(parents, str):
        parents = [parents]
    base = {}
    for parent in parents:
        base = merge(base, resolve(doc, parent, stack + (name,)))
    return merge(base, job)


def expand(variables):
    """Values with $VAR and ${VAR} of the other variables replaced (unknown names are left for the shell)."""
    values = {k: str(v if not isinstance(v, dict) else v.get("value", "")) for k, v in variables.items()}
    known = {**PREDEFINED, **values}
    pattern = re.compile(r"\$\{(\w+)\}|\$(\w+)")
    for _ in range(10):
        changed = False
        for key, value in values.items():
            new = pattern.sub(lambda m: known.get(m.group(1) or m.group(2), m.group(0)), value)
            if new != value:
                values[key] = known[key] = new
                changed = True
        if not changed:
            break
    return values


def lines(section):
    if section is None:
        return []
    return [section] if isinstance(section, str) else list(section)


def main():
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    ci_file, job_name, out_dir = sys.argv[1:]
    doc = load(yaml.safe_load(Path(ci_file).read_text(encoding="utf-8")))
    job = resolve(doc, job_name)
    variables = expand(merge(doc.get("variables", {}) or {}, job.get("variables", {}) or {}))
    exports = [f"export {k}={shlex.quote(v)}" for k, v in variables.items()]
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    (out / "job.sh").write_text(
        "\n".join(["set -eo pipefail", *exports, *lines(job.get("before_script")), *lines(job.get("script"))]) + "\n",
        encoding="utf-8",
    )
    (out / "after.sh").write_text("\n".join(["set -eo pipefail", *exports, *lines(job.get("after_script"))]) + "\n",
                                  encoding="utf-8")
    image = job.get("image", "")
    image = image.get("name", "") if isinstance(image, dict) else image
    image = re.sub(r"\$\{?CI_SERVER_HOST\}?", SERVER, image)
    artifacts = [expand({**variables, "_": p})["_"] for p in (job.get("artifacts", {}) or {}).get("paths", [])]
    tags = " ".join(job.get("tags", []) or [])
    (out / "job.env").write_text(
        f"IMAGE={shlex.quote(image)}\nTAGS={shlex.quote(tags)}\nARTIFACTS={shlex.quote(' '.join(artifacts))}\n",
        encoding="utf-8",
    )
    print((out / "job.env").read_text(encoding="utf-8"), end="")


if __name__ == "__main__":
    main()
