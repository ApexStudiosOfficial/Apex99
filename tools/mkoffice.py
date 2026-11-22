#!/usr/bin/env python3
"""mkoffice.py - the Apex Office disc's other files: program icons, sample documents, README.

    mkoffice.py <disc folder>

Icons go next to the programs in OFFICE\\ (WRITE.AIM is 48x48, WRITE16.AIM 16x16), the
samples in OFFICE\\SAMPLES\\ (Setup copies them to Documents under longer names).
"""
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkassets
from mkassets import _finish_icon, _grad_fill, _shadow, FONTDIR
mkassets.ICON_SETS = True      # each era's style too (Milestone 29)
from PIL import Image, ImageDraw, ImageFont

out = sys.argv[1]
prog = os.path.join(out, sys.argv[2] if len(sys.argv) > 2 else 'OFFICE')
samples = os.path.join(prog, 'SAMPLES')
os.makedirs(samples, exist_ok=True)

N = 256
s = N / 48


def tile(top, bottom, x0=6, y0=6, size=36):
    """an Apex Office icon: a rounded tile with a soft shine; a white pictogram goes on it"""
    im = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    t = Image.new('L', (N, N), 0)
    ImageDraw.Draw(t).rounded_rectangle([x0*s, y0*s, (x0 + size)*s, (y0 + size)*s], radius=size * 0.24 * s, fill=255)
    im = Image.alpha_composite(im, _shadow(t, N, (0, int(1.4*s)), int(1.8*s), 110))
    im = Image.alpha_composite(im, _grad_fill(N, (0, y0*s, N, (y0 + size)*s), top + (255,), bottom + (255,), t))
    shine = Image.new('L', (N, N), 0)
    ImageDraw.Draw(shine).ellipse([(x0 - size * 0.3)*s, (y0 - size * 0.9)*s, (x0 + size * 1.3)*s, (y0 + size * 0.45)*s], fill=40)
    sh = Image.new('L', (N, N), 0); sh.paste(shine, (0, 0), t)
    white = Image.new('RGBA', (N, N), (255, 255, 255, 0)); white.putalpha(sh)
    im = Image.alpha_composite(im, white)
    return im, ImageDraw.Draw(im)


W = (255, 255, 255, 255)


def draw_write(d, x0=6, y0=6, k=1.0):
    """lines of text and a pencil"""
    P = lambda x, y: ((x0 + x * k) * s, (y0 + y * k) * s)
    for i, w in enumerate((20, 24, 16, 12)):
        a, b = P(6, 8 + i * 5.5), P(6 + w, 10.2 + i * 5.5)
        d.rounded_rectangle([a, b], radius=1.1 * k * s, fill=W if i < 3 else (255, 255, 255, 170))
    pen = [P(19, 31), P(30, 20), P(33, 23), P(22, 34), P(18, 35)]
    d.polygon(pen, fill=(255, 214, 90, 255))
    d.polygon([P(18, 35), P(19, 31), P(22, 34)], fill=W)
    d.line([P(28, 22), P(31, 25)], fill=(200, 120, 40, 255), width=max(1, int(1.2 * k * s)))


def draw_sheets(d, x0=6, y0=6, k=1.0):
    """a grid with a heading row"""
    P = lambda x, y: ((x0 + x * k) * s, (y0 + y * k) * s)
    d.rounded_rectangle([P(7, 8), P(29, 28)], radius=2 * k * s, outline=W, width=max(1, int(2 * k * s)))
    d.rectangle([P(7, 8), P(29, 13)], fill=W)
    for x in (14.3, 21.6):
        d.line([P(x, 8), P(x, 28)], fill=W, width=max(1, int(1.6 * k * s)))
    for y in (18, 23):
        d.line([P(7, y), P(29, y)], fill=W, width=max(1, int(1.6 * k * s)))


def draw_show(d, x0=6, y0=6, k=1.0):
    """a screen on a stand, with a rising chart"""
    P = lambda x, y: ((x0 + x * k) * s, (y0 + y * k) * s)
    d.rounded_rectangle([P(5, 7), P(31, 25)], radius=1.6 * k * s, outline=W, width=max(1, int(2 * k * s)))
    for i, h in enumerate((5, 8, 12)):
        d.rectangle([P(10 + i * 6, 22 - h), P(13.5 + i * 6, 22)], fill=W)
    d.line([P(18, 25), P(18, 30)], fill=W, width=max(1, int(2 * k * s)))
    d.line([P(13, 30.5), P(23, 30.5)], fill=W, width=max(1, int(2 * k * s)))


