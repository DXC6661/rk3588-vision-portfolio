#ifndef MHF_CHANNEL_H
#define MHF_CHANNEL_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
/* Wire: A5 5A PORT LEN PAYLOAD CHECK; CHECK=sum(PORT,LEN,PAYLOAD) low 8.
 * PORT 4=X/UART4, 5=Y/UART5. LEN 5..106. Laser remains raw AA F3 B3 ... (7).
 * Sink receives a complete validated packet; frame memory is valid in callback.
 */
typedef struct {uint8_t bytes[111];size_t used;uint32_t last;} MhfChannelParser;
typedef void (*MhfChannelSink)(uint8_t port,const uint8_t *payload,size_t length,void *context);
static inline int MhfChannelMotorValid(const uint8_t *p,size_t n){
    size_t i;uint8_t sum=0;
    if(!p||n<5||p[0]!=0x3e||p[2]<1||p[2]>32||p[3]>100)return 0;
    if(n!=(size_t)(5+p[3]+(p[3]?1:0)))return 0;
    for(i=0;i<4;++i)sum=(uint8_t)(sum+p[i]);
    if(sum!=p[4])return 0;
    if(p[3]){sum=0;for(i=5;i<n-1;++i)sum=(uint8_t)(sum+p[i]);if(sum!=p[n-1])return 0;}
    return 1;
}
static inline size_t MhfChannelEncode(uint8_t port,const uint8_t *payload,size_t n,uint8_t *out,size_t capacity){
    size_t i;uint8_t sum;
    if((port!=4&&port!=5)||!out||capacity<n+5||!MhfChannelMotorValid(payload,n))return 0;
    out[0]=0xa5;out[1]=0x5a;out[2]=port;out[3]=(uint8_t)n;memcpy(out+4,payload,n);
    sum=(uint8_t)(port+n);for(i=0;i<n;++i)sum=(uint8_t)(sum+payload[i]);out[n+4]=sum;return n+5;
}
static inline void MhfChannelReset(MhfChannelParser *s){s->used=0;s->last=0;}
static inline void MhfChannelFeed(MhfChannelParser *s,const uint8_t *p,size_t n,uint32_t now,MhfChannelSink sink,void *context){
    size_t i,j,want;uint8_t sum,port;
    if((uint32_t)(now-s->last)>500)s->used=0;
    s->last=now;
    for(i=0;i<n;++i){
        if(s->used==sizeof(s->bytes)){--s->used;memmove(s->bytes,s->bytes+1,s->used);}
        s->bytes[s->used++]=p[i];
        while(s->used){
            want=0;port=0;
            if(s->bytes[0]==0xa5){
                if(s->used<2)break;
                if(s->bytes[1]==0x5a){
                    if(s->used<4)break;
                    if((s->bytes[2]==4||s->bytes[2]==5)&&s->bytes[3]>=5&&s->bytes[3]<=106){want=s->bytes[3]+5;port=s->bytes[2];}
                }
            }else if(s->bytes[0]==0xaa){
                if(s->used<3)break;
                if(s->bytes[1]==0xf3&&s->bytes[2]==0xb3)want=7;
            }
            if(want&&s->used<want)break;
            if(want){
                sum=0;
                if(port){
                    for(j=2;j<want-1;++j)sum=(uint8_t)(sum+s->bytes[j]);
                    if(sum!=s->bytes[want-1]||!MhfChannelMotorValid(s->bytes+4,want-5))want=0;
                }else {
                    for(j=0;j<6;++j)sum=(uint8_t)(sum+s->bytes[j]);
                    if(sum!=s->bytes[6]||s->bytes[3]>1||s->bytes[4]>10||s->bytes[5]!=0)want=0;
                }
            }
            if(want){sink(port,s->bytes+(port?4:0),port?want-5:want,context);s->used-=want;memmove(s->bytes,s->bytes+want,s->used);}
            else{--s->used;memmove(s->bytes,s->bytes+1,s->used);}
        }
    }
}
#endif
