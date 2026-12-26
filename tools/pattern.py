"""Окно с двоичными часами: по снятому видео видно, какой кадр когда был на экране. Раз в 2 с вспышка и писк вместе."""
import ctypes, json, math, struct, sys, time, wave, winsound
from PySide6.QtCore import QRect, Qt, QTimer
from PySide6.QtGui import QColor, QFont, QGuiApplication, QPainter, QRasterWindow

out, title, area = sys.argv[1], sys.argv[2], [int(x) for x in sys.argv[3].split(",")]
BITS = 20
with wave.open(out + ".wav", "wb") as f:
    f.setnchannels(2); f.setsampwidth(2); f.setframerate(48000)
    f.writeframes(b"".join(struct.pack("<hh", *(2 * [int(20000 * math.sin(2 * math.pi * 1000 * i / 48000))])) for i in range(4800)))

class Window(QRasterWindow):
    def __init__(self):
        super().__init__()
        self.flash = False
        self.marks = []
        self.until = 0

    def paintEvent(self, event):
        p = QPainter(self)
        w, h = self.width(), self.height()
        n = int(time.perf_counter() * 60)
        cell = w // BITS
        strip = h // 12
        for i in range(BITS):
            p.fillRect(i * cell, 0, cell, strip, QColor("white") if n >> i & 1 else QColor("black"))
        if event.region().boundingRect().bottom() <= strip * 2:
            p.fillRect(0, strip, w, strip, QColor("white") if self.flash else QColor("black"))
            return
        p.fillRect(0, strip, w, strip, QColor("black"))
        colours = ["#ff0000", "#00ff00", "#0000ff", "#ffff00", "#00ffff", "#ff00ff", "#808080", "#ffffff"]
        for i, c in enumerate(colours):
            p.fillRect(i * w // 8, strip * 2, w // 8 + 1, strip * 3, QColor(c))
        for y in range(strip * 5, h):
            k = (y - strip * 5) / (h - strip * 5)
            p.fillRect(0, y, w, 1, QColor(int(30 + 60 * k), int(40 + 40 * k), int(90 - 40 * k)))
        p.setPen(QColor("white"))
        y = strip * 5 + 10
        for size in (12, 16, 20, 28, 40):
            p.setFont(QFont("Segoe UI", size))
            p.drawText(20, y + size * 2, "Администратор выдал бан на 3 дня. Причина: ДМ, 26.12.2026 20:47")
            y += size * 3

    def tick(self):
        now = time.perf_counter()
        if now >= self.until:
            self.until = now + 2
            self.flash = True
            winsound.PlaySound(out + ".wav", winsound.SND_FILENAME | winsound.SND_ASYNC | winsound.SND_NODEFAULT)
            self.marks.append(now)
        elif now >= self.until - 1.9:
            self.flash = False
        self.update(QRect(0, 0, self.width(), self.height() // 12 * 2))

app = QGuiApplication(sys.argv)
window = Window()
window.setTitle(title)
if area[2] == 0:
    window.setFlags(Qt.WindowType.Window | Qt.WindowType.FramelessWindowHint)
    window.setGeometry(app.primaryScreen().geometry())
else:
    window.setGeometry(*area)
window.show()
window.requestActivate()
timer = QTimer()
timer.setTimerType(Qt.TimerType.PreciseTimer)
timer.timeout.connect(window.tick)
timer.start(8)
print(int(window.winId()), flush=True)
app.exec()
