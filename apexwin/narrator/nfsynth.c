/*
 * nfsynth.c - Narrator's voice (Milestone 37): Flite (Carnegie Mellon's, ext/flite) with its US
 * English words and the "kal" diphone voice, built into ApexOS. Compiled like Flite (it uses the
 * FPU), so it only talks to narrator.c through plain C.
 */
#include "flite.h"

cst_voice *register_cmu_us_kal(const char *voxdir);
static cst_voice *Voice;

int NfStart(void)
{
    if (Voice) return 1;
    flite_init();
    Voice = register_cmu_us_kal(NULL);
    return Voice != NULL;
}

/* 16-bit mono samples (free them with NfFree); NULL if there was nothing to say */
short *NfSpeak(const char *Text, int Rate100, int *Samples, int *SampleRate)
{
    if (!Voice) return NULL;
    feat_set_float(Voice->features, "duration_stretch", 100.0f / (float)(Rate100 > 0 ? Rate100 : 100));
    cst_wave *w = flite_text_to_wave(Text, Voice);
    if (!w || !w->num_samples) { if (w) delete_wave(w); return NULL; }
    short *out = cst_alloc(short, w->num_samples);
    memmove(out, w->samples, w->num_samples * sizeof(short));
    *Samples = w->num_samples;
    *SampleRate = w->sample_rate;
    delete_wave(w);
    return out;
}

void NfFree(short *P) { cst_free(P); }
