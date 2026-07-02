#include <print>
#include <utility>
#include <string>

// A mock structure representing market price data
struct Data {
    double price;
    int volume;
};

struct OrderBook {
    Data market_data;

    // C++23: One single function handles both read and write access automatically!
    template <typename Self>
    auto&& get_data(this Self&& self) {
        // std::forward ensures that if 'self' is const, the returned reference is also const
        return std::forward<Self>(self).market_data;
    }
};

int main() {
    // 1. Create a normal, writable OrderBook
    OrderBook normal_book{ Data{150.25, 500} };
    
    // Read and modify the data using our single function
    normal_book.get_data().price = 151.00; 
    std::println("Normal Book Price updated to: {}", normal_book.get_data().price);


    // 2. Create a read-only (const) OrderBook
    const OrderBook readonly_book{ Data{2700.50, 10} };
    
    // We can read from it perfectly fine!
    std::println("Read-Only Book Price: {}", readonly_book.get_data().price);

    // UNCOMMENTING THE LINE BELOW WILL FAIL TO COMPILE:
    // readonly_book.get_data().price = 2800.00; 
    // (GCC 14 will stop you because 'self' was correctly deduced as const!)
}

