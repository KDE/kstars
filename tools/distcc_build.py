#!/usr/bin/env python3
"""
Build KStars (or any ninja/make project) offloading compilation to a remote
distcc host over SSH.

This wraps two things people otherwise get wrong by hand:

  1. DISTCC_HOSTS must be set to "@<host>/<N>" (the leading "@" means
     "dispatch via ssh"). Omitting the "@" silently falls back to a plain
     TCP connection to distccd on port 3632, which usually isn't listening.
  2. The parallelism distcc actually achieves is capped by whatever -j value
     you pass to ninja/make -- distcc itself does not create parallelism, it
     only lets each already-parallel job land on a different machine. Ninja's
     default -j is derived from the *local* CPU count, so running `ninja`
     with no -j on a 4-core laptop offloading to a 16+ core remote box still
     only ever has ~6 compiles in flight -- the remote machine's extra cores
     just sit idle. This script fixes that by sizing -j from --remote-jobs.

This script never compiles locally -- everything lands on the remote host
(DISTCC_HOSTS has no "localhost" entry). That means --remote-jobs is the
only thing that determines how many compiles run at once, and -j is always
set to match it, so the remote host's slots are always kept full.

But "never compiles locally" doesn't mean "no local CPU use": this is
classic (non-pump) distcc, so every job still runs its preprocessing step
on THIS machine before the preprocessed source is shipped off (distcc
doesn't ship raw source unless you set up pump mode separately). With
--remote-jobs sized off a big remote box, that's easily dozens of
preprocessing invocations wanting to run at once here. --local-jobs is the
cap on that: it confines the whole build (ninja, ccache, distcc, the
preprocessing, ssh -- every process the build spawns) to that many cores
via `taskset -c 0-N`, independent of --remote-jobs/-j. Default: half of
this machine's own `nproc`, since this script is usually run on a machine
you still want to use for other things.

Assumes distcc (and, for the ssh-pump mode used here, an sshd + distccd
reachable via `ssh <host> distccd --inetd`) is already installed on both the
local machine and the remote host -- this script does not install anything,
it only wires up the environment and job count correctly for a single build.

distcc only sees a compile if the build runs it, and the build dir decides that.
Before building, this script reads the generated compile commands and checks how
each one reaches distcc:
  - through ccache (KStars adds "ccache" to every compile when CMake found ccache and
    CCACHE_SUPPORT is ON): CCACHE_PREFIX=distcc makes ccache run distcc on a cache miss;
  - through a compiler launcher that is distcc itself (CMAKE_CXX_COMPILER_LAUNCHER):
    nothing more to set;
  - not at all, because the build dir was configured without ccache and without a
    launcher: every compile would quietly run on this machine at the remote -j, which
    can exhaust a small machine's RAM. The script stops instead. Install ccache and
    reconfigure, or pass --set-launcher to make distcc the compiler launcher of the
    build dir (stored in its CMakeCache.txt, so it stays for later builds as well).
DISTCC_FALLBACK=0 is set too, unless you set it yourself: when the remote host can't
be reached, compiles fail instead of all running here.

Usage:
    tools/distcc_build.py --host workshop
    tools/distcc_build.py --host 192.168.1.50 --build-dir ../build kstars/kstars
    tools/distcc_build.py --host workshop --local-jobs 2 --remote-jobs 20 --dry-run
    tools/distcc_build.py --host workshop --build-dir ../build-noccache --set-launcher

Cross-architecture (e.g. building on an aarch64 Pi, offloading to a faster x86_64 box):
    this script needs no changes for that -- distcc dispatches by whatever compiler NAME
    the local build invokes, so as long as the remote answers to that same name with a
    real cross-compiler, this works unmodified. Run tools/setup_arm64_cross_toolchain.sh
    once first to install and wire up that cross-compiler (a one-time, separate concern
    from this script, which just runs the build once that's done). Size --local-jobs
    generously in that setup -- it caps the SAME cores that run Qt's moc/uic/rcc codegen
    and the final link, which are always local regardless of distcc, so setting it too
    low starves those steps on a weak local machine. See that script's header for the
    full recipe.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
from collections import Counter
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_BUILD_DIR = REPO_ROOT / "build"


def parse_args():
    p = argparse.ArgumentParser(
        description="Build with compilation offloaded to a remote distcc host over SSH.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__.split("Usage:")[1] and "Usage:" + __doc__.split("Usage:")[1],
    )
    p.add_argument("--host", "-H", required=True,
                   help="Remote hostname or IP with distcc/sshd already running.")
    p.add_argument("--build-dir", "-C", type=Path, default=DEFAULT_BUILD_DIR,
                   help=f"Build directory containing build.ninja or Makefile (default: {DEFAULT_BUILD_DIR}).")
    p.add_argument("--remote-jobs", type=int, default=None,
                   help="Max concurrent jobs compiling on the remote host (DISTCC_HOSTS '@host/N'); "
                        "this is also used as ninja/make's -j, since this script never compiles "
                        "locally. Default: the remote host's own `nproc` -- use everything it has.")
    p.add_argument("--local-jobs", type=int, default=None,
                   help="Cap on how many cores THIS machine may use for anything the build needs "
                        "locally -- preprocessing (every job preprocesses here even though it "
                        "compiles remotely, see module docstring), ccache, ninja bookkeeping, ssh. "
                        "Enforced via `taskset -c 0-N`, independent of --remote-jobs/-j. Default: "
                        "half of this machine's own `nproc`.")
    p.add_argument("--ssh-user", default=None,
                   help="SSH user for the remote host, if not the same as the local user "
                        "(passed as '@user@host/slots' in DISTCC_HOSTS).")
    p.add_argument("--skip-preflight", action="store_true",
                   help="Skip the SSH reachability/distccd check before building.")
    p.add_argument("--verbose", action="store_true",
                   help="Set DISTCC_VERBOSE=1 so distcc logs where each job actually ran -- "
                        "useful for confirming jobs are landing on the remote host at all.")
    p.add_argument("--set-launcher", action="store_true",
                   help="If the build dir's compile commands run the compiler directly (configured "
                        "without ccache), run cmake on it to make distcc the C/C++ compiler launcher "
                        "(CMAKE_C_COMPILER_LAUNCHER/CMAKE_CXX_COMPILER_LAUNCHER). The setting stays "
                        "in its CMakeCache.txt.")
    p.add_argument("--dry-run", action="store_true",
                   help="Print the environment and command that would run, without building "
                        "(or reconfiguring, with --set-launcher).")
    p.add_argument("targets", nargs="*",
                   help="Specific ninja/make targets to build (default: build everything).")
    return p.parse_args()


def ssh_target(args):
    return f"{args.ssh_user}@{args.host}" if args.ssh_user else args.host


def remote_nproc(args):
    """SSH to the host and return its core count, or None if unreachable."""
    try:
        result = subprocess.run(
            ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", ssh_target(args), "nproc"],
            capture_output=True, text=True, timeout=15,
        )
    except (subprocess.SubprocessError, OSError) as e:
        print(f"[distcc_build] ERROR: could not SSH to {args.host}: {e}", file=sys.stderr)
        return None
    if result.returncode != 0:
        print(f"[distcc_build] ERROR: `ssh {ssh_target(args)} nproc` failed:\n{result.stderr}",
              file=sys.stderr)
        return None
    try:
        return int(result.stdout.strip())
    except ValueError:
        print(f"[distcc_build] ERROR: unexpected `nproc` output from {args.host}: {result.stdout!r}",
              file=sys.stderr)
        return None


def preflight(args):
    """Confirm the remote host is reachable and has distccd installed."""
    print(f"[distcc_build] Checking {args.host} over SSH...")
    try:
        result = subprocess.run(
            ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", ssh_target(args),
             "command -v distccd"],
            capture_output=True, text=True, timeout=15,
        )
    except (subprocess.SubprocessError, OSError) as e:
        sys.exit(f"[distcc_build] ERROR: could not SSH to {args.host}: {e}")
    if result.returncode != 0 or not result.stdout.strip():
        sys.exit(
            f"[distcc_build] ERROR: distccd not found on {args.host} (or SSH key auth isn't set "
            f"up). This script assumes distcc is already installed on both machines -- install "
            f"it there first, or pass --skip-preflight if you know better."
        )
    print(f"[distcc_build] OK: distccd found at {result.stdout.strip()}")


def detect_build_tool(build_dir: Path):
    if (build_dir / "build.ninja").is_file():
        if not shutil.which("ninja"):
            sys.exit("[distcc_build] ERROR: build.ninja present but `ninja` is not on PATH.")
        return "ninja"
    if (build_dir / "Makefile").is_file():
        return "make"
    sys.exit(f"[distcc_build] ERROR: no build.ninja or Makefile in {build_dir}. "
             f"Configure the build first (cmake -B {build_dir} ...).")


# Rules CMake's Ninja generator uses for C and C++ compiles, e.g. "CXX_COMPILER__KStarsLib_unscanned_Debug".
NINJA_COMPILE_RULE_RE = re.compile(r"^(C|CXX)_COMPILER__")
# "build <outputs>: <rule> ..." -- "$:" and "$ " are escapes inside paths.
NINJA_BUILD_RE = re.compile(r"^build (?:[^:$]|\$.)*: (\S+)")
NINJA_VAR_LINE_RE = re.compile(r"^\s+(\w+)\s*=\s?(.*)$")
# Per-target parts of a CMake compile rule: ${LAUNCHER} holds CMAKE_<LANG>_COMPILER_LAUNCHER.
NINJA_EDGE_VAR_RE = re.compile(r"\$\{(LAUNCHER|CODE_CHECK)\}|\$(LAUNCHER|CODE_CHECK)\b")
# A compile (not a preprocess -E or assembly -S) recipe line in a CMake build.make.
MAKE_COMPILE_RE = re.compile(r"\$\((C|CXX)_DEFINES\).*\s-c\s")


def launcher_kind(command_prefix):
    """Classify the start of a compile command: the launchers followed by the compiler.

    E.g. "ccache /usr/bin/c++" or "/usr/bin/distcc /usr/bin/c++". Returns (kind, distcc_paths), kind being
    "distcc", "ccache+distcc", "ccache" or "none" (the compiler runs directly, on this machine).
    """
    launchers = command_prefix.split()[:-1]
    names = [os.path.basename(token) for token in launchers]
    distcc_paths = [token for token, name in zip(launchers, names) if name == "distcc"]
    has_ccache = "ccache" in names
    if distcc_paths:
        return ("ccache+distcc" if has_ccache else "distcc"), distcc_paths
    return ("ccache" if has_ccache else "none"), distcc_paths


def ninja_compile_prefixes(build_dir: Path):
    """Yield the launcher-and-compiler start of every C/C++ compile command in a Ninja build dir."""
    rules = {}
    edges = []
    seen = set()

    def parse(path: Path):
        if path in seen or not path.is_file():
            return
        seen.add(path)
        current = None
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                line = line.rstrip("\n")
                if line[:1] in (" ", "\t"):
                    var = NINJA_VAR_LINE_RE.match(line)
                    if current is None or var is None:
                        continue
                    if current[0] == "rule":
                        if var.group(1) == "command":
                            rules[current[1]] = var.group(2)
                    else:
                        current[1][var.group(1)] = var.group(2)
                    continue
                current = None
                if line.startswith("rule "):
                    current = ("rule", line[5:].strip())
                elif line.startswith("build "):
                    build = NINJA_BUILD_RE.match(line)
                    if build and NINJA_COMPILE_RULE_RE.match(build.group(1)):
                        edge_vars = {}
                        edges.append((build.group(1), edge_vars))
                        current = ("edge", edge_vars)
                elif line.startswith(("include ", "subninja ")):
                    # Paths are relative to the build dir, where ninja runs.
                    parse(build_dir / line.split(None, 1)[1].strip())

    parse(build_dir / "build.ninja")

    for rule, edge_vars in edges:
        command = rules.get(rule)
        if command is None:
            continue

        def edge_value(match):
            value = edge_vars.get(match.group(1) or match.group(2), "")
            return value if not value or value.endswith(" ") else value + " "

        command = NINJA_EDGE_VAR_RE.sub(edge_value, command)
        # Everything before the first variable ($DEFINES, $FLAGS, ...) is launchers plus compiler.
        yield re.split(r"\s\$", command, maxsplit=1)[0]


def make_compile_prefixes(build_dir: Path):
    """Yield the launcher-and-compiler start of every C/C++ compile command in a Makefile build dir."""
    for build_make in build_dir.rglob("build.make"):
        with open(build_make, encoding="utf-8", errors="replace") as f:
            for line in f:
                if line.startswith("\t") and MAKE_COMPILE_RE.search(line):
                    # "cd <dir> && ccache /usr/bin/c++ $(CXX_DEFINES) ..."
                    command = line.strip().rsplit("&& ", 1)[-1]
                    yield command.split("$(", 1)[0]


def inspect_compile_launchers(build_dir: Path, build_tool):
    """Count the build dir's C/C++ compile commands by how they reach distcc (see launcher_kind)."""
    prefixes = ninja_compile_prefixes(build_dir) if build_tool == "ninja" else make_compile_prefixes(build_dir)
    kinds = Counter()
    distcc_paths = set()
    for prefix in prefixes:
        kind, paths = launcher_kind(prefix)
        kinds[kind] += 1
        distcc_paths.update(paths)
    return kinds, distcc_paths


