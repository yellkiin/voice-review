"""Time composited Word text and two real Voice Review highlights from the same pixel strip."""

import argparse
import csv
import ctypes
import json
from pathlib import Path
import random
import struct
import subprocess
import tempfile
import time

import numpy as np
import psutil
import win32api
import win32con
import win32gui
import win32process
import win32ui
from win32com.client import DispatchEx


def colorref(r, g, b):
    return r | g << 8 | b << 16


class Strip:
    """Read only a narrow piece of the synthetic page, including layered windows."""

    def __init__(self, left, right, top, bottom):
        self.left, self.top = left, top
        self.width, self.height = right - left, bottom - top
        self.screen = win32gui.GetDC(0)
        self.dc = win32ui.CreateDCFromHandle(self.screen)
        self.memory = self.dc.CreateCompatibleDC()
        info = struct.pack(
            "<IiiHHIIiiII", 40, self.width, -self.height, 1, 32, 0, 0, 0, 0, 0, 0
        )
        data = ctypes.c_void_p()
        create = ctypes.windll.gdi32.CreateDIBSection
        create.restype = ctypes.c_void_p
        self.image = create(self.dc.GetSafeHdc(), info, 0, ctypes.byref(data), None, 0)
        if not self.image:
            raise OSError("Cannot allocate sampling strip")
        self.old = win32gui.SelectObject(self.memory.GetSafeHdc(), self.image)
        self.view = np.ctypeslib.as_array(
            (ctypes.c_uint8 * (self.width * self.height * 4)).from_address(data.value)
        ).reshape(self.height, self.width, 4)

    def read(self):
        self.memory.BitBlt(
            (0, 0),
            (self.width, self.height),
            self.dc,
            (self.left, self.top),
            win32con.SRCCOPY | 0x40000000,
        )
        ctypes.windll.gdi32.GdiFlush()
        return self.view

    def close(self):
        win32gui.SelectObject(self.memory.GetSafeHdc(), self.old)
        win32gui.DeleteObject(self.image)
        self.memory.DeleteDC()
        self.dc.DeleteDC()
        win32gui.ReleaseDC(0, self.screen)


def centers(mask, top):
    hits = np.flatnonzero(mask.sum(axis=1) >= 2)
    if hits.size == 0:
        return []
    groups = np.split(hits, np.flatnonzero(np.diff(hits) > 2) + 1)
    return [top + (int(g[0]) + int(g[-1])) / 2 for g in groups if g.size >= 5]


def rows(strip, mark_x, ink_x):
    image = strip.read()
    ts = time.perf_counter()
    blue, green, red = (image[:, mark_x - 55 : mark_x + 55 : 3, i] for i in range(3))
    magenta = (red > 155) & (blue > 115) & (green < 88)
    cyan = (red < 90) & (blue > 155) & (green > 145)
    b, g, r = (
        image[:, ink_x - 50 : ink_x + 50 : 3, i].astype(np.int16) for i in range(3)
    )
    # RGB(255,185,38) alpha-blended over Word's white page.
    yellow = (r > 219) & (r - g >= 9) & (g - b >= 24) & (b > 140) & (g > 193)
    source = [centers(mask, strip.top) for mask in (magenta, cyan)]
    strip.last_sources = source
    return (
        ts,
        ([c[0] for c in source] if all(len(c) == 1 for c in source) else []),
        centers(yellow, strip.top),
    )


