#ifndef MHF_DISCOVERY_PROTOCOL_H
#define MHF_DISCOVERY_PROTOCOL_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define MHF_DISCOVERY_UDP_PORT 39099u
#define MHF_DISCOVERY_PACKET_SIZE 12u
#define MHF_DISCOVERY_GROUP 1u
/* Layout: ASCII MHFDSC01 (8), TCP port little endian (2), group LE (2). */
int MhfDiscovery_Encode(uint8_t out[MHF_DISCOVERY_PACKET_SIZE],uint16_t port,uint16_t group);
int MhfDiscovery_Decode(const uint8_t *data,size_t size,uint16_t expected_group,uint16_t *tcp_port);
/* IPv4 arguments are numeric host-order values, e.g. 192.168.1.100 = 0xC0A80164. */
int MhfDiscovery_AcceptSource(uint32_t own_ip,uint32_t mask,uint32_t sender_ip);
#ifdef __cplusplus
}
#endif
#endif
