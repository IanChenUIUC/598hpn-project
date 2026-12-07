import os
import shlex
import subprocess
import sys
from collections import Counter
from pathlib import Path

import click

SRC = Path(__file__).resolve().parents[2] / "src"
BUILD = Path(__file__).resolve().parent / "build" / "access"
CMAKE_FLAGS = [
    "-DCMAKE_BUILD_TYPE=Release",
]
STRATEGIES = ["local", "delegation", "direct"]
# edge_map settings (src/edge_map.h), passed on to every rank when set
EDGE_MAP_VARS = ["EDGE_MAP_MODE", "EDGE_MAP_GRAIN_VERTICES"]


def execute(cmd: list[str]) -> int:
    click.echo(shlex.join(cmd), err=True)
    return subprocess.run(cmd).returncode


@click.group()
def main() -> None:
    """Build and run apps of the remote-access library in src/."""


@main.command()
@click.argument("app")
@click.option("-s", "--strategy", type=click.Choice(STRATEGIES), default="local")
def build(app: str, strategy: str) -> None:
    """Configure src/ and build its CMake target APP_STRATEGY into build/access/."""
    code = execute(["cmake", "-S", str(SRC), "-B", str(BUILD), *CMAKE_FLAGS])
    if code:
        sys.exit(code)
    sys.exit(
        execute(["cmake", "--build",
                 str(BUILD), "--target", f"{app}_{strategy}", "--parallel"]))


def host_list(hosts: str, ranks: int) -> list[str]:
    """mpirun -H giving each of the comma-separated HOSTS an equal share of RANKS; a
    host named k times gets k shares."""
    names = hosts.split(",")
    if ranks % len(names):
        raise click.ClickException(f"{ranks} ranks do not split evenly over {len(names)} hosts")
    per = ranks // len(names)
    return ["-H", ",".join(f"{h}:{k * per}" for h, k in Counter(names).items())]


@main.command()
@click.argument("app")
@click.argument("graph", type=click.Path(exists=True, dir_okay=False))
@click.argument("extra", nargs=-1, type=click.UNPROCESSED)
@click.option("-s", "--strategy", type=click.Choice(STRATEGIES), default="local")
@click.option("-n", "--ranks", type=int, default=1,
              help="MPI ranks, for strategies other than local.")
@click.option("--hosts", default=None,
              help="Comma-separated hosts sharing the ranks equally; default: this one.")
@click.option(
    "-m",
    "--ranks-per-machine",
    type=int,
    default=0,
    help="Ranks per pretend machine, for testing on one; 0 groups by real machine.",
)
@click.option("-t", "--threads", type=int, default=0,
              help="Workers; 0 uses all cores. MPI strategies: 1 per rank.")
@click.option("-k", "--runners", type=int, default=1, help="Runner tasks per worker.")
@click.option("-r", "--rounds", type=int, default=3, help="Timed rounds after the warm-up.")
@click.option("--src", "source", type=int, default=None,
              help="Source vertex, for apps that take one.")
def run(
    app: str,
    graph: str,
    strategy: str,
    ranks: int,
    ranks_per_machine: int,
    threads: int,
    runners: int,
    rounds: int,
    source: int | None,
    hosts: str | None,
    extra: tuple[str, ...],
) -> None:
    """Run APP on GRAPH, a symmetric GBBS binary graph (convert.py gbbs), passing
    EXTRA (after --) on to APP.

    APP prints load_s, a "round r seconds" line per timed round (after an untimed
    warm-up), then its result. Memory interleaved (numactl -i all). MPI strategies:
    RANKS ranks under mpirun, one per core; ranks on a machine share array memory.
    """
    binary = BUILD / f"{app}_{strategy}"
    if not binary.exists():
        raise click.ClickException(f"{binary} not found; run `build {app} -s {strategy}` first")
    if strategy == "local" and (ranks != 1 or ranks_per_machine or hosts):
        raise click.ClickException("the local strategy runs on one rank")
    launch = [] if strategy == "local" else ["mpirun", "--bind-to", "core", "-n", str(ranks)]
    if hosts:
        launch += host_list(hosts, ranks)
    if ranks_per_machine:
        launch += ["-x", f"ACCESS_RANKS_PER_MACHINE={ranks_per_machine}"]
    if launch:
        launch += [x for var in EDGE_MAP_VARS if var in os.environ for x in ("-x", var)]
    cmd = [
        *launch,
        "numactl",
        "-i",
        "all",
        str(binary),
        "-rounds",
        str(rounds),
        *([] if source is None else ["-src", str(source)]),
        "-t",
        str(threads),
        "-k",
        str(runners),
        *extra,
        graph,
    ]
    sys.exit(execute(cmd))


if __name__ == "__main__":
    main()
