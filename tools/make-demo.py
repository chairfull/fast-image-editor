#!/usr/bin/env python3
"""Build test-out/demo.ppaint (kitbash + filters + markers) via the CLI."""
import os, random, subprocess, sys
from PIL import Image, ImageDraw

BIN = sys.argv[1] if len(sys.argv) > 1 else "./build/photon-paint"
OUT = "test-out"
os.makedirs(OUT, exist_ok=True)
random.seed(7)
bg = Image.new("RGBA", (960, 600))
px = bg.load()
for y in range(600):
    for x in range(960):
        px[x, y] = (int(40 + 120 * x / 960), int(60 + 80 * y / 600), 180, 255)
d = ImageDraw.Draw(bg)
for _ in range(14):
    x, y = random.randint(0, 900), random.randint(0, 520)
    d.ellipse([x, y, x + 90, y + 90],
              fill=(random.randint(120, 255), random.randint(80, 200), 60, 255))
bg.convert("RGB").save(f"{OUT}/bg.jpg", quality=90)
hero = Image.new("RGBA", (300, 380), (0, 0, 0, 0)); d = ImageDraw.Draw(hero)
d.ellipse([90, 10, 210, 130], fill=(240, 200, 170, 255))
d.rectangle([70, 130, 230, 330], fill=(200, 40, 60, 255))
d.rectangle([90, 330, 140, 380], fill=(40, 40, 90, 255))
d.rectangle([160, 330, 210, 380], fill=(40, 40, 90, 255))
hero.save(f"{OUT}/hero.png")
hat = Image.new("RGBA", (220, 90), (0, 0, 0, 0)); d = ImageDraw.Draw(hat)
d.rectangle([10, 55, 210, 80], fill=(30, 160, 60, 255))
d.rectangle([55, 5, 165, 60], fill=(30, 160, 60, 255))
hat.save(f"{OUT}/hat.png")

def run(*a):
    subprocess.run([BIN, *a], check=True, capture_output=True)

doc = f"{OUT}/demo.ppaint"
run("create", doc, "--size", "960x600")
run("import", doc, f"{OUT}/bg.jpg", "--name", "backdrop", "--at", "0,0")
run("import", doc, f"{OUT}/hero.png", "--name", "hero", "--at", "330,150")
run("import", doc, f"{OUT}/hat.png", "--name", "hat", "--at", "370,105", "--export", "separate")
run("add-filter", doc, "--layer", "hero", "--type", "hsv", "--param", "hue=25")
run("add-filter", doc, "--layer", "backdrop", "--type", "blur", "--param", "radius=3")
run("add-marker", doc, "--name", "origin", "--x", "480", "--y", "530")
run("add-marker", doc, "--name", "hitbox", "--type", "box",
    "--x", "400", "--y", "160", "--w", "160", "--h", "370")
run("paint", doc, "--layer", "hero", "--x", "150", "--y", "200",
    "--radius", "18", "--color", "#22cc44")
# slice 4: hat becomes a symbol, placed twice; variant + clip on it
run("convert-to-symbol", doc, "--layers", "hat", "--name", "hat")
run("add-instance", doc, "--symbol", "hat", "--name", "hat2", "--x", "90", "--y", "70")
run("add-variant-group", doc, "--into", "hat", "--group", "style",
    "--options", "green,red", "--default", "green")
run("add-clip", doc, "--into", "hat", "--name", "bob",
    "--start", "0", "--end", "3", "--fps", "8", "--mode", "pingpong")
run("set-instance", doc, "--layer", "hat2", "--clip", "bob", "--variant", "style=green")
print(doc)
