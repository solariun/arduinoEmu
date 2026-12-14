// arduinoEmu - the STM32F103C8 on the "Blue Pill" (spec §11): RCC, FLASH, GPIOA..C, AFIO (remaps, EXTI lines),
// EXTI, USART1..3, TIM1..4 (up / down / centre counting, PWM and compare outputs, TIM1 complementary outputs), ADC1/2
// (regular conversions), as the STM32duino core drives them. Clock-ready bits follow their enable bits at once; the
// bus clocks follow the firmware's RCC_CFGR prescalers applied to the emulated core clock (S3). Unmodelled registers
// keep what is written (S7). Events (timer matches, UART bits, ADC results) are scheduled, not polled.
// Reference: RM0008 rev 21, STM32F103x8 datasheet, STM32duino 3.1.0 (variant PILL_F103Cx).
// SPDX-License-Identifier: MIT
#include "arduinoemu/arm_machine.h"
#include "arduinoemu/boards.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace arduinoemu {

namespace {

std::string fmt(const char *f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char *f, ...) {
    char b[256];
    va_list ap;
    va_start(ap, f);
    vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}

// ---- memory map (RM0008 §3.3)
const uint32_t PERIPH_SIZE = 0x400;
const uint32_t RCC_BASE = 0x40021000;
const uint32_t GPIO_BASE = 0x40010800;          // GPIOA; B and C follow, PERIPH_SIZE apart
const uint32_t AFIO_BASE = 0x40010000, EXTI_BASE = 0x40010400;
const uint32_t USART_ADDR[3] = {0x40013800, 0x40004400, 0x40004800};
const uint32_t TIM_ADDR[4] = {0x40012C00, 0x40000000, 0x40000400, 0x40000800};
const uint32_t ADC_ADDR[2] = {0x40012400, 0x40012800};
const uint32_t F_SIZE = 0x1FFFF7E0, UID_BASE = 0x1FFFF7E8, UID_END = 0x1FFFF7F4;
const uint32_t DBGMCU_IDCODE = 0xE0042000;
const uint32_t FLASH_KB = 64;
const uint32_t IDCODE_F103_MD = 0x20036410;     // DEV_ID 0x410 (medium density), REV_ID 0x2003
const int NGPIO = 3, NUSART = 3, NTIM = 4, NADC = 2, NCH = 4, NLINES = 16;

// RCC
const uint32_t RCC_CR = 0x00, RCC_CFGR = 0x04, RCC_BDCR = 0x20, RCC_CSR = 0x24;
const uint32_t CR_HSION = 1u << 0, CR_HSIRDY = 1u << 1, CR_HSEON = 1u << 16, CR_HSERDY = 1u << 17;
const uint32_t CR_PLLON = 1u << 24, CR_PLLRDY = 1u << 25;
const uint32_t CR_RESET = 0x00000083;           // HSION, HSIRDY, HSITRIM = 16
const uint32_t LSXON = 1u << 0, LSXRDY = 1u << 1; // BDCR.LSEON/LSERDY, CSR.LSION/LSIRDY
const uint32_t CSR_RMVF = 1u << 24, CSR_POWER_ON = (1u << 26) | (1u << 27);   // PINRSTF, PORRSTF
const uint32_t CSR_FLAGS = 0xFE000000;
const int CFGR_SW_SHIFT = 0, CFGR_SWS_SHIFT = 2, CFGR_HPRE = 4, CFGR_PPRE1 = 8, CFGR_PPRE2 = 11, CFGR_ADCPRE = 14;

// GPIO register offsets
const uint32_t G_CRL = 0x00, G_CRH = 0x04, G_IDR = 0x08, G_ODR = 0x0C, G_BSRR = 0x10, G_BRR = 0x14, G_LCKR = 0x18;
const uint32_t GPIO_CR_RESET = 0x44444444;      // every pin a floating input
enum { CNF_ANALOG = 0, CNF_FLOAT = 1, CNF_PULL = 2 };          // input
enum { CNF_GP_PP = 0, CNF_GP_OD = 1, CNF_AF_PP = 2, CNF_AF_OD = 3 }; // output

// AFIO
const uint32_t A_EVCR = 0x00, A_MAPR = 0x04, A_EXTICR1 = 0x08;
const int MAPR_USART1 = 2, MAPR_USART2 = 3, MAPR_USART3 = 4, MAPR_TIM1 = 6, MAPR_TIM2 = 8, MAPR_TIM3 = 10, MAPR_TIM4 = 12;
const uint32_t MAPR_SWJ_MASK = 7u << 24;        // write-only

// EXTI
const uint32_t E_IMR = 0x00, E_EMR = 0x04, E_RTSR = 0x08, E_FTSR = 0x0C, E_SWIER = 0x10, E_PR = 0x14;
const uint32_t EXTI_LINES = 0x7FFFF;            // 19 lines on the F103 (16 GPIO + PVD, RTC alarm, USB wakeup)

// USART
const uint32_t U_SR = 0x00, U_DR = 0x04, U_BRR = 0x08, U_CR1 = 0x0C, U_CR2 = 0x10, U_CR3 = 0x14, U_GTPR = 0x18;
const uint32_t SR_ORE = 1u << 3, SR_RXNE = 1u << 5, SR_TC = 1u << 6, SR_TXE = 1u << 7;
const uint32_t CR1_RE = 1u << 2, CR1_TE = 1u << 3, CR1_RXNEIE = 1u << 5, CR1_TCIE = 1u << 6, CR1_TXEIE = 1u << 7, CR1_UE = 1u << 13;
const double MIN_BRR = 16;                      // USARTDIV below 1.0 is not a valid setting

// TIM
const uint32_t T_CR1 = 0x00, T_CR2 = 0x04, T_SMCR = 0x08, T_DIER = 0x0C, T_SR = 0x10, T_EGR = 0x14, T_CCMR1 = 0x18,
               T_CCMR2 = 0x1C, T_CCER = 0x20, T_CNT = 0x24, T_PSC = 0x28, T_ARR = 0x2C, T_RCR = 0x30, T_CCR1 = 0x34,
               T_CCR4 = 0x40, T_BDTR = 0x44;
const uint32_t TCR1_CEN = 1u << 0, TCR1_UDIS = 1u << 1, TCR1_URS = 1u << 2, TCR1_OPM = 1u << 3, TCR1_DIR = 1u << 4,
               TCR1_ARPE = 1u << 7;
const uint32_t TSR_UIF = 1u << 0, TSR_CC_MASK = 0x1E, TSR_COMIF = 1u << 5, TSR_TIF = 1u << 6, TSR_BIF = 1u << 7;
const uint32_t TSR_MASK = 0x1EFF;
const uint32_t TEGR_UG = 1u << 0;
const uint32_t BDTR_MOE = 1u << 15;
const uint32_t TIM_MAX = 0xFFFF;
enum { OC_FROZEN, OC_ACTIVE, OC_INACTIVE, OC_TOGGLE, OC_FORCE_LOW, OC_FORCE_HIGH, OC_PWM1, OC_PWM2 };

// ADC
const uint32_t AD_SR = 0x00, AD_CR1 = 0x04, AD_CR2 = 0x08, AD_SMPR1 = 0x0C, AD_SMPR2 = 0x10, AD_HTR = 0x24, AD_LTR = 0x28,
               AD_SQR1 = 0x2C, AD_SQR2 = 0x30, AD_SQR3 = 0x34, AD_DR = 0x4C;
const uint32_t ASR_EOC = 1u << 1, ASR_STRT = 1u << 4, ASR_MASK = 0x1F;
const uint32_t ACR1_EOCIE = 1u << 5, ACR1_SCAN = 1u << 8;
const uint32_t ACR2_ADON = 1u << 0, ACR2_CONT = 1u << 1, ACR2_CAL = 1u << 2, ACR2_RSTCAL = 1u << 3, ACR2_ALIGN = 1u << 11,
               ACR2_EXTTRIG = 1u << 20, ACR2_SWSTART = 1u << 22;
const uint32_t ACR2_SELF_CLEARING = ACR2_CAL | ACR2_RSTCAL | ACR2_SWSTART | (1u << 21);   // + JSWSTART
const int ACR2_EXTSEL_SHIFT = 17, EXTSEL_SWSTART = 7;
const double ADC_SAMPLE[8] = {1.5, 7.5, 13.5, 28.5, 41.5, 55.5, 71.5, 239.5};   // ADC clocks
const double ADC_CONVERT = 12.5;
const uint32_t ADC_FULL12 = 4095;
const int ADC_CH_TEMP = 16, ADC_CH_VREF = 17, ADC_PINS = 10;
const double TEMP_V25 = 1.43, VREFINT = 1.20;   // datasheet typical values

// ---- interrupts (RM0008 table 63, medium density)
enum { IRQ_EXTI0 = 6, IRQ_ADC1_2 = 18, IRQ_EXTI9_5 = 23, IRQ_TIM1_BRK = 24, IRQ_TIM1_UP = 25, IRQ_TIM1_TRG = 26,
       IRQ_TIM1_CC = 27, IRQ_TIM2 = 28, IRQ_USART1 = 37, IRQ_EXTI15_10 = 40, NIRQ = 43 };
const int PRIO_BITS = 4;

// ---- the board: Arduino pin -> (port, bit), in the order of variant_PILL_F103Cx.h (boards.cpp has the names)
const int8_t PIN_MAP[35][2] = {
    {1, 9}, {1, 8}, {1, 7}, {1, 6}, {1, 5}, {1, 4}, {1, 3}, {0, 15}, {0, 12}, {0, 11}, {0, 10}, {0, 9}, {0, 8},
    {1, 15}, {1, 14}, {1, 13}, {1, 12}, {2, 13}, {2, 14}, {2, 15},
    {0, 0}, {0, 1}, {0, 2}, {0, 3}, {0, 4}, {0, 5}, {0, 6}, {0, 7}, {1, 0}, {1, 1},
    {1, 10}, {1, 11}, {1, 2}, {0, 13}, {0, 14}};
const int ADC_PIN0 = 20;                         // A0..A9 = ADC channels 0..9 (PA0..PA7, PB0, PB1)
const int LED_PIN = 17;                          // PC13, active low

struct PortBit { int8_t port, bit; };
const PortBit NONE = {-1, 0};
// USART TX / RX pins on this package: [usart][remap]; USART2 and USART3 remaps go to pins the 48-pin chip lacks
const PortBit USART_TX[NUSART][2] = {{{0, 9}, {1, 6}}, {{0, 2}, NONE}, {{1, 10}, NONE}};
const PortBit USART_RX[NUSART][2] = {{{0, 10}, {1, 7}}, {{0, 3}, NONE}, {{1, 11}, NONE}};
const char *const USART_NAME[NUSART] = {"Serial  USART1", "Serial2 USART2", "Serial3 USART3"};
const int CONSOLE = 0;

// Timer channel pins by remap (AFIO_MAPR), [timer][remap][channel]; CHxN for TIM1 only, [remap][channel 0..2]
const PortBit TIM_CH[NTIM][4][NCH] = {
    {{{0, 8}, {0, 9}, {0, 10}, {0, 11}}, {{0, 8}, {0, 9}, {0, 10}, {0, 11}}, {NONE, NONE, NONE, NONE}, {NONE, NONE, NONE, NONE}},
    {{{0, 0}, {0, 1}, {0, 2}, {0, 3}}, {{0, 15}, {1, 3}, {0, 2}, {0, 3}}, {{0, 0}, {0, 1}, {1, 10}, {1, 11}}, {{0, 15}, {1, 3}, {1, 10}, {1, 11}}},
    {{{0, 6}, {0, 7}, {1, 0}, {1, 1}}, {NONE, NONE, NONE, NONE}, {{1, 4}, {1, 5}, {1, 0}, {1, 1}}, {NONE, NONE, NONE, NONE}},
    {{{1, 6}, {1, 7}, {1, 8}, {1, 9}}, {NONE, NONE, NONE, NONE}, {NONE, NONE, NONE, NONE}, {NONE, NONE, NONE, NONE}}};
const PortBit TIM1_CHN[4][3] = {{{1, 13}, {1, 14}, {1, 15}}, {{0, 7}, {1, 0}, {1, 1}}, {NONE, NONE, NONE}, {NONE, NONE, NONE}};
const int TIM_REMAP_SHIFT[NTIM] = {MAPR_TIM1, MAPR_TIM2, MAPR_TIM3, MAPR_TIM4};
const uint32_t TIM_REMAP_MASK[NTIM] = {3, 3, 3, 1};

bool at(const PortBit &pb, int p, int b) { return pb.port == p && pb.bit == b; }
uint32_t ahb_div(uint32_t hpre) { return hpre < 8 ? 1 : (hpre < 12 ? 2u << (hpre - 8) : 64u << (hpre - 12)); }
uint32_t apb_div(uint32_t ppre) { return ppre < 4 ? 1 : 2u << (ppre - 4); }

} // namespace

