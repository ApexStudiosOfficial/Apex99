/* gltest - a spinning textured cube through Apex GL, to check the pipeline */
#include <stdio.h>
#include <stdint.h>
#include <time.h>
#include <math.h>
#include <GL/gl.h>
#include "apexpx.h"

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

int main(void)
{
    int win = ApexWinCreate("Apex GL test", 640, 480, 0);
    if (!win) { printf("no window\n"); return 1; }
    void *ctx = ApexGlCreateContext(win);
    ApexGlMakeCurrent(ctx);
    printf("GL: %s / %s / %s\n", glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION));
    static uint32_t tex[64 * 64];
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++)
        tex[y * 64 + x] = ((x / 8 + y / 8) & 1) ? 0xFFFFC040u : 0xFF3060E0u;
    GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_BGRA, GL_UNSIGNED_BYTE, tex);
    static const float v[] = { -1,-1,1, 1,-1,1, 1,1,1, -1,1,1,  -1,-1,-1, -1,1,-1, 1,1,-1, 1,-1,-1,
        -1,1,-1, -1,1,1, 1,1,1, 1,1,-1,  -1,-1,-1, 1,-1,-1, 1,-1,1, -1,-1,1,
        1,-1,-1, 1,1,-1, 1,1,1, 1,-1,1,  -1,-1,-1, -1,-1,1, -1,1,1, -1,1,-1 };
    float tc[48]; for (int f = 0; f < 6; f++) { float q[8] = {0,0, 2,0, 2,2, 0,2}; for (int k = 0; k < 8; k++) tc[f * 8 + k] = q[k]; }
    uint8_t col[96]; for (int i = 0; i < 24; i++) { col[i*4] = 255; col[i*4+1] = 128 + (i * 5) % 128; col[i*4+2] = 255 - i * 6; col[i*4+3] = 255; }
    double start = now(), last = start; int frames = 0, running = 1;
    while (running) {
        APEX_EVENT e;
        while (ApexWinPollEvent(win, &e)) {
            if (e.Type == APEX_EV_CLOSE || (e.Type == APEX_EV_KEYDOWN && e.Key == 1)) running = 0;
            if (e.Type == APEX_EV_KEYDOWN && e.Key == 0x21) ApexWinSetFullscreen(win, !ApexWinIsFullscreen(win));
        }
        int w, h; ApexWinGetSize(win, &w, &h);
        glViewport(0, 0, w, h);
        glClearColor(0.1f, 0.12f, 0.18f, 1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glMatrixMode(GL_PROJECTION); glLoadIdentity();
        float a = (float)w / h; glFrustum(-a * 0.1, a * 0.1, -0.1, 0.1, 0.2, 50);
        glMatrixMode(GL_MODELVIEW); glLoadIdentity();
        double t = now() - start;
        glTranslatef(0, 0, -5); glRotatef((float)t * 50, 0.3f, 1, 0.2f);
        glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL); glEnable(GL_CULL_FACE);
        glEnable(GL_TEXTURE_2D);
        glEnable(GL_FOG); glFogi(GL_FOG_MODE, GL_LINEAR); glFogf(GL_FOG_START, 4); glFogf(GL_FOG_END, 8);
        float fc[4] = {0.1f, 0.12f, 0.18f, 1}; glFogfv(GL_FOG_COLOR, fc);
        glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_TEXTURE_COORD_ARRAY); glEnableClientState(GL_COLOR_ARRAY);
        glVertexPointer(3, GL_FLOAT, 0, v); glTexCoordPointer(2, GL_FLOAT, 0, tc); glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
        glDrawArrays(GL_QUADS, 0, 24);
        /* a see-through square in front */
        glDisable(GL_TEXTURE_2D); glDisableClientState(GL_COLOR_ARRAY); glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glLoadIdentity(); glTranslatef(sinf((float)t) * 1.5f, 0, -3);
        glBegin(GL_QUADS); glColor4ub(255, 60, 60, 110); glVertex3f(-0.5f,-0.5f,0); glVertex3f(0.5f,-0.5f,0); glVertex3f(0.5f,0.5f,0); glVertex3f(-0.5f,0.5f,0); glEnd();
        glDisable(GL_BLEND); glColor4ub(255,255,255,255);
        ApexGlSwapBuffers(ctx);
        frames++;
        double n = now();
        if (n - last >= 2) { printf("gltest: %.1f fps at %dx%d\n", frames / (n - last), w, h); frames = 0; last = n; }
    }
    ApexGlDeleteContext(ctx);
    ApexWinDestroy(win);
    return 0;
}
