"""Field descriptions shared by the profile editor and the command line.

One list of what a profile has, what type it is, and what it means; the screen
builds widgets from it and the CLI builds `key=value` parsing from it, so the
two cannot drift.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any


@dataclass(frozen=True)
class FieldSpec:
    key: str                       # dotted for nested values ("slurm.partition")
    label: str
    kind: str                      # text|int|float|bool|choice|int_list|str_list
    help: str = ""
    choices: tuple[str, ...] = ()
    optional: bool = False
    section: str = "run"
    example: str = ""              # shown in the empty box
    none_choice: str = ""          # the choice that means "leave it unset"
    local_choices: tuple[str, ...] = ()  # offered too under launcher=local

    @property
    def path(self) -> list[str]:
        return self.key.split(".")

    def choices_under(self, launcher: str) -> tuple[str, ...]:
        """What the field offers while this launcher is selected."""
        if launcher == "local":
            return self.choices + self.local_choices
        return self.choices


PROFILE_FIELDS: list[FieldSpec] = [
    FieldSpec("launcher", "launcher", "choice",
              "how ranks are started",
              choices=("local", "ssh", "slurm", "flux")),
    FieldSpec("workers", "workers / node", "int",
              "compute threads per rank", example="15"),
    FieldSpec("progress", "progress / node", "int",
              "network-progress threads per rank", example="1"),
    FieldSpec("repeats", "repeats", "int", "runs per cell", example="1"),
    FieldSpec("cell_timeout_s", "cell timeout (s)", "int",
              "wall budget per cell unless the application overrides it",
              example="300"),
    FieldSpec("build_jobs", "build jobs", "int",
              "compiles a local build runs at once (empty = ninja sizes "
              "itself to the machine); a host short of memory caps it",
              example="4", optional=True),
    FieldSpec("cxl_include_dir", "cxl include dir", "text",
              "device SDK include dir (absolute); all cxl paths or none",
              example="/path/to/include", optional=True, section="run"),
    FieldSpec("cxl_rapid_lib_dir", "cxl SDK lib dir", "text",
              "device SDK library dir (absolute)",
              example="/path/to/lib", optional=True, section="run"),
    FieldSpec("cxl_lib_include_dir", "cxl glue include dir", "text",
              "device glue library's installed headers (absolute)",
              example="/path/to/glue/include", optional=True,
              section="run"),
    FieldSpec("cxl_library", "cxl library", "text",
              "device glue library file (absolute)",
              example="/path/to/libglue.so", optional=True,
              section="run"),
    FieldSpec("cxl_launch_wrapper", "cxl launch wrapper", "text",
              "site launch wrapper the whole launch runs under (absolute)",
              example="/path/to/run.py", optional=True, section="run"),

    FieldSpec("provider", "provider", "choice",
              "data plane: tcp anywhere, verbs;ofi_rxm on InfiniBand (one "
              "unit — the runtime needs RDM endpoints, which verbs offers "
              "only through the rxm layer, so bare verbs never matches), "
              "cxi on HPE Slingshot (native RDM, named bare — the runtime "
              "commits its cxi adaptations only when asked, so auto never "
              "picks it), shm between the ranks of a local run (shared "
              "memory, no cluster's figures). auto lets the runtime pick, "
              "which prefers tcp",
              choices=("auto", "tcp", "verbs;ofi_rxm", "cxi"),
              local_choices=("shm",),
              none_choice="auto",
              optional=True, section="transport"),
    FieldSpec("net_interface", "interface", "text",
              "binds the source address to this interface's IPv4 address. "
              "tcp: e.g. ib0 to run over IPoIB when the default route points "
              "at the management network. verbs: connections are resolved "
              "over it and every rank's address is IPv4; empty pins verbs to "
              "its native address format instead, which needs no IP "
              "interface. cxi: the fabric ignores it. The bootstrap mesh "
              "rides this interface under every provider, cxi included. "
              "Naming one with no IPv4 address is fatal rather than a silent "
              "fallback",
              optional=True, section="transport"),
    FieldSpec("fabric_domain", "fabric domain", "text",
              "RDMA providers: pins one NIC on a multi-rail host, named "
              "after the device rather than an interface — mlx5_0 on verbs, "
              "cxi0..cxiN on Slingshot. Empty takes the provider's first "
              "domain",
              optional=True, section="transport"),
    FieldSpec("route_table_size", "route table (2^N windows)", "int",
              "log2 of the windows (8 slots x 64 B) in each route table's "
              "first segment, 1..31: a rank keeps as many tables as worker "
              "and progress threads, 2^(N+9) bytes each (16 = 32 MiB), mapped "
              "without reserve, doubling on growth",
              example="16", section="transport"),
    FieldSpec("regpool_slab_mb", "regpool slab (MB)", "int",
              "registered-memory pool floor the fabric draws payload buffers "
              "from (empty = the runtime's own default)",
              example="64", optional=True, section="transport"),
    FieldSpec("stack_size_mb", "worker stack (MB)", "int",
              "stack every worker thread gets, in every runtime the campaign "
              "measures. A runtime whose message handling recurses on the "
              "worker stack is bounded by this, so the platform default "
              "measures the default rather than the runtime; one value for "
              "all of them keeps a difference between them a difference in "
              "the runtimes. Reserved, not committed, so it costs address "
              "space until a recursion descends",
              example="256", section="run"),
    FieldSpec("ports", "port", "int",
              "the port every rank listens on. Locked for a local run, whose "
              "spawner claims a block of ports itself",
              example="25000", optional=True, section="transport"),

    FieldSpec("ssh.budget", "node budget", "int",
              "nodes available over ssh; must be >= the widest node count, "
              "and hosts must name exactly this many",
              example="4", optional=True, section="ssh"),
    FieldSpec("ssh.hosts", "hosts", "str_list",
              "one hostname or address per node, in rank order — exactly "
              "'node budget' of them",
              example="n01,n02,n03,n04", optional=True, section="ssh"),

    FieldSpec("pin", "pin threads", "bool",
              "bind each thread to one core instead of letting the OS move "
              "it; off makes timings noisier but tolerates a shared machine",
              section="flags"),
    FieldSpec("core_dump", "core dumps", "bool",
              "let a crashing rank write a core file for post-mortem "
              "debugging, at the cost of disk on a bad run", section="flags"),
    FieldSpec("rusage_witness", "rusage witness", "bool",
              "wrap every rank in `/usr/bin/time -v` to record peak resident "
              "set and minor faults beside the runtime's own stamp; a node "
              "without the binary runs unwrapped", section="flags"),

    FieldSpec("slurm.partition", "partition", "text",
              "which set of nodes the cells run on — clusters group their "
              "nodes into partitions with their own hardware and time limits "
              "(empty = the cluster's default)",
              example="pbatch", optional=True, section="slurm"),
    FieldSpec("slurm.build_partition", "build partition", "text",
              "where build work runs, when that differs from the cells — "
              "a debug partition takes a small compile job sooner "
              "(empty = same as partition)",
              example="pdebug", optional=True, section="slurm"),
    FieldSpec("slurm.build_cpus", "build cpus", "int",
              "cpus the build job asks for — small enough to slot into any "
              "gap in the queue, and ninja is sized to match (empty = 8)",
              example="8", optional=True, section="slurm"),
    FieldSpec("slurm.account", "account", "text",
              "the project the node-hours are charged to, for users who "
              "belong to more than one (empty = the default account)",
              example="proj123", optional=True, section="slurm"),
    FieldSpec("slurm.qos", "qos", "text",
              "quality-of-service policy: the priority and resource limits "
              "the jobs run under (empty = the default QoS)",
              example="normal", optional=True, section="slurm"),
    FieldSpec("slurm.max_queued", "max queued jobs", "int",
              "the most jobs of one campaign in the queue at a time, pending "
              "or running; the rest are submitted as these end. For a site "
              "that caps a user's submitted jobs. The submitter must then "
              "stay alive, or be continued with --resume, until the last "
              "cell is out (empty = submit everything up front)",
              example="5000", optional=True, section="slurm"),
    FieldSpec("slurm.mpi", "srun --mpi", "text",
              "srun's MPI plugin for the reference cells (pmi2/pmix), for a "
              "site whose default cannot form the MPI world — a failure that "
              "is otherwise silent, each rank succeeding alone "
              "(empty = the site default)",
              example="pmix", optional=True, section="slurm"),
    FieldSpec("slurm.extra_sbatch", "extra sbatch args", "str_list",
              "further arguments every job's sbatch line carries",
              example="--exclude=n17", optional=True, section="slurm"),
    FieldSpec("slurm.poll_interval_s", "poll interval (s)", "float",
              "how often a submitted job's state is checked; longer is "
              "gentler on a busy controller",
              example="10", optional=True, section="slurm"),

    FieldSpec("flux.queue", "queue", "text",
              "which queue the cells run in — Flux clusters group their "
              "nodes into named queues with their own limits "
              "(empty = the cluster's default)",
              example="pbatch", optional=True, section="flux"),
    FieldSpec("flux.build_queue", "build queue", "text",
              "where build work runs, when that differs from the cells — "
              "beware short debug-queue time caps: a full build killed "
              "mid-link wasted the wait (empty = same as queue)",
              example="", optional=True, section="flux"),
    FieldSpec("flux.build_cpus", "build cpus", "int",
              "cpus the build job asks for — small enough to slot into any "
              "gap in the queue, and ninja is sized to match (empty = 8)",
              example="16", optional=True, section="flux"),
    FieldSpec("flux.build_time", "build time limit", "text",
              "time limit for the build job, minutes or with units (30m, "
              "2h); empty inherits the queue default",
              example="30m", optional=True, section="flux"),
    FieldSpec("flux.bank", "bank", "text",
              "the accounting bank the node-hours are charged to — some "
              "sites refuse jobs without one (empty = the default bank)",
              example="guests", optional=True, section="flux"),
    FieldSpec("flux.pmi", "pmi services", "text",
              "shell PMI service list for the reference cells (-o pmi=...); "
              "empty relies on the site default. Set it when that default "
              "cannot form the MPI world — that failure is otherwise "
              "SILENT: each rank runs a size-1 world alone",
              example="cray-pals,simple", optional=True, section="flux"),
    FieldSpec("flux.mpibind", "site runs mpibind", "bool",
              "the site loads the mpibind plugin, so every run line "
              "disables it (-o mpibind=off) — the envelope and the "
              "runtimes' own pinning are the only affinity actors. Turn "
              "off only for an instance without the plugin, which may "
              "reject the unknown option name", section="flux"),
    FieldSpec("flux.extra_batch", "extra batch flags", "str_list",
              "verbatim extra flags for every flux batch submission, e.g. "
              "--requires=-host:badnode",
              example="", optional=True, section="flux"),
    FieldSpec("flux.extra_run", "extra run flags", "str_list",
              "verbatim extra flags for every inner flux run line",
              example="", optional=True, section="flux"),
    FieldSpec("flux.poll_interval_s", "poll interval (s)", "float",
              "how often a submitted job's state is checked; longer is "
              "gentler on a busy broker",
              example="10", optional=True, section="flux"),
]

SECTIONS = [
    ("run", "Run shape"),
    ("transport", "Transport"),
    ("flags", "Flags"),
    ("ssh", "SSH"),
    ("slurm", "Slurm"),
    ("flux", "Flux"),
]

# Sections that only apply to one launcher, and which one.
LAUNCHER_SECTIONS = {"ssh": "ssh", "slurm": "slurm", "flux": "flux"}

# Node counts are edited as toggles on the screen rather than as a text box,
# but the command line still needs a name for them.
NODES_SPEC = FieldSpec("nodes", "node counts", "int_list",
                       "node counts this campaign runs, e.g. 1,2,4,8")

BY_KEY = {f.key: f for f in [*PROFILE_FIELDS, NODES_SPEC]}


def _get(data: dict, path: list[str]) -> Any:
    cur: Any = data
    for part in path:
        if not isinstance(cur, dict):
            return None
        cur = cur.get(part)
        if cur is None:
            return None
    return cur


def _set(data: dict, path: list[str], value: Any) -> None:
    cur = data
    for part in path[:-1]:
        cur = cur.setdefault(part, {})
    cur[path[-1]] = value


def to_text(spec: FieldSpec, value: Any) -> str:
    """Render one stored value for an input box."""
    if value is None:
        return spec.none_choice
    if isinstance(value, bool):
        return "true" if value else "false"
    if spec.kind in ("int_list", "str_list"):
        return ",".join(str(v) for v in value)
    return str(value)


def parse(spec: FieldSpec, text: str) -> Any:
    """Read one input box back, raising with the field's own name."""
    text = text.strip()
    if spec.none_choice and text == spec.none_choice:
        return None
    if not text:
        if spec.optional:
            return None
        raise ValueError(f"{spec.label} is required")
    try:
        if spec.kind == "int":
            return int(text)
        if spec.kind == "float":
            return float(text)
        if spec.kind == "int_list":
            return [int(p) for p in text.replace(" ", ",").split(",") if p]
        if spec.kind == "str_list":
            return [p for p in text.replace(" ", ",").split(",") if p]
    except ValueError as exc:
        raise ValueError(f"{spec.label}: {exc}") from None
    return text


