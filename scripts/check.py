"""Run baseline checks, tooling tests, then explicitly configured project gates."""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

if __package__:
    from .common import ROOT, baseline_errors, load_config
else:
    from common import ROOT, baseline_errors, load_config


def load_host_module(root: Path, name: str):
    """Delegate to the host repo's own copy of a template script when present.

    Submodule mode: a host project keeps its own trimmed common.py, so baseline
    definitions (REQUIRED_FILES, checks) evolve with the host while the engine,
    tooling-test runner and gate scheduler stay updated from the template.
    """
    import importlib.util
    path = root / "scripts" / f"{name}.py"
    if not path.is_file():
        return None
    spec = importlib.util.spec_from_file_location(f"host_{name}", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def resolve_root(value: str | None) -> Path:
    """Template repo root by default; --root targets a host project using us as a submodule."""
    if value is None:
        return ROOT
    root = Path(value).resolve()
    if not root.is_dir():
        raise ValueError(f"root is not a directory: {root}")
    for name in ("project.json",):
        if (root / name).is_symlink():
            raise ValueError("root must not reach config through symlinks")
    return root


def run_command(name: str, argv: list[str], timeout: int, root: Path | None = None) -> bool:
    argv = list(argv)
    if argv[0] == "python":
        argv[0] = sys.executable
    print(f"RUN {name}: {argv!r}", flush=True)
    try:
        result = subprocess.run(argv, cwd=root or ROOT, shell=False, timeout=timeout, check=False)
    except (OSError, subprocess.TimeoutExpired) as exc:
        print(f"FAIL {name}: {exc}", file=sys.stderr)
        return False
    if result.returncode:
        print(f"FAIL {name}: exit {result.returncode}", file=sys.stderr)
        return False
    print(f"PASS {name}", flush=True)
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--require-initialized", action="store_true")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--strict-project", action="store_true", help="also require at least one project gate")
    mode.add_argument("--tooling-only", action="store_true", help="explicitly skip project commands; not project validation")
    parser.add_argument("--root", help="check a different repository root (host project using this template as a submodule)")
    args = parser.parse_args()
    if sys.version_info < (3, 11):
        print("ERROR: Python 3.11+ is required", file=sys.stderr)
        return 1
    try:
        root = resolve_root(args.root)
    except ValueError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1
    host_common = load_host_module(root, "common")
    if host_common is not None and root != ROOT:
        baseline_fn, load_fn = host_common.baseline_errors, host_common.load_config
        print(f"NOTE: using host baseline definitions from {root / 'scripts/common.py'}", flush=True)
    else:
        baseline_fn, load_fn = baseline_errors, load_config
    try:
        errors = baseline_fn(root, args.require_initialized, args.strict_project)
        if errors:
            for error in errors:
                print(f"FAIL: {error}", file=sys.stderr)
            return 1
        config = load_fn(root)
    except (OSError, ValueError) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1
    print("PASS baseline configuration and document checks", flush=True)
    if not config["initialized"]:
        print("WARNING: template mode; new-project initialization is still required", flush=True)
    passed = run_command(
        "template tooling tests",
        [sys.executable, "-m", "unittest", "discover", "-s", "tests", "-p", "test_*.py", "-v"],
        120,
        root=root,
    )
    if args.tooling_only:
        print("WARNING: --tooling-only explicitly skips ALL project commands", flush=True)
    for command in ([] if args.tooling_only else config["quality_commands"]):
        # Run every configured gate so a failure does not hide later results.
        result = run_command(command["name"], command["argv"], command.get("timeout_seconds", 300), root)
        passed = result and passed
    if not config["quality_commands"]:
        print("WARNING: no business quality commands; this is NOT business validation", flush=True)
    success = "PASS tooling-only checks (project commands skipped)" if args.tooling_only else "PASS all configured checks"
    print(success if passed else "FAIL one or more checks", flush=True)
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
