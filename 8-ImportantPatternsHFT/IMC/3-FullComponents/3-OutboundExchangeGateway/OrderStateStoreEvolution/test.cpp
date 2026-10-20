// ORDER STATE STORE
//

// Esta clase mantiene la informacion que cree correcta sobre nuestras ordenes.
// Cuando mandamos una orden el Exchange contesta.
// Puede ser un ackowledgement, un rejection, un fill, un cancer confirmation

// La pregunta a la que contesta es: es legal mandar este comando?

// Por ejemplo: Cancelar una orden que nunca has manado. El exchange la rechaza 
// y con suficientes rejections la session se desconecta

// Cancelar a filled order. Gastas rate budget. O mandar dos cancel consecutivos.

// No es un firm wide OMS (order managemen system), solo conoce esta session. No es fuente
// para PnL/accounting. No es un risk system, dice esto es protocol-legal, no si es una buena idea.


// Esta primera vrsion es lo mas sencilla posible. Un hash map de CLient OrderId to a single status enum,
// mas un cansend()

// Por que usar clientOrderID y no exchange ID. Es nuestro ID, que asignamos al crear la orden. The exchange ID 
// no existe hasta que el exchange lo reconoe.

// Limitacion. Un solo enum no puede expresar simultaneamente: Esta orden esta alive y tengo un cancel que aun no se ha contestado.


#include <cstdint>
#include <iostream>
#include <string>
#include <unordered_map>


using ClientOrderId = std::uint64_t;
using ExchangeOrderId = std::uint64_t;

enum class CommandKind : std::uint8_t {NewOrder, Cancel, Replace};

// NAive enum design
enum class OrderStatus : std::uint8_t {
  Pending, // created locally, exchange has not confirmed yet
  Live, // echange confirme it is resting/working
  Filled, // fully executed
  Cancelled, // cancel confirmed
  Rejected // exchange refused it
};

[[nodiscard]] constexpr bool isTerminal(OrderStatus status) noexcept {
  // terminal state is one the orther can never leave..
  // almost every legality question reduces to: is this order still alive?
  return status == OrderStatus::Filled || status == OrderStatus::Cancelled || status == OrderStatus::Rejected;
}

[[nodiscard]] const char * toString(OrderStatus status) noexcept {
  switch (status)
  {
  case OrderStatus::Pending:
    return "pending";
  case OrderStatus::Live:
    return "Live";
  case OrderStatus::Filled:
    return "Filled";
  case OrderStatus::Cancelled:
    return "Cancelled";
  case OrderStatus::Rejected:
    return "Rejected";  
  }
  return "?";
}

// A command is: what do I want to do, to which order
struct OrderCommand {
  CommandKind kind{CommandKind::NewOrder};
  ClientOrderId client_order_id{0};
};

