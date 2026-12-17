/* Freestanding 32-bit Multiboot guest for a disposable QEMU q35 machine.
 * Read the modern VirtIO GPU configuration and query its control queue.
 * No guest OS, filesystems, network, or host driver installation required. */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
__asm__(".section .multiboot,\"a\"\n"
        ".balign 4\n.long 0x1badb002, 0, -0x1badb002\n"
        ".text\n.global _start\n_start:\ncli\ncld\nmov $stack_top, %esp\ncall probe\n");

static void out32(u16 port, u32 value)
{
    __asm__ volatile ("outl %0,%1" :: "a"(value), "d"(port) : "memory");
}
static u32 in32(u16 port)
{
    u32 value;
    __asm__ volatile ("inl %1,%0" : "=a"(value) : "d"(port) : "memory");
    return value;
}
static void print(const char *s)
{
    while (*s) __asm__ volatile ("outb %0,$0xe9" :: "a"(*s++));
}
static void field(const char *name, u32 value)
{
    print(name);
    print("=0x");
    for (int i = 28; i >= 0; i -= 4) {
        const char c = "0123456789abcdef"[(value >> i) & 15];
        __asm__ volatile ("outb %0,$0xe9" :: "a"(c));
    }
    print("\n");
}
__attribute__((noreturn)) static void done(const char *error)
{
    print(error ? error : "PASS");
    print("\n");
    out32(0xf4, error ? 1 : 0);
    for (;;) __asm__ volatile ("hlt");
}

static u32 pci, cfg, common, notify, device, multiplier, notify_addr;
static u32 read_cfg(u32 reg)
{
    out32(0xcf8, pci | (reg & ~3u));
    return in32(0xcfc) >> ((reg & 3) * 8);
}
static void write_cfg(u32 reg, u32 value)
{
    out32(0xcf8, pci | reg);
    out32(0xcfc, value);
}
/* The PCI_CFG capability allows 32-bit firmware to access the modern BAR
 * even if SeaBIOS placed it above 4 GiB. */
static void select_reg(u32 offset, u32 width)
{
    write_cfg(cfg + 8, offset);
    write_cfg(cfg + 12, width);
}
static u32 get(u32 offset, u32 width)
{
    select_reg(offset, width);
    return read_cfg(cfg + 16) & (0xffffffffu >> (32 - 8*width));
}
static void put(u32 offset, u32 width, u32 value)
{
    select_reg(offset, width);
    write_cfg(cfg + 16, value);
}

