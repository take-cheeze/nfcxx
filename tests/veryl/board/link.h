// The host's end of the commands of scripts/veryl-board.rb, over a serial port or, with -DSIM, over the UART pins of the
// same top level in Verilator.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

[[noreturn]] inline void fail(const std::string &why) {
    std::printf("FAIL: %s\n", why.c_str());
    std::exit(1);
}

#ifdef SIM
#include "Vboard_Top.h"
struct Wire {
    static constexpr int div = SIM; // clock cycles a bit, as the top level was built
    Vboard_Top dut;
    std::vector<uint8_t> in;
    int time = -1; // cycles into the byte being received, -1 between bytes
    uint8_t byte = 0;
    Wire(const char *) {
        dut.i_rx = 1;
        for (int i = 0; i < 100; i++) tick();
    }
    void tick() {
        dut.i_clk = 0;
        dut.eval();
        dut.i_clk = 1;
        dut.eval();
        if (time < 0 && !dut.o_tx) time = 0;
        if (time < 0) return;
        int bit = time / div;
        if (time++ % div != div / 2) return;
        if (bit >= 1 && bit <= 8) byte = byte >> 1 | dut.o_tx << 7;
        if (bit == 9) {
            if (!dut.o_tx) fail("no stop bit");
            in.push_back(byte);
            time = -1;
        }
    }
    void put(const uint8_t *p, size_t n) {
        for (size_t i = 0; i < n; i++)
            for (int bits = 0x200 | p[i] << 1, b = 0; b < 10; b++) {
                dut.i_rx = bits >> b & 1;
                for (int t = 0; t < div; t++) tick();
            }
    }
    void get(uint8_t *p, size_t n) {
        for (long limit = 0; in.size() < n; tick())
            if (limit++ > 5000000) fail("no answer");
        std::memcpy(p, in.data(), n);
        in.erase(in.begin(), in.begin() + n);
    }
};
#else
#include <fcntl.h>
#include <linux/serial.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
struct Wire {
    int fd;
    Wire(const char *tty) : fd(open(tty, O_RDWR | O_NOCTTY)) {
        termios t;
        if (fd < 0 || tcgetattr(fd, &t)) fail(std::string("cannot open ") + tty);
        cfmakeraw(&t);
        t.c_cflag |= CLOCAL | CREAD;
        t.c_cflag &= ~(CRTSCTS | CSTOPB);
        cfsetspeed(&t, B1000000);
        if (tcsetattr(fd, TCSANOW, &t)) fail("cannot set 1000000 baud");
        serial_struct serial; // answers come back at once, not after the USB serial driver's 16 ms timer
        if (!ioctl(fd, TIOCGSERIAL, &serial)) {
            serial.flags |= ASYNC_LOW_LATENCY;
            ioctl(fd, TIOCSSERIAL, &serial);
        }
        usleep(300000); // longer than the board waits for the rest of a command
        tcflush(fd, TCIOFLUSH);
    }
    void put(const uint8_t *p, size_t n) {
        while (n) {
            ssize_t k = ::write(fd, p, n);
            if (k <= 0) fail("write");
            p += k, n -= k;
        }
    }
    void get(uint8_t *p, size_t n) {
        while (n) {
            pollfd f{fd, POLLIN, 0};
            if (poll(&f, 1, 2000) <= 0) fail("no answer, " + std::to_string(n) + " bytes missing");
            ssize_t k = ::read(fd, p, n);
            if (k <= 0) fail("read");
            p += k, n -= k;
        }
    }
};
#endif

struct Board {
    Wire wire;
    uint32_t cycles = 0;
    Board(const char *tty) : wire(tty) { ping(); }
    void ping() {
        uint8_t c = 'P';
        wire.put(&c, 1);
        wire.get(&c, 1);
        if (c != 'K') fail("ping answered " + std::to_string(c));
    }
    template <class T> void store(int port, const T *p, int n) {
        std::vector<uint8_t> m = {'W', (uint8_t)port, (uint8_t)n, (uint8_t)(n >> 8)};
        m.insert(m.end(), (const uint8_t *)p, (const uint8_t *)(p + n));
        wire.put(m.data(), m.size());
    }
    template <class T> void load(int port, T *p, int n) {
        uint8_t m[] = {'R', (uint8_t)port, (uint8_t)n, (uint8_t)(n >> 8)};
        wire.put(m, 4);
        wire.get((uint8_t *)p, n * sizeof(T));
    }
    template <class T> void scalar(int index, T v) {
        uint8_t m[2 + sizeof v] = {'S', (uint8_t)index};
        std::memcpy(m + 2, &v, sizeof v);
        wire.put(m, sizeof m);
    }
    // Runs the kernel and returns the status byte. `stop` sends one more byte while it runs.
    template <class R = void> int go(R *result = nullptr, bool stop = false) {
        uint8_t m[13] = {'G'};
        size_t n = 5;
        if constexpr (!std::is_void_v<R>) n += sizeof(R);
        wire.put(m, stop ? 2 : 1);
        wire.get(m, n);
        std::memcpy(&cycles, m + 1, 4);
        if constexpr (!std::is_void_v<R>) std::memcpy(result, m + 5, sizeof(R));
        return m[0];
    }
};
