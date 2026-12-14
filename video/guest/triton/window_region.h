/* Immutable producer generations. Coordinates are half open. Unknown coverage
 * conflicts with every pending use of the same allocation. No image writes
 * are performed by the presenter. Windows retains ownership of its readers. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define EVQ_PUBLISH_SLOTS 6u
typedef struct evq_region {
   uint32_t l,t,r,b;
} evq_region;

typedef struct evq_owner {
   uintptr_t image;
   uint32_t allocation;
   evq_region area;
   uint32_t generation;
   bool active, submitting;
} evq_owner;

static inline bool evq_region_add(evq_region *u, int32_t l, int32_t t,
                                  int32_t r, int32_t b, uint32_t w,uint32_t h)
{
   if (l<0 || t<0 || l>=r || t>=b || (uint32_t)r>w || (uint32_t)b>h) return false;
   if (!u->r || (uint32_t)l<u->l) u->l=(uint32_t)l;
   if (!u->b || (uint32_t)t<u->t) u->t=(uint32_t)t;
   if ((uint32_t)r>u->r) u->r=(uint32_t)r;
   if ((uint32_t)b>u->b) u->b=(uint32_t)b;
   return true;
}

static inline bool evq_region_conflict(const evq_owner *o, uintptr_t image,
                                       uint32_t allocation, evq_region a)
{
   return o->active && (image==o->image || allocation==o->allocation) &&
      a.l<o->area.r && o->area.l<a.r && a.t<o->area.b && o->area.t<a.b;
}

static inline bool evq_claim(evq_owner *o, uintptr_t image, uint32_t allocation,evq_region area)
{
   if (o->active || o->submitting || !image || !allocation || area.l>=area.r ||
       area.t>=area.b || o->generation>=0xfffffffeu) return false;
   o->image=image; o->allocation=allocation; o->area=area;
   ++o->generation;
   o->active=true; o->submitting=true;
   return true;
}

static inline bool evq_returned(evq_owner *o,uint32_t generation)
{
   if (!o->active || !o->submitting || generation!=o->generation) return false;
   o->submitting=false;
   return true;
}

static inline bool evq_retire(evq_owner *o,uint32_t generation,bool joined)
{
   if (!o->active || o->submitting || generation!=o->generation || !joined) return false;
   o->image=0; o->allocation=0; o->active=false;
   return true;
}
