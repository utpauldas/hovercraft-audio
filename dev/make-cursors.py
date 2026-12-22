# Hovercraft Audio: draws the window's two hand cursors (open: over empty space,
# closed: while the view is dragged) and writes them as .cur files in res/
# (owner, 2026-12-22: a hand to grab and move the whole view). Our own drawing:
# white hand, dark outline, in 32, 48 and 64 pixels. Run: python dev/make-cursors.py
import os, struct
from PIL import Image, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
RES = os.path.join(HERE, '..', 'res')
S = 512  # drawn at this size, then made small


def rrect(d, box, r):
    d.rounded_rectangle(box, r, fill=255)


def open_hand():
    m = Image.new('L', (S, S), 0)
    d = ImageDraw.Draw(m)
    # palm
    rrect(d, (130, 230, 392, 460), 90)
    # four fingers, a little apart (the outline shows between them)
    for x, top in ((138, 92), (200, 52), (262, 70), (324, 120)):
        rrect(d, (x, top, x + 54, 300), 27)
    # thumb, out to the left
    d.polygon([(150, 330), (70, 220), (104, 196), (190, 290)], fill=255)
    d.ellipse((60, 190, 116, 246), fill=255)
    return m


def closed_hand():
    m = Image.new('L', (S, S), 0)
    d = ImageDraw.Draw(m)
    rrect(d, (130, 200, 392, 450), 90)
    # the knuckles of the bent fingers
    for x in (138, 200, 262, 324):
        rrect(d, (x, 150, x + 54, 260), 27)
    # thumb folded in front
    rrect(d, (120, 300, 250, 356), 28)
    return m


def gaps(m, xs, top, bottom):
    # thin cuts between the fingers, so the outline runs down between them
    d = ImageDraw.Draw(m)
    for x in xs:
        d.rectangle((x, top, x + 6, bottom), fill=0)
    return m


def render(mask, size):
    outline = mask.filter(ImageFilter.MaxFilter(int(S / size * 2.2) | 1))  # about 2 px of outline at any size
    img = Image.new('RGBA', (S, S), (0, 0, 0, 0))
    img.paste((28, 28, 32, 255), (0, 0), outline)
    img.paste((250, 250, 250, 255), (0, 0), mask)
    return img.resize((size, size), Image.LANCZOS)


def cur_bytes(images, hot):
    head = struct.pack('<HHH', 0, 2, len(images))
    entries, blobs = b'', b''
    offset = 6 + 16 * len(images)
    for im in images:
        w, h = im.size
        px = im.load()
        xor = b''.join(struct.pack('BBBB', px[x, y][2], px[x, y][1], px[x, y][0], px[x, y][3])
                       for y in range(h - 1, -1, -1) for x in range(w))
        row = ((w + 31) // 32) * 4
        andm = b''
        for y in range(h - 1, -1, -1):
            bits = bytearray(row)
            for x in range(w):
                if px[x, y][3] == 0:
                    bits[x // 8] |= 0x80 >> (x % 8)
            andm += bytes(bits)
        dib = struct.pack('<IiiHHIIiiII', 40, w, h * 2, 1, 32, 0, len(xor) + len(andm), 0, 0, 0, 0) + xor + andm
        hx, hy = round(hot[0] * w / S), round(hot[1] * h / S)
        entries += struct.pack('<BBBBHHII', w % 256, h % 256, 0, 0, hx, hy, len(dib), offset + len(blobs))
        blobs += dib
    return head + entries + blobs


for name, mask, hot in (('hand_open.cur', gaps(open_hand(), (193, 255, 317), 60, 250), (262, 300)),
                        ('hand_closed.cur', gaps(closed_hand(), (193, 255, 317), 160, 230), (262, 300))):
    imgs = [render(mask, n) for n in (32, 48, 64)]
    open(os.path.join(RES, name), 'wb').write(cur_bytes(imgs, hot))
    imgs[2].save(os.path.join(HERE, '..', 'build', name.replace('.cur', '-64.png')))
    print('wrote res/' + name)
