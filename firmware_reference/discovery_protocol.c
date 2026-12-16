#include "discovery_protocol.h"
#include <string.h>
static const uint8_t magic[8]={'M','H','F','D','S','C','0','1'};
int MhfDiscovery_Encode(uint8_t out[12],uint16_t port,uint16_t group){
    if(!out || !port || !group)return 0;
    memcpy(out,magic,8);out[8]=(uint8_t)port;out[9]=(uint8_t)(port>>8);
    out[10]=(uint8_t)group;out[11]=(uint8_t)(group>>8);return 1;
}
int MhfDiscovery_Decode(const uint8_t *data,size_t size,uint16_t expected_group,uint16_t *tcp_port){
    uint16_t port,group;
    if(!data || !tcp_port || size!=12 || memcmp(data,magic,8))return 0;
    port=(uint16_t)(data[8]|((uint16_t)data[9]<<8));group=(uint16_t)(data[10]|((uint16_t)data[11]<<8));
    if(!port || !expected_group || group!=expected_group)return 0;
    *tcp_port=port;return 1;
}
int MhfDiscovery_AcceptSource(uint32_t own_ip,uint32_t mask,uint32_t sender_ip){
    uint32_t host_mask=~mask,network=own_ip&mask;
    /* Require a contiguous IPv4 mask with at least two host bits. */
    if(!mask || host_mask<3u || (host_mask&(host_mask+1u)))return 0;
    if((own_ip&host_mask)==0u || (own_ip&host_mask)==host_mask)return 0;
    if(!sender_ip || sender_ip==own_ip || (sender_ip>>24)==127u || (sender_ip>>24)>=224u)return 0;
    if((sender_ip&mask)!=network || sender_ip==network || sender_ip==(network|host_mask))return 0;
    return 1;
}
