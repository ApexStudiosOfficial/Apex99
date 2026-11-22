/*
 * project.c - Apex Film Editor's project files (.afp): lines of tab-separated fields - the media
 * by path (the films, photos and songs stay where they are), then the clips and the music.
 */
#include "fe.h"

VOID ProjectNew(VOID)
{
    MediaFreeAll();
    memset(&Pj, 0, sizeof(Pj));
    Pj.Wide = TRUE;
    Pj.VideoVolume = Pj.MusicVolume = 100;
    strcpy(Pj.Title, "My Film");
}

static VOID Grade(OFC_BUF *b, const GRADE *g)
{
    for (int i = 0; i < 4; i++) OfcPrintf(b, "%d,%d,%d,", g->Lift[i], g->Gamma[i], g->Gain[i]);
    OfcPrintf(b, "%d,%d,%d,%d,%d,%u", g->Exposure, g->Contrast, g->Sat, g->Temp, g->Tint, g->Look);
}

BOOLEAN ProjectSave(PCWSTR Path)
{
    OFC_BUF b = { 0 };
    OfcPuts(&b, "APEXFILMPROJECT 1\nTitle\t");
    OfcPutEscaped(&b, Pj.Title, (ULONG)strlen(Pj.Title));
    OfcPrintf(&b, "\nShape\t%d\nVolumes\t%d\t%d\n", Pj.Wide ? 169 : 43, Pj.VideoVolume, Pj.MusicVolume);
    for (ULONG i = 0; i < MediaCount; i++) {
        CHAR p[400];
        ShUtf16ToUtf8(p, sizeof(p), Media[i].Path, (ULONG)wcslen(Media[i].Path));
        OfcPuts(&b, "Media\t");
        OfcPutEscaped(&b, p, (ULONG)strlen(p));
        OfcPuts(&b, "\n");
    }
    for (ULONG i = 0; i < Pj.ClipCount; i++) {
        CLIP *c = &Pj.Clips[i];
        OfcPrintf(&b, "Clip\t%d\t%ld\t%ld\t%d\t%u\t%ld\t%u\t%d\t%d\t%u\t%lu\t%lu\t", c->Media, c->In, c->Out, c->Speed, c->Trans, c->TransMs, c->Motion,
                  c->Volume, c->Mute, c->TextStyle, c->TextColor, c->Back);
        Grade(&b, &c->G);
        OfcPuts(&b, "\t");
        OfcPutEscaped(&b, c->Text, (ULONG)strlen(c->Text));
        OfcPuts(&b, "\n");
    }
    for (ULONG i = 0; i < Pj.MusicCount; i++) {
        MUSIC *m = &Pj.Music[i];
        OfcPrintf(&b, "Music\t%d\t%ld\t%ld\t%ld\t%d\t%ld\t%ld\n", m->Media, m->Start, m->In, m->Len, m->Volume, m->FadeIn, m->FadeOut);
    }
    BOOLEAN ok = LvWriteFile(Path, &b);
    OfcBufFree(&b);
    return ok;
}

static LONG Num(PCHAR *p) { PCHAR f = OfcField(p); return f ? FeAtoi(f) : 0; }

BOOLEAN ProjectLoad(PCWSTR Path)
{
    OFC_LINES L;
    if (!OfcLinesOpen(&L, Path)) return FALSE;
    PCHAR l = OfcNextLine(&L);
    if (!l || strncmp(l, "APEXFILMPROJECT", 15)) { OfcLinesClose(&L); return FALSE; }
    ProjectNew();
    /* media that can't be found any more keep their place (as "missing"), so the clips' numbers hold */
    while ((l = OfcNextLine(&L))) {
        PCHAR p = l, k = OfcField(&p);
        if (!k) continue;
        if (!strcmp(k, "Title")) { PCHAR v = OfcField(&p); if (v) strncpy(Pj.Title, v, sizeof(Pj.Title) - 1); }
        else if (!strcmp(k, "Shape")) Pj.Wide = Num(&p) != 43;
        else if (!strcmp(k, "Volumes")) { Pj.VideoVolume = (SHORT)Num(&p); Pj.MusicVolume = (SHORT)Num(&p); }
        else if (!strcmp(k, "Media")) {
            PCHAR v = OfcField(&p);
            if (!v || MediaCount >= MAX_MEDIA) continue;
            WCHAR w[260];
            OfcToWide(w, 260, v, (ULONG)strlen(v));
            ULONG before = MediaCount;
            if (MediaAdd(w) < 0 || MediaCount == before) {
                MEDIA *m = &Media[MediaCount++];
                memset(m, 0, sizeof(*m));
                wcsncpy(m->Path, w, 259);
                OfcLeafUtf8(w, m->Name, sizeof(m->Name));
                m->Missing = TRUE;
                m->Kind = MK_PHOTO;
                m->DurMs = 5000;
            }
        } else if (!strcmp(k, "Clip") && Pj.ClipCount < MAX_CLIPS) {
            CLIP *c = &Pj.Clips[Pj.ClipCount];
            memset(c, 0, sizeof(*c));
            c->Media = (int)Num(&p); c->In = Num(&p); c->Out = Num(&p); c->Speed = (SHORT)Num(&p);
            c->Trans = (UCHAR)Num(&p); c->TransMs = Num(&p); c->Motion = (UCHAR)Num(&p); c->Volume = (SHORT)Num(&p);
            c->Mute = Num(&p) != 0; c->TextStyle = (UCHAR)Num(&p); c->TextColor = (ULONG)Num(&p); c->Back = (ULONG)Num(&p);
            PCHAR g = OfcField(&p);
            if (g) {
                SHORT v[18] = { 0 };
                for (int i = 0; i < 18 && *g; i++) { v[i] = (SHORT)FeAtoi(g); while (*g && *g != ',') g++; if (*g) g++; }
                for (int i = 0; i < 4; i++) { c->G.Lift[i] = v[i * 3]; c->G.Gamma[i] = v[i * 3 + 1]; c->G.Gain[i] = v[i * 3 + 2]; }
                c->G.Exposure = v[12]; c->G.Contrast = v[13]; c->G.Sat = v[14]; c->G.Temp = v[15]; c->G.Tint = v[16]; c->G.Look = (UCHAR)v[17];
            }
            PCHAR t = OfcField(&p);
            if (t) strncpy(c->Text, t, sizeof(c->Text) - 1);
            if (!c->Speed) c->Speed = 100;
            if (c->Media >= (int)MAX_MEDIA) c->Media = -1;
            Pj.ClipCount++;
        } else if (!strcmp(k, "Music") && Pj.MusicCount < MAX_MUSIC) {
            MUSIC *m = &Pj.Music[Pj.MusicCount++];
            m->Media = (int)Num(&p); m->Start = Num(&p); m->In = Num(&p); m->Len = Num(&p); m->Volume = (SHORT)Num(&p); m->FadeIn = Num(&p); m->FadeOut = Num(&p);
        }
    }
    OfcLinesClose(&L);
    return TRUE;
}
