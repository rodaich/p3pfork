#include "p3p3ds/hle/display.hpp"
#include "p3p3ds/hle/threadman.hpp"
#include "p3p3ds/kernel_state.hpp"
#include "psprecomp/allegrex_context.hpp"
#include "psprecomp/runtime.hpp"

#include <iostream>

namespace p3p3ds::hle {

void register_display_module(psprecomp::Runtime &runtime, KernelState &kernel) {
    // sceDisplay::0x0E20F177 - sceDisplaySetMode
    runtime.register_hle("sceDisplay", 0x0E20F177u,
        [&kernel](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const int mode = static_cast<int>(ctx.gpr[4]);
            const int width = static_cast<int>(ctx.gpr[5]);
            const int height = static_cast<int>(ctx.gpr[6]);
            kernel.display().set_mode(mode, width, height);
            rt.event("display_mode", {{"mode",ctx.gpr[4]}, {"width",ctx.gpr[5]}, {"height",ctx.gpr[6]}});
            std::cout << "[DISPLAY] sceDisplaySetMode(mode=" << mode
                      << ", width=" << width << ", height=" << height << ")\n";
            ctx.set_gpr(2, 0u);
        });

    // sceDisplay::0x289D82FE - sceDisplaySetFrameBuf
    runtime.register_hle("sceDisplay", 0x289D82FEu,
        [&kernel](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t topaddr = ctx.gpr[4];
            const std::uint32_t bufferwidth = ctx.gpr[5];
            const std::uint32_t pixelformat = ctx.gpr[6];
            const std::uint32_t sync = ctx.gpr[7];

            // PSP display buffers are 480x272, with bufferwidth describing the
            // pixel stride. Validate the entire readable span before calling it
            // a real framebuffer. In particular, 0x40000000 is NOT the PSP
            // uncached VRAM alias (0x44000000) and must not be silently remapped.
            const std::uint32_t bytes_per_pixel =
                pixelformat == 0u || pixelformat == 1u || pixelformat == 2u ? 2u :
                pixelformat == 3u ? 4u : 0u;
            const std::uint64_t span64 =
                static_cast<std::uint64_t>(bufferwidth) * 272u * bytes_per_pixel;
            const bool dimensions_valid = bufferwidth >= 480u && bufferwidth <= 1024u &&
                bytes_per_pixel != 0u && span64 <= 0xFFFFFFFFull;
            const std::uint32_t span = dimensions_valid ? static_cast<std::uint32_t>(span64) : 0u;
            const bool memory_valid = dimensions_valid && topaddr != 0u &&
                rt.memory().contains(topaddr, span) &&
                rt.memory().raw_pointer(topaddr, span) != nullptr;

            kernel.display().set_framebuf(topaddr, static_cast<int>(bufferwidth),
                static_cast<int>(pixelformat), static_cast<int>(sync));

            // PSP titles may repeat SetFrameBuf every frame. Emit diagnostics
            // only when the requested configuration changes, never per frame.
            static std::uint32_t last_address = 0xFFFFFFFFu;
            static std::uint32_t last_stride = 0xFFFFFFFFu;
            static std::uint32_t last_format = 0xFFFFFFFFu;
            static std::uint32_t last_sync = 0xFFFFFFFFu;
            static bool last_memory_valid = false;
            if (topaddr != last_address || bufferwidth != last_stride ||
                pixelformat != last_format || sync != last_sync ||
                memory_valid != last_memory_valid) {
                rt.event("display_framebuffer_probe", {
                    {"address", topaddr}, {"stride", bufferwidth},
                    {"format", pixelformat}, {"sync", sync},
                    {"span_bytes", span}, {"memory_valid", memory_valid ? 1u : 0u}});
                std::cout << "[DISPLAY] PSP framebuffer request: addr=0x"
                          << std::hex << topaddr << std::dec
                          << " stride=" << bufferwidth
                          << " format=" << pixelformat
                          << " bytes=" << span
                          << " guest_memory=" << (memory_valid ? "VALID" : "NOT MAPPED")
                          << " (diagnostic only; GE->PICA200 remains the presentation path)\n";
                last_address = topaddr;
                last_stride = bufferwidth;
                last_format = pixelformat;
                last_sync = sync;
                last_memory_valid = memory_valid;
            }
            ctx.set_gpr(2, 0u);
        });

    // sceDisplay::0xEEDA2E54 - sceDisplayGetFrameBuf
    runtime.register_hle("sceDisplay", 0xEEDA2E54u,
        [&kernel](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t topaddr_ptr = ctx.gpr[4];
            const std::uint32_t bufwidth_ptr = ctx.gpr[5];
            const std::uint32_t format_ptr = ctx.gpr[6];
            if (ctx.gpr[7] > 1u) { ctx.set_gpr(2, 0x80000107u); return; }
            for (auto ptr : {topaddr_ptr, bufwidth_ptr, format_ptr}) {
                if (ptr && ((ptr & 3u) || !rt.memory().contains(ptr, 4u))) {
                    ctx.set_gpr(2, 0x80000103u); return;
                }
            }
            const auto &info = kernel.display().framebuf(ctx.gpr[7]);
            if (topaddr_ptr != 0u) rt.memory().store32(topaddr_ptr, info.topaddr);
            if (bufwidth_ptr != 0u) rt.memory().store32(bufwidth_ptr, static_cast<std::uint32_t>(info.bufferwidth));
            if (format_ptr != 0u) rt.memory().store32(format_ptr, static_cast<std::uint32_t>(info.pixelformat));
            ctx.set_gpr(2, 0u);
        });

    // sceDisplay::0x7ED59BC4 - sceDisplaySetHoldMode
    runtime.register_hle("sceDisplay", 0x7ED59BC4u,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            // DIRTY_FIRST_FRAME: hold mode stub
            ctx.set_gpr(2, 0u);
        });