class Stm32f1 : public ArmMachine {
public:
    explicit Stm32f1(const Options &o) : ArmMachine(BOARDS[BOARD_BLUEPILL], o, arm::V7M, NIRQ, PRIO_BITS) {
        for (int p = 0; p < NGPIO; p++) for (int b = 0; b < 16; b++) bitpin[p][b] = -1;
        for (int i = 0; i < board.npins; i++) bitpin[PIN_MAP[i][0]][PIN_MAP[i][1]] = (int8_t)i;
        rcc_csr = CSR_POWER_ON;
        reset(true);
    }

    // ------------------------------------------------------------------ state
    uint32_t rcc_cr, rcc_cfgr, rcc_bdcr, rcc_csr;

    struct Gpio { uint32_t crl, crh, odr, lckr, lv; } gp[NGPIO];
    int8_t bitpin[NGPIO][16];

    uint32_t afio_evcr, afio_mapr, afio_exticr[4];
    uint32_t exti_imr, exti_emr, exti_rtsr, exti_ftsr, exti_swier, exti_pr;

    struct Usart {
        uint32_t cr1, cr2, cr3, brr, gtpr;
        bool rxne, ore, tc, dr_full;
        uint8_t rdr, tdr;
        TxShift tx;
        RxFrame rx;
        uint64_t txn, rxn;
    } us[NUSART];

    struct Tim {
        uint32_t cr1, cr2, smcr, dier, sr, ccmr[2], ccer, psc, arr, rcr, ccr[NCH], bdtr;
        uint32_t psc_sh, arr_sh, ccr_sh[NCH];   // the shadow (active) registers
        bool running;
        uint64_t base, div, next;             // base: cycle of phase 0 of the current period; div: cycles per count
        uint32_t held;                        // the count while stopped
        int ocref[NCH];
    } tm[NTIM];

    struct Adc {
        uint32_t sr, cr1, cr2, smpr1, smpr2, htr, ltr, sqr1, sqr2, sqr3;
        uint16_t dr;
        uint64_t done_at;
        int pos, ch, last_ch;
    } ad[NADC];

