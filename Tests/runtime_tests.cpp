#include <hs/render_data/render_snapshot_storage.hpp>
#include <hs/core/shipped_content_owner.hpp>
#include <hs/runtime/audio_engine.hpp>
#include <hs/core/cooked_format.hpp>
#include <hs/render_data/vfx_payload_ids.hpp>
#include <hs/core/sha256.hpp>
#include <hs/renderer/renderer.hpp>
#include <hs/runtime/vfx_image_io.hpp>
#include "runtime_channels.hpp"
#include "native_input_frame.hpp"
#include "window.hpp"
#include "vfx_session_state.hpp"
#include "renderer_receipts.hpp"
#include "vfx_catalog.hpp"
#include "vfx_typed_frame_adapter.hpp"
#include "vfx_typed_mote_commands.hpp"

#include <Windows.h>

#include <array>
#include <algorithm>
#include <utility>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

void TestGraphicsSettings();

namespace
{

void Check(bool condition, std::string_view message)
{
    if (!condition) throw std::runtime_error(std::string(message));
}

std::filesystem::path TestDirectory()
{
    return std::filesystem::temp_directory_path() /
           (L"ProjectHS_runtime_" + std::to_wstring(GetCurrentProcessId()));
}

void TestMainWake()
{
    hs::runtime_detail::MainWake wake;
    Check(wake.Handle() && wake.Error() == 0, "create owner-scoped Main event");
    wake.Notify();
    Check(wake.PrepareWait([] { return false; }) && WaitForSingleObject(wake.Handle(), 0) == WAIT_TIMEOUT,
          "drained coalesced notification resets before the final work check");
    bool injected = false;
    Check(!wake.PrepareWait([&] { injected = true; wake.Notify(); return false; }) && injected &&
              WaitForSingleObject(wake.Handle(), 0) == WAIT_OBJECT_0,
          "publication between reset and recheck cannot lose its wake");
    Check(wake.PrepareWait([] { return false; }), "prepare an empty wait");
    wake.Notify();
    Check(WaitForSingleObject(wake.Handle(), 0) == WAIT_OBJECT_0,
          "successful publication immediately before wait remains signaled");
    Check(!wake.PrepareWait([] { return true; }), "queued/stop work never enters a wait");
    const auto processed = wake.Sequence();
    wake.Notify(); // Reader/callback completion after the owner's readiness/reclaim work.
    Check(!wake.PrepareWait([] { return false; }, processed),
          "a callback arriving during Main work cannot be swallowed by a later reset even without a queued item");
    auto channels = std::make_unique<hs::RuntimeChannels>(&wake);
    auto simulation = channels->ForSimulation();
    Check(wake.PrepareWait([] { return false; }), "reset before an actual producer push");
    simulation.PublishAudioTick({1, 1, hs::SessionPhase::Playing, {}});
    Check(WaitForSingleObject(wake.Handle(), 0) == WAIT_OBJECT_0 &&
              !wake.PrepareWait([&] { return channels->sim_audio_events.Size() != 0; }),
          "successful sim audio publication notifies and the actual queue recheck prevents sleeping");
    hs::NativeInputFrame input;
    input.BindMainWake(hs::runtime_detail::MainWake::NotifyOpaque, &wake);
    Check(wake.PrepareWait([] { return false; }), "reset before native shutdown cancellation");
    input.Cancel();
    Check(WaitForSingleObject(wake.Handle(), 0) == WAIT_OBJECT_0 && !input.MainWorkPending(),
          "native cancellation wakes Main without inventing a sampling token");

    MSG message{};
    (void)PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE); // Create this test thread's message queue.
    const auto thread = GetCurrentThreadId();
    Check(PostThreadMessageW(thread, WM_KEYDOWN, VK_F24, 0x321) &&
              PostThreadMessageW(thread, WM_MOUSEMOVE, 0x321, 0) &&
              PostThreadMessageW(thread, WM_APP + 61, 0x321, 0), "publish sampled and system test messages");
    bool saw_system = false;
    while (hs::runtime_detail::PeekMainMessage(message, false))
    {
        Check(message.message != WM_KEYDOWN && message.message != WM_MOUSEMOVE,
              "parked native token cannot consume queued key/mouse input");
        if (message.message == WM_APP + 61) saw_system = true;
    }
    Check(saw_system && (hs::runtime_detail::MainMessageMask(true) & QS_INPUT) == 0 &&
              hs::runtime_detail::MainMessageFlags(true) == 0,
          "system peeking and wait flags exclude retained native input instead of repeatedly waking on it");
    unsigned sampled{};
    while (hs::runtime_detail::PeekMainMessage(message, true))
        if ((message.message == WM_KEYDOWN || message.message == WM_MOUSEMOVE) && message.wParam != 0) ++sampled;
    Check(sampled == 2 && hs::runtime_detail::MainMessageFlags(false) == MWMO_INPUTAVAILABLE,
          "the next normal sample drains already queued input under the ordinary message mask");


}