def resolve_program(path):
    """Return the absolute path of an executable given as a path or a bare name, or None."""
    if os.sep in path:
        return path if os.path.isfile(path) and os.access(path, os.X_OK) else None
    return shutil.which(path)


def cmake_command(build_dir: Path):
    """The cmake that configured build_dir, as recorded in its CMakeCache.txt."""
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        sys.exit(f"[distcc_build] ERROR: --set-launcher needs a CMake build dir, and {build_dir} has no "
                 f"CMakeCache.txt. Make distcc the compiler launcher of this build yourself.")
    recorded = re.search(r"^CMAKE_COMMAND:INTERNAL=(.+)$", cache.read_text(errors="replace"), re.M)
    return recorded.group(1).strip() if recorded else (shutil.which("cmake") or "cmake")


def set_distcc_launcher(build_dir: Path, distcc, dry_run):
    """Reconfigure build_dir so that every C/C++ compile runs through distcc."""
    cmake = cmake_command(build_dir)
    cmd = [cmake, str(build_dir),
           f"-DCMAKE_C_COMPILER_LAUNCHER={distcc}", f"-DCMAKE_CXX_COMPILER_LAUNCHER={distcc}"]
    print(f"[distcc_build] --set-launcher: making distcc the compiler launcher of {build_dir}:")
    print(f"[distcc_build]   {' '.join(cmd)}")
    print(f"[distcc_build] It stays in CMakeCache.txt: builds run without this script then call distcc "
          f"with no host list of their own, which compiles locally. To remove it: {cmake} {build_dir} "
          f"-UCMAKE_C_COMPILER_LAUNCHER -UCMAKE_CXX_COMPILER_LAUNCHER")
    if dry_run:
        return
    result = subprocess.run(cmd, stdout=subprocess.DEVNULL)
    if result.returncode != 0:
        sys.exit(f"[distcc_build] ERROR: cmake failed (exit {result.returncode}) while setting the launcher.")


