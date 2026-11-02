/* HOST-ONLY ESTIMATE (not device evidence): allocation volume of the firmware's cJSON 1.7.19
 * (managed_components/espressif__cjson) parsing SYNTHETIC responses shaped like OpenSky states/all and
 * adsb.lol /v2/point. Counts every malloc cJSON makes (all <= 16 KB, i.e. "internal first" on the device). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
static size_t live, peak, n, total, maxreq, hist[8], nodes;
typedef struct { size_t sz; } H;
static void *m(size_t s){ H*h=malloc(sizeof(H)+s); h->sz=s; live+=s; total+=s; n++; if(s==sizeof(cJSON)) nodes++; if(live>peak)peak=live; if(s>maxreq)maxreq=s;
  int b = s<=16?0: s<=32?1: s<=64?2: s<=128?3: s<=256?4: s<=1024?5: 6; hist[b]++; return h+1; }
static void f(void*p){ if(!p)return; H*h=((H*)p)-1; live-=h->sz; free(h); }
static char buf[400000];
static void add(const char*s){ strcat(buf,s); }
static void opensky(int k){ buf[0]=0; add("{\"time\":1791544200,\"states\":[");
  for(int i=0;i<k;i++){ char t[400]; snprintf(t,sizeof t,"%s[\"a%05x\",\"UAL%04d  \",\"United States\",1791544199,1791544199,-121.%06d,37.%06d,%d.48,false,%d.12,%d.07,-%d.25,null,%d.86,\"%04d\",false,0,0]",
    i?",":"",i,1000+i,123456+i,345678+i,3000+i*100,200+i,180+i,i%20,3100+i*100,1200+i); add(t);} add("]}"); }
static void adsblol(int k, int full){ buf[0]=0; add("{\"ac\":[");
  for(int i=0;i<k;i++){ char t[1400]; if(full&&(i%3)!=2)
    snprintf(t,sizeof t,"%s{\"hex\":\"a%05x\",\"type\":\"adsb_icao\",\"flight\":\"UAL%04d \",\"r\":\"N%d%02dUA\",\"t\":\"B738\",\"alt_baro\":%d,\"alt_geom\":%d,\"gs\":%d.3,\"ias\":%d,\"tas\":%d,\"mach\":0.%d,\"wd\":%d,\"ws\":%d,\"oat\":-%d,\"tat\":-%d,\"track\":%d.42,\"track_rate\":-0.03,\"roll\":0.53,\"mag_heading\":%d.11,\"true_heading\":%d.45,\"baro_rate\":-%d,\"geom_rate\":-%d,\"squawk\":\"%04d\",\"emergency\":\"none\",\"category\":\"A3\",\"nav_qnh\":1013.6,\"nav_altitude_mcp\":%d,\"nav_heading\":%d.0,\"nav_modes\":[\"autopilot\",\"vnav\",\"tcas\"],\"lat\":37.%06d,\"lon\":-121.%06d,\"nic\":8,\"rc\":186,\"seen_pos\":0.4,\"version\":2,\"nic_baro\":1,\"nac_p\":9,\"nac_v\":1,\"sil\":3,\"sil_type\":\"perhour\",\"gva\":2,\"sda\":2,\"alert\":0,\"spi\":0,\"mlat\":[],\"tis_b\":[],\"messages\":%d,\"seen\":0.1,\"rssi\":-%d.6,\"dst\":%d.012,\"dir\":%d.4}",
     i?",":"",i,1000+i,i,i%100,3000+i*100,3150+i*100,250+i,240,300,7,270,20+i%9,30,10,180+i,165+i,170+i,64*i,64*i,1200+i,3000+i*100,180,123456+i,345678+i,12000+i,20+i%9,i,i*7%360);
   else snprintf(t,sizeof t,"%s{\"hex\":\"a%05x\",\"type\":\"adsb_icao\",\"flight\":\"N%dAB    \",\"r\":\"N%dAB\",\"t\":\"C172\",\"alt_baro\":%d,\"alt_geom\":%d,\"gs\":%d.1,\"track\":%d.2,\"baro_rate\":%d,\"squawk\":\"1200\",\"emergency\":\"none\",\"category\":\"A1\",\"lat\":37.%06d,\"lon\":-121.%06d,\"nic\":8,\"rc\":186,\"seen_pos\":1.2,\"version\":2,\"nac_p\":9,\"nac_v\":1,\"sil\":3,\"sil_type\":\"perhour\",\"mlat\":[],\"tis_b\":[],\"messages\":%d,\"seen\":0.4,\"rssi\":-%d.1,\"dst\":%d.5,\"dir\":%d.0}",
     i?",":"",i,100+i,100+i,1500+i*10,1550+i*10,95+i,i*11%360,64*(i%4),223456+i,445678+i,3000+i,22+i%7,i%30,i*13%360);
   add(t);} add("],\"msg\":\"No error\",\"now\":1791544200123,\"total\":"); char t[64]; snprintf(t,sizeof t,"%d,\"ctime\":1791544200103,\"ptime\":1}",k); add(t); }
static void run(const char*name,int k){ live=peak=n=total=maxreq=nodes=0; memset(hist,0,sizeof hist);
  size_t len=strlen(buf); cJSON*r=cJSON_Parse(buf); if(!r){printf("parse fail\n");exit(1);} size_t atEnd=live; cJSON_Delete(r);
  /* device estimate: TLSF adds a 4-byte header per block and rounds to 4 (min block 12 B incl. header) */
  size_t req32 = peak - nodes*(sizeof(cJSON)-40);   /* same allocations with the 40-byte 32-bit cJSON node */
  size_t heap32 = 0; /* + 4-byte TLSF block header each, rounded up to 4, min block 12 B (estimate) */
  heap32 = req32 + 4*n + 2*n; /* ~2 B average rounding */
  printf("%-20s %3d ac | json %6zu B | allocs %5zu (nodes %5zu) | live at peak, 32-bit: %6zu B requested, ~%6zu B heap | largest single %3zu B | live after Delete %zu\n",
    name,k,len,n,nodes,req32,heap32,maxreq,live); (void)atEnd; }
int main(void){ cJSON_Hooks h={m,f}; cJSON_InitHooks(&h);
  printf("sizeof(cJSON)=%zu (host x86-64; 40 B on the 32-bit ESP32-S3)\n",sizeof(cJSON));
  int ks[]={5,20,35}; for(int i=0;i<3;i++){opensky(ks[i]); run("OpenSky states/all",ks[i]);}
  for(int i=0;i<3;i++){adsblol(ks[i],1); run("adsb.lol v2/point",ks[i]);}
  return 0; }
