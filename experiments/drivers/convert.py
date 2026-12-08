import array
import shlex
import subprocess
import sys
from pathlib import Path

import click
import format_conversion.format as fmt
import numpy as np
import pyarrow as pa
import pyarrow.csv as pacsv
import pyarrow.parquet as pq

BUILD_NODELIST = (
    Path(__file__).resolve().parents[2]
    / "external"
    / "format-conversion"
    / "scripts"
    / "build_nodelist.py"
)


def execute(cmd: list[str]) -> int:
    click.echo(shlex.join(cmd), err=True)
    return subprocess.run(cmd).returncode


def read_csr(prefix: str) -> tuple[np.ndarray, np.ndarray]:
    indptr = pq.read_table(f"{prefix}.indptr.parquet").column("indptr").to_numpy()
    indices = pq.read_table(f"{prefix}.indices.parquet").column("indices").to_numpy()
    return indptr.astype(np.uint64, copy=False), indices.astype(np.uint32, copy=False)


@click.group()
def main() -> None:
    """Convert a SNAP edge list into a CSR, and the CSR into each system's input format."""


@main.command()
@click.argument("snap", type=click.Path(exists=True, dir_okay=False))
@click.argument("out")
@click.option("-t", "--threads", type=int, default=1, help="Threads for the CSR build.")
def csr(snap: str, out: str, threads: int) -> None:
    """Convert SNAP, a gzipped SNAP edge list, into OUT.nodes.csv, OUT.indptr.parquet
    and OUT.indices.parquet: undirected, without self loops, with vertex i being line
    i of the node list.

    The edge list is decompressed to OUT.tsv while converting.
    """
    tsv, nodes = Path(f"{out}.tsv"), Path(f"{out}.nodes.csv")
    tsv.parent.mkdir(parents=True, exist_ok=True)
    click.echo(f"gzip -dc {snap} > {tsv}", err=True)
    with tsv.open("wb") as f:
        subprocess.run(["gzip", "-dc", snap], stdout=f, check=True)
    try:
        code = execute(
            [
                sys.executable,
                str(BUILD_NODELIST),
                str(tsv),
                str(nodes),
                "--sep",
                "\t",
                "--no-header",
                "--comment",
                "#",
            ]
        )
        if code:
            sys.exit(code)
        click.echo(f"{tsv} > {out}.indptr.parquet {out}.indices.parquet", err=True)
        fmt.convert(
            fmt.GraphDescriptor(str(tsv), fmt.CsvEdgelist.Read(sep="\t", skip_rows=0)),
            fmt.GraphDescriptor(out, fmt.CsrParquet.Write()),
            nodes=fmt.NodeDescriptor(str(nodes), fmt.Nodelist.Csv(skip_rows=1)),
            num_threads=threads,
            sort_neighbors=True,
        )
    finally:
        tsv.unlink()


