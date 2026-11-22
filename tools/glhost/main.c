/* main.c - render gltest's scene with the host build of Apex GL: a PPM and a speed figure */
#include "../../apexwin/gl/glp.h"
#include <time.h>
KTHREAD HostThread;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void scene(double t, int w, int h)
{
    static uint32_t tex[64 * 64]; static GLuint tx; static float tc[48]; static uint8_t col[96];
    static const float v[] = { -1,-1,1, 1,-1,1, 1,1,1, -1,1,1,  -1,-1,-1, -1,1,-1, 1,1,-1, 1,-1,-1,
        -1,1,-1, -1,1,1, 1,1,1, 1,1,-1,  -1,-1,-1, 1,-1,-1, 1,-1,1, -1,-1,1,
        1,-1,-1, 1,1,-1, 1,1,1, 1,-1,1,  -1,-1,-1, -1,-1,1, -1,1,1, -1,1,-1 };
    if (!tx) {
        for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) tex[y * 64 + x] = ((x / 8 + y / 8) & 1) ? 0xFFFFC040u : 0xFF3060E0u;
        glGenTextures(1, &tx); glBindTexture(GL_TEXTURE_2D, tx);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_BGRA, GL_UNSIGNED_BYTE, tex);
        for (int f = 0; f < 6; f++) { float q[8] = {0,0, 2,0, 2,2, 0,2}; for (int k = 0; k < 8; k++) tc[f * 8 + k] = q[k]; }
        for (int i = 0; i < 24; i++) { col[i*4] = 255; col[i*4+1] = 128 + (i * 5) % 128; col[i*4+2] = 255 - i * 6; col[i*4+3] = 255; }
    }
    glViewport(0, 0, w, h);
    glClearColor(0.1f, 0.12f, 0.18f, 1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION); glLoadIdentity();
    float a = (float)w / h; glFrustum(-a * 0.1, a * 0.1, -0.1, 0.1, 0.2, 50);
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glTranslatef(0, 0, -5); glRotatef((float)t * 50, 0.3f, 1, 0.2f);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL); glEnable(GL_CULL_FACE); glEnable(GL_TEXTURE_2D);
    glEnable(GL_FOG); glFogi(GL_FOG_MODE, GL_LINEAR); glFogf(GL_FOG_START, 4); glFogf(GL_FOG_END, 8);
    float fc[4] = {0.1f, 0.12f, 0.18f, 1}; glFogfv(GL_FOG_COLOR, fc);
    glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_TEXTURE_COORD_ARRAY); glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(3, GL_FLOAT, 0, v); glTexCoordPointer(2, GL_FLOAT, 0, tc); glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
    glDrawArrays(GL_QUADS, 0, 24);
    glDisable(GL_TEXTURE_2D); glDisableClientState(GL_COLOR_ARRAY); glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glLoadIdentity(); glTranslatef(sinf((float)t) * 1.5f - 0.6f, 0, -3);
    glBegin(GL_QUADS); glColor4ub(255, 60, 60, 110); glVertex3f(-0.5f,-0.5f,0); glVertex3f(0.5f,-0.5f,0); glVertex3f(0.5f,0.5f,0); glVertex3f(-0.5f,0.5f,0); glEnd();
    glDisable(GL_BLEND); glColor4ub(255,255,255,255);
}
int main(int argc, char **argv)
{
    void *ctx = ApexGlCreateContext(0); ApexGlMakeCurrent(ctx);
    GLCTX *c = ctx;
    scene(1.0, c->Width, c->Height);
    FILE *f = fopen(argc > 1 ? argv[1] : "/tmp/gl.ppm", "wb");
    fprintf(f, "P6 %d %d 255\n", c->Width, c->Height);
    for (int i = 0; i < c->Width * c->Height; i++) { uint32_t p = c->Color[i]; fputc(p >> 16, f); fputc(p >> 8, f); fputc(p, f); }
    fclose(f);
    double t0 = now(); int n = 0;
    while (now() - t0 < 2) { scene(n * 0.05, c->Width, c->Height); n++; }
    printf("%.1f fps (host)\n", n / (now() - t0));
    return 0;
}