void TestTypedAudioPcm(const std::filesystem::path &root)
{
    const auto path = root / "typed-audio.pcm";
    std::filesystem::create_directories(root);
    std::vector<std::byte> pcm(28800);
    {
        std::ofstream output(path, std::ios::binary);
        output.write(reinterpret_cast<const char *>(pcm.data()), static_cast<std::streamsize>(pcm.size()));
        Check(bool(output), "typed audio PCM fixture write");
    }
    auto owner = std::make_shared<hs::ShippedContentOwner>();
    Check(hs::ShippedContentOwner::Open(path, *owner).Succeeded(), "typed audio backing open");
    const std::array samples{hs::AudioSampleRow{0, 14400, 48000, 1, 24},
                             hs::AudioSampleRow{14400, 14400, 48000, 1, 24}};
    const auto digest = hs::Sha256(std::span(pcm).first(14400));
    const std::array chunks{hs::AudioPcmChunk{0, 14400, 0, 1, true, digest},
                           hs::AudioPcmChunk{14400, 14400, 1, 1, false, digest}};
    const auto preload = hs::MakeAssetId("audio.typed.preload");
    const auto transition = hs::MakeAssetId("audio.typed.transition");
    std::array cues{
        hs::AudioCueRow{preload, 0, 1, 1, 0, hs::AudioBus::Sfx, hs::AudioPriority::Other, false, true, false, false},
        hs::AudioCueRow{transition, 1, 1, 1, 0, hs::AudioBus::Bgm, hs::AudioPriority::Other, false, false, false, true}};
    std::ranges::sort(cues, {}, [](const hs::AudioCueRow &cue) { return cue.id.value; });
    hs::runtime_detail::MainWake wake;
    hs::AudioEngine engine;
    hs::SettingsData settings; settings.master_volume = 0;
    const hs::AudioImage image{cues, samples, chunks};
    engine.SetWakeCallback(hs::runtime_detail::MainWake::NotifyOpaque, &wake);
    std::shared_ptr<hs::audio_detail::PreparedAudio> prepared;
    Check(hs::PrepareAudio(image, *owner, prepared).Succeeded() &&
          engine.Initialize(settings, std::move(prepared), std::move(owner)).Succeeded(),
          "typed audio initializes with its pack owner");
    Check(engine.Status().loaded_files == 1, "typed audio preloads only declared samples");
    Check(engine.PrepareCue(preload), "verified resident PCM remains ready without another load");
    std::filesystem::remove(path); // Subsequent reads must use the held content handle.
    const auto deadline = GetTickCount64() + 1000;
    while (!engine.PrepareCue(transition) && GetTickCount64() < deadline) Sleep(1);
    Check(engine.PrepareCue(transition) && engine.Status().loaded_files == 2,
          "typed transition preparation reads headerless PCM from the retained pack");
    hs::PresentationEvent event{};
    event.kind = hs::PresentationKind::Audio; event.asset = transition; event.sequence = 1;
    engine.Play(event);
    engine.Stop(transition);
    const auto completion_deadline = GetTickCount64() + 1000;
    do
    {
        engine.UpdateListener({});
        if (engine.Status().loaded_files == 1) break;
        Sleep(1);
    } while (GetTickCount64() < completion_deadline);
    Check(engine.Status().loaded_files == 1, "stopped transition PCM releases only after native completion");
    const auto reload_deadline = GetTickCount64() + 1000;
    while (!engine.PrepareCue(transition) && GetTickCount64() < reload_deadline) Sleep(1);
    Check(engine.PrepareCue(transition) && engine.Status().loaded_files == 2,
          "evicted transition reloads and verifies through the retained content handle");
    engine.Stop(transition);
    engine.UpdateListener({});
    (void)engine.PrepareCue(transition);
    engine.Shutdown(); // Joins a queued/in-flight preparation before owner destruction.
    Check(engine.Status().loaded_files == 0, "shutdown releases typed PCM and pending preparation");
}







