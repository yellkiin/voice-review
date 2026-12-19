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


def control(window, action, reader, show_sidebar):
    if not win32gui.IsWindowVisible(window):
        show_sidebar()
    script = Path(__file__).with_suffix(".ps1")
    with subprocess.Popen(["powershell.exe", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
                           "-File", str(script), "-WindowId", str(window), "-Action", action],
                          stderr=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW) as result:
        deadline = time.monotonic() + 11
        while result.poll() is None:
            if time.monotonic() > deadline:
                result.kill()
                raise AssertionError(f"Timeout during {action}")
            # A focus change may hide the sidebar while the UIA client is starting.
            if action != "start" and not win32gui.IsWindowVisible(window) and win32gui.IsWindow(reader):
                show_sidebar()
            time.sleep(.1)
        if result.returncode:
            raise AssertionError(f"visible={win32gui.IsWindowVisible(window)}, active reader="
                                 f"{win32gui.GetForegroundWindow() == reader}: " +
                                 result.stderr.read().decode("utf-8", errors="replace"))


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
        for index in range(3):
            page = doc.new_page(width=400, height=600)
            for y in (72, 250):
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


def run(application, directory):
    source, project = directory / "同页重复.pdf", directory / "review"
    db = project / "review.sqlite3"
    synthetic_pdf(source)
    digest = hashlib.sha256(source.read_bytes()).digest()
    env = dict(os.environ)
    sdk = Path(__file__).resolve().parents[2] / ".deps"
    if not (application.parent / "Qt6Core.dll").is_file():
        env["PATH"] = str(sdk / "bin") + ";" + str(sdk / "Tools/mingw1310_64/bin") + ";" + env["PATH"]
        env["QT_PLUGIN_PATH"] = str(sdk / "plugins")
    env["QT_QPA_PLATFORM"] = "windows"
    saved = None
    for attempt in range(2):
        # The compatibility reader is not involved. Open the PDF through the normal CLI entry point.
        app = subprocess.Popen([str(application), "--project", str(project), str(source)], env=env)
        panel = reader = None
        try:
            panel = wait_for(lambda: window_where(lambda h: win32process.GetWindowThreadProcessId(h)[1] == app.pid
                                                  and ctypes.windll.user32.GetPropW(
                                                      ctypes.c_void_p(h), "VoiceReview.Sidebar.Window")))
            mirror = wait_for(lambda: next(project.glob("pdf-review/*/*.pdf"), None))
            reader = wait_for(lambda: window_where(lambda h: win32gui.GetClassName(h) == "SUMATRA_PDF_FRAME"
                                                   and str(mirror).lower() in win32gui.GetWindowText(h).lower()))
            win32gui.ShowWindow(reader, win32con.SW_RESTORE)
            # Leave space for the full sidebar so the note list is visible on the second launch.
            work = win32api.GetMonitorInfo(win32api.MonitorFromWindow(reader))["Work"]
            win32gui.SetWindowPos(reader, 0, work[0] + 10, work[1] + 20,
                                  (work[2] - work[0]) // 2, work[3] - work[1] - 45, win32con.SWP_NOZORDER)
            # Wait for the private viewer's canvas before activating a newly-created frame.
            wait_for(lambda: win32gui.FindWindowEx(reader, 0, "SUMATRA_PDF_CANVAS", None))
            focus_reader(reader)

            def show_sidebar():
                # Use the same project launch path as a reader reopening from the tray.
                assert app.poll() is None, "The test process exited before it could be restored"
                subprocess.run([str(application), "--project", str(project)], env=env,
                               timeout=3, check=True)
                wait_for(lambda: win32gui.IsWindowVisible(panel), timeout=2)

            control(panel, "ready", reader, show_sidebar)
            if attempt == 0:
                select_second(reader)
                watchdog = threading.Timer(12, app.kill)
                watchdog.start()
                try:
                    control(panel, "start", reader, show_sidebar)
                    time.sleep(0.65)
                    control(panel, "stop", reader, show_sidebar)
                    saved = wait_for(lambda: inspect_recording(db, source), timeout=7)
                finally:
                    watchdog.cancel()
            else:
                control(panel, "restored", reader, show_sidebar)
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
    args = parser.parse_args()
    ctypes.windll.user32.SetThreadDpiAwarenessContext(ctypes.c_void_p(-4))
    with tempfile.TemporaryDirectory(prefix="VoiceReview-Sumatra-Sidebar-") as name:
        run(args.application.resolve(), Path(name))
