#include <iostream>
#include <vector>
#include <cstring>
#include <cstdint>

// ---------------------------------------------------------
// TCP STREAM PARSING IMPLEMENTATION
// ---------------------------------------------------------

/*
 * In TCP, data arrives as a continuous stream of bytes.
 * Message boundaries are NOT preserved by the network.
 * 
 * Scenario: 
 * We are receiving messages where the first 2 bytes (uint16_t) 
 * indicate the total length of the message (header + payload).
 */

class TcpParser {
private:
    // A persistent buffer to hold incomplete messages across function calls.
    // In an HFT environment, you would use a pre-allocated fixed-size ring buffer
    // instead of std::vector to avoid dynamic memory allocation overhead.
    std::vector<char> buffer_;

    // Mock function to represent handing off a complete message to the trading system
    void process_complete_message(const char* msg, size_t len) {
        std::cout << "[TCP] Processed complete message of size " << len << "\n";
    }

public:
    void on_tcp_data(const char* data, size_t size) {
        if (!data || size == 0) return;

        // 1. Append incoming data to our persistent buffer.
        // If buffer_ was empty, we are just starting a new read.
        // If buffer_ had data, we are appending to a previously incomplete message.
        buffer_.insert(buffer_.end(), data, data + size);

        size_t offset = 0;

        // 2. Loop to extract as many complete messages as possible
        while (true) {
            size_t bytes_available = buffer_.size() - offset;

            // Step A: Do we have enough bytes to read the header (2 bytes)?
            if (bytes_available < sizeof(uint16_t)) {
                break; // Not enough data to read the length. Wait for next TCP packet.
            }

            // Step B: Read the message length.
            // We use memcpy/reinterpret_cast carefully. In a real system, you must
            // account for Endianness (ntohs) if the network sends Big-Endian.
            uint16_t msg_length;
            std::memcpy(&msg_length, buffer_.data() + offset, sizeof(uint16_t));

            // Step C: Do we have the full message?
            if (bytes_available < msg_length) {
                break; // We know the length, but the full payload hasn't arrived yet.
            }

            // Step D: We have a complete message! Process it.
            process_complete_message(buffer_.data() + offset, msg_length);

            // Move our offset forward to check for a second message in the same buffer
            offset += msg_length;
        }

        // 3. Cleanup: Remove processed messages from the buffer.
        // If we processed everything, clear the buffer (fast).
        // If we have left-over bytes (partial message), shift them to the front.
        if (offset > 0) {
            if (offset == buffer_.size()) {
                buffer_.clear(); 
            } else {
                // Erase the processed bytes, shifting the partial message to index 0.
                buffer_.erase(buffer_.begin(), buffer_.begin() + offset);
            }
        }
    }
};

// ---------------------------------------------------------
// UDP PACKET ORDERING IMPLEMENTATION
// ---------------------------------------------------------

/*
 * In UDP, message boundaries ARE preserved, but delivery and ordering are NOT.
 * 
 * Scenario:
 * We receive market data updates. Each packet has a Sequence Number.
 * We must process them in strict sequential order (1, 2, 3, 4...).
 * If packet 3 arrives before 2, we must buffer 3, wait for 2, process 2, then process 3.
 */

// Force compiler to pack the struct with no padding, matching network wire format
#pragma pack(push, 1)
struct UdpPacket {
    uint32_t seq_num;     // 4 bytes
    char payload[60];     // 60 bytes
};
#pragma pack(pop)

class UdpOrderer {
private:
    uint32_t expected_seq_ = 1;

    // A ring buffer to store out-of-order packets.
    // Size must be a power of 2 for fast modulo arithmetic (bitwise AND).
    static constexpr size_t BUFFER_SIZE = 256; 
    static constexpr size_t BUFFER_MASK = BUFFER_SIZE - 1;

    // Array to store the packets. We store pointers or copies. Copies are safer.
    UdpPacket out_of_order_buffer_[BUFFER_SIZE];
    
    // Bitset/boolean array to track which slots in the ring buffer actually contain data
    bool has_packet_[BUFFER_SIZE] = {false};

    void process_complete_message(const UdpPacket& packet) {
        std::cout << "[UDP] Processed packet Seq: " << packet.seq_num << "\n";
    }

public:
    void on_udp_packet(const char* data, size_t size) {
        if (!data || size < sizeof(UdpPacket)) return;

        // 1. Cast the raw bytes to our struct. 
        // Note: Strict aliasing rules technically prefer memcpy, but in HFT,
        // reinterpret_cast is heavily used with compiler flags disabling strict aliasing.
        const UdpPacket* packet = reinterpret_cast<const UdpPacket*>(data);
        
        // In real life, convert from network byte order: ntohl(packet->seq_num)
        uint32_t seq = packet->seq_num; 

        // 2. Handle stale/duplicate packets (Seq < Expected)
        if (seq < expected_seq_) {
            // Already processed this sequence, drop it.
            return;
        }

        // 3. Handle expected packet (Seq == Expected)
        if (seq == expected_seq_) {
            process_complete_message(*packet);
            expected_seq_++;

            // Check if this unblocks any future packets we already buffered
            while (true) {
                size_t index = expected_seq_ & BUFFER_MASK; // Fast modulo
                if (has_packet_[index] && out_of_order_buffer_[index].seq_num == expected_seq_) {
                    // We found the next packet in our buffer!
                    process_complete_message(out_of_order_buffer_[index]);
                    has_packet_[index] = false; // clear the slot
                    expected_seq_++;
                } else {
                    break; // Gap encountered, must wait for network again
                }
            }
        } 
        // 4. Handle future packet (Seq > Expected) - OUT OF ORDER
        else {
            // Check if the jump is too large for our buffer
            if (seq - expected_seq_ >= BUFFER_SIZE) {
                // Catastrophic gap. In HFT, this triggers a TCP re-synchronization
                // or requesting a snapshot via a separate recovery channel.
                std::cerr << "[UDP] Massive gap detected! Seq " << seq << "\n";
                return;
            }

            // Buffer the packet for later
            size_t index = seq & BUFFER_MASK;
            out_of_order_buffer_[index] = *packet;
            has_packet_[index] = true;
            
            std::cout << "[UDP] Buffered out-of-order Seq: " << seq << "\n";
        }
    }
};

int main() {
    // --- Test TCP ---
    TcpParser tcp;
    // Simulate a 10-byte message arriving in two chunks
    char msg1_part1[] = {10, 0, 'A', 'B'}; // Length 10, partial data
    char msg1_part2[] = {'C', 'D', 'E', 'F', 'G', 'H'}; 
    tcp.on_tcp_data(msg1_part1, 4); // Nothing happens, incomplete
    tcp.on_tcp_data(msg1_part2, 6); // Processes full 10-byte message

    // --- Test UDP ---
    UdpOrderer udp;
    UdpPacket p1{1, "Data1"};
    UdpPacket p2{2, "Data2"};
    UdpPacket p3{3, "Data3"};

    // Simulate arriving out of order: 1, 3, 2
    udp.on_udp_packet(reinterpret_cast<const char*>(&p1), sizeof(UdpPacket)); // Processes 1
    udp.on_udp_packet(reinterpret_cast<const char*>(&p3), sizeof(UdpPacket)); // Buffers 3
    udp.on_udp_packet(reinterpret_cast<const char*>(&p2), sizeof(UdpPacket)); // Processes 2, then unblocks 3

    return 0;
}