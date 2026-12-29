# artsexp

Selection, build and run driver for ARTS experiments.

One tool holds what a campaign is made of — a node profile (the machine's
geometry and host facts), an experiment (the applications, their arguments,
and the coherence entries it runs by default, any of which a run may turn on
or off) and a counter set — compiles everything selected in a single pass,
runs the resulting cells, and votes a consensus on their result scalars.

## Install

The repository's `.venv` is uv-managed:

```bash
uv pip install -e "tools/artsexp[dev]"
```

Without uv:

```bash
python3 -m venv .venv && .venv/bin/pip install -r requirements.txt
.venv/bin/pip install -e "tools/artsexp[dev]"
```

The `dev` extra is what carries `pytest`; `requirements.txt` is compiled from
`pyproject.toml`'s base dependency set only (runtime dependencies), so
installing it alone leaves pytest absent from the venv.

`requirements.txt` at the repository root is generated from this package's
`pyproject.toml` (`uv pip compile tools/artsexp/pyproject.toml -o
requirements.txt`); regenerate it when a dependency changes.

Profiles are tracked with the tree, one per machine the experiment runs on
(`experiments/profiles/`); on a machine none of them describes, the screens
still open — on an unsaved single-node local profile; adjust it on the
Profile tab and Save writes the machine's first one. The same bootstrap
exists on the command line:

```bash
artsexp profile new <machine>     # single-node local defaults, opens $EDITOR
```

The build tree bootstraps the same way: a first real run configures the
experiment build (Release, benchmarks on, exactly the catalog sections the
campaign selects — its first build also compiles the vendored dependencies
those sections need, so it is long) and every later run reuses it.
Dry runs configure nothing, and an existing tree is only verified. The one
file a dry run may write in a tree is the stamp of its glob check
(`CMakeFiles/cmake.verify_globs`), when a globbed directory's listing changed
since the tree was generated, as the next build would. A
Debug or no-benchmark tree is somebody's deliberate configuration and is
reported, not replaced. Selecting an application is asking for a tree that
builds its section, as selecting a counter set is: a real run turns a
selected section's option on in a tree where it is off (a dry run prints
the `-DARTS_BUILD_<SECTION>=ON` it would pass) and never turns one off. Under a Slurm profile, every piece of build work —
the first configure, a counter reconfigure, the ninja pass — runs inside a
small job of its own rather than on the login node: one task, a few cpus,
nothing exclusive, so it slots into whatever gap the queue has.
A campaign on a tree configured for a processor other than x86-64 is refused
before anything is configured, because the benchmark tree is not built there.

## Use

```bash
artsexp                                  # the selection screens
artsexp plane                            # the configuration plane
artsexp apps -x paper-main               # the catalog, with each app's versions
artsexp profile list | show X | validate | fields
artsexp profile new junction2 --from junction   # copy, then $EDITOR
artsexp profile set junction2 workers=31 slurm.partition=pbatch
artsexp experiment list | show X | new Y --from X | edit Y
artsexp experiment set paper-main nqueens --args "12 4" --versions base,hinted
artsexp experiment entries paper-main arts_val_retain_owner,xsocr   # its default entries
artsexp config render -p alia -n 2    # inspect a rendered configuration
artsexp run -p alia -x paper-main --dry-run
artsexp run -p alia -x paper-main -e arts_val_retain_owner,arts_cdag_flush  # these entries only
artsexp run -p junction -x paper-main --detach
artsexp watch                             # live view of the latest campaign
artsexp watch 20260811-220547             # …or of a named one
artsexp report                            # reprint the latest summary

artsexp run -p alia -x paper-main --end-grace 60   # ARTS end grace, seconds

artsexp counters --set perf --enabled     # what a counter set turns on
artsexp counterset list | show X | render X
artsexp run -p alia -x paper-main -c census
```

### CXL device library

