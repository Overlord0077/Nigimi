import ctypes, json, os, subprocess, sys, threading, time
from pathlib import Path
import imageio_ffmpeg, numpy as np

ROOT = Path(__file__).resolve().parent.parent
FF = imageio_ffmpeg.get_ffmpeg_exe()
CAM = str(ROOT / "bin" / "nigimi_cam.exe")
OUT = Path("out").resolve(); OUT.mkdir(exist_ok=True)
SHOTS = Path("shots"); SHOTS.mkdir(exist_ok=True)
user32 = ctypes.windll.user32
user32.SetProcessDPIAware()

class Cam:
    def __init__(self, *words, exe=CAM, mode="film"):
        self.lines, self.pictures = [], []
        self.t = time.perf_counter()
        self.p = subprocess.Popen([exe, mode, f"parent={os.getpid()}", *words], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.thread = threading.Thread(target=self.read, daemon=True); self.thread.start()
    def read(self):
        f = self.p.stdout
        for raw in f:
            line = raw.decode("utf-8", "replace").strip()
            if line.startswith("picture "):
                _, name, w, h, n = line.split()
                self.pictures.append((name, int(w), int(h), f.read(int(n))))
                line += f"  [{len(self.pictures)}]"
            self.lines.append((time.perf_counter() - self.t, line))
    def order(self, text): self.p.stdin.write((text + "\n").encode()); self.p.stdin.flush()
    def wait(self, word, seconds=10):
        until = time.perf_counter() + seconds
        while time.perf_counter() < until:
            for _, line in self.lines:
                if line.startswith(word): return line
            if self.p.poll() is not None and not self.thread.is_alive(): break
            time.sleep(0.02)
        return None
    def close(self):
        try: self.order("quit")
        except OSError: pass
        try: self.p.wait(20)
        except subprocess.TimeoutExpired: print("НЕ ЗАКРЫЛАСЬ"); self.p.kill()
        self.thread.join(2)
        return self.p.returncode
    def show(self, every=4):
        k = 0
        for t, line in self.lines:
            if line.startswith("beat"):
                k += 1
                if k % every: continue
            print(f"   {t:6.2f} {line}")
        print("   код", self.p.returncode)

def png(name, w, h, bgra):
    from PySide6.QtGui import QImage
    QImage(bgra, w, h, w * 4, QImage.Format.Format_RGB32).save(str(SHOTS / name))

def info(path):
    r = subprocess.run([FF, "-hide_banner", "-i", str(path)], capture_output=True, text=True, encoding="utf-8", errors="replace").stderr
    for line in r.splitlines():
        if "Duration" in line or "Stream" in line: print("     ", line.strip())
    r = subprocess.run([FF, "-hide_banner", "-v", "error", "-i", str(path), "-f", "null", "-"], capture_output=True, text=True, encoding="utf-8", errors="replace").stderr
    print("      ошибки расшифровки:", r.strip()[:400] or "нет")

def clock(path, crop="iw:ih/12:0:0"):
    """Время на экране у каждого кадра и вспышки."""
    raw = subprocess.run([FF, "-v", "error", "-i", str(path), "-vf", f"crop={crop},scale=20:1:flags=area,format=gray", "-f", "rawvideo", "-fps_mode", "passthrough", "-"], capture_output=True).stdout
    a = np.frombuffer(raw, np.uint8).reshape(-1, 20)
    n = ((a > 128) * (1 << np.arange(20))).sum(1)
    raw = subprocess.run([FF, "-v", "error", "-i", str(path), "-vf", "crop=iw:ih/12:0:ih/12,scale=1:1:flags=area,format=gray", "-f", "rawvideo", "-fps_mode", "passthrough", "-"], capture_output=True).stdout
    flash = np.frombuffer(raw, np.uint8) > 128
    return n, flash

def sound(path):
    raw = subprocess.run([FF, "-v", "error", "-i", str(path), "-vn", "-ac", "1", "-ar", "48000", "-f", "s16le", "-"], capture_output=True).stdout
    return np.frombuffer(raw, np.int16).astype(np.float32) / 32768

def judge(path, fps):
    info(path)
    n, flash = clock(path)
    if len(n) < 5: print("      кадров", len(n)); return
    k = np.arange(len(n)) * 60 / fps
    off = n - k
    step = np.diff(n)
    print(f"      кадров {len(n)}, шаг часов: среднее {step.mean():.3f}, повторов {(step == 0).sum()}, скачков {(step > 60 / fps + 1).sum()}, назад {(step < 0).sum()}, отставание от ровного хода {off.min() - np.median(off):+.1f}..{off.max() - np.median(off):+.1f} (доли 1/60 с)")
    s = sound(path)
    if not len(s): print("      звука нет"); return
    loud = np.abs(s) > 0.05
    starts = [i for i in np.flatnonzero(loud) if not loud[max(0, i - 24000):i].any()]
    beeps = [round(i / 48000, 3) for i in starts]
    flashes = [round(i / fps, 3) for i in range(len(flash)) if flash[i] and (i == 0 or not flash[i - 1])]
    print(f"      звук {len(s) / 48000:.2f} с, громкость {np.abs(s).max():.2f}, писк {beeps}, вспышки {flashes}")

def frame(path, at, name):
    subprocess.run([FF, "-v", "error", "-y", "-ss", str(at), "-i", str(path), "-frames:v", "1", str(SHOTS / name)])

def pattern(name, title, area="0,0,0,0"):
    p = subprocess.Popen([sys.executable, str(ROOT / "tools" / "pattern.py"), str(OUT / name), title, area], stdout=subprocess.PIPE, text=True)
    window = int(p.stdout.readline())
    time.sleep(1.5)
    for _ in range(10):
        user32.keybd_event(0x12, 0, 0, 0); user32.SetForegroundWindow(window); user32.keybd_event(0x12, 0, 2, 0)
        time.sleep(0.2)
        if user32.GetForegroundWindow() == window: break
    print("окно", window, "впереди", user32.GetForegroundWindow() == window)
    return p, window

print("Windows", sys.getwindowsversion())
c = Cam(mode="about"); c.p.wait(20); c.thread.join(2); c.show()
if c.p.returncode: sys.exit("камера не работает совсем")

game, window = pattern("game", "Пробная игра")
exes = [("", CAM)] + ([("поддельная видеокарта ", str(ROOT / "bin" / "fake_cam.exe"))] if (ROOT / "bin" / "fake_cam.exe").exists() else [])
for prefix, exe in exes:
    for name, words, fps in (
        ("window", [f"window={window}", "game=1", "height=480", "fps=60", "rate=2500", "keep=20", f"ring={OUT / 'ring.tmp'}", "sound=all", "mic=none"], 60),
        ("screen", ["screen=\\\\.\\DISPLAY1", "height=1080", "fps=30", "rate=8000", "keep=0", "sound=all", "mic=default"], 30),
    ):
        tag = ("fake_" if prefix else "") + name
        print(f"\n=== {prefix}{name}")
        c = Cam(*words, exe=exe)
        if not c.wait("ready", 15): c.close(); c.show(); continue
        c.order("look 1")
        time.sleep(1)
        c.order(f"start {OUT / (tag + '.mp4')}")
        time.sleep(7)
        if "keep=20" in words: c.order(f"save 5 {OUT / (tag + '_last.mp4')}")
        c.order("look 0")
        c.order("stop")
        done = c.wait("done", 8)
        if "keep=20" in words: c.wait("saved", 8)
        c.close(); c.show()
        if c.pictures: png(f"{tag}_view.png", *c.pictures[-1][1:])
        if done and (OUT / (tag + ".mp4")).exists():
            judge(OUT / (tag + ".mp4"), fps); frame(OUT / (tag + ".mp4"), 3, f"{tag}.png")
        if (OUT / (tag + "_last.mp4")).exists(): judge(OUT / (tag + "_last.mp4"), fps)
print("\n=== картинки для выбора")
c = Cam(mode="pics")
c.order(f"window {window}"); c.order("screen \\\\.\\DISPLAY1"); c.order("window 12345")
time.sleep(3); c.close(); c.show()
for name, w, h, data in c.pictures: png(f"pick_{w}x{h}_{len(name)}.png", w, h, data)
print("\n=== окно закрыли посреди съёмки")
c = Cam(f"window={window}", "game=1", "height=480", "fps=60", "rate=2500", "keep=20", f"ring={OUT / 'ring2.tmp'}")
c.wait("ready", 15); time.sleep(3); c.order(f"start {OUT / 'gone.mp4'}"); time.sleep(3)
game.kill()
c.wait("gone", 5); c.wait("done", 5); time.sleep(1)
c.order(f"save 4 {OUT / 'after.mp4'}"); c.wait("saved", 6)
c.close(); c.show()
for name in ("gone", "after"):
    if (OUT / f"{name}.mp4").exists(): judge(OUT / f"{name}.mp4", 60)