    // ------------------------------------------------------------------ Machine
    void reset(bool hard) override {
        arm_reset(hard);
        rcc_cr = CR_RESET;
        rcc_cfgr = rcc_bdcr = 0;
        rcc_csr = (rcc_csr & CSR_FLAGS) | (hard ? CSR_POWER_ON : 0);
        for (int p = 0; p < NGPIO; p++) { gp[p] = Gpio(); gp[p].crl = gp[p].crh = GPIO_CR_RESET; }
        afio_evcr = afio_mapr = 0;
        for (int i = 0; i < 4; i++) afio_exticr[i] = 0;
        exti_imr = exti_emr = exti_rtsr = exti_ftsr = exti_swier = exti_pr = 0;
        for (int u = 0; u < NUSART; u++) { us[u] = Usart(); us[u].tc = true; }
        for (int i = 0; i < NTIM; i++) { tm[i] = Tim(); tm[i].arr = tm[i].arr_sh = TIM_MAX; tm[i].div = 1; tm[i].next = UINT64_MAX; }
        for (int i = 0; i < NADC; i++) { ad[i] = Adc(); ad[i].done_at = UINT64_MAX; ad[i].last_ch = -1; }
        for (int p = 0; p < NGPIO; p++) {                // the levels out of reset are no edges
            gp[p].lv = 0;
            for (int b = 0; b < 16; b++) if (bit_level(p, b)) gp[p].lv |= 1u << b;
        }
        chip_pins(cycles);
        schedule();
    }

    // ------------------------------------------------------------------ clocks (S3)
    uint32_t apb1() const { return apb_div((rcc_cfgr >> CFGR_PPRE1) & 7); }
    uint32_t apb2() const { return apb_div((rcc_cfgr >> CFGR_PPRE2) & 7); }
    double hclk() const { return f_cpu; }
    // cycles of the core per bus clock, for USART i (USART1 on APB2, 2 and 3 on APB1)
    uint32_t usart_bus(int u) const { return u == 0 ? apb2() : apb1(); }
    // cycles of the core per timer clock: TIMxCLK = PCLK, x2 when the APB prescaler divides
    uint32_t tim_clock_div(int i) const { uint32_t d = i == 0 ? apb2() : apb1(); return d == 1 ? 1 : d / 2; }
    uint32_t adc_clock_div() const { return apb2() * 2 * (((rcc_cfgr >> CFGR_ADCPRE) & 3) + 1); }

    // ------------------------------------------------------------------ pins
    uint32_t pin_cfg(int p, int b) const { return ((b < 8 ? gp[p].crl : gp[p].crh) >> (4 * (b & 7))) & 0xF; }
    int usart_remap(int u) const {
        if (u == 0) return (afio_mapr >> MAPR_USART1) & 1;
        if (u == 1) return (afio_mapr >> MAPR_USART2) & 1;
        return (afio_mapr >> MAPR_USART3) & 3 ? 1 : 0;
    }
    int tim_remap(int i) const { return (int)((afio_mapr >> TIM_REMAP_SHIFT[i]) & TIM_REMAP_MASK[i]); }
    bool usart_on(int u) const { return us[u].cr1 & CR1_UE; }
    // the level an enabled peripheral drives on an alternate-function pin, -1 when none does
    int af_drive(int p, int b, std::string *what) const {
        for (int u = 0; u < NUSART; u++)
            if (at(USART_TX[u][usart_remap(u)], p, b) && usart_on(u) && (us[u].cr1 & CR1_TE)) { if (what) *what = "TX"; return us[u].tx.lvl; }
        for (int i = 0; i < NTIM; i++) {
            const Tim &t = tm[i];
            if (i == 0 && !(t.bdtr & BDTR_MOE)) continue;
            int r = tim_remap(i);
            for (int c = 0; c < NCH; c++) {
                if (at(TIM_CH[i][r][c], p, b) && ((t.ccer >> (4 * c)) & 1) && oc_output(t, c)) {
                    if (what) *what = "PWM";
                    return t.ocref[c] ^ (int)((t.ccer >> (4 * c + 1)) & 1);
                }
                if (i == 0 && c < 3 && at(TIM1_CHN[r][c], p, b) && ((t.ccer >> (4 * c + 2)) & 1) && oc_output(t, c)) {
                    if (what) *what = "PWM";
                    return !t.ocref[c] ^ (int)((t.ccer >> (4 * c + 3)) & 1);
                }
            }
        }
        return -1;
    }
    bool console_rx(int p, int b) const { return at(USART_RX[CONSOLE][usart_remap(CONSOLE)], p, b); }
    int bit_level(int p, int b) const {
        uint32_t cfg = pin_cfg(p, b), mode = cfg & 3, cnf = cfg >> 2;
        int pin = bitpin[p][b];
        int ext_lv = pin >= 0 ? ext[pin] : -1;
        int held = (gp[p].lv >> b) & 1;                     // an undriven line keeps its charge (B1)
        if (mode) {
            int d;
            if (cnf >= CNF_AF_PP) d = af_drive(p, b, 0);
            else d = (gp[p].odr >> b) & 1;
            bool od = cnf == CNF_GP_OD || cnf == CNF_AF_OD;
            if (d == 0 || (d == 1 && !od)) return d;
            return ext_lv >= 0 ? ext_lv : (d == 1 ? 1 : held);   // open drain released: pulled up by the line
        }
        if (cnf == CNF_ANALOG) return 0;                    // the Schmitt trigger is off: IDR reads 0
        if (ext_lv >= 0) return ext_lv;
        if (cnf == CNF_PULL) return (gp[p].odr >> b) & 1;   // ODR picks pull-up (1) or pull-down (0)
        if (console_rx(p, b)) return 1;                     // the USB-serial bridge holds RX idle high
        return held;
    }
    void chip_pins(uint64_t when) override {
        for (int p = 0; p < NGPIO; p++) {
            uint32_t lv = 0;
            for (int b = 0; b < 16; b++) if (bit_level(p, b)) lv |= 1u << b;
            uint32_t ch = lv ^ gp[p].lv;
            gp[p].lv = lv;
            if (ch) exti_edges(p, ch, lv);
            for (int b = 0; b < 16; b++) {
                int pin = bitpin[p][b];
                if (pin >= 0) log_pin(pin, (lv >> b) & 1, when);
            }
        }
    }
    void pins_changed() override { chip_pins(cycles); }
    int level(int pin) const override { return (gp[PIN_MAP[pin][0]].lv >> PIN_MAP[pin][1]) & 1; }
    bool is_output(int pin) const override { return pin_cfg(PIN_MAP[pin][0], PIN_MAP[pin][1]) & 3; }
    bool pwm_active(int pin) const override {
        std::string w;
        int p = PIN_MAP[pin][0], b = PIN_MAP[pin][1];
        return (pin_cfg(p, b) & 3) && (pin_cfg(p, b) >> 2) >= CNF_AF_PP && af_drive(p, b, &w) >= 0 && w == "PWM";
    }
    std::string pin_mode(int pin) const override {
        int p = PIN_MAP[pin][0], b = PIN_MAP[pin][1];
        uint32_t cfg = pin_cfg(p, b), mode = cfg & 3, cnf = cfg >> 2;
        if (mode) {
            std::string w;
            if (cnf >= CNF_AF_PP && af_drive(p, b, &w) >= 0) return w;
            return "OUT";
        }
        for (int u = 0; u < NUSART; u++)
            if (at(USART_RX[u][usart_remap(u)], p, b) && usart_on(u) && (us[u].cr1 & CR1_RE)) return "RX";
        if (cnf == CNF_ANALOG) return pin >= ADC_PIN0 && pin < ADC_PIN0 + ADC_PINS ? "ADC" : "IN";
        if (cnf == CNF_PULL && ((gp[p].odr >> b) & 1)) return "IN_PU";
        return "IN";
    }
    int adc_channel_now() const override {
        for (int i = 0; i < NADC; i++) if (ad[i].last_ch >= 0 && ad[i].last_ch < ADC_PINS && (ad[i].cr2 & ACR2_ADON)) return ad[i].last_ch;
        return -1;
    }
    std::string pin_port_name(int pin) const override { return board.pin_names[pin]; }