The plane's CXL entries (`arts_excl_purge_home_cxl_staged`,
`arts_excl_purge_home_cxl_direct` — the two residencies) link a CXL library, and
which one is a profile setting, never a campaign option or a guess. Five
fields name the device's own library; all five or none:

| field | meaning |
|---|---|
| `cxl_include_dir` | the device SDK's headers (absolute path; `ARTS_CXL_RAPID_INCLUDE_DIR`) |
| `cxl_rapid_lib_dir` | the device SDK's libraries (absolute path; `ARTS_CXL_RAPID_LIB_DIR`) |
| `cxl_lib_include_dir` | the glue library's installed headers (absolute path; `ARTS_CXL_LIB_INCLUDE_DIR`) |
| `cxl_library` | the glue library the runtime links against the device (absolute path; `ARTS_CXL_LIB`) |
| `cxl_launch_wrapper` | the site's launch wrapper every such cell's whole launch runs under (absolute path) |

- **None** — the vendored fake library, one host's shared memory standing in
  for the device, which the tree builds itself (`-DARTS_CXL_REAL=OFF`, all
  four cache paths cleared). This is every profile that names no path, so any
  profile can run the CXL entries on the fake; off `launcher: local` a
  campaign that runs one needs `nodes: [1]`, since the fake's region is one
  host's shared memory, and is refused by name otherwise (the profile itself
  still loads — the check is the campaign's).
- **All five** — the device library (`-DARTS_CXL_REAL=ON`,
  `-DARTS_CXL_RAPID_INCLUDE_DIR=<cxl_include_dir>`,
  `-DARTS_CXL_RAPID_LIB_DIR=<cxl_rapid_lib_dir>`,
  `-DARTS_CXL_LIB_INCLUDE_DIR=<cxl_lib_include_dir>`,
  `-DARTS_CXL_LIB=<cxl_library>`), under any launcher.
- **A subset** — refused when the profile loads, as is a relative path.
  Whether the paths exist is the configure's check (and, for the wrapper, the
  campaign's).

No shipped experiment lists a CXL entry: they are turned on per run (`-e`).
Every benchmark tree builds both variants; before building, a campaign that
runs a CXL entry compares the tree's cache (`ARTS_CXL_REAL` and the four
paths) with the profile and on any
difference reconfigures the tree with exactly the values above, printing the
cmake command; a new tree is configured with them from the start. If cmake
fails — the vendored library does not build, the device headers or library
are missing — the campaign stops with cmake's own error: there is no fallback
and no CXL cell is skipped for want of a library. A dry run prints the
command a real run would use and reconfigures nothing. The CXL entries are
benchmark variants carrying their own protocol and residency, so the tree's
own protocol is left as it is; `ARTS_USE_CXL` and `ARTS_CXL_RESIDENCY` are
validation-tree options artsexp never sets.

A device profile, as a sketch (the paths are placeholders):

```yaml
launcher: slurm
# ...
cxl_include_dir: /path/to/device-sdk/include
cxl_rapid_lib_dir: /path/to/device-sdk/lib
cxl_lib_include_dir: /path/to/glue/include
cxl_library: /path/to/glue/libarts_cxl_lib.so
cxl_launch_wrapper: /path/to/site/run.py
```

On the device library each CXL cell's launch is
`python3 <cxl_launch_wrapper> <command…>`, around the whole launch (the
`srun`/`flux run`/`mpirun` line or the local binary), never around one rank.
The wrapper is the site's, not the repository's; its contract is to set the
device's regions up, run the command it is given once, tear the regions
down, and exit with the command's status. A real (non-dry) campaign refuses
to start when the wrapper file does not exist; a dry run only renders its
path. On the fake nothing wraps, since the vendored library maps its own
region. That region is sized when the library loads, before any cfg is read,
so a fake cell's launch environment sets `ARTS_FAKE_CXL_REGION_SIZE` to the
tree's `ARTS_CXL_DB_ARENA_SIZE_BYTES` (the fake reports one device, so the
runtime maps one data-block arena of that size; the build's default is
5000000000) plus 128 MiB for the arena table, its lock and the library's own
header. The
region has one name and one address per host, so a host runs one fake
campaign at a time. The manifest records each cell's library (`cxl`) and its
region size. Every CXL cell's launch environment sets `ARTS_FLUSH_LOG` to
`/dev/null`: the library writes a flush trace at exit (into the working
directory when the variable is unset), and nothing a campaign judges reads
it.