void TestUiPacketReceiptFollowsExactPresentedFrame()
{
    hs::runtime_detail::UiDrawPackets packets;
    hs::RenderSnapshotExchange exchange(0, 0, 0, 0);
    hs::RenderSnapshotExchange::Consumer consumer(exchange);
    auto older = std::make_shared<hs::UiFrame>();
    older->generation = 10; older->session_id = 7;
    older->session.phase = hs::SessionPhase::CardSelection;
    older->session.card_count = 1;
    older->session.cards[0] = {hs::CardKind::LearnSkill, 1, 0};
    auto draw_content = std::make_shared<hs::UiDrawContent>();
    draw_content->models.push_back({hs::UiModel::Kind::Button, {360, 300}, {360, 420}});
    older->draw_content = draw_content;
    auto newer = std::make_shared<hs::UiFrame>(*older);
    newer->generation = 11; newer->session.cards[0].subject = 2;
    auto first = exchange.TryBeginRetainedWrite();
    Check(first.has_value(), "first UI publication slot");
    std::move(*first).Publish( 10, nullptr, older);
    auto rendered = consumer.AcquireLatest();
    auto second = exchange.TryBeginRetainedWrite();
    Check(second.has_value(), "new UI can publish while old UI is rendered");
    std::move(*second).Publish( 11, nullptr, newer);
    Check(rendered.ui_frame == older && rendered.current.ui.data() == draw_content->models.data(),
          "draw span and interaction facts retain the same immutable UI owner");
    Check(packets.AcceptPresentedUiPacket(10, rendered.ui_frame, 7, {1920, 1080}),
          "older submitted UI retains its exact facts despite a newer pending publication");
    auto shown = packets.presented_ui_packet.load(std::memory_order_acquire);
    Check(shown && shown->frame == older && shown->frame->session.cards[0].subject == 1 &&
          shown->presented_extent == hs::ViewExtent{1920, 1080},
          "Present receipt retains UI without copying draw models or interaction facts");
    Check(packets.AcceptPresentedUiPacket(10, rendered.ui_frame, 7, {1920, 1080}) &&
          packets.presented_ui_packet.load(std::memory_order_acquire) == shown,
          "repeated successful Present retains the same receipt owner");
    Check(!packets.AcceptPresentedUiPacket(10, rendered.ui_frame, 8, {1920, 1080}) &&
          !packets.AcceptPresentedUiPacket(10, rendered.ui_frame, 7, {}) &&
          !packets.AcceptPresentedUiPacket(11, rendered.ui_frame, 7, {1920, 1080}) &&
          packets.presented_ui_packet.load(std::memory_order_acquire) == shown,
          "invalid session, extent or generation preserves accepted UI");
    Check(packets.AcceptPresentedUiPacket(10, rendered.ui_frame, 7, {1280, 720}) &&
          packets.presented_ui_packet.load(std::memory_order_acquire)->frame == older,
          "resize updates receipt extent while preserving the immutable UI owner");
    rendered = consumer.AcquireLatest();
    Check(packets.AcceptPresentedUiPacket(11, rendered.ui_frame, 7, {1280, 720}) &&
          !packets.AcceptPresentedUiPacket(10, older, 7, {1280, 720}) &&
          packets.presented_ui_packet.load(std::memory_order_acquire)->frame == newer,
          "new frame supersedes old receipts without accepting stale UI");
}

