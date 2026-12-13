#include "osptek_handoff.h"
#include <stddef.h>
#include <string.h>

static uint32_t checksum(const osptek_handoff_t *t)
{
    const uint8_t *p=(const uint8_t *)t;
    uint32_t h=2166136261u;
    for(size_t i=0;i<offsetof(osptek_handoff_t,checksum);i++)h=(h^p[i])*16777619u;
    return h;
}

osptek_handoff_t osptek_handoff_make(uint32_t app_index,uint32_t image_size,uint32_t generation)
{
    osptek_handoff_t t={.magic=OSPTEK_HANDOFF_MAGIC,.app_index=app_index,
        .inverse_index=~app_index,.image_size=image_size,.generation=generation};
    t.checksum=checksum(&t);
    return t;
}

int osptek_handoff_consume(osptek_handoff_t *t,bool software_reset)
{
    if(!t)return -1;
    osptek_handoff_t old=*t;
    memset(t,0,sizeof(*t));
    if(!software_reset||old.magic!=OSPTEK_HANDOFF_MAGIC||old.app_index>=32||
       old.inverse_index!=~old.app_index||old.image_size<24||old.reserved[0]||old.reserved[1]||
       old.checksum!=checksum(&old))return -1;
    return (int)old.app_index;
}
