# Draws the app icon (a microphone with a headphone arc) and saves
# res/app.ico (Windows) and res/AppIcon.icns (macOS).
import sys, os
from PIL import Image, ImageDraw
resdir = sys.argv[1] if len(sys.argv) > 1 else "res"
S = 1024
img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
d = ImageDraw.Draw(img)
k = S / 256
def r(v): return [int(x * k) for x in v]
d.rounded_rectangle(r([8, 8, 248, 248]), radius=int(56 * k), fill=(24, 92, 120, 255))
d.arc(r([40, 34, 216, 210]), start=180, end=360, fill=(255, 196, 84, 255), width=int(18 * k))
d.rounded_rectangle(r([36, 120, 76, 190]), radius=int(14 * k), fill=(255, 196, 84, 255))
d.rounded_rectangle(r([180, 120, 220, 190]), radius=int(14 * k), fill=(255, 196, 84, 255))
d.rounded_rectangle(r([102, 70, 154, 160]), radius=int(26 * k), fill=(245, 245, 245, 255))
d.arc(r([88, 110, 168, 186]), start=0, end=180, fill=(245, 245, 245, 255), width=int(10 * k))
d.rectangle(r([123, 184, 133, 208]), fill=(245, 245, 245, 255))
d.rounded_rectangle(r([100, 204, 156, 216]), radius=int(6 * k), fill=(245, 245, 245, 255))
small = img.resize((256, 256), Image.LANCZOS)
small.save(os.path.join(resdir, "app.ico"), sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
img.save(os.path.join(resdir, "AppIcon.icns"))
