"""Compare the painted overlay with an independently coloured cell or shape in Office."""

import argparse
import ctypes
import json
from pathlib import Path
import subprocess
import tempfile
import time

import numpy as np
import psutil
import win32api
import win32con
import win32gui
import win32process
from win32com.client import DispatchEx

from word_scroll import ForegroundChanged, Strip, colorref, focus_fixture


def measure(host, probe, directory, check_edges):
    excel = host == "Excel"
    exe = "excel.exe" if excel else "powerpnt.exe"
    if any(p.info["name"].lower() == exe for p in psutil.process_iter(["name"])):
        raise RuntimeError(f"{exe} is open. Run this fixture in a separate desktop session.")
    app = DispatchEx(host + ".Application")
    doc = strip = worker = None
    cursor = win32api.GetCursorPos()
    try:
        app.Visible = True
        if excel:
            doc = app.Workbooks.Add()
            sheet = doc.Worksheets(1)
            win = doc.Windows(1)
            app.WindowState = -4137
            anchor = sheet.Range("I16")
            witness = sheet.Range("H16")
            witness.Interior.Color = colorref(210, 33, 184)
            anchor.Value2 = "Review"
            doc.SaveAs(str(directory / "grid.xlsx"))
            hwnd = int(win.Hwnd)
        else:
            doc = app.Presentations.Add()
            slide = doc.Slides.Add(1, 12)
            left, top = doc.PageSetup.SlideWidth / 2, doc.PageSetup.SlideHeight / 2
            witness = slide.Shapes.AddShape(1, left - 60, top, 32, 18)
            witness.Fill.ForeColor.RGB = colorref(210, 33, 184)
            anchor = slide.Shapes.AddShape(1, left, top, 60, 18)
            doc.SaveAs(str(directory / "slide.pptx"))
            win = doc.Windows(1)
            windows = []
            win32gui.EnumWindows(lambda h, _: windows.append(h) if win32gui.GetClassName(h) == "PPTFrameClass"
                                 and win32gui.IsWindowVisible(h) else None, None)
            if len(windows) != 1:
                raise RuntimeError("Expected one visible fixture presentation")
            hwnd = windows[0]
            win32gui.ShowWindow(hwnd, win32con.SW_MAXIMIZE)
            win.View.Zoom = 160
        anchor.Select()
        worker = subprocess.Popen(
            [str(probe), str(hwnd)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, text=True,
        )

        def command(value):
            worker.stdin.write(value + "\n")
            worker.stdin.flush()
            reply = worker.stdout.readline().strip()
            if not reply:
                raise RuntimeError("Probe exited: " + worker.stderr.read())
            return reply

        reference_box = list(map(int, command("ADD").split()))
        x = (reference_box[0] + reference_box[2]) // 2
        y = (reference_box[1] + reference_box[3]) // 2
        point = (x + 5, y + 26)
        focus_fixture(hwnd, point)
        # Maximising or bringing the Office frame forward can relayout the canvas.
        # Resolve the probe point again after the host has presented that view.
        time.sleep(0.35)
        anchor.Select()
        reference_box = list(map(int, command("BOX").split()))
        x = (reference_box[0] + reference_box[2]) // 2
        y = (reference_box[1] + reference_box[3]) // 2
        point = (x + 5, y + 26)
        win32api.SetCursorPos(point)
        pane = win32gui.WindowFromPoint(point)
        if win32gui.GetAncestor(pane, 2) != hwnd:
            raise ForegroundChanged(f"Wheel point {point} is outside {host} {hwnd}, frame={win32gui.GetWindowRect(hwnd)}, hit={pane}")
        print(f"{host} viewport: {win32gui.GetClassName(pane)} {win32gui.GetWindowRect(pane)}", flush=True)
        left, top, right, bottom = win32gui.GetWindowRect(hwnd)
        strip = Strip(max(left, x - 600, 0), min(right, x + 240, win32api.GetSystemMetrics(0)),
                      max(top, y - 450, 0), min(bottom, y + 300, win32api.GetSystemMetrics(1)))

        def sample():
            if win32gui.GetForegroundWindow() != hwnd:
                raise ForegroundChanged(f"{host} fixture lost foreground")
            image = strip.read()[::3, ::3]
            mask = (image[:, :, 0] > 171) & (image[:, :, 0] < 196) & (image[:, :, 1] < 48) & (image[:, :, 2] > 195)
            yy, xx = np.nonzero(mask)
            if not len(xx):
                raise RuntimeError("Coloured fixture witness moved outside the measured area")
            pos = np.array([strip.left + (xx.min() + xx.max()) * 1.5, strip.top + (yy.min() + yy.max()) * 1.5])
            layer = 0
            while True:
                layer = win32gui.FindWindowEx(0, layer, "VoiceReview.HostHighlight", None)
                if not layer:
                    break
                if win32gui.IsWindowVisible(layer) and win32process.GetWindowThreadProcessId(layer)[1] == worker.pid:
                    break
            painted = None
            if layer:
                l, t, r, b = win32gui.GetWindowRect(layer)
                painted = np.array([(l + r) / 2, (t + b) / 2])
            return pos, painted

        command("RUN")
        time.sleep(0.8)
        p, a = sample()
        if a is None:
            raise RuntimeError("Missing stationary highlight")
        offset = a - p
        results = []
        for mode, direction in [("wheel", -1), ("wheel", 1), ("horizontal", 1), ("horizontal", -1)]:
            p, _ = sample()
            start = time.perf_counter()
            sent = 0
            aligned = []
            visible = []
            sources = []
            while (elapsed := time.perf_counter() - start) < 1.0:
                if sent < 3 and elapsed >= sent * 0.065:
                    if mode == "wheel":
                        if win32gui.GetAncestor(win32gui.WindowFromPoint(point), 2) != hwnd:
                            raise RuntimeError("Wheel target changed")
                        win32api.mouse_event(win32con.MOUSEEVENTF_WHEEL, 0, 0, direction * 120)
                    elif excel:
                        win.ScrollColumn = win.ScrollColumn + direction
                    else:
                        win32api.mouse_event(0x1000, 0, 0, direction * 120)  # MOUSEEVENTF_HWHEEL
                    sent += 1
                pos, paint = sample()
                ts = time.perf_counter() - start
                sources.append((ts, pos.copy()))
                if paint is not None:
                    visible.append(ts)
                    if np.max(np.abs(paint - pos - offset)) <= 4:
                        aligned.append(ts)
                time.sleep(0.004)
            travel = sources[-1][1] - p
            if np.max(np.abs(travel)) < 12:
                raise RuntimeError(f"{host} {mode} {direction} did not move: {travel}")
            last_move = max(t for t, pos in sources if np.max(np.abs(pos - sources[-1][1])) > 4)
            settle = max((t for t, _ in sources if t not in aligned), default=0)
            until = max(0.16, last_move)
            interval = [t for t, _ in sources if t <= until]
            results.append(dict(host=host, mode=mode, direction=direction, travel=travel.tolist(), samples=len(sources),
                                visible_percent=round(100 * sum(t in visible for t in interval) / len(interval)),
                                aligned_percent=round(100 * sum(t in aligned for t in interval) / len(interval)),
                                settle_after_motion_ms=round(1000 * max(0, settle - last_move)),
                                final_error=None if paint is None else (paint - pos - offset).tolist()))
        if excel and check_edges:
            command("STOP")
            giant = sheet.Range("B5")
            giant.Value2 = "Large selection"
            giant.ColumnWidth = 120
            giant.RowHeight = 395
            doc.Save()
            win.Zoom = 200
            giant.Select()
            win.ScrollColumn = 2
            win.ScrollRow = 5
            pane = win.Panes.Item(1)
            initial = list(map(int, command("BOX").split()))
            point = ((initial[0] + initial[2]) // 2, (initial[1] + initial[3]) // 2)
            win32api.SetCursorPos(point)
            for axis, flag, delta in [(1, win32con.MOUSEEVENTF_WHEEL, -120), (0, 0x1000, 120)]:
                if win32gui.GetAncestor(win32gui.WindowFromPoint(point), 2) != hwnd:
                    raise ForegroundChanged("Lost Excel fixture before edge test")
                win32api.mouse_event(flag, 0, 0, delta)
                time.sleep(0.2)
                origin = (pane.PointsToScreenPixelsX(int(giant.Left)), pane.PointsToScreenPixelsY(int(giant.Top)))
                box = list(map(int, command("BOX").split()))
                if origin[axis] >= box[axis] or not (box[0] <= point[0] < box[2] and box[1] <= point[1] < box[3]):
                    raise RuntimeError(f"Partially visible large cell lost its highlight: {origin}, {box}")
                for px, py in [(box[0] + 1, box[1] + 1), (box[2] - 2, box[3] - 2)]:
                    hit = win.RangeFromPoint(px, py)
                    if not hit or hit.Address != giant.Address:
                        raise RuntimeError(f"Highlight left the visible cell at {px}, {py}")
            print("PASS large cell clipped at the upper, left, lower and right viewport edges", flush=True)
        return results
    finally:
        if worker:
            if worker.poll() is None:
                worker.stdin.write("QUIT\n")
                worker.stdin.flush()
            _, events = worker.communicate(timeout=12)
            if events:
                print(events.rstrip())
        if strip:
            strip.close()
        if doc:
            if excel:
                doc.Close(False)
            else:
                doc.Saved = True
                doc.Close()
        app.Quit()
        win32api.SetCursorPos(cursor)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("probe", type=Path, help="tests/perf/word_scroll_probe.cpp linked with the product")
    parser.add_argument("--hosts", nargs="+", choices=["Excel", "PowerPoint"], default=["Excel", "PowerPoint"])
    parser.add_argument("--observe", action="store_true", help="print measurements without acceptance thresholds")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--pairs", type=int, default=1)
    parser.add_argument("--check-edges", action="store_true", help="also pan a cell larger than the grid")
    args = parser.parse_args()
    # Some pywin32 builds establish process DPI awareness while importing win32ui.
    # Choose physical coordinates on this measuring thread in either case.
    ctypes.windll.user32.SetThreadDpiAwarenessContext(ctypes.c_void_p(-4))
    with tempfile.TemporaryDirectory(prefix="VoiceReview-OfficeScroll-") as temp:
        rows = []
        for i in range(args.pairs):
            for name in args.hosts:
                for attempt in range(3):
                    work = Path(temp) / f"{name}-{i}-{attempt}"
                    work.mkdir()
                    try:
                        rows.extend(measure(name, args.probe.resolve(), work, args.check_edges))
                        break
                    except ForegroundChanged as error:
                        if attempt == 2:
                            raise
                        print(f"Interrupted trial: {error}", flush=True)
                print(json.dumps(rows[-4:], indent=2), flush=True)
        if args.output:
            args.output.parent.mkdir(parents=True, exist_ok=True)
            args.output.write_text(json.dumps(rows, indent=2) + "\n", encoding="utf-8")
        if not args.observe and any(
            r["visible_percent"] < 75 or r["settle_after_motion_ms"] > 125
            or r["final_error"] is None or max(map(abs, r["final_error"])) > 4 for r in rows
        ):
            raise SystemExit("Overlay did not follow the moving document")