A fake cell that crashed or was reaped leaves the library's region in `/dev/shm`
(RAM) with its owner dead. After each fake cell the local runner unlinks it,
only when its header carries the library's magic, is whole and names a dead
owner pid, and the name still refers to the file that was checked; it waits up
to two seconds for a just-killed owner to be gone first.

Any key a profile or saved selection carries that no field takes is refused
when it loads.

## End grace

Every ARTS cell runs under an end grace G: the time its launcher waits for
the other ranks once the first has exited (`ARTS_END_GRACE_S` in the cell's
environment, `srun --kill-on-bad-exit=0 --wait=G`, `flux run -o
exit-timeout=Gs` and `flux batch --conf=exec.shell-exit-timeout="Gs"`).
Reference cells carry none of these. `--end-grace` sets the campaign's G
(default 30 s, range 1..86400). Each ARTS cell has a bound B = max(1 s + 10 s +
1 s for the watchdog's line + the time to write its largest counter record at 4
MiB/s, the startup budget `ARTS_STARTUP_TIMEOUT_S` (default 20 s) + 10 s),
which is 30 s with counters off. When B exceeds G and `--end-grace` was not
given, that cell runs with G = B and the raise is recorded in `manifest.json`
(`end_grace_raised_from`). An explicit `--end-grace` below a selected cell's B
is refused before anything is built, naming the cell and B. The manifest
records the campaign's G (`end_grace_s`) and whether it was given; `--resume`
keeps it and refuses another value. A reaped ARTS cell is never excused as a
teardown hang; the leniency stays for xsocr, ocr-vx and HPX. A continuation
also keeps the startup budget B was computed with (`startup_budget_s` in the
manifest) and is refused when `ARTS_STARTUP_TIMEOUT_S` now gives another. The
end bound b = 10 s is the Release value, and artsexp runs Release trees only; a
sanitizer tree's b = 60 s is the spawner's to enforce.

The startup budget is read from `ARTS_STARTUP_TIMEOUT_S`: ASCII decimal digits
in 10..86400, and any other set value (the empty one included) is refused
before anything is built.

## Mesh failures

An ARTS attempt is a mesh failure when its log holds at least one
`ARTS_MESH_FAILED rank=` line whose phase is not `hangup`; the line is found
anywhere in a log line and read to its end, and the status and `[E2E]` do not
enter the rule. The judged result is `fail` with the note `mesh failure
(<phases>): suspect hosts <h,...>` (`none` when nobody is singled out).
Reference cells are never judged this way.

The suspects are a vote. `hangup` lines never vote. A line with listed missing
ranks votes for their hosts, unless it lacks more than one peer and more than
half of them, when its reporter is the isolated one and votes for its own host;
any other line votes for its reporter. Host names compare by first DNS label
without case (an IPv4 literal whole). The hosts with the most votes are the
suspects, except that when two or more hosts reported and the top vote covers
all of them nobody is singled out. A suspect is then mapped to a routing-table
name the log carries (a `missing_hosts` entry, or the `host=` of a line with a
known rank) and dropped when none matches, so a name the scheduler never heard
of is never handed to it.

`--mesh-retries N` (default 2, 0 disables) is how often a mesh failure is
relaunched per submitter session; it is recorded in `manifest.json`, and
`--resume` keeps the recorded count and refuses another. A resume gives every
cell a fresh budget while its attempt number and exclusions continue. Slurm
excludes the union of the earlier attempts' mapped suspects
(`sbatch --exclude=`), Flux requires their absence (`flux batch
--requires="-host:<h> -host:<h>"`); the local and ssh launchers relaunch in
place, as does a scheduler when the vote names nobody. A relaunched cell goes
back to the head of the queue.

