#include <unordered_set>
#include <sstream>
#include <fstream>
#include <iostream>
#include <string>
#include <cctype>
#include <algorithm>


// Con esto detecto las comas, puntos, etc que no son isalpha ni especiales
bool is_word_char (unsigned char c) {
  return std::isalpha(c) || c >= 0x80; 
  // Letras especiales como la cedilla o la enne no estan contempladas en isalpha
  // pero su valor es mayor que 0x80 asi que las anadimos asi
}

std::string normalize_word(std::string word) {
  auto start = std::find_if(word.begin(),word.end(),is_word_char); // empezando por el principio encontramos la primera letra (no comas)
  auto end = std::find_if(word.rbegin(),word.rend(),is_word_char).base();  //rbegin().base() = end()
  // base is necessary to get the normal, not reverse iterator.
  if (start >= end) { // no word, just some symbols
    return "";
  }
  word = std::string(start,end); // En este punto hemos eliminado cualquier coma al principio o final.
  // Now make all normal letter lowercase (minusculas) para tener comparacion real. La enne o la cedilla se ignoran
  std::transform(word.begin(),word.end(),word.begin(),[](unsigned char c) {
    return c < 0x80 ? std::tolower(c) : c; // solo hacer minusculas las letras comunes
  });
  return word;
}

int main() {

  std::string path_to_arte_prudencia = "/home/alejandro/workspace/3-structures-to-know/tmp/arte_prudencia.txt";
  std::ifstream arte_prudencia(path_to_arte_prudencia);
  std::unordered_set<std::string> unique_words;
  std::string word;
  int64_t total_number_words = 0;
  int64_t unique_number_words = 0;

  const std::unordered_set<std::string> stop_words {
    // articulos
    "el","la","los","las","un","una","unos","unas","lo",
    // preposiciones
    "a","ante","bajo","con","contra","de","desde","en",
    "entre","hacia","hasta","para","por","segun","sin","sobre","tras",
    // conjunciones
    "y","e","o","u","ni","pero","sino","aunque","que","si",
    "como","cuando","donde","porque","pues","mas","ya",
    // pronombres
    "yo","tu","el","ella","nos","me","te","se","le","les",
    "quien","cual","cuya",
  };

  while (arte_prudencia >> word) {
    std::string word_normalised = normalize_word(word);
    if (!word_normalised.empty() && stop_words.find(word_normalised) == stop_words.end()) {
      total_number_words++;
      unique_words.insert(word_normalised); // Un set solo acepta un elemento si dicho elemento no esta ya en el.
    }
  }
  unique_number_words = static_cast<int64_t>(unique_words.size());

  std::cout << "Numero total de palabras: " << total_number_words << "  \n\n";
  std::cout << "Numero de palabras unicas: " << unique_number_words << "  \n\n";
  std::cout  << "Proporcion de palabras unicas: " << static_cast<int64_t>(100 * unique_number_words / total_number_words) << "%  \n\n";

}