def profile_to_values(profile) -> dict[str, Any]:
    """Stored profile -> one value per field key."""
    data = profile.model_dump(mode="json")
    out: dict[str, Any] = {"nodes": to_text(NODES_SPEC, data.get("nodes"))}
    for spec in PROFILE_FIELDS:
        value = _get(data, spec.path)
        out[spec.key] = value if spec.kind == "bool" else to_text(spec, value)
    return out


def values_to_profile_data(name: str, values: dict[str, Any]) -> dict:
    """Field values -> the dict a Profile is validated from.

    Slurm settings are only carried when that launcher is selected, so
    switching a profile to local does not leave a stale budget behind.
    """
    data: dict[str, Any] = {"name": name}
    launcher = values.get("launcher") or "local"
    if "nodes" in values:
        raw = values["nodes"]
        data["nodes"] = raw if isinstance(raw, list) else parse(NODES_SPEC, str(raw))
    for spec in PROFILE_FIELDS:
        if LAUNCHER_SECTIONS.get(spec.section, launcher) != launcher:
            continue
        # A local run's ranks share a machine and claim their own port block.
        if spec.key == "ports" and launcher == "local":
            continue
        raw = values.get(spec.key)
        value = raw if spec.kind == "bool" else parse(spec, str(raw or ""))
        if value is None:
            continue
        _set(data, spec.path, value)
    if launcher != "slurm":
        data["slurm"] = None
    if launcher != "flux":
        data["flux"] = None
    return data


