/* The Windows ICD uses opaque 64-bit object IDs rather than small indexes. */
typedef struct {
    uint64_t id;
    struct vkr_object value;
    bool timeline,signaled;
    VkDevice owner;
    VkQueue queue;
    VkImage capture_image;
    VkExtent3D capture_extent;
    VkPhysicalDevice gpu;
    uint32_t family;
    VkDescriptorPool pool;
} LabObject;
static VkDevice object_device;
static void select_device(VkDevice device);
static LabObject *table;
enum { MAX_OBJECTS = 16384 };
static struct vkr_object *lab_lookup(uint64_t id, VkObjectType type)
{
    for (unsigned i = 0; i < MAX_OBJECTS; ++i)
        if (table[i].id == id && table[i].value.type == type) {
            if (table[i].owner) {
                CHECK(!object_device || object_device==table[i].owner);
                if (!object_device) select_device(table[i].owner);
            }
            return &table[i].value;
        }
    CHECK(false);
    return NULL;
}
static void bind_object(uint64_t id, VkObjectType type, uintptr_t native)
{
    CHECK(id && native);
    LabObject *slot = NULL;
    for (unsigned i = 0; i < MAX_OBJECTS; ++i) {
        CHECK(table[i].id != id);
        if (!table[i].id && !slot) slot = &table[i];
    }
    if (!slot) fprintf(stderr,"LAB full while creating type=%u\n",type);
    CHECK(slot);
    *slot = (LabObject){.id=id,.value={{native},type},.owner=type==VK_OBJECT_TYPE_DEVICE ?
        (VkDevice)native : object_device};
    if ((slot-table)%2048==2047) fprintf(stderr,"LAB objects index=%zu type=%u\n",(size_t)(slot-table),type);
}
static uintptr_t wire_handle(uintptr_t native, VkObjectType type)
{
    for (unsigned i = 0; i < MAX_OBJECTS; ++i)
        if (table[i].value.type == type && table[i].value.handle.u64 == native)
            return table[i].id;
    CHECK(false);
    return 0;
}