def focus_fixture(hwnd, point):
    if win32gui.GetForegroundWindow() == hwnd:
        return
    current = win32api.GetCurrentThreadId()
    active = win32process.GetWindowThreadProcessId(win32gui.GetForegroundWindow())[0]
    attached = (
        ctypes.windll.user32.AttachThreadInput(current, active, True)
        if active != current
        else False
    )
    try:
        win32gui.ShowWindow(hwnd, win32con.SW_SHOWMAXIMIZED)
        if not ctypes.windll.user32.SetForegroundWindow(hwnd):
            ctypes.windll.user32.SwitchToThisWindow(hwnd, True)
    finally:
        if attached:
            ctypes.windll.user32.AttachThreadInput(current, active, False)
    if win32gui.GetForegroundWindow() == hwnd:
        return
    pinned = win32gui.GetWindowLong(hwnd, win32con.GWL_EXSTYLE) & win32con.WS_EX_TOPMOST
    flags = win32con.SWP_NOMOVE | win32con.SWP_NOSIZE | win32con.SWP_SHOWWINDOW
    win32gui.SetWindowPos(hwnd, win32con.HWND_TOPMOST, 0, 0, 0, 0, flags)
    try:
        time.sleep(0.25)
        hit = win32gui.GetAncestor(win32gui.WindowFromPoint(point), 2)
        if hit != hwnd:
            cloaked = ctypes.c_ulong()
            ctypes.windll.dwmapi.DwmGetWindowAttribute(
                hwnd, 14, ctypes.byref(cloaked), 4
            )
            state = (
                win32gui.GetClassName(hwnd),
                win32gui.IsWindowVisible(hwnd),
                win32gui.IsIconic(hwnd),
                cloaked.value,
                win32gui.GetWindowLong(hwnd, win32con.GWL_EXSTYLE),
                win32gui.GetForegroundWindow(),
                ctypes.windll.kernel32.GetCurrentProcessId(),
            )
            raise RuntimeError(
                f"Synthetic Word window {hwnd}, state {state}, bounds {win32gui.GetWindowRect(hwnd)}, "
                f"point {point}, hit {hit} ({win32gui.GetClassName(hit)})"
            )
        win32api.SetCursorPos(point)
        win32api.mouse_event(win32con.MOUSEEVENTF_LEFTDOWN, 0, 0)
        win32api.mouse_event(win32con.MOUSEEVENTF_LEFTUP, 0, 0)
    finally:
        if not pinned:
            win32gui.SetWindowPos(hwnd, win32con.HWND_NOTOPMOST, 0, 0, 0, 0, flags)
    if win32gui.GetForegroundWindow() != hwnd:
        raise RuntimeError("Synthetic Word window did not receive foreground focus")


def compare_frame(source, paint, offset):
    expected = [s + d for s, d in zip(source, offset)]
    return len(paint) == len(expected) and all(
        abs(s - p) <= 2 for s, p in zip(expected, paint)
    )


class ForegroundChanged(RuntimeError):
    pass


