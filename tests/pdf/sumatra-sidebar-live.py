"""Real Windows sidebar and SumatraPDF recording test. Uses the default microphone briefly.

Run python tests/pdf/sumatra-sidebar-live.py <path to VoiceReview.exe>.
Dependencies: PyMuPDF, Pillow, NumPy, pywin32, Windows PowerShell and SumatraPDF.
"""
import argparse
from contextlib import closing
import ctypes
import hashlib
import os
from pathlib import Path
import sqlite3
import subprocess
import tempfile
import threading
import time

import numpy as np
import pymupdf
from PIL import ImageGrab
import win32api
import win32con
import win32gui
import win32process
import pywintypes


def wait_for(check, timeout=10):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        value = check()
        if value:
            return value
        time.sleep(0.08)
    raise AssertionError(f"Timed out waiting for {check.__name__}")


def window_where(predicate):
    matches = []
    win32gui.EnumWindows(lambda h, _: matches.append(h) if predicate(h) else None, None)
    return matches[0] if matches else None


def floating(window):
    assert win32gui.IsWindowVisible(window), "sidebar disappeared"
    assert win32gui.GetWindowLong(window, win32con.GWL_EXSTYLE) & win32con.WS_EX_TOPMOST, "covered sidebar"


def control(window, action):
    floating(window)
    script = Path(__file__).with_suffix(".ps1")
    with subprocess.Popen(["powershell.exe", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
                           "-File", str(script), "-WindowId", str(window), "-Action", action],
                          stderr=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW) as result:
        deadline = time.monotonic() + 11
        while result.poll() is None:
            if time.monotonic() > deadline:
                result.kill()
                raise AssertionError(f"Timeout during {action}")
            floating(window)
            time.sleep(.1)
        if result.returncode:
            raise AssertionError(result.stderr.read().decode("utf-8", errors="replace"))


