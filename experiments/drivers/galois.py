import os
import shlex
import subprocess
import sys
from collections import Counter
from pathlib import Path

import click

APPS = Path(__file__).resolve().parent / "apps" / "galois"
BUILD = Path(__file__).resolve().parent / "build" / "galois"
CMAKE_FLAGS = [
    "-DCMAKE_BUILD_TYPE=Release",
]


def execute(cmd: list[str], env: dict[str, str] | None = None) -> int:
    env = env or {}
    click.echo(shlex.join([*(f"{k}={v}" for k, v in env.items()), *cmd]), err=True)
    return subprocess.run(cmd, env={**os.environ, **env}).returncode


def mpirun(np_: int, hosts: str | None = None) -> list[str]:
    if hosts:
        names = hosts.split(",")
        return [
            "mpirun", "-n",
            str(len(names)), "-H", ",".join(f"{h}:{k}" for h, k in Counter(names).items()),
            "--bind-to", "none", "-x", "GALOIS_DO_NOT_BIND_THREADS", "numactl", "-i", "all"
        ]
    if np_ == 1:
        return ["mpirun", "-n", "1", "--bind-to", "none", "numactl", "-i", "all"]
    return ["mpirun", "-n", str(np_), "--map-by", "socket", "--bind-to", "socket"]


@click.group()
def main() -> None:
    """Build and run D-Galois apps under Open MPI."""


@main.command()
@click.argument("app")
def build(app: str) -> None:
    """Configure apps/galois, which builds external/Galois with distributed support, and
    build its CMake target APP into build/galois/APP."""
    code = execute(["cmake", "-S", str(APPS), "-B", str(BUILD), *CMAKE_FLAGS])
    if code:
        sys.exit(code)
    sys.exit(execute(["cmake", "--build", str(BUILD), "--target", app, "--parallel"]))


@main.command()
@click.argument("app")
@click.argument("graph", type=click.Path(exists=True, dir_okay=False))
@click.argument("extra", nargs=-1, type=click.UNPROCESSED)
@click.option("-n", "--np", "np_", type=int, default=1, help="Number of MPI processes.")
@click.option("-t", "--threads", type=int, default=1, help="Threads per process.")
@click.option("-r", "--rounds", type=int, default=3, help="Timed rounds after the warm-up.")
@click.option("--hosts", default=None, help="Comma-separated hosts, one rank on each.")
def run(app: str, graph: str, extra: tuple[str, ...], np_: int, threads: int, rounds: int,
        hosts: str | None) -> None:
    """Run APP on GRAPH, a symmetric graph in Galois's .gr format, under mpirun,
    passing EXTRA (after --) on to APP.

    APP prints load_s, then one untimed warm-up and a "round r seconds" line
    per timed round, then its result, on rank 0.

    -n 1 runs one unbound rank with memory interleaved across sockets
    (numactl -i all); larger -n binds one rank per socket. --hosts runs one rank per
    host (a host named k times gets k), each placed as with -n 1.
    """
    if hosts and np_ != 1:
        raise click.ClickException("--hosts sets the number of ranks; leave out -n")
    binary = BUILD / app
    if not binary.exists():
        raise click.ClickException(f"{binary} not found; run `build {app}` first")
    cmd = [
        *mpirun(np_, hosts),
        str(binary),
        graph,
        "-symmetricGraph",
        "-t",
        str(threads),
        "-runs",
        str(rounds),
        *extra,
    ]
    sys.exit(execute(cmd, {"GALOIS_DO_NOT_BIND_THREADS": "1"}))


@main.command("run-shm")
@click.argument("app")
@click.argument("graph", type=click.Path(exists=True, dir_okay=False))
@click.argument("algo", type=click.Choice(["Afforest", "LabelProp"]))
@click.option("-t", "--threads", type=int, default=1, help="Threads.")
@click.option("-r", "--rounds", type=int, default=3, help="Timed rounds after the warm-up.")
def run_shm(app: str, graph: str, algo: str, threads: int, rounds: int) -> None:
    """Run shared-memory APP with ALGO on GRAPH, a symmetric graph in Galois's .gr format.

    Runs one unbound process with memory interleaved across sockets, matching `run -n 1`.
    """
    binary = BUILD / app
    if not binary.exists():
        raise click.ClickException(f"{binary} not found; run `build {app}` first")
    cmd = [
        "numactl",
        "-i",
        "all",
        str(binary),
        graph,
        "-symmetricGraph",
        f"-algo={algo}",
        "-t",
        str(threads),
        "-runs",
        str(rounds),
    ]
    sys.exit(execute(cmd, {"GALOIS_DO_NOT_BIND_THREADS": "1"}))


if __name__ == "__main__":
    main()