    // ------------------------------------------------------------------ EXTI
    int exti_port(int line) const { return (int)((afio_exticr[line / 4] >> (4 * (line % 4))) & 0xF); }
    void exti_edges(int p, uint32_t ch, uint32_t lv) {
        for (int b = 0; b < NLINES; b++) {
            if (!((ch >> b) & 1) || exti_port(b) != p) continue;
            bool rise = (lv >> b) & 1;
            if ((rise ? exti_rtsr : exti_ftsr) >> b & 1) exti_pr |= exti_imr & (1u << b);
        }
        exti_irq();
    }
    void exti_irq() {
        uint32_t act = exti_pr & exti_imr;
        for (int l = 0; l < 5; l++) cpu.set_irq_line(IRQ_EXTI0 + l, (act >> l) & 1);
        cpu.set_irq_line(IRQ_EXTI9_5, (act & 0x03E0) != 0);
        cpu.set_irq_line(IRQ_EXTI15_10, (act & 0xFC00) != 0);
    }
    uint32_t exti_read(uint32_t off) const {
        switch (off) {
        case E_IMR: return exti_imr;
        case E_EMR: return exti_emr;
        case E_RTSR: return exti_rtsr;
        case E_FTSR: return exti_ftsr;
        case E_SWIER: return exti_swier;
        case E_PR: return exti_pr;
        }
        return 0;
    }
    void exti_write(uint32_t off, uint32_t v) {
        v &= EXTI_LINES;
        switch (off) {
        case E_IMR: exti_imr = v; break;
        case E_EMR: exti_emr = v; break;
        case E_RTSR: exti_rtsr = v; break;
        case E_FTSR: exti_ftsr = v; break;
        case E_SWIER: { uint32_t set = v & ~exti_swier; exti_swier |= v; exti_pr |= set & exti_imr; break; }
        case E_PR: exti_pr &= ~v; exti_swier &= ~v; break;     // rc_w1
        }
        exti_irq();
    }

    // ------------------------------------------------------------------ USART
    std::vector<SerialInfo> serial_ports() const override {
        std::vector<SerialInfo> v;
        for (int u = 0; u < NUSART; u++) {
            SerialInfo i;
            i.name = std::string(USART_NAME[u]).substr(0, 7);
            while (!i.name.empty() && i.name[i.name.size() - 1] == ' ') i.name.erase(i.name.size() - 1);
            i.tx_on = usart_on(u) && (us[u].cr1 & CR1_TE);
            i.rx_on = usart_on(u) && (us[u].cr1 & CR1_RE);
            double bc = usart_bitc(u);
            i.baud = bc > 0 ? f_cpu / bc : 0;
            i.txn = us[u].txn;
            i.rxn = us[u].rxn;
            v.push_back(i);
        }
        return v;
    }
    int console_bit_cycles() const override { return usart_on(CONSOLE) && (us[CONSOLE].cr1 & CR1_TE) ? (int)(usart_bitc(CONSOLE) + 0.5) : 0; }
    // baud = PCLK / USARTDIV and BRR = 16 x USARTDIV: a bit lasts BRR bus clocks
    double usart_bitc(int u) const { return us[u].brr >= MIN_BRR ? (double)us[u].brr * usart_bus(u) : 0; }
    uint32_t usart_sr(int u) const {
        const Usart &x = us[u];
        uint32_t sr = 0;
        if (!x.dr_full) sr |= SR_TXE;
        if (x.tc) sr |= SR_TC;
        if (x.rxne) sr |= SR_RXNE;
        if (x.ore) sr |= SR_ORE;
        return sr;
    }
    void usart_irq(int u) {
        const Usart &x = us[u];
        uint32_t sr = usart_sr(u), c = x.cr1;
        bool on = (c & CR1_UE) && (((c & CR1_TXEIE) && (sr & SR_TXE)) || ((c & CR1_TCIE) && (sr & SR_TC)) ||
                                   ((c & CR1_RXNEIE) && (sr & (SR_RXNE | SR_ORE))));
        cpu.set_irq_line(IRQ_USART1 + u, on);
    }
    void usart_send(int u, uint8_t v, uint64_t now) {
        Usart &x = us[u];
        double bc = usart_bitc(u);
        x.tc = false;
        if (bc <= 0) { x.txn++; if (u == CONSOLE) console_out(v); x.tc = true; return; }   // no valid baud: no waveform
        x.tx.start(v, now, bc);
    }
    void usart_tx_due(int u, uint64_t when) {
        Usart &x = us[u];
        if (x.tx.due()) {
            x.txn++;
            if (u == CONSOLE) console_out(x.tx.byte);
            if (x.dr_full) { x.dr_full = false; usart_send(u, x.tdr, when); }
            else x.tc = true;
            usart_irq(u);
        }
        chip_pins(when);
    }
    void usart_rx_poll() {
        Usart &x = us[CONSOLE];
        double bc = usart_bitc(CONSOLE);
        if (x.rx.busy || rxq.empty() || !usart_on(CONSOLE) || !(x.cr1 & CR1_RE) || x.rxne || bc <= 0) return;
        x.rx.start(rxq.front(), cycles, bc);
        rxq.pop_front();
    }
    uint32_t usart_read(int u, uint32_t off) {
        Usart &x = us[u];
        switch (off) {
        case U_SR: return usart_sr(u);
        case U_DR: {
            uint8_t d = x.rdr;
            x.rxne = false;
            x.ore = false;                       // the SR-then-DR read sequence clears ORE
            usart_irq(u);
            if (u == CONSOLE) { usart_rx_poll(); schedule(); }
            return d;
        }
        case U_BRR: return x.brr;
        case U_CR1: return x.cr1;
        case U_CR2: return x.cr2;
        case U_CR3: return x.cr3;
        case U_GTPR: return x.gtpr;
        }
        return 0;
    }
    void usart_write(int u, uint32_t off, uint32_t v) {
        Usart &x = us[u];
        switch (off) {
        case U_SR:                               // rc_w0: RXNE and TC clear by writing 0
            if (!(v & SR_RXNE)) x.rxne = false;
            if (!(v & SR_TC)) x.tc = false;
            break;
        case U_DR:
            if (!usart_on(u) || !(x.cr1 & CR1_TE)) break;
            if (!x.tx.busy) usart_send(u, (uint8_t)v, cycles);
            else if (!x.dr_full) { x.tdr = (uint8_t)v; x.dr_full = true; x.tc = false; }
            break;
        case U_BRR: x.brr = v & 0xFFFF; break;
        case U_CR1:
            if (!(v & CR1_UE) || !(v & CR1_RE)) x.rx.done();
            x.cr1 = v & 0x3FFF;
            break;
        case U_CR2: x.cr2 = v & 0x7F7F; break;
        case U_CR3: x.cr3 = v & 0x07FF; break;
        case U_GTPR: x.gtpr = v & 0xFFFF; break;
        }
        usart_irq(u);
        if (u == CONSOLE) usart_rx_poll();
        chip_pins(cycles);
        schedule();
    }

