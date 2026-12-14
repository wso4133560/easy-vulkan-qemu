/* Device-local window pool. The caller serializes all operations with
 * presentLock. No application object, lock pointer or source is retained. */
#pragma once
#include "window_blt.h"
#define EVQ_POOL_SLOTS 12u
#define EVQ_POOL_NONE EVQ_POOL_SLOTS
#define EVQ_POOL_LIMIT (96u * 1024u * 1024u)
typedef struct evq_pool_entry {
   evq_blt_key key;
   uint32_t index, stream, ticket, owner;
   uint64_t bytes, age;
   bool rgba, busy, failed;
} evq_pool_entry;

typedef struct evq_pool_table {
   evq_pool_entry entries[EVQ_POOL_SLOTS];
   uint64_t bytes, age;
} evq_pool_table;

/* Three 32bpp images (staging, source and destination) plus two trailers.
 * This is a payload budget, not an estimate of actual physical residency. */
static inline uint64_t evq_pool_bytes(evq_blt_key key)
{
   if (!key.width || !key.height || key.width>4096 || key.height>4096 ||
       key.width*key.height>2097152) return 0;
   return (((uint64_t)key.width*key.height*4+63)&~(uint64_t)63)*3+128;
}

static inline bool evq_pool_idle(const evq_pool_entry *e)
{
   return e->stream && !e->busy && !e->failed && e->ticket;
}

static inline unsigned evq_pool_find(const evq_pool_table *p, evq_blt_key key, bool rgba,
                                     uint32_t index)
{
   for (unsigned i=0;i<EVQ_POOL_SLOTS;i++) {
      const evq_pool_entry *e=&p->entries[i];
      if (evq_pool_idle(e) && e->index==index && e->rgba==rgba &&
          evq_matches(e->key,key.width,key.height,key.format)) return i;
   }
   return EVQ_POOL_NONE;
}

/* Return a free slot if it fits, otherwise one evictable LRU entry.
 * A busy or unconfirmed entry never becomes an eviction candidate. */
static inline unsigned evq_pool_place(const evq_pool_table *p, uint64_t bytes)
{
   unsigned victim=EVQ_POOL_NONE;
   if (!bytes || bytes>EVQ_POOL_LIMIT) return victim;
   for (unsigned i=0;i<EVQ_POOL_SLOTS;i++) {
      const evq_pool_entry *e=&p->entries[i];
      if (!e->stream && p->bytes<=EVQ_POOL_LIMIT-bytes) return i;
      if (evq_pool_idle(e) && (victim==EVQ_POOL_NONE || e->age<p->entries[victim].age))
         victim=i;
   }
   return victim;
}

static inline bool evq_pool_evict(evq_pool_table *p, unsigned id)
{
   if (id>=EVQ_POOL_SLOTS || !evq_pool_idle(&p->entries[id])) return false;
   p->bytes-=p->entries[id].bytes;
   memset(&p->entries[id],0,sizeof(p->entries[id]));
   return true;
}

static inline bool evq_pool_start(evq_pool_table *p, unsigned id, evq_blt_key key, bool rgba,
                                  uint32_t index,uint32_t stream,uint32_t previous,uint32_t owner)
{
   uint64_t bytes=evq_pool_bytes(key);
   if (id>=EVQ_POOL_SLOTS || !bytes || !stream || !owner || index>=3 || previous>=0x7ffffffeu)
      return false;
   evq_pool_entry *e=&p->entries[id];
   if (!e->stream) {
      if (previous || p->bytes>EVQ_POOL_LIMIT-bytes) return false;
      e->bytes=bytes; e->index=index; e->key=key; e->rgba=rgba; e->stream=stream;
      p->bytes+=bytes;
   } else if (!evq_pool_idle(e) || e->ticket!=previous || e->stream!=stream ||
              e->index!=index || e->rgba!=rgba ||
              !evq_matches(e->key,key.width,key.height,key.format)) return false;
   e->busy=true; e->ticket=previous+1; e->owner=owner;
   return true;
}

static inline bool evq_pool_finish(evq_pool_table *p,unsigned id,uint32_t stream,
                                   uint32_t ticket,uint32_t owner,bool ok)
{
   if (id>=EVQ_POOL_SLOTS) return false;
   evq_pool_entry *e=&p->entries[id];
   if (!e->busy || e->stream!=stream || e->ticket!=ticket || e->owner!=owner) return false;
   e->busy=false; e->failed=!ok; e->age=++p->age;
   return true;
}
