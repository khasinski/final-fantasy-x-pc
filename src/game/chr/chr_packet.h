#ifndef FFX_CHR_PACKET_H
#define FFX_CHR_PACKET_H

#include "ffx/atel_chr_cmd.h"
#include "ffx/chr_gs_packet.h"

/* A character packet advances one quadword per DMA tag or payload slot. */
typedef union {
    ChrDmaTag dma;
    V0GifTag gif;
    u_long128 q;
    u64 d[2];
    u32 w[4];
    float f[4];
} QwPkt;

/* The matrices of the part that is drawn: Ch_DrawSetPacketParams calculates, Ch_DrawModel uses them. */
extern V2Vec4 g_ChrPacketLocalLightMatrix[4];
extern V2Vec4 g_ChrPacketLocalScreenMatrix[4];
extern V2Vec4 g_ChrPacketLocalClipMatrix[4];
extern V2Vec4 g_ChrPacketShadowClipMatrix[4];
extern V2Vec4 g_ChrPacketShadowScreenMatrix[4];

void Ch_DrawModel(ChrEnt *arg);
void Ch_PacketSetAuronPonytailFix(int on);
void Ch_PacketSetKimahriHairFix(int on);
QwPkt *Ch_PacketAppendFlush(QwPkt *pkt);
QwPkt *Ch_TextureUploadPktWrite(QwPkt *pkt, ChrTextureUpload *t);
QwPkt *Ch_TextureSendSpecular(QwPkt *pkt);

#endif
