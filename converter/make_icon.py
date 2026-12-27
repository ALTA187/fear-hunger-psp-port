"""Draws app.ico: a plain handheld, no game art."""
import os
from PIL import Image, ImageDraw

i = Image.new('RGBA', (256, 256), (0, 0, 0, 0))
d = ImageDraw.Draw(i)
d.rounded_rectangle((6, 66, 250, 190), 58, fill=(28, 28, 32, 255), outline=(150, 30, 30, 255), width=8)
d.rectangle((66, 86, 190, 170), fill=(120, 20, 20, 255))
d.polygon([(110, 102), (110, 154), (154, 128)], fill=(240, 230, 215, 255))
d.rectangle((24, 122, 54, 134), fill=(200, 200, 200, 255))
d.rectangle((33, 113, 45, 143), fill=(200, 200, 200, 255))
d.ellipse((204, 113, 234, 143), fill=(200, 200, 200, 255))
i.save(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'app.ico'), sizes=[(16, 16), (32, 32), (48, 48), (256, 256)])