def describe(kinds):
    labels = {"ccache": "through ccache", "distcc": "through distcc",
              "ccache+distcc": "through ccache and distcc", "none": "directly, with no launcher"}
    return ", ".join(f"{count} {labels[kind]}" for kind, count in sorted(kinds.items()))


def distcc_route(args, build_tool, jobs):
    """Check that every compile command will reach distcc, and return the CCACHE_PREFIX it needs, if any.

    KStars' CMakeLists.txt puts "ccache" in front of every compile (the RULE_LAUNCH_COMPILE global
    property) only when CMake found ccache and CCACHE_SUPPORT is ON. DISTCC_HOSTS alone does nothing
    then: CCACHE_PREFIX makes ccache run "distcc <compiler> ..." on a cache miss. Without ccache and
    without a CMAKE_<LANG>_COMPILER_LAUNCHER there is nothing to hook into at all, and every compile
    would run on this machine at the remote -j.
    """
    kinds, distcc_paths = inspect_compile_launchers(args.build_dir, build_tool)
    total = sum(kinds.values())
    local_distcc = shutil.which("distcc")

    if total == 0:
        print(f"[distcc_build] WARNING: found no C/C++ compile commands in {args.build_dir}, so this "
              f"script can't check that they reach distcc. Setting CCACHE_PREFIX=distcc, which only "
              f"helps if they run through ccache.", file=sys.stderr)
        return local_distcc or "distcc"

    print(f"[distcc_build] Compile commands in {args.build_dir}: {describe(kinds)}.")

    if kinds["none"]:
        if not args.set_launcher:
            sys.exit(
                f"[distcc_build] ERROR: {kinds['none']} of {total} compile commands run the compiler "
                f"directly, so distcc never sees them: with -j{jobs} they would all compile on this "
                f"machine. The build dir was configured without ccache (KStars only adds its ccache "
                f"launcher when CMake finds ccache and CCACHE_SUPPORT is ON) and without a compiler "
                f"launcher. Either install ccache and reconfigure, or rerun with --set-launcher to make "
                f"distcc the compiler launcher of this build dir.")
        if not local_distcc:
            sys.exit("[distcc_build] ERROR: --set-launcher needs distcc on this machine's PATH.")
        set_distcc_launcher(args.build_dir, local_distcc, args.dry_run)
        if args.dry_run:
            kinds["distcc"] += kinds.pop("none")
            distcc_paths.add(local_distcc)
        else:
            kinds, distcc_paths = inspect_compile_launchers(args.build_dir, build_tool)
            print(f"[distcc_build] Compile commands now: {describe(kinds)}.")
            if kinds["none"]:
                sys.exit(f"[distcc_build] ERROR: {kinds['none']} compile commands still have no launcher.")
    elif args.set_launcher:
        print("[distcc_build] --set-launcher: every compile command already has a launcher, leaving "
              "the build dir as it is.")

    if kinds["ccache"] and kinds["ccache+distcc"]:
        sys.exit(f"[distcc_build] ERROR: some compile commands run through ccache alone and others "
                 f"through ccache and distcc ({describe(kinds)}). CCACHE_PREFIX=distcc is needed for "
                 f"the first and would make distcc run distcc in the second. Reconfigure the build dir "
                 f"so they all use the same launcher.")

    for path in sorted(distcc_paths):
        if not resolve_program(path):
            sys.exit(f"[distcc_build] ERROR: the build dir's compiler launcher {path} is not an "
                     f"executable on this machine.")

    if not kinds["ccache"]:
        return None
    if not shutil.which("ccache"):
        sys.exit("[distcc_build] ERROR: the build dir runs every compile through ccache, which is not on "
                 "PATH. Install ccache, or reconfigure the build dir without it.")
    if not local_distcc:
        sys.exit("[distcc_build] ERROR: distcc is not on this machine's PATH. ccache runs it through "
                 "CCACHE_PREFIX, so it must be installed locally too, not only on the remote host.")
    return local_distcc


