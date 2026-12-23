# Draws the app icon (a microphone with a headphone arc) and saves res/app.ico
import sys
from PIL import Image, ImageDraw
out = sys.argv[1]
S = 256
img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
d = ImageDraw.Draw(img)
d.rounded_rectangle([8, 8, S - 8, S - 8], radius=56, fill=(24, 92, 120, 255))
# headphone arc
d.arc([40, 34, S - 40, S - 46], start=180, end=360, fill=(255, 196, 84, 255), width=18)
d.rounded_rectangle([36, 120, 76, 190], radius=14, fill=(255, 196, 84, 255))
d.rounded_rectangle([S - 76, 120, S - 36, 190], radius=14, fill=(255, 196, 84, 255))
# microphone
d.rounded_rectangle([102, 70, 154, 160], radius=26, fill=(245, 245, 245, 255))
d.arc([88, 110, 168, 186], start=0, end=180, fill=(245, 245, 245, 255), width=10)
d.rectangle([123, 184, 133, 208], fill=(245, 245, 245, 255))
d.rounded_rectangle([100, 204, 156, 216], radius=6, fill=(245, 245, 245, 255))
img.save(out, sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