Every superseded attempt is kept: the cell's log, `.rc`, `.sh` and counter
folder move to `<slug>.attempt<k>…`, and a resume rebuilds the attempt number
and the exclusions from those files. Each relaunch is a `retry` event in
`track.jsonl` (`attempt`, `suspects`, `exclude`, `log`), `results.csv` ends
with an `attempts` column, and an attempt is not a run: "3 runs per case" is
unchanged. A resumed rerun of a failed cell counts as an attempt too, since
its earlier files are kept the same way.

## Sections

The catalog is three sections, one file each, and a section says which
program each runtime kind runs of its rows. A runtime kind with no program
for a section is never paired with its rows: such a pair is not a cell and
not a skip, and a campaign records it once per section (`not_applicable` in
`manifest.json` and `report.json`, one line in the summary and the dry run).

| section | file | row names | build option | ARTS entries run | xsocr / ocrvx run | hpx runs | binaries under the tree |
|---|---|---|---|---|---|---|---|
| OCR applications | `ocr_apps.yaml` | any | `ARTS_BUILD_OCR_APPS` | the OCR program | the OCR program | — | `benchmarks/apps` |
| HPX applications | `hpx_apps.yaml` | `<stem>_hpx`, one tier | `ARTS_BUILD_HPX_APPS` | the OCR mirror | the OCR mirror | the original | `benchmarks/apps`; hpx: `benchmarks/hpx` |
| ARTS examples | `examples.yaml` | `<stem>_example`, one tier | `ARTS_BUILD_EXAMPLES` | the native program | — | — | `examples` |

A section's suffix is its own: no row of another section carries it. An
ARTS example's structural document is its page in the documentation,
`docs/examples/<stem>.md`, titled with the row name; every other row's ships
with the tool (`src/artsexp/data/appdocs/<name>.md`). The summary prints one
consensus table per section, with only the columns of the entries that run
it, and every `report.json` consensus row names its section. `artsexp apps`
and the Experiments screen group the rows by section, each headed by where
it runs (on the screen, live: the checked entries that run it and the cells
it contributes).

## External runtimes

Besides the thirteen-entry coherence plane, `hpx` is an off-plane entry: the
STE||AR HPX runtime (MPI parcelport, static-linked like the other
references), a cross-programming-model reference tied to no coherence
position. It multiplies by nothing, and its scalar joins the ordinary
consensus vote only in the version rows the HPX-applications section
defines; it has no program for any other section.

