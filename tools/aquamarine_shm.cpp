/* Exercise a two-buffer nested Wayland output against the Stage4 desktop. */
#include <aquamarine/backend/Backend.hpp>
#include <aquamarine/output/Output.hpp>
#include <poll.h>
#include <cstdio>
#include <cstring>
using namespace Aquamarine;
using namespace Hyprutils::Memory;
using Hyprutils::Signal::CHyprSignalListener;

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    SBackendOptions options;
    options.logFunction = [](eBackendLogLevel level, std::string text) { printf("aq[%d] %s\n", level, text.c_str()); };
    SBackendImplementationOptions wl;
    wl.backendType = AQ_BACKEND_WAYLAND;
    wl.backendRequestMode = AQ_BACKEND_REQUEST_MANDATORY;
    auto backend = CBackend::create({wl}, options);
    if (!backend)
        return 1;
    CSharedPointer<IOutput> output;
    CHyprSignalListener stateListener, frameListener, presentListener;
    bool valid = true;
    int submitted = 0, presented = 0;
    auto listener = backend->events.newOutput.listen([&](const CSharedPointer<IOutput>& out) {
        output = out;
        stateListener = out->events.state.listen([&](const IOutput::SStateEvent& state) {
            printf("output %dx%d\n", int(state.size.x), int(state.size.y));
            output->state->setEnabled(true);
            output->state->setCustomMode(makeShared<SOutputMode>(SOutputMode{.pixelSize = state.size}));
            output->state->setFormat(DRM_FORMAT_XRGB8888);
            valid = output->swapchain->reconfigure({.length = 2, .size = state.size, .format = DRM_FORMAT_XRGB8888});
        });
        presentListener = out->events.present.listen([&](const IOutput::SPresentEvent& event) {
            if (event.presented) printf("presented %d\n", ++presented);
        });
        frameListener = out->events.frame.listen([&]() {
            if (!valid || submitted >= 3)
                return;
            const auto buffer = output->swapchain->next(nullptr);
            if (!buffer || !buffer->shm().success) { valid = false; return; }
            const auto [data, format, size] = buffer->beginDataPtr(0);
            if (!data || size != buffer->shm().stride * buffer->size.y || format != DRM_FORMAT_XRGB8888) { valid = false; return; }
            memset(data, 0x59 + submitted, size);
            buffer->endDataPtr();
            output->state->setBuffer(buffer);
            valid = output->commit();
            if (valid) printf("submitted %d\n", ++submitted);
        });
    });
    if (!backend->start() || !backend->primaryAllocator || backend->primaryAllocator->type() != AQ_ALLOCATOR_TYPE_SHM)
        return 2;
    const auto fds = backend->getPollFDs();
    std::vector<struct pollfd> pollfds;
    for (const auto& fd : fds)
        pollfds.push_back({fd->fd, POLLIN, 0});
    for (unsigned i = 0; i < 60 && presented < 3 && valid; ++i) {
        if (poll(pollfds.data(), pollfds.size(), 200) <= 0)
            continue;
        for (unsigned j = 0; j < fds.size(); ++j)
            if (pollfds[j].revents & POLLIN)
                fds[j]->onSignal();
    }
    if (!valid || submitted != 3 || presented != 3)
        return 3;
    puts("Aquamarine shm PASS");
}