def main():
    args = parse_args()

    if not args.build_dir.is_dir():
        sys.exit(f"[distcc_build] ERROR: build dir {args.build_dir} does not exist.")

    remote_jobs = args.remote_jobs
    if remote_jobs is None:
        if args.skip_preflight:
            sys.exit("[distcc_build] ERROR: --remote-jobs is required when --skip-preflight is "
                     "set (otherwise there's no way to size it without asking the remote host).")
        n = remote_nproc(args)
        if n is None:
            sys.exit(f"[distcc_build] ERROR: could not determine {args.host}'s core count. "
                     f"Pass --remote-jobs explicitly to skip this check.")
        remote_jobs = n
        print(f"[distcc_build] {args.host} reports {remote_jobs} cores -- using all of them "
              f"(--remote-jobs).")

    local_jobs = args.local_jobs
    if local_jobs is None:
        local_nproc = os.cpu_count() or 2
        local_jobs = max(1, local_nproc // 2)
        print(f"[distcc_build] Capping local CPU use to {local_jobs} core(s) -- half of this "
              f"machine's {local_nproc} (--local-jobs to override).")
    if local_jobs < 1:
        sys.exit("[distcc_build] ERROR: --local-jobs must be >= 1.")
    if not shutil.which("taskset"):
        sys.exit("[distcc_build] ERROR: --local-jobs requires `taskset` (util-linux) on PATH.")

    jobs = remote_jobs

    build_tool = detect_build_tool(args.build_dir)
    ccache_prefix = distcc_route(args, build_tool, jobs)

    if not args.skip_preflight:
        preflight(args)

    distcc_hosts = f"@{ssh_target(args)}/{remote_jobs}"

    cpu_range = f"0-{local_jobs - 1}"
    cmd = ["taskset", "-c", cpu_range, build_tool, f"-j{jobs}"] + args.targets
    print(f"[distcc_build] Confining the whole build to {local_jobs} local core(s) "
          f"(taskset -c {cpu_range}).")

    env = os.environ.copy()
    env["DISTCC_HOSTS"] = distcc_hosts
    if ccache_prefix:
        env["CCACHE_PREFIX"] = ccache_prefix
    else:
        # A distcc launcher plus CCACHE_PREFIX=distcc would make distcc run distcc.
        env.pop("CCACHE_PREFIX", None)
    # By default distcc compiles a job locally when it can't reach the remote host. With
    # -j sized for the remote host, an unreachable host would then run every job here.
    env.setdefault("DISTCC_FALLBACK", "0")
    if args.verbose:
        env["DISTCC_VERBOSE"] = "1"

    print(f"[distcc_build] DISTCC_HOSTS={distcc_hosts}")
    if ccache_prefix:
        print(f"[distcc_build] CCACHE_PREFIX={ccache_prefix}")
    print(f"[distcc_build] DISTCC_FALLBACK={env['DISTCC_FALLBACK']}")
    print(f"[distcc_build] Running: {' '.join(cmd)}  (cwd={args.build_dir})")

    if args.dry_run:
        print("[distcc_build] --dry-run: not actually building.")
        return 0

    # Print the settings above before the build's own output, also when stdout is a pipe or a file.
    sys.stdout.flush()
    result = subprocess.run(cmd, cwd=args.build_dir, env=env)
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
