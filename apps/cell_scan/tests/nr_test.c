#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "cell_search.h"
int main(void){
  int8_t x[127]; nr_mseq(x,4,0x76);
  for(int i=0;i<127;i++) assert(x[i]==1||x[i]==-1);
  for(int nid2=0;nid2<3;nid2++) for(int n=0;n<127;n++){ int v=nr_pss_value(nid2,n); assert(v==1||v==-1); }
  /* nr_mix: a raw complex tone at +100 kHz, shifted by hz: output phase step should match (f-hz)*d/Fs. */
  enum { N = 1200, D = 6 };
  uint32_t w[1200]; float out[2*300];
  const double f = 100e3, two_pi = 6.283185307179586;
  for(int k=0;k<N;k++){
    double ph = two_pi * f * k / 16e6;
    int qi=(int)lround(300*cos(ph)), qq=(int)lround(300*sin(ph));
    w[k] = ((uint32_t)(qi & 0x3ff) << 10) | (uint32_t)(qq & 0x3ff);
  }
  int m = nr_mix(w, N, 0, D, 0.0f, out, 300);
  assert(m > 100);
  /* Correlation with expected phasor at f*D/16e6 should dominate. */
  double sr=0,si=0; int cnt=0;
  for(int k=1;k<m;k++){
    double ph = two_pi * f * (k*D) / 16e6;
    sr += out[2*k]*cos(ph) + out[2*k+1]*sin(ph);
    si += out[2*k+1]*cos(ph) - out[2*k]*sin(ph);
    cnt++;
  }
  double mag = sqrt(sr*sr+si*si)/cnt;
  printf("nr_mix tone mag %.1f\n", mag);
  assert(mag > 50.0);
  puts("nr passed"); return 0;
}