    // ------------------------------------------------------------------ TIM
    static uint32_t oc_mode(const Tim &t, int c) { return (t.ccmr[c / 2] >> (4 + 8 * (c % 2))) & 7; }
    static bool oc_output(const Tim &t, int c) { return ((t.ccmr[c / 2] >> (8 * (c % 2))) & 3) == 0; }   // CCxS = output
    static uint32_t cms(const Tim &t) { return (t.cr1 >> 5) & 3; }
    static bool counts_down(const Tim &t) { return !cms(t) && (t.cr1 & TCR1_DIR); }
    // counts in one period: edge-aligned ARR + 1, centre-aligned 2 ARR; 0: the counter is blocked (ARR = 0)
    static uint64_t tim_period(const Tim &t) { return !t.arr_sh ? 0 : cms(t) ? 2ull * t.arr_sh : (uint64_t)t.arr_sh + 1; }
    static uint32_t phase_count(const Tim &t, uint64_t k) {
        if (cms(t)) return (uint32_t)(k <= t.arr_sh ? k : 2ull * t.arr_sh - k);
        return counts_down(t) ? t.arr_sh - (uint32_t)k : (uint32_t)k;
    }
    static bool phase_up(const Tim &t, uint64_t k) { return cms(t) ? k < t.arr_sh : !counts_down(t); }
    uint64_t tim_phase(const Tim &t, uint64_t now) const {
        uint64_t per = tim_period(t);
        return per ? ((now - t.base) / t.div) % per : 0;
    }
    uint32_t tim_count(const Tim &t) const { return t.running && tim_period(t) ? phase_count(t, tim_phase(t, cycles)) : t.held; }
    void tim_set_div(int i) { tm[i].div = (uint64_t)tim_clock_div(i) * (tm[i].psc_sh + 1); }
    // phase of the period at which the counter shows 'cnt' (the start of a run, a CNT write)
    static uint64_t count_phase(const Tim &t, uint32_t cnt) {
        if (cnt > t.arr_sh) cnt = t.arr_sh;
        return counts_down(t) ? t.arr_sh - cnt : cnt;
    }
    void tim_rebase(int i, uint32_t cnt) {
        Tim &t = tm[i];
        t.held = cnt;
        if (t.running && tim_period(t)) {
            uint64_t back = count_phase(t, cnt) * t.div;
            t.base = cycles >= back ? cycles - back : 0;
        }
    }
    // the phases (within a period) where channel c's comparator matches
    int matches(const Tim &t, int c, uint64_t k[2]) const {
        uint32_t ccr = t.ccr_sh[c];
        if (!oc_output(t, c) || ccr > t.arr_sh) return 0;
        if (cms(t)) {
            k[0] = ccr;
            if (ccr == 0 || ccr == t.arr_sh) return 1;
            k[1] = 2ull * t.arr_sh - ccr;
            return 2;
        }
        k[0] = counts_down(t) ? t.arr_sh - ccr : ccr;
        return 1;
    }
    void pwm_refs(Tim &t, uint64_t k) {
        uint32_t cnt = phase_count(t, k);
        bool up = phase_up(t, k);
        for (int c = 0; c < NCH; c++) {
            uint32_t m = oc_mode(t, c), ccr = t.ccr_sh[c];
            if (m == OC_FORCE_LOW) t.ocref[c] = 0;
            else if (m == OC_FORCE_HIGH) t.ocref[c] = 1;
            else if (m == OC_PWM1 || m == OC_PWM2) {
                int a = up ? cnt < ccr : cnt <= ccr;
                t.ocref[c] = m == OC_PWM1 ? a : !a;
            }
        }
    }
    void tim_irq(int i) {
        const Tim &t = tm[i];
        uint32_t act = t.sr & t.dier & TSR_MASK;
        if (i == 0) {
            cpu.set_irq_line(IRQ_TIM1_UP, act & TSR_UIF);
            cpu.set_irq_line(IRQ_TIM1_CC, act & TSR_CC_MASK);
            cpu.set_irq_line(IRQ_TIM1_TRG, act & (TSR_COMIF | TSR_TIF));
            cpu.set_irq_line(IRQ_TIM1_BRK, act & TSR_BIF);
        } else cpu.set_irq_line(IRQ_TIM2 + i - 1, act != 0);
    }
    void tim_update(int i) {                     // the update event: shadows load, UIF unless disabled
        Tim &t = tm[i];
        t.psc_sh = t.psc;
        t.arr_sh = t.arr;
        for (int c = 0; c < NCH; c++) t.ccr_sh[c] = t.ccr[c];
        tim_set_div(i);
    }
    void tim_next(int i, uint64_t now) {
        Tim &t = tm[i];
        uint64_t per = tim_period(t);
        if (!t.running || !per) { t.next = UINT64_MAX; return; }
        uint64_t kn = (now - t.base) / t.div;
        while (kn >= per) { t.base += per * t.div; kn -= per; }
        uint64_t best = per;
        for (int c = 0; c < NCH; c++) {
            uint64_t k[2];
            int n = matches(t, c, k);
            for (int j = 0; j < n; j++) if (k[j] > kn && k[j] < best) best = k[j];
        }
        if (cms(t) && t.arr_sh > kn && t.arr_sh < best) best = t.arr_sh;   // centre mode: the overflow at the top
        t.next = t.base + best * t.div;
    }
    void tim_event(int i, uint64_t when) {
        Tim &t = tm[i];
        uint64_t per = tim_period(t);
        uint64_t k = (when - t.base) / t.div;
        if (k >= per) {                          // a new period
            t.base += per * t.div;
            k = 0;
            if (!(t.cr1 & TCR1_UDIS)) {
                t.sr |= TSR_UIF;
                tim_update(i);                   // PSC, and ARR / CCRx when preloaded, take effect
            }
            if (t.cr1 & TCR1_OPM) { t.cr1 &= ~TCR1_CEN; t.running = false; t.held = phase_count(t, 0); }
        } else if (cms(t) && k == t.arr_sh && !(t.cr1 & TCR1_UDIS)) t.sr |= TSR_UIF;
        for (int c = 0; c < NCH; c++) {
            uint64_t m[2];
            int n = matches(t, c, m);
            for (int j = 0; j < n; j++) {
                if (m[j] != k) continue;
                t.sr |= 2u << c;                // CCxIF
                uint32_t md = oc_mode(t, c);
                if (md == OC_ACTIVE) t.ocref[c] = 1;
                else if (md == OC_INACTIVE) t.ocref[c] = 0;
                else if (md == OC_TOGGLE) t.ocref[c] = !t.ocref[c];
            }
        }
        pwm_refs(t, k);
        tim_irq(i);
        tim_next(i, when);
        chip_pins(when);
    }
    uint32_t tim_read(int i, uint32_t off) {
        const Tim &t = tm[i];
        switch (off) {
        case T_CR1: return t.cr1;
        case T_CR2: return t.cr2;
        case T_SMCR: return t.smcr;
        case T_DIER: return t.dier;
        case T_SR: return t.sr;
        case T_CCMR1: return t.ccmr[0];
        case T_CCMR2: return t.ccmr[1];
        case T_CCER: return t.ccer;
        case T_CNT: return tim_count(t);
        case T_PSC: return t.psc;
        case T_ARR: return t.arr;
        case T_RCR: return t.rcr;
        case T_BDTR: return t.bdtr;
        }
        if (off >= T_CCR1 && off <= T_CCR4) return t.ccr[(off - T_CCR1) / 4];
        return 0;
    }
    void tim_write(int i, uint32_t off, uint32_t v) {
        Tim &t = tm[i];
        uint32_t cnt = tim_count(t);
        switch (off) {
        case T_CR1: {
            bool was = t.running;
            t.cr1 = v & 0x3FF;
            t.running = t.cr1 & TCR1_CEN;
            if (t.running && !was) { tim_set_div(i); tim_rebase(i, cnt); }
            else if (!t.running) t.held = cnt;
            else tim_rebase(i, cnt);             // direction or mode changed on the fly
            break;
        }
        case T_CR2: t.cr2 = v & 0x7FFF; break;
        case T_SMCR: t.smcr = v & 0xFFF7; break;
        case T_DIER: t.dier = v & 0x5FFF; break;
        case T_SR: t.sr &= v | ~TSR_MASK; break; // rc_w0
        case T_EGR:
            if (v & TEGR_UG) {
                tim_update(i);
                if (!(t.cr1 & TCR1_URS)) t.sr |= TSR_UIF;
                cnt = counts_down(t) ? t.arr_sh : 0;
                tim_rebase(i, cnt);
            }
            t.sr |= v & TSR_CC_MASK;             // CCxG
            if (v & (1u << 6)) t.sr |= TSR_TIF;
            if (v & (1u << 7)) t.sr |= TSR_BIF;
            break;
        case T_CCMR1: t.ccmr[0] = v & 0xFFFF; break;
        case T_CCMR2: t.ccmr[1] = v & 0xFFFF; break;
        case T_CCER: t.ccer = v & 0x3FFF; break;
        case T_CNT: cnt = v & TIM_MAX; tim_rebase(i, cnt); break;
        case T_PSC: t.psc = v & TIM_MAX; break;   // always buffered: active at the next update event
        case T_ARR:
            t.arr = v & TIM_MAX;
            if (!(t.cr1 & TCR1_ARPE)) {
                t.arr_sh = t.arr;
                if (cnt > t.arr_sh) cnt = counts_down(t) ? t.arr_sh : 0;   // past the new top: a new period now
                tim_rebase(i, cnt);
            }
            break;
        case T_RCR: t.rcr = v & 0xFF; break;
        case T_BDTR: t.bdtr = v & 0xFFFF; break;
        default:
            if (off >= T_CCR1 && off <= T_CCR4) {
                int c = (int)(off - T_CCR1) / 4;
                t.ccr[c] = v & TIM_MAX;
                if (!((t.ccmr[c / 2] >> (3 + 8 * (c % 2))) & 1)) t.ccr_sh[c] = t.ccr[c];   // OCxPE off: live
            }
        }
        if (tim_period(t)) pwm_refs(t, t.running ? tim_phase(t, cycles) : count_phase(t, t.held));
        tim_irq(i);
        tim_next(i, cycles);
        chip_pins(cycles);
        schedule();
    }

