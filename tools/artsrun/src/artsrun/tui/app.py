"""The selection screens.

Three surfaces, one campaign: the experiment (its applications and the
coherence entries it runs by default, every entry toggleable), the node
profile (host facts) and the counter set.  An experiment's own selection is
checked by default, because the common case is the study as its file states
it and the interesting cases are edits of it.
"""

from __future__ import annotations

from pathlib import Path

from textual import on, work
from textual.app import App, ComposeResult
from textual.containers import Vertical
from textual.widgets import (
    Button, Footer, Header, Input, RichLog, Select, TabbedContent, TabPane,
)

from artsrun import store
from artsrun.model.catalog import load_catalog
from artsrun.model.plane import load_plane
from artsrun.model.selection import Selection
from artsrun.tui.panels import (
    CounterPanel, ExperimentPanel, LauncherChanged, NodeListChanged,
    PlanePanel, ProfilePanel, RunPanel,
)
from artsrun.tui.runview import RunView


class ArtsRunApp(App):
    CSS_PATH = "app.tcss"
    TITLE = "artsrun"
    SUB_TITLE = "experiment driver"

    BINDINGS = [
        ("1", "show('tab-exp')", "experiment"),
        ("2", "show('tab-profile')", "profile"),
        ("3", "show('tab-counters')", "counters"),
        ("4", "show('tab-run')", "run tab"),
        ("a", "toggle_all", "all / none"),
        ("r", "run", "run"),
        ("d", "dry_run", "dry run"),
        ("s", "stop", "stop"),
        ("c", "continue", "continue"),
        ("l", "toggle_log", "log"),
        ("q", "quit", "quit"),
    ]

    def __init__(self, profile: str | None = None,
                 experiment: str | None = None):
        super().__init__()
        self._log_pinned = False
        self.plane = load_plane()
        self.catalog = load_catalog()
        profiles = store.list_profiles()
        if profiles:
            self.profile = store.load_profile(profile or profiles[0])
        else:
            # A fresh checkout has no profiles — they are one machine's own
            # untracked settings.  The screens open anyway, on an unsaved
            # single-node local profile; Save on the Profile tab writes it.
            from artsrun.model.profile import Profile
            from artsrun.tui import form

            self.profile = Profile.model_validate(
                form.values_to_profile_data(profile or "local",
                                            form.blank_values())
            )
        experiments = store.list_experiments()
        self.experiment = (
            store.load_experiment(experiment or experiments[0])
            if experiments else store.default_experiment()
        )
        sets = store.list_countersets()
        self.counterset = (store.load_counterset(sets[0]) if sets
                           else store.default_counterset())
        self._campaign_running = False
        self._campaign = None

    # -- layout ------------------------------------------------------------
    def compose(self) -> ComposeResult:
        yield Header()
        with TabbedContent(initial="tab-exp"):
            with TabPane("Experiments", id="tab-exp"):
                yield ExperimentPanel(self.plane, self.catalog,
                                      self.experiment, id="exp")
            with TabPane("Profile", id="tab-profile"):
                yield ProfilePanel(self.profile, id="profile")
            with TabPane("Counters", id="tab-counters"):
                yield CounterPanel(self.counterset, id="counters")
            with TabPane("Run", id="tab-run"):
                with Vertical():
                    yield RunPanel(id="run")
                    yield RunView(id="run-view")
                    # Shown only while it is the one thing worth watching —
                    # the build, a dry run, a failure; the table's own space
                    # the rest of the time.
                    log = RichLog(id="run-log", wrap=False, markup=False)
                    log.display = False
                    yield log
        yield Footer()

    def on_mount(self) -> None:
        self._refresh_size()
        # The Run tab shows the latest campaign until this session starts its
        # own — the view is a pure reader, so a finished or detached run is
        # as watchable as a live one.
        from artsrun.paths import logs_root
        from artsrun.watch.state import latest_run_dir

        latest = latest_run_dir(logs_root())
        if latest is not None:
            self.query_one("#run-view", RunView).attach(latest)

    # -- the run log: visible only while it is the thing to watch ----------
    def _show_log(self) -> None:
        self.query_one("#run-log", RichLog).display = True

    def action_toggle_log(self) -> None:
        log = self.query_one("#run-log", RichLog)
        log.display = not log.display
        self._log_pinned = log.display

    @on(RunView.ManifestLoaded)
    def _manifest_loaded(self) -> None:
        # The view posts this from its poll; it can be delivered after the
        # screen's widgets are gone, when there is no log left to hide.
        if not self._log_pinned:
            for log in self.query("#run-log").results(RichLog):
                log.display = False

    # -- selection ---------------------------------------------------------
    def _missing(self) -> list[str]:
        """Which surfaces are empty, in the words the footer uses."""
        plane_panel = self.query_one("#plane", PlanePanel)
        profile_panel = self.query_one("#profile", ProfilePanel)
        exp_panel = self.query_one("#exp", ExperimentPanel)
        return [
            name for name, ok in
            (("a configuration", plane_panel.selected()),
             ("an application", exp_panel.selected()),
             ("a node count", profile_panel.node_counts()))
            if not ok
        ]

    def build_selection(self, *, announce: bool = False) -> Selection | None:
        """The campaign the screens currently describe, or None if incomplete.

        `announce` is for the moment someone asks to run: clearing a surface is
        a normal editing step, and every checkbox on it reports its own change,
        so warning during editing would raise one notification per box.
        """
        plane_panel = self.query_one("#plane", PlanePanel)
        profile_panel = self.query_one("#profile", ProfilePanel)
        exp_panel = self.query_one("#exp", ExperimentPanel)

        entries = plane_panel.selected()
        apps = exp_panel.selected()
        nodes = profile_panel.node_counts()

        def path_input(name: str) -> str | None:
            value = self.query_one(name, Input).value.strip()
            return str(Path(value).expanduser().resolve()) if value else None

        if not entries or not apps or not nodes:
            if announce:
                self.notify(f"select {', '.join(self._missing())}",
                            severity="warning")
            return None
        return Selection(
            profile=profile_panel.profile.name,
            experiment=self.experiment.name,
            default_entries=list(self.experiment.entries),
            entries=entries,
            apps=apps,
            node_counts=sorted(nodes),
            repeats=profile_panel.profile.repeats,
            build_dir=path_input("#run-build-dir"),
        )

    def _refresh_size(self) -> None:
        try:
            profile_panel = self.query_one("#profile", ProfilePanel)
            self.query_one("#exp", ExperimentPanel).show_reach(
                self.query_one("#plane", PlanePanel).selected(),
                len(profile_panel.node_counts()),
                profile_panel.profile.repeats)
            selection = self.build_selection()
        except Exception:
            return
        label = self.query_one("#run-size")
        if selection is None:
            label.update(f"[yellow]select {', '.join(self._missing())}[/yellow]")
            return
        label.update(
            f"{selection.cell_count(self.catalog, self.plane, self.experiment)}"
            " cells = "
            f"{selection.cell_formula(self.catalog, self.plane, self.experiment)}"
        )

    # -- events ------------------------------------------------------------
    # A Select announces its initial value while the screen is still being
    # built, so both handlers ignore a change to what is already loaded.
    @on(Select.Changed, "#profile-select")
    def _profile_changed(self, event: Select.Changed) -> None:
        # set_options() clears a Select to its blank sentinel before the
        # saver restores the value, and that transient Changed is processed
        # AFTER the restore — so neither the widget's current state nor the
        # sentinel's truthiness (it is a truthy object) can stand guard.
        # Every value these dropdowns hold is a string; the sentinel is not.
        # Same guard on every dropdown below.
        if not isinstance(event.value, str):
            return
        if str(event.value) != self.profile.name:
            self.query_one("#profile", ProfilePanel).reload(str(event.value))
            self.profile = self.query_one("#profile", ProfilePanel).profile
            self._refresh_size()

    @on(Button.Pressed, "#run-button")
    def _run_pressed(self) -> None:
        self.action_run()

    @on(Button.Pressed, "#dry-button")
    def _dry_pressed(self) -> None:
        self.action_dry_run()

    @on(Button.Pressed, "#stop-button")
    def _stop_pressed(self) -> None:
        self.action_stop()

    @on(Select.Changed, "#resume-select")
    def _resume_picked(self, event: Select.Changed) -> None:
        self.query_one("#resume-button", Button).disabled = \
            not isinstance(event.value, str)

    @on(Button.Pressed, "#resume-button")
    def _resume_pressed(self) -> None:
        self.action_continue()

    # -- profile editing ---------------------------------------------------
    @on(Button.Pressed, "#profile-save")
    def _profile_save(self) -> None:
        self._save_profile(as_new=False)

    @on(Button.Pressed, "#profile-saveas")
    def _profile_save_as(self) -> None:
        self._save_profile(as_new=True)

    @on(Button.Pressed, "#profile-revert")
    def _profile_revert(self) -> None:
        self.query_one("#profile", ProfilePanel).revert()
        self._refresh_size()

    def _save_profile(self, *, as_new: bool) -> None:
        panel = self.query_one("#profile", ProfilePanel)
        if panel.save(as_new=as_new):
            self.profile = panel.profile
            self._refresh_size()

    # -- experiment editing ------------------------------------------------
    @on(Select.Changed, "#exp-select")
    def _experiment_changed(self, event: Select.Changed) -> None:
        if not isinstance(event.value, str):
            return
        if str(event.value) != self.experiment.name:
            self._reload_experiment(str(event.value))

    # -- counter set editing -----------------------------------------------
    @on(Select.Changed, "#counter-select")
    def _counterset_changed(self, event: Select.Changed) -> None:
        if not isinstance(event.value, str):
            return
        if str(event.value) != self.counterset.name:
            self._reload_counterset(str(event.value))

    @on(Button.Pressed, "#counter-save")
    def _counter_save(self) -> None:
        self._save_counterset(as_new=False)

    @on(Button.Pressed, "#counter-saveas")
    def _counter_save_as(self) -> None:
        self._save_counterset(as_new=True)

    def _save_counterset(self, *, as_new: bool) -> None:
        panel = self.query_one("#counters", CounterPanel)
        saved = panel.save(as_new=as_new)
        if saved:
            self.counterset = saved

    def _reload_counterset(self, name: str) -> None:
        panel = self.query_one("#counters", CounterPanel)
        panel.reload(name)
        self.counterset = panel.counterset

    @on(Button.Pressed, "#exp-save")
    def _exp_save(self) -> None:
        self._save_experiment(as_new=False)

    @on(Button.Pressed, "#exp-saveas")
    def _exp_save_as(self) -> None:
        self._save_experiment(as_new=True)

    @on(Button.Pressed, "#exp-revert")
    def _exp_revert(self) -> None:
        self._reload_experiment(self.experiment.name)

    def _save_experiment(self, *, as_new: bool) -> None:
        panel = self.query_one("#exp", ExperimentPanel)
        saved = panel.save(as_new=as_new)
        if saved:
            self.experiment = saved
            self._refresh_size()

    def _reload_experiment(self, name: str) -> None:
        panel = self.query_one("#exp", ExperimentPanel)
        panel.reload(name)
        self.experiment = panel.experiment
        # The surface recomposes after this handler returns; the size is
        # counted once its new toggles exist.
        self.call_after_refresh(self._refresh_size)

    def on_checkbox_changed(self) -> None:
        self._refresh_size()

    @on(NodeListChanged)
    def _nodes_changed(self) -> None:
        self._refresh_size()

    @on(LauncherChanged)
    def _launcher_changed(self) -> None:
        self._refresh_size()

    # -- actions -----------------------------------------------------------
    def action_show(self, tab: str) -> None:
        self.query_one(TabbedContent).active = tab

    def action_show_app_doc(self, name: str) -> None:
        entry = self.catalog.apps.get(name)
        if entry is None:
            return
        from artsrun.tui.docview import AppDocScreen

        self.push_screen(AppDocScreen(entry))

    def action_toggle_all(self) -> None:
        """One control for both directions, on whichever surface is showing."""
        active = self.query_one(TabbedContent).active
        panel = {
            "tab-exp": ("#exp", ExperimentPanel),
            "tab-profile": ("#profile", ProfilePanel),
            "tab-counters": ("#counters", CounterPanel),
        }.get(active)
        if panel is None:
            return
        self.query_one(panel[0], panel[1]).toggle_all()
        self._refresh_size()

    def action_dry_run(self) -> None:
        selection = self.build_selection(announce=True)
        if selection is None:
            return
        self.query_one(TabbedContent).active = "tab-run"
        self._show_log()
        self._dry_run(selection)

    def action_continue(self) -> None:
        """Carry a past run on, measuring against the selection it recorded.

        The screens are left alone: a continuation belongs to the campaign it
        continues, and taking the current selection instead would append cells
        of one experiment to the results of another.
        """
        if self._campaign_running:
            self.notify("a campaign is already running", severity="warning")
            return
        picked = self.query_one("#resume-select", Select).value
        if not picked:
            self.notify("choose a run to continue", severity="warning")
            return
        from artsrun.campaign import load_past

        try:
            selection, run_dir = load_past(str(picked))
        except (OSError, ValueError) as exc:
            self.notify(str(exc), severity="error")
            return
        self.query_one(TabbedContent).active = "tab-run"
        self._show_log()
        self._log(f"continuing {run_dir.name}")
        self._set_running(True)
        self._run_campaign(selection, run_dir=run_dir)

    def action_stop(self) -> None:
        campaign = getattr(self, "_campaign", None)
        if not self._campaign_running or campaign is None:
            self.notify("nothing is running", severity="warning")
            return
        self._log("stopping — the cell in progress is being ended")
        campaign.request_stop()

    def _set_running(self, running: bool) -> None:
        """Show the stop control exactly while it has something to stop."""
        self._campaign_running = running
        try:
            self.query_one("#stop-button").display = running
            if not running:
                # A run that just finished is no longer resumable, and one
                # that was stopped now is.
                self.query_one("#run", RunPanel).refresh_runs()
        except Exception:
            pass

    def action_run(self) -> None:
        if self._campaign_running:
            self.notify("a campaign is already running", severity="warning")
            return
        selection = self.build_selection(announce=True)
        if selection is None:
            return
        if self.profile.name not in store.list_profiles():
            # The campaign itself runs off the screen; only replaying or
            # resuming it later needs the profile to exist on disk.
            self.notify("profile is not saved — replaying or resuming this "
                        "run later needs it on disk", severity="warning")
        self.query_one(TabbedContent).active = "tab-run"
        self._show_log()
        self._set_running(True)
        self._run_campaign(selection)

    # -- workers -----------------------------------------------------------
    def _log(self, line: str) -> None:
        """Write one line to the run log, from a worker or from the screen.

        The campaign writes from its worker thread and the controls write from
        the screen's own, and the hand-off the first needs is an error for the
        second.
        """
        write = self.query_one("#run-log", RichLog).write
        try:
            self.call_from_thread(write, line)
        except RuntimeError:
            write(line)

    @work(thread=True)
    def _dry_run(self, selection: Selection) -> None:
        from artsrun.campaign import Campaign
        from artsrun.paths import wall_cache_path
        from artsrun.run.scheduler import WallCache, order

        log = self.query_one("#run-log", RichLog)
        profile = self.query_one("#profile", ProfilePanel).effective_profile()
        counters = self.query_one("#counters", CounterPanel).effective_counterset()
        campaign = Campaign.prepare(
            selection, self.plane, self.catalog, self.experiment, profile,
            counterset=counters,
        )
        try:
            plan = campaign.build_plan(on_line=self._log)
            self._log(f"build: {len(plan.targets)} targets in {campaign.build_dir}")
            if plan.pending:
                self._log(f"{len(plan.pending)} targets are built once the "
                          "section is on")
            if plan.missing:
                self._log(f"MISSING TARGETS: {', '.join(plan.missing[:8])}")
        except Exception as exc:
            self._log(f"build check: {exc}")
        cells, skipped = campaign.cells()
        ordered = order(cells, WallCache(wall_cache_path()),
                        capacity=campaign.backend().capacity)
        self._log(f"{len(cells)} cells, {len(skipped)} structurally ineligible")
        for record in campaign.not_applicable():
            self._log(f"  not cells: {record.line}")
        for cell in ordered[:20]:
            self._log(f"  {cell.nodes:>3}n  {cell.app.key:<28} {cell.entry.key}")
        if len(ordered) > 20:
            self._log(f"  … {len(ordered) - 20} more")
        self.call_from_thread(log.write, "")

    @work(thread=True)
    def _run_campaign(self, selection: Selection, run_dir=None) -> None:
        from artsrun.campaign import Campaign

        # Everything the worker does sits inside the guard: a campaign that
        # cannot even be prepared is the case a caller most needs told about,
        # and an exception escaping a worker thread is only written to the
        # framework's own log -- the screen would show nothing at all, and the
        # in-progress flag would never be lowered.
        try:
            profile = self.query_one("#profile", ProfilePanel).effective_profile()
            counters = self.query_one("#counters", CounterPanel).effective_counterset()
            campaign = Campaign.prepare(
                selection, self.plane, self.catalog, self.experiment, profile,
                counterset=counters, run_dir=run_dir,
            )
            self._campaign = campaign
            self.call_from_thread(
                lambda: self.query_one("#run-view", RunView).attach(
                    campaign.run_dir)
            )
            result = campaign.run(on_line=self._log, resume=run_dir is not None,
                                  announce_cells=False)
            # The table above already carries every result and the live
            # consensus; the log gets only what the table does not say.
            from artsrun.check import minority_report

            minority = minority_report(result["groups"])
            verdict = (f"{len(minority)} group(s) disagree"
                       if minority else "consensus clean")
            self._log(f"finished — {verdict}")
            self._log(f"summary: {result['run_dir']}/summary.txt")
            self.call_from_thread(
                lambda: self.notify(
                    f"finished — {verdict}",
                    severity="warning" if minority else "information",
                )
            )
        except Exception as exc:
            # Several of these carry the command that resolves them, over more
            # than one line; collapsing them to one would cut it off.  A
            # folded log must not swallow them.
            try:
                self.call_from_thread(self._show_log)
            except RuntimeError:
                pass
            self._log("campaign failed:")
            for line in str(exc).splitlines():
                self._log(f"  {line}")
        finally:
            self._campaign = None
            self.call_from_thread(self._set_running, False)


def run_tui(profile: str | None = None, experiment: str | None = None) -> int:
    ArtsRunApp(profile=profile, experiment=experiment).run()
    return 0
