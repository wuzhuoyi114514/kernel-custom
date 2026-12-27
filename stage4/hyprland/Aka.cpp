// Direct Stage4 console output. There is no parent Wayland display.
#include "AkaInput.hpp"
#include <aquamarine/output/Output.hpp>
#include <hyprutils/os/FileDescriptor.hpp>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/timerfd.h>
#include <unistd.h>

using namespace Hyprutils::Memory;
using namespace Hyprutils::Math;
using Hyprutils::OS::CFileDescriptor;

namespace Aquamarine {
    class CAkaOutput final : public IOutput {
      public:
        CAkaOutput(CSharedPointer<IBackendImplementation> impl, int fd, aka_wm_mode mode) : backend(impl), tty(fd) {
            name = "GOP-1";
            description = "AkaOS GOP framebuffer";
            make = "AkaOS";
            model = "GOP";
            modes.emplace_back(makeShared<SOutputMode>(Vector2D{double(mode.width), double(mode.height)}, 60000U, true));
            swapchain = CSwapchain::create(impl->preferredAllocator(), impl);
        }

        CSharedPointer<IBackendImplementation> getBackend() override { return backend.lock(); }
        std::vector<SDRMFormat> getRenderFormats() override { return backend->getRenderFormats(); }
        bool pendingPageFlip() override { return false; }
        bool pendingIdleFrame() override { return scheduled; }
        void scheduleFrame(scheduleFrameReason) override { needsFrame = scheduled = true; }

        void tick() {
            if (!scheduled)
                return;
            scheduled = false;
            events.frame.emit();
        }

        bool test() override {
            const auto& s = state->state();
            const auto mode = s.customMode ? s.customMode : s.mode.lock();
            return (!mode || mode->pixelSize == modes.front()->pixelSize) &&
                   (s.drmFormat == DRM_FORMAT_INVALID || s.drmFormat == DRM_FORMAT_XRGB8888);
        }

        bool commit() override {
            const auto snapshot = state->snapshot();
            const auto& s = snapshot.state();
            if (snapshot.error() || !test())
                return false;
            const bool present = s.enabled && (s.committed & COutputState::AQ_OUTPUT_STATE_BUFFER) && s.buffer;
            if (present) {
                const auto size = modes.front()->pixelSize;
                const auto attrs = s.buffer->shm();
                if (!attrs.success || attrs.size != size || attrs.stride != size.x * 4)
                    return false;
                auto [pixels, format, length] = s.buffer->beginDataPtr(0);
                const bool ok = pixels && format == DRM_FORMAT_XRGB8888 && length >= attrs.stride * size.y &&
                                ioctl(tty, AKA_WM_PRESENT, pixels) == 0;
                s.buffer->endDataPtr();
                if (!ok)
                    return false;
            }
            enabled = s.enabled;
            needsFrame = false;
            events.commit.emit();
            state->consume(snapshot);
            if (present)
                events.present.emit(SPresentEvent{.presented = true});
            return true;
        }

      private:
        CWeakPointer<IBackendImplementation> backend;
        int tty;
        bool scheduled = true;
    };

    class CAkaBackend final : public IBackendImplementation {
      public:
        explicit CAkaBackend(CSharedPointer<CBackend> parent) : backend(parent) {}
        CWeakPointer<CAkaBackend> self;
        eBackendType type() override { return AQ_BACKEND_AKA; }
        int drmFD() override { return -1; }
        int drmRenderNodeFD() override { return -1; }
        uint32_t capabilities() override { return AQ_BACKEND_CAPABILITY_POINTER; }
        bool createOutput(const std::string&) override { return false; }
        CWeakPointer<IBackendImplementation> getPrimary() override { return {}; }
        CSharedPointer<IAllocator> preferredAllocator() override { return backend->primaryAllocator; }
        std::vector<CSharedPointer<IAllocator>> getAllocators() override { return {preferredAllocator()}; }
        std::vector<SDRMFormat> getCursorFormats() override { return {}; }
        std::vector<SDRMFormat> getRenderFormats() override {
            return {{.drmFormat = DRM_FORMAT_XRGB8888, .modifiers = {DRM_FORMAT_MOD_LINEAR}}};
        }

        bool start() override {
            tty = CFileDescriptor{open("/dev/tty", O_RDWR | O_CLOEXEC | O_NONBLOCK)};
            if (!tty.isValid() || ioctl(tty.get(), AKA_WM_ACQUIRE, &mode) < 0) {
                backend->log(AQ_LOG_ERROR, std::format("Cannot acquire AkaOS console: errno {}", errno));
                return false;
            }
            if (!mode.width || !mode.height || mode.width > 2048 || mode.height > 2048) {
                backend->log(AQ_LOG_ERROR, std::format("Unsupported GOP mode {}x{}", mode.width, mode.height));
                return false;
            }
            // GOP has no vblank fd. Pace both input polling and pending frames.
            timer = CFileDescriptor{timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK)};
            const itimerspec ticks = {{0, 16666667}, {0, 16666667}};
            return timer.isValid() && timerfd_settime(timer.get(), 0, &ticks, nullptr) == 0;
        }

        void onReady() override {
            output = makeShared<CAkaOutput>(self.lock(), tty.get(), mode);
            backend->events.newOutput.emit(output);
        }

        std::vector<CSharedPointer<SPollFD>> pollFDs() override {
            return {makeShared<SPollFD>(timer.get(), [this] { dispatchEvents(); })};
        }

        bool dispatchEvents() override {
            uint64_t ticks;
            if (read(timer.get(), &ticks, sizeof(ticks)) < 0)
                return errno == EAGAIN || errno == EINTR;
            if (!announced) {
                announced = true;
                input.announce(*backend.lock());
            }
            for (int i = 0; i < 64; ++i) {
                aka_input_frame frame{};
                if (ioctl(tty.get(), AKA_WM_INPUT, &frame) < 0) {
                    if (errno == EAGAIN || errno == EINTR) break;
                    return false;
                }
                input.frame(frame);
            }
            output->tick();
            return true;
        }

      private:
        CWeakPointer<CBackend> backend;
        CFileDescriptor tty, timer;
        aka_wm_mode mode{};
        CSharedPointer<CAkaOutput> output;
        CAkaInput input;
        bool announced = false;
    };

    CSharedPointer<IBackendImplementation> createAkaBackend(CSharedPointer<CBackend> backend) {
        auto impl = makeShared<CAkaBackend>(backend);
        impl->self = impl;
        return impl;
    }
}