    // ------------------------------------------------------------------ ADC (regular group)
    int seq_len(const Adc &a) const { return (a.cr1 & ACR1_SCAN) ? (int)((a.sqr1 >> 20) & 0xF) + 1 : 1; }
    static int seq_ch(const Adc &a, int pos) {
        uint32_t r = pos < 6 ? a.sqr3 : pos < 12 ? a.sqr2 : a.sqr1;
        return (int)((r >> (5 * (pos % 6))) & 0x1F);
    }
    uint64_t conv_cycles(const Adc &a, int ch) const {
        // SQx fields hold 0..31; channels above 17 do not exist (no SMP field: shifting by 3 x (ch - 10) >= 32 is undefined)
        uint32_t smp = ch < 10 ? (a.smpr2 >> (3 * ch)) & 7 : ch <= ADC_CH_VREF ? (a.smpr1 >> (3 * (ch - 10))) & 7 : 0;
        return (uint64_t)std::ceil((ADC_SAMPLE[smp] + ADC_CONVERT) * adc_clock_div());
    }
    void adc_start(int i, int pos, uint64_t now) {
        Adc &a = ad[i];
        a.pos = pos;
        a.ch = seq_ch(a, pos);
        a.sr |= ASR_STRT;
        a.done_at = now + conv_cycles(a, a.ch);
    }
    uint16_t adc_value(int ch) const {
        double v;
        if (ch < ADC_PINS) v = adc_volts(ch);
        else if (ch == ADC_CH_TEMP) v = TEMP_V25;
        else if (ch == ADC_CH_VREF) v = VREFINT;
        else v = 0;                               // channels 10..15 are not bonded on the 48-pin package
        double r = v / board.vdd * ADC_FULL12;
        return (uint16_t)(r < 0 ? 0 : r > ADC_FULL12 ? ADC_FULL12 : r + 0.5);
    }
    void adc_done(int i, uint64_t when) {
        Adc &a = ad[i];
        uint16_t v = adc_value(a.ch);
        a.dr = (a.cr2 & ACR2_ALIGN) ? (uint16_t)(v << 4) : v;
        a.last_ch = a.ch;
        a.sr |= ASR_EOC;
        a.done_at = UINT64_MAX;
        if (a.pos + 1 < seq_len(a)) adc_start(i, a.pos + 1, when);
        else if (a.cr2 & ACR2_CONT) adc_start(i, 0, when);
        adc_irq();
    }
    void adc_irq() {
        bool on = false;
        for (int i = 0; i < NADC; i++) on = on || ((ad[i].sr & ASR_EOC) && (ad[i].cr1 & ACR1_EOCIE));
        cpu.set_irq_line(IRQ_ADC1_2, on);
    }
    uint32_t adc_read(int i, uint32_t off) {
        Adc &a = ad[i];
        switch (off) {
        case AD_SR: return a.sr;
        case AD_CR1: return a.cr1;
        case AD_CR2: return a.cr2;
        case AD_SMPR1: return a.smpr1;
        case AD_SMPR2: return a.smpr2;
        case AD_HTR: return a.htr;
        case AD_LTR: return a.ltr;
        case AD_SQR1: return a.sqr1;
        case AD_SQR2: return a.sqr2;
        case AD_SQR3: return a.sqr3;
        case AD_DR: a.sr &= ~ASR_EOC; adc_irq(); return a.dr;
        }
        return 0;
    }
    void adc_write(int i, uint32_t off, uint32_t v) {
        Adc &a = ad[i];
        switch (off) {
        case AD_SR: a.sr &= v | ~ASR_MASK; break;   // rc_w0
        case AD_CR1: a.cr1 = v & 0x00CFFFFF; break;
        case AD_CR2: {
            uint32_t old = a.cr2, nv = v & 0x00FEF90F & ~ACR2_SELF_CLEARING;
            bool sw = (v & ACR2_SWSTART) && (v & ACR2_EXTTRIG) && ((v >> ACR2_EXTSEL_SHIFT) & 7) == EXTSEL_SWSTART;
            bool again = (old & ACR2_ADON) && (v & ACR2_ADON) && nv == old && !(v & ACR2_SELF_CLEARING);   // ADON set a second time
            a.cr2 = nv;
            if (!(nv & ACR2_ADON)) a.done_at = UINT64_MAX;
            else if ((sw || again) && a.done_at == UINT64_MAX) adc_start(i, 0, cycles);
            break;
        }
        case AD_SMPR1: a.smpr1 = v & 0x00FFFFFF; break;
        case AD_SMPR2: a.smpr2 = v & 0x3FFFFFFF; break;
        case AD_HTR: a.htr = v & ADC_FULL12; break;
        case AD_LTR: a.ltr = v & ADC_FULL12; break;
        case AD_SQR1: a.sqr1 = v & 0x00FFFFFF; break;
        case AD_SQR2: a.sqr2 = v & 0x3FFFFFFF; break;
        case AD_SQR3: a.sqr3 = v & 0x3FFFFFFF; break;
        default: store_write(ADC_ADDR[i] + off, v, 4);
        }
        adc_irq();
        schedule();
    }