def draw_publish(d, x0=6, y0=6, k=1.0):
    """a page with a picture and a headline"""
    P = lambda x, y: ((x0 + x * k) * s, (y0 + y * k) * s)
    d.rounded_rectangle([P(8, 5), P(28, 31)], radius=1.5 * k * s, fill=W)
    d.rectangle([P(11, 8), P(25, 11)], fill=(7, 118, 110, 255))
    d.rectangle([P(11, 13), P(25, 22)], fill=(150, 210, 200, 255))
    d.polygon([P(11, 22), P(16, 16), P(20, 20), P(22, 18), P(25, 22)], fill=(7, 118, 110, 255))
    for y in (24.5, 27.5):
        d.rectangle([P(11, y), P(25, y + 1.2)], fill=(150, 160, 170, 255))


def draw_notebook(d, x0=6, y0=6, k=1.0):
    """a notebook with rings and a tab"""
    P = lambda x, y: ((x0 + x * k) * s, (y0 + y * k) * s)
    d.rounded_rectangle([P(9, 5), P(28, 31)], radius=1.5 * k * s, fill=W)
    d.rectangle([P(28, 9), P(31, 14)], fill=(255, 210, 120, 255))
    d.rectangle([P(28, 15), P(31, 20)], fill=(160, 220, 160, 255))
    for i in range(5):
        d.ellipse([P(6.5, 7.5 + i * 5), P(10.5, 10.5 + i * 5)], outline=(220, 220, 230, 255), width=max(1, int(1.2 * k * s)))
    for y in (11, 15, 19, 23):
        d.line([P(13, y), P(25, y)], fill=(170, 120, 170, 255), width=max(1, int(1 * k * s)))


def draw_base(d, x0=6, y0=6, k=1.0):
    """a stack of database disks with a key"""
    P = lambda x, y: ((x0 + x * k) * s, (y0 + y * k) * s)
    for i in range(3):
        d.ellipse([P(7, 20 - i * 6), P(25, 26 - i * 6)], fill=W)
        d.rectangle([P(7, 23 - i * 6), P(25, 26 - i * 6 + 1)], fill=W)
        d.ellipse([P(7, 23 - i * 6), P(25, 29 - i * 6)], fill=W, outline=(180, 60, 60, 255), width=max(1, int(0.8 * k * s)))
    d.ellipse([P(7, 8), P(25, 14)], fill=(250, 220, 220, 255), outline=(180, 60, 60, 255), width=max(1, int(0.8 * k * s)))
    d.ellipse([P(23, 20), P(30, 27)], outline=(255, 214, 90, 255), width=max(1, int(2 * k * s)))
    d.line([P(26.5, 27), P(26.5, 33)], fill=(255, 214, 90, 255), width=max(1, int(2 * k * s)))


def draw_mail(d, x0=6, y0=6, k=1.0):
    """an envelope and a clock"""
    P = lambda x, y: ((x0 + x * k) * s, (y0 + y * k) * s)
    d.rounded_rectangle([P(5, 10), P(27, 26)], radius=1.2 * k * s, fill=W)
    d.line([P(5, 10.5), P(16, 19), P(27, 10.5)], fill=(36, 99, 166, 255), width=max(1, int(1.6 * k * s)))
    d.ellipse([P(21, 19), P(33, 31)], fill=(255, 214, 90, 255), outline=W, width=max(1, int(1.4 * k * s)))
    d.line([P(27, 25), P(27, 21.5)], fill=(90, 60, 10, 255), width=max(1, int(1.2 * k * s)))
    d.line([P(27, 25), P(29.5, 26)], fill=(90, 60, 10, 255), width=max(1, int(1.2 * k * s)))