def blank_values() -> dict[str, Any]:
    """A new profile's starting point: a single-node local run.

    Everything a Profile requires is present, because this is the one path
    that starts from nothing — a machine with no profiles yet has no
    ``--from`` to copy.
    """
    return {
        "launcher": "local",
        "nodes": [1],
        "workers": "4", "progress": "1",
        "repeats": "1", "cell_timeout_s": "300", "build_jobs": "",
        "stack_size_mb": "256",
        "provider": "", "net_interface": "", "route_table_size": "16",
        "regpool_slab_mb": "", "ports": "", "hosts": "",
        "pin": True, "core_dump": False, "rusage_witness": False,
        "slurm.partition": "", "slurm.build_partition": "", "slurm.build_cpus": "",
        "slurm.account": "", "slurm.qos": "", "slurm.poll_interval_s": "",
        "slurm.max_queued": "", "slurm.mpi": "", "slurm.extra_sbatch": "",
        "flux.queue": "", "flux.build_queue": "", "flux.build_cpus": "",
        "flux.build_time": "", "flux.bank": "", "flux.pmi": "",
        "flux.mpibind": True, "flux.extra_batch": "", "flux.extra_run": "",
        "flux.poll_interval_s": "",
    }


def first_problem(exc: Exception) -> str:
    """The one thing to fix, rather than pydantic's whole report."""
    from pydantic import ValidationError

    if isinstance(exc, ValidationError):
        first = exc.errors()[0]
        where = ".".join(str(p) for p in first["loc"]) or "profile"
        return f"{where}: {first['msg'].removeprefix('Value error, ')}"
    return str(exc)