void TestRendererReceiptsSurviveLaterFailure()
{
    hs::runtime_detail::VfxSessionState state;
    (void)state.Synchronize(7);
    hs::runtime_detail::UiDrawPackets packets;
    auto ui = std::make_shared<hs::UiFrame>();
    ui->generation = 10;
    ui->session_id = 7;
    hs::RendererFrameResult frame;
    frame.rendered_view.output_extent = {1920, 1080};
    frame.presented_ui_packet_generation = 10;
    const auto set_native_receipt = [&](hs::Tick tick) {
        const auto identity = state.PrepareNativeBatch(tick, true)->identity;
        frame.vfx_world_session_id = identity.session;
        frame.vfx_world_tick = identity.stateful_target;
        frame.vfx_world_batch_sequence = identity.sequence;
        frame.vfx_world_step_submitted = true;
    };
    set_native_receipt(5);
    // Receipts describe accepted work even if Render later returns a failure.
    auto facts = hs::runtime_detail::AcceptRendererReceipts(frame, packets, ui, 7, state);
    Check(facts.native_batch_accepted && !facts.ui_receipt_rejected &&
          !state.native_batch_active &&
          packets.presented_ui_packet.load(std::memory_order_acquire)->frame == ui,
          "accepted UI and native receipts precede overall Render failure handling");
    const auto shown = packets.presented_ui_packet.load(std::memory_order_acquire);

    set_native_receipt(6);
    frame.presented_ui_packet_generation = 0;
    frame.vfx_world_step_submitted = false;
    facts = hs::runtime_detail::AcceptRendererReceipts(frame, packets, ui, 7, state);
    Check(!facts.native_batch_accepted && !facts.ui_receipt_rejected && state.native_batch_active &&
          packets.presented_ui_packet.load(std::memory_order_acquire) == shown,
          "unsubmitted work and absent Present leave both pending owners unchanged");
    frame.vfx_world_step_submitted = true;
    ++frame.vfx_world_batch_sequence;
    facts = hs::runtime_detail::AcceptRendererReceipts(frame, packets, ui, 7, state);
    Check(!facts.native_batch_accepted && state.native_batch_active,
          "mismatched native receipt cannot consume the frozen batch");
    --frame.vfx_world_batch_sequence;
    frame.presented_ui_packet_generation = 11;
    facts = hs::runtime_detail::AcceptRendererReceipts(frame, packets, ui, 7, state);
    Check(facts.native_batch_accepted && facts.ui_receipt_rejected && !state.native_batch_active &&
          packets.presented_ui_packet.load(std::memory_order_acquire) == shown,
          "rejected UI receipt cannot prevent acknowledgement of accepted GPU work");

    set_native_receipt(7);
    frame.presented_ui_packet_generation = 0;
    facts = hs::runtime_detail::AcceptRendererReceipts(frame, packets, ui, 7, state);
    Check(facts.native_batch_accepted && !state.native_batch_active &&
          packets.presented_ui_packet.load(std::memory_order_acquire) == shown,
          "Present failure leaves UI unchanged while accepted world mutation stays acknowledged");
}

} // namespace

int main()
{
    const auto root = TestDirectory();
    std::error_code error;
    std::filesystem::remove_all(root, error);
    try
    {
        TestMainWake();
        TestGraphicsSettings();
        TestTypedAudioPcm(root);
        TestUiPacketReceiptFollowsExactPresentedFrame();
        TestRendererReceiptsSurviveLaterFailure();
        std::filesystem::remove_all(root, error);
        std::cout << "runtime_tests passed\n";
        return 0;
    }
    catch (const std::exception &exception)
    {
        std::cerr << "runtime_tests failed: " << exception.what() << '\n';
        return 1;
    }
}
