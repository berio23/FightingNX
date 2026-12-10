"""FightingNX desktop installer. The build runs in a separate process (tools/win/installer_build.py).

The window is a boxing ring seen from ringside: Fight Night Champion's blue canvas, red / white / blue ropes, a red
and a blue corner. The build's stages are the rounds of the fight; the bell rings at the start and at the end.
"""

import ctypes
import math
import os
from pathlib import Path
from queue import Empty, Queue
import random
import struct
import subprocess
import sys
import tempfile
import threading
import time
import tkinter as tk
from tkinter import filedialog, messagebox
import tkinter.font as tkfont
import wave
import webbrowser

from installer_build import ROOT, OUT, SD_ROOT, FORWARDER_GUIDE, installed_folder, validate_game

# ---- the ring's colours ---------------------------------------------------------------------------------------
ARENA = "#0D1A2E"        # the dark arena around the ring
CROWD = ("#14243C", "#182A45", "#1D314F")
SPOT = "#2C4468"         # the spotlight's brightest cone
MAT = "#2A5C9A"          # Fight Night Champion's blue canvas
MAT_EDGE = "#234F86"
MAT_PAINT = "#3A72B5"    # the logo painted on the canvas
APRON = "#101F36"
ROPE_RED, ROPE_WHITE, ROPE_BLUE = "#C4162F", "#E9E6DF", "#1E3F7C"
STEEL = "#AEB6C2"
GOLD = "#D9A93B"         # the belt: only the main action and the round
GOLD_HOT = "#E8BE5A"
TEXT = "#EEF1F5"
MUTED = "#9DB0C9"
FIELD = "#14243C"
FIELD_LINE = "#2A3E5E"

AUTHOR = "berio23"
AUTHOR_URL = "https://github.com/berio23"
REPO_URL = "https://github.com/berio23/FightingNX"

W, H = 920, 660         # logical size; drawn at the screen's scale
LOG_H = 230

# The build's stages (installer_build.py, "::stage::" lines) are the rounds; the last line means the fight is won.
ROUNDS = ("Checking your build tools", "Preparing build dependencies", "Recompiling your game",
          "Building the shader tools", "Extracting the shaders from your game files",
          "Translating captured shaders for Switch", "Building the Switch app", "Preparing the SD card folder")
DONE_STAGE = "Switch folder ready"


def reduced_motion():
    """Windows' "Show animations in Windows" off (SPI_GETCLIENTAREAANIMATION): no motion."""
    try:
        on = ctypes.c_bool(True)
        ctypes.windll.user32.SystemParametersInfoW(0x1042, 0, ctypes.byref(on), 0)
        return not on.value
    except (AttributeError, OSError):
        return False


def blend(a, b, t):
    """The colour t of the way from a to b (#rrggbb)."""
    pa = [int(a[i:i + 2], 16) for i in (1, 3, 5)]
    pb = [int(b[i:i + 2], 16) for i in (1, 3, 5)]
    return "#" + "".join(f"{round(x + (y - x) * t):02x}" for x, y in zip(pa, pb))


def bell_sound(strikes):
    """A boxing bell, synthesised (no sound file): inharmonic partials with a long decay, struck `strikes` times."""
    path = Path(tempfile.gettempdir()) / f"fightingnx-bell-{strikes}.wav"
    if path.is_file():
        return path
    rate, length = 22050, 1.0 + 0.32 * (strikes - 1) + 1.4
    partials = ((1.0, 1.0), (2.01, 0.55), (2.76, 0.45), (5.40, 0.18), (8.93, 0.08))
    f0 = 880.0
    frames = bytearray()
    for n in range(int(rate * length)):
        t = n / rate
        v = 0.0
        for k in range(strikes):
            s = t - 0.32 * k
            if s < 0:
                continue
            for ratio, gain in partials:
                v += gain * math.exp(-s * (2.2 + ratio * 0.9)) * math.sin(2 * math.pi * f0 * ratio * s)
        frames += struct.pack("<h", max(-32767, min(32767, int(v * 6500))))
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(bytes(frames))
    return path


def ring_bell(strikes):
    def play():
        try:
            import winsound
            winsound.PlaySound(str(bell_sound(strikes)), winsound.SND_FILENAME | winsound.SND_ASYNC)
        except (ImportError, RuntimeError, OSError):
            pass
    threading.Thread(target=play, daemon=True).start()


