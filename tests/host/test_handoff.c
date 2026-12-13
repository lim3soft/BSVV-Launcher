#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "osptek_handoff.h"

int main(int argc,char **argv)
{
    assert(argc==3);
    uint32_t size=(uint32_t)strtoul(argv[2],NULL,10);
    osptek_handoff_t t=osptek_handoff_make(0,size,17);
    assert(osptek_handoff_consume(&t,true)==0); /* one-use launch selects OTA_0 */
    assert(osptek_handoff_consume(&t,true)==-1); /* second reset returns to factory */
    t=osptek_handoff_make(1,size,18);
    assert(osptek_handoff_consume(&t,true)==1);
    assert(osptek_handoff_consume(&t,true)==-1);
    t=osptek_handoff_make(0,size,18);
    assert(osptek_handoff_consume(&t,false)==-1); /* power-on never auto-boots an app */
    t=osptek_handoff_make(0,size,19);t.checksum^=1;
    assert(osptek_handoff_consume(&t,true)==-1);
    printf("%s: launch ticket -> OTA_0; ticket consumed -> factory; invalid and cold-boot tickets rejected\n",argv[1]);
    return 0;
}