The rows it runs are the HPX-applications section (`hpx_apps.yaml`, names
ending in `_hpx`): each is an HPX program, `<row>_hpx`, and the row's
ARTS/xsocr/ocr-vx binaries are its OCR mirror; `benchmarks/hpx/apps.cmake`
is the build list. The rows sit in the `control-main` experiment, and the
`control-gate` experiment runs them at small arguments as the gate (the main
experiment's gate is `paper-gate`). Under `ARTS_STRUCT_MARKER`
each HPX original prints `[PARCELS] sent=… bytes=… wire=…` from
locality 0 immediately after its end stamp, so a timing cell never executes
it. The ARTS arms beside it are built with the
`configs/counters_off.cfg` default, which a `-c`-less campaign checks and
refuses to run against an instrumented tree. Under `launcher=local` every
reference cell — HPX, xsocr and OCR-vx — carries `UCX_TLS=tcp,self` and
`UCX_NET_DEVICES=lo`: a local run simulates a multi-node job, so every
runtime's ranks reach each other through the network stack's loopback, as
ARTS's socket provider already does, and never through shared memory. A
profile that names `provider: shm` (`launcher: local` alone) moves ARTS's
ranks, and only ARTS's, to shared memory: do not set such a run's ARTS cells
beside a reference's.
Remote launchers keep the site's MPI defaults.

On the screens: `1`–`3` switch surfaces (Experiments, Profile, Counters),
`4` is the run tab, `space` toggles, `a` is the shared all/none control for
whichever surface is showing (on the Experiments tab: the plane while one of
its entries has focus, the applications otherwise), `r` runs, `d` dry-runs. The run tab is the live table with a
single control row above it; build output appears below only while there is
nothing else to watch and folds away when the table takes over (`l` brings
it back).

Running on a terminal opens the **live view** — one table row per cell (app,
version, runtime, coherence axes, node count, repeat), recolored as cells
queue, run, finish, and vote; `--plain` prints line output instead. A click
(or `enter`) opens the cell: the exact command it runs under (for Slurm, the
sbatch call and the batch script), its environment, return code, a following
tail of its log (stderr is merged into stdout; stdin is `/dev/null`), and
buttons for the configurations behind the run — the rendered runtime
configuration the cell was handed and, when counters are on, the counter
file the build was configured against. While the pane is open it follows the
cursor; `esc` closes it.
Consensus is re-voted as results land, so a configuration that strays turns
its row `DIFF` the moment it disagrees — not at the end of the campaign.
The `scaling` button on the summary row (or `g`) swaps the table for the
**strong-scaling reading** of this run — scaling belongs to the campaign it
was measured in, so it lives on the same surface: best wall per node
count for every (application, version, configuration), each wider cell
carrying its speedup against the row's smallest measured node count and
coloured by parallel efficiency — an anti-scaling row turns red the moment
its wider run comes back slower. Because the screen already says all of
this, the end of a campaign prints only a one-line verdict and the path to
`summary.txt`; the full tables still land there. `artsexp watch` attaches
the same view to a running (or finished) campaign from any terminal; a
`--detach`ed campaign is watched the same way, and `d` detaches the view
again without touching the run.

The **Profile** screen edits the settings themselves — launcher, workers and
progress threads, provider, ports, hosts, Slurm partitions — and saves under
the same name or a new one; an invalid combination reports the one thing to
fix and writes nothing. Node counts sit in *Run shape* as the list itself: `✕` removes one, the box
at the end adds one. Removing changes the machine's shape (Save writes the
list); unchecking changes only this campaign, so narrowing one run costs
nothing and needs no save.

Only the sections the launcher decides are shown — the SSH roster for ssh,
the Slurm settings for slurm. Every launcher's rank listens on one port;
only the remote ones name it. A local run's ranks share a machine, so the
spawner claims a block of `node_count` ports instead.

An ssh profile declares how many nodes it may use and must name exactly that
many hosts. A Slurm profile declares no budget at all: **every cell is
submitted up front** — scheduling the queue is Slurm's whole purpose — and
each job writes its own outcome marker on the shared filesystem as it ends.
The submitting login node is thereby optional: if it dies with the queue
full, nothing is lost — `artsexp watch` and `artsexp report` reconstruct
finished cells from the markers, and `--resume` resubmits only what neither
finished nor still sits in the queue. Only an explicit stop cancels jobs;
a dead process leaves the queue alone. Each job's `--time` comes from the
cell's own timeout, so the backfill scheduler can slot short jobs early;
the in-job `timeout -k` fires first, which is what lets even a timed-out
cell write its marker. `slurm.build_partition` (e.g. a debug partition)
and `slurm.build_cpus` (default 8) shape where and how wide build work
queues. The one thing a site does meter is how many jobs one user may have
submitted, and a full roster is several thousand cells: `slurm.max_queued`
keeps at most that many of a campaign's jobs in the queue, pending or
running, and submits the rest as they end. With a cap the submitter has work
left until the last cell is out, so a campaign whose submitter died is
continued with `--resume` rather than merely watched.