class RingInstaller:
    def __init__(self, window):
        self.window = window
        self.s = window.winfo_fpixels("1i") / 96.0  # the screen's scale (the process is DPI aware)
        self.still = reduced_motion()
        self.events = Queue()
        self.busy = False
        self.round = -1
        self.log_open = False
        self.started = 0.0
        self.update_folder = None
        self.spot = 0.35        # the spotlight: dim until the fight starts
        self.rope_kick = None   # when the ropes were last hit (time.monotonic())

        families = set(tkfont.families(window))
        display = "Bahnschrift SemiBold Condensed" if "Bahnschrift SemiBold Condensed" in families else "Segoe UI Semibold"
        body = "Bahnschrift" if "Bahnschrift" in families else "Segoe UI"
        self.f_logo = tkfont.Font(family=display, size=52)
        self.f_round = tkfont.Font(family=display, size=26)
        self.f_clock = tkfont.Font(family=display, size=18)
        self.f_sub = tkfont.Font(family=body, size=13)
        self.f_label = tkfont.Font(family=body, size=10)
        self.f_small = tkfont.Font(family=body, size=9)
        self.f_button = tkfont.Font(family=display, size=17)
        self.f_log = tkfont.Font(family="Consolas", size=9)

        window.title("FightingNX")
        window.configure(bg=ARENA)
        window.resizable(False, False)
        self.canvas = tk.Canvas(window, width=self.px(W), height=self.px(H), bg=ARENA, highlightthickness=0)
        self.canvas.pack(side="top")
        self.game = tk.StringVar()
        devkit = os.environ.get("DEVKITPRO", "")
        self.devkit = tk.StringVar(value=devkit if Path(devkit).is_absolute() and Path(devkit).exists()
                                   else r"C:\devkitPro")
        self.overclock = tk.BooleanVar(value=True)
        self.draw_arena()
        self.draw_ring()
        self.draw_controls()
        self.make_log()
        self.game.trace_add("write", lambda *_: self.refresh())
        self.devkit.trace_add("write", lambda *_: self.refresh())
        self.show_idle()
        self.refresh()
        window.protocol("WM_DELETE_WINDOW", self.close)
        window.after(80, self.read_events)
        window.after(16, self.animate)

    # ---- geometry helpers ---------------------------------------------------------------------------------------
    def px(self, v):
        return int(round(v * self.s))

    def P(self, *xy):
        return [v * self.s for v in xy]

    # ---- the arena: crowd and spotlight ---------------------------------------------------------------------------
    def draw_arena(self):
        c = self.canvas
        rng = random.Random(1972)  # the same crowd every time
        for row in range(14):
            y = 14 + row * 10
            for _ in range(70 + row * 6):
                x = rng.uniform(0, W)
                r = rng.uniform(1.4, 2.6) + row * 0.06
                c.create_oval(*self.P(x - r, y - r, x + r, y + r), fill=rng.choice(CROWD), outline="")
        # Three nested cones from the lights above the ring to its canvas.
        self.cones = []
        for k, widen in enumerate((1.0, 0.72, 0.45)):
            top = 34 * widen + 10
            pts = self.P(W / 2 - top, 0, W / 2 + top, 0, W / 2 + 330 * widen + 40, 176, W / 2 - 330 * widen - 40, 176)
            self.cones.append((c.create_polygon(*pts, fill=ARENA, outline=""), (k + 1) / 3))
        self.clock = c.create_text(*self.P(W / 2, 112), text="", fill=MUTED, font=self.f_clock)
        self.paint_spot()

    def paint_spot(self):
        for cone, depth in self.cones:
            self.canvas.itemconfigure(cone, fill=blend(ARENA, SPOT, self.spot * depth))

    # ---- the ring ---------------------------------------------------------------------------------------------------
    BACK_Y, FRONT_Y = 176, 404
    BACK_X, FRONT_X = (214, 706), (66, 854)
    BACK_ROPES = (13, 26, 39)       # rope heights above the canvas at the back posts
    FRONT_ROPES = (20, 40, 60)      # and at the front posts
    ROPE_COLOURS = (ROPE_BLUE, ROPE_WHITE, ROPE_RED)  # bottom to top

    def draw_ring(self):
        c = self.canvas
        bl, br = (self.BACK_X[0], self.BACK_Y), (self.BACK_X[1], self.BACK_Y)
        fl, fr = (self.FRONT_X[0], self.FRONT_Y), (self.FRONT_X[1], self.FRONT_Y)
        # The back ropes first (behind everything), then the canvas.
        self.back_ropes = [c.create_line(*self.P(bl[0], bl[1] - h, br[0], br[1] - h), fill=col, width=self.px(2))
                           for h, col in zip(self.BACK_ROPES, self.ROPE_COLOURS)]
        c.create_polygon(*self.P(*bl, *br, *fr, *fl), fill=MAT, outline=MAT_EDGE, width=self.px(2))
        c.create_polygon(*self.P(*fl, *fr, fr[0], fr[1] + 26, fl[0], fl[1] + 26), fill=APRON, outline="")
        # The logo painted on the canvas, and the status written on it.
        c.create_text(*self.P(W / 2, 214), text="FightingNX", fill=MAT_PAINT, font=self.f_logo)
        self.headline = c.create_text(*self.P(W / 2, 270), text="", fill=TEXT, font=self.f_round)
        self.subline = c.create_text(*self.P(W / 2, 292), text="", fill=TEXT, font=self.f_sub, width=self.px(600),
                                     justify="center", anchor="n")
        # The side ropes run from the back posts to the front ones; the front ropes cross in front of the canvas.
        self.side_ropes, self.front_ropes = [], []
        for hb, hf, col in zip(self.BACK_ROPES, self.FRONT_ROPES, self.ROPE_COLOURS):
            for back, front in ((bl, fl), (br, fr)):
                self.side_ropes.append((c.create_line(0, 0, 0, 0, fill=col, width=self.px(2.5), smooth=True),
                                        back, front, hb, hf))
            self.front_ropes.append((c.create_line(0, 0, 0, 0, fill=col, width=self.px(3.5), smooth=True), hf))
        # The posts and their corner pads: red and blue diagonally opposite, the other two neutral (white).
        for (x, y), height, pad, w in ((bl, 48, ROPE_RED, 7), (br, 48, ROPE_WHITE, 7),
                                       (fl, 74, ROPE_WHITE, 11), (fr, 74, ROPE_BLUE, 11)):
            c.create_rectangle(*self.P(x - w / 2, y - height, x + w / 2, y + 6), fill=STEEL, outline="")
            c.create_rectangle(*self.P(x - w, y - height + 4, x + w, y - 4), fill=pad, outline="")
        self.place_ropes(0.0)

    def place_ropes(self, bounce):
        """The ropes with their sag; bounce (pixels) moves their middles, as when a fighter hits them."""
        c = self.canvas
        for line, back, front, hb, hf in self.side_ropes:
            x0, y0 = back[0], back[1] - hb
            x1, y1 = front[0], front[1] - hf
            mx, my = (x0 + x1) / 2, (y0 + y1) / 2 + bounce * 0.4
            c.coords(line, *self.P(x0, y0, mx, my, x1, y1))
        for line, hf in self.front_ropes:
            y = self.FRONT_Y - hf
            c.coords(line, *self.P(self.FRONT_X[0], y, W / 2, y + bounce, self.FRONT_X[1], y))
        for line, h in zip(self.back_ropes, self.BACK_ROPES):
            y = self.BACK_Y - h
            c.coords(line, *self.P(self.BACK_X[0], y, self.BACK_X[1], y))

    # ---- the controls on the apron ---------------------------------------------------------------------------------
    def draw_controls(self):
        c = self.canvas
        self.fields = []
        y = 452
        for label, var in (("Your extracted game folder (default.xex, data, databigs)", self.game),
                           ("devkitPro (the setup installed it here)", self.devkit)):
            c.create_text(*self.P(66, y), text=label, fill=MUTED, font=self.f_label, anchor="w")
            entry = tk.Entry(self.window, textvariable=var, bg=FIELD, fg=TEXT, insertbackground=TEXT, relief="flat",
                             font=self.f_sub, highlightthickness=1, highlightbackground=FIELD_LINE,
                             highlightcolor=GOLD, disabledbackground=APRON, disabledforeground=MUTED)
            c.create_window(*self.P(66, y + 26), window=entry, anchor="w", width=self.px(520), height=self.px(32))
            browse = tk.Button(self.window, text="Browse", command=lambda v=var, l=label: self.browse(v, l),
                               bg="#1E3352", fg=TEXT, activebackground="#29466F", activeforeground=TEXT,
                               relief="flat", font=self.f_label, cursor="hand2", bd=0)
            c.create_window(*self.P(596, y + 26), window=browse, anchor="w", width=self.px(86), height=self.px(32))
            self.fields += [entry, browse]
            y += 66
        # The start button: the belt's gold, drawn on the canvas.
        x0, y0, x1, y1 = 700, 466, 854, 544
        self.button = c.create_rectangle(*self.P(x0, y0, x1, y1), fill=GOLD, outline="")
        self.button_text = c.create_text(*self.P((x0 + x1) / 2, (y0 + y1) / 2), text="Start the build",
                                         fill=ARENA, font=self.f_button)
        for item in (self.button, self.button_text):
            c.tag_bind(item, "<Button-1>", lambda _: self.start())
            c.tag_bind(item, "<Enter>", lambda _: self.hover(True))
            c.tag_bind(item, "<Leave>", lambda _: self.hover(False))
        update = tk.Button(self.window, text="Update from SD…", command=self.choose_update,
                           bg="#1E3352", fg=TEXT, activebackground="#29466F", activeforeground=TEXT,
                           relief="flat", font=self.f_label, cursor="hand2", bd=0)
        c.create_window(*self.P(700, 568), window=update, anchor="w", width=self.px(154), height=self.px(32))
        self.fields.append(update)
        # The overclock question (the mod menu switches it later).
        check = tk.Checkbutton(self.window, variable=self.overclock, text="Overclock the Switch while FightingNX runs",
                               bg=ARENA, fg=TEXT, activebackground=ARENA, activeforeground=TEXT, selectcolor=FIELD,
                               font=self.f_label, bd=0, highlightthickness=0, cursor="hand2")
        c.create_window(*self.P(62, 590), window=check, anchor="w")
        self.fields.append(check)
        c.create_text(*self.P(86, 602), anchor="nw", fill=MUTED, font=self.f_small, width=self.px(560),
                      text="Recommended for smooth 60 fps fights. While you play: CPU 1785, GPU 768 and memory "
                           "1600 MHz, speeds from Nintendo's own clock tables. Switch it any time in the game's mod menu.")
        # The two links along the bottom.
        self.log_link = c.create_text(*self.P(66, 646), anchor="w", text="Show the build log", fill=MUTED,
                                      font=self.f_label)
        self.sd_link = c.create_text(*self.P(854, 646), anchor="e", text="Open the SD card folder", fill=MUTED,
                                     font=self.f_label)
        c.tag_bind(self.log_link, "<Button-1>", lambda _: self.toggle_log())
        c.tag_bind(self.sd_link, "<Button-1>", lambda _: self.open_sd())
        # The credit, between the two links: whose recomp this is, with links to the author and the repository.
        by = c.create_text(*self.P(W / 2 - 4, 646), anchor="e", text="A recomp by", fill=MUTED, font=self.f_label)
        author = c.create_text(*self.P(W / 2 + 2, 646), anchor="w", text=AUTHOR, fill=GOLD, font=self.f_label)
        x_end = c.bbox(author)[2] / self.s
        dot = c.create_text(*self.P(x_end + 8, 646), anchor="w", text="·", fill=MUTED, font=self.f_label)
        repo = c.create_text(*self.P(c.bbox(dot)[2] / self.s + 8, 646), anchor="w", text="FightingNX on GitHub",
                             fill=GOLD, font=self.f_label)
        # Centre the whole line between the two other links.
        x0, x1 = c.bbox(by)[0], c.bbox(repo)[2]
        for item in (by, author, dot, repo):
            c.move(item, self.px(W / 2) - (x0 + x1) / 2, 0)
        c.tag_bind(author, "<Button-1>", lambda _: webbrowser.open(AUTHOR_URL))
        c.tag_bind(repo, "<Button-1>", lambda _: webbrowser.open(REPO_URL))
        for link in (self.log_link, self.sd_link, author, repo):
            c.tag_bind(link, "<Enter>", lambda _, l=link: c.config(cursor="hand2"))
            c.tag_bind(link, "<Leave>", lambda _: c.config(cursor=""))

    def make_log(self):
        frame = tk.Frame(self.window, bg=APRON)
        self.log = tk.Text(frame, height=12, wrap="word", font=self.f_log, bg=APRON, fg="#D6DEEA", borderwidth=0,
                           padx=self.px(14), pady=self.px(10), state="disabled", highlightthickness=0,
                           insertbackground=TEXT)
        scroll = tk.Scrollbar(frame, orient="vertical", command=self.log.yview)
        self.log.configure(yscrollcommand=scroll.set)
        scroll.pack(side="right", fill="y")
        self.log.pack(side="left", fill="both", expand=True)
        self.log_frame = frame

    # ---- state ------------------------------------------------------------------------------------------------------
    def ready(self):
        return not self.busy and bool(self.game.get().strip()) and bool(self.devkit.get().strip())

    def refresh(self):
        for field in self.fields:
            field.configure(state="disabled" if self.busy else "normal")
        on = self.ready()
        self.canvas.itemconfigure(self.button, fill=GOLD if on else "#33445F")
        self.canvas.itemconfigure(self.button_text, fill=ARENA if on else "#7A8BA5",
                                  text="In the ring..." if self.busy else "Start the build")
        installed = self.update_folder or SD_ROOT / "switch/fnc-nx"
        self.canvas.itemconfigure(self.sd_link, fill=GOLD if (installed / "fnc-nx.nro").is_file()
                                  and not self.busy else "#4E6280")
        if not self.busy and self.round < 0:
            self.show_idle()

    def hover(self, inside):
        if self.ready():
            self.canvas.itemconfigure(self.button, fill=GOLD_HOT if inside else GOLD)
            self.canvas.config(cursor="hand2" if inside else "")

    def say(self, headline, subline, colour=TEXT):
        self.canvas.itemconfigure(self.headline, text=headline, fill=colour)
        self.canvas.itemconfigure(self.subline, text=subline)

    def show_idle(self):
        if self.game.get().strip():
            self.say("Ready when you are", "The first build takes 30 to 60 minutes. Later builds reuse what is "
                                           "already done.")
        else:
            self.say("Choose your game folder", "Your own Fight Night Champion dump: the folder with default.xex, "
                                                "data and databigs. Nothing of the game is ever uploaded.")

    def browse(self, var, label):
        path = filedialog.askdirectory(parent=self.window, title=label)
        if path:
            var.set(path)

    def toggle_log(self):
        self.log_open = not self.log_open
        if self.log_open:
            self.log_frame.pack(side="top", fill="both", expand=True)
            self.window.geometry(f"{self.px(W)}x{self.px(H + LOG_H)}")
        else:
            self.log_frame.pack_forget()
            self.window.geometry(f"{self.px(W)}x{self.px(H)}")
        self.canvas.itemconfigure(self.log_link, text="Hide the build log" if self.log_open else "Show the build log")

    def open_sd(self):
        installed = self.update_folder or SD_ROOT / "switch/fnc-nx"
        if (installed / "fnc-nx.nro").is_file() and not self.busy:
            os.startfile(self.update_folder or SD_ROOT / "switch")

    def append(self, line):
        self.log.configure(state="normal")
        self.log.insert("end", line)
        self.log.see("end")
        self.log.configure(state="disabled")

    # ---- the fight --------------------------------------------------------------------------------------------------
    def start(self):
        if not self.ready():
            return
        game, devkit = Path(self.game.get().strip()), Path(self.devkit.get().strip())
        try:
            validate_game(game)
        except (OSError, ValueError) as error:
            self.say("Check the game folder", str(error), ROPE_RED)
            return
        self.start_build(game, devkit, update_folder=None)

    def choose_update(self):
        if self.busy:
            return
        devkit = self.devkit.get().strip()
        if not devkit:
            self.say("Choose the devkitPro folder", "Use the folder that setup installed.", ROPE_RED)
            return
        path = filedialog.askdirectory(parent=self.window, title="Select the SD card or switch/fnc-nx to update")
        if not path:
            return
        try:
            dest = installed_folder(Path(path))
        except (OSError, ValueError) as error:
            self.say("Check the SD card folder", str(error), ROPE_RED)
            return
        self.start_build(dest / "game_root", Path(devkit), update_folder=dest)

    def start_build(self, game, devkit, *, update_folder):
        self.update_folder = update_folder
        self.busy = True
        self.round = 0
        self.started = time.monotonic()
        self.say(f"Round 1 of {len(ROUNDS)}", "Getting into the ring...", GOLD)
        self.refresh()
        ring_bell(1)
        self.fade_spot(1.0)
        overclock = "on" if self.overclock.get() else "off"
        threading.Thread(target=self.run, args=(game, devkit, update_folder, overclock), daemon=True).start()

    def run(self, game, devkit, update_folder, overclock):
        result = 1
        try:
            OUT.mkdir(parents=True, exist_ok=True)
            python = Path(sys.executable)
            if python.name.lower() == "pythonw.exe":
                python = python.with_name("python.exe")
            command = [str(python), "-u", str(Path(__file__).with_name("installer_build.py")), "build",
                       "--devkitpro", str(devkit.resolve())]
            if update_folder is None:
                command.extend(("--game", str(game.resolve()), "--overclock", overclock))
            else:
                command.extend(("--update", str(update_folder)))
            with (OUT / "installer.log").open("w", encoding="utf-8") as log:
                with subprocess.Popen(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                      text=True, errors="replace", creationflags=subprocess.CREATE_NO_WINDOW) as process:
                    for line in process.stdout:
                        log.write(line)
                        self.events.put(("stage", line.removeprefix("::stage::").strip())
                                        if line.startswith("::stage::") else ("log", line))
                    result = process.wait()
        except OSError as error:
            self.events.put(("log", f"{error}\n"))
        self.events.put(("done", result))

    def enter_round(self, stage):
        if stage == DONE_STAGE:
            return
        if stage in ROUNDS:
            n = ROUNDS.index(stage)
        elif stage == "Reusing the local Switch shaders":
            n = ROUNDS.index("Translating captured shaders for Switch")
        else:
            n = max(self.round, 0)
        self.round = n
        self.say(f"Round {n + 1} of {len(ROUNDS)}", stage, GOLD)
        self.rope_kick = time.monotonic()

    def finish(self, code):
        self.busy = False
        if code == 0:
            self.round = len(ROUNDS)
            if self.update_folder is not None:
                self.say("Your SD card is updated", "Eject the SD card in Windows, then start FightingNX on your Switch.",
                         GOLD)
            else:
                self.say("Your Switch build is ready",
                         "Copy the switch folder to the root of your SD card. For all 4 CPU cores, make the HOME menu "
                         "icon next: the steps are in the build log.", GOLD)
                self.append("\nOptional, recommended: a HOME menu icon gives the game all 4 CPU cores.\n"
                            + FORWARDER_GUIDE.split("\n\n", 1)[1])
            ring_bell(3)
            self.rope_kick = time.monotonic()
        else:
            last = min(max(self.round, 0), len(ROUNDS) - 1) + 1
            self.say(f"Stopped in round {last}", "The build log below says why. Start it again: it continues "
                                                 "from where it stopped.", "#E0485D")
            if not self.log_open:
                self.toggle_log()
        self.refresh()

    def read_events(self):
        try:
            for _ in range(200):
                kind, value = self.events.get_nowait()
                if kind == "log":
                    self.append(value)
                elif kind == "stage":
                    self.append(f"\n== {value}\n")
                    self.enter_round(value)
                else:
                    self.finish(value)
        except Empty:
            pass
        self.window.after(80, self.read_events)

    # ---- motion -----------------------------------------------------------------------------------------------------
    def fade_spot(self, target):
        if self.still:
            self.spot = target
            self.paint_spot()
            return
        start, t0 = self.spot, time.monotonic()

        def step():
            t = min(1.0, (time.monotonic() - t0) / 0.5)
            self.spot = start + (target - start) * (1 - (1 - t) ** 3)
            self.paint_spot()
            if t < 1.0:
                self.window.after(16, step)
        step()

    def animate(self):
        # The ropes after a hit: a damped swing, about a second.
        if self.rope_kick is not None and not self.still:
            t = time.monotonic() - self.rope_kick
            if t < 1.2:
                self.place_ropes(9.0 * math.exp(-t * 3.2) * math.sin(t * 2 * math.pi * 2.6))
            else:
                self.place_ropes(0.0)
                self.rope_kick = None
        # The fight clock while the build runs.
        if self.busy:
            seconds = int(time.monotonic() - self.started)
            self.canvas.itemconfigure(self.clock, text=f"{seconds // 60}:{seconds % 60:02d}")
        self.window.after(16, self.animate)

    def close(self):
        if self.busy:
            messagebox.showinfo("The build is still running", "Closing now would stop it. You can start it again "
                                "later: it continues where it stopped.", parent=self.window)
            return
        self.window.destroy()


def main():
    try:
        ctypes.windll.shcore.SetProcessDpiAwareness(1)  # sharp text on scaled screens
    except (AttributeError, OSError):
        pass
    window = tk.Tk()
    RingInstaller(window)
    window.mainloop()


if __name__ == "__main__":
    main()
