// xboxkrnl Vd* (video driver) exports.
#include "kernel.h"
#include "../gpu/gpu.h"

using namespace kernel;

namespace {
// X_VIDEO_MODE (0x30 bytes)
void write_video_mode(uint32_t p) {
    mem::w32(p + 0x00, 1280);
    mem::w32(p + 0x04, 720);
    mem::w32(p + 0x08, 0);  // interlaced
    mem::w32(p + 0x0C, 1);  // widescreen
    mem::w32(p + 0x10, 1);  // high definition
    const float hz = 60.0f;
    uint32_t hzb;
    memcpy(&hzb, &hz, 4);
    mem::w32(p + 0x14, hzb);
    mem::w32(p + 0x18, 1);  // video standard NTSC
    mem::w32(p + 0x1C, 0x4A);
    mem::w32(p + 0x20, 0x01);
    mem::w32(p + 0x24, 0);
    mem::w32(p + 0x28, 0);
    mem::w32(p + 0x2C, 0);
}
uint32_t g_system_command_buffer = 0;
}  // namespace

KFUNC(VdQueryVideoMode) { write_video_mode(arg(ctx, 0)); }
KFUNC(XGetVideoMode) { write_video_mode(arg(ctx, 0)); }
KFUNC(VdQueryVideoFlags) { ret(ctx, 0x7); }  // widescreen | HD | 1080-capable
KFUNC(VdGetCurrentDisplayInformation) {
    // X_DISPLAY_INFO (0x58): front buffer width/height, ... display size, refresh
    const uint32_t p = arg(ctx, 0);
    memset(mem::host(p), 0, 0x58);
    mem::w16(p + 0x00, 1280);
    mem::w16(p + 0x02, 720);
    mem::w16(p + 0x10, 1280);
    mem::w16(p + 0x12, 720);
    mem::w16(p + 0x14, 320);
    mem::w16(p + 0x16, 180);
    mem::w16(p + 0x40, 1280);
    mem::w16(p + 0x42, 720);
    mem::w16(p + 0x44, 1280);
    mem::w16(p + 0x46, 720);
    mem::w32(p + 0x48, 60);
    mem::w16(p + 0x56, 1);
}
KFUNC(VdGetCurrentDisplayGamma) {
    mem::w32(arg(ctx, 0), 2);
    const float g = 2.22222233f;
    uint32_t gb;
    memcpy(&gb, &g, 4);
    mem::w32(arg(ctx, 1), gb);
}
KFUNC(VdSetDisplayMode) { ret(ctx, 0); }
KFUNC(VdPersistDisplay) {
    if (arg(ctx, 1)) mem::w32(arg(ctx, 1), 0);
    ret(ctx, 1);
}
KFUNC(VdInitializeEngines) { ret(ctx, 1); }
KFUNC(VdShutdownEngines) {}
KFUNC(VdIsHSIOTrainingSucceeded) { ret(ctx, 1); }
KFUNC(VdRetrainEDRAM) { ret(ctx, 0); }
KFUNC(VdRetrainEDRAMWorker) { ret(ctx, 0); }
KFUNC(VdEnableDisableClockGating) {}
KFUNC(VdCallGraphicsNotificationRoutines) { ret(ctx, 0); }
KFUNC(VdInitializeScalerCommandBuffer) {
    // (..., dest_ptr at arg 7): fill with type-2 NOP dwords
    ret(ctx, 0);
}
KFUNC(VdGetSystemCommandBuffer) {
    if (!g_system_command_buffer) g_system_command_buffer = mem::physical_alloc(0x94, 0x1000, 0x1000);
    memset(mem::host(g_system_command_buffer), 0, 0x94);
    mem::w32(arg(ctx, 0), g_system_command_buffer);
    mem::w32(arg(ctx, 1), 0xBEEF0000);
}
KFUNC(VdSetSystemCommandBufferGpuIdentifierAddress) {}
KFUNC(VdInitializeRingBuffer) { gpu::init_ring_buffer(arg(ctx, 0), arg(ctx, 1)); }
KFUNC(VdEnableRingBufferRPtrWriteBack) { gpu::enable_rptr_writeback(arg(ctx, 0), arg(ctx, 1)); }
KFUNC(VdSetGraphicsInterruptCallback) { gpu::set_interrupt_callback(arg(ctx, 0), arg(ctx, 1)); }

KFUNC(VdSwap) {
    // (buffer_ptr, fetch_ptr, unk2, unk3, frontbuffer_ptr, color_format_ptr, color_space_ptr, width_ptr? ...)
    // buffer_ptr points at 64 dwords the title reserved in the ring for the swap packet: fill with a NOP packet
    // The packet carries a marker, the front buffer address and its texture fetch constant so the renderer
    // presents the front buffer in command stream order (after the resolves that produced it).
    const uint32_t buf = arg(ctx, 0);
    const uint32_t fetch = arg(ctx, 1);
    const uint32_t front = arg(ctx, 4) ? mem::r32(arg(ctx, 4)) : 0;
    mem::w32(buf, (3u << 30) | ((63u - 1) << 16) | (0x10u << 8));  // NOP with 63 payload dwords
    for (uint32_t i = 1; i < 64; i++) mem::w32(buf + i * 4, 0);
    mem::w32(buf + 4, gpu::kSwapMarker);
    mem::w32(buf + 8, front);
    for (uint32_t i = 0; i < 6; i++) mem::w32(buf + 12 + i * 4, fetch ? mem::r32(fetch + i * 4) : 0);
    // texture fetch constant of the front buffer: dword 1 holds base address, dword 2 the size
    const uint32_t size_word = fetch ? mem::r32(fetch + 8) : 0;
    const uint32_t width = (size_word & 0x1FFF) + 1, height = ((size_word >> 13) & 0x1FFF) + 1;
    gpu::on_swap(front, width, height);
    ret(ctx, 0);
}