def draw_forms(d, x0=6, y0=6, k=1.0, pen=True):
    """a form with boxes; a pencil (Designer) or a tick (Filler)"""
    P = lambda x, y: ((x0 + x * k) * s, (y0 + y * k) * s)
    d.rounded_rectangle([P(7, 5), P(27, 31)], radius=1.5 * k * s, fill=W)
    for i in range(4):
        d.rectangle([P(10, 9 + i * 5.5), P(14, 11.5 + i * 5.5)], fill=(170, 150, 200, 255))
        d.rectangle([P(16, 9 + i * 5.5), P(24, 11.5 + i * 5.5)], outline=(150, 120, 190, 255), width=max(1, int(0.8 * k * s)))
    if pen:
        d.polygon([P(20, 32), P(31, 21), P(34, 24), P(23, 35), P(19, 36)], fill=(255, 214, 90, 255))
    else:
        d.line([P(20, 28), P(24, 32), P(33, 20)], fill=(60, 200, 90, 255), width=max(1, int(3 * k * s)))


def draw_workspace(d, x0=6, y0=6, k=1.0):
    """two folders and a circling sync"""
    P = lambda x, y: ((x0 + x * k) * s, (y0 + y * k) * s)
    d.rounded_rectangle([P(5, 9), P(21, 22)], radius=1.2 * k * s, fill=(255, 220, 120, 255))
    d.rounded_rectangle([P(15, 16), P(31, 29)], radius=1.2 * k * s, fill=W)
    d.arc([P(9, 5), P(29, 25)], 200, 340, fill=W, width=max(1, int(2 * k * s)))
    d.polygon([P(27, 9), P(31, 12), P(26, 14)], fill=W)


def draw_pages(d, x0=6, y0=6, k=1.0):
    """a globe in front of a page"""
    P = lambda x, y: ((x0 + x * k) * s, (y0 + y * k) * s)
    d.rounded_rectangle([P(12, 5), P(30, 27)], radius=1.5 * k * s, fill=W)
    for y in (10, 14, 18):
        d.rectangle([P(16, y), P(27, y + 1.2)], fill=(140, 180, 120, 255))
    d.ellipse([P(5, 15), P(21, 31)], fill=(90, 160, 230, 255), outline=W, width=max(1, int(1.4 * k * s)))
    d.ellipse([P(10, 15), P(16, 31)], outline=W, width=max(1, int(1 * k * s)))
    d.line([P(5, 23), P(21, 23)], fill=W, width=max(1, int(1 * k * s)))


BLUE = ((70, 140, 230), (25, 80, 170))
GREEN = ((60, 180, 110), (20, 120, 70))
ORANGE = ((245, 140, 70), (200, 75, 35))


def icon_write():
    im, d = tile(*BLUE); draw_write(d); return im


def icon_sheets():
    im, d = tile(*GREEN); draw_sheets(d); return im


def icon_show():
    im, d = tile(*ORANGE); draw_show(d); return im


TEAL = ((40, 160, 150), (5, 100, 92))
PURPLE = ((170, 90, 165), (110, 40, 105))
RED = ((210, 80, 80), (150, 35, 40))
MAILBLUE = ((80, 150, 220), (25, 85, 150))
VIOLET = ((150, 100, 200), (95, 50, 150))
LILAC = ((175, 135, 215), (120, 80, 170))
CYAN = ((40, 160, 230), (0, 100, 180))
LEAF = ((110, 175, 70), (55, 115, 30))


def icon_of(col, fn):
    def make():
        im, d = tile(*col); fn(d); return im
    return make


def icon_office():
    """the product: the three tiles, fanned out"""
    im = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    for i, (col, fn) in enumerate(((ORANGE, draw_show), (GREEN, draw_sheets), (BLUE, draw_write))):
        x0, y0 = 20 - i * 9, 1 + i * 9
        t, d = tile(*col, x0=x0, y0=y0, size=26)
        im = Image.alpha_composite(im, t)
        fn(ImageDraw.Draw(im), x0, y0, 26 / 36)
    return im


for name, fn, folder in (('WRITE', icon_write, prog), ('SHEETS', icon_sheets, prog), ('SHOW', icon_show, prog),
                         ('PUBLISH', icon_of(TEAL, draw_publish), prog), ('NOTEBOOK', icon_of(PURPLE, draw_notebook), prog),
                         ('BASE', icon_of(RED, draw_base), prog), ('MAIL', icon_of(MAILBLUE, draw_mail), prog),
                         ('FORMS', icon_of(VIOLET, draw_forms), prog), ('FILLER', icon_of(LILAC, lambda d: draw_forms(d, pen=False)), prog),
                         ('WORKSPACE', icon_of(CYAN, draw_workspace), prog), ('PAGES', icon_of(LEAF, draw_pages), prog),
                         ('OFFICE', icon_office, prog), ('SETUP', icon_office, out)):
    big = fn()
    _finish_icon(big, 48, os.path.join(folder, name + '.AIM'))
    _finish_icon(big, 16, os.path.join(folder, name[:6] + '16.AIM'))

