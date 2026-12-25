#include "lob/server.hpp"

#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>

namespace {

int usage() {
    std::cerr << "usage: lob_server [--port N] [--bind ADDRESS] [--max-orders N]\n"
                 "                  [--gateway-cpu N] [--engine-cpu N]\n";
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    lob::ServerConfig config;
    config.port = 9000;
    try {
        for (int i = 1; i < argc; i += 2) {
            const std::string flag = argv[i];
            if (i + 1 == argc) return usage();
            const std::string value = argv[i + 1];
            if (flag == "--port") config.port = static_cast<std::uint16_t>(std::stoul(value));
            else if (flag == "--bind") config.bind_address = value;
            else if (flag == "--max-orders") config.max_orders = static_cast<std::uint32_t>(std::stoul(value));
            else if (flag == "--gateway-cpu") config.gateway_cpus = {std::stoi(value)};
            else if (flag == "--engine-cpu") config.engine_cpu = std::stoi(value);
            else return usage();
        }

        // Block the signals before any thread starts, so that only sigwait() receives them.
        sigset_t signals;
        sigemptyset(&signals);
        sigaddset(&signals, SIGINT);
        sigaddset(&signals, SIGTERM);
        pthread_sigmask(SIG_BLOCK, &signals, nullptr);

        lob::Server server(config);
        server.start();
        std::cout << "listening on " << config.bind_address << " port " << server.port()
                  << " (TCP and UDP). Ctrl-C to stop.\n";

        int received = 0;
        sigwait(&signals, &received);
        server.stop();
        const lob::ServerStats& s = server.stats();
        std::cout << "commands " << s.commands << ", malformed " << s.malformed << ", udp stale "
                  << s.udp_stale << ", udp gaps " << s.udp_gaps << ", slow clients dropped "
                  << s.slow_disconnects << '\n';
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
    return EXIT_SUCCESS;
}