A local run reads each cell's log as it grows, and a still-running local cell
whose log passes 64 MiB is ended and fails (`log passed 64 MiB`): no program's
verdict needs that much output, and a runaway rank would fill the disk. The
checker reads a log that large as its head and its tail. The profile key
`build_jobs` caps how many compiles a local build runs at once (unset: ninja
sizes itself to the machine); a host whose memory cannot hold a full-width
build beside a running cell sets it. A scheduler's build slot is sized by
`slurm.build_cpus` instead.

A node profile states host facts only; it names no plane entries. Which
entries run is the experiment's choice — see below.

Only what a campaign actually decides is a field. The width a run occupies
follows from workers + progress, so nothing else states a core count: a local
run's ranks are placed by the runtime, and a Slurm job owns its nodes
outright and derives `--cpus-per-task` from that same width.

## Experiments

An experiment (`experiments/experiments/<name>.yaml`) is the application
roster — applications, versions, `args` / `args_by_nodes`, `enabled` flags —
plus `entries`, the coherence plane entries it runs by default. Every key
must be a plane entry. The list is the default check-set, not a restriction:
`-e` names the whole entry set for one run (any plane entries, run in the
plane's order), and `-a` narrows the run to the named rows the experiment enables (a name it does not enable runs nothing). The saved
`selection.yaml` records the experiment, its default entries and the entries
actually run. A run that names no experiment takes the catalog's own roster
on the plane's standard entries (every OCR-model entry that is not a CXL
entry).

| experiment | purpose | default entries |
|---|---|---|
| `paper-main` | the paper campaign's application roster | the eight OCR-model ARTS entries, `xsocr`, `ocrvx` |
| `paper-gate` | paper-main at small arguments: the consensus gate | as paper-main |
| `paper-main-base` | paper-main's roster at the base tier only, for submitting the campaign in halves | as paper-main |
| `paper-main-hinted` | paper-main's roster at the hinted tier only (the rows that offer one) | as paper-main |
| `paper-main-restructured` | the rewrites of the paper-main rows that offer one | as paper-main |
| `paper-grain` | the paper rows at one node with the `grain` counter set | `arts_inv_retain_owner` |
| `control-main` | the adversarial columns and the HPX applications | the eight ARTS entries, `hpx` |
| `control-gate` | control-main at small arguments: the consensus gate | as control-main |
| `control-fft` | the HPX FFT row alone, re-measured on its own | as control-main |
| `trend` | every paper-main row and HPX application at small saturating arguments, for scaling-shape verdicts | every plane entry but `arts_cdag_flush` and the two CXL entries |
| `smoke` | paper-gate at arguments shrunk again to finish in seconds on a two-worker laptop: a correctness smoke, never a timing number | as paper-gate |
| `paper-rerun-a` | the base-tier rows a fabric truncation defect emptied at every multinode count (rerun of campaign 20260925-082512, `-n 2,4,8,16,32`) | the eight ARTS entries |
| `paper-rerun-32n` | the base-tier rows short of three valid repeats at 32 nodes only (`-n 32`) | the eight ARTS entries |
| `paper-rerun-fib` | the fibonacci base row at its lowered rung, every node count; the changed argument invalidates the references' cells too | as paper-main |
| `examples` | every ARTS example at its catalog arguments, its pinned answers included | the eight ARTS entries |

No shipped experiment lists the CDAG entry or a CXL entry; they are turned
on for a run with `-e` or on the screen. The per-entry eligibility rules hold
whatever selected the entry: a CXL entry runs on the library the node profile
names (off `launcher: local`, the fake reaches only `nodes: [1]`), and an
`unordered_writes` row is N/A under the CDAG entry.

