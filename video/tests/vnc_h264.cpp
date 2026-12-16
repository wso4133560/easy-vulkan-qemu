/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdint.h>
#include "evq_h264.h"
#include <stdio.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"failed %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    static const uint8_t key[] = {0,0,0,1,0x67,100,0,31,0,0,1,0x68,0x10,
                                  0,0,1,6,1,0,0,1,0x65,0x70,0,0,3,1};
    static const uint8_t p[] = {0,0,1,0x41,0x11,0,0,3,1,0x80};
    static const uint8_t two[] = {0,0,1,0x41,0x21,0,0,1,0x41,0x34};
    static const uint8_t truncated[] = {0,0,1,0x41,0x21,0,0,1};
    static const uint8_t end[] = {0,0,1,0x41,0x21,0,0,1,6,0x36};
    static const uint8_t invalid[] = {0,0,1,0x81,0x21};
    CHECK(evq_h264_geometry(1024,768));
    CHECK(evq_h264_geometry(1366,768));
    CHECK(evq_h264_geometry(3840,2160));
    CHECK(!evq_h264_geometry(0,720));
    CHECK(!evq_h264_geometry(1024,767));
    CHECK(!evq_h264_geometry(801,600));
    CHECK(!evq_h264_geometry(4098,2160));
    CHECK(!evq_h264_geometry(1280,2162));
    CHECK(evq_h264_packet(key,sizeof(key),1));
    CHECK(evq_h264_packet(key,sizeof(key),0));
    CHECK(evq_h264_packet(p,sizeof(p),0));
    CHECK(!evq_h264_packet(p,sizeof(p),1));
    CHECK(!evq_h264_packet(key+8,sizeof(key)-8,1));
    CHECK(!evq_h264_packet(key,13,0));
    CHECK(!evq_h264_packet(key+2,sizeof(key)-2,1));
    CHECK(!evq_h264_packet(NULL,0,0));
    CHECK(!evq_h264_packet(p,EVQ_AVC_MAX_PACKET+1,0));
    CHECK(!evq_h264_packet(invalid,sizeof(invalid),0));
    CHECK(!evq_h264_packet(two,sizeof(two),0));
    CHECK(!evq_h264_packet(truncated,sizeof(truncated),0));
    CHECK(!evq_h264_packet(end,sizeof(end),0));
    for (size_t i=0;i<23;i++) CHECK(!evq_h264_packet(key,i,1));
    puts("H.264 geometry, Annex B and refresh checks passed");
    return 0;
}