def run_trial(index, direction, wheel_count, sample, offset, hwnd, point):
    _, initial, _ = sample()
    start = time.perf_counter()
    frames = []
    sent = 0
    missing = 0
    while True:
        if win32gui.GetForegroundWindow() != hwnd:
            raise ForegroundChanged("Another window took focus during the trial")
        now = time.perf_counter()
        if sent < wheel_count and now - start >= 0.06 * sent:
            if (
                win32gui.GetForegroundWindow() != hwnd
                or win32gui.GetAncestor(win32gui.WindowFromPoint(point), 2) != hwnd
            ):
                raise RuntimeError("Wheel target is no longer the synthetic document")
            pane = win32gui.WindowFromPoint(point)
            while pane and pane != hwnd and win32gui.GetClassName(pane) != "_WwG":
                pane = win32gui.GetParent(pane)
            if not pane or win32gui.GetClassName(pane) != "_WwG":
                raise ForegroundChanged(
                    "The Word text viewport is not under the wheel point"
                )
            win32gui.PostMessage(
                pane,
                win32con.WM_MOUSEWHEEL,
                ((120 * direction) & 65535) << 16,
                (point[0] & 65535) | ((point[1] & 65535) << 16),
            )
            sent += 1
        ts, source, paint = sample()
        if not source:
            missing += 1
            if ts - start > 4:
                raise RuntimeError(
                    f"Trial {index}: lost original Word stripes, foreground={win32gui.GetForegroundWindow()}, host={hwnd}, initial={initial}"
                )
            continue
        frames.append((ts - start, source, paint))
        if sent == wheel_count and ts - start > 0.8:
            recent = [f for f in frames if f[0] > ts - start - 0.1]
            if (
                abs(source[0] - initial[0]) > 4
                and len(recent) >= 3
                and all(
                    f[1] == source and compare_frame(f[1], f[2], offset) for f in recent
                )
            ):
                break
        if ts - start > 5:
            raise RuntimeError(
                f"Trial {index}: did not settle; initial={initial}, last={frames[-1]}, offset={offset}"
            )
        time.sleep(0.001)
    first = next(i for i, f in enumerate(frames) if abs(f[1][0] - initial[0]) > 2)
    stable = max([i + 1 for i, f in enumerate(frames) if f[1] != frames[-1][1]] + [0])
    settled = max(
        [
            i + 1
            for i in range(first, len(frames))
            if not compare_frame(frames[i][1], frames[i][2], offset)
        ]
        + [first]
    )
    last = frames[settled][0]
    elapsed = frames[-1][0]
    stale = hidden = 0
    displacement = []
    motion_ms = (frames[stable][0] - frames[first][0]) * 1000
    motion_visible = motion_aligned = 0
    for (a, s, p), (b, _, _) in zip(frames[first:], frames[first + 1 :]):
        if not p:
            hidden += (b - a) * 1000
        elif not compare_frame(s, p, offset):
            stale += (b - a) * 1000
        if len(p) == len(s) and a <= last:
            displacement.append(
                max(abs(p[i] - s[i] - offset[i]) for i in range(len(s)))
            )
        if a < frames[stable][0]:
            if len(p) == len(s):
                motion_visible += (b - a) * 1000
            if compare_frame(s, p, offset):
                motion_aligned += (b - a) * 1000
    record = dict(
        trial=index,
        direction=direction,
        wheels=wheel_count,
        travel_px=frames[-1][1][0] - initial[0],
        samples=len(frames),
        max_sample_gap_ms=round(
            1000 * max(b[0] - a[0] for a, b in zip(frames, frames[1:])), 3
        ),
        missing_source_samples=missing,
        text_motion_to_aligned_ms=round((last - frames[first][0]) * 1000, 3),
        settled_text_to_aligned_ms=round(max(0, last - frames[stable][0]) * 1000, 3),
        stale_ms=round(stale, 3),
        hidden_ms=round(hidden, 3),
        text_motion_ms=round(motion_ms, 3),
        motion_both_visible_percent=round(100 * motion_visible / motion_ms, 2)
        if motion_ms > 0
        else None,
        motion_both_aligned_percent=round(100 * motion_aligned / motion_ms, 2)
        if motion_ms > 0
        else None,
        max_visible_error_px=max(displacement, default=0),
        sample_interval_ms=round(elapsed * 1000 / (len(frames) - 1), 3),
    )
    return record, frames


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("probe", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--pairs", type=int, default=8)
    parser.add_argument("--idle-seconds", type=float, default=12)
    args = parser.parse_args()
    ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    args.output.mkdir(parents=True, exist_ok=True)
    existing = {
        p.pid
        for p in psutil.process_iter(["name"])
        if p.info["name"].lower() == "winword.exe"
    }
    word = DispatchEx("Word.Application")
    hwnd = int(word.ActiveWindow.Hwnd) if word.Windows.Count else 0
    if not hwnd:
        # DispatchEx creates a new Word instance with no documents.
        process = {
            p.pid
            for p in psutil.process_iter(["name"])
            if p.info["name"].lower() == "winword.exe"
        }
        if len(process - existing) != 1:
            raise RuntimeError("A separate Word process was not created")
    elif win32process.GetWindowThreadProcessId(hwnd)[1] in existing:
        raise RuntimeError("Word did not create an isolated process")
    doc = strip = worker = None
    cursor = win32api.GetCursorPos()
    ctypes.windll.kernel32.SetThreadExecutionState(0x80000003)
    try:
        with tempfile.TemporaryDirectory(prefix="VoiceReview-WordScroll-") as tmp:
            try:
                doc = word.Documents.Add()
                win = doc.ActiveWindow
                hwnd = int(win.Hwnd)
                if win32process.GetWindowThreadProcessId(hwnd)[1] in existing:
                    raise RuntimeError(
                        "The test document is in a pre-existing Word process"
                    )
                word.DisplayAlerts = 0
                word.Visible = True
                win.WindowState = 1
                win.View.Type = 3
                win.View.Zoom.Percentage = 100
                clock_lines = ["ordinary fixture text " + str(i) for i in range(110)]
                phrase = "Review target"
                marker = "M      M"
                prefix = marker + "   ordinary context: "
                targets = (9, 13)
                for i in targets:
                    clock_lines[i] = prefix + phrase + " repeated text"
                text = "\r".join(clock_lines)
                doc.Content.Text = text
                doc.Content.Font.Name = "Consolas"
                doc.Content.Font.Size = 11
                doc.Content.ParagraphFormat.SpaceBefore = 0
                doc.Content.ParagraphFormat.SpaceAfter = 1
                anchor = []
                witnesses = []
                for i, color in zip(targets, ((223, 38, 177), (18, 193, 211))):
                    left = sum(len(s) + 1 for s in clock_lines[:i])
                    witness = doc.Range(left, left + len(marker))
                    witness.Shading.BackgroundPatternColor = colorref(*color)
                    witnesses.append(witness)
                    anchor.append(
                        doc.Range(left + len(prefix), left + len(prefix) + len(phrase))
                    )
                doc.SaveAs2(str(Path(tmp) / "synthetic-scroll.docx"))
                win.VerticalPercentScrolled = 0
                word.Activate()
                worker = subprocess.Popen(
                    [str(args.probe.resolve()), str(hwnd)],
                    stdin=subprocess.PIPE,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                )

                def command(value):
                    worker.stdin.write(value + "\n")
                    worker.stdin.flush()
                    reply = worker.stdout.readline().strip()
                    if not reply:
                        raise RuntimeError("Probe stopped: " + worker.stderr.read())
                    return reply

                bounds = []
                witnesses[0].Select()
                ref_box = [int(n) for n in command("BOX").split()]
                for target in anchor:
                    target.Select()
                    bounds.append([int(n) for n in command("ADD").split()])
                left, top, right, bottom = bounds[0]
                doc.Range(0, 0).Select()
                point = (right + 15, (top + bottom) // 2)
                focus_fixture(hwnd, point)
                win32api.SetCursorPos(point)
                if command("RUN") != "READY":
                    raise RuntimeError("Layer failed to start")
                rect = win32gui.GetWindowRect(hwnd)
                ref_x = (ref_box[0] + ref_box[2]) // 2
                strip = Strip(
                    ref_x - 55,
                    (left + right) // 2 + 50,
                    max(rect[1] + 120, 0),
                    min(rect[3] - 12, win32api.GetSystemMetrics(1)),
                )
                reference_rows = None

                def sample():
                    return rows(
                        strip, ref_x - strip.left, (left + right) // 2 - strip.left
                    )

                def settle_at_top():
                    nonlocal reference_rows
                    if win32gui.GetForegroundWindow() != hwnd:
                        raise ForegroundChanged("Word is not in the foreground")
                    win32api.SetCursorPos(point)
                    win.VerticalPercentScrolled = 0
                    until = time.perf_counter() + 6
                    stable_at = None
                    previous = []
                    while True:
                        ts, src, marks = sample()
                        at_top = reference_rows is None or src == reference_rows
                        ready = (
                            at_top
                            and len(src) == 2
                            and len(marks) == 2
                            and all(abs(s - m) < 8 for s, m in zip(src, marks))
                        )
                        if not ready or src != previous:
                            stable_at = None
                        if ready and stable_at is None:
                            stable_at = ts
                        if ready and ts - stable_at > 0.18:
                            reference_rows = src
                            return [m - s for s, m in zip(src, marks)]
                        previous = src
                        if win32gui.GetForegroundWindow() != hwnd:
                            raise ForegroundChanged(
                                "Foreground changed while resetting test page"
                            )
                        if time.perf_counter() > until:
                            raise RuntimeError(
                                f"Initial paint missing: {bounds}, {src}, {marks}"
                            )
                        time.sleep(0.02)

                trials = []
                interrupted = 0
                unmatched = []
                notch = None
                rng = random.Random(246)
                with (args.output / "frames.csv").open("w", newline="") as output:
                    writer = csv.writer(output)
                    writer.writerow(
                        (
                            "trial",
                            "ms",
                            "word_row_a",
                            "word_row_b",
                            "overlay_row_a",
                            "overlay_row_b",
                        )
                    )
                    for pair in range(args.pairs):
                        for attempt in range(3):
                            try:
                                offset = settle_at_top()
                                pair_data = []
                                for index in (pair * 2, pair * 2 + 1):
                                    time.sleep(rng.uniform(0.021, 0.19))
                                    pair_data.append(
                                        run_trial(
                                            index,
                                            1 if index % 2 else -1,
                                            4 if pair % 2 else 1,
                                            sample,
                                            offset,
                                            hwnd,
                                            point,
                                        )
                                    )
                                travel = [r["travel_px"] for r, _ in pair_data]
                                expected = (
                                    abs(travel[0]) if notch is None else notch
                                ) * pair_data[0][0]["wheels"]
                                if (
                                    max(
                                        abs(travel[0] + expected),
                                        abs(travel[1] - expected),
                                    )
                                    > 2
                                ):
                                    unmatched.append(
                                        {
                                            "pair": pair,
                                            "measured_px": travel,
                                            "expected_px": expected,
                                        }
                                    )
                                    if attempt == 2:
                                        raise RuntimeError(
                                            f"Wheel distance mismatch: {unmatched}"
                                        )
                                    continue
                                if notch is None:
                                    notch = abs(travel[0])
                                break
                            except ForegroundChanged as error:
                                interrupted += 1
                                if attempt == 2:
                                    raise
                                # Yield to the active application. Only resume when Word regains focus.
                                deadline = time.perf_counter() + 1
                                while (
                                    win32gui.GetForegroundWindow() != hwnd
                                    and time.perf_counter() < deadline
                                ):
                                    time.sleep(0.05)
                                if win32gui.GetForegroundWindow() != hwnd:
                                    raise
                                print(
                                    f"Interrupted pair {pair}: {error}; resetting Word view",
                                    flush=True,
                                )
                        for record, frames in pair_data:
                            trials.append(record)
                            for ts, s, p in frames:
                                writer.writerow(
                                    [record["trial"], round(ts * 1000, 3), *s, *p]
                                )
                            print(record, flush=True)
                        output.flush()
                        (args.output / "completed-pairs.json").write_text(
                            json.dumps(trials, indent=2) + "\n", encoding="utf8"
                        )
                # No wheel input or capture calls from the measuring process during this interval.
                time.sleep(1)
                process = psutil.Process(worker.pid)
                cpu_start = process.cpu_times()
                idle_start = time.perf_counter()
                time.sleep(args.idle_seconds)
                cpu_end = process.cpu_times()
                elapsed = time.perf_counter() - idle_start
                cpu_s = (
                    cpu_end.user + cpu_end.system - cpu_start.user - cpu_start.system
                )
                idle = {
                    "wall_s": round(elapsed, 3),
                    "probe_cpu_s": round(cpu_s, 6),
                    "one_core_percent": round(100 * cpu_s / elapsed, 4),
                }
                command("STOP")
                doc_version = str(word.Build)
                view_dpi = ctypes.windll.user32.GetDpiForWindow(hwnd)
                refresh_hz = win32api.EnumDisplaySettings(None, -1).DisplayFrequency
            except RuntimeError:
                if strip is not None:
                    print(
                        "Last witness rows:",
                        getattr(strip, "last_sources", None),
                        "probe x:",
                        ref_x,
                        "Word scroll %:",
                        win.VerticalPercentScrolled,
                        "zoom:",
                        win.View.Zoom.Percentage,
                        flush=True,
                    )
                    print(
                        "Source owner",
                        win32gui.GetAncestor(
                            win32gui.WindowFromPoint((ref_x, (top + bottom) // 2)), 2
                        ),
                        "Wheel owner",
                        win32gui.GetAncestor(win32gui.WindowFromPoint(point), 2),
                        "fixture",
                        hwnd,
                        flush=True,
                    )
                    for item in witnesses:
                        try:
                            reply = win.GetPoint(0, 0, 0, 0, item)
                            print("Word witness GetPoint", reply, flush=True)
                        except Exception as ex:
                            print("Word witness coordinates unavailable", ex)
                raise
            finally:
                if strip:
                    strip.close()
                if worker:
                    if worker.poll() is None:
                        worker.stdin.write("QUIT\n")
                        worker.stdin.flush()
                    _, events = worker.communicate(timeout=10)
                    (args.output / "events.txt").write_text(events, encoding="utf-8")
                    if worker.returncode:
                        print(events, flush=True)
                if doc:
                    doc.Close(False)
                    doc = None
        result = dict(
            word_version=doc_version,
            dpi=view_dpi,
            refresh_hz=refresh_hz,
            reference_gap_px=left - ref_box[2],
            wheel_notch_px=notch,
            discarded_foreground_pairs=interrupted,
            discarded_input_pairs=unmatched,
            idle=idle,
            trials=trials,
        )
        metrics = (
            "settled_text_to_aligned_ms",
            "text_motion_to_aligned_ms",
            "stale_ms",
            "hidden_ms",
            "max_visible_error_px",
            "sample_interval_ms",
            "max_sample_gap_ms",
            "motion_both_visible_percent",
            "motion_both_aligned_percent",
        )

        def summary(group):
            stats = {}
            for metric in metrics:
                values = [r[metric] for r in group if r[metric] is not None]
                if values:
                    stats[metric] = {
                        q: round(float(np.percentile(values, v)), 3)
                        for q, v in [("min", 0), ("p50", 50), ("p95", 95), ("max", 100)]
                    }
            return stats

        result["all"] = summary(trials)
        result["by_wheel_count"] = {
            str(n): summary([r for r in trials if r["wheels"] == n])
            for n in sorted({r["wheels"] for r in trials})
        }
        (args.output / "result.json").write_text(
            json.dumps(result, indent=2) + "\n", encoding="utf8"
        )
        print(json.dumps({k: v for k, v in result.items() if k != "trials"}, indent=2))
    finally:
        ctypes.windll.kernel32.SetThreadExecutionState(0x80000000)
        word.Quit(False)
        if win32api.GetCursorPos() == locals().get("point"):
            win32api.SetCursorPos(cursor)


if __name__ == "__main__":
    main()
