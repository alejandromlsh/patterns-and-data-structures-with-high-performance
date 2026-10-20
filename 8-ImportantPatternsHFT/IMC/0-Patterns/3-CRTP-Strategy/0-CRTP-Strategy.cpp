#include <concepts>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <span>

// CRTP base:
// Derived passes itself as the template parameter:
//
// class ItchParser : public NetworkParser<ItchParser> { ... };
template <typename Derived>
class NetworkParser {
public:
    void process_packet(std::span<const std::byte> packet) {
        // Dispatches directly to the concrete parser at compile time.
        // No virtual function and no vtable lookup.
        derived().process_packet_impl(packet);
    }

private:
    Derived& derived() {
        return static_cast<Derived&>(*this);
    }
};

// A concrete strategy for NASDAQ ITCH-style binary messages.
class ItchParser : public NetworkParser<ItchParser> {
public:
    void process_packet_impl(std::span<const std::byte> packet) {
        if (packet.empty()) {
            return;
        }

        const auto message_type =
            static_cast<char>(std::to_integer<unsigned char>(packet.front()));

        std::cout << "ITCH parser: received message type '"
                  << message_type
                  << "', size=" << packet.size() << '\n';
    }
};

// A concrete strategy for FIX messages.
class FixParser : public NetworkParser<FixParser> {
public:
    void process_packet_impl(std::span<const std::byte> packet) {
        if (packet.empty()) {
            return;
        }

        std::cout << "FIX parser: received "
                  << packet.size()
                  << " bytes\n";
    }
};

// Optional C++20/23 compile-time contract.
// It makes the required strategy operation explicit and gives better errors.
template <typename Parser>
concept NetworkParserStrategy =
    requires(Parser parser, std::span<const std::byte> packet) {
        { parser.process_packet(packet) } -> std::same_as<void>;
    };

// The engine is parameterized by its parser strategy.
// Its concrete parser type is fixed at compile time.
template <NetworkParserStrategy Parser>
class ConnectivityEngine {
public:
    explicit ConnectivityEngine(Parser parser = {})
        : parser_(std::move(parser)) {}

    void run(std::span<const std::span<const std::byte>> packets) {
        for (const auto packet : packets) {
            parser_.process_packet(packet);
        }
    }

private:
    Parser parser_;
};

int main() {
    constexpr std::byte itch_message[] = {
        std::byte{'A'}, std::byte{0x01}, std::byte{0x02}
    };

    constexpr std::byte fix_message[] = {
        std::byte{'8'}, std::byte{'='}, std::byte{'F'},
        std::byte{'I'}, std::byte{'X'}
    };

    const std::span<const std::byte> packets[] = {
        itch_message,
        itch_message
    };

    ConnectivityEngine<ItchParser> itch_engine;
    itch_engine.run(packets);

    const std::span<const std::byte> fix_packets[] = {
        fix_message,
        fix_message
    };

    ConnectivityEngine<FixParser> fix_engine;
    fix_engine.run(fix_packets);
}