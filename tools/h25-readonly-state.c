/* Known H25 CSR mapping, identity checked before reading mode. No writes. */
#include "firewire.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
int main(int argc,char **argv){
 if(argc!=3){fprintf(stderr,"usage: h25-readonly-state /dev/fwN GUID\n");return 2;}
 char *end;uint64_t expected=strtoull(argv[2],&end,16);
 if(*end||expected==0)return 2;
 char error[384];P1Fw *fw=p1_fw_open(argv[1],error,sizeof error);
 if(!fw){fprintf(stderr,"%s\n",error);return 1;}
 uint32_t hi,lo,cap44,cap48,enabled;
 if(p1_fw_read(fw,UINT64_C(0xfffff000040c),&hi)||p1_fw_read(fw,UINT64_C(0xfffff0000410),&lo)
    ||((uint64_t)hi<<32|lo)!=expected
    ||p1_fw_read(fw,UINT64_C(0xfffff0003044),&cap44)
    ||p1_fw_read(fw,UINT64_C(0xfffff0003048),&cap48)
    ||p1_fw_read(fw,UINT64_C(0xfffff0001008),&enabled)
    ||cap44!=UINT32_C(0x1b82b6ff)||cap48!=1||enabled!=0){
  fprintf(stderr,"Expected identified idle H25 with known capabilities: %s\n",p1_fw_error(fw));p1_fw_close(fw);return 1;
 }
 const struct{const char *name;uint64_t address;} fields[]={
  {"power_mode",UINT64_C(0xfffff0002208)},
  {"gain",UINT64_C(0xfffff000212c)},
  {"scrambling_seed",UINT64_C(0xfffff0002200)}
 };
 int result=0;
 for(unsigned i=0;i<sizeof fields/sizeof fields[0];++i){
  uint32_t value;
  if(p1_fw_read(fw,fields[i].address,&value)){fprintf(stderr,"%s: %s\n",fields[i].name,p1_fw_error(fw));result=1;break;}
  printf("%s address=%012" PRIx64 " value=%08" PRIx32 "\n",fields[i].name,fields[i].address,value);
 }
 p1_fw_close(fw);return result;
}
