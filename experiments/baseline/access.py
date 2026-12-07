import shlex
import subprocess
import sys
from pathlib import Path

import click

SRC = Path(__file__).resolve().parents[2] / "src"
BUILD = Path(__file__).resolve().parent / "build" / "access"
CMAKE_FLAGS = [
    "-DCMAKE_BUILD_TYPE=Release",
]
STRATEGIES = ["local", "delegation", "direct"]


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


@main.command()
@click.argument("app")
@click.argument("graph", type=click.Path(exists=True, dir_okay=False))
@click.option("-s", "--strategy", type=click.Choice(STRATEGIES), default="local")
@click.option("-n", "--ranks", type=int, default=1,
              help="MPI ranks, for strategies other than local.")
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
) -> None:
    """Run APP on GRAPH, a symmetric GBBS binary graph (convert.py gbbs).

    APP prints load_s, a "round r seconds" line per timed round (after an untimed
    warm-up), then its result. Memory interleaved (numactl -i all). MPI strategies:
    RANKS ranks under mpirun, one per core; ranks on a machine share array memory.
    """
    binary = BUILD / f"{app}_{strategy}"
    if not binary.exists():
        raise click.ClickException(f"{binary} not found; run `build {app} -s {strategy}` first")
    if strategy == "local" and (ranks != 1 or ranks_per_machine):
        raise click.ClickException("the local strategy runs on one rank")
    launch = [] if strategy == "local" else ["mpirun", "--bind-to", "core", "-n", str(ranks)]
    if ranks_per_machine:
        launch += ["-x", f"ACCESS_RANKS_PER_MACHINE={ranks_per_machine}"]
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
        graph,
    ]
    sys.exit(execute(cmd))


if __name__ == "__main__":
    main()