# ---------------------------------------------------------------- sample documents
WELCOME = r'''{\rtf1\ansi\ansicpg1252\deff0{\fonttbl{\f0\fswiss Apex Sans;}{\f1\froman Apex Serif;}{\f2\fmodern Apex Mono;}}
{\colortbl ;\red31\green78\blue140;\red196\green75\blue35;\red34\green120\blue70;\red90\green90\blue90;}
\pard\f0\fs56\b\cf1 Welcome to Apex Office\b0\cf0\par
\pard\fs24\cf4 Apex Write, Apex Sheets and Apex Show for ApexOS\cf0\par
\pard\par
\pard\fs22 This document was written in \b Apex Write\b0 , the word processor of Apex Office. It is an ordinary \i Rich Text\i0  file, so other word processors can open it too.\par
\pard\par
\pard\fs32\b\cf1 What's in the box\b0\cf0\par
{\pntext\f0\'B7\tab}{\*\pn\pnlvlblt\pnf0\pnindent0{\pntxtb\'B7}}\fi-360\li720\fs22\b Apex Write\b0  - letters, reports and notes, with fonts, colours, lists and styles.\par
{\pntext\f0\'B7\tab}\b\cf3 Apex Sheets\b0\cf0  - budgets and lists, with formulas like =SUM(B2:B9) and charts.\par
{\pntext\f0\'B7\tab}\b\cf2 Apex Show\b0\cf0  - slides with themes, and a full-screen slide show.\par
\pard\par
\pard\fs32\b\cf1 A few tips\b0\cf0\par
\pard\fs22 Select some words and press \b Ctrl+B\b0  for bold, \b Ctrl+I\b0  for italic or \b Ctrl+U\b0  to underline. The styles on the toolbar (Title, Heading 1, Heading 2, Quote) change a whole paragraph at once.\par
\pard\par
\pard\fs22 In Apex Sheets, type \f2 =\f0  to start a formula, then click cells to put them in it. In Apex Show, press \b F5\b0  to present from the first slide and \b Esc\b0  to stop.\par
\pard\par
\pard\qc\f1\fs24\i Have fun!\i0\par
}
'''
open(os.path.join(samples, 'WELCOME.RTF'), 'w', newline='\r\n').write(WELCOME)

BUDGET = '''Household Budget,January,February,March,April,Total
Salary,3200,3200,3350,3350,=SUM(B2:E2)
Other income,150,0,220,90,=SUM(B3:E3)
Rent,-1100,-1100,-1100,-1100,=SUM(B4:E4)
Groceries,-420,-385,-450,-410,=SUM(B5:E5)
Transport,-120,-135,-110,-140,=SUM(B6:E6)
Bills,-260,-240,-230,-215,=SUM(B7:E7)
Fun,-180,-260,-150,-310,=SUM(B8:E8)
Left over,=SUM(B2:B8),=SUM(C2:C8),=SUM(D2:D8),=SUM(E2:E8),=SUM(F2:F8)
Saved,=B9/B2,=C9/C2,=D9/D2,=E9/E2,=F9/F2
'''
open(os.path.join(samples, 'BUDGET.CSV'), 'w', newline='\r\n').write(BUDGET)


def obj(kind, role, x, y, w, h, size, bold, italic, bullets, align, family, color, fill, text):
    t = text.replace('\\', '\\\\').replace('\n', '\\n')
    return f'obj {kind} {role} {x} {y} {w} {h} {size} {bold} {italic} {bullets} {align} {family} {color:x} {fill:x} 0 0\t{t}'