    // VBlank waits block on ThreadManager's virtual clock (59.94 Hz period,
    // matching sceDisplayGetFramePerSec). WaitVblankStart waits for the next
    // vblank boundary; Multi waits for `count` boundaries.
    const struct { std::uint32_t nid; bool callbacks; } vblank_waits[] = {
        {0x984C27E7u, false}, // sceDisplayWaitVblankStart
        {0x46F186C3u, true},  // sceDisplayWaitVblankStartCB
        {0x36CDFADEu, false}, // sceDisplayWaitVblank
        {0x8EB9EC49u, true},  // sceDisplayWaitVblankCB
    };
    for (const auto wait : vblank_waits) {
        runtime.register_hle("sceDisplay", wait.nid,
            [&kernel, callbacks = wait.callbacks](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
                auto &tm = kernel.threads();
                kernel.display().advance_vblank();
                tm.block_current(rt, ctx, WaitInfo{WaitType::Vblank, 0, tm.next_vblank_time(), 0u, callbacks});
            });
    }
    // sceDisplayWaitVblankStartMultiCB(int vblanks)
    runtime.register_hle("sceDisplay", 0x77ED8B3Au,
        [&kernel](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const auto count=static_cast<std::int32_t>(ctx.gpr[4]);
            if (count<=0) { ctx.set_gpr(2,0x800001FEu); return; }
            auto &tm = kernel.threads();
            for (std::int32_t i=0;i<count;++i) kernel.display().advance_vblank();
            const auto deadline = (tm.vblank_count() + static_cast<std::uint64_t>(count)) * ThreadManager::kVblankPeriodUs;
            tm.block_current(rt, ctx, WaitInfo{WaitType::Vblank, 0, deadline, 0u, true});
        });
    runtime.register_hle("sceDisplay", 0x9C6EAAD7u, // sceDisplayGetVcount
        [&kernel](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            ctx.set_gpr(2, static_cast<std::uint32_t>(kernel.threads().vblank_count()));
        });
    runtime.register_hle("sceDisplay", 0xDBA6C4C4u,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            ctx.fpr[0] = 59.94005995f; // PSP float return ABI, not $v0.
        });
}
} // namespace p3p3ds::hle
