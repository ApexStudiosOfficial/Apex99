#!/usr/bin/env python3
"""mkmetro15.py - the Metro 2015 themes' pictures (Milestone 29): beams of light fanning out, dark and light.
Writes assets/wallpapers/METRO15D.jpg and METRO15L.jpg (run once; the JPEGs are kept in assets)."""
import numpy as np
import os
from PIL import Image, ImageFilter
W,H=1920,1080
yy,xx=np.mgrid[0:H,0:W].astype(np.float32)
u,v=xx/W,yy/H
def beams(dark):
    if dark: base=np.stack([0.02+0.03*v,0.05+0.06*v,0.12+0.10*(1-u)],-1)
    else: base=np.stack([0.80+0.1*u,0.88+0.06*u,0.98-0.02*v],-1)
    img=base.copy()
    ox,oy=0.18*W,0.62*H
    ang=np.arctan2(yy-oy,xx-ox)
    dist=np.hypot(xx-ox,yy-oy)/W
    rng=np.random.default_rng(15)
    for k in range(9):
        a=-0.55+k*0.13+rng.uniform(-0.03,0.03)
        w=0.010+rng.uniform(0,0.02)
        band=np.exp(-((ang-a)/w)**2)*np.clip(dist*1.6,0,1)*np.exp(-dist*0.6)
        col=np.array([0.25,0.65,1.0]) if dark else np.array([0.15,0.45,0.95])
        if dark:
            img+= band[...,None]*col*0.9
            img+= (band**3)[...,None]*0.5
        else:
            b=np.clip(band,0,1)[...,None]
            img = img*(1-b*0.55) + col*b*0.55 + (band**3)[...,None]*0.25
    glow=np.exp(-((xx-ox)**2+(yy-oy)**2)/(2*(0.05*W)**2))
    img+=glow[...,None]*(np.array([0.5,0.8,1.0])*0.8 if dark else np.array([0.3,0.3,0.25]))
    img=np.clip(img,0,1)
    im=Image.fromarray((img*255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(1.2))
    return im

out = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'assets', 'wallpapers')
beams(True).save(os.path.join(out, 'METRO15D.jpg'), quality=90)
beams(False).save(os.path.join(out, 'METRO15L.jpg'), quality=90)
