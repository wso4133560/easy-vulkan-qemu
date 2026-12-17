/* Venus imports an already-waited binary payload as resource 0. This
 * synchronous renderer never accepts an unsatisfied GPU wait on the BQL. */
static LabObject *semaphore(VkSemaphore sem)
{
    for (unsigned i=0;i<MAX_OBJECTS;i++)
        if (table[i].value.type==VK_OBJECT_TYPE_SEMAPHORE &&
            table[i].value.handle.u64==(uintptr_t)sem) return &table[i];
    CHECK(false);
    return NULL;
}
static void mark_signal(VkSemaphore sem)
{
    LabObject *s=semaphore(sem);
    if (!s->timeline) {
        CHECK(!s->signaled);
        s->signaled=true;
    }
}
static void check_wait(VkSemaphore sem,uint64_t value)
{
    LabObject *s=semaphore(sem);
    if (s->timeline) {
        uint64_t done=0;
        CHECK(vkGetSemaphoreCounterValue(current->device,sem,&done)==VK_SUCCESS);
        if (done<value && media.count) {
            CHECK(lab_finish_frame(true));
            CHECK(vkGetSemaphoreCounterValue(current->device,sem,&done)==VK_SUCCESS);
        }
        CHECK(done>=value);
    } else {
        CHECK(s->signaled);
        s->signaled=false;
    }
}
HANDLER(CreateSemaphore)
{
    UNWRAP(CreateSemaphore);
    CHECK(a->pCreateInfo && a->pSemaphore);
    VkSemaphore sem=NULL;
    bool timeline=false;
    for (const VkBaseInStructure *p=a->pCreateInfo->pNext;p;p=p->pNext) {
        CHECK(p->sType==VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO);
        timeline=((const VkSemaphoreTypeCreateInfo *)p)->semaphoreType==VK_SEMAPHORE_TYPE_TIMELINE;
    }
    a->ret=vkCreateSemaphore(a->device,a->pCreateInfo,NULL,&sem);
    if (a->ret!=VK_SUCCESS) return;
    bind_object((uintptr_t)*a->pSemaphore,VK_OBJECT_TYPE_SEMAPHORE,(uintptr_t)sem);
    semaphore(sem)->timeline=timeline;
}
DROP(Semaphore,semaphore)
RESULT(GetSemaphoreCounterValue,a->device,a->semaphore,a->pValue)
RESULT(SignalSemaphore,a->device,a->pSignalInfo)
RESULT(WaitSemaphores,a->device,a->pWaitInfo,a->timeout>10000000ULL?10000000ULL:a->timeout)
HANDLER(ImportSemaphoreResourceMESA)
{
    UNWRAP(ImportSemaphoreResourceMESA);
    const VkImportSemaphoreResourceInfoMESA *res=a->pImportSemaphoreResourceInfo;
    CHECK(current->first_queue && res && !res->resourceId && !res->pNext);
    CHECK(!semaphore(res->semaphore)->timeline);
    mark_signal(res->semaphore);
    VkSubmitInfo signal={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .signalSemaphoreCount=1,.pSignalSemaphores=&res->semaphore};
    CHECK(vkQueueSubmit(current->first_queue,1,&signal,NULL)==VK_SUCCESS);
    CHECK(vkQueueWaitIdle(current->first_queue)==VK_SUCCESS);
}
DO(CmdPipelineBarrier2,a->commandBuffer,a->pDependencyInfo)
HANDLER(QueueSubmit2)
{
    UNWRAP(QueueSubmit2);
    CHECK(a->submitCount<=16);
    for (unsigned i=0;i<a->submitCount;i++) {
        const VkSubmitInfo2 *s=&a->pSubmits[i];
        for (unsigned j=0;j<s->waitSemaphoreInfoCount;j++) {
            const VkSemaphoreSubmitInfo *w=s->pWaitSemaphoreInfos+j;
            check_wait(w->semaphore,w->value);
        }
        for (unsigned j=0;j<s->signalSemaphoreInfoCount;j++)
            mark_signal(s->pSignalSemaphoreInfos[j].semaphore);
    }
    unsigned mask=0;
    if (!a->fence && media.ready && media.submissions[0].fence &&
        current->compositor && current->device==media.dev) {
        for (unsigned i=0;i<a->submitCount;i++)
            for (unsigned j=0;j<a->pSubmits[i].commandBufferInfoCount;j++)
                mask|=media_mask(a->pSubmits[i].pCommandBufferInfos[j].commandBuffer);
        Submission *s=media_reserve(a->queue,mask);
        a->ret=vkQueueSubmit2(a->queue,a->submitCount,a->pSubmits,s->fence);
        CHECK(a->ret==VK_SUCCESS);
        media_commit(s);
        current->submits++;
        return;
    }
    CHECK(lab_finish_frame(true));
    a->ret=vkQueueSubmit2(a->queue,a->submitCount,a->pSubmits,a->fence);
    CHECK(a->ret==VK_SUCCESS && vkQueueWaitIdle(a->queue)==VK_SUCCESS);
    for (unsigned i=0;i<a->submitCount;i++)
        for (unsigned j=0;j<a->pSubmits[i].commandBufferInfoCount;j++)
            media_submitted(a->pSubmits[i].pCommandBufferInfos[j].commandBuffer);
    current->submits++;
}
#define SYNC_HANDLERS ON(CreateSemaphore),ON(DestroySemaphore),ON(SignalSemaphore), \
    ON(GetSemaphoreCounterValue),ON(WaitSemaphores),ON(ImportSemaphoreResourceMESA), \
    ON(CmdPipelineBarrier2),ON(QueueSubmit2)