    // ------------------------------------------------------------------ GPIO, AFIO, RCC registers
    uint32_t gpio_read(int p, uint32_t off) const {
        const Gpio &g = gp[p];
        switch (off) {
        case G_CRL: return g.crl;
        case G_CRH: return g.crh;
        case G_IDR: return g.lv;
        case G_ODR: return g.odr;
        case G_LCKR: return g.lckr;
        }
        return 0;
    }
    void gpio_write(int p, uint32_t off, uint32_t v) {
        Gpio &g = gp[p];
        switch (off) {
        case G_CRL: g.crl = v; break;
        case G_CRH: g.crh = v; break;
        case G_ODR: g.odr = v & 0xFFFF; break;
        case G_BSRR: g.odr = (g.odr & ~(v >> 16)) | (v & 0xFFFF); break;   // set wins over reset
        case G_BRR: g.odr &= ~(v & 0xFFFF); break;
        case G_LCKR: g.lckr = v & 0x1FFFF; break;                          // the lock sequence is not modelled
        }
        chip_pins(cycles);
    }
    uint32_t afio_read(uint32_t off) const {
        if (off == A_EVCR) return afio_evcr;
        if (off == A_MAPR) return afio_mapr;
        if (off >= A_EXTICR1 && off < A_EXTICR1 + 16) return afio_exticr[(off - A_EXTICR1) / 4];
        return 0;
    }
    void afio_write(uint32_t off, uint32_t v) {
        if (off == A_EVCR) afio_evcr = v & 0xFF;
        else if (off == A_MAPR) afio_mapr = v & 0x001FFFFF & ~MAPR_SWJ_MASK;
        else if (off >= A_EXTICR1 && off < A_EXTICR1 + 16) afio_exticr[(off - A_EXTICR1) / 4] = v & 0xFFFF;
        chip_pins(cycles);
    }
    uint32_t rcc_read(uint32_t off) const {
        switch (off) {
        case RCC_CR: {                           // each ready bit follows its enable bit at once
            uint32_t r = rcc_cr & ~(CR_HSIRDY | CR_HSERDY | CR_PLLRDY);
            if (rcc_cr & CR_HSION) r |= CR_HSIRDY;
            if (rcc_cr & CR_HSEON) r |= CR_HSERDY;
            if (rcc_cr & CR_PLLON) r |= CR_PLLRDY;
            return r;
        }
        case RCC_CFGR: return (rcc_cfgr & ~(3u << CFGR_SWS_SHIFT)) | ((rcc_cfgr >> CFGR_SW_SHIFT & 3) << CFGR_SWS_SHIFT);
        case RCC_BDCR: return (rcc_bdcr & ~LSXRDY) | ((rcc_bdcr & LSXON) ? LSXRDY : 0);
        case RCC_CSR: return (rcc_csr & ~LSXRDY) | ((rcc_csr & LSXON) ? LSXRDY : 0);
        }
        return store_read(RCC_BASE + off, 4);
    }
    void rcc_write(uint32_t off, uint32_t v) {
        switch (off) {
        case RCC_CR: rcc_cr = v & 0x010DFFF9; break;
        case RCC_CFGR: {                         // a new APB prescaler changes a running timer's clock from now on
            uint32_t cnt[NTIM];
            for (int i = 0; i < NTIM; i++) cnt[i] = tim_count(tm[i]);
            rcc_cfgr = v & ~(3u << CFGR_SWS_SHIFT);
            for (int i = 0; i < NTIM; i++) {
                tim_set_div(i);
                tim_rebase(i, cnt[i]);
                tim_next(i, cycles);
            }
            schedule();
            break;
        }
        case RCC_BDCR: rcc_bdcr = v & 0x00018305; break;
        case RCC_CSR: rcc_csr = (v & CSR_RMVF) ? (v & LSXON) : ((rcc_csr & CSR_FLAGS) | (v & LSXON)); break;
        default: store_write(RCC_BASE + off, v, 4);
        }
    }

    // ------------------------------------------------------------------ scheduling
    uint64_t earliest(int &who) const {
        uint64_t best = UINT64_MAX;
        who = -1;
        for (int u = 0; u < NUSART; u++) {
            if (us[u].tx.next < best) { best = us[u].tx.next; who = u; }
            if (us[u].rx.at < best) { best = us[u].rx.at; who = 100 + u; }
        }
        for (int i = 0; i < NTIM; i++) if (tm[i].next < best) { best = tm[i].next; who = 200 + i; }
        for (int i = 0; i < NADC; i++) if (ad[i].done_at < best) { best = ad[i].done_at; who = 300 + i; }
        return best;
    }
    void schedule() { int w; cpu.set_bus_event(earliest(w)); }
    void service(uint64_t now) override {
        for (;;) {
            int who;
            uint64_t best = earliest(who);
            if (best > now) break;
            if (who < 100) usart_tx_due(who, best);
            else if (who < 200) {
                Usart &x = us[who - 100];
                if (x.rxne) x.ore = true;
                else { x.rdr = x.rx.byte; x.rxne = true; }
                x.rx.done();
                x.rxn++;
                usart_irq(who - 100);
            } else if (who < 300) tim_event(who - 200, best);
            else adc_done(who - 300, best);
        }
        usart_rx_poll();
        schedule();
    }

    // ------------------------------------------------------------------ bus
    uint32_t read(uint32_t a, int size) override {
        uint32_t w = read32(a & ~3u);
        uint32_t sh = 8 * (a & 3);
        return size == 4 ? w : (w >> sh) & (size == 2 ? 0xFFFF : 0xFF);
    }
    uint32_t read32(uint32_t a) {
        if (a >= GPIO_BASE && a < GPIO_BASE + NGPIO * PERIPH_SIZE) return gpio_read((int)((a - GPIO_BASE) / PERIPH_SIZE), a % PERIPH_SIZE);
        for (int u = 0; u < NUSART; u++) if (a - USART_ADDR[u] < PERIPH_SIZE) return usart_read(u, a - USART_ADDR[u]);
        for (int i = 0; i < NTIM; i++) if (a - TIM_ADDR[i] < PERIPH_SIZE) return tim_read(i, a - TIM_ADDR[i]);
        for (int i = 0; i < NADC; i++) if (a - ADC_ADDR[i] < PERIPH_SIZE) return adc_read(i, a - ADC_ADDR[i]);
        if (a - AFIO_BASE < PERIPH_SIZE) return afio_read(a - AFIO_BASE);
        if (a - EXTI_BASE < PERIPH_SIZE) return exti_read(a - EXTI_BASE);
        if (a - RCC_BASE < PERIPH_SIZE) return rcc_read(a - RCC_BASE);
        if (a == F_SIZE) return FLASH_KB;
        if (a >= UID_BASE && a < UID_END) return 0x12345678u ^ a;   // a fixed, made-up unique ID
        if (a == DBGMCU_IDCODE) return IDCODE_F103_MD;
        return store_read(a, 4);
    }
    // registers where a narrow store means only the bytes written (write-1-to-act, data); others merge
    bool narrow_as_is(uint32_t a) const {
        uint32_t w = a & ~3u;
        for (int u = 0; u < NUSART; u++) if (w == USART_ADDR[u] + U_DR || w == USART_ADDR[u] + U_SR) return true;
        if (w >= GPIO_BASE && w < GPIO_BASE + NGPIO * PERIPH_SIZE) { uint32_t o = w % PERIPH_SIZE; return o == G_BSRR || o == G_BRR; }
        if (w == EXTI_BASE + E_PR || w == EXTI_BASE + E_SWIER) return true;
        for (int i = 0; i < NTIM; i++) if (w == TIM_ADDR[i] + T_SR || w == TIM_ADDR[i] + T_EGR) return true;
        for (int i = 0; i < NADC; i++) if (w == ADC_ADDR[i] + AD_SR || w == ADC_ADDR[i] + AD_DR) return true;
        return false;
    }
    // the value of a register as it reads, without read side effects (for merging narrow stores)
    uint32_t quiet_read(uint32_t a) {
        for (int u = 0; u < NUSART; u++) if (a == USART_ADDR[u] + U_DR) return 0;
        for (int i = 0; i < NADC; i++) if (a == ADC_ADDR[i] + AD_DR) return 0;
        return read32(a);
    }
    void write(uint32_t a, uint32_t v, int size) override {
        if (size != 4) {
            uint32_t sh = 8 * (a & 3), m = (size == 2 ? 0xFFFFu : 0xFFu) << sh;
            uint32_t w = (v << sh) & m;
            a &= ~3u;
            if (narrow_as_is(a)) {
                bool rc_w0 = (a % PERIPH_SIZE == U_SR || a % PERIPH_SIZE == T_SR || a % PERIPH_SIZE == AD_SR);
                v = rc_w0 ? (w | ~m) : w;        // rc_w0: the bytes not written must not clear anything
            } else v = (quiet_read(a) & ~m) | w;
        }
        if (a >= GPIO_BASE && a < GPIO_BASE + NGPIO * PERIPH_SIZE) { gpio_write((int)((a - GPIO_BASE) / PERIPH_SIZE), a % PERIPH_SIZE, v); return; }
        for (int u = 0; u < NUSART; u++) if (a - USART_ADDR[u] < PERIPH_SIZE) { usart_write(u, a - USART_ADDR[u], v); return; }
        for (int i = 0; i < NTIM; i++) if (a - TIM_ADDR[i] < PERIPH_SIZE) { tim_write(i, a - TIM_ADDR[i], v); return; }
        for (int i = 0; i < NADC; i++) if (a - ADC_ADDR[i] < PERIPH_SIZE) { adc_write(i, a - ADC_ADDR[i], v); return; }
        if (a - AFIO_BASE < PERIPH_SIZE) { afio_write(a - AFIO_BASE, v); return; }
        if (a - EXTI_BASE < PERIPH_SIZE) { exti_write(a - EXTI_BASE, v); return; }
        if (a - RCC_BASE < PERIPH_SIZE) { rcc_write(a - RCC_BASE, v); return; }
        store_write(a, v, 4);
    }

