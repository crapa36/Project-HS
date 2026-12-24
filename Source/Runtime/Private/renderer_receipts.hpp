#pragma once

#include "ui_draw_packet.hpp"
#include <hs/renderer/renderer.hpp>

namespace hs::runtime_detail
{
struct RendererReceiptFacts
{
    bool ui_receipt_rejected{};
};

[[nodiscard]] inline RendererReceiptFacts AcceptRendererReceipts(
    const RendererFrameResult &frame, UiDrawPackets &ui_packets,
    const std::shared_ptr<const UiFrame> &ui_frame, std::uint64_t session_id) noexcept
{
    const bool ui_rejected = frame.presented_ui_packet_generation != 0 &&
        !ui_packets.AcceptPresentedUiPacket(frame.presented_ui_packet_generation,
            ui_frame, session_id, frame.rendered_view.output_extent);
    return {ui_rejected};
}
}
