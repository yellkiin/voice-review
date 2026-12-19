"""Run the native Sumatra adapter on a generated PDF. Requires PyMuPDF, Pillow and pywin32."""
import argparse
import ctypes
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
import time

import pymupdf
from PIL import ImageGrab
import numpy as np
import win32api
import win32con
import win32gui


def equation_page(page):
    # Overlapping x ranges for the raised A and the lowered i reproduce PDF readers
    # returning different linearizations of the same rectangular text selection.
    for y in (56, 112):
        page.draw_rect((40, y - 11, 50, y - 1), fill=(0.95, 0.05, 0.65), color=None)
        if y == 112:
            page.insert_text((60, y), "计算", fontsize=13, fontname="china-s")
        page.insert_text((90, y), "T", fontsize=14)
        page.insert_text((99, y - 6), "A", fontsize=9)
        page.insert_text((99, y + 3), "i", fontsize=9)
        page.insert_text((109, y), "= 2", fontsize=14)
        if y == 112:
            page.insert_text((135, y), "的值", fontsize=13, fontname="china-s")


def exercise(driver, root, formula_only):
    source = root / "重复测试.pdf"
    with pymupdf.open() as doc:
        for number in range(1 if formula_only else 6):
            page = doc.new_page(width=400, height=600)
            if formula_only:
                equation_page(page)
                continue
            for index,y in enumerate((72, 250)):
                # The coloured swatch locates the text baseline in the actual reader.
                page.draw_rect((40,y-11,50,y-1), fill=(0.95,0.05,0.65), color=None)
                page.draw_rect((115,y-11,125,y-1), fill=((0.05,0.8,0.9) if index else (0.1,0.8,0.2)),color=None)
                page.insert_text((59,y), "repeat", fontsize=14)
            if number == 0:
                page.add_highlight_annot(page.search_for("repeat")[0])
        doc.save(source)
    original = hashlib.sha256(source.read_bytes()).digest()
    process = subprocess.Popen([str(driver), str(source), str(root/"library")], stdin=subprocess.PIPE,
                               stdout=subprocess.PIPE, text=True, encoding="utf-8")
    def call(command):
        process.stdin.write(command+"\n")
        process.stdin.flush()
        return process.stdout.readline().strip()
    try:
        hwnd = int(process.stdout.readline().strip())
        canvas = win32gui.FindWindowEx(hwnd, 0, "SUMATRA_PDF_CANVAS", None)
        assert canvas
        win32gui.ShowWindow(hwnd, win32con.SW_MAXIMIZE)
        win32gui.SetWindowPos(hwnd,win32con.HWND_TOPMOST,0,0,0,0,win32con.SWP_NOMOVE|win32con.SWP_NOSIZE)
        if win32gui.GetForegroundWindow()!=hwnd:
            try:
                win32gui.SetForegroundWindow(hwnd)
            except win32gui.error:
                cursor=win32api.GetCursorPos()
                left,top,_,_=win32gui.GetWindowRect(hwnd)
                point=(left+120,top+18)
                if win32gui.GetAncestor(win32gui.WindowFromPoint(point),2)!=hwnd:
                    raise RuntimeError("Synthetic reader window is covered")
                win32api.SetCursorPos(point)
                win32api.mouse_event(win32con.MOUSEEVENTF_LEFTDOWN,0,0,0)
                win32api.mouse_event(win32con.MOUSEEVENTF_LEFTUP,0,0,0)
                win32api.SetCursorPos(cursor)
        def dde(cmd):
            class Packet(ctypes.Structure):
                _fields_=[("tag",ctypes.c_size_t),("size",ctypes.c_ulong),("data",ctypes.c_void_p)]
            text=ctypes.create_unicode_buffer(cmd)
            packet=Packet(0x44646557,ctypes.sizeof(text),ctypes.cast(text,ctypes.c_void_p))
            receipt=ctypes.windll.user32.SendMessageW(hwnd,74,0,ctypes.byref(packet))
            assert receipt,cmd
        def swatches():
            l,t,r,b=win32gui.GetWindowRect(canvas)
            img=np.array(ImageGrab.grab((l,t,r,b)))
            mask=(img[:,:,0]>225)&(img[:,:,1]<45)&(img[:,:,2]>140)&(img[:,:,2]<195)
            rows=np.flatnonzero(mask.any(axis=1))
            if not len(rows): return []
            chunks=np.split(rows,np.flatnonzero(np.diff(rows)>1)+1)
            result=[]
            for yy in chunks:
                yy=yy[len(yy)//2]
                xx=np.flatnonzero(mask[yy])
                result.append((int(xx[0]),int(yy),int(xx[-1]-xx[0]+1)))
            return result
        def stable_swatches(required=2):
            # A maximize or reload can briefly show the old page, a blank frame, then
            # the new layout. Use the same two consecutive samples for aiming the click.
            last = []
            for _ in range(60):
                current = swatches()
                if len(current) >= required and current == last:
                    return current
                last = current
                time.sleep(.1)
            raise AssertionError(("fixture reference points not stable", last,
                                  win32gui.GetWindowRect(hwnd), win32gui.GetWindowRect(canvas)))
        if formula_only:
            for idx in range(2):
                x, y, width = stable_swatches()[idx]
                def point(offset):
                    return win32api.MAKELONG(x + round(offset * width / 10), y)
                left, right = (52, 91) if idx == 0 else (22, 125)
                win32gui.SendMessage(canvas, win32con.WM_LBUTTONDOWN, win32con.MK_LBUTTON, point(left))
                for offset in range(left + 4, right, 4):
                    win32gui.SendMessage(canvas, win32con.WM_MOUSEMOVE, win32con.MK_LBUTTON, point(offset))
                win32gui.SendMessage(canvas, win32con.WM_MOUSEMOVE, win32con.MK_LBUTTON, point(right))
                win32gui.SendMessage(canvas, win32con.WM_LBUTTONUP, 0, point(right))
                time.sleep(.15)
                reply = call("capture")
                assert reply.startswith("{"), (idx, x, y, width, reply)
                note = json.loads(reply)
                assert all(c in note["quote"] for c in "TAi=2"), note["quote"]
                if idx:
                    assert "计算" in note["quote"] and "的值" in note["quote"]
                with pymupdf.open(note["working"]) as checked:
                    page = checked[0]
                    annotations = list(page.annots())
                    assert len(annotations) == idx + 1
                    assert all(a.type[0] == 8 for a in annotations)
                    assert any(a.rect.y0 < (56, 112)[idx] < a.rect.y1 for a in annotations)
            assert original == hashlib.sha256(source.read_bytes()).digest()
            print("PASS raised and lowered formula glyphs, mixed Chinese sentence and two exact highlights")
            return
        # Pin the duplicate-location fixture to its own zoom independent of startup preferences.
        path = next((root / "library/pdf-review").glob("*/*.pdf"))
        dde(f'[SetView("{path}","continuous",100)]')
        rows=stable_swatches()
        def select(index):
            x,y,width=stable_swatches(index + 1)[index]
            pt=win32api.MAKELONG(x+int(3.8*width),y)
            for msg,key in [(win32con.WM_LBUTTONDOWN,win32con.MK_LBUTTON),
                            (win32con.WM_LBUTTONUP,0),(win32con.WM_LBUTTONDBLCLK,win32con.MK_LBUTTON),
                            (win32con.WM_LBUTTONUP,0)]:
                win32gui.SendMessage(canvas,msg,key,pt)
            time.sleep(.15)
        saved=[]
        for idx in [1,0]:
            select(idx)
            reply=call("capture")
            assert reply.startswith("{"),reply
            note=json.loads(reply)
            assert note["quote"]=="repeat",note
            assert Path(note["source"])==source
            saved.append(note)
        assert saved[0]["token"]!=saved[1]["token"]
        mirror=Path(saved[0]["working"])
        def count():
            with pymupdf.open(mirror) as doc:
                return sum(1 for pg in doc for a in pg.annots() if a.type[0]==8)
        assert count()==3, count()
        select(0)
        dde("[CmdCreateAnnotUnderline]")
        try:
            select(1)
            refused=call("capture")
            assert refused.startswith("error "),refused
        finally:
            # Flush the fixture's manual underline even on failure to avoid a modal save prompt.
            hidden = call("hide")
        assert hidden=="hidden" and count()==1
        with pymupdf.open(mirror) as marked:
            assert sum(1 for a in marked[0].annots() if a.type[0]==9)==1,"lost manual underline"
        assert call("restore")=="restored" and count()==3
        assert call("reopen")=="reused" and count()==3
        win32gui.SendMessage(canvas,win32con.WM_MOUSEWHEEL,win32api.MAKELONG(0,-120),0)
        time.sleep(.25)
        assert swatches()!=rows, "continuous reader did not scroll"
        # Fit just one occurrence on screen. The two text ranges are identical but the
        # independent green/cyan witnesses next to them distinguish the visible location.
        win32gui.ShowWindow(hwnd,win32con.SW_RESTORE)
        win32gui.SetWindowPos(hwnd,win32con.HWND_TOPMOST,80,80,840,430,0)
        dde(f'[SetView("{mirror}","continuous",225)]')
        def markers():
            # Compare both witnesses in a single frame, including during repaint.
            img = np.asarray(ImageGrab.grab(win32gui.GetWindowRect(canvas)))
            colored = (img[:, :, 0] < 60) & (img[:, :, 1] > 150)
            blue = img[:, :, 2]
            return bool((colored & (blue < 85)).sum() > 40), bool((colored & (blue > 190)).sum() > 40)
        for action,second in [("locate-first",True),("locate",False),("locate-first",True)]:
            assert call(action)=="located"
            expected = (not second, second)
            for _ in range(60):
                observed = markers()
                if observed == expected:
                    break
                time.sleep(.05)
            assert observed == expected, (action, expected, observed, win32gui.GetWindowRect(canvas))
        # Simulate an external edit to page contents inside the project-owned review copy.
        # The native text still says "repeat"; the application must compare against the original page.
        with pymupdf.open(mirror) as changed:
            changed[0].insert_text((150,235),"different page contents")
            changed.saveIncr()
        dde("[CmdReloadDocument]")
        dde(f'[GotoPage("{mirror}",1)][SetView("{mirror}","continuous",100,0,0)]')
        time.sleep(.35)
        select(0)
        mismatch=call("capture")
        assert mismatch.startswith("error ") and any(word in mismatch for word in ("原 PDF","审阅页内容已变化")),mismatch
        assert original==hashlib.sha256(source.read_bytes()).digest()
        print("PASS actual Sumatra duplicate positions, visible locate at 225%, native highlights, "
              "dirty manual edits, window reuse, continuous wheel, altered copy refused, source SHA-256")
    finally:
        if process.poll() is None:
            call("end")
        process.wait(timeout=12)


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("driver",type=Path)
    parser.add_argument("--formula-only", action="store_true")
    args=parser.parse_args()
    ctypes.windll.user32.SetThreadDpiAwarenessContext(ctypes.c_void_p(-4))
    with tempfile.TemporaryDirectory(prefix="VoiceReview-Sumatra-") as folder:
        exercise(args.driver.resolve(),Path(folder),args.formula_only)
