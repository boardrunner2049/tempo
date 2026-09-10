/*
 * RLC demo firmware for a tempo-owned physical model.
 *
 * The original FastDyn demo (tests/firmwares/world_rlc_gpio) exchanges values
 * through registers: its pin functions are naked stubs whose entry addresses
 * are bound to FastDyn `world` virtuals, and the FMU lives inside FastDyn.
 *
 * Here the physics lives in tempo instead, so the firmware needs a channel
 * that something outside QEMU can reach. It uses a mailbox in SRAM. The RAM
 * region is file-backed and shared (`backend = "file"`, `share = true`), so
 * the co-simulation master maps the same file and sees these words directly.
 *
 * No handshake is needed, which is worth understanding rather than assuming.
 * The guest only ever runs when the master has granted it virtual time, and
 * the master only touches the mailbox after the guest has stopped. The two
 * never execute concurrently, so there is no race to protect against.
 *
 * Build: ./build.sh   (needs arm-none-eabi-gcc)
 */
#include <stdint.h>

/* Well clear of the firmware's own 192K RAM region -- see the linker script --
 * and inside the 8M the machine declares. The master knows this address. */
#define MAILBOX_ADDRESS 0x20040000u
#define MAILBOX_MAGIC   0x4F504D54u   /* "TMPO" little-endian */

struct mailbox {
    volatile uint32_t magic;       /* +0  written once at boot                */
    volatile uint32_t pin_level;   /* +4  firmware -> master: the driven pin  */
    volatile int32_t  millivolts;  /* +8  master -> firmware: the capacitor   */
    volatile uint32_t samples;     /* +12 firmware -> master: sample counter  */
};

#define MAILBOX ((struct mailbox *)MAILBOX_ADDRESS)

#define SAMPLES_PER_LEVEL 8
#define TOTAL_LEVELS      4
#define DELAY_ITERATIONS  30000u

/* ---- Semihosting -------------------------------------------------------- */

static void sh_write0(const char *text)
{
    register int r0 __asm__("r0") = 0x04; /* SYS_WRITE0 */
    register const char *r1 __asm__("r1") = text;
    /* r0 is in/out: semihosting returns a value there, so marking it
     * input-only would let the compiler assume it still holds the opcode. */
    __asm__ volatile("bkpt 0xAB" : "+r"(r0) : "r"(r1) : "memory");
}

static void sh_exit(void)
{
    register int r0 __asm__("r0") = 0x18; /* SYS_EXIT */
    register int r1 __asm__("r1") = 0x20026;
    __asm__ volatile("bkpt 0xAB" : "+r"(r0) : "r"(r1) : "memory");
}

static char *u32_to_dec(char *out, uint32_t value, int width)
{
    char digits[12];
    int count = 0;
    do {
        digits[count++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value);
    while (count < width) {
        digits[count++] = ' ';
    }
    while (count--) {
        *out++ = digits[count];
    }
    return out;
}

/* ---- The mailbox ports -------------------------------------------------- */

static void pin_write(uint32_t level)
{
    MAILBOX->pin_level = level;
}

static int32_t sensor_read(void)
{
    return MAILBOX->millivolts;
}

/* Burn virtual time. Under icount every instruction costs virtual time, so
 * this is how the firmware "waits" without a timer peripheral. */
static void delay(uint32_t iterations)
{
    while (iterations--) {
        __asm__ volatile("nop");
    }
}

int main(void)
{
    char line[96];
    uint32_t level = 1;
    uint32_t sample = 0;

    MAILBOX->magic = MAILBOX_MAGIC;
    MAILBOX->pin_level = 0;
    MAILBOX->millivolts = 0;
    MAILBOX->samples = 0;

    sh_write0("rlc_mailbox: driving an RLC circuit that tempo owns\r\n");
    sh_write0("  sample  pin      capacitor\r\n");

    for (uint32_t phase = 0; phase < TOTAL_LEVELS; phase++) {
        pin_write(level);
        for (uint32_t n = 0; n < SAMPLES_PER_LEVEL; n++) {
            int32_t millivolts;
            char *cursor = line;

            delay(DELAY_ITERATIONS);
            millivolts = sensor_read();

            *cursor++ = ' ';
            *cursor++ = ' ';
            cursor = u32_to_dec(cursor, sample, 4);
            *cursor++ = ' ';
            *cursor++ = ' ';
            *cursor++ = (char)('0' + level);
            *cursor++ = ' ';
            *cursor++ = ' ';
            if (millivolts < 0) {
                *cursor++ = '-';
                millivolts = -millivolts;
            }
            cursor = u32_to_dec(cursor, (uint32_t)millivolts, 8);
            *cursor++ = ' ';
            *cursor++ = 'm';
            *cursor++ = 'V';
            *cursor++ = '\r';
            *cursor++ = '\n';
            *cursor = '\0';
            sh_write0(line);

            sample++;
            MAILBOX->samples = sample;
        }
        level = !level;
    }

    sh_write0("rlc_mailbox: done\r\n");
    sh_exit();
    for (;;) {
    }
}

/* ---- Reset ------------------------------------------------------------- */

extern uint32_t _sidata, _sdata, _edata, _sbss, _ebss, _estack;

void Reset_Handler(void);
void Reset_Handler(void)
{
    uint32_t *src = &_sidata, *dst = &_sdata;
    while (dst < &_edata) {
        *dst++ = *src++;
    }
    for (dst = &_sbss; dst < &_ebss;) {
        *dst++ = 0;
    }
    main();
    for (;;) {
    }
}

__attribute__((section(".isr_vector"), used))
static void *const isr_vector[] = {
    (void *)&_estack,
    (void *)Reset_Handler,
};
