"""Desktop front end. All adapter and report work stays off Tk's event loop."""
from pathlib import Path
from queue import Empty, SimpleQueue
from threading import Event, Thread
import tkinter as tk
from tkinter import messagebox, ttk
import webbrowser

from .app import Config, discover, run


MODES = {
    "simulate": "Simulation",
    "calibrate": "Adapter calibration",
    "run": "Filter test",
}
TOPOLOGY = {
    "simulate": "Virtual traffic only. No USB devices are opened. Try a fault to check the report.",
    "calibrate": "One terminated cable between A and B. Disconnect the filter. Test each direction.",
    "run": "Separate buses. A connects to CAN1 and B to CAN2. Do not join the CAN pairs.",
}
SCENARIOS = {
    "Clean forwarding": "pass", "Missing frame": "drop", "Duplicate frame": "duplicate",
    "Damaged frame": "corrupt", "Out of order": "reorder", "CAN error": "error",
}
BACKENDS = {"SLCAN (serial port)": "slcan", "candleLight (gs_usb)": "gs_usb"}
INK, MUTED, TEAL = "#15354a", "#435d6c", "#006b61"
COLORS = {"PASS": TEAL, "FAIL": "#ae2828", "INCONCLUSIVE": "#875000"}


def _worker(events, stop, config=None, backend=None):
    """The worker never calls Tk, including when discovery fails or a run stops."""
    try:
        if config is None:
            events.put(("devices", discover(backend)))
        else:
            def progress(name, sent, expected):
                events.put(("progress", (name, sent, expected)))

            events.put(("done", run(config, stop=stop, progress=progress)))
    except Exception as exc:
        events.put(("error", str(exc) or type(exc).__name__))


