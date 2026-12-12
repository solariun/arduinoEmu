// An INT0 handler with locals (a stack frame), for the AVR ISR unwind (spec §10.9 E11, §10.11).
// Built with Arduino's avr-gcc 7.3.0: avr-gcc -mmcu=atmega328p -g -Og (and -O0) -o isr_Og.elf isr.c
#include <avr/io.h>
#include <avr/interrupt.h>
volatile unsigned char hits;
volatile unsigned char sink;
void __attribute__((noinline)) leaf(volatile unsigned char *b) { b[0]++; hits++; }
ISR(INT0_vect) {
    volatile unsigned char buf[10];
    for (unsigned char i = 0; i < 10; i++) buf[i] = i;
    leaf(buf);
    sink = buf[3];
}
int main(void) {
    EICRA = 0; EIMSK = 1; sei();
    for (;;) sink++;
}