TOUR = ['APEXSHOW 1', 'theme 1',
        'slide 0',
        obj(0, 1, 80, 150, 800, 140, 48, 1, 0, 0, 1, 0, 0, 0, 'Apex Office'),
        obj(0, 2, 140, 310, 680, 70, 22, 0, 0, 0, 1, 0, 0, 0, 'A quick tour - press F5 to present'),
        'slide 1',
        obj(0, 1, 60, 40, 840, 90, 40, 0, 0, 0, 0, 0, 0, 0, 'Three programs'),
        obj(0, 3, 60, 150, 520, 340, 24, 0, 0, 1, 0, 0, 0, 0,
            'Apex Write for documents\nApex Sheets for numbers\nApex Show for presentations'),
        obj(2, 0, 640, 160, 240, 90, 20, 1, 0, 0, 1, 0, 0, 0xff1e50a0, 'Write'),
        obj(2, 0, 640, 270, 240, 90, 20, 1, 0, 0, 1, 0, 0, 0xff1e8c50, 'Sheets'),
        obj(2, 0, 640, 380, 240, 90, 20, 1, 0, 0, 1, 0, 0, 0xffc44b23, 'Show'),
        'slide 2',
        obj(0, 1, 80, 180, 800, 110, 44, 0, 0, 0, 0, 0, 0, 0, 'Making slides'),
        obj(0, 2, 80, 300, 800, 60, 22, 0, 0, 0, 0, 0, 0, 0, 'Layouts, themes, text boxes, shapes and pictures'),
        'slide 1',
        obj(0, 1, 60, 40, 840, 90, 40, 0, 0, 0, 0, 0, 0, 0, 'Try it'),
        obj(0, 3, 60, 150, 840, 340, 24, 0, 0, 1, 0, 0, 0, 0,
            'Click a title to change it\nNew Slide adds a slide with the layout you pick\n'
            'Theme changes the look of every slide\nSlide Show (F5) presents; Esc stops'),
        'slide 0',
        obj(0, 1, 80, 150, 800, 140, 48, 1, 0, 0, 1, 0, 0, 0, 'Thank you'),
        obj(0, 2, 140, 310, 680, 70, 22, 0, 0, 0, 1, 0, 0, 0, 'Enjoy Apex Office'),
        ]
open(os.path.join(samples, 'TOUR.ASH'), 'w', newline='').write('\r\n'.join(TOUR) + '\r\n')

open(os.path.join(out, 'README.TXT'), 'w', newline='\r\n').write('''Apex Office 2.0
===============

Apex Office for ApexOS, in the style of Office 2010: the Ribbon, Backstage view,
the Quick Access Toolbar, Super ToolTips and the Office font families.

  Apex Write           documents (.rtf)               like Word
  Apex Sheets          spreadsheets (.asx, .csv)      like Excel
  Apex Show            presentations (.ashow)         like PowerPoint
  Apex Publish         flyers, newsletters (.apub)    like Publisher
  Apex Notebook        notebooks (.anb)               like OneNote
  Apex Base            databases (.abase)             like Access
  Apex Mail            e-mail, calendar, contacts     like Outlook
  Apex Forms Designer  form templates (.aform)        like InfoPath Designer
  Apex Forms Filler    filled-in forms (.axml)        like InfoPath Filler
  Apex Workspace       synced shared folders          like SharePoint Workspace
  Apex Pages           web sites                      like FrontPage

Apex Office comes in four editions, each on its own disc:

  Personal       Write, Sheets, Show, Mail and Pages
  Professional   Write, Sheets, Show, Mail, Forms, Publish, Base and Notebook
  Web            Mail, Pages and Publish
  Complete       all of the above, plus Apex Workspace

To install: open this disc in Computer and double-click SETUP.EXE, or press
Windows+R and type  D:\\SETUP.EXE  (use your CD drive's letter). Setup asks for
the product key of this disc's edition (docs\\ProductKeys.txt); Install Now
puts in all of that edition, Customize lets you pick. ApexOS Ultimate has Apex
Office Complete built in.

Setup copies the programs to C:\\Program Files\\Apex Office (the fonts to its
FONTS folder), adds them to the Start menu (All Programs > Apex Office) and lets
you open their documents by double-clicking them. You need to be an
administrator.

Apex Mail sends mail between the accounts on this computer by itself. For
Internet mail, give it your IMAP and SMTP servers (Send / Receive > Account
Settings); ports 993 and 465 use TLS.

The fonts are open-source fonts under the SIL Open Font License or the Apache
License, renamed where their licenses ask: see FONTS\\LICENSES.

To remove Apex Office: Control Panel > Programs and Features, or run Setup again.
''')
