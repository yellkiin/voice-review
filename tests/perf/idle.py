"""Measure the real Release process and its descendants on the interactive desktop."""
import argparse
import ctypes
import json
import os
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import tempfile
import time

import psutil


def close_windows(pid):
    user32 = ctypes.windll.user32
    callback_type = ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)

    def close(hwnd, _):
        owner = ctypes.c_ulong()
        user32.GetWindowThreadProcessId(ctypes.c_void_p(hwnd), ctypes.byref(owner))
        if owner.value == pid and user32.IsWindowVisible(ctypes.c_void_p(hwnd)):
            user32.PostMessageW(ctypes.c_void_p(hwnd), 0x10, 0, 0)
        return True

    user32.EnumWindows(callback_type(close), 0)


def measure(app, qt, output, seconds):
    cmake=(Path(__file__).resolve().parents[2]/"CMakeLists.txt").read_text(encoding="utf-8")
    version=re.search(r"project\(VoiceReview\s+VERSION\s+([0-9.]+)",cmake).group(1)
    environment = os.environ.copy()
    environment["PATH"] = os.pathsep.join((str(qt / "bin"), str(qt / "Tools/mingw1310_64/bin"), environment["PATH"]))
    environment["QT_PLUGIN_PATH"] = str(qt / "plugins")
    with tempfile.TemporaryDirectory(prefix="voice-idle-") as tmp:
        portable=(app.parent / "qt.conf").is_file() and (app.parent / "plugins/platforms/qwindows.dll").is_file()
        if portable:
            deployment=Path(tmp)/"package"
            shutil.copytree(app.parent,deployment)
            copied=deployment/app.name
            system=Path(os.environ["SystemRoot"])
            environment["PATH"]=os.pathsep.join((str(system/"System32"),str(system)))
            environment.pop("QT_PLUGIN_PATH",None)
            environment.pop("QT_QPA_PLATFORM_PLUGIN_PATH",None)
        else:
            copied = Path(tmp) / app.name
            shutil.copy2(app, copied)
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = 4  # SW_SHOWNOACTIVATE
        proc = subprocess.Popen([str(copied), "--project", str(Path(tmp) / "test-project")],
                                env=environment, startupinfo=startup)
        try:
            time.sleep(5)
            root = psutil.Process(proc.pid)
            start = time.monotonic()
            rows = []
            initial_cpu = {}
            last_cpu = {}
            while True:
                if proc.poll() is not None:
                    raise RuntimeError(f"Release exited during measurement, code {proc.returncode}")
                family = [root, *root.children(recursive=True)]
                private_bytes = 0
                for process in family:
                    cpu = process.cpu_times()
                    key = (process.pid, process.create_time())
                    initial_cpu.setdefault(key, cpu.user + cpu.system if not rows else 0)
                    last_cpu[key] = cpu.user + cpu.system
                    # On Windows, psutil obtains USS by counting resident, unshared pages.
                    private_bytes += process.memory_full_info().uss
                elapsed = time.monotonic() - start
                rows.append({"seconds":round(elapsed,3), "private_bytes":private_bytes, "processes":len(family)})
                if elapsed >= seconds: break
                time.sleep(min(5, seconds - elapsed))
            used = sum(last_cpu[k] - initial_cpu[k] for k in last_cpu)
            report = {
                "product":"VoiceReview", "version":version,
                "build":"portable-x64-release" if portable else "qt-sdk-x64-release",
                "duration_s":elapsed, "logical_cpus":psutil.cpu_count(),
                "cpu_seconds":used,"machine_cpu_percent":100*used/elapsed/psutil.cpu_count(),
                "private_mib_max":max(r["private_bytes"] for r in rows)/2**20,
                "private_mib_median":statistics.median(r["private_bytes"] for r in rows)/2**20,
                "pdf_runtime_loaded":any(Path(m.path).name.lower()=="pdfium.dll" for m in root.memory_maps()),
                "peak_process_count":max(r["processes"] for r in rows), "samples":rows,
            }
            output.parent.mkdir(parents=True,exist_ok=True)
            output.write_text(json.dumps(report,indent=2),encoding="utf-8")
            print(json.dumps({k:v for k,v in report.items() if k!="samples"}),flush=True)
        finally:
            if proc.poll() is None:
                close_windows(proc.pid)
                try: proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.terminate()
                    proc.wait(timeout=5)


if __name__ == "__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("app",type=Path)
    parser.add_argument("qt",type=Path)
    parser.add_argument("output",type=Path)
    parser.add_argument("--seconds",type=int,default=300)
    args=parser.parse_args()
    if args.seconds<=0: parser.error("--seconds must be positive")
    measure(args.app.resolve(),args.qt.resolve(),args.output.resolve(),args.seconds)
