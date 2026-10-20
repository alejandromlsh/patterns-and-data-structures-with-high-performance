#include <cstdint>
#include <string>
#include <iostream>

// allback en tiempo de compilación.
template<typename Handler>
constexpr void parse_fix_message(const char * ptr, std::size_t len, Handler&& handler) noexcept {
  const char * const end = ptr + len;

  while (ptr < end) {
    // parse tag
    uint32_t tag = 0;
    while (ptr < end && *ptr != '=') {
      tag = tag * 10 + (*ptr - '0');
      ++ptr;
    }

    if (ptr == end) break;

    ++ptr; // move past the =

    // extract value
    const char * start = ptr;
    while (ptr < end && *ptr != '\x01') {  // en documentacion utilizaremos '|' pero en la practica se usa este '\x01'. SOH, start of header
      ++ptr;
    }
    std::size_t value_len = static_cast<std::size_t>(end - start);
      handler(tag,std::string_view(start,value_len));
    ;

    if (ptr < end) [[likely]] {
      ++ptr;
    }


  }
}


int main() {
    // Simulando un buffer de red recibido por el socket. '' es SOH (\x01).
    const char* payload_red = "8=FIX.4.2\x01""9=65\x01""35=D\x01""55=AAPL\x01""44=150.25\x01""38=100\x01";
    size_t len = 58; // Longitud en bytes

    std::cout << "--- Handler 1: Extractor de Precio/Ticker ---\n";
    std::string_view target_ticker;
    std::string_view target_price;
    
    parse_fix_message(payload_red, len, [&](uint32_t tag, std::string_view valor) {
        if (tag == 55) target_ticker = valor;
        if (tag == 44) target_price = valor;
    });
    std::cout << "Ticker parseado: " << target_ticker << " | Precio parseado: " << target_price << "\n\n";

    std::cout << "--- Handler 2: Verificador Rápido de Tipo de Mensaje ---\n";
    bool es_orden_nueva = false;
    parse_fix_message(payload_red, len, [&](uint32_t tag, std::string_view valor) {
        // Tag 35 es MsgType. "D" significa New Order Single.
        if (tag == 35 && valor == "D") {
            es_orden_nueva = true;
        }
    });
    std::cout << "¿Es una orden nueva?: " << (es_orden_nueva ? "Sí" : "No") << "\n";

    return 0;
}