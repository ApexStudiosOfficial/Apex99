/*
 * nfsynth.c - ApexOS's voices (Milestones 37-38): Flite (Carnegie Mellon's, ext/flite) with its US
 * English words. Kal (a diphone voice) is built in; the others are clustergen voices loaded from
 * .flitevox files the first time they're used. Compiled like Flite (it uses the FPU), so it only
 * talks to speech.c through plain C. speech.c serializes the calls: Flite isn't re-entrant.
 */
#include "flite.h"

cst_voice *register_cmu_us_kal(const char *voxdir);
void usenglish_init(cst_voice *v);
cst_lexicon *cmulex_init(void);

#define NF_SLOTS 8
static cst_voice *Voices[NF_SLOTS];
static int Started;

int NfStart(void)
{
    if (Started) return Voices[0] != NULL;
    Started = 1;
    flite_init();
    flite_add_lang("eng", usenglish_init, cmulex_init);
    flite_add_lang("usenglish", usenglish_init, cmulex_init);
    Voices[0] = register_cmu_us_kal(NULL);
    return Voices[0] != NULL;
}

/* a voice from a .flitevox file into Slot; 1 if it's ready */
int NfLoad(int Slot, const char *Path)
{
    if (Slot <= 0 || Slot >= NF_SLOTS) return 0;
    if (Voices[Slot]) return 1;
    if (!NfStart()) return 0;
    Voices[Slot] = flite_voice_load(Path);
    return Voices[Slot] != NULL;
}

/* Speed: percent of normal speed (100 normal, 300 three times as fast). Pitch: percent (100 = the voice's own).
   16-bit mono samples, freed with NfFree; NULL when there was nothing to say. */
short *NfSpeak(int Slot, int Speed, int Pitch, const char *Text, int *Samples, int *SampleRate)
{
    if (Slot < 0 || Slot >= NF_SLOTS || !Voices[Slot]) return NULL;
    cst_voice *v = Voices[Slot];
    if (Speed < 20) Speed = 20;
    if (Speed > 400) Speed = 400;
    feat_set_float(v->features, "duration_stretch", 100.0f / (float)Speed);
    if (Pitch != 100 && Pitch > 0) {
        float base = get_param_float(v->features, "int_f0_target_mean", 100.0f);
        feat_set_float(v->features, "int_f0_target_mean", base * (float)Pitch / 100.0f);
        cst_wave *w0 = flite_text_to_wave(Text, v);
        feat_set_float(v->features, "int_f0_target_mean", base);
        if (!w0) return NULL;
        short *o = cst_alloc(short, w0->num_samples ? w0->num_samples : 1);
        memmove(o, w0->samples, w0->num_samples * sizeof(short));
        *Samples = w0->num_samples; *SampleRate = w0->sample_rate;
        delete_wave(w0);
        return o;
    }
    cst_wave *w = flite_text_to_wave(Text, v);
    if (!w || !w->num_samples) { if (w) delete_wave(w); return NULL; }
    short *out = cst_alloc(short, w->num_samples);
    memmove(out, w->samples, w->num_samples * sizeof(short));
    *Samples = w->num_samples;
    *SampleRate = w->sample_rate;
    delete_wave(w);
    return out;
}

void NfFree(short *P) { cst_free(P); }
