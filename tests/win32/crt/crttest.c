#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <setjmp.h>
#include <time.h>
#include <ctype.h>
static int cmp(const void*a,const void*b){return *(const int*)a-*(const int*)b;}
static jmp_buf jb;
static void jumper(int n){ longjmp(jb,n); }
static int pass=0, fail=0;
#define CHECK(c,name) do{ printf("<%s>",name); if(c){pass++;} else {fail++; printf("FAIL: %s\n",name);} }while(0)
int main(int argc,char**argv){
  char buf[256]; int i;
  printf("ApexOS msvcrt test, argc=%d argv0=%s\n",argc,argv[0]);
  printf("A");sprintf(buf,"%d %d",1,2);printf("B:%s",buf);sprintf(buf,"%5.2f",1.5);printf("C:%s",buf);
  sprintf(buf,"%d %5.2f %s %x %c %e",42,3.14159,"str",255,'Z',12345.678);
  printf("fmt: %s\n",buf);
  CHECK(strncmp(buf,"42  3.14 str ff Z 1.23",22)==0,"sprintf");
  int a[8]={5,3,9,1,7,2,8,4}; qsort(a,8,sizeof(int),cmp);
  CHECK(a[0]==1&&a[7]==9,"qsort");
  CHECK(fabs(strtod("2.5e3",NULL)-2500.0)<1e-9,"strtod");
  CHECK(fabs(sqrt(2.0)-1.41421356)<1e-6,"sqrt");
  CHECK(fabs(sin(0.5)-0.47942553)<1e-6,"sin");
  CHECK(fabs(pow(2,10)-1024)<1e-9,"pow");
  CHECK(atoi("-123")==-123 && strtol("0x1F",NULL,16)==31,"atoi/strtol");
  FILE*f=fopen("C:\\CRTTEST.TXT","w"); CHECK(f!=NULL,"fopen w");
  if(f){ for(i=0;i<5;i++) fprintf(f,"line %d\n",i); fclose(f); }
  f=fopen("C:\\CRTTEST.TXT","r"); CHECK(f!=NULL,"fopen r");
  if(f){ int n=0; while(fgets(buf,sizeof buf,f)) n++; fclose(f); CHECK(n==5,"fgets lines"); }
  int r=setjmp(jb); if(r==0) jumper(7); CHECK(r==7,"setjmp/longjmp");
  char*p=malloc(1000); strcpy(p,"hello"); p=realloc(p,5000); CHECK(strcmp(p,"hello")==0,"realloc"); free(p);
  CHECK(toupper('a')=='A' && isdigit('5'),"ctype");
  time_t t=time(NULL); CHECK(t>1000000000,"time");
  char *s=strdup("a,b,,c"); int toks=0; for(char*k=strtok(s,",");k;k=strtok(NULL,",")) toks++; CHECK(toks==3,"strtok");
  double d=0; int x=0; int sr=sscanf("17 2.5","%d %lf",&x,&d); printf("[sr=%d x=%d d=%f]",sr,x,d); CHECK(sr==2 && x==17 && d==2.5,"sscanf");
  printf("RESULT pass=%d fail=%d\n",pass,fail);
  return fail;
}
