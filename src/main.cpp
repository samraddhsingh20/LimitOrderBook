#include "spsc_queue.hpp"
#include "order_book.hpp"
#include <iostream>
#include <thread>
#include <chrono>
#include <cstring>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>

LockFreeSPSCQueue<OrderCommand, 1024 * 1024> order_queue;

// 1. The Real UDP Gateway
void network_thread_udp_gateway() {
    int sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd < 0) {
        std::cerr << "Failed to create UDP socket.\n";
        return;
    }

    // Set non-blocking socket to prevent OS context switching during reads
    int flags = fcntl(sockfd, F_GETFL, 0);
    fcntl(sockfd, F_SETFL, flags | O_NONBLOCK);

    sockaddr_in servaddr{};
    servaddr.sin_family = AF_INET;
    servaddr.sin_addr.s_addr = INADDR_ANY;
    servaddr.sin_port = htons(8080);

    if (bind(sockfd, (const sockaddr*)&servaddr, sizeof(servaddr)) < 0) {
        std::cerr << "Failed to bind UDP socket to port 8080.\n";
        close(sockfd);
        return;
    }

    std::cout << "UDP Gateway listening on port 8080...\n";

    OrderCommand incoming_cmd;
    sockaddr_in cliaddr;
    socklen_t len = sizeof(cliaddr);

    // Continuous spin-poll loop for lowest possible latency
    while (true) {
        ssize_t n = recvfrom(sockfd, &incoming_cmd, sizeof(OrderCommand), 0, 
                             (sockaddr*)&cliaddr, &len);
        
        if (n == sizeof(OrderCommand)) {
            while (!order_queue.push(incoming_cmd)) {
                // Spin-wait if the SPSC ring buffer is momentarily saturated
            }
        }
    }
}

// 2. The Matching Engine Consumer
void matching_engine_consumer() {
    OrderBook book(2'000'000);
    OrderCommand cmd;
    
    std::cout << "Matching Engine consumer thread active...\n";

    // Spin-poll the SPSC queue
    while (true) {
        if (order_queue.pop(cmd)) {
            book.process_order(cmd);
        }
    }
}

int main() {
    std::cout << "Starting Quant Order Book Infrastructure...\n";
    
    // Launch the UDP Gateway on Thread 1
    std::thread gateway(network_thread_udp_gateway);
    
    // Launch the Matching Engine on Thread 2
    std::thread engine(matching_engine_consumer);

    gateway.join();
    engine.join();

    return 0;
}