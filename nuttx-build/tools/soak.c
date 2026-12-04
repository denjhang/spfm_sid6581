/* 按给定节奏连拉，看能不能长时间活下来
 *   用法: soak <总次数> <每N次让出2ms> */
#include <windows.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static HANDLE hop(void){
 GUID g;HidD_GetHidGuid(&g);
 HDEVINFO di=SetupDiGetClassDevsA(&g,NULL,NULL,DIGCF_PRESENT|DIGCF_DEVICEINTERFACE);
 SP_DEVICE_INTERFACE_DATA it;it.cbSize=sizeof it;
 for(DWORD i=0;SetupDiEnumDeviceInterfaces(di,NULL,&g,i,&it);i++){
  DWORD r=0;SetupDiGetDeviceInterfaceDetailA(di,&it,NULL,0,&r,NULL);
  PSP_DEVICE_INTERFACE_DETAIL_DATA_A d=malloc(r);d->cbSize=sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
  if(!SetupDiGetDeviceInterfaceDetailA(di,&it,d,r,NULL,NULL)){free(d);continue;}
  HANDLE t=CreateFileA(d->DevicePath,GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_EXISTING,0,NULL);
  free(d); if(t==INVALID_HANDLE_VALUE)continue;
  HIDD_ATTRIBUTES a;a.Size=sizeof a;
  if(HidD_GetAttributes(t,&a)&&a.VendorID==0x2E8A&&a.ProductID==0x1090){SetupDiDestroyDeviceInfoList(di);return t;}
  CloseHandle(t);}
 SetupDiDestroyDeviceInfoList(di);return INVALID_HANDLE_VALUE;}
int main(int argc,char**argv){
 int n=argc>1?atoi(argv[1]):100000;
 int every=argc>2?atoi(argv[2]):8;
 int gap=argc>3?atoi(argv[3]):2;
 timeBeginPeriod(1);
 HANDLE h=hop(); if(h==INVALID_HANDLE_VALUE){puts("no dev");return 1;}
 unsigned char q[65]; long chunks=0, frames=0; int lastSeq=-1,got=0,total=0;
 DWORD t0=GetTickCount();
 for(int i=0;i<n;i++){
  memset(q,0,65);
  if(!HidD_GetInputReport(h,q,65)){
   printf("FAIL at %d after %lu ms (%.0f/s)\n",i,(unsigned long)(GetTickCount()-t0),
          i*1000.0/(GetTickCount()-t0?GetTickCount()-t0:1));
   return 1;
  }
  if(q[21]=='M'&&q[22]=='R'){
   chunks++;
   int s=q[23],idx=q[24],tot=q[25];
   if(s!=lastSeq){lastSeq=s;got=0;}
   got++;
   if(got==tot){frames++;got=0;}
  }
  if(every>0 && i && (i%every)==0) Sleep(gap);
 }
 DWORD dt=GetTickCount()-t0;
 printf("OK %d gets in %lu ms = %.0f/s  chunks=%ld frames=%ld (%.1f fps)\n",
        n,(unsigned long)dt,n*1000.0/(dt?dt:1),chunks,frames,frames*1000.0/(dt?dt:1));
 CloseHandle(h); timeEndPeriod(1); return 0;}