struct descriptor { u64 addr; u32 len; u16 flags, next; };
static struct descriptor descriptors[8] __attribute__((aligned(16)));
static volatile struct { u16 flags, idx, ring[8], event; } available;
static volatile struct { u16 flags, idx; struct { u32 id, len; } ring[8]; u16 event; } used;
static u32 request[24];
static volatile u32 reply[16384];
static u32 control(const void *packet, u32 length)
{
    const u16 index = available.idx;
    descriptors[0] = (struct descriptor){(u32)packet, length, 1, 1};
    descriptors[1] = (struct descriptor){(u32)reply, sizeof(reply), 2, 0};
    available.ring[index % 8] = 0;
    __asm__ volatile ("" ::: "memory");
    available.idx = index + 1;
    __asm__ volatile ("lock; addl $0, (%%esp)" ::: "memory","cc");
    put(notify_addr, 2, 0);
    for (u32 n = 0; used.idx == index; n++) {
        if (n == 50000000) done("control queue timeout");
        __asm__ volatile ("pause");
    }
    const u32 size = used.ring[index % 8].len;
    if (used.ring[index % 8].id || size < 24 || size > sizeof(reply)) done("invalid reply");
    return size;
}
static u32 transact(u32 type, u32 a, u32 b)
{
    request[0] = type;
    request[6] = a;
    request[7] = b;
    request[4] = type == 0x200 || type == 0x201 ? 1 : 0;
    const u32 length = type == 0x200 ? 96 : type == 0x201 ? 24 : 32;
    u32 size = control(request, length);
    field("response", reply[0]);
    return size;
}
#ifdef EVQ_GUEST
static void venus_guest(u32 size);
#endif
void probe(void)
{
    print("EVQ virtio-gpu probe v1\n");
    for (u32 slot = 0; slot < 32; slot++) {
        pci = 0x80000000u | (slot << 11);
        if (read_cfg(0) == 0x10501af4) break;
    }
    if (read_cfg(0) != 0x10501af4) done("no modern virtio-gpu on bus 0");
    field("pci_id", read_cfg(0));
    field("class", read_cfg(8) >> 8);
    write_cfg(4, (read_cfg(4) & 0xffff) | 6);
    u32 cap = read_cfg(0x34) & 255, found = 0, bar = 0;
    for (int n = 0; cap && n < 48; n++) {
        u32 header = read_cfg(cap);
        if ((header & 255) == 9) {
            u32 type = header >> 24, off = read_cfg(cap + 8);
            u32 index = read_cfg(cap + 4) & 255;
            field("type_bar", (type << 8) | index);
            if (type == 1) { common = off; bar = index; found |= 1; }
            if (type == 2 && index < 6 && !(read_cfg(0x10 + index * 4) & 1)) {
                notify = off;
                multiplier = read_cfg(cap + 16);
                found |= 2;
            }
            if (type == 4) { device = off; found |= 4; }
            if (type == 5) { cfg = cap; found |= 8; }
            if (type == 8) {
                field("shm_id", (read_cfg(cap + 4) >> 8) & 255);
                field("shm_size_hi", read_cfg(cap + 20));
                field("shm_size_lo", read_cfg(cap + 12));
            }
        }
        cap = (header >> 8) & 255;
    }
    if (found != 15) done("missing PCI capabilities");
    write_cfg(cfg + 4, bar);
    put(common + 20, 1, 0);
    if (get(common + 20, 1)) done("reset failed");
    put(common + 20, 1, 1);
    put(common + 20, 1, 3);
    put(common, 4, 0);
    u32 low = get(common + 4, 4);
    field("features_lo", low);
    put(common, 4, 1);
    u32 high = get(common + 4, 4);
    field("features_hi", high);
    if (!(high & 1)) done("missing VERSION_1");
    put(common + 8, 4, 0);
    put(common + 12, 4, low & 0x19);
    put(common + 8, 4, 1);
    put(common + 12, 4, 1);
    put(common + 20, 1, 11);
    if (!(get(common + 20, 1) & 8)) done("feature negotiation rejected");
    put(common + 22, 2, 0);
    if (get(common + 24, 2) < 8) done("no control queue");
    put(common + 24, 2, 8);
    notify_addr = notify + multiplier * get(common + 30, 2);
    put(common + 32, 4, (u32)descriptors);
    put(common + 36, 4, 0);
    put(common + 40, 4, (u32)&available);
    put(common + 44, 4, 0);
    put(common + 48, 4, (u32)&used);
    put(common + 52, 4, 0);
    put(common + 28, 2, 1);
    put(common + 20, 1, 15);
    u32 count = get(device + 12, 4);
    field("capsets", count);
    if (count > 32) done("unexpected capset count");
    for (u32 i = 0; i < count; ++i) {
        if (transact(0x108, i, 0) < 40 || reply[0] != 0x1102) done("GET_CAPSET_INFO failed");
        u32 id = reply[6], version = reply[7], size = reply[8];
        field("id", id);
        field("version", version);
        field("size", size);
        if (size > sizeof(reply) - 24) done("capset too large");
        if (transact(0x109, id, version) < size + 24 || reply[0] != 0x1103) done("GET_CAPSET failed");
#ifdef EVQ_GUEST
        if (size != 160 || reply[6] != 1 || reply[8] != 1 || reply[9] < 1 || !reply[10])
            done("invalid Venus capset");
        field("venus_wire", reply[6]);
        field("venus_xml", reply[7]);
#endif
        if ((low & 0x11) == 0x11 && (id == 3 || id == 4)) {
            transact(0x200, 0, id);
            if (reply[0] != 0x1100) done("CTX_CREATE failed");
            field("context_created", id);
#ifdef EVQ_GUEST
            if (id != 4 || count != 1 || (low & 0x19) != 0x19) done("missing Venus features");
            venus_guest(size);
#endif
            transact(0x201, 0, 0);
            if (reply[0] != 0x1100) done("CTX_DESTROY failed");
        }
    }
#ifdef EVQ_BAR_FRAMES
    /* Only for the dedicated BAR experiment, never run this mode with a guest OS. */
    u32 base = read_cfg(0x20) & ~15u;
    if (!base || read_cfg(0x24) || base > 0xffe00000u) done("BAR4 outside 32-bit space");
    field("bar4", base);
    volatile u32 *control = (volatile u32 *)base;
    volatile u32 *pixels = (volatile u32 *)(base + (1u << 20));
    u32 hash = 2166136261u;
    for (u32 frame = 1; frame <= EVQ_BAR_FRAMES; ++frame) {
        u32 seed = 0xa1c5u + frame * 7919u;
        control[2] = seed;
        __atomic_store_n(&control[0], frame, __ATOMIC_RELEASE);
        for (u32 n = 0; ; ++n) {
            u32 ack = __atomic_load_n(&control[1], __ATOMIC_ACQUIRE);
            if (ack == frame) break;
            if (ack == ~0u) done("host render failed");
            if (n == 200000000) done("render timeout");
            __asm__ volatile ("pause");
        }
        for (u32 y = 0; y < 512; ++y) {
            for (u32 x = 0; x < 512; ++x) {
                u32 i = (y >= 256 ? 2 : 0) + (x >= 256);
                u32 expected = 0xff000000u | ((60*i) << 16) | (seed & 0xff00u)
                               | ((seed + 43*i) & 255u);
                u32 actual = pixels[y * 512 + x];
                if (actual != expected) {
                    field("frame", frame);
                    field("pixel", y * 512 + x);
                    field("expected", expected);
                    field("actual", actual);
                    done("pixel mismatch");
                }
                hash = (hash ^ actual) * 16777619u;
            }
        }
    }
    field("verified_frames", EVQ_BAR_FRAMES);
    field("pixel_hash", hash);
#endif
#ifdef EVQ_GUEST
    if (count != 1 || (low & 0x19) != 0x19 || reply[0] != 0x1100) done("no Venus context");
#endif
    done(0);
}