def pick_pdf(panel, pid, source):
    script = Path(__file__).with_suffix(".ps1")
    with subprocess.Popen(["powershell.exe", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
                           "-File", str(script), "-WindowId", str(panel), "-Action", "open"],
                          creationflags=subprocess.CREATE_NO_WINDOW) as click:
        picker = wait_for(lambda: window_where(lambda h: win32process.GetWindowThreadProcessId(h)[1] == pid
                                                and win32gui.GetClassName(h) == "#32770"
                                                and win32gui.IsWindowVisible(h)))
        def filename():
            edits = []
            win32gui.EnumChildWindows(picker, lambda h, _: edits.append(h) if
                                      win32gui.GetClassName(h) == "Edit" and win32gui.IsWindowVisible(h)
                                      else None, None)
            return edits[-1] if edits else None
        try:
            field = wait_for(filename)
            if win32gui.GetForegroundWindow() != picker:
                # Give the file picker the same focus as a user's click on its edit field.
                l, t, r, b = win32gui.GetWindowRect(field)
                spot = ((l + r) // 2, (t + b) // 2)
                assert win32gui.WindowFromPoint(spot) == field
                original = win32api.GetCursorPos()
                win32api.SetCursorPos(spot)
                try:
                    win32api.mouse_event(win32con.MOUSEEVENTF_LEFTDOWN, 0, 0)
                    win32api.mouse_event(win32con.MOUSEEVENTF_LEFTUP, 0, 0)
                    wait_for(lambda: win32gui.GetForegroundWindow() == picker, 2)
                finally:
                    if win32api.GetCursorPos() == spot:
                        win32api.SetCursorPos(original)
            win32gui.SendMessage(field, win32con.WM_SETTEXT, 0, str(source))
            win32gui.PostMessage(picker, win32con.WM_COMMAND, win32con.IDOK, 0)
            wait_for(lambda: not win32gui.IsWindowVisible(picker))
            assert click.wait(4) == 0
        finally:
            if win32gui.IsWindow(picker):
                win32gui.PostMessage(picker, win32con.WM_CLOSE, 0, 0)


def focus_reader(window):
    if win32gui.GetForegroundWindow() == window:
        return
    try:
        win32gui.SetForegroundWindow(window)
    except pywintypes.error:
        pass
    if win32gui.GetForegroundWindow() == window:
        return
    original = win32gui.GetCursorPos()
    l, t, r, b = win32gui.GetWindowRect(window)
    point = (l + (r-l)//2, t + (b-t)//2)
    flags = win32con.SWP_NOACTIVATE | win32con.SWP_NOSIZE | win32con.SWP_NOMOVE
    win32gui.SetWindowPos(window, win32con.HWND_TOPMOST, 0, 0, 0, 0, flags)
    try:
        assert win32gui.GetAncestor(win32gui.WindowFromPoint(point), 2) == window
        win32api.SetCursorPos(point)
        win32api.mouse_event(win32con.MOUSEEVENTF_LEFTDOWN, 0, 0)
        win32api.mouse_event(win32con.MOUSEEVENTF_LEFTUP, 0, 0)
        wait_for(lambda: win32gui.GetForegroundWindow() == window, 2)
    finally:
        if win32gui.GetCursorPos() == point:
            win32api.SetCursorPos(original)
        win32gui.SetWindowPos(window, win32con.HWND_NOTOPMOST, 0, 0, 0, 0, flags)


def synthetic_pdf(source):
    with pymupdf.open() as doc:
        doc.set_metadata({"title": "Research report - A [rev. 2]"})
        for index in range(3):
            page = doc.new_page(width=400, height=600)
            for y in (62, 126):
                page.draw_rect((40, y - 11, 50, y - 1), fill=(0.95, 0.05, 0.65), color=None)
                page.insert_text((59, y), "repeat", fontsize=14)
            if index == 0:
                page.add_highlight_annot(page.search_for("repeat")[0])
        doc.save(source)


def select_second(reader):
    canvas = win32gui.FindWindowEx(reader, 0, "SUMATRA_PDF_CANVAS", None)
    assert canvas, "native page canvas missing"
    # Sample only the generated reader; the swatch sits next to each duplicate.
    def swatches():
        origin = win32gui.ClientToScreen(canvas, (0, 0))
        _, _, w, h = win32gui.GetClientRect(canvas)
        image = np.asarray(ImageGrab.grab((origin[0], origin[1], origin[0]+w, origin[1]+h)))
        mask = ((image[:, :, 0] > 225) & (image[:, :, 1] < 45)
                & (image[:, :, 2] > 140) & (image[:, :, 2] < 195))
        rows = np.flatnonzero(mask.any(axis=1))
        if not len(rows):
            return None
        groups = np.split(rows, np.flatnonzero(np.diff(rows) > 1) + 1)
        if len(groups) < 2:
            return None
        y = int(groups[1][len(groups[1]) // 2])
        xx = np.flatnonzero(mask[y])
        return int(xx[0] + 3.8 * (xx[-1] - xx[0] + 1)), y

    x, y = wait_for(swatches)
    point = win32api.MAKELONG(x, y)
    for message, keys in ((win32con.WM_LBUTTONDOWN, win32con.MK_LBUTTON), (win32con.WM_LBUTTONUP, 0),
                          (win32con.WM_LBUTTONDBLCLK, win32con.MK_LBUTTON), (win32con.WM_LBUTTONUP, 0)):
        win32gui.SendMessage(canvas, message, keys, point)


def inspect_recording(db, source):
    with closing(sqlite3.connect(db)) as connection:
        rows = connection.execute(
            "SELECT r.id,r.document,r.closed,r.samples,n.host,n.quote,n.token,n.first,n.last "
            "FROM recording r JOIN note n ON r.id=n.recording WHERE n.kind='clip'"
        ).fetchall()
    if not rows or not rows[0][2]:
        return None
    assert len(rows) == 1
    rec, name, _, samples, host, quote, token, start, end = rows[0]
    assert Path(name) == source and host == "SumatraPDF" and quote == "repeat", rows
    assert token.startswith("sum1/") and 0 <= start < end <= samples, rows
    count = 0
    for chunk in sorted((db.parent / "audio" / rec).glob("*.flac")):
        with chunk.open("rb") as audio:
            header = audio.read(42)
        assert header.startswith(b"fLaC")
        count += int.from_bytes(header[18:26], "big") & ((1 << 36) - 1)
    assert count == samples
    return rows[0]


def check_highlights(mirror):
    with pymupdf.open(mirror) as doc:
        first, second = doc[0].search_for("repeat")
        hits = sorted((a.rect.y0 + a.rect.y1) / 2 for a in doc[0].annots() if a.type[0] == 8)
        assert len(hits) == 2 and first.y0 <= hits[0] <= first.y1 and second.y0 <= hits[1] <= second.y1, hits


def seed_lost_monitor(project):
    # A previous monitor leaves just nine pixels on the right edge. Sumatra considers
    # this valid, even though the whole canvas is outside the visible desktop.
    profile = project / "pdf-review/sumatra-profile-v1"
    profile.mkdir(parents=True)
    work = max((win32api.GetMonitorInfo(h)["Work"] for h, _, _ in win32api.EnumDisplayMonitors()),
               key=lambda area: area[2])
    x, y = work[2] - 9, work[1]
    (profile / "SumatraPDF-settings.txt").write_text(
        "FullPathInTitle = true\nUseTabs = false\nReuseInstance = false\nRestoreSession = false\n"
        "DefaultDisplayMode = continuous\nDefaultZoom = fit page\nWindowState = 1\n"
        f"WindowPos = {x} {y} 788 {work[3] - y}\n", encoding="utf-8")


def check_open(reader, panel):
    # No restore, reposition, foreground or click in the reader until all checks pass.
    def presented():
        if (not win32gui.IsWindowVisible(reader) or win32gui.IsIconic(reader)
                or win32gui.GetForegroundWindow() != reader):
            return False
        work = win32api.GetMonitorInfo(win32api.MonitorFromWindow(panel))["Work"]
        canvas = win32gui.FindWindowEx(reader, 0, "SUMATRA_PDF_CANVAS", None)
        if not canvas:
            return False
        l, t, r, b = win32gui.GetWindowRect(canvas)
        if not (work[0] <= l < r <= work[2] and work[1] <= t < b <= work[3]):
            return False
        center = ((l + r) // 2, (t + b) // 2)
        return win32gui.GetAncestor(win32gui.WindowFromPoint(center), 2) == reader

    control(panel, "ready")
    try:
        wait_for(presented, 4)
    except AssertionError as exc:
        raise AssertionError(f"Reader not automatically presented: rect={win32gui.GetWindowRect(reader)}, "
                             f"foreground={win32gui.GetForegroundWindow() == reader}, "
                             f"work={win32api.GetMonitorInfo(win32api.MonitorFromWindow(panel))['Work']}") from exc
    print("PASS reader came to foreground with visible canvas:", win32gui.GetWindowRect(reader))


def run(application, directory, window_only, stale_position, startup_only=False):
    source, project = directory / "同页重复.pdf", directory / "review"
    db = project / "review.sqlite3"
    synthetic_pdf(source)
    if stale_position:
        seed_lost_monitor(project)
    digest = hashlib.sha256(source.read_bytes()).digest()
    env = dict(os.environ)
    sdk = Path(__file__).resolve().parents[2] / ".deps"
    if not (application.parent / "Qt6Core.dll").is_file():
        env["PATH"] = str(sdk / "bin") + ";" + str(sdk / "Tools/mingw1310_64/bin") + ";" + env["PATH"]
        env["QT_PLUGIN_PATH"] = str(sdk / "plugins")
    env["QT_QPA_PLATFORM"] = "windows"
    saved = None
    for attempt in range(1 if window_only else 2):
        args = [str(application), "--project", str(project)]
        if not window_only:
            args.append(str(source))
        app = subprocess.Popen(args, env=env)
        panel = reader = None
        try:
            panel = wait_for(lambda: window_where(lambda h: win32process.GetWindowThreadProcessId(h)[1] == app.pid
                                                  and ctypes.windll.user32.GetPropW(
                                                      ctypes.c_void_p(h), "VoiceReview.Sidebar.Window")))
            wait_for(lambda: win32gui.IsWindowVisible(panel))
            misplaced = False
            if startup_only:
                work = win32api.GetMonitorInfo(win32api.MonitorFromWindow(panel))["Work"]
                bounds = win32gui.GetWindowRect(panel)
                misplaced = not (0 <= work[2] - bounds[2] <= 32 and 0 <= bounds[1] - work[1] <= 32)
                print("Startup panel:", bounds, "work area:", work)
            if window_only:
                pick_pdf(panel, app.pid, source)
            mirror = wait_for(lambda: next(project.glob("pdf-review/*/*.pdf"), None))
            reader = wait_for(lambda: window_where(lambda h: win32gui.GetClassName(h) == "SUMATRA_PDF_FRAME"
                                                   and str(mirror).lower() in win32gui.GetWindowText(h).lower()))
            wait_for(lambda: win32gui.FindWindowEx(reader, 0, "SUMATRA_PDF_CANVAS", None))
            if window_only:
                check_open(reader, panel)
                if startup_only:
                    maximized = win32gui.GetWindowPlacement(reader)[1] == win32con.SW_SHOWMAXIMIZED
                    assert not misplaced and maximized, ("top right", not misplaced, "maximized", maximized)
                    canvas = win32gui.FindWindowEx(reader, 0, "SUMATRA_PDF_CANVAS", None)
                    def fit_width():
                        left, top = win32gui.ClientToScreen(canvas, (0, 0))
                        _, _, width, height = win32gui.GetClientRect(canvas)
                        img = np.asarray(ImageGrab.grab((left, top, left + width // 2, top + height)))
                        mask = (img[:, :, 0] > 225) & (img[:, :, 1] < 45) & (img[:, :, 2] > 140) & (img[:, :, 2] < 195)
                        # A ten-point witness spans 1/40 of this fixture's paper width.
                        return .9 <= mask.sum(axis=1).max() * 40 / width <= 1.1
                    wait_for(fit_width, 4)
                    print("PASS top-right startup panel, automatically maximized PDF and fit width")
                    return
                select_second(reader)
                control(panel, "ready")
                win32gui.ShowWindow(reader, win32con.SW_MAXIMIZE)
                def panel_over_reader():
                    x1, y1, x2, y2 = win32gui.GetWindowRect(panel)
                    point = ((x1 + x2) // 2, (y1 + y2) // 2)
                    return win32gui.GetAncestor(win32gui.WindowFromPoint(point), 2) == panel
                wait_for(panel_over_reader)
                select_second(reader)
                control(panel, "ready")
                assert panel_over_reader(), "maximized reader covered the toolbar after selection"
                win32gui.ShowWindow(reader, win32con.SW_MINIMIZE)
                time.sleep(.25)
                floating(panel)
                win32gui.ShowWindow(reader, win32con.SW_RESTORE)
                control(panel, "ready")
                assert hashlib.sha256(source.read_bytes()).digest() == digest
                print("PASS Open File dialog, Sumatra auto-bind, selection, minimize, restore, original unchanged")
                return
            # The separate microphone test needs space for the expanded note list.
            win32gui.ShowWindow(reader, win32con.SW_RESTORE)
            work = win32api.GetMonitorInfo(win32api.MonitorFromWindow(reader))["Work"]
            win32gui.SetWindowPos(reader, 0, work[0] + 10, work[1] + 20,
                                  (work[2] - work[0]) // 2, work[3] - work[1] - 45, win32con.SWP_NOZORDER)
            focus_reader(reader)
            control(panel, "ready")
            if attempt == 0:
                select_second(reader)
                watchdog = threading.Timer(12, app.kill)
                watchdog.start()
                try:
                    control(panel, "start")
                    time.sleep(0.65)
                    control(panel, "stop")
                    saved = wait_for(lambda: inspect_recording(db, source), timeout=7)
                finally:
                    watchdog.cancel()
            else:
                control(panel, "restored")
                assert inspect_recording(db, source) == saved
            check_highlights(mirror)
            assert hashlib.sha256(source.read_bytes()).digest() == digest
        finally:
            if panel and app.poll() is None:
                win32gui.PostMessage(panel, win32con.WM_CLOSE, 0, 0)
            try:
                app.wait(timeout=5)
            except subprocess.TimeoutExpired:
                app.kill()
                app.wait()
            if reader and win32gui.IsWindow(reader):
                _, reader_pid = win32process.GetWindowThreadProcessId(reader)
                reader_process = win32api.OpenProcess(win32con.SYNCHRONIZE, False, reader_pid)
                win32gui.PostMessage(reader, win32con.WM_CLOSE, 0, 0)
                try:
                    wait_for(lambda: not win32gui.IsWindow(reader))
                    # The isolated reader can still be writing its private profile after WM_DESTROY.
                    import win32event
                    assert win32event.WaitForSingleObject(reader_process, 5000) == win32event.WAIT_OBJECT_0
                finally:
                    reader_process.Close()
    print(f"PASS real Sumatra sidebar start/stop and reload: {saved[-1]-saved[-2]} audio samples, "
          "second duplicate highlighted, source path and SHA-256 retained")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("application", type=Path)
    parser.add_argument("--window-only", action="store_true", help="Exercise the file picker without recording")
    parser.add_argument("--lost-monitor", action="store_true", help="Start with only nine pixels on screen")
    parser.add_argument("--startup-only", action="store_true", help="Check startup position and PDF maximization")
    args = parser.parse_args()
    ctypes.windll.user32.SetThreadDpiAwarenessContext(ctypes.c_void_p(-4))
    with tempfile.TemporaryDirectory(prefix="VoiceReview-Sumatra-Sidebar-") as name:
        run(args.application.resolve(), Path(name), args.window_only or args.lost_monitor or args.startup_only,
            args.lost_monitor, args.startup_only)
