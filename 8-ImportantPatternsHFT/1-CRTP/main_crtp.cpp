#include <print>

// C++23 Compile-time Static Interface
struct MarketParserBase {
    template <typename Self>
    void parse_packet(this Self&& self, int raw_bytes) {
        // C++23 Deducing 'self' eliminates static_cast entirely!
        self.impl_parse(raw_bytes); 
    }
};

// Specialized NASDAQ feed handler
struct NasdaqParser : public MarketParserBase {
    void impl_parse(int bytes) {
        std::println("Parsing NASDAQ packet optimized with {} bytes", bytes);
    }
};

int main() {
    NasdaqParser parser;
    parser.parse_packet(64); // Resolves statically at compile time
}