class BenchWindow:
    def __init__(self, root):
        self.root = root
        root.title("CAN filter  |  Phase 4 bench")
        root.protocol("WM_DELETE_WINDOW", self.close)
        self.events = SimpleQueue()
        self.stop = Event()
        self.busy = self.closing = False
        self.report = None
        self.mode = tk.StringVar(value="simulate")
        self.backend = tk.StringVar(value=next(iter(BACKENDS)))
        self.scenario = tk.StringVar(value=next(iter(SCENARIOS)))
        self.a, self.b = tk.StringVar(), tk.StringVar()
        self.confirmed = tk.BooleanVar(value=False)

        style = ttk.Style(root)
        style.theme_use("clam")
        style.configure(".", font="TkDefaultFont", foreground=INK, background="white")
        style.configure("TButton", padding=(12, 6))
        style.configure("Go.TButton", background=TEAL, foreground="white")
        style.map("Go.TButton", background=[("disabled", "#cedbdd"), ("active", "#00554e")],
                  foreground=[("disabled", MUTED), ("!disabled", "white")])
        style.configure("Treeview", rowheight=root.winfo_pixels("20p"), background="white")
        style.configure("Treeview.Heading", padding=5, background="#eaf2f5")
        style.configure("Horizontal.TProgressbar", background=TEAL, troughcolor="#eaf2f5")
        root.columnconfigure(0, weight=1)
        root.rowconfigure(1, weight=1)
        banner = tk.Frame(root, bg=INK, padx=18, pady=12)
        banner.grid(sticky="ew")
        tk.Label(banner, text="CAN bench", bg=INK, fg="white",
                 font=("Segoe UI", 17, "bold")).pack(side="left")
        tk.Label(banner, text="PHASE 4    /    STM32F105    /    CLASSIC CAN   500 kbit/s",
                 bg=INK, fg="#bde6e1").pack(side="right", padx=(24, 0))
        body = ttk.Frame(root, padding=(18, 14))
        body.grid(row=1, column=0, sticky="nsew")
        body.columnconfigure(0, weight=1)
        body.rowconfigure(6, weight=1)

        modes = ttk.Frame(body)
        modes.grid(sticky="ew")
        self.radios = []
        for value, text in MODES.items():
            button = ttk.Radiobutton(modes, text=text, variable=self.mode, value=value,
                                     command=self._select_mode)
            button.pack(side="left", padx=(0, 16))
            self.radios.append(button)
        self.diagram = ttk.Label(body, foreground=MUTED)
        self.diagram.grid(row=1, sticky="w", pady=(8, 12))

        self.virtual = ttk.Frame(body)
        self.virtual.grid(row=2, sticky="ew")
        ttk.Label(self.virtual, text="Scenario").pack(side="left", padx=(0, 10))
        self.fault = ttk.Combobox(self.virtual, textvariable=self.scenario,
                                  values=list(SCENARIOS), state="readonly", width=24)
        self.fault.pack(side="left")

        self.live = ttk.Frame(body)
        self.live.grid(row=2, sticky="ew")
        self.driver = ttk.Combobox(self.live, textvariable=self.backend,
                                   values=list(BACKENDS), state="readonly", width=21)
        self.ports = [ttk.Combobox(self.live, textvariable=var, width=13) for var in (self.a, self.b)]
        for col, (title, widget) in enumerate(zip(("USB firmware", "CANable A", "CANable B"),
                                                   (self.driver, *self.ports))):
            self.live.columnconfigure(col, weight=1)
            ttk.Label(self.live, text=title).grid(row=0, column=col, sticky="w", pady=(0, 4))
            widget.grid(row=1, column=col, sticky="ew", padx=(0, 10))
        self.refresh = ttk.Button(self.live, text="Refresh", command=self._discover)
        self.refresh.grid(row=1, column=3)
        self.check = ttk.Checkbutton(self.live, variable=self.confirmed, command=self._ready,
                                     text="I verified the isolated bench wiring. No vehicle or live ECUs are connected.")
        self.check.grid(row=2, column=0, columnspan=4, sticky="w", pady=(10, 0))
        self.driver.bind("<<ComboboxSelected>>", self._reset_devices)
        for var in (self.a, self.b):
            var.trace_add("write", self._disarm)

        actions = ttk.Frame(body)
        actions.grid(row=3, sticky="ew", pady=(15, 8))
        self.start = ttk.Button(actions, style="Go.TButton", command=self._start)
        self.start.pack(side="left")
        self.cancel = ttk.Button(actions, text="Stop", state="disabled", command=self._stop)
        self.cancel.pack(side="left", padx=(8, 14))
        self.bar = ttk.Progressbar(actions)
        self.bar.pack(side="left", fill="x", expand=True)
        self.status = ttk.Label(body, font=("Segoe UI", 11, "bold"))
        self.status.grid(row=4, sticky="w")
        self.note = ttk.Label(body, wraplength=500, foreground=MUTED)
        self.note.grid(row=5, sticky="ew", pady=(4, 10))
        body.bind("<Configure>", lambda e: self.note.configure(wraplength=max(250, e.width - 36)))

        cols = ("Case", "Expected", "Sent", "Matched", "Verdict")
        results = ttk.Frame(body)
        results.grid(row=6, sticky="nsew")
        self.table = ttk.Treeview(results, show="headings", columns=cols, height=4, selectmode="browse")
        for title, width in zip(cols, (164, 90, 75, 90, 145)):
            self.table.heading(title, text=title)
            self.table.column(title, width=width, anchor="w" if title == "Case" else "center")
        for verdict, color in COLORS.items():
            self.table.tag_configure(verdict, foreground=color)
        scroll = ttk.Scrollbar(results, orient="vertical", command=self.table.yview)
        scroll.pack(side="right", fill="y")
        self.table.configure(yscrollcommand=scroll.set)
        self.table.pack(fill="both", expand=True)
        self.table.bind("<<TreeviewSelect>>", self._detail)
        footer = ttk.Frame(body)
        footer.grid(row=7, sticky="ew", pady=(12, 0))
        self.open_button = ttk.Button(footer, text="Open report", state="disabled",
                                      command=self._open)
        self.open_button.pack(side="right")
        ttk.Label(footer, text="Functional checks only. Reports save privately outside Git.",
                  foreground=MUTED).pack(side="left", padx=(0, 10))
        self._select_mode()

    def _ready(self):
        a, b = self.a.get().strip(), self.b.get().strip()
        ready = self.mode.get() == "simulate" or (
            self.confirmed.get() and a and b and a.casefold() != b.casefold())
        self.start.configure(state="normal" if ready and not self.busy else "disabled")

    def _disarm(self, *_):
        self.confirmed.set(False)
        self._ready()

    def _reset_devices(self, *_):
        self._clear()
        self.status.configure(text="Choose two adapters", foreground=INK)
        for port in self.ports:
            port.set("")
            port.configure(values=())
        example = "COM ports" if BACKENDS[self.backend.get()] == "slcan" else "USB indexes"
        self.note.configure(text=f"Refresh or enter two different {example}. Check A and B after reconnecting.")

    def _select_mode(self):
        mode = self.mode.get()
        self._disarm()
        self.diagram.configure(text=TOPOLOGY[mode])
        self.start.configure(text={"simulate": "Run simulation", "calibrate": "Calibrate adapters",
                                   "run": "Test filter"}[mode])
        self.status.configure(text="Ready", foreground=INK)
        self._clear()
        if mode == "simulate":
            self.live.grid_remove()
            self.a.set("")
            self.b.set("")
            self.virtual.grid()
            self.note.configure(text="S1 sends A to B, S2 sends B to A and S3 tests both directions.")
        else:
            self.virtual.grid_remove()
            self.live.grid()
            self._reset_devices()
        self.root.update_idletasks()
        self.root.minsize(max(690, self.root.winfo_reqwidth()), self.root.winfo_reqheight())

    def _clear(self):
        self.table.delete(*self.table.get_children())
        self.bar.configure(value=0)
        self.report = None
        self.open_button.configure(state="disabled")

    def _busy(self, busy):
        self.busy = busy
        for widget in (*self.radios, self.refresh, self.check, *self.ports):
            widget.configure(state="disabled" if busy else "normal")
        for widget in (self.driver, self.fault):
            widget.configure(state="disabled" if busy else "readonly")
        self._disarm()

    def _dispatch(self, **kwargs):
        self._clear()
        self._busy(True)
        self.stop.clear()
        self.note.configure(text="")
        Thread(target=_worker, args=(self.events, self.stop), kwargs=kwargs).start()
        self.root.after(50, self._poll)

    def _discover(self):
        self._reset_devices()
        self.status.configure(text="Looking for adapters…", foreground=INK)
        self._dispatch(backend=BACKENDS[self.backend.get()])

    def _start(self):
        if self.busy or self.start.instate(["disabled"]):
            return
        mode = self.mode.get()
        try:
            config = Config(mode=mode, backend=BACKENDS[self.backend.get()], a=self.a.get().strip(),
                            b=self.b.get().strip(), confirmed=self.confirmed.get(),
                            scenario=SCENARIOS[self.scenario.get()] if mode == "simulate" else "pass")
        except ValueError as exc:
            self._disarm()
            messagebox.showerror("Check the bench setup", str(exc), parent=self.root)
            return
        self.status.configure(text=f"{MODES[mode]} starting…", foreground=INK)
        self.cancel.configure(state="normal")
        self._dispatch(config=config)

    def _stop(self):
        self.stop.set()
        self.cancel.configure(state="disabled")
        self.status.configure(text="Stopping and waiting for cleanup…")

    def close(self):
        if self.busy:
            self.closing = True
            self._stop()
        else:
            self.root.destroy()

    def _poll(self):
        while True:
            try:
                kind, data = self.events.get_nowait()
            except Empty:
                self.root.after(50, self._poll)
                return
            if kind == "progress":
                if not self.stop.is_set():
                    name, sent, expected = data
                    self.bar.configure(maximum=max(1, expected), value=sent)
                    self.status.configure(text=f"{name}    {sent} of {expected} sent")
                continue
            self.cancel.configure(state="disabled")
            self._busy(False)
            if self.closing:
                self.root.destroy()
            elif kind == "error":
                self.status.configure(text="Unable to complete", foreground=COLORS["FAIL"])
                self.note.configure(text=data)
            elif kind == "devices":
                for port in self.ports:
                    port.configure(values=data)
                self.status.configure(text=f"Detected {len(data)} adapter candidates")
                self.note.configure(text="Choose A and B manually. Verify the labels before sending frames.")
            else:
                self._show(*data)
            return

    def _show(self, path, result):
        self.report = Path(path)
        self.open_button.configure(state="normal")
        self.cases = result["cases"]
        verdict = result["verdict"]
        self.status.configure(text=f"Last {MODES[result['mode']].lower()}     /     {verdict}",
                              foreground=COLORS.get(verdict, INK))
        self.note.configure(text=result["reason"] or "Select a case for details or open the full report.")
        for index, case in enumerate(self.cases):
            values = [case[k] for k in ("name", "expected", "sent", "matched", "verdict")]
            self.table.insert("", "end", iid=str(index), values=values, tags=(case["verdict"],))

    def _detail(self, event):
        selected = self.table.selection()
        if selected:
            self.note.configure(text=self.cases[int(selected[0])]["detail"])

    def _open(self):
        try:
            if not webbrowser.open(self.report.resolve(strict=True).as_uri()):
                raise OSError("No browser registered.")
        except OSError as exc:
            messagebox.showerror("Open report", f"{exc}\n{self.report}", parent=self.root)


def launch():
    root = tk.Tk()
    BenchWindow(root)
    root.mainloop()
