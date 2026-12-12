/* Smoke test for librade_speech.so: loads it like piHPSDR will (dlopen) */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <dlfcn.h>

int main(int argc, char **argv) {
  const char *lib = argc > 1 ? argv[1] : "./librade_speech.so";
  void *h = dlopen(lib, RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND);

  if (!h) { printf("FAIL dlopen: %s\n", dlerror()); return 1; }

  int   (*fsz)(void)                          = dlsym(h, "rs_frame_size");
  int   (*nft)(void)                          = dlsym(h, "rs_feature_size");
  void *(*rnew)(void)                         = dlsym(h, "rs_new");
  void  (*rfree)(void *)                      = dlsym(h, "rs_free");
  int   (*synth)(void *, const float *, int16_t *) = dlsym(h, "rs_synth");

  if (!fsz || !nft || !rnew || !rfree || !synth) { printf("FAIL dlsym\n"); return 1; }

  int n = nft(), f = fsz();
  printf("feature size %d, frame size %d\n", n, f);

  void *s = rnew();
  if (!s) { printf("FAIL rs_new\n"); return 1; }

  float   *feat = calloc(n, sizeof(float));
  int16_t *pcm  = calloc(f, sizeof(int16_t));

  for (int i = 0; i < 8; i++) {
    int r = synth(s, feat, pcm);
    printf("frame %d -> %d samples\n", i, r);
  }

  rfree(s);
  printf("OK\n");
  return 0;
}