    // ------------------------------------------------------------------ the debugger's panels
    std::string periph_text() const override {
        std::string s;
        for (int i = 0; i < NTIM; i++) {
            const Tim &t = tm[i];
            if (!t.running && !t.ccer && !t.dier) continue;
            double hz = tim_period(t) ? f_cpu / ((double)t.div * tim_period(t)) : 0;
            std::string l = fmt("TIM%d /%llu CNT %-5u ARR %-5u %s %.1f Hz", i + 1, (unsigned long long)t.div, tim_count(t), t.arr_sh,
                                cms(t) ? "centre" : counts_down(t) ? "down" : "up", hz);
            for (int c = 0; c < NCH; c++)
                if ((t.ccer >> (4 * c)) & 5) l += fmt(" CH%d %u", c + 1, t.ccr_sh[c]);
            s += (t.running ? l : "[dim]" + l + "[/]") + "\n";
        }
        if (s.empty()) s = "[dim]timers off[/]\n";
        for (int u = 0; u < NUSART; u++) {
            const Usart &x = us[u];
            bool on = usart_on(u);
            double bc = usart_bitc(u);
            std::string l = fmt("%s %s%s%.0f baud tx %llu rx %llu", USART_NAME[u], (x.cr1 & CR1_TE) ? "TX " : "", (x.cr1 & CR1_RE) ? "RX " : "",
                                bc > 0 ? f_cpu / bc : 0.0, (unsigned long long)x.txn, (unsigned long long)x.rxn);
            s += (on ? l : "[dim]" + l + "[/]") + "\n";
        }
        for (int i = 0; i < NADC; i++) {
            const Adc &a = ad[i];
            std::string l = fmt("ADC%d %s last IN%d%s", i + 1, (a.cr2 & ACR2_ADON) ? "on " : "off", a.last_ch, a.done_at != UINT64_MAX ? " busy" : "");
            s += ((a.cr2 & ACR2_ADON) ? l : "[dim]" + l + "[/]") + "\n";
        }
        if (exti_imr & 0xFFFF) s += fmt("EXTI mask %04X rise %04X fall %04X pend %04X\n", exti_imr & 0xFFFF, exti_rtsr & 0xFFFF, exti_ftsr & 0xFFFF, exti_pr & 0xFFFF);
        s += fmt("RCC  SYSCLK %s AHB /%u APB1 /%u APB2 /%u\n", (rcc_cfgr & 3) == 2 ? "PLL" : (rcc_cfgr & 3) == 1 ? "HSE" : "HSI",
                 ahb_div((rcc_cfgr >> CFGR_HPRE) & 0xF), apb1(), apb2());
        s += fmt("SysTick %s reload %u val %u  DWT %u\n", (cpu.st_csr & 1) ? "on" : "off", cpu.st_rvr, cpu.systick_value(), cpu.dwt_cyccnt());
        s += fmt("IRQ  %s last %s\n", (cpu.primask & 1) ? "masked" : "on", board.irq_names[cpu.last_exc]);
        std::string ic;
        for (int v = 1; v < board.num_irqs; v++)
            if (cpu.exc_count[v]) ic += fmt("%s:%llu ", board.irq_names[v], (unsigned long long)cpu.exc_count[v]);
        if (!ic.empty()) s += "[dim]" + ic + "[/]";
        return s;
    }
    void pin_detail(int pin, std::vector<PinRow> &rows) const override {
        static const char *const IN_CNF[4] = {"analog", "floating", "pull", "reserved"};
        static const char *const OUT_CNF[4] = {"push-pull", "open-drain", "AF push-pull", "AF open-drain"};
        int p = PIN_MAP[pin][0], b = PIN_MAP[pin][1];
        uint32_t cfg = pin_cfg(p, b), mode = cfg & 3, cnf = cfg >> 2;
        rows.push_back(PinRow("gpio", fmt("%s %s ODR %d", mode ? "output" : "input", mode ? OUT_CNF[cnf] : IN_CNF[cnf], (int)((gp[p].odr >> b) & 1)), false));
        for (int i = 0; i < NTIM; i++) {
            const Tim &t = tm[i];
            int r = tim_remap(i);
            for (int c = 0; c < NCH; c++) {
                bool n = i == 0 && c < 3 && at(TIM1_CHN[r][c], p, b);
                if (!at(TIM_CH[i][r][c], p, b) && !n) continue;
                bool en = (t.ccer >> (4 * c + (n ? 2 : 0))) & 1;
                if (!en) continue;
                rows.push_back(PinRow("timer", fmt("TIM%d CH%d%s /%llu", i + 1, c + 1, n ? "N" : "", (unsigned long long)t.div), true));
                rows.push_back(PinRow("compare", fmt("CCR %u of ARR %u", t.ccr_sh[c], t.arr_sh), true));
                uint64_t per = tim_period(t);
                if (t.running && per) {
                    double duty = cms(t) ? 1.0 * t.ccr_sh[c] / t.arr_sh : 1.0 * t.ccr_sh[c] / per;
                    if (duty > 1) duty = 1;
                    if (oc_mode(t, c) == OC_PWM2) duty = 1 - duty;
                    if (n) duty = 1 - duty;
                    rows.push_back(PinRow("expect", fmt("%.2f Hz  %.1f %%", f_cpu / ((double)t.div * per), 100 * duty), true));
                }
            }
        }
        for (int u = 0; u < NUSART; u++) {
            if (!at(USART_TX[u][usart_remap(u)], p, b) && !at(USART_RX[u][usart_remap(u)], p, b)) continue;
            double bc = usart_bitc(u);
            rows.push_back(PinRow("usart", fmt("%s BRR %u  %.0f baud", USART_NAME[u], us[u].brr, bc > 0 ? f_cpu / bc : 0.0), true));
        }
        if (pin == LED_PIN) rows.push_back(PinRow("board", "LED, active low", false));
    }
};

std::unique_ptr<Machine> make_stm32f1(const Options &o) { return std::unique_ptr<Machine>(new Stm32f1(o)); }

} // namespace arduinoemu
