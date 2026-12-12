// A member function reading a member, for implicit "this->" lookup in edb (spec §10, E19).
// Built with Arduino's avr-gcc 7.3.0: avr-g++ -mmcu=atmega328p -g -Og -o member.elf member.cpp
volatile unsigned char sink;
class Counter {
public:
    unsigned int count = 41;
    void __attribute__((noinline)) tick() {
        count++;
        sink = (unsigned char)count;
    }
};
Counter counter;
int main(void) {
    for (;;) counter.tick();
}
