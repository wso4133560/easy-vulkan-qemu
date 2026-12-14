/* Each slot belongs to one resource, not to the whole device. No resource
 * callbacks, borrowed pointers or worker accesses survive publication. */
#include "window_ticket.h"

struct window_slot {
   struct window_job job;
   evq_window_stream stream;
   evq_window_ticket request, receipt;
   UINT id;
   ID3D11Fence *gpu;
   PTP_WORK work;
   HANDLE locked, done;
   bool issued;
};

/* Trace fields: stream id, present sequence, generation, ring index, result.
 * The low 32 bits are sufficient for these bounded captures. The actual
 * ticket and D3D11 fence always use the full 64-bit generation. */
static void window_slot_trace(struct window_slot *slot, UINT64 start, UINT kind, UINT status)
{
   vgpuAv1TraceEnd(start, kind, slot->id, slot->job.seq, (UINT)slot->request.generation,
                   slot->request.index, status);
}

static void CALLBACK window_slot_read(PTP_CALLBACK_INSTANCE instance, PVOID data, PTP_WORK work)
{
   struct window_slot *slot = data;
   const evq_window_ticket ticket = slot->request;
   UINT64 start = vgpuAv1TraceBegin();
   /* The fence is only a hint for a nonblocking map. Its completion does
    * not prove that the coherent destination contains this generation. */
   UINT64 value = slot->issued ? ID3D11Fence_GetCompletedValue(slot->gpu) : 0;
   slot->job.nonblocking = evq_copy_complete(value, ticket.generation);
   window_read(instance, &slot->job, work);
   if (slot->job.ok && value != UINT64_MAX)
      slot->receipt = ticket;
   window_slot_trace(slot, start, 86, !slot->receipt.generation ? 0 :
                     slot->job.nonblocking ? 2 : 1);
   /* Final access. In particular no worker uses the source after this. */
   SetEvent(slot->done);
}

static void window_slot_free(struct window_slot *slot)
{
   if (!slot) return;
   if (slot->work) {
      WaitForThreadpoolWorkCallbacks(slot->work, FALSE);
      CloseThreadpoolWork(slot->work);
   }
   if (slot->gpu) ID3D11Fence_Release(slot->gpu);
   if (slot->done) CloseHandle(slot->done);
   if (slot->locked) CloseHandle(slot->locked);
   free(slot);
}

static void window_slots_destroy(PTRITON_RESOURCE r)
{
   for (UINT k = 0; k < VGPU_BLT_SOURCE_RING; k++) {
      window_slot_free(r->vgpuSlots[k]);
      r->vgpuSlots[k] = NULL;
   }
}

static struct window_slot *window_slot_begin(PTRITON_DEVICE dev, struct window_state *state,
                                              PTRITON_RESOURCE src, UINT k)
{
   struct window_slot *slot = src->vgpuSlots[k];
   if (!slot) {
      slot = calloc(1, sizeof(*slot));
      if (!slot) return NULL;
      slot->id = vgpuAv1TraceId();
      slot->locked = CreateEventW(NULL, FALSE, FALSE, NULL);
      slot->done = CreateEventW(NULL, FALSE, FALSE, NULL);
      slot->work = CreateThreadpoolWork(window_slot_read, slot, NULL);
      if (!slot->id || !slot->locked || !slot->done || !slot->work) {
         window_slot_free(slot);
         return NULL;
      }
      ID3D11Device5 *d5 = NULL;
      if (state->copy_context &&
          SUCCEEDED(ID3D11Device1_QueryInterface(dev->pDev1, &IID_ID3D11Device5, (void **)&d5)) && d5) {
         ID3D11Device5_CreateFence(d5, 0, D3D11_FENCE_FLAG_NONE, &IID_ID3D11Fence, (void **)&slot->gpu);
         ID3D11Device5_Release(d5);
      }
      src->vgpuSlots[k] = slot;
   }
   if (slot->stream.pending || !ResetEvent(slot->done) || !ResetEvent(slot->locked))
      return NULL;
   slot->request = evq_window_begin(&slot->stream, slot->id, k);
   slot->receipt = (evq_window_ticket){0};
   slot->issued = false;
   return slot->request.generation ? slot : NULL;
}

static void window_slot_submit(struct window_slot *slot, struct window_state *state)
{
   UINT64 start = vgpuAv1TraceBegin();
   if (slot->gpu)
      slot->issued = SUCCEEDED(ID3D11DeviceContext4_Signal(state->copy_context, slot->gpu,
                                                            slot->request.generation));
   window_slot_trace(slot, start, 85, slot->issued);
}

static bool window_slot_wait(struct window_slot *slot)
{
   UINT64 start = vgpuAv1TraceBegin();
   bool signalled = SetEvent(slot->locked) && WaitForSingleObject(slot->done, 250) == WAIT_OBJECT_0;
   /* Never unlock a destination still in use. An exceptional timeout or a
    * failed event drains this slot, never a device-wide queue. */
   if (!signalled) WaitForThreadpoolWorkCallbacks(slot->work, FALSE);
   bool valid = signalled && evq_window_match(slot->request, slot->receipt);
   window_slot_trace(slot, start, 87, valid);
   return valid;
}
