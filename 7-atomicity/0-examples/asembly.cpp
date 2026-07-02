


int main(int argc, char** argv) {
  int a = argc;

  a = 8;

  a++;

  a++;
  {

    a *= a;
  }
  int b = a;
  return b;
}