The **Experiments** screen is one tab: the experiment file (pick, save, save
as new, revert), the whole plane with every entry's toggle — the
experiment's defaults pre-checked, any entry (CXL and CDAG included)
toggleable for this run — and the application rows. Save writes the checked
entries as the experiment's defaults and the checked rows as its roster.
The rows are grouped by section, each heading saying what runs it and, as
entries and rows are checked, which checked entries run it and how many
cells it contributes. The OCR applications come first, split by kind —
benchmarks with a provenance, the ones a result is claimed about, then the
attack rows (drawn only when the loaded experiment names them), then the
toys and fixtures — then the HPX applications and the ARTS examples.

Arguments are edited inline. An empty box means the catalog's own calibration,
shown as the placeholder; type into it and the experiment records an
override.

## The cluster selection

A run selects from the plane's fourteen entries (`artsexp plane`). A cluster
campaign runs the eight plane arms and the references.

The adversarial plan is the adversarial half of the `control-main` experiment
under the `dane` profile. Every attack row carries one argument vector that
runs at every geometry: each program derives its own population from the
runtime's rank count, so the per-rank load stays fixed in the program itself,
not in a per-node edition. The columns and the grain dial run the whole node
sweep in the same campaign as `paper-main`, at the profile's own geometry:
there is no separate sweep command, and the attack rows run inside this
roster like any other.

For that same reason an attack row is still **not** a scaling curve: its
comparison is across runtimes within one node count. The scaling table marks
such a row `~` on its name and says so in its legend, computed from the
arguments themselves — any row whose arguments differ across the node counts
shown is marked, whatever its kind.

A catalog row may also declare `width_max` — the instantaneous task width its
calibrated arguments reach at the profile's widest geometry. It is checked
before a campaign builds anything: below the machine's total worker count
(`nodes x workers`) the widest cell would run narrower than the machine, and
an `spmd` or `mw` row, whose width is a fixed team, must reach a whole
multiple of it. The declaration describes **the catalog's own arguments**: it
is a hand-written number, not one derived from them, so a roster that
overrides `args` or `args_by_nodes` has invalidated it — the campaign prints
that the row's width is unchecked instead of judging a shrunken cell against a
full-machine number. The attack rows declare no width on purpose: their chain
count is a designed per-rank load -- 3 or ~15 chains a rank depending on the
column, held fixed across the sweep -- not a machine-filling frontier.

## Where things live

| | |
|---|---|
| Application structure and calibration | `src/artsexp/data/{ocr_apps,hpx_apps,examples}.yaml`, one per section (committed) |
| Structural documents | `src/artsexp/data/appdocs/<name>.md`; an ARTS example's is `docs/examples/<stem>.md` (committed) |
| Configuration plane | `src/artsexp/data/protocols.yaml` (committed) |
| Configuration templates | `configs/templates/*.j2` (committed) |
| Machine and node settings | `experiments/profiles/*.yaml` (committed) |
| Experiments: rosters, overrides, default entries | `experiments/experiments/*.yaml` (committed) |
| Counter selections | `experiments/countersets/*.yaml` (committed) |
| Counters the runtime defines | `src/artsexp/data/counters.yaml` (committed) |
| Campaign output | `logs/exp/<timestamp>/` |

A campaign directory holds `manifest.json` (every cell with the exact command
it runs under, and the sources it ran from: the checkout's commit, the tracked
paths that differed from it, and every submodule's commit — written before
anything runs), `track.jsonl` (events as they
happen: submitted / started / running / finished, with the final status and
scalar), `selection.yaml` (replayable), per-cell logs under `cells/`, and the
end-of-run `results.csv` / `report.json` / `summary.txt`. The live view is a
pure reader of the first four, which is why it can attach to any campaign
from anywhere.

Each application offers up to three versions: **base** (as published,
including whatever hints its authors already gave it), **hinted** (the
same code structure with EDT/DB placement hints added or changed — as
statically optimized as hints alone can make it), and **restructured**
(the decomposition itself redesigned as a separate target, for the cases
hints could not fix).

An experiment carries only its deltas: anything it omits falls through to the
catalog, so a campaign that changes one application's arguments is a two-line
file.