def read_gt(path: str) -> tuple[np.ndarray, np.ndarray]:
    """Out-degrees and concatenated out-neighbor lists of the graph in PATH, a
    zstd-compressed graph-tool .gt file (format version 1 or 2, little-endian)."""
    data = pa.input_stream(path, compression="zstd").read()
    if data[:6] != b"\xe2\x9b\xbe gt" or data[6] not in (1, 2) or data[7] != 0:
        raise click.ClickException(f"{path}: not a little-endian .gt file of version 1 or 2")
    pos = 16 + int.from_bytes(data[8:16], "little") + 1  # past the comment and directed flag
    n = int.from_bytes(data[pos:pos + 8], "little")
    pos += 8
    width = next(w for w in (1, 2, 4, 8) if n < 1 << (8 * w))
    # each vertex: uint64 count, then count neighbors of `width` bytes
    counts = array.array("q")
    starts = array.array("q")
    for _ in range(n):
        count = int.from_bytes(data[pos:pos + 8], "little")
        counts.append(count)
        starts.append(pos)
        pos += 8 + width * count
    degrees = np.frombuffer(counts, dtype=np.int64)
    if n == 0:
        return degrees, np.empty(0, dtype=np.uint64)
    first = starts[0]
    words = np.frombuffer(data, dtype=f"<u{width}", count=(pos - first) // width, offset=first)
    keep = np.ones(len(words), dtype=bool)
    heads = (np.frombuffer(starts, dtype=np.int64) - first) // width
    for k in range(8 // width):
        keep[heads + k] = False
    return degrees, words[keep]


@main.command()
@click.argument("graph", type=click.Path(exists=True, dir_okay=False))
@click.argument("out")
@click.option("-t", "--threads", type=int, default=1, help="Threads for the CSR build.")
def gt(graph: str, out: str, threads: int) -> None:
    """Convert GRAPH, a graph-tool .gt.zst file (e.g. from Netzschleuder), into the
    same OUT.nodes.csv, OUT.indptr.parquet and OUT.indices.parquet as csr does, but
    with parallel edges merged: a simple undirected graph, as a symmetric CSR.

    The edge list is written to OUT.edges.parquet while converting.
    """
    edges, nodes = Path(f"{out}.edges.parquet"), Path(f"{out}.nodes.csv")
    edges.parent.mkdir(parents=True, exist_ok=True)
    click.echo(f"{graph} > {edges} {nodes}", err=True)
    degrees, neighbors = read_gt(graph)
    n = len(degrees)
    ids = np.uint32 if n < 1 << 32 else np.uint64
    seen = degrees > 0
    seen[neighbors] = True
    pacsv.write_csv(pa.table({"node_id": np.flatnonzero(seen).astype(ids)}), nodes)
    offsets = np.concatenate((np.zeros(1, dtype=np.int64), np.cumsum(degrees)))
    schema = pa.schema([("source", pa.from_numpy_dtype(ids)), ("target", pa.from_numpy_dtype(ids))])
    try:
        with pq.ParquetWriter(edges, schema) as writer:
            for v in range(0, n, 1 << 22):
                w = min(n, v + (1 << 22))
                writer.write_table(
                    pa.table(
                        {
                            "source": np.repeat(np.arange(v, w, dtype=ids), degrees[v:w]),
                            "target": neighbors[offsets[v]:offsets[w]].astype(ids),
                        },
                        schema=schema,
                    ))
        del neighbors
        click.echo(f"{edges} > {out}.indptr.parquet {out}.indices.parquet", err=True)
        fmt.convert(
            fmt.GraphDescriptor(str(edges), fmt.EdgelistParquet.Read()),
            fmt.GraphDescriptor(out, fmt.CsrParquet.Write()),
            nodes=fmt.NodeDescriptor(str(nodes), fmt.Nodelist.Csv(skip_rows=1)),
            num_threads=threads,
            sort_neighbors=True,
        )
    finally:
        edges.unlink(missing_ok=True)
    click.echo(f"merging parallel edges in {out}.indptr.parquet {out}.indices.parquet",
               err=True)
    merge_parallel_edges(out)


def merge_parallel_edges(prefix: str, block: int = 1 << 26) -> None:
    """Rewrite the CSR at PREFIX, whose rows are sorted, keeping one of each run of
    equal neighbors. Reads the indices in blocks."""
    indptr_path = Path(f"{prefix}.indptr.parquet")
    indices_path = Path(f"{prefix}.indices.parquet")
    merged_path = Path(f"{prefix}.indices.merged.parquet")
    indptr_table = pq.read_table(indptr_path)
    indptr = indptr_table.column("indptr").to_numpy().astype(np.int64)
    degrees = np.zeros(len(indptr) - 1, dtype=np.int64)
    source = pq.ParquetFile(indices_path)
    offset, last = 0, None
    with pq.ParquetWriter(merged_path, source.schema_arrow) as writer:
        for batch in source.iter_batches(batch_size=block, columns=["indices"]):
            block = batch.column(0).to_numpy()
            keep = np.empty(len(block), dtype=bool)
            keep[0] = last is None or block[0] != last
            keep[1:] = block[1:] != block[:-1]
            # the first neighbor of each row is kept even if it equals the last of
            # the row before
            starts = indptr[np.searchsorted(indptr, offset):np.searchsorted(
                indptr, offset + len(block))]
            keep[starts - offset] = True
            rows = np.searchsorted(indptr, offset + np.flatnonzero(keep), side="right") - 1
            row, count = np.unique(rows, return_counts=True)
            degrees[row] += count
            writer.write_table(pa.table({"indices": block[keep]}, schema=source.schema_arrow))
            offset, last = offset + len(block), block[-1]
    merged = np.concatenate((np.zeros(1, dtype=np.int64), np.cumsum(degrees)))
    pq.write_table(
        pa.table({"indptr": pa.array(merged).cast(indptr_table.schema.field("indptr").type)},
                 schema=indptr_table.schema),
        indptr_path,
    )
    merged_path.replace(indices_path)


@main.command()
@click.argument("csr_")
@click.argument("out")
def ligra(csr_: str, out: str) -> None:
    """Write OUT.config, OUT.adj and OUT.idx from the CSR at prefix CSR_: Ligra's binary
    format, read with -b by a build with -DLONG."""
    Path(out).parent.mkdir(parents=True, exist_ok=True)
    indptr, indices = read_csr(csr_)
    Path(f"{out}.config").write_text(f"{len(indptr) - 1}\n")
    indices.tofile(f"{out}.adj")
    indptr[:-1].astype(np.int64).tofile(f"{out}.idx")


@main.command()
@click.argument("csr_")
@click.argument("out")
def galois(csr_: str, out: str) -> None:
    """Write OUT.sgr from the CSR at prefix CSR_: Galois's version 1 .gr format with no
    edge data."""
    Path(out).parent.mkdir(parents=True, exist_ok=True)
    indptr, indices = read_csr(csr_)
    n, m = len(indptr) - 1, len(indices)
    with open(f"{out}.sgr", "wb") as f:
        np.array([1, 0, n, m], dtype=np.uint64).tofile(f)
        indptr[1:].tofile(f)
        indices.tofile(f)
        if m % 2:
            f.write(b"\0" * 4)


@main.command()
@click.argument("csr_")
@click.argument("out")
def gbbs(csr_: str, out: str) -> None:
    """Write OUT.bin from the CSR at prefix CSR_: GBBS's binary format, read with -b by
    a build with -DGBBSLONG."""
    Path(out).parent.mkdir(parents=True, exist_ok=True)
    indptr, indices = read_csr(csr_)
    n, m = len(indptr) - 1, len(indices)
    with open(f"{out}.bin", "wb") as f:
        np.array([n, m, 0], dtype=np.int64).tofile(f)
        indptr.tofile(f)
        indices.tofile(f)


@main.command()
@click.argument("csr_")
@click.argument("out")
@click.option("-t", "--threads", type=int, default=1, help="Threads for writing OUT.e.")
def grape(csr_: str, out: str, threads: int) -> None:
    """Write OUT.v, one vertex id per line, and OUT.e, each undirected edge once as
    "u v", from the CSR at prefix CSR_."""
    Path(out).parent.mkdir(parents=True, exist_ok=True)
    indptr = pq.read_table(f"{csr_}.indptr.parquet").column("indptr")
    np.savetxt(f"{out}.v", np.arange(len(indptr) - 1), fmt="%d")
    fmt.convert(
        fmt.GraphDescriptor(f"{csr_}.indices.parquet", fmt.CsrParquet.Read()),
        fmt.GraphDescriptor(out, fmt.CsvEdgelist.Write(sep=" ", header=False)),
        num_threads=threads,
    )
    Path(f"{out}.csv").rename(f"{out}.e")


if __name__ == "__main__":
    main()