The **Counters** screen selects what the build measures. Each counter takes a
mode (`OFF` / `ONCE` / `PERIODIC`), a level, and a reduction:

| Level | What is written |
|---|---|
| `THREAD` | each worker's own value |
| `NODE` | reduced across a rank's threads |

Each rank writes its own `n<rank>.json`; `artsexp` reduces them across ranks
into the cell's `c.json` beside them, `<run_dir>/counters/<cell>/c.json`
(`artsexp counters reduce <run_dir>` rebuilds every cell's, taking each
cell's rank count from the run's manifest; each counter's reduction is the
`reduce_method` its rank files state, which the run compiled). Only
`n<rank>.json` files are read, never the per-thread `n<rank>_t<thread>.json`.
Keys: `run` (the run id), `ranks`, `missing` (ranks of the launched count
that wrote no usable file), `pre_arm` (files written before the run id
existed; not reduced), `origin` (rank 0's), `synced` and `t0_offset_ns` (per
rank, from the synchronised start stamp only when every rank's clock sync
was `rtt`, else from the wall-clock one), and `counters`: each counter's
`reduce` method (a SUM, of values, histories and marks alike, is taken modulo
2^64, the runtime's own arithmetic, so a rank whose sum wrapped below zero and
one whose did not combine to the true total), `value` and, for a PERIODIC
counter, its `captureHistory`
merged by epoch (an epoch names one instant on every rank when `synced` is
true; a rank whose clock sync timed out counts epochs of its own). The
merged history spans the epochs every rank's history has, from the latest
first epoch to the earliest last one, since a rank's history starts when its
captures began; inside that span an epoch one rank skipped is reduced over
the ranks that have it, and under MASTER the history is rank 0's. When a
rank is missing every counter carries `partial:
true`: a SUM over fewer ranks is not the run's total. A MASTER counter is
`null` without rank 0. Files of two different runs, an unreadable file, or
a file whose name and stated rank disagree refuse the cell (no `c.json`; a
stale one is removed); a campaign reports it and goes on.

A program that calls `arts_counter_mark(mark)` adds a `marks` array to its
rank's file, one entry a call with two instants and the rank's counter values
read between them
(values since the start of the run: a part of the run is a difference of two
entries). `c.json` then carries a `marks` array too: the k-th entry each rank
made under a mark is joined into one entry with `mark`, `occurrence` (k),
`ranks` (those that have it), `partial` (a rank of the run has none, or is
missing), `instants` (each of those ranks' two instants, `t_mono_ns` and
`t_end_mono_ns`, on that rank's own clock) and `counters`, each reduced over
those ranks by its method. A
counter the rank files keep at THREAD level is left out of a joined entry, as
it is of `counters`.

**Counter selection is a build-time decision.** The set is parsed at configure
time into `Preamble.h`, whose indices are compiled into every file that
touches a counter, so switching sets means a reconfigure and a full rebuild.
A campaign with `-c` reconfigures a tree whose compiled counters differ from
the set (a dry run only says so), and always from the tree's own copy of the
set, `<build>/counters/counters_<set>.cfg`: the file is an input of the
configure, so a copy kept with one campaign's logs would stop every later
build of the tree once those logs are removed. A tree still configured from
such a file is pointed at its own copy by the next campaign with `-c`, and a
campaign without one points an uninstrumented tree whose file is gone at the
default. A campaign that selects no set at all is checked the same way against
the build's default of no counters (`configs/counters_off.cfg`) and refuses a
tree an earlier counted campaign left instrumented, naming the file the cache
points at. The sampling interval and the output folder are the exception — the
runtime reads those from its own configuration, so they move freely.

## Tests

```bash
.venv/bin/python -m pytest tools/artsexp/tests -q
```

This needs the venv from Install with the `dev` extra; a venv installed
without it has no `pytest` module.

The configuration-rendering tests compare against the committed `configs/`
trees, so they fail if a template drifts from what the runtimes have been
running.
